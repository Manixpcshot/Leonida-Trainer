// SPDX-License-Identifier: GPL-3.0-or-later
// Self-checks for Leonida Trainer's standalone Native Bridge runtime, camera math, session logic,
// waypoints persistence, config, input curves, and runtime detection. Exit code = failures.

#include "backend.h"
#include "config.h"
#include "input.h"
#include "launcher.h"
#include "rage/build_profile.h"
#include "rage/fault_guard.h"
#include "rage/game_memory.h"
#include "rage/inline_hook.h"
#include "rage/rage_runtime.h"
#include "rage/script_scheduler.h"
#include "rage/vise_sdk.h"
#include "sandbox.h"
#include "search.h"
#include "ltcore.h"
#include "waypoints.h"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info);
VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host);

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

bool Near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

bool Near3(const float* v, float x, float y, float z, float eps = 1e-4f) {
    return Near(v[0], x, eps) && Near(v[1], y, eps) && Near(v[2], z, eps);
}

std::filesystem::path TempDir(const wchar_t* name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void WriteText(const std::filesystem::path& path, const char* text) {
    std::ofstream(path, std::ios::binary) << text;
}

// ------------------------------------------------------------------ standalone VISE runtime checks

void TestPeHeaderInspector() {
    std::vector<std::byte> buf(4096, std::byte{ 0 });
    CHECK(!vc::rage::InspectPeHeader(buf).has_value());

    // Build minimal valid PE32+ image header with expected Native Bridge stamp & size.
    buf[0] = std::byte{ 'M' };
    buf[1] = std::byte{ 'Z' };
    const uint32_t lfanew = 0x80u;
    std::memcpy(buf.data() + 0x3Cu, &lfanew, 4);
    buf[lfanew + 0] = std::byte{ 'P' };
    buf[lfanew + 1] = std::byte{ 'E' };
    const uint16_t machine = 0x8664u;
    const uint32_t stamp = vc::rage::kExpectedCoffTimestamp;
    const uint16_t optSize = 0xF0u;
    std::memcpy(buf.data() + lfanew + 4u, &machine, 2);
    std::memcpy(buf.data() + lfanew + 8u, &stamp, 4);
    std::memcpy(buf.data() + lfanew + 20u, &optSize, 2);
    const size_t optOff = lfanew + 24u;
    const uint16_t magic = 0x020Bu;
    const uint32_t imgSize = vc::rage::kExpectedImageSize;
    std::memcpy(buf.data() + optOff, &magic, 2);
    std::memcpy(buf.data() + optOff + 56u, &imgSize, 4);

    const auto id = vc::rage::InspectPeHeader(buf);
    CHECK(id.has_value());
    if (id.has_value()) {
        CHECK(id->machine == 0x8664u);
        CHECK(id->imageSize == vc::rage::kExpectedImageSize);
        CHECK(id->coffTimestamp == vc::rage::kExpectedCoffTimestamp);
    }
}

void TestPdataStubExtractor() {
    uint8_t img[128]{};
    // Case 1: js short (`78 rel8`) + `mov rcx, imm64` (`48 B9 <u64>`)
    // Offset 0: cmp dword ptr [rcx+10h], 0  (83 79 10 00)
    // Offset 4: js +8                        (78 08)  -> target = 6 + 8 = 14
    // Offset 14: mov rcx, 0x99BABF1DDA091077 (48 B9 ...)
    img[0] = 0x83u; img[1] = 0x79u; img[2] = 0x10u; img[3] = 0x00u;
    img[4] = 0x78u; img[5] = 0x08u;
    img[14] = 0x48u; img[15] = 0xB9u;
    const uint64_t hash1 = 0x99BABF1DDA091077ULL;
    std::memcpy(img + 16, &hash1, sizeof(hash1));

    uint64_t outHash = 0u;
    CHECK(vc::rage::ExtractNativeHashFromStub(img, img, img + sizeof(img), 0u, outHash));
    CHECK(outHash == hash1);
    CHECK(vc::rage::ExtractNativeHashFromStub(img, img, img + sizeof(img), hash1, outHash));
    CHECK(!vc::rage::ExtractNativeHashFromStub(img, img, img + sizeof(img), 0x1234ULL, outHash));

    // Case 2: js near (`0F 88 rel32`) + `mov r8, imm64` (`49 B8 <u64>`)
    uint8_t img2[128]{};
    img2[0] = 0x48u; img2[1] = 0x83u; img2[2] = 0xECu; img2[3] = 0x28u; // sub rsp, 28h
    img2[4] = 0x83u; img2[5] = 0x79u; img2[6] = 0x10u; img2[7] = 0x00u; // cmp dword ptr [rcx+10h], 0
    img2[8] = 0x0Fu; img2[9] = 0x88u;
    const int32_t rel32 = 20; // target = 14 + 20 = 34
    std::memcpy(img2 + 10, &rel32, sizeof(rel32));
    img2[34] = 0x49u; img2[35] = 0xB8u;
    const uint64_t hash2 = 0x15B993B9A8320786ULL;
    std::memcpy(img2 + 36, &hash2, sizeof(hash2));

    outHash = 0u;
    CHECK(vc::rage::ExtractNativeHashFromStub(img2, img2, img2 + sizeof(img2), 0u, outHash));
    CHECK(outHash == hash2);

    // Malformed stub without cmp [rcx+10h],0 must be rejected.
    uint8_t bad[32]{};
    CHECK(!vc::rage::ExtractNativeHashFromStub(bad, bad, bad + sizeof(bad), 0u, outHash));
}

void TestScriptTickSchedulerAndPin() {
    using Clock = vc::rage::ScriptTickScheduler::Clock;
    vc::rage::ScriptTickScheduler sched;
    const auto interval = std::chrono::milliseconds(16);
    sched.Reset(interval);

    const Clock::time_point t0 = Clock::now();
    // Ambient script defers inside fallback window.
    CHECK(sched.Evaluate(t0, true, false, false, false) == vc::rage::ScriptTickDecision::Defer);
    // Rich gameplay script dispatches immediately.
    CHECK(sched.Evaluate(t0 + std::chrono::milliseconds(1), true, true, true, true) ==
          vc::rage::ScriptTickDecision::DispatchRich);
    const double dt = sched.CommitDispatch(t0 + std::chrono::milliseconds(1));
    CHECK(dt >= 0.001 && dt <= 0.25);

    // RichThreadPin locks onto rich thread and skips other threads while due within fallback window.
    sched.richPin.NoteProbed(t0, 0x1234u, true);
    CHECK(sched.richPin.Observe(t0 + std::chrono::milliseconds(5), interval, 0x5678u, true) ==
          vc::rage::RichThreadPin::Gate::Skip);
    CHECK(sched.richPin.Observe(t0 + std::chrono::milliseconds(5), interval, 0x1234u, true) ==
          vc::rage::RichThreadPin::Gate::Proceed);

    // ProgramTaskFlagsCache maps (program, rangeCount) accurately and invalidates when rangeCount changes.
    vc::rage::ProgramTaskFlagsCache<4> cache;
    int scans = 0;
    auto scan = [&](uintptr_t, uint32_t rc) -> std::optional<uint8_t> {
        ++scans;
        return static_cast<uint8_t>(rc == 3 ? 0x07u : 0x01u);
    };
    CHECK(cache.LookupOrScan(0x1000u, 3u, scan) == 0x07u && scans == 1);
    CHECK(cache.LookupOrScan(0x1000u, 3u, scan) == 0x07u && scans == 1); // cached hit
    CHECK(cache.LookupOrScan(0x1000u, 4u, scan) == 0x01u && scans == 2); // range count changed -> rescan
}

void NullDerefThunk(void*) {
    volatile int* p = nullptr;
    *p = 42;
}

void GoodThunk(void* user) {
    *static_cast<int*>(user) = 123;
}

void TestFaultGuard() {
    int okVal = 0;
    const auto rOk = vc::rage::InvokeGuarded(&GoodThunk, &okVal);
    CHECK(!rOk.faulted && okVal == 123);

    const auto rBad = vc::rage::InvokeGuarded(&NullDerefThunk, nullptr);
    CHECK(rBad.faulted && rBad.exception_code == EXCEPTION_ACCESS_VIOLATION);
}

using StubFn = int (*)(int);
std::atomic<void*> g_chainOrigA{ nullptr };
std::atomic<void*> g_chainOrigB{ nullptr };
int g_chainHitsA = 0;
int g_chainHitsB = 0;

int ChainDetourA(int x) {
    ++g_chainHitsA;
    auto* orig = reinterpret_cast<StubFn>(g_chainOrigA.load(std::memory_order_acquire));
    return orig ? orig(x + 10) : -1;
}

int ChainDetourB(int x) {
    ++g_chainHitsB;
    auto* orig = reinterpret_cast<StubFn>(g_chainOrigB.load(std::memory_order_acquire));
    return orig ? orig(x + 100) : -1;
}

void TestInlineHookChaining() {
    // Allocate a synthetic x64 function: 19 NOPs (matching kScriptTickPatchLen) + `lea eax, [rcx+1]; ret`.
    auto* code = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(code != nullptr);
    if (!code) {
        return;
    }

    std::array<uint8_t, 19> expectedPrologue{};
    expectedPrologue.fill(0x90u);
    std::memcpy(code, expectedPrologue.data(), expectedPrologue.size());
    code[19] = 0x8Du; code[20] = 0x41u; code[21] = 0x01u; // lea eax, [rcx + 1]
    code[22] = 0xC3u;                                     // ret
    FlushInstructionCache(GetCurrentProcess(), code, 32);

    auto fn = reinterpret_cast<StubFn>(code);
    CHECK(fn(10) == 11);

    // 1. Install first hook (simulating external VISE patching FF 25 00 00 00 00 <detourA> + NOPs).
    g_chainOrigA.store(nullptr, std::memory_order_relaxed);
    g_chainOrigB.store(nullptr, std::memory_order_relaxed);
    g_chainHitsA = 0;
    g_chainHitsB = 0;

    vc::rage::InlineHook hookA;
    std::string err;
    CHECK(hookA.Install(code, reinterpret_cast<void*>(&ChainDetourA), expectedPrologue, expectedPrologue.size(),
                        &err, &g_chainOrigA));
    CHECK(hookA.Installed() && !hookA.IsChained());
    CHECK(code[0] == 0xFFu && code[1] == 0x25u);
    CHECK(fn(10) == 21 && g_chainHitsA == 1);

    // 2. Chain second hook (simulating Leonida Trainer attaching after external VISE).
    vc::rage::InlineHook hookB;
    CHECK(hookB.Install(code, reinterpret_cast<void*>(&ChainDetourB), expectedPrologue, expectedPrologue.size(),
                        &err, &g_chainOrigB));
    CHECK(hookB.Installed() && hookB.IsChained());
    CHECK(g_chainOrigB.load(std::memory_order_acquire) == reinterpret_cast<void*>(&ChainDetourA));
    CHECK(fn(10) == 121 && g_chainHitsB == 1 && g_chainHitsA == 2);

    // 3. Exit restore on hookA while hookB is still at head must NOT clobber hookB's jump target.
    hookA.RestoreBytesForProcessExit();
    uint64_t headTarget = 0u;
    std::memcpy(&headTarget, code + 6, sizeof(headTarget));
    CHECK(headTarget == reinterpret_cast<uint64_t>(&ChainDetourB));
    CHECK(fn(10) == 121 && g_chainHitsB == 2 && g_chainHitsA == 3);

    // 4. Uninstalling hookB restores hookA cleanly without freeing hookA's detour.
    CHECK(hookB.Uninstall());
    std::memcpy(&headTarget, code + 6, sizeof(headTarget));
    CHECK(headTarget == reinterpret_cast<uint64_t>(&ChainDetourA));
    CHECK(fn(10) == 21 && g_chainHitsB == 2 && g_chainHitsA == 4);

    // 5. Now that hookA is back at head, exit restore & uninstall restore the original prologue.
    hookA.RestoreBytesForProcessExit();
    CHECK(std::memcmp(code, expectedPrologue.data(), expectedPrologue.size()) == 0);
    CHECK(fn(10) == 11);
    CHECK(hookA.Uninstall());

    VirtualFree(code, 0, MEM_RELEASE);
}

// ------------------------------------------------------------------ Sandbox against a mock host

struct MockWorld {
    bool playerValid = true;
    bool inVehicle = false;
    bool modelValid = false;
    bool modelVehicle = false;
    bool modelLoaded = false;
    vise::NativeHandle pedHandle{ 0xAAA111ULL, 0xBBB222ULL };
    vise::NativeHandle vehHandle{ 0xCCC333ULL, 0xDDD444ULL };
    vise::Vec3 pedPos{ 10.0f, 20.0f, 30.0f };
    vise::Vec3 vehPos{ 15.0f, 25.0f, 30.0f };
    vise::Vec3 velocity{};
    vise::Vec3 lastSetVelocity{};
    int setVelocityCalls = 0;
    int32_t maxWanted = 5;
    int clearWantedCalls = 0;
    int modelRequests = 0;
    int modelReleases = 0;
    float groundZResult = 44.0f;
    int groundProbes = 0;
    int loadSceneStops = 0;
    bool frozen = false;
    bool focusActive = false;
    // Sandbox feature additions.
    float timeScale = 1.0f;
    float vehDensity = -1.0f;
    float vehDensityCap = 1.0f;
    float pedDensity = -1.0f;
    float scenarioDensity = -1.0f;
    int vehDensityCalls = 0;
    bool canRagdoll = true;
    bool windscreenFlag = true;
    bool collision = true;
    bool hornPressed = false;
    bool explosiveAmmo = false;
    int removeWeaponsCalls = 0;
    int targetingMode = -1;
    int clearAreaCalls = 0;
    float clearAreaRadius = 0.0f;
    uint64_t clearAreaFlags = 0u;
    bool vehMissionClaimed = false;
    bool vehMissionGrab = true;
    bool vehClaimedBeforeClear = false;
    // A second ped: the character the player switched away from.
    vise::NativeHandle otherPed{};
    bool otherCanRagdoll = true;
    int bloodCalls = 0;
    int wetCalls = 0;
    int flipCalls = 0;
    // God Mode stat locks.
    int healthSets = 0;
    int armourSets = 0;
    int staminaRestores = 0;
    bool infStamina = false;
    bool otherInfStamina = false;
    bool breathOn = false;
    float specialMeter = 0.0f;
    // Spawn-inside, weapons, weather.
    bool vehExists = false;
    int warpCalls = 0;
    int seatCalls = 0;
    bool hasWeapons = false;
    int removeTypeCalls = 0;
    uint32_t equippedWeapon = 0u;
    uint32_t weatherHash = 0u;
    bool weatherNow = false;
    bool weatherPersist = false;
    bool weatherLockFlag = false;
    uint32_t weatherPrev = 0u;  // GET_CURR_WEATHER_STATE
    uint32_t weatherNext = 0u;
    bool weatherFrozen = false;
    int weatherStateSets = 0;
    int clockHour = 12;
    int clockMinute = 0;
    bool clockPaused = false;
    bool clockSkipEvent = false;
    int clockSets = 0;
    // Vehicle tracker / hotwire.
    uint32_t trackerItem = 0u;  // item in the TRACKER slot
    int32_t doorLock = 2;       // locked
    bool needsKeys = true;
    bool neverUnlocks = true;
    bool engineOn = false;
    int tasksCleared = 0;
    // Protagonist, ignore flags, screen filter.
    bool partnerReady = true;
    bool swapAccepted = true;
    int swaps = 0;
    bool policeIgnore = false;
    bool everyoneIgnore = false;
    uint32_t timecycle = 0u;
    int timecycleClears = 0;
    bool fireAmmo = false;
    int nativeCalls = 0;
    // Sprint / super jump.
    bool jumping = false;
    float moveRate = 1.0f;
    float otherMoveRate = 1.0f;
    int moveRateCalls = 0;
    int scriptedMultCalls = 0;
    int scriptedResets = 0;
    float lastForwardSpeed = -1.0f;
    // Seating, surfaces, paint, flight.
    bool entering = false;  // "using" the vehicle (walking up to it) but not inside yet
    float heading = 0.0f;
    bool hasGround = true;
    bool hasWater = false;
    float waterZ = 0.0f;
    bool sceneStarts = true;
    vise::NativeHandle otherVeh{};  // a vehicle the player left behind
    float topSpeedPct = 0.0f;
    float otherTopSpeedPct = 0.0f;
    int vehDeletes = 0;
    int otherVehDeletes = 0;
    bool otherInvincible = false;
    bool otherInfAmmo = false;
    bool otherFrozen = false;
    bool vehGravity = true;
    bool vehEntityGravity = true;
    bool pedGravity = true;
    vise::Vec3 vehRot{};
    int rotationSets = 0;
    uint32_t paintSlot1 = 0u;
    uint32_t paintSlot2 = 0u;
    bool paintSlotSticky = false;  // an occupied slot refuses a new item until the old one is removed
    vise::NativeHandle paintedVeh{};
    bool hasNativeCash = false;  // the inventory natives answer
    int64_t nativeCash = 0;
    std::string log;
};

float ArgF(uint64_t cell) {
    return std::bit_cast<float>(static_cast<uint32_t>(cell & 0xFFFFFFFFu));
}

vise::Vec3 UnpackVec3Args(const uint64_t* args) {
    return {
        std::bit_cast<float>(static_cast<uint32_t>(args[0] & 0xFFFFFFFFu)),
        std::bit_cast<float>(static_cast<uint32_t>(args[0] >> 32u)),
        std::bit_cast<float>(static_cast<uint32_t>(args[1] & 0xFFFFFFFFu)),
    };
}

void PackVec3Returns(vise_native_ctx_v1* ctx, vise::Vec3 v) {
    ctx->return_count = 2u;
    ctx->returns[0] = static_cast<uint64_t>(std::bit_cast<uint32_t>(v.x)) |
                      (static_cast<uint64_t>(std::bit_cast<uint32_t>(v.y)) << 32u);
    ctx->returns[1] = static_cast<uint64_t>(std::bit_cast<uint32_t>(v.z));
}

void ReturnBool(vise_native_ctx_v1* ctx, bool v) {
    ctx->return_count = 1u;
    ctx->returns[0] = v ? 1u : 0u;
}

vise_status_t VISE_CALL MockInvokeNative(void* user, uint64_t hash, vise_native_ctx_v1* ctx) {
    auto* m = static_cast<MockWorld*>(user);
    if (!m || !ctx) {
        return VISE_ERR_INVALID_ARG;
    }
    ctx->return_count = 0u;
    ++m->nativeCalls;

    namespace N = vise::natives;
    const vise::NativeHandle h{ ctx->args[0], ctx->args[1] };
    const bool isVeh = h.lo == m->vehHandle.lo && h.hi == m->vehHandle.hi;
    const bool isOtherVeh = m->otherVeh.valid() && h.lo == m->otherVeh.lo;
    const bool isOtherPed = m->otherPed.valid() && h.lo == m->otherPed.lo;
    const bool inside = m->inVehicle && !m->entering;
    // Paint items in the fake catalogue: slot digit in the top byte, RGB below.
    auto paintSlotOf = [m](uint32_t item) -> uint32_t& {
        return (item >> 24u) == 2u ? m->paintSlot2 : m->paintSlot1;
    };
    switch (hash) {
        case N::PED::IS_PED_IN_ANY_VEHICLE:
            ReturnBool(ctx, inside);
            return VISE_OK;
        case N::PED::IS_PED_IN_VEHICLE:
            ReturnBool(ctx, inside && ctx->args[2] == m->vehHandle.lo);
            return VISE_OK;
        case N::ENTITY::GET_ENTITY_HEADING:
            ctx->return_count = 1u;
            ctx->returns[0] = std::bit_cast<uint32_t>(m->heading);
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_INVINCIBLE:
            if (isOtherPed) {
                m->otherInvincible = ctx->args[2] != 0u;
            }
            return VISE_OK;
        case N::WEAPON::SET_PED_INFINITE_AMMO_CLIP:
            if (isOtherPed) {
                m->otherInfAmmo = ctx->args[2] != 0u;
            }
            return VISE_OK;
        case N::VEHICLE::MODIFY_VEHICLE_TOP_SPEED:
            (isOtherVeh ? m->otherTopSpeedPct : m->topSpeedPct) = ArgF(ctx->args[2]);
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE:
            return VISE_OK;
        case N::ENTITY::DELETE_ENTITY: {
            const auto* target = reinterpret_cast<const vise::NativeHandle*>(static_cast<uintptr_t>(ctx->args[0]));
            if (target->lo == m->vehHandle.lo) {
                ++m->vehDeletes;
            } else if (m->otherVeh.valid() && target->lo == m->otherVeh.lo) {
                ++m->otherVehDeletes;
            }
            return VISE_OK;
        }
        case N::ENTITY::SET_ENTITY_HAS_GRAVITY:
            (isVeh ? m->vehEntityGravity : m->pedGravity) = ctx->args[2] != 0u;
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_GRAVITY:
            m->vehGravity = ctx->args[2] != 0u;
            return VISE_OK;
        case N::ENTITY::GET_ENTITY_ROTATION:
            PackVec3Returns(ctx, m->vehRot);
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_ROTATION:
            m->vehRot = UnpackVec3Args(ctx->args + 2);
            ++m->rotationSets;
            return VISE_OK;
        case N::WATER::GET_WATER_HEIGHT:
            if (m->hasWater) {
                *reinterpret_cast<float*>(static_cast<uintptr_t>(ctx->args[2])) = m->waterZ;
            }
            ReturnBool(ctx, m->hasWater);
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_MOD_KIT:
            return VISE_OK;
        case N::VEHICLE::_GET_PURCHASABLE_PAINT_RGB: {
            const auto item = static_cast<uint32_t>(ctx->args[0]);
            for (int i = 0; i < 3; ++i) {
                *reinterpret_cast<int32_t*>(static_cast<uintptr_t>(ctx->args[1 + i])) =
                    static_cast<int32_t>((item >> (16 - 8 * i)) & 0xFFu);
            }
            ReturnBool(ctx, true);
            return VISE_OK;
        }
        case N::VEHICLE::_GET_VEHICLE_MOD_ITEM_SLOT:
            ctx->return_count = 1u;
            ctx->returns[0] = (static_cast<uint32_t>(ctx->args[0]) >> 24u) == 2u ? vc::rage::mem::kSlotPaint2
                                                                                 : vc::rage::mem::kSlotPaint1;
            return VISE_OK;
        case N::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE: {
            const auto item = static_cast<uint32_t>(ctx->args[2]);
            if (uint32_t& slot = paintSlotOf(item); slot == 0u || !m->paintSlotSticky) {
                slot = item;
            }
            m->paintedVeh = h;
            return VISE_OK;
        }
        case N::VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE: {
            const auto item = static_cast<uint32_t>(ctx->args[2]);
            if (item == m->trackerItem) {
                m->trackerItem = 0u;
                return VISE_OK;
            }
            if (uint32_t& slot = paintSlotOf(item); slot == item) {
                slot = 0u;
            }
            return VISE_OK;
        }
        case N::VEHICLE::_IS_MOD_INSTALLED_ON_VEHICLE: {
            const auto item = static_cast<uint32_t>(ctx->args[2]);
            if (item != 0u && item == m->trackerItem) {
                ReturnBool(ctx, true);
                return VISE_OK;
            }
            ReturnBool(ctx, item != 0u && paintSlotOf(item) == item);
            return VISE_OK;
        }
        case N::VEHICLE::_GET_CURRENT_MOD_ITEM_IN_SLOT_ON_VEHICLE:
            ctx->return_count = 1u;
            if (static_cast<uint32_t>(ctx->args[2]) == vc::kSlotTracker) {
                ctx->returns[0] = m->trackerItem;
                return VISE_OK;
            }
            ctx->returns[0] = static_cast<uint32_t>(ctx->args[2]) == vc::rage::mem::kSlotPaint2 ? m->paintSlot2
                                                                                               : m->paintSlot1;
            return VISE_OK;
        case N::PLAYER::GET_PLAYER_PED:
        case N::PLAYER::PLAYER_PED_ID:
            ctx->return_count = 2u;
            if (m->playerValid) {
                ctx->returns[0] = m->pedHandle.lo;
                ctx->returns[1] = m->pedHandle.hi;
            }
            return VISE_OK;
        case N::PED::GET_VEHICLE_PED_IS_USING:
            ctx->return_count = 2u;
            if (m->inVehicle) {
                ctx->returns[0] = m->vehHandle.lo;
                ctx->returns[1] = m->vehHandle.hi;
            }
            return VISE_OK;
        case N::ENTITY::DOES_ENTITY_EXIST:
            ReturnBool(ctx, (h.lo == m->pedHandle.lo && m->playerValid) || (isVeh && (m->inVehicle || m->vehExists)) ||
                                isOtherPed || isOtherVeh);
            return VISE_OK;
        case N::ENTITY::GET_ENTITY_COORDS:
            PackVec3Returns(ctx, isVeh ? m->vehPos : m->pedPos);
            return VISE_OK;
        case N::ENTITY::GET_ENTITY_FORWARD_VECTOR:  // the SDK convention: forward = (-sin h, cos h)
            PackVec3Returns(ctx, { -std::sin(m->heading), std::cos(m->heading), 0.0f });
            return VISE_OK;
        case N::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED:
            if (!m->hasNativeCash) {
                return VISE_ERR_NOT_FOUND;
            }
            ctx->return_count = 1u;
            ctx->returns[0] = 42u;
            return VISE_OK;
        case N::INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET:
            if (!m->hasNativeCash || static_cast<int32_t>(ctx->args[0]) != 42) {
                return VISE_ERR_NOT_FOUND;
            }
            ctx->return_count = 1u;
            ctx->returns[0] = static_cast<uint64_t>(m->nativeCash);
            return VISE_OK;
        case N::ENTITY::GET_ENTITY_VELOCITY:
            PackVec3Returns(ctx, m->velocity);
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_VELOCITY:
            m->lastSetVelocity = UnpackVec3Args(ctx->args + 2);
            ++m->setVelocityCalls;
            return VISE_OK;
        case N::PLAYER::SET_MAX_WANTED_LEVEL:
            m->maxWanted = static_cast<int32_t>(ctx->args[0]);
            return VISE_OK;
        case N::PLAYER::CLEAR_PLAYER_WANTED_LEVEL:
            ++m->clearWantedCalls;
            return VISE_OK;
        case N::STREAMING::IS_MODEL_VALID:
            ReturnBool(ctx, m->modelValid);
            return VISE_OK;
        case N::STREAMING::IS_MODEL_A_VEHICLE:
            ReturnBool(ctx, m->modelVehicle);
            return VISE_OK;
        case N::STREAMING::HAS_MODEL_LOADED:
            ReturnBool(ctx, m->modelLoaded);
            return VISE_OK;
        case N::STREAMING::REQUEST_MODEL:
            ++m->modelRequests;
            return VISE_OK;
        case N::STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED:
            ++m->modelReleases;
            return VISE_OK;
        case N::ENTITY::FREEZE_ENTITY_POSITION:
            (isOtherVeh ? m->otherFrozen : m->frozen) = ctx->args[2] != 0u;
            return VISE_OK;
        case N::ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET:
        case N::ENTITY::SET_ENTITY_COORDS_NO_OFFSET:
            (isVeh ? m->vehPos : m->pedPos) = UnpackVec3Args(ctx->args + 2);
            return VISE_OK;
        case N::CAMERA::GET_GAMEPLAY_CAM_ROT:
            PackVec3Returns(ctx, { 0.0f, 0.0f, 0.0f });
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_COLLISION:
            m->collision = ctx->args[2] != 0u;
            return VISE_OK;
        case N::PED::SET_PED_CAN_RAGDOLL:
            (m->otherPed.valid() && h.lo == m->otherPed.lo ? m->otherCanRagdoll : m->canRagdoll) = ctx->args[2] != 0u;
            return VISE_OK;
        case N::PED::SET_PED_CONFIG_FLAG:
            if (static_cast<int32_t>(ctx->args[2]) == 32) {
                m->windscreenFlag = ctx->args[3] != 0u;
            } else if (static_cast<int32_t>(ctx->args[2]) == 540) {
                (m->otherPed.valid() && h.lo == m->otherPed.lo ? m->otherInfStamina : m->infStamina) =
                    ctx->args[3] != 0u;
            }
            return VISE_OK;
        case N::TASK::TASK_WARP_PED_INTO_VEHICLE:
            ++m->warpCalls;
            return VISE_OK;
        case N::PED::SET_PED_INTO_VEHICLE:
            ++m->seatCalls;
            return VISE_OK;
        case N::WEAPON::HAS_PED_GOT_WEAPON:
            ReturnBool(ctx, m->hasWeapons);
            return VISE_OK;
        case N::WEAPON::_REMOVE_PED_WEAPONS_OF_TYPE:
            ++m->removeTypeCalls;
            return VISE_OK;
        case N::WEAPON::SET_CURRENT_PED_WEAPON:
            m->equippedWeapon = static_cast<uint32_t>(ctx->args[2]);
            return VISE_OK;
        case N::MISC::SET_WEATHER_TYPE:
            m->weatherHash = static_cast<uint32_t>(ctx->args[0]);
            m->weatherNow = ctx->args[1] != 0u;
            m->weatherPersist = ctx->args[2] != 0u;
            m->weatherLockFlag = ctx->args[5] != 0u;
            return VISE_OK;
        case N::MISC::SET_CURR_WEATHER_STATE:
            m->weatherPrev = static_cast<uint32_t>(ctx->args[0]);
            m->weatherNext = static_cast<uint32_t>(ctx->args[1]);
            m->weatherFrozen = ctx->args[3] != 0u;
            ++m->weatherStateSets;
            return VISE_OK;
        case N::MISC::GET_CURR_WEATHER_STATE:
            *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(ctx->args[0])) = m->weatherPrev;
            *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(ctx->args[1])) = m->weatherNext;
            *reinterpret_cast<float*>(static_cast<uintptr_t>(ctx->args[2])) = 0.0f;
            return VISE_OK;
        case N::MISC::_SET_WEATHER_TYPE_FROZEN:
            m->weatherFrozen = ctx->args[0] != 0u;
            return VISE_OK;
        case N::MISC::CLEAR_WEATHER_TYPE_PERSIST:
            m->weatherPersist = false;
            return VISE_OK;
        case N::CLOCK::GET_CLOCK_HOURS:
            ctx->return_count = 1u;
            ctx->returns[0] = static_cast<uint64_t>(m->clockHour);
            return VISE_OK;
        case N::CLOCK::GET_CLOCK_MINUTES:
            ctx->return_count = 1u;
            ctx->returns[0] = static_cast<uint64_t>(m->clockMinute);
            return VISE_OK;
        case N::CLOCK::SET_CLOCK_TIME:
            m->clockHour = static_cast<int>(ctx->args[0]);
            m->clockMinute = static_cast<int>(ctx->args[1]);
            m->clockSkipEvent = ctx->args[3] != 0u;
            ++m->clockSets;
            return VISE_OK;
        case N::CLOCK::PAUSE_CLOCK:
            m->clockPaused = ctx->args[0] != 0u;
            return VISE_OK;
        case N::CLOCK::_IS_CLOCK_PAUSED:
            ReturnBool(ctx, m->clockPaused);
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_DOORS_LOCKED:
            m->doorLock = static_cast<int32_t>(ctx->args[2]);
            return VISE_OK;
        case N::VEHICLE::GET_VEHICLE_DOOR_LOCK_STATUS:
            ctx->return_count = 1u;
            ctx->returns[0] = static_cast<uint64_t>(m->doorLock);
            return VISE_OK;
        case N::VEHICLE::_SET_VEHICLE_NEEDS_KEYS:
            m->needsKeys = ctx->args[2] != 0u;
            return VISE_OK;
        case N::VEHICLE::_SET_VEHICLE_NEVER_UNLOCKS:
            m->neverUnlocks = ctx->args[2] != 0u;
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_ENGINE_ON:
            m->engineOn = ctx->args[2] != 0u;
            return VISE_OK;
        case N::PLAYER::_GET_PLAYER_CHARACTER_SWAP_ACTIVE:
            ReturnBool(ctx, false);
            return VISE_OK;
        case N::PLAYER::_GET_PARTNER_PED:
            ctx->return_count = 2u;
            ctx->returns[0] = m->otherPed.lo;
            ctx->returns[1] = m->otherPed.hi;
            return VISE_OK;
        case N::PLAYER::_IS_PROTAGONIST_PED_READY_FOR_SWITCH:
            ReturnBool(ctx, m->partnerReady);
            return VISE_OK;
        case N::PLAYER::_CHANGE_PLAYER_TO_PED:
            ++m->swaps;
            ReturnBool(ctx, m->swapAccepted && ctx->args[1] == m->otherPed.lo);
            return VISE_OK;
        case N::PLAYER::SET_POLICE_IGNORE_PLAYER:
            m->policeIgnore = ctx->args[2] != 0u;
            return VISE_OK;
        case N::PLAYER::SET_EVERYONE_IGNORE_PLAYER:
            m->everyoneIgnore = ctx->args[2] != 0u;
            return VISE_OK;
        case N::GRAPHICS::_SET_TIMECYCLE_MODIFIER_BY_HASH:
            m->timecycle = static_cast<uint32_t>(ctx->args[0]);
            return VISE_OK;
        case N::GRAPHICS::CLEAR_TIMECYCLE_MODIFIER:
            m->timecycle = 0u;
            ++m->timecycleClears;
            return VISE_OK;
        case N::PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG:
            m->fireAmmo = ctx->args[1] != 0u;
            return VISE_OK;
        case N::TASK::CLEAR_PED_TASKS_IMMEDIATELY:
            ++m->tasksCleared;
            return VISE_OK;
        case N::PED::IS_PED_JUMPING:
            ReturnBool(ctx, m->jumping);
            return VISE_OK;
        case N::PED::SET_PED_MOVE_RATE_OVERRIDE:
            (m->otherPed.valid() && h.lo == m->otherPed.lo ? m->otherMoveRate : m->moveRate) = ArgF(ctx->args[2]);
            ++m->moveRateCalls;
            return VISE_OK;
        case N::PLAYER::_SET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER:
            ++m->scriptedMultCalls;
            return VISE_OK;
        case N::PLAYER::_RESET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER:
            ++m->scriptedResets;
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_HEALTH:
            ++m->healthSets;
            return VISE_OK;
        case N::PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART:
            ++m->armourSets;
            return VISE_OK;
        case N::PED::_RESTORE_PED_STAMINA:
            ++m->staminaRestores;
            return VISE_OK;
        case N::PLAYER::_PLAYER_SET_INFINITE_BREATH:
            m->breathOn = ctx->args[1] != 0u;
            return VISE_OK;
        case N::PLAYER::_SET_PLAYER_SPECIAL_ABILITY_METER:
            m->specialMeter = ArgF(ctx->args[1]);
            return VISE_OK;
        case N::MISC::SET_TIME_SCALE:
            m->timeScale = ArgF(ctx->args[0]);
            return VISE_OK;
        case N::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP:
            m->vehDensityCap = ArgF(ctx->args[0]);
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME:
            m->vehDensity = ArgF(ctx->args[0]);
            ++m->vehDensityCalls;
            return VISE_OK;
        case N::VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME:
            return VISE_OK;
        case N::PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME:
            m->pedDensity = ArgF(ctx->args[0]);
            return VISE_OK;
        case N::PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME:
            m->scenarioDensity = ArgF(ctx->args[0]);
            return VISE_OK;
        case N::PED::_IS_PED_PRESSING_HORN:
            ReturnBool(ctx, m->hornPressed);
            return VISE_OK;
        case N::PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT:
            m->explosiveAmmo = ctx->args[1] != 0u;
            return VISE_OK;
        case 0x85733301156C236FULL:  // remove all weapons
            ++m->removeWeaponsCalls;
            return VISE_OK;
        case N::PLAYER::SET_PLAYER_TARGETING_MODE:
            m->targetingMode = static_cast<int>(ctx->args[0]);
            return VISE_OK;
        case N::MISC::CLEAR_AREA:
            ++m->clearAreaCalls;
            m->clearAreaRadius = ArgF(ctx->args[2]);
            m->clearAreaFlags = ctx->args[3];
            m->vehClaimedBeforeClear = m->vehMissionClaimed;
            return VISE_OK;
        case N::ENTITY::SET_ENTITY_AS_MISSION_ENTITY:
            if (isVeh) {
                m->vehMissionClaimed = ctx->args[2] != 0u;
                m->vehMissionGrab = ctx->args[3] != 0u;
            }
            return VISE_OK;
        case N::MISC::CLEAR_AREA_OF_PEDS:
            return VISE_OK;
        case N::PED::CLEAR_PED_BLOOD_DAMAGE:
            ++m->bloodCalls;
            return VISE_OK;
        case N::PED::CLEAR_PED_WETNESS:
            ++m->wetCalls;
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY:
            ++m->flipCalls;
            return VISE_OK;
        case N::VEHICLE::SET_VEHICLE_FORWARD_SPEED:
            m->lastForwardSpeed = ArgF(ctx->args[2]);
            return VISE_OK;
        case N::STREAMING::SET_FOCUS_POS_AND_VEL:
            m->focusActive = true;
            return VISE_OK;
        case N::STREAMING::CLEAR_FOCUS:
            m->focusActive = false;
            return VISE_OK;
        case N::STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS:
        case N::STREAMING::IS_LOAD_SCENE_ACTIVE:
            ReturnBool(ctx, false);
            return VISE_OK;
        case N::STREAMING::IS_LOAD_SCENE_LOADED:
        case N::STREAMING::LOAD_SCENE_START_SPHERE:
            ReturnBool(ctx, m->sceneStarts);
            return VISE_OK;
        case N::STREAMING::LOAD_SCENE_STOP:
            ++m->loadSceneStops;
            return VISE_OK;
        case N::STREAMING::REQUEST_COLLISION_AT_COORD:
            return VISE_OK;
        case N::MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD:
            ++m->groundProbes;
            if (!m->hasGround) {
                ReturnBool(ctx, false);
                return VISE_OK;
            }
            if (auto* gz = reinterpret_cast<float*>(static_cast<uintptr_t>(ctx->args[2]))) {
                *gz = m->groundZResult;
            }
            if (auto* n = reinterpret_cast<vise::game::AlignedVec3*>(static_cast<uintptr_t>(ctx->args[3]))) {
                n->x = 0.0f;
                n->y = 0.0f;
                n->z = 1.0f;
            }
            ReturnBool(ctx, true);
            return VISE_OK;
        default:
            return VISE_ERR_NOT_FOUND;
    }
}

vise_status_t VISE_CALL MockQueryCap(void*, vise_str_view_t name, int32_t* out) {
    if (!out) return VISE_ERR_INVALID_ARG;
    const std::string_view sv(name.data ? name.data : "", name.len);
    *out = (sv == "natives") ? 1 : 0;
    return VISE_OK;
}

vise_host_api_v1 MakeMockHost(MockWorld& world) {
    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.abi_major = VISE_ABI_MAJOR;
    host.abi_minor = VISE_ABI_MINOR;
    host.ctx = &world;
    host.invoke_native = &MockInvokeNative;
    host.query_capability = &MockQueryCap;
    host.log = [](void* ctx, vise_log_level_t, vise_str_view_t msg) {
        static_cast<MockWorld*>(ctx)->log.append(msg.data, msg.len).push_back('\n');
    };
    return host;
}

vc::SandboxCommand Cmd(vc::SandboxCmd type) {
    vc::SandboxCommand c{};
    c.type = type;
    return c;
}

void TestSandbox() {
    const std::vector<vc::SandboxCommand> none;

    // Wanted lock: capped and cleared every tick, cap restored once when switched off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.lockWanted = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.maxWanted == 0 && world.clearWantedCalls == 2);
        t.lockWanted = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.maxWanted == vise::game::Player::kMaxWantedLevel && world.clearWantedCalls == 2);
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::ClearWanted) }, 0.016f);
        CHECK(world.clearWantedCalls == 3);
        CHECK(sb.Snapshot().playerValid && Near3(sb.Snapshot().pos, 10.0f, 20.0f, 30.0f));
    }

    // Sprint speed: re-sent every tick (ped move rate + scripted multiplier), reset once when off,
    // and handed to a switched-to character.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.sprintMult = 2.5f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.moveRateCalls == 2 && world.scriptedMultCalls == 2 && Near(world.moveRate, 2.5f));
        world.otherPed = world.pedHandle;  // character switch
        world.otherMoveRate = world.moveRate;
        world.pedHandle = { 0xEEE555ULL, 0xFFF666ULL };
        world.moveRate = 1.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.otherMoveRate, 1.0f) && Near(world.moveRate, 2.5f));
        t.sprintMult = 1.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.moveRate, 1.0f) && world.scriptedResets == 1);
        const int calls = world.moveRateCalls;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.moveRateCalls == calls && world.scriptedResets == 1);  // reset happens once
    }

    // Super jump: a jump starts a short window of per-tick upward velocity, then a cooldown.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.superJump = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 0);
        world.jumping = true;  // takes off
        world.velocity = { 2.0f, 30.0f, 3.0f };
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 1);
        CHECK(Near(world.lastSetVelocity.z, 14.5f) && Near(world.lastSetVelocity.x, 2.7f) &&
              Near(world.lastSetVelocity.y, 22.0f));
        world.velocity = { 2.0f, 5.0f, 1.0f };  // the jump animation pulled the velocity back down
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 2 && Near(world.lastSetVelocity.z, 14.5f) && Near(world.lastSetVelocity.x, 2.0f));
        sb.Tick(&host, 0u, t, none, 0.3f);  // window over, no new edge
        CHECK(world.setVelocityCalls == 2);
        world.jumping = false;
        world.velocity = {};
        sb.Tick(&host, 0u, t, none, 1.0f);
        world.jumping = true;  // second jump after the cooldown
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 3);
        world.jumping = false;  // velocity-edge fallback when the jump query reports nothing
        sb.Tick(&host, 0u, t, none, 1.0f);
        world.velocity = { 0.0f, 0.0f, 3.0f };
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 4);
        t.superJump = false;  // turning it off stops the boost immediately
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.setVelocityCalls == 4);
        t.superJump = true;
        world.velocity = {};
        world.inVehicle = true;  // never in a vehicle
        world.jumping = true;
        sb.Tick(&host, 0u, t, none, 1.0f);
        CHECK(world.setVelocityCalls == 4);
    }

    // Vehicle spawn: unknown models are refused; a missing engine spawner fails soft.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxCommand spawn = Cmd(vc::SandboxCmd::SpawnVehicle);
        spawn.text = "  ";
        sb.Tick(&host, 0u, {}, { spawn }, 0.016f);
        CHECK(sb.Snapshot().status == "Type a vehicle model name first");
        spawn.text = "nosuchcar";
        sb.Tick(&host, 0u, {}, { spawn }, 0.016f);
        CHECK(sb.Snapshot().status == "Unknown vehicle model: nosuchcar" && world.modelRequests == 0);

        world.modelValid = world.modelVehicle = true;
        sb.Tick(&host, 0u, {}, { spawn }, 0.016f);
        CHECK(world.modelRequests == 1 && sb.Snapshot().busy);
        sb.Tick(&host, 0u, {}, { spawn }, 0.2f);  // second request while pending is refused
        CHECK(world.modelRequests == 1);
        world.modelLoaded = true;
        sb.Tick(&host, 0u, {}, none, 0.2f);
        CHECK(sb.Snapshot().status == "Vehicle spawner unavailable in this game build");
        CHECK(!sb.Snapshot().busy && world.modelReleases == 1);

        world.modelLoaded = false;
        sb.Tick(&host, 0u, {}, { spawn }, 0.016f);
        for (int i = 0; i < 20; ++i) {
            sb.Tick(&host, 0u, {}, none, 1.0f);
        }
        CHECK(sb.Snapshot().status == "Vehicle spawn timed out: nosuchcar" && world.modelReleases == 2);
    }

    // Vehicle-only commands need a vehicle; teleport streams in, then places on the target.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::RepairVehicle) }, 0.016f);
        CHECK(sb.Snapshot().status == "Get in a vehicle first");

        vc::SandboxCommand tp = Cmd(vc::SandboxCmd::TeleportTo);
        tp.pos[0] = 1000.0f;
        tp.pos[1] = -2000.0f;
        tp.pos[2] = 55.0f;
        sb.Tick(&host, 0u, {}, { tp }, 0.016f);
        CHECK(world.frozen && sb.Snapshot().busy);
        sb.Tick(&host, 0u, {}, none, 0.1f);
        CHECK(!world.frozen && !world.focusActive && !sb.Snapshot().busy);
        CHECK(Near(world.pedPos.x, 1000.0f) && Near(world.pedPos.y, -2000.0f) && Near(world.pedPos.z, 55.0f));
        CHECK(world.groundProbes == 0);  // saved locations keep their exact height

        world.playerValid = false;
        sb.Tick(&host, 0u, {}, { tp }, 0.016f);
        CHECK(sb.Snapshot().status == "Player not available yet" && !sb.Snapshot().playerValid);
    }

    // Paint matching prefers the requested slot, then falls back to the closest colour anywhere.
    const std::vector<vc::rage::mem::PaintItem> paints = {
        { 1u, vc::rage::mem::kSlotPaint1, 250, 0, 0 },
        { 2u, vc::rage::mem::kSlotPaint1, 0, 0, 250 },
        { 3u, vc::rage::mem::kSlotPaint2, 240, 10, 10 },
    };
    CHECK(vc::rage::mem::ClosestPaint(paints, 255, 0, 0, vc::rage::mem::kSlotPaint1) == 1u);
    CHECK(vc::rage::mem::ClosestPaint(paints, 0, 0, 255, vc::rage::mem::kSlotPaint2) == 3u);
    CHECK(vc::rage::mem::ClosestPaint(paints, 0, 0, 255, 0x12345678u) == 2u);
    CHECK(vc::rage::mem::ClosestPaint({}, 0, 0, 0, vc::rage::mem::kSlotPaint1) == 0u);
}

void TestWaypointsPersistence() {
    const std::filesystem::path dir = TempDir(L"leonidatrainer_wp_tests");
    const std::filesystem::path path = vc::GetWaypointsPath(dir);
    CHECK(vc::LoadWaypoints(path).empty());

    std::vector<vc::Waypoint> wps = {
        { "Beach Front", 123.45f, -678.9f, 25.5f, 45.0f },
        { "Downtown Roof", -500.0f, 900.25f, 180.0f, -135.0f },
    };
    CHECK(vc::SaveWaypoints(path, wps));
    CHECK(!std::filesystem::exists(path.wstring() + L".tmp"));

    const std::vector<vc::Waypoint> loaded = vc::LoadWaypoints(path);
    CHECK(loaded.size() == 2);
    if (loaded.size() == 2) {
        CHECK(loaded[0].name == wps[0].name && Near(loaded[0].x, wps[0].x) && Near(loaded[0].heading, 45.0f));
        CHECK(loaded[1].name == wps[1].name && Near(loaded[1].z, wps[1].z) && Near(loaded[1].heading, -135.0f));
    }
    std::filesystem::remove_all(dir);
}

// The data dir lives under LOCALAPPDATA and is seeded once from a copy beside the .asi, which is never written.
void TestSuiteDataDir() {
    const std::filesystem::path root = TempDir(L"leonidatrainer_tests_lad");
    const std::filesystem::path game = TempDir(L"leonidatrainer_tests_game");
    wchar_t saved[MAX_PATH]{};
    const DWORD had = GetEnvironmentVariableW(L"LOCALAPPDATA", saved, MAX_PATH);
    SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
    WriteText(game / L"LeonidaTrainer.ini", "[hud]\nopacity=70\n");
    const std::filesystem::path p = ltcore::DataFile(game, L"Leonida Trainer", L"LeonidaTrainer.ini");
    CHECK(p == root / L"Leonida Trainer" / L"LeonidaTrainer.ini" && std::filesystem::exists(p));
    CHECK(vc::LoadOrCreateConfig(p.parent_path()).opacityPct == 70);  // old settings carried over
    WriteText(game / L"LeonidaTrainer.ini", "[hud]\nopacity=40\n");
    CHECK(ltcore::DataFile(game, L"Leonida Trainer", L"LeonidaTrainer.ini") == p);
    CHECK(vc::LoadOrCreateConfig(p.parent_path()).opacityPct == 70);  // seeded once, then the data copy wins
    CHECK(ltcore::DataFile(game, L"Leonida Trainer", L"LeonidaTrainerWaypoints.ini").parent_path() == p.parent_path() &&
          !std::filesystem::exists(p.parent_path() / L"LeonidaTrainerWaypoints.ini"));  // nothing to seed, nothing created
    SetEnvironmentVariableW(L"LOCALAPPDATA", had ? saved : nullptr);
}

void TestConfig() {
    CHECK(vc::ParseKey(L"w") == 'W');
    CHECK(vc::ParseKey(L"F2") == VK_F2);
    CHECK(vc::ParseKey(L"f24") == VK_F24);
    CHECK(vc::ParseKey(L"F25") == 0);
    CHECK(vc::ParseKey(L"space") == VK_SPACE);
    CHECK(vc::ParseKey(L"Alt") == VK_MENU);
    CHECK(vc::ParseKey(L"Insert") == VK_INSERT);
    CHECK(vc::ParseKey(L"+") == VK_OEM_PLUS && vc::ParseKey(L"Minus") == VK_OEM_MINUS);
    CHECK(vc::ParseKey(L"[") == VK_OEM_4 && vc::ParseKey(L"RBracket") == VK_OEM_6);
    CHECK(vc::ParseKey(L"0x41") == 'A');
    CHECK(vc::ParseKey(L"bogus") == 0);
    CHECK(vc::ParseKey(L"") == 0);

    const std::filesystem::path dir = TempDir(L"leonidatrainer_tests");
    const vc::Config c = vc::LoadOrCreateConfig(dir);
    const vc::Config d{};
    CHECK(std::filesystem::exists(vc::GetIniPath(dir)) && vc::GetIniPath(dir).filename() == L"LeonidaTrainer.ini");
    CHECK(Near(c.menuScale, 1.20f) && Near(c.menuScale, d.menuScale));
    // F7 toggles the menu, Ctrl+Shift+N noclip; RB + X on the pad.
    CHECK(c.controls.keyToggleMenu == VK_F7 && c.controls.keyNoclip == 'N' && c.controls.noclipMods == 3 &&
          c.controls.padChordMod == 0x0200 &&
          c.controls.padToggleMenu == 0x4000);
    CHECK(c == d);  // a freshly written INI loads back as the defaults

    // A hand-edited scale is clamped to the range the Settings row and the layout use, never wider.
    WritePrivateProfileStringW(L"hud", L"menu_scale", L"9.0", vc::GetIniPath(dir).c_str());
    CHECK(Near(vc::LoadOrCreateConfig(dir).menuScale, vc::kScaleMax));
    WritePrivateProfileStringW(L"hud", L"menu_scale", L"0.10", vc::GetIniPath(dir).c_str());
    CHECK(Near(vc::LoadOrCreateConfig(dir).menuScale, vc::kScaleMin));

    vc::Config custom = c;
    custom.controls.keyToggleMenu = VK_F6;
    custom.controls.padChordMod = 0x0100;     // LB
    custom.controls.padToggleMenu = 0x2000;   // B
    CHECK(vc::SaveConfig(dir, custom));
    const vc::Config reloaded = vc::LoadOrCreateConfig(dir);
    CHECK(reloaded.controls.keyToggleMenu == VK_F6 && reloaded.controls.padChordMod == 0x0100 &&
          reloaded.controls.padToggleMenu == 0x2000);

    // Every Settings field survives a save / load round trip.
    {
        const std::filesystem::path dir2 = TempDir(L"leonidatrainer_tests_cfg");
        vc::Config s{};
        s.menuScale = 1.15f;
        s.opacityPct = 70;
        s.visibleRows = 12;
        s.position = 3;
        s.offsetX = -40;
        s.offsetY = 90;
        s.showBanner = false;
        s.showFooter = false;
        s.controls.keyToggleMenu = VK_F9;
        s.controls.keyNoclip = 'N';
        vc::ApplyPadCombo(s.controls, 1);
        vc::ApplyThemePreset(s.theme, 1);
        s.theme.primary[1] = 15;  // a tweaked channel makes the theme Custom
        s.theme.preset = vc::kThemeCustom;
        s.startOpen = true;
        s.startGodMode = true;
        s.spawnInside = false;
        s.despawnPrevious = false;
        s.noclipSpeed = 2.5f;
        s.sprintMax = 2.5f;
        CHECK(vc::SaveConfig(dir2, s));
        const vc::Config back = vc::LoadOrCreateConfig(dir2);
        CHECK(back == s);
        CHECK(vc::PadComboIndex(back.controls) == 1);
        // The saved key carries a human-readable label next to its VK code.
        CHECK(vc::ReadIniString(vc::GetIniPath(dir2).wstring(), L"controls", L"key_toggle_menu") == L"0x78");
        wchar_t raw[64]{};
        GetPrivateProfileStringW(L"controls", L"key_toggle_menu", L"", raw, 64, vc::GetIniPath(dir2).c_str());
        CHECK(std::wstring(raw).find(L"F9") != std::wstring::npos);

        // Out-of-range values clamp instead of breaking the overlay.
        WritePrivateProfileStringW(L"hud", L"opacity", L"5", vc::GetIniPath(dir2).c_str());
        WritePrivateProfileStringW(L"hud", L"visible_rows", L"99", vc::GetIniPath(dir2).c_str());
        WritePrivateProfileStringW(L"theme", L"primary", L"300,1,2", vc::GetIniPath(dir2).c_str());
        const vc::Config clamped = vc::LoadOrCreateConfig(dir2);
        CHECK(clamped.opacityPct == vc::kOpacityMin && clamped.visibleRows == vc::kRowsMax);
        CHECK(clamped.theme.primary[0] == 255 && clamped.theme.primary[1] == 42);  // malformed colour -> default

        // Presets: a named preset copies its colours, Custom keeps the current ones.
        vc::ThemeConfig th{};
        vc::ApplyThemePreset(th, 2);
        CHECK(th.preset == 2 && th.primary[2] == 235);
        th.primary[0] = 7;
        vc::ApplyThemePreset(th, vc::kThemeCustom);
        CHECK(th.primary[0] == 7);
        CHECK(vc::PadComboIndex(vc::ControlsConfig{}) == 0);
        vc::ControlsConfig off{};
        vc::ApplyPadCombo(off, 3);
        CHECK(off.padChordMod == 0 && off.padToggleMenu == 0 && vc::PadComboIndex(off) == 3);
        vc::Config noPad{};
        noPad.controls = off;
        CHECK(vc::SaveConfig(dir2, noPad));
        CHECK(vc::PadComboIndex(vc::LoadOrCreateConfig(dir2).controls) == 3);  // Disabled stays disabled

        WritePrivateProfileStringW(L"hud", L"menu_scale", L"nan", vc::GetIniPath(dir2).c_str());
        CHECK(Near(vc::LoadOrCreateConfig(dir2).menuScale, vc::Config{}.menuScale));

        std::filesystem::remove_all(dir2);
    }

    // Friendly VK / XInput display names
    CHECK(vc::FriendlyKeyName(VK_SPACE) == L"Space" &&
          vc::FriendlyKeyName(VK_LCONTROL) == L"Left Ctrl" &&
          vc::FriendlyKeyName(VK_LSHIFT) == L"LShift" &&
          vc::FriendlyKeyName(VK_F2) == L"F2");
    CHECK(vc::FriendlyPadName(0x0100) == L"LB" &&
          vc::FriendlyPadName(0x8000) == L"Y" &&
          vc::FriendlyPadName(0x0040) == L"LS");

    std::filesystem::remove_all(dir);
}

// A mock VISE host: records the tick it is handed so the test can fire it.
vise_tick_fn g_mockTick = nullptr;
bool g_mockUnregistered = false;
float g_mockDt = 0.0f;
const vise_host_api_v1* g_mockSeenHost = nullptr;

void TestRuntimeDetection() {
    CHECK(std::string_view(vc::DetectRuntime().Name()) == "Standalone ASI");

    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.abi_major = VISE_ABI_MAJOR;
    host.abi_minor = VISE_ABI_MINOR;
    host.register_tick = [](void*, vise_tick_fn fn, void*, vise_handle_t* out) -> vise_status_t {
        g_mockTick = fn;
        *out = { 1u, 1u };
        return VISE_OK;
    };
    host.unregister_tick = [](void*, vise_handle_t h) -> vise_status_t {
        g_mockUnregistered = h.id == 1u;
        return VISE_OK;
    };
    vise_plugin_info_v1 info{};

    // A host without natives is accepted but leaves us standalone.
    CHECK(vise_plugin_init(&host, &info) == VISE_OK);
    CHECK(std::string_view(vc::DetectRuntime().Name()) == "Standalone ASI");

    host.invoke_native = [](void*, uint64_t, vise_native_ctx_v1*) -> vise_status_t { return VISE_ERR_NOT_FOUND; };
    host.abi_major = VISE_ABI_MAJOR + 1;
    CHECK(vise_plugin_init(&host, &info) == VISE_ERR_ABI_MISMATCH);
    host.abi_major = VISE_ABI_MAJOR;
    CHECK(vise_plugin_init(&host, nullptr) == VISE_ERR_INVALID_ARG);

    CHECK(vise_plugin_init(&host, &info) == VISE_OK);
    CHECK(std::string_view(info.name.data, info.name.len) == "Leonida Trainer");
    vc::IGameBackend& backend = vc::DetectRuntime();
    CHECK(std::string_view(backend.Name()) == "VISE");

    g_mockTick(nullptr, 0.5);  // before Start: dropped
    CHECK(g_mockSeenHost == nullptr);
    backend.Start([](const vise_host_api_v1* h, float dt) {
        g_mockSeenHost = h;
        g_mockDt = dt;
    });
    CHECK(backend.Status().state == vc::rage::RuntimeStatus::State::Attached);
    g_mockTick(nullptr, 0.5);
    CHECK(g_mockSeenHost == &host && Near(g_mockDt, 0.5f));

    vise_plugin_shutdown(&host);
    CHECK(g_mockUnregistered);
    CHECK(std::string_view(vc::DetectRuntime().Name()) == "Standalone ASI");
}

void TestMenuNavTracker() {
    vc::MenuNavTracker tr;

    // Keyboard Down rising edge fires immediately, then waits for initial delay (0.32s) before repeating.
    vc::MenuRawHardware hw{};
    hw.keyDown = true;
    vc::MenuInput m = tr.Update(hw, 0.016f);
    CHECK(m.navY == 1 && m.adjustX == 0);

    // Still held during initial delay: no repeat yet.
    int firesDuringDelay = 0;
    for (int i = 0; i < 15; ++i) { // 15 * 0.016 = 0.24s < 0.32s
        firesDuringDelay += tr.Update(hw, 0.016f).navY;
    }
    CHECK(firesDuringDelay == 0);

    // Continuing to hold past 0.32s triggers hold-to-repeat.
    int repeatFires = 0;
    for (int i = 0; i < 20; ++i) { // +0.32s more
        repeatFires += tr.Update(hw, 0.016f).navY;
    }
    CHECK(repeatFires >= 2);

    // Release resets state; next D-Pad Up press fires immediately on rising edge.
    hw = {};
    CHECK(tr.Update(hw, 0.016f).navY == 0);
    hw.padButtons = 0x0001u; // XINPUT_GAMEPAD_DPAD_UP
    CHECK(tr.Update(hw, 0.016f).navY == -1);

    // D-Pad Right fires immediately and accelerates adjustAccel while held.
    hw = {};
    hw.padButtons = 0x0008u; // XINPUT_GAMEPAD_DPAD_RIGHT
    m = tr.Update(hw, 0.016f);
    CHECK(m.adjustX == 1 && Near(m.adjustAccel, 1.0f));
    for (int i = 0; i < 30; ++i) {
        m = tr.Update(hw, 0.016f);
    }
    CHECK(m.adjustAccel > 1.5f);

    // Edge-triggered A / B / X / Y and Enter / Backspace / Delete fire once per press.
    tr.Reset();
    hw = {};
    hw.keyEnter = true;
    CHECK(tr.Update(hw, 0.016f).select);
    CHECK(!tr.Update(hw, 0.016f).select);

    hw = {};
    hw.padButtons = 0x2000u; // B
    CHECK(tr.Update(hw, 0.016f).back);
    CHECK(!tr.Update(hw, 0.016f).back);

    // RB + X is the menu toggle chord: X is not "reset", and RB does not switch tab on release.
    tr.Reset();
    hw = {};
    hw.padButtons = 0x0200u; // RB
    CHECK(tr.Update(hw, 0.016f).tab == 0);
    hw.padButtons = 0x0200u | 0x4000u; // RB + X
    m = tr.Update(hw, 0.016f);
    CHECK(!m.resetOrDelete && !m.select && !m.back && m.tab == 0);
    hw = {};
    CHECK(tr.Update(hw, 0.016f).tab == 0);

    // A bumper tapped alone switches tab on release; Q / E switch on press.
    hw.padButtons = 0x0200u;
    CHECK(tr.Update(hw, 0.016f).tab == 0);
    hw = {};
    CHECK(tr.Update(hw, 0.016f).tab == 1);
    hw.padButtons = 0x0100u; // LB
    CHECK(tr.Update(hw, 0.016f).tab == 0);
    hw = {};
    CHECK(tr.Update(hw, 0.016f).tab == -1);
    hw.keyTabNext = true;
    CHECK(tr.Update(hw, 0.016f).tab == 1);
    CHECK(tr.Update(hw, 0.016f).tab == 0);
    hw = {};
    hw.keyTabPrev = true;
    CHECK(tr.Update(hw, 0.016f, true).tab == 0); // typing a name: Q is a letter

    // textInputActive blocks keyboard arrows/Enter but still allows controller D-Pad & A.
    tr.Reset();
    hw = {};
    hw.keyDown = true;
    hw.keyEnter = true;
    m = tr.Update(hw, 0.016f, true);
    CHECK(m.navY == 0 && !m.select);
    hw.padButtons = 0x0002u | 0x1000u; // D-Pad Down + A
    m = tr.Update(hw, 0.016f, true);
    CHECK(m.navY == 1 && m.select);

    // Buttons already held as the menu opens (B, Backspace, A, RB of the chord) do nothing until
    // released: a held B must not close the menu the frame it opens.
    tr.Reset();
    tr.ignoreHeld = true;
    hw = {};
    hw.padButtons = 0x2000u | 0x1000u | 0x0200u | 0x4000u; // B + A + RB + X
    hw.keyBack = true;
    m = tr.Update(hw, 0.016f);
    CHECK(!m.back && !m.select && !m.resetOrDelete && m.tab == 0);
    m = tr.Update(hw, 0.016f);
    CHECK(!m.back && !m.select && !m.resetOrDelete && m.tab == 0);
    hw = {};
    CHECK(tr.Update(hw, 0.016f).tab == 0); // releasing the chord's RB is not a tab switch
    hw.padButtons = 0x2000u;
    CHECK(tr.Update(hw, 0.016f).back);     // a fresh press works

    // Esc, Backspace and Numpad 0 are Back (Esc only reaches the game while the menu is closed).
    CHECK(vc::IsBackVk(VK_ESCAPE) && vc::IsBackVk(VK_BACK) && vc::IsBackVk(VK_NUMPAD0));
    CHECK(!vc::IsBackVk(VK_RETURN) && !vc::IsBackVk(VK_F8));

    // Alt guard: the toggle key is ignored while Alt is held, so Alt+F4 / Alt+F8 reach Windows.
    CHECK(vc::ToggleKeyActive(VK_F8, VK_F8, false));
    CHECK(!vc::ToggleKeyActive(VK_F8, VK_F8, true));
    CHECK(!vc::ToggleKeyActive(VK_F8, VK_F4, false) && !vc::ToggleKeyActive(0, 0, false));

    // Left/Right cycles categories only on rows that do not own the arrows (weather, steppers, sliders).
    CHECK(vc::LeftRightCyclesTabs(false, false));
    CHECK(!vc::LeftRightCyclesTabs(true, false) && !vc::LeftRightCyclesTabs(false, true));
}

void TestPadChordLatch() {
    constexpr uint16_t kRB = 0x0200u, kX = 0x4000u, kA = 0x1000u;
    vc::PadChordLatch l;
    CHECK(l.Filter(kRB, kRB, kX) == kRB);                // RB alone passes through
    CHECK(l.Filter(kRB | kA, kRB, kX) == (kRB | kA));    // other buttons with RB pass through
    CHECK(l.Filter(kRB | kX, kRB, kX) == kRB);           // the toggling press is consumed...
    CHECK(l.Filter(kRB | kX, kRB, kX) == kRB);           // ...until X is released
    CHECK(l.Filter(kX, kRB, kX) == 0);                   // even if RB is let go first
    CHECK(l.Filter(0, kRB, kX) == 0);
    CHECK(l.Filter(kX, kRB, kX) == kX);                  // X alone reaches the game
    CHECK(l.Filter(kX | kRB, kRB, kX) == (kX | kRB));    // X held before RB is not a toggle
    CHECK(l.Filter(0, kRB, kX) == 0);
}

void TestKeyNames() {
    const uint32_t keys[] = { 'A', 'Z', '0', VK_F1, VK_F12, VK_F24, VK_SPACE, VK_INSERT, VK_OEM_PLUS, VK_OEM_MINUS,
                              VK_OEM_4, VK_OEM_6, VK_UP, VK_TAB, VK_SHIFT, VK_CONTROL, VK_MENU, VK_OEM_COMMA, VK_NUMPAD5 };
    for (const uint32_t vk : keys) {
        CHECK(vc::ParseKey(vc::KeyName(vk)) == vk);
    }
    CHECK(vc::KeyName(VK_F2) == L"F2" && vc::KeyName(VK_INSERT) == L"Insert" && vc::KeyName(VK_CONTROL) == L"Ctrl");
}

} // namespace

// ------------------------------------------------------------------ Sandbox feature additions

void TestSandboxAdditions() {
    const std::vector<vc::SandboxCommand> none;

    // Defaults.
    {
        const vc::SandboxToggles d{};
        CHECK(d.spawnInside && d.despawnPrevious);
        CHECK(!d.noRagdoll && !d.noclip && !d.instantBrake && !d.explosiveAmmo);
        CHECK(Near(d.sprintMax, 4.0f) && Near(d.noclipSpeed, 1.0f));
        CHECK(Near(d.timeScale, 1.0f) && Near(d.trafficDensity, 1.0f) && Near(d.pedDensity, 1.0f));
    }

    // Clamped ranges: 0.1x - 1.0x time scale (the engine caps it at 1x), 0x - 2x densities, NaN falls back to 1x.
    {
        vc::SandboxToggles t{};
        t.timeScale = 5.0f;
        t.trafficDensity = 9.0f;
        t.pedDensity = -3.0f;
        vc::ClampToggles(t);
        CHECK(Near(t.timeScale, 1.0f) && Near(t.trafficDensity, 2.0f) && Near(t.pedDensity, 0.0f));
        t.timeScale = 0.0f;
        vc::ClampToggles(t);
        CHECK(Near(t.timeScale, 0.1f));
        t.timeScale = std::nanf("");
        t.trafficDensity = std::nanf("");
        vc::ClampToggles(t);
        CHECK(Near(t.timeScale, 1.0f) && Near(t.trafficDensity, 1.0f));
        CHECK(Near(vc::kTimeScaleMin, 0.1f) && Near(vc::kTimeScaleMax, 1.0f) && Near(vc::kDensityMin, 0.0f) &&
              Near(vc::kDensityMax, 2.0f));
    }

    // Time scale: forced into range while on, reset to 1x once when off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.timeScale = 7.0f;  // out of range: clamped to 1x by the sandbox itself, so nothing is sent
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.timeScale, 1.0f));
        t.timeScale = 0.25f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.timeScale, 0.25f));
        t.timeScale = 1.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.timeScale, 1.0f));
    }

    // Densities: re-sent every tick while off-default; the vehicle cap rises above 1x and is restored.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehDensityCalls == 0 && world.pedDensity < 0.0f);
        t.trafficDensity = 2.0f;
        t.pedDensity = 2.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehDensityCalls == 2 && Near(world.vehDensity, 2.0f) && Near(world.vehDensityCap, 2.0f));
        CHECK(Near(world.pedDensity, 2.0f) && Near(world.scenarioDensity, 1.0f));  // scenario can only thin
        t.pedDensity = 0.5f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.pedDensity, 0.5f) && Near(world.scenarioDensity, 0.5f));
        t.trafficDensity = 1.0f;
        t.pedDensity = 1.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehDensityCalls == 3 && Near(world.vehDensityCap, 1.0f));
    }

    // No ragdoll / seatbelt: applied while on, defaults restored when switched off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.noRagdoll = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.canRagdoll && !world.windscreenFlag);
        t.noRagdoll = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.canRagdoll && world.windscreenFlag);

        // Switching character hands the toggle to the new ped and restores the old one.
        t.noRagdoll = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        world.otherPed = world.pedHandle;
        world.otherCanRagdoll = world.canRagdoll;
        world.pedHandle = { 0xEEE555ULL, 0xFFF666ULL };
        world.canRagdoll = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.otherCanRagdoll && !world.canRagdoll);
    }

    // God Mode locks every stat each tick and hands the stamina flag to a switched-to character.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.invincible = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.healthSets == 1 && world.armourSets == vise::game::Ped::kArmourZoneCount);
        CHECK(world.staminaRestores == 1 && world.infStamina && world.breathOn && Near(world.specialMeter, 1.0f));
        sb.Tick(&host, 0u, t, none, 0.016f);  // re-applied on every tick
        CHECK(world.healthSets == 2 && world.staminaRestores == 2);

        world.otherPed = world.pedHandle;  // character switch
        world.otherInfStamina = world.infStamina;
        world.pedHandle = { 0xEEE555ULL, 0xFFF666ULL };
        world.infStamina = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.infStamina && !world.otherInfStamina && world.healthSets == 3);

        t.invincible = false;  // off: the flag and breath lock are released
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.infStamina && !world.breathOn && world.healthSets == 3);
    }

    // Noclip: the entity is frozen without collision and moves along the camera; released when off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.noclip = true;
        vc::NoclipInput in{};
        in.forward = 1.0f;
        sb.SetNoclipInput(in);
        sb.Tick(&host, 0u, t, none, 0.1f);
        CHECK(world.frozen && !world.collision);
        CHECK(Near(world.pedPos.x, 10.0f) && Near(world.pedPos.y, 20.0f + vc::kNoclipSpeed * 0.1f) &&
              Near(world.pedPos.z, 30.0f));
        in.boost = true;
        sb.SetNoclipInput(in);
        const float y = world.pedPos.y;
        sb.Tick(&host, 0u, t, none, 0.1f);
        CHECK(Near(world.pedPos.y - y, vc::kNoclipSpeed * vc::kNoclipBoostFactor * 0.1f));
        // A short teleport while flying must not unfreeze the noclip entity.
        vc::SandboxCommand tp = Cmd(vc::SandboxCmd::TeleportTo);
        tp.pos[0] = world.pedPos.x + 3.0f;
        tp.pos[1] = world.pedPos.y;
        tp.pos[2] = world.pedPos.z;
        sb.Tick(&host, 0u, t, { tp }, 0.1f);
        CHECK(world.frozen && !world.collision);
        t.noclip = false;
        sb.Tick(&host, 0u, t, none, 0.1f);
        CHECK(!world.frozen && world.collision);
    }

    // Noclip step math.
    {
        const vise::Vec3 o{ 0.0f, 0.0f, 0.0f };
        const vise::Vec3 north{ 0.0f, 1.0f, 0.0f };
        const vc::NoclipInput fwd{ 1.0f, 0.0f, 0.0f, false };
        CHECK(Near(vc::NoclipStep(o, north, fwd, 0.1f).y, 0.9f));
        CHECK(Near(vc::NoclipStep(o, north, { 0.0f, 1.0f, 0.0f, false }, 0.1f).x, 0.9f));  // right of north
        CHECK(Near(vc::NoclipStep(o, north, { 0.0f, 0.0f, 1.0f, false }, 0.1f).z, 0.9f));
        CHECK(Near(vc::NoclipStep(o, north, { 5.0f, 0.0f, 0.0f, false }, 0.1f).y, 0.9f));  // input clamped
        CHECK(Near(vc::NoclipStep(o, { 0.0f, 0.0f, 0.0f }, fwd, 0.1f).y, 0.9f));           // degenerate camera
        const vise::Vec3 pitched = vc::NoclipStep(o, { 0.0f, 0.6f, 0.8f }, fwd, 0.1f);     // pitch up climbs
        CHECK(pitched.z > 0.5f && pitched.y > 0.4f);
        const vise::Vec3 bad{ std::nanf(""), 0.0f, 0.0f };
        CHECK(!std::isfinite(vc::NoclipStep(bad, north, fwd, 0.1f).x));  // untouched, never "repaired"
    }

    // Instant brake: a toggle that holds the driven vehicle at 0 forward speed every tick until switched off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.instantBrake = true;
        sb.Tick(&host, 0u, t, none, 0.016f);  // on foot: nothing to brake
        CHECK(Near(world.lastForwardSpeed, -1.0f));
        world.inVehicle = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.lastForwardSpeed, 0.0f));
        world.lastForwardSpeed = 9.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);  // clamped again on every tick
        CHECK(Near(world.lastForwardSpeed, 0.0f));
        t.instantBrake = false;
        world.lastForwardSpeed = 9.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.lastForwardSpeed, 9.0f));
    }

    // Spawn Inside: the player is seated as driver and the seating is retried until the game reports them inside.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, none, 0.016f);
        world.vehExists = true;
        sb.SeatPlayerIn(&host, world.vehHandle);
        CHECK(world.warpCalls == 1 && sb.Snapshot().busy == false);  // busy is refreshed on the next tick
        sb.Tick(&host, 0u, {}, none, 0.1f);
        // Only the warp task: SET_PED_INTO_VEHICLE next to it would cancel the warp.
        CHECK(sb.Snapshot().busy && world.warpCalls == 1 && world.seatCalls == 0);
        world.inVehicle = world.entering = true;  // "using" the vehicle is not the same as sitting in it
        sb.Tick(&host, 0u, {}, none, 1.0f);
        CHECK(sb.Snapshot().busy && world.warpCalls == 2 && world.seatCalls == 0);  // retried after a second
        world.entering = false;  // the game now agrees
        sb.Tick(&host, 0u, {}, none, 0.1f);
        sb.Tick(&host, 0u, {}, none, 0.1f);
        CHECK(!sb.Snapshot().busy);
        CHECK(world.log.find("Leonida Trainer seat: player inside vehicle") != std::string::npos);
        const int warped = world.warpCalls;
        sb.Tick(&host, 0u, {}, none, 1.0f);
        CHECK(world.warpCalls == warped && world.seatCalls == 0);  // done: no more retries

        // A vehicle that never accepts the player: give up after the timeout, with an honest status.
        MockWorld stuck{};
        const vise_host_api_v1 host2 = MakeMockHost(stuck);
        vc::Sandbox sb2;
        sb2.Tick(&host2, 0u, {}, none, 0.016f);
        sb2.SeatPlayerIn(&host2, stuck.vehHandle);  // vehicle does not exist yet: nothing starts
        CHECK(stuck.warpCalls == 0);
        stuck.vehExists = true;
        sb2.SeatPlayerIn(&host2, stuck.vehHandle);
        for (int i = 0; i < 45; ++i) {
            sb2.Tick(&host2, 0u, {}, none, 0.1f);
        }
        CHECK(!sb2.Snapshot().busy && sb2.Snapshot().status == "Spawned, but could not seat the player");
        CHECK(stuck.seatCalls == 1 && stuck.warpCalls >= 3);  // the direct seat only once, late
        CHECK(stuck.log.find("Leonida Trainer seat: gave up") != std::string::npos);
    }

    // Weather applies at once and persists (SET_WEATHER_TYPE replaces the legacy _NOW / _NOW_PERSIST natives).
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxCommand w = Cmd(vc::SandboxCmd::SetWeather);
        w.a = 1;
        sb.Tick(&host, 0u, {}, { w }, 0.016f);
        CHECK(world.weatherHash == vc::kWeathers[1].hash && world.weatherNow && world.weatherPersist);
        CHECK(world.weatherNext == vc::kWeathers[1].hash && world.weatherPrev == vc::kWeathers[1].hash);
        CHECK(!world.weatherLockFlag && !world.weatherFrozen);  // no lock: the game may move on later
        CHECK(world.log.find("Leonida Trainer weather: set") != std::string::npos);
        w.a = 99;  // out of range: unchanged
        sb.Tick(&host, 0u, {}, { w }, 0.016f);
        CHECK(world.weatherHash == vc::kWeathers[1].hash);
    }

    // Lock Weather: freezes the pick and puts it back when the game's weather script changes it.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        world.weatherPrev = world.weatherNext = vc::kWeathers[2].hash;
        t.lockWeather = true;
        sb.Tick(&host, 0u, t, {}, 0.016f);  // nothing picked yet: holds the current weather
        CHECK(world.weatherFrozen && world.weatherLockFlag && world.weatherNext == vc::kWeathers[2].hash);
        vc::SandboxCommand w = Cmd(vc::SandboxCmd::SetWeather);
        w.a = 4;
        sb.Tick(&host, 0u, t, { w }, 0.016f);
        CHECK(world.weatherNext == vc::kWeathers[4].hash && world.weatherFrozen);
        world.weatherPrev = world.weatherNext = vc::kWeathers[0].hash;  // the game moves it
        const int sets = world.weatherStateSets;
        sb.Tick(&host, 0u, t, {}, 1.0f);
        CHECK(world.weatherStateSets == sets);  // checked every 2 s, not every tick
        sb.Tick(&host, 0u, t, {}, 1.1f);
        CHECK(world.weatherNext == vc::kWeathers[4].hash && world.weatherStateSets == sets + 1);
        CHECK(world.log.find("weather: the game moved it") != std::string::npos);
        for (int i = 0; i < 100; ++i) {  // a game that keeps fighting back cannot flood the log
            world.weatherPrev = world.weatherNext = vc::kWeathers[0].hash;
            sb.Tick(&host, 0u, t, {}, 2.1f);
        }
        size_t lines = 0;
        for (size_t at = world.log.find("the game moved it"); at != std::string::npos;
             at = world.log.find("the game moved it", at + 1)) {
            ++lines;
        }
        CHECK(lines >= 5 && lines <= 10);
        t.lockWeather = false;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(!world.weatherFrozen && !world.weatherPersist);
    }

    // Time of Day: SET_CLOCK_TIME with the time-skip event, and the read-back is logged on the next tick.
    // Freeze Clock pauses the clock and sets it back once a second when the game moves it.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        vc::SandboxCommand c = Cmd(vc::SandboxCmd::SetClock);
        c.a = 21;
        c.b = 30;
        sb.Tick(&host, 0u, t, { c }, 0.016f);
        CHECK(world.clockHour == 21 && world.clockMinute == 30 && world.clockSkipEvent);
        CHECK(world.log.find("clock: set to 21:30, reads 21:30") != std::string::npos);
        t.freezeClock = true;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(world.clockPaused && world.log.find("clock: freeze at 21:30") != std::string::npos);
        world.clockMinute = 45;  // the game moves it anyway
        sb.Tick(&host, 0u, t, {}, 1.1f);
        CHECK(world.clockHour == 21 && world.clockMinute == 30 && world.clockPaused);
        c.a = 6;
        c.b = 0;
        sb.Tick(&host, 0u, t, { c }, 0.016f);  // a new time while frozen becomes the held time
        world.clockMinute = 7;
        sb.Tick(&host, 0u, t, {}, 1.1f);
        CHECK(world.clockHour == 6 && world.clockMinute == 0);
        t.freezeClock = false;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(!world.clockPaused);
        const int sets = world.clockSets;
        world.clockMinute = 9;
        sb.Tick(&host, 0u, t, {}, 1.1f);
        CHECK(world.clockSets == sets);  // unfrozen: the clock runs
    }

    // Settings-driven limits: sprint max caps the multiplier, noclip speed scales free-fly, both clamp.
    {
        vc::SandboxToggles t{};
        t.sprintMax = 2.0f;
        t.sprintMult = 4.0f;
        t.noclipSpeed = 99.0f;
        vc::ClampToggles(t);
        CHECK(Near(t.sprintMult, 2.0f) && Near(t.noclipSpeed, vc::kNoclipSpeedHi));
        t.sprintMax = 0.1f;
        vc::ClampToggles(t);
        CHECK(Near(t.sprintMax, vc::kSprintMaxLo));
        const vise::Vec3 north{ 0.0f, 1.0f, 0.0f };
        const vc::NoclipInput fwd{ 1.0f, 0.0f, 0.0f, false };
        CHECK(Near(vc::NoclipStep({}, north, fwd, 0.1f, 2.0f).y, vc::kNoclipSpeed * 2.0f * 0.1f));
        CHECK(Near(vc::NoclipStep({}, north, fwd, 0.1f).y, vc::kNoclipSpeed * 0.1f));
    }

    // Explosive ammo is a persistent flag sent on change only.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.explosiveAmmo = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.explosiveAmmo);
        t.explosiveAmmo = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.explosiveAmmo);
    }

    // One-shot commands.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::CleanPlayer) }, 0.016f);
        CHECK(world.bloodCalls == 1 && world.wetCalls == 1);
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::RemoveAllWeapons) }, 0.016f);
        CHECK(world.removeWeaponsCalls == 1 && world.removeTypeCalls == 0 && world.equippedWeapon == 0xA2719263u);
        world.hasWeapons = true;  // anything the bulk removal leaves behind is removed one by one
        world.equippedWeapon = 0u;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::RemoveAllWeapons) }, 0.016f);
        CHECK(world.removeWeaponsCalls == 2 && world.removeTypeCalls > 0 && world.equippedWeapon == 0xA2719263u);
        world.hasWeapons = false;
        vc::SandboxCommand mode = Cmd(vc::SandboxCmd::SetTargetingMode);
        mode.a = 2;
        sb.Tick(&host, 0u, {}, { mode }, 0.016f);
        CHECK(world.targetingMode == 2);
        mode.a = 99;
        sb.Tick(&host, 0u, {}, { mode }, 0.016f);
        CHECK(world.targetingMode == 3);
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::ClearArea) }, 0.016f);
        CHECK(world.clearAreaCalls == 1 && Near(world.clearAreaRadius, 100.0f));
        CHECK(world.clearAreaFlags == 0x00000007FF7FDD37ULL);  // the whole 64-bit mask reaches the engine
        CHECK(!world.vehClaimedBeforeClear);                    // on foot: nothing to protect
        world.inVehicle = true;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::ClearArea) }, 0.016f);
        CHECK(world.clearAreaCalls == 2 && world.vehClaimedBeforeClear && !world.vehMissionGrab);
        world.inVehicle = false;

        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::FlipVehicle) }, 0.016f);
        CHECK(world.flipCalls == 0 && sb.Snapshot().status == "Get in a vehicle first");
        world.inVehicle = true;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::FlipVehicle) }, 0.016f);
        CHECK(world.flipCalls == 1);
        world.inVehicle = false;

        // Nudges move the player 5 m forward (+Y in the mock) or up.
        vc::SandboxCommand nudge = Cmd(vc::SandboxCmd::Nudge);
        sb.Tick(&host, 0u, {}, { nudge }, 0.016f);
        CHECK(Near(world.pedPos.y, 25.0f));
        nudge.a = 1;
        sb.Tick(&host, 0u, {}, { nudge }, 0.016f);
        CHECK(Near(world.pedPos.z, 35.0f));

        // Landmarks: out-of-range indices do nothing; a ground-snapped landmark probes the ground.
        vc::SandboxCommand go = Cmd(vc::SandboxCmd::GoLandmark);
        go.a = 9999;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        CHECK(!sb.Snapshot().busy);
        go.a = 0;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        for (int i = 0; i < 4 && sb.Snapshot().busy; ++i) {
            sb.Tick(&host, 0u, {}, none, 0.1f);
        }
        CHECK(!sb.Snapshot().busy && world.groundProbes >= 1);
        CHECK(Near(world.pedPos.x, vc::kLandmarks[0].x, 0.01f) && Near(world.pedPos.y, vc::kLandmarks[0].y, 0.01f));
        CHECK(Near(world.pedPos.z, world.groundZResult + 1.0f, 0.01f));
    }
}

// ------------------------------------------------------------------ Curated tables

// A stand-in for the mapped engine image: reserved address space with only the pages the sandbox touches.
// Engine routines are jumps to the functions below, so the real request building and reading code runs.
struct FakeImage {
    static constexpr size_t kSize = 0x0B000000u;
    uint8_t* base = nullptr;

    FakeImage() { base = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSize, MEM_RESERVE, PAGE_NOACCESS)); }
    ~FakeImage() { VirtualFree(base, 0, MEM_RELEASE); }
    FakeImage(const FakeImage&) = delete;
    FakeImage& operator=(const FakeImage&) = delete;

    uintptr_t Addr() const { return reinterpret_cast<uintptr_t>(base); }
    template <typename T>
    void Put(size_t rva, const T& v) {
        VirtualAlloc(base + rva, sizeof(T), MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        std::memcpy(base + rva, &v, sizeof(T));
    }
    template <typename Fn>
    void Jump(size_t rva, Fn* fn) {
        const uint8_t head[2] = { 0x48u, 0xB8u };  // mov rax, imm64
        const uint8_t tail[2] = { 0xFFu, 0xE0u };  // jmp rax
        VirtualAlloc(base + rva, 16u, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        std::memcpy(base + rva, head, 2u);
        std::memcpy(base + rva + 2u, &fn, 8u);
        std::memcpy(base + rva + 10u, tail, 2u);
    }
};

struct FakePool {
    uintptr_t storage;
    uint32_t stride, capacity, used, reserved;
    uintptr_t pages;
    uint64_t freeHead;
    uintptr_t slots;
    uint32_t mask, padding;
};

// State behind the fake engine routines.
MockWorld* g_engineWorld = nullptr;
alignas(16) uint8_t g_poolStorage[0x400]{};
uint32_t g_poolSlots[4]{};
alignas(16) uint8_t g_archetype[0x80]{};
FakePool g_pool{};
vise::Vec3 g_spawnPos{};
vise::Vec3 g_spawnOffset{};  // where the fake engine really puts the vehicle, relative to the request
float g_spawnHeading = 0.0f;
int g_spawnSubmits = 0;
int64_t g_walletItem[4]{};  // the quantity is the fourth qword
bool g_hasWallet = true;

uint32_t FakeSubmitVehicle(const uint8_t* req, const void*, int* status) {
    std::memcpy(&g_spawnPos, req + 0x20, sizeof(float) * 3u);
    std::memcpy(&g_spawnHeading, req + 0x30, sizeof(float));
    ++g_spawnSubmits;
    const uintptr_t archetype = reinterpret_cast<uintptr_t>(g_archetype);
    std::memcpy(g_archetype + 0x60, req, sizeof(uint64_t));
    g_poolStorage[0x100 + 0x30] = 2u;  // slot 1 becomes a vehicle
    std::memcpy(g_poolStorage + 0x100 + 0x20, &archetype, sizeof(archetype));
    ++g_poolSlots[1];
    g_engineWorld->vehExists = true;
    g_engineWorld->vehPos = { g_spawnPos.x + g_spawnOffset.x, g_spawnPos.y + g_spawnOffset.y,
                              g_spawnPos.z + g_spawnOffset.z };
    *status = 5;
    return 1u;
}

void FakeEntityToGuid(void*, vise::NativeHandle* out, int) {
    *out = g_engineWorld->vehHandle;
}

void* FakeLocalInventory() {
    return g_walletItem;
}

const void* FakeItemDef(uint32_t pathset) {
    return pathset == 0x96F2DE61u ? g_walletItem : nullptr;  // wallet only
}

struct FakeFindCtx {
    void** outItem;
    uint32_t keyFilter, nameHash;
    uint8_t pad[0x40];
    uintptr_t callback;
};
static_assert(offsetof(FakeFindCtx, callback) == 0x50);

void FakeForEach(void*, const void*, FakeFindCtx* ctx) {
    if (g_hasWallet && ctx->nameHash == 0x7C407083u && ctx->callback != 0u) {
        *ctx->outItem = g_walletItem;
    }
}

void FakeFindFirst() {}

// The inventory acquire transaction: the ped resolves to an entity, its id to an inventory, the submit hands
// out a transaction id. g_txCredits makes a CURRENCY_CASH grant land in the wallet, as the game would.
alignas(16) uint8_t g_fakePedEntity[0x100]{};
alignas(16) uint8_t g_fakeInventory[0x200]{};
bool g_txCredits = false;
int g_txSubmits = 0;
uint32_t g_txKey = 0u;
uint32_t g_txQuantity = 0u;

void* FakeResolvePed(const vise::NativeHandle*) {
    return g_fakePedEntity;
}

void* FakeInventoryById(uint32_t) {
    return g_fakeInventory;
}

void FakeTxSubmit(void*, uint32_t* tx, const uint8_t* req, void*) {
    ++g_txSubmits;
    std::memcpy(&g_txKey, req + 0x64, sizeof(g_txKey));
    std::memcpy(&g_txQuantity, req + 0x74, sizeof(g_txQuantity));
    *tx = 7u;
    if (g_txCredits && g_txKey == 0x7C407083u) {
        g_walletItem[3] += g_txQuantity;
    }
}

void InstallFakeSpawner(FakeImage& img, MockWorld& world) {
    g_engineWorld = &world;
    std::memset(g_poolStorage, 0, sizeof(g_poolStorage));
    std::memset(g_poolSlots, 0, sizeof(g_poolSlots));
    g_spawnSubmits = 0;
    g_pool = { reinterpret_cast<uintptr_t>(g_poolStorage), 0x100u, 4u, 0u, 0u, 0u, 0u,
               reinterpret_cast<uintptr_t>(g_poolSlots), 0x1FFFFu, 0u };
    img.Put(0x0ABBE8C8u, reinterpret_cast<uintptr_t>(&g_pool));
    img.Jump(0x04ABE250u, &FakeSubmitVehicle);
    img.Jump(0x002A6520u, &FakeEntityToGuid);
    world.modelValid = world.modelVehicle = world.modelLoaded = true;
}

vc::SandboxCommand SpawnCmd() {
    vc::SandboxCommand c = Cmd(vc::SandboxCmd::SpawnVehicle);
    c.text = "testcar";
    return c;
}

void TestSpawnPlacementAndSeat() {
    const std::vector<vc::SandboxCommand> none;
    FakeImage img;

    // The spawn point is worked out when the vehicle is created, 5 m ahead of where the player is by then:
    // a player who kept running while the model loaded must not find it behind them.
    {
        MockWorld world{};
        InstallFakeSpawner(img, world);
        world.groundZResult = 29.0f;
        world.modelLoaded = false;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, img.Addr(), {}, { SpawnCmd() }, 0.016f);
        world.pedPos = { 10.0f, 60.0f, 30.0f };  // ran 40 m north meanwhile, then turned west
        world.heading = vise::game::kPi * 0.5f;
        world.modelLoaded = true;
        sb.Tick(&host, img.Addr(), {}, none, 0.11f);
        CHECK(g_spawnSubmits == 1);
        CHECK(Near(g_spawnPos.x, 5.0f, 0.01f) && Near(g_spawnPos.y, 60.0f, 0.01f));
        CHECK(Near(g_spawnPos.z, 29.5f, 0.01f));  // snapped to the ground
        CHECK(Near(g_spawnHeading, world.heading));

        // Spawn Inside: seated on the same tick the vehicle shows up, model released.
        sb.Tick(&host, img.Addr(), {}, none, 0.11f);
        CHECK(world.warpCalls == 1 && world.seatCalls == 0 && world.modelReleases == 1);
        CHECK(sb.Snapshot().status == "Spawned testcar");
        CHECK(world.log.find("Leonida Trainer spawn: aim from ped") != std::string::npos);
        CHECK(world.log.find("Leonida Trainer spawn: vehicle moved to") != std::string::npos);
    }

    // The engine puts the vehicle somewhere else (here 8 m behind the aim): it is moved to where it was aimed.
    {
        MockWorld world{};
        InstallFakeSpawner(img, world);
        g_spawnOffset = { 0.0f, -8.0f, 0.0f };
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.spawnInside = false;
        sb.Tick(&host, img.Addr(), t, { SpawnCmd() }, 0.11f);
        const vise::Vec3 aimed = g_spawnPos;
        CHECK(Near(world.vehPos.y, aimed.y - 8.0f, 0.01f));
        sb.Tick(&host, img.Addr(), t, none, 0.11f);
        CHECK(Near(world.vehPos.x, aimed.x, 0.01f) && Near(world.vehPos.y, aimed.y, 0.01f));
        CHECK(world.log.find("off by 8.00 m") != std::string::npos);
        g_spawnOffset = {};
    }

    // From inside a vehicle the new one needs more room; ground far off the player's level is ignored.
    {
        MockWorld world{};
        InstallFakeSpawner(img, world);
        world.inVehicle = true;
        world.vehPos = { 0.0f, 0.0f, 30.0f };
        world.groundZResult = 300.0f;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, img.Addr(), {}, { SpawnCmd() }, 0.11f);
        CHECK(Near(g_spawnPos.y, 9.0f, 0.01f) && Near(g_spawnPos.z, 30.5f, 0.01f));
    }

    // Spawn Inside off: nobody is seated.
    {
        MockWorld world{};
        InstallFakeSpawner(img, world);
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.spawnInside = false;
        sb.Tick(&host, img.Addr(), t, { SpawnCmd() }, 0.11f);
        sb.Tick(&host, img.Addr(), t, none, 0.11f);
        CHECK(sb.Snapshot().status == "Spawned testcar" && world.seatCalls == 0 && world.warpCalls == 0);
    }

    // The vehicle being replaced is deleted even when seating never succeeds.
    {
        MockWorld world{};
        world.otherVeh = { 0x111ULL, 0x222ULL };
        world.vehExists = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, none, 0.016f);
        sb.SeatPlayerIn(&host, world.vehHandle, world.otherVeh);
        for (int i = 0; i < 45; ++i) {
            sb.Tick(&host, 0u, {}, none, 0.1f);
        }
        CHECK(world.otherVehDeletes == 1 && world.vehDeletes == 0);
    }
}

void TestTeleportSurface() {
    const std::vector<vc::SandboxCommand> none;
    const vc::SandboxCommand go = Cmd(vc::SandboxCmd::GoLandmark);
    auto run = [&](MockWorld& world, float seconds) {
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        for (float s = 0.0f; s < seconds && sb.Snapshot().busy; s += 0.1f) {
            sb.Tick(&host, 0u, {}, none, 0.1f);
        }
        return sb.Snapshot();
    };

    // Over water the player lands above the surface, not on the sea bed.
    {
        MockWorld world{};
        world.groundZResult = -20.0f;
        world.hasWater = true;
        world.waterZ = 2.0f;
        CHECK(!run(world, 2.0f).busy);
        CHECK(Near(world.pedPos.z, 3.0f, 0.01f));
        CHECK(!world.frozen);
    }
    // Water below dry land is ignored.
    {
        MockWorld world{};
        world.groundZResult = 12.0f;
        world.hasWater = true;
        world.waterZ = 2.0f;
        (void)run(world, 2.0f);
        CHECK(Near(world.pedPos.z, 13.0f, 0.01f));
    }
    // A hit far below the map is the void, not ground.
    {
        MockWorld world{};
        world.groundZResult = -190.0f;
        CHECK(run(world, 2.0f).busy && world.frozen);
    }
    // Terrain that has not streamed in yet: stay frozen and keep probing instead of dropping into it.
    {
        MockWorld world{};
        world.hasGround = false;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        for (int i = 0; i < 40; ++i) {
            sb.Tick(&host, 0u, {}, none, 0.1f);
        }
        CHECK(sb.Snapshot().busy && world.frozen && Near(world.pedPos.z, 30.0f));
        world.hasGround = true;
        sb.Tick(&host, 0u, {}, none, 0.1f);
        CHECK(!sb.Snapshot().busy && !world.frozen && Near(world.pedPos.z, 45.0f, 0.01f));
    }
    // The scene loader refusing to start must not skip the wait either; no surface at all gives up honestly.
    {
        MockWorld world{};
        world.sceneStarts = false;
        world.hasGround = false;
        CHECK(run(world, 1.0f).busy);
        const vc::SandboxSnapshot end = run(world, 20.0f);
        CHECK(!end.busy && !world.frozen && end.status.find("no ground found") != std::string::npos);
    }
    // A second teleport that moves a different entity releases the first one.
    {
        MockWorld world{};
        world.hasGround = false;
        world.inVehicle = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        CHECK(world.frozen);
        world.otherVeh = world.vehHandle;  // the player got out of the frozen vehicle
        world.vehHandle = { 0x777ULL, 0x888ULL };
        world.otherFrozen = true;
        world.inVehicle = false;
        sb.Tick(&host, 0u, {}, { go }, 0.016f);
        CHECK(!world.otherFrozen);
    }
}

void TestPaint() {
    const std::vector<vc::SandboxCommand> none;
    FakeImage img;
    // Mod item catalogue: header -> offsets -> items carrying the paint trait. Hash = slot digit + RGB.
    constexpr size_t kDb = 0x00100000u;
    auto catalog = [&](const std::vector<uint32_t>& hashes) {
        img.Put(0x0AB83EC0u, img.Addr() + kDb);
        img.Put(0x0AB83EB8u, img.Addr() + kDb + 0x100u);
        img.Put(kDb + 0x114u, static_cast<uint32_t>(hashes.size()));
        img.Put(kDb + 0x118u, img.Addr() + kDb + 0x200u);
        img.Put(kDb + 0x300u, uint32_t{ 0x03u });  // the trait list: paint
        for (size_t i = 0; i < hashes.size(); ++i) {
            const size_t rel = 0x400u + i * 0x80u;
            img.Put(kDb + 0x200u + i * 4u, static_cast<uint32_t>(rel));
            img.Put(kDb + rel + 0x19u, uint8_t{ 1u });
            img.Put(kDb + rel + 0x20u, hashes[i]);
            img.Put(kDb + rel + 0x2Cu, uint32_t{ 1u });
            img.Put(kDb + rel + 0x50u, img.Addr() + kDb + 0x300u);
        }
    };
    vc::SandboxCommand paint = Cmd(vc::SandboxCmd::PaintVehicle);
    paint.a = 5;  // red over near-black

    // Primary and secondary both land, also when the slots already hold another colour.
    {
        catalog({ 0x01C81D25u, 0x010000FFu, 0x021E1E24u, 0x0200FF00u });
        MockWorld world{};
        world.inVehicle = true;
        world.paintSlot1 = 0x010000FFu;
        world.paintSlot2 = 0x0200FF00u;
        world.paintSlotSticky = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, img.Addr(), {}, { paint }, 0.016f);
        CHECK(world.paintSlot1 == 0x01C81D25u && world.paintSlot2 == 0x021E1E24u);
        CHECK(sb.Snapshot().status == "Paint: Racing Red");
    }
    // A catalogue without secondary paints must not overwrite the primary with the secondary colour.
    {
        catalog({ 0x01C81D25u, 0x011E1E24u });
        MockWorld world{};
        world.inVehicle = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, img.Addr(), {}, { paint }, 0.016f);
        CHECK(world.paintSlot1 == 0x01C81D25u && world.paintSlot2 == 0u);
    }
    // A catalog too long for one tick is read over several; the paint lands once it is complete.
    {
        FakeImage big;
        constexpr uint32_t kCount = 300u;  // more than one tick's budget
        big.Put(0x0AB83EC0u, big.Addr() + kDb);
        big.Put(0x0AB83EB8u, big.Addr() + kDb + 0x100u);
        big.Put(kDb + 0x114u, kCount);
        big.Put(kDb + 0x118u, big.Addr() + kDb + 0x200u);
        big.Put(kDb + 0x300u, uint32_t{ 0x03u });
        const uint32_t hashes[] = { 0x01C81D25u, 0x021E1E24u };
        for (uint32_t i = 0; i < 2u; ++i) {  // only the last entries are paints; the rest are unreadable
            const size_t rel = 0x1000u + i * 0x80u;
            big.Put(kDb + 0x200u + (kCount - 2u + i) * 4u, static_cast<uint32_t>(rel));
            big.Put(kDb + rel + 0x19u, uint8_t{ 1u });
            big.Put(kDb + rel + 0x20u, hashes[i]);
            big.Put(kDb + rel + 0x2Cu, uint32_t{ 1u });
            big.Put(kDb + rel + 0x50u, big.Addr() + kDb + 0x300u);
        }
        MockWorld world{};
        world.inVehicle = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, big.Addr(), {}, { paint }, 0.016f);
        CHECK(world.paintSlot1 == 0u && sb.Snapshot().status == "Reading the paint catalog..." && sb.Snapshot().busy);
        sb.Tick(&host, big.Addr(), {}, none, 0.016f);
        CHECK(world.paintSlot1 == 0x01C81D25u && world.paintSlot2 == 0x021E1E24u);
        CHECK(sb.Snapshot().status == "Paint: Racing Red");
        CHECK(world.log.find("Leonida Trainer paint: Racing Red on vehicle") != std::string::npos);
    }

    // On foot: the vehicle spawned last is painted; once it is gone there is nothing to paint.
    {
        catalog({ 0x01C81D25u, 0x021E1E24u });
        MockWorld world{};
        InstallFakeSpawner(img, world);
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.spawnInside = false;
        sb.Tick(&host, img.Addr(), t, { paint }, 0.016f);
        CHECK(sb.Snapshot().status == "Get in a vehicle first");
        sb.Tick(&host, img.Addr(), t, { SpawnCmd() }, 0.11f);
        sb.Tick(&host, img.Addr(), t, none, 0.11f);
        sb.Tick(&host, img.Addr(), t, { paint }, 0.016f);
        CHECK(world.paintSlot1 == 0x01C81D25u && world.paintedVeh.lo == world.vehHandle.lo);
        world.vehExists = false;
        world.paintSlot1 = 0u;
        sb.Tick(&host, img.Addr(), t, { paint }, 0.016f);
        CHECK(world.paintSlot1 == 0u && sb.Snapshot().status == "Get in a vehicle first");
    }
}

void TestCurrencyPresets() {
    CHECK(std::size(vc::kCashPresets) == 4);
    CHECK(vc::kCashPresets[0] == 10'000 && vc::kCashPresets[1] == 100'000 && vc::kCashPresets[2] == 1'000'000 &&
          vc::kCashPresets[3] == 10'000'000);

    // Clamped addition: stops at the cap, never overflows, never takes money away.
    constexpr int64_t kMax = vc::rage::mem::kMaxCash;
    CHECK(vc::rage::mem::AddCashClamped(500, 10'000) == 10'500);
    CHECK(vc::rage::mem::AddCashClamped(kMax - 1, 10'000) == kMax);
    CHECK(vc::rage::mem::AddCashClamped(kMax + 5, 10'000) == kMax + 5);
    CHECK(vc::rage::mem::AddCashClamped((std::numeric_limits<int64_t>::max)(), 10'000'000) ==
          (std::numeric_limits<int64_t>::max)());
    CHECK(vc::rage::mem::AddCashClamped(500, -100) == 500);

    FakeImage img;
    img.Jump(0x02EDE700u, &FakeLocalInventory);
    img.Jump(0x03338D40u, &FakeItemDef);
    img.Jump(0x02EB7360u, &FakeForEach);
    img.Jump(0x02EB7310u, &FakeFindFirst);
    MockWorld world{};
    const vise_host_api_v1 host = MakeMockHost(world);
    vc::Sandbox sb;
    vc::SandboxCommand add = Cmd(vc::SandboxCmd::AddCash);

    g_hasWallet = true;
    g_walletItem[3] = 1'234;
    add.a = 2;
    sb.Tick(&host, img.Addr(), {}, { add }, 0.016f);
    CHECK(g_walletItem[3] == 1'001'234);
    CHECK(sb.Snapshot().status == "Cash: $1,234 -> $1,001,234");
    CHECK(world.log.find("Leonida Trainer cash: inventory acquire transaction (CURRENCY_CASH x 1000000) refused") !=
          std::string::npos);  // no transaction routines in this image: straight to the direct write
    CHECK(world.log.find("Leonida Trainer cash: direct wallet write $1,234 -> $1,001,234") != std::string::npos);

    add.a = 99;  // not a preset
    sb.Tick(&host, img.Addr(), {}, { add }, 0.016f);
    CHECK(g_walletItem[3] == 1'001'234);

    add.a = 0;
    g_hasWallet = false;
    sb.Tick(&host, img.Addr(), {}, { add }, 0.016f);
    CHECK(g_walletItem[3] == 1'001'234 && sb.Snapshot().status == "Cash is not available right now");
    sb.Tick(&host, 0u, {}, { add }, 0.016f);  // unknown build
    CHECK(g_walletItem[3] == 1'001'234 && sb.Snapshot().status == "Cash is not available right now");

    // With the transaction routines: the grant goes through the queue first.
    const std::vector<vc::SandboxCommand> none;
    g_hasWallet = true;
    img.Jump(0x0526E340u, &FakeResolvePed);
    img.Jump(0x004DD470u, &FakeInventoryById);
    img.Jump(0x02EE4C60u, &FakeTxSubmit);
    img.Put(0x0AB3CD80u, uint32_t{ 0xFFFFFFFFu });
    const uint32_t entityId = 5u;
    std::memcpy(g_fakePedEntity + 0x9C, &entityId, sizeof(entityId));

    // The transaction credits the wallet: no direct write on top of it.
    {
        MockWorld w{};
        const vise_host_api_v1 h = MakeMockHost(w);
        vc::Sandbox s;
        g_walletItem[3] = 1'234;
        g_txCredits = true;
        g_txSubmits = 0;
        add.a = 0;
        s.Tick(&h, img.Addr(), {}, { add }, 0.016f);
        CHECK(g_txSubmits == 1 && g_txKey == 0x7C407083u && g_txQuantity == 10'000u);
        CHECK(s.Snapshot().busy);
        s.Tick(&h, img.Addr(), {}, none, 0.3f);
        CHECK(g_walletItem[3] == 11'234 && !s.Snapshot().busy);
        CHECK(s.Snapshot().status == "Cash: $1,234 -> $11,234");
        CHECK(w.log.find("Leonida Trainer cash: transaction credited") != std::string::npos);
        CHECK(w.log.find("direct wallet write") == std::string::npos);
    }

    // The transaction is accepted but the balance never moves: after 2 s, the direct write, then a second look.
    {
        MockWorld w{};
        w.hasNativeCash = true;
        w.nativeCash = 1'234;
        const vise_host_api_v1 h = MakeMockHost(w);
        vc::Sandbox s;
        g_walletItem[3] = 1'234;
        g_txCredits = false;
        add.a = 0;
        s.Tick(&h, img.Addr(), {}, { add }, 0.016f);
        CHECK(w.log.find("Leonida Trainer cash: +$10,000 requested; wallet before: inventory native=$1,234, item in memory=$1,234") !=
              std::string::npos);
        for (int i = 0; i < 7; ++i) {
            s.Tick(&h, img.Addr(), {}, none, 0.3f);
        }
        CHECK(g_walletItem[3] == 11'234);
        CHECK(w.log.find("Leonida Trainer cash: transaction did not change the balance") != std::string::npos);
        CHECK(w.log.find("Leonida Trainer cash: direct wallet write $") != std::string::npos);
        for (int i = 0; i < 5; ++i) {
            s.Tick(&h, img.Addr(), {}, none, 0.3f);
        }
        CHECK(w.log.find("after the direct write: inventory native=$1,234") != std::string::npos);
        CHECK(!s.Snapshot().busy);
    }
}

void TestVehicleFlight() {
    const std::vector<vc::SandboxCommand> none;
    constexpr float kHalfPi = vise::game::kPi * 0.5f;

    // Presets: three, increasing; an out-of-range index is pulled back.
    CHECK(std::size(vc::kFlightPresets) == 3);
    CHECK(std::string_view(vc::kFlightPresets[0].name) == "Normal" &&
          std::string_view(vc::kFlightPresets[1].name) == "Fast" &&
          std::string_view(vc::kFlightPresets[2].name) == "Supersonic");
    CHECK(vc::kFlightPresets[0].speed > 0.0f && vc::kFlightPresets[0].speed < vc::kFlightPresets[1].speed &&
          vc::kFlightPresets[1].speed < vc::kFlightPresets[2].speed);
    {
        vc::SandboxToggles t{};
        t.flightPreset = 99;
        vc::ClampToggles(t);
        CHECK(t.flightPreset == 2);
        t.flightPreset = -1;
        vc::ClampToggles(t);
        CHECK(t.flightPreset == 0);
    }

    // One step: thrust follows the nose, rise follows the roof, no input hovers.
    {
        vc::NoclipInput in{};
        vc::FlightState s = vc::FlightStep({ 0.2f, 0.7f, 1.0f }, in, 50.0f, 0.016f);
        CHECK(Near(s.velocity.x, 0.0f) && Near(s.velocity.y, 0.0f) && Near(s.velocity.z, 0.0f));
        CHECK(Near(s.rotRad.x, 0.2f) && Near(s.rotRad.y, 0.0f) && Near(s.rotRad.z, 1.0f));  // roll levels out
        in.forward = 1.0f;
        s = vc::FlightStep({ 0.0f, 0.0f, kHalfPi }, in, 50.0f, 0.016f);  // facing west
        CHECK(Near(s.velocity.x, -50.0f, 0.01f) && Near(s.velocity.y, 0.0f, 0.01f));
        s = vc::FlightStep({ 0.5f, 0.0f, 0.0f }, in, 50.0f, 0.016f);  // nose up climbs
        CHECK(Near(s.velocity.z, 50.0f * std::sin(0.5f), 0.01f));
        in = {};
        in.up = 1.0f;
        s = vc::FlightStep({}, in, 50.0f, 0.016f);
        CHECK(s.velocity.z > 1.0f && Near(s.velocity.x, 0.0f) && Near(s.velocity.y, 0.0f));
        s = vc::FlightStep({ 0.5f, 0.0f, 0.0f }, in, 50.0f, 0.016f);  // the roof leans back when the nose is up
        CHECK(s.velocity.y < -0.1f && s.velocity.z > 1.0f);
        in = {};
        in.right = 1.0f;
        CHECK(vc::FlightStep({}, in, 50.0f, 0.1f).rotRad.z < -0.01f);  // right turns clockwise
        in = {};
        in.pitch = 1.0f;
        CHECK(vc::FlightStep({}, in, 50.0f, 0.1f).rotRad.x > 0.01f);
        const float steep = vc::FlightStep({ 1.39f, 0.0f, 0.0f }, in, 50.0f, 10.0f).rotRad.x;
        CHECK(steep > 1.0f && steep < kHalfPi);  // never loops over
        in.forward = std::nanf("");
        CHECK(vise::game::is_finite(vc::FlightStep({}, in, 50.0f, 0.1f).velocity));
    }

    // Wired up: gravity off and hovering while on, everything back when off.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.carFlight = true;
        sb.Tick(&host, 0u, t, none, 0.016f);  // on foot: nothing happens
        CHECK(world.vehGravity && world.setVelocityCalls == 0);
        world.inVehicle = world.entering = true;  // still getting in
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehGravity && world.setVelocityCalls == 0);
        world.entering = false;
        world.velocity = { 0.0f, 0.0f, -9.0f };
        world.collision = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.vehGravity && !world.vehEntityGravity && world.collision);
        CHECK(world.setVelocityCalls == 1 && Near(world.lastSetVelocity.z, 0.0f));  // no fall drift
        vc::NoclipInput in{};
        in.forward = 1.0f;
        sb.SetNoclipInput(in);
        t.flightPreset = 2;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.lastSetVelocity.y, vc::kFlightPresets[2].speed, 0.01f) && world.rotationSets >= 1);

        t.noclip = true;  // free-fly owns the vehicle while it is on
        const int moves = world.setVelocityCalls;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehGravity && world.vehEntityGravity && world.setVelocityCalls == moves);
        t.noclip = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.vehGravity);

        t.carFlight = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehGravity && world.vehEntityGravity);

        // Getting out restores gravity on the vehicle left behind.
        t.carFlight = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.vehGravity);
        world.vehExists = true;
        world.inVehicle = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(world.vehGravity && world.vehEntityGravity);

        // Switching flight off while Anti-Gravity is on leaves gravity to Anti-Gravity.
        world.inVehicle = true;
        t.antiGravity = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        t.carFlight = false;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.vehGravity && !world.vehEntityGravity);
    }

    // After a plugin reload the previous instance may have left gravity off: the first tick puts it back.
    {
        MockWorld world{};
        world.inVehicle = true;
        world.vehGravity = world.vehEntityGravity = world.pedGravity = false;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, none, 0.016f);
        CHECK(world.vehGravity && world.vehEntityGravity && world.pedGravity);
    }
}

// Per-entity effects must not stay behind on a vehicle or character the player has left.
void TestStateLeaks() {
    const std::vector<vc::SandboxCommand> none;
    {
        MockWorld world{};
        world.inVehicle = true;
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.vehPowerMult = 2.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.topSpeedPct, 100.0f));
        world.otherVeh = world.vehHandle;
        world.otherTopSpeedPct = 100.0f;
        world.vehHandle = { 0x777ULL, 0x888ULL };  // another car
        world.topSpeedPct = 0.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.otherTopSpeedPct, 0.0f) && Near(world.topSpeedPct, 100.0f));
        t.vehPowerMult = 1.0f;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(Near(world.topSpeedPct, 0.0f));
    }
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.invincible = true;
        t.noReload = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        world.otherPed = world.pedHandle;
        world.pedHandle = { 0x999ULL, 0xAAAULL };  // another character
        world.otherInvincible = world.otherInfAmmo = true;
        sb.Tick(&host, 0u, t, none, 0.016f);
        CHECK(!world.otherInvincible && !world.otherInfAmmo);
    }
}

void TestCatalogs() {
    // Weapons: the 88 granted by "Grant All", each named, no duplicates, sane ammo.
    CHECK(std::size(vc::kWeaponCatalog) == 88);
    for (size_t i = 0; i < std::size(vc::kWeaponCatalog); ++i) {
        const vc::WeaponEntry& w = vc::kWeaponCatalog[i];
        CHECK(w.name != nullptr && w.name[0] != '\0' && w.key != 0u && w.ammo >= 1u);
        for (size_t j = i + 1; j < std::size(vc::kWeaponCatalog); ++j) {
            CHECK(vc::kWeaponCatalog[j].key != w.key);
        }
    }

    // Vehicles: the six requested categories, each with spawnable model names.
    const char* const expected[] = { "Super", "Sports", "Muscle", "Bikes", "Helicopters", "Boats" };
    CHECK(std::size(vc::kVehicleCategories) == std::size(expected));
    for (size_t c = 0; c < std::size(vc::kVehicleCategories) && c < std::size(expected); ++c) {
        const vc::VehicleCategory& cat = vc::kVehicleCategories[c];
        CHECK(std::string_view(cat.name) == expected[c] && cat.count > 0);
        for (size_t i = 0; i < cat.count; ++i) {
            const std::string_view model = cat.items[i].model;
            CHECK(!model.empty() && model.find(' ') == std::string_view::npos);
            CHECK(cat.items[i].display[0] != '\0');
        }
    }

    // Landmarks: at least a dozen, named, finite and inside the playable map.
    CHECK(std::size(vc::kLandmarks) >= 12);
    for (const vc::Landmark& l : vc::kLandmarks) {
        CHECK(l.name[0] != '\0' && std::isfinite(l.x) && std::isfinite(l.y) && std::isfinite(l.z));
        CHECK(l.x > -10156.0f && l.x < 4712.0f && l.y > -8574.0f && l.y < 10742.0f);
    }
    CHECK(std::size(vc::kTargetingModes) == 4);
}

// ------------------------------------------------------------------ Free-fly input

void TestFlyInput() {
    // F6 latch: fires once per press, only while allowed; a key held across a menu close stays quiet.
    {
        vc::EdgeHotkey f6;
        CHECK(f6.Update(true, true));    // press with the menu closed
        CHECK(!f6.Update(true, true));   // held
        CHECK(!f6.Update(false, true));  // released
        CHECK(f6.Update(true, true));    // pressed again
        CHECK(!f6.Update(false, true));
        CHECK(!f6.Update(true, false));  // pressed while the menu is open
        CHECK(!f6.Update(true, true));   // menu closes with the key still held
        CHECK(!f6.Update(false, true));
        CHECK(f6.Update(true, true));
    }

    // Keyboard and pad mapping.
    {
        vc::FlyHardware hw{};
        CHECK(Near(vc::MapFlyInput(hw).forward, 0.0f) && !vc::MapFlyInput(hw).boost);
        hw.w = true;
        hw.d = true;
        hw.space = true;
        vc::FlyInput in = vc::MapFlyInput(hw);
        CHECK(Near(in.forward, 1.0f) && Near(in.right, 1.0f) && Near(in.up, 1.0f));
        hw.s = true;  // W + S cancel
        hw.shift = true;
        hw.ctrl = true;
        in = vc::MapFlyInput(hw);
        CHECK(Near(in.forward, 0.0f) && Near(in.up, 0.0f) && in.boost);

        vc::FlyHardware pad{};
        pad.stickY = 32767;
        pad.stickX = -32768;
        pad.rightTrigger = 255;
        pad.padButtons = 0x0040u;  // left stick click
        in = vc::MapFlyInput(pad);
        CHECK(Near(in.forward, 1.0f) && Near(in.right, -1.0f) && Near(in.up, 1.0f) && in.boost);
        pad = {};
        pad.stickX = 5000;  // inside the dead zone
        pad.leftTrigger = 20;
        in = vc::MapFlyInput(pad);
        CHECK(Near(in.right, 0.0f) && Near(in.up, 0.0f));
        pad.leftTrigger = 255;
        CHECK(Near(vc::MapFlyInput(pad).up, -1.0f));

        // Pitch (vehicle flight): Num 8 / Num 5 push the nose down / up, the right stick follows its direction.
        vc::FlyHardware nose{};
        nose.num5 = true;
        CHECK(Near(vc::MapFlyInput(nose).pitch, 1.0f));
        nose = {};
        nose.num8 = true;
        CHECK(Near(vc::MapFlyInput(nose).pitch, -1.0f));
        nose = {};
        nose.stickRY = 32767;
        CHECK(Near(vc::MapFlyInput(nose).pitch, 1.0f));
    }
}

void TestQuickSearch() {
    CHECK(vc::FuzzyScore("", "Anything") < 0);
    CHECK(vc::FuzzyScore("   ", "Anything") < 0);
    CHECK(vc::FuzzyScore("god", "God Mode") > 0);
    CHECK(vc::FuzzyScore("GOD", "god mode") > 0);  // case-insensitive
    CHECK(vc::FuzzyScore("gm", "God Mode") > 0);   // word starts
    CHECK(vc::FuzzyScore("xyz", "God Mode") < 0);
    CHECK(vc::FuzzyScore("dog", "God Mode") < 0);  // order matters
    CHECK(vc::FuzzyScore("spawn emer", "Spawn Progen Emerus") > 0);  // spaces in the query are ignored
    // Consecutive letters at a word start beat the same letters scattered.
    CHECK(vc::FuzzyScore("tele", "Teleport to Map Waypoint") > vc::FuzzyScore("tele", "The Electric Lounge"));

    const std::vector<std::string> labels = { "Freeze Clock", "God Mode", "Give Pistol", "Go to Downtown Core",
                                              "Lock Weather" };
    const std::vector<size_t> god = vc::RankMatches("god", labels, 10);
    CHECK(!god.empty() && god.front() == 1);
    CHECK(vc::RankMatches("go", labels, 2).size() == 2);  // limit
    CHECK(vc::RankMatches("", labels, 10).empty());
    CHECK(vc::RankMatches("qqq", labels, 10).empty());
    const std::vector<size_t> lock = vc::RankMatches("lock", labels, 10);  // "Lock Weather" and "Freeze cLOCK"
    CHECK(lock.size() == 2 && lock.front() == 4);
}

void TestSanitizer() {
    CHECK(vc::IsSafeModelName("emerus"));
    CHECK(vc::IsSafeModelName("Police_Cruiser2"));
    CHECK(!vc::IsSafeModelName(""));
    CHECK(!vc::IsSafeModelName("bad name"));
    CHECK(!vc::IsSafeModelName("../x"));
    CHECK(!vc::IsSafeModelName("0x1234;drop"));
    CHECK(!vc::IsSafeModelName(std::string(64, 'a')));
    CHECK(vc::IsSafeModelName(std::string(63, 'a')));

    // The tracker keeps at most kMaxTrackedSpawns vehicles and hands back the oldest, never the kept one.
    vc::SpawnTracker tracker;
    auto H = [](uint64_t i) { return vise::NativeHandle{ i, i + 1000u }; };
    std::vector<vise::NativeHandle> over;
    for (uint64_t i = 1; i <= vc::kMaxTrackedSpawns; ++i) {
        over = tracker.Add(H(i), {});
        CHECK(over.empty());
    }
    over = tracker.Add(H(100), H(1));  // the player sits in the oldest: the next oldest goes
    CHECK(over.size() == 1 && over[0].lo == 2u && tracker.Count() == vc::kMaxTrackedSpawns);
    over = tracker.Add(H(100), {});  // the same vehicle again is not counted twice
    CHECK(over.empty() && tracker.Count() == vc::kMaxTrackedSpawns);
    CHECK(tracker.Add({}, {}).empty() && tracker.Count() == vc::kMaxTrackedSpawns);
    CHECK(tracker.Prune([](vise::NativeHandle h) { return h.lo % 2u == 0u; }) > 0);  // odd ones are gone
    CHECK(tracker.Count() > 0);
    std::vector<vise::NativeHandle> all = tracker.TakeAll(H(100));
    CHECK(tracker.Count() == 1 && !all.empty());
    for (const vise::NativeHandle h : all) {
        CHECK(h.lo != 100u);
    }

    // Deletions run a few per tick.
    std::vector<vise::NativeHandle> queue = { H(1), H(2), H(3), H(4), H(5) };
    CHECK(vc::TakeBatch(queue, vc::kDeletesPerTick).size() == vc::kDeletesPerTick && queue.size() == 3);
    CHECK(queue.front().lo == 3u);
    CHECK(vc::TakeBatch(queue, 10).size() == 3 && queue.empty());
    CHECK(vc::TakeBatch(queue, 10).empty());

    // The spawner refuses a name that is not a model name before hashing anything.
    MockWorld world{};
    const vise_host_api_v1 host = MakeMockHost(world);
    vc::Sandbox sb;
    vc::SandboxCommand c = Cmd(vc::SandboxCmd::SpawnVehicle);
    c.text = "car; rm -rf";
    sb.Tick(&host, 0u, {}, { c }, 0.016f);
    CHECK(world.modelRequests == 0 && sb.Snapshot().status.find("Not a model name") == 0);
    CHECK(world.log.find("sanitizer: refused model name") != std::string::npos);

    // Reset Stuck State: a teleport waiting for the scene is cancelled and the player freed.
    world.sceneStarts = true;
    c = Cmd(vc::SandboxCmd::TeleportTo);
    c.pos[0] = 5000.0f;
    c.pos[1] = 5000.0f;
    c.pos[2] = 10.0f;
    sb.Tick(&host, 0u, {}, { c }, 0.016f);
    world.sceneStarts = false;  // never loads
    sb.Tick(&host, 0u, {}, {}, 0.016f);
    CHECK(sb.Snapshot().busy && world.frozen);
    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::ResetStuck) }, 0.016f);
    CHECK(!sb.Snapshot().busy && !world.frozen && !world.focusActive && world.tasksCleared == 1);
    CHECK(world.log.find("sanitizer: manual reset (spawn=0 seat=0 teleport=1") != std::string::npos);

    // The watchdog resets work that never finishes, without touching the player's tasks.
    vc::Sandbox sb2;
    MockWorld w2{};
    const vise_host_api_v1 host2 = MakeMockHost(w2);
    w2.modelValid = w2.modelVehicle = true;
    w2.modelLoaded = false;  // the model never streams in, but the spawn's own timeout is shorter
    vc::SandboxCommand sp = Cmd(vc::SandboxCmd::SpawnVehicle);
    sp.text = "emerus";
    sb2.Tick(&host2, 0u, {}, { sp }, 0.016f);
    CHECK(sb2.Snapshot().busy);
    for (int i = 0; i < 20 && sb2.Snapshot().busy; ++i) {
        sb2.Tick(&host2, 0u, {}, {}, 1.0f);
    }
    CHECK(!sb2.Snapshot().busy && w2.tasksCleared == 0);
}

void TestVehicleTrackerHotwire() {
    // The tracker hashes are the JOAAT of their item names.
    CHECK(vc::kSlotTracker == vise::game::joaat32("TRACKER"));
    CHECK(vc::kTrackerStandard == vise::game::joaat32("BASIC_TRACKER"));
    CHECK(vc::kTrackerAdvanced == vise::game::joaat32("ADVANCED_TRACKER"));

    MockWorld world{};
    world.inVehicle = true;
    const vise_host_api_v1 host = MakeMockHost(world);
    vc::Sandbox sb;
    world.trackerItem = vc::kTrackerAdvanced;
    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::StripTrackers) }, 0.016f);
    CHECK(world.trackerItem == 0u && sb.Snapshot().status == "Advanced (red) GPS tracker removed");
    CHECK(world.log.find("Leonida Trainer tracker: vehicle") != std::string::npos);
    world.trackerItem = vc::kTrackerStandard;
    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::StripTrackers) }, 0.016f);
    CHECK(world.trackerItem == 0u && sb.Snapshot().status == "Standard (yellow) GPS tracker removed");
    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::StripTrackers) }, 0.016f);
    CHECK(sb.Snapshot().status == "No GPS tracker on this vehicle");

    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::UnlockVehicle) }, 0.016f);
    CHECK(world.doorLock == 1 && !world.neverUnlocks && world.needsKeys);  // unlock alone keeps the keys
    CHECK(world.log.find("door lock status 2 -> 1") != std::string::npos);
    sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::HotwireVehicle) }, 0.016f);
    CHECK(!world.needsKeys && world.engineOn);

    // Auto: once per vehicle the player starts to use.
    MockWorld w2{};
    const vise_host_api_v1 host2 = MakeMockHost(w2);
    vc::Sandbox sb2;
    vc::SandboxToggles t{};
    t.autoHotwire = true;
    sb2.Tick(&host2, 0u, t, {}, 0.016f);
    CHECK(w2.needsKeys);  // on foot: nothing
    w2.inVehicle = true;
    w2.entering = true;
    sb2.Tick(&host2, 0u, t, {}, 0.016f);
    CHECK(!w2.needsKeys && w2.doorLock == 1 && w2.engineOn);
    w2.needsKeys = true;
    sb2.Tick(&host2, 0u, t, {}, 0.016f);
    CHECK(w2.needsKeys);  // not re-sent every tick for the same vehicle

    // No vehicle at all.
    MockWorld w3{};
    const vise_host_api_v1 host3 = MakeMockHost(w3);
    vc::Sandbox sb3;
    sb3.Tick(&host3, 0u, {}, { Cmd(vc::SandboxCmd::HotwireVehicle) }, 0.016f);
    CHECK(sb3.Snapshot().status == "Get in a vehicle first" && w3.needsKeys);
}

void TestBookmarks() {
    const std::filesystem::path dir = TempDir(L"leonidatrainer_bm_tests");
    const std::filesystem::path path = vc::GetWaypointsPath(dir);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<vc::Waypoint> wps = {
        { "Two\nLines", 1.0f, 2.0f, 3.0f, 0.0f },
        { "key=value [x]", -1.5f, -2.5f, 0.0f, 90.0f },
        { "Map marker", 100.0f, nan, 0.0f, 0.0f },  // not finite: saved as 0
    };
    for (int i = 0; i < 40; ++i) {
        wps.push_back({ "Spot " + std::to_string(i), static_cast<float>(i), 0.0f, 0.0f, 0.0f });
    }
    CHECK(vc::SaveWaypoints(path, wps));
    const std::vector<vc::Waypoint> loaded = vc::LoadWaypoints(path);
    CHECK(loaded.size() == wps.size());
    if (loaded.size() == wps.size()) {
        CHECK(loaded[0].name == "Two Lines");
        CHECK(loaded[1].name == "key=value [x]" && Near(loaded[1].heading, 90.0f));
        CHECK(Near(loaded[2].x, 100.0f) && Near(loaded[2].y, 0.0f));
        CHECK(loaded.back().name == "Spot 39" && Near(loaded.back().x, 39.0f));
    }
    wps.erase(wps.begin());  // delete, then the file holds one fewer
    CHECK(vc::SaveWaypoints(path, wps) && vc::LoadWaypoints(path).size() == wps.size());
    std::filesystem::remove_all(dir);
}

void TestWardrobeGuardsCheats() {
    // Protagonist switch: only to a partner that exists and is ready; the game's answer is reported.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::SwitchProtagonist) }, 0.016f);
        CHECK(world.swaps == 0 && sb.Snapshot().status == "The other protagonist is not spawned nearby");
        world.otherPed = { 0xEEE555ULL, 0xFFF666ULL };
        world.partnerReady = false;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::SwitchProtagonist) }, 0.016f);
        CHECK(world.swaps == 0 && sb.Snapshot().status.find("not ready") != std::string::npos);
        world.partnerReady = true;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::SwitchProtagonist) }, 0.016f);
        CHECK(world.swaps == 1 && sb.Snapshot().status == "Switched protagonist");
        world.swapAccepted = false;
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::SwitchProtagonist) }, 0.016f);
        CHECK(world.swaps == 2 && sb.Snapshot().status == "The game declined the switch");
        CHECK(world.log.find("protagonist: switch from") != std::string::npos);
    }

    // Outfits and bodyguards need the game image; without it they say so and send nothing harmful.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxCommand apply = Cmd(vc::SandboxCmd::ApplyOutfit);
        apply.a = 3;
        sb.Tick(&host, 0u, {}, { apply }, 0.016f);
        CHECK(sb.Snapshot().status == "Scan the outfit presets first");
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::ScanOutfits) }, 0.016f);
        CHECK(sb.Snapshot().outfitCount == 0 && sb.Snapshot().status.find("No outfit presets") == 0);
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::RecruitBodyguard) }, 0.016f);
        CHECK(sb.Snapshot().bodyguards == 0 && sb.Snapshot().status.find("needs the game image") != std::string::npos);
        sb.Tick(&host, 0u, {}, { Cmd(vc::SandboxCmd::DismissBodyguards) }, 0.016f);
        CHECK(sb.Snapshot().status == "No bodyguards to dismiss");
    }

    // Ignore toggles are held while on and released once.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.policeIgnore = true;
        t.everyoneIgnore = true;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(world.policeIgnore && world.everyoneIgnore);
        t.policeIgnore = false;
        t.everyoneIgnore = false;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(!world.policeIgnore && !world.everyoneIgnore);
    }

    // Screen filter by modifier hash, None clears; fire ammo; ghost town empties the streets every tick.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        vc::SandboxToggles t{};
        t.screenFilter = 5;  // Drunk Haze
        t.fireAmmo = true;
        t.ghostTown = true;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(world.timecycle == vise::game::joaat32("drunk") && world.fireAmmo);
        CHECK(world.pedDensity == 0.0f && world.vehDensity == 0.0f);
        t.screenFilter = 0;
        t.fireAmmo = false;
        sb.Tick(&host, 0u, t, {}, 0.016f);
        CHECK(world.timecycle == 0u && world.timecycleClears == 1 && !world.fireAmmo);
        t.screenFilter = 999;  // clamped to the last filter
        vc::ClampToggles(t);
        CHECK(t.screenFilter == static_cast<int>(std::size(vc::kScreenFilters)) - 1);
    }

    // A pending feature is a no-op: a log line and a status, no native call.
    {
        MockWorld world{};
        const vise_host_api_v1 host = MakeMockHost(world);
        vc::Sandbox sb;
        sb.Tick(&host, 0u, {}, {}, 0.016f);
        const int before = world.nativeCalls;
        sb.Tick(&host, 0u, {}, {}, 0.016f);
        const int perTick = world.nativeCalls - before;
        vc::SandboxCommand p = Cmd(vc::SandboxCmd::PendingOpcode);
        p.text = "Pull Flamingos to Me";
        const int start = world.nativeCalls;
        sb.Tick(&host, 0u, {}, { p }, 0.016f);
        CHECK(world.nativeCalls - start == perTick);
        CHECK(sb.Snapshot().status == "Pull Flamingos to Me: [Pending VISE Opcode], nothing was sent");
        CHECK(world.log.find("pending: \"Pull Flamingos to Me\"") != std::string::npos);

        // Drop Collectibles on Player: every drop row is the same safe no-op, each with its own log line.
        std::vector<std::string> drops;
        for (const char* c : vc::kCollectibleCategories) {
            drops.push_back(vc::DropCollectibleLabel(c));
        }
        drops.push_back(vc::kDropAllCollectibles);
        CHECK(drops.size() == std::size(vc::kCollectibleCategories) + 1);
        CHECK(drops[1] == "Drop Flamingos on Me");
        for (const std::string& label : drops) {
            vc::SandboxCommand d = Cmd(vc::SandboxCmd::PendingOpcode);
            d.text = label;
            const int at = world.nativeCalls;
            sb.Tick(&host, 0u, {}, { d }, 0.016f);
            CHECK(world.nativeCalls - at == perTick);
            CHECK(sb.Snapshot().status == label + ": [Pending VISE Opcode], nothing was sent");
            CHECK(world.log.find("Leonida Trainer pending: \"" + label + "\"") != std::string::npos);
        }

        // Quick-Search finds the drop rows among the Collectibles page's other rows.
        std::vector<std::string> page;
        for (const char* c : vc::kCollectibleCategories) {
            page.push_back(std::string("Pull ") + c + " to Me");
        }
        page.insert(page.end(), drops.begin(), drops.end());
        const std::vector<size_t> all = vc::RankMatches("drop all", page, 10);
        CHECK(!all.empty() && page[all.front()] == vc::kDropAllCollectibles);
        const std::vector<size_t> flam = vc::RankMatches("drop flam", page, 10);
        CHECK(!flam.empty() && page[flam.front()] == "Drop Flamingos on Me");
        CHECK(vc::RankMatches("drop", page, 20).size() == drops.size());
    }
}

// Save-safe: nothing in the sources calls the native that marks the save as cheated.
void TestSaveSafe() {
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::recursive_directory_iterator(std::filesystem::path(LEONIDATRAINER_SOURCE_DIR) / "src")) {
        if (e.is_regular_file()) {
            files.push_back(e.path());
        }
    }
    CHECK(files.size() > 10);
    for (const auto& f : files) {
        std::ifstream in(f, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const bool calls = text.find("::STAT_SET_CHEAT_IS_ACTIVE") != std::string::npos ||
                           text.find("FB5814D79144F589") != std::string::npos ||
                           text.find("fb5814d79144f589") != std::string::npos;
        if (calls) {
            std::printf("save-safe: %s references the cheat stat native\n", f.string().c_str());
        }
        CHECK(!calls);
    }
}

// Build profiles: the file format round-trips, bad files are refused with a reason, and matching is
// by the two PE numbers the trainer actually sees.
void TestBuildProfiles() {
    const vc::rage::BuildProfile builtin = vc::rage::Builtin();
    CHECK(builtin.imageSize == vc::rage::kExpectedImageSize);
    CHECK(builtin.coffTimestamp == vc::rage::kExpectedCoffTimestamp);
    CHECK(builtin.scriptTickRva == vc::rage::kScriptTickRva);
    CHECK(builtin.engineRoutines);

    vc::rage::BuildProfile parsed;
    std::string error;
    CHECK(vc::rage::ParseProfile(vc::rage::ProfileText(builtin), "mem", "builtin", parsed, error));
    CHECK(error.empty());
    CHECK(parsed.imageSize == builtin.imageSize);
    CHECK(parsed.coffTimestamp == builtin.coffTimestamp);
    CHECK(parsed.scriptTickRva == builtin.scriptTickRva);
    CHECK(parsed.prologue == builtin.prologue);
    CHECK(parsed.engineRoutines);
    CHECK(parsed.name == builtin.name);

    // Comments, hex values and a profile without a prologue are accepted; nothing is assumed on.
    CHECK(vc::rage::ParseProfile("# a comment\n; another\nname = Test build\nimage_size = 0x1000\n"
                                 "coff_timestamp = 1234\nscript_tick_rva = 0x10\n",
                                 "mem", "min", parsed, error));
    CHECK(parsed.imageSize == 4096u);
    CHECK(parsed.coffTimestamp == 1234u);
    CHECK(parsed.scriptTickRva == 16u);
    CHECK(parsed.prologue.empty());
    CHECK(!parsed.engineRoutines);
    CHECK(parsed.name == "Test build");

    // Key names are case-insensitive and a trailing comment is ignored.
    CHECK(vc::rage::ParseProfile("NAME = lower\nImage_Size = 4096\nCOFF_TIMESTAMP = 2   # stamp\n"
                                 "Script_Tick_Rva = 16\nprologue = 41 57 41 56 41 55 41 54 56 57 55 53 48 81\n",
                                 "mem", "case", parsed, error));
    CHECK(parsed.name == "lower");
    CHECK(parsed.prologue.size() == 14u && parsed.prologue[2] == 0x41u);

    auto rejects = [](const char* text) {
        vc::rage::BuildProfile profile;
        std::string why;
        const bool ok = vc::rage::ParseProfile(text, "mem", "bad", profile, why);
        CHECK(!ok);
        CHECK(!why.empty());
    };
    rejects("coff_timestamp = 2\nscript_tick_rva = 3\n");                              // no image_size
    rejects("image_size = 4096\nscript_tick_rva = 3\n");                               // no timestamp
    rejects("image_size = 4096\ncoff_timestamp = 2\n");                                // no tick rva
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 4096\n");        // rva outside the image
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 16\ngarbage line\n");  // no = sign
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 16\nsurprise = 1\n");
    rejects("image_size = 0x1FFFFFFFF\ncoff_timestamp = 2\nscript_tick_rva = 16\n");
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 16\nprologue = 41 4\n");
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 16\nprologue = zz\n");
    rejects("image_size = 4096\ncoff_timestamp = 2\nscript_tick_rva = 16\nprologue = 41 57 41\n");

    std::vector<vc::rage::BuildProfile> list{ builtin };
    vc::rage::BuildProfile second;
    CHECK(vc::rage::ParseProfile("name = Other\nimage_size = 4096\ncoff_timestamp = 7\n"
                                 "script_tick_rva = 16\n",
                                 "mem", "other", second, error));
    list.push_back(second);
    CHECK(vc::rage::MatchProfile(list, builtin.imageSize, builtin.coffTimestamp) == &list[0]);
    CHECK(vc::rage::MatchProfile(list, 4096u, 7u) == &list[1]);
    CHECK(vc::rage::MatchProfile(list, 4096u, 8u) == nullptr);
    CHECK(vc::rage::MatchProfile(list, builtin.imageSize, 7u) == nullptr);
}

// Launcher family detection from module and folder names.
void TestLauncherDetection() {
    using vc::LauncherFamily;
    CHECK(vc::DetectLauncher({ "game.exe", "vise_core.dll" }, {}) == LauncherFamily::Vise);
    CHECK(vc::DetectLauncher({ "game.exe", "visehook.dll" }, {}) == LauncherFamily::Vise);
    CHECK(vc::DetectLauncher({ "game.exe", "vodka_launcher.dll" }, {}) == LauncherFamily::Vodka);
    CHECK(vc::DetectLauncher({ "game.exe" }, { "vodka.exe", "mods" }) == LauncherFamily::Vodka);
    CHECK(vc::DetectLauncher({ "minixs_host.dll", "game.exe" }, {}) == LauncherFamily::MiniXs);
    CHECK(vc::DetectLauncher({ "game.exe" }, { "larp.exe" }) == LauncherFamily::Larp);
    CHECK(vc::DetectLauncher({ "game.exe", "dinput8.dll" }, {}) == LauncherFamily::AsiStandalone);
    CHECK(vc::DetectLauncher({ "game.exe", "winmm.dll" }, {}) == LauncherFamily::AsiStandalone);
    CHECK(vc::DetectLauncher({ "game.exe" }, { "mods" }) == LauncherFamily::Unknown);
    CHECK(vc::DetectLauncher({}, {}) == LauncherFamily::Unknown);
    // A VISE host wins over the launcher name: it drives the ticks itself.
    CHECK(vc::DetectLauncher({ "vodka_launcher.dll", "vise_core.dll" }, {}) == LauncherFamily::Vise);
    CHECK(std::string(vc::LauncherName(LauncherFamily::Vodka)) == "Vodka");
    CHECK(std::string(vc::LauncherName(LauncherFamily::AsiStandalone)) == "Standalone ASI");
}

int main() {
    TestRuntimeDetection();
    TestBuildProfiles();
    TestLauncherDetection();
    TestKeyNames();
    TestMenuNavTracker();
    TestPadChordLatch();
    TestPeHeaderInspector();
    TestPdataStubExtractor();
    TestScriptTickSchedulerAndPin();
    TestFaultGuard();
    TestInlineHookChaining();
    TestSandbox();
    TestSandboxAdditions();
    TestSpawnPlacementAndSeat();
    TestTeleportSurface();
    TestPaint();
    TestCurrencyPresets();
    TestVehicleFlight();
    TestStateLeaks();
    TestCatalogs();
    TestFlyInput();
    TestWaypointsPersistence();
    TestBookmarks();
    TestQuickSearch();
    TestSanitizer();
    TestVehicleTrackerHotwire();
    TestWardrobeGuardsCheats();
    TestSaveSafe();
    TestConfig();
    TestSuiteDataDir();
    std::printf("%d/%d checks passed\n", g_checks - g_failures, g_checks);
    return g_failures;
}
