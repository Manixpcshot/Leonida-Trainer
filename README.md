<p align="center"><img src="assets/banner.png" alt="NeonDrive — trainer &amp; menu" width="100%"></p>

# NeonDrive — Single-Player Trainer & Menu (DirectX 12)

**NeonDrive** is a single-player trainer and mod menu overlay for DirectX 12 games: God Mode, super jump, anti-gravity vehicles, instant braking, weapon loadouts, weather and time control, and teleportation. It ships as one file, `NeonDrive.asi`, loaded by a standard ASI loader or by VISE.

<p align="center"><img src="assets/logo.png" alt="NeonDrive" width="220"></p>

**Single-player, offline only.** There is no networking code and no multiplayer hook. Do not use NeonDrive online or alongside anti-cheat software: its input hooks and engine calls can be detected and may get your account banned. Use it at your own risk. NeonDrive is not affiliated with or endorsed by any game publisher.

> NeonDrive is a renamed, rebranded build of the open-source **[VImenu](https://github.com/PEVsufferer/VImenu)** project by **PEVsufferer** (GPL-3.0-or-later). The menu layout, the synthwave overlay design and the gameplay code come from that project; the banner art, the icon and the product naming are new. The full GPL-3.0 text ships in [LICENSE](LICENSE) and the third-party MIT notices in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Features

| Category | What it does |
|---|---|
| **Player Options** | God mode, clear / lock wanted level, anti-gravity, super jump, sprint speed (1×–4×), no ragdoll / seatbelt, noclip / free-fly, clean player, heal + refill armour, reset stuck state |
| **Vehicle Spawner** | Spawn by model name or from a browser (Super, Sports, Muscle, Bikes, Helicopters, Boats), spawn-inside and despawn-previous, repair, wash, flip upright, instant brake, vehicle god mode, engine power (1×–10×), car flight (Normal / Fast / Supersonic), eight colour presets, force unlock, hotwire, strip Standard (yellow) / Advanced (red) GPS trackers, auto unlock & hotwire, delete spawned vehicles (at most 8 kept) |
| **Weapon Loadout** | Remove all weapons, give any of 88 weapons, targeting mode, infinite ammo, no reload, explosive ammo |
| **World & Time** | Weather, lock weather, time of day, freeze clock, slow motion (0.1×–1.0×), traffic and pedestrian density (0×–2×), clear area (100 m) |
| **Teleport Manager** | Map waypoint or 13 built-in landmarks (snapped to the ground or water surface), nudge forward / up 5 m, saved and named locations and map-waypoint bookmarks (`NeonDriveWaypoints.ini`) |
| **Currency / ATM** | Adds a fixed amount to the active character's cash: $10,000, $100,000, $1,000,000 or $10,000,000, capped at $999,999,999 |
| **Wardrobe & Swap** | Switch protagonist (when the partner is nearby and ready), scan and wear the game's loaded outfit presets (pick or random), clean outfit |
| **Bodyguards** | Recruit the nearest pedestrian (up to 6) into your group and relationship group with a chosen weapon, five formations, police ignore / everyone ignores you, dismiss all |
| **Story Cheats** | Screen filters, explosive and fire ammo, ghost town, chaos traffic, lightning strike. None of them sets the game's cheat-used stat, so saving stays on |
| **Collectibles** | Pull collectibles to you, drop them on you (per category or all), target radars. Rows only, marked `[Pending VISE Opcode]`: the pickup models and target stats are not in the VISE headers yet, so selecting them logs and sends nothing |
| **Settings & Bindings** | Live key rebinding, controller combo, theme presets and RGB accents, overlay scale / opacity / rows / position, startup defaults, noclip speed and sprint cap, active runtime. Stored in `NeonDrive.ini` |

Mouse, keyboard and XInput controllers are all supported.

## Design

- Synthwave overlay drawn in-engine with Dear ImGui: neon sunset header with palm silhouettes and a city skyline, magenta/cyan rows, monospace footer with the build string.
- Seven categories plus quick toggles on the main page, drill-down pages, `F3` quick search across actions, vehicles, weapons and teleports.
- Full keyboard/mouse and controller navigation, live rebinding and five theme presets.

## Runtime compatibility

NeonDrive picks its runtime at startup. **Settings & Bindings** shows which one is active at the bottom of the page.

| Runtime | When | How game actions run |
|---|---|---|
| `VISE` | VISE loads `NeonDrive.asi` and calls its `vise_plugin_init` export | Script ticks and natives come from the VISE host |
| `Standalone ASI` | Any other loader, or a VISE host without natives / ticks | NeonDrive scans for natives and installs its own script-thread hook, chained so it coexists with VISE and other overlays |

NeonDrive never checks executable names or window titles.

The gameplay features need the one supported game build, identified by its PE header. On other builds the overlay still opens and the status line reports that the native bridge is not attached. Under VISE, vehicle spawning, weapon grants and paint presets also need that build, because VISE does not expose those engine routines.

## Installation

Download `NeonDrive-v<version>-win64.zip` from [Releases](https://github.com/Manixpcshot/Leonida-Trainer/releases).

### Standard ASI setup

1. Put [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (x64) in the game's root folder, named `dinput8.dll`, `winmm.dll` or `version.dll`.
2. Put `NeonDrive.asi` in the root folder, `plugins/` or `scripts/`.
3. Start the game and press `F7`.

### VISE setup

1. Install VISE.
2. Put `NeonDrive.asi` in `plugins/`, or install it with your mod manager.
3. Start the game and press `F7`.

`NeonDrive.ini` and `NeonDriveWaypoints.ini` live in `%LOCALAPPDATA%\NeonDrive\` (nothing is written to the game folder). Existing copies beside `NeonDrive.asi` are copied there once on first run and otherwise only read. `NeonDrive.ini` is hot-reloaded.

## Controls

| Action | Keyboard / mouse | Controller |
|---|---|---|
| Open / close the menu | `F7` (ignored while `Alt` is held) | `RB + X` (`R1 + Square`) |
| Toggle noclip (menu closed) | `Ctrl+Shift+N` | n/a |
| Fly while in noclip | `WASD`, `Space` up, `Shift` down, `Ctrl` boost | Left stick, `RT` up, `LT` down, `L3` boost |
| Move selection | `Up` / `Down`, mouse hover | D-Pad Up / Down |
| Open a category / run / toggle | `Enter`, left click | `A` |
| Adjust value | `Left` / `Right`, mouse wheel | D-Pad Left / Right |
| Next / previous category | `E` / `Q`, or `Left` / `Right` / `Numpad 4` / `Numpad 6` on a toggle or action row | `RB` / `LB` |
| Reset value / delete location | `Delete` | `X` |
| Back, then close | `Esc`, `Backspace`, `Numpad 0`, right click | `B` |
| Quick-Search (actions, vehicles, weapons, teleports) | `F3` | `Y` |

While the menu is open, `Esc` only goes back in the menu and never reaches the game; with the menu closed it opens the game's pause menu as usual. The menu key, noclip key and controller combo can be changed in **Settings & Bindings**.

## Troubleshooting

- **No menu:** check that your loader actually loads `NeonDrive.asi` (it writes `%LOCALAPPDATA%\NeonDrive\NeonDrive.ini` once the game window is up).
- **`0x887A0005` (`DXGI_ERROR_DEVICE_REMOVED`):** the overlay releases its D3D12 resources and re-initializes when the game recreates its swap chain.

## Building from source

Requires Windows, Visual Studio 2022 or newer with the C++ workload, and CMake 3.20+. Only `Release | x64` is supported; it builds with `/W4` and warnings as errors.

```powershell
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\package_release.ps1
```

The plugin is `build/Release/NeonDrive.asi`; the release zip lands in `dist/`. The artwork (banner, logo, icon) is regenerated with `python tools/make_assets.py` (Pillow) — pass `--name` / `--subtitle` to restyle it. Design notes are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), and the continuous build runs in [.github/workflows/build.yml](.github/workflows/build.yml).

## Credits & licenses

- **NeonDrive** — rebrand and release packaging: [Manixpcshot](https://github.com/Manixpcshot).
- **VImenu**, the project this build is derived from: [PEVsufferer/VImenu](https://github.com/PEVsufferer/VImenu), GPL-3.0-or-later. Same license here, and the rewritten sources stay available in this repository, as GPL-3.0 requires.
- Native bridge (native discovery, invoker, fault guard, script-thread hook, SDK headers), plus the super-jump, vehicle-spawn, weapon-grant, paint-preset and cash routines: derived from **[letilav0/VISE](https://github.com/letilav0/VISE)** (MIT).
- Teleport streaming and ground-snap design: derived from **[CaullenOmdahl/vi-spectator-cam](https://github.com/CaullenOmdahl/vi-spectator-cam)** (MIT).
- Overlay UI: **[ocornut/imgui](https://github.com/ocornut/imgui)** (MIT); hooking: **[TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook)** (BSD-2-Clause).

Full MIT texts: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
