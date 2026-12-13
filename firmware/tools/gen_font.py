#!/usr/bin/env python3
"""Generate firmware bitmap font tables from JetBrains Mono Bold.

Method (per font, chosen after comparing against direct FreeType-hinted
rendering at the target pixel sizes, thresholded the same way):

  * MICRO 5x7, BODY 6x7, HERO 7x11: downscale-from-80px wins for all
    three. Rasterize at 80px, downscale the ink crop (uniform scale
    from cap height, fit-width/fit-height clamps only where the glyph
    would overflow) with LANCZOS at threshold 110, and place it by
    baseline (see cell_bits).
  * Direct hinted rendering loses on every font: at ~10px MICRO ink is
    wider than the 5px cell (advance 6px - M/W/@ clip or fill in), at
    9px shapes distort (lopsided A/Y), at 8px Q loses its tail (Q = O)
    and G reads as 6. BODY at 11-12px is 7px wide/tall, so a/g/p/q
    clip into O-like blobs; at 8px m loses its middle stem and a
    breaks to a 3. HERO at 13-14px turns the dotted 0 into an 8 and
    shrinks every digit by a row; collapsing a 24px render to the
    7x11 source pattern thins/breaks stems and misplaces '.'. BOX
    (area) downscaling was also tried: more isolated pixels and more
    broken thin stems than LANCZOS at 110, so LANCZOS/110 stays.
  * Placement fix vs v3: the baseline *line* is placed at the cell's
    bottom edge (yoff = h - scaled(top-to-baseline distance)), so ink
    sitting on the baseline ends on the last row. v3 placed it at
    h-1, which floated x-height glyphs, '.', ':' and overshoot digits
    (HERO 6/7/9) one pixel above the baseline of caps/digits next to
    them. Descender glyphs that overflow are bottom-clamped, as before.

Tables spliced into services/ui_core.c:
  font_micro[95][5]       - 5x7, one byte per column, bit0 = top row
  font_micro_macro[2][5]  - U+014C, U+014D, same format
  font_body[95][9]        - 6x7 in rows 1..7 (bit5=col0..bit0=col5), blank pad rows
  font_body_macro[2][9]   - U+014C, U+014D, same format
  font_hero[17][11]       - 7x11 for "0123456789:.-/%V", bit10=col0..bit4=col6

Advances are unchanged (MICRO 6, BODY 8, HERO 16), so no layout shifts.
JetBrains Mono is OFL 1.1 licensed; these rasterized tables are the
derivative form used on-device. Host-only tool (PIL required).
"""
import glob
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

SRC = os.path.join(os.path.dirname(__file__), "..", "services", "ui_core.c")
THRESH = 110

def load_font(size):
    for p in ("/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Bold.ttf",
              "/usr/share/fonts/TTF/JetBrainsMonoNLNerdFont-Bold.ttf",
              "/usr/share/fonts/TTF/HackNerdFontMono-Bold.ttf"):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    hits = sorted(glob.glob("/usr/share/fonts/**/*Mono*Bold*.ttf", recursive=True))
    if hits:
        return ImageFont.truetype(hits[0], size)
    sys.exit("no mono bold TTF found")

FONT = load_font(80)
ASC, DESC = FONT.getmetrics()

def _ink_box(ch):
    cell = Image.new("L", (240, ASC + DESC), 0)
    cd = ImageDraw.Draw(cell)
    cd.text((0, 0), ch, font=FONT, fill=255, anchor="la")
    return cell

CAP_H = None
def _cap_height():
    global CAP_H
    if CAP_H is None:
        bb = _ink_box("H").getbbox()
        CAP_H = bb[3] - bb[1]
    return CAP_H

def cell_bits(ch, w, h):
    """Uniform scale (from cap height) + baseline placement, so
    relative glyph sizes/positions survive: '.' is a small low dot,
    quotes stay high, caps fill the cell height. The baseline line
    (just below ink that sits on it) maps to the cell's bottom edge,
    so baseline-sitting ink ends on row h-1; glyphs taller than the
    cell after scaling (descenders, '/') are bottom-clamped."""
    if ch == " ":
        return [[0] * w for _ in range(h)]
    cell = _ink_box(ch)
    bbox = cell.getbbox()
    if bbox is None:
        return [[0] * w for _ in range(h)]
    crop = cell.crop(bbox)
    bw, bh = crop.size
    scale = h / _cap_height()
    # fit-width / fit-height clamps only where the uniform scale overflows
    scale = min(scale, w / bw)
    if bh * scale > h:
        scale = h / bh
    nw = max(1, round(bw * scale))
    nh = max(1, round(bh * scale))
    small = crop.resize((nw, nh), Image.LANCZOS)
    canvas = Image.new("L", (w, h), 0)
    # ASC - bbox[1] is the top-to-baseline distance in source pixels.
    yoff = h - round((ASC - bbox[1]) * scale)
    yoff = max(0, min(yoff, max(0, h - nh)))
    xoff = (w - nw) // 2
    canvas.paste(small, (xoff, yoff))
    px = canvas.load()
    return [[1 if px[x, y] >= THRESH else 0 for x in range(w)] for y in range(h)]

CHARS = [chr(c) for c in range(32, 127)]
# U+014C (O with macron), U+014D (o with macron): slot 0 / 1.
MACRO_CHARS = ["\u014c", "\u014d"]
MACRO_TAGS = ["U+014C", "U+014D"]

def micro_table():
    out = []
    for ch in CHARS:
        bits = cell_bits(ch, 5, 7)
        cols = []
        for x in range(5):
            b = 0
            for y in range(7):
                if bits[y][x]:
                    b |= 1 << y
            cols.append(b)
        out.append("    {" + ", ".join(f"0x{b:02X}" for b in cols) + f"}}, /* '{ch}' */")
    return "static const uint8_t font_micro[95][5] = {\n" + "\n".join(out) + "\n};"

def micro_macro_table():
    out = []
    for ch, tag in zip(MACRO_CHARS, MACRO_TAGS):
        bits = cell_bits(ch, 5, 7)
        cols = []
        for x in range(5):
            b = 0
            for y in range(7):
                if bits[y][x]:
                    b |= 1 << y
            cols.append(b)
        out.append("    {" + ", ".join(f"0x{b:02X}" for b in cols) + f"}}, /* {tag} */")
    return "static const uint8_t font_micro_macro[2][5] = {\n" + "\n".join(out) + "\n};"

def body_table():
    out = []
    for ch in CHARS:
        bits = cell_bits(ch, 6, 7)
        rows = [0]
        for y in range(7):
            b = 0
            for x in range(6):
                if bits[y][x]:
                    b |= 1 << (5 - x)
            rows.append(b)
        rows.append(0)
        out.append("    {" + ", ".join(f"0x{b:02X}" for b in rows) + f"}}, /* '{ch}' */")
    return "static const uint8_t font_body[95][9] = {\n" + "\n".join(out) + "\n};"

def body_macro_table():
    out = []
    for ch, tag in zip(MACRO_CHARS, MACRO_TAGS):
        bits = cell_bits(ch, 6, 7)
        rows = [0]
        for y in range(7):
            b = 0
            for x in range(6):
                if bits[y][x]:
                    b |= 1 << (5 - x)
            rows.append(b)
        rows.append(0)
        out.append("    {" + ", ".join(f"0x{b:02X}" for b in rows) + f"}}, /* {tag} */")
    return "static const uint8_t font_body_macro[2][9] = {\n" + "\n".join(out) + "\n};"

def hero_table():
    chars = "0123456789:.-/%V"
    out = []
    for ch in chars:
        bits = cell_bits(ch, 7, 11)
        rows = []
        for y in range(11):
            v = 0
            for x in range(7):
                if bits[y][x]:
                    v |= 1 << (10 - x)
            rows.append(v)
        out.append("    { " + ", ".join(f"0x{v:04X}" for v in rows) + f" }}, /* '{ch}' */")
    out.append("    { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 }  /* unused pad */")
    return "static const uint16_t font_hero[17][11] = {\n" + "\n".join(out) + "\n};"

def splice(s, pattern, repl):
    s2, n = re.subn(pattern, lambda _m: repl, s, count=1, flags=re.S)
    assert n == 1, pattern
    return s2

OFL_NOTE = ("/* Glyphs rasterized offline from JetBrains Mono Bold (OFL 1.1)\n"
            " * by tools/gen_font.py - do not hand-edit; regenerate instead. */\n")
MICRO_MACRO_NOTE = ("/* Macron glyphs: slot 0 = U+014C, slot 1 = U+014D (UTF-8 C5 8C / C5 8D),\n"
                    " * decoded as one advance by draw_text_at/ui_text_width. */\n")
BODY_MACRO_NOTE = MICRO_MACRO_NOTE

def main():
    s = open(SRC).read()
    # Drop OFL notes / macro tables from any previous run so re-running
    # this generator is idempotent instead of accumulating copies.
    s = re.sub(r"(?:/\* Glyphs rasterized offline from JetBrains Mono Bold \(OFL 1\.1\)\n"
               r" \* by tools/gen_font\.py - do not hand-edit; regenerate instead\. \*/\n)+", "", s)
    for pat in (r"(?:/\* Macron glyphs:[^\n]*\n(?: \*[^\n]*\n)?)?"
                r"static const uint8_t font_micro_macro\[2\]\[5\] = \{.*?\n\};\n",
                r"(?:/\* Macron glyphs:[^\n]*\n(?: \*[^\n]*\n)?)?"
                r"static const uint8_t font_body_macro\[2\]\[9\] = \{.*?\n\};\n"):
        s, _n = re.subn(pat, "", s, count=1, flags=re.S)
    s = splice(s, r"static const uint8_t font_micro\[95\]\[5\] = \{.*?\n\};",
               OFL_NOTE + micro_table() + "\n" + MICRO_MACRO_NOTE + micro_macro_table())
    s = splice(s, r"static const uint8_t font_body\[95\]\[9\] = \{.*?\n\};",
               body_table() + "\n" + BODY_MACRO_NOTE + body_macro_table())
    s = splice(s, r"static const uint16_t font_hero\[17\]\[11\] = \{.*?\n\};",
               hero_table())
    open(SRC, "w").write(s)
    print("font tables regenerated in", SRC)

if __name__ == "__main__":
    main()
