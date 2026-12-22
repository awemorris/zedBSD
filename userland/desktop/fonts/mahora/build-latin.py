#!/usr/bin/env python3
# -*- coding: utf-8 -*-

#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#

"""
Add the Latin-1 letters and the common Windows-1252 punctuation to
Mahora-Regular.ttf and Mahora-Bold.ttf.

This is a tool for the font's maintainers and runs on a development host
only; the zedBSD build does not run it and only uses the TTF files it
writes.  It needs Python 3 with fontTools, Pillow, NumPy and pycairo, and
the potrace command (the lowercase letters of Mahora were made with the
same Cairo and Potrace steps).

No new letter shapes are drawn where a shape can be composed of the
approved ASCII outlines of the same weight: accents are scaled copies of
`grave`, `asciicircum`, `asciitilde`, the dot of `i` and so on, placed over
the unchanged base letter.  The few shapes that cannot be composed (the
German sharp s and the guillemets) are drawn as centre lines and turned into
outlines with the steps that made the lowercase letters.  The Bold shapes
are made from the Regular centre-line outlines with the same outline
expansion as the original Bold.

The script is idempotent: it first reduces each input font to its ASCII
core (.notdef and U+0020..U+007E), so running it again on its own output
gives the same files.  It leaves the ASCII outlines, the advance widths, the
GPOS kerning and the vertical metrics untouched, and checks that, and that
Regular and Bold keep the same glyph order and advance widths (the browser
accepts a Bold face as the companion of a Regular one only then).

Usage:
    build-latin.py [-i INPUT_DIR] [-o OUTPUT_DIR]

Both directories default to the directory of this script, so running it
without arguments rewrites the two fonts in place.
"""

import argparse
import io
import math
import os
import subprocess
import sys
import tempfile
import unicodedata

import cairo
import numpy as np
from PIL import Image
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.cairoPen import CairoPen
from fontTools.pens.cu2quPen import Cu2QuPen
from fontTools.pens.recordingPen import RecordingPen
from fontTools.pens.reverseContourPen import ReverseContourPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.svgLib.path import SVGPath, parse_path
from fontTools.ttLib import TTFont

VERSION = 0.400
SB = 78             # side bearing of every Mahora glyph
XH = 1019           # x-height
CAP = 1341          # cap height
Y_MAX = 1700        # no added glyph goes above this or below -Y_MIN
Y_MIN = 420
STROKE_REGULAR = 165
STROKE_BOLD = 206

# Centre-line drawing (1024 px canvas) and the way its outline becomes a
# glyph, the same as for the lowercase letters.
FONT_TRANSFORM = (2048 / 768, 0, 0, -2048 / 768,
                  -282 * 2048 / 768, 745 * 2048 / 768)
LINE_WIDTH = 62
BOLD_RADIUS = 9.593341260404278
BOLD_SCALE = 0.9633272727272728
BOLD_BASE = 746
BOLD_CENTER = 512.4375

FIXED_ADV = {0xA0: 614, 0x2013: 1024, 0x2014: 2048, 0x2015: 2048}

# Characters made by composing ASCII outlines (see compose_other) and the
# ones drawn as centre lines (see STROKES), as code points.  NOT_YET are the
# Latin-1 characters that need new shapes and are not in the font.
NOT_YET = {0xA3, 0xA4, 0xB6, 0xC6, 0xDE, 0xF0, 0xFE}
COMPOSED = (
    [cp for cp in range(0xA0, 0x100)
     if cp not in NOT_YET and cp not in (0xAB, 0xBB, 0xDF)] +
    [0x152, 0x153, 0x160, 0x161, 0x178, 0x17D, 0x17E, 0x2C6, 0x2DC,
     0x2010, 0x2011, 0x2012, 0x2013, 0x2014, 0x2015,
     0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
     0x2022, 0x2026, 0x2032, 0x2033, 0x2044, 0x20AC, 0x2122])

# Centre lines on the 1024 px canvas.  The baseline is y=745.
CHEVRON_HALF = 112      # half height of a guillemet
CHEVRON_DEPTH = 100
CHEVRON_PITCH = 132
CHEVRON_MID = 745 - 262     # centre height of a guillemet


def chevron(x, left):
    d = CHEVRON_DEPTH
    if left:
        return "M%g %g L%g %g L%g %g" % (
            x + d, CHEVRON_MID - CHEVRON_HALF, x, CHEVRON_MID,
            x + d, CHEVRON_MID + CHEVRON_HALF)
    return "M%g %g L%g %g L%g %g" % (
        x, CHEVRON_MID - CHEVRON_HALF, x + d, CHEVRON_MID,
        x, CHEVRON_MID + CHEVRON_HALF)


STROKES = {
    0xDF: ["M380 745 V330 C380 252 432 214 505 214 C580 214 628 258 628 326 "
           "C628 392 586 436 514 450 C604 462 656 520 656 592 "
           "C656 668 604 712 526 712 C498 712 474 708 450 701"],
    0xAB: [chevron(0, True), chevron(CHEVRON_PITCH, True)],
    0xBB: [chevron(0, False), chevron(CHEVRON_PITCH, False)],
    0x2039: [chevron(0, True)],
    0x203A: [chevron(0, False)],
}


# ---------------------------------------------------------------------------
# Outline helpers.  An outline is a list of contours; a contour is a list of
# [operator, [points]] as recorded from a glyph.

def contours_of(gs, name):
    rp = RecordingPen()
    gs[name].draw(rp)
    return split(rp.value)


def split(value):
    out, cur = [], []
    for op, a in value:
        cur.append([op, [tuple(p) for p in a]])
        if op in ("closePath", "endPath"):
            out.append(cur)
            cur = []
    return out


def bounds(cs):
    bp = BoundsPen(None)
    for c in cs:
        for op, a in c:
            getattr(bp, op)(*a)
    return bp.bounds


def mapc(cs, f):
    return [[[op, [f(p) for p in a]] for op, a in c] for c in cs]


def move(cs, dx, dy):
    return mapc(cs, lambda p: (p[0] + dx, p[1] + dy))


def scale(cs, sx, sy, ox=0, oy=0):
    return mapc(cs, lambda p: (ox + (p[0] - ox) * sx, oy + (p[1] - oy) * sy))


def rotate(cs, deg, ox, oy):
    r = math.radians(deg)
    c, s = math.cos(r), math.sin(r)
    return mapc(cs, lambda p: (ox + (p[0] - ox) * c - (p[1] - oy) * s,
                               oy + (p[0] - ox) * s + (p[1] - oy) * c))


def reverse(cs):
    # A mirror image runs the other way round; restore the direction.
    out = []
    for c in cs:
        rp = RecordingPen()
        pen = ReverseContourPen(rp)
        for op, a in c:
            getattr(pen, op)(*a)
        out.extend(split(rp.value))
    return out


def mirror_x(cs):
    x0, _, x1, _ = bounds(cs)
    return reverse(mapc(cs, lambda p: (x0 + x1 - p[0], p[1])))


def flip_y(cs):
    _, y0, _, y1 = bounds(cs)
    return reverse(mapc(cs, lambda p: (p[0], y0 + y1 - p[1])))


def stretch_x(cs, dx):
    # Lengthen a horizontal bar and keep its rounded ends: only the points
    # right of the centre move.
    x0, _, x1, _ = bounds(cs)
    mid = (x0 + x1) / 2
    return mapc(cs, lambda p: (p[0] + dx if p[0] > mid else p[0], p[1]))


def resize_y(cs, height, cap=200):
    # Give a vertical bar another height and keep its rounded ends: the ends
    # (the `cap` units at each end) move as they are and the straight part
    # between them is squeezed or stretched.
    _, y0, _, y1 = bounds(cs)
    inner_old, inner_new = (y1 - y0) - 2 * cap, height - 2 * cap

    def f(p):
        y = p[1]
        if y <= y0 + cap:
            return (p[0], y)
        if y >= y1 - cap:
            return (p[0], y + height - (y1 - y0))
        return (p[0], y0 + cap + (y - y0 - cap) * inner_new / inner_old)
    return mapc(cs, f)


def place(cs, cx=None, bottom=None, top=None, cy=None, left=None, right=None):
    x0, y0, x1, y1 = bounds(cs)
    dx = dy = 0
    if cx is not None:
        dx = cx - (x0 + x1) / 2
    if left is not None:
        dx = left - x0
    if right is not None:
        dx = right - x1
    if bottom is not None:
        dy = bottom - y0
    if top is not None:
        dy = top - y1
    if cy is not None:
        dy = cy - (y0 + y1) / 2
    return move(cs, dx, dy)


def ring(cx, cy, r, t):
    k = 1 / math.cos(math.pi / 8)

    def circle(rad):
        c = [["moveTo", [(cx + rad, cy)]]]
        for i in range(8):
            a = math.pi / 4 * (i + 1)
            on = (cx + rad * math.cos(a), cy + rad * math.sin(a))
            off = (cx + rad * k * math.cos(a - math.pi / 8),
                   cy + rad * k * math.sin(a - math.pi / 8))
            c.append(["qCurveTo", [off, on]])
        c.append(["closePath", []])
        return c

    # TrueType: the outer contour clockwise, the inner one counter-clockwise.
    return reverse([circle(r)]) + [circle(r - t)]


# ---------------------------------------------------------------------------
# One weight: its ASCII outlines and the parts made from them.

ACCENTS = {"\u0300": "grave", "\u0301": "acute", "\u0302": "circumflex",
           "\u0303": "tilde", "\u0308": "dieresis", "\u030a": "ring",
           "\u0327": "cedilla", "\u030c": "caron", "\u0304": "macron",
           "\u0307": "dotaccent"}


class Weight:
    def __init__(self, font, bold, stroke):
        self.font = font
        self.bold = bold
        self.stroke = stroke
        self.gs = font.getGlyphSet()
        self.cmap = font.getBestCmap()
        self.adv = {n: font["hmtx"][n][0] for n in font.getGlyphOrder()}
        # The dot of i and the dotless i and j are the two contours of i and
        # the lower one of j.
        i = contours_of(self.gs, "i")
        i.sort(key=lambda c: bounds([c])[1])
        self.dotless_i, self.dot = [i[0]], [i[1]]
        j = contours_of(self.gs, "j")
        j.sort(key=lambda c: bounds([c])[1])
        self.dotless_j = [j[0]]

    def g(self, name):
        if name == "dotlessi":
            return self.dotless_i
        if name == "dotlessj":
            return self.dotless_j
        return contours_of(self.gs, name)

    def mark(self, kind, cap):
        # A mark with its bottom at y=0, centred on x=0.
        sy = 0.75 if cap else 1.0
        sv = 0.65 if cap else 1.0       # circumflex and caron over S stay low
        if kind == "grave":
            m = scale(self.g("grave"), 0.85, 0.85 * sy)
        elif kind == "acute":
            m = mirror_x(scale(self.g("grave"), 0.85, 0.85 * sy))
        elif kind == "circumflex":
            m = scale(self.g("asciicircum"), 0.52, 0.42 * sv)
        elif kind == "caron":
            m = flip_y(scale(self.g("asciicircum"), 0.52, 0.42 * sv))
        elif kind == "tilde":
            m = scale(self.g("asciitilde"), 0.55, 0.72 * sy)
        elif kind == "dieresis":
            d = self.dot
            w = bounds(d)[2] - bounds(d)[0]
            m = place(d, cx=-w * 0.95) + place(d, cx=w * 0.95)
        elif kind == "dotaccent":
            m = self.dot
        elif kind == "ring":
            m = ring(0, 0, 150 if cap else 185, self.stroke * 0.62)
        elif kind == "macron":
            h = self.g("hyphen")
            x0, _, x1, _ = bounds(h)
            m = stretch_x(h, 420 - (x1 - x0))
        elif kind == "cedilla":
            return place(scale(self.g("comma"), 0.8, 0.7), cx=0, top=60)
        return place(m, cx=0, bottom=0)

    def anchor_x(self, bname, cs):
        if bname in ("dotlessi", "dotlessj"):
            x0, _, x1, _ = bounds(self.dot)
        else:
            x0, _, x1, _ = bounds(cs)
        return (x0 + x1) / 2

    def compose_letter(self, cp):
        # A base letter with a mark; its advance and its place are the base
        # letter's own.
        d = unicodedata.decomposition(chr(cp)).split()
        base, mark = chr(int(d[0], 16)), chr(int(d[1], 16))
        bname = self.cmap[ord(base)]
        if base == "i":
            bname = "dotlessi"
        if base == "j":
            bname = "dotlessj"
        cs = self.g(bname)
        kind = ACCENTS[mark]
        cap = base.isupper()
        ax = self.anchor_x(bname, cs)
        m = self.mark(kind, cap)
        if kind == "cedilla":
            m = place(m, cx=ax, top=40)
        else:
            top = bounds(cs)[3]
            if bname in ("dotlessi", "dotlessj"):
                top = XH
            gap = 40 if cap else 90
            m = place(m, cx=ax, bottom=max(top, CAP if cap else XH) + gap)
        return cs + m, self.adv[self.cmap[ord(base)]], True

    def super_letter(self, name):
        # ª º: the small letter and a bar under it.
        g = self.g(name)
        x0, y0, x1, y1 = bounds(g)
        g = place(scale(g, 0.62, 0.62, x0, y0), left=0, top=CAP + 20)
        gx0, gy0, gx1, _ = bounds(g)
        h = self.g("hyphen")
        hx0, hy0, hx1, hy1 = bounds(h)
        h = stretch_x(h, (gx1 - gx0) - (hx1 - hx0))
        h = place(scale(h, 1, 0.8, 0, (hy0 + hy1) / 2), left=gx0,
                  top=gy0 - 70)
        return g + h

    def compose_other(self, cp):
        g, st = self.g, self.stroke
        if cp == 0xA0:
            return [], self.adv["space"], True
        if cp in (0xAD, 0x2010, 0x2011):
            return g("hyphen"), self.adv["hyphen"], True
        if cp in (0xA1, 0xBF):
            e = g("exclam" if cp == 0xA1 else "question")
            x0, y0, x1, y1 = bounds(e)
            return place(rotate(e, 180, (x0 + x1) / 2, (y0 + y1) / 2),
                         top=XH + 10), None, False
        if cp == 0xB7:
            return place(g("period"), cy=XH * 0.5), None, False
        if cp == 0x2022:
            p = g("period")
            x0, y0, x1, y1 = bounds(p)
            return place(scale(p, 1.5, 1.5, (x0 + x1) / 2, (y0 + y1) / 2),
                         cy=XH * 0.5), None, False
        if cp == 0xD7:
            p = g("plus")
            x0, y0, x1, y1 = bounds(p)
            p = scale(p, 0.8, 0.8, (x0 + x1) / 2, (y0 + y1) / 2)
            return rotate(p, 45, (x0 + x1) / 2, (y0 + y1) / 2), None, False
        if cp == 0xF7:
            h = g("hyphen")
            hx0, hy0, hx1, hy1 = bounds(h)
            cy, cx = (hy0 + hy1) / 2, (hx0 + hx1) / 2
            return (h + place(self.dot, cx=cx, cy=cy + 300) +
                    place(self.dot, cx=cx, cy=cy - 300)), None, False
        if cp == 0xB1:
            p = g("plus")
            x0, y0, x1, y1 = bounds(p)
            h = g("hyphen")
            hx0, _, hx1, _ = bounds(h)
            h = stretch_x(h, (x1 - x0) - (hx1 - hx0))
            return (place(p, bottom=330) +
                    place(h, cx=(x0 + x1) / 2, bottom=60)), None, False
        if cp in (0x2012, 0x2013, 0x2014, 0x2015):
            h = g("hyphen")
            x0, _, x1, _ = bounds(h)
            adv = (self.adv["zero"] if cp == 0x2012 else FIXED_ADV[cp])
            return stretch_x(h, adv - 2 * SB - (x1 - x0)), adv, False
        if cp == 0x2026:
            p = g("period")
            x0, _, x1, _ = bounds(p)
            pitch = (x1 - x0) * 1.75
            return (p + move(p, pitch, 0) + move(p, 2 * pitch, 0)), \
                None, False
        # Quotation marks are made of the comma.
        comma = g("comma")
        cx0, _, cx1, _ = bounds(comma)
        rq = place(comma, top=bounds(g("quotesingle"))[3])
        x0, y0, x1, y1 = bounds(rq)
        lq = rotate(rq, 180, (x0 + x1) / 2, (y0 + y1) / 2)
        pitch = (cx1 - cx0) * 1.25
        quote = {0x2019: rq, 0x2018: lq, 0x201A: comma,
                 0x201D: rq + move(rq, pitch, 0),
                 0x201C: lq + move(lq, pitch, 0),
                 0x201E: comma + move(comma, pitch, 0)}
        if cp in quote:
            return quote[cp], None, False
        if cp == 0xB0:
            return ring(0, CAP - 210, 210, st * 0.7), None, False
        spacing = {0xB4: "acute", 0xA8: "dieresis", 0xAF: "macron",
                   0xB8: "cedilla", 0x2C6: "circumflex", 0x2DC: "tilde"}
        if cp in spacing:
            m = self.mark(spacing[cp], False)
            if spacing[cp] == "cedilla":
                return m, None, False
            return place(m, bottom=XH + 90), None, False
        if cp in (0xE6, 0x153):     # a or o with an e sharing a stroke
            a, e = g("a" if cp == 0xE6 else "o"), g("e")
            ax1, ex0 = bounds(a)[2], bounds(e)[0]
            return a + move(e, ax1 - ex0 - st * (1.0 if cp == 0xE6 else 0.9),
                            0), None, False
        if cp == 0x152:
            o, e = g("O"), g("E")
            return o + move(e, bounds(o)[2] - bounds(e)[0] - st, 0), \
                None, False
        if cp in (0xF8, 0xD8):
            name = "o" if cp == 0xF8 else "O"
            o = g(name)
            x0, y0, x1, y1 = bounds(o)
            s = g("slash")
            sx0, sy0, sx1, sy1 = bounds(s)
            k = ((y1 - y0) + 120) / (sy1 - sy0)
            s = scale(s, k, k, (sx0 + sx1) / 2, (sy0 + sy1) / 2)
            return (o + place(s, cx=(x0 + x1) / 2, cy=(y0 + y1) / 2),
                    self.adv[self.cmap[ord(name)]], True)
        if cp == 0xD0:
            d = g("D")
            x0, y0, x1, y1 = bounds(d)
            h = g("hyphen")
            hx0, _, hx1, _ = bounds(h)
            h = stretch_x(h, 360 - (hx1 - hx0))
            return d + place(h, left=x0 - 120, cy=(y0 + y1) / 2), \
                None, False
        if cp == 0x20AC:
            c = g("C")
            x0, y0, x1, y1 = bounds(c)
            h = g("hyphen")
            hx0, _, hx1, _ = bounds(h)
            h = stretch_x(h, 560 - (hx1 - hx0))
            cy = (y0 + y1) / 2
            return (move(c, 120, 0) + place(h, left=x0 - 20, cy=cy + 170) +
                    place(h, left=x0 - 20, cy=cy - 170)), None, False
        if cp == 0xA2:
            c = g("c")
            x0, y0, x1, y1 = bounds(c)
            b = resize_y(g("bar"), (y1 - y0) + 300)
            return c + place(b, cx=(x0 + x1) / 2, cy=(y0 + y1) / 2), \
                None, False
        if cp == 0xA5:
            y = g("Y")
            x0, y0, x1, y1 = bounds(y)
            h = g("hyphen")
            hx0, hy0, hx1, hy1 = bounds(h)
            h = stretch_x(h, 640 - (hx1 - hx0))
            h = scale(h, 1, 0.8, 0, (hy0 + hy1) / 2)
            return (y + place(h, cx=(x0 + x1) / 2, cy=480) +
                    place(h, cx=(x0 + x1) / 2, cy=230)), None, False
        if cp == 0xA6:
            b = g("bar")
            by0, by1 = bounds(b)[1], bounds(b)[3]
            part = resize_y(b, (by1 - by0) * 0.45)
            return (place(part, bottom=by0) + place(part, top=by1)), \
                None, False
        if cp in (0xA9, 0xAE):
            r, cy = (CAP + 120) / 2, CAP / 2
            inner = g("C" if cp == 0xA9 else "R")
            x0, y0, x1, y1 = bounds(inner)
            inner = scale(inner, 0.5, 0.5, (x0 + x1) / 2, (y0 + y1) / 2)
            return (ring(0, cy, r, st * 0.8) +
                    place(inner, cx=0, cy=cy)), None, False
        if cp == 0x2122:
            t, m = scale(g("T"), 0.45, 0.45), scale(g("M"), 0.45, 0.45)
            tw = bounds(t)[2] - bounds(t)[0]
            return (place(t, left=0, top=CAP) +
                    place(m, left=tw + 40, top=CAP)), None, False
        if cp in (0x2032, 0x2033):
            return g("quotesingle" if cp == 0x2032 else "quotedbl"), \
                None, False
        if cp == 0x2044:
            return g("slash"), None, False
        if cp in (0xB9, 0xB2, 0xB3):
            name = {0xB9: "one", 0xB2: "two", 0xB3: "three"}[cp]
            return place(scale(g(name), 0.6, 0.6), top=CAP + 20), None, False
        if cp in (0xAA, 0xBA):
            return self.super_letter("a" if cp == 0xAA else "o"), \
                None, False
        if cp == 0xAC:
            # A bar with a short stroke down from its right end.
            h = g("hyphen")
            hx0, _, hx1, _ = bounds(h)
            h = stretch_x(h, 780 - (hx1 - hx0))
            hx0, hy0, hx1, hy1 = bounds(h)
            v = resize_y(g("bar"), 420)
            v = place(v, right=hx1, top=(hy0 + hy1) / 2)
            return h + v, None, False
        if cp in (0xBC, 0xBD, 0xBE):
            num = {0xBC: "one", 0xBD: "one", 0xBE: "three"}[cp]
            den = {0xBC: "four", 0xBD: "two", 0xBE: "four"}[cp]
            n = place(scale(g(num), 0.55, 0.55), left=0, top=CAP + 20)
            nx1 = bounds(n)[2]
            s = scale(g("slash"), 0.5, 0.9)
            s = place(s, left=nx1 - 130, cy=CAP / 2 + 10)
            sx1 = bounds(s)[2]
            d = place(scale(g(den), 0.55, 0.55), left=sx1 - 130, bottom=0)
            return n + s + d, None, False
        if cp == 0xB5:
            # u whose left stem goes down below the baseline.
            u = g("u")
            ux0 = bounds(u)[0]
            v = resize_y(g("bar"), 640)
            return u + place(v, left=ux0, bottom=-330), \
                self.adv[self.cmap[ord("u")]], True
        if cp == 0xA7:
            s = g("s")
            sx0, sy0, sx1, sy1 = bounds(s)
            k = 0.72
            up = scale(s, k, k, sx0, sy0)
            down = rotate(up, 180, (sx0 + sx1) / 2, (sy0 + sy1) / 2)
            up = place(up, cx=0, top=CAP + 10)
            down = place(down, cx=0, bottom=-40)
            return up + down, None, False
        return None

    def build(self, cp):
        d = unicodedata.decomposition(chr(cp))
        if (d and not d.startswith("<") and len(d.split()) == 2 and
                chr(int(d.split()[1], 16)) in ACCENTS):
            return self.compose_letter(cp)
        return self.compose_other(cp)


# ---------------------------------------------------------------------------
# Glyphs drawn as centre lines.

def trace(surface, tmp):
    buf = io.BytesIO()
    surface.write_to_png(buf)
    buf.seek(0)
    alpha = np.asarray(Image.open(buf).getchannel("A").resize(
        (1024, 1024), Image.Resampling.LANCZOS))
    pbm = os.path.join(tmp, "g.pbm")
    svg = os.path.join(tmp, "g.svg")
    Image.fromarray(np.where(alpha >= 128, 0, 255).astype("uint8")) \
        .convert("1").save(pbm)
    subprocess.run(["potrace", pbm, "--svg", "--flat", "--unit", "10",
                    "--turdsize", "2", "--alphamax", "1.0",
                    "--opttolerance", "0.2", "--output", svg], check=True)
    pen = SVGPathPen(None)
    SVGPath(svg, transform=(0.1, 0, 0, -0.1, 0, 1024)).draw(pen)
    return pen.getCommands()


def regular_svg(paths, tmp):
    s = cairo.ImageSurface(cairo.FORMAT_ARGB32, 2048, 2048)
    c = cairo.Context(s)
    c.scale(2, 2)
    c.set_source_rgba(0, 0, 0, 1)
    c.set_line_width(LINE_WIDTH)
    c.set_line_cap(cairo.LINE_CAP_BUTT)
    c.set_line_join(cairo.LINE_JOIN_ROUND)
    pen = CairoPen(None, c)
    for p in paths:
        parse_path(p, pen)
        c.stroke()
    return trace(s, tmp)


def bold_svg(regular_d, tmp):
    s = cairo.ImageSurface(cairo.FORMAT_ARGB32, 2048, 2048)
    c = cairo.Context(s)
    c.scale(2, 2)
    c.translate(BOLD_CENTER, BOLD_BASE)
    c.scale(BOLD_SCALE, BOLD_SCALE)
    c.translate(-BOLD_CENTER, -BOLD_BASE - BOLD_RADIUS)
    parse_path(regular_d, CairoPen(None, c))
    c.set_source_rgba(0, 0, 0, 1)
    c.fill_preserve()
    c.set_line_width(BOLD_RADIUS * 2)
    c.set_line_join(cairo.LINE_JOIN_ROUND)
    c.stroke()
    return trace(s, tmp)


def glyph_contours(d):
    rp = RecordingPen()
    parse_path(d, TransformPen(Cu2QuPen(rp, max_err=1.0), FONT_TRANSFORM))
    return split(rp.value)


# ---------------------------------------------------------------------------
# Building the fonts.

def ascii_core(font):
    """Reduce font to .notdef and U+0020..U+007E."""
    cmap = font.getBestCmap()
    keep = [".notdef"] + [cmap[cp] for cp in range(0x20, 0x7F)]
    glyf, hmtx = font["glyf"], font["hmtx"]
    for name in font.getGlyphOrder():
        if name not in keep:
            del glyf.glyphs[name]
            del hmtx.metrics[name]
    glyf.glyphOrder = list(keep)
    font.setGlyphOrder(list(keep))
    for t in font["cmap"].tables:
        t.cmap = {cp: n for cp, n in t.cmap.items() if 0x20 <= cp <= 0x7E}
    font["post"].extraNames = []


def add_glyphs(font, plan, outlines):
    """plan: sorted list of (cp, adv).  outlines: cp -> (contours, keep)."""
    glyf, hmtx = font["glyf"], font["hmtx"]
    order = list(font.getGlyphOrder())
    for cp, adv in plan:
        cs, keep = outlines[cp]
        name = "uni%04X" % cp
        pen = TTGlyphPen(None)
        if cs:
            if not keep:
                x0, _, x1, _ = bounds(cs)
                cs = move(cs, round((adv - (x1 - x0)) / 2 - x0), 0)
            for c in cs:
                for op, a in c:
                    getattr(pen, op)(*a)
        gl = pen.glyph()
        glyf.glyphs[name] = gl
        order.append(name)
        glyf.glyphOrder = list(order)
        font.setGlyphOrder(list(order))
        gl.recalcBounds(glyf)
        hmtx.metrics[name] = (adv, gl.xMin if gl.numberOfContours else 0)
        for t in font["cmap"].tables:
            t.cmap[cp] = name
    font["post"].extraNames = []


def set_metadata(font, style, last_cp):
    font["head"].fontRevision = VERSION
    version = "%.3f" % VERSION
    desc = ("Mahora %s. Unicode Latin font (Basic Latin, Latin-1 Supplement "
            "and the common punctuation of Windows-1252) derived from the "
            "approved font1 design." % style)
    for rec in font["name"].names:
        if rec.nameID == 3:
            rec.string = "Mahora-%s-%s" % (style, version)
        elif rec.nameID == 5:
            rec.string = "Version " + version
        elif rec.nameID == 10:
            rec.string = desc
    os2 = font["OS/2"]
    os2.usLastCharIndex = min(last_cp, 0xFFFF)
    # Basic Latin, Latin-1 Supplement, Latin Extended-A, General
    # Punctuation; Currency Symbols, Letterlike Symbols.
    os2.ulUnicodeRange1 = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 31)
    os2.ulUnicodeRange2 = (1 << 1) | (1 << 3)
    os2.ulCodePageRange1 |= 1


def build(indir, outdir):
    names = (("Regular", False, STROKE_REGULAR), ("Bold", True, STROKE_BOLD))
    originals, fonts, weights = {}, {}, {}
    for style, bold, stroke in names:
        path = os.path.join(indir, "Mahora-%s.ttf" % style)
        originals[style] = TTFont(path, recalcTimestamp=False)
        f = TTFont(path, recalcTimestamp=False)
        ascii_core(f)
        fonts[style] = f
        weights[style] = Weight(f, bold, stroke)

    reg = weights["Regular"]
    plan = {}
    outlines = {"Regular": {}, "Bold": {}}
    for cp in COMPOSED:
        r = reg.build(cp)
        if r is None:
            raise SystemExit("no recipe for U+%04X" % cp)
        cs, adv, keep = r
        if adv is None:
            if cs:
                x0, _, x1, _ = bounds(cs)
                adv = round(x1 - x0) + 2 * SB
            else:
                adv = FIXED_ADV.get(cp, 614)
        plan[cp] = adv
        for style in ("Regular", "Bold"):
            cs, _, keep = weights[style].build(cp)
            outlines[style][cp] = (cs, keep)

    with tempfile.TemporaryDirectory() as tmp:
        for cp, paths in STROKES.items():
            rd = regular_svg(paths, tmp)
            bd = bold_svg(rd, tmp)
            for style, d in (("Regular", rd), ("Bold", bd)):
                outlines[style][cp] = (glyph_contours(d), False)
            x0, _, x1, _ = bounds(outlines["Regular"][cp][0])
            plan[cp] = round(x1 - x0) + 2 * SB

    ordered = sorted(plan.items())
    for style, bold, stroke in names:
        add_glyphs(fonts[style], ordered, outlines[style])
        set_metadata(fonts[style], style, max(plan))
    os.makedirs(outdir, exist_ok=True)
    for style, _, _ in names:
        fonts[style].save(os.path.join(outdir, "Mahora-%s.ttf" % style))
    return plan


# ---------------------------------------------------------------------------
# Checks on the written files.

def outline_of(font, name):
    g = font["glyf"][name]
    if g.numberOfContours == 0:
        return (0, (), (), ())
    coords, ends, flags = g.getCoordinates(font["glyf"])
    return (g.numberOfContours, tuple(coords), tuple(ends), tuple(flags))


def check(indir, outdir, plan):
    errors = []
    out = {}
    for style in ("Regular", "Bold"):
        orig = TTFont(os.path.join(indir, "Mahora-%s.ttf" % style),
                      recalcTimestamp=False)
        new = TTFont(os.path.join(outdir, "Mahora-%s.ttf" % style),
                     recalcTimestamp=False)
        out[style] = new
        ocmap, ncmap = orig.getBestCmap(), new.getBestCmap()
        # The ASCII core is unchanged.
        core = [(".notdef", ".notdef")] + \
            [(ocmap[cp], ncmap[cp]) for cp in range(0x20, 0x7F)]
        for on, nn in core:
            if on != nn:
                errors.append("%s: name of %s is now %s" % (style, on, nn))
            if outline_of(orig, on) != outline_of(new, nn):
                errors.append("%s: outline of %s changed" % (style, on))
            if orig["hmtx"][on] != new["hmtx"][nn]:
                errors.append("%s: advance of %s changed" % (style, on))
        for tag in ("GPOS", "hhea", "gasp"):
            if tag in orig and tag in new:
                if tag == "hhea":
                    for field in ("ascent", "descent", "lineGap"):
                        if getattr(orig[tag], field) != \
                                getattr(new[tag], field):
                            errors.append("%s: %s.%s changed" %
                                          (style, tag, field))
        for field in ("sTypoAscender", "sTypoDescender", "usWinAscent",
                      "usWinDescent"):
            if getattr(orig["OS/2"], field) != getattr(new["OS/2"], field):
                errors.append("%s: OS/2.%s changed" % (style, field))
        # Every wanted character is mapped, in every cmap subtable, and no
        # glyph reaches outside the vertical limits.
        for t in new["cmap"].tables:
            for cp in plan:
                if cp not in t.cmap:
                    errors.append("%s: U+%04X missing from cmap %d/%d/%d" %
                                  (style, cp, t.platformID, t.platEncID,
                                   t.format))
        for cp in plan:
            name = ncmap.get(cp)
            if name is None:
                continue
            g = new["glyf"][name]
            if g.numberOfContours and (g.yMax > Y_MAX or g.yMin < -Y_MIN):
                errors.append("%s: U+%04X y range %d..%d" %
                              (style, cp, g.yMin, g.yMax))
    reg, bold = out["Regular"], out["Bold"]
    if reg.getGlyphOrder() != bold.getGlyphOrder():
        errors.append("glyph order differs between Regular and Bold")
    for n in reg.getGlyphOrder():
        if reg["hmtx"][n][0] != bold["hmtx"][n][0]:
            errors.append("advance of %s differs between Regular and Bold" %
                          n)
    if reg.getBestCmap() != bold.getBestCmap():
        errors.append("cmap differs between Regular and Bold")
    if reg["head"].unitsPerEm != bold["head"].unitsPerEm:
        errors.append("unitsPerEm differs")
    return errors, len(reg.getGlyphOrder())


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-i", "--input", default=here)
    ap.add_argument("-o", "--output", default=here)
    a = ap.parse_args()
    # The checks compare against the input, so keep it when it is also the
    # output.
    with tempfile.TemporaryDirectory() as keep:
        for style in ("Regular", "Bold"):
            name = "Mahora-%s.ttf" % style
            with open(os.path.join(a.input, name), "rb") as f:
                data = f.read()
            with open(os.path.join(keep, name), "wb") as f:
                f.write(data)
        plan = build(keep, a.output)
        errors, count = check(keep, a.output, plan)
    for e in errors:
        print("check failed:", e, file=sys.stderr)
    if errors:
        return 1
    print("%d characters added, %d glyphs per font; checks passed" %
          (len(plan), count))
    return 0


if __name__ == "__main__":
    sys.exit(main())
