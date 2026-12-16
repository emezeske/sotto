#pragma once

#include <windows.h>

#include <chrono>
#include <optional>
#include <string>

#include "popup_style.h"

namespace sotto {

// The strip shown during a dictation: "Listening", pulsing slowly, until
// there is text; then the decoded text, with the phrase still being spoken
// in grey after it. It sits just above where the user is typing when that
// is known, and at the bottom of the screen otherwise. It never takes focus
// and lets clicks through, so the user's text box keeps the keyboard. UI
// thread only.
class LiveOverlay {
 public:
  // owner is the app's main window; see popup_style.h.
  LiveOverlay(HINSTANCE instance, HWND owner);
  ~LiveOverlay();

  LiveOverlay(const LiveOverlay&) = delete;
  LiveOverlay& operator=(const LiveOverlay&) = delete;
  LiveOverlay(LiveOverlay&&) = delete;
  LiveOverlay& operator=(LiveOverlay&&) = delete;

  // Starts a dictation. The overlay appears at PlaceNear, or at the bottom of
  // the screen if that has not come within a moment.
  void ShowListening();
  // Where the user is typing, in screen coordinates: a caret, a line or a
  // text box. Nothing means unknown.
  void PlaceNear(const std::optional<RECT>& anchor);
  void SetText(const std::string& final_text,
               const std::string& provisional_text);
  void Hide();

 private:
  static LRESULT CALLBACK WindowProcedure(HWND window,
                                          UINT message,
                                          WPARAM w_param,
                                          LPARAM l_param);
  void Layout();
  void Paint();
  void OnTimer(UINT_PTR timer);
  void UseMetricsFor(const PopupMetrics& metrics);

  HWND window_ = nullptr;
  PopupMetrics metrics_;
  HFONT font_ = nullptr;
  std::optional<RECT> anchor_;
  bool active_ = false;
  bool placed_ = false;
  std::wstring final_text_;
  std::wstring provisional_text_;
  std::chrono::steady_clock::time_point shown_at_;
  int text_height_ = 0;
};

}  // namespace sotto
