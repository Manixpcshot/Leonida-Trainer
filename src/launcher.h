// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Which launcher is hosting the game. Everything the trainer writes (the .asi, `mods\`, ViceHook) lives
// next to the game exe or its parent, and the launcher family decides where that is and what else is
// expected, so the setup and the trainer agree on one answer instead of guessing.

#include <filesystem>
#include <string>
#include <vector>

namespace vc {

enum class LauncherFamily {
    Unknown,
    AsiStandalone,  // any ASI loader, no launcher of its own
    Vodka,
    MiniXs,
    Larp,
    Vise,  // a VISE host drives the trainer directly
};

/// Short label for the report and Settings ("Vodka", "VISE", ...).
const char* LauncherName(LauncherFamily family) noexcept;

/// The loader DLL names the setup and trainer look for, in preference order.
std::vector<std::string> AsiLoaderNames();

/// Module names (file names, any case) -> family. Pure, so it is tested without a launcher.
LauncherFamily DetectLauncher(const std::vector<std::string>& moduleNames,
                              const std::vector<std::string>& folderEntries) noexcept;

/// Names of the modules loaded in this process, lower-cased.
std::vector<std::string> LoadedModuleNames();

/// Entries of `dir`, lower-cased. Empty when the folder cannot be read.
std::vector<std::string> FolderEntries(const std::filesystem::path& dir);

} // namespace vc
