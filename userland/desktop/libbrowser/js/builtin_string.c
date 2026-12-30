/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * String: the constructor, String.fromCharCode, fromCodePoint and raw, and
 * String.prototype's methods; match, replace, replaceAll, search, split and
 * matchAll call the method keyed by Symbol.match, replace, search, split or
 * matchAll of an object argument (a regular expression's, or a user's).
 * Without one, match, search and matchAll make a regular expression from the
 * argument and call its method, and replace, replaceAll and split work on
 * the argument as a string.  Strings are
 * worked on as UTF-16 code units; the case mappings come from the
 * generated Unicode tables (base/unicode.c), with the final sigma rule, and
 * normalize's four forms from base/unicode-normalize.c and localeCompare's
 * order from base/collate.c.
 */

#include "js/builtin.h"
#include "base/collate.h"
#include "base/unicode.h"
#include "base/unicode-normalize.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One built-in method: its name, its length and what it does.  The table
 * is constant for the life of the program.
 */
struct string_entry {
	const char *name;
	unsigned length;
	vm_native native;
};

/* The capital and small final sigma. */
#define STRING_SIGMA		0x03A3U
#define STRING_FINAL_SIGMA	0x03C2U
#define STRING_SMALL_SIGMA	0x03C3U

/* Which ends trim works on. */
#define STRING_TRIM_START	1
#define STRING_TRIM_END		2

static int string_delegate(struct vm_cover cover, struct vm_realm *realm, vm_value this_value, vm_value argument, int which, const vm_value *extra, unsigned extra_count, int *done, vm_value *result);
static int string_invoke(struct vm_realm *realm, vm_value regexp, int which, vm_value string, vm_value *result);
static int string_require_global(struct vm_realm *realm, vm_value regexp, const char *method);
static int string_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_from_char_code(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_from_code_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_raw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_char_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_char_code_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_code_point_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_concat(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_ends_with(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_includes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_index_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_is_well_formed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_last_index_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_locale_compare(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_normalize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_normal_form(struct vm_realm *realm, vm_value value, enum wb_normal_form *form);
static int string_normalized(struct vm_realm *realm, const vm_value *string, enum wb_normal_form form, vm_value *result);
static int string_pad_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_pad_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_repeat(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_slice(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_starts_with(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_substring(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_substr(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_to_lower_case(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_to_upper_case(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_to_well_formed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_trim(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_trim_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_trim_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_this(struct vm_realm *realm, vm_value this_value, const char *method, vm_value *string);
static int string_this_value(struct vm_realm *realm, vm_value this_value, vm_value *value);
static int string_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, vm_value *string);
static int string_find(const struct vm_text *haystack, const struct vm_text *needle, uint32_t from, int backwards, uint32_t *found);
static int string_matches_at(const struct vm_text *haystack, const struct vm_text *needle, uint32_t position);
static int string_substring_value(struct vm_realm *realm, vm_value string, uint32_t start, uint32_t end, vm_value *result);
static int string_units_value(struct vm_realm *realm, struct wb_units *units, vm_value *result);
static int string_case(struct vm_realm *realm, vm_value this_value, int upper, vm_value *result);
static int string_final_sigma(const struct vm_text *string, uint32_t index);
static uint32_t string_code_point(const struct vm_text *string, uint32_t index, uint32_t *size);
static uint32_t string_code_point_before(const struct vm_text *string, uint32_t index, uint32_t *size);
static int string_pad(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int at_start, vm_value *result);
static int string_trim_with(struct vm_realm *realm, vm_value this_value, int ends, vm_value *result);
static int string_match(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_match_all(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_replace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_replace_all(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_search(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_split(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int string_replace_text(struct vm_cover cover, struct vm_realm *realm, vm_value string, vm_value search_value, vm_value replace_value, int all, vm_value *result);
static int string_append_range(struct wb_units *units, const struct vm_text *string, uint32_t start, uint32_t end);
static int string_push(struct vm_realm *realm, vm_value array, vm_value value);
static int string_position(struct vm_realm *realm, vm_value value, uint32_t length, uint32_t fallback, uint32_t *position);

/*
 * The methods of String.prototype.
 */
static const struct string_entry string_methods[] = {
	{ "at", 1, string_at },
	{ "charAt", 1, string_char_at },
	{ "charCodeAt", 1, string_char_code_at },
	{ "codePointAt", 1, string_code_point_at },
	{ "concat", 1, string_concat },
	{ "endsWith", 1, string_ends_with },
	{ "includes", 1, string_includes },
	{ "indexOf", 1, string_index_of },
	{ "isWellFormed", 0, string_is_well_formed },
	{ "lastIndexOf", 1, string_last_index_of },
	{ "localeCompare", 1, string_locale_compare },
	{ "match", 1, string_match },
	{ "matchAll", 1, string_match_all },
	{ "normalize", 0, string_normalize },
	{ "padEnd", 1, string_pad_end },
	{ "padStart", 1, string_pad_start },
	{ "repeat", 1, string_repeat },
	{ "replace", 2, string_replace },
	{ "replaceAll", 2, string_replace_all },
	{ "search", 1, string_search },
	{ "slice", 2, string_slice },
	{ "split", 2, string_split },
	{ "startsWith", 1, string_starts_with },
	{ "substr", 2, string_substr },
	{ "substring", 2, string_substring },
	{ "toLocaleLowerCase", 0, string_to_lower_case },
	{ "toLocaleUpperCase", 0, string_to_upper_case },
	{ "toLowerCase", 0, string_to_lower_case },
	{ "toString", 0, string_to_string },
	{ "toUpperCase", 0, string_to_upper_case },
	{ "toWellFormed", 0, string_to_well_formed },
	{ "trim", 0, string_trim },
	{ "valueOf", 0, string_to_string },
	{ NULL, 0, NULL }
};

/*
 * Installs String.
 */
int
js_builtin_install_string(
	struct vm_realm *realm)
{
	const struct string_entry *entry;
	vm_value constructor;
	vm_value method;
	vm_value prototype;
	vm_value empty;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &empty);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &prototype);

	/* String.prototype: a String object of the empty string. */
	error = js_builtin_string(realm, "", &empty);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(prototype)->kind = VM_KIND_STRING;
	vm_object_of(prototype)->internal = empty;
	error = js_builtin_value(realm, vm_object_of(prototype), "length", vm_value_int32(0), 0);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_STRING_PROTOTYPE] = vm_object_of(prototype);

	/* The constructor and its functions. */
	error = js_builtin_constructor(realm, "String", 1, string_call, string_construct, vm_object_of(prototype), &made);
	if (error == 0)
		constructor = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(constructor), "fromCharCode", 1, string_from_char_code);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(constructor), "fromCodePoint", 1, string_from_code_point);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(constructor), "raw", 1, string_raw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The prototype's methods, and trimStart and trimEnd with their Annex B names (the same functions). */
	for (entry = string_methods; entry->name != NULL; entry++) {
		error = js_builtin_function(realm, entry->name, entry->length, entry->native, NULL, &made);
		if (error == 0)
			method = vm_value_cell(made);
		if (error == 0)
			error = js_builtin_value(realm, vm_object_of(prototype), entry->name, method, JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);

		/* charAt is one the interpreter finishes itself on a string and an index in it. */
		if (entry->native == string_char_at)
			realm->intrinsics[VM_INTRINSIC_STRING_CHAR_AT] = vm_object_of(method);
	}

	/* trimStart and trimLeft, trimEnd and trimRight. */
	error = js_builtin_function(realm, "trimStart", 0, string_trim_start, NULL, &made);
	if (error == 0)
		method = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "trimStart", method, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "trimLeft", method, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_function(realm, "trimEnd", 0, string_trim_end, NULL, &made);
	if (error == 0)
		method = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "trimEnd", method, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(prototype), "trimRight", method, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: String is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* String(value) called: the string ("" without a value; a symbol's description form). */
static int
string_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cell *cell;
	int is_cell;
	int status;

	UNUSED_PARAMETER(this_value);

	/* No value is the empty string. */
	if (count == 0) {
		status = js_builtin_string(realm, "", result);
		return status;
	}

	/* A symbol says what it is (String(symbol) is its descriptive string). */
	is_cell = vm_value_is_cell(args[0]);
	if (is_cell) {
		cell = vm_value_as_cell(args[0]);
		if (cell->type == &vm_symbol_type) {
			status = js_symbol_descriptive_string(realm, (struct vm_symbol *)cell, result);
			return status;
		}
	}

	/* The string. */
	status = vm_value_to_string(realm, args[0], result);
	if (status != 0)
		return status;

	/* Succeeded: the converted string. */
	return 0;
}

/* new String(value): a String object from new.target's prototype. */
static int
string_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *prototype;
	struct vm_object *wrapper;
	vm_value string;
	vm_value wrapped;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &wrapped);

	/* The string, and its wrapper. */
	vm_pin_local(realm->heap, &string);
	status = vm_native_run(realm, string_call, this_value, args, count, &string);
	if (status == 0)
		status = vm_to_object(realm, string, &wrapped);
	if (status != 0)
		return status;

	/* The wrapper's prototype from new.target. */
	status = vm_construct_prototype(realm, realm->new_target, realm->intrinsics[VM_INTRINSIC_STRING_PROTOTYPE], &prototype);
	if (status != 0)
		return status;
	wrapper = vm_object_of(wrapped);
	vm_object_put_prototype(realm->heap, wrapper, prototype);

	/* Succeeded: the object. */
	*result = wrapped;
	return 0;
}

/* String.fromCharCode(...codes): each as a uint16 code unit. */
static int
string_from_char_code(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	uint32_t code;
	uint16_t unit;
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Each code, modulo 2^16. */
	wb_units_init(&units);
	status = 0;
	for (index = 0; status == 0 && index < count; index++) {
		status = vm_to_uint32(realm, args[index], &code);
		unit = (uint16_t)code;
		if (status == 0)
			status = wb_units_append(&units, &unit, 1);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	return status;
}

/* String.fromCodePoint(...points): each a whole number from 0 to 0x10FFFF. */
static int
string_from_code_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	double number;
	double whole;
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Each code point, checked. */
	wb_units_init(&units);
	status = 0;
	for (index = 0; status == 0 && index < count; index++) {
		status = vm_to_number(realm, args[index], &number);
		if (status != 0)
			break;
		whole = trunc(number);
		if (number != whole || number < 0.0 || number > 1114111.0) {
			status = vm_throw_range_error(realm, "Invalid code point");
			break;
		}

		/* The code point's units. */
		status = wb_units_append_code_point(&units, (uint32_t)number);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	return status;
}

/* String.raw(template, ...substitutions): the raw strings with the substitutions between them. */
static int
string_raw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value cooked;
	vm_value raw;
	vm_value key;
	vm_value value;
	vm_value part;
	size_t part_length;
	uint32_t length;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &cooked);
	vm_pin_local(realm->heap, &part);
	vm_pin_local(realm->heap, &raw);
	vm_pin_local(realm->heap, &value);

	/* The template's raw strings, as an object with a length. */
	status = vm_to_object(realm, js_argument(args, count, 0), &cooked);
	if (status != 0)
		return status;
	key = vm_key_from_ascii(realm->heap, "raw");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, cooked, key, &value);
	if (status == 0)
		status = vm_to_object(realm, value, &raw);
	if (status == 0)
		status = js_builtin_length(realm, raw, &length);
	if (status != 0)
		return status;

	/* Each raw string, a substitution after all but the last. */
	wb_units_init(&units);
	for (index = 0; status == 0 && index < length; index++) {
		status = vm_get(realm, raw, vm_value_int32((int32_t)index), &value);
		if (status == 0)
			status = vm_value_to_string(realm, value, &part);
		if (status == 0) {
			part_length = vm_text_length(vm_text_of(part));
			status = vm_string_room(realm, units.length, part_length);
		}
		if (status == 0)
			status = vm_text_append_units(vm_text_of(part), &units);
		if (status == 0 && index + 1U < length && index + 1U < count) {
			status = vm_value_to_string(realm, args[index + 1U], &part);
			if (status == 0) {
				part_length = vm_text_length(vm_text_of(part));
				status = vm_string_room(realm, units.length, part_length);
			}
			if (status == 0)
				status = vm_text_append_units(vm_text_of(part), &units);
		}
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the assembled raw string. */
	return 0;
}

/* String.prototype.at(index). */
static int
string_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	size_t length;
	double relative;
	double index;
	int status;

	/* Keeps the string in a slot across the index conversion. */
	vm_pin_local(realm->heap, &string);

	/* The string and the index (from the end when negative). */
	status = string_this(realm, this_value, "at", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &relative);
	if (status != 0)
		return status;
	length = vm_text_length(vm_text_of(string));
	index = relative;
	if (relative < 0.0)
		index = (double)length + relative;

	/* Outside is undefined; inside the one unit. */
	*result = VM_VALUE_UNDEFINED;
	if (index < 0.0 || index >= (double)length)
		return 0;
	status = string_substring_value(realm, string, (uint32_t)index, (uint32_t)index + 1U, result);
	if (status != 0)
		return status;

	/* Succeeded: the single-unit string at the index. */
	return 0;
}

/*
 * String.prototype.charAt(position).  The interpreter finishes it itself on
 * a string and an int32 inside it (interpreter_intrinsic): a change here is
 * made there too.
 */
static int
string_char_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	size_t length;
	double position;
	int status;

	/* Keeps the string in a slot across the position conversion. */
	vm_pin_local(realm->heap, &string);

	/* The string and the position. */
	status = string_this(realm, this_value, "charAt", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* Outside is the empty string. */
	length = vm_text_length(vm_text_of(string));
	if (position < 0.0 || position >= (double)length) {
		status = js_builtin_string(realm, "", result);
		if (status != 0)
			return status;

		/* Succeeded: empty string for an out-of-range position. */
		return 0;
	}

	/* The one unit. */
	status = string_substring_value(realm, string, (uint32_t)position, (uint32_t)position + 1U, result);
	if (status != 0)
		return status;

	/* Succeeded: the single-unit string at the position. */
	return 0;
}

/* String.prototype.charCodeAt(position). */
static int
string_char_code_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	double position;
	int status;

	/* Keeps the string in a slot across the position conversion. */
	vm_pin_local(realm->heap, &string);

	/* The string and the position. */
	status = string_this(realm, this_value, "charCodeAt", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* Outside is NaN. */
	text = vm_text_of(string);
	*result = vm_value_double(NAN);
	if (position < 0.0 || position >= (double)vm_text_length(text))
		return 0;
	*result = vm_value_int32((int32_t)vm_text_at(text, (uint32_t)position));
	return 0;
}

/* String.prototype.codePointAt(position). */
static int
string_code_point_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	double position;
	uint32_t size;
	int status;

	/* Keeps the string in a slot across the position conversion. */
	vm_pin_local(realm->heap, &string);

	/* The string and the position. */
	status = string_this(realm, this_value, "codePointAt", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &position);
	if (status != 0)
		return status;

	/* Outside is undefined; inside the code point starting there. */
	text = vm_text_of(string);
	*result = VM_VALUE_UNDEFINED;
	if (position < 0.0 || position >= (double)vm_text_length(text))
		return 0;
	*result = vm_value_int32((int32_t)string_code_point(text, (uint32_t)position, &size));
	return 0;
}

/* String.prototype.concat(...strings). */
static int
string_concat(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value string;
	vm_value part;
	size_t part_length;
	unsigned index;
	int status;

	/* Keeps each converted string in a slot while checking length room. */
	vm_pin_local(realm->heap, &part);
	vm_pin_local(realm->heap, &string);

	/* The string, then each argument's. */
	status = string_this(realm, this_value, "concat", &string);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = vm_text_append_units(vm_text_of(string), &units);
	for (index = 0; status == 0 && index < count; index++) {
		status = vm_value_to_string(realm, args[index], &part);
		if (status == 0) {
			part_length = vm_text_length(vm_text_of(part));
			status = vm_string_room(realm, units.length, part_length);
		}
		if (status == 0)
			status = vm_text_append_units(vm_text_of(part), &units);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the concatenated string. */
	return 0;
}

/* String.prototype.endsWith(search, endPosition). */
static int
string_ends_with(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *string_text;
	const struct vm_text *search_text;
	vm_value string;
	vm_value search;
	uint32_t string_length;
	uint32_t search_length;
	uint32_t end;
	int matches;
	int regexp;
	int status;

	/* Keeps both strings in slots across the RegExp check and position conversion. */
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);

	/* The string, the search (never a RegExp) and the end. */
	status = string_this(realm, this_value, "endsWith", &string);
	if (status != 0)
		return status;
	status = js_regexp_is_regexp(realm, js_argument(args, count, 0), &regexp);
	if (status != 0)
		return status;
	if (regexp) {
		status = vm_throw_type_error(realm, "String.prototype.endsWith searches for text, and cannot be given a regular expression");
		return status;
	}

	/* The search as a string, and the end. */
	status = string_argument(realm, args, count, 0, &search);
	if (status == 0) {
		string_length = (uint32_t)vm_text_length(vm_text_of(string));
		status = string_position(realm, js_argument(args, count, 1), string_length, string_length, &end);
	}
	if (status != 0)
		return status;

	/* The search must fit before the end and match there. */
	string_text = vm_text_of(string);
	search_text = vm_text_of(search);
	search_length = (uint32_t)vm_text_length(search_text);
	*result = VM_VALUE_FALSE;
	if (search_length > end)
		return 0;
	matches = string_matches_at(string_text, search_text, end - search_length);
	*result = vm_value_boolean(matches);
	return 0;
}

/* String.prototype.includes(search, position). */
static int
string_includes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value search;
	uint32_t string_length;
	uint32_t position;
	uint32_t found;
	int present;
	int regexp;
	int status;

	/* Keeps both strings in slots across the RegExp check and position conversion. */
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);

	/* The string, the search (never a RegExp) and the start. */
	status = string_this(realm, this_value, "includes", &string);
	if (status != 0)
		return status;
	status = js_regexp_is_regexp(realm, js_argument(args, count, 0), &regexp);
	if (status != 0)
		return status;
	if (regexp) {
		status = vm_throw_type_error(realm, "String.prototype.includes searches for text, and cannot be given a regular expression");
		return status;
	}

	/* The search as a string, and the start. */
	status = string_argument(realm, args, count, 0, &search);
	if (status == 0) {
		string_length = (uint32_t)vm_text_length(vm_text_of(string));
		status = string_position(realm, js_argument(args, count, 1), string_length, 0, &position);
	}
	if (status != 0)
		return status;

	/* Whether it is found from there. */
	present = string_find(vm_text_of(string), vm_text_of(search), position, 0, &found);
	*result = vm_value_boolean(present);
	return 0;
}

/* String.prototype.indexOf(search, position). */
static int
string_index_of(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value search;
	uint32_t string_length;
	uint32_t position;
	uint32_t found;
	int present;
	int status;

	/* Keeps both strings in slots across the search and position conversions. */
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);

	/* The string, the search and the start. */
	status = string_this(realm, this_value, "indexOf", &string);
	if (status == 0)
		status = string_argument(realm, args, count, 0, &search);
	if (status == 0) {
		string_length = (uint32_t)vm_text_length(vm_text_of(string));
		status = string_position(realm, js_argument(args, count, 1), string_length, 0, &position);
	}
	if (status != 0)
		return status;

	/* The first place from there, or -1. */
	present = string_find(vm_text_of(string), vm_text_of(search), position, 0, &found);
	*result = vm_value_int32(-1);
	if (present)
		*result = vm_value_int32((int32_t)found);
	return 0;
}

/* String.prototype.isWellFormed(): no lone surrogate. */
static int
string_is_well_formed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	uint32_t length;
	uint32_t index;
	uint32_t size;
	uint32_t point;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps the string in a slot for string_this. */
	vm_pin_local(realm->heap, &string);

	/* The string. */
	status = string_this(realm, this_value, "isWellFormed", &string);
	if (status != 0)
		return status;

	/* Each code point; a lone surrogate is a code point of its own in the surrogate range. */
	text = vm_text_of(string);
	length = (uint32_t)vm_text_length(text);
	*result = VM_VALUE_TRUE;
	for (index = 0; index < length; index += size) {
		point = string_code_point(text, index, &size);
		if (point >= 0xD800U && point <= 0xDFFFU) {
			*result = VM_VALUE_FALSE;
			return 0;
		}
	}

	/* Every code point is whole. */
	return 0;
}

/* String.prototype.lastIndexOf(search, position). */
static int
string_last_index_of(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *string_text;
	vm_value string;
	vm_value search;
	double number;
	uint32_t string_length;
	uint32_t position;
	uint32_t found;
	int present;
	int status;

	/* Keeps both strings in slots across the search and position conversions. */
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);

	/* The string, the search and the start (the end for NaN or undefined). */
	status = string_this(realm, this_value, "lastIndexOf", &string);
	if (status == 0)
		status = string_argument(realm, args, count, 0, &search);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &number);
	if (status != 0)
		return status;
	string_text = vm_text_of(string);
	string_length = (uint32_t)vm_text_length(string_text);
	position = string_length;
	if (number == number) {
		number = trunc(number);
		if (number < 0.0)
			number = 0.0;
		if (number < (double)string_length)
			position = (uint32_t)number;
	}

	/* The last place at or before it, or -1. */
	present = string_find(string_text, vm_text_of(search), position, 1, &found);
	*result = vm_value_int32(-1);
	if (present)
		*result = vm_value_int32((int32_t)found);
	return 0;
}

/*
 * String.prototype.localeCompare(that): in the common order of the
 * collation (base/collate.h).  A page's locales and options are given by the
 * method the prelude puts in its place.
 */
static int
string_locale_compare(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_collate_options options;
	struct wb_units left;
	struct wb_units right;
	vm_value string;
	vm_value that;
	size_t mark;
	int order;
	int status;

	/* Keeps both strings in slots across the argument conversion. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);
	vm_pin_local(realm->heap, &that);

	/* Both strings. */
	status = string_this(realm, this_value, "localeCompare", &string);
	if (status == 0)
		status = string_argument(realm, args, count, 0, &that);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Their units, copied out of the heap. */
	wb_units_init(&left);
	wb_units_init(&right);
	status = vm_text_append_units(vm_text_of(string), &left);
	if (status == 0)
		status = vm_text_append_units(vm_text_of(that), &right);

	/* Their order, every difference counting, with no language of its own. */
	options.strength = WB_COLLATE_VARIANT;
	options.case_first = WB_COLLATE_CASE_NONE;
	options.language = WB_COLLATE_ROOT;
	options.numeric = 0;
	options.ignore_punctuation = 0;
	order = 0;
	if (status == 0)
		status = wb_collate(left.data, left.length, right.data, right.length, &options, &order);
	wb_units_release(&left);
	wb_units_release(&right);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: -1, 0 or 1. */
	*result = vm_value_int32(order);
	return vm_pin_return(realm->heap, mark, 0);
}

/* String.prototype.normalize(form): the string in the form NFC (the default), NFD, NFKC or NFKD. */
static int
string_normalize(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value form_value;
	enum wb_normal_form form;
	size_t mark;
	int status;

	/* Keeps the string in a slot while the form is converted and the result made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);

	/* The string. */
	status = string_this(realm, this_value, "normalize", &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The form (NFC when there is none). */
	form = WB_NFC;
	form_value = js_argument(args, count, 0);
	if (form_value != VM_VALUE_UNDEFINED) {
		status = string_normal_form(realm, form_value, &form);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The string in that form. */
	status = string_normalized(realm, &string, form, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the normalized string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts the argument of normalize to the name of a form; another name is a RangeError. */
static int
string_normal_form(
	struct vm_realm *realm,
	vm_value value,
	enum wb_normal_form *form)
{
	const struct vm_text *text;
	vm_value name;
	size_t mark;
	int matches;
	int status;

	/* Keeps the name in a slot for vm_value_to_string. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &name);

	/* The name as a string. */
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* One of the four, exactly. */
	text = vm_text_of(name);
	matches = vm_text_equal_ascii(text, "NFC");
	if (matches) {
		*form = WB_NFC;
		return vm_pin_return(realm->heap, mark, 0);
	}
	matches = vm_text_equal_ascii(text, "NFD");
	if (matches) {
		*form = WB_NFD;
		return vm_pin_return(realm->heap, mark, 0);
	}
	matches = vm_text_equal_ascii(text, "NFKC");
	if (matches) {
		*form = WB_NFKC;
		return vm_pin_return(realm->heap, mark, 0);
	}
	matches = vm_text_equal_ascii(text, "NFKD");
	if (matches) {
		*form = WB_NFKD;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Any other form is refused. */
	status = vm_throw_range_error(realm, "normalize() knows the forms NFC, NFD, NFKC and NFKD, and was given another");
	return vm_pin_return(realm->heap, mark, status);
}

/* Gives a string in a form: the string itself when it is in the form already. */
static int
string_normalized(
	struct vm_realm *realm,
	const vm_value *string,
	enum wb_normal_form form,
	vm_value *result)
{
	const struct vm_text *text;
	const unsigned char *bytes;
	struct wb_units units;
	struct wb_units normal;
	size_t length;
	size_t index;
	uint16_t unit;
	int quick;
	int status;

	/* Latin-1 text is checked a byte at a time, without copying it. */
	text = vm_text_of(*string);
	length = vm_text_length(text);
	if (!vm_text_wide(text)) {
		bytes = vm_text_latin1(text);
		for (index = 0; index < length; index++) {
			unit = bytes[index];
			quick = wb_normal_quick(&unit, 1, form);
			if (!quick)
				break;
		}

		/* Every character is already in the form. */
		if (index == length) {
			*result = *string;
			return 0;
		}
	} else {
		quick = wb_normal_quick(vm_text_units(text), length, form);
		if (quick) {
			*result = *string;
			return 0;
		}
	}

	/* A copy of the units, which stays where it is while the string may move. */
	wb_units_init(&units);
	wb_units_init(&normal);
	status = vm_text_append_units(text, &units);

	/* The form. */
	if (status == 0)
		status = wb_normalize(units.data, units.length, form, &normal);

	/* The string itself when nothing changed, otherwise a new one. */
	if (status == 0) {
		if (normal.length == units.length &&
		    memcmp(normal.data, units.data, units.length * sizeof(units.data[0])) == 0) {
			*result = *string;
		} else {
			status = string_units_value(realm, &normal, result);
		}
	}

	/* The copies are done with. */
	wb_units_release(&units);
	wb_units_release(&normal);
	if (status != 0)
		return status;

	/* Succeeded: the string in the form. */
	return 0;
}

/* String.prototype.padEnd(maxLength, fillString). */
static int
string_pad_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* At the end. */
	status = string_pad(realm, this_value, args, count, 0, result);
	return status;
}

/* String.prototype.padStart(maxLength, fillString). */
static int
string_pad_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* At the start. */
	status = string_pad(realm, this_value, args, count, 1, result);
	return status;
}

/* String.prototype.repeat(count). */
static int
string_repeat(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	vm_value string;
	size_t length;
	double times;
	double index;
	int status;

	/* Keeps the string in a slot across the count conversion. */
	vm_pin_local(realm->heap, &string);

	/* The string and the count (0 and up, finite). */
	status = string_this(realm, this_value, "repeat", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &times);
	if (status != 0)
		return status;
	if (times < 0.0 || times == INFINITY) {
		status = vm_throw_range_error(realm, "Invalid count value");
		return status;
	}

	/* Nothing to repeat. */
	length = vm_text_length(vm_text_of(string));
	if (length == 0 || times == 0.0) {
		status = js_builtin_string(realm, "", result);
		if (status != 0)
			return status;

		/* Succeeded: empty string. */
		return 0;
	}

	/* Too long a result. */
	if (times * (double)length > (double)VM_STRING_LENGTH_MAX) {
		status = vm_throw_range_error(realm, "Invalid string length");
		return status;
	}

	/* The copies; a long run looks now and then whether its task was asked to end. */
	wb_units_init(&units);
	status = 0;
	for (index = 0.0; status == 0 && index < times; index += 1.0) {
		status = vm_text_append_units(vm_text_of(string), &units);
		if (status == 0)
			status = vm_heap_count_step(realm->heap);
	}

	/* The string of the copies. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the repeated string. */
	return 0;
}

/* String.prototype.slice(start, end). */
static int
string_slice(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value end_value;
	size_t length;
	double start;
	double end;
	int status;

	/* Keeps the string in a slot across the bound conversions. */
	vm_pin_local(realm->heap, &string);

	/* The string and the range (negative from the end). */
	status = string_this(realm, this_value, "slice", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &start);
	if (status != 0)
		return status;
	length = vm_text_length(vm_text_of(string));
	end = (double)length;
	end_value = js_argument(args, count, 1);
	if (end_value != VM_VALUE_UNDEFINED) {
		status = js_builtin_integer(realm, end_value, &end);
		if (status != 0)
			return status;
	}

	/* The range, clamped and ordered. */
	if (start < 0.0)
		start = fmax(0.0, (double)length + start);
	if (end < 0.0)
		end = fmax(0.0, (double)length + end);
	start = fmin(start, (double)length);
	end = fmin(end, (double)length);
	if (end < start)
		end = start;

	/* The part. */
	status = string_substring_value(realm, string, (uint32_t)start, (uint32_t)end, result);
	if (status != 0)
		return status;

	/* Succeeded: the sliced substring. */
	return 0;
}

/* String.prototype.startsWith(search, position). */
static int
string_starts_with(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *string_text;
	const struct vm_text *search_text;
	vm_value string;
	vm_value search;
	uint32_t string_length;
	uint32_t search_length;
	uint32_t position;
	int matches;
	int regexp;
	int status;

	/* Keeps both strings in slots across the RegExp check and position conversion. */
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);

	/* The string, the search (never a RegExp) and the start. */
	status = string_this(realm, this_value, "startsWith", &string);
	if (status != 0)
		return status;
	status = js_regexp_is_regexp(realm, js_argument(args, count, 0), &regexp);
	if (status != 0)
		return status;
	if (regexp) {
		status = vm_throw_type_error(realm, "String.prototype.startsWith searches for text, and cannot be given a regular expression");
		return status;
	}

	/* The search as a string, and the start. */
	status = string_argument(realm, args, count, 0, &search);
	if (status == 0) {
		string_length = (uint32_t)vm_text_length(vm_text_of(string));
		status = string_position(realm, js_argument(args, count, 1), string_length, 0, &position);
	}
	if (status != 0)
		return status;

	/* The search must fit after the start and match there. */
	string_text = vm_text_of(string);
	search_text = vm_text_of(search);
	search_length = (uint32_t)vm_text_length(search_text);
	*result = VM_VALUE_FALSE;
	if ((uint64_t)position + search_length > string_length)
		return 0;
	matches = string_matches_at(string_text, search_text, position);
	*result = vm_value_boolean(matches);
	return 0;
}

/* String.prototype.substring(start, end): the two clamped and ordered. */
static int
string_substring(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	uint32_t length;
	uint32_t start;
	uint32_t end;
	uint32_t swap;
	int status;

	/* Keeps the string in a slot across the bound conversions. */
	vm_pin_local(realm->heap, &string);

	/* The string and the two positions. */
	status = string_this(realm, this_value, "substring", &string);
	if (status != 0)
		return status;
	length = (uint32_t)vm_text_length(vm_text_of(string));
	status = string_position(realm, js_argument(args, count, 0), length, 0, &start);
	if (status == 0)
		status = string_position(realm, js_argument(args, count, 1), length, length, &end);
	if (status != 0)
		return status;
	if (start > end) {
		swap = start;
		start = end;
		end = swap;
	}

	/* The part. */
	status = string_substring_value(realm, string, start, end, result);
	if (status != 0)
		return status;

	/* Succeeded: the substring. */
	return 0;
}

/* String.prototype.substr(start, length) (Annex B). */
static int
string_substr(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value length_value;
	size_t string_length;
	double start;
	double length;
	double end;
	int status;

	/* Keeps the string in a slot across the start and length conversions. */
	vm_pin_local(realm->heap, &string);

	/* The string, the start (negative from the end) and the length. */
	status = string_this(realm, this_value, "substr", &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &start);
	if (status != 0)
		return status;
	string_length = vm_text_length(vm_text_of(string));
	if (start < 0.0)
		start = fmax(0.0, (double)string_length + start);
	start = fmin(start, (double)string_length);
	length = (double)string_length;
	length_value = js_argument(args, count, 1);
	if (length_value != VM_VALUE_UNDEFINED) {
		status = js_builtin_integer(realm, length_value, &length);
		if (status != 0)
			return status;
	}

	/* The end. */
	end = fmin(start + fmax(length, 0.0), (double)string_length);

	/* The part. */
	status = string_substring_value(realm, string, (uint32_t)start, (uint32_t)end, result);
	if (status != 0)
		return status;

	/* Succeeded: the substring. */
	return 0;
}

/* String.prototype.toLowerCase(). */
static int
string_to_lower_case(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The lower-case mapping. */
	status = string_case(realm, this_value, 0, result);
	return status;
}

/* String.prototype.toUpperCase(). */
static int
string_to_upper_case(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The upper-case mapping. */
	status = string_case(realm, this_value, 1, result);
	return status;
}

/* String.prototype.toString() and valueOf(): the string of this (a string or a String object). */
static int
string_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* thisStringValue. */
	status = string_this_value(realm, this_value, result);
	return status;
}

/* String.prototype.toWellFormed(): lone surrogates replaced by U+FFFD. */
static int
string_to_well_formed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units units;
	const struct vm_text *text;
	vm_value string;
	uint32_t length;
	uint32_t index;
	uint32_t size;
	uint32_t point;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps the string in a slot for string_this. */
	vm_pin_local(realm->heap, &string);

	/* The string. */
	status = string_this(realm, this_value, "toWellFormed", &string);
	if (status != 0)
		return status;

	/* Each code point, a lone surrogate replaced. */
	text = vm_text_of(string);
	length = (uint32_t)vm_text_length(text);
	wb_units_init(&units);
	for (index = 0; status == 0 && index < length; index += size) {
		point = string_code_point(text, index, &size);
		if (point >= 0xD800U && point <= 0xDFFFU)
			point = 0xFFFDU;
		status = wb_units_append_code_point(&units, point);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the well-formed string. */
	return 0;
}

/* String.prototype.trim(). */
static int
string_trim(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Both ends. */
	status = string_trim_with(realm, this_value, STRING_TRIM_START | STRING_TRIM_END, result);
	return status;
}

/* String.prototype.trimStart(). */
static int
string_trim_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The start. */
	status = string_trim_with(realm, this_value, STRING_TRIM_START, result);
	return status;
}

/* String.prototype.trimEnd(). */
static int
string_trim_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The end. */
	status = string_trim_with(realm, this_value, STRING_TRIM_END, result);
	return status;
}

/* Finds the string of this: undefined and null are refused, anything else converted. */
static int
string_this(
	struct vm_realm *realm,
	vm_value this_value,
	const char *method,
	vm_value *string)
{
	char message[120];
	int status;

	/* RequireObjectCoercible. */
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL) {
		snprintf(message, sizeof(message), "String.prototype.%s called on null or undefined", method);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* ToString. */
	status = vm_value_to_string(realm, this_value, string);
	if (status != 0)
		return status;

	/* Succeeded: the receiver string. */
	return 0;
}

/* Finds the string value of this for toString and valueOf: a string or a String object's. */
static int
string_this_value(
	struct vm_realm *realm,
	vm_value this_value,
	vm_value *value)
{
	struct vm_object *object;
	int is_string;
	int is_object;
	int status;

	/* A string. */
	is_string = vm_value_is_string(this_value);
	if (is_string) {
		*value = this_value;
		return 0;
	}

	/* A String object's value. */
	is_object = vm_value_is_object(this_value);
	if (is_object) {
		object = vm_object_of(this_value);
		if (object->kind == VM_KIND_STRING) {
			*value = object->internal;
			return 0;
		}
	}

	/* Anything else. */
	status = vm_throw_type_error(realm, "String.prototype.toString works only on a string, and 'this' is not one");
	return status;
}

/* Converts an argument to a string (undefined is "undefined"). */
static int
string_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	vm_value *string)
{
	int status;

	/* ToString of the argument. */
	status = vm_value_to_string(realm, js_argument(args, count, index), string);
	if (status != 0)
		return status;

	/* Succeeded: the converted argument string. */
	return 0;
}

/* Finds a string in another from a position (forwards, or backwards from it); reports whether and where. */
static int
string_find(
	const struct vm_text *haystack,
	const struct vm_text *needle,
	uint32_t from,
	int backwards,
	uint32_t *found)
{
	uint32_t haystack_length;
	uint32_t needle_length;
	uint32_t position;
	int matches;

	/* A needle longer than the haystack is nowhere. */
	haystack_length = (uint32_t)vm_text_length(haystack);
	needle_length = (uint32_t)vm_text_length(needle);
	if (needle_length > haystack_length)
		return 0;

	/* Backwards from the start position (or the last place it fits). */
	if (backwards) {
		position = haystack_length - needle_length;
		if (from < position)
			position = from;
		for (;;) {
			matches = string_matches_at(haystack, needle, position);
			if (matches) {
				*found = position;
				return 1;
			}

			/* The start reached. */
			if (position == 0)
				return 0;
			position--;
		}
	}

	/* Forwards. */
	for (position = from; position + needle_length <= haystack_length; position++) {
		matches = string_matches_at(haystack, needle, position);
		if (matches) {
			*found = position;
			return 1;
		}
	}

	/* Not found. */
	return 0;
}

/* Tells whether a string's units at a position are another string's. */
static int
string_matches_at(
	const struct vm_text *haystack,
	const struct vm_text *needle,
	uint32_t position)
{
	uint32_t needle_length;
	uint32_t index;
	uint16_t unit;
	uint16_t other;

	/* Each unit. */
	needle_length = (uint32_t)vm_text_length(needle);
	for (index = 0; index < needle_length; index++) {
		unit = vm_text_at(haystack, position + index);
		other = vm_text_at(needle, index);
		if (unit != other)
			return 0;
	}

	/* All match. */
	return 1;
}

/* Makes a string of a range of another's units. */
static int
string_substring_value(
	struct vm_realm *realm,
	vm_value string,
	uint32_t start,
	uint32_t end,
	vm_value *result)
{
	const struct vm_text *text;
	struct wb_units units;
	uint32_t index;
	uint16_t unit;
	int status;

	/* One unit is the heap's cached string (nothing to allocate for a unit below 256). */
	text = vm_text_of(string);
	if (end == start + 1U) {
		unit = vm_text_at(text, start);
		status = vm_string_new_unit(realm->heap, unit, result);
		if (status != 0)
			return status;

		/* Succeeded: the single-unit string. */
		return 0;
	}

	/* The units of the range. */
	wb_units_init(&units);
	status = 0;
	for (index = start; status == 0 && index < end; index++) {
		unit = vm_text_at(text, index);
		status = wb_units_append(&units, &unit, 1);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the substring. */
	return 0;
}

/* Makes a string value of a list of units. */
static int
string_units_value(
	struct vm_realm *realm,
	struct wb_units *units,
	vm_value *result)
{
	int status;

	/* The string (an empty list is the empty string). */
	status = vm_value_from_units(realm, units->data, units->length, result);
	if (status != 0)
		return status;

	/* Succeeded: the string value. */
	return 0;
}

/* Maps this's string to upper or lower case (the full mappings, and the final sigma when lowering). */
static int
string_case(
	struct vm_realm *realm,
	vm_value this_value,
	int upper,
	vm_value *result)
{
	struct wb_units units;
	const struct vm_text *text;
	vm_value string;
	uint32_t mapped[WB_CASE_MAX];
	const char *method;
	uint32_t length;
	uint32_t index;
	uint32_t size;
	uint32_t point;
	unsigned mapped_count;
	unsigned item;
	int final;
	size_t mark;
	int status;

	/* Keeps the string in a slot for string_this. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);

	/* The string. */
	method = "toLowerCase";
	if (upper)
		method = "toUpperCase";
	status = string_this(realm, this_value, method, &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each code point mapped. */
	text = vm_text_of(string);
	length = (uint32_t)vm_text_length(text);
	wb_units_init(&units);
	for (index = 0; status == 0 && index < length; index += size) {
		point = string_code_point(text, index, &size);
		if (!upper && point == STRING_SIGMA) {
			final = string_final_sigma(text, index);
			point = STRING_SMALL_SIGMA;
			if (final)
				point = STRING_FINAL_SIGMA;
			status = wb_units_append_code_point(&units, point);
			continue;
		}

		/* Any other code point by its mapping. */
		mapped_count = wb_case_map(point, upper, mapped);
		for (item = 0; status == 0 && item < mapped_count; item++)
			status = wb_units_append_code_point(&units, mapped[item]);
	}

	/* The string. */
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the case-mapped string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a capital sigma is final: a cased letter before it and none after (case-ignorable ones skipped). */
static int
string_final_sigma(
	const struct vm_text *string,
	uint32_t index)
{
	uint32_t length;
	uint32_t position;
	uint32_t size;
	uint32_t point;
	int before;
	int after;
	int ignorable;

	/* Before: skipping the case-ignorable, a cased letter. */
	before = 0;
	position = index;
	while (position > 0) {
		point = string_code_point_before(string, position, &size);
		position -= size;
		ignorable = wb_case_is_ignorable(point);
		if (ignorable)
			continue;
		before = wb_case_is_cased(point);
		break;
	}

	/* Only after a cased letter. */
	if (!before)
		return 0;

	/* After: skipping the case-ignorable, no cased letter. */
	length = (uint32_t)vm_text_length(string);
	after = 0;
	for (position = index + 1U; position < length; position += size) {
		point = string_code_point(string, position, &size);
		ignorable = wb_case_is_ignorable(point);
		if (ignorable)
			continue;
		after = wb_case_is_cased(point);
		break;
	}

	/* Final when nothing cased follows. */
	return !after;
}

/* Reads the code point at an index (a lone surrogate is itself); reports its size in units. */
static uint32_t
string_code_point(
	const struct vm_text *string,
	uint32_t index,
	uint32_t *size)
{
	uint16_t first;
	uint16_t second;

	/* One unit, unless a high surrogate is followed by a low one. */
	*size = 1;
	first = vm_text_at(string, index);
	if (first < 0xD800U || first > 0xDBFFU || index + 1U >= vm_text_length(string))
		return first;
	second = vm_text_at(string, index + 1U);
	if (second < 0xDC00U || second > 0xDFFFU)
		return first;

	/* The pair. */
	*size = 2;
	return 0x10000U + (((uint32_t)first - 0xD800U) << 10) + ((uint32_t)second - 0xDC00U);
}

/* Reads the code point that ends before an index; reports its size in units. */
static uint32_t
string_code_point_before(
	const struct vm_text *string,
	uint32_t index,
	uint32_t *size)
{
	uint16_t low;
	uint16_t high;

	/* One unit, unless a low surrogate follows a high one. */
	*size = 1;
	low = vm_text_at(string, index - 1U);
	if (low < 0xDC00U || low > 0xDFFFU || index < 2U)
		return low;
	high = vm_text_at(string, index - 2U);
	if (high < 0xD800U || high > 0xDBFFU)
		return low;

	/* The pair. */
	*size = 2;
	return 0x10000U + (((uint32_t)high - 0xD800U) << 10) + ((uint32_t)low - 0xDC00U);
}

/* Pads this's string at the start or the end to a length with a fill string (a space by default). */
static int
string_pad(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int at_start,
	vm_value *result)
{
	struct wb_units units;
	const struct vm_text *string_text;
	const struct vm_text *filler_text;
	vm_value string;
	vm_value filler;
	vm_value filler_value;
	const char *method;
	double length;
	uint32_t string_length;
	uint32_t filler_length;
	uint32_t fill_length;
	uint32_t index;
	uint16_t unit;
	size_t mark;
	int status;

	/* Keeps both strings in slots across the length and filler conversions. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &filler);
	vm_pin_local(realm->heap, &string);

	/* The string, the length and the filler. */
	method = "padEnd";
	if (at_start)
		method = "padStart";
	status = string_this(realm, this_value, method, &string);
	if (status == 0)
		status = js_builtin_integer(realm, js_argument(args, count, 0), &length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	string_length = (uint32_t)vm_text_length(vm_text_of(string));
	if (length <= (double)string_length) {
		*result = string;
		return vm_pin_return(realm->heap, mark, 0);
	}
	filler_value = js_argument(args, count, 1);
	if (filler_value == VM_VALUE_UNDEFINED) {
		status = vm_string_new_utf8(realm->heap, " ", 1, &filler);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	} else {
		status = vm_value_to_string(realm, filler_value, &filler);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* An empty filler adds nothing. */
	filler_length = (uint32_t)vm_text_length(vm_text_of(filler));
	if (filler_length == 0) {
		*result = string;
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (length > (double)VM_STRING_LENGTH_MAX) {
		status = vm_throw_range_error(realm, "Invalid string length");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The fill, repeated and cut, on the side asked. */
	string_text = vm_text_of(string);
	filler_text = vm_text_of(filler);
	fill_length = (uint32_t)length - string_length;
	wb_units_init(&units);
	status = 0;
	if (!at_start)
		status = vm_text_append_units(string_text, &units);
	for (index = 0; status == 0 && index < fill_length; index++) {
		unit = vm_text_at(filler_text, index % filler_length);
		status = wb_units_append(&units, &unit, 1);
	}

	/* The string after the fill at the start. */
	if (status == 0 && at_start)
		status = vm_text_append_units(string_text, &units);
	if (status == 0)
		status = string_units_value(realm, &units, result);
	wb_units_release(&units);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the padded string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Trims white space and line terminators from this's string at the ends asked. */
static int
string_trim_with(
	struct vm_realm *realm,
	vm_value this_value,
	int ends,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	uint32_t start;
	uint32_t end;
	int blank;
	size_t mark;
	int status;

	/* Keeps the string in a slot for string_this. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);

	/* The string. */
	status = string_this(realm, this_value, "trim", &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The blanks at each end asked. */
	text = vm_text_of(string);
	start = 0;
	end = (uint32_t)vm_text_length(text);
	while ((ends & STRING_TRIM_START) != 0 && start < end) {
		blank = vm_is_space(vm_text_at(text, start));
		if (!blank)
			break;
		start++;
	}
	while ((ends & STRING_TRIM_END) != 0 && end > start) {
		blank = vm_is_space(vm_text_at(text, end - 1U));
		if (!blank)
			break;
		end--;
	}

	/* The part. */
	status = string_substring_value(realm, string, start, end, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the trimmed string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* String.prototype.match(regexp): a regular expression's (or one made from the argument's) matches. */
static int
string_match(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value regexp;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &regexp);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* An object's Symbol.match does the work. */
	status = string_delegate(VM_COVER_NONE, realm, this_value, js_argument(args, count, 0), VM_SYMBOL_MATCH, NULL, 0, &done, result);
	if (status != 0 || done)
		return status;

	/* The string, and a regular expression made from the argument. */
	status = string_this(realm, this_value, "match", &string);
	if (status != 0)
		return status;
	status = js_regexp_create(realm, js_argument(args, count, 0), VM_VALUE_UNDEFINED, &regexp);
	if (status != 0)
		return status;

	/* The matches. */
	status = string_invoke(realm, regexp, VM_SYMBOL_MATCH, string, result);
	if (status != 0)
		return status;

	/* Succeeded: the result. */
	return 0;
}

/* String.prototype.matchAll(regexp): an iterator of every match of a regular expression (one made from the argument) with g. */
static int
string_match_all(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value global_flag;
	vm_value regexp;
	vm_value method;
	vm_value argument;
	int is_regexp;
	int is_object;
	int status;

	/* this must not be undefined or null. */
	*result = VM_VALUE_UNDEFINED;
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "String.prototype.matchAll called on null or undefined");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &global_flag);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &regexp);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* An object argument: a regular expression must have g, and its @@matchAll makes the iterator. */
	regexp = js_argument(args, count, 0);
	is_object = vm_value_is_object(regexp);
	if (is_object) {
		status = js_regexp_is_regexp(realm, regexp, &is_regexp);
		if (status != 0)
			return status;
		if (is_regexp) {
			status = string_require_global(realm, regexp, "matchAll");
			if (status != 0)
				return status;
		}

		/* The method called with this. */
		status = vm_get_method(realm, regexp, vm_symbol_key(realm, VM_SYMBOL_MATCH_ALL), &method);
		if (status != 0)
			return status;
		if (method != VM_VALUE_UNDEFINED) {
			argument = this_value;
			status = vm_call(realm, method, regexp, &argument, 1, result);
			return status;
		}
	}

	/* The string, and a global regular expression made from the argument. */
	status = string_this(realm, this_value, "matchAll", &string);
	if (status != 0)
		return status;
	status = vm_string_new_latin1(realm->heap, (const unsigned char *)"g", 1, &global_flag);
	if (status != 0)
		return status;
	status = js_regexp_create(realm, regexp, global_flag, &regexp);
	if (status != 0)
		return status;

	/* Its @@matchAll, called with the string. */
	status = string_invoke(realm, regexp, VM_SYMBOL_MATCH_ALL, string, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
}

/* String.prototype.replace(search, replacement): the first match (of a string, or a regular expression's) replaced. */
static int
string_replace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value replacement;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &replacement);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* An object's Symbol.replace does the work. */
	replacement = js_argument(args, count, 1);
	status = string_delegate(vm_cover_native(realm, string_replace), realm, this_value, js_argument(args, count, 0), VM_SYMBOL_REPLACE, &replacement, 1, &done, result);
	if (status != 0 || done)
		return status;

	/* The string, and the first occurrence of the search string. */
	status = string_this(realm, this_value, "replace", &string);
	if (status != 0)
		return status;
	status = string_replace_text(vm_cover_native(realm, string_replace), realm, string, js_argument(args, count, 0), js_argument(args, count, 1), 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the replaced string. */
	return 0;
}

/* String.prototype.replaceAll(search, replacement): every match replaced (a regular expression must be global). */
static int
string_replace_all(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value search;
	vm_value replacement;
	int is_regexp;
	int done;
	int status;

	/* this must not be undefined or null. */
	*result = VM_VALUE_UNDEFINED;
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "String.prototype.replaceAll called on null or undefined");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &replacement);
	vm_pin_local(realm->heap, &search);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* A regular expression must have g. */
	search = js_argument(args, count, 0);
	if (vm_value_is_object(search)) {
		status = js_regexp_is_regexp(realm, search, &is_regexp);
		if (status != 0)
			return status;
		if (is_regexp) {
			status = string_require_global(realm, search, "replaceAll");
			if (status != 0)
				return status;
		}
	}

	/* An object's Symbol.replace does the work. */
	replacement = js_argument(args, count, 1);
	status = string_delegate(vm_cover_native(realm, string_replace_all), realm, this_value, search, VM_SYMBOL_REPLACE, &replacement, 1, &done, result);
	if (status != 0 || done)
		return status;

	/* Every occurrence of the search string. */
	status = string_this(realm, this_value, "replaceAll", &string);
	if (status != 0)
		return status;
	status = string_replace_text(vm_cover_native(realm, string_replace_all), realm, string, search, replacement, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the replaced string. */
	return 0;
}

/* String.prototype.search(regexp): where a regular expression (or one made from the argument) first matches, or -1. */
static int
string_search(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value regexp;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &regexp);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* An object's Symbol.search does the work. */
	status = string_delegate(VM_COVER_NONE, realm, this_value, js_argument(args, count, 0), VM_SYMBOL_SEARCH, NULL, 0, &done, result);
	if (status != 0 || done)
		return status;

	/* The string, and a regular expression made from the argument. */
	status = string_this(realm, this_value, "search", &string);
	if (status != 0)
		return status;
	status = js_regexp_create(realm, js_argument(args, count, 0), VM_VALUE_UNDEFINED, &regexp);
	if (status != 0)
		return status;

	/* The search. */
	status = string_invoke(realm, regexp, VM_SYMBOL_SEARCH, string, result);
	if (status != 0)
		return status;

	/* Succeeded: the index. */
	return 0;
}

/*
 * String.prototype.split(separator, limit): the parts between the
 * separator's matches (a regular expression's, or a string's; each unit
 * for the empty string), at most limit of them.
 */
static int
string_split(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	vm_value separator;
	vm_value separator_value;
	vm_value limit_value;
	vm_value list;
	vm_value part;
	uint32_t string_length;
	uint32_t separator_length;
	uint32_t limit;
	uint32_t parts;
	uint32_t start;
	uint32_t found;
	int present;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &limit_value);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &part);
	vm_pin_local(realm->heap, &separator);
	vm_pin_local(realm->heap, &separator_value);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* An object's Symbol.split does the work. */
	separator_value = js_argument(args, count, 0);
	limit_value = js_argument(args, count, 1);
	status = string_delegate(VM_COVER_NONE, realm, this_value, separator_value, VM_SYMBOL_SPLIT, &limit_value, 1, &done, result);
	if (status != 0 || done)
		return status;

	/* The string. */
	status = string_this(realm, this_value, "split", &string);
	if (status != 0)
		return status;

	/* The limit (2^32 - 1 without one) and the separator as a string. */
	limit = UINT32_MAX;
	if (limit_value != VM_VALUE_UNDEFINED) {
		status = vm_to_uint32(realm, limit_value, &limit);
		if (status != 0)
			return status;
	}

	/* The separator as a string, and the list of parts. */
	status = vm_value_to_string(realm, separator_value, &separator);
	if (status == 0)
		status = js_builtin_array(realm, NULL, 0, &list);
	if (status != 0)
		return status;

	/* No parts for a limit of 0; the whole string without a separator. */
	*result = list;
	if (limit == 0)
		return 0;
	if (separator_value == VM_VALUE_UNDEFINED) {
		status = string_push(realm, list, string);
		if (status != 0)
			return status;

		/* Succeeded: single-element array holding the original string. */
		return 0;
	}

	/* The empty separator splits between the units. */
	string_length = (uint32_t)vm_text_length(vm_text_of(string));
	separator_length = (uint32_t)vm_text_length(vm_text_of(separator));
	if (separator_length == 0) {
		for (start = 0; start < string_length && start < limit; start++) {
			status = string_substring_value(realm, string, start, start + 1U, &part);
			if (status == 0)
				status = string_push(realm, list, part);
			if (status != 0)
				return status;
		}

		/* Succeeded: the units. */
		return 0;
	}

	/* An empty string is one part. */
	if (string_length == 0) {
		status = string_push(realm, list, string);
		if (status != 0)
			return status;

		/* Succeeded: single empty-string part. */
		return 0;
	}

	/* The parts before each occurrence, then the rest. */
	parts = 0;
	start = 0;
	for (;;) {
		present = string_find(vm_text_of(string), vm_text_of(separator), start, 0, &found);
		if (!present)
			break;
		status = string_substring_value(realm, string, start, found, &part);
		if (status == 0)
			status = string_push(realm, list, part);
		if (status != 0)
			return status;
		parts++;
		if (parts == limit)
			return 0;
		start = found + separator_length;
	}

	/* The rest is the last part. */
	status = string_substring_value(realm, string, start, string_length, &part);
	if (status == 0)
		status = string_push(realm, list, part);
	if (status != 0)
		return status;

	/* Succeeded: the parts. */
	return 0;
}

/*
 * Replaces a string's first (or every) occurrence of a search string by a
 * function's result or a replacement string's substitution.
 */
static int
string_replace_text(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value string,
	vm_value search_value,
	vm_value replace_value,
	int all,
	vm_value *result)
{
	struct wb_vector positions;
	struct wb_units out;
	struct vm_string *fixed_search;
	struct vm_string *fixed_string;
	struct vm_string *fixed_replacement;
	vm_value arguments[3];
	vm_value search;
	vm_value replacement;
	vm_value replaced;
	uint32_t *position;
	uint32_t string_length;
	uint32_t search_length;
	size_t replaced_length;
	uint32_t from;
	uint32_t found;
	uint32_t advance;
	uint32_t end;
	size_t index;
	int functional;
	int present;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 3U);
	vm_pin_argument(realm->heap, &replace_value);
	vm_pin_local(realm->heap, &replaced);
	vm_pin_local(realm->heap, &replacement);
	vm_pin_local(realm->heap, &search);
	vm_pin_argument(realm->heap, &string);

	/* The search string, and the replacement: a function or a string. */
	status = vm_value_to_string(realm, search_value, &search);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	functional = vm_value_is_callable(replace_value);
	if (!functional) {
		status = vm_value_to_string(realm, replace_value, &replacement);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Where the search occurs: the first time, or every time (an empty search at each unit and the end). */
	wb_vector_init(&positions, sizeof(uint32_t));
	search_length = (uint32_t)vm_text_length(vm_text_of(search));
	string_length = (uint32_t)vm_text_length(vm_text_of(string));
	advance = search_length;
	if (advance == 0)
		advance = 1;
	from = 0;
	status = 0;
	for (;;) {
		present = string_find(vm_text_of(string), vm_text_of(search), from, 0, &found);
		if (!present)
			break;
		status = wb_vector_push(&positions, &found);
		if (status != 0 || !all)
			break;
		from = found + advance;
		if (from > string_length)
			break;
	}

	/* Substitution expects fixed strings; keep them rooted in our pinned slots. */
	fixed_search = NULL;
	fixed_string = NULL;
	fixed_replacement = NULL;
	if (status == 0 && !functional && positions.count > 0) {
		fixed_search = vm_string_fix(realm->heap, search);
		if (fixed_search == NULL)
			status = ENOMEM;
		if (status == 0) {
			search = vm_value_cell(fixed_search);
			fixed_string = vm_string_fix(realm->heap, string);
			if (fixed_string == NULL)
				status = ENOMEM;
		}
		if (status == 0) {
			string = vm_value_cell(fixed_string);
			fixed_replacement = vm_string_fix(realm->heap, replacement);
			if (fixed_replacement == NULL)
				status = ENOMEM;
		}
		if (status == 0)
			replacement = vm_value_cell(fixed_replacement);
	}

	/* The text between the occurrences and each one's replacement. */
	wb_units_init(&out);
	end = 0;
	for (index = 0; status == 0 && index < positions.count; index++) {
		position = wb_vector_at(&positions, index);
		if (functional) {
			arguments[0] = search;
			arguments[1] = vm_value_number((double)*position);
			arguments[2] = string;
			status = vm_function_call_covered(cover, realm, &replace_value, &vm_undefined_slot, arguments, 3, &replaced);
			if (status == 0)
				status = vm_value_to_string(realm, replaced, &replaced);
		} else {
			status = js_regexp_substitution(realm, fixed_search, fixed_string, *position, NULL, 0, VM_VALUE_UNDEFINED, fixed_replacement, &replaced);
		}

		/* The text before the occurrence, then its replacement. */
		if (status == 0)
			status = string_append_range(&out, vm_text_of(string), end, *position);
		if (status == 0) {
			replaced_length = vm_text_length(vm_text_of(replaced));
			status = vm_string_room(realm, out.length, replaced_length);
		}
		if (status == 0)
			status = vm_text_append_units(vm_text_of(replaced), &out);
		end = *position + search_length;
	}

	/* The rest, then the string (the original itself when nothing occurred). */
	if (status == 0 && positions.count == 0) {
		*result = string;
	} else if (status == 0) {
		status = string_append_range(&out, vm_text_of(string), end, string_length);
		if (status == 0)
			status = string_units_value(realm, &out, result);
	}

	/* The lists go. */
	wb_units_release(&out);
	wb_vector_release(&positions);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the replaced string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Appends a range of a string's units. */
static int
string_append_range(
	struct wb_units *units,
	const struct vm_text *string,
	uint32_t start,
	uint32_t end)
{
	uint32_t length;
	uint32_t index;
	uint16_t unit;
	int status;

	/* Each unit of the range. */
	length = (uint32_t)vm_text_length(string);
	status = 0;
	for (index = start; status == 0 && index < end && index < length; index++) {
		unit = vm_text_at(string, index);
		status = wb_units_append(units, &unit, 1);
	}

	/* A failure to append. */
	if (status != 0)
		return status;

	/* Succeeded: the range is appended. */
	return 0;
}

/* Appends a value to an array at its end. */
static int
string_push(
	struct vm_realm *realm,
	vm_value array,
	vm_value value)
{
	struct vm_object *object;
	int status;

	/* The next index. */
	object = vm_object_of(array);
	status = vm_object_define(realm->heap, object, vm_value_int32((int32_t)vm_object_now(object)->length), value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the value is at the end. */
	return 0;
}

/* Converts a position argument to a units index clamped to the string (undefined is the fallback). */
static int
string_position(
	struct vm_realm *realm,
	vm_value value,
	uint32_t length,
	uint32_t fallback,
	uint32_t *position)
{
	double number;
	int status;

	/* undefined is the fallback. */
	*position = fallback;
	if (value == VM_VALUE_UNDEFINED)
		return 0;
	status = js_builtin_integer(realm, value, &number);
	if (status != 0)
		return status;

	/* Clamped. */
	if (number < 0.0)
		number = 0.0;
	if (number > (double)length)
		number = (double)length;
	*position = (uint32_t)number;
	return 0;
}

/*
 * Lets an object argument of match, replace, search or split do the work
 * with its method keyed by a well-known symbol (the RegExp's, or a
 * user's): the method is called on it with this (not undefined or null)
 * and the extra arguments.  *done says it ran.
 */
static int
string_delegate(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value this_value,
	vm_value argument,
	int which,
	const vm_value *extra,
	unsigned extra_count,
	int *done,
	vm_value *result)
{
	vm_value method;
	vm_value arguments[2];
	int is_object;
	size_t mark;
	int status;

	/* this must not be undefined or null. */
	*done = 0;
	if (this_value == VM_VALUE_UNDEFINED || this_value == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "String.prototype method called on null or undefined");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &argument);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &this_value);

	/* Only an object's method counts. */
	is_object = vm_value_is_object(argument);
	if (!is_object)
		return vm_pin_return(realm->heap, mark, 0);
	status = vm_get_method(realm, argument, vm_symbol_key(realm, which), &method);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (method == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* The call with this and the extra argument. */
	arguments[0] = this_value;
	arguments[1] = VM_VALUE_UNDEFINED;
	if (extra_count > 0)
		arguments[1] = extra[0];
	*done = 1;
	status = vm_function_call_covered(cover, realm, &method, &argument, arguments, extra_count + 1U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the method's result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Invoke(regexp, the method keyed by a well-known symbol, string): the
 * method must be callable.
 */
static int
string_invoke(
	struct vm_realm *realm,
	vm_value regexp,
	int which,
	vm_value string,
	vm_value *result)
{
	vm_value method;
	int callable;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &method);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &string);

	/* The method. */
	status = vm_get(realm, regexp, vm_symbol_key(realm, which), &method);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	callable = vm_value_is_callable(method);
	if (!callable) {
		status = vm_throw_type_error(realm, "RegExp method is not a function");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The call with the string. */
	status = vm_call(realm, method, regexp, &string, 1, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the method's result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Refuses a regular expression whose flags have no g (matchAll and replaceAll need it). */
static int
string_require_global(
	struct vm_realm *realm,
	vm_value regexp,
	const char *method)
{
	const struct vm_text *text;
	vm_value flags;
	vm_value key;
	char message[96];
	uint32_t length;
	uint32_t index;
	int global;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &flags);

	/* The flags. */
	key = vm_key_from_ascii(realm->heap, "flags");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, regexp, key, &flags);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (flags == VM_VALUE_UNDEFINED || flags == VM_VALUE_NULL) {
		snprintf(message, sizeof(message), "String.prototype.%s called with a RegExp without flags", method);
		status = vm_throw_type_error(realm, message);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* They must have g. */
	status = vm_value_to_string(realm, flags, &flags);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	text = vm_text_of(flags);
	length = (uint32_t)vm_text_length(text);
	global = 0;
	for (index = 0; index < length; index++) {
		if (vm_text_at(text, index) == 'g')
			global = 1;
	}
	if (!global) {
		snprintf(message, sizeof(message), "String.prototype.%s needs a global RegExp, and this one has no g flag", method);
		status = vm_throw_type_error(realm, message);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded. */
	return vm_pin_return(realm->heap, mark, 0);
}
