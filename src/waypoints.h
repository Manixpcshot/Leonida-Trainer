// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace vc {

struct Waypoint {
    std::string name;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float heading = 0.0f;  // degrees
};

std::filesystem::path GetWaypointsPath(const std::filesystem::path& moduleDir);
std::vector<Waypoint> LoadWaypoints(const std::filesystem::path& path);
bool SaveWaypoints(const std::filesystem::path& path, const std::vector<Waypoint>& waypoints);

} // namespace vc
