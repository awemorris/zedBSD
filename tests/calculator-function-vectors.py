#!/usr/bin/python3
# The answers for the host test of the calculator's logarithms, exponentials,
# powers, roots and factorial, worked out with Python's decimal module at 120
# digits and rounded to 34.  One case goes to a line of standard output:
#
#   <function> <left> <right> <expected>
#
# A number is written "[-]d[.ddd]e<exponent>", or "0"; a right operand that is
# not used is "0".  Uses only the Python standard library.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import decimal
import math
import random

CASES = 2000
FACTORIALS = 3000
EXPONENT_LIMIT = 23000

WIDE = decimal.Context(prec=120, rounding=decimal.ROUND_HALF_EVEN,
                       Emax=999999, Emin=-999999)
ANSWER = decimal.Context(prec=34, rounding=decimal.ROUND_HALF_EVEN,
                         Emax=999999, Emin=-999999)
ZERO = decimal.Decimal(0)
ONE = decimal.Decimal(1)


def number_text(value):
    """Writes a value the way the test reads it, without trailing zeros."""
    sign, digits, exponent = value.as_tuple()
    if not any(digits):
        return "0"
    adjusted = exponent + len(digits) - 1
    text = "".join(str(digit) for digit in digits).rstrip("0")
    if len(text) > 1:
        text = text[0] + "." + text[1:]
    return "%s%se%d" % ("-" if sign else "", text, adjusted)


def random_value(adjusted, sign=0):
    """Makes a value of 1 to 34 digits with its first digit at adjusted."""
    length = random.randint(1, 34)
    digits = [random.randint(1, 9)] + [random.randint(0, 9) for _ in range(length - 1)]
    return decimal.Decimal((sign, tuple(digits), adjusted - length + 1))


def near_one():
    """Makes 1 plus or minus a three-digit offset between 1e-33 and 1e-1."""
    offset = decimal.Decimal((0, tuple(int(d) for d in str(random.randint(100, 999))),
                              random.randint(-33, -1) - 2))
    if random.randint(0, 1):
        return ANSWER.add(ONE, offset)
    return ANSWER.subtract(ONE, offset)


def positive_argument(index):
    """Gives a positive argument: every third one near 1."""
    if index % 3 == 0:
        return near_one()
    return random_value(random.randint(-9999, 9999))


def write(name, left, right, answer):
    """Writes one case with the answer rounded to 34 digits."""
    print(name, number_text(left), number_text(right), number_text(ANSWER.plus(answer)))


def write_logarithms():
    """Writes the cases of ln, log10, log2 and the cube root."""
    ln_two = WIDE.ln(decimal.Decimal(2))
    third = WIDE.divide(ONE, decimal.Decimal(3))
    for index in range(CASES):
        value = positive_argument(index)
        write("ln", value, ZERO, WIDE.ln(value))
    for index in range(CASES):
        value = positive_argument(index)
        write("log10", value, ZERO, WIDE.log10(value))
    for index in range(CASES):
        value = positive_argument(index)
        write("log2", value, ZERO, WIDE.divide(WIDE.ln(value), ln_two))
    for index in range(CASES):
        value = positive_argument(index)
        sign = random.randint(0, 1)
        answer = WIDE.power(value, third)
        if sign:
            value = value.copy_negate()
            answer = answer.copy_negate()
        write("cbrt", value, ZERO, answer)


def write_exponentials():
    """Writes the cases of exp, with both signs and magnitudes below the limit."""
    written = 0
    while written < CASES:
        value = random_value(random.randint(-40, 4), random.randint(0, 1))
        if value.copy_abs() >= EXPONENT_LIMIT:
            continue
        write("exp", value, ZERO, WIDE.exp(value))
        written += 1


def write_powers():
    """Writes powers whose natural logarithm stays below the limit."""
    written = 0
    while written < CASES:
        if written % 2 == 0:
            base = near_one()
        else:
            base = random_value(random.randint(-3, 3))
        power = random_value(random.randint(-3, 33), random.randint(0, 1))
        product = WIDE.multiply(power, WIDE.ln(base))
        if product.copy_abs() >= EXPONENT_LIMIT:
            continue
        write("power", base, power, WIDE.power(base, power))
        written += 1


def write_roots():
    """Writes roots: half of the indexes whole, between -20 and 20."""
    written = 0
    while written < CASES:
        value = random_value(random.randint(-50, 50))
        if written % 2 == 0:
            index = decimal.Decimal(random.choice((-1, 1)) * random.randint(1, 20))
        else:
            index = decimal.Decimal(random.randint(-200000, 200000)) / 10000
            if index == index.to_integral_value():
                continue
        product = WIDE.divide(WIDE.ln(value), index)
        if product.copy_abs() >= EXPONENT_LIMIT:
            continue
        answer = WIDE.exp(product)
        negative = index == index.to_integral_value() and int(index) % 2 != 0
        if negative and random.randint(0, 1):
            value = value.copy_negate()
            answer = answer.copy_negate()
        write("root", index, value, answer)
        written += 1


def write_factorials():
    """Writes every factorial that is given."""
    product = 1
    for whole in range(FACTORIALS + 1):
        if whole > 0:
            product *= whole
        write("factorial", decimal.Decimal(whole), ZERO, decimal.Decimal(product))


def main():
    random.seed(518)
    write_logarithms()
    write_exponentials()
    write_powers()
    write_roots()
    write_factorials()


if __name__ == "__main__":
    main()
