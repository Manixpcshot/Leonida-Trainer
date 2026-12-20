// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from letilav0/VISE (core/src/inline_hook.cpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include "inline_hook.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <cstring>
#include <string_view>

namespace vc::rage {
namespace {

void SetError(std::string* outError, std::string_view message) {
    if (outError != nullptr) {
        outError->assign(message);
    }
}

void WriteAbsJmp64(uint8_t* dst, std::uintptr_t address) noexcept {
    // FF 25 00 00 00 00 <u64> : jmp qword ptr [rip + 0]
    dst[0] = 0xFFu;
    dst[1] = 0x25u;
    dst[2] = 0x00u;
    dst[3] = 0x00u;
    dst[4] = 0x00u;
    dst[5] = 0x00u;
    const uint64_t addr64 = static_cast<uint64_t>(address);
    std::memcpy(dst + 6u, &addr64, sizeof(addr64));
}

bool IsAbsJmp64(const uint8_t* bytes) noexcept {
    return bytes[0] == 0xFFu && bytes[1] == 0x25u &&
           bytes[2] == 0x00u && bytes[3] == 0x00u &&
           bytes[4] == 0x00u && bytes[5] == 0x00u;
}

bool IsExecutableAddress(std::uintptr_t address) noexcept {
    constexpr std::uintptr_t kMaxUserAddress = 0x00007FFFFFFEFFFFull;
    constexpr DWORD kExecProtectMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (address < 0x10000u || address > kMaxUserAddress) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return false;
    }
    return mbi.State == MEM_COMMIT &&
           (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0u &&
           (mbi.Protect & kExecProtectMask) != 0u;
}

} // namespace

InlineHook::~InlineHook() noexcept {
    (void)Uninstall();
}

InlineHook::InlineHook(InlineHook&& other) noexcept
    : target_(other.target_),
      detour_(other.detour_),
      trampoline_(other.trampoline_),
      originalBytes_(other.originalBytes_),
      patchLen_(other.patchLen_),
      installed_(other.installed_),
      chained_(other.chained_) {
    other.target_ = nullptr;
    other.detour_ = nullptr;
    other.trampoline_ = nullptr;
    other.originalBytes_.fill(0);
    other.patchLen_ = 0u;
    other.installed_ = false;
    other.chained_ = false;
}

InlineHook& InlineHook::operator=(InlineHook&& other) noexcept {
    if (this != &other) {
        (void)Uninstall();
        target_ = other.target_;
        detour_ = other.detour_;
        trampoline_ = other.trampoline_;
        originalBytes_ = other.originalBytes_;
        patchLen_ = other.patchLen_;
        installed_ = other.installed_;
        chained_ = other.chained_;

        other.target_ = nullptr;
        other.detour_ = nullptr;
        other.trampoline_ = nullptr;
        other.originalBytes_.fill(0);
        other.patchLen_ = 0u;
        other.installed_ = false;
        other.chained_ = false;
    }
    return *this;
}

bool InlineHook::Install(void* target,
                         void* detour,
                         std::span<const uint8_t> expectedPrologue,
                         std::size_t patchLen,
                         std::string* outError,
                         std::atomic<void*>* outTrampoline) {
    if (outError != nullptr) {
        outError->clear();
    }
    if (installed_) {
        SetError(outError, "inline hook is already installed");
        return false;
    }
    if (target == nullptr) {
        SetError(outError, "inline hook target must not be null");
        return false;
    }
    if (detour == nullptr) {
        SetError(outError, "inline hook detour must not be null");
        return false;
    }
    if (patchLen < kMinPatchLen || patchLen > kMaxPatchLen) {
        SetError(outError, "inline hook patchLen must be between 14 and 64 bytes");
        return false;
    }
    if (expectedPrologue.empty() || expectedPrologue.size() != patchLen) {
        SetError(outError, "expectedPrologue size must equal patchLen");
        return false;
    }

    const auto* targetBytes = static_cast<const uint8_t*>(target);
    const bool matchesPrologue = (std::memcmp(targetBytes, expectedPrologue.data(), patchLen) == 0);

    // Chain cleanly onto an existing 14-byte x64 absolute jump (e.g. external VISE)
    // or a 5-byte relative jump (E9 <rel32>, e.g. MinHook relay -> FF 25 00 00 00 00 <u64>).
    if (!matchesPrologue) {
        void* absJmpSite = nullptr;
        if (IsAbsJmp64(targetBytes)) {
            absJmpSite = target;
        } else if (targetBytes[0] == 0xE9u) {
            int32_t rel32 = 0;
            std::memcpy(&rel32, targetBytes + 1u, sizeof(rel32));
            const std::uintptr_t hopAddr = reinterpret_cast<std::uintptr_t>(targetBytes) + 5u +
                                           static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rel32));
            if (IsExecutableAddress(hopAddr)) {
                const auto* hopBytes = reinterpret_cast<const uint8_t*>(hopAddr);
                if (IsAbsJmp64(hopBytes)) {
                    absJmpSite = reinterpret_cast<void*>(hopAddr);
                } else {
                    // Direct E9 detour without an FF 25 relay: chain only if detour is within rel32 range
                    // so we never overwrite bytes past target + 5 that the existing trampoline may resume into.
                    const std::intptr_t newDelta =
                        static_cast<std::intptr_t>(reinterpret_cast<std::uintptr_t>(detour)) -
                        static_cast<std::intptr_t>(reinterpret_cast<std::uintptr_t>(targetBytes) + 5u);
                    if (newDelta < INT32_MIN || newDelta > INT32_MAX ||
                        hopAddr == reinterpret_cast<std::uintptr_t>(detour)) {
                        SetError(outError, "existing E9 hook target cannot be chained within rel32 range");
                        return false;
                    }
                    void* prevDetour = reinterpret_cast<void*>(hopAddr);
                    if (outTrampoline != nullptr) {
                        outTrampoline->store(prevDetour, std::memory_order_release);
                    }
                    DWORD targetOldProt = 0;
                    if (!VirtualProtect(target, 5u, PAGE_EXECUTE_READWRITE, &targetOldProt) &&
                        !VirtualProtect(target, 5u, PAGE_READWRITE, &targetOldProt)) {
                        if (outTrampoline != nullptr) {
                            outTrampoline->store(nullptr, std::memory_order_release);
                        }
                        SetError(outError, "VirtualProtect failed for chained E9 hook target");
                        return false;
                    }
                    originalBytes_.fill(0);
                    std::memcpy(originalBytes_.data(), targetBytes, 5u);
                    const auto newRel32 = static_cast<int32_t>(newDelta);
                    std::memcpy(static_cast<uint8_t*>(target) + 1u, &newRel32, sizeof(newRel32));
                    DWORD restoreProt = 0;
                    (void)VirtualProtect(target, 5u, targetOldProt, &restoreProt);
                    (void)FlushInstructionCache(GetCurrentProcess(), target, 5u);

                    target_ = target;
                    detour_ = detour;
                    trampoline_ = prevDetour;
                    patchLen_ = 5u;
                    chained_ = true;
                    installed_ = true;
                    return true;
                }
            }
        }

        if (absJmpSite == nullptr) {
            SetError(outError, "target prologue does not match expected bytes");
            return false;
        }

        const auto* siteBytes = static_cast<const uint8_t*>(absJmpSite);
        uint64_t prevDetourAddr = 0u;
        std::memcpy(&prevDetourAddr, siteBytes + 6u, sizeof(prevDetourAddr));
        if (!IsExecutableAddress(static_cast<std::uintptr_t>(prevDetourAddr)) ||
            static_cast<std::uintptr_t>(prevDetourAddr) == reinterpret_cast<std::uintptr_t>(detour)) {
            SetError(outError, "existing abs-jmp target is invalid or self-referential");
            return false;
        }

        void* prevDetour = reinterpret_cast<void*>(static_cast<std::uintptr_t>(prevDetourAddr));
        if (outTrampoline != nullptr) {
            outTrampoline->store(prevDetour, std::memory_order_release);
        }

        DWORD targetOldProt = 0;
        if (!VirtualProtect(absJmpSite, kMinPatchLen, PAGE_EXECUTE_READWRITE, &targetOldProt) &&
            !VirtualProtect(absJmpSite, kMinPatchLen, PAGE_READWRITE, &targetOldProt)) {
            if (outTrampoline != nullptr) {
                outTrampoline->store(nullptr, std::memory_order_release);
            }
            SetError(outError, "VirtualProtect failed for chained inline hook target");
            return false;
        }

        originalBytes_.fill(0);
        std::memcpy(originalBytes_.data(), siteBytes, kMinPatchLen);

        // Opcode bytes [0..5] are already `FF 25 00 00 00 00`; update only the 8-byte target address.
        const uint64_t detourAddr64 = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(detour));
        std::memcpy(static_cast<uint8_t*>(absJmpSite) + 6u, &detourAddr64, sizeof(detourAddr64));

        DWORD restoreProt = 0;
        (void)VirtualProtect(absJmpSite, kMinPatchLen, targetOldProt, &restoreProt);
        (void)FlushInstructionCache(GetCurrentProcess(), absJmpSite, kMinPatchLen);

        target_ = absJmpSite;
        detour_ = detour;
        trampoline_ = prevDetour;
        patchLen_ = kMinPatchLen;
        chained_ = true;
        installed_ = true;
        return true;
    }

    const std::size_t trampolineSize = patchLen + kMinPatchLen;
    // Allocate W^X-safe RW memory first, populate trampoline, then transition to RX.
    void* tramp = VirtualAlloc(nullptr, trampolineSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (tramp == nullptr) {
        SetError(outError, "VirtualAlloc failed for inline hook trampoline");
        return false;
    }

    auto* trampBytes = static_cast<uint8_t*>(tramp);
    std::memcpy(trampBytes, targetBytes, patchLen);
    const std::uintptr_t resumeAddr = reinterpret_cast<std::uintptr_t>(targetBytes) + patchLen;
    WriteAbsJmp64(trampBytes + patchLen, resumeAddr);

    DWORD trampOldProt = 0;
    if (!VirtualProtect(tramp, trampolineSize, PAGE_EXECUTE_READ, &trampOldProt)) {
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        SetError(outError, "VirtualProtect failed for inline hook trampoline");
        return false;
    }
    (void)FlushInstructionCache(GetCurrentProcess(), tramp, trampolineSize);

    if (outTrampoline != nullptr) {
        outTrampoline->store(tramp, std::memory_order_release);
    }

    DWORD targetOldProt = 0;
    if (!VirtualProtect(target, patchLen, PAGE_EXECUTE_READWRITE, &targetOldProt) &&
        !VirtualProtect(target, patchLen, PAGE_READWRITE, &targetOldProt)) {
        if (outTrampoline != nullptr) {
            outTrampoline->store(nullptr, std::memory_order_release);
        }
        (void)VirtualFree(tramp, 0, MEM_RELEASE);
        SetError(outError, "VirtualProtect failed for inline hook target");
        return false;
    }

    originalBytes_.fill(0);
    std::memcpy(originalBytes_.data(), targetBytes, patchLen);

    std::array<uint8_t, kMaxPatchLen> patchBytes{};
    WriteAbsJmp64(patchBytes.data(), reinterpret_cast<std::uintptr_t>(detour));
    for (std::size_t i = kMinPatchLen; i < patchLen; ++i) {
        patchBytes[i] = 0x90u;
    }

    std::memcpy(target, patchBytes.data(), patchLen);

    DWORD restoreProt = 0;
    (void)VirtualProtect(target, patchLen, targetOldProt, &restoreProt);
    (void)FlushInstructionCache(GetCurrentProcess(), target, patchLen);

    target_ = target;
    detour_ = detour;
    trampoline_ = tramp;
    patchLen_ = patchLen;
    chained_ = false;
    installed_ = true;
    return true;
}

bool InlineHook::Uninstall() noexcept {
    if (!installed_ || target_ == nullptr || patchLen_ == 0u) {
        return false;
    }

    const bool restored = RestoreBytesIfHead();

    // Only free our allocated trampoline when we own it (!chained_) and we cleanly unlinked from head.
    if (!chained_ && restored && trampoline_ != nullptr) {
        (void)VirtualFree(trampoline_, 0, MEM_RELEASE);
    }

    target_ = nullptr;
    detour_ = nullptr;
    trampoline_ = nullptr;
    originalBytes_.fill(0);
    patchLen_ = 0u;
    chained_ = false;
    installed_ = false;
    return true;
}

bool InlineHook::RestoreBytesIfHead() noexcept {
    if (!installed_ || target_ == nullptr || detour_ == nullptr || patchLen_ == 0u) {
        return false;
    }

    const auto* targetBytes = static_cast<const uint8_t*>(target_);
    const uint64_t expectedDetour = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(detour_));

    if (chained_ && patchLen_ == 5u) {
        if (targetBytes[0] != 0xE9u) {
            return false;
        }
        int32_t curRel32 = 0;
        std::memcpy(&curRel32, targetBytes + 1u, sizeof(curRel32));
        const std::uintptr_t curTarget = reinterpret_cast<std::uintptr_t>(targetBytes) + 5u +
                                         static_cast<std::uintptr_t>(static_cast<std::intptr_t>(curRel32));
        if (curTarget != reinterpret_cast<std::uintptr_t>(detour_)) {
            return false;
        }
    } else {
        if (!IsAbsJmp64(targetBytes)) {
            return false;
        }
        uint64_t curDetour = 0u;
        std::memcpy(&curDetour, targetBytes + 6u, sizeof(curDetour));
        if (curDetour != expectedDetour) {
            return false;
        }
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(target_, patchLen_, PAGE_EXECUTE_READWRITE, &oldProt) &&
        !VirtualProtect(target_, patchLen_, PAGE_READWRITE, &oldProt)) {
        return false;
    }

    if (chained_ && patchLen_ == kMinPatchLen) {
        // Restore only the previous 8-byte jump target while leaving `FF 25 00 00 00 00` intact.
        std::memcpy(static_cast<uint8_t*>(target_) + 6u, originalBytes_.data() + 6u, sizeof(uint64_t));
    } else if (chained_ && patchLen_ == 5u) {
        std::memcpy(static_cast<uint8_t*>(target_) + 1u, originalBytes_.data() + 1u, sizeof(int32_t));
    } else {
        std::memcpy(target_, originalBytes_.data(), patchLen_);
    }

    DWORD restoreProt = 0;
    (void)VirtualProtect(target_, patchLen_, oldProt, &restoreProt);
    (void)FlushInstructionCache(GetCurrentProcess(), target_, patchLen_);
    return true;
}

void InlineHook::RestoreBytesForProcessExit() noexcept {
    (void)RestoreBytesIfHead();
}

} // namespace vc::rage
