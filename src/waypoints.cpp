// SPDX-License-Identifier: GPL-3.0-or-later
#include "waypoints.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string_view>

namespace vc {

namespace {

std::string Trim(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

std::string SanitizeName(std::string_view raw) {
    std::string out(raw);
    for (char& ch : out) {
        if (ch == '\r' || ch == '\n') {
            ch = ' ';
        }
    }
    return Trim(out);
}

float ParseFloat(const std::string& s, float fallback) noexcept {
    if (s.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(v)) {
        return fallback;
    }
    return v;
}

std::string FmtFloat(float v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.4f", std::isfinite(v) ? v : 0.0f);
    return buf;
}

} // namespace

std::filesystem::path GetWaypointsPath(const std::filesystem::path& moduleDir) {
    return moduleDir / L"LeonidaTrainerWaypoints.ini";
}

std::vector<Waypoint> LoadWaypoints(const std::filesystem::path& path) {
    std::vector<Waypoint> out;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return out;
    }

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return out;
    }

    int expectedCount = -1;
    int currentIdx = -1;
    std::string section;

    auto ensureSlot = [&](int idx) -> Waypoint* {
        if (idx < 0 || idx >= 512) {
            return nullptr;
        }
        if (static_cast<size_t>(idx) >= out.size()) {
            out.resize(static_cast<size_t>(idx) + 1);
        }
        return &out[static_cast<size_t>(idx)];
    };

    std::string line;
    while (std::getline(file, line)) {
        if (line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
            continue;
        }
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            section = Trim(std::string_view(trimmed).substr(1, trimmed.size() - 2));
            currentIdx = -1;
            if (section.size() > 2 && section[0] == 'w' && section[1] == 'p') {
                char* end = nullptr;
                const long idx = std::strtol(section.c_str() + 2, &end, 10);
                if (end != section.c_str() + 2 && *end == '\0' && idx >= 0 && idx < 512) {
                    currentIdx = static_cast<int>(idx);
                    (void)ensureSlot(currentIdx);
                }
            }
            continue;
        }

        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = Trim(std::string_view(trimmed).substr(0, eq));
        const std::string val = Trim(std::string_view(trimmed).substr(eq + 1));

        if (section == "waypoints" && key == "count") {
            char* end = nullptr;
            const long cnt = std::strtol(val.c_str(), &end, 10);
            if (end != val.c_str() && cnt >= 0) {
                expectedCount = static_cast<int>((std::min)(cnt, 512L));
            }
            continue;
        }

        if (currentIdx >= 0) {
            Waypoint* wp = ensureSlot(currentIdx);
            if (!wp) {
                continue;
            }
            if (key == "name") wp->name = SanitizeName(val);
            else if (key == "x") wp->x = ParseFloat(val, wp->x);
            else if (key == "y") wp->y = ParseFloat(val, wp->y);
            else if (key == "z") wp->z = ParseFloat(val, wp->z);
            else if (key == "heading") wp->heading = ParseFloat(val, wp->heading);
        }
    }

    if (expectedCount >= 0 && static_cast<size_t>(expectedCount) < out.size()) {
        out.resize(static_cast<size_t>(expectedCount));
    }
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].name.empty()) {
            out[i].name = "Location " + std::to_string(i + 1);
        }
    }
    return out;
}

bool SaveWaypoints(const std::filesystem::path& path, const std::vector<Waypoint>& waypoints) {
    std::ostringstream ss;
    ss << "; Leonida Trainer saved locations\r\n"
       << "[waypoints]\r\n"
       << "count=" << waypoints.size() << "\r\n";

    for (size_t i = 0; i < waypoints.size(); ++i) {
        const Waypoint& wp = waypoints[i];
        std::string safeName = SanitizeName(wp.name);
        if (safeName.empty()) {
            safeName = "Location " + std::to_string(i + 1);
        }
        ss << "\r\n[wp" << i << "]\r\n"
           << "name=" << safeName << "\r\n"
           << "x=" << FmtFloat(wp.x) << "\r\n"
           << "y=" << FmtFloat(wp.y) << "\r\n"
           << "z=" << FmtFloat(wp.z) << "\r\n"
           << "heading=" << FmtFloat(wp.heading) << "\r\n";
    }

    const std::string body = ss.str();
    const std::filesystem::path tmp = path.wstring() + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            return false;
        }
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!f) {
            return false;
        }
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

} // namespace vc
