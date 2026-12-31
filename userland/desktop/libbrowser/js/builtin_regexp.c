/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * RegExp: the constructor, RegExp.prototype's exec, test, toString,
 * compile (Annex B) and the flag and source getters, and the algorithms of
 * its @@match, @@replace, @@search, @@split and @@matchAll that
 * String.prototype's match, replace, replaceAll, search, split and
 * matchAll use.  IsRegExp reads @@match, and a RegExp object is what it
 * finds when that is undefined.
 *
 * A RegExp object is an ordinary object of kind VM_KIND_REGEXP whose
 * internal value is a state cell: the pattern and flags it was made with
 * and the compiled program (regexp.c), freed with the cell.  The
 * algorithms follow the specification's generic steps (Get of exec, flags
 * and lastIndex, the result's properties), so a script that replaces exec
 * or reads the results sees what the specification says.  The lists they
 * build are arrays in the heap, so that the collector sees what they hold.
 */

#include "js/builtin.h"
#include "js/regexp.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The capture pairs a match keeps on the C stack (more are allocated). */
#define REGEXP_LOCAL_SPANS	32U

/* The largest integer ToLength gives. */
#define REGEXP_LENGTH_MAX	9007199254740991.0

/* The most parts split makes when no limit is given (2^32 - 1). */
#define REGEXP_SPLIT_MAX	4294967295.0

/* How many of the realm's kept states one pattern's hash may take (the slots of its set). */
#define REGEXP_CACHE_WAYS	8U

/*
 * The state of a RegExp object: its pattern and flags as given (the
 * source and flags it reports come from them), and its compiled program.
 */
struct regexp_state {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
#endif
	struct vm_string *source;
	struct vm_string *flags;
	struct js_regexp_program *program;
	size_t tracked_bytes;
	unsigned flag_bits;
};

/*
 * One flag getter: its name and common key, the flag and the character the
 * flags getter spells it with (in the flags getter's order).
 */
struct regexp_flag {
	const char *name;
	unsigned key;
	unsigned flag;
	char letter;
	vm_native getter;
};

/* What a legacy static property of RegExp reads of the last match. */
enum regexp_legacy_part {
	REGEXP_LEGACY_INPUT,
	REGEXP_LEGACY_GROUP,
	REGEXP_LEGACY_PAREN,
	REGEXP_LEGACY_LEFT,
	REGEXP_LEGACY_RIGHT
};

/* One legacy static property: its name, the part it reads, and for REGEXP_LEGACY_GROUP the group (0 the whole match). */
struct regexp_legacy {
	const char *name;
	enum regexp_legacy_part part;
	unsigned group;
};

/*
 * The capture pairs of every match a fast path finds at once.
 *
 * data is a malloc buffer holding count matches back to back (each with
 * twice the program's capture count of offsets), freed by the caller.
 */
struct regexp_spans {
	size_t *data;
	uint32_t count;
};

static void regexp_state_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void regexp_state_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t regexp_state_external(const struct vm_native *native);
#else
static void regexp_state_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int regexp_symbol_method(struct vm_realm *realm, struct vm_object *prototype, int which, const char *name, unsigned length, vm_native native);
static int regexp_symbol_match_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_symbol_replace_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_symbol_search_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_symbol_split_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_symbol_match_all_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_symbol_match(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_symbol_replace(struct vm_cover cover, struct vm_realm *realm, vm_value regexp, vm_value string, vm_value replace_value, vm_value *result);
static int regexp_symbol_search(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_symbol_split(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value limit, vm_value *result);
static int regexp_substitution(struct vm_realm *realm, vm_value matched, vm_value string, size_t position, const vm_value *captures, uint32_t capture_count, vm_value named, vm_value replacement, vm_value *result);
static int regexp_species(struct vm_realm *realm, vm_value regexp, vm_value *constructor);
static int regexp_symbol_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *string);
static int regexp_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_exec(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_test(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_compile_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_flags(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_source(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_has_indices(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_global(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_ignore_case(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_multiline(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_dot_all(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_unicode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_unicode_sets(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_sticky(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_get_flag(struct vm_realm *realm, vm_value this_value, unsigned index, vm_value *result);
static struct regexp_state *regexp_state_of(vm_value value);
static int regexp_pattern_flags(struct vm_realm *realm, vm_value *pattern, vm_value *flags, int is_regexp);
static int regexp_make(struct vm_realm *realm, vm_value new_target, vm_value pattern, vm_value flags, int checked, vm_value *result);
static int regexp_literal(struct vm_realm *realm, vm_value pattern, vm_value flags, vm_value *compiled, vm_value *result);
static int regexp_initialize(struct vm_realm *realm, struct vm_object *object, vm_value pattern, vm_value flags, int checked);
static int regexp_program(struct vm_heap *heap, struct regexp_state *state, const struct js_regexp_program **program);
static struct regexp_state *regexp_cache_find(struct vm_realm *realm, vm_value pattern, vm_value flags);
static int regexp_builtin_exec(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_result(struct vm_realm *realm, const struct js_regexp_program *program, vm_value string, const size_t *captures, vm_value *result);
static int regexp_exec_generic(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_flags_text(struct vm_realm *realm, vm_value regexp, unsigned *flags);
static int regexp_flags_plain(struct vm_realm *realm, vm_value regexp);
static int regexp_getter_is(struct vm_realm *realm, struct vm_object *object, unsigned which, vm_native getter);
static int regexp_get(struct vm_realm *realm, vm_value object, const char *name, vm_value *value);
static int regexp_get_key(struct vm_realm *realm, vm_value object, unsigned which, vm_value *value);
static int regexp_set_key(struct vm_realm *realm, vm_value object, unsigned which, vm_value value);
static int regexp_to_length(struct vm_realm *realm, vm_value value, double *length);
static double regexp_number_to_length(double number);
static int regexp_get_string(struct vm_realm *realm, vm_value object, const char *name, vm_value *string);
static int regexp_get_match(struct vm_realm *realm, vm_value result, vm_value *string);
static void regexp_input(const struct vm_text *text, struct js_regexp_input *input);
static int regexp_poll(void *context);
static int regexp_slice(struct vm_realm *realm, vm_value string, size_t start, size_t end, vm_value *result);
static size_t regexp_advance(const struct vm_text *text, size_t index, int unicode);
static int regexp_append(struct wb_units *units, const struct vm_text *text, size_t start, size_t end);
static int regexp_append_room(struct vm_realm *realm, struct wb_units *units, vm_value string, size_t start, size_t end);
static int regexp_append_unit(struct vm_realm *realm, struct wb_units *units, uint16_t unit);
static int regexp_push_value(struct vm_realm *realm, vm_value array, vm_value value);
static int regexp_units_value(struct vm_realm *realm, const struct wb_units *units, vm_value *result);
static int regexp_escape_source(struct vm_realm *realm, const struct vm_string *source, vm_value *result);
static int regexp_replace_plain(struct vm_realm *realm, vm_value regexp);
static int regexp_method_is(struct vm_realm *realm, struct vm_object *object, unsigned which, vm_native native);
static int regexp_replace_matches(struct vm_realm *realm, vm_value regexp, const struct js_regexp_program *program, vm_value string, struct regexp_spans *spans);
static int regexp_replace_fast(struct vm_cover cover, struct vm_realm *realm, vm_value regexp, vm_value string, vm_value replace_value, int functional, vm_value *result);
static int regexp_substitute_array(struct vm_realm *realm, vm_value matched, vm_value string, size_t position, vm_value array, vm_value named, vm_value replacement, vm_value *result);
static int regexp_groups(struct vm_realm *realm, const struct js_regexp_program *program, const vm_value *captures, vm_value *result);
static int regexp_exec_plain(struct vm_realm *realm, vm_value regexp);
static vm_value regexp_plain_last_index_get(struct vm_realm *realm, vm_value regexp);
static void regexp_plain_last_index_set(struct vm_realm *realm, vm_value regexp, vm_value value);
static int regexp_method_key_is(struct vm_object *object, vm_value key, vm_native native);
static int regexp_match_at(struct vm_realm *realm, const struct js_regexp_program *program, const struct vm_text *text, size_t start, size_t *captures, int *matched);
static int regexp_match_once(struct vm_realm *realm, vm_value regexp, const struct js_regexp_program *program, vm_value string, size_t *captures, int *matched);
static int regexp_captures_get(const struct js_regexp_program *program, size_t *local, size_t **captures);
static int regexp_match_fast(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_search_fast(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value *result);
static int regexp_split_plain(struct vm_realm *realm, vm_value regexp, vm_value constructor, vm_value limit);
static int regexp_split_fast(struct vm_realm *realm, vm_value regexp, vm_value string, vm_value limit, vm_value *result, int *generic);
static int regexp_define_group(struct vm_realm *realm, struct vm_object *groups, vm_value key, vm_value value);
static int regexp_legacy_install(struct vm_realm *realm);
static int regexp_legacy_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int regexp_legacy_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void regexp_note(struct vm_realm *realm, vm_value string, const struct js_regexp_program *program, const size_t *captures);

#if VM_HEAP_NEW
/* The shared native body class of the compiled regular expression states. */
static const struct vm_native_class regexp_state_class = {
	{ "regexp", regexp_state_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	regexp_state_finalize_native,
	regexp_state_external,
	0U
};
#else
/* The type of the state cells. */
static const struct vm_cell_type regexp_state_type = {
	"regexp",
	regexp_state_trace,
	regexp_state_finalize, VM_CELL_FIXED
};
#endif

/* The flag getters, in the flags getter's order (d g i m s u v y). */
static const struct regexp_flag regexp_flags[] = {
	{ "hasIndices", VM_COMMON_KEY_HAS_INDICES, JS_REGEXP_HAS_INDICES, 'd', regexp_get_has_indices },
	{ "global", VM_COMMON_KEY_GLOBAL, JS_REGEXP_GLOBAL, 'g', regexp_get_global },
	{ "ignoreCase", VM_COMMON_KEY_IGNORE_CASE, JS_REGEXP_IGNORE_CASE, 'i', regexp_get_ignore_case },
	{ "multiline", VM_COMMON_KEY_MULTILINE, JS_REGEXP_MULTILINE, 'm', regexp_get_multiline },
	{ "dotAll", VM_COMMON_KEY_DOT_ALL, JS_REGEXP_DOT_ALL, 's', regexp_get_dot_all },
	{ "unicode", VM_COMMON_KEY_UNICODE, JS_REGEXP_UNICODE, 'u', regexp_get_unicode },
	{ "unicodeSets", VM_COMMON_KEY_UNICODE_SETS, JS_REGEXP_UNICODE_SETS, 'v', regexp_get_unicode_sets },
	{ "sticky", VM_COMMON_KEY_STICKY, JS_REGEXP_STICKY, 'y', regexp_get_sticky },
	{ NULL, 0, 0, 0, NULL }
};

/*
 * The legacy static properties of RegExp, in the order they are defined in.
 * A function of an accessor keeps its index here in its data.
 */
static const struct regexp_legacy regexp_legacy[] = {
	{ "input", REGEXP_LEGACY_INPUT, 0U },
	{ "$_", REGEXP_LEGACY_INPUT, 0U },
	{ "lastMatch", REGEXP_LEGACY_GROUP, 0U },
	{ "$&", REGEXP_LEGACY_GROUP, 0U },
	{ "lastParen", REGEXP_LEGACY_PAREN, 0U },
	{ "$+", REGEXP_LEGACY_PAREN, 0U },
	{ "leftContext", REGEXP_LEGACY_LEFT, 0U },
	{ "$`", REGEXP_LEGACY_LEFT, 0U },
	{ "rightContext", REGEXP_LEGACY_RIGHT, 0U },
	{ "$'", REGEXP_LEGACY_RIGHT, 0U },
	{ "$1", REGEXP_LEGACY_GROUP, 1U },
	{ "$2", REGEXP_LEGACY_GROUP, 2U },
	{ "$3", REGEXP_LEGACY_GROUP, 3U },
	{ "$4", REGEXP_LEGACY_GROUP, 4U },
	{ "$5", REGEXP_LEGACY_GROUP, 5U },
	{ "$6", REGEXP_LEGACY_GROUP, 6U },
	{ "$7", REGEXP_LEGACY_GROUP, 7U },
	{ "$8", REGEXP_LEGACY_GROUP, 8U },
	{ "$9", REGEXP_LEGACY_GROUP, 9U }
};

/* The index of each flag in the table. */
#define REGEXP_FLAG_HAS_INDICES		0U
#define REGEXP_FLAG_GLOBAL		1U
#define REGEXP_FLAG_IGNORE_CASE		2U
#define REGEXP_FLAG_MULTILINE		3U
#define REGEXP_FLAG_DOT_ALL		4U
#define REGEXP_FLAG_UNICODE		5U
#define REGEXP_FLAG_UNICODE_SETS	6U
#define REGEXP_FLAG_STICKY		7U

/*
 * Installs RegExp: the constructor, its prototype (an ordinary object)
 * with the methods and getters, and the realm's intrinsics that regular
 * expression literals are made from.
 */
int
js_builtin_install_regexp(
	struct vm_realm *realm)
{
	const struct regexp_flag *flag;
	struct vm_function *constructor;
	vm_value prototype;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype and the constructor. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_constructor(realm, "RegExp", 2, regexp_call, regexp_construct, vm_object_of(prototype), &constructor);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE] = vm_object_of(prototype);
	realm->intrinsics[VM_INTRINSIC_REGEXP] = &constructor->object;
	realm->regexp_literal = regexp_literal;

	/* The constructor's legacy static properties, before the methods. */
	error = regexp_legacy_install(realm);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The methods. */
	error = js_builtin_method(realm, vm_object_of(prototype), "exec", 1, regexp_exec);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "test", 1, regexp_test);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "toString", 0, regexp_to_string);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "compile", 2, regexp_compile_method);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The getters: flags, source and each flag. */
	error = js_builtin_accessor(realm, vm_object_of(prototype), "flags", regexp_get_flags, NULL);
	if (error == 0)
		error = js_builtin_accessor(realm, vm_object_of(prototype), "source", regexp_get_source, NULL);
	for (flag = regexp_flags; error == 0 && flag->name != NULL; flag++)
		error = js_builtin_accessor(realm, vm_object_of(prototype), flag->name, flag->getter, NULL);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The methods String.prototype's match, replace, search, split and matchAll call. */
	error = regexp_symbol_method(realm, vm_object_of(prototype), VM_SYMBOL_MATCH, "[Symbol.match]", 1, regexp_symbol_match_method);
	if (error == 0)
		error = regexp_symbol_method(realm, vm_object_of(prototype), VM_SYMBOL_REPLACE, "[Symbol.replace]", 2, regexp_symbol_replace_method);
	if (error == 0)
		error = regexp_symbol_method(realm, vm_object_of(prototype), VM_SYMBOL_SEARCH, "[Symbol.search]", 1, regexp_symbol_search_method);
	if (error == 0)
		error = regexp_symbol_method(realm, vm_object_of(prototype), VM_SYMBOL_SPLIT, "[Symbol.split]", 2, regexp_symbol_split_method);
	if (error == 0)
		error = regexp_symbol_method(realm, vm_object_of(prototype), VM_SYMBOL_MATCH_ALL, "[Symbol.matchAll]", 1, regexp_symbol_match_all_method);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: RegExp is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a value is a RegExp object (one that has a [[RegExpMatcher]]). */
int
js_regexp_is(
	vm_value value)
{
	struct vm_object *object;
	int is_object;

	/* An object of the RegExp kind. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind == VM_KIND_REGEXP)
		return 1;

	/* Anything else. */
	return 0;
}

/*
 * IsRegExp: an object's @@match decides when it is not undefined, and a
 * RegExp object is one otherwise.
 */
int
js_regexp_is_regexp(
	struct vm_realm *realm,
	vm_value value,
	int *is_regexp)
{
	vm_value matcher;
	int is_object;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &matcher);
	vm_pin_argument(realm->heap, &value);

	/* Only an object can be one; its @@match is read once. */
	*is_regexp = 0;
	is_object = vm_value_is_object(value);
	if (!is_object)
		return vm_pin_return(realm->heap, mark, 0);
	error = vm_get(realm, value, vm_symbol_key(realm, VM_SYMBOL_MATCH), &matcher);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A @@match that is not undefined is its own answer. */
	if (matcher != VM_VALUE_UNDEFINED) {
		*is_regexp = vm_to_boolean(matcher);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Without one, a RegExp object is. */
	*is_regexp = js_regexp_is(value);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a regular expression from a pattern and flags (RegExpCreate). */
int
js_regexp_create(
	struct vm_realm *realm,
	vm_value pattern,
	vm_value flags,
	vm_value *result)
{
	vm_value constructor;
	int error;

	/* With the realm's RegExp as new.target. */
	constructor = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP]);
	error = regexp_make(realm, constructor, pattern, flags, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the regular expression. */
	return 0;
}

/* Runs a regular expression's built-in exec on a string (RegExpBuiltinExec), for the browser's own use. */
int
js_regexp_exec(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	int error;

	/* The algorithm the exec method runs. */
	error = regexp_builtin_exec(realm, regexp, string, result);
	if (error != 0)
		return error;

	/* Succeeded: the result array or null. */
	return 0;
}

/*
 * Matches a regular expression against a string (RegExp.prototype[@@match]):
 * without g the first match's result, with it an array of every match
 * (null for none).
 */
int
js_regexp_symbol_match(
	struct vm_realm *realm,
	vm_value regexp,
	struct vm_string *string,
	vm_value *result)
{
	int error;

	/* Runs the match algorithm over the fixed string as a value. */
	error = regexp_symbol_match(realm, regexp, vm_value_cell(string), result);
	if (error != 0)
		return error;

	/* Succeeded: the match result. */
	return 0;
}

/* Matches a regular expression against a string value (RegExp.prototype[@@match]). */
static int
regexp_symbol_match(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	vm_value found;
	vm_value list;
	vm_value matched;
	double index;
	unsigned flags;
	uint32_t count;
	size_t mark;
	int error;

	/* Where exec, flags and lastIndex are the built-in ones, the matches come from the matcher itself. */
	if (regexp_replace_plain(realm, regexp)) {
		error = regexp_match_fast(realm, regexp, string, result);
		if (error != 0)
			return error;

		/* Succeeded: the fast match result. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &found);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &matched);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &string);

	/* Without g: the one match. */
	error = regexp_flags_text(realm, regexp, &flags);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if ((flags & JS_REGEXP_GLOBAL) == 0) {
		error = regexp_exec_generic(realm, regexp, string, result);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* With it: every match from the start. */
	error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_array(realm, NULL, 0, &list);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	count = 0;
	for (;;) {
		error = regexp_exec_generic(realm, regexp, string, &found);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (found == VM_VALUE_NULL)
			break;

		/* The matched text; an empty match moves lastIndex on by one character. */
		error = regexp_get_match(realm, found, &matched);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		error = regexp_push_value(realm, list, matched);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		count++;
		if (vm_text_length(vm_text_of(matched)) == 0) {
			error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &found);
			if (error == 0)
				error = regexp_to_length(realm, found, &index);
			if (error == 0) {
				index = (double)regexp_advance(vm_text_of(string), (size_t)fmin(index, (double)vm_text_length(vm_text_of(string)) + 1.0),
				    (flags & (JS_REGEXP_UNICODE | JS_REGEXP_UNICODE_SETS)) != 0);
				error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_number(index));
			}

			/* A failure to move lastIndex. */
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}
	}

	/* No match is null. */
	if (count == 0) {
		*result = VM_VALUE_NULL;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Succeeded: the matches. */
	*result = list;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes one step of a matchAll iterator: the next match of a regular
 * expression (null for none).  With g an empty match moves lastIndex on by
 * one character (kind has JS_MATCH_ALL_GLOBAL and JS_MATCH_ALL_UNICODE
 * from the flags the iterator was made with).
 */
int
js_regexp_match_all_step(
	struct vm_realm *realm,
	vm_value regexp,
	struct vm_string *string,
	uint32_t kind,
	vm_value *result)
{
	vm_value value;
	double index;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_local(realm->heap, &value);

	/* The match; no match, or any match without g, is the result as it is. */
	error = regexp_exec_generic(realm, regexp, vm_value_cell(string), result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (*result == VM_VALUE_NULL || (kind & JS_MATCH_ALL_GLOBAL) == 0)
		return vm_pin_return(realm->heap, mark, 0);

	/* An empty match moves lastIndex on by one character. */
	error = regexp_get_match(realm, *result, &value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (vm_text_length(vm_text_of(value)) != 0)
		return vm_pin_return(realm->heap, mark, 0);
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &value);
	if (error == 0)
		error = regexp_to_length(realm, value, &index);
	if (error == 0) {
		index = (double)regexp_advance(vm_text_of_string(string), (size_t)index, (kind & JS_MATCH_ALL_UNICODE) != 0);
		error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_number(index));
	}
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the match. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Replaces a regular expression's matches in a string
 * (RegExp.prototype[@@replace]): the first, or with g every one, by a
 * function's result or a replacement string's substitution.
 */
int
js_regexp_symbol_replace(
	struct vm_realm *realm,
	vm_value regexp,
	struct vm_string *string,
	vm_value replace_value,
	vm_value *result)
{
	int error;

	/* Runs the replace algorithm over the fixed string as a value. */
	error = regexp_symbol_replace(VM_COVER_NONE, realm, regexp, vm_value_cell(string), replace_value, result);
	if (error != 0)
		return error;

	/* Succeeded: the replaced string. */
	return 0;
}

/* Replaces a regular expression's matches in a string value (RegExp.prototype[@@replace]). */
static int
regexp_symbol_replace(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value replace_value,
	vm_value *result)
{
	struct wb_units out;
	vm_value results;
	vm_value found;
	vm_value matched;
	vm_value value;
	vm_value named;
	vm_value arguments_value;
	vm_value replaced;
	double number;
	uint32_t result_count;
	uint32_t result_index;
	uint32_t length;
	uint32_t capture;
	uint32_t capture_count;
	size_t position;
	size_t next_source;
	size_t string_length;
	unsigned flags;
	int functional;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &arguments_value);
	vm_pin_local(realm->heap, &found);
	vm_pin_local(realm->heap, &matched);
	vm_pin_local(realm->heap, &named);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &replace_value);
	vm_pin_local(realm->heap, &replaced);
	vm_pin_local(realm->heap, &results);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &value);

	/* The replacement: a function, or a string. */
	functional = vm_value_is_callable(replace_value);
	if (!functional) {
		error = vm_value_to_string(realm, replace_value, &replace_value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Where exec, flags and lastIndex are the built-in ones, the matches come from the matcher itself. */
	if (regexp_replace_plain(realm, regexp)) {
		error = regexp_replace_fast(cover, realm, regexp, string, replace_value, functional, result);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* With g every match from the start, otherwise the first. */
	error = regexp_flags_text(realm, regexp, &flags);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if ((flags & JS_REGEXP_GLOBAL) != 0) {
		error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The results, in an array the collector sees. */
	error = js_builtin_array(realm, NULL, 0, &results);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	for (;;) {
		error = regexp_exec_generic(realm, regexp, string, &found);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (found == VM_VALUE_NULL)
			break;
		error = regexp_push_value(realm, results, found);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if ((flags & JS_REGEXP_GLOBAL) == 0)
			break;

		/* An empty match moves lastIndex on by one character. */
		error = regexp_get_match(realm, found, &matched);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (vm_text_length(vm_text_of(matched)) == 0) {
			error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &value);
			if (error == 0)
				error = regexp_to_length(realm, value, &number);
			if (error == 0) {
				string_length = vm_text_length(vm_text_of(string));
				number = (double)regexp_advance(vm_text_of(string), (size_t)fmin(number, (double)string_length + 1.0),
				    (flags & (JS_REGEXP_UNICODE | JS_REGEXP_UNICODE_SETS)) != 0);
				error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_number(number));
			}

			/* A failure to move lastIndex. */
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}
	}

	/* Each result's replacement joins the text between the matches. */
	wb_units_init(&out);
	next_source = 0;
	result_count = vm_object_of(results)->length;
	for (result_index = 0; result_index < result_count; result_index++) {
		found = vm_object_elements(vm_object_of(results))[result_index];

		/* The match, where it is, and its captures (strings or undefined) after it in an array. */
		error = js_builtin_length(realm, found, &length);
		if (error == 0)
			error = regexp_get_match(realm, found, &matched);
		if (error == 0)
			error = vm_get(realm, found, vm_common_key_get(realm->heap, VM_COMMON_KEY_INDEX), &value);
		if (error == 0)
			error = js_builtin_integer(realm, value, &number);
		if (error != 0)
			break;
		string_length = vm_text_length(vm_text_of(string));
		position = (size_t)fmax(fmin(number, (double)string_length), 0.0);
		capture_count = 0;
		if (length > 0)
			capture_count = length - 1U;
		error = js_builtin_array(realm, NULL, 0, &arguments_value);
		if (error == 0)
			error = regexp_push_value(realm, arguments_value, matched);
		for (capture = 1; error == 0 && capture <= capture_count; capture++) {
			error = vm_get(realm, found, vm_value_int32((int32_t)capture), &value);
			if (error == 0 && value != VM_VALUE_UNDEFINED)
				error = vm_value_to_string(realm, value, &value);

			/* The capture joins the list. */
			if (error == 0)
				error = regexp_push_value(realm, arguments_value, value);
		}

		/* The named captures. */
		if (error == 0)
			error = vm_get(realm, found, vm_common_key_get(realm->heap, VM_COMMON_KEY_GROUPS), &named);
		if (error != 0)
			break;

		/* A function is called with the match, the captures, the position, the string (and the groups). */
		if (functional) {
			error = regexp_push_value(realm, arguments_value, vm_value_number((double)position));
			if (error == 0)
				error = regexp_push_value(realm, arguments_value, string);
			if (error == 0 && named != VM_VALUE_UNDEFINED)
				error = regexp_push_value(realm, arguments_value, named);
			if (error == 0)
				error = vm_function_call_array_covered(cover, realm, &replace_value, &vm_undefined_slot, &arguments_value, 0, &replaced);
			if (error == 0)
				error = vm_value_to_string(realm, replaced, &replaced);
			if (error != 0)
				break;
		} else {
			/* A string's substitution, with the groups as an object when there are any. */
			if (named != VM_VALUE_UNDEFINED) {
				error = vm_to_object(realm, named, &named);
				if (error != 0)
					break;
			}

			/* The substitution of the replacement string. */
			error = regexp_substitute_array(realm, matched, string, position, arguments_value, named, replace_value, &replaced);
			if (error != 0)
				break;
		}

		/* A match after the last one's end is replaced; the text before it is kept. */
		if (position >= next_source) {
			error = regexp_append(&out, vm_text_of(string), next_source, position);
			if (error == 0)
				error = regexp_append_room(realm, &out, replaced, 0, UINT32_MAX);
			if (error != 0)
				break;
			next_source = position + vm_text_length(vm_text_of(matched));
		}
	}

	/* The text after the last replaced match. */
	string_length = vm_text_length(vm_text_of(string));
	if (error == 0 && next_source < string_length)
		error = regexp_append(&out, vm_text_of(string), next_source, string_length);
	if (error == 0)
		error = regexp_units_value(realm, &out, result);
	wb_units_release(&out);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the replaced string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether @@replace may take its matches from the matcher itself:
 * reading flags runs only the built-in getters, exec is RegExp.prototype's
 * own built-in one, and lastIndex is a writable number.  Then nothing a
 * script gave runs while the matches are found, and lastIndex is the only
 * thing the generic steps would leave changed.
 */
static int
regexp_replace_plain(
	struct vm_realm *realm,
	vm_value regexp)
{
	int plain;

	plain = regexp_flags_plain(realm, regexp);
	if (!plain)
		return 0;
	return regexp_exec_plain(realm, regexp);
}

/*
 * Tells whether RegExpExec would run only the built-in exec: an
 * initialized RegExp of the realm's prototype with lastIndex its only own
 * property, the prototype's exec the built-in one, and lastIndex a
 * writable number (reading and setting it run nothing).
 */
static int
regexp_exec_plain(
	struct vm_realm *realm,
	vm_value regexp)
{
	struct vm_property property;
	struct vm_object *prototype;
	struct vm_object *object;
	vm_value key;
	int plain;
	int found;

	if (regexp_state_of(regexp) == NULL)
		return 0;
	object = vm_object_of(regexp);
	prototype = realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE];
	if (!vm_same_object_at(vm_object_prototype(object), prototype) ||
	    object->native_operations != NULL ||
	    vm_object_now(prototype)->native_operations != NULL ||
	    vm_shape_count(object->shape) != 1U)
		return 0;
	plain = regexp_method_is(realm, prototype, VM_COMMON_KEY_EXEC, regexp_exec);
	if (!plain)
		return 0;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LAST_INDEX);
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found <= 0 ||
	    (property.attributes & VM_PROPERTY_ACCESSOR) != 0U ||
	    (property.attributes & VM_PROPERTY_WRITABLE) == 0U ||
	    !vm_value_is_number(*property.value))
		return 0;
	return 1;
}

/* Reads a plain regular expression's own numeric lastIndex property. */
static vm_value
regexp_plain_last_index_get(
	struct vm_realm *realm,
	vm_value regexp)
{
	struct vm_property property;
	int found;

	/* The plain check already proved lastIndex is an own numeric data property. */
	found = vm_object_get_own_ordinary(vm_object_of(regexp), vm_common_key_get(realm->heap, VM_COMMON_KEY_LAST_INDEX), &property);
	if (found <= 0)
		return vm_value_int32(0);

	/* Succeeded: the stored number. */
	return *property.value;
}

/* Writes a numeric value into a plain regular expression's own lastIndex slot. */
static void
regexp_plain_last_index_set(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value value)
{
	struct vm_property property;
	struct vm_object *object;
	int found;

	/* The plain check already proved lastIndex is a writable own data property. */
	object = vm_object_of(regexp);
	found = vm_object_get_own_ordinary(object, vm_common_key_get(realm->heap, VM_COMMON_KEY_LAST_INDEX), &property);
	if (found > 0)
		vm_write(realm->heap, object, property.value, value);
}

/* Tells whether an object's own property of a common key is a data property holding a native function. */
static int
regexp_method_is(
	struct vm_realm *realm,
	struct vm_object *object,
	unsigned which,
	vm_native native)
{
	return regexp_method_key_is(object, vm_common_key_get(realm->heap, which), native);
}

/* Tells whether an object's own property of a key is a data property holding a native function. */
static int
regexp_method_key_is(
	struct vm_object *object,
	vm_value key,
	vm_native native)
{
	struct vm_property property;
	struct vm_function *function;
	struct vm_cell *cell;
	int is_object;
	int found;

	/* An own data property of the key. */
	found = vm_object_get_own_ordinary(object, key, &property);
	if (found <= 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return 0;

	/* Whose value is the native function. */
	is_object = vm_value_is_object(*property.value);
	if (!is_object)
		return 0;
	cell = vm_value_as_cell(*property.value);
	if (cell->type != &vm_function_type)
		return 0;
	function = vm_function_of(vm_value_cell(cell));
	if (function->native != native)
		return 0;

	/* Succeeded: it is. */
	return 1;
}

/*
 * Finds the matches @@replace replaces, as the generic steps' calls of the
 * built-in exec would (spans gets each match's capture pairs, which the
 * caller frees): with g every one from the start, an empty match moving on
 * by one character, otherwise the first from lastIndex under y and from 0
 * without.  No cell is made while they are found, and lastIndex gets the
 * value the generic steps would leave, also when the matcher fails.
 */
static int
regexp_replace_matches(
	struct vm_realm *realm,
	vm_value regexp,
	const struct js_regexp_program *program,
	vm_value string,
	struct regexp_spans *spans)
{
	struct js_regexp_input input;
	const struct vm_text *text;
	size_t *list;
	size_t *grown;
	vm_value final;
	double start;
	size_t length;
	size_t pairs;
	size_t capacity;
	size_t index;
	size_t *captures;
	unsigned flags;
	uint32_t count;
	int global;
	int moves;
	int unicode;
	int matched;
	int error;

	/* With g from 0 (lastIndex is set to 0 first), under y alone from lastIndex, otherwise from 0. */
	spans->data = NULL;
	spans->count = 0;
	text = vm_text_of(string);
	length = vm_text_length(text);
	flags = js_regexp_flags(program);
	global = (flags & JS_REGEXP_GLOBAL) != 0;
	moves = (flags & (JS_REGEXP_GLOBAL | JS_REGEXP_STICKY)) != 0;
	unicode = (flags & (JS_REGEXP_UNICODE | JS_REGEXP_UNICODE_SETS)) != 0;
	final = regexp_plain_last_index_get(realm, regexp);
	index = 0;
	if (global) {
		final = vm_value_int32(0);
	} else if (moves) {
		start = regexp_number_to_length(vm_value_as_number(final));
		index = (size_t)fmin(start, (double)length + 1.0);
	}

	/* Each match's pairs, one after another. */
	pairs = (size_t)js_regexp_capture_count(program) * 2U;
	capacity = 4;
	list = malloc(capacity * pairs * sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	regexp_input(text, &input);
	input.poll = regexp_poll;
	input.poll_context = realm->heap;
	count = 0;
	error = 0;
	for (;;) {
		/* Past the end nothing matches. */
		if (index > length) {
			if (moves)
				final = vm_value_int32(0);
			break;
		}

		/*
		 * Room for one more.  A string is shorter than VM_STRING_LENGTH_MAX
		 * (2^29), so there are fewer matches than that; the count's own
		 * limit is checked all the same.
		 */
		if (count == UINT32_MAX) {
			error = ENOMEM;
			break;
		}
		if (count == capacity) {
			if (capacity > SIZE_MAX / 2U / pairs / sizeof(*list)) {
				error = ENOMEM;
				break;
			}
			grown = realloc(list, capacity * 2U * pairs * sizeof(*list));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			list = grown;
			capacity *= 2U;
		}

		/* The match. */
		captures = list + (size_t)count * pairs;
		error = js_regexp_match(program, &input, index, captures, &matched);
		if (error != 0)
			break;

		/* No match: lastIndex back to 0 with g or y. */
		if (!matched) {
			if (moves)
				final = vm_value_int32(0);
			break;
		}

		/* A match: lastIndex after it with g or y; without g it is the only one. */
		count++;
		if (moves)
			final = vm_value_number((double)captures[1]);
		if (!global)
			break;

		/* An empty match moves on by one character. */
		index = captures[1];
		if (captures[1] == captures[0]) {
			index = regexp_advance(text, index, unicode);
			final = vm_value_number((double)index);
		}

		/* A long run of matches looks now and then whether the task was asked to end. */
		if ((count & 1023U) == 0U) {
			error = vm_heap_check_termination(realm->heap);
			if (error != 0)
				break;
		}
	}

	/* lastIndex as the generic steps leave it. */
	if (moves)
		regexp_plain_last_index_set(realm, regexp, final);
	if (error != 0) {
		free(list);
		/* The matcher's depth limit is a RangeError, thrown once lastIndex is written (it makes a cell). */
		if (error == E2BIG)
			error = vm_throw_range_error(realm, "Maximum call stack size exceeded in a regular expression");
		return error;
	}

	/* The last of them is the one RegExp.$1 and the others tell of. */
	if (count != 0)
		regexp_note(realm, string, program, list + (size_t)(count - 1U) * pairs);

	/* Succeeded: the matches. */
	spans->data = list;
	spans->count = count;
	return 0;
}

/*
 * @@replace from the matcher's own matches (regexp_replace_plain said it
 * may): the same replacements as the generic steps, without the result
 * arrays they read back.  The replacement is a function (functional
 * nonzero) or a string; a string without $ is each match's replacement as
 * it is.
 */
static int
regexp_replace_fast(
	struct vm_cover cover,
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value replace_value,
	int functional,
	vm_value *result)
{
	struct regexp_spans spans;
	struct vm_pin_vector pin;
	const struct js_regexp_program *program;
	struct regexp_state *state;
	const struct vm_text *text;
	struct wb_units out;
	const size_t *captures;
	vm_value *values;
	vm_value item;
	vm_value named;
	vm_value replaced;
	size_t filled;
	size_t pairs;
	size_t position;
	size_t next_source;
	size_t length;
	size_t index;
	uint32_t match;
	uint32_t capture;
	int substitutes;
	int has_names;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	values = NULL;
	filled = 0;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &named);
	vm_pin_argument(realm->heap, &replace_value);
	vm_pin_local(realm->heap, &replaced);
	vm_pin_argument(realm->heap, &string);
	vm_pin_vector(realm->heap, &pin, &values, &filled);

	/* The matches, all found before any replacement runs. */
	state = regexp_state_of(regexp);
	error = regexp_program(realm->heap, state, &program);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	spans.data = NULL;
	spans.count = 0;
	error = regexp_replace_matches(realm, regexp, program, string, &spans);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* No match leaves the string as it is. */
	if (spans.count == 0) {
		free(spans.data);
		*result = string;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A replacement string needs the captures only for its $ patterns. */
	substitutes = 1;
	if (!functional) {
		text = vm_text_of(replace_value);
		length = vm_text_length(text);
		substitutes = 0;
		for (index = 0; index < length && !substitutes; index++)
			substitutes = vm_text_at(text, index) == '$';
	}

	/*
	 * The values of one match (the captures, the position, the string and the
	 * groups), pinned while they are made.  The first holds the state: a
	 * replacement function may compile the regular expression again, which
	 * replaces its state, so the original one (whose program the groups'
	 * names are read from) is held to the end.  The path without
	 * substitutes does not read the program after the matches (the groups
	 * are made only with substitutes), so it needs no state held.
	 */
	pairs = (size_t)js_regexp_capture_count(program) * 2U;
	if (substitutes) {
		values = malloc((pairs / 2U + 4U) * sizeof(*values));
		if (values == NULL) {
			free(spans.data);
			return vm_pin_return(realm->heap, mark, ENOMEM);
		}
		values[0] = vm_value_cell(state);
		filled = 1;
	}

	/* Each match's replacement joins the text between the matches. */
	has_names = js_regexp_has_names(program);
	wb_units_init(&out);
	next_source = 0;
	for (match = 0; match < spans.count && error == 0; match++) {
		captures = spans.data + (size_t)match * pairs;
		position = captures[0];
		replaced = VM_VALUE_UNDEFINED;
		if (!functional)
			replaced = replace_value;
		if (substitutes) {
			/* The match and its captures (strings or undefined), after the state. */
			filled = 1;
			for (capture = 0; capture < pairs / 2U; capture++) {
				item = VM_VALUE_UNDEFINED;
				if (captures[capture * 2U] != JS_REGEXP_UNSET) {
					error = regexp_slice(realm, string, captures[capture * 2U], captures[capture * 2U + 1U],
					    &item);
					if (error != 0)
						break;
				}
				values[filled] = item;
				filled++;
			}

			/* The named captures. */
			named = VM_VALUE_UNDEFINED;
			if (error == 0 && has_names)
				error = regexp_groups(realm, program, values + 1, &named);
			if (error != 0)
				break;

			/* A function is called with the match, the captures, the position, the string (and the groups). */
			if (functional) {
				values[filled] = vm_value_number((double)position);
				filled++;
				values[filled] = string;
				filled++;
				if (named != VM_VALUE_UNDEFINED) {
					values[filled] = named;
					filled++;
				}
				error = vm_function_call_covered(cover, realm, &replace_value, &vm_undefined_slot, values + 1, (unsigned)(filled - 1U),
				    &replaced);
				if (error == 0)
					error = vm_value_to_string(realm, replaced, &replaced);
				if (error != 0)
					break;
			} else {
				/* The substitution of the replacement string. */
				error = regexp_substitution(realm, values[1], string, position,
				    &values[2], (uint32_t)(pairs / 2U - 1U), named, replace_value, &replaced);
				if (error != 0)
					break;
			}
		}

		/* The text before the match, then its replacement. */
		if (position >= next_source) {
			error = regexp_append(&out, vm_text_of(string), next_source, position);
			if (error == 0)
				error = regexp_append_room(realm, &out, replaced, 0, UINT32_MAX);
			if (error != 0)
				break;
			next_source = captures[1];
		}
	}

	/* The text after the last replaced match. */
	filled = 0;
	free(values);
	free(spans.data);
	length = vm_text_length(vm_text_of(string));
	if (error == 0 && next_source < length)
		error = regexp_append(&out, vm_text_of(string), next_source, length);
	if (error == 0)
		error = regexp_units_value(realm, &out, result);
	wb_units_release(&out);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the replaced string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a match's groups: an object without a prototype of the named captures' values (captures has each capture's). */
static int
regexp_groups(
	struct vm_realm *realm,
	const struct js_regexp_program *program,
	const vm_value *captures,
	vm_value *result)
{
	vm_value groups;
	struct vm_string *name_atom;
	const uint16_t *name;
	vm_key key;
	size_t name_length;
	uint32_t count;
	uint32_t capture;
	int named;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &groups);

	/* The object, then each name's capture. */
	groups = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (groups == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	count = js_regexp_capture_count(program);
	for (capture = 1; capture < count; capture++) {
		named = js_regexp_capture_name(program, capture, &name, &name_length);
		if (!named)
			continue;
		name_atom = vm_atom_from_units(realm->heap, name, name_length);
		if (name_atom == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		error = vm_key_from_text(realm->heap, vm_text_of_string(name_atom), &key);
		if (error == 0)
			error = regexp_define_group(realm, vm_object_of(groups), key, captures[capture]);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the groups. */
	*result = groups;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Runs the matcher once from a position (the caller turns E2BIG into its RangeError). */
static int
regexp_match_at(
	struct vm_realm *realm,
	const struct js_regexp_program *program,
	const struct vm_text *text,
	size_t start,
	size_t *captures,
	int *matched)
{
	struct js_regexp_input input;

	regexp_input(text, &input);
	input.poll = regexp_poll;
	input.poll_context = realm->heap;
	return js_regexp_match(program, &input, start, captures, matched);
}

/* Gives room for one match's capture pairs: local when they fit, allocated otherwise (the caller frees that). */
static int
regexp_captures_get(
	const struct js_regexp_program *program,
	size_t *local,
	size_t **captures)
{
	size_t pairs;

	pairs = (size_t)js_regexp_capture_count(program) * 2U;
	if (pairs <= REGEXP_LOCAL_SPANS) {
		*captures = local;
		return 0;
	}
	*captures = malloc(pairs * sizeof(**captures));
	if (*captures == NULL)
		return ENOMEM;
	return 0;
}

/*
 * One match of the built-in exec (RegExpBuiltinExec) without its result:
 * from lastIndex with g or y, which the match moves or resets, from 0
 * otherwise.  No cell is made before lastIndex is written.
 */
static int
regexp_match_once(
	struct vm_realm *realm,
	vm_value regexp,
	const struct js_regexp_program *program,
	vm_value string,
	size_t *captures,
	int *matched)
{
	const struct vm_text *text;
	vm_value last_index;
	vm_value final;
	double start;
	unsigned flags;
	int moves;
	int error;

	/* lastIndex, used only with g or y. */
	*matched = 0;
	last_index = regexp_plain_last_index_get(realm, regexp);
	start = regexp_number_to_length(vm_value_as_number(last_index));
	flags = js_regexp_flags(program);
	moves = (flags & (JS_REGEXP_GLOBAL | JS_REGEXP_STICKY)) != 0;
	if (!moves)
		start = 0.0;

	/* The match; past the end nothing matches. */
	text = vm_text_of(string);
	if (start <= (double)vm_text_length(text)) {
		error = regexp_match_at(realm, program, text, (size_t)start, captures, matched);
		if (error == E2BIG) {
			error = vm_throw_range_error(realm, "Maximum call stack size exceeded in a regular expression");
			return error;
		}
		if (error != 0)
			return error;
	}

	/* The match RegExp.$1 and the others tell of. */
	if (*matched)
		regexp_note(realm, string, program, captures);

	/* lastIndex after the match with g or y, or back to 0. */
	if (moves) {
		final = vm_value_int32(0);
		if (*matched)
			final = vm_value_number((double)captures[1]);
		regexp_plain_last_index_set(realm, regexp, final);
	}

	/* Succeeded. */
	return 0;
}

/* @@match from the matcher's own matches (regexp_replace_plain said it may). */
static int
regexp_match_fast(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	struct regexp_spans spans;
	const struct js_regexp_program *program;
	size_t local[REGEXP_LOCAL_SPANS];
	size_t *captures;
	vm_value list;
	vm_value part;
	size_t pairs;
	uint32_t match;
	int matched;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &part);
	vm_pin_argument(realm->heap, &string);

	/* Without g: the one match's result array. */
	error = regexp_program(realm->heap, regexp_state_of(regexp), &program);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if ((js_regexp_flags(program) & JS_REGEXP_GLOBAL) == 0) {
		error = regexp_captures_get(program, local, &captures);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		error = regexp_match_once(realm, regexp, program, string, captures, &matched);
		*result = VM_VALUE_NULL;
		if (error == 0 && matched)
			error = regexp_result(realm, program, string, captures, result);
		if (captures != local)
			free(captures);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* With g: every match from the start, as @@replace finds them. */
	spans.data = NULL;
	spans.count = 0;
	error = regexp_replace_matches(realm, regexp, program, string, &spans);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (spans.count == 0) {
		free(spans.data);
		*result = VM_VALUE_NULL;
		return vm_pin_return(realm->heap, mark, 0);
	}
	pairs = (size_t)js_regexp_capture_count(program) * 2U;
	error = js_builtin_array(realm, NULL, 0, &list);
	for (match = 0; match < spans.count && error == 0; match++) {
		error = regexp_slice(realm, string, spans.data[match * pairs], spans.data[match * pairs + 1U], &part);
		if (error == 0)
			error = regexp_push_value(realm, list, part);
	}
	free(spans.data);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	*result = list;
	return vm_pin_return(realm->heap, mark, 0);
}

/* @@search from the matcher itself: from 0, lastIndex left as it was (regexp_exec_plain said it may). */
static int
regexp_search_fast(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	const struct js_regexp_program *program;
	size_t local[REGEXP_LOCAL_SPANS];
	size_t *captures;
	vm_value last_index;
	int matched;
	int same;
	int error;

	/* The match from 0. */
	error = regexp_program(realm->heap, regexp_state_of(regexp), &program);
	if (error != 0)
		return error;
	error = regexp_captures_get(program, local, &captures);
	if (error != 0)
		return error;
	error = regexp_match_at(realm, program, vm_text_of(string), 0, captures, &matched);
	*result = vm_value_int32(-1);
	if (error == 0 && matched) {
		*result = vm_value_number((double)captures[0]);
		regexp_note(realm, string, program, captures);
	}
	if (captures != local)
		free(captures);

	/* An error in the match leaves lastIndex 0, as the generic steps' Set before it does. */
	if (error != 0) {
		last_index = regexp_plain_last_index_get(realm, regexp);
		same = vm_same_value(last_index, vm_value_int32(0));
		if (!same)
			regexp_plain_last_index_set(realm, regexp, vm_value_int32(0));
		if (error == E2BIG)
			error = vm_throw_range_error(realm, "Maximum call stack size exceeded in a regular expression");
		return error;
	}
	return 0;
}

/*
 * Tells whether @@split may find its splits with the regular expression's
 * own matcher: the species is RegExp, so the splitter would be RegExp's
 * copy of the same pattern with y; reading flags, IsRegExp's @@match and
 * the splitter's exec run only built-ins; and the limit is undefined or a
 * number, so converting it runs nothing.
 */
static int
regexp_split_plain(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value constructor,
	vm_value limit)
{
	struct vm_object *prototype;
	int plain;

	if (!vm_same_object(constructor, vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP])))
		return 0;
	if (limit != VM_VALUE_UNDEFINED && !vm_value_is_number(limit))
		return 0;
	plain = regexp_flags_plain(realm, regexp);
	if (!plain)
		return 0;
	prototype = realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE];
	plain = regexp_method_is(realm, prototype, VM_COMMON_KEY_EXEC, regexp_exec);
	if (!plain)
		return 0;
	plain = regexp_method_key_is(prototype, vm_symbol_key(realm, VM_SYMBOL_MATCH), regexp_symbol_match_method);
	if (!plain)
		return 0;
	return 1;
}

/*
 * @@split with the matcher itself (regexp_split_plain said it may).  The
 * splitter's sticky match tried at each position from q finds what one
 * search from q finds, at the first position it matches; a sticky
 * expression is tried at each position.  One search shares one step budget
 * across all its positions, where the splitter has one per position: when
 * a search without y runs out of it, *generic tells the caller to take the
 * generic steps instead (nothing done here can be seen).
 */
static int
regexp_split_fast(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value limit,
	vm_value *result,
	int *generic)
{
	const struct js_regexp_program *program;
	size_t local[REGEXP_LOCAL_SPANS];
	size_t *captures;
	vm_value list;
	vm_value part;
	double most;
	uint32_t limit_integer;
	uint32_t count;
	uint32_t capture;
	uint32_t capture_count;
	uint32_t rounds;
	size_t size;
	size_t p;
	size_t q;
	size_t e;
	unsigned flags;
	int sticky;
	int unicode;
	int matched;
	size_t mark;
	int error;

	*generic = 0;
	error = regexp_program(realm->heap, regexp_state_of(regexp), &program);
	if (error != 0)
		return error;
	flags = js_regexp_flags(program);
	sticky = (flags & JS_REGEXP_STICKY) != 0;
	unicode = (flags & (JS_REGEXP_UNICODE | JS_REGEXP_UNICODE_SETS)) != 0;
	capture_count = js_regexp_capture_count(program);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &limit);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &part);
	vm_pin_argument(realm->heap, &string);

	/* The parts, and the limit. */
	error = js_builtin_array(realm, NULL, 0, &list);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	most = REGEXP_SPLIT_MAX;
	if (limit != VM_VALUE_UNDEFINED) {
		error = vm_to_uint32(realm, limit, &limit_integer);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		most = (double)limit_integer;
	}
	*result = list;
	if (most == 0.0)
		return vm_pin_return(realm->heap, mark, 0);

	error = regexp_captures_get(program, local, &captures);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* An empty string is one part unless the expression matches it. */
	size = vm_text_length(vm_text_of(string));
	if (size == 0) {
		error = regexp_match_at(realm, program, vm_text_of(string), 0, captures, &matched);
		if (error == 0 && matched)
			regexp_note(realm, string, program, captures);
		if (error == 0 && !matched)
			error = regexp_push_value(realm, list, string);
		goto done;
	}

	count = 0;
	p = 0;
	q = 0;
	rounds = 0;
	while (q < size) {
		/* A script can wait for the end of this loop: look for a request to stop now and then. */
		if ((++rounds & 1023U) == 0U) {
			error = vm_heap_check_termination(realm->heap);
			if (error != 0)
				goto done;
		}
		error = regexp_match_at(realm, program, vm_text_of(string), q, captures, &matched);
		if (error != 0)
			goto done;
		if (!matched) {
			if (!sticky)
				break;
			q = regexp_advance(vm_text_of(string), q, unicode);
			continue;
		}
		q = captures[0];
		if (q >= size)
			break;

		/* A match that splits (or is skipped as empty) is the latest one; one at the end is not kept. */
		regexp_note(realm, string, program, captures);
		e = captures[1];
		if (e > size)
			e = size;
		if (e == p) {
			q = regexp_advance(vm_text_of(string), q, unicode);
			continue;
		}
		error = regexp_slice(realm, string, p, q, &part);
		if (error == 0)
			error = regexp_push_value(realm, list, part);
		if (error != 0)
			goto done;
		count++;
		if ((double)count == most)
			goto done;
		p = e;
		for (capture = 1; capture < capture_count; capture++) {
			part = VM_VALUE_UNDEFINED;
			if (captures[capture * 2U] != JS_REGEXP_UNSET)
				error = regexp_slice(realm, string, captures[capture * 2U], captures[capture * 2U + 1U], &part);
			if (error == 0)
				error = regexp_push_value(realm, list, part);
			if (error != 0)
				goto done;
			count++;
			if ((double)count == most)
				goto done;
		}
		q = p;
	}
	error = regexp_slice(realm, string, p, size, &part);
	if (error == 0)
		error = regexp_push_value(realm, list, part);
done:
	if (captures != local)
		free(captures);
	if (error == E2BIG && !sticky) {
		*generic = 1;
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (error == E2BIG)
		error = vm_throw_range_error(realm, "Maximum call stack size exceeded in a regular expression");
	return vm_pin_return(realm->heap, mark, error);
}

/*
 * Defines a named capture's value in a groups object.  Of the groups that
 * share a name, the one that took part in the match gives the value: an
 * unmatched one leaves a value already there, at the name's first place.
 */
static int
regexp_define_group(
	struct vm_realm *realm,
	struct vm_object *groups,
	vm_value key,
	vm_value value)
{
	struct vm_property property;
	int found;

	/* An unmatched group after another of its name changes nothing. */
	if (value == VM_VALUE_UNDEFINED) {
		found = vm_object_get_own_ordinary(groups, key, &property);
		if (found != 0)
			return 0;
	}

	/* The value, by the name. */
	return vm_object_define(realm->heap, groups, key, value, VM_PROPERTY_DEFAULT);
}

/*
 * Finds where a regular expression first matches a string
 * (RegExp.prototype[@@search]), from the start whatever its lastIndex
 * (which is put back): the index, or -1.
 */
int
js_regexp_symbol_search(
	struct vm_realm *realm,
	vm_value regexp,
	struct vm_string *string,
	vm_value *result)
{
	int error;

	/* Runs the search algorithm over the fixed string as a value. */
	error = regexp_symbol_search(realm, regexp, vm_value_cell(string), result);
	if (error != 0)
		return error;

	/* Succeeded: the index. */
	return 0;
}

/* Finds where a regular expression first matches a string value (RegExp.prototype[@@search]). */
static int
regexp_symbol_search(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	vm_value previous;
	vm_value current;
	vm_value found;
	int same;
	size_t mark;
	int error;

	/* Where exec and lastIndex are the built-in ones, the match comes from the matcher itself. */
	if (regexp_exec_plain(realm, regexp)) {
		error = regexp_search_fast(realm, regexp, string, result);
		if (error != 0)
			return error;

		/* Succeeded: the fast search index. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &current);
	vm_pin_local(realm->heap, &found);
	vm_pin_local(realm->heap, &previous);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &string);

	/* lastIndex 0 for the search. */
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &previous);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	same = vm_same_value(previous, vm_value_int32(0));
	if (!same) {
		error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The match. */
	error = regexp_exec_generic(realm, regexp, string, &found);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* lastIndex as it was. */
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &current);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	same = vm_same_value(current, previous);
	if (!same) {
		error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, previous);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* No match is -1. */
	if (found == VM_VALUE_NULL) {
		*result = vm_value_int32(-1);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Succeeded: the match's index. */
	error = vm_get(realm, found, vm_common_key_get(realm->heap, VM_COMMON_KEY_INDEX), result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Splits a string at a regular expression's matches
 * (RegExp.prototype[@@split]): a sticky copy of it, made by its species
 * constructor, is tried at each position; an empty match at the last split does not split; the
 * captures join the parts; at most limit parts.
 */
int
js_regexp_symbol_split(
	struct vm_realm *realm,
	vm_value regexp,
	struct vm_string *string,
	vm_value limit,
	vm_value *result)
{
	int error;

	/* Runs the split algorithm over the fixed string as a value. */
	error = regexp_symbol_split(realm, regexp, vm_value_cell(string), limit, result);
	if (error != 0)
		return error;

	/* Succeeded: the parts. */
	return 0;
}

/* Splits a string value at a regular expression's matches (RegExp.prototype[@@split]). */
static int
regexp_symbol_split(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value limit,
	vm_value *result)
{
	struct wb_units sticky_flags;
	vm_value arguments[2];
	vm_value constructor;
	vm_value splitter;
	vm_value flags_value;
	vm_value list;
	vm_value found;
	vm_value value;
	vm_value part;
	double number;
	double most;
	uint32_t count;
	uint32_t length;
	uint32_t capture;
	uint32_t limit_integer;
	size_t size;
	size_t p;
	size_t q;
	size_t e;
	unsigned flags;
	int unicode;
	int has_sticky;
	int generic;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &flags_value);
	vm_pin_local(realm->heap, &found);
	vm_pin_argument(realm->heap, &limit);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &part);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_local(realm->heap, &splitter);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &value);

	/* The splitter: the species constructor's copy with the same flags and y. */
	error = regexp_species(realm, regexp, &constructor);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/*
	 * Where the copy would be RegExp's own and nothing a script gave runs,
	 * the matcher finds the splits itself, unless it runs out of steps.
	 */
	if (regexp_split_plain(realm, regexp, constructor, limit)) {
		error = regexp_split_fast(realm, regexp, string, limit, result, &generic);
		if (error != 0 || !generic)
			return vm_pin_return(realm->heap, mark, error);
	}
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_FLAGS, &flags_value);
	if (error == 0)
		error = vm_value_to_string(realm, flags_value, &flags_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	wb_units_init(&sticky_flags);
	error = vm_text_append_units(vm_text_of(flags_value), &sticky_flags);
	has_sticky = 0;
	flags = 0;
	for (count = 0; count < sticky_flags.length; count++) {
		if (sticky_flags.data[count] == 'y')
			has_sticky = 1;
		if (sticky_flags.data[count] == 'u' || sticky_flags.data[count] == 'v')
			flags |= JS_REGEXP_UNICODE;
	}

	/* u makes a surrogate pair one step. */
	unicode = (flags & JS_REGEXP_UNICODE) != 0;
	if (error == 0 && !has_sticky)
		error = wb_units_append_code_point(&sticky_flags, 'y');
	if (error == 0)
		error = regexp_units_value(realm, &sticky_flags, &flags_value);
	wb_units_release(&sticky_flags);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	arguments[0] = regexp;
	arguments[1] = flags_value;
	error = vm_construct(realm, constructor, arguments, 2, constructor, &splitter);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The limit (2^32 - 1 parts without one). */
	error = js_builtin_array(realm, NULL, 0, &list);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	most = REGEXP_SPLIT_MAX;
	if (limit != VM_VALUE_UNDEFINED) {
		error = vm_to_uint32(realm, limit, &limit_integer);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		most = (double)limit_integer;
	}

	/* A limit of 0 is no parts. */
	if (most == 0.0) {
		*result = list;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* An empty string is one part unless the expression matches it. */
	size = vm_text_length(vm_text_of(string));
	if (size == 0) {
		error = regexp_exec_generic(realm, splitter, string, &found);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (found == VM_VALUE_NULL)
			error = regexp_push_value(realm, list, string);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		*result = list;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A match at each position q from the last split p. */
	count = 0;
	p = 0;
	q = 0;
	while (q < size) {
		error = regexp_set_key(realm, splitter, VM_COMMON_KEY_LAST_INDEX, vm_value_number((double)q));
		if (error == 0)
			error = regexp_exec_generic(realm, splitter, string, &found);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (found == VM_VALUE_NULL) {
			q = regexp_advance(vm_text_of(string), q, unicode);
			continue;
		}

		/* Where the match ended; one that ends at the last split does not split. */
		error = regexp_get_key(realm, splitter, VM_COMMON_KEY_LAST_INDEX, &value);
		if (error == 0)
			error = regexp_to_length(realm, value, &number);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		e = (size_t)fmin(number, (double)size);
		if (e == p) {
			q = regexp_advance(vm_text_of(string), q, unicode);
			continue;
		}

		/* The part before the match, then the captures. */
		error = regexp_slice(realm, string, p, q, &part);
		if (error == 0)
			error = regexp_push_value(realm, list, part);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		count++;
		if ((double)count == most) {
			*result = list;
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* The next part starts after the match. */
		p = e;
		error = js_builtin_length(realm, found, &length);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		for (capture = 1; capture < length; capture++) {
			error = vm_get(realm, found, vm_value_int32((int32_t)capture), &value);
			if (error == 0)
				error = regexp_push_value(realm, list, value);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
			count++;
			if ((double)count == most) {
				*result = list;
				return vm_pin_return(realm->heap, mark, 0);
			}
		}

		/* The search goes on from the match's end. */
		q = p;
	}

	/* The rest is the last part. */
	error = regexp_slice(realm, string, p, size, &part);
	if (error == 0)
		error = regexp_push_value(realm, list, part);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the parts. */
	*result = list;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Expands a replacement string's $ patterns for one match whose captures
 * follow the match in an array of the engine's own.  The expansion reads the
 * named captures, which may run a script, so it is given a copy of them.
 */
static int
regexp_substitute_array(
	struct vm_realm *realm,
	vm_value matched,
	vm_value string,
	size_t position,
	vm_value array,
	vm_value named,
	vm_value replacement,
	vm_value *result)
{
	struct vm_pin_vector pin;
	const struct vm_object *object;
	vm_value *values;
	size_t filled;
	uint32_t count;
	size_t mark;
	int error;

	/* The match and its captures. */
	object = vm_object_of(array);
	count = object->length;
	values = malloc((size_t)count * sizeof(*values));
	if (values == NULL)
		return ENOMEM;
	memcpy(values, vm_object_elements(object), (size_t)count * sizeof(*values));
	filled = (size_t)count;

	/* The collector keeps the copies while the expansion runs. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_vector(realm->heap, &pin, &values, &filled);

	/* The expansion. */
	error = regexp_substitution(realm, matched, string, position, values + 1, count - 1U, named, replacement, result);
	filled = 0;
	free(values);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the substitution. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Expands a replacement string's $ patterns for one match
 * (GetSubstitution): $$, $&, $`, $', $n and $nn (the captures, strings or
 * undefined), and $<name> (the named captures' object, or undefined).
 */
int
js_regexp_substitution(
	struct vm_realm *realm,
	struct vm_string *matched,
	struct vm_string *string,
	size_t position,
	const vm_value *captures,
	uint32_t capture_count,
	vm_value named,
	struct vm_string *replacement,
	vm_value *result)
{
	int error;

	/* Runs the substitution over the fixed strings as values. */
	error = regexp_substitution(realm, vm_value_cell(matched), vm_value_cell(string), position,
	    captures, capture_count, named, vm_value_cell(replacement), result);
	if (error != 0)
		return error;

	/* Succeeded: the substitution. */
	return 0;
}

/* Expands a replacement string value's $ patterns for one match (GetSubstitution). */
static int
regexp_substitution(
	struct vm_realm *realm,
	vm_value matched,
	vm_value string,
	size_t position,
	const vm_value *captures,
	uint32_t capture_count,
	vm_value named,
	vm_value replacement,
	vm_value *result)
{
	struct wb_units out;
	const struct vm_text *replacement_text;
	vm_key key;
	vm_value value;
	size_t index;
	size_t length;
	size_t tail;
	size_t close;
	uint32_t number;
	uint32_t two;
	size_t digits;
	uint16_t unit;
	uint16_t next;
	uint16_t second;
	uint16_t found;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &matched);
	vm_pin_argument(realm->heap, &named);
	vm_pin_argument(realm->heap, &replacement);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &value);

	/* Each unit or $ pattern of the replacement. */
	wb_units_init(&out);
	length = vm_text_length(vm_text_of(replacement));
	error = 0;
	for (index = 0; index < length && error == 0; index++) {
		replacement_text = vm_text_of(replacement);
		unit = vm_text_at(replacement_text, index);
		next = 0;
		if (index + 1U < length)
			next = vm_text_at(replacement_text, index + 1U);
		if (unit != '$' || index + 1U >= length) {
			error = regexp_append_unit(realm, &out, unit);
			continue;
		}

		/* What follows the $. */
		switch (next) {
		case '$':
			error = regexp_append_unit(realm, &out, unit);
			index++;
			break;
		case '&':
			error = regexp_append_room(realm, &out, matched, 0, UINT32_MAX);
			index++;
			break;
		case '`':
			error = regexp_append_room(realm, &out, string, 0, position);
			index++;
			break;
		case '\'':
			tail = position + vm_text_length(vm_text_of(matched));
			if (tail < vm_text_length(vm_text_of(string)))
				error = regexp_append_room(realm, &out, string, tail, UINT32_MAX);
			index++;
			break;
		case '<':
			/* $<name> with named captures and a >; literal otherwise. */
			close = index + 2U;
			while (close < length) {
				found = vm_text_at(replacement_text, close);
				if (found == '>')
					break;
				close++;
			}

			/* Without named captures or a >, the $ is literal. */
			if (named == VM_VALUE_UNDEFINED || close >= length) {
				error = regexp_append_unit(realm, &out, unit);
				break;
			}

			/* The name between < and >. */
			error = regexp_slice(realm, replacement, index + 2U, close, &value);
			if (error == 0)
				error = vm_key_from_text(realm->heap, vm_text_of(value), &key);

			/* The capture of that name. */
			if (error == 0)
				error = vm_get(realm, named, key, &value);
			if (error == 0 && value != VM_VALUE_UNDEFINED) {
				error = vm_value_to_string(realm, value, &value);
				if (error == 0)
					error = regexp_append_room(realm, &out, value, 0, UINT32_MAX);
			}

			/* The pattern ends at the >. */
			index = close;
			break;
		default:
			/* $n or $nn: two digits unless they name no capture, then one; the $ is literal when neither does. */
			if (next < '0' || next > '9') {
				error = regexp_append_unit(realm, &out, unit);
				break;
			}

			/* The first digit's capture. */
			number = (uint32_t)(next - '0');
			digits = 1;
			second = 0;
			if (index + 2U < length)
				second = vm_text_at(replacement_text, index + 2U);
			if (second >= '0' && second <= '9') {
				two = number * 10U + (uint32_t)(second - '0');
				if (two <= capture_count) {
					number = two;
					digits = 2;
				}
			}

			/* A capture that does not exist leaves the $ literal. */
			if (number < 1U || number > capture_count) {
				error = regexp_append_unit(realm, &out, unit);
				break;
			}

			/* The digits are taken; the capture's text joins (nothing for undefined). */
			index += digits;
			value = captures[number - 1U];
			if (value != VM_VALUE_UNDEFINED)
				error = regexp_append_room(realm, &out, value, 0, UINT32_MAX);

			break;
		}
	}

	/* The string. */
	if (error == 0)
		error = regexp_units_value(realm, &out, result);
	wb_units_release(&out);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the substitution. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Marks what a state cell refers to: its pattern and flags. */
static void
regexp_state_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct regexp_state *state;

	/* The two strings. */
	state = (struct regexp_state *)cell;
	if (state->source != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, state->source);
	if (state->flags != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, state->flags);
}

#if VM_HEAP_NEW
/* Frees a dead state body's compiled program. */
static void
regexp_state_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct regexp_state *state;

	/* Releases the compiled matcher program owned outside the heap and returns its accounted bytes. */
	state = (struct regexp_state *)native;
	js_regexp_free(state->program);
	state->program = NULL;
	if (state->tracked_bytes != 0U) {
		vm_heap_external(heap, -(ptrdiff_t)state->tracked_bytes);
		state->tracked_bytes = 0U;
	}
}

/* Reports the external bytes held by a compiled regular expression state. */
static size_t
regexp_state_external(
	const struct vm_native *native)
{
	const struct regexp_state *state;

	state = (const struct regexp_state *)native;
	return state->tracked_bytes;
}
#else
/* Frees a dead state cell's program. */
static void
regexp_state_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct regexp_state *state;

	/* The program is outside the heap. */
	state = (struct regexp_state *)cell;
	js_regexp_free(state->program);
	state->program = NULL;
	if (state->tracked_bytes != 0U) {
		vm_heap_external(heap, -(ptrdiff_t)state->tracked_bytes);
		state->tracked_bytes = 0U;
	}
}
#endif

/*
 * RegExp called as a function: a regular expression (IsRegExp) given
 * without flags whose constructor is RegExp is returned as it is; anything
 * else makes a new one from the pattern's source and flags.
 */
static int
regexp_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value callee;
	vm_value pattern;
	vm_value flags;
	vm_value constructor;
	int is_regexp;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &flags);
	vm_pin_local(realm->heap, &pattern);

	/* The function itself is new.target. */
	(void)this_value;
	callee = vm_value_cell(js_builtin_callee(realm));
	pattern = js_argument(args, count, 0);
	flags = js_argument(args, count, 1);
	error = js_regexp_is_regexp(realm, pattern, &is_regexp);
	if (error != 0)
		return error;
	if (is_regexp && flags == VM_VALUE_UNDEFINED) {
		error = regexp_get(realm, pattern, "constructor", &constructor);
		if (error != 0)
			return error;
		if (vm_same_object(constructor, callee)) {
			*result = pattern;
			return 0;
		}
	}

	/* A new regular expression. */
	error = regexp_pattern_flags(realm, &pattern, &flags, is_regexp);
	if (error == 0)
		error = regexp_make(realm, callee, pattern, flags, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the regular expression. */
	return 0;
}

/* new RegExp(pattern, flags). */
static int
regexp_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value new_target;
	vm_value pattern;
	vm_value flags;
	int is_regexp;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &flags);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &pattern);

	/* The pattern and flags (a regular expression gives its own), then the object from new.target's prototype. */
	(void)this_value;
	new_target = realm->new_target;
	pattern = js_argument(args, count, 0);
	flags = js_argument(args, count, 1);
	error = js_regexp_is_regexp(realm, pattern, &is_regexp);
	if (error == 0)
		error = regexp_pattern_flags(realm, &pattern, &flags, is_regexp);
	if (error == 0)
		error = regexp_make(realm, new_target, pattern, flags, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the regular expression. */
	return 0;
}

/* RegExp.prototype.exec(string): the match's result array, or null. */
static int
regexp_exec(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct regexp_state *state;
	vm_value string;
	int error;

	/* this must be a regular expression. */
	state = regexp_state_of(this_value);
	if (state == NULL) {
		error = vm_throw_type_error(realm, "RegExp.prototype.exec called on incompatible receiver");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string, then the match. */
	error = vm_value_to_string(realm, js_argument(args, count, 0), &string);
	if (error == 0)
		error = regexp_builtin_exec(realm, this_value, string, result);
	if (error != 0)
		return error;

	/* Succeeded: the result. */
	return 0;
}

/* RegExp.prototype.test(string): whether exec finds a match. */
static int
regexp_test(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct js_regexp_program *program;
	struct regexp_state *state;
	size_t local[REGEXP_LOCAL_SPANS];
	size_t *captures;
	vm_value found;
	vm_value string;
	int is_object;
	int matched;
	int error;

	/* this must be an object. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		error = vm_throw_type_error(realm, "RegExp.prototype.test called on incompatible receiver");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &found);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string. */
	error = vm_value_to_string(realm, js_argument(args, count, 0), &string);
	if (error != 0)
		return error;

	/* Where exec and lastIndex are the built-in ones, the matcher answers without the result array. */
	if (regexp_exec_plain(realm, this_value)) {
		state = regexp_state_of(this_value);
		error = regexp_program(realm->heap, state, &program);
		if (error != 0)
			return error;
		error = regexp_captures_get(program, local, &captures);
		if (error != 0)
			return error;
		error = regexp_match_once(realm, this_value, program, string, captures, &matched);
		if (captures != local)
			free(captures);
		if (error != 0)
			return error;
		*result = vm_value_boolean(matched);
		return 0;
	}

	/* The match through exec. */
	error = regexp_exec_generic(realm, this_value, string, &found);
	if (error != 0)
		return error;

	/* Succeeded: whether there was one. */
	*result = vm_value_boolean(found != VM_VALUE_NULL);
	return 0;
}

/* RegExp.prototype.toString(): / source / flags. */
static int
regexp_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_units out;
	vm_value source;
	vm_value flags;
	uint16_t slash;
	int is_object;
	int error;

	/* this must be an object. */
	(void)args;
	(void)count;
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		error = vm_throw_type_error(realm, "RegExp.prototype.toString called on incompatible receiver");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &flags);
	vm_pin_local(realm->heap, &source);
	vm_pin_argument(realm->heap, &this_value);

	/* Its source and flags as strings. */
	error = regexp_get_string(realm, this_value, "source", &source);
	if (error == 0)
		error = regexp_get_string(realm, this_value, "flags", &flags);
	if (error != 0)
		return error;

	/* Between slashes. */
	wb_units_init(&out);
	slash = '/';
	error = wb_units_append(&out, &slash, 1);
	if (error == 0)
		error = regexp_append(&out, vm_text_of(source), 0, UINT32_MAX);
	if (error == 0)
		error = wb_units_append(&out, &slash, 1);
	if (error == 0)
		error = regexp_append(&out, vm_text_of(flags), 0, UINT32_MAX);
	if (error == 0)
		error = regexp_units_value(realm, &out, result);
	wb_units_release(&out);
	if (error != 0)
		return error;

	/* Succeeded: the text. */
	return 0;
}

/* RegExp.prototype.compile(pattern, flags) (Annex B): this remade from a new pattern. */
static int
regexp_compile_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct regexp_state *state;
	struct regexp_state *other;
	vm_value pattern;
	vm_value flags;
	int error;

	/* this must be a regular expression. */
	state = regexp_state_of(this_value);
	if (state == NULL) {
		error = vm_throw_type_error(realm, "RegExp.prototype.compile called on incompatible receiver");
		return error;
	}

	/* A regular expression gives its pattern and flags (and no flags may be given with it). */
	pattern = js_argument(args, count, 0);
	flags = js_argument(args, count, 1);
	other = regexp_state_of(pattern);
	if (other != NULL) {
		if (flags != VM_VALUE_UNDEFINED) {
			error = vm_throw_type_error(realm, "RegExp.prototype.compile takes no flags when its pattern is a RegExp");
			return error;
		}

		/* The regular expression's own pattern and flags. */
		pattern = vm_value_cell(other->source);
		flags = vm_value_cell(other->flags);
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* The object remade. */
	error = regexp_initialize(realm, vm_object_of(this_value), pattern, flags, 0);
	if (error != 0)
		return error;

	/* Succeeded: this. */
	*result = this_value;
	return 0;
}

/* get RegExp.prototype.flags: the letters of the flags that are on, in order. */
static int
regexp_get_flags(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct regexp_flag *flag;
	char letters[16];
	size_t length;
	vm_value value;
	int is_object;
	int on;
	int error;

	/* this must be an object. */
	(void)args;
	(void)count;
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		error = vm_throw_type_error(realm, "RegExp.prototype.flags getter called on non-object");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &value);

	/* Each flag's getter, in order. */
	length = 0;
	for (flag = regexp_flags; flag->name != NULL; flag++) {
		error = regexp_get_key(realm, this_value, flag->key, &value);
		if (error != 0)
			return error;
		on = vm_to_boolean(value);
		if (on) {
			letters[length] = flag->letter;
			length++;
		}
	}

	/* Succeeded: the letters. */
	error = vm_string_new_latin1(realm->heap, (const unsigned char *)letters, length, result);
	if (error != 0)
		return error;
	return 0;
}

/* get RegExp.prototype.source: the pattern, escaped so that it reads back between slashes. */
static int
regexp_get_source(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct regexp_state *state;
	vm_value prototype;
	int error;

	/* RegExp.prototype's is the empty pattern; anything else but a regular expression is refused. */
	(void)args;
	(void)count;
	state = regexp_state_of(this_value);
	prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE]);
	if (state == NULL) {
		if (vm_same_object(this_value, prototype)) {
			error = js_builtin_string(realm, "(?:)", result);
			return error;
		}

		/* Anything else is refused. */
		error = vm_throw_type_error(realm, "RegExp.prototype.source getter called on non-RegExp object");
		return error;
	}

	/* The escaped pattern. */
	error = regexp_escape_source(realm, state->source, result);
	if (error != 0)
		return error;

	/* Succeeded: the source. */
	return 0;
}

/* get RegExp.prototype.hasIndices. */
static int
regexp_get_has_indices(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_HAS_INDICES, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.global. */
static int
regexp_get_global(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_GLOBAL, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.ignoreCase. */
static int
regexp_get_ignore_case(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_IGNORE_CASE, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.multiline. */
static int
regexp_get_multiline(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_MULTILINE, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.dotAll. */
static int
regexp_get_dot_all(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_DOT_ALL, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.unicode. */
static int
regexp_get_unicode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_UNICODE, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.unicodeSets. */
static int
regexp_get_unicode_sets(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_UNICODE_SETS, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/* get RegExp.prototype.sticky. */
static int
regexp_get_sticky(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* The flag's value. */
	(void)args;
	(void)count;
	error = regexp_get_flag(realm, this_value, REGEXP_FLAG_STICKY, result);
	if (error != 0)
		return error;

	/* Succeeded: whether it is on. */
	return 0;
}

/*
 * Reads one flag of a regular expression for its getter: whether it is
 * on (undefined on RegExp.prototype itself; anything else is refused).
 */
static int
regexp_get_flag(
	struct vm_realm *realm,
	vm_value this_value,
	unsigned index,
	vm_value *result)
{
	const struct regexp_flag *flag;
	struct regexp_state *state;
	vm_value prototype;
	char message[96];
	unsigned flags;
	int error;

	/* A regular expression's flag; RegExp.prototype's is undefined; anything else is refused. */
	flag = &regexp_flags[index];
	state = regexp_state_of(this_value);
	prototype = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE]);
	if (state == NULL) {
		if (vm_same_object(this_value, prototype)) {
			*result = VM_VALUE_UNDEFINED;
			return 0;
		}

		/* Anything else is refused. */
		snprintf(message, sizeof(message), "RegExp.prototype.%s getter called on non-RegExp object", flag->name);
		error = vm_throw_type_error(realm, message);
		return error;
	}

	/* Succeeded: whether the flag is on. */
	flags = state->flag_bits;
	*result = vm_value_boolean((flags & flag->flag) != 0);
	return 0;
}

/* Finds a regular expression's state; NULL for anything else. */
static struct regexp_state *
regexp_state_of(
	vm_value value)
{
	struct vm_object *object;
#if VM_HEAP_NEW
	struct vm_cell *cell;
#endif
	int is_regexp;
	int initialized;

	/* An initialized RegExp object. */
	is_regexp = js_regexp_is(value);
	if (!is_regexp)
		return NULL;
	object = vm_object_of(value);
	initialized = vm_value_is_cell(object->internal);
	if (!initialized)
		return NULL;
#if VM_HEAP_NEW

	/* Confirms the internal cell is a shared regular expression state body. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &regexp_state_class.cell)
		return NULL;

	/* Succeeded: its state. */
	return (struct regexp_state *)cell;
#else

	/* Succeeded: its state. */
	return (struct regexp_state *)vm_value_as_cell(object->internal);
#endif
}

/*
 * Takes the pattern and flags a regular expression stands for
 * (RegExp(pattern, flags) steps 4 to 6): a RegExp object gives its own
 * source and its flags unless flags are given; another object that
 * IsRegExp finds gives its source property and, unless flags are given,
 * its flags property, in that order.
 */
static int
regexp_pattern_flags(
	struct vm_realm *realm,
	vm_value *pattern,
	vm_value *flags,
	int is_regexp)
{
	struct regexp_state *other;
	vm_value source;
	size_t mark;
	int error;

	/* A RegExp object's own pattern and flags. */
	other = regexp_state_of(*pattern);
	if (other != NULL) {
		if (*flags == VM_VALUE_UNDEFINED)
			*flags = vm_value_cell(other->flags);
		*pattern = vm_value_cell(other->source);
		return 0;
	}

	/* Anything else is used as it is unless IsRegExp. */
	if (!is_regexp)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &source);

	/* The source, then the flags unless given. */
	error = regexp_get(realm, *pattern, "source", &source);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (*flags == VM_VALUE_UNDEFINED) {
		error = regexp_get_key(realm, *pattern, VM_COMMON_KEY_FLAGS, flags);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}
	*pattern = source;

	/* Succeeded: the pattern and flags. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a regular expression with new.target's prototype: the pattern
 * compiled with the flags, lastIndex 0.  A checked pattern has been parsed
 * already (a literal's, by the parser), so its program is made when a match
 * first needs it.
 */
static int
regexp_make(
	struct vm_realm *realm,
	vm_value new_target,
	vm_value pattern,
	vm_value flags,
	int checked,
	vm_value *result)
{
	struct vm_object *prototype;
	vm_value object;
	vm_value key;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &flags);
	vm_pin_local(realm->heap, &object);
	vm_pin_argument(realm->heap, &pattern);

	/* The object, with lastIndex (writable, not enumerable, not configurable). */
	error = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE], &prototype);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	object = vm_value_cell(vm_object_create(realm->heap, prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(object)->kind = VM_KIND_REGEXP;
	vm_object_of(object)->internal = VM_VALUE_UNDEFINED;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LAST_INDEX);
	error = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_int32(0), VM_PROPERTY_WRITABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The pattern compiled. */
	error = regexp_initialize(realm, vm_object_of(object), pattern, flags, checked);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the regular expression. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a regular expression literal's new object (the interpreter's
 * hook): RegExpCreate with the realm's RegExp.  A state never changes once
 * it is made (compile gives the object a new one), so the state an earlier
 * evaluation of the literal made, when it has the same pattern and flags,
 * is shared, and the pattern is compiled once for each literal.
 */
static int
regexp_literal(
	struct vm_realm *realm,
	vm_value pattern,
	vm_value flags,
	vm_value *compiled,
	vm_value *result)
{
	struct regexp_state *state;
	vm_value object;
	vm_value constructor;
	vm_value key;
	int same;
	size_t mark;
	int error;

	/* The earlier state, when it is of the same pattern and flags (it may have been made from other strings of them). */
	state = NULL;
	if (*compiled != VM_VALUE_EMPTY) {
		state = (struct regexp_state *)vm_value_as_cell(*compiled);
		same = vm_text_equal(vm_text_of_string(state->source), vm_text_of(pattern));
		if (same)
			same = vm_text_equal(vm_text_of_string(state->flags), vm_text_of(flags));
		if (!same)
			state = NULL;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* None: the object made as new RegExp(pattern, flags) makes it, and its state is the one kept. */
	if (state == NULL) {
		constructor = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP]);
		error = regexp_make(realm, constructor, pattern, flags, 1, result);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		object = vm_value_cell(vm_object_of(*result));
		*compiled = vm_object_of(object)->internal;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The object from RegExp.prototype, with lastIndex 0 (writable, not enumerable, not configurable) and the state. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE]));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(object)->kind = VM_KIND_REGEXP;
	vm_write(realm->heap, vm_object_of(object), &vm_object_of(object)->internal, *compiled);
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LAST_INDEX);
	error = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_int32(0), VM_PROPERTY_WRITABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the regular expression. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Compiles a pattern and flags (undefined is empty) into an object's
 * state and sets its lastIndex to 0; a bad pattern or bad flags are a
 * SyntaxError.  A state never changes once it is made, so the realm keeps
 * the states compiled lately, and a string pattern and flags found there
 * share that state instead.  A checked pattern (one already parsed without
 * error) is not compiled here; regexp_program makes its program later.
 */
static int
regexp_initialize(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value pattern,
	vm_value flags,
	int checked)
{
	struct js_regexp_program *program;
	struct regexp_state *state;
	struct vm_string *source_fixed;
	struct vm_string *flags_fixed;
	struct wb_units pattern_units;
	struct wb_units flags_units;
	struct wb_buffer text;
	const char *message;
	const char *shown;
	char description[240];
	unsigned flag_bits;
	uint32_t hash;
	uint32_t slot;
	vm_value object_value;
	vm_value source_value;
	vm_value flags_value;
	size_t mark;
	int error;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The same pattern and flags compiled lately: the object shares the state, with lastIndex 0. */
	state = regexp_cache_find(realm, pattern, flags);
	if (state != NULL) {
		vm_write(realm->heap, object, &object->internal, vm_value_cell(state));
		error = regexp_set_key(realm, vm_value_cell(object), VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
		if (error != 0)
			return error;

		/* Succeeded: reused the cached state. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &flags);
	vm_pin_local(realm->heap, &flags_value);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);
	vm_pin_argument(realm->heap, &pattern);
	vm_pin_local(realm->heap, &source_value);

	/* The pattern and the flags as strings. */
	error = vm_string_new_latin1(realm->heap, NULL, 0, &source_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	flags_value = source_value;
	if (pattern != VM_VALUE_UNDEFINED) {
		error = vm_value_to_string(realm, pattern, &source_value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* undefined flags are none. */
	if (flags != VM_VALUE_UNDEFINED) {
		error = vm_value_to_string(realm, flags, &flags_value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The flags. */
	wb_units_init(&flags_units);
	error = vm_text_append_units(vm_text_of(flags_value), &flags_units);
	if (error == 0)
		error = js_regexp_parse_flags(flags_units.data, flags_units.length, &flag_bits);
	wb_units_release(&flags_units);
	if (error == ENOMEM)
		return vm_pin_return(realm->heap, mark, error);
	if (error != 0) {
		wb_buffer_init(&text);
		vm_text_to_utf8(vm_text_of(flags_value), &text);
		shown = "";
		if (text.data != NULL)
			shown = (const char *)text.data;
		snprintf(description, sizeof(description), "Unknown or repeated flag in '%.120s' for RegExp", shown);
		wb_buffer_release(&text);
		error = vm_throw_error(realm, VM_ERROR_SYNTAX, description);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The pattern compiled (a checked one waits for its first match). */
	program = NULL;
	message = NULL;
	error = 0;
	if (!checked) {
		wb_units_init(&pattern_units);
		error = vm_text_append_units(vm_text_of(source_value), &pattern_units);
		if (error == 0)
			error = js_regexp_compile(pattern_units.data, pattern_units.length, flag_bits, &program, &message);
		wb_units_release(&pattern_units);
	}
	if (error == ENOMEM)
		return vm_pin_return(realm->heap, mark, error);
	if (error != 0) {
		wb_buffer_init(&text);
		vm_text_to_utf8(vm_text_of(source_value), &text);
		shown = "";
		if (text.data != NULL)
			shown = (const char *)text.data;
		if (message == NULL)
			message = "syntax error";
		snprintf(description, sizeof(description), "The pattern /%.120s/ is not a valid RegExp: %s", shown, message);
		wb_buffer_release(&text);
		error = vm_throw_error(realm, VM_ERROR_SYNTAX, description);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The state keeps fixed strings so its pointers stay valid across collections. */
	source_fixed = vm_string_fix(realm->heap, source_value);
	if (source_fixed == NULL) {
		js_regexp_free(program);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	source_value = vm_value_cell(source_fixed);
	flags_fixed = vm_string_fix(realm->heap, flags_value);
	if (flags_fixed == NULL) {
		js_regexp_free(program);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	flags_value = vm_value_cell(flags_fixed);

#if VM_HEAP_NEW
	/* The shared native state holds the program (freed with the body). */
	state = (struct regexp_state *)vm_native_new(realm->heap, &regexp_state_class, sizeof(*state));
#else
	/* The state holds the program (freed with the cell). */
	state = vm_heap_alloc(realm->heap, &regexp_state_type, sizeof(*state));
#endif
	if (state == NULL) {
		js_regexp_free(program);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* The state keeps the pattern and flags as given. */
	state->source = source_fixed;
	state->flags = flags_fixed;
	state->program = program;
	state->tracked_bytes = 0U;
	state->flag_bits = flag_bits;
	object = vm_object_of(object_value);
	vm_write(realm->heap, object, &object->internal, vm_value_cell(state));
	if (program != NULL) {
		state->tracked_bytes = js_regexp_bytes(program);
		if (state->tracked_bytes != 0U)
			vm_heap_external(realm->heap, (ptrdiff_t)state->tracked_bytes);
	}

	/* The realm keeps the state in a slot of its hash's set, taken in turn (its stores take no barrier). */
	hash = vm_string_hash(source_fixed);
	slot = (hash % (VM_REGEXP_CACHE / REGEXP_CACHE_WAYS)) * REGEXP_CACHE_WAYS + realm->regexp_cache_next % REGEXP_CACHE_WAYS;
	realm->regexp_cache_next++;
	realm->regexp_cache[slot] = vm_value_cell(state);
	realm->regexp_cache_hash[slot] = hash;

	/* lastIndex starts at 0. */
	error = regexp_set_key(realm, object_value, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the object holds the compiled pattern. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Gives a state's program, made now from its source and flags when the
 * state was made without one (a checked pattern); the pattern parsed
 * without error then, so only running out of memory can fail here.
 */
static int
regexp_program(
	struct vm_heap *heap,
	struct regexp_state *state,
	const struct js_regexp_program **program)
{
	struct js_regexp_program *made;
	struct wb_units units;
	const char *message;
	int error;

	/* Made already. */
	if (state->program != NULL) {
		*program = state->program;
		return 0;
	}

	/* Compiled from the source. */
	wb_units_init(&units);
	error = vm_string_append_units(state->source, &units);
	if (error == 0)
		error = js_regexp_compile(units.data, units.length, state->flag_bits, &made, &message);
	wb_units_release(&units);
	if (error != 0)
		return ENOMEM;
	state->program = made;
	state->tracked_bytes = js_regexp_bytes(made);
	if (state->tracked_bytes != 0U)
		vm_heap_external(heap, (ptrdiff_t)state->tracked_bytes);
	*program = made;
	return 0;
}

/*
 * Finds the state the realm keeps for a string pattern and flags that are
 * a string or undefined (none); NULL for other values or when there is
 * none.
 */
static struct regexp_state *
regexp_cache_find(
	struct vm_realm *realm,
	vm_value pattern,
	vm_value flags)
{
	const struct vm_text *flags_text;
	const struct vm_text *source;
	struct regexp_state *state;
	uint32_t hash;
	uint32_t first;
	uint32_t index;
	int is_string;
	int equal;

	/* Only a string pattern, with string flags or none, is looked for. */
	is_string = vm_value_is_string(pattern);
	if (!is_string)
		return NULL;
	flags_text = NULL;
	if (flags != VM_VALUE_UNDEFINED) {
		is_string = vm_value_is_string(flags);
		if (!is_string)
			return NULL;
		flags_text = vm_text_of(flags);
	}

	/* A state of the hash's set with the same hash, pattern and flags (none are empty). */
	source = vm_text_of(pattern);
	hash = vm_text_hash(source);
	first = (hash % (VM_REGEXP_CACHE / REGEXP_CACHE_WAYS)) * REGEXP_CACHE_WAYS;
	for (index = first; index < first + REGEXP_CACHE_WAYS; index++) {
		if (realm->regexp_cache_hash[index] != hash || realm->regexp_cache[index] == VM_VALUE_EMPTY)
			continue;
		state = (struct regexp_state *)vm_value_as_cell(realm->regexp_cache[index]);
		equal = vm_text_equal(vm_text_of_string(state->source), source);
		if (!equal)
			continue;
		if (flags_text == NULL)
			equal = state->flags->length == 0;
		else
			equal = vm_text_equal(vm_text_of_string(state->flags), flags_text);
		if (equal)
			return state;
	}

	/* None is kept. */
	return NULL;
}

/*
 * Runs a regular expression's own matcher (RegExpBuiltinExec): from
 * lastIndex with g or y (which the match then moves, or resets when there
 * is none), from 0 otherwise; the result array, or null.
 */
static int
regexp_builtin_exec(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	const struct js_regexp_program *program;
	struct regexp_state *state;
	struct js_regexp_input input;
	size_t *captures;
	vm_value value;
	double last_index;
	unsigned flags;
	int moves;
	int matched;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &value);

	/* lastIndex, used only with g or y. */
	state = regexp_state_of(regexp);
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, &value);
	if (error == 0)
		error = regexp_to_length(realm, value, &last_index);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	flags = state->flag_bits;
	moves = 0;
	if ((flags & (JS_REGEXP_GLOBAL | JS_REGEXP_STICKY)) != 0)
		moves = 1;
	if (!moves)
		last_index = 0.0;

	/* Past the end nothing matches. */
	if (last_index > (double)vm_text_length(vm_text_of(string))) {
		if (moves) {
			error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}

		/* No match. */
		*result = VM_VALUE_NULL;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The match. */
	error = regexp_program(realm->heap, state, &program);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	captures = malloc((size_t)js_regexp_capture_count(program) * 2U * sizeof(*captures));
	if (captures == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	regexp_input(vm_text_of(string), &input);
	input.poll = regexp_poll;
	input.poll_context = realm->heap;
	error = js_regexp_match(program, &input, (size_t)last_index, captures, &matched);
	if (error == E2BIG) {
		free(captures);
		error = vm_throw_range_error(realm, "Maximum call stack size exceeded in a regular expression");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* Out of memory, or the task was asked to end. */
	if (error != 0) {
		free(captures);
		return vm_pin_return(realm->heap, mark, error);
	}

	/* No match: lastIndex back to 0 with g or y. */
	if (!matched) {
		free(captures);
		if (moves) {
			error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_int32(0));
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}

		/* No match. */
		*result = VM_VALUE_NULL;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The match RegExp.$1 and the others tell of, kept before lastIndex's write, which may run a script. */
	regexp_note(realm, string, program, captures);

	/* A match: lastIndex after it with g or y, and the result array. */
	error = 0;
	if (moves)
		error = regexp_set_key(realm, regexp, VM_COMMON_KEY_LAST_INDEX, vm_value_number((double)captures[1]));
	if (error == 0)
		error = regexp_result(realm, program, string, captures, result);
	free(captures);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a match's result array: the matched text and each capture (or
 * undefined), index, input, groups (an object without a prototype of the
 * named captures, or undefined), and under d the indices of each.
 */
static int
regexp_result(
	struct vm_realm *realm,
	const struct js_regexp_program *program,
	vm_value string,
	const size_t *captures,
	vm_value *result)
{
	vm_value array;
	vm_value groups;
	vm_value index_groups;
	struct vm_string *name_atom;
	const uint16_t *name;
	vm_value pair[2];
	vm_value array_value;
	vm_value indices;
	vm_value value;
	vm_key key;
	vm_value group_value;
	vm_value index_groups_value;
	size_t name_length;
	uint32_t count;
	uint32_t capture;
	int named;
	int has_indices;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &array_value);
	vm_pin_local(realm->heap, &group_value);
	vm_pin_local(realm->heap, &groups);
	groups = VM_VALUE_EMPTY;
	vm_pin_local(realm->heap, &index_groups);
	index_groups = VM_VALUE_EMPTY;
	vm_pin_local(realm->heap, &index_groups_value);
	vm_pin_local(realm->heap, &indices);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &value);

	/* The array of the match and the captures. */
	error = js_builtin_array(realm, NULL, 0, &array_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	array = vm_value_cell(vm_object_of(array_value));
	count = js_regexp_capture_count(program);
	for (capture = 0; capture < count; capture++) {
		value = VM_VALUE_UNDEFINED;
		if (captures[capture * 2U] != JS_REGEXP_UNSET) {
			error = regexp_slice(realm, string, captures[capture * 2U], captures[capture * 2U + 1U], &value);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}

		/* The capture joins the array. */
		error = regexp_push_value(realm, array_value, value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* index and input. */
	error = vm_object_define(realm->heap, vm_object_of(array), vm_common_key_get(realm->heap, VM_COMMON_KEY_INDEX),
	    vm_value_number((double)captures[0]), VM_PROPERTY_DEFAULT);
	if (error == 0)
		error = vm_object_define(realm->heap, vm_object_of(array), vm_common_key_get(realm->heap, VM_COMMON_KEY_INPUT),
		    string, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* groups: the named captures' values by name. */
	named = js_regexp_has_names(program);
	group_value = VM_VALUE_UNDEFINED;
	groups = VM_VALUE_EMPTY;
	if (named) {
		groups = vm_value_cell(vm_object_create(realm->heap, NULL));
		if (groups == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		group_value = groups;
		for (capture = 1; capture < count; capture++) {
			named = js_regexp_capture_name(program, capture, &name, &name_length);
			if (!named)
				continue;
			name_atom = vm_atom_from_units(realm->heap, name, name_length);
			if (name_atom == NULL)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			error = vm_key_from_text(realm->heap, vm_text_of_string(name_atom), &key);
			if (error == 0)
				error = vm_object_get(realm->heap, vm_object_of(array), vm_value_int32((int32_t)capture), &value);
			if (error == 0)
				error = regexp_define_group(realm, vm_object_of(groups), key, value);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
		}
	}

	/* The groups property (undefined without named captures). */
	error = vm_object_define(realm->heap, vm_object_of(array), vm_common_key_get(realm->heap, VM_COMMON_KEY_GROUPS), group_value,
	    VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Under d, indices: [start, end] of each capture (or undefined), with their groups. */
	has_indices = (js_regexp_flags(program) & JS_REGEXP_HAS_INDICES) != 0;
	if (has_indices) {
		error = js_builtin_array(realm, NULL, 0, &indices);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		index_groups_value = VM_VALUE_UNDEFINED;
		index_groups = VM_VALUE_EMPTY;
		if (groups != VM_VALUE_EMPTY) {
			index_groups = vm_value_cell(vm_object_create(realm->heap, NULL));
			if (index_groups == VM_VALUE_EMPTY)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			index_groups_value = index_groups;
		}

		/* Each capture's pair. */
		for (capture = 0; capture < count; capture++) {
			value = VM_VALUE_UNDEFINED;
			if (captures[capture * 2U] != JS_REGEXP_UNSET) {
				pair[0] = vm_value_number((double)captures[capture * 2U]);
				pair[1] = vm_value_number((double)captures[capture * 2U + 1U]);
				error = js_builtin_array(realm, pair, 2, &value);
				if (error != 0)
					return vm_pin_return(realm->heap, mark, error);
			}

			/* The pair joins the indices. */
			error = regexp_push_value(realm, indices, value);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
			named = 0;
			if (index_groups != VM_VALUE_EMPTY)
				named = js_regexp_capture_name(program, capture, &name, &name_length);
			if (named) {
				name_atom = vm_atom_from_units(realm->heap, name, name_length);
				if (name_atom == NULL)
					return vm_pin_return(realm->heap, mark, ENOMEM);
				error = vm_key_from_text(realm->heap, vm_text_of_string(name_atom), &key);
				if (error == 0)
					error = regexp_define_group(realm, vm_object_of(index_groups), key, value);
				if (error != 0)
					return vm_pin_return(realm->heap, mark, error);
			}
		}

		/* The indices' groups, then the indices. */
		error = vm_object_define(realm->heap, vm_object_of(indices),
		    vm_common_key_get(realm->heap, VM_COMMON_KEY_GROUPS), index_groups_value, VM_PROPERTY_DEFAULT);
		if (error == 0)
			error = js_builtin_value(realm, vm_object_of(array), "indices", indices, VM_PROPERTY_DEFAULT);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the result. */
	*result = array_value;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Runs a regular expression's exec (RegExpExec): its exec property when
 * that is callable (whose result must be an object or null), the built-in
 * matcher otherwise.
 */
static int
regexp_exec_generic(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value string,
	vm_value *result)
{
	struct regexp_state *state;
	vm_value exec;
	int callable;
	int is_object;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &exec);
	vm_pin_argument(realm->heap, &regexp);
	vm_pin_argument(realm->heap, &string);

	/* The exec property. */
	error = regexp_get_key(realm, regexp, VM_COMMON_KEY_EXEC, &exec);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	callable = vm_value_is_callable(exec);
	if (callable) {
		error = vm_call(realm, exec, regexp, &string, 1, result);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		is_object = vm_value_is_object(*result);
		if (!is_object && *result != VM_VALUE_NULL) {
			error = vm_throw_type_error(realm, "exec must return an object or null");
			return vm_pin_return(realm->heap, mark, error);
		}

		/* Succeeded: the script's exec's result. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Without one, only a regular expression can match. */
	state = regexp_state_of(regexp);
	if (state == NULL) {
		error = vm_throw_type_error(realm, "RegExp exec method called on incompatible receiver");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The built-in matcher. */
	error = regexp_builtin_exec(realm, regexp, string, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the result. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads a regular expression's flags through its flags property. */
static int
regexp_flags_text(
	struct vm_realm *realm,
	vm_value regexp,
	unsigned *flags)
{
	struct regexp_state *state;
	const struct vm_text *text;
	vm_value flags_value;
	size_t index;
	size_t length;
	uint16_t unit;
	size_t mark;
	int plain;
	int error;

	/* Where reading flags runs only the built-in getters, the state's flags are what they report. */
	plain = regexp_flags_plain(realm, regexp);
	if (plain) {
		state = regexp_state_of(regexp);
		*flags = state->flag_bits & (JS_REGEXP_GLOBAL | JS_REGEXP_UNICODE | JS_REGEXP_UNICODE_SETS | JS_REGEXP_STICKY);
		return 0;
	}

	/* Keeps the flags string slot known to the collector while it is fetched. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &flags_value);

	/* The flags property as a string. */
	error = regexp_get_string(realm, regexp, "flags", &flags_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The flags this code needs to know about. */
	text = vm_text_of(flags_value);
	length = vm_text_length(text);
	*flags = 0;
	for (index = 0; index < length; index++) {
		unit = vm_text_at(text, index);
		if (unit == 'g')
			*flags |= JS_REGEXP_GLOBAL;
		else if (unit == 'u')
			*flags |= JS_REGEXP_UNICODE;
		else if (unit == 'v')
			*flags |= JS_REGEXP_UNICODE_SETS;
		else if (unit == 'y')
			*flags |= JS_REGEXP_STICKY;
	}

	/* Succeeded: the flags. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether getting a regular expression's flags property would only
 * run RegExp.prototype's own built-in getters: an initialized RegExp of the
 * realm's prototype with no own property but lastIndex, where flags and
 * each flag are still the getters this file installed.
 */
static int
regexp_flags_plain(
	struct vm_realm *realm,
	vm_value regexp)
{
	const struct regexp_flag *flag;
	struct regexp_state *state;
	struct vm_object *prototype;
	struct vm_object *object;
	uint32_t own;
	int same;

	/* An initialized RegExp. */
	state = regexp_state_of(regexp);
	if (state == NULL)
		return 0;

	/* Of the realm's prototype, with lastIndex its only own property, so the lookups go on to the prototype. */
	object = vm_object_of(regexp);
	prototype = realm->intrinsics[VM_INTRINSIC_REGEXP_PROTOTYPE];
	if (!vm_same_object_at(vm_object_prototype(object), prototype) ||
	    object->native_operations != NULL ||
	    vm_object_now(prototype)->native_operations != NULL)
		return 0;
	own = vm_shape_count(object->shape);
	if (own != 1U)
		return 0;

	/* The prototype's flags getter. */
	same = regexp_getter_is(realm, prototype, VM_COMMON_KEY_FLAGS, regexp_get_flags);
	if (!same)
		return 0;

	/* And each flag's, which the flags getter reads. */
	for (flag = regexp_flags; flag->name != NULL; flag++) {
		same = regexp_getter_is(realm, prototype, flag->key, flag->getter);
		if (!same)
			return 0;
	}

	/* Succeeded: nothing a script gave would run. */
	return 1;
}

/* Tells whether an object's own property of a common key is an accessor whose getter is a native one. */
static int
regexp_getter_is(
	struct vm_realm *realm,
	struct vm_object *object,
	unsigned which,
	vm_native getter)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	struct vm_function *function;
	struct vm_cell *cell;
	int is_object;
	int found;

	/* An own accessor of the key. */
	found = vm_object_get_own_ordinary(object, vm_common_key_get(realm->heap, which), &property);
	if (found <= 0 || (property.attributes & VM_PROPERTY_ACCESSOR) == 0U)
		return 0;

	/* Whose getter is a function. */
	accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
	is_object = vm_value_is_object(accessor->getter);
	if (!is_object)
		return 0;
	cell = vm_value_as_cell(accessor->getter);
	if (cell->type != &vm_function_type)
		return 0;

	/* The native one. */
	function = vm_function_of(vm_value_cell(cell));
	if (function->native != getter)
		return 0;

	/* Succeeded: it is. */
	return 1;
}

/* Reads a property by an ASCII name. */
static int
regexp_get(
	struct vm_realm *realm,
	vm_value object,
	const char *name,
	vm_value *value)
{
	vm_value key;
	int error;

	/* The key, then the property. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_get(realm, object, key, value);
	if (error != 0)
		return error;

	/* Succeeded: the value. */
	return 0;
}

/* Reads a property by a common key (VM_COMMON_KEY_*), which needs no lookup of the name. */
static int
regexp_get_key(
	struct vm_realm *realm,
	vm_value object,
	unsigned which,
	vm_value *value)
{
	return vm_get(realm, object, vm_common_key_get(realm->heap, which), value);
}

/* Sets a property by a common key, throwing when it cannot be set (as strict code does). */
static int
regexp_set_key(
	struct vm_realm *realm,
	vm_value object,
	unsigned which,
	vm_value value)
{
	return vm_set(realm, object, vm_common_key_get(realm->heap, which), value, 1);
}

/* Converts a value to a length (ToLength: an integer from 0 to 2^53 - 1). */
static int
regexp_to_length(
	struct vm_realm *realm,
	vm_value value,
	double *length)
{
	double integer;
	int error;

	/* The integer, clamped. */
	error = js_builtin_integer(realm, value, &integer);
	if (error != 0)
		return error;
	if (integer < 0.0)
		integer = 0.0;
	if (integer > REGEXP_LENGTH_MAX)
		integer = REGEXP_LENGTH_MAX;

	/* Succeeded: the length. */
	*length = integer;
	return 0;
}

/* Converts a finite or infinite double to a clamped ToLength integer without allocating. */
static double
regexp_number_to_length(
	double number)
{
	double integer;

	/* NaN is zero; infinities stay until clamped; the rest lose their fraction. */
	if (number != number)
		return 0.0;
	integer = trunc(number);
	if (integer <= 0.0)
		return 0.0;
	if (integer > REGEXP_LENGTH_MAX)
		return REGEXP_LENGTH_MAX;

	/* Succeeded: the clamped integer. */
	return integer;
}

/* Reads a property by an ASCII name as a string value. */
static int
regexp_get_string(
	struct vm_realm *realm,
	vm_value object,
	const char *name,
	vm_value *string)
{
	vm_value value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The property, then ToString. */
	error = regexp_get(realm, object, name, &value);
	if (error == 0)
		error = vm_value_to_string(realm, value, string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads a match result's matched text (its element 0) as a string value. */
static int
regexp_get_match(
	struct vm_realm *realm,
	vm_value result,
	vm_value *string)
{
	vm_value value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The element, then ToString. */
	error = vm_get(realm, result, vm_value_int32(0), &value);
	if (error == 0)
		error = vm_value_to_string(realm, value, string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the string. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Describes a string's characters to the matcher. */
static void
regexp_input(
	const struct vm_text *text,
	struct js_regexp_input *input)
{
	/* UTF-16 or Latin-1, and no poll until the caller gives one. */
	input->units = NULL;
	input->latin1 = NULL;
	input->length = vm_text_length(text);
	input->poll = NULL;
	input->poll_context = NULL;
	if (vm_text_wide(text)) {
		input->units = vm_text_units(text);
	} else {
		input->latin1 = vm_text_latin1(text);
	}
}

/* Tells the matcher whether its match goes on: VM_TERMINATED when the heap's (context) task was asked to end. */
static int
regexp_poll(
	void *context)
{
	struct vm_heap *heap;
	int status;

	/* The heap's look. */
	heap = context;
	status = vm_heap_check_termination(heap);
	if (status != 0)
		return status;

	/* Succeeded: the match goes on. */
	return 0;
}

/* Makes the string of a range of a string's units. */
static int
regexp_slice(
	struct vm_realm *realm,
	vm_value string,
	size_t start,
	size_t end,
	vm_value *result)
{
	const struct vm_text *text;
	unsigned char local_bytes[128];
	uint16_t local_units[128];
	unsigned char *bytes;
	uint16_t *units;
	size_t length;
	uint16_t unit;
	int wide;
	int error;

	/* Copies the range out before allocating so a moving string cannot relocate underneath the copy. */
	text = vm_text_of(string);
	if (end < start)
		end = start;
	length = end - start;
	if (length == 0) {
		error = vm_string_new_latin1(realm->heap, NULL, 0, result);
		if (error != 0)
			return error;
		return 0;
	}
	if (start == 0 && length == vm_text_length(text)) {
		*result = string;
		return 0;
	}
	if (length == 1U) {
		unit = vm_text_at(text, start);
		error = vm_string_new_unit(realm->heap, unit, result);
		if (error != 0)
			return error;
		return 0;
	}
	wide = vm_text_wide(text);
	if (wide) {
		units = local_units;
		if (length > sizeof(local_units) / sizeof(local_units[0])) {
			units = malloc(length * sizeof(*units));
			if (units == NULL)
				return ENOMEM;
		}
		memcpy(units, vm_text_units(text) + start, length * sizeof(*units));
		error = vm_string_new_units(realm->heap, units, length, result);
		if (units != local_units)
			free(units);
		if (error != 0)
			return error;

		/* Succeeded: the sliced UTF-16 string. */
		return 0;
	}

	/* Latin-1 bytes. */
	bytes = local_bytes;
	if (length > sizeof(local_bytes)) {
		bytes = malloc(length);
		if (bytes == NULL)
			return ENOMEM;
	}
	memcpy(bytes, vm_text_latin1(text) + start, length);
	error = vm_string_new_latin1(realm->heap, bytes, length, result);
	if (bytes != local_bytes)
		free(bytes);
	if (error != 0)
		return error;

	/* Succeeded: the sliced Latin-1 string. */
	return 0;
}

/* Moves an index on by one character (AdvanceStringIndex): a surrogate pair is one under u. */
static size_t
regexp_advance(
	const struct vm_text *text,
	size_t index,
	int unicode)
{
	uint16_t lead;
	uint16_t trail;

	/* One unit without u, or at the end. */
	if (!unicode || index + 1U >= vm_text_length(text))
		return index + 1U;

	/* A pair is two units. */
	lead = vm_text_at(text, index);
	trail = vm_text_at(text, index + 1U);
	if (lead >= 0xD800U && lead <= 0xDBFFU && trail >= 0xDC00U && trail <= 0xDFFFU)
		return index + 2U;

	/* Anything else is one. */
	return index + 1U;
}

/* Appends a range of a string's units, failing once the result would pass the string length limit. */
static int
regexp_append_room(
	struct vm_realm *realm,
	struct wb_units *units,
	vm_value string,
	size_t start,
	size_t end)
{
	const struct vm_text *text;
	size_t length;
	size_t extra;
	int error;

	/* The range, clamped. */
	text = vm_text_of(string);
	length = vm_text_length(text);
	if (end > length)
		end = length;
	extra = 0;
	if (end > start)
		extra = end - start;

	/* The limit before any unit is added; a throw exits without reading text again. */
	if (units->length > VM_STRING_LENGTH_MAX || extra > VM_STRING_LENGTH_MAX - units->length) {
		error = vm_throw_string_length(realm);
		return error;
	}
	if (extra == 0)
		return 0;

	/* Appends the units now that room is assured. */
	error = regexp_append(units, text, start, end);
	if (error != 0)
		return error;

	/* Succeeded: the units are appended. */
	return 0;
}

/* Appends one unit, failing once the result would pass the string length limit. */
static int
regexp_append_unit(struct vm_realm *realm, struct wb_units *units, uint16_t unit)
{
	int error;

	error = vm_string_room(realm, units->length, 1);
	if (error != 0)
		return error;
	return wb_units_append(units, &unit, 1);
}

/* Appends a range of a string's units (end clamped to its length). */
static int
regexp_append(
	struct wb_units *units,
	const struct vm_text *text,
	size_t start,
	size_t end)
{
	const unsigned char *latin1;
	size_t length;
	size_t index;
	uint16_t unit;
	int error;

	/* The range, clamped. */
	length = vm_text_length(text);
	if (end > length)
		end = length;
	if (start >= end)
		return 0;

	/* UTF-16 at once; Latin-1 unit by unit. */
	if (vm_text_wide(text)) {
		error = wb_units_append(units, vm_text_units(text) + start, end - start);
		return error;
	}

	/* Latin-1 units widen one by one into the room made for them. */
	error = wb_units_reserve(units, end - start);
	if (error != 0)
		return error;
	latin1 = vm_text_latin1(text);
	for (index = start; index < end; index++) {
		unit = latin1[index];
		units->data[units->length++] = unit;
	}

	/* Succeeded: the units are appended. */
	return 0;
}

/* Appends a value to an array at its end. */
static int
regexp_push_value(
	struct vm_realm *realm,
	vm_value array,
	vm_value value)
{
	struct vm_object *object;
	int error;

	/* The next index. */
	object = vm_object_of(array);
	error = vm_object_define(realm->heap, object, vm_value_int32((int32_t)vm_object_now(object)->length), value, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;

	/* Succeeded: the value is at the end. */
	return 0;
}

/* Makes a string value of a list of units. */
static int
regexp_units_value(
	struct vm_realm *realm,
	const struct wb_units *units,
	vm_value *result)
{
	int status;

	/* The string (an empty list is the empty string). */
	status = vm_value_from_units(realm, units->data, units->length, result);
	if (status != 0)
		return status;

	/* Succeeded: its value. */
	return 0;
}

/*
 * Escapes a pattern for source (EscapeRegExpPattern): the empty pattern
 * is (?:), a / outside a class gets a \, line terminators are escapes.
 */
static int
regexp_escape_source(
	struct vm_realm *realm,
	const struct vm_string *source,
	vm_value *result)
{
	struct wb_units out;
	const char *escape;
	size_t index;
	uint16_t unit;
	uint16_t next;
	int in_class;
	int error;

	/* The empty pattern. */
	if (source->length == 0) {
		error = js_builtin_string(realm, "(?:)", result);
		return error;
	}

	/* Each unit, escaped where a slash or a line would end the literal. */
	wb_units_init(&out);
	in_class = 0;
	error = 0;
	for (index = 0; index < source->length && error == 0; index++) {
		unit = vm_string_at(source, index);
		escape = NULL;
		if (unit == '\\' && index + 1U < source->length) {
			/* An escape is copied whole (an escaped line terminator as its escape). */
			next = vm_string_at(source, index + 1U);
			index++;
			if (next == 0x0AU)
				escape = "\\n";
			else if (next == 0x0DU)
				escape = "\\r";
			else if (next == 0x2028U)
				escape = "\\u2028";
			else if (next == 0x2029U)
				escape = "\\u2029";
			if (escape == NULL) {
				error = wb_units_append(&out, &unit, 1);
				if (error == 0)
					error = wb_units_append(&out, &next, 1);
				continue;
			}
		} else if (unit == '/' && !in_class) {
			escape = "\\/";
		} else if (unit == 0x0AU) {
			escape = "\\n";
		} else if (unit == 0x0DU) {
			escape = "\\r";
		} else if (unit == 0x2028U) {
			escape = "\\u2028";
		} else if (unit == 0x2029U) {
			escape = "\\u2029";
		} else if (unit == '[') {
			in_class = 1;
		} else if (unit == ']') {
			in_class = 0;
		}

		/* The unit, or its escape. */
		if (escape == NULL) {
			error = wb_units_append(&out, &unit, 1);
			continue;
		}

		/* The escape's characters. */
		for (; *escape != '\0' && error == 0; escape++) {
			next = (uint16_t)*escape;
			error = wb_units_append(&out, &next, 1);
		}
	}

	/* The string. */
	if (error == 0)
		error = regexp_units_value(realm, &out, result);
	wb_units_release(&out);
	if (error != 0)
		return error;

	/* Succeeded: the source. */
	return 0;
}

/* Defines a method of RegExp.prototype keyed by a well-known symbol. */
static int
regexp_symbol_method(
	struct vm_realm *realm,
	struct vm_object *prototype,
	int which,
	const char *name,
	unsigned length,
	vm_native native)
{
	struct vm_function *function;
	vm_value prototype_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* The function. */
	error = js_builtin_function(realm, name, length, native, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The property. */
	error = js_builtin_symbol_value(realm, vm_object_of(prototype_value), which, vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the method is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Checks a symbol method's this (an object) and makes its first argument a string value. */
static int
regexp_symbol_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *string)
{
	int is_object;
	int status;

	/* this must be an object. */
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "RegExp.prototype method called on incompatible receiver");
		return status;
	}

	/* The string. */
	status = vm_value_to_string(realm, js_argument(args, count, 0), string);
	if (status != 0)
		return status;

	/* Succeeded: the string. */
	return 0;
}

/* RegExp.prototype[Symbol.match](string). */
static int
regexp_symbol_match_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string, then the matches. */
	*result = VM_VALUE_UNDEFINED;
	status = regexp_symbol_string(realm, this_value, args, count, &string);
	if (status == 0)
		status = regexp_symbol_match(realm, this_value, string, result);
	if (status != 0)
		return status;

	/* Succeeded: the result. */
	return 0;
}

/* RegExp.prototype[Symbol.replace](string, replacement). */
static int
regexp_symbol_replace_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string, then the replacement. */
	*result = VM_VALUE_UNDEFINED;
	status = regexp_symbol_string(realm, this_value, args, count, &string);
	if (status == 0)
		status = regexp_symbol_replace(vm_cover_native(realm, regexp_symbol_replace_method), realm, this_value, string, js_argument(args, count, 1), result);
	if (status != 0)
		return status;

	/* Succeeded: the result. */
	return 0;
}

/* RegExp.prototype[Symbol.search](string). */
static int
regexp_symbol_search_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string, then the search. */
	*result = VM_VALUE_UNDEFINED;
	status = regexp_symbol_string(realm, this_value, args, count, &string);
	if (status == 0)
		status = regexp_symbol_search(realm, this_value, string, result);
	if (status != 0)
		return status;

	/* Succeeded: the index. */
	return 0;
}

/* RegExp.prototype[Symbol.split](string, limit). */
static int
regexp_symbol_split_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value string;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);

	/* The string, then the parts. */
	*result = VM_VALUE_UNDEFINED;
	status = regexp_symbol_string(realm, this_value, args, count, &string);
	if (status == 0)
		status = regexp_symbol_split(realm, this_value, string, js_argument(args, count, 1), result);
	if (status != 0)
		return status;

	/* Succeeded: the parts. */
	return 0;
}

/* RegExp.prototype[Symbol.matchAll](string): an iterator of the matches of a copy of this. */
static int
regexp_symbol_match_all_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *flags_text;
	struct vm_string *fixed_string;
	vm_value constructor;
	vm_value arguments[2];
	vm_value flags_value;
	vm_value matcher;
	vm_value string;
	vm_value value;
	double index;
	uint32_t kind;
	size_t flags_length;
	size_t position;
	uint16_t unit;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &flags_value);
	vm_pin_local(realm->heap, &matcher);
	vm_pin_local(realm->heap, &string);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &value);

	/* The string, the species constructor and the flags. */
	*result = VM_VALUE_UNDEFINED;
	status = regexp_symbol_string(realm, this_value, args, count, &string);
	if (status == 0)
		status = regexp_species(realm, this_value, &constructor);
	if (status == 0)
		status = regexp_get_string(realm, this_value, "flags", &flags_value);
	if (status != 0)
		return status;

	/* A matcher made from this and the flags, continuing from this's lastIndex. */
	arguments[0] = this_value;
	arguments[1] = flags_value;
	status = vm_construct(realm, constructor, arguments, 2, constructor, &matcher);
	if (status == 0)
		status = regexp_get_key(realm, this_value, VM_COMMON_KEY_LAST_INDEX, &value);
	if (status == 0)
		status = regexp_to_length(realm, value, &index);
	if (status == 0)
		status = regexp_set_key(realm, matcher, VM_COMMON_KEY_LAST_INDEX, vm_value_number(index));
	if (status != 0)
		return status;

	/* g and u (or v) of the flags the matcher was made with. */
	flags_text = vm_text_of(flags_value);
	flags_length = vm_text_length(flags_text);
	kind = 0;
	for (position = 0; position < flags_length; position++) {
		unit = vm_text_at(flags_text, position);
		if (unit == 'g')
			kind |= JS_MATCH_ALL_GLOBAL;
		if (unit == 'u' || unit == 'v')
			kind |= JS_MATCH_ALL_UNICODE;
	}

	/* The iterator keeps the string by address, so it is fixed first. */
	fixed_string = vm_string_fix(realm->heap, string);
	if (fixed_string == NULL)
		return ENOMEM;
	string = vm_value_cell(fixed_string);
	status = js_iterator_create_regexp_string(realm, matcher, fixed_string, kind, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
}

/*
 * Finds the constructor a copy of a regular expression is made with
 * (SpeciesConstructor): its constructor's @@species, RegExp by default.
 */
static int
regexp_species(
	struct vm_realm *realm,
	vm_value regexp,
	vm_value *constructor)
{
	vm_value species;
	int is_constructor;
	int is_object;
	size_t mark;
	int status;

	/* The constructor property; undefined gives RegExp. */
	status = regexp_get(realm, regexp, "constructor", constructor);
	if (status != 0)
		return status;
	if (*constructor == VM_VALUE_UNDEFINED) {
		*constructor = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP]);
		return 0;
	}

	/* Anything else must be an object. */
	is_object = vm_value_is_object(*constructor);
	if (!is_object) {
		status = vm_throw_type_error(realm, "The 'constructor' of the object is neither undefined nor an object");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &species);

	/* Its @@species: undefined or null give RegExp. */
	status = vm_get(realm, *constructor, vm_symbol_key(realm, VM_SYMBOL_SPECIES), &species);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (species == VM_VALUE_UNDEFINED || species == VM_VALUE_NULL) {
		*constructor = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP]);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A species must be a constructor. */
	is_constructor = vm_value_is_constructor(species);
	if (!is_constructor) {
		status = vm_throw_type_error(realm, "What Symbol.species of the object's constructor names is not a constructor");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the species. */
	*constructor = species;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Defines the legacy static properties on the RegExp constructor: configurable
 * accessors that do not enumerate.  input and $_ can be written; the setters
 * of the others take the value and do nothing.
 */
static int
regexp_legacy_install(
	struct vm_realm *realm)
{
	const struct regexp_legacy *entry;
	struct vm_function *function;
	struct vm_accessor *accessor;
	vm_value constructor;
	vm_value getter;
	vm_value setter;
	char function_name[32];
	unsigned index;
	int printed;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);
	vm_pin_local(realm->heap, &setter);
	vm_pin_local(realm->heap, &constructor);
	constructor = vm_value_cell(realm->intrinsics[VM_INTRINSIC_REGEXP]);

	/* One accessor for each name. */
	for (index = 0; index < sizeof(regexp_legacy) / sizeof(regexp_legacy[0]); index++) {
		entry = &regexp_legacy[index];

		/* The getter, named "get NAME". */
		printed = snprintf(function_name, sizeof(function_name), "get %s", entry->name);
		if (printed < 0)
			return vm_pin_return(realm->heap, mark, EIO);
		error = js_builtin_function(realm, function_name, 0, regexp_legacy_get, NULL, &function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		function->data = vm_value_int32((int32_t)index);
		getter = vm_value_cell(function);

		/* The setter, named "set NAME". */
		printed = snprintf(function_name, sizeof(function_name), "set %s", entry->name);
		if (printed < 0)
			return vm_pin_return(realm->heap, mark, EIO);
		error = js_builtin_function(realm, function_name, 1, regexp_legacy_set, NULL, &function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		function->data = vm_value_int32((int32_t)index);
		setter = vm_value_cell(function);

		/* The pair, as a property of the constructor. */
		accessor = vm_accessor_create(realm->heap, getter, setter);
		if (accessor == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		error = js_builtin_value(realm, vm_object_of(constructor), entry->name, vm_value_cell(accessor),
		    VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the legacy properties are defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * A legacy static property's getter: the part of the last match of the
 * accessor's realm, the empty string when there is none.  It does not look at
 * its receiver.
 */
static int
regexp_legacy_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct regexp_legacy *entry;
	struct vm_function *callee;
	vm_value string;
	size_t start;
	size_t end;
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Which property this is, read before anything can call another function. */
	callee = js_builtin_callee(realm);
	entry = &regexp_legacy[vm_value_as_int32(callee->data)];

	/* RegExp.input is its own string, which a script may have written. */
	if (entry->part == REGEXP_LEGACY_INPUT) {
		string = realm->regexp_last_input;
		if (string != VM_VALUE_UNDEFINED) {
			*result = string;
			return 0;
		}
	}

	/* Before the first match every other part is empty. */
	string = realm->regexp_last_string;
	start = 0;
	end = 0;
	if (entry->part == REGEXP_LEGACY_GROUP) {
		start = realm->regexp_last_pairs[entry->group][0];
		end = realm->regexp_last_pairs[entry->group][1];
	} else if (entry->part == REGEXP_LEGACY_PAREN) {
		start = realm->regexp_last_paren[0];
		end = realm->regexp_last_paren[1];
	} else if (entry->part == REGEXP_LEGACY_LEFT) {
		end = realm->regexp_last_pairs[0][0];
	} else if (entry->part == REGEXP_LEGACY_RIGHT && string != VM_VALUE_UNDEFINED) {
		start = realm->regexp_last_pairs[0][1];
		end = vm_text_length(vm_text_of(string));
	}

	/* The empty string, which needs no string to cut. */
	if (string == VM_VALUE_UNDEFINED || start == end) {
		error = vm_string_new_latin1(realm->heap, NULL, 0, result);
		if (error != 0)
			return error;
		return 0;
	}

	/* The part, cut from the string. */
	error = regexp_slice(realm, string, start, end, result);
	if (error != 0)
		return error;

	/* Succeeded: the part. */
	return 0;
}

/*
 * A legacy static property's setter: input and $_ keep the value's string
 * until the next match; the others do nothing.
 */
static int
regexp_legacy_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct regexp_legacy *entry;
	struct vm_function *callee;
	vm_value string;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Which property this is, read before the conversion, which may run a script. */
	callee = js_builtin_callee(realm);
	entry = &regexp_legacy[vm_value_as_int32(callee->data)];
	*result = VM_VALUE_UNDEFINED;
	if (entry->part != REGEXP_LEGACY_INPUT)
		return 0;

	/* The value's string is the input from now. */
	error = vm_value_to_string(realm, js_argument(args, count, 0), &string);
	if (error != 0)
		return error;
	realm->regexp_last_input = string;

	/* Succeeded: it is written. */
	return 0;
}

/*
 * Keeps a match for the legacy static properties (RegExp.$1 and the others):
 * the string and the offsets alone, which a reader cuts the parts from.  A
 * match the browser's own script makes (a running function with no source)
 * is not kept, so that what a page sees does not change when the page uses
 * what the browser wrote in script.  Nothing is made here.
 */
static void
regexp_note(
	struct vm_realm *realm,
	vm_value string,
	const struct js_regexp_program *program,
	const size_t *captures)
{
	vm_value source;
	uint32_t count;
	uint32_t index;

	/* The browser's own script leaves the page's values as they were. */
	if (realm->running != NULL) {
		source = vm_running_source(realm);
		if (source == VM_VALUE_UNDEFINED)
			return;
	}

	/* The whole match and the first nine captures; a group that is not there or took no part is empty. */
	count = js_regexp_capture_count(program);
	for (index = 0; index < 10U; index++) {
		realm->regexp_last_pairs[index][0] = 0;
		realm->regexp_last_pairs[index][1] = 0;
		if (index < count && captures[index * 2U] != JS_REGEXP_UNSET) {
			realm->regexp_last_pairs[index][0] = (uint32_t)captures[index * 2U];
			realm->regexp_last_pairs[index][1] = (uint32_t)captures[index * 2U + 1U];
		}
	}

	/* The last capture, however many there are. */
	realm->regexp_last_paren[0] = 0;
	realm->regexp_last_paren[1] = 0;
	if (count > 1U && captures[(count - 1U) * 2U] != JS_REGEXP_UNSET) {
		realm->regexp_last_paren[0] = (uint32_t)captures[(count - 1U) * 2U];
		realm->regexp_last_paren[1] = (uint32_t)captures[(count - 1U) * 2U + 1U];
	}

	/* The string, which is also the input until a script writes another. */
	realm->regexp_last_string = string;
	realm->regexp_last_input = string;
}
