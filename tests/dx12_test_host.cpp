// SPDX-License-Identifier: GPL-3.0-or-later
// Leonida Trainer Test Host: a tiny DX12 "game" for testing Leonida Trainer live. Local builds only, never
// packaged.
//
// It moves a camera from its own input (WASD/Space/C via GetAsyncKeyState, mouse look via
// Raw Input while the right button is held). With the Leonida Trainer overlay open (F7) the host's
// input stops working, which shows the menu's input blocking. Run with --load-asi to
// load LeonidaTrainer.asi at startup the way an ASI loader does, and --hidden to keep the window
// off-screen and unfocused for automated runs.
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace {

// The "engine camera". Static storage: fixed RVA per build.
struct SimCamera {
    float world[16];  // RowMajor4x4, camera->world, Y-up LH (DirectX convention)
    float fov;        // vertical, degrees
};
SimCamera g_camera;

constexpr UINT kWidth = 1280;
constexpr UINT kHeight = 720;
constexpr UINT kFrames = 2;

HWND g_hwnd = nullptr;
LONG g_rawDx = 0;
LONG g_rawDy = 0;

std::filesystem::path ExeDir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::filesystem::path(path).parent_path();
}

void ResetCamera() {
    XMMATRIX w = XMMatrixIdentity();
    w.r[3] = XMVectorSet(0.0f, 2.0f, -10.0f, 1.0f);
    XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(g_camera.world), w);
    g_camera.fov = 65.0f;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_INPUT: {
            RAWINPUT ri{};
            UINT size = sizeof(ri);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) !=
                    static_cast<UINT>(-1) &&
                ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                g_rawDx += ri.data.mouse.lLastX;
                g_rawDy += ri.data.mouse.lLastY;
            }
            return DefWindowProcW(hwnd, msg, w, l);
        }
        case WM_KEYDOWN:
            if (w == VK_ESCAPE) {
                DestroyWindow(hwnd);
            } else if (w == VK_BACK) {
                ResetCamera();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, w, l);
    }
}

bool Key(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// The host's own camera control: read-modify-write, and only when there is input.
// Returns a short description of the input it saw (shows Leonida Trainer's input blocking).
std::wstring UpdateCameraFromInput(float dt) {
    const LONG dx = g_rawDx;
    const LONG dy = g_rawDy;
    g_rawDx = g_rawDy = 0;
    const bool look = Key(VK_RBUTTON) && (dx != 0 || dy != 0);
    const float mx = (Key('D') ? 1.0f : 0.0f) - (Key('A') ? 1.0f : 0.0f);
    const float my = (Key(VK_SPACE) ? 1.0f : 0.0f) - (Key('C') ? 1.0f : 0.0f);
    const float mz = (Key('W') ? 1.0f : 0.0f) - (Key('S') ? 1.0f : 0.0f);
    const bool move = mx != 0.0f || my != 0.0f || mz != 0.0f;
    if (!look && !move) {
        return Key(VK_RBUTTON) ? L"RMB" : L"none";
    }
    XMMATRIX m = XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(g_camera.world));
    const XMVECTOR pos = m.r[3];
    m.r[3] = g_XMIdentityR3;
    if (look) {
        m = XMMatrixRotationX(static_cast<float>(dy) * 0.003f) * m * XMMatrixRotationY(static_cast<float>(dx) * 0.003f);
    }
    const float step = 6.0f * dt;
    m.r[3] = XMVectorAdd(pos, XMVectorScale(
        XMVectorAdd(XMVectorAdd(XMVectorScale(m.r[0], mx), XMVectorScale(m.r[2], mz)), XMVectorSet(0.0f, my, 0.0f, 0.0f)),
        step));
    XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(g_camera.world), m);
    return look && move ? L"keys+mouse" : (look ? L"mouse" : L"keys");
}

struct CameraView {
    float pos[3];
    float yaw, pitch, roll, fov;
};

CameraView ReadCamera() {
    const float* m = g_camera.world;  // rows: right, up, forward, position
    CameraView v{};
    v.pos[0] = m[12];
    v.pos[1] = m[13];
    v.pos[2] = m[14];
    v.pitch = XMConvertToDegrees(std::asin(std::fmax(-1.0f, std::fmin(1.0f, -m[9]))));
    v.yaw = XMConvertToDegrees(std::atan2(m[8], m[10]));
    v.roll = XMConvertToDegrees(std::atan2(m[1], m[5]));
    v.fov = g_camera.fov;
    return v;
}

struct Renderer {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12Resource> targets[kFrames];
    ComPtr<ID3D12CommandAllocator> allocators[kFrames];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    UINT64 frameFence[kFrames]{};
    UINT rtvStep = 0;
    std::wstring adapter;

    bool Init() {
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            return false;
        }
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            ComPtr<IDXGIAdapter> warp;
            if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
                FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
                return false;
            }
            adapter = L"WARP";
        } else {
            adapter = L"GPU";
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
            return false;
        }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = kWidth;
        sd.Height = kHeight;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = kFrames;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.SampleDesc.Count = 1;
        ComPtr<IDXGISwapChain1> sc1;
        if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), g_hwnd, &sd, nullptr, nullptr, &sc1)) ||
            FAILED(sc1.As(&swapChain))) {
            return false;
        }
        factory->MakeWindowAssociation(g_hwnd, DXGI_MWA_NO_ALT_ENTER);

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = kFrames;
        if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)))) {
            return false;
        }
        rtvStep = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (UINT i = 0; i < kFrames; ++i) {
            if (FAILED(swapChain->GetBuffer(i, IID_PPV_ARGS(&targets[i]))) ||
                FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i])))) {
                return false;
            }
            device->CreateRenderTargetView(targets[i].Get(), nullptr, Rtv(i));
        }
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr,
                IID_PPV_ARGS(&list)))) {
            return false;
        }
        list->Close();
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            return false;
        }
        fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return fenceEvent != nullptr;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT i) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(i) * rtvStep;
        return h;
    }

    void WaitFor(UINT64 value) {
        if (value && fence->GetCompletedValue() < value && SUCCEEDED(fence->SetEventOnCompletion(value, fenceEvent))) {
            WaitForSingleObject(fenceEvent, 2000);
        }
    }

    void Clear(const D3D12_CPU_DESCRIPTOR_HANDLE& rtv, const float color[4], LONG l, LONG t, LONG r, LONG b) {
        const D3D12_RECT rect{ std::max(0L, l), std::max(0L, t), std::min<LONG>(kWidth, r), std::min<LONG>(kHeight, b) };
        if (rect.right > rect.left && rect.bottom > rect.top) {
            list->ClearRenderTargetView(rtv, color, 1, &rect);
        }
    }

    // Horizon + pillars every 30 degrees of yaw, projected with the camera's FOV.
    void Frame(const CameraView& cam, float time) {
        const UINT i = swapChain->GetCurrentBackBufferIndex();
        WaitFor(frameFence[i]);
        allocators[i]->Reset();
        list->Reset(allocators[i].Get(), nullptr);

        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = targets[i].Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        list->ResourceBarrier(1, &b);

        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(i);
        const float pulse = 0.5f + 0.5f * std::sin(time * 1.5f);
        const float sky[4] = { 0.10f + 0.05f * pulse, 0.06f, 0.22f + 0.08f * pulse, 1.0f };
        list->ClearRenderTargetView(rtv, sky, 0, nullptr);

        const float focal = (kHeight * 0.5f) / std::tan(XMConvertToRadians(std::fmax(cam.fov, 1.0f)) * 0.5f);
        const float pitchRad = XMConvertToRadians(std::fmax(-80.0f, std::fmin(80.0f, cam.pitch)));
        const LONG horizon = static_cast<LONG>(kHeight * 0.5f - std::tan(pitchRad) * focal);
        // Ground tint changes per 4-unit cell, so translation is visible too.
        const int cell = static_cast<int>(std::floor(cam.pos[0] / 4.0f) + std::floor(cam.pos[2] / 4.0f));
        const float ground[4] = { 0.02f, (cell & 1) ? 0.22f : 0.15f, (cell & 1) ? 0.20f : 0.26f, 1.0f };
        Clear(rtv, ground, 0, horizon, kWidth, kHeight);

        const float pink[4] = { 1.0f, 0.18f, 0.58f, 1.0f };
        const float cyan[4] = { 0.0f, 0.96f, 0.83f, 1.0f };
        for (int k = 0; k < 12; ++k) {
            float rel = static_cast<float>(k) * 30.0f - cam.yaw;
            rel = std::fmod(rel + 540.0f, 360.0f) - 180.0f;
            if (std::fabs(rel) > 80.0f) {
                continue;
            }
            const LONG x = static_cast<LONG>(kWidth * 0.5f + std::tan(XMConvertToRadians(rel)) * focal);
            const LONG half = (k == 0) ? 10 : 5;  // pillar 0 = world +Z ("north")
            Clear(rtv, k == 0 ? cyan : pink, x - half, horizon - 160, x + half, horizon);
        }
        const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        Clear(rtv, white, kWidth / 2 - 1, kHeight / 2 - 8, kWidth / 2 + 1, kHeight / 2 + 8);  // crosshair

        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &b);
        list->Close();
        ID3D12CommandList* lists[] = { list.Get() };
        queue->ExecuteCommandLists(1, lists);
        swapChain->Present(1, 0);
        queue->Signal(fence.Get(), ++fenceValue);
        frameFence[i] = fenceValue;
    }

    void Flush() {
        if (queue && fence) {
            queue->Signal(fence.Get(), ++fenceValue);
            WaitFor(fenceValue);
        }
    }
};

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int) {
    ResetCamera();
    if (cmdLine && std::wcsstr(cmdLine, L"--load-asi")) {
        const std::wstring asi = (ExeDir() / L"LeonidaTrainer.asi").wstring();
        if (!LoadLibraryW(asi.c_str())) {
            MessageBoxW(nullptr, (L"Could not load " + asi).c_str(), L"Leonida Trainer Test Host", MB_ICONERROR);
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"Leonida Trainer Test Host";
    RegisterClassExW(&wc);
    // --hidden (automated runs): an off-screen tool window that never takes focus or a taskbar
    // slot, so it cannot pop up over the desktop. It still presents frames.
    const bool hidden = cmdLine && std::wcsstr(cmdLine, L"--hidden");
    const DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    const DWORD exStyle = hidden ? (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) : 0;
    const int origin = hidden ? -32000 : CW_USEDEFAULT;
    RECT rc{ 0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight) };
    AdjustWindowRect(&rc, style, FALSE);
    g_hwnd = CreateWindowExW(exStyle, wc.lpszClassName, L"Leonida Trainer Test Host", style, origin, origin,
        rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) {
        return 1;
    }

    // Like most games: raw mouse input. Leonida Trainer piggybacks on this registration.
    const RAWINPUTDEVICE rid{ 0x01, 0x02, 0, g_hwnd };
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    Renderer r;
    if (!r.Init()) {
        MessageBoxW(g_hwnd, L"Direct3D 12 initialization failed.", L"Leonida Trainer Test Host", MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_hwnd, hidden ? SW_SHOWNOACTIVATE : SW_SHOW);

    LARGE_INTEGER freq{}, start{}, last{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    last = start;
    ULONGLONG nextTitle = 0;
    MSG msg{};
    while (msg.message != WM_QUIT) {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const float dt = static_cast<float>(now.QuadPart - last.QuadPart) / static_cast<float>(freq.QuadPart);
        last = now;
        const std::wstring input = UpdateCameraFromInput(std::fmin(dt, 0.1f));
        const CameraView cam = ReadCamera();

        if (GetTickCount64() >= nextTitle) {
            nextTitle = GetTickCount64() + 100;
            wchar_t title[256]{};
            swprintf_s(title,
                L"Leonida Trainer Test Host [%s] | pos %.2f %.2f %.2f | yaw %.1f pitch %.1f roll %.1f | FOV %.1f | host input: %s | Leonida Trainer: %s",
                r.adapter.c_str(), static_cast<double>(cam.pos[0]), static_cast<double>(cam.pos[1]),
                static_cast<double>(cam.pos[2]), static_cast<double>(cam.yaw), static_cast<double>(cam.pitch),
                static_cast<double>(cam.roll), static_cast<double>(cam.fov), input.c_str(),
                GetModuleHandleW(L"LeonidaTrainer.asi") ? L"loaded" : L"not loaded");
            SetWindowTextW(g_hwnd, title);
        }
        r.Frame(cam, static_cast<float>(now.QuadPart - start.QuadPart) / static_cast<float>(freq.QuadPart));
    }
    r.Flush();
    return 0;
}
