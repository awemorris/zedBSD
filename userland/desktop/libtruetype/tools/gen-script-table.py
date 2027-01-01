#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes script-table.inc: for each range of code points, the one font of
signs and other scripts that truetype_script_last looks in.

  gen-script-table.py            write userland/desktop/libtruetype/script-table.inc
  gen-script-table.py --check    write nothing; compare it with the committed one

The ranges come from the character maps of the fonts under
userland/desktop/fonts, read with fontTools.  A code point several of the
fonts have is given to the first of them in FONTS, except that the
mathematical alphanumeric symbols go to Noto Sans Math and the Latin,
phonetic and combining blocks to Noto Sans (the forms a text's own letters
take).  A code point none of the fonts has is in no range, so that no font
is opened for it.  Code points below U+00A0 (ASCII and the controls) are
left out: every font a program starts with has them.  So are the blocks of
the scripts truetype_script_of gives a font of their own: that font alone
speaks for them.  The output is
committed; the build does not run this script.

--check exits 0 if the file is as the script would write it, 1 if it differs.
"""

import os
import sys

from fontTools.ttLib import TTFont

LIBTRUETYPE = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
FONTS_DIR = os.path.abspath(os.path.join(LIBTRUETYPE, "..", "fonts"))
OUTPUT = os.path.join(LIBTRUETYPE, "script-table.inc")

# The fonts in the order a code point several have is given: its enum name in truetype.h and its file.
FONTS = [
    ("TRUETYPE_SCRIPT_SYMBOLS2", "noto-sans-symbols2/NotoSansSymbols2-Regular.ttf"),
    ("TRUETYPE_SCRIPT_SYMBOLS", "noto-sans-symbols/NotoSansSymbols-Regular.ttf"),
    ("TRUETYPE_SCRIPT_MATH", "noto-sans-math/NotoSansMath-Regular.ttf"),
    ("TRUETYPE_SCRIPT_LATIN", "noto-sans/NotoSans-Regular.ttf"),
    ("TRUETYPE_SCRIPT_YI", "noto-sans-yi/NotoSansYi-Regular.ttf"),
    ("TRUETYPE_SCRIPT_DEVANAGARI", "noto-sans-devanagari/NotoSansDevanagari-Regular.ttf"),
    ("TRUETYPE_SCRIPT_BENGALI", "noto-sans-bengali/NotoSansBengali-Regular.ttf"),
    ("TRUETYPE_SCRIPT_KANNADA", "noto-sans-kannada/NotoSansKannada-Regular.ttf"),
    ("TRUETYPE_SCRIPT_CANADIAN", "noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TIBETAN", "noto-serif-tibetan/NotoSerifTibetan-Regular.ttf"),
    ("TRUETYPE_SCRIPT_ARMENIAN", "noto-sans-armenian/NotoSansArmenian-Regular.ttf"),
    ("TRUETYPE_SCRIPT_GEORGIAN", "noto-sans-georgian/NotoSansGeorgian-Regular.ttf"),
    ("TRUETYPE_SCRIPT_ETHIOPIC", "noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf"),
    ("TRUETYPE_SCRIPT_LAO", "noto-sans-lao/NotoSansLao-Regular.ttf"),
    ("TRUETYPE_SCRIPT_THAANA", "noto-sans-thaana/NotoSansThaana-Regular.ttf"),
    ("TRUETYPE_SCRIPT_CHAM", "noto-sans-cham/NotoSansCham-Regular.ttf"),
    ("TRUETYPE_SCRIPT_BATAK", "noto-sans-batak/NotoSansBatak-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TAI_VIET", "noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TAI_LE", "noto-sans-tai-le/NotoSansTaiLe-Regular.ttf"),
    ("TRUETYPE_SCRIPT_VAI", "noto-sans-vai/NotoSansVai-Regular.ttf"),
    ("TRUETYPE_SCRIPT_LINEAR_A", "noto-sans-linear-a/NotoSansLinearA-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TAGBANWA", "noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf"),
    ("TRUETYPE_SCRIPT_LEPCHA", "noto-sans-lepcha/NotoSansLepcha-Regular.ttf"),
    ("TRUETYPE_SCRIPT_PAHLAVI", "noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf"),
    ("TRUETYPE_SCRIPT_BALINESE", "noto-sans-balinese/NotoSansBalinese-Regular.ttf"),
    ("TRUETYPE_SCRIPT_EGYPTIAN", "noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TAMIL", "noto-sans-tamil/NotoSansTamil-Regular.ttf"),
    ("TRUETYPE_SCRIPT_TELUGU", "noto-sans-telugu/NotoSansTelugu-Regular.ttf"),
    ("TRUETYPE_SCRIPT_GUJARATI", "noto-sans-gujarati/NotoSansGujarati-Regular.ttf"),
    ("TRUETYPE_SCRIPT_GURMUKHI", "noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf"),
    ("TRUETYPE_SCRIPT_MALAYALAM", "noto-sans-malayalam/NotoSansMalayalam-Regular.ttf"),
    ("TRUETYPE_SCRIPT_SINHALA", "noto-sans-sinhala/NotoSansSinhala-Regular.ttf"),
    ("TRUETYPE_SCRIPT_ORIYA", "noto-sans-oriya/NotoSansOriya-Regular.ttf"),
]

# The blocks that go to one font whatever else has them (the font's enum name, first and last code point).
OVERRIDES = [
    # The Mathematical Alphanumeric Symbols.
    ("TRUETYPE_SCRIPT_MATH", 0x1D400, 0x1D7FF),
    # Latin, IPA, the modifier letters and the combining diacritical marks.
    ("TRUETYPE_SCRIPT_LATIN", 0x00A0, 0x036F),
    # Combining Diacritical Marks Extended.
    ("TRUETYPE_SCRIPT_LATIN", 0x1AB0, 0x1AFF),
    # The phonetic extensions, the combining marks supplement and Latin Extended Additional.
    ("TRUETYPE_SCRIPT_LATIN", 0x1D00, 0x1EFF),
    # Latin Extended-C.
    ("TRUETYPE_SCRIPT_LATIN", 0x2C60, 0x2C7F),
    # Latin Extended-D.
    ("TRUETYPE_SCRIPT_LATIN", 0xA720, 0xA7FF),
    # Latin Extended-E.
    ("TRUETYPE_SCRIPT_LATIN", 0xAB30, 0xAB6F),
    # Combining Half Marks.
    ("TRUETYPE_SCRIPT_LATIN", 0xFE20, 0xFE2F),
]

# The blocks of the scripts with a font of their own (truetype_script_of in script.c): no font here takes them.
OWN_SCRIPTS = [
    # Hebrew.
    (0x0590, 0x05FF), (0xFB1D, 0xFB4F),
    # Arabic.
    (0x0600, 0x06FF), (0x0750, 0x077F), (0x0870, 0x08FF), (0xFB50, 0xFDFF), (0xFE70, 0xFEFE),
    # Thai.
    (0x0E00, 0x0E7F),
    # Hangul.
    (0x1100, 0x11FF), (0x3130, 0x318F), (0x3200, 0x321E), (0x3260, 0x327E), (0xA960, 0xA97F), (0xAC00, 0xD7A3),
    (0xD7B0, 0xD7FF),
]

# The first code point a range may hold.
FIRST = 0x00A0

HEADER = """/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ranges of code points of the fonts of signs and other scripts, sorted
 * and not overlapping (truetype_script_last).  Made by
 * tools/gen-script-table.py from the fonts' character maps; do not edit.
 */

"""


def owners():
    """Gives each code point some font has the enum name of its font."""
    covered = {}
    for name, path in FONTS:
        covered[name] = set(TTFont(os.path.join(FONTS_DIR, path)).getBestCmap())

    # The last of the list first, so that an earlier font takes a code point over.
    owner = {}
    for name, _ in reversed(FONTS):
        for code_point in covered[name]:
            owner[code_point] = name

    # The blocks a font takes over when it has the code point.
    for name, first, last in OVERRIDES:
        for code_point in range(first, last + 1):
            if code_point in covered[name]:
                owner[code_point] = name

    return {code_point: name for code_point, name in owner.items()
            if code_point >= FIRST and not own_script(code_point)}


def own_script(code_point):
    """Whether truetype_script_of gives the code point's script a font of its own."""
    return any(first <= code_point <= last for first, last in OWN_SCRIPTS)


def ranges(owner):
    """Joins the code points of one font that follow each other."""
    result = []
    for code_point in sorted(owner):
        name = owner[code_point]
        if result and result[-1][2] == name and result[-1][1] + 1 == code_point:
            result[-1][1] = code_point
        else:
            result.append([code_point, code_point, name])
    return result


def table():
    """The text of script-table.inc."""
    lines = ["static const struct script_range script_ranges[] = {"]
    for first, last, name in ranges(owners()):
        lines.append("\t{ 0x%05xU, 0x%05xU, %s }," % (first, last, name))
    lines.append("};")
    return HEADER + "\n".join(lines) + "\n"


def main(arguments):
    text = table()
    if arguments == ["--check"]:
        with open(OUTPUT, "r", encoding="utf-8") as current:
            if current.read() == text:
                return 0
        sys.stderr.write("gen-script-table: script-table.inc differs from the fonts\n")
        return 1
    with open(OUTPUT, "w", encoding="utf-8") as current:
        current.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
