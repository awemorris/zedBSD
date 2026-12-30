#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the tables of the Unicode normalization forms (UAX #15).

  gen-unicode-normalize.py UnicodeData.txt DerivedNormalizationProps.txt OUTPUT.c

The files are the Unicode Character Database's (Unicode 17.0.0), downloaded
and checked by tools/regenerate.sh; they are not kept in the source tree, and
the output (base/unicode-normalize-table.c) is committed.  The output has:

  wb_normal_entries   the decompositions, already applied to the end (no
                      part of one decomposes further), sorted by code point;
                      a code point has a canonical row and, when the
                      compatibility decomposition is different, a second
                      row after it.  The Hangul syllables are not in the
                      table: their parts are computed.
  wb_normal_points    the code points the decompositions are made of
  wb_normal_pairs     the pairs that compose (the two-character canonical
                      decompositions that are not excluded), sorted by the
                      first and then the second code point
  wb_normal_classes   ranges of code points of one canonical combining class
                      other than 0
"""

import sys

HANGUL_FIRST = 0xAC00
HANGUL_LAST = 0xD7A3


def read_unicode_data(path):
    """Gives the combining classes and the one-step decompositions."""
    classes = {}
    decompositions = {}
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            fields = line.rstrip("\n").split(";")
            point = int(fields[0], 16)
            if int(fields[3]) != 0:
                classes[point] = int(fields[3])
            text = fields[5]
            if not text:
                continue
            compatibility = text.startswith("<")
            if compatibility:
                text = text.split(">", 1)[1]
            parts = [int(value, 16) for value in text.split()]
            decompositions[point] = (compatibility, parts)
    return classes, decompositions


def read_exclusions(path):
    """Gives the code points of Full_Composition_Exclusion."""
    excluded = set()
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [field.strip() for field in line.split(";")]
            if fields[1] != "Full_Composition_Exclusion":
                continue
            span = fields[0].split("..")
            for point in range(int(span[0], 16), int(span[-1], 16) + 1):
                excluded.add(point)
    return excluded


def expand(point, decompositions, compatibility):
    """Applies the decompositions of one code point until none applies."""
    if point not in decompositions:
        return [point]
    is_compatibility, parts = decompositions[point]
    if is_compatibility and not compatibility:
        return [point]
    result = []
    for part in parts:
        result.extend(expand(part, decompositions, compatibility))
    return result


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: gen-unicode-normalize.py UnicodeData.txt DerivedNormalizationProps.txt OUTPUT.c")
    data_path, properties_path, output_path = sys.argv[1:]
    classes, decompositions = read_unicode_data(data_path)
    excluded = read_exclusions(properties_path)

    # The rows: canonical first, then the compatibility one when it differs.
    entries = []
    points = []

    def add_entry(point, parts, compatibility):
        entries.append((point, len(points), len(parts), compatibility))
        points.extend(parts)

    for point in sorted(decompositions):
        if HANGUL_FIRST <= point <= HANGUL_LAST:
            sys.exit("gen-unicode-normalize.py: U+%04X is a Hangul syllable with a decomposition" % point)
        canonical = expand(point, decompositions, False)
        compatibility = expand(point, decompositions, True)
        if canonical != [point]:
            add_entry(point, canonical, 0)
        if compatibility != canonical:
            add_entry(point, compatibility, 1)
    if len(points) > 0xFFFF:
        sys.exit("gen-unicode-normalize.py: the decompositions do not fit a 16-bit offset")

    # The pairs that compose: one step of a canonical decomposition of two.
    pairs = []
    for point in sorted(decompositions):
        is_compatibility, parts = decompositions[point]
        if is_compatibility or len(parts) != 2 or point in excluded:
            continue
        pairs.append((parts[0], parts[1], point))
    pairs.sort()

    # Ranges of adjacent code points of one class.
    ranges = []
    for point in sorted(classes):
        value = classes[point]
        if ranges and ranges[-1][1] == point - 1 and ranges[-1][2] == value:
            ranges[-1][1] = point
        else:
            ranges.append([point, point, value])

    lines = []
    lines.append("/*")
    lines.append(" * Generated by userland/desktop/libbrowser/tools/gen-unicode-normalize.py; do not edit.")
    lines.append(" * Regenerate with userland/desktop/libbrowser/tools/regenerate.sh, which")
    lines.append(" * pins the files' URLs and SHA-256.")
    lines.append(" *")
    lines.append(" * From the Unicode Character Database 17.0.0 (UnicodeData.txt,")
    lines.append(" * DerivedNormalizationProps.txt).  Copyright (C) 1991-2026 Unicode, Inc.")
    lines.append(" * Distributed under the Unicode License V3 (https://www.unicode.org/license.txt):")
    lines.append(" * the copyright and permission notice appears with all copies of the data files,")
    lines.append(" * in userland/base/licenses/browser/Unicode-License-V3, which is")
    lines.append(" * installed as /usr/share/licenses/browser/Unicode-License-V3.")
    lines.append(" *")
    lines.append(" * SPDX-License-Identifier: Unicode-3.0")
    lines.append(" */")
    lines.append("")
    lines.append('#include "base/unicode-normalize.h"')
    lines.append("")

    def table(declaration, name, rows):
        lines.append("const %s %s[] = {" % (declaration, name))
        lines.extend(rows)
        lines.append("};")
        lines.append("const size_t %s_count = sizeof(%s) / sizeof(%s[0]);" % (name, name, name))
        lines.append("")

    table("struct wb_normal_entry", "wb_normal_entries",
          ["\t{ 0x%05X, %d, %d, %d }," % entry for entry in entries])
    table("uint32_t", "wb_normal_points",
          ["\t" + " ".join("0x%05X," % value for value in points[start:start + 8])
           for start in range(0, len(points), 8)])
    table("struct wb_normal_pair", "wb_normal_pairs",
          ["\t{ 0x%05X, 0x%05X, 0x%05X }," % pair for pair in pairs])
    table("struct wb_normal_class", "wb_normal_classes",
          ["\t{ 0x%05X, 0x%05X, %d }," % tuple(row) for row in ranges])
    with open(output_path, "w", encoding="utf-8") as stream:
        stream.write("\n".join(lines))


if __name__ == "__main__":
    main()
