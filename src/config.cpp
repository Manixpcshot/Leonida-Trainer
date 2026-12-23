// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <string>

namespace vc {

namespace {

constexpr char kDefaultIni[] =
    "; Leonida Trainer configuration. Edits are hot-reloaded while the game runs; the in-game Settings tab writes it too.\n"
    "; Key names: A-Z, 0-9, F1-F24, Space, Shift, Ctrl, Alt, Tab, Insert, Plus, Minus,\n"
    ";            LBracket, RBracket, Up, Down, Left, Right, or hex (0x41).\n"
    "\n"
    "[hud]\n"
    "menu_scale=1.20     ; 0.80 - 1.50\n"
    "opacity=94          ; background opacity %, 40 - 100\n"
    "visible_rows=11     ; 7 - 15\n"
    "position=0          ; 0 top-left, 1 top-right, 2 centre-left, 3 centre-right\n"
    "offset_x=0\n"
    "offset_y=0\n"
    "show_banner=1\n"
    "show_footer=1\n"
    "backdrop=1          ; neon backdrop behind the overlay\n"
    "\n"
    "[theme]\n"
    "preset=0            ; 0 Leonida Trainer, 1 Sunset Drive, 2 Midnight Cyan, 3 Monochrome Carbon, 4 Custom\n"
    "primary=255,42,133\n"
    "secondary=41,194,255\n"
    "\n"
    "[controls]\n"
    "key_toggle_menu=0x76 ; F7 (Alt held = ignored, so Alt+F4 always works)\n"
    "key_noclip=0x4E      ; N, held with key_noclip_mods\n"
    "key_noclip_mods=3    ; exact modifiers: 1 Ctrl + 2 Shift + 4 Alt (3 = Ctrl+Shift)\n"
    "pad_chord_mod=0x0200   ; held button (RB / R1)\n"
    "pad_toggle_menu=0x4000 ; pressed with it (X / Square)\n"
    "\n"
    "[startup]\n"
    "start_menu_open=0\n"
    "god_mode=0\n"
    "spawn_inside=1\n"
    "despawn_previous=1\n"
    "\n"
    "[gameplay]\n"
    "noclip_speed=1.00   ; 0.5 - 5.0\n"
    "sprint_max=4.00     ; 1.5 - 4.0\n";

void ReadFloat(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, float& out, float lo, float hi) {
    const std::wstring s = ReadIniString(ini, sec, key);
    wchar_t* end = nullptr;
    const float v = std::wcstof(s.c_str(), &end);
    if (!s.empty() && end != s.c_str() && !std::isnan(v)) {
        out = std::clamp(v, lo, hi);
    }
}

void ReadHexOrKey(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, uint32_t& out) {
    const std::wstring s = ReadIniString(ini, sec, key);
    if (s.empty()) {
        return;
    }
    if (const uint32_t vk = ParseKey(s); vk != 0) {
        out = vk;
        return;
    }
    wchar_t* end = nullptr;
    const unsigned long v = std::wcstoul(s.c_str(), &end, 0);
    if (end != s.c_str() && v > 0 && v <= 0xFFFFu) {
        out = static_cast<uint32_t>(v);
    }
}

void ReadPadCode(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, uint32_t& out) {
    const std::wstring s = ReadIniString(ini, sec, key);
    if (s.empty()) {
        return;
    }
    wchar_t* end = nullptr;
    const unsigned long v = std::wcstoul(s.c_str(), &end, 0);
    if (end != s.c_str() && v <= 0xFFFFu) {  // 0 is the "Disabled" combo
        out = static_cast<uint32_t>(v);
    }
}

void ReadInt(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, int& out, int lo, int hi) {
    const std::wstring s = ReadIniString(ini, sec, key);
    wchar_t* end = nullptr;
    const long v = std::wcstol(s.c_str(), &end, 10);
    if (!s.empty() && end != s.c_str()) {
        out = std::clamp(static_cast<int>(std::clamp<long>(v, lo, hi)), lo, hi);
    }
}

void ReadBool(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, bool& out) {
    const std::wstring s = ReadIniString(ini, sec, key);
    if (s == L"1" || _wcsicmp(s.c_str(), L"true") == 0 || _wcsicmp(s.c_str(), L"on") == 0) {
        out = true;
    } else if (s == L"0" || _wcsicmp(s.c_str(), L"false") == 0 || _wcsicmp(s.c_str(), L"off") == 0) {
        out = false;
    }
}

// "r,g,b" with each channel 0-255; anything malformed keeps the current colour.
void ReadRgb(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, uint8_t (&out)[3]) {
    const std::wstring s = ReadIniString(ini, sec, key);
    const wchar_t* p = s.c_str();
    uint8_t v[3]{};
    for (int i = 0; i < 3; ++i) {
        wchar_t* end = nullptr;
        const long n = std::wcstol(p, &end, 10);
        if (end == p || n < 0 || n > 255) {
            return;
        }
        v[i] = static_cast<uint8_t>(n);
        p = end;
        if (i < 2) {
            if (*p != L',') {
                return;
            }
            ++p;
        }
    }
    std::copy(std::begin(v), std::end(v), out);
}

struct NamedKey {
    const wchar_t* name;
    uint32_t vk;
};
constexpr NamedKey kNamedKeys[] = {
    { L"Space", VK_SPACE }, { L"Shift", VK_SHIFT }, { L"Ctrl", VK_CONTROL }, { L"Control", VK_CONTROL },
    { L"Alt", VK_MENU }, { L"Tab", VK_TAB }, { L"Insert", VK_INSERT }, { L"Ins", VK_INSERT },
    { L"Plus", VK_OEM_PLUS }, { L"Minus", VK_OEM_MINUS }, { L"LBracket", VK_OEM_4 }, { L"RBracket", VK_OEM_6 },
    { L"Up", VK_UP }, { L"Down", VK_DOWN }, { L"Left", VK_LEFT }, { L"Right", VK_RIGHT },
};

} // namespace

std::wstring ReadIniString(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key) {
    wchar_t buf[1024]{};
    GetPrivateProfileStringW(section, key, L"", buf, static_cast<DWORD>(std::size(buf)), iniPath.c_str());
    std::wstring s(buf);
    // GetPrivateProfileString keeps trailing "; comment" text: strip it and whitespace.
    if (const size_t semi = s.find(L';'); semi != std::wstring::npos) {
        s.resize(semi);
    }
    while (!s.empty() && std::iswspace(s.back())) {
        s.pop_back();
    }
    return s;
}

std::filesystem::path GetModuleDirectory(HMODULE hModule) {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(hModule, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path GetIniPath(const std::filesystem::path& moduleDir) {
    return moduleDir / L"LeonidaTrainer.ini";
}

uint32_t ParseKey(std::wstring_view name) {
    if (name.empty()) {
        return 0;
    }
    if (name.size() == 1) {
        const wchar_t c = static_cast<wchar_t>(std::towupper(name[0]));
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) {
            return c;
        }
        switch (c) {
            case L'+': return VK_OEM_PLUS;
            case L'-': return VK_OEM_MINUS;
            case L'[': return VK_OEM_4;
            case L']': return VK_OEM_6;
            default: return 0;
        }
    }
    const std::wstring s(name);
    if ((s[0] == L'F' || s[0] == L'f') && std::iswdigit(s[1])) {
        const int n = _wtoi(s.c_str() + 1);
        return (n >= 1 && n <= 24) ? static_cast<uint32_t>(VK_F1 + n - 1) : 0;
    }
    if (s.size() > 2 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
        const unsigned long v = std::wcstoul(s.c_str() + 2, nullptr, 16);
        return (v > 0 && v < 0xFF) ? static_cast<uint32_t>(v) : 0;
    }
    for (const NamedKey& n : kNamedKeys) {
        if (_wcsicmp(s.c_str(), n.name) == 0) {
            return n.vk;
        }
    }
    return 0;
}

std::wstring KeyName(uint32_t vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    }
    for (const NamedKey& n : kNamedKeys) {  // first entry per code is the canonical name
        if (n.vk == vk) {
            return n.name;
        }
    }
    wchar_t hex[8]{};
    swprintf_s(hex, L"0x%02X", vk & 0xFF);
    return hex;
}

std::wstring FriendlyKeyName(uint32_t vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return L"Num " + std::to_wstring(vk - VK_NUMPAD0);
    }
    switch (vk) {
        case VK_SPACE: return L"Space";
        case VK_LSHIFT: return L"LShift";
        case VK_RSHIFT: return L"RShift";
        case VK_SHIFT: return L"Shift";
        case VK_LCONTROL: return L"Left Ctrl";
        case VK_RCONTROL: return L"Right Ctrl";
        case VK_CONTROL: return L"Ctrl";
        case VK_LMENU: return L"LAlt";
        case VK_RMENU: return L"RAlt";
        case VK_MENU: return L"Alt";
        case VK_TAB: return L"Tab";
        case VK_RETURN: return L"Enter";
        case VK_BACK: return L"Backspace";
        case VK_DELETE: return L"Delete";
        case VK_INSERT: return L"Insert";
        case VK_ESCAPE: return L"Esc";
        case VK_CAPITAL: return L"Caps Lock";
        case VK_UP: return L"Up";
        case VK_DOWN: return L"Down";
        case VK_LEFT: return L"Left";
        case VK_RIGHT: return L"Right";
        case VK_HOME: return L"Home";
        case VK_END: return L"End";
        case VK_PRIOR: return L"Page Up";
        case VK_NEXT: return L"Page Down";
        case VK_OEM_PLUS: return L"+";
        case VK_OEM_MINUS: return L"-";
        case VK_OEM_4: return L"[";
        case VK_OEM_6: return L"]";
        case VK_OEM_3: return L"~";
        case 0: return L"Unbound";
        default: break;
    }
    wchar_t hex[8]{};
    swprintf_s(hex, L"0x%02X", vk & 0xFFu);
    return hex;
}

std::wstring FriendlyPadName(uint32_t code) {
    switch (code) {
        case 0x0001u: return L"D-Up";
        case 0x0002u: return L"D-Down";
        case 0x0004u: return L"D-Left";
        case 0x0008u: return L"D-Right";
        case 0x0010u: return L"Start";
        case 0x0020u: return L"Back";
        case 0x0040u: return L"LS";
        case 0x0080u: return L"RS";
        case 0x0100u: return L"LB";
        case 0x0200u: return L"RB";
        case 0x1000u: return L"A";
        case 0x2000u: return L"B";
        case 0x4000u: return L"X";
        case 0x8000u: return L"Y";
        case 0: return L"Unbound";
        default: break;
    }
    wchar_t hex[10]{};
    swprintf_s(hex, L"0x%04X", code & 0xFFFFu);
    return hex;
}

int PadComboIndex(const ControlsConfig& c) {
    for (size_t i = 0; i < std::size(kPadCombos); ++i) {
        if (kPadCombos[i].mod == c.padChordMod && kPadCombos[i].key == c.padToggleMenu) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void ApplyPadCombo(ControlsConfig& c, int index) {
    if (index >= 0 && index < static_cast<int>(std::size(kPadCombos))) {
        c.padChordMod = kPadCombos[index].mod;
        c.padToggleMenu = kPadCombos[index].key;
    }
}

void ApplyThemePreset(ThemeConfig& t, int preset) {
    t.preset = std::clamp(preset, 0, kThemeCustom);
    if (t.preset != kThemeCustom) {  // Custom keeps whatever colours are there
        std::copy(std::begin(kThemePresets[t.preset].primary), std::end(kThemePresets[t.preset].primary), t.primary);
        std::copy(std::begin(kThemePresets[t.preset].secondary), std::end(kThemePresets[t.preset].secondary),
                  t.secondary);
    }
}

Config LoadOrCreateConfig(const std::filesystem::path& moduleDir) {
    const std::filesystem::path iniPath = GetIniPath(moduleDir);
    std::error_code ec;
    if (!std::filesystem::exists(iniPath, ec)) {
        std::ofstream(iniPath, std::ios::binary) << kDefaultIni;
    }

    Config c{};
    const std::wstring ini = iniPath.wstring();
    // Same range the Settings row enforces: the overlay layout is only checked between these two.
    ReadFloat(ini, L"hud", L"menu_scale", c.menuScale, kScaleMin, kScaleMax);
    ReadInt(ini, L"hud", L"opacity", c.opacityPct, kOpacityMin, kOpacityMax);
    ReadInt(ini, L"hud", L"visible_rows", c.visibleRows, kRowsMin, kRowsMax);
    ReadInt(ini, L"hud", L"position", c.position, 0, 3);
    ReadInt(ini, L"hud", L"offset_x", c.offsetX, -kOffsetMax, kOffsetMax);
    ReadInt(ini, L"hud", L"offset_y", c.offsetY, -kOffsetMax, kOffsetMax);
    ReadBool(ini, L"hud", L"show_banner", c.showBanner);
    ReadBool(ini, L"hud", L"show_footer", c.showFooter);
    ReadBool(ini, L"hud", L"backdrop", c.backdrop);
    ReadInt(ini, L"theme", L"preset", c.theme.preset, 0, kThemeCustom);
    ReadRgb(ini, L"theme", L"primary", c.theme.primary);
    ReadRgb(ini, L"theme", L"secondary", c.theme.secondary);
    ReadHexOrKey(ini, L"controls", L"key_toggle_menu", c.controls.keyToggleMenu);
    ReadHexOrKey(ini, L"controls", L"key_noclip", c.controls.keyNoclip);
    ReadInt(ini, L"controls", L"key_noclip_mods", c.controls.noclipMods, 0, 7);
    ReadPadCode(ini, L"controls", L"pad_chord_mod", c.controls.padChordMod);
    ReadPadCode(ini, L"controls", L"pad_toggle_menu", c.controls.padToggleMenu);
    ReadBool(ini, L"startup", L"start_menu_open", c.startOpen);
    ReadBool(ini, L"startup", L"god_mode", c.startGodMode);
    ReadBool(ini, L"startup", L"spawn_inside", c.spawnInside);
    ReadBool(ini, L"startup", L"despawn_previous", c.despawnPrevious);
    ReadFloat(ini, L"gameplay", L"noclip_speed", c.noclipSpeed, kNoclipSpeedLo, kNoclipSpeedHi);
    ReadFloat(ini, L"gameplay", L"sprint_max", c.sprintMax, kSprintMaxLo, kSprintMaxHi);
    return c;
}

namespace {

void EnsureIni(const std::filesystem::path& iniPath) {
    std::error_code ec;
    if (!std::filesystem::exists(iniPath, ec)) {
        std::ofstream(iniPath, std::ios::binary) << kDefaultIni;
    }
}

bool WriteKey(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, const std::wstring& value) {
    return WritePrivateProfileStringW(sec, key, value.c_str(), ini.c_str()) != FALSE;
}

// "0x77 ; F8": the VK code plus a human-readable label (readers strip the comment).
std::wstring KeyValue(uint32_t vk) {
    wchar_t hex[12]{};
    swprintf_s(hex, L"0x%02X", vk & 0xFFu);
    return std::wstring(hex) + L" ; " + FriendlyKeyName(vk);
}

std::wstring PadValue(uint32_t code) {
    wchar_t hex[12]{};
    swprintf_s(hex, L"0x%04X", code & 0xFFFFu);
    return std::wstring(hex) + L" ; " + FriendlyPadName(code);
}

std::wstring Num(const wchar_t* fmt, double v) {
    wchar_t buf[24]{};
    swprintf_s(buf, fmt, v);
    return buf;
}

bool WriteControls(const std::wstring& ini, const ControlsConfig& c) {
    bool ok = WriteKey(ini, L"controls", L"key_toggle_menu", KeyValue(c.keyToggleMenu));
    ok = WriteKey(ini, L"controls", L"key_noclip", KeyValue(c.keyNoclip)) && ok;
    ok = WriteKey(ini, L"controls", L"key_noclip_mods", std::to_wstring(c.noclipMods)) && ok;
    ok = WriteKey(ini, L"controls", L"pad_chord_mod", PadValue(c.padChordMod)) && ok;
    ok = WriteKey(ini, L"controls", L"pad_toggle_menu", PadValue(c.padToggleMenu)) && ok;
    return ok;
}

std::wstring Rgb(const uint8_t (&c)[3]) {
    return std::to_wstring(c[0]) + L"," + std::to_wstring(c[1]) + L"," + std::to_wstring(c[2]);
}

} // namespace

bool SaveConfig(const std::filesystem::path& moduleDir, const Config& c) {
    const std::filesystem::path iniPath = GetIniPath(moduleDir);
    EnsureIni(iniPath);
    const std::wstring ini = iniPath.wstring();
    auto b = [](bool v) { return std::wstring(v ? L"1" : L"0"); };
    bool ok = WriteControls(ini, c.controls);
    ok = WriteKey(ini, L"hud", L"menu_scale", Num(L"%.2f", c.menuScale)) && ok;
    ok = WriteKey(ini, L"hud", L"opacity", std::to_wstring(c.opacityPct)) && ok;
    ok = WriteKey(ini, L"hud", L"visible_rows", std::to_wstring(c.visibleRows)) && ok;
    ok = WriteKey(ini, L"hud", L"position", std::to_wstring(c.position)) && ok;
    ok = WriteKey(ini, L"hud", L"offset_x", std::to_wstring(c.offsetX)) && ok;
    ok = WriteKey(ini, L"hud", L"offset_y", std::to_wstring(c.offsetY)) && ok;
    ok = WriteKey(ini, L"hud", L"show_banner", b(c.showBanner)) && ok;
    ok = WriteKey(ini, L"hud", L"show_footer", b(c.showFooter)) && ok;
    ok = WriteKey(ini, L"hud", L"backdrop", b(c.backdrop)) && ok;
    ok = WriteKey(ini, L"theme", L"preset", std::to_wstring(c.theme.preset)) && ok;
    ok = WriteKey(ini, L"theme", L"primary", Rgb(c.theme.primary)) && ok;
    ok = WriteKey(ini, L"theme", L"secondary", Rgb(c.theme.secondary)) && ok;
    ok = WriteKey(ini, L"startup", L"start_menu_open", b(c.startOpen)) && ok;
    ok = WriteKey(ini, L"startup", L"god_mode", b(c.startGodMode)) && ok;
    ok = WriteKey(ini, L"startup", L"spawn_inside", b(c.spawnInside)) && ok;
    ok = WriteKey(ini, L"startup", L"despawn_previous", b(c.despawnPrevious)) && ok;
    ok = WriteKey(ini, L"gameplay", L"noclip_speed", Num(L"%.2f", c.noclipSpeed)) && ok;
    ok = WriteKey(ini, L"gameplay", L"sprint_max", Num(L"%.2f", c.sprintMax)) && ok;
    return ok;
}

} // namespace vc
