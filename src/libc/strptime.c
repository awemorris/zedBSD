/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * strptime: reads a date and time from text under the control of a format.
 *
 * A conversion is a percent sign, any number of the flags 0 and +, an
 * optional field width, an optional E or O modifier and the conversion
 * character.  The flags and the modifiers are read and ignored.  The width is
 * the largest number of bytes the conversion reads, and a number takes its
 * sign into that count.  Without a width, a number reads the largest number
 * of characters the specification gives for it.
 *
 * The year, the century and the hour are settled once, after the whole
 * format has been read, because a two-digit year needs the century that may
 * come after it and a twelve-hour clock needs the AM or PM that may come
 * before or after it.
 *
 * Limits of this implementation:
 * - A negative century (%C with a minus sign) combines with a two-digit year
 *   as century * 100 - year, so that -1 and 05 mean the year -105.  The
 *   specification does not say what a negative century means.
 * - %Z accepts the two names of the local zone and any other run of
 *   letters; it does not know other zone names.
 */

#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

#include "strptime-internal.h"
#include "timezone-internal.h"

/*
 * The library's copy of the zone names is weak here, so that a build of this
 * file alone (the host test of strptime) falls back to tzset and tzname.
 */
#pragma weak __libc_timezone_names

/* The width a conversion without a limit may read. */
#define NO_LIMIT INT_MAX

/* A field width larger than this is held at this, so the width cannot overflow. */
#define WIDTH_CAP 10000

/* The year from which a two-digit year counts as 19xx rather than 20xx. */
#define PIVOT_YEAR 69

/* What a conversion's number is stored into. */
enum numeric_target {
	TARGET_NONE,
	TARGET_CENTURY,
	TARGET_YEAR2,
	TARGET_YEAR,
	TARGET_MONTH,
	TARGET_MDAY,
	TARGET_HOUR,
	TARGET_HOUR12,
	TARGET_MINUTE,
	TARGET_SECOND,
	TARGET_YDAY,
	TARGET_WDAY,
	TARGET_WDAY_MONDAY_FIRST
};

/* Where the year of the result came from, which decides how it is settled. */
enum year_source {
	YEAR_NONE,
	YEAR_FULL,
	YEAR_PARTS
};

/*
 * The state shared by one call of strptime and the nested formats it runs.
 *
 * It lives on the stack of the outermost call, and it holds what must be
 * settled after the whole format has been read.
 */
struct parse_state {
	unsigned flags;
	unsigned fields;
	int has_century;
	int century;
	int has_year2;
	int year2;
	int has_hour12;
	int hour12;
	int pm;
	int year_source;
};

/*
 * The rule of one conversion that reads a number.
 *
 * One entry stands for one conversion character: whether it takes a sign,
 * the range its value must lie in, the most characters it reads without a
 * field width, and where the value goes.
 */
struct numeric_rule {
	char conversion;
	int allow_sign;
	int minimum;
	int maximum;
	int characters;
	int target;
};

/*
 * The conversions that read a number, with the ranges of the specification.
 *
 * The characters of C and Y count the sign.  G has no limit on its length.
 */
static const struct numeric_rule numeric_rules[] = {
	{ 'C', 1, 0, 99, 2, TARGET_CENTURY },
	{ 'd', 0, 1, 31, 2, TARGET_MDAY },
	{ 'e', 0, 1, 31, 2, TARGET_MDAY },
	{ 'G', 1, 0, INT_MAX, NO_LIMIT, TARGET_NONE },
	{ 'g', 1, 0, 99, 2, TARGET_NONE },
	{ 'H', 0, 0, 23, 2, TARGET_HOUR },
	{ 'I', 0, 1, 12, 2, TARGET_HOUR12 },
	{ 'j', 0, 1, 366, 3, TARGET_YDAY },
	{ 'm', 0, 1, 12, 2, TARGET_MONTH },
	{ 'M', 0, 0, 59, 2, TARGET_MINUTE },
	{ 'S', 0, 0, 60, 2, TARGET_SECOND },
	{ 'U', 0, 0, 53, 2, TARGET_NONE },
	{ 'u', 0, 1, 7, 1, TARGET_WDAY_MONDAY_FIRST },
	{ 'V', 0, 1, 53, 2, TARGET_NONE },
	{ 'W', 0, 0, 53, 2, TARGET_NONE },
	{ 'w', 0, 0, 6, 1, TARGET_WDAY },
	{ 'Y', 1, 0, INT_MAX, 4, TARGET_YEAR },
	{ 'y', 1, 0, 99, 2, TARGET_YEAR2 }
};

/* The abbreviated month names of the POSIX locale. */
static const char *const short_months[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* The full month names of the POSIX locale. */
static const char *const long_months[12] = {
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December"
};

/* The abbreviated weekday names of the POSIX locale, Sunday first. */
static const char *const short_days[7] = {
	"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

/* The full weekday names of the POSIX locale, Sunday first. */
static const char *const long_days[7] = {
	"Sunday", "Monday", "Tuesday", "Wednesday",
	"Thursday", "Friday", "Saturday"
};

static const char *skip_space(const char *text);
static int ascii_lower(int character);
static int count_letters(const char *text, int limit);
static int match_name(const char *input, const char *name, int limit);
static const char *read_number(const char *input, int limit, int allow_sign, int minimum, int maximum, int *magnitude, int *negative);
static const struct numeric_rule *find_numeric_rule(int conversion);
static int store_number(struct parse_state *state, int target, int magnitude, int negative, struct tm *value);
static const char *parse_numeric(struct parse_state *state, const char *input, const struct numeric_rule *rule, int width, struct tm *value);
static const char *parse_name(const char *input, int limit, const char *const *short_names, const char *const *long_names, int count, int *index);
static const char *parse_percent(const char *input);
static const char *parse_weekday_name(struct parse_state *state, const char *input, int limit, struct tm *value);
static const char *parse_month_name(struct parse_state *state, const char *input, int limit, struct tm *value);
static const char *parse_meridian(struct parse_state *state, const char *input);
static const char *parse_epoch(struct parse_state *state, const char *input, int width, struct tm *value);
static const char *parse_zone_name(struct parse_state *state, const char *input, int width, struct tm *value);
static int match_zone_name(const char *input, const char *name, int limit);
static const char *parse_zone_offset(const char *input, int width, struct tm *value);
static const char *parse_iso_date(struct parse_state *state, const char *input, int width, struct tm *value);
static int read_conversion_head(const char **format, int *width);
static int match_ordinary(const struct parse_state *state, int wanted, int found);
static const char *parse_conversion(struct parse_state *state, const char *input, int conversion, int width, struct tm *value);
static const char *parse_format(struct parse_state *state, const char *input, const char *format, struct tm *value);
static void settle_result(struct parse_state *state, struct tm *value);

/*
 * Reads a date and time from text under the control of a format.
 *
 * The result is a pointer to the first byte of the input that was not read,
 * or NULL when the input does not match the format.
 */
char *
strptime(
	const char *restrict input,
	const char *restrict format,
	struct tm *restrict value)
{
	unsigned unused;
	char *end;

	/* Reads the input; the members that were set are not wanted here. */
	end = __libc_strptime_fields(input, format, value, &unused, 0);
	if (end == NULL)
		return NULL;

	/* Succeeded: the end of what was read. */
	return end;
}

/*
 * Reads a date and time and reports which members of the result it set.
 *
 * With STRPTIME_GETDATE, ordinary characters match in either case and white
 * space in the input is skipped before every item of the format and at the
 * end.
 */
char *
__libc_strptime_fields(
	const char *input,
	const char *format,
	struct tm *value,
	unsigned *fields,
	unsigned flags)
{
	struct parse_state state;
	const char *end;

	/* Starts with no member set. */
	if (fields != NULL)
		*fields = 0;

	/* Refuses a missing argument. */
	if (input == NULL || format == NULL || value == NULL)
		return NULL;

	/* Prepares the state that the nested formats share. */
	memset(&state, 0, sizeof(state));
	state.flags = flags;
	state.year_source = YEAR_NONE;

	/* Reads the input under the format. */
	end = parse_format(&state, input, format, value);
	if (end == NULL)
		return NULL;

	/* Combines the century, the year and the hour that were read apart. */
	settle_result(&state, value);

	/* Skips the white space that may trail the date for getdate. */
	if ((flags & STRPTIME_GETDATE) != 0)
		end = skip_space(end);

	/* Reports which members were set. */
	if (fields != NULL)
		*fields = state.fields;

	/* Succeeded: the end of what was read. */
	return (char *)end;
}

/* Skips white space of the POSIX locale. */
static const char *
skip_space(
	const char *text)
{
	/* Moves past every space, tab, newline, vertical tab, form feed and return. */
	while (*text == ' ' || (*text >= '\t' && *text <= '\r'))
		text++;

	/* The first byte that is not white space. */
	return text;
}

/* Converts an ASCII capital letter to lower case and leaves every other byte. */
static int
ascii_lower(
	int character)
{
	/* Shifts a capital letter into its lower-case place. */
	if (character >= 'A' && character <= 'Z')
		return character - 'A' + 'a';

	/* Not a capital letter. */
	return character;
}

/* Counts the ASCII letters at the start of text, at most limit of them. */
static int
count_letters(
	const char *text,
	int limit)
{
	int count;

	/* Counts the run of letters. */
	count = 0;
	while (count < limit &&
	       ((text[count] >= 'a' && text[count] <= 'z') ||
		(text[count] >= 'A' && text[count] <= 'Z')))
		count++;

	/* How many letters begin the text. */
	return count;
}

/*
 * Matches a name against the input without regard to case.
 *
 * It returns the length of the name when all of it matched within limit
 * bytes, and 0 when it did not.
 */
static int
match_name(
	const char *input,
	const char *name,
	int limit)
{
	int index;
	int input_character;
	int name_character;

	/* Compares the name with the input one letter at a time. */
	index = 0;
	while (name[index] != '\0') {
		/* A name longer than the width cannot match. */
		if (index >= limit)
			return 0;

		/* Compares the two letters without regard to case. */
		input_character = ascii_lower((unsigned char)input[index]);
		name_character = ascii_lower((unsigned char)name[index]);

		/* The input differs from the name here. */
		if (input_character != name_character)
			return 0;

		/* Moves on to the next letter of the name. */
		index++;
	}

	/* The whole name matched. */
	return index;
}

/*
 * Reads a decimal number of at most limit bytes, a sign included.
 *
 * The magnitude must lie between minimum and maximum.  A sign is read only
 * when allow_sign is set, and it is reported apart from the magnitude.
 */
static const char *
read_number(
	const char *input,
	int limit,
	int allow_sign,
	int minimum,
	int maximum,
	int *magnitude,
	int *negative)
{
	int remaining;
	int digits;
	int value;
	int digit;

	/* Reads the optional sign, which counts against the width. */
	remaining = limit;
	*negative = 0;
	if (allow_sign != 0 && remaining > 0 && (*input == '+' || *input == '-')) {
		if (*input == '-') {
			*negative = 1;
		}

		/* The sign byte is used up. */
		input++;
		remaining--;
	}

	/* Reads the digits, giving up as soon as the value passes the maximum. */
	digits = 0;
	value = 0;
	while (digits < remaining && *input >= '0' && *input <= '9') {
		digit = *input - '0';
		if (value > (maximum - digit) / 10)
			return NULL;

		/* Appends the digit to the value. */
		value = value * 10 + digit;
		input++;
		digits++;
	}

	/* A number needs a digit. */
	if (digits == 0)
		return NULL;

	/* The value is below the smallest the conversion accepts. */
	if (value < minimum)
		return NULL;

	/* Reports the magnitude of the number. */
	*magnitude = value;

	/* Succeeded: the first byte after the number. */
	return input;
}

/* Finds the rule of a conversion that reads a number, or NULL. */
static const struct numeric_rule *
find_numeric_rule(
	int conversion)
{
	size_t index;

	/* Searches the table of numeric conversions. */
	for (index = 0;
	     index < sizeof(numeric_rules) / sizeof(numeric_rules[0]);
	     index++) {
		if (numeric_rules[index].conversion == conversion)
			return &numeric_rules[index];
	}

	/* The conversion does not read a number. */
	return NULL;
}

/*
 * Stores a number into the result and records which member it set.
 *
 * It returns 0, or -1 when the value cannot be stored.
 */
static int
store_number(
	struct parse_state *state,
	int target,
	int magnitude,
	int negative,
	struct tm *value)
{
	int year;

	/* Stores the number where the conversion says. */
	switch (target) {
	case TARGET_CENTURY:
		state->has_century = 1;
		if (negative != 0) {
			state->century = -magnitude;
		} else {
			state->century = magnitude;
		}

		/* A century and a two-digit year are combined at the end. */
		state->year_source = YEAR_PARTS;
		state->fields |= STRPTIME_SET_YEAR;
		break;
	case TARGET_YEAR2:
		/* The sign of a two-digit year is permitted but means nothing. */
		state->has_year2 = 1;
		state->year2 = magnitude;
		state->year_source = YEAR_PARTS;
		state->fields |= STRPTIME_SET_YEAR;
		break;
	case TARGET_YEAR:
		if (negative != 0) {
			year = -magnitude;
		} else {
			year = magnitude;
		}

		/* The year minus 1900 must fit in an int. */
		if (year < INT_MIN + 1900)
			return -1;

		/* Stores the year as the structure counts it, from 1900. */
		value->tm_year = year - 1900;
		state->year_source = YEAR_FULL;
		state->fields |= STRPTIME_SET_YEAR;
		break;
	case TARGET_MONTH:
		value->tm_mon = magnitude - 1;
		state->fields |= STRPTIME_SET_MONTH;
		break;
	case TARGET_MDAY:
		value->tm_mday = magnitude;
		state->fields |= STRPTIME_SET_MDAY;
		break;
	case TARGET_HOUR:
		value->tm_hour = magnitude;
		state->fields |= STRPTIME_SET_HOUR;
		break;
	case TARGET_HOUR12:
		state->has_hour12 = 1;
		state->hour12 = magnitude;
		state->fields |= STRPTIME_SET_HOUR;
		break;
	case TARGET_MINUTE:
		value->tm_min = magnitude;
		state->fields |= STRPTIME_SET_MINUTE;
		break;
	case TARGET_SECOND:
		value->tm_sec = magnitude;
		state->fields |= STRPTIME_SET_SECOND;
		break;
	case TARGET_YDAY:
		value->tm_yday = magnitude - 1;
		state->fields |= STRPTIME_SET_YDAY;
		break;
	case TARGET_WDAY:
		value->tm_wday = magnitude;
		state->fields |= STRPTIME_SET_WDAY;
		break;
	case TARGET_WDAY_MONDAY_FIRST:
		/* Monday is 1 and Sunday is 7, and the structure counts Sunday as 0. */
		value->tm_wday = magnitude % 7;
		state->fields |= STRPTIME_SET_WDAY;
		break;
	default:
		/* The number is read for its syntax only. */
		break;
	}

	/* Succeeded: the number is stored. */
	return 0;
}

/* Reads one numeric conversion and stores its value. */
static const char *
parse_numeric(
	struct parse_state *state,
	const char *input,
	const struct numeric_rule *rule,
	int width,
	struct tm *value)
{
	const char *next;
	int limit;
	int magnitude;
	int negative;
	int stored;

	/* A width replaces the most bytes the conversion would read. */
	limit = rule->characters;
	if (width > 0)
		limit = width;

	/* %d and %e take the blanks that pad a one-digit day. */
	if (rule->conversion == 'd' || rule->conversion == 'e') {
		while (*input == ' ')
			input++;
	}

	/* Reads the number. */
	next = read_number(input, limit, rule->allow_sign, rule->minimum,
			   rule->maximum, &magnitude, &negative);
	if (next == NULL)
		return NULL;

	/* Stores the number into the result. */
	stored = store_number(state, rule->target, magnitude, negative, value);
	if (stored != 0)
		return NULL;

	/* Succeeded: the first byte after the number. */
	return next;
}

/* Reads a month or weekday name, long names before short ones. */
static const char *
parse_name(
	const char *input,
	int limit,
	const char *const *short_names,
	const char *const *long_names,
	int count,
	int *index)
{
	int position;
	int length;

	/* Tries the long and the short name of each entry in turn. */
	for (position = 0;
	     position < count;
	     position++) {
		length = match_name(input, long_names[position], limit);
		if (length > 0) {
			*index = position;
			return input + length;
		}

		/* Tries the short name when the long one did not match. */
		length = match_name(input, short_names[position], limit);
		if (length > 0) {
			*index = position;
			return input + length;
		}
	}

	/* No name matched. */
	return NULL;
}

/* Reads a percent sign. */
static const char *
parse_percent(
	const char *input)
{
	/* The input does not have the percent sign. */
	if (*input != '%')
		return NULL;

	/* Succeeded: the first byte after the percent sign. */
	return input + 1;
}

/* Reads a weekday name and sets tm_wday from it. */
static const char *
parse_weekday_name(
	struct parse_state *state,
	const char *input,
	int limit,
	struct tm *value)
{
	const char *next;
	int index;

	/* Reads the name, the long ones first. */
	next = parse_name(input, limit, short_days, long_days, 7, &index);
	if (next == NULL)
		return NULL;

	/* Stores the weekday, Sunday being 0. */
	value->tm_wday = index;
	state->fields |= STRPTIME_SET_WDAY;

	/* Succeeded: the first byte after the name. */
	return next;
}

/* Reads a month name and sets tm_mon from it. */
static const char *
parse_month_name(
	struct parse_state *state,
	const char *input,
	int limit,
	struct tm *value)
{
	const char *next;
	int index;

	/* Reads the name, the long ones first. */
	next = parse_name(input, limit, short_months, long_months, 12, &index);
	if (next == NULL)
		return NULL;

	/* Stores the month, January being 0. */
	value->tm_mon = index;
	state->fields |= STRPTIME_SET_MONTH;

	/* Succeeded: the first byte after the name. */
	return next;
}

/* Reads AM or PM without regard to case. */
static const char *
parse_meridian(
	struct parse_state *state,
	const char *input)
{
	int length;

	/* Tries AM. */
	length = match_name(input, "AM", NO_LIMIT);
	if (length > 0) {
		state->pm = 0;
		return input + length;
	}

	/* Tries PM. */
	length = match_name(input, "PM", NO_LIMIT);
	if (length > 0) {
		state->pm = 1;
		return input + length;
	}

	/* Neither matched. */
	return NULL;
}

/*
 * Reads the seconds since the Epoch and breaks them down in local time.
 *
 * The specification lets this conversion change any member of the result.
 */
static const char *
parse_epoch(
	struct parse_state *state,
	const char *input,
	int width,
	struct tm *value)
{
	unsigned long long seconds;
	unsigned long long largest;
	unsigned long long digit;
	time_t moment;
	struct tm *broken;
	int limit;
	int digits;

	/* The largest value a signed time_t holds. */
	largest = (1ULL << (sizeof(time_t) * CHAR_BIT - 1)) - 1;

	/* Takes the width as the most digits to read. */
	if (width > 0) {
		limit = width;
	} else {
		limit = NO_LIMIT;
	}

	/* Reads the digits, none of them signed, as far as time_t holds them. */
	seconds = 0;
	digits = 0;
	while (digits < limit && *input >= '0' && *input <= '9') {
		digit = (unsigned long long)(*input - '0');
		if (seconds > (largest - digit) / 10)
			return NULL;

		/* Appends the digit to the number of seconds. */
		seconds = seconds * 10 + digit;
		input++;
		digits++;
	}

	/* A number needs a digit. */
	if (digits == 0)
		return NULL;

	/* Breaks the time down in local time, setting every member. */
	moment = (time_t)seconds;
	broken = localtime_r(&moment, value);
	if (broken == NULL)
		return NULL;

	/* The other conversions have nothing left to settle. */
	state->year_source = YEAR_NONE;
	state->has_hour12 = 0;
	state->fields |= STRPTIME_SET_YEAR | STRPTIME_SET_MONTH |
			 STRPTIME_SET_MDAY | STRPTIME_SET_WDAY |
			 STRPTIME_SET_HOUR | STRPTIME_SET_MINUTE |
			 STRPTIME_SET_SECOND | STRPTIME_SET_ZONE |
			 STRPTIME_SET_YDAY;

	/* Succeeded: the first byte after the number. */
	return input;
}

/*
 * Matches the name of a time zone as a whole word.
 *
 * It returns the length of the name, or 0 when the input does not start with
 * it, or when more letters follow the name within the width.
 */
static int
match_zone_name(
	const char *input,
	const char *name,
	int limit)
{
	size_t length;
	int different;
	int more_letters;

	/* An empty name cannot be matched. */
	length = strlen(name);
	if (length == 0)
		return 0;

	/* The name must fit in the width. */
	if (length > (size_t)limit)
		return 0;

	/* The input must start with the name. */
	different = strncmp(input, name, length);
	if (different != 0)
		return 0;

	/* The name must not be the front of a longer word. */
	if (length < (size_t)limit) {
		more_letters = count_letters(input + length, 1);
		if (more_letters != 0)
			return 0;
	}

	/* The whole name matched. */
	return (int)length;
}

/*
 * Reads a time zone name and sets tm_isdst from it.
 *
 * The daylight name of the local zone sets it to 1 and the standard name to
 * 0.  A run of letters that is neither leaves it alone and is recorded as an
 * unknown zone.
 */
static const char *
parse_zone_name(
	struct parse_state *state,
	const char *input,
	int width,
	struct tm *value)
{
	const char *standard;
	const char *daylight;
	char standard_copy[16];
	char daylight_copy[16];
	int limit;
	int length;
	int different;

	/*
	 * Reads the zone names of the current time zone, as a copy made under
	 * the lock of tzset when the library provides it.
	 */
	if (__libc_timezone_names != NULL) {
		__libc_timezone_names(standard_copy, daylight_copy,
				      sizeof(standard_copy));
		standard = standard_copy;
		daylight = daylight_copy;
	} else {
		tzset();
		standard = tzname[0];
		daylight = tzname[1];
	}
	limit = NO_LIMIT;
	if (width > 0)
		limit = width;

	/* Tries the daylight name, when it differs from the standard one. */
	if (standard != NULL && daylight != NULL) {
		different = strcmp(standard, daylight);
		if (different != 0) {
			length = match_zone_name(input, daylight, limit);
			if (length > 0) {
				value->tm_isdst = 1;
				state->fields |= STRPTIME_SET_ZONE;
				return input + length;
			}
		}
	}

	/* Tries the standard name. */
	if (standard != NULL) {
		length = match_zone_name(input, standard, limit);
		if (length > 0) {
			value->tm_isdst = 0;
			state->fields |= STRPTIME_SET_ZONE;
			return input + length;
		}
	}

	/* Accepts any other run of letters as a zone this system does not know. */
	length = count_letters(input, limit);
	if (length == 0)
		return NULL;

	/* Records that the name is not one this system knows. */
	state->fields |= STRPTIME_UNKNOWN_ZONE;

	/* Succeeded: the first byte after the name. */
	return input + length;
}

/* Reads an offset from UTC written as a sign and four digits, hhmm. */
static const char *
parse_zone_offset(
	const char *input,
	int width,
	struct tm *value)
{
	const char *digits;
	long hours;
	long minutes;
	long offset;
	int index;

	/* The offset is five bytes long, so a narrower width cannot hold it. */
	if (width > 0 && width < 5)
		return NULL;

	/* The sign is required. */
	if (input[0] != '+' && input[0] != '-')
		return NULL;

	/* Reads the four digits. */
	digits = input + 1;
	for (index = 0;
	     index < 4;
	     index++) {
		if (digits[index] < '0' || digits[index] > '9')
			return NULL;
	}

	/* Reads the hours and the minutes from the four digits. */
	hours = (digits[0] - '0') * 10 + (digits[1] - '0');
	minutes = (digits[2] - '0') * 10 + (digits[3] - '0');

	/* The hours run from 0 to 23 and the minutes from 0 to 59. */
	if (hours > 23 || minutes > 59)
		return NULL;

	/* Stores the offset in seconds, east of UTC being positive. */
	offset = hours * 3600 + minutes * 60;
	if (input[0] == '-') {
		value->tm_gmtoff = -offset;
	} else {
		value->tm_gmtoff = offset;
	}

	/* Succeeded: the first byte after the offset. */
	return input + 5;
}

/*
 * Reads %F, which is %Y-%m-%d.
 *
 * A width counts the bytes of the three numbers and the two hyphens
 * together, and the year may run as long as the width leaves room for.
 */
static const char *
parse_iso_date(
	struct parse_state *state,
	const char *input,
	int width,
	struct tm *value)
{
	static const char order[] = "Y-m-d";
	const char *next;
	int remaining;
	int position;
	int part_width;

	/* The year may be as long as the width allows. */
	if (width > 0) {
		remaining = width;
	} else {
		remaining = NO_LIMIT;
	}

	/* Reads the year, the month and the day, with a hyphen between each. */
	for (position = 0;
	     order[position] != '\0';
	     position++) {
		/* There is no room left for what the format still needs. */
		if (remaining <= 0)
			return NULL;

		/* A hyphen separates the numbers; a number is a conversion. */
		if (order[position] == '-') {
			if (*input != '-') {
				return NULL;
			}

			/* The hyphen is used up. */
			next = input + 1;
		} else {
			/* The month and the day read two digits at most. */
			part_width = remaining;
			if (order[position] != 'Y' && remaining > 2) {
				part_width = 0;
			}

			/* Reads the number as the conversion of that letter. */
			next = parse_conversion(state, input, order[position],
						part_width, value);
			if (next == NULL) {
				return NULL;
			}
		}

		/* Takes what was read out of the width that is left. */
		if (remaining != NO_LIMIT) {
			remaining -= (int)(next - input);
		}

		/* Moves on to what the next part reads. */
		input = next;
	}

	/* Succeeded: the first byte after the date. */
	return input;
}

/*
 * Reads one conversion.
 *
 * It returns the first byte after what the conversion read, or NULL when the
 * input does not fit it.
 */
static const char *
parse_conversion(
	struct parse_state *state,
	const char *input,
	int conversion,
	int width,
	struct tm *value)
{
	const struct numeric_rule *rule;
	const char *next;
	int limit;

	/* A conversion that reads a number is described by its rule. */
	rule = find_numeric_rule(conversion);
	if (rule != NULL) {
		next = parse_numeric(state, input, rule, width, value);
		if (next == NULL)
			return NULL;

		/* Succeeded: the number was read. */
		return next;
	}

	/* Takes the width as the most bytes a name may use. */
	if (width > 0) {
		limit = width;
	} else {
		limit = NO_LIMIT;
	}

	/* Reads the other conversions. */
	next = NULL;
	switch (conversion) {
	case '%':
		next = parse_percent(input);
		break;
	case 'n':
	case 't':
		next = skip_space(input);
		break;
	case 'a':
	case 'A':
		next = parse_weekday_name(state, input, limit, value);
		break;
	case 'b':
	case 'B':
	case 'h':
		next = parse_month_name(state, input, limit, value);
		break;
	case 'p':
		next = parse_meridian(state, input);
		break;
	case 's':
		next = parse_epoch(state, input, width, value);
		break;
	case 'Z':
		next = parse_zone_name(state, input, width, value);
		break;
	case 'z':
		next = parse_zone_offset(input, width, value);
		break;
	case 'F':
		next = parse_iso_date(state, input, width, value);
		break;
	case 'D':
	case 'x':
		next = parse_format(state, input, "%m/%d/%y", value);
		break;
	case 'R':
		next = parse_format(state, input, "%H:%M", value);
		break;
	case 'T':
	case 'X':
		next = parse_format(state, input, "%H:%M:%S", value);
		break;
	case 'r':
		next = parse_format(state, input, "%I:%M:%S %p", value);
		break;
	case 'c':
		next = parse_format(state, input, "%a %b %e %H:%M:%S %Y", value);
		break;
	default:
		/* A conversion this function does not know. */
		break;
	}

	/* The input does not fit the conversion. */
	if (next == NULL)
		return NULL;

	/* Succeeded: the first byte after the conversion. */
	return next;
}

/*
 * Reads the head of a conversion: its flags, width and modifier.
 *
 * format points just after the percent sign.  It is moved past the head and
 * the conversion character, which is returned, or 0 when the format ends
 * inside the conversion.
 */
static int
read_conversion_head(
	const char **format,
	int *width)
{
	const char *cursor;
	int conversion;

	/* Skips the flags, which change nothing here. */
	cursor = *format;
	while (*cursor == '0' || *cursor == '+') {
		cursor++;
	}

	/* Reads the field width, a run of decimal digits. */
	*width = 0;
	while (*cursor >= '0' && *cursor <= '9') {
		if (*width < WIDTH_CAP) {
			*width = *width * 10 + (*cursor - '0');
		}

		/* Moves on to the next digit of the width. */
		cursor++;
	}

	/* Skips the E or O modifier, which names the locale's alternative. */
	if (*cursor == 'E' || *cursor == 'O') {
		cursor++;
	}

	/* A format cannot end inside a conversion. */
	conversion = (unsigned char)*cursor;
	if (conversion == '\0')
		return 0;

	/* Moves the caller past the conversion character. */
	*format = cursor + 1;

	/* Succeeded: the conversion character. */
	return conversion;
}

/*
 * Matches one ordinary character of the format against the input.
 *
 * Ordinary characters match as they are; getdate takes either case.  It
 * returns 0 when they match and -1 when they do not.
 */
static int
match_ordinary(
	const struct parse_state *state,
	int wanted,
	int found)
{
	/* getdate takes either case for an ordinary letter. */
	if ((state->flags & STRPTIME_GETDATE) != 0) {
		wanted = ascii_lower(wanted);
		found = ascii_lower(found);
	}

	/* The input has a different character. */
	if (wanted != found)
		return -1;

	/* Succeeded: the character matched. */
	return 0;
}

/*
 * Reads the input under a format, which may be a nested one.
 *
 * It does not settle the year and the hour; the outermost call does that.
 */
static const char *
parse_format(
	struct parse_state *state,
	const char *input,
	const char *format,
	struct tm *value)
{
	const char *next;
	int width;
	int conversion;
	int matched;

	/* Walks the format one item at a time. */
	while (*format != '\0') {
		/* getdate skips the blanks that come before any item. */
		if ((state->flags & STRPTIME_GETDATE) != 0)
			input = skip_space(input);

		/* White space in the format matches any amount of it in the input. */
		next = skip_space(format);
		if (next != format) {
			format = next;
			input = skip_space(input);
			continue;
		}

		/* An ordinary character matches itself. */
		if (*format != '%') {
			matched = match_ordinary(state, (unsigned char)*format,
						 (unsigned char)*input);
			if (matched != 0)
				return NULL;

			/* Moves past the character in both strings. */
			format++;
			input++;
			continue;
		}

		/* Reads the flags, the width and the modifier of a conversion. */
		format++;
		conversion = read_conversion_head(&format, &width);
		if (conversion == 0)
			return NULL;

		/* Reads the conversion from the input. */
		next = parse_conversion(state, input, conversion, width, value);
		if (next == NULL)
			return NULL;

		/* Moves on to what the conversion left unread. */
		input = next;
	}

	/* Succeeded: the first byte of the input the format did not use. */
	return input;
}

/*
 * Combines the pieces of the year and of the hour that were read apart.
 *
 * The last conversion that wrote a year wins.  A full year is already in
 * place.  A two-digit year and a century are combined, and a two-digit year
 * alone takes 19xx from 69 up and 20xx below.  A twelve-hour clock becomes a
 * twenty-four-hour one with the AM or PM that was read, AM when none was.
 */
static void
settle_result(
	struct parse_state *state,
	struct tm *value)
{
	int year;
	int hour;

	/* Settles a year that was read as a century or as two digits. */
	if (state->year_source == YEAR_PARTS) {
		if (state->has_year2 == 0) {
			/* A century alone is the first year of that century. */
			year = state->century * 100;
		} else if (state->has_century != 0 && state->century < 0) {
			year = state->century * 100 - state->year2;
		} else if (state->has_century != 0) {
			year = state->century * 100 + state->year2;
		} else if (state->year2 >= PIVOT_YEAR) {
			year = 1900 + state->year2;
		} else {
			year = 2000 + state->year2;
		}

		/* Stores the year as the structure counts it, from 1900. */
		value->tm_year = year - 1900;
	}

	/* Settles the hour of a twelve-hour clock. */
	if (state->has_hour12 != 0) {
		hour = state->hour12 % 12;
		if (state->pm != 0) {
			hour += 12;
		}

		/* Stores the hour of the twenty-four-hour clock. */
		value->tm_hour = hour;
	}
}
