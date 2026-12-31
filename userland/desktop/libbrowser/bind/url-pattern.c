/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script group "url-pattern"
 * (bind/surface-js/url-pattern.js), which holds URLPattern: the URL parser,
 * a regular expression made and matched by the engine alone (so that nothing
 * a page changes is run), and the few readings of a string and of a code
 * point a script cannot make without the built-in prototypes.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "js/regexp.h"
#include "js/unicode-props.h"
#include "vm/core.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int url_pattern_regexp(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int url_pattern_match(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int url_pattern_slice(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int url_pattern_code_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int url_pattern_name_code(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static size_t url_pattern_index(const vm_value *args, unsigned count, unsigned index, size_t limit);

/* The natives of the group's host; parse is the prelude's parseURL. */
const struct bind_group_native bind_url_pattern_natives[] = {
	{ "parse", 2, bind_prelude_parse_url },
	{ "regexp", 2, url_pattern_regexp },
	{ "match", 2, url_pattern_match },
	{ "slice", 3, url_pattern_slice },
	{ "codePoint", 2, url_pattern_code_point },
	{ "nameCode", 2, url_pattern_name_code },
	{ NULL, 0, NULL }
};

/*
 * regexp(source, ignoreCase): the source compiled with the v flag (and i when
 * ignoreCase is true); a SyntaxError when it is not a regular expression.
 */
static int
url_pattern_regexp(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *string;
	vm_value source;
	vm_value flags;
	const char *letters;
	size_t mark;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &source);
	vm_pin_local(realm->heap, &flags);
	source = js_argument(args, count, 0);

	/* The flags: v, or vi. */
	letters = "v";
	if (vm_to_boolean(js_argument(args, count, 1)))
		letters = "vi";
	string = vm_string_from_utf8(realm->heap, letters, strlen(letters));
	if (string == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	flags = vm_value_cell(string);

	/* The regular expression, which throws for a source that is none. */
	error = js_regexp_create(realm, source, flags, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the regular expression. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * match(regexp, text): the engine's own exec of a regular expression of
 * regexp() on a string: the result array, or null.
 */
static int
url_pattern_match(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value regexp;
	vm_value text;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_NULL;

	/* Only a regular expression and a string. */
	regexp = js_argument(args, count, 0);
	text = js_argument(args, count, 1);
	if (!js_regexp_is(regexp) || !vm_value_is_string(text)) {
		status = vm_throw_type_error(realm, "match: a regular expression and a string are needed.");
		return status;
	}

	/* The match, which runs nothing of the page's. */
	error = js_regexp_exec(realm, regexp, text, result);
	if (error != 0)
		return error;

	/* Succeeded: the result array or null. */
	return 0;
}

/* slice(text, from, to): the units of a string from from up to to (without it), both taken within the string. */
static int
url_pattern_slice(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	struct vm_string *source;
	struct vm_string *string;
	uint16_t *units;
	size_t length;
	size_t from;
	size_t to;
	size_t index;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The string and the range within it. */
	error = vm_to_string(realm, js_argument(args, count, 0), &source);
	if (error != 0)
		return error;
	text = vm_text_of_string(source);
	length = vm_text_length(text);
	from = url_pattern_index(args, count, 1, length);
	to = url_pattern_index(args, count, 2, length);
	if (to < from)
		to = from;

	/* A copy of the units, made into a string. */
	units = malloc((to - from + 1U) * sizeof(*units));
	if (units == NULL)
		return ENOMEM;
	for (index = from; index < to; index++)
		units[index - from] = vm_text_at(text, index);
	error = vm_units_string(realm, units, to - from, &string);
	free(units);
	if (error != 0)
		return error;

	/* Succeeded: the slice. */
	*result = vm_value_cell(string);
	return 0;
}

/* codePoint(text, at): the code point that begins at a unit of a string; a lone surrogate is U+FFFD, past the end is -1. */
static int
url_pattern_code_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	struct vm_string *source;
	uint32_t point;
	uint32_t low;
	size_t length;
	size_t at;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(-1);

	/* The string and the place in it. */
	error = vm_to_string(realm, js_argument(args, count, 0), &source);
	if (error != 0)
		return error;
	text = vm_text_of_string(source);
	length = vm_text_length(text);
	at = url_pattern_index(args, count, 1, length);
	if (at >= length)
		return 0;

	/* A pair of surrogates is one code point; one alone is not a character. */
	point = vm_text_at(text, at);
	if (point >= 0xD800U && point <= 0xDFFFU) {
		low = 0;
		if (at + 1U < length)
			low = vm_text_at(text, at + 1U);
		if (point <= 0xDBFFU && low >= 0xDC00U && low <= 0xDFFFU)
			point = 0x10000U + ((point - 0xD800U) << 10) + (low - 0xDC00U);
		else
			point = 0xFFFDU;
	}

	/* Succeeded: the code point. */
	*result = vm_value_int32((int32_t)point);
	return 0;
}

/*
 * nameCode(code, first): whether a code point may stand in a group's name (as
 * in a JavaScript identifier): $, _ and ID_Start first, and also ID_Continue,
 * U+200C and U+200D after.
 */
static int
url_pattern_name_code(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct js_property *property;
	uint32_t point;
	size_t value;
	int first;
	int has;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The code point and whether it starts the name. */
	value = url_pattern_index(args, count, 0, 0x10FFFFU);
	point = (uint32_t)value;
	first = vm_to_boolean(js_argument(args, count, 1));
	has = 0;

	/* ASCII by its ranges, the rest by the Unicode tables. */
	if (point < 0x80U) {
		if ((point >= 'a' && point <= 'z') || (point >= 'A' && point <= 'Z') || point == '$' || point == '_')
			has = 1;
		if (!first && point >= '0' && point <= '9')
			has = 1;
	} else if (first) {
		property = js_unicode_property(JS_PROPERTY_BINARY, "ID_Start");
		has = js_unicode_property_has(property, point);
	} else {
		property = js_unicode_property(JS_PROPERTY_BINARY, "ID_Continue");
		has = js_unicode_property_has(property, point);
		if (point == 0x200CU || point == 0x200DU)
			has = 1;
	}

	/* Succeeded: the answer. */
	*result = VM_VALUE_FALSE;
	if (has)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* An argument that is a number, as an index up to limit (a negative one or no number is 0). */
static size_t
url_pattern_index(
	const vm_value *args,
	unsigned count,
	unsigned index,
	size_t limit)
{
	vm_value value;
	double number;
	int is_number;

	/* A number only; the script passes no other. */
	value = js_argument(args, count, index);
	is_number = vm_value_is_number(value);
	if (!is_number)
		return 0;
	number = vm_value_as_number(value);
	if (!(number > 0.0))
		return 0;
	if (number >= (double)limit)
		return limit;

	/* Succeeded: the index. */
	return (size_t)number;
}
