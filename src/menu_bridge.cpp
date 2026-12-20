// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_bridge.h"

#include "backend.h"

#include <mutex>
#include <utility>

namespace vc::MenuBridge {

namespace {

std::filesystem::path g_waypointsPath;
std::vector<Waypoint> g_waypoints;

std::mutex g_mailboxMutex;
SandboxToggles g_toggles{};
std::vector<SandboxCommand> g_pendingCmds;
SandboxSnapshot g_snapshot{};
NoclipInput g_noclipIn{};

Sandbox g_sandbox;  // script thread only
IGameBackend* g_backend = nullptr;  // set once in Initialize, before any tick

void VISE_CALL OnScriptTick(const vise_host_api_v1* host, float dtSeconds) {
    static uintptr_t s_imageBase = 0u;
    if (s_imageBase == 0u) {
        s_imageBase = static_cast<uintptr_t>(g_backend->Status().imageBase);
    }
    SandboxToggles toggles{};
    std::vector<SandboxCommand> cmds;
    {
        std::lock_guard<std::mutex> lock(g_mailboxMutex);
        toggles = g_toggles;
        cmds.swap(g_pendingCmds);
        g_sandbox.SetNoclipInput(g_noclipIn);
    }
    g_sandbox.Tick(host, s_imageBase, toggles, cmds, dtSeconds);
    SandboxSnapshot snap = g_sandbox.Snapshot();
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    g_snapshot = std::move(snap);
}

} // namespace

void Initialize(const std::filesystem::path& moduleDir) {
    g_waypointsPath = GetWaypointsPath(moduleDir);
    g_waypoints = LoadWaypoints(g_waypointsPath);
    g_backend = &DetectRuntime();
    g_backend->Start(&OnScriptTick);
}

void ApplyLimits(const Config& config) {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    g_toggles.sprintMax = config.sprintMax;
    g_toggles.noclipSpeed = config.noclipSpeed;
}

void ApplyStartupDefaults(const Config& config) {
    {
        std::lock_guard<std::mutex> lock(g_mailboxMutex);
        g_toggles.invincible = config.startGodMode;
        g_toggles.spawnInside = config.spawnInside;
        g_toggles.despawnPrevious = config.despawnPrevious;
    }
    ApplyLimits(config);
}

SandboxToggles GetToggles() {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    return g_toggles;
}

void SetToggles(const SandboxToggles& toggles) {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    g_toggles = toggles;
}

void ToggleNoclip() {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    g_toggles.noclip = !g_toggles.noclip;
}

void SetNoclipInput(const NoclipInput& in) {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    g_noclipIn = in;
}

void Send(SandboxCommand cmd) {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    if (g_pendingCmds.size() < 64) {
        g_pendingCmds.push_back(std::move(cmd));
    }
}

SandboxSnapshot GetSnapshot() {
    std::lock_guard<std::mutex> lock(g_mailboxMutex);
    return g_snapshot;
}

rage::RuntimeStatus GetRuntimeStatus() {
    return g_backend ? g_backend->Status() : rage::RuntimeStatus{};
}

const char* RuntimeName() {
    return g_backend ? g_backend->Name() : "Starting";
}

const std::vector<Waypoint>& SavedLocations() {
    return g_waypoints;
}

bool SaveCurrentLocation(const std::string& name) {
    const SandboxSnapshot snap = GetSnapshot();
    return snap.playerValid && SaveLocation(name, snap.pos[0], snap.pos[1], snap.pos[2], snap.headingDeg);
}

bool SaveLocation(const std::string& name, float x, float y, float z, float headingDeg) {
    Waypoint wp{};
    wp.name = name.empty() ? ("Location " + std::to_string(g_waypoints.size() + 1)) : name;
    wp.x = x;
    wp.y = y;
    wp.z = z;
    wp.heading = headingDeg;
    g_waypoints.push_back(std::move(wp));
    return SaveWaypoints(g_waypointsPath, g_waypoints);
}

bool DeleteLocation(size_t index) {
    if (index >= g_waypoints.size()) {
        return false;
    }
    g_waypoints.erase(g_waypoints.begin() + static_cast<std::ptrdiff_t>(index));
    return SaveWaypoints(g_waypointsPath, g_waypoints);
}

void TeleportToLocation(size_t index) {
    if (index >= g_waypoints.size()) {
        return;
    }
    const Waypoint& wp = g_waypoints[index];
    SandboxCommand cmd{};
    cmd.type = SandboxCmd::TeleportTo;
    cmd.pos[0] = wp.x;
    cmd.pos[1] = wp.y;
    cmd.pos[2] = wp.z;
    cmd.headingDeg = wp.heading;
    Send(std::move(cmd));
}

void RestoreForProcessExit() {
    if (g_backend) {
        g_backend->ShutdownForProcessExit();
    }
}

} // namespace vc::MenuBridge
