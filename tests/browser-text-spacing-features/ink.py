# Prints where the ink of the page ink.html is along each of its lines, in runs of dark pixels: python3 ink.py PICTURE.ppm
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import sys


def runs(dark):
    out = []
    start = None
    for at, one in enumerate(dark + [False]):
        if one and start is None:
            start = at
        if not one and start is not None:
            out.append("%d-%d" % (start, at))
            start = None
    return " ".join(out)


data = open(sys.argv[1], "rb").read()
magic, width, height, most, pixels = data.split(None, 4)
width, height = int(width), int(height)
pixels = data[-width * height * 3:]


def dark(x, y):
    return pixels[(y * width + x) * 3] < 128


for line in range(4):
    print("TT across", line, runs([any(dark(x, y) for y in range(line * 60, line * 60 + 60)) for x in range(400)]))
for line in range(6):
    left = 400 + line * 60
    print("TT down", line, runs([any(dark(x, y) for x in range(left, left + 60)) for y in range(600)]))
