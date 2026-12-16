#include "focus_inspector.h"

#include <windows.h>
// UI Automation's headers need the COM declarations that
// WIN32_LEAN_AND_MEAN leaves out of windows.h.
#include <ole2.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <string_view>

#include "edit_tracker.h"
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

using Clock = std::chrono::steady_clock;
// A text box is read this often while watched. A fix followed at once by
// Enter (which clears a chat box) is lost if it lands between two readings,
// so this stays short; a reading costs a few milliseconds.
constexpr auto kWatchInterval = std::chrono::milliseconds{300};
// The first reading waits for the paste to land in the target app.
constexpr auto kFirstReadingDelay = std::chrono::milliseconds{400};
// How long the paste may take to appear before the watch gives up.
constexpr auto kPasteAppearsWithin = std::chrono::seconds{2};
constexpr auto kWatchLimit = std::chrono::seconds{60};
// Reading more of a large document would be slow and is never needed.
constexpr auto kMaximumTextCharacters = 20000;

// One pasted dictation being followed.
struct ActiveWatch {
  std::string history_id;
  std::wstring pasted;
  ComPtr<IUIAutomationElement> element;
  EditTracker tracker;
  bool found = false;
  std::wstring latest;
  Clock::time_point started;
  Clock::time_point next_reading;
};

// The element's whole text, through its value or its text pattern; nothing
// if it has neither or reading failed.
std::optional<std::wstring> ReadText(IUIAutomationElement* element) {
  auto value = VARIANT{};
  if (SUCCEEDED(
          element->GetCurrentPropertyValue(UIA_ValueValuePropertyId, &value)) &&
      value.vt == VT_BSTR && value.bstrVal != nullptr) {
    const auto length = SysStringLen(value.bstrVal);
    auto text = std::wstring{value.bstrVal, length};
    VariantClear(&value);
    // A huge document is not reread every 300 ms; the watch ends instead.
    if (length > static_cast<UINT>(kMaximumTextCharacters)) {
      return std::nullopt;
    }
    return text;
  }
  VariantClear(&value);
  auto pattern = ComPtr<IUIAutomationTextPattern>{};
  auto document = ComPtr<IUIAutomationTextRange>{};
  BSTR text = nullptr;
  if (FAILED(element->GetCurrentPatternAs(UIA_TextPatternId,
                                          IID_PPV_ARGS(&pattern))) ||
      pattern == nullptr || FAILED(pattern->get_DocumentRange(&document)) ||
      document == nullptr ||
      FAILED(document->GetText(kMaximumTextCharacters, &text)) ||
      text == nullptr) {
    return std::nullopt;
  }
  auto result = std::wstring{text, SysStringLen(text)};
  SysFreeString(text);
  return result;
}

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

FocusInspector::FocusInspector(std::function<void()> on_verdict,
                               std::function<void(EditEntry)> on_edit)
    : on_verdict_(std::move(on_verdict)),
      on_edit_(std::move(on_edit)),
      thread_([this] { Run(); }) {}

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

void FocusInspector::Watch(std::string history_id, std::string pasted_text) {
  {
    const auto lock = std::scoped_lock{mutex_};
    watch_request_.emplace(std::move(history_id), std::move(pasted_text));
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

  auto watch = std::optional<ActiveWatch>{};
  const auto end_watch = [&watch, this](std::string_view reason) {
    const auto watched_seconds =
        std::chrono::duration<double>(Clock::now() - watch->started).count();
    const auto edited = watch->found ? Narrow(watch->latest) : std::string{};
    const auto kind =
        watch->found ? std::optional{ClassifyEdit(watch->pasted, watch->latest)}
                     : std::nullopt;
    on_edit_({.id = watch->history_id,
              .edited_text = edited,
              .kind = kind,
              .end_reason = watch->found ? std::string{reason}
                                         : std::string{"paste not found"},
              .watched_seconds = watched_seconds});
    watch.reset();
  };

  for (;;) {
    auto inspect = false;
    auto request = uint64_t{0};
    auto new_watch = std::optional<std::pair<std::string, std::string>>{};
    {
      auto lock = std::unique_lock{mutex_};
      const auto ready = [this] {
        return stopping_ || requested_ != completed_ ||
               watch_request_.has_value();
      };
      if (watch.has_value()) {
        wake_.wait_until(lock, watch->next_reading, ready);
      } else {
        wake_.wait(lock, ready);
      }
      if (stopping_) {
        break;
      }
      inspect = requested_ != completed_;
      request = requested_;
      new_watch = std::exchange(watch_request_, std::nullopt);
    }

    // A key-down inspection means the next dictation: the user is done
    // with the last one.
    if ((inspect || new_watch.has_value()) && watch.has_value()) {
      end_watch("next dictation");
    }
    if (new_watch.has_value() && automation != nullptr) {
      auto element = ComPtr<IUIAutomationElement>{};
      if (SUCCEEDED(automation->GetFocusedElement(&element)) &&
          element != nullptr &&
          !BooleanProperty(element.Get(), UIA_IsPasswordPropertyId)) {
        const auto now = Clock::now();
        watch = ActiveWatch{.history_id = std::move(new_watch->first),
                            .pasted = Widen(new_watch->second),
                            .element = element,
                            .started = now,
                            .next_reading = now + kFirstReadingDelay};
      }
    }
    if (watch.has_value() && !inspect && Clock::now() >= watch->next_reading) {
      const auto now = Clock::now();
      watch->next_reading = now + kWatchInterval;
      auto focused = ComPtr<IUIAutomationElement>{};
      auto same = BOOL{FALSE};
      const auto reading = ReadText(watch->element.Get());
      if (now - watch->started > kWatchLimit) {
        end_watch("timeout");
      } else if (FAILED(automation->GetFocusedElement(&focused)) ||
                 focused == nullptr ||
                 FAILED(automation->CompareElements(
                     focused.Get(), watch->element.Get(), &same)) ||
                 same == FALSE) {
        end_watch("focus moved");
      } else if (!reading.has_value()) {
        end_watch("text lost");
      } else if (!watch->found) {
        watch->found = watch->tracker.Start(*reading, watch->pasted);
        if (watch->found) {
          watch->latest = watch->pasted;
        } else if (now - watch->started > kPasteAppearsWithin) {
          end_watch("paste not found");
        }
      } else if (const auto found = watch->tracker.Find(*reading)) {
        watch->latest = *found;
      } else {
        // A cleared box is a message sent, with the last reading as the
        // final text; anything else lost the anchors.
        end_watch(reading->find_first_not_of(L" \t\r\n") == std::wstring::npos
                      ? "emptied"
                      : "anchors lost");
      }
    }
    if (!inspect) {
      continue;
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

  // A watch still running at exit is dropped unrecorded; its element is
  // released here, while COM is still initialized.
  watch.reset();
  automation_with_timeouts.Reset();
  automation.Reset();
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
}

}  // namespace sotto
