// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from letilav0/VISE (plugins/vise-menu/src/scarlett_runtime.cpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include "game_memory.h"

#include "rage_runtime.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace vc::rage::mem {

namespace {

constexpr uintptr_t kRvaVehicleCreateSubmit = 0x04ABE250u;
constexpr uintptr_t kRvaVehiclePoolPtr = 0x0ABBE8C8u;
constexpr uintptr_t kRvaEntityToGuid = 0x002A6520u;
constexpr uintptr_t kRvaPedResolve = 0x0526E340u;
constexpr uintptr_t kRvaInventoryById = 0x004DD470u;
constexpr uintptr_t kRvaWeaponTxSubmit = 0x02EE4C60u;
constexpr uintptr_t kRvaWeaponInvalidTx = 0x0AB3CD80u;
constexpr uintptr_t kRvaItemDatabaseBase = 0x0AB83EC0u;
constexpr uintptr_t kRvaModItemCatalog = 0x0AB83EB8u;
constexpr uintptr_t kRvaLocalPlayerInventory = 0x02EDE700u;
constexpr uintptr_t kRvaItemDefLookup = 0x03338D40u;
constexpr uintptr_t kRvaInventoryForEach = 0x02EB7360u;
constexpr uintptr_t kRvaInventoryFindFirst = 0x02EB7310u;
constexpr uintptr_t kRvaPedPoolPtr = 0x0ABB6918u;
constexpr uintptr_t kRvaPresetOutfitGroupCount = 0x0AB567B8u;  // outfit manager preset table (hash groups of 16)
constexpr uintptr_t kRvaPresetOutfitGroups = 0x0AB567C0u;
constexpr uintptr_t kInventoryItemQuantity = 0x18u;   // i64
constexpr uint32_t kTraitPaint = 0x03u;
constexpr uintptr_t kMaxUserAddress = 0x00007FFFFFFEFFFFull;

constexpr uint64_t kGetPurchasablePaintRgb = vise::natives::VEHICLE::_GET_PURCHASABLE_PAINT_RGB;
constexpr uint64_t kGetModItemSlot = vise::natives::VEHICLE::_GET_VEHICLE_MOD_ITEM_SLOT;

bool Readable(uintptr_t addr, size_t bytes) noexcept {
    if (addr < 0x10000u || bytes == 0u || addr > kMaxUserAddress - bytes) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    return addr + bytes <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

bool SafeReadBytes(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!Readable(addr, len)) {
        return false;
    }
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool SafeRead(uintptr_t addr, T& out) noexcept {
    return SafeReadBytes(addr, &out, sizeof(T));
}

bool IsCode(uintptr_t addr) noexcept {
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return addr != 0u && VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) &&
           mbi.State == MEM_COMMIT && (mbi.Protect & kExec) != 0u && (mbi.Protect & PAGE_GUARD) == 0u;
}

struct alignas(16) EngineVec3 {
    float x, y, z, pad;
};

struct alignas(16) VehicleCreateRequest {
    uint64_t model;
    uint32_t randomType;
    uint32_t reserved0;
    void* variation;
    uint32_t variationHash;
    int32_t region;
    EngineVec3 position;
    float heading;
    float groundOffset;
    uint8_t flags[0x18];
    float tuning;
    float placementRadius;
    uint64_t reserved1;
    uint32_t modCapacity;
    uint32_t modCount;
    uint32_t* mods;
    uint32_t inlineMods[9];
    uint32_t reserved2[3];
    EngineVec3 rotation;
    uint32_t scriptHash;
    int32_t sourceIndex;
    float extraTuning;
    uint32_t reserved3;
};
static_assert(sizeof(VehicleCreateRequest) == 0xC0);
static_assert(offsetof(VehicleCreateRequest, position) == 0x20);
static_assert(offsetof(VehicleCreateRequest, flags) == 0x38);
static_assert(offsetof(VehicleCreateRequest, mods) == 0x68);
static_assert(offsetof(VehicleCreateRequest, extraTuning) == 0xB8);

struct RawPool {
    uintptr_t storage;
    uint32_t stride;
    uint32_t capacity;
    uint32_t used;
    uint32_t reserved;
    uintptr_t pages;
    uint64_t freeHead;
    uintptr_t slots;
    uint32_t mask;
    uint32_t padding;
};
static_assert(sizeof(RawPool) == 0x38 && offsetof(RawPool, slots) == 0x28);

struct alignas(16) WeaponAcquireRequest {
    uint8_t reserved[0x28];
    uint64_t slotOverride;
    uint8_t context[0x34];
    uint32_t weaponKey;
    uint32_t sourceContext;
    uint32_t sourceInventory;
    uint32_t reason;
    uint32_t ammoQuantity;
    uint32_t slotKey;
    uint32_t reservedAfterSlot;
    uint8_t flags[8];
    uint8_t padTail[8];
};
static_assert(offsetof(WeaponAcquireRequest, weaponKey) == 0x64);
static_assert(offsetof(WeaponAcquireRequest, reason) == 0x70);
static_assert(sizeof(WeaponAcquireRequest) == 0x90);

bool ReadVehiclePool(uintptr_t base, RawPool& out) noexcept {
    uintptr_t poolPtr = 0u;
    return SafeRead(base + kRvaVehiclePoolPtr, poolPtr) && SafeRead(poolPtr, out) && out.storage != 0u &&
           out.slots != 0u && out.stride == 0x100u && out.capacity > 0u && out.capacity <= 16384u &&
           out.mask == 0x1FFFFu;
}

uint32_t SehSubmitVehicleCreate(uintptr_t base, VehicleCreateRequest* req, int* outStatus) noexcept {
    alignas(16) uintptr_t emptyCallbacks[12]{};
    __try {
        const auto submit = reinterpret_cast<uint32_t (*)(VehicleCreateRequest*, const void*, int*)>(
            base + kRvaVehicleCreateSubmit);
        return submit(req, emptyCallbacks, outStatus);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outStatus = -1;
        return 0xFFFFFFFFu;
    }
}

bool SehEntityToGuid(uintptr_t base, uintptr_t entity, vise::NativeHandle* out) noexcept {
    __try {
        const auto fn = reinterpret_cast<void (*)(void*, vise::NativeHandle*, int)>(base + kRvaEntityToGuid);
        fn(reinterpret_cast<void*>(entity), out, 2);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehSubmitWeaponAcquire(uintptr_t base, const vise::NativeHandle* ped, WeaponAcquireRequest* req,
                            uint32_t* tx) noexcept {
    alignas(16) uint64_t emptyCallback[13]{};
    __try {
        const auto resolvePed = reinterpret_cast<void* (*)(const vise::NativeHandle*)>(base + kRvaPedResolve);
        const auto getInventory = reinterpret_cast<void* (*)(uint32_t)>(base + kRvaInventoryById);
        const uintptr_t entity = reinterpret_cast<uintptr_t>(resolvePed(ped));
        uint32_t entityId = 0u;
        if (entity == 0u || !SafeRead(entity + 0x9Cu, entityId)) {
            return false;
        }
        const uintptr_t inventory = reinterpret_cast<uintptr_t>(getInventory(entityId));
        if (inventory == 0u) {
            return false;
        }
        const auto submit = reinterpret_cast<void (*)(void*, uint32_t*, WeaponAcquireRequest*, void*)>(
            base + kRvaWeaponTxSubmit);
        submit(reinterpret_cast<void*>(inventory + 0x190u), tx, req, emptyCallback);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct alignas(16) InventoryFindCtx {
    uintptr_t* outItem;
    uint32_t keyFilter;
    uint32_t nameHash;
    uint8_t pad[0x40];
    uintptr_t callback;
    uint64_t padTail;
};
static_assert(offsetof(InventoryFindCtx, nameHash) == 0x0C && offsetof(InventoryFindCtx, callback) == 0x50 &&
              sizeof(InventoryFindCtx) == 0x60);

// Address of the wallet's cash item, 0 when the player has none (or the inventory is not up yet).
uintptr_t SehFindWalletCash(uintptr_t base) noexcept {
    uintptr_t item = 0u;
    __try {
        void* const inventory = reinterpret_cast<void* (*)()>(base + kRvaLocalPlayerInventory)();
        const void* const pathset =
            inventory ? reinterpret_cast<const void* (*)(uint32_t)>(base + kRvaItemDefLookup)(kWalletPathsetHash) : nullptr;
        if (!pathset) {
            return 0u;
        }
        InventoryFindCtx ctx{};
        ctx.outItem = &item;
        ctx.nameHash = kCurrencyCashHash;
        ctx.callback = base + kRvaInventoryFindFirst;
        reinterpret_cast<void (*)(void*, const void*, InventoryFindCtx*)>(base + kRvaInventoryForEach)(inventory, pathset,
                                                                                                      &ctx);
        return item;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

bool SafeWriteI64(uintptr_t addr, int64_t value) noexcept {
    if (!Readable(addr, sizeof(value))) {
        return false;
    }
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool GuidSane(const vise::NativeHandle& g) noexcept {
    // Half-built pool slots report all-ones lanes; DOES_ENTITY_EXIST would jump through them.
    const uint32_t lanes[] = { static_cast<uint32_t>(g.lo), static_cast<uint32_t>(g.lo >> 32u),
                               static_cast<uint32_t>(g.hi), static_cast<uint32_t>(g.hi >> 32u) };
    return g.valid() && std::none_of(std::begin(lanes), std::end(lanes), [](uint32_t l) { return l == 0xFFFFFFFFu; });
}

} // namespace

// The RVAs below are only valid for a build whose profile says `engine_routines = 1`. On any other
// build the address would be executable and wrong, so the call must be refused before it happens.
bool EngineAllowed() noexcept {
    return rage::EngineRoutinesAllowed();
}

bool SnapshotVehiclePool(uintptr_t imageBase, VehiclePoolSnapshot& out) noexcept {
    out = {};
    RawPool raw{};
    if (imageBase == 0u || !EngineAllowed() || !ReadVehiclePool(imageBase, raw)) {
        return false;
    }
    out.storage = raw.storage;
    out.slots = raw.slots;
    out.stride = raw.stride;
    out.capacity = raw.capacity;
    out.mask = raw.mask;
    try {
        out.states.resize(raw.capacity);
    } catch (...) {
        return false;
    }
    return SafeReadBytes(raw.slots, out.states.data(), out.states.size() * sizeof(uint32_t));
}

int SubmitVehicleCreate(uintptr_t imageBase, uint64_t model64, vise::Vec3 pos, float headingRad) noexcept {
    if (imageBase == 0u || model64 == 0u || !EngineAllowed() || !IsCode(imageBase + kRvaVehicleCreateSubmit)) {
        return -1;
    }
    VehicleCreateRequest req{};
    req.model = model64;
    req.region = -1;
    req.position = { pos.x, pos.y, pos.z, 0.0f };
    req.heading = headingRad;
    req.flags[0x3Au - 0x38u] = 1u;
    req.flags[0x45u - 0x38u] = 1u;
    req.placementRadius = 3.0f;
    req.modCapacity = 9u;
    req.mods = req.inlineMods;
    req.sourceIndex = -1;
    int status = -1;
    const uint32_t requestId = SehSubmitVehicleCreate(imageBase, &req, &status);
    if (status == kVehicleCreateAccepted && requestId == 0xFFFFFFFFu) {
        return -1;
    }
    return status;
}

int FindSpawnedVehicle(const vise_host_api_v1* host,
                       uintptr_t imageBase,
                       const VehiclePoolSnapshot& before,
                       uint64_t model64,
                       vise::Vec3 pos,
                       vise::NativeHandle& out) noexcept {
    out = {};
    RawPool raw{};
    if (imageBase == 0u || !EngineAllowed() || !IsCode(imageBase + kRvaEntityToGuid) ||
        !ReadVehiclePool(imageBase, raw) ||
        raw.storage != before.storage || raw.slots != before.slots || raw.capacity != before.capacity ||
        before.states.size() != raw.capacity) {
        return -1;
    }
    std::vector<uint32_t> after;
    try {
        after.resize(raw.capacity);
    } catch (...) {
        return -1;
    }
    if (!SafeReadBytes(raw.slots, after.data(), after.size() * sizeof(uint32_t))) {
        return -1;
    }

    int matches = 0;
    for (size_t i = 0; i < after.size(); ++i) {
        if (after[i] == before.states[i] || (after[i] & raw.mask) == raw.mask) {
            continue;
        }
        const uintptr_t entity = raw.storage + i * raw.stride;
        uint8_t entityType = 0u;
        uintptr_t archetype = 0u;
        uint64_t model = 0u;
        if (!SafeRead(entity + 0x30u, entityType) || entityType != 2u || !SafeRead(entity + 0x20u, archetype) ||
            !SafeRead(archetype + 0x60u, model) || model != model64) {
            continue;
        }
        alignas(16) vise::NativeHandle guid{};
        if (!SehEntityToGuid(imageBase, entity, &guid) || !GuidSane(guid)) {
            continue;
        }
        const vise::game::Entity ent(host, guid);
        if (!ent.exists()) {
            continue;
        }
        const vise::Vec3 p = ent.coords(true);
        if (!vise::game::is_finite(p) || std::hypot(p.x - pos.x, p.y - pos.y, p.z - pos.z) > 25.0f) {
            continue;
        }
        out = guid;
        if (++matches > 1) {
            return 2;
        }
    }
    return matches;
}

bool SubmitWeaponAcquire(uintptr_t imageBase, vise::NativeHandle ped, uint32_t weaponKey, uint32_t ammo) noexcept {
    if (imageBase == 0u || !EngineAllowed() || !ped.valid() || weaponKey == 0u ||
        !IsCode(imageBase + kRvaPedResolve) ||
        !IsCode(imageBase + kRvaInventoryById) || !IsCode(imageBase + kRvaWeaponTxSubmit)) {
        return false;
    }
    uint32_t invalidTx = 0u;
    if (!SafeRead(imageBase + kRvaWeaponInvalidTx, invalidTx)) {
        return false;
    }
    WeaponAcquireRequest req{};
    req.slotOverride = 0x100000001ULL;
    req.weaponKey = weaponKey;
    req.reason = 0xE5191663u;
    req.ammoQuantity = ammo;
    req.slotKey = 0xA1212100u;  // no specific slot
    alignas(16) vise::NativeHandle pedCopy = ped;
    uint32_t tx = invalidTx;
    return SehSubmitWeaponAcquire(imageBase, &pedCopy, &req, &tx) && tx != invalidTx;
}

int64_t AddCashClamped(int64_t balance, int64_t delta) noexcept {
    if (delta <= 0 || balance >= kMaxCash) {
        return balance;
    }
    return balance > kMaxCash - delta ? kMaxCash : balance + delta;
}

// Address of the wallet's quantity field, 0 when the wallet cannot be reached.
uintptr_t WalletQuantityAddress(uintptr_t imageBase) noexcept {
    if (imageBase == 0u || !EngineAllowed() || !IsCode(imageBase + kRvaLocalPlayerInventory) ||
        !IsCode(imageBase + kRvaItemDefLookup) ||
        !IsCode(imageBase + kRvaInventoryForEach) || !IsCode(imageBase + kRvaInventoryFindFirst)) {
        return 0u;
    }
    const uintptr_t item = SehFindWalletCash(imageBase);
    return item == 0u ? 0u : item + kInventoryItemQuantity;
}

bool ReadWalletCash(uintptr_t imageBase, int64_t& out) noexcept {
    out = 0;
    const uintptr_t quantity = WalletQuantityAddress(imageBase);
    return quantity != 0u && SafeRead(quantity, out);
}

bool AddWalletCash(uintptr_t imageBase, int64_t delta, int64_t& before, int64_t& after) noexcept {
    before = after = 0;
    const uintptr_t quantity = WalletQuantityAddress(imageBase);
    if (quantity == 0u || !SafeRead(quantity, before)) {
        return false;
    }
    const int64_t target = AddCashClamped(before, delta);
    return SafeWriteI64(quantity, target) && SafeRead(quantity, after) && after == target;
}

bool StepPaintScan(const vise_host_api_v1* host, uintptr_t imageBase, PaintScan& scan, uint32_t budget) {
    if (scan.done) {
        return true;
    }
    if (!scan.started) {
        uintptr_t catalog = 0u;
        if (imageBase == 0u || !EngineAllowed() || !SafeRead(imageBase + kRvaModItemCatalog, catalog) ||
            !SafeRead(imageBase + kRvaItemDatabaseBase, scan.database) || scan.database < 0x10000u ||
            !SafeRead(catalog + 0x14u, scan.count) || scan.count == 0u || scan.count > 32768u ||
            !SafeRead(catalog + 0x18u, scan.offsets)) {
            return false;
        }
        scan.started = true;
        scan.next = 0u;
        scan.items.clear();
    }

    const vise::game::NativeInvoker inv(host);
    const uint32_t end = scan.count - scan.next > budget ? scan.next + budget : scan.count;
    const uintptr_t database = scan.database;
    std::vector<PaintItem>& out = scan.items;
    for (uint32_t i = scan.next; i < end; ++i) {
        uint32_t relOffset = 0u;
        if (!SafeRead(scan.offsets + static_cast<uintptr_t>(i) * sizeof(uint32_t), relOffset) || relOffset == 0u) {
            continue;
        }
        const uintptr_t item = database + relOffset;
        uint8_t validFlag = 0u;
        uint32_t total = 0u;
        uint8_t start = 0u;
        uint8_t idOffsetUnits = 0u;
        uintptr_t traitBase = 0u;
        if (!SafeRead(item + 0x19u, validFlag) || validFlag != 1u || !SafeRead(item + 0x2Cu, total) ||
            !SafeRead(item + 0x70u, start) || !SafeRead(item + 0x71u, idOffsetUnits) ||
            !SafeRead(item + 0x50u, traitBase) || traitBase < 0x10000u || total <= start || total - start > 64u) {
            continue;
        }
        bool isPaint = false;
        for (uint32_t t = 0u; t < total - start && !isPaint; ++t) {
            uint32_t trait = 0u;
            isPaint = SafeRead(traitBase + (idOffsetUnits + t) * 4u, trait) && trait == kTraitPaint;
        }
        uint32_t modHash = 0u;
        if (!isPaint || !SafeRead(item + 0x20u, modHash) || modHash == 0u) {
            continue;
        }
        int32_t r = 0;
        int32_t g = 0;
        int32_t b = 0;
        if (!inv.call<bool>(kGetPurchasablePaintRgb, modHash, &r, &g, &b)) {
            continue;
        }
        const uint32_t slot = inv.call<uint32_t>(kGetModItemSlot, modHash);
        out.push_back({ modHash, slot == 0xFFFFFFFFu ? 0u : slot, static_cast<uint8_t>(std::clamp(r, 0, 255)),
                        static_cast<uint8_t>(std::clamp(g, 0, 255)), static_cast<uint8_t>(std::clamp(b, 0, 255)) });
    }
    scan.next = end;
    scan.done = scan.next >= scan.count;
    return scan.done;
}

std::vector<PaintItem> EnumeratePaints(const vise_host_api_v1* host, uintptr_t imageBase) {
    PaintScan scan;
    (void)StepPaintScan(host, imageBase, scan, 32768u);
    return std::move(scan.items);
}

uint32_t ClosestPaint(const std::vector<PaintItem>& items, uint8_t r, uint8_t g, uint8_t b, uint32_t slotHash) noexcept {
    auto search = [&](bool requireSlot) -> uint32_t {
        uint32_t best = 0u;
        int bestDist = (std::numeric_limits<int>::max)();
        for (const PaintItem& it : items) {
            if (it.modHash == 0u || (requireSlot && it.slotHash != slotHash)) {
                continue;
            }
            const int dr = it.r - r;
            const int dg = it.g - g;
            const int db = it.b - b;
            const int dist = dr * dr + dg * dg + db * db;
            if (dist < bestDist) {
                bestDist = dist;
                best = it.modHash;
            }
        }
        return best;
    };
    const uint32_t inSlot = slotHash != 0u ? search(true) : 0u;
    return inSlot != 0u ? inSlot : search(false);
}

// The ped pool marks a live slot with every mask bit set (the vehicle pool marks a free one that way).
std::vector<NearbyPed> FindNearbyPeds(const vise_host_api_v1* host, uintptr_t imageBase, vise::NativeHandle player,
                                      vise::Vec3 pos, float maxDist, size_t maxResults) noexcept {
    std::vector<NearbyPed> out;
    uintptr_t poolPtr = 0u;
    RawPool raw{};
    if (imageBase == 0u || maxResults == 0u || !EngineAllowed() || !vise::game::is_finite(pos) ||
        !IsCode(imageBase + kRvaEntityToGuid) ||
        !SafeRead(imageBase + kRvaPedPoolPtr, poolPtr) || poolPtr < 0x10000u || !SafeRead(poolPtr, raw) ||
        raw.storage < 0x10000u || raw.slots < 0x10000u || raw.stride < 0x40u || raw.stride > 0x4000u ||
        raw.capacity == 0u || raw.capacity > 16384u || raw.mask == 0u) {
        return out;
    }
    try {
        std::vector<uint32_t> states(raw.capacity);
        if (!SafeReadBytes(raw.slots, states.data(), states.size() * sizeof(uint32_t))) {
            return out;
        }
        for (size_t i = 0; i < states.size(); ++i) {
            if ((states[i] & raw.mask) != raw.mask) {
                continue;
            }
            const uintptr_t entity = raw.storage + i * raw.stride;
            alignas(16) vise::NativeHandle guid{};
            if (!SehEntityToGuid(imageBase, entity, &guid) || !GuidSane(guid) ||
                (guid.lo == player.lo && guid.hi == player.hi)) {
                continue;
            }
            const vise::game::Entity ent(host, guid);
            if (!ent.exists() || ent.is_entity_dead()) {
                continue;
            }
            const vise::Vec3 p = ent.coords(true);
            const float d = std::hypot(p.x - pos.x, p.y - pos.y, p.z - pos.z);
            if (!vise::game::is_finite(p) || !std::isfinite(d) || d > maxDist) {
                continue;
            }
            uintptr_t archetype = 0u;
            uint64_t model = 0u;
            if (SafeRead(entity + 0x20u, archetype) && archetype >= 0x10000u) {
                (void)SafeRead(archetype + 0x60u, model);
            }
            out.push_back({ guid, model, d });
        }
        std::sort(out.begin(), out.end(), [](const NearbyPed& a, const NearbyPed& b) { return a.distance < b.distance; });
        if (out.size() > maxResults) {
            out.resize(maxResults);
        }
    } catch (...) {
        out.clear();
    }
    return out;
}

// Read only: groups of 16 hash slots, a control byte below 0x80 marks a used slot.
std::vector<uint32_t> EnumerateOutfitPresets(uintptr_t imageBase, size_t maxEntries) noexcept {
    std::vector<uint32_t> out;
    uint32_t groupCount = 0u;
    uintptr_t groups = 0u;
    if (imageBase == 0u || maxEntries == 0u || !EngineAllowed() ||
        !SafeRead(imageBase + kRvaPresetOutfitGroupCount, groupCount) ||
        groupCount == 0u || groupCount > 65536u || !SafeRead(imageBase + kRvaPresetOutfitGroups, groups) ||
        groups < 0x10000u) {
        return out;
    }
    try {
        for (uint32_t g = 0u; g < groupCount && out.size() < maxEntries; ++g) {
            const uintptr_t grp = groups + static_cast<uintptr_t>(g) * 0x210u;
            uint8_t ctrl[16]{};
            if (!SafeReadBytes(grp, ctrl, sizeof(ctrl))) {
                break;
            }
            for (size_t slot = 0u; slot < 16u && out.size() < maxEntries; ++slot) {
                uint32_t hash = 0u;
                if (ctrl[slot] < 0x80u && SafeRead(grp + 0x10u + slot * 0x20u, hash) && hash != 0u &&
                    std::find(out.begin(), out.end(), hash) == out.end()) {
                    out.push_back(hash);
                }
            }
        }
        std::sort(out.begin(), out.end());
    } catch (...) {
        out.clear();
    }
    return out;
}

} // namespace vc::rage::mem
