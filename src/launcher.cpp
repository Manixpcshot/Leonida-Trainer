// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher.h"

#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <cctype>
#include <string_view>
#include <system_error>

namespace vc {

namespace {

std::string LowerAscii(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool AnyContains(const std::vector<std::string>& names, std::string_view needle) {
    return std::any_of(names.begin(), names.end(), [needle](const std::string& name) {
        return name.find(needle) != std::string::npos;
    });
}

} // namespace

const char* LauncherName(LauncherFamily family) noexcept {
    switch (family) {
        case LauncherFamily::Vise: return "VISE";
        case LauncherFamily::Vodka: return "Vodka";
        case LauncherFamily::MiniXs: return "MiniXS";
        case LauncherFamily::Larp: return "Larp";
        case LauncherFamily::AsiStandalone: return "Standalone ASI";
        case LauncherFamily::Unknown: break;
    }
    return "Unknown launcher";
}

std::vector<std::string> AsiLoaderNames() {
    return { "dinput8.dll", "winmm.dll", "version.dll" };
}

LauncherFamily DetectLauncher(const std::vector<std::string>& moduleNames,
                             const std::vector<std::string>& folderEntries) noexcept {
    // A VISE host is authoritative: it calls our export and drives the ticks itself.
    if (AnyContains(moduleNames, "vise_core") || AnyContains(moduleNames, "vise.dll") ||
        AnyContains(moduleNames, "visehook") || AnyContains(folderEntries, "vise_core.dll")) {
        return LauncherFamily::Vise;
    }
    if (AnyContains(moduleNames, "vodka") || AnyContains(folderEntries, "vodka")) {
        return LauncherFamily::Vodka;
    }
    if (AnyContains(moduleNames, "minixs") || AnyContains(folderEntries, "minixs")) {
        return LauncherFamily::MiniXs;
    }
    if (AnyContains(moduleNames, "larp") || AnyContains(folderEntries, "larp")) {
        return LauncherFamily::Larp;
    }
    for (const std::string& loader : AsiLoaderNames()) {
        if (std::find(moduleNames.begin(), moduleNames.end(), loader) != moduleNames.end()) {
            return LauncherFamily::AsiStandalone;
        }
    }
    return LauncherFamily::Unknown;
}

std::vector<std::string> LoadedModuleNames() {
    std::vector<std::string> out;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) {
        return out;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry) != FALSE) {
        do {
            std::string name;
            name.reserve(64u);
            for (const wchar_t* p = entry.szModule; *p != L'\0' && name.size() < 260u; ++p) {
                const wchar_t w = *p;
                const char c = (w > 0 && w < 128) ? static_cast<char>(w) : '?';
                name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            if (!name.empty()) {
                out.push_back(std::move(name));
            }
        } while (Module32NextW(snapshot, &entry) != FALSE);
    }
    CloseHandle(snapshot);
    return out;
}

std::vector<std::string> FolderEntries(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return out;
    }
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        out.push_back(LowerAscii(it->path().filename().string()));
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace vc
