#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the Unicode property tables of JavaScript's \\p{...} escapes.

  gen-unicode-props.py UnicodeData.txt PropList.txt DerivedCoreProperties.txt DerivedNormalizationProps.txt \\
      DerivedBinaryProperties.txt emoji-data.txt Scripts.txt ScriptExtensions.txt PropertyValueAliases.txt \\
      emoji-sequences.txt emoji-zwj-sequences.txt OUTPUT.c OUTPUT.h

The files are the Unicode Character Database's (Unicode 17.0.0), downloaded and checked by
tools/regenerate.sh; they are not kept in the source tree, and the output (js/unicode-props-table.c and
js/unicode-props.h) is committed.  The properties are the ones ECMA-262 lists: the 53 binary properties,
General_Category (the values and the groups L, LC, M, N, P, S, Z and C), Script and Script_Extensions
(Katakana_Or_Hiragana is not a value in ECMAScript).  Each property is a sorted list of ranges of code
points; the names (with their aliases) are sorted by kind and name so that a name is found by a binary
search, and aliases share one list.  The seven properties of strings of the v flag (Basic_Emoji and the
sequences of emoji-sequences.txt and emoji-zwj-sequences.txt, and RGI_Emoji, which is all of them) are a
second table: the strings of the six sequence kinds are kept one after another, a property is a run of them
(RGI_Emoji the whole), and the one-code-point members of Basic_Emoji are a slice of the ranges.
"""

import sys

# The binary properties ECMA-262 lists: (name, alias, the file of the list, the name in that file).
# Any, ASCII and Assigned are computed.
BINARY = [
    ("ASCII", "", None, None),
    ("ASCII_Hex_Digit", "AHex", "PropList", "ASCII_Hex_Digit"),
    ("Alphabetic", "Alpha", "DerivedCoreProperties", "Alphabetic"),
    ("Any", "", None, None),
    ("Assigned", "", None, None),
    ("Bidi_Control", "Bidi_C", "PropList", "Bidi_Control"),
    ("Bidi_Mirrored", "Bidi_M", "DerivedBinaryProperties", "Bidi_Mirrored"),
    ("Case_Ignorable", "CI", "DerivedCoreProperties", "Case_Ignorable"),
    ("Cased", "", "DerivedCoreProperties", "Cased"),
    ("Changes_When_Casefolded", "CWCF", "DerivedCoreProperties", "Changes_When_Casefolded"),
    ("Changes_When_Casemapped", "CWCM", "DerivedCoreProperties", "Changes_When_Casemapped"),
    ("Changes_When_Lowercased", "CWL", "DerivedCoreProperties", "Changes_When_Lowercased"),
    ("Changes_When_NFKC_Casefolded", "CWKCF", "DerivedNormalizationProps", "Changes_When_NFKC_Casefolded"),
    ("Changes_When_Titlecased", "CWT", "DerivedCoreProperties", "Changes_When_Titlecased"),
    ("Changes_When_Uppercased", "CWU", "DerivedCoreProperties", "Changes_When_Uppercased"),
    ("Dash", "", "PropList", "Dash"),
    ("Default_Ignorable_Code_Point", "DI", "DerivedCoreProperties", "Default_Ignorable_Code_Point"),
    ("Deprecated", "Dep", "PropList", "Deprecated"),
    ("Diacritic", "Dia", "PropList", "Diacritic"),
    ("Emoji", "", "emoji-data", "Emoji"),
    ("Emoji_Component", "EComp", "emoji-data", "Emoji_Component"),
    ("Emoji_Modifier", "EMod", "emoji-data", "Emoji_Modifier"),
    ("Emoji_Modifier_Base", "EBase", "emoji-data", "Emoji_Modifier_Base"),
    ("Emoji_Presentation", "EPres", "emoji-data", "Emoji_Presentation"),
    ("Extended_Pictographic", "ExtPict", "emoji-data", "Extended_Pictographic"),
    ("Extender", "Ext", "PropList", "Extender"),
    ("Grapheme_Base", "Gr_Base", "DerivedCoreProperties", "Grapheme_Base"),
    ("Grapheme_Extend", "Gr_Ext", "DerivedCoreProperties", "Grapheme_Extend"),
    ("Hex_Digit", "Hex", "PropList", "Hex_Digit"),
    ("IDS_Binary_Operator", "IDSB", "PropList", "IDS_Binary_Operator"),
    ("IDS_Trinary_Operator", "IDST", "PropList", "IDS_Trinary_Operator"),
    ("ID_Continue", "IDC", "DerivedCoreProperties", "ID_Continue"),
    ("ID_Start", "IDS", "DerivedCoreProperties", "ID_Start"),
    ("Ideographic", "Ideo", "PropList", "Ideographic"),
    ("Join_Control", "Join_C", "PropList", "Join_Control"),
    ("Logical_Order_Exception", "LOE", "PropList", "Logical_Order_Exception"),
    ("Lowercase", "Lower", "DerivedCoreProperties", "Lowercase"),
    ("Math", "", "DerivedCoreProperties", "Math"),
    ("Noncharacter_Code_Point", "NChar", "PropList", "Noncharacter_Code_Point"),
    ("Pattern_Syntax", "Pat_Syn", "PropList", "Pattern_Syntax"),
    ("Pattern_White_Space", "Pat_WS", "PropList", "Pattern_White_Space"),
    ("Quotation_Mark", "QMark", "PropList", "Quotation_Mark"),
    ("Radical", "", "PropList", "Radical"),
    ("Regional_Indicator", "RI", "PropList", "Regional_Indicator"),
    ("Sentence_Terminal", "STerm", "PropList", "Sentence_Terminal"),
    ("Soft_Dotted", "SD", "PropList", "Soft_Dotted"),
    ("Terminal_Punctuation", "Term", "PropList", "Terminal_Punctuation"),
    ("Unified_Ideograph", "UIdeo", "PropList", "Unified_Ideograph"),
    ("Uppercase", "Upper", "DerivedCoreProperties", "Uppercase"),
    ("Variation_Selector", "VS", "PropList", "Variation_Selector"),
    ("White_Space", "space", "PropList", "White_Space"),
    ("XID_Continue", "XIDC", "DerivedCoreProperties", "XID_Continue"),
    ("XID_Start", "XIDS", "DerivedCoreProperties", "XID_Start"),
]

# The properties of strings: the type fields of the sequence files, in the order their strings are kept.
# RGI_Emoji (all of them) is added by the generator.
STRING_KINDS = [
    "Basic_Emoji",
    "Emoji_Keycap_Sequence",
    "RGI_Emoji_Flag_Sequence",
    "RGI_Emoji_Modifier_Sequence",
    "RGI_Emoji_Tag_Sequence",
    "RGI_Emoji_ZWJ_Sequence",
]

# The code point count.
LIMIT = 0x110000

# The kinds of property, in the order of the C enum.
KIND_BINARY = 0
KIND_GC = 1
KIND_SC = 2
KIND_SCX = 3

# The groups of General_Category: the short name and the leaf values.
GC_GROUPS = {
    "C": ["Cc", "Cf", "Cn", "Co", "Cs"],
    "L": ["Ll", "Lm", "Lo", "Lt", "Lu"],
    "LC": ["Ll", "Lt", "Lu"],
    "M": ["Mc", "Me", "Mn"],
    "N": ["Nd", "Nl", "No"],
    "P": ["Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps"],
    "S": ["Sc", "Sk", "Sm", "So"],
    "Z": ["Zl", "Zp", "Zs"],
}


def parse_code_points(text):
    if ".." in text:
        first, last = text.split("..")
        return int(first, 16), int(last, 16)
    return int(text, 16), int(text, 16)


def read_lists(path):
    """Returns {name: [(first, last), ...]} of the lines `code points ; name` of a UCD list file."""
    lists = {}
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [field.strip() for field in line.split(";")]
            if len(fields) != 2:
                continue
            lists.setdefault(fields[1], []).append(parse_code_points(fields[0]))
    return lists


def read_sequences(paths):
    """Returns {type: ([single ranges], [sequences])} of the sequence files (a sequence is a list of code points)."""
    kinds = {kind: ([], []) for kind in STRING_KINDS}
    for path in paths:
        with open(path, encoding="utf-8") as stream:
            for line in stream:
                line = line.split("#", 1)[0].strip()
                if not line:
                    continue
                fields = [field.strip() for field in line.split(";")]
                if len(fields) < 2 or fields[1] not in kinds:
                    sys.exit("gen-unicode-props: an unknown line of %s: %s" % (path, line))
                points = fields[0].split()
                if ".." in fields[0] or len(points) == 1:
                    if fields[1] != "Basic_Emoji":
                        sys.exit("gen-unicode-props: a single code point of %s in %s" % (fields[1], path))
                    kinds[fields[1]][0].append(parse_code_points(fields[0]))
                else:
                    kinds[fields[1]][1].append([int(point, 16) for point in points])
    return kinds


def read_unicode_data(path):
    """Returns the general category of every code point as a list (Cn for the ones not listed)."""
    categories = ["Cn"] * LIMIT
    first = None
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            fields = line.rstrip("\n").split(";")
            point = int(fields[0], 16)
            name = fields[1]
            if name.endswith(", First>"):
                first = point
                continue
            if name.endswith(", Last>"):
                for code in range(first, point + 1):
                    categories[code] = fields[2]
                first = None
                continue
            categories[point] = fields[2]
    return categories


def read_aliases(path):
    """Returns {property: [(short, long, others...), ...]} of PropertyValueAliases.txt for gc and sc."""
    aliases = {"gc": [], "sc": []}
    with open(path, encoding="utf-8") as stream:
        for line in stream:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [field.strip() for field in line.split(";")]
            if fields[0] in aliases:
                aliases[fields[0]].append(fields[1:])
    return aliases


def to_ranges(points):
    """Turns a sorted iterable of code points (or a boolean list) into merged ranges."""
    result = []
    for point in points:
        if result and result[-1][1] + 1 == point:
            result[-1][1] = point
        else:
            result.append([point, point])
    return [(first, last) for first, last in result]


def merge(ranges):
    """Sorts and merges ranges."""
    result = []
    for first, last in sorted(ranges):
        if result and first <= result[-1][1] + 1:
            if last > result[-1][1]:
                result[-1][1] = last
        else:
            result.append([first, last])
    return [(first, last) for first, last in result]


def main():
    args = sys.argv[1:]
    if len(args) != 13:
        sys.exit("usage: gen-unicode-props.py UnicodeData PropList DerivedCoreProperties DerivedNormalizationProps "
                 "DerivedBinaryProperties emoji-data Scripts ScriptExtensions PropertyValueAliases emoji-sequences "
                 "emoji-zwj-sequences OUTPUT.c OUTPUT.h")
    data_path, prop_path, core_path, norm_path, binary_path, emoji_path, scripts_path, extensions_path, \
        aliases_path, sequences_path, zwj_path, output_c, output_h = args
    categories = read_unicode_data(data_path)
    sources = {
        "PropList": read_lists(prop_path),
        "DerivedCoreProperties": read_lists(core_path),
        "DerivedNormalizationProps": read_lists(norm_path),
        "DerivedBinaryProperties": read_lists(binary_path),
        "emoji-data": read_lists(emoji_path),
    }
    aliases = read_aliases(aliases_path)

    # A property: (kind, [names], ranges).
    properties = []

    # The binary properties.
    for name, alias, source, key in BINARY:
        if name == "ASCII":
            ranges = [(0, 0x7F)]
        elif name == "Any":
            ranges = [(0, LIMIT - 1)]
        elif name == "Assigned":
            ranges = to_ranges(code for code in range(LIMIT) if categories[code] != "Cn")
        else:
            ranges = merge(sources[source][key])
            if not ranges:
                sys.exit("gen-unicode-props: no ranges for %s in %s" % (key, source))
        properties.append((KIND_BINARY, [name] + ([alias] if alias else []), ranges))

    # General_Category: the leaves and the groups.
    leaves = {}
    for code in range(LIMIT):
        leaves.setdefault(categories[code], []).append(code)
    leaf_ranges = {value: to_ranges(points) for value, points in leaves.items()}
    for fields in aliases["gc"]:
        short = fields[0]
        names = list(dict.fromkeys(name for name in fields if name))
        if short in GC_GROUPS:
            parts = []
            for leaf in GC_GROUPS[short]:
                parts.extend(leaf_ranges.get(leaf, []))
            ranges = merge(parts)
        else:
            ranges = leaf_ranges.get(short, [])
        properties.append((KIND_GC, names, ranges))

    # Script: from Scripts.txt (the code points it does not list are Unknown).
    scripts = read_lists(scripts_path)
    owner = ["Unknown"] * LIMIT
    for script, ranges in scripts.items():
        for first, last in ranges:
            for code in range(first, last + 1):
                owner[code] = script
    by_long = {}
    by_short = {}
    for fields in aliases["sc"]:
        if fields[1] == "Katakana_Or_Hiragana":
            continue
        by_long[fields[1]] = fields
        by_short[fields[0]] = fields[1]
        for other in fields[2:]:
            by_short[other] = fields[1]
    script_points = {}
    for code in range(LIMIT):
        script_points.setdefault(owner[code], []).append(code)
    for script in script_points:
        if script not in by_long:
            sys.exit("gen-unicode-props: the script %s of Scripts.txt has no alias" % script)

    # Script_Extensions: ScriptExtensions.txt's scripts where it has some, else the script.
    extension_owner = {}
    with open(extensions_path, encoding="utf-8") as stream:
        for line in stream:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = [field.strip() for field in line.split(";")]
            first, last = parse_code_points(fields[0])
            values = [by_short[short] for short in fields[1].split()]
            for code in range(first, last + 1):
                extension_owner[code] = values
    extension_points = {}
    for code in range(LIMIT):
        for script in extension_owner.get(code, [owner[code]]):
            extension_points.setdefault(script, []).append(code)
    for fields in aliases["sc"]:
        if fields[1] == "Katakana_Or_Hiragana":
            continue
        names = list(dict.fromkeys(name for name in fields if name))
        properties.append((KIND_SC, names, to_ranges(script_points.get(fields[1], []))))
        properties.append((KIND_SCX, names, to_ranges(extension_points.get(fields[1], []))))

    # The properties of strings: the strings of the six kinds one after another, and each property's slice.
    sequences = read_sequences([sequences_path, zwj_path])
    string_points = []
    string_offsets = [0]
    string_properties = []
    seen_strings = set()
    for kind in STRING_KINDS:
        singles, strings = sequences[kind]
        first = len(string_offsets) - 1
        for string in strings:
            if len(string) < 2 or tuple(string) in seen_strings:
                sys.exit("gen-unicode-props: the sequence %r of %s is short or in two kinds" % (string, kind))
            seen_strings.add(tuple(string))
            string_points.extend(string)
            string_offsets.append(len(string_points))
        string_properties.append((kind, merge(singles) if singles else [], first, len(strings)))
    if len(string_offsets) - 1 > 0xFFFF or len(string_points) > 0xFFFF:
        sys.exit("gen-unicode-props: the offsets of the strings do not fit in 16 bits")
    string_total = len(string_offsets) - 1
    string_properties.append(("RGI_Emoji", string_properties[0][1], 0, string_total))
    string_properties.sort(key=lambda entry: entry[0])

    # The lists, shared between the names that have the same one.
    pool = []
    pool_index = {}
    entries = []
    total = 0
    for kind, names, ranges in properties:
        key = tuple(ranges)
        if key not in pool_index:
            pool_index[key] = (total, len(ranges))
            pool.append(ranges)
            total += len(ranges)
        first, count = pool_index[key]
        for name in names:
            entries.append((kind, name, first, count))
    string_ranges = []
    for name, ranges, first, count in string_properties:
        key = tuple(ranges)
        if key not in pool_index:
            pool_index[key] = (total, len(ranges))
            pool.append(ranges)
            total += len(ranges)
        string_ranges.append(pool_index[key])
    entries.sort(key=lambda entry: (entry[0], entry[1]))
    for index in range(1, len(entries)):
        if entries[index][:2] == entries[index - 1][:2]:
            sys.exit("gen-unicode-props: the name %s is twice" % entries[index][1])

    # The names in one string, each ended by a NUL.
    blob = ""
    offsets = []
    for entry in entries:
        offsets.append(len(blob))
        blob += entry[1] + "\0"

    header = []
    header.append("/*")
    header.append(" * Generated by userland/desktop/libbrowser/tools/gen-unicode-props.py; do not edit.")
    header.append(" * Regenerate with userland/desktop/libbrowser/tools/regenerate.sh, which")
    header.append(" * pins the files' URLs and SHA-256.")
    header.append(" *")
    header.append(" * From the Unicode Character Database 17.0.0 (UnicodeData.txt, PropList.txt,")
    header.append(" * DerivedCoreProperties.txt, DerivedNormalizationProps.txt,")
    header.append(" * DerivedBinaryProperties.txt, emoji-data.txt, Scripts.txt,")
    header.append(" * ScriptExtensions.txt, PropertyValueAliases.txt, emoji-sequences.txt and")
    header.append(" * emoji-zwj-sequences.txt).  Copyright (C) 1991-2026")
    header.append(" * Unicode, Inc.  Distributed under the Unicode License V3")
    header.append(" * (https://www.unicode.org/license.txt): the copyright and permission notice")
    header.append(" * appears with all copies of the data files, in")
    header.append(" * userland/base/licenses/browser/Unicode-License-V3, which is installed as")
    header.append(" * /usr/share/licenses/browser/Unicode-License-V3.")
    header.append(" *")

    def closed(license_expression):
        return header + [" * SPDX-License-Identifier: %s" % license_expression, " */", ""]

    lines = closed("Unicode-3.0")
    lines.append('#include "js/unicode-props.h"')
    lines.append("")
    lines.append("const struct js_property_range js_property_ranges[] = {")
    for ranges in pool:
        for first, last in ranges:
            lines.append("\t{ 0x%05X, 0x%05X }," % (first, last))
    lines.append("};")
    lines.append("const size_t js_property_range_count = sizeof(js_property_ranges) / sizeof(js_property_ranges[0]);")
    lines.append("")
    lines.append("const char js_property_names[] =")
    for entry, offset in zip(entries, offsets):
        lines.append('\t"%s\\0"' % entry[1])
    lines.append("\t;")
    lines.append("")
    lines.append("const struct js_property js_properties[] = {")
    for entry, offset in zip(entries, offsets):
        lines.append("\t{ %d, %d, %d, %d }," % (entry[0], offset, entry[2], entry[3]))
    lines.append("};")
    lines.append("const size_t js_property_count = sizeof(js_properties) / sizeof(js_properties[0]);")
    lines.append("")
    lines.append("const char js_string_property_names[] =")
    string_name_offsets = []
    string_blob = 0
    for name, ranges, first, count in string_properties:
        string_name_offsets.append(string_blob)
        string_blob += len(name) + 1
        lines.append('\t"%s\\0"' % name)
    lines.append("\t;")
    lines.append("")
    lines.append("const struct js_string_property js_string_properties[] = {")
    for (name, ranges, first, count), offset, (range_first, range_count) in zip(
            string_properties, string_name_offsets, string_ranges):
        lines.append("\t{ %d, %d, %d, %d, %d }," % (offset, range_first, range_count, first, count))
    lines.append("};")
    lines.append("const size_t js_string_property_count = sizeof(js_string_properties) / sizeof(js_string_properties[0]);")
    lines.append("")
    lines.append("const uint16_t js_property_string_offsets[] = {")
    for start in range(0, len(string_offsets), 12):
        lines.append("\t" + " ".join("%d," % value for value in string_offsets[start:start + 12]))
    lines.append("};")
    lines.append("")
    lines.append("const uint32_t js_property_string_points[] = {")
    for start in range(0, len(string_points), 8):
        lines.append("\t" + " ".join("0x%X," % value for value in string_points[start:start + 8]))
    lines.append("};")
    lines.append("")
    with open(output_c, "w", encoding="utf-8") as stream:
        stream.write("\n".join(lines))

    lines = closed("Zlib AND Unicode-3.0")
    lines.append("#ifndef KEILAND_BROWSER_JS_UNICODE_PROPS_H")
    lines.append("#define KEILAND_BROWSER_JS_UNICODE_PROPS_H")
    lines.append("")
    lines.append("#include <stddef.h>")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("/* The kinds of property: a binary one, and the values of General_Category, Script and Script_Extensions. */")
    lines.append("#define JS_PROPERTY_BINARY\t%dU" % KIND_BINARY)
    lines.append("#define JS_PROPERTY_GENERAL_CATEGORY\t%dU" % KIND_GC)
    lines.append("#define JS_PROPERTY_SCRIPT\t%dU" % KIND_SC)
    lines.append("#define JS_PROPERTY_SCRIPT_EXTENSIONS\t%dU" % KIND_SCX)
    lines.append("")
    lines.append("/* A range of code points, inclusive. */")
    lines.append("struct js_property_range {")
    lines.append("\tuint32_t first;")
    lines.append("\tuint32_t last;")
    lines.append("};")
    lines.append("")
    lines.append("/*")
    lines.append(" * One name (a value or an alias): its kind, its offset in js_property_names, and the")
    lines.append(" * ranges of the set it names (a slice of js_property_ranges).  The names are sorted")
    lines.append(" * by kind, then by name (strcmp).")
    lines.append(" */")
    lines.append("struct js_property {")
    lines.append("\tuint32_t kind;")
    lines.append("\tuint32_t name;")
    lines.append("\tuint32_t first;")
    lines.append("\tuint32_t count;")
    lines.append("};")
    lines.append("")
    lines.append("extern const struct js_property_range js_property_ranges[];")
    lines.append("extern const size_t js_property_range_count;")
    lines.append("extern const char js_property_names[];")
    lines.append("extern const struct js_property js_properties[];")
    lines.append("extern const size_t js_property_count;")
    lines.append("")
    lines.append("/*")
    lines.append(" * A property of strings (of the v flag): its name's offset in js_string_property_names, the")
    lines.append(" * ranges of its one-code-point members (a slice of js_property_ranges) and its strings of")
    lines.append(" * two or more code points (a run of the strings of js_property_string_offsets: the string")
    lines.append(" * i is the points from the offset i to the offset i + 1 of js_property_string_points).")
    lines.append(" * The properties are sorted by name (strcmp).")
    lines.append(" */")
    lines.append("struct js_string_property {")
    lines.append("\tuint32_t name;")
    lines.append("\tuint32_t range_first;")
    lines.append("\tuint32_t range_count;")
    lines.append("\tuint32_t string_first;")
    lines.append("\tuint32_t string_count;")
    lines.append("};")
    lines.append("")
    lines.append("extern const char js_string_property_names[];")
    lines.append("extern const struct js_string_property js_string_properties[];")
    lines.append("extern const size_t js_string_property_count;")
    lines.append("extern const uint16_t js_property_string_offsets[];")
    lines.append("extern const uint32_t js_property_string_points[];")
    lines.append("")
    lines.append("#endif")
    lines.append("")
    with open(output_h, "w", encoding="utf-8") as stream:
        stream.write("\n".join(lines))


if __name__ == "__main__":
    main()
