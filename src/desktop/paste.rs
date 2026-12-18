use super::{Event, Events};
use anyhow::{Context, Result, ensure};
use crossbeam_channel::TryRecvError;
use std::time::{Duration, Instant};
use windows::Win32::{
    Foundation::{ERROR_SUCCESS, GetLastError, HANDLE, HGLOBAL, HWND, SetLastError},
    System::{
        DataExchange::{
            CloseClipboard, EmptyClipboard, EnumClipboardFormats, GetClipboardData,
            GetClipboardOwner, GetClipboardSequenceNumber, OpenClipboard, RegisterClipboardFormatW,
            SetClipboardData,
        },
        Memory::{GMEM_MOVEABLE, GMEM_ZEROINIT, GlobalAlloc, GlobalLock, GlobalSize},
        Ole::{
            CF_BITMAP, CF_DSPBITMAP, CF_DSPENHMETAFILE, CF_DSPMETAFILEPICT, CF_ENHMETAFILE,
            CF_METAFILEPICT, CF_OWNERDISPLAY, CF_PALETTE, CF_UNICODETEXT,
        },
    },
    UI::{
        Input::KeyboardAndMouse::{
            INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT, KEYEVENTF_EXTENDEDKEY, KEYEVENTF_KEYUP,
            SendInput, VIRTUAL_KEY, VK_CONTROL, VK_LWIN, VK_RCONTROL, VK_RETURN, VK_RMENU, VK_RWIN,
            VK_V,
        },
        WindowsAndMessaging::{GetForegroundWindow, KillTimer, SetTimer},
    },
};
use windows::core::w;

// Both calls can return zero on success, which the generated Result wrappers
// interpret as failure. Preserve the native result for correct error handling.
#[link(name = "kernel32")]
unsafe extern "system" {
    fn GlobalFree(memory: HGLOBAL) -> HGLOBAL;
    fn GlobalUnlock(memory: HGLOBAL) -> i32;
}

pub const RESTORE_TIMER: usize = 1;
const RESTORE_DELAY_MS: u32 = 300;
type Snapshot = Vec<(u32, Vec<u8>)>;

const READ_LIMIT: Duration = Duration::from_millis(200);

struct Reading {
    target: HWND,
    deadline: Instant,
    result: crossbeam_channel::Receiver<Result<(u32, Snapshot)>>,
}

impl Reading {
    fn start(
        target: HWND,
        read: impl FnOnce(Instant) -> Result<(u32, Snapshot)> + Send + 'static,
        wake: impl FnOnce() + Send + 'static,
    ) -> Result<Self> {
        let deadline = Instant::now() + READ_LIMIT;
        let (send, result) = crossbeam_channel::bounded(1);
        // A clipboard owner can render a format synchronously for many
        // seconds. A late reader owns no window and can never paste.
        std::thread::Builder::new()
            .name("Clipboard".into())
            .spawn(move || {
                if send.send(read(deadline)).is_ok() {
                    wake();
                }
            })?;
        Ok(Self {
            target,
            deadline,
            result,
        })
    }

    fn poll(&self, target: HWND, now: Instant) -> Result<Option<(u32, Snapshot)>> {
        ensure!(
            self.target == target,
            "Foreground changed during clipboard read"
        );
        ensure!(now < self.deadline, "Clipboard snapshot timed out");
        match self.result.try_recv() {
            Ok(result) => result.map(Some),
            Err(TryRecvError::Empty) => Ok(None),
            Err(error) => Err(error.into()),
        }
    }
}

pub struct Saved {
    target: HWND,
    sequence: u32,
    snapshot: Snapshot,
    deadline: Instant,
}

fn foreground() -> HWND {
    // SAFETY: Borrowed window identity, never dereferenced.
    unsafe { GetForegroundWindow() }
}

struct Clipboard;

impl Clipboard {
    fn open(owner: Option<HWND>) -> Result<Self> {
        // SAFETY: A writer uses its own window, a reader has none.
        // The guard closes the clipboard on the same thread.
        unsafe { OpenClipboard(owner) }.context("opening the clipboard")?;
        Ok(Self)
    }

    fn clear(&self) -> Result<()> {
        // SAFETY: this guard holds the open clipboard.
        unsafe { EmptyClipboard() }.context("emptying the clipboard")
    }

    fn snapshot(current: u32, deadline: Instant) -> Result<(u32, Snapshot)> {
        let _clipboard = loop {
            match Self::open(None) {
                Ok(clipboard) => break clipboard,
                Err(error) if Instant::now() >= deadline => return Err(error),
                Err(_) => std::thread::sleep(Duration::from_millis(5)),
            }
        };
        ensure!(sequence() == current, "Clipboard changed before snapshot");
        let mut formats = Vec::new();
        let mut format = 0;
        loop {
            ensure!(Instant::now() < deadline, "Clipboard snapshot timed out");
            // SAFETY: format is zero or the preceding enumerated format.
            unsafe {
                SetLastError(ERROR_SUCCESS);
                format = EnumClipboardFormats(format);
                if format == 0 {
                    ensure!(
                        GetLastError() == ERROR_SUCCESS,
                        "enumerating clipboard formats failed"
                    );
                    break;
                }
            }
            // Pictures are preserved as DIBs. GDI objects are not HGLOBALs.
            if !memory_format(format) {
                continue;
            }
            // SAFETY: hold the clipboard open until after copying. Never own this handle.
            let handle = match unsafe { GetClipboardData(format) } {
                Ok(handle) => HGLOBAL(handle.0),
                Err(error) => {
                    crate::log!("Clipboard format {format} unavailable: {error}");
                    continue;
                }
            };
            // SAFETY: GlobalSize returns zero for a non-memory handle.
            let size = unsafe { GlobalSize(handle) };
            if size == 0 {
                continue;
            }
            let lock = Locked::new(handle)?;
            // SAFETY: the locked memory is stable for size bytes while the clipboard is open.
            let bytes = unsafe { std::slice::from_raw_parts(lock.pointer, size) };
            formats.push((format, bytes.to_vec()));
        }
        // Delayed rendering itself can advance the sequence while open.
        Ok((sequence(), formats))
    }

    fn set(&self, format: u32, data: &[u8]) -> Result<()> {
        let memory = allocate(data)?;
        // SAFETY: clipboard is open and the memory is unlocked. Success transfers ownership.
        unsafe { SetClipboardData(format, Some(HANDLE(memory.0.0))) }?;
        std::mem::forget(memory);
        Ok(())
    }

    fn set_text(&self, text: &str) -> Result<()> {
        self.set(CF_UNICODETEXT.0.into(), &unicode_bytes(text))
    }

    fn restore(&self, snapshot: &Snapshot) -> Result<()> {
        self.clear()?;
        let mut failures = 0;
        for (format, bytes) in snapshot {
            if let Err(error) = self.set(*format, bytes) {
                crate::log!("Restoring clipboard format {format}: {error:#}");
                failures += 1;
            }
        }
        ensure!(
            failures == 0,
            "failed to restore {failures} clipboard formats"
        );
        Ok(())
    }
}

impl Drop for Clipboard {
    fn drop(&mut self) {
        // SAFETY: each successful OpenClipboard has exactly one guard.
        if let Err(error) = unsafe { CloseClipboard() } {
            crate::log!("Closing clipboard: {error}");
        }
    }
}

fn memory_format(format: u32) -> bool {
    ![
        CF_BITMAP,
        CF_DSPBITMAP,
        CF_ENHMETAFILE,
        CF_DSPENHMETAFILE,
        CF_METAFILEPICT,
        CF_DSPMETAFILEPICT,
        CF_PALETTE,
        CF_OWNERDISPLAY,
    ]
    .iter()
    .any(|item| u32::from(item.0) == format)
        && !(0x300..=0x3ff).contains(&format)
}

struct Owned(HGLOBAL);

fn unicode_bytes(text: &str) -> Vec<u8> {
    text.encode_utf16()
        .chain([0])
        .flat_map(u16::to_le_bytes)
        .collect()
}

fn allocate(data: &[u8]) -> Result<Owned> {
    // SAFETY: allocate a movable, initialized clipboard block of at least one byte.
    let memory = Owned(unsafe { GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, data.len().max(1)) }?);
    if !data.is_empty() {
        let lock = Locked::new(memory.0)?;
        // SAFETY: the new allocation does not alias data and is large enough.
        unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), lock.pointer, data.len()) };
    }
    Ok(memory)
}

impl Drop for Owned {
    fn drop(&mut self) {
        // SAFETY: only an allocation that failed to transfer ownership reaches Drop.
        if !unsafe { GlobalFree(self.0) }.0.is_null() {
            crate::log!(
                "Freeing clipboard memory: {}",
                std::io::Error::last_os_error()
            );
        }
    }
}

struct Locked {
    handle: HGLOBAL,
    pointer: *mut u8,
}

impl Locked {
    fn new(handle: HGLOBAL) -> Result<Self> {
        // SAFETY: handle comes from the open clipboard or our live allocation.
        let pointer = unsafe { GlobalLock(handle) }.cast::<u8>();
        ensure!(
            !pointer.is_null(),
            "locking clipboard data: {}",
            std::io::Error::last_os_error()
        );
        Ok(Self { handle, pointer })
    }
}

impl Drop for Locked {
    fn drop(&mut self) {
        // SAFETY: balance exactly one GlobalLock. Zero also means no locks remain.
        unsafe {
            SetLastError(ERROR_SUCCESS);
            if GlobalUnlock(self.handle) == 0 && GetLastError() != ERROR_SUCCESS {
                crate::log!(
                    "Unlocking clipboard data: {}",
                    std::io::Error::last_os_error()
                );
            }
        }
    }
}

fn sequence() -> u32 {
    // SAFETY: no arguments or pointer lifetimes.
    unsafe { GetClipboardSequenceNumber() }
}

fn key(code: VIRTUAL_KEY, up: bool) -> INPUT {
    let mut event = KEYBDINPUT {
        wVk: code,
        ..Default::default()
    };
    if up {
        event.dwFlags |= KEYEVENTF_KEYUP;
    }
    if matches!(code, VK_LWIN | VK_RWIN | VK_RMENU | VK_RCONTROL) {
        event.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    INPUT {
        r#type: INPUT_KEYBOARD,
        Anonymous: INPUT_0 { ki: event },
    }
}

fn send(inputs: &[INPUT]) -> Result<()> {
    // SAFETY: all records contain initialized keyboard inputs and live for this call.
    let sent = unsafe { SendInput(inputs, size_of::<INPUT>() as i32) };
    ensure!(
        sent as usize == inputs.len(),
        "SendInput blocked or incomplete ({sent}/{}): {}",
        inputs.len(),
        std::io::Error::last_os_error()
    );
    Ok(())
}

pub fn press_enter() -> Result<()> {
    send(&[key(VK_RETURN, false), key(VK_RETURN, true)])
}

pub fn release_without_menu(code: u16) -> Result<()> {
    // An unassigned key masks a held Win or Alt before its matching key-up.
    let mask = VIRTUAL_KEY(0xe8);
    send(&[
        key(mask, false),
        key(mask, true),
        key(VIRTUAL_KEY(code), true),
    ])
}

pub fn copy(owner: HWND, text: &str) -> Result<()> {
    let clipboard = Clipboard::open(Some(owner))?;
    clipboard.clear()?;
    clipboard.set_text(text)
}

struct Pending {
    sequence: u32,
    snapshot: Snapshot,
    written: Instant,
}

impl Pending {
    fn due(&self, now: Instant) -> bool {
        now >= self.written + Duration::from_millis(RESTORE_DELAY_MS.into())
    }

    fn retry(&self, now: Instant) -> bool {
        now < self.written + Duration::from_millis(RESTORE_DELAY_MS.into()) + READ_LIMIT
    }
}

// An intervening copy supersedes a pending snapshot. Keep the old snapshot
// until clearing succeeds, since we may still need to restore it.
fn before_overwrite(
    pending: &mut Option<Pending>,
    current: u32,
    saved: Snapshot,
    clear: impl FnOnce() -> Result<()>,
) -> Result<Snapshot> {
    if pending.as_ref().is_some_and(|p| p.sequence == current) {
        clear()?;
        return Ok(pending
            .take()
            .expect("the pending sequence matched")
            .snapshot);
    }
    clear()?;
    Ok(saved)
}

pub struct Inserter {
    owner: HWND,
    exclude: u32,
    pending: Option<Pending>,
    events: Events,
    reading: Option<(u64, Reading)>,
}

impl Inserter {
    pub fn new(owner: HWND, events: Events) -> Result<Self> {
        // SAFETY: constant NUL-terminated string with static lifetime.
        let exclude =
            unsafe { RegisterClipboardFormatW(w!("ExcludeClipboardContentFromMonitorProcessing")) };
        ensure!(
            exclude != 0,
            "registering clipboard history exclusion: {}",
            std::io::Error::last_os_error()
        );
        Ok(Self {
            owner,
            exclude,
            pending: None,
            events,
            reading: None,
        })
    }

    pub fn pending(&self) -> bool {
        self.pending.is_some()
    }

    pub fn snapshot(&mut self, id: u64) -> Result<Option<Saved>> {
        let target = foreground();
        ensure!(!target.is_invalid(), "No foreground window");
        if let Some((previous, reading)) = &self.reading {
            if *previous == id {
                let Some((sequence, snapshot)) = reading.poll(target, Instant::now())? else {
                    return Ok(None);
                };
                let deadline = reading.deadline;
                self.reading = None;
                return Ok(Some(Saved {
                    target,
                    sequence,
                    snapshot,
                    deadline,
                }));
            }
            // Never start a second read while a timed-out one is blocked.
            ensure!(
                !matches!(reading.result.try_recv(), Err(TryRecvError::Empty)),
                "Previous clipboard read still pending"
            );
            self.reading = None;
        }
        let current = sequence();
        if self
            .pending
            .as_ref()
            .is_some_and(|saved| saved.sequence == current)
        {
            // before_overwrite reuses the original snapshot.
            return Ok(Some(Saved {
                target,
                sequence: current,
                snapshot: vec![],
                deadline: Instant::now() + READ_LIMIT,
            }));
        }
        let events = self.events.clone();
        let reading = Reading::start(
            target,
            move |deadline| Clipboard::snapshot(current, deadline),
            move || events.send(Event::Clipboard),
        )?;
        self.reading = Some((id, reading));
        Ok(None)
    }

    fn prepare(&mut self, text: &str, saved: Saved) -> Result<()> {
        let clipboard = Clipboard::open(Some(self.owner))?;
        ensure!(
            sequence() == saved.sequence,
            "Clipboard changed since snapshot"
        );
        ensure!(
            foreground() == saved.target && Instant::now() < saved.deadline,
            "Stale paste"
        );
        let snapshot = before_overwrite(&mut self.pending, saved.sequence, saved.snapshot, || {
            clipboard.clear()
        })?;
        let written = Instant::now();
        let install = || -> Result<()> {
            clipboard.set(self.exclude, &[])?;
            clipboard.set_text(text)?;
            self.schedule(RESTORE_DELAY_MS)
        };
        if let Err(error) = install() {
            clipboard.restore(&snapshot)?;
            return Err(error);
        }
        // Windows can synthesize additional formats when the clipboard closes.
        // Only take the final sequence if Sotto still owns the contents.
        drop(clipboard);
        let current = sequence();
        // SAFETY: GetClipboardOwner returns a borrowed window handle.
        let owner = unsafe { GetClipboardOwner()? };
        ensure!(owner == self.owner, "clipboard owner changed before paste");
        self.pending = Some(Pending {
            sequence: current,
            snapshot,
            written,
        });
        ensure!(current == sequence(), "clipboard changed before paste");
        Ok(())
    }

    pub fn insert(&mut self, text: &str, enter: bool, saved: Saved) -> Result<()> {
        let target = saved.target;
        let deadline = saved.deadline;
        self.prepare(text, saved)?;
        ensure!(
            foreground() == target && Instant::now() < deadline,
            "Stale paste"
        );
        // Send Enter in the same batch so typed keys cannot interleave.
        let batch = [
            key(VK_CONTROL, false),
            key(VK_V, false),
            key(VK_V, true),
            key(VK_CONTROL, true),
            key(VK_RETURN, false),
            key(VK_RETURN, true),
        ];
        send(&batch[..if enter { 6 } else { 4 }])?;
        if let Some(pending) = &mut self.pending {
            pending.written = Instant::now();
        }
        Ok(())
    }

    fn schedule(&self, delay: u32) -> Result<()> {
        // SAFETY: The owner handles this timer until it shuts down.
        let timer = unsafe { SetTimer(Some(self.owner), RESTORE_TIMER, delay, None) };
        ensure!(timer != 0, "Starting clipboard restore timer");
        Ok(())
    }

    pub fn on_timer(&mut self) -> Result<()> {
        // Replacing a timer leaves any WM_TIMER already in the UI queue.
        let now = Instant::now();
        if let Some(pending) = &self.pending
            && !pending.due(now)
        {
            let remaining =
                RESTORE_DELAY_MS - now.duration_since(pending.written).as_millis() as u32;
            return self.schedule(remaining);
        }
        self.restore(true)
    }

    pub fn restore(&mut self, retry: bool) -> Result<()> {
        let clipboard = if let Some(pending) = &self.pending
            && pending.sequence == sequence()
        {
            match Clipboard::open(Some(self.owner)) {
                Err(_) if retry && pending.retry(Instant::now()) => return self.schedule(15),
                result => Some(result),
            }
        } else {
            None
        };
        // SAFETY: the timer belongs to this window. A queued message can
        // outlive the timer or an earlier failed paste.
        if let Err(error) = unsafe { KillTimer(Some(self.owner), RESTORE_TIMER) } {
            crate::log!("Stopping clipboard timer: {error}");
        }
        let (Some(pending), Some(clipboard)) = (self.pending.take(), clipboard) else {
            return Ok(());
        };
        let clipboard = clipboard?;
        // A new copy can arrive while waiting for the clipboard.
        if pending.sequence == sequence() {
            clipboard.restore(&pending.snapshot)?;
        }
        Ok(())
    }
}

impl Drop for Inserter {
    fn drop(&mut self) {
        if self.pending()
            && let Err(error) = self.restore(false)
        {
            crate::log!("Restoring clipboard on exit: {error:#}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn delayed_reads_never_block_the_ui_or_follow_a_window_switch() -> Result<()> {
        let target = HWND(1 as _);
        let (release, wait) = crossbeam_channel::bounded(1);
        let (notify, completed) = crossbeam_channel::bounded(1);
        let reading = Reading::start(
            target,
            move |_| {
                wait.recv_timeout(Duration::from_secs(1))?;
                Ok((12, vec![]))
            },
            move || notify.send(()).unwrap(),
        )?;
        assert!(reading.poll(target, Instant::now())?.is_none());
        release.send(())?;
        completed.recv_timeout(Duration::from_secs(1))?;
        assert!(reading.poll(HWND(2 as _), Instant::now()).is_err());
        assert!(reading.poll(target, reading.deadline).is_err());
        assert_eq!(
            reading
                .poll(target, reading.deadline - READ_LIMIT)?
                .unwrap()
                .0,
            12
        );
        Ok(())
    }

    #[test]
    fn snapshot_excludes_object_handles_but_preserves_memory_formats() {
        assert!(!memory_format(CF_BITMAP.0.into()));
        assert!(!memory_format(CF_PALETTE.0.into()));
        assert!(!memory_format(0x301));
        assert!(memory_format(CF_UNICODETEXT.0.into()));
        assert!(memory_format(0xc001));
    }

    #[test]
    fn a_queued_restore_must_wait_for_the_latest_paste() {
        let now = Instant::now();
        let pending = Pending {
            sequence: 2,
            snapshot: vec![],
            written: now,
        };
        assert!(!pending.due(now + Duration::from_millis(20)));
        assert!(pending.due(now + Duration::from_millis(300)));
        assert!(pending.retry(now + Duration::from_millis(310)));
        assert!(!pending.retry(now + Duration::from_millis(500)));
    }

    #[test]
    fn successive_dictations_preserve_the_latest_user_copy() -> Result<()> {
        let mut pending = None;
        let paste = |pending: &mut Option<Pending>, current, bytes: &[u8]| -> Result<()> {
            let snapshot =
                before_overwrite(pending, current, vec![(13, bytes.to_vec())], || Ok(()))?;
            *pending = Some(Pending {
                sequence: current + 1,
                snapshot,
                written: Instant::now(),
            });
            Ok(())
        };
        paste(&mut pending, 1, b"first copy")?;
        paste(&mut pending, 2, b"first dictation")?;
        assert_eq!(pending.as_ref().unwrap().snapshot[0].1, b"first copy");
        paste(&mut pending, 4, b"new copy")?;
        assert_eq!(pending.as_ref().unwrap().snapshot[0].1, b"new copy");
        assert!(before_overwrite(&mut pending, 5, vec![], || anyhow::bail!("held")).is_err());
        assert_eq!(pending.unwrap().snapshot[0].1, b"new copy");
        Ok(())
    }

    #[test]
    fn unicode_clipboard_bytes_survive_a_real_global_lock() -> Result<()> {
        let bytes = unicode_bytes("你好 🦀");
        let memory = allocate(&bytes)?;
        let lock = Locked::new(memory.0)?;
        // SAFETY: the block is locked and was allocated for these bytes.
        let contents = unsafe { std::slice::from_raw_parts(lock.pointer, bytes.len()) };
        assert_eq!(
            contents,
            &[0x60, 0x4f, 0x7d, 0x59, 32, 0, 0x3e, 0xd8, 0x80, 0xdd, 0, 0]
        );
        Ok(())
    }

    #[test]
    fn mask_uses_the_extended_key_release() {
        // SAFETY: key() initializes the keyboard member of INPUT.
        let event = unsafe { key(VK_RWIN, true).Anonymous.ki };
        assert_eq!(event.wVk, VK_RWIN);
        assert_eq!(event.dwFlags, KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP);
    }
}
