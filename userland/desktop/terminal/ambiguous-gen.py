#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Generates the two width tables of the tree:
#
#   ambiguous.h   the characters whose East Asian Width is A (Ambiguous), for
#                 terminal's "Treat Ambiguous-Width Characters as Wide"
#   columns.h     the characters that take no column and those that take two,
#                 for the C library's wcwidth, terminal's grid and readline
#
# The data are the Unicode Character Database's own files, fetched from
# unicode.org and checked against the SHA-256 recorded below:
#
#   ambiguous-gen.py --fetch            downloads into ./ucd (not committed)
#   ambiguous-gen.py [UCD_DIR] > ambiguous.h
#   ambiguous-gen.py --columns [UCD_DIR] > ../../../src/libc/columns.h
#
# A characters whose general category is Mn, Me (combining marks), Cf
# (format characters) or Cc (controls) are left out of ambiguous.h: they take
# no cell of their own and must never become two cells wide.
#
# The columns of a character, the first rule that fits:
#
#   1. controls, surrogates and the line and paragraph separators (Cc, Cs,
#      Zl, Zp) do not print and are in neither table;
#   2. U+00AD (the soft hyphen, shown as a hyphen) and U+115F (the leading
#      filler, which keeps the place of a syllable) are not in the table of
#      no column;
#   3. no column: Mn, Me, Default_Ignorable_Code_Point, and the Hangul vowels
#      and trailing consonants, which join the leading consonant before them;
#   4. two columns: East Asian Width W or F;
#   5. every other character takes one.

import hashlib
import os
import sys
import urllib.request

UNICODE_VERSION = "17.0.0"
BASE_URL = "https://www.unicode.org/Public/%s/ucd/" % UNICODE_VERSION
FILES = {
    "EastAsianWidth.txt": "ea7ce50f3444a050333448dffef1cadd9325af55cbb764b4a2280faf52170a33",
    "UnicodeData.txt": "2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c",
}
# The files columns.h is made from.
COLUMNS_FILES = dict(FILES)
COLUMNS_FILES["DerivedCoreProperties.txt"] = "24c7fed1195c482faaefd5c1e7eb821c5ee1fb6de07ecdbaa64b56a99da22c08"
EXCLUDED_CATEGORIES = ("Mn", "Me", "Cf", "Cc")

# The code points EastAsianWidth.txt gives W without listing them (its header
# names the blocks and planes whose unassigned code points are wide).
UNLISTED_WIDE = ((0x3400, 0x4DBF), (0x4E00, 0x9FFF), (0xF900, 0xFAFF), (0x20000, 0x2FFFD), (0x30000, 0x3FFFD))
# The categories that do not print (rule 1) and those of no column (rule 3).
UNPRINTED_CATEGORIES = ("Cc", "Cs", "Zl", "Zp")
MARK_CATEGORIES = ("Mn", "Me")
# The soft hyphen and the leading filler (rule 2).
SHOWN_IGNORABLES = (0x00AD, 0x115F)
# The Hangul vowels and trailing consonants (rule 3).
JOINING_JAMO = ((0x1160, 0x11FF), (0xD7B0, 0xD7C6), (0xD7CB, 0xD7FB))


def fetch(directory):
    """Downloads the data files and checks their hashes."""
    os.makedirs(directory, exist_ok=True)
    for name in COLUMNS_FILES:
        with urllib.request.urlopen(BASE_URL + name, timeout=60) as response:
            data = response.read()
        with open(os.path.join(directory, name), "wb") as output:
            output.write(data)
    check(directory, COLUMNS_FILES)


def check(directory, files):
    """Refuses data files whose hash is not the recorded one."""
    for name, expected in files.items():
        with open(os.path.join(directory, name), "rb") as data:
            digest = hashlib.sha256(data.read()).hexdigest()
        if digest != expected:
            sys.exit("%s: sha256 %s, expected %s" % (name, digest, expected))


def categories(directory):
    """Reads every assigned code point's general category (ranges included)."""
    table = {}
    first = None
    with open(os.path.join(directory, "UnicodeData.txt"), encoding="utf-8") as data:
        for line in data:
            fields = line.split(";")
            code = int(fields[0], 16)
            name = fields[1]
            category = fields[2]
            if name.endswith(", First>"):
                first = code
                continue
            if name.endswith(", Last>"):
                for value in range(first, code + 1):
                    table[value] = category
                first = None
                continue
            table[code] = category
    return table


def property_values(directory, name):
    """Reads a file of "code or range ; value" lines, as (code point, value) pairs."""
    with open(os.path.join(directory, name), encoding="utf-8") as data:
        for line in data:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            span, value = [part.strip() for part in line.split(";")][:2]
            if ".." in span:
                low, high = [int(part, 16) for part in span.split("..")]
            else:
                low = high = int(span, 16)
            for point in range(low, high + 1):
                yield point, value


def east_asian_widths(directory):
    """Gives each code point's East Asian Width (N when it is not in the table)."""
    table = {}
    for low, high in UNLISTED_WIDE:
        for point in range(low, high + 1):
            table[point] = "W"
    for point, width in property_values(directory, "EastAsianWidth.txt"):
        table[point] = width
    return table


def ambiguous(directory):
    """Lists the code points whose East Asian Width is A."""
    return [point for point, width in east_asian_widths(directory).items() if width == "A"]


def columns(directory):
    """Lists the code points of no column and those of two columns."""
    category = categories(directory)
    width = east_asian_widths(directory)
    ignorable = set()
    for point, name in property_values(directory, "DerivedCoreProperties.txt"):
        if name == "Default_Ignorable_Code_Point":
            ignorable.add(point)
    jamo = set()
    for low, high in JOINING_JAMO:
        jamo.update(range(low, high + 1))
    zero = []
    wide = []
    for point in range(0x110000):
        kind = category.get(point, "Cn")
        if kind in UNPRINTED_CATEGORIES:
            continue
        joins = kind in MARK_CATEGORIES or point in ignorable or point in jamo
        if joins and point not in SHOWN_IGNORABLES:
            zero.append(point)
        elif width.get(point, "N") in ("W", "F"):
            wide.append(point)
    return zero, wide


def ranges(points):
    """Merges sorted code points into inclusive ranges."""
    merged = []
    for point in sorted(points):
        if merged and merged[-1][1] + 1 == point:
            merged[-1][1] = point
        else:
            merged.append([point, point])
    return merged


def write_columns(out, directory):
    """Writes columns.h."""
    zero, wide = columns(directory)
    out.write("/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n")
    out.write("/*\n")
    out.write(" * The characters that take no column and those that take two on a\n")
    out.write(" * terminal, as sorted inclusive ranges, for the binary searches of the C\n")
    out.write(" * library's wcwidth, of terminal's grid and of readline.  Every other\n")
    out.write(" * character that prints takes one column.\n")
    out.write(" *\n")
    out.write(" * No column: general category Mn or Me, Default_Ignorable_Code_Point, and\n")
    out.write(" * the Hangul vowels and trailing consonants (U+1160-11FF, U+D7B0-D7C6,\n")
    out.write(" * U+D7CB-D7FB), except U+00AD and U+115F.  Two columns: East Asian Width W\n")
    out.write(" * or F.  Controls, surrogates, U+2028 and U+2029 do not print and are in\n")
    out.write(" * neither table.\n")
    out.write(" *\n")
    out.write(" * Generated by userland/desktop/terminal/ambiguous-gen.py --columns from the\n")
    out.write(" * Unicode Character Database %s:\n" % UNICODE_VERSION)
    for name, digest in COLUMNS_FILES.items():
        out.write(" *   %s sha256 %s\n" % (name, digest))
    out.write(" * Do not edit by hand.\n")
    out.write(" */\n\n")
    out.write("#ifndef ZEDBSD_LIBC_COLUMNS_H\n#define ZEDBSD_LIBC_COLUMNS_H\n\n")
    out.write("#include <stdint.h>\n\n")
    out.write("/* One run of code points, first and last included. */\n")
    out.write("struct columns_range {\n\tuint32_t first;\n\tuint32_t last;\n};\n")
    for label, name, points, text in (
            ("ZERO", "columns_zero", zero, "no column"),
            ("WIDE", "columns_wide", wide, "two columns")):
        merged = ranges(points)
        out.write("\n/* How many ranges take %s (%d code points). */\n" % (text, len(points)))
        out.write("#define COLUMNS_%s_RANGES\t%dU\n\n" % (label, len(merged)))
        out.write("/*\n * The ranges of %s, lowest first; they neither overlap nor\n" % text)
        out.write(" * touch.  The table is constant data for the whole run.\n */\n")
        out.write("static const struct columns_range %s[COLUMNS_%s_RANGES] = {\n" % (name, label))
        for low, high in merged:
            out.write("\t{ 0x%05xU, 0x%05xU },\n" % (low, high))
        out.write("};\n")
    out.write("\n#endif\n")


def main():
    arguments = sys.argv[1:]
    if arguments and arguments[0] == "--fetch":
        fetch("ucd")
        return
    make_columns = bool(arguments) and arguments[0] == "--columns"
    if make_columns:
        arguments = arguments[1:]
    directory = "ucd"
    if arguments:
        directory = arguments[0]
    if make_columns:
        check(directory, COLUMNS_FILES)
        write_columns(sys.stdout, directory)
        return
    check(directory, FILES)
    category = categories(directory)
    points = [p for p in ambiguous(directory) if category.get(p, "Cn") not in EXCLUDED_CATEGORIES]
    merged = ranges(points)

    out = sys.stdout
    out.write("/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n")
    out.write("/*\n")
    out.write(" * The characters whose East Asian Width is A (Ambiguous), as sorted\n")
    out.write(" * inclusive ranges, for width.c's binary search.\n")
    out.write(" *\n")
    out.write(" * Generated by ambiguous-gen.py from the Unicode Character Database %s:\n" % UNICODE_VERSION)
    for name, digest in FILES.items():
        out.write(" *   %s sha256 %s\n" % (name, digest))
    out.write(" * Mn, Me, Cf and Cc characters are left out.  Do not edit by hand.\n")
    out.write(" */\n\n")
    out.write("#ifndef TERMINAL_AMBIGUOUS_H\n#define TERMINAL_AMBIGUOUS_H\n\n")
    out.write("/* How many ranges the table has (%d code points). */\n" % len(points))
    out.write("#define AMBIGUOUS_RANGES\t%dU\n\n" % len(merged))
    out.write("/*\n * The ranges, lowest first; they neither overlap nor touch.\n *\n")
    out.write(" * The table is constant data for the whole run.\n */\n")
    out.write("static const struct terminal_width_range ambiguous_ranges[AMBIGUOUS_RANGES] = {\n")
    for low, high in merged:
        out.write("\t{ 0x%05xU, 0x%05xU },\n" % (low, high))
    out.write("};\n\n#endif\n")


if __name__ == "__main__":
    main()
