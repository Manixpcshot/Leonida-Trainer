# Changelog

All notable changes to Leonida Trainer. Entries below **1.0.0 (upstream 1.2.1)** describe the
history of the VImenu project this build is derived from and are kept for reference.

## [1.6.0] - 2026-12-25

More mods, and a setup that says what it means.

### Added
- **Four more community mods**, all from their authors' own GitHub releases: Menyoo (F8, needs
  ScriptHookV), Simple GangWar (B, needs ScriptHookVDotNet), Packfile Limit Adjuster and No Boundary
  Limits. The Mods page now carries eight, each with its own thumbnail.
- **Dependencies are checked, not assumed.** A mod row says `needs ScriptHookV` (or ViceHook, or
  ScriptHookVDotNet) while that dependency is missing, and its Install button refuses rather than
  writing a mod that cannot load. The page shows one banner per missing dependency, with a button
  that installs ViceHook or opens the page for the other two.
- **Where a mod lands now differs**, because the mods do: next to the game exe (`.asi` + its files,
  with any file it replaces copied to `.bak` first), into `mods\`, or into `scripts\` for the
  ScriptHookVDotNet scripts. A zip that wraps everything in one folder has that folder removed.
- Setup names the game exe it found, copies the folder path with one button, and its notice can be
  dismissed.

### Fixed
- **Texts that only made sense to the person who wrote them.** Every "step 1" is now "under Setup",
  tooltips no longer say "browse on step 1", the mods page says `mods folder:` instead of a bare
  path, the mod note is the description rather than a version only, and the installed chip carries
  the version and size.
- A row's title and note are trimmed with an ellipsis when a chip or a button sits at the right
  edge, instead of running underneath it.
- The Play page checks the game exe and the mods count in the same grid as the trainer, loader,
  runtime and ViceHook, so a folder without an exe is visible before Play is pressed.

The trainer's own code is unchanged: 1.6.0 is the setup, and the `.asi` version string simply
follows it.

## [1.5.2] - 2026-12-25

The setup is now a launcher rather than a wizard.

### Changed
- **A shell, not a form.** The window is a section panel down the left (Play · Setup · Runtimes ·
  Trainer · Mods · Console), a page column with one big title, a status strip and a bottom bar that
  carries the one action the page is about. The app bar is gone; the wordmark, the build number and
  the update check moved into a version card at the floor of the panel.
- **Play is the home page.** It reads the install from the disk (trainer, loader, runtime, ViceHook)
  and its button starts the launcher exe found in the folder. The window opens on it when a trainer
  is already installed, and on Setup when there is nothing yet.
- **One accent.** Near-black surfaces, a single orange for the main action and the active section,
  pink for the notice that says what is missing, green for ready. Primary buttons are flat orange
  instead of the pink-to-gold ramp, and the horizon artwork is gone — a launcher is a dark room with
  one warm lamp in it, not a poster.
- **Sections are cards of rows**: a 32 px tile (number, tick, bang, cross or the mod's art), a title,
  a note, one action at the right edge, a hairline between. The Runtimes badge in the panel counts
  what is still missing.
- **The log is a page.** `Console` shows the same lines as `setup.log` with a dot per line (green for
  done, amber for a warning) and the two folder shortcuts; `F1` still opens it.
- Community cards (GitHub, releases) at the floor of the panel next to the version card.
- `tools/preview_setup.py` renders the six screens of the new shell; `docs/images` follows.

## [1.5.1] - 2026-12-25

A design pass on the new launcher, and two small fixes in the overlay.

### Changed
- **Every page is tagged.** A step tag above the title ("01 · GAME FOLDER") carries the step's own
  accent — pink, amber, mint, violet, green — so the page, its sidebar row and its dot are the same
  colour. The Finish page glows: three quiet rings around the tick, the same halo the overlay puts
  around a selected row.
- **The horizon moved in.** The background now paints the overlay's own artwork: rays into a
  vanishing point and rungs that tighten towards it, fading out before they reach the cards.
- **Eyebrows are letter-spaced** ("G A M E  F O L D E R"), drawn glyph by glyph because egui has no
  tracking on a text run. The previews and the window now agree on it.
- **Buttons fade instead of snapping** (90 ms) when the pointer crosses them, and toasts slide in
  from the right with a 3 px spine in the colour of the news — a tick for done, `!` for a failure.
- **Dropping a folder is now visible while you do it:** a dashed frame and a two-line hint cover the
  window as soon as a drag is over it, and step 1 says the window takes drops.
- The mods page counts what is installed ("1 of 4 installed") next to Refresh.

### Fixed
- **`std::clamp(v, 0, rowCount - 1)` in the overlay's mouse-wheel branch** was only safe because a
  hovered row implies at least one row. An empty page would have made that clamp undefined; the
  count is checked now.
- Removed `kColRow`, a colour constant nothing in the menu painted any more.

## [1.5.0] - 2026-12-25

The setup is rebuilt from scratch. Same jobs, new window: an app bar, a sidebar of steps, one page
per step, and a state behind every control.

### Changed
- **The whole launcher window.** It opens at 1180×760 with an app bar (wordmark, setup version, log,
  GitHub), a sidebar listing the five steps with a state dot each (done / partly / current / to do)
  and a readiness card counting the three checks, one page in the middle, and a footer with the
  status line, the navigation buttons and a progress line across the window.
- **Everything visible is drawn from one palette** (`look` in `installer/src/main.rs`): a pink-to-gold
  gradient primary button, ghost and quiet buttons, status pills, tick and `!` marks, key caps and the
  progress bar. Buttons carry a real disabled state instead of a greyed-out copy of the enabled one.
- **Pages say more and ask less.** Step 1 reads the folder back (loader, launcher family, where
  `mods\` goes), step 2 gives each prerequisite its own button and a "2 of 3 ready" count, step 3
  shows what is on disk (version, size, path) next to the two ways to install, step 5 lists what was
  read from the disk just now with a tick or a warning per line.
- Toasts confirm what just happened; **F1** opens the log, which now has its own buttons for the log
  file and the data folder. `Ctrl+1` … `Ctrl+5` jump between steps.

### Added
- **Auto-detect.** A bounded search (seven roots, three levels, a few hundred folders) of the places
  a launcher is ever unpacked to, scored by loader + exe + launcher-shaped name. The setup also runs
  it once when there is no remembered folder, so step 1 is usually already filled in.
- **Drag & drop.** Dropping a folder on the window sets it, like `Browse…` would.
- **Busy guard.** While a download, a prerequisite run or a self-update is in flight, every install
  button is disabled, so a double click cannot start the same job twice.

### Fixed
- **The Visual C++ runtime used to be installed at startup.** Opening the window could download and
  run the Microsoft redistributable before the first click, which is not something a setup should do
  on its own. It is only *checked* now; installing it is a button on step 2.
- **A missing loader was reported green.** Step 1 printed the "No ASI loader in this folder yet"
  warning with the same dot the ready state used.
- **The footer could not tell a failure from a status line** by matching words in the string. The dot
  follows the real state now: idle, busy or failed.
- Any step is reachable once a folder is known; before, the settings page could only be opened by
  walking there.

## [1.4.1] - 2026-12-20

The setup gets a composition pass and, more importantly, stops being able to fail without saying why.

### Fixed
- **The setup needed the runtime it installs.** The release exe linked the Visual C++ runtime
  dynamically, so on a Windows that had never had the redistributable it could not start — while
  installing that redistributable is one of its own jobs. `.cargo/config.toml` now builds it with
  `+crt-static`, so the exe is self-contained.
- **A failure before the first frame was silent.** The setup is a windowless-subsystem app: if the
  window could not open (no OpenGL 3 context, for example) it exited with nothing on screen. It now
  writes the reason to `setup.log` and shows a message box with that path.
- **A panic closed the window.** Release builds aborted; a panic in any page now leaves the window
  open with an error panel, the panic text inline, and buttons for the log and the data folder.
- The folder / Settings / mods / link buttons only knew `explorer` and `cmd start`, which are not there
  under Wine. They now fall back to `xdg-open` and `open`.

### Changed
- **One axis for the whole window.** Header, step bar, page and footer share a centred 920 px column,
  so nothing hugs the left edge on a wide window. The window opens at 1010×700, centred on the
  monitor, with a 780×560 minimum.
- **Step bar shows progress:** a thin line under the pills fills as the wizard advances.
- **Last page is a check, not a paragraph.** It lists the trainer file (version and size, re-read from
  disk), the ASI loader, the runtime, ViceHook and the mod count, so "is it actually installed?" is
  answered on screen. A **Setup log** button was added next to the folder buttons.
- Short pages sit towards the middle of the window instead of clinging to the top.
- The folder page gained a "Where to look" card for the empty state (which folder a Vodka, Vise or
  plain-ASI install lives in).

## [1.4.0] - 2026-12-20

Four quick actions on the landing page, no label ever under a value, and a setup that is five small
pages instead of four crowded ones.

### Added
- **Quick actions on the main menu.** Heal & Armour, Repair Vehicle, Clear Wanted and Warp to
  Waypoint sit under the toggles, so the four commands people open another page for are one keypress
  away. They are also searchable (**F3**), and a quick action never shows up twice with the page row
  it duplicates.
- **Setup step 2 · Checks.** The prerequisites moved out of the folder page into their own page: ASI
  loader, Visual C++ runtime and ViceHook in one aligned table, each with its own **Install** button,
  a **Install what is missing** run and a "2 of 3 ready" count. A short card says which launchers the
  trainer supports, so nobody has to guess whether their launcher is covered.
- Setup page 1 now answers one question only (**Where is your game?**): folder, loader status,
  detected launcher family, and a "what happens next" list of the remaining steps.

### Fixed
- **Row labels could run under the right-hand value.** Every label is now measured against what is
  left of the row and ellipsized, not only the names typed by the user, so a long "Bodyguard Weapon"
  or a pending feature label can no longer collide with a stepper value at small scales.
- A stepper value is capped at a little over half the row before it is ellipsized, so a long screen
  filter name cannot squeeze the label out of the row either.
- `menu_scale` in the INI clamped to 0.75–1.75 while the Settings row clamps to 0.80–1.50, so a
  hand-edited file could push the overlay outside the layout range the previews cover. Both use
  `kScaleMin`/`kScaleMax` now.

### Changed
- The wizard is five steps — Folder, Checks, Trainer, Mods, Done — one decision per page, with the
  step bar, the previews and the footer buttons following along. Skipping a page still works.

## [1.3.0] - 2026-12-20

Build profiles, a probe report, and a launcher that is named out loud.

The trainer used to be welded to one game build and one launcher. A build is now described by data,
a build it does not know writes a report that says why, and both the trainer and the setup say which
launcher they found.

### Added
- **Build profiles.** `profiles\*.profile` (next to `LeonidaTrainer.asi`, or in
  `%LOCALAPPDATA%\Leonida Trainer\profiles`) describe a game build: `image_size`, `coff_timestamp`,
  `script_tick_rva`, an optional `prologue`, and `engine_routines`. The trainer attaches to whichever
  profile matches the running image, so a new build is a text file, not a new release. The validated
  build ships as the built-in profile.
- **Probe report.** `probe.txt` in the data folder lists the runtime, the launcher, the profile that
  matched, every profile that failed to parse and why, every game-sized image in the process (size +
  timestamp) and a ready-to-fill profile template. The trainer writes it by itself when attaching
  fails and from **Settings → Write Probe Report**; the setup has a **Probe report** button.
- **Launcher detection.** VISE, Vodka, MiniXS, Larp or a plain ASI loader, detected from the loaded
  modules and the game folder — shown in Settings (**Launcher**), kept in the probe report, and shown
  on step 1 of the setup.
- Settings shows **Game Build** and **Engine Routines** rows.

### Changed
- Attaching goes through the matched profile instead of compiled-in constants, including the script
  hook's prologue and patch length (which is what makes other builds possible at all).
- The engine routines in `game_memory.cpp` (spawner, weapons, cash, paint) refuse to run unless the
  matched profile says `engine_routines = 1`. On any other build the offsets would be executable but
  wrong, so they are off instead of guessing.
- `RuntimeStatus` carries the profile name and whether engine routines are allowed.

### Tests
- The profile parser (keys, hex, comments, prologue, every rejection reason), the file-format
  round trip, profile matching, and launcher detection across all five families.

## [1.2.5] - 2026-12-20

Typography: the setup now uses Inter for every word it prints.

### Changed
- **Inter instead of the thin default face.** Body text is Inter Regular (15 px), buttons and value
  labels Inter Medium, headings and card titles Inter SemiBold (21 px) — three real weights, so the
  hierarchy is visible instead of everything looking the same weight.
- Small print is 12.5 px instead of 12, monospace 13 px.
- The brand face stays where it belongs: in the banner and logo images, not in the UI text.
- Inter is embedded subset to Latin + the symbols the setup prints (`● — · … ← →`), so nothing falls
  back to a different-looking font mid-sentence.

## [1.2.4] - 2026-12-20

Readability, own pictures for the mods, and prerequisite installs that work on the first click.

### Changed
- **New palette.** Buttons are solid slate with light text, primary actions are a solid blue with
  white text, the amber "update setup" button gets near-black text. Nothing is white-on-white any
  more; body text is a step brighter and a step larger (15 px).
- **Brand font for headings** (Audiowide, the same one the banner uses), body text stays on a
  readable UI font.
- **Solid window background.** The window clears to a dark colour instead of leaving the frame for
  the gradient alone, which could show up white on some drivers/themes.
- **The mods have their own pictures now**, drawn for this project and bundled in the setup
  (`assets/mods/`), so the mods step looks the same with no internet. The GitHub lookup stays for
  the version and size only.

### Added
- **"Install what is missing"** on step 1: installs the ASI loader, the Visual C++ runtime and
  ViceHook in one run, with a progress line and a summary of what happened.
- A "2 of 3 ready" count next to it.
- If the picked folder has no `.exe` but one subfolder does (`bin\`, or a launcher folder), the
  setup points at it and offers a "Use …" button instead of just warning.

### Fixed
- **First-click prerequisite failures.** Every install now re-reads the folder from disk before it
  starts, so a stale folder state can no longer make the first click do nothing and the second one
  work.
- The Visual C++ runtime used to be reported as missing right after it was installed (its files
  register while the installer closes). The check now waits for them, up to 20 s.
- A failed write now says it needs administrator rights instead of only printing the path.
- Pressing "Install ViceHook" with no folder polled nothing and said nothing; it now explains.

## [1.2.3] - 2026-12-20

Mod pictures, a tidier mods page and another bug pass.

### Added
- **Thumbnails for every mod.** Each row shows the repository's card image (falling back to the
  author's avatar, and to the mod's initials on a coloured tile when there is no network). Pictures
  are fetched once, cropped to a 96 px square and cached in `%LOCALAPPDATA%\Leonida Trainer`.
- **Refresh** button on the mods page: re-asks GitHub for every mod and refetches missing pictures.
- The trainer step looks the newest release up by itself the first time you open it, so "Download"
  is a single click.

### Changed
- Mods are one tidy row each: 52 px thumbnail, name · author · version/size, state line, action on
  the right. The page also reports the `mods` folder it writes into.

### Fixed
- A finished mod install left the progress bar (and its job label) on the trainer step forever.
- A failed self-update only showed up in a tooltip; it now also sets the status line.
- ViceHook is detected in `plugins\` too, for VISE installs.
- `setup.log` no longer grows without limit (it is rotated at 256 kB).
- The folder typed by hand is remembered too, not only one picked with Browse.

## [1.2.2] - 2026-12-20

The setup is a four-step wizard with a glass theme.

### Changed
- **Staged flow instead of one long page.** Step bar at the top (Folder · Trainer · Mods · Done)
  with back/next in the footer, so each screen asks for one thing:
  1. the Vodka folder, plus a table of what the PC already has (ASI loader, Visual C++, ViceHook)
     with a fix button only where something is missing;
  2. the trainer: two side-by-side panels, *Offline* (bundled build) and *Online* (newest release),
     and a line that says which trainer version is already in the folder;
  3. the community mods, one glass row each with version, state and Install;
  4. what to do in game, with shortcuts to the game, settings and mods folders.
- **Glass theme:** translucent panels and buttons with hairline borders over a navy-to-black
  gradient with two soft glows, one accent colour, hover/active states on every control. Buttons
  are stock egui widgets with a glass `Visuals`, so the layout engine still owns sizing and text.
- Steps you already passed can be reopened from the step bar; "next" stays disabled until a folder
  is chosen.
- The log is a toggle in the top bar instead of a permanent block.

## [1.2.1] - 2026-12-20

The setup was rebuilt from scratch as one plain page, and the features got an audit.

### Changed
- **Simple layout.** One scrollable page with plain egui widgets instead of the painted cards and
  tab bar: *1 Game folder*, *2 Trainer*, *3 Community mods*, *4 After installing*. egui now owns the
  layout, so text cannot overlap, run under a button, or be clipped at any window size, and the
  window works down to 560 × 460.
- Default egui fonts and widgets (no bundled display font, no background image), one accent colour
  and plain labels — readable instead of decorated.
- The window remembers the last folder and keeps `setup.log` in `%LOCALAPPDATA%\Leonida Trainer\`.

### Added
- **Install ViceHook** button in the mods section: two of the four mods need it, so the setup now
  fetches `0x000NULL/vicehook` and writes `mods\ViceHook.dll` + `mods\ViceMenu.asi` itself.
- `Retry` per mod, and a "try the mod checks again" action when GitHub was unreachable.

### Fixed
- **Duplicate button ids:** every button was keyed on its label, so the four `INSTALL` buttons in
  the mods tab shared one id (clicks and hover could land on the wrong one, and egui logged
  duplicate ids). Buttons are now ordinary widgets with unique ids.
- Archive handling: a `mods/` or `payload/` folder anywhere in the zip is found (not only at the
  root), paths are rejected if they are absolute or contain `..`, and an entry named exactly like
  the folder no longer panics.
- A mod releasing without a `mods/` folder falls back to unpacking the archive root instead of
  failing with "the archive has no mods/ folder inside".
- Prerelease and draft releases are skipped when looking for the newest trainer or setup, so the
  rolling `latest-build` prerelease can no longer be picked.
- Downloading the Visual C++ runtime no longer blocks the window, and a failed automatic install now
  has a working manual button.
- Self-update: the downloaded file is checked to be a real program before the swap starts, the swap
  retries for a minute instead of guessing two seconds, and a read-only folder gives a clear message.
- A crash or panic now writes to `setup.log` instead of leaving a window that silently closes.

## [1.2.0] - 2026-12-20

Setup: self-update, a community mods tab, and a typography pass.

### Added
- **Launcher self-update:** the setup checks this project's releases on start; when a newer
  `LeonidaTrainer-Setup` exists an **UPDATE** button appears in the tab bar. It downloads the new
  exe next to the old one, swaps it after the app exits and restarts it.
- **Mods tab** with four ready-to-install community mods, downloaded from their own GitHub
  releases and unpacked the way each one documents:
  - **GrandTheftMenu** (APOTHEKKER) — `payload/` → `mods/` (`GTM_Host.dll`, `GTM\plugins\GTM_PC.asi`), `F5` in game.
  - **Leonida Map Tracker** (Dimouch-Mod) — `mods/` → `mods/`, needs ViceHook 0.10+ or VISE, `N` menu.
  - **Real Car Logos** (robin00795) — unpacks and opens the folder for its own `Installer.bat`
    (it builds patches from your game files, ~3 GB free).
  - **Persistent Bodyguard** (affifuddin-hazam) — `mods/` → `mods/`, needs ViceHook 0.10+, `F3` menu.
- ViceHook presence row on the install tab, so the two mods that need it can be checked at a glance.
- Tab bar (INSTALL / MODS) and a footer/status line that never collides with the credit.

### Changed
- Typography pass on every setup screen: single-line text is centred in its row instead of being
  top-aligned, sizes went up (body 15, mono 12.5-13, titles 15-26), spacing follows one rhythm, and
  right-hand values are right-aligned, so labels, chips and buttons line up.

## [1.1.1] - 2026-12-20

Setup UI pass: nothing overlaps and the screens read top to bottom.

### Fixed
- Long paths, two-line hints and the log could run into the buttons; every screen now uses a
  measured flow (galley heights and wrap widths), buttons auto-shrink their label and sit on the
  card's bottom edge, and the hint text is trimmed to the room left above them.
- Footer status line shrinks instead of colliding with the credit line.

### Changed
- Tidier cards: glass field with a vertically centred input and hint, status rows with coloured
  dots for the ASI loader and the VC++ runtime, version chips on the card titles, a dedicated
  **After install** card with the three next steps and **Open folder**.
- Larger default window (1120x780) with a safe layout at the minimum size.
- Banner tagline no longer pins a version string.

## [1.1.0] - 2026-12-20

The project is now **Leonida Trainer**: new name, new artwork, a Rust setup and a glass overlay.

### Changed
- Renamed everywhere to **Leonida Trainer**: plugin `LeonidaTrainer.asi`, settings in
  `%LOCALAPPDATA%\Leonida Trainer\` (`LeonidaTrainer.ini`, `LeonidaTrainerWaypoints.ini`),
  CMake targets, CI artifacts and the release assets.
- New banner, logo and app icon for the new name (regenerate with `python tools/make_assets.py`).
- The release workflow now publishes on **every** change: `v*` tags create versioned releases and
  every push to `main` refreshes the rolling `latest-build` prerelease.

### Added
- **`installer/` — Rust setup** (`LeonidaTrainer-Setup.exe`): asks for the Vodka launcher folder
  first, checks and installs the Visual C++ runtime online when it is missing, then installs the
  trainer either **offline** (the build baked into the exe) or **online** (newest GitHub release
  zip). Optional one-click Ultimate ASI Loader install when the folder has no loader.
- **Glass overlay design**: the synthwave backdrop (sun glow, perspective grid, vignette) is drawn
  behind the menu, rows are translucent rounded glass cards with a magenta selection glow, and the
  panel, footer and pills use the same smoked-glass treatment. Toggle with **Neon Backdrop**.
- `backdrop` ini key for the backdrop toggle.

## [1.0.0] - 2026-12-20

First Leonida Trainer release. A renamed, rebranded build of VImenu 1.2.1 with the design and
features unchanged.

### Changed
- Product renamed to **Leonida Trainer**: plugin is now `LeonidaTrainer.asi`, settings live in
  `%LOCALAPPDATA%\Leonida Trainer\` as `LeonidaTrainer.ini` and `LeonidaTrainerWaypoints.ini`.
- New synthwave banner and icon; the in-game overlay header still draws the same neon
  sunset, palm silhouettes and skyline, with the new name.
- Build, packaging and CI renamed to `Leonida Trainer` (`LeonidaTrainer-v<version>-win64.zip`); the
  version series restarts at `1.0.0`.
- Theme preset `Vice Sunset` renamed to `Sunset Drive`.
- PE identity section (`.ltinfo`) and the VISE plugin info now report Leonida Trainer /
  Manixpcshot, and credit the upstream project.

### Kept
- GPL-3.0-or-later license, upstream copyright notices and the MIT third-party notices.
- Every gameplay feature, the VISE / Standalone ASI runtimes and the `/W4 /WX` self-tests
  (`leonidatrainer_tests`, including the proprietary-name scan).

## Upstream history

## [1.2.1] - 2026-12-13

### Fixed
- Installing and restoring the shared script-tick hook now holds the `Local\Leonida Trainer_ScriptHook_Lock` mutex (bounded wait), so Leonida Trainer, ViceCam and ViceDrive never patch the hook at the same time, whatever order they load in.

## [1.2.0-rc.2] - 2026-12-12

> **Release candidate: unit-tested only, not yet verified in-game.** It builds cleanly and passes the self-tests, but neither this candidate nor 1.2.0-rc.1 below has been tried in a running game yet. Use v1.1.0 if you need a known-good build.

Everything in 1.2.0-rc.1 below, plus:

### Added
- **Drop Collectibles on Player** on the Collectibles page: one row per collectible category (Trading Cards, Flamingos, Watches, Underwater Items, Buried Treasure, Books & Magazines) and **Drop All Collectibles on Me**. Quick-Search (`F3` / `Y`) finds them. Until the collectibles' pickup models are in the VISE headers they are `[Pending VISE Opcode]` rows: selecting one writes a `Leonida Trainer pending: ...` line to the host log and sends nothing to the game.

## [1.2.0-rc.1] - 2026-12-12

> **Release candidate: unit-tested only, not yet verified in-game.** Every change below builds cleanly and passes the self-tests, but none of it has been tried in a running game yet. Expect bugs, especially in vehicle seating, Switch Protagonist and Bodyguards. Use v1.1.0 if you need a known-good build.

### Changed
- **`Esc` is a Back key inside the menu** (with `Backspace` and `Numpad 0`): one page up, then close. While the menu is open the game never sees it, including the press that closes the menu; with the menu closed it opens the pause menu as before. `Esc` also cancels key capture.
- Cash presets first go through the game's inventory transaction queue and check the balance the game's scripts read; the direct wallet write is only the fallback.
- Spawn, seating, cash, teleport, paint and weapon removal each write one-line evidence logs (`Leonida Trainer ...`) to the host log.

### Added
- **Quick-Search** (`F3` / `Y`): a fuzzy filter over every menu row plus all catalog vehicles, weapons, landmarks and saved locations. Results keep their actions.
- **Anti-crash sanitizer**: model names are checked (letters, digits, `_`, 1-63 characters) before anything is hashed. Leonida Trainer keeps at most 8 spawned vehicles and deletes the oldest, two deletions per tick. A vehicle created after its spawn timed out is found and deleted. **Reset Stuck State** cancels everything pending and frees the player, and a 40 s watchdog resets pending work that never finishes.
- **Bookmark Map Waypoint** saves the map marker as a location. Waypoint teleports probe the ground from 1,000 m down in more steps.
- **Force Unlock**, **Hotwire**, **Strip GPS Trackers** (Standard / Advanced) and an **Auto Unlock & Hotwire** toggle on the Vehicle page.
- **Wardrobe & Swap** page: Switch Protagonist (`_CHANGE_PLAYER_TO_PED`, only when the game reports the partner ready), loaded outfit presets (read-only scan, then `_SET_PRESET_OUTFIT_FOR_PED`, pick or random) and Clean Outfit.
- **Bodyguards** page: recruit the nearest pedestrian (ped-pool scan, at most 6) into the player's group and relationship group, with combat attributes, a chosen weapon and five formations. Also Police Ignore Me, Everyone Ignores Me, and Dismiss All, which lets bodyguards go instead of deleting them.
- **Story Cheats** page: screen filters (timecycle modifiers), explosive and fire ammo, Ghost Town, Chaos Traffic and Lightning Strike. A unit test keeps the native that marks the save as cheated out of the sources.
- Rows marked `[Pending VISE Opcode]` are safe no-ops that only log. They cover features whose opcodes or data are not in the VISE headers yet: animal and pedestrian ped swap, single clothing pieces, spawning new bodyguards, explosive melee, collectible pull and the target radar.
- Provenance: the DLL's version resource names PEVsufferer, the repository and GPL-3.0, and a read-only `.ltinfo` PE section holds the project, version, author, repository and license. The host log and the debugger output print the credit line at load.
- The footer always shows `Leonida Trainer by PEVsufferer - https://github.com/PEVsufferer/Leonida Trainer`. **Show Footer Key Hints** now hides only the key legend.
- **Car Flight** on the Vehicle page with Normal, Fast and Supersonic speeds: W / S or left stick thrust, A / D turn, Num 8 / Num 5 or right stick pitch, Space / RT up, Shift / LT down.
- **Currency / ATM** page with four fixed amounts. The balance before and after is shown and logged.

### Fixed
- Vehicles spawn ahead of where the player is when the model has loaded, not where they were when it was requested, and snap to the ground.
- Spawn Inside seats the player directly and no longer mistakes walking up to the vehicle for sitting in it. The replaced vehicle is removed even when seating fails.
- Teleports land on the highest ground or the water surface, and wait for terrain to stream in instead of dropping the player into it.
- Paint presets replace the paint already on the vehicle, no longer overwrite the primary colour with the secondary one, and work on the last spawned vehicle when on foot.
- Engine power, God Mode and ammo effects no longer stay on a vehicle or character you have left, and a second teleport releases the entity the first one froze.
- Losing the graphics device or swap chain with the menu open no longer leaves game input blocked.
- The "Disabled" controller combo now survives a reload, and `nan` in `LeonidaTrainer.ini` is ignored.
- Vehicles are aimed along the engine's forward vector and moved to the aimed spot once created, so they no longer appear behind the player.
- Spawn Inside unlocks the vehicle and uses only the warp task (with `SET_PED_INTO_VEHICLE` once, late, as a last resort), which no longer cancels the warp. Two new vehicles of the same model nearby are no longer confused.
- Quick key taps in the menu are no longer lost at low frame rates, and empty controller slots are no longer probed every frame.
- Remove All Weapons removes every carry class, not only the held item.
- The paint catalog is read over several ticks instead of stalling one.
- A missed image lookup at startup is retried instead of turning off the spawner, weapons, cash and paint for the session.
- A teleport started while walking up to a vehicle moves the player, not the vehicle.
- **Weather** now switches at once (`SET_CURR_WEATHER_STATE`, no blend) as well as setting the persistent type. The new **Lock Weather** toggle freezes it and puts it back every 2 s if the game changes it.
- **Time of Day** is sent with the time-skip event the game expects. **Freeze Clock** now also sets the clock back every second if the game moves it. Weather and clock changes, with what the game reads back, are logged to `vise.log`.

## v1.1.0

### Changed
- Leonida Trainer now loads as a standard ASI plugin (Ultimate ASI Loader or similar) or as a VISE plugin. Releases ship `LeonidaTrainer-v<version>-win64.zip` with `LeonidaTrainer.asi` and the license files.
- `InitializeASI` export; hooks are installed only once Direct3D 12 and a game window are up.
- Under VISE, script ticks and natives go through the VISE host. **Settings & Bindings** shows the active runtime.
- "Start Menu Open on Inject" and "Default God Mode on Inject" are now "... on Load" (same INI keys).

### Removed
- `Leonida TrainerLauncher.exe` and process injection.

## v1.0.2

### Added
- **Anti-Gravity quick toggle** on the main overlay and Player Options page (`SET_ENTITY_HAS_GRAVITY` / `SET_VEHICLE_GRAVITY`), restoring gravity cleanly on both the player ped and current vehicle when disabled.
- **`README.md` visual showcase** with sanitized `docs/images/overlay.png` and `docs/images/launcher.png` screenshots and an opening overview.

### Changed
- **In-Game Overlay UI overhaul:** Refined the retro-synthwave sunset & palm-tree cityscape banner with rounded top corners and cyan-glowing `Leonida Trainer` cursive logo, updated the `[1/11]` index bar, `#C8209A` magenta highlight bar, `SETTINGS & BINDINGS` category, glowing green `ENABLED` / dark bordered `DISABLED` status pills, and dynamic footer key-hint bar.
- **Launcher UI overhaul (`Leonida TrainerLauncher.exe`):** Switched to the `#12131E` dark navy/charcoal palette with a cyan-to-magenta neon gradient outer border, 3-button custom title bar, synthwave `V` palm-tree emblem, bright magenta/cyan action buttons, glowing cyan pill switches, `ACTIVE PROCESSES` table with magenta-outlined `REFRESH`, `LOG OUTPUT`, and `SETTINGS` card.

## v1.0.1

### Added
- **Settings tab** (sixth category): live "Press a key..." rebinding for the menu and noclip keys, controller combo
  (`RB + X`, `LB + DPAD DOWN`, `RB + DPAD RIGHT`, disabled), theme presets (Synthwave Neon, Vice Sunset, Midnight Cyan,
  Monochrome Carbon, Custom) with RGB accent steppers, overlay scale, background opacity, visible rows, position and
  X/Y offsets, header banner and footer hint toggles, startup defaults (menu open, God Mode, spawn inside, despawn
  previous), noclip base speed and sprint cap. Save / reload / reset actions; everything persists to `LeonidaTrainer.ini`.
- **God Mode** now also locks armour, stamina, breath and the special ability bar at maximum every tick, and re-applies
  them when switching characters.
- **Launcher:** Active Processes list with `PROCESS` / `PID` / `STATE` / `WINDOW` columns, striping, selection and hover
  states, a scrollbar, a Refresh button and a SHOW ALL PROCESSES toggle (double-click a row to inject). Larger activity
  log with timestamps and `[INFO]` / `[HOOK]` / `[OK]` / `[WARN]` / `[ERR]` tags. The SETTINGS card reads
  `LeonidaTrainer.ini` live (toggle key, noclip key, controller combo, theme, auto-inject).
- Left / Right (and `Numpad 4` / `Numpad 6`) switch category on toggle and action rows; `Numpad 0` is a Back key.

### Changed
- Default menu key is now **`F8`** (was `F4`). It is ignored while `Alt` is held, so `Alt+F4` always reaches Windows.
  Existing `LeonidaTrainer.ini` files keep their current key.
- **`Esc` belongs to the game again**: it is no longer a menu Back key and is no longer swallowed, so the pause menu
  works normally. Back is `Backspace`, `Numpad 0` or controller `B`.
- **Instant Brake** is a toggle: while on and driving, forward speed is held at 0 every tick.
- **Remove All Weapons** strips everything (with a per-weapon fallback) and switches to unarmed.

### Fixed
- **Sprint Speed** is re-sent every tick together with the ped move-rate override, and reset cleanly when disabled.
- **Super Jump** holds its upward velocity for a short window after each jump instead of a single, easily overwritten,
  velocity set.
- **Weather** (and Paint Preset) rows now cycle with Left / Right instead of switching category.
- **Spawn Inside** keeps seating the player until the game reports them in the new vehicle (with a direct-seat
  fallback and a timeout); the previous vehicle is only deleted once the player is out of it.

### Removed
- **Horn Boost** and **Add All Weapons**.

## v1.0.0
- Initial release: retro-synthwave single-player sandbox overlay and launcher.
