#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render layout previews of the Rust setup wizard without Windows.

``installer/src/main.rs`` is an egui app: a glass top bar with the step pills, one step page in the
middle and a glass footer with Back / Next. This script walks the same pages with the same text
styles, margins and spacing, so the pictures show the real structure and proportions.

    python3 tools/preview_setup.py       # writes docs/images/setup-*.png

Glass is approximated (translucent white fills and hairlines over the gradient); it also prints a
warning when two text blocks overlap or one leaves the window. Keep this file in sync with
``main.rs``: same headings, same button labels, same order.
"""

from __future__ import annotations

import pathlib

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"

# The same faces `installer/src/main.rs` embeds: Inter regular / medium / semibold.
REGULAR = str(ROOT / "tools" / "fonts" / "Inter-Regular.ttf")
MEDIUM = str(ROOT / "tools" / "fonts" / "Inter-Medium.ttf")
SEMIBOLD = str(ROOT / "tools" / "fonts" / "Inter-SemiBold.ttf")
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

SS = 2  # render at 2x, shrink at the end

W, H = 1010, 700
TOP_GRADIENT = (28, 33, 51)
BOTTOM_GRADIENT = (11, 12, 17)
ACCENT = (96, 156, 255)
PRIMARY = (46, 98, 222)
TEAL = (120, 220, 200)
OK = (104, 214, 142)
WARN = (238, 186, 88)
ERR = (240, 118, 128)
TEXT = (240, 243, 250)
BODY = (190, 197, 212)
MUTED = (164, 172, 188)
SLATE = (40, 47, 67)

PAGE = (45.0, 150.0, 965.0, 626.0)   # the centred 920 px column of the central panel
STEP_BAR = (45.0, 82.0, 965.0, 140.0)

SIZES = {
    "heading": (21.0, True),
    "strong": (15.5, True),
    "body": (15.0, False),
    "button": (14.5, False),
    "small": (12.5, False),
    "mono": (13.0, False),
}
LINE = 1.35
SPACING = 8.0

_fonts: dict[tuple[str, int], ImageFont.FreeTypeFont] = {}


def font(kind: str, size: float | None = None) -> ImageFont.FreeTypeFont:
    size = size if size is not None else SIZES[kind][0]
    path = {
        "heading": SEMIBOLD,
        "strong": SEMIBOLD,
        "button": MEDIUM,
        "mono": MONO,
    }.get(kind, REGULAR)
    key = (path, max(1, int(round(size * SS))))
    if key not in _fonts:
        _fonts[key] = ImageFont.truetype(path, key[1])
    return _fonts[key]


def text_w(text: str, kind: str, size: float | None = None) -> float:
    return font(kind, size).getlength(text) / SS


def wrap(text: str, kind: str, max_w: float) -> list[str]:
    lines, line = [], ""
    for word in text.split(" "):
        trial = f"{line} {word}".strip()
        if not line or text_w(trial, kind) <= max_w:
            line = trial
        else:
            lines.append(line)
            line = word
    if line:
        lines.append(line)
    return lines


class Sheet:
    def __init__(self) -> None:
        self.img = Image.new("RGBA", (W * SS, H * SS), (0, 0, 0, 255))
        self.boxes: list[tuple[str, tuple[float, float, float, float]]] = []
        self._background()

    # -- painting -------------------------------------------------------
    def _layer(self):
        layer = Image.new("RGBA", (W * SS, H * SS), (0, 0, 0, 0))
        return layer, ImageDraw.Draw(layer)

    def _flush(self, layer) -> None:
        self.img = Image.alpha_composite(self.img, layer)

    def _background(self) -> None:
        layer, d = self._layer()
        bands = 60
        for band in range(bands):
            t = band / bands
            color = tuple(
                int(TOP_GRADIENT[i] + (BOTTOM_GRADIENT[i] - TOP_GRADIENT[i]) * t) for i in range(3)
            )
            y0 = H * t
            y1 = H * (t + 1 / bands) + 1
            d.rectangle((0, y0 * SS, W * SS, y1 * SS), fill=(*color, 255))
        self._flush(layer)
        # soft glows with a blurred mask
        glow = Image.new("RGBA", (W * SS, H * SS), (0, 0, 0, 0))
        gd = ImageDraw.Draw(glow)
        gd.ellipse(
            ((-160) * SS, (-220) * SS, 520 * SS, 240 * SS),
            fill=(*ACCENT, 46),
        )
        gd.ellipse(
            ((W - 380) * SS, (H - 160) * SS, (W + 240) * SS, (H + 260) * SS),
            fill=(214, 92, 150, 40),
        )
        from PIL import ImageFilter

        glow = glow.filter(ImageFilter.GaussianBlur(60 * SS))
        self._flush(glow)

    def glass(self, box, radius=14, alpha=16, border=38, accent=None, shadow=True) -> None:
        layer, d = self._layer()
        scaled = [v * SS for v in box]
        if shadow:
            d.rounded_rectangle(
                (scaled[0], scaled[1] + 4 * SS, scaled[2], scaled[3] + 6 * SS),
                radius=radius * SS,
                fill=(0, 0, 0, 55),
            )
        d.rounded_rectangle(scaled, radius=radius * SS, fill=(255, 255, 255, alpha))
        color = accent if accent else (255, 255, 255)
        width_alpha = 150 if accent else border
        d.rounded_rectangle(
            scaled, radius=radius * SS, outline=(*color, width_alpha), width=max(1, SS)
        )
        self._flush(layer)

    def tile(self, box, slug, accent) -> None:
        """The rounded mod tile: the bundled picture inset 3 px inside a tinted, outlined square."""
        art = ROOT / "assets" / "mods" / f"{slug}.png"
        layer, d = self._layer()
        scaled = [v * SS for v in box]
        d.rounded_rectangle(scaled, radius=12 * SS, fill=(*[int(c * 0.30) for c in accent], 255))
        d.rounded_rectangle(scaled, radius=12 * SS, outline=(*accent, 140), width=SS)
        self._flush(layer)
        if art.is_file():
            picture = Image.open(art).convert("RGB").resize(
                (int((box[2] - box[0] - 6) * SS), int((box[3] - box[1] - 6) * SS)), Image.LANCZOS
            )
            self.img.paste(picture, (int((box[0] + 3) * SS), int((box[1] + 3) * SS)))

    def text(self, label, x, y, kind, color, name=None, right=False, center=False) -> float:
        size = SIZES[kind][0]
        width = text_w(label, kind)
        left = x - width if right else (x - width / 2 if center else x)
        layer, d = self._layer()
        d.text((left * SS, y * SS), label, font=font(kind), fill=color, anchor="la")
        self._flush(layer)
        self.boxes.append((name or label, (left, y, left + width, y + size * 1.25)))
        return width

    def logo(self, box) -> None:
        path = ROOT / "assets" / "logo.png"
        if not path.exists():
            return
        art = Image.open(path).convert("RGBA").resize(
            (int((box[2] - box[0]) * SS), int((box[3] - box[1]) * SS)), Image.LANCZOS
        )
        self.img.alpha_composite(art, (int(box[0] * SS), int(box[1] * SS)))

    def save(self, name: str) -> None:
        OUT.mkdir(parents=True, exist_ok=True)
        path = OUT / name
        self.img.resize((W, H), Image.LANCZOS).convert("RGB").save(path)
        print(f"wrote {path.relative_to(ROOT)}  ({len(self.boxes)} text blocks)")


class Page:
    """A vertical cursor inside the central panel."""

    def __init__(self, sheet: Sheet, left: float = PAGE[0], right: float = PAGE[2],
                 top: float = PAGE[1] + 62) -> None:
        self.s = sheet
        self.left = left
        self.right = right
        self.y = top
        self.width = right - left

    def heading(self, text: str) -> None:
        self.s.text(text, self.left, self.y, "heading", TEXT)
        self.y += SIZES["heading"][0] * 1.3 + SPACING

    def body(self, text: str, color=BODY, kind="body") -> None:
        for line in wrap(text, kind, self.width):
            self.s.text(line, self.left, self.y, kind, color)
            self.y += SIZES[kind][0] * LINE
        self.y += SPACING

    def space(self, amount: float) -> None:
        self.y += amount

    def gap(self) -> None:
        self.y += SPACING


def glass_button(sheet: Sheet, x: float, y: float, label: str, accent=None, height=34.0,
                 kind="button", enabled=True):
    width = text_w(label, kind) + 30
    layer, d = sheet._layer()
    box = (x * SS, y * SS, (x + width) * SS, (y + height) * SS)
    if accent:
        base = PRIMARY if accent == ACCENT else accent
        fill = (*base, 255) if enabled else (36, 41, 54, 255)
        outline = (255, 255, 255, 150) if enabled else (255, 255, 255, 28)
    else:
        fill = (*SLATE, 255) if enabled else (36, 41, 54, 255)
        outline = (255, 255, 255, 64) if enabled else (255, 255, 255, 28)
    d.rounded_rectangle(box, radius=11 * SS, fill=fill)
    d.rounded_rectangle(box, radius=11 * SS, outline=outline, width=SS)
    sheet._flush(layer)
    ink = TEXT if enabled else MUTED
    if accent and enabled:
        ink = (16, 19, 28) if sum(base) > 450 else (255, 255, 255)
    sheet.text(label, x + 15, y + (height - SIZES[kind][0]) / 2 - 2, kind, ink, name=label)
    return width


# ---------------------------------------------------------------- chrome


def top_bar(sheet: Sheet, step: int) -> None:
    sheet.logo((20, 14, 54, 48))
    sheet.text("Leonida Trainer", 62, 12, "heading", TEXT, name="title")
    sheet.text("setup v1.4.1", 62, 41, "small", MUTED, name="setup version")
    x = 965.0
    for label, accent in (("Update setup to v1.4.1", WARN), ("GitHub", None), ("Log", None)):
        width = text_w(label, "button") + 28
        x -= width
        glass_button(sheet, x, 18, label, accent)
        x -= 8

    # step bar
    sheet.glass(STEP_BAR, radius=12, alpha=10, border=32, shadow=False)
    labels = ["1  Folder", "2  Checks", "3  Trainer", "4  Mods", "5  Done"]
    x = STEP_BAR[0] + 10
    for index, label in enumerate(labels):
        if index > 0:
            sheet.text("—", x + 6, STEP_BAR[1] + 14, "small",
                       ACCENT if index <= step else (255, 255, 255, 40))
            x += 24
        active = index == step
        color = ACCENT if active else (OK if index < step else MUTED)
        width = text_w(label, "button") + 28
        if active:
            layer, d = sheet._layer()
            d.rounded_rectangle((x * SS, (STEP_BAR[1] + 8) * SS, (x + width) * SS,
                                 (STEP_BAR[1] + 42) * SS), radius=9 * SS, fill=(*ACCENT, 74))
            sheet._flush(layer)
        sheet.text(label, x + 14, STEP_BAR[1] + 14, "button", color, name=f"step {label}")
        x += width + 8

    # the progress line under the pills: track, then the accent fill for the steps already reached
    line_y = STEP_BAR[1] + 48
    layer, d = sheet._layer()
    left, right = STEP_BAR[0] + 10, STEP_BAR[2] - 10
    d.rounded_rectangle((left * SS, line_y * SS, right * SS, (line_y + 3) * SS), radius=2 * SS,
                        fill=(255, 255, 255, 26))
    done = step / 4
    if done > 0:
        d.rounded_rectangle((left * SS, line_y * SS, (left + (right - left) * done) * SS,
                             (line_y + 3) * SS), radius=2 * SS, fill=(*ACCENT, 235))
    sheet._flush(layer)


def nav_bar(sheet: Sheet, status: str, step: int) -> None:
    y = 642.0
    sheet.text(status, PAGE[0], y + 9, "small", BODY, name="status")
    x = 965.0
    next_label = "Close" if step == 4 else "Next  →"
    width = text_w(next_label, "button") + 28
    x -= width
    glass_button(sheet, x, y, next_label, ACCENT, height=38)
    x -= 10
    if step > 0:
        label = "←  Back"
        width = text_w(label, "button") + 28
        x -= width
        glass_button(sheet, x, y, label, None, height=38)


# ---------------------------------------------------------------- pages


def page_folder(sheet: Sheet) -> None:
    p = Page(sheet)
    p.heading("Where is your game?")
    p.body(
        "Point the setup at the launcher folder — the one with the game exe and its .asi loader. "
        "Nothing else on your PC is touched."
    )
    p.space(4)

    box = (PAGE[0], p.y, PAGE[2], p.y + 92)
    sheet.glass(box, radius=14, alpha=14)
    field = (box[0] + 16, box[1] + 16, box[2] - 16 - (text_w("Browse…", "button") + 28) - 8,
             box[1] + 46)
    sheet.glass(field, radius=8, alpha=26, border=44, shadow=False)
    sheet.text("C:\\Vodka\\launchers\\Vodka", field[0] + 10, field[1] + 7, "mono", TEXT,
               name="path field")
    glass_button(sheet, field[2] + 8, field[1], "Browse…")
    sheet.text("●  ASI loader ready: dinput8.dll", box[0] + 16, box[1] + 56, "body", OK,
               name="loader ok")
    sheet.text("Launcher", box[0] + 16, box[1] + 78, "small", MUTED, name="launcher label")
    sheet.text("Vodka", box[0] + 16 + text_w("Launcher", "small") + 10, box[1] + 77, "small", OK,
               name="launcher name")
    sheet.text("mods folder sits next to the launcher exe",
               box[0] + 16 + text_w("Launcher", "small") + text_w("Vodka", "small") + 22,
               box[1] + 78, "small", MUTED, name="launcher note")
    box = (PAGE[0], box[3] + 14, PAGE[2], box[3] + 14 + 92)
    sheet.glass(box, radius=12, alpha=10)
    sheet.text("What happens next", box[0] + 16, box[1] + 12, "strong", TEXT, name="next title")
    y = box[1] + 38
    for line in ("1 · Checks — loaders and runtimes the mods need, installed once.",
                 "2 · Trainer — LeonidaTrainer.asi goes into this folder.",
                 "3 · Mods — optional community mods, each from its own author."):
        sheet.text(line, box[0] + 16, y, "small", BODY)
        y += SIZES["small"][0] * 1.55


def page_checks(sheet: Sheet) -> None:
    p = Page(sheet)
    p.heading("What this PC needs")
    p.body(
        "Three things, installed once. Anything that is already there is left alone, and you can "
        "skip a page you do not want to change."
    )
    p.space(2)

    rows = [
        ("ASI loader", "dinput8.dll", OK, None),
        ("Visual C++ runtime", "missing", ERR, "Install"),
        ("ViceHook", "not found", MUTED, "Install"),
    ]
    box = (PAGE[0], p.y, PAGE[2], p.y + 24 + len(rows) * 30)
    sheet.glass(box, radius=12, alpha=12)
    y = box[1] + 14
    for label, value, color, action in rows:
        sheet.text(label, box[0] + 18, y + 1, "body", TEXT, name=f"row {label}")
        sheet.text(value, box[0] + 232, y + 1, "body", color, name=f"value {label}")
        if action:
            glass_button(sheet, box[2] - 18 - (text_w(action, "button") + 30), y - 7, action)
        y += 30
    p.y = box[3] + 14

    glass_button(sheet, PAGE[0], p.y + 2, "Install what is missing", accent=ACCENT, height=34.0)
    sheet.text("2 of 3 ready", PAGE[2], p.y + 9, "small", MUTED, right=True, name="prereq count")
    p.y += 34 + 14

    box = (PAGE[0], p.y, PAGE[2], p.y + 78)
    sheet.glass(box, radius=12, alpha=10)
    sheet.text("Launcher support", box[0] + 16, box[1] + 12, "strong", TEXT, name="support title")
    y = box[1] + 36
    for line in wrap("Vodka, Vise, MiniXS, Larp and standalone ASI folders all work — the trainer "
                     "only needs an .asi loader.", "small", box[2] - box[0] - 32):
        sheet.text(line, box[0] + 16, y, "small", BODY)
        y += SIZES["small"][0] * 1.4
    for line in wrap("ViceHook is optional; two of the community mods use it. Other game builds: "
                     "drop a build profile into profiles\\ next to the .asi.", "small",
                     box[2] - box[0] - 32):
        sheet.text(line, box[0] + 16, y, "small", MUTED)
        y += SIZES["small"][0] * 1.4


def page_trainer(sheet: Sheet) -> None:
    p = Page(sheet)
    p.heading("Install the trainer")
    p.body("Two ways to drop LeonidaTrainer.asi into the folder you picked — pick one.")
    p.space(4)

    card_w = (p.width - 12) / 2
    card_h = 168
    for index, (title, sub, blurb, label, accent) in enumerate([
        (
            "Offline",
            "trainer v1.4.1 inside this setup",
            "No internet needed and it works with whatever launcher version you run.",
            "Install offline build",
            ACCENT,
        ),
        (
            "Online",
            "v1.4.1 · 1 MB",
            "Downloads the newest release zip from GitHub and unpacks the .asi for you.",
            "Download & install",
            TEAL,
        ),
    ]):
        x0 = PAGE[0] + index * (card_w + 12)
        box = (x0, p.y, x0 + card_w, p.y + card_h)
        sheet.glass(box, radius=14, alpha=16, accent=accent)
        sheet.text(title, x0 + 16, box[1] + 16, "strong", TEXT, name=f"{title} title")
        sheet.text(sub, x0 + 16, box[1] + 42, "small", MUTED, name=f"{title} sub")
        y = box[1] + 66
        for line in wrap(blurb, "body", card_w - 32):
            sheet.text(line, x0 + 16, y, "body", BODY)
            y += SIZES["body"][0] * LINE
        glass_button(sheet, x0 + 16, box[3] - 52, label, accent, height=38)
    p.y += card_h + 14

    box = (PAGE[0], p.y, PAGE[2], p.y + 44)
    sheet.glass(box, radius=12, alpha=10)
    sheet.text("●  LeonidaTrainer.asi v1.4.1 is in this folder", box[0] + 16, box[1] + 15,
               "body", OK, name="installed line")
    sheet.text("In game: F7 opens the menu, F3 searches it, Ctrl+Shift+N toggles noclip.",
               PAGE[0], box[3] + 8, "small", MUTED, name="keys line")


def page_mods(sheet: Sheet) -> None:
    p = Page(sheet)
    sheet.text("Community mods", PAGE[0], p.y, "heading", TEXT)
    refresh = "Refresh"
    glass_button(sheet, PAGE[2] - (text_w(refresh, "button") + 28), p.y + 2, refresh)
    p.y += SIZES["heading"][0] * 1.3 + SPACING
    p.body(
        "Optional. Each one is downloaded from its author's own GitHub release into the launcher's "
        "mods folder."
    )
    p.space(2)

    mods = [
        ("GrandTheftMenu", "by APOTHEKKER", "v0.9.0 · 33 MB", "ready · F5 opens it", OK,
         "grandtheftmenu", ACCENT),
        ("Leonida Map Tracker", "by Dimouch-Mod", "v1.34 · 4 MB",
         "ready · N opens it · needs ViceHook", OK, "leonida-map-tracker", TEAL),
        ("Real Car Logos", "by robin00795", "v1.7 · 304 MB", "ready · runs its own installer", OK,
         "real-car-logos", (176, 140, 255)),
        ("Persistent Bodyguard", "by affifuddin-hazam", "v1.1.2 · 2 MB", "installed", OK,
         "persistent-bodyguard", WARN),
    ]
    for name, author, version, state_text, color, slug, accent in mods:
        box = (PAGE[0], p.y, PAGE[2], p.y + 68)
        sheet.glass(box, radius=12, alpha=12)
        tile = (box[0] + 10, box[1] + 8, box[0] + 62, box[1] + 60)
        sheet.tile(tile, slug, accent)
        sheet.text(name, box[0] + 74, box[1] + 10, "strong", TEXT, name=name)
        sheet.text(author, box[0] + 74 + text_w(name, "strong") + 10, box[1] + 13, "small", MUTED,
                   name=f"author {name}")
        sheet.text(version, box[0] + 74 + text_w(name, "strong") + text_w(author, "small") + 22,
                   box[1] + 13, "small", MUTED, name=f"version {name}")
        sheet.text(state_text, box[0] + 74, box[1] + 36, "small", color, name=f"state {name}")
        action = "Reinstall" if state_text == "installed" else "Install"
        width = text_w(action, "button") + 30
        glass_button(sheet, box[2] - 12 - width, box[1] + 17, action)
        p.y = box[3] + 6

    sheet.text("Two of these need ViceHook 0.10+ in the mods folder.", PAGE[0], p.y + 4, "small",
               WARN, name="vicehook note")
    sheet.text("Skip this page if you only want the trainer.", PAGE[2], p.y + 4, "small", MUTED,
               right=True, name="skip note")


def page_done(sheet: Sheet) -> None:
    p = Page(sheet)
    p.heading("You are ready")
    p.body("Checked on disk just now, not remembered from an earlier page.")
    p.space(2)

    rows = [
        ("Trainer", "LeonidaTrainer.asi v1.4.1 · 700 KB", OK),
        ("ASI loader", "dinput8.dll", OK),
        ("Visual C++ runtime", "ready", OK),
        ("ViceHook", "found", OK),
        ("Community mods", "1 installed", OK),
    ]
    box = (PAGE[0], p.y, PAGE[2], p.y + 22 + len(rows) * 28)
    sheet.glass(box, radius=12, alpha=12)
    y = box[1] + 12
    for label, value, color in rows:
        sheet.text(label, box[0] + 18, y + 1, "body", TEXT, name=f"check {label}")
        sheet.text(value, box[0] + 232, y + 1, "body", color, name=f"value {label}")
        y += 28
    p.y = box[3] + 12

    box = (PAGE[0], p.y, PAGE[2], p.y + 108)
    sheet.glass(box, radius=14, alpha=12, accent=OK)
    sheet.text("In game", box[0] + 16, box[1] + 14, "strong", TEXT, name="in game title")
    sheet.text("Start the game through Vodka, then press F7 to open the trainer.",
               box[0] + 16, box[1] + 38, "body", BODY, name="in game line")
    sheet.text("F3 searches the menu · Ctrl+Shift+N toggles noclip",
               box[0] + 16, box[1] + 62, "small", BODY, name="keys line")
    sheet.text("Settings: %LOCALAPPDATA%\\Leonida Trainer\\LeonidaTrainer.ini",
               box[0] + 16, box[1] + 84, "small", MUTED, name="settings line")
    p.y = box[3] + 14

    x = PAGE[0]
    for label in ("Game folder", "Settings folder", "Mods folder", "Probe report", "Setup log"):
        x += glass_button(sheet, x, p.y, label, height=34) + 8


def main() -> None:
    pages = [
        ("setup-1-folder.png", 0, page_folder, "Folder ok · checking this PC."),
        ("setup-2-checks.png", 1, page_checks, "ViceHook skipped — you can add it later."),
        ("setup-3-trainer.png", 2, page_trainer, "Bundled trainer installed. Press F7 in game."),
        ("setup-4-mods.png", 3, page_mods, "GrandTheftMenu installed."),
        ("setup-5-done.png", 4, page_done, "All done."),
    ]
    for name, step, render, status in pages:
        sheet = Sheet()
        top_bar(sheet, step)
        render(sheet)
        nav_bar(sheet, status, step)
        problems = 0
        for index, (name_a, a) in enumerate(sheet.boxes):
            if a[0] < 0 or a[1] < 0 or a[2] > W or a[3] > H:
                print(f"  ! {name_a!r} leaves the window")
                problems += 1
            for name_b, b in sheet.boxes[index + 1:]:
                if min(a[2], b[2]) - max(a[0], b[0]) > 2 and min(a[3], b[3]) - max(a[1], b[1]) > 2:
                    print(f"  ! {name_a!r} overlaps {name_b!r}")
                    problems += 1
        if problems:
            print(f"  {problems} layout problem(s) on {name}")
        sheet.save(name)


if __name__ == "__main__":
    main()
