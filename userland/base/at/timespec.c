/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the times the at command accepts.
 *
 * A timespec follows the grammar of POSIX.1-2024 at, OPERANDS: a time, an
 * optional date and an optional increment, or "now" with an optional
 * increment.  The operands are cut into tokens first (numbers, words,
 * colons, commas and plus signs, the longest possible token at each point,
 * white space delimiting), and a small recursive descent parser then reads
 * the tokens, one function to a rule of the grammar.  The parser only fills
 * in a request; a separate step turns the request into a time_t, so that
 * what the words mean is not mixed with how they are read.
 *
 * The date and time are in the time zone of the caller (TZ), unless the
 * time names UTC.  Calendar arithmetic goes through struct tm and mktime,
 * and through a small day count of our own for UTC, because POSIX has no
 * timegm.
 */

#include "userland/base/at/timespec.h"

#include <string.h>

/* The most tokens a timespec may have; a longer one is not a timespec. */
#define AT_TOKEN_MAX 32

/* The longest word, with its end, that a token holds. */
#define AT_WORD_MAX 16

/* The most digits a number token may have, so that its value fits a long. */
#define AT_DIGITS_MAX 9

/* The largest increment count accepted, so that adding it to a field cannot overflow. */
#define AT_INCREMENT_MAX 1000000

/* The earliest and latest year a date may name. */
#define AT_YEAR_MIN 1970
#define AT_YEAR_MAX 9999

/* The number of days from 0001-01-01 to 1970-01-01 in the Gregorian calendar. */
#define AT_DAYS_TO_EPOCH 719162

/* What a token is. */
enum at_token_kind {
	AT_TOKEN_END,
	AT_TOKEN_NUMBER,
	AT_TOKEN_WORD,
	AT_TOKEN_COLON,
	AT_TOKEN_COMMA,
	AT_TOKEN_PLUS
};

/* How a request names the day. */
enum at_date_kind {
	AT_DATE_NONE,
	AT_DATE_TODAY,
	AT_DATE_TOMORROW,
	AT_DATE_WEEKDAY,
	AT_DATE_MONTH
};

/* The units an increment counts, in the order of at_period_names. */
enum at_period {
	AT_PERIOD_MINUTE,
	AT_PERIOD_HOUR,
	AT_PERIOD_DAY,
	AT_PERIOD_WEEK,
	AT_PERIOD_MONTH,
	AT_PERIOD_YEAR
};

/*
 * One piece of the timespec text.
 *
 * A number keeps its value and how many digits it was written with, because
 * "0815" is a time and "8" an hour.  A word is kept in lower case, so that
 * names match without regard to case.
 */
struct at_token {
	int kind;
	long value;
	int digits;
	char word[AT_WORD_MAX];
};

/*
 * The tokens of one timespec and where the parser is in them.
 *
 * The array has room for an end token after the last real one, so the parser
 * can always look at the current token.
 */
struct at_parser {
	struct at_token tokens[AT_TOKEN_MAX + 1];
	int count;
	int position;
};

/*
 * What a timespec asks for, as it was written.
 *
 * Nothing in it is resolved against the clock: the day is a kind and its
 * parts, and the increment is a count and a unit.  A field that was not
 * written holds its quiet value (AT_DATE_NONE, no increment).
 */
struct at_request {
	int is_now;
	int hour;
	int minute;
	int utc;
	int date_kind;
	int month;
	int day;
	int year;
	int weekday;
	int has_increment;
	long increment_count;
	int increment_period;
};

/* The names of the months, whose first three letters are their short names. */
static const char *const at_month_names[12] = {
	"january", "february", "march", "april", "may", "june",
	"july", "august", "september", "october", "november", "december"
};

/* The names of the days of the week, from Sunday, with the same short names. */
static const char *const at_weekday_names[7] = {
	"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"
};

/* The singular names of the increment units, in the order of enum at_period. */
static const char *const at_period_names[6] = {
	"minute", "hour", "day", "week", "month", "year"
};

/* The days in each month of a common year. */
static const int at_month_days[12] = {
	31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

/* The days of a common year before the first of each month. */
static const int at_days_before_month[12] = {
	0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
};

static int tokenize(const char *text, struct at_parser *parser);
static int scan_number(const char *cursor, struct at_token *token);
static int scan_word(const char *cursor, struct at_token *token);
static const struct at_token *token_current(const struct at_parser *parser);
static void token_advance(struct at_parser *parser);
static int token_is_word(const struct at_token *token, const char *word);
static int name_index(const char *word, const char *const *names, int count);
static int parse_timespec(struct at_parser *parser, struct at_request *request);
static int parse_time(struct at_parser *parser, struct at_request *request);
static int parse_clock(struct at_parser *parser, struct at_request *request);
static int parse_date(struct at_parser *parser, struct at_request *request);
static int parse_month_date(struct at_parser *parser, struct at_request *request);
static int parse_increment(struct at_parser *parser, struct at_request *request);
static int parse_period(struct at_parser *parser, struct at_request *request);
static int is_leap_year(int year);
static int days_in_month(int year, int month);
static long long days_from_epoch(int year, int month);
static int fields_to_time(const struct tm *fields, int utc, time_t *when);
static int resolve_request(const struct at_request *request, time_t now, time_t *when);
static int resolve_month_date(const struct at_request *request, const struct tm *base, time_t now, struct tm *target);
static void add_increment(const struct at_request *request, struct tm *target);
static int read_digits(const char *text, int count, int *value);

/*
 * Parses the timespec operands joined by spaces into a time_t.
 *
 * The text is the operands of at, in order, with a space between them.  The
 * time is read against now, in the time zone of TZ or in UTC when the text
 * says so.  Returns 0 and the time in *when, or -1 when the text is not a
 * timespec.
 */
int
at_timespec_parse(
	const char *text,
	time_t now,
	time_t *when)
{
	struct at_parser parser;
	struct at_request request;
	int status;

	/* Makes the time zone of TZ current for the local time functions. */
	tzset();

	/* Cuts the text into tokens. */
	status = tokenize(text, &parser);
	if (status != 0)
		return -1;

	/* Reads the tokens into a request. */
	memset(&request, 0, sizeof(request));
	status = parse_timespec(&parser, &request);
	if (status != 0)
		return -1;

	/* Resolves the request against the clock. */
	status = resolve_request(&request, now, when);
	if (status != 0)
		return -1;

	/* Succeeded: *when is the time the text names. */
	return 0;
}

/*
 * Parses a touch -t time argument into a time_t.
 *
 * The form is [[CC]YY]MMDDhhmm[.SS] in local time.  Eight digits mean the
 * year of now, ten a two-digit year (69 to 99 are 1969 to 1999, 00 to 68 are
 * 2000 to 2068) and twelve a four-digit year.  Returns 0 and the time in
 * *when, or -1 when the text is not of that form or names a day that does
 * not exist.
 */
int
at_touch_time_parse(
	const char *text,
	time_t now,
	time_t *when)
{
	struct tm fields;
	struct tm *local;
	size_t length;
	int digits;
	int offset;
	int year;
	int month;
	int month_days;
	int day;
	int hour;
	int minute;
	int second;
	int status;
	time_t result;

	/* Makes the time zone of TZ current for the local time functions. */
	tzset();

	/* Splits off the optional seconds, which follow a period. */
	length = strlen(text);
	digits = (int)length;
	second = 0;
	if (length > 3 && text[length - 3] == '.') {
		status = read_digits(text + length - 2, 2, &second);
		if (status != 0)
			return -1;

		/* Drops the seconds from the digits that remain. */
		digits = (int)length - 3;
	}

	/* Refuses a number of digits that is not a whole date and time. */
	if (digits != 8 && digits != 10 && digits != 12)
		return -1;

	/* Reads the year, which is the current one when it is left out. */
	offset = digits - 8;
	if (digits == 8) {
		local = localtime_r(&now, &fields);
		if (local == NULL)
			return -1;

		/* Takes the year of the clock. */
		year = fields.tm_year + 1900;
	} else if (digits == 10) {
		status = read_digits(text, 2, &year);
		if (status != 0)
			return -1;

		/* Reads 69 to 99 as 1969 to 1999 and 00 to 68 as 2000 to 2068. */
		if (year >= 69)
			year += 1900;
		else
			year += 2000;
	} else {
		status = read_digits(text, 4, &year);
		if (status != 0)
			return -1;
	}

	/* Reads the month. */
	status = read_digits(text + offset, 2, &month);
	if (status != 0)
		return -1;

	/* Reads the day. */
	status = read_digits(text + offset + 2, 2, &day);
	if (status != 0)
		return -1;

	/* Reads the hour. */
	status = read_digits(text + offset + 4, 2, &hour);
	if (status != 0)
		return -1;

	/* Reads the minute. */
	status = read_digits(text + offset + 6, 2, &minute);
	if (status != 0)
		return -1;

	/* Refuses a month outside its range. */
	if (month < 1 || month > 12)
		return -1;

	/* Refuses a day the month does not have. */
	month_days = days_in_month(year, month - 1);
	if (day < 1 || day > month_days)
		return -1;

	/* Refuses an hour, minute or second outside its range. */
	if (hour > 23 || minute > 59 || second > 60)
		return -1;

	/* Builds the local time the fields name. */
	memset(&fields, 0, sizeof(fields));
	fields.tm_year = year - 1900;
	fields.tm_mon = month - 1;
	fields.tm_mday = day;
	fields.tm_hour = hour;
	fields.tm_min = minute;
	fields.tm_sec = second;
	status = fields_to_time(&fields, 0, &result);
	if (status != 0)
		return -1;

	/* Succeeded: *when is the time the fields name in the local zone. */
	*when = result;
	return 0;
}

/* Cuts a timespec into tokens, ending them with an end token. */
static int
tokenize(
	const char *text,
	struct at_parser *parser)
{
	const char *cursor;
	struct at_token *token;
	char character;
	int used;

	/* Starts with no tokens. */
	parser->count = 0;
	parser->position = 0;

	/* Reads one token at a time until the text ends. */
	cursor = text;
	for (;;) {
		character = *cursor;
		if (character == '\0')
			break;

		/* White space only separates tokens. */
		if (character == ' ' || character == '\t' || character == '\n') {
			cursor++;
			continue;
		}

		/* Refuses a text with more tokens than a timespec can have. */
		if (parser->count >= AT_TOKEN_MAX)
			return -1;

		/* Makes the token empty before it is filled. */
		token = &parser->tokens[parser->count];
		memset(token, 0, sizeof(*token));

		/* Reads the longest token that starts at this character. */
		if (character >= '0' && character <= '9') {
			used = scan_number(cursor, token);
		} else if ((character >= 'a' && character <= 'z') ||
			   (character >= 'A' && character <= 'Z')) {
			used = scan_word(cursor, token);
		} else if (character == ':') {
			token->kind = AT_TOKEN_COLON;
			used = 1;
		} else if (character == ',') {
			token->kind = AT_TOKEN_COMMA;
			used = 1;
		} else if (character == '+') {
			token->kind = AT_TOKEN_PLUS;
			used = 1;
		} else {
			/* No token starts with any other character. */
			return -1;
		}

		/* Refuses a number or word that is too long. */
		if (used < 0)
			return -1;

		/* Moves past the token. */
		cursor += used;
		parser->count++;
	}

	/* Ends the tokens, so the parser always has a current one. */
	memset(&parser->tokens[parser->count], 0, sizeof(parser->tokens[parser->count]));
	parser->tokens[parser->count].kind = AT_TOKEN_END;

	/* Succeeded: the text is in tokens. */
	return 0;
}

/* Reads a run of digits as a number token; returns the characters used, or -1 when it is too long. */
static int
scan_number(
	const char *cursor,
	struct at_token *token)
{
	int used;
	long value;
	char character;

	/* Adds up the digits, counting them. */
	used = 0;
	value = 0;
	for (;;) {
		character = cursor[used];
		if (character < '0' || character > '9')
			break;

		/* Refuses a number with too many digits. */
		if (used >= AT_DIGITS_MAX)
			return -1;

		/* Adds the digit to the value. */
		value = value * 10 + (character - '0');
		used++;
	}

	/* Makes the number token. */
	token->kind = AT_TOKEN_NUMBER;
	token->value = value;
	token->digits = used;

	/* Succeeded: the number took this many characters. */
	return used;
}

/* Reads a run of letters as a word token in lower case; returns the characters used, or -1 when it is too long. */
static int
scan_word(
	const char *cursor,
	struct at_token *token)
{
	int used;
	char character;

	/* Copies the letters, folding upper case to lower. */
	used = 0;
	for (;;) {
		character = cursor[used];
		if (character >= 'A' && character <= 'Z')
			character = (char)(character - 'A' + 'a');

		/* Stops at a character that is not a letter. */
		if (character < 'a' || character > 'z')
			break;

		/* Refuses a word too long to be any name. */
		if (used >= AT_WORD_MAX - 1)
			return -1;

		/* Keeps the letter. */
		token->word[used] = character;
		used++;
	}

	/* Ends the word. */
	token->word[used] = '\0';

	/* Makes the word token. */
	token->kind = AT_TOKEN_WORD;

	/* Succeeded: the word took this many characters. */
	return used;
}

/* Gives the token the parser is looking at. */
static const struct at_token *
token_current(
	const struct at_parser *parser)
{
	/* The current token, which is the end token once the real ones are used. */
	return &parser->tokens[parser->position];
}

/* Moves the parser to the next token, but never past the end token. */
static void
token_advance(
	struct at_parser *parser)
{
	/* Stays on the end token once it is reached. */
	if (parser->position < parser->count)
		parser->position++;
}

/* Tells whether a token is the given word. */
static int
token_is_word(
	const struct at_token *token,
	const char *word)
{
	int different;

	/* Only a word token can be the word. */
	if (token->kind != AT_TOKEN_WORD)
		return 0;

	/* Compares the two, the token's being in lower case already. */
	different = strcmp(token->word, word);
	if (different != 0)
		return 0;

	/* Succeeded: the token is the word. */
	return 1;
}

/* Finds a word among names, whole or by its first three letters; returns its index, or -1. */
static int
name_index(
	const char *word,
	const char *const *names,
	int count)
{
	size_t length;
	int index;
	int same;

	/* Compares the word with each name in turn. */
	length = strlen(word);
	for (index = 0; index < count; index++) {
		same = strcmp(word, names[index]);
		if (same == 0)
			return index;

		/* The short name is the first three letters, and nothing between. */
		if (length == 3) {
			same = strncmp(word, names[index], 3);
			if (same == 0)
				return index;
		}
	}

	/* The word is none of the names. */
	return -1;
}

/* Reads a whole timespec: a time with an optional date and increment, or now with an optional increment. */
static int
parse_timespec(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	int is_now;
	int status;

	/* Reads "now", which takes only an increment. */
	token = token_current(parser);
	is_now = token_is_word(token, "now");
	if (is_now) {
		request->is_now = 1;
		token_advance(parser);
	} else {
		/* Reads the time, which has to come first. */
		status = parse_time(parser, request);
		if (status != 0)
			return -1;

		/* Reads the date, which may be left out. */
		status = parse_date(parser, request);
		if (status < 0)
			return -1;
	}

	/* Reads the increment, which may be left out. */
	status = parse_increment(parser, request);
	if (status < 0)
		return -1;

	/* Refuses anything that follows a complete timespec. */
	token = token_current(parser);
	if (token->kind != AT_TOKEN_END)
		return -1;

	/* Succeeded: the tokens form a timespec. */
	return 0;
}

/* Reads the time of day: noon, midnight, or a clock time. */
static int
parse_time(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	int is_noon;
	int is_midnight;
	int status;

	/* Reads noon, which is 12:00 and takes no zone. */
	token = token_current(parser);
	is_noon = token_is_word(token, "noon");
	if (is_noon) {
		request->hour = 12;
		request->minute = 0;
		token_advance(parser);
		return 0;
	}

	/* Reads midnight, which is 00:00 and takes no zone. */
	is_midnight = token_is_word(token, "midnight");
	if (is_midnight) {
		request->hour = 0;
		request->minute = 0;
		token_advance(parser);
		return 0;
	}

	/* Reads a clock time. */
	status = parse_clock(parser, request);
	if (status != 0)
		return -1;

	/* Succeeded: the request has a time of day. */
	return 0;
}

/*
 * Reads a clock time: one or two digits for an hour, four for hour and
 * minute, or hour, a colon and minute, then an optional AM or PM and an
 * optional zone name.  With AM or PM the hour is on the 12-hour clock.
 */
static int
parse_clock(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	int hour;
	int hour_digits;
	int minute;
	int is_am;
	int is_pm;
	int is_utc;
	int is_gmt;
	int is_zulu;

	/* Reads the first number, which is the hour or the hour and minute. */
	token = token_current(parser);
	if (token->kind != AT_TOKEN_NUMBER)
		return -1;

	/* Takes the number of digits the hour was written with, which tells an hour from an hour and minute. */
	hour_digits = token->digits;
	if (hour_digits == 1 || hour_digits == 2) {
		hour = (int)token->value;
		minute = 0;
	} else if (hour_digits == 4) {
		hour = (int)(token->value / 100);
		minute = (int)(token->value % 100);
	} else {
		return -1;
	}

	/* Moves past the number. */
	token_advance(parser);

	/* Reads the minute after a colon, which only a bare hour of one or two digits may have. */
	token = token_current(parser);
	if (token->kind == AT_TOKEN_COLON) {
		if (hour_digits == 4)
			return -1;

		/* Moves to the minute after the colon. */
		token_advance(parser);
		token = token_current(parser);
		if (token->kind != AT_TOKEN_NUMBER)
			return -1;

		/* Refuses a minute of more than two digits. */
		if (token->digits > 2)
			return -1;

		/* Takes the minute. */
		minute = (int)token->value;
		token_advance(parser);
	}

	/* Refuses a minute past 59. */
	if (minute > 59)
		return -1;

	/* Reads AM or PM, which turns the hour into one of the 12-hour clock. */
	token = token_current(parser);
	is_am = token_is_word(token, "am");
	is_pm = token_is_word(token, "pm");
	if (is_am || is_pm) {
		if (hour < 1 || hour > 12)
			return -1;

		/* Folds the 12-hour clock into 24 hours, where 12 am is 0 and 12 pm is 12. */
		hour = hour % 12;
		if (is_pm)
			hour += 12;

		/* Moves past the AM or PM. */
		token_advance(parser);
	} else if (hour > 23) {
		return -1;
	}

	/* Reads the zone name, of which UTC, GMT and Z are known and mean UTC. */
	token = token_current(parser);
	is_utc = token_is_word(token, "utc");
	is_gmt = token_is_word(token, "gmt");
	is_zulu = token_is_word(token, "z");
	if (is_utc || is_gmt || is_zulu) {
		request->utc = 1;
		token_advance(parser);
	}

	/* Succeeded: the request has the hour and minute. */
	request->hour = hour;
	request->minute = minute;
	return 0;
}

/* Reads the optional date; returns 0 when read, 1 when there is none, or -1 when it is malformed. */
static int
parse_date(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	int is_today;
	int is_tomorrow;
	int weekday;
	int month;
	int status;

	/* A date starts with a word. */
	token = token_current(parser);
	if (token->kind != AT_TOKEN_WORD)
		return 1;

	/* Reads today, which is the day of the clock. */
	is_today = token_is_word(token, "today");
	if (is_today) {
		request->date_kind = AT_DATE_TODAY;
		token_advance(parser);
		return 0;
	}

	/* Reads tomorrow, which is the day after. */
	is_tomorrow = token_is_word(token, "tomorrow");
	if (is_tomorrow) {
		request->date_kind = AT_DATE_TOMORROW;
		token_advance(parser);
		return 0;
	}

	/* Reads a day of the week. */
	weekday = name_index(token->word, at_weekday_names, 7);
	if (weekday >= 0) {
		request->date_kind = AT_DATE_WEEKDAY;
		request->weekday = weekday;
		token_advance(parser);
		return 0;
	}

	/* Reads a month, its day and the optional year. */
	month = name_index(token->word, at_month_names, 12);
	if (month >= 0) {
		request->month = month;
		status = parse_month_date(parser, request);
		if (status != 0)
			return -1;

		/* Succeeded: a date in a month is read. */
		return 0;
	}

	/* No date: the word belongs to what follows. */
	return 1;
}

/* Reads a month name, the day number after it and an optional comma and four-digit year. */
static int
parse_month_date(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;

	/* Moves past the month name, which the caller has recognized. */
	token_advance(parser);

	/* Reads the day number. */
	token = token_current(parser);
	if (token->kind != AT_TOKEN_NUMBER)
		return -1;

	/* Refuses a day number of more than two digits. */
	if (token->digits > 2)
		return -1;

	/* Refuses a day number that no month has. */
	if (token->value < 1 || token->value > 31)
		return -1;

	/* Takes the day number. */
	request->day = (int)token->value;
	token_advance(parser);

	/* Reads the year, which a comma introduces and which has four digits. */
	token = token_current(parser);
	if (token->kind == AT_TOKEN_COMMA) {
		token_advance(parser);
		token = token_current(parser);
		if (token->kind != AT_TOKEN_NUMBER)
			return -1;

		/* Refuses a year that is not written with four digits. */
		if (token->digits != 4)
			return -1;

		/* Refuses a year before the epoch or after 9999. */
		if (token->value < AT_YEAR_MIN || token->value > AT_YEAR_MAX)
			return -1;

		/* Takes the year. */
		request->year = (int)token->value;
		token_advance(parser);
	}

	/* Succeeded: the request has a date in a month. */
	request->date_kind = AT_DATE_MONTH;
	return 0;
}

/* Reads the optional increment; returns 0 when read, 1 when there is none, or -1 when it is malformed. */
static int
parse_increment(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	int is_next;
	int status;

	/* Reads a plus sign and a count. */
	token = token_current(parser);
	if (token->kind == AT_TOKEN_PLUS) {
		token_advance(parser);
		token = token_current(parser);
		if (token->kind != AT_TOKEN_NUMBER)
			return -1;

		/* Refuses a count too large to add to a field. */
		if (token->value > AT_INCREMENT_MAX)
			return -1;

		/* Takes the count. */
		request->increment_count = token->value;
		token_advance(parser);
		status = parse_period(parser, request);
		if (status != 0)
			return -1;

		/* Succeeded: the increment is read. */
		return 0;
	}

	/* Reads "next", which is a count of one. */
	is_next = token_is_word(token, "next");
	if (is_next) {
		token_advance(parser);
		request->increment_count = 1;
		status = parse_period(parser, request);
		if (status != 0)
			return -1;

		/* Succeeded: the increment is read. */
		return 0;
	}

	/* No increment. */
	return 1;
}

/* Reads the unit of an increment, singular or plural. */
static int
parse_period(
	struct at_parser *parser,
	struct at_request *request)
{
	const struct at_token *token;
	char singular[AT_WORD_MAX];
	size_t length;
	int index;
	int same;

	/* The unit is a word. */
	token = token_current(parser);
	if (token->kind != AT_TOKEN_WORD)
		return -1;

	/* Drops a plural's final s, so that one name stands for both forms. */
	length = strlen(token->word);
	memcpy(singular, token->word, length + 1);
	if (length > 1 && singular[length - 1] == 's')
		singular[length - 1] = '\0';

	/* Finds the unit by its whole name. */
	for (index = 0; index < 6; index++) {
		same = strcmp(singular, at_period_names[index]);
		if (same == 0) {
			request->increment_period = index;
			request->has_increment = 1;
			token_advance(parser);
			return 0;
		}
	}

	/* The word is not a unit. */
	return -1;
}

/* Tells whether a year of the Gregorian calendar has a February 29. */
static int
is_leap_year(
	int year)
{
	/* A year divisible by 400 is a leap year. */
	if (year % 400 == 0)
		return 1;

	/* Other centuries are not. */
	if (year % 100 == 0)
		return 0;

	/* Other years divisible by 4 are. */
	if (year % 4 == 0)
		return 1;

	/* The rest are common years. */
	return 0;
}

/* Reports the days in a month, numbered from 0, of a year. */
static int
days_in_month(
	int year,
	int month)
{
	int is_leap;

	/* February has one more day in a leap year. */
	is_leap = is_leap_year(year);
	if (month == 1 && is_leap)
		return 29;

	/* Reports the days of any other month, or of a common February. */
	return at_month_days[month];
}

/* Counts the days from 1970-01-01 to the first of a month, numbered from 0, of a year from 1970 on. */
static long long
days_from_epoch(
	int year,
	int month)
{
	long long days;
	long long before;
	int is_leap;

	/* Counts the days of all the years before this one. */
	before = year - 1;
	days = 365 * before + before / 4 - before / 100 + before / 400;
	days -= AT_DAYS_TO_EPOCH;

	/* Adds the days of the months before this one. */
	days += at_days_before_month[month];

	/* A leap year's February 29 comes before every month after February. */
	is_leap = is_leap_year(year);
	if (is_leap && month >= 2)
		days++;

	/* Reports the days to the first of the month. */
	return days;
}

/*
 * Turns broken-down fields into a time_t, normalizing a field that is out of
 * its range (a day past the end of the month, 90 minutes) as mktime does.
 * UTC is counted by hand; the local zone goes through mktime.
 */
static int
fields_to_time(
	const struct tm *fields,
	int utc,
	time_t *when)
{
	struct tm copy;
	long long days;
	long long seconds;
	time_t result;
	int year;
	int month;

	/* Counts UTC without the local zone. */
	if (utc) {
		year = fields->tm_year + 1900 + fields->tm_mon / 12;
		month = fields->tm_mon % 12;
		days = days_from_epoch(year, month) + fields->tm_mday - 1;
		seconds = days * 86400;
		seconds += (long long)fields->tm_hour * 3600;
		seconds += (long long)fields->tm_min * 60;
		seconds += fields->tm_sec;
		*when = (time_t)seconds;

		/* Succeeded: *when is the UTC time of the fields. */
		return 0;
	}

	/* Lets mktime decide whether the local time is in daylight saving time. */
	copy = *fields;
	copy.tm_isdst = -1;
	result = mktime(&copy);
	if (result == (time_t)-1)
		return -1;

	/* Succeeded: *when is the local time of the fields. */
	*when = result;
	return 0;
}

/*
 * Turns a request into a time_t against the clock.
 *
 * With no date the day is today when the time is still ahead and tomorrow
 * otherwise; today and tomorrow are taken as written, past or not; a day of
 * the week is the next one, today only when the time is ahead.  The increment
 * is added last.
 */
static int
resolve_request(
	const struct at_request *request,
	time_t now,
	time_t *when)
{
	struct tm base;
	struct tm target;
	struct tm *broken;
	long now_seconds;
	long target_seconds;
	int is_later;
	int delta;
	int status;

	/* Reads the clock in the zone the time is written in. */
	if (request->utc)
		broken = gmtime_r(&now, &base);
	else
		broken = localtime_r(&now, &base);

	/* Refuses a clock time that cannot be broken down. */
	if (broken == NULL)
		return -1;

	/* Starts the target from the clock. */
	target = base;

	/* Sets the time of the day, which now keeps as it is. */
	if (!request->is_now) {
		target.tm_hour = request->hour;
		target.tm_min = request->minute;
		target.tm_sec = 0;
		now_seconds = base.tm_hour * 3600L + base.tm_min * 60L + base.tm_sec;
		target_seconds = request->hour * 3600L + request->minute * 60L;
		is_later = 0;
		if (target_seconds > now_seconds)
			is_later = 1;

		/* Chooses the day. */
		if (request->date_kind == AT_DATE_NONE) {
			/* A time already past, or just now, is meant for tomorrow. */
			if (!is_later)
				target.tm_mday++;
		} else if (request->date_kind == AT_DATE_TOMORROW) {
			/* Tomorrow is the day after the clock's, whatever the time. */
			target.tm_mday++;
		} else if (request->date_kind == AT_DATE_WEEKDAY) {
			/* The named day of the week: the next one, today only if the time is ahead. */
			delta = request->weekday - base.tm_wday;
			if (delta < 0)
				delta += 7;

			/* A day of the week that is today means next week's unless the time is still ahead. */
			if (delta == 0 && !is_later)
				delta = 7;

			/* Moves to the day of the week. */
			target.tm_mday += delta;
		} else if (request->date_kind == AT_DATE_MONTH) {
			/* A day of a month, in this year or the next. */
			status = resolve_month_date(request, &base, now, &target);
			if (status != 0)
				return -1;
		}

		/* AT_DATE_TODAY keeps the clock's day, past or not. */
	}

	/* Adds the increment to the day and time chosen. */
	if (request->has_increment)
		add_increment(request, &target);

	/* Turns the fields into the time they name. */
	status = fields_to_time(&target, request->utc, when);
	if (status != 0)
		return -1;

	/* Succeeded: *when is the time the request names. */
	return 0;
}

/*
 * Fills in the year, month and day of a request that names a day of a month.
 *
 * Without a year, this year's day is taken when it is still ahead.  A day
 * that is past is next year's, unless it is in the current month, which the
 * grammar leaves in this year (the job then runs at once).
 */
static int
resolve_month_date(
	const struct at_request *request,
	const struct tm *base,
	time_t now,
	struct tm *target)
{
	time_t candidate;
	int month_days;
	int year;
	int status;

	/* An explicit year is taken as it is. */
	year = request->year;
	if (year == 0) {
		/* Tries this year, to see whether the day is still ahead. */
		year = base->tm_year + 1900;
		target->tm_year = year - 1900;
		target->tm_mon = request->month;
		target->tm_mday = request->day;
		status = fields_to_time(target, request->utc, &candidate);
		if (status != 0)
			return -1;

		/* A past day in another month than the current one is next year's. */
		if (candidate <= now && request->month != base->tm_mon)
			year++;
	}

	/* Refuses a day the month does not have in that year. */
	month_days = days_in_month(year, request->month);
	if (request->day > month_days)
		return -1;

	/* Names the day in the year chosen. */
	target->tm_year = year - 1900;
	target->tm_mon = request->month;
	target->tm_mday = request->day;

	/* Succeeded: the fields hold the day. */
	return 0;
}

/*
 * Adds an increment to broken-down fields.
 *
 * Minutes, hours, days and weeks are added to their own field, months and
 * years to theirs; the conversion then carries.  A month added to January 31
 * therefore lands on the 2nd or 3rd of March, as mktime normalizes it.
 */
static void
add_increment(
	const struct at_request *request,
	struct tm *target)
{
	int count;

	/* The count is small enough for an int; the parser limited it. */
	count = (int)request->increment_count;

	/* Adds to the field of the unit. */
	switch (request->increment_period) {
	case AT_PERIOD_MINUTE:
		target->tm_min += count;
		break;
	case AT_PERIOD_HOUR:
		target->tm_hour += count;
		break;
	case AT_PERIOD_DAY:
		target->tm_mday += count;
		break;
	case AT_PERIOD_WEEK:
		target->tm_mday += count * 7;
		break;
	case AT_PERIOD_MONTH:
		target->tm_mon += count;
		break;
	default:
		target->tm_year += count;
		break;
	}
}

/* Reads a fixed number of digits as a decimal number; 0 and *value, or -1 when a character is not a digit. */
static int
read_digits(
	const char *text,
	int count,
	int *value)
{
	int index;
	int total;
	char character;

	/* Adds up the digits. */
	total = 0;
	for (index = 0; index < count; index++) {
		character = text[index];
		if (character < '0' || character > '9')
			return -1;

		/* Adds the digit to the number. */
		total = total * 10 + (character - '0');
	}

	/* Succeeded: the digits make this number. */
	*value = total;
	return 0;
}
