/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Division, square roots, whole powers and the whole numbers of the
 * calculator's decimal numbers.
 */

#ifndef CALCULATOR_NUMBER_ROOT_H
#define CALCULATOR_NUMBER_ROOT_H

#include "number.h"

/* The largest magnitude number_power_whole takes as its exponent. */
#define NUMBER_POWER_WHOLE_MAX	99999L

/* The largest magnitude number_to_long gives. */
#define NUMBER_LONG_MAX		999999999L

/*
 * Divides and takes the square root, correctly rounded to NUMBER_DIGITS
 * digits, half to even.  result may be an operand.
 */
enum number_status number_divide(struct number *result, const struct number *left, const struct number *right);
enum number_status number_square_root(struct number *result, const struct number *value);

/* The same to precision digits with no limit on the exponent; right is not 0, value is not negative. */
void number_divide_at(struct number *result, const struct number *left, const struct number *right, int precision);
void number_square_root_at(struct number *result, const struct number *value, int precision);

/*
 * Raises base to a whole power of at most NUMBER_POWER_WHOLE_MAX either way:
 * worked out to NUMBER_WORK_DIGITS digits, then rounded to NUMBER_DIGITS.
 */
enum number_status number_power_whole(struct number *result, const struct number *base, long exponent);

/* Gives the whole number nearest to value (half away from zero), exactly. */
void number_nearest_whole(struct number *whole, const struct number *value);

/*
 * Tells whether value is a whole number, and gives it.  A value that is not
 * exact is one when it is whole at 31 digits, so that 1/3 times 9 is 3.
 */
int number_is_whole(const struct number *value, struct number *whole);

/* Tells whether a whole number is odd. */
int number_whole_is_odd(const struct number *whole);

/* Gives a whole number as a long: 1, or 0 when its magnitude is above NUMBER_LONG_MAX. */
int number_to_long(const struct number *whole, long *integer);

#endif
