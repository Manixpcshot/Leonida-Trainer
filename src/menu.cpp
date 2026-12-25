// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu.h"

#include "input.h"
#include "menu_bridge.h"
#include "brand_identity.hpp"
#include "launcher.h"
#include "probe.h"
#include "search.h"
#include "version.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace vc::Menu {

namespace {

// Main menu, then one drill-down page per category.
enum Page : int { kMain = -1, kPlayer = 0, kVehicle, kWeapons, kWorld, kTeleport, kCurrency, kWardrobe, kBodyguards,
                  kCheats, kCollectibles, kSettings, kPageCount };
constexpr const char* kPageNames[kPageCount] = { "PLAYER OPTIONS",   "VEHICLE SPAWNER",   "WEAPON LOADOUT",
                                                 "WORLD & TIME",     "TELEPORT MANAGER",  "CURRENCY / ATM",
                                                 "WARDROBE & SWAP",  "BODYGUARDS",        "STORY CHEATS",
                                                 "COLLECTIBLES",     "SETTINGS & BINDINGS" };

enum class Badge { None, On, Off, Chevron, Action };

struct RowInput {
    bool select = false;  // A / Enter / click
    int adjust = 0;       // -1 / +1 (Left/Right, D-Pad, mouse wheel)
    float accel = 1.0f;   // grows while Left/Right is held
    bool reset = false;   // X / Delete
};

struct RowDef {
    std::string label;
    std::string value;    // right-aligned text; Badge::Action draws it inside a pill
    std::string desc;
    Badge badge = Badge::None;
    bool numeric = false;      // mouse wheel adjusts it
    bool dashedBefore = false; // dashed separator above this row
    float slider = -1.0f;      // 0..1 draws a slider track under the value
    std::function<void(const RowInput&)> act;
};

// Leonida Trainer palette: navy #0A0D18 panels, magenta #FF2A85 selection, sky #29C2FF accents, gold #FFB02E sun.
ImU32 kColPanel = IM_COL32(10, 13, 24, 228);                // deep smoked navy, alpha follows Background Opacity
ImU32 kColIndexBar = IM_COL32(6, 8, 15, 245);
ImU32 kColFooter = IM_COL32(8, 10, 19, 228);
ImU32 kColMagenta = IM_COL32(255, 42, 133, 255);            // #FF2A85 primary accent (theme)
ImU32 kColCyan = IM_COL32(41, 194, 255, 255);               // #29C2FF secondary accent (theme)
constexpr ImU32 kColGreen = IM_COL32(52, 232, 112, 255);    // vibrant green pill
constexpr ImU32 kColGreenText = IM_COL32(6, 36, 16, 255);
constexpr ImU32 kColWhite = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kColLavender = IM_COL32(215, 212, 228, 255);
constexpr ImU32 kColSlate = IM_COL32(158, 158, 172, 255);
ImU32 kColSelectL = IM_COL32(255, 42, 133, 245);            // #FF2A85
ImU32 kColSelectR = IM_COL32(230, 30, 116, 245);
constexpr ImU32 kColInk = IM_COL32(24, 8, 42, 255);         // silhouettes and text outlines
constexpr ImU32 kColDash = IM_COL32(150, 146, 168, 130);
constexpr float kFontSize = 18.0f;

ImFont* g_body = nullptr;
ImFont* g_script = nullptr;

int g_page = kMain;
int g_mainSel = 0;
int g_sel[kPageCount]{};
char g_modelName[64] = "";
char g_locationName[64] = "";
int g_paintPreset = 0;
int g_weather = 0;
int g_vehCategory = 0;
int g_vehModel = 0;
int g_weaponIdx = 0;
int g_targeting = 0;
int g_landmark = 0;
int g_outfit = 0;
int g_scroll[kPageCount + 1]{};  // first visible row per page (index 0 = main menu)
bool g_searchOpen = false;       // Quick-Search (F3 / Y) replaces the page with fuzzy results
bool g_searchFocus = false;      // give the search box the keyboard on the next frame
char g_search[64] = "";
int g_searchSel = 0;
int g_searchScroll = 0;
constexpr size_t kSearchLimit = 40;
Config* g_cfg = nullptr;            // live config edited by the Settings tab
std::filesystem::path g_dir;        // where LeonidaTrainer.ini lives
float g_lastPanelH = 640.0f;        // measured last frame, for vertical centring

enum class Capture { None, Menu, Noclip };
Capture g_capture = Capture::None;
bool g_capHeld[256]{};
std::string g_notice;
double g_noticeUntil = 0.0;

void Notice(std::string text) {
    g_notice = std::move(text);
    g_noticeUntil = ImGui::GetTime() + 4.0;
}

// Accent colours, selection gradient and panel opacity follow the config every frame.
void ApplyTheme(const Config& cfg) {
    const auto& p = cfg.theme.primary;
    const auto& q = cfg.theme.secondary;
    const int a = std::clamp(cfg.opacityPct, kOpacityMin, kOpacityMax) * 255 / 100;
    kColMagenta = IM_COL32(p[0], p[1], p[2], 255);
    kColSelectL = IM_COL32(p[0], p[1], p[2], 245);
    kColSelectR = IM_COL32(p[0] * 9 / 10, p[1] * 7 / 10, p[2] * 7 / 8, 245);  // same hue, a shade deeper
    kColCyan = IM_COL32(q[0], q[1], q[2], 255);
    kColPanel = IM_COL32(10, 13, 24, std::min(240, a));
    kColIndexBar = IM_COL32(6, 8, 15, std::min(255, a + 10));
    kColFooter = IM_COL32(8, 10, 19, std::min(238, a));
}

void ApplyConfigEffects(const Config& cfg) {
    Input::SetHotkeys(cfg);
    MenuBridge::ApplyLimits(cfg);
}

std::string Fmt(const char* fmt, double v) {
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), fmt, v);
    return buf;
}

std::string WideToAscii(const std::wstring& ws) {
    std::string out;
    out.reserve(ws.size());
    for (wchar_t ch : ws) {
        out.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
    }
    return out;
}

float TextW(ImFont* f, float size, const char* s) {
    return f->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x;
}

// Bahnschrift reaches ImGui only in its regular cut: a slight double strike reads as bold.
void BoldText(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const char* s) {
    dl->AddText(f, size, p, col, s);
    dl->AddText(f, size, ImVec2(p.x + std::max(0.6f, size * 0.035f), p.y), col, s);
}

std::string EllipsizeText(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (maxWidth <= 0.0f || text.empty()) {
        return {};
    }
    if (TextW(font, fontSize, text.c_str()) <= maxWidth) {
        return text;
    }
    const float ellW = TextW(font, fontSize, "...");
    std::string out = text;
    while (!out.empty()) {
        do {  // trim one UTF-8 codepoint
            out.pop_back();
        } while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0u) == 0x80u);
        if (TextW(font, fontSize, out.c_str()) + ellW <= maxWidth) {
            return out + "...";
        }
    }
    return "...";
}

void Send(SandboxCmd type, int32_t a = 0, int32_t b = 0, std::string text = {}) {
    SandboxCommand cmd{};
    cmd.type = type;
    cmd.a = a;
    cmd.b = b;
    cmd.text = std::move(text);
    MenuBridge::Send(std::move(cmd));
}

// ------------------------------------------------------------------ row builders

RowDef Toggle(const char* label, bool& field, const char* desc) {
    RowDef r;
    r.label = label;
    r.desc = desc;
    r.badge = field ? Badge::On : Badge::Off;
    r.act = [&field](const RowInput& in) {
        if (in.select || in.adjust != 0) {
            field = !field;
        }
    };
    return r;
}

RowDef Action(std::string label, std::string pill, std::string desc, std::function<void()> fn) {
    RowDef r;
    r.label = std::move(label);
    r.value = std::move(pill);
    r.desc = std::move(desc);
    r.badge = Badge::Action;
    r.act = [fn = std::move(fn)](const RowInput& in) {
        if (in.select && fn) {
            fn();
        }
    };
    return r;
}

// A feature whose opcode is not in the VISE SDK headers yet: the row is there, selecting it only logs.
RowDef Pending(std::string label, const char* what) {
    std::string desc = std::string(kPendingLabel) + " " + what + " Nothing is sent to the game yet.";
    return Action(label, "PENDING", std::move(desc), [label] { Send(SandboxCmd::PendingOpcode, 0, 0, label); });
}

RowDef Value(std::string label, std::string value, std::string desc, std::function<void(const RowInput&)> act) {
    RowDef r;
    r.label = std::move(label);
    r.value = std::move(value);
    r.desc = std::move(desc);
    r.act = std::move(act);
    return r;
}

// Left/Right step within [lo, hi]; X resets to `resetTo` (lo when negative).
RowDef Multiplier(const char* label, float& field, float lo, float hi, float step, const char* desc,
                  float resetTo = -1.0f) {
    RowDef r = Value(label, Fmt("< %.2fx >", field), desc, [&field, lo, hi, step, resetTo](const RowInput& in) {
        if (in.adjust != 0) {
            field = std::clamp(std::round((field + step * static_cast<float>(in.adjust)) / step) * step, lo, hi);
        } else if (in.reset) {
            field = resetTo < 0.0f ? lo : resetTo;
        }
    });
    r.numeric = true;
    return r;
}

// "< name >" row: Left/Right (or the wheel) cycles idx, A runs onSelect.
RowDef Stepper(std::string label, const std::string& name, std::string desc, int& idx, int count,
               std::function<void()> onChange = nullptr, std::function<void()> onSelect = nullptr) {
    RowDef r = Value(std::move(label), "< " + name + " >", std::move(desc),
                     [&idx, count, onChange = std::move(onChange), onSelect = std::move(onSelect)](const RowInput& in) {
                         if (in.adjust != 0 && count > 0) {
                             idx = (idx + in.adjust + count) % count;
                             if (onChange) {
                                 onChange();
                             }
                         } else if (in.select && onSelect) {
                             onSelect();
                         }
                     });
    r.numeric = true;
    return r;
}

// "< 12 >" row for an int setting: Left/Right (or the wheel) steps it inside [lo, hi].
RowDef IntRow(const char* label, int& field, int lo, int hi, int step, const char* fmt, const char* desc,
              std::function<void()> onChange = nullptr) {
    char buf[40]{};
    std::snprintf(buf, sizeof(buf), fmt, field);
    RowDef r = Value(label, std::string("< ") + buf + " >", desc,
                     [&field, lo, hi, step, onChange = std::move(onChange)](const RowInput& in) {
                         if (in.adjust != 0) {
                             field = std::clamp(field + step * in.adjust, lo, hi);
                             if (onChange) {
                                 onChange();
                             }
                         }
                     });
    r.numeric = true;
    return r;
}

// Same for a float setting, snapped to its step so repeated nudges never drift.
RowDef FloatRow(const char* label, float& field, float lo, float hi, float step, const char* fmt, const char* desc) {
    char buf[40]{};
    std::snprintf(buf, sizeof(buf), fmt, static_cast<double>(field));
    RowDef r = Value(label, std::string("< ") + buf + " >", desc, [&field, lo, hi, step](const RowInput& in) {
        if (in.adjust != 0) {
            field = std::clamp(std::round((field + step * static_cast<float>(in.adjust)) / step) * step, lo, hi);
        }
    });
    r.numeric = true;
    return r;
}

// One colour channel (0-255 in steps of 15); touching it switches the theme to Custom.
RowDef ColorRow(const char* label, uint8_t& channel, ThemeConfig& theme, const char* desc) {
    int v = channel;
    RowDef r = IntRow(label, v, 0, 255, 15, "%d", desc);
    r.act = [&channel, &theme](const RowInput& in) {
        if (in.adjust != 0) {
            channel = static_cast<uint8_t>(std::clamp(static_cast<int>(channel) + 15 * in.adjust, 0, 255));
            theme.preset = kThemeCustom;
        }
    };
    return r;
}

// Key binding row: A starts "Press a key..." capture for it.
RowDef KeyRow(const char* label, uint32_t vk, Capture which, const char* desc) {
    const bool capturing = g_capture == which;
    return Value(label, capturing ? "Press a key..." : WideToAscii(FriendlyKeyName(vk)), desc, [which](const RowInput& in) {
        if (in.select) {
            g_capture = which;
            for (int k = 0; k < 256; ++k) {
                g_capHeld[k] = Input::RealKeyDown(static_cast<uint32_t>(k));
            }
        }
    });
}

// Keys a binding may not use: the Back keys cancel, Alt is the Alt+F4 guard, modifiers are ambiguous.
bool CaptureForbidden(uint32_t vk) {
    return vk < 9 || vk == VK_ESCAPE || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LMENU ||
           vk == VK_RMENU || IsBackVk(vk);
}

// Polls the hardware for the next fresh key press while a binding is being captured.
// Cancelling is the caller's job: any Back key (Esc, Backspace, Numpad 0, B) cancels instead of going back.
void PollCapture(Config& cfg) {
    for (uint32_t vk = 9; vk < 255; ++vk) {
        const bool down = Input::RealKeyDown(vk);
        const bool fresh = down && !g_capHeld[vk];
        g_capHeld[vk] = down;
        if (!fresh || CaptureForbidden(vk)) {
            continue;
        }
        (cfg.controls.*(g_capture == Capture::Menu ? &ControlsConfig::keyToggleMenu : &ControlsConfig::keyNoclip)) = vk;
        const bool ok = SaveConfig(g_dir, cfg);  // whole config, so a hot reload cannot drop unsaved edits
        Notice(std::string(g_capture == Capture::Menu ? "Menu key" : "Noclip key") + " bound to " +
               WideToAscii(FriendlyKeyName(vk)) + (ok ? " and saved" : " (could not save LeonidaTrainer.ini)"));
        g_capture = Capture::None;
        return;
    }
}

// The hosting launcher cannot change while the game runs, so it is detected once.
const char* LauncherDisplay() {
    static const std::string name = [] {
        return std::string(LauncherName(DetectLauncher(LoadedModuleNames(), {})));
    }();
    return name.c_str();
}

void WriteProbeReport() {
    std::string path;
    std::string error;
    Notice(probe::Write(path, error) ? ("Probe report written to " + path)
                                     : ("Probe report failed: " + error));
}

void BuildSettingsRows(std::vector<RowDef>& rows, Config& cfg) {
    auto sectionStart = [&rows](RowDef r) {
        r.dashedBefore = true;
        rows.push_back(std::move(r));
    };
    // Keybinds
    rows.push_back(KeyRow("Menu Toggle Key", cfg.controls.keyToggleMenu, Capture::Menu,
                          "A, then press any key (Esc or Backspace cancels). Saved at once. Held Alt never triggers it."));
    rows.push_back(KeyRow("Noclip Toggle Key", cfg.controls.keyNoclip, Capture::Noclip,
                          "A, then press any key (Esc or Backspace cancels). Held with key_noclip_mods (default Ctrl+Shift); menu closed."));
    const int combo = PadComboIndex(cfg.controls);
    const int count = static_cast<int>(std::size(kPadCombos));
    RowDef pad = Value("Controller Combo", std::string("< ") + (combo >= 0 ? kPadCombos[combo].name : "Custom") + " >",
                       "Left/Right picks the controller button combo that opens the menu.",
                       [&cfg, combo, count](const RowInput& in) {
                           if (in.adjust != 0) {
                               const int cur = combo >= 0 ? combo : (in.adjust > 0 ? -1 : 0);
                               ApplyPadCombo(cfg.controls, (cur + in.adjust + count) % count);
                           }
                       });
    pad.numeric = true;
    rows.push_back(std::move(pad));

    // Appearance & layout
    ThemeConfig& th = cfg.theme;
    RowDef preset = Stepper("Theme Preset", kThemePresets[th.preset].name, "Left/Right picks a colour theme.",
                            th.preset, static_cast<int>(std::size(kThemePresets)),
                            [&th] { ApplyThemePreset(th, th.preset); });
    preset.dashedBefore = true;
    rows.push_back(std::move(preset));
    rows.push_back(ColorRow("Primary Accent R", th.primary[0], th, "Red channel of the primary accent."));
    rows.push_back(ColorRow("Primary Accent G", th.primary[1], th, "Green channel of the primary accent."));
    rows.push_back(ColorRow("Primary Accent B", th.primary[2], th, "Blue channel of the primary accent."));
    rows.push_back(ColorRow("Secondary Accent R", th.secondary[0], th, "Red channel of the secondary accent."));
    rows.push_back(ColorRow("Secondary Accent G", th.secondary[1], th, "Green channel of the secondary accent."));
    rows.push_back(ColorRow("Secondary Accent B", th.secondary[2], th, "Blue channel of the secondary accent."));
    rows.push_back(FloatRow("Overlay Scale", cfg.menuScale, kScaleMin, kScaleMax, 0.05f, "%.2fx",
                            "Size of the whole overlay (0.80x - 1.50x)."));
    rows.push_back(IntRow("Background Opacity", cfg.opacityPct, kOpacityMin, kOpacityMax, 5, "%d%%",
                          "How solid the panel background is (40% - 100%)."));
    rows.push_back(IntRow("Visible Rows", cfg.visibleRows, kRowsMin, kRowsMax, 1, "%d",
                          "Rows shown per page before the list scrolls (7 - 15)."));
    rows.push_back(Stepper("Overlay Position", kPositionNames[cfg.position], "Left/Right picks the screen anchor.",
                           cfg.position, static_cast<int>(std::size(kPositionNames))));
    rows.push_back(IntRow("Overlay X Offset", cfg.offsetX, -kOffsetMax, kOffsetMax, 10, "%d px",
                          "Fine-tunes the position sideways."));
    rows.push_back(IntRow("Overlay Y Offset", cfg.offsetY, -kOffsetMax, kOffsetMax, 10, "%d px",
                          "Fine-tunes the position up / down."));
    rows.push_back(Toggle("Show Header Banner", cfg.showBanner, "Shows the Leonida Trainer banner above the list."));
    rows.push_back(Toggle("Neon Backdrop", cfg.backdrop,
                          "Draws the synthwave backdrop (sun glow, grid, vignette) behind the overlay."));
    rows.push_back(Toggle("Show Footer Key Hints", cfg.showFooter, "Shows the key hints in the bar under the list. The credit line stays either way."));

    // Startup & gameplay defaults
    RowDef startOpen = Toggle("Start Menu Open on Load", cfg.startOpen, "Opens the menu as soon as Leonida Trainer loads.");
    startOpen.dashedBefore = true;
    rows.push_back(std::move(startOpen));
    rows.push_back(Toggle("Default God Mode on Load", cfg.startGodMode, "God Mode starts enabled."));
    rows.push_back(Toggle("Default Spawn Inside", cfg.spawnInside, "Spawn Inside Vehicle starts enabled."));
    rows.push_back(Toggle("Default Despawn Previous", cfg.despawnPrevious, "Despawn Previous starts enabled."));
    rows.push_back(FloatRow("Noclip Base Speed", cfg.noclipSpeed, kNoclipSpeedLo, kNoclipSpeedHi, 0.1f, "%.1fx",
                            "Free-fly speed multiplier (0.5x - 5.0x)."));
    rows.push_back(FloatRow("Sprint Max Multiplier", cfg.sprintMax, kSprintMaxLo, kSprintMaxHi, 0.1f, "%.1fx",
                            "Top of the Sprint Speed range (1.5x - 4.0x)."));

    // Config actions
    sectionStart(Action("Save Settings to LeonidaTrainer.ini", "SAVE", "Writes every setting on this page to LeonidaTrainer.ini.",
                        [&cfg] {
                            Notice(SaveConfig(g_dir, cfg) ? "Settings saved to LeonidaTrainer.ini"
                                                          : "Could not write LeonidaTrainer.ini");
                        }));
    rows.push_back(Action("Reload Settings from LeonidaTrainer.ini", "RELOAD", "Discards unsaved changes and re-reads the file.",
                          [&cfg] {
                              cfg = LoadOrCreateConfig(g_dir);
                              Notice("Settings reloaded from LeonidaTrainer.ini");
                          }));
    rows.push_back(Action("Reset All Settings to Defaults", "RESET",
                          "Restores every setting to its default (press Save to keep it).", [&cfg] {
                              cfg = Config{};
                              Notice("Defaults restored - Save to keep them");
                          }));
    sectionStart(Value("Runtime", MenuBridge::RuntimeName(),
                       "VISE: running through the VISE host. Standalone ASI: Leonida Trainer's own script hook.",
                       [](const RowInput&) {}));
    rows.push_back(Value("Launcher", LauncherDisplay(),
                         "The launcher that loaded the game: Vodka, MiniXS, Larp, VISE or a plain ASI loader.",
                         [](const RowInput&) {}));
    const rage::RuntimeStatus status = MenuBridge::GetRuntimeStatus();
    rows.push_back(Value("Game Build",
                         status.profileName.empty() ? std::string("No profile for this build") : status.profileName,
                         "The build profile that matched. Drop a .profile into profiles\\ next to the .asi to add a build.",
                         [](const RowInput&) {}));
    rows.push_back(Value("Engine Routines", status.engineRoutines ? std::string("Enabled") : std::string("Off for this build"),
                         "Spawner, weapons, cash and paint need offsets that are only verified per build.",
                         [](const RowInput&) {}));
    rows.push_back(Action("Write Probe Report", "PROBE",
                          "Saves probe.txt (launcher, build, modules, profile problems). Send that file to the project.",
                          [] { WriteProbeReport(); }));
}

std::vector<RowDef> BuildRows(SandboxToggles& t, const SandboxSnapshot& snap) {
    std::vector<RowDef> rows;
    switch (g_page) {
        case kMain:
            for (int i = 0; i < kPageCount; ++i) {
                RowDef r;
                r.label = kPageNames[i];
                r.badge = Badge::Chevron;
                r.desc = "Open this category. Esc / Backspace / B returns here.";
                r.act = [i](const RowInput& in) {
                    if (in.select || in.adjust > 0) {
                        g_page = i;
                    }
                };
                rows.push_back(std::move(r));
            }
            rows.push_back(Toggle("God Mode", t.invincible, "The player takes no damage."));
            rows.back().dashedBefore = true;
            rows.push_back(Toggle("Never Wanted", t.lockWanted, "Keeps the wanted level at zero."));
            rows.push_back(Toggle("Anti-Gravity", t.antiGravity, "Disables gravity on the player and current vehicle."));
            rows.push_back(Toggle("Instant Brake", t.instantBrake, "Holds the driven vehicle at a standstill while enabled."));
            rows.push_back(Toggle("Super Jump", t.superJump, "Jumping on foot launches the player high into the air."));
            // Quick actions: the four commands people open another page for. Same commands, one keypress
            // from the landing page, so the main menu stays the place you start from.
            rows.push_back(Action("Heal & Armour", "RUN",
                                  "Quick action: full health and armour, same as the Player page.",
                                  [] { Send(SandboxCmd::HealArmour); }));
            rows.back().dashedBefore = true;
            rows.push_back(Action("Repair Vehicle", "RUN",
                                  "Quick action: repairs and washes the vehicle you are in or last spawned.",
                                  [] { Send(SandboxCmd::RepairVehicle); }));
            rows.push_back(Action("Clear Wanted", "RUN",
                                  "Quick action: clears the wanted level once, same as the Player page.",
                                  [] { Send(SandboxCmd::ClearWanted); }));
            rows.push_back(Action("Warp to Waypoint", "GO",
                                  "Quick action: teleports to the map waypoint.",
                                  [] { Send(SandboxCmd::TeleportToMapWaypoint); }));
            break;
        case kPlayer:
            rows.push_back(Toggle("God Mode", t.invincible, "The player takes no damage."));
            rows.push_back(Toggle("Never Wanted", t.lockWanted,
                                  "Keeps the wanted level at zero: it is cleared and capped every tick."));
            rows.push_back(Toggle("Anti-Gravity", t.antiGravity, "Disables gravity on the player and current vehicle."));
            rows.push_back(Action("Clear Wanted Level", "RUN", "Clears the current wanted level once.",
                                  [] { Send(SandboxCmd::ClearWanted); }));
            rows.push_back(Toggle("Super Jump", t.superJump, "Jumping on foot launches the player high into the air."));
            rows.push_back(Multiplier("Sprint Speed", t.sprintMult, 1.0f, 4.0f, 0.25f,
                                      "On-foot movement speed (1x - 4x). X resets to 1x."));
            rows.push_back(Toggle("No Ragdoll / Seatbelt", t.noRagdoll,
                                  "The player never ragdolls and is never thrown through the windscreen."));
            rows.push_back(Toggle("Noclip / Free-Fly", t.noclip,
                                  "Fly through everything: WASD or left stick, Space / RT up, Shift / LT down, "
                                  "Ctrl / L3 boost. Ctrl+Shift+N toggles it with the menu closed."));
            rows.push_back(Action("Clean Player", "RUN", "Removes blood and wetness from the player.",
                                  [] { Send(SandboxCmd::CleanPlayer); }));
            rows.push_back(Action("Heal & Refill Armour", "RUN", "Restores full health and armour on every body zone.",
                                  [] { Send(SandboxCmd::HealArmour); }));
            rows.push_back(Action("Reset Stuck State", "RESET",
                                  "Cancels any pending spawn, seating, teleport, cash or paint, and frees the player "
                                  "(tasks cleared, unfrozen, collision and gravity back).",
                                  [] { Send(SandboxCmd::ResetStuck); }));
            break;
        case kVehicle: {
            const std::string model(g_modelName);
            const VehicleCategory& cat = kVehicleCategories[g_vehCategory];
            g_vehModel = std::clamp(g_vehModel, 0, static_cast<int>(cat.count) - 1);
            const CatalogVehicle& pick = cat.items[g_vehModel];
            rows.push_back(Action("Spawn Vehicle", model.empty() ? "TYPE MODEL" : "SPAWN",
                                  "Spawns the model typed in the box below in front of you.",
                                  [model] { Send(SandboxCmd::SpawnVehicle, 0, 0, model); }));
            rows.push_back(Stepper("Category", cat.name, "Left/Right picks a vehicle category.", g_vehCategory,
                                   static_cast<int>(std::size(kVehicleCategories)), [] { g_vehModel = 0; }));
            rows.push_back(Stepper("Model", pick.display, "Left/Right picks a model, A spawns it.", g_vehModel,
                                   static_cast<int>(cat.count), nullptr,
                                   [m = pick.model] { Send(SandboxCmd::SpawnVehicle, 0, 0, m); }));
            rows.push_back(Action("Spawn Selected", "SPAWN", "Spawns the vehicle chosen above.",
                                  [m = pick.model] { Send(SandboxCmd::SpawnVehicle, 0, 0, m); }));
            rows.push_back(Toggle("Spawn Inside Vehicle", t.spawnInside, "Seats you in each vehicle you spawn."));
            rows.push_back(Toggle("Despawn Previous", t.despawnPrevious,
                                  "Deletes the vehicle you spawned before when you spawn a new one."));
            rows.push_back(Action("Repair Vehicle", "RUN", "Fully repairs your current vehicle.",
                                  [] { Send(SandboxCmd::RepairVehicle); }));
            rows.push_back(Action("Wash Vehicle", "RUN", "Removes all dirt from your current vehicle.",
                                  [] { Send(SandboxCmd::WashVehicle); }));
            rows.push_back(Action("Flip Upright", "RUN", "Puts your current vehicle back on its wheels.",
                                  [] { Send(SandboxCmd::FlipVehicle); }));
            rows.push_back(Toggle("Instant Brake", t.instantBrake,
                                  "While you drive, holds the vehicle at a standstill (forward speed 0) until off."));
            rows.push_back(Toggle("Vehicle God Mode", t.vehInvincible, "The vehicle you drive takes no damage."));
            rows.push_back(Multiplier("Engine Power", t.vehPowerMult, 1.0f, 10.0f, 0.5f,
                                      "Torque and top speed multiplier for the vehicle you drive (1x - 10x)."));
            rows.push_back(Toggle("Car Flight", t.carFlight,
                                  "Fly the vehicle you sit in: W / S or left stick thrust, A / D turn, Num 8 / 5 or right "
                                  "stick pitch, Space / RT up, Shift / LT down. Hovers when you let go."));
            rows.push_back(Stepper("Flight Speed", kFlightPresets[t.flightPreset].name,
                                   "Left/Right picks the Car Flight speed.", t.flightPreset,
                                   static_cast<int>(std::size(kFlightPresets))));
            rows.push_back(Action("Force Unlock", "RUN",
                                  "Unlocks the vehicle you are in or getting into (on foot: the one you spawned last).",
                                  [] { Send(SandboxCmd::UnlockVehicle); }));
            rows.push_back(Action("Hotwire", "RUN", "Unlocks it, removes the need for keys and starts the engine.",
                                  [] { Send(SandboxCmd::HotwireVehicle); }));
            rows.push_back(Action("Strip GPS Trackers", "RUN",
                                  "Removes the Standard (yellow) or Advanced (red) tracker from the vehicle.",
                                  [] { Send(SandboxCmd::StripTrackers); }));
            rows.push_back(Toggle("Auto Unlock & Hotwire", t.autoHotwire,
                                  "Any vehicle you start to enter is unlocked, needs no keys and has its engine on."));
            rows.push_back(Action("Delete Spawned Vehicles", std::to_string(snap.trackedSpawns),
                                  "Deletes every vehicle Leonida Trainer spawned (not the one you sit in). Past 8, the oldest "
                                  "is deleted for you.",
                                  [] { Send(SandboxCmd::DeleteSpawned); }));
            const int count = static_cast<int>(std::size(kPaintPresets));
            RowDef paint = Value("Paint Preset", std::string("< ") + kPaintPresets[g_paintPreset].name + " >",
                                 "Left/Right picks a primary + secondary colour preset, A paints your vehicle "
                                 "(on foot: the one you spawned last).",
                                 [count](const RowInput& in) {
                                     if (in.adjust != 0) {
                                         g_paintPreset = (g_paintPreset + in.adjust + count) % count;
                                     } else if (in.select) {
                                         Send(SandboxCmd::PaintVehicle, g_paintPreset);
                                     }
                                 });
            paint.numeric = true;  // Left/Right changes the value instead of switching tabs
            rows.push_back(std::move(paint));
            break;
        }
        case kWeapons:
            rows.push_back(Action("Remove All Weapons", "RUN", "Takes every weapon away and switches to unarmed.",
                                  [] { Send(SandboxCmd::RemoveAllWeapons); }));
            rows.push_back(Stepper("Weapon", kWeaponCatalog[g_weaponIdx].name, "Left/Right picks a weapon, A gives it.",
                                   g_weaponIdx, static_cast<int>(std::size(kWeaponCatalog)), nullptr,
                                   [] { Send(SandboxCmd::GiveWeapon, g_weaponIdx); }));
            rows.push_back(Action("Give Weapon", "GIVE", "Adds the weapon chosen above to your inventory.",
                                  [] { Send(SandboxCmd::GiveWeapon, g_weaponIdx); }));
            rows.push_back(Stepper("Targeting Mode", kTargetingModes[g_targeting],
                                   "Left/Right changes how aiming assists you; it applies immediately.", g_targeting,
                                   static_cast<int>(std::size(kTargetingModes)),
                                   [] { Send(SandboxCmd::SetTargetingMode, g_targeting); }));
            rows.push_back(Toggle("Infinite Ammo", t.infiniteAmmo, "Ammo reserves never run out."));
            rows.push_back(Toggle("No Reload", t.noReload, "The magazine never empties, so you never reload."));
            rows.push_back(Toggle("Explosive Ammo", t.explosiveAmmo, "Your bullets explode on impact."));
            break;
        case kWorld: {
            const int count = static_cast<int>(std::size(kWeathers));
            RowDef weather = Value("Weather", std::string("< ") + kWeathers[g_weather].name + " >",
                                 "Left/Right changes the weather immediately.", [count](const RowInput& in) {
                                     if (in.adjust != 0) {
                                         g_weather = (g_weather + in.adjust + count) % count;
                                     }
                                     if (in.adjust != 0 || in.select) {
                                         Send(SandboxCmd::SetWeather, g_weather);
                                     }
                                 });
            weather.numeric = true;  // Left/Right cycles the preset instead of switching tabs
            rows.push_back(std::move(weather));
            rows.push_back(Toggle("Lock Weather", t.lockWeather,
                                  "Holds the weather you picked: frozen, and put back whenever the game changes it."));
            const int minutes = std::clamp(snap.clockHour, 0, 23) * 60 + std::clamp(snap.clockMinute, 0, 59);
            char clock[24]{};
            std::snprintf(clock, sizeof(clock), "< %02d:%02d >", minutes / 60, minutes % 60);
            RowDef time = Value("Time of Day", clock,
                                "Left/Right or the mouse wheel moves the clock in 15-minute steps; click the bar to "
                                "jump. X resets to 12:00.",
                                [minutes](const RowInput& in) {
                                    int next = -1;
                                    if (in.adjust != 0) {
                                        const int step = 15 * std::max(1, static_cast<int>(in.accel));
                                        next = ((minutes / 15) * 15 + in.adjust * step + 1440) % 1440;
                                    } else if (in.reset) {
                                        next = 12 * 60;
                                    }
                                    if (next >= 0) {
                                        Send(SandboxCmd::SetClock, next / 60, next % 60);
                                    }
                                });
            time.numeric = true;
            time.slider = static_cast<float>(minutes) / 1440.0f;
            rows.push_back(std::move(time));
            rows.push_back(Toggle("Freeze Clock", t.freezeClock, "Stops the in-game clock and sets it back whenever the game moves it."));
            rows.push_back(Multiplier("Time Scale", t.timeScale, kTimeScaleMin, kTimeScaleMax, 0.1f,
                                      "Game speed: 0.1x is slow motion. X resets to 1x.", 1.0f));
            rows.push_back(Multiplier("Traffic Density", t.trafficDensity, kDensityMin, kDensityMax, 0.1f,
                                      "How many vehicles fill the roads (0x - 2x). X resets to 1x.", 1.0f));
            rows.push_back(Multiplier("Pedestrian Density", t.pedDensity, kDensityMin, kDensityMax, 0.1f,
                                      "How many pedestrians fill the streets (0x - 2x). X resets to 1x.", 1.0f));
            rows.push_back(Action("Clear Area", "RUN", "Removes vehicles, pedestrians and objects within 100 m.",
                                  [] { Send(SandboxCmd::ClearArea); }));
            break;
        }
        case kTeleport: {
            rows.push_back(Action("Teleport to Map Waypoint", snap.waypointActive ? "GO" : "NO WAYPOINT",
                                  "Moves you (and your vehicle) to the waypoint set on the map, on the ground.",
                                  [] { Send(SandboxCmd::TeleportToMapWaypoint); }));
            rows.push_back(Stepper("Landmark", kLandmarks[g_landmark].name, "Left/Right picks a landmark, A teleports.",
                                   g_landmark, static_cast<int>(std::size(kLandmarks)), nullptr,
                                   [] { Send(SandboxCmd::GoLandmark, g_landmark); }));
            rows.push_back(Action("Go to Landmark", "GO", "Teleports you to the landmark chosen above.",
                                  [] { Send(SandboxCmd::GoLandmark, g_landmark); }));
            rows.push_back(Action("Nudge Forward (+5 m)", "GO", "Moves you 5 metres the way you are facing.",
                                  [] { Send(SandboxCmd::Nudge, 0); }));
            rows.push_back(Action("Nudge Up (+5 m)", "GO", "Lifts you 5 metres straight up.",
                                  [] { Send(SandboxCmd::Nudge, 1); }));
            rows.push_back(Action("Bookmark Map Waypoint", snap.waypointActive ? "SAVE" : "NO WAYPOINT",
                                  "Saves the waypoint set on the map, named from the box below; teleporting to it "
                                  "finds the ground from the sky down.",
                                  [w = snap.waypointActive, x = snap.waypointPos[0], y = snap.waypointPos[1],
                                   z = snap.waypointPos[2]] {
                                      if (!w) {
                                          Notice("Set a waypoint on the map first");
                                      } else if (MenuBridge::SaveLocation(g_locationName, x, y, z, 0.0f)) {
                                          g_locationName[0] = '\0';
                                      }
                                  }));
            rows.push_back(Action("Save Current Location", "SAVE",
                                  "Saves where you stand, named from the box below, to LeonidaTrainerWaypoints.ini.", [] {
                                      if (MenuBridge::SaveCurrentLocation(g_locationName)) {
                                          g_locationName[0] = '\0';
                                      }
                                  }));
            const auto& saved = MenuBridge::SavedLocations();
            for (size_t i = 0; i < saved.size(); ++i) {
                char desc[160]{};
                std::snprintf(desc, sizeof(desc), "(%.1f, %.1f, %.1f)   A: teleport   X / Delete: remove",
                              saved[i].x, saved[i].y, saved[i].z);
                RowDef r = Action(saved[i].name, "GO", desc, nullptr);
                r.dashedBefore = (i == 0);
                r.act = [i](const RowInput& in) {
                    if (in.select) {
                        MenuBridge::TeleportToLocation(i);
                    } else if (in.reset) {
                        (void)MenuBridge::DeleteLocation(i);
                    }
                };
                rows.push_back(std::move(r));
            }
            break;
        }
        case kCurrency: {
            constexpr const char* kLabels[] = { "Add $10,000", "Add $100,000", "Add $1,000,000", "Add $10,000,000" };
            static_assert(std::size(kLabels) == std::size(kCashPresets));
            for (int i = 0; i < static_cast<int>(std::size(kLabels)); ++i) {
                rows.push_back(Action(kLabels[i], "ADD",
                                      "Adds this amount to the active character's cash (up to $999,999,999).",
                                      [i] { Send(SandboxCmd::AddCash, i); }));
            }
            break;
        }
        case kWardrobe: {
            rows.push_back(Action("Switch Protagonist", "SWITCH",
                                  "Switches to the other protagonist when the game reports them nearby and ready.",
                                  [] { Send(SandboxCmd::SwitchProtagonist); }));
            rows.push_back(Action("Scan Outfit Presets", snap.outfitCount > 0 ? std::to_string(snap.outfitCount) : "SCAN",
                                  "Reads the outfit presets the game has loaded, for the rows below.",
                                  [] { Send(SandboxCmd::ScanOutfits); }));
            const int outfits = std::max(1, snap.outfitCount);
            g_outfit = std::clamp(g_outfit, 0, outfits - 1);
            const std::string pick = snap.outfitCount > 0
                                         ? std::to_string(g_outfit + 1) + " / " + std::to_string(snap.outfitCount)
                                         : std::string("scan first");
            rows.push_back(Stepper("Outfit Preset", pick, "Left/Right picks a loaded preset, A puts it on.", g_outfit,
                                   outfits, nullptr, [] { Send(SandboxCmd::ApplyOutfit, g_outfit); }));
            rows.push_back(Action("Random Outfit", "WEAR", "Puts on a random loaded preset.",
                                  [] { Send(SandboxCmd::ApplyOutfit, -1); }));
            rows.push_back(Action("Clean Outfit", "RUN", "Removes dirt and wetness from the clothes.",
                                  [] { Send(SandboxCmd::CleanOutfit); }));
            rows.push_back(Pending("Become an Animal", "Ped swap needs the async ped-create opcode."));
            rows.push_back(Pending("Become a Pedestrian", "Ped swap needs the async ped-create opcode."));
            rows.push_back(Pending("Clothing Pieces", "Single clothing items need the wardrobe inventory opcodes."));
            break;
        }
        case kBodyguards:
            rows.push_back(Action("Recruit Nearest Pedestrian",
                                  std::to_string(snap.bodyguards) + " / " + std::to_string(kMaxBodyguards),
                                  "The nearest pedestrian within 40 m joins you: your group, your relationship group "
                                  "(never hostile to you), armed with the weapon below.",
                                  [] { Send(SandboxCmd::RecruitBodyguard); }));
            rows.push_back(Stepper("Formation", kGuardFormations[t.guardFormation],
                                   "Left/Right changes how your bodyguards follow you.", t.guardFormation,
                                   static_cast<int>(std::size(kGuardFormations))));
            rows.push_back(Stepper("Bodyguard Weapon", kWeaponCatalog[t.guardWeapon].name,
                                   "Left/Right picks the weapon each new recruit gets.", t.guardWeapon,
                                   static_cast<int>(std::size(kWeaponCatalog))));
            rows.push_back(Toggle("Police Ignore Me", t.policeIgnore, "The police take no notice of you."));
            rows.push_back(Toggle("Everyone Ignores Me", t.everyoneIgnore, "Nobody reacts to you."));
            rows.push_back(Action("Dismiss All Bodyguards", "CLEAR", "Lets every bodyguard go.",
                                  [] { Send(SandboxCmd::DismissBodyguards); }));
            rows.push_back(Pending("Spawn Bodyguard by Model", "New peds need the async ped-create opcode."));
            break;
        case kCheats:
            rows.push_back(Stepper("Screen Filter", kScreenFilters[t.screenFilter].name,
                                   "Left/Right picks a screen filter (timecycle modifier). None clears it.",
                                   t.screenFilter, static_cast<int>(std::size(kScreenFilters))));
            rows.push_back(Toggle("Explosive Ammo", t.explosiveAmmo, "Your bullets explode on impact."));
            rows.push_back(Toggle("Fire Ammo", t.fireAmmo, "Your bullets set targets on fire."));
            rows.push_back(Pending("Explosive Melee", "The explosive melee flag is not in the SDK headers."));
            rows.push_back(Toggle("Ghost Town", t.ghostTown, "No traffic and no pedestrians."));
            rows.push_back(Toggle("Chaos Traffic", t.chaosTraffic, "Three times the traffic and crowds."));
            rows.push_back(Action("Lightning Strike", "RUN", "A lightning flash right now.",
                                  [] { Send(SandboxCmd::LightningStrike); }));
            break;
        case kCollectibles:
            for (const char* c : kCollectibleCategories) {
                rows.push_back(Pending(std::string("Pull ") + c + " to Me",
                                       "Collectible pickup models are not in the headers."));
            }
            for (const char* c : kCollectibleCategories) {
                rows.push_back(Pending(DropCollectibleLabel(c), "Dropping collectibles at your position needs "
                                                                "their pickup models, which are not in the headers."));
            }
            rows.push_back(Pending(kDropAllCollectibles, "Dropping collectibles at your position needs their "
                                                         "pickup models, which are not in the headers."));
            rows.push_back(Pending("Radar: Street Art Targets", "Target stats and positions are not in the headers."));
            rows.push_back(Pending("Radar: Art Pieces", "Target stats and positions are not in the headers."));
            rows.push_back(Pending("Radar: Style Magazines", "Target stats and positions are not in the headers."));
            rows.push_back(Pending("Radar: Playlist Posters", "Target stats and positions are not in the headers."));
            rows.push_back(Pending("Warp to Next Target", "Target stats and positions are not in the headers."));
            break;
        case kSettings:
            if (g_cfg) {
                BuildSettingsRows(rows, *g_cfg);
            }
            break;
        default:
            break;
    }
    return rows;
}

// Quick-Search: every row of every page, the main menu's quick actions, plus one row per catalog vehicle,
// weapon and landmark, ranked by FuzzyScore. Rows keep their actions, so a found toggle flips and a found
// vehicle spawns.
std::vector<RowDef> BuildSearchRows(SandboxToggles& t, const SandboxSnapshot& snap) {
    std::vector<RowDef> all;
    std::vector<std::string> taken;  // labels that are searchable already, so no result shows up twice
    const int page = g_page;
    for (int p = 0; p < kPageCount; ++p) {
        g_page = p;
        for (RowDef& r : BuildRows(t, snap)) {
            r.desc = std::string(kPageNames[p]) + ": " + r.desc;
            r.dashedBefore = false;
            taken.push_back(r.label);
            all.push_back(std::move(r));
        }
    }
    // The main menu's quick actions last: they are shortcuts, so they only appear when no page row already
    // carries that label. The category links are skipped — they are one keypress away.
    g_page = kMain;
    for (RowDef& r : BuildRows(t, snap)) {
        if (r.badge != Badge::Action || std::find(taken.begin(), taken.end(), r.label) != taken.end()) {
            continue;
        }
        r.desc = "MAIN MENU: " + r.desc;
        r.dashedBefore = false;
        all.push_back(std::move(r));
    }
    g_page = page;
    for (const VehicleCategory& cat : kVehicleCategories) {
        for (size_t i = 0; i < cat.count; ++i) {
            const CatalogVehicle& v = cat.items[i];
            all.push_back(Action(std::string("Spawn ") + v.display, "SPAWN",
                                 std::string("Vehicle (") + cat.name + "): model " + v.model,
                                 [m = v.model] { Send(SandboxCmd::SpawnVehicle, 0, 0, m); }));
        }
    }
    for (int i = 0; i < static_cast<int>(std::size(kWeaponCatalog)); ++i) {
        all.push_back(Action(std::string("Give ") + kWeaponCatalog[i].name, "GIVE", "Weapon: adds it to your inventory.",
                             [i] { Send(SandboxCmd::GiveWeapon, i); }));
    }
    for (int i = 0; i < static_cast<int>(std::size(kLandmarks)); ++i) {
        all.push_back(Action(std::string("Go to ") + kLandmarks[i].name, "GO", "Teleport: landmark.",
                             [i] { Send(SandboxCmd::GoLandmark, i); }));
    }
    std::vector<std::string> labels;
    labels.reserve(all.size());
    for (const RowDef& r : all) {
        labels.push_back(r.label);
    }
    std::vector<RowDef> rows;
    for (const size_t i : RankMatches(g_search, labels, kSearchLimit)) {
        rows.push_back(std::move(all[i]));
    }
    if (rows.empty()) {
        RowDef hint;
        hint.label = g_search[0] == '\0' ? "Type to search" : "No matches";
        hint.desc = "Actions, toggles, vehicles, weapons, landmarks and saved locations. Enter ends typing, then "
                    "Up/Down and Enter pick a result. F3 / Y or Esc closes the search.";
        rows.push_back(std::move(hint));
    }
    return rows;
}

// ------------------------------------------------------------------ drawing

void DashedLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col, float s) {
    const float dash = 7.0f * s;
    for (float x = x0; x < x1; x += dash * 1.8f) {
        dl->AddLine(ImVec2(x, y), ImVec2(std::min(x + dash, x1), y), col, std::max(1.0f, 1.5f * s));
    }
}

// Up and down arrows drawn as shapes: the system fonts' arrow glyphs are tiny at footer sizes.
float UpDownArrows(ImDrawList* dl, ImVec2 p, float size, ImU32 col) {
    const float w = size * 0.42f;
    const float t = std::max(1.0f, size * 0.09f);
    for (int i = 0; i < 2; ++i) {
        const float cx = p.x + w * 0.5f + static_cast<float>(i) * (w + size * 0.12f);
        const float top = p.y + size * 0.12f;
        const float bot = p.y + size * 0.92f;
        const float head = size * 0.3f;
        if (i == 0) {
            dl->AddTriangleFilled(ImVec2(cx, top), ImVec2(cx + w * 0.5f, top + head), ImVec2(cx - w * 0.5f, top + head), col);
            dl->AddLine(ImVec2(cx, top + head - 1.0f), ImVec2(cx, bot), col, t);
        } else {
            dl->AddTriangleFilled(ImVec2(cx, bot), ImVec2(cx - w * 0.5f, bot - head), ImVec2(cx + w * 0.5f, bot - head), col);
            dl->AddLine(ImVec2(cx, top), ImVec2(cx, bot - head + 1.0f), col, t);
        }
    }
    return w * 2.0f + size * 0.12f;
}

void Chevron(ImDrawList* dl, float rightX, float midY, float size, ImU32 col, float thick) {
    const ImVec2 pts[3] = { ImVec2(rightX - size * 0.5f, midY - size * 0.5f), ImVec2(rightX, midY),
                            ImVec2(rightX - size * 0.5f, midY + size * 0.5f) };
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, thick);
}

// Translucent "glass" card: vertical sheen over the fill, then a 1 px light border. The rounding is
// preserved by shading the vertices of a filled rounded rect instead of blending a quad.
void GlassRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float round, ImU32 top, ImU32 bottom, ImU32 border,
               float s) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, kColWhite, round);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, a, ImVec2(a.x, b.y), top, bottom);
    if (border != 0) {
        dl->AddRect(a, b, border, round, 0, std::max(1.0f, 1.0f * s));
    }
}

// Full-screen synthwave backdrop behind the panel: corner vignette, sunset glow and a perspective
// grid. Drawn on the background channel, so it never covers the game's own HUD for long.
void Backdrop(ImVec2 size, float s, ImU32 accent, ImU32 accent2) {
    if (size.x < 8.0f || size.y < 8.0f) {
        return;
    }
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float band = std::min(size.x, size.y) * 0.22f;
    const ImU32 edge = IM_COL32(6, 4, 12, 120);
    const ImU32 clear = IM_COL32(6, 4, 12, 0);
    dl->AddRectFilledMultiColor(ImVec2(0.0f, 0.0f), ImVec2(size.x, band), edge, edge, clear, clear);
    dl->AddRectFilledMultiColor(ImVec2(0.0f, size.y - band), ImVec2(size.x, size.y), clear, clear, edge, edge);
    dl->AddRectFilledMultiColor(ImVec2(0.0f, 0.0f), ImVec2(band, size.y), edge, clear, clear, edge);
    dl->AddRectFilledMultiColor(ImVec2(size.x - band, 0.0f), ImVec2(size.x, size.y), clear, edge, edge, clear);

    const ImVec2 sun(size.x * 0.5f, size.y * 0.88f);
    dl->AddCircleFilled(sun, size.y * 0.40f, (accent2 & 0x00FFFFFFu) | (static_cast<ImU32>(12) << IM_COL32_A_SHIFT), 96);
    dl->AddCircleFilled(sun, size.y * 0.24f, (accent & 0x00FFFFFFu) | (static_cast<ImU32>(16) << IM_COL32_A_SHIFT), 96);

    const float horizon = size.y * 0.80f;
    const float step = 64.0f * s;
    const ImU32 gridCol = (accent2 & 0x00FFFFFFu) | (static_cast<ImU32>(26) << IM_COL32_A_SHIFT);
    for (float x = -size.x; x < size.x * 2.0f; x += step) {
        dl->AddLine(ImVec2(x, size.y), ImVec2(size.x * 0.5f + (x - size.x * 0.5f) * 0.12f, horizon), gridCol,
                    std::max(1.0f, 1.0f * s));
    }
    for (int i = 0; i < 6; ++i) {
        const float t = static_cast<float>(i + 1) / 6.0f;
        const float y = horizon + (size.y - horizon) * t * t;
        const ImU32 col = (accent & 0x00FFFFFFu) | (static_cast<ImU32>(30.0f * (1.0f - t) + 8.0f) << IM_COL32_A_SHIFT);
        dl->AddLine(ImVec2(0.0f, y), ImVec2(size.x, y), col, std::max(1.0f, 1.0f * s));
    }
}

// Draws a right-aligned pill ending at rightX; returns its width.
float Pill(ImDrawList* dl, float rightX, float midY, float fontSize, const char* text, ImU32 fill, ImU32 border,
           ImU32 textCol, float s, ImU32 glowCol = 0, float minW = 0.0f) {
    const float padX = 12.0f * s;
    const float h = fontSize + 9.0f * s;
    const float textW = TextW(g_body, fontSize, text);
    const float w = std::max(minW, textW + padX * 2.0f);
    const ImVec2 a(rightX - w, midY - h * 0.5f);
    const ImVec2 b(rightX, midY + h * 0.5f);
    if (glowCol != 0) {
        for (int i = 2; i >= 1; --i) {
            const float g = static_cast<float>(i) * 1.8f * s;
            const ImU32 gc = (glowCol & 0x00FFFFFFu) | (static_cast<ImU32>(36 * (3 - i)) << IM_COL32_A_SHIFT);
            dl->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), gc, 3.0f * s + g, 0, 2.0f * s);
        }
    }
    if (fill != 0) {
        dl->AddRectFilled(a, b, fill, 6.0f * s);
    }
    if (border != 0) {
        dl->AddRect(a, b, border, 6.0f * s, 0, std::max(1.0f, 1.0f * s));
    }
    const float tx = a.x + (w - textW) * 0.5f;
    if (fill != 0 && border == 0) {
        BoldText(dl, g_body, fontSize, ImVec2(tx, midY - fontSize * 0.5f), textCol, text);
    } else {
        dl->AddText(g_body, fontSize, ImVec2(tx, midY - fontSize * 0.5f), textCol, text);
    }
    return w;
}

void Palm(ImDrawList* dl, ImVec2 base, float h, float lean, float s) {
    const ImVec2 top(base.x + lean * h, base.y - h);
    const ImVec2 bend(base.x + lean * h * 0.15f, base.y - h * 0.55f);
    dl->AddBezierQuadratic(base, bend, top, kColInk, std::max(2.0f, h * 0.05f));
    constexpr float kFronds[] = { -3.05f, -2.6f, -2.1f, -1.45f, -0.95f, -0.45f, -0.05f };
    const float len = h * 0.46f;
    for (const float ang : kFronds) {
        const ImVec2 dir(std::cos(ang), std::sin(ang));
        const ImVec2 mid(top.x + dir.x * len * 0.55f, top.y + dir.y * len * 0.55f - len * 0.08f);
        const ImVec2 tip(top.x + dir.x * len, top.y + dir.y * len * 0.45f + len * 0.42f);  // droop
        dl->AddBezierQuadratic(top, mid, tip, kColInk, std::max(2.0f, h * 0.035f));
        dl->AddTriangleFilled(top, mid,
                              ImVec2(mid.x + (tip.x - mid.x) * 0.7f, mid.y + (tip.y - mid.y) * 0.7f + 4.0f * s), kColInk);
    }
}

void Banner(ImDrawList* dl, ImVec2 a, ImVec2 b, float s, float roundTop) {
    const float w = b.x - a.x;
    const float h = b.y - a.y;
    dl->PushClipRect(a, b, true);

    // Teal-cyan sky transitioning into warm pink-magenta sunset horizon and deep plum base,
    // with true alpha-transparent rounded top corners.
    const float horizon = a.y + h * 0.62f;
    {
        const int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(a, ImVec2(b.x, horizon), kColWhite, roundTop, ImDrawFlags_RoundCornersTop);
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, a, ImVec2(a.x, horizon),
                                                      IM_COL32(10, 13, 24, 255), IM_COL32(255, 112, 143, 255));
    }
    dl->AddRectFilledMultiColor(ImVec2(a.x, horizon), b, IM_COL32(255, 112, 143, 255), IM_COL32(255, 112, 143, 255),
                                IM_COL32(58, 16, 62, 255), IM_COL32(58, 16, 62, 255));

    // Retro golden-yellow to warm-orange sun centered behind the logo.
    const ImVec2 sun(a.x + w * 0.50f, a.y + h * 0.45f);
    const float r = h * 0.35f;
    dl->AddCircleFilled(sun, r * 1.12f, IM_COL32(255, 176, 46, 56), 64);
    dl->AddCircleFilled(sun, r, IM_COL32(255, 42, 133, 255), 64);
    dl->PushClipRect(a, ImVec2(b.x, sun.y + r * 0.05f), true);
    dl->AddCircleFilled(sun, r, IM_COL32(255, 176, 46, 255), 64);
    dl->PopClipRect();
    for (int i = 0; i < 4; ++i) {
        const float y = sun.y + r * (0.22f + 0.18f * static_cast<float>(i));
        dl->AddRectFilled(ImVec2(sun.x - r, y), ImVec2(sun.x + r, y + (1.2f + 1.0f * static_cast<float>(i)) * s),
                          IM_COL32(255, 112, 143, 200));
    }

    // Distant & foreground city skyline with subtle glowing window dots.
    struct Tower {
        float x, w, h;
    };
    constexpr Tower kBack[] = { { 0.17f, 0.035f, 0.44f }, { 0.21f, 0.042f, 0.54f }, { 0.26f, 0.032f, 0.38f },
                                { 0.32f, 0.036f, 0.34f }, { 0.65f, 0.036f, 0.42f }, { 0.70f, 0.045f, 0.58f },
                                { 0.76f, 0.038f, 0.48f }, { 0.81f, 0.045f, 0.52f } };
    constexpr Tower kFront[] = { { 0.12f, 0.055f, 0.28f }, { 0.29f, 0.065f, 0.24f }, { 0.58f, 0.055f, 0.30f },
                                 { 0.66f, 0.045f, 0.42f }, { 0.80f, 0.055f, 0.32f }, { 0.86f, 0.05f, 0.24f } };
    for (const Tower& t : kBack) {
        dl->AddRectFilled(ImVec2(a.x + w * t.x, b.y - h * t.h), ImVec2(a.x + w * (t.x + t.w), b.y),
                          IM_COL32(62, 24, 98, 235));
    }
    for (const Tower& t : kFront) {
        const float tx0 = a.x + w * t.x;
        const float tx1 = a.x + w * (t.x + t.w);
        const float ty0 = b.y - h * t.h;
        dl->AddRectFilled(ImVec2(tx0, ty0), ImVec2(tx1, b.y), IM_COL32(30, 12, 56, 255));
        // Subtle tiny lit windows
        for (float wy = ty0 + 5.0f * s; wy < b.y - 6.0f * s; wy += 6.0f * s) {
            for (float wx = tx0 + 3.0f * s; wx < tx1 - 4.0f * s; wx += 5.0f * s) {
                const int hash = static_cast<int>(wx * 13.0f + wy * 7.0f);
                if ((hash % 3) == 0) {
                    const ImU32 wc = (hash & 1) ? IM_COL32(140, 235, 255, 160) : IM_COL32(255, 160, 220, 150);
                    dl->AddRectFilled(ImVec2(wx, wy), ImVec2(wx + 2.0f * s, wy + 2.5f * s), wc);
                }
            }
        }
    }

    // Lush palm tree silhouettes framing both edges.
    Palm(dl, ImVec2(a.x + w * 0.05f, b.y + 4.0f * s), h * 0.94f, 0.06f, s);
    Palm(dl, ImVec2(a.x + w * 0.14f, b.y + 4.0f * s), h * 0.66f, 0.12f, s);
    Palm(dl, ImVec2(a.x + w * 0.95f, b.y + 4.0f * s), h * 0.92f, -0.06f, s);
    Palm(dl, ImVec2(a.x + w * 0.87f, b.y + 4.0f * s), h * 0.64f, -0.10f, s);

    // Bold pink/magenta cursive logo with cyan outer glow and dark inner outline. The wordmark
    // shrinks to fit rather than clipping: the brand is long.
    const char* title = "Leonida Trainer";
    float titleSize = h * 0.52f;
    const float naturalTitleW = TextW(g_script, titleSize, title);
    const float titleRoom = w * 0.94f;
    if (naturalTitleW > titleRoom) {
        titleSize *= titleRoom / naturalTitleW;
    }
    const float tw = TextW(g_script, titleSize, title);
    const ImVec2 tp(a.x + (w - tw) * 0.5f, a.y + h * 0.02f);
    for (int pass = 0; pass < 3; ++pass) {
        const float off = (pass == 0 ? 5.2f : (pass == 1 ? 3.2f : 1.9f)) * s;
        const ImU32 col = pass == 0 ? IM_COL32(41, 194, 255, 80)
                        : pass == 1 ? IM_COL32(110, 214, 255, 165)
                                    : kColInk;
        for (int i = 0; i < 12; ++i) {
            const float ang = static_cast<float>(i) * 0.523599f;
            dl->AddText(g_script, titleSize, ImVec2(tp.x + std::cos(ang) * off, tp.y + std::sin(ang) * off), col, title);
        }
    }
    const int vtx0 = dl->VtxBuffer.Size;
    dl->AddText(g_script, titleSize, tp, kColWhite, title);
    dl->AddText(g_script, titleSize, ImVec2(tp.x + std::max(0.9f, 1.1f * s), tp.y), kColWhite, title);
    dl->AddText(g_script, titleSize, ImVec2(tp.x + std::max(0.4f, 0.5f * s), tp.y + 0.5f * s), kColWhite, title);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtx0, dl->VtxBuffer.Size, tp, ImVec2(tp.x, tp.y + titleSize),
                                                  IM_COL32(255, 150, 196, 255), IM_COL32(255, 42, 133, 255));

    // Centered white "v<version> • SANDBOX" subtitle.
    const float subSize = h * 0.145f;
    const char* sub = "v" LEONIDATRAINER_VERSION_STRING " \xE2\x80\xA2 SANDBOX";
    const float sw = TextW(g_body, subSize, sub);
    const ImVec2 sp(a.x + (w - sw) * 0.5f, b.y - subSize - 10.0f * s);
    for (int i = 0; i < 4; ++i) {
        const float o = 1.4f * s;
        dl->AddText(g_body, subSize, ImVec2(sp.x + ((i & 1) ? o : -o), sp.y + ((i & 2) ? o : -o)), kColInk, sub);
    }
    BoldText(dl, g_body, subSize, sp, kColWhite, sub);

    dl->PopClipRect();
    dl->AddRectFilledMultiColor(ImVec2(a.x, b.y - 2.0f * s), b, kColMagenta, kColCyan, kColCyan, kColMagenta);
}

void TextBox(const char* id, const char* hint, char* buf, size_t size, float x, float w, float s,
             const std::function<void()>& onEnter) {
    ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y));
    ImGui::SetNextItemWidth(w);
    ImGui::PushFont(g_body, 19.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * s, 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, 1.5f * s));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(10, 6, 18, 245));
    ImGui::PushStyleColor(ImGuiCol_Border, kColCyan);
    ImGui::PushStyleColor(ImGuiCol_Text, kColWhite);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, kColSlate);
    if (ImGui::InputTextWithHint(id, hint, buf, size, ImGuiInputTextFlags_EnterReturnsTrue) && onEnter) {
        onEnter();
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
}

} // namespace

void LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    wchar_t winDir[MAX_PATH]{};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    const std::filesystem::path fonts =
        (len > 0 && len < MAX_PATH) ? std::filesystem::path(winDir) / L"Fonts" : std::filesystem::path();
    auto add = [&](const wchar_t* file, bool merge) -> ImFont* {
        std::error_code ec;
        const std::filesystem::path p = fonts / file;
        if (fonts.empty() || !std::filesystem::exists(p, ec)) {
            return nullptr;
        }
        ImFontConfig cfg{};
        cfg.MergeMode = merge;
        return io.Fonts->AddFontFromFileTTF(p.string().c_str(), kFontSize, &cfg);
    };
    g_body = add(L"bahnschrift.ttf", false);
    if (!g_body) g_body = add(L"segoeuib.ttf", false);
    if (!g_body) g_body = add(L"consola.ttf", false);
    if (!g_body) g_body = io.Fonts->AddFontDefault();
    (void)add(L"seguisym.ttf", true);  // glyphs the body font lacks
    g_script = add(L"segoescb.ttf", false);
    if (!g_script) g_script = add(L"segoesc.ttf", false);
    if (!g_script) g_script = g_body;
    io.FontDefault = g_body;
}

void ReleaseFonts() {
    // The atlas is owned by the ImGui context, destroyed right after this.
    g_body = nullptr;
    g_script = nullptr;
}

void SetModuleDir(const std::filesystem::path& dir) {
    g_dir = dir;
}

void Render(bool* open, Config& config) {
    if (open == nullptr || !*open) {
        g_capture = Capture::None;
        Input::ResetMenuState();
        return;
    }
    g_cfg = &config;
    ApplyTheme(config);
    if (!g_body) {
        g_body = ImGui::GetFont();
    }
    if (!g_script) {
        g_script = g_body;
    }


    const ImGuiIO& io = ImGui::GetIO();
    MenuInput nav = Input::PollMenu(std::clamp(io.DeltaTime, 0.001f, 0.1f), io.WantTextInput);
    if (g_capture != Capture::None) {
        if (nav.back) {
            g_capture = Capture::None;
            Notice("Key capture cancelled");
        } else {
            PollCapture(config);
        }
        nav = {};  // the next key press belongs to the binding being captured
    }
    if (nav.search) {
        g_searchOpen = !g_searchOpen;
        g_searchFocus = g_searchOpen;
        g_search[0] = '\0';
        g_searchSel = 0;
        g_searchScroll = 0;
        nav = {};
    }
    if (nav.tab != 0 && g_page != kMain && !g_searchOpen) {
        g_page = (g_page + nav.tab + kPageCount) % kPageCount;
    }
    bool back = nav.back;
    if (back && g_searchOpen) {  // Back closes the search first, then works as usual
        g_searchOpen = false;
        back = false;
    }
    int adjustX = nav.adjustX;

    const SandboxSnapshot snap = MenuBridge::GetSnapshot();
    const rage::RuntimeStatus rt = MenuBridge::GetRuntimeStatus();
    // An attach failure is exactly the case where the report matters, and the user may never open
    // Settings: write it once, without asking.
    if (rt.state == rage::RuntimeStatus::State::Failed) {
        static bool wrote = false;
        if (!wrote) {
            wrote = true;
            std::string path;
            std::string error;
            if (probe::Write(path, error)) {
                Notice("Build not supported yet - probe report saved to " + path);
            }
        }
    }
    SandboxToggles toggles = MenuBridge::GetToggles();
    const SandboxToggles before = toggles;
    const int pageAtStart = g_page;
    std::vector<RowDef> rows = g_searchOpen ? BuildSearchRows(toggles, snap) : BuildRows(toggles, snap);

    const int rowCount = static_cast<int>(rows.size());
    int& sel = g_searchOpen ? g_searchSel : (g_page == kMain) ? g_mainSel : g_sel[g_page];
    if (rowCount > 0) {
        if (nav.navY != 0) {
            sel = (sel + nav.navY + rowCount) % rowCount;
        }
        sel = std::clamp(sel, 0, rowCount - 1);
    } else {
        sel = 0;
    }

    // Left/Right (Numpad 4/6) on a row that is not a slider/stepper cycles the top-level categories.
    int cycleDir = 0;
    if (g_page != kMain && !g_searchOpen && adjustX != 0 && rowCount > 0 &&
        LeftRightCyclesTabs(rows[static_cast<size_t>(sel)].numeric, rows[static_cast<size_t>(sel)].slider >= 0.0f)) {
        cycleDir = adjustX;
        adjustX = 0;
    }

    // Long pages show a window of rows that follows the selection.
    const int visibleRows = std::min(rowCount, std::clamp(config.visibleRows, kRowsMin, kRowsMax));
    int& firstRow = g_searchOpen ? g_searchScroll : g_scroll[g_page + 1];
    if (sel < firstRow) {
        firstRow = sel;
    }
    if (sel >= firstRow + visibleRows) {
        firstRow = sel - visibleRows + 1;
    }
    firstRow = std::clamp(firstRow, 0, std::max(0, rowCount - visibleRows));

    const float displayW = io.DisplaySize.x > 0.0f ? io.DisplaySize.x : 1920.0f;
    const float displayH = io.DisplaySize.y > 0.0f ? io.DisplaySize.y : 1080.0f;
    const float s = std::max(0.5f, (displayH / 1080.0f) * config.menuScale);
    if (config.backdrop) {
        Backdrop(io.DisplaySize, s, kColMagenta, kColCyan);
    }
    const float panelW = std::min(displayW - 64.0f * s, 390.0f * s);
    const float padX = std::round(18.0f * s);
    const float bannerH = config.showBanner ? std::round(panelW * 0.36f) : 0.0f;
    const float indexH = std::round(36.0f * s);
    const float rowH = std::round(40.0f * s);
    const float labelSize = 20.5f * s;
    const float pillSize = 15.0f * s;
    const float pillMinW = std::round(92.0f * s);
    const float smallSize = 15.5f * s;
    const float panelRound = 10.0f * s;

    const float unit = displayH / 1080.0f;  // offsets are pixels at 1080p
    const float margin = std::round(28.0f * s);
    float px = (config.position % 2 == 0) ? margin : displayW - panelW - margin;
    float py = (config.position < 2) ? margin : (displayH - g_lastPanelH) * 0.5f;
    px = std::clamp(px + static_cast<float>(config.offsetX) * unit, 0.0f, std::max(0.0f, displayW - panelW));
    py = std::clamp(py + static_cast<float>(config.offsetY) * unit, 0.0f, std::max(0.0f, displayH - 120.0f * s));
    ImGui::SetNextWindowPos(ImVec2(std::round(px), std::round(py)), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelW, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground;

    char counter[24]{};
    std::snprintf(counter, sizeof(counter), "[%d/%d]", rowCount > 0 ? sel + 1 : 0, rowCount);
    ImVec2 panelTop(std::round(px), std::round(py));
    float panelBottom = panelTop.y;

    if (ImGui::Begin("##Leonida Trainer", nullptr, kFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float w = panelW;
        const ImVec2 top = ImGui::GetCursorScreenPos();
        panelTop = top;
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            back = true;
        }

        // The body's height is known only at the end, so its background goes on a lower channel.
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);

        if (config.showBanner) {
            Banner(dl, top, ImVec2(top.x + w, top.y + bannerH), s, panelRound);
            ImGui::Dummy(ImVec2(w, bannerH));
        }

        // Sub-header index bar: [i/n] on the left; sub-page name on the right when drilled in.
        const ImVec2 ib = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(ib, ImVec2(ib.x + w, ib.y + indexH), kColIndexBar,
                          config.showBanner ? 0.0f : panelRound,
                          config.showBanner ? ImDrawFlags_None : ImDrawFlags_RoundCornersTop);
        dl->AddText(g_body, 19.0f * s, ImVec2(ib.x + padX, ib.y + (indexH - 19.0f * s) * 0.5f), kColLavender, counter);
        if (g_page != kMain || g_searchOpen) {
            const char* crumb = g_searchOpen ? "QUICK SEARCH" : kPageNames[g_page];
            const float cw = TextW(g_body, smallSize, crumb);
            BoldText(dl, g_body, smallSize, ImVec2(ib.x + w - padX - cw, ib.y + (indexH - smallSize) * 0.5f),
                     kColMagenta, crumb);
        }
        ImGui::Dummy(ImVec2(w, indexH));
        if (g_searchOpen) {
            ImGui::Dummy(ImVec2(w, 8.0f * s));
            if (g_searchFocus) {
                ImGui::SetKeyboardFocusHere();
                g_searchFocus = false;
            }
            const std::string typed(g_search);
            TextBox("##search", "Search (F3 / Y closes)", g_search, sizeof(g_search), top.x + padX, w - padX * 2.0f, s,
                    nullptr);
            if (typed != g_search) {
                g_searchSel = 0;
                g_searchScroll = 0;
            }
            ImGui::Dummy(ImVec2(w, 8.0f * s));
        }

        RowInput act{ nav.select, adjustX, nav.adjustAccel, nav.resetOrDelete };
        const bool mouseMoved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;

        const float listTop = ImGui::GetCursorScreenPos().y;
        for (int i = firstRow; i < firstRow + visibleRows; ++i) {
            const RowDef& rd = rows[static_cast<size_t>(i)];
            if (rd.dashedBefore) {
                DashedLine(dl, top.x + padX, top.x + w - padX, ImGui::GetCursorScreenPos().y + 8.0f * s, kColDash, s);
                ImGui::Dummy(ImVec2(w, 16.0f * s));
            }
            const ImVec2 rMin = ImGui::GetCursorScreenPos();
            const ImVec2 rMax(rMin.x + w, rMin.y + rowH);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##row", ImVec2(w, rowH));
            const bool hovered = ImGui::IsItemHovered();
            const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            ImGui::PopID();

            const float trackW = std::round(136.0f * s);
            const ImVec2 trackMin(rMax.x - padX - trackW, rMax.y - std::round(6.0f * s));
            const ImVec2 trackMax(rMax.x - padX, trackMin.y + std::max(2.0f, 3.0f * s));
            const bool onTrack = rd.slider >= 0.0f && hovered && io.MousePos.x >= trackMin.x &&
                                 io.MousePos.x <= trackMax.x && io.MousePos.y >= trackMin.y - 10.0f * s;

            if (hovered && ImGui::IsMousePosValid()) {
                if (mouseMoved) {
                    sel = i;
                }
                if (rd.numeric && io.MouseWheel != 0.0f) {
                    sel = i;
                    act = { false, io.MouseWheel > 0.0f ? 1 : -1, 1.0f, false };
                } else if (io.MouseWheel != 0.0f && rowCount > 0) {
                    // rowCount is checked: clamp(v, 0, -1) would be undefined for an empty page.
                    sel = std::clamp(sel + (io.MouseWheel < 0.0f ? 1 : -1), 0, rowCount - 1);
                }
            }
            if (clicked && onTrack) {
                // The click becomes the adjust steps between the current value and the target.
                sel = i;
                const float target = std::clamp((io.MousePos.x - trackMin.x) / trackW, 0.0f, 1.0f);
                const int steps = static_cast<int>(std::lround((target - rd.slider) * 96.0f));
                if (steps != 0) {
                    act = { false, steps > 0 ? 1 : -1, static_cast<float>(std::abs(steps)), false };
                }
            } else if (clicked) {
                sel = i;
                act.select = true;
            }

            const bool isSel = sel == i;
            const float cardRound = 7.0f * s;
            const ImVec2 cMin(rMin.x + 6.0f * s, rMin.y + 2.0f * s);
            const ImVec2 cMax(rMax.x - 6.0f * s, rMax.y - 2.0f * s);
            if (isSel) {
                for (int g = 2; g >= 1; --g) {  // magenta halo so the selection glows through the glass
                    const float e = static_cast<float>(g) * 2.0f * s;
                    dl->AddRectFilled(ImVec2(cMin.x - e, cMin.y - e), ImVec2(cMax.x + e, cMax.y + e),
                                      (kColMagenta & 0x00FFFFFFu) | (static_cast<ImU32>(20) << IM_COL32_A_SHIFT),
                                      cardRound + e);
                }
                GlassRect(dl, cMin, cMax, cardRound,
                          (kColSelectL & 0x00FFFFFFu) | (static_cast<ImU32>(236) << IM_COL32_A_SHIFT),
                          (kColSelectR & 0x00FFFFFFu) | (static_cast<ImU32>(206) << IM_COL32_A_SHIFT),
                          IM_COL32(255, 255, 255, 120), s);
            } else {
                GlassRect(dl, cMin, cMax, cardRound, IM_COL32(255, 255, 255, hovered ? 30 : 16),
                          IM_COL32(255, 255, 255, hovered ? 14 : 7),
                          IM_COL32(255, 255, 255, hovered ? 48 : 26), s);
            }
            const float midY = rMin.y + rowH * 0.5f - (rd.slider >= 0.0f ? 3.0f * s : 0.0f);
            float rightW = 0.0f;
            switch (rd.badge) {
                case Badge::On:
                    rightW = Pill(dl, rMax.x - padX, midY, pillSize, "[ ENABLED ]", kColGreen, 0, kColGreenText, s,
                                  kColGreen, pillMinW);
                    break;
                case Badge::Off:
                    rightW = Pill(dl, rMax.x - padX, midY, pillSize, "[ DISABLED ]", IM_COL32(10, 13, 24, 210),
                                  IM_COL32(130, 128, 145, 220), isSel ? kColWhite : kColSlate, s, 0, pillMinW);
                    break;
                case Badge::Action:
                    rightW = Pill(dl, rMax.x - padX, midY, pillSize, rd.value.c_str(), 0, isSel ? kColWhite : kColCyan,
                                  isSel ? kColWhite : kColCyan, s);
                    break;
                case Badge::Chevron:
                    Chevron(dl, rMax.x - padX, midY, 13.0f * s, kColWhite, std::max(1.8f, 2.4f * s));
                    rightW = 14.0f * s;
                    break;
                case Badge::None: {
                    // "< value >": a stepper value as long as a screen filter still has to leave room for
                    // the label, so it is capped at a little over half the row and ellipsized.
                    const float vs = 19.0f * s;
                    const std::string value = EllipsizeText(g_body, vs, rd.value, std::max(70.0f * s, w * 0.56f));
                    rightW = TextW(g_body, vs, value.c_str());
                    BoldText(dl, g_body, vs, ImVec2(rMax.x - padX - rightW, midY - vs * 0.5f),
                             isSel ? kColWhite : kColCyan, value.c_str());
                    break;
                }
            }
            if (rd.slider >= 0.0f) {
                dl->AddRectFilled(trackMin, trackMax, IM_COL32(255, 255, 255, 40));
                dl->AddRectFilled(trackMin, ImVec2(trackMin.x + trackW * rd.slider, trackMax.y),
                                  isSel ? kColWhite : kColCyan);
            }
            const float maxLabelW = std::max(40.0f, w - padX * 2.0f - rightW - 14.0f * s);
            const std::string label = EllipsizeText(g_body, labelSize, rd.label, maxLabelW);
            BoldText(dl, g_body, labelSize, ImVec2(rMin.x + padX, midY - labelSize * 0.5f), kColWhite, label.c_str());
        }

        if (rowCount > visibleRows) {  // scroll thumb along the right edge
            const float listBottom = ImGui::GetCursorScreenPos().y;
            const float trackX = top.x + w - std::max(3.0f, 4.0f * s);
            const float h = listBottom - listTop;
            const float thumbH = std::max(14.0f * s, h * static_cast<float>(visibleRows) / static_cast<float>(rowCount));
            const float thumbY = listTop + (h - thumbH) * static_cast<float>(firstRow) /
                                               static_cast<float>(rowCount - visibleRows);
            dl->AddRectFilled(ImVec2(trackX, listTop), ImVec2(trackX + 2.0f * s, listBottom), IM_COL32(255, 255, 255, 25));
            dl->AddRectFilled(ImVec2(trackX, thumbY), ImVec2(trackX + 2.0f * s, thumbY + thumbH), kColCyan);
        }

        if (g_searchOpen) {
            // The search box sits above the results.
        } else if (g_page == kVehicle) {
            ImGui::Dummy(ImVec2(w, 10.0f * s));
            TextBox("##model", "Vehicle model name (Enter spawns)", g_modelName, sizeof(g_modelName), top.x + padX,
                    w - padX * 2.0f, s, [] { Send(SandboxCmd::SpawnVehicle, 0, 0, g_modelName); });
        } else if (g_page == kTeleport) {
            ImGui::Dummy(ImVec2(w, 10.0f * s));
            TextBox("##location", "Location name (blank = Location N)", g_locationName, sizeof(g_locationName),
                    top.x + padX, w - padX * 2.0f, s, [] {
                        if (MenuBridge::SaveCurrentLocation(g_locationName)) {
                            g_locationName[0] = '\0';
                        }
                    });
        }

        if (rowCount > 0 && rows[static_cast<size_t>(sel)].act) {
            rows[static_cast<size_t>(sel)].act(act);
        }

        // Description and live status: shown on sub-pages or while a live toast notice is active.
        const bool noticeLive = !g_notice.empty() && ImGui::GetTime() < g_noticeUntil;
        if (g_page != kMain || g_searchOpen || noticeLive) {
            ImGui::Dummy(ImVec2(w, 8.0f * s));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            DashedLine(dl, p.x + padX, p.x + w - padX, p.y, kColDash, s);
            const float innerW = w - padX * 2.0f;
            const char* desc = rowCount > 0 ? rows[static_cast<size_t>(sel)].desc.c_str() : "";
            const bool attached = rt.state == rage::RuntimeStatus::State::Attached;
            const std::string status = noticeLive ? g_notice
                                                  : (attached ? snap.status : ("Native bridge: " + rt.statusText));
            float y = p.y + 8.0f * s;
            if (g_page != kMain || g_searchOpen) {
                const float dh = g_body->CalcTextSizeA(smallSize, FLT_MAX, innerW, desc).y;
                dl->AddText(g_body, smallSize, ImVec2(p.x + padX, y), kColLavender, desc, nullptr, innerW);
                y += dh + 5.0f * s;
            }
            const float sh = g_body->CalcTextSizeA(smallSize, FLT_MAX, innerW, status.c_str()).y;
            dl->AddText(g_body, smallSize, ImVec2(p.x + padX, y), (attached || noticeLive) ? kColCyan : kColMagenta,
                        status.c_str(), nullptr, innerW);
            ImGui::Dummy(ImVec2(w, (y - p.y) + sh + 10.0f * s));
        } else {
            ImGui::Dummy(ImVec2(w, 8.0f * s));
        }
        const float bodyBottom = ImGui::GetCursorScreenPos().y;
        panelBottom = bodyBottom;

        dl->ChannelsSetCurrent(0);
        // Soft drop shadow, then the smoked-glass body: dark panel, white sheen at the top edge and a
        // hairline border that reads as glass over the world behind the overlay.
        for (int i = 3; i >= 1; --i) {
            const float e = static_cast<float>(i) * 4.0f * s;
            dl->AddRectFilled(ImVec2(top.x - e, top.y + bannerH), ImVec2(top.x + w + e, bodyBottom + e),
                              IM_COL32(4, 2, 8, 20), panelRound + e, ImDrawFlags_RoundCornersBottom);
        }
        dl->AddRectFilled(ImVec2(top.x, top.y + bannerH), ImVec2(top.x + w, bodyBottom), kColPanel, panelRound,
                          ImDrawFlags_RoundCornersBottom);
        const float sheenH = std::min(72.0f * s, std::max(0.0f, bodyBottom - (top.y + bannerH)));
        if (sheenH > 0.0f) {
            const int v0 = dl->VtxBuffer.Size;
            dl->AddRectFilled(ImVec2(top.x, top.y + bannerH), ImVec2(top.x + w, top.y + bannerH + sheenH), kColWhite);
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size,
                                                          ImVec2(top.x, top.y + bannerH),
                                                          ImVec2(top.x, top.y + bannerH + sheenH),
                                                          IM_COL32(255, 255, 255, 26), IM_COL32(255, 255, 255, 0));
        }
        dl->ChannelsMerge();
        dl->AddRect(top, ImVec2(top.x + w, bodyBottom), IM_COL32(255, 255, 255, 38), panelRound,
                    ImDrawFlags_RoundCornersAll, std::max(1.0f, 1.0f * s));

        g_lastPanelH = bodyBottom - top.y;
    }
    ImGui::End();

    // Footer bar below the panel: the key legend (Show Footer Key Hints) over the credit line, which always shows.
    {
        const bool hints = config.showFooter;
        std::string closeHint = WideToAscii(FriendlyKeyName(config.controls.keyToggleMenu));
        if (config.controls.padChordMod != 0 && config.controls.padToggleMenu != 0) {
            closeHint += " / " + WideToAscii(FriendlyPadName(config.controls.padChordMod)) + "+" +
                         WideToAscii(FriendlyPadName(config.controls.padToggleMenu));
        }
        // Two legend lines so the bar keeps the panel's width; each line still shrinks if a long key name needs it.
        const std::string legend = "] Navigate | [ENTER] Select";
        const std::string legend2 = "[ESC / BACKSPACE] Back | [" + closeHint + "] Close";
        const float footFontSize = 16.0f * s;
        const float footPadX = 16.0f * s;
        const float footPadY = 8.0f * s;
        const float lineGap = 2.0f * s;
        const float counterW = TextW(g_body, footFontSize, counter);
        const float arrowsW = footFontSize * (0.42f * 2.0f + 0.12f) + 2.0f * s;
        const float naturalLegendW =
            TextW(g_body, footFontSize, "[") + arrowsW + TextW(g_body, footFontSize, legend.c_str());
        const float naturalLegend2W = TextW(g_body, footFontSize, legend2.c_str());
        const float creditSize = 12.0f * s;
        const float creditGap = 3.0f * s;
        const float desiredW = std::max(panelW, TextW(g_body, creditSize, lt::kBanner) + footPadX * 2.0f);
        const float footW = std::min(displayW - margin * 2.0f, desiredW);
        const float footH =
            (hints ? footFontSize * 2.0f + lineGap + creditGap : 0.0f) + creditSize + footPadY * 2.0f;
        const float footX = (config.position % 2 == 0)
                                ? panelTop.x
                                : std::max(margin, panelTop.x + panelW - footW);
        const float footY = std::min(displayH - footH - 8.0f * s, panelBottom + 8.0f * s);
        const float maxLegendW = std::max(40.0f, footW - footPadX * 2.0f - counterW - 14.0f * s);
        const float legendSize = std::min(footFontSize, footFontSize * maxLegendW / std::max(1.0f, naturalLegendW));
        const float maxLegend2W = std::max(40.0f, footW - footPadX * 2.0f);
        const float legend2Size =
            std::min(footFontSize, footFontSize * maxLegend2W / std::max(1.0f, naturalLegend2W));

        ImGui::SetNextWindowPos(ImVec2(std::round(footX), std::round(footY)), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(std::round(footW), std::round(footH)), ImGuiCond_Always);
        constexpr ImGuiWindowFlags kFooterFlags = kFlags | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##Leonida TrainerFooter", nullptr, kFooterFlags)) {
            ImDrawList* fdl = ImGui::GetWindowDrawList();
            const ImVec2 f = ImGui::GetCursorScreenPos();
            GlassRect(fdl, f, ImVec2(f.x + footW, f.y + footH), 9.0f * s, kColFooter, kColFooter,
                      IM_COL32(255, 255, 255, 34), s);
            if (hints) {
                float lx = f.x + footPadX;
                const float ly = f.y + footPadY + (footFontSize - legendSize) * 0.5f;
                fdl->AddText(g_body, legendSize, ImVec2(lx, ly), kColLavender, "[");
                lx += TextW(g_body, legendSize, "[") + 1.0f * s;
                lx += UpDownArrows(fdl, ImVec2(lx, ly), legendSize, kColLavender) + 1.0f * s;
                fdl->AddText(g_body, legendSize, ImVec2(lx, ly), kColLavender, legend.c_str());
                const float ly2 = f.y + footPadY + footFontSize + lineGap + (footFontSize - legend2Size) * 0.5f;
                fdl->AddText(g_body, legend2Size, ImVec2(f.x + footPadX, ly2), kColLavender, legend2.c_str());
                fdl->AddText(g_body, footFontSize, ImVec2(f.x + footW - footPadX - counterW, f.y + footPadY),
                             kColLavender, counter);
            }
            fdl->AddText(g_body, creditSize,
                         ImVec2(f.x + footPadX, f.y + footH - footPadY - creditSize), kColSlate, lt::kBanner);
            ImGui::Dummy(ImVec2(footW, footH));
        }
        ImGui::End();
    }
    ImGui::PopStyleVar(4);

    bool close = false;
    if (cycleDir != 0 && !back) {
        g_page = (g_page + cycleDir + kPageCount) % kPageCount;
    }
    if (back) {
        if (pageAtStart != kMain) {
            g_page = kMain;  // drill back up
        } else {
            close = true;
        }
    }
    if (g_page == kSettings || pageAtStart == kSettings || g_searchOpen) {
        ApplyConfigEffects(config);  // key, pad combo and limit edits take effect immediately
    }
    toggles.sprintMax = config.sprintMax;
    toggles.noclipSpeed = config.noclipSpeed;
    if (std::memcmp(&toggles, &before, sizeof(toggles)) != 0) {
        MenuBridge::SetToggles(toggles);
    }
    if (close) {
        *open = false;
        Input::ResetMenuState();
    }
}

} // namespace vc::Menu
