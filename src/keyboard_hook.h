#pragma once

#include <windows.h>

#include <cstdint>

namespace sotto {

// Posted to the target window, with the Hotkey as the WPARAM. The hook
// swallows no key, except Enter and Esc while watching all keys (see
// WatchAllKeys), and the reply hotkey's key-up, which the target must send
// again (TextInserter::ReleaseWithoutMenu) so the Start menu stays shut.
constexpr UINT kHotkeyDownMessage = WM_APP + 1;
constexpr UINT kHotkeyUpMessage = WM_APP + 2;

// Dictation pastes what was said; reply pastes the selected text as a quote
// first.
enum class Hotkey : WPARAM { kDictate = 0, kReply = 1 };
// Another key went down while the hotkey is held, or any key while watching
// all keys; its virtual key is the WPARAM.
constexpr UINT kOtherKeyMessage = WM_APP + 3;

// A low-level hook, because RegisterHotKey cannot report key-up. It must be
// installed from a thread that pumps messages, and its callback only posts:
// Windows silently removes a low-level hook whose callback is slow.
bool InstallKeyboardHook(HWND target,
                         UINT dictate_virtual_key,
                         UINT reply_virtual_key);
void UninstallKeyboardHook();
// Forgets that the hotkeys are held, after a key-up that never arrived (the
// secure desktop of a UAC prompt swallows it). Otherwise the next press would
// be taken for key repeat and ignored. Call from the hook's own thread.
void ForgetHotkeyHeld();
// While on, every key that goes down is reported, not only those pressed
// with the hotkey, and Enter and Esc are kept from the focused app: during a
// hands-free dictation they are Sotto's commands. Call from the hook's own
// thread.
void WatchAllKeys(bool watch);

// Windows silently removes a low-level hook it judges too slow, and nothing
// tells the program: Sotto would stop hearing the hotkey. Raw keyboard input
// is delivered whatever the hooks do, so key presses that raw input reports
// and the hook never sees mean the hook is gone. Registers the window for
// raw keyboard input, which arrives as WM_INPUT.
void WatchForRemovedHook(HWND window);
// Call for each WM_INPUT, from the hook's own thread. Reinstalls the hook,
// and logs it, once it has missed kMissesBeforeReinstall key presses in a
// row.
void OnRawInput(LPARAM raw_input);

// The decision OnRawInput makes, apart from Windows for testing.
class HookWatchdog {
 public:
  static constexpr int kMissesBeforeReinstall = 5;

  // For each key-down raw input reports, with the number of events the hook
  // has seen so far. True when the hook should be reinstalled.
  bool HookMissed(uint64_t hook_event_count);

 private:
  uint64_t last_hook_event_count_ = 0;
  int misses_ = 0;
};

}  // namespace sotto
