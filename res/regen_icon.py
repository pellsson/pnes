#!/usr/bin/env python3
"""Makes the icon of the programs from res/iconfull.png:

  res/pnes.ico             for the executables (res/pnes.rc): every size Windows asks for
  studio/assets/logo.png   for the window of pnes-studio where an executable has no icon of its own

Run it when the picture has changed: python res/regen_icon.py
Needs Pillow (pip install pillow), which scales the picture down."""

import io
import os
import struct
import sys

try:
    from PIL import Image
except ImportError:
    sys.exit("regen_icon.py needs Pillow: pip install pillow")

RES = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(RES, "iconfull.png")
ICON = os.path.join(RES, "pnes.ico")
LOGO = os.path.join(os.path.dirname(RES), "studio", "assets", "logo.png")
# 16, 24, 32 and 48 at every scale from 100 to 250 percent, and the large ones of the file views.
SIZES = (16, 20, 24, 30, 32, 36, 40, 48, 60, 64, 72, 80, 96, 128, 256)
LOGO_SIZE = 192


def as_bitmap(im):
    """An image of an icon as Windows has always read them: a header that says twice the height, the pixels from
    the bottom row up as BGRA, and a mask of one bit a pixel that is set where the pixel is not there."""
    w, h = im.size
    alpha = im.getchannel("A").tobytes()
    pixels = im.tobytes("raw", "BGRA")
    mask_row = ((w + 31) // 32) * 4
    out = bytearray(struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0))
    for y in range(h - 1, -1, -1):
        out += pixels[y * w * 4:(y + 1) * w * 4]
    for y in range(h - 1, -1, -1):
        row = bytearray(mask_row)
        for x in range(w):
            if alpha[y * w + x] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        out += row
    return bytes(out)


def as_png(im):
    out = io.BytesIO()
    im.save(out, format="PNG", optimize=True)
    return out.getvalue()


def main():
    src = Image.open(SOURCE).convert("RGBA")
    if src.width != src.height:
        sys.exit("%s is %d by %d: an icon is square" % (SOURCE, src.width, src.height))

    # The large one is kept as a PNG, as Windows wants it. The others are bitmaps: not everything that reads an
    # icon takes a PNG for a small one.
    images = []
    for size in SIZES:
        im = src.resize((size, size), Image.Resampling.LANCZOS)
        images.append((size, as_png(im) if size >= 256 else as_bitmap(im)))

    with open(ICON, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(images)))
        offset = 6 + 16 * len(images)
        for size, data in images:
            f.write(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset))
            offset += len(data)
        for _, data in images:
            f.write(data)

    os.makedirs(os.path.dirname(LOGO), exist_ok=True)
    src.resize((LOGO_SIZE, LOGO_SIZE), Image.Resampling.LANCZOS).save(LOGO, format="PNG", optimize=True)

    print("%s: %d sizes (%s), %d bytes" % (os.path.relpath(ICON), len(images), ", ".join(str(s) for s in SIZES), os.path.getsize(ICON)))
    print("%s: %d by %d, %d bytes" % (os.path.relpath(LOGO), LOGO_SIZE, LOGO_SIZE, os.path.getsize(LOGO)))


if __name__ == "__main__":
    main()
