// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Adapted from letilav0/VISE (core/include/vise/fault_guard.hpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include <cstdint>

#ifdef exception_code
#  undef exception_code
#endif

namespace vc::rage {

inline constexpr std::uint32_t kFaultAccessRead = 0u;
inline constexpr std::uint32_t kFaultAccessWrite = 1u;
inline constexpr std::uint32_t kFaultAccessDep = 8u;

struct FaultReport {
    bool faulted = false;
    std::uint32_t exception_code = 0u;
    std::uint64_t exception_address = 0u;
    std::uint64_t fault_ip = 0u;
    std::uint64_t fault_addr = 0u;
    std::uint32_t access_type = 0u;
    bool has_access_info = false;
};

using GuardedFn = void (*)(void* user);

// Invokes fn(user) inside a Windows SEH __try/__except boundary while allowing
// debugger exceptions (EXCEPTION_BREAKPOINT, EXCEPTION_SINGLE_STEP) to propagate.
FaultReport InvokeGuarded(GuardedFn fn, void* user) noexcept;

} // namespace vc::rage
