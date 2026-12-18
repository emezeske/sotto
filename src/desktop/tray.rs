use anyhow::{Context, Result, ensure};
use std::{collections::VecDeque, io::Cursor, path::Path};
use windows::{
    Win32::{
        Foundation::{ERROR_FILE_NOT_FOUND, HWND, LPARAM, POINT, WPARAM},
        Graphics::Gdi::{
            BI_RGB, BITMAPINFO, BITMAPINFOHEADER, CreateBitmap, CreateDIBSection, DIB_RGB_COLORS,
            DeleteObject, HBITMAP,
        },
        System::Registry::{
            HKEY_CURRENT_USER, REG_SZ, RRF_RT_REG_SZ, RegDeleteKeyValueW, RegGetValueW,
            RegSetKeyValueW,
        },
        UI::{
            Shell::{
                NIF_ICON, NIF_MESSAGE, NIF_TIP, NIM_ADD, NIM_DELETE, NIM_MODIFY,
                NOTIFY_ICON_MESSAGE, NOTIFYICONDATAW, Shell_NotifyIconW, ShellExecuteW,
            },
            WindowsAndMessaging::*,
        },
    },
    core::{HSTRING, PCWSTR, w},
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Loading,
    Idle,
    Recording,
    Transcribing,
    Paused,
    Failed,
}

pub enum Action {
    Copy(usize),
    Pause,
    Login,
    OpenFolder,
    Quit,
    None,
}

const STATES: [State; 6] = [
    State::Loading,
    State::Idle,
    State::Recording,
    State::Transcribing,
    State::Paused,
    State::Failed,
];
const RED: [u8; 3] = [236, 42, 42];

impl State {
    fn look(self) -> ([u8; 3], &'static str) {
        match self {
            Self::Loading => ([90, 120, 170], "Sotto: loading models"),
            Self::Idle => ([150; 3], "Sotto: hold Right Ctrl to dictate"),
            Self::Recording => (RED, "Sotto: listening"),
            Self::Transcribing => ([240, 170, 30], "Sotto: transcribing"),
            Self::Paused => ([120; 3], "Sotto: paused"),
            Self::Failed => (
                [140, 60, 160],
                "Sotto: failed to start, see sotto.log in the data folder",
            ),
        }
    }
}

// Integrate the source pixels for each small icon pixel. Premultiply
// before averaging so transparent edges never pick up a dark fringe.
fn logo(side: usize) -> Result<Vec<[u8; 4]>> {
    let image = include_bytes!("../../assets/tray-icon.png");
    let mut reader = png::Decoder::new(Cursor::new(image)).read_info()?;
    let mut bytes = vec![
        0;
        reader
            .output_buffer_size()
            .context("tray image too large")?
    ];
    let info = reader.next_frame(&mut bytes)?;
    ensure!(
        info.color_type == png::ColorType::Rgba && info.bit_depth == png::BitDepth::Eight,
        "expected RGBA tray icon"
    );
    let (width, height) = (info.width as usize, info.height as usize);
    let longest = width.max(height);
    ensure!((1..=longest).contains(&side), "invalid tray size {side}");
    let scaled_width = (width * side / longest).max(1);
    let scaled_height = (height * side / longest).max(1);
    let mut pixels = vec![[0; 4]; side * side];
    for y in 0..scaled_height {
        let rows = y * height / scaled_height..(y + 1) * height / scaled_height;
        for x in 0..scaled_width {
            let columns = x * width / scaled_width..(x + 1) * width / scaled_width;
            let count = (rows.len() * columns.len()) as u64;
            let mut sums = [0_u64; 4];
            for row in rows.clone() {
                let begin = (row * width + columns.start) * 4;
                let end = (row * width + columns.end) * 4;
                for &[r, g, b, a] in bytes[begin..end].as_chunks::<4>().0 {
                    for (sum, channel) in sums.iter_mut().zip([r, g, b, 255]) {
                        *sum += u64::from(channel) * u64::from(a);
                    }
                }
            }
            let index = (y + (side - scaled_height) / 2) * side + x + (side - scaled_width) / 2;
            pixels[index] = sums.map(|sum| ((sum + count * 127) / (count * 255)) as u8);
        }
    }
    Ok(pixels)
}

// Retain neutral pixels and recolor only the red part of an antialiased edge.
// GDI expects premultiplied BGRA, including the opacity of the paused state.
fn tint([red, green, blue, alpha]: [u8; 4], state: State) -> [u8; 4] {
    let (color, _) = state.look();
    let intensity = (f32::from(red.saturating_sub(green.max(blue))) / f32::from(RED[0] - RED[1]))
        .min(f32::from(alpha) / 255.0);
    let fade = if state == State::Paused { 0.45 } else { 1.0 };
    let adjust = |channel: u8, index: usize| {
        let delta = f32::from(color[index]) - f32::from(RED[index]);
        ((f32::from(channel) + delta * intensity).clamp(0.0, f32::from(alpha)) * fade).round() as u8
    };
    [
        adjust(blue, 2),
        adjust(green, 1),
        adjust(red, 0),
        (f32::from(alpha) * fade).round() as u8,
    ]
}

struct Bitmap(HBITMAP);
impl Drop for Bitmap {
    fn drop(&mut self) {
        // SAFETY: a private, unselected bitmap with no other owner.
        if !unsafe { DeleteObject(self.0.into()) }.as_bool() {
            crate::log!("Deleting tray bitmap failed");
        }
    }
}

struct Icon(HICON);
impl Icon {
    fn create(side: usize, logo: &[[u8; 4]], state: State) -> Result<Self> {
        ensure!(
            side > 0 && side <= 1024 && logo.len() == side * side,
            "invalid icon dimensions"
        );
        let size = side as i32;
        let info = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: size,
                biHeight: -size,
                biPlanes: 1,
                biBitCount: 32,
                biCompression: BI_RGB.0,
                ..Default::default()
            },
            ..Default::default()
        };
        let mut bits = std::ptr::null_mut();
        // SAFETY: a top-down 32-bit DIB has exactly side * side RGBA-sized
        // pixels. CreateIconIndirect copies both bitmaps before they drop.
        unsafe {
            let color = Bitmap(CreateDIBSection(
                None,
                &info,
                DIB_RGB_COLORS,
                &mut bits,
                None,
                0,
            )?);
            ensure!(!bits.is_null(), "null tray bitmap");
            for (index, pixel) in logo.iter().enumerate() {
                bits.cast::<[u8; 4]>().add(index).write(tint(*pixel, state));
            }
            let mask_bytes = vec![0u8; side.div_ceil(16) * 2 * side];
            let mask = CreateBitmap(size, size, 1, 1, Some(mask_bytes.as_ptr().cast()));
            ensure!(!mask.is_invalid(), "creating tray mask");
            let mask = Bitmap(mask);
            Ok(Self(CreateIconIndirect(&ICONINFO {
                fIcon: true.into(),
                hbmColor: color.0,
                hbmMask: mask.0,
                ..Default::default()
            })?))
        }
    }
}

impl Drop for Icon {
    fn drop(&mut self) {
        // SAFETY: this object owns one non-shared icon.
        if let Err(error) = unsafe { DestroyIcon(self.0) } {
            crate::log!("Destroying tray icon: {error}");
        }
    }
}

fn label(text: &str) -> String {
    let collapsed = text.split_whitespace().collect::<Vec<_>>().join(" ");
    let mut short = collapsed.chars().take(60).collect::<String>();
    if short.len() < collapsed.len() {
        short.truncate(short.trim_end().len());
        short.push_str("...");
    }
    short.replace('&', "&&")
}

struct Menu(HMENU);
impl Drop for Menu {
    fn drop(&mut self) {
        // SAFETY: this popup has no parent menu and was not transferred.
        if let Err(error) = unsafe { DestroyMenu(self.0) } {
            crate::log!("Destroying tray menu: {error}");
        }
    }
}

pub struct Tray {
    data: NOTIFYICONDATAW,
    icons: Vec<Icon>,
    state: State,
}

impl Tray {
    pub fn new(window: HWND, message: u32) -> Result<Self> {
        // SAFETY: this metric takes no pointers.
        let side = usize::try_from(unsafe { GetSystemMetrics(SM_CXSMICON) })?;
        let pixels = logo(side)?;
        let icons = STATES
            .iter()
            .map(|&state| Icon::create(side, &pixels, state))
            .collect::<Result<_>>()?;
        let mut tray = Self {
            data: NOTIFYICONDATAW {
                cbSize: size_of::<NOTIFYICONDATAW>() as u32,
                hWnd: window,
                uID: 1,
                uFlags: NIF_ICON | NIF_MESSAGE | NIF_TIP,
                uCallbackMessage: message,
                ..Default::default()
            },
            icons,
            state: State::Loading,
        };
        tray.add()?;
        Ok(tray)
    }

    pub fn add(&mut self) -> Result<()> {
        self.update(NIM_ADD)
    }
    pub fn set(&mut self, state: State) -> Result<()> {
        self.state = state;
        self.update(NIM_MODIFY)
    }

    fn update(&mut self, operation: NOTIFY_ICON_MESSAGE) -> Result<()> {
        self.data.hIcon = self.icons[self.state as usize].0;
        self.data.szTip.fill(0);
        for (unit, value) in self
            .data
            .szTip
            .iter_mut()
            .zip(self.state.look().1.encode_utf16())
        {
            *unit = value;
        }
        // SAFETY: the window and icon are live and the struct has its full size.
        let updated = unsafe { Shell_NotifyIconW(operation, &self.data) }.as_bool();
        ensure!(updated, "updating tray icon failed");
        Ok(())
    }

    pub fn menu(&self, recent: &VecDeque<String>, paused: bool) -> Result<Action> {
        let checked = |flag| if flag { MF_CHECKED } else { MF_UNCHECKED };
        let login = starts_at_login()?;
        let owner = self.data.hWnd;
        // SAFETY: append copies each label. The menu is valid through the
        // synchronous selection, with command ids disjoint from text entries.
        unsafe {
            let menu = Menu(CreatePopupMenu()?);
            if recent.is_empty() {
                AppendMenuW(menu.0, MF_STRING | MF_GRAYED, 0, w!("No dictations yet"))?;
            }
            for (index, text) in recent.iter().enumerate() {
                AppendMenuW(menu.0, MF_STRING, 100 + index, &HSTRING::from(label(text)))?;
            }
            AppendMenuW(menu.0, MF_SEPARATOR, 0, PCWSTR::null())?;
            AppendMenuW(
                menu.0,
                MF_STRING | checked(paused),
                4,
                w!("Pause dictation"),
            )?;
            AppendMenuW(menu.0, MF_STRING | checked(login), 3, w!("Start at login"))?;
            AppendMenuW(menu.0, MF_STRING, 1, w!("Open data folder"))?;
            AppendMenuW(menu.0, MF_STRING, 2, w!("Quit Sotto"))?;
            let mut cursor = POINT::default();
            GetCursorPos(&mut cursor)?;
            if !SetForegroundWindow(owner).as_bool() {
                crate::log!("Tray menu could not become the foreground window");
            }
            let command = TrackPopupMenu(
                menu.0,
                TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                cursor.x,
                cursor.y,
                None,
                owner,
                None,
            )
            .0;
            PostMessageW(Some(owner), WM_NULL, WPARAM(0), LPARAM(0))?;
            Ok(match command {
                1 => Action::OpenFolder,
                2 => Action::Quit,
                3 => Action::Login,
                4 => Action::Pause,
                id if id >= 100 && ((id - 100) as usize) < recent.len() => {
                    Action::Copy((id - 100) as usize)
                }
                _ => Action::None,
            })
        }
    }
}
impl Drop for Tray {
    fn drop(&mut self) {
        // SAFETY: remove the tray registration before destroying its icons.
        if !unsafe { Shell_NotifyIconW(NIM_DELETE, &self.data) }.as_bool() {
            crate::log!("Removing tray icon failed");
        }
    }
}

const RUN: PCWSTR = w!("Software\\Microsoft\\Windows\\CurrentVersion\\Run");
const NAME: PCWSTR = w!("Sotto");

fn command() -> Result<Vec<u16>> {
    use std::os::windows::ffi::OsStrExt;
    let path = std::env::current_exe()?;
    Ok(std::iter::once(34)
        .chain(path.as_os_str().encode_wide())
        .chain([34, 0])
        .collect())
}

fn starts_at_login() -> Result<bool> {
    let mut data = [0u16; 1024];
    let mut bytes = size_of_val(&data) as u32;
    // SAFETY: the buffer size is in bytes and the value must be a string.
    let result = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            RUN,
            NAME,
            RRF_RT_REG_SZ,
            None,
            Some(data.as_mut_ptr().cast()),
            Some(&mut bytes),
        )
    };
    if result == ERROR_FILE_NOT_FOUND {
        return Ok(false);
    }
    result.ok()?;
    Ok(data.get(..bytes as usize / 2) == Some(command()?.as_slice()))
}

pub fn toggle_login() -> Result<()> {
    // SAFETY: operate only on Sotto's value in this user's login key.
    unsafe {
        if starts_at_login()? {
            RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN, NAME).ok()?;
        } else {
            let value = command()?;
            RegSetKeyValueW(
                HKEY_CURRENT_USER,
                RUN,
                NAME,
                REG_SZ.0,
                Some(value.as_ptr().cast()),
                size_of_val(value.as_slice()) as u32,
            )
            .ok()?;
        }
    }
    Ok(())
}

pub fn open_folder(path: &Path) -> Result<()> {
    // SAFETY: open only Sotto's local data folder, with no command arguments.
    let result = unsafe {
        ShellExecuteW(
            None,
            w!("open"),
            &HSTRING::from(path.as_os_str()),
            PCWSTR::null(),
            PCWSTR::null(),
            SW_SHOWNORMAL,
        )
    };
    ensure!(
        result.0 as isize > 32,
        "could not open {} ({})",
        path.display(),
        result.0 as isize
    );
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recent_menu_labels_are_short_single_lines() {
        assert_eq!(
            label("  first line\n\nsecond\tline  "),
            "first line second line"
        );
        assert_eq!(label("salt & pepper"), "salt && pepper");
        assert_eq!(label(&"a".repeat(100)), format!("{}...", "a".repeat(60)));
        assert_eq!(label(&"b".repeat(60)), "b".repeat(60));
        assert_eq!(label(&"🎵".repeat(61)), format!("{}...", "🎵".repeat(60)));
    }

    #[test]
    fn every_state_has_a_native_icon_and_bounded_tip() -> Result<()> {
        let pixels = logo(24)?;
        assert_eq!(pixels.len(), 24 * 24);
        for (index, state) in STATES.into_iter().enumerate() {
            assert_eq!(index, state as usize);
            assert!(state.look().1.encode_utf16().count() < 128);
            assert_eq!(
                tint([236, 42, 42, 255], state)[3],
                if state == State::Paused { 115 } else { 255 }
            );
            let _icon = Icon::create(24, &pixels, state)?;
        }
        assert_eq!(tint([236, 42, 42, 255], State::Idle), [150, 150, 150, 255]);
        Ok(())
    }
}
