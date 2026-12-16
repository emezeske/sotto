#pragma once

#include <windows.h>
#include <shellapi.h>

#include <array>
#include <deque>
#include <string>

namespace sotto {

// The notification-area icon: the logo, tinted per state, and a menu of the
// latest dictations to copy. UI thread only.
class TrayIcon {
 public:
  enum class State {
    kLoading,
    kIdle,
    kRecording,
    kTranscribing,
    kFailed,
    kPaused
  };
  struct MenuChoice {
    enum class Kind {
      kNone,
      kCopyRecent,
      kTogglePause,
      kToggleStartAtLogin,
      kOpenDataFolder,
      kQuit
    };
    Kind kind = Kind::kNone;
    // Into the recent texts the menu was shown with, for kCopyRecent.
    size_t recent_index = 0;
  };

  TrayIcon(HWND window, UINT callback_message);
  ~TrayIcon();

  TrayIcon(const TrayIcon&) = delete;
  TrayIcon& operator=(const TrayIcon&) = delete;
  TrayIcon(TrayIcon&&) = delete;
  TrayIcon& operator=(TrayIcon&&) = delete;

  void SetState(State state);
  // Also called on the "TaskbarCreated" message: Explorer restarted and
  // forgot the icon.
  void Add();
  // Lists the recent texts, newest first, above the app's own commands,
  // whose checkboxes show paused and starts_at_login.
  MenuChoice ShowMenu(const std::deque<std::string>& recent,
                      bool starts_at_login,
                      bool paused);

 private:
  static constexpr auto kStateCount = 6;

  void Update(DWORD message);

  HWND window_;
  NOTIFYICONDATAW data_ = {};
  std::array<HICON, kStateCount> icons_ = {};
  State state_ = State::kLoading;
};

// A dictation as a one-line menu item: whitespace collapsed, long text cut
// short with an ellipsis, and '&' doubled so it is not read as a mnemonic.
[[nodiscard]] std::wstring RecentMenuLabel(const std::string& utf8_text);

}  // namespace sotto
