#pragma once

#include <windows.h>

#include <chrono>
#include <optional>
#include <string>
#include <utility>

#include "popup_style.h"

namespace sotto {

// The overlay's final and provisional text, paced: text that only adds to
// the end of what is shown shows at once, but words already shown change at
// most once per kMinimumRewriteInterval, so a preview that keeps changing its
// mind does not flicker. A rewrite that comes sooner waits, and the newest
// waiting text shows when the interval is up.
class OverlayText {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto kMinimumRewriteInterval =
      std::chrono::milliseconds{500};

  void Clear();
  // True if the shown text changed; otherwise the text waits until
  // WaitingUntil(), replacing any older waiting text.
  bool Offer(std::wstring final_text,
             std::wstring provisional_text,
             Clock::time_point now);
  // Shows the waiting text; false if none was waiting.
  bool ShowWaiting(Clock::time_point now);
  [[nodiscard]] std::optional<Clock::time_point> WaitingUntil() const;

  [[nodiscard]] const std::wstring& Final() const { return final_; }
  [[nodiscard]] bool Empty() const {
    return final_.empty() && provisional_.empty();
  }
  // Final and provisional text as one, a space between them.
  [[nodiscard]] std::wstring Joined() const;

 private:
  void Show(std::wstring final_text,
            std::wstring provisional_text,
            bool rewrites,
            Clock::time_point now);

  std::wstring final_;
  std::wstring provisional_;
  std::optional<std::pair<std::wstring, std::wstring>> waiting_;
  Clock::time_point last_rewrite_;
};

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

  // Starts a dictation, or a reply to the selected text. The overlay appears
  // at PlaceNear, or at the bottom of the screen if that has not come within
  // a moment.
  void ShowListening(bool replying);
  // The dictation now ends only at a tap, not at a pause: says so while it
  // waits for speech.
  void ListenUntilTold();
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
  void ShowText();
  void UseMetricsFor(const PopupMetrics& metrics);

  HWND window_ = nullptr;
  PopupMetrics metrics_;
  HFONT font_ = nullptr;
  std::optional<RECT> anchor_;
  bool active_ = false;
  bool replying_ = false;
  bool until_told_ = false;
  bool placed_ = false;
  OverlayText text_;
  std::chrono::steady_clock::time_point shown_at_;
  int text_height_ = 0;
};

}  // namespace sotto
