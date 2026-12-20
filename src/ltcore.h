// SPDX-License-Identifier: GPL-3.0-or-later
// Shared helpers: cross-DLL install locks, the writable data directory, and an unfiltered
// key read.
#pragma once

#include <windows.h>

#include <filesystem>
#include <system_error>

namespace ltcore {

// Named mutexes that serialise installs across overlay DLLs, each of which carries its own MinHook copy.
inline constexpr wchar_t kD3D12HookLock[] = L"Local\\Leonida Trainer_D3D12HookInit";
inline constexpr wchar_t kWndProcLock[] = L"Local\\Leonida Trainer_WndProcInit";

class ScopedLock {
public:
    explicit ScopedLock(const wchar_t* name) : h_(CreateMutexW(nullptr, FALSE, name)) {
        if (h_) {
            // shortcut: after 5 s we install unlocked rather than never; a stuck peer only costs the old race back.
            const DWORD r = WaitForSingleObject(h_, 5000);
            owned_ = r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
        }
    }
    ~ScopedLock() {
        if (owned_) {
            ReleaseMutex(h_);
        }
        if (h_) {
            CloseHandle(h_);
        }
    }
    ScopedLock(const ScopedLock&) = delete;
    ScopedLock& operator=(const ScopedLock&) = delete;

private:
    HANDLE h_;
    bool owned_ = false;
};

// %LOCALAPPDATA%\<mod>\ (created). Falls back to %TEMP% when LOCALAPPDATA is unset; never the game folder.
inline std::filesystem::path DataDir(const wchar_t* mod) {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::filesystem::path root = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf) : std::filesystem::temp_directory_path();
    std::filesystem::path dir = root / mod;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// Writable path for <name>. The first time, an existing copy beside the .asi is copied in, so old
// settings carry over; the file beside the .asi is only ever read.
inline std::filesystem::path DataFile(const std::filesystem::path& moduleDir, const wchar_t* mod, const wchar_t* name) {
    std::filesystem::path dst = DataDir(mod) / name;
    std::error_code ec;
    if (!std::filesystem::exists(dst, ec) && !moduleDir.empty()) {
        const std::filesystem::path legacy = moduleDir / name;
        if (std::filesystem::is_regular_file(legacy, ec)) {
            std::filesystem::copy_file(legacy, dst, std::filesystem::copy_options::skip_existing, ec);
        }
    }
    return dst;
}

// Key state straight from the kernel: no user32 detour (ours or another mod's input filter) sees this call.
inline bool RawKeyDown(int vk) {
    using Fn = SHORT(WINAPI*)(int);
    static const Fn fn = [] {
        const HMODULE m = GetModuleHandleW(L"win32u.dll");
        return m ? reinterpret_cast<Fn>(GetProcAddress(m, "NtUserGetAsyncKeyState")) : nullptr;
    }();
    return ((fn ? fn(vk) : ::GetAsyncKeyState(vk)) & 0x8000) != 0;
}

// Exact modifier match: held Ctrl/Shift/Alt must equal the wanted set, so Ctrl+F2 never fires a bare-F2 bind.
enum : unsigned { kModCtrl = 1, kModShift = 2, kModAlt = 4 };

inline unsigned HeldMods() {
    return (RawKeyDown(VK_CONTROL) ? kModCtrl : 0u) | (RawKeyDown(VK_SHIFT) ? kModShift : 0u) | (RawKeyDown(VK_MENU) ? kModAlt : 0u);
}

// A bind fires only while its key is down and exactly its modifiers are held.
inline bool ChordDown(unsigned vk, unsigned mods) {
    return vk != 0 && RawKeyDown(static_cast<int>(vk)) && HeldMods() == mods;
}

} // namespace ltcore
