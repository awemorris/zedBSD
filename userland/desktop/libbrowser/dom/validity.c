/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the style engine asks of a form control: its input type, whether
 * it takes part in constraint validation, the number its value and its
 * min and max attributes make, whether the value is within its range, and
 * which button of a form is the default one.
 *
 * Every function here only reads the document.  The style engine runs them
 * from the threads it styles on, so none may write to a node, allocate a
 * cell or run a script.
 */

#include "dom/dom.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most units of a date or a time that is read (a longer one is not one), and of a number that is read without an allocation. */
#define VALIDITY_TEXT_MAX	64U

/* The latest year a date can hold, as a time value of a script: its last day, which is the last time value, is September 13. */
#define VALIDITY_YEAR_MAX	275760L
#define VALIDITY_MONTH_MAX	((VALIDITY_YEAR_MAX - 1970) * 12 + 8)
#define VALIDITY_MS_MAX		8640000000000000.0

/* The units of a day, and of a week, in milliseconds. */
#define VALIDITY_DAY_MS		86400000.0
#define VALIDITY_WEEK_MS	604800000.0

static int validity_equal_folded(const struct vm_string *string, const char *ascii);
static int validity_read_only_type(int type);
static int validity_in_datalist(const struct dom_element *element);
static int validity_decimal(const uint16_t *units, size_t length, double *out);
static int validity_digits(const uint16_t *units, size_t length, size_t *at, size_t least, size_t most, long *out);
static int validity_date(const uint16_t *units, size_t length, size_t *at, long *year, long *month, long *day);
static int validity_time(const uint16_t *units, size_t length, size_t *at, double *out);
static int validity_leap(long year);
static long validity_month_days(long year, long month);
static double validity_days(long year, long month, long day);
static int validity_weekday(double days);

/* The input types by their names in lower case, in the order of enum dom_input_type. */
static const char *const validity_input_names[] = {
	"text", "search", "url", "tel", "email", "password",
	"date", "month", "week", "time", "datetime-local", "number", "range",
	"color", "checkbox", "radio", "file", "submit", "image", "reset", "button", "hidden"
};

/*
 * Tells which type an input element has: the type attribute by its name in
 * any case, and text when it is missing or not a name of one.
 */
int
dom_input_type(
	const struct dom_element *element)
{
	struct vm_string *type;
	size_t index;
	int same;

	/* A missing type attribute is the text state. */
	type = dom_attribute_ascii(element, "type");
	if (type == NULL)
		return DOM_INPUT_TEXT;

	/* The name of the type, in any case. */
	for (index = 0; index < sizeof(validity_input_names) / sizeof(validity_input_names[0]); index++) {
		same = validity_equal_folded(type, validity_input_names[index]);
		if (same)
			return (int)index;
	}

	/* Succeeded: a name that no type has is the text state. */
	return DOM_INPUT_TEXT;
}

/*
 * Reads the value of an input of a type that has a number view as that
 * number: a number or a range as a floating-point number, a date as the
 * milliseconds of its day, a month as the months since 1970, a week as the
 * milliseconds of its Monday, a time as the milliseconds since midnight and
 * a date and a time as their sum.  Returns 0 with *out, EINVAL when the
 * text is not one, or ENOMEM.
 */
int
dom_input_number(
	int type,
	const uint16_t *units,
	size_t length,
	double *out)
{
	size_t at;
	long year;
	long month;
	long day;
	long week;
	long weekday;
	double time;
	double days;
	int error;

	/* An empty text, and one too long to be a date or a time, is not one. */
	if (length == 0 || (length > VALIDITY_TEXT_MAX && type != DOM_INPUT_NUMBER && type != DOM_INPUT_RANGE))
		return EINVAL;

	/* The text by the grammar of its type. */
	at = 0;
	switch (type) {
	case DOM_INPUT_NUMBER:
	case DOM_INPUT_RANGE:
		error = validity_decimal(units, length, out);
		return error;
	case DOM_INPUT_DATE:
		error = validity_date(units, length, &at, &year, &month, &day);
		if (error != 0 || at != length)
			return EINVAL;
		*out = validity_days(year, month, day) * VALIDITY_DAY_MS;
		return *out > VALIDITY_MS_MAX ? EINVAL : 0;
	case DOM_INPUT_MONTH:
		error = validity_digits(units, length, &at, 4U, VALIDITY_TEXT_MAX, &year);
		if (error != 0 || at >= length || units[at] != '-')
			return EINVAL;
		at++;
		error = validity_digits(units, length, &at, 2U, 2U, &month);
		if (error != 0 || at != length)
			return EINVAL;
		if (year < 1 || year > VALIDITY_YEAR_MAX || month < 1 || month > 12)
			return EINVAL;
		*out = (double)((year - 1970) * 12 + month - 1);
		return *out > (double)VALIDITY_MONTH_MAX ? EINVAL : 0;
	case DOM_INPUT_WEEK:
		error = validity_digits(units, length, &at, 4U, VALIDITY_TEXT_MAX, &year);
		if (error != 0 || at + 1U >= length || units[at] != '-' || units[at + 1U] != 'W')
			return EINVAL;
		at += 2U;
		error = validity_digits(units, length, &at, 2U, 2U, &week);
		if (error != 0 || at != length)
			return EINVAL;
		if (year < 1 || year > VALIDITY_YEAR_MAX || week < 1)
			return EINVAL;

		/* A year has 53 weeks when January 1 is a Thursday, or a Wednesday of a leap year. */
		days = validity_days(year, 1, 1);
		weekday = validity_weekday(days);
		if (weekday == 4 || (weekday == 3 && validity_leap(year)))
			month = 53;
		else
			month = 52;
		if (week > month)
			return EINVAL;

		/* The Monday of week 1 is the one of the week that holds January 4. */
		day = ((weekday + 6) % 7) - ((weekday >= 1 && weekday <= 4) ? 0 : 7);
		*out = (days - (double)day) * VALIDITY_DAY_MS + (double)(week - 1) * VALIDITY_WEEK_MS;
		return *out > VALIDITY_MS_MAX ? EINVAL : 0;
	case DOM_INPUT_TIME:
		error = validity_time(units, length, &at, &time);
		if (error != 0 || at != length)
			return EINVAL;
		*out = time;
		return 0;
	case DOM_INPUT_DATETIME_LOCAL:
		error = validity_date(units, length, &at, &year, &month, &day);
		if (error != 0 || at >= length || (units[at] != 'T' && units[at] != ' '))
			return EINVAL;
		at++;
		error = validity_time(units, length, &at, &time);
		if (error != 0 || at != length)
			return EINVAL;
		*out = validity_days(year, month, day) * VALIDITY_DAY_MS + time;
		return *out > VALIDITY_MS_MAX ? EINVAL : 0;
	default:
		break;
	}

	/* Succeeded in saying that no other type has a number view. */
	return EINVAL;
}

/*
 * Reads an attribute of an input (its min, its max, its step or its value)
 * as a number of a type, as dom_input_number does: EINVAL when it has none
 * or its text is not one, or ENOMEM.
 */
int
dom_input_attribute_number(
	const struct dom_element *element,
	int type,
	const char *name,
	double *out)
{
	struct vm_string *attribute;
	uint16_t local[VALIDITY_TEXT_MAX];
	uint16_t *units;
	size_t index;
	int error;

	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL)
		return EINVAL;
	units = local;
	if (attribute->length > VALIDITY_TEXT_MAX) {
		units = malloc(attribute->length * sizeof(*units));
		if (units == NULL)
			return ENOMEM;
	}
	for (index = 0; index < attribute->length; index++)
		units[index] = vm_string_at(attribute, index);
	error = dom_input_number(type, units, attribute->length, out);
	if (units != local)
		free(units);
	return error;
}

/*
 * Tells whether an element is kept out of constraint validation: one that
 * is not a control that is validated, a disabled one, one in a datalist,
 * a hidden input and a button that does not submit, and a field that is
 * read-only.
 */
int
dom_control_barred(
	const struct dom_element *element)
{
	int type;

	/* Only these HTML elements are validated at all. */
	if (element->ns != DOM_NS_HTML)
		return 1;
	if (element->tag != DOM_TAG_INPUT && element->tag != DOM_TAG_TEXTAREA && element->tag != DOM_TAG_SELECT &&
	    element->tag != DOM_TAG_BUTTON)
		return 1;

	/* A disabled one (its fieldset included) and one in a datalist. */
	if (dom_element_disabled(element))
		return 1;
	if (validity_in_datalist(element))
		return 1;

	/* An input that holds no value of the user's, and a field the user cannot change. */
	if (element->tag == DOM_TAG_INPUT) {
		type = dom_input_type(element);
		if (type == DOM_INPUT_HIDDEN || type == DOM_INPUT_RESET || type == DOM_INPUT_BUTTON)
			return 1;
		if (validity_read_only_type(type) && dom_attribute_ascii(element, "readonly") != NULL)
			return 1;
		return 0;
	}
	if (element->tag == DOM_TAG_TEXTAREA)
		return dom_attribute_ascii(element, "readonly") != NULL;
	if (element->tag == DOM_TAG_BUTTON)
		return dom_control_kind(element) != DOM_CONTROL_SUBMIT;

	/* Succeeded: a select is validated. */
	return 0;
}

/*
 * Tells whether the value of a control is within the range its min and max
 * attributes make: 0 when it has none (or is not validated), 1 when the
 * value is in it (an empty one, and one that is not a number, is) and 2
 * when it is out of it.
 */
int
dom_control_range(
	const struct dom_element *element)
{
	struct wb_units value;
	double number;
	double low;
	double high;
	int type;
	int has_low;
	int has_high;
	int out;
	int error;

	/* Only an input of a type with a range, that is validated. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	switch (type) {
	case DOM_INPUT_NUMBER:
	case DOM_INPUT_RANGE:
	case DOM_INPUT_DATE:
	case DOM_INPUT_MONTH:
	case DOM_INPUT_WEEK:
	case DOM_INPUT_TIME:
	case DOM_INPUT_DATETIME_LOCAL:
		break;
	default:
		return 0;
	}
	if (dom_control_barred(element))
		return 0;

	/* A slider keeps its value between its ends, whatever they are. */
	if (type == DOM_INPUT_RANGE)
		return 1;

	/* The ends; a text that is no number is no end. */
	has_low = dom_input_attribute_number(element, type, "min", &low) == 0;
	has_high = dom_input_attribute_number(element, type, "max", &high) == 0;
	if (!has_low && !has_high)
		return 0;

	/* The value; none is in the range. */
	wb_units_init(&value);
	error = dom_control_value((struct dom_element *)element, &value);
	if (error != 0 || value.length == 0) {
		wb_units_release(&value);
		return 1;
	}
	error = dom_input_number(type, value.data, value.length, &number);
	wb_units_release(&value);
	if (error != 0)
		return 1;

	/* A time whose min is after its max is a range that wraps around midnight. */
	out = 0;
	if (type == DOM_INPUT_TIME && has_low && has_high && low > high) {
		out = number < low && number > high;
	} else {
		if (has_low && number < low)
			out = 1;
		if (has_high && number > high)
			out = 1;
	}

	/* Succeeded: the value is in the range or out of it. */
	if (out)
		return 2;
	return 1;
}

/*
 * Finds the default button of a form: the first submit button, in tree
 * order, that the form owns.  NULL when it has none.
 */
struct dom_element *
dom_form_default_button(
	const struct dom_element *form)
{
	struct dom_node *root;
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *owner;

	/* The tree the form is in, and the buttons by its order. */
	root = (struct dom_node *)&form->node;
	while (root->parent != NULL)
		root = root->parent;
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (dom_form_listed(element) && dom_control_kind(element) == DOM_CONTROL_SUBMIT) {
				owner = dom_form_owner(element);
				if (owner == form)
					return element;
			}
		}

		/* The next node in tree order, within this tree. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != NULL && node != root && node->next == NULL)
			node = node->parent;
		if (node == NULL || node == root)
			break;
		node = node->next;
	}

	/* Succeeded: the form has no submit button. */
	return NULL;
}

/* Tells whether the text of a string is an ASCII name, whatever the case of its letters. */
static int
validity_equal_folded(
	const struct vm_string *string,
	const char *ascii)
{
	size_t index;
	size_t length;
	uint16_t unit;

	length = strlen(ascii);
	if (string->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (uint16_t)(unsigned char)ascii[index])
			return 0;
	}
	return 1;
}

/* Tells whether a readonly attribute keeps the user from changing an input of a type. */
static int
validity_read_only_type(
	int type)
{
	switch (type) {
	case DOM_INPUT_TEXT:
	case DOM_INPUT_SEARCH:
	case DOM_INPUT_URL:
	case DOM_INPUT_TEL:
	case DOM_INPUT_EMAIL:
	case DOM_INPUT_PASSWORD:
	case DOM_INPUT_DATE:
	case DOM_INPUT_MONTH:
	case DOM_INPUT_WEEK:
	case DOM_INPUT_TIME:
	case DOM_INPUT_DATETIME_LOCAL:
	case DOM_INPUT_NUMBER:
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a datalist element holds an element. */
static int
validity_in_datalist(
	const struct dom_element *element)
{
	const struct dom_node *node;
	const struct dom_element *ancestor;

	for (node = element->node.parent; node != NULL; node = node->parent) {
		if (node->type != DOM_ELEMENT)
			continue;
		ancestor = (const struct dom_element *)node;
		if (ancestor->ns == DOM_NS_HTML && ancestor->tag == DOM_TAG_DATALIST)
			return 1;
	}
	return 0;
}

/*
 * Reads a valid floating-point number: an optional minus, digits with an
 * optional fraction (".5" but not "5."), and an optional exponent.
 * EINVAL when the text is not one or is not finite, or ENOMEM.
 */
static int
validity_decimal(
	const uint16_t *units,
	size_t length,
	double *out)
{
	char local[VALIDITY_TEXT_MAX];
	char *text;
	size_t index;
	size_t start;
	size_t whole;
	size_t fraction;
	size_t exponent;
	int negative;

	/* The sign, the whole digits and the fraction. */
	index = 0;
	negative = index < length && units[index] == '-';
	if (negative)
		index++;
	start = index;
	whole = 0;
	while (index < length && units[index] >= '0' && units[index] <= '9') {
		index++;
		whole++;
	}
	fraction = 0;
	if (index < length && units[index] == '.') {
		index++;
		while (index < length && units[index] >= '0' && units[index] <= '9') {
			index++;
			fraction++;
		}
		if (fraction == 0)
			return EINVAL;
	}
	if (whole == 0 && fraction == 0)
		return EINVAL;

	/* The exponent, with its own optional sign. */
	if (index < length && (units[index] == 'e' || units[index] == 'E')) {
		index++;
		if (index < length && (units[index] == '+' || units[index] == '-'))
			index++;
		exponent = 0;
		while (index < length && units[index] >= '0' && units[index] <= '9') {
			index++;
			exponent++;
		}
		if (exponent == 0)
			return EINVAL;
	}
	if (index != length)
		return EINVAL;

	/* The checked numeral without its sign, as the nearest double. */
	text = local;
	if (length - start > sizeof(local)) {
		text = malloc(length - start);
		if (text == NULL)
			return ENOMEM;
	}
	for (index = start; index < length; index++)
		text[index - start] = (char)units[index];
	*out = vm_number_parse(text, length - start);
	if (text != local)
		free(text);
	if (!isfinite(*out))
		return EINVAL;
	if (negative)
		*out = -*out;
	return 0;
}

/* Reads the digits at a place, between the fewest and the most of them, as a number (which stops growing past the last year); the place moves past them. */
static int
validity_digits(
	const uint16_t *units,
	size_t length,
	size_t *at,
	size_t least,
	size_t most,
	long *out)
{
	size_t index;
	size_t count;
	long value;

	value = 0;
	count = 0;
	index = *at;
	while (index < length && count < most && units[index] >= '0' && units[index] <= '9') {
		if (value <= VALIDITY_YEAR_MAX)
			value = value * 10 + (long)(units[index] - '0');
		index++;
		count++;
	}
	if (count < least)
		return EINVAL;
	*at = index;
	*out = value;
	return 0;
}

/* Reads a date (year, month and day with their dashes) and checks that the day exists. */
static int
validity_date(
	const uint16_t *units,
	size_t length,
	size_t *at,
	long *year,
	long *month,
	long *day)
{
	int error;

	error = validity_digits(units, length, at, 4U, VALIDITY_TEXT_MAX, year);
	if (error != 0 || *at >= length || units[*at] != '-')
		return EINVAL;
	(*at)++;
	error = validity_digits(units, length, at, 2U, 2U, month);
	if (error != 0 || *at >= length || units[*at] != '-')
		return EINVAL;
	(*at)++;
	error = validity_digits(units, length, at, 2U, 2U, day);
	if (error != 0)
		return EINVAL;

	/* A year of the script's range, a month and a day that is in it. */
	if (*year < 1 || *year > VALIDITY_YEAR_MAX || *month < 1 || *month > 12)
		return EINVAL;
	if (*day < 1 || *day > validity_month_days(*year, *month))
		return EINVAL;
	return 0;
}

/* Reads a time (hours and minutes, and seconds with up to three digits of a fraction) as milliseconds. */
static int
validity_time(
	const uint16_t *units,
	size_t length,
	size_t *at,
	double *out)
{
	long hours;
	long minutes;
	long seconds;
	long millis;
	size_t count;
	int error;

	error = validity_digits(units, length, at, 2U, 2U, &hours);
	if (error != 0 || *at >= length || units[*at] != ':')
		return EINVAL;
	(*at)++;
	error = validity_digits(units, length, at, 2U, 2U, &minutes);
	if (error != 0)
		return EINVAL;
	if (hours > 23 || minutes > 59)
		return EINVAL;

	/* The seconds are optional, and so is their fraction. */
	seconds = 0;
	millis = 0;
	if (*at < length && units[*at] == ':') {
		(*at)++;
		error = validity_digits(units, length, at, 2U, 2U, &seconds);
		if (error != 0 || seconds > 59)
			return EINVAL;
		if (*at < length && units[*at] == '.') {
			(*at)++;
			count = *at;
			error = validity_digits(units, length, at, 1U, 3U, &millis);
			if (error != 0)
				return EINVAL;

			/* One digit is tenths, two are hundredths. */
			count = *at - count;
			while (count < 3U) {
				millis *= 10;
				count++;
			}
		}
	}
	*out = (double)(((hours * 60 + minutes) * 60 + seconds) * 1000 + millis);
	return 0;
}

/* Tells whether a year is a leap year. */
static int
validity_leap(
	long year)
{
	if (year % 400 == 0)
		return 1;
	if (year % 100 == 0)
		return 0;
	return year % 4 == 0;
}

/* Tells the days of a month. */
static long
validity_month_days(
	long year,
	long month)
{
	static const long days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	if (month == 2 && validity_leap(year))
		return 29;
	return days[month - 1];
}

/* Tells the days from January 1, 1970 to a day of the Gregorian calendar. */
static double
validity_days(
	long year,
	long month,
	long day)
{
	long era;
	long year_of_era;
	long day_of_year;
	long day_of_era;
	long shifted;

	/* The year starts in March, which puts the leap day at its end. */
	shifted = month <= 2 ? year - 1 : year;
	era = shifted / 400;
	year_of_era = shifted - era * 400;
	day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
	return (double)(era * 146097 + day_of_era - 719468);
}

/* Tells the day of the week (0 is Sunday) of a count of days from January 1, 1970. */
static int
validity_weekday(
	double days)
{
	long whole;

	whole = (long)days;
	return (int)(((whole % 7) + 11) % 7);
}
