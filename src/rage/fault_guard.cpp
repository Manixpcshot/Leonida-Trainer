// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from letilav0/VISE (core/src/fault_guard.cpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include "fault_guard.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#ifdef exception_code
#  undef exception_code
#endif

#include <cstddef>

namespace vc::rage {
namespace {

struct CapturedFault {
    std::uint32_t exception_code = 0u;
    std::uintptr_t exception_address = 0u;
    std::uintptr_t fault_ip = 0u;
    std::uint64_t fault_addr = 0u;
    std::uint32_t access_type = 0u;
    bool has_access_info = false;
};

LONG SehFilter(EXCEPTION_POINTERS* info, CapturedFault* out) noexcept {
    if (!info || !info->ExceptionRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (out) {
        out->exception_code = static_cast<std::uint32_t>(code);
        out->exception_address = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);

        std::uintptr_t ip = out->exception_address;
        if (info->ContextRecord) {
#if defined(_M_AMD64) || defined(_M_X64)
            if (info->ContextRecord->Rip != 0u) {
                ip = static_cast<std::uintptr_t>(info->ContextRecord->Rip);
            }
#elif defined(_M_IX86)
            if (info->ContextRecord->Eip != 0u) {
                ip = static_cast<std::uintptr_t>(info->ContextRecord->Eip);
            }
#endif
        }
        out->fault_ip = ip;

        if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR) &&
            info->ExceptionRecord->NumberParameters >= 2u) {
            out->has_access_info = true;
            out->access_type = static_cast<std::uint32_t>(info->ExceptionRecord->ExceptionInformation[0]);
            out->fault_addr = static_cast<std::uint64_t>(info->ExceptionRecord->ExceptionInformation[1]);
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// Isolated SEH helper containing no objects requiring C++ stack unwinding.
__declspec(noinline) bool InvokeSehRaw(GuardedFn fn, void* user, CapturedFault* out) noexcept {
    __try {
        fn(user);
        return false;
    } __except (SehFilter(GetExceptionInformation(), out)) {
        return true;
    }
}

} // namespace

FaultReport InvokeGuarded(GuardedFn fn, void* user) noexcept {
    FaultReport report{};
    if (!fn) {
        return report;
    }

    CapturedFault captured{};
    if (!InvokeSehRaw(fn, user, &captured)) {
        return report;
    }

    report.faulted = true;
    report.exception_code = captured.exception_code;
    report.exception_address = static_cast<std::uint64_t>(captured.exception_address);
    report.fault_ip = static_cast<std::uint64_t>(captured.fault_ip);
    report.fault_addr = captured.fault_addr;
    report.access_type = captured.access_type;
    report.has_access_info = captured.has_access_info;
    return report;
}

} // namespace vc::rage
