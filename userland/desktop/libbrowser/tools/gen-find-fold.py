#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the table of what find in a page takes for the same letter.

  gen-find-fold.py UnicodeData.txt OUTPUT.c

UnicodeData.txt is the Unicode Character Database's (Unicode 16.0.0),
downloaded and checked by tools/regenerate.sh; the output
(page/find-fold-table.c) is committed.  A character of the Basic
Multilingual Plane is taken apart by its compatibility decomposition, the
marks over and under letters are left out, and each letter is made small.
The table has those that change, sorted, with the one to four characters
they become.  Hangul syllables and the kana (which page/find-text.c folds)
are not in it.
"""

import sys

# Letters with a stroke, ligatures and quotes, which the database does not take apart.
MORE = {0x00DF: "ss", 0x1E9E: "ss", 0x00E6: "ae", 0x00F8: "o", 0x0111: "d", 0x00F0: "d", 0x0127: "h", 0x0142: "l",
        0x0153: "oe", 0x03C2: "\u03c3", 0x2018: "'", 0x2019: "'", 0x201A: "'", 0x201B: "'", 0x201C: '"', 0x201D: '"',
        0x201E: '"', 0x201F: '"', 0x2010: "-", 0x2011: "-", 0x2044: "/"}
# Letters that are not another with a mark: the short i of Cyrillic.
KEPT = (0x0439,)

lower, parts, marks = {}, {}, set()
with open(sys.argv[1], encoding="ascii") as stream:
    for line in stream:
        fields = line.rstrip("\n").split(";")
        point = int(fields[0], 16)
        if fields[2] == "Mn" and (0x0300 <= point < 0x0370 or 0x1AB0 <= point < 0x1B00 or 0x1DC0 <= point < 0x1E00):
            marks.add(point)
        if fields[13]:
            lower[point] = int(fields[13], 16)
        if fields[5]:
            parts[point] = [int(part, 16) for part in fields[5].split() if part[0] != "<"]


def fold(point):
    point = lower.get(point, point)
    if point in KEPT:
        return [point]
    if point in MORE:
        return [ord(part) for part in MORE[point]]
    if point not in parts:
        return [] if point in marks else [point]
    return [one for part in parts[point] for one in fold(part)]


rows = []
for point in range(0x41, 0xFFF0):
    if 0x3040 <= point < 0x3100 or 0xAC00 <= point < 0xE000 or point in marks or 0xFF61 <= point < 0xFFA0:
        continue
    to = fold(point)
    if to != [point] and 1 <= len(to) <= 4 and max(to) < 0x10000 and 0x20 not in to:
        rows.append("\t{ 0x%04xU, { %s } }" % (point, ", ".join("0x%04xU" % one for one in to + [0] * (4 - len(to)))))
with open(sys.argv[2], "w", encoding="ascii") as out:
    out.write("/* Made by tools/gen-find-fold.py from the Unicode Character Database 16.0.0 (Unicode License V3); do not edit. */\n\n")
    out.write('#include "page/find-text.h"\n\n#include <stddef.h>\n\nconst struct find_fold find_fold_table[] = {\n')
    out.write(",\n".join(rows) + "\n};\n\nconst size_t find_fold_table_count = %dU;\n" % len(rows))
