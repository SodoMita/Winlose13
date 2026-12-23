#!/usr/bin/env python3
"""Draws the Winlose13 pointers and writes them as an XCursor theme.

The shapes are our own, in the style of Windows: white with a dark edge and a
soft shadow, a blue ring for busy. Run after changing a shape; the output in
session/cursors is committed, so building needs neither Python nor this script.

    python3 scripts/make-cursors.py    (needs Pillow)
"""
import math
import os
import shutil
import struct

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "session", "cursors", "winlose13")
FONT = os.path.join(ROOT, "assets", "fonts", "Inter-SemiBold.otf")

U = 24          # shapes are drawn on a 24 x 24 grid
K = 20          # pixels per unit while drawing
SIZES = (24, 32, 48)
WHITE = (255, 255, 255, 255)
DARK = (22, 22, 22, 255)
BLUE = (0, 120, 212)


def px(p):
    return (p[0] * K, p[1] * K)


class Mask:
    def __init__(self):
        self.im = Image.new("L", (U * K, U * K), 0)
        self.d = ImageDraw.Draw(self.im)

    def poly(self, pts, v=255):
        self.d.polygon([px(p) for p in pts], fill=v)
        return self

    def box(self, x0, y0, x1, y1, r=0, v=255):
        self.d.rounded_rectangle([x0 * K, y0 * K, x1 * K - 1, y1 * K - 1], r * K, fill=v)
        return self

    def disc(self, cx, cy, r, v=255):
        self.d.ellipse([(cx - r) * K, (cy - r) * K, (cx + r) * K, (cy + r) * K], fill=v)
        return self

    def line(self, pts, w, v=255):
        self.d.line([px(p) for p in pts], fill=v, width=int(w * K), joint="curve")
        for p in pts:
            self.disc(p[0], p[1], w / 2, v)
        return self


def grown(mask, r):
    """The mask widened by r units, with round corners."""
    out = mask.copy()
    for ring in (r, r / 2):
        for a in range(0, 360, 12):
            dx, dy = round(ring * K * math.cos(math.radians(a))), round(ring * K * math.sin(math.radians(a)))
            moved = Image.new("L", mask.size, 0)
            moved.paste(mask, (dx, dy))
            out = ImageChops.lighter(out, moved)
    return out


def solid(color, mask):
    im = Image.new("RGBA", mask.size, color[:3] + (255,))
    a = color[3] if len(color) > 3 else 255
    im.putalpha(mask.point(lambda v: v * a // 255))
    return im


class Art:
    """Layers, bottom up, with one shadow under all of them."""

    def __init__(self):
        self.im = Image.new("RGBA", (U * K, U * K), (0, 0, 0, 0))

    def shape(self, mask, fill=WHITE, edge=DARK, w=1.0):
        if edge:
            self.im.alpha_composite(solid(edge, grown(mask.im, w)))
        self.im.alpha_composite(solid(fill, mask.im))
        return self

    def flat(self, mask, color):
        self.im.alpha_composite(solid(color, mask.im))
        return self

    def layer(self, im):
        self.im.alpha_composite(im)
        return self

    def done(self):
        alpha = self.im.getchannel("A")
        cast = Image.new("L", alpha.size, 0)
        cast.paste(alpha, (round(0.5 * K), round(0.9 * K)))
        cast = cast.filter(ImageFilter.GaussianBlur(0.9 * K)).point(lambda v: v * 36 // 100)
        out = solid((0, 0, 0, 255), cast)
        out.alpha_composite(self.im)
        return out


# ---------------------------------------------------------------- shapes

ARROW = [(1.5, 1.2), (1.5, 17.4), (5.3, 13.8), (7.8, 19.8), (10.8, 18.5), (8.3, 12.8), (13.4, 12.8)]


def arrow(art=None, scale=1.0):
    art = art or Art()
    pts = [(1.5 + (x - 1.5) * scale, 1.2 + (y - 1.2) * scale) for x, y in ARROW]
    return art.shape(Mask().poly(pts), w=0.95)


def hand():
    m = Mask()
    m.box(8.2, 1.4, 11.6, 15, 1.7)                  # the pointing finger
    m.box(11.6, 8.0, 14.7, 15, 1.55)
    m.box(14.7, 8.9, 17.6, 15, 1.45)
    m.box(17.6, 10.0, 20.4, 16, 1.4)
    m.poly([(8.2, 11), (20.4, 12), (20.4, 16.4), (18.6, 20), (18.6, 22), (10.6, 22), (10.6, 20.4),
            (8.2, 17.4)])
    m.line([(5.2, 12.9), (7, 13.2), (9.6, 16.6)], 2.9)  # thumb
    art = Art().shape(m, w=0.95)
    for x, y in ((11.6, 9.6), (14.7, 10.4), (17.6, 11.4)):
        art.flat(Mask().line([(x, y), (x, 13.6)], 0.75), DARK)
    return art


def open_hand():
    m = Mask()
    for x, top in ((7.0, 5.0), (10.1, 3.2), (13.2, 3.8), (16.3, 5.8)):
        m.box(x, top, x + 2.9, 14, 1.45)
    m.poly([(7, 11), (19.2, 11), (19.2, 16), (17.4, 19.4), (17.4, 21.4), (9.8, 21.4), (9.8, 19.6), (7, 16.4)])
    m.line([(4.4, 11.2), (5.8, 11.8), (8.4, 15.6)], 2.8)
    art = Art().shape(m, w=0.95)
    for x, y in ((10.1, 6.0), (13.2, 5.4), (16.3, 7.0)):
        art.flat(Mask().line([(x, y), (x, 12)], 0.7), DARK)
    return art


def closed_hand():
    m = Mask()
    for x, top in ((7.0, 9.0), (10.1, 8.2), (13.2, 8.6), (16.3, 9.6)):
        m.box(x, top, x + 2.9, 14, 1.45)
    m.poly([(7, 11), (19.2, 11), (19.2, 16), (17.4, 19.4), (17.4, 21.4), (9.8, 21.4), (9.8, 19.6), (7, 16.4)])
    m.box(5.0, 11.4, 8.4, 16.6, 1.7)
    art = Art().shape(m, w=0.95)
    for x, y in ((10.1, 10.0), (13.2, 10.0), (16.3, 11.0)):
        art.flat(Mask().line([(x, y), (x, 12.4)], 0.7), DARK)
    return art


def ibeam(turn=0):
    m = Mask()
    m.box(11.35, 4.6, 12.65, 19.4)
    m.line([(9.1, 3.9), (10.6, 4.0), (12, 5.2), (13.4, 4.0), (14.9, 3.9)], 1.25)
    m.line([(9.1, 20.1), (10.6, 20.0), (12, 18.8), (13.4, 20.0), (14.9, 20.1)], 1.25)
    if turn:
        m.im = m.im.rotate(turn)
    return Art().shape(m, fill=DARK, edge=WHITE, w=0.85)


def turned(pts, deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return [(12 + (x - 12) * c - (y - 12) * s, 12 + (x - 12) * s + (y - 12) * c) for x, y in pts]


DOUBLE = [(1.9, 12), (7.1, 6.9), (7.1, 10.6), (16.9, 10.6), (16.9, 6.9), (22.1, 12), (16.9, 17.1),
          (16.9, 13.4), (7.1, 13.4), (7.1, 17.1)]


def resize(deg):
    return Art().shape(Mask().poly(turned(DOUBLE, deg)), w=0.95)


def four_way():
    m = Mask()
    head = [(1.4, 12), (5.8, 7.9), (5.8, 10.8), (12, 10.8), (12, 13.2), (5.8, 13.2), (5.8, 16.1)]
    for deg in (0, 90, 180, 270):
        m.poly(turned(head, deg))
    return Art().shape(m, w=0.95)


def split(deg):
    m = Mask()
    for x in (10.1, 12.7):
        m.poly(turned([(x, 4.5), (x + 1.2, 4.5), (x + 1.2, 19.5), (x, 19.5)], deg))
    head = [(2.6, 12), (6.6, 8.2), (6.6, 11.3), (10.4, 11.3), (10.4, 12.7), (6.6, 12.7), (6.6, 15.8)]
    for half in (0, 180):
        m.poly(turned(head, deg + half))
    return Art().shape(m, w=0.95)


def crosshair():
    m = Mask()
    m.box(11.45, 3, 12.55, 21)
    m.box(3, 11.45, 21, 12.55)
    return Art().shape(m, fill=DARK, edge=WHITE, w=0.75)


def cell():
    m = Mask()
    m.box(10.2, 4, 13.8, 20)
    m.box(4, 10.2, 20, 13.8)
    return Art().shape(m, w=1.0)


def ring(cx, cy, r, width, turn, art):
    """The busy ring: a pale track and a blue arc with a fading tail."""
    base = Mask().disc(cx, cy, r + width / 2).disc(cx, cy, r - width / 2, 0)
    art.shape(base, fill=(196, 224, 247, 255), edge=WHITE, w=0.6)
    arc = Image.new("RGBA", base.im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(arc)
    bounds = [(cx - r - width / 2) * K, (cy - r - width / 2) * K, (cx + r + width / 2) * K, (cy + r + width / 2) * K]
    span, steps = 260, 26
    for i in range(steps):
        t = (i + 1) / steps
        a0 = turn - span + span * i / steps
        d.arc(bounds, a0, a0 + span / steps + 1.5, fill=BLUE + (int(40 + 215 * t),), width=int(width * K))
    end = math.radians(turn)
    hx, hy = cx + r * math.cos(end), cy + r * math.sin(end)
    d.ellipse([(hx - width / 2) * K, (hy - width / 2) * K, (hx + width / 2) * K, (hy + width / 2) * K],
              fill=BLUE + (255,))
    return art.layer(arc)


def busy(frame, frames):
    return ring(12, 12, 7.4, 3.4, frame * 360 / frames - 90, Art())


def working(frame, frames):
    return ring(16.6, 16.4, 4.3, 2.4, frame * 360 / frames - 90, arrow(scale=0.86))


def badge(art, draw):
    art.shape(Mask().box(12.2, 12.6, 22.4, 22.8, 2), fill=WHITE, edge=DARK, w=0.7)
    draw(art)
    return art


def copy():
    def plus(a):
        a.flat(Mask().box(16.5, 14.6, 18.1, 20.8).box(14.2, 16.9, 20.4, 18.5), DARK)
    return badge(arrow(), plus)


def alias():
    def bend(a):
        a.flat(Mask().line([(15, 20.6), (15.3, 17.9), (17.4, 16.4), (19, 16.3)], 1.4)
               .poly([(17.8, 13.9), (21.1, 16.4), (17.8, 18.9)]), BLUE + (255,))
    return badge(arrow(), bend)


def context():
    def lines(a):
        m = Mask()
        for y in (15.2, 17.7, 20.2):
            m.box(14.4, y - 0.55, 20.2, y + 0.55, 0.5)
        a.flat(m, DARK)
    return badge(arrow(), lines)


def question():
    def mark(a):
        font = ImageFont.truetype(FONT, int(10.5 * K))
        layer = Image.new("RGBA", (U * K, U * K), (0, 0, 0, 0))
        ImageDraw.Draw(layer).text((17.3 * K, 17.7 * K), "?", font=font, fill=BLUE + (255,), anchor="mm")
        a.layer(layer)
    return badge(arrow(), mark)


def forbidden():
    m = Mask().disc(12, 12, 9).disc(12, 12, 6.2, 0)
    m.line([(7.2, 7.2), (16.8, 16.8)], 2.8)
    return Art().shape(m, w=0.95)


def zoom(plus):
    m = Mask().disc(10, 10, 7.6).disc(10, 10, 5.6, 0)
    m.line([(15.4, 15.4), (20.6, 20.6)], 3)
    art = Art()
    art.flat(Mask().disc(10, 10, 5.6), (255, 255, 255, 170))
    art.shape(m, w=0.9)
    sign = Mask().box(6.8, 9.3, 13.2, 10.7)
    if plus:
        sign.box(9.3, 6.8, 10.7, 13.2)
    return art.flat(sign, DARK)


# name: (drawing, hot spot, other names it answers to)
TIP = (1.5, 1.2)
MID = (12, 12)
CURSORS = {
    "default": (arrow, TIP, ["left_ptr", "arrow", "top_left_arrow", "X_cursor"]),
    "pointer": (hand, (9.9, 1.6), ["hand2", "hand1", "pointing_hand"]),
    "text": (ibeam, MID, ["xterm", "ibeam"]),
    "vertical-text": (lambda: ibeam(90), MID, []),
    "help": (question, TIP, ["question_arrow", "whats_this", "left_ptr_help"]),
    "context-menu": (context, TIP, []),
    "copy": (copy, TIP, ["dnd-copy"]),
    "alias": (alias, TIP, ["link", "dnd-link"]),
    "crosshair": (crosshair, MID, ["cross", "tcross", "cross_reverse", "diamond_cross"]),
    "cell": (cell, MID, ["plus"]),
    "move": (four_way, MID, ["fleur", "all-scroll", "all-resize", "size_all"]),
    "not-allowed": (forbidden, MID, ["no-drop", "crossed_circle", "circle", "forbidden", "dnd-no-drop",
                                     "dnd-none"]),
    "grab": (open_hand, (12, 11), ["openhand"]),
    "grabbing": (closed_hand, (12, 12), ["closedhand", "dnd-move"]),
    "ew-resize": (lambda: resize(0), MID, ["e-resize", "w-resize", "left_side", "right_side",
                                           "sb_h_double_arrow", "size_hor", "h_double_arrow"]),
    "ns-resize": (lambda: resize(90), MID, ["n-resize", "s-resize", "top_side", "bottom_side",
                                            "sb_v_double_arrow", "size_ver", "v_double_arrow"]),
    "nwse-resize": (lambda: resize(45), MID, ["nw-resize", "se-resize", "top_left_corner",
                                              "bottom_right_corner", "size_fdiag", "bd_double_arrow"]),
    "nesw-resize": (lambda: resize(-45), MID, ["ne-resize", "sw-resize", "top_right_corner",
                                               "bottom_left_corner", "size_bdiag", "fd_double_arrow"]),
    "col-resize": (lambda: split(0), MID, ["split_h"]),
    "row-resize": (lambda: split(90), MID, ["split_v"]),
    "zoom-in": (lambda: zoom(True), (10, 10), []),
    "zoom-out": (lambda: zoom(False), (10, 10), []),
}
FRAMES, DELAY = 18, 50
ANIMATED = {
    "wait": (busy, MID, ["watch"]),
    "progress": (working, TIP, ["left_ptr_watch", "half-busy"]),
}


# ---------------------------------------------------------------- XCursor

IMAGE = 0xFFFD0002


def chunk(size, art, hot, delay):
    im = art.resize((size, size), Image.LANCZOS)
    r, g, b, a = im.split()  # premultiplied, stored as B G R A
    data = Image.merge("RGBA", [ImageChops.multiply(b, a), ImageChops.multiply(g, a), ImageChops.multiply(r, a), a])
    xhot, yhot = (min(size - 1, int(v * size / U)) for v in hot)
    return struct.pack("<9I", 36, IMAGE, size, 1, size, size, xhot, yhot, delay) + data.tobytes()


def write(path, arts, hot, delay):
    chunks = [(size, chunk(size, art, hot, delay)) for size in SIZES for art in arts]
    offset = 16 + 12 * len(chunks)
    toc = b""
    for size, data in chunks:
        toc += struct.pack("<3I", IMAGE, size, offset)
        offset += len(data)
    with open(path, "wb") as f:
        f.write(struct.pack("<4s3I", b"Xcur", 16, 0x10000, len(chunks)) + toc)
        for _, data in chunks:
            f.write(data)


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    cursors = os.path.join(OUT, "cursors")
    os.makedirs(cursors)
    with open(os.path.join(OUT, "index.theme"), "w") as f:
        f.write("[Icon Theme]\nName=Winlose13\nComment=Windows-style pointers\nInherits=Adwaita\n")
    for name, (draw, hot, others) in CURSORS.items():
        write(os.path.join(cursors, name), [draw().done()], hot, 0)
        for other in others:
            os.symlink(name, os.path.join(cursors, other))
    for name, (draw, hot, others) in ANIMATED.items():
        write(os.path.join(cursors, name), [draw(i, FRAMES).done() for i in range(FRAMES)], hot, DELAY)
        for other in others:
            os.symlink(name, os.path.join(cursors, other))
    print(f"{len(CURSORS) + len(ANIMATED)} pointers in {OUT}")


if __name__ == "__main__":
    main()
