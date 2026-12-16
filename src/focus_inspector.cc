#include "focus_inspector.h"

#include <windows.h>
// UI Automation's headers need the COM declarations that
// WIN32_LEAN_AND_MEAN leaves out of windows.h.
#include <ole2.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <string_view>

#include "edit_tracker.h"
#include "log.h"
#include "reply.h"
#include "text_encoding.h"

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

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

// Somewhere to type: an edit control, not read-only, not a password. A
// document (a page, an LLM's answer) is not one, even with a text pattern.
bool IsTextBox(IUIAutomationElement* element) {
  auto control_type = CONTROLTYPEID{0};
  if (FAILED(element->get_CurrentControlType(&control_type)) ||
      control_type != UIA_EditControlTypeId ||
      BooleanProperty(element, UIA_IsPasswordPropertyId)) {
    return false;
  }
  return !(BooleanProperty(element, UIA_IsValuePatternAvailablePropertyId) &&
           BooleanProperty(element, UIA_ValueIsReadOnlyPropertyId));
}

HWND ForegroundTopLevelWindow() {
  return GetAncestor(GetForegroundWindow(), GA_ROOT);
}

// Hands each focus change to the inspector; called on a UI Automation
// thread.
class FocusChangedHandler
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          IUIAutomationFocusChangedEventHandler> {
 public:
  explicit FocusChangedHandler(
      std::function<void(IUIAutomationElement*)> on_focus)
      : on_focus_(std::move(on_focus)) {}

  STDMETHODIMP HandleFocusChangedEvent(IUIAutomationElement* sender) override {
    if (sender != nullptr) {
      on_focus_(sender);
    }
    return S_OK;
  }

 private:
  std::function<void(IUIAutomationElement*)> on_focus_;
};

// Whether text enclosed by this element belongs to a control rather than to
// what was written: a button, an icon, a menu item or a text box (whose
// placeholder a web page may draw as text), here or a few levels up.
bool IsInsideControl(IUIAutomationTreeWalker* walker,
                     IUIAutomationElement* element) {
  constexpr auto kLevels = 3;
  auto current = ComPtr<IUIAutomationElement>{element};
  for (auto level = 0; level < kLevels && current != nullptr; ++level) {
    auto control_type = CONTROLTYPEID{0};
    if (SUCCEEDED(current->get_CurrentControlType(&control_type)) &&
        (control_type == UIA_ButtonControlTypeId ||
         control_type == UIA_ImageControlTypeId ||
         control_type == UIA_MenuItemControlTypeId ||
         control_type == UIA_ToolBarControlTypeId ||
         control_type == UIA_EditControlTypeId)) {
      return true;
    }
    auto parent = ComPtr<IUIAutomationElement>{};
    if (FAILED(walker->GetParentElement(current.Get(), &parent)) ||
        parent == nullptr) {
      return false;
    }
    // Text directly in the document is never a control's.
    if (SUCCEEDED(parent->get_CurrentControlType(&control_type)) &&
        control_type == UIA_DocumentControlTypeId) {
      return false;
    }
    current = parent;
  }
  return false;
}

// The range's text, a line at a time, leaving out lines that belong to
// controls (see IsInsideControl); dropped counts those lines.
std::wstring TextOutsideControls(IUIAutomationTextRange* range,
                                 IUIAutomationTreeWalker* walker,
                                 int& dropped) {
  constexpr auto kMaximumLines = 2000;
  auto text = std::wstring{};
  auto cursor = ComPtr<IUIAutomationTextRange>{};
  if (FAILED(range->Clone(&cursor)) || cursor == nullptr ||
      FAILED(cursor->MoveEndpointByRange(TextPatternRangeEndpoint_End,
                                         cursor.Get(),
                                         TextPatternRangeEndpoint_Start))) {
    return {};
  }
  for (auto lines = 0; lines < kMaximumLines; ++lines) {
    auto line = ComPtr<IUIAutomationTextRange>{};
    auto moved = 0;
    if (FAILED(cursor->Clone(&line)) || line == nullptr ||
        FAILED(line->MoveEndpointByUnit(TextPatternRangeEndpoint_End,
                                        TextUnit_Line, 1, &moved)) ||
        moved == 0) {
      break;
    }
    // Some apps report a move that goes nowhere at the end of a line; that
    // is the end of the walk, not another line.
    auto advanced = 0;
    line->CompareEndpoints(TextPatternRangeEndpoint_End, cursor.Get(),
                           TextPatternRangeEndpoint_Start, &advanced);
    if (advanced <= 0) {
      // Stuck short of the selection's end: the whole selection is safer
      // than a quote cut off here.
      auto short_of_end = 0;
      cursor->CompareEndpoints(TextPatternRangeEndpoint_Start, range,
                               TextPatternRangeEndpoint_End, &short_of_end);
      if (short_of_end < 0) {
        return {};
      }
      break;
    }
    auto past_end = 0;
    line->CompareEndpoints(TextPatternRangeEndpoint_End, range,
                           TextPatternRangeEndpoint_End, &past_end);
    if (past_end > 0) {
      line->MoveEndpointByRange(TextPatternRangeEndpoint_End, range,
                                TextPatternRangeEndpoint_End);
    }
    auto enclosing = ComPtr<IUIAutomationElement>{};
    BSTR line_text = nullptr;
    if (SUCCEEDED(line->GetText(kMaximumTextCharacters, &line_text)) &&
        line_text != nullptr) {
      const auto in_control =
          SUCCEEDED(line->GetEnclosingElement(&enclosing)) &&
          enclosing != nullptr && IsInsideControl(walker, enclosing.Get());
      if (in_control) {
        dropped += SysStringLen(line_text) > 0 ? 1 : 0;
      } else {
        text.append(line_text, SysStringLen(line_text));
      }
      SysFreeString(line_text);
    }
    if (past_end >= 0) {
      break;
    }
    cursor->MoveEndpointByRange(TextPatternRangeEndpoint_Start, line.Get(),
                                TextPatternRangeEndpoint_End);
    cursor->MoveEndpointByRange(TextPatternRangeEndpoint_End, line.Get(),
                                TextPatternRangeEndpoint_End);
  }
  return text;
}

// The labels of the buttons, images and menu items anywhere in the
// document, for lines the line check missed.
std::vector<std::string> ControlLabels(IUIAutomation* automation,
                                       IUIAutomationElement* document) {
  auto labels = std::vector<std::string>{};
  auto conditions = std::array<ComPtr<IUIAutomationCondition>, 3>{};
  const auto types = std::array{UIA_ButtonControlTypeId, UIA_ImageControlTypeId,
                                UIA_MenuItemControlTypeId};
  for (auto index = size_t{0}; index < types.size(); ++index) {
    auto type = VARIANT{};
    type.vt = VT_I4;
    type.lVal = types[index];
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,
                                                   type, &conditions[index]))) {
      return labels;
    }
  }
  auto either = ComPtr<IUIAutomationCondition>{};
  auto controls = ComPtr<IUIAutomationCondition>{};
  auto found = ComPtr<IUIAutomationElementArray>{};
  if (FAILED(automation->CreateOrCondition(conditions[0].Get(),
                                           conditions[1].Get(), &either)) ||
      FAILED(automation->CreateOrCondition(either.Get(), conditions[2].Get(),
                                           &controls)) ||
      FAILED(document->FindAll(TreeScope_Subtree, controls.Get(), &found)) ||
      found == nullptr) {
    return labels;
  }
  auto count = 0;
  found->get_Length(&count);
  for (auto index = 0; index < count; ++index) {
    auto control = ComPtr<IUIAutomationElement>{};
    BSTR name = nullptr;
    if (FAILED(found->GetElement(index, &control)) || control == nullptr ||
        FAILED(control->get_CurrentName(&name)) || name == nullptr) {
      continue;
    }
    labels.push_back(Narrow(std::wstring{name, SysStringLen(name)}));
    SysFreeString(name);
  }
  return labels;
}

// The selected text of the focused element, or of the nearest ancestor that
// has text: in a web page, focus can rest on a container (a message, a
// region) while the selection belongs to the document around it. Ranges are
// joined by newlines; empty if there is none, it is a password, or the app
// does not show it.
std::string SelectedText(IUIAutomation* automation) {
  // A page's document is rarely more than this far above its focus.
  constexpr auto kMaximumAncestors = 30;
  auto element = ComPtr<IUIAutomationElement>{};
  auto walker = ComPtr<IUIAutomationTreeWalker>{};
  if (FAILED(automation->GetFocusedElement(&element)) || element == nullptr ||
      BooleanProperty(element.Get(), UIA_IsPasswordPropertyId) ||
      FAILED(automation->get_RawViewWalker(&walker)) || walker == nullptr) {
    return {};
  }
  auto pattern = ComPtr<IUIAutomationTextPattern>{};
  for (auto level = 0; level <= kMaximumAncestors && element != nullptr;
       ++level) {
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_TextPatternId,
                                               IID_PPV_ARGS(&pattern))) &&
        pattern != nullptr) {
      break;
    }
    auto parent = ComPtr<IUIAutomationElement>{};
    if (FAILED(walker->GetParentElement(element.Get(), &parent))) {
      break;
    }
    element = parent;
  }
  auto ranges = ComPtr<IUIAutomationTextRangeArray>{};
  if (pattern == nullptr || FAILED(pattern->GetSelection(&ranges)) ||
      ranges == nullptr) {
    return {};
  }
  auto count = 0;
  ranges->get_Length(&count);
  auto selection = std::wstring{};
  auto dropped = 0;
  for (auto index = 0; index < count; ++index) {
    auto range = ComPtr<IUIAutomationTextRange>{};
    if (FAILED(ranges->GetElement(index, &range)) || range == nullptr) {
      continue;
    }
    if (!selection.empty()) {
      selection += L'\n';
    }
    auto text = TextOutsideControls(range.Get(), walker.Get(), dropped);
    // An app whose ranges cannot be walked by line still gives the whole.
    BSTR whole = nullptr;
    if (text.empty() &&
        SUCCEEDED(range->GetText(kMaximumTextCharacters, &whole)) &&
        whole != nullptr) {
      text.assign(whole, SysStringLen(whole));
      SysFreeString(whole);
    }
    selection += text;
  }
  if (selection.empty()) {
    return {};
  }
  const auto cleaned = WithoutControls(
      Narrow(selection), ControlLabels(automation, element.Get()));
  Log("Reply: left out {} lines of controls from the selection", dropped);
  return cleaned;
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

void FocusInspector::Inspect(InspectOptions options) {
  {
    const auto lock = std::scoped_lock{mutex_};
    ++requested_;
    if (options.capture_selection) {
      capture_selection_ = true;
      selection_.clear();
    }
    return_to_text_box_ = return_to_text_box_ || options.return_to_text_box;
  }
  wake_.notify_one();
}

void FocusInspector::RememberTextBox(IUIAutomationElement* element) {
  if (!IsTextBox(element)) {
    return;
  }
  const auto window = ForegroundTopLevelWindow();
  const auto lock = std::scoped_lock{mutex_};
  text_box_ = element;
  text_box_window_ = window;
}

void FocusInspector::ReturnToTextBox(IUIAutomation* automation) {
  auto focused = ComPtr<IUIAutomationElement>{};
  if (SUCCEEDED(automation->GetFocusedElement(&focused)) &&
      focused != nullptr && IsTextBox(focused.Get())) {
    return;
  }
  auto box = ComPtr<IUIAutomationElement>{};
  auto window = HWND{nullptr};
  {
    const auto lock = std::scoped_lock{mutex_};
    box = text_box_;
    window = text_box_window_;
  }
  if (box == nullptr) {
    Log("Focus: no text box has had focus to return the reply to");
    return;
  }
  if (window != ForegroundTopLevelWindow()) {
    Log("Focus: the last text box is in another window; the reply goes "
        "where focus is");
    return;
  }
  const auto result = box->SetFocus();
  if (FAILED(result)) {
    Log("Focus: returning to the last text box failed ({})",
        HresultString(result));
    return;
  }
  // A web page moves its focus a moment after being asked; the paste waits
  // for this inspection, so wait for the focus to arrive.
  constexpr auto kArrivalWait = std::chrono::milliseconds{150};
  constexpr auto kArrivalPoll = std::chrono::milliseconds{10};
  const auto deadline = Clock::now() + kArrivalWait;
  while (Clock::now() < deadline) {
    focused.Reset();
    if (SUCCEEDED(automation->GetFocusedElement(&focused)) &&
        focused != nullptr && IsTextBox(focused.Get())) {
      Log("Focus: returned to the last text box for the reply");
      return;
    }
    std::this_thread::sleep_for(kArrivalPoll);
  }
  Log("Focus: asked the last text box to take focus, but focus stayed on "
      "{}",
      focused != nullptr ? LocalizedControlType(focused.Get())
                         : std::string{"nothing"});
}

std::string FocusInspector::TakeSelection() {
  const auto lock = std::scoped_lock{mutex_};
  return std::exchange(selection_, std::string{});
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

  const auto focus_handler = Microsoft::WRL::Make<FocusChangedHandler>(
      [this](IUIAutomationElement* element) { RememberTextBox(element); });
  const auto watching_focus = automation != nullptr &&
                              focus_handler != nullptr &&
                              SUCCEEDED(automation->AddFocusChangedEventHandler(
                                  nullptr, focus_handler.Get()));
  if (automation != nullptr && !watching_focus) {
    Log("Focus: watching focus changes failed; replies paste where focus is");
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
    auto capture = false;
    auto return_to_text_box = false;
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
      capture = std::exchange(capture_selection_, false);
      return_to_text_box = std::exchange(return_to_text_box_, false);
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

    // First, before the user can move focus to where the reply goes.
    if (capture && automation != nullptr) {
      auto selection = SelectedText(automation.Get());
      const auto lock = std::scoped_lock{mutex_};
      selection_ = std::move(selection);
    }
    if (return_to_text_box && automation != nullptr) {
      ReturnToTextBox(automation.Get());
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
  if (watching_focus) {
    automation->RemoveFocusChangedEventHandler(focus_handler.Get());
  }
  {
    const auto lock = std::scoped_lock{mutex_};
    text_box_.Reset();
  }
  automation_with_timeouts.Reset();
  automation.Reset();
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
}

}  // namespace sotto
