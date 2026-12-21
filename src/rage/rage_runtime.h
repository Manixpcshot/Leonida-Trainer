// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Adapted from letilav0/VISE (core/src/core_dll.cpp, process_scanner.cpp,
// pattern_scanner.cpp, profile.cpp, profiles/1.0.2.1.json)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include "build_profile.h"
#include "vise_sdk.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace vc::rage {

// The built-in profile's numbers, kept as constants for the tests and for code that only needs the
// validated build. Everything that attaches goes through BuildProfile instead.
// Verified DirectX 12 Native Bridge binary constants.
inline constexpr uint32_t kExpectedImageSize = 184995840u;
inline constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
inline constexpr uint32_t kScriptTickRva = 0x03DE2550u;
inline constexpr std::size_t kScriptTickPatchLen = 19u;
inline constexpr std::array<uint8_t, kScriptTickPatchLen> kScriptTickPrologue = {
    0x41u, 0x57u, 0x41u, 0x56u, 0x41u, 0x55u, 0x41u, 0x54u, 0x56u, 0x57u,
    0x55u, 0x53u, 0x48u, 0x81u, 0xECu, 0xD8u, 0x04u, 0x00u, 0x00u,
};
inline constexpr const char* kScriptContextPattern =
    "56 48 83 EC 30 48 8D 74 24 2C 48 89 F1 E8 ?? ?? ?? ?? "
    "8B 0E E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B 80 78 03 00 00";

struct PeIdentity {
    uint16_t machine = 0u;
    uint32_t imageSize = 0u;
    uint32_t coffTimestamp = 0u;
};

struct RuntimeStatus {
    enum class State : uint8_t { Idle, Searching, Attached, Failed };

    State state = State::Idle;
    uint64_t imageBase = 0u;
    uint32_t imageSize = 0u;
    uint32_t nativeCount = 0u;
    std::string profileName;      // the BuildProfile that matched, empty when nothing did
    bool engineRoutines = false;  // the hard-coded engine offsets are valid for this build
    bool hookInstalled = false;
    bool contextProbeActive = false;
    bool richScriptLocked = false;
    uint64_t scriptTicks = 0u;
    std::string statusText;
};

// Hash -> handler table populated directly from the target binary's .pdata stubs.
// First-seen wins on duplicate hashes, matching VISE's runtime behavior.
class NativeTable {
public:
    void Clear() noexcept { handlers_.clear(); }

    bool InsertIfAbsent(uint64_t hash, void* handler) {
        if (hash == 0u || handler == nullptr) {
            return false;
        }
        return handlers_.emplace(hash, handler).second;
    }

    void* Find(uint64_t hash) const noexcept {
        const auto it = handlers_.find(hash);
        return (it != handlers_.end()) ? it->second : nullptr;
    }

    std::size_t Count() const noexcept { return handlers_.size(); }

private:
    std::unordered_map<uint64_t, void*> handlers_;
};

// Pure / testable helpers extracted from VISE.
std::optional<PeIdentity> InspectPeHeader(std::span<const std::byte> imageBytes) noexcept;

bool ExtractNativeHashFromStub(const uint8_t* entry,
                               const uint8_t* imageBegin,
                               const uint8_t* imageEnd,
                               uint64_t expectedHash,
                               uint64_t& outHash) noexcept;

using ScriptTickCallback = void (*)(const vise_host_api_v1* host, float dtSeconds);

// Starts background scanning for the Native Bridge host, resolves .pdata native handlers,
// and installs the scrThread_interp hook invoking onTick on the rich script thread.
void Start(ScriptTickCallback onTick);

// Base of the supported game image in this process, 0 when absent. Scans address space.
uint64_t FindImageBase() noexcept;

// ---------------------------------------------------------------- build profiles

// Where `*.profile` files are read from. Called once at install with the folder next to the .asi and
// the writable data folder. Reloading replaces the whole list; the built-in profile is always first.
void SetProfileDirs(std::vector<std::filesystem::path> dirs);

// Built-in plus every profile found on disk.
std::vector<BuildProfile> ProfileSnapshot();

// The profile the running game matched, if any.
std::optional<BuildProfile> MatchedProfile();

// Every game-sized PE image seen while looking for the build, for the probe report. Capped at 24,
// largest first, so a report stays readable.
std::vector<PeIdentity> CandidateImages();

// Problems met while reading profile files, one line each ("x.profile: image_size is missing").
std::vector<std::string> ProfileNotes();

// The matched profile validated the engine offsets in game_memory.cpp, so its routines may be called.
bool EngineRoutinesAllowed() noexcept;

bool IsReady() noexcept;
RuntimeStatus GetStatus();

// Loader-lock safe teardown for DLL_PROCESS_DETACH: disables dispatch and puts
// original prologue bytes back via VirtualProtect + memcpy without VirtualFree/joins.
void ShutdownForProcessExit() noexcept;

} // namespace vc::rage
