// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Adapted from letilav0/VISE (core/include/vise/script_tick_scheduler.hpp & program_task_cache.hpp)
// Copyright (c) 2026 letilav0 - Licensed under the MIT License.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace vc::rage {

enum class ScriptTickDecision {
    NotDue,
    Defer,
    DispatchRich,
    DispatchPedOnly,
    DispatchFallback,
};

struct RichThreadPin {
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Duration = Clock::duration;

    static constexpr int kFallbackIntervals = 3;
    static constexpr auto kMinFallback = std::chrono::milliseconds(50);

    enum class Gate : uint8_t {
        Skip,
        Proceed,
    };

    uintptr_t pinned = 0u;
    TimePoint lastSeen{};
    TimePoint lastQualified{};
    bool seenValid = false;
    bool qualifiedValid = false;

    void Reset() noexcept {
        pinned = 0u;
        lastSeen = TimePoint{};
        lastQualified = TimePoint{};
        seenValid = false;
        qualifiedValid = false;
    }

    static Duration FallbackWindow(Duration tickInterval) noexcept {
        const Duration floor = std::chrono::duration_cast<Duration>(kMinFallback);
        if (tickInterval <= Duration::zero()) {
            return floor;
        }
        if (tickInterval >= Duration::max() / kFallbackIntervals) {
            return Duration::max();
        }
        const Duration scaled = tickInterval * kFallbackIntervals;
        return (scaled > floor) ? scaled : floor;
    }

    Gate Observe(TimePoint now, Duration tickInterval, uintptr_t thread, bool due) noexcept {
        if (pinned != 0u && thread == pinned) {
            if (!due) {
                if (!seenValid || now > lastSeen) {
                    lastSeen = now;
                    seenValid = true;
                }
                if (QualifiedAged(now, tickInterval)) {
                    Reset();
                }
            }
            return Gate::Proceed;
        }

        if (!due || pinned == 0u) {
            return Gate::Proceed;
        }

        if (Held(now, tickInterval)) {
            return Gate::Skip;
        }

        Reset();
        return Gate::Proceed;
    }

    void NoteContextBlocked(TimePoint now, Duration tickInterval, uintptr_t thread) noexcept {
        if (pinned != 0u && thread == pinned && QualifiedAged(now, tickInterval)) {
            Reset();
        }
    }

    void NoteProbed(TimePoint now, uintptr_t thread, bool rich) noexcept {
        if (rich && thread != 0u) {
            pinned = thread;
            lastSeen = now;
            lastQualified = now;
            seenValid = true;
            qualifiedValid = true;
            return;
        }
        if (pinned != 0u && thread == pinned) {
            Reset();
        }
    }

    bool Held(TimePoint now, Duration tickInterval) const noexcept {
        return pinned != 0u && seenValid && qualifiedValid &&
               !Aged(now, lastSeen, tickInterval) &&
               !Aged(now, lastQualified, tickInterval);
    }

private:
    bool QualifiedAged(TimePoint now, Duration tickInterval) const noexcept {
        if (!qualifiedValid) {
            return true;
        }
        return Aged(now, lastQualified, tickInterval);
    }

    static bool Aged(TimePoint now, TimePoint stamp, Duration tickInterval) noexcept {
        if (now < stamp) {
            return false;
        }
        const Duration window = FallbackWindow(tickInterval);
        if (stamp > TimePoint::max() - window) {
            return false;
        }
        return now >= stamp + window;
    }
};

constexpr bool IsDispatchDecision(ScriptTickDecision decision) noexcept {
    return decision == ScriptTickDecision::DispatchRich ||
           decision == ScriptTickDecision::DispatchPedOnly ||
           decision == ScriptTickDecision::DispatchFallback;
}

struct ScriptTickScheduler {
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Duration = Clock::duration;

    static constexpr auto kDefaultPedOnlyDeferWait = std::chrono::milliseconds(15);
    static constexpr auto kDefaultFallbackDeferWait = std::chrono::milliseconds(80);
    static constexpr uint32_t kDefaultFallbackMaxDeferredCalls = 256u;

    Duration tickInterval = std::chrono::duration_cast<Duration>(
        std::chrono::duration<double>(1.0 / 60.0));
    Duration pedOnlyDeferWait = kDefaultPedOnlyDeferWait;
    Duration fallbackDeferWait = kDefaultFallbackDeferWait;
    uint32_t fallbackMaxDeferredCalls = kDefaultFallbackMaxDeferredCalls;

    TimePoint lastTick{};
    TimePoint nextTick{};
    TimePoint firstDeferredAt{};
    uint32_t deferredCalls = 0u;
    bool deferring = false;
    bool initializedClock = false;
    RichThreadPin richPin{};

    void Reset(Duration interval) noexcept {
        tickInterval = (interval > Duration::zero()) ? interval : Duration::zero();
        lastTick = TimePoint{};
        nextTick = TimePoint{};
        firstDeferredAt = TimePoint{};
        deferredCalls = 0u;
        deferring = false;
        initializedClock = false;
        richPin.Reset();
    }

    ScriptTickDecision Evaluate(TimePoint now,
                                bool vmRunning,
                                bool hasPedTask,
                                bool hasObjTask,
                                bool hasVehTask) noexcept {
        if (!initializedClock) {
            lastTick = now;
            nextTick = now;
            initializedClock = true;
        }

        if (now < nextTick) {
            return ScriptTickDecision::NotDue;
        }

        if (vmRunning && hasPedTask && hasObjTask && hasVehTask) {
            ClearDeferral();
            return ScriptTickDecision::DispatchRich;
        }

        if (!deferring) {
            deferring = true;
            firstDeferredAt = now;
            deferredCalls = 1u;
        } else if (deferredCalls < (std::numeric_limits<uint32_t>::max)()) {
            ++deferredCalls;
        }

        Duration deferredFor = Duration::zero();
        if (now > firstDeferredAt) {
            if (firstDeferredAt < TimePoint{} &&
                now > TimePoint::max() + firstDeferredAt.time_since_epoch()) {
                deferredFor = Duration::max();
            } else {
                deferredFor = now - firstDeferredAt;
            }
        }

        if (vmRunning && (hasPedTask || hasVehTask) && deferredFor >= pedOnlyDeferWait) {
            ClearDeferral();
            return ScriptTickDecision::DispatchPedOnly;
        }

        if (deferredFor >= fallbackDeferWait || deferredCalls >= fallbackMaxDeferredCalls) {
            ClearDeferral();
            return ScriptTickDecision::DispatchFallback;
        }

        return ScriptTickDecision::Defer;
    }

    double CommitDispatch(TimePoint now) noexcept {
        const double rawDt = initializedClock
            ? std::chrono::duration<double>(now - lastTick).count()
            : 0.0;
        const Duration step = (tickInterval > Duration::zero()) ? tickInterval : Duration::zero();
        lastTick = now;
        nextTick = (now <= TimePoint::max() - step) ? (now + step) : TimePoint::max();
        initializedClock = true;
        ClearDeferral();
        return std::clamp(rawDt, 0.001, 0.25);
    }

private:
    void ClearDeferral() noexcept {
        deferring = false;
        firstDeferredAt = TimePoint{};
        deferredCalls = 0u;
    }
};

struct ProgramTaskCacheEntry {
    uintptr_t program = 0u;
    uint32_t rangeCount = 0u;
    uint8_t flags = 0u;
};

template <std::size_t Capacity = 256u>
struct ProgramTaskFlagsCache {
    static_assert(Capacity > 0u, "ProgramTaskFlagsCache capacity must be non-zero");

    std::array<ProgramTaskCacheEntry, Capacity> entries{};
    std::size_t cursor = 0u;

    void Clear() noexcept {
        entries.fill(ProgramTaskCacheEntry{});
        cursor = 0u;
    }

    template <typename ScanFn>
    uint8_t LookupOrScan(uintptr_t prog, uint32_t rangeCount, ScanFn&& scan)
        noexcept(noexcept(scan(prog, rangeCount))) {
        if (prog == 0u || rangeCount == 0u) {
            return 0u;
        }

        for (const auto& entry : entries) {
            if (entry.program == prog && entry.rangeCount == rangeCount) {
                return entry.flags;
            }
        }

        const std::optional<uint8_t> scanned = scan(prog, rangeCount);
        if (!scanned.has_value()) {
            return 0u;
        }

        for (auto& entry : entries) {
            if (entry.program == prog) {
                entry.rangeCount = rangeCount;
                entry.flags = *scanned;
                return *scanned;
            }
        }

        entries[cursor] = ProgramTaskCacheEntry{ prog, rangeCount, *scanned };
        cursor = (cursor + 1u) % entries.size();
        return *scanned;
    }
};

} // namespace vc::rage
