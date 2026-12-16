#include "keyboard_hook.h"

#include <bitset>

namespace sotto {

namespace {

// The hook procedure is a plain function, so its state is global. Only the
// thread that installed the hook touches it.
HHOOK hook = nullptr;
HWND hook_target = nullptr;
UINT hotkey = 0;
bool hotkey_held = false;
bool watching_all_keys = false;
// Keys whose key-down was swallowed, so that their key-up is too.
std::bitset<256> swallowed;

// Whether the event is kept from the focused app.
bool HandleKeyEvent(WPARAM message, const KBDLLHOOKSTRUCT& event) {
  // Our own Ctrl+V, and anything else synthesized, is not the user typing.
  if ((event.flags & LLKHF_INJECTED) != 0) {
    return false;
  }
  const auto is_down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
  const auto key = event.vkCode & 0xFFU;
  if (!is_down && swallowed.test(key)) {
    swallowed.reset(key);
    return true;
  }
  if (event.vkCode == hotkey) {
    // Key repeat sends more key-downs while held; only the first counts.
    if (is_down && !hotkey_held) {
      hotkey_held = true;
      PostMessageW(hook_target, kHotkeyDownMessage, 0, 0);
    } else if (!is_down && hotkey_held) {
      hotkey_held = false;
      PostMessageW(hook_target, kHotkeyUpMessage, 0, 0);
    }
    return false;
  }
  if (!is_down || !(hotkey_held || watching_all_keys)) {
    return false;
  }
  PostMessageW(hook_target, kOtherKeyMessage, event.vkCode, 0);
  // During a hands-free dictation, Enter and Esc are commands to Sotto: Enter
  // reaching the app first would send a chat message before the dictation
  // is pasted into it, and Esc might clear the box or close a panel.
  const auto is_command =
      event.vkCode == VK_RETURN || event.vkCode == VK_ESCAPE;
  if (watching_all_keys && is_command) {
    swallowed.set(key);
    return true;
  }
  return false;
}

LRESULT CALLBACK LowLevelKeyboardProcedure(int code,
                                           WPARAM w_param,
                                           LPARAM l_param) {
  if (code == HC_ACTION) {
    // A low-level keyboard hook receives its event as a pointer in LPARAM.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(l_param);
    if (HandleKeyEvent(w_param, event)) {
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, w_param, l_param);
}

}  // namespace

bool InstallKeyboardHook(HWND target, UINT hotkey_virtual_key) {
  hook_target = target;
  hotkey = hotkey_virtual_key;
  hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProcedure,
                           GetModuleHandleW(nullptr), 0);
  return hook != nullptr;
}

void ForgetHotkeyHeld() { hotkey_held = false; }

void WatchAllKeys(bool watch) { watching_all_keys = watch; }

void UninstallKeyboardHook() {
  if (hook != nullptr) {
    UnhookWindowsHookEx(hook);
    hook = nullptr;
  }
}

}  // namespace sotto
