#include "live_overlay.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

#include "log.h"
#include "text_encoding.h"

namespace sotto {

namespace {

constexpr auto kClassName = L"SottoLiveOverlay";

constexpr auto kPulseTimerId = UINT_PTR{1};
constexpr auto kPulseIntervalMilliseconds = UINT{50};
constexpr auto kPulsePeriodSeconds = 1.8F;
constexpr auto kPulseDimmest = 100.0F;
constexpr auto kPulseBrightest = 175.0F;

// How long the overlay waits to learn where the user is typing before it
// appears at the bottom of the screen instead.
constexpr auto kPlacementTimerId = UINT_PTR{2};
constexpr auto kPlacementTimeoutMilliseconds = UINT{200};

constexpr auto kBottomMaximumWidthDips = 900.0F;
constexpr auto kBottomWidthFraction = 0.6F;
constexpr auto kAnchoredMaximumWidthDips = 560.0F;
constexpr auto kAnchoredWidthFraction = 0.45F;
// Between the overlay and the line being typed on.
constexpr auto kAnchorGapDips = 6.0F;
constexpr auto kPaddingDips = 12.0F;
constexpr auto kFontSizeDips = 15.0F;
// Kept free above the overlay at the bottom of the screen, which grows up to
// the top of the work area less this.
constexpr auto kTopMarginDips = 24.0F;

constexpr COLORREF kProvisionalText = RGB(140, 140, 140);

// Shows text that waited out OverlayText::kMinimumRewriteInterval.
constexpr auto kRewriteTimerId = UINT_PTR{3};

std::wstring Join(const std::wstring& final_text,
                  const std::wstring& provisional_text) {
  if (final_text.empty() || provisional_text.empty()) {
    return final_text + provisional_text;
  }
  return final_text + L' ' + provisional_text;
}

}  // namespace

void OverlayText::Clear() {
  final_.clear();
  provisional_.clear();
  waiting_.reset();
  last_rewrite_ = {};
}

bool OverlayText::Offer(std::wstring final_text,
                        std::wstring provisional_text,
                        Clock::time_point now) {
  const auto adds_only =
      Join(final_text, provisional_text).starts_with(Joined());
  if (adds_only || now - last_rewrite_ >= kMinimumRewriteInterval) {
    Show(std::move(final_text), std::move(provisional_text), !adds_only, now);
    return true;
  }
  waiting_.emplace(std::move(final_text), std::move(provisional_text));
  return false;
}

bool OverlayText::ShowWaiting(Clock::time_point now) {
  if (!waiting_.has_value()) {
    return false;
  }
  auto [final_text, provisional_text] = std::move(*waiting_);
  Show(std::move(final_text), std::move(provisional_text), true, now);
  return true;
}

std::optional<OverlayText::Clock::time_point> OverlayText::WaitingUntil()
    const {
  if (!waiting_.has_value()) {
    return std::nullopt;
  }
  return last_rewrite_ + kMinimumRewriteInterval;
}

std::wstring OverlayText::Joined() const { return Join(final_, provisional_); }

void OverlayText::Show(std::wstring final_text,
                       std::wstring provisional_text,
                       bool rewrites,
                       Clock::time_point now) {
  // Newer than anything waiting, which a later rewrite must not bring back.
  waiting_.reset();
  if (rewrites) {
    last_rewrite_ = now;
  }
  final_ = std::move(final_text);
  provisional_ = std::move(provisional_text);
}

LiveOverlay::LiveOverlay(HINSTANCE instance, HWND owner) {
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
  // Click-through (transparent and layered) and never activated, so it
  // cannot take focus from the window being dictated into.
  window_ =
      CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                          WS_EX_LAYERED | WS_EX_TRANSPARENT,
                      kClassName, L"Sotto", WS_POPUP, 0, 0, 0, 0, owner,
                      nullptr, instance, this);
  if (window_ == nullptr) {
    Log("Overlay: creating the window failed (error {})", GetLastError());
    return;
  }
  // Layered only for click-through; fully opaque, since text showing
  // through from behind is hard to read.
  SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA);
  RoundCorners(window_);
}

LiveOverlay::~LiveOverlay() {
  if (window_ != nullptr) {
    DestroyWindow(window_);
  }
  if (font_ != nullptr) {
    DeleteObject(font_);
  }
}

void LiveOverlay::ShowListening(bool replying) {
  if (window_ == nullptr) {
    return;
  }
  active_ = true;
  replying_ = replying;
  until_told_ = false;
  placed_ = false;
  anchor_.reset();
  text_.Clear();
  KillTimer(window_, kRewriteTimerId);
  shown_at_ = std::chrono::steady_clock::now();
  SetTimer(window_, kPlacementTimerId, kPlacementTimeoutMilliseconds, nullptr);
  SetTimer(window_, kPulseTimerId, kPulseIntervalMilliseconds, nullptr);
}

void LiveOverlay::ListenUntilTold() {
  if (window_ == nullptr || !active_) {
    return;
  }
  until_told_ = true;
  InvalidateRect(window_, nullptr, FALSE);
}

void LiveOverlay::PlaceNear(const std::optional<RECT>& anchor) {
  if (window_ == nullptr || !active_) {
    return;
  }
  KillTimer(window_, kPlacementTimerId);
  anchor_ = anchor;
  placed_ = true;
  Layout();
  InvalidateRect(window_, nullptr, FALSE);
}

void LiveOverlay::SetText(const std::string& final_text,
                          const std::string& provisional_text) {
  if (window_ == nullptr || !active_) {
    return;
  }
  const auto now = OverlayText::Clock::now();
  if (text_.Offer(Widen(final_text), Widen(provisional_text), now)) {
    KillTimer(window_, kRewriteTimerId);
    ShowText();
    return;
  }
  const auto remaining =
      std::chrono::ceil<std::chrono::milliseconds>(*text_.WaitingUntil() - now);
  if (SetTimer(window_, kRewriteTimerId, static_cast<UINT>(remaining.count()),
               nullptr) == 0) {
    Log("Overlay: setting the rewrite timer failed (error {})", GetLastError());
  }
}

void LiveOverlay::ShowText() {
  if (placed_) {
    Layout();
    InvalidateRect(window_, nullptr, FALSE);
  }
}

void LiveOverlay::Hide() {
  if (window_ == nullptr) {
    return;
  }
  active_ = false;
  KillTimer(window_, kPulseTimerId);
  KillTimer(window_, kPlacementTimerId);
  KillTimer(window_, kRewriteTimerId);
  ShowWindow(window_, SW_HIDE);
}

void LiveOverlay::UseMetricsFor(const PopupMetrics& metrics) {
  const auto scale_changed =
      font_ == nullptr || metrics.scale != metrics_.scale;
  metrics_ = metrics;
  if (!scale_changed) {
    return;
  }
  if (font_ != nullptr) {
    DeleteObject(font_);
  }
  font_ = CreatePopupFont(metrics_, kFontSizeDips, FW_NORMAL);
}

void LiveOverlay::Layout() {
  UseMetricsFor(anchor_.has_value() ? MonitorMetricsFor(*anchor_)
                                    : ForegroundMonitorMetrics());
  const auto& work = metrics_.work_area;
  const auto work_width = static_cast<float>(work.right - work.left);
  const auto width =
      anchor_.has_value()
          ? std::min(static_cast<int>(work_width * kAnchoredWidthFraction),
                     metrics_.Pixels(kAnchoredMaximumWidthDips))
          : std::min(static_cast<int>(work_width * kBottomWidthFraction),
                     metrics_.Pixels(kBottomMaximumWidthDips));
  const auto padding = metrics_.Pixels(kPaddingDips);

  const auto dc = GetDC(window_);
  const auto previous_font = SelectObject(dc, font_);
  auto text_metrics = TEXTMETRICW{};
  GetTextMetricsW(dc, &text_metrics);
  const auto line_height = static_cast<int>(text_metrics.tmHeight);
  const auto shown = text_.Joined();
  text_height_ = shown.empty()
                     ? line_height
                     : MeasureWrappedText(dc, shown, width - (2 * padding));
  SelectObject(dc, previous_font);
  ReleaseDC(window_, dc);

  // As tall as the text, up to the room there is; past that the top of the
  // text scrolls out of view (Paint). At least one line always shows.
  const auto wanted_height = (2 * padding) + text_height_;
  const auto minimum_height = (2 * padding) + line_height;
  auto bounds = RECT{};
  if (anchor_.has_value()) {
    // Above the line being typed on, so it reads like the line's own draft,
    // growing upward; below it when there is more room there.
    const auto gap = metrics_.Pixels(kAnchorGapDips);
    const auto left = std::clamp(static_cast<int>(anchor_->left) - padding,
                                 static_cast<int>(work.left),
                                 static_cast<int>(work.right) - width);
    const auto room_above =
        static_cast<int>(anchor_->top) - gap - static_cast<int>(work.top);
    const auto room_below =
        static_cast<int>(work.bottom) - static_cast<int>(anchor_->bottom) - gap;
    if (wanted_height <= room_above || room_above >= room_below) {
      const auto height =
          std::max(minimum_height, std::min(wanted_height, room_above));
      const auto top = static_cast<int>(anchor_->top) - gap - height;
      bounds = RECT{left, top, left + width, top + height};
    } else {
      const auto height =
          std::max(minimum_height, std::min(wanted_height, room_below));
      const auto top = static_cast<int>(anchor_->bottom) + gap;
      bounds = RECT{left, top, left + width, top + height};
    }
  } else {
    const auto bottom_placement = PlaceAtBottom(metrics_, width, 0);
    const auto room = static_cast<int>(bottom_placement.bottom) -
                      static_cast<int>(work.top) -
                      metrics_.Pixels(kTopMarginDips);
    const auto height = std::max(minimum_height, std::min(wanted_height, room));
    bounds = PlaceAtBottom(metrics_, width, height);
  }
  const auto height = static_cast<int>(bounds.bottom - bounds.top);
  // A window being shown again would first display what it drew last (the
  // previous dictation) until it repaints, so it is shown transparent,
  // painted at once, and only then made opaque. Without DwmFlush, a window
  // that comes back at another size still shows its old content for a frame
  // (tmp/overlay_reappear_probe.py): DWM must compose the new content at
  // alpha 0 before the alpha goes up. It waits one frame, about 8 ms.
  const auto appearing = IsWindowVisible(window_) == FALSE;
  if (appearing && SetLayeredWindowAttributes(window_, 0, 0, LWA_ALPHA) == 0) {
    Log("Overlay: making the window transparent failed (error {})",
        GetLastError());
  }
  SetWindowPos(window_, HWND_TOPMOST, bounds.left, bounds.top, width, height,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (!appearing) {
    return;
  }
  RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
  if (const auto result = DwmFlush(); FAILED(result)) {
    Log("Overlay: DwmFlush failed (0x{:08X})", static_cast<uint32_t>(result));
  }
  if (SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA) == 0) {
    Log("Overlay: making the window opaque failed (error {})", GetLastError());
  }
}

void LiveOverlay::Paint() {
  auto paint = PAINTSTRUCT{};
  const auto screen = BeginPaint(window_, &paint);
  auto client = RECT{};
  GetClientRect(window_, &client);
  const auto width = client.right;
  const auto height = client.bottom;

  // Drawn off screen and copied in one go, so the pulse does not flicker.
  const auto dc = CreateCompatibleDC(screen);
  const auto bitmap = CreateCompatibleBitmap(screen, width, height);
  const auto previous_bitmap = SelectObject(dc, bitmap);
  const auto background = CreateSolidBrush(kPopupBackground);
  FillRect(dc, &client, background);
  DeleteObject(background);

  const auto padding = metrics_.Pixels(kPaddingDips);
  auto text_area = RECT{padding, padding, width - padding, height - padding};
  const auto previous_font = SelectObject(dc, font_);
  SetBkMode(dc, TRANSPARENT);
  IntersectClipRect(dc, text_area.left, text_area.top, text_area.right,
                    text_area.bottom);
  if (text_.Empty()) {
    const auto seconds = std::chrono::duration<float>(
                             std::chrono::steady_clock::now() - shown_at_)
                             .count();
    const auto phase = (std::sin(2.0F * std::numbers::pi_v<float> * seconds /
                                 kPulsePeriodSeconds) +
                        1.0F) /
                       2.0F;
    const auto level = static_cast<BYTE>(std::lround(
        kPulseDimmest + ((kPulseBrightest - kPulseDimmest) * phase)));
    SetTextColor(dc, RGB(level, level, level));
    const auto* label = replying_ ? L"Replying" : L"Listening";
    if (until_told_) {
      label =
          replying_ ? L"Replying until you tap" : L"Listening until you tap";
    }
    DrawTextW(dc, label, -1, &text_area, DT_SINGLELINE | DT_NOPREFIX);
  } else {
    // When the text outgrows the overlay, its top scrolls out of view so
    // the newest words stay visible.
    const auto overflow = text_height_ - (text_area.bottom - text_area.top);
    auto text_bounds = text_area;
    if (overflow > 0) {
      text_bounds.top -= overflow;
    }
    const auto shown = text_.Joined();
    SetTextColor(dc, kProvisionalText);
    DrawTextW(dc, shown.c_str(), static_cast<int>(shown.size()), &text_bounds,
              DT_WORDBREAK | DT_NOPREFIX);
    // The final text is a prefix of what was just drawn, and word wrapping
    // is greedy, so it lands on exactly the same glyphs.
    const auto& final_text = text_.Final();
    if (!final_text.empty()) {
      SetTextColor(dc, kPopupText);
      DrawTextW(dc, final_text.c_str(), static_cast<int>(final_text.size()),
                &text_bounds, DT_WORDBREAK | DT_NOPREFIX);
    }
  }
  SelectClipRgn(dc, nullptr);
  SelectObject(dc, previous_font);

  BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
  SelectObject(dc, previous_bitmap);
  DeleteObject(bitmap);
  DeleteDC(dc);
  EndPaint(window_, &paint);
}

void LiveOverlay::OnTimer(UINT_PTR timer) {
  if (timer == kPlacementTimerId) {
    PlaceNear(std::nullopt);
    return;
  }
  if (timer == kRewriteTimerId) {
    KillTimer(window_, kRewriteTimerId);
    if (active_ && text_.ShowWaiting(OverlayText::Clock::now())) {
      ShowText();
    }
    return;
  }
  const auto pulsing = timer == kPulseTimerId && text_.Empty();
  if (placed_ && pulsing) {
    InvalidateRect(window_, nullptr, FALSE);
  }
}

LRESULT CALLBACK LiveOverlay::WindowProcedure(HWND window,
                                              UINT message,
                                              WPARAM w_param,
                                              LPARAM l_param) {
  auto* overlay =
      static_cast<LiveOverlay*>(WindowOwner(window, message, l_param));
  if (overlay == nullptr) {
    return DefWindowProcW(window, message, w_param, l_param);
  }
  switch (message) {
    case WM_PAINT:
      overlay->Paint();
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_TIMER:
      overlay->OnTimer(w_param);
      return 0;
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_CLOSE:
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    default:
      return DefWindowProcW(window, message, w_param, l_param);
  }
}

}  // namespace sotto
