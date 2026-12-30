#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the collation table from the Unicode Collation Algorithm's DUCET.

  gen-unicode-collation.py allkeys.txt UnicodeData.txt OUTPUT.c

The files are the Default Unicode Collation Element Table (allkeys.txt) and
the Unicode Character Database's UnicodeData.txt of the same version, which
tools/regenerate.sh downloads; they are not kept in the source tree, and the
output (base/collate-table.c) is committed.

The primary weights are replaced by their places (ranks) in the order the
engine compares in: spaces, then punctuation, then symbols, then currency
signs, then the digits and everything after them in DUCET's order.  A code
point that NFD changes is left out (a text is decomposed before it is looked
up), and so is a code point above U+FFFF outside U+1D000..U+1D7FF and
U+1F000..U+1FFFF and U+E0000..U+E0FFF (the tags and variation selectors).
Consecutive code points whose weights are the same, or whose first primary
goes up by one each, are one range.  The sequences of two or three code points
(contractions) are a table of their own.
"""

import re
import sys

# The bits of a packed weight (base/collate.h).
PRIMARY_SHIFT = 14
SECONDARY_SHIFT = 5
DIGIT_FLAG = 1 << 30

# The group of a primary below the digits, in the order they sort.
GROUP_SPACE = 0
GROUP_PUNCTUATION = 1
GROUP_SYMBOL = 2
GROUP_CURRENCY = 3
GROUP_REST = 4


class Characters:
    """The general categories, combining classes and canonical decompositions of UnicodeData.txt."""

    def __init__(self, path):
        self.categories = {}
        self.classes = {}
        self.decomposed = set()
        first = None
        with open(path, encoding="utf-8") as stream:
            for line in stream:
                fields = line.split(";")
                if len(fields) < 6:
                    continue
                code_point = int(fields[0], 16)
                # A range of characters is its first and its last line.
                if fields[1].endswith(", First>"):
                    first = code_point
                    continue
                points = range(first if fields[1].endswith(", Last>") else code_point, code_point + 1)
                first = None
                for point in points:
                    self.categories[point] = fields[2]
                    if int(fields[3]):
                        self.classes[point] = int(fields[3])
                if fields[5] and not fields[5].startswith("<"):
                    self.decomposed.add(code_point)

    def category(self, character):
        return self.categories.get(ord(character), "Cn")

    def nfd_keeps(self, text):
        """Tells whether NFD leaves a text as it is."""
        previous = 0
        for character in text:
            code_point = ord(character)
            # The Hangul syllables decompose by rule.
            if code_point in self.decomposed or 0xAC00 <= code_point <= 0xD7A3:
                return False
            combining = self.classes.get(code_point, 0)
            if combining and previous > combining:
                return False
            previous = combining
        return True


def read_table(path):
    """Gives the entries of allkeys.txt: a text to its collation elements, and the version."""
    table = {}
    version = None
    element = re.compile(r"\[[.*]([0-9A-F]+)\.([0-9A-F]+)\.([0-9A-F]+)\]")
    entry = re.compile(r"^([0-9A-F ]+?)\s*;\s*((?:\[[.*][0-9A-F.]+\])+)")
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            if line.startswith("@version"):
                version = line.split()[1]
            match = entry.match(line)
            if match is None:
                continue
            text = "".join(chr(int(value, 16)) for value in match[1].split())
            table[text] = [tuple(int(value, 16) for value in parts) for parts in element.findall(match[2])]
    if version is None:
        sys.exit("gen-unicode-collation.py: the table does not name its version")
    return table, version


def primary_groups(table, digit_zero, characters):
    """Gives the group of each primary below the digits, from the characters that have it."""
    groups = {}
    for text, elements in table.items():
        if len(text) != 1 or len(elements) > 1:
            continue
        primary, secondary, tertiary = elements[0]
        if primary == 0 or primary >= digit_zero or tertiary != 2:
            continue
        category = characters.category(text)
        if category[0] == "Z" or category == "Cc":
            group = GROUP_SPACE
        elif category[0] == "P":
            group = GROUP_PUNCTUATION
        elif category == "Sc":
            group = GROUP_CURRENCY
        else:
            group = GROUP_SYMBOL
        groups.setdefault(primary, group)
    return groups


def kept(code_point, characters):
    """Tells whether a single code point goes into the table."""
    if not characters.nfd_keeps(chr(code_point)):
        return False
    if code_point < 0x10000:
        return True
    # The notation and pictograph planes, and the tags and variation selectors, which are ignored.
    return (0x1D000 <= code_point <= 0x1D7FF or 0x1F000 <= code_point <= 0x1FFFF or
            0xE0000 <= code_point <= 0xE0FFF)


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: gen-unicode-collation.py allkeys.txt UnicodeData.txt OUTPUT.c")
    table_path, data_path, output_path = sys.argv[1:]
    table, version = read_table(table_path)
    characters = Characters(data_path)

    # The ranks of the primaries, in the order the engine compares in.
    digit_zero = table["0"][0][0]
    groups = primary_groups(table, digit_zero, characters)

    def group_of(primary):
        if primary < digit_zero:
            return groups.get(primary, GROUP_SYMBOL)
        return GROUP_REST

    primaries = sorted({element[0] for elements in table.values() for element in elements if element[0]},
                       key=lambda primary: (group_of(primary), primary))
    ranks = {primary: index + 1 for index, primary in enumerate(primaries)}

    def rank_of_letter(letter):
        return ranks[table[letter][0][0]]

    constants = [
        ("wb_collate_symbol_rank", min(ranks[p] for p in ranks if group_of(p) == GROUP_SYMBOL)),
        ("wb_collate_digit_rank", ranks[digit_zero]),
        ("wb_collate_latin_rank", rank_of_letter("a")),
        ("wb_collate_greek_rank", rank_of_letter("\u03b1")),
        ("wb_collate_kana_first_rank", rank_of_letter("\u30a2")),
        ("wb_collate_kana_last_rank", rank_of_letter("\u30f3")),
    ]

    def weights_of(text, elements):
        flag = DIGIT_FLAG if characters.category(text[0]) == "Nd" else 0
        result = []
        for primary, secondary, tertiary in elements:
            rank = ranks[primary] if primary else 0
            if rank > 0xFFFF or secondary > 0x1FF or tertiary > 0x1F:
                sys.exit("gen-unicode-collation.py: a weight does not fit its bits")
            result.append(flag | (rank << PRIMARY_SHIFT) | (secondary << SECONDARY_SHIFT) | tertiary)
        return tuple(result)

    # Each sequence of weights is stored once.
    pool = []
    places = {}

    def place_of(weights):
        if weights not in places:
            places[weights] = len(pool)
            pool.extend(weights)
        return places[weights]

    # Ranges of consecutive code points (first, last, offset, count, step, first weights).
    ranges = []
    contractions = []
    for text in sorted(table):
        elements = table[text]
        if len(text) > 3:
            sys.exit("gen-unicode-collation.py: a contraction of more than three code points")
        if len(text) > 1:
            # A decomposed text holds neither a sequence NFD changes nor one of the characters left out.
            if characters.nfd_keeps(text) and kept(ord(text[0]), characters):
                contractions.append((tuple(ord(c) for c in text), weights_of(text, elements)))
            continue
        code_point = ord(text)
        if not kept(code_point, characters):
            continue
        weights = weights_of(text, elements)
        if ranges:
            first, last, offset, count, step, start = ranges[-1]
            if code_point == last + 1 and count == len(weights) and weights[1:] == start[1:]:
                index = code_point - first
                steps = (0, 1) if last == first else (step,)
                joined = None
                for candidate in steps:
                    if weights[0] == start[0] + ((candidate * index) << PRIMARY_SHIFT):
                        joined = candidate
                        break
                if joined is not None:
                    ranges[-1] = (first, code_point, offset, count, joined, start)
                    continue
        ranges.append((code_point, code_point, place_of(weights), len(weights), 0, weights))

    contraction_rows = []
    for points, weights in sorted(contractions):
        padded = points + (0,) * (3 - len(points))
        contraction_rows.append((padded, place_of(weights), len(weights), len(points)))
    starts = sorted({row[0][0] for row in contraction_rows})
    if len(pool) > 0xFFFF:
        sys.exit("gen-unicode-collation.py: the weights do not fit a 16-bit offset")

    lines = []
    lines.append("/*")
    lines.append(" * Generated by userland/desktop/libbrowser/tools/gen-unicode-collation.py; do not edit.")
    lines.append(" * Regenerate with userland/desktop/libbrowser/tools/regenerate.sh.")
    lines.append(" *")
    lines.append(" * From the Unicode Collation Algorithm %s (allkeys.txt, the Default Unicode" % version)
    lines.append(" * Collation Element Table), its primary weights reordered.  Copyright (C)")
    lines.append(" * 1991-2026 Unicode, Inc.  Distributed under the Unicode License V3")
    lines.append(" * (https://www.unicode.org/license.txt): the copyright and permission notice")
    lines.append(" * appears with all copies of the data files, in")
    lines.append(" * userland/base/licenses/browser/Unicode-License-V3, which is installed as")
    lines.append(" * /usr/share/licenses/browser/Unicode-License-V3.")
    lines.append(" *")
    lines.append(" * SPDX-License-Identifier: Unicode-3.0")
    lines.append(" */")
    lines.append("")
    lines.append('#include "base/collate.h"')
    lines.append("")

    for name, value in constants:
        lines.append("const uint32_t %s = %d;" % (name, value))
    lines.append("")

    def array(declaration, name, rows):
        lines.append("const %s %s[] = {" % (declaration, name))
        lines.extend(rows)
        lines.append("};")
        lines.append("const size_t %s_count = sizeof(%s) / sizeof(%s[0]);" % (name, name, name))
        lines.append("")

    array("struct wb_collate_range", "wb_collate_ranges",
          ["\t{ 0x%05X, 0x%05X, %d, %d, %d }," % row[:5] for row in ranges])
    array("struct wb_collate_contraction", "wb_collate_contractions",
          ["\t{ { 0x%05X, 0x%05X, 0x%05X }, %d, %d, %d }," % (*row[0], row[1], row[2], row[3])
           for row in contraction_rows])
    array("uint32_t", "wb_collate_starts",
          ["\t" + " ".join("0x%05X," % value for value in starts[i:i + 8]) for i in range(0, len(starts), 8)])
    array("uint32_t", "wb_collate_weights",
          ["\t" + " ".join("0x%08X," % value for value in pool[i:i + 8]) for i in range(0, len(pool), 8)])
    with open(output_path, "w", encoding="utf-8") as stream:
        stream.write("\n".join(lines))
    print("gen-unicode-collation: %d ranks, %d ranges, %d contractions, %d weights, %s" %
          (len(ranks), len(ranges), len(contraction_rows), len(pool),
           " ".join("%s=%d" % (name.replace("wb_collate_", "").replace("_rank", ""), value)
                    for name, value in constants)), file=sys.stderr)


if __name__ == "__main__":
    main()
