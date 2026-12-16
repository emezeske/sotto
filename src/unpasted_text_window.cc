#include "unpasted_text_window.h"

#include <windowsx.h>

#include <algorithm>

#include "log.h"
#include "text_encoding.h"
#include "text_inserter.h"

namespace sotto {

namespace {

constexpr auto kClassName = L"SottoUnpastedText";

constexpr auto kMaximumWidthDips = 640.0F;
constexpr auto kWidthFraction = 0.5F;
constexpr auto kPaddingDips = 14.0F;
constexpr auto kFontSizeDips = 14.0F;
constexpr auto kTitleSizeDips = 12.0F;
constexpr auto kGapDips = 8.0F;
constexpr auto kButtonWidthDips = 76.0F;
constexpr auto kButtonHeightDips = 28.0F;
constexpr auto kButtonRadiusDips = 6.0F;
// Longer text is clipped; Copy still copies all of it.
constexpr auto kMaximumLines = 6;

constexpr auto kTitle =
    L"Couldn't paste this. Copy it, then paste with Ctrl+V.";

}  // namespace

UnpastedTextWindow::UnpastedTextWindow(HINSTANCE instance, HWND owner) {
  auto existing = WNDCLASSEXW{};
  existing.cbSize = sizeof(existing);
  if (GetClassInfoExW(instance, kClassName, &existing) == 0) {
    auto window_class = WNDCLASSEXW{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = WindowProcedure;
    window_class.hInstance = instance;
    window_class.lpszClassName = kClassName;
    RegisterClassExW(&window_class);
  }
  window_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            kClassName, L"Sotto", WS_POPUP, 0, 0, 0, 0, owner,
                            nullptr, instance, this);
  if (window_ == nullptr) {
    Log("Unpasted text: creating the window failed (error {})", GetLastError());
    return;
  }
  RoundCorners(window_);
}

UnpastedTextWindow::~UnpastedTextWindow() {
  if (window_ != nullptr) {
    DestroyWindow(window_);
  }
  for (const auto font : {font_, title_font_}) {
    if (font != nullptr) {
      DeleteObject(font);
    }
  }
}

void UnpastedTextWindow::Show(const std::string& utf8_text) {
  if (window_ == nullptr) {
    return;
  }
  utf8_text_ = utf8_text;
  text_ = Widen(utf8_text);
  metrics_ = ForegroundMonitorMetrics();
  for (const auto font : {font_, title_font_}) {
    if (font != nullptr) {
      DeleteObject(font);
    }
  }
  font_ = CreatePopupFont(metrics_, kFontSizeDips, FW_NORMAL);
  title_font_ = CreatePopupFont(metrics_, kTitleSizeDips, FW_NORMAL);

  const auto work_width = metrics_.work_area.right - metrics_.work_area.left;
  const auto width = std::min(
      static_cast<int>(static_cast<float>(work_width) * kWidthFraction),
      metrics_.Pixels(kMaximumWidthDips));
  const auto padding = metrics_.Pixels(kPaddingDips);
  const auto gap = metrics_.Pixels(kGapDips);

  const auto dc = GetDC(window_);
  auto text_metrics = TEXTMETRICW{};
  auto previous_font = SelectObject(dc, title_font_);
  GetTextMetricsW(dc, &text_metrics);
  const auto title_height = static_cast<int>(text_metrics.tmHeight);
  SelectObject(dc, font_);
  GetTextMetricsW(dc, &text_metrics);
  const auto text_height =
      std::min(MeasureWrappedText(dc, text_, width - (2 * padding)),
               static_cast<int>(text_metrics.tmHeight) * kMaximumLines);
  SelectObject(dc, previous_font);
  ReleaseDC(window_, dc);

  const auto button_width = metrics_.Pixels(kButtonWidthDips);
  const auto button_height = metrics_.Pixels(kButtonHeightDips);
  const auto height = padding + title_height + gap + text_height + gap +
                      button_height + padding;
  const auto button_top = height - padding - button_height;
  close_button_ = RECT{width - padding - button_width, button_top,
                       width - padding, button_top + button_height};
  copy_button_ = RECT{close_button_.left - gap - button_width, button_top,
                      close_button_.left - gap, button_top + button_height};
  hovered_ = Button::kNone;

  const auto bounds = PlaceAtBottom(metrics_, width, height);
  SetWindowPos(window_, HWND_TOPMOST, bounds.left, bounds.top, width, height,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(window_, nullptr, FALSE);
}

void UnpastedTextWindow::Hide() {
  if (window_ != nullptr) {
    ShowWindow(window_, SW_HIDE);
  }
}

UnpastedTextWindow::Button UnpastedTextWindow::ButtonAt(POINT point) const {
  if (PtInRect(&copy_button_, point) != 0) {
    return Button::kCopy;
  }
  if (PtInRect(&close_button_, point) != 0) {
    return Button::kClose;
  }
  return Button::kNone;
}

void UnpastedTextWindow::OnMouseMove(POINT point) {
  const auto hovered = ButtonAt(point);
  if (hovered == hovered_) {
    return;
  }
  hovered_ = hovered;
  InvalidateRect(window_, nullptr, FALSE);
  // Asks for WM_MOUSELEAVE, to clear the highlight.
  auto track = TRACKMOUSEEVENT{};
  track.cbSize = sizeof(track);
  track.dwFlags = TME_LEAVE;
  track.hwndTrack = window_;
  TrackMouseEvent(&track);
}

void UnpastedTextWindow::OnClick(POINT point) {
  switch (ButtonAt(point)) {
    case Button::kCopy:
      if (!CopyTextToClipboard(window_, utf8_text_)) {
        Log("Unpasted text: copying to the clipboard failed");
        return;
      }
      Hide();
      return;
    case Button::kClose:
      Hide();
      return;
    case Button::kNone:
      return;
  }
}

void UnpastedTextWindow::DrawButton(HDC dc,
                                    const RECT& bounds,
                                    const wchar_t* label,
                                    bool accent,
                                    bool hovered) const {
  auto color = hovered ? kPopupButtonHover : kPopupButton;
  if (accent) {
    color = kPopupAccent;
  }
  const auto brush = CreateSolidBrush(color);
  const auto previous_brush = SelectObject(dc, brush);
  const auto previous_pen = SelectObject(dc, GetStockObject(NULL_PEN));
  const auto radius = metrics_.Pixels(kButtonRadiusDips);
  RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius,
            radius);
  SelectObject(dc, previous_pen);
  SelectObject(dc, previous_brush);
  DeleteObject(brush);
  auto label_bounds = bounds;
  SetTextColor(dc, kPopupText);
  DrawTextW(dc, label, -1, &label_bounds,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  if (accent && hovered) {
    // A hovered accent button gets an outline rather than a new fill.
    const auto outline = CreateSolidBrush(kPopupText);
    FrameRect(dc, &bounds, outline);
    DeleteObject(outline);
  }
}

void UnpastedTextWindow::Paint() {
  auto paint = PAINTSTRUCT{};
  const auto dc = BeginPaint(window_, &paint);
  auto client = RECT{};
  GetClientRect(window_, &client);
  const auto background = CreateSolidBrush(kPopupBackground);
  FillRect(dc, &client, background);
  DeleteObject(background);

  const auto padding = metrics_.Pixels(kPaddingDips);
  const auto gap = metrics_.Pixels(kGapDips);
  SetBkMode(dc, TRANSPARENT);

  auto previous_font = SelectObject(dc, title_font_);
  auto title_bounds = RECT{padding, padding, client.right - padding, 0};
  DrawTextW(dc, kTitle, -1, &title_bounds,
            DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
  SetTextColor(dc, kPopupDimText);
  DrawTextW(dc, kTitle, -1, &title_bounds, DT_SINGLELINE | DT_NOPREFIX);

  SelectObject(dc, font_);
  auto text_bounds = RECT{padding, title_bounds.bottom + gap,
                          client.right - padding, copy_button_.top - gap};
  SetTextColor(dc, kPopupText);
  DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &text_bounds,
            DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS | DT_EDITCONTROL);

  DrawButton(dc, copy_button_, L"Copy", true, hovered_ == Button::kCopy);
  DrawButton(dc, close_button_, L"Close", false, hovered_ == Button::kClose);
  SelectObject(dc, previous_font);
  EndPaint(window_, &paint);
}

LRESULT CALLBACK UnpastedTextWindow::WindowProcedure(HWND window,
                                                     UINT message,
                                                     WPARAM w_param,
                                                     LPARAM l_param) {
  auto* self =
      static_cast<UnpastedTextWindow*>(WindowOwner(window, message, l_param));
  if (self == nullptr) {
    return DefWindowProcW(window, message, w_param, l_param);
  }
  const auto point = POINT{GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};
  switch (message) {
    case WM_PAINT:
      self->Paint();
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_CLOSE:
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
      self->OnMouseMove(point);
      return 0;
    case WM_MOUSELEAVE:
      self->hovered_ = Button::kNone;
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    case WM_LBUTTONUP:
      self->OnClick(point);
      return 0;
    case WM_SETCURSOR: {
      auto cursor = POINT{};
      GetCursorPos(&cursor);
      ScreenToClient(window, &cursor);
      const auto over_button = self->ButtonAt(cursor) != Button::kNone;
      SetCursor(LoadCursorW(nullptr, over_button ? IDC_HAND : IDC_ARROW));
      return TRUE;
    }
    default:
      return DefWindowProcW(window, message, w_param, l_param);
  }
}

}  // namespace sotto
