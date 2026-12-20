#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Generates the expected values for the integer runtime's host test.

Every expected value is computed here with Python's arbitrary precision
integers from the arithmetic rules of C17 (6.5.5 multiplicative operators,
6.5.7 bitwise shifts) and from the choices the runtime documents for what C
leaves undefined:

  * unsigned division by zero: quotient with every bit set, remainder the
    dividend; signed division by zero: quotient -1, remainder the dividend;
  * the most negative value divided by -1: the most negative value, remainder 0;
  * a shift count of the width or more: 0, or the sign for an arithmetic right
    shift;
  * counting the leading or trailing zeros of 0 gives the width, and the
    one-based index of the lowest set bit of 0 is 0.

Each output line is `function input... expected...` in hexadecimal.

Usage:
  gen-vectors.py [--random N] [--seed S] OUTPUT   write the table
  gen-vectors.py [--random N] [--seed S] --check FILE   regenerate and compare
"""

import random
import sys

DEFAULT_RANDOM = 1000
DEFAULT_SEED = 20261221

SUFFIX = {32: "si", 64: "di", 128: "ti"}


def mask(width):
    return (1 << width) - 1


def to_signed(value, width):
    value &= mask(width)
    if value >> (width - 1):
        return value - (1 << width)
    return value


def from_signed(value, width):
    return value & mask(width)


def signed_range(width):
    return -(1 << (width - 1)), (1 << (width - 1)) - 1


def trunc_divmod(numerator, denominator):
    """C17 6.5.5: the quotient is truncated toward zero, and a == (a/b)*b + a%b."""
    quotient = abs(numerator) // abs(denominator)
    if (numerator < 0) != (denominator < 0):
        quotient = -quotient
    remainder = numerator - quotient * denominator
    return quotient, remainder


def unsigned_divmod(a, b, width):
    if b == 0:
        return mask(width), a
    return a // b, a % b


def signed_divmod(a, b, width):
    sa = to_signed(a, width)
    sb = to_signed(b, width)
    if sb == 0:
        return from_signed(-1, width), a
    quotient, remainder = trunc_divmod(sa, sb)
    # The most negative value divided by -1 does not fit: it wraps to itself.
    return from_signed(quotient, width), from_signed(remainder, width)


def count_leading_zeros(value, width):
    return width - value.bit_length()


def count_trailing_zeros(value, width):
    if value == 0:
        return width
    return (value & -value).bit_length() - 1


def first_set_bit(value, width):
    if value == 0:
        return 0
    return count_trailing_zeros(value, width) + 1


def popcount(value, width):
    return bin(value).count("1")


def parity(value, width):
    return popcount(value, width) & 1


def byte_swap(value, width):
    return int.from_bytes(value.to_bytes(width // 8, "little"), "big")


def shift_left(value, count, width):
    if count >= width:
        return 0
    return (value << count) & mask(width)


def shift_right_logical(value, count, width):
    if count >= width:
        return 0
    return value >> count


def shift_right_arithmetic(value, count, width):
    if count >= width:
        count = width - 1
    return from_signed(to_signed(value, width) >> count, width)


def compare(a, b):
    if a < b:
        return 0
    if a == b:
        return 1
    return 2


def boundary_values(width):
    """Values near the edges of the width, the sign boundary and the halves."""
    top = mask(width)
    sign = 1 << (width - 1)
    half = 1 << (width // 2)
    quarter3 = 1 << (3 * width // 4)
    values = set()
    for base in (0, 1, 2, 3, 10, top, top - 1, top - 2, sign, sign - 1,
                 sign + 1, sign - 2, half - 1, half, half + 1, quarter3,
                 quarter3 - 1, top ^ (half - 1), top - half, 0x7F, 0x80,
                 0xFF, 0x100, 0xFFFF, 0x10000):
        values.add(base & top)
    return sorted(values)


def random_value(rng, width):
    """A random value whose number of significant bits is itself random."""
    bits = rng.getrandbits(8) % (width + 1)
    value = 0
    if bits:
        value = rng.getrandbits(bits)
    if rng.getrandbits(1):
        value = (-value) & mask(width)
    return value


def random_count(rng, width):
    return rng.getrandbits(8) % (width + 8)


def hexs(value):
    return format(value, "x")


class Table:
    def __init__(self, count, seed):
        self.random_count = count
        self.rng = random.Random(seed)
        self.lines = []

    def emit(self, name, inputs, outputs):
        fields = [name]
        fields.extend(hexs(value) for value in inputs)
        fields.extend(hexs(value) for value in outputs)
        self.lines.append(" ".join(fields))

    def pairs(self, width):
        values = boundary_values(width)
        for a in values:
            for b in values:
                yield a, b
        for _ in range(self.random_count):
            yield random_value(self.rng, width), random_value(self.rng, width)

    def singles(self, width):
        for a in boundary_values(width):
            yield a
        for _ in range(self.random_count):
            yield random_value(self.rng, width)

    def shift_pairs(self, width):
        for a in boundary_values(width):
            for count in sorted({0, 1, 2, 7, width // 2 - 1, width // 2,
                                 width // 2 + 1, width - 1, width, width + 1,
                                 width + 63}):
                yield a, count
        for _ in range(self.random_count):
            yield random_value(self.rng, width), random_count(self.rng, width)

    def binary(self, name, width, function):
        for a, b in self.pairs(width):
            self.emit(name, (a, b), (function(a, b, width),))

    def divmod(self, name, width, function):
        for a, b in self.pairs(width):
            q, r = function(a, b, width)
            self.emit(name, (a, b), (q, r))

    def quotient(self, name, width, function):
        for a, b in self.pairs(width):
            self.emit(name, (a, b), (function(a, b, width)[0],))

    def remainder(self, name, width, function):
        for a, b in self.pairs(width):
            self.emit(name, (a, b), (function(a, b, width)[1],))

    def unary(self, name, width, function):
        for a in self.singles(width):
            self.emit(name, (a,), (function(a, width),))

    def shift(self, name, width, function):
        for a, count in self.shift_pairs(width):
            self.emit(name, (a, count), (function(a, count, width),))

    def mulo(self, name, width):
        low, high = signed_range(width)
        for a, b in self.pairs(width):
            product = to_signed(a, width) * to_signed(b, width)
            overflow = 0
            if product < low or product > high:
                overflow = 1
            self.emit(name, (a, b), (from_signed(product, width), overflow))

    def compare_pair(self, name, width, signed):
        for a, b in self.pairs(width):
            if signed:
                self.emit(name, (a, b), (compare(to_signed(a, width), to_signed(b, width)),))
            else:
                self.emit(name, (a, b), (compare(a, b),))

    def trapv_binary(self, name, width, operation):
        low, high = signed_range(width)
        for a, b in self.pairs(width):
            result = operation(to_signed(a, width), to_signed(b, width))
            if low <= result <= high:
                self.emit(name, (a, b), (from_signed(result, width),))

    def trapv_unary(self, name, width, operation):
        low, high = signed_range(width)
        for a in self.singles(width):
            result = operation(to_signed(a, width))
            if low <= result <= high:
                self.emit(name, (a,), (from_signed(result, width),))


def build(count, seed):
    table = Table(count, seed)
    for width in (32, 64, 128):
        s = SUFFIX[width]

        table.quotient("__div%s3" % s, width, signed_divmod)
        table.quotient("__udiv%s3" % s, width, unsigned_divmod)
        table.remainder("__mod%s3" % s, width, signed_divmod)
        table.remainder("__umod%s3" % s, width, unsigned_divmod)
        table.divmod("__divmod%s4" % s, width, signed_divmod)
        table.divmod("__udivmod%s4" % s, width, unsigned_divmod)
        table.mulo("__mulo%s4" % s, width)
        if width != 32:
            table.binary("__mul%s3" % s, width,
                         lambda a, b, w: (a * b) & mask(w))
            table.shift("__ashl%s3" % s, width, shift_left)
            table.shift("__ashr%s3" % s, width, shift_right_arithmetic)
            table.shift("__lshr%s3" % s, width, shift_right_logical)
            table.unary("__neg%s2" % s, width, lambda a, w: (-a) & mask(w))
            table.compare_pair("__cmp%s2" % s, width, True)
            table.compare_pair("__ucmp%s2" % s, width, False)
        table.unary("__clz%s2" % s, width, count_leading_zeros)
        table.unary("__ctz%s2" % s, width, count_trailing_zeros)
        table.unary("__ffs%s2" % s, width, first_set_bit)
        table.unary("__parity%s2" % s, width, parity)
        table.unary("__popcount%s2" % s, width, popcount)
        if width != 128:
            table.unary("__bswap%s2" % s, width, byte_swap)

        table.trapv_binary("__addv%s3" % s, width, lambda a, b: a + b)
        table.trapv_binary("__subv%s3" % s, width, lambda a, b: a - b)
        table.trapv_binary("__mulv%s3" % s, width, lambda a, b: a * b)
        table.trapv_unary("__negv%s2" % s, width, lambda a: -a)
        table.trapv_unary("__absv%s2" % s, width, lambda a: abs(a))
    return "\n".join(table.lines) + "\n"


def main(argv):
    count = DEFAULT_RANDOM
    seed = DEFAULT_SEED
    check = False
    path = None
    args = list(argv)
    while args:
        arg = args.pop(0)
        if arg == "--random":
            count = int(args.pop(0))
        elif arg == "--seed":
            seed = int(args.pop(0))
        elif arg == "--check":
            check = True
        else:
            path = arg
    if path is None:
        sys.stderr.write("usage: gen-vectors.py [--random N] [--seed S] [--check] FILE\n")
        return 2
    text = build(count, seed)
    if check:
        with open(path) as handle:
            existing = handle.read()
        if existing != text:
            sys.stdout.write("gen-vectors: MISMATCH %s\n" % path)
            return 1
        sys.stdout.write("gen-vectors: OK (%d lines)\n" % text.count("\n"))
        return 0
    with open(path, "w") as handle:
        handle.write(text)
    sys.stdout.write("gen-vectors: wrote %d lines to %s\n" % (text.count("\n"), path))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
