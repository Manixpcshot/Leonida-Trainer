// SPDX-License-Identifier: GPL-3.0-or-later
#include "probe.h"

#include "backend.h"
#include "launcher.h"
#include "rage/rage_runtime.h"

#include "version.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace vc::probe {

namespace {

std::mutex g_lock;
std::filesystem::path g_gameDir;
std::filesystem::path g_dataDir;

std::string Hex(const uint32_t value) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "0x%08X", value);
    return buf;
}

std::string Hex64(const uint64_t value) {
    char buf[24]{};
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
    return buf;
}

const char* StateName(rage::RuntimeStatus::State state) noexcept {
    switch (state) {
        case rage::RuntimeStatus::State::Idle: return "idle";
        case rage::RuntimeStatus::State::Searching: return "searching";
        case rage::RuntimeStatus::State::Attached: return "attached";
        case rage::RuntimeStatus::State::Failed: return "failed";
    }
    return "unknown";
}

void Section(std::string& out, const char* title) {
    out += "\n";
    out += title;
    out += "\n";
    out += std::string(std::char_traits<char>::length(title), '-');
    out += "\n";
}

std::string List(const std::vector<std::string>& items, const char* empty) {
    if (items.empty()) {
        return std::string("  (") + empty + ")\n";
    }
    std::string out;
    for (const std::string& item : items) {
        out += "  " + item + "\n";
    }
    return out;
}

std::string TemplateProfile(const rage::PeIdentity& identity) {
    std::string out;
    out += "# Copy this to <game folder>\\profiles\\my-build.profile (or\n";
    out += "# %LOCALAPPDATA%\\Leonida Trainer\\profiles\\) and fill script_tick_rva.\n";
    out += "# Send probe.txt back to the project and the profile can be completed for you.\n";
    out += "name = My build\n";
    out += "image_size = " + std::to_string(identity.imageSize) + "\n";
    out += "coff_timestamp = " + Hex(identity.coffTimestamp) + "\n";
    out += "script_tick_rva = 0x00000001   # REPLACE: RVA of the script tick function\n";
    out += "engine_routines = 0            # 1 only when game_memory.cpp was verified for this build\n";
    return out;
}

} // namespace

void Configure(const std::filesystem::path& gameDir, const std::filesystem::path& dataDir) {
    const std::lock_guard<std::mutex> lock(g_lock);
    g_gameDir = gameDir;
    g_dataDir = dataDir;
}

std::filesystem::path ReportPath() {
    std::filesystem::path dir;
    {
        const std::lock_guard<std::mutex> lock(g_lock);
        dir = g_dataDir;
    }
    if (dir.empty()) {
        return std::filesystem::temp_directory_path() / L"probe.txt";
    }
    return dir / L"probe.txt";
}

std::string Build() {
    std::filesystem::path gameDir;
    {
        const std::lock_guard<std::mutex> lock(g_lock);
        gameDir = g_gameDir;
    }

    const rage::RuntimeStatus status = rage::GetStatus();
    const std::vector<rage::BuildProfile> profiles = rage::ProfileSnapshot();
    const std::vector<rage::PeIdentity> candidates = rage::CandidateImages();
    const std::vector<std::string> profileNotes = rage::ProfileNotes();
    const std::vector<std::string> modules = LoadedModuleNames();
    const std::vector<std::string> entries = FolderEntries(gameDir);
    const LauncherFamily family = DetectLauncher(modules, entries);

    std::string out = "Leonida Trainer probe report\n";
    out += "============================\n";
    out += "trainer: " LEONIDATRAINER_VERSION_STRING "\n";
    out += std::string("runtime: ") + DetectRuntime().Name() + "\n";
    out += std::string("state: ") + StateName(status.state) + " - " + status.statusText + "\n";
    out += std::string("launcher: ") + LauncherName(family) + "\n";
    out += "profile: " +
           (status.profileName.empty() ? std::string("none (this build is not in a profile yet)")
                                      : status.profileName) +
           "\n";
    out += std::string("engine routines: ") + (status.engineRoutines ? "enabled" : "disabled") + "\n";
    out += "image: base=" + Hex64(status.imageBase) + " size=" + std::to_string(status.imageSize) +
           "\n";
    out += "natives: " + std::to_string(status.nativeCount) +
           (status.hookInstalled ? " (script hook installed)" : " (no script hook)") +
           ", ticks=" + std::to_string(status.scriptTicks) + "\n";

    Section(out, "profiles");
    if (profiles.empty()) {
        out += "  (none)\n";
    }
    for (const rage::BuildProfile& profile : profiles) {
        out += "  " + profile.id + " | " + profile.name + " | size=" +
               std::to_string(profile.imageSize) + " | ts=" + Hex(profile.coffTimestamp) +
               " | tick_rva=" + Hex(profile.scriptTickRva) +
               " | engine=" + (profile.engineRoutines ? "1" : "0") + " | " + profile.source + "\n";
    }
    if (!profileNotes.empty()) {
        out += "\nprofile problems\n";
        for (const std::string& note : profileNotes) {
            out += "  " + note + "\n";
        }
    }

    Section(out, "game-sized images seen");
    if (candidates.empty()) {
        out += "  (none)\n";
    }
    for (const rage::PeIdentity& pe : candidates) {
        out += "  size=" + std::to_string(pe.imageSize) + " ts=" + Hex(pe.coffTimestamp) +
               " machine=0x" + Hex(pe.machine) + "\n";
    }

    if (status.state != rage::RuntimeStatus::State::Attached && !candidates.empty()) {
        Section(out, "profile template for this process");
        out += TemplateProfile(candidates.front());
    }

    Section(out, "modules");
    out += List(modules, "none");

    if (!gameDir.empty()) {
        out += "\ngame folder: " + gameDir.string() + "\n";
    }
    Section(out, "entries next to the loader");
    out += List(entries, "none");

    return out;
}

bool Write(std::string& outPath, std::string& error) {
    const std::filesystem::path path = ReportPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "cannot write " + path.string();
        return false;
    }
    const std::string text = Build();
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    if (!file) {
        error = "cannot write " + path.string();
        return false;
    }
    outPath = path.string();
    error.clear();
    return true;
}

} // namespace vc::probe
