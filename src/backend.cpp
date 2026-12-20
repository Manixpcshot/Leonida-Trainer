// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"
#include "brand_identity.hpp"

#include "version.h"

#include <Windows.h>

#include <atomic>

namespace vc {

namespace {

// Set by vise_plugin_init (VISE's loader thread), read by the render and script threads.
std::atomic<const vise_host_api_v1*> g_viseHost{ nullptr };
std::atomic<rage::ScriptTickCallback> g_viseOnTick{ nullptr };
vise_handle_t g_viseTick{};

void VISE_CALL OnViseTick(void* /*user*/, double dtSeconds) {
    const vise_host_api_v1* host = g_viseHost.load(std::memory_order_acquire);
    const rage::ScriptTickCallback onTick = g_viseOnTick.load(std::memory_order_acquire);
    if (host && onTick) {
        onTick(host, static_cast<float>(dtSeconds));
    }
}

class StandaloneBackend final : public IGameBackend {
public:
    const char* Name() const noexcept override { return "Standalone ASI"; }
    void Start(rage::ScriptTickCallback onTick) override { rage::Start(onTick); }
    rage::RuntimeStatus Status() const override { return rage::GetStatus(); }
    void ShutdownForProcessExit() noexcept override { rage::ShutdownForProcessExit(); }
};

class ViseBackend final : public IGameBackend {
public:
    const char* Name() const noexcept override { return "VISE"; }

    void Start(rage::ScriptTickCallback onTick) override {
        // VISE exposes no image base, so the engine-routine features use the standalone locator.
        imageBase_.store(rage::FindImageBase(), std::memory_order_release);
        lastTry_.store(GetTickCount64(), std::memory_order_relaxed);
        g_viseOnTick.store(onTick, std::memory_order_release);
    }

    // Called from the render and script threads. A failed lookup is retried every 2 s, so one early miss does
    // not leave the spawner, weapons, cash and paint off for the whole session.
    rage::RuntimeStatus Status() const override {
        uint64_t base = imageBase_.load(std::memory_order_acquire);
        const ULONGLONG now = GetTickCount64();
        if (base == 0u && now - lastTry_.load(std::memory_order_relaxed) >= 2000u) {
            lastTry_.store(now, std::memory_order_relaxed);
            base = rage::FindImageBase();
            imageBase_.store(base, std::memory_order_release);
        }
        rage::RuntimeStatus s{};
        s.state = rage::RuntimeStatus::State::Attached;
        s.imageBase = base;
        s.statusText = "Attached through VISE";
        return s;
    }

    void ShutdownForProcessExit() noexcept override { g_viseOnTick.store(nullptr, std::memory_order_release); }

private:
    mutable std::atomic<uint64_t> imageBase_{ 0u };
    mutable std::atomic<ULONGLONG> lastTry_{ 0u };
};

StandaloneBackend g_standalone;
ViseBackend g_vise;

} // namespace

IGameBackend& DetectRuntime() noexcept {
    if (g_viseHost.load(std::memory_order_acquire)) {
        return g_vise;
    }
    return g_standalone;
}

void WaitForViseHost(unsigned long timeoutMs) noexcept {
    if (!GetModuleHandleW(L"vise_core.dll")) {
        return;
    }
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (!g_viseHost.load(std::memory_order_acquire) && GetTickCount64() < deadline) {
        Sleep(50);
    }
}

} // namespace vc

// VISE plugin entry points. A host without natives or ticks is ignored, leaving Standalone mode.
VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!info) {
        return VISE_ERR_INVALID_ARG;
    }
    if (!vise_host_compatible(host)) {
        return VISE_ERR_ABI_MISMATCH;
    }
    static constexpr char kName[] = "Leonida Trainer";
    static constexpr char kAuthor[] = "Manixpcshot";
    static constexpr char kVersion[] = LEONIDATRAINER_VERSION_STRING;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = { kName, sizeof(kName) - 1 };
    info->version = { kVersion, sizeof(kVersion) - 1 };
    info->author = { kAuthor, sizeof(kAuthor) - 1 };
    if (host->log) {
        host->log(host->ctx, VISE_LOG_INFO, { lt::kBanner, sizeof(lt::kBanner) - 1 });
    }

    if (host->invoke_native && host->register_tick &&
        host->register_tick(host->ctx, &vc::OnViseTick, nullptr, &vc::g_viseTick) == VISE_OK) {
        vc::g_viseHost.store(host, std::memory_order_release);
    }
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    vc::g_viseOnTick.store(nullptr, std::memory_order_release);
    if (vc::g_viseHost.exchange(nullptr) && host && host->unregister_tick) {
        host->unregister_tick(host->ctx, vc::g_viseTick);
    }
}
