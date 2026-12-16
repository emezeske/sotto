#include "keyboard_hook.h"

#include <array>
#include <bitset>

#include "log.h"

namespace sotto {

namespace {

// The hook procedure is a plain function, so its state is global. Only the
// thread that installed the hook touches it.
HHOOK hook = nullptr;
HWND hook_target = nullptr;
// Indexed by Hotkey.
std::array<UINT, 2> hotkeys{};
std::array<bool, 2> hotkeys_held{};
bool watching_all_keys = false;
// Keys whose key-down was swallowed, so that their key-up is too.
std::bitset<256> swallowed;
// Every event the hook has been called with, injected ones included.
uint64_t events_seen_by_hook = 0;
HookWatchdog watchdog;

LRESULT CALLBACK LowLevelKeyboardProcedure(int code,
                                           WPARAM w_param,
                                           LPARAM l_param);

HHOOK SetHook() {
  return SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProcedure,
                           GetModuleHandleW(nullptr), 0);
}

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
  for (auto which = size_t{0}; which < hotkeys.size(); ++which) {
    if (event.vkCode != hotkeys[which]) {
      continue;
    }
    // Key repeat sends more key-downs while held; only the first counts.
    auto& held = hotkeys_held[which];
    if (is_down && !held) {
      held = true;
      PostMessageW(hook_target, kHotkeyDownMessage, which, 0);
    } else if (!is_down && held) {
      held = false;
      PostMessageW(hook_target, kHotkeyUpMessage, which, 0);
      // A Windows key let go alone opens the Start menu, and holding it
      // repeats its key-down, so the key-up is held back here and sent
      // again after a masking key.
      return which == static_cast<size_t>(Hotkey::kReply);
    }
    return false;
  }
  const auto hotkey_held = hotkeys_held[0] || hotkeys_held[1];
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
    ++events_seen_by_hook;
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

bool InstallKeyboardHook(HWND target,
                         UINT dictate_virtual_key,
                         UINT reply_virtual_key) {
  hook_target = target;
  hotkeys = {dictate_virtual_key, reply_virtual_key};
  hook = SetHook();
  return hook != nullptr;
}

void WatchForRemovedHook(HWND window) {
  // Generic desktop page, keyboard usage; delivered even when Sotto's window
  // is not in the foreground, which it never is.
  const auto device = RAWINPUTDEVICE{.usUsagePage = 0x01,
                                     .usUsage = 0x06,
                                     .dwFlags = RIDEV_INPUTSINK,
                                     .hwndTarget = window};
  if (RegisterRawInputDevices(&device, 1, sizeof(device)) == FALSE) {
    Log("Watching for a removed keyboard hook failed (error {})",
        GetLastError());
  }
}

void OnRawInput(LPARAM raw_input) {
  auto input = RAWINPUT{};
  auto size = UINT{sizeof(input)};
  // WM_INPUT carries its input handle in LPARAM.
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  const auto handle = reinterpret_cast<HRAWINPUT>(raw_input);
  const auto copied =
      GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER));
  if (copied == static_cast<UINT>(-1) ||
      input.header.dwType != RIM_TYPEKEYBOARD ||
      (input.data.keyboard.Flags & RI_KEY_BREAK) != 0) {
    return;
  }
  if (!watchdog.HookMissed(events_seen_by_hook)) {
    return;
  }
  // Key-ups that arrived while the hook was gone are not coming again.
  swallowed.reset();
  // The old handle is invalid if Windows removed it; unhooking it then
  // fails, harmlessly.
  if (hook != nullptr) {
    UnhookWindowsHookEx(hook);
  }
  hook = SetHook();
  if (hook == nullptr) {
    Log("The keyboard hook stopped receiving keys, and reinstalling it "
        "failed (error {})",
        GetLastError());
    return;
  }
  Log("The keyboard hook stopped receiving keys (Windows removes a hook it "
      "judges slow); reinstalled it");
}

bool HookWatchdog::HookMissed(uint64_t hook_event_count) {
  if (hook_event_count != last_hook_event_count_) {
    last_hook_event_count_ = hook_event_count;
    misses_ = 0;
    return false;
  }
  ++misses_;
  if (misses_ < kMissesBeforeReinstall) {
    return false;
  }
  misses_ = 0;
  return true;
}

void ForgetHotkeyHeld() { hotkeys_held = {}; }

void WatchAllKeys(bool watch) { watching_all_keys = watch; }

void UninstallKeyboardHook() {
  if (hook != nullptr) {
    UnhookWindowsHookEx(hook);
    hook = nullptr;
  }
}

}  // namespace sotto
