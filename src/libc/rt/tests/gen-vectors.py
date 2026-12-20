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

The conversion table (a file named vectors-conv*) holds the conversions
between 64-bit and 128-bit integers and the three binary floating-point
formats.  The expected values come from exact rational arithmetic and the
rules of IEEE 754-2019:

  * an integer converts to the nearest representable value, a tie going to
    the one with an even last significand bit (4.3.1), and an integer too
    large for binary32 rounds to infinity;
  * a floating-point value converts to an integer with its fraction cut off
    toward zero (5.4.1); a value outside the range of the integer gives the
    nearest end of the range, a NaN gives 0, and an unsigned result of a
    negative value is 0;
  * an x87 extended value is a sign bit, a 15-bit exponent with bias 16383
    and a 64-bit significand with its leading bit stored (Intel SDM Vol. 1
    4.2.2, 8.2); a pattern with a stored exponent that is neither 0 nor
    32767 and a clear leading bit, or with stored exponent 32767 and a clear
    leading bit, is read as a NaN.

A floating-point value in the table is its bit pattern: 8, 16 or 20
hexadecimal digits for binary32, binary64 and x87 (sign and exponent in the
digits above the 64-bit significand).

Usage:
  gen-vectors.py [--random N] [--seed S] OUTPUT   write the table
  gen-vectors.py [--random N] [--seed S] --check FILE   regenerate and compare

The table is chosen by the file name: vectors-conv* is the conversion table,
anything else the integer table.
"""

import math
import os
import random
import sys
from fractions import Fraction

DEFAULT_RANDOM = 1000
DEFAULT_RANDOM_CONV = 10000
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


# Floating-point formats: (name, significand bits with the leading bit, exponent bits).
BINARY32 = ("binary32", 24, 8)
BINARY64 = ("binary64", 53, 11)
X87 = ("x87", 64, 15)


def format_bias(fmt):
    return (1 << (fmt[2] - 1)) - 1


def format_bits(fmt):
    """The width of the bit pattern as the table writes it."""
    if fmt is X87:
        return 80
    return 1 + fmt[2] + fmt[1] - 1


def encode_float(fmt, negative, exponent, fraction):
    """The bit pattern of a finite value with the unbiased exponent and the fraction field.

    For x87 the fraction field is the 63 bits below the stored leading bit.
    """
    _, precision, exponent_bits = fmt
    stored = exponent + format_bias(fmt)
    if fmt is X87:
        significand = (1 << 63) | fraction
        return (negative << 79) | (stored << 64) | significand
    return (negative << (precision - 1 + exponent_bits)) | (stored << (precision - 1)) | fraction


def encode_special(fmt, negative, stored, fraction, leading=1):
    """A pattern with an arbitrary stored exponent, for zeros, subnormals, infinities and NaNs."""
    _, precision, exponent_bits = fmt
    if fmt is X87:
        return (negative << 79) | (stored << 64) | (leading << 63) | fraction
    return (negative << (precision - 1 + exponent_bits)) | (stored << (precision - 1)) | fraction


def decode_float(fmt, bits):
    """Returns ("nan", None, None), ("inf", negative, None) or ("num", negative, Fraction)."""
    _, precision, exponent_bits = fmt
    bias = format_bias(fmt)
    maximum = (1 << exponent_bits) - 1
    if fmt is X87:
        negative = (bits >> 79) & 1
        stored = (bits >> 64) & maximum
        significand = bits & ((1 << 64) - 1)
        leading = significand >> 63
        if stored == maximum:
            if leading == 1 and (significand & ((1 << 63) - 1)) == 0:
                return ("inf", negative, None)
            return ("nan", None, None)
        if stored == 0:
            # Zeros and subnormals: the value is a tiny multiple of 2^(1 - bias - 63).
            return ("num", negative, Fraction(significand) * Fraction(2) ** (1 - bias - 63))
        if leading == 0:
            return ("nan", None, None)
        return ("num", negative, Fraction(significand) * Fraction(2) ** (stored - bias - 63))
    fraction_bits = precision - 1
    negative = (bits >> (fraction_bits + exponent_bits)) & 1
    stored = (bits >> fraction_bits) & maximum
    fraction = bits & ((1 << fraction_bits) - 1)
    if stored == maximum:
        if fraction == 0:
            return ("inf", negative, None)
        return ("nan", None, None)
    if stored == 0:
        return ("num", negative, Fraction(fraction) * Fraction(2) ** (1 - bias - fraction_bits))
    significand = fraction | (1 << fraction_bits)
    return ("num", negative, Fraction(significand) * Fraction(2) ** (stored - bias - fraction_bits))


def round_integer_to_float(fmt, negative, magnitude):
    """The bit pattern of the nearest value to +-magnitude, a tie going to an even significand."""
    _, precision, exponent_bits = fmt
    if magnitude == 0:
        return 0
    top = magnitude.bit_length() - 1
    if top < precision:
        significand = magnitude << (precision - 1 - top)
        exponent = top
    else:
        # The magnitude in units of the last place of the result, as an exact fraction.
        scale = Fraction(1, 1 << (top - (precision - 1)))
        units = Fraction(magnitude) * scale
        floor = units.numerator // units.denominator
        rest = units - floor
        if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and floor % 2 == 1):
            floor += 1
        significand = floor
        exponent = top
        if significand == 1 << precision:
            significand >>= 1
            exponent += 1
    maximum = (1 << exponent_bits) - 1
    stored = exponent + format_bias(fmt)
    if stored >= maximum:
        # Too large: infinity.
        return encode_special(fmt, negative, maximum, 0)
    fraction = significand & ((1 << (precision - 1)) - 1)
    if fmt is X87:
        fraction = significand & ((1 << 63) - 1)
    return encode_float(fmt, negative, exponent, fraction)


def float_to_integer(fmt, bits, width, signed):
    """The integer result of the conversion, as an unsigned pattern of the width."""
    kind, negative, value = decode_float(fmt, bits)
    if signed:
        low, high = -(1 << (width - 1)), (1 << (width - 1)) - 1
    else:
        low, high = 0, (1 << width) - 1
    if kind == "nan":
        return 0
    if kind == "inf":
        return (low if negative else high) & mask(width)
    magnitude = math.floor(abs(value))
    result = -magnitude if negative else magnitude
    result = max(low, min(high, result))
    return result & mask(width)


class ConvTable:
    def __init__(self, count, seed):
        self.count = count
        self.rng = random.Random(seed)
        self.lines = []

    def emit(self, name, inputs, outputs):
        fields = [name]
        fields.extend(hexs(value) for value in inputs)
        fields.extend(hexs(value) for value in outputs)
        self.lines.append(" ".join(fields))

    def integer_inputs(self, width):
        """Integers around the edges of the width, the rounding points of each format and random ones."""
        top = mask(width)
        values = set()
        for base in (0, 1, 2, 3, 5, top, top - 1, 1 << (width - 1), (1 << (width - 1)) - 1,
                     (1 << (width - 1)) + 1, (1 << (width - 1)) - 2):
            values.add(base & top)
        for k in range(width):
            for delta in (-1, 0, 1):
                values.add(((1 << k) + delta) & top)
                values.add(((-(1 << k)) + delta) & top)
        # Rounding points: for each precision, a significand with a pattern, then the bits below
        # it at one half less one, exactly one half, one half plus one, with the kept bit odd and even.
        for precision in (24, 53, 64):
            for length in range(precision + 1, width + 1):
                drop = length - precision
                for pattern in (1 << (precision - 1), (1 << precision) - 1, (1 << (precision - 1)) | 1,
                                (1 << (precision - 1)) | 0x5555555555555555 & ((1 << (precision - 1)) - 1)):
                    kept = pattern << drop
                    half = 1 << (drop - 1)
                    for below in (0, 1, half - 1, half, half + 1, (1 << drop) - 1):
                        values.add((kept | below) & top)
                        values.add((-(kept | below)) & top)
        # The edge of binary32's range: 2^128 - 2^103 is the midpoint below 2^128.
        if width == 128:
            for delta in (-2, -1, 0, 1, 2):
                values.add(((1 << 128) - (1 << 103) + delta) & top)
        out = sorted(values)
        for _ in range(self.count):
            bits = self.rng.getrandbits(8) % (width + 1)
            value = self.rng.getrandbits(bits) if bits else 0
            if self.rng.getrandbits(1):
                value = (-value) & top
            out.append(value)
        return out

    def to_float(self, name, width, signed, fmt):
        for value in self.integer_inputs(width):
            if signed:
                signed_value = to_signed(value, width)
                negative = 1 if signed_value < 0 else 0
                magnitude = abs(signed_value)
            else:
                negative = 0
                magnitude = value
            self.emit(name, (value,), (round_integer_to_float(fmt, negative, magnitude),))

    def float_inputs(self, fmt, width):
        """Bit patterns around every exponent that matters for an integer of the width, and special ones."""
        _, precision, exponent_bits = fmt
        fraction_bits = precision - 1
        if fmt is X87:
            fraction_bits = 63
        maximum = (1 << exponent_bits) - 1
        bias = format_bias(fmt)
        fractions = {0, 1, (1 << fraction_bits) - 1, 1 << (fraction_bits - 1),
                     (1 << (fraction_bits - 1)) - 1, (1 << (fraction_bits - 1)) + 1,
                     0x5555555555555555 & ((1 << fraction_bits) - 1),
                     0x2AAAAAAAAAAAAAAA & ((1 << fraction_bits) - 1)}
        values = []
        for exponent in range(-3, width + 4):
            if exponent + bias <= 0 or exponent + bias >= maximum:
                continue
            for negative in (0, 1):
                for fraction in sorted(fractions):
                    values.append(encode_float(fmt, negative, exponent, fraction))
        for negative in (0, 1):
            # Zeros, the smallest and largest subnormals, the smallest normal, and the largest finite value.
            for fraction in (0, 1, (1 << fraction_bits) - 1):
                values.append(encode_special(fmt, negative, 0, fraction, 0))
            values.append(encode_float(fmt, negative, 1 - bias, 0))
            values.append(encode_float(fmt, negative, maximum - 1 - bias, (1 << fraction_bits) - 1))
            values.append(encode_special(fmt, negative, maximum, 0))
            for fraction in (1, 2, (1 << fraction_bits) - 1, 1 << (fraction_bits - 1)):
                values.append(encode_special(fmt, negative, maximum, fraction))
            if fmt is X87:
                # Patterns the format does not define: unnormal numbers, a pseudo-infinity, pseudo-NaNs.
                for stored in (1, 63, bias, bias + 70, maximum - 1, maximum):
                    for fraction in (0, 1, (1 << 63) - 1):
                        values.append(encode_special(fmt, negative, stored, fraction, 0))
                # A pseudo-denormal: a zero exponent with the leading bit set.
                for fraction in (0, 1, (1 << 63) - 1):
                    values.append(encode_special(fmt, negative, 0, fraction, 1))
        # Random values: a random exponent near the range, a random fraction, and a random sign.
        for _ in range(self.count):
            exponent = self.rng.randrange(-2, width + 4)
            stored = exponent + bias
            negative = self.rng.getrandbits(1)
            fraction = self.rng.getrandbits(fraction_bits)
            if 0 < stored < maximum:
                values.append(encode_float(fmt, negative, exponent, fraction))
        return values

    def from_float(self, name, fmt, width, signed):
        for bits in self.float_inputs(fmt, width):
            self.emit(name, (bits,), (float_to_integer(fmt, bits, width, signed),))


def build_conv(count, seed):
    table = ConvTable(count, seed)
    table.to_float("__floattisf", 128, True, BINARY32)
    table.to_float("__floattidf", 128, True, BINARY64)
    table.to_float("__floatuntisf", 128, False, BINARY32)
    table.to_float("__floatuntidf", 128, False, BINARY64)
    table.to_float("__floatdixf", 64, True, X87)
    table.to_float("__floatundixf", 64, False, X87)
    table.to_float("__floattixf", 128, True, X87)
    table.to_float("__floatuntixf", 128, False, X87)
    table.from_float("__fixsfti", BINARY32, 128, True)
    table.from_float("__fixdfti", BINARY64, 128, True)
    table.from_float("__fixunssfti", BINARY32, 128, False)
    table.from_float("__fixunsdfti", BINARY64, 128, False)
    table.from_float("__fixxfdi", X87, 64, True)
    table.from_float("__fixunsxfdi", X87, 64, False)
    table.from_float("__fixunsxfsi", X87, 32, False)
    table.from_float("__fixxfti", X87, 128, True)
    table.from_float("__fixunsxfti", X87, 128, False)
    return "\n".join(table.lines) + "\n"


def main(argv):
    count = None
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
    if os.path.basename(path).startswith("vectors-conv"):
        text = build_conv(DEFAULT_RANDOM_CONV if count is None else count, seed)
    else:
        text = build(DEFAULT_RANDOM if count is None else count, seed)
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
