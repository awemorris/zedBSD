#!/usr/bin/python3
# Writes the fonts of the colour layer tests: square glyphs, COLR version 0 and CPAL.
#   mkfont.py DIRECTORY
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import struct
import sys

EM = 1000
INK = 0xFFFF


def box(x0, y0, x1, y1):
    """The glyf record of one rectangle."""
    points = [(x0, y0), (x0, y1), (x1, y1), (x1, y0)]
    data = struct.pack('>hhhhh', 1, x0, y0, x1, y1) + struct.pack('>HH', 3, 0) + bytes([1, 1, 1, 1])
    for axis in (0, 1):
        last = 0
        for point in points:
            data += struct.pack('>h', point[axis] - last)
            last = point[axis]
    return data + b'\0' * (-len(data) % 4)


def names(family):
    records = b''
    text = b''
    values = [(1, family), (2, 'Regular'), (3, family + ' 1'), (4, family), (5, 'Version 1.0'), (6, family)]
    for number, value in values:
        data = value.encode('utf-16-be')
        records += struct.pack('>HHHHHH', 3, 1, 0x409, number, len(data), len(text))
        text += data
    return struct.pack('>HHH', 0, len(values), 6 + len(records)) + records + text


# The glyphs: 0 none, 1 A, 2 B, 3 C, 4 D, then the layers 5 whole, 6 inner, 7 left half, 8 right half, 9 one past the base.
GLYPHS = [None, (0, 0, 1000, 800), (0, 0, 1000, 800), (0, 0, 1000, 800), (0, 0, 500, 800),
          (0, 0, 1000, 800), (250, 200, 750, 600), (0, 0, 500, 800), (500, 0, 1000, 800), (-250, -200, 750, 800)]
WIDTHS = [1000, 1000, 1000, 1000, 1000] + [0] * 5
# A: the inner square on the whole one; B: the left half in the text's colour, the right half in entry 0; C: no layers; D: a layer past its base.
LAYERS = {1: [(5, 0), (6, 1)], 2: [(7, INK), (8, 0)], 4: [(9, 2)]}
# red green, blue; each 0xRRGGBBAA
PALETTES = [[0xff0000ff, 0x00ff00ff, 0x0000ff80], [0xffff00ff, 0x0000ffff, 0x00ffffff], [0x000080ff, 0xffffffff, 0xff00ffff]]


def colr(layers):
    base = b''
    all_layers = b''
    first = 0
    for glyph in sorted(layers):
        base += struct.pack('>HHH', glyph, first, len(layers[glyph]))
        for layer in layers[glyph]:
            all_layers += struct.pack('>HH', *layer)
            first += 1
    return struct.pack('>HHIIH', 0, len(layers), 14, 14 + len(base), first) + base + all_layers


def cpal(palettes, types):
    entries = len(palettes[0])
    head = 12 + 2 * len(palettes) + (12 if types else 0)
    colors = b''
    for palette in palettes:
        for value in palette:
            colors += bytes([value >> 8 & 255, value >> 16 & 255, value >> 24 & 255, value & 255])
    out = struct.pack('>HHHHI', 1 if types else 0, entries, len(palettes), entries * len(palettes), head)
    for index in range(len(palettes)):
        out += struct.pack('>H', index * entries)
    if types:
        out += struct.pack('>III', head + len(colors), 0, 0)
    out += colors
    for value in types or []:
        out += struct.pack('>I', value)
    return out


def font(family, colr_table, cpal_table):
    glyf = b''
    loca = b''
    for glyph in GLYPHS:
        loca += struct.pack('>I', len(glyf))
        if glyph:
            glyf += box(*glyph)
    loca += struct.pack('>I', len(glyf))
    hmtx = b''.join(struct.pack('>Hh', width, glyph[0] if glyph else 0) for width, glyph in zip(WIDTHS, GLYPHS))
    ends = struct.pack('>HH', 0x44, 0xFFFF)
    starts = struct.pack('>HH', 0x41, 0xFFFF)
    cmap4 = struct.pack('>HHHHHHH', 4, 32, 0, 4, 4, 1, 0) + ends + b'\0\0' + starts + struct.pack('>HH', (1 - 0x41) & 0xFFFF, 1) + b'\0' * 4
    count = len(GLYPHS)
    tables = {
        'OS/2': struct.pack('>HhHHHhhhhhhhhhhh10s4I4sHHHhhhHHIIhhHHH', 4, 1000, 400, 5, 0, 650, 700, 0, 140, 650, 700, 0, 480, 50, 250, 0,
                            b'\0' * 10, 1, 0, 0, 0, b'TEST', 0x40, 0x41, 0x44, 800, -200, 0, 800, 200, 1, 0, 500, 800, 0, 32, 1),
        'cmap': struct.pack('>HHHHI', 0, 1, 3, 1, 12) + cmap4,
        'glyf': glyf,
        'head': struct.pack('>IIIIHHQQhhhhHHhhh', 0x10000, 0x10000, 0, 0x5F0F3CF5, 3, EM, 0, 0, -250, -200, 1000, 800, 0, 8, 2, 1, 0),
        'hhea': struct.pack('>IhhhHhhhhhhhhhhhH', 0x10000, 800, -200, 0, 1000, -250, 0, 1000, 1, 0, 0, 0, 0, 0, 0, 0, count),
        'hmtx': hmtx,
        'loca': loca,
        'maxp': struct.pack('>IHHHHHHHHHHHHHH', 0x10000, count, 4, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0),
        'name': names(family),
        'post': struct.pack('>IIhhIIIII', 0x30000, 0, 0, 0, 0, 0, 0, 0, 0),
    }
    if colr_table:
        tables['COLR'] = colr_table
    if cpal_table:
        tables['CPAL'] = cpal_table
    at = 12 + 16 * len(tables)
    head = struct.pack('>IHHHH', 0x10000, len(tables), 128, 3, 16 * len(tables) - 128)
    body = b''
    for tag in sorted(tables):
        data = tables[tag]
        padded = data + b'\0' * (-len(data) % 4)
        total = sum(struct.unpack('>%dI' % (len(padded) // 4), padded)) & 0xFFFFFFFF
        head += struct.pack('>4sIII', tag.encode(), total, at + len(body), len(data))
        body += padded
    return head + body


directory = sys.argv[1]
good = colr(LAYERS)
colors = cpal(PALETTES, [0, 1, 2])
fonts = {
    # Three palettes: the normal one, one for a light background, one for a dark one.
    'layers': (good, colors),
    # The same without the types of the palettes (version 0).
    'plain': (good, cpal(PALETTES, None)),
    # Broken tables: no CPAL, more layers than the table holds, colours past the table's end, a base glyph's layers past the list.
    'nocpal': (good, None),
    'shortlayers': (good[:12] + struct.pack('>H', 60000) + good[14:], colors),
    'shortcolors': (good, colors[:30]),
    'farlayer': (colr({1: [(5, 0), (6, 1)]})[:18] + struct.pack('>H', 9) + colr({1: [(5, 0), (6, 1)]})[20:], colors),
    # A layer whose entry the palette does not have, over one it has; and one whose glyph the font does not have.
    'farentry': (colr({1: [(5, 0), (6, 77)]}), colors),
    'farglyph': (colr({1: [(5, 0), (500, 1)]}), colors),
}
for name in fonts:
    with open('%s/%s.ttf' % (directory, name), 'wb') as f:
        f.write(font('Layers ' + name, *fonts[name]))
