#include "popup_style.h"

#include <dwmapi.h>
#include <shellscalingapi.h>

#include <cmath>

namespace sotto {

namespace {

constexpr auto kBottomMarginDips = 56.0F;
constexpr auto kDefaultDpi = 96.0F;

PopupMetrics MetricsForMonitor(HMONITOR monitor) {
  auto metrics = PopupMetrics{};
  auto info = MONITORINFO{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info) != 0) {
    metrics.work_area = info.rcWork;
  } else {
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &metrics.work_area, 0);
  }
  auto dpi_x = UINT{0};
  auto dpi_y = UINT{0};
  if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y))) {
    metrics.scale = static_cast<float>(dpi_x) / kDefaultDpi;
  }
  return metrics;
}

}  // namespace

int PopupMetrics::Pixels(float dips) const {
  return static_cast<int>(std::lround(dips * scale));
}

PopupMetrics ForegroundMonitorMetrics() {
  const auto foreground = GetForegroundWindow();
  return MetricsForMonitor(
      foreground != nullptr
          ? MonitorFromWindow(foreground, MONITOR_DEFAULTTOPRIMARY)
          : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
}

PopupMetrics MonitorMetricsFor(const RECT& area) {
  return MetricsForMonitor(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST));
}

HFONT CreatePopupFont(const PopupMetrics& metrics,
                      float size_dips,
                      int weight) {
  return CreateFontW(-metrics.Pixels(size_dips), 0, 0, 0, weight, FALSE, FALSE,
                     FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                     L"Segoe UI");
}

RECT PlaceAtBottom(const PopupMetrics& metrics, int width, int height) {
  const auto& work = metrics.work_area;
  const auto left = work.left + (((work.right - work.left) - width) / 2);
  const auto top = work.bottom - height - metrics.Pixels(kBottomMarginDips);
  return RECT{left, top, left + width, top + height};
}

void RoundCorners(HWND window) {
  const auto preference = DWMWCP_ROUND;
  // Fails harmlessly before Windows 11.
  static_cast<void>(DwmSetWindowAttribute(
      window, DWMWA_WINDOW_CORNER_PREFERENCE, &preference, sizeof(preference)));
}

void* WindowOwner(HWND window, UINT message, LPARAM l_param) {
  if (message == WM_NCCREATE) {
    // WM_NCCREATE's LPARAM points at its CREATESTRUCT.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    const auto* create = reinterpret_cast<const CREATESTRUCTW*>(l_param);
    SetWindowLongPtrW(window, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  const auto owner = GetWindowLongPtrW(window, GWLP_USERDATA);
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<void*>(owner);
}

int MeasureWrappedText(HDC dc, const std::wstring& text, int width) {
  auto bounds = RECT{0, 0, width, 0};
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &bounds,
            DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
  return bounds.bottom - bounds.top;
}

}  // namespace sotto
