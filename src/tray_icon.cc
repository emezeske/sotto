#include "tray_icon.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <vector>

#include "log.h"
#include "resources.h"
#include "text_encoding.h"

using Microsoft::WRL::ComPtr;

namespace sotto {

namespace {

constexpr auto kOpenDataFolderCommand = UINT_PTR{1};
constexpr auto kQuitCommand = UINT_PTR{2};
constexpr auto kStartAtLoginCommand = UINT_PTR{3};
constexpr auto kPauseCommand = UINT_PTR{4};
constexpr auto kFirstRecentCommand = UINT_PTR{100};
constexpr auto kMenuLabelCharacters = size_t{60};

struct StateLook {
  COLORREF color = 0;
  const wchar_t* tooltip = nullptr;
  // Paused is faded as well as grey, to read as switched off.
  float opacity = 1.0F;
};

// The red of the logo, which each state's color replaces.
constexpr auto kLogoRedRed = BYTE{236};
constexpr auto kLogoRedGreen = BYTE{42};
constexpr auto kLogoRedBlue = BYTE{42};
constexpr auto kLogoRed = RGB(kLogoRedRed, kLogoRedGreen, kLogoRedBlue);

// Indexed by TrayIcon::State.
constexpr auto kLooks = std::array<StateLook, 6>{{
    {RGB(90, 120, 170), L"Sotto: loading models"},
    {RGB(150, 150, 150), L"Sotto: hold Right Ctrl to dictate"},
    {kLogoRed, L"Sotto: listening"},
    {RGB(240, 170, 30), L"Sotto: transcribing"},
    {RGB(140, 60, 160),
     L"Sotto: failed to start, see sotto.log in the data folder"},
    {RGB(120, 120, 120), L"Sotto: paused", 0.45F},
}};

// The logo, built into the exe as a PNG, decoded and scaled to size by size
// premultiplied BGRA pixels, centered. Empty, with the reason logged, on
// failure.
std::vector<uint32_t> LoadLogoPixels(int size) {
  const auto module = GetModuleHandleW(nullptr);
  const auto resource = FindResourceW(
      module, MAKEINTRESOURCEW(SOTTO_TRAY_ICON_RESOURCE), RT_RCDATA);
  const auto loaded =
      resource != nullptr ? LoadResource(module, resource) : nullptr;
  const void* png = loaded != nullptr ? LockResource(loaded) : nullptr;
  if (png == nullptr) {
    Log("Tray: the logo resource is missing from the exe");
    return {};
  }
  const auto png_size = SizeofResource(module, resource);

  auto factory = ComPtr<IWICImagingFactory>{};
  auto stream = ComPtr<IWICStream>{};
  auto decoder = ComPtr<IWICBitmapDecoder>{};
  auto frame = ComPtr<IWICBitmapFrameDecode>{};
  auto converter = ComPtr<IWICFormatConverter>{};
  auto scaler = ComPtr<IWICBitmapScaler>{};
  auto width = UINT{0};
  auto height = UINT{0};
  auto result = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                 CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
  if (SUCCEEDED(result)) {
    result = factory->CreateStream(&stream);
  }
  if (SUCCEEDED(result)) {
    // WIC only reads from it, despite the non-const parameter.
    result = stream->InitializeFromMemory(
        static_cast<BYTE*>(const_cast<void*>(png)), png_size);
  }
  if (SUCCEEDED(result)) {
    result = factory->CreateDecoderFromStream(
        stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
  }
  if (SUCCEEDED(result)) {
    result = decoder->GetFrame(0, &frame);
  }
  if (SUCCEEDED(result)) {
    result = factory->CreateFormatConverter(&converter);
  }
  if (SUCCEEDED(result)) {
    // Premultiplied before scaling, so edges blend toward transparent rather
    // than toward black.
    result = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom);
  }
  if (SUCCEEDED(result)) {
    result = converter->GetSize(&width, &height);
  }
  // The longer side fills the icon; the aspect ratio is kept.
  const auto longer = std::max({width, height, UINT{1}});
  const auto scaled_width = std::max(UINT{1}, size * width / longer);
  const auto scaled_height = std::max(UINT{1}, size * height / longer);
  if (SUCCEEDED(result)) {
    result = factory->CreateBitmapScaler(&scaler);
  }
  if (SUCCEEDED(result)) {
    result = scaler->Initialize(converter.Get(), scaled_width, scaled_height,
                                WICBitmapInterpolationModeHighQualityCubic);
  }
  auto scaled = std::vector<uint32_t>(size_t{scaled_width} * scaled_height);
  if (SUCCEEDED(result)) {
    result =
        scaler->CopyPixels(nullptr, scaled_width * sizeof(uint32_t),
                           static_cast<UINT>(scaled.size() * sizeof(uint32_t)),
                           reinterpret_cast<BYTE*>(scaled.data()));
  }
  if (FAILED(result)) {
    Log("Tray: decoding the logo failed ({})", HresultString(result));
    return {};
  }

  const auto side = static_cast<size_t>(size);
  auto pixels = std::vector<uint32_t>(side * side, 0);
  const auto left = (side - scaled_width) / 2;
  const auto top = (side - scaled_height) / 2;
  for (auto y = size_t{0}; y < scaled_height; ++y) {
    std::copy_n(scaled.data() + (y * scaled_width), scaled_width,
                pixels.data() + ((top + y) * side) + left);
  }
  return pixels;
}

// Repaints the logo's red parts in color, keeping its white and black. The
// pixels are premultiplied, so each channel is compared against alpha.
uint32_t TintPixel(uint32_t pixel, COLORREF color) {
  const auto alpha = static_cast<float>(pixel >> 24U);
  if (alpha == 0.0F) {
    return pixel;
  }
  auto red = static_cast<float>((pixel >> 16U) & 0xFFU);
  auto green = static_cast<float>((pixel >> 8U) & 0xFFU);
  auto blue = static_cast<float>(pixel & 0xFFU);
  // How much of the pixel is the logo's red: 1 for pure red, 0 for white,
  // black or grey, and in between on antialiased edges.
  const auto pure_excess =
      static_cast<float>(kLogoRedRed - kLogoRedGreen) * alpha / 255.0F;
  const auto redness =
      std::clamp((red - std::max(green, blue)) / pure_excess, 0.0F, 1.0F);
  const auto shift = [alpha, redness](float channel, BYTE from, BYTE to) {
    const auto delta = (static_cast<float>(to) - static_cast<float>(from)) *
                       alpha / 255.0F * redness;
    return static_cast<uint32_t>(
        std::lround(std::clamp(channel + delta, 0.0F, alpha)));
  };
  red = static_cast<float>(shift(red, kLogoRedRed, GetRValue(color)));
  green = static_cast<float>(shift(green, kLogoRedGreen, GetGValue(color)));
  blue = static_cast<float>(shift(blue, kLogoRedBlue, GetBValue(color)));
  return (pixel & 0xFF000000U) | (static_cast<uint32_t>(red) << 16U) |
         (static_cast<uint32_t>(green) << 8U) | static_cast<uint32_t>(blue);
}

HICON CreateLogoIcon(const std::vector<uint32_t>& logo,
                     int size,
                     const StateLook& look) {
  auto header = BITMAPV5HEADER{};
  header.bV5Size = sizeof(header);
  header.bV5Width = size;
  header.bV5Height = -size;  // Top-down rows.
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5RedMask = 0x00FF0000;
  header.bV5GreenMask = 0x0000FF00;
  header.bV5BlueMask = 0x000000FF;
  header.bV5AlphaMask = 0xFF000000;

  void* bits = nullptr;
  const auto screen = GetDC(nullptr);
  const auto color_bitmap =
      CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&header),
                       DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (color_bitmap == nullptr) {
    return nullptr;
  }

  auto* pixels = static_cast<uint32_t*>(bits);
  std::ranges::transform(logo, pixels, [&look](uint32_t pixel) {
    const auto tinted = TintPixel(pixel, look.color);
    // Premultiplied, so fading scales every channel, alpha included.
    auto faded = uint32_t{0};
    for (auto shift = 0U; shift < 32U; shift += 8U) {
      const auto channel = static_cast<float>((tinted >> shift) & 0xFFU);
      faded |= static_cast<uint32_t>(std::lround(channel * look.opacity))
               << shift;
    }
    return faded;
  });

  // Rows of a monochrome bitmap are padded to 16 bits. With alpha the mask
  // is ignored, but it must still exist and be defined.
  const auto mask_bits =
      std::vector<uint8_t>(static_cast<size_t>((size + 15) / 16 * 2 * size), 0);
  const auto mask_bitmap = CreateBitmap(size, size, 1, 1, mask_bits.data());
  auto info = ICONINFO{TRUE, 0, 0, mask_bitmap, color_bitmap};
  const auto icon = CreateIconIndirect(&info);
  DeleteObject(mask_bitmap);
  DeleteObject(color_bitmap);
  return icon;
}

}  // namespace

TrayIcon::TrayIcon(HWND window, UINT callback_message) : window_(window) {
  const auto size = GetSystemMetrics(SM_CXSMICON);
  const auto logo = LoadLogoPixels(size);
  if (!logo.empty()) {
    for (auto index = size_t{0}; index < icons_.size(); ++index) {
      icons_[index] = CreateLogoIcon(logo, size, kLooks[index]);
      if (icons_[index] == nullptr) {
        Log("Tray: creating an icon failed (error {})", GetLastError());
      }
    }
  }
  data_.cbSize = sizeof(data_);
  data_.hWnd = window;
  data_.uID = 1;
  data_.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  data_.uCallbackMessage = callback_message;
  Add();
}

TrayIcon::~TrayIcon() {
  Shell_NotifyIconW(NIM_DELETE, &data_);
  for (const auto icon : icons_) {
    if (icon != nullptr) {
      DestroyIcon(icon);
    }
  }
}

void TrayIcon::SetState(State state) {
  state_ = state;
  Update(NIM_MODIFY);
}

void TrayIcon::Add() { Update(NIM_ADD); }

void TrayIcon::Update(DWORD message) {
  const auto index = static_cast<size_t>(state_);
  data_.hIcon = icons_[index];
  wcsncpy_s(data_.szTip, kLooks[index].tooltip, _TRUNCATE);
  if (Shell_NotifyIconW(message, &data_) == 0) {
    Log("Tray: updating the icon failed");
  }
}

TrayIcon::MenuChoice TrayIcon::ShowMenu(const std::deque<std::string>& recent,
                                        bool starts_at_login,
                                        bool paused) {
  const auto menu = CreatePopupMenu();
  if (menu == nullptr) {
    return {};
  }
  if (recent.empty()) {
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No dictations yet");
  }
  for (auto index = size_t{0}; index < recent.size(); ++index) {
    const auto label = RecentMenuLabel(recent[index]);
    AppendMenuW(menu, MF_STRING, kFirstRecentCommand + index, label.c_str());
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (paused ? MF_CHECKED : MF_UNCHECKED),
              kPauseCommand, L"Pause dictation");
  AppendMenuW(menu, MF_STRING | (starts_at_login ? MF_CHECKED : MF_UNCHECKED),
              kStartAtLoginCommand, L"Start at login");
  AppendMenuW(menu, MF_STRING, kOpenDataFolderCommand, L"Open data folder");
  AppendMenuW(menu, MF_STRING, kQuitCommand, L"Quit Sotto");
  auto cursor = POINT{};
  GetCursorPos(&cursor);
  // Without this the menu does not close when the user clicks elsewhere.
  SetForegroundWindow(window_);
  const auto command = static_cast<UINT_PTR>(
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                     cursor.x, cursor.y, 0, window_, nullptr));
  PostMessageW(window_, WM_NULL, 0, 0);
  DestroyMenu(menu);

  if (command == kOpenDataFolderCommand) {
    return {.kind = MenuChoice::Kind::kOpenDataFolder};
  }
  if (command == kQuitCommand) {
    return {.kind = MenuChoice::Kind::kQuit};
  }
  if (command == kPauseCommand) {
    return {.kind = MenuChoice::Kind::kTogglePause};
  }
  if (command == kStartAtLoginCommand) {
    return {.kind = MenuChoice::Kind::kToggleStartAtLogin};
  }
  if (command >= kFirstRecentCommand &&
      command < kFirstRecentCommand + recent.size()) {
    return {.kind = MenuChoice::Kind::kCopyRecent,
            .recent_index = command - kFirstRecentCommand};
  }
  return {};
}

std::wstring RecentMenuLabel(const std::string& utf8_text) {
  const auto text = Widen(utf8_text);
  auto label = std::wstring{};
  auto characters = size_t{0};
  auto previous_was_space = true;
  for (const auto c : text) {
    const auto is_space = iswspace(c) != 0;
    if (is_space && previous_was_space) {
      continue;
    }
    previous_was_space = is_space;
    if (characters == kMenuLabelCharacters) {
      while (!label.empty() && iswspace(label.back()) != 0) {
        label.pop_back();
      }
      label += L"...";
      return label;
    }
    if (c == L'&') {
      label += L'&';
    }
    label += is_space ? L' ' : c;
    ++characters;
  }
  while (!label.empty() && iswspace(label.back()) != 0) {
    label.pop_back();
  }
  return label;
}

}  // namespace sotto
