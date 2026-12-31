/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation of one entry point into a SPIR-V module: its start and its
 * end, the memory it takes, the instructions and the blocks every part
 * writes, and the limits of what a module may be.
 *
 * Every part writes into one emitter.  A part that cannot go on jumps back to
 * wgsl_emit (wgsl_emit_refuse), so nothing between has to report an error.
 */

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* SPIR-V's GLSL.std.450 instructions are written with OpExtInst; these operands precede theirs. */
#define EMIT_EXT_BEFORE		2U

/* The most operands of an instruction that are collected on the stack; longer ones come from the arena. */
#define EMIT_OPERANDS		16U

/* The control of a function and of a selection that asks for nothing. */
#define EMIT_CONTROL_NONE	0U

static void emit_translate(struct wgsl_emitter *emitter, struct wgsl_emitted *emitted);
static void emit_tables(struct wgsl_emitter *emitter);
static void emit_main(struct wgsl_emitter *emitter);
static void emit_finish(struct wgsl_emitter *emitter, struct wgsl_emitted *emitted);
static int emit_failed(struct wgsl_emitter *emitter, const char **why);
static void emit_destroy(struct wgsl_emitter *emitter);

/*
 * Translates the entry point of a request into a SPIR-V module.
 *
 * Gives 0 and the module, which wgsl_emitted_release frees; EINVAL for the
 * page's mistake and ENOTSUP for what this browser cannot translate, each
 * with a static text in *why; or ENOMEM.
 */
int
wgsl_emit(
	const struct wgsl_emit_request *request,
	struct wgsl_emitted *emitted,
	const char **why)
{
	struct wgsl_emitter *emitter;
	int status;

	/* Nothing is given until the module is whole. */
	memset(emitted, 0, sizeof(*emitted));
	*why = NULL;

	/* The emitter holds everything the translation allocates but the module it gives. */
	emitter = calloc(1U, sizeof(*emitter));
	if (emitter == NULL)
		return ENOMEM;
	emitter->request = request;
	emitter->validated = request->validated;
	emitter->checked = request->validated->checked;
	emitter->tree = request->validated->checked->module;
	emitter->arena.failure = &emitter->failure;
	wb_vector_init(&emitter->inputs, sizeof(struct wgsl_io));
	wb_vector_init(&emitter->outputs, sizeof(struct wgsl_io));

	/* What the overrides make is worked out first; a mistake in it needs no translation. */
	status = wgsl_override_evaluate(request, &emitter->overridden, why);
	if (status != 0) {
		emit_destroy(emitter);
		return status;
	}

	/* A step that gives up comes back here. */
	if (setjmp(emitter->failure) != 0) {
		status = emit_failed(emitter, why);
		emit_destroy(emitter);
		return status;
	}

	/* Writes the module. */
	emit_translate(emitter, emitted);
	emit_destroy(emitter);

	/* Succeeded: the module is the caller's. */
	return 0;
}

/*
 * Frees the words of a module wgsl_emit gave.
 */
void
wgsl_emitted_release(
	struct wgsl_emitted *emitted)
{
	/* The words are the only allocation. */
	free(emitted->words);
	memset(emitted, 0, sizeof(*emitted));
}

/*
 * Gives the translation up with a status and a static text, jumping back to
 * wgsl_emit.
 */
PORTABLE_NORETURN void
wgsl_emit_refuse(
	struct wgsl_emitter *emitter,
	int status,
	const char *why)
{
	/* The status wgsl_emit reports; the arena keeps the text. */
	emitter->status = status;
	glsl_give_up(&emitter->arena, why);
}

/*
 * Counts one statement or expression being written; wgsl_emit_leave ends it.
 */
void
wgsl_emit_count(
	struct wgsl_emitter *emitter)
{
	/* Function calls grow the work by powers of two, so it is bounded apart from the words. */
	emitter->steps++;
	if (emitter->steps > WGSL_EMIT_STEPS)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LARGE);

	/* The stack each nested one takes is bounded as well. */
	emitter->depth++;
	if (emitter->depth > WGSL_EMIT_DEPTH)
		wgsl_emit_refuse(emitter, ENOTSUP, WGSL_EMIT_LARGE);
}

/*
 * Ends a statement or expression that wgsl_emit_count counted.
 */
void
wgsl_emit_leave(
	struct wgsl_emitter *emitter)
{
	/* One fewer is open. */
	emitter->depth--;
}

/*
 * Adds an instruction with a result to the body and gives the result's id.
 * The operands are those after the result id.
 */
uint32_t
wgsl_emit_op(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	uint32_t type_id,
	const uint32_t *operands,
	uint32_t count)
{
	uint32_t small[EMIT_OPERANDS];
	uint32_t *words;
	uint32_t id;

	/* A struct of many members is built from as many operands. */
	words = small;
	if (count + 2U > EMIT_OPERANDS)
		words = glsl_alloc(&emitter->arena, ((size_t)count + 2U) * sizeof(*words));

	/* The result type, the new result id and the operands. */
	id = glsl_module_id(&emitter->module);
	words[0] = type_id;
	words[1] = id;
	if (count != 0U)
		memcpy(words + 2, operands, (size_t)count * sizeof(*words));
	glsl_words_add(&emitter->module, &emitter->module.body, opcode, words, count + 2U);

	/* Succeeded: the result's id. */
	return id;
}

/*
 * Adds an instruction without a result to the body.
 */
void
wgsl_emit_void(
	struct wgsl_emitter *emitter,
	uint32_t opcode,
	const uint32_t *operands,
	uint32_t count)
{
	/* The operands are the whole instruction. */
	glsl_words_add(&emitter->module, &emitter->module.body, opcode, operands, count);
}

/*
 * Adds one instruction of GLSL.std.450 and gives its result's id.
 */
uint32_t
wgsl_emit_ext(
	struct wgsl_emitter *emitter,
	uint32_t number,
	uint32_t type_id,
	const uint32_t *operands,
	uint32_t count)
{
	uint32_t small[EMIT_OPERANDS];
	uint32_t *words;
	uint32_t id;

	/* The set, the instruction's number and then its operands. */
	words = small;
	if (count + EMIT_EXT_BEFORE > EMIT_OPERANDS)
		words = glsl_alloc(&emitter->arena, ((size_t)count + EMIT_EXT_BEFORE) * sizeof(*words));
	words[0] = emitter->module.std450;
	words[1] = number;
	if (count != 0U)
		memcpy(words + EMIT_EXT_BEFORE, operands, (size_t)count * sizeof(*words));
	id = wgsl_emit_op(emitter, SPV_OP_EXT_INST, type_id, words, count + EMIT_EXT_BEFORE);

	/* Succeeded: the result's id. */
	return id;
}

/*
 * Starts the block of a label.
 */
void
wgsl_emit_block(
	struct wgsl_emitter *emitter,
	uint32_t label)
{
	/* OpLabel, after which the block takes instructions. */
	wgsl_emit_void(emitter, SPV_OP_LABEL, &label, 1U);
	emitter->block_open = 1U;
}

/*
 * Ends the current block with a branch to a label.
 */
void
wgsl_emit_branch(
	struct wgsl_emitter *emitter,
	uint32_t label)
{
	/* OpBranch; the block takes nothing more. */
	wgsl_emit_void(emitter, SPV_OP_BRANCH, &label, 1U);
	emitter->block_open = 0U;
}

/*
 * Ends the current block with a branch to one of two labels.
 */
void
wgsl_emit_fork(
	struct wgsl_emitter *emitter,
	uint32_t condition,
	uint32_t yes,
	uint32_t no)
{
	uint32_t operands[3];

	/* OpBranchConditional; the block takes nothing more. */
	operands[0] = condition;
	operands[1] = yes;
	operands[2] = no;
	wgsl_emit_void(emitter, SPV_OP_BRANCH_CONDITIONAL, operands, 3U);
	emitter->block_open = 0U;
}

/*
 * Says where the paths of a fork that follows meet again.
 */
void
wgsl_emit_merge(
	struct wgsl_emitter *emitter,
	uint32_t label)
{
	uint32_t operands[2];

	/* OpSelectionMerge, asking for nothing. */
	operands[0] = label;
	operands[1] = EMIT_CONTROL_NONE;
	wgsl_emit_void(emitter, SPV_OP_SELECTION_MERGE, operands, 2U);
}

/*
 * Makes a variable of the function, with a constant for its first value or 0
 * for none, and gives its id.
 */
uint32_t
wgsl_emit_local(
	struct wgsl_emitter *emitter,
	uint32_t type_id,
	uint32_t initial)
{
	uint32_t operands[4];
	uint32_t pointer;
	uint32_t id;
	unsigned count;

	/* The pointer type of the variable, declared once. */
	operands[0] = 0U;
	operands[1] = SPV_STORAGE_FUNCTION;
	operands[2] = type_id;
	pointer = glsl_module_declare(&emitter->module, SPV_OP_TYPE_POINTER, operands, 3U, 0);

	/* The variables go at the start of the first block (glsl_module_finish). */
	id = glsl_module_id(&emitter->module);
	operands[0] = pointer;
	operands[1] = id;
	operands[2] = SPV_STORAGE_FUNCTION;
	operands[3] = initial;
	count = 4U;
	if (initial == 0U)
		count = 3U;
	glsl_words_add(&emitter->module, &emitter->module.variables, SPV_OP_VARIABLE, operands, count);

	/* Succeeded: the variable. */
	return id;
}

/* Writes the module of the request into the words the caller gets. */
static void
emit_translate(
	struct wgsl_emitter *emitter,
	struct wgsl_emitted *emitted)
{
	/* The builder, bounded as a web page's module is. */
	glsl_module_init(&emitter->module, &emitter->arena);
	emitter->module.limited = 1;

	/* What is known about each node and type, and what each node does. */
	emit_tables(emitter);
	wgsl_emit_effects(emitter);

	/* The buffers, which the statements name. */
	wgsl_emit_resources(emitter);

	/* The function main, its inputs, its statements and its outputs. */
	emit_main(emitter);

	/* The entry point, its modes and the words. */
	wgsl_emit_entry(emitter);
	emit_finish(emitter, emitted);
}

/* Makes the arrays the parts of the translation fill, all zero. */
static void
emit_tables(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_checked *checked;
	size_t nodes;
	size_t types;
	size_t values;
	uint32_t form;

	/* One entry for each node, each type and each value of the module. */
	checked = emitter->checked;
	nodes = emitter->tree->node_count;
	types = (size_t)WGSL_FIRST_MADE_TYPE + checked->types.types.count;
	values = checked->values.values.count + 1U;

	for (form = 0U; form < WGSL_FORM_COUNT; form++)
		emitter->types[form] = glsl_alloc(&emitter->arena, types * sizeof(uint32_t));
	emitter->widths = glsl_alloc(&emitter->arena, types * sizeof(*emitter->widths));
	emitter->constants = glsl_alloc(&emitter->arena, values * sizeof(*emitter->constants));
	emitter->variables = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->variables));
	emitter->values = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->values));
	emitter->paths = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->paths));
	emitter->handles = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->handles));
	emitter->arguments = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->arguments));
	emitter->effects = glsl_alloc(&emitter->arena, nodes * sizeof(*emitter->effects));
}

/* Writes the function main: its declaration, what it takes, its statements and what it gives. */
static void
emit_main(
	struct wgsl_emitter *emitter)
{
	uint32_t operands[3];
	uint32_t void_type;
	uint32_t function_type;
	uint32_t label;
	uint32_t result;

	/* The type of a function of nothing that gives nothing. */
	operands[0] = 0U;
	void_type = glsl_module_declare(&emitter->module, SPV_OP_TYPE_VOID, operands, 1U, 0);
	operands[0] = 0U;
	operands[1] = void_type;
	function_type = glsl_module_declare(&emitter->module, SPV_OP_TYPE_FUNCTION, operands, 2U, 0);

	/* The function and its first block, whose first words the variables follow. */
	operands[0] = EMIT_CONTROL_NONE;
	operands[1] = function_type;
	emitter->main_id = wgsl_emit_op(emitter, SPV_OP_FUNCTION, void_type, operands, 2U);
	label = glsl_module_id(&emitter->module);
	wgsl_emit_block(emitter, label);

	/* The values the entry point's parameters have, and the private variables' first values. */
	wgsl_emit_inputs(emitter);
	wgsl_emit_privates(emitter);

	/* The entry point's body, written as a call's is. */
	result = wgsl_emit_body(emitter, emitter->request->entry->function);

	/* The outputs are written once, at the end. */
	wgsl_emit_outputs(emitter, result);
	wgsl_emit_void(emitter, SPV_OP_RETURN, NULL, 0U);
	wgsl_emit_void(emitter, SPV_OP_FUNCTION_END, NULL, 0U);
}

/* Joins the module and copies its words out of the arena. */
static void
emit_finish(
	struct wgsl_emitter *emitter,
	struct wgsl_emitted *emitted)
{
	uint32_t *joined;
	uint32_t *words;
	size_t count;

	/* The sections in the order SPIR-V wants them. */
	count = 0U;
	joined = glsl_module_finish(&emitter->module, &count);

	/* The words outlive the arena. */
	words = malloc(count * sizeof(*words));
	if (words == NULL)
		glsl_give_up(&emitter->arena, NULL);
	memcpy(words, joined, count * sizeof(*words));

	/* Succeeded: the module is given. */
	emitted->words = words;
	emitted->count = count;
	memcpy(emitted->size, emitter->size, sizeof(emitted->size));
	emitted->shared = emitter->shared;
}

/* The status and the text of a translation that gave up. */
static int
emit_failed(
	struct wgsl_emitter *emitter,
	const char **why)
{
	/* An allocation that failed gives no reason. */
	if (emitter->arena.reason == NULL)
		return ENOMEM;

	/* The module builder gives a module up only for its size, with no status of its own. */
	if (emitter->status == 0) {
		*why = WGSL_EMIT_LARGE;
		return ENOTSUP;
	}

	/* What a step refused. */
	*why = emitter->arena.reason;

	/* Succeeded: the status the step asked for. */
	return emitter->status;
}

/* Frees what one translation allocated. */
static void
emit_destroy(
	struct wgsl_emitter *emitter)
{
	/* The overrides' values, the vectors, the arena and the emitter itself. */
	wgsl_overridden_release(&emitter->overridden);
	wb_vector_release(&emitter->inputs);
	wb_vector_release(&emitter->outputs);
	glsl_arena_free(&emitter->arena);
	free(emitter);
}
