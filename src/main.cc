#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdio>
#include <cwchar>
#include <memory>
#include <string>
#include <tuple>

#include "audio_capture.h"
#include "config.h"
#include "controller.h"
#include "focus_inspector.h"
#include "history.h"
#include "keyboard_hook.h"
#include "live_overlay.h"
#include "log.h"
#include "login_startup.h"
#include "text_inserter.h"
#include "transcriber.h"
#include "tray_icon.h"
#include "unpasted_text_window.h"

namespace sotto {

namespace {

constexpr UINT kTrayMessage = WM_APP + 10;
constexpr UINT kTranscriberReadyMessage = WM_APP + 11;
constexpr UINT kTranscriptMessage = WM_APP + 12;
constexpr UINT kPartialTextMessage = WM_APP + 13;
constexpr UINT kFocusVerdictMessage = WM_APP + 14;
// WPARAM: whether speech was heard; LPARAM: the utterance id.
constexpr UINT kSilenceMessage = WM_APP + 15;
constexpr UINT kEditMessage = WM_APP + 16;

// TextInserter::kRestoreTimerId is 1 on the same window.
constexpr auto kRecordingCheckTimerId = UINT_PTR{2};
constexpr auto kRecordingCheckIntervalMilliseconds = UINT{250};

// Carry results from the transcriber thread to the UI thread.
struct TranscriptMessage {
  uint64_t utterance_id;
  UtteranceResult result;
};
struct PartialTextMessage {
  uint64_t utterance_id;
  std::string final_text;
  std::string provisional_text;
};

// Posts payload in the message's LPARAM; the window procedure takes it back
// with TakePosted. If posting fails, the payload is freed here.
template <typename Payload>
void PostOwned(HWND window, UINT message, std::unique_ptr<Payload> payload) {
  if (PostMessageW(window, message, 0,
                   reinterpret_cast<LPARAM>(payload.get())) != 0) {
    std::ignore = payload.release();
  }
}

template <typename Payload>
std::unique_ptr<Payload> TakePosted(LPARAM l_param) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return std::unique_ptr<Payload>{reinterpret_cast<Payload*>(l_param)};
}

struct Application {
  Config config;
  HWND window = nullptr;
  std::unique_ptr<TrayIcon> tray;
  std::unique_ptr<TextInserter> inserter;
  std::unique_ptr<History> history;
  std::unique_ptr<Transcriber> transcriber;
  std::unique_ptr<AudioCapture> capture;
  std::unique_ptr<LiveOverlay> overlay;
  std::unique_ptr<UnpastedTextWindow> unpasted;
  std::unique_ptr<FocusInspector> focus;
  std::unique_ptr<Controller> controller;
};

// The window procedure is a plain function, so it reaches the application
// through this; only the UI thread touches it.
Application* application = nullptr;
UINT taskbar_created_message = 0;

// Opening the clipboard needs the window, so a restore still pending is done
// here rather than in the inserter's destructor.
void DestroyMainWindow() {
  if (application->inserter->RestorePending()) {
    application->inserter->RestoreClipboard();
  }
  DestroyWindow(application->window);
}

void HandleTrayMenu() {
  // A copy: the history can change while the menu is open.
  const auto recent = application->history->Recent();
  const auto choice = application->tray->ShowMenu(
      recent, StartsAtLogin(), application->controller->Paused());
  switch (choice.kind) {
    case TrayIcon::MenuChoice::Kind::kCopyRecent:
      if (!CopyTextToClipboard(application->window,
                               recent[choice.recent_index])) {
        Log("Tray: copying a recent dictation failed");
      }
      return;
    case TrayIcon::MenuChoice::Kind::kTogglePause:
      application->controller->SetPaused(!application->controller->Paused());
      return;
    case TrayIcon::MenuChoice::Kind::kToggleStartAtLogin:
      static_cast<void>(SetStartsAtLogin(!StartsAtLogin()));
      return;
    case TrayIcon::MenuChoice::Kind::kOpenDataFolder:
      // ShellExecute reports success as a value above 32.
      if (reinterpret_cast<INT_PTR>(ShellExecuteW(
              nullptr, L"open", application->config.data_directory.c_str(),
              nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
        Log("Tray: opening the data folder failed");
      }
      return;
    case TrayIcon::MenuChoice::Kind::kQuit:
      DestroyMainWindow();
      return;
    case TrayIcon::MenuChoice::Kind::kNone:
      return;
  }
}

LRESULT CALLBACK WindowProcedure(HWND window,
                                 UINT message,
                                 WPARAM w_param,
                                 LPARAM l_param) {
  if (application == nullptr || application->controller == nullptr) {
    return DefWindowProcW(window, message, w_param, l_param);
  }
  auto& controller = *application->controller;
  switch (message) {
    case kHotkeyDownMessage:
      controller.OnHotkeyDown(static_cast<Hotkey>(w_param));
      return 0;
    case kHotkeyUpMessage:
      // The hook held this key-up back; it is sent whatever state Sotto is
      // in, paused included, or the key would stay down.
      if (static_cast<Hotkey>(w_param) == Hotkey::kReply &&
          !application->inserter->ReleaseWithoutMenu(static_cast<WORD>(
              application->config.reply_hotkey_virtual_key))) {
        Log("Releasing the reply hotkey failed; it may read as held");
      }
      controller.OnHotkeyUp(static_cast<Hotkey>(w_param));
      return 0;
    case kOtherKeyMessage:
      controller.OnOtherKey(static_cast<UINT>(w_param));
      return 0;
    case WM_INPUT:
      OnRawInput(l_param);
      // Lets Windows free the input.
      return DefWindowProcW(window, message, w_param, l_param);
    case kSilenceMessage:
      controller.OnSilence(static_cast<uint64_t>(l_param), w_param != 0);
      return 0;
    case kTranscriberReadyMessage:
      controller.OnTranscriberReady(w_param != 0);
      return 0;
    case kTranscriptMessage: {
      const auto transcript = TakePosted<TranscriptMessage>(l_param);
      controller.OnTranscript(transcript->utterance_id,
                              std::move(transcript->result));
      return 0;
    }
    case kPartialTextMessage: {
      const auto partial = TakePosted<PartialTextMessage>(l_param);
      controller.OnPartialText(partial->utterance_id, partial->final_text,
                               partial->provisional_text);
      return 0;
    }
    case kFocusVerdictMessage:
      controller.OnFocusVerdict();
      return 0;
    case kEditMessage: {
      const auto edit = TakePosted<EditEntry>(l_param);
      Log("Watched the paste for {:.1f} s: {} ({})", edit->watched_seconds,
          edit->kind.has_value() ? EditKindName(*edit->kind) : "not found",
          edit->end_reason);
      application->history->RecordEdit(*edit);
      return 0;
    }
    case kTrayMessage:
      if (LOWORD(l_param) == WM_LBUTTONUP || LOWORD(l_param) == WM_RBUTTONUP ||
          LOWORD(l_param) == WM_CONTEXTMENU) {
        HandleTrayMenu();
      }
      return 0;
    case WM_TIMER:
      if (w_param == TextInserter::kRestoreTimerId) {
        application->inserter->RestoreClipboard();
      } else if (w_param == kRecordingCheckTimerId) {
        controller.CheckRecording();
      } else if (w_param == Controller::kPasteWaitTimerId) {
        controller.OnPasteWaitTimer();
      } else if (w_param == Controller::kStopTimerId) {
        KillTimer(window, Controller::kStopTimerId);
        PostMessageW(window, WM_CLOSE, 0, 0);
      }
      return 0;
    case WM_CLOSE:
      if (controller.StopWhenIdle()) {
        return 0;
      }
      DestroyMainWindow();
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  if (message == taskbar_created_message) {
    application->tray->Add();
    return 0;
  }
  return DefWindowProcW(window, message, w_param, l_param);
}

HWND CreateHiddenWindow(HINSTANCE instance) {
  auto window_class = WNDCLASSEXW{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = WindowProcedure;
  window_class.hInstance = instance;
  window_class.lpszClassName = L"SottoWindow";
  if (RegisterClassExW(&window_class) == 0) {
    return nullptr;
  }
  // A real top-level window, never shown, rather than a message-only one:
  // those miss the TaskbarCreated broadcast.
  return CreateWindowExW(0, window_class.lpszClassName, L"Sotto", WS_OVERLAPPED,
                         0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
}

void OpenDebugConsole() {
  if (AllocConsole() == 0) {
    return;
  }
  FILE* stream = nullptr;
  freopen_s(&stream, "CONOUT$", "w", stdout);
  freopen_s(&stream, "CONOUT$", "w", stderr);
  SetConsoleOutputCP(CP_UTF8);
}

int Run(HINSTANCE instance, bool debug_console) {
  const auto single_instance =
      CreateMutexW(nullptr, TRUE, L"Local\\Sotto.SingleInstance");
  if (single_instance == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
    return 0;
  }
  if (debug_console) {
    OpenDebugConsole();
  }
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const auto com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  auto app = Application{};
  application = &app;
  app.config = LoadConfig();
  InitLog(app.config.data_directory / "sotto.log", debug_console);
  Log("Starting; models in {}", app.config.models_directory.string());

  taskbar_created_message = RegisterWindowMessageW(L"TaskbarCreated");
  app.window = CreateHiddenWindow(instance);
  if (app.window == nullptr) {
    Log("Creating the window failed (error {})", GetLastError());
    return 1;
  }
  const auto window = app.window;
  app.tray = std::make_unique<TrayIcon>(window, kTrayMessage);
  app.inserter = std::make_unique<TextInserter>(window);
  app.history =
      std::make_unique<History>(app.config.data_directory / "history");
  app.transcriber = std::make_unique<Transcriber>(
      app.config,
      Transcriber::Callbacks{
          .on_ready =
              [window](bool loaded) {
                PostMessageW(window, kTranscriberReadyMessage, loaded ? 1 : 0,
                             0);
              },
          .on_partial =
              [window](uint64_t utterance_id, std::string final_text,
                       std::string provisional_text) {
                PostOwned(
                    window, kPartialTextMessage,
                    std::make_unique<PartialTextMessage>(
                        PartialTextMessage{utterance_id, std::move(final_text),
                                           std::move(provisional_text)}));
              },
          .on_result =
              [window](uint64_t utterance_id, UtteranceResult result) {
                PostOwned(window, kTranscriptMessage,
                          std::make_unique<TranscriptMessage>(TranscriptMessage{
                              utterance_id, std::move(result)}));
              },
          .on_silence =
              [window](uint64_t utterance_id, bool heard_speech) {
                PostMessageW(window, kSilenceMessage, heard_speech ? 1 : 0,
                             static_cast<LPARAM>(utterance_id));
              }});
  auto& transcriber = *app.transcriber;
  app.capture = std::make_unique<AudioCapture>(
      [&transcriber](const float* samples, size_t count) {
        transcriber.PushAudio(samples, count);
      });
  app.overlay = std::make_unique<LiveOverlay>(instance, window);
  app.unpasted = std::make_unique<UnpastedTextWindow>(instance, window);
  app.focus = std::make_unique<FocusInspector>(
      [window] { PostMessageW(window, kFocusVerdictMessage, 0, 0); },
      [window](EditEntry edit) {
        PostOwned(window, kEditMessage,
                  std::make_unique<EditEntry>(std::move(edit)));
      });
  app.controller = std::make_unique<Controller>(
      app.config, ControllerParts{.window = window,
                                  .capture = *app.capture,
                                  .transcriber = *app.transcriber,
                                  .inserter = *app.inserter,
                                  .tray = *app.tray,
                                  .history = *app.history,
                                  .overlay = *app.overlay,
                                  .unpasted = *app.unpasted,
                                  .focus = *app.focus});

  SetTimer(window, kRecordingCheckTimerId, kRecordingCheckIntervalMilliseconds,
           nullptr);
  if (!InstallKeyboardHook(window, app.config.hotkey_virtual_key,
                           app.config.reply_hotkey_virtual_key)) {
    Log("Installing the keyboard hook failed (error {})", GetLastError());
    app.controller->Fail();
  }
  WatchForRemovedHook(window);

  auto message = MSG{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  UninstallKeyboardHook();
  // The controller refers to everything else, so it goes first. The capture
  // thread feeds the transcriber, so it stops before the transcriber goes.
  app.controller.reset();
  app.overlay.reset();
  app.capture.reset();
  app.transcriber.reset();
  app.focus.reset();
  app.unpasted.reset();
  app.inserter.reset();
  app.tray.reset();
  // Writes what is still queued before "Stopped" and before the
  // single-instance mutex is released, so a new Sotto never appends to the
  // history files alongside this one.
  app.history.reset();
  application = nullptr;
  Log("Stopped");
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
  CloseHandle(single_instance);
  return 0;
}

}  // namespace

}  // namespace sotto

// The parameters keep the SDK's names: clang-tidy wants a definition to match
// its declaration, and the SDK declares wWinMain.
int WINAPI wWinMain(HINSTANCE hInstance,
                    HINSTANCE /*hPrevInstance*/,
                    PWSTR lpCmdLine,
                    int /*nShowCmd*/) {
  const auto debug_console = wcsstr(lpCmdLine, L"--console") != nullptr;
  return sotto::Run(hInstance, debug_console);
}
