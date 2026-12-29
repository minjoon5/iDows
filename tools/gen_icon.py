#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Draws windows/iDows.ico: a phone's outline on a window's four panes. Needs Pillow."""
import os

from PIL import Image, ImageDraw

N = 1024
image = Image.new("RGBA", (N, N))
panes = Image.new("RGBA", (N, N))
draw = ImageDraw.Draw(panes)
half, gap = N // 2, 14
for x, y, colour in ((0, 0, "#5b8cff"), (1, 0, "#7a6bff"), (0, 1, "#22b8cf"), (1, 1, "#4263eb")):
    left, top = x * (half + gap), y * (half + gap)
    draw.rectangle((left, top, left + half - gap, top + half - gap), fill=colour)
mask = Image.new("L", (N, N))
ImageDraw.Draw(mask).rounded_rectangle((40, 40, N - 40, N - 40), 210, fill=255)
image.paste(panes, mask=mask)
draw = ImageDraw.Draw(image)
draw.rounded_rectangle((322, 172, 702, 852), 84, fill="#ffffff")
draw.rounded_rectangle((362, 212, 662, 812), 50, fill="#1b1f3b")
draw.rounded_rectangle((442, 762, 582, 780), 9, fill="#ffffff")
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "windows", "iDows.ico")
image.resize((256, 256), Image.LANCZOS).save(out, sizes=[(s, s) for s in (16, 24, 32, 48, 64, 128, 256)])
