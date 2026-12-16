#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sotto {

// Pastes text into the focused app through the clipboard and Ctrl+V, then
// puts the user's clipboard back. UI thread only.
class TextInserter {
 public:
  static constexpr UINT_PTR kRestoreTimerId = 1;

  explicit TextInserter(HWND owner);
  ~TextInserter();

  TextInserter(const TextInserter&) = delete;
  TextInserter& operator=(const TextInserter&) = delete;
  TextInserter(TextInserter&&) = delete;
  TextInserter& operator=(TextInserter&&) = delete;

  // Pastes the text, then presses Enter if press_enter. False, with the
  // reason logged, if the text could not be put on the clipboard or the keys
  // could not be sent.
  bool Insert(const std::string& utf8_text, bool press_enter);
  // Enter alone, for a send with nothing dictated.
  bool PressEnter();
  // Releases a Windows or Alt key whose key-up the hook held back, right
  // after a key no app acts on, so that the Start menu, or the focused app's
  // menu, does not open as if the key had been pressed alone.
  bool ReleaseWithoutMenu(WORD virtual_key);
  // Called on the owner's WM_TIMER for kRestoreTimerId.
  void RestoreClipboard();
  [[nodiscard]] bool RestorePending() const { return restore_pending_; }

 private:
  using ClipboardSnapshot = std::vector<std::pair<UINT, std::vector<uint8_t>>>;

  HWND owner_;
  const UINT exclude_from_history_format_;
  ClipboardSnapshot saved_clipboard_;
  bool restore_pending_ = false;
  DWORD sequence_after_paste_ = 0;
};

// Puts text on the clipboard the ordinary way, for the user to paste
// themselves: it stays there, and it does appear in Win+V history.
bool CopyTextToClipboard(HWND owner, const std::string& utf8_text);

}  // namespace sotto
