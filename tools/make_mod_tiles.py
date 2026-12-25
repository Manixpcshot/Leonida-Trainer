#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Draw the square artwork for the community-mod rows of the setup.

One 256×256 tile per entry of `MODS` in ``installer/src/main.rs``, in the same order: a dark navy
square with a single neon-outlined subject, so the Mods section reads at a glance and looks the same
with no internet connection. The setup embeds these files with ``include_bytes!``.

    python3 tools/make_mod_tiles.py            # writes the missing tiles
    python3 tools/make_mod_tiles.py --force    # rewrites all of them

They are drawn 4× and shrunk, and the neon is a blurred copy of the stroke painted under it.
"""

from __future__ import annotations

import argparse
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFilter

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "assets" / "mods"
S = 4  # supersampling: draw at 1024, ship at 256
SIZE = 256

# The four tints the setup uses for these rows (see `MODS` in main.rs).
PINK = (236, 116, 214)
ORANGE = (255, 138, 76)
SKY = (128, 196, 255)
AMBER = (255, 208, 110)


def base(tint) -> Image.Image:
    """The shared ground: a cold gradient, a warm halo, a rounded vignette."""
    canvas = Image.new("RGB", (SIZE * S, SIZE * S), (14, 18, 28))
    draw = ImageDraw.Draw(canvas)
    top, bottom = (20, 26, 40), (10, 13, 20)
    for y in range(SIZE * S):
        t = y / (SIZE * S - 1)
        draw.line(
            [(0, y), (SIZE * S, y)],
            fill=tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3)),
        )
    # a soft light behind the subject, in the tile's own colour
    halo = Image.new("RGB", canvas.size, (0, 0, 0))
    ImageDraw.Draw(halo).ellipse(
        (
            SIZE * S * 0.16,
            SIZE * S * 0.10,
            SIZE * S * 0.84,
            SIZE * S * 0.90,
        ),
        fill=tuple(round(c * 0.20) for c in tint),
    )
    canvas = Image.blend(canvas, Image.new("RGB", canvas.size, (0, 0, 0)), 0.0)
    canvas = Image.composite(canvas, canvas, Image.new("L", canvas.size, 255))
    canvas = Image.eval(canvas, lambda v: v)
    canvas.paste(Image.blend(canvas, halo, 0.35), (0, 0))
    return canvas


def neon(canvas: Image.Image, paint, tint, width: float, glow: float = 26.0) -> Image.Image:
    """Paint `paint` once as a blurred glow and once sharp, which is what makes it read as neon."""
    layer = Image.new("L", canvas.size, 0)
    draw = ImageDraw.Draw(layer)
    paint(draw, round(width * S))
    halo = layer.filter(ImageFilter.GaussianBlur(glow * S / 4))
    halo = halo.point(lambda v: min(255, int(v * 1.25)))
    glow_img = Image.new("RGB", canvas.size, tuple(round(c * 0.85) for c in tint))
    canvas = Image.composite(glow_img, canvas, halo)
    sharp = Image.new("RGB", canvas.size, tint)
    canvas = Image.composite(sharp, canvas, layer)
    return canvas


def rounded_mask(size: int, radius: int) -> Image.Image:
    mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, size - 1, size - 1), radius=radius, fill=255)
    return mask


def tile_menyoo() -> Image.Image:
    canvas = base(PINK)

    def subject(draw, w):
        # a menu panel with four rows and the toggles a trainer is made of
        draw.rounded_rectangle((58 * S, 46 * S, 198 * S, 210 * S), radius=14 * S, outline=255, width=w)
        for index in range(4):
            y = (74 + index * 34) * S
            draw.line((72 * S, y, 142 * S, y), fill=255, width=w)
            on = index % 2 == 0
            box = (158 * S, y - 9 * S, 184 * S, y + 9 * S)
            draw.rounded_rectangle(box, radius=9 * S, outline=255, width=w)
            if on:
                draw.ellipse((166 * S, y - 5 * S, 176 * S, y + 5 * S), fill=255)
            else:
                draw.ellipse((148 * S + 18 * S, y - 5 * S, 158 * S + 18 * S, y + 5 * S), fill=255)

    return neon(canvas, subject, PINK, 4.0)


def tile_gangwar() -> Image.Image:
    canvas = base(ORANGE)

    def subject(draw, w):
        # two teams meeting in the middle, with the spark of the first shot
        draw.polygon(
            [(46 * S, 84 * S), (104 * S, 118 * S), (46 * S, 152 * S)],
            outline=255,
        )
        draw.line([(46 * S, 84 * S), (104 * S, 118 * S), (46 * S, 152 * S), (46 * S, 84 * S)], fill=255, width=w)
        draw.polygon(
            [(210 * S, 84 * S), (152 * S, 118 * S), (210 * S, 152 * S)],
            outline=255,
        )
        draw.line(
            [(210 * S, 84 * S), (152 * S, 118 * S), (210 * S, 152 * S), (210 * S, 84 * S)],
            fill=255,
            width=w,
        )
        # the collision
        for angle in range(0, 360, 45):
            import math

            rad = math.radians(angle)
            x, y = 128 * S, 118 * S
            draw.line(
                [
                    (x + math.cos(rad) * 12 * S, y + math.sin(rad) * 12 * S),
                    (x + math.cos(rad) * 24 * S, y + math.sin(rad) * 24 * S),
                ],
                fill=255,
                width=w,
            )
        draw.line((96 * S, 196 * S, 160 * S, 196 * S), fill=255, width=w)

    return neon(canvas, subject, ORANGE, 4.0)


def tile_packfile() -> Image.Image:
    canvas = base(SKY)

    def subject(draw, w):
        # three stacked crates and an arrow going past the old ceiling
        for index, y in enumerate((176, 138, 100)):
            width = (150 - index * 0) * S
            draw.rounded_rectangle(
                ((128 * S) - width // 2, y * S, (128 * S) + width // 2, (y + 30) * S),
                radius=6 * S,
                outline=255,
                width=w,
            )
            draw.line((70 * S, (y + 15) * S, 186 * S, (y + 15) * S), fill=255, width=max(2, w // 2))
        draw.line((128 * S, 78 * S, 128 * S, 34 * S), fill=255, width=w)
        draw.line((110 * S, 52 * S, 128 * S, 34 * S, 146 * S, 52 * S), fill=255, width=w)
        # the ceiling it is pushing through
        draw.line((40 * S, 78 * S, 96 * S, 78 * S), fill=255, width=w)
        draw.line((160 * S, 78 * S, 216 * S, 78 * S), fill=255, width=w)

    return neon(canvas, subject, SKY, 4.0)


def tile_noboundary() -> Image.Image:
    canvas = base(AMBER)

    def subject(draw, w):
        # a wall with a gap in it, and something flying through
        draw.line((128 * S, 40 * S, 128 * S, 88 * S), fill=255, width=w)
        draw.line((128 * S, 168 * S, 128 * S, 216 * S), fill=255, width=w)
        for offset in (-1, 1):
            for index in range(4):
                y = (100 + index * 18) * S
                x0 = 128 * S + offset * (14 + index * 4) * S
                x1 = 128 * S + offset * (30 + index * 8) * S
                draw.line((x0, y, x1, y), fill=255, width=max(2, w // 2))
        # the thing going through the gap
        draw.line((30 * S, 128 * S, 92 * S, 128 * S), fill=255, width=w)
        draw.line((92 * S, 128 * S, 74 * S, 112 * S), fill=255, width=w)
        draw.line((92 * S, 128 * S, 74 * S, 144 * S), fill=255, width=w)
        for index in range(3):
            y = (110 + index * 18) * S
            draw.line((166 * S, y, 214 * S, y), fill=255, width=max(2, w // 2))

    return neon(canvas, subject, AMBER, 4.0)


TILES = {
    "menyoo": (tile_menyoo, PINK),
    "simple-gangwar": (tile_gangwar, ORANGE),
    "packfile-limit-adjuster": (tile_packfile, SKY),
    "no-boundary-limits": (tile_noboundary, AMBER),
}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--force", action="store_true", help="rewrite tiles that already exist")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    mask = rounded_mask(SIZE * S, 48 * S)
    for name, (build, _tint) in TILES.items():
        path = OUT / f"{name}.png"
        if path.exists() and not args.force:
            print(f"kept {path.relative_to(ROOT)}")
            continue
        art = build().resize((SIZE, SIZE), Image.LANCZOS)
        canvas = Image.new("RGB", (SIZE, SIZE), (12, 16, 24))
        canvas.paste(art, (0, 0), mask.resize((SIZE, SIZE), Image.LANCZOS))
        canvas.save(path)
        print(f"wrote {path.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
