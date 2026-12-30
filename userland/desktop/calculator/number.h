/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decimal numbers of the calculator: what one value holds, and the
 * operations on it that the other parts of the program use.
 */

#ifndef CALCULATOR_NUMBER_H
#define CALCULATOR_NUMBER_H

#include <stddef.h>

/* The significant digits a value keeps, and those a function works with. */
#define NUMBER_DIGITS		34
#define NUMBER_WORK_DIGITS	45

/* The largest power of ten of a value's first digit; the smallest is its negative. */
#define NUMBER_EXPONENT_MAX	9999

/* The room of number_to_text's longest text with its terminator. */
#define NUMBER_TEXT_ROOM	64

/* The longest run of digits number_make takes. */
#define NUMBER_MAKE_MAX		96

/*
 * What an operation came to.
 *
 * Every status but NUMBER_OK leaves the result as it was.
 */
enum number_status {
	NUMBER_OK,
	NUMBER_BAD_TEXT,	/* The text is not a number. */
	NUMBER_DIVIDE_BY_ZERO,
	NUMBER_NOT_REAL,	/* The root of a negative number, and the like. */
	NUMBER_TOO_LARGE,
	NUMBER_NOT_DEFINED	/* There is no answer: the tangent of 90 degrees, 0 to the power 0. */
};

/*
 * One decimal number.
 *
 * Its value is digit[0].digit[1]digit[2]... times ten to the exponent.  The
 * first and the last of its count digits are not zero, and every digit from
 * count on is zero.  Zero has count 0, exponent 0 and is not negative, so equal
 * values have equal fields.  A struct is copied by assignment.
 */
struct number {
	unsigned char digit[NUMBER_WORK_DIGITS];	/* 0 to 9 each, the most significant first. */
	int count;
	int exponent;
	int negative;
	int exact;	/* No digit was ever dropped on the way to this value. */
};

/* Sets the exact value 0, or that of an integer. */
void number_zero(struct number *number);
void number_from_integer(struct number *number, long integer);

/*
 * Reads all of text, "[~][-]digits[.digits][e[+-]digits]"; "~" marks a value
 * that is not exact.  Returns NUMBER_OK, NUMBER_BAD_TEXT or NUMBER_TOO_LARGE.
 */
enum number_status number_from_text(struct number *number, const char *text, size_t length);

/*
 * Writes "[~][-]d[.ddd]e[-]digits", or "0", which number_from_text reads back
 * to the same fields.  size is at least NUMBER_TEXT_ROOM.  Returns its length.
 */
size_t number_to_text(const struct number *number, char *text, size_t size);

/* Compares two values, or their magnitudes: below 0, 0 or above 0. */
int number_compare(const struct number *left, const struct number *right);
int number_compare_magnitude(const struct number *left, const struct number *right);

/* Turns the sign round; zero stays zero. */
void number_negate(struct number *number);

/*
 * Adds, subtracts and multiplies, correctly rounded to NUMBER_DIGITS digits,
 * half to even.  A sum below 1e-31 of its larger operand is 0 unless both
 * operands are exact.  result may be an operand.
 */
enum number_status number_add(struct number *result, const struct number *left, const struct number *right);
enum number_status number_subtract(struct number *result, const struct number *left, const struct number *right);
enum number_status number_multiply(struct number *result, const struct number *left, const struct number *right);

/*
 * The same correctly rounded to precision digits (1 to NUMBER_WORK_DIGITS),
 * with no limit on the exponent and no sum taken for 0: the steps of a
 * function.  The operands' exponents are within 200000 of 0.
 */
void number_add_at(struct number *result, const struct number *left, const struct number *right, int precision);
void number_subtract_at(struct number *result, const struct number *left, const struct number *right, int precision);
void number_multiply_at(struct number *result, const struct number *left, const struct number *right, int precision);

/*
 * Makes a value of a run of length digits (0 to NUMBER_MAKE_MAX), the first of
 * which stands for ten to the exponent, rounded to precision digits half to
 * even.  exact says whether the run itself is.  digits is not in *number.
 */
void number_make(struct number *number, const unsigned char *digits, int length, int exponent, int precision, int negative, int exact);

/*
 * Gives a worked-out value as an answer: rounded to NUMBER_DIGITS digits, 0
 * when it is too small, NUMBER_TOO_LARGE when it is too large.
 */
enum number_status number_finish(struct number *result, const struct number *value);

/* Rounds to digits digits (1 to NUMBER_DIGITS), half away from zero: what is shown. */
void number_round_shown(struct number *result, const struct number *value, int digits);

#endif
