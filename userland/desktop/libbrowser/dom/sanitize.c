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

static void sanitize_lines(struct wb_units *units);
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
	case DOM_INPUT_RANGE:
		error = sanitize_range(element, units);
		return error;
	case DOM_INPUT_NUMBER:
	case DOM_INPUT_DATE:
	case DOM_INPUT_MONTH:
	case DOM_INPUT_WEEK:
	case DOM_INPUT_TIME:
	case DOM_INPUT_DATETIME_LOCAL:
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
 * The range state's value sanitization: a value that is not a number takes
 * the default (halfway between the minimum and the maximum), then the value
 * is clamped to them and rounded to the nearest step from the step base.
 */
static int
sanitize_range(
	const struct dom_element *element,
	struct wb_units *units)
{
	struct vm_string *step_text;
	struct wb_buffer text;
	double minimum;
	double maximum;
	double step;
	double base;
	double value;
	double steps;
	size_t index;
	uint16_t unit;
	int status;

	/* The minimum (0) and the maximum (100), the maximum never below the minimum. */
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "min", &minimum);
	if (status == ENOMEM)
		return status;
	if (status != 0)
		minimum = 0.0;
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "max", &maximum);
	if (status == ENOMEM)
		return status;
	if (status != 0)
		maximum = 100.0;
	if (maximum < minimum)
		maximum = minimum;

	/* The step: 1 when absent or not a positive number, 0 for any. */
	step_text = dom_attribute_ascii(element, "step");
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "step", &step);
	if (status == ENOMEM)
		return status;
	if (status != 0 || step <= 0.0)
		step = 1.0;
	if (step_text != NULL && step_text->length == 3) {
		for (index = 0; index < 3U; index++) {
			unit = vm_string_at(step_text, index);
			if (unit >= 'A' && unit <= 'Z')
				unit += 'a' - 'A';
			if (unit != (uint16_t)"any"[index])
				break;
		}
		if (index == 3U)
			step = 0.0;
	}

	/* The step base: the minimum when given, else the value attribute's number, else 0. */
	status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "min", &base);
	if (status == ENOMEM)
		return status;
	if (status != 0) {
		status = dom_input_attribute_number(element, DOM_INPUT_RANGE, "value", &base);
		if (status == ENOMEM)
			return status;
		if (status != 0)
			base = 0.0;
	}

	/* The value's number, or the default. */
	status = dom_input_number(DOM_INPUT_RANGE, units->data, units->length, &value);
	if (status == ENOMEM)
		return status;
	if (status != 0) {
		status = sanitize_round(minimum + (maximum - minimum) / 2.0, &value);
		if (status != 0)
			return status;
	}

	/* Clamped, then the nearest step (a half step away from the base), kept within the range. */
	if (value < minimum)
		value = minimum;
	if (value > maximum)
		value = maximum;
	status = sanitize_round(value, &value);
	if (status != 0)
		return status;
	if (step > 0.0) {
		status = sanitize_round((value - base) / step, &steps);
		if (status != 0)
			return status;
		status = sanitize_round(base + round(steps) * step, &value);
		if (status != 0)
			return status;
		if (value > maximum)
			status = sanitize_round(value - step, &value);
		else if (value < minimum)
			status = sanitize_round(value + step, &value);
		if (status != 0)
			return status;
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
