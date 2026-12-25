<p align="center"><img src="assets/banner.png" alt="Leonida Trainer — trainer &amp; menu" width="100%"></p>

# Leonida Trainer — Single-Player Trainer & Menu (DirectX 12)

**Leonida Trainer** is a single-player trainer and mod menu overlay for DirectX 12 games: God Mode, super jump, anti-gravity vehicles, instant braking, weapon loadouts, weather and time control, and teleportation. It ships as one file, `LeonidaTrainer.asi`, loaded by a standard ASI loader or by VISE.

<p align="center"><img src="assets/logo.png" alt="Leonida Trainer" width="220"></p>

**Single-player, offline only.** There is no networking code and no multiplayer hook. Do not use Leonida Trainer online or alongside anti-cheat software: its input hooks and engine calls can be detected and may get your account banned. Use it at your own risk. Leonida Trainer is not affiliated with or endorsed by any game publisher.

> Leonida Trainer is a renamed, rebranded build of the open-source **[VImenu](https://github.com/PEVsufferer/VImenu)** project by **PEVsufferer** (GPL-3.0-or-later). The menu layout, the synthwave overlay design and the gameplay code come from that project; the banner art, the icon and the product naming are new. The full GPL-3.0 text ships in [LICENSE](LICENSE) and the third-party MIT notices in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Features

| Category | What it does |
|---|---|
| **Player Options** | God mode, clear / lock wanted level, anti-gravity, super jump, sprint speed (1×–4×), no ragdoll / seatbelt, noclip / free-fly, clean player, heal + refill armour, reset stuck state |
| **Vehicle Spawner** | Spawn by model name or from a browser (Super, Sports, Muscle, Bikes, Helicopters, Boats), spawn-inside and despawn-previous, repair, wash, flip upright, instant brake, vehicle god mode, engine power (1×–10×), car flight (Normal / Fast / Supersonic), eight colour presets, force unlock, hotwire, strip Standard (yellow) / Advanced (red) GPS trackers, auto unlock & hotwire, delete spawned vehicles (at most 8 kept) |
| **Weapon Loadout** | Remove all weapons, give any of 88 weapons, targeting mode, infinite ammo, no reload, explosive ammo |
| **World & Time** | Weather, lock weather, time of day, freeze clock, slow motion (0.1×–1.0×), traffic and pedestrian density (0×–2×), clear area (100 m) |
| **Teleport Manager** | Map waypoint or 13 built-in landmarks (snapped to the ground or water surface), nudge forward / up 5 m, saved and named locations and map-waypoint bookmarks (`LeonidaTrainerWaypoints.ini`) |
| **Currency / ATM** | Adds a fixed amount to the active character's cash: $10,000, $100,000, $1,000,000 or $10,000,000, capped at $999,999,999 |
| **Wardrobe & Swap** | Switch protagonist (when the partner is nearby and ready), scan and wear the game's loaded outfit presets (pick or random), clean outfit |
| **Bodyguards** | Recruit the nearest pedestrian (up to 6) into your group and relationship group with a chosen weapon, five formations, police ignore / everyone ignores you, dismiss all |
| **Story Cheats** | Screen filters, explosive and fire ammo, ghost town, chaos traffic, lightning strike. None of them sets the game's cheat-used stat, so saving stays on |
| **Collectibles** | Pull collectibles to you, drop them on you (per category or all), target radars. Rows only, marked `[Pending VISE Opcode]`: the pickup models and target stats are not in the VISE headers yet, so selecting them logs and sends nothing |
| **Settings & Bindings** | Live key rebinding, controller combo, theme presets and RGB accents, overlay scale / opacity / rows / position, startup defaults, noclip speed and sprint cap, active runtime. Stored in `LeonidaTrainer.ini` |

Mouse, keyboard and XInput controllers are all supported.

## Other game builds

The trainer attaches to a **build profile**: a small text file with the image size, COFF timestamp,
the script-tick RVA and its prologue. One is built in (the validated build); drop more into
`profiles\` next to `LeonidaTrainer.asi`, or into `%LOCALAPPDATA%\Leonida Trainer\profiles\`:

```ini
name = My build
image_size = 184995840
coff_timestamp = 0x6AF783D4
script_tick_rva = 0x03DE2550
prologue = 41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC D8 04 00 00
engine_routines = 0
```

When nothing matches, the overlay still opens, says which build it sees, and writes
`%LOCALAPPDATA%\Leonida Trainer\probe.txt`: runtime, launcher (Vodka / MiniXS / Larp / VISE / ASI),
every game-sized image in the process with size and timestamp, every profile that failed to parse
with the reason, and a profile template for the running build. Send that file to the project and a
profile can be completed for your build. The same file is one click away in **Settings → Write Probe
Report**, and in the setup on the last step.

`engine_routines = 1` is only for builds where the engine offsets in `game_memory.cpp` were verified;
without it the spawner, weapons, cash and paint presets stay off while everything native keeps
working.

## Design

- Synthwave overlay drawn in-engine with Dear ImGui: neon sunset header with palm silhouettes and a city skyline, magenta/cyan rows, monospace footer with the build string.
- **Glass UI:** translucent rounded cards for every row, magenta glow on the selection, smoked-glass panel and footer with hairline highlights, plus a full-screen backdrop (sun glow, perspective grid, corner vignette) that can be switched off with **Neon Backdrop**.
- Eleven category pages plus the main landing page: quick toggles and four one-press quick actions (heal, repair, clear wanted, warp to waypoint), drill-down pages, `F3` quick search across the quick actions, every page action, vehicles, weapons and teleports.
- Every row label is measured against the room that is left and ellipsized, and stepper values are capped, so no label ever runs under a value at any scale from 0.80 to 1.50.
- Full keyboard/mouse and controller navigation, live rebinding and five theme presets.

## Runtime compatibility

Leonida Trainer picks its runtime at startup. **Settings & Bindings** shows which one is active at the bottom of the page.

| Runtime | When | How game actions run |
|---|---|---|
| `VISE` | VISE loads `LeonidaTrainer.asi` and calls its `vise_plugin_init` export | Script ticks and natives come from the VISE host |
| `Vodka` | Vodka launcher folder (exe + ASI loader) | Standalone runtime, `mods\` next to the launcher exe |
| `MiniXS` | Same layout as Vodka | Standalone runtime |
| `Larp` family | Exe inside `bin\` | Standalone runtime, `mods\` next to `bin\` |
| `Standalone ASI` | Any other loader, or a VISE host without natives / ticks | Leonida Trainer scans for natives and installs its own script-thread hook, chained so it coexists with VISE and other overlays |

Leonida Trainer never checks executable names or window titles.

The gameplay features need the one supported game build, identified by its PE header. On other builds the overlay still opens and the status line reports that the native bridge is not attached. Under VISE, vehicle spawning, weapon grants and paint presets also need that build, because VISE does not expose those engine routines.

## Installation

Two ways in, both from [Releases](https://github.com/Manixpcshot/Leonida-Trainer/releases):

### Setup app (recommended)

1. Run `LeonidaTrainer-Setup-v<version>.exe`. It opens on **Play**, and the sections down the left
   are the whole program: **Play · Setup · Runtimes · Trainer · Mods · Console**. The folder you
   picked last time is remembered; otherwise the setup looks in the places a launcher is unpacked to
   and fills the field in by itself.
2. **Setup** — the page reads the folder back: the launcher family it recognised (Vodka, Vise,
   MiniXS, Larp, standalone ASI), the `.asi` loader it found, the game exe **Play** would start and
   where `mods\` will go. `Browse…` picks a folder by hand, **Copy** puts the path on the clipboard,
   a folder dropped on the window counts too, and **Auto-detect** runs the search again. The notice
   at the top can be closed once you know your way around.
3. **Runtimes** — ASI loader, Visual C++ runtime and ViceHook, each with its own **Install** button
   and the count "2 of 3 ready". **Install the 2 missing** does the whole list in one run. Nothing
   here is installed behind your back: the runtime is *checked* when the window opens and installed
   only when you press the button. Skip the section if you only want the trainer.
4. **Trainer** — *Install offline build* writes the trainer baked into the exe (no internet, any
   launcher version), *From GitHub* fetches the newest release zip. An existing copy is backed up to
   `.asi.bak` first, and the page shows the version, size and path that are on disk now.
5. **Mods** — install any of the mods below with one click, or skip the section.
6. **Console** — every action the window took, in order, with the same lines in `setup.log`.
7. **Play** — the install read from the disk just now (trainer, loader, runtime, ViceHook), what to
   press in game, and **Play**, which starts the launcher exe it finds in the folder. The bottom bar
   shows where the install stands and carries the one action the page is about; the strip above it
   sums the whole install up (version, folder, runtimes, trainer).
8. Start the game and press `F7`.

The panel on the left marks every section: a green dot for done, amber for partly there, an orange
count for what is still missing. Any section can be opened once a folder is known, so nothing has to
be visited in order. `Ctrl+1` … `Ctrl+5` jump between the wizard pages, `F1` opens the console, and
every button that starts a download disables itself (and its neighbours) until that job is finished,
so a double click cannot start the same install twice.

<p align="center">
  <img src="docs/images/setup-1-play.png" alt="Play: the install read from the disk, with Play on the bottom bar" width="49%">
  <img src="docs/images/setup-2-setup.png" alt="Setup: the game folder, with the notice a launcher shows first" width="49%">
</p>
<p align="center">
  <img src="docs/images/setup-3-runtimes.png" alt="Runtimes: ASI loader, Visual C++ runtime and ViceHook, one row each" width="49%">
  <img src="docs/images/setup-4-trainer.png" alt="Trainer: offline build or the newest release" width="49%">
</p>
<p align="center">
  <img src="docs/images/setup-5-mods.png" alt="Mods: one row per mod, straight from its author's release" width="49%">
  <img src="docs/images/setup-6-console.png" alt="Console: every action, in order" width="49%">
</p>

*The six sections, as the window draws them (previews rendered by `tools/preview_setup.py`, which
measures every string with the font that draws it and reports anything that would run past its card).
The setup sets its text in [Inter](tools/fonts/OFL-inter.txt) — regular, medium and semibold — and its
wordmark in [Orbitron](tools/fonts/OFL-orbitron.txt), the same face the overlay uses, all embedded as
subsets.*

**Self-update:** the setup checks this repository's releases when it opens and shows an **Update**
button in the version card (bottom-left) when a newer build exists — it downloads it, swaps the exe after closing
and restarts itself.

### Community mods

Third-party mods are downloaded from their own GitHub releases and installed into your launcher
folder; nothing is bundled and each mod stays under its author's license. Eight of them, each with
its own tile drawn for this project and embedded in the setup, so the page looks the same offline
while the version and size still come from the author's GitHub release.

| Mod | Author | Where the setup puts it | Needs |
|---|---|---|---|
| [GrandTheftMenu](https://github.com/APOTHEKKER/GrandTheftMenu) | APOTHEKKER | the `mods/` of the PC-XBOX zip (`GTM_Host.dll`, `mods\GTM\plugins\GTM_PC.asi`); open with `F5` | — |
| [Leonida Map Tracker](https://github.com/dimouch-design/Leonida-Map-Tracker) | Dimouch-Mod | the zip's `mods/` into `mods\`; menu on `N` | ViceHook 0.10+ (VISE works too) |
| [Menyoo](https://github.com/MAFINS/MenyooSP) | MAFINS | `Menyoo.asi` and its `menyooStuff` folder next to the game exe; menu on `F8` | ScriptHookV |
| [Persistent Bodyguard](https://github.com/affifuddin-hazam/persistent-bodyguard) | affifuddin-hazam | the zip's `mods/` into `mods\`; menu on `F3` | ViceHook 0.10+ |
| [Real Car Logos](https://github.com/robin00795/gta6-real-car-logos) | robin00795 | unpacks to `LeonidaTrainer-mods\RealCarLogos` and opens it: run its `Installer.bat` there (it rebuilds patches from your game, ~3 GB free) | — |
| [Simple GangWar](https://github.com/David-Lor/GTAV-SimpleGangWar) | David-Lor | the `.cs` script and its `.ini` into `scripts\`; menu on `B` | ScriptHookVDotNet |
| [Packfile Limit Adjuster](https://github.com/Chiheb-Bacha/PackfileLimitAdjusterEnhanced) | Chiheb-Bacha | the adjuster and its `.ini` next to the game exe | — |
| [No Boundary Limits](https://github.com/Chiheb-Bacha/NoBoundaryLimitsEnhanced) | Chiheb-Bacha | the `.asi` next to the game exe | — |

**A mod says what it needs.** While a dependency is missing, its row reads `needs ScriptHookV` (or
ViceHook, or ScriptHookVDotNet) and its Install button refuses rather than writing a mod that cannot
load; the page shows one banner per missing dependency, with a button that installs ViceHook from its
own release or opens the page where the other two are published. Whatever a mod would replace next
to the game exe is copied to `<name>.bak` first, the same courtesy the trainer gets.

A **Refresh** button re-asks GitHub, and each row shows the version and size of the release it found
together with where it will land. Adding a mod is one entry in the `MODS` table in
`installer/src/main.rs` (name, author, repo, the asset name pattern, where it goes, what it needs).

### Zip + manual setup

`LeonidaTrainer-v<version>-win64.zip` holds `LeonidaTrainer.asi` and the license files.

#### Standard ASI setup

1. Put [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (x64) in the game's root folder, named `dinput8.dll`, `winmm.dll` or `version.dll`.
2. Put `LeonidaTrainer.asi` in the root folder, `plugins/` or `scripts/`.
3. Start the game and press `F7`.

#### VISE setup

1. Install VISE.
2. Put `LeonidaTrainer.asi` in `plugins/`, or install it with your mod manager.
3. Start the game and press `F7`.

`LeonidaTrainer.ini` and `LeonidaTrainerWaypoints.ini` live in `%LOCALAPPDATA%\Leonida Trainer\` (nothing is written to the game folder). Existing copies beside `LeonidaTrainer.asi` are copied there once on first run and otherwise only read. `LeonidaTrainer.ini` is hot-reloaded.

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

- **No menu:** check that your loader actually loads `LeonidaTrainer.asi` (it writes `%LOCALAPPDATA%\Leonida Trainer\LeonidaTrainer.ini` once the game window is up).
- **`0x887A0005` (`DXGI_ERROR_DEVICE_REMOVED`):** the overlay releases its D3D12 resources and re-initializes when the game recreates its swap chain.

### If the setup does not open

The setup logs every start and every failure to `%LOCALAPPDATA%\Leonida Trainer\setup.log` — that file
is the first place to look, and the **Setup log** button on the last page opens it.

- **SmartScreen / antivirus:** the setup is not code-signed, so Windows may ask first ("More info" →
  "Run anyway") or quarantine it. Every release also publishes `SHA256SUMS.txt` so you can check that
  the file you downloaded is the one that was built.
- **"The setup could not open its window":** the message box names the reason. It needs an OpenGL 3
  context; a very old driver or a remote/RDP session without one is the usual cause.
- **A page shows "The setup hit an error":** the window stays open, the page is skipped and the panic
  text is in `setup.log` — nothing was half-written to the game folder by that frame.
- **Built without the Visual C++ runtime:** the release setup is statically linked (`.cargo/config.toml`
  sets `+crt-static`), so it runs on a fresh Windows that has never had the redistributable — which
  matters, because installing that runtime is one of its jobs.
- **Linux / Steam Deck through Wine:** the folder and link buttons fall back to `xdg-open`/`open` when
  the Windows shells are not there.

## Building from source

Requires Windows, Visual Studio 2022 or newer with the C++ workload, and CMake 3.20+. Only `Release | x64` is supported; it builds with `/W4` and warnings as errors.

```powershell
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\package_release.ps1
```

The plugin is `build/Release/LeonidaTrainer.asi`; the release zip lands in `dist/`.

The setup app is a Rust crate under [`installer/`](installer). With the plugin built, stage the
offline payload and build it:

```powershell
Copy-Item build/Release/LeonidaTrainer.asi installer/assets/ -Force
"1.1.0" | Set-Content installer/assets/payload_version.txt
cargo build --release --manifest-path installer/Cargo.toml
.\package_release.ps1 -SetupExe installer/target/release/leonida-trainer-setup.exe
```

The artwork (banner, logo, icon) is regenerated with `python tools/make_assets.py` (Pillow) — pass
`--name` / `--subtitle` to restyle it. The setup layout previews in `docs/images/` come from
`python tools/preview_setup.py`, which mirrors the egui geometry in `installer/src/main.rs` and warns
about overlapping or clipped text. Design notes are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md),
and the continuous build runs in [.github/workflows/build.yml](.github/workflows/build.yml).

## Releases

Every change ships. A `v*` tag creates a versioned release with the zip, the setup exe and
`SHA256SUMS.txt`; every push to `main` also refreshes the rolling [`latest-build`](https://github.com/Manixpcshot/Leonida-Trainer/releases/tag/latest-build)
prerelease, so the newest build is always downloadable.

## Credits & licenses

- **Leonida Trainer** — rebrand and release packaging: [Manixpcshot](https://github.com/Manixpcshot).
- **VImenu**, the project this build is derived from: [PEVsufferer/VImenu](https://github.com/PEVsufferer/VImenu), GPL-3.0-or-later. Same license here, and the rewritten sources stay available in this repository, as GPL-3.0 requires.
- Native bridge (native discovery, invoker, fault guard, script-thread hook, SDK headers), plus the super-jump, vehicle-spawn, weapon-grant, paint-preset and cash routines: derived from **[letilav0/VISE](https://github.com/letilav0/VISE)** (MIT).
- Teleport streaming and ground-snap design: derived from **[CaullenOmdahl/vi-spectator-cam](https://github.com/CaullenOmdahl/vi-spectator-cam)** (MIT).
- Overlay UI: **[ocornut/imgui](https://github.com/ocornut/imgui)** (MIT); hooking: **[TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook)** (BSD-2-Clause).

Full MIT texts: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
