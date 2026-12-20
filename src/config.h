// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace vc {

struct ControlsConfig {
    uint32_t keyToggleMenu = VK_F7;   // keyboard toggle (VK_*)
    uint32_t keyNoclip = 'N';         // free-fly toggle with the menu closed ...
    int noclipMods = 3;               // ... held with exactly these modifiers: 1 Ctrl + 2 Shift + 4 Alt
    uint32_t padChordMod = 0x0200;    // XINPUT_GAMEPAD_RIGHT_SHOULDER (RB / R1)
    uint32_t padToggleMenu = 0x4000;  // XINPUT_GAMEPAD_X (X / Square), pressed while holding padChordMod
    bool operator==(const ControlsConfig&) const = default;
};

// Controller combos offered in Settings; {0, 0} disables the pad toggle.
struct PadCombo {
    const char* name;
    uint32_t mod;
    uint32_t key;
};
inline constexpr PadCombo kPadCombos[] = {
    { "RB + X", 0x0200, 0x4000 },
    { "LB + DPAD DOWN", 0x0100, 0x0002 },
    { "RB + DPAD RIGHT", 0x0200, 0x0008 },
    { "Disabled", 0, 0 },
};
// Index into kPadCombos, or -1 when the pair was set to something else (hand-edited INI).
int PadComboIndex(const ControlsConfig& c);
void ApplyPadCombo(ControlsConfig& c, int index);

struct ThemePreset {
    const char* name;
    uint8_t primary[3];
    uint8_t secondary[3];
};
inline constexpr int kThemeCustom = 4;
inline constexpr ThemePreset kThemePresets[] = {
    { "Leonida Trainer", { 255, 42, 133 }, { 41, 194, 255 } },  // #FF2A85 / #29C2FF
    { "Sunset Drive", { 255, 105, 60 }, { 255, 205, 90 } },
    { "Midnight Cyan", { 0, 170, 235 }, { 140, 110, 255 } },
    { "Monochrome Carbon", { 105, 105, 118 }, { 205, 205, 215 } },
    { "Custom", { 255, 42, 133 }, { 41, 194, 255 } },
};

struct ThemeConfig {
    int preset = 0;  // index into kThemePresets; kThemeCustom once a channel is tweaked
    uint8_t primary[3] = { 255, 42, 133 };
    uint8_t secondary[3] = { 41, 194, 255 };
    bool operator==(const ThemeConfig&) const = default;
};
void ApplyThemePreset(ThemeConfig& t, int preset);

struct Config {
    float menuScale = 1.20f;  // overlay scale
    int opacityPct = 94;      // background opacity, 40 - 100
    int visibleRows = 11;     // rows per page, 7 - 15
    int position = 0;         // 0 top-left, 1 top-right, 2 centre-left, 3 centre-right
    int offsetX = 0;          // fine-tune, pixels at 1080p
    int offsetY = 0;
    bool showBanner = true;
    bool showFooter = true;
    bool backdrop = true;          // synthwave backdrop behind the overlay
    ControlsConfig controls{};
    ThemeConfig theme{};
    bool startOpen = false;        // open the menu as soon as the overlay is ready
    bool startGodMode = false;     // God Mode on from the first tick
    bool spawnInside = true;       // default for the Spawn Inside toggle
    bool despawnPrevious = true;   // default for the Despawn Previous toggle
    float noclipSpeed = 1.0f;      // free-fly speed multiplier, 0.5 - 5
    float sprintMax = 4.0f;        // top of the Sprint Speed slider, 1.5 - 4
    bool operator==(const Config&) const = default;
};

inline constexpr float kScaleMin = 0.80f, kScaleMax = 1.50f;
inline constexpr int kOpacityMin = 40, kOpacityMax = 100;
inline constexpr int kRowsMin = 7, kRowsMax = 15;
inline constexpr int kOffsetMax = 400;
inline constexpr float kNoclipSpeedLo = 0.5f, kNoclipSpeedHi = 5.0f;
inline constexpr float kSprintMaxLo = 1.5f, kSprintMaxHi = 4.0f;
inline constexpr const char* kPositionNames[] = { "Top-Left", "Top-Right", "Center-Left", "Center-Right" };

std::filesystem::path GetModuleDirectory(HMODULE hModule);
std::filesystem::path GetIniPath(const std::filesystem::path& moduleDir);
// Writes a commented default LeonidaTrainer.ini when none exists, then loads it. Missing or
// invalid keys keep their defaults; numbers are clamped to sane ranges.
Config LoadOrCreateConfig(const std::filesystem::path& moduleDir);
// Writes every setting (keys with a "; label", colours, layout, startup defaults) to LeonidaTrainer.ini.
bool SaveConfig(const std::filesystem::path& moduleDir, const Config& config);

// "W", "f4", "Space", "Insert", "Plus", "0x41" ... -> virtual-key code; 0 when unknown.
uint32_t ParseKey(std::wstring_view name);
// Inverse of ParseKey: the INI name for a virtual-key code ("F4", "Insert", "0x6A").
std::wstring KeyName(uint32_t vk);
// Friendly human-readable display names for UI badges/legends.
std::wstring FriendlyKeyName(uint32_t vk);
std::wstring FriendlyPadName(uint32_t code);

// Reads one key from an INI file, with a trailing "; comment" and whitespace stripped.
std::wstring ReadIniString(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key);

} // namespace vc
