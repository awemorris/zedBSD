/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Functions compiled when they are first called (lazy.h): which functions
 * become stubs, the stub of one, the records of the scopes around the
 * stubs, and the compile of a stub at its first call.
 */

#include "js/lazy.h"
#include "base/stats.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What the environment variable BROWSER_JS_LAZY asks for when it is set to 1, and what a program does without it. */
#define LAZY_DEFAULT_MODE	JS_LAZY_MODE_OFF

/* The mode in force: -1 until it is first asked for. */
static int lazy_mode = -1;

static void lazy_record_trace(struct vm_heap *heap, struct vm_cell *cell);
static void lazy_record_finalize(struct vm_heap *heap, struct vm_cell *cell);

/* A record's cell: it keeps the record around it, and frees its own arrays. */
static const struct vm_cell_type lazy_record_type = {
	"scope-record", lazy_record_trace, lazy_record_finalize, VM_CELL_LAZY_SWEEP
};

/*
 * Reports whether functions become stubs: BROWSER_JS_LAZY set to 0 (never),
 * 1 (where they can) or 2 or all (each one that can, even where it is
 * likely called at once), or the program's default.
 */
int
js_lazy_mode(void)
{
	const char *value;
	int mode;

	/* Read once. */
	if (lazy_mode >= 0)
		return lazy_mode;
	mode = LAZY_DEFAULT_MODE;
	value = getenv("BROWSER_JS_LAZY");
	if (value != NULL) {
		if (strcmp(value, "0") == 0)
			mode = JS_LAZY_MODE_OFF;
		else if (strcmp(value, "1") == 0)
			mode = JS_LAZY_MODE_ON;
		else if (strcmp(value, "2") == 0 || strcmp(value, "all") == 0)
			mode = JS_LAZY_MODE_ALL;
	}
	lazy_mode = mode;
	return mode;
}

/* Sets whether functions become stubs, over the environment's (for the tools, before any compile). */
void
js_lazy_set_mode(
	int mode)
{
	lazy_mode = mode;
}

/*
 * Tells whether a function's node is written as a stub in the compile in
 * progress: the compile allows stubs, the function has a range of the
 * source to read again, it is not likely called at once, no eval is in it
 * or around it, and it is not in an instance field's initializer.
 */
int
js_lazy_wanted(
	const struct js_compiler *compiler,
	const struct js_node *node)
{
	/* A compile that makes no stubs, and the code around which the scopes are not put back the same way. */
	if (!compiler->lazy || compiler->field_depth != 0U)
		return 0;

	/* Only a function with a range of the source to read again. */
	if (node->kind != JS_NODE_FUNCTION && node->kind != JS_NODE_FUNCTION_DECLARATION)
		return 0;
	if (node->end <= node->offset)
		return 0;
	if (compiler->source == NULL && compiler->source_string == NULL)
		return 0;
	if (node->end > compiler->source_length)
		return 0;

	/* One that is likely called at once is compiled now. */
	if (!compiler->lazy_all && (node->flags & JS_FLAG_EAGER) != 0U)
		return 0;

	/* A function with an eval in it, or around one, whose names the eval sees. */
	if (node->scope == NULL || node->scope->function->contains_eval)
		return 0;

	/* A stub. */
	return 1;
}

/*
 * Reports the flags of a stub's function that a call reads before the
 * function is compiled: they are what its compile's code unit will say.
 */
uint32_t
js_lazy_stub_flags(
	const struct js_node *node)
{
	const struct js_node *parameter;
	uint32_t flags;

	/* Strict mode code. */
	flags = 0;
	if ((node->flags & JS_FLAG_STRICT) != 0U)
		flags |= VM_CODE_STRICT;

	/* A default, a pattern or a rest makes the length shorter than the parameters. */
	for (parameter = node->first; parameter != NULL; parameter = parameter->next) {
		if (parameter->kind != JS_NODE_IDENTIFIER) {
			flags |= VM_CODE_LENGTH;
			break;
		}
	}

	/* An ordinary function (not a method, an accessor, an arrow, a generator or an async function) can be called with new. */
	if ((node->flags & (JS_FLAG_METHOD | JS_FLAG_ARROW | JS_FLAG_GENERATOR | JS_FLAG_ASYNC)) == 0U)
		flags |= VM_CODE_CONSTRUCTOR;

	/* A generator function, or an async function. */
	if ((node->flags & JS_FLAG_GENERATOR) != 0U)
		flags |= VM_CODE_GENERATOR;
	if ((node->flags & JS_FLAG_ASYNC) != 0U)
		flags |= VM_CODE_ASYNC;

	/* Reports the flags. */
	return flags;
}

/*
 * Makes the stub of a function: what a call to it and its closures need
 * before it is compiled, the range of the source it is read again from,
 * and the record of the scopes around it.  name is the name its code unit
 * would have.
 */
struct vm_code *
js_lazy_stub(
	struct js_compiler *compiler,
	struct js_node *node,
	const uint16_t *name,
	size_t name_length)
{
	const struct js_node *parameter;
	struct vm_code model;
	struct vm_code *stub;
	struct js_scope_record *record;
	struct vm_string *string;
	vm_value constant;
	char message[160];
	uint32_t length;
	int counting;
	int error;

	/* The scopes around the function, and the source the compile made its code units share. */
	record = js_scope_record_of(compiler, node->scope);
	memset(&model, 0, sizeof(model));
	model.source = js_emit_source(compiler);
	if (model.source == NULL)
		js_compile_fail(compiler, node, "internal error: a stub without its source");

	/* The parameters the arguments fill, and the length the function reports (the parameters before the first default or rest). */
	length = 0;
	counting = 1;
	for (parameter = node->first; parameter != NULL; parameter = parameter->next) {
		if (parameter->kind == JS_NODE_REST) {
			counting = 0;
			continue;
		}
		model.parameter_count++;
		if (parameter->kind == JS_NODE_ASSIGNMENT_PATTERN)
			counting = 0;
		if (counting)
			length++;
	}
	model.length = length;
	model.flags = js_lazy_stub_flags(node);
	model.source_start = node->offset;
	model.source_end = node->end;
	model.source_line = js_function_start_line(node);
	model.source_column = js_function_start_column(node);
	model.lazy_state = js_function_context(node);

	/* The record is the stub's one constant (none for the program, which has none to make). */
	constant = VM_VALUE_EMPTY;
	if (record != NULL)
		constant = vm_value_cell(record);
	model.constants = &constant;
	model.constant_count = 1;

	/* The name, then the stub. */
	string = vm_string_from_units(compiler->realm->heap, name, name_length);
	if (string == NULL)
		js_compile_out_of_memory(compiler);
	model.name = string;
	error = vm_code_create_stub(compiler->realm->heap, &model, &stub);
	if (error == ENOMEM)
		js_compile_out_of_memory(compiler);
	if (error != 0) {
		snprintf(message, sizeof(message), "internal error: a stub could not be made (%d)", error);
		js_compile_fail(compiler, node, message);
	}
	wb_stats_add(WB_STAT_JS_CODE_STUBS_COUNT, 1);

	/* Succeeded: the stub. */
	return stub;
}

/*
 * Makes the record of a scope, with room for count bindings and their
 * names (a record of nothing for count 0).  The compiler keeps it until
 * the compile ends, so that the collector does not take it before a stub
 * holds it.
 */
struct js_scope_record *
js_lazy_record_new(
	struct js_compiler *compiler,
	struct js_scope_record *parent,
	uint32_t count,
	uint32_t names_length)
{
	struct js_scope_record *record;
	uint32_t size;
	int error;

	/* The cell, kept by the compiler as soon as it is made. */
	record = vm_heap_alloc(compiler->realm->heap, &lazy_record_type, sizeof(*record));
	if (record == NULL)
		js_compile_out_of_memory(compiler);
	record->parent = parent;
	error = wb_vector_push(&compiler->records, &record);
	if (error != 0)
		js_compile_out_of_memory(compiler);
	if (count == 0U)
		return record;

	/* The arrays, each kept as soon as it is made (a failure leaves a record of nothing, which is freed with its cell). */
	size = 4U;
	while (size < count * 2U)
		size *= 2U;
	record->bindings = calloc(count, sizeof(*record->bindings));
	if (record->bindings == NULL)
		js_compile_out_of_memory(compiler);
	record->names = malloc(((size_t)names_length + 1U) * sizeof(uint16_t));
	if (record->names == NULL)
		js_compile_out_of_memory(compiler);
	record->index = calloc(size, sizeof(*record->index));
	if (record->index == NULL)
		js_compile_out_of_memory(compiler);
	record->count = count;
	record->mask = size - 1U;
	record->names_length = names_length;

	/* Succeeded: the record. */
	return record;
}

/* Marks the record around a record. */
static void
lazy_record_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct js_scope_record *record;

	record = (struct js_scope_record *)cell;
	if (record->parent != NULL)
		vm_heap_mark(heap, &record->parent->cell);
}

/* Frees a dead record's arrays (any of them may be missing). */
static void
lazy_record_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct js_scope_record *record;

	UNUSED_PARAMETER(heap);
	record = (struct js_scope_record *)cell;
	free(record->bindings);
	free(record->names);
	free(record->index);
	record->bindings = NULL;
	record->names = NULL;
	record->index = NULL;
}

/*
 * Compiles a stub at its first call: reads the function's text again by
 * itself, puts back the scopes around it from the stub's record, and
 * compiles it into the stub.  Returns 0, VM_THROWN with the error the
 * compile raised (as the language says it: a SyntaxError, or an Error for
 * what is not supported), or ENOMEM; a failure leaves the stub as it was.
 */
int
js_lazy_compile(
	struct vm_realm *realm,
	struct vm_code *stub)
{
	struct js_program program;
	struct js_syntax_error error;
	const struct vm_string *source;
	const uint16_t *units;
	uint16_t *wide;
	size_t length;
	size_t index;
	int64_t started;
	int64_t elapsed;
	int status;

	/* The function's text, in the source the stub keeps. */
	source = stub->source;
	if (source == NULL || stub->source_end <= stub->source_start || stub->source_end > source->length)
		return EINVAL;
	length = (size_t)(stub->source_end - stub->source_start);
	started = wb_stats_now_us();

	/* A wide source has the units; a narrow one's range is widened (the tree points into them until the compile is done). */
	wide = NULL;
	if ((source->flags & VM_STRING_WIDE) != 0U) {
		units = vm_string_units(source) + stub->source_start;
	} else {
		wide = malloc(length * sizeof(uint16_t) + 1U);
		if (wide == NULL)
			return ENOMEM;
		for (index = 0; index < length; index++)
			wide[index] = vm_string_latin1(source)[stub->source_start + index];
		units = wide;
	}

	/* The tree of the function, and its code. */
	status = js_parse_lazy(units, length, stub->source_start, stub->source_line, stub->source_column, stub->lazy_state, &program, &error);
	if (status == 0) {
		status = js_compile_stub(realm, &program, stub, &error);
		js_program_release(&program);
	}
	free(wide);

	/* What it took. */
	elapsed = wb_stats_now_us() - started;
	wb_stats_add(WB_STAT_JS_LAZY_COUNT, 1);
	wb_stats_add(WB_STAT_JS_LAZY_US, elapsed);
	wb_stats_max(WB_STAT_JS_LAZY_MAX_US, elapsed);
	wb_stats_add(WB_STAT_JS_LAZY_UNITS, (int64_t)length);

	/* A syntax error is a SyntaxError; what is not supported yet an Error. */
	if (status == EINVAL && error.unsupported)
		return vm_throw_error(realm, VM_ERROR_PLAIN, error.message);
	if (status == EINVAL)
		return vm_throw_error(realm, VM_ERROR_SYNTAX, error.message);

	/* Succeeded or ran out of memory. */
	return status;
}

/*
 * Compiles every stub in a code unit and in the units it makes, in the
 * order its constants have, so that the code can be compared with the code
 * of a whole compile.
 */
int
js_lazy_compile_all(
	struct vm_realm *realm,
	struct vm_code *code)
{
	struct vm_cell *cell;
	struct vm_code *inner;
	uint32_t index;
	int status;

	/* Each unit among the constants: compiled when it is a stub, then its own units. */
	for (index = 0; index < code->constant_count; index++) {
		if (!vm_value_is_cell(code->constants[index]))
			continue;
		cell = vm_value_as_cell(code->constants[index]);
		if (cell->type != &vm_code_type)
			continue;
		inner = (struct vm_code *)cell;
		if ((inner->flags & VM_CODE_LAZY) != 0U) {
			status = js_lazy_compile(realm, inner);
			if (status != 0)
				return status;
		}
		status = js_lazy_compile_all(realm, inner);
		if (status != 0)
			return status;
	}

	/* Succeeded: no stub is left in the unit. */
	return 0;
}
