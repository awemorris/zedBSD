/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of a control's constraint validation that the DOM alone cannot
 * judge, for the style engine's :valid and :invalid: an input's pattern,
 * which is a regular expression, and whether the value of a URL input is a
 * URL.  They are the ones the scripts' ValidityState judges the same way.
 * The compiled pattern is kept with the control.
 */

#include "bind/bind.h"
#include "css/css.h"
#include "dom/dom.h"
#include "js/regexp.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The compiled pattern of a control: the attribute's text it was made of, and the program (NULL: the text is not a valid pattern). */
struct control_pattern {
	struct wb_units source;
	struct js_regexp_program *program;
};

static int control_url_mismatch(const struct wb_units *value, int *mismatch);
static int control_pattern_of(struct dom_element *element, const struct vm_string *attribute, struct js_regexp_program **program);
static int control_pattern_mismatch(struct dom_element *element, const struct wb_units *value, int *mismatch);
static void control_pattern_free(void *cache);

/*
 * Judges the validity bits of a control that dom_control_validity leaves
 * unknown (given in *flags), and writes in *flags the ones it has.  The
 * style engine calls it from the thread that keeps the styles.  Returns 0
 * or ENOMEM.
 */
int
bind_control_check(
	void *context,
	struct dom_element *element,
	unsigned *flags)
{
	struct wb_units value;
	unsigned asked;
	int mismatch;
	int error;

	UNUSED_PARAMETER(context);

	/* Nothing is judged of an empty value. */
	asked = *flags;
	*flags = 0U;
	wb_units_init(&value);
	error = dom_control_validation_value(element, &value);
	if (error != 0 || value.length == 0) {
		wb_units_release(&value);
		return error;
	}

	/* A URL input's value must be a URL. */
	if ((asked & DOM_VALIDITY_TYPE_MISMATCH) != 0U) {
		error = control_url_mismatch(&value, &mismatch);
		if (error == 0 && mismatch)
			*flags |= DOM_VALIDITY_TYPE_MISMATCH;
	}

	/* Each value must match the pattern. */
	if (error == 0 && (asked & DOM_VALIDITY_PATTERN_MISMATCH) != 0U) {
		error = control_pattern_mismatch(element, &value, &mismatch);
		if (error == 0 && mismatch)
			*flags |= DOM_VALIDITY_PATTERN_MISMATCH;
	}
	wb_units_release(&value);
	return error;
}

/* Tells in *mismatch whether a text is not an absolute URL.  Returns 0 or ENOMEM. */
static int
control_url_mismatch(
	const struct wb_units *value,
	int *mismatch)
{
	struct wb_buffer text;
	struct net_url url;
	int error;

	*mismatch = 0;
	wb_buffer_init(&text);
	error = wb_units_to_utf8(value->data, value->length, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}
	error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);
	wb_buffer_release(&text);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		*mismatch = 1;
		return 0;
	}
	net_url_release(&url);
	return 0;
}

/*
 * Finds the program of a control's pattern attribute, compiling it (to match
 * a whole value, with the v flag) when the control holds none for that
 * text.  *program is NULL for a text that is not a pattern.  Returns 0 or
 * ENOMEM.
 */
static int
control_pattern_of(
	struct dom_element *element,
	const struct vm_string *attribute,
	struct js_regexp_program **program)
{
	static const char head[] = "^(?:";
	static const char tail[] = ")$";
	struct control_pattern *cache;
	struct dom_control *control;
	struct wb_units source;
	struct wb_units whole;
	const char *message;
	size_t index;
	uint16_t unit;
	int same;
	int error;

	*program = NULL;
	control = dom_control_of(element);
	if (control == NULL)
		return ENOMEM;

	/* The attribute's text. */
	wb_units_init(&source);
	error = 0;
	for (index = 0; index < attribute->length && error == 0; index++) {
		unit = vm_string_at(attribute, index);
		error = wb_units_append(&source, &unit, 1);
	}
	if (error != 0) {
		wb_units_release(&source);
		return error;
	}

	/* The program kept for that text. */
	cache = control->check_cache;
	if (cache != NULL) {
		same = cache->source.length == source.length &&
		    (source.length == 0 || memcmp(cache->source.data, source.data, source.length * sizeof(source.data[0])) == 0);
		if (same) {
			wb_units_release(&source);
			*program = cache->program;
			return 0;
		}
		control_pattern_free(cache);
		control->check_cache = NULL;
		control->check_cache_free = NULL;
	}

	/* The whole value must match, so the text is anchored. */
	wb_units_init(&whole);
	for (index = 0; head[index] != '\0' && error == 0; index++) {
		unit = (uint16_t)(unsigned char)head[index];
		error = wb_units_append(&whole, &unit, 1);
	}
	if (error == 0 && source.length != 0)
		error = wb_units_append(&whole, source.data, source.length);
	for (index = 0; tail[index] != '\0' && error == 0; index++) {
		unit = (uint16_t)(unsigned char)tail[index];
		error = wb_units_append(&whole, &unit, 1);
	}
	cache = NULL;
	if (error == 0) {
		cache = calloc(1, sizeof(*cache));
		if (cache == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		wb_units_release(&whole);
		wb_units_release(&source);
		return error;
	}

	/* A text that does not compile is kept too, so it is not compiled again. */
	error = js_regexp_compile(whole.data, whole.length, JS_REGEXP_UNICODE_SETS, &cache->program, &message);
	wb_units_release(&whole);
	if (error == ENOMEM) {
		wb_units_release(&source);
		free(cache);
		return error;
	}
	if (error != 0)
		cache->program = NULL;
	cache->source = source;
	control->check_cache = cache;
	control->check_cache_free = control_pattern_free;
	*program = cache->program;
	return 0;
}

/*
 * Tells in *mismatch whether a value (each address of an email list) does
 * not match the pattern attribute of a control.  An attribute that is not
 * a pattern, and a match that goes on too long, mismatch nothing.  Returns
 * 0 or ENOMEM.
 */
static int
control_pattern_mismatch(
	struct dom_element *element,
	const struct wb_units *value,
	int *mismatch)
{
	struct js_regexp_input input;
	struct js_regexp_program *program;
	struct vm_string *attribute;
	size_t *captures;
	size_t at;
	size_t start;
	size_t length;
	uint32_t count;
	int matched;
	int error;

	*mismatch = 0;
	attribute = dom_attribute_ascii(element, "pattern");
	if (attribute == NULL)
		return 0;
	error = control_pattern_of(element, attribute, &program);
	if (error != 0 || program == NULL)
		return error;
	count = js_regexp_capture_count(program);
	captures = malloc((size_t)count * 2U * sizeof(*captures));
	if (captures == NULL)
		return ENOMEM;

	/* Each value the control checks. */
	at = 0;
	while (!*mismatch && dom_control_value_item(element, value, &at, &start, &length)) {
		memset(&input, 0, sizeof(input));
		input.units = value->data + start;
		input.length = length;
		error = js_regexp_match(program, &input, 0, captures, &matched);
		if (error != 0)
			break;
		if (!matched)
			*mismatch = 1;
	}
	free(captures);
	if (error == ENOMEM)
		return error;
	return 0;
}

/* Releases a control's compiled pattern. */
static void
control_pattern_free(
	void *cache)
{
	struct control_pattern *pattern;

	pattern = cache;
	wb_units_release(&pattern->source);
	if (pattern->program != NULL)
		js_regexp_free(pattern->program);
	free(pattern);
}
