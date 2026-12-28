/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What an event takes from a piece of text (event-text.h).
 *
 * The day and the times are read in two steps.  First the text is written
 * again as ASCII: each Japanese word of a date or a time becomes one
 * upper-case letter, ASCII letters become lower case, full-width ASCII
 * becomes ASCII and any other character a letter that means nothing.  Then
 * extended regular expressions find the dates and the times in it; the
 * expressions are ASCII, so they do not depend on the locale.  What stands
 * before and after a match is looked at, so that telephone numbers, prices,
 * version numbers and addresses are not read as dates.
 */

#include "event-text.h"

#include <errno.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>

/* The years a date may be in. */
#define TEXT_YEAR_FIRST		2000
#define TEXT_YEAR_LAST		2099

/* How many years ahead a day without a year is looked for (a 29 February may be eight years off). */
#define TEXT_YEARS_AHEAD	9

/* How many matches of one date expression may be turned down before it is given up. */
#define TEXT_TURNED_DOWN_MAX	256

/* How many dates of the same day are passed over while the end of the times' range is looked for. */
#define TEXT_SAME_DAY_MAX	32

/* The most characters a time is read from, and the groups an expression reports. */
#define TEXT_WINDOW		64U
#define TEXT_GROUPS		8

/* The last minute of a day, noon and the minutes of an hour. */
#define TEXT_DAY_LAST		1439
#define TEXT_NOON		720
#define TEXT_HOUR		60

/* The names of the months and of the days of the week, as the expressions find them. */
#define TEXT_MONTH_NAME		"(january|february|march|april|may|june|july|august|september|october|november|december|sept|jan|feb|mar|apr|jun|jul|aug|sep|oct|nov|dec)"
#define TEXT_WEEKDAY_NAME	"(sunday|monday|tuesday|wednesday|thursday|friday|saturday)"

/*
 * The date expressions, in the order that decides between two that start at
 * one place.  Those up to TEXT_DATE_WRITTEN write a day; the rest name one
 * from today.
 */
enum text_date_rule {
	TEXT_ERA_DAY,
	TEXT_JAPANESE_YEAR_DAY,
	TEXT_JAPANESE_DAY,
	TEXT_YEAR_FIRST_DAY,
	TEXT_YEAR_LAST_DAY,
	TEXT_SLASH_DAY,
	TEXT_NAME_DAY,
	TEXT_DAY_NAME,
	TEXT_JAPANESE_NEAR,
	TEXT_ENGLISH_NEAR,
	TEXT_JAPANESE_WEEKDAY,
	TEXT_ENGLISH_WEEKDAY,
	TEXT_DATE_RULES
};

/* How many of the date expressions write a day. */
#define TEXT_DATE_WRITTEN	(TEXT_DAY_NAME + 1)

/* The time expressions. */
enum text_time_rule {
	TEXT_COLON_TIME,
	TEXT_JAPANESE_TIME,
	TEXT_HALF_DAY_TIME,
	TEXT_NOON_TIME,
	TEXT_TIME_RULES
};

/* The half of the day a time is said to be in. */
enum text_half {
	TEXT_HALF_NONE,
	TEXT_HALF_MORNING,
	TEXT_HALF_AFTERNOON
};

/* A word of the text and the letter it is written as. */
struct text_word {
	const char *word;
	char code;
};

/* A day found in the text: whether there is one, where it stands, and the day. */
struct text_match {
	int found;
	size_t start;
	size_t end;
	struct cal_date date;
};

/*
 * One time read: where it ends in the window, its minutes of the day, and
 * whether the text says which half of the day it is in.
 */
struct text_clock {
	int found;
	size_t end;
	int minutes;
	int marked;
};

/*
 * One reading of a text: its ASCII form, the day it is read on, the
 * compiled expressions, and for each date expression the next day it found,
 * whether it has been searched and how many matches were turned down.  The
 * error is ENOMEM once an expression could not be run.  It lives for one
 * call of cal_text_when.
 */
struct text_reader {
	const char *plain;
	size_t length;
	const struct cal_date *today;
	int day_first;
	int error;
	int date_compiled;
	int time_compiled;
	regex_t date_rules[TEXT_DATE_RULES];
	regex_t time_rules[TEXT_TIME_RULES];
	struct text_match next[TEXT_DATE_RULES];
	int searched[TEXT_DATE_RULES];
	int turned_down[TEXT_DATE_RULES];
};

/* The words written as one letter, a longer word before a shorter one it begins with. */
static const struct text_word text_words[] = {
	{ "明後日", 'V' },
	{ "あさって", 'V' },
	{ "明日香", 'S' },
	{ "再来週", 'Z' },
	{ "明日", 'U' },
	{ "あした", 'U' },
	{ "今日", 'T' },
	{ "本日", 'T' },
	{ "来週", 'X' },
	{ "今週", 'Q' },
	{ "午前", 'A' },
	{ "午後", 'P' },
	{ "正午", 'O' },
	{ "令和", 'R' },
	{ "曜日", 'W' },
	{ "時間", 'S' },
	{ "から", 'J' },
	{ "まで", 'K' },
	{ "元", 'L' },
	{ "曜", 'W' },
	{ "年", 'Y' },
	{ "月", 'M' },
	{ "日", 'D' },
	{ "時", 'H' },
	{ "分", 'N' },
	{ "半", 'F' },
	{ "火", 'B' },
	{ "水", 'C' },
	{ "木", 'E' },
	{ "金", 'G' },
	{ "土", 'I' },
	{ "の", ' ' }
};

/* The date expressions, in the order of enum text_date_rule (a name joined into one is put in parentheses). */
static const char *const text_date_patterns[TEXT_DATE_RULES] = {
	"R ?(L|[0-9]{1,2}) ?Y ?([0-9]{1,2}) ?M ?([0-9]{1,2}) ?D",
	"([0-9]{4}) ?Y ?([0-9]{1,2}) ?M ?([0-9]{1,2}) ?D",
	"([0-9]{1,2}) ?M ?([0-9]{1,2}) ?D",
	"([0-9]{4})([-/.])([0-9]{1,2})([-/.])([0-9]{1,2})",
	"([0-9]{1,2})([/.])([0-9]{1,2})([/.])([0-9]{4})",
	"([0-9]{1,2})/([0-9]{1,2})",
	(TEXT_MONTH_NAME "\\.? {0,2}([0-9]{1,2})(st|nd|rd|th)?(,? {1,2}([0-9]{4}))?"),
	("([0-9]{1,2})(st|nd|rd|th)?( of)?[- ]{1,2}" TEXT_MONTH_NAME "\\.?(,?[- ]{1,2}([0-9]{4}))?"),
	"[TUV]",
	"(day after tomorrow|tomorrow|today|tonight)",
	"([XZQ] {0,2})?([DMBCEGI])W",
	("((next|this) {1,2})?" TEXT_WEEKDAY_NAME)
};

/* The time expressions, in the order of enum text_time_rule; each matches only where it is asked to start. */
static const char *const text_time_patterns[TEXT_TIME_RULES] = {
	"^([AP] {0,2})?([0-9]{1,2}):([0-9]{2})(:[0-9]{2})?( {0,2}(am|pm|a\\.m\\.|p\\.m\\.))?",
	"^([AP] {0,2})?([0-9]{1,2}) ?H( ?([0-9]{1,2}) ?N| ?F)?",
	"^([0-9]{1,2}) ?(am|pm|a\\.m\\.|p\\.m\\.)",
	"^(O|noon)"
};

/* The words that join the start of a range of times to its end. */
static const char *const text_range_words[] = {
	"-", "~", "J", "to", "until", "till"
};

/* The first three letters of each month's name, January first. */
static const char *const text_months[] = {
	"jan", "feb", "mar", "apr", "may", "jun",
	"jul", "aug", "sep", "oct", "nov", "dec"
};

/* The first three letters of each weekday's name, Sunday first. */
static const char *const text_weekdays[] = {
	"sun", "mon", "tue", "wed", "thu", "fri", "sat"
};

/* The letters of the Japanese weekdays, Sunday first. */
static const char text_weekday_codes[] = "DMBCEGI";

/* The languages that write the day before the month. */
static const char *const text_day_first_languages[] = {
	"de", "fr", "es", "it", "pt", "nl", "pl", "ru", "uk",
	"cs", "da", "nb", "nn", "no", "sv", "fi", "tr", "el"
};

/* The countries of English that write the day before the month. */
static const char *const text_day_first_english[] = {
	"GB", "AU", "NZ", "IE", "IN", "ZA"
};

static size_t text_character(const char *text, size_t length, unsigned long *character);
static size_t text_blank_at(const char *text, size_t length);
static size_t text_blank_before(const char *text, size_t length);
static int text_is_digit(char byte);
static int text_is_small(char byte);
static void text_normalise(char *plain, const char *clean, size_t length);
static char text_code(unsigned long character);
static int text_compile(struct text_reader *reader);
static void text_discard(struct text_reader *reader);
static int text_before_passes(const char *plain, size_t start);
static int text_after_passes(const char *plain, size_t end);
static int text_date_stands(const char *plain, int rule, size_t start, size_t end);
static int text_number(const char *base, const regmatch_t *group);
static int text_date_value(const struct text_reader *reader, int rule, const char *base, const regmatch_t *groups, struct cal_date *date);
static int text_fixed_day(int year, int month, int day, struct cal_date *date);
static int text_coming_day(const struct cal_date *today, int month, int day, struct cal_date *date);
static void text_weekday_day(const struct cal_date *today, int weekday, int weeks, struct cal_date *date);
static int text_month_number(const char *name);
static void text_next_of_rule(struct text_reader *reader, int rule, size_t from);
static void text_first_match(struct text_reader *reader, int first, int after, size_t from, struct text_match *match);
static void text_choose_date(struct text_reader *reader, struct text_match *chosen);
static size_t text_range_limit(struct text_reader *reader, const struct text_match *chosen);
static int text_find_time(struct text_reader *reader, size_t from, size_t limit, struct cal_text_when *when);
static int text_time_at(struct text_reader *reader, size_t position, size_t limit, struct cal_text_when *when);
static void text_clock_at(struct text_reader *reader, const char *window, size_t offset, size_t position, int first, int after, struct text_clock *clock);
static int text_clock_value(int rule, const char *base, const regmatch_t *groups, struct text_clock *clock);
static size_t text_skip_spaces(const char *window, size_t offset);
static void text_settle_times(const struct text_clock *start, const struct text_clock *end, struct cal_text_when *when);

/*
 * Makes the text an event keeps of the bytes given: CR LF and CR become LF,
 * the other control characters but tab become spaces, a byte that is not
 * UTF-8 becomes '?', and what does not fit is cut at a character's edge
 * (*cut is then 1, else 0).  The text kept ends with a NUL; its length is
 * returned.
 */
size_t
cal_text_clean(
	char *clean,
	size_t size,
	const char *text,
	size_t length,
	int *cut)
{
	size_t from;
	size_t used;
	size_t count;
	unsigned long character;
	const char *kept;
	size_t kept_count;

	/* Nothing is cut yet. */
	*cut = 0;

	/* No room holds no text. */
	if (size == 0U) {
		if (length != 0U)
			*cut = 1;

		/* Reports an empty text. */
		return 0U;
	}

	/* Copies the characters one at a time while they fit. */
	used = 0U;
	for (from = 0U; from < length; from += count) {
		/* The next character, or one byte that is not UTF-8. */
		count = text_character(text + from, length - from, &character);
		kept = text + from;
		kept_count = count;

		/* A byte that is not UTF-8, a line's end or another control character is written otherwise. */
		if (count == 0U) {
			count = 1U;
			kept = "?";
			kept_count = 1U;
		} else if (character == '\r') {
			/* A CR before a LF is one end of a line with it. */
			if (from + 1U < length && text[from + 1U] == '\n')
				count = 2U;
			kept = "\n";
			kept_count = 1U;
		} else if (character == '\n' || character == '\t') {
			kept_count = 1U;
		} else if (character < 0x20UL || character == 0x7fUL) {
			kept = " ";
			kept_count = 1U;
		}

		/* A character that does not fit with the NUL ends the text. */
		if (kept_count > size - 1U - used) {
			*cut = 1;
			break;
		}

		/* The character. */
		memcpy(clean + used, kept, kept_count);
		used += kept_count;
	}

	/* The text's end. */
	clean[used] = '\0';

	/* Succeeded: reports how long the kept text is. */
	return used;
}

/*
 * Makes a title of a text kept: its first line that is not blank, without
 * the blanks around it, its tabs as spaces, cut at a character's edge to
 * the room.  An empty title is made of a text with no such line.
 */
void
cal_text_title(
	char *title,
	size_t size,
	const char *clean)
{
	const char *line;
	const char *break_at;
	size_t length;
	size_t blank;
	size_t used;
	size_t from;
	size_t count;
	unsigned long character;

	/* No room holds no title. */
	if (size == 0U)
		return;

	/* The title of a text with no words. */
	title[0] = '\0';

	/* Looks at each line until one has more than blanks. */
	line = clean;
	for (;;) {
		/* The line's end. */
		break_at = strchr(line, '\n');
		if (break_at != NULL) {
			length = (size_t)(break_at - line);
		} else {
			length = strlen(line);
		}

		/* The blanks before its words are left out. */
		for (;;) {
			/* The blank at the start, if one is there. */
			blank = text_blank_at(line, length);
			if (blank == 0U)
				break;
			line += blank;
			length -= blank;
		}

		/* A line with words is the title's. */
		if (length != 0U)
			break;

		/* The last line was blank too. */
		if (break_at == NULL)
			return;

		/* The next line. */
		line = break_at + 1;
	}

	/* Copies whole characters while they fit with the NUL. */
	used = 0U;
	for (from = 0U; from < length; from += count) {
		/* The next character (a byte that is not UTF-8 stands alone). */
		count = text_character(line + from, length - from, &character);
		if (count == 0U)
			count = 1U;

		/* The room is full. */
		if (count > size - 1U - used)
			break;

		/* The character, a tab as a space. */
		if (line[from] == '\t') {
			title[used] = ' ';
		} else {
			memcpy(title + used, line + from, count);
		}

		/* The room it took. */
		used += count;
	}

	/* The blanks after the words are left out. */
	for (;;) {
		/* The blank at the end, if one is there. */
		blank = text_blank_before(title, used);
		if (blank == 0U)
			break;
		used -= blank;
	}

	/* The title's end. */
	title[used] = '\0';
}

/*
 * Reads the day and the times written in a text kept, on the day today.
 * day_first says that "1/5" is the first of May.  The first day written or
 * named is taken, and the first time near it.  Returns 0, or ENOMEM when
 * the text could not be read (when then holds nothing).
 */
int
cal_text_when(
	const char *clean,
	const struct cal_date *today,
	int day_first,
	struct cal_text_when *when)
{
	struct text_reader reader;
	struct text_match chosen;
	char *plain;
	size_t length;
	size_t limit;
	int found;
	int error;

	/* Nothing is read yet. */
	memset(when, 0, sizeof(*when));

	/* Room for the ASCII form, which is never longer than the text. */
	length = strlen(clean);
	plain = malloc(length + 1U);
	if (plain == NULL)
		return ENOMEM;

	/* Writes the text as ASCII. */
	text_normalise(plain, clean, length);

	/* Sets up the reading and compiles the expressions. */
	memset(&reader, 0, sizeof(reader));
	reader.plain = plain;
	reader.length = strlen(plain);
	reader.today = today;
	reader.day_first = day_first;
	error = text_compile(&reader);
	if (error != 0) {
		text_discard(&reader);
		free(plain);
		return error;
	}

	/* The day. */
	text_choose_date(&reader, &chosen);

	/* The time: after the day up to the next other day, else before the day; in the whole text with no day. */
	if (chosen.found) {
		when->has_date = 1;
		when->date = chosen.date;
		limit = text_range_limit(&reader, &chosen);
		found = text_find_time(&reader, chosen.end, limit, when);
		if (!found)
			text_find_time(&reader, 0U, chosen.start, when);
	} else {
		text_find_time(&reader, 0U, reader.length, when);
	}

	/* The expressions and the ASCII form are done with. */
	error = reader.error;
	text_discard(&reader);
	free(plain);

	/* A reading that stopped part way reports nothing. */
	if (error != 0) {
		memset(when, 0, sizeof(*when));
		return error;
	}

	/* Succeeded: what the text holds is in when. */
	return 0;
}

/*
 * Reports 1 when the locale writes the day before the month: by the order in
 * its date format (nl_langinfo(D_FMT)), or with no format by the locale's
 * name.
 */
int
cal_text_day_first(
	const char *date_format,
	const char *locale)
{
	const char *at;
	const char *month;
	size_t language;
	size_t i;
	int differs;

	/* The first conversion of the format that names a day or a month decides. */
	if (date_format != NULL && date_format[0] != '\0') {
		for (at = date_format; *at != '\0'; at++) {
			/* Only a conversion names one. */
			if (*at != '%')
				continue;

			/* Passes over the conversion's flags, width and modifier. */
			at++;
			at += strspn(at, "-_0123456789^#EO");

			/* A '%' at the very end. */
			if (*at == '\0')
				break;

			/* The day comes first. */
			if (*at == 'd' || *at == 'e')
				return 1;

			/* The month comes first (%D and %F write it before the day). */
			month = strchr("mbBhDF", *at);
			if (month != NULL)
				return 0;
		}

		/* A format naming neither is taken as month first. */
		return 0;
	}

	/* No locale is taken as month first. */
	if (locale == NULL)
		return 0;

	/* The language is the name up to its country, encoding or modifier. */
	language = strcspn(locale, "_.@");
	if (language != 2U)
		return 0;

	/* A language that writes the day first. */
	for (i = 0U; i < sizeof(text_day_first_languages) / sizeof(text_day_first_languages[0]); i++) {
		/* The two letters. */
		differs = strncmp(locale, text_day_first_languages[i], 2U);
		if (!differs)
			return 1;
	}

	/* Of the others only English has countries that do. */
	differs = strncmp(locale, "en_", 3U);
	if (differs)
		return 0;

	/* A country of English that writes the day first. */
	for (i = 0U; i < sizeof(text_day_first_english) / sizeof(text_day_first_english[0]); i++) {
		/* The country's two letters. */
		differs = strncmp(locale + 3, text_day_first_english[i], 2U);
		if (!differs)
			return 1;
	}

	/* The month comes first. */
	return 0;
}

/* Reads one UTF-8 character: how many bytes it takes, 0 when the bytes are not one. */
static size_t
text_character(
	const char *text,
	size_t length,
	unsigned long *character)
{
	const unsigned char *bytes;
	unsigned long value;
	unsigned long smallest;
	size_t count;
	size_t i;

	/* Nothing is no character. */
	*character = 0UL;
	if (length == 0U)
		return 0U;

	/* The first byte says how many follow and the smallest character so many may write. */
	bytes = (const unsigned char *)text;
	if (bytes[0] < 0x80U) {
		*character = bytes[0];
		return 1U;
	} else if ((bytes[0] & 0xe0U) == 0xc0U) {
		count = 2U;
		value = bytes[0] & 0x1fU;
		smallest = 0x80UL;
	} else if ((bytes[0] & 0xf0U) == 0xe0U) {
		count = 3U;
		value = bytes[0] & 0x0fU;
		smallest = 0x800UL;
	} else if ((bytes[0] & 0xf8U) == 0xf0U) {
		count = 4U;
		value = bytes[0] & 0x07U;
		smallest = 0x10000UL;
	} else {
		return 0U;
	}

	/* A character cut short. */
	if (count > length)
		return 0U;

	/* The bytes that follow. */
	for (i = 1U; i < count; i++) {
		if ((bytes[i] & 0xc0U) != 0x80U)
			return 0U;
		value = (value << 6) | (bytes[i] & 0x3fU);
	}

	/* A longer form than needed, a surrogate and a value past the last character are not UTF-8. */
	if (value < smallest ||
	    value > 0x10ffffUL ||
	    (value >= 0xd800UL && value <= 0xdfffUL))
		return 0U;

	/* Succeeded: reports the character and its bytes. */
	*character = value;
	return count;
}

/* Reports how many bytes the blank at the start of a text takes (space, tab or U+3000), 0 for none. */
static size_t
text_blank_at(
	const char *text,
	size_t length)
{
	int differs;

	/* A space or a tab. */
	if (length >= 1U && (text[0] == ' ' || text[0] == '\t'))
		return 1U;

	/* The full-width space. */
	if (length < 3U)
		return 0U;
	differs = memcmp(text, "\343\200\200", 3U);
	if (differs)
		return 0U;

	/* Its three bytes. */
	return 3U;
}

/* Reports how many bytes the blank at the end of a text takes (space, tab or U+3000), 0 for none. */
static size_t
text_blank_before(
	const char *text,
	size_t length)
{
	int differs;

	/* A space or a tab. */
	if (length >= 1U && (text[length - 1U] == ' ' || text[length - 1U] == '\t'))
		return 1U;

	/* The full-width space. */
	if (length < 3U)
		return 0U;
	differs = memcmp(text + length - 3U, "\343\200\200", 3U);
	if (differs)
		return 0U;

	/* Its three bytes. */
	return 3U;
}

/* Reports whether a byte is an ASCII digit. */
static int
text_is_digit(
	char byte)
{
	/* '0' to '9'. */
	if (byte < '0' || byte > '9')
		return 0;

	/* A digit. */
	return 1;
}

/* Reports whether a byte is an ASCII small letter. */
static int
text_is_small(
	char byte)
{
	/* 'a' to 'z'. */
	if (byte < 'a' || byte > 'z')
		return 0;

	/* A small letter. */
	return 1;
}

/* Writes a text as the ASCII the expressions read; the result is no longer than the text. */
static void
text_normalise(
	char *plain,
	const char *clean,
	size_t length)
{
	size_t from;
	size_t used;
	size_t count;
	size_t word;
	size_t i;
	unsigned long character;
	int differs;
	char code;

	/* Takes a word or a character at a time. */
	used = 0U;
	for (from = 0U; from < length; from += count) {
		/* A word of a date or a time is one letter; no word is ASCII. */
		count = 0U;
		code = '\0';
		if ((unsigned char)clean[from] >= 0x80U) {
			for (i = 0U; i < sizeof(text_words) / sizeof(text_words[0]); i++) {
				/* The word stands here when all its bytes do. */
				word = strlen(text_words[i].word);
				if (word > length - from)
					continue;
				differs = memcmp(clean + from, text_words[i].word, word);
				if (differs)
					continue;

				/* Its letter. */
				count = word;
				code = text_words[i].code;
				break;
			}
		}

		/* Any other character; a byte that is not UTF-8 means nothing. */
		if (count == 0U) {
			count = text_character(clean + from, length - from, &character);
			if (count == 0U) {
				count = 1U;
				character = 0xfffdUL;
			}
			code = text_code(character);
		}

		/* The letter. */
		plain[used] = code;
		used++;
	}

	/* The end. */
	plain[used] = '\0';
}

/* Reports the ASCII letter one character is read as. */
static char
text_code(
	unsigned long character)
{
	/* A full-width ASCII character is read as the ASCII one. */
	if (character >= 0xff01UL && character <= 0xff5eUL)
		character -= 0xfee0UL;

	/* ASCII: capitals become small letters, the end of a line stays, other controls are spaces. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');
	if (character == '\n')
		return '\n';
	if (character < 0x20UL || character == 0x7fUL)
		return ' ';
	if (character < 0x80UL)
		return (char)character;

	/* The long dashes, the wave dash and the arrow join a range. */
	if ((character >= 0x2012UL && character <= 0x2015UL) ||
	    character == 0x301cUL ||
	    character == 0x2192UL)
		return '~';

	/* The hyphens and the minus sign. */
	if (character == 0x2010UL ||
	    character == 0x2011UL ||
	    character == 0x2212UL)
		return '-';

	/* The signs of money. */
	if (character == 0x00a5UL ||
	    character == 0x20acUL ||
	    character == 0x00a3UL ||
	    character == 0xffe5UL)
		return '$';

	/* The other spaces and punctuation. */
	if (character == 0x00a0UL ||
	    (character >= 0x2000UL && character <= 0x206fUL) ||
	    (character >= 0x3000UL && character <= 0x303fUL))
		return ' ';

	/* A character that means nothing here. */
	return 'S';
}

/* Compiles the expressions of a reading.  Returns 0, or ENOMEM. */
static int
text_compile(
	struct text_reader *reader)
{
	int status;

	/* The date expressions; how many are compiled is what text_discard frees. */
	while (reader->date_compiled < TEXT_DATE_RULES) {
		status = regcomp(&reader->date_rules[reader->date_compiled], text_date_patterns[reader->date_compiled], REG_EXTENDED);
		if (status != 0)
			return ENOMEM;
		reader->date_compiled++;
	}

	/* The time expressions. */
	while (reader->time_compiled < TEXT_TIME_RULES) {
		status = regcomp(&reader->time_rules[reader->time_compiled], text_time_patterns[reader->time_compiled], REG_EXTENDED);
		if (status != 0)
			return ENOMEM;
		reader->time_compiled++;
	}

	/* Succeeded: every expression is ready. */
	return 0;
}

/* Frees the expressions a reading compiled. */
static void
text_discard(
	struct text_reader *reader)
{
	/* The date expressions. */
	while (reader->date_compiled != 0) {
		reader->date_compiled--;
		regfree(&reader->date_rules[reader->date_compiled]);
	}

	/* The time expressions. */
	while (reader->time_compiled != 0) {
		reader->time_compiled--;
		regfree(&reader->time_rules[reader->time_compiled]);
	}
}

/* Reports whether what stands before a date or a time lets it be one. */
static int
text_before_passes(
	const char *plain,
	size_t start)
{
	const char *sign;
	char before;
	int digit;
	int small;

	/* Nothing stands before the start of the text. */
	if (start == 0U)
		return 1;

	/* A number, a word or a sign that goes on into it. */
	before = plain[start - 1U];
	digit = text_is_digit(before);
	small = text_is_small(before);
	if (digit || small)
		return 0;
	sign = strchr("./-+$#_=@%\\", before);
	if (before != '\0' && sign != NULL)
		return 0;

	/* A comma or a colon after a number is part of that number. */
	digit = 0;
	if (start >= 2U)
		digit = text_is_digit(plain[start - 2U]);
	if ((before == ',' || before == ':') && digit)
		return 0;

	/* It may stand here. */
	return 1;
}

/* Reports whether what stands after a date or a time lets it be one. */
static int
text_after_passes(
	const char *plain,
	size_t end)
{
	const char *sign;
	char after;
	int digit;
	int small;

	/* The end of the text. */
	after = plain[end];
	if (after == '\0')
		return 1;

	/* A number, a word or a sign that goes on from it. */
	digit = text_is_digit(after);
	small = text_is_small(after);
	if (digit || small)
		return 0;
	sign = strchr("/:%$+_=@#\\", after);
	if (sign != NULL)
		return 0;

	/* A point or a comma before a number is part of a longer number. */
	digit = text_is_digit(plain[end + 1U]);
	if ((after == '.' || after == ',') && digit)
		return 0;

	/* It may end here. */
	return 1;
}

/* Reports whether what stands around a match of a date expression lets it be a date. */
static int
text_date_stands(
	const char *plain,
	int rule,
	size_t start,
	size_t end)
{
	int passes;
	int digit;
	int next_digit;
	int beyond_digit;
	char after;
	char next;
	char beyond;

	/* A day named by one letter or a Japanese weekday stands anywhere. */
	if (rule == TEXT_JAPANESE_NEAR || rule == TEXT_JAPANESE_WEEKDAY)
		return 1;

	/* What stands before. */
	passes = text_before_passes(plain, start);
	if (!passes)
		return 0;

	/* The three characters after the date, as far as the text goes. */
	after = plain[end];
	next = '\0';
	beyond = '\0';
	if (after != '\0')
		next = plain[end + 1U];
	if (next != '\0')
		beyond = plain[end + 2U];
	digit = text_is_digit(after);
	next_digit = text_is_digit(next);
	beyond_digit = text_is_digit(beyond);

	/* A date ending with the Japanese word for day may be followed by a number (a time). */
	if (digit &&
	    (rule == TEXT_ERA_DAY ||
	     rule == TEXT_JAPANESE_YEAR_DAY ||
	     rule == TEXT_JAPANESE_DAY))
		return 1;

	/* The 'T' of an ISO 8601 date and time. */
	if (rule == TEXT_YEAR_FIRST_DAY &&
	    after == 't' &&
	    next_digit &&
	    beyond_digit)
		return 1;

	/* What stands after. */
	passes = text_after_passes(plain, end);
	if (!passes)
		return 0;

	/* A hyphen before a number joins a range only after some forms of date. */
	if (after == '-' &&
	    next_digit &&
	    rule != TEXT_ERA_DAY &&
	    rule != TEXT_JAPANESE_YEAR_DAY &&
	    rule != TEXT_JAPANESE_DAY &&
	    rule != TEXT_YEAR_LAST_DAY &&
	    rule != TEXT_SLASH_DAY)
		return 0;

	/* It stands as a date. */
	return 1;
}

/* Reports the number a group of digits writes (the groups are at most four digits). */
static int
text_number(
	const char *base,
	const regmatch_t *group)
{
	regoff_t at;
	int number;

	/* A digit at a time. */
	number = 0;
	for (at = group->rm_so; at < group->rm_eo; at++)
		number = number * 10 + (base[at] - '0');

	/* The number. */
	return number;
}

/* Reports the day a match of a date expression names, 0 when it names none. */
static int
text_date_value(
	const struct text_reader *reader,
	int rule,
	const char *base,
	const regmatch_t *groups,
	struct cal_date *date)
{
	const char *word;
	size_t before;
	int year;
	int month;
	int day;
	int first;
	int second;
	int weeks;
	int weekday;
	int named;
	int differs;

	/* Each form of date is read its own way. */
	switch (rule) {
	case TEXT_ERA_DAY:
		/* A year of the Reiwa era, its first written as the word for origin. */
		if (base[groups[1].rm_so] == 'L') {
			year = 1;
		} else {
			year = text_number(base, &groups[1]);
		}

		/* The era has no year 0. */
		if (year == 0)
			return 0;
		month = text_number(base, &groups[2]);
		day = text_number(base, &groups[3]);
		named = text_fixed_day(2018 + year, month, day, date);
		return named;

	case TEXT_JAPANESE_YEAR_DAY:
		/* The year, the month and the day. */
		year = text_number(base, &groups[1]);
		month = text_number(base, &groups[2]);
		day = text_number(base, &groups[3]);
		named = text_fixed_day(year, month, day, date);
		return named;

	case TEXT_JAPANESE_DAY:
		/* A year written before in words the reader does not know would be lost: such a day is not read. */
		before = (size_t)(base + groups[0].rm_so - reader->plain);
		while (before != 0U && reader->plain[before - 1U] == ' ')
			before--;
		if (before != 0U && reader->plain[before - 1U] == 'Y')
			return 0;

		/* The month and the day. */
		month = text_number(base, &groups[1]);
		day = text_number(base, &groups[2]);
		named = text_coming_day(reader->today, month, day, date);
		return named;

	case TEXT_YEAR_FIRST_DAY:
		/* The two separators are one and the same. */
		if (base[groups[2].rm_so] != base[groups[4].rm_so])
			return 0;

		/* With points, only two digits each, so that a version number is not a date. */
		if (base[groups[2].rm_so] == '.' &&
		    (groups[3].rm_eo - groups[3].rm_so != 2 ||
		     groups[5].rm_eo - groups[5].rm_so != 2))
			return 0;

		/* The year, the month and the day. */
		year = text_number(base, &groups[1]);
		month = text_number(base, &groups[3]);
		day = text_number(base, &groups[5]);
		named = text_fixed_day(year, month, day, date);
		return named;

	case TEXT_YEAR_LAST_DAY:
		/* The two separators are one and the same. */
		if (base[groups[2].rm_so] != base[groups[4].rm_so])
			return 0;
		first = text_number(base, &groups[1]);
		second = text_number(base, &groups[3]);
		year = text_number(base, &groups[5]);

		/* With points the day comes first. */
		if (base[groups[2].rm_so] == '.') {
			named = text_fixed_day(year, second, first, date);
			return named;
		}

		/* With slashes the locale's order, else the other when the locale's cannot be. */
		if (reader->day_first) {
			named = text_fixed_day(year, second, first, date);
			if (!named)
				named = text_fixed_day(year, first, second, date);
		} else {
			named = text_fixed_day(year, first, second, date);
			if (!named)
				named = text_fixed_day(year, second, first, date);
		}
		return named;

	case TEXT_SLASH_DAY:
		first = text_number(base, &groups[1]);
		second = text_number(base, &groups[2]);

		/* "24/7" means all the time. */
		if (first == 24 && second == 7 && groups[2].rm_eo - groups[2].rm_so == 1)
			return 0;

		/* The locale's order alone. */
		if (reader->day_first) {
			named = text_coming_day(reader->today, second, first, date);
		} else {
			named = text_coming_day(reader->today, first, second, date);
		}
		return named;

	case TEXT_NAME_DAY:
		/* The month's name, the day, and the year when one of this century is written. */
		month = text_month_number(base + groups[1].rm_so);
		day = text_number(base, &groups[2]);
		year = 0;
		if (groups[5].rm_so >= 0)
			year = text_number(base, &groups[5]);

		/* Without such a year the next such day is meant. */
		if (year >= TEXT_YEAR_FIRST && year <= TEXT_YEAR_LAST) {
			named = text_fixed_day(year, month, day, date);
		} else {
			named = text_coming_day(reader->today, month, day, date);
		}
		return named;

	case TEXT_DAY_NAME:
		/* The day, the month's name, and the year when one of this century is written. */
		day = text_number(base, &groups[1]);
		month = text_month_number(base + groups[4].rm_so);
		year = 0;
		if (groups[6].rm_so >= 0)
			year = text_number(base, &groups[6]);

		/* Without such a year the next such day is meant. */
		if (year >= TEXT_YEAR_FIRST && year <= TEXT_YEAR_LAST) {
			named = text_fixed_day(year, month, day, date);
		} else {
			named = text_coming_day(reader->today, month, day, date);
		}
		return named;

	case TEXT_JAPANESE_NEAR:
		/* Today, tomorrow or the day after. */
		day = 0;
		if (base[groups[0].rm_so] == 'U') {
			day = 1;
		} else if (base[groups[0].rm_so] == 'V') {
			day = 2;
		}

		/* So many days from today. */
		*date = *reader->today;
		cal_add_days(date, day);
		return 1;

	case TEXT_ENGLISH_NEAR:
		/* "day after tomorrow", "tomorrow", or "today" and "tonight". */
		word = base + groups[0].rm_so;
		day = 0;
		differs = strncmp(word, "tom", 3U);
		if (word[0] == 'd') {
			day = 2;
		} else if (!differs) {
			day = 1;
		}

		/* So many days from today. */
		*date = *reader->today;
		cal_add_days(date, day);
		return 1;

	case TEXT_JAPANESE_WEEKDAY:
		/* This week, the next, the one after, or the next such day. */
		weeks = -1;
		if (groups[1].rm_so >= 0) {
			if (base[groups[1].rm_so] == 'Q') {
				weeks = 0;
			} else if (base[groups[1].rm_so] == 'X') {
				weeks = 1;
			} else {
				weeks = 2;
			}
		}

		/* The weekday's letter. */
		word = strchr(text_weekday_codes, base[groups[2].rm_so]);
		weekday = (int)(word - text_weekday_codes);
		text_weekday_day(reader->today, weekday, weeks, date);
		return 1;

	case TEXT_ENGLISH_WEEKDAY:
		/* "this" week, "next" week, or the next such day. */
		weeks = -1;
		if (groups[2].rm_so >= 0) {
			weeks = 0;
			if (base[groups[2].rm_so] == 'n')
				weeks = 1;
		}

		/* The weekday's name. */
		for (weekday = 0; weekday < 6; weekday++) {
			/* Its first three letters tell it apart. */
			differs = strncmp(base + groups[3].rm_so, text_weekdays[weekday], 3U);
			if (!differs)
				break;
		}
		text_weekday_day(reader->today, weekday, weeks, date);
		return 1;

	default:
		break;
	}

	/* No such expression. */
	return 0;
}

/* Takes a day written with its year, 0 when there is no such day in the years read. */
static int
text_fixed_day(
	int year,
	int month,
	int day,
	struct cal_date *date)
{
	int length;

	/* The years read. */
	if (year < TEXT_YEAR_FIRST || year > TEXT_YEAR_LAST)
		return 0;

	/* The day must be in its month (an unknown month has no days). */
	length = cal_days_in_month(year, month);
	if (day < 1 || day > length)
		return 0;

	/* Succeeded: the day. */
	date->year = year;
	date->month = month;
	date->day = day;
	return 1;
}

/* Takes a day written without a year: the next one from today, today included; 0 when there is none. */
static int
text_coming_day(
	const struct cal_date *today,
	int month,
	int day,
	struct cal_date *date)
{
	int year;
	int ahead;
	int named;

	/* The first year in which the day is and is not past. */
	for (ahead = 0; ahead < TEXT_YEARS_AHEAD; ahead++) {
		year = today->year + ahead;

		/* A day of this year already past. */
		if (ahead == 0 &&
		    (month < today->month ||
		     (month == today->month && day < today->day)))
			continue;

		/* The day, when that year has it. */
		named = text_fixed_day(year, month, day, date);
		if (named)
			return 1;
	}

	/* No year has such a day. */
	return 0;
}

/*
 * Takes a weekday (0 for Sunday): with weeks 0, 1 or 2 the one of this week,
 * the next or the one after, weeks starting on Sunday; with -1 the next such
 * day, today included.
 */
static void
text_weekday_day(
	const struct cal_date *today,
	int weekday,
	int weeks,
	struct cal_date *date)
{
	int current;
	int days;

	/* Today's weekday. */
	current = cal_weekday(today);

	/* How far the day is. */
	if (weeks < 0) {
		days = (weekday - current + 7) % 7;
	} else {
		days = weeks * 7 + weekday - current;
	}

	/* The day. */
	*date = *today;
	cal_add_days(date, days);
}

/* Reports the number of the month whose name starts here (1 to 12), 0 for none. */
static int
text_month_number(
	const char *name)
{
	int month;
	int differs;

	/* The first three letters tell the months apart. */
	for (month = 0; month < 12; month++) {
		differs = strncmp(name, text_months[month], 3U);
		if (!differs)
			return month + 1;
	}

	/* Not a month. */
	return 0;
}

/* Brings the next day one date expression finds up to the first that starts at or after from. */
static void
text_next_of_rule(
	struct text_reader *reader,
	int rule,
	size_t from)
{
	struct text_match *next;
	regmatch_t groups[TEXT_GROUPS];
	const char *base;
	size_t start;
	size_t end;
	int status;
	int stands;
	int named;

	/* What it found before still serves when it is not behind (nothing found stays nothing). */
	next = &reader->next[rule];
	if (reader->searched[rule]) {
		if (!next->found)
			return;
		if (next->start >= from)
			return;
	}
	reader->searched[rule] = 1;
	next->found = 0;

	/* Tries each match until one is a date, or too many were not. */
	while (from <= reader->length && reader->turned_down[rule] < TEXT_TURNED_DOWN_MAX) {
		/* The next match. */
		base = reader->plain + from;
		status = regexec(&reader->date_rules[rule], base, TEXT_GROUPS, groups, 0);
		if (status == REG_NOMATCH)
			return;
		if (status != 0) {
			reader->error = ENOMEM;
			return;
		}
		start = from + (size_t)groups[0].rm_so;
		end = from + (size_t)groups[0].rm_eo;

		/* It is a date when its surroundings and its values let it be. */
		stands = text_date_stands(reader->plain, rule, start, end);
		named = 0;
		if (stands)
			named = text_date_value(reader, rule, base, groups, &next->date);
		if (named) {
			next->found = 1;
			next->start = start;
			next->end = end;
			return;
		}

		/* Looks again from one character on. */
		reader->turned_down[rule]++;
		from = start + 1U;
	}
}

/*
 * Finds the leftmost day at or after from among the expressions first to
 * after - 1; of two starting at one place the earlier expression's is taken.
 */
static void
text_first_match(
	struct text_reader *reader,
	int first,
	int after,
	size_t from,
	struct text_match *match)
{
	int rule;

	/* Each expression's next day. */
	match->found = 0;
	for (rule = first; rule < after; rule++) {
		text_next_of_rule(reader, rule, from);
		if (!reader->next[rule].found)
			continue;

		/* The leftmost. */
		if (!match->found || reader->next[rule].start < match->start)
			*match = reader->next[rule];
	}
}

/*
 * Chooses the day of the text: the leftmost of the days written and the days
 * named from today, except that a written day right after a named one
 * ("tomorrow (12/31)", "Tuesday, Jan 12") is taken.
 */
static void
text_choose_date(
	struct text_reader *reader,
	struct text_match *chosen)
{
	struct text_match written;
	struct text_match named;
	size_t at;
	char between;

	/* The first of each kind. */
	text_first_match(reader, 0, TEXT_DATE_WRITTEN, 0U, &written);
	text_first_match(reader, TEXT_DATE_WRITTEN, TEXT_DATE_RULES, 0U, &named);

	/* With one kind only, or the written day at the left, there is nothing to weigh. */
	*chosen = written;
	if (!named.found)
		return;
	if (!written.found) {
		*chosen = named;
		return;
	}
	if (written.start <= named.start)
		return;

	/* The named day is at the left: it is taken unless the written one follows right on. */
	if (written.start < named.end || written.start - named.end > 3U) {
		*chosen = named;
		return;
	}
	for (at = named.end; at < written.start; at++) {
		/* Only space and punctuation may stand between the two. */
		between = reader->plain[at];
		if (between != ' ' &&
		    between != ',' &&
		    between != '.' &&
		    between != '(' &&
		    between != ')') {
			*chosen = named;
			return;
		}
	}
}

/* Reports where the times of the chosen day end: the next written day that is another one. */
static size_t
text_range_limit(
	struct text_reader *reader,
	const struct text_match *chosen)
{
	struct text_match next;
	size_t from;
	int passed;
	int same;

	/* Passes over the writings of the same day. */
	from = chosen->end;
	for (passed = 0; passed < TEXT_SAME_DAY_MAX; passed++) {
		/* The next written day. */
		text_first_match(reader, 0, TEXT_DATE_WRITTEN, from, &next);
		if (!next.found)
			return reader->length;

		/* Another day ends the range. */
		same = cal_same_day(&next.date, &chosen->date);
		if (!same)
			return next.start;

		/* The same day again. */
		from = next.end;
	}

	/* So many writings of one day: the range ends where the looking did. */
	return from;
}

/* Finds the first time that starts in [from, limit); 1 when one is put into when. */
static int
text_find_time(
	struct text_reader *reader,
	size_t from,
	size_t limit,
	struct cal_text_when *when)
{
	const char *plain;
	size_t at;
	char byte;
	int digit;
	int passes;
	int found;

	/* Looks at each place a time may start. */
	plain = reader->plain;
	for (at = from; at < limit; at++) {
		/* A digit, the letters for morning, afternoon and noon, or "noon". */
		byte = plain[at];
		digit = text_is_digit(byte);
		if (!digit &&
		    byte != 'A' &&
		    byte != 'P' &&
		    byte != 'O' &&
		    byte != 'n')
			continue;

		/* What stands before; the 'T' of an ISO 8601 date and time may. */
		passes = text_before_passes(plain, at);
		digit = 0;
		if (at >= 2U)
			digit = text_is_digit(plain[at - 2U]);
		if (digit && plain[at - 1U] == 't')
			passes = 1;
		if (at >= 1U && plain[at - 1U] == '~')
			passes = 0;
		if (!passes)
			continue;

		/* A time starting here. */
		found = text_time_at(reader, at, limit, when);
		if (found)
			return 1;
	}

	/* No time. */
	return 0;
}

/* Reads a time, or a range of times, starting at position; 1 when one is put into when. */
static int
text_time_at(
	struct text_reader *reader,
	size_t position,
	size_t limit,
	struct cal_text_when *when)
{
	char window[TEXT_WINDOW + 1U];
	struct text_clock start;
	struct text_clock end;
	size_t length;
	size_t at;
	size_t word;
	size_t i;
	int digits;
	int digit;
	int hour;
	int differs;

	/* Copies what a time is read from. */
	length = limit - position;
	if (length > TEXT_WINDOW)
		length = TEXT_WINDOW;

	/* The characters, ended. */
	memcpy(window, reader->plain + position, length);
	window[length] = '\0';

	/* A time starting here, and perhaps the end of a range after it. */
	text_clock_at(reader, window, 0U, position, 0, TEXT_TIME_RULES, &start);
	end.found = 0;
	if (start.found) {
		/* The word that joins a range, with up to two spaces around it. */
		at = text_skip_spaces(window, start.end);
		for (i = 0U; i < sizeof(text_range_words) / sizeof(text_range_words[0]); i++) {
			/* The word stands here. */
			word = strlen(text_range_words[i]);
			differs = strncmp(window + at, text_range_words[i], word);
			if (differs)
				continue;

			/* The time after it. */
			at = text_skip_spaces(window, at + word);
			text_clock_at(reader, window, at, position, 0, TEXT_TIME_RULES, &end);
			break;
		}
	} else {
		/* A range whose start is a bare number: "2-3pm". */
		hour = 0;
		for (digits = 0; digits < 2; digits++) {
			/* Up to two digits. */
			digit = text_is_digit(window[digits]);
			if (!digit)
				break;
			hour = hour * 10 + (window[digits] - '0');
		}
		if (digits == 0 || hour > 23)
			return 0;

		/* The dash after it. */
		at = text_skip_spaces(window, (size_t)digits);
		if (window[at] != '-' && window[at] != '~')
			return 0;
		at = text_skip_spaces(window, at + 1U);

		/* Only a time with its hour's word or am and pm tells that the number is an hour. */
		text_clock_at(reader, window, at, position, TEXT_JAPANESE_TIME, TEXT_HALF_DAY_TIME + 1, &end);
		if (!end.found)
			return 0;
		start.found = 1;
		start.minutes = hour * TEXT_HOUR;
		start.marked = 0;
	}

	/* The end of a day is no start. */
	if (start.minutes > TEXT_DAY_LAST)
		return 0;

	/* The times. */
	text_settle_times(&start, &end, when);
	return 1;
}

/*
 * Reads the longest time that starts at offset of the window among the time
 * expressions first to after - 1; position is where the window starts in the
 * text.  A 24:00 is read, as an end's may be.
 */
static void
text_clock_at(
	struct text_reader *reader,
	const char *window,
	size_t offset,
	size_t position,
	int first,
	int after,
	struct text_clock *clock)
{
	struct text_clock read;
	regmatch_t groups[TEXT_GROUPS];
	int rule;
	int status;
	int passes;
	int valid;

	/* Tries each expression. */
	clock->found = 0;
	for (rule = first; rule < after; rule++) {
		/* A match at this place. */
		status = regexec(&reader->time_rules[rule], window + offset, TEXT_GROUPS, groups, 0);
		if (status == REG_NOMATCH)
			continue;
		if (status != 0) {
			reader->error = ENOMEM;
			return;
		}
		read.found = 1;
		read.end = offset + (size_t)groups[0].rm_eo;

		/* What stands after it in the text. */
		passes = text_after_passes(reader->plain, position + read.end);
		if (!passes &&
		    rule == TEXT_COLON_TIME &&
		    groups[5].rm_so >= 0) {
			/* The "am" or "pm" was the start of a word ("10:00 amount"): the time without it, by the same test of what follows. */
			read.end = offset + (size_t)groups[5].rm_so;
			groups[6].rm_so = -1;
			passes = text_after_passes(reader->plain, position + read.end);
		}
		if (!passes)
			continue;

		/* Its values. */
		valid = text_clock_value(rule, window + offset, groups, &read);
		if (!valid)
			continue;

		/* The longest. */
		if (!clock->found || read.end > clock->end)
			*clock = read;
	}
}

/* Reads the values of a match of a time expression; 0 when there is no such time. */
static int
text_clock_value(
	int rule,
	const char *base,
	const regmatch_t *groups,
	struct text_clock *clock)
{
	enum text_half half;
	enum text_half suffix;
	const regmatch_t *mark;
	int hour;
	int minute;
	int english;

	/* Noon has no numbers. */
	clock->marked = 0;
	if (rule == TEXT_NOON_TIME) {
		clock->minutes = TEXT_NOON;
		return 1;
	}

	/* The hour and the minute, and the word before for the half of the day. */
	half = TEXT_HALF_NONE;
	minute = 0;
	mark = NULL;
	if (rule == TEXT_HALF_DAY_TIME) {
		hour = text_number(base, &groups[1]);
		mark = &groups[2];
	} else {
		/* The morning and afternoon letters stand first. */
		if (groups[1].rm_so >= 0) {
			half = TEXT_HALF_AFTERNOON;
			if (base[groups[1].rm_so] == 'A')
				half = TEXT_HALF_MORNING;
		}
		hour = text_number(base, &groups[2]);
	}

	/* The minute, and the "am" or "pm" after the numbers. */
	if (rule == TEXT_COLON_TIME) {
		minute = text_number(base, &groups[3]);
		if (groups[6].rm_so >= 0)
			mark = &groups[6];
	} else if (rule == TEXT_JAPANESE_TIME && groups[3].rm_so >= 0) {
		/* Minutes, or the word for half an hour. */
		if (groups[4].rm_so >= 0) {
			minute = text_number(base, &groups[4]);
		} else {
			minute = 30;
		}
	}

	/* No such hour or minute; 24 is only the end of a day. */
	if (hour > 24 || minute > 59)
		return 0;
	if (hour == 24 && minute != 0)
		return 0;

	/* The morning's word goes up to 12. */
	if (half == TEXT_HALF_MORNING && hour > 12)
		return 0;

	/* "am" and "pm" count from 1 to 12, and must not contradict the word before. */
	english = 0;
	suffix = TEXT_HALF_NONE;
	if (mark != NULL) {
		english = 1;
		suffix = TEXT_HALF_AFTERNOON;
		if (base[mark->rm_so] == 'a')
			suffix = TEXT_HALF_MORNING;
	}

	/* The word after sets the half. */
	if (english) {
		if (hour < 1 || hour > 12)
			return 0;
		if (half != TEXT_HALF_NONE && half != suffix)
			return 0;
		half = suffix;
	}

	/* The half of the day moves the hour. */
	if (half == TEXT_HALF_MORNING) {
		clock->marked = 1;
		if (hour == 12)
			hour = 0;
	} else if (half == TEXT_HALF_AFTERNOON) {
		clock->marked = 1;
		if (hour < 12)
			hour += 12;
	}

	/* Succeeded: the minutes of the day. */
	clock->minutes = hour * TEXT_HOUR + minute;
	return 1;
}

/* Passes over up to two spaces. */
static size_t
text_skip_spaces(
	const char *window,
	size_t offset)
{
	int count;

	/* Two at most. */
	for (count = 0; count < 2; count++) {
		if (window[offset] != ' ')
			break;
		offset++;
	}

	/* Where the spaces end. */
	return offset;
}

/*
 * Makes the event's start and end of the times read: a start without "am" or
 * "pm" takes the end's afternoon, an end before the start without them is in
 * the afternoon, the end stays within the day, and with no usable end the
 * event lasts an hour.
 */
static void
text_settle_times(
	const struct text_clock *start,
	const struct text_clock *end,
	struct cal_text_when *when)
{
	int from;
	int to;
	int has_end;

	/* The start, and no end yet. */
	from = start->minutes;
	to = 0;
	has_end = 0;

	/* The end read, within the day. */
	if (end->found) {
		has_end = 1;
		to = end->minutes;
		if (to > TEXT_DAY_LAST)
			to = TEXT_DAY_LAST;

		/* "2:00-3:30pm": the start is in the afternoon too, when it stays before the end. */
		if (!start->marked &&
		    end->marked &&
		    to >= TEXT_NOON &&
		    from + TEXT_NOON < to)
			from += TEXT_NOON;

		/* "10 to 2": the end is in the afternoon. */
		if (to <= from && !end->marked && to < TEXT_NOON) {
			to += TEXT_NOON;
			if (to > TEXT_DAY_LAST)
				to = TEXT_DAY_LAST;
		}

		/* An end that is not after the start is left out. */
		if (to <= from)
			has_end = 0;
	}

	/* An hour when no end serves, within the day. */
	if (!has_end) {
		to = from + TEXT_HOUR;
		if (to > TEXT_DAY_LAST)
			to = TEXT_DAY_LAST;
	}

	/* The times. */
	when->has_time = 1;
	when->start = from;
	when->end = to;
}
