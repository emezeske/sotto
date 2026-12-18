use super::paste;
use anyhow::{Result, ensure};
use std::{
    cell::RefCell,
    collections::HashMap,
    time::{Duration, Instant},
};
use windows::{
    Win32::{
        Foundation::*,
        Graphics::{Dwm::*, Gdi::*},
        UI::{HiDpi::*, Input::KeyboardAndMouse::*, WindowsAndMessaging::*},
    },
    core::{PCWSTR, w},
};

const TEXT: COLORREF = COLORREF(0xf0f0f0);
const REWRITE: Duration = Duration::from_millis(500);
const TITLE: &str = "Couldn't paste this. Copy it, then paste with Ctrl+V.";

#[derive(Default)]
struct Words {
    stable: String,
    joined: String,
}
impl Words {
    fn new(stable: String, preview: String) -> Self {
        let joined = if stable.is_empty() {
            preview
        } else if preview.is_empty() {
            stable.clone()
        } else {
            format!("{stable} {preview}")
        };
        Self { stable, joined }
    }
}

#[derive(Default)]
struct Display {
    words: Words,
    waiting: Option<Words>,
    next_rewrite: Duration,
}
impl Display {
    fn offer(&mut self, words: Words, now: Duration) -> bool {
        // Additions and newly stable prefixes show immediately. Throttle
        // changes to existing words so a wavering preview does not flicker.
        if !words.joined.starts_with(&self.words.joined) {
            if now < self.next_rewrite {
                self.waiting = Some(words);
                return false;
            }
            self.next_rewrite = now + REWRITE;
        }
        self.waiting = None;
        self.words = words;
        true
    }
    fn tick(&mut self, now: Duration) -> bool {
        if now >= self.next_rewrite
            && let Some(words) = self.waiting.take()
        {
            return self.offer(words, now);
        }
        false
    }
}

struct Metrics {
    work: RECT,
    scale: f32,
}

impl Metrics {
    fn new(anchor: Option<RECT>) -> Result<Self> {
        // SAFETY: Monitor lookup returns a borrowed handle. The output
        // structures are initialized with the exact sizes Win32 expects.
        unsafe {
            let monitor = match anchor {
                Some(area) => MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST),
                None => MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY),
            };
            let mut info = MONITORINFO {
                cbSize: size_of::<MONITORINFO>() as u32,
                ..Default::default()
            };
            GetMonitorInfoW(monitor, &mut info).ok()?;
            let mut dpi = 0;
            GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &mut dpi, &mut 0)?;
            Ok(Self {
                work: info.rcWork,
                scale: dpi as f32 / 96.,
            })
        }
    }
    fn px(&self, dips: i32) -> i32 {
        (dips as f32 * self.scale).round() as i32
    }
    fn width(&self, maximum: i32, percent: i32) -> i32 {
        self.px(maximum)
            .min((self.work.right - self.work.left) * percent / 100)
    }
    fn bottom(&self, width: i32, height: i32) -> RECT {
        let left = self.work.left + (self.work.right - self.work.left - width) / 2;
        let bottom = self.work.bottom - self.px(56);
        RECT {
            left,
            top: bottom - height,
            right: left + width,
            bottom,
        }
    }
    fn bounds(&self, anchor: Option<RECT>, width: i32, wanted: i32, minimum: i32) -> RECT {
        let work = self.work;
        let Some(anchor) = anchor else {
            let room = self.bottom(width, 0).bottom - work.top - self.px(24);
            return self.bottom(width, wanted.min(room).max(minimum));
        };
        let gap = self.px(6);
        let left = (anchor.left - self.px(12)).clamp(work.left, work.right - width);
        let above = anchor.top - gap - work.top;
        let below = work.bottom - anchor.bottom - gap;
        let (top, height) = if wanted <= above || above >= below {
            let height = wanted.min(above).max(minimum);
            (anchor.top - gap - height, height)
        } else {
            (anchor.bottom + gap, wanted.min(below).max(minimum))
        };
        let top = top.clamp(work.top, (work.bottom - height).max(work.top));
        RECT {
            left,
            top,
            right: left + width,
            bottom: top + height,
        }
    }
}

struct Object(HGDIOBJ);
impl Drop for Object {
    fn drop(&mut self) {
        // SAFETY: Created GDI objects are deselected before this owner drops.
        if !unsafe { DeleteObject(self.0) }.as_bool() {
            crate::log!("Deleting GDI object failed");
        }
    }
}
fn select<T>(dc: HDC, object: HGDIOBJ, draw: impl FnOnce() -> Result<T>) -> Result<T> {
    // SAFETY: Only valid fonts, brushes and pens are passed. Restore even
    // when a nested drawing call fails.
    unsafe {
        let previous = SelectObject(dc, object);
        ensure!(!previous.is_invalid(), "Selecting GDI object");
        let result = draw();
        ensure!(
            !SelectObject(dc, previous).is_invalid(),
            "Restoring GDI object"
        );
        result
    }
}
fn font<T>(dc: HDC, size: i32, draw: impl FnOnce(i32) -> Result<T>) -> Result<T> {
    // SAFETY: The font is owned locally and selected only within the closure.
    unsafe {
        let handle = CreateFontW(
            -size,
            0,
            0,
            0,
            FW_NORMAL.0 as i32,
            0,
            0,
            0,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH.0 as u32,
            w!("Segoe UI"),
        );
        ensure!(!handle.is_invalid(), "Creating popup font");
        let font = Object(handle.into());
        select(dc, font.0, || {
            let mut metrics = TEXTMETRICW::default();
            GetTextMetricsW(dc, &mut metrics).ok()?;
            draw(metrics.tmHeight)
        })
    }
}

fn draw_text(
    dc: HDC,
    text: &str,
    color: COLORREF,
    mut area: RECT,
    flags: DRAW_TEXT_FORMAT,
) -> Result<i32> {
    let mut wide: Vec<u16> = text.encode_utf16().collect();
    // SAFETY: DrawText receives the exact slice length. DT_MODIFYSTRING is
    // never set, so no extra terminator space is needed.
    unsafe {
        ensure!(
            SetTextColor(dc, color).0 != CLR_INVALID,
            "Setting popup text color"
        );
        let height = DrawTextW(dc, &mut wide, &mut area, flags | DT_NOPREFIX);
        ensure!(height > 0, "Drawing popup text");
        Ok(height)
    }
}

struct Surface {
    dc: HDC,
    bitmap: HBITMAP,
    previous: HGDIOBJ,
    width: i32,
    height: i32,
}

impl Surface {
    fn new(width: i32, height: i32) -> Result<Self> {
        // SAFETY: Use the display DC for a full-color compatible bitmap.
        // The memory DC and selected bitmap share this owner's lifetime.
        unsafe {
            let screen = GetDC(None);
            ensure!(!screen.is_invalid(), "Opening display DC");
            let bitmap = CreateCompatibleBitmap(screen, width, height);
            if ReleaseDC(None, screen) == 0 {
                crate::log!("Releasing display DC failed");
            }
            ensure!(!bitmap.is_invalid(), "Creating popup bitmap");
            let mut surface = Self {
                dc: CreateCompatibleDC(None),
                bitmap,
                previous: HGDIOBJ::default(),
                width,
                height,
            };
            let dc = surface.dc;
            ensure!(!dc.is_invalid(), "Creating memory DC");
            surface.previous = SelectObject(dc, bitmap.into());
            ensure!(!surface.previous.is_invalid(), "Selecting popup bitmap");
            let brush = CreateSolidBrush(COLORREF(0x202020));
            ensure!(!brush.is_invalid(), "Creating popup background");
            let _brush = Object(brush.into());
            let area = RECT {
                right: width,
                bottom: height,
                ..Default::default()
            };
            ensure!(
                FillRect(dc, &area, brush) != 0 && SetBkMode(dc, TRANSPARENT) != 0,
                "Filling popup background"
            );
            Ok(surface)
        }
    }
}
impl Drop for Surface {
    fn drop(&mut self) {
        // SAFETY: No painting can be in progress while replacing the frame.
        unsafe {
            if !self.previous.is_invalid() && SelectObject(self.dc, self.previous).is_invalid() {
                crate::log!("Restoring bitmap failed");
            }
            if !self.dc.is_invalid() && !DeleteDC(self.dc).as_bool() {
                crate::log!("Deleting memory DC failed");
            }
            if !DeleteObject(self.bitmap.into()).as_bool() {
                crate::log!("Deleting popup bitmap failed");
            }
        }
    }
}

// Painting may re-enter synchronously from SetWindowPos. Expose only a
// completed offscreen frame to the window procedure, never a mutable app.
thread_local! {static FRAMES:RefCell<HashMap<isize,Surface>>=RefCell::new(HashMap::new());}

fn paint(window: HWND) -> Result<()> {
    // SAFETY: Each WM_PAINT gets a paired BeginPaint/EndPaint. The source
    // bitmap belongs to the same UI thread and remains selected throughout.
    unsafe {
        let mut paint = PAINTSTRUCT::default();
        let dc = BeginPaint(window, &mut paint);
        ensure!(!dc.is_invalid(), "BeginPaint");
        let result = FRAMES.with_borrow(|frames| {
            if let Some(frame) = frames.get(&(window.0 as isize)) {
                BitBlt(
                    dc,
                    0,
                    0,
                    frame.width,
                    frame.height,
                    Some(frame.dc),
                    0,
                    0,
                    SRCCOPY,
                )?;
            }
            Ok(())
        });
        EndPaint(window, &paint).ok()?;
        result
    }
}

unsafe extern "system" fn procedure(window: HWND, message: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    match message {
        WM_PAINT => {
            if let Err(error) = paint(window) {
                crate::log!("Popup paint: {error:#}");
            }
            LRESULT(0)
        }
        WM_ERASEBKGND => LRESULT(1),
        // Shutdown must reach the unowned main window and remove the tray.
        WM_CLOSE => LRESULT(0),
        WM_MOUSEACTIVATE => LRESULT(MA_NOACTIVATE as isize),
        // SAFETY: Forward the original callback arguments unchanged.
        _ => unsafe { DefWindowProcW(window, message, w, l) },
    }
}

struct Popup(HWND);
impl Popup {
    fn new(instance: HINSTANCE, owner: HWND, name: PCWSTR, overlay: bool) -> Result<Self> {
        // SAFETY: The class and cursor names are static, the owner outlives
        // both popups and no pointer to Rust state is stored in a window.
        unsafe {
            let class = WNDCLASSW {
                hInstance: instance,
                lpszClassName: name,
                lpfnWndProc: Some(procedure),
                hCursor: LoadCursorW(None, IDC_ARROW)?,
                ..Default::default()
            };
            ensure!(
                RegisterClassW(&class) != 0,
                "Registering popup: {}",
                windows::core::Error::from_thread()
            );
            let mut style = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
            if overlay {
                style |= WS_EX_LAYERED | WS_EX_TRANSPARENT;
            }
            let window = Self(CreateWindowExW(
                style,
                name,
                w!("Sotto"),
                WS_POPUP,
                0,
                0,
                0,
                0,
                Some(owner),
                None,
                Some(instance),
                None,
            )?);
            let round = DWMWCP_ROUND;
            if let Err(error) = DwmSetWindowAttribute(
                window.0,
                DWMWA_WINDOW_CORNER_PREFERENCE,
                (&raw const round).cast(),
                size_of_val(&round) as u32,
            ) {
                crate::log!("Rounding popup: {error}");
            }
            Ok(window)
        }
    }
    fn show(&self, bounds: RECT, frame: Surface, layered: bool) -> Result<()> {
        FRAMES.with_borrow_mut(|frames| frames.insert(self.0.0 as isize, frame));
        // SAFETY: The owned popup remains live across synchronous painting.
        // Compose once at alpha zero so the previous dictation cannot flash
        // for a frame when this popup reappears at a different size.
        unsafe {
            let appearing = layered && !IsWindowVisible(self.0).as_bool();
            if appearing {
                SetLayeredWindowAttributes(self.0, COLORREF(0), 0, LWA_ALPHA)?;
            }
            SetWindowPos(
                self.0,
                Some(HWND_TOPMOST),
                bounds.left,
                bounds.top,
                bounds.right - bounds.left,
                bounds.bottom - bounds.top,
                SWP_NOACTIVATE | SWP_SHOWWINDOW,
            )?;
            RedrawWindow(Some(self.0), None, None, RDW_INVALIDATE | RDW_UPDATENOW).ok()?;
            if appearing {
                if let Err(error) = DwmFlush() {
                    crate::log!("Composing popup: {error}");
                }
                SetLayeredWindowAttributes(self.0, COLORREF(0), 255, LWA_ALPHA)?;
            }
        }
        Ok(())
    }
    fn hide(&self) {
        // SAFETY: Live UI-owned window. The result is its prior visibility.
        let _ = unsafe { ShowWindow(self.0, SW_HIDE) };
        FRAMES.with_borrow_mut(|frames| frames.remove(&(self.0.0 as isize)));
    }
}
impl Drop for Popup {
    fn drop(&mut self) {
        self.hide();
        // SAFETY: The owner window is destroyed after all popups.
        if let Err(error) = unsafe { DestroyWindow(self.0) } {
            crate::log!("Closing popup: {error}");
        }
    }
}

pub struct Overlay {
    popup: Popup,
    anchor: Option<RECT>,
    placed: bool,
    started: Option<Instant>,
    replying: bool,
    until_told: bool,
    display: Display,
    hidden: bool,
    destination: Option<String>,
}
impl Overlay {
    pub fn new(instance: HINSTANCE, owner: HWND) -> Result<Self> {
        Ok(Self {
            popup: Popup::new(instance, owner, w!("SottoLiveOverlay"), true)?,
            anchor: None,
            placed: false,
            started: None,
            replying: false,
            until_told: false,
            display: Display::default(),
            hidden: false,
            destination: None,
        })
    }
    pub fn start(&mut self, replying: bool) {
        self.started = Some(Instant::now());
        self.replying = replying;
        self.hidden = false;
        self.destination = None;
        self.until_told = false;
        self.placed = false;
        self.anchor = None;
        self.display = Display::default();
    }
    pub fn deck(&mut self, hidden: bool, destination: Option<&str>) -> Result<()> {
        if hidden == self.hidden && destination == self.destination.as_deref() {
            return Ok(());
        }
        self.hidden = hidden;
        self.destination = destination.map(str::to_owned);
        if hidden {
            self.popup.hide();
            Ok(())
        } else {
            self.place(None)
        }
    }
    pub fn listen_until_told(&mut self) {
        self.until_told = true;
    }
    pub fn place(&mut self, anchor: Option<RECT>) -> Result<()> {
        self.placed = true;
        self.anchor = anchor;
        self.render()
    }
    pub fn hide(&mut self) {
        self.started = None;
        self.popup.hide();
    }
    pub fn partial(&mut self, stable: String, preview: String) -> Result<()> {
        if let Some(start) = self.started
            && self
                .display
                .offer(Words::new(stable, preview), start.elapsed())
            && self.placed
        {
            self.render()?;
        }
        Ok(())
    }
    pub fn tick(&mut self) -> Result<()> {
        let Some(start) = self.started else {
            return Ok(());
        };
        let elapsed = start.elapsed();
        let changed = self.display.tick(elapsed);
        if !self.placed && elapsed >= Duration::from_millis(200) {
            return self.place(None);
        }
        if self.placed && (changed || self.display.words.joined.is_empty()) {
            self.render()?;
        }
        Ok(())
    }
    fn render(&self) -> Result<()> {
        let Some(start) = self.started else {
            return Ok(());
        };
        if self.hidden {
            return Ok(());
        }
        let metrics = Metrics::new(self.anchor)?;
        let width = if self.anchor.is_some() {
            metrics.width(560, 45)
        } else {
            metrics.width(900, 60)
        };
        let padding = metrics.px(12);
        let named;
        let words = if let Some(label) = &self.destination {
            let words = &self.display.words;
            let prefix = format!("{label}\n");
            named = Words {
                stable: format!("{prefix}{}", words.stable),
                joined: format!(
                    "{prefix}{}",
                    if words.joined.is_empty() {
                        "Listening..."
                    } else {
                        &words.joined
                    }
                ),
            };
            &named
        } else {
            &self.display.words
        };
        let font_size = metrics.px(15);
        let mut area = RECT {
            left: padding,
            right: width - padding,
            top: padding,
            ..Default::default()
        };
        let measure = Surface::new(1, 1)?;
        let (line, text_height) = font(measure.dc, font_size, |line| {
            let height = if words.joined.is_empty() {
                line
            } else {
                draw_text(
                    measure.dc,
                    &words.joined,
                    TEXT,
                    area,
                    DT_CALCRECT | DT_WORDBREAK,
                )?
            };
            Ok((line, height))
        })?;
        let bounds = metrics.bounds(
            self.anchor,
            width,
            text_height + 2 * padding,
            line + 2 * padding,
        );
        let height = bounds.bottom - bounds.top;
        area.bottom = height - padding;
        let frame = Surface::new(width, height)?;
        let dc = frame.dc;
        font(dc, font_size, |_| {
            // SAFETY: Restrict glyphs to the content region of this memory DC.
            let clip =
                unsafe { IntersectClipRect(dc, area.left, area.top, area.right, area.bottom) };
            ensure!(clip.0 != 0, "Clipping overlay");
            if words.joined.is_empty() {
                let phase = start.elapsed().as_secs_f32() * std::f32::consts::TAU / 1.8;
                let level = (137.5 + 37.5 * phase.sin()).round() as u32;
                let mut label = String::from(if self.replying {
                    "Replying"
                } else {
                    "Listening"
                });
                if self.until_told {
                    label.push_str(" until you tap");
                }
                draw_text(dc, &label, COLORREF(level * 0x010101), area, DT_SINGLELINE)?;
            } else {
                // Scroll from the top and overdraw the stable prefix. Greedy
                // word wrapping places it on exactly the same glyphs.
                area.top = area.bottom - text_height;
                draw_text(dc, &words.joined, COLORREF(0x8c8c8c), area, DT_WORDBREAK)?;
                if !words.stable.is_empty() {
                    draw_text(dc, &words.stable, TEXT, area, DT_WORDBREAK)?;
                }
            }
            Ok(())
        })?;
        self.popup.show(bounds, frame, true)
    }
}

pub struct Recovery {
    title: String,
    popup: Popup,
    text: String,
    buttons: [RECT; 2],
    hover: Option<usize>,
}

impl Recovery {
    pub fn new(instance: HINSTANCE, owner: HWND) -> Result<Self> {
        Ok(Self {
            title: TITLE.into(),
            popup: Popup::new(instance, owner, w!("SottoUnpastedText"), false)?,
            text: String::new(),
            buttons: Default::default(),
            hover: None,
        })
    }
    pub fn hide(&mut self) {
        self.text.clear();
        self.popup.hide();
    }
    pub fn show(&mut self, text: String) -> Result<()> {
        self.hold(text, TITLE.into())
    }
    pub fn hold(&mut self, text: String, title: String) -> Result<()> {
        self.title = title;
        self.text = text;
        self.hover = None;
        self.render()
    }
    fn render(&mut self) -> Result<()> {
        let metrics = Metrics::new(None)?;
        let width = metrics.width(640, 50);
        let padding = metrics.px(14);
        let gap = metrics.px(8);
        let button = metrics.px(76);
        let button_height = metrics.px(28);
        let measure = Surface::new(1, 1)?;
        let title_height = font(measure.dc, metrics.px(12), Ok)?;
        let mut area = RECT {
            left: padding,
            right: width - padding,
            top: padding + title_height + gap,
            ..Default::default()
        };
        // Clip the display to six lines, keeping all the text for Copy.
        area.bottom = area.top
            + font(measure.dc, metrics.px(14), |line| {
                Ok(draw_text(
                    measure.dc,
                    &self.text,
                    TEXT,
                    area,
                    DT_CALCRECT | DT_WORDBREAK,
                )?
                .min(6 * line))
            })?;
        let height = area.bottom + gap + button_height + padding;
        let frame = Surface::new(width, height)?;
        let dc = frame.dc;
        font(dc, metrics.px(12), |_| {
            draw_text(
                dc,
                &self.title,
                COLORREF(0x969696),
                RECT {
                    top: padding,
                    bottom: padding + title_height,
                    ..area
                },
                DT_SINGLELINE,
            )
        })?;
        font(dc, metrics.px(14), |_| {
            draw_text(
                dc,
                &self.text,
                TEXT,
                area,
                DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL,
            )?;
            for (index, label) in ["Copy", "Close"].into_iter().enumerate() {
                let right = width - padding - if index == 0 { button + gap } else { 0 };
                let rect = RECT {
                    left: right - button,
                    right,
                    top: area.bottom + gap,
                    bottom: height - padding,
                };
                self.buttons[index] = rect;
                let hovered = self.hover == Some(index);
                let color = match (index, hovered) {
                    (0, _) => 0x3c3ce6,
                    (_, true) => 0x555555,
                    _ => 0x3c3c3c,
                };
                // SAFETY: Created brush and stock pen are selected only
                // during drawing. The stock object is borrowed from GDI.
                unsafe {
                    let fill = CreateSolidBrush(COLORREF(color));
                    ensure!(!fill.is_invalid(), "Creating button brush");
                    let brush = Object(fill.into());
                    select(dc, brush.0, || {
                        select(dc, GetStockObject(NULL_PEN), || {
                            let radius = metrics.px(6);
                            RoundRect(
                                dc,
                                rect.left,
                                rect.top,
                                rect.right,
                                rect.bottom,
                                radius,
                                radius,
                            )
                            .ok()?;
                            Ok(())
                        })
                    })?;
                    if index == 0 && hovered {
                        let outline = CreateSolidBrush(TEXT);
                        ensure!(!outline.is_invalid(), "Creating button outline");
                        let _outline = Object(outline.into());
                        ensure!(FrameRect(dc, &rect, outline) != 0, "Drawing button outline");
                    }
                }
                draw_text(
                    dc,
                    label,
                    TEXT,
                    rect,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                )?;
            }
            Ok(())
        })?;
        self.popup.show(metrics.bottom(width, height), frame, false)
    }
    pub fn handle(&mut self, message: &MSG) -> Result<()> {
        use windows::Win32::UI::Controls::WM_MOUSELEAVE;
        if message.hwnd != self.popup.0 || self.text.is_empty() {
            return Ok(());
        }
        let x = message.lParam.0 as i16 as i32;
        let y = (message.lParam.0 >> 16) as i16 as i32;
        let hit = self
            .buttons
            .iter()
            .position(|area| x >= area.left && x < area.right && y >= area.top && y < area.bottom);
        match message.message {
            WM_LBUTTONUP if hit.is_some() => {
                if hit == Some(0) {
                    paste::copy(self.popup.0, &self.text)?;
                }
                self.hide();
            }
            WM_MOUSEMOVE | WM_MOUSELEAVE => {
                let hover = if message.message == WM_MOUSELEAVE {
                    None
                } else {
                    hit
                };
                if message.message == WM_MOUSEMOVE {
                    // SAFETY: Shared system cursor. Leave tracking belongs to
                    // this UI thread's still-visible recovery window.
                    unsafe {
                        SetCursor(Some(LoadCursorW(
                            None,
                            if hit.is_some() { IDC_HAND } else { IDC_ARROW },
                        )?));
                        if hover != self.hover {
                            TrackMouseEvent(&mut TRACKMOUSEEVENT {
                                cbSize: size_of::<TRACKMOUSEEVENT>() as u32,
                                dwFlags: TME_LEAVE,
                                hwndTrack: self.popup.0,
                                ..Default::default()
                            })?;
                        }
                    }
                }
                if self.hover != hover {
                    self.hover = hover;
                    self.render()?;
                }
            }
            _ => {}
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn words(text: &str) -> Words {
        Words::new(String::new(), text.into())
    }
    fn ms(time: u64) -> Duration {
        Duration::from_millis(time)
    }
    fn rewritten() -> Display {
        let mut display = Display::default();
        assert!(display.offer(words("hello word"), ms(0)));
        assert!(display.offer(words("hello world"), ms(100)));
        display
    }
    #[test]
    fn only_newest_pending_rewrite_is_displayed() {
        let mut display = rewritten();
        assert!(!display.offer(words("hello there"), ms(200)));
        assert!(!display.offer(words("yellow world"), ms(300)));
        assert!(!display.tick(ms(599)));
        assert_eq!(display.words.joined, "hello world");
        assert!(display.tick(ms(600)));
        assert_eq!(display.words.joined, "yellow world");
        assert!(!display.tick(ms(610)));
        assert!(!display.offer(words("hello friend"), ms(700)));
        assert_eq!(display.next_rewrite, ms(1100));
        assert!(display.offer(words("hello there"), ms(1100)));
    }
    #[test]
    fn additions_and_reset_supersede_waiting_rewrites() {
        let mut display = rewritten();
        assert!(!display.offer(words("hello there"), ms(110)));
        assert!(display.offer(words("hello world how"), ms(120)));
        assert!(display.offer(Words::new("hello world how".into(), "are".into()), ms(130)));
        assert_eq!(display.words.stable, "hello world how");
        assert_eq!(display.words.joined, "hello world how are");
        assert!(!display.tick(ms(600)));
        assert!(!display.offer(words("good"), ms(150)));
        display = Display::default();
        assert!(display.offer(words("good"), ms(0)));
        assert!(display.offer(words("bad"), ms(1)));
        assert!(!display.tick(ms(610)));
    }
    #[test]
    fn flip_above_below_and_limit_overflow() {
        let metrics = Metrics {
            work: RECT {
                left: -1200,
                right: 0,
                top: 0,
                bottom: 1000,
            },
            scale: 1.5,
        };
        let mut anchor = RECT {
            left: -10,
            right: -8,
            top: 420,
            bottom: 440,
        };
        let bounds = metrics.bounds(Some(anchor), 500, 200, 50);
        assert_eq!((bounds.top, bounds.bottom, bounds.right), (211, 411, 0));
        let bounds = metrics.bounds(Some(anchor), 500, 2000, 50);
        assert_eq!((bounds.top, bounds.bottom), (449, 1000));
        anchor.top = 800;
        anchor.bottom = 820;
        let bounds = metrics.bounds(Some(anchor), 500, 2000, 50);
        assert_eq!((bounds.top, bounds.bottom), (0, 791));
        let bounds = metrics.bounds(None, 500, 2000, 50);
        assert_eq!((bounds.top, bounds.bottom), (36, 916));
    }
}
