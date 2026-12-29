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
 *
 * The style engine asks for each selector that a control is tried with, and
 * a form asks for all of its controls, so the control keeps what was found
 * of its last value besides the compiled pattern: the same question again
 * runs no expression.  All of it is C storage made and read on the thread
 * that keeps the styles; it goes with the control.
 *
 * A style also may not hold the page up for long, whatever pattern the page
 * wrote, and no script can end it.  A match for a style gets far fewer steps
 * than one for a script, and one that does not end in them counts as a
 * match.  So for such a pattern and value :valid can match a control whose
 * checkValidity(), which goes on to its answer, says it is not valid.
 */

#include "bind/bind.h"
#include "css/css.h"
#include "dom/dom.h"
#include "js/regexp.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many times the matcher may ask whether to go on (once in 65536 steps) while the pattern of one value is judged: about a million steps. */
#define CONTROL_POLLS_MAX	16U

/* What a control keeps of its checks (struct dom_control's check_cache). */
struct control_check {
	/* The pattern attribute's text the program was made of (compiled says there is one), and the program (NULL: the text is not a valid pattern). */
	struct wb_units source;
	struct js_regexp_program *program;
	int compiled;

	/* The last value judged and whether it was a list of addresses, the bits judged of it (DOM_VALIDITY_*; the pattern's for the program above) and the ones it has. */
	struct wb_units value;
	int listed;
	unsigned judged;
	unsigned found;
};

static struct control_check *control_check_of(struct dom_element *element);
static int control_check_value(struct control_check *check, const struct wb_units *value, int listed);
static int control_url_mismatch(const struct wb_units *value, int *mismatch);
static int control_pattern_compile(struct control_check *check, const struct vm_string *attribute);
static int control_pattern_mismatch(const struct dom_element *element, const struct js_regexp_program *program, const struct wb_units *value, int *mismatch);
static int control_match_poll(void *context);
static void control_check_free(void *cache);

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
	int error;

	UNUSED_PARAMETER(context);

	/* The value the control holds. */
	wb_units_init(&value);
	error = dom_control_validation_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		*flags = 0U;
		return error;
	}
	error = bind_control_check_value(element, &value, flags);
	wb_units_release(&value);
	return error;
}

/*
 * Judges the same bits of a value the control might be given (a candidate of
 * its datalist).  Returns 0 or ENOMEM.
 */
int
bind_control_check_value(
	struct dom_element *element,
	const struct wb_units *value,
	unsigned *flags)
{
	struct control_check *check;
	struct vm_string *attribute;
	unsigned asked;
	int listed;
	int mismatch;
	int error;

	/* Nothing is judged of an empty value. */
	asked = *flags;
	*flags = 0U;
	if (value->length == 0)
		return 0;

	/* What the control keeps, of this value and of this pattern from here on. */
	check = control_check_of(element);
	if (check == NULL)
		return ENOMEM;
	listed = dom_control_value_listed(element);
	error = control_check_value(check, value, listed);
	attribute = NULL;
	if (error == 0 && (asked & DOM_VALIDITY_PATTERN_MISMATCH) != 0U)
		attribute = dom_attribute_ascii(element, "pattern");
	if (attribute != NULL)
		error = control_pattern_compile(check, attribute);
	if (error != 0)
		return error;

	/* A URL input's value must be a URL. */
	if ((asked & ~check->judged & DOM_VALIDITY_TYPE_MISMATCH) != 0U) {
		error = control_url_mismatch(value, &mismatch);
		if (error == 0) {
			check->judged |= DOM_VALIDITY_TYPE_MISMATCH;
			if (mismatch)
				check->found |= DOM_VALIDITY_TYPE_MISMATCH;
		}
	}

	/* Each value must match the pattern. */
	if (error == 0 && attribute != NULL && (check->judged & DOM_VALIDITY_PATTERN_MISMATCH) == 0U) {
		error = control_pattern_mismatch(element, check->program, value, &mismatch);
		if (error == 0) {
			check->judged |= DOM_VALIDITY_PATTERN_MISMATCH;
			if (mismatch)
				check->found |= DOM_VALIDITY_PATTERN_MISMATCH;
		}
	}
	if (error != 0)
		return error;

	/* Succeeded: the bits asked for that the control has. */
	*flags = asked & check->judged & check->found;
	return 0;
}

/* The storage a control keeps its checks in, made when it has none (NULL when memory ran out). */
static struct control_check *
control_check_of(
	struct dom_element *element)
{
	struct control_check *check;
	struct dom_control *control;

	control = dom_control_of(element);
	if (control == NULL)
		return NULL;
	if (control->check_cache != NULL)
		return control->check_cache;
	check = calloc(1, sizeof(*check));
	if (check == NULL)
		return NULL;
	wb_units_init(&check->source);
	wb_units_init(&check->value);
	control->check_cache = check;
	control->check_cache_free = control_check_free;
	return check;
}

/* Takes the value that is judged now: what was found of another one is forgotten.  Returns 0 or ENOMEM (nothing is kept then). */
static int
control_check_value(
	struct control_check *check,
	const struct wb_units *value,
	int listed)
{
	int same;
	int error;

	/* The one judged last. */
	same = check->judged != 0U && check->listed == listed && check->value.length == value->length &&
	    memcmp(check->value.data, value->data, value->length * sizeof(value->data[0])) == 0;
	if (same)
		return 0;

	/* Another one. */
	check->judged = 0U;
	check->found = 0U;
	check->listed = listed;
	wb_units_clear(&check->value);
	error = wb_units_append(&check->value, value->data, value->length);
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
 * Has a control's checks hold the program of a pattern attribute's text,
 * compiled to match a whole value with the v flag; one kept for another
 * text goes, with the answer it gave.  A text that is not a pattern leaves
 * no program.  Returns 0 or ENOMEM.
 */
static int
control_pattern_compile(
	struct control_check *check,
	const struct vm_string *attribute)
{
	static const char head[] = "^(?:";
	static const char tail[] = ")$";
	struct wb_units whole;
	const char *message;
	size_t index;
	uint16_t unit;
	int same;
	int error;

	/* The program kept is of this text. */
	same = check->compiled && check->source.length == attribute->length;
	for (index = 0; same && index < attribute->length; index++)
		same = check->source.data[index] == vm_string_at(attribute, index);
	if (same)
		return 0;

	/* The one of another text goes, and its answer. */
	if (check->program != NULL)
		js_regexp_free(check->program);
	check->program = NULL;
	check->compiled = 0;
	check->judged &= ~DOM_VALIDITY_PATTERN_MISMATCH;
	check->found &= ~DOM_VALIDITY_PATTERN_MISMATCH;

	/* The attribute's text. */
	error = 0;
	wb_units_clear(&check->source);
	for (index = 0; index < attribute->length && error == 0; index++) {
		unit = vm_string_at(attribute, index);
		error = wb_units_append(&check->source, &unit, 1);
	}

	/* The whole value must match, so the text is anchored. */
	wb_units_init(&whole);
	for (index = 0; head[index] != '\0' && error == 0; index++) {
		unit = (uint16_t)(unsigned char)head[index];
		error = wb_units_append(&whole, &unit, 1);
	}
	if (error == 0 && check->source.length != 0)
		error = wb_units_append(&whole, check->source.data, check->source.length);
	for (index = 0; tail[index] != '\0' && error == 0; index++) {
		unit = (uint16_t)(unsigned char)tail[index];
		error = wb_units_append(&whole, &unit, 1);
	}
	if (error != 0) {
		wb_units_release(&whole);
		return error;
	}

	/* A text that does not compile is kept too, so it is not compiled again. */
	error = js_regexp_compile(whole.data, whole.length, JS_REGEXP_UNICODE_SETS, &check->program, &message);
	wb_units_release(&whole);
	if (error != 0)
		check->program = NULL;
	if (error == ENOMEM)
		return error;
	check->compiled = 1;
	return 0;
}

/*
 * Tells in *mismatch whether a value (each address of an email list) does
 * not match a program (NULL: every value does).  A match that goes on for
 * too long mismatches nothing.  Returns 0 or ENOMEM.
 */
static int
control_pattern_mismatch(
	const struct dom_element *element,
	const struct js_regexp_program *program,
	const struct wb_units *value,
	int *mismatch)
{
	struct js_regexp_input input;
	size_t *captures;
	size_t at;
	size_t start;
	size_t length;
	uint32_t count;
	unsigned polls;
	int matched;
	int error;

	*mismatch = 0;
	if (program == NULL)
		return 0;
	count = js_regexp_capture_count(program);
	captures = malloc((size_t)count * 2U * sizeof(*captures));
	if (captures == NULL)
		return ENOMEM;

	/* Each value the control checks; the ones that take long share the steps one judgement has. */
	at = 0;
	polls = 0U;
	error = 0;
	while (!*mismatch && dom_control_value_item(element, value, &at, &start, &length)) {
		memset(&input, 0, sizeof(input));
		input.units = value->data + start;
		input.length = length;
		input.poll = control_match_poll;
		input.poll_context = &polls;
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

/* Counts the matcher's questions whether to go on (struct js_regexp_input), and ends the match with E2BIG at the last one it has. */
static int
control_match_poll(
	void *context)
{
	unsigned *polls;

	polls = context;
	(*polls)++;
	if (*polls >= CONTROL_POLLS_MAX)
		return E2BIG;
	return 0;
}

/* Releases what a control keeps of its checks. */
static void
control_check_free(
	void *cache)
{
	struct control_check *check;

	check = cache;
	wb_units_release(&check->source);
	wb_units_release(&check->value);
	if (check->program != NULL)
		js_regexp_free(check->program);
	free(check);
}
