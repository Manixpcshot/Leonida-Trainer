// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "config.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vc {

// Keys that mean "Back" in the menu (one page up, then close). While the menu is open the game never sees Esc;
// with the menu closed it reaches the game's pause menu as usual.
inline bool IsBackVk(uint32_t vk) {
    return vk == VK_ESCAPE || vk == VK_BACK || vk == VK_NUMPAD0;
}

// Left/Right switches category only on rows that do not own the arrows (sliders, steppers, selectors).
inline bool LeftRightCyclesTabs(bool numericRow, bool sliderRow) {
    return !numericRow && !sliderRow;
}

// The menu toggle key only counts while Alt is up, so Alt+F4 (or Alt+<toggle key>) always reaches Windows.
inline bool ToggleKeyActive(uint32_t vk, uint32_t pressedVk, bool altDown) {
    return vk != 0 && vk == pressedVk && !altDown;
}

struct MenuInput {
    int navY = 0;           // -1 up, +1 down (with hold-to-repeat)
    int adjustX = 0;        // -1 left, +1 right (with hold-to-repeat)
    float adjustAccel = 1.0f;
    bool select = false;        // A / Enter
    bool back = false;          // B / Backspace
    bool resetOrDelete = false; // X / Delete
    int tab = 0;                // -1 previous / +1 next tab (LB / RB, Q / E)
    bool search = false;        // Quick-Search on / off (F3 / Y)
};

struct GlobalChords {
    bool toggleMenu = false; // chord modifier + toggle button (default RB + X)
};

struct MenuRawHardware {
    bool keyUp = false;
    bool keyDown = false;
    bool keyLeft = false;
    bool keyRight = false;
    bool keyEnter = false;
    bool keyBack = false;
    bool keyDelete = false;
    bool keyTabPrev = false;
    bool keyTabNext = false;
    bool keySearch = false;
    uint16_t padButtons = 0; // Bitwise OR of XINPUT_GAMEPAD_* across connected slots 0..3
    uint16_t chordMod = 0x0200u; // menu toggle chord: held modifier ...
    uint16_t chordKey = 0x4000u; // ... and the button pressed with it
};

// Hides the menu-toggle button from the game only for the press that toggles the menu: the
// button's rising edge while the chord modifier is held, until that button is released.
// Holding the modifier alone, or pressing the button before the modifier, passes through.
struct PadChordLatch {
    bool prevKey = false;
    bool latched = false;

    uint16_t Filter(uint16_t buttons, uint16_t mod, uint16_t key) {
        const bool keyDown = key != 0 && (buttons & key) == key;
        const bool modDown = mod != 0 && (buttons & mod) == mod;
        if (keyDown && !prevKey && modDown) {
            latched = true;
        } else if (!keyDown) {
            latched = false;
        }
        prevKey = keyDown;
        return latched ? static_cast<uint16_t>(buttons & ~key) : buttons;
    }
};

// Rising-edge hotkey that only fires while allowed (menu closed, game focused). A key that is
// already held when it becomes allowed again does not fire; it has to be released first.
struct EdgeHotkey {
    bool prev = false;

    bool Update(bool down, bool allowed) {
        const bool fire = down && !prev && allowed;
        prev = down;
        return fire;
    }
};

// Free-fly (noclip) controls, -1..1 per axis.
struct FlyInput {
    float forward = 0.0f;
    float right = 0.0f;
    float up = 0.0f;
    bool boost = false;
    float pitch = 0.0f;  // vehicle flight only: nose up (+) / down (-)
};

struct FlyHardware {
    bool w = false, a = false, s = false, d = false;
    bool space = false;  // up
    bool shift = false;  // down
    bool ctrl = false;   // speed boost
    int16_t stickX = 0;  // left stick
    int16_t stickY = 0;
    bool num8 = false;    // nose down
    bool num5 = false;    // nose up
    int16_t stickRY = 0;  // right stick: pitch
    uint8_t leftTrigger = 0;   // down
    uint8_t rightTrigger = 0;  // up
    uint16_t padButtons = 0;   // left stick click boosts
};

// WASD / left stick move, Space / Shift or RT / LT rise and fall, Ctrl / left stick click boost.
inline FlyInput MapFlyInput(const FlyHardware& hw) {
    constexpr float kStickDead = 7849.0f;  // XInput's standard left-stick dead zone
    constexpr float kTriggerDead = 30.0f;
    auto axis = [](int16_t raw) {
        const float v = static_cast<float>(raw);
        if (std::fabs(v) <= kStickDead) {
            return 0.0f;
        }
        const float mag = (std::fabs(v) - kStickDead) / (32767.0f - kStickDead);
        return std::clamp(v < 0.0f ? -mag : mag, -1.0f, 1.0f);
    };
    auto trigger = [](uint8_t raw) {
        return static_cast<float>(raw) <= kTriggerDead ? 0.0f : static_cast<float>(raw) / 255.0f;
    };
    FlyInput out{};
    out.forward = std::clamp((hw.w ? 1.0f : 0.0f) - (hw.s ? 1.0f : 0.0f) + axis(hw.stickY), -1.0f, 1.0f);
    out.right = std::clamp((hw.d ? 1.0f : 0.0f) - (hw.a ? 1.0f : 0.0f) + axis(hw.stickX), -1.0f, 1.0f);
    out.up = std::clamp((hw.space ? 1.0f : 0.0f) - (hw.shift ? 1.0f : 0.0f) + trigger(hw.rightTrigger) -
                            trigger(hw.leftTrigger), -1.0f, 1.0f);
    out.boost = hw.ctrl || (hw.padButtons & 0x0040u) != 0;  // XINPUT_GAMEPAD_LEFT_THUMB
    out.pitch = std::clamp((hw.num5 ? 1.0f : 0.0f) - (hw.num8 ? 1.0f : 0.0f) + axis(hw.stickRY), -1.0f, 1.0f);
    return out;
}

struct MenuRepeatAxis {
    int dir = 0;
    float heldSec = 0.0f;
    float repeatAccum = 0.0f;

    int Update(int curDir, float dt, float initialDelay, float repeatPeriod, float* outAccel = nullptr) {
        if (curDir == 0) {
            dir = 0;
            heldSec = 0.0f;
            repeatAccum = 0.0f;
            if (outAccel) *outAccel = 1.0f;
            return 0;
        }
        if (curDir != dir) {
            dir = curDir;
            heldSec = 0.0f;
            repeatAccum = 0.0f;
            if (outAccel) *outAccel = 1.0f;
            return curDir; // immediate fire on rising edge
        }
        heldSec += dt;
        if (outAccel) {
            *outAccel = std::clamp(1.0f + heldSec * 1.5f, 1.0f, 4.0f);
        }
        if (heldSec < initialDelay) {
            return 0;
        }
        const float period = std::max(0.035f, repeatPeriod / std::clamp(1.0f + heldSec, 1.0f, 2.5f));
        repeatAccum += dt;
        if (repeatAccum >= period) {
            repeatAccum -= period;
            return curDir;
        }
        return 0;
    }

    void Reset() {
        dir = 0;
        heldSec = 0.0f;
        repeatAccum = 0.0f;
    }
};

struct MenuNavTracker {
    uint16_t prevPadButtons = 0;
    bool prevKeyEnter = false;
    bool prevKeyBack = false;
    bool prevKeyDelete = false;
    bool prevKeyTabPrev = false;
    bool prevKeyTabNext = false;
    bool prevKeySearch = false;
    uint16_t bumperTabArmed = 0; // bumpers pressed alone, waiting for release to switch tab
    bool ignoreHeld = false;     // next Update only records what is already held (menu just opened)
    MenuRepeatAxis navYRepeat;
    MenuRepeatAxis adjustXRepeat;

    void Reset() {
        prevPadButtons = 0;
        prevKeyEnter = false;
        prevKeyBack = false;
        prevKeyDelete = false;
        prevKeyTabPrev = false;
        prevKeyTabNext = false;
        prevKeySearch = false;
        bumperTabArmed = 0;
        navYRepeat.Reset();
        adjustXRepeat.Reset();
    }

    MenuInput Update(const MenuRawHardware& hw, float dt, bool textInputActive = false) {
        MenuInput out{};
        const float safeDt = std::clamp(dt, 0.001f, 0.1f);

        constexpr uint16_t kDpadUp = 0x0001u;
        constexpr uint16_t kDpadDown = 0x0002u;
        constexpr uint16_t kDpadLeft = 0x0004u;
        constexpr uint16_t kDpadRight = 0x0008u;
        constexpr uint16_t kLB = 0x0100u;
        constexpr uint16_t kRB = 0x0200u;
        constexpr uint16_t kBtnA = 0x1000u;
        constexpr uint16_t kBtnB = 0x2000u;
        constexpr uint16_t kBtnX = 0x4000u;
        constexpr uint16_t kFace = 0xF000u; // A | B | X | Y

        if (ignoreHeld) {
            ignoreHeld = false;
            prevPadButtons = hw.padButtons;
            prevKeyEnter = hw.keyEnter;
            prevKeyBack = hw.keyBack;
            prevKeyDelete = hw.keyDelete;
            prevKeyTabPrev = hw.keyTabPrev;
            prevKeyTabNext = hw.keyTabNext;
            prevKeySearch = hw.keySearch;
            return out;
        }

        const uint16_t padPressed = static_cast<uint16_t>(hw.padButtons & ~prevPadButtons);
        const uint16_t padReleased = static_cast<uint16_t>(prevPadButtons & ~hw.padButtons);
        prevPadButtons = hw.padButtons;

        // A bumper switches tab on release, unless a face button was pressed while it was held
        // (that is the menu toggle chord, e.g. RB + X).
        bumperTabArmed = static_cast<uint16_t>(bumperTabArmed | (padPressed & (kLB | kRB)));
        if (padPressed & kFace) {
            bumperTabArmed = static_cast<uint16_t>(bumperTabArmed & ~hw.padButtons);
        }
        const uint16_t tabFire = static_cast<uint16_t>(bumperTabArmed & padReleased);
        bumperTabArmed = static_cast<uint16_t>(bumperTabArmed & ~padReleased);
        const bool qPressed = hw.keyTabPrev && !prevKeyTabPrev;
        const bool ePressed = hw.keyTabNext && !prevKeyTabNext;
        prevKeyTabPrev = hw.keyTabPrev;
        prevKeyTabNext = hw.keyTabNext;
        out.tab = ((tabFire & kRB) || (!textInputActive && ePressed) ? 1 : 0) -
                  ((tabFire & kLB) || (!textInputActive && qPressed) ? 1 : 0);

        const bool enterPressed = hw.keyEnter && !prevKeyEnter;
        const bool backPressed = hw.keyBack && !prevKeyBack;
        const bool delPressed = hw.keyDelete && !prevKeyDelete;
        prevKeyEnter = hw.keyEnter;
        prevKeyBack = hw.keyBack;
        prevKeyDelete = hw.keyDelete;

        int dirY = 0;
        int dirX = 0;
        if (!textInputActive) {
            if (hw.keyUp) dirY -= 1;
            if (hw.keyDown) dirY += 1;
            if (hw.keyLeft) dirX -= 1;
            if (hw.keyRight) dirX += 1;
        }
        if (hw.padButtons & kDpadUp) dirY -= 1;
        if (hw.padButtons & kDpadDown) dirY += 1;
        if (hw.padButtons & kDpadLeft) dirX -= 1;
        if (hw.padButtons & kDpadRight) dirX += 1;
        dirY = std::clamp(dirY, -1, 1);
        dirX = std::clamp(dirX, -1, 1);

        out.navY = navYRepeat.Update(dirY, safeDt, 0.32f, 0.09f);
        out.adjustX = adjustXRepeat.Update(dirX, safeDt, 0.28f, 0.09f, &out.adjustAccel);

        // While the chord modifier is held, its toggle button belongs to the chord.
        const bool chordHeld = hw.chordMod != 0 && (hw.padButtons & hw.chordMod) == hw.chordMod;
        const uint16_t facePressed = chordHeld ? static_cast<uint16_t>(padPressed & ~hw.chordKey) : padPressed;
        out.select = (!textInputActive && enterPressed) || (facePressed & kBtnA) != 0;
        out.back = (!textInputActive && backPressed) || (facePressed & kBtnB) != 0;
        out.resetOrDelete = (!textInputActive && delPressed) || (facePressed & kBtnX) != 0;
        constexpr uint16_t kBtnY = 0x8000u;
        out.search = (hw.keySearch && !prevKeySearch) || (facePressed & kBtnY) != 0;
        prevKeySearch = hw.keySearch;
        return out;
    }
};

namespace Input {

// Called once from the render thread after MinHook is initialized: subclasses the game
// window, makes sure raw mouse input exists, and hooks user32 + XInput.
bool Install(HWND gameHwnd);
// Process is terminating (module is pinned): only stop interfering, touch nothing else.
void Shutdown();

// Menu hotkey (swallowed by the WndProc so the game never sees it) and pad chord.
void SetHotkeys(const Config& cfg);
// Menu open: suppress game input, route mouse/keyboard to ImGui, free the cursor.
void SetUiOpen(bool open);
bool IsUiOpen();

// While alive on a thread, the user32 hooks pass real key state through (used around
// ImGui calls so its modifier keys and Ctrl+V keep working).
struct ScopedPassthrough {
    ScopedPassthrough();
    ~ScopedPassthrough();
    ScopedPassthrough(const ScopedPassthrough&) = delete;
    ScopedPassthrough& operator=(const ScopedPassthrough&) = delete;
};

// Window messages captured for ImGui while the UI is open, replayed on the render thread
// (ImGui's input queue is not thread-safe).
using UiMessageFn = LRESULT (*)(HWND, UINT, WPARAM, LPARAM);
void DrainUiMessages(UiMessageFn handler);

// Physical key state through the GetAsyncKeyState trampoline (never masked).
bool RealKeyDown(uint32_t vk);

// Unconditionally polls hardware keyboard (GetAsyncKeyState trampoline) and XInput slots 0..3
// for menu navigation. Must be called exactly once per rendered ImGui frame inside Menu::Render.
MenuInput PollMenu(float dt, bool textInputActive = false);
// Lets the key that closed the menu (Esc) reach the game again once it has been released. Call every frame.
void ReleaseHeldBack();

// Physical keyboard / pad state for free-fly; all zero when `enabled` is false.
FlyInput PollFly(bool enabled);

// Clears menu edge/repeat state when the menu closes or reopens.
void ResetMenuState();

// Polls the global controller chord (modifier + toggle button) independently of menu navigation state.
GlobalChords PollGlobalChords(const ControlsConfig& ctrl, bool focused);

} // namespace Input
} // namespace vc
