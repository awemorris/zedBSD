#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Generates src/libc/letters.h, what the C library knows of letters.

  letters-gen.py > letters.h

The data are the simple case mappings of the Unicode Character Database that
the tree already has as a generated table
(userland/desktop/libbrowser/base/unicode-case-table.c, made from
UnicodeData.txt), and the properties of
userland/desktop/libbrowser/js/unicode-props-table.c (made from
UnicodeData.txt and DerivedCoreProperties.txt).  Nothing is downloaded.  ASCII
is left out: the C library answers it without a table.

The characters that are no letters are those of the general categories P
(punctuation), S (symbols) and No (numbers that are no decimal digits) that do
not have the property Alphabetic.  A range goes on over code points that are
not assigned, which keeps the table short.
"""

import os
import re
import sys

TREE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
CASE_TABLE = "userland/desktop/libbrowser/base/unicode-case-table.c"
PROPERTY_TABLE = "userland/desktop/libbrowser/js/unicode-props-table.c"
# The kinds of property in that table (unicode-props.h).
BINARY = 0
GENERAL_CATEGORY = 1


def read_mapping(text, name):
    """Returns the code points of a table of the browser and what each maps to."""
    body = re.search(r"%s\[\] = \{\n(.*?)\n\};" % name, text, re.S).group(1)
    pairs = re.findall(r"^\t\{ 0x([0-9A-F]+), 0x([0-9A-F]+) \},$", body, re.M)
    if len(pairs) != body.count("\n") + 1:
        sys.exit("letters-gen: a line of %s is not a pair" % name)
    return {int(first, 16): int(second, 16) for first, second in pairs}


def mapping_runs(mapping):
    """Joins code points with the same difference that are 1 or 2 apart."""
    runs = []
    for point in sorted(mapping):
        if point < 0x80:
            continue
        delta = mapping[point] - point
        if runs and runs[-1][3] == delta:
            first, last, step, _ = runs[-1]
            gap = point - last
            if gap == step or (first == last and gap <= 2):
                runs[-1] = (first, point, gap, delta)
                continue
        runs.append((point, point, 1, delta))
    return runs


def read_properties(text):
    """Returns a function that gives the code points of a property of the browser's table."""
    def body(name):
        return re.search(r"%s\[\] = \{\n(.*?)\n\};" % name, text, re.S).group(1)

    ranges = [(int(first, 16), int(last, 16)) for first, last in
              re.findall(r"\{ 0x([0-9A-F]+), 0x([0-9A-F]+) \}", body("js_property_ranges"))]
    strings = re.search(r"js_property_names\[\] =\n(.*?);", text, re.S).group(1)
    names = "".join(re.findall(r'"(.*?)"', strings)).replace("\\0", "\0")
    slices = {}
    for entry in re.findall(r"\{ (\d+), (\d+), (\d+), (\d+) \}", body("js_properties")):
        kind, name, first, count = [int(field) for field in entry]
        slices[kind, names[name:names.index("\0", name)]] = ranges[first:first + count]

    def points(kind, name):
        return {point for first, last in slices[kind, name] for point in range(first, last + 1)}

    return points


def not_letters(points):
    """Returns the ranges of the characters that are no letters."""
    marks = points(GENERAL_CATEGORY, "P") | points(GENERAL_CATEGORY, "S") | points(GENERAL_CATEGORY, "No")
    marks -= points(BINARY, "Alphabetic")
    unassigned = points(GENERAL_CATEGORY, "Cn")
    ranges = []
    joined = False
    for point in range(0x80, 0x110000):
        if point in marks:
            if joined:
                ranges[-1][1] = point
            else:
                ranges.append([point, point])
            joined = True
        elif point not in unassigned:
            joined = False
    return ranges


def write_mapping(name, what, runs):
    print("/* How many runs %s has. */" % name)
    print("#define %s_RUNS\t%dU" % (name.upper(), len(runs)))
    print()
    print("/* The %s letters, lowest first. */" % what)
    print("static const struct letters_run %s[%s_RUNS] = {" % (name, name.upper()))
    for first, last, step, delta in runs:
        print("\t{ 0x%05xU, 0x%05xU, %dU, %d }," % (first, last, step, delta))
    print("};")
    print()


def main():
    with open(os.path.join(TREE, CASE_TABLE), encoding="utf-8") as stream:
        text = stream.read()
    version = re.search(r"Unicode Character Database ([0-9.]+) ", text).group(1)
    with open(os.path.join(TREE, PROPERTY_TABLE), encoding="utf-8") as stream:
        properties = stream.read()
    property_version = re.search(r"Unicode Character Database ([0-9.]+) ", properties).group(1)
    others = not_letters(read_properties(properties))
    upper = mapping_runs(read_mapping(text, "wb_case_upper"))
    lower = mapping_runs(read_mapping(text, "wb_case_lower"))
    print("""/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The letters above ASCII that have a partner of the other case, as sorted
 * runs, for towupper, towlower, iswupper and iswlower in a UTF-8 locale, and
 * the characters above ASCII that are no letters, for iswalpha.
 *
 * Generated by src/libc/letters-gen.py from
 * %s,
 * whose data are the simple case mappings of the Unicode Character Database
 * %s, and from
 * %s,
 * whose data are the properties of the Unicode Character Database %s.
 * Do not edit by hand.
 */

#ifndef ZEDBSD_LIBC_LETTERS_H
#define ZEDBSD_LIBC_LETTERS_H

#include "src/libc/columns.h"

#include <stdint.h>

/*
 * One run of letters: every step-th code point from first to last, last
 * included, has its partner delta code points away.
 */
struct letters_run {
	uint32_t first;
	uint32_t last;
	uint32_t step;
	int32_t delta;
};
""" % (CASE_TABLE, version, PROPERTY_TABLE, property_version))
    write_mapping("letters_to_upper", "lower case", upper)
    write_mapping("letters_to_lower", "upper case", lower)
    print("/* How many ranges letters_not has. */")
    print("#define LETTERS_NOT_RANGES\t%dU" % len(others))
    print()
    print("/*")
    print(" * The punctuation, the symbols and the numbers that are no letters, lowest")
    print(" * first.  A range may hold code points that are not assigned.")
    print(" */")
    print("static const struct columns_range letters_not[LETTERS_NOT_RANGES] = {")
    for first, last in others:
        print("\t{ 0x%05xU, 0x%05xU }," % (first, last))
    print("};")
    print()
    print("#endif")


if __name__ == "__main__":
    main()
