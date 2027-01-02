#!/usr/bin/python3
# Makes the moving pictures of the animation tests: browser-image-anim-frames.py OUT_DIR
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import struct
import sys
import zlib
from PIL import Image

out = sys.argv[1]


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def rows(width, height, rgba):
    return zlib.compress((b"\0" + bytes(rgba) * width) * height)


def apng(name, frames, plays, default=None, width=64, height=64):
    """frames: (x, y, w, h, rgba, delay_num, delay_den, dispose, blend)"""
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    data += chunk(b"acTL", struct.pack(">II", len(frames), plays))
    number = 0
    if default is not None:
        data += chunk(b"IDAT", rows(width, height, default))
    for index, (x, y, w, h, rgba, num, den, dispose, blend) in enumerate(frames):
        data += chunk(b"fcTL", struct.pack(">IIIIIHHBB", number, w, h, x, y, num, den, dispose, blend))
        number += 1
        if index == 0 and default is None:
            data += chunk(b"IDAT", rows(w, h, rgba))
        else:
            data += chunk(b"fdAT", struct.pack(">I", number) + rows(w, h, rgba))
            number += 1
    open("%s/%s" % (out, name), "wb").write(data + chunk(b"IEND", b""))


def palette_apng(name, palette, alphas, frames, width=64, height=64):
    """An APNG of colour type 3 (a PLTE and a tRNS), played for ever; frames: (x, y, w, h, index, blend), each shown 200 ms and kept, the first one the IDAT"""
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
    data += chunk(b"PLTE", b"".join(bytes(c) for c in palette)) + chunk(b"tRNS", bytes(alphas))
    data += chunk(b"acTL", struct.pack(">II", len(frames), 0))
    number = 0
    for order, (x, y, w, h, index, blend) in enumerate(frames):
        data += chunk(b"fcTL", struct.pack(">IIIIIHHBB", number, w, h, x, y, 1, 5, 0, blend))
        number += 1
        packed = zlib.compress((b"\0" + bytes([index]) * w) * h)
        if order == 0:
            data += chunk(b"IDAT", packed)
        else:
            data += chunk(b"fdAT", struct.pack(">I", number) + packed)
            number += 1
    open("%s/%s" % (out, name), "wb").write(data + chunk(b"IEND", b""))


def lzw(indexes):
    """Codes of 9 bits after a clear code every 250 pixels: no table to keep."""
    bits = 0
    count = 0
    packed = bytearray()
    for at, value in enumerate(indexes):
        codes = [value]
        if at % 250 == 0:
            codes = [256, value]
        for code in codes:
            bits |= code << count
            count += 9
            while count >= 8:
                packed.append(bits & 255)
                bits >>= 8
                count -= 8
    bits |= 257 << count
    count += 9
    while count > 0:
        packed.append(bits & 255)
        bits >>= 8
        count -= 8
    blocks = b""
    for at in range(0, len(packed), 255):
        part = packed[at:at + 255]
        blocks += bytes([len(part)]) + bytes(part)
    return b"\x08" + blocks + b"\0"


def gif(name, frames, loops, width=64, height=64):
    """frames: (x, y, w, h, index, delay, dispose, transparent or None); the index 0 red, 1 green, 2 blue, 3 white; 'half' is the transparent index on the left half, index on the right"""
    palette = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)] + [(0, 0, 0)] * 252
    data = b"GIF89a" + struct.pack("<HHBBB", width, height, 0xf7, 0, 0) + b"".join(bytes(c) for c in palette)
    if loops is not None:
        data += b"\x21\xff\x0bNETSCAPE2.0\x03\x01" + struct.pack("<H", loops) + b"\0"
    for x, y, w, h, index, delay, dispose, transparent in frames:
        flags = (dispose << 2) | (1 if transparent is not None else 0)
        data += b"\x21\xf9\x04" + struct.pack("<BHB", flags, delay, transparent or 0) + b"\0"
        data += b"\x2c" + struct.pack("<HHHHB", x, y, w, h, 0)
        row = [index] * w
        if transparent is not None:
            row = [transparent] * (w // 2) + [index] * (w - w // 2)
        data += lzw(row * h)
    open("%s/%s" % (out, name), "wb").write(data + b"\x3b")


R, G, B, W = (255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255), (255, 255, 255, 255)
# Every way a frame is disposed of, and the transparent index.
gif("dispose.gif", [(0, 0, 64, 64, 0, 20, 1, None), (0, 0, 32, 32, 1, 20, 2, None), (32, 32, 32, 32, 2, 20, 3, None),
                    (32, 0, 32, 32, 3, 20, 1, 0), (16, 16, 32, 32, 1, 20, 0, None)], 0)
# A frame over the whole canvas that puts the picture before it back.
gif("restore-full.gif", [(0, 0, 64, 64, 0, 20, 1, None), (0, 0, 64, 64, 1, 20, 3, None), (0, 0, 32, 32, 2, 20, 1, None)], 0)
gif("first-previous.gif", [(0, 0, 32, 32, 1, 20, 3, None), (32, 0, 32, 32, 2, 20, 1, None)], 0)
gif("loop-none.gif", [(0, 0, 64, 64, 0, 20, 1, None), (0, 0, 64, 64, 1, 20, 1, None)], None)
gif("loop-2.gif", [(0, 0, 64, 64, 0, 20, 1, None), (0, 0, 64, 64, 1, 20, 1, None)], 2)
gif("fast.gif", [(0, 0, 64, 64, n % 4, d, 1, None) for n, d in enumerate([0, 1, 2, 3])], 0)
gif("one.gif", [(0, 0, 64, 64, 1, 20, 1, None)], 0)
gif("red-green.gif", [(0, 0, 64, 64, 0, 30, 1, None), (0, 0, 64, 64, 1, 30, 1, None)], 0)
gif("large.gif", [(0, 0, 600, 600, n % 3, 10, 1, None) for n in range(3)], 0, 600, 600)
# Small and fast, for the GPU's atlas.
gif("tiny-fast.gif", [(0, 0, 120, 120, n, 2, 1, None) for n in range(3)], 0, 120, 120)
half = (0, 0, 255, 128)
apng("dispose.png", [(0, 0, 64, 64, R, 1, 5, 0, 0), (0, 0, 32, 32, G, 1, 5, 1, 0), (32, 32, 32, 32, half, 1, 5, 2, 1),
                     (32, 0, 32, 32, half, 1, 5, 0, 0), (16, 16, 32, 32, half, 1, 5, 0, 1)], 0)
apng("default.png", [(0, 0, 64, 64, G, 1, 5, 0, 0), (0, 0, 64, 64, B, 1, 0, 0, 0)], 2, default=R)
apng("first-previous.png", [(0, 0, 64, 64, R, 1, 5, 2, 0), (0, 0, 32, 32, G, 0, 100, 0, 1)], 1)
# A partly transparent frame blended over a partly transparent canvas.
apng("over.png", [(0, 0, 64, 64, (255, 0, 0, 128), 1, 5, 0, 0), (0, 0, 64, 64, half, 1, 5, 0, 1)], 0)
# A palette, whose half-transparent blue replaces the red under it.
palette_apng("palette.png", [(255, 0, 0), (0, 255, 0), (0, 0, 255)], [255, 255, 128], [(0, 0, 64, 64, 0, 0), (0, 0, 32, 32, 2, 0)])
frames = [Image.new("RGBA", (64, 64), c) for c in (R, G, (0, 0, 255, 128))]
frames[0].save("%s/move.webp" % out, save_all=True, append_images=frames[1:], duration=[200, 200, 300], loop=3, lossless=True)
frames[0].save("%s/lossy.webp" % out, save_all=True, append_images=frames[1:], duration=[200, 5, 300], loop=0, quality=80)
# A part of a frame that is cut short, and a file whose second frame is damaged.
whole = open(out + "/dispose.gif", "rb").read()
open(out + "/cut.gif", "wb").write(whole[:len(whole) - 40])
whole = open(out + "/dispose.png", "rb").read()
open(out + "/cut.png", "wb").write(whole[:len(whole) - 40])
