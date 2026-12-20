// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Offline single-player sandbox actions for the five menu tabs. Runs only on the hooked script
// thread (or against a mock host in the unit tests). Super jump, vehicle spawning, weapon
// grants and paint lookup follow letilav0/VISE (plugins/vise-menu, MIT License).

#include "config.h"
#include "rage/game_memory.h"
#include "rage/vise_sdk.h"
#include "sandbox_catalog.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace vc {

// Persistent toggles, re-applied every script tick while on.
struct SandboxToggles {
    bool invincible = false;
    bool lockWanted = false;
    bool antiGravity = false;
    bool superJump = false;
    float sprintMult = 1.0f;    // 1 - 4 (the engine caps the scaled speed at 4x)
    bool vehInvincible = false;
    float vehPowerMult = 1.0f;  // 1 - 10
    bool infiniteAmmo = false;
    bool noReload = false;
    bool freezeClock = false;     // holds the clock: paused, and set back every second if the game moves it
    bool lockWeather = false;     // holds the picked weather: frozen, and re-applied when the game changes it
    bool noRagdoll = false;       // no ragdoll + seatbelt (never flies through the windscreen)
    bool noclip = false;
    bool spawnInside = true;      // seat the player in a vehicle they spawn
    bool despawnPrevious = true;  // delete the previously spawned vehicle first
    bool instantBrake = false;    // holds the driven vehicle at 0 forward speed
    bool explosiveAmmo = false;
    float timeScale = 1.0f;       // kTimeScaleMin - kTimeScaleMax
    float trafficDensity = 1.0f;  // kDensityMin - kDensityMax
    float pedDensity = 1.0f;      // kDensityMin - kDensityMax
    float sprintMax = 4.0f;       // upper bound of sprintMult (kSprintMaxLo - kSprintMaxHi)
    float noclipSpeed = 1.0f;     // free-fly speed multiplier (kNoclipSpeedLo - kNoclipSpeedHi)
    bool carFlight = false;       // vehicle_flight_override: fly the vehicle the player sits in
    int flightPreset = 0;         // index into kFlightPresets
    bool autoHotwire = false;     // unlock + no keys + engine on for any vehicle the player starts to enter
    // Bodyguards
    int guardFormation = 0;       // index into kGuardFormations
    int guardWeapon = 0;          // index into kWeaponCatalog, given to each recruit
    bool policeIgnore = false;    // SET_POLICE_IGNORE_PLAYER
    bool everyoneIgnore = false;  // SET_EVERYONE_IGNORE_PLAYER
    // Save-safe cheats: none of these touches the game's cheat-used stat.
    int screenFilter = 0;         // index into kScreenFilters (0 = none)
    bool fireAmmo = false;
    bool ghostTown = false;       // no traffic, no pedestrians
    bool chaosTraffic = false;    // 3x traffic and crowds
};

inline constexpr float kTimeScaleMin = 0.1f;
inline constexpr float kTimeScaleMax = 1.0f;  // SET_TIME_SCALE is capped at 1x by the engine
inline constexpr float kDensityMin = 0.0f;
inline constexpr float kDensityMax = 2.0f;

// Pulls every ranged value back inside its limits (NaN becomes the default).
void ClampToggles(SandboxToggles& t) noexcept;

// Free-fly input, -1..1 per axis, filled from the keyboard / pad by the render thread.
struct NoclipInput {
    float forward = 0.0f;
    float right = 0.0f;
    float up = 0.0f;
    bool boost = false;
    float pitch = 0.0f;  // vehicle flight only: nose up (+) / down (-)
};

inline constexpr float kNoclipSpeed = 9.0f;        // metres per second
inline constexpr float kNoclipBoostFactor = 4.0f;

// One free-fly step: forward follows the camera direction (pitch included), right stays level,
// up is world Z. The result is always finite.
vise::Vec3 NoclipStep(vise::Vec3 pos, vise::Vec3 camForward, const NoclipInput& in, float dt,
                      float speedMult = 1.0f) noexcept;

struct FlightPreset {
    const char* name;
    float speed;  // metres per second at full thrust
};

inline constexpr FlightPreset kFlightPresets[] = { { "Normal", 30.0f }, { "Fast", 80.0f }, { "Supersonic", 250.0f } };

struct FlightState {
    vise::Vec3 rotRad{};    // x pitch, y roll, z yaw
    vise::Vec3 velocity{};  // world space, metres per second
};

// One vehicle flight step: right yaws, pitch tilts the nose, forward thrusts along the nose, up along the
// roof. Roll levels out and no input means zero velocity (hover). The result is always finite.
FlightState FlightStep(vise::Vec3 rotRad, const NoclipInput& in, float speed, float dt) noexcept;

// currency_stat_presets: the only amounts AddCash accepts.
inline constexpr int64_t kCashPresets[] = { 10'000, 100'000, 1'000'000, 10'000'000 };

enum class SandboxCmd : uint8_t {
    HealArmour,
    ClearWanted,
    SpawnVehicle,
    RepairVehicle,
    WashVehicle,
    PaintVehicle,
    SetWeather,
    SetClock,
    TeleportToMapWaypoint,
    TeleportTo,
    CleanPlayer,       // blood, wetness
    FlipVehicle,
    RemoveAllWeapons,
    SetTargetingMode,  // a: 0..3
    GiveWeapon,        // a: index into kWeaponCatalog
    ClearArea,
    GoLandmark,        // a: index into kLandmarks
    Nudge,             // a: 0 forward, 1 up
    AddCash,           // a: index into kCashPresets
    DeleteSpawned,     // every vehicle Leonida Trainer spawned, a few per tick
    ResetStuck,        // cancel pending spawn / seat / teleport / cash / paint and free the player
    UnlockVehicle,     // current (or last spawned) vehicle
    HotwireVehicle,
    StripTrackers,
    SwitchProtagonist,  // to the partner character, when the game says it is ready
    ScanOutfits,        // reads the loaded outfit presets
    ApplyOutfit,        // a: index into the scanned presets, -1 = random
    CleanOutfit,        // dirt and wetness to 0
    RecruitBodyguard,   // nearest living pedestrian within kRecruitRadius joins the player's group
    DismissBodyguards,
    LightningStrike,
    PendingOpcode,      // text: the feature. A safe no-op: logs that its opcode is not in the VISE headers yet
};

inline constexpr size_t kMaxBodyguards = 6;
inline constexpr float kRecruitRadius = 40.0f;  // metres
inline constexpr const char* kGuardFormations[] = { "Formation 1", "Formation 2", "Formation 3", "Formation 4",
                                                    "Formation 5" };  // SET_GROUP_FORMATION 0..4

struct ScreenFilter {
    const char* name;
    const char* modifier;  // timecycle modifier, applied by its JOAAT hash; null = none
};

// Timecycle modifiers listed by letilav0/VISE (plugins/vise-menu, MIT License).
inline constexpr ScreenFilter kScreenFilters[] = {
    { "None", nullptr },
    { "Underwater Tint", "uw_tc_mod" },
    { "Deep Underwater", "underwater" },
    { "Photo Mode", "PhotoMode" },
    { "Binoculars", "Binoculars" },
    { "Drunk Haze", "drunk" },
    { "Low Health", "player_healthlow" },
    { "Damage Flash", "damage" },
};

// Features whose opcodes or data are not in the VISE SDK headers yet. Their rows send PendingOpcode.
inline constexpr const char* kPendingLabel = "[Pending VISE Opcode]";

// Collectible categories on the Collectibles page. Pulling and dropping them stays pending until the pickup
// models are in the VISE headers; the drop rows are also what Quick-Search finds.
inline constexpr const char* kCollectibleCategories[] = { "Trading Cards",   "Flamingos",       "Watches",
                                                          "Underwater Items", "Buried Treasure", "Books & Magazines" };
inline constexpr const char* kDropAllCollectibles = "Drop All Collectibles on Me";
inline std::string DropCollectibleLabel(std::string_view category) {
    return "Drop " + std::string(category) + " on Me";
}

// Anti-crash sanitizer: a model name may only hold letters, digits and '_' (1-63 characters), so nothing else
// is ever hashed and sent to the engine. Pure.
bool IsSafeModelName(std::string_view name) noexcept;

inline constexpr size_t kMaxTrackedSpawns = 8;  // spawning past this deletes the oldest Leonida Trainer vehicle
inline constexpr size_t kDeletesPerTick = 2;    // entity deletions per script tick, so a batch never stalls one

// Vehicles Leonida Trainer spawned, oldest first. Pure, so its caps are unit tested.
class SpawnTracker {
public:
    // Tracks `h`; returns the oldest tracked vehicles over kMaxTrackedSpawns (never `keep`) for deletion.
    std::vector<vise::NativeHandle> Add(vise::NativeHandle h, vise::NativeHandle keep);
    // Drops vehicles that no longer exist; returns how many were dropped.
    size_t Prune(const std::function<bool(vise::NativeHandle)>& exists);
    // Stops tracking every vehicle except `keep` and returns them, for deletion.
    std::vector<vise::NativeHandle> TakeAll(vise::NativeHandle keep);
    size_t Count() const noexcept { return items_.size(); }

private:
    std::vector<vise::NativeHandle> items_;
};

// Moves up to `perTick` handles from the front of `queue` into the result. Pure.
std::vector<vise::NativeHandle> TakeBatch(std::vector<vise::NativeHandle>& queue, size_t perTick);

inline constexpr float kStuckWatchdogSec = 40.0f;  // busy this long with no finish: everything pending is reset

// Vehicle tracker mod items: the TRACKER slot and the two tiers a stolen vehicle can carry.
inline constexpr uint32_t kSlotTracker = 0x8C570222u;      // joaat32("TRACKER")
inline constexpr uint32_t kTrackerStandard = 0x8BC8BE8Du;  // joaat32("BASIC_TRACKER"), shown yellow on the map
inline constexpr uint32_t kTrackerAdvanced = 0xBCD8A25Fu;  // joaat32("ADVANCED_TRACKER"), shown red

inline constexpr const char* kTargetingModes[] = { "Assisted Full", "Assisted Partial", "Free Aim Assisted",
                                                   "Free Aim" };
inline constexpr float kClearAreaRadius = 100.0f;
inline constexpr float kNudgeMeters = 5.0f;

struct SandboxCommand {
    SandboxCmd type = SandboxCmd::HealArmour;
    std::string text;      // SpawnVehicle: model name
    int32_t a = 0;         // PaintVehicle: preset index, SetWeather: weather index, SetClock: hour
    int32_t b = 0;         // SetClock: minute
    float pos[3]{};        // TeleportTo
    float headingDeg = 0.0f;
};

struct SandboxSnapshot {
    bool playerValid = false;
    bool inVehicle = false;
    bool waypointActive = false;
    bool busy = false;  // spawn or teleport still running
    int trackedSpawns = 0;
    int bodyguards = 0;
    int outfitCount = 0;     // loaded outfit presets found by the last scan
    int outfitApplied = -1;  // index of the preset applied last
    float waypointPos[3]{};  // valid while waypointActive
    float pos[3]{};
    float headingDeg = 0.0f;
    int32_t clockHour = 12;
    int32_t clockMinute = 0;
    std::string status = "Waiting for the game";
};

struct PaintPreset {
    const char* name;
    uint8_t primary[3];
    uint8_t secondary[3];
};

inline constexpr PaintPreset kPaintPresets[] = {
    { "Sunset Pink", { 255, 62, 142 }, { 255, 158, 44 } },
    { "Midnight Steel", { 26, 34, 51 }, { 200, 214, 232 } },
    { "Matte Black", { 22, 24, 29 }, { 36, 40, 48 } },
    { "Ocean Cyan", { 13, 76, 115 }, { 46, 232, 255 } },
    { "Cobalt Blue", { 10, 102, 255 }, { 0, 229, 255 } },
    { "Racing Red", { 200, 29, 37 }, { 30, 30, 36 } },
    { "Emerald Gold", { 20, 138, 82 }, { 212, 175, 55 } },
    { "Bronze Gold", { 230, 168, 23 }, { 32, 26, 20 } },
};

struct WeatherOption {
    const char* name;
    uint32_t hash;
};

inline constexpr WeatherOption kWeathers[] = {
    { "Sunny", vise::game::World::kWeatherSun },
    { "Rain", vise::game::World::kWeatherRain },
    { "Thunder", vise::game::World::kWeatherThunder },
    { "Fog", vise::game::World::kWeatherFog },
    { "Wind", vise::game::World::kWeatherWind },
    { "Hail", vise::game::World::kWeatherHail },
    { "Snow", vise::game::World::kWeatherSnow },
};

class Sandbox {
public:
    // imageBase: the attached game image (0 disables the engine-memory features).
    void Tick(const vise_host_api_v1* host,
              uintptr_t imageBase,
              const SandboxToggles& toggles,
              const std::vector<SandboxCommand>& cmds,
              float dt) noexcept;

    SandboxSnapshot Snapshot() const;
    void SetNoclipInput(const NoclipInput& in) noexcept { noclipIn_ = in; }
    // Seats the player (driver) in `vehicle`, retrying until the game reports them inside, then deletes
    // `previous` (if valid). Used after a spawn; public so the seating logic can be driven by tests.
    void SeatPlayerIn(const vise_host_api_v1* host, vise::NativeHandle vehicle,
                      vise::NativeHandle previous = {}) noexcept;

private:
    struct PendingSpawn {
        enum class Phase : uint8_t { None, WaitModel, WaitPool } phase = Phase::None;
        std::string name;
        uint64_t model = 0u;
        vise::Vec3 pos{};
        float headingRad = 0.0f;
        float elapsedSec = 0.0f;
        float pollSec = 0.0f;
        rage::mem::VehiclePoolSnapshot before;
    };

    // After a spawn: keeps seating the player until the game reports them in the new vehicle.
    struct PendingSeat {
        bool active = false;
        vise::NativeHandle vehicle{};
        vise::NativeHandle previous{};  // vehicle to delete once the player is safely out of it
        float elapsedSec = 0.0f;
        float retrySec = 0.0f;
        int attempts = 0;
        bool lastResortSent = false;  // SET_PED_INTO_VEHICLE, sent once late: it can cancel the warp task
    };

    // currency_stat_presets: an inventory transaction grant, checked against the balance before falling back.
    struct PendingCash {
        enum class Stage : uint8_t { None, WaitTransaction, AfterDirectWrite } stage = Stage::None;
        int64_t delta = 0;
        bool nativeOk = false;
        int64_t nativeBefore = 0;
        bool rawOk = false;
        int64_t rawBefore = 0;
        float elapsedSec = 0.0f;
        float pollSec = 0.0f;
    };

    // A paint request waiting for the paint catalog to be read.
    struct PendingPaint {
        bool active = false;
        vise::NativeHandle vehicle{};
        int32_t preset = 0;
    };

    struct PendingTeleport {
        bool active = false;
        bool isVehicle = false;
        bool snapGround = false;
        bool loadScene = false;
        bool probeLogged = false;
        vise::NativeHandle target{};
        vise::Vec3 pos{};
        float headingRad = 0.0f;
        float elapsedSec = 0.0f;
    };

    void ApplyToggles(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void Run(const vise_host_api_v1* host, uintptr_t imageBase, const SandboxCommand& cmd) noexcept;
    void StartSpawn(const vise_host_api_v1* host, const std::string& name) noexcept;
    void StepSpawn(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept;
    void StepSeat(const vise_host_api_v1* host, float dt) noexcept;
    bool AimSpawn(const vise_host_api_v1* host) noexcept;
    void EndSeat(const vise_host_api_v1* host) noexcept;
    void DeleteVehicle(const vise_host_api_v1* host, vise::NativeHandle veh) noexcept;
    void RemoveAllWeapons(const vise_host_api_v1* host) noexcept;
    void Paint(const vise_host_api_v1* host, uintptr_t imageBase, vise::NativeHandle veh, int32_t preset) noexcept;
    void StepPaint(const vise_host_api_v1* host, uintptr_t imageBase) noexcept;
    void ApplyPaint(const vise_host_api_v1* host, vise::NativeHandle veh, int32_t preset) noexcept;
    void AddCash(const vise_host_api_v1* host, uintptr_t imageBase, int32_t preset) noexcept;
    void StepCash(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept;
    void DirectCashWrite(const vise_host_api_v1* host, uintptr_t imageBase) noexcept;
    void BeginTeleport(const vise_host_api_v1* host, vise::Vec3 pos, float headingRad, bool snapGround) noexcept;
    void StepTeleport(const vise_host_api_v1* host, float dt) noexcept;
    void FinishTeleport(const vise_host_api_v1* host, float z, bool onWater, bool grounded) noexcept;
    void ApplyGodStats(const vise_host_api_v1* host, bool on) noexcept;
    void ApplyWorldAndCombat(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void StepNoclip(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void StepFlight(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void ClearArea(const vise_host_api_v1* host) noexcept;
    void UnlockAndHotwire(const vise_host_api_v1* host, vise::NativeHandle veh, const char* why) noexcept;
    void StripTrackers(const vise_host_api_v1* host, vise::NativeHandle veh) noexcept;
    void ResetStuck(const vise_host_api_v1* host, bool automatic) noexcept;
    void SwitchProtagonist(const vise_host_api_v1* host) noexcept;
    void ApplyOutfit(const vise_host_api_v1* host, int32_t idx) noexcept;
    void RecruitBodyguard(const vise_host_api_v1* host, uintptr_t imageBase, int32_t weapon) noexcept;
    void ConfigureGuard(const vise_host_api_v1* host, vise::NativeHandle guard) noexcept;
    void DismissBodyguards(const vise_host_api_v1* host) noexcept;
    void StepBodyguards(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void ApplyCheats(const vise_host_api_v1* host, const SandboxToggles& t) noexcept;
    void StepCleanup(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept;
    void ApplyWeather(const vise_host_api_v1* host, int32_t idx, bool lock, const char* why) noexcept;
    void StepWeatherClock(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept;
    void Nudge(const vise_host_api_v1* host, int32_t axis) noexcept;

    SandboxToggles applied_{};
    vise::NativeHandle ped_{};
    vise::NativeHandle vehicle_{};  // also a vehicle the player is only getting into
    bool seated_ = false;           // the player is really inside vehicle_
    vise::NativeHandle poweredVehicle_{};
    float poweredMult_ = 1.0f;
    vise::NativeHandle shieldedVehicle_{};
    vise::NativeHandle godPed_{};      // ped currently holding God Mode's invincibility and infinite stamina
    vise::NativeHandle ragdollPed_{};  // ped currently holding no-ragdoll / seatbelt
    vise::NativeHandle antiGravPed_{};
    vise::NativeHandle antiGravVeh_{};
    vise::NativeHandle ammoPed_{};     // ped currently holding infinite ammo / no reload
    vise::NativeHandle flightVeh_{};   // vehicle currently flown, its gravity is off
    bool gravityReset_ = false;        // the first-tick gravity reset has run
    NoclipInput noclipIn_{};
    vise::NativeHandle noclipTarget_{};
    vise::NativeHandle lastSpawned_{};
    float appliedTimeScale_ = 1.0f;
    float prevVelZ_ = 0.0f;
    float jumpCooldownSec_ = 0.0f;
    float jumpBoostSec_ = 0.0f;
    bool prevJumping_ = false;
    vise::NativeHandle movePed_{};     // ped currently holding the move-rate override
    // The game's own weather and clock scripts overwrite a one-shot change, so Lock Weather and Freeze Clock
    // re-apply the picked value from the script tick.
    int32_t weatherIdx_ = -1;          // index into kWeathers the player picked last
    float weatherCheckSec_ = 0.0f;
    int weatherReapplies_ = 0;
    int32_t frozenMinute_ = -1;        // minute of the day Freeze Clock holds
    float clockCheckSec_ = 0.0f;
    int clockReapplies_ = 0;
    int32_t clockVerifyMinute_ = -1;   // a SetClock whose read-back is logged on the next tick

    // A spawn that timed out after the engine accepted it may still create its vehicle: watched for a while
    // and deleted if it shows up, so it is never left behind untracked.
    struct OrphanWatch {
        bool active = false;
        std::string name;
        uint64_t model = 0u;
        vise::Vec3 pos{};
        float elapsedSec = 0.0f;
        float pollSec = 0.0f;
        rage::mem::VehiclePoolSnapshot before;
    };

    std::vector<vise::NativeHandle> guards_;  // recruited bodyguards
    float guardSec_ = 0.0f;
    std::vector<uint32_t> outfits_;           // loaded outfit preset hashes
    uint32_t outfitRng_ = 0x9E3779B9u;

    SpawnTracker spawned_;
    std::vector<vise::NativeHandle> deleteQueue_;
    OrphanWatch orphan_{};
    float pruneSec_ = 0.0f;
    float busySec_ = 0.0f;
    vise::NativeHandle hotwiredVeh_{};  // Auto Unlock & Hotwire already handled this vehicle

    PendingSpawn spawn_{};
    PendingTeleport teleport_{};
    PendingSeat seat_{};
    PendingCash cash_{};
    PendingPaint paint_{};
    rage::mem::PaintScan paintScan_{};

    SandboxSnapshot snap_{};
};

} // namespace vc
