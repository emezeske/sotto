#include "keyboard_hook.h"

namespace sotto {

namespace {

// The hook procedure is a plain function, so its state is global. Only the
// thread that installed the hook touches it.
HHOOK hook = nullptr;
HWND hook_target = nullptr;
UINT hotkey = 0;
bool hotkey_held = false;

void HandleKeyEvent(WPARAM message, const KBDLLHOOKSTRUCT& event) {
  // Our own Ctrl+V, and anything else synthesized, is not the user typing.
  if ((event.flags & LLKHF_INJECTED) != 0) {
    return;
  }
  const auto is_down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
  if (event.vkCode == hotkey) {
    // Key repeat sends more key-downs while held; only the first counts.
    if (is_down && !hotkey_held) {
      hotkey_held = true;
      PostMessageW(hook_target, kHotkeyDownMessage, 0, 0);
    } else if (!is_down && hotkey_held) {
      hotkey_held = false;
      PostMessageW(hook_target, kHotkeyUpMessage, 0, 0);
    }
    return;
  }
  if (is_down && hotkey_held) {
    PostMessageW(hook_target, kOtherKeyWhileHotkeyHeldMessage, event.vkCode, 0);
  }
}

LRESULT CALLBACK LowLevelKeyboardProcedure(int code,
                                           WPARAM w_param,
                                           LPARAM l_param) {
  if (code == HC_ACTION) {
    // A low-level keyboard hook receives its event as a pointer in LPARAM.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    HandleKeyEvent(w_param, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(l_param));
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

void UninstallKeyboardHook() {
  if (hook != nullptr) {
    UnhookWindowsHookEx(hook);
    hook = nullptr;
  }
}

}  // namespace sotto
