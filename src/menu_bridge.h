// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Mailbox between the DX12 render thread (menu) and the hooked script thread (sandbox).

#include "config.h"
#include "rage/rage_runtime.h"
#include "sandbox.h"
#include "waypoints.h"

#include <filesystem>
#include <string>
#include <vector>

namespace vc::MenuBridge {

// Loads saved locations and starts the detected game backend. Render thread, first frame.
void Initialize(const std::filesystem::path& moduleDir);

// Startup defaults (god mode, spawn toggles) applied once, then the live limits (sprint max, noclip speed).
void ApplyStartupDefaults(const Config& config);
void ApplyLimits(const Config& config);

// Render thread: persistent toggles and one-shot commands for the next script tick.
SandboxToggles GetToggles();
void SetToggles(const SandboxToggles& toggles);
void Send(SandboxCommand cmd);

// Free-fly: Ctrl+Shift+N flips the noclip toggle; the render thread feeds the current stick / key state.
void ToggleNoclip();
void SetNoclipInput(const NoclipInput& in);

SandboxSnapshot GetSnapshot();
rage::RuntimeStatus GetRuntimeStatus();
const char* RuntimeName();  // "VISE" or "Standalone ASI"

// Saved locations (LeonidaTrainerWaypoints.ini), render thread only.
const std::vector<Waypoint>& SavedLocations();
bool SaveCurrentLocation(const std::string& name);
bool SaveLocation(const std::string& name, float x, float y, float z, float headingDeg);
bool DeleteLocation(size_t index);
void TeleportToLocation(size_t index);

// DLL_PROCESS_DETACH: loader-lock safe teardown.
void RestoreForProcessExit();

} // namespace vc::MenuBridge
