#pragma once

#include <windows.h>

namespace sotto {

// Posted to the target window. The hook swallows no key, except Enter and Esc
// while watching all keys (see WatchAllKeys).
constexpr UINT kHotkeyDownMessage = WM_APP + 1;
constexpr UINT kHotkeyUpMessage = WM_APP + 2;
// Another key went down while the hotkey is held, or any key while watching
// all keys; its virtual key is the WPARAM.
constexpr UINT kOtherKeyMessage = WM_APP + 3;

// A low-level hook, because RegisterHotKey cannot report key-up. It must be
// installed from a thread that pumps messages, and its callback only posts:
// Windows silently removes a low-level hook whose callback is slow.
bool InstallKeyboardHook(HWND target, UINT hotkey_virtual_key);
void UninstallKeyboardHook();
// Forgets that the hotkey is held, after a key-up that never arrived (the
// secure desktop of a UAC prompt swallows it). Otherwise the next press would
// be taken for key repeat and ignored. Call from the hook's own thread.
void ForgetHotkeyHeld();
// While on, every key that goes down is reported, not only those pressed
// with the hotkey, and Enter and Esc are kept from the focused app: during a
// hands-free dictation they are Sotto's commands. Call from the hook's own
// thread.
void WatchAllKeys(bool watch);

}  // namespace sotto
