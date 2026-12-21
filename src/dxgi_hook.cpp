// SPDX-License-Identifier: GPL-3.0-or-later
#include "dxgi_hook.h"

#include "config.h"
#include "input.h"
#include "menu.h"
#include "menu_bridge.h"
#include "ltcore.h"
#include "probe.h"
#include "vtable_indices.h"

#include <MinHook.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

// Declared in imgui_impl_win32.h only behind #if 0, by design.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <vector>

namespace vc::DxgiHook {

namespace {

using Microsoft::WRL::ComPtr;

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

struct FrameContext {
    ComPtr<ID3D12CommandAllocator> commandAllocator;
    ComPtr<ID3D12Resource> renderTarget;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle{};
    UINT64 fenceValue = 0;
};

struct SrvDescriptorAllocator {
    ComPtr<ID3D12DescriptorHeap> heap;
    D3D12_CPU_DESCRIPTOR_HANDLE cpuStart{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpuStart{};
    UINT incrementSize = 0;
    UINT capacity = 0;
    std::vector<UINT> freeIndices;
    std::mutex mutex;

    bool Initialize(ID3D12Device* device, UINT numDescriptors) {
        std::lock_guard<std::mutex> lock(mutex);
        ResetLocked();

        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = numDescriptors;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) {
            return false;
        }

        cpuStart = heap->GetCPUDescriptorHandleForHeapStart();
        gpuStart = heap->GetGPUDescriptorHandleForHeapStart();
        incrementSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        capacity = numDescriptors;

        freeIndices.reserve(numDescriptors);
        for (UINT i = numDescriptors; i > 0; --i) {
            freeIndices.push_back(i - 1);
        }
        return true;
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(mutex);
        ResetLocked();
    }

    void ResetLocked() {
        heap.Reset();
        cpuStart = {};
        gpuStart = {};
        incrementSize = 0;
        capacity = 0;
        freeIndices.clear();
    }

    static void Alloc(
        ImGui_ImplDX12_InitInfo* info,
        D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
        D3D12_GPU_DESCRIPTOR_HANDLE* outGpu) {
        auto* self = static_cast<SrvDescriptorAllocator*>(info->UserData);
        std::lock_guard<std::mutex> lock(self->mutex);
        if (self->freeIndices.empty()) {
            *outCpu = {};
            *outGpu = {};
            return;
        }
        const UINT idx = self->freeIndices.back();
        self->freeIndices.pop_back();
        outCpu->ptr = self->cpuStart.ptr + static_cast<SIZE_T>(idx) * self->incrementSize;
        outGpu->ptr = self->gpuStart.ptr + static_cast<UINT64>(idx) * self->incrementSize;
    }

    static void Free(
        ImGui_ImplDX12_InitInfo* info,
        D3D12_CPU_DESCRIPTOR_HANDLE cpu,
        D3D12_GPU_DESCRIPTOR_HANDLE /*gpu*/) {
        auto* self = static_cast<SrvDescriptorAllocator*>(info->UserData);
        std::lock_guard<std::mutex> lock(self->mutex);
        if (self->incrementSize == 0 || cpu.ptr < self->cpuStart.ptr) {
            return;
        }
        const UINT idx = static_cast<UINT>((cpu.ptr - self->cpuStart.ptr) / self->incrementSize);
        if (idx < self->capacity) {
            self->freeIndices.push_back(idx);
        }
    }
};

// Module & configuration (render thread, under g_renderMutex)
std::filesystem::path g_dataDir;
Config g_config{};
ULONGLONG g_lastIniCheckTick = 0;
FILETIME g_lastIniWriteTime{};
bool g_prevMenuKey = false;
EdgeHotkey g_noclipHotkey;

// Menu
bool g_inputInstalled = false;
bool g_menuOpen = false;
ULONGLONG g_lastOverlayFrame = 0;  // last Present of the swap chain the overlay draws on

// Hook targets & originals
void* g_presentTarget = nullptr;
void* g_present1Target = nullptr;
void* g_resizeBuffersTarget = nullptr;
void* g_resizeBuffers1Target = nullptr;
void* g_executeCmdListsTarget = nullptr;
PresentFn g_oPresent = nullptr;
Present1Fn g_oPresent1 = nullptr;
ResizeBuffersFn g_oResizeBuffers = nullptr;
ResizeBuffers1Fn g_oResizeBuffers1 = nullptr;
ExecuteCommandListsFn g_oExecuteCommandLists = nullptr;
std::atomic<bool> g_hooksInstalled{ false };
std::atomic<bool> g_shuttingDown{ false };

// Queue capture synchronization
std::atomic<ID3D12Device*> g_deviceRaw{ nullptr };
std::atomic<bool> g_queueCaptured{ false };
std::mutex g_queueMutex;
ComPtr<ID3D12CommandQueue> g_commandQueue;

// Render state (guarded by g_renderMutex)
std::mutex g_renderMutex;
bool g_initialized = false;
bool g_imguiWin32Init = false;
bool g_imguiDx12Init = false;
HWND g_gameHwnd = nullptr;
ComPtr<IDXGISwapChain3> g_swapChain;
ComPtr<ID3D12Device> g_device;
ComPtr<ID3D12DescriptorHeap> g_rtvHeap;
ComPtr<ID3D12GraphicsCommandList> g_commandList;
ComPtr<ID3D12Fence> g_fence;
HANDLE g_fenceEvent = nullptr;
UINT64 g_fenceValue = 0;
DXGI_FORMAT g_rtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
std::vector<FrameContext> g_frameContexts;
SrvDescriptorAllocator g_srvAlloc;

bool GetIniWriteTime(FILETIME& outFt) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(GetIniPath(g_dataDir).c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outFt = fad.ftLastWriteTime;
    return true;
}

void ApplyConfig(Config cfg) {
    g_config = std::move(cfg);
    Input::SetHotkeys(g_config);
    MenuBridge::ApplyLimits(g_config);
}

void PollIniHotReload() {
    const ULONGLONG nowTick = GetTickCount64();
    if ((nowTick - g_lastIniCheckTick) < 500) {
        return;
    }
    g_lastIniCheckTick = nowTick;

    FILETIME ft{};
    if (GetIniWriteTime(ft) && CompareFileTime(&ft, &g_lastIniWriteTime) != 0) {
        g_lastIniWriteTime = ft;
        ApplyConfig(LoadOrCreateConfig(g_dataDir));
    }
}

bool IsGameFocused() {
    const HWND fg = GetForegroundWindow();
    return g_gameHwnd && ((fg == g_gameHwnd) || (GetAncestor(g_gameHwnd, GA_ROOT) == fg));
}

void SetMenuOpen(bool open) {
    if (g_menuOpen != open) {
        Input::ResetMenuState();
    }
    g_menuOpen = open;
    Input::SetUiOpen(open);
}

// F7 (keyboard, polled through the GetAsyncKeyState trampoline so it works even for games
// that use RIDEV_NOLEGACY) or the pad chord (default RB + X) toggles the menu. Alt held = ignored.
void PollMenuToggle(bool focused, bool textInputActive) {
    const uint32_t vk = g_config.controls.keyToggleMenu;
    const bool keyDown = focused && !textInputActive && vk != 0 && Input::RealKeyDown(vk) &&
                         !Input::RealKeyDown(VK_MENU);
    const bool chord = Input::PollGlobalChords(g_config.controls, focused).toggleMenu;
    if ((keyDown && !g_prevMenuKey) || chord) {
        SetMenuOpen(!g_menuOpen);
    }
    g_prevMenuKey = keyDown;
}

bool IsDeviceRemovedHr(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG;
}

bool IsCurrentDeviceRemoved() noexcept {
    return g_device && FAILED(g_device->GetDeviceRemovedReason());
}

void WaitForGpu() {
    if (!g_commandQueue || !g_fence || !g_fenceEvent || IsCurrentDeviceRemoved()) {
        return;
    }
    if (g_fence->GetCompletedValue() == UINT64_MAX) {
        return;
    }
    const UINT64 waitVal = ++g_fenceValue;
    if (SUCCEEDED(g_commandQueue->Signal(g_fence.Get(), waitVal))) {
        const UINT64 completed = g_fence->GetCompletedValue();
        if (completed != UINT64_MAX && completed < waitVal) {
            if (SUCCEEDED(g_fence->SetEventOnCompletion(waitVal, g_fenceEvent))) {
                WaitForSingleObject(g_fenceEvent, 2000);
            }
        }
    }
}

void ReleaseSwapChainTargets() {
    g_frameContexts.clear();
    g_rtvHeap.Reset();
}

bool CreateSwapChainTargets(IDXGISwapChain3* swapChain, UINT bufferCount, DXGI_FORMAT rtvFormat) {
    ReleaseSwapChainTargets();

    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = bufferCount;
    rtvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(g_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g_rtvHeap)))) {
        return false;
    }

    const UINT rtvStep = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtvStart = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();

    g_frameContexts.resize(bufferCount);
    for (UINT i = 0; i < bufferCount; ++i) {
        FrameContext& ctx = g_frameContexts[i];
        ctx.rtvHandle.ptr = rtvStart.ptr + static_cast<SIZE_T>(i) * rtvStep;
        if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&ctx.renderTarget)))) {
            ReleaseSwapChainTargets();
            return false;
        }
        D3D12_RENDER_TARGET_VIEW_DESC rtvViewDesc{};
        rtvViewDesc.Format = rtvFormat;
        rtvViewDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_device->CreateRenderTargetView(ctx.renderTarget.Get(), &rtvViewDesc, ctx.rtvHandle);

        if (FAILED(g_device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&ctx.commandAllocator)))) {
            ReleaseSwapChainTargets();
            return false;
        }
    }
    return true;
}

bool InitImGuiDx12(UINT bufferCount, DXGI_FORMAT rtvFormat) {
    ImGui_ImplDX12_InitInfo info{};
    info.Device = g_device.Get();
    info.CommandQueue = g_commandQueue.Get();
    info.NumFramesInFlight = static_cast<int>(bufferCount);
    info.RTVFormat = rtvFormat;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.UserData = &g_srvAlloc;
    info.SrvDescriptorHeap = g_srvAlloc.heap.Get();
    info.SrvDescriptorAllocFn = &SrvDescriptorAllocator::Alloc;
    info.SrvDescriptorFreeFn = &SrvDescriptorAllocator::Free;

    if (!ImGui_ImplDX12_Init(&info)) {
        return false;
    }
    g_imguiDx12Init = true;
    return true;
}

// Only used on the render thread under g_renderMutex (never under the loader lock).
void CleanupRenderState(bool waitForGpu = true) {
    if (waitForGpu && !IsCurrentDeviceRemoved()) {
        WaitForGpu();
    }

    if (g_imguiDx12Init) {
        ImGui_ImplDX12_Shutdown();
        g_imguiDx12Init = false;
    }
    if (g_imguiWin32Init) {
        ImGui_ImplWin32_Shutdown();
        g_imguiWin32Init = false;
    }
    if (ImGui::GetCurrentContext()) {
        Menu::ReleaseFonts();
        ImGui::DestroyContext();
    }

    ReleaseSwapChainTargets();
    g_srvAlloc.Reset();
    g_commandList.Reset();
    g_fence.Reset();
    g_fenceValue = 0;
    if (g_fenceEvent) {
        CloseHandle(g_fenceEvent);
        g_fenceEvent = nullptr;
    }
    {
        std::lock_guard<std::mutex> queueLock(g_queueMutex);
        g_commandQueue.Reset();
    }
    g_device.Reset();
    g_swapChain.Reset();
    g_gameHwnd = nullptr;
    g_initialized = false;
}

// Releases all D3D12/DXGI references on DXGI_ERROR_DEVICE_REMOVED / DEVICE_RESET and re-arms
// ExecuteCommandLists capture so Leonida Trainer can cleanly re-initialize if the host recreates its device.
void ResetForDeviceLost(bool deviceRemoved) {
    SetMenuOpen(false);  // an overlay that may never come back must not keep the host's input blocked
    CleanupRenderState(!deviceRemoved);
    {
        std::lock_guard<std::mutex> queueLock(g_queueMutex);
        g_deviceRaw.store(nullptr, std::memory_order_release);
        g_commandQueue.Reset();
        g_queueCaptured.store(false, std::memory_order_release);
    }
    // Clearing g_queueCaptured re-arms capture; the hook itself stays enabled for the process lifetime.
}

bool InitializeRenderState(IDXGISwapChain3* swapChain, ID3D12Device* device) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferCount == 0 || !desc.OutputWindow) {
        return false;
    }

    g_swapChain = swapChain;
    g_device = device;
    g_gameHwnd = desc.OutputWindow;
    g_rtvFormat = desc.BufferDesc.Format;

    if (!g_srvAlloc.Initialize(g_device.Get(), 64)) {
        CleanupRenderState();
        return false;
    }

    if (!CreateSwapChainTargets(swapChain, desc.BufferCount, g_rtvFormat)) {
        CleanupRenderState();
        return false;
    }

    if (FAILED(g_device->CreateCommandList(
            0,
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            g_frameContexts[0].commandAllocator.Get(),
            nullptr,
            IID_PPV_ARGS(&g_commandList)))) {
        CleanupRenderState();
        return false;
    }
    g_commandList->Close();

    if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
        CleanupRenderState();
        return false;
    }
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_fenceEvent) {
        CleanupRenderState();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;

    ImGui::StyleColorsDark();
    Menu::LoadFonts();

    if (!ImGui_ImplWin32_Init(g_gameHwnd)) {
        CleanupRenderState();
        return false;
    }
    g_imguiWin32Init = true;

    if (!InitImGuiDx12(desc.BufferCount, g_rtvFormat)) {
        CleanupRenderState();
        return false;
    }

    if (!g_inputInstalled) {
        Input::SetHotkeys(g_config);
        Input::Install(g_gameHwnd);
        // First frame: the exe is fully unpacked now, so AOB scans see real code.
        MenuBridge::Initialize(g_dataDir);
        MenuBridge::ApplyStartupDefaults(g_config);
        Menu::SetModuleDir(g_dataDir);
        if (g_config.startOpen) {
            SetMenuOpen(true);
        }
        g_inputInstalled = true;
    }
    g_initialized = true;
    return true;
}

void RenderImGuiFrame() {
    if (!g_initialized || !g_swapChain || !g_commandQueue || g_frameContexts.empty()) {
        return;
    }
    if (IsCurrentDeviceRemoved()) {
        ResetForDeviceLost(true);
        return;
    }

    const UINT bbIdx = g_swapChain->GetCurrentBackBufferIndex();
    if (bbIdx >= g_frameContexts.size()) {
        return;
    }

    FrameContext& ctx = g_frameContexts[bbIdx];
    if (!ctx.renderTarget) {
        return;
    }
    const D3D12_RESOURCE_DESC rtDesc = ctx.renderTarget->GetDesc();
    const uint32_t backbufferWidth = static_cast<uint32_t>(rtDesc.Width);
    const uint32_t backbufferHeight = static_cast<uint32_t>(rtDesc.Height);
    if (backbufferWidth == 0 || backbufferHeight == 0) {
        return;
    }

    const UINT64 completedValue = g_fence->GetCompletedValue();
    if (completedValue == UINT64_MAX) {
        ResetForDeviceLost(true);
        return;
    }
    if (ctx.fenceValue != 0 && completedValue < ctx.fenceValue) {
        if (SUCCEEDED(g_fence->SetEventOnCompletion(ctx.fenceValue, g_fenceEvent))) {
            WaitForSingleObject(g_fenceEvent, 1000);
        }
        if (g_fence->GetCompletedValue() == UINT64_MAX || IsCurrentDeviceRemoved()) {
            ResetForDeviceLost(true);
            return;
        }
    }

    const HRESULT allocHr = ctx.commandAllocator->Reset();
    if (FAILED(allocHr)) {
        if (IsDeviceRemovedHr(allocHr) || IsCurrentDeviceRemoved()) {
            ResetForDeviceLost(true);
        }
        return;
    }
    const HRESULT listHr = g_commandList->Reset(ctx.commandAllocator.Get(), nullptr);
    if (FAILED(listHr)) {
        if (IsDeviceRemovedHr(listHr) || IsCurrentDeviceRemoved()) {
            ResetForDeviceLost(true);
        }
        return;
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = ctx.renderTarget.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_commandList->ResourceBarrier(1, &barrier);

    {
        // ImGui reads modifier keys through GetKeyState; let those calls see real state.
        Input::ScopedPassthrough passthrough;
        ImGuiIO& io = ImGui::GetIO();
        constexpr ImGuiConfigFlags kNoInput = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
        io.ConfigFlags = g_menuOpen ? (io.ConfigFlags & ~kNoInput) : (io.ConfigFlags | kNoInput);
        io.MouseDrawCursor = g_menuOpen;  // games often hide the OS cursor
        Input::DrainUiMessages(&ImGui_ImplWin32_WndProcHandler);

        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        io.DisplaySize = ImVec2(static_cast<float>(backbufferWidth), static_cast<float>(backbufferHeight));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        ImGui::NewFrame();

        bool open = true;
        Menu::Render(&open, g_config);
        if (!open) {
            SetMenuOpen(false);
        }

        ImGui::Render();
    }

    g_commandList->OMSetRenderTargets(1, &ctx.rtvHandle, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = { g_srvAlloc.heap.Get() };
    g_commandList->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_commandList.Get());

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_commandList->ResourceBarrier(1, &barrier);

    const HRESULT closeHr = g_commandList->Close();
    if (SUCCEEDED(closeHr)) {
        ID3D12CommandList* lists[] = { g_commandList.Get() };
        if (g_oExecuteCommandLists) {
            g_oExecuteCommandLists(g_commandQueue.Get(), 1, lists);
        } else {
            g_commandQueue->ExecuteCommandLists(1, lists);
        }

        const UINT64 nextFence = ++g_fenceValue;
        const HRESULT sigHr = g_commandQueue->Signal(g_fence.Get(), nextFence);
        if (SUCCEEDED(sigHr)) {
            ctx.fenceValue = nextFence;
        } else if (IsDeviceRemovedHr(sigHr) || IsCurrentDeviceRemoved()) {
            ResetForDeviceLost(true);
        }
    } else if (IsDeviceRemovedHr(closeHr) || IsCurrentDeviceRemoved()) {
        ResetForDeviceLost(true);
    }
}

void STDMETHODCALLTYPE hkExecuteCommandLists(
    ID3D12CommandQueue* pQueue,
    UINT NumCommandLists,
    ID3D12CommandList* const* ppCommandLists) {

    // Once captured this is a pure pass-through. The hook is never disabled: MH_DisableHook would restore
    // the bytes MinHook saw at create time and wipe any detour another mod stacked on top since.
    if (g_queueCaptured.load(std::memory_order_acquire)) {
        return g_oExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
    }
    if (!g_shuttingDown.load(std::memory_order_acquire)) {
        ID3D12Device* expectedDevice = g_deviceRaw.load(std::memory_order_acquire);
        if (expectedDevice && pQueue && pQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ComPtr<ID3D12Device> queueDevice;
            if (SUCCEEDED(pQueue->GetDevice(IID_PPV_ARGS(&queueDevice))) && queueDevice.Get() == expectedDevice) {
                std::lock_guard<std::mutex> lock(g_queueMutex);
                if (!g_queueCaptured.load(std::memory_order_relaxed)) {
                    g_commandQueue = pQueue;
                    g_queueCaptured.store(true, std::memory_order_release);
                }
            }
        }
    }

    g_oExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
}

// Shared by Present and Present1; runs before the original call.
void OnPresent(IDXGISwapChain* pSwapChain, UINT Flags) {
    if (g_shuttingDown.load(std::memory_order_acquire) || (Flags & DXGI_PRESENT_TEST) != 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (g_initialized && IsCurrentDeviceRemoved()) {
        ResetForDeviceLost(true);
    }

    if (!g_initialized) {
        ComPtr<IDXGISwapChain3> sc3;
        ComPtr<ID3D12Device> dev;
        if (SUCCEEDED(pSwapChain->QueryInterface(IID_PPV_ARGS(&sc3))) &&
            SUCCEEDED(sc3->GetDevice(IID_PPV_ARGS(&dev))) &&
            SUCCEEDED(dev->GetDeviceRemovedReason())) {
            g_deviceRaw.store(dev.Get(), std::memory_order_release);
            if (g_queueCaptured.load(std::memory_order_acquire) && g_commandQueue) {
                if (!InitializeRenderState(sc3.Get(), dev.Get())) {
                    ResetForDeviceLost(FAILED(dev->GetDeviceRemovedReason()));
                }
            }
        }
    }

    Input::ReleaseHeldBack();
    if (g_initialized && pSwapChain == g_swapChain.Get()) {
        PollIniHotReload();
        const bool focused = IsGameFocused();
        const bool textInputActive =
            g_menuOpen && ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantTextInput;
        PollMenuToggle(focused, textInputActive);
        // Ctrl+Shift+N flips free-fly while the menu is closed; the sticks / keys feed it only then.
        if (g_noclipHotkey.Update(
                focused && ltcore::ChordDown(g_config.controls.keyNoclip, static_cast<unsigned>(g_config.controls.noclipMods)),
                !g_menuOpen)) {
            MenuBridge::ToggleNoclip();
        }
        const SandboxToggles toggles = MenuBridge::GetToggles();
        const bool flying = focused && !g_menuOpen && (toggles.noclip || toggles.carFlight);
        const FlyInput fly = Input::PollFly(flying);
        MenuBridge::SetNoclipInput({ fly.forward, fly.right, fly.up, fly.boost, fly.pitch });
        g_lastOverlayFrame = GetTickCount64();
        if (g_menuOpen) {
            RenderImGuiFrame();
        }
    } else if (g_menuOpen && GetTickCount64() - g_lastOverlayFrame > 1000) {
        // The host presents through another swap chain, so the menu can be neither seen nor closed: give input back.
        SetMenuOpen(false);
    }
}

// One guard for both entry points, in case a runtime routes one through the other.
thread_local bool t_inPresent = false;

void GuardedOnPresent(IDXGISwapChain* pSwapChain, UINT Flags) {
    if (!t_inPresent) {
        t_inPresent = true;
        OnPresent(pSwapChain, Flags);
        t_inPresent = false;
    }
}

void HandlePresentResult(IDXGISwapChain* pSwapChain, HRESULT hr) {
    if (!IsDeviceRemovedHr(hr) || g_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (g_initialized && pSwapChain == g_swapChain.Get()) {
        ResetForDeviceLost(true);
    }
}

HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    GuardedOnPresent(pSwapChain, Flags);
    const HRESULT hr = g_oPresent(pSwapChain, SyncInterval, Flags);
    HandlePresentResult(pSwapChain, hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE hkPresent1(
    IDXGISwapChain1* pSwapChain,
    UINT SyncInterval,
    UINT Flags,
    const DXGI_PRESENT_PARAMETERS* pParams) {
    GuardedOnPresent(pSwapChain, Flags);
    const HRESULT hr = g_oPresent1(pSwapChain, SyncInterval, Flags, pParams);
    HandlePresentResult(pSwapChain, hr);
    return hr;
}

// Shared by ResizeBuffers and ResizeBuffers1; `resize` performs the original call.
template <typename ResizeCall>
HRESULT HandleResize(IDXGISwapChain* pSwapChain, ResizeCall&& resize) {
    if (g_shuttingDown.load(std::memory_order_acquire)) {
        return resize();
    }

    std::lock_guard<std::mutex> lock(g_renderMutex);

    const bool isTargetSwapChain = g_initialized && (pSwapChain == g_swapChain.Get());
    if (isTargetSwapChain && IsCurrentDeviceRemoved()) {
        ResetForDeviceLost(true);
        return resize();
    }

    const UINT oldBufferCount = static_cast<UINT>(g_frameContexts.size());
    if (isTargetSwapChain) {
        WaitForGpu();
        if (g_imguiDx12Init) {
            ImGui_ImplDX12_InvalidateDeviceObjects();
        }
        ReleaseSwapChainTargets();
    }

    const HRESULT hr = resize();

    if (isTargetSwapChain) {
        if (IsDeviceRemovedHr(hr) || IsCurrentDeviceRemoved()) {
            ResetForDeviceLost(true);
        } else if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC desc{};
            if (SUCCEEDED(g_swapChain->GetDesc(&desc)) && desc.BufferCount > 0) {
                const DXGI_FORMAT newFmt = desc.BufferDesc.Format;
                if (CreateSwapChainTargets(g_swapChain.Get(), desc.BufferCount, newFmt)) {
                    if (newFmt != g_rtvFormat || desc.BufferCount != oldBufferCount) {
                        g_rtvFormat = newFmt;
                        if (g_imguiDx12Init) {
                            ImGui_ImplDX12_Shutdown();
                            g_imguiDx12Init = false;
                        }
                        if (!InitImGuiDx12(desc.BufferCount, g_rtvFormat) && IsCurrentDeviceRemoved()) {
                            ResetForDeviceLost(true);
                        }
                    } else if (g_imguiDx12Init) {
                        ImGui_ImplDX12_CreateDeviceObjects();
                    }
                } else if (IsCurrentDeviceRemoved()) {
                    ResetForDeviceLost(true);
                }
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE hkResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags) {
    return HandleResize(pSwapChain, [&] {
        return g_oResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    });
}

HRESULT STDMETHODCALLTYPE hkResizeBuffers1(
    IDXGISwapChain3* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags,
    const UINT* pCreationNodeMask,
    IUnknown* const* ppPresentQueue) {
    return HandleResize(pSwapChain, [&] {
        return g_oResizeBuffers1(
            pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    });
}

bool ResolveDummyVtableAddresses() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LeonidaTrainerDummyClass";

    const ATOM atom = RegisterClassExW(&wc);
    if (!atom) {
        return false;
    }

    HWND dummyHwnd = CreateWindowExW(
        0, wc.lpszClassName, L"LeonidaTrainerDummy", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    bool ok = false;
    if (dummyHwnd) {
        {
            ComPtr<IDXGIFactory4> factory;
            ComPtr<ID3D12Device> device;
            ComPtr<ID3D12CommandQueue> cmdQueue;
            ComPtr<IDXGISwapChain1> swapChain1;
            ComPtr<IDXGISwapChain3> swapChain3;

            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
                SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {

                D3D12_COMMAND_QUEUE_DESC cqDesc{};
                cqDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
                if (SUCCEEDED(device->CreateCommandQueue(&cqDesc, IID_PPV_ARGS(&cmdQueue)))) {
                    DXGI_SWAP_CHAIN_DESC1 scDesc{};
                    scDesc.BufferCount = 2;
                    scDesc.Width = 100;
                    scDesc.Height = 100;
                    scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                    scDesc.SampleDesc.Count = 1;

                    if (SUCCEEDED(factory->CreateSwapChainForHwnd(
                            cmdQueue.Get(), dummyHwnd, &scDesc, nullptr, nullptr, &swapChain1)) &&
                        SUCCEEDED(swapChain1.As(&swapChain3))) {
                        void** scVtable = *reinterpret_cast<void***>(swapChain3.Get());
                        void** cqVtable = *reinterpret_cast<void***>(cmdQueue.Get());
                        g_presentTarget = scVtable[VC_VT_SWAPCHAIN_PRESENT];
                        g_resizeBuffersTarget = scVtable[VC_VT_SWAPCHAIN_RESIZEBUFFERS];
                        g_present1Target = scVtable[VC_VT_SWAPCHAIN1_PRESENT1];
                        g_resizeBuffers1Target = scVtable[VC_VT_SWAPCHAIN3_RESIZEBUFFERS1];
                        g_executeCmdListsTarget = cqVtable[VC_VT_QUEUE_EXECUTECOMMANDLISTS];
                        ok = g_presentTarget && g_resizeBuffersTarget && g_present1Target &&
                             g_resizeBuffers1Target && g_executeCmdListsTarget;
                    }
                }
            }
        }

        DestroyWindow(dummyHwnd);
    }

    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

} // namespace

void Install(HMODULE hModule) {
    // Everything Leonida Trainer writes lives in %LOCALAPPDATA%\Leonida Trainer\; copies beside the .asi are only read, once.
    const std::filesystem::path moduleDir = GetModuleDirectory(hModule);
    ltcore::DataFile(moduleDir, L"Leonida Trainer", L"LeonidaTrainerWaypoints.ini");
    g_dataDir = ltcore::DataFile(moduleDir, L"Leonida Trainer", L"LeonidaTrainer.ini").parent_path();
    // Build profiles are read before anything looks for the game image: a new build is a data file,
    // not a new release. The probe report needs both folders to show what the trainer sees.
    vc::probe::Configure(moduleDir, g_dataDir);
    vc::rage::SetProfileDirs({ moduleDir / L"profiles", g_dataDir / L"profiles" });
    g_config = LoadOrCreateConfig(g_dataDir);
    GetIniWriteTime(g_lastIniWriteTime);
    g_lastIniCheckTick = GetTickCount64();

    if (!ResolveDummyVtableAddresses()) {
        return;
    }

    // Create+enable must not interleave with another overlay DLL patching the same prologues.
    const ltcore::ScopedLock hookLock(ltcore::kD3D12HookLock);
    if (MH_Initialize() != MH_OK) {
        return;
    }

    if (MH_CreateHook(g_presentTarget, reinterpret_cast<void*>(&hkPresent),
            reinterpret_cast<void**>(&g_oPresent)) != MH_OK ||
        MH_CreateHook(g_present1Target, reinterpret_cast<void*>(&hkPresent1),
            reinterpret_cast<void**>(&g_oPresent1)) != MH_OK ||
        MH_CreateHook(g_resizeBuffersTarget, reinterpret_cast<void*>(&hkResizeBuffers),
            reinterpret_cast<void**>(&g_oResizeBuffers)) != MH_OK ||
        MH_CreateHook(g_resizeBuffers1Target, reinterpret_cast<void*>(&hkResizeBuffers1),
            reinterpret_cast<void**>(&g_oResizeBuffers1)) != MH_OK ||
        MH_CreateHook(g_executeCmdListsTarget, reinterpret_cast<void*>(&hkExecuteCommandLists),
            reinterpret_cast<void**>(&g_oExecuteCommandLists)) != MH_OK) {
        MH_Uninitialize();
        return;
    }

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        MH_Uninitialize();
        return;
    }

    g_hooksInstalled.store(true, std::memory_order_release);
}

void ShutdownForProcessExit() {
    // Called from DLL_PROCESS_DETACH under the loader lock. The module is pinned, so this
    // only happens at process exit: never wait on GPU fences or release D3D12/ImGui
    // objects here (the OS reclaims them); just stop every hook from doing work and put
    // the game's original code bytes back (VirtualProtect + memcpy: loader-lock safe).
    g_shuttingDown.store(true, std::memory_order_release);
    Input::Shutdown();
    if (g_hooksInstalled.exchange(false, std::memory_order_acq_rel)) {
        MH_DisableHook(MH_ALL_HOOKS);
    }
    MenuBridge::RestoreForProcessExit();
}

} // namespace vc::DxgiHook
