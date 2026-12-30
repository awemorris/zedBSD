#!/usr/bin/python3
# The answers for the host test of the calculator's decimal numbers, worked
# out with Python's decimal module.  One case goes to a line of standard
# output:
#
#   <op> <precision> <left> <right> <expected> <exact>
#
# A number is written "[-]d[.ddd]e<exponent>", or "0".  Uses only the Python
# standard library.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import decimal
import random

CASES = 5000
ZERO_CASES = 100
POWER_CASES = 2000
PRECISIONS = (34, 45)
OPERATIONS = ("add", "sub", "mul", "div", "sqrt")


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


def random_digits(precision):
    """Makes 1 to precision digits: nines, a one and a five, or any."""
    length = random.randint(1, precision)
    shape = random.random()
    if shape < 0.2:
        return [9] * length
    if shape < 0.4:
        if length == 1:
            return [5]
        return [1] + [0] * (length - 2) + [5]
    return [random.randint(1, 9)] + [random.randint(0, 9) for _ in range(length - 1)]


def make_value(precision, adjusted):
    """Makes a value of at most precision digits with its first digit at adjusted."""
    digits = random_digits(precision)
    sign = random.randint(0, 1)
    return decimal.Decimal((sign, tuple(digits), adjusted - len(digits) + 1))


def make_pair(precision):
    """Makes two operands, now and then far apart from each other."""
    left = make_value(precision, random.randint(-40, 40))
    if random.random() < 0.1:
        right = make_value(precision, left.adjusted() - random.randint(30, 60))
    else:
        right = make_value(precision, random.randint(-40, 40))
    return left, right


def work_out(context, operation, left, right):
    """Gives the rounded answer and whether nothing was lost."""
    context.clear_flags()
    if operation == "add":
        answer = context.add(left, right)
    elif operation == "sub":
        answer = context.subtract(left, right)
    elif operation == "div":
        answer = context.divide(left, right)
    elif operation == "sqrt":
        answer = context.sqrt(left)
    else:
        answer = context.multiply(left, right)
    exact = 0 if context.flags[decimal.Inexact] else 1
    return answer, exact


def write_powers():
    """Writes whole powers, worked out far past the digits an answer keeps."""
    wide = decimal.Context(prec=200, rounding=decimal.ROUND_HALF_EVEN,
                           Emax=999999, Emin=-999999)
    answer_context = decimal.Context(prec=34, rounding=decimal.ROUND_HALF_EVEN,
                                     Emax=999999, Emin=-999999)
    for _ in range(POWER_CASES):
        length = random.randint(1, 10)
        digits = [random.randint(1, 9)] + [random.randint(0, 9) for _ in range(length - 1)]
        base = decimal.Decimal((random.randint(0, 1), tuple(digits),
                                random.randint(-2, 1) - length + 1))
        exponent = random.randint(-300, 300)
        answer = answer_context.plus(wide.power(base, exponent))
        print("powi", 34, number_text(base), exponent, number_text(answer), 0)


def main():
    random.seed(517)
    zero = decimal.Decimal(0)
    for operation in OPERATIONS:
        for precision in PRECISIONS:
            context = decimal.Context(prec=precision,
                                      rounding=decimal.ROUND_HALF_EVEN,
                                      Emax=999999, Emin=-999999)
            for index in range(CASES):
                left, right = make_pair(precision)
                if index < ZERO_CASES:
                    which = index % 3
                    if which != 1:
                        left = zero
                    if which != 0:
                        right = zero
                if operation == "div" and right.is_zero():
                    right = make_value(precision, random.randint(-40, 40))
                if operation == "sqrt":
                    left = left.copy_abs()
                    right = zero
                answer, exact = work_out(context, operation, left, right)
                print(operation, precision, number_text(left), number_text(right),
                      number_text(answer), exact)
    write_powers()


if __name__ == "__main__":
    main()
