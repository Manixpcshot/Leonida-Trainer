// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"
#include "dxgi_hook.h"
#include "brand_identity.hpp"

#include <Windows.h>

#include <mutex>

namespace {

HMODULE g_module = nullptr;
std::once_flag g_initOnce;

BOOL CALLBACK FindRenderWindow(HWND hwnd, LPARAM found) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    RECT rc{};
    if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && GetClientRect(hwnd, &rc) &&
        rc.right >= 320 && rc.bottom >= 200) {
        *reinterpret_cast<bool*>(found) = true;
        return FALSE;
    }
    return TRUE;
}

// Loaded at process start, so wait until the host has brought up Direct3D 12 and a real window.
DWORD WINAPI HookThreadProc(LPVOID) {
    for (;;) {
        bool hasWindow = false;
        if (GetModuleHandleW(L"d3d12.dll") && GetModuleHandleW(L"dxgi.dll")) {
            EnumWindows(&FindRenderWindow, reinterpret_cast<LPARAM>(&hasWindow));
        }
        if (hasWindow) {
            break;
        }
        Sleep(100);
    }
    vc::WaitForViseHost(10000);
    vc::DxgiHook::Install(g_module);
    return 0;
}

} // namespace

// Called by ASI loaders after LoadLibrary, and by our own thread for loaders that don't.
// Never blocks the caller, which may be the host's main thread.
extern "C" __declspec(dllexport) void InitializeASI() {
    std::call_once(g_initOnce, [] {
        // Pin the module: hooks and a subclassed WndProc point into our code, so we must
        // never be unmapped. DLL_PROCESS_DETACH then only happens at process exit.
        HMODULE pinned = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&HookThreadProc),
            &pinned);
        if (HANDLE thread = CreateThread(nullptr, 0, HookThreadProc, nullptr, 0, nullptr)) {
            CloseHandle(thread);
        }
    });
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        (void)nd::AnchorIdentity();
        OutputDebugStringA(ND_BANNER "\n");
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        const auto bootstrap = [](LPVOID) -> DWORD {
            InitializeASI();
            return 0;
        };
        if (HANDLE thread = CreateThread(nullptr, 0, bootstrap, nullptr, 0, nullptr)) {
            CloseHandle(thread);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        // Loader lock is held: no thread joins, no GPU fence waits, no D3D12 releases.
        vc::DxgiHook::ShutdownForProcessExit();
    }
    return TRUE;
}
