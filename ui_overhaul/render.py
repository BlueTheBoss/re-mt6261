#!/usr/bin/env python3
"""UI overhaul proposal renderer (separate from firmware).

Draws every proposed screen at true device geometry (128x160, SUPER=4x
supersample) using the "refined brutalist" direction: hard-shadow cards,
ice-blue accent on deep navy, high-contrast type hierarchy, peek-rail Home, pill toggles,
truncation helpers, animated-sheet-friendly layouts.

This is a *design proposal*, not firmware code. If adopted, it maps back
onto firmware/services/ui_shell.c (+ icon bitmaps/theme tokens in
ui_core.c) with the renderer/input/power engine unchanged. Typography
here approximates FONT_MICRO (5x7) / FONT_BODY (6x9) / FONT_HERO roles.

Usage:  python3 render.py [--shots-only]
Outputs: out/<nn_name>.png, out/contact_sheet.png, index.html (gallery site)
"""
import calendar
import glob
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
S = 4                      # supersample
W, H = 128, 160
VW, VH = W * S, H * S

# ---------------------------------------------------------------- tokens
def hx(c):
    c = c.lstrip("#")
    return tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))

TOK = {  # DEFAULT: Mono Ice (variant L) - silver-blue monochrome
    "bg":       hx("0A0E13"),
    "surface":  hx("151B24"),
    "surface2": hx("1F2936"),
    "ink":      hx("030507"),
    "fg":       hx("EDF3FA"),
    "muted":    hx("8FA3B8"),
    "accent":   hx("C7D5E8"),   # pale silver-blue (inverted hierarchy)
    "accent_fg": hx("111A26"),
    "accent2":  hx("7FB2E5"),   # soft blue, telemetry only
    "ok":       hx("63B995"),
    "warn":     hx("E8C84B"),
    "err":      hx("E06C5C"),
    "dim":      hx("2E3A49"),
}

def _font(sz_dev, bold=True):
    w = "Bold" if bold else "Regular"
    cands = [
        f"/usr/share/fonts/TTF/JetBrainsMonoNerdFont-{w}.ttf",
        f"/usr/share/fonts/TTF/JetBrainsMonoNLNerdFont-{w}.ttf",
        f"/usr/share/fonts/TTF/HackNerdFontMono-{w}.ttf",
        f"/usr/share/fonts/TTF/JetBrainsMonoNerdFontMono-{w}.ttf",
        f"/usr/share/fonts/truetype/dejavu/DejaVuSansMono-{w}.ttf",
    ]
    for p in cands:
        if os.path.exists(p):
            return ImageFont.truetype(p, int(sz_dev * S))
    hits = sorted(glob.glob(f"/usr/share/fonts/**/*Mono*{w}*.ttf", recursive=True))
    if hits:
        return ImageFont.truetype(hits[0], int(sz_dev * S))
    return ImageFont.load_default()

# Device-px em sizes -> FONT_MICRO ~7, FONT_BODY ~10, TITLE ~11, HERO digits ~20
F_MICRO = _font(7)
F_SMALL = _font(8)
F_BODY = _font(10)
F_TITLE = _font(11)
F_HERO = _font(21)
F_ROW = _font(9)    # filename rows: between MICRO and BODY, buys name width
F_HEX = _font(6)    # hex dump stays dense-class (exception to BODY-primary)
# Regular-weight counterparts: secondary/muted text. Hierarchy = weight +
# colour + size (firmware bitmap fonts map this to size/colour/tracking).
F_MICRO_R = _font(7, bold=False)
F_SMALL_R = _font(8, bold=False)
F_BODY_R = _font(10, bold=False)
F_ROW_R = _font(9, bold=False)

APPS = [  # (name, icon) - same order/set as firmware APPS[]
    ("FILES", "files"), ("SIG", "signal"), ("SETUP", "settings"),
    ("TIMER", "stopwatch"), ("ABOUT", "about"), ("CALC", "calc"),
    ("COUNT", "countdown"), ("CAL", "calendar"), ("READ", "reader"),
    ("MON", "monitor"), ("LAB", "lab"), ("TORCH", "torch"),
    ("SNAKE", "snake"), ("SIMON", "simon"), ("MUSIC", "music"),
    ("PHOTO", "image"),
]

# ---------------------------------------------------------------- canvas
class K:
    def __init__(self):
        self.img = Image.new("RGB", (VW, VH), TOK["bg"])
        self.d = ImageDraw.Draw(self.img)

    # -- primitives (device coords) --
    def rect(self, x, y, w, h, fill=None, outline=None, width=1):
        self.d.rectangle([x * S, y * S, (x + w) * S - 1, (y + h) * S - 1],
                         fill=fill, outline=outline, width=max(1, int(width * S)) if outline else 1)

    def line(self, points, fill, width=1):
        pts = [(x * S, y * S) for x, y in points]
        self.d.line(pts, fill=fill, width=max(1, int(width * S)), joint="curve")

    def card(self, x, y, w, h, fill=None, focus=False, shadow=True, border=None):
        fill = TOK["accent"] if focus else (fill or TOK["surface"])
        if shadow and not focus:
            self.rect(x + 2, y + 2, w, h, fill=TOK["ink"])
        if focus:
            self.rect(x, y, w, h, fill=TOK["ink"])
            self.rect(x + 1, y + 1, w - 2, h - 2, fill=fill)
            self.rect(x, y, w, h, outline=TOK["ink"], width=1)
            self.brackets(x + 1.5, y + 1.5, w - 3, h - 3)
        else:
            self.rect(x, y, w, h, fill=fill, outline=border or TOK["ink"], width=1)

    def txt(self, x, y, s, font=None, fill=None, align="left", track=0):
        font = font or F_BODY
        fill = fill or TOK["fg"]
        if track:
            widths = [self.d.textlength(ch, font=font) / S for ch in s]
            w = sum(widths) + track * max(0, len(s) - 1)
            if align == "center":
                x = x - w / 2
            elif align == "right":
                x = x - w
            cx = x
            for ch, cw in zip(s, widths):
                self.d.text((cx * S, y * S), ch, font=font, fill=fill, anchor="la")
                cx += cw + track
            return
        w = self.d.textlength(s, font=font)
        if align == "center":
            x = x - w / (2 * S)
        elif align == "right":
            x = x - w / S
        self.d.text((x * S, y * S), s, font=font, fill=fill, anchor="la")

    def brackets(self, x, y, w, h, col=None, ln=5):
        """HUD corner ticks - the universal focus marker (works in color too)."""
        col = col or TOK["accent_fg"]
        for (cx, cy, dx, dy) in [(x, y, 1, 1), (x + w - 1, y, -1, 1),
                                 (x, y + h - 1, 1, -1), (x + w - 1, y + h - 1, -1, -1)]:
            self.line([(cx, cy), (cx + dx * ln, cy)], col, 1)
            self.line([(cx, cy), (cx, cy + dy * ln)], col, 1)

    def mini_bot(self, x, y, state="idle", col=None):
        """Tiny strip mascot: robot head reacting to the service state."""
        col = col or (TOK["dim"] if state == "idle" else TOK["accent"])
        self.rect(x + 1, y + 2, 12, 8, outline=col, width=1)
        self.line([(x + 7, y + 2), (x + 7, y)], col, 1)
        self.rect(x + 6, y - 1, 2, 2, fill=col)
        if state == "idle":        # sleepy: closed eyes + zzz
            self.line([(x + 4, y + 5), (x + 6, y + 5)], col, 1)
            self.line([(x + 8, y + 5), (x + 10, y + 5)], col, 1)
            self.txt(x + 14, y - 1, "z", F_MICRO, TOK["dim"])
        elif state == "torch":     # star eyes
            for ex in (x + 4, x + 9):
                self.line([(ex, y + 4), (ex + 2, y + 6)], col, 1)
                self.line([(ex + 2, y + 4), (ex, y + 6)], col, 1)
        else:                      # focused: dot eyes (+ antenna via col)
            self.rect(x + 4, y + 5, 2, 2, fill=col)
            self.rect(x + 8, y + 5, 2, 2, fill=col)

    def tw(self, s, font):
        return self.d.textlength(s, font=font) / S

    def segbar(self, x, y, w, h, filled, total, on=None, off=None):
        on = on or TOK["accent"]
        off = off or TOK["surface2"]
        if total <= 0:
            return
        pitch = w / total
        segw = max(1, int(pitch - 1))
        for i in range(total):
            self.rect(x + i * pitch, y, segw, h, fill=on if i < filled else off)

    def scrollbar(self, x, y, h, first, total, visible):
        self.rect(x - 1, y, 3, h, fill=TOK["surface2"])
        if total > 0:
            bh = max(4, int(h * visible / total))
            by = y + int((h - bh) * first / max(1, total - visible))
            self.rect(x - 1, by, 3, bh, fill=TOK["muted"])

    # -- chrome --
    def status(self, bat=68, charging=False, low=False):
        col = TOK["err"] if low else TOK["muted"]
        self.txt(106, 2, f"{bat}%", F_MICRO_R, col, "right")
        # battery icon 90..104
        bx, by, bw, bh = 109, 3, 13, 8
        self.rect(bx, by, bw, bh, outline=TOK["accent"] if not low else TOK["err"], width=1)
        self.rect(bx + bw, by + 2, 2, bh - 4, fill=TOK["accent"] if not low else TOK["err"])
        segs = max(1, (bat * 3 + 50) // 100) if bat > 0 else 0
        for i in range(segs):
            self.rect(bx + 1 + i * 4, by + 1, 2, bh - 2, fill=TOK["ok"] if charging else (TOK["accent"] if not low else TOK["err"]))
        if charging:
            self.d.polygon([(116 * S, 0), (119 * S, 5 * S), (117 * S, 5 * S), (120 * S, 10 * S),
                            (113 * S, 6 * S), (115 * S, 6 * S)], fill=TOK["warn"])
        self.line([(0, 13.5), (127, 13.5)], TOK["ink"], 1)

    def softkeys(self, left="", center="", right="", focus_center=False):
        self.line([(0, 143.5), (127, 143.5)], TOK["ink"], 1)
        slots = [left, center, right]
        for i, lab in enumerate(slots):
            if not lab:
                continue
            x = 4 + i * 41
            if i == 1:  # centre softkey = primary action: always accent-filled
                self.rect(x, 146, 38, 13, fill=TOK["accent"])
                self.rect(x, 146, 38, 13, outline=TOK["ink"], width=1)
                self.txt(x + 19, 149, lab, F_MICRO, TOK["accent_fg"], "center", track=1)
                continue
            self.card(x, 146, 38, 13, shadow=True)
            self.txt(x + 19, 149, lab, F_MICRO, TOK["fg"], "center", track=1)

    def tag(self, s, x=8, y=16):
        self.txt(x, y, s, F_MICRO, TOK["accent2"], track=1.5)
        self.line([(8, y + 10), (118, y + 10)], TOK["dim"], 1)  # section rule

    def dim(self, alpha=150):
        black = Image.new("RGB", (VW, VH), (0, 0, 0))
        self.img.paste(Image.blend(self.img, black, alpha / 255.0), (0, 0))
        self.d = ImageDraw.Draw(self.img)

    # -- icons (16x16 device, stroke ~1.2) --
    def icon(self, name, x, y, size=16, col=None):
        col = col or TOK["accent"]
        u = size / 16.0
        def R(dx, dy, dw, dh, fill=None, outline=None):
            self.rect(x + dx * u, y + dy * u, dw * u, dh * u, fill=fill, outline=outline, width=1)
        def L(pts):
            self.line([(x + px * u, y + py * u) for px, py in pts], col, 1.2)
        def E(dx, dy, dw, dh, fill=None, outline=None):
            self.d.ellipse([ (x + dx * u) * S, (y + dy * u) * S,
                             (x + (dx + dw) * u) * S, (y + (dy + dh) * u) * S],
                           fill=fill, outline=outline, width=max(1, int(1.2 * S)) if outline else 1)
        if name == "files":
            R(1, 4, 14, 10, outline=col); R(1, 4, 6, 3, fill=col)
            L([(3, 8), (13, 8)]); L([(3, 11), (10, 11)])
        elif name == "signal":
            for i, hh in enumerate((4, 7, 10, 13)):
                R(2 + i * 3.5, 14 - hh, 2.2, hh, fill=col)
        elif name == "settings":
            for k in range(8):
                a = k * math.pi / 4
                tx = 8 + 6.0 * math.cos(a) - 1.1
                ty = 8 + 6.0 * math.sin(a) - 1.1
                R(tx, ty, 2.2, 2.2, fill=col)
            E(3.5, 3.5, 9, 9, fill=col)
            E(6.2, 6.2, 3.6, 3.6, fill=TOK["bg"])
        elif name == "stopwatch":
            E(3, 5, 10, 10, outline=col); L([(8, 2), (8, 5)]); R(6, 1, 4, 2, fill=col)
            L([(8, 8), (8, 11)]); L([(8, 8), (11, 9)])
        elif name == "about":
            E(2, 2, 12, 12, outline=col); R(7.2, 4, 1.6, 2, fill=col); R(7.2, 8, 1.6, 5, fill=col)
        elif name == "calc":
            R(3, 2, 10, 12, outline=col); R(5, 4, 6, 3, fill=col)
            for r_ in range(2):
                for c_ in range(3):
                    R(5 + c_ * 2.4, 9 + r_ * 2.4, 1.4, 1.4, fill=col)
        elif name == "countdown":
            L([(4, 2), (12, 2)]); L([(4, 14), (12, 14)]); L([(4, 2), (12, 14)]); L([(12, 2), (4, 14)])
            L([(6.5, 5), (9.5, 5)]); L([(7, 11), (9, 11)])
        elif name == "calendar":
            R(2, 3, 12, 11, outline=col); R(2, 3, 12, 3, fill=col)
            for dx, dy in [(4, 8), (7.5, 8), (11, 8), (4, 11), (7.5, 11)]:
                R(dx, dy, 1.6, 1.6, fill=col)
        elif name == "reader":
            R(4, 2, 9, 12, outline=col); L([(4, 2), (4, 14)])
            L([(7, 6), (11, 6)]); L([(7, 9), (11, 9)])
        elif name == "monitor":
            R(2, 3, 12, 10, outline=col); L([(8, 13), (8, 15)])
            L([(3, 8), (6, 8), (7, 5), (9, 11), (10, 8), (13, 8)])
        elif name == "lab":
            L([(6, 2), (10, 2)]); L([(7, 2), (7, 6)]); L([(10, 2), (10, 6)])
            L([(7, 6), (3.5, 13)]); L([(10, 6), (12.5, 13)]); L([(3.5, 13), (12.5, 13)])
            L([(5.5, 10), (10.5, 10)])
        elif name == "torch":
            self.d.polygon([((x + 5 * u) * S, (y + 2 * u) * S), ((x + 11 * u) * S, (y + 2 * u) * S),
                            ((x + 10 * u) * S, (y + 8 * u) * S), ((x + 6 * u) * S, (y + 8 * u) * S)],
                           outline=col, width=max(1, int(1.2 * S)))
            R(6.5, 8, 3, 6, outline=col); L([(8, 11), (8, 13)])
        elif name == "snake":
            pts = [(3, 11), (8, 11), (8, 5), (13, 5), (13, 10)]
            for (ax, ay), (bx, by) in zip(pts, pts[1:]):
                L([(ax, ay), (bx, by)])
            E(11.5, 8, 3, 3, fill=col)
        elif name == "simon":
            cx, cy = 8, 8
            for (px, py, qx, qy) in [(2, 2, 7, 7), (9, 2, 14, 7), (2, 9, 7, 14), (9, 9, 14, 14)]:
                self.d.polygon([((x + cx * u) * S, (y + cy * u) * S),
                                ((x + px * u) * S, (y + py * u) * S),
                                ((x + qx * u) * S, (y + qy * u) * S)], fill=col)
            E(6.5, 6.5, 3, 3, fill=TOK["bg"])
        elif name == "music":
            L([(6, 12), (6, 3)]); L([(6, 3), (13, 2)]); L([(13, 2), (13, 11)])
            E(3.5, 10, 5, 4, fill=col); E(10.5, 9, 5, 4, fill=col)
        elif name == "image":
            R(2, 3, 12, 10, outline=col)
            self.d.polygon([((x + 2 * u) * S, (y + 13 * u) * S), ((x + 7 * u) * S, (y + 7 * u) * S),
                            ((x + 10 * u) * S, (y + 10 * u) * S), ((x + 12 * u) * S, (y + 8 * u) * S),
                            ((x + 14 * u) * S, (y + 13 * u) * S)], outline=col, width=max(1, int(1.2 * S)))
            E(4, 5, 2.4, 2.4, fill=col)
        elif name == "doc":
            R(4, 2, 8, 12, outline=col); L([(6, 6), (10, 6)]); L([(6, 9), (10, 9)]); L([(6, 12), (9, 12)])
        elif name == "folder":
            R(1, 4, 14, 10, outline=col); R(1, 4, 6, 3, fill=col)
        elif name == "pause":
            R(5, 3, 2.4, 10, fill=col); R(9, 3, 2.4, 10, fill=col)
        else:
            R(4, 4, 8, 8, outline=col)

    # -- list row --
    def row(self, y, label, value="", focused=False, icon=None, vcol=None,
            pill=None, h=20, label_col=None):
        if focused:
            self.rect(4, y, 120, h, fill=TOK["accent"])
            self.rect(4, y, 120, h, outline=TOK["ink"], width=1)
            self.brackets(5, y + 1, 118, h - 2, ln=4)
            lc, vc = TOK["accent_fg"], TOK["accent_fg"]
        else:
            lc = label_col or TOK["fg"]
            vc = vcol or TOK["muted"]
        lx = 8
        if icon:
            self.icon(icon, lx, y + (h - 14) // 2, 14, TOK["accent_fg"] if focused else TOK["accent"])
            lx += 18
        if not focused:  # hairline separator under unfocused rows
            self.line([(8, y + h - 1), (118, y + h - 1)], TOK["surface2"], 1)
        self.txt(lx, y + 4, label, F_BODY if focused else F_BODY_R, lc)
        if pill is not None:
            pw = 26
            px = 124 - pw - 6
            on = bool(pill)
            if on:
                self.rect(px, y + 3, pw, 12, fill=TOK["accent"] if not focused else TOK["accent_fg"])
                self.txt(px + pw / 2, y + 5, "ON", F_MICRO, TOK["accent_fg"] if not focused else TOK["accent"], "center")
            else:
                self.rect(px, y + 3, pw, 12, outline=TOK["muted"], width=1)
                self.txt(px + pw / 2, y + 5, "OFF", F_MICRO, vc, "center")
        elif value:
            self.txt(118, y + 5, value, F_BODY if focused else F_BODY_R, vc, "right")

def trunc(s, maxch):
    """Truncate keeping the extension: VERYLONGNAME.TXT -> VERYLONG~.TXT."""
    if len(s) <= maxch:
        return s
    stem, dot, ext = s.rpartition(".")
    if dot and 0 < len(ext) <= 4:
        keep = maxch - len(ext) - 2  # room for "~."
        return stem[:keep] + "~." + ext
    return s[:maxch - 1] + "~"

# ---------------------------------------------------------------- screens
def _draw_bootlog(k):
    k.txt(8, 18, "KŌZŌ OS", F_MICRO, TOK["accent2"], track=2)
    k.line([(8, 28), (120, 28)], TOK["dim"], 1)
    lines = [("BIOS", "V2.0", TOK["fg"]), ("MEMORY", "OK", TOK["accent2"]),
             ("DISPLAY", "OK", TOK["accent2"]), ("STORAGE", "OK", TOK["accent2"]), ("UI", "90%", TOK["fg"])]
    y = 36
    for lab, val, vc in lines:
        k.txt(8, y, lab, F_MICRO_R, TOK["muted"], track=1)
        lw = 8 + k.tw(lab, F_MICRO_R) + max(0, len(lab) - 1)
        vs = 118 - k.tw(val, F_SMALL)
        x = int(lw) + 6
        while x < vs - 4:  # dotted leader to the value column
            k.rect(x, y + 5, 2, 1, fill=TOK["surface2"])
            x += 4
        k.txt(118, y, val, F_SMALL, vc, "right")
        y += 15
    k.segbar(8, y + 2, 112, 2, 9, 10)
    k.rect(8, y + 8, 5, 8, fill=TOK["accent"])  # block cursor
    k.txt(118, 132, "ARMEVOX", F_MICRO_R, TOK["dim"], "right", track=1)

def scr_boot(k):
    k.status()
    _draw_bootlog(k)

def _draw_bigdate(k, bat=68, strip="idle", banner=None, dy=0):
    # top row: time (+muted seconds); battery bar only - the status bar
    # already shows %, so no duplicate battery label here.
    k.txt(8, 18 + dy, "7:07", F_BODY, TOK["fg"])
    k.txt(10 + k.tw("7:07", F_BODY), 19 + dy, ":32", F_BODY_R, TOK["muted"])
    k.txt(13 + k.tw("7:07", F_BODY) + k.tw(":32", F_BODY_R), 19 + dy, "PM", F_MICRO, TOK["accent2"], track=1)
    k.segbar(88, 22 + dy, 30, 3, max(0, (bat * 8) // 100), 8,
             on=TOK["err"] if banner == "low" else TOK["accent"])
    fx = _font(34)
    k.txt(8, 38 + dy, "08", fx, TOK["fg"])
    k.txt(56, 42 + dy, "DECEMBER", F_BODY, TOK["accent"], track=0.5)
    k.txt(56, 57 + dy, "2026", F_SMALL_R, TOK["muted"])
    k.txt(56, 69 + dy, "TUESDAY", F_MICRO_R, TOK["muted"], track=1)
    k.line([(8, 82 + dy), (120, 82 + dy)], TOK["dim"], 1)
    rows = [("TRACK", "NO TRACK", TOK["muted"], False),
            ("TIMER", "04:58" if strip == "countdown" else "--:--",
             TOK["accent2"] if strip == "countdown" else TOK["muted"], strip == "countdown"),
            ("TORCH", "ON" if strip == "torch" else "OFF",
             TOK["ok"] if strip == "torch" else TOK["muted"], strip == "torch")]
    y = 90 + dy
    for lab, val, vc, hot in rows:
        k.txt(8, y, lab, F_MICRO_R, TOK["muted"], track=1)
        k.txt(118, y, val, F_SMALL if hot else F_SMALL_R, vc, "right")
        k.line([(8, y + 11), (118, y + 11)], TOK["surface2"], 1)
        y += 14

def scr_home(k, focus=0, strip="none", banner=None, toast=None, bat=68, charging=False):
    k.status(bat=bat, charging=charging, low=(banner == "low"))
    dy = 0
    if banner:
        bc = TOK["err"] if banner == "low" else TOK["warn"]
        k.rect(0, 14, 127, 11, fill=bc)
        msg = "LOW BATTERY 15% - PLUG IN" if banner == "low" else "CHARGING - 68%"
        k.txt(64, 16, msg, F_MICRO, TOK["ink"], "center")
        dy = 12
    _draw_bigdate(k, bat=bat, strip=strip, banner=banner, dy=dy)
    k.softkeys("", "APPS", "MORE")

def scr_home_carousel(k, focus=0, strip="none", bat=68):
    """Major concept B: full-bleed app cover. Focused app fills the panel;
    LEFT/RIGHT slides covers (existing snapshot-slide machinery)."""
    k.status(bat=bat)
    nm, ic = APPS[focus % len(APPS)]
    k.card(4, 16, 120, 96, focus=True, shadow=False)
    k.txt(12, 25, "19:07", F_SMALL, TOK["accent_fg"])
    k.txt(116, 25, f"{bat}%", F_SMALL, TOK["accent_fg"], "right")
    k.icon(ic, 46, 33, 36, TOK["accent_fg"])
    k.txt(64, 77, nm, F_TITLE, TOK["accent_fg"], "center", track=1)
    k.txt(64, 95, f"APP {focus % len(APPS) + 1:02d} OF 16", F_MICRO_R, TOK["accent_fg"], "center", track=1)
    k.line([(10, 58), (15, 64), (10, 70)], TOK["accent_fg"], 1.5)   # < peek hint
    k.line([(118, 58), (113, 64), (118, 70)], TOK["accent_fg"], 1.5)  # > peek hint
    k.rect(0, 30, 3, 64, fill=TOK["surface2"])   # neighbour slivers at screen edges
    k.rect(125, 30, 3, 64, fill=TOK["surface2"])
    k.card(4, 116, 120, 18)
    if strip == "countdown":
        k.mini_bot(10, 120, "run"); k.txt(28, 120, "TMR 04:58", F_BODY, TOK["fg"])
        k.segbar(8, 130, 112, 2, 6, 18)
    elif strip == "torch":
        k.mini_bot(10, 120, "torch"); k.txt(28, 120, "TORCH ON", F_BODY, TOK["fg"])
        k.segbar(8, 130, 112, 2, 18, 18)
    else:
        k.mini_bot(10, 120, "idle"); k.txt(28, 120, "NO TRACK", F_BODY_R, TOK["muted"])
    k.softkeys("APPS", "OPEN", "MORE")

def scr_home_widgets(k, focus=0, strip="none", bat=68):
    """Major concept A: widget stack. Clock widget, status widget,
    favourites row (LEFT/RIGHT selects, OK launches)."""
    k.status(bat=bat)
    # W1 clock
    k.card(4, 16, 120, 34)
    k.txt(12, 20, "19:07", F_HERO, TOK["fg"])
    k.txt(116, 22, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(84, 36, 32, 4, max(0, (bat * 8) // 100), 8)
    k.txt(12, 40, "TUE 08.12.2026", F_MICRO_R, TOK["muted"], track=0.5)
    # W2 status strip
    k.card(4, 54, 120, 18)
    if strip == "countdown":
        k.mini_bot(10, 58, "run"); k.txt(28, 58, "TMR 04:58", F_BODY, TOK["fg"])
        k.segbar(8, 68, 112, 2, 6, 18)
    else:
        k.mini_bot(10, 58, "idle"); k.txt(28, 58, "NO TRACK", F_BODY_R, TOK["muted"])
    # W3 favourites
    k.card(4, 76, 120, 44)
    k.txt(12, 80, "FAVOURITES", F_MICRO, TOK["accent2"], track=1.5)
    fav = focus % 4
    for i in range(4):
        nm, ic = APPS[i]
        cx = 16 + i * 28
        if i == fav:
            k.rect(cx - 4, 92, 24, 20, outline=TOK["accent"], width=1)
            k.brackets(cx - 4, 92, 24, 20, col=TOK["accent"], ln=4)
        k.icon(ic, cx, 94, 16, TOK["accent"] if i == fav else TOK["muted"])
        k.txt(cx + 8, 111, nm, F_MICRO_R, TOK["fg"] if i == fav else TOK["muted"], "center")
    k.softkeys("APPS", "OPEN", "MORE")

def scr_home_grid(k, focus=0, bat=68):
    """Major concept C: app grid. Compact header, 3x4 grid, page 1 of 2.
    Arrows move focus, OK launches, # pages."""
    k.status(bat=bat)
    k.card(4, 16, 120, 18)
    k.txt(12, 20, "19:07", F_BODY, TOK["fg"])
    k.txt(64, 21, "TUE 08.12", F_MICRO_R, TOK["muted"], "center")
    k.txt(116, 20, f"{bat}%", F_BODY, TOK["fg"], "right")
    for i in range(2):  # page dashes
        k.rect(59 + i * 7, 36, 4, 2, fill=TOK["accent"] if i == 0 else TOK["surface2"])
    focus %= 12
    for idx in range(12):
        nm, ic = APPS[idx]
        cx = 4 + (idx % 3) * 41
        cy = 40 + (idx // 3) * 25
        foc = (idx == focus)
        if foc:
            k.card(cx, cy, 38, 24, focus=True, shadow=False)
        else:
            k.card(cx, cy, 38, 24)
        k.icon(ic, cx + 13, cy + 2, 12, TOK["accent_fg"] if foc else TOK["accent"])
        k.txt(cx + 19, cy + 15, nm, F_MICRO_R, TOK["accent_fg"] if foc else TOK["fg"], "center")
    k.softkeys("", "OPEN", "MORE")

def scr_home_alt(k, focus=0):
    """Alt concept: list-first home (deck + drawer merged into one list)."""
    k.status()
    k.txt(8, 17, "19:07", F_TITLE, TOK["fg"])
    k.txt(118, 19, "TUE 08.12", F_MICRO_R, TOK["muted"], "right")
    k.segbar(8, 32, 112, 3, 5, 8)
    k.mini_bot(8, 38, "idle")
    k.txt(27, 41, "NO TRACK", F_BODY_R, TOK["muted"])
    y = 52
    for i in range(5):
        idx = focus + i
        if idx >= len(APPS):
            break
        nm, ic = APPS[idx]
        foc = (i == 0)
        if foc:
            k.rect(4, y, 120, 16, fill=TOK["accent"]); k.rect(4, y, 120, 16, outline=TOK["ink"], width=1)
            k.brackets(5, y + 1, 118, 14, ln=4)
        k.icon(ic, 8, y + 2, 12, TOK["accent_fg"] if foc else TOK["accent"])
        k.txt(24, y + 4, nm, F_ROW if foc else F_ROW_R, TOK["accent_fg"] if foc else TOK["fg"])
        k.txt(118, y + 4, ">", F_ROW, TOK["accent_fg"] if foc else TOK["muted"], "right")
        y += 17
    k.softkeys("APPS", "OPEN", "MORE")

def scr_boot_alt(k):
    """Alt concept: minimal boot - small emblem, hairline progress, no hero %."""
    k.status()
    k.rect(55, 27, 24, 16, fill=TOK["ink"])
    k.rect(52, 24, 24, 16, fill=TOK["accent"])
    k.rect(56, 29, 16, 6, fill=TOK["bg"])
    k.rect(60, 31, 3, 2, fill=TOK["accent"]); k.rect(67, 31, 3, 2, fill=TOK["accent"])
    k.line([(64, 24), (64, 19)], TOK["accent"], 1)
    k.d.ellipse([61 * S, 16 * S, 67 * S, 22 * S], fill=TOK["accent2"])
    k.txt(64, 48, "KŌZŌ OS", F_TITLE, TOK["accent"], "center", track=1)
    k.txt(64, 62, "BY ARMEVOX", F_MICRO_R, TOK["muted"], "center", track=2)
    k.segbar(16, 82, 96, 2, 9, 10)
    k.txt(112, 88, "90%", F_MICRO_R, TOK["muted"], "right")
    
def scr_launcher(k):
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(12, 19, "APPS", F_BODY, TOK["accent_fg"])
    k.txt(116, 20, "16", F_MICRO, TOK["accent_fg"], "right")
    rows = [(0, "FILES"), (1, "SIG"), (2, "SETUP"), (3, "TIMER"), (4, "ABOUT")]
    # display full names, not shorts, in drawer
    full = ["Files", "Signal", "Settings", "Stopwatch", "About"]
    for i in range(5):
        y = 36 + i * 18
        foc = (i == 0)
        nm, ic = APPS[i]
        k.row(y, full[i].upper(), "", focused=foc, icon=ic, h=17)
    k.txt(64, 130, "5 OF 16 APPS", F_MICRO_R, TOK["dim"], "center", track=1)
    k.scrollbar(122, 36, 90, 0, 16, 5)
    k.softkeys("APPS", "OPEN", "BACK")

def _settings(k, tag_s, rows, focus_i, soft=("", "OK", "BACK")):
    k.status()
    k.tag(tag_s)
    y = 27
    for i, (lab, val, pill) in enumerate(rows):
        k.row(y, lab, val, focused=(i == focus_i), pill=pill, h=17)
        y += 18
    k.scrollbar(122, 27, 108, max(0, focus_i - 2), 12, 6)
    k.softkeys(*soft)

def scr_settings_display(k):
    k.status(); k.tag("DISPLAY")
    # focused BRIGHT row: stepper + segments, value stays put
    y = 27
    k.rect(4, y, 120, 17, fill=TOK["accent"]); k.rect(4, y, 120, 17, outline=TOK["ink"], width=1)
    k.brackets(5, y + 1, 118, 15, ln=4)
    k.txt(8, y + 4, "BRIGHT", F_BODY, TOK["accent_fg"])
    k.txt(58, y + 4, "<", F_BODY, TOK["accent_fg"])
    k.txt(66, y + 4, "7", F_BODY, TOK["accent_fg"])
    k.txt(74, y + 4, ">", F_BODY, TOK["accent_fg"])
    k.segbar(86, y + 7, 32, 5, 7, 10, on=TOK["accent_fg"], off=hx("2B6CB8"))
    rows = [("TIMEOUT", "30S", None), ("DIM", "", True), ("KPD LIGHT", "AUTO", None), ("ANIM", "SMOOTH", None)]
    yy = y + 18
    for lab, val, pill in rows:
        k.row(yy, lab, val, pill=pill, h=17); yy += 18
    k.scrollbar(122, 27, 108, 0, 12, 6)
    k.softkeys("", "OK", "BACK")

def scr_settings_sound(k):
    _settings(k, "SOUND", [
        ("VOLUME", "", None), ("SILENT", "", False), ("CLICKS", "", True),
        ("VIBE", "", False), ("LOW CHIME", "", True)], 0)

def scr_diag(k):
    k.status(); k.tag("SYSTEM > DIAGNOSTICS")
    rows = [("BAT DIAG", "", None), ("SD INFO", "", None), ("LAST CRASH", "NONE", None),
            ("UART LOG", "INFO", None), ("PERF HUD", "", False)]
    y = 27
    for i, (lab, val, pill) in enumerate(rows):
        k.row(y, lab, val, focused=(i == 2), pill=pill, h=17,
              vcol=TOK["dim"] if (lab == "LAST CRASH") else None)
        y += 18
    k.txt(118, y + 4, "EXPORT SHOT >", F_MICRO, TOK["muted"], "right")
    k.softkeys("", "OK", "BACK")

def _file_rows(k, items, focus_i, y0=34):
    y = y0
    for i, (ic, nm, sz) in enumerate(items):
        foc = (i == focus_i)
        if foc:
            k.rect(4, y, 120, 17, fill=TOK["accent"]); k.rect(4, y, 120, 17, outline=TOK["ink"], width=1)
            k.brackets(5, y + 1, 118, 15, ln=4)
            lc = vc = TOK["accent_fg"]
        else:
            lc, vc = TOK["fg"], TOK["muted"]
        if not foc:  # hairline separator
            k.line([(8, y + 16), (118, y + 16)], TOK["surface2"], 1)
        k.icon(ic, 8, y + 2, 13, TOK["accent_fg"] if foc else TOK["accent"])
        # focused long names marquee-scroll (rendered mid-scroll):
        disp = nm[4:] if (foc and len(nm) > 12) else trunc(nm, 12)
        k.txt(25, y + 4, disp, F_ROW if foc else F_ROW_R, lc)
        if sz:
            k.txt(118, y + 4, sz, F_SMALL if foc else F_SMALL_R, vc, "right")
        y += 18
    return y

def scr_theme(k):
    """Better switcher: swatch rows, live preview on cursor move,
    OK/APPLY saves, CANCEL restores the pre-entry theme."""
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(12, 19, "THEME", F_BODY, TOK["accent_fg"])
    k.txt(116, 21, "20", F_MICRO, TOK["accent_fg"], "right")
    by_slug = {key: toks for key, _t, _d, toks in VARIANTS}
    # preview strip for the focused candidate (Midnight, mid-browse):
    # in firmware the whole screen re-themes live; this strip makes the
    # intent legible even in a static render.
    cand = by_slug["A_midnight"]
    k.card(4, 34, 120, 20)
    k.txt(12, 37, "PREVIEW", F_MICRO, TOK["muted"])
    k.txt(12, 45, "MIDNIGHT ELECTRIC", F_SMALL, TOK["fg"])
    for i, tk in enumerate(("bg", "surface", "accent", "accent2")):
        sx = 102 + (i % 2) * 9
        sy = 37 + (i // 2) * 9
        k.rect(sx, sy, 7, 7, fill=hx(cand[tk]), outline=TOK["ink"], width=1)
    rows = [("L_monoice", "MONO ICE", True, False),
            ("fw_obsidian", "OBSIDIAN", False, False),
            ("A_midnight", "MIDNIGHT", False, True),
            ("B_royal", "ROYAL COBALT", False, False)]
    y = 58
    for slug, nm, is_cur, foc in rows:
        toks = by_slug[slug]
        if foc:
            k.rect(4, y, 120, 17, fill=TOK["accent"]); k.rect(4, y, 120, 17, outline=TOK["ink"], width=1)
            k.brackets(5, y + 1, 118, 15, ln=4)
            lc = TOK["accent_fg"]
        else:
            lc = TOK["fg"]
        if is_cur:
            k.rect(8, y + 6, 5, 5, fill=TOK["accent"] if not foc else TOK["accent_fg"])
        k.txt(17, y + 4, nm, F_ROW, lc)
        for i, tk in enumerate(("bg", "surface", "accent", "accent2")):
            sx = 84 + i * 9
            k.rect(sx, y + 5, 7, 7, fill=hx(toks[tk]), outline=TOK["ink"], width=1)
        y += 17
    k.scrollbar(122, 58, 68, 0, 20, 4)
    k.softkeys("", "APPLY", "CANCEL")

def scr_files(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "/SD", F_BODY, TOK["accent"])
    k.txt(116, 21, "6 ITEMS", F_MICRO, TOK["muted"], "right")
    _file_rows(k, [
        ("doc", "DEMO.TXT", "19K"), ("music", "MUSIC002.WAV", "200K"),
        ("doc", "README.TXT", "512B"), ("image", "PHOTO001.BMP", "40K"),
        ("folder", "AUDIO", ""), ("doc", "VERYLONGNAME.TXT", "321B")], 0)
    k.softkeys("OPTS", "OPEN", "BACK")

def scr_files_sheet(k):
    scr_files(k)
    k.dim(150)
    k.card(4, 62, 120, 80, fill=TOK["surface"])
    k.txt(12, 66, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(116, 68, "19K", F_MICRO, TOK["muted"], "right")
    k.line([(12, 78), (118, 78)], TOK["ink"], 1)
    acts = [("OPEN", "doc", False), ("HEX VIEW", "hex", True), ("RENAME", "lab", False),
            ("DELETE", "doc", False), ("SAVE LOG", "reader", False)]
    y = 82
    for lab, ic, foc in acts:
        if foc:
            k.rect(8, y - 1, 110, 11, fill=TOK["accent"])
            k.txt(12, y + 1, lab, F_MICRO, TOK["accent_fg"])
        else:
            c = TOK["err"] if lab == "DELETE" else TOK["fg"]
            k.txt(12, y + 1, lab, F_MICRO, c)
        y += 12
    k.softkeys("", "SEL", "BACK")

def scr_hex(k):
    k.status()
    k.card(4, 16, 120, 15)
    k.txt(12, 19, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(116, 21, "19K", F_MICRO, TOK["muted"], "right")
    lines = [
        "0000  7B 23 21 2F 62 69 6E 7D",
        "0008  5B 64 65 6D 6F 5D 20 6C",
        "0010  61 76 61 20 61 33 20 62",
        "0018  61 72 65 2D 6D 65 74 61",
        "0020  6C 20 63 75 73 74 6F 6D",
        "0028  20 55 49 20 73 68 65 6C",
        "0030  6C 2E 20 54 68 69 73 20",
        "0038  66 69 6C 65 20 61 72 65",
    ]
    y = 38
    for s in lines:
        k.txt(6, y, s, F_HEX, TOK["fg"])
        y += 11
    k.txt(118, y + 2, "3/38", F_MICRO, TOK["muted"], "right")
    k.softkeys("PGUP", "PGDN", "BACK")

def scr_signal(k):
    k.status(); k.tag("VBAT SCOPE")
    k.card(4, 28, 120, 62)
    for gy in range(38, 86, 12):
        for gx in range(10, 120, 8):
            k.rect(gx, gy, 1, 1, fill=TOK["dim"])
    pts = []
    for i in range(28):
        x = 10 + i * 4
        yy = 58 + int(14 * math.sin(i * 0.9) + 5 * math.sin(i * 2.7))
        pts.append((x, yy))
    for dy, cc in ((-2, TOK["dim"]), (-1, TOK["accent2"])):  # phosphor persistence trail
        k.line([(x, y + dy) for x, y in pts], cc, 1)
    k.line(pts, TOK["accent"], 1.5)
    k.line([(10, 72), (118, 72)], TOK["accent2"], 1)
    for i, (lab, val, c) in enumerate([("RAW", "3940 MV", TOK["fg"]), ("FILT", "3921 MV", TOK["accent2"]),
                                       ("RANGE", "3880-3960", TOK["fg"])]):
        y = 96 + i * 14
        k.txt(8, y, lab, F_MICRO, TOK["muted"])
        k.txt(118, y + 1, val, F_BODY, c, "right")
    k.softkeys("", "PAUSE", "BACK")

def scr_stopwatch(k):
    k.status(); k.tag("STOPWATCH")
    k.card(4, 28, 120, 44)
    k.txt(64, 40, "00:01:38", F_HERO, TOK["fg"], "center")
    k.txt(64, 62, "RUNNING", F_MICRO, TOK["ok"], "center")
    for i, s in enumerate(["LAP 2   00:01:12", "LAP 1   00:00:44"]):
        y = 80 + i * 16
        k.txt(8, y, s, F_BODY, TOK["fg"] if i == 0 else TOK["muted"])
        k.line([(8, y + 12), (118, y + 12)], TOK["surface2"], 1)
    k.segbar(8, 116, 112, 4, 10, 18)
    k.softkeys("RESET", "STOP", "BACK")

def scr_about(k):
    k.status()
    k.icon("about", 56, 20, 16, TOK["accent"])
    k.txt(64, 40, "KŌZŌ OS", F_TITLE, TOK["fg"], "center")
    k.txt(64, 54, "BY ARMEVOX", F_MICRO, TOK["muted"], "center")
    rows = [("MODEL", "MT6261"), ("BUILD", "2026.12.13"), ("BATTERY", "68% 3940MV"),
            ("SD CARD", "OK"), ("PANEL", "ST7735S")]
    y = 70
    for lab, val in rows:
        k.txt(8, y, lab, F_MICRO, TOK["muted"])
        k.txt(118, y + 1, val, F_SMALL, TOK["fg"], "right")
        y += 14
    k.softkeys("", "CONTROLS", "BACK")

def scr_controls(k):
    k.status(); k.tag("CONTROLS")
    pairs = [("OK", "OPEN/CONFIRM"), ("LSK", "MORE/OPTIONS"), ("RSK", "BACK"),
             ("END", "GO HOME"), ("* HOLD", "LOCK"), ("# HOLD", "MUTE TOGGLE"),
             ("LSK HOLD", "QUICK SHEET"), ("END HOLD", "POWER MENU")]
    maxw = max(34, max(int(k.tw(a, F_MICRO)) + 8 for a, _ in pairs))
    y = 28
    for a, b in pairs:
        k.card(8, y, maxw, 11, fill=TOK["surface2"], shadow=False)
        k.txt(8 + maxw / 2, y + 2, a, F_MICRO, TOK["accent"], "center")
        k.txt(14 + maxw, y + 2, b, F_SMALL, TOK["fg"])
        y += 14
    k.softkeys("", "", "BACK")

def scr_text(k):
    k.status(); k.tag("SET TIME")
    k.card(14, 36, 100, 44)
    k.txt(64, 48, "7:07", F_HERO, TOK["fg"], "center")
    k.txt(64 + k.tw("7:07", F_HERO) / 2 + 4, 44, "PM", F_MICRO, TOK["accent2"], track=1)
    k.rect(98, 52, 5, 16, fill=TOK["accent"])  # caret block, clear of the glyphs
    k.card(46, 88, 36, 13, fill=TOK["surface2"], shadow=False)
    k.txt(64, 91, "123", F_MICRO, TOK["accent2"], "center")
    k.txt(64, 110, "KEYS 0-9, * MODE, # SPACE", F_MICRO, TOK["muted"], "center")
    k.softkeys("OK", "SET", "CANCEL")

def scr_calc(k):
    k.status(); k.tag("CALCULATOR")
    k.card(4, 28, 120, 42)
    k.txt(116, 33, "12 + 34 =", F_BODY, TOK["muted"], "right")
    k.txt(116, 44, "46", F_HERO, TOK["accent"], "right")
    ops = [("7", "8", "9", "/"), ("4", "5", "6", "x"), ("1", "2", "3", "-"), ("0", ".", "=", "+")]
    y = 78
    for r_ in ops:
        x = 10
        for j, cell in enumerate(r_):
            foc = (cell == "=")
            k.card(x, y, 24, 13, focus=foc, shadow=False)
            if cell == "=":  # drawn bars: the glyph sits on the cell border
                k.rect(x + 8, y + 4, 8, 2, fill=TOK["accent_fg"])
                k.rect(x + 8, y + 7, 8, 2, fill=TOK["accent_fg"])
            else:
                k.txt(x + 12, y + 3, cell, F_BODY, TOK["accent_fg"] if foc else TOK["fg"], "center")
            x += 28
        y += 16
    k.softkeys("CLR", "=", "BACK")

def scr_countdown(k):
    k.status(); k.tag("COUNTDOWN")
    k.card(4, 28, 120, 44)
    k.txt(64, 40, "04:58", F_HERO, TOK["fg"], "center")
    k.txt(64, 62, "RUNNING", F_MICRO, TOK["ok"], "center")
    chips = ["1M", "5M", "10M", "30M"]
    x = 10
    for i, c_ in enumerate(chips):
        foc = (i == 1)
        k.card(x, 80, 24, 14, focus=foc, shadow=False)
        k.txt(x + 12, 83, c_, F_MICRO, TOK["accent_fg"] if foc else TOK["fg"], "center")
        x += 28
    k.segbar(8, 104, 112, 5, 3, 18)
    k.txt(64, 116, "FINISHES WITH SOUND + VIBE", F_MICRO, TOK["dim"], "center")
    k.softkeys("", "PAUSE", "BACK")

def scr_calendar(k):
    k.status()
    k.txt(64, 17, "DECEMBER 2026", F_BODY, TOK["accent"], "center")
    days = ["MO", "TU", "WE", "TH", "FR", "SA", "SU"]
    x = 8
    for dname in days:
        k.txt(x + 8, 32, dname, F_MICRO, TOK["muted"], "center")
        x += 16
    weeks = calendar.monthcalendar(2026, 12)
    y = 44
    for wk in weeks:
        x = 8
        for ci, day in enumerate(wk):
            if day:
                if day == 8:  # today (sim RTC date)
                    k.card(x, y, 16, 13, focus=True, shadow=False)
                    k.txt(x + 8, y + 3, str(day), F_SMALL, TOK["accent_fg"], "center")
                else:  # weekends dimmed (cols 5,6 = SA/SU, Mon-first)
                    k.txt(x + 8, y + 3, str(day), F_SMALL,
                          TOK["muted"] if ci >= 5 else TOK["fg"], "center")
            x += 16
        y += 16
    k.txt(64, y + 2, "# NEXT MONTH", F_MICRO, TOK["dim"], "center")
    k.softkeys("PREV", "TODAY", "BACK")

def scr_reader_list(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "READER", F_BODY, TOK["accent"])
    k.txt(116, 21, "3 TXT", F_MICRO, TOK["muted"], "right")
    _file_rows(k, [("doc", "DEMO.TXT", "19K"), ("doc", "README.TXT", "512B"),
                   ("doc", "NOTES.TXT", "2K")], 0, y0=38)
    k.txt(64, 128, "ONLY .TXT FILES SHOWN", F_MICRO, TOK["dim"], "center")
    k.softkeys("", "OPEN", "BACK")

def scr_reader_text(k):
    k.status()
    k.card(4, 16, 120, 15)
    k.txt(12, 19, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(116, 21, "12%", F_MICRO, TOK["muted"], "right")
    lines = ["Lava A3 custom OS.", "This file is the", "fixture for the host", "simulator: long names,",
             "sliding 4K windows,", "word wrap and page", "keys all get", "exercised here."]
    y = 40
    for s in lines:
        k.txt(8, y, s.upper(), F_SMALL, TOK["fg"])
        y += 12
    k.segbar(8, 132, 112, 4, 2, 18)
    k.softkeys("PGUP", "PGDN", "LIST")

def scr_monitor(k):
    k.status(); k.tag("SYSTEM MONITOR")
    rows = [("UI TASK", 62, "131W PK"), ("USB TASK", 31, "98W PK"), ("BAT TASK", 8, "41W PK")]
    y = 30
    for lab, pct, note in rows:
        k.txt(8, y, lab, F_MICRO, TOK["muted"])
        k.txt(118, y, note, F_MICRO, TOK["fg"], "right")
        k.segbar(8, y + 10, 112, 5, pct * 18 // 100, 18, on=TOK["accent"])
        y += 24
    k.txt(8, y + 2, "HEAP FREE", F_MICRO, TOK["muted"])
    k.txt(118, y + 1, "1.9K / 4.5K", F_BODY, TOK["accent2"], "right")
    k.segbar(8, y + 14, 112, 5, 8, 18, on=TOK["accent2"])
    k.txt(8, y + 26, "SCHEDULER", F_MICRO, TOK["muted"])
    k.txt(118, y + 25, "ON", F_BODY, TOK["ok"], "right")
    k.softkeys("", "", "BACK")

def scr_lab(k):
    k.status(); k.tag("INPUT LAB")
    k.card(4, 28, 120, 30)
    k.txt(12, 33, "LAST EVENT", F_MICRO, TOK["muted"])
    k.txt(12, 44, "OK - PRESS", F_TITLE, TOK["accent"])
    rows = [("DOWN", "REPEAT 320MS"), ("LSK", "PRESS"), ("END", "RELEASE")]
    y = 66
    for a, b in rows:
        k.txt(8, y, a, F_BODY, TOK["fg"])
        k.txt(118, y + 1, b, F_SMALL, TOK["muted"], "right")
        y += 16
    k.card(8, 118, 112, 15, fill=TOK["surface2"], shadow=False)
    k.txt(64, 122, "NOTHING HELD", F_MICRO, TOK["accent2"], "center")
    k.softkeys("CLEAR", "", "BACK")

def scr_torchtools(k):
    k.status(); k.tag("TORCH TOOLS")
    # lit bulb
    k.d.ellipse([52 * S, 30 * S, 76 * S, 54 * S], outline=TOK["accent"], width=int(2 * S))
    k.rect(58, 54, 12, 5, fill=TOK["accent"])
    for dx, dy in [(-12, -8), (0, -14), (12, -8), (-18, 4), (18, 4)]:
        k.line([(64 + dx * 0.7, 42 + dy * 0.7), (64 + dx, 42 + dy)], TOK["warn"], 1.5)
    modes = [("STEADY", False), ("SOS", True), ("STROBE", False)]
    y = 70
    for lab, foc in modes:
        if foc:
            k.rect(20, y, 88, 15, fill=TOK["accent"]); k.rect(20, y, 88, 15, outline=TOK["ink"], width=1)
            k.txt(64, y + 3, lab, F_BODY, TOK["accent_fg"], "center")
        else:
            k.txt(64, y + 3, lab, F_BODY, TOK["muted"], "center")
        y += 19
    k.segbar(24, 132, 80, 4, 14, 18)
    k.softkeys("MODE", "RUN", "BACK")

def scr_snake(k):
    k.status()
    k.txt(6, 16, "SCORE 120", F_SMALL, TOK["fg"])
    k.txt(122, 16, "BEST 340", F_SMALL, TOK["muted"], "right")
    k.card(4, 28, 120, 96)
    # dotted grid
    for gy in range(34, 120, 8):
        for gx in range(10, 120, 8):
            k.rect(gx, gy, 1, 1, fill=TOK["surface2"])
    body = [(36, 76), (44, 76), (52, 76), (52, 68), (52, 60), (60, 60), (68, 60)]
    for (cx, cy) in body:
        k.rect(cx, cy, 7, 7, fill=TOK["accent"])
    k.rect(68, 52, 7, 7, fill=TOK["accent"])  # head
    k.rect(90, 42, 10, 10, outline=TOK["err"], width=1)  # food pulse ring (blinks in fw)
    k.rect(92, 44, 6, 6, fill=TOK["err"])     # food
    k.segbar(8, 132, 112, 4, 12, 18)
    k.softkeys("", "PAUSE", "BACK")

def scr_simon(k):
    k.status(); k.tag("SIMON")
    cols = [TOK["ok"], TOK["err"], TOK["accent2"], TOK["warn"]]
    quads = [(24, 30), (68, 30), (24, 74), (68, 74)]
    for i, (qx, qy) in enumerate(quads):
        lit = (i == 0)
        k.d.polygon([((qx + 20) * S, (qy + 20) * S), (qx * S, qy * S), ((qx + 40) * S, qy * S)]
                    if i < 2 else
                    [((qx + 20) * S, (qy + 20) * S), (qx * S, (qy + 40) * S), ((qx + 40) * S, (qy + 40) * S)],
                    fill=cols[i])
        if lit:
            k.d.polygon([((qx + 20) * S, (qy + 20) * S), (qx * S, qy * S), ((qx + 40) * S, qy * S)],
                        outline=TOK["fg"], width=int(1.5 * S))
    k.txt(64, 122, "YOUR TURN - ROUND 3", F_MICRO, TOK["accent"], "center")
    k.softkeys("", "PLAY", "BACK")

def scr_music(k):
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(12, 19, "/AUDIO", F_BODY, TOK["accent_fg"])
    k.txt(116, 21, "2 WAV", F_MICRO, TOK["accent_fg"], "right")
    _file_rows(k, [("music", "SONG.WAV", "32K"), ("music", "CHIME.WAV", "32K")], 0, y0=38)
    k.card(4, 86, 120, 52)
    k.txt(12, 91, "SONG.WAV", F_BODY, TOK["fg"])
    k.txt(118, 91, "PLAYING", F_SMALL, TOK["ok"], "right")
    k.txt(12, 104, "00:12 / 01:48", F_SMALL, TOK["muted"])
    k.txt(118, 104, "VOL 6", F_SMALL, TOK["accent2"], "right")
    k.segbar(10, 118, 74, 5, 2, 12, on=TOK["accent"])
    for i, hh in enumerate((6, 11, 4, 13, 8)):  # live EQ (animates from playback pos)
        k.rect(90 + i * 6, 126 - hh, 4, hh, fill=TOK["accent2"])
    k.segbar(10, 127, 52, 4, 11, 18, on=TOK["accent2"])
    k.softkeys("STOP", "PAUSE", "BACK")

def _thumb(k, x, y, w, h, variant, focus=False):
    skies = [hx("2E6B7A"), hx("7A4A2E"), hx("3A5A8C"), hx("5A3A6B")]
    k.rect(x, y, w, h, fill=skies[variant % 4])
    k.d.ellipse([(x + w - 14) * S, (y + 4) * S, (x + w - 6) * S, (y + 12) * S], fill=TOK["warn"])
    k.d.polygon([((x) * S, (y + h) * S), ((x + w * 0.4) * S, (y + h * 0.45) * S),
                 ((x + w * 0.7) * S, (y + h * 0.7) * S), ((x + w) * S, (y + h * 0.55) * S),
                 ((x + w) * S, (y + h) * S)], fill=TOK["surface2"])
    k.rect(x, y + h - 6, w, 6, fill="#1E4A2E" and hx("1E4A2E"))
    if focus:
        k.rect(x - 1, y - 1, w + 2, h + 2, outline=TOK["accent"], width=2)

def scr_photos(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "/PHOTOS", F_BODY, TOK["accent"])
    k.txt(116, 21, "4 IMG", F_MICRO, TOK["muted"], "right")
    pos = [(8, 40), (48, 40), (88, 40), (8, 78), (48, 78), (88, 78)]
    for i, (tx, ty) in enumerate(pos):
        _thumb(k, tx, ty, 34, 32, i, focus=(i == 0))
    k.txt(64, 118, "BMP - PNG - GIF - JPEG", F_MICRO, TOK["dim"], "center")
    k.softkeys("", "VIEW", "BACK")

def scr_image(k):
    k.status()
    _thumb(k, 4, 18, 120, 104, 1)
    k.card(8, 22, 62, 12, fill=TOK["ink"], shadow=False)
    k.txt(12, 25, "PHOTO001.BMP", F_MICRO, TOK["fg"])
    k.txt(64, 128, "128x160 - RGB565", F_MICRO, TOK["muted"], "center")
    k.softkeys("", "INFO", "BACK")

def scr_lock(k):
    k.status()
    # dithered night sky fading into the clock (2-bit ordered pattern)
    for yy in range(16, 44, 2):
        dens = int((44 - yy) / 4)
        for xx in range(0, 128, 2):
            if (xx // 2 + yy // 2) % max(2, 7 - dens) == 0:
                k.rect(xx, yy, 1, 1, fill=TOK["surface2"])
    k.d.ellipse([100 * S, 22 * S, 110 * S, 32 * S], fill=TOK["muted"])  # crescent moon
    k.d.ellipse([103 * S, 20 * S, 113 * S, 30 * S], fill=TOK["bg"])
    k.txt(64, 34, "7:07", F_HERO, TOK["fg"], "center")
    k.txt(64 + k.tw("7:07", F_HERO) / 2 + 4, 52, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(64, 60, "TUE 08.12.2026", F_MICRO, TOK["muted"], "center")
    k.card(44, 76, 40, 12, fill=TOK["surface2"], shadow=False)
    k.txt(64, 79, "BAT 68%", F_MICRO, TOK["accent2"], "center")
    k.card(34, 96, 60, 16, fill=TOK["accent"], shadow=False)
    k.txt(64, 100, "LOCKED", F_BODY, TOK["accent_fg"], "center")
    k.segbar(44, 116, 40, 4, 3, 4)
    k.txt(64, 126, "HOLD * TO UNLOCK", F_MICRO, TOK["muted"], "center")

def scr_charge(k):
    k.status(bat=4, charging=True, low=True)
    # big vertical battery
    bx, by, bw, bh = 44, 26, 40, 68
    k.rect(bx, by, bw, bh, outline=TOK["accent"], width=2)
    k.rect(bx + 12, by - 6, 16, 5, fill=TOK["accent"])
    k.rect(bx + 4, by + bh - 14, bw - 8, 10, fill=TOK["err"])
    for cy in (by + 6, by + 13):  # charging chevrons chase upward (animated in fw)
        k.line([(bx + 14, cy + 5), (bx + 20, cy), (bx + 26, cy + 5)], TOK["accent"], 1.5)
    k.txt(64, 102, "CHARGING", F_TITLE, TOK["accent"], "center")
    k.txt(64, 118, "4% - DEAD PACK RECOVERING", F_MICRO, TOK["muted"], "center")

def scr_quick(k):
    scr_home(k, focus=2)
    k.dim(150)
    k.card(4, 56, 120, 82, fill=TOK["surface"])
    k.txt(12, 60, "QUICK", F_BODY, TOK["accent"])
    rows = [("TORCH", True), ("SILENT", False), ("SCREENSHOT", None), ("SAFE EJECT SD", None)]
    y = 74
    for lab, pill in rows:
        k.txt(12, y + 2, lab, F_BODY, TOK["err"] if lab == "SAFE EJECT SD" else TOK["fg"])
        if pill is not None:
            px = 92
            if pill:
                k.rect(px, y, 26, 11, fill=TOK["accent"])
                k.txt(px + 13, y + 2, "ON", F_MICRO, TOK["accent_fg"], "center")
            else:
                k.rect(px, y, 26, 11, outline=TOK["muted"], width=1)
                k.txt(px + 13, y + 2, "OFF", F_MICRO, TOK["muted"], "center")
        y += 16
    k.softkeys("", "SEL", "BACK")

def scr_power(k):
    scr_home(k, focus=0)
    k.dim(150)
    k.card(4, 60, 120, 78, fill=TOK["surface"])
    k.txt(12, 64, "POWER", F_BODY, TOK["accent"])
    items = [("POWER OFF", TOK["err"], True), ("REBOOT", TOK["fg"], False),
             ("BOOTLOADER", TOK["fg"], False), ("CANCEL", TOK["muted"], False)]
    y = 80
    for lab, c, foc in items:
        if foc:
            k.rect(8, y - 2, 110, 13, fill=TOK["accent"])
            k.txt(12, y, lab, F_BODY, TOK["accent_fg"])
        else:
            k.txt(12, y, lab, F_BODY, c)
        y += 14
    k.softkeys("", "SEL", "BACK")

def scr_confirm(k):
    scr_files(k)
    k.dim(170)
    k.card(12, 52, 104, 64, fill=TOK["surface"])
    k.rect(12, 52, 104, 64, outline=TOK["accent"], width=1)
    k.txt(64, 60, "FORMAT SD?", F_TITLE, TOK["err"], "center")
    k.txt(64, 78, "ERASES ALL DATA", F_MICRO, TOK["muted"], "center")
    k.txt(64, 88, "THIS CANNOT BE UNDONE", F_MICRO, TOK["muted"], "center")
    k.card(18, 100, 44, 11, fill=TOK["accent"], shadow=False)
    k.txt(40, 103, "CANCEL", F_MICRO, TOK["accent_fg"], "center")
    k.rect(72, 100, 38, 11, outline=TOK["muted"], width=1)
    k.txt(91, 103, "ERASE", F_MICRO, TOK["muted"], "center")

def scr_files_marquee(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "/SD", F_BODY, TOK["accent"])
    k.txt(116, 21, "6 ITEMS", F_MICRO, TOK["muted"], "right")
    _file_rows(k, [
        ("doc", "DEMO.TXT", "19K"), ("music", "MUSIC002.WAV", "200K"),
        ("doc", "README.TXT", "512B"), ("image", "PHOTO001.BMP", "40K"),
        ("folder", "AUDIO", ""), ("doc", "VERYLONGNAME.TXT", "321B")], 5)

def scr_osd(k):
    scr_home(k, focus=14)
    k.dim(120)
    k.card(20, 58, 88, 38, fill=TOK["surface"])
    k.txt(28, 63, "VOL", F_BODY, TOK["accent2"])
    k.txt(100, 63, "6", F_BODY, TOK["fg"], "right")
    k.segbar(28, 76, 72, 6, 6, 10)
    k.txt(64, 86, "UP/DN TO CHANGE", F_MICRO, TOK["dim"], "center")

# ---------------------------------------------------------------- v8 new apps
def scr_alarm(k):
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(12, 19, "ALARMS", F_BODY, TOK["accent_fg"])
    k.txt(116, 21, "2 ON", F_MICRO, TOK["accent_fg"], "right")
    data = [("7:00 AM", "Wake up", "MON-FRI", True, True),
            ("8:30 AM", "Gym", "SAT-SUN", False, False),
            ("9:15 PM", "Meds", "DAILY", True, False)]
    y = 38
    for tm, lab, days, on, foc in data:
        if foc:
            k.card(4, y, 120, 26, focus=True, shadow=False)
            tc, lc = TOK["accent_fg"], TOK["accent_fg"]
        else:
            k.card(4, y, 120, 26)
            tc = TOK["fg"] if on else TOK["muted"]
            lc = TOK["muted"]
        k.txt(12, y + 4, tm, F_BODY, tc)
        k.txt(12, y + 16, lab, F_MICRO_R, lc)
        if on:
            k.rect(92, y + 4, 26, 11, fill=TOK["accent_fg"] if foc else TOK["accent"])
            k.txt(105, y + 6, "ON", F_MICRO, TOK["accent"] if foc else TOK["accent_fg"], "center")
        else:
            k.rect(92, y + 4, 26, 11, outline=TOK["muted"], width=1)
            k.txt(105, y + 6, "OFF", F_MICRO, TOK["muted"], "center")
        k.txt(116, y + 17, days, F_MICRO_R, lc, "right")
        y += 30
    k.txt(8, 132, "+ ADD ALARM", F_MICRO, TOK["accent2"], track=1)
    k.softkeys("", "EDIT", "MORE")

def scr_alarm_edit(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "NEW ALARM", F_BODY, TOK["accent"])
    k.card(4, 36, 120, 44)
    k.txt(64, 48, "7:00", F_HERO, TOK["fg"], "center")
    k.rect(92, 52, 26, 12, fill=TOK["accent"])
    k.txt(105, 54, "AM", F_MICRO, TOK["accent_fg"], "center")
    k.line([(12, 92), (116, 92)], TOK["surface2"], 1)
    k.txt(8, 98, "LABEL", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 98, "WAKE UP", F_SMALL, TOK["fg"], "right")
    k.line([(8, 110), (118, 110)], TOK["surface2"], 1)
    k.txt(8, 116, "REPEAT", F_MICRO_R, TOK["muted"], track=1)
    for i, dname in enumerate(("M", "T", "W", "T", "F", "S", "S")):
        cx = 44 + i * 11
        if i < 5:
            k.rect(cx, 114, 10, 12, fill=TOK["accent"])
            k.txt(cx + 5, 117, dname, F_MICRO, TOK["accent_fg"], "center")
        else:
            k.rect(cx, 114, 10, 12, outline=TOK["muted"], width=1)
            k.txt(cx + 5, 117, dname, F_MICRO, TOK["muted"], "center")
    k.txt(8, 132, "ENABLE", F_MICRO_R, TOK["muted"], track=1)
    k.rect(92, 130, 26, 11, fill=TOK["accent"])
    k.txt(105, 132, "ON", F_MICRO, TOK["accent_fg"], "center")
    k.softkeys("", "SAVE", "CANCEL")

def scr_auth_list(k):
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(12, 19, "AUTHENTICATOR", F_BODY, TOK["accent_fg"])
    k.txt(116, 21, "3", F_MICRO, TOK["accent_fg"], "right")
    data = [("GITHUB", "armevox@dev", "482 910", 6, True),
            ("CLOUDFLARE", "armevox@home", "104 552", 3, False),
            ("BANK", "a.ermakova", "930 211", 7, False)]
    y = 38
    for iss, acct, code, remain, foc in data:
        if foc:
            k.card(4, y, 120, 30, focus=True, shadow=False)
            tc = TOK["accent_fg"]
        else:
            k.card(4, y, 120, 30)
            tc = TOK["fg"]
        k.txt(12, y + 4, iss, F_BODY, tc)
        k.txt(12, y + 18, acct, F_MICRO_R, TOK["accent_fg"] if foc else TOK["muted"])
        k.txt(116, y + 4, code, F_BODY, tc, "right")
        k.segbar(76, y + 21, 40, 3, remain, 8, on=TOK["accent_fg"] if foc else TOK["accent2"])
        y += 34
    k.softkeys("IMPORT", "OPEN", "MORE")

def scr_auth_import(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "IMPORT FROM .TXT", F_BODY, TOK["accent"])
    k.card(4, 36, 120, 18)
    k.icon("doc", 8, 39, 12, TOK["accent"])
    k.txt(24, 40, "AUTH.TXT", F_SMALL, TOK["fg"])
    k.txt(116, 41, "212B", F_MICRO_R, TOK["muted"], "right")
    k.card(4, 60, 120, 48)
    k.txt(12, 64, "FORMAT - ONE PER LINE", F_MICRO, TOK["accent2"], track=1)
    k.txt(12, 76, "ISSUER ACCOUNT SECRET", F_MICRO_R, TOK["fg"])
    k.txt(12, 87, "EG:", F_MICRO_R, TOK["muted"])
    k.txt(30, 87, "GITHUB ARMEVOX", F_MICRO_R, TOK["fg"])
    k.txt(30, 98, "JBSWY3DPEHPK3PXP", F_MICRO_R, TOK["accent2"])
    k.txt(8, 118, "FOUND 3 CODES", F_SMALL, TOK["accent2"])
    k.txt(118, 118, "1 SKIPPED", F_SMALL_R, TOK["err"], "right")
    k.softkeys("", "IMPORT", "BACK")

def scr_auth_detail(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(12, 19, "GITHUB", F_BODY, TOK["accent"])
    k.txt(116, 21, "TOTP", F_MICRO_R, TOK["muted"], "right")
    k.card(4, 36, 120, 52)
    k.txt(64, 52, "482 910", F_HERO, TOK["fg"], "center")
    k.segbar(12, 76, 104, 3, 6, 8, on=TOK["accent2"])
    k.txt(8, 98, "ACCOUNT", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 98, "ARMEVOX@DEV", F_SMALL_R, TOK["fg"], "right")
    k.line([(8, 110), (118, 110)], TOK["surface2"], 1)
    k.txt(8, 116, "SECRET", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 116, "********", F_SMALL_R, TOK["fg"], "right")
    k.softkeys("DELETE", "COPY", "BACK")

def scr_pomodoro(k):
    k.status()
    k.rect(44, 16, 40, 14, fill=TOK["accent"])
    k.txt(64, 19, "FOCUS", F_MICRO, TOK["accent_fg"], "center", track=1)
    k.card(4, 38, 120, 52)
    k.txt(64, 46, "24:59", F_HERO, TOK["fg"], "center")
    k.txt(64, 74, "SESSION 2 OF 4", F_MICRO_R, TOK["muted"], "center", track=1)
    for i in range(4):
        k.rect(19 + i * 24, 98, 18, 5, fill=TOK["accent"] if i < 2 else TOK["surface2"])
    k.txt(64, 112, "BREAK 5:00 NEXT", F_MICRO_R, TOK["muted"], "center", track=1)
    k.txt(8, 126, "DONE 2", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 126, "STREAK 3", F_MICRO_R, TOK["muted"], "right", track=1)
    k.softkeys("RESET", "PAUSE", "BACK")

# ---------------------------------------------------------------- v7 concepts (no mascot)
def _strip_line(k, y, state="idle"):
    """Bot-less status line: small glyph + text (+ hairline progress)."""
    if state == "countdown":
        k.icon("pause", 8, y + 1, 12, TOK["accent"])
        k.txt(24, y, "TMR 04:58", F_BODY, TOK["fg"])
        k.segbar(8, y + 14, 112, 2, 6, 18)
    elif state == "torch":
        k.icon("torch", 8, y + 1, 12, TOK["accent"])
        k.txt(24, y, "TORCH ON", F_BODY, TOK["fg"])
        k.segbar(8, y + 14, 112, 2, 18, 18)
    else:
        k.icon("music", 8, y + 1, 12, TOK["dim"])
        k.txt(24, y, "NO TRACK", F_BODY_R, TOK["muted"])

def scr_h1_typo(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 20, "7:07", F_HERO, TOK["fg"])
    k.txt(11 + k.tw("7:07", F_HERO), 36, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(118, 22, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(88, 38, 30, 3, max(0, (bat * 8) // 100), 8)
    k.txt(8, 46, "TUESDAY 08.12.2026", F_MICRO_R, TOK["muted"], track=0.5)
    k.line([(8, 58), (120, 58)], TOK["dim"], 1)
    for i, (lab, val, vc) in enumerate([("SD CARD", "OK", TOK["ok"]), ("AUX", "--", TOK["muted"]), ("USB", "--", TOK["muted"])]):
        y = 66 + i * 14
        k.txt(8, y, lab, F_MICRO_R, TOK["muted"], track=1)
        k.txt(118, y, val, F_SMALL, vc, "right")
    _strip_line(k, 112, "idle")
    k.softkeys("", "APPS", "MORE")

def scr_h2_split(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 20, "07", F_HERO, TOK["fg"])
    k.txt(8, 44, "07", F_HERO, TOK["accent2"])
    k.txt(36, 58, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(8, 68, "TUE 08.12", F_MICRO_R, TOK["muted"], track=0.5)
    k.line([(64, 18), (64, 88)], TOK["dim"], 1)
    k.txt(72, 20, "BATTERY", F_MICRO_R, TOK["accent2"], track=1)
    k.txt(118, 28, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(72, 42, 44, 4, max(0, (bat * 8) // 100), 8)
    k.rect(72, 54, 3, 3, fill=TOK["ok"]); k.txt(77, 52, "SD OK", F_MICRO_R, TOK["fg"])
    k.rect(72, 66, 3, 3, fill=TOK["dim"]); k.txt(77, 64, "AUX --", F_MICRO_R, TOK["muted"])
    k.card(4, 94, 120, 18)
    _strip_line(k, 97, "idle")
    k.txt(8, 119, "UPTIME", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 119, "00:12:44", F_SMALL_R, TOK["fg"], "right")
    k.txt(8, 132, "STATE", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 132, "IDLE", F_SMALL_R, TOK["accent2"], "right")
    k.softkeys("", "APPS", "MORE")

def scr_h3_bigdate(k, bat=68):
    k.status(bat=bat)
    _draw_bigdate(k, bat=bat)
    k.softkeys("", "APPS", "MORE")

def scr_h4_statusboard(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 18, "STATUS", F_MICRO, TOK["accent2"], track=2)
    k.line([(8, 28), (120, 28)], TOK["dim"], 1)
    rows = [("TIME", "7:07 PM"), ("DATE", "TUE 08.12.2026"), ("BATTERY", None),
            ("SD CARD", "OK"), ("AUX", "--"), ("UPTIME", "00:12:44"), ("STATE", "IDLE")]
    y = 36
    for lab, val in rows:
        k.txt(8, y, lab, F_MICRO_R, TOK["muted"], track=1)
        if val is None:
            k.segbar(64, y + 2, 40, 3, max(0, (bat * 8) // 100), 8)
            k.txt(118, y, f"{bat}%", F_SMALL, TOK["fg"], "right")
        else:
            k.txt(118, y, val, F_SMALL, TOK["fg"], "right")
        k.line([(8, y + 11), (120, y + 11)], TOK["surface2"], 1)
        y += 15
    k.softkeys("", "APPS", "MORE")

def scr_h5_bands(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 20, "7:07 PM", F_TITLE, TOK["fg"])
    k.txt(118, 22, "TUE 08.12.2026", F_MICRO_R, TOK["muted"], "right")
    k.line([(8, 50), (120, 50)], TOK["dim"], 1)
    k.txt(8, 56, "BATTERY", F_MICRO_R, TOK["accent2"], track=1)
    k.segbar(8, 68, 112, 6, max(0, (bat * 8) // 100), 8)
    k.txt(8, 78, f"{bat}%", F_BODY, TOK["fg"])
    k.txt(118, 80, "DISCHARGING", F_MICRO_R, TOK["muted"], "right")
    k.line([(8, 92), (120, 92)], TOK["dim"], 1)
    for i, (lab, val) in enumerate([("SD", "OK"), ("AUX", "--"), ("TIMER", "--:--")]):
        x = 8 + i * 38
        k.txt(x, 98, lab, F_MICRO_R, TOK["accent2"], track=1)
        k.txt(x, 108, val, F_SMALL, TOK["fg"])
    _strip_line(k, 124, "idle")
    k.softkeys("", "APPS", "MORE")

def scr_h6_leftclock(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 20, "07", F_HERO, TOK["fg"])
    k.txt(8, 44, "07", F_HERO, TOK["accent2"])
    k.txt(36, 58, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(8, 68, "08.12.26", F_MICRO_R, TOK["muted"], track=0.5)
    k.line([(56, 18), (56, 96)], TOK["dim"], 1)
    k.txt(118, 20, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(72, 34, 46, 4, max(0, (bat * 8) // 100), 8)
    for i, (lab, val, vc) in enumerate([("SD", "OK", TOK["ok"]), ("AUX", "--", TOK["muted"]), ("STATE", "IDLE", TOK["fg"])]):
        y = 48 + i * 15
        k.txt(64, y, lab, F_MICRO_R, TOK["muted"], track=1)
        k.txt(118, y, val, F_SMALL_R, vc, "right")
    k.line([(8, 104), (120, 104)], TOK["dim"], 1)
    _strip_line(k, 110, "idle")
    k.softkeys("", "APPS", "MORE")

def scr_h7_ring(k, bat=68):
    k.status(bat=bat)
    k.txt(8, 18, "TUE 08.12.2026", F_MICRO_R, TOK["muted"], track=0.5)
    k.txt(118, 18, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(88, 30, 30, 3, max(0, (bat * 8) // 100), 8)
    cx, cy, r = 64, 76, 36
    for i in range(60):  # minute ticks; elapsed minutes in accent
        a = math.radians(i * 6)
        tx = cx + int(round((r - 3) * math.sin(a))); ty = cy - int(round((r - 3) * math.cos(a)))
        hot = (i % 5 == 0)
        if i <= 7:
            k.rect(tx - 1, ty - 1, 3, 3, fill=TOK["accent"])
        elif hot:
            k.rect(tx - 1, ty - 1, 3, 3, fill=TOK["muted"])
        else:
            k.rect(tx, ty, 1, 1, fill=TOK["dim"])
    k.txt(64, 64, "7:07", F_BODY, TOK["fg"], "center")
    k.txt(64 + k.tw("7:07", F_BODY) / 2 + 3, 66, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(64, 78, "08.12.2026", F_MICRO_R, TOK["muted"], "center")
    k.txt(64, 90, "32s", F_MICRO_R, TOK["accent2"], "center")
    _strip_line(k, 120, "idle")
    k.softkeys("", "APPS", "MORE")

def scr_h8_bottomtime(k, bat=68):
    k.status(bat=bat)
    for i, (lab, val, vc) in enumerate([("SD CARD", "OK", TOK["ok"]), ("AUX", "--", TOK["muted"]), ("TRACK", "NO TRACK", TOK["muted"])]):
        y = 20 + i * 14
        k.txt(8, y, lab, F_MICRO_R, TOK["muted"], track=1)
        k.txt(118, y, val, F_SMALL_R, vc, "right")
    k.txt(64, 64, "TUE 08.12.2026", F_MICRO_R, TOK["muted"], "center", track=1)
    k.segbar(8, 82, 112, 5, max(0, (bat * 8) // 100), 8)
    k.txt(8, 92, f"{bat}%", F_BODY, TOK["fg"])
    k.txt(118, 94, "DISCHARGING", F_MICRO_R, TOK["muted"], "right")
    k.txt(64, 108, "7:07", F_HERO, TOK["fg"], "center")
    k.txt(64 + k.tw("7:07", F_HERO) / 2 + 4, 124, "PM", F_MICRO, TOK["accent2"], track=1)
    k.softkeys("", "APPS", "MORE")

def scr_h9_dualtime(k, bat=68):
    k.status(bat=bat)
    k.card(4, 16, 120, 40)
    k.txt(12, 20, "LOCAL", F_MICRO_R, TOK["accent2"], track=1)
    k.txt(12, 28, "7:07", F_HERO, TOK["fg"])
    k.txt(66, 42, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(116, 22, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(84, 40, 32, 3, max(0, (bat * 8) // 100), 8)
    k.card(4, 60, 120, 28)
    k.txt(12, 64, "SECOND", F_MICRO_R, TOK["accent2"], track=1)
    k.txt(12, 72, "7:07 AM", F_BODY, TOK["fg"])
    k.txt(116, 74, "08.12", F_MICRO_R, TOK["muted"], "right")
    _strip_line(k, 96, "idle")
    k.txt(8, 122, "UPTIME", F_MICRO_R, TOK["muted"], track=1)
    k.txt(118, 122, "00:12:44", F_SMALL_R, TOK["fg"], "right")
    k.softkeys("", "APPS", "MORE")

def scr_h10_scene(k, bat=68):
    k.status(bat=bat)
    k.rect(0, 14, 128, 86, fill=TOK["surface2"])           # sky
    k.d.ellipse([92 * S, 50 * S, 108 * S, 66 * S], fill=TOK["accent"])  # sun
    k.d.polygon([(0 * S, 100 * S), (34 * S, 74 * S), (62 * S, 92 * S), (90 * S, 70 * S), (128 * S, 96 * S), (128 * S, 100 * S)], fill=TOK["ink"])
    k.rect(0, 100, 128, 43, fill=TOK["ink"])               # ground
    k.txt(8, 20, "7:07", F_TITLE, TOK["fg"])
    k.txt(11 + k.tw("7:07", F_TITLE), 22, "PM", F_MICRO, TOK["accent2"], track=1)
    k.txt(8, 36, "TUE 08.12.2026", F_MICRO_R, TOK["muted"], track=0.5)
    k.txt(120, 20, f"{bat}%", F_BODY, TOK["fg"], "right")
    k.segbar(90, 36, 30, 3, max(0, (bat * 8) // 100), 8)
    k.icon("music", 8, 110, 12, TOK["dim"])
    k.txt(24, 111, "NO TRACK", F_BODY_R, TOK["muted"])
    k.txt(120, 112, "SD OK", F_MICRO_R, TOK["ok"], "right")
    k.softkeys("", "APPS", "MORE")

def scr_s1_wordmark(k):
    k.status()
    k.txt(64, 62, "KŌZŌ OS", F_TITLE, TOK["accent"], "center", track=2)
    k.txt(64, 78, "BY ARMEVOX", F_MICRO_R, TOK["muted"], "center", track=2)
    k.segbar(16, 98, 96, 2, 9, 10)
    k.txt(112, 104, "90%", F_MICRO_R, TOK["muted"], "right")
    
def scr_s2_vertical(k):
    k.status()
    k.txt(16, 34, "KŌZŌ OS", F_TITLE, TOK["accent"], track=1)
    k.txt(16, 50, "ARMEVOX", F_MICRO_R, TOK["muted"], track=2)
    for i in range(10):  # vertical segmented progress, fills upward
        y = 124 - i * 6
        k.rect(16, y - 4, 5, 4, fill=TOK["accent"] if i < 9 else TOK["surface2"])
    k.txt(28, 112, "90%", F_BODY, TOK["fg"])

def scr_s3_percent(k):
    k.status()
    k.txt(64, 24, "KŌZŌ OS", F_MICRO, TOK["accent"], "center", track=2)
    k.txt(64, 52, "90%", F_HERO, TOK["fg"], "center")
    k.segbar(28, 86, 72, 4, 9, 10)
    k.txt(64, 98, "BY ARMEVOX", F_MICRO_R, TOK["muted"], "center", track=2)
    
def scr_s4_bootlog(k):
    k.status()
    _draw_bootlog(k)

def scr_s5_splitword(k):
    k.status()
    k.txt(8, 30, "KŌZŌ", F_HERO, TOK["fg"])
    k.txt(62, 30, "OS", F_HERO, TOK["accent"])
    k.txt(8, 58, "BY ARMEVOX", F_MICRO_R, TOK["muted"], track=2)
    k.segbar(8, 78, 112, 4, 9, 10)
    k.txt(118, 88, "90%", F_BODY, TOK["fg"], "right")
    
# ---------------------------------------------------------------- registry
def V(fn, **kw):
    def g(k):
        fn(k, **kw)
    return g

SCREENS = [
    # (file, group, title, note, fn)
    ("01_boot", "Core flow", "Boot (S4 primary)", "Boot-log: BOOT heading, BIOS/MEMORY/DISPLAY/STORAGE/UI lines with dotted leaders, progress hairline + block cursor. No mascot.", scr_boot),
    ("02_home", "Core flow", "Home (H3 primary, no apps)", "Giant day numeral + month stack, time/seconds top-left, battery bar only (status bar carries %), TRACK/TIMER/TORCH rows. APPS via centre softkey.", V(scr_home, focus=0)),
    ("03_home_countdown", "Core flow", "Home - countdown running", "Background countdown owns the strip; progress is a thin bar, copy stays tiny.", V(scr_home, focus=6, strip="countdown", bat=64)),
    ("04_home_lowbat", "Core flow", "Home - low-battery banner", "Warn/err strip under the status bar; battery icon also turns err. No modal.", V(scr_home, focus=2, strip="torch", banner="low", bat=15)),
    ("05_launcher", "Core flow", "App drawer (list)", "List-first (keypad native). Full names, icon + label, count in header, real scrollbar.", scr_launcher),
    ("06_lock", "Core flow", "Lock screen", "Hero clock (kept - best screen today), battery context pill, hold-progress segments.", scr_lock),
    ("07_charge", "Core flow", "Off-charge (dead pack)", "Big battery glyph, recovery state in words, quiet hints. Press peeks 5 s, END-hold boots at 3550 mV.", scr_charge),
    ("08_settings_display", "Settings", "Settings - Display", "Focused row gets steppers; value never moves (no edge collision). Dim is a pill, not text.", scr_settings_display),
    ("09_settings_sound", "Settings", "Settings - Sound", "Toggle pills: filled = ON, outline = OFF. State readable without reading words.", scr_settings_sound),
    ("10_settings_diag", "Settings", "Settings - Diagnostics", "New subscene: debug rows out of the consumer list (32 rows -> ~24).", scr_diag),
    ("11_files", "Files & viewers", "Files (SD hub)", "Type glyphs instead of BIN/DIR text, BODY names, ~ truncation keeps extensions, dirs show no 0B.", scr_files),
    ("12_files_sheet", "Files & viewers", "Files action sheet", "Sheet slides in/out (no snap-close). Delete is err-coloured; focus is unmistakable.", scr_files_sheet),
    ("13_hex", "Files & viewers", "Hex inspector", "Offset + hex + page readout. MGMT: page/38 always visible, hold-# paging hinted.", scr_hex),
    ("14_reader_list", "Files & viewers", "Reader - list", "Filtered .TXT browser (unchanged role; new row style).", scr_reader_list),
    ("15_reader_text", "Files & viewers", "Reader - text", "Wrapped text, file + % in header, progress bar not a thin strip.", scr_reader_text),
    ("16_music", "Files & viewers", "Music (WAV)", "List + now-playing card: state word, times, progress and volume together.", scr_music),
    ("17_photos", "Files & viewers", "Photos - grid", "3x2 thumbnail grid replaces list scan; focus ring is 2px accent. New in working tree.", scr_photos),
    ("18_image", "Files & viewers", "Image viewer (single)", "Full-bleed image, filename pill, minimal chrome. HUD hidden by default.", scr_image),
    ("19_signal", "Apps", "Signal scope", "VBAT scope with grid, trace + threshold, raw/filt/range readouts.", scr_signal),
    ("20_stopwatch", "Apps", "Stopwatch", "Hero time, running state word, lap rows over dividers.", scr_stopwatch),
    ("21_calc", "Apps", "Calculator", "Expression + result separated; = key is the focused key.", scr_calc),
    ("22_countdown", "Apps", "Countdown", "Hero remaining, preset chips, finish behaviour stated in one line.", scr_countdown),
    ("23_calendar", "Apps", "Calendar", "Today is an accent block, not just bold text. Month nav in softkeys + #.", scr_calendar),
    ("24_monitor", "Apps", "System Monitor", "Per-task bars with peak words; heap + scheduler states in accent2/ok.", scr_monitor),
    ("25_lab", "Apps", "Input Lab", "Last event hero, history rows, held-state always explicit.", scr_lab),
    ("26_torch_tools", "Apps", "Torch Tools", "Lit-bulb hero, mode list with focused SOS, intensity segments.", scr_torchtools),
    ("27_snake", "Apps", "Snake (playing)", "Mid-game: body, head, food, score/best. (Current sim shot shows GAME OVER - fix script or game.)", scr_snake),
    ("28_simon", "Apps", "Simon", "Four colour quadrants; lit tile gets a fg outline; state + round in words.", scr_simon),
    ("29_about", "Apps", "About", "Key facts as label/value rows; Controls entry point replaces hidden-gesture folklore.", scr_about),
    ("30_controls", "Apps", "About - Controls", "NEW: documents OK/LSK/RSK/END + hold-* / hold-# / hold-LSK / hold-END in-product.", scr_controls),
    ("31_text", "Apps", "Text entry (Set Time)", "Hero-size entry with visible caret block and mode badge. 123 mode for time/date.", scr_text),
    ("32_quick_sheet", "Overlays & states", "Quick sheet", "Over dimmed Home: torch/silent toggles, screenshot, safe-eject. Slides, does not snap.", scr_quick),
    ("33_power_menu", "Overlays & states", "Power menu", "Power Off in err/accent focus; Cancel last and plain. END-hold opens.", scr_power),
    ("34_confirm", "Overlays & states", "Confirm modal (Format SD)", "Cancel focused by default (accent), Erase is quiet outline. Title + consequence in words.", scr_confirm),
    ("35_files_marquee", "Files & viewers", "Files - marquee focus (v2)", "Focused long filename scrolls horizontally (shown mid-scroll) instead of staying clipped.", scr_files_marquee),
    ("36_osd", "Overlays & states", "Volume OSD (v2)", "Transient centre card for volume/on-the-fly keys; auto-dismisses, never blocks input.", scr_osd),
    ("37_theme_switcher", "Settings", "Theme switcher (redesigned)", "Swatch rows for all 20 themes, current marked with a square, cursor move = live preview. APPLY saves, CANCEL restores. Shown mid-browse on Midnight.", scr_theme),
    ("39_boot_alt", "Core flow", "Boot alt - minimal", "Alt concept: small emblem, hairline progress, quiet %. Pick per screen 01 vs 39.", scr_boot_alt),
    ("40_h1_typo", "Home concepts v7", "H1 · Typographic hero", "Huge time + seconds, date, battery right, label/value status rows, bot-less strip. Pure type.", scr_h1_typo),
    ("41_h2_split", "Home concepts v7", "H2 · Split clock", "Stacked hour/min digits left, battery+SD/AUX stack right of a divider, strip card + uptime/state rows.", scr_h2_split),
    ("42_h3_bigdate", "Home concepts v7", "H3 · Giant date (primary home)", "Giant day numeral with month/year stacked beside it, label/value rows below. Promoted to screen 02.", scr_h3_bigdate),
    ("43_h4_statusboard", "Home concepts v7", "H4 · Status board", "No cards: aligned label/value table (time/date/battery/SD/AUX/uptime/state) with hairlines.", scr_h4_statusboard),
    ("44_h5_bands", "Home concepts v7", "H5 · Horizontal bands", "Time band, full-width battery band, 3-column SD/AUX/TRACK band, strip. Editorial rules, no cards.", scr_h5_bands),
    ("45_h6_leftclock", "Home concepts v7", "H6 · Left-rail clock", "Stacked digits + date in a left column, divider, battery/state stack right, strip below.", scr_h6_leftclock),
    ("46_h7_ring", "Home concepts v7", "H7 · Minute ring", "Digital time inside a 60-tick ring; elapsed minutes lit. Seconds readout below the time.", scr_h7_ring),
    ("47_h8_bottomtime", "Home concepts v7", "H8 · Bottom time", "Status rows top, centred date, wide battery bar, giant time anchored just above the softkeys.", scr_h8_bottomtime),
    ("48_h9_dualtime", "Home concepts v7", "H9 · Dual time", "Two stacked time cards (local + second timezone) with battery in the first, strip + uptime below.", scr_h9_dualtime),
    ("49_h10_scene", "Home concepts v7", "H10 · Night scene", "Dark pixel landscape (moonlit mountains) as the home surface; time/date/battery overlaid on the sky.", scr_h10_scene),
    ("50_s1_wordmark", "Startup concepts v7", "S1 · Wordmark", "Tracked wordmark centre-frame, hairline progress, quiet %. Emblem-free.", scr_s1_wordmark),
    ("51_s2_vertical", "Startup concepts v7", "S2 · Vertical progress", "Wordmark top-left, segmented column fills upward beside 90%.", scr_s2_vertical),
    ("52_s3_percent", "Startup concepts v7", "S3 · Giant percent", "Hero 90% dominates; small wordmark above, segment bar below.", scr_s3_percent),
    ("53_s4_bootlog", "Startup concepts v7", "S4 · Boot log (primary boot)", "Label/value boot lines with dotted leaders, heading, progress hairline + block cursor. Promoted to screen 01.", scr_s4_bootlog),
    ("54_s5_splitword", "Startup concepts v7", "S5 · Split wordmark", "KŌZŌ (fg) + OS (accent) hero wordmark, full-width progress, % right.", scr_s5_splitword),
    ("55_alarm", "New apps v8", "Alarm - list", "Alarm cards: time, label, ON/OFF pill, repeat days. Focused card inverts. + ADD row.", scr_alarm),
    ("56_alarm_edit", "New apps v8", "Alarm - edit", "Hero time with AM/PM toggle pill, label row, weekday chips (Mon-Fri on), enable pill. SAVE/CANCEL.", scr_alarm_edit),
    ("57_auth", "New apps v8", "2FA Authenticator - list", "Account rows: issuer/account left, rotating 6-digit code right with remaining-time bar. IMPORT softkey.", scr_auth_list),
    ("58_auth_import", "New apps v8", "2FA - import .txt", "Pick AUTH.TXT, preview format (ISSUER ACCOUNT SECRET per line, base32), found/skipped counts. IMPORT/CANCEL.", scr_auth_import),
    ("59_auth_detail", "New apps v8", "2FA - code detail", "Current code hero-size with remaining-time bar, account + masked secret rows. COPY/DELETE.", scr_auth_detail),
    ("60_pomodoro", "New apps v8", "Pomodoro timer", "FOCUS pill, hero remaining, session segments (2 of 4), next-break line, done/streak counters.", scr_pomodoro),
]

# ---------------------------------------------------------------- theme variants
# Six dark-blue colourways. Each re-skins TOK wholesale; screens/helpers
# all read TOK at draw time, so one swap re-themes everything.
def c565(v):
    """Firmware RGB565 token -> RRGGBB hex (simulator expansion)."""
    r = (v >> 11) & 31
    g = (v >> 5) & 63
    b = v & 31
    return "%02X%02X%02X" % ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))

VARIANTS = [
    ("A_midnight", "A · Midnight Electric", "Vivid ice-blue on deep navy, teal telemetry. (Previous default.)", {
        "bg": "070D1A", "surface": "111A2E", "surface2": "1B2742", "ink": "02040A",
        "fg": "EAF0FC", "muted": "93A7CC", "accent": "3E9BFF", "accent_fg": "061222",
        "accent2": "31E3D8", "ok": "3ED97E", "warn": "FFC53D", "err": "FF5A6E", "dim": "33415E"}),
    ("B_royal", "B · Royal Cobalt", "Indigo-royal depth. Softer periwinkle accent, regal and calm.", {
        "bg": "090E2B", "surface": "141C44", "surface2": "1E2A5E", "ink": "040618",
        "fg": "E8ECFF", "muted": "97A5DC", "accent": "6D8CFF", "accent_fg": "0A1030",
        "accent2": "4DE3FF", "ok": "3ED97E", "warn": "FFC53D", "err": "FF5A6E", "dim": "2E3A6E"}),
    ("C_abyss", "C · Abyss", "Teal-navy depths. Cyan accent with mint telemetry - the coolest, greenest blue.", {
        "bg": "04161C", "surface": "0A2530", "surface2": "10333F", "ink": "010A0E",
        "fg": "E6F6F5", "muted": "8FB8B5", "accent": "2BC8F0", "accent_fg": "04222E",
        "accent2": "34F5C5", "ok": "51E88A", "warn": "FFC53D", "err": "FF5A6E", "dim": "21454F"}),
    ("D_ultraviolet", "D · Ultraviolet", "Blue-violet neon. The most expressive - focus glows violet.", {
        "bg": "0E0A24", "surface": "1B1438", "surface2": "251C4C", "ink": "05030E",
        "fg": "F0EBFF", "muted": "A79BD4", "accent": "9D7BFF", "accent_fg": "160B33",
        "accent2": "5EE7FF", "ok": "3ED97E", "warn": "FFC53D", "err": "FF6B81", "dim": "382B5E"}),
    ("E_steel", "E · Steel Slate", "Desaturated slate. Quiet, premium, least saturated accent.", {
        "bg": "0C1219", "surface": "161E29", "surface2": "202B3A", "ink": "05080C",
        "fg": "E9EEF2", "muted": "8A9BAE", "accent": "7FB2E5", "accent_fg": "0C1826",
        "accent2": "8FD8C0", "ok": "5CC47F", "warn": "E8B84B", "err": "E06C5C", "dim": "2E3B4C"}),
    ("F_navyamber", "F · Navy & Amber", "Deep navy canvas, warm amber accent, blue telemetry (roles inverted).", {
        "bg": "0A0F1F", "surface": "141B30", "surface2": "1D2742", "ink": "04060E",
        "fg": "F2EFE4", "muted": "9AA3B8", "accent": "FFB32E", "accent_fg": "241703",
        "accent2": "3E9BFF", "ok": "3ED97E", "warn": "FFC53D", "err": "FF5A5A", "dim": "33415E"}),
    # --- stock firmware themes (exact ui_core.c RGB565 tokens; surface2=rim, dim=border) ---
    ("fw_obsidian", "FW · Obsidian Amber (firmware)", "Stock firmware default. Black canvas, amber accent, cyan accent2.", {
        "bg": c565(0x0000), "surface": c565(0x10A2), "surface2": c565(0x2965), "ink": c565(0x0000),
        "fg": c565(0xF79D), "muted": c565(0x7BCF), "accent": c565(0xFBC0), "accent_fg": c565(0x0000),
        "accent2": c565(0x073F), "ok": c565(0x1F10), "warn": c565(0xFE40), "err": c565(0xF9A6), "dim": c565(0x39E7)}),
    ("fw_flipper", "FW · Flipper Classic (firmware)", "Stock. Light orange canvas, near-black green ink/accent.", {
        "bg": c565(0xFC40), "surface": c565(0xE380), "surface2": c565(0xFDA0), "ink": c565(0x0000),
        "fg": c565(0x0820), "muted": c565(0x61C0), "accent": c565(0x0820), "accent_fg": c565(0xFC40),
        "accent2": c565(0x4100), "ok": c565(0x0820), "warn": c565(0x4100), "err": c565(0x7800), "dim": c565(0x0000)}),
    ("fw_paper", "FW · Pocket Paper (firmware)", "Stock. Cream paper, deep-blue ink, blue accent, white focus text.", {
        "bg": c565(0xF79D), "surface": c565(0xE71C), "surface2": c565(0xFFFF), "ink": c565(0x0000),
        "fg": c565(0x1082), "muted": c565(0x738E), "accent": c565(0x02BF), "accent_fg": c565(0xFFFF),
        "accent2": c565(0xE1C6), "ok": c565(0x0548), "warn": c565(0xC360), "err": c565(0xE1C0), "dim": c565(0x8410)}),
    ("fw_phosphor", "FW · CRT Phosphor (firmware)", "Stock. Black canvas, phosphor green everything.", {
        "bg": c565(0x0000), "surface": c565(0x0120), "surface2": c565(0x0360), "ink": c565(0x0000),
        "fg": c565(0x07EC), "muted": c565(0x04C6), "accent": c565(0x07EC), "accent_fg": c565(0x0000),
        "accent2": c565(0x064A), "ok": c565(0x07EC), "warn": c565(0xFFE0), "err": c565(0xF9A6), "dim": c565(0x04A0)}),
    # --- further experiments ---
    ("G_arctic", "G · Arctic Ice", "Light ice-blue paper. Dark navy ink on pale blue-white.", {
        "bg": "DCE9F5", "surface": "F2F7FC", "surface2": "C9DDF2", "ink": "0B1D33",
        "fg": "12233D", "muted": "5B7A99", "accent": "2F7FE0", "accent_fg": "FFFFFF",
        "accent2": "0B7E94", "ok": "1E9E57", "warn": "B7791F", "err": "D63A4A", "dim": "A9C2DC"}),
    ("H_crimson", "H · Crimson Noir", "Near-black red-brown canvas, coral-red accent.", {
        "bg": "160709", "surface": "241014", "surface2": "331A20", "ink": "050203",
        "fg": "F7E8E8", "muted": "B08A94", "accent": "FF4D5E", "accent_fg": "2B0509",
        "accent2": "FF9E7A", "ok": "3ED97E", "warn": "FFC53D", "err": "FF5EA8", "dim": "4A2730"}),
    ("I_ember", "I · Solar Ember", "Hot orange on scorched brown-black, yellow telemetry.", {
        "bg": "140B04", "surface": "241407", "surface2": "331D0A", "ink": "050302",
        "fg": "FBEEDD", "muted": "B79B7A", "accent": "FF8A2A", "accent_fg": "2B1503",
        "accent2": "FFD23D", "ok": "3ED97E", "warn": "FF4D5E", "err": "FF2E93", "dim": "4F3418"}),
    ("J_forest", "J · Forest", "Deep green woods, vivid green accent, lime telemetry.", {
        "bg": "06140F", "surface": "0E241A", "surface2": "153324", "ink": "020705",
        "fg": "E8F7EE", "muted": "8FB8A2", "accent": "2FE08A", "accent_fg": "04231A",
        "accent2": "B7F04D", "ok": "51E88A", "warn": "FFC53D", "err": "FF5A5A", "dim": "23493A"}),
    ("K_sakura", "K · Sakura Dusk", "Plum-black evening, pink accent, peach telemetry.", {
        "bg": "170A14", "surface": "251222", "surface2": "331A30", "ink": "050208",
        "fg": "FBEAF6", "muted": "C08FB4", "accent": "FF7BD5", "accent_fg": "2B0A24",
        "accent2": "FFB59E", "ok": "3ED97E", "warn": "FFD23D", "err": "FF4D6D", "dim": "4A2742"}),
    ("L_monoice", "L · Mono Ice (default)", "PROPOSAL DEFAULT. Near-monochrome silver-blue; pale accent inverts the hierarchy.", {
        "bg": "0A0E13", "surface": "151B24", "surface2": "1F2936", "ink": "030507",
        "fg": "EDF3FA", "muted": "8FA3B8", "accent": "C7D5E8", "accent_fg": "111A26",
        "accent2": "7FB2E5", "ok": "63B995", "warn": "E8C84B", "err": "E06C5C", "dim": "2E3A49"}),
    ("M_gold", "M · Gold Noir", "Black-olive canvas, canary-gold accent.", {
        "bg": "121004", "surface": "201A08", "surface2": "2C240E", "ink": "050402",
        "fg": "FBF3D9", "muted": "B3A478", "accent": "FFD23D", "accent_fg": "262004",
        "accent2": "FF9E2C", "ok": "3ED97E", "warn": "FF8A2A", "err": "FF5A5A", "dim": "4A3F1C"}),
    ("N_synthwave", "N · Synthwave", "Neon magenta on deep violet, cyan telemetry. Arcade energy.", {
        "bg": "12041F", "surface": "1E0A33", "surface2": "2A1150", "ink": "05010E",
        "fg": "F7E8FF", "muted": "B08AC9", "accent": "FF4DF0", "accent_fg": "26042A",
        "accent2": "00E5FF", "ok": "3EFFA8", "warn": "FFE14D", "err": "FF3860", "dim": "3B1A63"}),
    ("O_desert", "O · Desert Sand", "Light warm sand paper, terracotta accent. Pocket Paper's cousin.", {
        "bg": "EFE6D4", "surface": "FBF6EA", "surface2": "E3D5B8", "ink": "2A2118",
        "fg": "2A2118", "muted": "7A6A4F", "accent": "C96A2B", "accent_fg": "FFFFFF",
        "accent2": "7A8B4F", "ok": "4E7A3A", "warn": "B7791F", "err": "C23B4E", "dim": "CBB894"}),
    ("P_blueprint", "P · Blueprint", "Drafting blue with white lines; white focus with blue text.", {
        "bg": "0E3A8C", "surface": "1550B8", "surface2": "1E66D8", "ink": "041C48",
        "fg": "FFFFFF", "muted": "A8C8F0", "accent": "FFFFFF", "accent_fg": "0E3A8C",
        "accent2": "FFD23D", "ok": "4DE3A0", "warn": "FFB32E", "err": "FF7A7A", "dim": "2A62C8"}),
]
VARIANT_SCREENS = [
    ("home", V(scr_home, focus=0)),
    ("lock", scr_lock),
    ("settings", scr_settings_display),
    ("files", scr_files),
]

def render_variants():
    vdir = os.path.join(OUT, "variants")
    os.makedirs(vdir, exist_ok=True)
    base = dict(TOK)
    thumbs = []
    try:
        for key, title, _desc, toks in VARIANTS:
            TOK.update({k: hx(v) for k, v in toks.items()})
            row = []
            for sname, fn in VARIANT_SCREENS:
                k = K()
                fn(k)
                k.img.save(os.path.join(vdir, f"{key}_{sname}.png"))
                row.append(k.img.resize((256, 320), Image.NEAREST))
            thumbs.append((key, title, row))
    finally:
        TOK.update(base)
    cols = len(VARIANT_SCREENS)
    sheet = Image.new("RGB", (cols * 256, len(thumbs) * (320 + 22)), (10, 13, 22))
    dr = ImageDraw.Draw(sheet)
    try:
        lf = ImageFont.load_default(size=13)
    except Exception:
        lf = ImageFont.load_default()
    for ri, (key, title, row) in enumerate(thumbs):
        y0 = ri * 342
        dr.text((6, y0 + 4), title, fill=(234, 240, 252), font=lf)
        for ci, th in enumerate(row):
            sheet.paste(th, (ci * 256, y0 + 22))
    sheet.save(os.path.join(vdir, "contact_sheet.png"))
    print(f"variants: {len(thumbs)} themes x {cols} screens -> out/variants/")

def build_variants_page():
    secs = ""
    for key, title, desc, toks in VARIANTS:
        sw = ""
        for nm in ("bg", "surface", "accent", "accent2", "fg", "muted"):
            sw += (f'<div class="swatch"><div class="chip" style="background:#{toks[nm]}">'
                   f'</div><span>{nm}<br>#{toks[nm]}</span></div>')
        imgs = "".join(
            f'<div class="card"><img src="out/variants/{key}_{sn}.png"></div>'
            for sn, _ in VARIANT_SCREENS)
        secs += (f'<h2>{title}</h2><p style="color:#8FA3B8;max-width:900px;line-height:1.5">{desc}</p>'
                 f'<div class="sw" style="margin:12px 0 16px">{sw}</div>'
                 f'<div class="grid" style="grid-template-columns:repeat(auto-fill,minmax(210px,1fr))">{imgs}</div>')
    html = f"""<!doctype html><title>Kōzō OS - theme variants</title>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<style>{CSS}</style>
<header><div class="wrap" style="padding-bottom:0">
<h1>KŌZŌ OS <span class="a">/</span> THEME VARIANTS</h1>
<div class="sub">Twenty themes — six dark-blue colourways, the four stock firmware themes, and ten further
experiments — same screens (Home / Lock / Settings / Files).
Pick a letter, or mix: e.g. B's royal bg with A's electric accent. All values sRGB here;
firmware quantizes to RGB565 and contrast gets re-checked on ST7735S + GC9106.
<a href="index.html">&larr; back to the full proposal</a></div>
</div></header>
<div class="wrap">{secs}</div>
<footer>Kōzō OS (MT6261) - ui_overhaul theme variants - generated by render.py</footer>
"""
    with open(os.path.join(HERE, "variants.html"), "w") as f:
        f.write(html)

# ---------------------------------------------------------------- site
CSS = """
body{background:#0A0E13;color:#EDF3FA;font-family:'JetBrains Mono',monospace;margin:0}
header{border-bottom:3px solid #C7D5E8;padding:28px 20px}
h1{margin:0;font-size:30px;letter-spacing:1px}
h1 .a{color:#C7D5E8}
.sub{color:#8FA3B8;margin-top:8px;max-width:900px;line-height:1.5}
.wrap{max-width:1320px;margin:0 auto;padding:0 20px 40px}
h2{border-left:6px solid #C7D5E8;padding-left:10px;margin:36px 0 14px;font-size:19px}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(240px,1fr));gap:18px}
.card{background:#151B24;border:2px solid #000;box-shadow:4px 4px 0 #000;padding:10px}
.card img{width:100%;image-rendering:pixelated;display:block;background:#000}
.card h3{margin:10px 0 4px;font-size:13px;color:#C7D5E8}
.card p{margin:0;font-size:11.5px;line-height:1.5;color:#C4D2EC}
.ba{display:grid;grid-template-columns:1fr 1fr;gap:18px}
@media(max-width:760px){.ba{grid-template-columns:1fr}}
.sw{display:flex;gap:14px;flex-wrap:wrap}
.swatch{width:110px}
.chip{height:42px;border:2px solid #000;box-shadow:3px 3px 0 #000}
.swatch span{display:block;font-size:10.5px;margin-top:6px;color:#C4D2EC}
table{border-collapse:collapse;width:100%;font-size:12px}
th,td{border:1px solid #263242;padding:7px 9px;text-align:left}
th{color:#C7D5E8;background:#0F1620}
code{color:#7FB2E5}
.note{background:#0F1620;border:2px solid #000;box-shadow:4px 4px 0 #000;padding:12px 14px;line-height:1.6;font-size:12.5px}
a{color:#C7D5E8}
footer{color:#6B7FA3;font-size:11px;padding:20px}
"""

def build_site():
    sim = os.path.join(HERE, "..", "simulator", "out")
    def simimg(n):
        p = os.path.join(sim, n)
        return os.path.relpath(p, HERE) if os.path.exists(p) else None
    ba_pairs = [
        ("01_home_deck.png", "02_home.png", "Home: deck window + 16 dots -> peek rail + n/16"),
        ("11_settings.png", "08_settings_display.png", "Settings: squeezed value -> reserved value column, pill toggles"),
        ("09_files.png", "11_files.png", "Files: clipped names -> glyphs + ~ truncation with extension"),
        ("18_lock.png", "06_lock.png", "Lock: hero clock kept, + battery context and unlock progress"),
    ]
    ba_html = ""
    for old, new, cap in ba_pairs:
        o = simimg(old)
        if o and os.path.exists(os.path.join(OUT, new)):
            ba_html += (f'<div class="card"><h3>BEFORE</h3><img src="{o}">'
                        f'<h3 style="margin-top:12px">AFTER (proposal)</h3><img src="out/{new}">'
                        f'<p>{cap}</p></div>')
    groups = []
    for _, g, _, _, _ in SCREENS:
        if g not in groups:
            groups.append(g)
    sections = ""
    for g in groups:
        cards = ""
        for f, gg, title, note, _ in SCREENS:
            if gg == g:
                cards += (f'<div class="card"><img src="out/{f}.png" alt="{title}">'
                          f'<h3>{title}</h3><p>{note}</p></div>')
        sections += f'<h2>{g}</h2><div class="grid">{cards}</div>'
    def _concept_cards(keys):
        out = ""
        for f, _g, title, note, _fn in SCREENS:
            if f in keys:
                out += (f'<div class="card"><img src="out/{f}.png" alt="{title}">'
                        f'<h3>{title}</h3><p>{note}</p></div>')
        return out
    home_concepts = _concept_cards(["40_h1_typo", "41_h2_split", "42_h3_bigdate", "43_h4_statusboard", "44_h5_bands", "45_h6_leftclock", "46_h7_ring", "47_h8_bottomtime", "48_h9_dualtime", "49_h10_scene"])
    boot_concepts = _concept_cards(["50_s1_wordmark", "51_s2_vertical", "52_s3_percent", "53_s4_bootlog", "54_s5_splitword"])
    apps_strip = ""
    for f, _g, title, note, _fn in SCREENS:
        if f in ("55_alarm", "56_alarm_edit", "57_auth", "58_auth_import", "59_auth_detail", "60_pomodoro"):
            apps_strip += (f'<div class="card"><img src="out/{f}.png" alt="{title}">'
                           f'<h3>{title}</h3><p>{note}</p></div>')
    var_strip = ""
    for key, title, desc, _t in VARIANTS:
        var_strip += (f'<div class="card"><img src="out/variants/{key}_home.png" alt="{title}">'
                      f'<h3>{title}</h3><p>{desc}</p></div>')
    swatches = ""
    for name in ("bg", "surface", "surface2", "fg", "muted", "accent", "accent2", "ok", "warn", "err"):
        rgb = TOK[name]
        hx = "#%02X%02X%02X" % rgb
        swatches += (f'<div class="swatch"><div class="chip" style="background:{hx}">'
                     f'</div><span>{name}<br>{hx}</span></div>')
    html = f"""<!doctype html><title>Kōzō OS UI Overhaul Proposal</title>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<style>{CSS}</style>
<header><div class="wrap" style="padding-bottom:0">
<h1>KŌZŌ OS <span class="a">/</span> UI OVERHAUL PROPOSAL</h1>
<div class="sub">Refined-brutalist redesign of the <b>shell screens only</b>. The renderer
(diff-flush PSRAM backbuffer), input FSM and power state machine are kept. All {len(SCREENS)} screens below are
rendered at true device geometry (128x160) by <code>render.py</code> in this folder - nothing here is
wired into firmware yet. This page is the decision artifact: pick what to adopt, reject, or adjust.</div>
</div></header>
<div class="wrap">
<h2>NEW v8 — Alarm · 2FA Authenticator · Pomodoro (12-hour default)</h2>
<div class="grid">{apps_strip}</div>
<h3 style="color:#C7D5E8;margin:22px 0 10px">More app ideas (prioritised)</h3>
<table>
<tr><th>App</th><th>What</th><th>Effort / needs</th></tr>
<tr><td><b>Notes</b></td><td>Plain-text notes in /NOTES, T9 editor + Reader viewer</td><td>Low - reuses Reader/T9</td></tr>
<tr><td><b>World Clock</b></td><td>4-city dual-time list (H9 promoted)</td><td>Low - RTC offsets only</td></tr>
<tr><td><b>Battery History</b></td><td>48h charge graph from gauge ring buffer</td><td>Low-med - sample storage</td></tr>
<tr><td><b>Files: Copy/Move/Mkdir</b></td><td>Complete the file manager (sheet actions)</td><td>Med - SD write paths exist</td></tr>
<tr><td><b>Habit Tracker</b></td><td>Daily streak grid, sibling of Pomodoro</td><td>Low - date + flags</td></tr>
<tr><td><b>QR Display</b></td><td>Show Wi-Fi/contact QR from a .txt</td><td>Med-high - QR encoder</td></tr>
<tr><td><b>FM Radio</b></td><td>Tune/seek UI once fmprobe verdict lands</td><td>Blocked on HW probe</td></tr>
</table>
<h2>NEW v7 — 10 homescreens + 5 startups (no mascot)</h2>
<div class="grid">{home_concepts}</div>
<h3 style="color:#C7D5E8;margin:22px 0 10px">Startup concepts</h3>
<div class="grid">{boot_concepts}</div>
<h2>v3 typography &amp; spacing pass</h2>
<table>
<tr><th>Role</th><th>Proposal (mock)</th><th>Firmware mapping</th><th>Used for</th></tr>
<tr><td>Display</td><td>Hero, bold</td><td>FONT_HERO</td><td>Clock, timers, lock, calc result</td></tr>
<tr><td>Title</td><td>Body bold, slight tracking</td><td>FONT_BODY in accent/fg</td><td>Screen &amp; card titles, focused labels</td></tr>
<tr><td>Body</td><td>Body regular</td><td>FONT_BODY</td><td>Row labels, values, filenames (unfocused)</td></tr>
<tr><td>Label</td><td>Micro bold, tracked +1.5, with rule</td><td>FONT_MICRO tracked</td><td>Section tags (DISPLAY, PREVIEW…)</td></tr>
<tr><td>Caption</td><td>Micro regular, muted</td><td>FONT_MICRO muted</td><td>Dates, counts, hints, telemetry labels</td></tr>
</table>
<div class="note" style="margin-top:12px">
<b>One rhythm everywhere:</b> list rows are pitch 18 / height 17 on every screen (Settings now shows 6 rows),
hairline separators under unfocused rows, a dim rule under every section tag, values pinned to one
right column, softkey labels letterspaced. Hierarchy comes from weight + colour + size together —
in firmware (single-weight bitmap fonts) that maps to size + colour + tracking, with focus shown by
accent fill rather than weight. Structure first, decoration second.
</div>
<h2>v2 polish pass (creative additions)</h2>
<div class="note">
<b>Focus language:</b> HUD corner brackets on every focused element (works without colour),
centre softkey always accent-filled (primary-action hierarchy), letterspaced section tags.<br>
<b>Living details:</b> strip mascot reacts to state (sleepy <code>z</code> / focused / star-eyed torch),
blinking clock colons + charging segment-chase + food pulse in firmware (statics here),
live EQ bars in Music, phosphor-trail persistence in Signal scope.<br>
<b>Texture:</b> dithered edge-fade over the Home peek tiles, dithered night sky + crescent on the
lock screen, dot-grid plot backgrounds - all via the existing Bayer/dither primitives, no gradients.<br>
<b>Files:</b> focused long names marquee-scroll (screen 35). <b>OSD:</b> transient centre card for
volume-style keys (screen 36). <b>Calendar:</b> weekends dimmed. Shared-element launch (app icon
grows from tile to header) is noted for the firmware phase - needs the snapshot path, not a static mock.
</div>
<h2>Theme variants (20) — pick a default</h2>
<div class="grid">{var_strip}</div>
<p style="margin-top:12px"><a href="variants.html">Compare all 20 themes across Home / Lock / Settings / Files &rarr;</a></p>
<h2>Before / after</h2><div class="grid ba">{ba_html}</div>
<h2>Design tokens (proposal)</h2>
<div class="note"><b>Default theme: Mono Ice</b> — silver-blue accent <code>#C7D5E8</code> on <code>#0A0E13</code>, soft blue reserved for telemetry. (Variant L of 20.) One perfected default first;
the other firmware themes can be re-audited against it later. <code>muted</code> is lifted vs today's
0x7BCF for the small physical panel; <code>accent2</code> cyan is reserved for telemetry
(BAT/SD labels, heap) instead of every label. Values shown sRGB; firmware quantizes to RGB565 -
re-check contrast on both ST7735S and GC9106.</div>
<div class="sw" style="margin-top:14px">{swatches}</div>
<h2>Interaction grammar (codified)</h2>
<table>
<tr><th>Key</th><th>Meaning everywhere</th><th>Notes</th></tr>
<tr><td><code>OK</code> (centre)</td><td>Primary verb of the screen (labelled)</td><td>On Home it launches on release (kept).</td></tr>
<tr><td><code>LSK</code></td><td>More / options</td><td>APPS on Home/launcher; OPTS in Files. Hold = quick sheet.</td></tr>
<tr><td><code>RSK</code></td><td>Back</td><td>Home exception (torch) moves to the quick sheet: MORE.</td></tr>
<tr><td><code>END</code></td><td>Home</td><td>Hold 1.1s = power menu (documented on Controls screen).</td></tr>
<tr><td><code>*</code> hold / <code>#</code> hold</td><td>Lock / mute</td><td>Unlock is hold-* on lock screen; documented in-product.</td></tr>
</table>
<h2>Type &amp; layout rules</h2>
<div class="note">HERO (existing digit font, full-width layouts now fit it) for clock/time on
Home/Stopwatch/Countdown/Lock. BODY for primary row labels and values; MICRO only for tags,
hints and secondary data. Names truncate as <code>VERYLONGNA~.TXT</code> - tilde, extension kept.
Directories never print a 0-byte size. Focused row value columns never move.</div>
{sections}
<h2>If adopted: what changes in firmware</h2>
<div class="note">
<b>Changed:</b> <code>firmware/services/ui_shell.c</code> (draw functions for Home, Launcher,
Settings, Files, overlays; icon bitmaps; truncation helpers), theme token data in
<code>ui_core.c</code> (contrast lift), simulator scenario updates where navigation paths change.<br>
<b>Unchanged:</b> <code>ui_core</code> renderer/flush/PSRAM, <code>ui_input</code> FSM + T9 engine,
<code>ui_power</code> state machine, HAL drivers, app set and game logic. Optional follow-up
(not in this proposal): unify Hex/Reader/Music/Photos browsers under Files open-with.
<br><br>Generated by <code>ui_overhaul/render.py</code> - re-run after edits:
<code>python3 ui_overhaul/render.py</code>. Serve locally: <code>python3 -m http.server --directory ui_overhaul 8000</code>
</div>
</div>
<footer>Kōzō OS (MT6261) - ui_overhaul proposal - not yet adopted. Current firmware shots: ../simulator/out/</footer>
"""
    with open(os.path.join(HERE, "index.html"), "w") as f:
        f.write(html)

def main():
    os.makedirs(OUT, exist_ok=True)
    thumbs = []
    for i, (f, _g, title, _n, fn) in enumerate(SCREENS):
        k = K()
        fn(k)
        p = os.path.join(OUT, f + ".png")
        k.img.save(p)
        print(f"{f:24s} {title}")
        thumbs.append((f, title, k.img.resize((256, 320), Image.NEAREST)))
    cols = 4
    rows = (len(thumbs) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * 256, rows * (320 + 20)), (24, 24, 28))
    dr = ImageDraw.Draw(sheet)
    try:
        lf = ImageFont.load_default(size=13)
    except Exception:
        lf = ImageFont.load_default()
    for i, (f, title, th) in enumerate(thumbs):
        x, y = (i % cols) * 256, (i // cols) * 340
        sheet.paste(th, (x, y))
        dr.text((x + 4, y + 324), f"{f} {title}", fill=(230, 230, 230), font=lf)
    sheet.save(os.path.join(OUT, "contact_sheet.png"))
    render_variants()
    if "--shots-only" not in sys.argv:
        build_site()
        build_variants_page()
        print(f"wrote {len(thumbs)} shots + contact_sheet.png + index.html -> {HERE}")

if __name__ == "__main__":
    main()
