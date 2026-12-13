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

TOK = {
    "bg":       hx("070D1A"),
    "surface":  hx("111A2E"),
    "surface2": hx("1B2742"),
    "ink":      hx("02040A"),
    "fg":       hx("EAF0FC"),
    "muted":    hx("93A7CC"),   # periwinkle-grey, lifted for panel
    "accent":   hx("3E9BFF"),   # electric ice blue
    "accent_fg": hx("061222"),
    "accent2":  hx("31E3D8"),   # teal-cyan, telemetry only
    "ok":       hx("3ED97E"),
    "warn":     hx("FFC53D"),
    "err":      hx("FF5A6E"),
    "dim":      hx("33415E"),
}

def _font(sz_dev):
    cands = [
        "/usr/share/fonts/TTF/JetBrainsMonoNerdFont-Bold.ttf",
        "/usr/share/fonts/TTF/JetBrainsMonoNLNerdFont-Bold.ttf",
        "/usr/share/fonts/TTF/HackNerdFontMono-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
    ]
    for p in cands:
        if os.path.exists(p):
            return ImageFont.truetype(p, int(sz_dev * S))
    hits = sorted(glob.glob("/usr/share/fonts/**/*Mono*Bold*.ttf", recursive=True))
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
        self.rect(x, y, 3, h, fill=TOK["surface2"])
        if total > 0:
            bh = max(4, int(h * visible / total))
            by = y + int((h - bh) * first / max(1, total - visible))
            self.rect(x, by, 3, bh, fill=TOK["muted"])

    # -- chrome --
    def status(self, bat=68, charging=False, low=False):
        self.txt(4, 2, "LAVA A3", F_MICRO, TOK["accent"])
        col = TOK["err"] if low else TOK["muted"]
        self.txt(108, 2, f"{bat}%", F_MICRO, col, "right")
        # battery icon 90..104
        bx, by, bw, bh = 110, 3, 13, 8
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
                self.txt(x + 19, 149, lab, F_MICRO, TOK["accent_fg"], "center")
                continue
            self.card(x, 146, 38, 13, shadow=True)
            self.txt(x + 19, 149, lab, F_MICRO, TOK["fg"], "center")

    def tag(self, s, x=6, y=16):
        self.txt(x, y, s, F_MICRO, TOK["accent2"], track=1.5)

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
        self.txt(lx, y + 4, label, F_BODY, lc)
        if pill is not None:
            pw = 26
            px = 124 - pw - 6
            on = bool(pill)
            if on:
                self.rect(px, y + 4, pw, 12, fill=TOK["accent"] if not focused else TOK["accent_fg"])
                self.txt(px + pw / 2, y + 6, "ON", F_MICRO, TOK["accent_fg"] if not focused else TOK["accent"], "center")
            else:
                self.rect(px, y + 4, pw, 12, outline=TOK["muted"], width=1)
                self.txt(px + pw / 2, y + 6, "OFF", F_MICRO, vc, "center")
        elif value:
            self.txt(118, y + 5, value, F_BODY, vc, "right")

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
def scr_boot(k):
    k.status()
    cx = 64
    # emblem: bot head
    k.d.rounded_rectangle([44 * S, 30 * S, 84 * S, 58 * S], radius=8 * S,
                          outline=TOK["accent"], width=int(2 * S))
    k.line([(64, 30), (64, 24)], TOK["accent"], 1.5)
    k.d.ellipse([61 * S, 20 * S, 67 * S, 26 * S], fill=TOK["accent"])
    k.rect(52, 40, 7, 6, fill=TOK["fg"]); k.rect(69, 40, 7, 6, fill=TOK["fg"])
    for i in range(3):
        k.rect(58 + i * 5, 50, 3, 4, fill=TOK["muted"])
    k.txt(cx, 66, "LAVA A3", F_TITLE, TOK["accent"], "center")
    k.txt(cx, 80, "CUSTOM OS", F_MICRO, TOK["muted"], "center")
    k.segbar(34, 96, 60, 4, 9, 10)
    k.txt(cx, 106, "90%", F_HERO, TOK["fg"], "center")
    k.txt(cx, 134, "PRESS ANY KEY TO SKIP", F_MICRO, TOK["dim"], "center")

def scr_home(k, focus=0, strip="none", banner=None, toast=None, bat=68, charging=False):
    k.status(bat=bat, charging=charging, low=(banner == "low"))
    y = 14
    if banner:
        bc = TOK["err"] if banner == "low" else TOK["warn"]
        k.rect(0, y, 127, 11, fill=bc)
        msg = "LOW BATTERY 15% - PLUG IN" if banner == "low" else "CHARGING - 68%"
        k.txt(64, y + 2, msg, F_MICRO, TOK["ink"], "center")
        y += 12
    # hero clock card
    ch = 42
    k.card(4, y + 2, 120, ch)
    k.txt(12, y + 8, "19:07", F_HERO, TOK["fg"])
    k.txt(12, y + 32, "TUE 08.12.2026", F_MICRO, TOK["muted"])
    vx = 88
    k.line([(vx - 4, y + 7), (vx - 4, y + ch - 5)], TOK["ink"], 1)
    k.txt(vx, y + 7, "BAT", F_MICRO, TOK["accent2"])
    k.txt(vx + 20, y + 7, f"{bat}%", F_MICRO, TOK["fg"])
    k.segbar(vx, y + 17, 32, 3, max(0, (bat * 8) // 100), 8, on=TOK["ok"] if charging else TOK["accent"])
    k.txt(vx, y + 23, "SD", F_MICRO, TOK["accent2"]); k.txt(vx + 20, y + 23, "OK", F_MICRO, TOK["ok"])
    k.txt(vx, y + 31, "AUX", F_MICRO, TOK["accent2"]); k.txt(vx + 20, y + 31, "--", F_MICRO, TOK["muted"])
    # service strip
    sy = y + ch + 6
    k.card(4, sy, 120, 20)
    if strip == "countdown":
        k.mini_bot(8, sy + 4, "run")
        k.txt(27, sy + 4, "TMR 04:58", F_BODY, TOK["fg"])
        k.segbar(8, sy + 15, 112, 3, 6, 18)
    elif strip == "stopwatch":
        k.mini_bot(8, sy + 4, "run")
        k.txt(27, sy + 4, "TMR 00:01:38", F_BODY, TOK["fg"])
        k.segbar(8, sy + 15, 112, 3, 9, 18)
    elif strip == "torch":
        k.mini_bot(8, sy + 4, "torch")
        k.txt(27, sy + 4, "TORCH ON", F_BODY, TOK["fg"])
        k.segbar(8, sy + 15, 112, 3, 18, 18)
    else:
        k.mini_bot(8, sy + 4, "idle")
        k.txt(27, sy + 4, "NO TRACK", F_BODY, TOK["muted"])
        k.segbar(8, sy + 15, 112, 3, 0, 18, off=TOK["surface2"])
    # peek rail
    ry = sy + 24
    rh = 36
    prev_i = (focus - 1) % len(APPS)
    next_i = (focus + 1) % len(APPS)
    for (rx, rw, idx, is_c) in [(2, 28, prev_i, False), (32, 64, focus, True), (98, 28, next_i, False)]:
        nm, ic = APPS[idx]
        if is_c:
            k.card(rx, ry, rw, rh, focus=True, shadow=False)
            k.icon(ic, rx + rw // 2 - 9, ry + 3, 18, TOK["accent_fg"])
            k.txt(rx + rw // 2, ry + 23, nm, F_BODY, TOK["accent_fg"], "center")
        else:
            k.card(rx, ry + 3, rw, rh - 6)
            k.icon(ic, rx + rw // 2 - 6, ry + 6, 12, TOK["dim"])
            k.txt(rx + rw // 2, ry + 22, nm, F_MICRO, TOK["muted"], "center")
    # dithered edge fade over the peek tiles (cheap ordered pattern)
    for fx in range(6):
        for fy in range(int(ry), int(ry + rh), 2):
            if (fx * 7 + fy * 3) % (7 - fx) == 0:
                k.rect(fx, fy, 1, 1, fill=TOK["bg"])
            if ((6 - fx) * 7 + fy * 3) % (7 - fx) == 0:
                k.rect(127 - fx, fy, 1, 1, fill=TOK["bg"])
    k.txt(8, ry + rh + 3, f"{focus + 1:02d}/16", F_MICRO, TOK["dim"])
    if toast:
        k.card(64 - 26, 118, 52, 16, fill=TOK["accent"], shadow=False)
        k.txt(64, 121, toast, F_MICRO, TOK["accent_fg"], "center")
    k.softkeys("APPS", "OPEN", "MORE")

def scr_launcher(k):
    k.status()
    k.card(4, 16, 120, 16, fill=TOK["accent"], shadow=False)
    k.txt(10, 19, "APPS", F_BODY, TOK["accent_fg"])
    k.txt(118, 20, "16", F_MICRO, TOK["accent_fg"], "right")
    rows = [(0, "FILES"), (1, "SIG"), (2, "SETUP"), (3, "TIMER"), (4, "ABOUT")]
    # display full names, not shorts, in drawer
    full = ["Files", "Signal", "Settings", "Stopwatch", "About"]
    for i in range(5):
        y = 36 + i * 20
        foc = (i == 0)
        nm, ic = APPS[i]
        k.row(y, full[i].upper(), "", focused=foc, icon=ic, h=20)
    k.scrollbar(122, 36, 100, 0, 16, 5)
    k.softkeys("APPS", "OPEN", "BACK")

def _settings(k, tag_s, rows, focus_i, soft=("", "OK", "BACK")):
    k.status()
    k.tag(tag_s)
    y = 27
    for i, (lab, val, pill) in enumerate(rows):
        k.row(y, lab, val, focused=(i == focus_i), pill=pill, h=19)
        y += 20
    k.scrollbar(122, 27, 105, max(0, focus_i - 2), 12, 5)
    k.softkeys(*soft)

def scr_settings_display(k):
    k.status(); k.tag("DISPLAY")
    # focused BRIGHT row: stepper + segments, value stays put
    y = 27
    k.rect(4, y, 120, 19, fill=TOK["accent"]); k.rect(4, y, 120, 19, outline=TOK["ink"], width=1)
    k.brackets(5, y + 1, 118, 17, ln=4)
    k.txt(8, y + 4, "BRIGHT", F_BODY, TOK["accent_fg"])
    k.txt(58, y + 4, "<", F_BODY, TOK["accent_fg"])
    k.txt(66, y + 4, "7", F_BODY, TOK["accent_fg"])
    k.txt(74, y + 4, ">", F_BODY, TOK["accent_fg"])
    k.segbar(84, y + 7, 32, 5, 7, 10, on=TOK["accent_fg"], off=hx("C77A2B"))
    rows = [("TIMEOUT", "30S", None), ("DIM", "", True), ("KPD LIGHT", "AUTO", None), ("ANIM", "SMOOTH", None)]
    yy = y + 20
    for lab, val, pill in rows:
        k.row(yy, lab, val, pill=pill, h=19); yy += 20
    k.scrollbar(122, 27, 105, 0, 12, 5)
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
        k.row(y, lab, val, focused=(i == 2), pill=pill, h=19,
              vcol=TOK["dim"] if (lab == "LAST CRASH") else None)
        y += 20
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
        k.icon(ic, 8, y + 2, 13, TOK["accent_fg"] if foc else TOK["accent"])
        # focused long names marquee-scroll (rendered mid-scroll):
        disp = nm[4:] if (foc and len(nm) > 12) else trunc(nm, 12)
        k.txt(25, y + 4, disp, F_ROW, lc)
        if sz:
            k.txt(118, y + 4, sz, F_SMALL, vc, "right")
        y += 18
    return y

def scr_files(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(10, 19, "/SD", F_BODY, TOK["accent"])
    k.txt(118, 21, "6 ITEMS", F_MICRO, TOK["muted"], "right")
    _file_rows(k, [
        ("doc", "DEMO.TXT", "19K"), ("music", "MUSIC002.WAV", "200K"),
        ("doc", "README.TXT", "512B"), ("image", "PHOTO001.BMP", "40K"),
        ("folder", "AUDIO", ""), ("doc", "VERYLONGNAME.TXT", "321B")], 0)
    k.softkeys("OPTS", "OPEN", "BACK")

def scr_files_sheet(k):
    scr_files(k)
    k.dim(150)
    k.card(4, 62, 120, 80, fill=TOK["surface"])
    k.txt(10, 66, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(118, 68, "19K", F_MICRO, TOK["muted"], "right")
    k.line([(8, 78), (120, 78)], TOK["ink"], 1)
    acts = [("OPEN", "doc", False), ("HEX VIEW", "hex", True), ("RENAME", "lab", False),
            ("DELETE", "doc", False), ("SAVE LOG", "reader", False)]
    y = 82
    for lab, ic, foc in acts:
        if foc:
            k.rect(8, y - 1, 112, 11, fill=TOK["accent"])
            k.txt(14, y + 1, lab, F_MICRO, TOK["accent_fg"])
        else:
            c = TOK["err"] if lab == "DELETE" else TOK["fg"]
            k.txt(14, y + 1, lab, F_MICRO, c)
        y += 12
    k.softkeys("", "SEL", "BACK")

def scr_hex(k):
    k.status()
    k.card(4, 16, 120, 15)
    k.txt(10, 19, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(118, 21, "19K", F_MICRO, TOK["muted"], "right")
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
    k.txt(6, y + 2, "PGUP/PGDN OR HOLD #", F_MICRO, TOK["dim"])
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
    k.card(4, 28, 120, 40)
    k.txt(64, 40, "00:01:38", F_HERO, TOK["fg"], "center")
    k.txt(64, 66, "RUNNING", F_MICRO, TOK["ok"], "center")
    for i, s in enumerate(["LAP 2   00:01:12", "LAP 1   00:00:44"]):
        y = 76 + i * 16
        k.txt(10, y, s, F_BODY, TOK["fg"] if i == 0 else TOK["muted"])
        k.line([(8, y + 12), (120, y + 12)], TOK["surface2"], 1)
    k.segbar(8, 116, 112, 4, 10, 18)
    k.softkeys("RESET", "STOP", "BACK")

def scr_about(k):
    k.status()
    k.icon("about", 56, 20, 16, TOK["accent"])
    k.txt(64, 40, "LAVA A3", F_TITLE, TOK["fg"], "center")
    k.txt(64, 54, "CUSTOM OS - UI2", F_MICRO, TOK["muted"], "center")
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
    pairs = [("OK", "OPEN / CONFIRM"), ("LSK", "MORE / OPTIONS"), ("RSK", "BACK"),
             ("END", "GO HOME"), ("* HOLD", "LOCK"), ("# HOLD", "MUTE TOGGLE"),
             ("LSK HOLD", "QUICK SHEET"), ("END HOLD", "POWER MENU")]
    y = 28
    for a, b in pairs:
        k.card(8, y, 34, 11, fill=TOK["surface2"], shadow=False)
        k.txt(25, y + 2, a, F_MICRO, TOK["accent"], "center")
        k.txt(48, y + 2, b, F_SMALL, TOK["fg"])
        y += 14
    k.softkeys("", "", "BACK")

def scr_text(k):
    k.status(); k.tag("SET TIME")
    k.card(14, 36, 100, 44)
    k.txt(64, 48, "19:07", F_HERO, TOK["fg"], "center")
    k.rect(95, 52, 6, 16, fill=TOK["accent"])  # caret block
    k.card(46, 88, 36, 13, fill=TOK["surface2"], shadow=False)
    k.txt(64, 91, "123", F_MICRO, TOK["accent2"], "center")
    k.txt(64, 110, "KEYS 0-9, * MODE, # SPACE", F_MICRO, TOK["muted"], "center")
    k.txt(64, 122, "BLINKING CARET = LIVE EDIT", F_MICRO, TOK["dim"], "center")
    k.softkeys("OK", "SET", "CANCEL")

def scr_calc(k):
    k.status(); k.tag("CALCULATOR")
    k.card(4, 28, 120, 42)
    k.txt(118, 34, "12 + 34 =", F_BODY, TOK["muted"], "right")
    k.txt(118, 48, "46", F_HERO, TOK["accent"], "right")
    ops = [("7", "8", "9", "/"), ("4", "5", "6", "x"), ("1", "2", "3", "-"), ("0", ".", "=", "+")]
    y = 78
    for r_ in ops:
        x = 10
        for j, cell in enumerate(r_):
            foc = (cell == "=")
            k.card(x, y, 24, 13, focus=foc, shadow=False)
            k.txt(x + 12, y + 3, cell, F_BODY, TOK["accent_fg"] if foc else TOK["fg"], "center")
            x += 28
        y += 17
    k.softkeys("CLR", "=", "BACK")

def scr_countdown(k):
    k.status(); k.tag("COUNTDOWN")
    k.card(4, 28, 120, 44)
    k.txt(64, 40, "04:58", F_HERO, TOK["fg"], "center")
    k.txt(64, 66, "RUNNING", F_MICRO, TOK["ok"], "center")
    chips = ["1M", "5M", "10M", "30M"]
    x = 12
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
    k.txt(10, 19, "READER", F_BODY, TOK["accent"])
    k.txt(118, 21, "3 TXT", F_MICRO, TOK["muted"], "right")
    _file_rows(k, [("doc", "DEMO.TXT", "19K"), ("doc", "README.TXT", "512B"),
                   ("doc", "NOTES.TXT", "2K")], 0, y0=38)
    k.txt(64, 112, "ONLY .TXT FILES SHOWN", F_MICRO, TOK["dim"], "center")
    k.softkeys("", "OPEN", "BACK")

def scr_reader_text(k):
    k.status()
    k.card(4, 16, 120, 15)
    k.txt(10, 19, "DEMO.TXT", F_BODY, TOK["accent"])
    k.txt(118, 21, "12%", F_MICRO, TOK["muted"], "right")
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
    k.txt(8, 33, "LAST EVENT", F_MICRO, TOK["muted"])
    k.txt(8, 44, "OK - PRESS", F_TITLE, TOK["accent"])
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
    k.txt(10, 19, "/AUDIO", F_BODY, TOK["accent_fg"])
    k.txt(118, 21, "2 WAV", F_MICRO, TOK["accent_fg"], "right")
    _file_rows(k, [("music", "SONG.WAV", "32K"), ("music", "CHIME.WAV", "32K")], 0, y0=38)
    k.card(4, 86, 120, 52)
    k.txt(10, 91, "SONG.WAV", F_BODY, TOK["fg"])
    k.txt(118, 91, "PLAYING", F_SMALL, TOK["ok"], "right")
    k.txt(10, 104, "00:12 / 01:48", F_SMALL, TOK["muted"])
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
    k.txt(10, 19, "/PHOTOS", F_BODY, TOK["accent"])
    k.txt(118, 21, "4 IMG", F_MICRO, TOK["muted"], "right")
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
    k.txt(64, 34, "19:07", F_HERO, TOK["fg"], "center")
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
    k.txt(64, 130, "PRESS ANY KEY", F_MICRO, TOK["dim"], "center")

def scr_quick(k):
    scr_home(k, focus=2)
    k.dim(150)
    k.card(4, 58, 120, 84, fill=TOK["surface"])
    k.txt(10, 62, "QUICK", F_BODY, TOK["accent"])
    rows = [("TORCH", True), ("SILENT", False), ("SCREENSHOT", None), ("SAFE EJECT SD", None)]
    y = 76
    for lab, pill in rows:
        k.txt(10, y + 2, lab, F_BODY, TOK["err"] if lab == "SAFE EJECT SD" else TOK["fg"])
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
    k.card(4, 62, 120, 80, fill=TOK["surface"])
    k.txt(10, 66, "POWER", F_BODY, TOK["accent"])
    items = [("POWER OFF", TOK["err"], True), ("REBOOT", TOK["fg"], False),
             ("BOOTLOADER", TOK["fg"], False), ("CANCEL", TOK["muted"], False)]
    y = 82
    for lab, c, foc in items:
        if foc:
            k.rect(8, y - 2, 112, 13, fill=TOK["accent"])
            k.txt(14, y, lab, F_BODY, TOK["accent_fg"])
        else:
            k.txt(14, y, lab, F_BODY, c)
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
    k.card(18, 102, 44, 11, fill=TOK["accent"], shadow=False)
    k.txt(40, 105, "CANCEL", F_MICRO, TOK["accent_fg"], "center")
    k.rect(72, 102, 38, 11, outline=TOK["muted"], width=1)
    k.txt(91, 105, "ERASE", F_MICRO, TOK["muted"], "center")

def scr_files_marquee(k):
    k.status()
    k.card(4, 16, 120, 16)
    k.txt(10, 19, "/SD", F_BODY, TOK["accent"])
    k.txt(118, 21, "6 ITEMS", F_MICRO, TOK["muted"], "right")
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

# ---------------------------------------------------------------- registry
def V(fn, **kw):
    def g(k):
        fn(k, **kw)
    return g

SCREENS = [
    # (file, group, title, note, fn)
    ("01_boot", "Core flow", "Boot splash", "Emblem + segmented progress. Any key skips; Anim-Off goes straight Home.", scr_boot),
    ("02_home", "Core flow", "Home (peek rail)", "Hero clock, glance strip, neighbours peek either side of the focused app. Replaces deck+dots.", V(scr_home, focus=0)),
    ("03_home_countdown", "Core flow", "Home - countdown running", "Background countdown owns the strip; progress is a thin bar, copy stays tiny.", V(scr_home, focus=6, strip="countdown", bat=64)),
    ("04_home_lowbat", "Core flow", "Home - low-battery banner", "Warn/err strip under the status bar; battery icon also turns err. No modal.", V(scr_home, focus=2, strip="torch", banner="low", toast="TORCH ON", bat=15)),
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
]

# ---------------------------------------------------------------- site
CSS = """
body{background:#070D1A;color:#EAF0FC;font-family:'JetBrains Mono',monospace;margin:0}
header{border-bottom:3px solid #3E9BFF;padding:28px 20px}
h1{margin:0;font-size:30px;letter-spacing:1px}
h1 .a{color:#3E9BFF}
.sub{color:#93A7CC;margin-top:8px;max-width:900px;line-height:1.5}
.wrap{max-width:1320px;margin:0 auto;padding:0 20px 40px}
h2{border-left:6px solid #3E9BFF;padding-left:10px;margin:36px 0 14px;font-size:19px}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(240px,1fr));gap:18px}
.card{background:#111A2E;border:2px solid #000;box-shadow:4px 4px 0 #000;padding:10px}
.card img{width:100%;image-rendering:pixelated;display:block;background:#000}
.card h3{margin:10px 0 4px;font-size:13px;color:#3E9BFF}
.card p{margin:0;font-size:11.5px;line-height:1.5;color:#C4D2EC}
.ba{display:grid;grid-template-columns:1fr 1fr;gap:18px}
@media(max-width:760px){.ba{grid-template-columns:1fr}}
.sw{display:flex;gap:14px;flex-wrap:wrap}
.swatch{width:110px}
.chip{height:42px;border:2px solid #000;box-shadow:3px 3px 0 #000}
.swatch span{display:block;font-size:10.5px;margin-top:6px;color:#C4D2EC}
table{border-collapse:collapse;width:100%;font-size:12px}
th,td{border:1px solid #24314F;padding:7px 9px;text-align:left}
th{color:#3E9BFF;background:#0C1424}
code{color:#31E3D8}
.note{background:#0C1424;border:2px solid #000;box-shadow:4px 4px 0 #000;padding:12px 14px;line-height:1.6;font-size:12.5px}
a{color:#3E9BFF}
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
    swatches = ""
    for name in ("bg", "surface", "surface2", "fg", "muted", "accent", "accent2", "ok", "warn", "err"):
        rgb = TOK[name]
        hx = "#%02X%02X%02X" % rgb
        swatches += (f'<div class="swatch"><div class="chip" style="background:{hx}">'
                     f'</div><span>{name}<br>{hx}</span></div>')
    html = f"""<!doctype html><title>Lava A3 UI Overhaul Proposal</title>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<style>{CSS}</style>
<header><div class="wrap" style="padding-bottom:0">
<h1>LAVA A3 <span class="a">/</span> UI OVERHAUL PROPOSAL</h1>
<div class="sub">Refined-brutalist redesign of the <b>shell screens only</b>. The renderer
(diff-flush PSRAM backbuffer), input FSM and power state machine are kept. All {len(SCREENS)} screens below are
rendered at true device geometry (128x160) by <code>render.py</code> in this folder - nothing here is
wired into firmware yet. This page is the decision artifact: pick what to adopt, reject, or adjust.</div>
</div></header>
<div class="wrap">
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
<h2>Before / after</h2><div class="grid ba">{ba_html}</div>
<h2>Design tokens (proposal)</h2>
<div class="note"><b>Default theme: deep navy</b> — ice-blue accent <code>#3E9BFF</code> on
<code>#070D1A</code>, teal-cyan reserved for telemetry. One perfected default first;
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
<footer>Lava A3 (MT6261) - ui_overhaul proposal - not yet adopted. Current firmware shots: ../simulator/out/</footer>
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
    if "--shots-only" not in sys.argv:
        build_site()
        print(f"wrote {len(thumbs)} shots + contact_sheet.png + index.html -> {HERE}")

if __name__ == "__main__":
    main()
