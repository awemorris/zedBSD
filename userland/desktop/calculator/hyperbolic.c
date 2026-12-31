/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hyperbolic functions of the calculator and their inverses.
 *
 * They are made of the exponential and of ln(1 + x), worked out to
 * NUMBER_WORK_DIGITS digits and rounded once at the end.  Where a difference
 * of nearly equal numbers would lose digits, a series or ln(1 + x) takes its
 * place.  Nothing here allocates.
 */

#include "hyperbolic.h"

#include "function.h"
#include "number-root.h"

/* A series ends when a term is this far below the sum, past every working digit. */
#define HYPERBOLIC_SERIES_PLACES	47

/* The magnitude from which the exponential is beyond the largest number. */
#define HYPERBOLIC_EXP_LIMIT		30000L

/* The magnitude past which the hyperbolic tangent is 1 to every digit. */
#define HYPERBOLIC_TANH_LIMIT		60L

static void hyperbolic_exponentials(struct number *up, struct number *down, const struct number *value);
static void hyperbolic_sine_work(struct number *result, const struct number *value);
static void hyperbolic_cosine_work(struct number *result, const struct number *value);
static void hyperbolic_halve(struct number *result, const struct number *value);
static int hyperbolic_is_beyond(const struct number *value);
static int hyperbolic_series_done(const struct number *term, const struct number *sum);
static enum number_status hyperbolic_give(struct number *result, const struct number *value, int negative);

/*
 * Takes the hyperbolic sine.
 */
enum number_status
number_sinh(
	struct number *result,
	const struct number *value)
{
	struct number sine;
	enum number_status status;
	int beyond;

	/* sinh 0 is 0. */
	if (value->count == 0) {
		sine = *value;
		*result = sine;

		/* Succeeded: sinh 0. */
		return NUMBER_OK;
	}

	/* Far past the largest number there is nothing to work out. */
	beyond = hyperbolic_is_beyond(value);
	if (beyond != 0)
		return NUMBER_TOO_LARGE;

	/* Works the sine out and rounds it. */
	hyperbolic_sine_work(&sine, value);
	status = hyperbolic_give(result, &sine, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the sine. */
	return NUMBER_OK;
}

/*
 * Takes the hyperbolic cosine.
 */
enum number_status
number_cosh(
	struct number *result,
	const struct number *value)
{
	struct number cosine;
	enum number_status status;
	int beyond;

	/* cosh 0 is 1. */
	if (value->count == 0) {
		number_from_integer(&cosine, 1L);
		cosine.exact = value->exact;
		*result = cosine;

		/* Succeeded: cosh 0. */
		return NUMBER_OK;
	}

	/* Far past the largest number there is nothing to work out. */
	beyond = hyperbolic_is_beyond(value);
	if (beyond != 0)
		return NUMBER_TOO_LARGE;

	/* Works the cosine out and rounds it. */
	hyperbolic_cosine_work(&cosine, value);
	status = hyperbolic_give(result, &cosine, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the cosine. */
	return NUMBER_OK;
}

/*
 * Takes the hyperbolic tangent.
 */
enum number_status
number_tanh(
	struct number *result,
	const struct number *value)
{
	struct number sine;
	struct number cosine;
	struct number tangent;
	struct number limit;
	enum number_status status;
	int order;

	/* tanh 0 is 0. */
	if (value->count == 0) {
		tangent = *value;
		*result = tangent;

		/* Succeeded: tanh 0. */
		return NUMBER_OK;
	}

	/* A large value's tangent is 1 to every digit, with the sign of the value. */
	number_from_integer(&limit, HYPERBOLIC_TANH_LIMIT);
	order = number_compare_magnitude(value, &limit);
	if (order > 0) {
		number_from_integer(&tangent, 1L);
		status = hyperbolic_give(result, &tangent, value->negative);
		if (status != NUMBER_OK)
			return status;

		/* Succeeded: the tangent of a large value. */
		return NUMBER_OK;
	}

	/* The quotient of the two, both to the working digits. */
	hyperbolic_sine_work(&sine, value);
	hyperbolic_cosine_work(&cosine, value);
	number_divide_at(&tangent, &sine, &cosine, NUMBER_WORK_DIGITS);
	status = hyperbolic_give(result, &tangent, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the tangent. */
	return NUMBER_OK;
}

/*
 * Takes the inverse hyperbolic sine.
 */
enum number_status
number_arsinh(
	struct number *result,
	const struct number *value)
{
	struct number magnitude;
	struct number square;
	struct number one;
	struct number root;
	struct number quotient;
	struct number sum;
	struct number answer;
	enum number_status status;
	int negative;

	/* arsinh 0 is 0. */
	if (value->count == 0) {
		answer = *value;
		*result = answer;

		/* Succeeded: arsinh 0. */
		return NUMBER_OK;
	}

	/* ln(1 + a + a^2 / (1 + sqrt(1 + a^2))) of the magnitude a. */
	negative = value->negative;
	magnitude = *value;
	magnitude.negative = 0;
	number_from_integer(&one, 1L);
	number_multiply_at(&square, &magnitude, &magnitude, NUMBER_WORK_DIGITS);
	number_add_at(&root, &one, &square, NUMBER_WORK_DIGITS);
	number_square_root_at(&root, &root, NUMBER_WORK_DIGITS);
	number_add_at(&root, &one, &root, NUMBER_WORK_DIGITS);
	number_divide_at(&quotient, &square, &root, NUMBER_WORK_DIGITS);
	number_add_at(&sum, &magnitude, &quotient, NUMBER_WORK_DIGITS);
	number_ln_one_plus_work(&answer, &sum);
	status = hyperbolic_give(result, &answer, negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the value. */
	return NUMBER_OK;
}

/*
 * Takes the inverse hyperbolic cosine of a value of at least 1.
 */
enum number_status
number_arcosh(
	struct number *result,
	const struct number *value)
{
	struct number one;
	struct number two;
	struct number above;
	struct number root;
	struct number sum;
	struct number answer;
	enum number_status status;
	int order;

	/* No cosine is below 1. */
	number_from_integer(&one, 1L);
	order = number_compare(value, &one);
	if (order < 0)
		return NUMBER_NOT_REAL;

	/* arcosh 1 is 0. */
	if (order == 0) {
		number_zero(&answer);
		answer.exact = value->exact;
		*result = answer;

		/* Succeeded: arcosh 1. */
		return NUMBER_OK;
	}

	/* ln(1 + t + sqrt(t (t + 2))) where t is the value less 1. */
	number_subtract_at(&above, value, &one, NUMBER_WORK_DIGITS);
	number_from_integer(&two, 2L);
	number_add_at(&root, &above, &two, NUMBER_WORK_DIGITS);
	number_multiply_at(&root, &above, &root, NUMBER_WORK_DIGITS);
	number_square_root_at(&root, &root, NUMBER_WORK_DIGITS);
	number_add_at(&sum, &above, &root, NUMBER_WORK_DIGITS);
	number_ln_one_plus_work(&answer, &sum);
	status = hyperbolic_give(result, &answer, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the value. */
	return NUMBER_OK;
}

/*
 * Takes the inverse hyperbolic tangent of a value between -1 and 1.
 */
enum number_status
number_artanh(
	struct number *result,
	const struct number *value)
{
	struct number one;
	struct number magnitude;
	struct number twice;
	struct number rest;
	struct number ratio;
	struct number logarithm;
	struct number answer;
	enum number_status status;
	int order;
	int negative;

	/* A tangent is below 1 in magnitude; at 1 there is no answer. */
	number_from_integer(&one, 1L);
	order = number_compare_magnitude(value, &one);
	if (order == 0)
		return NUMBER_NOT_DEFINED;

	/* A value past 1 is no tangent. */
	if (order > 0)
		return NUMBER_NOT_REAL;

	/* artanh 0 is 0. */
	if (value->count == 0) {
		answer = *value;
		*result = answer;

		/* Succeeded: artanh 0. */
		return NUMBER_OK;
	}

	/* ln(1 + 2a / (1 - a)) / 2 of the magnitude a. */
	negative = value->negative;
	magnitude = *value;
	magnitude.negative = 0;
	number_add_at(&twice, &magnitude, &magnitude, NUMBER_WORK_DIGITS);
	number_subtract_at(&rest, &one, &magnitude, NUMBER_WORK_DIGITS);
	number_divide_at(&ratio, &twice, &rest, NUMBER_WORK_DIGITS);
	number_ln_one_plus_work(&logarithm, &ratio);
	hyperbolic_halve(&answer, &logarithm);
	status = hyperbolic_give(result, &answer, negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the value. */
	return NUMBER_OK;
}

/* Gives e to the value and e to minus it, for a magnitude below the limit. */
static void
hyperbolic_exponentials(
	struct number *up,
	struct number *down,
	const struct number *value)
{
	struct number one;

	/* The second is the reciprocal of the first. */
	number_exp_work(up, value);
	number_from_integer(&one, 1L);
	number_divide_at(down, &one, up, NUMBER_WORK_DIGITS);
}

/* Takes sinh of a value that is not 0, to the working digits. */
static void
hyperbolic_sine_work(
	struct number *result,
	const struct number *value)
{
	struct number one;
	struct number square;
	struct number term;
	struct number sum;
	struct number divisor;
	struct number up;
	struct number down;
	struct number difference;
	long n;
	int order;
	int done;

	/* A value of 1 or more loses no digit in the difference of the exponentials. */
	number_from_integer(&one, 1L);
	order = number_compare_magnitude(value, &one);
	if (order >= 0) {
		hyperbolic_exponentials(&up, &down, value);
		number_subtract_at(&difference, &up, &down, NUMBER_WORK_DIGITS);
		hyperbolic_halve(result, &difference);
		return;
	}

	/* A smaller one is summed: x + x^3 / 3! + x^5 / 5! + ... */
	number_multiply_at(&square, value, value, NUMBER_WORK_DIGITS);
	term = *value;
	sum = *value;
	n = 1;
	for (;;) {
		number_multiply_at(&term, &term, &square, NUMBER_WORK_DIGITS);
		number_from_integer(&divisor, (n + 1) * (n + 2));
		number_divide_at(&term, &term, &divisor, NUMBER_WORK_DIGITS);
		number_add_at(&sum, &sum, &term, NUMBER_WORK_DIGITS);
		done = hyperbolic_series_done(&term, &sum);
		if (done != 0)
			break;

		/* The next term takes the next two whole numbers. */
		n += 2;
	}

	/* Gives the sum of the series. */
	*result = sum;
}

/* Takes cosh of a value, to the working digits. */
static void
hyperbolic_cosine_work(
	struct number *result,
	const struct number *value)
{
	struct number up;
	struct number down;
	struct number total;

	/* The sum of the two exponentials never cancels. */
	hyperbolic_exponentials(&up, &down, value);
	number_add_at(&total, &up, &down, NUMBER_WORK_DIGITS);
	hyperbolic_halve(result, &total);
}

/* Halves a value, to the working digits. */
static void
hyperbolic_halve(
	struct number *result,
	const struct number *value)
{
	struct number two;

	/* Divides by 2. */
	number_from_integer(&two, 2L);
	number_divide_at(result, value, &two, NUMBER_WORK_DIGITS);
}

/* Tells whether the exponential of a value is far past the largest number. */
static int
hyperbolic_is_beyond(
	const struct number *value)
{
	struct number limit;
	int order;

	/* Compares the magnitude with the limit of the exponential. */
	number_from_integer(&limit, HYPERBOLIC_EXP_LIMIT);
	order = number_compare_magnitude(value, &limit);
	if (order >= 0)
		return 1;

	/* Succeeded: the exponential can be worked out. */
	return 0;
}

/* Tells whether a term of a series no longer changes its sum. */
static int
hyperbolic_series_done(
	const struct number *term,
	const struct number *sum)
{
	/* A zero term ends it. */
	if (term->count == 0)
		return 1;

	/* So does one past every working digit of the sum. */
	if (term->exponent < sum->exponent - HYPERBOLIC_SERIES_PLACES)
		return 1;

	/* Succeeded: the term still counts. */
	return 0;
}

/* Gives a worked-out value as an answer that is not exact, with a minus when negative. */
static enum number_status
hyperbolic_give(
	struct number *result,
	const struct number *value,
	int negative)
{
	struct number answer;
	enum number_status status;

	/* Gives the value its sign. */
	answer = *value;
	if (negative != 0)
		number_negate(&answer);

	/* A series never gives an exact value. */
	answer.exact = 0;

	/* Rounds it and puts it in range. */
	status = number_finish(result, &answer);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the answer. */
	return NUMBER_OK;
}
