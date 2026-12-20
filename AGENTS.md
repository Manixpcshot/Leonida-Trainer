# Leonida Trainer — Project Rules

## Build & Verification (Run Before Finishing Any Task)
- Configure & build Release x64: `cmake -B build -A x64 && cmake --build build --config Release`
- Run unit tests: `ctest --test-dir build -C Release --output-on-failure`
- Compiler flags: `/W4 /WX` (zero warnings allowed).
- Binary & source cleanliness: zero occurrences of proprietary game/emulator names, personal user paths, or copyrighted assets in source files, comments, or compiled binaries (`LeonidaTrainer.asi`).

## Licensing
- GPL-3.0-or-later, inherited from VImenu. Keep `LICENSE`, the upstream copyright notices and `THIRD_PARTY_NOTICES.md` intact, and mark modified files/behaviour as modified. Never relicense the project or strip attribution.

## Architecture & Scope
- `Leonida Trainer` is an offline, single-player DirectX 12 sandbox & debug overlay, derived from [VImenu](https://github.com/PEVsufferer/VImenu) (GPL-3.0-or-later), which itself grew out of `ViceCam`.
- Preserve the chain-safe `scrThread_interp` inline hook (`inline_hook.cpp`, `rage_runtime.cpp`) so `LeonidaTrainer.asi` coexists with external `VISE` and other overlay mods without load-order collisions.
- Preserve `ResetForDeviceLost` (`dxgi_hook.cpp`) to cleanly release D3D12/DXGI `ComPtr`s and recapture the Direct command queue on `DXGI_ERROR_DEVICE_REMOVED` (`0x887A0005`).
- All features are strictly local/single-player (no networking, no multiplayer hooks).

## UI & Feature Structure
- Hotkey: `F7` (ignored while `Alt` is held; or `RB + X` / `R1 + Square` on XInput) toggles the overlay; support both mouse and keyboard/XInput navigation.
- Back: `Esc`, `Backspace`, `Numpad 0` (or `B`) go back one page and close the menu at the top level. While the menu is open the game never sees `Esc`, including the press that closes it (held back until released); with the menu closed `Esc` belongs to the game.
- Organize into 6 tabs:
  1. **Player:** Invincibility toggle, clear/lock wanted level, super jump, sprint multiplier, heal & refill armor.
  2. **Vehicle:** Spawn vehicle by model name, repair/wash, vehicle invincibility, torque/speed multiplier, primary/secondary color presets.
  3. **Weapons:** Remove all weapons, infinite ammo / no reload toggles.
  4. **World:** Weather selector, time-of-day slider + freeze clock toggle.
  5. **Teleport:** Teleport to active waypoint + saved coordinates persisted to `LeonidaTrainerWaypoints.ini`.
  6. **Settings:** Live key rebinding, controller combo, theme/layout, startup defaults; persisted to `LeonidaTrainer.ini`.
