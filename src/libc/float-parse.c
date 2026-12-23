/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating-point string conversion.
 *
 * A text is turned into an exact value (wide + d) * 2^scale, which
 * zfp_round_pack rounds once into the format and the direction asked for.  A
 * hexadecimal number gives its bits directly.  A decimal number is the
 * quotient of two integers of the workspace, of which a long division takes
 * enough bits for one correct rounding and notes whether anything is left.
 * Everything is integer arithmetic.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "src/libc/float-parse.h"

/* The largest magnitude of an exponent: a larger one is taken as this. */
#define FLOAT_PARSE_EXPONENT_LIMIT ((int64_t)1 << 59)

/* 10^9: the digits of a dividend go into it nine at a time. */
#define FLOAT_PARSE_CHUNK_SCALE 1000000000U

/* The largest power of 5 that fits in one limb, 5^13, and its exponent. */
#define FLOAT_PARSE_FIVE_STEP 13
#define FLOAT_PARSE_FIVE_SCALE 1220703125U

/*
 * The longest integers and the longest quotient that the division on 64-bit
 * words takes: one bit is left free for the doubling of what is left, and the
 * quotient has to fit in one word.
 */
#define FLOAT_PARSE_WORD_LENGTH 63
#define FLOAT_PARSE_WORD_STEPS 64U

/*
 * The limits of the decimal numbers of one precision.
 *
 * Every instance is a constant of this file.
 */
struct float_parse_limits {
	/* How many digits are kept, from the first one that is not 0. */
	size_t digits;

	/* A first digit of at least this weight of ten is above the range. */
	int64_t too_large;

	/* A first digit of at most this weight of ten is below the range. */
	int64_t too_small;
};

/*
 * One unsigned integer of the workspace, least significant limb first.
 *
 * The limbs up to used are valid and the highest of them is not 0; the value
 * 0 has used 0.  An instance is only a view: the limbs are the caller's.
 */
struct float_parse_integer {
	uint32_t *limb;

	/* How many limbs hold the value. */
	size_t used;

	/* How many limbs the workspace gives this integer. */
	size_t capacity;
};

/* The exact value of a number on its way to zfp_round_pack. */
struct float_parse_value {
	struct zfp_wide wide;

	/* The value is (wide + d) * 2^scale. */
	int64_t scale;

	/* Nonzero when d is not 0. */
	int sticky;
};

/*
 * The limits of the four precisions: the digits, and the two weights of ten.
 *
 * The digit counts are above the longest exact midpoint of two neighbors and
 * the longest exact threshold of tininess (113 and 114 digits for binary32,
 * 768 and 769 for binary64, 11515 and 11516 for x87, 11564 and 11565 for
 * binary128), so the digits dropped after them cannot move a value across one
 * of these.  The weights are past the largest finite value and below half of
 * the smallest subnormal one.
 *
 * They are never written.
 */
static const struct float_parse_limits float_parse_binary32_limits = { 120U, 39, -47 };
static const struct float_parse_limits float_parse_binary64_limits = { 770U, 309, -325 };
static const struct float_parse_limits float_parse_x87_limits = { 11520U, 4933, -4952 };
static const struct float_parse_limits float_parse_binary128_limits = { 11570U, 4933, -4967 };

static const char *float_parse_word(const struct zfp_format *format, const char *cursor, unsigned int sign, struct zfp_bits *bits);
static int float_parse_matches(const char *text, const char *word);
static int float_parse_hex_digit(char character);
static int float_parse_has_hexadecimal(const char *cursor);
static const char *float_parse_exponent(const char *cursor, int64_t *exponent);
static const char *float_parse_hexadecimal(const struct zfp_format *format, const char *cursor, struct float_parse_value *value);
static const char *float_parse_decimal(const struct zfp_format *format, const char *cursor, struct float_parse_value *value, uint32_t *workspace, size_t limbs);
static const struct float_parse_limits *float_parse_limits_of(const struct zfp_format *format);
static void float_parse_quotient(const struct zfp_format *format, const char *first, size_t count, int64_t exponent, struct float_parse_value *value, uint32_t *workspace, size_t limbs);
static void float_parse_divide_words(const struct float_parse_integer *numerator, const struct float_parse_integer *denominator, unsigned int steps, struct float_parse_value *value);
static void float_parse_divide_limbs(struct float_parse_integer *numerator, const struct float_parse_integer *denominator, unsigned int steps, struct float_parse_value *value);
static void float_parse_multiply_add(struct float_parse_integer *number, uint32_t factor, uint32_t addend);
static void float_parse_multiply_five(struct float_parse_integer *number, int64_t power);
static int64_t float_parse_bit_length(const struct float_parse_integer *number);
static void float_parse_shift_left(struct float_parse_integer *number, size_t distance);
static void float_parse_trim(struct float_parse_integer *number);
static int float_parse_compare(const struct float_parse_integer *left, const struct float_parse_integer *right);
static void float_parse_subtract(struct float_parse_integer *left, const struct float_parse_integer *right);

/*
 * Converts the initial part of a text to a value of a format.
 */
struct zfp_bits
float_parse_text(
	const struct zfp_format *format,
	int mode,
	const char *text,
	char **end,
	uint32_t *workspace,
	size_t limbs)
{
	struct float_parse_value value;
	struct zfp_bits bits;
	const char *cursor;
	const char *after;
	unsigned int sign;
	unsigned int status;
	int hexadecimal;

	/* Skips the white space: the space and the controls from tab to carriage return. */
	cursor = text;
	while (*cursor == ' ' || (*cursor >= '\t' && *cursor <= '\r'))
		cursor++;

	/* Takes the optional sign. */
	sign = 0U;
	if (*cursor == '+') {
		cursor++;
	} else if (*cursor == '-') {
		sign = 1U;
		cursor++;
	}

	/* Reads "inf", "infinity" or "nan", which need no rounding. */
	after = float_parse_word(format, cursor, sign, &bits);
	if (after != NULL) {
		if (end != NULL)
			*end = (char *)after;

		/* Succeeded: the infinity or the NaN of the text. */
		return bits;
	}

	/* Reads the number: hexadecimal when a digit follows 0x, decimal otherwise. */
	hexadecimal = float_parse_has_hexadecimal(cursor);
	if (hexadecimal != 0) {
		after = float_parse_hexadecimal(format, cursor + 2, &value);
	} else {
		after = float_parse_decimal(format, cursor, &value, workspace, limbs);
	}

	/* Without a digit there is no number: nothing is taken, and errno stays. */
	if (after == NULL) {
		if (end != NULL)
			*end = (char *)text;
		bits = zfp_zero(format, 0U);

		/* The result of no conversion is +0. */
		return bits;
	}

	/* Reports the character after the number. */
	if (end != NULL)
		*end = (char *)after;

	/* Rounds the exact value once; a zero keeps only its sign. */
	bits = zfp_round_pack(format, mode, sign, value.scale, &value.wide, value.sticky, &status);

	/* A result that left the range is reported through errno. */
	if ((status & (ZFP_OVERFLOW | ZFP_UNDERFLOW)) != 0U)
		errno = ERANGE;

	/* Succeeded: the value of the text. */
	return bits;
}

/*
 * Converts the initial part of a text to a float.
 */
float
strtof(
	const char *string,
	char **end)
{
	uint32_t workspace[2U * FLOAT_PARSE_LIMBS_DOUBLE];
	struct zfp_bits bits;
	int mode;
	union {
		uint32_t bits;
		float value;
	} result;

	/* Reads the direction of the environment once. */
	mode = zfp_current_round();

	/* Converts the text into the binary32 format. */
	bits = float_parse_text(&zfp_binary32, mode, string, end, workspace, FLOAT_PARSE_LIMBS_DOUBLE);
	result.bits = (uint32_t)bits.low;

	/* Succeeded: the float of the encoding. */
	return result.value;
}

/*
 * Converts the initial part of a text to a double.
 */
double
strtod(
	const char *string,
	char **end)
{
	uint32_t workspace[2U * FLOAT_PARSE_LIMBS_DOUBLE];
	struct zfp_bits bits;
	int mode;
	union {
		uint64_t bits;
		double value;
	} result;

	/* Reads the direction of the environment once. */
	mode = zfp_current_round();

	/* Converts the text into the binary64 format. */
	bits = float_parse_text(&zfp_binary64, mode, string, end, workspace, FLOAT_PARSE_LIMBS_DOUBLE);
	result.bits = bits.low;

	/* Succeeded: the double of the encoding. */
	return result.value;
}

/*
 * Converts the initial part of a text to a long double.
 */
long double
strtold(
	const char *string,
	char **end)
{
#if LDBL_MANT_DIG == 53
	double value;

	/* A long double that is a double takes the conversion of double. */
	value = strtod(string, end);

	/* Succeeded: the same value as a long double. */
	return (long double)value;
#else
	uint32_t workspace[2U * FLOAT_PARSE_LIMBS_LONG_DOUBLE];
	struct zfp_bits bits;
	long double value;
	int mode;

	/* Reads the direction of the environment once. */
	mode = zfp_current_round();

	/* Converts the text into the format of long double. */
	bits = float_parse_text(ZFP_LONG_DOUBLE, mode, string, end, workspace, FLOAT_PARSE_LIMBS_LONG_DOUBLE);
	value = zfp_to_long_double(bits);

	/* Succeeded: the long double of the encoding. */
	return value;
#endif
}

/*
 * Reads an infinity or a NaN: returns the character after it and stores its
 * encoding, or returns NULL when the text starts with neither word.
 */
static const char *
float_parse_word(
	const struct zfp_format *format,
	const char *cursor,
	unsigned int sign,
	struct zfp_bits *bits)
{
	const char *payload;
	int matched;

	/* Takes "inf", and the rest of "infinity" only when all of it is there. */
	matched = float_parse_matches(cursor, "inf");
	if (matched != 0) {
		cursor += 3;
		matched = float_parse_matches(cursor, "inity");
		if (matched != 0)
			cursor += 5;
		*bits = zfp_infinity(format, sign);

		/* Succeeded: the character after the word. */
		return cursor;
	}

	/* Anything but "nan" is left to the numbers. */
	matched = float_parse_matches(cursor, "nan");
	if (matched == 0)
		return NULL;
	cursor += 3;

	/* Takes "(n-char-sequence)" only when it is closed. */
	if (*cursor == '(') {
		payload = cursor + 1;
		while ((*payload >= '0' && *payload <= '9') ||
		       (*payload >= 'a' && *payload <= 'z') ||
		       (*payload >= 'A' && *payload <= 'Z') ||
		       *payload == '_')
			payload++;

		/* Only a closed sequence belongs to the NaN. */
		if (*payload == ')')
			cursor = payload + 1;
	}

	/* The NaN is quiet with the sign of the text. */
	*bits = zfp_quiet_nan(format, sign);

	/* Succeeded: the character after the NaN. */
	return cursor;
}

/* Reports whether a text starts with a lower-case word, in any case. */
static int
float_parse_matches(
	const char *text,
	const char *word)
{
	char letter;

	/* Compares letter by letter; a text that ends differs at its end. */
	while (*word != '\0') {
		letter = *text;

		/* Folds an upper-case letter to lower case. */
		if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter + ('a' - 'A'));
		if (letter != *word)
			return 0;
		text++;
		word++;
	}

	/* Succeeded: the whole word is there. */
	return 1;
}

/* Returns the value of a hexadecimal digit, or -1 for another character. */
static int
float_parse_hex_digit(
	char character)
{
	/* A decimal digit. */
	if (character >= '0' && character <= '9')
		return character - '0';

	/* A letter in either case. */
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Reports whether "0x" is followed by a hexadecimal digit, a point allowed before it. */
static int
float_parse_has_hexadecimal(
	const char *cursor)
{
	const char *digit;
	int value;

	/* The prefix comes first. */
	if (cursor[0] != '0')
		return 0;
	if (cursor[1] != 'x' && cursor[1] != 'X')
		return 0;

	/* A point may stand before the first digit. */
	digit = cursor + 2;
	if (*digit == '.')
		digit++;

	/* Without a digit only the "0" is a number. */
	value = float_parse_hex_digit(*digit);
	if (value < 0)
		return 0;

	/* Succeeded: a hexadecimal number follows. */
	return 1;
}

/*
 * Reads "[+-]digits" after an exponent marker: returns the character after the
 * digits and stores the value, or returns NULL and stores nothing when there is
 * no digit.  A magnitude beyond FLOAT_PARSE_EXPONENT_LIMIT is taken as it.
 */
static const char *
float_parse_exponent(
	const char *cursor,
	int64_t *exponent)
{
	int64_t magnitude;
	int64_t digit;
	int negative;

	/* Takes the optional sign. */
	negative = 0;
	if (*cursor == '+') {
		cursor++;
	} else if (*cursor == '-') {
		negative = 1;
		cursor++;
	}

	/* A marker without a digit does not belong to the number. */
	if (*cursor < '0' || *cursor > '9')
		return NULL;

	/*
	 * Reads every digit, holding the value at the limit once it would pass
	 * it.  The test against a tenth of the limit keeps the product in range
	 * without a division at run time.
	 */
	magnitude = 0;
	while (*cursor >= '0' && *cursor <= '9') {
		digit = *cursor - '0';
		if (magnitude <= FLOAT_PARSE_EXPONENT_LIMIT / 10)
			magnitude = magnitude * 10 + digit;
		else
			magnitude = FLOAT_PARSE_EXPONENT_LIMIT;
		if (magnitude > FLOAT_PARSE_EXPONENT_LIMIT)
			magnitude = FLOAT_PARSE_EXPONENT_LIMIT;
		cursor++;
	}

	/* Applies the sign. */
	if (negative != 0)
		magnitude = -magnitude;
	*exponent = magnitude;

	/* Succeeded: the character after the digits. */
	return cursor;
}

/*
 * Reads a hexadecimal number after its "0x" into an exact value.  The caller
 * has seen that it has a digit.
 */
static const char *
float_parse_hexadecimal(
	const struct zfp_format *format,
	const char *cursor,
	struct float_parse_value *value)
{
	const char *after;
	int64_t exponent;
	size_t nibbles;
	size_t index;
	size_t integer_digits;
	size_t first_index;
	size_t last_index;
	int point;
	int found;
	int digit;

	/* Keeps enough nibbles for P + 2 bits, however few the first one has. */
	nibbles = (format->precision + 11U) / 4U;

	/* Starts from the value 0. */
	zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
	value->sticky = 0;

	/* Takes the digits, with at most one point, and shifts the kept ones in. */
	point = 0;
	found = 0;
	index = 0U;
	integer_digits = 0U;
	first_index = 0U;
	last_index = 0U;
	for (;;) {
		/* The point is not a digit. */
		if (*cursor == '.' && point == 0) {
			point = 1;
			cursor++;
			continue;
		}

		/* Any other character ends the digits. */
		digit = float_parse_hex_digit(*cursor);
		if (digit < 0)
			break;

		/* Counts the digits before the point, which give the weights. */
		if (point == 0)
			integer_digits++;

		/* The first digit that is not 0 starts the kept ones. */
		if (found == 0 && digit != 0) {
			found = 1;
			first_index = index;
		}

		/* A digit past the kept ones only counts as not zero. */
		if (found != 0) {
			if (index - first_index < nibbles) {
				zfp_limbs_shift_left(value->wide.limb, ZFP_WIDE_LIMBS, 4U);
				value->wide.limb[0] |= (uint64_t)digit;
				last_index = index;
			} else if (digit != 0) {
				value->sticky = 1;
			}
		}
		index++;
		cursor++;
	}

	/* Takes a binary exponent only when it has a digit. */
	exponent = 0;
	if (*cursor == 'p' || *cursor == 'P') {
		after = float_parse_exponent(cursor + 1, &exponent);
		if (after != NULL)
			cursor = after;
	}

	/* The last kept nibble weighs 16 to the power of its place beside the point. */
	value->scale = 4 * ((int64_t)integer_digits - 1 - (int64_t)last_index) + exponent;

	/* Succeeded: the character after the number. */
	return cursor;
}

/*
 * Reads a decimal number into an exact value; returns NULL when there is no
 * digit.
 */
static const char *
float_parse_decimal(
	const struct zfp_format *format,
	const char *cursor,
	struct float_parse_value *value,
	uint32_t *workspace,
	size_t limbs)
{
	const struct float_parse_limits *limits;
	const char *first;
	const char *after;
	int64_t exponent;
	int64_t leading;
	size_t index;
	size_t integer_digits;
	size_t first_index;
	size_t kept;
	int point;
	int sticky;

	/* Chooses how many digits matter and where the range ends. */
	limits = float_parse_limits_of(format);

	/* Takes the digits, with at most one point, and counts those that are kept. */
	point = 0;
	sticky = 0;
	first = NULL;
	index = 0U;
	integer_digits = 0U;
	first_index = 0U;
	kept = 0U;
	for (;;) {
		/* The point is not a digit. */
		if (*cursor == '.' && point == 0) {
			point = 1;
			cursor++;
			continue;
		}

		/* Any other character ends the digits. */
		if (*cursor < '0' || *cursor > '9')
			break;

		/* Counts the digits before the point, which give the weights. */
		if (point == 0)
			integer_digits++;

		/* The first digit that is not 0 starts the kept ones. */
		if (first == NULL && *cursor != '0') {
			first = cursor;
			first_index = index;
		}

		/* A digit past the kept ones only counts as not zero. */
		if (first != NULL) {
			if (index - first_index < limits->digits) {
				kept = index - first_index + 1U;
			} else if (*cursor != '0') {
				sticky = 1;
			}
		}
		index++;
		cursor++;
	}

	/* A point or a sign without a digit is no number. */
	if (index == 0U)
		return NULL;

	/* Takes a decimal exponent only when it has a digit. */
	exponent = 0;
	if (*cursor == 'e' || *cursor == 'E') {
		after = float_parse_exponent(cursor + 1, &exponent);
		if (after != NULL)
			cursor = after;
	}

	/* A number of zeros only is 0, whatever its exponent. */
	if (first == NULL) {
		zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
		value->scale = 0;
		value->sticky = 0;

		/* Succeeded: the character after the zero. */
		return cursor;
	}

	/* The weight of ten of the first digit that is not 0. */
	leading = (int64_t)integer_digits - 1 - (int64_t)first_index + exponent;

	/*
	 * A value surely outside the range is replaced by one that rounds the
	 * same way, without computing with the huge power of ten: one above the
	 * range, or one below half of the smallest subnormal value.  Inside the
	 * range the kept digits are an integer times ten to the weight of the
	 * last of them.
	 */
	if (leading >= limits->too_large) {
		zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
		value->wide.limb[0] = 1U;
		value->scale = (int64_t)format->max_exponent + 4;
		value->sticky = 0;
	} else if (leading <= limits->too_small) {
		zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
		value->wide.limb[0] = 1U;
		value->scale = (int64_t)format->min_exponent - (int64_t)format->precision - 4;
		value->sticky = 1;
	} else {
		float_parse_quotient(format, first, kept, leading - (int64_t)(kept - 1U), value, workspace, limbs);

		/* The digits that were dropped lie below every digit of the quotient. */
		if (sticky != 0)
			value->sticky = 1;
	}

	/* Succeeded: the character after the number. */
	return cursor;
}

/* Returns the limits of the decimal numbers of a format. */
static const struct float_parse_limits *
float_parse_limits_of(
	const struct zfp_format *format)
{
	/* The precision tells the four formats apart. */
	if (format->precision == 24U)
		return &float_parse_binary32_limits;
	if (format->precision == 53U)
		return &float_parse_binary64_limits;
	if (format->precision == 64U)
		return &float_parse_x87_limits;

	/* The last one is binary128. */
	return &float_parse_binary128_limits;
}

/*
 * Computes N * 10^exponent, where N is the count digits from first (a point
 * among them is skipped), as an exact value of at least P + 4 bits.
 *
 * The value is N * 5^exponent * 2^exponent, so it is the quotient of two
 * integers times a power of two.  The two are aligned to the same length and a
 * binary long division takes P + 5 bits, on 64-bit words when the integers and
 * the quotient fit in them, and on the limbs otherwise.
 */
static void
float_parse_quotient(
	const struct zfp_format *format,
	const char *first,
	size_t count,
	int64_t exponent,
	struct float_parse_value *value,
	uint32_t *workspace,
	size_t limbs)
{
	struct float_parse_integer numerator;
	struct float_parse_integer denominator;
	const char *cursor;
	int64_t distance;
	int64_t length;
	uint32_t chunk;
	uint32_t chunk_scale;
	unsigned int steps;
	size_t taken;

	/* The first half of the workspace holds the dividend. */
	numerator.limb = workspace;
	numerator.used = 0U;
	numerator.capacity = limbs;

	/* The second half holds the divisor. */
	denominator.limb = workspace + limbs;
	denominator.used = 0U;
	denominator.capacity = limbs;

	/* The divisor starts from 1. */
	float_parse_multiply_add(&denominator, 0U, 1U);

	/* Builds the digits into the dividend, nine at a time. */
	chunk = 0U;
	chunk_scale = 1U;
	taken = 0U;
	cursor = first;
	while (taken < count) {
		/* The point between two digits is passed over. */
		if (*cursor != '.') {
			chunk = chunk * 10U + (uint32_t)(*cursor - '0');
			chunk_scale *= 10U;
			taken++;

			/* A full chunk goes in. */
			if (chunk_scale == FLOAT_PARSE_CHUNK_SCALE) {
				float_parse_multiply_add(&numerator, chunk_scale, chunk);
				chunk = 0U;
				chunk_scale = 1U;
			}
		}
		cursor++;
	}

	/* Adds the digits that are left over. */
	if (chunk_scale > 1U)
		float_parse_multiply_add(&numerator, chunk_scale, chunk);

	/* The power of five goes to the side that the sign of the exponent asks. */
	if (exponent >= 0) {
		float_parse_multiply_five(&numerator, exponent);
	} else {
		float_parse_multiply_five(&denominator, -exponent);
	}

	/* Aligns the two integers to the same length; the difference is a power of two. */
	distance = float_parse_bit_length(&numerator) - float_parse_bit_length(&denominator);
	if (distance > 0) {
		float_parse_shift_left(&denominator, (size_t)distance);
	} else if (distance < 0) {
		float_parse_shift_left(&numerator, (size_t)-distance);
	}

	/*
	 * Takes P + 5 bits of the quotient of the aligned integers, which have the
	 * same length.  Short numbers of binary32 and binary64 take the division on
	 * words, which is much faster than the one on limbs.
	 */
	steps = format->precision + 5U;
	length = float_parse_bit_length(&denominator);
	if (length <= FLOAT_PARSE_WORD_LENGTH && steps <= FLOAT_PARSE_WORD_STEPS) {
		float_parse_divide_words(&numerator, &denominator, steps, value);
	} else {
		float_parse_divide_limbs(&numerator, &denominator, steps, value);
	}

	/* The last bit of the quotient weighs what the alignment and the powers leave. */
	value->scale = distance - (int64_t)(steps - 1U) + exponent;
}

/*
 * Divides two aligned integers of at most 63 bits into a quotient of at most 64
 * bits, one bit at a step, and notes whether anything is left.
 *
 * What is left stays below the divisor after the subtraction of a step, so its
 * double fits in a word.
 */
static void
float_parse_divide_words(
	const struct float_parse_integer *numerator,
	const struct float_parse_integer *denominator,
	unsigned int steps,
	struct float_parse_value *value)
{
	uint64_t rest;
	uint64_t divisor;
	uint64_t quotient;
	unsigned int step;

	/* Joins the one or two limbs of the dividend; it is not 0. */
	rest = numerator->limb[0];
	if (numerator->used > 1U)
		rest |= (uint64_t)numerator->limb[1] << 32;

	/* Joins the one or two limbs of the divisor. */
	divisor = denominator->limb[0];
	if (denominator->used > 1U)
		divisor |= (uint64_t)denominator->limb[1] << 32;

	/* Takes one bit of the quotient at each step, the integer bit first. */
	quotient = 0U;
	for (step = 0U; step < steps; step++) {
		quotient <<= 1;

		/* The bit is 1 when the divisor still goes into what is left. */
		if (rest >= divisor) {
			rest -= divisor;
			quotient |= 1U;
		}

		/* Moves to the next lower bit. */
		rest <<= 1;
	}

	/* The quotient is the low word of the exact value. */
	zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
	value->wide.limb[0] = quotient;

	/* Anything left of the dividend lies below the last bit of the quotient. */
	value->sticky = 0;
	if (rest != 0U)
		value->sticky = 1;
}

/*
 * Divides two aligned integers of any length, one bit of the quotient at a
 * step, and notes whether anything is left.  The dividend is overwritten.
 */
static void
float_parse_divide_limbs(
	struct float_parse_integer *numerator,
	const struct float_parse_integer *denominator,
	unsigned int steps,
	struct float_parse_value *value)
{
	unsigned int step;
	int order;

	/* Takes one bit of the quotient at each step, the integer bit first. */
	zfp_limbs_clear(value->wide.limb, ZFP_WIDE_LIMBS);
	for (step = 0U; step < steps; step++) {
		zfp_limbs_shift_left(value->wide.limb, ZFP_WIDE_LIMBS, 1U);

		/* The bit is 1 when the divisor still goes into what is left. */
		order = float_parse_compare(numerator, denominator);
		if (order >= 0) {
			float_parse_subtract(numerator, denominator);
			value->wide.limb[0] |= 1U;
		}

		/* Moves to the next lower bit. */
		float_parse_shift_left(numerator, 1U);
	}

	/* Anything left of the dividend lies below the last bit of the quotient. */
	value->sticky = 0;
	if (numerator->used != 0U)
		value->sticky = 1;
}

/*
 * Multiplies an integer by a limb and adds a limb.
 *
 * A carry past the capacity is not written.  It does not happen: the digit
 * counts and the range limits keep the integers within the limbs given.
 */
static void
float_parse_multiply_add(
	struct float_parse_integer *number,
	uint32_t factor,
	uint32_t addend)
{
	uint64_t product;
	uint64_t carry;
	size_t index;

	/* Multiplies limb by limb, passing the carry up. */
	carry = addend;
	for (index = 0U; index < number->used; index++) {
		product = (uint64_t)number->limb[index] * factor + carry;
		number->limb[index] = (uint32_t)product;
		carry = product >> 32;
	}

	/* A carry left over is one more limb. */
	if (carry != 0U && number->used < number->capacity) {
		number->limb[number->used] = (uint32_t)carry;
		number->used++;
	}
}

/* Multiplies an integer by 5 to a power that is not negative. */
static void
float_parse_multiply_five(
	struct float_parse_integer *number,
	int64_t power)
{
	uint32_t factor;

	/* Takes thirteen powers at a time, as many as one limb holds. */
	while (power >= FLOAT_PARSE_FIVE_STEP) {
		float_parse_multiply_add(number, FLOAT_PARSE_FIVE_SCALE, 0U);
		power -= FLOAT_PARSE_FIVE_STEP;
	}

	/* Builds the rest of the power. */
	factor = 1U;
	while (power > 0) {
		factor *= 5U;
		power--;
	}

	/* Multiplies by the rest. */
	float_parse_multiply_add(number, factor, 0U);
}

/* Returns the number of bits of an integer up to its highest one, 0 for the value 0. */
static int64_t
float_parse_bit_length(
	const struct float_parse_integer *number)
{
	uint32_t top;
	int64_t bits;

	/* The value 0 has no limb and no bit. */
	if (number->used == 0U)
		return 0;

	/* The limbs below the highest one count in full. */
	bits = (int64_t)(number->used - 1U) * 32;

	/* Counts the bits of the highest limb. */
	top = number->limb[number->used - 1U];
	while (top != 0U) {
		top >>= 1;
		bits++;
	}

	/* Succeeded: the length. */
	return bits;
}

/*
 * Shifts an integer left.  Bits past the capacity are not written; there are
 * none, for the reason given at float_parse_multiply_add.
 */
static void
float_parse_shift_left(
	struct float_parse_integer *number,
	size_t distance)
{
	uint32_t word;
	size_t whole;
	size_t length;
	size_t position;
	size_t target;
	unsigned int part;

	/* The value 0 and a shift by 0 change nothing. */
	if (number->used == 0U || distance == 0U)
		return;

	/* Splits the distance into limbs and bits. */
	whole = distance / 32U;
	part = (unsigned int)(distance % 32U);

	/* The result has the old limbs, the whole ones, and one a part may reach. */
	length = number->used + whole;
	if (part != 0U)
		length++;
	if (length > number->capacity)
		length = number->capacity;

	/* Fills from the top, so that the limbs below are still the old ones. */
	for (position = length; position != 0U; position--) {
		target = position - 1U;
		word = 0U;

		/* The limb "whole" places below gives its low bits. */
		if (target >= whole && target - whole < number->used)
			word = number->limb[target - whole] << part;

		/* The limb below that one gives the bits that cross over. */
		if (part != 0U && target > whole && target - whole - 1U < number->used)
			word |= number->limb[target - whole - 1U] >> (32U - part);
		number->limb[target] = word;
	}

	/* The highest limb may have stayed 0. */
	number->used = length;
	float_parse_trim(number);
}

/* Drops the limbs of 0 at the top of an integer. */
static void
float_parse_trim(
	struct float_parse_integer *number)
{
	/* The highest limb that stays is not 0. */
	while (number->used != 0U && number->limb[number->used - 1U] == 0U)
		number->used--;
}

/* Returns -1, 0 or 1 as left is less than, equal to or greater than right. */
static int
float_parse_compare(
	const struct float_parse_integer *left,
	const struct float_parse_integer *right)
{
	size_t index;

	/* The longer integer is the larger one. */
	if (left->used > right->used)
		return 1;
	if (left->used < right->used)
		return -1;

	/* The highest limb that differs decides. */
	for (index = left->used; index != 0U; index--) {
		if (left->limb[index - 1U] > right->limb[index - 1U])
			return 1;
		if (left->limb[index - 1U] < right->limb[index - 1U])
			return -1;
	}

	/* Equal in every limb. */
	return 0;
}

/* Takes right away from left, which is not less than it. */
static void
float_parse_subtract(
	struct float_parse_integer *left,
	const struct float_parse_integer *right)
{
	uint64_t subtrahend;
	uint64_t original;
	uint64_t borrow;
	size_t index;

	/* Subtracts limb by limb, passing the borrow up. */
	borrow = 0U;
	for (index = 0U; index < left->used; index++) {
		subtrahend = borrow;
		if (index < right->used)
			subtrahend += right->limb[index];
		original = left->limb[index];
		borrow = 0U;
		if (original < subtrahend)
			borrow = 1U;
		left->limb[index] = (uint32_t)(original - subtrahend);
	}

	/* The difference may have become shorter. */
	float_parse_trim(left);
}
