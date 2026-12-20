#!/usr/bin/env python3
"""Rebuild the NeonDrive artwork: assets/banner.png, assets/logo.png and assets/app.ico.

    python tools/make_assets.py [--name NeonDrive] [--subtitle "Trainer & Menu"]

The synthwave look is unchanged from the design the project started with: dark plum
backdrop, magenta top rule, neon script wordmark, cyan subtitle, mono tagline and the
pink/cyan stripe block bottom-right. The circular badge in assets/badge_art.png is the
only raster source; everything else is drawn here.

Needs Pillow (pip install pillow). Fonts: tools/fonts/*.ttf (SIL OFL 1.1, see the
OFL-*.txt files next to them).
"""
from __future__ import annotations

import argparse
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
FONTS = ROOT / "tools" / "fonts"

W, H = 1280, 420
INK = (16, 8, 26)
MAGENTA = (255, 42, 133)
PINK = (255, 150, 196)
CYAN = (65, 200, 255)
AMBER = (255, 196, 77)


def font(name: str, size: int) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(str(FONTS / name), size)


def vertical_gradient(size, top, bottom) -> Image.Image:
    w, h = size
    grad = Image.new("RGB", (1, h))
    for y in range(h):
        t = y / max(1, h - 1)
        grad.putpixel((0, y), tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3)))
    return grad.resize((w, h))


def text_mask(text, fnt, tracking=0) -> Image.Image:
    """Render text to an L mask, optionally with letter spacing."""
    if tracking == 0:
        w = int(fnt.getlength(text)) + 8
        h = int(fnt.size * 1.8) + 8
        mask = Image.new("L", (w, h), 0)
        ImageDraw.Draw(mask).text((4, 4), text, font=fnt, fill=255)
        return mask
    widths = [fnt.getlength(ch) for ch in text]
    w = int(sum(widths) + tracking * (len(text) - 1)) + 8
    h = int(fnt.size * 1.8) + 8
    mask = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(mask)
    x = 4.0
    for ch, cw in zip(text, widths):
        d.text((x, 4), ch, font=fnt, fill=255)
        x += cw + tracking
    return mask


def paint(mask: Image.Image, color, outline=None, outline_width=0) -> Image.Image:
    layer = Image.new("RGBA", mask.size, (0, 0, 0, 0))
    layer.paste(Image.new("RGBA", mask.size, color + (255,)), (0, 0), mask)
    if outline is not None and outline_width:
        grown = mask.filter(ImageFilter.MaxFilter(outline_width * 2 + 1))
        ring = ImageChops.subtract(grown, mask)
        layer.paste(Image.new("RGBA", mask.size, outline + (255,)), (0, 0), ring)
    return layer


def gradient_text(mask, top, bottom) -> Image.Image:
    grad = vertical_gradient(mask.size, top, bottom).convert("RGBA")
    grad.putalpha(mask)
    return grad


def glow(mask, color, radius, strength=1.0) -> Image.Image:
    blurred = mask.filter(ImageFilter.GaussianBlur(radius))
    if strength != 1.0:
        blurred = blurred.point(lambda v: int(v * strength))
    layer = Image.new("RGBA", mask.size, (0, 0, 0, 0))
    layer.paste(Image.new("RGBA", mask.size, color + (255,)), (0, 0), blurred)
    return layer


def paste_center(base, layer, xy):
    base.alpha_composite(layer, (int(xy[0]), int(xy[1])))


def build_banner(name: str, subtitle: str, tagline: str) -> Image.Image:
    banner = Image.new("RGBA", (W, H))
    banner.paste(vertical_gradient((W, H), (30, 13, 42), (10, 6, 18)), (0, 0))

    # Soft corner glows: magenta behind the wordmark, cyan behind the badge.
    glows = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glows)
    gd.ellipse((330, -180, 1180, 400), fill=(255, 42, 133, 34))
    gd.ellipse((-260, 120, 520, 720), fill=(40, 180, 255, 26))
    banner.alpha_composite(glows.filter(ImageFilter.GaussianBlur(150)))

    # Badge, circular-cropped out of the generated art, with a cyan halo.
    art = Image.open(ASSETS / "badge_art.png").convert("RGBA")
    side = min(art.size)
    art = art.crop(((art.width - side) // 2, (art.height - side) // 2,
                    (art.width + side) // 2, (art.height + side) // 2))
    badge_px = 300
    art = art.resize((badge_px, badge_px), Image.LANCZOS)
    circle = Image.new("L", (badge_px * 4, badge_px * 4), 0)
    ImageDraw.Draw(circle).ellipse((0, 0, circle.width - 1, circle.height - 1), fill=255)
    circle = circle.resize((badge_px, badge_px), Image.LANCZOS)
    art.putalpha(circle)
    halo = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    halo.paste(Image.new("RGBA", (badge_px, badge_px), CYAN + (255,)), (34, 52), circle)
    banner.alpha_composite(halo.filter(ImageFilter.GaussianBlur(26)))
    paste_center(banner, art, (34, 52))

    x_left = 378

    # Wordmark: neon script, magenta-to-coral gradient, cyan glow, dark inner outline.
    title_font = font("Pacifico.ttf", 104)
    tmask = text_mask(name, title_font)
    tw, th = tmask.size
    ty = 66
    paste_center(banner, glow(tmask, CYAN, 22, 0.55), (x_left - 4, ty - 4))
    paste_center(banner, glow(tmask, MAGENTA, 14, 0.9), (x_left - 4, ty - 4))
    paste_center(banner, paint(tmask, INK, outline_width=3), (x_left - 4, ty - 4))
    paste_center(banner, gradient_text(tmask, PINK, MAGENTA), (x_left - 4, ty - 4))

    # Cyan subtitle.
    sub_font = font("Audiowide.ttf", 38)
    smask = text_mask(subtitle, sub_font, tracking=1)
    sy = ty + th - 18
    paste_center(banner, glow(smask, CYAN, 12, 0.6), (x_left + 2, sy))
    paste_center(banner, paint(smask, INK, outline_width=2), (x_left + 2, sy))
    paste_center(banner, paint(smask, CYAN), (x_left + 2, sy))

    # Amber mono tagline.
    tag_font = font("ShareTechMono.ttf", 24)
    gmask = text_mask(tagline, tag_font, tracking=1)
    paste_center(banner, paint(gmask, AMBER), (x_left + 4, sy + smask.size[1] - 12))

    # Small mono signature, top right.
    sig_font = font("ShareTechMono.ttf", 20)
    smask_sig = text_mask("mod menu  ·  directx 12  ·  win64", sig_font, tracking=1)
    paste_center(banner, paint(smask_sig, (168, 132, 190)), (W - smask_sig.size[0] - 34, 26))

    # Pink/cyan stripe block, bottom right.
    stripes = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    sd = ImageDraw.Draw(stripes)
    bar_w = 470
    x1 = W - 44
    x0 = x1 - bar_w
    y = H - 74
    for i in range(5):
        thickness = 6 if i == 0 else 3
        for px in range(x0, x1):
            t = (px - x0) / max(1, bar_w - 1)
            col = tuple(round(MAGENTA[k] + (CYAN[k] - MAGENTA[k]) * t) for k in range(3))
            sd.line((px, y, px, y + thickness - 1), fill=col + (255,))
        y += thickness + 6
    banner.alpha_composite(stripes)

    # Magenta top rule.
    rule = vertical_gradient((W, 6), (233, 0, 140), (255, 122, 182))
    banner.paste(rule, (0, 0))

    return banner


def build_logo(size: int = 512) -> Image.Image:
    art = Image.open(ASSETS / "badge_art.png").convert("RGBA")
    side = min(art.size)
    art = art.crop(((art.width - side) // 2, (art.height - side) // 2,
                    (art.width + side) // 2, (art.height + side) // 2)).resize((size, size), Image.LANCZOS)
    big = Image.new("L", (size * 4, size * 4), 0)
    ImageDraw.Draw(big).ellipse((0, 0, big.width - 1, big.height - 1), fill=255)
    art.putalpha(big.resize((size, size), Image.LANCZOS))
    return art


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", default="NeonDrive")
    ap.add_argument("--subtitle", default="Trainer & Menu")
    ap.add_argument("--tagline", default="single-player  ·  directx 12  ·  v1.0.0")
    args = ap.parse_args()

    banner = build_banner(args.name, args.subtitle, args.tagline)
    banner.convert("RGB").save(ASSETS / "banner.png", optimize=True)
    logo = build_logo()
    logo.save(ASSETS / "logo.png", optimize=True)
    logo.save(ASSETS / "app.ico", sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    print("wrote assets/banner.png, assets/logo.png, assets/app.ico")


if __name__ == "__main__":
    main()
