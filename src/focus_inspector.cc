#include "focus_inspector.h"

#include <windows.h>
// UI Automation's headers need the COM declarations that
// WIN32_LEAN_AND_MEAN leaves out of windows.h.
#include <ole2.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <format>
#include <string_view>

#include "log.h"
#include "text_encoding.h"

using Microsoft::WRL::ComPtr;

namespace sotto {

namespace {

// A hung app makes UI Automation wait this long, not forever.
constexpr auto kConnectionTimeoutMilliseconds = DWORD{300};
constexpr auto kTransactionTimeoutMilliseconds = DWORD{500};

// The desktop and the taskbar take no text; UI Automation would agree, but
// this answers without asking.
constexpr auto kShellWindowClasses = std::array<std::wstring_view, 4>{
    L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd"};

bool BooleanProperty(IUIAutomationElement* element, PROPERTYID property) {
  auto value = VARIANT{};
  if (FAILED(element->GetCurrentPropertyValue(property, &value))) {
    return false;
  }
  const auto result = value.vt == VT_BOOL && value.boolVal != VARIANT_FALSE;
  VariantClear(&value);
  return result;
}

std::string LocalizedControlType(IUIAutomationElement* element) {
  BSTR name = nullptr;
  if (FAILED(element->get_CurrentLocalizedControlType(&name)) ||
      name == nullptr) {
    return "unknown control";
  }
  auto result = Narrow(std::wstring{name, SysStringLen(name)});
  SysFreeString(name);
  return result;
}

// Rejects rectangles that are empty or on no monitor (a minimized window's
// controls sit far off screen).
std::optional<RECT> OnScreen(const RECT& rect) {
  if (rect.bottom <= rect.top ||
      MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) == nullptr) {
    return std::nullopt;
  }
  return rect;
}

// The Win32 caret, which classic controls, Office and Chromium-based apps
// keep at the insertion point (for screen magnifiers). It is often a line
// one pixel wide, so only its height is checked.
std::optional<RECT> SystemCaret(HWND foreground) {
  auto info = GUITHREADINFO{};
  info.cbSize = sizeof(info);
  const auto thread = GetWindowThreadProcessId(foreground, nullptr);
  if (GetGUIThreadInfo(thread, &info) == 0 || info.hwndCaret == nullptr) {
    return std::nullopt;
  }
  auto caret = info.rcCaret;
  caret.right = std::max(caret.right, caret.left + 1);
  MapWindowPoints(info.hwndCaret, nullptr, reinterpret_cast<POINT*>(&caret), 2);
  return OnScreen(caret);
}

std::optional<RECT> FirstBoundingRectangle(IUIAutomationTextRange* range) {
  SAFEARRAY* rectangles = nullptr;
  if (FAILED(range->GetBoundingRectangles(&rectangles)) ||
      rectangles == nullptr) {
    return std::nullopt;
  }
  auto result = std::optional<RECT>{};
  // Each rectangle is four doubles: left, top, width, height.
  auto upper_bound = LONG{-1};
  SafeArrayGetUBound(rectangles, 1, &upper_bound);
  void* data = nullptr;
  if (upper_bound >= 3 && SUCCEEDED(SafeArrayAccessData(rectangles, &data))) {
    const auto* values = static_cast<const double*>(data);
    result = OnScreen(
        RECT{static_cast<LONG>(values[0]), static_cast<LONG>(values[1]),
             static_cast<LONG>(values[0] + std::max(values[2], 1.0)),
             static_cast<LONG>(values[1] + values[3])});
    SafeArrayUnaccessData(rectangles);
  }
  SafeArrayDestroy(rectangles);
  return result;
}

// The caret through UI Automation, for apps without a Win32 caret. An empty
// caret range often has no rectangle, so it is widened to a character, then
// to its line.
std::optional<RECT> AutomationCaret(IUIAutomationElement* element) {
  auto text = ComPtr<IUIAutomationTextPattern2>{};
  if (FAILED(element->GetCurrentPatternAs(UIA_TextPattern2Id,
                                          IID_PPV_ARGS(&text))) ||
      text == nullptr) {
    return std::nullopt;
  }
  auto is_active = BOOL{FALSE};
  auto range = ComPtr<IUIAutomationTextRange>{};
  if (FAILED(text->GetCaretRange(&is_active, &range)) || range == nullptr) {
    return std::nullopt;
  }
  if (const auto caret = FirstBoundingRectangle(range.Get())) {
    return caret;
  }
  for (const auto unit : {TextUnit_Character, TextUnit_Line}) {
    if (SUCCEEDED(range->ExpandToEnclosingUnit(unit))) {
      if (const auto widened = FirstBoundingRectangle(range.Get())) {
        return widened;
      }
    }
  }
  return std::nullopt;
}

// The focused element itself, when it is small enough to be a text box
// rather than a whole document, whose top could be anywhere.
std::optional<RECT> SmallElement(IUIAutomationElement* element) {
  constexpr auto kMaximumHeight = 300;
  auto bounds = RECT{};
  if (FAILED(element->get_CurrentBoundingRectangle(&bounds)) ||
      bounds.bottom - bounds.top > kMaximumHeight) {
    return std::nullopt;
  }
  return OnScreen(bounds);
}

FocusVerdict InspectFocus(IUIAutomation* automation) {
  const auto foreground = GetForegroundWindow();
  if (foreground == nullptr) {
    return {FocusKind::kNotTextInput, "no foreground window"};
  }
  auto class_name = std::array<wchar_t, 256>{};
  const auto class_length = GetClassNameW(foreground, class_name.data(),
                                          static_cast<int>(class_name.size()));
  const auto window_class =
      std::wstring{class_name.data(), static_cast<size_t>(class_length)};
  for (const auto shell_class : kShellWindowClasses) {
    if (window_class == shell_class) {
      return {FocusKind::kNotTextInput,
              std::format("the shell ({})", Narrow(window_class))};
    }
  }

  auto element = ComPtr<IUIAutomationElement>{};
  const auto result = automation->GetFocusedElement(&element);
  if (FAILED(result) || element == nullptr) {
    return {FocusKind::kUnknown,
            std::format("no focused element ({})", HresultString(result))};
  }
  auto control_type = CONTROLTYPEID{0};
  element->get_CurrentControlType(&control_type);
  const auto description = std::format(
      "{} in {}", LocalizedControlType(element.Get()), Narrow(window_class));

  const auto is_editable_value =
      BooleanProperty(element.Get(), UIA_IsValuePatternAvailablePropertyId) &&
      !BooleanProperty(element.Get(), UIA_ValueIsReadOnlyPropertyId);
  const auto has_text =
      BooleanProperty(element.Get(), UIA_IsTextPatternAvailablePropertyId);
  const auto is_text_control = control_type == UIA_EditControlTypeId ||
                               control_type == UIA_DocumentControlTypeId ||
                               control_type == UIA_ComboBoxControlTypeId;
  if (!is_editable_value && !has_text && !is_text_control) {
    return {FocusKind::kNotTextInput, description};
  }
  auto anchor = SystemCaret(foreground);
  if (!anchor.has_value()) {
    anchor = AutomationCaret(element.Get());
  }
  if (!anchor.has_value()) {
    anchor = SmallElement(element.Get());
  }
  return {FocusKind::kTextInput, description, anchor};
}

}  // namespace

FocusInspector::FocusInspector(std::function<void()> on_verdict)
    : on_verdict_(std::move(on_verdict)), thread_([this] { Run(); }) {}

FocusInspector::~FocusInspector() {
  {
    const auto lock = std::scoped_lock{mutex_};
    stopping_ = true;
  }
  wake_.notify_one();
  thread_.join();
}

void FocusInspector::Inspect() {
  {
    const auto lock = std::scoped_lock{mutex_};
    ++requested_;
  }
  wake_.notify_one();
}

std::optional<FocusVerdict> FocusInspector::Verdict() {
  const auto lock = std::scoped_lock{mutex_};
  if (completed_ != requested_) {
    return std::nullopt;
  }
  return verdict_;
}

void FocusInspector::Run() {
  const auto com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  auto automation = ComPtr<IUIAutomation>{};
  const auto create_result =
      CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER,
                       IID_PPV_ARGS(&automation));
  if (FAILED(create_result)) {
    Log("Focus: creating UI Automation failed ({}); every paste is attempted",
        HresultString(create_result));
  }
  auto automation_with_timeouts = ComPtr<IUIAutomation2>{};
  if (automation != nullptr &&
      SUCCEEDED(automation.As(&automation_with_timeouts))) {
    automation_with_timeouts->put_ConnectionTimeout(
        kConnectionTimeoutMilliseconds);
    automation_with_timeouts->put_TransactionTimeout(
        kTransactionTimeoutMilliseconds);
  }

  for (;;) {
    auto request = uint64_t{0};
    {
      auto lock = std::unique_lock{mutex_};
      wake_.wait(lock,
                 [this] { return stopping_ || requested_ != completed_; });
      if (stopping_) {
        break;
      }
      request = requested_;
    }
    auto verdict = automation != nullptr
                       ? InspectFocus(automation.Get())
                       : FocusVerdict{FocusKind::kUnknown, "no UI Automation"};
    auto current = false;
    {
      const auto lock = std::scoped_lock{mutex_};
      // A newer request arrived meanwhile; this verdict is stale.
      current = request == requested_;
      if (current) {
        verdict_ = std::move(verdict);
        completed_ = request;
      }
    }
    if (current) {
      on_verdict_();
    }
  }

  automation_with_timeouts.Reset();
  automation.Reset();
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
}

}  // namespace sotto
