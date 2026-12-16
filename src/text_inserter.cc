#include "text_inserter.h"

#include <array>
#include <cstring>
#include <span>

#include "log.h"
#include "text_encoding.h"

namespace sotto {

namespace {

// Long enough for the target app to read the clipboard after receiving
// Ctrl+V; restoring sooner can paste the old contents.
constexpr auto kRestoreDelayMilliseconds = UINT{300};
constexpr auto kClipboardAttempts = 10;
constexpr auto kClipboardRetryMilliseconds = DWORD{5};

bool OpenClipboardWithRetry(HWND owner) {
  for (auto attempt = 0; attempt < kClipboardAttempts; ++attempt) {
    if (OpenClipboard(owner) != 0) {
      return true;
    }
    Sleep(kClipboardRetryMilliseconds);
  }
  Log("Insert: the clipboard is held by another app (error {})",
      GetLastError());
  return false;
}

bool IsGdiHandleFormat(UINT format) {
  switch (format) {
    case CF_BITMAP:
    case CF_DSPBITMAP:
    case CF_ENHMETAFILE:
    case CF_DSPENHMETAFILE:
    case CF_METAFILEPICT:
    case CF_DSPMETAFILEPICT:
    case CF_PALETTE:
    case CF_OWNERDISPLAY:
      return true;
    default:
      return false;
  }
}

HGLOBAL CopyToGlobal(const void* bytes, size_t size) {
  const auto global = GlobalAlloc(GMEM_MOVEABLE, size == 0 ? 1 : size);
  if (global == nullptr) {
    return nullptr;
  }
  if (size > 0) {
    void* destination = GlobalLock(global);
    if (destination == nullptr) {
      GlobalFree(global);
      return nullptr;
    }
    std::memcpy(destination, bytes, size);
    GlobalUnlock(global);
  }
  return global;
}

// Ownership passes to the clipboard only on success.
bool SetClipboardBytes(UINT format, const void* bytes, size_t size) {
  const auto global = CopyToGlobal(bytes, size);
  if (global == nullptr) {
    return false;
  }
  if (SetClipboardData(format, global) == nullptr) {
    GlobalFree(global);
    return false;
  }
  return true;
}

// Takes every memory-backed format. Pictures survive through CF_DIB, from
// which Windows synthesizes CF_BITMAP.
std::vector<std::pair<UINT, std::vector<uint8_t>>> SnapshotOpenClipboard() {
  auto snapshot = std::vector<std::pair<UINT, std::vector<uint8_t>>>{};
  for (auto format = EnumClipboardFormats(0); format != 0;
       format = EnumClipboardFormats(format)) {
    if (IsGdiHandleFormat(format)) {
      continue;
    }
    const auto handle = GetClipboardData(format);
    if (handle == nullptr) {
      continue;
    }
    const void* bytes = GlobalLock(handle);
    if (bytes == nullptr) {
      continue;
    }
    const auto* begin = static_cast<const uint8_t*>(bytes);
    snapshot.emplace_back(
        format, std::vector<uint8_t>(begin, begin + GlobalSize(handle)));
    GlobalUnlock(handle);
  }
  return snapshot;
}

INPUT KeyEvent(WORD virtual_key, bool up) {
  auto input = INPUT{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = virtual_key;
  input.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
  return input;
}

// Sends the keys as one batch, so nothing the user types lands between them.
bool SendKeys(std::span<const INPUT> inputs) {
  const auto sent = SendInput(static_cast<UINT>(inputs.size()),
                              const_cast<INPUT*>(inputs.data()), sizeof(INPUT));
  if (sent != inputs.size()) {
    Log("Insert: SendInput was blocked (error {}); the focused app may run "
        "elevated",
        GetLastError());
    return false;
  }
  return true;
}

}  // namespace

bool CopyTextToClipboard(HWND owner, const std::string& utf8_text) {
  if (!OpenClipboardWithRetry(owner)) {
    return false;
  }
  EmptyClipboard();
  const auto text = Widen(utf8_text);
  const auto copied = SetClipboardBytes(CF_UNICODETEXT, text.c_str(),
                                        (text.size() + 1) * sizeof(wchar_t));
  CloseClipboard();
  return copied;
}

TextInserter::TextInserter(HWND owner)
    : owner_(owner),
      exclude_from_history_format_(RegisterClipboardFormatW(
          L"ExcludeClipboardContentFromMonitorProcessing")) {}

TextInserter::~TextInserter() {
  if (restore_pending_) {
    RestoreClipboard();
  }
}

bool TextInserter::Insert(const std::string& utf8_text, bool press_enter) {
  if (!OpenClipboardWithRetry(owner_)) {
    return false;
  }
  // A paste still waiting to restore already holds the user's own
  // clipboard; snapshotting now would save our previous dictation instead.
  if (!restore_pending_) {
    saved_clipboard_ = SnapshotOpenClipboard();
  }
  EmptyClipboard();
  const auto text = Widen(utf8_text);
  const auto text_set = SetClipboardBytes(CF_UNICODETEXT, text.c_str(),
                                          (text.size() + 1) * sizeof(wchar_t));
  // Keeps dictations out of Win+V clipboard history; harmless if it fails.
  static_cast<void>(
      SetClipboardBytes(exclude_from_history_format_, nullptr, 0));
  CloseClipboard();
  sequence_after_paste_ = GetClipboardSequenceNumber();
  restore_pending_ = true;
  SetTimer(owner_, kRestoreTimerId, kRestoreDelayMilliseconds, nullptr);
  if (!text_set) {
    Log("Insert: putting the text on the clipboard failed");
    return false;
  }
  const auto paste =
      std::array{KeyEvent(VK_CONTROL, false), KeyEvent('V', false),
                 KeyEvent('V', true),         KeyEvent(VK_CONTROL, true),
                 KeyEvent(VK_RETURN, false),  KeyEvent(VK_RETURN, true)};
  // Enter goes in the same batch, so the app handles it after the paste.
  return SendKeys(std::span{paste}.first(press_enter ? 6 : 4));
}

bool TextInserter::ReleaseWithoutMenu(WORD virtual_key) {
  // Unassigned in the virtual-key table.
  constexpr auto kUnassignedKey = WORD{0xE8};
  auto key_up = KeyEvent(virtual_key, true);
  // The right-hand and Windows keys are extended keys; without the flag the
  // key-up can read as the left-hand one.
  if (virtual_key == VK_RWIN || virtual_key == VK_LWIN ||
      virtual_key == VK_RMENU || virtual_key == VK_RCONTROL) {
    key_up.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  }
  // One batch, so nothing comes between the mask and the key-up.
  const auto release = std::array{KeyEvent(kUnassignedKey, false),
                                  KeyEvent(kUnassignedKey, true), key_up};
  return SendKeys(release);
}

bool TextInserter::PressEnter() {
  const auto enter =
      std::array{KeyEvent(VK_RETURN, false), KeyEvent(VK_RETURN, true)};
  return SendKeys(enter);
}

void TextInserter::RestoreClipboard() {
  KillTimer(owner_, kRestoreTimerId);
  restore_pending_ = false;
  const auto snapshot = std::move(saved_clipboard_);
  saved_clipboard_.clear();
  // Something was copied since the paste; it wins.
  if (GetClipboardSequenceNumber() != sequence_after_paste_) {
    return;
  }
  if (!OpenClipboardWithRetry(owner_)) {
    return;
  }
  EmptyClipboard();
  for (const auto& [format, bytes] : snapshot) {
    if (!SetClipboardBytes(format, bytes.data(), bytes.size())) {
      Log("Insert: restoring clipboard format {} failed", format);
    }
  }
  CloseClipboard();
}

}  // namespace sotto
