/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The logarithms, exponentials, powers, roots and factorial of the
 * calculator.
 *
 * They are series of the decimal numbers, so that every machine gives the same
 * digits.  Each is worked out to NUMBER_WORK_DIGITS digits and rounded once,
 * to NUMBER_DIGITS, at the end.  Nothing here allocates.
 */

#include "function.h"

#include "number-root.h"

#include <assert.h>
#include <string.h>

/* A series ends when a term is this far below the sum, past every working digit. */
#define NUMBER_SERIES_PLACES	47

/* The magnitude from which the exponential is beyond the largest number. */
#define NUMBER_EXP_LIMIT	30000L

/*
 * The first 45 digits of pi, e, ln 10 and ln 2, correctly rounded; the first
 * three stand at the units and ln 2 one place below.  They never change.
 */
static const char number_pi_digits[] = "314159265358979323846264338327950288419716940";
static const char number_euler_digits[] = "271828182845904523536028747135266249775724709";
static const char number_ln_ten_digits[] = "230258509299404568401799145468436420760110149";
static const char number_ln_two_digits[] = "693147180559945309417232121458176568075500134";

static void number_constant(struct number *result, const char *digits, int exponent, int precision);
static int number_series_done(const struct number *term, const struct number *sum);
static void atanh_series(struct number *result, const struct number *z);
static void number_ln_ratio(struct number *result, const struct number *top, const struct number *bottom);
static enum number_status number_give_inexact(struct number *result, const struct number *value);
static enum number_status number_give_exp(struct number *result, const struct number *power, int negative);
static enum number_status number_log_base(struct number *result, const struct number *value, const char *base_digits, int base_exponent);
static int number_is_exact_one(const struct number *value);

/*
 * Takes the natural logarithm of a value above 0.
 */
enum number_status
number_ln(
	struct number *result,
	const struct number *value)
{
	struct number logarithm;
	enum number_status status;
	int one;

	/* Only a value above 0 has a logarithm. */
	if (value->count == 0 || value->negative != 0)
		return NUMBER_NOT_REAL;

	/* The logarithm of an exact 1 is exactly 0. */
	one = number_is_exact_one(value);
	if (one != 0) {
		number_zero(result);

		/* Succeeded: ln 1. */
		return NUMBER_OK;
	}

	/* Works it out and gives it. */
	number_ln_work(&logarithm, value);
	status = number_give_inexact(result, &logarithm);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the logarithm. */
	return NUMBER_OK;
}

/*
 * Takes the logarithm to the base 10 of a value above 0.
 *
 * That of a power of ten is exact when the value is.
 */
enum number_status
number_log10(
	struct number *result,
	const struct number *value)
{
	struct number whole;
	enum number_status status;

	/* Only a value above 0 has a logarithm. */
	if (value->count == 0 || value->negative != 0)
		return NUMBER_NOT_REAL;

	/* A power of ten has its exponent as its logarithm. */
	if (value->count == 1 && value->digit[0] == 1) {
		number_from_integer(&whole, (long)value->exponent);
		whole.exact = value->exact;
		*result = whole;

		/* Succeeded: the logarithm of a power of ten. */
		return NUMBER_OK;
	}

	/* Divides the natural logarithm by ln 10. */
	status = number_log_base(result, value, number_ln_ten_digits, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the logarithm. */
	return NUMBER_OK;
}

/*
 * Takes the logarithm to the base 2 of a value above 0.
 */
enum number_status
number_log2(
	struct number *result,
	const struct number *value)
{
	enum number_status status;
	int one;

	/* Only a value above 0 has a logarithm. */
	if (value->count == 0 || value->negative != 0)
		return NUMBER_NOT_REAL;

	/* The logarithm of an exact 1 is exactly 0. */
	one = number_is_exact_one(value);
	if (one != 0) {
		number_zero(result);

		/* Succeeded: log 1. */
		return NUMBER_OK;
	}

	/* Divides the natural logarithm by ln 2. */
	status = number_log_base(result, value, number_ln_two_digits, -1);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the logarithm. */
	return NUMBER_OK;
}

/*
 * Raises e to a power.
 */
enum number_status
number_exp(
	struct number *result,
	const struct number *value)
{
	struct number one;
	enum number_status status;

	/* e to 0 is 1. */
	if (value->count == 0) {
		number_from_integer(&one, 1L);
		one.exact = value->exact;
		*result = one;

		/* Succeeded: e to 0. */
		return NUMBER_OK;
	}

	/* Works out any other power. */
	status = number_give_exp(result, value, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the power. */
	return NUMBER_OK;
}

/*
 * Takes the real cube root of a value.
 */
enum number_status
number_cube_root(
	struct number *result,
	const struct number *value)
{
	struct number magnitude;
	struct number logarithm;
	struct number third;
	struct number three;
	enum number_status status;
	int negative;

	/* The cube root of 0 is 0. */
	if (value->count == 0) {
		magnitude = *value;
		*result = magnitude;

		/* Succeeded: the root of 0. */
		return NUMBER_OK;
	}

	/* The root of the magnitude takes the sign of the value. */
	negative = value->negative;
	magnitude = *value;
	magnitude.negative = 0;

	/* A third of the logarithm, raised again. */
	number_ln_work(&logarithm, &magnitude);
	number_from_integer(&three, 3L);
	number_divide_at(&third, &logarithm, &three, NUMBER_WORK_DIGITS);
	status = number_give_exp(result, &third, negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the cube root. */
	return NUMBER_OK;
}

/*
 * Raises a base to a power.
 */
enum number_status
number_power(
	struct number *result,
	const struct number *base,
	const struct number *power)
{
	struct number whole;
	struct number magnitude;
	struct number logarithm;
	struct number product;
	struct number zero;
	enum number_status status;
	long times;
	int is_whole;
	int fits;
	int odd;

	/* A whole power small enough is multiplied out, which keeps exact digits. */
	times = 0;
	is_whole = number_is_whole(power, &whole);
	fits = 0;
	if (is_whole != 0)
		fits = number_to_long(&whole, &times);

	/* Multiplies out the whole power. */
	if (fits != 0 &&
	    times >= -NUMBER_POWER_WHOLE_MAX &&
	    times <= NUMBER_POWER_WHOLE_MAX) {
		status = number_power_whole(result, base, times);
		if (status != NUMBER_OK)
			return status;

		/* Succeeded: the result holds the whole power. */
		return NUMBER_OK;
	}

	/* 0 to a positive power is 0, to a negative one a division by 0. */
	if (base->count == 0) {
		if (power->negative != 0)
			return NUMBER_DIVIDE_BY_ZERO;

		/* Gives the zero base back. */
		zero = *base;
		*result = zero;

		/* Succeeded: 0 to a positive power. */
		return NUMBER_OK;
	}

	/* A negative base has a real power only for a whole one, whose oddness gives the sign. */
	odd = 0;
	if (base->negative != 0) {
		if (is_whole == 0)
			return NUMBER_NOT_REAL;

		/* The oddness of the whole power gives the sign. */
		odd = number_whole_is_odd(&whole);
	}

	/* The power is e to the power times the logarithm of the magnitude. */
	magnitude = *base;
	magnitude.negative = 0;
	number_ln_work(&logarithm, &magnitude);
	number_multiply_at(&product, power, &logarithm, NUMBER_WORK_DIGITS);
	status = number_give_exp(result, &product, odd);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the power. */
	return NUMBER_OK;
}

/*
 * Takes the index-th root of a value.
 */
enum number_status
number_root(
	struct number *result,
	const struct number *index,
	const struct number *value)
{
	struct number whole;
	struct number two;
	struct number magnitude;
	struct number logarithm;
	struct number quotient;
	enum number_status status;
	int is_whole;
	int odd;
	int negative;
	int order;

	/* There is no zeroth root. */
	if (index->count == 0)
		return NUMBER_DIVIDE_BY_ZERO;

	/* The root of 0 is 0, and a negative index divides by it. */
	if (value->count == 0) {
		if (index->negative != 0)
			return NUMBER_DIVIDE_BY_ZERO;

		/* Gives the zero value back. */
		magnitude = *value;
		*result = magnitude;

		/* Succeeded: the root of 0. */
		return NUMBER_OK;
	}

	/* A negative value has a real root only for an odd whole index, and keeps its sign. */
	negative = 0;
	if (value->negative != 0) {
		is_whole = number_is_whole(index, &whole);
		if (is_whole == 0)
			return NUMBER_NOT_REAL;

		/* The oddness of the index decides. */
		odd = number_whole_is_odd(&whole);
		if (odd == 0)
			return NUMBER_NOT_REAL;

		/* The root of a negative value is negative. */
		negative = 1;
	} else {
		/* The square root is worked out digit by digit, so a square's stays exact. */
		number_from_integer(&two, 2L);
		order = number_compare(index, &two);
		if (order == 0) {
			status = number_square_root(result, value);
			if (status != NUMBER_OK)
				return status;

			/* Succeeded: the result holds the square root. */
			return NUMBER_OK;
		}
	}

	/* The root is e to the logarithm of the magnitude over the index. */
	magnitude = *value;
	magnitude.negative = 0;
	number_ln_work(&logarithm, &magnitude);
	number_divide_at(&quotient, &logarithm, index, NUMBER_WORK_DIGITS);
	status = number_give_exp(result, &quotient, negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the root. */
	return NUMBER_OK;
}

/*
 * Gives the factorial of a whole number from 0 to NUMBER_FACTORIAL_MAX.
 */
enum number_status
number_factorial(
	struct number *result,
	const struct number *value)
{
	struct number whole;
	struct number product;
	struct number factor;
	enum number_status status;
	long last;
	long i;
	int is_whole;
	int fits;

	/* Only a whole number that is not negative has a factorial. */
	is_whole = number_is_whole(value, &whole);
	if (is_whole == 0)
		return NUMBER_NOT_DEFINED;

	/* A negative whole number has none either. */
	if (whole.negative != 0)
		return NUMBER_NOT_DEFINED;

	/* A larger one is beyond the numbers. */
	last = 0;
	fits = number_to_long(&whole, &last);
	if (fits == 0 || last > NUMBER_FACTORIAL_MAX)
		return NUMBER_TOO_LARGE;

	/* Multiplies up from 1; no digit is dropped while the product fits. */
	number_from_integer(&product, 1L);
	for (i = 2; i <= last; i++) {
		number_from_integer(&factor, i);
		number_multiply_at(&product, &product, &factor, NUMBER_WORK_DIGITS);
	}

	/* Rounds to the answer's digits and puts it in range. */
	status = number_finish(result, &product);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the factorial. */
	return NUMBER_OK;
}

/*
 * Sets pi, rounded to the digits of an answer.
 */
void
number_pi(
	struct number *result)
{
	/* The constant is never exact. */
	number_constant(result, number_pi_digits, 0, NUMBER_DIGITS);
}

/*
 * Sets e, rounded to the digits of an answer.
 */
void
number_euler(
	struct number *result)
{
	/* The constant is never exact. */
	number_constant(result, number_euler_digits, 0, NUMBER_DIGITS);
}

/*
 * Takes the natural logarithm of a value above 0, to the working digits.
 */
void
number_ln_work(
	struct number *result,
	const struct number *value)
{
	static const unsigned char split_digits[] = {3, 1, 6};
	struct number mantissa;
	struct number split;
	struct number one;
	struct number top;
	struct number bottom;
	struct number logarithm;
	struct number ten;
	struct number tens;
	int exponent;
	int order;

	assert(value->count != 0);
	assert(value->negative == 0);

	/*
	 * Writes the value as a mantissa times ten to an exponent, the mantissa
	 * between 0.316 and 3.16: a value near 1 keeps the exponent 0, and no
	 * digit is lost taking nearly equal numbers from each other.
	 */
	mantissa = *value;
	mantissa.exponent = 0;
	exponent = value->exponent;
	number_make(&split, split_digits, 3, 0, NUMBER_WORK_DIGITS, 0, 1);
	order = number_compare_magnitude(&mantissa, &split);
	if (order > 0) {
		mantissa.exponent = -1;
		exponent++;
	}

	/* ln m is twice the atanh of (m - 1) / (m + 1). */
	number_from_integer(&one, 1L);
	number_subtract_at(&top, &mantissa, &one, NUMBER_WORK_DIGITS);
	number_add_at(&bottom, &mantissa, &one, NUMBER_WORK_DIGITS);
	number_ln_ratio(&logarithm, &top, &bottom);

	/* Adds the exponent times ln 10. */
	if (exponent != 0) {
		number_constant(&ten, number_ln_ten_digits, 0, NUMBER_WORK_DIGITS);
		number_from_integer(&tens, (long)exponent);
		number_multiply_at(&tens, &tens, &ten, NUMBER_WORK_DIGITS);
		number_add_at(&logarithm, &tens, &logarithm, NUMBER_WORK_DIGITS);
	}

	/* Gives the logarithm of the value. */
	*result = logarithm;
}

/*
 * Takes ln(1 + value) of a value above -1, to the working digits.
 */
void
number_ln_one_plus_work(
	struct number *result,
	const struct number *value)
{
	static const unsigned char low_digits[] = {6};
	struct number low;
	struct number high;
	struct number one;
	struct number two;
	struct number argument;
	struct number sum;
	int below;
	int above;

	/* ln 1 is 0. */
	if (value->count == 0) {
		argument = *value;
		*result = argument;
		return;
	}

	/* From -0.6 to 2 the ratio stays small enough for the series, without 1 + value. */
	number_make(&low, low_digits, 1, -1, NUMBER_WORK_DIGITS, 1, 1);
	number_from_integer(&high, 2L);
	below = number_compare(value, &low);
	above = number_compare(value, &high);
	if (below >= 0 && above <= 0) {
		/* ln(1 + u) is twice the atanh of u / (u + 2). */
		argument = *value;
		number_from_integer(&two, 2L);
		number_add_at(&sum, &argument, &two, NUMBER_WORK_DIGITS);
		number_ln_ratio(result, &argument, &sum);
		return;
	}

	/* Elsewhere 1 + value loses nothing that matters. */
	number_from_integer(&one, 1L);
	number_add_at(&sum, &one, value, NUMBER_WORK_DIGITS);
	number_ln_work(result, &sum);
}

/*
 * Raises e to a value of magnitude below 30000, to the working digits.
 */
void
number_exp_work(
	struct number *result,
	const struct number *value)
{
	struct number ten;
	struct number quotient;
	struct number whole;
	struct number shift;
	struct number rest;
	struct number sum;
	struct number term;
	struct number divisor;
	long places;
	long n;
	int done;

	/* Takes out the nearest whole multiple of ln 10, which becomes the exponent. */
	number_constant(&ten, number_ln_ten_digits, 0, NUMBER_WORK_DIGITS);
	number_divide_at(&quotient, value, &ten, NUMBER_WORK_DIGITS);
	number_nearest_whole(&whole, &quotient);

	/* The multiple fits a long since the value is below the limit. */
	places = 0;
	number_to_long(&whole, &places);
	number_from_integer(&shift, places);
	number_multiply_at(&shift, &shift, &ten, NUMBER_WORK_DIGITS);
	number_subtract_at(&rest, value, &shift, NUMBER_WORK_DIGITS);

	/* Sums the powers of what is left, each over its factorial. */
	number_from_integer(&sum, 1L);
	number_from_integer(&term, 1L);
	n = 1;
	for (;;) {
		number_multiply_at(&term, &term, &rest, NUMBER_WORK_DIGITS);
		number_from_integer(&divisor, n);
		number_divide_at(&term, &term, &divisor, NUMBER_WORK_DIGITS);
		number_add_at(&sum, &sum, &term, NUMBER_WORK_DIGITS);
		done = number_series_done(&term, &sum);
		if (done != 0)
			break;

		/* The next term has one more factor. */
		n++;
	}

	/* The multiple of ln 10 is a power of ten; the sum is never 0. */
	sum.exponent += (int)places;
	*result = sum;
}

/*
 * Sets pi to the working digits.
 */
void
number_pi_work(
	struct number *result)
{
	/* The constant is never exact. */
	number_constant(result, number_pi_digits, 0, NUMBER_WORK_DIGITS);
}

/* Makes a constant of its digits, the first at the given exponent. */
static void
number_constant(
	struct number *result,
	const char *digits,
	int exponent,
	int precision)
{
	unsigned char run[NUMBER_WORK_DIGITS];
	size_t length;
	size_t i;

	/* Turns the characters into digits. */
	length = strlen(digits);
	assert(length <= NUMBER_WORK_DIGITS);
	for (i = 0; i < length; i++)
		run[i] = (unsigned char)(digits[i] - '0');

	/* A constant is never exact. */
	number_make(result, run, (int)length, exponent, precision, 0, 0);
}

/* Tells whether a term of a series no longer changes its sum. */
static int
number_series_done(
	const struct number *term,
	const struct number *sum)
{
	/* A zero term ends it. */
	if (term->count == 0)
		return 1;

	/* So does one past every working digit of the sum. */
	if (term->exponent < sum->exponent - NUMBER_SERIES_PLACES)
		return 1;

	/* Succeeded: the term still counts. */
	return 0;
}

/* Sums atanh(z) = z + z^3 / 3 + z^5 / 5 + ... for a z of magnitude at most 0.52. */
static void
atanh_series(
	struct number *result,
	const struct number *z)
{
	struct number square;
	struct number power;
	struct number sum;
	struct number term;
	struct number divisor;
	long k;
	int done;

	/* Starts with the first term. */
	number_multiply_at(&square, z, z, NUMBER_WORK_DIGITS);
	power = *z;
	sum = *z;
	k = 1;

	/* Adds each odd power over its exponent. */
	for (;;) {
		number_multiply_at(&power, &power, &square, NUMBER_WORK_DIGITS);
		k += 2;
		number_from_integer(&divisor, k);
		number_divide_at(&term, &power, &divisor, NUMBER_WORK_DIGITS);
		number_add_at(&sum, &sum, &term, NUMBER_WORK_DIGITS);
		done = number_series_done(&term, &sum);
		if (done != 0)
			break;
	}

	/* Gives the sum of the series. */
	*result = sum;
}

/* Gives twice the atanh of top / bottom. */
static void
number_ln_ratio(
	struct number *result,
	const struct number *top,
	const struct number *bottom)
{
	struct number z;
	struct number half;

	/* Sums the series of the ratio, then takes it twice. */
	number_divide_at(&z, top, bottom, NUMBER_WORK_DIGITS);
	atanh_series(&half, &z);
	number_add_at(result, &half, &half, NUMBER_WORK_DIGITS);
}

/* Gives a worked-out value as an answer that is not exact. */
static enum number_status
number_give_inexact(
	struct number *result,
	const struct number *value)
{
	struct number answer;
	enum number_status status;

	/* A series never gives an exact value. */
	answer = *value;
	answer.exact = 0;

	/* Rounds it and puts it in range. */
	status = number_finish(result, &answer);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the answer. */
	return NUMBER_OK;
}

/* Gives e to a power as an answer, with a minus when negative. */
static enum number_status
number_give_exp(
	struct number *result,
	const struct number *power,
	int negative)
{
	struct number limit;
	struct number value;
	enum number_status status;
	int order;

	/* A power far out of range is too large, or too small to be anything but 0. */
	number_from_integer(&limit, NUMBER_EXP_LIMIT);
	order = number_compare_magnitude(power, &limit);
	if (order >= 0) {
		if (power->negative == 0)
			return NUMBER_TOO_LARGE;

		/* Makes the 0, which is not exact. */
		number_zero(&value);
		value.exact = 0;
		*result = value;

		/* Succeeded: the answer is below the smallest number. */
		return NUMBER_OK;
	}

	/* Works it out and gives the sign. */
	number_exp_work(&value, power);
	if (negative != 0)
		number_negate(&value);

	/* The answer of a series is rounded and marked as not exact. */
	status = number_give_inexact(result, &value);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the answer. */
	return NUMBER_OK;
}

/* Gives the logarithm of a value above 0 to a base whose logarithm is a constant. */
static enum number_status
number_log_base(
	struct number *result,
	const struct number *value,
	const char *base_digits,
	int base_exponent)
{
	struct number logarithm;
	struct number base;
	struct number quotient;
	enum number_status status;

	/* Divides the natural logarithm by that of the base. */
	number_ln_work(&logarithm, value);
	number_constant(&base, base_digits, base_exponent, NUMBER_WORK_DIGITS);
	number_divide_at(&quotient, &logarithm, &base, NUMBER_WORK_DIGITS);
	status = number_give_inexact(result, &quotient);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the logarithm. */
	return NUMBER_OK;
}

/* Tells whether a value is an exact 1. */
static int
number_is_exact_one(
	const struct number *value)
{
	/* The digit 1 alone at the units, with nothing dropped. */
	if (value->exact != 0 &&
	    value->count == 1 &&
	    value->digit[0] == 1 &&
	    value->exponent == 0)
		return 1;

	/* Succeeded: any other value is not. */
	return 0;
}
