#pragma once

namespace sotto {

// Starting Sotto at login, through the current user's Run key. It points at
// this exe wherever it is, so a rebuilt exe in the same place keeps starting.
[[nodiscard]] bool StartsAtLogin();
// False, with the reason logged, if the registry could not be changed.
bool SetStartsAtLogin(bool enabled);

}  // namespace sotto
