#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes windows/iDows.ico of windows/iDows.svg. Needs Pillow, and Chromium, which draws the
filters (its program in CHROMIUM where it is not on the path)."""
import os
import pathlib
import subprocess
import tempfile

from PIL import Image

here = pathlib.Path(__file__).resolve().parent.parent / "windows"
with tempfile.TemporaryDirectory() as tmp:
    page = pathlib.Path(tmp, "page.html")
    page.write_text("<style>body{margin:0}svg{display:block}</style>" + (here / "iDows.svg").read_text())
    subprocess.run([os.environ.get("CHROMIUM", "chromium"), "--headless", "--no-sandbox", "--hide-scrollbars",
                    "--force-device-scale-factor=2", "--window-size=512,512", "--default-background-color=00000000",
                    f"--screenshot={tmp}/icon.png", page.as_uri()], check=True, stderr=subprocess.DEVNULL)
    image = Image.open(f"{tmp}/icon.png").convert("RGBA").crop((0, 0, 1024, 1024))
sizes = (256, 128, 64, 48, 32, 24, 20, 16)
drawn = [image.resize((n, n), Image.LANCZOS) for n in sizes]
drawn[0].save(here / "iDows.ico", sizes=[(n, n) for n in sizes], append_images=drawn[1:])
