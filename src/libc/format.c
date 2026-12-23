/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "format-internal.h"
#include "src/libc/fpformat.h"

/*
 * The first length a printf cannot return.  The length of an output stops
 * here, and a call that reaches it fails.
 */
#define FORMAT_LENGTH_LIMIT ((size_t)INT_MAX + 1U)

/*
 * Where one call's output goes and how much of it there has been.
 *
 * length counts every byte the format produces, including those a too-small
 * buffer cannot hold, because that is what snprintf returns and %n stores.
 * It stops at FORMAT_LENGTH_LIMIT, so that no sum of lengths can wrap, and
 * size is no larger than that, so that nothing is written past it.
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
 * negative is the sign of the value and round_mode the direction (a
 * ZFP_ROUND_ value) in which the digits are rounded.
 */
struct float_decimal {
	unsigned char digits[FLOAT_DECIMAL_MAX + 1];
	int count;
	int integer_count;
	unsigned int negative;
	int round_mode;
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

/* What kind of number a floating value is. */
enum float_kind {
	FLOAT_KIND_ZERO,
	FLOAT_KIND_FINITE,
	FLOAT_KIND_INFINITY,
	FLOAT_KIND_NAN
};

/*
 * A floating value of any type as a sign, an integer mantissa and a power of
 * two: the magnitude is mantissa * 2^exponent.  mantissa has at most 113 bits,
 * least significant word first.  Zero, infinity and not-a-number have no
 * mantissa.  The value is read from the bits of the argument, so that no
 * arithmetic of the argument's type is needed.  round_mode is the direction (a
 * ZFP_ROUND_ value) in which a conversion rounds the value.
 */
struct float_parts {
	int negative;
	enum float_kind kind;
	uint32_t mantissa[4];
	int exponent;
	int round_mode;
};

/*
 * The mantissa of a hexadecimal conversion, shifted left until its top bit is
 * bit 127, so that the first digit is the 1 at bit 127 and the hexadecimal
 * digits after the point are the groups of four bits below it.
 */
struct float_hex {
	uint64_t high;
	uint64_t low;
};

/*
 * The size of the big integers of a long double's digits.
 *
 * The integer part of a long double is below 2^16384, which is 512 words and
 * 4933 decimal digits.  The fraction of the smallest binary128 value has the
 * denominator 2^16494; the fraction times ten has 16498 bits, which is 516
 * words.  A few words more are kept for both.
 */
#define FLOAT_LONG_WORDS 520

/* Groups of nine decimal digits of a long double's integer part: 549 are needed. */
#define FLOAT_LONG_CHUNKS 552

/*
 * The exact decimal digits of a finite magnitude, made one at a time.
 *
 * Digit index 0 is the first integer digit, or the first fraction digit
 * when the value is below 1; integer_count digits come before the point.
 * Making the digits one at a time keeps the memory to a few kilobytes: the
 * whole 16494-digit fraction of the smallest binary128 value is never held.
 * negative is the sign of the value and round_mode the direction (a ZFP_ROUND_
 * value) in which the digits are rounded.
 */
struct float_digits {
	/* The integer part, in base 10^9, most significant first. */
	uint32_t chunks[FLOAT_LONG_CHUNKS];
	int chunk_count;
	int integer_count;

	/* The fraction is fraction / 2^scale. */
	uint32_t fraction[4];
	int scale;

	/* The fraction digits not yet made, times 2^scale; and how many words may be nonzero. */
	uint32_t work[FLOAT_LONG_WORDS];
	int work_count;

	/* The index of the next digit. */
	int position;

	/* The sign of the value and the direction of its rounding. */
	unsigned int negative;
	int round_mode;
};

/*
 * How the first digits of a value round in the direction asked: whether the
 * magnitude grows, and where the last digit that is not 9 and the last that is
 * not 0 are.  -1 means there is none.
 */
struct float_round {
	int up;
	int last_non_nine;
	int last_nonzero;
};

static void sink_character(struct float_sink *sink, char character);
static void sink_separator(struct float_sink *sink);
static void sink_zeros(struct float_sink *sink, size_t count);
static char decimal_character(const struct float_decimal *decimal, int index);
static void sink_exponent(struct float_sink *sink, int exponent, int upper);
static void big_from_u64(uint32_t *words, uint64_t value, unsigned int shift);
static uint32_t big_divide_small(uint32_t *words, uint32_t divisor);
static int big_is_zero(const uint32_t *words);
static void exact_decimal(double magnitude, struct float_decimal *decimal);
static void integer_digits(uint32_t *words, struct float_decimal *decimal);
static void fraction_digits(uint32_t *words, unsigned int scale, struct float_decimal *decimal);
static int general_fraction(int precision, int exponent);
static int decimal_keep(const struct float_decimal *decimal, int start, int precision);
static void round_decimal(struct float_decimal *decimal, int keep);
static int first_nonzero(const struct float_decimal *decimal);
static void format_fixed(struct float_sink *sink, const struct float_decimal *exact, int precision, int alternate, int strip);
static void format_exponential(struct float_sink *sink, const struct float_decimal *exact, int precision, int upper, int alternate, int strip);
static void format_general(struct float_sink *sink, const struct float_decimal *exact, int precision, int upper, int alternate);
static void format_magnitude(struct float_sink *sink, const struct float_decimal *exact, const char *special, char conversion, int precision, int alternate);
static void emit_float(struct format_output *output, double value, char conversion, int alternate, int left, int plus, int space, int zero, int width, int precision, const char *separator, const char *grouping, int round_mode);
static void float_parts_from_bits(const struct zfp_format *format, struct zfp_bits bits, struct float_parts *parts);
static void float_parts_from_double(double value, struct float_parts *parts);
static void float_parts_from_long_double(long double value, struct float_parts *parts);
static void float_hex_normalize(const struct float_parts *parts, struct float_hex *hex, int *top);
static int float_hex_bit(const struct float_hex *hex, int index);
static int float_hex_sticky(const struct float_hex *hex, int below);
static int float_hex_add(struct float_hex *hex, int index);
static int float_hex_digit(const struct float_hex *hex, int position);
static void sink_hex_exponent(struct float_sink *sink, int exponent, int upper);
static void format_hex(struct float_sink *sink, const struct float_parts *parts, int precision, int upper, int alternate);
static uint32_t long_big_divide_small(uint32_t *words, int count, uint32_t divisor);
static uint32_t long_big_multiply_small(uint32_t *words, int count, uint32_t multiplier);
static int long_big_trim(const uint32_t *words, int count);
static int float_chunk_digits(uint32_t chunk);
static void float_digits_start(struct float_digits *digits, const struct float_parts *parts);
static void float_digits_rewind(struct float_digits *digits);
static int float_digits_integer(const struct float_digits *digits, int position);
static int float_digits_next(struct float_digits *digits);
static int float_digits_spent(const struct float_digits *digits);
static int float_digits_rest(const struct float_digits *digits);
static int float_digits_first(struct float_digits *digits);
static void float_digits_plan(struct float_digits *digits, int keep, struct float_round *round);
static int float_round_digit(const struct float_round *round, int index, int digit);
static int float_round_first(const struct float_round *round, int first);
static int float_digits_keep(int start, int precision);
static void format_long_zero(struct float_sink *sink, char conversion, int precision, int upper, int alternate);
static void format_long_fixed(struct float_sink *sink, struct float_digits *digits, int precision, int alternate, int strip);
static void format_long_exponential(struct float_sink *sink, struct float_digits *digits, int precision, int upper, int alternate, int strip);
static void format_long_general(struct float_sink *sink, struct float_digits *digits, int precision, int upper, int alternate);
static void format_long_decimal(struct float_sink *sink, const struct float_parts *parts, char conversion, int precision, int alternate);
#endif

static int format_group_before(const char *grouping, size_t digits_right);
static size_t format_group_count(const char *grouping, size_t run);

static void format_count_character(struct format_output *output, char character);
static int format_wide_text_characters(const wchar_t *text, int precision, size_t *text_length, size_t *characters);
static int format_multibyte_text_characters(const char *text, int precision, size_t *text_length, size_t *characters);

/* Adds to the length of the output, which stops at FORMAT_LENGTH_LIMIT. */
static void
output_advance(
	struct format_output *output,
	size_t count)
{
	/* The comparison is with what is left, which cannot wrap. */
	if (count > FORMAT_LENGTH_LIMIT - output->length)
		output->length = FORMAT_LENGTH_LIMIT;
	else
		output->length += count;
}

static void
emit_character(struct format_output *output, char character)
{
	if (output->size != 0 && output->length + 1U < output->size)
		output->buffer[output->length] = character;
	output_advance(output, 1U);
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
	/* One at a time while they reach the buffer or must be counted as characters. */
	while (count != 0 && (output->count_characters || output->length + 1U < output->size)) {
		emit_character(output, character);
		count--;
	}

	/* The rest only lengthen the output, however many they are. */
	output_advance(output, count);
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

/*
 * Measures a wide string for the wide-character printf, where the precision
 * and the width count characters.
 *
 * At most precision characters are taken (all of them when precision is
 * negative).  text_length receives the bytes those characters take in the
 * current locale, and characters receives how many there are.  It returns -1
 * when a character has no multibyte form, and 0 otherwise.
 */
static int
format_wide_text_characters(
	const wchar_t *text,
	int precision,
	size_t *text_length,
	size_t *characters)
{
	mbstate_t state;
	char bytes[MB_LEN_MAX];
	size_t count;
	size_t length;
	size_t seen;

	/* Nothing is counted yet, and the conversion starts in its initial state. */
	memset(&state, 0, sizeof(state));
	length = 0;
	seen = 0;

	/* Takes the characters one at a time until the string or the precision ends. */
	while (text[seen] != 0) {
		/* The precision is the most characters that are written. */
		if (precision >= 0 && seen >= (size_t)precision)
			break;

		/* The bytes this character takes. */
		count = wcrtomb(bytes, text[seen], &state);
		if (count == (size_t)-1)
			return -1;

		/* The character is taken. */
		length += count;
		seen++;
	}

	/* The measure of the characters that are written. */
	*text_length = length;
	*characters = seen;

	/* Succeeded: the string is measured. */
	return 0;
}

/*
 * Measures a multibyte string for the wide-character printf, where the
 * precision and the width count characters, as the %s of the wide-character
 * functions converts it with mbrtowc.
 *
 * At most precision characters are taken, and a character is never cut.
 * text_length receives the bytes of the characters taken, and characters
 * receives how many there are.  It returns -1 with errno set to EILSEQ when
 * the string holds an invalid sequence or ends inside a character, and 0
 * otherwise.
 */
static int
format_multibyte_text_characters(
	const char *text,
	int precision,
	size_t *text_length,
	size_t *characters)
{
	mbstate_t state;
	size_t available;
	size_t count;
	size_t length;
	size_t seen;

	/* Nothing is counted yet, and the conversion starts in its initial state. */
	memset(&state, 0, sizeof(state));
	length = 0;
	seen = 0;

	/* Takes the characters one at a time until the string or the precision ends. */
	while (text[length] != '\0') {
		/* The precision is the most characters that are written. */
		if (precision >= 0 && seen >= (size_t)precision)
			break;

		/* The bytes this character takes, never reading past the terminator. */
		available = strnlen(text + length, MB_LEN_MAX);
		count = mbrtowc(NULL, text + length, available, &state);
		if (count == (size_t)-1) {
			errno = EILSEQ;
			return -1;
		}

		/* A string that ends in the middle of a character is not valid text. */
		if (count == (size_t)-2) {
			errno = EILSEQ;
			return -1;
		}

		/* A character is a byte or more, so the loop always advances. */
		if (count == 0)
			count = 1U;

		/* The character is taken. */
		length += count;
		seen++;
	}

	/* The measure of the characters that are written. */
	*text_length = length;
	*characters = seen;

	/* Succeeded: the string is measured. */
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

/* Counts a run of zeros, and writes it when there is an output. */
static void
sink_zeros(
	struct float_sink *sink,
	size_t count)
{
	/* Written on the second pass only; counted on both. */
	if (sink->output != NULL)
		emit_repeat(sink->output, '0', count);
	sink->length += count;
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
 * Returns the fraction digits of the %f that %g writes: P - 1 - X, for a
 * precision P of 1 or more and an exponent X below P.
 *
 * An X below 0 can push that past INT_MAX.  Stopping at INT_MAX changes no
 * result: %g strips the same zeros, and with the # flag the text is too long
 * for an int either way.
 */
static int
general_fraction(
	int precision,
	int exponent)
{
	/* The difference an int cannot hold. */
	if (exponent < 0 && precision - 1 > INT_MAX + exponent)
		return INT_MAX;

	/* Succeeded: the digits. */
	return precision - 1 - exponent;
}

/*
 * Returns how many digits of a decimal a rounding keeps: start and precision
 * together, but no more than the decimal holds, so that no precision overflows
 * the sum.  start is at most the number of digits.
 */
static int
decimal_keep(
	const struct float_decimal *decimal,
	int start,
	int precision)
{
	/* A precision that reaches the last digit drops nothing. */
	if (precision >= decimal->count - start)
		return decimal->count;

	/* Succeeded: the sum is below the number of digits. */
	return start + precision;
}

/*
 * Keeps the first digits of a decimal and rounds by the rest, in the
 * direction of the decimal (to nearest, ties go to even).  Growing past the
 * first digit adds a new first digit before the point.
 */
static void
round_decimal(
	struct float_decimal *decimal,
	int keep)
{
	int next;
	int sticky;
	int rest;
	int last_odd;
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

	/* What the dropped digits are worth, compared with one half of the last digit kept. */
	if (next == 0 && !sticky)
		rest = ZFP_REST_ZERO;
	else if (next < 5)
		rest = ZFP_REST_BELOW_HALF;
	else if (next == 5 && !sticky)
		rest = ZFP_REST_HALF;
	else
		rest = ZFP_REST_ABOVE_HALF;

	/* Whether the last digit kept is odd; with none kept it counts as a 0. */
	last_odd = 0;
	if (keep > 0)
		last_odd = decimal->digits[keep - 1] & 1;

	/* The direction decides whether the magnitude grows. */
	up = zfp_round_increment(decimal->round_mode, decimal->negative, rest, last_odd);

	/* The kept digits; a magnitude that does not grow is done. */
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
	int keep;
	int held;
	int shown;
	int index;

	/* The value rounded after the last fraction digit shown. */
	memcpy(&rounded, exact, sizeof(rounded));
	keep = decimal_keep(&rounded, rounded.integer_count, precision);
	round_decimal(&rounded, keep);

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

	/* The fraction digits the decimal holds; every one past them is 0. */
	held = rounded.count - rounded.integer_count;
	if (held > precision)
		held = precision;

	/* How many fraction digits: trailing zeros go for %g. */
	shown = precision;
	if (strip) {
		shown = held;
		while (shown > 0) {
			digit = decimal_character(&rounded, rounded.integer_count + shown - 1);
			if (digit != '0')
				break;
			shown--;
		}
	}

	/* Fewer may be shown than are held. */
	if (held > shown)
		held = shown;

	/* The point, then the fraction digits and the zeros after them. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');
	for (index = 0; index < held; index++) {
		digit = decimal_character(&rounded, rounded.integer_count + index);
		sink_character(sink, digit);
	}

	sink_zeros(sink, (size_t)(shown - held));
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
	int keep;
	int exponent;
	int held;
	int shown;
	int index;

	/* The value rounded after the last digit shown. */
	memcpy(&rounded, exact, sizeof(rounded));
	first = first_nonzero(&rounded);
	exponent = 0;
	if (first >= 0) {
		keep = decimal_keep(&rounded, first + 1, precision);
		round_decimal(&rounded, keep);
		first = first_nonzero(&rounded);
		exponent = rounded.integer_count - 1 - first;
	}

	/* The first digit; zero has only zeros. */
	digit = decimal_character(&rounded, first);
	if (first < 0)
		digit = '0';
	sink_character(sink, digit);

	/* The digits after the first that the decimal holds; every one past them is 0. */
	held = 0;
	if (first >= 0)
		held = rounded.count - first - 1;
	if (held > precision)
		held = precision;

	/* How many more digits: trailing zeros go for %g. */
	shown = precision;
	if (strip) {
		shown = held;
		while (shown > 0) {
			digit = decimal_character(&rounded, first + shown);
			if (digit != '0')
				break;
			shown--;
		}
	}

	/* Fewer may be shown than are held. */
	if (held > shown)
		held = shown;

	/* The point, the digits and the zeros after them. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');
	for (index = 1; index <= held; index++) {
		digit = decimal_character(&rounded, first + index);
		sink_character(sink, digit);
	}

	sink_zeros(sink, (size_t)(shown - held));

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
	int keep;
	int exponent;
	int strip;
	int fraction;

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
		keep = decimal_keep(&probe, first, precision);
		round_decimal(&probe, keep);
		first = first_nonzero(&probe);
		exponent = probe.integer_count - 1 - first;
	}

	/* Succeeded: the style the exponent chooses. */
	strip = 1;
	if (alternate)
		strip = 0;
	if (precision > exponent && exponent >= -4) {
		fraction = general_fraction(precision, exponent);
		format_fixed(sink, exact, fraction, alternate, strip);
	} else {
		format_exponential(sink, exact, precision - 1, upper, alternate, strip);
	}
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
	const char *grouping,
	int round_mode)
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

	/* The exact digits of a finite magnitude, rounded as the sign and the direction say. */
	exact.count = 0;
	exact.integer_count = 0;
	exact.negative = (unsigned int)(shape.bits >> 63);
	exact.round_mode = round_mode;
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

/*
 * Splits an encoding of a format into its parts.
 *
 * An encoding the processor refuses (ZFP_KIND_INVALID) is a not-a-number.  The
 * mantissa of a subnormal value is shifted back down, so that its bit 0 weighs
 * no less than 2^(emin - P + 1), the bound the big integers of a long double's
 * digits are sized for.  round_mode is ZFP_ROUND_NEAREST until the maker of
 * the parts sets the direction.
 */
static void
float_parts_from_bits(
	const struct zfp_format *format,
	struct zfp_bits bits,
	struct float_parts *parts)
{
	struct zfp_unpacked unpacked;
	int exponent;
	int lowest;

	/* Takes the encoding apart. */
	zfp_unpack(format, bits, &unpacked);

	/* The sign, and no mantissa until the value is known to have one. */
	parts->negative = (int)unpacked.sign;
	parts->kind = FLOAT_KIND_FINITE;
	parts->mantissa[0] = 0;
	parts->mantissa[1] = 0;
	parts->mantissa[2] = 0;
	parts->mantissa[3] = 0;
	parts->exponent = 0;
	parts->round_mode = ZFP_ROUND_NEAREST;

	/* Zero has no mantissa. */
	if (unpacked.kind == ZFP_KIND_ZERO) {
		parts->kind = FLOAT_KIND_ZERO;
		return;
	}

	/* Nor has infinity. */
	if (unpacked.kind == ZFP_KIND_INFINITE) {
		parts->kind = FLOAT_KIND_INFINITY;
		return;
	}

	/* A not-a-number, or an encoding the processor refuses. */
	if (unpacked.kind == ZFP_KIND_NAN || unpacked.kind == ZFP_KIND_INVALID) {
		parts->kind = FLOAT_KIND_NAN;
		return;
	}

	/* The weight of bit 0 of the significand. */
	exponent = unpacked.exponent - ((int)format->precision - 1);

	/* A subnormal value was shifted up to bit P - 1; shifting it back drops only zeros. */
	if (unpacked.kind == ZFP_KIND_SUBNORMAL) {
		lowest = format->min_exponent - ((int)format->precision - 1);
		(void)zfp_limbs_shift_right(unpacked.significand, ZFP_SIGNIFICAND_LIMBS, (unsigned int)(lowest - exponent));
		exponent = lowest;
	}

	/* The significand in words of 32 bits, the lowest first. */
	parts->mantissa[0] = (uint32_t)(unpacked.significand[0] & 0xffffffffU);
	parts->mantissa[1] = (uint32_t)(unpacked.significand[0] >> 32);
	parts->mantissa[2] = (uint32_t)(unpacked.significand[1] & 0xffffffffU);
	parts->mantissa[3] = (uint32_t)(unpacked.significand[1] >> 32);
	parts->exponent = exponent;
}

/*
 * Splits a double into its parts.
 *
 * The bits are read through a union, as emit_float reads them.
 */
static void
float_parts_from_double(
	double value,
	struct float_parts *parts)
{
	union double_shape shape;
	struct zfp_bits bits;

	/* The bits of a double are its binary64 encoding. */
	shape.value = value;
	bits.high = 0;
	bits.low = shape.bits;
	float_parts_from_bits(&zfp_binary64, bits, parts);
}

/*
 * Splits a long double into its parts, by the form of long double the
 * compiler has.
 *
 * The value is never converted or added: its bits are copied, because the
 * arithmetic of a binary128 value would call into the soft-float library.
 */
static void
float_parts_from_long_double(
	long double value,
	struct float_parts *parts)
{
#if LDBL_MANT_DIG == 53
	/* long double is double: the same bits, so the conversion keeps the value. */
	float_parts_from_double((double)value, parts);
#else
	struct zfp_bits bits;

	/* The encoding of the value, taken apart by its format. */
	bits = zfp_from_long_double(value);
	float_parts_from_bits(ZFP_LONG_DOUBLE, bits, parts);
#endif
}

/*
 * Shifts the mantissa of a finite value left until its top bit is bit 127.
 *
 * top receives the position of that top bit in the mantissa: the value is
 * 1.xxx times 2^(exponent + top).
 */
static void
float_hex_normalize(
	const struct float_parts *parts,
	struct float_hex *hex,
	int *top)
{
	int length;
	int shift;
	int bit;

	/* The mantissa as one 128-bit number. */
	hex->low = (uint64_t)parts->mantissa[0] | ((uint64_t)parts->mantissa[1] << 32);
	hex->high = (uint64_t)parts->mantissa[2] | ((uint64_t)parts->mantissa[3] << 32);

	/* The number of bits the mantissa has, from its highest set bit. */
	length = 128;
	while (length > 0) {
		bit = float_hex_bit(hex, length - 1);
		if (bit != 0)
			break;

		/* The bit is clear: the number is shorter. */
		length--;
	}

	/* The position of the top bit; a mantissa of zero has none. */
	*top = length - 1;

	/* A mantissa of zero is left as it is. */
	if (length == 0) {
		*top = 0;
		return;
	}

	/* Shifts by 128 - length: a whole word, part of a word, or not at all. */
	shift = 128 - length;
	if (shift >= 64) {
		hex->high = hex->low << (shift - 64);
		hex->low = 0;
	} else if (shift > 0) {
		hex->high = (hex->high << shift) | (hex->low >> (64 - shift));
		hex->low = hex->low << shift;
	}
}

/* Returns bit index (0 to 127) of the 128-bit number. */
static int
float_hex_bit(
	const struct float_hex *hex,
	int index)
{
	uint64_t bit;

	/* The bit of the high word or of the low word. */
	if (index >= 64)
		bit = (hex->high >> (index - 64)) & 1U;
	else
		bit = (hex->low >> index) & 1U;

	/* Succeeded: the bit, 0 or 1. */
	return (int)bit;
}

/* Returns 1 when any bit below index below is set, and 0 when they are all clear. */
static int
float_hex_sticky(
	const struct float_hex *hex,
	int below)
{
	uint64_t mask;

	/* No bits are below bit 0. */
	if (below <= 0)
		return 0;

	/* Below bit 64 only the low word's bits count. */
	if (below < 64) {
		mask = ((uint64_t)1 << below) - 1U;
		if ((hex->low & mask) != 0) {
			return 1;
		}

		/* Every bit of the low word below the index is clear. */
		return 0;
	}

	/* The whole low word, then the low bits of the high word. */
	if (hex->low != 0)
		return 1;

	/* The high word has no bit below index 64. */
	if (below == 64)
		return 0;

	/* The bits of the high word below the index. */
	mask = ((uint64_t)1 << (below - 64)) - 1U;
	if ((hex->high & mask) != 0)
		return 1;

	/* Succeeded: every bit below is clear. */
	return 0;
}

/*
 * Adds 2^index to the 128-bit number.  It returns 1 when the sum does not fit
 * in 128 bits (the number is then the sum modulo 2^128), and 0 otherwise.
 */
static int
float_hex_add(
	struct float_hex *hex,
	int index)
{
	uint64_t before;

	/* An addend in the high word cannot carry into anything else. */
	if (index >= 64) {
		before = hex->high;
		hex->high += (uint64_t)1 << (index - 64);
		if (hex->high < before) {
			return 1;
		}

		/* The sum fits in 128 bits. */
		return 0;
	}

	/* An addend in the low word may carry into the high word. */
	before = hex->low;
	hex->low += (uint64_t)1 << index;
	if (hex->low >= before)
		return 0;

	/* The low word wrapped: the carry goes into the high word. */
	before = hex->high;
	hex->high += 1U;
	if (hex->high < before)
		return 1;

	/* Succeeded: the carry was absorbed by the high word. */
	return 0;
}

/*
 * Returns the hexadecimal digit at a position after the point (1 for the
 * first): the four bits below the leading 1 at bit 127, in order.  A position
 * past the 31 that 128 bits hold is 0.
 */
static int
float_hex_digit(
	const struct float_hex *hex,
	int position)
{
	uint64_t group;
	int shift;

	/* Positions past the last group have only zeros. */
	if (position < 1 || position > 31)
		return 0;

	/* The group starts at bit 127 - 4 * position: in the high word, or across both words. */
	shift = 127 - 4 * position;
	if (shift >= 64)
		group = (hex->high >> (shift - 64)) & 0xfU;
	else
		group = ((hex->low >> shift) | (hex->high << (64 - shift))) & 0xfU;

	/* Succeeded: the digit. */
	return (int)group;
}

/*
 * Writes the exponent of %a: the letter p, the sign (always), and the decimal
 * digits, at least one.
 */
static void
sink_hex_exponent(
	struct float_sink *sink,
	int exponent,
	int upper)
{
	char reverse[12];
	unsigned int magnitude;
	int count;

	/* The letter, and the sign: a hexadecimal exponent always has one. */
	if (upper)
		sink_character(sink, 'P');
	else
		sink_character(sink, 'p');

	/* The sign, and the magnitude without it. */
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
	while (count > 0) {
		count--;
		sink_character(sink, reverse[count]);
	}
}

/*
 * Writes the hexadecimal form of a finite or zero value, without the 0x:
 * the first digit, the point, the digits after it, and the exponent of two.
 *
 * The first digit is 1 for every nonzero value, a subnormal one included, and
 * 0 for zero.  Without a precision the digits are exact and end at the last
 * one that is not zero.  With a precision they are rounded in the direction of
 * the parts (to nearest, ties go to even).
 */
static void
format_hex(
	struct float_sink *sink,
	const struct float_parts *parts,
	int precision,
	int upper,
	int alternate)
{
	struct float_hex hex;
	const char *letters;
	int top;
	int exponent;
	int shown;
	int held;
	int position;
	int half;
	int sticky;
	int rest;
	int last;
	int up;
	int carry;
	int digit;

	/* Zero is 0 with every bit clear; a finite value is shifted to the top. */
	hex.high = 0;
	hex.low = 0;
	top = 0;
	exponent = 0;
	if (parts->kind == FLOAT_KIND_FINITE) {
		float_hex_normalize(parts, &hex, &top);
		exponent = parts->exponent + top;
	}

	/* How many digits follow the point when there is no precision: up to the last that is not zero. */
	shown = 0;
	for (position = 1; position <= 31; position++) {
		digit = float_hex_digit(&hex, position);
		if (digit != 0)
			shown = position;
	}

	/* A precision below 31 rounds in the direction of the value. */
	if (precision >= 0) {
		shown = precision;
		if (precision < 31) {
			half = float_hex_bit(&hex, 126 - 4 * precision);
			sticky = float_hex_sticky(&hex, 126 - 4 * precision);

			/* What the dropped bits are worth, compared with one half of the last digit kept. */
			if (half != 0 && sticky != 0)
				rest = ZFP_REST_ABOVE_HALF;
			else if (half != 0)
				rest = ZFP_REST_HALF;
			else if (sticky != 0)
				rest = ZFP_REST_BELOW_HALF;
			else
				rest = ZFP_REST_ZERO;

			/* The digit kept last is odd; before the point it is the leading 1, which is odd. */
			last = 1;
			if (precision >= 1)
				last = float_hex_bit(&hex, 127 - 4 * precision);

			/* The direction decides whether the magnitude grows. */
			up = zfp_round_increment(parts->round_mode, (unsigned int)parts->negative, rest, last);
			if (up != 0) {
				carry = float_hex_add(&hex, 127 - 4 * precision);

				/* A carry out of the leading 1 makes 2, which is written as 1 with the exponent one higher. */
				if (carry != 0) {
					hex.high = (uint64_t)1 << 63;
					hex.low = 0;
					exponent++;
				}
			}
		}
	}

	/* The first digit. */
	if (parts->kind == FLOAT_KIND_FINITE)
		sink_character(sink, '1');
	else
		sink_character(sink, '0');

	/* The point, written for a digit after it or by the # flag. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');

	/* The digits after the point. */
	letters = "0123456789abcdef";
	if (upper)
		letters = "0123456789ABCDEF";

	/* The number has 31 digits after the point; every one past them is 0. */
	held = shown;
	if (held > 31)
		held = 31;

	/* Every digit up to the one the precision or the value ends at. */
	for (position = 1; position <= held; position++) {
		digit = float_hex_digit(&hex, position);
		sink_character(sink, letters[digit]);
	}

	sink_zeros(sink, (size_t)(shown - held));

	/* The exponent of two. */
	sink_hex_exponent(sink, exponent, upper);
}

/*
 * Divides a big integer of count words by a small number, in place.
 *
 * It returns the remainder.  The words are least significant first.
 */
static uint32_t
long_big_divide_small(
	uint32_t *words,
	int count,
	uint32_t divisor)
{
	uint64_t current;
	uint64_t remainder;
	int index;

	/* Each word with the remainder of the one above it as its high half. */
	remainder = 0;
	for (index = count - 1; index >= 0; index--) {
		current = (remainder << 32) | words[index];
		words[index] = (uint32_t)(current / divisor);
		remainder = current % divisor;
	}

	/* Succeeded: what is left after the division. */
	return (uint32_t)remainder;
}

/*
 * Multiplies a big integer of count words by a small number, in place.
 *
 * It returns the part that does not fit in count words, which is below the
 * multiplier.
 */
static uint32_t
long_big_multiply_small(
	uint32_t *words,
	int count,
	uint32_t multiplier)
{
	uint64_t current;
	uint64_t carry;
	int index;

	/* Each word times the multiplier, plus the carry of the word below. */
	carry = 0;
	for (index = 0; index < count; index++) {
		current = (uint64_t)words[index] * multiplier + carry;
		words[index] = (uint32_t)(current & 0xffffffffU);
		carry = current >> 32;
	}

	/* Succeeded: the carry out of the top word. */
	return (uint32_t)carry;
}

/* Returns the number of words of a big integer up to its highest word that is not zero. */
static int
long_big_trim(
	const uint32_t *words,
	int count)
{
	/* A zero word at the top is not counted. */
	while (count > 0 && words[count - 1] == 0)
		count--;

	/* Succeeded: the words that matter. */
	return count;
}

/* Returns how many decimal digits a chunk of up to nine digits has, at least one. */
static int
float_chunk_digits(
	uint32_t chunk)
{
	int count;

	/* One digit for each factor of ten the chunk reaches. */
	count = 1;
	while (chunk >= 10U) {
		chunk /= 10U;
		count++;
	}

	/* Succeeded: the number of digits. */
	return count;
}

/*
 * Sets up the digits of a finite nonzero value: the integer part as chunks of
 * nine decimal digits, and the fraction as a numerator over 2^scale.
 *
 * The mantissa is read one bit at a time.  A bit whose place value is at
 * least 1 goes into the integer part, which is built in work and then
 * divided down into chunks; a bit below 1 goes into the fraction.
 */
static void
float_digits_start(
	struct float_digits *digits,
	const struct float_parts *parts)
{
	uint32_t remainder;
	uint32_t lead;
	uint32_t swap;
	int bit_index;
	int place;
	int low;
	int high;
	int bit;

	/* Nothing is set yet. */
	memset(digits->work, 0, sizeof(digits->work));
	memset(digits->fraction, 0, sizeof(digits->fraction));
	digits->chunk_count = 0;
	digits->scale = 0;
	digits->negative = (unsigned int)parts->negative;
	digits->round_mode = parts->round_mode;
	if (parts->exponent < 0)
		digits->scale = -parts->exponent;

	/* Each set bit of the mantissa goes to the integer part or to the fraction. */
	for (bit_index = 0; bit_index < 128; bit_index++) {
		bit = (int)((parts->mantissa[bit_index / 32] >> (bit_index % 32)) & 1U);
		if (bit == 0)
			continue;

		/* The place value of the bit is 2^place. */
		place = bit_index + parts->exponent;
		if (place >= 0)
			digits->work[place / 32] |= (uint32_t)1 << (place % 32);
		else
			digits->fraction[bit_index / 32] |= (uint32_t)1 << (bit_index % 32);
	}

	/* The integer part, divided down by 10^9 into chunks, lowest first. */
	digits->work_count = long_big_trim(digits->work, FLOAT_LONG_WORDS);
	while (digits->work_count > 0) {
		remainder = long_big_divide_small(digits->work, digits->work_count, 1000000000U);
		digits->chunks[digits->chunk_count] = remainder;
		digits->chunk_count++;
		digits->work_count = long_big_trim(digits->work, digits->work_count);
	}

	/* The chunks, put in order with the most significant first. */
	low = 0;
	high = digits->chunk_count - 1;
	while (low < high) {
		swap = digits->chunks[low];
		digits->chunks[low] = digits->chunks[high];
		digits->chunks[high] = swap;
		low++;
		high--;
	}

	/* The digits before the point: those of the first chunk, and nine for each other. */
	digits->integer_count = 0;
	if (digits->chunk_count > 0) {
		lead = digits->chunks[0];
		digits->integer_count = float_chunk_digits(lead) + 9 * (digits->chunk_count - 1);
	}

	/* The fraction digits are made from the start. */
	float_digits_rewind(digits);
}

/* Goes back to the first digit: the fraction digits not yet made are all of the fraction. */
static void
float_digits_rewind(
	struct float_digits *digits)
{
	/* The next digit is the first, and the fraction is untouched. */
	digits->position = 0;
	memset(digits->work, 0, sizeof(digits->work));
	memcpy(digits->work, digits->fraction, sizeof(digits->fraction));
	digits->work_count = long_big_trim(digits->work, 4);
}

/*
 * Returns the integer digit at a position before the point, read straight
 * from the chunks: the first chunk has as many digits as it needs, and every
 * other chunk has nine.
 */
static int
float_digits_integer(
	const struct float_digits *digits,
	int position)
{
	uint32_t chunk;
	uint32_t power;
	int lead;
	int offset;
	int width;
	int shift;
	int digit;

	/* The chunk that holds the digit, and the digit's place from the left of it. */
	lead = float_chunk_digits(digits->chunks[0]);
	if (position < lead) {
		chunk = digits->chunks[0];
		offset = position;
		width = lead;
	} else {
		chunk = digits->chunks[1 + (position - lead) / 9];
		offset = (position - lead) % 9;
		width = 9;
	}

	/* The digit offset places from the left of a chunk that has width digits. */
	power = 1;
	for (shift = width - 1 - offset; shift > 0; shift--)
		power *= 10U;

	/* The digit is what is left of the chunk at that place. */
	digit = (int)((chunk / power) % 10U);

	/* Succeeded: the digit. */
	return digit;
}

/*
 * Tells whether every digit from the current position on is 0: the integer
 * digits are all read and the fraction is used up.
 */
static int
float_digits_spent(
	const struct float_digits *digits)
{
	/* An integer digit is still to come. */
	if (digits->position < digits->integer_count)
		return 0;

	/* Succeeded: whether nothing is left of the fraction. */
	return digits->work_count == 0;
}

/*
 * Makes the digit at the current position, from 0 to 9, and moves on.
 *
 * An integer digit is read from the chunks.  A fraction digit is made by
 * multiplying the rest of the fraction by ten: the part at or above 2^scale
 * is the digit, and the part below is what is left.  Once nothing is left
 * every digit is 0 and no arithmetic is done.
 */
static int
float_digits_next(
	struct float_digits *digits)
{
	uint32_t carry;
	uint64_t group;
	int index;
	int word;
	int shift;
	int digit;

	/* An integer digit, read straight from its chunk. */
	if (digits->position < digits->integer_count) {
		digit = float_digits_integer(digits, digits->position);
		digits->position++;
		return digit;
	}

	/* The fraction is used up: every digit after it is 0. */
	digits->position++;
	if (digits->work_count == 0)
		return 0;

	/* The rest of the fraction times ten; a carry out of the top word is one more word. */
	carry = long_big_multiply_small(digits->work, digits->work_count, 10U);
	if (carry != 0) {
		digits->work[digits->work_count] = carry;
		digits->work_count++;
	}

	/* The digit is the four bits from bit scale up, which may span two words. */
	word = digits->scale / 32;
	shift = digits->scale % 32;
	group = 0;
	if (word < digits->work_count)
		group = digits->work[word];

	/* The next word is part of the digit when the digit spans two words. */
	if (word + 1 < digits->work_count)
		group |= (uint64_t)digits->work[word + 1] << 32;

	/* The four bits from bit scale up. */
	digit = (int)((group >> shift) & 0xfU);

	/* The bits from scale up are the digit; they are taken out of the rest. */
	if (word < digits->work_count) {
		digits->work[word] &= ((uint32_t)1 << shift) - 1U;
		for (index = word + 1; index < digits->work_count; index++)
			digits->work[index] = 0;

		/* The words that remain are those up to the one that held the digit. */
		digits->work_count = word + 1;
		digits->work_count = long_big_trim(digits->work, digits->work_count);
	}

	/* Succeeded: the digit. */
	return digit;
}

/*
 * Tells what everything after the digits made so far is worth, compared with
 * one half of the last digit made: a ZFP_REST_ value.  It does not change the
 * digits.
 */
static int
float_digits_rest(
	const struct float_digits *digits)
{
	int digit;
	int later;
	int position;
	int word;
	int shift;
	int index;
	int rest_zero;

	/* The digits still to come are integer digits: the next one decides, but a 0 and a 5 need the rest. */
	if (digits->position < digits->integer_count) {
		digit = float_digits_integer(digits, digits->position);

		/* A digit above 5 is above a half whatever follows. */
		if (digit > 5)
			return ZFP_REST_ABOVE_HALF;

		/* A digit from 1 to 4 is below a half whatever follows. */
		if (digit > 0 && digit < 5)
			return ZFP_REST_BELOW_HALF;

		/* Whether every digit after it is 0, and the fraction too. */
		rest_zero = 1;
		for (position = digits->position + 1; position < digits->integer_count; position++) {
			later = float_digits_integer(digits, position);
			if (later != 0)
				rest_zero = 0;
		}

		/* A fraction that is not used up is not zero. */
		if (digits->work_count != 0)
			rest_zero = 0;

		/* A 5 is a tie only when nothing at all follows it. */
		if (digit == 5) {
			if (rest_zero)
				return ZFP_REST_HALF;
			return ZFP_REST_ABOVE_HALF;
		}

		/* A 0 with nothing after it drops nothing. */
		if (rest_zero)
			return ZFP_REST_ZERO;

		/* Something follows the 0: below a half. */
		return ZFP_REST_BELOW_HALF;
	}

	/* The rest is the fraction work / 2^scale; a used up fraction is nothing. */
	if (digits->scale == 0 || digits->work_count == 0)
		return ZFP_REST_ZERO;

	/* One half is bit scale - 1; a rest without that bit is below it. */
	word = (digits->scale - 1) / 32;
	shift = (digits->scale - 1) % 32;
	if (word >= digits->work_count)
		return ZFP_REST_BELOW_HALF;

	/* Without that bit the rest is below a half. */
	if (((digits->work[word] >> shift) & 1U) == 0)
		return ZFP_REST_BELOW_HALF;

	/* That bit is set: any other bit below it makes the rest more than a half. */
	if ((digits->work[word] & (((uint32_t)1 << shift) - 1U)) != 0)
		return ZFP_REST_ABOVE_HALF;

	/* Any lower word that is not zero makes the rest more than a half. */
	for (index = 0; index < word; index++) {
		if (digits->work[index] != 0)
			return ZFP_REST_ABOVE_HALF;
	}

	/* Succeeded: exactly one half. */
	return ZFP_REST_HALF;
}

/*
 * Returns the index of the first digit that is not zero, or -1 when there is
 * none.  The digits are rewound first.
 */
static int
float_digits_first(
	struct float_digits *digits)
{
	int digit;

	/* Reads digits until one is not zero, or until nothing but zeros can follow. */
	float_digits_rewind(digits);
	while (digits->position < digits->integer_count || digits->work_count != 0) {
		digit = float_digits_next(digits);
		if (digit != 0) {
			return digits->position - 1;
		}
	}

	/* Succeeded: no digit is not zero. */
	return -1;
}

/*
 * Finds how the first keep digits round, in the direction of the digits, and
 * what they are when written.
 *
 * The digits are rewound and read up to keep, and what follows decides the
 * rounding.  keep is 0 or more; the reading stops where only zeros are left,
 * which round nothing.
 */
static void
float_digits_plan(
	struct float_digits *digits,
	int keep,
	struct float_round *round)
{
	int index;
	int digit;
	int last;
	int rest;
	int spent;

	/* Reads the kept digits, noting the last that is not 9 and the last that is not 0. */
	float_digits_rewind(digits);
	round->last_non_nine = -1;
	round->last_nonzero = -1;
	last = 0;
	for (index = 0; index < keep; index++) {
		/* Past the last digit of the value there is nothing to note or to drop. */
		spent = float_digits_spent(digits);
		if (spent)
			break;

		digit = float_digits_next(digits);
		if (digit != 9)
			round->last_non_nine = index;

		/* The last digit that is not zero: the zeros after it are the ones %g drops. */
		if (digit != 0)
			round->last_nonzero = index;

		/* The last digit read decides a tie. */
		last = digit;
	}

	/* The rest after them, and whether the direction makes the magnitude grow. */
	rest = float_digits_rest(digits);
	round->up = zfp_round_increment(digits->round_mode, digits->negative, rest, last % 2);
}

/*
 * Returns the digit at an index once rounded: the digit itself, or, for a
 * rounding up, one more at the last digit that is not 9 and 0 after it.
 */
static int
float_round_digit(
	const struct float_round *round,
	int index,
	int digit)
{
	/* Without a rounding up, or before the digit that grows, nothing changes. */
	if (!round->up || index < round->last_non_nine)
		return digit;

	/* The digit that grows by one. */
	if (index == round->last_non_nine)
		return digit + 1;

	/* Succeeded: every digit after it was a 9 and is now 0. */
	return 0;
}

/*
 * Returns how many digits a rounding keeps: start (0 or more) and precision
 * together, stopped at INT_MAX, which is far past the last digit of any value.
 */
static int
float_digits_keep(
	int start,
	int precision)
{
	/* The sum an int cannot hold. */
	if (precision > INT_MAX - start)
		return INT_MAX;

	/* Succeeded: the sum. */
	return start + precision;
}

/*
 * Writes a number as the one digit it starts with, the point, and zeros, then
 * the exponent for %e, as zero is written in %f, %e and %g.
 *
 * Zero has no digits to read, so no digit generator is used.  %g writes the
 * point and the zeros only for the # flag.
 */
static void
format_long_zero(
	struct float_sink *sink,
	char conversion,
	int precision,
	int upper,
	int alternate)
{
	int zeros;

	/* %f and %e write precision zeros; %g writes one fewer than the precision, with #. */
	zeros = precision;
	if (conversion == 'g') {
		zeros = precision - 1;
		if (!alternate)
			zeros = 0;
	}

	/* The first digit, the point, and the zeros after it. */
	sink_character(sink, '0');
	if (zeros > 0 || alternate)
		sink_character(sink, '.');

	/* The zeros after the point, counted at once however many they are. */
	sink_zeros(sink, (size_t)zeros);

	/* %e ends with the exponent. */
	if (conversion == 'e')
		sink_exponent(sink, 0, upper);
}

/*
 * Writes %f of the digits: every integer digit and precision fraction digits.
 * strip drops the trailing zeros of the fraction (for %g).
 */
static void
format_long_fixed(
	struct float_sink *sink,
	struct float_digits *digits,
	int precision,
	int alternate,
	int strip)
{
	struct float_round round;
	int integer_total;
	int shown;
	int last;
	int carry;
	int grouped;
	int position;
	int digit;
	int keep;
	int spent;

	/* Rounds after the last fraction digit; all nines round up into a new first digit. */
	keep = float_digits_keep(digits->integer_count, precision);
	float_digits_plan(digits, keep, &round);
	carry = 0;
	if (round.up && round.last_non_nine < 0)
		carry = 1;

	/* The integer digits, one more when the rounding carries. */
	integer_total = digits->integer_count;
	if (carry)
		integer_total++;

	/* How many fraction digits: trailing zeros go for %g. */
	shown = precision;
	if (strip) {
		shown = 0;
		if (!carry) {
			last = round.last_nonzero;
			if (round.up)
				last = round.last_non_nine;

			/* The fraction digits that are not zeros: from the integer part's end to the last nonzero digit. */
			shown = last - digits->integer_count + 1;
			if (shown < 0)
				shown = 0;

			/* No more than the precision. */
			if (shown > precision)
				shown = precision;
		}
	}

	/* The integer part; 0 when the value is below 1. */
	float_digits_rewind(digits);
	if (integer_total == 0)
		sink_character(sink, '0');

	/* The integer digits, with separators for the ' flag. */
	for (position = 0; position < integer_total; position++) {
		/* The ' flag puts a separator before a digit that starts a group. */
		if (position > 0 && sink->separator != NULL) {
			grouped = format_group_before(sink->grouping, (size_t)(integer_total - position));
			if (grouped)
				sink_separator(sink);
		}

		/* A carry makes a 1 and zeros; otherwise the next digit, rounded. */
		if (carry) {
			digit = 0;
			if (position == 0)
				digit = 1;
		} else {
			digit = float_digits_next(digits);
			digit = float_round_digit(&round, position, digit);
		}

		/* The digit, as a character. */
		sink_character(sink, (char)('0' + digit));
	}

	/* The point, then the fraction digits. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');

	/* The fraction digits, as many as shown. */
	for (position = 0; position < shown; position++) {
		digit = 0;
		if (!carry) {
			/* A value used up has only zeros left, which are counted at once below. */
			spent = float_digits_spent(digits);
			if (spent)
				break;

			digit = float_digits_next(digits);
			digit = float_round_digit(&round, integer_total + position, digit);
		}

		/* The digit, as a character. */
		sink_character(sink, (char)('0' + digit));
	}

	sink_zeros(sink, (size_t)(shown - position));
}

/*
 * Finds where the first digit of the rounded value is: the index of the
 * first nonzero digit, or the one before it when rounding makes a new first
 * digit.  -1 means a new digit before the integer part.
 */
static int
float_round_first(
	const struct float_round *round,
	int first)
{
	/* An all-nine rounding up carries into a digit before the first. */
	if (round->up && round->last_non_nine < first)
		return round->last_non_nine;

	/* Succeeded: the first nonzero digit stays first. */
	return first;
}

/*
 * Writes %e of the digits: the first digit, the point, precision more digits,
 * and the exponent.  strip drops the trailing zeros (%g).
 */
static void
format_long_exponential(
	struct float_sink *sink,
	struct float_digits *digits,
	int precision,
	int upper,
	int alternate,
	int strip)
{
	struct float_round round;
	int first;
	int low;
	int exponent;
	int shown;
	int last;
	int position;
	int digit;
	int keep;
	int spent;

	/* Rounds after the last digit shown, which is precision places after the first. */
	first = float_digits_first(digits);
	keep = float_digits_keep(first + 1, precision);
	float_digits_plan(digits, keep, &round);
	low = float_round_first(&round, first);
	exponent = digits->integer_count - 1 - low;

	/* How many digits follow the first: trailing zeros go for %g. */
	shown = precision;
	if (strip) {
		shown = 0;
		if (low >= first) {
			last = round.last_nonzero;
			if (round.up)
				last = round.last_non_nine;

			/* The digits after the first that are not zeros. */
			shown = last - low;
			if (shown < 0)
				shown = 0;

			/* No more than the precision. */
			if (shown > precision)
				shown = precision;
		}
	}

	/* Skips the zeros before the first digit; a new first digit has none to skip. */
	float_digits_rewind(digits);
	if (low >= first) {
		for (position = 0; position < first; position++)
			digit = float_digits_next(digits);
	}

	/* The first digit: a new one is 1. */
	digit = 1;
	if (low >= first) {
		digit = float_digits_next(digits);
		digit = float_round_digit(&round, first, digit);
	}

	/* The first digit, as a character. */
	sink_character(sink, (char)('0' + digit));

	/* The point, then the digits after the first. */
	if (shown > 0 || alternate)
		sink_character(sink, '.');

	/* The digits after the first, as many as shown. */
	for (position = 0; position < shown; position++) {
		digit = 0;
		if (low >= first) {
			/* A value used up has only zeros left, which are counted at once below. */
			spent = float_digits_spent(digits);
			if (spent)
				break;

			digit = float_digits_next(digits);
			digit = float_round_digit(&round, first + 1 + position, digit);
		}

		/* The digit, as a character. */
		sink_character(sink, (char)('0' + digit));
	}

	sink_zeros(sink, (size_t)(shown - position));

	/* The exponent. */
	sink_exponent(sink, exponent, upper);
}

/*
 * Writes %g of the digits: with precision P (0 is 1) and the exponent X that
 * %e would write, %f with precision P - 1 - X when P > X >= -4, and %e with
 * precision P - 1 otherwise; trailing zeros go unless # is given.
 */
static void
format_long_general(
	struct float_sink *sink,
	struct float_digits *digits,
	int precision,
	int upper,
	int alternate)
{
	struct float_round round;
	int first;
	int low;
	int exponent;
	int strip;
	int keep;
	int fraction;

	/* The exponent %e would write with this precision. */
	first = float_digits_first(digits);
	keep = float_digits_keep(first, precision);
	float_digits_plan(digits, keep, &round);
	low = float_round_first(&round, first);
	exponent = digits->integer_count - 1 - low;

	/* Succeeded: the style the exponent chooses. */
	strip = 1;
	if (alternate)
		strip = 0;

	/* The exponent chooses the style. */
	if (precision > exponent && exponent >= -4) {
		fraction = general_fraction(precision, exponent);
		format_long_fixed(sink, digits, fraction, alternate, strip);
	} else {
		format_long_exponential(sink, digits, precision - 1, upper, alternate, strip);
	}
}

/*
 * Writes %f, %e or %g of a finite or zero value of any size, exactly.
 *
 * The digits of the value are made one at a time, so a long double of any form
 * fits in a few kilobytes of stack.
 */
static void
format_long_decimal(
	struct float_sink *sink,
	const struct float_parts *parts,
	char conversion,
	int precision,
	int alternate)
{
	struct float_digits digits;
	char kind;
	int upper;

	/* The conversion in lower case, and whether it was written in upper case. */
	upper = 0;
	kind = conversion;
	if (conversion == 'F' || conversion == 'E' || conversion == 'G') {
		upper = 1;
		kind = (char)(conversion - 'A' + 'a');
	}

	/* The default precision is 6 for %f and %e and for %g, and 0 is 1 for %g. */
	if (precision < 0)
		precision = 6;

	/* %g with precision 0 is %g with precision 1. */
	if (kind == 'g' && precision == 0)
		precision = 1;

	/* Zero has no digits to make. */
	if (parts->kind == FLOAT_KIND_ZERO) {
		format_long_zero(sink, kind, precision, upper, alternate);
		return;
	}

	/* The digits of a finite value, then the conversion. */
	float_digits_start(&digits, parts);
	if (kind == 'g')
		format_long_general(sink, &digits, precision, upper, alternate);
	else if (kind == 'e')
		format_long_exponential(sink, &digits, precision, upper, alternate, 0);
	else
		format_long_fixed(sink, &digits, precision, alternate, 0);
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

	/* Without separators the zeros of the precision are one run, however long. */
	index = 0;
	if (separator == NULL) {
		emit_repeat(output, '0', precision_zeroes);
		index = precision_zeroes;
	}

	/* The rest of the run of zeros and digits, a separator before each group. */
	for (;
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
	LENGTH_SIZE,
	LENGTH_LONG_DOUBLE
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
	FORMAT_TYPE_DOUBLE,
	FORMAT_TYPE_LONG_DOUBLE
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
	long double as_long_double;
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
static void format_take(struct format_arguments *arguments, enum format_type type, unsigned position, union format_argument *value);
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
#ifndef KERN_NO_PRINTF_FLOAT
static void format_parts_body(struct float_sink *sink, const struct float_parts *parts, const struct format_spec *spec, const char *special);
static void emit_parts(struct format_output *output, const struct float_parts *parts, const struct format_spec *spec, const char *separator, const char *grouping);
static void format_convert_float(struct format_output *output, const struct format_spec *spec, const union format_argument *argument, const char *separator, const char *grouping);
#endif
static int format_convert(struct format_output *output, struct format_spec *spec, struct format_arguments *arguments);
static int format_core(char *buffer, size_t size, const char *format, va_list arguments, int count_characters, size_t *characters);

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
	} else if (*format == 'L') {
		format++;
		spec->length = LENGTH_LONG_DOUBLE;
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

	/*
	 * hh and h take an int; z and t take a type of the size of ptrdiff_t.  C
	 * does not define L on an integer conversion; it is read as ll, as glibc
	 * and the BSD libraries read it.
	 */
	if (length == LENGTH_LONG) {
		type = FORMAT_TYPE_LONG;
	} else if (length == LENGTH_LONG_LONG || length == LENGTH_LONG_DOUBLE) {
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

	/* hh and h take an unsigned int; z and t are read as size_t; L is read as ll. */
	if (length == LENGTH_LONG) {
		type = FORMAT_TYPE_ULONG;
	} else if (length == LENGTH_LONG_LONG || length == LENGTH_LONG_DOUBLE) {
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
	case 'a':
	case 'A':
	case 'f':
	case 'F':
	case 'e':
	case 'E':
	case 'g':
	case 'G':
		/* A floating conversion takes a long double after L, and a double otherwise. */
		type = FORMAT_TYPE_DOUBLE;
		if (spec->length == LENGTH_LONG_DOUBLE) {
			type = FORMAT_TYPE_LONG_DOUBLE;
		}

		/* The type is chosen. */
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
static void
format_take(
	struct format_arguments *arguments,
	enum format_type type,
	unsigned position,
	union format_argument *value)
{
	/* A value of zero for anything the scan did not store. */
	memset(value, 0, sizeof(*value));

	/* A numbered argument was read by the scan of the format. */
	if (position != 0) {
		if (position <= NL_ARGMAX) {
			*value = arguments->numbered[position];
		}

		/* The stored argument, or zero for a number the scan never stored. */
		return;
	}

	/* The next argument of the call, by its type. */
	switch (type) {
	case FORMAT_TYPE_INT:
		value->as_int = va_arg(*arguments->list, int);
		break;
	case FORMAT_TYPE_UINT:
		value->as_uint = va_arg(*arguments->list, unsigned int);
		break;
	case FORMAT_TYPE_LONG:
		value->as_long = va_arg(*arguments->list, long);
		break;
	case FORMAT_TYPE_ULONG:
		value->as_ulong = va_arg(*arguments->list, unsigned long);
		break;
	case FORMAT_TYPE_LONG_LONG:
		value->as_long_long = va_arg(*arguments->list, long long);
		break;
	case FORMAT_TYPE_ULONG_LONG:
		value->as_ulong_long = va_arg(*arguments->list, unsigned long long);
		break;
	case FORMAT_TYPE_INTMAX:
		value->as_intmax = va_arg(*arguments->list, intmax_t);
		break;
	case FORMAT_TYPE_UINTMAX:
		value->as_uintmax = va_arg(*arguments->list, uintmax_t);
		break;
	case FORMAT_TYPE_SIZE:
		value->as_size = va_arg(*arguments->list, size_t);
		break;
	case FORMAT_TYPE_PTRDIFF:
		value->as_ptrdiff = va_arg(*arguments->list, ptrdiff_t);
		break;
	case FORMAT_TYPE_WINT:
		value->as_wint = va_arg(*arguments->list, wint_t);
		break;
	case FORMAT_TYPE_POINTER:
		value->as_pointer = va_arg(*arguments->list, void *);
		break;
	case FORMAT_TYPE_DOUBLE:
		value->as_double = va_arg(*arguments->list, double);
		break;
	case FORMAT_TYPE_LONG_DOUBLE:
		value->as_long_double = va_arg(*arguments->list, long double);
		break;
	case FORMAT_TYPE_NONE:
		break;
	}

	/* Succeeded: the argument is stored. */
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
		format_take(&arguments, census.types[number], 0, &numbered[number]);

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
	} else if (spec->length == LENGTH_LONG_LONG || spec->length == LENGTH_LONG_DOUBLE) {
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
	} else if (spec->length == LENGTH_LONG_LONG || spec->length == LENGTH_LONG_DOUBLE) {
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
 * long, long long (L too), intmax_t, or, for z and t, the signed type of size_t, which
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
	case LENGTH_LONG_DOUBLE:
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
		format_take(arguments, FORMAT_TYPE_INT, spec->width_position, &argument);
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
		format_take(arguments, FORMAT_TYPE_INT, spec->precision_position, &argument);
		value = argument.as_int;
		spec->precision = value;
		if (value < 0)
			spec->precision = -1;
	}
}

/*
 * Writes %s or %ls.  It returns -1 when a wide string cannot be converted
 * to bytes (or, for the wide-character printf, when a multibyte string is not
 * valid), and 0 otherwise.
 *
 * The precision and the width of the narrow printf count bytes.  In the
 * wide-character printf they count characters.
 */
static int
format_convert_string(
	struct format_output *output,
	const struct format_spec *spec,
	const union format_argument *argument)
{
	const wchar_t *wide_text;
	const char *text;
	size_t characters;
	size_t text_length;
	int status;

	/* A wide string is written in its multibyte form. */
	if (spec->length == LENGTH_LONG) {
		wide_text = argument->as_pointer;
		if (wide_text == NULL)
			wide_text = format_null_wide;

		/* How many bytes and characters of it the precision lets through. */
		if (output->count_characters) {
			status = format_wide_text_characters(wide_text, spec->precision, &text_length, &characters);
			if (status != 0)
				return -1;
		} else {
			text_length = wide_text_length(wide_text, spec->precision);
			if (text_length == (size_t)-1)
				return -1;

			/* The narrow printf counts bytes. */
			characters = text_length;
		}

		/* The padding, the text, and the padding of the - flag. */
		format_pad_before(output, spec, characters);
		status = emit_wide_text(output, wide_text, text_length);
		if (status != 0)
			return -1;

		/* The padding of the - flag. */
		format_pad_after(output, spec, characters);

		/* Succeeded: the wide string is written. */
		return 0;
	}

	/* A null pointer reads as the text "(null)". */
	text = argument->as_pointer;
	if (text == NULL)
		text = "(null)";

	/* How many bytes and characters of it the precision lets through. */
	if (output->count_characters) {
		status = format_multibyte_text_characters(text, spec->precision, &text_length, &characters);
		if (status != 0)
			return -1;
	} else {
		text_length = strlen(text);
		if (spec->precision >= 0)
			text_length = strnlen(text, (size_t)spec->precision);

		/* The narrow printf counts bytes. */
		characters = text_length;
	}

	/* The padding, the text, and the padding of the - flag. */
	format_pad_before(output, spec, characters);
	emit_bytes(output, text, text_length);
	format_pad_after(output, spec, characters);

	/* Succeeded: the string is written. */
	return 0;
}

/*
 * Writes %c or %lc.  It returns -1 when a wide character cannot be
 * converted to bytes (or, for the wide-character printf, when the byte is
 * not a character of the locale), and 0 otherwise.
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
	wint_t converted;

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

	/* The wide-character printf converts the byte as btowc does, or fails. */
	if (output->count_characters) {
		converted = btowc((unsigned char)argument->as_int);
		if (converted == WEOF) {
			errno = EILSEQ;
			return -1;
		}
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

#ifndef KERN_NO_PRINTF_FLOAT
/*
 * Writes the part of a floating conversion after the sign and the 0x:
 * the digits, or the text of infinity or not-a-number when special is given.
 */
static void
format_parts_body(
	struct float_sink *sink,
	const struct float_parts *parts,
	const struct format_spec *spec,
	const char *special)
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

	/* The hexadecimal conversions. */
	upper = 0;
	if (spec->conversion == 'A' || spec->conversion == 'E' ||
	    spec->conversion == 'F' || spec->conversion == 'G')
		upper = 1;
	if (spec->conversion == 'a' || spec->conversion == 'A') {
		format_hex(sink, parts, spec->precision, upper, spec->alternate);
		return;
	}

	/* The decimal conversions: %e, %f and %g, from the digits of the value. */
	format_long_decimal(sink, parts, spec->conversion, spec->precision, spec->alternate);
}

/*
 * Writes a value given as parts by %a, %e, %f or %g with its flags, width and
 * precision.  The conversion is measured first, so that it can be padded to
 * the width.
 */
static void
emit_parts(
	struct format_output *output,
	const struct float_parts *parts,
	const struct format_spec *spec,
	const char *separator,
	const char *grouping)
{
	struct float_sink sink;
	const char *special;
	size_t total;
	size_t prefix_length;
	char sign;
	char conversion;
	int upper;
	int hexadecimal;
	int zero;

	/* The sign, which a not-a-number has too. */
	sign = '\0';
	if (parts->negative)
		sign = '-';
	else if (spec->plus)
		sign = '+';
	else if (spec->space)
		sign = ' ';

	/* The upper-case conversions write upper-case letters. */
	conversion = spec->conversion;
	upper = 0;
	if (conversion == 'A' || conversion == 'E' || conversion == 'F' || conversion == 'G') {
		upper = 1;
	}

	/* Only %a and %A write 0x before the digits. */
	hexadecimal = 0;
	if (conversion == 'a' || conversion == 'A') {
		hexadecimal = 1;
	}

	/* Infinity and not-a-number, which are never padded with zeros. */
	zero = spec->zero;
	special = NULL;
	if (parts->kind == FLOAT_KIND_NAN) {
		special = "nan";
		if (upper) {
			special = "NAN";
		}

		/* The 0 flag does not apply. */
		zero = 0;
	} else if (parts->kind == FLOAT_KIND_INFINITY) {
		special = "inf";
		if (upper) {
			special = "INF";
		}

		/* The 0 flag does not apply. */
		zero = 0;
	}

	/* What goes before the digits: the sign, and 0x for a hexadecimal number. */
	prefix_length = 0;
	if (sign != '\0')
		prefix_length++;

	/* The 0x or 0X is two characters. */
	if (hexadecimal && special == NULL)
		prefix_length += 2U;

	/* The length, measured without writing. */
	sink.output = NULL;
	sink.length = 0;
	sink.separator = separator;
	sink.grouping = grouping;
	format_parts_body(&sink, parts, spec, special);
	total = sink.length + prefix_length;

	/* The spaces before, unless the - flag or the 0 flag takes their place. */
	if (!spec->left && !zero && spec->width > 0 && (size_t)spec->width > total)
		emit_repeat(output, ' ', (size_t)spec->width - total);

	/* The sign. */
	if (sign != '\0')
		emit_character(output, sign);

	/* The 0x or 0X of a hexadecimal number, before the zeros of the 0 flag. */
	if (hexadecimal && special == NULL) {
		emit_character(output, '0');
		if (upper)
			emit_character(output, 'X');
		else
			emit_character(output, 'x');
	}

	/* The zeros of the 0 flag, between the sign and the digits. */
	if (!spec->left && zero && spec->width > 0 && (size_t)spec->width > total)
		emit_repeat(output, '0', (size_t)spec->width - total);

	/* The digits, written this time. */
	sink.output = output;
	format_parts_body(&sink, parts, spec, special);

	/* The spaces after, for the - flag. */
	if (spec->left && spec->width > 0 && (size_t)spec->width > total)
		emit_repeat(output, ' ', (size_t)spec->width - total);
}

/*
 * Writes %a, %e, %f or %g of a double or a long double argument.
 *
 * A double keeps its own %e, %f and %g path; %a, and every conversion of a
 * long double, go through the parts of the value.
 */
static void
format_convert_float(
	struct format_output *output,
	const struct format_spec *spec,
	const union format_argument *argument,
	const char *separator,
	const char *grouping)
{
	struct float_parts parts;
	char conversion;
	int round_mode;

	/* Reads the rounding direction of the environment, once for the whole conversion. */
	round_mode = zfp_current_round();

	/* A double's %e, %f and %g are written by their own conversion. */
	conversion = spec->conversion;
	if (spec->length != LENGTH_LONG_DOUBLE && conversion != 'a' && conversion != 'A') {
		emit_float(output, argument->as_double, conversion, spec->alternate,
			   spec->left, spec->plus, spec->space, spec->zero,
			   spec->width, spec->precision, separator, grouping, round_mode);
		return;
	}

	/* The parts of the value, from the bits of the argument. */
	if (spec->length == LENGTH_LONG_DOUBLE)
		float_parts_from_long_double(argument->as_long_double, &parts);
	else
		float_parts_from_double(argument->as_double, &parts);

	/* The value rounds in the direction read above. */
	parts.round_mode = round_mode;

	/* The conversion, with its flags, width and precision. */
	emit_parts(output, &parts, spec, separator, grouping);
}
#endif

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
	format_take(arguments, format_type_of(spec), spec->position, &argument);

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
		   conversion == 'E' || conversion == 'g' || conversion == 'G' ||
		   conversion == 'a' || conversion == 'A') {
#ifdef KERN_NO_PRINTF_FLOAT
		emit_bytes(output, "[float]", 7U);
#else
		format_convert_float(output, spec, &argument, separator, grouping);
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
 * It is the one printf core.  It returns the length of the whole output, or
 * -1 with errno set (EINVAL, EILSEQ, or EOVERFLOW for a length above
 * INT_MAX).
 *
 * count_characters picks what %n counts: bytes for the narrow functions, or
 * characters for the wide-character ones.  It also picks what the width and
 * the precision of %s, %ls and %c count: bytes, or characters.  When it is
 * set and characters is not NULL, the number of characters of the whole
 * output is stored there.
 *
 * The other conversions write ASCII, so for them a byte is a character.  The
 * one exception is a locale whose thousands separator or decimal point is
 * several bytes long: the width of a number counts those bytes.  No locale
 * of this library has such a symbol.
 */
static int
format_core(char *buffer, size_t size, const char *format, va_list arguments,
	    int count_characters, size_t *characters)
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
	if (output.size > FORMAT_LENGTH_LIMIT)
		output.size = FORMAT_LENGTH_LIMIT;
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

	/* The characters of the whole output, for the caller that asks. */
	if (characters != NULL)
		*characters = output.characters;

	/* A length an int cannot hold cannot be returned: POSIX gives EOVERFLOW. */
	if (output.length > (size_t)INT_MAX) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Succeeded: the length the whole output has, whatever fit. */
	return (int)output.length;
}

int
vsnprintf(char *buffer, size_t size, const char *format, va_list arguments)
{
	/* POSIX: a size that no int can count fails, and nothing is written. */
	if (size > (size_t)INT_MAX) {
		errno = EOVERFLOW;
		return -1;
	}

	return format_core(buffer, size, format, arguments, 0, NULL);
}

int
__libc_vsnprintf_unchecked(char *buffer, size_t size, const char *format,
			   va_list arguments)
{
	return format_core(buffer, size, format, arguments, 0, NULL);
}

int
__libc_vsnprintf_wide_characters(char *buffer, size_t size, const char *format,
				 va_list arguments, size_t *characters)
{
	return format_core(buffer, size, format, arguments, 1, characters);
}

int
__libc_vsnprintf_wide(char *buffer, size_t size, const char *format,
		      va_list arguments)
{
	return __libc_vsnprintf_wide_characters(buffer, size, format, arguments, NULL);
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
