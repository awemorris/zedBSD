/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The value sanitization of an input, by its type (the HTML Standard's
 * value sanitization algorithms).  A script's value, the value a control
 * draws and edits and the one the style engine asks of all pass here, so
 * they never differ.
 *
 * As validity.c's functions, these only read the document and may run on
 * the threads the style engine styles on.
 */

#include "dom/dom.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The longest value a date or time input keeps. */
#define SANITIZE_DATETIME_MAX 64U

static void sanitize_lines(struct wb_units *units);
static void sanitize_strip(struct wb_units *units);
static void sanitize_list(struct wb_units *units);
static size_t sanitize_item(struct wb_units *units, size_t start, size_t end, size_t kept);
static int sanitize_space(uint16_t unit);
static int sanitize_round(double number, double *out);
static int sanitize_range(const struct dom_element *element, struct wb_units *units);
static void sanitize_local(struct wb_units *units);

/*
 * Applies the value sanitization algorithm of an input's type to a value.
 * A color is left as it is: its form needs the reading of CSS.  Returns 0
 * or ENOMEM.
 */
int
dom_input_sanitize(
	const struct dom_element *element,
	struct wb_units *units)
{
	double number;
	int type;
	int error;

	type = dom_input_type(element);
	switch (type) {
	case DOM_INPUT_TEXT:
	case DOM_INPUT_SEARCH:
	case DOM_INPUT_TEL:
	case DOM_INPUT_PASSWORD:
		sanitize_lines(units);
		return 0;
	case DOM_INPUT_URL:
		sanitize_lines(units);
		sanitize_strip(units);
		return 0;
	case DOM_INPUT_EMAIL:
		/* With multiple, the value is a list whose items are each trimmed. */
		sanitize_lines(units);
		if (dom_attribute_ascii(element, "multiple") != NULL)
			sanitize_list(units);
		else
			sanitize_strip(units);
		return 0;
	case DOM_INPUT_RANGE:
		error = sanitize_range(element, units);
		return error;
	case DOM_INPUT_NUMBER:
	case DOM_INPUT_DATE:
	case DOM_INPUT_MONTH:
	case DOM_INPUT_WEEK:
	case DOM_INPUT_TIME:
	case DOM_INPUT_DATETIME_LOCAL:
		/* No date or time is written in more units than this: a longer value is not parsed at all. */
		if (type != DOM_INPUT_NUMBER && units->length > SANITIZE_DATETIME_MAX) {
			wb_units_clear(units);
			return 0;
		}

		/* A value that is not valid for the type is empty. */
		error = dom_input_number(type, units->data, units->length, &number);
		if (error == EINVAL)
			wb_units_clear(units);
		else if (error != 0)
			return error;
		else if (type == DOM_INPUT_DATETIME_LOCAL)
			sanitize_local(units);
		return 0;
	default:
		break;
	}

	/* Succeeded: no other type changes its value. */
	return 0;
}

/*
 * Reads text typed into a number field as a number, as the field shows it:
 * without exponent, a leading plus and a trailing decimal point go
 * ("+1" and "1." are 1), when the rest is only digits and decimal points.
 */
void
dom_input_number_typed(
	struct wb_units *units)
{
	size_t start;
	size_t index;

	/* Nothing typed and a number with an exponent are read as typed. */
	if (units->length == 0)
		return;
	for (index = 0; index < units->length; index++) {
		if (units->data[index] == 'e' || units->data[index] == 'E')
			return;
	}

	/* The digits after the sign, which are all that may follow it. */
	start = units->data[0] == '-';
	if (units->length >= 2 && units->data[0] == '+')
		start = 1;
	for (index = start; index < units->length; index++) {
		if (units->data[index] != '.' && (units->data[index] < '0' || units->data[index] > '9'))
			return;
	}

	/* Drop the plus, then a trailing decimal point after something. */
	if (units->data[0] == '+') {
		memmove(units->data, units->data + 1, (units->length - 1) * sizeof(units->data[0]));
		units->length--;
	}
	if (units->length >= 2 && units->data[units->length - 1] == '.')
		units->length--;
}

/* Drops the line breaks of a value. */
static void
sanitize_lines(
	struct wb_units *units)
{
	size_t index;
	size_t kept;

	kept = 0;
	for (index = 0; index < units->length; index++) {
		if (units->data[index] != '\r' && units->data[index] != '\n')
			units->data[kept++] = units->data[index];
	}
	units->length = kept;
}

/* Drops the ASCII white space at both ends of a value. */
static void
sanitize_strip(
	struct wb_units *units)
{
	units->length = sanitize_item(units, 0, units->length, 0);
}

/* Drops the ASCII white space around each item of a comma-separated value; an empty item stays. */
static void
sanitize_list(
	struct wb_units *units)
{
	size_t start;
	size_t index;
	size_t kept;

	kept = 0;
	start = 0;
	for (index = 0; index <= units->length; index++) {
		if (index < units->length && units->data[index] != ',')
			continue;

		/* The item up to the comma or the end, and the comma after it. */
		kept = sanitize_item(units, start, index, kept);
		if (index < units->length)
			units->data[kept++] = ',';
		start = index + 1;
	}
	units->length = kept;
}

/*
 * Moves the units from start to end, without the white space at both ends, to
 * kept (never after start), and returns where they end.
 */
static size_t
sanitize_item(
	struct wb_units *units,
	size_t start,
	size_t end,
	size_t kept)
{
	size_t length;
	int space;

	/* The white space before and after the item. */
	while (start < end) {
		space = sanitize_space(units->data[start]);
		if (!space)
			break;
		start++;
	}
	while (end > start) {
		space = sanitize_space(units->data[end - 1]);
		if (!space)
			break;
		end--;
	}

	/* The rest moves down in place. */
	length = end - start;
	if (length != 0)
		memmove(units->data + kept, units->data + start, length * sizeof(units->data[0]));

	/* Succeeded: the item ends here. */
	return kept + length;
}

/* Tells whether a unit is ASCII white space. */
static int
sanitize_space(
	uint16_t unit)
{
	return unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r' || unit == ' ';
}

/* Rounds to 15 significant digits, so that decimal steps do not show binary rounding errors (0.1 * 3 is 0.3). */
static int
sanitize_round(
	double number,
	double *out)
{
	struct wb_buffer text;
	int status;

	/* Zero and the values without a finite decimal form stay as they are. */
	if (number == 0.0 || !isfinite(number)) {
		*out = number;
		return 0;
	}

	/* The magnitude's digits, read back as the nearest double. */
	wb_buffer_init(&text);
	status = vm_number_to_precision(fabs(number), 15, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	*out = vm_number_parse((const char *)text.data, text.length);
	if (number < 0.0)
		*out = -*out;
	wb_buffer_release(&text);

	/* Succeeded: the rounded number is written. */
	return 0;
}

/*
 * Reads what a range input's value moves in from its min, max, step and
 * value attributes.  Returns 0 or ENOMEM.
 */
int
dom_input_range(
	const struct dom_element *element,
	struct dom_range *range)
{
	struct vm_string *step_text;
	size_t index;
	uint16_t unit;
	int has_minimum;
	int status;

	/* The minimum (0) and the maximum (100), the maximum never below the minimum. */
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "min", &range->minimum);
	if (status == ENOMEM)
		return status;
	has_minimum = status == 0;
	if (!has_minimum)
		range->minimum = 0.0;
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "max", &range->maximum);
	if (status == ENOMEM)
		return status;
	if (status != 0)
		range->maximum = 100.0;
	if (range->maximum < range->minimum)
		range->maximum = range->minimum;

	/* The step: 1 when absent or not a positive number, 0 for any. */
	step_text = dom_attribute_ascii(element, "step");
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "step", &range->step);
	if (status == ENOMEM)
		return status;
	if (status != 0 || range->step <= 0.0)
		range->step = 1.0;
	if (step_text != NULL && step_text->length == 3) {
		for (index = 0; index < 3U; index++) {
			unit = vm_string_at(step_text, index);
			if (unit >= 'A' && unit <= 'Z')
				unit += 'a' - 'A';
			if (unit != (uint16_t)"any"[index])
				break;
		}
		if (index == 3U)
			range->step = 0.0;
	}

	/* The step base: the minimum when given, else the value attribute's number, else 0. */
	range->base = range->minimum;
	if (!has_minimum) {
		status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "value", &range->base);
		if (status == ENOMEM)
			return status;
		if (status != 0)
			range->base = 0.0;
	}

	/* Succeeded: the range is read. */
	return 0;
}

/*
 * Tells how far a range input's value is from its minimum (0) to its
 * maximum (1), which is where its thumb stands; 0 when the two are the
 * same.  Returns 0 or ENOMEM.
 */
int
dom_input_range_ratio(
	struct dom_element *element,
	double *ratio)
{
	struct dom_range range;
	struct wb_units units;
	double value;
	int error;

	/* The ends, and the value as the control shows it. */
	*ratio = 0.0;
	error = dom_input_range(element, &range);
	if (error != 0)
		return error;
	wb_units_init(&units);
	error = dom_control_value(element, &units);
	if (error == 0)
		error = dom_input_number(DOM_INPUT_RANGE, units.data, units.length, &value);
	wb_units_release(&units);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* An end moved after the value was set may leave it outside. */
	if (value < range.minimum)
		value = range.minimum;
	if (value > range.maximum)
		value = range.maximum;

	/* Halved first, as two ends far apart have no finite distance. */
	if (range.maximum > range.minimum)
		*ratio = (value / 2.0 - range.minimum / 2.0) / (range.maximum / 2.0 - range.minimum / 2.0);

	/* Succeeded: the ratio is found. */
	return 0;
}

/*
 * The range state's value sanitization: a value that is not a number takes
 * the default (halfway between the minimum and the maximum), then the value
 * is clamped to them and rounded to the nearest step from the step base.
 */
static int
sanitize_range(
	const struct dom_element *element,
	struct wb_units *units)
{
	struct dom_range range;
	struct wb_buffer text;
	double value;
	double steps;
	double stepped;
	size_t index;
	uint16_t unit;
	int status;

	/* The ends, the step and its base. */
	status = dom_input_range(element, &range);
	if (status != 0)
		return status;

	/* The value's number, or the default. */
	status = dom_input_number(DOM_INPUT_RANGE, units->data, units->length, &value);
	if (status == ENOMEM)
		return status;
	if (status != 0) {
		status = sanitize_round(range.minimum + (range.maximum - range.minimum) / 2.0, &value);
		if (status != 0)
			return status;
	}

	/* Clamped, then the nearest step (a half step away from the base), kept within the range. */
	if (value < range.minimum)
		value = range.minimum;
	if (value > range.maximum)
		value = range.maximum;
	status = sanitize_round(value, &value);
	if (status != 0)
		return status;
	if (range.step > 0.0) {
		status = sanitize_round((value - range.base) / range.step, &steps);
		if (status != 0)
			return status;
		status = sanitize_round(range.base + round(steps) * range.step, &stepped);
		if (status != 0)
			return status;
		if (stepped > range.maximum)
			status = sanitize_round(stepped - range.step, &stepped);
		else if (stepped < range.minimum)
			status = sanitize_round(stepped + range.step, &stepped);
		if (status != 0)
			return status;

		/*
		 * A distance from the base past the largest number has no step to round to, and a range with no step
		 * multiple between its minimum and maximum has none either: the clamped value stays.
		 */
		if (isfinite(stepped) && stepped >= range.minimum && stepped <= range.maximum)
			value = stepped;
	}

	/* The number's shortest decimal text replaces the value. */
	wb_buffer_init(&text);
	status = vm_number_to_text(value, 10, &text);
	if (status != 0) {
		wb_buffer_release(&text);
		return status;
	}
	wb_units_clear(units);
	for (index = 0; index < text.length; index++) {
		unit = text.data[index];
		status = wb_units_append(units, &unit, 1);
		if (status != 0)
			break;
	}
	wb_buffer_release(&text);
	return status;
}

/*
 * Writes a valid local date and time in its normalized (shortest) form, in
 * place: a T between the two, no leading zeros of a year of more than four
 * digits, no fraction's trailing zeros and no second when it is zero.
 */
static void
sanitize_local(
	struct wb_units *units)
{
	size_t year;
	size_t drop;
	size_t time;
	size_t index;

	/* The year's extra zeros; the month, the day and the time after it have fixed places. */
	for (year = 0; units->data[year] != '-'; year++)
		continue;
	for (drop = 0; year - drop > 4U && units->data[drop] == '0'; drop++)
		continue;
	for (index = drop; index < units->length; index++)
		units->data[index - drop] = units->data[index];
	units->length -= drop;
	time = year - drop + 7U;
	units->data[time - 1U] = 'T';

	/* The second of ":ss" or ":ss.fff" after "hh:mm": the fraction's zeros and its point, then the second when it is zero. */
	if (units->length > time + 8U) {
		while (units->data[units->length - 1U] == '0')
			units->length--;
		if (units->data[units->length - 1U] == '.')
			units->length--;
	}
	if (units->length == time + 8U && units->data[time + 6U] == '0' && units->data[time + 7U] == '0')
		units->length = time + 5U;
}
