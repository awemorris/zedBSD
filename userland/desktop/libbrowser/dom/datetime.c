/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fields of a date, month, week, time and date-and-time input: what its box
 * shows and the keys fill.
 *
 * The state is the control's, not a shadow tree: one input has one box, and
 * changing a field changes only what is drawn in it.  The input's value is the
 * one truth for forms and scripts: it holds a text only when every field is
 * filled and they name a date, and is empty otherwise.  The order of the
 * fields, the separators, the placeholders of the empty ones and the month
 * names come from a small table of languages here (the Intl data of scripts
 * is made of objects, which layout and painting cannot read).
 *
 * The functions that only fill and read the fields take the state alone, so
 * that they need no document.  dom_datetime_partial only reads, as the style
 * engine asks of validity on its own threads.
 */

#include "dom/dom.h"
#include "base/os-time.h"
#include "net/net.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The latest year a date can hold, and the digits its year takes when max allows more than four. */
#define DATETIME_YEAR_MAX	275760
#define DATETIME_YEAR_DIGITS	6

/* The most units of a value or an attribute that is read; a longer one is read as empty. */
#define DATETIME_TEXT_MAX	64U

/* The most runs of digits a value holds: a date, a time and a fraction of a second. */
#define DATETIME_RUNS		7

/* A step longer than this is no step of seconds or of minutes (a step of 1e300 asks for no field). */
#define DATETIME_STEP_MAX	1.0e9

/* The languages of the table, the first of which stands for every language it does not name. */
#define DATETIME_LANGUAGES	6

/*
 * What one language shows: its tag, the pattern of each type (%Y year, %M
 * month, %D day, %W week), the placeholders of an empty year, month and day,
 * whether the time has 12 hours, what stands between a date and a time,
 * whether the month of a month input shows as a number, the month and weekday
 * names, the day a week starts on (0 Sunday, 1 Monday), the words of the
 * calendar's buttons (today, clear, and now for a time), and the word of the
 * row of a list of suggestions that opens the calendar.
 */
struct datetime_language {
	const char *tag;
	const char *date;
	const char *month;
	const char *week;
	const char *empty_year;
	const char *empty_month;
	const char *empty_day;
	int twelve_hour;
	const char *date_time;
	int month_numeric;
	const char *months[12];
	const char *weekdays[7];
	int week_start;
	const char *today;
	const char *clear;
	const char *now;
	const char *other;
};

/* The languages.  Constant for the life of the program; the first is English, which any other language takes. */
static const struct datetime_language datetime_languages[DATETIME_LANGUAGES] = {
	{ "en", "%M/%D/%Y", "%M %Y", "Week %W, %Y", "yyyy", "mm", "dd", 1, ", ", 0,
	  { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
	  { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" }, 0, "Today", "Clear", "Now", "Other\xe2\x80\xa6" },
	{ "ja", "%Y/%M/%D", "%Y\xe5\xb9\xb4%M\xe6\x9c\x88", "%Y\xe5\xb9\xb4\xe7\xac\xac%W\xe9\x80\xb1", "\xe5\xb9\xb4", "\xe6\x9c\x88", "\xe6\x97\xa5", 0, " ", 1,
	  { "1\xe6\x9c\x88", "2\xe6\x9c\x88", "3\xe6\x9c\x88", "4\xe6\x9c\x88", "5\xe6\x9c\x88", "6\xe6\x9c\x88", "7\xe6\x9c\x88", "8\xe6\x9c\x88", "9\xe6\x9c\x88", "10\xe6\x9c\x88", "11\xe6\x9c\x88", "12\xe6\x9c\x88" },
	  { "\xe6\x97\xa5", "\xe6\x9c\x88", "\xe7\x81\xab", "\xe6\xb0\xb4", "\xe6\x9c\xa8", "\xe9\x87\x91", "\xe5\x9c\x9f" }, 0, "\xe4\xbb\x8a\xe6\x97\xa5", "\xe5\x89\x8a\xe9\x99\xa4", "\xe7\x8f\xbe\xe5\x9c\xa8", "\xe3\x81\x9d\xe3\x81\xae\xe4\xbb\x96\xe2\x80\xa6" },
	{ "zh", "%Y/%M/%D", "%Y\xe5\xb9\xb4%M\xe6\x9c\x88", "%Y\xe5\xb9\xb4\xe7\xac\xac%W\xe5\x91\xa8", "\xe5\xb9\xb4", "\xe6\x9c\x88", "\xe6\x97\xa5", 0, " ", 1,
	  { "1\xe6\x9c\x88", "2\xe6\x9c\x88", "3\xe6\x9c\x88", "4\xe6\x9c\x88", "5\xe6\x9c\x88", "6\xe6\x9c\x88", "7\xe6\x9c\x88", "8\xe6\x9c\x88", "9\xe6\x9c\x88", "10\xe6\x9c\x88", "11\xe6\x9c\x88", "12\xe6\x9c\x88" },
	  { "\xe6\x97\xa5", "\xe4\xb8\x80", "\xe4\xba\x8c", "\xe4\xb8\x89", "\xe5\x9b\x9b", "\xe4\xba\x94", "\xe5\x85\xad" }, 1, "\xe4\xbb\x8a\xe5\xa4\xa9", "\xe6\xb8\x85\xe9\x99\xa4", "\xe7\x8e\xb0\xe5\x9c\xa8", "\xe5\x85\xb6\xe4\xbb\x96\xe2\x80\xa6" },
	{ "de", "%D.%M.%Y", "%M %Y", "Woche %W, %Y", "JJJJ", "MM", "TT", 0, ", ", 0,
	  { "Januar", "Februar", "M\xc3\xa4rz", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember" },
	  { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" }, 1, "Heute", "L\xc3\xb6schen", "Jetzt", "Andere\xe2\x80\xa6" },
	{ "es", "%D/%M/%Y", "%M de %Y", "Semana %W, %Y", "aaaa", "mm", "dd", 0, ", ", 0,
	  { "enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto", "septiembre", "octubre", "noviembre", "diciembre" },
	  { "dom", "lun", "mar", "mi\xc3\xa9", "jue", "vie", "s\xc3\xa1" "b" }, 1, "Hoy", "Borrar", "Ahora", "Otra\xe2\x80\xa6" },
	{ "fr", "%D/%M/%Y", "%M %Y", "Semaine %W, %Y", "aaaa", "mm", "jj", 0, ", ", 0,
	  { "janvier", "f\xc3\xa9vrier", "mars", "avril", "mai", "juin", "juillet", "ao\xc3\xbbt", "septembre", "octobre", "novembre", "d\xc3\xa9" "cembre" },
	  { "dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam." }, 1, "Aujourd'hui", "Effacer", "Maintenant", "Autre\xe2\x80\xa6" }
};

static int datetime_is_type(int type);
static int datetime_refresh(struct dom_element *element, struct dom_datetime *datetime, int reload);
static void datetime_limits(const struct dom_element *element, struct dom_datetime *datetime);
static unsigned datetime_attribute_parts(const struct dom_element *element, int type);
static int datetime_attribute_runs(const struct dom_element *element, int type, const char *name, long *runs, double *number);
static int datetime_runs(const uint16_t *units, size_t length, long *runs, int *fraction_digits);
static unsigned datetime_value_parts(int type, const uint16_t *units, size_t length);
static void datetime_add(struct dom_datetime *datetime, int kind);
static void datetime_put(struct dom_datetime *datetime, int kind, long value);
static void datetime_put_time(struct dom_datetime *datetime, const long *runs, int count, int fraction_digits);
static int datetime_minimum(const struct dom_datetime *datetime, int kind);
static int datetime_maximum(const struct dom_datetime *datetime, int kind);
static int datetime_filled(const struct dom_datetime *datetime, const struct dom_datetime_field *field);
static int datetime_value_of(const struct dom_datetime *datetime, int kind, int *value);
static void datetime_step_hour(struct dom_datetime *datetime, struct dom_datetime_field *field, int up);
static void datetime_step_minute(struct dom_datetime *datetime, struct dom_datetime_field *field, int up);
static int datetime_pattern(const struct dom_datetime *datetime, char *pattern, size_t size);
static int datetime_folded_prefix(const char *name, const char *prefix, size_t length);
static long datetime_this_year(void);

/*
 * Gives the fields of a date or time input.
 *
 * They are made from its value when first asked for, and remade from it when
 * the type or the fields its attributes ask for changed; a change of the
 * language only reorders them, keeping what was typed.  NULL for an element of
 * another type, and without memory (the input then has no fields).
 */
struct dom_datetime *
dom_datetime_of(
	struct dom_element *element)
{
	struct dom_control *control;
	struct dom_datetime *datetime;
	int type;
	int dated;
	int error;

	/* Only an input of a date or time type has fields. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return NULL;
	type = dom_input_type(element);
	dated = datetime_is_type(type);
	if (!dated)
		return NULL;

	/* The control keeps them. */
	control = dom_control_of(element);
	if (control == NULL)
		return NULL;

	/* The first asking makes them from the value. */
	if (control->datetime == NULL) {
		datetime = calloc(1, sizeof(*datetime));
		if (datetime == NULL)
			return NULL;
		datetime->current = -1;
		error = datetime_refresh(element, datetime, 1);
		if (error != 0) {
			free(datetime);
			return NULL;
		}
		control->datetime = datetime;
		return datetime;
	}

	/* Later askings remake them only when something they are made of changed. */
	datetime = control->datetime;
	error = datetime_refresh(element, datetime, 0);
	if (error != 0)
		return NULL;

	/* Succeeded: the fields are those of the input as it is now. */
	return datetime;
}

/*
 * Fills the fields from the input's value again.
 *
 * A script's value (the same one or an invalid one too), a reset and a change
 * of type call this: whatever was being typed goes, and an empty value empties
 * every field.  An input without fields keeps none.
 */
void
dom_datetime_read(
	struct dom_element *element)
{
	struct dom_datetime *datetime;
	int type;
	int dated;

	/* Fields that were never made are made from the value when first asked for. */
	if (element->control == NULL || element->control->datetime == NULL)
		return;
	datetime = element->control->datetime;

	/* An input that stopped being a date keeps its fields until it is one again, which remakes them. */
	type = dom_input_type(element);
	dated = datetime_is_type(type);
	if (!dated) {
		datetime->type = type;
		return;
	}

	/* The fields take the value's numbers; without memory they are emptied. */
	(void)datetime_refresh(element, datetime, 1);
}

/*
 * Gives the value the fields make.
 *
 * out is empty when a field is empty or they name no date (a day past its
 * month's end, a week 53 of a short year, a year past the latest); otherwise
 * it holds the text in the form a number of the type is written in.
 */
int
dom_datetime_value(
	struct dom_element *element,
	struct wb_units *out)
{
	const struct dom_datetime *datetime;
	uint16_t units[DATETIME_TEXT_MAX];
	char text[DATETIME_TEXT_MAX];
	double number;
	size_t length;
	size_t index;
	int made;
	int type;
	int dated;
	int error;

	/* An input without fields (of another type) makes no value. */
	wb_units_clear(out);
	datetime = dom_datetime_of(element);
	if (datetime == NULL) {
		type = dom_input_type(element);
		dated = datetime_is_type(type);
		if (dated)
			return ENOMEM;
		return 0;
	}

	/* The text of the filled fields. */
	made = dom_datetime_text(datetime, text, sizeof(text));
	if (!made)
		return 0;
	length = strlen(text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];

	/* A date that does not exist has no value. */
	error = dom_input_number(datetime->type, units, length, &number);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Written as the type writes its numbers. */
	error = dom_input_number_text(datetime->type, number, out);
	if (error != 0)
		return error;

	/* Succeeded: out holds the value. */
	return 0;
}

/*
 * Tells whether an input holds a part of a date: at least one field filled
 * while the fields make no value.
 *
 * Only reads the document: it neither makes nor remakes the fields.
 */
int
dom_datetime_partial(
	const struct dom_element *element)
{
	const struct dom_datetime *datetime;
	uint16_t units[DATETIME_TEXT_MAX];
	char text[DATETIME_TEXT_MAX];
	double number;
	size_t length;
	size_t index;
	int any;
	int filled;
	int made;
	int type;
	int error;

	/* Only fields made for the type the input has now count. */
	if (element->control == NULL || element->control->datetime == NULL)
		return 0;
	datetime = element->control->datetime;
	type = dom_input_type(element);
	if (datetime->type != type)
		return 0;

	/* At least one field has a number that counts. */
	any = 0;
	for (index = 0; index < (size_t)datetime->count; index++) {
		filled = datetime_filled(datetime, &datetime->fields[index]);
		if (filled)
			any = 1;
	}
	if (!any)
		return 0;

	/* A value the fields make is no partial one. */
	made = dom_datetime_text(datetime, text, sizeof(text));
	if (!made)
		return 1;
	length = strlen(text);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	error = dom_input_number(type, units, length, &number);
	if (error != 0)
		return 1;

	/* Succeeded: the fields make a value. */
	return 0;
}

/*
 * Gives the table's index of a language tag, by its primary subtag; a language
 * the table does not name takes English.
 */
unsigned long
dom_datetime_language(
	const char *tag)
{
	const char *name;
	size_t length;
	size_t named;
	unsigned long index;
	int same;

	/* The primary subtag, up to the first hyphen. */
	for (length = 0; tag[length] != '\0' && tag[length] != '-'; length++)
		continue;

	/* The language of the table with that name. */
	for (index = 0; index < DATETIME_LANGUAGES; index++) {
		name = datetime_languages[index].tag;
		named = strlen(name);
		if (named != length)
			continue;
		same = datetime_folded_prefix(name, tag, length);
		if (same)
			return index;
	}

	/* Succeeded: any other language reads as English. */
	return 0;
}

/* Gives the names and words a calendar of a language shows. */
void
dom_datetime_words(
	unsigned long language,
	struct dom_datetime_words *words)
{
	const struct datetime_language *entry;

	/* A number past the table reads as English. */
	entry = &datetime_languages[language < DATETIME_LANGUAGES ? language : 0];
	words->months = entry->months;
	words->weekdays = entry->weekdays;
	words->month_pattern = entry->month;
	words->month_numeric = entry->month_numeric;
	words->week_start = entry->week_start;
	words->today = entry->today;
	words->clear = entry->clear;
	words->now = entry->now;
	words->other = entry->other;
}

/*
 * Writes the title of a month, such as December 2026, in the order a month
 * input of the language shows it.
 */
void
dom_datetime_month_title(
	unsigned long language,
	long year,
	int month,
	char *text,
	size_t size)
{
	const struct datetime_language *entry;
	const char *pattern;
	size_t at;
	int written;

	/* Each part of the month pattern, the month by its name or its number. */
	entry = &datetime_languages[language < DATETIME_LANGUAGES ? language : 0];
	at = 0;
	text[0] = '\0';
	for (pattern = entry->month; *pattern != '\0' && at + 1U < size; pattern++) {
		written = 0;
		if (pattern[0] == '%' && pattern[1] == 'Y') {
			written = snprintf(text + at, size - at, "%ld", year);
			pattern++;
		} else if (pattern[0] == '%' && pattern[1] == 'M') {
			if (entry->month_numeric)
				written = snprintf(text + at, size - at, "%d", month);
			else
				written = snprintf(text + at, size - at, "%s", entry->months[month - 1]);
			pattern++;
		} else {
			written = snprintf(text + at, size - at, "%c", *pattern);
		}
		if (written < 0)
			break;
		at += (size_t)written;
	}
}

/*
 * Makes empty fields for a type in a language, with the optional time fields
 * parts names; the limits of the keys are those of an input without
 * attributes.
 */
void
dom_datetime_build(
	struct dom_datetime *datetime,
	int type,
	unsigned long language,
	unsigned parts)
{
	int twelve;

	/* An empty state of the type. */
	memset(datetime, 0, sizeof(*datetime));
	datetime->current = -1;
	datetime->type = type;
	datetime->language = language;
	datetime->parts = parts;
	datetime->year_digits = DATETIME_YEAR_DIGITS;
	datetime->month_low = 1;
	datetime->month_high = 12;
	datetime->minute_step = 1;
	datetime->this_year = 1970;

	/* The fields of the date, in the order of the kinds. */
	if (type != DOM_INPUT_TIME)
		datetime_add(datetime, DOM_DATETIME_YEAR);
	if (type == DOM_INPUT_DATE || type == DOM_INPUT_MONTH || type == DOM_INPUT_DATETIME_LOCAL)
		datetime_add(datetime, DOM_DATETIME_MONTH);
	if (type == DOM_INPUT_DATE || type == DOM_INPUT_DATETIME_LOCAL)
		datetime_add(datetime, DOM_DATETIME_DAY);
	if (type == DOM_INPUT_WEEK)
		datetime_add(datetime, DOM_DATETIME_WEEK);
	if (type != DOM_INPUT_TIME && type != DOM_INPUT_DATETIME_LOCAL)
		return;

	/* The fields of the time. */
	datetime_add(datetime, DOM_DATETIME_HOUR);
	datetime_add(datetime, DOM_DATETIME_MINUTE);
	if ((parts & (DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS)) != 0U)
		datetime_add(datetime, DOM_DATETIME_SECOND);
	if ((parts & DOM_DATETIME_WITH_MILLISECONDS) != 0U)
		datetime_add(datetime, DOM_DATETIME_MILLISECOND);
	twelve = datetime_languages[language].twelve_hour;
	if (twelve)
		datetime_add(datetime, DOM_DATETIME_MERIDIEM);
}

/*
 * Fills the fields from a value of their type, and empties them all for an
 * empty value or one that is not of the type; what was typed goes.
 */
void
dom_datetime_load(
	struct dom_datetime *datetime,
	const uint16_t *units,
	size_t length)
{
	long runs[DATETIME_RUNS];
	double number;
	int fraction_digits;
	int count;
	int index;
	int error;

	/* Every field starts empty. */
	for (index = 0; index < datetime->count; index++) {
		datetime->fields[index].has = 0;
		datetime->fields[index].value = 0;
	}
	datetime->typed = 0;
	datetime->letter_count = 0;

	/* Only a value of the type fills them. */
	if (length == 0 || length > DATETIME_TEXT_MAX)
		return;
	error = dom_input_number(datetime->type, units, length, &number);
	if (error != 0)
		return;

	/* The value's numbers, in the order its grammar writes them. */
	count = datetime_runs(units, length, runs, &fraction_digits);
	switch (datetime->type) {
	case DOM_INPUT_DATE:
		datetime_put(datetime, DOM_DATETIME_YEAR, runs[0]);
		datetime_put(datetime, DOM_DATETIME_MONTH, runs[1]);
		datetime_put(datetime, DOM_DATETIME_DAY, runs[2]);
		break;
	case DOM_INPUT_MONTH:
		datetime_put(datetime, DOM_DATETIME_YEAR, runs[0]);
		datetime_put(datetime, DOM_DATETIME_MONTH, runs[1]);
		break;
	case DOM_INPUT_WEEK:
		datetime_put(datetime, DOM_DATETIME_YEAR, runs[0]);
		datetime_put(datetime, DOM_DATETIME_WEEK, runs[1]);
		break;
	case DOM_INPUT_TIME:
		datetime_put_time(datetime, runs, count, fraction_digits);
		break;
	case DOM_INPUT_DATETIME_LOCAL:
		datetime_put(datetime, DOM_DATETIME_YEAR, runs[0]);
		datetime_put(datetime, DOM_DATETIME_MONTH, runs[1]);
		datetime_put(datetime, DOM_DATETIME_DAY, runs[2]);
		datetime_put_time(datetime, runs + 3, count - 3, fraction_digits);
		break;
	default:
		break;
	}
}

/*
 * Writes the value text the fields name.  Returns 1 when every field is
 * filled (the date may still not exist), else 0 with an empty text.
 */
int
dom_datetime_text(
	const struct dom_datetime *datetime,
	char *text,
	size_t size)
{
	int year;
	int month;
	int day;
	int week;
	int hour;
	int minute;
	int second;
	int millisecond;
	int meridiem;
	int timed;
	int found;
	int filled;
	int index;
	size_t at;

	/* Every field must be filled. */
	text[0] = '\0';
	for (index = 0; index < datetime->count; index++) {
		filled = datetime_filled(datetime, &datetime->fields[index]);
		if (!filled)
			return 0;
	}

	/* The numbers of the fields; a field the type does not have reads as 0. */
	(void)datetime_value_of(datetime, DOM_DATETIME_YEAR, &year);
	(void)datetime_value_of(datetime, DOM_DATETIME_MONTH, &month);
	(void)datetime_value_of(datetime, DOM_DATETIME_DAY, &day);
	(void)datetime_value_of(datetime, DOM_DATETIME_WEEK, &week);
	(void)datetime_value_of(datetime, DOM_DATETIME_MINUTE, &minute);
	(void)datetime_value_of(datetime, DOM_DATETIME_SECOND, &second);
	(void)datetime_value_of(datetime, DOM_DATETIME_MILLISECOND, &millisecond);
	timed = datetime_value_of(datetime, DOM_DATETIME_HOUR, &hour);
	found = datetime_value_of(datetime, DOM_DATETIME_MERIDIEM, &meridiem);
	if (found)
		hour = hour % 12 + 12 * meridiem;

	/* The date part. */
	switch (datetime->type) {
	case DOM_INPUT_DATE:
	case DOM_INPUT_DATETIME_LOCAL:
		snprintf(text, size, "%04d-%02d-%02d", year, month, day);
		break;
	case DOM_INPUT_MONTH:
		snprintf(text, size, "%04d-%02d", year, month);
		break;
	case DOM_INPUT_WEEK:
		snprintf(text, size, "%04d-W%02d", year, week);
		break;
	default:
		break;
	}
	if (!timed)
		return 1;

	/* The time part, as few fields as say it. */
	at = strlen(text);
	if (datetime->type == DOM_INPUT_DATETIME_LOCAL && at + 1U < size) {
		text[at] = 'T';
		at++;
		text[at] = '\0';
	}
	if (millisecond != 0)
		snprintf(text + at, size - at, "%02d:%02d:%02d.%03d", hour, minute, second, millisecond);
	else if (second != 0)
		snprintf(text + at, size - at, "%02d:%02d:%02d", hour, minute, second);
	else
		snprintf(text + at, size - at, "%02d:%02d", hour, minute);

	/* Succeeded: the text names every field. */
	return 1;
}

/*
 * Lists what the box shows, in order: the fields by their index and the
 * separators between them.  Returns how many were written (at most limit).
 */
int
dom_datetime_pieces(
	const struct dom_datetime *datetime,
	struct dom_datetime_piece *pieces,
	int limit)
{
	char pattern[64];
	int count;
	int kind;
	int field;
	int open;
	size_t index;
	size_t used;

	/* The pattern of the type in the language. */
	count = datetime_pattern(datetime, pattern, sizeof(pattern));
	if (!count)
		return 0;

	/* Each % letter is a field; the text between two is one separator. */
	count = 0;
	open = 0;
	used = 0;
	for (index = 0; pattern[index] != '\0'; index++) {
		if (pattern[index] != '%') {
			/* A separator's character joins the separator being read. */
			if (!open) {
				if (count >= limit)
					break;
				pieces[count].field = -1;
				count++;
				open = 1;
				used = 0;
			}
			if (used + 1U < sizeof(pieces[0].literal)) {
				pieces[count - 1].literal[used] = pattern[index];
				used++;
			}
			pieces[count - 1].literal[used] = '\0';
			continue;
		}

		/* The letter names the kind of the field. */
		index++;
		open = 0;
		switch (pattern[index]) {
		case 'Y':
			kind = DOM_DATETIME_YEAR;
			break;
		case 'M':
			kind = DOM_DATETIME_MONTH;
			break;
		case 'D':
			kind = DOM_DATETIME_DAY;
			break;
		case 'W':
			kind = DOM_DATETIME_WEEK;
			break;
		case 'h':
			kind = DOM_DATETIME_HOUR;
			break;
		case 'm':
			kind = DOM_DATETIME_MINUTE;
			break;
		case 's':
			kind = DOM_DATETIME_SECOND;
			break;
		case 'f':
			kind = DOM_DATETIME_MILLISECOND;
			break;
		default:
			kind = DOM_DATETIME_MERIDIEM;
			break;
		}
		field = dom_datetime_find(datetime, kind);
		if (field < 0)
			continue;
		if (count >= limit)
			break;
		pieces[count].field = field;
		pieces[count].literal[0] = '\0';
		count++;
	}

	/* Succeeded: the pieces are listed. */
	return count;
}

/*
 * Writes what one field shows: its number with leading zeros, a month's name
 * in a month input of a language that names them, AM or PM, or the
 * placeholder of an empty field.
 */
void
dom_datetime_field_text(
	const struct dom_datetime *datetime,
	int field,
	char *text,
	size_t size)
{
	const struct datetime_language *language;
	const struct dom_datetime_field *shown;
	const char *empty;
	int filled;
	int named;

	/* The field and its language. */
	shown = &datetime->fields[field];
	language = &datetime_languages[datetime->language];
	filled = datetime_filled(datetime, shown);

	/* A month input of a language with month names shows the name, or dashes. */
	named = 0;
	if (datetime->type == DOM_INPUT_MONTH && !language->month_numeric)
		named = 1;

	/* An empty field shows the placeholder of its kind. */
	if (!shown->has) {
		switch (shown->kind) {
		case DOM_DATETIME_YEAR:
			empty = language->empty_year;
			if (datetime->type == DOM_INPUT_MONTH || datetime->type == DOM_INPUT_WEEK)
				empty = "----";
			break;
		case DOM_DATETIME_MONTH:
			empty = language->empty_month;
			if (datetime->type == DOM_INPUT_MONTH) {
				empty = "--";
				if (named)
					empty = "---------";
			}
			break;
		case DOM_DATETIME_DAY:
			empty = language->empty_day;
			break;
		case DOM_DATETIME_MILLISECOND:
			empty = "---";
			break;
		default:
			empty = "--";
			break;
		}
		snprintf(text, size, "%s", empty);
		return;
	}

	/* A filled field shows its number as wide as its kind. */
	switch (shown->kind) {
	case DOM_DATETIME_YEAR:
		snprintf(text, size, "%04d", shown->value);
		break;
	case DOM_DATETIME_MONTH:
		if (named && filled) {
			snprintf(text, size, "%s", language->months[shown->value - 1]);
			break;
		}
		snprintf(text, size, "%02d", shown->value);
		break;
	case DOM_DATETIME_MILLISECOND:
		snprintf(text, size, "%03d", shown->value);
		break;
	case DOM_DATETIME_MERIDIEM:
		snprintf(text, size, "%s", shown->value ? "PM" : "AM");
		break;
	default:
		snprintf(text, size, "%02d", shown->value);
		break;
	}
}

/* Gives the index of the field of a kind, or -1 when the input has none. */
int
dom_datetime_find(
	const struct dom_datetime *datetime,
	int kind)
{
	int index;

	/* The fields are few: each is looked at. */
	for (index = 0; index < datetime->count; index++) {
		if (datetime->fields[index].kind == kind)
			return index;
	}

	/* The input has no field of the kind. */
	return -1;
}

/* Lists the fields' indexes in the order the box shows them.  Returns how many. */
int
dom_datetime_order(
	const struct dom_datetime *datetime,
	int *order,
	int limit)
{
	struct dom_datetime_piece pieces[DOM_DATETIME_PIECE_MAX];
	int pieces_count;
	int count;
	int index;

	/* The fields among what the box shows. */
	pieces_count = dom_datetime_pieces(datetime, pieces, DOM_DATETIME_PIECE_MAX);
	count = 0;
	for (index = 0; index < pieces_count; index++) {
		if (pieces[index].field < 0)
			continue;
		if (count >= limit)
			break;
		order[count] = pieces[index].field;
		count++;
	}

	/* Succeeded: the order is listed. */
	return count;
}

/*
 * Types a digit into the current field.
 *
 * The digit follows the ones typed before in the same field, else starts a new
 * number.  The field is done, and the next one becomes current, when it has
 * all its digits or one more could only pass its largest number.  A year in
 * the last field rolls on: a further digit keeps its last digits.
 */
void
dom_datetime_digit(
	struct dom_datetime *datetime,
	int digit)
{
	struct dom_datetime_field *field;
	int digits;
	int largest;
	int smallest;
	int limit;
	int twelve;
	int meridiem;
	int done;
	int moved;
	int index;

	/* Only a field takes digits. */
	if (datetime->current < 0 || datetime->current >= datetime->count)
		return;
	field = &datetime->fields[datetime->current];
	datetime->letter_count = 0;
	if (field->kind == DOM_DATETIME_MERIDIEM) {
		/* 1 is AM and 2 is PM. */
		if (digit != 1 && digit != 2)
			return;
		field->value = digit - 1;
		field->has = 1;
		(void)dom_datetime_move(datetime, 1);
		return;
	}

	/* How many digits the field takes and its ends. */
	digits = 2;
	if (field->kind == DOM_DATETIME_YEAR)
		digits = datetime->year_digits;
	else if (field->kind == DOM_DATETIME_MILLISECOND)
		digits = 3;
	largest = datetime_maximum(datetime, field->kind);
	smallest = datetime_minimum(datetime, field->kind);
	twelve = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM) >= 0;

	/* The digit follows the number typed, or starts a new one. */
	if (datetime->typed == 0) {
		field->value = digit;
		datetime->typed = 1;
	} else if (datetime->typed >= digits) {
		/* Only a year in the last field stays full: it keeps its last digits. */
		limit = 1;
		for (index = 0; index < digits; index++)
			limit *= 10;
		field->value = (field->value * 10 + digit) % limit;
	} else {
		field->value = field->value * 10 + digit;
		datetime->typed++;
	}
	field->has = 1;

	/* 1 then 3 to 9 in a 12 hour field is 13 to 19 o'clock: 1 to 7 in the afternoon. */
	if (field->kind == DOM_DATETIME_HOUR && twelve && field->value >= 13 && field->value <= 19) {
		field->value -= 12;
		meridiem = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM);
		datetime->fields[meridiem].value = 1;
		datetime->fields[meridiem].has = 1;
	}

	/* Past the largest, the largest; a year past the latest is shown as typed and makes no value. */
	if (field->kind != DOM_DATETIME_YEAR && field->value > largest)
		field->value = largest;

	/* Whether more digits could follow. */
	done = 0;
	if (datetime->typed >= digits)
		done = 1;
	else if (field->value * 10 > largest)
		done = 1;
	if (!done)
		return;

	/* A field left at 0 takes its least number (a 12 hour field takes 12). */
	if (field->value < smallest) {
		field->value = smallest;
		if (field->kind == DOM_DATETIME_HOUR && twelve)
			field->value = 12;
	}

	/* On to the next field; a year in the last field waits, full. */
	moved = dom_datetime_move(datetime, 1);
	if (!moved && field->kind == DOM_DATETIME_YEAR)
		datetime->typed = digits;
}

/*
 * Types a letter into the current field: a or p chooses AM or PM, and in the
 * month field of a month input the letters typed in a row choose the first
 * month whose name starts with them.  Other fields take none.
 */
void
dom_datetime_letter(
	struct dom_datetime *datetime,
	int letter)
{
	const struct datetime_language *language;
	struct dom_datetime_field *field;
	int month;
	int matched;
	int attempt;

	/* Only a field takes letters. */
	if (datetime->current < 0 || datetime->current >= datetime->count)
		return;
	field = &datetime->fields[datetime->current];

	/* a and p choose the half of the day, as 1 and 2 do. */
	if (field->kind == DOM_DATETIME_MERIDIEM) {
		if (letter == 'a' || letter == 'A')
			dom_datetime_digit(datetime, 1);
		else if (letter == 'p' || letter == 'P')
			dom_datetime_digit(datetime, 2);
		return;
	}

	/* Besides, only the month of a month input is named. */
	if (datetime->type != DOM_INPUT_MONTH || field->kind != DOM_DATETIME_MONTH)
		return;
	datetime->typed = 0;

	/* The letters typed so far and this one; when no month starts with them, this one alone. */
	language = &datetime_languages[datetime->language];
	if (datetime->letter_count + 1U >= sizeof(datetime->letters))
		datetime->letter_count = 0;
	datetime->letters[datetime->letter_count] = (char)letter;
	datetime->letter_count++;
	for (attempt = 0; attempt < 2; attempt++) {
		for (month = 0; month < 12; month++) {
			matched = datetime_folded_prefix(language->months[month], datetime->letters, datetime->letter_count);
			if (matched) {
				field->value = month + 1;
				field->has = 1;
				return;
			}
		}
		datetime->letters[0] = (char)letter;
		datetime->letter_count = 1;
	}
	datetime->letter_count = 0;
}

/*
 * Steps the current field up or down by one (a minute by the input's minute
 * step), going round at its ends.  An empty field takes its least number going
 * up and its largest going down, a year this year.
 */
void
dom_datetime_step(
	struct dom_datetime *datetime,
	int up)
{
	struct dom_datetime_field *field;
	int low;
	int high;
	int filled;

	/* Only a field steps. */
	if (datetime->current < 0 || datetime->current >= datetime->count)
		return;
	field = &datetime->fields[datetime->current];
	datetime->typed = 0;
	datetime->letter_count = 0;

	/* The hour runs through the day with the meridiem, and the minute on the step. */
	if (field->kind == DOM_DATETIME_HOUR) {
		datetime_step_hour(datetime, field, up);
		return;
	}
	if (field->kind == DOM_DATETIME_MINUTE) {
		datetime_step_minute(datetime, field, up);
		return;
	}

	/* The ends; the months are those of min and max when both are in one year, which then is the only year. */
	filled = datetime_filled(datetime, field);
	low = datetime_minimum(datetime, field->kind);
	high = datetime_maximum(datetime, field->kind);
	if (field->kind == DOM_DATETIME_MONTH) {
		low = datetime->month_low;
		high = datetime->month_high;
	}
	if (field->kind == DOM_DATETIME_YEAR && datetime->year_fixed != 0) {
		low = datetime->year_fixed;
		high = datetime->year_fixed;
	}

	/* An empty field takes an end (a year this year), a filled one the next number round the ends. */
	if (!filled) {
		if (field->kind == DOM_DATETIME_YEAR && datetime->year_fixed == 0)
			field->value = (int)datetime->this_year;
		else if (up)
			field->value = low;
		else
			field->value = high;
	} else if (up) {
		field->value++;
		if (field->value > high || field->value < low)
			field->value = low;
	} else {
		field->value--;
		if (field->value < low || field->value > high)
			field->value = high;
	}
	field->has = 1;
}

/* Empties the current field. */
void
dom_datetime_clear(
	struct dom_datetime *datetime)
{
	struct dom_datetime_field *field;

	/* Only a field is emptied. */
	if (datetime->current < 0 || datetime->current >= datetime->count)
		return;
	field = &datetime->fields[datetime->current];
	field->has = 0;
	field->value = 0;
	datetime->typed = 0;
	datetime->letter_count = 0;
}

/*
 * Ends the typing into the current field: a field left at 0 takes its least
 * number, and the next digit starts a new one.
 */
void
dom_datetime_finish(
	struct dom_datetime *datetime)
{
	struct dom_datetime_field *field;
	int smallest;
	int twelve;

	/* Nothing is being typed without a field. */
	datetime->typed = 0;
	datetime->letter_count = 0;
	if (datetime->current < 0 || datetime->current >= datetime->count)
		return;
	field = &datetime->fields[datetime->current];
	if (!field->has)
		return;

	/* A number below the least is a 0 typed and left. */
	smallest = datetime_minimum(datetime, field->kind);
	if (field->value >= smallest)
		return;
	field->value = smallest;
	twelve = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM) >= 0;
	if (field->kind == DOM_DATETIME_HOUR && twelve)
		field->value = 12;
}

/*
 * Makes the field before (direction -1) or after (1) the current one current,
 * in the order the box shows them, ending the typing.  Returns 0 and stays
 * when there is none that way; without a current field, the first (or last)
 * one becomes current.
 */
int
dom_datetime_move(
	struct dom_datetime *datetime,
	int direction)
{
	int order[DOM_DATETIME_FIELD_MAX];
	int count;
	int place;
	int index;

	/* The typing ends wherever the move goes. */
	dom_datetime_finish(datetime);
	count = dom_datetime_order(datetime, order, DOM_DATETIME_FIELD_MAX);
	if (count == 0)
		return 0;

	/* Where the current field stands in the order. */
	place = -1;
	for (index = 0; index < count; index++) {
		if (order[index] == datetime->current)
			place = index;
	}
	if (place < 0) {
		if (direction > 0)
			datetime->current = order[0];
		else
			datetime->current = order[count - 1];
		return 1;
	}

	/* The neighbor, if there is one. */
	place += direction;
	if (place < 0 || place >= count)
		return 0;
	datetime->current = order[place];

	/* Succeeded: another field is current. */
	return 1;
}

/* Tells whether an input type has fields. */
static int
datetime_is_type(
	int type)
{
	if (type == DOM_INPUT_DATE)
		return 1;
	if (type == DOM_INPUT_MONTH)
		return 1;
	if (type == DOM_INPUT_WEEK)
		return 1;
	if (type == DOM_INPUT_TIME)
		return 1;
	if (type == DOM_INPUT_DATETIME_LOCAL)
		return 1;

	return 0;
}

/*
 * Brings the fields up to date with their input: they are remade from the value
 * when reload asks, or when the type or the optional fields changed, and only
 * reordered (keeping what was typed) when the language did.  0 or ENOMEM.
 */
static int
datetime_refresh(
	struct dom_element *element,
	struct dom_datetime *datetime,
	int reload)
{
	struct dom_datetime previous;
	struct wb_units value;
	unsigned long language;
	unsigned parts;
	int type;
	int current_kind;
	int index;
	int field;
	int error;

	/* What the fields are made of now. */
	type = dom_input_type(element);
	language = dom_datetime_language(net_language());
	parts = datetime_attribute_parts(element, type);
	if (type != datetime->type || (parts | datetime->value_parts) != datetime->parts)
		reload = 1;

	/* Only a change of the language keeps the numbers typed, and the current field by its kind. */
	previous = *datetime;
	current_kind = -1;
	if (previous.current >= 0 && previous.current < previous.count)
		current_kind = previous.fields[previous.current].kind;
	wb_units_init(&value);
	if (reload) {
		error = dom_control_value(element, &value);
		if (error != 0) {
			wb_units_release(&value);
			return error;
		}
		previous.value_parts = datetime_value_parts(type, value.data, value.length);
	}

	/* Remade: the same fields when nothing of their shape changed. */
	if (reload || language != previous.language) {
		dom_datetime_build(datetime, type, language, parts | previous.value_parts);
		datetime->value_parts = previous.value_parts;
		if (reload) {
			dom_datetime_load(datetime, value.data, value.length);
		} else {
			for (index = 0; index < previous.count; index++) {
				field = dom_datetime_find(datetime, previous.fields[index].kind);
				if (field >= 0)
					datetime->fields[field] = previous.fields[index];
			}
		}

		/* The current field is kept by its kind, the indicator as it was. */
		if (previous.current >= 0 && previous.current >= previous.count)
			datetime->current = datetime->count;
		else if (current_kind >= 0)
			datetime->current = dom_datetime_find(datetime, current_kind);
	}
	wb_units_release(&value);

	/* The attributes' limits, which change without remaking the fields. */
	datetime_limits(element, datetime);

	/* Succeeded: the fields are up to date. */
	return 0;
}

/* Reads what the input's min, max and step make of the keys. */
static void
datetime_limits(
	const struct dom_element *element,
	struct dom_datetime *datetime)
{
	long low[DATETIME_RUNS];
	long high[DATETIME_RUNS];
	double minimum;
	double maximum;
	double step;
	int has_low;
	int has_high;
	int month;
	int error;

	/* A max in four digits keeps the year in four. */
	datetime->year_digits = DATETIME_YEAR_DIGITS;
	datetime->year_fixed = 0;
	datetime->month_low = 1;
	datetime->month_high = 12;
	datetime->this_year = datetime_this_year();
	has_low = 0;
	has_high = 0;
	month = dom_datetime_find(datetime, DOM_DATETIME_MONTH);
	if (datetime->type != DOM_INPUT_TIME) {
		has_low = datetime_attribute_runs(element, datetime->type, "min", low, &minimum);
		has_high = datetime_attribute_runs(element, datetime->type, "max", high, &maximum);
		if (has_high && high[0] <= 9999)
			datetime->year_digits = 4;
	}

	/* A min and max in one year (the min not past the max) leave that year, and the months between them. */
	if (has_low && has_high && low[0] == high[0] && minimum <= maximum) {
		datetime->year_fixed = (int)low[0];
		if (month >= 0) {
			datetime->month_low = (int)low[1];
			datetime->month_high = (int)high[1];
		}
	}

	/* A minute step of seconds that divides the hour; any other step moves by one. */
	datetime->minute_step = 1;
	error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "step", &step);
	if (error != 0 || !(step >= 60.0) || step > 3600.0)
		return;
	if (fmod(step, 60.0) == 0.0 && fmod(3600.0, step) == 0.0)
		datetime->minute_step = (int)(step / 60.0);
}

/* Tells the optional time fields the input's step and min ask for. */
static unsigned
datetime_attribute_parts(
	const struct dom_element *element,
	int type)
{
	double step;
	double start;
	unsigned parts;
	int error;

	/* Only a time has them. */
	if (type != DOM_INPUT_TIME && type != DOM_INPUT_DATETIME_LOCAL)
		return 0;

	/* A step that is not whole minutes asks for seconds, a fraction of a second for milliseconds. */
	parts = 0;
	error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "step", &step);
	if (error == 0 && step > 0.0 && step < DATETIME_STEP_MAX) {
		if (fmod(step, 60.0) != 0.0)
			parts |= DOM_DATETIME_WITH_SECONDS;
		if (fmod(step, 1.0) != 0.0)
			parts |= DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS;
	}

	/* So does a min with seconds. */
	error = dom_input_attribute_number(element, type, "min", &start);
	if (error == 0) {
		if (fmod(start, 60000.0) != 0.0)
			parts |= DOM_DATETIME_WITH_SECONDS;
		if (fmod(start, 1000.0) != 0.0)
			parts |= DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS;
	}

	/* Succeeded: the fields asked for. */
	return parts;
}

/* Reads the numbers of a min or max attribute that is of the type; 0 when it has none. */
static int
datetime_attribute_runs(
	const struct dom_element *element,
	int type,
	const char *name,
	long *runs,
	double *number)
{
	struct vm_string *attribute;
	uint16_t units[DATETIME_TEXT_MAX];
	size_t index;
	int fraction_digits;
	int error;

	/* Only an attribute that reads as the type counts. */
	error = dom_input_attribute_number(element, type, name, number);
	if (error != 0)
		return 0;
	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL || attribute->length > DATETIME_TEXT_MAX)
		return 0;
	for (index = 0; index < attribute->length; index++)
		units[index] = vm_string_at(attribute, index);
	(void)datetime_runs(units, attribute->length, runs, &fraction_digits);

	/* Succeeded: the numbers are read. */
	return 1;
}

/*
 * Reads the runs of digits of a value of a date or time type, in order; runs
 * the text does not hold are 0.  *fraction_digits is how many digits the last
 * run has.  Returns how many runs there are.
 */
static int
datetime_runs(
	const uint16_t *units,
	size_t length,
	long *runs,
	int *fraction_digits)
{
	size_t index;
	int count;
	int digits;

	for (count = 0; count < DATETIME_RUNS; count++)
		runs[count] = 0;

	/* Each run of digits is one number. */
	count = 0;
	digits = 0;
	*fraction_digits = 0;
	for (index = 0; index < length && count < DATETIME_RUNS; index++) {
		if (units[index] < '0' || units[index] > '9') {
			if (digits != 0)
				count++;
			digits = 0;
			continue;
		}
		if (runs[count] <= DATETIME_YEAR_MAX)
			runs[count] = runs[count] * 10 + (long)(units[index] - '0');
		digits++;
		*fraction_digits = digits;
	}
	if (digits != 0 && count < DATETIME_RUNS)
		count++;

	/* Succeeded: the runs are read. */
	return count;
}

/* Tells the optional time fields a value asks for: seconds or a fraction that are not 0. */
static unsigned
datetime_value_parts(
	int type,
	const uint16_t *units,
	size_t length)
{
	double number;
	unsigned parts;
	int error;

	/* Only a time value has them. */
	if (type != DOM_INPUT_TIME && type != DOM_INPUT_DATETIME_LOCAL)
		return 0;
	if (length == 0 || length > DATETIME_TEXT_MAX)
		return 0;
	error = dom_input_number(type, units, length, &number);
	if (error != 0)
		return 0;

	/* What is left of the minute and of the second. */
	parts = 0;
	if (fmod(number, 60000.0) != 0.0)
		parts |= DOM_DATETIME_WITH_SECONDS;
	if (fmod(number, 1000.0) != 0.0)
		parts |= DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS;

	/* Succeeded: the fields asked for. */
	return parts;
}

/* Appends an empty field of a kind. */
static void
datetime_add(
	struct dom_datetime *datetime,
	int kind)
{
	datetime->fields[datetime->count].kind = (unsigned char)kind;
	datetime->count++;
}

/* Fills the field of a kind, if the input has one. */
static void
datetime_put(
	struct dom_datetime *datetime,
	int kind,
	long value)
{
	int field;

	field = dom_datetime_find(datetime, kind);
	if (field < 0)
		return;
	datetime->fields[field].value = (int)value;
	datetime->fields[field].has = 1;
}

/* Fills the fields of a time from its runs: the hour, the minute, the seconds and their fraction. */
static void
datetime_put_time(
	struct dom_datetime *datetime,
	const long *runs,
	int count,
	int fraction_digits)
{
	long hour;
	long millisecond;
	int meridiem;
	int digits;

	/* The hour, split into 12 hours and a meridiem in a language with 12. */
	hour = runs[0];
	meridiem = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM);
	if (meridiem >= 0) {
		datetime_put(datetime, DOM_DATETIME_MERIDIEM, hour / 12);
		hour %= 12;
		if (hour == 0)
			hour = 12;
	}
	datetime_put(datetime, DOM_DATETIME_HOUR, hour);
	datetime_put(datetime, DOM_DATETIME_MINUTE, runs[1]);

	/* The seconds, and the fraction in milliseconds (one digit is tenths). */
	datetime_put(datetime, DOM_DATETIME_SECOND, count > 2 ? runs[2] : 0);
	millisecond = 0;
	if (count > 3) {
		millisecond = runs[3];
		for (digits = fraction_digits; digits < 3; digits++)
			millisecond *= 10;
	}
	datetime_put(datetime, DOM_DATETIME_MILLISECOND, millisecond);
}

/* Tells the least number of a field. */
static int
datetime_minimum(
	const struct dom_datetime *datetime,
	int kind)
{
	int meridiem;

	switch (kind) {
	case DOM_DATETIME_YEAR:
	case DOM_DATETIME_MONTH:
	case DOM_DATETIME_DAY:
	case DOM_DATETIME_WEEK:
		return 1;
	case DOM_DATETIME_HOUR:
		meridiem = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM);
		if (meridiem >= 0)
			return 1;
		return 0;
	default:
		break;
	}

	/* Succeeded: a minute, a second, a millisecond and a meridiem start at 0. */
	return 0;
}

/* Tells the largest number of a field. */
static int
datetime_maximum(
	const struct dom_datetime *datetime,
	int kind)
{
	int meridiem;

	switch (kind) {
	case DOM_DATETIME_YEAR:
		return DATETIME_YEAR_MAX;
	case DOM_DATETIME_MONTH:
		return 12;
	case DOM_DATETIME_DAY:
		return 31;
	case DOM_DATETIME_WEEK:
		return 53;
	case DOM_DATETIME_HOUR:
		meridiem = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM);
		if (meridiem >= 0)
			return 12;
		return 23;
	case DOM_DATETIME_MILLISECOND:
		return 999;
	case DOM_DATETIME_MERIDIEM:
		return 1;
	default:
		break;
	}

	/* Succeeded: a minute and a second end at 59. */
	return 59;
}

/* Tells whether a field holds a number that counts. */
static int
datetime_filled(
	const struct dom_datetime *datetime,
	const struct dom_datetime_field *field)
{
	int smallest;

	if (!field->has)
		return 0;
	smallest = datetime_minimum(datetime, field->kind);
	if (field->value < smallest)
		return 0;

	return 1;
}

/* Gives the number of the field of a kind (0 without one); returns whether the input has one. */
static int
datetime_value_of(
	const struct dom_datetime *datetime,
	int kind,
	int *value)
{
	int field;

	*value = 0;
	field = dom_datetime_find(datetime, kind);
	if (field < 0)
		return 0;
	*value = datetime->fields[field].value;

	return 1;
}

/* Steps the hour: through the whole day with a filled meridiem, else round its own ends. */
static void
datetime_step_hour(
	struct dom_datetime *datetime,
	struct dom_datetime_field *field,
	int up)
{
	struct dom_datetime_field *half;
	int meridiem;
	int low;
	int high;
	int filled;
	int hour;

	/* The ends of the field. */
	filled = datetime_filled(datetime, field);
	low = datetime_minimum(datetime, DOM_DATETIME_HOUR);
	high = datetime_maximum(datetime, DOM_DATETIME_HOUR);
	meridiem = dom_datetime_find(datetime, DOM_DATETIME_MERIDIEM);

	/* An empty field takes the least going up and the largest going down. */
	if (!filled) {
		field->value = high;
		if (up)
			field->value = low;
		field->has = 1;
		return;
	}

	/* With AM or PM chosen the hours run on from 11 AM to 12 PM and from 11 PM to 12 AM. */
	half = NULL;
	if (meridiem >= 0 && datetime->fields[meridiem].has)
		half = &datetime->fields[meridiem];
	if (half != NULL) {
		hour = field->value % 12 + 12 * half->value;
		hour = (hour + (up ? 1 : 23)) % 24;
		half->value = hour / 12;
		field->value = hour % 12;
		if (field->value == 0)
			field->value = 12;
		return;
	}

	/* Round the field's own ends. */
	if (up) {
		field->value++;
		if (field->value > high)
			field->value = low;
		return;
	}
	field->value--;
	if (field->value < low)
		field->value = high;
}

/* Steps the minute to the next or previous multiple of the minute step, going round the hour. */
static void
datetime_step_minute(
	struct dom_datetime *datetime,
	struct dom_datetime_field *field,
	int up)
{
	int step;
	int filled;
	int value;

	/* An empty field takes the first multiple going up and the last going down. */
	step = datetime->minute_step;
	filled = datetime_filled(datetime, field);
	if (!filled) {
		field->value = 60 - step;
		if (up)
			field->value = 0;
		field->has = 1;
		return;
	}

	/* The next multiple above, or below. */
	if (up) {
		value = (field->value / step + 1) * step;
		if (value >= 60)
			value = 0;
	} else {
		value = (field->value + step - 1) / step * step - step;
		if (value < 0)
			value = 60 - step;
	}
	field->value = value;
}

/* Writes the pattern of the fields' type in their language; returns 0 when it does not fit. */
static int
datetime_pattern(
	const struct dom_datetime *datetime,
	char *pattern,
	size_t size)
{
	const struct datetime_language *language;
	const char *date;
	const char *seconds;
	const char *fraction;
	const char *half;
	int written;

	/* The date of the type, if it has one. */
	language = &datetime_languages[datetime->language];
	date = language->date;
	if (datetime->type == DOM_INPUT_MONTH)
		date = language->month;
	else if (datetime->type == DOM_INPUT_WEEK)
		date = language->week;
	if (datetime->type != DOM_INPUT_TIME && datetime->type != DOM_INPUT_DATETIME_LOCAL) {
		written = snprintf(pattern, size, "%s", date);
		return written > 0 && (size_t)written < size;
	}

	/* The time: hours and minutes, the optional fields, and AM or PM after a narrow space. */
	seconds = "";
	if ((datetime->parts & (DOM_DATETIME_WITH_SECONDS | DOM_DATETIME_WITH_MILLISECONDS)) != 0U)
		seconds = ":%s";
	fraction = "";
	if ((datetime->parts & DOM_DATETIME_WITH_MILLISECONDS) != 0U)
		fraction = ".%f";
	half = "";
	if (language->twelve_hour)
		half = "\xe2\x80\xaf%p";
	if (datetime->type == DOM_INPUT_TIME)
		written = snprintf(pattern, size, "%%h:%%m%s%s%s", seconds, fraction, half);
	else
		written = snprintf(pattern, size, "%s%s%%h:%%m%s%s%s", date, language->date_time, seconds, fraction, half);

	/* Succeeded: says whether the whole pattern was written. */
	return written > 0 && (size_t)written < size;
}

/* Tells whether a name starts with the letters given, in any case of ASCII letters. */
static int
datetime_folded_prefix(
	const char *name,
	const char *prefix,
	size_t length)
{
	size_t index;
	int first;
	int second;

	for (index = 0; index < length; index++) {
		first = (unsigned char)name[index];
		second = (unsigned char)prefix[index];
		if (first >= 'A' && first <= 'Z')
			first += 'a' - 'A';
		if (second >= 'A' && second <= 'Z')
			second += 'a' - 'A';
		if (first == '\0' || first != second)
			return 0;
	}

	return 1;
}

/* Tells this year of the local time, or of UTC when the offset cannot be told. */
static long
datetime_this_year(void)
{
	int64_t seconds;
	long offset;
	double months;
	int error;

	/* Now, shifted into the local time. */
	seconds = wb_os_wall_ns() / INT64_C(1000000000);
	error = wb_os_local_offset(seconds, &offset);
	if (error != 0)
		offset = 0;

	/* The month that instant falls in gives the year. */
	months = dom_input_ms_month((double)(seconds + offset) * 1000.0);

	/* Succeeded: the year of that month. */
	return 1970 + (long)floor(months / 12.0);
}
