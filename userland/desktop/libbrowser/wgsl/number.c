/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading one number of a WGSL source.
 *
 * A number is first measured: its digits, its point, its exponent and the
 * suffix that names its type.  Then its value is computed.  An integer must
 * fit its type.  A decimal float is rounded to its type and refused only when
 * it overflows it.  A hex float must be held by its type exactly.
 */

#include "wgsl/internal.h"
#include "vm/internal.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The binary exponent at which reading a hex float's exponent stops growing; far outside any float. */
#define NUMBER_EXPONENT_LIMIT	100000

/* What the form of a number says before its value is computed. */
struct wgsl_form {
	size_t end;
	enum wgsl_suffix suffix;
	int is_float;
};

/* What the digits of a hex number make: mantissa times two to the exponent, and whether digits were lost. */
struct wgsl_hex {
	uint64_t mantissa;
	int64_t exponent;
	int dropped;
};

/* The shape of a float type: its significant bits and the exponents of its normal numbers. */
struct wgsl_format {
	int precision;
	int exponent_min;
	int exponent_max;
};

/* f64, the type of a float without a suffix, and f32 and f16. */
static const struct wgsl_format number_f64 = { 53, -1022, 1023 };
static const struct wgsl_format number_f32 = { 24, -126, 127 };
static const struct wgsl_format number_f16 = { 11, -14, 15 };

static int number_is_digit(const char *source, size_t length, size_t at);
static int number_hex_value(const char *source, size_t length, size_t at);
static int number_is(const char *source, size_t length, size_t at, char first, char second);
static int number_fail(struct wgsl_error *error, size_t offset, size_t end, const char *text);
static int number_decimal(const char *source, size_t length, size_t offset, struct wgsl_token *token, struct wgsl_error *error);
static int number_hex(const char *source, size_t length, size_t offset, struct wgsl_token *token, struct wgsl_error *error);
static void number_hex_absorb(struct wgsl_hex *hex, int digit, int fraction);
static int number_exponent(const char *source, size_t length, size_t *at, int64_t *exponent);
static void number_suffix(const char *source, size_t length, struct wgsl_form *form);
static int number_integer(size_t offset, const struct wgsl_form *form, uint64_t value, int overflowed, struct wgsl_token *token, struct wgsl_error *error);
static const struct wgsl_format *number_format(enum wgsl_suffix suffix);
static int number_round(double value, const struct wgsl_format *format, double *rounded);
static int number_hex_float(size_t offset, const struct wgsl_form *form, struct wgsl_hex *hex, struct wgsl_token *token, struct wgsl_error *error);
static void number_token(struct wgsl_token *token, size_t offset, const struct wgsl_form *form);

/*
 * Reads the number that begins at offset into token.
 *
 * The caller has seen a digit at offset, or a point before a digit.  The
 * token's length covers the number and its suffix.  Gives 0, or EINVAL with
 * the place and the text in *error.
 */
int
wgsl_number_read(
	const char *source,
	size_t length,
	size_t offset,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	int hex;
	int status;

	/* 0x or 0X begins a hex number. */
	hex = 0;
	if (source[offset] == '0')
		hex = number_is(source, length, offset + 1U, 'x', 'X');

	/* Reads the number in its radix. */
	if (hex != 0)
		status = number_hex(source, length, offset, token, error);
	else
		status = number_decimal(source, length, offset, token, error);
	if (status != 0)
		return status;

	/* Succeeded: the token holds the number. */
	return 0;
}

/* Tells whether the byte at a place is a decimal digit. */
static int
number_is_digit(
	const char *source,
	size_t length,
	size_t at)
{
	/* Past the end there is no digit. */
	if (at >= length)
		return 0;
	if (source[at] < '0' || source[at] > '9')
		return 0;

	/* A digit stands there. */
	return 1;
}

/* Gives the value of the hex digit at a place, or -1 when there is none. */
static int
number_hex_value(
	const char *source,
	size_t length,
	size_t at)
{
	char byte;

	/* Past the end there is no digit. */
	if (at >= length)
		return -1;

	/* A digit, or a letter from a to f in either case. */
	byte = source[at];
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;

	/* Any other byte is no hex digit. */
	return -1;
}

/* Tells whether the byte at a place is one of two characters. */
static int
number_is(
	const char *source,
	size_t length,
	size_t at,
	char first,
	char second)
{
	/* Past the end there is neither. */
	if (at >= length)
		return 0;
	if (source[at] != first && source[at] != second)
		return 0;

	/* One of the two stands there. */
	return 1;
}

/* Records what is wrong with the number from offset to end. */
static int
number_fail(
	struct wgsl_error *error,
	size_t offset,
	size_t end,
	const char *text)
{
	wgsl_error_set(error, offset, end - offset, text);

	/* Reports the source as wrong. */
	return EINVAL;
}

/* Reads a decimal integer or float. */
static int
number_decimal(
	const char *source,
	size_t length,
	size_t offset,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	struct wgsl_form form;
	const struct wgsl_format *format;
	size_t at;
	size_t numeral_end;
	size_t integer_digits;
	uint64_t value;
	uint64_t digit_value;
	double number;
	int64_t exponent;
	int overflowed;
	int digit;
	int point;
	int has_exponent;
	int exponent_read;
	int status;

	/* The digits before a point. */
	at = offset;
	digit = number_is_digit(source, length, at);
	while (digit != 0) {
		at++;
		digit = number_is_digit(source, length, at);
	}
	integer_digits = at - offset;

	/* A point and the digits after it. */
	point = number_is(source, length, at, '.', '.');
	if (point != 0) {
		at++;
		digit = number_is_digit(source, length, at);
		while (digit != 0) {
			at++;
			digit = number_is_digit(source, length, at);
		}
	}

	/* An exponent, which needs its digits. */
	has_exponent = number_is(source, length, at, 'e', 'E');
	if (has_exponent != 0) {
		exponent_read = number_exponent(source, length, &at, &exponent);
		if (exponent_read == 0) {
			status = number_fail(error, offset, at, "the exponent has no digits");
			return status;
		}
	}
	numeral_end = at;

	/* The suffix; a number with neither point nor exponent may still be a float by f or h. */
	form.end = at;
	form.is_float = 0;
	if (point != 0 || has_exponent != 0)
		form.is_float = 1;
	number_suffix(source, length, &form);

	/* Only a single 0 may begin a number that has neither point nor exponent. */
	if (point == 0 && has_exponent == 0 && integer_digits >= 2U && source[offset] == '0') {
		status = number_fail(error, offset, form.end, "a decimal integer cannot begin with 0");
		return status;
	}

	/* An integer's digits make its value. */
	if (form.is_float == 0) {
		value = 0;
		overflowed = 0;
		for (at = offset; at < numeral_end; at++) {
			digit_value = (uint64_t)(source[at] - '0');
			if (value > (UINT64_MAX - digit_value) / 10U)
				overflowed = 1;
			else
				value = value * 10U + digit_value;
		}

		/* Succeeded or too large: the integer's answer. */
		status = number_integer(offset, &form, value, overflowed, token, error);
		return status;
	}

	/* A float is the nearest double of its digits, then rounded to its type. */
	number = vm_number_parse(source + offset, numeral_end - offset);
	format = number_format(form.suffix);
	overflowed = number_round(number, format, &number);
	if (overflowed != 0) {
		status = number_fail(error, offset, form.end, "the number is too large for its type");
		return status;
	}
	number_token(token, offset, &form);
	token->value.number = number;

	/* Succeeded: the float is read. */
	return 0;
}

/* Reads a hex integer or float. */
static int
number_hex(
	const char *source,
	size_t length,
	size_t offset,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	struct wgsl_form form;
	struct wgsl_hex hex;
	size_t at;
	size_t digits;
	int64_t exponent;
	int digit;
	int point;
	int has_exponent;
	int overflowed;
	int exponent_read;
	int status;

	/* The digits before a point. */
	at = offset + 2U;
	hex.mantissa = 0;
	hex.exponent = 0;
	hex.dropped = 0;
	digits = 0;
	digit = number_hex_value(source, length, at);
	while (digit >= 0) {
		number_hex_absorb(&hex, digit, 0);
		digits++;
		at++;
		digit = number_hex_value(source, length, at);
	}

	/* A point and the digits after it. */
	point = number_is(source, length, at, '.', '.');
	if (point != 0) {
		at++;
		digit = number_hex_value(source, length, at);
		while (digit >= 0) {
			number_hex_absorb(&hex, digit, 1);
			digits++;
			at++;
			digit = number_hex_value(source, length, at);
		}
	}
	if (digits == 0) {
		status = number_fail(error, offset, at, "a hex number needs a digit");
		return status;
	}

	/* A binary exponent, which needs its digits. */
	has_exponent = number_is(source, length, at, 'p', 'P');
	if (has_exponent != 0) {
		exponent_read = number_exponent(source, length, &at, &exponent);
		if (exponent_read == 0) {
			status = number_fail(error, offset, at, "the exponent has no digits");
			return status;
		}
		hex.exponent += exponent;
	}

	/* The suffix: f and h only after an exponent (before it, f is a digit), i and u only on an integer. */
	form.end = at;
	form.is_float = 0;
	if (point != 0 || has_exponent != 0)
		form.is_float = 1;
	form.suffix = WGSL_SUFFIX_NONE;
	if (form.is_float == 0 || has_exponent != 0)
		number_suffix(source, length, &form);

	/* An integer has no exponent of its own, so one means digits past 64 bits. */
	if (form.is_float == 0) {
		overflowed = 0;
		if (hex.exponent != 0 || hex.dropped != 0)
			overflowed = 1;
		status = number_integer(offset, &form, hex.mantissa, overflowed, token, error);
		return status;
	}

	/* Succeeded or not held by the type: the float's answer. */
	status = number_hex_float(offset, &form, &hex, token, error);
	return status;
}

/* Takes one hex digit into a number; a digit past 64 bits only moves the point, and a nonzero one is noted. */
static void
number_hex_absorb(
	struct wgsl_hex *hex,
	int digit,
	int fraction)
{
	/* The mantissa is full once another digit would push bits out. */
	if ((hex->mantissa >> 60) != 0) {
		if (digit != 0)
			hex->dropped = 1;
		if (fraction == 0)
			hex->exponent += 4;
		return;
	}

	/* The digit joins the mantissa, and a fraction digit lowers its place. */
	hex->mantissa = hex->mantissa * 16U + (uint64_t)digit;
	if (fraction != 0)
		hex->exponent -= 4;
}

/*
 * Reads the exponent at *at (the e or p there, a sign and digits) and moves
 * *at past it.  Gives 0 when there are no digits, *at then at the first place
 * where one was wanted.
 */
static int
number_exponent(
	const char *source,
	size_t length,
	size_t *at,
	int64_t *exponent)
{
	int64_t value;
	size_t place;
	int negative;
	int sign;
	int digit;

	/* The letter and the sign. */
	place = *at + 1U;
	negative = number_is(source, length, place, '-', '-');
	sign = number_is(source, length, place, '+', '-');
	if (sign != 0)
		place++;

	/* The digits must be there. */
	digit = number_is_digit(source, length, place);
	if (digit == 0) {
		*at = place;
		return 0;
	}

	/* The digits, which stop growing far outside any float. */
	value = 0;
	while (digit != 0) {
		if (value < NUMBER_EXPONENT_LIMIT)
			value = value * 10 + (source[place] - '0');
		place++;
		digit = number_is_digit(source, length, place);
	}

	/* The sign applies to the whole exponent. */
	if (negative != 0)
		value = -value;
	*exponent = value;
	*at = place;

	/* Succeeded: the exponent is read. */
	return 1;
}

/* Takes the suffix at the end of a number: f or h make it a float, i or u belong to an integer only. */
static void
number_suffix(
	const char *source,
	size_t length,
	struct wgsl_form *form)
{
	char byte;

	/* Nothing follows the digits. */
	form->suffix = WGSL_SUFFIX_NONE;
	if (form->end >= length)
		return;

	/* f and h name float types; i and u only follow an integer. */
	byte = source[form->end];
	if (byte == 'f') {
		form->suffix = WGSL_SUFFIX_F;
		form->is_float = 1;
	} else if (byte == 'h') {
		form->suffix = WGSL_SUFFIX_H;
		form->is_float = 1;
	} else if (byte == 'i' && form->is_float == 0) {
		form->suffix = WGSL_SUFFIX_I;
	} else if (byte == 'u' && form->is_float == 0) {
		form->suffix = WGSL_SUFFIX_U;
	}

	/* The suffix belongs to the number. */
	if (form->suffix != WGSL_SUFFIX_NONE)
		form->end++;
}

/* Puts an integer's value into its token when its type holds it. */
static int
number_integer(
	size_t offset,
	const struct wgsl_form *form,
	uint64_t value,
	int overflowed,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	uint64_t limit;
	int status;

	/* A number without a suffix is an abstract integer of 64 bits. */
	limit = (uint64_t)INT64_MAX;
	if (form->suffix == WGSL_SUFFIX_I)
		limit = (uint64_t)INT32_MAX;
	else if (form->suffix == WGSL_SUFFIX_U)
		limit = (uint64_t)UINT32_MAX;

	/* Refuses a value the type cannot hold. */
	if (overflowed != 0 || value > limit) {
		status = number_fail(error, offset, form->end, "the integer is too large for its type");
		return status;
	}

	number_token(token, offset, form);
	token->value.integer = (int64_t)value;

	/* Succeeded: the integer is read. */
	return 0;
}

/* Gives the float type a suffix names. */
static const struct wgsl_format *
number_format(
	enum wgsl_suffix suffix)
{
	/* f and h name the narrow types; without a suffix the number is abstract. */
	if (suffix == WGSL_SUFFIX_F)
		return &number_f32;
	if (suffix == WGSL_SUFFIX_H)
		return &number_f16;

	/* A float without a suffix is abstract. */
	return &number_f64;
}

/*
 * Rounds a non-negative double to the nearest number of a type, ties to
 * even, once from the double itself (rounding to f32 first and then to f16
 * would change some values).  Gives 1 when the result overflows the type.
 */
static int
number_round(
	double value,
	const struct wgsl_format *format,
	double *rounded)
{
	double scaled;
	double whole;
	double rest;
	double parity;
	double largest;
	double result;
	int exponent;
	int quantum;
	int infinite;

	/* Zero is in every type, and a double past its range is past every type. */
	*rounded = 0.0;
	if (value == 0.0)
		return 0;
	infinite = isinf(value);
	if (infinite != 0)
		return 1;

	/* The place of the last bit the type keeps: its normal precision, or the subnormal step. */
	frexp(value, &exponent);
	exponent--;
	if (exponent < format->exponent_min)
		exponent = format->exponent_min;
	quantum = exponent - (format->precision - 1);

	/* Rounds in units of that place. */
	scaled = ldexp(value, -quantum);
	whole = floor(scaled);
	rest = scaled - whole;
	parity = fmod(whole, 2.0);
	if (rest > 0.5)
		whole += 1.0;
	else if (rest == 0.5 && parity != 0.0)
		whole += 1.0;
	result = ldexp(whole, quantum);

	/* The largest finite number of the type has all its bits set at the top exponent. */
	largest = ldexp(ldexp(1.0, format->precision) - 1.0, format->exponent_max - (format->precision - 1));
	if (result > largest)
		return 1;

	*rounded = result;

	/* Succeeded: the rounded value fits. */
	return 0;
}

/* Puts a hex float's value into its token when its type holds it exactly. */
static int
number_hex_float(
	size_t offset,
	const struct wgsl_form *form,
	struct wgsl_hex *hex,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	const struct wgsl_format *format;
	uint64_t mantissa;
	uint64_t rest;
	int64_t exponent;
	int64_t top;
	int bits;
	int status;

	/* Zero is exact whatever its exponent. */
	number_token(token, offset, form);
	token->value.number = 0.0;
	if (hex->mantissa == 0)
		return 0;

	/* Puts the mantissa's zero bits into the exponent, then counts the bits left. */
	mantissa = hex->mantissa;
	exponent = hex->exponent;
	while ((mantissa & 1U) == 0) {
		mantissa >>= 1;
		exponent++;
	}
	bits = 0;
	for (rest = mantissa; rest != 0; rest >>= 1)
		bits++;
	top = exponent + bits - 1;

	/* The top bit must be within the type's range. */
	format = number_format(form->suffix);
	if (top > format->exponent_max) {
		status = number_fail(error, offset, form->end, "the number is too large for its type");
		return status;
	}

	/* The bits must fit the precision, and the lowest must not be below the smallest subnormal. */
	if (hex->dropped != 0 || bits > format->precision || exponent < format->exponent_min - (format->precision - 1)) {
		status = number_fail(error, offset, form->end, "the type cannot hold the hex number exactly");
		return status;
	}

	token->value.number = ldexp((double)mantissa, (int)exponent);

	/* Succeeded: the float is read. */
	return 0;
}

/* Fills a number's token with its kind, suffix and place; the value is set after. */
static void
number_token(
	struct wgsl_token *token,
	size_t offset,
	const struct wgsl_form *form)
{
	memset(token, 0, sizeof(*token));
	/* The token's kind, suffix and place follow from the form. */
	token->kind = WGSL_TOKEN_INTEGER;
	if (form->is_float != 0)
		token->kind = WGSL_TOKEN_FLOAT;
	token->suffix = form->suffix;
	token->offset = (uint32_t)offset;
	token->length = (uint32_t)(form->end - offset);
}
