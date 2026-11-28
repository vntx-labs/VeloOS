#!/usr/bin/env python3
"""Build a compact Latin-1 PSF2 console font from a TrueType source."""

import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


def build_font(source: Path, destination: Path) -> None:
    font = ImageFont.truetype(str(source), 12)
    ascent, descent = font.getmetrics()
    baseline = (16 - ascent - descent) // 2 + ascent

    glyphs = bytearray()
    unicode_table = bytearray()
    for codepoint in range(256):
        image = Image.new("1", (8, 16))
        ImageDraw.Draw(image).text(
            (0, baseline), chr(codepoint), font=font, fill=1, anchor="ls"
        )
        for y in range(16):
            row = 0
            for x in range(8):
                if image.getpixel((x, y)):
                    row |= 0x80 >> x
            glyphs.append(row)
        unicode_table.extend(chr(codepoint).encode("utf-8"))
        unicode_table.append(0xFF)

    header = struct.pack(
        "<8I",
        0x864AB572,
        0,
        32,
        1,
        256,
        16,
        16,
        8,
    )
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(header + glyphs + unicode_table)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} INPUT.ttf OUTPUT.psf")
    build_font(Path(sys.argv[1]), Path(sys.argv[2]))
