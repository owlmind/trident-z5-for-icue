#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Draws the pictures iCUE shows for a DIMM (original drawings, no vendor art).

    python3 tools/make_images.py            -> assets/images/dimm/*.png

The light bar rectangle must match device::LightBar in
src/plugin/device_description.h (left 70, top 28, right 1130, bottom 92).
"""
import os
import sys

from PIL import Image, ImageDraw

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "images", "dimm")
W, H = 1200, 300
BAR = (70, 28, 1130, 92)


def dimm(scale=1.0, lit=True):
    w, h = int(W * scale), int(H * scale)
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    s = lambda *v: tuple(int(x * scale) for x in v)
    # Heat spreader body with angled shoulders.
    d.polygon([s(40, 20), s(1160, 20), s(1180, 60), s(1180, 250), s(20, 250), s(20, 60)], fill=(38, 40, 46, 255))
    # Brushed accent lines.
    for y in range(120, 240, 14):
        d.line([s(60, y), s(1140, y)], fill=(52, 55, 62, 255), width=max(1, int(3 * scale)))
    # PCB edge and contacts.
    d.rectangle([s(30, 250), s(1170, 285)], fill=(24, 70, 40, 255))
    for x in range(40, 1160, 18):
        if 560 <= x <= 590:
            continue   # key notch
        d.rectangle([s(x, 262), s(x + 10, 285)], fill=(200, 160, 60, 255))
    # Diffuser (light bar), split into the 8 LED cells iCUE overlays, drawn
    # mid-grey with a light outline so the clickable cells are easy to see.
    d.rectangle([s(*BAR[:2]), s(*BAR[2:])], fill=(70, 72, 80, 255))
    if lit:
        n = 8
        step = (BAR[2] - BAR[0]) / n
        for i in range(n):
            x0 = BAR[0] + int(step * i) + (3 if i > 0 else 0)
            x1 = BAR[0] + int(step * (i + 1)) - (3 if i + 1 < n else 0)
            d.rectangle([s(x0, BAR[1]), s(x1, BAR[3])], fill=(120, 124, 135, 255),
                        outline=(235, 238, 245, 255), width=max(1, int(4 * scale)))
    else:
        d.rectangle([s(*BAR[:2]), s(*BAR[2:])], fill=(140, 142, 150, 255))
    return im


def mask(im):
    alpha = im.split()[3]
    white = Image.new("RGBA", im.size, (255, 255, 255, 255))
    black = Image.new("RGBA", im.size, (0, 0, 0, 255))
    return Image.composite(white, black, alpha)


def fit(im, size):
    canvas = Image.new("RGBA", size, (0, 0, 0, 0))
    copy = im.copy()
    copy.thumbnail((size[0] - 8, size[1] - 8), Image.LANCZOS)
    canvas.paste(copy, ((size[0] - copy.width) // 2, (size[1] - copy.height) // 2), copy)
    return canvas


def main():
    os.makedirs(OUT, exist_ok=True)
    view = dimm()
    view.save(os.path.join(OUT, "device_view.png"))
    mask(view).save(os.path.join(OUT, "device_view_mask.png"))
    fit(view, (180, 124)).save(os.path.join(OUT, "thumbnail.png"))
    fit(view, (496, 496)).save(os.path.join(OUT, "promo.png"))
    print("wrote", OUT)
    return 0


if __name__ == "__main__":
    sys.exit(main())
