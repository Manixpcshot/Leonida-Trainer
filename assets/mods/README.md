# Mod pictures

Original artwork drawn for this project (no third-party logos, screenshots or game assets): one
256×256 tile per entry of `MODS` in `installer/src/main.rs`, in the same order.

- `grandtheftmenu.png` — a menu panel with toggles
- `leonida-map-tracker.png` — a map pin on a street grid
- `real-car-logos.png` — a car silhouette with badge shapes
- `persistent-bodyguard.png` — a shield with a bodyguard

They are embedded in the setup with `include_bytes!`, so the mods step looks the same offline. To
replace one, keep the size (256×256) and the file name.
