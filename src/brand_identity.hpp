// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Who made this binary and where its source is, kept in a read-only PE section of its own
// (.ndinfo) so any PE viewer can read it.
#include "version.h"

#define ND_BANNER "NeonDrive by Manixpcshot - github.com/Manixpcshot"

namespace nd {

inline constexpr char kBanner[] = ND_BANNER;

#pragma section(".ndinfo", read)
__declspec(allocate(".ndinfo")) inline const char kIdentity[] =
    "Project: NeonDrive\n"
    "Version: " NEONDRIVE_VERSION_STRING "\n"
    "Author: Manixpcshot\n"
    "Repository: https://github.com/Manixpcshot (project: NeonDrive)\n"
    "License: GPL-3.0-or-later\n"
    "Based on: VImenu by PEVsufferer (GPL-3.0-or-later)\n";

// Called at startup: a volatile read the optimizer must keep, so /O2 and /OPT:REF keep kIdentity.
inline char AnchorIdentity() noexcept {
    return *static_cast<const volatile char*>(kIdentity);
}

}  // namespace nd
