#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render layout previews of the Leonida Trainer setup, without Windows.

``installer/src/main.rs`` is an egui app. This script draws the same screens with the same palette,
the same fonts, the same paddings and the same strings, so the pictures in ``docs/images`` show the
real structure and proportions of the launcher:

    sidebar (wordmark, sections, community and version cards) · page (title, notice, panels)
    status strip · bottom bar (state, main action)

The shell is modelled on a game launcher: one flat panel of sections on the left, a content column
with a big title, and the primary action pinned to the bottom bar.

    python3 tools/preview_setup.py       # writes docs/images/setup-*.png

The renderer also checks itself: every string is measured with the font that draws it, and a line
that would run past the card or column it belongs to is reported instead of being silently clipped.
Keep this file in step with ``main.rs`` — same headings, same button labels, same order.
"""

from __future__ import annotations

import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"
FONTS = ROOT / "tools" / "fonts"

# The faces `main.rs` embeds: Inter for text, Orbitron for the wordmark and the numbers.
REGULAR = str(FONTS / "Inter-Regular.ttf")
MEDIUM = str(FONTS / "Inter-Medium.ttf")
SEMIBOLD = str(FONTS / "Inter-SemiBold.ttf")
DISPLAY = str(FONTS / "Orbitron.ttf")
MONO = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

SS = 2  # render at 2x and shrink at the end, so hairlines and small text stay crisp

# ---------------------------------------------------------------- palette (same values as main.rs)

INK = (9, 9, 10)
PANEL = (14, 14, 15)
CARD = (21, 21, 23)
CARD_HI = (31, 31, 35)
LINE = (39, 39, 44)
TEXT = (245, 245, 246)
BODY = (168, 168, 175)
DIM = (117, 117, 123)
ORANGE = (255, 118, 38)
HOT = (255, 77, 126)
SUN = (255, 168, 76)
GREEN = (72, 210, 130)
WARN = (240, 178, 74)
ERR = (235, 90, 95)
VIOLET = (139, 110, 255)
BLUE = (56, 132, 255)

# ---------------------------------------------------------------- geometry (same as main.rs)

W, H = 1180, 760
SIDE = 236.0          # section panel
FOOT = 64.0           # bottom bar
STRIP = 30.0          # status strip inside the content column
PADX = 34.0
CX = SIDE + PADX      # left edge of the content column
CW = W - CX - PADX    # content width
CARD_R = 12.0
GAP = 14.0

SIZES = {
    "word": 21.0,
    "h1": 25.0,
    "h2": 17.0,
    "h3": 15.0,
    "body": 13.5,
    "small": 12.5,
    "tiny": 11.5,
    "caps": 10.0,
    "button": 13.0,
    "mono": 12.0,
}

PROBLEMS: list[str] = []

# The content column has to stop clear of the status strip: nothing may run under it.
FLOOR = H - FOOT - STRIP - 6


def guard(y: float, where: str):
    if y > FLOOR:
        PROBLEMS.append(f"{where}: content runs to {y:.0f} px, the floor is {FLOOR:.0f} px")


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

    def line(self, a, b, color, width=1.0, alpha=255):
        self.draw.line((a[0] * SS, a[1] * SS, b[0] * SS, b[1] * SS), fill=col(color, alpha),
                       width=max(1, round(width * SS)))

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

    def caps(self, x, y, text, color=DIM, size=SIZES["caps"], max_width=None, where=""):
        """Small letter-spaced label, the way the app draws section eyebrows."""
        spacing = 1.0
        total = sum(self.measure(ch, SEMIBOLD, size) + spacing for ch in text) - spacing
        if max_width is not None and total > max_width:
            PROBLEMS.append(f"{where or text}: eyebrow {total:.0f} px > {max_width:.0f} px")
        cx = x
        for ch in text:
            self.draw.text(
                (cx * SS, y * SS), ch, font=self.font(SEMIBOLD, size), fill=col(color), anchor="la"
            )
            cx += self.measure(ch, SEMIBOLD, size) + spacing
        return total

    # -- components
    def card(self, box, accent=None, fill=CARD, radius=CARD_R):
        self.rect(box, fill, radius, mix(LINE, accent, 0.5) if accent else LINE, 1.0)

    def chip(self, x, y, text, color=TEXT, height=22.0, size=SIZES["tiny"], dot=False, font_path=MEDIUM):
        w = self.measure(text, font_path, size) + (28 if dot else 18)
        box = (x, y, x + w, y + height)
        self.rect(box, mix(CARD, color, 0.14), height / 2, mix(LINE, color, 0.45), 1.0)
        if dot:
            cy = y + height / 2
            self.draw.ellipse(((x + 10) * SS, (cy - 3) * SS, (x + 16) * SS, (cy + 3) * SS), fill=col(color))
        self.text(x + (19 if dot else 9), y + height / 2, text, font_path, size, color, anchor="lm",
                  max_width=w - 6, where=text)
        return w

    def button(self, box, label, style="ghost", enabled=True, size=SIZES["button"]):
        x0, y0, x1, y1 = box
        h = y1 - y0
        radius = min(9.0, h / 2)
        width = self.measure(label, SEMIBOLD, size) + 30
        if x1 - x0 < width - 6:
            PROBLEMS.append(f"button '{label}': {width:.0f} px needed, {x1 - x0:.0f} px given")
        if style == "primary":
            fill = ORANGE if enabled else (44, 36, 30)
            self.rect(box, fill, radius)
            color = (18, 12, 8) if enabled else (140, 118, 104)
        elif style == "ghost":
            self.rect(box, CARD_HI if enabled else CARD, radius, LINE, 1.0)
            color = TEXT if enabled else DIM
        else:  # quiet
            self.rect(box, None, radius, LINE if enabled else mix(LINE, CARD, 0.5), 1.0)
            color = BODY if enabled else DIM
        self.text((x0 + x1) / 2, (y0 + y1) / 2 + 0.5, label, SEMIBOLD, size, color, anchor="mm",
                  where=label)

    def link(self, x, y, label, color=BODY, size=SIZES["small"], anchor="lm"):
        return self.text(x, y, label, MEDIUM, size, color, anchor=anchor, where=label)

    def keycap(self, x, y, key, height=22.0):
        w = self.measure(key, MEDIUM, 11.0) + 16
        self.rect((x, y, x + w, y + height), INK, 5, LINE, 1.0)
        self.text(x + w / 2, y + height / 2, key, MEDIUM, 11.0, TEXT, anchor="mm")
        return w

    def tile(self, box, kind, color, art=None, label=""):
        """The 32 px square at the head of a row: a number, a tick, a bang or the mod's art."""
        x0, y0, x1, y1 = box
        if art is not None:
            self.rect(box, CARD, 8, mix(LINE, color, 0.5), 1.0)
            pic = art.copy().convert("RGB").resize(
                (int((x1 - x0 - 3) * SS), int((y1 - y0 - 3) * SS)), Image.LANCZOS
            )
            self.img.paste(pic, (int((x0 + 1.5) * SS), int((y0 + 1.5) * SS)))
            return
        self.rect(box, mix(CARD, color, 0.16), 8, mix(LINE, color, 0.45), 1.0)
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        if kind == "num":
            self.text(cx, cy + 0.5, label, SEMIBOLD, 13.0, color, anchor="mm")
        elif kind == "tick":
            self.line((cx - 6, cy), (cx - 1.5, cy + 5), color, 2.0)
            self.line((cx - 1.5, cy + 5), (cx + 6.5, cy - 5.5), color, 2.0)
        elif kind == "bang":
            self.text(cx, cy, "!", SEMIBOLD, 15.0, color, anchor="mm")
        elif kind == "cross":
            self.line((cx - 5, cy - 5), (cx + 5, cy + 5), color, 2.0)
            self.line((cx - 5, cy + 5), (cx + 5, cy - 5), color, 2.0)


# ---------------------------------------------------------------- icons (drawn, no icon font)

def icon(c: Canvas, name: str, x: float, y: float, size: float, color, alpha=255):
    """Line icons for the section list. `x, y` is the top-left of a `size` box."""
    s = size
    def L(a, b, w=1.6):
        c.line((a[0], a[1]), (b[0], b[1]), color, w, alpha)

    if name == "play":
        pts = [(x + s * 0.24, y + s * 0.16), (x + s * 0.84, y + s * 0.5), (x + s * 0.24, y + s * 0.84)]
        c.draw.polygon([(p[0] * SS, p[1] * SS) for p in pts], fill=col(color, alpha))
    elif name == "folder":
        L((x + s * 0.16, y + s * 0.30), (x + s * 0.44, y + s * 0.30))
        L((x + s * 0.16, y + s * 0.30), (x + s * 0.16, y + s * 0.76))
        L((x + s * 0.16, y + s * 0.76), (x + s * 0.84, y + s * 0.76))
        L((x + s * 0.84, y + s * 0.76), (x + s * 0.84, y + s * 0.42))
        L((x + s * 0.44, y + s * 0.42), (x + s * 0.84, y + s * 0.42))
        L((x + s * 0.44, y + s * 0.30), (x + s * 0.44, y + s * 0.42))
    elif name == "shield":
        L((x + s * 0.5, y + s * 0.16), (x + s * 0.82, y + s * 0.30))
        L((x + s * 0.5, y + s * 0.16), (x + s * 0.18, y + s * 0.30))
        L((x + s * 0.18, y + s * 0.30), (x + s * 0.20, y + s * 0.62))
        L((x + s * 0.82, y + s * 0.30), (x + s * 0.80, y + s * 0.62))
        L((x + s * 0.20, y + s * 0.62), (x + s * 0.5, y + s * 0.86))
        L((x + s * 0.80, y + s * 0.62), (x + s * 0.5, y + s * 0.86))
    elif name == "download":
        L((x + s * 0.5, y + s * 0.16), (x + s * 0.5, y + s * 0.62))
        L((x + s * 0.32, y + s * 0.46), (x + s * 0.5, y + s * 0.64))
        L((x + s * 0.68, y + s * 0.46), (x + s * 0.5, y + s * 0.64))
        L((x + s * 0.18, y + s * 0.80), (x + s * 0.82, y + s * 0.80))
    elif name == "grid":
        for dx in (0.16, 0.54):
            for dy in (0.16, 0.54):
                c.rect((x + s * dx, y + s * dy, x + s * (dx + 0.30), y + s * (dy + 0.30)),
                       None, 2, color, 1.4)
    elif name == "console":
        L((x + s * 0.20, y + s * 0.34), (x + s * 0.46, y + s * 0.50))
        L((x + s * 0.46, y + s * 0.50), (x + s * 0.20, y + s * 0.66))
        L((x + s * 0.54, y + s * 0.68), (x + s * 0.82, y + s * 0.68))


# ---------------------------------------------------------------- shared chrome


def background(c: Canvas):
    c.vgradient((0, 0, W, H), (13, 13, 14), INK)
    # One warm light behind the top of the content column, the way the launcher's hero catches it.
    c.glow(CX + CW * 0.55, -180, 620, ORANGE, peak=14)
    c.glow(W * 0.02, H, 300, HOT, peak=8)


NAV = [
    ("play", "Play", "state of the install"),
    ("setup", "Setup", "the game folder"),
    ("runtimes", "Runtimes", "loaders and runtime"),
    ("trainer", "Trainer", "install or update"),
    ("mods", "Mods", "optional extras"),
    ("console", "Console", "what the setup did"),
]

# One drawn icon per section, named the way `icon()` knows it.
ICON = {"play": "play", "setup": "folder", "runtimes": "shield", "trainer": "download",
        "mods": "grid", "console": "console"}


def sidebar(c: Canvas, active: str, states: dict[str, str], badges: dict[str, int],
            version="1.6.0", update=None, logo: Image.Image | None = None):
    c.rect((0, 0, SIDE, H), PANEL)
    c.line((SIDE, 0), (SIDE, H), LINE)

    # wordmark, stacked like a launcher's: name, then the product line in the accent, then a pill
    if logo is not None:
        side = 26
        face = logo.copy().convert("RGBA").resize((side * SS, side * SS), Image.LANCZOS)
        c.img.paste(face, (int((SIDE - 20 - side) * SS), int(26 * SS)), face)
    c.text(20, 26, "LEONIDA", DISPLAY, SIZES["word"], TEXT, anchor="la")
    c.caps(21, 52, "TRAINER", ORANGE, size=10.5)
    label = f"SETUP v{version}"
    w = c.measure(label, SEMIBOLD, 9.5) + 16
    c.rect((20, 70, 20 + w, 88), mix(PANEL, ORANGE, 0.16), 9, mix(LINE, ORANGE, 0.45), 1.0)
    c.text(20 + w / 2, 79, label, SEMIBOLD, 9.5, mix(TEXT, ORANGE, 0.55), anchor="mm")

    # sections
    y = 118.0
    for key, title, note in NAV:
        is_active = key == active
        box = (10, y, SIDE - 10, y + 46)
        if is_active:
            c.rect(box, (31, 31, 35), 10)
            c.rect((10, y + 13, 12.5, y + 33), ORANGE, 2)
        ink = TEXT if is_active else BODY
        icon(c, ICON[key], 26, y + 13, 20, ORANGE if is_active else DIM)
        c.text(56, y + 17, title, SEMIBOLD if is_active else MEDIUM, 13.5, ink, anchor="lm",
               max_width=SIDE - 130, where=title)
        c.text(56, y + 33, note, REGULAR, 10.5, DIM if not is_active else mix(DIM, TEXT, 0.4),
               anchor="lm", max_width=SIDE - 130, where=note)
        state = states.get(key, "todo")
        if key in badges and badges[key] > 0:
            bw = 20.0
            c.rect((SIDE - 24 - bw, y + 13, SIDE - 24, y + 33), mix(CARD, ORANGE, 0.22), 9,
                   mix(LINE, ORANGE, 0.5), 1.0)
            c.text(SIDE - 24 - bw / 2, y + 23, str(badges[key]), SEMIBOLD, 10.5, ORANGE, anchor="mm")
        elif state == "done":
            c.draw.ellipse(((SIDE - 30) * SS, (y + 20) * SS, (SIDE - 22) * SS, (y + 28) * SS),
                           fill=col(GREEN))
        elif state == "part":
            c.draw.ellipse(((SIDE - 30) * SS, (y + 20) * SS, (SIDE - 22) * SS, (y + 28) * SS),
                           fill=col(WARN))
        y += 46 + 2

    # community cards and the version card, pinned to the floor of the panel
    cards = [
        ("Star on GitHub", "source, issues, ideas", VIOLET),
        ("All releases", "changelog and old builds", BLUE),
    ]
    bottom = H - FOOT - 14
    ver_h = 46.0
    # the two community cards sit above the version card, in the order they are worth reading
    y = bottom - ver_h - 8 - 48 * 2 - 8
    for title, note, color in cards:
        c.rect((10, y, SIDE - 10, y + 48), mix(color, INK, 0.22), 11, mix(color, TEXT, 0.22), 1.0)
        c.line((20, y + 1), (SIDE - 22, y + 1), (255, 255, 255), 1.0, 40)
        c.text(22, y + 18, title, SEMIBOLD, 12.0, (255, 255, 255), anchor="lm", max_width=SIDE - 60,
               where=title)
        c.text(22, y + 34, note, REGULAR, 10.5, mix(color, (255, 255, 255), 0.72), anchor="lm",
               max_width=SIDE - 44, where=note)
        y += 48 + 8

    c.rect((10, bottom - ver_h, SIDE - 10, bottom), INK, 11, LINE, 1.0)
    c.text(22, bottom - ver_h / 2, f"v{version}", SEMIBOLD, 12.0, TEXT, anchor="lm")
    if update:
        c.text(SIDE - 22, bottom - ver_h / 2, f"Update {update}", SEMIBOLD, 11.0, ORANGE, anchor="rm",
               where="update")
    else:
        c.text(SIDE - 22, bottom - ver_h / 2, "Check updates", MEDIUM, 11.0, BODY, anchor="rm",
               where="check updates")


def status_strip(c: Canvas, items: list[tuple[str, tuple]]):
    """The small state line above the bottom bar: dots and facts, the way a launcher sums itself up."""
    y = H - FOOT - STRIP
    c.line((CX, y), (W - PADX, y), LINE)
    x = CX
    for label, color in items:
        c.draw.ellipse((x * SS, (y + STRIP / 2 - 3) * SS, (x + 6) * SS, (y + STRIP / 2 + 3) * SS),
                       fill=col(color))
        x += 12
        x += c.text(x, y + STRIP / 2, label, REGULAR, 11.0, mix(DIM, TEXT, 0.35), anchor="lm") + 18
    c.text(W - PADX, y + STRIP / 2, "single-player · offline", REGULAR, 11.0, mix(DIM, TEXT, 0.2),
           anchor="rm")


def bottom_bar(c: Canvas, status: str, color, cta: str, cta_enabled=True, back=None, link="Setup log"):
    top = H - FOOT
    c.rect((0, top, W, H), PANEL)
    c.line((0, top), (W, top), LINE)
    cy = top + FOOT / 2
    c.draw.ellipse((20 * SS, (cy - 4) * SS, 28 * SS, (cy + 4) * SS), fill=col(color))
    c.text(38, cy, status, REGULAR, 12.5, BODY, anchor="lm", max_width=W - 520, where=status)

    right = W - 22
    cta_w = max(132.0, c.measure(cta, SEMIBOLD, SIZES["button"]) + 46)
    c.button((right - cta_w, cy - 20, right, cy + 20), cta, "primary", enabled=cta_enabled)
    if back:
        back_w = max(84.0, c.measure(back, SEMIBOLD, SIZES["button"]) + 30)
        c.button((right - cta_w - 10 - back_w, cy - 20, right - cta_w - 10, cy + 20), back, "ghost")
        right -= cta_w + 10 + back_w
    else:
        right -= cta_w
    if link:
        c.text(right - 18, cy, link, MEDIUM, 11.5, BODY, anchor="rm", where=link)


def toast(c: Canvas, text: str, sub: str, color=GREEN):
    w, h = 300.0, 62.0
    x1, y1 = W - 22, H - FOOT - STRIP - 16
    box = (x1 - w, y1 - h, x1, y1)
    c.rect(box, mix(CARD, color, 0.08), 11, mix(LINE, color, 0.5), 1.0)
    c.rect((box[0], box[1] + 10, box[0] + 3, box[3] - 10), color, 2)
    cx, cy = box[0] + 30, box[1] + 34
    c.draw.ellipse(((cx - 12) * SS, (cy - 12) * SS, (cx + 12) * SS, (cy + 12) * SS),
                   fill=col(mix(CARD, color, 0.22)), outline=col(color), width=max(1, SS))
    if color == ERR:
        c.text(cx, cy - 1, "!", SEMIBOLD, 13.0, color, anchor="mm")
    else:
        c.line((cx - 5, cy), (cx - 1, cy + 4), color, 2.0)
        c.line((cx - 1, cy + 4), (cx + 6, cy - 4), color, 2.0)
    c.text(box[0] + 52, box[1] + 24, text, MEDIUM, 12.5, TEXT, anchor="lm", max_width=w - 68, where=text)
    c.text(box[0] + 52, box[1] + 42, sub, REGULAR, 11.0, DIM, anchor="lm", max_width=w - 68, where=sub)


# ---------------------------------------------------------------- page furniture


def page_head(c: Canvas, eyebrow: str, title: str, sub: str, accent=ORANGE, action=None):
    """Title column: eyebrow, the question the page answers, one line of context, an optional link."""
    y = 30.0
    c.caps(CX, y, eyebrow, mix(DIM, accent, 0.5), size=10.0, max_width=CW - 200, where=eyebrow)
    y += 18
    c.text(CX, y, title, SEMIBOLD, SIZES["h1"], TEXT, anchor="la", max_width=CW - 210, where=title)
    if action:
        label, style = action
        w = c.measure(label, SEMIBOLD, 12.0) + 30
        c.button((CX + CW - w, y - 2, CX + CW, y + 30), label, style, size=12.0)
    c.text(CX, y + 38, sub, REGULAR, SIZES["body"], BODY, anchor="la", max_width=CW, where=sub)
    return y + 38 + 26  # first card top


def notice(c: Canvas, y: float, text: str, action: str | None = None, color=HOT,
           closable: bool = True) -> float:
    """The banner a launcher puts at the top of a page when something is missing."""
    h = 54.0
    c.rect((CX, y, CX + CW, y + h), mix(CARD, color, 0.10), 10, mix(LINE, color, 0.5), 1.0)
    cx, cy = CX + 28, y + h / 2
    c.draw.ellipse(((cx - 10) * SS, (cy - 10) * SS, (cx + 10) * SS, (cy + 10) * SS),
                   fill=col(mix(CARD, color, 0.3)), outline=col(color), width=max(1, SS))
    c.text(cx, cy - 1, "!", SEMIBOLD, 12.0, color, anchor="mm")
    width = CW - (250 if action else 90)
    c.text(CX + 50, cy, text, REGULAR, 12.5, mix(TEXT, color, 0.18), anchor="lm", max_width=width,
           where=text)
    # the close mark sits at the very edge; the action moves in beside it
    right = CX + CW - 14
    if closable:
        arm = 5.0
        x = right - 13
        c.draw.line(((x - arm) * SS, (cy - arm) * SS, (x + arm) * SS, (cy + arm) * SS),
                    fill=col(DIM), width=max(1, int(1.6 * SS)))
        c.draw.line(((x - arm) * SS, (cy + arm) * SS, (x + arm) * SS, (cy - arm) * SS),
                    fill=col(DIM), width=max(1, int(1.6 * SS)))
        right -= 30
    if action:
        w = c.measure(action, SEMIBOLD, 12.0) + 28
        c.button((right - w, cy - 15, right, cy + 15), action, "ghost", size=12.0)
    return y + h + GAP


def rows_card(c: Canvas, y: float, eyebrow: str, rows: list[dict], footer: str | None = None) -> float:
    """A panel of rows: 32 px tile, a title and a note, an action on the right, a hairline between.

    This is the shape the whole setup is built from — one row per decision, one action per row.
    """
    head = 40.0
    row_h = 64.0
    tail = 26.0 if footer else 6.0
    h = head + row_h * len(rows) + tail
    c.card((CX, y, CX + CW, y + h))
    c.caps(CX + 20, y + 15, eyebrow, DIM)
    ry = y + head - 4
    for index, row in enumerate(rows):
        color = row.get("color", ORANGE)
        c.tile((CX + 20, ry + 16, CX + 52, ry + 48), row.get("kind", "num"), color,
               row.get("art"), row.get("num", ""))
        title = row["title"]
        c.text(CX + 68, ry + 25, title, MEDIUM, 13.5, TEXT, anchor="lm", max_width=CW - 320,
               where=title)
        note = row.get("note", "")
        if note:
            c.text(CX + 68, ry + 43, note, REGULAR, 11.5, DIM, anchor="lm", max_width=CW - 320,
                   where=note)
        action = row.get("action")
        if action:
            label, style, enabled = action
            w = max(96.0, c.measure(label, SEMIBOLD, 12.0) + 30)
            c.button((CX + CW - 20 - w, ry + 16, CX + CW - 20, ry + 48), label, style, enabled=enabled,
                     size=12.0)
        elif row.get("value"):
            value = row["value"]
            w = c.measure(value, MEDIUM, 11.5) + 26
            c.chip(CX + CW - 20 - w, ry + 21, value, color, height=22.0, size=11.5, dot=True)
        if index < len(rows) - 1:
            c.line((CX + 20, ry + row_h), (CX + CW - 20, ry + row_h), LINE)
        ry += row_h
    if footer:
        c.text(CX + 20, ry + 8, footer, REGULAR, 11.5, DIM, anchor="lm", max_width=CW - 40,
               where=footer)
    guard(y + h, "rows_card")
    return y + h + GAP


# ---------------------------------------------------------------- page: play


def scene_play(c: Canvas, logo, art):
    background(c)
    sidebar(c, "play",
            {"play": "active", "setup": "done", "runtimes": "part", "trainer": "done", "mods": "part",
             "console": "todo"},
            {}, logo=logo)
    y = page_head(c, "PLAY", "Ready to play",
                  "Read from the disk just now — not remembered from an earlier page. Start the game "
                  "through your launcher and press F7.", accent=GREEN)

    hero_h = 176.0
    c.card((CX, y, CX + CW, y + hero_h), accent=GREEN)
    # the state mark, with the halo the overlay uses on a selected row
    mx, my = CX + 62, y + hero_h / 2
    for ring in (1, 2, 3):
        r = (30 + ring * 7) * SS
        c.draw.ellipse((mx * SS - r, my * SS - r, mx * SS + r, my * SS + r),
                       outline=col(GREEN, 24), width=max(1, SS))
    c.draw.ellipse(((mx - 30) * SS, (my - 30) * SS, (mx + 30) * SS, (my + 30) * SS),
                   fill=col(mix(CARD, GREEN, 0.16)), outline=col(mix(GREEN, CARD, 0.3)), width=2 * SS)
    c.line((mx - 12, my + 1), (mx - 2, my + 11), GREEN, 4.0)
    c.line((mx - 2, my + 11), (mx + 14, my - 11), GREEN, 4.0)

    c.text(CX + 118, y + 36, "LeonidaTrainer.asi v1.6.0", SEMIBOLD, 18.0, TEXT, anchor="lm")
    c.text(CX + 118, y + 58, "412 KB · installed just now", REGULAR, 11.5, DIM, anchor="lm")

    checks = [
        ("Trainer", "v1.6.0", True),
        ("ASI loader", "dinput8.dll", True),
        ("Visual C++ runtime", "missing", False),
        ("ViceHook", "optional", False),
    ]
    for index, (label, value, ok) in enumerate(checks):
        column, row = index % 2, index // 2
        x = CX + 118 + column * 250
        yy = y + 92 + row * 28
        color = GREEN if ok else WARN
        c.draw.ellipse((x * SS, (yy - 4) * SS, (x + 9) * SS, (yy + 5) * SS),
                       fill=col(mix(color, CARD, 0.2)), outline=col(color), width=max(1, SS))
        c.text(x + 18, yy, label, MEDIUM, 11.5, BODY, anchor="lm")
        c.text(x + 18 + c.measure(label, MEDIUM, 11.5) + 8, yy, value, REGULAR, 11.5,
               DIM if ok else mix(DIM, WARN, 0.5), anchor="lm", max_width=180, where=f"{label} value")

    # the two actions, stacked on the right edge of the hero
    c.button((CX + CW - 24 - 168, y + 30, CX + CW - 24, y + 74), "Play", "primary", size=14.0)
    c.button((CX + CW - 24 - 168, y + 84, CX + CW - 24, y + 112), "Game folder", "ghost", size=12.0)
    c.text(CX + CW - 24 - 84, y + 132, "or press F7 in game", REGULAR, 10.5, DIM, anchor="mm")

    y += hero_h + GAP
    # in game keys
    keys_h = 74.0
    c.card((CX, y, CX + CW, y + keys_h))
    c.caps(CX + 20, y + 14, "IN GAME", DIM)
    x = CX + 20
    for key, what in [("F7", "open the menu"), ("F3", "search it"), ("Ctrl+Shift+N", "noclip"),
                      ("Esc", "back one page")]:
        x += c.keycap(x, y + 34, key) + 6
        x += c.text(x, y + 45, what, REGULAR, 11.0, DIM, anchor="lm") + 18
    x += c.keycap(x, y + 34, "F1")
    x += c.text(x, y + 45, "toggle the log", REGULAR, 11.0, DIM, anchor="lm")

    y += keys_h + GAP
    # keep it current
    keep_h = 86.0
    c.card((CX, y, CX + CW, y + keep_h))
    c.caps(CX + 20, y + 14, "KEEP IT CURRENT", DIM)
    c.text(CX + 20, y + 42, "The setup reads this project's releases when it opens and offers an "
           "update in the version card.", REGULAR, 12.0, BODY, anchor="lm", max_width=CW - 40,
           where="keep current")
    c.text(CX + 20, y + 64, "The trainer redraws its menu from LeonidaTrainer.ini — a settings change "
           "needs no re-install.", REGULAR, 11.0, DIM, anchor="lm", max_width=CW - 40,
           where="keep current note")
    c.button((CX + CW - 20 - 104, y + 34, CX + CW - 20, y + 66), "Releases", "quiet", size=12.0)

    # what is new in this build — the launcher's own news slot
    y += keep_h + GAP
    news_h = 82.0
    c.card((CX, y, CX + CW, y + news_h))
    c.caps(CX + 20, y + 14, "WHAT IS NEW", DIM)
    c.chip(CX + CW - 20 - 74, y + 11, "v1.6.0", GREEN, height=20.0, size=10.0, dot=True)
    c.text(CX + 20, y + 42, "A launcher shell: one panel of sections, the main action on the bottom bar.",
           REGULAR, 12.0, BODY, anchor="lm", max_width=CW - 120, where="news 1")
    c.text(CX + 20, y + 64, "Play, Setup, Runtimes, Trainer, Mods and Console — and a Play button that "
           "starts the game.", REGULAR, 11.0, DIM, anchor="lm", max_width=CW - 120, where="news 2")

    # the folder shortcuts, as quiet buttons in one line
    y += keep_h + GAP
    x = CX
    for label in ["Game folder", "Settings folder", "Mods folder", "Probe report", "Setup log"]:
        w = c.measure(label, SEMIBOLD, 11.5) + 26
        guard(y + 32, "play shortcuts")
        c.button((x, y, x + w, y + 32), label, "quiet", size=11.5)
        x += w + 8

    status_strip(c, [("v1.6.0 setup", GREEN), ("folder set", GREEN), ("2 of 3 runtimes", WARN),
                     ("trainer v1.6.0", GREEN)])
    bottom_bar(c, "Everything is installed. Close this window and start the game.", ORANGE, "Play",
               True, back="Back", link="Setup log")


# ---------------------------------------------------------------- page: setup


def scene_setup(c: Canvas, logo):
    background(c)
    sidebar(c, "setup",
            {"play": "todo", "setup": "active", "runtimes": "todo", "trainer": "todo", "mods": "todo",
             "console": "todo"},
            {}, logo=logo)
    y = page_head(c, "SETUP", "Where is your game?",
                  "Point the setup at your launcher folder — the one with the game exe and its ASI "
                  "loader. Nothing else on this PC is touched.")
    y = notice(c, y, "Select the folder containing the game exe.", "Choose folder", closable=True)

    # the path field, in a panel of its own
    field_h = 88.0
    c.card((CX, y, CX + CW, y + field_h))
    c.caps(CX + 20, y + 16, "GAME FOLDER", DIM)
    field = (CX + 20, y + 32, CX + CW - 20 - 96 - 66 - 18, y + 68)
    c.rect(field, INK, 9, LINE, 1.0)
    c.text(field[0] + 12, (field[1] + field[3]) / 2, "C:\\Vodka\\launchers\\…", REGULAR,
           SIZES["body"], DIM, anchor="lm")
    c.button((CX + CW - 20 - 66 - 96 - 8, y + 32, CX + CW - 20 - 66 - 8, y + 68), "Browse…", "ghost")
    c.button((CX + CW - 20 - 66, y + 32, CX + CW - 20, y + 68), "Copy", "quiet", enabled=False)
    c.text(CX + 20, y + 78, "…or drop the folder anywhere on this window.", REGULAR, 11.0,
           mix(DIM, GREEN, 0.5), anchor="lm")
    y += field_h + GAP

    y = rows_card(c, y, "THIS FOLDER", [
        {"kind": "bang", "color": WARN, "title": "No folder yet",
         "note": "Pick or drop the folder that holds the game exe.", "action": ("Auto-detect", "quiet", True)},
        {"kind": "num", "num": "1", "color": ORANGE, "title": "Launcher family",
         "note": "Vodka, Vise, MiniXS, Larp or a plain ASI folder all work.", "value": "not read",
         "color": DIM},
        {"kind": "num", "num": "2", "color": ORANGE, "title": "ASI loader",
         "note": "dinput8.dll lets the game load .asi plugins.", "value": "not read", "color": DIM},
    ], footer="Everything below is read from this folder, never from what an earlier page said.")

    where_h = 104.0
    c.card((CX, y, CX + CW, y + where_h))
    c.caps(CX + 20, y + 15, "WHERE TO LOOK", DIM)
    ry = y + 38
    for name, note in [
        ("Vodka", "the folder you pointed Vodka at; it holds the game exe"),
        ("Vise", "the folder with vise_core64.dll — mods still go in mods\\"),
        ("MiniXS · Larp · plain ASI", "the folder with the game exe and dinput8.dll"),
    ]:
        c.draw.ellipse(((CX + 22) * SS, (ry + 1) * SS, (CX + 28) * SS, (ry + 7) * SS),
                       fill=col(mix(LINE, ORANGE, 0.7)))
        c.text(CX + 38, ry + 4, name, MEDIUM, 11.5, TEXT, anchor="lm")
        offset = c.measure(name, MEDIUM, 11.5) + 10
        c.text(CX + 38 + offset, ry + 4, "— " + note, REGULAR, 11.5, DIM, anchor="lm",
               max_width=CW - offset - 60, where=note)
        ry += 21
    guard(y + where_h, "where to look")

    status_strip(c, [("v1.6.0 setup", GREEN), ("no folder", DIM), ("0 of 3 runtimes", DIM),
                     ("trainer not installed", DIM)])
    bottom_bar(c, "Ready — choose your launcher folder under Setup.", ORANGE, "Continue", False, back=None,
               link=None)


# ---------------------------------------------------------------- page: runtimes


def scene_runtimes(c: Canvas, logo):
    background(c)
    sidebar(c, "runtimes",
            {"play": "todo", "setup": "done", "runtimes": "active", "trainer": "part", "mods": "todo",
             "console": "todo"},
            {"runtimes": 2}, logo=logo)
    y = page_head(c, "RUNTIMES", "What this PC needs",
                  "Three things, installed once. Whatever is already there is left alone — no "
                  "download, no change.")

    y = rows_card(c, y, "THIS PC", [
        {"kind": "tick", "color": GREEN, "title": "ASI loader",
         "note": "dinput8.dll next to the game exe · lets the game load .asi plugins",
         "value": "found"},
        {"kind": "bang", "color": WARN, "title": "Visual C++ runtime",
         "note": "vcruntime140 + msvcp140 · the trainer links against it",
         "action": ("Install", "ghost", True)},
        {"kind": "bang", "color": WARN, "title": "ViceHook 0.10+",
         "note": "optional · two of the community mods need it", "action": ("Install", "ghost", True)},
    ])

    # the two page actions
    c.button((CX, y, CX + 236, y + 40), "Install the 2 missing", "primary")
    c.button((CX + 246, y, CX + 246 + 168, y + 40), "Re-check this PC", "quiet")
    c.text(CX + CW, y + 20, "1 of 3 ready", REGULAR, 11.5, DIM, anchor="rm")
    y += 40 + GAP

    note_h = 92.0
    c.card((CX, y, CX + CW, y + note_h))
    c.caps(CX + 20, y + 16, "LAUNCHER SUPPORT", DIM)
    c.text(CX + 20, y + 42, "Vodka, Vise, MiniXS, Larp and standalone ASI folders all work — the "
           "trainer only needs an .asi loader.", REGULAR, 12.0, BODY, anchor="lm", max_width=CW - 40,
           where="launcher support")
    c.text(CX + 20, y + 66, "Other game builds: drop a build profile into profiles\\ next to the .asi, "
           "no new release needed.", REGULAR, 11.0, DIM, anchor="lm", max_width=CW - 40,
           where="launcher support note")

    status_strip(c, [("v1.6.0 setup", GREEN), ("folder set", GREEN), ("1 of 3 runtimes", WARN),
                     ("trainer not installed", DIM)])
    bottom_bar(c, "1 of 3 ready · ViceHook is optional", ORANGE, "Continue", True, back="Back",
               link="Setup log")


# ---------------------------------------------------------------- page: trainer


def scene_trainer(c: Canvas, logo):
    background(c)
    sidebar(c, "trainer",
            {"play": "todo", "setup": "done", "runtimes": "part", "trainer": "active", "mods": "todo",
             "console": "todo"},
            {"runtimes": 2}, logo=logo)
    y = page_head(c, "TRAINER", "Install the trainer",
                  "One file goes into the folder you picked. Take the build baked into this setup, or "
                  "the newest release from GitHub.")

    gap = GAP
    w = (CW - gap) / 2
    card_h = 194.0
    specs = [
        ("BUNDLED · NO INTERNET", GREEN, "Offline build", "trainer v1.6.0 · inside this setup",
         "No download. The same build this setup was tested with.", "Install offline build", True),
        ("NEWEST · FROM GITHUB", SUN, "From GitHub", "v1.6.0 · 1.9 MB",
         "Asks the release list and unpacks the .asi for you.", "Download & install", False),
    ]
    for index, (eyebrow, color, title, meta, blurb, button, primary) in enumerate(specs):
        x = CX + index * (w + gap)
        c.card((x, y, x + w, y + card_h), accent=color)
        c.chip(x + 20, y + 18, eyebrow, color, height=20, size=9.5)
        c.text(x + 20, y + 56, title, SEMIBOLD, SIZES["h2"], TEXT, anchor="lm")
        c.text(x + 20, y + 78, meta, REGULAR, 11.5, DIM, anchor="lm", max_width=w - 40, where=meta)
        c.text(x + 20, y + 106, blurb, REGULAR, 12.0, BODY, anchor="la", max_width=w - 40,
               where=blurb)
        c.button((x + 20, y + card_h - 62, x + w - 20, y + card_h - 20), button,
                 "primary" if primary else "ghost", size=12.5)

    y += card_h + GAP
    y = rows_card(c, y, "IN THIS FOLDER", [
        {"kind": "cross", "color": HOT, "title": "LeonidaTrainer.asi is not there yet",
         "note": "The install writes the .asi and LeonidaTrainer-version.txt.",
         "action": ("Folder", "ghost", True)},
        {"kind": "tick", "color": GREEN, "title": "LeonidaTrainer.ini",
         "note": "Settings live in %LOCALAPPDATA%\\Leonida Trainer\\.", "value": "on first run"},
    ])

    write_h = 88.0
    c.card((CX, y, CX + CW, y + write_h))
    c.caps(CX + 20, y + 16, "WHAT GETS WRITTEN", DIM)
    for index, (file, note) in enumerate([
        ("LeonidaTrainer.asi", "the trainer itself, 400 KB or so"),
        ("LeonidaTrainer-version.txt", "the build in place, read back by the Play page"),
        ("LeonidaTrainer.asi.bak", "only when an older copy is replaced"),
    ]):
        yy = y + 40 + index * 18
        c.text(CX + 20, yy, file, MEDIUM, 11.0, TEXT, anchor="lm")
        offset = c.measure(file, MEDIUM, 11.0) + 8
        c.text(CX + 20 + offset, yy, "· " + note, REGULAR, 11.0, DIM, anchor="lm",
               max_width=CW - 60 - offset, where=note)

    toast(c, "Offline build installed", "LeonidaTrainer.asi v1.6.0 · 412 KB", GREEN)
    status_strip(c, [("v1.6.0 setup", GREEN), ("folder set", GREEN), ("2 of 3 runtimes", WARN),
                     ("trainer v1.6.0", GREEN)])
    bottom_bar(c, "Bundled build is the safest choice — no internet needed.", ORANGE, "Continue", True,
               back="Back", link="Setup log")


# ---------------------------------------------------------------- page: mods


def scene_mods(c: Canvas, logo, art):
    background(c)
    sidebar(c, "mods",
            {"play": "todo", "setup": "done", "runtimes": "part", "trainer": "done", "mods": "active",
             "console": "todo"},
            {"runtimes": 2}, logo=logo)
    y = page_head(c, "MODS", "Community mods",
                  "Optional. Each one comes from its author's own GitHub release and lands wherever its "
                  "author says. Nothing is bundled here.", accent=VIOLET,
                  action=("Refresh", "ghost"))

    c.chip(CX, y, "2 of 8 installed", GREEN, dot=True)
    c.text(CX + CW, y + 11, "mods folder: C:\\Vodka\\launchers\\GTAV\\mods", REGULAR, 10.5, DIM,
           anchor="rm", max_width=CW - 200, where="mods-folder")
    y += 30
    c.text(CX, y, "Next to the game exe, into mods\\ or into scripts\\ — wherever each author says.",
           REGULAR, 10.5, DIM, anchor="la", max_width=CW, where="mods-modes")
    y += 20

    mods = [
        ("GrandTheftMenu", (88, 150, 255), "APOTHEKKER",
         "Menu with vehicles, weapons, money and missions for the Xbox 1.0.2.1 build.",
         "ready · F5 opens it", GREEN),
        ("Leonida Map Tracker", (96, 208, 184), "Dimouch-Mod",
         "Collectible markers on the map, auto-ticking, with routes to the nearest one.",
         "needs ViceHook", WARN),
        ("Menyoo", (236, 116, 214), "MAFINS",
         "The veteran trainer: spawner, vehicles, peds, world, teleports.",
         "needs ScriptHookV", WARN),
        ("Persistent Bodyguard", (226, 176, 74), "affifuddin-hazam",
         "Up to 7 bodyguards that follow you and stay hired after a reload.",
         "needs ViceHook", WARN),
        ("Real Car Logos", (176, 140, 255), "robin00795",
         "Real badges on cars plus real vehicle names in 13 languages.",
         "ready · own installer", GREEN),
        ("Simple GangWar", (255, 138, 76), "David-Lor",
         "Point at two spawns and two teams fight it out where you stand.",
         "installed · 2.4.1 · 12 KB", GREEN),
        ("Packfile Limit Adjuster", (128, 196, 255), "Chiheb-Bacha",
         "Raises the packfile limits, so added vehicles and maps stop getting dropped.",
         "ready", GREEN),
        ("No Boundary Limits", (255, 208, 110), "Chiheb-Bacha",
         "Takes the invisible wall off the map edge.", "ready", GREEN),
    ]
    banner_h = 46.0
    c.rect((CX, y, CX + CW, y + banner_h), mix(CARD, ORANGE, 0.08), 10, mix(LINE, ORANGE, 0.45), 1.0)
    c.text(CX + 18, y + banner_h / 2, "Two mods need ScriptHookV before they can run.", REGULAR,
           12.0, mix(TEXT, ORANGE, 0.25), anchor="lm")
    c.button((CX + CW - 18 - 128, y + 8, CX + CW - 18, y + 38), "Get ScriptHookV", "ghost", size=12.0)
    y += banner_h + 10

    h = 52.0
    for name, color, author, blurb, state, state_color in mods:
        c.card((CX, y, CX + CW, y + h))
        c.tile((CX + 12, y + 8, CX + 48, y + 44), "art", color, art.get(name))
        c.text(CX + 60, y + 18, name, MEDIUM, 12.5, TEXT, anchor="lm", max_width=CW - 380,
               where=name)
        c.text(CX + 60, y + 35, f"by {author} · {blurb}", REGULAR, 10.5, BODY, anchor="lm",
               max_width=CW - 380, where=blurb)
        chip_w = c.measure(state, MEDIUM, SIZES["tiny"]) + 30
        btn_x = CX + CW - 14
        c.button((btn_x - 88, y + 11, btn_x, y + 41), "Install", "ghost", size=12.0)
        c.chip(btn_x - 88 - 10 - chip_w, y + 15, state, state_color)
        y += h + 3

    status_strip(c, [("v1.6.0 setup", GREEN), ("folder set", GREEN), ("2 of 3 runtimes", WARN),
                     ("trainer v1.6.0", GREEN)])
    bottom_bar(c, "Optional page — the trainer works without any of these.", ORANGE, "Continue", True,
               back="Back", link="Setup log")


# ---------------------------------------------------------------- page: console


def scene_console(c: Canvas, logo):
    background(c)
    sidebar(c, "console",
            {"play": "todo", "setup": "done", "runtimes": "part", "trainer": "done", "mods": "part",
             "console": "active"},
            {"runtimes": 2}, logo=logo)
    y = page_head(c, "CONSOLE", "What the setup did",
                  "Every action, in the order it happened. The same lines are written to setup.log "
                  "next to the trainer's settings.", accent=SUN)

    lines = [
        ("ok", "setup v1.6.0 started"),
        ("dim", "window opened · 1180 × 760"),
        ("ok", "found launcher folder C:\\Vodka\\launchers\\Vodka"),
        ("dim", "family: Vodka · loader: dinput8.dll · 1 exe"),
        ("ok", "ASI loader already present, left alone"),
        ("warn", "Visual C++ runtime missing (vcruntime140.dll not found)"),
        ("dim", "asked the release list for Leonida-Trainer"),
        ("ok", "newest release v1.6.0 · 1.9 MB"),
        ("ok", "installed LeonidaTrainer.asi v1.6.0 · 412 KB"),
        ("dim", "wrote LeonidaTrainer-version.txt"),
        ("ok", "checked 4 community mods"),
        ("dim", "GrandTheftMenu v2.4 · installed"),
        ("dim", "Leonida Map Tracker v1.2 · needs ViceHook"),
        ("warn", "ViceHook not found in mods\\"),
        ("ok", "verification passed: trainer, loader, version file"),
        ("dim", "ready for F7"),
    ]
    box_h = H - FOOT - STRIP - y - 8
    c.card((CX, y, CX + CW, y + box_h))
    c.caps(CX + 20, y + 22, "OUTPUT", DIM)
    ly = y + 52
    for kind, text in lines:
        color = {"ok": GREEN, "warn": WARN, "dim": DIM}.get(kind, BODY)
        c.draw.ellipse(((CX + 22) * SS, (ly + 3) * SS, (CX + 28) * SS, (ly + 9) * SS), fill=col(color))
        c.text(CX + 40, ly, text, MONO, SIZES["mono"], mix(color, TEXT, 0.55), anchor="lm",
               max_width=CW - 80, where=text)
        ly += 21

    x = CX + CW - 20
    for label in ["Folders", "Setup log file"]:
        w = c.measure(label, SEMIBOLD, 11.5) + 24
        c.button((x - w, y + 9, x, y + 35), label, "quiet", size=11.5)
        x -= w + 8

    status_strip(c, [("v1.6.0 setup", GREEN), ("folder set", GREEN), ("2 of 3 runtimes", WARN),
                     ("trainer v1.6.0", GREEN)])
    bottom_bar(c, "16 entries · the log is written to setup.log", ORANGE, "Continue", True, back="Back",
               link=None)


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
        ("setup-1-play", lambda c: scene_play(c, logo, art)),
        ("setup-2-setup", lambda c: scene_setup(c, logo)),
        ("setup-3-runtimes", lambda c: scene_runtimes(c, logo)),
        ("setup-4-trainer", lambda c: scene_trainer(c, logo)),
        ("setup-5-mods", lambda c: scene_mods(c, logo, art)),
        ("setup-6-console", lambda c: scene_console(c, logo)),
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
