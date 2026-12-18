use crate::gesture::{Input, Key};
use anyhow::{Result, ensure};
use std::cell::Cell;
use windows::Win32::{
    Foundation::*,
    UI::{
        Input::{KeyboardAndMouse::*, *},
        WindowsAndMessaging::*,
    },
};

pub const DOWN: u32 = WM_APP + 1;
pub const UP: u32 = WM_APP + 2;
pub const OTHER: u32 = WM_APP + 3;

pub fn code(key: Key) -> u16 {
    match key {
        Key::Dictate => VK_RCONTROL.0,
        Key::Reply => VK_RWIN.0,
    }
}
fn held(key: u16) -> bool {
    // SAFETY: A virtual key code is a value, no pointers are involved.
    unsafe { GetAsyncKeyState(key.into()) < 0 }
}
pub fn pressed(key: Key) -> bool {
    held(code(key))
}
pub fn modifier() -> bool {
    // Shift+Ctrl+V can open Markdown preview. Win/Alt can also change
    // either the paste or the trailing Enter.
    [VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN]
        .into_iter()
        .any(|key| held(key.0))
}

pub fn input(message: u32, value: usize) -> Option<Input> {
    let key = if value == 0 { Key::Dictate } else { Key::Reply };
    match message {
        DOWN => Some(Input::Down(key)),
        UP => Some(Input::Up(key)),
        OTHER => Some(match VIRTUAL_KEY(value as u16) {
            VK_RETURN => Input::Enter,
            VK_ESCAPE => Input::Escape,
            _ => Input::Other,
        }),
        _ => None,
    }
}

#[derive(Default, Clone, Copy)]
struct Keyboard {
    window: HWND,
    held: [bool; 2],
    commands: [bool; 2],
    watch: bool,
    events: u64,
    post_failed: bool,
}

impl Keyboard {
    fn key(
        &mut self,
        key: VIRTUAL_KEY,
        down: bool,
        injected: bool,
    ) -> (Option<(u32, usize)>, bool) {
        self.events = self.events.wrapping_add(1);
        // Our Ctrl+V and synthetic Windows key release are not user input.
        if injected {
            return (None, false);
        }
        for (index, hotkey) in [VK_RCONTROL, VK_RWIN].into_iter().enumerate() {
            if key != hotkey {
                continue;
            }
            if self.held[index] == down {
                return (None, false);
            }
            self.held[index] = down;
            // Suppress only the Windows key-up. Release it on the UI thread
            // after an unassigned key to keep the Start menu closed.
            return (
                Some((if down { DOWN } else { UP }, index)),
                !down && key == VK_RWIN,
            );
        }
        for (index, command) in [VK_RETURN, VK_ESCAPE].into_iter().enumerate() {
            if key != command {
                continue;
            }
            // Swallow repeats through the matching up, even if the command
            // ended hands-free mode on its first down.
            if self.commands[index] {
                self.commands[index] = down;
                return (None, true);
            }
            if down && self.watch {
                self.commands[index] = true;
                return (Some((OTHER, key.0 as usize)), true);
            }
        }
        if down && (self.watch || self.held.contains(&true)) {
            return (Some((OTHER, key.0 as usize)), false);
        }
        (None, false)
    }
}

// WH_KEYBOARD_LL always invokes the installer thread. A Cell avoids a
// mutex or a mutable reference across calls back into Windows.
thread_local! {static KEYBOARD:Cell<Keyboard>=Cell::new(Keyboard::default());}

unsafe extern "system" fn callback(code: i32, w: WPARAM, l: LPARAM) -> LRESULT {
    if code == HC_ACTION as i32 {
        // SAFETY: WH_KEYBOARD_LL supplies this structure for HC_ACTION.
        let event = unsafe { &*(l.0 as *const KBDLLHOOKSTRUCT) };
        let swallow = KEYBOARD.with(|slot| {
            let mut keyboard = slot.get();
            let (post, swallow) = keyboard.key(
                VIRTUAL_KEY(event.vkCode as u16),
                matches!(w.0 as u32, WM_KEYDOWN | WM_SYSKEYDOWN),
                event.flags.contains(LLKHF_INJECTED),
            );
            if let Some((message, value)) = post {
                // SAFETY: Scalar payload only. Never log or wait in the hook.
                if unsafe { PostMessageW(Some(keyboard.window), message, WPARAM(value), LPARAM(0)) }
                    .is_err()
                {
                    keyboard.post_failed = true;
                    slot.set(keyboard);
                    return false;
                }
            }
            slot.set(keyboard);
            swallow
        });
        if swallow {
            return LRESULT(1);
        }
    }
    // SAFETY: Unhandled events continue unchanged down the hook chain.
    unsafe { CallNextHookEx(None, code, w, l) }
}

pub fn watch(all: bool) {
    KEYBOARD.with(|slot| {
        slot.set(Keyboard {
            watch: all,
            ..slot.get()
        })
    });
}
pub fn forget() {
    KEYBOARD.with(|slot| {
        slot.set(Keyboard {
            held: [false; 2],
            ..slot.get()
        })
    });
}

#[derive(Default)]
struct Watchdog {
    previous: u64,
    misses: u8,
}
impl Watchdog {
    fn missed(&mut self, count: u64) -> bool {
        if count != self.previous {
            self.previous = count;
            self.misses = 0;
            return false;
        }
        self.misses += 1;
        if self.misses < 5 {
            return false;
        }
        self.misses = 0;
        true
    }
}

pub struct Hook {
    instance: HINSTANCE,
    handle: Option<HHOOK>,
    watchdog: Watchdog,
}

impl Hook {
    pub fn new(instance: HINSTANCE, window: HWND) -> Result<Self> {
        KEYBOARD.with(|slot| {
            slot.set(Keyboard {
                window,
                ..Default::default()
            })
        });
        let mut hook = Self {
            instance,
            handle: None,
            watchdog: Watchdog::default(),
        };
        hook.install()?;
        let keyboard = RAWINPUTDEVICE {
            usUsagePage: 1,
            usUsage: 6,
            dwFlags: RIDEV_INPUTSINK,
            hwndTarget: window,
        };
        // SAFETY: Register the keyboard usage for this live top-level window.
        unsafe {
            RegisterRawInputDevices(&[keyboard], size_of::<RAWINPUTDEVICE>() as u32)?;
        }
        Ok(hook)
    }
    fn install(&mut self) -> Result<()> {
        self.remove();
        // SAFETY: Static callback in the main executable. Hook removed
        // before either the destination window or thread goes away.
        self.handle = Some(unsafe {
            SetWindowsHookExW(WH_KEYBOARD_LL, Some(callback), Some(self.instance), 0)?
        });
        Ok(())
    }
    fn remove(&mut self) {
        if let Some(handle) = self.handle.take() {
            // SAFETY: A removed hook may already have an invalid handle.
            if let Err(error) = unsafe { UnhookWindowsHookEx(handle) } {
                crate::log!("Unhooking keyboard: {error}");
            }
        }
    }
    pub fn check(&mut self, count: u64) -> Result<()> {
        if self.watchdog.missed(count) {
            // Key-ups from the missing interval will never be delivered.
            KEYBOARD.with(|slot| {
                slot.set(Keyboard {
                    held: [false; 2],
                    commands: [false; 2],
                    ..slot.get()
                })
            });
            self.install()?;
            crate::log!("The keyboard hook stopped receiving keys; reinstalled it");
        }
        Ok(())
    }
    pub fn check_post(&self) -> Result<()> {
        let failed = KEYBOARD.with(|slot| slot.get().post_failed);
        ensure!(!failed, "The keyboard hook could not post a key event");
        Ok(())
    }
}
impl Drop for Hook {
    fn drop(&mut self) {
        self.remove();
    }
}

pub fn raw(l: LPARAM) -> Result<Option<u64>> {
    let mut packet = RAWINPUT::default();
    let mut size = size_of::<RAWINPUT>() as u32;
    // SAFETY: WM_INPUT's handle is consumed before DefWindowProcW frees it.
    // Inspect the keyboard union member only for a keyboard packet.
    unsafe {
        let copied = GetRawInputData(
            HRAWINPUT(l.0 as _),
            RID_INPUT,
            Some((&raw mut packet).cast()),
            &mut size,
            size_of::<RAWINPUTHEADER>() as u32,
        );
        ensure!(
            copied != u32::MAX,
            "Reading raw input: {}",
            windows::core::Error::from_thread()
        );
        if packet.header.dwType != RIM_TYPEKEYBOARD.0
            || packet.data.keyboard.Flags & RI_KEY_BREAK as u16 != 0
        {
            return Ok(None);
        }
    }
    Ok(Some(KEYBOARD.with(|slot| slot.get().events)))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn watchdog_threshold_and_reset() {
        let mut watchdog = Watchdog::default();
        for count in 1..=100 {
            assert!(!watchdog.missed(count));
        }
        for _ in 0..4 {
            assert!(!watchdog.missed(100));
        }
        assert!(!watchdog.missed(101));
        for _ in 0..4 {
            assert!(!watchdog.missed(101));
        }
        assert!(watchdog.missed(101));
        assert!(!watchdog.missed(101));
    }
    #[test]
    fn injected_repeat_chord_and_masking() {
        let mut keys = Keyboard::default();
        assert_eq!(keys.key(VK_RWIN, true, true), (None, false));
        assert_eq!(keys.key(VK_RWIN, true, false), (Some((DOWN, 1)), false));
        assert_eq!(keys.key(VK_RWIN, true, false), (None, false));
        assert_eq!(keys.key(VK_V, true, false), (Some((OTHER, 86)), false));
        assert_eq!(keys.key(VK_RWIN, false, false), (Some((UP, 1)), true));
        assert_eq!(keys.key(VK_RWIN, false, true), (None, false));
        assert_eq!(keys.key(VK_RCONTROL, true, false), (Some((DOWN, 0)), false));
        assert_eq!(keys.key(VK_RCONTROL, false, false), (Some((UP, 0)), false));
    }
    #[test]
    fn swallowing_is_paired_even_after_mode_change() {
        for key in [VK_ESCAPE, VK_RETURN] {
            let mut keys = Keyboard {
                watch: true,
                ..Default::default()
            };
            assert_eq!(
                keys.key(key, true, false),
                (Some((OTHER, key.0 as usize)), true)
            );
            keys.watch = false;
            assert_eq!(keys.key(key, true, false), (None, true));
            assert_eq!(keys.key(key, false, false), (None, true));
            assert_eq!(keys.key(key, true, false), (None, false));
        }
    }
}
