// SPDX-License-Identifier: GPL-3.0-or-later
#include "input.h"

#include "ltcore.h"

#include <MinHook.h>
#include <Xinput.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

namespace vc::Input {

namespace {

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

constexpr USHORT kMouseUpFlags = RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP |
    RI_MOUSE_MIDDLE_BUTTON_UP | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_UP;
constexpr ULONGLONG kRescanMs = 2000;

std::atomic<bool> g_uiOpen{ false };
std::atomic<bool> g_shutdown{ false };
std::atomic<uint32_t> g_fakePacket{ 0 };
// A key that closed the menu stays hidden from the game until it is released (Esc must not also pause the game).
std::atomic<uint32_t> g_heldBack{ 0 };

// Menu keys pressed since the last menu poll, recorded from WM_KEYDOWN: at a low frame rate a quick tap can
// start and end between two polls, and polling alone would lose it.
constexpr uint32_t kTapKeys[] = { VK_UP,      VK_DOWN,   VK_LEFT,   VK_RIGHT,  VK_NUMPAD4, VK_NUMPAD6, VK_RETURN,
                                  VK_ESCAPE,  VK_BACK,   VK_NUMPAD0, VK_DELETE, 'Q',        'E',        VK_F3 };
std::atomic<uint32_t> g_taps{ 0 };

int TapBit(uint32_t vk) {
    for (int i = 0; i < static_cast<int>(std::size(kTapKeys)); ++i) {
        if (kTapKeys[i] == vk) {
            return i;
        }
    }
    return -1;
}

// Menu toggle: keyboard key, and the pad chord (held modifier + pressed button).
std::atomic<uint32_t> g_hkMenuVk{ VK_F7 };
std::atomic<uint16_t> g_padChordMod{ XINPUT_GAMEPAD_RIGHT_SHOULDER };
std::atomic<uint16_t> g_padChordKey{ XINPUT_GAMEPAD_X };

bool g_unicodeWnd = true;
std::atomic<WNDPROC> g_origWndProc{ nullptr };
HWND g_subclassedHwnd = nullptr;

GetAsyncKeyStateFn g_oGetAsyncKeyState = nullptr;
GetKeyStateFn g_oGetKeyState = nullptr;
GetKeyboardStateFn g_oGetKeyboardState = nullptr;
GetRawInputDataFn g_oGetRawInputData = nullptr;
GetRawInputBufferFn g_oGetRawInputBuffer = nullptr;
SetCursorPosFn g_oSetCursorPos = nullptr;
ClipCursorFn g_oClipCursor = nullptr;

thread_local int t_passthrough = 0;
// Our own pad reads go through the (hooked) export; this flag tells the detour to pass
// the real state through, whatever the DLL's internal call chain looks like.
thread_local bool t_ownPadRead = false;
XInputGetStateFn g_xiRead = nullptr;

struct UiMessage {
    HWND hwnd;
    UINT msg;
    WPARAM w;
    LPARAM l;
};
std::mutex g_uiMutex;
std::vector<UiMessage> g_uiQueue;

// Present-thread-only state.
int g_padSlot = -1;
ULONGLONG g_nextPadProbe = 0;
ULONGLONG g_nextXiRescan = 0;
WORD g_prevChordButtons = 0;
MenuNavTracker g_menuTracker;

bool Blocked() {
    return g_uiOpen.load(std::memory_order_relaxed) && t_passthrough == 0;
}

bool BlockedKey(int vk) {
    return Blocked() ||
           (t_passthrough == 0 && vk != 0 && static_cast<uint32_t>(vk) == g_heldBack.load(std::memory_order_relaxed));
}

// ---------------------------------------------------------------- raw input

// Strips everything from a raw record except button/key releases, so the game sees no
// movement but never a stuck button.
void ConsumeRaw(RAWINPUT& ri) {
    if (ri.header.dwType == RIM_TYPEMOUSE) {
        RAWMOUSE& m = ri.data.mouse;
        if (m.usFlags & MOUSE_MOVE_ABSOLUTE) {
            return;  // tablets / remote desktop: zeroing would teleport the game's cursor
        }
        if (m.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)) {
            m.usButtonData = 0;
        }
        m.usButtonFlags &= kMouseUpFlags;
        m.lLastX = 0;
        m.lLastY = 0;
    } else if (ri.header.dwType == RIM_TYPEKEYBOARD) {
        RAWKEYBOARD& k = ri.data.keyboard;
        if ((k.Flags & RI_KEY_BREAK) == 0) {
            k.VKey = 0xFF;  // "no key"
            k.MakeCode = 0;
        }
    }
}

void ReadRawMessage(HRAWINPUT handle) {
    // Mouse/keyboard records fit; larger HID records fail the call and are ignored.
    alignas(8) BYTE buf[sizeof(RAWINPUT) + 64];
    UINT size = sizeof(buf);
    const auto fn = g_oGetRawInputData ? g_oGetRawInputData : &::GetRawInputData;
    if (fn(handle, RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)) {
        ConsumeRaw(*reinterpret_cast<RAWINPUT*>(buf));
    }
}

// With the menu closed, only the held-back key's presses are dropped.
void ConsumeHeldBack(RAWINPUT& ri) {
    const uint32_t held = g_heldBack.load(std::memory_order_relaxed);
    if (held != 0 && ri.header.dwType == RIM_TYPEKEYBOARD && ri.data.keyboard.VKey == held &&
        (ri.data.keyboard.Flags & RI_KEY_BREAK) == 0) {
        ri.data.keyboard.VKey = 0xFF;
        ri.data.keyboard.MakeCode = 0;
    }
}

void FilterRaw(RAWINPUT& ri) {
    if (Blocked()) {
        ConsumeRaw(ri);
    } else if (t_passthrough == 0) {
        ConsumeHeldBack(ri);
    }
}

UINT WINAPI hkGetRawInputData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT headerSize) {
    const UINT r = g_oGetRawInputData(h, cmd, data, size, headerSize);
    if (cmd == RID_INPUT && data && r != static_cast<UINT>(-1) && r >= sizeof(RAWINPUTHEADER)) {
        FilterRaw(*static_cast<RAWINPUT*>(data));
    }
    return r;
}

UINT WINAPI hkGetRawInputBuffer(PRAWINPUT data, PUINT size, UINT headerSize) {
    const UINT r = g_oGetRawInputBuffer(data, size, headerSize);
    if (data && r != static_cast<UINT>(-1)) {
        PRAWINPUT p = data;
        for (UINT i = 0; i < r; ++i) {
            FilterRaw(*p);
            // NEXTRAWINPUTBLOCK, spelled out (its QWORD typedef is cut by WIN32_LEAN_AND_MEAN).
            const auto next = reinterpret_cast<ULONG_PTR>(p) + p->header.dwSize;
            p = reinterpret_cast<PRAWINPUT>((next + 7) & ~static_cast<ULONG_PTR>(7));
        }
    }
    return r;
}

// Raw Input allows one registration per usage per process: registering over the game's
// would replace its flags/target. Only register the mouse when nobody has.
void EnsureRawMouse(HWND hwnd) {
    UINT count = 0;
    GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
    std::vector<RAWINPUTDEVICE> devs(count);
    if (count > 0 &&
        GetRegisteredRawInputDevices(devs.data(), &count, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1)) {
        return;  // cannot tell: do not risk overriding the game
    }
    for (const RAWINPUTDEVICE& d : devs) {
        if (d.usUsagePage == 0x01 && d.usUsage == 0x02) {
            return;
        }
    }
    RAWINPUTDEVICE rid{ 0x01, 0x02, 0, hwnd };
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        rid.hwndTarget = nullptr;  // follow keyboard focus instead
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }
}

// ---------------------------------------------------------------- key polling / cursor

SHORT WINAPI hkGetAsyncKeyState(int vk) {
    return BlockedKey(vk) ? 0 : g_oGetAsyncKeyState(vk);
}

SHORT WINAPI hkGetKeyState(int vk) {
    return BlockedKey(vk) ? 0 : g_oGetKeyState(vk);
}

BOOL WINAPI hkGetKeyboardState(PBYTE keys) {
    const BOOL ok = g_oGetKeyboardState(keys);
    if (ok && keys && Blocked()) {
        std::memset(keys, 0, 256);
    } else if (ok && keys && t_passthrough == 0) {
        const uint32_t held = g_heldBack.load(std::memory_order_relaxed);
        if (held != 0 && held < 256) {
            keys[held] = 0;
        }
    }
    return ok;
}

// While the inspector is open the game must not recenter or clip the cursor.
BOOL WINAPI hkSetCursorPos(int x, int y) {
    return g_uiOpen.load(std::memory_order_relaxed) ? TRUE : g_oSetCursorPos(x, y);
}

BOOL WINAPI hkClipCursor(const RECT* rect) {
    return g_oClipCursor(g_uiOpen.load(std::memory_order_relaxed) ? nullptr : rect);
}

// ---------------------------------------------------------------- XInput

struct XiSlot {
    const wchar_t* dll;
    const char* proc;
    bool done = false;
    XInputGetStateFn orig = nullptr;
};

// Ordinal 100 = XInputGetStateEx (reports the Guide button; used by many engines).
XiSlot g_xi[] = {
    { L"xinput1_4.dll", "XInputGetState" },
    { L"xinput1_4.dll", MAKEINTRESOURCEA(100) },
    { L"xinput1_3.dll", "XInputGetState" },
    { L"xinput1_3.dll", MAKEINTRESOURCEA(100) },
    { L"xinput9_1_0.dll", "XInputGetState" },
    { L"xinput1_2.dll", "XInputGetState" },
    { L"xinput1_1.dll", "XInputGetState" },
};

// One latch per controller slot; tracked even while the menu is open so the closing press is caught too.
PadChordLatch g_chordLatch[XUSER_MAX_COUNT];
std::mutex g_chordLatchMutex;

void FilterPadForGame(DWORD index, DWORD result, XINPUT_STATE* s) {
    if (result != ERROR_SUCCESS || !s || t_ownPadRead) {
        return;
    }
    if (index < XUSER_MAX_COUNT) {
        std::lock_guard<std::mutex> lock(g_chordLatchMutex);
        s->Gamepad.wButtons = g_chordLatch[index].Filter(s->Gamepad.wButtons,
                                                         g_padChordMod.load(std::memory_order_relaxed),
                                                         g_padChordKey.load(std::memory_order_relaxed));
    }
    if (g_uiOpen.load(std::memory_order_relaxed)) {
        // Zero payload with a packet number the game has never seen (it skips unchanged
        // packets), and stay "connected" so no disconnect/pause screen appears.
        s->Gamepad = {};
        s->dwPacketNumber = 0x80000000u | g_fakePacket.load(std::memory_order_relaxed);
    }
}

template <size_t I>
DWORD WINAPI hkXInputGetState(DWORD index, XINPUT_STATE* state) {
    const DWORD r = g_xi[I].orig(index, state);
    FilterPadForGame(index, r, state);
    return r;
}

template <size_t... I>
constexpr std::array<XInputGetStateFn, sizeof...(I)> MakeXiDetours(std::index_sequence<I...>) {
    return { &hkXInputGetState<I>... };
}
const auto kXiDetours = MakeXiDetours(std::make_index_sequence<std::size(g_xi)>{});

// Games may load XInput late, so this runs at install and every 2 s afterwards.
void InstallXInputHooks() {
    for (size_t i = 0; i < std::size(g_xi); ++i) {
        XiSlot& slot = g_xi[i];
        if (slot.done) {
            continue;
        }
        const HMODULE mod = GetModuleHandleW(slot.dll);
        if (!mod) {
            continue;
        }
        slot.done = true;
        void* target = reinterpret_cast<void*>(GetProcAddress(mod, slot.proc));
        if (target &&
            MH_CreateHook(target, reinterpret_cast<void*>(kXiDetours[i]), reinterpret_cast<void**>(&slot.orig)) == MH_OK) {
            MH_EnableHook(target);
        }
    }
}

void EnsureXInputReader() {
    if (g_xiRead) {
        return;
    }
    constexpr const wchar_t* kDlls[] = { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" };
    for (const wchar_t* dll : kDlls) {
        if (const HMODULE xi = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            if (auto* fn = reinterpret_cast<XInputGetStateFn>(GetProcAddress(xi, "XInputGetState"))) {
                g_xiRead = fn;
                return;
            }
        }
    }
}

// Reads the first connected pad. Empty slots are probed at most every 2 s because
// XInputGetState on a disconnected slot can stall for milliseconds.
bool ReadPad(XINPUT_STATE& s, ULONGLONG now) {
    EnsureXInputReader();
    if (!g_xiRead) {
        return false;
    }
    t_ownPadRead = true;
    bool ok = false;
    if (g_padSlot >= 0) {
        ok = g_xiRead(static_cast<DWORD>(g_padSlot), &s) == ERROR_SUCCESS;
        if (!ok) {
            g_padSlot = -1;
        }
    }
    if (!ok && now >= g_nextPadProbe) {
        g_nextPadProbe = now + kRescanMs;
        for (DWORD i = 0; i < XUSER_MAX_COUNT && !ok; ++i) {
            if (g_xiRead(i, &s) == ERROR_SUCCESS) {
                g_padSlot = static_cast<int>(i);
                ok = true;
            }
        }
    }
    t_ownPadRead = false;
    return ok;
}

// The menu's pad: the first connected one. Empty slots are not probed every frame (see ReadPad).
uint16_t ReadMenuPadButtons() {
    XINPUT_STATE st{};
    return ReadPad(st, GetTickCount64()) ? st.Gamepad.wButtons : 0;
}

// ---------------------------------------------------------------- window

bool IsUiInputMessage(UINT msg) {
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
           (msg >= WM_KEYFIRST && msg <= WM_KEYLAST);
}

void QueueUiMessage(HWND h, UINT msg, WPARAM w, LPARAM l) {
    std::lock_guard<std::mutex> lock(g_uiMutex);
    if (g_uiQueue.size() < 512) {
        g_uiQueue.push_back({ h, msg, w, l });
    }
}

LRESULT CallOriginal(HWND h, UINT msg, WPARAM w, LPARAM l) {
    const WNDPROC orig = g_origWndProc.load();
    return g_unicodeWnd ? CallWindowProcW(orig, h, msg, w, l) : CallWindowProcA(orig, h, msg, w, l);
}

LRESULT CALLBACK hkWndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (g_shutdown.load(std::memory_order_relaxed)) {
        return CallOriginal(h, msg, w, l);
    }
    // Our hotkeys never reach the game. Key-ups always do (see below).
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) &&
        ToggleKeyActive(g_hkMenuVk.load(), static_cast<uint32_t>(w), RealKeyDown(VK_MENU))) {
        return 0;
    }
    if (msg == WM_KEYDOWN && static_cast<uint32_t>(w) == g_heldBack.load(std::memory_order_relaxed)) {
        return 0;  // the auto-repeat of the key that just closed the menu
    }
    const bool ui = g_uiOpen.load(std::memory_order_relaxed);
    if (ui && IsUiInputMessage(msg)) {
        QueueUiMessage(h, msg, w, l);
    }
    if (ui && msg == WM_KEYDOWN && (l & (1 << 30)) == 0) {  // first press only; holding repeats in PollMenu
        const int bit = TapBit(static_cast<uint32_t>(w));
        if (bit >= 0) {
            g_taps.fetch_or(1u << bit, std::memory_order_relaxed);
        }
    }
    if (ui) {
        switch (msg) {
            case WM_INPUT:
                ReadRawMessage(reinterpret_cast<HRAWINPUT>(l));
                // DefWindowProc performs the required raw input cleanup.
                return g_unicodeWnd ? DefWindowProcW(h, msg, w, l) : DefWindowProcA(h, msg, w, l);
            case WM_KEYDOWN:
            case WM_CHAR:
            case WM_DEADCHAR:
            case WM_MOUSEMOVE:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONDBLCLK:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONDBLCLK:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONDBLCLK:
                return 0;
            case WM_SYSCOMMAND:
                // Keep a lone Alt release (e.g. Alt+Tab back in) from opening the window menu.
                if ((w & 0xFFF0) == SC_KEYMENU) {
                    return 0;
                }
                break;
            default:
                // WM_KEYUP, WM_SYSKEY*, WM_*BUTTONUP, focus/activation and everything
                // else pass through: no stuck keys, Alt+Tab and system keys keep working.
                break;
        }
    }
    return CallOriginal(h, msg, w, l);
}

template <typename Fn>
void HookApi(const char* name, Fn detour, Fn& original) {
    void* target = nullptr;
    if (MH_CreateHookApiEx(L"user32", name, reinterpret_cast<void*>(detour),
            reinterpret_cast<void**>(&original), &target) == MH_OK) {
        MH_EnableHook(target);
    }
}

} // namespace

ScopedPassthrough::ScopedPassthrough() {
    ++t_passthrough;
}

ScopedPassthrough::~ScopedPassthrough() {
    --t_passthrough;
}

bool Install(HWND gameHwnd) {
    // Other overlays subclass the same window and hook the same user32 exports.
    const ltcore::ScopedLock installLock(ltcore::kWndProcLock);
    HookApi("GetAsyncKeyState", &hkGetAsyncKeyState, g_oGetAsyncKeyState);
    HookApi("GetKeyState", &hkGetKeyState, g_oGetKeyState);
    HookApi("GetKeyboardState", &hkGetKeyboardState, g_oGetKeyboardState);
    HookApi("GetRawInputData", &hkGetRawInputData, g_oGetRawInputData);
    HookApi("GetRawInputBuffer", &hkGetRawInputBuffer, g_oGetRawInputBuffer);
    HookApi("SetCursorPos", &hkSetCursorPos, g_oSetCursorPos);
    HookApi("ClipCursor", &hkClipCursor, g_oClipCursor);

    EnsureXInputReader();
    InstallXInputHooks();

    EnsureRawMouse(gameHwnd);

    g_unicodeWnd = IsWindowUnicode(gameHwnd) != FALSE;
    // Publish the original before swapping, so a message racing the swap still chains.
    g_origWndProc.store(reinterpret_cast<WNDPROC>(
        g_unicodeWnd ? GetWindowLongPtrW(gameHwnd, GWLP_WNDPROC) : GetWindowLongPtrA(gameHwnd, GWLP_WNDPROC)));
    const LONG_PTR prev = g_unicodeWnd
        ? SetWindowLongPtrW(gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hkWndProc))
        : SetWindowLongPtrA(gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hkWndProc));
    if (prev == 0) {
        return false;
    }
    g_origWndProc.store(reinterpret_cast<WNDPROC>(prev));
    g_subclassedHwnd = gameHwnd;
    return true;
}

void Shutdown() {
    g_shutdown.store(true);
    g_uiOpen.store(false);
    // Unlink only while we are still the top of the chain; if a later subclass sits on us, restoring would
    // cut it out, so hkWndProc stays in place as a pure pass-through (g_shutdown) instead.
    const HWND h = g_subclassedHwnd;
    if (h && IsWindow(h)) {
        const LONG_PTR self = reinterpret_cast<LONG_PTR>(&hkWndProc);
        const LONG_PTR orig = reinterpret_cast<LONG_PTR>(g_origWndProc.load());
        const LONG_PTR top = g_unicodeWnd ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC);
        if (top == self && orig) {
            g_unicodeWnd ? SetWindowLongPtrW(h, GWLP_WNDPROC, orig) : SetWindowLongPtrA(h, GWLP_WNDPROC, orig);
        }
    }
    g_subclassedHwnd = nullptr;
}

void SetHotkeys(const Config& cfg) {
    g_hkMenuVk.store(cfg.controls.keyToggleMenu);
    g_padChordMod.store(static_cast<uint16_t>(cfg.controls.padChordMod & 0xFFFFu));
    g_padChordKey.store(static_cast<uint16_t>(cfg.controls.padToggleMenu & 0xFFFFu));
}

void SetUiOpen(bool open) {
    if (!open && g_uiOpen.load() && RealKeyDown(VK_ESCAPE)) {
        g_heldBack.store(VK_ESCAPE);  // before the menu lets input through, so no repeat slips past
    }
    if (g_uiOpen.exchange(open) != open) {
        g_taps.store(0);
        g_fakePacket.fetch_add(1);
        if (open && g_oClipCursor) {
            g_oClipCursor(nullptr);
        }
        if (!open) {
            std::lock_guard<std::mutex> lock(g_uiMutex);
            g_uiQueue.clear();
        }
    }
}

bool IsUiOpen() {
    return g_uiOpen.load();
}

void DrainUiMessages(UiMessageFn handler) {
    std::vector<UiMessage> batch;
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);
        batch.swap(g_uiQueue);
    }
    for (const UiMessage& m : batch) {
        handler(m.hwnd, m.msg, m.w, m.l);
    }
}

bool RealKeyDown(uint32_t vk) {
    // Straight from win32u: unfiltered even when another mod's GetAsyncKeyState detour sits in front of ours.
    return ltcore::RawKeyDown(static_cast<int>(vk));
}

void ReleaseHeldBack() {
    const uint32_t held = g_heldBack.load();
    if (held != 0 && !RealKeyDown(held)) {
        g_heldBack.store(0);
    }
}

MenuInput PollMenu(float dt, bool textInputActive) {
    // Unconditional hardware polling: immune to ImGui focus, WndProc suppression, and hkGetAsyncKeyState.
    // A key tapped between two polls counts as held for this one poll.
    const uint32_t taps = g_taps.exchange(0);
    auto down = [taps](uint32_t vk) {
        const int bit = TapBit(vk);
        return RealKeyDown(vk) || (bit >= 0 && ((taps >> bit) & 1u) != 0);
    };
    MenuRawHardware hw{};
    hw.keyUp = down(VK_UP);
    hw.keyDown = down(VK_DOWN);
    hw.keyLeft = down(VK_LEFT) || down(VK_NUMPAD4);
    hw.keyRight = down(VK_RIGHT) || down(VK_NUMPAD6);
    hw.keyEnter = down(VK_RETURN);
    hw.keyBack = down(VK_ESCAPE) || down(VK_BACK) || down(VK_NUMPAD0);
    hw.keyDelete = down(VK_DELETE);
    hw.keyTabPrev = down('Q');
    hw.keyTabNext = down('E');
    hw.keySearch = down(VK_F3);
    hw.padButtons = ReadMenuPadButtons();
    hw.chordMod = g_padChordMod.load();
    hw.chordKey = g_padChordKey.load();
    return g_menuTracker.Update(hw, dt, textInputActive);
}

FlyInput PollFly(bool enabled) {
    if (!enabled) {
        return {};
    }
    FlyHardware hw{};
    hw.w = RealKeyDown('W');
    hw.a = RealKeyDown('A');
    hw.s = RealKeyDown('S');
    hw.d = RealKeyDown('D');
    hw.space = RealKeyDown(VK_SPACE);
    hw.shift = RealKeyDown(VK_SHIFT);
    hw.ctrl = RealKeyDown(VK_CONTROL);
    hw.num8 = RealKeyDown(VK_NUMPAD8);
    hw.num5 = RealKeyDown(VK_NUMPAD5);
    XINPUT_STATE pad{};
    if (ReadPad(pad, GetTickCount64())) {
        hw.stickX = pad.Gamepad.sThumbLX;
        hw.stickY = pad.Gamepad.sThumbLY;
        hw.stickRY = pad.Gamepad.sThumbRY;
        hw.leftTrigger = pad.Gamepad.bLeftTrigger;
        hw.rightTrigger = pad.Gamepad.bRightTrigger;
        hw.padButtons = pad.Gamepad.wButtons;
    }
    return MapFlyInput(hw);
}

void ResetMenuState() {
    g_menuTracker.Reset();
    g_menuTracker.ignoreHeld = true;  // a B / Backspace held while opening must not close the menu
}

GlobalChords PollGlobalChords(const ControlsConfig& ctrl, bool focused) {
    GlobalChords out{};
    if (!focused) {
        g_prevChordButtons = 0;
        return out;
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= g_nextXiRescan) {
        g_nextXiRescan = now + kRescanMs;
        InstallXInputHooks();  // games may load XInput late
    }
    XINPUT_STATE pad{};
    const bool hasPad = ReadPad(pad, now);
    const WORD buttons = hasPad ? pad.Gamepad.wButtons : 0;
    const WORD pressed = static_cast<WORD>(buttons & ~g_prevChordButtons);
    g_prevChordButtons = buttons;

    const WORD modMask = static_cast<WORD>(ctrl.padChordMod & 0xFFFFu);
    if (modMask != 0 && (buttons & modMask) == modMask) {
        out.toggleMenu = (pressed & static_cast<WORD>(ctrl.padToggleMenu & 0xFFFFu)) != 0;
    }
    return out;
}

} // namespace vc::Input
