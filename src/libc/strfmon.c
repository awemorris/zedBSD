/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * strfmon and strfmon_l (POSIX.1-2024 XSH strfmon).
 *
 * The functions turn double values into monetary strings under the
 * LC_MONETARY category of a locale.  The values of the category are read one
 * by one with nl_langinfo (nl_langinfo_l for strfmon_l) and never through
 * localeconv.  XSH localeconv requires that no function of the volume
 * behaves as if it called localeconv, so the structure that localeconv
 * returns must stay as the caller left it.  nl_langinfo returns a pointer
 * into the locale's own record and uses no static buffer, so reading the
 * values this way cannot disturb the result of another caller.
 *
 * One conversion is built in three parts: the number (digits, grouping and
 * the fill of the left precision), the text before the number (prefix) and
 * the text after it (suffix).  The prefix and the suffix hold the currency
 * symbol, the sign and the spaces between them.
 */

#include <errno.h>
#include <float.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <monetary.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/*
 * The value of a numeric field the locale leaves unset.
 *
 * The locale database writes an unset field as 127, and localeconv reports
 * it as CHAR_MAX.  Where char is unsigned CHAR_MAX is 255, so the value the
 * database really holds is the one to compare with.
 */
#define MONETARY_UNSET SCHAR_MAX

/* The right precision used when the locale leaves the fraction digits unset. */
#define MONETARY_DEFAULT_PRECISION 2

/* The least number of bytes a string allocates, so short strings grow once. */
#define MONETARY_TEXT_MINIMUM 16U

/*
 * The LC_MONETARY values strfmon uses, read without localeconv.
 *
 * The text fields point into the locale's record and stay valid while the
 * locale does.  The numeric fields are already reduced to MONETARY_UNSET or
 * a value between 0 and MONETARY_UNSET.
 */
struct monetary_info {
	const char *currency_symbol;
	const char *int_curr_symbol;
	const char *mon_decimal_point;
	const char *mon_thousands_sep;
	const char *mon_grouping;
	const char *positive_sign;
	const char *negative_sign;
	int frac_digits;
	int int_frac_digits;
	int p_cs_precedes;
	int p_sep_by_space;
	int n_cs_precedes;
	int n_sep_by_space;
	int p_sign_posn;
	int n_sign_posn;
};

/*
 * The flags, width, precisions and conversion of one conversion specification.
 *
 * One instance lives while a single % conversion is read and formatted.
 */
struct monetary_spec {
	/* The character that fills the left of the number (the =f flag). */
	char fill;

	/* The flags ^ + ( ! and -, each nonzero when it was given. */
	int no_grouping;
	int plus;
	int parenthesis;
	int no_symbol;
	int left_justify;

	/* The field width, 0 when none was given. */
	int width;

	/* The left precision (#n) and whether one was given. */
	int has_left;
	int left;

	/* The right precision (.p) and whether one was given. */
	int has_right;
	int right;

	/* The conversion character, i or n. */
	char conversion;
};

/*
 * A growable byte string.
 *
 * A failed allocation sets failed and every later operation does nothing, so
 * a caller checks failed once after a run of appends.  data is NULL while
 * the string is empty and has never grown.
 */
struct monetary_text {
	char *data;
	size_t length;
	size_t capacity;
	int failed;
};

/*
 * The output buffer of one strfmon call.
 *
 * length counts the bytes written so far and stays below size, so the
 * terminating null byte always has room.  Nothing is written past size.
 */
struct monetary_output {
	char *buffer;
	size_t size;
	size_t length;
};

/*
 * The order of the pieces of a converted amount.
 *
 * It is indexed by cs_precedes (0 or 1), by sign position minus 1, and by
 * sep_by_space (0, 1 or 2).  S is the sign, C the currency symbol, Q the
 * number and P the space between them.  The entries follow the meaning of
 * cs_precedes, sep_by_space and the sign positions in XSH localeconv: a
 * space value of 1 puts the space between the symbol and the number (or
 * between the symbol and the sign when they are adjacent), and 2 puts it
 * between the sign and the number (or between the symbol and the sign when
 * they are adjacent).
 */
static const char *const monetary_shapes[2][4][3] = {
	{
		{ "SQC", "SQPC", "SPQC" },
		{ "QCS", "QPCS", "QCPS" },
		{ "QSC", "QPSC", "QSPC" },
		{ "QCS", "QPCS", "QCPS" }
	},
	{
		{ "SCQ", "SCPQ", "SPCQ" },
		{ "CQS", "CPQS", "CQPS" },
		{ "SCQ", "SCPQ", "SPCQ" },
		{ "CSQ", "CSPQ", "CPSQ" }
	}
};

static void monetary_text_init(struct monetary_text *text);
static void monetary_text_reserve(struct monetary_text *text, size_t extra);
static void monetary_text_append(struct monetary_text *text, const char *bytes, size_t count);
static void monetary_text_repeat(struct monetary_text *text, char byte, size_t count);
static void monetary_text_pad(struct monetary_text *text, size_t length, int at_front);
static void monetary_text_free(struct monetary_text *text);
static int monetary_output_append(struct monetary_output *output, const char *bytes, size_t count);
static int monetary_output_repeat(struct monetary_output *output, char byte, size_t count);
static const char *monetary_item(int key, locale_t locale);
static int monetary_item_number(int key, locale_t locale);
static void monetary_load(struct monetary_info *info, locale_t locale);
static int monetary_parse_number(const char **cursor, int *value);
static int monetary_parse_spec(const char **cursor, struct monetary_spec *spec);
static size_t monetary_group_size(const char *grouping, size_t index);
static int monetary_group_before(const char *grouping, size_t remaining);
static size_t monetary_grouped_length(const char *grouping, size_t separator_length, size_t digits);
static int monetary_number_text(const struct monetary_info *info, const struct monetary_spec *spec, double magnitude, size_t limit, struct monetary_text *number, int *aligned);
static int monetary_affixes(const struct monetary_info *info, const struct monetary_spec *spec, int negative, struct monetary_text *prefix, struct monetary_text *suffix);
static int monetary_convert(const struct monetary_info *info, const struct monetary_spec *spec, double value, size_t limit, struct monetary_text *result);
static ssize_t monetary_format(char *s, size_t maxsize, locale_t locale, const char *format, va_list arguments);

/*
 * Formats monetary values into a string under the current locale.
 *
 * Returns the number of bytes stored, without the terminating null byte, or
 * -1 with errno set when the format is invalid (EINVAL), the result does not
 * fit in maxsize (E2BIG) or memory is short (ENOMEM).
 */
ssize_t
strfmon(
	char *s,
	size_t maxsize,
	const char *format,
	...)
{
	va_list arguments;
	ssize_t length;

	/* Formats with the locale in effect (the null locale means that). */
	va_start(arguments, format);
	length = monetary_format(s, maxsize, (locale_t)0, format, arguments);
	va_end(arguments);

	/* Reports the length or the failure. */
	return length;
}

/*
 * Formats monetary values into a string under the given locale.
 *
 * It behaves as strfmon except that the LC_MONETARY values come from the
 * locale argument instead of the one in effect.
 */
ssize_t
strfmon_l(
	char *s,
	size_t maxsize,
	locale_t locale,
	const char *format,
	...)
{
	va_list arguments;
	ssize_t length;

	/* Formats with the locale the caller named. */
	va_start(arguments, format);
	length = monetary_format(s, maxsize, locale, format, arguments);
	va_end(arguments);

	/* Reports the length or the failure. */
	return length;
}

/* Starts an empty string. */
static void
monetary_text_init(
	struct monetary_text *text)
{
	text->data = NULL;
	text->length = 0;
	text->capacity = 0;
	text->failed = 0;
}

/* Makes room for extra more bytes and the terminating null byte. */
static void
monetary_text_reserve(
	struct monetary_text *text,
	size_t extra)
{
	size_t needed;
	size_t grown;
	char *data;

	/* A string that already failed stays as it is. */
	if (text->failed)
		return;

	/* A size that cannot be represented is a failed allocation. */
	if (extra > (size_t)SSIZE_MAX - text->length - 1U) {
		text->failed = 1;
		return;
	}

	/* The room already there is enough. */
	needed = text->length + extra + 1U;
	if (needed <= text->capacity && text->data != NULL)
		return;

	/* Grows by doubling so a run of appends stays cheap. */
	grown = text->capacity * 2U;
	if (grown < needed) {
		grown = needed;
	}

	/* A first allocation is not tiny. */
	if (grown < MONETARY_TEXT_MINIMUM) {
		grown = MONETARY_TEXT_MINIMUM;
	}

	/* Reallocates the data. */
	data = realloc(text->data, grown);
	if (data == NULL) {
		text->failed = 1;
		return;
	}

	/* Keeps the grown data. */
	text->data = data;
	text->capacity = grown;
}

/* Appends count bytes to the string and keeps it null terminated. */
static void
monetary_text_append(
	struct monetary_text *text,
	const char *bytes,
	size_t count)
{
	/* Nothing to add. */
	if (count == 0)
		return;

	/* Makes room for the bytes. */
	monetary_text_reserve(text, count);
	if (text->failed)
		return;

	/* Copies the bytes and ends the string. */
	memcpy(text->data + text->length, bytes, count);
	text->length += count;
	text->data[text->length] = '\0';
}

/* Appends count copies of one byte. */
static void
monetary_text_repeat(
	struct monetary_text *text,
	char byte,
	size_t count)
{
	/* Nothing to add. */
	if (count == 0)
		return;

	/* Makes room for the bytes. */
	monetary_text_reserve(text, count);
	if (text->failed)
		return;

	/* Fills the bytes and ends the string. */
	memset(text->data + text->length, byte, count);
	text->length += count;
	text->data[text->length] = '\0';
}

/*
 * Pads the string with spaces up to length bytes.
 *
 * The spaces go in front when at_front is nonzero and at the end otherwise.
 * A string that is already long enough is left alone.
 */
static void
monetary_text_pad(
	struct monetary_text *text,
	size_t length,
	int at_front)
{
	size_t count;

	/* A string that is long enough needs no padding. */
	if (text->length >= length)
		return;

	/* Makes room for the spaces. */
	count = length - text->length;
	monetary_text_reserve(text, count);
	if (text->failed)
		return;

	/* Puts the spaces at the front or the end. */
	if (at_front) {
		memmove(text->data + count, text->data, text->length);
		memset(text->data, ' ', count);
	} else {
		memset(text->data + text->length, ' ', count);
	}

	/* Accounts for the spaces and ends the string. */
	text->length += count;
	text->data[text->length] = '\0';
}

/* Gives back the memory of the string. */
static void
monetary_text_free(
	struct monetary_text *text)
{
	free(text->data);
	text->data = NULL;
	text->length = 0;
	text->capacity = 0;
}

/*
 * Appends bytes to the output.
 *
 * Returns 0, or E2BIG when the bytes and the terminating null byte would not
 * fit in the output size.  The remaining room is compared before the bytes
 * are added, so the length cannot overflow.
 */
static int
monetary_output_append(
	struct monetary_output *output,
	const char *bytes,
	size_t count)
{
	size_t remaining;

	/* Nothing to add. */
	if (count == 0)
		return 0;

	/* The bytes and the null byte must fit in what is left. */
	remaining = output->size - output->length;
	if (count >= remaining)
		return E2BIG;

	/* Copies the bytes. */
	memcpy(output->buffer + output->length, bytes, count);
	output->length += count;

	/* Reports that the bytes were added. */
	return 0;
}

/* Appends count copies of one byte to the output; E2BIG when they do not fit. */
static int
monetary_output_repeat(
	struct monetary_output *output,
	char byte,
	size_t count)
{
	size_t remaining;

	/* Nothing to add. */
	if (count == 0)
		return 0;

	/* The bytes and the null byte must fit in what is left. */
	remaining = output->size - output->length;
	if (count >= remaining)
		return E2BIG;

	/* Fills the bytes. */
	memset(output->buffer + output->length, byte, count);
	output->length += count;

	/* Reports that the bytes were added. */
	return 0;
}

/*
 * Reads one text value of the locale.
 *
 * A null locale means the one in effect.  A missing value reads as empty.
 */
static const char *
monetary_item(
	int key,
	locale_t locale)
{
	const char *text;

	/* Reads the value from the locale in effect or from the named one. */
	if (locale == (locale_t)0) {
		text = nl_langinfo((nl_item)key);
	} else {
		text = nl_langinfo_l((nl_item)key, locale);
	}

	/* A value the locale does not have reads as empty. */
	if (text == NULL)
		return "";

	/* Hands back the value, which stays in the locale's record. */
	return text;
}

/*
 * Reads one numeric value of the locale.
 *
 * The locale keeps a number as decimal text.  Text that is empty, is not a
 * number or is more than MONETARY_UNSET reads as MONETARY_UNSET, which is the
 * same rule localeconv applies to its char fields.
 */
static int
monetary_item_number(
	int key,
	locale_t locale)
{
	const char *text;
	int value;

	/* Reads the text of the value; an empty text is unset. */
	text = monetary_item(key, locale);
	if (text[0] == '\0')
		return MONETARY_UNSET;

	/* Reads the decimal digits, refusing anything else and a large value. */
	value = 0;
	while (*text != '\0') {
		/* Refuses a character that is not a digit. */
		if (*text < '0' || *text > '9')
			return MONETARY_UNSET;

		/* Adds the digit, refusing a value that is too large. */
		value = value * 10 + (*text - '0');
		if (value > MONETARY_UNSET)
			return MONETARY_UNSET;

		/* Moves to the next digit. */
		text++;
	}

	/* Hands back the number. */
	return value;
}

/* Reads every LC_MONETARY value strfmon needs from the locale. */
static void
monetary_load(
	struct monetary_info *info,
	locale_t locale)
{
	/* The text values. */
	info->currency_symbol = monetary_item(KERN_LOCALE_KEY_CURRENCY_SYMBOL, locale);
	info->int_curr_symbol = monetary_item(KERN_LOCALE_KEY_INT_CURR_SYMBOL, locale);
	info->mon_decimal_point = monetary_item(KERN_LOCALE_KEY_MON_DECIMAL_POINT, locale);
	info->mon_thousands_sep = monetary_item(KERN_LOCALE_KEY_MON_THOUSANDS_SEP, locale);
	info->mon_grouping = monetary_item(KERN_LOCALE_KEY_MON_GROUPING, locale);
	info->positive_sign = monetary_item(KERN_LOCALE_KEY_POSITIVE_SIGN, locale);
	info->negative_sign = monetary_item(KERN_LOCALE_KEY_NEGATIVE_SIGN, locale);

	/* The number of fraction digits, local and international. */
	info->frac_digits = monetary_item_number(KERN_LOCALE_KEY_FRAC_DIGITS, locale);
	info->int_frac_digits = monetary_item_number(KERN_LOCALE_KEY_INT_FRAC_DIGITS, locale);

	/*
	 * The placement values.  The locale database has one set of them, so
	 * %i uses the same placement as %n; it differs only in the symbol,
	 * the default precision and the fourth character of the symbol.
	 */
	info->p_cs_precedes = monetary_item_number(KERN_LOCALE_KEY_P_CS_PRECEDES, locale);
	info->p_sep_by_space = monetary_item_number(KERN_LOCALE_KEY_P_SEP_BY_SPACE, locale);
	info->n_cs_precedes = monetary_item_number(KERN_LOCALE_KEY_N_CS_PRECEDES, locale);
	info->n_sep_by_space = monetary_item_number(KERN_LOCALE_KEY_N_SEP_BY_SPACE, locale);
	info->p_sign_posn = monetary_item_number(KERN_LOCALE_KEY_P_SIGN_POSN, locale);
	info->n_sign_posn = monetary_item_number(KERN_LOCALE_KEY_N_SIGN_POSN, locale);
}

/*
 * Reads a run of decimal digits as a non-negative int.
 *
 * The cursor is moved past the digits.  Returns 0, or EINVAL when the value
 * is more than INT_MAX.
 */
static int
monetary_parse_number(
	const char **cursor,
	int *value)
{
	const char *text;
	int digit;
	int number;

	/* Reads the digits one by one, refusing a value that would overflow. */
	text = *cursor;
	number = 0;
	while (*text >= '0' && *text <= '9') {
		/* Refuses a value that would overflow int. */
		digit = *text - '0';
		if (number > (INT_MAX - digit) / 10)
			return EINVAL;

		/* Adds the digit and moves to the next one. */
		number = number * 10 + digit;
		text++;
	}

	/* Hands back the value and the position after it. */
	*value = number;
	*cursor = text;

	/* Reports that the number was read. */
	return 0;
}

/*
 * Reads the part of a conversion specification after the % sign.
 *
 * POSIX.1-2024 XSH strfmon: the flags (any order, repeated), the field
 * width, the left precision (#), the right precision (.) and the
 * conversion character.  The cursor is moved past the conversion
 * character.  Returns 0, or EINVAL for a specification the standard does
 * not define.
 */
static int
monetary_parse_spec(
	const char **cursor,
	struct monetary_spec *spec)
{
	const char *text;
	int done;
	int error;

	/* Starts from the defaults: a space fills, nothing is requested. */
	text = *cursor;
	spec->fill = ' ';
	spec->no_grouping = 0;
	spec->plus = 0;
	spec->parenthesis = 0;
	spec->no_symbol = 0;
	spec->left_justify = 0;
	spec->width = 0;
	spec->has_left = 0;
	spec->left = 0;
	spec->has_right = 0;
	spec->right = 0;
	spec->conversion = '\0';

	/* Reads the flags; a later flag of the same kind overrides an earlier one. */
	done = 0;
	while (!done) {
		/* Takes one flag character and acts on it. */
		switch (*text) {
		case '=':
			/* The next character is the fill character, and it must exist. */
			text++;
			if (*text == '\0')
				return EINVAL;

			/* Takes the fill character. */
			spec->fill = *text;
			text++;
			break;
		case '^':
			spec->no_grouping = 1;
			text++;
			break;
		case '+':
			spec->plus = 1;
			text++;
			break;
		case '(':
			spec->parenthesis = 1;
			text++;
			break;
		case '!':
			spec->no_symbol = 1;
			text++;
			break;
		case '-':
			spec->left_justify = 1;
			text++;
			break;
		default:
			done = 1;
			break;
		}
	}

	/* The two ways of showing the sign exclude each other. */
	if (spec->plus && spec->parenthesis)
		return EINVAL;

	/* Reads the field width, if there is one. */
	if (*text >= '0' && *text <= '9') {
		error = monetary_parse_number(&text, &spec->width);
		if (error != 0)
			return error;
	}

	/* Reads the left precision: # and at least one digit. */
	if (*text == '#') {
		text++;
		if (*text < '0' || *text > '9')
			return EINVAL;

		/* Reads the number of the left precision. */
		spec->has_left = 1;
		error = monetary_parse_number(&text, &spec->left);
		if (error != 0)
			return error;
	}

	/* Reads the right precision: . and at least one digit. */
	if (*text == '.') {
		text++;
		if (*text < '0' || *text > '9')
			return EINVAL;

		/* Reads the number of the right precision. */
		spec->has_right = 1;
		error = monetary_parse_number(&text, &spec->right);
		if (error != 0)
			return error;
	}

	/* The conversion character is i or n and nothing else. */
	if (*text != 'i' && *text != 'n')
		return EINVAL;

	/* Takes the conversion character and hands back the position after it. */
	spec->conversion = *text;
	text++;
	*cursor = text;

	/* Reports that the specification was read. */
	return 0;
}

/*
 * Tells how many digits the group at index holds.
 *
 * Index 0 is the group at the right.  Each byte of the grouping string is the
 * size of the next group to the left and the last byte repeats.  A size of 0
 * is returned where grouping ends: a byte that is 0 or MONETARY_UNSET, or a
 * grouping string that is empty.
 */
static size_t
monetary_group_size(
	const char *grouping,
	size_t index)
{
	size_t length;
	unsigned char size;

	/* An empty grouping string never groups. */
	length = strlen(grouping);
	if (length == 0)
		return 0;

	/* Past the last byte, the last byte repeats. */
	if (index >= length) {
		index = length - 1U;
	}

	/* Reads the size of the group. */
	size = (unsigned char)grouping[index];

	/* A byte of 0 or MONETARY_UNSET (or more) ends the grouping. */
	if (size == 0 || size >= MONETARY_UNSET)
		return 0;

	/* Hands back the size of the group. */
	return size;
}

/*
 * Tells whether a separator goes before a digit.
 *
 * remaining counts the digits from this one to the rightmost, this one
 * included.  A separator goes there when that count is the sum of the sizes
 * of the groups from the right.
 */
static int
monetary_group_before(
	const char *grouping,
	size_t remaining)
{
	size_t position;
	size_t index;
	size_t size;

	/* Adds the group sizes from the right until the position is reached. */
	position = 0;
	index = 0;
	for (;;) {
		/* The grouping ends where a group size is 0. */
		size = monetary_group_size(grouping, index);
		if (size == 0)
			return 0;

		/* The groups end exactly before this digit. */
		position += size;
		if (position == remaining)
			return 1;

		/* The groups run past this digit, so none ends before it. */
		if (position > remaining)
			return 0;

		/* Moves to the next group. */
		index++;
	}
}

/*
 * Counts the bytes of an integer of the given number of digits.
 *
 * The count includes a separator before every digit that starts a group
 * except the leftmost digit.  An empty separator adds nothing.
 */
static size_t
monetary_grouped_length(
	const char *grouping,
	size_t separator_length,
	size_t digits)
{
	size_t position;
	size_t index;
	size_t size;
	size_t separators;

	/* Counts the group boundaries that lie left of the rightmost digit. */
	position = 0;
	index = 0;
	separators = 0;
	for (;;) {
		/* The grouping ends where a group size is 0. */
		size = monetary_group_size(grouping, index);
		if (size == 0)
			break;

		/* The groups reach the leftmost digit, so no boundary is left. */
		position += size;
		if (position >= digits)
			break;

		/* A boundary lies left of this group. */
		separators++;
		index++;
	}

	/* The digits and the separators between them. */
	return digits + separators * separator_length;
}

/*
 * Builds the number of one conversion: fill, integer digits and fraction.
 *
 * POSIX.1-2024 XSH strfmon, "Right Precision" and "Left Precision": the
 * value is rounded to the right precision before it is written.  limit is
 * the size of the output; a number that cannot fit in it is refused early
 * with E2BIG so a huge precision does not allocate huge memory.  aligned is
 * set to nonzero when the left precision applies to this number (it is
 * given and the number has no more integer digits than it names) and to
 * zero otherwise.  Returns 0, E2BIG or ENOMEM.
 */
static int
monetary_number_text(
	const struct monetary_info *info,
	const struct monetary_spec *spec,
	double magnitude,
	size_t limit,
	struct monetary_text *number,
	int *aligned)
{
	const char *special;
	const char *radix;
	const char *grouping;
	const char *fraction;
	size_t separator_length;
	size_t integer_length;
	size_t fraction_length;
	size_t fill_count;
	size_t index;
	size_t required;
	size_t left;
	int precision;
	int use_grouping;
	int printed;
	int boundary;
	char *digits;

	/*
	 * Chooses the right precision: the one given, else the locale's
	 * fraction digits.  An unset locale value gives 2 (a zedBSD choice).
	 */
	if (spec->has_right) {
		precision = spec->right;
	} else if (spec->conversion == 'i') {
		precision = info->int_frac_digits;
	} else {
		precision = info->frac_digits;
	}

	/* An unset number of digits reads as 2. */
	if (precision == MONETARY_UNSET) {
		precision = MONETARY_DEFAULT_PRECISION;
	}

	/* The decimal point; an empty one reads as '.' (a zedBSD choice). */
	radix = info->mon_decimal_point;
	if (radix[0] == '\0') {
		radix = ".";
	}

	/*
	 * An infinity or a NaN has no defined result in the standard.  zedBSD
	 * writes the word with no fraction, grouping or fill.
	 */
	special = NULL;
	if (magnitude != magnitude) {
		special = "nan";
	} else if (magnitude > DBL_MAX) {
		special = "inf";
	}

	/* Writes the digits, rounded to the right precision, into a scratch area. */
	digits = NULL;
	if (special != NULL) {
		digits = malloc(4U);
		if (digits == NULL)
			return ENOMEM;

		/* Copies the word and its null byte. */
		memcpy(digits, special, 4U);
	} else {
		/* Measures the digits. */
		printed = snprintf(NULL, 0, "%.*f", precision, magnitude);
		if (printed < 0)
			return ENOMEM;

		/* The digits alone do not fit in the output. */
		required = (size_t)printed;
		if (required >= limit)
			return E2BIG;

		/* Writes the digits. */
		digits = malloc(required + 1U);
		if (digits == NULL)
			return ENOMEM;

		/* Prints the digits into the scratch area. */
		(void)snprintf(digits, required + 1U, "%.*f", precision, magnitude);
	}

	/*
	 * Splits the digits at the point: the integer part and the fraction.
	 *
	 * The point of the printf family belongs to LC_NUMERIC, which can differ
	 * from the LC_MONETARY point, so the split is the first byte that is not
	 * a decimal digit instead of a '.'.
	 */
	integer_length = 0;
	if (special != NULL) {
		/* A word has no fraction: all of it is the integer part. */
		integer_length = strlen(digits);
	} else {
		while (digits[integer_length] >= '0' && digits[integer_length] <= '9')
			integer_length++;
	}

	/* The fraction starts after the point (of any length), when there is one. */
	fraction = digits + integer_length;
	while (*fraction != '\0' && (*fraction < '0' || *fraction > '9'))
		fraction++;

	/* Counts the fraction digits. */
	fraction_length = strlen(fraction);

	/* Decides whether grouping separators go in the integer part. */
	grouping = info->mon_grouping;
	separator_length = strlen(info->mon_thousands_sep);
	use_grouping = 1;
	if (spec->no_grouping) {
		/* The ^ flag turns grouping off. */
		use_grouping = 0;
	} else if (separator_length == 0) {
		/* A locale with no separator has no grouping. */
		use_grouping = 0;
	} else if (special != NULL) {
		/* An infinity or a NaN is a word, not digits. */
		use_grouping = 0;
	}

	/*
	 * POSIX.1-2024 XSH strfmon, "Left Precision": when the integer part
	 * has fewer digits than the left precision, fill characters are added
	 * on its left so that it takes the room of that many digits, with the
	 * separators of the digits counted.  Fill characters get no separator.
	 * An integer part with more digits than the precision makes the whole
	 * specification ignored, the alignment of the signs included.
	 */
	*aligned = 0;
	if (spec->has_left && integer_length <= (size_t)spec->left) {
		*aligned = 1;
	}

	/* Counts the fill characters the left precision asks for. */
	fill_count = 0;
	if (special == NULL && *aligned && integer_length < (size_t)spec->left) {
		left = (size_t)spec->left;

		/* The fill is at least as long as the missing digits. */
		if (left - integer_length >= limit) {
			free(digits);
			return E2BIG;
		}

		/* Counts the room of the missing digits, separators included. */
		if (use_grouping) {
			fill_count = monetary_grouped_length(grouping, separator_length, left) -
				     monetary_grouped_length(grouping, separator_length, integer_length);
		} else {
			fill_count = left - integer_length;
		}
	}

	/* Writes the fill, then the integer digits with their separators. */
	monetary_text_reserve(number, fill_count + integer_length);
	monetary_text_repeat(number, spec->fill, fill_count);
	for (index = 0; index < integer_length; index++) {
		/* A separator goes before a digit that starts a group. */
		boundary = 0;
		if (use_grouping && index > 0) {
			boundary = monetary_group_before(grouping, integer_length - index);
		}

		/* Writes the separator when the digit starts a group. */
		if (boundary) {
			monetary_text_append(number, info->mon_thousands_sep, separator_length);
		}

		/* Writes the digit itself. */
		monetary_text_append(number, digits + index, 1U);
	}

	/* Writes the decimal point and the fraction when the precision is not 0. */
	if (special == NULL && precision > 0) {
		monetary_text_append(number, radix, strlen(radix));
		monetary_text_append(number, fraction, fraction_length);
	}

	/* The scratch digits are no longer needed. */
	free(digits);

	/* A failed allocation while writing is a shortage of memory. */
	if (number->failed)
		return ENOMEM;

	/* Reports that the number was built. */
	return 0;
}

/*
 * Builds the text before and after the number for a positive or negative value.
 *
 * POSIX.1-2024 XSH strfmon, "Flags" and XSH localeconv: the currency symbol,
 * the sign and the spaces are placed by cs_precedes, sep_by_space and the
 * sign position of the locale, changed by the + ( and ! flags.  Returns 0,
 * EINVAL (the + flag with no sign in the locale) or ENOMEM.
 */
static int
monetary_affixes(
	const struct monetary_info *info,
	const struct monetary_spec *spec,
	int negative,
	struct monetary_text *prefix,
	struct monetary_text *suffix)
{
	const char *sign;
	const char *symbol;
	const char *pattern;
	size_t symbol_length;
	size_t sign_length;
	size_t kept_count;
	size_t emitted;
	size_t index;
	struct monetary_text *target;
	int cs_precedes;
	int sep_by_space;
	int sign_posn;
	int parenthesis;
	int both_signs_empty;
	char space;
	char kept[5];
	char piece;

	/* Takes the placement values of the sign the value has. */
	if (negative) {
		cs_precedes = info->n_cs_precedes;
		sep_by_space = info->n_sep_by_space;
		sign_posn = info->n_sign_posn;
		sign = info->negative_sign;
	} else {
		cs_precedes = info->p_cs_precedes;
		sep_by_space = info->p_sep_by_space;
		sign_posn = info->p_sign_posn;
		sign = info->positive_sign;
	}

	/* An unset symbol position is "before" and an unset space is "none" (zedBSD choices). */
	if (cs_precedes != 0) {
		cs_precedes = 1;
	}

	/* A space value other than 1 or 2 means no space. */
	if (sep_by_space != 1 && sep_by_space != 2) {
		sep_by_space = 0;
	}

	/*
	 * Chooses how the sign is shown.  With ( a negative value is wrapped
	 * in parentheses and a positive one has no sign; with + the signs of
	 * the locale are used and a position of 0 or unset is read as 1; with
	 * neither, a position of 0 means parentheses and an unset one is read
	 * as 1.  When the locale has no signs at all, a negative value gets
	 * "-" (XSH strfmon: the sign positions leave nothing to show it).
	 */
	parenthesis = 0;
	both_signs_empty = 0;
	if (info->positive_sign[0] == '\0' && info->negative_sign[0] == '\0') {
		both_signs_empty = 1;
	}

	/* Applies the flag that was given, or the locale's own style. */
	if (spec->parenthesis) {
		/* Only a negative amount is wrapped; no sign is written. */
		parenthesis = negative;
		sign = "";
		sign_posn = 1;
	} else if (spec->plus) {
		/* The locale must have a sign to show. */
		if (both_signs_empty)
			return EINVAL;

		/* A position that cannot be used is read as 1. */
		if (sign_posn == 0 || sign_posn == MONETARY_UNSET) {
			sign_posn = 1;
		}
	} else if (sign_posn == 0) {
		/* A position of 0 means the amount and the symbol are in parentheses. */
		parenthesis = 1;
		sign = "";
		sign_posn = 1;
	} else {
		/* An unset position is read as 1. */
		if (sign_posn == MONETARY_UNSET) {
			sign_posn = 1;
		}

		/* A locale with no signs still marks a negative amount. */
		if (negative && both_signs_empty) {
			sign = "-";
		}
	}

	/* A position outside 1 to 4 is read as 1 (a zedBSD choice). */
	if (sign_posn < 1 || sign_posn > 4) {
		sign_posn = 1;
	}

	/*
	 * Chooses the currency symbol.  With the ! flag there is none.  %n
	 * uses the local symbol and %i the international one; a four-byte
	 * international symbol is a three-letter code and a separator, and
	 * the separator is shown only when sep_by_space asks for a space.
	 */
	space = ' ';
	symbol = "";
	symbol_length = 0;
	if (spec->no_symbol) {
		symbol = "";
	} else if (spec->conversion == 'n') {
		symbol = info->currency_symbol;
		symbol_length = strlen(symbol);
	} else {
		symbol = info->int_curr_symbol;
		symbol_length = strlen(symbol);
		if (symbol_length == 4U && sep_by_space != 0) {
			space = symbol[3];
			symbol_length = 3U;
		}
	}

	/* Without a symbol there is nothing to put a space next to. */
	if (symbol_length == 0) {
		sep_by_space = 0;
	}

	/* Takes the order of the pieces from the table. */
	pattern = monetary_shapes[cs_precedes][sign_posn - 1][sep_by_space];
	sign_length = strlen(sign);

	/* Drops the pieces that are empty. */
	kept_count = 0;
	for (index = 0; pattern[index] != '\0'; index++) {
		/* An empty sign takes no place. */
		piece = pattern[index];
		if (piece == 'S' && sign_length == 0)
			continue;

		/* An empty symbol takes no place. */
		if (piece == 'C' && symbol_length == 0)
			continue;

		/* Keeps the piece. */
		kept[kept_count] = piece;
		kept_count++;
	}

	/* Opens the parentheses before everything else. */
	if (parenthesis) {
		monetary_text_append(prefix, "(", 1U);
	}

	/*
	 * Writes the pieces before the number into the prefix and the pieces
	 * after it into the suffix.  A space at the start or the end of the
	 * kept pieces is dropped.
	 */
	target = prefix;
	emitted = 0;
	for (index = 0; index < kept_count; index++) {
		piece = kept[index];
		if (piece == 'Q') {
			target = suffix;
			emitted++;
		} else if (piece == 'P') {
			if (emitted != 0 && index + 1U < kept_count) {
				monetary_text_append(target, &space, 1U);
				emitted++;
			}
		} else if (piece == 'S') {
			monetary_text_append(target, sign, sign_length);
			emitted++;
		} else {
			monetary_text_append(target, symbol, symbol_length);
			emitted++;
		}
	}

	/* Closes the parentheses after everything else. */
	if (parenthesis) {
		monetary_text_append(suffix, ")", 1U);
	}

	/* A failed allocation while writing is a shortage of memory. */
	if (prefix->failed || suffix->failed)
		return ENOMEM;

	/* Reports that the texts were built. */
	return 0;
}

/*
 * Converts one value into prefix, number and suffix, without the field width.
 *
 * POSIX.1-2024 XSH strfmon, "Left Precision": when a left precision is
 * given, the prefix and suffix of a positive and a negative value are
 * padded with spaces to the same lengths so the numbers of both line up.
 * Returns 0, EINVAL, E2BIG or ENOMEM.
 */
static int
monetary_convert(
	const struct monetary_info *info,
	const struct monetary_spec *spec,
	double value,
	size_t limit,
	struct monetary_text *result)
{
	struct monetary_text number;
	struct monetary_text prefix;
	struct monetary_text suffix;
	struct monetary_text other_prefix;
	struct monetary_text other_suffix;
	double magnitude;
	int negative;
	int aligned;
	int error;

	/* Splits the value into its sign and magnitude; -0.0 and NaN are not negative. */
	negative = 0;
	if (value < 0) {
		negative = 1;
		magnitude = -value;
	} else if (value == 0) {
		magnitude = 0.0;
	} else {
		magnitude = value;
	}

	/* Starts the parts empty so they can all be freed at the end. */
	monetary_text_init(&number);
	monetary_text_init(&prefix);
	monetary_text_init(&suffix);
	monetary_text_init(&other_prefix);
	monetary_text_init(&other_suffix);

	/* Builds the number. */
	aligned = 0;
	error = monetary_number_text(info, spec, magnitude, limit, &number, &aligned);

	/* Builds the text around the number for this value's sign. */
	if (error == 0) {
		error = monetary_affixes(info, spec, negative, &prefix, &suffix);
	}

	/* Builds the text around the number for the opposite sign, to line up with it. */
	if (error == 0 && aligned) {
		error = monetary_affixes(info, spec, !negative, &other_prefix, &other_suffix);
	}

	/* Pads this value's prefix and suffix to the longer of the two signs. */
	if (error == 0 && aligned) {
		monetary_text_pad(&prefix, other_prefix.length, 1);
		monetary_text_pad(&suffix, other_suffix.length, 0);
		if (prefix.failed || suffix.failed) {
			error = ENOMEM;
		}
	}

	/* Joins the prefix, the number and the suffix. */
	if (error == 0) {
		monetary_text_append(result, prefix.data, prefix.length);
		monetary_text_append(result, number.data, number.length);
		monetary_text_append(result, suffix.data, suffix.length);
		if (result->failed) {
			error = ENOMEM;
		}
	}

	/* Gives back the memory of the parts. */
	monetary_text_free(&number);
	monetary_text_free(&prefix);
	monetary_text_free(&suffix);
	monetary_text_free(&other_prefix);
	monetary_text_free(&other_suffix);

	/* Reports how the conversion went. */
	return error;
}

/*
 * Formats the conversions of a format string; the body of strfmon and strfmon_l.
 *
 * Plain bytes are copied, %% is a percent sign and every other conversion
 * takes one double from the arguments.  A maxsize above SSIZE_MAX is read as
 * SSIZE_MAX, because the result must be representable as the ssize_t return
 * value (the standard leaves that case implementation-defined).
 */
static ssize_t
monetary_format(
	char *s,
	size_t maxsize,
	locale_t locale,
	const char *format,
	va_list arguments)
{
	struct monetary_output output;
	struct monetary_info info;
	struct monetary_spec spec;
	struct monetary_text result;
	const char *cursor;
	size_t length;
	size_t padding;
	double value;
	int error;

	/* Starts the output, capping the size at what ssize_t can count. */
	output.buffer = s;
	output.size = maxsize;
	if (output.size > (size_t)SSIZE_MAX) {
		output.size = (size_t)SSIZE_MAX;
	}

	/* Nothing is written yet. */
	output.length = 0;

	/* Reads the format one byte at a time. */
	cursor = format;
	while (*cursor != '\0') {
		/* A plain byte is copied as it is. */
		if (*cursor != '%') {
			error = monetary_output_append(&output, cursor, 1U);
			if (error != 0) {
				errno = error;
				return -1;
			}

			/* Moves to the next byte of the format. */
			cursor++;
			continue;
		}

		/* The two bytes %% make one percent sign. */
		cursor++;
		if (*cursor == '%') {
			error = monetary_output_append(&output, "%", 1U);
			if (error != 0) {
				errno = error;
				return -1;
			}

			/* Moves past the second percent sign. */
			cursor++;
			continue;
		}

		/* Reads the specification of this conversion. */
		error = monetary_parse_spec(&cursor, &spec);
		if (error != 0) {
			errno = error;
			return -1;
		}

		/* Takes the value and the locale's monetary values. */
		value = va_arg(arguments, double);
		monetary_load(&info, locale);

		/* Converts the value. */
		monetary_text_init(&result);
		error = monetary_convert(&info, &spec, value, output.size, &result);
		if (error != 0) {
			monetary_text_free(&result);
			errno = error;
			return -1;
		}

		/* Works out the spaces that bring the conversion to the field width. */
		length = result.length;
		padding = 0;
		if ((size_t)spec.width > length) {
			padding = (size_t)spec.width - length;
		}

		/*
		 * Writes the spaces on the left, the conversion, and the spaces
		 * on the right when the - flag asks for left justification.
		 */
		error = 0;
		if (!spec.left_justify) {
			error = monetary_output_repeat(&output, ' ', padding);
		}

		/* The conversion itself. */
		if (error == 0) {
			error = monetary_output_append(&output, result.data, length);
		}

		/* The spaces after a left-justified conversion. */
		if (error == 0 && spec.left_justify) {
			error = monetary_output_repeat(&output, ' ', padding);
		}

		/* Gives back the conversion's text. */
		monetary_text_free(&result);
		if (error != 0) {
			errno = error;
			return -1;
		}
	}

	/* The terminating null byte must fit too. */
	if (output.length >= output.size) {
		errno = E2BIG;
		return -1;
	}

	/* Ends the string and reports its length. */
	output.buffer[output.length] = '\0';

	/* Reports the number of bytes stored. */
	return (ssize_t)output.length;
}
