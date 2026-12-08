#!/usr/bin/env python3
"""Convert simulator PPM shots to PNGs (4x nearest-neighbour), applying
the recorded LCD backlight level (and display on/off) from each shot's
JSON sidecar, then build a contact sheet + index.html. PNGs left over
from older runs (no matching PPM) are deleted, except the contact
sheet (and index.html, which is rewritten).
Usage: python3 render.py [outdir]"""
import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else "out")
SCALE = 4
THUMB_W, THUMB_H = 256, 320


def convert(ppm: Path) -> Path:
    meta = {}
    sidecar = ppm.with_suffix(".json")
    if sidecar.exists():
        meta = json.loads(sidecar.read_text())
    img = Image.open(ppm).convert("RGB")
    level = meta.get("bl_level", 7)
    factor = (level / 7.0) if meta.get("display_on", 1) else 0.0
    if factor != 1.0:
        px = img.load()
        w, h = img.size
        for y in range(h):
            for x in range(w):
                r, g, b = px[x, y]
                px[x, y] = (int(r * factor), int(g * factor), int(b * factor))
    big = img.resize((img.width * SCALE, img.height * SCALE), Image.NEAREST)
    png = ppm.with_suffix(".png")
    big.save(png)
    return png


def main() -> int:
    ppms = sorted(OUT.glob("*.ppm"))
    if not ppms:
        print(f"no .ppm shots in {OUT}", file=sys.stderr)
        return 1
    pngs = [convert(p) for p in ppms]
    # Drop orphan PNGs from older/renamed runs so stale shots cannot
    # pollute the gallery; contact_sheet.png/index.html are regenerated.
    generated = {p.name for p in pngs}
    for stale in OUT.glob("*.png"):
        if stale.name not in generated and stale.name != "contact_sheet.png":
            stale.unlink()
    cols = 4
    rows = (len(pngs) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * THUMB_W, rows * (THUMB_H + 18)), (24, 24, 28))
    d = ImageDraw.Draw(sheet)
    for i, png in enumerate(pngs):
        x, y = (i % cols) * THUMB_W, (i // cols) * (THUMB_H + 18)
        thumb = Image.open(png).resize((THUMB_W, THUMB_H), Image.NEAREST)
        sheet.paste(thumb, (x, y))
        d.text((x + 4, y + THUMB_H + 4), png.stem, fill=(230, 230, 230))
    sheet_path = OUT / "contact_sheet.png"
    sheet.save(sheet_path)

    items = "\n".join(
        f'<figure><img src="{p.name}"><figcaption>{p.stem}</figcaption></figure>'
        for p in pngs
    )
    (OUT / "index.html").write_text(
        "<!doctype html><title>Lava A3 UI simulator</title>"
        "<style>body{background:#17171c;color:#eee;font-family:sans-serif}"
        "figure{display:inline-block;margin:8px}figcaption{text-align:center}"
        "img{image-rendering:pixelated;border:1px solid #444}</style>"
        f"<h1>Lava A3 UI simulator shots</h1><p><img src=\"contact_sheet.png\">"
        f"</p>{items}\n"
    )
    print(f"wrote {len(pngs)} PNGs + {sheet_path} + index.html")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
