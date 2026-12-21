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

The complex table (a file named vectors-complex*) holds the product and the
quotient of two complex numbers of the three formats, and the power table (a
file named vectors-powi*) holds the raising of a number to an integer power.
Their expected values are made by carrying out the documented procedure in
exact rational arithmetic with IEEE 754-2019 rounding after every operation
(4.3.1, round to nearest, ties to even; 6.1 to 6.3 for the infinities, the NaNs
and the signs of zeros; 7.4 for the overflow to infinity):

  * the complex product and quotient follow the example functions of ISO/IEC
    9899:2018 Annex G.5.1 step by step, one rounded operation at a time, and
    each table starts with cases whose results were worked out by hand from that
    text (the recovery of infinities); the program checks that its own
    procedure gives the hand-worked results before it writes anything;
  * the power multiplies the base into the result for each set bit of the
    magnitude of the exponent, lowest bit first, squaring the base between
    bits, and takes the reciprocal for a negative exponent; an exponent of 0
    gives 1 for any base.

A NaN result is written as one quiet NaN; the test accepts any NaN for it.  A
value in these tables is the bit pattern of its format as for the conversions.

The binary128 tables (files named vectors-conv-tf*, vectors-complex-tf* and vectors-powi-tf*) hold the same
operations for the IEEE 754 binary128 format (IEEE 754-2019 3.4: a sign bit, a 15-bit exponent with bias 16383 and a
112-bit fraction below an implied leading bit; the table writes the 128-bit pattern, 32 hexadecimal digits).  The
conversions are those between 128-bit integers and binary128, and the complex product and quotient and the power use the
same procedures and roundings as for the other formats.

Usage:
  gen-vectors.py [--random N] [--seed S] OUTPUT   write the table
  gen-vectors.py [--random N] [--seed S] --check FILE   regenerate and compare

The table is chosen by the file name: vectors-conv* is the conversion table,
vectors-complex* the complex table, vectors-powi* the power table, anything else
the integer table.  A name that ends in -tf.txt selects the binary128 form of the conversion, complex or power table.
"""

import math
import os
import random
import sys
from fractions import Fraction

DEFAULT_RANDOM = 1000
DEFAULT_RANDOM_CONV = 1000
DEFAULT_RANDOM_FP = 1000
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
BINARY128 = ("binary128", 113, 15)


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
    def __init__(self, count, seed, precisions=(24, 53, 64)):
        self.count = count
        self.precisions = precisions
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
        for precision in self.precisions:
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
        if width == 128 and 24 in self.precisions:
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
        if fmt is BINARY128:
            # Patterns across the whole 112-bit fraction, not only its low 64 bits.
            fractions.add(((1 << fraction_bits) - 1) // 3)
            fractions.add(((1 << fraction_bits) - 1) // 3 * 2)
            fractions.add((1 << 64) - 1)
            fractions.add(1 << 64)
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


def build_conv_tf(count, seed):
    table = ConvTable(count, seed, precisions=(113,))
    table.to_float("__floattitf", 128, True, BINARY128)
    table.to_float("__floatuntitf", 128, False, BINARY128)
    table.from_float("__fixtfti", BINARY128, 128, True)
    table.from_float("__fixunstfti", BINARY128, 128, False)
    return "\n".join(table.lines) + "\n"


# ---------------------------------------------------------------------------
# Floating-point arithmetic: exact values with IEEE 754 rounding after each operation.
#
# A value is ("nan", negative, None), ("inf", negative, None) or ("num", negative, Fraction)
# where the Fraction is the magnitude and is exactly representable in the format; a zero is
# a "num" with magnitude 0 and keeps its sign.  The sign of a NaN only matters for a NaN that is
# an operand of the examples' copysign, so a NaN made by an operation always has sign 0.
# ---------------------------------------------------------------------------

NAN = ("nan", False, None)
POSITIVE_INFINITY = ("inf", False, None)
POSITIVE_ZERO = ("num", False, Fraction(0))
NEGATIVE_ZERO = ("num", True, Fraction(0))


def floor_log2(value):
    """The e with 2^e <= value < 2^(e+1) for a positive Fraction."""
    numerator = value.numerator
    denominator = value.denominator
    exponent = numerator.bit_length() - denominator.bit_length()
    if exponent >= 0:
        low = numerator
        high = denominator << exponent
    else:
        low = numerator << (-exponent)
        high = denominator
    if low < high:
        exponent -= 1
    return exponent


def fp_round(fmt, negative, exact):
    """Rounds the magnitude `exact` (a Fraction >= 0) to the format, ties to even; overflow gives infinity."""
    _, precision, _ = fmt
    bias = format_bias(fmt)
    if exact == 0:
        return ("num", negative, Fraction(0))
    smallest_exponent = 1 - bias
    largest_exponent = bias
    exponent = floor_log2(exact)
    if exponent < smallest_exponent:
        exponent = smallest_exponent
    quantum_exponent = exponent - (precision - 1)
    scaled = exact / (Fraction(2) ** quantum_exponent)
    whole = scaled.numerator // scaled.denominator
    rest = scaled - whole
    if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and whole % 2 == 1):
        whole += 1
    result = Fraction(whole) * (Fraction(2) ** quantum_exponent)
    if result >= Fraction(2) ** (largest_exponent + 1):
        return ("inf", negative, None)
    return ("num", negative, result)


def fp_decode(fmt, bits):
    """The value a bit pattern stands for; a NaN keeps its sign bit."""
    kind, negative, magnitude = decode_float(fmt, bits)
    if kind == "nan":
        sign = (bits >> (format_bits(fmt) - 1)) & 1
        return ("nan", bool(sign), None)
    return (kind, bool(negative), magnitude)


def fp_to_bits(fmt, value):
    """The bit pattern of a value."""
    kind, negative, magnitude = value
    _, precision, exponent_bits = fmt
    bias = format_bias(fmt)
    maximum = (1 << exponent_bits) - 1
    sign = 1 if negative else 0
    fraction_bits = 63 if fmt is X87 else precision - 1
    if kind == "nan":
        return encode_special(fmt, sign, maximum, 1 << (fraction_bits - 1))
    if kind == "inf":
        return encode_special(fmt, sign, maximum, 0)
    if magnitude == 0:
        return encode_special(fmt, sign, 0, 0, 0)
    smallest_exponent = 1 - bias
    exponent = floor_log2(magnitude)
    if exponent < smallest_exponent:
        significand = magnitude / (Fraction(2) ** (smallest_exponent - (precision - 1)))
        assert significand.denominator == 1
        return encode_special(fmt, sign, 0, int(significand), 0)
    significand = magnitude / (Fraction(2) ** (exponent - (precision - 1)))
    assert significand.denominator == 1
    fraction = int(significand) - (1 << (precision - 1))
    return encode_special(fmt, sign, exponent + bias, fraction, 1)


def fp_signed(value):
    """The signed Fraction of a finite value."""
    if value[1]:
        return -value[2]
    return value[2]


def fp_is_nan(value):
    return value[0] == "nan"


def fp_is_inf(value):
    return value[0] == "inf"


def fp_is_finite(value):
    return value[0] == "num"


def fp_is_zero(value):
    return value[0] == "num" and value[2] == 0


def fp_neg(value):
    if value[0] == "nan":
        return value
    return (value[0], not value[1], value[2])


def fp_mul(fmt, x, y):
    if fp_is_nan(x) or fp_is_nan(y):
        return NAN
    negative = x[1] != y[1]
    if fp_is_inf(x) or fp_is_inf(y):
        if fp_is_zero(x) or fp_is_zero(y):
            return NAN
        return ("inf", negative, None)
    return fp_round(fmt, negative, x[2] * y[2])


def fp_add(fmt, x, y):
    if fp_is_nan(x) or fp_is_nan(y):
        return NAN
    if fp_is_inf(x) and fp_is_inf(y):
        if x[1] != y[1]:
            return NAN
        return x
    if fp_is_inf(x):
        return x
    if fp_is_inf(y):
        return y
    total = fp_signed(x) + fp_signed(y)
    if total == 0:
        # Two zeros of one sign keep it; every other exact zero is +0 in round to nearest (IEEE 754 6.3).
        if fp_is_zero(x) and fp_is_zero(y) and x[1] == y[1]:
            return ("num", x[1], Fraction(0))
        return POSITIVE_ZERO
    return fp_round(fmt, total < 0, abs(total))


def fp_sub(fmt, x, y):
    return fp_add(fmt, x, fp_neg(y))


def fp_div(fmt, x, y):
    if fp_is_nan(x) or fp_is_nan(y):
        return NAN
    negative = x[1] != y[1]
    if fp_is_inf(x):
        if fp_is_inf(y):
            return NAN
        return ("inf", negative, None)
    if fp_is_inf(y):
        return ("num", negative, Fraction(0))
    if fp_is_zero(y):
        if fp_is_zero(x):
            return NAN
        return ("inf", negative, None)
    return fp_round(fmt, negative, x[2] / y[2])


def fp_fabs(value):
    if value[0] == "nan":
        return value
    return (value[0], False, value[2])


def fp_copysign(value, sign_source):
    if value[0] == "nan":
        return ("nan", sign_source[1], None)
    return (value[0], sign_source[1], value[2])


def fp_fmax(x, y):
    if fp_is_nan(x):
        return y
    if fp_is_nan(y):
        return x
    if fp_is_inf(x):
        if x[1]:
            return y
        return x
    if fp_is_inf(y):
        if y[1]:
            return x
        return y
    if fp_signed(y) > fp_signed(x):
        return y
    return x


def fp_logb(value):
    """C17 7.12.6.11: the unbiased exponent as a value; logb(0) is -infinity, logb(infinity) +infinity."""
    if fp_is_nan(value):
        return value
    if fp_is_inf(value):
        return POSITIVE_INFINITY
    if value[2] == 0:
        return ("inf", True, None)
    exponent = floor_log2(value[2])
    return ("num", exponent < 0, Fraction(abs(exponent)))


def fp_scalbn(fmt, value, count):
    """The value times 2^count, rounded once."""
    if value[0] != "num" or value[2] == 0:
        return value
    return fp_round(fmt, value[1], value[2] * (Fraction(2) ** count))


def fp_unit(value):
    """The example functions' copysign(isinf(v) ? 1 : 0, v)."""
    magnitude = Fraction(0)
    if fp_is_inf(value):
        magnitude = Fraction(1)
    return ("num", value[1], magnitude)


def fp_clear_nan(value):
    """The example functions' isnan(v) ? copysign(0, v) : v."""
    if fp_is_nan(value):
        return ("num", value[1], Fraction(0))
    return value


def complex_multiply(fmt, a, b, c, d):
    """ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 1 carried out one rounded operation at a time."""
    ac = fp_mul(fmt, a, c)
    bd = fp_mul(fmt, b, d)
    ad = fp_mul(fmt, a, d)
    bc = fp_mul(fmt, b, c)
    x = fp_sub(fmt, ac, bd)
    y = fp_add(fmt, ad, bc)
    if fp_is_nan(x) and fp_is_nan(y):
        recalculate = False
        if fp_is_inf(a) or fp_is_inf(b):
            a = fp_unit(a)
            b = fp_unit(b)
            c = fp_clear_nan(c)
            d = fp_clear_nan(d)
            recalculate = True
        if fp_is_inf(c) or fp_is_inf(d):
            c = fp_unit(c)
            d = fp_unit(d)
            a = fp_clear_nan(a)
            b = fp_clear_nan(b)
            recalculate = True
        if not recalculate and (fp_is_inf(ac) or fp_is_inf(bd) or fp_is_inf(ad) or fp_is_inf(bc)):
            a = fp_clear_nan(a)
            b = fp_clear_nan(b)
            c = fp_clear_nan(c)
            d = fp_clear_nan(d)
            recalculate = True
        if recalculate:
            ac = fp_mul(fmt, a, c)
            bd = fp_mul(fmt, b, d)
            ad = fp_mul(fmt, a, d)
            bc = fp_mul(fmt, b, c)
            x = fp_mul(fmt, POSITIVE_INFINITY, fp_sub(fmt, ac, bd))
            y = fp_mul(fmt, POSITIVE_INFINITY, fp_add(fmt, ad, bc))
    return x, y


def complex_divide(fmt, a, b, c, d):
    """ISO/IEC 9899:2018 Annex G.5.1 EXAMPLE 2 carried out one rounded operation at a time."""
    larger = fp_fmax(fp_fabs(c), fp_fabs(d))
    scale = fp_logb(larger)
    exponent = 0
    if fp_is_finite(scale):
        exponent = int(fp_signed(scale))
        c = fp_scalbn(fmt, c, -exponent)
        d = fp_scalbn(fmt, d, -exponent)
    denominator = fp_add(fmt, fp_mul(fmt, c, c), fp_mul(fmt, d, d))
    numerator_real = fp_add(fmt, fp_mul(fmt, a, c), fp_mul(fmt, b, d))
    numerator_imaginary = fp_sub(fmt, fp_mul(fmt, b, c), fp_mul(fmt, a, d))
    x = fp_scalbn(fmt, fp_div(fmt, numerator_real, denominator), -exponent)
    y = fp_scalbn(fmt, fp_div(fmt, numerator_imaginary, denominator), -exponent)
    if fp_is_nan(x) and fp_is_nan(y):
        if fp_is_zero(denominator) and (not fp_is_nan(a) or not fp_is_nan(b)):
            signed_infinity = fp_copysign(POSITIVE_INFINITY, c)
            x = fp_mul(fmt, signed_infinity, a)
            y = fp_mul(fmt, signed_infinity, b)
        elif (fp_is_inf(a) or fp_is_inf(b)) and fp_is_finite(c) and fp_is_finite(d):
            a = fp_unit(a)
            b = fp_unit(b)
            real = fp_add(fmt, fp_mul(fmt, a, c), fp_mul(fmt, b, d))
            imaginary = fp_sub(fmt, fp_mul(fmt, b, c), fp_mul(fmt, a, d))
            x = fp_mul(fmt, POSITIVE_INFINITY, real)
            y = fp_mul(fmt, POSITIVE_INFINITY, imaginary)
        elif fp_is_inf(scale) and not scale[1] and fp_is_finite(a) and fp_is_finite(b):
            c = fp_unit(c)
            d = fp_unit(d)
            real = fp_add(fmt, fp_mul(fmt, a, c), fp_mul(fmt, b, d))
            imaginary = fp_sub(fmt, fp_mul(fmt, b, c), fp_mul(fmt, a, d))
            x = fp_mul(fmt, POSITIVE_ZERO, real)
            y = fp_mul(fmt, POSITIVE_ZERO, imaginary)
    return x, y


def power_of_integer(fmt, a, b):
    """The power: the base is multiplied in for each set bit of |b|, lowest first, squaring between bits."""
    negative = b < 0
    count = (-b) if negative else b
    result = ("num", False, Fraction(1))
    base = a
    while count != 0:
        if count & 1:
            result = fp_mul(fmt, result, base)
        count >>= 1
        if count != 0:
            base = fp_mul(fmt, base, base)
    if negative:
        result = fp_div(fmt, ("num", False, Fraction(1)), result)
    return result


def largest_finite(fmt):
    _, precision, _ = fmt
    bias = format_bias(fmt)
    return Fraction((1 << precision) - 1) * (Fraction(2) ** (bias - (precision - 1)))


def token_value(fmt, token):
    """A value named in the hand-written tables."""
    names = {
        "+0": POSITIVE_ZERO,
        "-0": NEGATIVE_ZERO,
        "1": ("num", False, Fraction(1)),
        "-1": ("num", True, Fraction(1)),
        "2": ("num", False, Fraction(2)),
        "-2": ("num", True, Fraction(2)),
        "-4": ("num", True, Fraction(4)),
        "M": ("num", False, largest_finite(fmt)),
        # The smallest subnormal value, the largest power of two, and its reciprocal (a subnormal value).
        "S": ("num", False, Fraction(2) ** (1 - format_bias(fmt) - (fmt[1] - 1))),
        "B": ("num", False, Fraction(2) ** format_bias(fmt)),
        "R": ("num", False, Fraction(2) ** (-format_bias(fmt))),
        "+inf": ("inf", False, None),
        "-inf": ("inf", True, None),
        "nan": ("nan", False, None),
        "-nan": ("nan", True, None),
    }
    return names[token]


def same_value(x, y):
    """Whether two values are the same result; any NaN is the same as any other."""
    if x[0] == "nan" or y[0] == "nan":
        return x[0] == y[0]
    return x == y


# The product cases worked out by hand from the example function of G.5.1.  Each is
# (a, b, c, d, real, imaginary) for (a + bi)(c + di).  M is the largest finite value.
HAND_MULTIPLY = [
    # (inf, NaN)(1, 0): the factor is boxed to (1, 0); real = inf * (1*1 - 0*0) = inf, imaginary = inf * (1*0 + 0*1) = inf * 0 = NaN.
    ("+inf", "nan", "1", "+0", "+inf", "nan"),
    # (inf, 1)(0, 0): boxed to (1, 0); real = inf * (1*0 - 0*0) = inf * 0 = NaN, and so is the imaginary part.
    ("+inf", "1", "+0", "+0", "nan", "nan"),
    # (inf, inf)(1, 0): boxed to (1, 1); real = inf * (1 - 0) = inf, imaginary = inf * (0 + 1) = inf.
    ("+inf", "+inf", "1", "+0", "+inf", "+inf"),
    # (1, 0)(inf, NaN): the second factor is boxed to (1, +0); real = inf * (1 - 0) = inf, imaginary = inf * (0 + 0) = NaN.
    ("1", "+0", "+inf", "nan", "+inf", "nan"),
    # (NaN, inf)(0, 1): the first factor is boxed to (+0, 1); real = inf * (0*0 - 1*1) = -inf, imaginary = inf * (0*1 + 1*0) = NaN.
    ("nan", "+inf", "+0", "1", "-inf", "nan"),
    # (M, NaN)(M, 0): no operand is infinite but M*M overflows; the NaN becomes 0; real = inf * (inf - 0) = inf, imaginary = inf * 0 = NaN.
    ("M", "nan", "M", "+0", "+inf", "nan"),
    # (NaN, NaN)(1, 1): nothing is infinite and nothing overflows, so nothing is recovered.
    ("nan", "nan", "1", "1", "nan", "nan"),
    # (0, 0)(NaN, inf): the second factor is boxed to (+0, 1) with the zeros of the first; both parts are inf * 0 = NaN.
    ("+0", "+0", "nan", "+inf", "nan", "nan"),
    # (-inf, NaN)(-1, 0): boxed to (-1, +0); real = inf * (1 - 0) = inf, imaginary = inf * (-0 + -0) = NaN.
    ("-inf", "nan", "-1", "+0", "+inf", "nan"),
    # (NaN, 1)(inf, 1): the NaN becomes 0 and the second factor is boxed to (1, 0); real = inf * (0 - 0) = NaN, imaginary = inf * (0 + 1) = inf.
    ("nan", "1", "+inf", "1", "nan", "+inf"),
    # (inf, 0)(NaN, 1): the NaN becomes 0 and the infinity is boxed to (1, 0); real = inf * (0 - 0) = NaN, imaginary = inf * (1 + 0) = inf.
    ("+inf", "+0", "nan", "1", "nan", "+inf"),
    # (-inf, -inf)(-inf, NaN): both sides are infinite and boxed to (-1, -1) and (-1, +0); real = inf * (1 + 0) = inf, imaginary = inf * (-0 + 1) = inf.
    ("-inf", "-inf", "-inf", "nan", "+inf", "+inf"),
]

# The quotient cases worked out by hand from the example function of G.5.1.  Each is
# (a, b, c, d, real, imaginary) for (a + bi) / (c + di).
HAND_DIVIDE = [
    # A number over (+0, +0): infinity with the sign of c, times the parts of the dividend.
    ("1", "1", "+0", "+0", "+inf", "+inf"),
    # The sign of the zero divisor decides the sign of the infinity: -inf * 1 and -inf * -2.
    ("1", "-2", "-0", "+0", "-inf", "+inf"),
    # (inf, inf) / (0, 1): the dividend is boxed to (1, 1); real = inf * (0 + 1) = inf, imaginary = inf * (0 - 1) = -inf.
    ("+inf", "+inf", "+0", "1", "+inf", "-inf"),
    # (1, 1) / (inf, 0): the scale is infinite; the divisor is boxed to (1, 0); both parts are 0 * 1 = +0.
    ("1", "1", "+inf", "+0", "+0", "+0"),
    # (1, 1) / (-inf, NaN): the divisor is boxed to (-1, +0); both parts are 0 * -1 = -0.
    ("1", "1", "-inf", "nan", "-0", "-0"),
    # A NaN dividend over a finite divisor stays NaN.
    ("nan", "1", "1", "1", "nan", "nan"),
    # A NaN dividend over a zero divisor stays NaN, since neither part of it is a number.
    ("nan", "nan", "+0", "+0", "nan", "nan"),
    # Zero over zero is NaN: infinity * 0.
    ("+0", "+0", "+0", "+0", "nan", "nan"),
    # (2, 0) / (0, 0): real = inf * 2 = inf, imaginary = inf * 0 = NaN.
    ("2", "+0", "+0", "+0", "+inf", "nan"),
    # (inf, 0) / (inf, 0): neither recovery applies.
    ("+inf", "+0", "+inf", "+0", "nan", "nan"),
    # (1, 1) / (0, NaN): the largest magnitude of the divisor is 0, so the scale is -inf, not +inf; no recovery applies and the
    # NaN of the divisor stays.
    ("1", "1", "+0", "nan", "nan", "nan"),
    # (1, 1) / (NaN, 0): the same with the parts of the divisor exchanged.
    ("1", "1", "nan", "+0", "nan", "nan"),
    # (0, 0) / (0, NaN): a zero dividend does not change that.
    ("+0", "+0", "+0", "nan", "nan", "nan"),
    # (1, 1) / (inf, NaN): the scale is +inf, the divisor is boxed to (1, 0); both parts are 0 * 1 = +0.
    ("1", "1", "+inf", "nan", "+0", "+0"),
    # (inf, inf) / (2, 0): the divisor is scaled to (1, 0); the dividend is boxed to (1, 1); both parts are inf.
    ("+inf", "+inf", "2", "+0", "+inf", "+inf"),
    # (inf, inf) / (-4, 0): the divisor is scaled to (-1, 0); both parts are inf * -1.
    ("+inf", "+inf", "-4", "+0", "-inf", "-inf"),
    # (S, S) / (S, S) with S the smallest subnormal value: the divisor is scaled by 1/S to (1, 1), the numerator is
    # (S + S, S - S) = (2S, 0), the denominator 2, so the scaled quotient is (S, 0) and scaling back by S gives (1, 0).
    ("S", "S", "S", "S", "1", "+0"),
    # (1, 0) / (B, 0) with B the largest power of two: the divisor is scaled to (1, 0), the quotient is (1, 0), and scaling
    # back by 1/B gives (R, +0), a subnormal value that is exactly the reciprocal of B.
    ("1", "+0", "B", "+0", "R", "+0"),
    # (M, M) / (M, M): the dividend is not scaled with the divisor, so the numerator overflows; this is the limit of the
    # procedure of the example and the result is (inf, NaN), not (1, 0).
    ("M", "M", "M", "M", "+inf", "nan"),
]


def check_hand_cases():
    """Fails unless the procedure above gives the hand-worked results in every format."""
    for fmt in (BINARY32, BINARY64, X87, BINARY128):
        for table, procedure in ((HAND_MULTIPLY, complex_multiply), (HAND_DIVIDE, complex_divide)):
            for case in table:
                operands = [token_value(fmt, token) for token in case[:4]]
                want = [token_value(fmt, token) for token in case[4:]]
                got = procedure(fmt, *operands)
                for index in range(2):
                    if not same_value(got[index], want[index]):
                        raise SystemExit("gen-vectors: hand case %r disagrees with the procedure in %s: %r vs %r"
                                         % (case, fmt[0], got, want))


FP_FORMATS = (("sf", BINARY32), ("df", BINARY64), ("xf", X87))
TF_FORMATS = (("tf", BINARY128),)
POWI_NAME = {"sf": "__powisf2", "df": "__powidf2", "xf": "__powixf2", "tf": "__powitf2"}
INT_MAX = (1 << 31) - 1
INT_MIN = -(1 << 31)


class FloatTable:
    def __init__(self, count, seed):
        self.count = count
        self.rng = random.Random(seed)
        self.lines = []

    def emit_bits(self, name, inputs, outputs):
        fields = [name]
        fields.extend(hexs(value) for value in inputs)
        fields.extend(hexs(value) for value in outputs)
        self.lines.append(" ".join(fields))

    def special_values(self, fmt):
        """Values that matter whatever the operation: zeros, units, extremes, infinities, NaNs."""
        _, precision, exponent_bits = fmt
        bias = format_bias(fmt)
        smallest_subnormal = Fraction(2) ** (1 - bias - (precision - 1))
        smallest_normal = Fraction(2) ** (1 - bias)
        return [
            POSITIVE_ZERO, NEGATIVE_ZERO,
            ("num", False, Fraction(1)), ("num", True, Fraction(1)),
            ("num", False, Fraction(1, 2)), ("num", False, Fraction(3)),
            ("num", False, smallest_subnormal), ("num", True, smallest_subnormal),
            ("num", False, smallest_normal), ("num", True, smallest_normal),
            ("num", False, largest_finite(fmt)), ("num", True, largest_finite(fmt)),
            ("inf", False, None), ("inf", True, None),
            ("nan", False, None), ("nan", True, None),
        ]

    def random_value(self, fmt):
        """A random value: mostly of moderate size, some of any size, some special."""
        _, precision, exponent_bits = fmt
        bias = format_bias(fmt)
        maximum = (1 << exponent_bits) - 1
        fraction_bits = 63 if fmt is X87 else precision - 1
        choice = self.rng.randrange(100)
        sign = self.rng.getrandbits(1)
        if choice < 12:
            specials = self.special_values(fmt)
            return specials[self.rng.randrange(len(specials))]
        if choice < 20:
            # A NaN with a random payload and sign.
            payload = self.rng.getrandbits(fraction_bits - 1)
            bits = encode_special(fmt, sign, maximum, (1 << (fraction_bits - 1)) | payload)
            return fp_decode(fmt, bits)
        if choice < 38:
            stored = self.rng.randrange(1, maximum)
        elif choice < 42:
            stored = 0
        else:
            stored = bias + self.rng.randrange(-8, 9)
        fraction = self.rng.getrandbits(fraction_bits)
        if self.rng.randrange(4) == 0:
            # Few significant bits, so that products and quotients are often exact or land on a tie.
            fraction = self.rng.getrandbits(4) << (fraction_bits - 4)
        if fmt is X87:
            bits = encode_special(fmt, sign, stored, fraction, 0 if stored == 0 else 1)
        else:
            bits = encode_special(fmt, sign, stored, fraction)
        return fp_decode(fmt, bits)

    def scaling_operands(self, fmt):
        """Quotients (a + 0i) / (c + 0i) whose scaled result lands on every place around the subnormal range and the overflow edge.

        With c the largest power of two the divisor is scaled to 1 and the quotient is a scaled back by that power, so the exponent
        of a picks the place of the result; with c its reciprocal the quotient is scaled up and may overflow.
        """
        _, precision, _ = fmt
        bias = format_bias(fmt)
        divisors = [("num", False, Fraction(2) ** bias), ("num", False, Fraction(2) ** (-bias))]
        mantissas = [Fraction(1), Fraction(3, 2), Fraction(1) + Fraction(1, 1 << (precision - 1)),
                     Fraction(2) - Fraction(1, 1 << (precision - 1))]
        operands = []
        for divisor in divisors:
            for exponent in range(-(precision + 3), 3):
                for mantissa in mantissas:
                    dividend = ("num", False, mantissa * (Fraction(2) ** exponent))
                    operands.append([dividend, POSITIVE_ZERO, divisor, POSITIVE_ZERO])
        return operands

    def complex_table(self, formats):
        grid_tokens = ["+0", "-0", "1", "-2", "M", "+inf", "-inf", "nan"]
        for suffix, fmt in formats:
            for operation, hand, procedure in (("mul", HAND_MULTIPLY, complex_multiply),
                                               ("div", HAND_DIVIDE, complex_divide)):
                name = "__%s%sc3" % (operation, suffix[0])
                if suffix == "xf":
                    name = "__%sxc3" % operation
                operands = []
                for case in hand:
                    operands.append([token_value(fmt, token) for token in case[:4]])
                if operation == "div":
                    operands.extend(self.scaling_operands(fmt))
                for a in grid_tokens:
                    for b in grid_tokens:
                        for c in grid_tokens:
                            for d in grid_tokens:
                                operands.append([token_value(fmt, token) for token in (a, b, c, d)])
                for _ in range(self.count):
                    operands.append([self.random_value(fmt) for _ in range(4)])
                for values in operands:
                    x, y = procedure(fmt, *values)
                    self.emit_bits(name, [fp_to_bits(fmt, value) for value in values],
                                   [fp_to_bits(fmt, x), fp_to_bits(fmt, y)])

    def power_table(self, formats):
        exponents = [0, 1, -1, 2, -2, 3, -3, 4, 5, 7, -8, 10, -10, 31, 63, -64, 127, 128, -129, 1000, -1000,
                     INT_MAX, INT_MAX - 1, INT_MIN, INT_MIN + 1, 1 << 30, -(1 << 30)]
        for suffix, fmt in formats:
            name = POWI_NAME[suffix]
            bases = self.special_values(fmt)
            bases.extend([("num", False, Fraction(2)), ("num", True, Fraction(2)),
                          ("num", False, Fraction(10)), ("num", False, Fraction(1) + Fraction(1, 1 << 20))])
            cases = []
            for base in bases:
                for exponent in exponents:
                    cases.append((base, exponent))
            for _ in range(self.count):
                base = self.random_value(fmt)
                choice = self.rng.randrange(10)
                if choice < 5:
                    exponent = self.rng.randrange(-40, 41)
                elif choice < 8:
                    exponent = self.rng.randrange(-5000, 5001)
                else:
                    exponent = self.rng.randrange(INT_MIN, INT_MAX + 1)
                cases.append((base, exponent))
            for base, exponent in cases:
                result = power_of_integer(fmt, base, exponent)
                self.emit_bits(name, [fp_to_bits(fmt, base), exponent & 0xFFFFFFFF], [fp_to_bits(fmt, result)])


def check_hand_powers():
    """Fails unless the power procedure gives these results, worked out by hand, in every format."""
    one = ("num", False, Fraction(1))
    for fmt in (BINARY32, BINARY64, X87, BINARY128):
        cases = [
            # A zero exponent gives 1 for every base, a NaN and an infinity included.
            (("nan", False, None), 0, one),
            (("inf", True, None), 0, one),
            (POSITIVE_ZERO, 0, one),
            # An exact power of two and its reciprocal.
            (("num", False, Fraction(2)), 10, ("num", False, Fraction(1024))),
            (("num", False, Fraction(2)), -3, ("num", False, Fraction(1, 8))),
            (("num", True, Fraction(2)), 3, ("num", True, Fraction(8))),
            (("num", False, Fraction(3)), 4, ("num", False, Fraction(81))),
            # A zero base with a negative exponent is an infinity whose sign follows the sign of the base and the parity.
            (NEGATIVE_ZERO, -3, ("inf", True, None)),
            (NEGATIVE_ZERO, -4, ("inf", False, None)),
            (POSITIVE_ZERO, -1, ("inf", False, None)),
            # An infinite base with a negative exponent is a zero of the sign of the base to the parity.
            (("inf", False, None), -1, POSITIVE_ZERO),
            (("inf", True, None), -3, NEGATIVE_ZERO),
            (("inf", True, None), 3, ("inf", True, None)),
            # The most negative exponent: 2^31 is even, so a negative one gives +1; 2 overflows and its reciprocal is +0.
            (("num", True, Fraction(1)), INT_MIN, one),
            (("num", True, Fraction(1)), INT_MIN + 1, ("num", True, Fraction(1))),
            (("num", False, Fraction(2)), INT_MIN, POSITIVE_ZERO),
            (("num", False, Fraction(2)), INT_MAX, ("inf", False, None)),
            (("num", False, largest_finite(fmt)), 2, ("inf", False, None)),
        ]
        for base, exponent, want in cases:
            got = power_of_integer(fmt, base, exponent)
            if not same_value(got, want):
                raise SystemExit("gen-vectors: hand power case %r %d disagrees with the procedure in %s: %r vs %r"
                                 % (base, exponent, fmt[0], got, want))


def build_complex(count, seed, formats=FP_FORMATS):
    check_hand_cases()
    table = FloatTable(count, seed)
    table.complex_table(formats)
    return "\n".join(table.lines) + "\n"


def build_power(count, seed, formats=FP_FORMATS):
    check_hand_powers()
    table = FloatTable(count, seed)
    table.power_table(formats)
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
    base = os.path.basename(path)
    binary128 = base.endswith("-tf.txt")
    if base.startswith("vectors-conv") and binary128:
        text = build_conv_tf(DEFAULT_RANDOM_CONV if count is None else count, seed)
    elif base.startswith("vectors-conv"):
        text = build_conv(DEFAULT_RANDOM_CONV if count is None else count, seed)
    elif base.startswith("vectors-complex") and binary128:
        text = build_complex(DEFAULT_RANDOM_FP if count is None else count, seed, TF_FORMATS)
    elif base.startswith("vectors-complex"):
        text = build_complex(DEFAULT_RANDOM_FP if count is None else count, seed)
    elif base.startswith("vectors-powi") and binary128:
        text = build_power(DEFAULT_RANDOM_FP if count is None else count, seed, TF_FORMATS)
    elif base.startswith("vectors-powi"):
        text = build_power(DEFAULT_RANDOM_FP if count is None else count, seed)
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
