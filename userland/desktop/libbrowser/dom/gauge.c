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
#include <string.h>

/* The most characters of a number that are read without memory of their own. */
#define GAUGE_TEXT_MAX	64

static double gauge_number(const struct dom_element *element, const char *name, double fallback);
static double gauge_clamp(double number, double least, double most);

/* How far a progress bar's value is (0 to 1), or -1 for one without a value (an indeterminate one). */
double
dom_progress_position(
	const struct dom_element *element)
{
	double most;
	double value;

	/* One without the attribute has no value. */
	if (dom_attribute_ascii(element, "value") == NULL)
		return -1.0;

	/* The end is positive, 1 without one. */
	most = gauge_number(element, "max", 1.0);
	if (most <= 0.0)
		most = 1.0;
	value = gauge_number(element, "value", 0.0);

	/* Reports the value between 0 and the end, as a share of it. */
	return gauge_clamp(value, 0.0, most) / most;
}

/* How far a meter's value is between its ends (0 to 1), and in *range how good the part of the gauge it is in is (DOM_METER_*). */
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

	/* The numbers, each kept between the ones before it. */
	least = gauge_number(element, "min", 0.0);
	most = gauge_number(element, "max", 1.0);
	if (most < least)
		most = least;
	value = gauge_clamp(gauge_number(element, "value", 0.0), least, most);
	low = gauge_clamp(gauge_number(element, "low", least), least, most);
	high = gauge_clamp(gauge_number(element, "high", most), low, most);
	optimum = gauge_clamp(gauge_number(element, "optimum", (least + most) / 2.0), least, most);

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

	/* Reports the value's share of the gauge. */
	return (value - least) / (most - least);
}

/* The number an attribute begins with, or the fallback without one or with one past the range of a double. */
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

	/* The characters after the leading white space that a decimal number may have (no name of a number, and no hexadecimal one). */
	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL)
		return fallback;
	index = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
			break;
		index++;
	}
	text = local;
	if (attribute->length - index >= sizeof(local)) {
		text = malloc(attribute->length - index + 1U);
		if (text == NULL)
			return fallback;
	}
	length = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if ((unit < '0' || unit > '9') && unit != '+' && unit != '-' && unit != '.' && unit != 'e' && unit != 'E')
			break;
		text[length++] = (char)unit;
		index++;
	}
	text[length] = '\0';

	/* The number they begin with. */
	number = strtod(text, &end);
	if (end == text || !isfinite(number))
		number = fallback;
	if (text != local)
		free(text);

	/* Reports the number. */
	return number;
}

/* A number kept between two ends. */
static double
gauge_clamp(
	double number,
	double least,
	double most)
{
	/* Past an end, the end. */
	if (number > most)
		return most;
	if (number > least)
		return number;

	/* Reports the lower end. */
	return least;
}
