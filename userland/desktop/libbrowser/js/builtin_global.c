/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The global functions: parseInt, parseFloat, isNaN, isFinite (and
 * Number.parseInt and Number.parseFloat, the same function objects), and
 * eval.
 *
 * eval called as a function evaluates its string as global code (an
 * indirect eval); its value is the completion of the last expression
 * statement.  eval(...) written as a call of the name is a direct eval
 * when the function is this eval: the compiler records the scopes around
 * the call, and global_direct_eval compiles the string inside them, with
 * the call's environment and this.  The Function constructor evaluates
 * its source as global code (js_builtin_evaluate_dynamic).
 */

#include "js/builtin.h"
#include "js/lazy.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

/* The longest numeral parseInt and parseFloat read (the rest of a longer one only rounds). */
#define GLOBAL_NUMERAL_MAX	2000U

static int global_parse_int(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_parse_float(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_is_nan(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_is_finite(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_eval(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void global_dump_source(const struct wb_units *units);
static int global_evaluate(struct vm_realm *realm, const struct vm_string *source, unsigned how, vm_value metadata, vm_value *result);
static int global_evaluate_keep(struct vm_realm *realm, const void *key, vm_value source, unsigned how, vm_value *result);
static int global_evaluate_static(struct vm_realm *realm, const void *key, const char *text, size_t size, unsigned how, vm_value *result);
static int global_direct_eval(struct vm_realm *realm, vm_value source, vm_value record, vm_value env, vm_value this_value, int trusted, struct vm_function *caller, vm_value *result);
static int global_run_eval(struct vm_realm *realm, const struct vm_string *source, const struct vm_string *record, vm_value env, vm_value this_value, int trusted, struct vm_function *caller, vm_value *result);
static uint32_t global_skip_space(const struct vm_text *text, uint32_t index);
static int global_digit(uint16_t unit, int radix);
static uint16_t global_unit(const struct vm_text *text, uint32_t index);
static uint32_t global_copy_digits(const struct vm_text *text, uint32_t *index, char *numeral, uint32_t *length);
static int global_define_both(struct vm_realm *realm, struct vm_object *number, const char *name, unsigned length, vm_native native);

/*
 * Installs the global functions.
 */
int
js_builtin_install_global(
	struct vm_realm *realm)
{
	vm_value number;
	vm_value key;
	vm_value value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &number);
	vm_pin_local(realm->heap, &value);

	/* Number, which shares parseInt and parseFloat. */
	key = vm_key_from_ascii(realm->heap, "Number");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_object_get(realm->heap, realm->global, key, &value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	number = vm_value_cell(vm_object_of(value));

	/* The functions. */
	error = global_define_both(realm, vm_object_of(number), "parseInt", 2, global_parse_int);
	if (error == 0)
		error = global_define_both(realm, vm_object_of(number), "parseFloat", 1, global_parse_float);
	if (error == 0)
		error = js_builtin_method(realm, realm->global, "isNaN", 1, global_is_nan);
	if (error == 0)
		error = js_builtin_method(realm, realm->global, "isFinite", 1, global_is_finite);
	if (error == 0)
		error = js_builtin_method(realm, realm->global, "eval", 1, global_eval);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The realm's eval, which a direct eval must call, and what runs one. */
	key = vm_key_from_ascii(realm->heap, "eval");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_object_get(realm->heap, realm->global, key, &value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_EVAL] = vm_object_of(value);
	realm->direct_eval = global_direct_eval;
	realm->lazy_compile = js_lazy_compile;

	/* Succeeded: the global functions are installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Evaluates source text as global code (strict when asked or when it says
 * so) and stores its completion value; a syntax error is thrown as a
 * SyntaxError.  The code carries no source metadata, and its functions no
 * source text (they are the browser's own, written as native code).
 */
int
js_builtin_evaluate(
	struct vm_realm *realm,
	const struct vm_string *source,
	int strict,
	vm_value *result)
{
	int status;

	/* The code of the browser itself says nowhere it was made, nor what its functions' text is. */
	status = global_evaluate(realm, source, (strict ? JS_PARSE_STRICT : 0U) | JS_PARSE_NO_SOURCE, VM_VALUE_UNDEFINED, result);
	return status;
}

/*
 * Runs the code kept under a key, as a script of the realm, and stores its
 * completion value; the code is the heap's own, or is built from the
 * template of the process.  ENOENT when nothing is kept for the key.
 */
int
js_builtin_run_kept(
	struct vm_realm *realm,
	const void *key,
	vm_value *result)
{
	const struct vm_template *template;
	struct vm_code *code;
	struct vm_cell *root;
	struct vm_function *closure;
	int status;

	/* The compiled code, which does not depend on the realm it was compiled for. */
	code = vm_heap_kept_code(realm->heap, key);
	if (code != NULL) {
		/* The heap keeps it alive. */
		root = NULL;
	} else {
		/* A heap that has none builds it from the template of the process, when an earlier heap made one. */
		template = vm_template_find(key);
		if (template == NULL)
			return ENOENT;
		status = vm_template_instantiate(realm->heap, template, &code);
		if (status != 0)
			return status;

		/* Keeps it alive until the closure holds it, since a full table of kept code keeps nothing. */
		root = &code->cell;
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return status;

		/* Keeps it for the heap, as the heap that compiled it does. */
		vm_heap_keep_code(realm->heap, key, code);
	}

	/* The program as a script of this realm. */
	closure = vm_closure_create(realm, code, NULL);
	if (root != NULL)
		vm_heap_remove_root(realm->heap, &root);
	if (closure == NULL)
		return ENOMEM;
	closure->source = VM_VALUE_UNDEFINED;
	return vm_call(realm, vm_value_cell(closure), vm_value_cell(realm->global), NULL, 0, result);
}

/*
 * Evaluates the browser's own source text as js_builtin_evaluate does, and
 * keeps its compiled code in the realm's heap under a key, so that
 * js_builtin_run_kept runs it in the other realms of the heap without
 * parsing it again.  One key stands for one source and one strictness.
 */
int
js_builtin_evaluate_keep(
	struct vm_realm *realm,
	const void *key,
	const struct vm_string *source,
	int strict,
	vm_value *result)
{
	int status;

	/* The browser's own code, strict when asked. */
	status = global_evaluate_keep(realm, key, vm_value_cell(source), (strict ? JS_PARSE_STRICT : 0U) | JS_PARSE_NO_SOURCE, result);
	return status;
}

/*
 * Runs the browser's own source text, held in static storage, as a script of
 * the realm: from the code kept for it when an earlier realm or heap made
 * it, else by compiling it and keeping the code.  The key is the address of
 * the static text, so that one key stands for one source and one strictness.
 */
int
js_builtin_evaluate_static(
	struct vm_realm *realm,
	const void *key,
	const char *text,
	size_t size,
	int strict,
	vm_value *result)
{
	int status;

	/* The browser's own code, strict when asked. */
	status = global_evaluate_static(realm, key, text, size, (strict ? JS_PARSE_STRICT : 0U) | JS_PARSE_NO_SOURCE, result);
	return status;
}

/*
 * Runs a part of the language's built-ins written in the language, held in
 * static storage, as js_builtin_evaluate_static does (not strict at the top
 * level): its code is marked VM_CODE_BUILTIN, so that the built-in natives
 * it calls show their frames in a call stack.
 */
int
js_builtin_evaluate_part(
	struct vm_realm *realm,
	const void *key,
	const char *text,
	size_t size,
	vm_value *result)
{
	int status;

	/* The browser's own code, of the language's built-ins. */
	status = global_evaluate_static(realm, key, text, size, JS_PARSE_NO_SOURCE | JS_PARSE_BUILTIN, result);
	return status;
}

/*
 * Evaluates source text made at run time (the Function constructor) as
 * js_builtin_evaluate does, and gives the code the metadata of the script that
 * is running: its URL and whether its errors are muted, marked as made at run
 * time.  When the running script has none (the browser's own code), the new
 * code is marked as made at run time and has no URL and no trust.  The caller
 * has asked the host's policy (realm->compile_strings) already, so that one
 * string is asked about, and reported, once.
 */
int
js_builtin_evaluate_dynamic(
	struct vm_realm *realm,
	const struct vm_string *source,
	int strict,
	vm_value *result)
{
	const struct vm_script_source *parent;
	struct vm_script_source *made;
	struct vm_cell *root;
	vm_value metadata;
	int status;

	/* The script that is running, which the code made here belongs to (none: it has no URL and no trust). */
	parent = vm_script_source_of(vm_running_source(realm));
	if (parent == NULL && realm->caller != NULL && realm->caller != realm)
		parent = vm_script_source_of(vm_running_source(realm->caller));

	/* Its metadata, kept while the code is compiled and run. */
	if (parent != NULL)
		made = vm_script_source_create(realm->heap, parent->url, parent->base, VM_SOURCE_DYNAMIC | VM_SOURCE_FUNCTION | (parent->flags & (VM_SOURCE_MUTED | VM_SOURCE_CSP_TRUSTED)));
	else
		made = vm_script_source_create(realm->heap, NULL, NULL, VM_SOURCE_DYNAMIC | VM_SOURCE_FUNCTION);
	if (made == NULL)
		return ENOMEM;
	js_builtin_source_origin(realm, made);
	root = &made->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	metadata = vm_value_cell(made);
	status = global_evaluate(realm, source, strict ? JS_PARSE_STRICT : 0U, metadata, result);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the completion value. */
	return 0;
}

/*
 * Evaluates and keeps the browser's own source text as
 * js_builtin_evaluate_keep does, parsed as how says (JS_PARSE_NO_SOURCE and
 * the others).
 */
static int
global_evaluate_keep(
	struct vm_realm *realm,
	const void *key,
	vm_value source,
	unsigned how,
	vm_value *result)
{
	struct wb_units units;
	struct js_program program;
	struct js_syntax_error error;
	struct vm_function *function;
	int kind;
	int status;

	/* The source's characters. */
	wb_units_init(&units);
	status = vm_text_append_units(vm_text_of(source), &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The tree, then the code; the tree points into the characters, which are released after the code is made. */
	*result = VM_VALUE_UNDEFINED;
	status = js_parse(units.data, units.length, how, &program, &error);
	if (status == 0) {
		status = js_compile(realm, &program, &function, &error);
		js_program_release(&program);
	}
	wb_units_release(&units);

	/* A syntax error is a SyntaxError, too deep a source a RangeError; what is not supported yet an Error. */
	if (status == EINVAL) {
		kind = js_syntax_error_kind(&error);
		return vm_throw_error(realm, kind, error.message);
	}
	if (status != 0)
		return status;

	/* The code is kept for the other realms of the heap, then run in this one. */
	vm_heap_keep_code(realm->heap, key, function->code);

	/* The code is also published for the other heaps of the process; failing to is no fault, they compile it themselves. */
	(void)vm_template_publish(key, function->code);
	vm_function_now(function)->source = VM_VALUE_UNDEFINED;
	return vm_call(realm, vm_value_cell(function), vm_value_cell(realm->global), NULL, 0, result);
}

/* Runs static source text of the browser's own, kept or compiled now as how says (js_builtin_evaluate_static). */
static int
global_evaluate_static(
	struct vm_realm *realm,
	const void *key,
	const char *text,
	size_t size,
	unsigned how,
	vm_value *result)
{
	vm_value source;
	size_t mark;
	int status;

	/* The code kept under the key, which runs without parsing the text again. */
	status = js_builtin_run_kept(realm, key, result);
	if (status != ENOENT)
		return status;

	/* The first time: the text is compiled and its code kept. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &source);
	status = vm_string_new_utf8(realm->heap, text, size, &source);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = global_evaluate_keep(realm, key, source, how, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the completion value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* A developer's diagnosis: BROWSER_EVAL_DUMP names a file that receives the text of each evaluated source. */
static void
global_dump_source(
	const struct wb_units *units)
{
	const char *path;
	FILE *dump;
	size_t at;
	int character;

	/* Only when it is asked for. */
	path = getenv("BROWSER_EVAL_DUMP");
	if (path == NULL)
		return;
	dump = fopen(path, "ab");
	if (dump == NULL)
		return;

	/* The text, with a mark for what is not ASCII, and a line between two sources. */
	for (at = 0; at < units->length; at++) {
		character = '?';
		if (units->data[at] < 0x7fU)
			character = (int)units->data[at];
		fputc(character, dump);
	}
	fputs("\n=====\n", dump);
	fclose(dump);
}

/* Evaluates source text as global code with source metadata (see js_builtin_evaluate). */
static int
global_evaluate(
	struct vm_realm *realm,
	const struct vm_string *source,
	unsigned how,
	vm_value metadata,
	vm_value *result)
{
	struct wb_units units;
	struct js_syntax_error error;
	int kind;
	int status;

	/* The source's characters. */
	wb_units_init(&units);
	status = vm_string_append_units(source, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* A developer may ask for the text. */
	global_dump_source(&units);

	/* The run, as a script of the realm. */
	status = js_run_script_source(realm, units.data, units.length, how, metadata, result, &error);
	wb_units_release(&units);

	/* A syntax error is a SyntaxError, too deep a source a RangeError; what is not supported yet an Error. */
	if (status == EINVAL) {
		kind = js_syntax_error_kind(&error);
		status = vm_throw_error(realm, kind, error.message);
		return status;
	}

	/* Any other failure. */
	if (status != 0)
		return status;

	/* Succeeded: the completion value. */
	return 0;
}

/* parseInt(string, radix): the longest prefix of digits in the radix (0x for 16), after blanks and a sign. */
static int
global_parse_int(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	char digits[GLOBAL_NUMERAL_MAX + 1U];
	uint32_t index;
	uint32_t length;
	uint16_t unit;
	uint16_t next;
	int32_t radix;
	int negative;
	int strip_prefix;
	int digit;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps the converted string in a slot across radix coercion. */
	vm_pin_local(realm->heap, &string);

	/* The string, and the radix. */
	status = vm_value_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	status = vm_to_int32(realm, js_argument(args, count, 1), &radix);
	if (status != 0)
		return status;

	/* Blanks, then a sign. */
	*result = vm_value_double(NAN);
	text = vm_text_of(string);
	index = global_skip_space(text, 0);
	negative = 0;
	unit = global_unit(text, index);
	if (unit == '-' || unit == '+') {
		if (unit == '-')
			negative = 1;
		index++;
	}

	/* The radix: 2 to 36, or 0 for 10 (16 with a 0x prefix). */
	strip_prefix = 1;
	if (radix != 0) {
		if (radix < 2 || radix > 36)
			return 0;
		if (radix != 16)
			strip_prefix = 0;
	} else {
		radix = 10;
	}

	/* The prefix 0x or 0X. */
	unit = global_unit(text, index);
	next = global_unit(text, index + 1U);
	if (strip_prefix && unit == '0' && (next | 0x20U) == 'x') {
		index += 2U;
		radix = 16;
	}

	/* The digits in the radix. */
	length = 0;
	for (;;) {
		unit = global_unit(text, index);
		digit = global_digit(unit, radix);
		if (digit < 0)
			break;
		if (length < GLOBAL_NUMERAL_MAX) {
			digits[length] = (char)unit;
			length++;
		}

		/* The next character. */
		index++;
	}

	/* No digit: NaN. */
	if (length == 0)
		return 0;

	/* The number, read exactly and rounded once, with its sign. */
	number = vm_number_parse_radix(digits, length, radix);
	if (negative)
		number = -number;

	/* Succeeded: the number. */
	*result = vm_value_number(number);
	return 0;
}

/* parseFloat(string): the longest prefix that is a decimal numeral (or Infinity), after blanks. */
static int
global_parse_float(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	vm_value string;
	char numeral[GLOBAL_NUMERAL_MAX + 1U];
	static const char infinity[] = "Infinity";
	uint32_t index;
	uint32_t mark;
	uint32_t length;
	uint32_t digits;
	uint32_t exponent_digits;
	uint32_t letter;
	uint16_t unit;
	int negative;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps the converted string in a slot during ToString. */
	vm_pin_local(realm->heap, &string);

	/* The string, blanks skipped, and a sign. */
	status = vm_value_to_string(realm, js_argument(args, count, 0), &string);
	if (status != 0)
		return status;
	*result = vm_value_double(NAN);
	text = vm_text_of(string);
	index = global_skip_space(text, 0);
	negative = 0;
	unit = global_unit(text, index);
	if (unit == '-' || unit == '+') {
		if (unit == '-')
			negative = 1;
		index++;
	}

	/* Infinity, spelled out. */
	for (letter = 0; letter < 8U; letter++) {
		unit = global_unit(text, index + letter);
		if (unit != (uint16_t)infinity[letter])
			break;
	}

	/* Infinity with its sign. */
	if (letter == 8U) {
		number = INFINITY;
		if (negative)
			number = -INFINITY;
		*result = vm_value_double(number);
		return 0;
	}

	/* The digits and an optional point with more digits. */
	length = 0;
	digits = global_copy_digits(text, &index, numeral, &length);
	unit = global_unit(text, index);
	if (unit == '.' && length < GLOBAL_NUMERAL_MAX) {
		numeral[length] = '.';
		length++;
		index++;
		digits += global_copy_digits(text, &index, numeral, &length);
	}

	/* No digit: NaN. */
	if (digits == 0)
		return 0;

	/* An exponent only when it has digits. */
	unit = global_unit(text, index);
	if ((unit | 0x20U) == 'e' && length + 2U < GLOBAL_NUMERAL_MAX) {
		mark = length;
		numeral[length] = 'e';
		length++;
		index++;
		unit = global_unit(text, index);
		if (unit == '+' || unit == '-') {
			numeral[length] = (char)unit;
			length++;
			index++;
		}

		/* The exponent digits; none drops the e. */
		exponent_digits = global_copy_digits(text, &index, numeral, &length);
		if (exponent_digits == 0)
			length = mark;
	}

	/* The number, read exactly, with its sign. */
	number = vm_number_parse(numeral, length);
	if (negative)
		number = -number;

	/* Succeeded: the number. */
	*result = vm_value_number(number);
	return 0;
}

/* isNaN(value): whether ToNumber gives NaN. */
static int
global_is_nan(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;

	/* Succeeded: whether it is NaN. */
	*result = vm_value_boolean(number != number);
	return 0;
}

/* isFinite(value): whether ToNumber gives a finite number. */
static int
global_is_finite(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;

	/* Succeeded: whether it is finite. */
	*result = vm_value_boolean(number == number && !isinf(number));
	return 0;
}

/* eval(x): a string evaluated as global code; anything else is returned as it is. */
static int
global_eval(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value source;
	int is_string;
	int is_code;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Anything but a string is its own value, but one the host says stands for code (which args[0] keeps). */
	source = js_argument(args, count, 0);
	*result = source;
	is_code = 0;
	is_string = vm_value_is_string(source);
	if (!is_string) {
		if (realm->code_like != NULL)
			is_code = realm->code_like(realm, source, &source);
		if (!is_code)
			return 0;
	}

	/* The string as global code, with the global object as this. */
	status = global_run_eval(realm, (const struct vm_string *)vm_value_as_cell(source), NULL, VM_VALUE_UNDEFINED,
	    vm_value_cell(realm->shown), is_code, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the completion value. */
	return 0;
}

/* Runs a direct eval of a string (the VM's realm->direct_eval). */
static int
global_direct_eval(
	struct vm_realm *realm,
	vm_value source,
	vm_value record,
	vm_value env,
	vm_value this_value,
	int trusted,
	struct vm_function *caller,
	vm_value *result)
{
	int status;

	/* The string in the scopes of its call. */
	status = global_run_eval(realm, (const struct vm_string *)vm_value_as_cell(source),
	    (const struct vm_string *)vm_value_as_cell(record), env, this_value, trusted, caller, result);
	return status;
}

/*
 * Compiles and runs the code of an eval: an indirect one (record NULL) as
 * global code, a direct one inside the scopes its record describes, in
 * the environment of its call and strict when its caller is; stores the
 * completion value.  A syntax error is thrown as a SyntaxError.  trusted
 * says that the source stood for code by itself.
 */
static int
global_run_eval(
	struct vm_realm *realm,
	const struct vm_string *source,
	const struct vm_string *record,
	vm_value env,
	vm_value this_value,
	int trusted,
	struct vm_function *caller,
	vm_value *result)
{
	struct wb_units units;
	struct js_program program;
	struct js_syntax_error error;
	struct js_eval_site site;
	struct vm_function *function;
	const struct vm_script_source *parent;
	struct vm_script_source *made;
	struct vm_cell *root;
	unsigned how;
	uint16_t flags;
	int kind;
	vm_value caller_value;
	vm_value source_value;
	vm_value record_value;
	unsigned asked;
	size_t mark;
	int status;

	/* The function in use, if any: the one given may have been replaced. */
	if (caller != NULL)
		caller = vm_function_now(caller);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	caller_value = vm_value_cell(caller);
	vm_pin_argument(realm->heap, &caller_value);
	site.env = VM_VALUE_EMPTY;
	if (record != NULL && env != VM_VALUE_UNDEFINED)
		site.env = env;
	vm_pin_argument(realm->heap, &site.env);
	vm_pin_argument(realm->heap, &this_value);
	source_value = vm_value_cell(source);
	vm_pin_argument(realm->heap, &source_value);
	record_value = VM_VALUE_EMPTY;
	if (record != NULL)
		record_value = vm_value_cell(record);
	vm_pin_argument(realm->heap, &record_value);

	/*
	 * The host may refuse to make code out of a string (a Content-Security-Policy without 'unsafe-eval', or one that
	 * requires trusted values); its script may run, so the strings are taken from their slots again after it.
	 */
	*result = VM_VALUE_UNDEFINED;
	if (realm->compile_strings != NULL) {
		asked = 0U;
		if (trusted)
			asked = VM_COMPILE_TRUSTED;
		status = realm->compile_strings(realm, source, asked);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The two strings where they are now: the policy may have made cells. */
	source = (const struct vm_string *)vm_value_as_cell(source_value);
	if (record != NULL)
		record = (const struct vm_string *)vm_value_as_cell(record_value);
	site.record = record;

	/* The source's characters. */
	wb_units_init(&units);
	status = vm_string_append_units(source, &units);
	if (status != 0) {
		wb_units_release(&units);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A developer may ask for the text. */
	global_dump_source(&units);

	/* Strict and scoped as its caller (a direct eval). */
	how = 0;
	if (record != NULL) {
		flags = vm_string_at(record, 0);
		if ((flags & VM_EVAL_RECORD_STRICT) != 0U)
			how |= JS_PARSE_STRICT;
		if ((flags & VM_EVAL_RECORD_SCOPED) != 0U)
			how |= JS_PARSE_SCOPED;
		if ((flags & VM_EVAL_RECORD_NEW_TARGET) != 0U)
			how |= JS_PARSE_NEW_TARGET;
		if ((flags & VM_EVAL_RECORD_FIELD) != 0U)
			how |= JS_PARSE_NO_ARGUMENTS;
		if ((flags & VM_EVAL_RECORD_SUPER) != 0U)
			how |= JS_PARSE_SUPER;
		if ((flags & VM_EVAL_RECORD_SUPER_CALL) != 0U)
			how |= JS_PARSE_SUPER_CALL;
	}

	/* The tree, then the code (the tree's names point into the characters, which are kept until then). */
	status = js_parse(units.data, units.length, how, &program, &error);
	if (status == 0) {
		status = js_compile_eval(realm, &program, &site, &function, &error);
		js_program_release(&program);
	}
	wb_units_release(&units);

	/* A syntax error is a SyntaxError, too deep a source a RangeError; what is not supported yet an Error. */
	if (status == EINVAL) {
		kind = js_syntax_error_kind(&error);
		status = vm_throw_error(realm, kind, error.message);
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A direct eval's code sees its caller's scope objects, and is reported as its source. */
	if (caller_value != VM_VALUE_EMPTY) {
		function->scope = vm_function_now(vm_function_of(caller_value))->scope;
		vm_heap_barrier_value(realm->heap, &function->object.cell, function->scope);
	}

	/*
	 * The code belongs to the script that is running, marked as made at run time.  When none is known it has no URL and no
	 * trust, and is no script's: the incumbent is looked for past it, as it is past code a script did not make.
	 */
	parent = vm_script_source_of(caller_value != VM_VALUE_EMPTY ? vm_function_now(vm_function_of(caller_value))->source : vm_running_source(realm));
	if (parent == NULL && caller_value == VM_VALUE_EMPTY && realm->caller != NULL && realm->caller != realm)
		parent = vm_script_source_of(vm_running_source(realm->caller));
	root = &vm_function_now(function)->object.cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (parent != NULL)
		made = vm_script_source_create(realm->heap, parent->url, parent->base,
		    VM_SOURCE_DYNAMIC | (parent->flags & (VM_SOURCE_MUTED | VM_SOURCE_CSP_TRUSTED | VM_SOURCE_NO_SCRIPT)));
	else
		made = vm_script_source_create(realm->heap, NULL, NULL, VM_SOURCE_DYNAMIC | VM_SOURCE_NO_SCRIPT);
	vm_heap_remove_root(realm->heap, &root);
	if (made == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	js_builtin_source_origin(realm, made);
	vm_function_now(function)->source = vm_value_cell(made);
	vm_heap_barrier(realm->heap, &vm_function_now(function)->object.cell, &made->cell);

	/* The run. */
	status = vm_call(realm, vm_value_cell(function), this_value, NULL, 0, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* Skips white space and line terminators from an index; reports the index after them. */
static uint32_t
global_skip_space(
	const struct vm_text *text,
	uint32_t index)
{
	size_t length;
	uint16_t unit;
	int blank;

	/* While the character is a blank. */
	length = vm_text_length(text);
	while (index < length) {
		unit = vm_text_at(text, index);
		blank = vm_is_space(unit);
		if (!blank)
			break;
		index++;
	}

	/* The first other character. */
	return index;
}

/* Reports a character's digit value in a radix, or -1 when it is not one. */
static int
global_digit(
	uint16_t unit,
	int radix)
{
	int digit;

	/* 0 to 9, then letters of either case. */
	digit = -1;
	if (unit >= '0' && unit <= '9')
		digit = unit - '0';
	if ((unit | 0x20U) >= 'a' && (unit | 0x20U) <= 'z')
		digit = (int)((unit | 0x20U) - 'a') + 10;

	/* Only below the radix. */
	if (digit >= radix)
		return -1;

	/* The value. */
	return digit;
}

/* Defines a function both as a global and on Number (the same function object). */
static int
global_define_both(
	struct vm_realm *realm,
	struct vm_object *number,
	const char *name,
	unsigned length,
	vm_native native)
{
	vm_value function;
	struct vm_function *made;
	vm_value number_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	number_value = vm_value_cell(number);
	vm_pin_argument(realm->heap, &number_value);

	/* The function, then the two properties. */
	error = js_builtin_function(realm, name, length, native, NULL, &made);
	if (error == 0)
		function = vm_value_cell(made);
	if (error == 0)
		error = js_builtin_value(realm, realm->global, name, function, JS_BUILTIN_METHOD);
	if (error == 0)
		error = js_builtin_value(realm, vm_object_of(number_value), name, function, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the function is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports a string's code unit at an index, or 0 past its end. */
static uint16_t
global_unit(
	const struct vm_text *text,
	uint32_t index)
{
	size_t length;

	/* Past the end. */
	length = vm_text_length(text);
	if (index >= length)
		return 0;

	/* The unit. */
	return vm_text_at(text, index);
}

/* Copies a run of decimal digits into a numeral (up to its size); reports how many there were. */
static uint32_t
global_copy_digits(
	const struct vm_text *text,
	uint32_t *index,
	char *numeral,
	uint32_t *length)
{
	uint32_t count;
	uint16_t unit;

	/* Each digit from the index. */
	count = 0;
	for (;;) {
		unit = global_unit(text, *index);
		if (unit < '0' || unit > '9' || *length >= GLOBAL_NUMERAL_MAX)
			break;
		numeral[*length] = (char)unit;
		(*length)++;
		(*index)++;
		count++;
	}

	/* The count. */
	return count;
}
