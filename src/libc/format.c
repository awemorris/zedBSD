/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "format-internal.h"

/*
 * Where one call's output goes and how much of it there has been.
 *
 * length counts every byte the format produces, including those a too-small
 * buffer cannot hold, because that is what snprintf returns and %n stores.
 * When count_characters is set, characters counts the same output in the
 * characters of the current locale instead, for the wide-character printf.
 */
struct format_output {
	char *buffer;
	size_t size;
	size_t length;

	/* Nonzero when %n counts characters instead of bytes. */
	int count_characters;

	/* The characters written so far, and the state of the one in progress. */
	size_t characters;
	mbstate_t character_state;

	/* Nonzero while the bytes since the last character are a prefix of one. */
	int character_pending;
};

/*
 * What %ls prints for a null pointer, as wide characters.
 *
 * It is spelled out rather than written as a wide literal, so its elements
 * are wchar_t wherever the compiler's own wide literals are narrower.
 */
static const wchar_t format_null_wide[] = { '(', 'n', 'u', 'l', 'l', ')', 0 };

#ifndef KERN_NO_PRINTF_FLOAT
/* The 32-bit words of the big integers that hold a double exactly. */
#define FLOAT_WORDS 36

/*
 * The most decimal digits a double's exact value has: 309 before the point
 * and 1074 after it.
 */
#define FLOAT_DECIMAL_MAX 1400

/* The bits of a double, to read its sign, exponent and fraction. */
union double_shape {
	double value;
	uint64_t bits;
};

/*
 * The exact decimal value of a finite double's magnitude.
 *
 * digits holds values 0 to 9, with the point after the first integer_count
 * of them.  A value below 1 has no integer digits, and its digits start
 * right after the point, leading zeros included.  Zero has no digits.
 */
struct float_decimal {
	unsigned char digits[FLOAT_DECIMAL_MAX + 1];
	int count;
	int integer_count;
};

/*
 * Where the characters of a conversion go.  They are always counted, and
 * written only when there is an output, so that a conversion is measured
 * once before it is padded and written.
 */
struct float_sink {
	struct format_output *output;
	size_t length;

	/* The thousands separator and grouping of the ' flag, or NULL for none. */
	const char *separator;
	const char *grouping;
};

static void sink_character(struct float_sink *sink, char character);
static void sink_separator(struct float_sink *sink);
static char decimal_character(const struct float_decimal *decimal, int index);
static void sink_exponent(struct float_sink *sink, int exponent, int upper);
static void big_from_u64(uint32_t *words, uint64_t value, unsigned int shift);
static uint32_t big_divide_small(uint32_t *words, uint32_t divisor);
static int big_is_zero(const uint32_t *words);
static void exact_decimal(double magnitude, struct float_decimal *decimal);
static void integer_digits(uint32_t *words, struct float_decimal *decimal);
static void fraction_digits(uint32_t *words, unsigned int scale, struct float_decimal *decimal);
static void round_decimal(struct float_decimal *decimal, int keep);
static int first_nonzero(const struct float_decimal *decimal);
static void format_fixed(struct float_sink *sink, const struct float_decimal *exact, int precision, int alternate, int strip);
static void format_exponential(struct float_sink *sink, const struct float_decimal *exact, int precision, int upper, int alternate, int strip);
static void format_general(struct float_sink *sink, const struct float_decimal *exact, int precision, int upper, int alternate);
static void format_magnitude(struct float_sink *sink, const struct float_decimal *exact, const char *special, char conversion, int precision, int alternate);
static void emit_float(struct format_output *output, double value, char conversion, int alternate, int left, int plus, int space, int zero, int width, int precision, const char *separator, const char *grouping);
#endif

static int format_group_before(const char *grouping, size_t digits_right);
static size_t format_group_count(const char *grouping, size_t run);

static void format_count_character(struct format_output *output, char character);

static void
emit_character(struct format_output *output, char character)
{
	if (output->size != 0 && output->length + 1U < output->size)
		output->buffer[output->length] = character;
	output->length++;
	if (output->count_characters)
		format_count_character(output, character);
}

/*
 * Counts the characters of the output, one byte at a time, as mbrtowc of the
 * current locale reads them.
 *
 * A byte that only continues a character is not counted.  A byte sequence
 * that is not a character counts as one character, and if the byte that
 * showed it was not a continuation byte, that byte starts a new character and
 * is read again.  Only UTF-8 has multibyte characters in this library, so a
 * continuation byte is a byte of the form 10xxxxxx.  A NUL is a character.
 * mbrtowc sets errno for an invalid sequence, and printf must not change it.
 */
static void
format_count_character(
	struct format_output *output,
	char character)
{
	size_t result;
	int was_pending;
	int saved_errno;
	int rereads;

	/* printf leaves errno as it was, whatever mbrtowc reports. */
	saved_errno = errno;

	/* Reads the byte: at most twice, when it ends an invalid sequence. */
	was_pending = output->character_pending;
	rereads = 1;
	output->character_pending = 0;
	while (rereads != 0) {
		rereads = 0;
		result = mbrtowc(NULL, &character, 1, &output->character_state);
		if (result == (size_t)-2) {
			/* A character in progress: not counted until it ends. */
			output->character_pending = 1;
		} else if (result == (size_t)-1) {
			/* An invalid sequence is one character; the state starts again. */
			output->characters++;
			memset(&output->character_state, 0, sizeof(output->character_state));

			/* A byte that is not a continuation starts a new character. */
			if (was_pending && ((unsigned char)character & 0xc0U) != 0x80U) {
				was_pending = 0;
				rereads = 1;
			}
		} else {
			/* A whole character, a NUL included. */
			output->characters++;
		}
	}

	/* Succeeded: errno is what it was. */
	errno = saved_errno;
}

static void
emit_repeat(struct format_output *output, char character, size_t count)
{
	while (count-- != 0)
		emit_character(output, character);
}

static void
emit_bytes(struct format_output *output, const char *text, size_t length)
{
	while (length-- != 0)
		emit_character(output, *text++);
}

static size_t
wide_text_length(const wchar_t *text, int precision)
{
	mbstate_t state = { 0 };
	char bytes[4];
	size_t length = 0;

	while (*text != 0) {
		size_t count = wcrtomb(bytes, *text++, &state);
		if (count == (size_t)-1)
			return (size_t)-1;
		if (precision >= 0 && count > (size_t)precision - length)
			break;
		length += count;
	}
	return length;
}

static int
emit_wide_text(struct format_output *output, const wchar_t *text,
	size_t length)
{
	mbstate_t state = { 0 };
	char bytes[4];
	size_t emitted = 0;

	while (*text != 0 && emitted < length) {
		size_t count = wcrtomb(bytes, *text++, &state);
		if (count == (size_t)-1 || count > length - emitted)
			return -1;
		emit_bytes(output, bytes, count);
		emitted += count;
	}
	return 0;
}

#ifndef KERN_NO_PRINTF_FLOAT
/* Counts a character, and writes it when there is an output. */
static void
sink_character(
	struct float_sink *sink,
	char character)
{
	/* Written on the second pass only. */
	if (sink->output != NULL)
		emit_character(sink->output, character);
	sink->length++;
}

/* Counts the thousands separator, byte by byte, and writes it when there is an output. */
static void
sink_separator(
	struct float_sink *sink)
{
	const char *separator;

	/* Every byte of a separator that may have several. */
	for (separator = sink->separator;
	     *separator != '\0';
	     separator++)
		sink_character(sink, *separator);
}

/* Returns a digit of a decimal as a character; past its digits it is 0. */
static char
decimal_character(
	const struct float_decimal *decimal,
	int index)
{
	/* No digit there. */
	if (index < 0 || index >= decimal->count)
		return '0';

	/* Succeeded. */
	return (char)('0' + decimal->digits[index]);
}

/* Writes the exponent of %e: the letter, the sign, and two digits at least. */
static void
sink_exponent(
	struct float_sink *sink,
	int exponent,
	int upper)
{
	char reverse[12];
	unsigned int magnitude;
	int count;

	/* The letter. */
	if (upper)
		sink_character(sink, 'E');
	else
		sink_character(sink, 'e');

	/* The sign. */
	if (exponent < 0) {
		sink_character(sink, '-');
		magnitude = (unsigned int)(-exponent);
	} else {
		sink_character(sink, '+');
		magnitude = (unsigned int)exponent;
	}

	/* The digits, from the last, then written from the first. */
	count = 0;
	do {
		reverse[count] = (char)('0' + magnitude % 10U);
		count++;
		magnitude /= 10U;
	} while (magnitude != 0);
	while (count < 2) {
		reverse[count] = '0';
		count++;
	}
	while (count > 0) {
		count--;
		sink_character(sink, reverse[count]);
	}
}

/* Sets a big integer to a 64-bit value shifted left by some bits. */
static void
big_from_u64(
	uint32_t *words,
	uint64_t value,
	unsigned int shift)
{
	unsigned int bit;
	unsigned int position;

	/* Zero, then each set bit of the value at its place. */
	memset(words, 0, sizeof(*words) * FLOAT_WORDS);
	for (bit = 0; bit < 64U; bit++) {
		if (((value >> bit) & 1U) == 0)
			continue;
		position = shift + bit;
		words[position / 32U] |= (uint32_t)1U << (position % 32U);
	}
}

/* Divides a big integer by a small number; returns the remainder. */
static uint32_t
big_divide_small(
	uint32_t *words,
	uint32_t divisor)
{
	uint64_t part;
	uint32_t remainder;
	int index;

	/* From the highest word down, carrying the remainder. */
	remainder = 0;
	for (index = FLOAT_WORDS - 1; index >= 0; index--) {
		part = ((uint64_t)remainder << 32) | words[index];
		words[index] = (uint32_t)(part / divisor);
		remainder = (uint32_t)(part % divisor);
	}

	/* Succeeded. */
	return remainder;
}

/* Returns whether a big integer is zero. */
static int
big_is_zero(
	const uint32_t *words)
{
	int index;

	/* Any word that is not zero. */
	for (index = 0; index < FLOAT_WORDS; index++) {
		if (words[index] != 0)
			return 0;
	}

	/* Succeeded: all zero. */
	return 1;
}

/*
 * Makes the exact decimal value of a finite, non-negative double.  The
 * double is a 53-bit integer times a power of two: a positive power makes
 * an integer, and a negative one an integer part and a binary fraction,
 * whose decimal digits end after as many digits as the power.
 */
static void
exact_decimal(
	double magnitude,
	struct float_decimal *decimal)
{
	uint32_t words[FLOAT_WORDS];
	union double_shape shape;
	uint64_t mantissa;
	uint64_t integer;
	uint64_t rest;
	unsigned int field;
	unsigned int scale;
	int exponent;

	/* The integer and the power of two it is multiplied by. */
	shape.value = magnitude;
	field = (unsigned int)((shape.bits >> 52) & 0x7ffU);
	mantissa = shape.bits & 0x000fffffffffffffULL;
	exponent = -1074;
	if (field != 0) {
		mantissa |= (uint64_t)1U << 52;
		exponent = (int)field - 1075;
	}

	/* Zero has no digits. */
	decimal->count = 0;
	decimal->integer_count = 0;
	if (mantissa == 0)
		return;

	/* A whole number. */
	if (exponent >= 0) {
		big_from_u64(words, mantissa, (unsigned int)exponent);
		integer_digits(words, decimal);
		return;
	}

	/* The integer part, which fits in 64 bits. */
	scale = (unsigned int)(-exponent);
	integer = 0;
	rest = mantissa;
	if (scale < 64U) {
		integer = mantissa >> scale;
		rest = mantissa & (((uint64_t)1U << scale) - 1U);
	}

	/* Its digits, when it is not zero. */
	if (integer != 0) {
		big_from_u64(words, integer, 0);
		integer_digits(words, decimal);
	}

	/* The fraction: rest over two to the power of scale. */
	big_from_u64(words, rest, 0);
	fraction_digits(words, scale, decimal);
}

/* Appends the decimal digits of a big integer as the integer digits. */
static void
integer_digits(
	uint32_t *words,
	struct float_decimal *decimal)
{
	uint32_t chunks[FLOAT_WORDS * 2];
	uint32_t chunk;
	int chunk_count;
	int digit;
	int zero;
	int started;

	/* Groups of nine digits, the lowest first. */
	chunk_count = 0;
	for (;;) {
		zero = big_is_zero(words);
		if (zero)
			break;
		chunks[chunk_count] = big_divide_small(words, 1000000000U);
		chunk_count++;
	}

	/* The groups from the highest, without the leading zeros of the first. */
	started = 0;
	while (chunk_count > 0) {
		chunk_count--;
		chunk = chunks[chunk_count];
		for (digit = 8; digit >= 0; digit--) {
			decimal->digits[decimal->count] = (unsigned char)(chunk / 100000000U);
			chunk = (chunk % 100000000U) * 10U;
			if (!started && decimal->digits[decimal->count] == 0)
				continue;
			started = 1;
			decimal->count++;
		}
	}

	/* Succeeded: every digit so far is before the point. */
	decimal->integer_count = decimal->count;
}

/*
 * Appends the decimal digits of a binary fraction, a big integer over two
 * to the power of scale: ten times it has the next digit above that power.
 */
static void
fraction_digits(
	uint32_t *words,
	unsigned int scale,
	struct float_decimal *decimal)
{
	uint64_t product;
	uint32_t carry;
	unsigned int bit;
	unsigned int position;
	unsigned int digit;
	int index;
	int zero;

	/* Each digit, until the fraction is used up. */
	for (;;) {
		zero = big_is_zero(words);
		if (zero || decimal->count >= FLOAT_DECIMAL_MAX)
			break;

		/* Ten times the fraction. */
		carry = 0;
		for (index = 0; index < FLOAT_WORDS; index++) {
			product = (uint64_t)words[index] * 10U + carry;
			words[index] = (uint32_t)product;
			carry = (uint32_t)(product >> 32);
		}

		/* The part above the scale is the digit, which leaves it. */
		digit = 0;
		for (bit = 0; bit < 4U; bit++) {
			position = scale + bit;
			if (((words[position / 32U] >> (position % 32U)) & 1U) == 0)
				continue;
			digit |= 1U << bit;
			words[position / 32U] &= ~((uint32_t)1U << (position % 32U));
		}

		/* The digit, added. */
		decimal->digits[decimal->count] = (unsigned char)digit;
		decimal->count++;
	}
}

/*
 * Keeps the first digits of a decimal and rounds by the rest, to the
 * nearest and to even on a tie.  Rounding up past the first digit adds a
 * new first digit before the point.
 */
static void
round_decimal(
	struct float_decimal *decimal,
	int keep)
{
	int next;
	int sticky;
	int up;
	int index;

	/* Nothing to drop. */
	if (keep >= decimal->count)
		return;

	/* The first dropped digit, and whether any after it is not zero. */
	next = decimal->digits[keep];
	sticky = 0;
	for (index = keep + 1; index < decimal->count; index++) {
		if (decimal->digits[index] != 0) {
			sticky = 1;
			break;
		}
	}

	/* Up above a half, and on a half when the kept digit is odd. */
	up = 0;
	if (next > 5) {
		up = 1;
	} else if (next == 5 && sticky) {
		up = 1;
	} else if (next == 5 && keep > 0) {
		if ((decimal->digits[keep - 1] & 1U) != 0)
			up = 1;
	}

	/* The kept digits; rounding down is done. */
	decimal->count = keep;
	if (!up)
		return;

	/* The carry through the nines. */
	index = keep - 1;
	while (index >= 0 && decimal->digits[index] == 9) {
		decimal->digits[index] = 0;
		index--;
	}

	/* A digit below 9 takes the carry. */
	if (index >= 0) {
		decimal->digits[index]++;
		return;
	}

	/* Succeeded: a carry out of every digit is a new one before the point. */
	memmove(decimal->digits + 1, decimal->digits, (size_t)keep);
	decimal->digits[0] = 1;
	decimal->count = keep + 1;
	decimal->integer_count++;
}

/* Returns the index of the first digit that is not zero, or -1. */
static int
first_nonzero(
	const struct float_decimal *decimal)
{
	int index;

	/* The digits in order. */
	for (index = 0; index < decimal->count; index++) {
		if (decimal->digits[index] != 0)
			return index;
	}

	/* None: the value is zero. */
	return -1;
}

/*
 * Writes %f: every integer digit, and as many fraction digits as the
 * precision.  strip drops the trailing zeros of the fraction (for %g).
 */
static void
format_fixed(
	struct float_sink *sink,
	const struct float_decimal *exact,
	int precision,
	int alternate,
	int strip)
{
	struct float_decimal rounded;
	char digit;
	int grouped;
	int shown;
	int index;

	/* The value rounded after the last fraction digit shown. */
	memcpy(&rounded, exact, sizeof(rounded));
	round_decimal(&rounded, rounded.integer_count + precision);

	/* The integer part; 0 when the value is below 1. */
	if (rounded.integer_count == 0)
		sink_character(sink, '0');
	for (index = 0; index < rounded.integer_count; index++) {
		/* The ' flag puts a separator before a digit that starts a group. */
		if (index > 0 && sink->separator != NULL) {
			grouped = format_group_before(sink->grouping, (size_t)(rounded.integer_count - index));
			if (grouped)
				sink_separator(sink);
		}
		digit = decimal_character(&rounded, index);
		sink_character(sink, digit);
	}

	/* How many fraction digits: trailing zeros go for %g. */
	shown = precision;
	while (strip && shown > 0) {
		digit = decimal_character(&rounded, rounded.integer_count + shown - 1);
		if (digit != '0')
			break;
		shown--;
	}

	/* The point, then the fraction digits. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');
	for (index = 0; index < shown; index++) {
		digit = decimal_character(&rounded, rounded.integer_count + index);
		sink_character(sink, digit);
	}
}

/*
 * Writes %e: the first digit that is not zero, a point, as many digits as
 * the precision, and the exponent.  strip drops the trailing zeros (%g).
 */
static void
format_exponential(
	struct float_sink *sink,
	const struct float_decimal *exact,
	int precision,
	int upper,
	int alternate,
	int strip)
{
	struct float_decimal rounded;
	char digit;
	int first;
	int exponent;
	int shown;
	int index;

	/* The value rounded after the last digit shown. */
	memcpy(&rounded, exact, sizeof(rounded));
	first = first_nonzero(&rounded);
	exponent = 0;
	if (first >= 0) {
		round_decimal(&rounded, first + precision + 1);
		first = first_nonzero(&rounded);
		exponent = rounded.integer_count - 1 - first;
	}

	/* The first digit; zero has only zeros. */
	digit = decimal_character(&rounded, first);
	if (first < 0)
		digit = '0';
	sink_character(sink, digit);

	/* How many more digits: trailing zeros go for %g. */
	shown = precision;
	while (strip && shown > 0) {
		digit = decimal_character(&rounded, first + shown);
		if (first >= 0 && digit != '0')
			break;
		shown--;
	}

	/* The point, the digits, and the exponent. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');
	for (index = 1; index <= shown; index++) {
		digit = '0';
		if (first >= 0)
			digit = decimal_character(&rounded, first + index);
		sink_character(sink, digit);
	}

	/* The exponent. */
	sink_exponent(sink, exponent, upper);
}

/*
 * Writes %g: with precision P (0 is 1) and the exponent X that %e would
 * write, %f with precision P - 1 - X when P > X >= -4, and %e with
 * precision P - 1 otherwise; trailing zeros go unless # is given.
 */
static void
format_general(
	struct float_sink *sink,
	const struct float_decimal *exact,
	int precision,
	int upper,
	int alternate)
{
	struct float_decimal probe;
	int first;
	int exponent;
	int strip;

	/* The precision. */
	if (precision < 0)
		precision = 6;
	if (precision == 0)
		precision = 1;

	/* The exponent %e would write with this precision. */
	memcpy(&probe, exact, sizeof(probe));
	exponent = 0;
	first = first_nonzero(&probe);
	if (first >= 0) {
		round_decimal(&probe, first + precision);
		first = first_nonzero(&probe);
		exponent = probe.integer_count - 1 - first;
	}

	/* Succeeded: the style the exponent chooses. */
	strip = 1;
	if (alternate)
		strip = 0;
	if (precision > exponent && exponent >= -4)
		format_fixed(sink, exact, precision - 1 - exponent, alternate, strip);
	else
		format_exponential(sink, exact, precision - 1, upper, alternate, strip);
}

/*
 * Writes a conversion of a double's magnitude, or the text of infinity or
 * not-a-number when special is given.
 */
static void
format_magnitude(
	struct float_sink *sink,
	const struct float_decimal *exact,
	const char *special,
	char conversion,
	int precision,
	int alternate)
{
	int upper;

	/* Infinity and not-a-number are words. */
	if (special != NULL) {
		while (*special != '\0') {
			sink_character(sink, *special);
			special++;
		}

		/* Nothing else to write. */
		return;
	}

	/* The upper-case conversions. */
	upper = 0;
	if (conversion == 'F' || conversion == 'E' || conversion == 'G')
		upper = 1;

	/* The conversion; %f and %e take 6 digits by default. */
	if (conversion == 'g' || conversion == 'G') {
		format_general(sink, exact, precision, upper, alternate);
		return;
	}

	/* %f and %e: the default precision, then the style. */
	if (precision < 0)
		precision = 6;
	if (conversion == 'e' || conversion == 'E')
		format_exponential(sink, exact, precision, upper, alternate, 0);
	else
		format_fixed(sink, exact, precision, alternate, 0);
}

/*
 * Writes a double by %f, %e or %g with its flags, width and precision.
 * The conversion is measured first, so that it can be padded to the width.
 */
static void
emit_float(
	struct format_output *output,
	double value,
	char conversion,
	int alternate,
	int left,
	int plus,
	int space,
	int zero,
	int width,
	int precision,
	const char *separator,
	const char *grouping)
{
	struct float_decimal exact;
	struct float_sink sink;
	union double_shape shape;
	const char *special;
	unsigned int field;
	uint64_t fraction;
	size_t total;
	char prefix;
	int upper;

	/* The sign, and what goes before the digits. */
	shape.value = value;
	prefix = '\0';
	if ((shape.bits >> 63) != 0)
		prefix = '-';
	else if (plus)
		prefix = '+';
	else if (space)
		prefix = ' ';

	/* Infinity and not-a-number, which are never padded with zeros. */
	field = (unsigned int)((shape.bits >> 52) & 0x7ffU);
	fraction = shape.bits & 0x000fffffffffffffULL;
	upper = 0;
	if (conversion == 'F' || conversion == 'E' || conversion == 'G')
		upper = 1;
	special = NULL;
	if (field == 0x7ffU && fraction != 0) {
		special = "nan";
		if (upper)
			special = "NAN";
		zero = 0;
	} else if (field == 0x7ffU) {
		special = "inf";
		if (upper)
			special = "INF";
		zero = 0;
	}

	/* The exact digits of a finite magnitude. */
	exact.count = 0;
	exact.integer_count = 0;
	if (special == NULL) {
		shape.bits &= 0x7fffffffffffffffULL;
		exact_decimal(shape.value, &exact);
	}

	/* The length, measured without writing. */
	sink.output = NULL;
	sink.length = 0;
	sink.separator = separator;
	sink.grouping = grouping;
	format_magnitude(&sink, &exact, special, conversion, precision, alternate);
	total = sink.length;
	if (prefix != '\0')
		total++;

	/* The padding before, the sign, zeros, the conversion, the padding after. */
	if (!left && !zero && width > 0 && (size_t)width > total)
		emit_repeat(output, ' ', (size_t)width - total);
	if (prefix != '\0')
		emit_character(output, prefix);
	if (!left && zero && width > 0 && (size_t)width > total)
		emit_repeat(output, '0', (size_t)width - total);
	sink.output = output;
	format_magnitude(&sink, &exact, special, conversion, precision, alternate);
	if (left && width > 0 && (size_t)width > total)
		emit_repeat(output, ' ', (size_t)width - total);
}
#endif

static size_t
unsigned_digits(char *reverse, uint64_t value, unsigned int base, int upper)
{
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	size_t length = 0;

	do {
		reverse[length++] = digits[(unsigned int)(value % base)];
		value /= base;
	} while (value != 0);
	return length;
}

/*
 * Returns whether a thousands separator goes before the digit that has
 * digits_right digits to its right in the integer part.
 *
 * Each byte of grouping is the size of the next group from the right, the
 * last byte repeats, and CHAR_MAX (or anything not above 0) ends the
 * grouping so that no group is left of it.  Every group has at least one
 * digit, so the walk stops after digits_right groups.
 */
static int
format_group_before(
	const char *grouping,
	size_t digits_right)
{
	size_t sum;
	size_t step;
	int index;
	int size;

	/* The groups from the right, added up until they reach or pass the place. */
	sum = 0;
	index = 0;
	for (step = 0;
	     step < digits_right;
	     step++) {
		size = (int)grouping[index];

		/* No group is left of the last one that CHAR_MAX or 0 ends. */
		if (size == CHAR_MAX || size <= 0)
			return 0;

		/* A group that ends exactly here puts a separator before the digit. */
		sum += (size_t)size;
		if (sum == digits_right)
			return 1;

		/* A group that passes the place leaves it inside the group. */
		if (sum > digits_right)
			return 0;

		/* The last size repeats once the grouping string is used up. */
		if (grouping[index + 1] != '\0')
			index++;
	}

	/* No group ends at this place. */
	return 0;
}

/*
 * Counts the separators that grouping puts into a run of digits, which
 * the width has to include.
 */
static size_t
format_group_count(
	const char *grouping,
	size_t run)
{
	size_t count;
	size_t index;
	int grouped;

	/* Every place between two digits of the run. */
	count = 0;
	for (index = 1;
	     index < run;
	     index++) {
		grouped = format_group_before(grouping, run - index);
		if (grouped)
			count++;
	}

	/* Succeeded: the separators of the run. */
	return count;
}

/*
 * Writes an integer with its sign or prefix, padding, precision and, when
 * separator is given, the thousands separator that grouping places.
 *
 * Precision zeros and digits are one run and are grouped together; zeros the
 * 0 flag adds for the width are not grouped.
 */
static void
emit_integer(struct format_output *output, uint64_t value, int negative,
	unsigned int base, int upper, int alternate, int left, int plus,
	int space, int zero, int width, int precision,
	const char *separator, const char *grouping)
{
	char reverse[32];
	char prefix[3];
	size_t digits;
	size_t precision_zeroes;
	size_t width_zeroes;
	size_t separator_length;
	size_t separator_count;
	size_t prefix_length;
	size_t run;
	size_t total;
	size_t index;
	int grouped;

	/* The digits, none for a zero that a precision of 0 drops. */
	digits = unsigned_digits(reverse, value, base, upper);
	if (precision == 0 && value == 0)
		digits = 0;

	/* The sign, or the prefix that # asks for. */
	prefix_length = 0;
	if (negative) {
		prefix[prefix_length++] = '-';
	} else if (plus) {
		prefix[prefix_length++] = '+';
	} else if (space) {
		prefix[prefix_length++] = ' ';
	}
	if (alternate && value != 0 && base == 16) {
		prefix[prefix_length++] = '0';
		prefix[prefix_length++] = upper ? 'X' : 'x';
	} else if (alternate && base == 8 &&
		   (digits == 0 || reverse[digits - 1U] != '0')) {
		prefix[prefix_length++] = '0';
	}

	/* The zeros that the precision adds to reach its number of digits. */
	precision_zeroes = 0;
	if (precision > 0 && (size_t)precision > digits)
		precision_zeroes = (size_t)precision - digits;

	/* The separators, counted first because the width includes them. */
	run = precision_zeroes + digits;
	separator_length = 0;
	separator_count = 0;
	if (separator != NULL) {
		separator_length = strlen(separator);
		separator_count = format_group_count(grouping, run);
	}

	/* The zeros that the 0 flag adds to reach the width. */
	width_zeroes = 0;
	total = prefix_length + digits + separator_count * separator_length;
	if (zero && !left && precision < 0 && width > 0 && (size_t)width > total) {
		width_zeroes = (size_t)width - total;
	}

	/* The whole length, which the padding is measured against. */
	total = prefix_length + width_zeroes + run + separator_count * separator_length;

	/* The padding before, the sign, and the zeros of the width. */
	if (!left && width > 0 && (size_t)width > total)
		emit_repeat(output, ' ', (size_t)width - total);
	emit_bytes(output, prefix, prefix_length);
	emit_repeat(output, '0', width_zeroes);

	/* The run of zeros and digits, a separator before each group. */
	for (index = 0;
	     index < run;
	     index++) {
		if (index > 0 && separator != NULL) {
			grouped = format_group_before(grouping, run - index);
			if (grouped)
				emit_bytes(output, separator, separator_length);
		}

		/* The zeros of the precision come first, then the digits from the left. */
		if (index < precision_zeroes) {
			emit_character(output, '0');
		} else {
			emit_character(output, reverse[digits - (index - precision_zeroes) - 1U]);
		}
	}

	/* The padding after, for the - flag. */
	if (left && width > 0 && (size_t)width > total)
		emit_repeat(output, ' ', (size_t)width - total);
}

/* The length modifier of a conversion. */
enum length_modifier {
	LENGTH_DEFAULT,
	LENGTH_CHAR,
	LENGTH_SHORT,
	LENGTH_LONG,
	LENGTH_LONG_LONG,
	LENGTH_INTMAX,
	LENGTH_PTRDIFF,
	LENGTH_SIZE
};

/* One conversion specification of a printf format, as parsed. */
struct format_spec {
	/* The flags: #, -, +, space, 0 and ' (grouping). */
	int alternate, left, plus, space, zero, grouping;

	/* The width, or -1 when none is given; width_position names *m$ (0: plain *). */
	int width;
	int width_from_argument;
	unsigned width_position;

	/* The precision, or -1 when none is given; the same for .* and .*m$. */
	int precision;
	int precision_from_argument;
	unsigned precision_position;

	/* The length modifier and the conversion character. */
	enum length_modifier length;
	char conversion;

	/* The argument %n$ names (1 for the first); 0 for a plain %. */
	unsigned position;
};

/* The type a conversion takes its argument as. */
enum format_type {
	FORMAT_TYPE_NONE,
	FORMAT_TYPE_INT,
	FORMAT_TYPE_UINT,
	FORMAT_TYPE_LONG,
	FORMAT_TYPE_ULONG,
	FORMAT_TYPE_LONG_LONG,
	FORMAT_TYPE_ULONG_LONG,
	FORMAT_TYPE_INTMAX,
	FORMAT_TYPE_UINTMAX,
	FORMAT_TYPE_SIZE,
	FORMAT_TYPE_PTRDIFF,
	FORMAT_TYPE_WINT,
	FORMAT_TYPE_POINTER,
	FORMAT_TYPE_DOUBLE
};

/* One argument, taken by its type. */
union format_argument {
	int as_int;
	unsigned int as_uint;
	long as_long;
	unsigned long as_ulong;
	long long as_long_long;
	unsigned long long as_ulong_long;
	intmax_t as_intmax;
	uintmax_t as_uintmax;
	size_t as_size;
	ptrdiff_t as_ptrdiff;
	wint_t as_wint;
	void *as_pointer;
	double as_double;
};

/* Where a call's arguments come from: in order, or numbered (%n$). */
struct format_arguments {
	va_list *list;
	union format_argument *numbered;  /* [1..count], or NULL for in-order */
};

/*
 * What the scan of a format for numbered arguments has seen so far: the
 * largest number, and how many arguments were named by number and how many
 * were plain.
 */
struct format_census {
	enum format_type types[NL_ARGMAX + 1];
	unsigned maximum;
	int numbered_count;
	int plain_count;
};

static const char *format_parse_position(const char *format, unsigned *position);
static int format_parse_count(const char **cursor);
static const char *format_parse_spec(const char *format, struct format_spec *spec);
static enum format_type format_signed_type(enum length_modifier length);
static enum format_type format_unsigned_type(enum length_modifier length);
static enum format_type format_type_of(const struct format_spec *spec);
static enum format_type format_type_class(enum format_type type);
static union format_argument format_take(struct format_arguments *arguments, enum format_type type, unsigned position);
static int format_note(struct format_census *census, unsigned position, enum format_type type);
static int format_collect(const char *format, va_list *list, union format_argument *numbered);
static int64_t format_signed_value(const struct format_spec *spec, const union format_argument *argument);
static uint64_t format_unsigned_value(const struct format_spec *spec, const union format_argument *argument);
static void format_store_count(void *pointer, enum length_modifier length, size_t count);
static void format_numeric_symbols(const char **separator, const char **grouping);
static void format_pad_before(struct format_output *output, const struct format_spec *spec, size_t length);
static void format_pad_after(struct format_output *output, const struct format_spec *spec, size_t length);
static void format_resolve_sizes(struct format_spec *spec, struct format_arguments *arguments);
static int format_convert_string(struct format_output *output, const struct format_spec *spec, const union format_argument *argument);
static int format_convert_character(struct format_output *output, const struct format_spec *spec, const union format_argument *argument);
static void format_convert_integer(struct format_output *output, const struct format_spec *spec, const union format_argument *argument, const char *separator, const char *grouping);
static int format_convert(struct format_output *output, struct format_spec *spec, struct format_arguments *arguments);
static int format_core(char *buffer, size_t size, const char *format, va_list arguments, int count_characters);

/*
 * Reads n$ when digits followed by a dollar sign start the text.
 *
 * It returns the text after the dollar sign and stores the number, or returns
 * the text unchanged with 0 stored when there is no such position.  A number
 * above NL_ARGMAX is stored as NL_ARGMAX + 1, which the argument scan
 * refuses, so a huge number cannot overflow.  "0$" is refused the same way; a
 * longer run of digits that starts with 0 is the 0 flag and a width.
 */
static const char *
format_parse_position(
	const char *format,
	unsigned *position)
{
	const char *end;
	unsigned number;

	/* The run of digits, which must end at a dollar sign. */
	*position = 0;
	end = format;
	while (*end >= '0' && *end <= '9')
		end++;

	/* No digits, or digits that do not end at a dollar sign, name no argument. */
	if (end == format || *end != '$')
		return format;

	/* A run that starts with 0 is a position only when it is "0" alone. */
	if (*format == '0') {
		if (end != format + 1)
			return format;

		/* "0$" names no argument; NL_ARGMAX + 1 makes the scan refuse it. */
		*position = NL_ARGMAX + 1U;
		return end + 1;
	}

	/* The number, stopped one past the largest the library takes. */
	number = 0;
	while (format != end) {
		/* A digit adds a decimal place, until the number is past the largest. */
		if (number <= NL_ARGMAX) {
			number = number * 10U + (unsigned)(*format - '0');
		}

		/* The digit is read. */
		format++;
	}

	/* A number past the largest is refused later, as NL_ARGMAX + 1. */
	if (number > NL_ARGMAX) {
		number = NL_ARGMAX + 1U;
	}

	/* Succeeded: the position, and the text after its dollar sign. */
	*position = number;
	return end + 1;
}

/* Reads a run of digits as a count, stopped at INT_MAX instead of overflowing. */
static int
format_parse_count(
	const char **cursor)
{
	const char *format;
	int count;
	int digit;

	/* Each digit adds one decimal place. */
	format = *cursor;
	count = 0;
	while (*format >= '0' && *format <= '9') {
		digit = *format - '0';
		if (count > (INT_MAX - digit) / 10) {
			count = INT_MAX;
		} else {
			count = count * 10 + digit;
		}

		/* The digit is read. */
		format++;
	}

	/* Succeeded: the count, and the text after the digits. */
	*cursor = format;
	return count;
}

/*
 * Reads the conversion specification that follows a percent sign.
 *
 * The order is the POSIX one: n$, flags, width, precision, length,
 * conversion.  It returns the text after the conversion character, or the
 * terminating null when the format ends inside the specification.
 */
static const char *
format_parse_spec(
	const char *format,
	struct format_spec *spec)
{
	/* No flag, no width, no precision and no length until they are read. */
	memset(spec, 0, sizeof(*spec));
	spec->width = -1;
	spec->precision = -1;
	spec->length = LENGTH_DEFAULT;

	/* The argument number, when there is one. */
	format = format_parse_position(format, &spec->position);

	/* The flags, which come in any order. */
	for (;;) {
		if (*format == '#') {
			spec->alternate = 1;
		} else if (*format == '-') {
			spec->left = 1;
		} else if (*format == '+') {
			spec->plus = 1;
		} else if (*format == ' ') {
			spec->space = 1;
		} else if (*format == '0') {
			spec->zero = 1;
		} else if (*format == '\'') {
			spec->grouping = 1;
		} else {
			break;
		}

		/* The flag is read; another may follow. */
		format++;
	}

	/* The width: a number, * or *m$. */
	if (*format == '*') {
		format++;
		spec->width_from_argument = 1;
		format = format_parse_position(format, &spec->width_position);
	} else if (*format >= '1' && *format <= '9') {
		spec->width = format_parse_count(&format);
	}

	/* The precision: . and then a number, * or *m$; a bare . is 0. */
	if (*format == '.') {
		format++;
		spec->precision = 0;
		if (*format == '*') {
			format++;
			spec->precision_from_argument = 1;
			format = format_parse_position(format, &spec->precision_position);
		} else {
			spec->precision = format_parse_count(&format);
		}
	}

	/* The length modifier. */
	if (*format == 'h') {
		format++;
		spec->length = LENGTH_SHORT;
		if (*format == 'h') {
			format++;
			spec->length = LENGTH_CHAR;
		}
	} else if (*format == 'l') {
		format++;
		spec->length = LENGTH_LONG;
		if (*format == 'l') {
			format++;
			spec->length = LENGTH_LONG_LONG;
		}
	} else if (*format == 'j') {
		format++;
		spec->length = LENGTH_INTMAX;
	} else if (*format == 'z') {
		format++;
		spec->length = LENGTH_SIZE;
	} else if (*format == 't') {
		format++;
		spec->length = LENGTH_PTRDIFF;
	}

	/* The conversion character; the end of the format stays where it is. */
	spec->conversion = *format;
	if (*format != '\0')
		format++;

	/* C and S are lc and ls. */
	if (spec->conversion == 'C') {
		spec->conversion = 'c';
		spec->length = LENGTH_LONG;
	} else if (spec->conversion == 'S') {
		spec->conversion = 's';
		spec->length = LENGTH_LONG;
	}

	/* Succeeded: the text after the specification. */
	return format;
}

/* Returns the type a signed integer conversion takes, by its length. */
static enum format_type
format_signed_type(
	enum length_modifier length)
{
	enum format_type type;

	/* hh and h take an int; z and t take a type of the size of ptrdiff_t. */
	if (length == LENGTH_LONG) {
		type = FORMAT_TYPE_LONG;
	} else if (length == LENGTH_LONG_LONG) {
		type = FORMAT_TYPE_LONG_LONG;
	} else if (length == LENGTH_INTMAX) {
		type = FORMAT_TYPE_INTMAX;
	} else if (length == LENGTH_SIZE || length == LENGTH_PTRDIFF) {
		type = FORMAT_TYPE_PTRDIFF;
	} else {
		type = FORMAT_TYPE_INT;
	}

	/* Succeeded: the type to take the argument as. */
	return type;
}

/* Returns the type an unsigned integer conversion takes, by its length. */
static enum format_type
format_unsigned_type(
	enum length_modifier length)
{
	enum format_type type;

	/* hh and h take an unsigned int; z and t are read as size_t. */
	if (length == LENGTH_LONG) {
		type = FORMAT_TYPE_ULONG;
	} else if (length == LENGTH_LONG_LONG) {
		type = FORMAT_TYPE_ULONG_LONG;
	} else if (length == LENGTH_INTMAX) {
		type = FORMAT_TYPE_UINTMAX;
	} else if (length == LENGTH_SIZE || length == LENGTH_PTRDIFF) {
		type = FORMAT_TYPE_SIZE;
	} else {
		type = FORMAT_TYPE_UINT;
	}

	/* Succeeded: the type to take the argument as. */
	return type;
}

/* Returns the type a conversion's own argument is taken as. */
static enum format_type
format_type_of(
	const struct format_spec *spec)
{
	enum format_type type;

	/* The conversion decides, and the length picks the size. */
	type = FORMAT_TYPE_NONE;
	switch (spec->conversion) {
	case 'd':
	case 'i':
		type = format_signed_type(spec->length);
		break;
	case 'u':
	case 'o':
	case 'x':
	case 'X':
		type = format_unsigned_type(spec->length);
		break;
	case 'c':
		/* A wide character for lc, an int otherwise. */
		type = FORMAT_TYPE_INT;
		if (spec->length == LENGTH_LONG) {
			type = FORMAT_TYPE_WINT;
		}

		/* An int for c, the wide character for lc. */
		break;
	case 's':
	case 'p':
	case 'n':
		type = FORMAT_TYPE_POINTER;
		break;
	case 'f':
	case 'F':
	case 'e':
	case 'E':
	case 'g':
	case 'G':
		type = FORMAT_TYPE_DOUBLE;
		break;
	default:
		/* % and an unknown conversion take no argument. */
		break;
	}

	/* Succeeded: the type, or none. */
	return type;
}

/*
 * Maps a type to the one of its class: a signed and an unsigned type of the
 * same size are one class, so one number may be read as either.
 */
static enum format_type
format_type_class(
	enum format_type type)
{
	enum format_type class_type;

	/* The unsigned type of each pair stands for the signed one. */
	class_type = type;
	switch (type) {
	case FORMAT_TYPE_UINT:
		class_type = FORMAT_TYPE_INT;
		break;
	case FORMAT_TYPE_ULONG:
		class_type = FORMAT_TYPE_LONG;
		break;
	case FORMAT_TYPE_ULONG_LONG:
		class_type = FORMAT_TYPE_LONG_LONG;
		break;
	case FORMAT_TYPE_UINTMAX:
		class_type = FORMAT_TYPE_INTMAX;
		break;
	case FORMAT_TYPE_SIZE:
		class_type = FORMAT_TYPE_PTRDIFF;
		break;
	default:
		/* Any other type is its own class. */
		break;
	}

	/* Succeeded: the class. */
	return class_type;
}

/*
 * Takes one argument of a type: the next one of the call, or, when a
 * position is given, the one the scan stored under that number.
 */
static union format_argument
format_take(
	struct format_arguments *arguments,
	enum format_type type,
	unsigned position)
{
	union format_argument value;

	/* A value of zero for anything the scan did not store. */
	memset(&value, 0, sizeof(value));

	/* A numbered argument was read by the scan of the format. */
	if (position != 0) {
		if (position <= NL_ARGMAX) {
			value = arguments->numbered[position];
		}

		/* The stored argument, or zero for a number the scan never stored. */
		return value;
	}

	/* The next argument of the call, by its type. */
	switch (type) {
	case FORMAT_TYPE_INT:
		value.as_int = va_arg(*arguments->list, int);
		break;
	case FORMAT_TYPE_UINT:
		value.as_uint = va_arg(*arguments->list, unsigned int);
		break;
	case FORMAT_TYPE_LONG:
		value.as_long = va_arg(*arguments->list, long);
		break;
	case FORMAT_TYPE_ULONG:
		value.as_ulong = va_arg(*arguments->list, unsigned long);
		break;
	case FORMAT_TYPE_LONG_LONG:
		value.as_long_long = va_arg(*arguments->list, long long);
		break;
	case FORMAT_TYPE_ULONG_LONG:
		value.as_ulong_long = va_arg(*arguments->list, unsigned long long);
		break;
	case FORMAT_TYPE_INTMAX:
		value.as_intmax = va_arg(*arguments->list, intmax_t);
		break;
	case FORMAT_TYPE_UINTMAX:
		value.as_uintmax = va_arg(*arguments->list, uintmax_t);
		break;
	case FORMAT_TYPE_SIZE:
		value.as_size = va_arg(*arguments->list, size_t);
		break;
	case FORMAT_TYPE_PTRDIFF:
		value.as_ptrdiff = va_arg(*arguments->list, ptrdiff_t);
		break;
	case FORMAT_TYPE_WINT:
		value.as_wint = va_arg(*arguments->list, wint_t);
		break;
	case FORMAT_TYPE_POINTER:
		value.as_pointer = va_arg(*arguments->list, void *);
		break;
	case FORMAT_TYPE_DOUBLE:
		value.as_double = va_arg(*arguments->list, double);
		break;
	case FORMAT_TYPE_NONE:
		break;
	}

	/* Succeeded: the argument. */
	return value;
}

/*
 * Records that an argument is taken as a type, by number or in order.
 *
 * It returns -1 when the number is outside 1 to NL_ARGMAX or the number has
 * already been given another type.
 */
static int
format_note(
	struct format_census *census,
	unsigned position,
	enum format_type type)
{
	enum format_type seen;
	enum format_type seen_class;
	enum format_type new_class;

	/* A plain argument is only counted. */
	if (position == 0) {
		census->plain_count++;
		return 0;
	}

	/* A number outside 1 to NL_ARGMAX has no argument. */
	if (position > NL_ARGMAX)
		return -1;

	/* A number given two types of different sizes cannot be read both ways. */
	seen = census->types[position];
	if (seen != FORMAT_TYPE_NONE) {
		seen_class = format_type_class(seen);
		new_class = format_type_class(type);
		if (seen_class != new_class)
			return -1;
	}

	/* The type of the number, and the largest number so far. */
	census->types[position] = type;
	if (position > census->maximum) {
		census->maximum = position;
	}

	/* One more argument is named by number. */
	census->numbered_count++;

	/* Succeeded: the number is noted. */
	return 0;
}

/*
 * Scans a format once for numbered arguments and, when it has any, reads them
 * all from the call into numbered[1..], so that the conversions can take them
 * in any order.
 *
 * It returns 0 for a format that takes its arguments in order, 1 for a
 * numbered one, and -1 for a format POSIX leaves undefined and this library
 * refuses: numbered and plain arguments mixed, a number outside 1 to
 * NL_ARGMAX, a number left out below the largest, or one number given two
 * types.
 */
static int
format_collect(
	const char *format,
	va_list *list,
	union format_argument *numbered)
{
	struct format_census census;
	struct format_arguments arguments;
	struct format_spec spec;
	enum format_type type;
	unsigned number;
	int status;

	/* No number has a type yet. */
	memset(&census, 0, sizeof(census));

	/* Every specification, noting the arguments it takes. */
	while (*format != '\0') {
		if (*format != '%') {
			format++;
			continue;
		}

		/* A percent sign starts a specification, and %% is not one. */
		format++;
		if (*format == '%') {
			format++;
			continue;
		}

		/* The specification; a format that ends inside it has nothing more. */
		format = format_parse_spec(format, &spec);
		if (spec.conversion == '\0')
			break;

		/* The width and the precision, when they come from arguments. */
		if (spec.width_from_argument) {
			status = format_note(&census, spec.width_position, FORMAT_TYPE_INT);
			if (status != 0)
				return -1;
		}

		/* The same for the precision. */
		if (spec.precision_from_argument) {
			status = format_note(&census, spec.precision_position, FORMAT_TYPE_INT);
			if (status != 0)
				return -1;
		}

		/* The converted argument, when the conversion takes one. */
		type = format_type_of(&spec);
		if (type != FORMAT_TYPE_NONE) {
			status = format_note(&census, spec.position, type);
			if (status != 0)
				return -1;
		}
	}

	/* A format with no numbered argument is read in order by the conversions. */
	if (census.numbered_count == 0)
		return 0;

	/* Numbered and plain arguments cannot be mixed. */
	if (census.plain_count != 0)
		return -1;

	/* Every number below the largest must be given a type. */
	for (number = 1; number <= census.maximum; number++) {
		if (census.types[number] == FORMAT_TYPE_NONE)
			return -1;
	}

	/* The arguments of the call, in number order, each by its type. */
	arguments.list = list;
	arguments.numbered = NULL;
	for (number = 1; number <= census.maximum; number++)
		numbered[number] = format_take(&arguments, census.types[number], 0);

	/* Succeeded: the arguments are numbered and read. */
	return 1;
}

/* Returns the value of a signed integer argument, by the length of its conversion. */
static int64_t
format_signed_value(
	const struct format_spec *spec,
	const union format_argument *argument)
{
	int64_t value;
	unsigned int low;

	/* The argument is stored under the member the length reads. */
	if (spec->length == LENGTH_LONG) {
		value = argument->as_long;
	} else if (spec->length == LENGTH_LONG_LONG) {
		value = argument->as_long_long;
	} else if (spec->length == LENGTH_INTMAX) {
		value = argument->as_intmax;
	} else if (spec->length == LENGTH_SIZE || spec->length == LENGTH_PTRDIFF) {
		value = argument->as_ptrdiff;
	} else if (spec->length == LENGTH_CHAR) {
		/* hh converts to signed char: the low 8 bits, as a signed value. */
		low = (unsigned int)argument->as_int & 0xffU;
		value = (int64_t)low;
		if (low >= 0x80U) {
			value = (int64_t)low - 0x100;
		}
	} else if (spec->length == LENGTH_SHORT) {
		/* h converts to short: the low 16 bits, as a signed value. */
		low = (unsigned int)argument->as_int & 0xffffU;
		value = (int64_t)low;
		if (low >= 0x8000U) {
			value = (int64_t)low - 0x10000;
		}
	} else {
		value = argument->as_int;
	}

	/* Succeeded: the value. */
	return value;
}

/* Returns the value of an unsigned integer argument, by the length of its conversion. */
static uint64_t
format_unsigned_value(
	const struct format_spec *spec,
	const union format_argument *argument)
{
	uint64_t value;

	/* The argument is stored under the member the length reads. */
	if (spec->length == LENGTH_LONG) {
		value = argument->as_ulong;
	} else if (spec->length == LENGTH_LONG_LONG) {
		value = argument->as_ulong_long;
	} else if (spec->length == LENGTH_INTMAX) {
		value = argument->as_uintmax;
	} else if (spec->length == LENGTH_SIZE || spec->length == LENGTH_PTRDIFF) {
		value = argument->as_size;
	} else if (spec->length == LENGTH_CHAR) {
		/* hh converts to unsigned char. */
		value = argument->as_uint & 0xffU;
	} else if (spec->length == LENGTH_SHORT) {
		/* h converts to unsigned short. */
		value = argument->as_uint & 0xffffU;
	} else {
		value = argument->as_uint;
	}

	/* Succeeded: the value. */
	return value;
}

/*
 * Stores the number of bytes written so far through the pointer of %n.
 *
 * The pointer's type is the one the length names: int, signed char, short,
 * long, long long, intmax_t, or, for z and t, the signed type of size_t, which
 * has the size of ptrdiff_t.  A count that does not fit keeps its low bits;
 * it is computed as unsigned and copied, so no implementation-defined
 * conversion to a signed type is involved.
 */
static void
format_store_count(
	void *pointer,
	enum length_modifier length,
	size_t count)
{
	unsigned char small;
	unsigned short medium;
	unsigned int plain;
	unsigned long wide;
	unsigned long long wider;
	uintmax_t widest;
	size_t sized;

	/* The count, in the unsigned type of the size the length names. */
	switch (length) {
	case LENGTH_CHAR:
		small = (unsigned char)(count & 0xffU);
		memcpy(pointer, &small, sizeof(small));
		break;
	case LENGTH_SHORT:
		medium = (unsigned short)(count & 0xffffU);
		memcpy(pointer, &medium, sizeof(medium));
		break;
	case LENGTH_LONG:
		wide = (unsigned long)count;
		memcpy(pointer, &wide, sizeof(wide));
		break;
	case LENGTH_LONG_LONG:
		wider = (unsigned long long)count;
		memcpy(pointer, &wider, sizeof(wider));
		break;
	case LENGTH_INTMAX:
		widest = (uintmax_t)count;
		memcpy(pointer, &widest, sizeof(widest));
		break;
	case LENGTH_SIZE:
	case LENGTH_PTRDIFF:
		sized = count;
		memcpy(pointer, &sized, sizeof(sized));
		break;
	case LENGTH_DEFAULT:
		plain = (unsigned int)count;
		memcpy(pointer, &plain, sizeof(plain));
		break;
	}
}

/*
 * Reads the thousands separator and the grouping of the current locale.
 *
 * Both are NULL when the locale has no separator or no grouping, which is
 * the C locale, so that nothing is grouped.
 */
static void
format_numeric_symbols(
	const char **separator,
	const char **grouping)
{
	struct lconv *conventions;

	/* Starts with no grouping. */
	*separator = NULL;
	*grouping = NULL;

	/* The locale's conventions. */
	conventions = localeconv();
	if (conventions == NULL)
		return;

	/* A separator and a grouping are both needed to group. */
	if (conventions->thousands_sep == NULL || conventions->thousands_sep[0] == '\0')
		return;

	/* The grouping that says how many digits make a group. */
	if (conventions->grouping == NULL || conventions->grouping[0] == '\0')
		return;

	/* Succeeded: the locale groups. */
	*separator = conventions->thousands_sep;
	*grouping = conventions->grouping;
}

/* Writes the spaces before text of a length, when the width is larger and the - flag is not given. */
static void
format_pad_before(
	struct format_output *output,
	const struct format_spec *spec,
	size_t length)
{
	/* The - flag pads after the text instead. */
	if (spec->left)
		return;

	/* Succeeded: the spaces that fill the width. */
	if (spec->width > 0 && (size_t)spec->width > length)
		emit_repeat(output, ' ', (size_t)spec->width - length);
}

/* Writes the spaces after text of a length, when the width is larger and the - flag is given. */
static void
format_pad_after(
	struct format_output *output,
	const struct format_spec *spec,
	size_t length)
{
	/* Without the - flag the padding went before the text. */
	if (!spec->left)
		return;

	/* Succeeded: the spaces that fill the width. */
	if (spec->width > 0 && (size_t)spec->width > length)
		emit_repeat(output, ' ', (size_t)spec->width - length);
}

/*
 * Takes the width and the precision that come from arguments, and settles
 * what is left of them: no width is 0, and a negative precision is none.
 */
static void
format_resolve_sizes(
	struct format_spec *spec,
	struct format_arguments *arguments)
{
	union format_argument argument;
	int value;

	/* The width from an argument; a negative one is the - flag and a width. */
	if (spec->width_from_argument) {
		argument = format_take(arguments, FORMAT_TYPE_INT, spec->width_position);
		value = argument.as_int;
		spec->width = value;
		if (value < 0) {
			spec->left = 1;
			spec->width = INT_MAX;
			if (value != INT_MIN)
				spec->width = -value;
		}
	}

	/* No width is a width of 0. */
	if (spec->width < 0)
		spec->width = 0;

	/* The precision from an argument; a negative one is no precision. */
	if (spec->precision_from_argument) {
		argument = format_take(arguments, FORMAT_TYPE_INT, spec->precision_position);
		value = argument.as_int;
		spec->precision = value;
		if (value < 0)
			spec->precision = -1;
	}
}

/*
 * Writes %s or %ls.  It returns -1 when a wide string cannot be converted
 * to bytes, and 0 otherwise.
 */
static int
format_convert_string(
	struct format_output *output,
	const struct format_spec *spec,
	const union format_argument *argument)
{
	const wchar_t *wide_text;
	const char *text;
	size_t text_length;
	int status;

	/* A wide string is written in its multibyte form. */
	if (spec->length == LENGTH_LONG) {
		wide_text = argument->as_pointer;
		if (wide_text == NULL)
			wide_text = format_null_wide;

		/* How many bytes of it the precision lets through. */
		text_length = wide_text_length(wide_text, spec->precision);
		if (text_length == (size_t)-1)
			return -1;

		/* The padding, the text, and the padding of the - flag. */
		format_pad_before(output, spec, text_length);
		status = emit_wide_text(output, wide_text, text_length);
		if (status != 0)
			return -1;

		/* The padding of the - flag. */
		format_pad_after(output, spec, text_length);

		/* Succeeded: the wide string is written. */
		return 0;
	}

	/* A null pointer reads as the text "(null)". */
	text = argument->as_pointer;
	if (text == NULL)
		text = "(null)";

	/* How many bytes of it the precision lets through. */
	text_length = strlen(text);
	if (spec->precision >= 0)
		text_length = strnlen(text, (size_t)spec->precision);

	/* The padding, the text, and the padding of the - flag. */
	format_pad_before(output, spec, text_length);
	emit_bytes(output, text, text_length);
	format_pad_after(output, spec, text_length);

	/* Succeeded: the string is written. */
	return 0;
}

/*
 * Writes %c or %lc.  It returns -1 when a wide character cannot be
 * converted to bytes, and 0 otherwise.
 */
static int
format_convert_character(
	struct format_output *output,
	const struct format_spec *spec,
	const union format_argument *argument)
{
	mbstate_t state;
	char bytes[4];
	size_t count;

	/* A wide character is written in its multibyte form. */
	if (spec->length == LENGTH_LONG) {
		memset(&state, 0, sizeof(state));
		count = wcrtomb(bytes, (wchar_t)argument->as_wint, &state);
		if (count == (size_t)-1)
			return -1;

		/* The padding, the bytes, and the padding of the - flag. */
		format_pad_before(output, spec, 1U);
		emit_bytes(output, bytes, count);
		format_pad_after(output, spec, 1U);

		/* Succeeded: the wide character is written. */
		return 0;
	}

	/* The padding, the byte, and the padding of the - flag. */
	format_pad_before(output, spec, 1U);
	emit_character(output, (char)argument->as_int);
	format_pad_after(output, spec, 1U);

	/* Succeeded: the character is written. */
	return 0;
}

/* Writes %d, %i, %u, %o, %x, %X or %p, grouped by separator and grouping when they are given. */
static void
format_convert_integer(
	struct format_output *output,
	const struct format_spec *spec,
	const union format_argument *argument,
	const char *separator,
	const char *grouping)
{
	int64_t signed_value;
	uint64_t value;
	unsigned int base;
	int negative;
	char conversion;

	/* A signed integer: its sign and its magnitude. */
	conversion = spec->conversion;
	if (conversion == 'd' || conversion == 'i') {
		signed_value = format_signed_value(spec, argument);
		negative = 0;
		value = (uint64_t)signed_value;
		if (signed_value < 0) {
			negative = 1;
			value = 0U - (uint64_t)signed_value;
		}

		/* The digits with the sign, the padding and the grouping. */
		emit_integer(output, value, negative, 10, 0, spec->alternate,
			     spec->left, spec->plus, spec->space, spec->zero,
			     spec->width, spec->precision, separator, grouping);
		return;
	}

	/* A pointer: hexadecimal, with the prefix. */
	if (conversion == 'p') {
		value = (uintptr_t)argument->as_pointer;
		emit_integer(output, value, 0, 16, 0, 1, spec->left, 0, 0,
			     spec->zero, spec->width, spec->precision, NULL, NULL);
		return;
	}

	/* An unsigned integer: octal, decimal or hexadecimal. */
	base = 16U;
	if (conversion == 'o') {
		base = 8U;
	} else if (conversion == 'u') {
		base = 10U;
	}

	/* The digits with the padding and the grouping. */
	value = format_unsigned_value(spec, argument);
	emit_integer(output, value, 0, base, conversion == 'X', spec->alternate,
		     spec->left, 0, 0, spec->zero, spec->width, spec->precision,
		     separator, grouping);
}

/*
 * Writes one conversion: takes its width, precision and argument, and
 * writes the converted text with the padding.
 *
 * It returns -1 when a wide character or string cannot be converted to
 * bytes, and 0 otherwise.
 */
static int
format_convert(
	struct format_output *output,
	struct format_spec *spec,
	struct format_arguments *arguments)
{
	union format_argument argument;
	const char *separator;
	const char *grouping;
	size_t count;
	char conversion;
	int status;

	/* The width and the precision, which may come from arguments. */
	format_resolve_sizes(spec, arguments);

	/* The converted argument. */
	argument = format_take(arguments, format_type_of(spec), spec->position);

	/* The ' flag groups the integer part of d, i, u, f, F, g and G. */
	conversion = spec->conversion;
	separator = NULL;
	grouping = NULL;
	if (spec->grouping) {
		if (conversion == 'd' || conversion == 'i' || conversion == 'u' ||
		    conversion == 'f' || conversion == 'F' ||
		    conversion == 'g' || conversion == 'G')
			format_numeric_symbols(&separator, &grouping);
	}

	/*
	 * %n stores the count and writes nothing.  The flags, width and precision
	 * mean nothing to it; C leaves them undefined and this library ignores them.
	 */
	if (conversion == 'n') {
		count = output->length;
		if (output->count_characters) {
			count = output->characters;
		}

		/* The count goes through the pointer the argument holds. */
		format_store_count(argument.as_pointer, spec->length, count);
		return 0;
	}

	/* A string or a character may fail to convert to bytes. */
	status = 0;
	if (conversion == 's') {
		status = format_convert_string(output, spec, &argument);
	} else if (conversion == 'c') {
		status = format_convert_character(output, spec, &argument);
	} else if (conversion == 'd' || conversion == 'i' || conversion == 'u' ||
		   conversion == 'o' || conversion == 'x' || conversion == 'X' ||
		   conversion == 'p') {
		format_convert_integer(output, spec, &argument, separator, grouping);
	} else if (conversion == 'f' || conversion == 'F' || conversion == 'e' ||
		   conversion == 'E' || conversion == 'g' || conversion == 'G') {
#ifdef KERN_NO_PRINTF_FLOAT
		emit_bytes(output, "[float]", 7U);
#else
		emit_float(output, argument.as_double, conversion, spec->alternate,
			   spec->left, spec->plus, spec->space, spec->zero,
			   spec->width, spec->precision, separator, grouping);
#endif
	} else {
		/* An unknown conversion is written as it was given. */
		emit_character(output, '%');
		emit_character(output, conversion);
	}

	/* A conversion that failed fails the call. */
	if (status != 0)
		return -1;

	/* Succeeded: the conversion is written. */
	return 0;
}

/*
 * Writes a formatted string into a buffer of a given size.
 *
 * It is the one printf core.  count_characters picks what %n counts: bytes
 * for the narrow functions, or characters for the wide-character ones.
 */
static int
format_core(char *buffer, size_t size, const char *format, va_list arguments,
	    int count_characters)
{
	struct format_output output;
	union format_argument numbered[NL_ARGMAX + 1];
	struct format_arguments taken;
	struct format_spec spec;
	size_t terminator;
	va_list collect;
	va_list local;
	int collected;
	int status;

	/* Nothing is written yet, and no character is in progress. */
	memset(&output, 0, sizeof(output));
	output.buffer = buffer;
	output.size = size;
	output.count_characters = count_characters;

	/*
	 * Reads the numbered arguments before anything is written.  A format that
	 * mixes numbered and plain arguments, or numbers them wrongly, fails with
	 * EINVAL: POSIX gives EINVAL for too few arguments, and a mixed format is
	 * refused for the same reason.
	 */
	va_copy(collect, arguments);
	collected = format_collect(format, &collect, numbered);
	va_end(collect);
	if (collected < 0) {
		errno = EINVAL;
		return -1;
	}

	/* The arguments the conversions take: numbered, or in order from a copy. */
	va_copy(local, arguments);
	taken.list = &local;
	taken.numbered = NULL;
	if (collected > 0)
		taken.numbered = numbered;

	/* Every character of the format, and every conversion in it. */
	status = 0;
	while (*format != '\0') {
		if (*format != '%') {
			emit_character(&output, *format);
			format++;
			continue;
		}

		/* A percent sign starts a specification, and %% is not one. */
		format++;
		if (*format == '%') {
			emit_character(&output, *format);
			format++;
			continue;
		}

		/* A format that ends inside a specification has nothing more to write. */
		format = format_parse_spec(format, &spec);
		if (spec.conversion == '\0')
			break;

		/* A wide string or character that cannot be converted fails the call. */
		status = format_convert(&output, &spec, &taken);
		if (status != 0)
			break;
	}

	/* The copy of the arguments is no longer needed. */
	va_end(local);
	if (status != 0)
		return -1;

	/* The terminating null, inside the buffer. */
	if (size != 0) {
		terminator = size - 1U;
		if (output.length < size)
			terminator = output.length;
		buffer[terminator] = '\0';
	}

	/* Succeeded: the length the whole output has, whatever fit. */
	if (output.length > (size_t)INT_MAX) {
		return INT_MAX;
	}

	/* The length fits an int. */
	return (int)output.length;
}

int
vsnprintf(char *buffer, size_t size, const char *format, va_list arguments)
{
	return format_core(buffer, size, format, arguments, 0);
}

int
__libc_vsnprintf_wide(char *buffer, size_t size, const char *format,
		      va_list arguments)
{
	return format_core(buffer, size, format, arguments, 1);
}

int
snprintf(char *buffer, size_t size, const char *format, ...)
{
	va_list arguments;
	int result;
	va_start(arguments, format);
	result = vsnprintf(buffer, size, format, arguments);
	va_end(arguments);
	return result;
}
