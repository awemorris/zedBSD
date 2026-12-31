/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the style engine asks of a form control: its input type, whether
 * it takes part in constraint validation, the flags of that validation,
 * the number its value and its min and max attributes make, whether the
 * value is within its range, and which button of a form is the default
 * one.
 *
 * Every function here only reads the document.  The style engine runs them
 * from the threads it styles on, so none may write to a node, allocate a
 * cell or run a script.
 */

#include "dom/dom.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most units of an attribute or of a number that is read without an allocation. */
#define VALIDITY_TEXT_MAX	64U

/* The latest year a date can hold, as a time value of a script: its last day, which is the last time value, is September 13. */
#define VALIDITY_YEAR_MAX	275760L
#define VALIDITY_MONTH_MAX	((VALIDITY_YEAR_MAX - 1970) * 12 + 8)
#define VALIDITY_MS_MAX		8640000000000000.0

/* The first instant of the year 1 (January 1, a Monday) as a time value, and the month number of its January. */
#define VALIDITY_MS_MIN		-62135596800000.0
#define VALIDITY_MONTH_MIN	((1L - 1970L) * 12L)

/* How many units in the last place a number may be off a step and still be on it. */
#define VALIDITY_STEP_ULPS	4.0

/* The most that maxlength and minlength are read as; no value is longer. */
#define VALIDITY_LENGTH_MAX	0x7fffffffUL

/* The units of a day, and of a week, in milliseconds. */
#define VALIDITY_DAY_MS		86400000.0
#define VALIDITY_WEEK_MS	604800000.0

static int validity_equal_folded(const struct vm_string *string, const char *ascii);
static int validity_read_only_type(int type);
static int validity_in_datalist(const struct dom_element *element);
static int validity_mutable(const struct dom_element *element);
static struct dom_node *validity_next(struct dom_node *node, const struct dom_node *root);
static int validity_field(const struct dom_element *element, const struct wb_units *value, int edited, unsigned *flags, unsigned *unknown);
static int validity_radio_missing(const struct dom_element *element);
static int validity_select_missing(const struct dom_element *element);
static int validity_option_empty(const struct dom_element *option);
static int validity_number_field(const struct dom_element *element, int type, const struct wb_units *value, unsigned *flags);
static int validity_number_ends(const struct dom_element *element, int type, double number, unsigned *flags);
static int validity_email(const uint16_t *units, size_t length);
static int validity_alnum(uint16_t unit);
static long validity_length_limit(const struct dom_element *element, const char *name);
static int validity_space(uint16_t unit);
static int validity_decimal(const uint16_t *units, size_t length, double *out);
static int validity_digits(const uint16_t *units, size_t length, size_t *at, size_t least, size_t most, long *out);
static int validity_date(const uint16_t *units, size_t length, size_t *at, long *year, long *month, long *day);
static int validity_time(const uint16_t *units, size_t length, size_t *at, double *out);
static int validity_leap(long year);
static int validity_step(const struct dom_element *element, int type, double *step, double *base, int *any);
static void validity_step_place(int type, double number, double base, double step, double *index, int *aligned);
static int validity_bounds(const struct dom_element *element, int type, double *low, double *high, int *explicit_ends);
static int validity_decimals(double number, int *decimals);
static int validity_round(double step, double base, double *number);
static void validity_time_text(double ms, int trimmed, char *text, size_t size);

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

	/* An empty text is not one. */
	if (length == 0)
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
		*out = dom_date_days(year, month, day) * VALIDITY_DAY_MS;
		return *out > VALIDITY_MS_MAX ? EINVAL : 0;
	case DOM_INPUT_MONTH:
		error = validity_digits(units, length, &at, 4U, SIZE_MAX, &year);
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
		error = validity_digits(units, length, &at, 4U, SIZE_MAX, &year);
		if (error != 0 || at + 1U >= length || units[at] != '-' || units[at + 1U] != 'W')
			return EINVAL;
		at += 2U;
		error = validity_digits(units, length, &at, 2U, 2U, &week);
		if (error != 0 || at != length)
			return EINVAL;
		if (year < 1 || year > VALIDITY_YEAR_MAX || week < 1)
			return EINVAL;

		/* A year has 53 weeks when January 1 is a Thursday, or a Wednesday of a leap year. */
		days = dom_date_days(year, 1, 1);
		weekday = dom_date_weekday(days);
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
		*out = dom_date_days(year, month, day) * VALIDITY_DAY_MS + time;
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
 * Writes the value an input of a type shows for a number of its number view
 * (dom_input_number's): a date and a week are floored to their day, a month
 * is rounded, a time is taken within its day.  A number the type cannot show
 * (and a type with no number view) gives the empty text.  0 or ENOMEM.
 */
int
dom_input_number_text(
	int type,
	double number,
	struct wb_units *out)
{
	struct wb_buffer text;
	char local[VALIDITY_TEXT_MAX];
	char clock[32];
	double days;
	double whole;
	double ms;
	double monday;
	uint16_t unit;
	size_t index;
	long year;
	long month;
	long day;
	long week;
	int finite;
	int error;

	/* Only a finite number has a text. */
	wb_units_clear(out);
	finite = isfinite(number);
	if (!finite)
		return 0;

	/* A plain number is written as scripts write it. */
	if (type == DOM_INPUT_NUMBER || type == DOM_INPUT_RANGE) {
		wb_buffer_init(&text);
		error = vm_number_to_text(number, 10, &text);
		if (error != 0) {
			wb_buffer_release(&text);
			return error;
		}
		for (index = 0; index < text.length; index++) {
			unit = (uint16_t)(unsigned char)text.data[index];
			error = wb_units_append(out, &unit, 1);
			if (error != 0)
				break;
		}
		wb_buffer_release(&text);
		return error;
	}

	/* The types of a date and a time, by their grammars. */
	local[0] = '\0';
	switch (type) {
	case DOM_INPUT_DATE:
		days = floor(number / VALIDITY_DAY_MS);
		whole = days * VALIDITY_DAY_MS;
		if (whole < VALIDITY_MS_MIN || whole > VALIDITY_MS_MAX)
			return 0;
		dom_date_civil(days, &year, &month, &day);
		snprintf(local, sizeof(local), "%04ld-%02ld-%02ld", year, month, day);
		break;
	case DOM_INPUT_MONTH:
		whole = round(number);
		if (whole < (double)VALIDITY_MONTH_MIN || whole > (double)VALIDITY_MONTH_MAX)
			return 0;
		days = floor(whole / 12.0);
		year = 1970 + (long)days;
		month = (long)(whole - days * 12.0) + 1;
		snprintf(local, sizeof(local), "%04ld-%02ld", year, month);
		break;
	case DOM_INPUT_WEEK:
		/* The week is the one of its Monday, numbered in the year of its Thursday. */
		days = floor(number / VALIDITY_DAY_MS);
		if (days * VALIDITY_DAY_MS < VALIDITY_MS_MIN || days * VALIDITY_DAY_MS > VALIDITY_MS_MAX + VALIDITY_WEEK_MS)
			return 0;
		monday = days - (double)((dom_date_weekday(days) + 6) % 7);
		whole = monday * VALIDITY_DAY_MS;
		if (whole < VALIDITY_MS_MIN || whole > VALIDITY_MS_MAX)
			return 0;
		dom_date_civil(monday + 3.0, &year, &month, &day);
		week = (long)((monday + 3.0 - dom_date_days(year, 1, 1)) / 7.0) + 1;
		snprintf(local, sizeof(local), "%04ld-W%02ld", year, week);
		break;
	case DOM_INPUT_TIME:
		ms = fmod(floor(number), VALIDITY_DAY_MS);
		if (ms < 0.0)
			ms += VALIDITY_DAY_MS;
		validity_time_text(ms, 0, local, sizeof(local));
		break;
	case DOM_INPUT_DATETIME_LOCAL:
		whole = floor(number);
		if (whole < VALIDITY_MS_MIN || whole > VALIDITY_MS_MAX)
			return 0;
		days = floor(whole / VALIDITY_DAY_MS);
		dom_date_civil(days, &year, &month, &day);
		validity_time_text(whole - days * VALIDITY_DAY_MS, 1, clock, sizeof(clock));
		snprintf(local, sizeof(local), "%04ld-%02ld-%02ldT%s", year, month, day, clock);
		break;
	default:
		return 0;
	}

	/* The text is widened into the units. */
	for (index = 0; local[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)local[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the number has its text. */
	return 0;
}

/* Gives the time value of the first day of a month counted from January 1970. */
double
dom_input_month_ms(
	double months)
{
	double years;
	long month;
	long year;

	/* The year and the month within it. */
	years = floor(months / 12.0);
	year = 1970 + (long)years;
	month = (long)(months - years * 12.0) + 1;

	/* Succeeded: midnight of its first day. */
	return dom_date_days(year, month, 1) * VALIDITY_DAY_MS;
}

/* Gives the month, counted from January 1970, that a time value falls in (in UTC). */
double
dom_input_ms_month(
	double ms)
{
	double days;
	long year;
	long month;
	long day;

	/* The calendar date of the day. */
	days = floor(ms / VALIDITY_DAY_MS);
	dom_date_civil(days, &year, &month, &day);

	/* Succeeded: the months since January 1970. */
	return (double)((year - 1970) * 12 + month - 1);
}

/*
 * Steps an input's value (its value as scripts read it) by a count of the
 * allowed value step, up (stepUp) or down (stepDown), as browsers do: a
 * value off the step first moves to its neighbor in the count's direction,
 * which counts as one of the steps (a count of 0 moves nothing), the result
 * stays within the minimum and the maximum, and a result on the other side
 * of the value does nothing.  *outcome says whether out holds a new value
 * (DOM_STEP_VALUE), nothing changes, or the input takes no step (its type,
 * or a step of "any").  0 or ENOMEM.
 */
int
dom_input_step(
	const struct dom_element *element,
	const struct wb_units *value,
	int32_t count,
	int up,
	struct wb_units *out,
	int *outcome)
{
	double step;
	double base;
	double low;
	double high;
	double current;
	double result;
	double index;
	double smallest;
	double largest;
	double signed_count;
	int explicit_ends;
	int type;
	int any;
	int aligned;
	int finite;
	int error;

	/* Only a number view takes steps, and "any" has none. */
	*outcome = DOM_STEP_NOTHING;
	type = dom_input_type(element);
	if (type != DOM_INPUT_NUMBER && type != DOM_INPUT_RANGE && type != DOM_INPUT_DATE && type != DOM_INPUT_MONTH &&
	    type != DOM_INPUT_WEEK && type != DOM_INPUT_TIME && type != DOM_INPUT_DATETIME_LOCAL) {
		*outcome = DOM_STEP_NOT_STEPPABLE;
		return 0;
	}
	error = validity_step(element, type, &step, &base, &any);
	if (error != 0)
		return error;
	if (any) {
		*outcome = DOM_STEP_ANY;
		return 0;
	}

	/* The ends, and the first and last steps within them; with no step between them nothing moves. */
	error = validity_bounds(element, type, &low, &high, &explicit_ends);
	if (error != 0)
		return error;
	if (explicit_ends && low > high)
		return 0;
	smallest = low;
	finite = isfinite(low);
	if (finite) {
		validity_step_place(type, low, base, step, &index, &aligned);
		if (!aligned)
			index += 1.0;
		smallest = base + index * step;
	}
	largest = high;
	finite = isfinite(high);
	if (finite) {
		validity_step_place(type, high, base, step, &index, &aligned);
		largest = base + index * step;
	}
	if (smallest > largest)
		return 0;

	/* The value to start from: an empty or unreadable one is 0. */
	current = 0.0;
	if (value->length != 0) {
		error = dom_input_number(type, value->data, value->length, &current);
		if (error == ENOMEM)
			return error;
		if (error != 0)
			current = 0.0;
	}

	/* A value on the step moves by the count; one off it snaps as the first of the count's steps. */
	signed_count = up ? (double)count : -(double)count;
	validity_step_place(type, current, base, step, &index, &aligned);
	if (aligned)
		result = current + signed_count * step;
	else if (signed_count > 0.0)
		result = base + (index + signed_count) * step;
	else if (signed_count < 0.0)
		result = base + (index + 1.0 + signed_count) * step;
	else
		result = current;
	if (result < low)
		result = smallest;
	if (result > high)
		result = largest;

	/* The noise of the arithmetic is rounded away from a moved value. */
	if (result != current) {
		error = validity_round(step, base, &result);
		if (error != 0)
			return error;
	}

	/* A result on the other side of the value, or out of numbers, does nothing. */
	finite = isfinite(result);
	if (!finite)
		return 0;
	if ((signed_count > 0.0 && result < current) || (signed_count < 0.0 && result > current))
		return 0;

	/* The new value's text. */
	error = dom_input_number_text(type, result, out);
	if (error != 0)
		return error;

	/* Succeeded: out holds the new value. */
	*outcome = DOM_STEP_VALUE;
	return 0;
}

/*
 * Tells whether an element is kept out of constraint validation: one that
 * is not a control that is validated, a disabled one, one in a datalist,
 * a hidden input, an image and a button that does not submit, a textarea
 * that is read-only, and an input with a readonly attribute, whatever its
 * type is (a checkbox too).
 */
int
dom_control_barred(
	const struct dom_element *element)
{
	int type;
	int disabled;
	int listed;

	/* A form-associated custom element is validated unless it is disabled, in a datalist or read-only. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U) {
		disabled = dom_element_disabled(element);
		if (disabled)
			return 1;
		listed = validity_in_datalist(element);
		if (listed)
			return 1;
		return dom_attribute_ascii(element, "readonly") != NULL;
	}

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

	/* An input that holds no value of the user's, and a read-only one. */
	if (element->tag == DOM_TAG_INPUT) {
		type = dom_input_type(element);
		if (type == DOM_INPUT_HIDDEN || type == DOM_INPUT_RESET || type == DOM_INPUT_BUTTON || type == DOM_INPUT_IMAGE)
			return 1;
		return dom_attribute_ascii(element, "readonly") != NULL;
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
 * Writes the value of a control as its validity is checked into cleared
 * output storage: the value a script reads, an email input's with its line
 * breaks and the spaces around it taken away.  Returns 0 or ENOMEM.
 */
int
dom_control_validation_value(
	const struct dom_element *element,
	struct wb_units *out)
{
	size_t index;
	size_t start;
	size_t kept;
	int type;
	int dirty;
	int error;

	/* A file input's value is made of its chosen files, and is empty when it holds none. */
	wb_units_clear(out);
	type = -1;
	if (element->tag == DOM_TAG_INPUT)
		type = dom_input_type(element);
	if (type == DOM_INPUT_FILE) {
		error = dom_input_file_value(element, out);
		if (error != 0)
			return error;
		return 0;
	}

	/* The value the control shows (a clean one came sanitized; a value of its own is sanitized as a script reads it). */
	error = dom_control_value((struct dom_element *)element, out);
	if (error != 0)
		return error;
	dirty = element->control != NULL && element->control->dirty;
	if (element->tag != DOM_TAG_INPUT || type == DOM_INPUT_COLOR)
		return 0;
	if (dirty && type == DOM_INPUT_NUMBER)
		dom_input_number_typed(out);
	if (dirty) {
		error = dom_input_sanitize(element, out);
		if (error != 0)
			return error;
	}

	/* An email address is checked without its line breaks and the spaces around it. */
	if (type != DOM_INPUT_EMAIL)
		return 0;
	kept = 0;
	for (index = 0; index < out->length; index++) {
		if (out->data[index] != '\r' && out->data[index] != '\n')
			out->data[kept++] = out->data[index];
	}
	start = 0;
	while (start < kept && validity_space(out->data[start]))
		start++;
	while (kept > start && validity_space(out->data[kept - 1U]))
		kept--;
	memmove(out->data, out->data + start, (kept - start) * sizeof(out->data[0]));
	out->length = kept - start;

	/* Succeeded: the value to check is written. */
	return 0;
}

/* Tells whether the value of a control is a list of addresses (an email input with multiple), each of which is checked. */
int
dom_control_value_listed(
	const struct dom_element *element)
{
	return element->tag == DOM_TAG_INPUT && dom_input_type(element) == DOM_INPUT_EMAIL &&
	    dom_attribute_ascii(element, "multiple") != NULL;
}

/*
 * Walks the values of a control that are checked one by one: each address
 * of the list an email input with multiple holds (with the spaces around
 * it taken away), or the whole value of any other.  *at starts at 0;
 * returns 1 with the next part in *start and *length, or 0 past the last.
 */
int
dom_control_value_item(
	const struct dom_element *element,
	const struct wb_units *value,
	size_t *at,
	size_t *start,
	size_t *length)
{
	size_t from;
	size_t end;
	int listed;

	/* Past the last part. */
	if (*at > value->length)
		return 0;

	/* The whole value, unless it is a list of addresses. */
	listed = dom_control_value_listed(element);
	if (!listed) {
		*start = 0;
		*length = value->length;
		*at = value->length + 1U;
		return 1;
	}

	/* The part up to the next comma. */
	from = *at;
	end = from;
	while (end < value->length && value->data[end] != ',')
		end++;
	*at = end + 1U;
	while (from < end && validity_space(value->data[from]))
		from++;
	while (end > from && validity_space(value->data[end - 1U]))
		end--;
	*start = from;
	*length = end - from;
	return 1;
}

/*
 * Finds the flags of a control's constraint validation (DOM_VALIDITY_*, the
 * ones of ValidityState), whether or not it is validated (dom_control_barred
 * says that).  The pattern and a URL are not judged here: they need a
 * regular expression and a URL parser, so their bits are set in *unknown
 * instead, for the page to decide.  Returns 0 or ENOMEM.
 */
int
dom_control_validity(
	const struct dom_element *element,
	unsigned *flags,
	unsigned *unknown)
{
	struct wb_units value;
	int missing;
	int edited;
	int error;

	*flags = 0U;
	*unknown = 0U;

	/* A form-associated custom element holds the flags its page gave it. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U) {
		if (element->control != NULL)
			*flags = element->control->internals_flags;
		return 0;
	}

	/* The message setCustomValidity gave. */
	if (element->control != NULL && element->control->custom_error)
		*flags |= DOM_VALIDITY_CUSTOM_ERROR;
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* A select misses a choice. */
	if (element->tag == DOM_TAG_SELECT) {
		missing = validity_select_missing(element);
		if (missing)
			*flags |= DOM_VALIDITY_VALUE_MISSING;
		return 0;
	}

	/* Only an input and a textarea hold a value that is checked. */
	if (element->tag != DOM_TAG_INPUT && element->tag != DOM_TAG_TEXTAREA)
		return 0;
	wb_units_init(&value);
	error = dom_control_validation_value(element, &value);
	edited = element->control != NULL && element->control->user_edited;
	if (error == 0)
		error = validity_field(element, &value, edited, flags, unknown);
	wb_units_release(&value);

	/* Succeeded or ran out of memory: the flags found are written. */
	return error;
}

/*
 * Finds the flags an input or a textarea would have with a value the person
 * gave it, whatever value it holds now (the candidates of a datalist), with
 * the same parts left in *unknown as dom_control_validity.  Returns 0 or
 * ENOMEM.
 */
int
dom_control_value_validity(
	const struct dom_element *element,
	const struct wb_units *value,
	unsigned *flags,
	unsigned *unknown)
{
	int error;

	*flags = 0U;
	*unknown = 0U;
	error = validity_field(element, value, 1, flags, unknown);

	/* Succeeded or ran out of memory: the flags found are written. */
	return error;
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

/* Tells whether the user can change a control: not a disabled one, nor a read-only field. */
static int
validity_mutable(
	const struct dom_element *element)
{
	int textual;

	if (dom_element_disabled(element))
		return 0;
	textual = element->tag == DOM_TAG_TEXTAREA ||
	    (element->tag == DOM_TAG_INPUT && validity_read_only_type(dom_input_type(element)));
	if (textual && dom_attribute_ascii(element, "readonly") != NULL)
		return 0;
	return 1;
}

/* The node after one in tree order, within the tree below a root (NULL after the last). */
static struct dom_node *
validity_next(
	struct dom_node *node,
	const struct dom_node *root)
{
	if (node->first_child != NULL)
		return node->first_child;
	while (node != root && node->next == NULL) {
		node = node->parent;
		if (node == NULL)
			return NULL;
	}
	if (node == root)
		return NULL;
	return node->next;
}

/* Finds the flags of an input or a textarea whose value is given. */
static int
validity_field(
	const struct dom_element *element,
	const struct wb_units *value,
	int edited,
	unsigned *flags,
	unsigned *unknown)
{
	struct vm_string *attribute;
	size_t at;
	size_t start;
	size_t length;
	long limit;
	int textarea;
	int type;
	int required;
	int missing;
	int matches;
	int textual;

	/* The type of an input; a textarea has none. */
	textarea = element->tag == DOM_TAG_TEXTAREA;
	type = -1;
	if (!textarea)
		type = dom_input_type(element);

	/*
	 * A radio button is missing when a button of its group is required and none is checked; another control when it has no
	 * value.  A text field that cannot be changed misses nothing; a check box, a radio button and a file field do, disabled
	 * or not.
	 */
	missing = 0;
	if (type == DOM_INPUT_RADIO) {
		missing = validity_radio_missing(element);
	} else {
		required = dom_attribute_ascii(element, "required") != NULL;
		if (required && type == DOM_INPUT_CHECKBOX)
			missing = !dom_control_checked(element);
		else if (required && type == DOM_INPUT_FILE)
			missing = value->length == 0;
		else if (required && (textarea || validity_read_only_type(type)))
			missing = value->length == 0 && validity_mutable(element);
	}
	if (missing)
		*flags |= DOM_VALIDITY_VALUE_MISSING;

	/* A text field: the length the user left, the address, and what the page judges. */
	textual = textarea || type == DOM_INPUT_TEXT || type == DOM_INPUT_SEARCH || type == DOM_INPUT_URL ||
	    type == DOM_INPUT_TEL || type == DOM_INPUT_EMAIL || type == DOM_INPUT_PASSWORD;
	if (textual) {
		if (edited && value->length != 0) {
			limit = validity_length_limit(element, "maxlength");
			if (limit >= 0 && value->length > (size_t)limit)
				*flags |= DOM_VALIDITY_TOO_LONG;
			limit = validity_length_limit(element, "minlength");
			if (limit > 0 && value->length < (size_t)limit)
				*flags |= DOM_VALIDITY_TOO_SHORT;
		}
		if (textarea || value->length == 0)
			return 0;
		if (type == DOM_INPUT_EMAIL) {
			at = 0;
			while (dom_control_value_item(element, value, &at, &start, &length)) {
				matches = validity_email(value->data + start, length);
				if (!matches)
					*flags |= DOM_VALIDITY_TYPE_MISMATCH;
			}
		}
		if (type == DOM_INPUT_URL)
			*unknown |= DOM_VALIDITY_TYPE_MISMATCH;
		attribute = dom_attribute_ascii(element, "pattern");
		if (attribute != NULL)
			*unknown |= DOM_VALIDITY_PATTERN_MISMATCH;
		return 0;
	}

	/* Only the types with a number view are left to check (a slider keeps its value between its ends). */
	if (type != DOM_INPUT_NUMBER && type != DOM_INPUT_DATE && type != DOM_INPUT_MONTH && type != DOM_INPUT_WEEK &&
	    type != DOM_INPUT_TIME && type != DOM_INPUT_DATETIME_LOCAL)
		return 0;
	return validity_number_field(element, type, value, flags);
}

/* Tells whether a radio button's group is required and has no button checked. */
static int
validity_radio_missing(
	const struct dom_element *element)
{
	struct vm_string *name;
	struct vm_string *other_name;
	struct dom_element *target;
	struct dom_element *other;
	struct dom_node *root;
	struct dom_node *node;
	int required;
	int member;

	/* A button without a name is in no group, and misses nothing. */
	name = dom_attribute_ascii(element, "name");
	if (name == NULL || name->length == 0)
		return 0;

	/* The buttons of the group, in the tree the button is in. */
	target = (struct dom_element *)element;
	root = &target->node;
	while (root->parent != NULL)
		root = root->parent;
	required = 0;
	for (node = root; node != NULL; node = validity_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		other = (struct dom_element *)node;

		/* Most elements are told apart by their tag and name, before the form of each is looked for. */
		if (other->tag != DOM_TAG_INPUT)
			continue;
		other_name = dom_attribute_ascii(other, "name");
		if (other_name == NULL || !vm_string_equal(other_name, name))
			continue;
		member = dom_input_same_radio_group(target, other);
		if (!member)
			continue;
		if (dom_control_checked(other))
			return 0;
		if (dom_attribute_ascii(other, "required") != NULL)
			required = 1;
	}

	/* Succeeded: none is checked, so it is missing when one is required. */
	return required;
}

/* Tells whether a required select has no choice, or only its placeholder option. */
static int
validity_select_missing(
	const struct dom_element *element)
{
	struct dom_element *select;
	struct dom_element *option;
	struct dom_node *node;
	struct vm_string *size;
	size_t chosen;
	size_t index;
	uint16_t unit;
	unsigned long rows;
	int first_chosen;
	int first;
	int digits;

	if (dom_attribute_ascii(element, "required") == NULL)
		return 0;

	/* The chosen options, and whether the first option is one of them. */
	select = (struct dom_element *)element;
	chosen = 0;
	first_chosen = 0;
	first = 1;
	node = dom_select_option_next(&select->node, NULL);
	while (node != NULL) {
		option = (struct dom_element *)node;
		if (option->option_selected) {
			chosen++;
			if (first)
				first_chosen = 1;
		}
		first = 0;
		node = dom_select_option_next(&select->node, node);
	}
	if (chosen == 0)
		return 1;

	/* A list box has no placeholder option: a size above 1 (its leading digits), or multiple. */
	if (dom_attribute_ascii(element, "multiple") != NULL)
		return 0;
	size = dom_attribute_ascii(element, "size");
	rows = 0;
	digits = 0;
	for (index = 0; size != NULL && index < size->length; index++) {
		unit = vm_string_at(size, index);
		if (!digits && (validity_space(unit) || unit == '+'))
			continue;
		if (unit < '0' || unit > '9')
			break;
		digits = 1;
		if (rows <= 1UL)
			rows = rows * 10UL + (unsigned long)(unit - '0');
	}
	if (rows > 1UL)
		return 0;

	/* The placeholder: the first option alone, a child of the select, with the empty value. */
	node = dom_select_option_next(&select->node, NULL);
	if (chosen != 1 || !first_chosen || node->parent != &select->node)
		return 0;
	return validity_option_empty((const struct dom_element *)node);
}

/* Tells whether an option's value (its value attribute, else its text) is empty. */
static int
validity_option_empty(
	const struct dom_element *option)
{
	const struct dom_character_data *text;
	struct vm_string *attribute;
	struct dom_node *root;
	struct dom_node *node;
	size_t index;

	attribute = dom_attribute_ascii(option, "value");
	if (attribute != NULL)
		return attribute->length == 0;

	/* The text, whose value is empty when it is all spaces. */
	root = (struct dom_node *)&option->node;
	for (node = root; node != NULL; node = validity_next(node, root)) {
		if (node->type != DOM_TEXT && node->type != DOM_CDATA_SECTION)
			continue;
		text = (const struct dom_character_data *)node;
		for (index = 0; index < text->data.length; index++) {
			if (!validity_space(text->data.data[index]))
				return 0;
		}
	}
	return 1;
}

/* Finds the flags of a number, a date or a time: a text that is none, and a value outside its ends or between its steps. */
static int
validity_number_field(
	const struct dom_element *element,
	int type,
	const struct wb_units *value,
	unsigned *flags)
{
	double number;
	int partial;
	int error;

	/* A number field whose typed text is not a number has the empty value and bad input, and so has a date input filled in part. */
	if (value->length == 0) {
		if (type == DOM_INPUT_NUMBER && element->control != NULL && element->control->dirty && element->control->value.length != 0)
			*flags |= DOM_VALIDITY_BAD_INPUT;
		if (type != DOM_INPUT_NUMBER) {
			partial = dom_datetime_partial(element);
			if (partial)
				*flags |= DOM_VALIDITY_BAD_INPUT;
		}
		return 0;
	}
	error = dom_input_number(type, value->data, value->length, &number);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		*flags |= DOM_VALIDITY_BAD_INPUT;
		return 0;
	}

	/* The number against min, max and step. */
	return validity_number_ends(element, type, number, flags);
}

/*
 * Finds the flags of a number of an input's number view against its min, max
 * and step.  0 or ENOMEM.
 */
static int
validity_number_ends(
	const struct dom_element *element,
	int type,
	double number,
	unsigned *flags)
{
	double low;
	double high;
	double step;
	double base;
	double index;
	int has_low;
	int has_high;
	int any;
	int aligned;
	int error;

	/* The ends; a text that is none is no end.  A time whose min is after its max wraps around midnight. */
	error = dom_input_attribute_number(element, type, "min", &low);
	if (error == ENOMEM)
		return error;
	has_low = error == 0;
	error = dom_input_attribute_number(element, type, "max", &high);
	if (error == ENOMEM)
		return error;
	has_high = error == 0;
	if (type == DOM_INPUT_TIME && has_low && has_high && low > high) {
		if (number < low && number > high)
			*flags |= DOM_VALIDITY_RANGE_UNDERFLOW | DOM_VALIDITY_RANGE_OVERFLOW;
	} else {
		if (has_low && number < low)
			*flags |= DOM_VALIDITY_RANGE_UNDERFLOW;
		if (has_high && number > high)
			*flags |= DOM_VALIDITY_RANGE_OVERFLOW;
	}

	/* The step and the number the steps are counted from; "any" has none. */
	error = validity_step(element, type, &step, &base, &any);
	if (error != 0)
		return error;
	if (any)
		return 0;
	validity_step_place(type, number, base, step, &index, &aligned);
	if (!aligned)
		*flags |= DOM_VALIDITY_STEP_MISMATCH;
	return 0;
}

/*
 * Tells whether a number of an input's number view is one its min, max and
 * step allow (without reading the value).  Without memory it is allowed.
 */
int
dom_input_number_fits(
	const struct dom_element *element,
	double number)
{
	unsigned flags;
	int type;
	int error;

	/* The same ends and steps as the validity of a typed value. */
	flags = 0;
	type = dom_input_type(element);
	error = validity_number_ends(element, type, number, &flags);
	if (error != 0)
		return 1;

	/* Succeeded: says whether no flag was set. */
	return flags == 0U;
}

/*
 * Tells whether an input's min, max and step allow any number from from to to
 * (the times of one day of a date and a time).  A min past its max allows
 * none; without memory everything is allowed.
 */
int
dom_input_span_fits(
	const struct dom_element *element,
	double from,
	double to)
{
	double low;
	double high;
	double number;
	double step;
	double base;
	double first;
	int type;
	int any;
	int error;

	/* The part of the span within the ends. */
	type = dom_input_type(element);
	low = from;
	high = to;
	error = dom_input_attribute_number(element, type, "min", &number);
	if (error == 0)
		low = fmax(low, number);
	error = dom_input_attribute_number(element, type, "max", &number);
	if (error == 0)
		high = fmin(high, number);
	if (low > high)
		return 0;

	/* A step must leave a number in it. */
	error = validity_step(element, type, &step, &base, &any);
	if (error != 0 || any)
		return 1;
	first = base + ceil((low - base) / step) * step;

	/* Succeeded: says whether the first step at or past the low end is in the span. */
	return first <= high;
}

/* Tells whether a text is a valid email address, as the HTML Standard's expression has it. */
static int
validity_email(
	const uint16_t *units,
	size_t length)
{
	static const char local_marks[] = ".!#$%&'*+/=?^_`{|}~-";
	size_t index;
	size_t label;
	uint16_t unit;
	int alnum;

	/* The local part: one or more of the characters it takes, up to the "@". */
	for (index = 0; index < length && units[index] != '@'; index++) {
		unit = units[index];
		alnum = validity_alnum(unit);
		if (!alnum && (unit == 0 || unit > 0x7fU || strchr(local_marks, (int)unit) == NULL))
			return 0;
	}
	if (index == 0 || index >= length)
		return 0;
	index++;

	/* The labels of the domain: letters, digits and inner hyphens, 63 at most, with a dot between them. */
	for (;;) {
		label = 0;
		if (index >= length || !validity_alnum(units[index]))
			return 0;
		while (index < length && units[index] != '.') {
			unit = units[index];
			if (!validity_alnum(unit) && unit != '-')
				return 0;
			index++;
			label++;
		}
		if (label > 63U || units[index - 1U] == '-')
			return 0;
		if (index >= length)
			return 1;
		index++;
	}
}

/* Tells whether a unit is an ASCII letter or digit. */
static int
validity_alnum(
	uint16_t unit)
{
	return (unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z');
}

/* Reads maxlength or minlength: the digits after the spaces and a sign, or -1 when there is none or it is below zero (-0 is 0). */
static long
validity_length_limit(
	const struct dom_element *element,
	const char *name)
{
	struct vm_string *attribute;
	unsigned long number;
	size_t index;
	uint16_t unit;
	int digits;
	int negative;

	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL)
		return -1L;
	index = 0;
	while (index < attribute->length && validity_space(vm_string_at(attribute, index)))
		index++;
	negative = index < attribute->length && vm_string_at(attribute, index) == '-';
	if (negative || (index < attribute->length && vm_string_at(attribute, index) == '+'))
		index++;
	number = 0;
	digits = 0;
	for (; index < attribute->length; index++) {
		unit = vm_string_at(attribute, index);
		if (unit < '0' || unit > '9')
			break;
		digits = 1;
		if (number < VALIDITY_LENGTH_MAX / 10UL)
			number = number * 10UL + (unsigned long)(unit - '0');
		else
			number = VALIDITY_LENGTH_MAX;
	}
	if (!digits || (negative && number != 0))
		return -1L;
	return (long)number;
}

/* Tells whether a unit is one of the HTML Standard's ASCII whitespace. */
static int
validity_space(
	uint16_t unit)
{
	return unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r';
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

	error = validity_digits(units, length, at, 4U, SIZE_MAX, year);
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
	if (*day < 1 || *day > dom_date_month_days(*year, *month))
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
long
dom_date_month_days(
	long year,
	long month)
{
	static const long days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	if (month == 2 && validity_leap(year))
		return 29;
	return days[month - 1];
}

/*
 * Tells the days from January 1, 1970 to a day of the Gregorian calendar.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), days_from_civil,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 * Unlike the source, the era is a plain division (the years given here
 * start at 1, so the year counted from March is never negative), and the
 * count is returned as a double.
 */
double
dom_date_days(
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
int
dom_date_weekday(
	double days)
{
	long whole;

	whole = (long)days;
	return (int)(((whole % 7) + 11) % 7);
}

/*
 * Gives the calendar date of a day counted from January 1, 1970, the
 * inverse of dom_date_days.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), civil_from_days,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 * Unlike the source, the day count comes as a double and is cut to a long.
 */
void
dom_date_civil(
	double days,
	long *year,
	long *month,
	long *day)
{
	long shifted;
	long era;
	long day_of_era;
	long year_of_era;
	long day_of_year;
	long march_month;

	/* Count from March 1 of the year 0, in eras of 400 years. */
	shifted = (long)days + 719468L;
	era = (shifted >= 0 ? shifted : shifted - 146096L) / 146097L;
	day_of_era = shifted - era * 146097L;
	year_of_era = (day_of_era - day_of_era / 1460L + day_of_era / 36524L - day_of_era / 146096L) / 365L;
	day_of_year = day_of_era - (365L * year_of_era + year_of_era / 4L - year_of_era / 100L);
	march_month = (5L * day_of_year + 2L) / 153L;

	/* The month and day, and the year that January and February belong to. */
	*day = day_of_year - (153L * march_month + 2L) / 5L + 1L;
	*month = march_month < 10 ? march_month + 3L : march_month - 9L;
	*year = year_of_era + era * 400L + (*month <= 2 ? 1L : 0L);
}

/*
 * Reads an input's allowed value step in the units of its number view, the
 * type's default when the step attribute is missing or not positive, and
 * the number the steps are counted from: the min, else the value attribute,
 * else the type's base.  *any says the step is "any".  0 or ENOMEM.
 */
static int
validity_step(
	const struct dom_element *element,
	int type,
	double *step,
	double *base,
	int *any)
{
	struct vm_string *step_text;
	double number;
	double start;
	double scale;
	int has_step;
	int error;

	/* "any" has no step. */
	*step = 1.0;
	*base = 0.0;
	step_text = dom_attribute_ascii(element, "step");
	*any = step_text != NULL && validity_equal_folded(step_text, "any");
	if (*any)
		return 0;

	/* The attribute's number, when it is a positive one. */
	error = dom_input_attribute_number(element, DOM_INPUT_NUMBER, "step", &number);
	if (error == ENOMEM)
		return error;
	has_step = error == 0 && number > 0.0;

	/* The type's scale, and its base. */
	scale = 1.0;
	switch (type) {
	case DOM_INPUT_DATE:
		scale = VALIDITY_DAY_MS;
		break;
	case DOM_INPUT_WEEK:
		scale = VALIDITY_WEEK_MS;
		*base = -259200000.0;
		break;
	case DOM_INPUT_TIME:
	case DOM_INPUT_DATETIME_LOCAL:
		scale = 1000.0;
		break;
	default:
		break;
	}

	/* A minute is a time's default step; a day, a week and a month step by whole ones. */
	if (!has_step)
		number = type == DOM_INPUT_TIME || type == DOM_INPUT_DATETIME_LOCAL ? 60.0 : 1.0;
	if (type == DOM_INPUT_MONTH || type == DOM_INPUT_DATE || type == DOM_INPUT_WEEK) {
		number = floor(number + 0.5);
		if (number < 1.0)
			number = 1.0;
	}
	*step = number * scale;
	if (type == DOM_INPUT_TIME || type == DOM_INPUT_DATETIME_LOCAL) {
		*step = floor(*step + 0.5);
		if (*step < 1.0)
			*step = 1.0;
	}

	/* The steps are counted from the min, else from the value attribute. */
	error = dom_input_attribute_number(element, type, "min", &start);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		error = dom_input_attribute_number(element, type, "value", &start);
		if (error == ENOMEM)
			return error;
	}
	if (error == 0)
		*base = start;

	/* Succeeded: the step is read. */
	return 0;
}

/*
 * Places a number on the steps counted from a base: *index is the step it is
 * on, or the one below it when it is between two, and *aligned says which.
 * Types counted in whole milliseconds or months have whole steps and are
 * compared exactly; a number or a range is on a step when it is within a few
 * units in the last place of it.
 */
static void
validity_step_place(
	int type,
	double number,
	double base,
	double step,
	double *index,
	int *aligned)
{
	double difference;
	double remainder;
	double slack;

	/* Whole units divide exactly. */
	difference = number - base;
	if (type != DOM_INPUT_NUMBER && type != DOM_INPUT_RANGE) {
		remainder = fmod(difference, step);
		if (remainder < 0.0)
			remainder += step;
		*aligned = remainder == 0.0;
		*index = (difference - remainder) / step;
		return;
	}

	/* A binary fraction misses a decimal step by the rounding of its parts. */
	*index = floor(difference / step + 0.5);
	slack = VALIDITY_STEP_ULPS * DBL_EPSILON * fmax(fabs(number), fabs(base));
	*aligned = fabs(difference - *index * step) <= slack;
	if (!*aligned)
		*index = floor(difference / step);
}

/*
 * Finds the ends a step stays within: a range's own, else the attributes'
 * min and max within what the type can hold.  *explicit_ends says both came
 * from attributes (a min past the max then moves nothing).  0 or ENOMEM.
 */
static int
validity_bounds(
	const struct dom_element *element,
	int type,
	double *low,
	double *high,
	int *explicit_ends)
{
	struct dom_range range;
	double number;
	int has_low;
	int has_high;
	int error;

	/* A range always has both, the max never below the min. */
	*explicit_ends = 0;
	if (type == DOM_INPUT_RANGE) {
		error = dom_input_range(element, &range);
		if (error != 0)
			return error;
		*low = range.minimum;
		*high = range.maximum;
		return 0;
	}

	/* What the type can hold. */
	*low = -HUGE_VAL;
	*high = HUGE_VAL;
	switch (type) {
	case DOM_INPUT_DATE:
	case DOM_INPUT_WEEK:
	case DOM_INPUT_DATETIME_LOCAL:
		*low = VALIDITY_MS_MIN;
		*high = VALIDITY_MS_MAX;
		break;
	case DOM_INPUT_MONTH:
		*low = (double)VALIDITY_MONTH_MIN;
		*high = (double)VALIDITY_MONTH_MAX;
		break;
	case DOM_INPUT_TIME:
		*low = 0.0;
		*high = VALIDITY_DAY_MS - 1.0;
		break;
	default:
		break;
	}

	/* The attributes narrow them. */
	error = dom_input_attribute_number(element, type, "min", &number);
	if (error == ENOMEM)
		return error;
	has_low = error == 0;
	if (has_low)
		*low = fmax(*low, number);
	error = dom_input_attribute_number(element, type, "max", &number);
	if (error == ENOMEM)
		return error;
	has_high = error == 0;
	if (has_high)
		*high = fmin(*high, number);

	/* Succeeded: the ends are read. */
	*explicit_ends = has_low && has_high;
	return 0;
}

/* Counts the digits after the point of a number's shortest decimal text.  0 or ENOMEM. */
static int
validity_decimals(
	double number,
	int *decimals)
{
	struct wb_buffer text;
	size_t index;
	int after;
	int exponent;
	int negative;
	int point;
	int error;

	/* The number as scripts write it. */
	*decimals = 0;
	wb_buffer_init(&text);
	error = vm_number_to_text(number, 10, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* The digits after the point, then the exponent moves it. */
	after = 0;
	point = 0;
	exponent = 0;
	negative = 0;
	for (index = 0; index < text.length && text.data[index] != 'e'; index++) {
		if (text.data[index] == '.')
			point = 1;
		else if (point)
			after++;
	}
	for (index++; index < text.length; index++) {
		if (text.data[index] == '-')
			negative = 1;
		else if (text.data[index] >= '0' && text.data[index] <= '9')
			exponent = exponent * 10 + (text.data[index] - '0');
	}
	wb_buffer_release(&text);
	after += negative ? exponent : -exponent;

	/* Succeeded: the count is read. */
	*decimals = after > 0 ? after : 0;
	return 0;
}

/* Rounds a stepped number to as many decimals as the step and the base have (at most 20).  0 or ENOMEM. */
static int
validity_round(
	double step,
	double base,
	double *number)
{
	double scale;
	double scaled;
	int decimals;
	int base_decimals;
	int error;

	/* The decimals of the two. */
	error = validity_decimals(step, &decimals);
	if (error != 0)
		return error;
	error = validity_decimals(base, &base_decimals);
	if (error != 0)
		return error;
	if (base_decimals > decimals)
		decimals = base_decimals;
	if (decimals > 20)
		return 0;

	/* A number whose digits a double cannot hold that far stays as it is. */
	scale = pow(10.0, (double)decimals);
	scaled = *number * scale;
	if (fabs(scaled) < 9e15)
		*number = floor(scaled + 0.5) / scale;

	/* Succeeded: the number is rounded. */
	return 0;
}

/* Writes a time of a day: hours and minutes, then seconds and milliseconds when there are any (trimmed drops the fraction's zeros). */
static void
validity_time_text(
	double ms,
	int trimmed,
	char *text,
	size_t size)
{
	long whole;
	long hours;
	long minutes;
	long seconds;
	long fraction;
	size_t length;

	/* The fields of the time. */
	whole = (long)ms;
	hours = whole / 3600000L;
	minutes = whole / 60000L % 60L;
	seconds = whole / 1000L % 60L;
	fraction = whole % 1000L;

	/* As few fields as say the time. */
	if (seconds == 0 && fraction == 0) {
		snprintf(text, size, "%02ld:%02ld", hours, minutes);
		return;
	}
	if (fraction == 0) {
		snprintf(text, size, "%02ld:%02ld:%02ld", hours, minutes, seconds);
		return;
	}
	snprintf(text, size, "%02ld:%02ld:%02ld.%03ld", hours, minutes, seconds, fraction);
	if (!trimmed)
		return;
	length = strlen(text);
	while (length > 0 && text[length - 1U] == '0') {
		length--;
		text[length] = '\0';
	}
}
