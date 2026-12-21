#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render a layout preview of the Rust setup window (no Windows needed).

The setup in ``installer/src/main.rs`` is a plain egui page: a vertical stack of headings,
labels, buttons and groups. This script walks the same stack with the same text styles and
spacing, so the picture shows the real reading order and roughly the real proportions.

    python3 tools/preview_setup.py        # writes docs/images/setup.png

It also prints a warning if two text blocks overlap or one leaves the window, which is the class
of bug the old painted layout kept producing. Edit both files together: if a section or a label
changes in ``main.rs``, change it here.
"""

from __future__ import annotations

import pathlib

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"

FONT_REGULAR = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
FONT_BOLD = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
FONT_MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

SS = 2  # render at 2x and shrink for crisp text

BG = (23, 24, 29)
FAINT = (31, 33, 40)
FIELD = (15, 16, 20)
BUTTON = (42, 45, 54)
STROKE = (48, 50, 58)
TEXT = (222, 225, 232)
DIM = (150, 156, 168)
ACCENT = (88, 150, 255)
OK = (94, 201, 130)
WARN = (226, 176, 74)
ERR = (232, 106, 116)

# egui text styles from installer/src/main.rs
STYLES = {
    "heading": (19.0, True, 24.0),
    "body": (14.5, False, 19.0),
    "button": (14.0, False, 28.0),
    "small": (12.0, False, 16.0),
    "mono": (12.5, False, 16.0),
}
ITEM_SPACING = 8.0
CONTENT_RIGHT = 792.0   # central panel inner width for an 840 px window
CONTENT_LEFT = 10.0

W, H = 840, 640

_fonts: dict[tuple[str, int], ImageFont.FreeTypeFont] = {}


def font(kind: str, size: float) -> ImageFont.FreeTypeFont:
    bold = STYLES[kind][1]
    path = FONT_BOLD if bold else (FONT_MONO if kind == "mono" else FONT_REGULAR)
    key = (path, max(1, int(round(size * SS))))
    if key not in _fonts:
        _fonts[key] = ImageFont.truetype(path, key[1])
    return _fonts[key]


def width_of(text: str, kind: str, size: float | None = None) -> float:
    size = size or STYLES[kind][0]
    return font(kind, size).getlength(text) / SS


def wrap(text: str, kind: str, max_w: float, size: float | None = None) -> list[str]:
    size = size or STYLES[kind][0]
    lines, line = [], ""
    for word in text.split(" "):
        trial = f"{line} {word}".strip()
        if not line or width_of(trial, kind, size) <= max_w:
            line = trial
        else:
            lines.append(line)
            line = word
    if line:
        lines.append(line)
    return lines


class Canvas:
    def __init__(self) -> None:
        self.img = Image.new("RGBA", (W * SS, H * SS), (*BG, 255))
        self.boxes: list[tuple[str, tuple[float, float, float, float]]] = []

    def _draw(self) -> tuple[Image.Image, ImageDraw.ImageDraw]:
        layer = Image.new("RGBA", (W * SS, H * SS), (0, 0, 0, 0))
        return layer, ImageDraw.Draw(layer)

    def _flush(self, layer: Image.Image) -> None:
        self.img = Image.alpha_composite(self.img, layer)

    def fill(self, box, radius, color, alpha=255, outline=None, outline_alpha=255) -> None:
        layer, d = self._draw()
        scaled = [v * SS for v in box]
        d.rounded_rectangle(
            scaled,
            radius=radius * SS,
            fill=(*color, alpha),
            outline=(*outline, outline_alpha) if outline else None,
            width=SS,
        )
        self._flush(layer)

    def line(self, x0, y0, x1, y1, color, alpha=255) -> None:
        layer, d = self._draw()
        d.line(((x0 * SS, y0 * SS), (x1 * SS, y1 * SS)), fill=(*color, alpha), width=SS)
        self._flush(layer)

    def text(self, label, x, y, kind, color, name=None, right=False) -> float:
        size = STYLES[kind][0]
        width = width_of(label, kind, size)
        left = x - width if right else x
        layer, d = self._draw()
        d.text((left * SS, y * SS), label, font=font(kind, size), fill=color, anchor="la")
        self._flush(layer)
        self.boxes.append((name or label, (left, y, left + width, y + size * 1.2)))
        return width

    def image(self, box, path: pathlib.Path) -> None:
        if not path.exists():
            return
        size = (int((box[2] - box[0]) * SS), int((box[3] - box[1]) * SS))
        art = Image.open(path).convert("RGBA").resize(size, Image.LANCZOS)
        self.img.alpha_composite(art, (int(box[0] * SS), int(box[1] * SS)))

    def save(self, name: str) -> None:
        OUT.mkdir(parents=True, exist_ok=True)
        path = OUT / name
        self.img.resize((W, H), Image.LANCZOS).convert("RGB").save(path)
        print(f"wrote {path.relative_to(ROOT)}")


class Flow:
    """A vertical egui-like cursor."""

    def __init__(self, canvas: Canvas, y: float) -> None:
        self.c = canvas
        self.y = y

    def _advance(self, height: float) -> None:
        self.y += height + ITEM_SPACING

    def heading(self, text: str) -> None:
        self.c.text(text, CONTENT_LEFT, self.y, "heading", TEXT)
        self._advance(STYLES["heading"][2])

    def paragraph(self, text: str, color=DIM, kind="body", max_w=CONTENT_RIGHT - CONTENT_LEFT) -> None:
        for line in wrap(text, kind, max_w):
            self.c.text(line, CONTENT_LEFT, self.y, kind, color)
            self.y += STYLES[kind][0] * 1.35
        self.y += ITEM_SPACING

    def field_row(self, value: str, button: str) -> None:
        height = STYLES["button"][2]
        field_w = CONTENT_RIGHT - CONTENT_LEFT - width_of(button, "button") - 32 - ITEM_SPACING
        self.c.fill((CONTENT_LEFT, self.y, CONTENT_LEFT + field_w, self.y + height), 4,
                    FIELD, 255, STROKE)
        self.c.text(value, CONTENT_LEFT + 8, self.y + 6, "mono", TEXT, name="folder field")
        bx = CONTENT_RIGHT - width_of(button, "button") - 24
        self.c.fill((bx, self.y, CONTENT_RIGHT, self.y + height), 4, BUTTON, 255, STROKE)
        self.c.text(button, bx + 12, self.y + 5, "button", TEXT, name=button)
        self._advance(height)

    def status_row(self, parts: list[tuple[str, tuple[int, int, int]]]) -> None:
        x = CONTENT_LEFT
        for label, color in parts:
            x += self.c.text(label, x, self.y, "body", color, name=label) + 10
        self._advance(STYLES["body"][2])

    def buttons(self, labels, hint: str | None = None) -> None:
        height = STYLES["button"][2]
        x = CONTENT_LEFT
        for label, fill, enabled in labels:
            w = width_of(label, "button") + 24
            self.c.fill((x, self.y, x + w, self.y + height), 4, fill, 255 if enabled else 120,
                        STROKE, 255 if enabled else 120)
            self.c.text(label, x + 12, self.y + 5, "button",
                        TEXT if enabled else DIM, name=label)
            x += w + 8
        if hint:
            self.c.text(hint, x + 4, self.y + 6, "small", DIM, name="hint " + hint[:12])
        self._advance(height)

    def group(self, render) -> None:
        """A mod card: faint background, content indented by 8 px."""
        top = self.y
        self.y += 8
        render(self)
        bottom = self.y + 2
        self.c.fill((CONTENT_LEFT, top, CONTENT_RIGHT, bottom), 4, FAINT, 200, STROKE)
        self.y = bottom + ITEM_SPACING

    def sep(self) -> None:
        self.c.line(CONTENT_LEFT, self.y, CONTENT_RIGHT, self.y, STROKE, 160)
        self._advance(1.0)


def build() -> Canvas:
    c = Canvas()

    # ---- header panel
    c.image((10, 10, 40, 40), ROOT / "assets" / "logo.png")
    c.text("Leonida Trainer setup", 50, 8, "heading", TEXT, name="title")
    c.text("trainer v1.2.1 · setup v1.2.1", 50, 33, "small", DIM, name="version line")
    c.fill((W - 210, 14, W - 10, 42), 4, WARN, 255)
    c.text("Update setup to v1.2.2", W - 200, 19, "button", (0, 0, 0), name="update button")
    c.fill((W - 298, 14, W - 218, 42), 4, BUTTON, 255, STROKE)
    c.text("GitHub", W - 288, 19, "button", TEXT, name="github button")
    c.line(0, 52, W, 52, STROKE, 200)

    flow = Flow(c, 60.0)

    # ---- 1 game folder
    flow.heading("1 · Game folder")
    flow.paragraph("The Vodka launcher folder: the one with the game exe and its .asi loader.")
    flow.field_row("C:\\Vodka\\launchers\\Vodka", "Browse…")
    flow.status_row([
        ("ASI loader: dinput8.dll", OK),
        ("· Visual C++ runtime ok", OK),
        ("· ViceHook 0.10+ found", OK),
    ])

    # ---- 2 trainer
    flow.heading("2 · Trainer")
    flow.buttons([("Install bundled build", BUTTON, True)],
                 hint="v1.2.1 inside this exe · works offline")
    flow.buttons([("Download v1.2.1", BUTTON, True), ("Re-check", BUTTON, True)],
                 hint="v1.2.1 · 1 MB · needs internet")

    # ---- 3 mods
    flow.heading("3 · Community mods")
    flow.paragraph("Downloaded from each author's own GitHub release into mods\\.")

    rows = [
        ("GrandTheftMenu", "v0.9.0 · 33 MB", "ready · F5 opens it", OK, "Install"),
        ("Leonida Map Tracker", "v1.34 · 4 MB", "ready · N opens it · needs ViceHook", OK, "Install"),
        ("Real Car Logos", "v1.7 · 304 MB", "ready · own installer", OK, "Install"),
        ("Persistent Bodyguard", "v1.1.2 · 2 MB", "installed", OK, "Reinstall"),
    ]
    name_w = max(width_of(name, "body") for name, *_ in rows)
    version_w = max(width_of(version, "small") for _, version, *_ in rows)
    button_w = width_of("Reinstall", "button") + 24
    row_h = STYLES["body"][2]
    for index, (name, version, state_text, color, action) in enumerate(rows):
        if index % 2 == 1:
            c.fill((CONTENT_LEFT, flow.y, CONTENT_RIGHT, flow.y + row_h), 2, FAINT, 120)
        c.text(name, CONTENT_LEFT, flow.y + 4, "body", TEXT, name=name)
        c.text(version, CONTENT_LEFT + name_w + 12, flow.y + 6, "small", DIM, name="version " + name)
        c.text(state_text, CONTENT_LEFT + name_w + version_w + 24, flow.y + 6, "small", color,
               name="state " + name)
        bx = CONTENT_RIGHT - button_w
        c.fill((bx, flow.y, CONTENT_RIGHT, flow.y + row_h), 4, BUTTON, 255, STROKE)
        c.text(action, bx + 12, flow.y + 5, "button", TEXT, name=action + " " + name)
        flow._advance(row_h)

    # ---- 4 after installing
    flow.heading("4 · After installing")
    flow.paragraph("Start the game through Vodka and press F7 to open the trainer.", TEXT, "body")
    flow.buttons([
        ("Open game folder", BUTTON, True),
        ("Open settings folder", BUTTON, True),
        ("Mods folder", BUTTON, True),
    ])

    c.text("▸ Log", CONTENT_LEFT, flow.y + 2, "small", DIM, name="log header")

    # ---- status bar
    c.line(0, 612, W, 612, STROKE, 200)
    c.text("Leonida Trainer", 10, 620, "small", DIM, name="footer brand")
    c.text("v1.2.1 is ready to download.", 112, 620, "body", TEXT, name="status")
    c.text("GPL-3.0", W - 10, 620, "small", DIM, name="license", right=True)
    return c


def check(c: Canvas) -> None:
    problems = 0
    for index, (name_a, a) in enumerate(c.boxes):
        if a[0] < -1 or a[1] < -1 or a[2] > W + 1 or a[3] > H + 1:
            print(f"  ! {name_a!r} leaves the window: {a}")
            problems += 1
        for name_b, b in c.boxes[index + 1:]:
            overlap_w = min(a[2], b[2]) - max(a[0], b[0])
            overlap_h = min(a[3], b[3]) - max(a[1], b[1])
            if overlap_w > 2 and overlap_h > 2:
                print(f"  ! {name_a!r} overlaps {name_b!r} by {overlap_w:.0f}x{overlap_h:.0f}")
                problems += 1
    print(f"  {problems} layout problem(s)")


def main() -> None:
    canvas = build()
    check(canvas)
    canvas.save("setup.png")


if __name__ == "__main__":
    main()
