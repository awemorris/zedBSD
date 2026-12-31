#!/usr/bin/python3
# The answers for the host test of the calculator's trigonometric and
# hyperbolic functions, worked out with Python's decimal module and rounded to
# 34 digits.  One case goes to a line of standard output:
#
#   <function> <unit: d, r or -> <argument> <expected>
#
# A number is written "[-]d[.ddd]e<exponent>", or "0".  The decimal module has
# no trigonometry, so pi and the series are computed here, a different way
# from the program's.  Uses only the Python standard library.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import decimal
import random

CASES = 2000
DEGREE_LIMIT = 30
RADIAN_LIMIT = 14

TRIGONOMETRY = decimal.Context(prec=130, rounding=decimal.ROUND_HALF_EVEN,
                               Emax=999999, Emin=-999999)
HYPERBOLIC = decimal.Context(prec=180, rounding=decimal.ROUND_HALF_EVEN,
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


def small_offset():
    """Makes a three-digit offset between 1e-33 and 1e-1."""
    return decimal.Decimal((0, tuple(int(d) for d in str(random.randint(100, 999))),
                            random.randint(-33, -1) - 2))


def signed(value):
    """Gives a value one sign or the other."""
    if random.randint(0, 1):
        return value.copy_negate()
    return value


def near_one_or_small(index):
    """Makes a magnitude below 1: small, or near 1."""
    if index % 2 == 0:
        return signed(random_value(random.randint(-40, -1)))
    return signed(ANSWER.subtract(ONE, small_offset()))


def arc_tangent_series(x):
    """Sums atan(x) = x - x^3/3 + ..., for a small x."""
    square = x * x
    power = x
    total = x
    k = 1
    while True:
        power = -power * square
        k += 2
        term = power / k
        total += term
        if not term or term.adjusted() < total.adjusted() - 140:
            return total


def arc_tangent(x):
    """Gives atan(x) with six halvings of the angle before the series."""
    halvings = 6
    for _ in range(halvings):
        x = x / (1 + (1 + x * x).sqrt())
    return arc_tangent_series(x) * (2 ** halvings)


def machin_pi():
    """Gives pi by Machin's formula."""
    return 4 * (4 * arc_tangent_series(ONE / 5) - arc_tangent_series(ONE / 239))


def sine_series(x, two_pi):
    """Gives sin(x) by its Taylor series after taking whole turns away."""
    x = TRIGONOMETRY.remainder(x, two_pi)
    term = x
    total = x
    n = 1
    while True:
        term = -term * x * x / ((n + 1) * (n + 2))
        n += 2
        total += term
        if not term or term.adjusted() < total.adjusted() - 140:
            return total


def trigonometric(name, unit, x, pi):
    """Gives sin, cos or tan of x, or None for a tangent with no answer."""
    two_pi = 2 * pi
    if unit == "d":
        turn = TRIGONOMETRY.remainder(x, decimal.Decimal(360))
        if not TRIGONOMETRY.remainder(turn, decimal.Decimal(90)):
            quarter = int(turn / 90) % 4
            sine = (0, 1, 0, -1)[quarter]
            cosine = (1, 0, -1, 0)[quarter]
            if name == "sin":
                return decimal.Decimal(sine)
            if name == "cos":
                return decimal.Decimal(cosine)
            if not cosine:
                return None
            return ZERO
        angle = turn * pi / 180
    else:
        angle = x
    if name == "sin":
        return sine_series(angle, two_pi)
    if name == "cos":
        return sine_series(angle + pi / 2, two_pi)
    return sine_series(angle, two_pi) / sine_series(angle + pi / 2, two_pi)


def radian_argument(index, pi):
    """Makes a radian argument below 1e15: every fourth near a quarter turn."""
    if index % 4 == 0:
        while True:
            quarters = random.randint(1, 10 ** random.randint(1, 15))
            value = ANSWER.plus(quarters * pi / 2)
            if value < decimal.Decimal(10) ** 15:
                return signed(value)
    return signed(random_value(random.randint(-40, RADIAN_LIMIT)))


def degree_argument(index):
    """Makes a degree argument below 1e31: every fourth a whole number."""
    value = random_value(random.randint(-40, DEGREE_LIMIT))
    if index % 4 == 0:
        value = value.to_integral_value()
        if not value:
            value = decimal.Decimal(random.randint(1, 1000000))
    return signed(value)


def write(name, unit, argument, answer):
    """Writes one case with the answer rounded to 34 digits."""
    print(name, unit, number_text(argument), number_text(ANSWER.plus(answer)))


def write_trigonometry(pi):
    """Writes the cases of sin, cos and tan in both units."""
    for name in ("sin", "cos", "tan"):
        for unit in ("r", "d"):
            written = 0
            while written < CASES:
                if unit == "r":
                    argument = radian_argument(written, pi)
                else:
                    argument = degree_argument(written)
                answer = trigonometric(name, unit, argument, pi)
                if answer is None:
                    continue
                write(name, unit, argument, answer)
                written += 1


def write_inverses(pi):
    """Writes the cases of asin, acos and atan, half in each unit."""
    for name in ("asin", "acos", "atan"):
        for index in range(CASES):
            unit = "d" if index % 4 < 2 else "r"
            if name == "atan":
                argument = signed(random_value(random.randint(-40, 40)))
                if index % 16 == 1:
                    argument = signed(random_value(random.randint(41, 9999)))
                answer = arc_tangent(argument)
            else:
                argument = near_one_or_small(index)
                root = ((1 - argument) * (1 + argument)).sqrt()
                if name == "asin":
                    answer = arc_tangent(argument / root)
                else:
                    answer = 2 * arc_tangent(((1 - argument) / (1 + argument)).sqrt())
            if unit == "d":
                answer = answer * 180 / pi
            write(name, unit, argument, answer)


def hyperbolic_value(name, x):
    """Gives sinh, cosh or tanh of x from the exponential."""
    up = x.exp()
    down = ONE / up
    if name == "sinh":
        return (up - down) / 2
    if name == "cosh":
        return (up + down) / 2
    return (up - down) / (up + down)


def write_hyperbolics():
    """Writes the cases of the six hyperbolic functions."""
    for name in ("sinh", "cosh", "tanh"):
        written = 0
        while written < CASES:
            argument = signed(random_value(random.randint(-40, 4)))
            if argument.copy_abs() >= 23000:
                continue
            write(name, "-", argument, hyperbolic_value(name, argument))
            written += 1
    for index in range(CASES):
        argument = signed(random_value(random.randint(-40, 9999 if index % 4 == 0 else 40)))
        magnitude = argument.copy_abs()
        answer = (magnitude + (magnitude * magnitude + 1).sqrt()).ln()
        if argument < 0:
            answer = answer.copy_negate()
        write("asinh", "-", argument, answer)
    for index in range(CASES):
        offset = small_offset()
        offset = decimal.Decimal((0, offset.as_tuple().digits,
                                  random.randint(-30, 8999) - 2))
        argument = ANSWER.add(ONE, offset)
        if argument == ONE:
            argument = decimal.Decimal(2)
        answer = (argument + (argument * argument - 1).sqrt()).ln()
        write("acosh", "-", argument, answer)
    for index in range(CASES):
        argument = near_one_or_small(index)
        answer = ((1 + argument) / (1 - argument)).ln() / 2
        write("atanh", "-", argument, answer)


def main():
    random.seed(519)
    with decimal.localcontext(TRIGONOMETRY):
        pi = machin_pi()
        write_trigonometry(pi)
        write_inverses(pi)
    with decimal.localcontext(HYPERBOLIC):
        write_hyperbolics()


if __name__ == "__main__":
    main()
