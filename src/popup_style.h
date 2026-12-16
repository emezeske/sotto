#pragma once

#include <windows.h>

#include <string>

namespace sotto {

// The shared look of Sotto's popups: a dark strip near the bottom of the
// screen the user is working on.
//
// Popups are owned by the app's main window and ignore WM_CLOSE. Tools that
// close an app by posting WM_CLOSE (taskkill without /F, installers) send it
// to an unowned top-level window, and it must reach the main window, whose
// shutdown removes the tray icon; a popup that took it would close alone.
constexpr COLORREF kPopupBackground = RGB(32, 32, 32);
constexpr COLORREF kPopupText = RGB(240, 240, 240);
constexpr COLORREF kPopupDimText = RGB(150, 150, 150);
constexpr COLORREF kPopupAccent = RGB(230, 60, 60);
constexpr COLORREF kPopupButton = RGB(60, 60, 60);
constexpr COLORREF kPopupButtonHover = RGB(85, 85, 85);

struct PopupMetrics {
  RECT work_area = {};
  // Physical pixels per DIP on that monitor.
  float scale = 1.0F;

  [[nodiscard]] int Pixels(float dips) const;
};

// The work area and DPI scale of the monitor showing the foreground window.
[[nodiscard]] PopupMetrics ForegroundMonitorMetrics();
// The same for the monitor that area (in screen coordinates) is on.
[[nodiscard]] PopupMetrics MonitorMetricsFor(const RECT& area);

// Segoe UI at the given size in DIPs. The caller deletes it.
[[nodiscard]] HFONT CreatePopupFont(const PopupMetrics& metrics,
                                    float size_dips,
                                    int weight);

// Width-centered, a little above the bottom of the work area.
[[nodiscard]] RECT PlaceAtBottom(const PopupMetrics& metrics,
                                 int width,
                                 int height);

// Asks for Windows 11's rounded corners; earlier versions keep square ones.
void RoundCorners(HWND window);

// For a window procedure: on WM_NCCREATE, stores the lpParam passed to
// CreateWindowEx in the window; for that and every later message, returns
// it. Null for the few messages before WM_NCCREATE.
[[nodiscard]] void* WindowOwner(HWND window, UINT message, LPARAM l_param);

// The height of text wrapped to width, in pixels.
[[nodiscard]] int MeasureWrappedText(HDC dc,
                                     const std::wstring& text,
                                     int width);

}  // namespace sotto
