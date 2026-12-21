// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// One game build, described by data instead of compiled-in constants.
//
// The trainer attaches to an image whose PE size and COFF timestamp match a profile, then verifies the
// script-thread function at the profile's RVA. A new game build is therefore a new text file in
// `profiles\` next to the .asi (or in %LOCALAPPDATA%\Leonida Trainer\profiles), not a new release.
//
// File format (key = value, `#` or `;` starts a comment):
//
//     name = Leonida 1.0.2.1
//     image_size = 184995840
//     coff_timestamp = 0x6AF783D4
//     script_tick_rva = 0x03DE2550
//     engine_routines = 0          # 1 only when the offsets in game_memory.cpp were verified
//     prologue = 41 57 41 56 41 55  # optional; the first bytes of the script tick function

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vc::rage {

struct BuildProfile {
    std::string id;        // file stem, or "builtin"
    std::string name;      // human label shown in Settings and the probe report
    uint32_t imageSize = 0u;
    uint32_t coffTimestamp = 0u;
    uint32_t scriptTickRva = 0u;
    std::vector<uint8_t> prologue;  // empty: accept whatever is at the RVA
    /// The hard-coded engine offsets in game_memory.cpp were validated against this build.
    bool engineRoutines = false;
    std::string source;  // "built-in", or the path the profile was read from

    bool operator==(const BuildProfile&) const = default;
};

/// The build this release was developed and tested against.
BuildProfile Builtin();

/// Parses one profile. False on a missing/invalid key; `error` then says which one.
bool ParseProfile(std::string_view text,
                  std::string_view source,
                  std::string_view id,
                  BuildProfile& out,
                  std::string& error);

/// Writes a profile back in the file format, with a short header. Round-trips through ParseProfile.
std::string ProfileText(const BuildProfile& profile);

/// `<dir>\*.profile`, sorted by name. Missing folders are not an error; unreadable files are skipped
/// and listed in `notes` (one line each).
std::vector<BuildProfile> LoadProfiles(const std::filesystem::path& dir, std::vector<std::string>* notes);

/// Built-in first, then the disk profiles in load order. First match wins.
const BuildProfile* MatchProfile(const std::vector<BuildProfile>& profiles,
                                 uint32_t imageSize,
                                 uint32_t coffTimestamp) noexcept;

} // namespace vc::rage
