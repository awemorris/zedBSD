/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a <progress> and a <meter> show: how far their value is between its
 * ends, and which of its three ranges a meter's is in, from the numbers
 * their attributes begin with (the prelude's IDL attributes read them by
 * the same rules).
 * https://html.spec.whatwg.org/multipage/form-elements.html#the-progress-element
 * https://html.spec.whatwg.org/multipage/form-elements.html#the-meter-element
 */

#include "dom/dom.h"

#include <math.h>
#include <stdlib.h>

/* The most characters of a number that are read without memory of their own. */
#define GAUGE_TEXT_MAX	64

static double gauge_number(const struct dom_element *element, const char *name, double fallback);
static double gauge_clamp(double number, double least, double most);

/*
 * Reports how far a progress bar's value is (0 to 1), or -1 for one without
 * a value (an indeterminate one).
 */
double
dom_progress_position(
	const struct dom_element *element)
{
	const struct vm_string *attribute;
	double most;
	double value;

	/* One without the attribute has no value. */
	attribute = dom_attribute_ascii(element, "value");
	if (attribute == NULL)
		return -1.0;

	/* Reads the end, which is positive and 1 without one. */
	most = gauge_number(element, "max", 1.0);
	if (most <= 0.0)
		most = 1.0;

	/* Reads the value and keeps it between 0 and the end. */
	value = gauge_number(element, "value", 0.0);
	value = gauge_clamp(value, 0.0, most);

	/* Reports the value as a share of the end. */
	return value / most;
}

/*
 * Reports how far a meter's value is between its ends (0 to 1), and in
 * *range how good the part of the gauge it is in is (DOM_METER_*).
 */
double
dom_meter_position(
	const struct dom_element *element,
	int *range)
{
	double least;
	double most;
	double low;
	double high;
	double optimum;
	double value;
	double number;
	double length;
	int finite;

	/* Reads the ends; the upper one is not below the lower one. */
	least = gauge_number(element, "min", 0.0);
	most = gauge_number(element, "max", 1.0);
	if (most < least)
		most = least;

	/* Reads the value and keeps it between the ends. */
	number = gauge_number(element, "value", 0.0);
	value = gauge_clamp(number, least, most);

	/* Reads where the low part ends and the high part starts, each kept between the ones before it. */
	number = gauge_number(element, "low", least);
	low = gauge_clamp(number, least, most);
	number = gauge_number(element, "high", most);
	high = gauge_clamp(number, low, most);

	/* Reads the optimum, the middle without one. */
	number = gauge_number(element, "optimum", (least + most) / 2.0);
	optimum = gauge_clamp(number, least, most);

	/* The part with the optimum is the best; the farther the value's part is from it, the worse. */
	*range = DOM_METER_OPTIMUM;
	if (optimum < low) {
		if (value > high) {
			*range = DOM_METER_WORST;
		} else if (value > low) {
			*range = DOM_METER_SUBOPTIMUM;
		}
	} else if (optimum > high) {
		if (value < low) {
			*range = DOM_METER_WORST;
		} else if (value < high) {
			*range = DOM_METER_SUBOPTIMUM;
		}
	} else if (value < low || value > high) {
		*range = DOM_METER_SUBOPTIMUM;
	}

	/* A gauge with no length shows nothing. */
	if (most <= least)
		return 0.0;

	/* Nor does one whose ends are farther apart than a number can say. */
	length = most - least;
	finite = isfinite(length);
	if (!finite)
		return 0.0;

	/* Reports the value's share of the gauge. */
	return (value - least) / length;
}

/* Reads the number an attribute begins with, or the fallback without one or with one past the range of a double. */
static double
gauge_number(
	const struct dom_element *element,
	const char *name,
	double fallback)
{
	const struct vm_string *attribute;
	char local[GAUGE_TEXT_MAX];
	char *text;
	char *end;
	double number;
	size_t length;
	size_t index;
	uint16_t unit;
	int finite;

	/* One without the attribute gives the fallback. */
	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL)
		return fallback;

	/* Skips the leading white space. */
	index = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
			break;
		index++;
	}

	/* Makes room for the characters that are left, when they do not fit in the small buffer. */
	text = local;
	if (attribute->length - index >= sizeof(local)) {
		text = malloc(attribute->length - index + 1U);
		if (text == NULL)
			return fallback;
	}

	/* Copies the characters a decimal number may have (no name of a number, and no hexadecimal one). */
	length = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if ((unit < '0' || unit > '9') &&
		    unit != '+' &&
		    unit != '-' &&
		    unit != '.' &&
		    unit != 'e' &&
		    unit != 'E')
			break;
		text[length] = (char)unit;
		length++;
		index++;
	}
	text[length] = '\0';

	/* Reads the number they begin with; none, or one too large, gives the fallback. */
	number = strtod(text, &end);
	finite = isfinite(number);
	if (end == text || !finite)
		number = fallback;

	/* Frees the room made for a long number. */
	if (text != local)
		free(text);

	/* Reports the number. */
	return number;
}

/* Keeps a number between two ends. */
static double
gauge_clamp(
	double number,
	double least,
	double most)
{
	/* Past the upper end, the upper end. */
	if (number > most)
		return most;

	/* Between the ends, the number itself. */
	if (number > least)
		return number;

	/* Reports the lower end. */
	return least;
}
