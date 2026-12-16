#pragma once

#include <optional>
#include <string>
#include <vector>

namespace sotto {

// Follows one pasted dictation through later readings of the text box it was
// pasted into, to learn what the user changed it to. The dictation is found
// in the first reading and remembered by the text just before and after it;
// in a later reading, whatever lies between those anchors is the dictation as
// edited. Only that span is ever kept, never the rest of the text box.
class EditTracker {
 public:
  // False if the pasted text is not in the reading (the app changed it, or
  // the paste did not land), in which case nothing can be tracked.
  bool Start(const std::wstring& reading, const std::wstring& pasted);

  // The dictation as it now reads, without surrounding whitespace, or
  // nothing if its anchors are gone (the text around it changed too, or the
  // box was cleared).
  [[nodiscard]] std::optional<std::wstring> Find(
      const std::wstring& reading) const;

 private:
  std::wstring before_;
  std::wstring after_;
  // Anchors that ran to the start or the end of the box must stay there: a
  // short one ("Hi " or ". ") would otherwise match anywhere.
  bool before_is_start_ = false;
  bool after_is_end_ = false;
  // When the dictation was all the box held, there are no anchors, and a
  // reading must share one of these words with it: an emptied chat box
  // reports its placeholder ("Queue another message...") as its text.
  std::vector<std::wstring> pasted_words_;
};

}  // namespace sotto
