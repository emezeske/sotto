mod application;
mod audio;
mod deck;
mod focus;
mod keys;
mod paste;
mod popup;
mod tray;

use crate::{edits::EditEntry, gesture::Input, speech::live::Update};
use anyhow::{Result, ensure};
use crossbeam_channel::{Sender, unbounded};
use std::cell::{Cell, RefCell};
use windows::{
    Win32::{
        Foundation::*,
        System::{Com::*, Console::*, LibraryLoader::GetModuleHandleW, Threading::CreateMutexW},
        UI::{HiDpi::*, WindowsAndMessaging::*},
    },
    core::w,
};

const WAKE: u32 = WM_APP + 4;
const TRAY: u32 = WM_APP + 10;

enum Event {
    Speech(Update),
    Audio(bool),
    Clipboard,
    Focus,
    Edit(EditEntry),
    Key(Input, Option<deck::Address>),
    Deck(deck::Notice),
    Raw(u64),
    Tray,
    Taskbar,
    Timer(usize),
    Close,
}

#[derive(Clone)]
struct Events {
    window: isize,
    queue: Sender<Event>,
}

impl Events {
    fn send(&self, event: Event) {
        if self.queue.send(event).is_err() {
            return;
        }
        // SAFETY: The window is owned by the UI and outlives the workers.
        // No pointers are exchanged. A failed wake is retried by the timer.
        let wake =
            unsafe { PostMessageW(Some(HWND(self.window as _)), WAKE, WPARAM(0), LPARAM(0)) };
        if let Err(error) = wake {
            crate::log!("Posting to UI: {error}");
        }
    }
}

thread_local! {
    static UI:RefCell<Option<Sender<Event>>>=const{RefCell::new(None)};
    static TASKBAR:Cell<u32>=const{Cell::new(0)};
}

unsafe extern "system" fn procedure(window: HWND, message: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    // Popup menus and COM calls pump nested messages. Only the outer loop
    // mutates the application, never this potentially reentrant callback.
    let event = match message {
        WM_CLOSE => Some(Event::Close),
        WM_TIMER => Some(Event::Timer(w.0)),
        WAKE => return LRESULT(0),
        TRAY if matches!(
            l.0 as u16 as u32,
            WM_CONTEXTMENU | WM_LBUTTONUP | WM_RBUTTONUP
        ) =>
        {
            Some(Event::Tray)
        }
        WM_INPUT => match keys::raw(l) {
            Ok(count) => count.map(Event::Raw),
            Err(error) => {
                crate::log!("Raw keyboard input: {error:#}");
                None
            }
        },
        _ if TASKBAR.get() == message && message != 0 => Some(Event::Taskbar),
        keys::DICTATE | keys::REPLY => Some(Event::Key(
            Input::Down(if message == keys::REPLY {
                crate::gesture::Key::Reply
            } else {
                crate::gesture::Key::Dictate
            }),
            Some(deck::Address {
                window: w.0 as isize,
                token: l.0,
            }),
        )),
        _ => keys::input(message, w.0).map(|input| Event::Key(input, None)),
    };
    if let Some(event) = event {
        UI.with_borrow(|queue| {
            if let Some(queue) = queue
                && queue.send(event).is_err()
            {
                crate::log!("The UI queue has closed");
            }
        });
        if message != WM_INPUT {
            return LRESULT(0);
        }
    }
    // SAFETY: Forward the unmodified callback arguments. This also releases
    // the system's raw-input buffer for WM_INPUT.
    unsafe { DefWindowProcW(window, message, w, l) }
}

struct Instance(HANDLE);
impl Drop for Instance {
    fn drop(&mut self) {
        // SAFETY: Sole owner of the CreateMutex handle, held through flush.
        if let Err(error) = unsafe { CloseHandle(self.0) } {
            crate::log!("Closing instance guard: {error}");
        }
    }
}
struct Window(HWND);
impl Drop for Window {
    fn drop(&mut self) {
        // SAFETY: Workers and owned windows have already shut down.
        if let Err(error) = unsafe { DestroyWindow(self.0) } {
            crate::log!("Closing SottoWindow: {error}");
        }
        UI.with_borrow_mut(|queue| *queue = None);
    }
}

fn run_window() -> Result<()> {
    let directory = crate::data_directory()?;
    let console = std::env::args_os().any(|argument| argument == "--console");
    let (queue, inbox) = unbounded();
    UI.with_borrow_mut(|target| *target = Some(queue.clone()));
    // SAFETY: The registered class and window title are static, the class
    // belongs to this executable, and the procedure uses no borrowed pointer.
    let (instance, window) = unsafe {
        if console {
            AllocConsole()?;
            SetConsoleOutputCP(65001)?;
        }
        crate::open_log(directory.join("sotto.log"), console)?;
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)?;
        let instance = HINSTANCE(GetModuleHandleW(None)?.0);
        let taskbar = RegisterWindowMessageW(w!("TaskbarCreated"));
        ensure!(
            taskbar != 0,
            "Registering TaskbarCreated: {}",
            windows::core::Error::from_thread()
        );
        TASKBAR.set(taskbar);
        let class = WNDCLASSW {
            lpfnWndProc: Some(procedure),
            hInstance: instance,
            lpszClassName: w!("SottoWindow"),
            ..Default::default()
        };
        ensure!(
            RegisterClassW(&class) != 0,
            "Registering SottoWindow: {}",
            windows::core::Error::from_thread()
        );
        // Message-only windows miss Explorer's TaskbarCreated broadcast.
        let window = Window(CreateWindowExW(
            Default::default(),
            class.lpszClassName,
            w!("Sotto"),
            WS_OVERLAPPED,
            0,
            0,
            0,
            0,
            None,
            None,
            Some(instance),
            None,
        )?);
        (instance, window)
    };
    let events = Events {
        window: window.0.0 as isize,
        queue,
    };
    let app = application::Application::new(instance, window.0, directory, events)?;
    let result = app.pump(inbox);
    crate::log!("Stopped");
    result
}

pub fn run() -> Result<()> {
    // SAFETY: Check last error immediately after creation. No second
    // instance opens data files, captures audio or installs another hook.
    unsafe {
        let _guard = Instance(CreateMutexW(
            None,
            false,
            w!("Local\\Sotto.SingleInstance"),
        )?);
        if GetLastError() == ERROR_ALREADY_EXISTS {
            return Ok(());
        }
        CoInitializeEx(None, COINIT_APARTMENTTHREADED).ok()?;
        let result = run_window();
        CoUninitialize();
        result
    }
}

// Cargo may put a test executable in a different directory for each target.
// Explicitly load the correct ONNX Runtime before the delay-loaded C API.
// Otherwise the loader can pick System32's incompatible onnxruntime.dll.
pub(crate) fn load_speech_library() -> Result<()> {
    use windows::Win32::System::LibraryLoader::*;
    static LOADED: std::sync::OnceLock<Result<(), windows::core::Error>> =
        std::sync::OnceLock::new();
    #[cfg(test)]
    let directory = std::path::PathBuf::from(env!("SOTTO_RUNTIME"));
    #[cfg(not(test))]
    let directory = std::env::current_exe()?
        .parent()
        .ok_or_else(|| anyhow::anyhow!("Missing executable directory"))?
        .to_owned();
    LOADED
        .get_or_init(|| {
            for name in ["onnxruntime.dll", "sherpa-onnx-c-api.dll"] {
                let file = windows::core::HSTRING::from(directory.join(name).as_os_str());
                // SAFETY: Absolute paths to the packaged DLLs. Both remain
                // loaded through process exit, including all model shutdowns.
                unsafe {
                    LoadLibraryExW(
                        &file,
                        None,
                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32,
                    )?;
                }
            }
            Ok(())
        })
        .clone()?;
    Ok(())
}
