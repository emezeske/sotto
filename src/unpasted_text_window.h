#pragma once

#include <windows.h>

#include <string>

#include "popup_style.h"

namespace sotto {

// Shown when a dictation could not be pasted: the text, with Copy and Close
// buttons. It never takes focus, so after Copy the user's own window still
// has the keyboard and Ctrl+V pastes there. UI thread only.
class UnpastedTextWindow {
 public:
  // owner is the app's main window; see popup_style.h.
  UnpastedTextWindow(HINSTANCE instance, HWND owner);
  ~UnpastedTextWindow();

  UnpastedTextWindow(const UnpastedTextWindow&) = delete;
  UnpastedTextWindow& operator=(const UnpastedTextWindow&) = delete;
  UnpastedTextWindow(UnpastedTextWindow&&) = delete;
  UnpastedTextWindow& operator=(UnpastedTextWindow&&) = delete;

  void Show(const std::string& utf8_text);
  void Hide();

 private:
  enum class Button { kNone, kCopy, kClose };

  static LRESULT CALLBACK WindowProcedure(HWND window,
                                          UINT message,
                                          WPARAM w_param,
                                          LPARAM l_param);
  void Paint();
  [[nodiscard]] Button ButtonAt(POINT point) const;
  void OnMouseMove(POINT point);
  void OnClick(POINT point);
  void DrawButton(HDC dc,
                  const RECT& bounds,
                  const wchar_t* label,
                  bool accent,
                  bool hovered) const;

  HWND window_ = nullptr;
  PopupMetrics metrics_;
  HFONT font_ = nullptr;
  HFONT title_font_ = nullptr;
  std::string utf8_text_;
  std::wstring text_;
  RECT copy_button_ = {};
  RECT close_button_ = {};
  Button hovered_ = Button::kNone;
};

}  // namespace sotto
