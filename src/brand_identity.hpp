// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Who made this binary and where its source is, kept in a read-only PE section of its own
// (.ltinfo) so any PE viewer can read it.
#include "version.h"

#define LT_BANNER "Leonida Trainer by Manixpcshot - github.com/Manixpcshot"

namespace lt {

inline constexpr char kBanner[] = LT_BANNER;

#pragma section(".ltinfo", read)
__declspec(allocate(".ltinfo")) inline const char kIdentity[] =
    "Project: Leonida Trainer\n"
    "Version: " LEONIDATRAINER_VERSION_STRING "\n"
    "Author: Manixpcshot\n"
    "Repository: https://github.com/Manixpcshot (project: Leonida Trainer)\n"
    "License: GPL-3.0-or-later\n"
    "Based on: VImenu by PEVsufferer (GPL-3.0-or-later)\n";

// Called at startup: a volatile read the optimizer must keep, so /O2 and /OPT:REF keep kIdentity.
inline char AnchorIdentity() noexcept {
    return *static_cast<const volatile char*>(kIdentity);
}

}  // namespace nd
