// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// One text file that says everything needed to make the trainer work on a build it does not know:
// the launcher, the runtime state, the profiles that were loaded (and why any was skipped), every
// game-sized image in the process and a ready-to-fill profile template.
//
// The menu writes it on demand ("Write Probe Report"), and once by itself when attaching failed.

#include <filesystem>
#include <string>

namespace vc::probe {

// Called once at install: the game folder (next to the loader) and the writable data folder.
void Configure(const std::filesystem::path& gameDir, const std::filesystem::path& dataDir);

// "%LOCALAPPDATA%\Leonida Trainer\probe.txt"
std::filesystem::path ReportPath();

// The report text. Safe to call from either thread; reads a snapshot of the runtime state.
std::string Build();

// Writes ReportPath(). False with a reason in `error` when the file cannot be written.
bool Write(std::string& outPath, std::string& error);

} // namespace vc::probe
