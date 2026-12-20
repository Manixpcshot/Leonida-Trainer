// SPDX-License-Identifier: GPL-3.0-or-later
// Super jump, vehicle spawn flow, weapon grants and paint presets adapted from letilav0/VISE
// (plugins/vise-menu/src/trainer.cpp). Teleport streaming adapted from CaullenOmdahl/vi-spectator-cam.
// Copyright (c) 2026 letilav0, Copyright (c) 2026 CaullenOmdahl - Licensed under the MIT License.

#include "sandbox.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <optional>

namespace vc {

namespace {

namespace N = vise::natives;
using vise::game::Entity;
using vise::game::Player;
using vise::game::Vehicle;
using vise::game::Weapon;
using vise::game::World;

constexpr uint64_t kGetPedMaxArmourBodyPart = N::PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART;  // (Ped, i32 zone) -> f32
constexpr float kSpawnTimeoutSec = 15.0f;
constexpr float kSpawnPollSec = 0.1f;
constexpr float kWaypointFallbackZ = 200.0f;

// Named PED::_REMOVE_PED_ACTIVE_ITEM by the game build's own native map (upstream calls it
// _REMOVE_PED_ALL_WEAPONS, (h,b,b->)): it may only drop the held item, so it runs after the per-category sweep.
constexpr uint64_t kRemovePedActiveItem = 0x85733301156C236FULL;
// MISC::CLEAR_AREA flag mask covering every entity class (see letilav0/VISE, MIT License).
constexpr uint64_t kClearAreaAllFlagsMask = 0x00000007FF7FDD37ULL;
constexpr int32_t kFlagWillFlyThroughWindscreen = 32;
constexpr float kSuperJumpBoostSec = 0.2f;  // how long the upward velocity is held
constexpr float kSuperJumpVelZ = 14.5f;      // m/s
constexpr float kSeatTimeoutSec = 4.0f;      // give up seating the player after this long
constexpr float kSeatRetrySec = 1.0f;        // a warp task needs time to play out before it is sent again
constexpr float kSeatLastResortSec = 3.0f;   // then SET_PED_INTO_VEHICLE, once
constexpr float kCashWaitSec = 2.0f;         // how long a cash transaction may take to show in the balance
constexpr float kCashPollSec = 0.25f;
constexpr float kCashAfterWriteSec = 1.0f;   // second look after a direct write, to see whether it stuck
constexpr uint32_t kPaintScanBudget = 256u;  // catalog entries read per tick (two natives each)
constexpr float kSpawnAheadOnFoot = 5.0f;    // metres, centre to centre
constexpr float kSpawnAheadInVehicle = 9.0f;
constexpr float kSpawnGroundRange = 10.0f;   // ground further above / below the player is another level
constexpr float kTeleportSceneWaitSec = 3.0f;    // longest wait for the scene loader, then for ground under water
constexpr float kTeleportSurfaceWaitSec = 8.0f;  // longest wait for any ground or water at the destination
constexpr float kLowestGround = -150.0f;     // a hit below this is the void under the map
constexpr float kFlightYawRate = 1.5f;       // radians per second
constexpr float kFlightPitchRate = 1.0f;
constexpr float kFlightMaxPitch = 1.4f;      // just short of vertical, where yaw and roll swap
constexpr uint32_t kUnarmedHash = 0xA2719263u;
// Fallback per-weapon removal for anything the bulk removal leaves behind (the SDK has no REMOVE_WEAPON_FROM_PED).
constexpr uint64_t kRemoveWeaponOfType = N::WEAPON::_REMOVE_PED_WEAPONS_OF_TYPE;

// PLAYER::_PLAYER_SET_INFINITE_BREATH (player, bool) and _SET_PLAYER_SPECIAL_ABILITY_METER (player, f32 0..1).
constexpr uint64_t kSetInfiniteBreath = N::PLAYER::_PLAYER_SET_INFINITE_BREATH;
constexpr uint64_t kSetSpecialAbilityMeter = N::PLAYER::_SET_PLAYER_SPECIAL_ABILITY_METER;

bool Same(vise::NativeHandle a, vise::NativeHandle b) noexcept {
    return a.lo == b.lo && a.hi == b.hi;
}

void RefillArmour(const vise_host_api_v1* host, vise::NativeHandle pedHandle) noexcept {
    const vise::game::Ped ped(host, pedHandle);
    for (int32_t zone = 0; zone < vise::game::Ped::kArmourZoneCount; ++zone) {
        const float max = vise::game::NativeInvoker(host).call<float>(kGetPedMaxArmourBodyPart, pedHandle, zone);
        (void)ped.set_armour_zone(zone, (std::isfinite(max) && max > 0.0f) ? max : 100.0f);
    }
}

uint32_t AmmoFor(uint32_t key) noexcept {
    for (const WeaponEntry& w : kWeaponCatalog) {
        if (w.key == key) {
            return w.ammo;
        }
    }
    return 1u;
}

std::string Fmt(const char* fmt, double a, double b = 0.0, double c = 0.0) {
    char buf[128]{};
    std::snprintf(buf, sizeof(buf), fmt, a, b, c);
    return buf;
}

std::string Trim(const std::string& s) {
    const size_t first = s.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

// ground_z_snap: the highest ground or water at (x, y) under any of the probe heights, tried in order.
struct Surface {
    float z = 0.0f;
    bool water = false;
    bool ground = false;  // solid ground was found (water may still be above it)
};

std::optional<Surface> FindSurface(const vise_host_api_v1* host, float x, float y, std::initializer_list<float> probes) noexcept {
    Surface out{};
    const World world(host);
    for (const float probeZ : probes) {
        const auto hit = world.get_ground_z_and_normal({ x, y, probeZ });
        if (hit.has_value() && std::isfinite(hit->z) && hit->z > kLowestGround) {
            out.z = hit->z;
            out.ground = true;
            break;
        }
    }
    const auto water = vise::game::Water(host).get_water_height({ x, y, *probes.begin() });
    if (water.has_value() && std::isfinite(*water) && (!out.ground || *water > out.z)) {
        out.z = *water;
        out.water = true;
    }
    return out.ground || out.water ? std::optional<Surface>(out) : std::nullopt;
}

std::string Money(int64_t v) {
    std::string s = std::to_string(v);
    const size_t firstDigit = v < 0 ? 1u : 0u;
    for (size_t i = s.size(); i > firstDigit + 3u; i -= 3u) {
        s.insert(i - 3u, ",");
    }
    return "$" + s;
}

std::string MoneyOr(bool ok, int64_t v) {
    return ok ? Money(v) : std::string("n/a");
}

// One evidence line in the host log (vise.log), prefixed so it is easy to find.
void LogF(const vise_host_api_v1* host, const char* fmt, ...) noexcept {
    if (!host || !host->log) {
        return;
    }
    char buf[512] = "Leonida Trainer ";
    const size_t prefix = std::strlen(buf);
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf + prefix, sizeof(buf) - prefix, fmt, ap);
    va_end(ap);
    host->log(host->ctx, VISE_LOG_INFO, { buf, std::strlen(buf) });
}

unsigned long long Id(vise::NativeHandle h) noexcept {
    return static_cast<unsigned long long>(h.lo);
}

// The wallet balance as the game's scripts read it: the inventory, not the item in memory. nullopt when the
// inventory or the item cannot be read.
std::optional<int64_t> ReadCashNative(const vise_host_api_v1* host, vise::NativeHandle ped) noexcept {
    if (!ped.valid()) {
        return std::nullopt;
    }
    const vise::game::NativeInvoker inv(host);
    const auto invId = inv.try_call<int32_t>(N::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED, ped);
    if (!invId.has_value() || *invId == 0 || *invId == -1) {
        return std::nullopt;
    }
    const auto qty = inv.try_call<uint64_t>(N::INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET, *invId,
                                            rage::mem::kCurrencyCashHash, rage::mem::kWalletPathsetHash);
    return qty.has_value() ? std::optional<int64_t>(static_cast<int64_t>(*qty)) : std::nullopt;
}

float ClampOr(float v, float lo, float hi, float fallback) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

} // namespace

void ClampToggles(SandboxToggles& t) noexcept {
    t.sprintMax = ClampOr(t.sprintMax, kSprintMaxLo, kSprintMaxHi, kSprintMaxHi);
    t.noclipSpeed = ClampOr(t.noclipSpeed, kNoclipSpeedLo, kNoclipSpeedHi, 1.0f);
    t.sprintMult = ClampOr(t.sprintMult, 1.0f, t.sprintMax, 1.0f);
    t.vehPowerMult = ClampOr(t.vehPowerMult, 1.0f, 10.0f, 1.0f);
    t.timeScale = ClampOr(t.timeScale, kTimeScaleMin, kTimeScaleMax, 1.0f);
    t.trafficDensity = ClampOr(t.trafficDensity, kDensityMin, kDensityMax, 1.0f);
    t.pedDensity = ClampOr(t.pedDensity, kDensityMin, kDensityMax, 1.0f);
    t.flightPreset = std::clamp(t.flightPreset, 0, static_cast<int>(std::size(kFlightPresets)) - 1);
    t.guardFormation = std::clamp(t.guardFormation, 0, static_cast<int>(std::size(kGuardFormations)) - 1);
    t.guardWeapon = std::clamp(t.guardWeapon, 0, static_cast<int>(std::size(kWeaponCatalog)) - 1);
    t.screenFilter = std::clamp(t.screenFilter, 0, static_cast<int>(std::size(kScreenFilters)) - 1);
}

FlightState FlightStep(vise::Vec3 rotRad, const NoclipInput& in, float speed, float dt) noexcept {
    auto axis = [](float v) { return ClampOr(v, -1.0f, 1.0f, 0.0f); };
    const float step = ClampOr(dt, 0.0f, 0.1f, 0.0f);
    FlightState out{};
    out.rotRad.x = std::clamp(ClampOr(rotRad.x, -kFlightMaxPitch, kFlightMaxPitch, 0.0f) +
                                  axis(in.pitch) * kFlightPitchRate * step,
                              -kFlightMaxPitch, kFlightMaxPitch);
    out.rotRad.z = std::remainder((std::isfinite(rotRad.z) ? rotRad.z : 0.0f) - axis(in.right) * kFlightYawRate * step,
                                  2.0f * vise::game::kPi);
    const vise::Vec3 nose = vise::game::rot_rad_to_forward(out.rotRad);
    const vise::Vec3 roof = vise::game::rot_rad_to_forward({ out.rotRad.x + vise::game::kPi * 0.5f, 0.0f, out.rotRad.z });
    const float thrust = axis(in.forward) * speed;
    const float lift = axis(in.up) * speed;
    out.velocity = { nose.x * thrust + roof.x * lift, nose.y * thrust + roof.y * lift, nose.z * thrust + roof.z * lift };
    return out;
}

vise::Vec3 NoclipStep(vise::Vec3 pos, vise::Vec3 camForward, const NoclipInput& in, float dt, float speedMult) noexcept {
    if (!vise::game::is_finite(pos)) {
        return pos;
    }
    const float step = kNoclipSpeed * std::clamp(speedMult, kNoclipSpeedLo, kNoclipSpeedHi) * (in.boost ? kNoclipBoostFactor : 1.0f) * std::clamp(dt, 0.0f, 0.1f);
    const float fl = std::sqrt(camForward.x * camForward.x + camForward.y * camForward.y +
                               camForward.z * camForward.z);
    vise::Vec3 f{ 0.0f, 1.0f, 0.0f };
    if (std::isfinite(fl) && fl > 1e-4f) {
        f = { camForward.x / fl, camForward.y / fl, camForward.z / fl };
    }
    const float hl = std::hypot(f.x, f.y);
    const vise::Vec3 r = hl > 1e-4f ? vise::Vec3{ f.y / hl, -f.x / hl, 0.0f } : vise::Vec3{ 1.0f, 0.0f, 0.0f };
    const float fw = std::clamp(in.forward, -1.0f, 1.0f);
    const float rt = std::clamp(in.right, -1.0f, 1.0f);
    const float up = std::clamp(in.up, -1.0f, 1.0f);
    return { pos.x + (f.x * fw + r.x * rt) * step, pos.y + (f.y * fw + r.y * rt) * step,
             pos.z + (f.z * fw + up) * step };
}

void Sandbox::Tick(const vise_host_api_v1* host,
                   uintptr_t imageBase,
                   const SandboxToggles& rawToggles,
                   const std::vector<SandboxCommand>& cmds,
                   float dt) noexcept {
    if (!host) {
        return;
    }
    SandboxToggles toggles = rawToggles;
    ClampToggles(toggles);
    const Player player = Player::local(host);
    const auto ped = player.ped();
    ped_ = ped.valid() ? ped.handle() : vise::NativeHandle{};
    const auto veh = player.current_vehicle(false);
    vehicle_ = (veh.valid() && veh.exists()) ? veh.handle() : vise::NativeHandle{};
    seated_ = vehicle_.valid() && ped_.valid() &&
              vise::game::NativeInvoker(host).call<bool>(N::PED::IS_PED_IN_ANY_VEHICLE, ped_, false);

    snap_.playerValid = ped_.valid();
    snap_.inVehicle = vehicle_.valid();
    if (snap_.playerValid) {
        const vise::Vec3 p = ped.coords(true);
        if (vise::game::is_finite(p)) {
            snap_.pos[0] = p.x;
            snap_.pos[1] = p.y;
            snap_.pos[2] = p.z;
        }
        snap_.headingDeg = ped.heading_deg();
    }
    const World world(host);
    snap_.waypointActive = world.is_waypoint_active();
    if (snap_.waypointActive) {
        if (const auto wp = world.waypoint_coords(); wp && vise::game::is_finite(*wp)) {
            snap_.waypointPos[0] = wp->x;
            snap_.waypointPos[1] = wp->y;
            snap_.waypointPos[2] = wp->z;
        }
    }
    snap_.clockHour = world.clock_hours();
    snap_.clockMinute = world.clock_minutes();

    // The host takes no native calls during plugin shutdown, so an instance unloaded with gravity off cannot
    // put it back. Its successor does, once, before any toggle applies.
    if (!gravityReset_ && ped_.valid()) {
        (void)ped.set_has_gravity(true);
        if (vehicle_.valid()) {
            (void)Entity(host, vehicle_).set_has_gravity(true);
            (void)Vehicle(host, vehicle_).set_gravity(true);
        }
        gravityReset_ = true;
    }

    StepPaint(host, imageBase);  // before the commands, so a new request reads one budget this tick, not two
    for (const SandboxCommand& cmd : cmds) {
        Run(host, imageBase, cmd);
    }
    ApplyToggles(host, toggles, dt);
    StepSpawn(host, imageBase, dt);
    StepSeat(host, dt);
    StepTeleport(host, dt);
    StepCash(host, imageBase, dt);
    StepCleanup(host, imageBase, dt);
    snap_.busy = spawn_.phase != PendingSpawn::Phase::None || seat_.active || teleport_.active ||
                 cash_.stage != PendingCash::Stage::None || paint_.active;
    busySec_ = snap_.busy ? busySec_ + dt : 0.0f;
    if (busySec_ > kStuckWatchdogSec) {
        ResetStuck(host, true);
    }
    snap_.trackedSpawns = static_cast<int>(spawned_.Count());
    snap_.bodyguards = static_cast<int>(guards_.size());
    snap_.outfitCount = static_cast<int>(outfits_.size());
}

SandboxSnapshot Sandbox::Snapshot() const {
    return snap_;
}

void Sandbox::ApplyToggles(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept {
    const Player player = Player::local(host);
    const Weapon weapons(host);

    if (t.invincible || applied_.invincible) {
        (void)player.set_invincible(t.invincible);
        ApplyGodStats(host, t.invincible);
    }

    if (t.lockWanted) {
        (void)player.set_max_wanted_level(0);
        (void)player.clear_wanted_level();
    } else if (applied_.lockWanted) {
        (void)player.set_max_wanted_level(Player::kMaxWantedLevel);
    }

    // Sprint speed: the SDK has no SET_RUN_SPRINT_MULTIPLIER_FOR_PLAYER, and the engine resets move multipliers
    // between frames, so both the scripted player multiplier and the ped move-rate override (which scales
    // past the usual cap) are re-sent every tick. The override is set back to 1.0 when it stops applying to a ped.
    const vise::game::NativeInvoker inv(host);
    const bool sprinting = t.sprintMult > 1.001f;
    if (movePed_.valid() && (!sprinting || !Same(movePed_, ped_))) {
        if (Entity(host, movePed_).exists()) {
            (void)inv.invoke_void(N::PED::SET_PED_MOVE_RATE_OVERRIDE, movePed_, 1.0f);
        }
        movePed_ = {};
    }
    if (sprinting) {
        const float mult = std::clamp(t.sprintMult, 1.0f, t.sprintMax);
        (void)inv.invoke_void(N::PLAYER::_SET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER, mult, true);
        if (ped_.valid()) {
            (void)inv.invoke_void(N::PED::SET_PED_MOVE_RATE_OVERRIDE, ped_, mult);
            movePed_ = ped_;
        }
    } else if (applied_.sprintMult > 1.001f) {
        (void)inv.invoke_void(N::PLAYER::_RESET_SCRIPTED_PLAYER_MOVE_SPEED_MULTIPLIER);
    }

    if (ammoPed_.valid() && !Same(ammoPed_, ped_)) {  // character switch: the ped left behind is restored
        if (Entity(host, ammoPed_).exists()) {
            (void)weapons.set_infinite_ammo_all(ammoPed_, false);
            (void)weapons.set_infinite_ammo_clip(ammoPed_, false);
        }
        ammoPed_ = {};
    }
    if (t.infiniteAmmo || t.noReload) {
        ammoPed_ = ped_;
    }
    if (ped_.valid() && (t.infiniteAmmo || applied_.infiniteAmmo)) {
        (void)weapons.set_infinite_ammo_all(ped_, t.infiniteAmmo);
    }
    if (ped_.valid() && (t.noReload || applied_.noReload)) {
        (void)weapons.set_infinite_ammo_clip(ped_, t.noReload);
    }

    StepWeatherClock(host, t, dt);

    if (t.autoHotwire && vehicle_.valid() && !Same(vehicle_, hotwiredVeh_)) {
        UnlockAndHotwire(host, vehicle_, "auto");
        hotwiredVeh_ = vehicle_;
    } else if (!vehicle_.valid()) {
        hotwiredVeh_ = {};
    }

    // Vehicle invincibility follows the player into whichever vehicle they drive.
    if (shieldedVehicle_.valid() && (!t.vehInvincible || !Same(shieldedVehicle_, vehicle_))) {
        const Entity old(host, shieldedVehicle_);
        if (old.exists()) {
            (void)old.set_invincible(false);
        }
        shieldedVehicle_ = {};
    }
    if (t.vehInvincible && vehicle_.valid()) {
        (void)Entity(host, vehicle_).set_invincible(true);
        shieldedVehicle_ = vehicle_;
    }

    // Anti-gravity: disables gravity on the player ped and current vehicle, restoring it cleanly when turned off.
    if (antiGravPed_.valid() && (!t.antiGravity || !Same(antiGravPed_, ped_))) {
        const Entity oldPed(host, antiGravPed_);
        if (oldPed.exists()) {
            (void)oldPed.set_has_gravity(true);
        }
        antiGravPed_ = {};
    }
    if (antiGravVeh_.valid() && (!t.antiGravity || !Same(antiGravVeh_, vehicle_))) {
        const Entity oldVeh(host, antiGravVeh_);
        if (oldVeh.exists()) {
            (void)oldVeh.set_has_gravity(true);
            (void)Vehicle(host, antiGravVeh_).set_gravity(true);
        }
        antiGravVeh_ = {};
    }
    if (t.antiGravity) {
        if (ped_.valid()) {
            (void)Entity(host, ped_).set_has_gravity(false);
            antiGravPed_ = ped_;
        }
        if (vehicle_.valid()) {
            (void)Entity(host, vehicle_).set_has_gravity(false);
            (void)Vehicle(host, vehicle_).set_gravity(false);
            antiGravVeh_ = vehicle_;
        }
    }

    const float power = std::clamp(t.vehPowerMult, 1.0f, 10.0f);
    if (poweredVehicle_.valid() && !Same(poweredVehicle_, vehicle_)) {  // the boost stays with the driver
        if (Entity(host, poweredVehicle_).exists()) {
            (void)inv.invoke_void(N::VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE, poweredVehicle_, 1.0f);
            (void)Vehicle(host, poweredVehicle_).modify_top_speed(0.0f);
        }
        poweredVehicle_ = {};
    }
    if (vehicle_.valid() && (power > 1.001f || Same(poweredVehicle_, vehicle_))) {
        const Vehicle v(host, vehicle_);
        (void)vise::game::NativeInvoker(host).invoke_void(N::VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE, vehicle_, power);
        if (!Same(poweredVehicle_, vehicle_) || std::fabs(power - poweredMult_) > 0.001f) {
            (void)v.modify_top_speed(std::min((power - 1.0f) * 100.0f, 100.0f));
        }
        poweredVehicle_ = power > 1.001f ? vehicle_ : vise::NativeHandle{};
        poweredMult_ = power;
    }

    // Super jump: the SDK has no SET_SUPER_JUMP_THIS_FRAME, so a jump (IS_PED_JUMPING rising edge, or a
    // vertical-velocity rising edge as a fallback) starts a short window in which upward velocity is
    // re-applied every tick; one set would be overwritten by the jump animation on the next frame.
    jumpCooldownSec_ = std::max(0.0f, jumpCooldownSec_ - dt);
    jumpBoostSec_ = std::max(0.0f, jumpBoostSec_ - dt);
    if (t.superJump && ped_.valid() && !vehicle_.valid()) {
        const Entity pedEnt(host, ped_);
        const vise::Vec3 vel = pedEnt.get_velocity();
        const bool jumping = inv.call<bool>(N::PED::IS_PED_JUMPING, ped_);
        const bool velEdge = vise::game::is_finite(vel) && prevVelZ_ < 1.2f && vel.z >= 1.8f;
        float horiz = 1.0f;
        if (jumpCooldownSec_ <= 0.0f && ((jumping && !prevJumping_) || velEdge)) {
            jumpBoostSec_ = kSuperJumpBoostSec;
            jumpCooldownSec_ = 0.65f;
            horiz = 1.35f;
        }
        if (jumpBoostSec_ > 0.0f && vise::game::is_finite(vel)) {
            (void)pedEnt.set_velocity({ std::clamp(vel.x * horiz, -22.0f, 22.0f),
                                        std::clamp(vel.y * horiz, -22.0f, 22.0f), std::max(vel.z, kSuperJumpVelZ) });
        }
        prevJumping_ = jumping;
        prevVelZ_ = vise::game::is_finite(vel) ? vel.z : 0.0f;
    } else {
        prevVelZ_ = 0.0f;
        prevJumping_ = false;
        jumpBoostSec_ = 0.0f;
    }

    if (t.instantBrake && vehicle_.valid()) {
        (void)Vehicle(host, vehicle_).set_forward_speed(0.0f);
    }

    ApplyWorldAndCombat(host, t, dt);
    ApplyCheats(host, t);
    StepBodyguards(host, t, dt);
    StepNoclip(host, t, dt);
    StepFlight(host, t, dt);
    applied_ = t;
}

bool IsSafeModelName(std::string_view name) noexcept {
    if (name.empty() || name.size() > 63u) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::vector<vise::NativeHandle> SpawnTracker::Add(vise::NativeHandle h, vise::NativeHandle keep) {
    std::vector<vise::NativeHandle> over;
    if (!h.valid()) {
        return over;
    }
    std::erase_if(items_, [h](vise::NativeHandle x) { return Same(x, h); });
    items_.push_back(h);
    for (size_t i = 0; items_.size() > kMaxTrackedSpawns && i < items_.size();) {
        if (Same(items_[i], keep) || Same(items_[i], h)) {
            ++i;
            continue;
        }
        over.push_back(items_[i]);
        items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return over;
}

size_t SpawnTracker::Prune(const std::function<bool(vise::NativeHandle)>& exists) {
    return static_cast<size_t>(std::erase_if(items_, [&exists](vise::NativeHandle x) { return !exists(x); }));
}

std::vector<vise::NativeHandle> SpawnTracker::TakeAll(vise::NativeHandle keep) {
    std::vector<vise::NativeHandle> out;
    std::vector<vise::NativeHandle> kept;
    for (const vise::NativeHandle h : items_) {
        (Same(h, keep) ? kept : out).push_back(h);
    }
    items_ = std::move(kept);
    return out;
}

std::vector<vise::NativeHandle> TakeBatch(std::vector<vise::NativeHandle>& queue, size_t perTick) {
    const size_t n = std::min(perTick, queue.size());
    std::vector<vise::NativeHandle> out(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(n));
    queue.erase(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(n));
    return out;
}

// Unlocked, no keys, never re-locks, engine on: what a stolen or freshly spawned vehicle needs before the
// player can drive it. `why` null: no log line (the seat flow logs its own).
void Sandbox::UnlockAndHotwire(const vise_host_api_v1* host, vise::NativeHandle veh, const char* why) noexcept {
    const vise::game::NativeInvoker inv(host);
    const bool unlocked = inv.invoke_void(N::VEHICLE::SET_VEHICLE_DOORS_LOCKED, veh, int32_t{ 1 });
    const bool keys = inv.invoke_void(N::VEHICLE::_SET_VEHICLE_NEEDS_KEYS, veh, false);
    const bool relock = inv.invoke_void(N::VEHICLE::_SET_VEHICLE_NEVER_UNLOCKS, veh, false);
    const bool engine = inv.invoke_void(N::VEHICLE::SET_VEHICLE_ENGINE_ON, veh, true, true, false);
    if (why) {
        LogF(host, "vehicle: %s %llx: unlock %s, needs-keys off %s, never-unlocks off %s, engine on %s", why, Id(veh),
             unlocked ? "ok" : "refused", keys ? "ok" : "refused", relock ? "ok" : "refused",
             engine ? "ok" : "refused");
    }
}

// Removes whatever item sits in the TRACKER slot, then either known tier still installed.
void Sandbox::StripTrackers(const vise_host_api_v1* host, vise::NativeHandle veh) noexcept {
    const Vehicle v(host, veh);
    const uint32_t before = v.current_mod_in_slot(kSlotTracker);
    int removed = 0;
    if (before != 0u && before != 0xFFFFFFFFu && v.remove_mod_item(before)) {
        ++removed;
    }
    for (const uint32_t tier : { kTrackerStandard, kTrackerAdvanced }) {
        if (tier != before && v.is_mod_installed(tier) && v.remove_mod_item(tier)) {
            ++removed;
        }
    }
    const uint32_t after = v.current_mod_in_slot(kSlotTracker);
    LogF(host, "tracker: vehicle %llx slot held 0x%08X, %d removal(s) sent, slot now 0x%08X", Id(veh), before, removed,
         after);
    if (before == 0u || before == 0xFFFFFFFFu) {
        snap_.status = removed > 0 ? "GPS tracker removed" : "No GPS tracker on this vehicle";
    } else if (after == 0u || after == 0xFFFFFFFFu) {
        snap_.status = before == kTrackerAdvanced   ? "Advanced (red) GPS tracker removed"
                       : before == kTrackerStandard ? "Standard (yellow) GPS tracker removed"
                                                    : "GPS tracker removed";
    } else {
        snap_.status = "The game kept the GPS tracker on this vehicle";
    }
}

// Path A: PLAYER::_CHANGE_PLAYER_TO_PED with the partner's live ped, only when the game reports it ready.
// A partner that is not spawned nearby is reported, not brought over (that needs ped script-lock edits).
void Sandbox::SwitchProtagonist(const vise_host_api_v1* host) noexcept {
    const vise::game::Protagonist prot(host);
    if (prot.is_swap_active() || vise::game::Streaming(host).is_player_switch_in_progress()) {
        snap_.status = "A character switch is already in progress";
        return;
    }
    const uint32_t cur = prot.get_character_hash(0);
    const uint32_t partner = prot.get_partner_character_hash();
    vise::NativeHandle target = prot.get_partner_ped();
    if (!target.valid() && partner != 0u && prot.is_perschar_ready(partner)) {
        target = prot.get_perschar_ped(prot.query_perschar(partner));
    }
    if (!target.valid() || !Entity(host, target).exists() || Same(target, ped_)) {
        LogF(host, "protagonist: no partner ped (current=0x%08X partner=0x%08X)", cur, partner);
        snap_.status = "The other protagonist is not spawned nearby";
        return;
    }
    if (!prot.is_ped_ready_for_switch(target)) {
        snap_.status = "The other protagonist is not ready to switch right now";
        return;
    }
    const bool ok = prot.change_player_to_ped(0u, target, false, false, false);
    LogF(host, "protagonist: switch from 0x%08X to partner 0x%08X ped %llx %s", cur, partner, Id(target),
         ok ? "accepted" : "declined");
    snap_.status = ok ? "Switched protagonist" : "The game declined the switch";
}

// PED::_SET_PRESET_OUTFIT_FOR_PED (Ped, u32 preset) -> bool, with a preset the outfit manager has loaded.
void Sandbox::ApplyOutfit(const vise_host_api_v1* host, int32_t idx) noexcept {
    if (outfits_.empty()) {
        snap_.status = "Scan the outfit presets first";
        return;
    }
    if (idx < 0) {  // random, never the one on now
        outfitRng_ = outfitRng_ * 1664525u + 1013904223u;
        idx = static_cast<int32_t>((outfitRng_ >> 8) % outfits_.size());
        if (idx == snap_.outfitApplied && outfits_.size() > 1u) {
            idx = (idx + 1) % static_cast<int32_t>(outfits_.size());
        }
    }
    idx = std::clamp(idx, 0, static_cast<int32_t>(outfits_.size()) - 1);
    const uint32_t hash = outfits_[static_cast<size_t>(idx)];
    const bool ok = vise::game::NativeInvoker(host).call<bool>(N::PED::_SET_PRESET_OUTFIT_FOR_PED, ped_, hash);
    LogF(host, "wardrobe: preset 0x%08X (%d of %zu) %s", hash, idx + 1, outfits_.size(), ok ? "accepted" : "refused");
    if (ok) {
        snap_.outfitApplied = idx;
    }
    snap_.status = ok ? Fmt("Outfit preset %.0f of %.0f", idx + 1.0, static_cast<double>(outfits_.size()))
                      : "The game refused that outfit for this character";
}

// The nearest living pedestrian joins the player's group with the player's relationship group (so it never
// turns on the player), stays in the group, fights instead of fleeing, and gets the chosen weapon.
void Sandbox::RecruitBodyguard(const vise_host_api_v1* host, uintptr_t imageBase, int32_t weapon) noexcept {
    std::erase_if(guards_, [host](vise::NativeHandle g) { return !Entity(host, g).exists(); });
    if (guards_.size() >= kMaxBodyguards) {
        snap_.status = Fmt("Already %.0f bodyguards (the most)", static_cast<double>(kMaxBodyguards));
        return;
    }
    const vise::Vec3 pos = Entity(host, ped_).coords(true);
    vise::NativeHandle pick{};
    for (const rage::mem::NearbyPed& p : rage::mem::FindNearbyPeds(host, imageBase, ped_, pos, kRecruitRadius, 16u)) {
        const bool already = std::any_of(guards_.begin(), guards_.end(), [&p](vise::NativeHandle g) {
            return Same(g, p.handle);
        });
        if (!already && !Same(p.handle, vehicle_)) {
            pick = p.handle;
            break;
        }
    }
    if (!pick.valid()) {
        snap_.status = imageBase == 0u ? "Recruiting needs the game image (not found yet)"
                                       : "No pedestrian within 40 m to recruit";
        return;
    }
    ConfigureGuard(host, pick);
    const WeaponEntry& w = kWeaponCatalog[static_cast<size_t>(std::clamp(
        weapon, 0, static_cast<int32_t>(std::size(kWeaponCatalog)) - 1))];
    const bool armed = rage::mem::SubmitWeaponAcquire(imageBase, pick, w.key, w.ammo);
    guards_.push_back(pick);
    LogF(host, "bodyguards: recruited ped %llx (%zu of %zu), weapon %s %s", Id(pick), guards_.size(), kMaxBodyguards,
         w.name, armed ? "given" : "refused");
    snap_.status = std::string("Bodyguard recruited") + (armed ? std::string(" with ") + w.name : std::string());
}

void Sandbox::ConfigureGuard(const vise_host_api_v1* host, vise::NativeHandle guard) noexcept {
    const vise::game::NativeInvoker inv(host);
    const vise::game::Ped g(host, guard);
    const vise::game::Ped me(host, ped_);
    const vise::NativeHandle group = me.get_ped_group_index();
    if (group.valid()) {
        (void)inv.invoke_void(N::PED::SET_GROUP_SEPARATION_RANGE, group, 250.0f);
        (void)inv.invoke_void(N::PED::SET_GROUP_FORMATION, group, static_cast<int32_t>(applied_.guardFormation));
        (void)g.set_as_group_member(group);
    }
    const uint32_t rel = inv.call<uint32_t>(N::PED::GET_PED_RELATIONSHIP_GROUP_HASH, ped_);
    if (rel != 0u) {
        (void)inv.invoke_void(N::PED::SET_PED_RELATIONSHIP_GROUP_HASH, guard, rel);
    }
    using vise::game::CombatAttribute;
    using vise::game::PedConfigFlag;
    (void)g.set_never_leaves_group(true);
    (void)g.set_config_flag(PedConfigFlag::kKeepRelationshipGroupAfterCleanUp, true);
    (void)g.set_config_flag(PedConfigFlag::kDisableExplosionReactions, true);
    (void)g.set_combat_attribute(CombatAttribute::kAlwaysFlee, false);
    (void)g.set_combat_attribute(CombatAttribute::kAlwaysFight, true);
    (void)g.set_combat_attribute(CombatAttribute::kUseCover, true);
    (void)g.set_combat_attribute(CombatAttribute::kUseInfiniteClips, true);
    (void)inv.invoke_void(N::PED::SET_PED_COMBAT_ABILITY, guard, int32_t{ 2 });
    (void)inv.invoke_void(N::PED::SET_PED_ACCURACY, guard, int32_t{ 70 });
    (void)inv.invoke_void(N::PED::SET_PED_KEEP_TASK, guard, true);
}

// Recruited pedestrians are let go (they walk off and the game cleans them up), never deleted.
void Sandbox::DismissBodyguards(const vise_host_api_v1* host) noexcept {
    const vise::game::NativeInvoker inv(host);
    size_t n = 0;
    for (const vise::NativeHandle g : guards_) {
        if (Entity(host, g).exists()) {
            (void)vise::game::Ped(host, g).set_never_leaves_group(false);
            (void)inv.invoke_void(N::PED::REMOVE_PED_FROM_GROUP, g);
            (void)inv.invoke_void(N::PED::SET_PED_KEEP_TASK, g, false);
            ++n;
        }
    }
    guards_.clear();
    LogF(host, "bodyguards: dismissed %zu", n);
    snap_.status = n > 0 ? Fmt("Dismissed %.0f bodyguard(s)", static_cast<double>(n)) : "No bodyguards to dismiss";
}

// Once a second: drop guards that are gone, keep the rest friendly and in formation, stop any that flee.
// Police / everyone ignore are re-sent while on, once when switched off.
void Sandbox::StepBodyguards(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept {
    const Player player = Player::local(host);
    if (t.policeIgnore || applied_.policeIgnore) {
        (void)player.set_police_ignore(t.policeIgnore);
    }
    if (t.everyoneIgnore || applied_.everyoneIgnore) {
        (void)player.set_everyone_ignore(t.everyoneIgnore);
    }
    if (guards_.empty() || (guardSec_ += dt) < 1.0f) {
        return;
    }
    guardSec_ = 0.0f;
    const vise::game::NativeInvoker inv(host);
    std::erase_if(guards_, [host](vise::NativeHandle g) {
        const Entity e(host, g);
        return !e.exists() || e.is_entity_dead();
    });
    const uint32_t rel = ped_.valid() ? inv.call<uint32_t>(N::PED::GET_PED_RELATIONSHIP_GROUP_HASH, ped_) : 0u;
    const vise::NativeHandle group = vise::game::Ped(host, ped_).get_ped_group_index();
    if (group.valid() && t.guardFormation != applied_.guardFormation) {
        (void)inv.invoke_void(N::PED::SET_GROUP_FORMATION, group, static_cast<int32_t>(t.guardFormation));
    }
    for (const vise::NativeHandle g : guards_) {
        if (rel != 0u) {
            (void)inv.invoke_void(N::PED::SET_PED_RELATIONSHIP_GROUP_HASH, g, rel);
        }
        if (inv.call<bool>(N::PED::IS_PED_FLEEING, g)) {
            (void)vise::game::Task(host).clear_ped_tasks_immediately(g);
        }
    }
}

// Save-safe cheats: screen filter, fire ammo, ghost town, chaos traffic. Nothing here (or anywhere in Leonida Trainer)
// calls STAT_SET_CHEAT_IS_ACTIVE, the stat that turns saving off; a unit test scans the sources for it.
void Sandbox::ApplyCheats(const vise_host_api_v1* host, const SandboxToggles& t) noexcept {
    const vise::game::Graphics gfx(host);
    if (t.screenFilter != applied_.screenFilter) {
        const ScreenFilter& f = kScreenFilters[t.screenFilter];
        const bool ok = f.modifier ? gfx.set_timecycle_modifier(std::string_view(f.modifier))
                                   : gfx.clear_timecycle_modifier();
        LogF(host, "cheats: screen filter %s %s", f.name, ok ? "applied" : "refused");
    }
    if (t.fireAmmo != applied_.fireAmmo) {
        (void)Player::local(host).set_fire_ammo_cheat(t.fireAmmo);
    }
    const vise::game::Population pop(host);
    if (t.ghostTown) {
        (void)pop.apply_ghost_town_this_frame();
    } else if (t.chaosTraffic) {
        (void)pop.apply_chaos_traffic_this_frame();
    } else if (applied_.chaosTraffic && t.trafficDensity <= 1.001f) {
        (void)pop.set_vehicle_density_cap(1.0f);  // chaos raised the persistent cap
    }
}

// Cancels everything pending and frees the player (or, from the watchdog, only the pending work).
void Sandbox::ResetStuck(const vise_host_api_v1* host, bool automatic) noexcept {
    const World world(host);
    vise::game::Streaming streaming(host);
    const bool hadSpawn = spawn_.phase != PendingSpawn::Phase::None;
    if (hadSpawn) {
        (void)world.release_model(spawn_.model);
    }
    spawn_ = {};
    const bool hadSeat = seat_.active;
    if (hadSeat) {
        EndSeat(host);
    }
    const bool hadTeleport = teleport_.active;
    if (hadTeleport) {
        if (teleport_.loadScene) {
            (void)streaming.load_scene_stop();
        }
        (void)streaming.clear_focus();
        if (!Same(teleport_.target, noclipTarget_)) {
            (void)Entity(host, teleport_.target).freeze_entity_position(false);
        }
    }
    teleport_ = {};
    const bool hadCash = cash_.stage != PendingCash::Stage::None;
    cash_ = {};
    const bool hadPaint = paint_.active;
    paint_ = {};
    busySec_ = 0.0f;
    if (!automatic && ped_.valid()) {
        (void)vise::game::Task(host).clear_ped_tasks_immediately(ped_);
        if (!applied_.noclip) {  // noclip holds its own frozen, collision-free entity
            const Entity p(host, ped_);
            (void)p.freeze_entity_position(false);
            (void)p.set_entity_collision(true);
            (void)p.set_visible(true);
            if (!applied_.antiGravity) {
                (void)p.set_has_gravity(true);
            }
        }
    }
    LogF(host, "sanitizer: %s reset (spawn=%d seat=%d teleport=%d cash=%d paint=%d)",
         automatic ? "watchdog" : "manual", hadSpawn ? 1 : 0, hadSeat ? 1 : 0, hadTeleport ? 1 : 0, hadCash ? 1 : 0,
         hadPaint ? 1 : 0);
    snap_.status = automatic ? "A pending action hung and was reset" : "Pending actions reset, player freed";
}

// Deletes queued vehicles a few per tick, drops tracked vehicles that are gone, and watches for a vehicle
// created late by a spawn that timed out.
void Sandbox::StepCleanup(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept {
    for (const vise::NativeHandle veh : TakeBatch(deleteQueue_, kDeletesPerTick)) {
        if (!(seated_ && Same(veh, vehicle_))) {
            DeleteVehicle(host, veh);
        }
    }
    if ((pruneSec_ += dt) >= 2.0f) {
        pruneSec_ = 0.0f;
        (void)spawned_.Prune([host](vise::NativeHandle h) { return Entity(host, h).exists(); });
    }
    if (!orphan_.active) {
        return;
    }
    orphan_.elapsedSec += dt;
    if ((orphan_.pollSec += dt) < 0.5f) {
        return;
    }
    orphan_.pollSec = 0.0f;
    vise::NativeHandle found{};
    const int match = rage::mem::FindSpawnedVehicle(host, imageBase, orphan_.before, orphan_.model, orphan_.pos, found);
    if (match >= 1 && found.valid() && !Same(found, vehicle_)) {
        LogF(host, "sanitizer: %s appeared %.1f s after its spawn timed out; deleted", orphan_.name.c_str(),
             orphan_.elapsedSec);
        DeleteVehicle(host, found);
        orphan_ = {};
    } else if (match < 0 || orphan_.elapsedSec > 10.0f) {
        orphan_ = {};
    }
}

// SET_WEATHER_TYPE first (the persistent target, locked when Lock Weather is on), then SET_CURR_WEATHER_STATE
// for an immediate switch with no blend. Its freeze flag is what keeps the weather script from moving it on.
void Sandbox::ApplyWeather(const vise_host_api_v1* host, int32_t idx, bool lock, const char* why) noexcept {
    const World world(host);
    const WeatherOption& w = kWeathers[idx];
    const bool typeOk = world.set_weather_type(w.hash, true, true, false, 0.0f, lock, false);
    const bool stateOk = world.set_curr_weather_state(w.hash, w.hash, 0.0f, lock);
    const auto st = world.weather_state();
    LogF(host, "weather: %s %s (0x%08X) lock=%d: SET_WEATHER_TYPE %s, SET_CURR_WEATHER_STATE %s; reads prev=0x%08X "
         "next=0x%08X blend=%.2f",
         why, w.name, w.hash, lock ? 1 : 0, typeOk ? "ok" : "refused", stateOk ? "ok" : "refused",
         st ? st->prev_hash : 0u, st ? st->next_hash : 0u, st ? static_cast<double>(st->blend) : -1.0);
}

void Sandbox::StepWeatherClock(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept {
    const World world(host);
    constexpr int kLoggedReapplies = 5;  // then one line in 30, so a fight with the game cannot flood vise.log

    if (t.lockWeather && !applied_.lockWeather) {
        if (weatherIdx_ < 0) {  // nothing picked yet: hold the weather that is on now
            if (const auto st = world.weather_state()) {
                for (int32_t i = 0; i < static_cast<int32_t>(std::size(kWeathers)); ++i) {
                    if (kWeathers[i].hash == st->next_hash) {
                        weatherIdx_ = i;
                    }
                }
            }
        }
        weatherReapplies_ = 0;
        weatherCheckSec_ = 0.0f;
        if (weatherIdx_ >= 0) {
            ApplyWeather(host, weatherIdx_, true, "lock on:");
        } else {
            LogF(host, "weather: lock on, but the current weather is not one of the presets; pick one to hold it");
        }
    } else if (!t.lockWeather && applied_.lockWeather) {
        const bool unfrozen = world.set_weather_frozen(false);
        const bool cleared = world.clear_weather_persist();
        LogF(host, "weather: lock off (unfreeze %s, clear persist %s)", unfrozen ? "ok" : "refused",
             cleared ? "ok" : "refused");
    } else if (t.lockWeather && weatherIdx_ >= 0 && (weatherCheckSec_ += dt) >= 2.0f) {
        weatherCheckSec_ = 0.0f;
        const uint32_t want = kWeathers[weatherIdx_].hash;
        const auto st = world.weather_state();
        if (!st || st->prev_hash != want || st->next_hash != want) {
            ++weatherReapplies_;
            if (weatherReapplies_ <= kLoggedReapplies || weatherReapplies_ % 30 == 0) {
                LogF(host, "weather: the game moved it to prev=0x%08X next=0x%08X (re-apply #%d)",
                     st ? st->prev_hash : 0u, st ? st->next_hash : 0u, weatherReapplies_);
            }
            const WeatherOption& w = kWeathers[weatherIdx_];
            (void)world.set_weather_type(w.hash, true, true, false, 0.0f, true, false);
            (void)world.set_curr_weather_state(w.hash, w.hash, 0.0f, true);
        }
    }

    const int32_t nowMinute = std::clamp(world.clock_hours(), 0, 23) * 60 + std::clamp(world.clock_minutes(), 0, 59);
    if (clockVerifyMinute_ >= 0) {
        LogF(host, "clock: set to %02d:%02d, reads %02d:%02d (paused=%d)", clockVerifyMinute_ / 60,
             clockVerifyMinute_ % 60, nowMinute / 60, nowMinute % 60, world.is_clock_paused() ? 1 : 0);
        clockVerifyMinute_ = -1;
    }
    if (t.freezeClock && !applied_.freezeClock) {
        frozenMinute_ = nowMinute;
        clockReapplies_ = 0;
        clockCheckSec_ = 0.0f;
        const bool paused = world.pause_clock(true);
        LogF(host, "clock: freeze at %02d:%02d (PAUSE_CLOCK %s, reads paused=%d)", nowMinute / 60, nowMinute % 60,
             paused ? "ok" : "refused", world.is_clock_paused() ? 1 : 0);
    } else if (!t.freezeClock && applied_.freezeClock) {
        frozenMinute_ = -1;
        const bool resumed = world.pause_clock(false);
        LogF(host, "clock: unfrozen (PAUSE_CLOCK %s)", resumed ? "ok" : "refused");
    } else if (t.freezeClock && frozenMinute_ >= 0 && (clockCheckSec_ += dt) >= 1.0f) {
        clockCheckSec_ = 0.0f;
        if (nowMinute != frozenMinute_) {
            ++clockReapplies_;
            if (clockReapplies_ <= kLoggedReapplies || clockReapplies_ % 30 == 0) {
                LogF(host, "clock: moved to %02d:%02d while frozen, set back to %02d:%02d (re-apply #%d)",
                     nowMinute / 60, nowMinute % 60, frozenMinute_ / 60, frozenMinute_ % 60, clockReapplies_);
            }
            (void)world.set_clock_time(frozenMinute_ / 60, frozenMinute_ % 60, 0, true);
            (void)world.pause_clock(true);
        }
    }
}

// God Mode also locks every player meter the SDK exposes at max, each tick: health, armour, stamina,
// breath and the special ability bar. The SDK has no hunger/thirst/fatigue natives, so none are touched.
// Per-ped flags follow the player across character switches (new ped gets them, the old one is restored).
void Sandbox::ApplyGodStats(const vise_host_api_v1* host, bool on) noexcept {
    const vise::game::NativeInvoker inv(host);
    if (godPed_.valid() && (!on || !Same(godPed_, ped_))) {
        const vise::game::Ped old(host, godPed_);
        if (old.exists()) {
            (void)old.set_infinite_stamina(false);
            (void)old.set_invincible(false);
        }
        godPed_ = {};
    }
    if (!on) {
        (void)inv.invoke_void(kSetInfiniteBreath, 0, false);
        return;
    }
    if (!ped_.valid()) {
        return;
    }
    const vise::game::Ped ped(host, ped_);
    (void)Player::local(host).heal();
    RefillArmour(host, ped_);
    (void)ped.set_infinite_stamina(true);
    (void)Player::local(host).restore_stamina(1.0f);
    (void)inv.invoke_void(kSetInfiniteBreath, 0, true);
    (void)inv.invoke_void(kSetSpecialAbilityMeter, 0, 1.0f);
    godPed_ = ped_;
}

void Sandbox::ApplyWorldAndCombat(const vise_host_api_v1* host, const SandboxToggles& t, float /*dt*/) noexcept {
    const vise::game::NativeInvoker inv(host);
    const World world(host);
    auto changed = [](float a, float b) { return std::fabs(a - b) > 0.01f; };

    // No ragdoll follows the player across character switches; the ped left behind is restored.
    if (ragdollPed_.valid() && (!t.noRagdoll || !Same(ragdollPed_, ped_))) {
        const vise::game::Ped old(host, ragdollPed_);
        if (old.exists()) {
            (void)old.set_can_ragdoll(true);
            (void)old.set_config_flag(kFlagWillFlyThroughWindscreen, true);
        }
        ragdollPed_ = {};
    }
    if (t.noRagdoll && ped_.valid()) {
        const vise::game::Ped ped(host, ped_);
        (void)ped.set_can_ragdoll(false);
        (void)ped.set_config_flag(kFlagWillFlyThroughWindscreen, false);
        ragdollPed_ = ped_;
    }

    if (t.explosiveAmmo != applied_.explosiveAmmo) {
        (void)Player::local(host).set_explosive_ammo_cheat(t.explosiveAmmo);
    }

    // Time scale: slow motion only (0.1x - 1x); 1x is sent once when it is switched back off.
    if (changed(t.timeScale, 1.0f)) {
        (void)world.set_time_scale(t.timeScale);
        appliedTimeScale_ = t.timeScale;
    } else if (changed(appliedTimeScale_, 1.0f)) {
        (void)world.set_time_scale(1.0f);
        appliedTimeScale_ = 1.0f;
    }

    // Density multipliers only last one frame, so they are re-sent while off-default. Vehicle
    // density above 1x also needs the persistent cap raised; it is put back once back at 1x.
    const bool traffic = changed(t.trafficDensity, 1.0f);
    if (traffic) {
        (void)inv.invoke_void(N::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP, std::max(1.0f, t.trafficDensity));
        (void)inv.invoke_void(N::VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, t.trafficDensity);
        (void)inv.invoke_void(N::VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, t.trafficDensity);
    } else if (changed(applied_.trafficDensity, 1.0f)) {
        (void)inv.invoke_void(N::VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP, 1.0f);
    }
    if (changed(t.pedDensity, 1.0f)) {
        (void)inv.invoke_void(N::PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME, t.pedDensity);
        // The scenario multiplier can only thin crowds, so it is capped at 1.
        (void)inv.invoke_void(N::PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME, std::min(t.pedDensity, 1.0f));
    }
}

void Sandbox::StepNoclip(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept {
    const vise::NativeHandle want =
        t.noclip ? (vehicle_.valid() ? vehicle_ : ped_) : vise::NativeHandle{};
    if (noclipTarget_.valid() && !Same(noclipTarget_, want)) {
        const Entity old(host, noclipTarget_);
        if (old.exists()) {
            (void)old.set_entity_collision(true);
            (void)old.freeze_entity_position(false);
        }
        noclipTarget_ = {};
    }
    if (!want.valid()) {
        return;
    }
    const Entity ent(host, want);
    if (!Same(noclipTarget_, want)) {
        (void)ent.set_entity_collision(false, false);
        (void)ent.freeze_entity_position(true);
        noclipTarget_ = want;
    }
    const vise::Vec3 pos = ent.coords(true);
    const vise::Vec3 fwd = vise::game::Camera(host).cam_forward();
    if (vise::game::is_finite(pos) && vise::game::is_finite(fwd)) {
        (void)ent.set_coords(NoclipStep(pos, fwd, noclipIn_, dt, t.noclipSpeed));
    }
}

// vehicle_flight_override: while on, the vehicle the player sits in has no gravity and moves only as steered.
void Sandbox::StepFlight(const vise_host_api_v1* host, const SandboxToggles& t, float dt) noexcept {
    const vise::NativeHandle want = (t.carFlight && !t.noclip && seated_) ? vehicle_ : vise::NativeHandle{};
    if (flightVeh_.valid() && !Same(flightVeh_, want)) {
        const Entity old(host, flightVeh_);
        if (old.exists() && !Same(antiGravVeh_, flightVeh_)) {  // Anti-Gravity still wants it off
            (void)old.set_has_gravity(true);
            (void)Vehicle(host, flightVeh_).set_gravity(true);
        }
        flightVeh_ = {};
    }
    if (!want.valid()) {
        return;
    }
    const Entity ent(host, want);
    (void)ent.set_has_gravity(false);
    (void)Vehicle(host, want).set_gravity(false);
    (void)ent.set_entity_collision(true, true);
    flightVeh_ = want;
    const FlightState next = FlightStep(ent.rotation_rad(), noclipIn_, kFlightPresets[t.flightPreset].speed, dt);
    (void)ent.set_rotation_rad(next.rotRad);
    (void)ent.set_velocity(next.velocity);
}

void Sandbox::Run(const vise_host_api_v1* host, uintptr_t imageBase, const SandboxCommand& cmd) noexcept {
    const Player player = Player::local(host);
    // Paint, unlock, hotwire and tracker removal also reach the vehicle spawned last, so a car spawned with
    // Spawn Inside off can be handled from outside.
    const vise::NativeHandle anyVehicle =
        vehicle_.valid() || !Entity(host, lastSpawned_).exists() ? vehicle_ : lastSpawned_;
    const bool reachesLastSpawned = cmd.type == SandboxCmd::PaintVehicle || cmd.type == SandboxCmd::UnlockVehicle ||
                                    cmd.type == SandboxCmd::HotwireVehicle || cmd.type == SandboxCmd::StripTrackers;
    const bool needsVehicle = cmd.type == SandboxCmd::RepairVehicle || cmd.type == SandboxCmd::WashVehicle ||
                              cmd.type == SandboxCmd::FlipVehicle || (reachesLastSpawned && !anyVehicle.valid());
    const bool worldOnly = cmd.type == SandboxCmd::SetWeather || cmd.type == SandboxCmd::SetClock ||
                           cmd.type == SandboxCmd::DeleteSpawned || cmd.type == SandboxCmd::ResetStuck ||
                           cmd.type == SandboxCmd::LightningStrike || cmd.type == SandboxCmd::PendingOpcode ||
                           cmd.type == SandboxCmd::DismissBodyguards || cmd.type == SandboxCmd::ScanOutfits;
    if (!ped_.valid() && !worldOnly) {
        snap_.status = "Player not available yet";
        return;
    }
    if (needsVehicle && !vehicle_.valid()) {
        snap_.status = "Get in a vehicle first";
        return;
    }

    switch (cmd.type) {
        case SandboxCmd::HealArmour: {
            (void)player.heal();
            RefillArmour(host, ped_);
            snap_.status = "Health and armour refilled";
            break;
        }
        case SandboxCmd::ClearWanted:
            (void)player.clear_wanted_level();
            snap_.status = "Wanted level cleared";
            break;
        case SandboxCmd::SpawnVehicle:
            StartSpawn(host, cmd.text);
            break;
        case SandboxCmd::RepairVehicle:
            (void)Vehicle(host, vehicle_).repair();
            snap_.status = "Vehicle repaired";
            break;
        case SandboxCmd::WashVehicle:
            (void)Vehicle(host, vehicle_).wash();
            snap_.status = "Vehicle washed";
            break;
        case SandboxCmd::PaintVehicle:
            Paint(host, imageBase, anyVehicle, cmd.a);
            break;
        case SandboxCmd::SetWeather:
            if (cmd.a >= 0 && cmd.a < static_cast<int32_t>(std::size(kWeathers))) {
                weatherIdx_ = cmd.a;
                weatherReapplies_ = 0;
                ApplyWeather(host, cmd.a, applied_.lockWeather, "set");
                snap_.status = std::string("Weather: ") + kWeathers[cmd.a].name;
            }
            break;
        case SandboxCmd::SetClock: {
            const int32_t h = std::clamp(cmd.a, 0, 23);
            const int32_t m = std::clamp(cmd.b, 0, 59);
            // skip_time_event = true, as the reference menu sends it: the game runs its time-skip update.
            (void)World(host).set_clock_time(h, m, 0, true);
            if (frozenMinute_ >= 0) {
                frozenMinute_ = h * 60 + m;  // Freeze Clock now holds the new time
            }
            clockVerifyMinute_ = h * 60 + m;
            snap_.clockHour = h;
            snap_.clockMinute = m;
            snap_.status = Fmt("Time set to %02.0f:%02.0f", h, m);
            break;
        }
        case SandboxCmd::TeleportToMapWaypoint: {
            const auto wp = World(host).waypoint_coords();
            if (!wp.has_value() || !vise::game::is_finite(*wp)) {
                snap_.status = "No waypoint set on the map";
                break;
            }
            const float z = (std::fabs(wp->z) > 1.0f) ? wp->z : kWaypointFallbackZ;
            BeginTeleport(host, { wp->x, wp->y, z }, Entity(host, ped_).heading_rad(), true);
            break;
        }
        case SandboxCmd::TeleportTo:
            BeginTeleport(host, { cmd.pos[0], cmd.pos[1], cmd.pos[2] },
                          vise::game::deg_to_rad(cmd.headingDeg), false);
            break;
        case SandboxCmd::CleanPlayer: {
            const vise::game::NativeInvoker inv(host);
            (void)inv.invoke_void(N::PED::CLEAR_PED_BLOOD_DAMAGE, ped_);
            (void)inv.invoke_void(N::PED::CLEAR_PED_WETNESS, ped_);
            snap_.status = "Player cleaned";
            break;
        }
        case SandboxCmd::FlipVehicle:
            (void)Vehicle(host, vehicle_).set_on_ground_properly();
            snap_.status = "Vehicle flipped upright";
            break;
        case SandboxCmd::RemoveAllWeapons:
            RemoveAllWeapons(host);
            snap_.status = "All weapons removed";
            break;
        case SandboxCmd::SetTargetingMode: {
            const int32_t mode = std::clamp(cmd.a, 0, static_cast<int32_t>(std::size(kTargetingModes)) - 1);
            (void)vise::game::NativeInvoker(host).invoke_void(N::PLAYER::SET_PLAYER_TARGETING_MODE, mode);
            snap_.status = std::string("Targeting: ") + kTargetingModes[mode];
            break;
        }
        case SandboxCmd::GiveWeapon: {
            if (cmd.a < 0 || cmd.a >= static_cast<int32_t>(std::size(kWeaponCatalog))) {
                break;
            }
            const WeaponEntry& w = kWeaponCatalog[cmd.a];
            if (Weapon(host).ped_has(ped_, w.key)) {
                snap_.status = std::string("Already carrying ") + w.name;
            } else if (rage::mem::SubmitWeaponAcquire(imageBase, ped_, w.key, w.ammo)) {
                snap_.status = std::string("Gave ") + w.name;
            } else {
                snap_.status = std::string("Could not give ") + w.name;
            }
            break;
        }
        case SandboxCmd::ClearArea:
            ClearArea(host);
            break;
        case SandboxCmd::GoLandmark: {
            if (cmd.a < 0 || cmd.a >= static_cast<int32_t>(std::size(kLandmarks))) {
                break;
            }
            const Landmark& l = kLandmarks[cmd.a];
            BeginTeleport(host, { l.x, l.y, l.z }, vise::game::deg_to_rad(l.headingDeg), l.snapGround);
            break;
        }
        case SandboxCmd::Nudge:
            Nudge(host, cmd.a);
            break;
        case SandboxCmd::AddCash:
            AddCash(host, imageBase, cmd.a);
            break;
        case SandboxCmd::DeleteSpawned: {
            const std::vector<vise::NativeHandle> all = spawned_.TakeAll(seated_ ? vehicle_ : vise::NativeHandle{});
            deleteQueue_.insert(deleteQueue_.end(), all.begin(), all.end());
            snap_.status = Fmt(spawned_.Count() > 0 ? "Deleting %.0f spawned vehicle(s); the one you sit in stays"
                                                    : "Deleting %.0f spawned vehicle(s)",
                               static_cast<double>(all.size()));
            LogF(host, "sanitizer: %zu spawned vehicle(s) queued for deletion", all.size());
            break;
        }
        case SandboxCmd::ResetStuck:
            ResetStuck(host, false);
            break;
        case SandboxCmd::UnlockVehicle: {
            const Vehicle v(host, anyVehicle);
            const int32_t before = v.door_lock_status();
            (void)v.set_doors_locked(1);
            (void)vise::game::NativeInvoker(host).invoke_void(N::VEHICLE::_SET_VEHICLE_NEVER_UNLOCKS, anyVehicle, false);
            LogF(host, "vehicle: unlock %llx, door lock status %d -> %d", Id(anyVehicle), before, v.door_lock_status());
            snap_.status = "Vehicle unlocked";
            break;
        }
        case SandboxCmd::HotwireVehicle:
            UnlockAndHotwire(host, anyVehicle, "hotwire");
            snap_.status = "Vehicle hotwired: no keys needed, engine on";
            break;
        case SandboxCmd::StripTrackers:
            StripTrackers(host, anyVehicle);
            break;
        case SandboxCmd::SwitchProtagonist:
            SwitchProtagonist(host);
            break;
        case SandboxCmd::ScanOutfits:
            outfits_ = rage::mem::EnumerateOutfitPresets(imageBase, 512u);
            snap_.outfitApplied = -1;
            LogF(host, "wardrobe: %zu loaded outfit preset(s) found", outfits_.size());
            snap_.status = outfits_.empty() ? "No outfit presets could be read in this game build"
                                            : Fmt("%.0f outfit presets found", static_cast<double>(outfits_.size()));
            break;
        case SandboxCmd::ApplyOutfit:
            ApplyOutfit(host, cmd.a);
            break;
        case SandboxCmd::CleanOutfit: {
            const vise::game::NativeInvoker inv(host);
            const bool dirt = inv.invoke_void(N::PED::_SET_OUTFIT_DIRT_LEVEL, ped_, 0.0f);
            const bool wet = inv.invoke_void(N::PED::_SET_OUTFIT_WETNESS_LEVEL, ped_, 0.0f);
            LogF(host, "wardrobe: clean outfit (dirt %s, wetness %s)", dirt ? "ok" : "refused", wet ? "ok" : "refused");
            snap_.status = "Outfit cleaned";
            break;
        }
        case SandboxCmd::RecruitBodyguard:
            RecruitBodyguard(host, imageBase, applied_.guardWeapon);
            break;
        case SandboxCmd::DismissBodyguards:
            DismissBodyguards(host);
            break;
        case SandboxCmd::LightningStrike:
            snap_.status = World(host).force_lightning() ? "Lightning!" : "The game refused the lightning flash";
            break;
        case SandboxCmd::PendingOpcode:
            LogF(host, "pending: \"%s\" needs an opcode or data that is not in the VISE SDK headers yet; "
                       "nothing was sent to the game",
                 cmd.text.c_str());
            snap_.status = cmd.text + ": " + kPendingLabel + ", nothing was sent";
            break;
    }
}

void Sandbox::ClearArea(const vise_host_api_v1* host) noexcept {
    const vise::Vec3 at = Entity(host, ped_).coords(true);
    if (!vise::game::is_finite(at)) {
        snap_.status = "Player position unavailable";
        return;
    }
    // Claim the player's vehicle as a mission entity first so the sweep leaves it alone. The last
    // argument is false so a vehicle another script (a story mission) already owns is not taken.
    if (vehicle_.valid()) {
        (void)vise::game::NativeInvoker(host).invoke_void(N::ENTITY::SET_ENTITY_AS_MISSION_ENTITY, vehicle_, true,
                                                          false);
    }
    // The mask is 64-bit (bits 32-34 included): World::clear_area would truncate it to 32.
    (void)vise::game::Population(host).clear_area(at, kClearAreaRadius, kClearAreaAllFlagsMask);
    (void)vise::game::NativeInvoker(host).invoke_void(N::MISC::CLEAR_AREA_OF_PEDS, at, kClearAreaRadius, true, false,
                                                      static_cast<int32_t>(0));
    snap_.status = Fmt("Cleared everything within %.0f m", kClearAreaRadius);
}

void Sandbox::Nudge(const vise_host_api_v1* host, int32_t axis) noexcept {
    const Entity ent(host, vehicle_.valid() ? vehicle_ : ped_);
    const vise::Vec3 at = ent.coords(true);
    vise::Vec3 dir = axis == 0 ? ent.forward() : vise::Vec3{ 0.0f, 0.0f, 1.0f };
    if (!vise::game::is_finite(at) || !vise::game::is_finite(dir)) {
        snap_.status = "Player position unavailable";
        return;
    }
    (void)ent.set_coords({ at.x + dir.x * kNudgeMeters, at.y + dir.y * kNudgeMeters, at.z + dir.z * kNudgeMeters });
    snap_.status = axis == 0 ? "Nudged forward" : "Nudged up";
}

// currency_stat_presets: cash is an inventory item in this engine (there is no cash stat to set). The grant
// goes through the inventory transaction queue first, the path the game itself uses, and is judged by the
// balance the game's scripts read; only when that balance does not move is the wallet item written directly.
void Sandbox::AddCash(const vise_host_api_v1* host, uintptr_t imageBase, int32_t preset) noexcept {
    if (preset < 0 || preset >= static_cast<int32_t>(std::size(kCashPresets))) {
        return;
    }
    if (cash_.stage == PendingCash::Stage::WaitTransaction) {
        snap_.status = "Cash: still checking the last amount";
        return;
    }
    if (cash_.stage == PendingCash::Stage::AfterDirectWrite) {  // take the follow-up look now
        cash_.elapsedSec = kCashAfterWriteSec;
        cash_.pollSec = kCashPollSec;
        StepCash(host, imageBase, 0.0f);
    }
    cash_ = {};
    cash_.delta = kCashPresets[preset];
    const auto native = ReadCashNative(host, ped_);
    cash_.nativeOk = native.has_value();
    cash_.nativeBefore = native.value_or(0);
    cash_.rawOk = rage::mem::ReadWalletCash(imageBase, cash_.rawBefore);
    LogF(host, "cash: +%s requested; wallet before: inventory native=%s, item in memory=%s", Money(cash_.delta).c_str(),
         MoneyOr(cash_.nativeOk, cash_.nativeBefore).c_str(), MoneyOr(cash_.rawOk, cash_.rawBefore).c_str());

    const bool submitted = rage::mem::SubmitWeaponAcquire(imageBase, ped_, rage::mem::kCurrencyCashHash,
                                                          static_cast<uint32_t>(cash_.delta));
    LogF(host, "cash: inventory acquire transaction (CURRENCY_CASH x %lld) %s", static_cast<long long>(cash_.delta),
         submitted ? "accepted by the queue" : "refused or unavailable");
    if (!submitted) {
        DirectCashWrite(host, imageBase);
        return;
    }
    cash_.stage = PendingCash::Stage::WaitTransaction;
    snap_.status = "Cash: transaction sent, checking the balance...";
}

void Sandbox::StepCash(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept {
    if (cash_.stage == PendingCash::Stage::None) {
        return;
    }
    cash_.elapsedSec += dt;
    cash_.pollSec += dt;
    if (cash_.pollSec < kCashPollSec) {
        return;
    }
    cash_.pollSec = 0.0f;
    const auto native = ReadCashNative(host, ped_);
    int64_t raw = 0;
    const bool rawOk = rage::mem::ReadWalletCash(imageBase, raw);
    const std::string nativeNow = MoneyOr(native.has_value(), native.value_or(0));
    const std::string rawNow = MoneyOr(rawOk, raw);

    if (cash_.stage == PendingCash::Stage::WaitTransaction) {
        const bool nativeMoved = native.has_value() && cash_.nativeOk && *native != cash_.nativeBefore;
        const bool rawMoved = rawOk && cash_.rawOk && raw != cash_.rawBefore;
        if (nativeMoved || rawMoved) {
            LogF(host, "cash: transaction credited after %.2f s: inventory native %s -> %s, item in memory %s -> %s",
                 cash_.elapsedSec, MoneyOr(cash_.nativeOk, cash_.nativeBefore).c_str(), nativeNow.c_str(),
                 MoneyOr(cash_.rawOk, cash_.rawBefore).c_str(), rawNow.c_str());
            snap_.status = "Cash: " + (nativeMoved ? MoneyOr(true, cash_.nativeBefore) + " -> " + nativeNow
                                                   : MoneyOr(true, cash_.rawBefore) + " -> " + rawNow);
            cash_ = {};
        } else if (cash_.elapsedSec >= kCashWaitSec) {
            LogF(host,
                 "cash: transaction did not change the balance in %.1f s (inventory native=%s, item in memory=%s); "
                 "falling back to the direct wallet write",
                 cash_.elapsedSec, nativeNow.c_str(), rawNow.c_str());
            DirectCashWrite(host, imageBase);
        }
        return;
    }
    if (cash_.elapsedSec >= kCashAfterWriteSec) {
        LogF(host, "cash: %.1f s after the direct write: inventory native=%s (before %s), item in memory=%s",
             cash_.elapsedSec, nativeNow.c_str(), MoneyOr(cash_.nativeOk, cash_.nativeBefore).c_str(), rawNow.c_str());
        cash_ = {};
    }
}

// The old path: writes the wallet item in memory. The game may not notice; the logs around it tell.
void Sandbox::DirectCashWrite(const vise_host_api_v1* host, uintptr_t imageBase) noexcept {
    int64_t before = 0;
    int64_t after = 0;
    if (!rage::mem::AddWalletCash(imageBase, cash_.delta, before, after)) {
        snap_.status = "Cash is not available right now";
        LogF(host, "cash: direct wallet write failed: the wallet could not be read or written");
        cash_ = {};
        return;
    }
    const auto native = ReadCashNative(host, ped_);
    const std::string change = Money(before) + " -> " + Money(after);
    snap_.status = "Cash: " + change;
    LogF(host, "cash: direct wallet write %s; inventory native right after=%s", change.c_str(),
         MoneyOr(native.has_value(), native.value_or(0)).c_str());
    cash_.stage = PendingCash::Stage::AfterDirectWrite;
    cash_.elapsedSec = 0.0f;
    cash_.pollSec = 0.0f;
}

// Puts the spawn point ahead of where the player is right now, on the ground when it is near their level.
// "Ahead" comes from the engine's own forward vector; the heading is only a fallback, because its convention
// on this build has not been proven in game (rotation and the forward vector have, through Car Flight).
bool Sandbox::AimSpawn(const vise_host_api_v1* host) noexcept {
    const Entity anchor(host, vehicle_.valid() ? vehicle_ : ped_);
    const vise::Vec3 at = anchor.coords(true);
    const float heading = anchor.heading_rad();
    const vise::Vec3 fwd = anchor.forward();
    const vise::Vec3 rot = anchor.rotation_rad();
    if (!anchor.valid() || !vise::game::is_finite(at)) {
        return false;
    }
    float fx = 0.0f;
    float fy = 0.0f;
    const float len = vise::game::is_finite(fwd) ? std::hypot(fwd.x, fwd.y) : 0.0f;
    const bool fromForward = len > 0.1f;
    if (fromForward) {
        fx = fwd.x / len;
        fy = fwd.y / len;
    } else if (std::isfinite(heading)) {
        fx = -std::sin(heading);
        fy = std::cos(heading);
    } else {
        return false;
    }
    const float ahead = vehicle_.valid() ? kSpawnAheadInVehicle : kSpawnAheadOnFoot;
    spawn_.pos = { at.x + fx * ahead, at.y + fy * ahead, at.z };
    spawn_.headingRad = std::atan2(-fx, fy);  // the SDK convention: forward = (-sin h, cos h)
    const auto surface = FindSurface(host, spawn_.pos.x, spawn_.pos.y, { at.z + 3.0f });
    if (surface && std::fabs(surface->z - at.z) < kSpawnGroundRange) {
        spawn_.pos.z = surface->z;
    }
    spawn_.pos.z += 0.5f;
    LogF(host,
         "spawn: aim from %s at (%.2f, %.2f, %.2f): GET_ENTITY_HEADING=%.3f rot.z=%.3f forward=(%.3f, %.3f, %.3f) "
         "-> aimed (%.2f, %.2f, %.2f) heading=%.3f [%s]",
         vehicle_.valid() ? "vehicle" : "ped", at.x, at.y, at.z, heading, rot.z, fwd.x, fwd.y, fwd.z, spawn_.pos.x,
         spawn_.pos.y, spawn_.pos.z, spawn_.headingRad, fromForward ? "forward vector" : "heading fallback");
    return true;
}

void Sandbox::StartSpawn(const vise_host_api_v1* host, const std::string& rawName) noexcept {
    const std::string name = Trim(rawName);
    if (spawn_.phase != PendingSpawn::Phase::None) {
        snap_.status = "A vehicle is already spawning";
        return;
    }
    if (name.empty()) {
        snap_.status = "Type a vehicle model name first";
        return;
    }
    if (!IsSafeModelName(name)) {
        snap_.status = "Not a model name (letters, digits and _ only): " + name.substr(0, 40);
        LogF(host, "sanitizer: refused model name of %zu characters", name.size());
        return;
    }
    const World world(host);
    const uint64_t model = vise::game::model_hash64(name);
    if (!world.is_model_valid(model) || !world.is_model_vehicle(model)) {
        snap_.status = "Unknown vehicle model: " + name;
        return;
    }
    (void)world.request_model(model);
    spawn_ = {};
    spawn_.phase = PendingSpawn::Phase::WaitModel;
    spawn_.name = name;
    spawn_.model = model;
    snap_.status = "Loading " + name + "...";
}

void Sandbox::StepSpawn(const vise_host_api_v1* host, uintptr_t imageBase, float dt) noexcept {
    if (spawn_.phase == PendingSpawn::Phase::None) {
        return;
    }
    const World world(host);
    auto finish = [&](std::string status) {
        (void)world.release_model(spawn_.model);
        LogF(host, "spawn: %s", status.c_str());
        snap_.status = std::move(status);
        spawn_ = {};
    };
    spawn_.elapsedSec += dt;
    spawn_.pollSec += dt;
    if (spawn_.elapsedSec > kSpawnTimeoutSec) {
        if (spawn_.phase == PendingSpawn::Phase::WaitPool) {  // the engine accepted it: it may still appear
            orphan_ = {};
            orphan_.active = true;
            orphan_.name = spawn_.name;
            orphan_.model = spawn_.model;
            orphan_.pos = spawn_.pos;
            orphan_.before = spawn_.before;
        }
        finish("Vehicle spawn timed out: " + spawn_.name);
        return;
    }
    if (spawn_.pollSec < kSpawnPollSec) {
        return;
    }
    spawn_.pollSec = 0.0f;

    if (spawn_.phase == PendingSpawn::Phase::WaitModel) {
        if (!world.has_model_loaded(spawn_.model)) {
            return;
        }
        if (!AimSpawn(host)) {  // now, not at the request: the player moves while the model streams in
            finish("Player position unavailable");
            return;
        }
        if (!rage::mem::SnapshotVehiclePool(imageBase, spawn_.before)) {
            finish("Vehicle spawner unavailable in this game build");
            return;
        }
        const int status = rage::mem::SubmitVehicleCreate(imageBase, spawn_.model, spawn_.pos, spawn_.headingRad);
        if (status == rage::mem::kVehicleCreateBusy) {
            return;  // engine queue busy: retry next poll
        }
        if (status != rage::mem::kVehicleCreateAccepted) {
            finish("Vehicle spawn rejected (status " + std::to_string(status) + ")");
            return;
        }
        spawn_.phase = PendingSpawn::Phase::WaitPool;
        LogF(host, "spawn: create request for %s accepted by the engine", spawn_.name.c_str());
        snap_.status = "Spawning " + spawn_.name + "...";
        return;
    }

    vise::NativeHandle found{};
    const int match = rage::mem::FindSpawnedVehicle(host, imageBase, spawn_.before, spawn_.model, spawn_.pos, found);
    if (match < 0) {
        finish("Vehicle pool changed during spawn");
        return;
    }
    if (match == 0) {
        return;
    }
    if (match > 1) {  // two new vehicles of this model nearby: seating or deleting the wrong one is worse
        finish("Spawned " + spawn_.name + ", but another new one is nearby: not seated");
        return;
    }
    const vise::game::NativeInvoker inv(host);
    (void)inv.invoke_void(N::ENTITY::SET_ENTITY_AS_MISSION_ENTITY, found, true, true);

    // The engine may place the vehicle elsewhere than asked: log where it went, then put it where it was aimed.
    const Entity car(host, found);
    const vise::Vec3 got = car.coords(true);
    LogF(host, "spawn: vehicle %llx created at (%.2f, %.2f, %.2f) heading=%.3f; aimed (%.2f, %.2f, %.2f), off by %.2f m",
         Id(found), got.x, got.y, got.z, car.heading_rad(), spawn_.pos.x, spawn_.pos.y, spawn_.pos.z,
         std::hypot(got.x - spawn_.pos.x, got.y - spawn_.pos.y, got.z - spawn_.pos.z));
    (void)car.set_coords_and_heading(spawn_.pos, spawn_.headingRad, false, false, 0.0f);
    (void)Vehicle(host, found).set_on_ground_properly();
    const vise::Vec3 fixedAt = car.coords(true);
    LogF(host, "spawn: vehicle moved to (%.2f, %.2f, %.2f) heading=%.3f rot.z=%.3f", fixedAt.x, fixedAt.y, fixedAt.z,
         car.heading_rad(), car.rotation_rad().z);
    const vise::NativeHandle previous = (applied_.despawnPrevious && lastSpawned_.valid() && !Same(lastSpawned_, found))
                                            ? lastSpawned_
                                            : vise::NativeHandle{};
    if (ped_.valid() && applied_.spawnInside && Entity(host, found).exists()) {
        SeatPlayerIn(host, found, previous);
    } else {
        DeleteVehicle(host, previous);
    }
    lastSpawned_ = found;
    for (const vise::NativeHandle old : spawned_.Add(found, ped_.valid() && seated_ ? vehicle_ : vise::NativeHandle{})) {
        deleteQueue_.push_back(old);
        LogF(host, "sanitizer: over %zu spawned vehicles, the oldest (%llx) is deleted", kMaxTrackedSpawns, Id(old));
    }
    finish("Spawned " + spawn_.name);
}

void Sandbox::RemoveAllWeapons(const vise_host_api_v1* host) noexcept {
    const vise::game::NativeInvoker inv(host);
    const Weapon weapons(host);
    // Every carry class (1..3), as upstream's loadout reset does; then the held item and any catalog leftover.
    int categoryCalls = 0;
    for (int32_t carryClass = 1; carryClass <= 3; ++carryClass) {
        categoryCalls += inv.invoke_void(N::WEAPON::_REMOVE_ALL_PED_WEAPONS_OF_CATEGORY, ped_, carryClass) ? 1 : 0;
    }
    (void)inv.invoke_void(kRemovePedActiveItem, ped_, true, false);
    int leftovers = 0;
    for (const WeaponEntry& w : kWeaponCatalog) {
        if (weapons.ped_has(ped_, w.key)) {
            ++leftovers;
            (void)inv.invoke_void(kRemoveWeaponOfType, ped_, w.key, true);
        }
    }
    (void)weapons.equip(ped_, kUnarmedHash, true);
    LogF(host, "weapons: removed by carry class (%d of 3 calls accepted); catalog weapons still held after that: %d",
         categoryCalls, leftovers);
}

void Sandbox::SeatPlayerIn(const vise_host_api_v1* host, vise::NativeHandle vehicle,
                           vise::NativeHandle previous) noexcept {
    if (!ped_.valid() || !Entity(host, vehicle).exists()) {
        return;
    }
    EndSeat(host);  // a spawn that was still being seated gives way to this one
    const vise::game::NativeInvoker inv(host);
    // A new vehicle can start locked or needing keys; the warp does not get past either.
    UnlockAndHotwire(host, vehicle, nullptr);
    // Only the warp task: SET_PED_INTO_VEHICLE sent next to it can clear the ped's tasks, the warp included.
    seat_ = {};
    seat_.active = true;
    seat_.vehicle = vehicle;
    seat_.previous = previous;
    seat_.attempts = 1;
    const bool sent = Vehicle(host, vehicle).warp_ped_into(ped_, -1);
    LogF(host, "seat: attempt 1 into vehicle %llx: unlocked, engine on, warp task to the driver seat %s", Id(vehicle),
         sent ? "sent" : "refused by the host");
}

// Stops seating and deletes the replaced vehicle, unless the player is still in it.
void Sandbox::EndSeat(const vise_host_api_v1* host) noexcept {
    if (!Same(seat_.previous, vehicle_)) {
        DeleteVehicle(host, seat_.previous);
    }
    seat_ = {};
}

void Sandbox::DeleteVehicle(const vise_host_api_v1* host, vise::NativeHandle veh) noexcept {
    if (!veh.valid()) {
        return;
    }
    Entity old(host, veh);
    if (old.exists()) {
        (void)old.delete_entity_safe(true);
    }
}

void Sandbox::StepSeat(const vise_host_api_v1* host, float dt) noexcept {
    if (!seat_.active) {
        return;
    }
    seat_.elapsedSec += dt;
    seat_.retrySec += dt;
    if (!Entity(host, seat_.vehicle).exists()) {
        LogF(host, "seat: vehicle %llx is gone after %.1f s", Id(seat_.vehicle), seat_.elapsedSec);
        EndSeat(host);
        return;
    }
    // vehicle_ also names a vehicle the player is only getting into, so it must agree with seated_.
    const vise::game::NativeInvoker inv(host);
    if (seated_ && Same(vehicle_, seat_.vehicle)) {
        LogF(host, "seat: player inside vehicle %llx after %.2f s and %d attempt(s) (IS_PED_IN_VEHICLE=%d)",
             Id(seat_.vehicle), seat_.elapsedSec, seat_.attempts,
             inv.call<bool>(N::PED::IS_PED_IN_VEHICLE, ped_, seat_.vehicle, false) ? 1 : 0);
        EndSeat(host);
        return;
    }
    if (seat_.elapsedSec > kSeatTimeoutSec || !ped_.valid()) {
        LogF(host, "seat: gave up after %.1f s and %d attempt(s); player vehicle=%llx seated=%d", seat_.elapsedSec,
             seat_.attempts, Id(vehicle_), seated_ ? 1 : 0);
        snap_.status = "Spawned, but could not seat the player";
        EndSeat(host);
        return;
    }
    if (!seat_.lastResortSent && seat_.elapsedSec >= kSeatLastResortSec) {
        seat_.lastResortSent = true;
        seat_.retrySec = 0.0f;
        ++seat_.attempts;
        const bool sent = inv.invoke_void(N::PED::SET_PED_INTO_VEHICLE, ped_, seat_.vehicle, int32_t{ -1 });
        LogF(host, "seat: attempt %d: last resort SET_PED_INTO_VEHICLE %s", seat_.attempts, sent ? "sent" : "refused");
    } else if (seat_.retrySec >= kSeatRetrySec) {
        seat_.retrySec = 0.0f;
        ++seat_.attempts;
        const bool sent = Vehicle(host, seat_.vehicle).warp_ped_into(ped_, -1);
        LogF(host, "seat: attempt %d: warp task %s (player vehicle=%llx seated=%d)", seat_.attempts,
             sent ? "sent" : "refused", Id(vehicle_), seated_ ? 1 : 0);
    }
}

void Sandbox::Paint(const vise_host_api_v1* host, uintptr_t imageBase, vise::NativeHandle veh, int32_t preset) noexcept {
    if (preset < 0 || preset >= static_cast<int32_t>(std::size(kPaintPresets))) {
        return;
    }
    if (rage::mem::StepPaintScan(host, imageBase, paintScan_, kPaintScanBudget)) {
        paint_ = {};
        ApplyPaint(host, veh, preset);
        return;
    }
    if (!paintScan_.started) {
        snap_.status = "Paint catalog unavailable in this game build";
        LogF(host, "paint: the paint catalog cannot be read");
        return;
    }
    paint_ = { true, veh, preset };  // the rest of the catalog is read over the next ticks
    snap_.status = "Reading the paint catalog...";
    LogF(host, "paint: reading the paint catalog (%u of %u entries so far)", paintScan_.next, paintScan_.count);
}

void Sandbox::StepPaint(const vise_host_api_v1* host, uintptr_t imageBase) noexcept {
    if (!paint_.active) {
        return;
    }
    if (!Entity(host, paint_.vehicle).exists()) {
        paint_ = {};
        snap_.status = "Paint cancelled: the vehicle is gone";
        LogF(host, "paint: cancelled, the vehicle is gone");
        return;
    }
    if (!rage::mem::StepPaintScan(host, imageBase, paintScan_, kPaintScanBudget)) {
        return;
    }
    const PendingPaint p = paint_;
    paint_ = {};
    ApplyPaint(host, p.vehicle, p.preset);
}

void Sandbox::ApplyPaint(const vise_host_api_v1* host, vise::NativeHandle veh, int32_t preset) noexcept {
    const PaintPreset& p = kPaintPresets[preset];
    const uint32_t primary =
        rage::mem::ClosestPaint(paintScan_.items, p.primary[0], p.primary[1], p.primary[2], rage::mem::kSlotPaint1);
    // A secondary colour from any other slot would replace the primary just applied.
    const bool hasSecondary = std::any_of(paintScan_.items.begin(), paintScan_.items.end(), [](const rage::mem::PaintItem& i) {
        return i.slotHash == rage::mem::kSlotPaint2;
    });
    const uint32_t secondary = hasSecondary ? rage::mem::ClosestPaint(paintScan_.items, p.secondary[0], p.secondary[1],
                                                                      p.secondary[2], rage::mem::kSlotPaint2)
                                            : 0u;
    if (primary == 0u && secondary == 0u) {
        snap_.status = "Paint catalog unavailable in this game build";
        LogF(host, "paint: no paint items in the catalog (%zu read)", paintScan_.items.size());
        paintScan_ = {};  // read it again next time
        return;
    }
    const Vehicle v(host, veh);
    (void)v.set_mod_kit(0);  // the SDK documents kit 0 as a no-op here; paint does not depend on it
    bool confirmed = true;
    auto apply = [&](uint32_t item, uint32_t slot) {
        if (item == 0u) {
            return;
        }
        (void)v.add_mod_item(item);
        const uint32_t old = v.current_mod_in_slot(slot);
        if (!v.is_mod_installed(item) && old != 0u && old != item) {  // occupied slot: free it, then add again
            (void)v.remove_mod_item(old);
            (void)v.add_mod_item(item);
        }
        confirmed = confirmed && v.is_mod_installed(item);
    };
    apply(primary, rage::mem::kSlotPaint1);
    apply(secondary, rage::mem::kSlotPaint2);
    snap_.status = std::string(confirmed ? "Paint: " : "Paint sent, not confirmed by the game: ") + p.name;
    LogF(host,
         "paint: %s on vehicle %llx (catalog %zu items): primary item %08X -> slot now %08X, secondary item %08X -> "
         "slot now %08X, confirmed=%d",
         p.name, Id(veh), paintScan_.items.size(), primary, v.current_mod_in_slot(rage::mem::kSlotPaint1), secondary,
         v.current_mod_in_slot(rage::mem::kSlotPaint2), confirmed ? 1 : 0);
}

void Sandbox::BeginTeleport(const vise_host_api_v1* host, vise::Vec3 pos, float headingRad, bool snapGround) noexcept {
    if (!vise::game::is_finite(pos)) {
        return;
    }
    vise::game::Streaming streaming(host);
    if (streaming.is_player_switch_in_progress()) {
        snap_.status = "Teleport skipped: character switch in progress";
        return;
    }
    if (teleport_.active && teleport_.loadScene) {
        (void)streaming.load_scene_stop();
    }
    const bool useVeh = seated_;  // a vehicle the player is only getting into stays behind
    const vise::NativeHandle held = teleport_.active ? teleport_.target : vise::NativeHandle{};
    if (held.valid() && !Same(held, useVeh ? vehicle_ : ped_) && !Same(held, noclipTarget_) &&
        Entity(host, held).exists()) {
        (void)Entity(host, held).freeze_entity_position(false);  // the interrupted teleport was holding it
    }
    teleport_ = {};
    teleport_.active = true;
    teleport_.isVehicle = useVeh;
    teleport_.snapGround = snapGround;
    teleport_.target = useVeh ? vehicle_ : ped_;
    teleport_.pos = pos;
    teleport_.headingRad = headingRad;

    const Entity target(host, teleport_.target);
    const vise::Vec3 cur = target.coords(true);
    (void)streaming.request_collision_at_coord(pos);
    (void)streaming.set_focus_pos_and_vel(pos, {});
    const float dist = std::hypot(pos.x - cur.x, pos.y - cur.y, pos.z - cur.z);
    LogF(host, "teleport: %s %llx from (%.1f, %.1f, %.1f) to (%.1f, %.1f, %.1f) heading=%.3f, %.0f m, ground probe=%d",
         useVeh ? "vehicle" : "player", Id(teleport_.target), cur.x, cur.y, cur.z, pos.x, pos.y, pos.z, headingRad, dist,
         snapGround ? 1 : 0);
    if (dist > 80.0f || snapGround) {
        (void)target.freeze_entity_position(true);
        if (streaming.is_load_scene_active()) {
            (void)streaming.load_scene_stop();
        }
        teleport_.loadScene = streaming.load_scene_start_sphere(pos, 60.0f, 0);
        snap_.status = "Loading the destination...";
        if (teleport_.loadScene || snapGround) {
            return;
        }
    }
    FinishTeleport(host, pos.z, false, true);
}

void Sandbox::StepTeleport(const vise_host_api_v1* host, float dt) noexcept {
    if (!teleport_.active) {
        return;
    }
    teleport_.elapsedSec += dt;
    if (!Entity(host, teleport_.target).exists()) {
        vise::game::Streaming streaming(host);
        if (teleport_.loadScene) {
            (void)streaming.load_scene_stop();
        }
        (void)streaming.clear_focus();
        teleport_ = {};
        snap_.status = "Teleport cancelled";
        LogF(host, "teleport: cancelled, the target is gone");
        return;
    }
    vise::game::Streaming streaming(host);
    (void)streaming.request_collision_at_coord(teleport_.pos);
    const bool loaded = !teleport_.loadScene || streaming.is_load_scene_loaded();
    const bool waited = teleport_.elapsedSec >= kTeleportSceneWaitSec;
    if (!waited && (!loaded || teleport_.elapsedSec < 0.05f)) {
        return;
    }
    if (!teleport_.snapGround) {
        FinishTeleport(host, teleport_.pos.z, false, true);
        return;
    }
    // Probing from the sky down always lands in the open, never inside a building or below the terrain.
    const auto surface = FindSurface(host, teleport_.pos.x, teleport_.pos.y,
                                     { 1000.0f, 800.0f, 600.0f, 400.0f, 250.0f, 120.0f, teleport_.pos.z + 50.0f,
                                       teleport_.pos.z + 2.0f });
    if (surface && !teleport_.probeLogged) {
        teleport_.probeLogged = true;
        LogF(host, "teleport: surface at z=%.2f (ground=%d water=%d) after %.1f s, scene loaded=%d", surface->z,
             surface->ground ? 1 : 0, surface->water ? 1 : 0, teleport_.elapsedSec, loaded ? 1 : 0);
    }
    if (surface && (surface->ground || waited)) {
        const float clearance = teleport_.isVehicle && !surface->water ? 0.5f : 1.0f;
        FinishTeleport(host, surface->z + clearance, surface->water, true);
    } else if (teleport_.elapsedSec >= kTeleportSurfaceWaitSec) {
        FinishTeleport(host, teleport_.pos.z, false, false);
    }
}

void Sandbox::FinishTeleport(const vise_host_api_v1* host, float z, bool onWater, bool grounded) noexcept {
    const Entity target(host, teleport_.target);
    (void)target.set_coords_and_heading({ teleport_.pos.x, teleport_.pos.y, z }, teleport_.headingRad, false, false, 0.0f);
    if (teleport_.isVehicle && !onWater) {  // over water this would put it on the sea bed
        (void)Vehicle(host, teleport_.target).set_on_ground_properly();
    }
    if (!Same(teleport_.target, noclipTarget_)) {  // noclip keeps its own entity frozen
        (void)target.freeze_entity_position(false);
    }
    vise::game::Streaming streaming(host);
    if (teleport_.loadScene) {
        (void)streaming.load_scene_stop();
    }
    (void)streaming.clear_focus();
    const vise::Vec3 landed = target.coords(true);
    LogF(host, "teleport: placed at z=%.2f (water=%d, ground found=%d) after %.1f s; now at (%.2f, %.2f, %.2f)", z,
         onWater ? 1 : 0, grounded ? 1 : 0, teleport_.elapsedSec, landed.x, landed.y, landed.z);
    snap_.status = Fmt(grounded ? "Teleported to (%.1f, %.1f, %.1f)" : "Teleported to (%.1f, %.1f, %.1f), no ground found",
                       teleport_.pos.x, teleport_.pos.y, z);
    snap_.pos[0] = teleport_.pos.x;
    snap_.pos[1] = teleport_.pos.y;
    snap_.pos[2] = z;
    teleport_ = {};
}

} // namespace vc
