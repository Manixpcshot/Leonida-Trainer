#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render layout previews of the Rust setup window without Windows.

The setup in ``installer/src/main.rs`` is an egui app, so the only way to look at it while
editing text and spacing from a non-Windows machine is to mirror its geometry. Every number
below is copied from that file: if a block moves there, move it here too, then run

    python3 tools/preview_setup.py            # writes docs/images/setup-*.png

The pictures are diagrams of the layout (rows, wrapping, alignment, clipping), not screenshots.
"""

from __future__ import annotations

import pathlib

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "images"

FONTS = {
    "display": ROOT / "tools" / "fonts" / "Audiowide.ttf",
    "mono": ROOT / "tools" / "fonts" / "ShareTechMono.ttf",
    "body": ROOT / "tools" / "fonts" / "DejaVuSans.ttf",
}
FALLBACK = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"

# palette (src/main.rs)
PINK = (255, 42, 133)
CYAN = (65, 200, 255)
AMBER = (255, 196, 77)
GOOD = (126, 236, 176)
BAD = (255, 126, 146)
TEXT = (241, 239, 249)
DIM = (178, 171, 200)
FAINT = (140, 133, 164)

W, H = 1140, 760
SS = 2  # draw at 2x and shrink, so text stays crisp
PAD = 28.0
HEADER_H = 96.0
TABBAR_H = 52.0
FOOTER_H = 50.0
LINE = 1.22  # egui row height per point of font size, close enough for previews

_face_cache: dict[tuple[str, int], ImageFont.FreeTypeFont] = {}


def face(family: str, size: float) -> ImageFont.FreeTypeFont:
    key = (family, max(1, int(round(size * SS))))
    if key not in _face_cache:
        path = FONTS.get(family)
        if not path or not path.exists():
            path = FALLBACK
        _face_cache[key] = ImageFont.truetype(str(path), key[1])
    return _face_cache[key]


def measure(text: str, family: str, size: float) -> float:
    """Width in window units (the font face is scaled up by SS)."""
    return face(family, size).getlength(text) / SS


def fit_font(text: str, family: str, size: float, minimum: float, max_w: float) -> float:
    current = size
    while True:
        if measure(text, family, current) <= max_w or current <= minimum:
            return current
        current = max(current - 0.5, minimum)


def wrap(text: str, family: str, size: float, width: float) -> list[str]:
    words = text.split(" ")
    lines: list[str] = []
    line = ""
    for word in words:
        trial = f"{line} {word}".strip()
        if not line or measure(trial, family, size) <= width:
            line = trial
        else:
            lines.append(line)
            line = word
    if line:
        lines.append(line)
    return lines


class _Scaled:
    """ImageDraw proxy that multiplies every coordinate by SS."""

    def __init__(self, draw) -> None:
        self._d = draw

    @staticmethod
    def _box(box):
        if len(box) == 2:
            return [tuple(v * SS for v in box[0]), tuple(v * SS for v in box[1])]
        return [v * SS for v in box]

    def rounded_rectangle(self, box, radius=0, fill=None, outline=None, width=1, **kw):
        self._d.rounded_rectangle(self._box(box), radius=radius * SS, fill=fill,
                                  outline=outline, width=width * SS, **kw)

    def rectangle(self, box, fill=None, outline=None, width=1, **kw):
        self._d.rectangle(self._box(box), fill=fill, outline=outline, width=width * SS, **kw)

    def line(self, points, fill=None, width=1, **kw):
        self._d.line(self._box(points), fill=fill, width=max(1, int(width * SS)), **kw)

    def ellipse(self, box, fill=None, outline=None, width=1, **kw):
        self._d.ellipse(self._box(box), fill=fill, outline=outline, width=width * SS, **kw)

    def text(self, xy, text, font=None, fill=None, anchor=None, **kw):
        self._d.text((xy[0] * SS, xy[1] * SS), text, font=font, fill=fill, anchor=anchor, **kw)


class Canvas:
    def __init__(self, background: pathlib.Path | None) -> None:
        size = (W * SS, H * SS)
        base = Image.new("RGBA", size, (8, 4, 16, 255))
        if background and background.exists():
            art = Image.open(background).convert("RGB").resize(size, Image.LANCZOS)
            base = Image.alpha_composite(base, art.convert("RGBA"))
        veil = Image.new("RGBA", size, (8, 4, 16, 138))
        self.img = Image.alpha_composite(base, veil)
        self.boxes: list[tuple[str, tuple[float, float, float, float]]] = []

    # -- primitives -------------------------------------------------------
    def layer(self) -> tuple[Image.Image, ImageDraw.ImageDraw]:
        layer = Image.new("RGBA", (W * SS, H * SS), (0, 0, 0, 0))
        draw = ImageDraw.ImageDraw(layer)
        draw._scale = SS  # type: ignore[attr-defined]
        return layer, _Scaled(draw)


    def flush(self, layer: Image.Image) -> None:
        self.img = Image.alpha_composite(self.img, layer)

    def tint(self, box, radius, color, alpha=255) -> None:
        layer, d = self.layer()
        d.rounded_rectangle(box, radius=radius, fill=(*color, alpha))
        self.flush(layer)

    def outline(self, box, radius, color, alpha=255, width=1) -> None:
        layer, d = self.layer()
        d.rounded_rectangle(box, radius=radius, outline=(*color, alpha), width=width)
        self.flush(layer)

    def card(self, box, accent) -> None:
        x0, y0, x1, y1 = box
        self.tint((x0, y0 + 8, x1 + 1, y1 + 9), 16, (0, 0, 0), 70)
        self.tint(box, 16, (19, 13, 32), 210)
        layer, d = self.layer()
        d.rounded_rectangle((x0, y0, x1, y0 + 38), radius=16, fill=(255, 255, 255, 10))
        d.rectangle((x0, y0 + 20, x1, y0 + 38), fill=(255, 255, 255, 10))
        self.flush(layer)
        self.outline(box, 16, (255, 255, 255), 38)
        self.outline((x0 - 1, y0 - 1, x1 + 1, y1 + 1), 17, accent, 61)

    def button(self, box, label, accent, enabled=True, primary=True, hovered=False) -> None:
        x0, y0, x1, y1 = box
        radius = 11
        if not enabled:
            fill = (255, 255, 255, 9)
            border = (255, 255, 255, 22)
        elif primary:
            fill = (*accent, 97)
            border = (*accent, 229)
        else:
            fill = (255, 255, 255, 40 if hovered else 22)
            border = (*accent, 191 if hovered else 102)
        layer, d = self.layer()
        d.rounded_rectangle(box, radius=radius, fill=fill)
        d.rounded_rectangle(box, radius=radius, outline=border, width=1)
        self.flush(layer)
        size = fit_font(label, "display", 12.5, 8.5, (x1 - x0) - 24)
        self.text(label, (x0 + x1) / 2, (y0 + y1) / 2, "display", size,
                  (255, 255, 255) if enabled else (255, 255, 255, 110), center=True)

    def chip(self, right, cy, label, accent) -> None:
        size = 11.5
        width = measure(label, "mono", size) + 22
        box = (right - width, cy - 11, right, cy + 11)
        self.tint(box, 8, (255, 255, 255), 16)
        self.outline(box, 8, accent, 115)
        self.text(label, right - width / 2, cy, "mono", size, accent, center=True)

    # -- text -------------------------------------------------------------
    def text(self, label, x, cy, family, size, color, center=False, right=False, name=None):
        size = float(size)
        layer, d = self.layer()
        font = face(family, size)
        width = measure(label, family, size)
        left = x - width / 2 if center else (x - width if right else x)
        d.text((left, cy), label, font=font, fill=color, anchor="lm")
        self.flush(layer)
        box = (left, cy - size * 0.62, left + width, cy + size * 0.62)
        self.boxes.append((name or label, box))
        return width

    def para(self, label, x, top, family, size, color, width, max_h, name=None) -> float:
        size = float(size)
        current = label
        while True:
            lines = wrap(current, family, size, max(width, 40))
            height = len(lines) * size * LINE
            if height <= max_h or len(current) < 14:
                break
            cut = current.rfind(" ")
            current = (current[:cut] if cut > 0 else current[:-4]) + "…"
        layer, d = self.layer()
        font = face(family, size)
        y = top
        for line in lines:
            d.text((x, y), line, font=font, fill=color, anchor="la")
            y += size * LINE
        self.flush(layer)
        self.boxes.append((name or current[:18], (x, top, x + width, top + height)))
        return height

    def image(self, box, image: Image.Image) -> None:
        size = (int((box[2] - box[0]) * SS), int((box[3] - box[1]) * SS))
        art = image.convert("RGBA").resize(size, Image.LANCZOS)
        self.img.alpha_composite(art, (int(box[0] * SS), int(box[1] * SS)))

    def save(self, name: str) -> None:
        OUT.mkdir(parents=True, exist_ok=True)
        path = OUT / name
        self.img.resize((W, H), Image.LANCZOS).convert("RGB").save(path)
        print(f"wrote {path.relative_to(ROOT)} ({len(self.boxes)} text blocks)")


# ---------------------------------------------------------------- chrome


def header(c: Canvas, version="1.2.0") -> None:
    c.tint((0, 0, W, HEADER_H), 0, (10, 6, 18), 175)
    layer, d = c.layer()
    d.line(((0, HEADER_H), (W, HEADER_H)), fill=(*PINK, 102), width=1)
    c.flush(layer)
    logo = ROOT / "assets" / "logo.png"
    if logo.exists():
        c.image((PAD, 18, PAD + 60, 78), Image.open(logo))
    x = PAD + 76
    c.text("LEONIDA TRAINER", x, 36, "display", 26, (255, 255, 255), name="wordmark")
    c.text("setup · trainer + community mods", x, 64, "mono", 13, CYAN, name="subtitle")
    c.text(f"v{version}", W - PAD, 36, "mono", 13, AMBER, right=True, name="version")
    c.text("Manixpcshot/Leonida-Trainer", W - PAD, 64, "mono", 11.5, FAINT, right=True, name="repo")


def tabbar(c: Canvas, active="INSTALL", update=None) -> None:
    y = HEADER_H + 8
    tab_w, h = 168.0, 36.0
    install = (PAD, y, PAD + tab_w, y + h)
    mods = (install[2] + 10, y, install[2] + 10 + tab_w, y + h)
    c.button(install, "INSTALL", CYAN, enabled=active != "INSTALL", primary=active == "INSTALL")
    c.button(mods, "MODS", PINK, enabled=active != "MODS", primary=active == "MODS")
    if update:
        box = (W - PAD - 200, y, W - PAD, y + h)
        c.button(box, f"UPDATE v{update}", AMBER, primary=True, hovered=True)


def footer(c: Canvas, status: str) -> None:
    cy = H - 24
    layer, d = c.layer()
    d.line(((PAD, cy - 16), (W - PAD, cy - 16)), fill=(255, 255, 255, 16), width=1)
    c.flush(layer)
    credit = "GPL-3.0 · design based on PEVsufferer's VImenu"
    credit_w = c.text(credit, W - PAD, cy, "mono", 11.5, FAINT, right=True, name="credit")
    room = max(W - PAD * 2 - credit_w - 24, 80)
    size = fit_font(status, "mono", 13, 9.5, room)
    c.text(status, PAD, cy, "mono", size, TEXT, name="status")


# ---------------------------------------------------------------- screens


def pick_screen(c: Canvas) -> None:
    hint = ("Pick the folder that holds the game and its .asi loader (dinput8.dll, winmm.dll or "
            "version.dll). The trainer and any mod you tick are copied there; nothing else is "
            "touched.")
    area = (PAD, HEADER_H + 24, W - PAD, H - FOOTER_H)
    card_w = min(area[2] - area[0], 820.0)
    inner_w = card_w - 64
    hint_h = len(wrap(hint, "body", 15, inner_w)) * 15 * LINE
    caption = "Choose the folder to continue."
    caption_h = 12.5 * LINE
    button_h = 48.0
    card_h = 30 + 28 + 14 + hint_h + 22 + 48 + 12 + caption_h + 26 + button_h + 30
    cx = (area[0] + area[2]) / 2
    cy = (area[1] + area[3]) / 2
    rect = (cx - card_w / 2, cy - card_h / 2, cx + card_w / 2, cy + card_h / 2)
    inner = (rect[0] + 32, rect[1] + 30, rect[2] - 32, rect[3] - 30)
    c.card(rect, PINK)
    c.text("Where is your Vodka launcher?", inner[0], inner[1] + 14, "display", 21,
           (255, 255, 255), name="pick title")
    y = inner[1] + 28 + 14
    y += c.para(hint, inner[0], y, "body", 15, DIM, inner[2] - inner[0], 200, name="pick hint")
    y += 22
    field = (inner[0], y, inner[2], y + 48)
    c.tint(field, 11, (8, 5, 14), 225)
    c.outline(field, 11, CYAN, 115)
    c.text("C:\\Vodka\\launchers\\…", inner[0] + 14, y + 24, "mono", 15, (120, 114, 140), name="field")
    y += 48 + 12
    c.para(caption, inner[0], y, "mono", 12.5, DIM, inner[2] - inner[0], caption_h + 4, name="caption")
    y += caption_h + 26
    cont = (inner[2] - 210, y, inner[2], y + button_h)
    browse = (cont[0] - 12 - 148, y, cont[0] - 12, y + button_h)
    c.button(browse, "BROWSE", CYAN, primary=False)
    c.button(cont, "CONTINUE", PINK, enabled=False, primary=True)


def install_screen(c: Canvas, update="1.2.0") -> None:
    area = (PAD, HEADER_H + TABBAR_H + 8, W - PAD, H - FOOTER_H)
    gap = 18.0
    left_w = min(max((area[2] - area[0]) * 0.36, 330.0), 430.0)
    left = (area[0], area[1], area[0] + left_w, area[3])
    right = (left[2] + gap, area[1], area[2], area[3])

    # -- install target card
    inner = (left[0] + 24, left[1] + 22, left[2] - 24, left[3] - 22)
    c.card(left, CYAN)
    y = inner[1] + 8
    c.text("INSTALL TARGET", inner[0], y, "display", 12.5, CYAN, name="target label")
    y += 28
    y += c.para("C:\\Vodka\\launchers\\Vodka", inner[0], y, "mono", 13, TEXT,
                inner[2] - inner[0], 56, name="target path")
    y += 16
    rows = [("ASI loader", "dinput8.dll", GOOD), ("VC++ runtime", "ready", GOOD),
            ("ViceHook", "not found", FAINT)]
    for label, value, color in rows:
        layer, d = c.layer()
        d.ellipse((inner[0], y + 7, inner[0] + 8, y + 15), fill=(*color, 255))
        c.flush(layer)
        c.text(label, inner[0] + 16, y + 11, "mono", 12.5, DIM, name=f"row {label}")
        c.text(value, inner[2], y + 11, "mono", 12.5, color, right=True, name=f"value {label}")
        y += 24
    y += 12
    change = (inner[0], y, inner[2], y + 36)
    c.button(change, "CHANGE FOLDER", DIM, primary=False)
    y += 36 + 18
    layer, d = c.layer()
    d.line(((inner[0], y), (inner[2], y)), fill=(255, 255, 255, 18), width=1)
    c.flush(layer)
    y += 16
    c.text("LOG", inner[0], y + 4, "display", 11, FAINT, name="log label")
    log = ["checking vc++ runtime…", "ASI loader: dinput8.dll", "online: v1.2.0 · 1.4 MB",
           "installed LeonidaTrainer.asi"]
    max_lines = max(int((inner[3] - (y + 22)) // 16), 1)
    shown = log[len(log) - max_lines:]
    ly = inner[3] - 16 * (len(shown) - 0.5)
    for line in shown:
        c.text(line, inner[0], ly, "mono", 11.5, FAINT, name="log line")
        ly += 16

    # -- right column
    offline_h, online_h = 172.0, 186.0
    next_h = (right[3] - right[1]) - gap * 2 - offline_h - online_h
    offline = (right[0], right[1], right[2], right[1] + offline_h)
    online = (right[0], offline[3] + gap, right[2], offline[3] + gap + online_h)
    nxt = (right[0], online[3] + gap, right[2], online[3] + gap + next_h)

    inner = (offline[0] + 24, offline[1] + 20, offline[2] - 24, offline[3] - 20)
    c.card(offline, PINK)
    c.text("OFFLINE INSTALL", inner[0], inner[1] + 12, "display", 15.5, (255, 255, 255),
           name="offline title")
    c.chip(inner[2], inner[1] + 12, "payload v1.2.0", CYAN)
    btn = (inner[0], inner[3] - 46, inner[2], inner[3])
    y = inner[1] + 34
    room = max(btn[1] - 12 - y, 0)
    y += c.para("Installs the build baked into this exe. No internet needed, and it works with "
                "whatever launcher version you run.", inner[0], y, "body", 13.5, DIM,
                inner[2] - inner[0], room, name="offline hint")
    room = max(btn[1] - 12 - y, 0)
    if room > 22:
        c.para("A previous copy is kept as LeonidaTrainer.asi.bak.", inner[0], y + 8, "mono", 11.5,
               AMBER, inner[2] - inner[0], room - 8, name="offline footnote")
    c.button(btn, "INSTALL OFFLINE BUILD", PINK, primary=True)

    inner = (online[0] + 24, online[1] + 20, online[2] - 24, online[3] - 20)
    c.card(online, CYAN)
    c.text("ONLINE INSTALL", inner[0], inner[1] + 12, "display", 15.5, (255, 255, 255),
           name="online title")
    c.chip(inner[2], inner[1] + 12, "v1.2.0 · 1.4 MB", AMBER)
    y = inner[1] + 34
    btn_y = inner[3] - 46
    c.para("Downloads the newest release zip from GitHub, pulls the .asi out of it and installs "
           "it exactly like the offline build.", inner[0], y, "body", 13.5, DIM,
           inner[2] - inner[0], max(btn_y - 26 - y, 0), name="online hint")
    bar = (inner[0], btn_y - 18, inner[2], btn_y - 13)
    c.tint(bar, 3, (255, 255, 255), 26)
    c.tint((bar[0], bar[1], bar[0] + 118, bar[3]), 3, CYAN, 255)
    check = (inner[0], btn_y, inner[0] + 172, btn_y + 46)
    go = (check[2] + 12, btn_y, inner[2], btn_y + 46)
    c.button(check, "CHECK GITHUB", CYAN, primary=False)
    c.button(go, "DOWNLOAD & INSTALL", PINK, primary=True)

    inner = (nxt[0] + 24, nxt[1] + 20, nxt[2] - 24, nxt[3] - 20)
    c.card(nxt, GOOD)
    c.text("AFTER INSTALL", inner[0], inner[1] + 16, "display", 13, (255, 255, 255),
           name="after title")
    c.button((inner[2] - 168, inner[1], inner[2], inner[1] + 32), "OPEN FOLDER", CYAN,
             primary=False)
    y = inner[1] + 44
    for step in ["1   start the game through Vodka",
                 "2   press F7 in game to open the trainer",
                 "3   settings: %LOCALAPPDATA%\\Leonida Trainer\\"]:
        room = inner[3] - y
        if room < 16:
            break
        y += c.para(step, inner[0], y, "mono", 12, DIM, inner[2] - inner[0], room, name="step") + 7
    tabbar(c, "INSTALL", update=update)
    footer(c, "folder ok · choose offline or online install")


MODS = [
    ("GrandTheftMenu", "APOTHEKKER · APOTHEKKER/GrandTheftMenu", "v0.8.6 · 20 MB",
     "Full menu for the Xbox 1.0.2.1 build on Vodka/Larp: 325 vehicles, 111 weapons, money, "
     "models, missions.",
     "Installs GTM_Host.dll + mods\\GTM\\plugins\\GTM_PC.asi",
     "ready to install · F5 opens it", GOOD, "INSTALL"),
    ("Leonida Map Tracker", "Dimouch-Mod · dimouch-design/Leonida-Map-Tracker", "v1.34 · 4 MB",
     "4,000+ collectible markers on the game map, auto-ticks what you find, nearest-item GPS routes.",
     "Needs ViceHook 0.10+ (or VISE) in the same mods folder",
     "needs ViceHook 0.10+ in mods\\", AMBER, "INSTALL"),
    ("Real Car Logos", "robin00795 · robin00795/gta6-real-car-logos", "v1.4 · 245 MB",
     "Real badges on cars and steering wheels plus 149 real vehicle names in 13 languages.",
     "245 MB zip · runs its own Installer.bat · needs ~3 GB free",
     "ready · unpacks and opens its installer", GOOD, "INSTALL"),
    ("Persistent Bodyguard", "affifuddin-hazam · affifuddin-hazam/persistent-bodyguard",
     "v1.1.1 · 2 MB",
     "Hire up to 7 bodyguards that follow you, take orders and come back after a reload.",
     "Needs ViceHook 0.10+ in the same mods folder",
     "installed", GOOD, "REINSTALL"),
]


def mods_screen(c: Canvas, update=None) -> None:
    area = (PAD, HEADER_H + TABBAR_H + 8, W - PAD, H - FOOTER_H)
    gap = 16.0
    card_w = ((area[2] - area[0]) - gap) / 2
    card_h = ((area[3] - area[1]) - gap) / 2
    for index, (name, by, version, blurb, note, status, color, action) in enumerate(MODS):
        col, row = index % 2, index // 2
        rect = (area[0] + col * (card_w + gap), area[1] + row * (card_h + gap),
                area[0] + col * (card_w + gap) + card_w, area[1] + row * (card_h + gap) + card_h)
        inner = (rect[0] + 24, rect[1] + 20, rect[2] - 24, rect[3] - 20)
        c.card(rect, color)
        c.text(name, inner[0], inner[1] + 12, "display", 15, (255, 255, 255), name=f"mod {name}")
        c.chip(inner[2], inner[1] + 12, version, color)
        c.text(f"by {by}", inner[0], inner[1] + 34, "mono", 11.5, FAINT, name="mod author")
        y = inner[1] + 50
        room = max(inner[3] - 96 - y, 0)
        y += c.para(blurb, inner[0], y, "body", 14, DIM, inner[2] - inner[0], room,
                    name="mod blurb") + 9
        room = max(inner[3] - 92 - y, 0)
        if room > 18:
            c.para(note, inner[0], y, "mono", 12, FAINT, inner[2] - inner[0], room,
                   name="mod note")
        layer, d = c.layer()
        d.line(((inner[0], inner[3] - 54), (inner[2], inner[3] - 54)),
               fill=(255, 255, 255, 18), width=1)
        c.flush(layer)
        btn = (inner[2] - 160, inner[3] - 40, inner[2], inner[3])
        c.text(status, inner[0], inner[3] - 20, "mono", 11.5, color, name=f"status {name}")
        c.button(btn, action, color, enabled=True, primary=True)
    tabbar(c, "MODS", update=update)
    footer(c, "4 mods · each one comes from its author's own release")


def check(c: Canvas) -> None:
    """Report overlapping or out-of-window text blocks, the bug the user keeps seeing."""
    problems = 0
    for i, (name_a, a) in enumerate(c.boxes):
        if a[0] < -1 or a[1] < -1 or a[2] > W + 1 or a[3] > H + 1:
            print(f"  ! {name_a!r} leaves the window: {a}")
            problems += 1
        for name_b, b in c.boxes[i + 1:]:
            overlap_w = min(a[2], b[2]) - max(a[0], b[0])
            overlap_h = min(a[3], b[3]) - max(a[1], b[1])
            if overlap_w > 2 and overlap_h > 2:
                print(f"  ! {name_a!r} overlaps {name_b!r} by {overlap_w:.0f}x{overlap_h:.0f}")
                problems += 1
    print(f"  {problems} layout problem(s)")


def main() -> None:
    background = ROOT / "installer" / "assets" / "background.png"

    pick = Canvas(background)
    header(pick)
    pick_screen(pick)
    footer(pick, "Pick the launcher folder.")
    print("pick")
    check(pick)
    pick.save("setup-pick.png")

    install = Canvas(background)
    header(install)
    install_screen(install)
    print("install")
    check(install)
    install.save("setup-main.png")

    mods = Canvas(background)
    header(mods)
    mods_screen(mods)
    print("mods")
    check(mods)
    mods.save("setup-mods.png")


if __name__ == "__main__":
    main()
