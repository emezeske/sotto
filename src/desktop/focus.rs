use super::{Event, Events};
use crate::edits::{EditEntry, Tracker, classify};
use crate::worker::Worker;
use anyhow::{Context, Result, ensure};
use crossbeam_channel::{Receiver, Sender, bounded, select_biased};
use std::{
    path::Path,
    sync::{Arc, Mutex},
    time::{Duration, Instant},
};
use windows::{
    Win32::{
        Foundation::{CloseHandle, ERROR_SUCCESS, GetLastError, HWND, POINT, RECT, SetLastError},
        Graphics::Gdi::{MONITOR_DEFAULTTONULL, MapWindowPoints, MonitorFromRect},
        System::{
            Com::{
                CLSCTX_INPROC_SERVER, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx,
                CoUninitialize,
            },
            Ole::{
                SafeArrayDestroy, SafeArrayGetDim, SafeArrayGetElement, SafeArrayGetElemsize,
                SafeArrayGetLBound,
            },
            Threading::{
                OpenProcess, PROCESS_NAME_WIN32, PROCESS_QUERY_LIMITED_INFORMATION,
                QueryFullProcessImageNameW,
            },
        },
        UI::{
            Accessibility::*,
            WindowsAndMessaging::{
                GA_ROOT, GUITHREADINFO, GetAncestor, GetClassNameW, GetForegroundWindow,
                GetGUIThreadInfo, GetWindowThreadProcessId,
            },
        },
    },
    core::{BOOL, Interface, PWSTR, Ref, implement},
};

const MAX_TEXT: i32 = 20_000;
const FIRST_READING: Duration = Duration::from_millis(400);
const POLL: Duration = Duration::from_millis(300);
const APPEAR: Duration = Duration::from_secs(2);
const WATCH_LIMIT: Duration = Duration::from_secs(60);

#[derive(Clone, Debug)]
pub struct Verdict {
    pub description: String,
    pub takes_text: bool,
    pub anchor: Option<RECT>,
}

pub fn foreground_app() -> String {
    // SAFETY: use limited query access. A foreground window may disappear
    // at any point. Do not keep its process handle past the path lookup.
    unsafe {
        let mut id = 0;
        let window = GetForegroundWindow();
        if window.is_invalid() || GetWindowThreadProcessId(window, Some(&mut id)) == 0 {
            return String::new();
        }
        let Ok(process) = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, id) else {
            return String::new();
        };
        let mut buffer = [0; 1024];
        let mut length = buffer.len() as u32;
        let result = QueryFullProcessImageNameW(
            process,
            PROCESS_NAME_WIN32,
            PWSTR(buffer.as_mut_ptr()),
            &mut length,
        );
        if let Err(error) = CloseHandle(process) {
            crate::log!("Closing foreground process: {error}");
        }
        if result.is_err() {
            return String::new();
        }
        Path::new(&String::from_utf16_lossy(&buffer[..length as usize]))
            .file_stem()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned()
    }
}

fn on_screen(rect: RECT) -> Option<RECT> {
    // SAFETY: the pointer refers to the local rectangle for the duration of the call.
    (rect.bottom > rect.top
        && !unsafe { MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) }.is_invalid())
    .then_some(rect)
}

fn system_caret(foreground: HWND) -> Option<RECT> {
    let mut info = GUITHREADINFO {
        cbSize: size_of::<GUITHREADINFO>() as u32,
        ..Default::default()
    };
    // SAFETY: cbSize matches the output buffer. Map two corners from the
    // caret's own window. A zero displacement can also mean success.
    unsafe {
        let thread = GetWindowThreadProcessId(foreground, None);
        if thread == 0 {
            return None;
        }
        GetGUIThreadInfo(thread, &mut info).ok()?;
        if info.hwndCaret.is_invalid() {
            return None;
        }
        let rect = info.rcCaret;
        let mut corners = [
            POINT {
                x: rect.left,
                y: rect.top,
            },
            POINT {
                x: rect.right.max(rect.left.saturating_add(1)),
                y: rect.bottom,
            },
        ];
        SetLastError(ERROR_SUCCESS);
        if MapWindowPoints(Some(info.hwndCaret), None, &mut corners) == 0
            && GetLastError() != ERROR_SUCCESS
        {
            return None;
        }
        on_screen(RECT {
            left: corners[0].x,
            top: corners[0].y,
            right: corners[1].x,
            bottom: corners[1].y,
        })
    }
}

fn rectangle(range: &IUIAutomationTextRange) -> Option<RECT> {
    // SAFETY: UI Automation returns an owned SAFEARRAY of doubles. Copy
    // just the first rectangle and destroy the array even on a short read.
    unsafe {
        let array = range.GetBoundingRectangles().ok()?;
        if array.is_null() {
            return None;
        }
        let read = || {
            if SafeArrayGetDim(array) != 1
                || SafeArrayGetElemsize(array) as usize != size_of::<f64>()
            {
                return None;
            }
            let first = SafeArrayGetLBound(array, 1).ok()?;
            let mut bounds = [0.0_f64; 4];
            for (offset, value) in bounds.iter_mut().enumerate() {
                let index = first.checked_add(offset as i32)?;
                SafeArrayGetElement(array, &index, std::ptr::from_mut(value).cast()).ok()?;
            }
            let [x, y, width, height] = bounds;
            on_screen(RECT {
                left: x as i32,
                top: y as i32,
                right: (x + width.max(1.0)) as i32,
                bottom: (y + height) as i32,
            })
        };
        let result = read();
        if let Err(error) = SafeArrayDestroy(array) {
            crate::log!("Releasing caret bounds: {error}");
        }
        result
    }
}

fn automation_caret(element: &IUIAutomationElement) -> Option<RECT> {
    // SAFETY: all automation interfaces stay on the initialized focus worker.
    unsafe {
        let pattern: IUIAutomationTextPattern2 =
            element.GetCurrentPatternAs(UIA_TextPattern2Id).ok()?;
        let mut active = BOOL::default();
        let range = pattern.GetCaretRange(&mut active).ok()?;
        // An empty caret often has no bounds. Try its character, then its line.
        rectangle(&range).or_else(|| {
            [TextUnit_Character, TextUnit_Line]
                .into_iter()
                .find_map(|unit| {
                    range.ExpandToEnclosingUnit(unit).ok()?;
                    rectangle(&range)
                })
        })
    }
}

fn is_editable(element: &IUIAutomationElement) -> bool {
    // SAFETY: optional value patterns can be absent even on editable web controls.
    unsafe {
        element
            .GetCurrentPatternAs::<IUIAutomationValuePattern>(UIA_ValuePatternId)
            .and_then(|pattern| pattern.CurrentIsReadOnly())
            .is_ok_and(|readonly| !readonly.as_bool())
    }
}

fn can_read(element: &IUIAutomationElement) -> bool {
    // SAFETY: only a positive non-password verdict permits reading field contents.
    unsafe {
        element
            .CurrentIsPassword()
            .is_ok_and(|flag| !flag.as_bool())
    }
}

fn is_text_box(element: &IUIAutomationElement) -> bool {
    // SAFETY: the element and its optional value pattern belong to this worker.
    unsafe {
        can_read(element)
            && element.CurrentControlType().ok() == Some(UIA_EditControlTypeId)
            && element
                .GetCurrentPatternAs::<IUIAutomationValuePattern>(UIA_ValuePatternId)
                .map_or(true, |pattern| {
                    pattern
                        .CurrentIsReadOnly()
                        .is_ok_and(|flag| !flag.as_bool())
                })
    }
}

fn inspect_focus(automation: &IUIAutomation) -> Result<Verdict> {
    // SAFETY: all out-parameters are local and automation is live in this apartment.
    unsafe {
        let foreground = GetForegroundWindow();
        let mut class = [0u16; 256];
        let length = if foreground.is_invalid() {
            0
        } else {
            GetClassNameW(foreground, &mut class)
        };
        let name = String::from_utf16_lossy(&class[..length as usize]);
        if name.is_empty()
            || matches!(
                name.as_str(),
                "Progman" | "WorkerW" | "Shell_TrayWnd" | "Shell_SecondaryTrayWnd"
            )
        {
            return Ok(Verdict {
                description: format!("no input ({name})"),
                takes_text: false,
                anchor: None,
            });
        }
        let element = automation.GetFocusedElement()?;
        let control = element
            .CurrentLocalizedControlType()
            .map_or_else(|_| "unknown control".into(), |s| s.to_string());
        let takes_text = element.CurrentControlType().is_ok_and(|id| {
            [
                UIA_EditControlTypeId,
                UIA_DocumentControlTypeId,
                UIA_ComboBoxControlTypeId,
            ]
            .contains(&id)
        }) || is_editable(&element)
            || element
                .GetCurrentPatternAs::<IUIAutomationTextPattern>(UIA_TextPatternId)
                .is_ok();
        let anchor = if takes_text {
            system_caret(foreground)
                .or_else(|| automation_caret(&element))
                .or_else(|| {
                    let bounds = element.CurrentBoundingRectangle().ok()?;
                    (bounds.bottom.saturating_sub(bounds.top) <= 300)
                        .then(|| on_screen(bounds))
                        .flatten()
                })
        } else {
            None
        };
        Ok(Verdict {
            description: format!("{control} in {name}"),
            takes_text,
            anchor,
        })
    }
}

fn inside_control(walker: &IUIAutomationTreeWalker, mut element: IUIAutomationElement) -> bool {
    // SAFETY: traverse at most the enclosing control and two parents in the same apartment.
    unsafe {
        for _ in 0..3 {
            if let Ok(control) = element.CurrentControlType() {
                if [
                    UIA_ButtonControlTypeId,
                    UIA_ImageControlTypeId,
                    UIA_MenuItemControlTypeId,
                    UIA_ToolBarControlTypeId,
                    UIA_EditControlTypeId,
                ]
                .contains(&control)
                {
                    return true;
                }
                if control == UIA_DocumentControlTypeId {
                    break;
                }
            }
            let Ok(parent) = walker.GetParentElement(&element) else {
                break;
            };
            element = parent;
        }
    }
    false
}

fn outside_controls(
    range: &IUIAutomationTextRange,
    walker: &IUIAutomationTreeWalker,
) -> Result<String> {
    use TextPatternRangeEndpoint_End as END;
    use TextPatternRangeEndpoint_Start as START;
    // SAFETY: operate on cloned ranges so the user's selection never moves.
    unsafe {
        let mut output = String::new();
        let cursor = range.Clone()?;
        cursor.MoveEndpointByRange(END, &cursor, START)?;
        let deadline = Instant::now() + Duration::from_millis(300);
        for _ in 0..2000 {
            if cursor.CompareEndpoints(START, range, END)? >= 0 {
                return Ok(output);
            }
            ensure!(Instant::now() < deadline, "selection walk timed out");
            let line = cursor.Clone()?;
            ensure!(
                line.MoveEndpointByUnit(END, TextUnit_Line, 1)? > 0
                    && line.CompareEndpoints(END, &cursor, START)? > 0,
                "selection walk stalled"
            );
            if line.CompareEndpoints(END, range, END)? > 0 {
                line.MoveEndpointByRange(END, range, END)?;
            }
            if !inside_control(walker, line.GetEnclosingElement()?) {
                let text = line.GetText(MAX_TEXT)?;
                output.push_str(&text.to_string());
                ensure!(
                    output.len() <= MAX_TEXT as usize * 4,
                    "selection exceeds limit"
                );
            }
            cursor.MoveEndpointByRange(START, &line, END)?;
            cursor.MoveEndpointByRange(END, &line, END)?;
        }
        anyhow::bail!("selection exceeds line limit")
    }
}

fn control_labels(
    automation: &IUIAutomation,
    document: &IUIAutomationElement,
) -> Result<Vec<String>> {
    // SAFETY: conditions and their variants are used synchronously by this client.
    unsafe {
        let condition = |control: UIA_CONTROLTYPE_ID| {
            automation.CreatePropertyCondition(UIA_ControlTypePropertyId, &control.0.into())
        };
        let either = automation.CreateOrCondition(
            &condition(UIA_ButtonControlTypeId)?,
            &condition(UIA_ImageControlTypeId)?,
        )?;
        let controls =
            automation.CreateOrCondition(&either, &condition(UIA_MenuItemControlTypeId)?)?;
        let found = document.FindAll(TreeScope_Subtree, &controls)?;
        let mut labels = Vec::new();
        let deadline = Instant::now() + Duration::from_millis(150);
        for index in 0..found.Length()?.min(2000) {
            if Instant::now() >= deadline {
                break;
            }
            if let Ok(name) = found.GetElement(index).and_then(|e| e.CurrentName()) {
                labels.push(name.to_string());
            }
        }
        Ok(labels)
    }
}

fn selected_text(automation: &IUIAutomation) -> Result<String> {
    // SAFETY: the focused descendant may lack a selection pattern. Query
    // ancestors on this worker, stopping before reading a password.
    unsafe {
        let mut element = automation.GetFocusedElement()?;
        let walker = automation.RawViewWalker()?;
        for _ in 0..=30 {
            if !can_read(&element) {
                return Ok(String::new());
            }
            let Ok(pattern) =
                element.GetCurrentPatternAs::<IUIAutomationTextPattern>(UIA_TextPatternId)
            else {
                element = walker.GetParentElement(&element)?;
                continue;
            };
            let ranges = pattern.GetSelection()?;
            let mut selection = String::new();
            for index in 0..ranges.Length()?.min(100) {
                let range = ranges.GetElement(index)?;
                let text = match outside_controls(&range, &walker) {
                    Ok(text) if !text.is_empty() => text,
                    _ => range.GetText(MAX_TEXT)?.to_string(),
                };
                if !selection.is_empty() {
                    selection.push('\n');
                }
                selection.push_str(&text);
                ensure!(
                    selection.len() <= MAX_TEXT as usize * 4,
                    "selection too long"
                );
            }
            if selection.is_empty() {
                return Ok(selection);
            }
            let labels = control_labels(automation, &element).unwrap_or_else(|error| {
                crate::log!("Reading control labels: {error:#}");
                Vec::new()
            });
            return Ok(crate::reply::without_controls(&selection, &labels));
        }
        Ok(String::new())
    }
}

fn read_text(element: &IUIAutomationElement) -> Option<String> {
    if !can_read(element) {
        return None;
    }
    // SAFETY: the BSTRs have independent ownership and are released by windows-rs.
    unsafe {
        let text = element
            .GetCurrentPatternAs::<IUIAutomationValuePattern>(UIA_ValuePatternId)
            .and_then(|pattern| pattern.CurrentValue())
            .or_else(|_| {
                element
                    .GetCurrentPatternAs::<IUIAutomationTextPattern>(UIA_TextPatternId)?
                    .DocumentRange()?
                    .GetText(MAX_TEXT + 1)
            })
            .ok()?;
        (text.len() <= MAX_TEXT as usize).then(|| text.to_string())
    }
}

fn foreground_root() -> HWND {
    // SAFETY: handles are borrowed for this query only.
    unsafe { GetAncestor(GetForegroundWindow(), GA_ROOT) }
}

struct TextBox {
    window: HWND,
    element: IUIAutomationElement,
}

impl TextBox {
    fn current(automation: &IUIAutomation) -> Option<Self> {
        let window = foreground_root();
        // SAFETY: read focus from the worker's automation client.
        let element = unsafe { automation.GetFocusedElement() }.ok()?;
        if window.is_invalid() || !is_text_box(&element) || window != foreground_root() {
            return None;
        }
        Some(Self { window, element })
    }

    fn return_focus(&self, automation: &IUIAutomation, current: impl Fn() -> bool) -> Result<()> {
        if self.window != foreground_root()
            || Self::current(automation).is_some()
            || !is_text_box(&self.element)
        {
            return Ok(());
        }
        // UIA checks can outlast the paste budget. Never start a focus
        // change for a reply already delivered or superseded.
        if self.window != foreground_root() || !current() {
            return Ok(());
        }
        // SAFETY: the saved element was editable in the current foreground window.
        unsafe { self.element.SetFocus()? };
        // Web inputs can update focus asynchronously after SetFocus returns.
        let deadline = Instant::now() + Duration::from_millis(150);
        while Instant::now() < deadline && foreground_root() == self.window {
            if Self::current(automation).is_some() {
                return Ok(());
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        anyhow::bail!("reply field did not regain focus")
    }
}

struct Watch {
    id: String,
    pasted: String,
    element: IUIAutomationElement,
    tracker: Option<Tracker>,
    latest: String,
    started: Instant,
    next: Instant,
}

impl Watch {
    fn start(automation: &IUIAutomation, id: String, pasted: String) -> Option<Self> {
        // SAFETY: this reference is retained only by the apartment that acquired it.
        let element = unsafe { automation.GetFocusedElement() }.ok()?;
        let started = Instant::now();
        can_read(&element).then_some(Self {
            id,
            pasted,
            element,
            tracker: None,
            latest: String::new(),
            started,
            next: started + FIRST_READING,
        })
    }

    fn poll(&mut self, automation: &IUIAutomation) -> Option<&'static str> {
        self.next = Instant::now() + POLL;
        if self.started.elapsed() >= WATCH_LIMIT {
            return Some("timeout");
        }
        // SAFETY: verify identity before reading, rather than querying an old
        // field on a page that might already have navigated.
        let focused = unsafe {
            automation
                .GetFocusedElement()
                .and_then(|current| automation.CompareElements(&current, &self.element))
        };
        if !focused.is_ok_and(|flag| flag.as_bool()) {
            return Some("focus moved");
        }
        let Some(reading) = read_text(&self.element) else {
            return Some("text lost");
        };
        if let Some(tracker) = &self.tracker {
            let Some(text) = tracker.find(&reading) else {
                return Some(if reading.trim().is_empty() {
                    "emptied"
                } else {
                    "anchors lost"
                });
            };
            self.latest = text.to_owned();
        } else if let Some(tracker) = Tracker::start(&reading, &self.pasted) {
            self.latest.clone_from(&self.pasted);
            self.tracker = Some(tracker);
        } else if self.started.elapsed() >= APPEAR {
            return Some("paste not found");
        }
        None
    }

    fn finish(self, events: &Events, reason: &str) {
        let kind = self.tracker.map(|_| classify(&self.pasted, &self.latest));
        events.send(Event::Edit(EditEntry {
            id: self.id,
            edited_text: self.latest,
            kind,
            end_reason: if kind.is_some() {
                reason
            } else {
                "paste not found"
            }
            .into(),
            watched_seconds: self.started.elapsed().as_secs_f64(),
        }));
    }
}

enum Request {
    Inspect {
        id: u64,
        revision: u64,
        capture: bool,
        restore: bool,
    },
    Watch {
        id: String,
        text: String,
    },
}

// The focus-change callback can run on another COM thread. Send a wakeup,
// never a raw interface pointer. Coalesce bursts while the worker is busy.
#[implement(IUIAutomationFocusChangedEventHandler)]
struct Changed(Sender<()>);

impl IUIAutomationFocusChangedEventHandler_Impl for Changed_Impl {
    fn HandleFocusChangedEvent(&self, _: Ref<IUIAutomationElement>) -> windows::core::Result<()> {
        match self.0.try_send(()) {
            Ok(())
            | Err(
                crossbeam_channel::TrySendError::Full(_)
                | crossbeam_channel::TrySendError::Disconnected(_),
            ) => Ok(()),
        }
    }
}

#[derive(Default)]
struct Latest {
    id: u64,
    revision: u64,
    verdict: Option<Verdict>,
    selection: String,
}

impl Latest {
    fn capture(&mut self, id: u64, selection: String) {
        // A release supersedes the caret query, but still needs its quote.
        if self.id == id {
            self.selection = selection;
        }
    }

    fn finish(&mut self) -> String {
        self.id = 0;
        self.revision = self.revision.wrapping_add(1);
        std::mem::take(&mut self.selection)
    }

    fn begin(&mut self, id: u64, capture: bool) -> u64 {
        if capture || self.id != id {
            self.selection.clear();
        }
        self.id = id;
        self.revision = self.revision.wrapping_add(1);
        self.verdict = None;
        self.revision
    }

    fn publish(&mut self, revision: u64, verdict: Verdict) -> bool {
        if self.revision != revision {
            return false;
        }
        self.verdict = Some(verdict);
        true
    }
}

type Shared = Arc<Mutex<Latest>>;

fn run(automation: &IUIAutomation, requests: Receiver<Request>, latest: Shared, events: Events) {
    let (notify, changes) = bounded(1);
    let handler: IUIAutomationFocusChangedEventHandler = Changed(notify).into();
    // SAFETY: register and unregister on this same MTA worker.
    let registered = unsafe { automation.AddFocusChangedEventHandler(None, &handler) };
    if let Err(error) = &registered {
        crate::log!("Watching reply focus: {error}");
    }
    let mut textbox = TextBox::current(automation);
    let mut watch: Option<Watch> = None;
    loop {
        let timer = watch
            .as_ref()
            .map_or_else(crossbeam_channel::never, |watch| {
                crossbeam_channel::at(watch.next)
            });
        let request = select_biased! {
            recv(requests) -> request => match request { Ok(request) => request, Err(_) => break },
            recv(timer) -> _ => {
                if let Some(mut active) = watch.take() {
                    if let Some(reason) = active.poll(automation) {
                        active.finish(&events, reason);
                    } else {
                        watch = Some(active);
                    }
                }
                continue;
            },
            recv(changes) -> _ => {
                if let Some(current) = TextBox::current(automation) {textbox = Some(current);}
                continue;
            }
        };
        if let Some(active) = watch.take() {
            active.finish(&events, "next dictation");
        }
        match request {
            Request::Watch { id, text } => watch = Watch::start(automation, id, text),
            Request::Inspect {
                id,
                revision,
                capture,
                restore,
            } => {
                if capture && latest.lock().unwrap_or_else(|e| e.into_inner()).id == id {
                    let selection = selected_text(automation).unwrap_or_else(|error| {
                        crate::log!("Reading reply selection: {error:#}");
                        String::new()
                    });
                    latest
                        .lock()
                        .unwrap_or_else(|e| e.into_inner())
                        .capture(id, selection);
                }
                let current =
                    || latest.lock().unwrap_or_else(|e| e.into_inner()).revision == revision;
                if !current() {
                    continue;
                }
                if restore
                    && let Some(target) = &textbox
                    && let Err(error) = target.return_focus(automation, current)
                {
                    crate::log!("Returning to reply field: {error:#}");
                }
                let verdict = inspect_focus(automation).unwrap_or_else(|error| Verdict {
                    takes_text: true,
                    description: format!("unknown control ({error:#})"),
                    anchor: None,
                });
                if latest
                    .lock()
                    .unwrap_or_else(|e| e.into_inner())
                    .publish(revision, verdict)
                {
                    events.send(Event::Focus);
                }
            }
        }
    }
    if registered.is_ok()
        // SAFETY: remove the exact handler that was successfully registered.
        && let Err(error) = unsafe { automation.RemoveFocusChangedEventHandler(&handler) }
    {
        crate::log!("Removing focus handler: {error}");
    }
}

fn inspect_loop(requests: Receiver<Request>, latest: Shared, events: Events) -> Result<()> {
    // SAFETY: the new worker initializes COM once. All client interfaces
    // and the handler are released before CoUninitialize.
    unsafe {
        CoInitializeEx(None, COINIT_MULTITHREADED).ok()?;
        let start = || -> Result<()> {
            let automation: IUIAutomation =
                CoCreateInstance(&CUIAutomation8, None, CLSCTX_INPROC_SERVER)?;
            let timeouts: IUIAutomation2 = automation.cast()?;
            timeouts.SetConnectionTimeout(300)?;
            timeouts.SetTransactionTimeout(500)?;
            run(&automation, requests, latest, events);
            Ok(())
        };
        let result = start();
        CoUninitialize();
        result
    }
}

pub struct Focus {
    requests: Sender<Request>,
    latest: Shared,
    // Drop the sender first so the worker can finish and release COM.
    _worker: Worker,
}

impl Focus {
    pub fn new(events: Events) -> Result<Self> {
        let (requests, incoming) = bounded(16);
        let latest = Shared::default();
        let state = latest.clone();
        let worker = Worker::spawn("focus", move || {
            if let Err(error) = inspect_loop(incoming, state, events) {
                crate::log!("Initializing UI Automation: {error:#}");
            }
        })?;
        Ok(Self {
            requests,
            latest,
            _worker: worker,
        })
    }
    pub fn inspect(
        &mut self,
        id: u64,
        capture_selection: bool,
        return_to_text_box: bool,
    ) -> Result<()> {
        let revision = self
            .latest
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .begin(id, capture_selection);
        self.requests
            .try_send(Request::Inspect {
                id,
                revision,
                capture: capture_selection,
                restore: return_to_text_box,
            })
            .context("requesting focus inspection")
    }
    pub fn verdict(&self) -> Option<Verdict> {
        self.latest
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .verdict
            .clone()
    }
    pub fn finish(&mut self) -> String {
        self.latest
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .finish()
    }
    pub fn watch(&mut self, history_id: String, pasted_text: String) -> Result<()> {
        self.requests
            .try_send(Request::Watch {
                id: history_id,
                text: pasted_text,
            })
            .context("starting edit watch")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn native_edit_reads_are_limited_to_non_password_fields() -> Result<()> {
        use windows::{Win32::UI::WindowsAndMessaging::*, core::w};

        // UIA needs a responsive window on another thread. Both controls
        // stay hidden. Never query the real focused field in a test.
        let (send, handles) = bounded(1);
        let (stop, done) = bounded(1);
        let (closed, wait) = bounded(1);
        let owner = std::thread::spawn(move || -> Result<()> {
            // SAFETY: Only this thread pumps and destroys its windows.
            unsafe {
                let create = |style| {
                    CreateWindowExW(
                        Default::default(),
                        w!("EDIT"),
                        w!("example"),
                        WINDOW_STYLE(style),
                        0,
                        0,
                        120,
                        30,
                        None,
                        None,
                        None,
                        None,
                    )
                };
                let plain = create(0)?;
                let password = create(ES_PASSWORD as u32)?;
                send.send((plain.0 as isize, password.0 as isize))?;
                let deadline = Instant::now() + Duration::from_secs(5);
                let mut message = MSG::default();
                while done.recv_timeout(Duration::from_millis(1))
                    == Err(crossbeam_channel::RecvTimeoutError::Timeout)
                {
                    ensure!(Instant::now() < deadline, "UIA test timed out");
                    while PeekMessageW(&mut message, None, 0, 0, PM_REMOVE).as_bool() {
                        DispatchMessageW(&message);
                    }
                }
                DestroyWindow(password)?;
                DestroyWindow(plain)?;
            }
            closed.send(())?;
            Ok(())
        });
        let (plain, password) = handles.recv_timeout(Duration::from_secs(2))?;
        // SAFETY: Use only our test handles. Release all interfaces before
        // leaving the apartment and before signaling the owner to exit.
        unsafe {
            CoInitializeEx(None, COINIT_MULTITHREADED).ok()?;
            let inspect = || -> Result<()> {
                let client: IUIAutomation =
                    CoCreateInstance(&CUIAutomation8, None, CLSCTX_INPROC_SERVER)?;
                let normal = client.ElementFromHandle(HWND(plain as _))?;
                let secret = client.ElementFromHandle(HWND(password as _))?;
                assert!(is_text_box(&normal));
                assert_eq!(read_text(&normal).as_deref(), Some("example"));
                assert!(!is_text_box(&secret));
                assert_eq!(read_text(&secret), None);
                Ok(())
            };
            let result = inspect();
            CoUninitialize();
            result?;
        }
        stop.send(())?;
        wait.recv_timeout(Duration::from_secs(2))?;
        owner.join().expect("window owner panicked")
    }

    #[test]
    fn captured_quote_survives_a_hung_caret_query() {
        let mut state = Latest::default();
        state.begin(1, true);
        state.begin(1, false);
        state.capture(1, "quote".into());
        assert_eq!(state.finish(), "quote");
        state.begin(2, true);
        state.capture(1, "stale".into());
        assert!(state.finish().is_empty());
    }

    #[test]
    fn expired_reply_inspection_cannot_return_focus_after_delivery() {
        let mut state = Latest::default();
        state.begin(1, true);
        let up = state.begin(1, false);
        state.finish();
        assert_ne!(up, state.revision);
        let verdict = Verdict {
            description: "late".into(),
            takes_text: true,
            anchor: None,
        };
        state.capture(1, "old".into());
        assert!(!state.publish(up, verdict));
        assert!(state.selection.is_empty());
    }

    #[test]
    fn a_release_keeps_its_own_selection_but_rejects_stale_verdicts() {
        let verdict = Verdict {
            description: "field".into(),
            takes_text: true,
            anchor: None,
        };
        let mut state = Latest::default();
        let down = state.begin(1, true);
        let up = state.begin(1, false);
        state.capture(1, "quoted".into());
        assert!(!state.publish(down, verdict.clone()));
        assert!(state.verdict.is_none());
        assert!(state.publish(up, verdict.clone()));
        assert_eq!(state.selection, "quoted");
        state.begin(2, false);
        state.capture(1, "old".into());
        assert!(!state.publish(up, verdict));
        assert!(state.selection.is_empty() && state.verdict.is_none());
    }
}
