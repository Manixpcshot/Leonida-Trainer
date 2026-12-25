# Mod pictures

Original artwork drawn for this project (no third-party logos, screenshots or game assets): one
256×256 tile per entry of `MODS` in `installer/src/main.rs`, in the same order.

- `grandtheftmenu.png` — a menu panel with toggles
- `leonida-map-tracker.png` — a map pin on a street grid
- `menyoo.png` — a menu panel with a face-off between two teams
- `persistent-bodyguard.png` — a shield with a bodyguard
- `real-car-logos.png` — a car silhouette with badge shapes
- `simple-gangwar.png` — two teams facing off, with a spark between them
- `packfile-limit-adjuster.png` — crates stacking past a raised line
- `no-boundary-limits.png` — a wall with a gap an arrow flies through

They are embedded in the setup with `include_bytes!`, so the mods page looks the same offline. To
replace one, keep the size (256×256) and the file name. `tools/make_mod_tiles.py` redraws the four
tiles it defines (Menyoo, Simple GangWar, Packfile Limit Adjuster, No Boundary Limits) with the same
recipe (`--force` overwrites them).
