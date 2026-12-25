#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render layout previews of the Leonida Trainer setup, without Windows.

``installer/src/main.rs`` is an egui app. This script draws the same five screens with the same
palette, the same fonts, the same paddings and the same strings, so the pictures in ``docs/images``
show the real structure and proportions of the launcher:

    app bar (brand, log, GitHub) · sidebar (the five steps, readiness) · page · footer (status, nav)

    python3 tools/preview_setup.py       # writes docs/images/setup-*.png

The renderer also checks itself: every string is measured with the font that draws it, and a line
that would run past the card or column it belongs to is reported instead of being silently clipped.
Keep this file in step with ``main.rs`` — same headings, same button labels, same order.
"""

from __future__ import annotations

import pathlib
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"
FONTS = ROOT / "tools" / "fonts"

# The faces `main.rs` embeds: Inter for text, Orbitron for the wordmark and the step numbers.
REGULAR = str(FONTS / "Inter-Regular.ttf")
MEDIUM = str(FONTS / "Inter-Medium.ttf")
SEMIBOLD = str(FONTS / "Inter-SemiBold.ttf")
DISPLAY = str(FONTS / "Orbitron.ttf")
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

SS = 2  # render at 2x and shrink at the end, so hairlines and small text stay crisp

# ---------------------------------------------------------------- palette (same values as main.rs)

INK = (8, 10, 17)
INK_TOP = (13, 17, 27)
PANEL = (16, 19, 29)
CARD = (22, 26, 38)
CARD_HI = (30, 35, 50)
LINE = (40, 46, 64)
TEXT = (242, 245, 250)
BODY = (167, 176, 198)
DIM = (116, 124, 148)
HOT = (255, 77, 126)
SUN = (255, 181, 92)
MINT = (67, 227, 196)
VIOLET = (176, 140, 255)
OK = (95, 214, 149)
WARN = (238, 186, 88)
ERR = (255, 110, 122)

# ---------------------------------------------------------------- geometry (same as main.rs)

W, H = 1180, 760
BAR_H = 64.0          # app bar
SIDE_W = 240.0        # sidebar
FOOT_H = 72.0         # footer
PAD = 32.0            # page padding inside the content area
CONTENT_X = SIDE_W + PAD
CONTENT_W = W - SIDE_W - PAD * 2
CARD_R = 16.0
GAP = 14.0

SIZES = {
    "word": 14.5,
    "h1": 26.0,
    "h2": 16.5,
    "h3": 15.0,
    "body": 13.5,
    "small": 12.5,
    "tiny": 11.5,
    "caps": 10.5,
    "button": 13.5,
    "mono": 12.5,
}

PROBLEMS: list[str] = []


# ---------------------------------------------------------------- drawing helpers


def col(hexlike, alpha=255):
    return (hexlike[0], hexlike[1], hexlike[2], alpha)


def mix(a, b, t):
    t = max(0.0, min(1.0, t))
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


class Canvas:
    def __init__(self, w: float, h: float):
        self.w, self.h = w, h
        self.img = Image.new("RGB", (int(w * SS), int(h * SS)), col(INK))
        self.draw = ImageDraw.Draw(self.img, "RGBA")
        self._fonts: dict[tuple[str, float], ImageFont.FreeTypeFont] = {}

    # -- fonts
    def font(self, path: str, size: float) -> ImageFont.FreeTypeFont:
        key = (path, round(size, 2))
        if key not in self._fonts:
            self._fonts[key] = ImageFont.truetype(path, round(size * SS))
        return self._fonts[key]

    def measure(self, text: str, path: str, size: float) -> float:
        return self.font(path, size).getlength(text) / SS

    # -- primitives
    def rect(self, box, fill=None, radius=0.0, outline=None, width=1.0):
        x0, y0, x1, y1 = [v * SS for v in box]
        self.draw.rounded_rectangle(
            (x0, y0, x1, y1),
            radius=radius * SS,
            fill=col(fill) if isinstance(fill, tuple) and len(fill) == 3 else fill,
            outline=col(outline) if isinstance(outline, tuple) and len(outline) == 3 else outline,
            width=max(1, round(width * SS)) if outline else 0,
        )

    def vgradient(self, box, top, bottom, steps=64):
        x0, y0, x1, y1 = box
        step = max(1, round((y1 - y0) * SS / steps))
        ty, by = int(y0 * SS), int(y1 * SS)
        y = ty
        while y < by:
            t = (y - ty) / max(1, by - ty)
            self.draw.rectangle((x0 * SS, y, x1 * SS, min(by, y + step)), fill=col(mix(top, bottom, t)))
            y += step

    def glow(self, cx, cy, radius, color, peak=255, rings=26):
        """Soft radial light: concentric circles with a squared falloff."""
        for i in range(rings, 0, -1):
            t = i / rings
            alpha = int(peak * (1.0 - t) ** 2)
            if alpha <= 0:
                continue
            r = radius * SS * t
            self.draw.ellipse(
                (cx * SS - r, cy * SS - r, cx * SS + r, cy * SS + r),
                fill=col(color, alpha),
            )

    def text(self, x, y, text, path, size, color, anchor="la", max_width=None, where=""):
        width = self.measure(text, path, size)
        if max_width is not None and width > max_width + 0.5:
            PROBLEMS.append(f"{where or text[:24]}: '{text}' is {width:.0f} px, only {max_width:.0f} px")
        self.draw.text((x * SS, y * SS), text, font=self.font(path, size), fill=col(color), anchor=anchor)
        return width

    def caps(self, x, y, text, color=DIM, size=SIZES["caps"], anchor="la", max_width=None, where=""):
        """Small letter-spaced label, the way the app draws section eyebrows."""
        spacing = 1.1
        total = sum(self.measure(ch, SEMIBOLD, size) + spacing for ch in text) - spacing
        if max_width is not None and total > max_width:
            PROBLEMS.append(f"{where or text}: eyebrow {total:.0f} px > {max_width:.0f} px")
        if anchor == "ma":
            x -= total / 2
        cx = x
        for ch in text:
            self.draw.text(
                (cx * SS, y * SS), ch, font=self.font(SEMIBOLD, size), fill=col(color), anchor="la"
            )
            cx += self.measure(ch, SEMIBOLD, size) + spacing
        return total

    # -- components
    def card(self, box, accent=None):
        x0, y0, x1, y1 = box
        self.rect(box, CARD, CARD_R, LINE if not accent else mix(LINE, accent, 0.45), 1.0)
        # a one-pixel lighter line along the top edge: glass catches the light
        self.draw.line(
            (x0 * SS + CARD_R * SS, y0 * SS + 1, x1 * SS - CARD_R * SS, y0 * SS + 1),
            fill=col(mix(CARD, TEXT, 0.10)),
            width=1,
        )

    def chip(self, x, y, text, color=TEXT, fill=None, height=22.0, size=SIZES["tiny"], dot=False,
             border=True, font_path=MEDIUM):
        label = text
        w = self.measure(label, font_path, size) + (26 if dot else 0) + 20
        box = (x, y, x + w, y + height)
        fill = fill if fill is not None else mix(CARD, color, 0.16)
        self.rect(box, fill, height / 2, mix(CARD, color, 0.55) if border else None, 1.0)
        if dot:
            cy = y + height / 2
            self.draw.ellipse(
                ((x + 10) * SS, (cy - 3) * SS, (x + 16) * SS, (cy + 3) * SS), fill=col(color)
            )
        self.text(x + (20 if dot else 10), y + height / 2, label, font_path, size, color, anchor="lm",
                  max_width=w - 8, where=text)
        return w

    def button(self, box, label, style="ghost", enabled=True, icon=None, size=SIZES["button"]):
        x0, y0, x1, y1 = box
        h = y1 - y0
        radius = min(11.0, h / 2)
        if style == "primary" and enabled:
            self.gradient_button(box, radius)
            color = (255, 255, 255)
        elif style == "primary":
            self.rect(box, (33, 37, 50), radius, LINE, 1.0)
            color = DIM
        elif style == "ghost":
            self.rect(box, CARD_HI if enabled else CARD, radius, LINE, 1.0)
            color = TEXT if enabled else DIM
        else:  # quiet
            self.rect(box, INK, radius, LINE, 1.0)
            color = BODY if enabled else DIM
        text = label
        width = self.measure(text, MEDIUM, size)
        if x1 - x0 < width + 18:
            PROBLEMS.append(f"button '{label}': {width + 18:.0f} px needed, {x1 - x0:.0f} px given")
        self.text((x0 + x1) / 2, (y0 + y1) / 2 + 0.5, text, MEDIUM, size, color, anchor="mm",
                  where=label)

    def gradient_button(self, box, radius):
        x0, y0, x1, y1 = box
        bands = 90
        for i in range(bands):
            t0 = i / bands
            t1 = (i + 1) / bands
            color = mix(HOT, SUN, t0 * 0.85)
            self.draw.rounded_rectangle(
                (
                    (x0 + (x1 - x0) * t0) * SS,
                    y0 * SS,
                    (x0 + (x1 - x0) * t1 + 1) * SS,
                    y1 * SS,
                ),
                radius=radius * SS,
                fill=col(color),
            )
        # inner top highlight, so the fill reads as a lit surface, not a flat swatch
        self.draw.line(
            (x0 * SS + radius * SS, y0 * SS + 1, x1 * SS - radius * SS, y0 * SS + 1),
            fill=col((255, 255, 255), 70),
            width=1,
        )

    def tile(self, box, name, tint, art=None):
        x0, y0, x1, y1 = box
        self.rect(box, mix(CARD, tint, 0.30), 13, mix(LINE, tint, 0.5), 1.0)
        if art is not None:
            pic = art.copy().convert("RGB").resize(
                (int((x1 - x0 - 3) * SS), int((y1 - y0 - 3) * SS)), Image.LANCZOS
            )
            self.img.paste(pic, (int((x0 + 1.5) * SS), int((y0 + 1.5) * SS)))
        else:
            letters = "".join(w[0] for w in name.split()[:2]).upper()
            self.text((x0 + x1) / 2, (y0 + y1) / 2, letters, SEMIBOLD, 16.0, TEXT, anchor="mm")


# ---------------------------------------------------------------- shared chrome


def background(c: Canvas):
    c.vgradient((0, 0, W, H), INK_TOP, INK)
    c.glow(W * 0.30, -120, 520, HOT, peak=22)
    c.glow(W * 0.99, H * 0.94, 360, MINT, peak=15)
    c.glow(W * 0.64, H * 1.04, 320, SUN, peak=11)

    # Same horizon the overlay paints: rays into a vanishing point, rungs that tighten towards it.
    horizon = H * 0.66
    cx = W / 2
    for i in range(20):
        t = (i / 19 - 0.5) * 2
        c.draw.line((cx * SS, horizon * SS, (cx + t * W * 0.9) * SS, H * SS),
                    fill=col((255, 118, 168), 20), width=1)
    for i in range(1, 10):
        p = i / 9
        y = horizon + (H - horizon) * p * p
        c.draw.line((0, y * SS, W * SS, y * SS),
                    fill=col((255, 118, 168), int(24 * (1 - p) + 7)), width=1)
    c.draw.line((0, horizon * SS, W * SS, horizon * SS), fill=col((255, 96, 136), 44), width=2)


def app_bar(c: Canvas, logo: Image.Image | None, version="1.5.1", update=None):
    c.rect((0, 0, W, BAR_H), PANEL)
    c.draw.line((0, BAR_H * SS, W * SS, BAR_H * SS), fill=col(LINE), width=1)
    x = 22.0
    if logo is not None:
        side = 26
        face = logo.copy().convert("RGBA").resize((side * SS, side * SS), Image.LANCZOS)
        c.img.paste(face, (int(x * SS), int((BAR_H / 2 - side / 2) * SS)), face)
        x += side + 12
    c.text(x, BAR_H / 2 - 1, "LEONIDA TRAINER", DISPLAY, SIZES["word"], TEXT, anchor="lm")
    x += c.measure("LEONIDA TRAINER", DISPLAY, SIZES["word"]) + 12
    label = f"SETUP v{version}"
    w = c.measure(label, SEMIBOLD, 10.0) + 18
    c.rect((x, BAR_H / 2 - 10, x + w, BAR_H / 2 + 10), mix(CARD, HOT, 0.20), 10, mix(LINE, HOT, 0.4), 1.0)
    c.text(x + w / 2, BAR_H / 2, label, SEMIBOLD, 10.0, mix(TEXT, HOT, 0.6), anchor="mm")

    right = W - 22
    log_w, gh_w = 74.0, 86.0
    c.button((right - log_w, BAR_H / 2 - 15, right, BAR_H / 2 + 15), "Log", "ghost", size=12.5)
    c.button((right - log_w - gh_w - 8, BAR_H / 2 - 15, right - log_w - 8, BAR_H / 2 + 15), "GitHub",
             "ghost", size=12.5)

    if update:
        up_w = c.measure(update, MEDIUM, 12.0) + 22
        c.chip(right - log_w - gh_w - 20 - up_w, BAR_H / 2 - 11, update, (24, 22, 16),
               mix(CARD, WARN, 0.3), height=22.0, size=12.0, dot=True)


NAV = [
    ("01", "Game folder", "where the game lives"),
    ("02", "Checks", "loaders and runtime"),
    ("03", "Trainer", "install or update"),
    ("04", "Mods", "optional extras"),
    ("05", "Finish", "what to press"),
]


def sidebar(c: Canvas, active: int, states: list[tuple[str, tuple]], readiness: str,
            installed: str):
    c.rect((0, BAR_H, SIDE_W, H - FOOT_H), PANEL)
    c.draw.line((SIDE_W * SS, BAR_H * SS, SIDE_W * SS, (H - FOOT_H) * SS), fill=col(LINE), width=1)

    c.caps(22, BAR_H + 22, "SETUP FLOW", DIM)
    y = BAR_H + 44
    for index, (number, title, note) in enumerate(NAV):
        is_active = index == active
        box = (14, y, SIDE_W - 14, y + 52)
        if is_active:
            c.rect(box, mix(CARD, HOT, 0.12), 13, mix(LINE, HOT, 0.35), 1.0)
            c.rect((14, y + 12, 16.5, y + 40), HOT, 2)
        c.text(30, y + 19, number, DISPLAY, 11.5, HOT if is_active else DIM, anchor="lm")
        c.text(60, y + 17, title, MEDIUM if is_active else REGULAR, 14.0,
               TEXT if is_active else BODY, anchor="lm", max_width=SIDE_W - 100, where=title)
        c.text(60, y + 34, note, REGULAR, 11.5, DIM if not is_active else mix(DIM, TEXT, 0.35),
               anchor="lm", max_width=SIDE_W - 100, where=note)
        state, color = states[index]
        cy = y + 26
        c.draw.ellipse(((SIDE_W - 34) * SS, (cy - 3.5) * SS, (SIDE_W - 27) * SS, (cy + 3.5) * SS),
                       fill=col(color))
        y += 52 + 6

    # readiness card pinned above the footer
    top = H - FOOT_H - 118
    box = (14, top, SIDE_W - 14, H - FOOT_H - 16)
    c.rect(box, INK, 13, LINE, 1.0)
    c.caps(28, top + 16, "READINESS", DIM)
    c.text(28, top + 40, readiness, MEDIUM, 13.0, TEXT, anchor="lm", max_width=SIDE_W - 60,
           where=readiness)
    c.text(28, top + 62, installed, REGULAR, 11.5, DIM, anchor="lm", max_width=SIDE_W - 60,
           where=installed)
    c.text(28, top + 82, "single-player · offline", REGULAR, 11.5, mix(DIM, MINT, 0.5), anchor="lm")


def footer(c: Canvas, status: str, state_color, back=None, next_label="Continue", can_next=True,
           note=None, progress=None):
    c.rect((0, H - FOOT_H, W, H), PANEL)
    c.draw.line((0, (H - FOOT_H) * SS, W * SS, (H - FOOT_H) * SS), fill=col(LINE), width=1)
    if progress is not None:
        filled = (progress + 1) / len(NAV)
        c.draw.line((0, (H - FOOT_H + 1) * SS, W * SS, (H - FOOT_H + 1) * SS), fill=col(LINE), width=2)
        c.draw.line((0, (H - FOOT_H + 1) * SS, filled * W * SS, (H - FOOT_H + 1) * SS),
                    fill=col(mix(HOT, SUN, 0.65)), width=2)
    cy = H - FOOT_H / 2
    c.draw.ellipse((28 * SS, (cy - 4) * SS, 36 * SS, (cy + 4) * SS), fill=col(state_color))
    c.text(46, cy, status, REGULAR, 12.5, BODY, anchor="lm", max_width=CONTENT_X + CONTENT_W - 380,
           where=status)

    right = W - 26
    next_w = max(120.0, c.measure(next_label, MEDIUM, SIZES["button"]) + 44)
    c.button((right - next_w, cy - 19, right, cy + 19), next_label, "primary", enabled=can_next)
    if back:
        back_w = max(96.0, c.measure(back, MEDIUM, SIZES["button"]) + 40)
        c.button((right - next_w - 10 - back_w, cy - 19, right - next_w - 10, cy + 19), back,
                 "ghost")
    if note:
        width = c.measure(note, REGULAR, 11.5)
        c.text(right - next_w - (110 if back else 12) - width, cy, note, REGULAR, 11.5, DIM,
               anchor="lm")


PAGE_ACCENT = [HOT, SUN, MINT, VIOLET, OK]


def page_tag(c: Canvas, index: int, y: float) -> float:
    """The step tag: number + name in the step's own accent, above the question the page answers."""
    number, label, _ = NAV[index]
    c.chip(CONTENT_X, y, f"{number}  ·  {label.upper()}", PAGE_ACCENT[index], height=22.0, size=10.5)
    return y + 32


def page_head(c: Canvas, index: int, title: str, sub: str):
    y = page_tag(c, index, BAR_H + 28)
    c.text(CONTENT_X, y, title, SEMIBOLD, SIZES["h1"], TEXT, anchor="la", max_width=CONTENT_W,
           where=title)
    c.text(CONTENT_X, y + 40, sub, REGULAR, SIZES["body"], BODY, anchor="la",
           max_width=CONTENT_W, where=sub)
    return y + 66


def toast(c: Canvas, text: str, sub: str, color=OK):
    w, h = 300.0, 62.0
    x1, y1 = W - 26, H - FOOT_H - 22
    box = (x1 - w, y1 - h, x1, y1)
    c.rect(box, mix(CARD, color, 0.10), 13, mix(LINE, color, 0.5), 1.0)
    c.draw.ellipse(((box[0] + 18) * SS, (box[1] + 26) * SS, (box[0] + 34) * SS, (box[1] + 42) * SS),
                   fill=col(mix(CARD, color, 0.25)), outline=col(color), width=max(1, SS))
    cx, cy = box[0] + 26, box[1] + 34
    c.draw.line(((cx - 4) * SS, cy * SS, (cx - 1) * SS, (cy + 3) * SS), fill=col(color), width=2 * SS)
    c.draw.line(((cx - 1) * SS, (cy + 3) * SS, (cx + 5) * SS, (cy - 4) * SS), fill=col(color),
                width=2 * SS)
    c.rect((box[0], box[1] + 8, box[0] + 3, box[3] - 8), color, 2)
    c.text(box[0] + 44, box[1] + 22, text, MEDIUM, 12.5, TEXT, anchor="lm", max_width=w - 60,
           where=text)
    c.text(box[0] + 44, box[1] + 40, sub, REGULAR, 11.5, DIM, anchor="lm", max_width=w - 60,
           where=sub)


# ---------------------------------------------------------------- page 1: game folder


def scene_folder(c: Canvas, logo):
    background(c)
    app_bar(c, logo)
    sidebar(c, 0,
            [("active", HOT), ("todo", DIM), ("todo", DIM), ("todo", DIM), ("todo", DIM)],
            "0 of 3 checks ready", "trainer not installed")
    y = page_head(c, 0, "Where is your game?",
                  "Point the setup at your launcher folder — the one with the game exe and its ASI "
                  "loader. Nothing else on this PC is touched.")

    # ---- folder card
    card_h = 210.0
    c.card((CONTENT_X, y, CONTENT_X + CONTENT_W, y + card_h))
    c.caps(CONTENT_X + 20, y + 20, "GAME FOLDER")
    field = (CONTENT_X + 20, y + 42, CONTENT_X + CONTENT_W - 138, y + 88)
    c.rect(field, INK, 11, LINE, 1.0)
    c.text(field[0] + 14, (field[1] + field[3]) / 2, "C:\\Vodka\\launchers\\…", REGULAR,
           SIZES["body"], DIM, anchor="lm")
    c.button((CONTENT_X + CONTENT_W - 126, y + 42, CONTENT_X + CONTENT_W - 20, y + 88), "Browse…",
             "ghost")
    x = CONTENT_X + 20
    x += c.chip(x, y + 102, "folder found", OK, dot=True, height=24, size=12.0) + 8
    x += c.chip(x, y + 102, "dinput8.dll", MINT, dot=True, height=24, size=12.0) + 8
    x += c.chip(x, y + 102, "Vodka", SUN, dot=True, height=24, size=12.0)
    auto_w = c.measure("Auto-detect", MEDIUM, 12.0) + 30
    c.button((CONTENT_X + CONTENT_W - 20 - auto_w, y + 99, CONTENT_X + CONTENT_W - 20, y + 129),
             "Auto-detect", "quiet", size=12.0)
    c.draw.line(((CONTENT_X + 20) * SS, (y + 144) * SS, (CONTENT_X + CONTENT_W - 20) * SS,
                 (y + 144) * SS), fill=col(LINE), width=1)
    c.text(CONTENT_X + 20, y + 160,
           "Everything below is read from this folder: the launcher family, the loader and the files "
           "already installed.", REGULAR, 11.5, DIM, anchor="lm", max_width=CONTENT_W - 40,
           where="folder footnote")
    c.text(CONTENT_X + 20, y + 180,
           "…or drop the folder anywhere on this window.", REGULAR, 11.5, mix(DIM, MINT, 0.45),
           anchor="lm")

    # ---- where to look card
    y2 = y + card_h + GAP
    look_h = 150.0
    c.card((CONTENT_X, y2, CONTENT_X + CONTENT_W, y2 + look_h))
    c.caps(CONTENT_X + 20, y2 + 20, "WHERE TO LOOK")
    rows = [
        ("Vodka", "the folder you pointed Vodka at; it holds the game exe"),
        ("Vise", "the folder with vise_core64.dll — mods still go in mods\\"),
        ("MiniXS · Larp · plain ASI", "the folder with the game exe and dinput8.dll"),
    ]
    ry = y2 + 52
    for name, note in rows:
        c.draw.ellipse(((CONTENT_X + 22) * SS, (ry + 5) * SS, (CONTENT_X + 30) * SS, (ry + 13) * SS),
                       fill=col(mix(LINE, HOT, 0.55)))
        c.text(CONTENT_X + 42, ry + 9, name, MEDIUM, 12.5, TEXT, anchor="lm")
        offset = c.measure(name, MEDIUM, 12.5) + 12
        c.text(CONTENT_X + 42 + offset, ry + 9, "— " + note, REGULAR, 12.0, DIM, anchor="lm",
               max_width=CONTENT_W - offset - 74, where=note)
        ry += 32

    # ---- this run card
    y3 = y2 + look_h + GAP
    run_h = 90.0
    c.card((CONTENT_X, y3, CONTENT_X + CONTENT_W, y3 + run_h))
    c.caps(CONTENT_X + 20, y3 + 20, "THIS RUN")
    c.text(CONTENT_X + 20, y3 + 46, "Five short pages · about a minute · nothing is written until "
           "you press a button.", REGULAR, 12.5, BODY, anchor="lm", max_width=CONTENT_W - 220,
           where="this run")
    c.text(CONTENT_X + 20, y3 + 68, "A trainer that is already installed is backed up to .asi.bak, "
           "never overwritten silently.", REGULAR, 11.5, DIM, anchor="lm", max_width=CONTENT_W - 220,
           where="this run note")
    c.chip(CONTENT_X + CONTENT_W - 132, y3 + 34, "~1 minute", MINT, height=24, size=12.0, dot=True)

    footer(c, "Ready. Pick your launcher folder to begin.", HOT, None, "Continue", can_next=False,
           note="choose a folder to continue", progress=0)


# ---------------------------------------------------------------- page 2: checks


def scene_checks(c: Canvas, logo):
    background(c)
    app_bar(c, logo)
    sidebar(c, 1,
            [("done", MINT), ("active", HOT), ("todo", DIM), ("todo", DIM), ("todo", DIM)],
            "1 of 3 checks ready", "trainer not installed")
    y = page_head(c, 1, "What this PC needs",
                  "Three things, installed once. Whatever is already there is left alone — no "
                  "download, no change.")

    rows = [
        ("ASI loader", "dinput8.dll next to the game exe · lets the game load .asi plugins",
         "ready", MINT, "dinput8.dll"),
        ("Visual C++ runtime", "vcruntime140 + msvcp140 · the trainer links against it",
         "install", WARN, "Install"),
        ("ViceHook 0.10+", "optional · two of the community mods on the next page need it",
         "install", WARN, "Install"),
    ]
    for title, note, state, color, action in rows:
        height = 90.0
        c.card((CONTENT_X, y, CONTENT_X + CONTENT_W, y + height))
        cx, cy = CONTENT_X + 46, y + height / 2
        c.draw.ellipse(((cx - 17) * SS, (cy - 17) * SS, (cx + 17) * SS, (cy + 17) * SS),
                       fill=col(mix(CARD, color, 0.18)), outline=col(mix(color, CARD, 0.4)),
                       width=max(1, round(1.2 * SS)))
        if state == "ready":
            c.draw.line(((cx - 7) * SS, cy * SS, (cx - 2) * SS, (cy + 6) * SS), fill=col(color),
                        width=2 * SS)
            c.draw.line(((cx - 2) * SS, (cy + 6) * SS, (cx + 8) * SS, (cy - 7) * SS), fill=col(color),
                        width=2 * SS)
        else:
            c.text(cx, cy - 1, "!", SEMIBOLD, 16.0, color, anchor="mm")
        c.text(CONTENT_X + 80, y + 36, title, MEDIUM, 14.5, TEXT, anchor="lm")
        c.text(CONTENT_X + 80, y + 61, note, REGULAR, 12.0, DIM, anchor="lm",
               max_width=CONTENT_W - 280, where=note)
        if state == "ready":
            label = f"{action} found"
            w = c.measure(label, MEDIUM, 12.0) + 26
            c.chip(CONTENT_X + CONTENT_W - 20 - w, y + 36, label, color, height=24, size=12.0,
                   dot=True)
        else:
            c.button((CONTENT_X + CONTENT_W - 116, y + 30, CONTENT_X + CONTENT_W - 20, y + 66),
                     action, "ghost")
        y += height + 12

    y += 4
    c.button((CONTENT_X, y, CONTENT_X + 268, y + 40), "Install the 2 missing", "primary")
    c.button((CONTENT_X + 278, y, CONTENT_X + 278 + 176, y + 40), "Re-check this PC", "quiet")
    c.text(CONTENT_X + CONTENT_W, y + 20, "1 of 3 ready", REGULAR, 12.0, DIM, anchor="rm")

    y += 56
    support_h = 96.0
    c.card((CONTENT_X, y, CONTENT_X + CONTENT_W, y + support_h))
    c.caps(CONTENT_X + 20, y + 20, "LAUNCHER SUPPORT")
    c.text(CONTENT_X + 20, y + 44,
           "Vodka, Vise, MiniXS, Larp and standalone ASI folders all work — the trainer only needs "
           "an .asi loader.", REGULAR, 12.5, BODY, anchor="lm", max_width=CONTENT_W - 40,
           where="launcher support")
    c.text(CONTENT_X + 20, y + 70,
           "Other game builds: drop a build profile into profiles\\ next to the .asi, no new "
           "release needed.", REGULAR, 11.5, DIM, anchor="lm", max_width=CONTENT_W - 40,
           where="launcher support note")
    footer(c, "1 of 3 ready · ViceHook is optional", HOT, "Back", "Continue", can_next=True,
           progress=1)


# ---------------------------------------------------------------- page 3: trainer


def scene_trainer(c: Canvas, logo):
    background(c)
    app_bar(c, logo)
    sidebar(c, 2,
            [("done", MINT), ("part", WARN), ("active", HOT), ("todo", DIM), ("todo", DIM)],
            "2 of 3 checks ready", "trainer not installed")
    y = page_head(c, 2, "Install the trainer",
                  "One file goes into the folder you picked. Take the build baked into this setup, "
                  "or the newest release from GitHub.")

    gap = GAP
    w = (CONTENT_W - gap) / 2
    card_h = 226.0
    specs = [
        ("BUNDLED", MINT, "Offline build", "trainer v1.5.1 · inside this setup",
         "No internet needed. Works with any launcher version you run.", "Install offline build",
         True),
        ("NEWEST", SUN, "From GitHub", "v1.5.1 · 1.9 MB",
         "Downloads the newest release zip and unpacks the .asi for you.", "Download & install",
         False),
    ]
    for index, (eyebrow, color, title, meta, blurb, button, primary) in enumerate(specs):
        x = CONTENT_X + index * (w + gap)
        c.card((x, y, x + w, y + card_h), accent=color)
        c.chip(x + 20, y + 20, eyebrow, color, height=21, size=10.5)
        c.text(x + 20, y + 62, title, SEMIBOLD, SIZES["h2"], TEXT, anchor="lm")
        c.text(x + 20, y + 86, meta, REGULAR, 12.0, DIM, anchor="lm", max_width=w - 40, where=meta)
        c.text(x + 20, y + 116, blurb, REGULAR, 12.5, BODY, anchor="la", max_width=w - 40,
               where=blurb)
        c.button((x + 20, y + card_h - 66, x + w - 20, y + card_h - 20), button,
                 "primary" if primary else "ghost")

    y2 = y + card_h + GAP
    c.card((CONTENT_X, y2, CONTENT_X + CONTENT_W, y2 + 84))
    c.draw.ellipse(((CONTENT_X + 36) * SS, (y2 + 35) * SS, (CONTENT_X + 52) * SS, (y2 + 51) * SS),
                   fill=col(mix(CARD, HOT, 0.3)), outline=col(HOT), width=max(1, SS))
    c.text(CONTENT_X + 66, y2 + 31, "LeonidaTrainer.asi is not in this folder yet", MEDIUM, 13.0,
           TEXT, anchor="lm", max_width=CONTENT_W - 280, where="trainer state")
    c.text(CONTENT_X + 66, y2 + 55, "The install writes the .asi and LeonidaTrainer-version.txt.",
           REGULAR, 11.5, DIM, anchor="lm", max_width=CONTENT_W - 280, where="trainer state note")
    c.button((CONTENT_X + CONTENT_W - 152, y2 + 24, CONTENT_X + CONTENT_W - 20, y2 + 60),
             "Folder", "ghost", size=12.5)

    y3 = y2 + 84 + GAP
    write_h = 96.0
    c.card((CONTENT_X, y3, CONTENT_X + CONTENT_W, y3 + write_h))
    c.caps(CONTENT_X + 20, y3 + 20, "WHAT GETS WRITTEN")
    for index, (file, note) in enumerate([
        ("LeonidaTrainer.asi", "the trainer itself, 400 KB or so"),
        ("LeonidaTrainer-version.txt", "the build in place, read back by the Finish page"),
        ("LeonidaTrainer.asi.bak", "only when an older copy is replaced"),
    ]):
        yy = y3 + 44 + index * 20
        c.text(CONTENT_X + 20, yy, file, MEDIUM, 11.5, TEXT, anchor="lm")
        offset = c.measure(file, MEDIUM, 11.5) + 10
        c.text(CONTENT_X + 20 + offset, yy, "· " + note, REGULAR, 11.5, DIM, anchor="lm",
               max_width=CONTENT_W - 60 - offset, where=note)

    y4 = y3 + write_h + GAP
    c.caps(CONTENT_X, y4 + 8, "IN GAME", DIM)
    x = CONTENT_X + 84
    for key, what in [("F7", "open the menu"), ("F3", "search it"), ("Ctrl+Shift+N", "noclip")]:
        key_w = c.measure(key, MEDIUM, 11.5) + 16
        c.rect((x, y4 - 3, x + key_w, y4 + 19), INK, 6, LINE, 1.0)
        c.text(x + key_w / 2, y4 + 8, key, MEDIUM, 11.5, TEXT, anchor="mm")
        x += key_w + 8
        x += c.text(x, y4 + 8, what, REGULAR, 11.5, DIM, anchor="lm") + 18

    toast(c, "Offline build installed", "LeonidaTrainer.asi v1.5.1 · 412 KB", OK)
    footer(c, "Bundled build is the safest choice — no internet needed.", HOT, "Back", "Continue",
           progress=2)


# ---------------------------------------------------------------- page 4: mods


def scene_mods(c: Canvas, logo, art):
    background(c)
    app_bar(c, logo)
    sidebar(c, 3,
            [("done", MINT), ("part", WARN), ("done", MINT), ("active", HOT), ("todo", DIM)],
            "2 of 3 checks ready", "trainer v1.5.1 installed")
    y = page_tag(c, 3, BAR_H + 28)
    c.text(CONTENT_X, y, "Community mods", SEMIBOLD, SIZES["h1"], TEXT, anchor="la")
    refresh_w = 92.0
    c.button((CONTENT_X + CONTENT_W - refresh_w, y - 4, CONTENT_X + CONTENT_W, y + 30),
             "Refresh", "ghost", size=12.5)
    count_w = c.chip(0, 0, "1 of 4 installed", MINT, height=24.0, size=11.0, dot=True)
    c.chip(CONTENT_X + CONTENT_W - refresh_w - 8 - count_w, y + 1, "1 of 4 installed", MINT,
           height=24.0, size=11.0, dot=True)
    c.text(CONTENT_X, y + 40, "Optional. Each one comes from its author's own GitHub release, into "
           "the launcher's mods folder. Nothing is bundled here.", REGULAR, SIZES["body"], BODY,
           anchor="la", max_width=CONTENT_W, where="mods intro")
    y += 70

    mods = [
        ("GrandTheftMenu", "APOTHEKKER", "Menu with vehicles, weapons, money and missions.",
         "ready · F5 opens it", "Install", MINT),
        ("Leonida Map Tracker", "Dimouch-Mod", "Collectible markers on the map with routes.",
         "needs ViceHook", "Install", SUN),
        ("Real Car Logos", "robin00795", "Real badges and real vehicle names in 13 languages.",
         "ready · runs its own installer", "Install", (176, 140, 255)),
        ("Persistent Bodyguard", "affifuddin-hazam", "Up to 7 bodyguards that stay hired.",
         "needs ViceHook", "Install", SUN),
    ]
    for index, (name, author, blurb, state, button, color) in enumerate(mods):
        height = 92.0
        c.card((CONTENT_X, y, CONTENT_X + CONTENT_W, y + height))
        c.tile((CONTENT_X + 16, y + 16, CONTENT_X + 76, y + 76), name, color,
               art.get(name))
        c.text(CONTENT_X + 92, y + 32, name, MEDIUM, 13.5, TEXT, anchor="lm",
               max_width=CONTENT_W - 400, where=name)
        author_w = c.measure(name, MEDIUM, 13.5) + 10
        c.text(CONTENT_X + 92 + author_w, y + 32, f"by {author}", REGULAR, 11.5, DIM, anchor="lm")
        c.text(CONTENT_X + 92, y + 54, blurb, REGULAR, 12.0, BODY, anchor="lm",
               max_width=CONTENT_W - 400, where=blurb)
        c.text(CONTENT_X + 92, y + 74, state, REGULAR, 11.0, color, anchor="lm",
               max_width=CONTENT_W - 400, where=state)
        c.button((CONTENT_X + CONTENT_W - 116, y + 28, CONTENT_X + CONTENT_W - 16, y + 64),
                 button, "ghost")
        y += height + 10

    y += 4
    banner_h = 60.0
    c.rect((CONTENT_X, y, CONTENT_X + CONTENT_W, y + banner_h), mix(CARD, SUN, 0.08), 12,
           mix(LINE, SUN, 0.45), 1.0)
    c.text(CONTENT_X + 18, y + banner_h / 2, "Two mods need ViceHook 0.10+ in the mods folder.",
           REGULAR, 12.0, mix(TEXT, SUN, 0.35), anchor="lm")
    c.button((CONTENT_X + CONTENT_W - 150, y + 12, CONTENT_X + CONTENT_W - 16, y + 44),
             "Install ViceHook", "ghost", size=12.5)
    footer(c, "Optional page — the trainer works without any of these.", HOT, "Back", "Continue",
           progress=3)


# ---------------------------------------------------------------- page 5: finish


def scene_done(c: Canvas, logo):
    background(c)
    app_bar(c, logo)
    sidebar(c, 4,
            [("done", MINT), ("part", WARN), ("done", MINT), ("done", MINT), ("active", HOT)],
            "2 of 3 checks ready", "trainer v1.5.1 installed")
    y = page_head(c, 4, "You are ready",
                  "Read from the disk just now, not remembered from an earlier page. Start the game "
                  "through your launcher and press F7.")

    hero_h = 190.0
    c.card((CONTENT_X, y, CONTENT_X + CONTENT_W, y + hero_h), accent=OK)
    cx, cy = CONTENT_X + 68, y + hero_h / 2
    for ring in (1, 2, 3):
        r = (33 + ring * 6) * SS
        c.draw.ellipse((cx * SS - r, cy * SS - r, cx * SS + r, cy * SS + r),
                       outline=col(OK, 26), width=max(1, round(1.0 * SS)))
    c.draw.ellipse(((cx - 34) * SS, (cy - 34) * SS, (cx + 34) * SS, (cy + 34) * SS),
                   fill=col(mix(CARD, OK, 0.18)), outline=col(mix(OK, CARD, 0.3)), width=2 * SS)
    c.draw.line(((cx - 14) * SS, (cy + 1) * SS, (cx - 3) * SS, (cy + 12) * SS), fill=col(OK),
                width=4 * SS)
    c.draw.line(((cx - 3) * SS, (cy + 12) * SS, (cx + 16) * SS, (cy - 13) * SS), fill=col(OK),
                width=4 * SS)
    c.text(CONTENT_X + 128, y + 46, "LeonidaTrainer.asi v1.5.1", SEMIBOLD, 18.0, TEXT, anchor="lm")
    c.text(CONTENT_X + 128, y + 70, "412 KB · installed just now", REGULAR, 12.0, DIM, anchor="lm")
    checks = [
        ("Trainer", "v1.5.1 · 412 KB", True),
        ("ASI loader", "dinput8.dll", True),
        ("Visual C++ runtime", "missing", False),
        ("ViceHook", "not installed · optional", False),
    ]
    for index, (label, value, ok) in enumerate(checks):
        column = index % 2
        row = index // 2
        x = CONTENT_X + 128 + column * 320
        yy = y + 108 + row * 30
        color = OK if ok else WARN
        c.draw.ellipse((x * SS, (yy - 4) * SS, (x + 9) * SS, (yy + 5) * SS),
                       fill=col(mix(color, CARD, 0.15)), outline=col(color), width=max(1, SS))
        c.text(x + 19, yy, label, MEDIUM, 12.0, BODY, anchor="lm")
        c.text(x + 19 + c.measure(label, MEDIUM, 12.0) + 8, yy, value, REGULAR, 12.0, DIM, anchor="lm",
               max_width=300, where=f"{label} value")

    y2 = y + hero_h + GAP
    c.card((CONTENT_X, y2, CONTENT_X + CONTENT_W, y2 + 104))
    c.caps(CONTENT_X + 20, y2 + 20, "IN GAME")
    x = CONTENT_X + 20
    for key, what in [("F7", "open the menu"), ("F3", "search it"), ("Ctrl+Shift+N", "noclip"),
                      ("Esc", "back one page")]:
        key_w = c.measure(key, MEDIUM, 11.5) + 16
        c.rect((x, y2 + 42, x + key_w, y2 + 64), INK, 6, LINE, 1.0)
        c.text(x + key_w / 2, y2 + 53, key, MEDIUM, 11.5, TEXT, anchor="mm")
        x += key_w + 8
        x += c.text(x, y2 + 53, what, REGULAR, 11.5, DIM, anchor="lm") + 16
    c.text(CONTENT_X + 20, y2 + 84,
           "Settings: %LOCALAPPDATA%\\Leonida Trainer\\LeonidaTrainer.ini", REGULAR, 11.0, DIM,
           anchor="lm")

    y3 = y2 + 104 + GAP
    c.card((CONTENT_X, y3, CONTENT_X + CONTENT_W, y3 + 96))
    c.caps(CONTENT_X + 20, y3 + 20, "KEEP IT CURRENT")
    c.text(CONTENT_X + 20, y3 + 48,
           "The setup checks this project's releases when it opens and offers an update in the top "
           "bar.", REGULAR, 12.0, BODY, anchor="lm", max_width=CONTENT_W - 40, where="keep current")
    c.text(CONTENT_X + 20, y3 + 72,
           "The trainer itself redraws its menu from LeonidaTrainer.ini — nothing to re-install for "
           "a settings change.", REGULAR, 11.5, DIM, anchor="lm", max_width=CONTENT_W - 40,
           where="keep current note")

    y4 = y3 + 96 + GAP
    labels = ["Game folder", "Settings folder", "Mods folder", "Probe report", "Setup log"]
    x = CONTENT_X
    for label in labels:
        w = c.measure(label, MEDIUM, 12.0) + 30
        c.button((x, y4, x + w, y4 + 36), label, "quiet", size=12.0)
        x += w + 8
    footer(c, "Everything is installed. Close this window and start the game.", HOT, "Back", "Close",
           progress=4)


# ---------------------------------------------------------------- main


def load_logo() -> Image.Image | None:
    path = ROOT / "assets" / "logo.png"
    if not path.is_file():
        return None
    return Image.open(path).convert("RGBA")


def load_art() -> dict[str, Image.Image]:
    wanted = {
        "GrandTheftMenu": "grandtheftmenu.png",
        "Leonida Map Tracker": "leonida-map-tracker.png",
        "Real Car Logos": "real-car-logos.png",
        "Persistent Bodyguard": "persistent-bodyguard.png",
    }
    art: dict[str, Image.Image] = {}
    for name, file in wanted.items():
        path = ROOT / "assets" / "mods" / file
        if path.is_file():
            art[name] = Image.open(path).convert("RGBA")
    return art


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    logo = load_logo()
    art = load_art()
    scenes = [
        ("setup-1-folder", lambda c: scene_folder(c, logo)),
        ("setup-2-checks", lambda c: scene_checks(c, logo)),
        ("setup-3-trainer", lambda c: scene_trainer(c, logo)),
        ("setup-4-mods", lambda c: scene_mods(c, logo, art)),
        ("setup-5-done", lambda c: scene_done(c, logo)),
    ]
    for name, draw in scenes:
        PROBLEMS.clear()
        canvas = Canvas(W, H)
        draw(canvas)
        out = canvas.img.resize((W, H), Image.LANCZOS)
        path = OUT / f"{name}.png"
        out.save(path)
        print(f"wrote {path.relative_to(ROOT)}")
        for problem in PROBLEMS:
            print(f"  ! {problem}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
