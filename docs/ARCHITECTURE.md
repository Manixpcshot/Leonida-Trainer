# Leonida Trainer: Architecture

> Leonida Trainer is a rebranded build of [VImenu](https://github.com/PEVsufferer/VImenu) (GPL-3.0-or-later).
> The component map, hook list and threading model below are that project's design, with the
> names changed; gameplay behaviour is unchanged.

## 1. Components

| File | Role |
|---|---|
| `dllmain.cpp` | `InitializeASI` export; pins the module and waits for Direct3D 12 and a window before hooking |
| `backend.cpp` | `IGameBackend`: VISE and Standalone ASI runtimes, `DetectRuntime`, the `vise_plugin_init` / `vise_plugin_shutdown` exports |
| `dxgi_hook.cpp` | DXGI/D3D12 hooks, the ImGui frame, the `F7` / pad-chord toggle, and `ResetForDeviceLost` |
| `input.cpp` | Blocks game input while the menu is open; menu navigation (`MenuNavTracker`) |
| `menu.cpp` | The ImGui vertical trainer menu (render thread): drawn banner, main page with seven categories plus quick toggles, drill-down pages |
| `menu_bridge.cpp` | Mailbox between the render thread and the script thread; saved locations |
| `sandbox.cpp` | All game-side logic, run on the script thread through VISE natives |
| `rage/rage_runtime.cpp`, `rage/inline_hook.cpp` | Chain-safe `scrThread_interp` hook and native invoker |
| `rage/build_profile.cpp` | Build profiles: parse, match, round-trip (`profiles\*.profile`) |
| `launcher.cpp` | Launcher family from loaded modules and folder entries |
| `probe.cpp` | The `probe.txt` report |
| `rage/game_memory.cpp` | Engine routines with no native: vehicle create, weapon acquire, wallet cash, paint catalog |
| `config.cpp`, `waypoints.cpp` | `LeonidaTrainer.ini` and `LeonidaTrainerWaypoints.ini` |

## 2. Startup and runtimes

`DllMain` only disables thread notifications and starts a thread that calls `InitializeASI`. ASI loaders call the same export; a `std::once_flag` makes the second call a no-op. It never blocks its caller: a separate thread waits until `d3d12.dll`, `dxgi.dll` and a visible window of at least 320×200 exist (both DLLs are delay-loaded), then installs the DXGI hooks. If `vise_core.dll` is loaded, that thread first waits up to 10 s for `vise_plugin_init`.

On the first frame `DetectRuntime` picks the backend:

- **VISE:** `vise_plugin_init` registered a tick with a host that has `invoke_native`. The sandbox runs on VISE's ticks and calls through VISE's host table. Leonida Trainer installs no script hook. The image base for `game_memory.cpp`, which VISE does not expose, comes from the standalone locator.
- **Standalone ASI:** `rage_runtime` finds the image whose PE size + COFF timestamp matches a
  **build profile** (the built-in one is the validated build; `profiles\*.profile` adds more), scans
  its natives and installs the script-thread hook at that profile's `script_tick_rva`, verifying its
  `prologue` first. A profile with `engine_routines = 1` is the only kind allowed to call the
  hard-coded engine offsets in `game_memory.cpp`.

## 3. Hooks

| Purpose | Hook |
|---|---|
| Frame tick, overlay | `IDXGISwapChain::Present` / `Present1` |
| Resize | `ResizeBuffers` / `ResizeBuffers1` |
| Queue capture | `ID3D12CommandQueue::ExecuteCommandLists` (first DIRECT queue) |
| Script thread (standalone) | Inline hook on `scrThread_interp`, chained so external VISE and other overlay mods keep working regardless of load order |
| Input blocking | `GetAsyncKeyState`, `GetKeyState`, `GetKeyboardState`, raw input, `SetCursorPos`, `ClipCursor`, `XInputGetState*`, and a WndProc subclass |

`vtable_check.c` statically asserts each vtable slot against the SDK headers.

## 4. Threads

- **Render thread (`Present`):** INI hot reload, then the menu toggle, then `Menu::Render`. The menu reads a `SandboxSnapshot` and writes `SandboxToggles` plus queued `SandboxCommand`s, all under one mutex (`menu_bridge.cpp`).
- **Script thread (`scrThread_interp`):** each tick, `OnScriptTick` swaps out the queued commands and calls `Sandbox::Tick`, which:
  1. refreshes the snapshot,
  2. runs the commands,
  3. re-applies the toggles,
  4. advances the multi-tick jobs (vehicle spawn, weapon grants, teleport streaming).
- **Device lost:** when Present or ResizeBuffers returns `DXGI_ERROR_DEVICE_REMOVED`, `ResetForDeviceLost` releases every D3D12/DXGI object and lets the next swap chain re-initialize.
- **Exit:** under the loader lock, Leonida Trainer only disables its hooks. It never waits on threads or fences.

## 5. Sandbox details

- **Toggles** are applied every tick while on, and reverted once when switched off. Examples: the wanted cap goes back to its default, and the sprint multiplier is reset.
- **Super jump:** on the rising edge of a real on-foot jump, the velocity is replaced with a strong upward one, with a 0.65 s cooldown.
- **Vehicle spawn:**
  1. Request the model, then poll it every 0.1 s, giving up after 15 s.
  2. Snapshot the vehicle pool and submit the engine's create request.
  3. Diff the pool to find the new vehicle (two new ones of the same model nearby: stop, seat nobody).
  4. Mark it as a mission entity and move it to the aimed spot. The aim follows the engine's forward vector.
  5. Unlock it, start the engine and seat the player with the warp task, resent every second;
     `SET_PED_INTO_VEHICLE` only once, after 3 s, because it can cancel the warp.
- **Grant all weapons:** raise the long-gun carry limit, then submit one acquire transaction per tick for each weapon the player doesn't already own.
- **Paint presets:** the purchasable paint catalog is read once, and the closest RGB entry per paint slot is installed as a mod item.
- **Teleport:** a far or waypoint teleport freezes the target and streams a load-scene sphere. Once the scene has loaded (or after 3 s), waypoints and landmarks probe the ground from the sky down and compare it with the water height. The target stays frozen until a surface is found, for at most 8 s.
- **Vehicle flight:** while on and the player sits in a vehicle, gravity is off and every tick sets rotation and velocity from the input. Gravity comes back on toggle-off, exit, vehicle change or noclip, unless Anti-Gravity holds it. The host accepts no native calls during plugin shutdown, so the first tick after a reload resets gravity instead.
- **Cash:** an inventory item, not a stat. A preset first submits an inventory acquire transaction for `CURRENCY_CASH`, then watches the balance the game's scripts read (`_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET`) for 2 s. If it does not move, the wallet item's quantity is written directly, clamped. Every step is logged.
- **Evidence logs:** spawn, seating, cash, teleport, paint and weapon removal write one `Leonida Trainer ...` line per step to the host log (`vise.log`).

## 6. Input

- While the menu is open, the game sees no keyboard or mouse movement and a connected-but-idle controller. Key and button *releases* always get through, so nothing sticks.
- `Esc` is a Back key like `Backspace` and `Numpad 0`. When it closes the menu, the game keeps not seeing it until it is released, so it does not also open the pause menu.
- Menu keys are sampled once a frame and also recorded from `WM_KEYDOWN`, so a tap shorter than a frame still counts. Only the cached controller slot is read each frame; empty slots are probed every 2 s.
- The menu toggle key is swallowed. On a controller, only the press that toggles the menu (X rising while RB is held) is hidden from the game, until X is released (`PadChordLatch`). Holding RB alone, or pressing X before RB, passes through.
- Inside a category, a bumper switches to the next or previous category on release, unless a face button was pressed while it was held, so `RB + X` never also switches category.

## 7. Build and tests

- C++20, static CRT, `/W4 /WX /permissive- /utf-8`. Dependencies: MinHook 1.3.4 and Dear ImGui 1.93.1, via `FetchContent`.
- `leonidatrainer_tests` covers:
  - the PE and pdata parsers, the scheduler, the fault guard and inline-hook chaining;
  - the sandbox against a mock native host (wanted lock, super-jump impulse and cooldown, spawn validation, timeout and soft failure, teleport, paint matching);
  - menu navigation and tabs, config and waypoint round trips, and runtime detection against a mock VISE host.
- `name_scan` greps the sources and the shipped binary for forbidden names and personal paths.
- CI builds and tests every push, and publishes the release zip on `v*` tags.

## 8. Known limits

- The engine offsets in `game_memory.cpp` are valid for one game build. A profile can enable them
  only after they were verified (`engine_routines = 1`); otherwise the spawner, weapons, cash and
  paint stay off while natives still work.
- A build without a profile reports `probe.txt` (runtime, launcher, images, profile problems, a
  template) and installs no script hook, so the overlay opens and says why.
- Input coming through DirectInput, Windows.Gaming.Input, GameInput or Steam Input is not blocked.
- Single-player only: the input hooks and the engine calls would trip anti-cheat systems.
