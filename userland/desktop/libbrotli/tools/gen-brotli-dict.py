#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Generates the static tables of the Brotli decoder.

  gen-brotli-dict.py RFC7932.TXT DICTIONARY.c

RFC7932.TXT is the text of RFC 7932 (Brotli Compressed Data Format),
downloaded and checked by tools/regenerate.sh; it is not kept in the source
tree, and the output (dictionary.c) is committed.  The output holds the
data of the format that cannot be computed, taken from the RFC's text:

  brotli_dictionary       Appendix A: the static dictionary (122784 bytes)
  brotli_dictionary_bits  Appendix A: NDBITS, the bit depth of the words of
                          each length
  brotli_transforms       Appendix B: the 121 word transformations

Each table is checked against the length and the CRC-32 the RFC states for it
(Appendix C); a mismatch ends the run with status 1.
"""

import re
import sys
import zlib

DICTIONARY_LENGTH = 122784
DICTIONARY_CRC = 0x5136CB04
TRANSFORMS_LENGTH = 648
TRANSFORMS_CRC = 0x3D965F81

KIND = {"Identity": 0, "FermentFirst": 1, "FermentAll": 2}
for _k in range(1, 10):
    KIND["OmitFirst%d" % _k] = 2 + _k
    KIND["OmitLast%d" % _k] = 11 + _k

# The notice at the head of the generated file, which holds the text taken from the RFC.
NOTICE = (
    " * Copyright (c) 2016 IETF Trust and the persons identified as the\n"
    " * document authors.  All rights reserved.\n"
    " * Code Components extracted from the RFC are under the Simplified BSD License:\n"
    " * its text is in userland/desktop/libbrotli/RFC7932-BSD-2-Clause, which is\n"
    " * installed as /usr/share/licenses/libbrotli/RFC7932-BSD-2-Clause.\n"
)


def fail(message):
    sys.stderr.write("gen-brotli-dict: %s\n" % message)
    sys.exit(1)


def read_dictionary(lines):
    """The bytes of Appendix A: its 64-digit hexadecimal lines, in order."""
    start = None
    for index, line in enumerate(lines):
        if line.startswith("Appendix A."):
            start = index
    if start is None:
        fail("Appendix A not found")
    pattern = re.compile(r"^ {6}([0-9a-f]{2,64})$")
    text = []
    for line in lines[start:]:
        if line.startswith("Appendix B."):
            break
        match = pattern.match(line)
        if match:
            text.append(match.group(1))
    data = bytes.fromhex("".join(text))
    if len(data) != DICTIONARY_LENGTH:
        fail("dictionary has %d bytes, not %d" % (len(data), DICTIONARY_LENGTH))
    if zlib.crc32(data) != DICTIONARY_CRC:
        fail("dictionary CRC-32 is 0x%08x" % zlib.crc32(data))
    return data


def read_ndbits(lines):
    """NDBITS: the 25 numbers after "NDBITS :=" in Appendix A."""
    for index, line in enumerate(lines):
        if line.strip().startswith("NDBITS :="):
            text = line.split(":=")[1]
            for more in lines[index + 1:index + 4]:
                text += more
            numbers = [int(n) for n in re.findall(r"\d+", text)][:25]
            if len(numbers) != 25:
                fail("NDBITS has %d numbers" % len(numbers))
            return numbers
    fail("NDBITS not found")


def check_dictionary_size(ndbits, data):
    """The words' sizes must add up to the dictionary's size."""
    total = 0
    for length in range(4, 25):
        total += length << ndbits[length]
    if total != len(data):
        fail("NDBITS describe %d bytes, not %d" % (total, len(data)))


def read_c_string(literal):
    """The bytes of a C string literal, with its escapes read as Latin-1."""
    body = literal[1:-1]
    out = bytearray()
    index = 0
    while index < len(body):
        char = body[index]
        if char != "\\":
            out.append(ord(char))
            index += 1
            continue
        escape = body[index + 1]
        if escape == "x":
            out.append(int(body[index + 2:index + 4], 16))
            index += 4
        elif escape == "n":
            out.append(10)
            index += 2
        elif escape == "t":
            out.append(9)
            index += 2
        elif escape in "\"'\\":
            out.append(ord(escape))
            index += 2
        else:
            fail("unknown escape \\%s" % escape)
    return bytes(out)


def read_transforms(lines):
    """The 121 rows of Appendix B: prefix, elementary transform, suffix."""
    start = None
    for index, line in enumerate(lines):
        if line.startswith("Appendix B."):
            start = index
    if start is None:
        fail("Appendix B not found")
    string = r'("(?:[^"\\]|\\.)*")'
    pattern = re.compile(r"^\s+(\d+)\s+" + string + r"\s+(\w+)\s+" + string + r"\s*$")
    rows = []
    for line in lines[start:]:
        match = pattern.match(line)
        if match is None:
            continue
        number = int(match.group(1))
        if number != len(rows):
            fail("transform %d out of order" % number)
        if match.group(3) not in KIND:
            fail("unknown transform %s" % match.group(3))
        rows.append((read_c_string(match.group(2)), KIND[match.group(3)], read_c_string(match.group(4))))
    if len(rows) != 121:
        fail("%d transforms, not 121" % len(rows))
    serial = bytearray()
    for prefix, kind, suffix in rows:
        serial += prefix + b"\0" + bytes([kind]) + suffix + b"\0"
    if len(serial) != TRANSFORMS_LENGTH:
        fail("transforms serialise to %d bytes, not %d" % (len(serial), TRANSFORMS_LENGTH))
    if zlib.crc32(bytes(serial)) != TRANSFORMS_CRC:
        fail("transforms CRC-32 is 0x%08x" % zlib.crc32(bytes(serial)))
    return rows


def c_bytes(data):
    """Rows of 16 bytes, as the body of a C array initializer."""
    rows = []
    for offset in range(0, len(data), 16):
        rows.append("\t" + ", ".join("0x%02x" % b for b in data[offset:offset + 16]) + ",")
    return "\n".join(rows)


def c_string(data):
    """A C string literal of the bytes, every byte that is not plain as an octal escape."""
    out = ""
    for byte in data:
        char = chr(byte)
        if char == '"' or char == "\\":
            out += "\\" + char
        elif 0x20 <= byte < 0x7F and char != "?":
            out += char
        else:
            out += "\\%03o" % byte
    return '(const unsigned char *)"' + out + '"'


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: gen-brotli-dict.py RFC7932.TXT DICTIONARY.c\n")
        return 2
    with open(sys.argv[1], encoding="latin-1") as stream:
        lines = stream.read().split("\n")
    dictionary = read_dictionary(lines)
    ndbits = read_ndbits(lines)
    check_dictionary_size(ndbits, dictionary)
    transforms = read_transforms(lines)

    out = []
    out.append("/*\n"
               " * Generated by userland/desktop/libbrotli/tools/gen-brotli-dict.py; do not edit.\n"
               " * Regenerate with userland/desktop/libbrotli/tools/regenerate.sh, which\n"
               " * pins the RFC's URL and SHA-256.\n"
               " *\n"
               " * The static dictionary (Appendix A) and the word transformations\n"
               " * (Appendix B) of RFC 7932, Brotli Compressed Data Format.\n"
               + NOTICE +
               " */\n\n"
               '#include "brotli.h"\n')
    out.append("\n/* The static dictionary: every word of every length, one length after another (RFC 7932 Appendix A). */\n")
    out.append("const unsigned char brotli_dictionary[%d] = {\n%s\n};\n" % (DICTIONARY_LENGTH, c_bytes(dictionary)))
    out.append("\n/* How many bits of a word number choose a word of each length: 2 to the power is the number of words (Appendix A). */\n")
    out.append("const unsigned char brotli_dictionary_bits[25] = {\n%s\n};\n" % c_bytes(bytes(ndbits)))
    out.append("\n/* The 121 word transformations: a prefix, an elementary transform and a suffix (Appendix B). */\n")
    out.append("const struct brotli_transform brotli_transforms[121] = {\n")
    for prefix, kind, suffix in transforms:
        out.append("\t{ %s, %d, %d, %s, %d },\n" % (c_string(prefix), len(prefix), kind, c_string(suffix), len(suffix)))
    out.append("};\n")
    with open(sys.argv[2], "w", encoding="ascii") as stream:
        stream.write("".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
