// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from letilav0/VISE (core/src/core_dll.cpp, process_scanner.cpp,
// pattern_scanner.cpp, code_locator.cpp, profile.cpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include "rage_runtime.h"

#include "fault_guard.h"
#include "inline_hook.h"
#include "script_scheduler.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#if defined(_MSC_VER)
#  include <intrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace vc::rage {
namespace {

// Serializes patching of the shared script-tick prologue across every mod that hooks it in one process.
class ScriptHookLock {
public:
    explicit ScriptHookLock(DWORD timeoutMs) noexcept
        : mutex_(CreateMutexW(nullptr, FALSE, L"Local\\Leonida Trainer_ScriptHook_Lock")) {
        if (mutex_ != nullptr) {
            const DWORD r = WaitForSingleObject(mutex_, timeoutMs);
            owned_ = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
        }
    }
    ~ScriptHookLock() {
        if (owned_) {
            ReleaseMutex(mutex_);
        }
        if (mutex_ != nullptr) {
            CloseHandle(mutex_);
        }
    }
    ScriptHookLock(const ScriptHookLock&) = delete;
    ScriptHookLock& operator=(const ScriptHookLock&) = delete;
    bool Owned() const noexcept { return owned_; }

private:
    HANDLE mutex_ = nullptr;
    bool owned_ = false;
};

constexpr uintptr_t kMaxUserAddress = 0x00007FFFFFFEFFFFull;
constexpr DWORD kReadProtectMask =
    PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
    PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
constexpr DWORD kExecProtectMask =
    PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

constexpr uint64_t kScriptPedTaskTypeHash = 0x50C400F33D4A0D55ULL;
constexpr uint64_t kScriptObjectTaskTypeHash = 0x5A67CA801EB43EC7ULL;
constexpr uint64_t kScriptVehicleTaskTypeHash = 0xB160382E3F59FF92ULL;

constexpr uint8_t kScriptTaskFlagPed = 0x01u;
constexpr uint8_t kScriptTaskFlagObject = 0x02u;
constexpr uint8_t kScriptTaskFlagVehicle = 0x04u;
constexpr uint8_t kScriptTaskFlagAll =
    kScriptTaskFlagPed | kScriptTaskFlagObject | kScriptTaskFlagVehicle;

struct HostNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using HostNativeHandlerFn = void (*)(HostNativeCallCtx*);
using HostScriptInterpFn = void (*)(void*);
using HostScriptContainerFn = void* (*)();

struct ReadableRegionEntry {
    uintptr_t base = 0u;
    uintptr_t end = 0u;
};

struct BridgeState {
    std::atomic<bool> started{ false };
    std::atomic<bool> shuttingDown{ false };
    std::atomic<bool> active{ false };
    std::atomic<uint32_t> inDispatch{ 0u };
    std::atomic_flag dispatchLock = ATOMIC_FLAG_INIT;
    std::atomic<void*> originalInterp{ nullptr };
    std::atomic<void*> contextProbe{ nullptr };
    std::atomic<bool> contextProbeFaulted{ false };
    std::atomic<bool> richScriptLocked{ false };
    std::atomic<uint64_t> totalTicks{ 0u };

    ScriptTickCallback onTick = nullptr;
    uint64_t imageBase = 0u;
    uint32_t imageSize = 0u;
    NativeTable nativeTable{};
    InlineHook scriptHook{};

    ScriptTickScheduler scheduler{};
    ProgramTaskFlagsCache<256u> programCache{};
    std::array<ReadableRegionEntry, 8> regionCache{};
    std::size_t regionCacheCursor = 0u;
    uintptr_t cachedVtbl = 0u;
    uintptr_t cachedGetProgramFn = 0u;

    std::mutex statusMutex{};
    RuntimeStatus::State state = RuntimeStatus::State::Idle;
    std::string statusText = "Idle";
};

BridgeState g_bridge{};
vise_host_api_v1 g_hostApi{};

void SetStatus(RuntimeStatus::State state, const std::string& text) {
    std::lock_guard<std::mutex> lock(g_bridge.statusMutex);
    g_bridge.state = state;
    g_bridge.statusText = text;
}

uint16_t ReadLe16(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    const auto b0 = std::to_integer<uint16_t>(bytes[offset]);
    const auto b1 = std::to_integer<uint16_t>(bytes[offset + 1u]);
    return static_cast<uint16_t>(b0 | (b1 << 8u));
}

uint32_t ReadLe32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    const auto b0 = std::to_integer<uint32_t>(bytes[offset]);
    const auto b1 = std::to_integer<uint32_t>(bytes[offset + 1u]);
    const auto b2 = std::to_integer<uint32_t>(bytes[offset + 2u]);
    const auto b3 = std::to_integer<uint32_t>(bytes[offset + 3u]);
    return b0 | (b1 << 8u) | (b2 << 16u) | (b3 << 24u);
}

bool IsReadableProtection(DWORD protect) noexcept {
    return (protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0u && (protect & kReadProtectMask) != 0u;
}

bool IsExecutableProtection(DWORD protect) noexcept {
    return (protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0u && (protect & kExecProtectMask) != 0u;
}

bool IsReadableAddr(uintptr_t addr, std::size_t bytes) noexcept {
    if (addr < 0x10000u || addr > kMaxUserAddress || bytes == 0u) {
        return false;
    }
    if (addr > (std::numeric_limits<uintptr_t>::max)() - bytes || (addr + bytes) > (kMaxUserAddress + 1u)) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || !IsReadableProtection(mbi.Protect)) {
        return false;
    }
    const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (addr + bytes) <= regionEnd;
}

bool IsReadableAddrCachedLocked(uintptr_t addr, std::size_t bytes) noexcept {
    if (addr < 0x10000u || addr > kMaxUserAddress || bytes == 0u ||
        addr > (std::numeric_limits<uintptr_t>::max)() - bytes ||
        (addr + bytes) > (kMaxUserAddress + 1u)) {
        return false;
    }
    const uintptr_t end = addr + bytes;
    for (const auto& entry : g_bridge.regionCache) {
        if (addr >= entry.base && end <= entry.end) {
            return true;
        }
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || !IsReadableProtection(mbi.Protect)) {
        return false;
    }
    const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    const uintptr_t regionEnd = regionBase + mbi.RegionSize;
    if (end > regionEnd) {
        return false;
    }
    g_bridge.regionCache[g_bridge.regionCacheCursor] = ReadableRegionEntry{ regionBase, regionEnd };
    g_bridge.regionCacheCursor = (g_bridge.regionCacheCursor + 1u) % g_bridge.regionCache.size();
    return true;
}

bool IsExecutableAddr(uintptr_t addr) noexcept {
    if (addr < 0x10000u || addr > kMaxUserAddress) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return false;
    }
    return mbi.State == MEM_COMMIT && IsExecutableProtection(mbi.Protect);
}

bool IsExecInImageBounds(uintptr_t addr, uint64_t imgBase, uint32_t imgSize) noexcept {
    if (imgBase == 0u || imgSize == 0u || addr < imgBase || addr >= imgBase + imgSize) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    return mbi.State == MEM_COMMIT && IsExecutableProtection(mbi.Protect);
}

// Isolated SEH helpers with zero C++ destructors so /EHs / /EHsc never hits C2712.
__declspec(noinline) bool TryCopyPeHeaderBytes(const void* baseAddress,
                                               std::size_t copySize,
                                               std::byte* outBuffer) noexcept {
    if (!baseAddress || !outBuffer || copySize < 2u) {
        return false;
    }
    __try {
        const auto* probe = static_cast<const unsigned char*>(baseAddress);
        if (probe[0] != 'M' || probe[1] != 'Z') {
            return false;
        }
        std::memcpy(outBuffer, baseAddress, copySize);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

__declspec(noinline) bool TryMatchBytesGuarded(const void* address,
                                               const uint8_t* expected,
                                               std::size_t length) noexcept {
    if (!address || !expected || length == 0u) {
        return false;
    }
    __try {
        return std::memcmp(address, expected, length) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

__declspec(noinline) bool TryCopyBytesGuarded(const void* address,
                                              std::size_t length,
                                              uint8_t* outBuffer) noexcept {
    if (!address || !outBuffer || length == 0u) {
        return false;
    }
    __try {
        std::memcpy(outBuffer, address, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---------------------------------------------------------------- build profiles

std::mutex g_profileLock;
std::vector<BuildProfile> g_profiles{ Builtin() };  // the validated build is always first
std::vector<std::string> g_profileNotes;
std::optional<BuildProfile> g_matched;
std::vector<PeIdentity> g_candidates;
std::atomic<bool> g_engineRoutines{ true };

bool VerifyMappedCodeRegion(std::uintptr_t imageBase, const BuildProfile& profile) noexcept {
    if (profile.scriptTickRva >= profile.imageSize ||
        profile.prologue.size() > static_cast<std::size_t>(profile.imageSize - profile.scriptTickRva)) {
        return false;
    }
    if (imageBase > (std::numeric_limits<std::uintptr_t>::max)() - profile.scriptTickRva) {
        return false;
    }
    if (profile.prologue.empty()) {
        // No prologue to compare: the address only has to be executable code inside the image.
        return IsExecutableAddr(imageBase + profile.scriptTickRva);
    }

    const auto targetAddr = reinterpret_cast<LPCVOID>(imageBase + profile.scriptTickRva);
    MEMORY_BASIC_INFORMATION codeMbi{};
    if (VirtualQuery(targetAddr, &codeMbi, sizeof(codeMbi)) != sizeof(codeMbi)) {
        return false;
    }
    if (codeMbi.State != MEM_COMMIT || !IsExecutableProtection(codeMbi.Protect)) {
        return false;
    }

    if (TryMatchBytesGuarded(targetAddr, profile.prologue.data(), profile.prologue.size())) {
        return true;
    }

    // Accept an already-patched prologue (e.g. external VISE's 14-byte FF 25 00 00 00 00 <u64>
    // or a 5-byte E9 <rel32> detour) when PE imageSize + coffTimestamp already matched.
    std::array<uint8_t, InlineHook::kMinPatchLen> head{};
    if (!TryCopyBytesGuarded(targetAddr, head.size(), head.data())) {
        return false;
    }

    if (head[0] == 0xFFu && head[1] == 0x25u &&
        head[2] == 0x00u && head[3] == 0x00u && head[4] == 0x00u && head[5] == 0x00u) {
        uint64_t dst = 0u;
        std::memcpy(&dst, head.data() + 6u, sizeof(dst));
        return IsExecutableAddr(static_cast<uintptr_t>(dst));
    }

    if (head[0] == 0xE9u) {
        int32_t rel32 = 0;
        std::memcpy(&rel32, head.data() + 1u, sizeof(rel32));
        const uintptr_t dst = (imageBase + profile.scriptTickRva + 5u) +
                              static_cast<uintptr_t>(static_cast<intptr_t>(rel32));
        return IsExecutableAddr(dst);
    }

    return false;
}

struct HostMatch {
    std::uintptr_t base = 0u;
    BuildProfile profile;
};

// Records a game-sized image for the probe report (largest first, at most 24).
void NoteCandidate(const PeIdentity& identity) {
    constexpr std::uint32_t kMinGameImageSize = 8u * 1024u * 1024u;
    constexpr std::size_t kMaxCandidates = 24u;
    if (identity.imageSize < kMinGameImageSize) {
        return;
    }
    if (std::any_of(g_candidates.begin(), g_candidates.end(), [&identity](const PeIdentity& seen) {
            return seen.imageSize == identity.imageSize && seen.coffTimestamp == identity.coffTimestamp;
        })) {
        return;
    }
    g_candidates.push_back(identity);
    std::sort(g_candidates.begin(), g_candidates.end(), [](const PeIdentity& a, const PeIdentity& b) {
        return a.imageSize > b.imageSize;
    });
    if (g_candidates.size() > kMaxCandidates) {
        g_candidates.resize(kMaxCandidates);
    }
}

std::optional<HostMatch> FindMappedHostImage() noexcept {
    constexpr std::size_t kPeHeaderScanBytes = 4096u;
    std::array<std::byte, kPeHeaderScanBytes> headerBuf{};
    std::vector<BuildProfile> profiles;
    {
        const std::lock_guard<std::mutex> lock(g_profileLock);
        profiles = g_profiles;
    }

    std::uintptr_t address = 0u;
    MEMORY_BASIC_INFORMATION mbi{};
    while (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        const auto regionBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto regionSize = static_cast<std::size_t>(mbi.RegionSize);
        if (regionSize == 0u) {
            break;
        }

        if (mbi.State == MEM_COMMIT && regionSize >= kPeHeaderScanBytes && IsReadableProtection(mbi.Protect)) {
            const std::size_t copySize = (std::min)(regionSize, kPeHeaderScanBytes);
            if (TryCopyPeHeaderBytes(mbi.BaseAddress, copySize, headerBuf.data())) {
                const auto pe = InspectPeHeader(std::span<const std::byte>(headerBuf.data(), copySize));
                if (pe.has_value()) {
                    NoteCandidate(*pe);
                    if (const BuildProfile* profile = MatchProfile(profiles, pe->imageSize, pe->coffTimestamp);
                        profile != nullptr && VerifyMappedCodeRegion(regionBase, *profile)) {
                        return HostMatch{ regionBase, *profile };
                    }
                }
            }
        }

        if (regionBase > (std::numeric_limits<std::uintptr_t>::max)() - regionSize) {
            break;
        }
        const std::uintptr_t nextAddress = regionBase + regionSize;
        if (nextAddress <= address) {
            break;
        }
        address = nextAddress;
    }
    return std::nullopt;
}

// ------------------------- .pdata native handler discovery

struct DiscoveredNativeHandler {
    uint64_t hash = 0u;
    void* handlerAddr = nullptr;
};

struct PdataDirectoryContext {
    const uint8_t* imageBegin = nullptr;
    uint32_t imageSize = 0u;
    uint32_t exceptionRva = 0u;
    uint32_t exceptionSize = 0u;
    bool valid = false;
};

void ReadPdataDirectoryThunk(void* user) {
    auto& ctx = *static_cast<PdataDirectoryContext*>(user);
    if (!ctx.imageBegin || ctx.imageSize < sizeof(IMAGE_DOS_HEADER)) {
        return;
    }

    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, ctx.imageBegin, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
        return;
    }

    const auto ntOff = static_cast<uint64_t>(dos.e_lfanew);
    if (ntOff > ctx.imageSize || (ctx.imageSize - ntOff) < sizeof(IMAGE_NT_HEADERS64)) {
        return;
    }

    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&nt, ctx.imageBegin + ntOff, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return;
    }

    constexpr uint32_t kMinOptSize =
        static_cast<uint32_t>(offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
                              (IMAGE_DIRECTORY_ENTRY_EXCEPTION + 1u) * sizeof(IMAGE_DATA_DIRECTORY));
    if (nt.FileHeader.SizeOfOptionalHeader < kMinOptSize ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        return;
    }

    const IMAGE_DATA_DIRECTORY excDir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (excDir.VirtualAddress == 0u ||
        excDir.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) ||
        excDir.VirtualAddress >= ctx.imageSize ||
        excDir.Size > (ctx.imageSize - excDir.VirtualAddress)) {
        return;
    }

    ctx.exceptionRva = excDir.VirtualAddress;
    ctx.exceptionSize = excDir.Size;
    ctx.valid = true;
}

struct PdataScanBatchContext {
    const uint8_t* imageBegin = nullptr;
    const uint8_t* imageEnd = nullptr;
    const IMAGE_RUNTIME_FUNCTION_ENTRY* table = nullptr;
    std::size_t entryCount = 0u;
    std::atomic<std::size_t> cursor{ 0u };
    DiscoveredNativeHandler* outBuffer = nullptr;
    std::size_t outCapacity = 0u;
    std::atomic<std::size_t> outCount{ 0u };
};

void ScanPdataBatchThunk(void* user) {
    auto& ctx = *static_cast<PdataScanBatchContext*>(user);
    const auto imageSize = static_cast<std::size_t>(ctx.imageEnd - ctx.imageBegin);
    std::size_t cursor = ctx.cursor.load(std::memory_order_relaxed);
    std::size_t outCount = ctx.outCount.load(std::memory_order_relaxed);

    while (cursor < ctx.entryCount && outCount < ctx.outCapacity) {
        const std::size_t idx = cursor++;
        ctx.cursor.store(cursor, std::memory_order_relaxed);

        IMAGE_RUNTIME_FUNCTION_ENTRY rf{};
        std::memcpy(&rf, ctx.table + idx, sizeof(rf));
        if (rf.BeginAddress == 0u || rf.BeginAddress >= imageSize) {
            continue;
        }

        const uint8_t* entryPtr = ctx.imageBegin + rf.BeginAddress;
        uint64_t hash = 0u;
        if (ExtractNativeHashFromStub(entryPtr, ctx.imageBegin, ctx.imageEnd, 0u, hash)) {
            ctx.outBuffer[outCount++] = DiscoveredNativeHandler{
                hash,
                const_cast<uint8_t*>(entryPtr),
            };
            ctx.outCount.store(outCount, std::memory_order_relaxed);
        }
    }
}

std::vector<DiscoveredNativeHandler> DiscoverPdataNativeHandlers(uint64_t imageBase,
                                                                 uint32_t imageSize) {
    std::vector<DiscoveredNativeHandler> discovered;
    if (imageBase == 0u || imageSize < sizeof(IMAGE_DOS_HEADER)) {
        return discovered;
    }

    const auto* imageBegin = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(imageBase));
    const uint8_t* imageEnd = imageBegin + imageSize;

    PdataDirectoryContext dirCtx{};
    dirCtx.imageBegin = imageBegin;
    dirCtx.imageSize = imageSize;
    const auto dirReport = InvokeGuarded(ReadPdataDirectoryThunk, &dirCtx);
    if (dirReport.faulted || !dirCtx.valid) {
        return discovered;
    }

    const auto* table = reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(imageBegin + dirCtx.exceptionRva);
    const std::size_t entryCount =
        static_cast<std::size_t>(dirCtx.exceptionSize) / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);

    constexpr std::size_t kMaxFaults = 64u;
    std::size_t faults = 0u;
    std::size_t cursor = 0u;
    std::array<DiscoveredNativeHandler, 256> batch{};

    while (cursor < entryCount && faults < kMaxFaults) {
        PdataScanBatchContext scanCtx{};
        scanCtx.imageBegin = imageBegin;
        scanCtx.imageEnd = imageEnd;
        scanCtx.table = table;
        scanCtx.entryCount = entryCount;
        scanCtx.cursor.store(cursor, std::memory_order_relaxed);
        scanCtx.outBuffer = batch.data();
        scanCtx.outCapacity = batch.size();
        scanCtx.outCount.store(0u, std::memory_order_relaxed);

        const auto report = InvokeGuarded(ScanPdataBatchThunk, &scanCtx);
        const std::size_t produced =
            (std::min)(scanCtx.outCount.load(std::memory_order_relaxed), batch.size());
        for (std::size_t i = 0u; i < produced; ++i) {
            discovered.push_back(batch[i]);
        }

        const std::size_t nextCursor = scanCtx.cursor.load(std::memory_order_relaxed);
        if (report.faulted) {
            ++faults;
            cursor = (nextCursor > cursor) ? nextCursor : (cursor + 1u);
        } else {
            cursor = nextCursor;
            if (produced == 0u && cursor < entryCount) {
                break;
            }
        }
    }
    return discovered;
}

// ------------------------- script_context optional locator

struct ParsedPattern {
    std::array<uint8_t, 128> bytes{};
    std::array<bool, 128> wildcard{};
    std::size_t len = 0u;
};

ParsedPattern ParseHexPattern(const char* text) noexcept {
    ParsedPattern pat{};
    const char* p = text;
    while (*p && pat.len < pat.bytes.size()) {
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (!*p) {
            break;
        }
        if (p[0] == '?') {
            pat.wildcard[pat.len++] = true;
            ++p;
            if (*p == '?') {
                ++p;
            }
        } else if (p[1] != '\0') {
            auto nibble = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            const int hi = nibble(p[0]);
            const int lo = nibble(p[1]);
            if (hi >= 0 && lo >= 0) {
                pat.bytes[pat.len] = static_cast<uint8_t>((hi << 4) | lo);
                pat.wildcard[pat.len] = false;
                ++pat.len;
            }
            p += 2;
        } else {
            break;
        }
    }
    return pat;
}

void* LocateScriptContextProbe(uint64_t imageBase, uint32_t imageSize) noexcept {
    const ParsedPattern pat = ParseHexPattern(kScriptContextPattern);
    if (pat.len == 0u || imageBase == 0u || imageSize == 0u) {
        return nullptr;
    }

    const uintptr_t imgStart = static_cast<uintptr_t>(imageBase);
    const uintptr_t imgEnd = imgStart + imageSize;
    uintptr_t addr = imgStart;
    void* uniqueHit = nullptr;

    while (addr < imgEnd) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const uintptr_t regBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regEnd = regBase + mbi.RegionSize;
        if (regEnd <= addr) {
            break;
        }

        if (mbi.State == MEM_COMMIT && IsExecutableProtection(mbi.Protect) && IsReadableProtection(mbi.Protect)) {
            const uintptr_t lo = (std::max)(regBase, imgStart);
            const uintptr_t hi = (std::min)(regEnd, imgEnd);
            if (hi > lo && static_cast<std::size_t>(hi - lo) >= pat.len) {
                const auto* code = reinterpret_cast<const uint8_t*>(lo);
                const std::size_t span = static_cast<std::size_t>(hi - lo) - pat.len + 1u;
                for (std::size_t i = 0u; i < span; ++i) {
                    bool match = true;
                    for (std::size_t j = 0u; j < pat.len; ++j) {
                        if (!pat.wildcard[j] && code[i + j] != pat.bytes[j]) {
                            match = false;
                            break;
                        }
                    }
                    if (match) {
                        void* candidate = const_cast<uint8_t*>(code + i);
                        if (uniqueHit != nullptr && uniqueHit != candidate) {
                            return nullptr; // ambiguous
                        }
                        uniqueHit = candidate;
                    }
                }
            }
        }
        addr = regEnd;
    }
    return uniqueHit;
}

// ------------------------- TLS & scrVmContext probes

struct ReadTitleTlsContext {
    uint32_t threadId = 0xFFFFFFFFu;
};

void ReadTitleTlsThunk(void* user) {
    auto& ctx = *static_cast<ReadTitleTlsContext*>(user);
#if defined(_WIN64) && defined(_MSC_VER)
    const auto* tlsArray = reinterpret_cast<const uintptr_t*>(__readgsqword(0x58u));
    if (!tlsArray) {
        return;
    }
    const uintptr_t slot0 = tlsArray[0];
    if (slot0 == 0u) {
        return;
    }
    thread_local uintptr_t readableSlot0 = 0u;
    if (slot0 != readableSlot0) {
        if (!IsReadableAddr(slot0 + 0x1454u, sizeof(uint32_t))) {
            return;
        }
        readableSlot0 = slot0;
    }
    uint32_t tid = 0xFFFFFFFFu;
    std::memcpy(&tid, reinterpret_cast<const void*>(slot0 + 0x1454u), sizeof(tid));
    ctx.threadId = tid;
#else
    (void)ctx;
#endif
}

bool HasValidTitleThreadTls() noexcept {
    ReadTitleTlsContext ctx{};
    const auto report = InvokeGuarded(ReadTitleTlsThunk, &ctx);
    return !report.faulted && ctx.threadId != 0xFFFFFFFFu;
}

struct ScriptContextProbeCall {
    HostScriptContainerFn fn = nullptr;
    void* container = nullptr;
};

void ScriptContextProbeThunk(void* user) {
    auto& call = *static_cast<ScriptContextProbeCall*>(user);
    call.container = call.fn();
}

bool ScriptContextReady() noexcept {
    if (g_bridge.contextProbeFaulted.load(std::memory_order_acquire)) {
        return true; // fall back to permissive scheduling rather than stalling forever
    }
    void* const probe = g_bridge.contextProbe.load(std::memory_order_acquire);
    if (!probe) {
        return true;
    }
    ScriptContextProbeCall call{ reinterpret_cast<HostScriptContainerFn>(probe), nullptr };
    const auto report = InvokeGuarded(ScriptContextProbeThunk, &call);
    if (report.faulted) {
        g_bridge.contextProbeFaulted.store(true, std::memory_order_release);
        return false;
    }
    return call.container != nullptr;
}

struct ScriptThreadProbeContext {
    void* scriptThread = nullptr;
    uint64_t imgBase = 0u;
    uint32_t imgSize = 0u;
    uint8_t vmState = 0u;
    uintptr_t program = 0u;
    uint32_t rangeCount = 0u;
};

void ProbeScriptThreadThunk(void* user) {
    auto& ctx = *static_cast<ScriptThreadProbeContext*>(user);
    const auto threadAddr = reinterpret_cast<uintptr_t>(ctx.scriptThread);
    if (!IsReadableAddrCachedLocked(threadAddr, 0x58u)) {
        return;
    }

    std::memcpy(&ctx.vmState, reinterpret_cast<const void*>(threadAddr + 0x10u), sizeof(ctx.vmState));
    if (ctx.vmState != 1u) {
        return;
    }

    uintptr_t frameBase = 0u;
    uintptr_t curFrame = 0u;
    std::memcpy(&frameBase, reinterpret_cast<const void*>(threadAddr + 0x40u), sizeof(frameBase));
    std::memcpy(&curFrame, reinterpret_cast<const void*>(threadAddr + 0x48u), sizeof(curFrame));
    if (frameBase < 0x10000u || curFrame < frameBase) {
        return;
    }

    uintptr_t vtbl = 0u;
    std::memcpy(&vtbl, reinterpret_cast<const void*>(threadAddr), sizeof(vtbl));
    uintptr_t fn4 = 0u;
    if (vtbl != 0u && vtbl == g_bridge.cachedVtbl && g_bridge.cachedGetProgramFn != 0u) {
        fn4 = g_bridge.cachedGetProgramFn;
    } else {
        if (ctx.imgBase == 0u || ctx.imgSize == 0u ||
            vtbl < ctx.imgBase || vtbl >= ctx.imgBase + ctx.imgSize ||
            !IsReadableAddrCachedLocked(vtbl + 0x20u, sizeof(uintptr_t))) {
            return;
        }
        std::memcpy(&fn4, reinterpret_cast<const void*>(vtbl + 0x20u), sizeof(fn4));
        if (!IsExecInImageBounds(fn4, ctx.imgBase, ctx.imgSize)) {
            return;
        }
        g_bridge.cachedVtbl = vtbl;
        g_bridge.cachedGetProgramFn = fn4;
    }

    using GetProgramFn = uintptr_t (*)(void*);
    const uintptr_t prog = reinterpret_cast<GetProgramFn>(fn4)(ctx.scriptThread);
    if (!IsReadableAddrCachedLocked(prog, 0x150u)) {
        return;
    }

    uint32_t count = 0u;
    uintptr_t tab = 0u;
    std::memcpy(&count, reinterpret_cast<const void*>(prog + 0x144u), sizeof(count));
    std::memcpy(&tab, reinterpret_cast<const void*>(prog + 0x148u), sizeof(tab));
    if (count == 0u || count > 64u || !IsReadableAddrCachedLocked(tab, 24u)) {
        return;
    }

    ctx.program = prog;
    ctx.rangeCount = count;
}

struct ScanProgramTaskFlagsContext {
    uintptr_t program = 0u;
    uint32_t rangeCount = 0u;
    uint8_t flags = 0u;
};

void ScanProgramTaskFlagsThunk(void* user) {
    auto& ctx = *static_cast<ScanProgramTaskFlagsContext*>(user);
    if (!IsReadableAddr(ctx.program + 0x144u, 12u)) {
        return;
    }

    uintptr_t tab = 0u;
    std::memcpy(&tab, reinterpret_cast<const void*>(ctx.program + 0x148u), sizeof(tab));
    const uint32_t count = (std::min)(ctx.rangeCount, 64u);
    if (count == 0u || !IsReadableAddr(tab, static_cast<std::size_t>(count) * 24u)) {
        return;
    }

    struct TypeRangeEntry {
        uintptr_t mod;
        uint64_t reserved;
        uint32_t baseToken;
        uint32_t endToken;
    };
    static_assert(sizeof(TypeRangeEntry) == 24u);

    constexpr uint32_t kRecStride = 136u;
    constexpr uint32_t kBatchCount = 64u;
    uint8_t flags = 0u;

    for (uint32_t i = 0u; i < count && flags != kScriptTaskFlagAll; ++i) {
        TypeRangeEntry e{};
        std::memcpy(&e, reinterpret_cast<const void*>(tab + static_cast<uintptr_t>(i) * sizeof(e)), sizeof(e));
        if (e.mod < 0x10000u || e.endToken <= e.baseToken || (e.endToken - e.baseToken) > 200000u) {
            continue;
        }
        if (!IsReadableAddr(e.mod + 0x30u, sizeof(uintptr_t))) {
            continue;
        }
        uintptr_t recs = 0u;
        std::memcpy(&recs, reinterpret_cast<const void*>(e.mod + 0x30u), sizeof(recs));
        if (recs < 0x10000u) {
            continue;
        }

        for (uint32_t first = e.baseToken; first < e.endToken && flags != kScriptTaskFlagAll; first += kBatchCount) {
            const uint32_t n = (std::min)(kBatchCount, e.endToken - first);
            const uintptr_t blk =
                recs + static_cast<uintptr_t>(first - e.baseToken) * static_cast<uintptr_t>(kRecStride);
            const std::size_t bytes = static_cast<std::size_t>(n) * kRecStride;
            if (!IsReadableAddr(blk, bytes)) {
                break;
            }
            for (uint32_t t = 0u; t < n; ++t) {
                uint64_t h = 0u;
                std::memcpy(&h,
                            reinterpret_cast<const void*>(blk + static_cast<uintptr_t>(t) * kRecStride + 0x10u),
                            sizeof(h));
                if (h == kScriptPedTaskTypeHash) {
                    flags |= kScriptTaskFlagPed;
                } else if (h == kScriptObjectTaskTypeHash) {
                    flags |= kScriptTaskFlagObject;
                } else if (h == kScriptVehicleTaskTypeHash) {
                    flags |= kScriptTaskFlagVehicle;
                }
                if (flags == kScriptTaskFlagAll) {
                    break;
                }
            }
        }
    }

    ctx.flags = flags;
}

uint8_t LookupProgramTaskFlagsLocked(uintptr_t prog, uint32_t rangeCount) noexcept {
    return g_bridge.programCache.LookupOrScan(
        prog,
        rangeCount,
        [](uintptr_t program, uint32_t ranges) noexcept -> std::optional<uint8_t> {
            ScanProgramTaskFlagsContext scanCtx{ program, ranges, 0u };
            const auto report = InvokeGuarded(ScanProgramTaskFlagsThunk, &scanCtx);
            if (report.faulted) {
                return std::nullopt;
            }
            return scanCtx.flags;
        });
}

// ------------------------- Native invoker & standalone vise_host_api_v1

struct LiveNativeInvokeContext {
    HostNativeHandlerFn handler = nullptr;
    HostNativeCallCtx* callCtx = nullptr;
};

void InvokeHostNativeThunk(void* user) {
    const auto& ctx = *static_cast<const LiveNativeInvokeContext*>(user);
    ctx.handler(ctx.callCtx);
}

void VISE_CALL StandaloneLog(void* /*ctx*/, vise_log_level_t /*level*/, vise_str_view_t message) {
    if (message.data && message.len > 0u) {
        std::string msg(message.data, message.len);
        OutputDebugStringA((msg + "\n").c_str());
    }
}

vise_status_t VISE_CALL StandaloneQueryCapability(void* /*ctx*/, vise_str_view_t name, int32_t* outPresent) {
    if (!outPresent) {
        return VISE_ERR_INVALID_ARG;
    }
    const std::string_view sv(name.data ? name.data : "", name.len);
    *outPresent = (sv == "natives") ? 1 : 0;
    return VISE_OK;
}

vise_status_t VISE_CALL StandaloneInvokeNative(void* /*ctx*/,
                                               uint64_t nativeHash,
                                               vise_native_ctx_v1* callCtx) {
    if (!callCtx || callCtx->size < sizeof(vise_native_ctx_v1) || callCtx->arg_count > VISE_NATIVE_MAX_ARGS) {
        return VISE_ERR_INVALID_ARG;
    }
    void* handlerPtr = g_bridge.nativeTable.Find(nativeHash);
    if (!handlerPtr) {
        return VISE_ERR_NOT_FOUND;
    }
    if (!HasValidTitleThreadTls()) {
        return VISE_ERR_UNAVAILABLE;
    }

    constexpr std::size_t kScratchReturnQwords = 16u;
    alignas(32) uint64_t argsBuf[VISE_NATIVE_MAX_ARGS]{};
    alignas(32) uint64_t resBuf[kScratchReturnQwords]{};

    const uint32_t count = callCtx->arg_count;
    for (uint32_t i = 0u; i < count; ++i) {
        argsBuf[i] = callCtx->args[i];
    }

    HostNativeCallCtx nativeCtx{
        argsBuf,
        resBuf,
        static_cast<int32_t>(count),
        0,
    };
    LiveNativeInvokeContext invokeCtx{ reinterpret_cast<HostNativeHandlerFn>(handlerPtr), &nativeCtx };
    const auto report = InvokeGuarded(InvokeHostNativeThunk, &invokeCtx);
    if (report.faulted) {
        return VISE_ERR_INTERNAL;
    }

    callCtx->return_count = VISE_NATIVE_MAX_RETURNS;
    for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
        callCtx->returns[i] = resBuf[i];
    }
    return VISE_OK;
}

// ------------------------- Script thread detour & bootstrap

void ScriptTickDetour(void* scriptThread) {
    auto* orig = reinterpret_cast<HostScriptInterpFn>(
        g_bridge.originalInterp.load(std::memory_order_acquire));

    if (g_bridge.active.load(std::memory_order_acquire) &&
        !g_bridge.shuttingDown.load(std::memory_order_acquire)) {
        thread_local bool inTick = false;
        if (!inTick && !g_bridge.dispatchLock.test_and_set(std::memory_order_acquire)) {
            g_bridge.inDispatch.fetch_add(1u, std::memory_order_acq_rel);
            struct ScopeGuard {
                bool& reentrant;
                ~ScopeGuard() noexcept {
                    reentrant = false;
                    g_bridge.inDispatch.fetch_sub(1u, std::memory_order_acq_rel);
                    g_bridge.dispatchLock.clear(std::memory_order_release);
                }
            } guard{ inTick };

            if (g_bridge.active.load(std::memory_order_acquire) && g_bridge.onTick) {
                const auto now = std::chrono::steady_clock::now();
                const bool due =
                    !g_bridge.scheduler.initializedClock || now >= g_bridge.scheduler.nextTick;
                const auto threadKey = reinterpret_cast<uintptr_t>(scriptThread);
                const auto pinGate = g_bridge.scheduler.richPin.Observe(
                    now, g_bridge.scheduler.tickInterval, threadKey, due);

                if (pinGate == RichThreadPin::Gate::Proceed && due) {
                    if (!HasValidTitleThreadTls() || !ScriptContextReady()) {
                        g_bridge.scheduler.richPin.NoteContextBlocked(
                            now, g_bridge.scheduler.tickInterval, threadKey);
                    } else {
                        ScriptThreadProbeContext probe{};
                        probe.scriptThread = scriptThread;
                        probe.imgBase = g_bridge.imageBase;
                        probe.imgSize = g_bridge.imageSize;
                        const auto probeReport = InvokeGuarded(ProbeScriptThreadThunk, &probe);
                        if (probeReport.faulted) {
                            g_bridge.regionCache.fill(ReadableRegionEntry{});
                            g_bridge.regionCacheCursor = 0u;
                            g_bridge.cachedVtbl = 0u;
                            g_bridge.cachedGetProgramFn = 0u;
                        }
                        const uint8_t taskFlags =
                            (!probeReport.faulted && probe.vmState == 1u && probe.program != 0u)
                                ? LookupProgramTaskFlagsLocked(probe.program, probe.rangeCount)
                                : 0u;

                        const bool vmRunning = (!probeReport.faulted && probe.vmState == 1u);
                        const bool hasPed = (taskFlags & kScriptTaskFlagPed) != 0u;
                        const bool hasObj = (taskFlags & kScriptTaskFlagObject) != 0u;
                        const bool hasVeh = (taskFlags & kScriptTaskFlagVehicle) != 0u;

                        const auto decision = g_bridge.scheduler.Evaluate(
                            now, vmRunning, hasPed, hasObj, hasVeh);
                        const bool fullRich =
                            (decision == ScriptTickDecision::DispatchRich) &&
                            vmRunning && hasPed && hasObj && hasVeh;
                        g_bridge.scheduler.richPin.NoteProbed(now, threadKey, fullRich);

                        if (IsDispatchDecision(decision)) {
                            if (vmRunning && hasPed && hasVeh) {
                                g_bridge.richScriptLocked.store(true, std::memory_order_release);
                            }
                            const double dtSec = g_bridge.scheduler.CommitDispatch(now);
                            inTick = true;
                            g_bridge.onTick(&g_hostApi, static_cast<float>(dtSec));
                            inTick = false;
                            g_bridge.totalTicks.fetch_add(1u, std::memory_order_relaxed);
                        }
                    }
                }
            }
        }
    }

    if (orig) {
        orig(scriptThread);
    }
}

void BootstrapWorker() {
    while (!g_bridge.shuttingDown.load(std::memory_order_acquire)) {
        const auto match = FindMappedHostImage();
        if (match.has_value()) {
            const uint64_t imageBase = static_cast<uint64_t>(match->base);
            const BuildProfile& profile = match->profile;
            g_bridge.imageBase = imageBase;
            g_bridge.imageSize = profile.imageSize;
            {
                const std::lock_guard<std::mutex> lock(g_profileLock);
                g_matched = profile;
            }
            g_engineRoutines.store(profile.engineRoutines, std::memory_order_release);

            if (profile.prologue.empty()) {
                SetStatus(RuntimeStatus::State::Failed,
                          "Profile '" + profile.name + "' matched, but it has no prologue to hook");
                return;
            }

            auto discovered = DiscoverPdataNativeHandlers(imageBase, profile.imageSize);
            g_bridge.nativeTable.Clear();
            for (const auto& entry : discovered) {
                (void)g_bridge.nativeTable.InsertIfAbsent(entry.hash, entry.handlerAddr);
            }

            if (g_bridge.nativeTable.Count() == 0u) {
                SetStatus(RuntimeStatus::State::Failed, "Native bridge target found, but .pdata native scan returned 0 handlers");
                return;
            }

            void* contextFn = LocateScriptContextProbe(imageBase, profile.imageSize);
            g_bridge.contextProbe.store(contextFn, std::memory_order_release);
            g_bridge.contextProbeFaulted.store(false, std::memory_order_release);

            g_hostApi = {};
            g_hostApi.size = sizeof(vise_host_api_v1);
            g_hostApi.abi_major = VISE_ABI_MAJOR;
            g_hostApi.abi_minor = VISE_ABI_MINOR;
            g_hostApi.ctx = &g_bridge;
            g_hostApi.log = &StandaloneLog;
            g_hostApi.query_capability = &StandaloneQueryCapability;
            g_hostApi.invoke_native = &StandaloneInvokeNative;

            constexpr double kTickIntervalSec = 1.0 / 120.0;
            g_bridge.scheduler.Reset(std::chrono::duration_cast<ScriptTickScheduler::Duration>(
                std::chrono::duration<double>(kTickIntervalSec)));
            g_bridge.programCache.Clear();
            g_bridge.regionCache.fill(ReadableRegionEntry{});
            g_bridge.regionCacheCursor = 0u;
            g_bridge.cachedVtbl = 0u;
            g_bridge.cachedGetProgramFn = 0u;
            g_bridge.totalTicks.store(0u, std::memory_order_relaxed);
            g_bridge.richScriptLocked.store(false, std::memory_order_relaxed);

            void* targetAddr = reinterpret_cast<void*>(static_cast<uintptr_t>(imageBase + profile.scriptTickRva));
            std::string hookErr;
            // A peer plugin may be mid-patch; on timeout install anyway, as before the lock existed.
            const ScriptHookLock hookLock(2000u);
            const std::size_t patchLen = profile.prologue.size();
            if (!g_bridge.scriptHook.Install(
                    targetAddr,
                    reinterpret_cast<void*>(&ScriptTickDetour),
                    profile.prologue,
                    patchLen,
                    &hookErr,
                    &g_bridge.originalInterp)) {
                SetStatus(RuntimeStatus::State::Failed, "scrThread hook failed: " + hookErr);
                return;
            }

            g_bridge.active.store(true, std::memory_order_release);
            char msg[200]{};
            std::snprintf(msg, sizeof(msg),
                          "Attached %s @ 0x%llX (%zu natives%s)",
                          profile.name.c_str(),
                          static_cast<unsigned long long>(imageBase),
                          g_bridge.nativeTable.Count(),
                          g_bridge.scriptHook.IsChained() ? ", chained" : "");
            SetStatus(RuntimeStatus::State::Attached, msg);
            return;
        }

        for (int i = 0; i < 10 && !g_bridge.shuttingDown.load(std::memory_order_acquire); ++i) {
            Sleep(50);
        }
    }
}

} // namespace

std::optional<PeIdentity> InspectPeHeader(std::span<const std::byte> imageBytes) noexcept {
    constexpr std::size_t kDosHeaderSize = 64u;
    constexpr std::size_t kDosLfanewOffset = 0x3Cu;
    constexpr std::size_t kPeSignatureSize = 4u;
    constexpr std::size_t kCoffHeaderSize = 20u;
    constexpr std::size_t kCoffMachineOffset = 0u;
    constexpr std::size_t kCoffTimestampOffset = 4u;
    constexpr std::size_t kCoffOptSizeOffset = 16u;
    constexpr std::size_t kOptMagicOffset = 0u;
    constexpr std::size_t kOptImageSizeOffset = 56u;
    constexpr std::size_t kMinOptHeaderSize = 60u;
    constexpr uint16_t kPe32PlusMagic = 0x020Bu;

    if (imageBytes.size() < kDosHeaderSize) {
        return std::nullopt;
    }
    if (std::to_integer<uint8_t>(imageBytes[0]) != 'M' ||
        std::to_integer<uint8_t>(imageBytes[1]) != 'Z') {
        return std::nullopt;
    }

    const uint32_t peOffset = ReadLe32(imageBytes, kDosLfanewOffset);
    if (peOffset < kDosHeaderSize || peOffset > imageBytes.size()) {
        return std::nullopt;
    }

    const std::size_t pePos = static_cast<std::size_t>(peOffset);
    if (imageBytes.size() - pePos < kPeSignatureSize + kCoffHeaderSize) {
        return std::nullopt;
    }

    if (std::to_integer<uint8_t>(imageBytes[pePos]) != 'P' ||
        std::to_integer<uint8_t>(imageBytes[pePos + 1u]) != 'E' ||
        std::to_integer<uint8_t>(imageBytes[pePos + 2u]) != 0u ||
        std::to_integer<uint8_t>(imageBytes[pePos + 3u]) != 0u) {
        return std::nullopt;
    }

    const std::size_t coffOff = pePos + kPeSignatureSize;
    const uint16_t machine = ReadLe16(imageBytes, coffOff + kCoffMachineOffset);
    const uint32_t coffTimestamp = ReadLe32(imageBytes, coffOff + kCoffTimestampOffset);
    const uint16_t optSize = ReadLe16(imageBytes, coffOff + kCoffOptSizeOffset);
    if (optSize < kMinOptHeaderSize) {
        return std::nullopt;
    }

    const std::size_t optOff = coffOff + kCoffHeaderSize;
    if (imageBytes.size() - optOff < optSize) {
        return std::nullopt;
    }
    if (ReadLe16(imageBytes, optOff + kOptMagicOffset) != kPe32PlusMagic) {
        return std::nullopt;
    }

    PeIdentity id{};
    id.machine = machine;
    id.imageSize = ReadLe32(imageBytes, optOff + kOptImageSizeOffset);
    id.coffTimestamp = coffTimestamp;
    return id;
}

bool ExtractNativeHashFromStub(const uint8_t* entry,
                               const uint8_t* imageBegin,
                               const uint8_t* imageEnd,
                               uint64_t expectedHash,
                               uint64_t& outHash) noexcept {
    if (!entry || !imageBegin || !imageEnd || entry < imageBegin || entry >= imageEnd) {
        return false;
    }

    const auto avail = static_cast<std::size_t>(imageEnd - entry);
    if (avail < 6u) {
        return false;
    }

    // Locate `cmp dword ptr [rcx+10h], 0` (83 79 10 00) within the handler prologue.
    const std::size_t cmpLimit = (std::min)(avail, std::size_t{ 32u });
    std::size_t cmpPos = 0u;
    bool foundCmp = false;
    for (std::size_t i = 0u; i + 4u <= cmpLimit; ++i) {
        if (entry[i] == 0x83u && entry[i + 1u] == 0x79u &&
            entry[i + 2u] == 0x10u && entry[i + 3u] == 0x00u) {
            cmpPos = i + 4u;
            foundCmp = true;
            break;
        }
    }
    if (!foundCmp) {
        return false;
    }

    // Follow `js short` (78 rel8) or `js near` (0F 88 rel32) to the embedded hash block.
    const std::size_t jmpLimit = (std::min)(avail, std::size_t{ 48u });
    const auto entryAddr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(entry));
    uint64_t targetAddr = 0u;
    bool foundJmp = false;
    for (std::size_t i = cmpPos; i < cmpPos + 12u && i + 2u <= jmpLimit; ++i) {
        if (entry[i] == 0x78u) {
            const auto rel8 = static_cast<int8_t>(entry[i + 1u]);
            targetAddr = entryAddr + static_cast<uint64_t>(i + 2u) +
                         static_cast<uint64_t>(static_cast<int64_t>(rel8));
            foundJmp = true;
            break;
        }
        if (i + 6u <= jmpLimit && entry[i] == 0x0Fu && entry[i + 1u] == 0x88u) {
            int32_t rel32 = 0;
            std::memcpy(&rel32, entry + i + 2u, sizeof(rel32));
            targetAddr = entryAddr + static_cast<uint64_t>(i + 6u) +
                         static_cast<uint64_t>(static_cast<int64_t>(rel32));
            foundJmp = true;
            break;
        }
    }
    if (!foundJmp) {
        return false;
    }

    const auto imgLo = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(imageBegin));
    const auto imgHi = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(imageEnd));
    if (targetAddr < imgLo || targetAddr >= imgHi) {
        return false;
    }

    const std::size_t blockAvail = (std::min)(static_cast<std::size_t>(imgHi - targetAddr), std::size_t{ 24u });
    if (blockAvail < 10u) {
        return false;
    }

    const auto* hashBlock = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(targetAddr));
    for (std::size_t i = 0u; i + 10u <= blockAvail; ++i) {
        if ((hashBlock[i] == 0x48u || hashBlock[i] == 0x49u) &&
            hashBlock[i + 1u] >= 0xB8u && hashBlock[i + 1u] <= 0xBFu) {
            uint64_t imm = 0u;
            std::memcpy(&imm, hashBlock + i + 2u, sizeof(imm));
            if (expectedHash != 0u) {
                if (imm == expectedHash) {
                    outHash = imm;
                    return true;
                }
            } else if (imm != 0u) {
                outHash = imm;
                return true;
            }
        }
    }
    return false;
}

void Start(ScriptTickCallback onTick) {
    if (g_bridge.started.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    g_bridge.onTick = onTick;
    SetStatus(RuntimeStatus::State::Searching, "Scanning memory for DirectX 12 Native Bridge...");
    std::thread(&BootstrapWorker).detach();
}

uint64_t FindImageBase() noexcept {
    const auto match = FindMappedHostImage();
    return match.has_value() ? static_cast<uint64_t>(match->base) : 0u;
}

bool IsReady() noexcept {
    return g_bridge.active.load(std::memory_order_acquire) &&
           !g_bridge.shuttingDown.load(std::memory_order_acquire);
}

RuntimeStatus GetStatus() {
    RuntimeStatus s{};
    {
        std::lock_guard<std::mutex> lock(g_bridge.statusMutex);
        s.state = g_bridge.state;
        s.statusText = g_bridge.statusText;
    }
    s.imageBase = g_bridge.imageBase;
    s.imageSize = g_bridge.imageSize;
    s.nativeCount = static_cast<uint32_t>(g_bridge.nativeTable.Count());
    s.hookInstalled = g_bridge.active.load(std::memory_order_acquire);
    s.contextProbeActive = g_bridge.contextProbe.load(std::memory_order_acquire) != nullptr &&
                           !g_bridge.contextProbeFaulted.load(std::memory_order_acquire);
    s.richScriptLocked = g_bridge.richScriptLocked.load(std::memory_order_acquire);
    s.scriptTicks = g_bridge.totalTicks.load(std::memory_order_relaxed);
    {
        const std::lock_guard<std::mutex> lock(g_profileLock);
        if (g_matched.has_value()) {
            s.profileName = g_matched->name;
        }
    }
    s.engineRoutines = g_engineRoutines.load(std::memory_order_acquire);
    return s;
}

void SetProfileDirs(std::vector<std::filesystem::path> dirs) {
    std::vector<BuildProfile> profiles{ Builtin() };
    std::vector<std::string> notes;
    for (const std::filesystem::path& dir : dirs) {
        for (BuildProfile& profile : LoadProfiles(dir, &notes)) {
            const bool sameBuild = std::any_of(
                profiles.begin(), profiles.end(), [&profile](const BuildProfile& other) {
                    return other.imageSize == profile.imageSize &&
                           other.coffTimestamp == profile.coffTimestamp;
                });
            if (sameBuild) {
                notes.push_back(profile.id + " skipped: a profile for this build is already loaded");
                continue;
            }
            profiles.push_back(std::move(profile));
        }
    }
    const std::lock_guard<std::mutex> lock(g_profileLock);
    g_profileNotes = std::move(notes);
    g_profiles = std::move(profiles);
}

std::vector<BuildProfile> ProfileSnapshot() {
    const std::lock_guard<std::mutex> lock(g_profileLock);
    return g_profiles;
}

std::optional<BuildProfile> MatchedProfile() {
    const std::lock_guard<std::mutex> lock(g_profileLock);
    return g_matched;
}

std::vector<PeIdentity> CandidateImages() {
    const std::lock_guard<std::mutex> lock(g_profileLock);
    return g_candidates;
}

std::vector<std::string> ProfileNotes() {
    const std::lock_guard<std::mutex> lock(g_profileLock);
    return g_profileNotes;
}

bool EngineRoutinesAllowed() noexcept {
    return g_engineRoutines.load(std::memory_order_acquire);
}

void ShutdownForProcessExit() noexcept {
    g_bridge.shuttingDown.store(true, std::memory_order_release);
    g_bridge.active.store(false, std::memory_order_release);
    const ScriptHookLock hookLock(500u);
    g_bridge.scriptHook.RestoreBytesForProcessExit();
}

} // namespace vc::rage
