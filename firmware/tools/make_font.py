"""Rasterize the OFL Noto Sans SC font for the controller (requires Pillow)."""

import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


RANGES = [(0x20, 0xFF), (0x2000, 0x206F), (0x3000, 0x30FF),
          (0x4E00, 0x9FFF), (0xFF00, 0xFFEF)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("font", type=Path, help="Noto Sans SC TrueType file")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    font = ImageFont.truetype(str(args.font), 16)

    with args.output.open("wb") as output:
        for first, last in RANGES:
            for codepoint in range(first, last + 1):
                char = chr(codepoint)
                bitmap = Image.new("1", (16, 20))
                ImageDraw.Draw(bitmap).text((0, 15), char, font=font, fill=1, anchor="ls")
                advance = max(4, min(16, round(font.getlength(char))))
                output.write(bytes([advance]))
                output.write(bitmap.tobytes())


if __name__ == "__main__":
    main()
