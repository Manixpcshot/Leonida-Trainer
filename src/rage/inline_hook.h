// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Adapted from letilav0/VISE (core/include/vise/inline_hook.hpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace vc::rage {

// W^X-safe x64 inline prologue detour with prologue verification and automatic
// restoration on Uninstall() / destruction, plus a loader-lock safe exit restore.
class InlineHook {
public:
    static constexpr std::size_t kMinPatchLen = 14u;
    static constexpr std::size_t kMaxPatchLen = 64u;

    InlineHook() noexcept = default;
    ~InlineHook() noexcept;

    InlineHook(const InlineHook&) = delete;
    InlineHook& operator=(const InlineHook&) = delete;
    InlineHook(InlineHook&& other) noexcept;
    InlineHook& operator=(InlineHook&& other) noexcept;

    bool Install(void* target,
                 void* detour,
                 std::span<const uint8_t> expectedPrologue,
                 std::size_t patchLen,
                 std::string* outError = nullptr,
                 std::atomic<void*>* outTrampoline = nullptr);

    bool Uninstall() noexcept;

    // Loader-lock safe restore for DLL_PROCESS_DETACH: puts original prologue bytes
    // back without calling VirtualFree.
    void RestoreBytesForProcessExit() noexcept;

    void* Trampoline() const noexcept { return trampoline_; }
    bool Installed() const noexcept { return installed_; }
    bool IsChained() const noexcept { return chained_; }

private:
    bool RestoreBytesIfHead() noexcept;

    void* target_ = nullptr;
    void* detour_ = nullptr;
    void* trampoline_ = nullptr;
    std::array<uint8_t, kMaxPatchLen> originalBytes_{};
    std::size_t patchLen_ = 0u;
    bool installed_ = false;
    bool chained_ = false;
};

} // namespace vc::rage
