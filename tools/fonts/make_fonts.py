#!/usr/bin/env python3
"""Make heart_link_amoled/smooth_fonts.h: smooth (anti-aliased) text for the
AMOLED screen, from the Inter typeface (SIL Open Font License, see OFL.txt).

Usage:  python3 tools/fonts/make_fonts.py [path/to/inter/folder]
Needs:  Python 3 with Pillow (pip install pillow). Inter's .otf files come with
        the font (https://github.com/rsms/inter/releases); on Debian/Ubuntu,
        apt install fonts-inter puts them in /usr/share/fonts/opentype/inter.

Each character is stored as a little picture with 16 shades (4 bits a pixel),
so its edges fade smoothly into the background. Characters 32-126 (plain
ASCII), plus character 3 as a heart, like the board's built-in font.
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "heart_link_amoled", "smooth_fonts.h")
INTER = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/opentype/inter"
HEART_FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"   # Inter has no heart

# name in the sketch, Inter file, size in pixels. The sketch's drawCentered()
# text size 2 / 3 / 4 maps to these; the capital letters come out about as
# tall as the old pixel font's (14 / 21 / 28 pixels).
FONTS = [
    ("FONT_SMALL", "Inter-Medium.otf", 19),
    ("FONT_MEDIUM", "Inter-SemiBold.otf", 29),
    ("FONT_LARGE", "Inter-Bold.otf", 39),
]


def render(font, ch):
    """The character's picture (a Pillow "L" image, or None if blank), the
    position of its top left corner from the pen (x) and from the baseline
    (y, negative = above), and how far the pen moves on."""
    adv = round(font.getlength(ch))
    left, top, right, bottom = font.getbbox(ch, anchor="ls")
    if right <= left or bottom <= top:
        return None, 0, 0, adv
    img = Image.new("L", (right - left, bottom - top), 0)
    ImageDraw.Draw(img).text((-left, -top), ch, font=font, fill=255, anchor="ls")
    return img, left, top, adv


def heart(cap):
    """A heart as tall as a capital letter, from DejaVu Sans."""
    size = cap
    for _ in range(20):   # find the size whose heart is cap pixels tall
        f = ImageFont.truetype(HEART_FONT, size)
        l, t, r, b = f.getbbox("♥", anchor="ls")
        if b - t >= cap:
            break
        size += 1
    img, x, y, adv = render(f, "♥")
    return img, x, -cap, img.width + max(2, cap // 5)   # sits on the baseline, top at cap height


def main():
    out = []
    out.append("// Smooth text for the AMOLED screen: made by tools/fonts/make_fonts.py, don't edit.")
    out.append("// Letters from Inter, (c) 2016-2023 The Inter Project Authors, SIL Open Font")
    out.append("// License 1.1 (tools/fonts/OFL.txt). The heart is from DejaVu Sans (free licence).")
    out.append("#pragma once")
    out.append("#include <stdint.h>")
    out.append("")
    out.append("struct SmoothGlyph {")
    out.append("  uint32_t offset;     // where its picture starts in the font's bitmap, in bytes")
    out.append("  uint8_t  w, h;       // picture size in pixels (2 pixels a byte, rows start on a new byte)")
    out.append("  int8_t   x, y;       // its top left corner, from the pen (y: from the baseline, up is negative)")
    out.append("  uint8_t  advance;    // how far the pen moves on")
    out.append("};")
    out.append("struct SmoothFont {")
    out.append("  const uint8_t *bitmap;")
    out.append("  const SmoothGlyph *glyphs;   // characters 32-126; glyphs[95] is character 3 (a heart)")
    out.append("  uint8_t capHeight;           // how tall a capital letter is")
    out.append("  uint8_t lineHeight;          // from one line to the next")
    out.append("};")
    out.append("")
    total = 0
    for name, file, px in FONTS:
        font = ImageFont.truetype(os.path.join(INTER, file), px)
        cap = -font.getbbox("H", anchor="ls")[1]
        glyphs, data = [], bytearray()
        for code in list(range(32, 127)) + [3]:
            if code == 3:
                img, x, y, adv = heart(cap)
            else:
                img, x, y, adv = render(font, chr(code))
            if img is None:
                glyphs.append((len(data), 0, 0, 0, 0, adv))
                continue
            glyphs.append((len(data), img.width, img.height, x, y, adv))
            px_ = img.load()
            for row in range(img.height):
                for col in range(0, img.width, 2):
                    a = (px_[col, row] * 15 + 127) // 255
                    b = (px_[col + 1, row] * 15 + 127) // 255 if col + 1 < img.width else 0
                    data.append((a << 4) | b)
        lower = name.lower()
        out.append(f"// {file}, {px} pixels: {len(data)} bytes")
        out.append(f"static const uint8_t {lower}_bitmap[] = {{")
        for i in range(0, len(data), 24):
            out.append("  " + ", ".join(f"0x{b:02x}" for b in data[i:i + 24]) + ",")
        out.append("};")
        out.append(f"static const SmoothGlyph {lower}_glyphs[] = {{")
        for code, g in zip(list(range(32, 127)) + [3], glyphs):
            label = "heart" if code == 3 else repr(chr(code))
            out.append(f"  {{{g[0]}, {g[1]}, {g[2]}, {g[3]}, {g[4]}, {g[5]}}},   // {label}")
        out.append("};")
        line = round(px * 1.25)
        out.append(f"static const SmoothFont {name} = {{{lower}_bitmap, {lower}_glyphs, {cap}, {line}}};")
        out.append("")
        total += len(data)
    with open(OUT, "w") as f:
        f.write("\n".join(out))
    print(f"Wrote {os.path.normpath(OUT)} ({total} bytes of letters)")


if __name__ == "__main__":
    main()
