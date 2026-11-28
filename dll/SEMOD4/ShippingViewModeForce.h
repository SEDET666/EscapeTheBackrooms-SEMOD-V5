#pragma once

#include <string>

namespace semod::shipping_view_mode {

// UE4.27 shipping builds gate `viewmode` behind AllowDebugViewmodes(), whose
// r.ForceDebugViewModes cvar is read-only after startup.  Locate that guard by
// its engine diagnostic string and detour only the zero-argument guard to
// return true.  No viewport offsets or game-specific absolute addresses are
// hard-coded.
bool EnsureDebugViewModesAllowed(std::string* error = nullptr) noexcept;
bool IsDebugViewModeOverrideInstalled() noexcept;

} // namespace semod::shipping_view_mode
