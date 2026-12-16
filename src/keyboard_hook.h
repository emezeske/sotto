#pragma once

#include <windows.h>

namespace sotto {

// Posted to the target window. The hook never swallows a key.
constexpr UINT kHotkeyDownMessage = WM_APP + 1;
constexpr UINT kHotkeyUpMessage = WM_APP + 2;
constexpr UINT kOtherKeyWhileHotkeyHeldMessage = WM_APP + 3;

// A low-level hook, because RegisterHotKey cannot report key-up. It must be
// installed from a thread that pumps messages, and its callback only posts:
// Windows silently removes a low-level hook whose callback is slow.
bool InstallKeyboardHook(HWND target, UINT hotkey_virtual_key);
void UninstallKeyboardHook();
// Forgets that the hotkey is held, after a key-up that never arrived (the
// secure desktop of a UAC prompt swallows it). Otherwise the next press would
// be taken for key repeat and ignored. Call from the hook's own thread.
void ForgetHotkeyHeld();

}  // namespace sotto
