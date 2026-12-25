#!/usr/bin/python3
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#

"""Computes Blowfish's initial state from pi and prints or checks its C form.

The state is the first 1042 32-bit words of the binary expansion of the
fractional part of pi (B. Schneier, FSE 1993).  pi is computed here with
integers only, by Machin's formula pi = 16 arctan(1/5) - 4 arctan(1/239),
so the table depends on no other copy of the digits.

Without arguments the C definition is printed.  With --check FILE the
definition found in FILE is compared with the computed one, and the exit
status is 0 only when they are the same.
"""

import hashlib
import sys

P_WORDS = 18
BOXES = 4
BOX_WORDS = 256
WORDS = P_WORDS + BOXES * BOX_WORDS

# Extra bits below the last word, which absorb the truncation of the series.
GUARD_BITS = 96

# The line that opens the definition in the C source, and the line that ends it.
OPENING = "static const struct ssh_blowfish blowfish_initial = {\n"
CLOSING = "};\n"

# SHA-256 of all words stored big-endian, as published for the state.
STATE_SHA256 = "b5643208907b11b20e499a42187dc921f9579d28dadfccbe69a5ce232a55952f"


def arctan_reciprocal(divisor, one):
    """Returns arctan(1/divisor) scaled by one, and the number of terms used."""
    power = one // divisor
    total = 0
    denominator = 1
    sign = 1
    terms = 0
    while power:
        total += sign * (power // denominator)
        power //= divisor * divisor
        denominator += 2
        sign = -sign
        terms += 1
    return total, terms


def pi_words():
    """Returns the words of the fractional part of pi, and proves them exact."""
    one = 1 << (32 * WORDS + GUARD_BITS)
    first, first_terms = arctan_reciprocal(5, one)
    second, second_terms = arctan_reciprocal(239, one)
    fraction = 16 * first - 4 * second - 3 * one

    # Each term loses under two units in the last place; scale by the factors.
    error = 16 * 2 * (first_terms + 1) + 4 * 2 * (second_terms + 1)
    low = (fraction - error) >> GUARD_BITS
    high = (fraction + error) >> GUARD_BITS
    if low != high:
        raise SystemExit("the guard bits do not decide the last word")

    words = []
    for number in range(WORDS):
        shift = 32 * (WORDS - 1 - number)
        words.append((low >> shift) & 0xFFFFFFFF)

    data = b"".join(word.to_bytes(4, "big") for word in words)
    if hashlib.sha256(data).hexdigest() != STATE_SHA256:
        raise SystemExit("the computed state does not have the published SHA-256")
    return words


def rows(words, indent):
    """Returns the words as initializer lines of six words each."""
    lines = []
    for start in range(0, len(words), 6):
        cells = ["0x%08xU" % word for word in words[start:start + 6]]
        lines.append(indent + ", ".join(cells) + ",\n")
    lines[-1] = lines[-1].rstrip(",\n") + "\n"
    return "".join(lines)


def definition():
    """Returns the C definition of the initial state."""
    words = pi_words()
    text = OPENING
    text += "\t{\n" + rows(words[:P_WORDS], "\t\t") + "\t},\n"
    text += "\t{\n"
    for box in range(BOXES):
        start = P_WORDS + box * BOX_WORDS
        text += "\t\t{\n" + rows(words[start:start + BOX_WORDS], "\t\t\t")
        text += "\t\t},\n" if box + 1 < BOXES else "\t\t}\n"
    text += "\t}\n"
    text += CLOSING
    return text


def check(path):
    """Returns 0 when the definition in path is the computed one."""
    with open(path, "r", encoding="ascii") as stream:
        source = stream.read()
    start = source.find(OPENING)
    if start < 0:
        print("%s: the definition of the initial state is missing" % path)
        return 1
    end = source.find("\n" + CLOSING, start)
    if end < 0 or source[start:end + 1 + len(CLOSING)] != definition():
        print("%s: the initial state differs from the computed one" % path)
        return 1
    print("%s: the initial state matches (%d words)" % (path, WORDS))
    return 0


def main(arguments):
    if not arguments:
        sys.stdout.write(definition())
        return 0
    if len(arguments) == 2 and arguments[0] == "--check":
        return check(arguments[1])
    print("usage: make-pi-table.py [--check FILE]", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
