#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the tables of the WHATWG Encoding Standard.

  gen-encodings.py ENCODINGS.JSON INDEXES.JSON OUTPUT.c

ENCODINGS.JSON and INDEXES.JSON are the Encoding Standard's list of
encodings and labels (https://encoding.spec.whatwg.org/encodings.json) and
its indexes (https://encoding.spec.whatwg.org/indexes.json), downloaded and
checked by tools/regenerate.sh; the lists themselves are not kept in the
source tree, and the output (base/encoding-table.c) is committed.  The
output holds the labels sorted in byte order (what a label is looked up
in), the names of the encodings, the tables of the single-byte encodings
and the two JIS X indexes the Japanese encodings read.

The order of ENCODINGS below is the order of enum wb_encoding in
base/encoding.h; the script stops when the standard's list is not in it.
"""

import json
import re
import sys

# The encodings in the order of enum wb_encoding (base/encoding.h): UTF-8, the
# single-byte encodings, then the multi-byte and the miscellaneous ones.
ENCODINGS = [
    "UTF-8",
    "IBM866", "ISO-8859-2", "ISO-8859-3", "ISO-8859-4", "ISO-8859-5", "ISO-8859-6",
    "ISO-8859-7", "ISO-8859-8", "ISO-8859-8-I", "ISO-8859-10", "ISO-8859-13",
    "ISO-8859-14", "ISO-8859-15", "ISO-8859-16", "KOI8-R", "KOI8-U", "macintosh",
    "windows-874", "windows-1250", "windows-1251", "windows-1252", "windows-1253",
    "windows-1254", "windows-1255", "windows-1256", "windows-1257", "windows-1258",
    "x-mac-cyrillic",
    "GBK", "gb18030", "Big5", "EUC-JP", "ISO-2022-JP", "Shift_JIS", "EUC-KR",
    "replacement", "UTF-16BE", "UTF-16LE", "x-user-defined",
]

# How many encodings the first group of single-byte ones is.
SINGLE_FIRST = 1
SINGLE_COUNT = 28


def identifier(name):
    """The enum constant of an encoding."""
    return "WB_ENCODING_" + re.sub(r"[^A-Z0-9]", "_", name.upper())


def single_byte_table(indexes, name):
    """The 128 code points a single-byte encoding gives bytes 0x80 to 0xFF."""
    # ISO-8859-8-I has no index of its own; it is ISO-8859-8 read in the other direction.
    key = "iso-8859-8" if name == "ISO-8859-8-I" else name.lower()
    if key not in indexes:
        raise SystemExit("gen-encodings: no index %r" % key)
    table = indexes[key]
    if len(table) != 128:
        raise SystemExit("gen-encodings: index %r has %d entries" % (key, len(table)))
    values = []
    for point in table:
        if point is None:
            values.append(0)
        elif 0x80 <= point <= 0xFFFF:
            values.append(point)
        else:
            raise SystemExit("gen-encodings: index %r has code point %r" % (key, point))
    return values


def jis_table(indexes, key):
    """A JIS X index as code points, 0 where there is none; every one is in the BMP."""
    if key not in indexes:
        raise SystemExit("gen-encodings: no index %r" % key)
    values = []
    for point in indexes[key]:
        if point is None:
            values.append(0)
        elif 0x80 <= point <= 0xFFFF:
            values.append(point)
        else:
            raise SystemExit("gen-encodings: index %r has code point %r outside the BMP" % (key, point))
    return values


def emit_array(lines, declaration, values, per_line):
    """Writes a C array of numbers."""
    lines.append("%s = {" % declaration)
    for start in range(0, len(values), per_line):
        row = values[start:start + per_line]
        lines.append("\t" + ", ".join("0x%04x" % value for value in row) + ",")
    lines.append("};")


def main():
    encodings_path = sys.argv[1]
    indexes_path = sys.argv[2]
    output = sys.argv[3]
    with open(encodings_path, encoding="utf-8") as stream:
        groups = json.load(stream)
    with open(indexes_path, encoding="utf-8") as stream:
        indexes = json.load(stream)

    # Reads the labels and checks that the standard's list is the one the enum is.
    names = []
    rows = []
    for group in groups:
        for entry in group["encodings"]:
            names.append(entry["name"])
            for label in entry["labels"]:
                if not re.fullmatch(r"[a-z0-9_:.\-]+", label) or len(label) > 64:
                    raise SystemExit("gen-encodings: a label that is not plain: %r" % label)
                rows.append((label, entry["name"]))
    if names != ENCODINGS:
        raise SystemExit("gen-encodings: the standard's encodings are not the ones of the enum: %r" % names)
    rows.sort()
    for index in range(1, len(rows)):
        if rows[index][0] == rows[index - 1][0]:
            raise SystemExit("gen-encodings: label %r twice" % rows[index][0])

    singles = ENCODINGS[SINGLE_FIRST:SINGLE_FIRST + SINGLE_COUNT]
    if singles[0] != "IBM866" or singles[-1] != "x-mac-cyrillic":
        raise SystemExit("gen-encodings: the single-byte encodings are not the first group")
    jis0208 = jis_table(indexes, "jis0208")
    jis0212 = jis_table(indexes, "jis0212")

    lines = []
    lines.append("/*")
    lines.append(" * Generated by userland/desktop/libbrowser/tools/gen-encodings.py; do not edit.")
    lines.append(" * Regenerate with userland/desktop/libbrowser/tools/regenerate.sh, which")
    lines.append(" * pins the lists' URLs and SHA-256.")
    lines.append(" *")
    lines.append(" * The labels, names and indexes of the WHATWG Encoding Standard")
    lines.append(" * (https://encoding.spec.whatwg.org/encodings.json and indexes.json),")
    lines.append(" * Copyright (C) WHATWG (Apple, Google, Mozilla, Microsoft).  The standard is")
    lines.append(" * licensed under the Creative Commons Attribution 4.0 International License;")
    lines.append(" * the portions of it incorporated into source code, as these tables are, are")
    lines.append(" * licensed under the BSD 3-Clause License instead.  The notice is in")
    lines.append(" * userland/base/licenses/browser/WHATWG-encoding, which is installed")
    lines.append(" * as /usr/share/licenses/browser/WHATWG-encoding.")
    lines.append(" */")
    lines.append("")
    lines.append('#include "base/encoding.h"')
    lines.append("")
    lines.append("/* The labels of every encoding, sorted in byte order. */")
    lines.append("const struct wb_encoding_label wb_encoding_labels[] = {")
    for label, name in rows:
        lines.append('\t{ "%s", %s },' % (label, identifier(name)))
    lines.append("};")
    lines.append("")
    lines.append("/* How many labels the table holds. */")
    lines.append("const size_t wb_encoding_label_count = %d;" % len(rows))
    lines.append("")
    lines.append("/* The name of each encoding, as the standard writes it. */")
    lines.append("const char *const wb_encoding_names[WB_ENCODING_COUNT] = {")
    for name in ENCODINGS:
        lines.append('\t"%s",' % name)
    lines.append("};")
    lines.append("")
    lines.append("/*")
    lines.append(" * The code point of each byte 0x80 to 0xFF of each single-byte encoding, in")
    lines.append(" * the order of enum wb_encoding from WB_ENCODING_IBM866; 0 is a byte that has none.")
    lines.append(" */")
    lines.append("const uint16_t wb_encoding_single_byte[WB_ENCODING_SINGLE_BYTE_COUNT][128] = {")
    for name in singles:
        lines.append("\t/* %s */" % name)
        lines.append("\t{")
        values = single_byte_table(indexes, name)
        for start in range(0, 128, 8):
            row = values[start:start + 8]
            lines.append("\t\t" + ", ".join("0x%04x" % value for value in row) + ",")
        lines.append("\t},")
    lines.append("};")
    lines.append("")
    lines.append("/* The code point of each pointer of the JIS X 0208 index; 0 is a pointer that has none. */")
    emit_array(lines, "const uint16_t wb_encoding_jis0208[]", jis0208, 12)
    lines.append("")
    lines.append("/* How many pointers the JIS X 0208 index has. */")
    lines.append("const size_t wb_encoding_jis0208_count = %d;" % len(jis0208))
    lines.append("")
    lines.append("/* The code point of each pointer of the JIS X 0212 index; 0 is a pointer that has none. */")
    emit_array(lines, "const uint16_t wb_encoding_jis0212[]", jis0212, 12)
    lines.append("")
    lines.append("/* How many pointers the JIS X 0212 index has. */")
    lines.append("const size_t wb_encoding_jis0212_count = %d;" % len(jis0212))
    lines.append("")
    with open(output, "w", encoding="ascii") as stream:
        stream.write("\n".join(lines))


if __name__ == "__main__":
    main()
