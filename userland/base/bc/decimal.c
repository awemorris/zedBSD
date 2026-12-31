/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decimal numbers of bc (POSIX XCU bc), on the whole numbers of
 * number.c.  A number is a whole number and a scale, the number of digits
 * after the point; an operation first brings its operands to the scales it
 * needs by multiplying or dividing by powers of ten.  Digits cut off are
 * cut toward zero.
 */

#include "userland/base/bc/decimal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The largest power bc_number_power takes at once. */
#define DECIMAL_POWER_STEP	100000U

/* The bases text is read in and written in. */
#define DECIMAL_INPUT_MAXIMUM	16U
#define DECIMAL_OUTPUT_MAXIMUM	100U

/* A growing string. */
struct text_buffer {
	char *data;
	size_t length;
	size_t capacity;
};

static void number_take(struct bc_number *destination, struct bc_number *source);
static void decimal_move(struct bc_decimal *destination, struct bc_decimal *source);
static int number_small(struct bc_number *result, unsigned value);
static int number_magnitude(struct bc_number *result, const struct bc_number *source);
static int number_digits(const struct bc_number *number, size_t *count);
static int power_of_ten(struct bc_number *result, size_t exponent);
static int rescale(struct bc_decimal *result, const struct bc_decimal *source, size_t scale);
static int add_or_subtract(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right, int subtract);
static int integer_square_root(struct bc_number *result, const struct bc_number *number);
static int digit_value(char character);
static int digits_to_number(struct bc_number *result, const unsigned char *digits, size_t count, unsigned base);
static int text_append(struct text_buffer *buffer, char character);
static int text_append_string(struct text_buffer *buffer, const char *string);
static int text_digit(struct text_buffer *buffer, unsigned digit, unsigned base, int spaced);
static int divide_by_small(struct bc_number *quotient, unsigned *remainder, const struct bc_number *number, const struct bc_number *divisor);
static char *format_decimal(const struct bc_decimal *number);
static char *format_radix(const struct bc_decimal *number, unsigned base);
static int write_integer_part(struct text_buffer *out, const struct bc_number *whole, unsigned base);
static int write_fraction_part(struct text_buffer *out, const struct bc_number *fraction, const struct bc_number *unit, unsigned base);

/*
 * Makes a number zero with scale 0, holding no memory.
 */
void
bc_decimal_init(
	struct bc_decimal *number)
{
	/* No digits and no fraction. */
	bc_number_init(&number->value);
	number->scale = 0;
}

/*
 * Frees what a number holds and makes it zero.
 */
void
bc_decimal_free(
	struct bc_decimal *number)
{
	/* The digits, and the scale with them. */
	bc_number_free(&number->value);
	number->scale = 0;
}

/*
 * Copies a number and its scale.
 */
int
bc_decimal_copy(
	struct bc_decimal *result,
	const struct bc_decimal *source)
{
	struct bc_decimal copy;
	int status;

	/* A copy of the digits, then into place. */
	bc_decimal_init(&copy);
	status = bc_number_copy(&copy.value, &source->value);
	if (status != 0)
		return -1;
	copy.scale = source->scale;
	decimal_move(result, &copy);

	/* Succeeded: the copy. */
	return 0;
}

/*
 * Makes a number of a long, with scale 0.
 */
int
bc_decimal_from_long(
	struct bc_decimal *result,
	long value)
{
	struct bc_decimal number;
	char text[sizeof(long) * CHAR_BIT + 2];
	int length;
	int status;

	/* The decimal text of the value. */
	length = snprintf(text, sizeof(text), "%ld", value);
	bc_decimal_init(&number);
	status = bc_number_from_decimal(&number.value, text, (size_t)length);
	if (status != 0)
		return -1;
	decimal_move(result, &number);

	/* Succeeded: the number. */
	return 0;
}

/*
 * Reads a number written in a base of 2 to 16 with the digits 0-9 and A-F
 * and at most one point.  A number of one digit has that digit's value in
 * any base; in a longer one, a digit of the base or more counts as the
 * largest digit of the base.  The scale is the number of digits written
 * after the point.
 */
int
bc_decimal_parse(
	struct bc_decimal *result,
	const char *text,
	size_t length,
	unsigned base)
{
	struct bc_decimal number;
	struct bc_number whole;
	struct bc_number fraction;
	struct bc_number unit;
	struct bc_number numerator;
	struct bc_number denominator;
	struct bc_number base_number;
	struct bc_number places;
	struct bc_number rest;
	unsigned char *digits;
	size_t count;
	size_t fraction_count;
	size_t index;
	size_t points;
	char places_text[32];
	int places_length;
	int value;
	int status;

	/* Only the bases bc reads. */
	if (base < 2U || base > DECIMAL_INPUT_MAXIMUM) {
		errno = EINVAL;
		return -1;
	}

	/* The digits, their values, and how many follow the point. */
	digits = malloc(length + 1U);
	if (digits == NULL)
		return -1;
	count = 0;
	fraction_count = 0;
	points = 0;
	for (index = 0; index < length; index++) {
		/* A point is counted apart from the digits. */
		if (text[index] == '.') {
			points++;
			continue;
		}

		/* Anything but a digit is refused. */
		value = digit_value(text[index]);
		if (value < 0) {
			free(digits);
			errno = EINVAL;
			return -1;
		}
		/* The digit, and whether it is in the fraction. */
		digits[count] = (unsigned char)value;
		count++;
		if (points != 0)
			fraction_count++;
	}

	/* A number has a digit and at most one point. */
	if (count == 0 || points > 1U) {
		free(digits);
		errno = EINVAL;
		return -1;
	}

	/* Digits past the base count as the largest, but in a number of one digit. */
	if (count > 1U || fraction_count != 0) {
		for (index = 0; index < count; index++) {
			if (digits[index] >= base)
				digits[index] = (unsigned char)(base - 1U);
		}
	}

	/* Nothing is held yet. */
	bc_decimal_init(&number);
	bc_number_init(&whole);
	bc_number_init(&fraction);
	bc_number_init(&unit);
	bc_number_init(&numerator);
	bc_number_init(&denominator);
	bc_number_init(&base_number);
	bc_number_init(&places);
	bc_number_init(&rest);
	status = -1;

	/* One digit is its value; base 10 needs no conversion either. */
	if (count == 1U && fraction_count == 0) {
		status = number_small(&number.value, digits[0]);
		goto done;
	}
	if (base == 10U) {
		status = digits_to_number(&number.value, digits, count, base);
		number.scale = fraction_count;
		goto done;
	}

	/* The integer part. */
	status = digits_to_number(&whole, digits, count - fraction_count, base);
	if (status != 0)
		goto done;

	/* The fraction is its digits over base to their count, cut to as many decimal digits. */
	if (fraction_count != 0) {
		status = digits_to_number(&fraction, digits + count - fraction_count, fraction_count, base);
		if (status != 0)
			goto done;
		status = power_of_ten(&unit, fraction_count);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&numerator, &fraction, &unit);
		if (status != 0)
			goto done;
		places_length = snprintf(places_text, sizeof(places_text), "%zu", fraction_count);
		status = bc_number_from_decimal(&places, places_text, (size_t)places_length);
		if (status != 0)
			goto done;
		status = number_small(&base_number, base);
		if (status != 0)
			goto done;
		status = bc_number_power(&denominator, &base_number, &places);
		if (status != 0)
			goto done;
		status = bc_number_divide(&fraction, &rest, &numerator, &denominator);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&numerator, &whole, &unit);
		if (status != 0)
			goto done;
		status = bc_number_add(&number.value, &numerator, &fraction);
		if (status != 0)
			goto done;
		number.scale = fraction_count;
	} else {
		status = bc_number_copy(&number.value, &whole);
	}

done:
	free(digits);
	bc_number_free(&whole);
	bc_number_free(&fraction);
	bc_number_free(&unit);
	bc_number_free(&numerator);
	bc_number_free(&denominator);
	bc_number_free(&base_number);
	bc_number_free(&places);
	bc_number_free(&rest);

	/* A failure leaves the result as it was. */
	if (status != 0) {
		bc_decimal_free(&number);
		return -1;
	}

	/* Succeeded: the number read. */
	decimal_move(result, &number);
	return 0;
}

/*
 * Adds two numbers; the sum has the larger of their scales.
 */
int
bc_decimal_add(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right)
{
	int status;

	/* The sum at the larger scale. */
	status = add_or_subtract(result, left, right, 0);
	if (status != 0)
		return -1;

	/* Succeeded: the sum. */
	return 0;
}

/*
 * Subtracts right from left; the difference has the larger of their scales.
 */
int
bc_decimal_subtract(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right)
{
	int status;

	/* The difference at the larger scale. */
	status = add_or_subtract(result, left, right, 1);
	if (status != 0)
		return -1;

	/* Succeeded: the difference. */
	return 0;
}

/*
 * Multiplies two numbers.  The product keeps min(sa+sb, max(scale, sa, sb))
 * digits after the point.
 */
int
bc_decimal_multiply(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	size_t scale)
{
	struct bc_decimal product;
	size_t full;
	size_t kept;
	int status;

	/* The scale of the full product. */
	if (left->scale > SIZE_MAX - right->scale) {
		errno = ERANGE;
		return -1;
	}
	full = left->scale + right->scale;

	/* What of it is kept. */
	kept = scale;
	if (left->scale > kept)
		kept = left->scale;
	if (right->scale > kept)
		kept = right->scale;
	if (kept > full)
		kept = full;

	/* The product, then cut. */
	bc_decimal_init(&product);
	status = bc_number_multiply(&product.value, &left->value, &right->value);
	if (status != 0)
		return -1;
	product.scale = full;
	status = rescale(&product, &product, kept);
	if (status != 0) {
		bc_decimal_free(&product);
		return -1;
	}

	/* Succeeded: the product. */
	decimal_move(result, &product);
	return 0;
}

/*
 * Divides left by right, to scale digits after the point, cut toward zero.
 */
int
bc_decimal_divide(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	size_t scale)
{
	struct bc_decimal quotient;
	struct bc_number power;
	struct bc_number shifted;
	struct bc_number rest;
	const struct bc_number *numerator;
	const struct bc_number *denominator;
	size_t needed;
	int status;

	/* Division by zero. */
	if (right->value.sign == 0) {
		errno = EDOM;
		return -1;
	}

	/* The powers of ten that give the quotient its scale. */
	if (scale > SIZE_MAX - right->scale) {
		errno = ERANGE;
		return -1;
	}
	needed = scale + right->scale;

	/* Nothing is held yet, and the operands stand as they are. */
	bc_decimal_init(&quotient);
	bc_number_init(&power);
	bc_number_init(&shifted);
	bc_number_init(&rest);
	numerator = &left->value;
	denominator = &right->value;

	/* The dividend grows, or else the divisor: no digit of either is lost. */
	if (needed >= left->scale) {
		status = power_of_ten(&power, needed - left->scale);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&shifted, &left->value, &power);
		numerator = &shifted;
	} else {
		status = power_of_ten(&power, left->scale - needed);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&shifted, &right->value, &power);
		denominator = &shifted;
	}
	if (status != 0)
		goto done;

	/* The whole quotient is the quotient at scale. */
	status = bc_number_divide(&quotient.value, &rest, numerator, denominator);
	quotient.scale = scale;

done:
	bc_number_free(&power);
	bc_number_free(&shifted);
	bc_number_free(&rest);

	/* A failure leaves the result as it was. */
	if (status != 0) {
		bc_decimal_free(&quotient);
		return -1;
	}

	/* Succeeded: the quotient. */
	decimal_move(result, &quotient);
	return 0;
}

/*
 * The remainder of bc: left - (left / right) * right, the quotient taken to
 * scale digits.
 */
int
bc_decimal_remainder(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	size_t scale)
{
	struct bc_decimal quotient;
	struct bc_decimal product;
	int status;

	/* The quotient at scale. */
	bc_decimal_init(&quotient);
	bc_decimal_init(&product);
	status = bc_decimal_divide(&quotient, left, right, scale);
	if (status != 0)
		return -1;

	/* Its product with the divisor, exactly. */
	status = bc_number_multiply(&product.value, &quotient.value, &right->value);
	if (status == 0) {
		product.scale = scale + right->scale;
		status = bc_decimal_subtract(result, left, &product);
	}
	bc_decimal_free(&quotient);
	bc_decimal_free(&product);
	if (status != 0)
		return -1;

	/* Succeeded: what is left. */
	return 0;
}

/*
 * Raises base to the integer part of exponent.  A positive power keeps
 * min(sa*e, max(scale, sa)) digits, a negative one scale digits of the
 * reciprocal of the full power, and the power zero is 1.
 */
int
bc_decimal_power(
	struct bc_decimal *result,
	const struct bc_decimal *base,
	const struct bc_decimal *exponent,
	size_t scale)
{
	struct bc_decimal whole;
	struct bc_decimal raised;
	struct bc_decimal one;
	struct bc_number magnitude;
	unsigned long long times;
	size_t full;
	size_t kept;
	int negative;
	int status;

	/* Nothing is held yet. */
	bc_decimal_init(&whole);
	bc_decimal_init(&raised);
	bc_decimal_init(&one);
	bc_number_init(&magnitude);

	/* The exponent is its integer part, and its sign is kept apart. */
	status = rescale(&whole, exponent, 0);
	if (status != 0)
		goto done;
	negative = 0;
	if (whole.value.sign < 0)
		negative = 1;
	status = number_magnitude(&magnitude, &whole.value);
	if (status != 0)
		goto done;
	status = bc_number_to_ull(&magnitude, &times);
	if (status != 0) {
		errno = ERANGE;
		goto done;
	}

	/* The power zero is 1. */
	if (times == 0) {
		status = bc_decimal_from_long(&raised, 1);
		goto done;
	}

	/* A zero base has no reciprocal. */
	if (negative && base->value.sign == 0) {
		errno = EDOM;
		status = -1;
		goto done;
	}

	/* The full power, whose scale is sa*e. */
	if (base->scale != 0 && times > SIZE_MAX / base->scale) {
		errno = ERANGE;
		status = -1;
		goto done;
	}
	full = base->scale * (size_t)times;
	status = bc_number_power(&raised.value, &base->value, &magnitude);
	if (status != 0)
		goto done;
	raised.scale = full;

	/* The reciprocal of the full power, or the power cut. */
	if (negative) {
		status = bc_decimal_from_long(&one, 1);
		if (status != 0)
			goto done;
		status = bc_decimal_divide(&raised, &one, &raised, scale);
	} else {
		kept = scale;
		if (base->scale > kept)
			kept = base->scale;
		if (full < kept)
			kept = full;
		status = rescale(&raised, &raised, kept);
	}

done:
	bc_decimal_free(&whole);
	bc_decimal_free(&one);
	bc_number_free(&magnitude);

	/* A failure leaves the result as it was. */
	if (status != 0) {
		bc_decimal_free(&raised);
		return -1;
	}

	/* Succeeded: the power. */
	decimal_move(result, &raised);
	return 0;
}

/*
 * The square root, to the larger of scale and the argument's scale, cut.
 */
int
bc_decimal_sqrt(
	struct bc_decimal *result,
	const struct bc_decimal *source,
	size_t scale)
{
	struct bc_decimal root;
	struct bc_number power;
	struct bc_number radicand;
	size_t kept;
	int status;

	/* A negative number has no root. */
	if (source->value.sign < 0) {
		errno = EDOM;
		return -1;
	}

	/* The scale of the root, and room for twice it. */
	kept = scale;
	if (source->scale > kept)
		kept = source->scale;
	if (kept > SIZE_MAX / 2U) {
		errno = ERANGE;
		return -1;
	}

	/* Nothing is held yet. */
	bc_decimal_init(&root);
	bc_number_init(&power);
	bc_number_init(&radicand);

	/* The root of value * 10^(2R - sa) is the root at scale R. */
	status = power_of_ten(&power, 2U * kept - source->scale);
	if (status != 0)
		goto done;
	status = bc_number_multiply(&radicand, &source->value, &power);
	if (status != 0)
		goto done;
	status = integer_square_root(&root.value, &radicand);
	root.scale = kept;

done:
	bc_number_free(&power);
	bc_number_free(&radicand);

	/* A failure leaves the result as it was. */
	if (status != 0) {
		bc_decimal_free(&root);
		return -1;
	}

	/* Succeeded: the root. */
	decimal_move(result, &root);
	return 0;
}

/*
 * Negates a number.
 */
int
bc_decimal_negate(
	struct bc_decimal *result,
	const struct bc_decimal *source)
{
	struct bc_decimal negated;
	int status;

	/* The negated digits, then into place. */
	bc_decimal_init(&negated);
	status = bc_number_negate(&negated.value, &source->value);
	if (status != 0)
		return -1;
	negated.scale = source->scale;
	decimal_move(result, &negated);

	/* Succeeded: the negation. */
	return 0;
}

/*
 * Compares two numbers by value: order is below, equal to or above 0 as left
 * is below, equal to or above right.
 */
int
bc_decimal_compare(
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	int *order)
{
	struct bc_decimal difference;
	int status;

	/* The sign of the difference. */
	bc_decimal_init(&difference);
	status = bc_decimal_subtract(&difference, left, right);
	if (status != 0)
		return -1;
	*order = difference.value.sign;
	bc_decimal_free(&difference);

	/* Succeeded: the order. */
	return 0;
}

/*
 * Returns whether a number is zero.
 */
int
bc_decimal_is_zero(
	const struct bc_decimal *number)
{
	/* A zero value has no sign. */
	if (number->value.sign == 0)
		return 1;
	return 0;
}

/*
 * The significant digits of a number: the digits of its value, or its scale
 * when that is more, and at least 1.
 */
int
bc_decimal_length(
	const struct bc_decimal *number,
	size_t *length)
{
	size_t count;
	int status;

	/* The digits of the value; zero has none. */
	status = number_digits(&number->value, &count);
	if (status != 0)
		return -1;
	if (number->scale > count)
		count = number->scale;
	if (count == 0)
		count = 1;

	/* Succeeded: the count. */
	*length = count;
	return 0;
}

/*
 * The integer part of a number as a long.
 */
int
bc_decimal_to_long(
	const struct bc_decimal *number,
	long *value)
{
	struct bc_decimal whole;
	struct bc_number magnitude;
	unsigned long long amount;
	unsigned long long limit;
	int negative;
	int status;

	/* The integer part and its magnitude. */
	bc_decimal_init(&whole);
	bc_number_init(&magnitude);
	status = rescale(&whole, number, 0);
	if (status != 0)
		return -1;
	negative = 0;
	if (whole.value.sign < 0)
		negative = 1;
	status = number_magnitude(&magnitude, &whole.value);
	bc_decimal_free(&whole);
	if (status != 0)
		return -1;

	/* It must fit, the lowest long included. */
	limit = (unsigned long long)LONG_MAX;
	if (negative)
		limit = limit + 1U;
	amount = 0;
	status = bc_number_to_ull(&magnitude, &amount);
	bc_number_free(&magnitude);
	if (status != 0 || amount > limit) {
		errno = ERANGE;
		return -1;
	}

	/* Succeeded: the value with its sign. */
	if (negative && amount != 0)
		*value = -(long)(amount - 1U) - 1L;
	else
		*value = (long)amount;
	return 0;
}

/*
 * Writes a number in a base of 2 to 100, without breaking the line.  Up to
 * base 16 a digit is one character; above it, two decimal digits after a
 * space.  Zero is 0, and a value below 1 has no 0 before the point.  Returns
 * an allocated string, or NULL with errno.
 */
char *
bc_decimal_format(
	const struct bc_decimal *number,
	unsigned base)
{
	char *text;

	/* Only the bases bc writes. */
	if (base < 2U || base > DECIMAL_OUTPUT_MAXIMUM) {
		errno = EINVAL;
		return NULL;
	}

	/* Zero, whatever its scale. */
	if (number->value.sign == 0) {
		text = malloc(2);
		if (text == NULL)
			return NULL;
		text[0] = '0';
		text[1] = '\0';
		return text;
	}

	/* Base 10 is the digits with a point; other bases are divided out. */
	if (base == 10U)
		text = format_decimal(number);
	else
		text = format_radix(number, base);
	if (text == NULL)
		return NULL;

	/* Succeeded: the string. */
	return text;
}

/* Takes over the digits of source, freeing those of destination. */
static void
number_take(
	struct bc_number *destination,
	struct bc_number *source)
{
	/* The old digits go. */
	bc_number_free(destination);
	*destination = *source;
	bc_number_init(source);
}

/* Takes over a number with its scale. */
static void
decimal_move(
	struct bc_decimal *destination,
	struct bc_decimal *source)
{
	/* The digits and the scale. */
	number_take(&destination->value, &source->value);
	destination->scale = source->scale;
	source->scale = 0;
}

/* Makes a whole number of a small value. */
static int
number_small(
	struct bc_number *result,
	unsigned value)
{
	char text[sizeof(unsigned) * CHAR_BIT + 1];
	int length;
	int status;

	/* Its decimal text. */
	length = snprintf(text, sizeof(text), "%u", value);
	status = bc_number_from_decimal(result, text, (size_t)length);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Copies a whole number without its sign. */
static int
number_magnitude(
	struct bc_number *result,
	const struct bc_number *source)
{
	int status;

	/* A copy, made positive. */
	status = bc_number_copy(result, source);
	if (status != 0)
		return -1;
	if (result->sign < 0)
		result->sign = 1;

	/* Succeeded. */
	return 0;
}

/* Counts the decimal digits of a whole number; zero has none. */
static int
number_digits(
	const struct bc_number *number,
	size_t *count)
{
	char *text;
	size_t length;

	/* Zero is written "0" but has no digits of its own. */
	if (number->sign == 0) {
		*count = 0;
		return 0;
	}

	/* The written digits, less a sign. */
	text = bc_number_to_string(number);
	if (text == NULL)
		return -1;
	length = strlen(text);
	if (text[0] == '-')
		length--;
	free(text);

	/* Succeeded: the count. */
	*count = length;
	return 0;
}

/* Makes 10 to the exponent. */
static int
power_of_ten(
	struct bc_number *result,
	size_t exponent)
{
	struct bc_number ten;
	struct bc_number total;
	struct bc_number step_number;
	struct bc_number chunk;
	size_t left;
	size_t step;
	char text[32];
	int length;
	int status;

	/* Nothing is held yet. */
	bc_number_init(&ten);
	bc_number_init(&total);
	bc_number_init(&step_number);
	bc_number_init(&chunk);

	/* Ten, and a product that starts at one. */
	status = number_small(&ten, 10U);
	if (status != 0)
		goto done;
	status = number_small(&total, 1U);
	if (status != 0)
		goto done;

	/* Powers no larger than bc_number_power takes, multiplied together. */
	left = exponent;
	while (left != 0) {
		step = left;
		if (step > DECIMAL_POWER_STEP)
			step = DECIMAL_POWER_STEP;
		length = snprintf(text, sizeof(text), "%zu", step);
		status = bc_number_from_decimal(&step_number, text, (size_t)length);
		if (status != 0)
			goto done;
		status = bc_number_power(&chunk, &ten, &step_number);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&total, &total, &chunk);
		if (status != 0)
			goto done;
		left -= step;
	}
	number_take(result, &total);

done:
	bc_number_free(&ten);
	bc_number_free(&total);
	bc_number_free(&step_number);
	bc_number_free(&chunk);
	if (status != 0)
		return -1;

	/* Succeeded: the power. */
	return 0;
}

/* Gives a number another scale: digits are added as zeros or cut toward zero. */
static int
rescale(
	struct bc_decimal *result,
	const struct bc_decimal *source,
	size_t scale)
{
	struct bc_decimal scaled;
	struct bc_number power;
	struct bc_number rest;
	size_t difference;
	int status;

	/* The same scale is a copy. */
	if (scale == source->scale) {
		status = bc_decimal_copy(result, source);
		if (status != 0)
			return -1;
		return 0;
	}

	/* How many places the digits move. */
	bc_decimal_init(&scaled);
	bc_number_init(&power);
	bc_number_init(&rest);
	if (scale > source->scale)
		difference = scale - source->scale;
	else
		difference = source->scale - scale;

	/* Times ten to the difference, or divided by it. */
	status = power_of_ten(&power, difference);
	if (status != 0)
		goto done;
	if (scale > source->scale)
		status = bc_number_multiply(&scaled.value, &source->value, &power);
	else
		status = bc_number_divide(&scaled.value, &rest, &source->value, &power);
	scaled.scale = scale;

done:
	bc_number_free(&power);
	bc_number_free(&rest);
	if (status != 0) {
		bc_decimal_free(&scaled);
		return -1;
	}

	/* Succeeded: the number at its new scale. */
	decimal_move(result, &scaled);
	return 0;
}

/* Adds or subtracts at the larger of the two scales. */
static int
add_or_subtract(
	struct bc_decimal *result,
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	int subtract)
{
	struct bc_decimal first;
	struct bc_decimal second;
	struct bc_decimal total;
	size_t scale;
	int status;

	/* The scale of the result. */
	scale = left->scale;
	if (right->scale > scale)
		scale = right->scale;

	/* Nothing is held yet. */
	bc_decimal_init(&first);
	bc_decimal_init(&second);
	bc_decimal_init(&total);

	/* Both at that scale, then the whole numbers. */
	status = rescale(&first, left, scale);
	if (status != 0)
		goto done;
	status = rescale(&second, right, scale);
	if (status != 0)
		goto done;
	if (subtract)
		status = bc_number_subtract(&total.value, &first.value, &second.value);
	else
		status = bc_number_add(&total.value, &first.value, &second.value);
	total.scale = scale;

done:
	bc_decimal_free(&first);
	bc_decimal_free(&second);
	if (status != 0) {
		bc_decimal_free(&total);
		return -1;
	}

	/* Succeeded: the result. */
	decimal_move(result, &total);
	return 0;
}

/* The whole part of the square root of a whole number, by Newton's method. */
static int
integer_square_root(
	struct bc_number *result,
	const struct bc_number *number)
{
	struct bc_number guess;
	struct bc_number next;
	struct bc_number two;
	struct bc_number quotient;
	struct bc_number rest;
	struct bc_number total;
	struct bc_number difference;
	size_t digits;
	int status;

	/* Nothing is held yet. */
	bc_number_init(&guess);
	bc_number_init(&next);
	bc_number_init(&two);
	bc_number_init(&quotient);
	bc_number_init(&rest);
	bc_number_init(&total);
	bc_number_init(&difference);

	/* The root of zero is zero. */
	if (number->sign == 0) {
		status = 0;
		number_take(result, &guess);
		goto done;
	}

	/* A first guess above the root. */
	status = number_digits(number, &digits);
	if (status != 0)
		goto done;
	status = power_of_ten(&guess, digits / 2U + 1U);
	if (status != 0)
		goto done;
	status = number_small(&two, 2U);
	if (status != 0)
		goto done;

	/* The guess falls until the next one is not lower: that is the root. */
	for (;;) {
		status = bc_number_divide(&quotient, &rest, number, &guess);
		if (status != 0)
			goto done;
		status = bc_number_add(&total, &guess, &quotient);
		if (status != 0)
			goto done;
		status = bc_number_divide(&next, &rest, &total, &two);
		if (status != 0)
			goto done;
		status = bc_number_subtract(&difference, &next, &guess);
		if (status != 0)
			goto done;
		if (difference.sign >= 0)
			break;
		number_take(&guess, &next);
	}
	number_take(result, &guess);

done:
	bc_number_free(&guess);
	bc_number_free(&next);
	bc_number_free(&two);
	bc_number_free(&quotient);
	bc_number_free(&rest);
	bc_number_free(&total);
	bc_number_free(&difference);
	if (status != 0)
		return -1;

	/* Succeeded: the root. */
	return 0;
}

/* The value of a digit character, or -1. */
static int
digit_value(
	char character)
{
	/* 0 to 9, then A to F. */
	if (character >= '0' && character <= '9')
		return character - '0';
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;
	return -1;
}

/* The whole number that digits of a base spell; none spell zero. */
static int
digits_to_number(
	struct bc_number *result,
	const unsigned char *digits,
	size_t count,
	unsigned base)
{
	struct bc_number total;
	struct bc_number multiplier;
	struct bc_number digit;
	char *text;
	size_t index;
	int status;

	/* Base 10 digits are read as one text. */
	if (base == 10U) {
		text = malloc(count + 2U);
		if (text == NULL)
			return -1;
		text[0] = '0';
		for (index = 0; index < count; index++)
			text[index + 1U] = (char)('0' + digits[index]);
		status = bc_number_from_decimal(result, text, count + 1U);
		free(text);
		if (status != 0)
			return -1;
		return 0;
	}

	/* The value so far, starting at zero, and the base to multiply it by. */
	bc_number_init(&total);
	bc_number_init(&multiplier);
	bc_number_init(&digit);
	status = number_small(&multiplier, base);
	if (status != 0)
		goto done;

	/* Each digit: the value so far times the base, plus it. */
	for (index = 0; index < count; index++) {
		status = bc_number_multiply(&total, &total, &multiplier);
		if (status != 0)
			goto done;
		status = number_small(&digit, digits[index]);
		if (status != 0)
			goto done;
		status = bc_number_add(&total, &total, &digit);
		if (status != 0)
			goto done;
	}
	number_take(result, &total);

done:
	bc_number_free(&total);
	bc_number_free(&multiplier);
	bc_number_free(&digit);
	if (status != 0)
		return -1;

	/* Succeeded: the value. */
	return 0;
}

/* Appends a character to a growing string, which stays NUL terminated. */
static int
text_append(
	struct text_buffer *buffer,
	char character)
{
	size_t capacity;
	char *data;

	/* Room for it and the NUL. */
	if (buffer->length + 2U > buffer->capacity) {
		capacity = buffer->capacity * 2U + 64U;
		data = realloc(buffer->data, capacity);
		if (data == NULL)
			return -1;
		buffer->data = data;
		buffer->capacity = capacity;
	}

	/* Succeeded: the character. */
	buffer->data[buffer->length] = character;
	buffer->length++;
	buffer->data[buffer->length] = '\0';
	return 0;
}

/* Appends a string to a growing string. */
static int
text_append_string(
	struct text_buffer *buffer,
	const char *string)
{
	size_t index;
	int status;

	/* Each character of it. */
	for (index = 0; string[index] != '\0'; index++) {
		status = text_append(buffer, string[index]);
		if (status != 0)
			return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Appends one digit of a base: one character up to 16, two decimal digits above it. */
static int
text_digit(
	struct text_buffer *buffer,
	unsigned digit,
	unsigned base,
	int spaced)
{
	static const char characters[] = "0123456789ABCDEF";
	char group[16];
	int status;

	/* One character. */
	if (base <= DECIMAL_INPUT_MAXIMUM) {
		status = text_append(buffer, characters[digit]);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Two digits, after a space unless they follow the point. */
	if (spaced)
		snprintf(group, sizeof(group), " %02u", digit);
	else
		snprintf(group, sizeof(group), "%02u", digit);
	status = text_append_string(buffer, group);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Divides a whole number by a small one, whose remainder comes back as a value. */
static int
divide_by_small(
	struct bc_number *quotient,
	unsigned *remainder,
	const struct bc_number *number,
	const struct bc_number *divisor)
{
	struct bc_number result;
	struct bc_number rest;
	unsigned long long value;
	int status;

	/* The quotient, and the remainder below the divisor. */
	bc_number_init(&result);
	bc_number_init(&rest);
	status = bc_number_divide(&result, &rest, number, divisor);
	if (status != 0)
		return -1;
	value = 0;
	status = bc_number_to_ull(&rest, &value);
	bc_number_free(&rest);
	if (status != 0) {
		bc_number_free(&result);
		errno = ERANGE;
		return -1;
	}

	/* Succeeded. */
	number_take(quotient, &result);
	*remainder = (unsigned)value;
	return 0;
}

/* The digits of a non-zero number in base 10, with the point put in. */
static char *
format_decimal(
	const struct bc_decimal *number)
{
	char *digits;
	const char *magnitude;
	char *text;
	size_t count;
	size_t position;
	size_t zeros;

	/* The digits of the value, and where the sign ends. */
	digits = bc_number_to_string(&number->value);
	if (digits == NULL)
		return NULL;
	magnitude = digits;
	if (digits[0] == '-')
		magnitude = digits + 1;
	count = strlen(magnitude);

	/* Room for a sign, a point, the zeros before the digits and the NUL. */
	if (number->scale > SIZE_MAX - count - 3U) {
		free(digits);
		errno = EOVERFLOW;
		return NULL;
	}
	text = malloc(count + number->scale + 3U);
	if (text == NULL) {
		free(digits);
		return NULL;
	}
	position = 0;
	if (digits[0] == '-') {
		text[position] = '-';
		position++;
	}

	/* The point goes before the last scale digits, with zeros when there are fewer. */
	if (number->scale == 0) {
		memcpy(text + position, magnitude, count);
		position += count;
	} else if (count > number->scale) {
		memcpy(text + position, magnitude, count - number->scale);
		position += count - number->scale;
		text[position] = '.';
		position++;
		memcpy(text + position, magnitude + count - number->scale, number->scale);
		position += number->scale;
	} else {
		text[position] = '.';
		position++;
		zeros = number->scale - count;
		memset(text + position, '0', zeros);
		position += zeros;
		memcpy(text + position, magnitude, count);
		position += count;
	}
	text[position] = '\0';
	free(digits);

	/* Succeeded: the string. */
	return text;
}

/* A non-zero number in a base other than 10. */
static char *
format_radix(
	const struct bc_decimal *number,
	unsigned base)
{
	struct text_buffer out;
	struct bc_number magnitude;
	struct bc_number unit;
	struct bc_number whole;
	struct bc_number fraction;
	int status;

	/* An empty string and no numbers yet. */
	memset(&out, 0, sizeof(out));
	bc_number_init(&magnitude);
	bc_number_init(&unit);
	bc_number_init(&whole);
	bc_number_init(&fraction);

	/* The integer and the fraction parts of the magnitude. */
	status = number_magnitude(&magnitude, &number->value);
	if (status != 0)
		goto done;
	status = power_of_ten(&unit, number->scale);
	if (status != 0)
		goto done;
	status = bc_number_divide(&whole, &fraction, &magnitude, &unit);
	if (status != 0)
		goto done;

	/* The sign, the digits before the point, and after it. */
	if (number->value.sign < 0) {
		status = text_append(&out, '-');
		if (status != 0)
			goto done;
	}
	status = write_integer_part(&out, &whole, base);
	if (status != 0)
		goto done;
	if (number->scale != 0)
		status = write_fraction_part(&out, &fraction, &unit, base);

done:
	bc_number_free(&magnitude);
	bc_number_free(&unit);
	bc_number_free(&whole);
	bc_number_free(&fraction);
	if (status != 0) {
		free(out.data);
		return NULL;
	}

	/* Succeeded: the string. */
	return out.data;
}

/* Writes the digits of a whole number in a base; zero writes none. */
static int
write_integer_part(
	struct text_buffer *out,
	const struct bc_number *whole,
	unsigned base)
{
	struct text_buffer reversed;
	struct bc_number number;
	struct bc_number divisor;
	unsigned digit;
	size_t index;
	int status;

	/* A copy of the number, and the base to divide it by. */
	memset(&reversed, 0, sizeof(reversed));
	bc_number_init(&number);
	bc_number_init(&divisor);
	status = bc_number_copy(&number, whole);
	if (status != 0)
		goto done;
	status = number_small(&divisor, base);
	if (status != 0)
		goto done;

	/* The digits come out lowest first. */
	while (number.sign != 0) {
		status = divide_by_small(&number, &digit, &number, &divisor);
		if (status != 0)
			goto done;
		status = text_append(&reversed, (char)digit);
		if (status != 0)
			goto done;
	}

	/* So they are written from the last. */
	for (index = reversed.length; index != 0; index--) {
		status = text_digit(out, (unsigned char)reversed.data[index - 1U], base, 1);
		if (status != 0)
			goto done;
	}

done:
	free(reversed.data);
	bc_number_free(&number);
	bc_number_free(&divisor);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the point and the digits of fraction / unit: as many as it takes
 * for base to their count to reach unit.
 */
static int
write_fraction_part(
	struct text_buffer *out,
	const struct bc_number *fraction,
	const struct bc_number *unit,
	unsigned base)
{
	struct bc_number rest;
	struct bc_number reached;
	struct bc_number multiplier;
	struct bc_number product;
	struct bc_number quotient;
	struct bc_number difference;
	unsigned long long value;
	int first;
	int status;

	/* The point, what is left of the fraction, and the place reached. */
	bc_number_init(&rest);
	bc_number_init(&reached);
	bc_number_init(&multiplier);
	bc_number_init(&product);
	bc_number_init(&quotient);
	bc_number_init(&difference);
	status = text_append(out, '.');
	if (status != 0)
		goto done;
	status = bc_number_copy(&rest, fraction);
	if (status != 0)
		goto done;
	status = number_small(&reached, 1U);
	if (status != 0)
		goto done;
	status = number_small(&multiplier, base);
	if (status != 0)
		goto done;

	/* One digit at a time while the place reached is below the precision. */
	first = 1;
	for (;;) {
		status = bc_number_subtract(&difference, &reached, unit);
		if (status != 0)
			goto done;
		if (difference.sign >= 0)
			break;
		status = bc_number_multiply(&reached, &reached, &multiplier);
		if (status != 0)
			goto done;
		status = bc_number_multiply(&product, &rest, &multiplier);
		if (status != 0)
			goto done;
		status = bc_number_divide(&quotient, &rest, &product, unit);
		if (status != 0)
			goto done;
		value = 0;
		status = bc_number_to_ull(&quotient, &value);
		if (status != 0) {
			errno = ERANGE;
			goto done;
		}
		status = text_digit(out, (unsigned)value, base, !first);
		if (status != 0)
			goto done;
		first = 0;
	}

done:
	bc_number_free(&rest);
	bc_number_free(&reached);
	bc_number_free(&multiplier);
	bc_number_free(&product);
	bc_number_free(&quotient);
	bc_number_free(&difference);
	if (status != 0)
		return -1;

	/* Succeeded. */
	return 0;
}
