/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning a validated function of a module into the code unit of raw numbers
 * that the virtual machine runs (wasm/compile.h).
 *
 * The body is read once, and the operand stack of the module's instructions is
 * kept as a list of where each value is now: in its own register, which
 * follows from its kind and its height, or still in a local, or a constant.
 * The last two need no instruction until the value is used; an instruction
 * whose result goes into a local at once writes the local itself.  The
 * registers of a frame are the number parameters, the number locals and the
 * number stack, then the reference parameters, locals and stack; a reference
 * register is written from zero and moved past the number registers at the
 * end, when their count is known.
 *
 * A try's body is a range of words with a handler that goes to its catches,
 * which are ordinary branches: each compares the exception's tag and takes
 * what it carries.  The exception is a value of the stack under the values of
 * the catches, so a branch out of them copies its values over it.  A
 * try_table's body is a range with a handler too; the clauses are written
 * after the body, when the block closes, each as a test, the values it gives
 * and a branch to its label.
 *
 * The time and the memory are in proportion to the bytes of the body and the
 * words of the code, however deep the blocks and however high the stack.
 */

#include "wasm/compile.h"
#include "wasm/validate.h"
#include "vm/raw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room of each growing list at first. */
#define COMPILE_FIRST_ROOM	64U

/*
 * Whether a local.set right after the instruction that made its value has
 * that instruction write the local itself.  A test defines it as a variable
 * of its own, to compare the code with and without.
 */
#ifndef COMPILE_RETARGET
#define COMPILE_RETARGET	1
#endif

/* Where a value of the stack is now. */
#define COMPILE_OWN		0U
#define COMPILE_LOCAL		1U
#define COMPILE_CONSTANT	2U

/* The kinds of an instruction of the table in compile-ops.inc. */
#define COMPILE_KIND_NONE	0
#define COMPILE_KIND_NUMERIC	1
#define COMPILE_KIND_LOAD	2
#define COMPILE_KIND_STORE	3

/*
 * One value of the stack: where it is now.  Its own register follows from its
 * kind and height.  The values that are one local are chained from the top
 * down, so that a write of the local can move just those.
 */
struct compile_value {
	uint8_t reference;		/* its kind */
	uint8_t place;			/* COMPILE_OWN, COMPILE_LOCAL or COMPILE_CONSTANT */
	uint8_t wide;			/* a constant of 64 bits */
	uint32_t height;		/* among the values of its kind */
	uint32_t older;			/* the value below that is the same local, or WASM_NONE */
	uint64_t value;			/* the local, or the constant's bits */
};

/* One local of the function, the parameters first: its register and the topmost value that is it. */
struct compile_local {
	uint8_t reference;
	uint32_t reg;			/* a number register, or one of the references counted from zero */
	uint32_t top;			/* the value, or WASM_NONE */
};

/* The types a block takes or gives, and how many of them are references. */
struct compile_types {
	const uint8_t *types;
	uint32_t count;
	uint32_t references;
};

/* One open block: what opened it, where its values start and what a branch to it needs. */
struct compile_block {
	uint32_t opcode;		/* WASM_OP_BLOCK, LOOP, IF, ELSE, TRY, CATCH, CATCH_ALL or TRY_TABLE; the function's is BLOCK */
	struct compile_types takes;
	struct compile_types gives;
	uint32_t value_base;		/* the values below what it takes */
	uint32_t number_base;		/* the number values among them */
	uint32_t reference_base;	/* and the references */
	uint32_t start;			/* where a loop begins, in words */
	uint32_t patches;		/* the branches that wait for its end, or WASM_NONE */
	uint32_t else_patch;		/* the branch of an if to its other arm, or WASM_NONE */
	uint32_t table_serial;		/* the br_table that last looked at it */
	uint32_t table_target;		/* where that br_table copies for it, or WASM_NONE to go straight there */
	uint32_t body_start;		/* a try: where its body begins, in words */
	uint32_t waiting;		/* a try whose body is open: the handlers whose landing its catches give, a list, or WASM_NONE */
	uint32_t waiting_last;		/* the last of them */
	uint32_t outer_try;		/* the nearest block outside this one that is a try whose body is open, or WASM_NONE */
	uint32_t next_clause;		/* a catch: the branch to the next clause, or WASM_NONE */
	struct wasm_span clauses;	/* a try_table: its clauses, still encoded */
	uint32_t clause_count;		/* and how many */
};

/* A handler being made: its landing and its register are known when the catches of the try it goes to begin. */
struct compile_handler {
	uint32_t start;
	uint32_t end;
	uint32_t landing;
	uint32_t reg;			/* among the references, counted from zero */
	uint32_t next;			/* the next that waits for the same try, or WASM_NONE */
};

/*
 * One branch whose target is not yet known: the word its difference goes into,
 * where its instruction starts, and the next branch that waits for the same
 * block.
 */
struct compile_patch {
	uint32_t word;
	uint32_t from;
	uint32_t next;
};

/*
 * The state of turning one function into code: the module, the reader over the
 * body, the instruction being turned, the locals, the values of the stack, the
 * open blocks and the words written.  dead says that the rest of the block is
 * never run and is skipped, with skip_depth counting the blocks opened inside
 * it.  error is 0 until something fails, and is then the answer.
 */
struct compile_state {
	const struct wasm_module *module;
	struct wasm_reader reader;
	struct wasm_instruction instruction;
	struct wasm_error message;
	const uint32_t *type_ids;	/* the process's number of each function type of the module */
	struct compile_local *locals;
	uint32_t local_count;
	uint32_t number_parameters;
	uint32_t number_base;		/* the number registers before the stack: parameters and locals */
	uint32_t reference_base;	/* the same for references */
	struct compile_value *values;
	uint32_t value_count;
	uint32_t value_room;
	uint32_t number_height;
	uint32_t reference_height;
	uint32_t number_max;
	uint32_t reference_max;
	uint32_t settled;		/* how many values from the bottom are in their own registers for certain */
	uint32_t result_word;		/* the word of the last instruction that names the register it wrote, or WASM_NONE */
	uint32_t result_shift;		/* where in the word */
	uint32_t result_value;		/* the place on the stack of the value it made */
	int result_test;		/* that instruction is a comparison of i32s or eqz, its first word the result's */
	struct compile_block *blocks;
	uint32_t block_count;
	uint32_t block_room;
	struct compile_patch *patches;
	uint32_t patch_count;
	uint32_t patch_room;
	uint32_t table_serial;		/* the number of the br_table being written */
	struct compile_handler *handlers;
	uint32_t handler_count;
	uint32_t handler_room;
	uint32_t leaving;		/* the handlers of delegations out of the function, a list, or WASM_NONE */
	uint32_t leaving_last;
	uint32_t *words;
	uint32_t word_count;
	uint32_t word_room;
	uint32_t skip_depth;
	int dead;
	int error;
};

/* The one-type lists of the blocks whose type is a single value type. */
static const uint8_t compile_single_types[] = {
	WASM_TYPE_I32,
	WASM_TYPE_I64,
	WASM_TYPE_F32,
	WASM_TYPE_F64,
	WASM_TYPE_FUNCREF,
	WASM_TYPE_EXTERNREF,
	WASM_TYPE_EXNREF
};

static struct compile_types compile_types_of(const uint8_t *types, uint32_t count);
static void compile_function(struct compile_state *state, uint32_t function);
static void compile_locals(struct compile_state *state, uint32_t function);
static void compile_finish(struct compile_state *state, uint32_t function, const uint32_t *type_ids, struct vm_code *model);
static void compile_release(struct compile_state *state);
static void compile_patch_references(struct compile_state *state, uint32_t numbers);
static void compile_add_references(struct compile_state *state, uint32_t offset, uint32_t numbers);
static void compile_emit(struct compile_state *state, uint32_t word);
static void compile_one(struct compile_state *state, uint32_t operation, uint32_t a);
static void compile_two(struct compile_state *state, uint32_t operation, uint32_t a, uint32_t second);
static void compile_three(struct compile_state *state, uint32_t operation, uint32_t a, uint32_t second, uint32_t third);
static uint32_t compile_register(const struct compile_state *state, uint32_t index);
static int compile_push(struct compile_state *state, int reference, uint32_t place, uint32_t wide, uint64_t value);
static int compile_push_own(struct compile_state *state, int reference);
static void compile_pop(struct compile_state *state);
static int compile_require(struct compile_state *state, uint32_t count);
static int compile_take(struct compile_state *state, uint32_t count, uint32_t *registers);
static void compile_result(struct compile_state *state, uint32_t word, uint32_t shift);
static int compile_retarget(struct compile_state *state, const struct compile_local *local, const struct compile_value *value);
static void compile_constant(struct compile_state *state, uint32_t dest, uint32_t wide, uint64_t bits);
static void compile_move(struct compile_state *state, int reference, uint32_t dest, uint32_t source);
static void compile_place(struct compile_state *state, uint32_t index, uint32_t dest);
static uint32_t compile_use(struct compile_state *state, uint32_t index);
static int compile_push_block(struct compile_state *state, uint32_t opcode, struct compile_types takes, struct compile_types gives);
static void compile_settle(struct compile_state *state, uint32_t from);
static uint32_t compile_patch_new(struct compile_state *state, uint32_t word, uint32_t from);
static void compile_patch_resolve(struct compile_state *state, uint32_t patch);
static void compile_target(struct compile_state *state, struct compile_block *block, uint32_t word, uint32_t from);
static void compile_jump(struct compile_state *state, struct compile_block *block);
static struct compile_types compile_label_types(const struct compile_block *block);
static int compile_heights_differ(const struct compile_state *state, const struct compile_block *block, struct compile_types types);
static int compile_needs_copies(const struct compile_state *state, const struct compile_block *block, struct compile_types types);
static void compile_copies(struct compile_state *state, const struct compile_block *block, struct compile_types types);
static void compile_return(struct compile_state *state);
static void compile_block_type(struct compile_state *state, struct compile_types *takes, struct compile_types *gives);
static void compile_open(struct compile_state *state);
static void compile_else(struct compile_state *state);
static void compile_close(struct compile_state *state);
static void compile_try_table_close(struct compile_state *state);
static void compile_catch(struct compile_state *state, const struct wasm_clause *clause, uint32_t exception);
static void compile_join(struct compile_state *state);
static uint32_t compile_exception_register(const struct compile_state *state, const struct compile_block *block);
static uint32_t compile_handler_new(struct compile_state *state, uint32_t start);
static void compile_wait(struct compile_state *state, uint32_t to, uint32_t first, uint32_t last);
static void compile_land(struct compile_state *state, uint32_t first, uint32_t landing, uint32_t reg);
static void compile_body_close(struct compile_state *state);
static void compile_clause(struct compile_state *state);
static void compile_clause_test(struct compile_state *state, struct compile_block *block);
static void compile_clause_end(struct compile_state *state);
static void compile_delegate(struct compile_state *state);
static void compile_throw(struct compile_state *state);
static void compile_rethrow(struct compile_state *state);
static void compile_throw_ref(struct compile_state *state);
static void compile_leave(struct compile_state *state);
static struct compile_types compile_tag_types(const struct compile_state *state, uint32_t tag);
static struct compile_block *compile_label(struct compile_state *state, uint32_t depth);
static void compile_branch(struct compile_state *state);
static void compile_branch_if(struct compile_state *state);
static void compile_branch_table(struct compile_state *state);
static int compile_skip(struct compile_state *state, uint32_t code);
static void compile_end(struct compile_state *state);
static void compile_call(struct compile_state *state);
static uint32_t compile_call_operation(uint32_t operation, int tail);
static void compile_step(struct compile_state *state);
static void compile_step_plain(struct compile_state *state);
static int compile_classify(uint32_t code, uint32_t *operation);
static void compile_numeric(struct compile_state *state, uint32_t operation);
static uint32_t compile_immediate(uint32_t operation);
static int compile_is_test(uint32_t operation);
static uint32_t compile_made_test(const struct compile_state *state);
static uint32_t compile_condition(struct compile_state *state, uint32_t made, uint32_t condition, int taken, uint32_t *from);
static uint32_t compile_branch_operation(uint32_t comparison, int taken);
static void compile_load(struct compile_state *state, uint32_t operation);
static void compile_store(struct compile_state *state, uint32_t operation);
static void compile_select(struct compile_state *state);
static void compile_local_step(struct compile_state *state);
static void compile_store_local(struct compile_state *state, uint32_t index, struct compile_value value);
static void compile_global(struct compile_state *state);
static void compile_reference(struct compile_state *state);
static void compile_table(struct compile_state *state);
static void compile_bulk(struct compile_state *state);

/*
 * Turns a function the module defines, which wasm_module_check has passed,
 * into a model of a code unit of raw numbers.
 *
 * The model's words and handlers are allocated, and wasm_compiled_free frees them; its
 * registers, shape and type are set, type_ids having the number of each
 * function type of the module in the process.  Returns 0; E2BIG for a
 * function that needs more registers or words than a code unit has; ENOMEM;
 * EINVAL for a body that was not checked.  Nothing is left allocated on an
 * error.
 */
int
wasm_function_compile(
	const struct wasm_module *module,
	uint32_t function,
	const uint32_t *type_ids,
	struct vm_code *model)
{
	struct compile_state state;
	int error;

	/* Starts with an empty model; only a function with a body has code. */
	memset(model, 0, sizeof(*model));
	if (function >= module->function_count || module->functions[function].import != WASM_NONE)
		return EINVAL;

	/* Reads the body and writes the words. */
	memset(&state, 0, sizeof(state));
	state.module = module;
	state.type_ids = type_ids;
	state.result_word = WASM_NONE;
	state.leaving = WASM_NONE;
	state.reader.bytes = module->bytes;
	state.reader.error = &state.message;
	compile_function(&state, function);

	/* Makes the model of what was written. */
	if (state.error == 0)
		compile_finish(&state, function, type_ids, model);

	/* Frees the lists; the words are the model's when it was made. */
	error = state.error;
	compile_release(&state);
	if (error != 0)
		return error;

	/* Succeeded: the model is made. */
	return 0;
}

/*
 * Frees the words of a model that wasm_function_compile made.
 */
void
wasm_compiled_free(
	struct vm_code *model)
{
	/* The words and the handlers are the only allocations of a model. */
	free(model->words);
	free(model->handlers);
	model->words = NULL;
	model->word_count = 0U;
	model->handlers = NULL;
	model->handler_count = 0U;
}

/*
 * Makes the unit of a function type that calls the host's function of number
 * host and returns what it gave.
 *
 * Its arguments and results are in the first registers of each kind, as many
 * of each as the larger of the two, so CALL_HOST and RETURN are all of it.
 * shape is the type's (wasm_signature_shape) and type_id its number in the
 * process.  The words are allocated, and wasm_compiled_free frees them.
 * Returns 0 or ENOMEM.
 */
int
wasm_host_call_compile(
	uint64_t shape,
	uint32_t type_id,
	uint32_t host,
	struct vm_code *model)
{
	uint32_t *words;
	uint32_t numbers;
	uint32_t results;
	uint32_t references;
	uint32_t reference_results;

	/* The registers of each kind: the larger of the parameters and the results. */
	memset(model, 0, sizeof(*model));
	numbers = (uint32_t)shape & 0xFFFFU;
	results = (uint32_t)(shape >> 16) & 0xFFFFU;
	references = (uint32_t)(shape >> 32) & 0xFFFFU;
	reference_results = (uint32_t)(shape >> 48) & 0xFFFFU;
	if (results > numbers)
		numbers = results;
	if (reference_results > references)
		references = reference_results;

	/* The call of the host, then the return of what it wrote. */
	words = malloc(4U * sizeof(*words));
	if (words == NULL)
		return ENOMEM;

	words[0] = VM_RAW_WORD(VM_RAW_CALL_HOST, 0U);
	words[1] = host;
	words[2] = VM_RAW_WORD(VM_RAW_RETURN, 0U);
	words[3] = numbers;

	model->words = words;
	model->word_count = 4U;
	model->register_count = numbers + references;
	model->raw_numbers = numbers;
	model->raw_shape = shape;
	model->raw_type = type_id;
	model->flags = VM_CODE_WASM | VM_CODE_RAW;

	/* Succeeded: the unit is made. */
	return 0;
}

/*
 * Tells what a call of a function type takes and gives (VM_RAW_SHAPE).
 */
uint64_t
wasm_signature_shape(
	const struct wasm_module *module,
	uint32_t type)
{
	const struct wasm_signature *signature;
	struct compile_types parameters;
	struct compile_types results;

	/* Counts the references of the parameters and of the results. */
	signature = &module->types[type];
	parameters = compile_types_of(module->value_types + signature->first, signature->parameters);
	results = compile_types_of(module->value_types + signature->first + signature->parameters, signature->results);

	/* Succeeded: the shape of the type. */
	return VM_RAW_SHAPE(parameters.count - parameters.references, results.count - results.references,
			    parameters.references, results.references);
}

/* A list of types with its references counted. */
static struct compile_types
compile_types_of(
	const uint8_t *types,
	uint32_t count)
{
	struct compile_types list;
	uint32_t index;
	int reference;

	/* Counts the references. */
	list.types = types;
	list.count = count;
	list.references = 0U;
	for (index = 0U; index < count; index++) {
		reference = wasm_type_is_reference(types[index]);
		if (reference != 0)
			list.references++;
	}

	/* Succeeded: the list. */
	return list;
}

/* Writes the words of a function: its locals zeroed, then each instruction until the outermost block ends. */
static void
compile_function(
	struct compile_state *state,
	uint32_t function)
{
	const struct wasm_function *entry;
	const struct wasm_signature *signature;
	struct compile_types takes;
	struct compile_types gives;
	uint32_t type;
	uint32_t zeroed;
	int status;

	/* The body begins with the declarations of the locals. */
	entry = &state->module->functions[function];
	state->reader.at = entry->body.offset;
	state->reader.end = entry->body.offset + entry->body.length;
	compile_locals(state, function);
	if (state->error != 0)
		return;

	/* The whole function is a block that gives its results. */
	type = entry->type;
	signature = &state->module->types[type];
	takes = compile_types_of(NULL, 0U);
	gives = compile_types_of(state->module->value_types + signature->first + signature->parameters, signature->results);
	status = compile_push_block(state, WASM_OP_BLOCK, takes, gives);
	if (status != 0)
		return;

	/* The number locals that are no parameters start at zero; the frame's maker nulls the references. */
	zeroed = state->number_base - state->number_parameters;
	if (zeroed != 0U)
		compile_two(state, VM_RAW_ENTER, state->number_parameters, zeroed);

	/* The last end closes the outermost block. */
	while (state->error == 0 && state->block_count != 0U) {
		status = wasm_instruction_read(&state->reader, &state->instruction);
		if (status != 0) {
			state->error = EINVAL;
			break;
		}

		compile_step(state);
	}
}

/* Reads the locals and gives each its register: the parameters first, the numbers and references apart. */
static void
compile_locals(
	struct compile_state *state,
	uint32_t function)
{
	const struct wasm_signature *signature;
	struct compile_local *local;
	uint8_t *types;
	uint32_t count;
	uint32_t index;
	int reference;
	int status;

	/* The types of the parameters and the locals. */
	status = wasm_body_locals(&state->reader, state->module, function, &types, &count);
	if (status != 0) {
		state->error = status;
		return;
	}

	state->locals = malloc(((size_t)count + 1U) * sizeof(*state->locals));
	if (state->locals == NULL) {
		free(types);
		state->error = ENOMEM;
		return;
	}

	/* Each takes the next register of its kind, the parameters first. */
	signature = &state->module->types[state->module->functions[function].type];
	state->local_count = count;
	for (index = 0U; index < count; index++) {
		local = &state->locals[index];
		reference = wasm_type_is_reference(types[index]);
		local->reference = (uint8_t)reference;
		local->top = WASM_NONE;
		if (reference != 0) {
			local->reg = state->reference_base++;
			continue;
		}

		local->reg = state->number_base++;
		if (index < signature->parameters)
			state->number_parameters++;
	}

	free(types);
}

/* Makes the model of the words written: the counts of registers, the shape and the type. */
static void
compile_finish(
	struct compile_state *state,
	uint32_t function,
	const uint32_t *type_ids,
	struct vm_code *model)
{
	const struct compile_handler *kept;
	struct vm_handler *handlers;
	uint32_t type;
	uint32_t numbers;
	uint32_t references;
	uint32_t index;

	/* A frame has at most the registers a 16-bit number names. */
	numbers = state->number_base + state->number_max;
	references = state->reference_base + state->reference_max;
	if (numbers + references > VM_RAW_REGISTERS_MAX) {
		state->error = E2BIG;
		return;
	}

	/* The reference registers go after the number registers. */
	if (references != 0U)
		compile_patch_references(state, numbers);

	/* The handlers, each with its register past the number registers, in the order they were made. */
	handlers = NULL;
	if (state->handler_count != 0U) {
		handlers = malloc((size_t)state->handler_count * sizeof(*handlers));
		if (handlers == NULL) {
			state->error = ENOMEM;
			return;
		}

		for (index = 0U; index < state->handler_count; index++) {
			kept = &state->handlers[index];
			handlers[index].start = kept->start;
			handlers[index].end = kept->end;
			handlers[index].handler = kept->landing;
			handlers[index].exception_register = numbers + kept->reg;
		}
	}

	/* The words are the model's from here on. */
	type = state->module->functions[function].type;
	model->words = state->words;
	model->word_count = state->word_count;
	model->register_count = numbers + references;
	model->raw_numbers = numbers;
	model->raw_shape = wasm_signature_shape(state->module, type);
	model->raw_type = type_ids[type];
	model->flags = VM_CODE_WASM | VM_CODE_RAW;
	model->handlers = handlers;
	model->handler_count = state->handler_count;
	state->words = NULL;
}

/* Frees what a translation holds, but not the words a model took. */
static void
compile_release(
	struct compile_state *state)
{
	free(state->locals);
	free(state->values);
	free(state->blocks);
	free(state->patches);
	free(state->handlers);
	free(state->words);
}

/* Moves every reference register of the code past the number registers, walking the instructions. */
static void
compile_patch_references(
	struct compile_state *state,
	uint32_t numbers)
{
	uint32_t offset;
	uint32_t operation;
	uint32_t length;

	/* Each instruction in turn. */
	for (offset = 0U; offset < state->word_count; offset += length) {
		operation = state->words[offset] & 0xFFFFU;
		length = vm_raw_ops[operation].words;
		if (operation == VM_RAW_BR_TABLE)
			length = state->words[offset + 1U] + 3U;
		compile_add_references(state, offset, numbers);
	}
}

/* Moves the reference registers one instruction names past the number registers. */
static void
compile_add_references(
	struct compile_state *state,
	uint32_t offset,
	uint32_t numbers)
{
	const char *token;
	uint32_t operation;
	uint32_t index;

	/* The instructions whose operands the table cannot say name their references' first register. */
	operation = state->words[offset] & 0xFFFFU;
	token = vm_raw_ops[operation].operands;
	if (*token == 'C') {
		if (operation == VM_RAW_RETURN)
			state->words[offset + 1U] += numbers;
		/* Through a table the word's high half is the index's number register; the sum stays in the low half. */
		if (operation == VM_RAW_CALL_WIDE || operation == VM_RAW_CALL_INDIRECT_WIDE)
			state->words[offset + 3U] += numbers;
		if (operation == VM_RAW_RETURN_CALL_WIDE || operation == VM_RAW_RETURN_CALL_INDIRECT_WIDE)
			state->words[offset + 3U] += numbers;
		if (operation == VM_RAW_THROW)
			state->words[offset + 2U] += numbers;
		/* The first reference register and the exception's share the word. */
		if (operation == VM_RAW_TAG_TAKE)
			state->words[offset + 2U] += VM_RAW_WORD(numbers, numbers);
		return;
	}

	/* The register in the first word's high half. */
	if (*token == 'e' || *token == 's')
		state->words[offset] += numbers << 16;
	token++;

	/* Each further word, a space apart: two register halves where the token is two letters. */
	for (index = 1U; *token != '\0'; index++) {
		token++;
		if (*token == 'I' || *token == 'J' || *token == 'G' || *token == 'H' ||
		    *token == 'F' || *token == 'T' || *token == 'L' || *token == 'D' || *token == 'X') {
			token++;
			continue;
		}

		if (token[0] == 'e' || token[0] == 's')
			state->words[offset + index] += numbers;
		if (token[1] == 'e' || token[1] == 's')
			state->words[offset + index] += numbers << 16;
		token += 2;
	}
}

/* Appends a word, noting the error of too many words or no memory. */
static void
compile_emit(
	struct compile_state *state,
	uint32_t word)
{
	uint32_t *words;
	uint32_t room;

	/* After a failure nothing more is written. */
	if (state->error != 0)
		return;

	/* A code unit has a most number of words. */
	if (state->word_count >= WASM_COMPILE_MAX_WORDS) {
		state->error = E2BIG;
		return;
	}

	if (state->word_count == state->word_room) {
		room = COMPILE_FIRST_ROOM;
		if (state->word_room != 0U)
			room = state->word_room * 2U;
		words = realloc(state->words, (size_t)room * sizeof(*words));
		if (words == NULL) {
			state->error = ENOMEM;
			return;
		}

		state->words = words;
		state->word_room = room;
	}

	state->words[state->word_count++] = word;
}

/* Appends an instruction of one word. */
static void
compile_one(
	struct compile_state *state,
	uint32_t operation,
	uint32_t a)
{
	/* A new instruction: no earlier one's result may be moved any more. */
	state->result_word = WASM_NONE;
	compile_emit(state, VM_RAW_WORD(operation, a));
}

/* Appends an instruction of two words. */
static void
compile_two(
	struct compile_state *state,
	uint32_t operation,
	uint32_t a,
	uint32_t second)
{
	compile_one(state, operation, a);
	compile_emit(state, second);
}

/* Appends an instruction of three words. */
static void
compile_three(
	struct compile_state *state,
	uint32_t operation,
	uint32_t a,
	uint32_t second,
	uint32_t third)
{
	compile_two(state, operation, a, second);
	compile_emit(state, third);
}

/* The own register of a value of the stack: a number register, or a reference one counted from zero. */
static uint32_t
compile_register(
	const struct compile_state *state,
	uint32_t index)
{
	const struct compile_value *value;

	value = &state->values[index];
	if (value->reference != 0U)
		return state->reference_base + value->height;

	/* A number's. */
	return state->number_base + value->height;
}

/* Pushes a value of a kind, at a place; a local's value joins the chain of that local. */
static int
compile_push(
	struct compile_state *state,
	int reference,
	uint32_t place,
	uint32_t wide,
	uint64_t value)
{
	struct compile_value *values;
	struct compile_value *pushed;
	uint32_t room;
	uint32_t base;
	uint32_t height;

	/* Its own register must be one a 16-bit number names. */
	base = state->number_base;
	height = state->number_height;
	if (reference != 0) {
		base = state->reference_base;
		height = state->reference_height;
	}

	if (base + height >= VM_RAW_REGISTERS_MAX) {
		state->error = E2BIG;
		return E2BIG;
	}

	if (state->value_count == state->value_room) {
		room = COMPILE_FIRST_ROOM;
		if (state->value_room != 0U)
			room = state->value_room * 2U;
		values = realloc(state->values, (size_t)room * sizeof(*values));
		if (values == NULL) {
			state->error = ENOMEM;
			return ENOMEM;
		}

		state->values = values;
		state->value_room = room;
	}

	pushed = &state->values[state->value_count];
	pushed->reference = (uint8_t)reference;
	pushed->place = (uint8_t)place;
	pushed->wide = (uint8_t)wide;
	pushed->height = height;
	pushed->older = WASM_NONE;
	pushed->value = value;

	/* A value that is a local goes on top of that local's chain. */
	if (place == COMPILE_LOCAL) {
		pushed->older = state->locals[value].top;
		state->locals[value].top = state->value_count;
	}

	state->value_count++;
	if (reference != 0) {
		state->reference_height++;
		if (state->reference_height > state->reference_max)
			state->reference_max = state->reference_height;
	} else {
		state->number_height++;
		if (state->number_height > state->number_max)
			state->number_max = state->number_height;
	}

	/* Succeeded: the value is on the stack. */
	return 0;
}

/* Pushes a value an instruction writes into its own register. */
static int
compile_push_own(
	struct compile_state *state,
	int reference)
{
	int status;

	status = compile_push(state, reference, COMPILE_OWN, 0U, 0U);
	if (status != 0)
		return status;

	/* Succeeded: its register is compile_register of the top. */
	return 0;
}

/* Takes the value on top away. */
static void
compile_pop(
	struct compile_state *state)
{
	const struct compile_value *value;

	/* The top value of a local's chain is the chain's head, which goes. */
	state->value_count--;
	value = &state->values[state->value_count];
	if (value->place == COMPILE_LOCAL)
		state->locals[value->value].top = value->older;

	if (value->reference != 0U) {
		state->reference_height--;
	} else {
		state->number_height--;
	}

	if (state->settled > state->value_count)
		state->settled = state->value_count;
}

/* Checks that the block has count values to take; a body that was checked always does. */
static int
compile_require(
	struct compile_state *state,
	uint32_t count)
{
	const struct compile_block *block;

	block = &state->blocks[state->block_count - 1U];
	if (state->value_count - block->value_base < count) {
		state->error = EINVAL;
		return EINVAL;
	}

	/* Succeeded: the values are there. */
	return 0;
}

/*
 * Takes the count values on top for an instruction that reads them, lowest
 * first, giving in registers where it reads each.  The registers of the values
 * popped are not written before the instruction reads them.
 */
static int
compile_take(
	struct compile_state *state,
	uint32_t count,
	uint32_t *registers)
{
	uint32_t index;
	int status;

	status = compile_require(state, count);
	if (status != 0)
		return status;

	/* Each is read where it is; a constant is written to its own register first. */
	for (index = 0U; index < count; index++)
		registers[index] = compile_use(state, state->value_count - count + index);

	/* Then they leave the stack. */
	for (index = 0U; index < count; index++)
		compile_pop(state);

	/* Succeeded: the registers to read are known. */
	return 0;
}

/*
 * Notes that the instruction just written names, in the word at the shift, the
 * register of the value now on top, so that a local.set of it may name the
 * local instead.  Every instruction of the loop's reads all it reads before it
 * writes, so the local may be among its operands.
 */
static void
compile_result(
	struct compile_state *state,
	uint32_t word,
	uint32_t shift)
{
	state->result_word = word;
	state->result_shift = shift;
	state->result_value = state->value_count - 1U;
	state->result_test = 0;
}

/*
 * Has the instruction that made a value, just popped, write a local instead,
 * when it was the last one written: no copy and no label came after it.
 * Returns 1 when it does.
 */
static int
compile_retarget(
	struct compile_state *state,
	const struct compile_local *local,
	const struct compile_value *value)
{
	uint32_t mask;

	if (COMPILE_RETARGET == 0)
		return 0;

	/* A value that is a local or a constant has no instruction of its own. */
	if (value->place != COMPILE_OWN)
		return 0;

	/* The last instruction must have made this value. */
	if (state->result_word >= state->word_count || state->result_value != state->value_count)
		return 0;

	/* The register's half of the word names the local. */
	mask = 0xFFFFU << state->result_shift;
	state->words[state->result_word] = (state->words[state->result_word] & ~mask) | (local->reg << state->result_shift);
	state->result_word = WASM_NONE;

	/* Succeeded: the local is written. */
	return 1;
}

/* Writes a constant into a register. */
static void
compile_constant(
	struct compile_state *state,
	uint32_t dest,
	uint32_t wide,
	uint64_t bits)
{
	if (wide != 0U) {
		compile_three(state, VM_RAW_CONST64, dest, (uint32_t)bits, (uint32_t)(bits >> 32));
		return;
	}

	compile_two(state, VM_RAW_CONST32, dest, (uint32_t)bits);
}

/* Writes a copy of a register, unless it is the same register. */
static void
compile_move(
	struct compile_state *state,
	int reference,
	uint32_t dest,
	uint32_t source)
{
	if (dest == source)
		return;

	if (reference != 0) {
		compile_two(state, VM_RAW_REF_MOVE, dest, source);
		return;
	}

	compile_two(state, VM_RAW_MOVE, dest, source);
}

/* Writes what puts the value of the stack at index into a register of its kind, changing nothing of the stack. */
static void
compile_place(
	struct compile_state *state,
	uint32_t index,
	uint32_t dest)
{
	const struct compile_value *value;
	uint32_t source;

	/* By where the value is now. */
	value = &state->values[index];
	if (value->place == COMPILE_CONSTANT) {
		compile_constant(state, dest, value->wide, value->value);
		return;
	}

	if (value->place == COMPILE_LOCAL) {
		source = state->locals[value->value].reg;
	} else {
		source = compile_register(state, index);
	}

	compile_move(state, value->reference, dest, source);
}

/* The register an instruction reads the value at index from; a constant is written to its own register first. */
static uint32_t
compile_use(
	struct compile_state *state,
	uint32_t index)
{
	const struct compile_value *value;
	uint32_t own;

	/* A local's value is read where the local is. */
	value = &state->values[index];
	if (value->place == COMPILE_LOCAL)
		return state->locals[value->value].reg;

	own = compile_register(state, index);
	if (value->place == COMPILE_CONSTANT)
		compile_constant(state, own, value->wide, value->value);

	/* Succeeded: the register that has the value. */
	return own;
}

/*
 * Puts every value from index on into its own register.  It goes from the top
 * down, so that a local's value is the head of its chain when it leaves it.
 */
static void
compile_settle(
	struct compile_state *state,
	uint32_t from)
{
	struct compile_value *value;
	uint32_t index;
	uint32_t own;

	/* Each value that is elsewhere. */
	for (index = state->value_count; index > from; index--) {
		value = &state->values[index - 1U];
		if (value->place == COMPILE_OWN)
			continue;

		own = compile_register(state, index - 1U);
		compile_place(state, index - 1U, own);
		if (value->place == COMPILE_LOCAL)
			state->locals[value->value].top = value->older;
		value->place = COMPILE_OWN;
	}

	/* The values from the bottom are in their own registers when those below from were. */
	if (from <= state->settled)
		state->settled = state->value_count;
}

/* Opens a block, whose values start below what it takes. */
static int
compile_push_block(
	struct compile_state *state,
	uint32_t opcode,
	struct compile_types takes,
	struct compile_types gives)
{
	struct compile_block *blocks;
	struct compile_block *block;
	const struct compile_block *parent;
	uint32_t room;

	if (state->block_count == state->block_room) {
		room = COMPILE_FIRST_ROOM;
		if (state->block_room != 0U)
			room = state->block_room * 2U;
		blocks = realloc(state->blocks, (size_t)room * sizeof(*blocks));
		if (blocks == NULL) {
			state->error = ENOMEM;
			return ENOMEM;
		}

		state->blocks = blocks;
		state->block_room = room;
	}

	block = &state->blocks[state->block_count];
	memset(block, 0, sizeof(*block));
	block->opcode = opcode;
	block->takes = takes;
	block->gives = gives;
	block->value_base = state->value_count - takes.count;
	block->number_base = state->number_height - (takes.count - takes.references);
	block->reference_base = state->reference_height - takes.references;
	block->patches = WASM_NONE;
	block->else_patch = WASM_NONE;
	block->body_start = state->word_count;
	block->waiting = WASM_NONE;
	block->waiting_last = WASM_NONE;
	block->next_clause = WASM_NONE;

	/* The block around it does not change while this one is open, so its answer stands. */
	block->outer_try = WASM_NONE;
	if (state->block_count != 0U) {
		parent = &state->blocks[state->block_count - 1U];
		if (parent->opcode == WASM_OP_TRY) {
			block->outer_try = state->block_count - 1U;
		} else {
			block->outer_try = parent->outer_try;
		}
	}

	state->block_count++;

	/* Succeeded: the block is open. */
	return 0;
}

/* Keeps a branch whose target is not known yet; its number, or WASM_NONE with the error set. */
static uint32_t
compile_patch_new(
	struct compile_state *state,
	uint32_t word,
	uint32_t from)
{
	struct compile_patch *patches;
	uint32_t room;

	if (state->patch_count == state->patch_room) {
		room = COMPILE_FIRST_ROOM;
		if (state->patch_room != 0U)
			room = state->patch_room * 2U;
		patches = realloc(state->patches, (size_t)room * sizeof(*patches));
		if (patches == NULL) {
			state->error = ENOMEM;
			return WASM_NONE;
		}

		state->patches = patches;
		state->patch_room = room;
	}

	state->patches[state->patch_count].word = word;
	state->patches[state->patch_count].from = from;
	state->patches[state->patch_count].next = WASM_NONE;

	/* Succeeded: the branch waits under its number. */
	return state->patch_count++;
}

/* Points a kept branch at the next word to be written. */
static void
compile_patch_resolve(
	struct compile_state *state,
	uint32_t patch)
{
	const struct compile_patch *branch;

	/* A branch whose words were not written has nothing to point. */
	branch = &state->patches[patch];
	if (branch->word >= state->word_count)
		return;

	state->words[branch->word] = state->word_count - branch->from;
}

/*
 * Points a branch's word at the label of a block: the start of a loop, which
 * is known, or the end of any other block, which the branch waits for.
 */
static void
compile_target(
	struct compile_state *state,
	struct compile_block *block,
	uint32_t word,
	uint32_t from)
{
	uint32_t patch;

	if (block->opcode == WASM_OP_LOOP) {
		if (word < state->word_count)
			state->words[word] = block->start - from;
		return;
	}

	patch = compile_patch_new(state, word, from);
	if (patch == WASM_NONE)
		return;

	state->patches[patch].next = block->patches;
	block->patches = patch;
}

/* Writes a branch to a block's label that is always taken. */
static void
compile_jump(
	struct compile_state *state,
	struct compile_block *block)
{
	uint32_t from;

	from = state->word_count;
	compile_two(state, VM_RAW_JUMP, 0U, 0U);
	compile_target(state, block, from + 1U, from);
}

/* What a branch to a block's label carries: a loop's takes, any other's gives. */
static struct compile_types
compile_label_types(
	const struct compile_block *block)
{
	if (block->opcode == WASM_OP_LOOP)
		return block->takes;

	/* What the block gives. */
	return block->gives;
}

/* Says whether the values a branch carries are not where the block's label wants them in height. */
static int
compile_heights_differ(
	const struct compile_state *state,
	const struct compile_block *block,
	struct compile_types types)
{
	uint32_t numbers;

	numbers = types.count - types.references;
	if (numbers != 0U && state->number_height - numbers != block->number_base)
		return 1;
	if (types.references != 0U && state->reference_height - types.references != block->reference_base)
		return 1;

	/* The heights are the label's. */
	return 0;
}

/* Says whether a branch needs any copy: the heights differ, or a value it carries is not in its own register. */
static int
compile_needs_copies(
	const struct compile_state *state,
	const struct compile_block *block,
	struct compile_types types)
{
	uint32_t index;
	int differ;

	differ = compile_heights_differ(state, block, types);
	if (differ != 0)
		return 1;

	/* The values below settled are in their own registers. */
	index = state->value_count - types.count;
	if (index < state->settled)
		index = state->settled;
	for (; index < state->value_count; index++) {
		if (state->values[index].place != COMPILE_OWN)
			return 1;
	}

	/* The values are where the label wants them. */
	return 0;
}

/*
 * Writes the copies of the values a branch carries to the registers its label
 * wants, from the lowest up: a value's own register is never below the one it
 * goes to, so no copy destroys a value not yet copied.  Nothing of the stack
 * changes.
 */
static void
compile_copies(
	struct compile_state *state,
	const struct compile_block *block,
	struct compile_types types)
{
	uint32_t number;
	uint32_t reference;
	uint32_t index;
	uint32_t dest;

	number = state->number_base + block->number_base;
	reference = state->reference_base + block->reference_base;
	for (index = state->value_count - types.count; index < state->value_count; index++) {
		if (state->values[index].reference != 0U) {
			dest = reference++;
		} else {
			dest = number++;
		}

		compile_place(state, index, dest);
	}
}

/*
 * Writes a return of the function's results, which are on top of the stack,
 * changing nothing of the stack, so that a branch that may not be taken can
 * return too.  A single result that is still a local is returned from the
 * local's register.
 */
static void
compile_return(
	struct compile_state *state)
{
	const struct compile_types *results;
	const struct compile_value *value;
	uint32_t index;
	uint32_t first;
	uint32_t reference_first;
	uint32_t own;
	int status;

	results = &state->blocks[0].gives;
	status = compile_require(state, results->count);
	if (status != 0)
		return;

	/* A single result still in a local is returned from it. */
	if (results->count == 1U) {
		value = &state->values[state->value_count - 1U];
		if (value->place == COMPILE_LOCAL) {
			first = 0U;
			reference_first = 0U;
			if (value->reference != 0U) {
				reference_first = state->locals[value->value].reg;
			} else {
				first = state->locals[value->value].reg;
			}

			compile_two(state, VM_RAW_RETURN, first, reference_first);
			return;
		}
	}

	/* The others go into their own registers, which follow one another by kind. */
	for (index = state->value_count - results->count; index < state->value_count; index++) {
		own = compile_register(state, index);
		compile_place(state, index, own);
	}

	first = state->number_base + state->number_height - (results->count - results->references);
	reference_first = state->reference_base + state->reference_height - results->references;
	compile_two(state, VM_RAW_RETURN, first, reference_first);
}

/*
 * The end of the outermost block: a return of the results, which is written
 * even when nothing reaches it, so that the code cannot run off its end.
 */
static void
compile_end(
	struct compile_state *state)
{
	const struct compile_types *results;
	uint32_t index;
	int reference;
	int status;

	/* Code that is not reached has no values: the results stand for them. */
	results = &state->blocks[0].gives;
	if (state->dead != 0) {
		while (state->value_count > 0U)
			compile_pop(state);
		for (index = 0U; index < results->count; index++) {
			reference = wasm_type_is_reference(results->types[index]);
			status = compile_push_own(state, reference);
			if (status != 0)
				return;
		}
	}

	compile_return(state);
	if (state->leaving != WASM_NONE)
		compile_leave(state);
	state->block_count = 0U;
}

/* What a block, loop or if takes and gives, from its block type. */
static void
compile_block_type(
	struct compile_state *state,
	struct compile_types *takes,
	struct compile_types *gives)
{
	const struct wasm_signature *signature;
	int64_t block;
	uint32_t index;

	block = state->instruction.block;
	*takes = compile_types_of(NULL, 0U);
	*gives = compile_types_of(NULL, 0U);
	if (block == WASM_BLOCK_EMPTY)
		return;

	/* A function type gives both lists. */
	if ((block & WASM_BLOCK_NUMBER) != 0) {
		block &= ~WASM_BLOCK_NUMBER;
		if (block >= (int64_t)state->module->type_count) {
			state->error = EINVAL;
			return;
		}

		signature = &state->module->types[block];
		*takes = compile_types_of(state->module->value_types + signature->first, signature->parameters);
		*gives = compile_types_of(state->module->value_types + signature->first + signature->parameters, signature->results);
		return;
	}

	/* A value type gives one value. */
	for (index = 0U; index < sizeof(compile_single_types); index++) {
		if ((int64_t)compile_single_types[index] == block) {
			*gives = compile_types_of(&compile_single_types[index], 1U);
			return;
		}
	}

	state->error = EINVAL;
}

/*
 * block, loop, if, try and try_table: every value of the stack goes into its own register, so
 * that nothing inside can change what is below the block, and an if branches
 * past its first arm when its condition is zero.
 */
static void
compile_open(
	struct compile_state *state)
{
	struct compile_types takes;
	struct compile_types gives;
	struct compile_block *block;
	uint32_t code;
	uint32_t condition;
	uint32_t made;
	uint32_t target;
	uint32_t from;
	int status;

	code = state->instruction.info->code;
	compile_block_type(state, &takes, &gives);
	if (state->error != 0)
		return;

	/* The condition of an if is above what the block takes; its register is chosen first. */
	condition = 0U;
	made = WASM_NONE;
	if (code == WASM_OP_IF) {
		status = compile_require(state, takes.count + 1U);
		if (status != 0)
			return;

		made = compile_made_test(state);
		condition = compile_use(state, state->value_count - 1U);
		compile_pop(state);
	}

	status = compile_require(state, takes.count);
	if (status != 0)
		return;

	compile_settle(state, state->settled);
	status = compile_push_block(state, code, takes, gives);
	if (status != 0)
		return;

	/* A loop's label is here, so what came before is not the last instruction on every way in. */
	state->result_word = WASM_NONE;
	block = &state->blocks[state->block_count - 1U];
	block->start = state->word_count;
	if (code == WASM_OP_TRY_TABLE) {
		block->clauses = state->instruction.targets;
		block->clause_count = state->instruction.index;
	}

	if (code != WASM_OP_IF)
		return;

	/* The branch past the first arm, taken when the condition is zero. */
	target = compile_condition(state, made, condition, 0, &from);
	block->else_patch = compile_patch_new(state, target, from);
}

/* else: the first arm jumps past the second, which starts with what the block takes. */
static void
compile_else(
	struct compile_state *state)
{
	struct compile_block *block;
	uint32_t index;
	int reference;
	int status;

	block = &state->blocks[state->block_count - 1U];
	if (block->opcode != WASM_OP_IF) {
		state->error = EINVAL;
		return;
	}

	/* What the first arm gives stays in its own registers for the end. */
	if (state->dead == 0) {
		compile_settle(state, block->value_base);
		compile_jump(state, block);
	}

	/* The other arm starts as the first did: what it takes is still in the registers. */
	while (state->value_count > block->value_base)
		compile_pop(state);
	for (index = 0U; index < block->takes.count; index++) {
		reference = wasm_type_is_reference(block->takes.types[index]);
		status = compile_push_own(state, reference);
		if (status != 0)
			return;
	}

	state->settled = state->value_count;
	if (block->else_patch != WASM_NONE)
		compile_patch_resolve(state, block->else_patch);
	block->else_patch = WASM_NONE;
	block->opcode = WASM_OP_ELSE;
	state->dead = 0;

	/* The other arm's start is a label: no earlier instruction's result may be moved. */
	state->result_word = WASM_NONE;
}

/*
 * The end of a block inside the function.  A try with no catch hands what
 * waits for it to the try around it; a try with catches ends its last clause;
 * a try_table writes its clauses.
 */
static void
compile_close(
	struct compile_state *state)
{
	struct compile_block *block;

	block = &state->blocks[state->block_count - 1U];
	if (block->opcode == WASM_OP_CATCH || block->opcode == WASM_OP_CATCH_ALL) {
		compile_clause_end(state);
		return;
	}

	if (block->opcode == WASM_OP_TRY_TABLE) {
		compile_try_table_close(state);
		return;
	}

	if (state->dead == 0)
		compile_settle(state, block->value_base);
	if (block->opcode == WASM_OP_TRY)
		compile_wait(state, block->outer_try, block->waiting, block->waiting_last);
	compile_join(state);
}

/*
 * The end of a try_table: the body jumps to the end, its range becomes a
 * handler, and the clauses are written where the handler lands, with the
 * exception in the register above what is below the block.  The block is
 * taken off the list while they are written, as their labels are counted
 * outside it.  An exception that no clause takes is thrown again.
 */
static void
compile_try_table_close(
	struct compile_state *state)
{
	struct compile_block *block;
	struct wasm_reader clauses;
	struct wasm_clause clause;
	uint32_t handler;
	uint32_t exception;
	uint32_t index;
	int all;
	int status;

	block = &state->blocks[state->block_count - 1U];
	if (state->dead == 0) {
		compile_settle(state, block->value_base);
		if (block->clause_count != 0U)
			compile_jump(state, block);
	}

	/* A body with no instruction, or a try_table with no clause, catches nothing: only the ways into the end are left. */
	handler = WASM_NONE;
	if (block->clause_count != 0U)
		handler = compile_handler_new(state, block->body_start);
	if (handler == WASM_NONE) {
		compile_join(state);
		return;
	}

	/* The handler waits for no block: it lands here, in the order the blocks close, inner before outer. */
	while (state->value_count > block->value_base)
		compile_pop(state);
	status = compile_push_own(state, 1);
	if (status != 0)
		return;

	exception = compile_exception_register(state, block);
	compile_land(state, handler, state->word_count, exception);
	state->dead = 0;
	state->settled = state->value_count;
	state->result_word = WASM_NONE;

	/* The clauses, in order, up to one that takes every exception. */
	clauses = state->reader;
	clauses.at = block->clauses.offset;
	clauses.end = block->clauses.offset + block->clauses.length;
	all = 0;
	state->block_count--;
	for (index = 0U; index < block->clause_count && all == 0 && state->error == 0; index++) {
		status = wasm_clause_read(&clauses, &clause);
		if (status != 0) {
			state->error = EINVAL;
			break;
		}

		compile_catch(state, &clause, exception);
		if (clause.kind == WASM_CLAUSE_CATCH_ALL || clause.kind == WASM_CLAUSE_CATCH_ALL_REF)
			all = 1;
	}

	state->block_count++;
	if (state->error != 0)
		return;

	if (all == 0)
		compile_one(state, VM_RAW_THROW_REF, exception);
	compile_join(state);
}

/*
 * One clause of a try_table: the branch past it for another tag, the values it
 * gives, and the branch to its label.  The values it pushed are taken off
 * again for the next.
 */
static void
compile_catch(
	struct compile_state *state,
	const struct wasm_clause *clause,
	uint32_t exception)
{
	struct compile_block *target;
	struct compile_types takes;
	struct compile_types types;
	uint32_t held;
	uint32_t answer;
	uint32_t from;
	uint32_t unless;
	uint32_t first;
	uint32_t reference_first;
	uint32_t counts;
	uint32_t index;
	uint32_t own;
	int reference;
	int status;

	/* A clause of a tag is skipped for an exception of another one, and gives what its tag carries. */
	held = state->value_count;
	unless = WASM_NONE;
	if (clause->kind == WASM_CLAUSE_CATCH || clause->kind == WASM_CLAUSE_CATCH_REF) {
		takes = compile_tag_types(state, clause->tag);
		status = compile_push_own(state, 0);
		if (status != 0)
			return;

		answer = compile_register(state, state->value_count - 1U);
		compile_pop(state);
		compile_three(state, VM_RAW_TAG_TEST, answer, exception, clause->tag);
		from = state->word_count;
		compile_two(state, VM_RAW_BR_UNLESS, answer, 0U);
		unless = compile_patch_new(state, from + 1U, from);

		first = state->number_base + state->number_height;
		reference_first = state->reference_base + state->reference_height;
		for (index = 0U; index < takes.count; index++) {
			reference = wasm_type_is_reference(takes.types[index]);
			status = compile_push_own(state, reference);
			if (status != 0)
				return;
		}

		if (takes.count != 0U) {
			counts = VM_RAW_WORD(takes.count - takes.references, takes.references);
			compile_three(state, VM_RAW_TAG_TAKE, first, counts, VM_RAW_WORD(reference_first, exception));
			compile_emit(state, clause->tag);
		}
	}

	/* The _ref kinds give the exception itself after that. */
	if (clause->kind == WASM_CLAUSE_CATCH_REF || clause->kind == WASM_CLAUSE_CATCH_ALL_REF) {
		status = compile_push_own(state, 1);
		if (status != 0)
			return;

		own = compile_register(state, state->value_count - 1U);
		compile_move(state, 1, own, exception);
	}

	state->settled = state->value_count;

	/* The branch to the label; to the function's own block it is a return. */
	target = compile_label(state, clause->label);
	if (target == NULL)
		return;

	if (target == &state->blocks[0]) {
		compile_return(state);
	} else {
		types = compile_label_types(target);
		status = compile_require(state, types.count);
		if (status != 0)
			return;

		compile_copies(state, target, types);
		compile_jump(state, target);
	}

	while (state->value_count > held)
		compile_pop(state);
	state->settled = state->value_count;
	if (unless != WASM_NONE)
		compile_patch_resolve(state, unless);
}

/* The ways into a block's end meet with the values the block gives in their own registers. */
static void
compile_join(
	struct compile_state *state)
{
	struct compile_block *block;
	uint32_t patch;
	uint32_t index;
	int reference;
	int status;

	block = &state->blocks[state->block_count - 1U];

	/* An if with no else goes here when its condition is zero, with what it takes where it gives it. */
	if (block->else_patch != WASM_NONE)
		compile_patch_resolve(state, block->else_patch);

	/* The branches to the block. */
	for (patch = block->patches; patch != WASM_NONE; patch = state->patches[patch].next)
		compile_patch_resolve(state, patch);

	/* The end is a label, so what came before is not the last instruction on every way in. */
	state->result_word = WASM_NONE;

	/* What the block gives goes onto the block around it. */
	while (state->value_count > block->value_base)
		compile_pop(state);
	state->block_count--;
	for (index = 0U; index < block->gives.count; index++) {
		reference = wasm_type_is_reference(block->gives.types[index]);
		status = compile_push_own(state, reference);
		if (status != 0)
			return;
	}

	state->settled = state->value_count;
	state->dead = 0;
}

/* The reference register, among the references, that holds the exception of a try's catches. */
static uint32_t
compile_exception_register(
	const struct compile_state *state,
	const struct compile_block *block)
{
	/* The first reference above what the try takes, under the values of the catches. */
	return state->reference_base + block->reference_base;
}

/* Keeps a handler of the range from start to here; its number, or WASM_NONE for an empty range or no memory. */
static uint32_t
compile_handler_new(
	struct compile_state *state,
	uint32_t start)
{
	struct compile_handler *handlers;
	struct compile_handler *handler;
	uint32_t room;

	/* A range with no instruction catches nothing. */
	if (start >= state->word_count || state->error != 0)
		return WASM_NONE;

	if (state->handler_count == state->handler_room) {
		room = COMPILE_FIRST_ROOM;
		if (state->handler_room != 0U)
			room = state->handler_room * 2U;
		handlers = realloc(state->handlers, (size_t)room * sizeof(*handlers));
		if (handlers == NULL) {
			state->error = ENOMEM;
			return WASM_NONE;
		}

		state->handlers = handlers;
		state->handler_room = room;
	}

	handler = &state->handlers[state->handler_count];
	handler->start = start;
	handler->end = state->word_count;
	handler->landing = 0U;
	handler->reg = 0U;
	handler->next = WASM_NONE;

	/* Succeeded: the handler waits under its number. */
	return state->handler_count++;
}

/*
 * Puts a list of handlers, from first to last, at the end of those waiting for
 * the block to (WASM_NONE: for the function, which throws again).
 */
static void
compile_wait(
	struct compile_state *state,
	uint32_t to,
	uint32_t first,
	uint32_t last)
{
	uint32_t *head;
	uint32_t *tail;

	if (first == WASM_NONE)
		return;

	head = &state->leaving;
	tail = &state->leaving_last;
	if (to != WASM_NONE) {
		head = &state->blocks[to].waiting;
		tail = &state->blocks[to].waiting_last;
	}

	if (*head == WASM_NONE) {
		*head = first;
	} else {
		state->handlers[*tail].next = first;
	}

	*tail = last;
}

/* Gives the landing and the register to each handler of a list. */
static void
compile_land(
	struct compile_state *state,
	uint32_t first,
	uint32_t landing,
	uint32_t reg)
{
	struct compile_handler *handler;
	uint32_t index;

	/* Each is landed once: its list is dropped after. */
	for (index = first; index != WASM_NONE; index = handler->next) {
		handler = &state->handlers[index];
		handler->landing = landing;
		handler->reg = reg;
	}
}

/*
 * The first catch of a try: the body jumps to the end, its range becomes a
 * handler, and the handlers waiting for this try land here with the exception
 * in the register under the catches' values.
 */
static void
compile_body_close(
	struct compile_state *state)
{
	struct compile_block *block;
	uint32_t handler;
	uint32_t number;
	int status;

	number = state->block_count - 1U;
	block = &state->blocks[number];
	if (state->dead == 0) {
		compile_settle(state, block->value_base);
		compile_jump(state, block);
	}

	handler = compile_handler_new(state, block->body_start);
	if (handler != WASM_NONE)
		compile_wait(state, number, handler, handler);

	/* The stack is as before the try, with the exception on it. */
	while (state->value_count > block->value_base)
		compile_pop(state);
	status = compile_push_own(state, 1);
	if (status != 0)
		return;

	compile_land(state, block->waiting, state->word_count, compile_exception_register(state, block));
	block->waiting = WASM_NONE;
	block->waiting_last = WASM_NONE;
}

/* catch and catch_all: the clause before is left, and the next one starts with the exception alone. */
static void
compile_clause(
	struct compile_state *state)
{
	struct compile_block *block;
	uint32_t code;

	code = state->instruction.info->code;
	block = &state->blocks[state->block_count - 1U];
	if (block->opcode == WASM_OP_TRY) {
		compile_body_close(state);
		if (state->error != 0)
			return;
	} else {
		if (block->opcode != WASM_OP_CATCH) {
			state->error = EINVAL;
			return;
		}

		/* What the clause before gives goes to the try's values, over its exception. */
		if (state->dead == 0) {
			compile_copies(state, block, block->gives);
			compile_jump(state, block);
		}

		while (state->value_count > block->value_base + 1U)
			compile_pop(state);

		/* The clause before did not match: the next one is compared here. */
		compile_patch_resolve(state, block->next_clause);
		block->next_clause = WASM_NONE;
	}

	state->dead = 0;
	state->settled = state->value_count;
	state->result_word = WASM_NONE;

	/* A catch_all takes every exception. */
	if (code == WASM_OP_CATCH_ALL) {
		block->opcode = WASM_OP_CATCH_ALL;
		return;
	}

	block->opcode = WASM_OP_CATCH;
	compile_clause_test(state, block);
}

/* Writes what a catch starts with: the branch past it for another tag, then what the exception carries. */
static void
compile_clause_test(
	struct compile_state *state,
	struct compile_block *block)
{
	struct compile_types takes;
	uint32_t tag;
	uint32_t exception;
	uint32_t answer;
	uint32_t from;
	uint32_t first;
	uint32_t reference_first;
	uint32_t counts;
	uint32_t index;
	int reference;
	int status;

	tag = state->instruction.index;
	takes = compile_tag_types(state, tag);
	if (state->error != 0)
		return;

	/* The answer of the test is a number read at once by the branch. */
	exception = compile_exception_register(state, block);
	status = compile_push_own(state, 0);
	if (status != 0)
		return;

	answer = compile_register(state, state->value_count - 1U);
	compile_pop(state);
	compile_three(state, VM_RAW_TAG_TEST, answer, exception, tag);
	from = state->word_count;
	compile_two(state, VM_RAW_BR_UNLESS, answer, 0U);
	block->next_clause = compile_patch_new(state, from + 1U, from);

	/* The values go into registers of their own, each kind in a run. */
	first = state->number_base + state->number_height;
	reference_first = state->reference_base + state->reference_height;
	for (index = 0U; index < takes.count; index++) {
		reference = wasm_type_is_reference(takes.types[index]);
		status = compile_push_own(state, reference);
		if (status != 0)
			return;
	}

	state->settled = state->value_count;
	if (takes.count == 0U)
		return;

	counts = VM_RAW_WORD(takes.count - takes.references, takes.references);
	compile_three(state, VM_RAW_TAG_TAKE, first, counts, VM_RAW_WORD(reference_first, exception));
	compile_emit(state, tag);
}

/*
 * The end of a try with catches: the last clause leaves it, and when it is a
 * catch, an exception it does not match is thrown again.  The values are not
 * settled first, as the stack's own registers of the clause are one above the
 * ones the block gives its values in.
 */
static void
compile_clause_end(
	struct compile_state *state)
{
	struct compile_block *block;
	int status;

	block = &state->blocks[state->block_count - 1U];
	if (state->dead == 0) {
		status = compile_require(state, block->gives.count);
		if (status != 0)
			return;

		compile_copies(state, block, block->gives);
	}

	if (block->opcode == WASM_OP_CATCH) {
		if (state->dead == 0)
			compile_jump(state, block);
		compile_patch_resolve(state, block->next_clause);
		compile_one(state, VM_RAW_THROW_REF, compile_exception_register(state, block));
	}

	compile_join(state);
}

/*
 * delegate: the body's exceptions, and those waiting for this try, go to the
 * try around the label, as if thrown there.
 */
static void
compile_delegate(
	struct compile_state *state)
{
	struct compile_block *block;
	uint32_t depth;
	uint32_t to;
	uint32_t handler;

	depth = state->instruction.index;
	block = &state->blocks[state->block_count - 1U];
	if (block->opcode != WASM_OP_TRY || depth >= state->block_count - 1U) {
		state->error = EINVAL;
		return;
	}

	if (state->dead == 0)
		compile_settle(state, block->value_base);

	/* The label counts the blocks around this one; one with no open try's body passes to the try around it. */
	to = state->block_count - 2U - depth;
	if (state->blocks[to].opcode != WASM_OP_TRY)
		to = state->blocks[to].outer_try;

	compile_wait(state, to, block->waiting, block->waiting_last);
	handler = compile_handler_new(state, block->body_start);
	if (handler != WASM_NONE)
		compile_wait(state, to, handler, handler);

	compile_join(state);
}

/* The parameters of a tag's type, which an exception of it carries. */
static struct compile_types
compile_tag_types(
	const struct compile_state *state,
	uint32_t tag)
{
	const struct wasm_signature *signature;

	/* A body that was checked names only the module's tags. */
	if (tag >= state->module->tag_count)
		return compile_types_of(NULL, 0U);

	signature = &state->module->types[state->module->tags[tag].type];

	/* Succeeded: the list. */
	return compile_types_of(state->module->value_types + signature->first, signature->parameters);
}

/* throw: the values go into their own registers, one run of each kind, and the exception is made of them. */
static void
compile_throw(
	struct compile_state *state)
{
	struct compile_types takes;
	uint32_t tag;
	uint32_t first;
	uint32_t reference_first;
	uint32_t counts;
	uint32_t index;
	int status;

	tag = state->instruction.index;
	if (tag >= state->module->tag_count) {
		state->error = EINVAL;
		return;
	}

	takes = compile_tag_types(state, tag);
	status = compile_require(state, takes.count);
	if (status != 0)
		return;

	for (index = state->value_count - takes.count; index < state->value_count; index++)
		compile_place(state, index, compile_register(state, index));
	for (index = 0U; index < takes.count; index++)
		compile_pop(state);

	first = state->number_base + state->number_height;
	reference_first = state->reference_base + state->reference_height;
	counts = VM_RAW_WORD(takes.count - takes.references, takes.references);
	compile_three(state, VM_RAW_THROW, first, counts, reference_first);
	compile_emit(state, tag);
	state->dead = 1;
}

/* rethrow: the exception of an enclosing catch is thrown again. */
static void
compile_rethrow(
	struct compile_state *state)
{
	struct compile_block *block;

	block = compile_label(state, state->instruction.index);
	if (block == NULL)
		return;

	if (block->opcode != WASM_OP_CATCH && block->opcode != WASM_OP_CATCH_ALL) {
		state->error = EINVAL;
		return;
	}

	compile_one(state, VM_RAW_THROW_REF, compile_exception_register(state, block));
	state->dead = 1;
}

/* throw_ref: the exception on top of the stack is thrown again. */
static void
compile_throw_ref(
	struct compile_state *state)
{
	uint32_t exception;
	int status;

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	exception = compile_use(state, state->value_count - 1U);
	compile_pop(state);
	compile_one(state, VM_RAW_THROW_REF, exception);
	state->dead = 1;
}

/*
 * The end of the code, where delegations out of the function land: the
 * exception, taken into the first reference register, is thrown again, past
 * every handler of the function.
 */
static void
compile_leave(
	struct compile_state *state)
{
	/* The frame has that register even when the function has no reference. */
	if (state->reference_base == 0U && state->reference_max == 0U)
		state->reference_max = 1U;

	compile_land(state, state->leaving, state->word_count, 0U);
	compile_one(state, VM_RAW_THROW_REF, 0U);
}

/* The block a branch of a depth names, counted from the innermost; NULL with the error set for none. */
static struct compile_block *
compile_label(
	struct compile_state *state,
	uint32_t depth)
{
	if (depth >= state->block_count) {
		state->error = EINVAL;
		return NULL;
	}

	/* The depth counts from the innermost block. */
	return &state->blocks[state->block_count - 1U - depth];
}

/* br: the copies, and a jump; to the function's own block it is a return. */
static void
compile_branch(
	struct compile_state *state)
{
	struct compile_block *block;
	struct compile_types types;
	int status;

	block = compile_label(state, state->instruction.index);
	if (block == NULL)
		return;

	if (block == &state->blocks[0]) {
		compile_return(state);
		state->dead = 1;
		return;
	}

	types = compile_label_types(block);
	status = compile_require(state, types.count);
	if (status != 0)
		return;

	compile_copies(state, block, types);
	compile_jump(state, block);
	state->dead = 1;
}

/*
 * br_if: one branch when nothing needs copying, else a branch over the copies
 * and the jump.  The stack stays as it is, as the other way goes on with it.
 */
static void
compile_branch_if(
	struct compile_state *state)
{
	struct compile_block *block;
	struct compile_types types;
	uint32_t condition;
	uint32_t made;
	uint32_t target;
	uint32_t from;
	uint32_t skip;
	int copies;
	int status;

	block = compile_label(state, state->instruction.index);
	if (block == NULL)
		return;

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	made = compile_made_test(state);
	condition = compile_use(state, state->value_count - 1U);
	compile_pop(state);

	/* A return, skipped when the condition is zero. */
	if (block == &state->blocks[0]) {
		target = compile_condition(state, made, condition, 0, &from);
		compile_return(state);
		if (target < state->word_count)
			state->words[target] = state->word_count - from;
		return;
	}

	types = compile_label_types(block);
	status = compile_require(state, types.count);
	if (status != 0)
		return;

	copies = compile_needs_copies(state, block, types);
	if (copies == 0) {
		target = compile_condition(state, made, condition, 1, &from);
		compile_target(state, block, target, from);
		return;
	}

	target = compile_condition(state, made, condition, 0, &from);
	compile_copies(state, block, types);
	skip = state->word_count;
	compile_two(state, VM_RAW_JUMP, 0U, 0U);
	compile_target(state, block, skip + 1U, skip);
	if (target < state->word_count)
		state->words[target] = state->word_count - from;
}

/*
 * br_table: the values go into their own registers first, so that a target
 * whose heights are theirs is branched to straight; each other target gets one
 * run of copies and a jump after the table, however often it is named.
 */
static void
compile_branch_table(
	struct compile_state *state)
{
	struct wasm_reader targets;
	struct compile_block *block;
	struct compile_types types;
	struct compile_types carried;
	uint32_t index_register;
	uint32_t count;
	uint32_t depth;
	uint32_t entry;
	uint32_t from;
	uint32_t word;
	uint32_t serial;
	int differ;
	int status;

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	index_register = compile_use(state, state->value_count - 1U);
	compile_pop(state);

	/* Every target takes as many values as the default. */
	block = compile_label(state, state->instruction.second);
	if (block == NULL)
		return;

	types = compile_label_types(block);
	status = compile_require(state, types.count);
	if (status != 0)
		return;

	compile_settle(state, state->value_count - types.count);

	/* The table, its targets filled in below. */
	count = state->instruction.index;
	from = state->word_count;
	compile_two(state, VM_RAW_BR_TABLE, index_register, count);
	for (entry = 0U; entry <= count && state->error == 0; entry++)
		compile_emit(state, 0U);
	if (state->error != 0)
		return;

	targets = state->reader;
	targets.at = state->instruction.targets.offset;
	targets.end = state->instruction.targets.offset + state->instruction.targets.length;
	serial = ++state->table_serial;
	for (entry = 0U; entry <= count && state->error == 0; entry++) {
		depth = state->instruction.second;
		if (entry < count) {
			status = wasm_read_u32(&targets, &depth, "label");
			if (status != 0) {
				state->error = EINVAL;
				return;
			}
		}

		block = compile_label(state, depth);
		if (block == NULL)
			return;

		/* The first time a target is named says where it goes. */
		if (block->table_serial != serial) {
			block->table_serial = serial;
			block->table_target = WASM_NONE;
			if (block == &state->blocks[0]) {
				block->table_target = state->word_count;
				compile_return(state);
			} else {
				carried = compile_label_types(block);
				if (carried.count != types.count) {
					state->error = EINVAL;
					return;
				}

				differ = compile_heights_differ(state, block, carried);
				if (differ != 0) {
					block->table_target = state->word_count;
					compile_copies(state, block, carried);
					compile_jump(state, block);
				}
			}
		}

		word = from + 2U + entry;
		if (block->table_target != WASM_NONE) {
			state->words[word] = block->table_target - from;
		} else {
			compile_target(state, block, word, from);
		}
	}

	state->dead = 1;
}

/*
 * call and call_indirect: the arguments go into their own registers, which
 * follow one another by kind, and the results come back from the same first
 * registers.  call_indirect's index, above the arguments, is read from where
 * it is by the call itself.  A table of functions holds only functions and
 * null, which the types of a checked module keep, so the loop does not look
 * at what an item is.  return_call and return_call_indirect are the same
 * calls in the place of a return, after which nothing of the block is run.
 */
static void
compile_call(
	struct compile_state *state)
{
	const struct wasm_signature *signature;
	struct compile_types takes;
	struct compile_types gives;
	uint32_t function;
	uint32_t table;
	uint32_t type;
	uint32_t index;
	uint32_t index_register;
	uint32_t first;
	uint32_t reference_first;
	uint32_t numbers;
	uint32_t references;
	uint32_t operands;
	uint32_t code;
	uint32_t operation;
	int indirect;
	int tail;
	int reference;
	int status;

	/* A direct call names a function; an indirect one a type and a table.  Either may take the place of a return. */
	code = state->instruction.info->code;
	indirect = 0;
	if (code == WASM_OP_CALL_INDIRECT || code == WASM_OP_RETURN_CALL_INDIRECT)
		indirect = 1;
	tail = 0;
	if (code == WASM_OP_RETURN_CALL || code == WASM_OP_RETURN_CALL_INDIRECT)
		tail = 1;
	function = 0U;
	table = 0U;
	if (indirect != 0) {
		type = state->instruction.index;
		table = state->instruction.second;
		if (type >= state->module->type_count || table >= state->module->table_count) {
			state->error = EINVAL;
			return;
		}
	} else {
		function = state->instruction.index;
		if (function >= state->module->function_count) {
			state->error = EINVAL;
			return;
		}

		type = state->module->functions[function].type;
	}

	/* The values the call takes, an indirect one's index above them. */
	signature = &state->module->types[type];
	takes = compile_types_of(state->module->value_types + signature->first, signature->parameters);
	gives = compile_types_of(state->module->value_types + signature->first + signature->parameters, signature->results);
	operands = takes.count;
	if (indirect != 0)
		operands++;
	status = compile_require(state, operands);
	if (status != 0)
		return;

	/* The index's register is chosen first: it is a local's or its own, both of which the arguments leave alone. */
	index_register = 0U;
	if (indirect != 0) {
		index_register = compile_use(state, state->value_count - 1U);
		compile_pop(state);
	}

	/* The arguments into their own registers, then off the stack. */
	for (index = state->value_count - takes.count; index < state->value_count; index++)
		compile_place(state, index, compile_register(state, index));
	for (index = 0U; index < takes.count; index++)
		compile_pop(state);
	first = state->number_base + state->number_height;
	reference_first = state->reference_base + state->reference_height;

	/* The results take the places the arguments had; a call in the place of a return gives none to this function. */
	for (index = 0U; tail == 0 && index < gives.count; index++) {
		reference = wasm_type_is_reference(gives.types[index]);
		status = compile_push_own(state, reference);
		if (status != 0)
			return;
	}

	numbers = VM_RAW_WORD(takes.count - takes.references, gives.count - gives.references);
	references = VM_RAW_WORD(takes.references, gives.references);

	/* A call of numbers only is shorter. */
	if (references == 0U) {
		if (indirect == 0) {
			operation = compile_call_operation(VM_RAW_CALL, tail);
			compile_three(state, operation, first, numbers, function);
			return;
		}

		operation = compile_call_operation(VM_RAW_CALL_INDIRECT, tail);
		compile_three(state, operation, first, numbers, index_register);
		compile_emit(state, state->type_ids[type]);
		compile_emit(state, table);
		return;
	}

	/* With references, their first register and, through a table, the index's share a word. */
	if (indirect == 0) {
		operation = compile_call_operation(VM_RAW_CALL_WIDE, tail);
		compile_three(state, operation, first, numbers, references);
		compile_emit(state, reference_first);
		compile_emit(state, function);
		return;
	}

	operation = compile_call_operation(VM_RAW_CALL_INDIRECT_WIDE, tail);
	compile_three(state, operation, first, numbers, references);
	compile_emit(state, VM_RAW_WORD(reference_first, index_register));
	compile_emit(state, state->type_ids[type]);
	compile_emit(state, table);
}

/* The operation of a call, or of the same call in the place of a return. */
static uint32_t
compile_call_operation(
	uint32_t operation,
	int tail)
{
	/* A call keeps its operation. */
	if (tail == 0)
		return operation;

	/* The operation in the place of a return, of the same words. */
	switch (operation) {
	case VM_RAW_CALL:
		return VM_RAW_RETURN_CALL;
	case VM_RAW_CALL_WIDE:
		return VM_RAW_RETURN_CALL_WIDE;
	case VM_RAW_CALL_INDIRECT:
		return VM_RAW_RETURN_CALL_INDIRECT;
	default:
		break;
	}

	/* Succeeded: the last of the four, through a table with references. */
	return VM_RAW_RETURN_CALL_INDIRECT_WIDE;
}

/*
 * Skips an instruction of code that is never run: the blocks opened in it are
 * counted, so that only the else, catch, end or delegate of its own block ends
 * it.  Returns 0 for that one, which is translated.
 */
static int
compile_skip(
	struct compile_state *state,
	uint32_t code)
{
	switch (code) {
	case WASM_OP_BLOCK:
	case WASM_OP_LOOP:
	case WASM_OP_IF:
	case WASM_OP_TRY:
	case WASM_OP_TRY_TABLE:
		state->skip_depth++;
		return 1;
	case WASM_OP_ELSE:
	case WASM_OP_CATCH:
	case WASM_OP_CATCH_ALL:
		if (state->skip_depth != 0U)
			return 1;

		break;
	case WASM_OP_END:
	case WASM_OP_DELEGATE:
		if (state->skip_depth != 0U) {
			state->skip_depth--;
			return 1;
		}

		break;
	default:
		return 1;
	}

	/* The else, catch, end or delegate of the block that is not run. */
	return 0;
}

/* Turns one instruction into its words. */
static void
compile_step(
	struct compile_state *state)
{
	uint32_t code;
	int skipped;
	int status;

	/* The rest of a block that is never run is read only to find where it ends. */
	code = state->instruction.info->code;
	if (state->dead != 0) {
		skipped = compile_skip(state, code);
		if (skipped != 0)
			return;
	}

	switch (code) {
	case WASM_OP_NOP:
		break;
	case WASM_OP_UNREACHABLE:
		compile_one(state, VM_RAW_UNREACHABLE, 0U);
		state->dead = 1;
		break;
	case WASM_OP_BLOCK:
	case WASM_OP_LOOP:
	case WASM_OP_IF:
	case WASM_OP_TRY:
	case WASM_OP_TRY_TABLE:
		compile_open(state);
		break;
	case WASM_OP_CATCH:
	case WASM_OP_CATCH_ALL:
		compile_clause(state);
		break;
	case WASM_OP_DELEGATE:
		compile_delegate(state);
		break;
	case WASM_OP_THROW:
		compile_throw(state);
		break;
	case WASM_OP_RETHROW:
		compile_rethrow(state);
		break;
	case WASM_OP_THROW_REF:
		compile_throw_ref(state);
		break;
	case WASM_OP_ELSE:
		compile_else(state);
		break;
	case WASM_OP_END:
		if (state->block_count == 1U) {
			compile_end(state);
		} else {
			compile_close(state);
		}

		break;
	case WASM_OP_BR:
		compile_branch(state);
		break;
	case WASM_OP_BR_IF:
		compile_branch_if(state);
		break;
	case WASM_OP_BR_TABLE:
		compile_branch_table(state);
		break;
	case WASM_OP_RETURN:
		compile_return(state);
		state->dead = 1;
		break;
	case WASM_OP_CALL:
	case WASM_OP_CALL_INDIRECT:
		compile_call(state);
		break;
	case WASM_OP_RETURN_CALL:
	case WASM_OP_RETURN_CALL_INDIRECT:
		compile_call(state);
		state->dead = 1;
		break;
	case WASM_OP_DROP:
		status = compile_require(state, 1U);
		if (status != 0)
			return;

		compile_pop(state);
		break;
	case WASM_OP_SELECT:
	case WASM_OP_SELECT_TYPED:
		compile_select(state);
		break;
	case WASM_OP_LOCAL_GET:
	case WASM_OP_LOCAL_SET:
	case WASM_OP_LOCAL_TEE:
		compile_local_step(state);
		break;
	case WASM_OP_GLOBAL_GET:
	case WASM_OP_GLOBAL_SET:
		compile_global(state);
		break;
	case WASM_OP_REF_NULL:
	case WASM_OP_REF_IS_NULL:
	case WASM_OP_REF_FUNC:
		compile_reference(state);
		break;
	case WASM_OP_TABLE_GET:
	case WASM_OP_TABLE_SET:
	case WASM_OP_TABLE_SIZE:
	case WASM_OP_TABLE_GROW:
	case WASM_OP_TABLE_FILL:
	case WASM_OP_TABLE_COPY:
	case WASM_OP_TABLE_INIT:
	case WASM_OP_ELEM_DROP:
		compile_table(state);
		break;
	case WASM_OP_MEMORY_INIT:
	case WASM_OP_DATA_DROP:
	case WASM_OP_MEMORY_COPY:
	case WASM_OP_MEMORY_FILL:
		compile_bulk(state);
		break;
	default:
		compile_step_plain(state);
		break;
	}
}

/* The constants, the conversions that keep the bits, the memory's size and the instructions of compile-ops.inc. */
static void
compile_step_plain(
	struct compile_state *state)
{
	uint32_t code;
	uint32_t operation;
	uint32_t wide;
	uint32_t start;
	int kind;
	int status;

	code = state->instruction.info->code;
	switch (code) {
	case WASM_OP_I32_CONST:
	case WASM_OP_F32_CONST:
	case WASM_OP_I64_CONST:
	case WASM_OP_F64_CONST:
		/* A constant is written only when it is used. */
		wide = 0U;
		if (code == WASM_OP_I64_CONST || code == WASM_OP_F64_CONST)
			wide = 1U;
		(void)compile_push(state, 0, COMPILE_CONSTANT, wide, state->instruction.value);
		return;
	case WASM_OP_I32_REINTERPRET_F32:
	case WASM_OP_I64_REINTERPRET_F64:
	case WASM_OP_F32_REINTERPRET_I32:
	case WASM_OP_F64_REINTERPRET_I64:
		/* The bits stay as they are, wherever the value is. */
		(void)compile_require(state, 1U);
		return;
	case WASM_OP_MEMORY_SIZE:
		status = compile_push_own(state, 0);
		if (status != 0)
			return;

		start = state->word_count;
		compile_one(state, VM_RAW_MEMORY_SIZE, compile_register(state, state->value_count - 1U));
		compile_result(state, start, 16U);
		return;
	case WASM_OP_MEMORY_GROW:
		compile_numeric(state, VM_RAW_MEMORY_GROW);
		return;
	default:
		break;
	}

	kind = compile_classify(code, &operation);
	switch (kind) {
	case COMPILE_KIND_NUMERIC:
		compile_numeric(state, operation);
		break;
	case COMPILE_KIND_LOAD:
		compile_load(state, operation);
		break;
	case COMPILE_KIND_STORE:
		compile_store(state, operation);
		break;
	default:
		/* A body that was checked has no other instruction. */
		state->error = EINVAL;
		break;
	}
}

/* Finds the virtual machine's operation of an instruction of compile-ops.inc and its kind. */
static int
compile_classify(
	uint32_t code,
	uint32_t *operation)
{
	/* One case for each line of the table. */
	switch (code) {
#define COMPILE_OPERATION(name) \
	case WASM_OP_##name: \
		*operation = VM_RAW_##name; \
		return COMPILE_KIND_NUMERIC;
#define COMPILE_LOAD(name, raw) \
	case WASM_OP_##name: \
		*operation = VM_RAW_##raw; \
		return COMPILE_KIND_LOAD;
#define COMPILE_STORE(name, raw) \
	case WASM_OP_##name: \
		*operation = VM_RAW_##raw; \
		return COMPILE_KIND_STORE;
#include "wasm/compile-ops.inc"
#undef COMPILE_OPERATION
#undef COMPILE_LOAD
#undef COMPILE_STORE
	default:
		break;
	}

	/* No such instruction in the table. */
	*operation = 0U;
	return COMPILE_KIND_NONE;
}

/*
 * An operation of one or two values that gives one, by the table of the
 * module's instructions.  An i32 operation whose right value is a constant
 * takes it in the instruction, when there is such a form.
 */
static void
compile_numeric(
	struct compile_state *state,
	uint32_t operation)
{
	const struct compile_value *value;
	uint32_t operands;
	uint32_t immediate;
	uint32_t bits;
	uint32_t left;
	uint32_t right;
	uint32_t dest;
	uint32_t start;
	int status;

	/* The number of values it takes, one or two. */
	operands = 1U;
	if (state->instruction.info->takes[1] != '\0')
		operands = 2U;
	status = compile_require(state, operands);
	if (status != 0)
		return;

	/* A constant on the right is taken before compile_use would write it to a register. */
	immediate = WASM_NONE;
	bits = 0U;
	if (operands == 2U) {
		value = &state->values[state->value_count - 1U];
		if (value->place == COMPILE_CONSTANT) {
			immediate = compile_immediate(operation);
			bits = (uint32_t)value->value;

			/* A subtraction is an addition of the negation, modulo 2 to the 32nd power. */
			if (operation == VM_RAW_I32_SUB)
				bits = 0U - bits;
		}
	}

	left = compile_use(state, state->value_count - operands);
	right = 0U;
	if (operands == 2U) {
		if (immediate == WASM_NONE)
			right = compile_use(state, state->value_count - 1U);
		compile_pop(state);
	}

	compile_pop(state);
	status = compile_push_own(state, 0);
	if (status != 0)
		return;

	dest = compile_register(state, state->value_count - 1U);
	start = state->word_count;
	if (immediate != WASM_NONE) {
		compile_three(state, immediate, dest, VM_RAW_WORD(left, 0U), bits);
		compile_result(state, start, 16U);
		return;
	}

	compile_two(state, operation, dest, VM_RAW_WORD(left, right));

	/* memory.grow is the host's, which the loop does not run. */
	if (operation != VM_RAW_MEMORY_GROW) {
		compile_result(state, start, 16U);
		state->result_test = compile_is_test(operation);
	}
}

/*
 * The operation with an immediate on the right of an operation of two i32s,
 * or WASM_NONE for one that has none.  A subtraction's is the addition: the
 * caller negates the immediate.
 */
static uint32_t
compile_immediate(
	uint32_t operation)
{
	/* The operations that have the form; a division and rotr have none, as a division traps. */
	switch (operation) {
	case VM_RAW_I32_ADD:
	case VM_RAW_I32_SUB:
		return VM_RAW_I32_ADD_IMM;
	case VM_RAW_I32_MUL:
		return VM_RAW_I32_MUL_IMM;
	case VM_RAW_I32_AND:
		return VM_RAW_I32_AND_IMM;
	case VM_RAW_I32_OR:
		return VM_RAW_I32_OR_IMM;
	case VM_RAW_I32_XOR:
		return VM_RAW_I32_XOR_IMM;
	case VM_RAW_I32_SHL:
		return VM_RAW_I32_SHL_IMM;
	case VM_RAW_I32_SHR_S:
		return VM_RAW_I32_SHR_S_IMM;
	case VM_RAW_I32_SHR_U:
		return VM_RAW_I32_SHR_U_IMM;
	case VM_RAW_I32_ROTL:
		return VM_RAW_I32_ROTL_IMM;
	case VM_RAW_I32_EQ:
		return VM_RAW_I32_EQ_IMM;
	case VM_RAW_I32_NE:
		return VM_RAW_I32_NE_IMM;
	case VM_RAW_I32_LT_S:
		return VM_RAW_I32_LT_S_IMM;
	case VM_RAW_I32_LT_U:
		return VM_RAW_I32_LT_U_IMM;
	case VM_RAW_I32_GT_S:
		return VM_RAW_I32_GT_S_IMM;
	case VM_RAW_I32_GT_U:
		return VM_RAW_I32_GT_U_IMM;
	case VM_RAW_I32_LE_S:
		return VM_RAW_I32_LE_S_IMM;
	case VM_RAW_I32_LE_U:
		return VM_RAW_I32_LE_U_IMM;
	case VM_RAW_I32_GE_S:
		return VM_RAW_I32_GE_S_IMM;
	case VM_RAW_I32_GE_U:
		return VM_RAW_I32_GE_U_IMM;
	default:
		break;
	}

	/* No form with an immediate. */
	return WASM_NONE;
}

/* Says whether an operation is one of the two-register i32 comparisons or eqz, which a branch may take in. */
static int
compile_is_test(
	uint32_t operation)
{
	/* The ten comparisons and eqz. */
	switch (operation) {
	case VM_RAW_I32_EQ:
	case VM_RAW_I32_NE:
	case VM_RAW_I32_LT_S:
	case VM_RAW_I32_LT_U:
	case VM_RAW_I32_GT_S:
	case VM_RAW_I32_GT_U:
	case VM_RAW_I32_LE_S:
	case VM_RAW_I32_LE_U:
	case VM_RAW_I32_GE_S:
	case VM_RAW_I32_GE_U:
	case VM_RAW_I32_EQZ:
		return 1;
	default:
		break;
	}

	/* Anything else stays a value. */
	return 0;
}

/*
 * Where the instruction that made the value on top starts, when that value is
 * the result of a comparison or eqz and is in its own register; else
 * WASM_NONE.  Asked before the value is popped.
 */
static uint32_t
compile_made_test(
	const struct compile_state *state)
{
	/* A value that is a local or a constant has no instruction of its own. */
	if (state->value_count == 0U || state->values[state->value_count - 1U].place != COMPILE_OWN)
		return WASM_NONE;

	/* The last result named must be this value's, of an instruction that tests. */
	if (state->result_word >= state->word_count || state->result_value != state->value_count - 1U || state->result_test == 0)
		return WASM_NONE;

	/* Succeeded: the word the instruction starts at. */
	return state->result_word;
}

/*
 * Writes the start of the branch on a condition, taken when the condition is
 * not zero if taken is set, when it is zero if not.  When made is the start of
 * the comparison or eqz that gave the condition and nothing was written after
 * it, the instruction is replaced by a branch that compares, or a test of
 * eqz's operand.  *from is where the branch starts; the word of its target,
 * to be filled in, is returned.
 */
static uint32_t
compile_condition(
	struct compile_state *state,
	uint32_t made,
	uint32_t condition,
	int taken,
	uint32_t *from)
{
	uint32_t branch;
	uint32_t operation;
	uint32_t operands;
	uint32_t wanted;

	/* A comparison whose result only the branch reads is taken in; no copy and no label came after it. */
	if (made != WASM_NONE && made + 2U == state->word_count && state->error == 0) {
		operation = state->words[made] & 0xFFFFU;
		operands = state->words[made + 1U];
		if (operation == VM_RAW_I32_EQZ) {
			/* Zero is the true of eqz: the branch looks at its operand the other way round. */
			state->word_count = made;
			*from = made;
			wanted = VM_RAW_BR_IF;
			if (taken != 0)
				wanted = VM_RAW_BR_UNLESS;
			compile_two(state, wanted, operands & 0xFFFFU, 0U);
			return made + 1U;
		}

		branch = compile_branch_operation(operation, taken);
		if (branch != WASM_NONE) {
			state->word_count = made;
			*from = made;
			compile_three(state, branch, operands & 0xFFFFU, VM_RAW_WORD(operands >> 16, 0U), 0U);
			return made + 2U;
		}
	}

	/* The condition's i32 in a register. */
	*from = state->word_count;
	wanted = VM_RAW_BR_UNLESS;
	if (taken != 0)
		wanted = VM_RAW_BR_IF;
	compile_two(state, wanted, condition, 0U);
	return *from + 1U;
}

/*
 * The compare-and-branch of a comparison of two registers, taken when it holds
 * if taken is set, when it does not if not (integers: the opposite comparison);
 * WASM_NONE for an operation that is no such comparison.
 */
static uint32_t
compile_branch_operation(
	uint32_t comparison,
	int taken)
{
	uint32_t holds;
	uint32_t fails;

	/* Each comparison with its branch and the branch of its opposite. */
	switch (comparison) {
	case VM_RAW_I32_EQ:
		holds = VM_RAW_BR_I32_EQ;
		fails = VM_RAW_BR_I32_NE;
		break;
	case VM_RAW_I32_NE:
		holds = VM_RAW_BR_I32_NE;
		fails = VM_RAW_BR_I32_EQ;
		break;
	case VM_RAW_I32_LT_S:
		holds = VM_RAW_BR_I32_LT_S;
		fails = VM_RAW_BR_I32_GE_S;
		break;
	case VM_RAW_I32_LT_U:
		holds = VM_RAW_BR_I32_LT_U;
		fails = VM_RAW_BR_I32_GE_U;
		break;
	case VM_RAW_I32_GT_S:
		holds = VM_RAW_BR_I32_GT_S;
		fails = VM_RAW_BR_I32_LE_S;
		break;
	case VM_RAW_I32_GT_U:
		holds = VM_RAW_BR_I32_GT_U;
		fails = VM_RAW_BR_I32_LE_U;
		break;
	case VM_RAW_I32_LE_S:
		holds = VM_RAW_BR_I32_LE_S;
		fails = VM_RAW_BR_I32_GT_S;
		break;
	case VM_RAW_I32_LE_U:
		holds = VM_RAW_BR_I32_LE_U;
		fails = VM_RAW_BR_I32_GT_U;
		break;
	case VM_RAW_I32_GE_S:
		holds = VM_RAW_BR_I32_GE_S;
		fails = VM_RAW_BR_I32_LT_S;
		break;
	case VM_RAW_I32_GE_U:
		holds = VM_RAW_BR_I32_GE_U;
		fails = VM_RAW_BR_I32_LT_U;
		break;
	default:
		return WASM_NONE;
	}

	/* Succeeded: the branch of the way asked for. */
	if (taken != 0)
		return holds;
	return fails;
}

/* A load: the value it reads is written to the register its address was in the place of. */
static void
compile_load(
	struct compile_state *state,
	uint32_t operation)
{
	uint32_t address;
	uint32_t dest;
	uint32_t start;
	int status;

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	address = compile_use(state, state->value_count - 1U);
	compile_pop(state);
	status = compile_push_own(state, 0);
	if (status != 0)
		return;

	dest = compile_register(state, state->value_count - 1U);
	start = state->word_count;
	compile_three(state, operation, 0U, VM_RAW_WORD(address, dest), state->instruction.second);
	compile_result(state, start + 1U, 16U);
}

/* A store of the value on top at the address below it. */
static void
compile_store(
	struct compile_state *state,
	uint32_t operation)
{
	uint32_t address;
	uint32_t value;
	int status;

	status = compile_require(state, 2U);
	if (status != 0)
		return;

	address = compile_use(state, state->value_count - 2U);
	value = compile_use(state, state->value_count - 1U);
	compile_pop(state);
	compile_pop(state);
	compile_three(state, operation, 0U, VM_RAW_WORD(address, value), state->instruction.second);
}

/* select: the first of two values when the number on top of them is not zero, the second when it is. */
static void
compile_select(
	struct compile_state *state)
{
	uint32_t condition;
	uint32_t first;
	uint32_t second;
	uint32_t dest;
	uint32_t operation;
	uint32_t start;
	int reference;
	int status;

	/* A typed select says its kind; an untyped one is of numbers. */
	reference = 0;
	if (state->instruction.info->code == WASM_OP_SELECT_TYPED)
		reference = wasm_type_is_reference((uint8_t)state->instruction.value);

	status = compile_require(state, 3U);
	if (status != 0)
		return;

	/* A body that was checked has no untyped select of references. */
	if (state->values[state->value_count - 2U].reference != (uint8_t)reference) {
		state->error = EINVAL;
		return;
	}

	first = compile_use(state, state->value_count - 3U);
	second = compile_use(state, state->value_count - 2U);
	condition = compile_use(state, state->value_count - 1U);
	compile_pop(state);
	compile_pop(state);
	compile_pop(state);
	status = compile_push_own(state, reference);
	if (status != 0)
		return;

	/* The two kinds have their own operations; the condition is a number in both. */
	dest = compile_register(state, state->value_count - 1U);
	operation = VM_RAW_SELECT;
	if (reference != 0)
		operation = VM_RAW_REF_SELECT;
	start = state->word_count;
	compile_three(state, operation, dest, VM_RAW_WORD(first, second), condition);
	compile_result(state, start, 16U);
}

/* local.get, local.set and local.tee. */
static void
compile_local_step(
	struct compile_state *state)
{
	struct compile_value value;
	uint32_t code;
	uint32_t index;
	int reference;
	int status;

	code = state->instruction.info->code;
	index = state->instruction.index;
	if (index >= state->local_count) {
		state->error = EINVAL;
		return;
	}

	reference = state->locals[index].reference;
	if (code == WASM_OP_LOCAL_GET) {
		/* The value stays in the local until it is needed. */
		(void)compile_push(state, reference, COMPILE_LOCAL, 0U, index);
		return;
	}

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	value = state->values[state->value_count - 1U];
	compile_pop(state);
	compile_store_local(state, index, value);

	/* What tee leaves is the local. */
	if (code == WASM_OP_LOCAL_TEE)
		(void)compile_push(state, reference, COMPILE_LOCAL, 0U, index);
}

/*
 * Writes a value, just popped, into a local.  The values still on the stack
 * that are the local are moved to their own registers first.
 */
static void
compile_store_local(
	struct compile_state *state,
	uint32_t index,
	struct compile_value value)
{
	struct compile_local *local;
	struct compile_value *held;
	uint32_t own;
	uint32_t at;
	int retargeted;

	/* The local's own value leaves it as it is. */
	local = &state->locals[index];
	if (value.place == COMPILE_LOCAL && value.value == index)
		return;

	/* Each value that is the local moves to its own register, from the top down. */
	while (local->top != WASM_NONE) {
		at = local->top;
		held = &state->values[at];
		own = compile_register(state, at);
		compile_move(state, held->reference, own, local->reg);
		held->place = COMPILE_OWN;
		local->top = held->older;
	}

	/* The instruction just written made the value: it writes the local itself. */
	retargeted = compile_retarget(state, local, &value);
	if (retargeted != 0)
		return;

	/* Writes the value, from where it was. */
	if (value.place == COMPILE_CONSTANT) {
		compile_constant(state, local->reg, value.wide, value.value);
		return;
	}

	if (value.place == COMPILE_LOCAL) {
		compile_move(state, value.reference, local->reg, state->locals[value.value].reg);
		return;
	}

	own = state->number_base + value.height;
	if (value.reference != 0U)
		own = state->reference_base + value.height;
	compile_move(state, value.reference, local->reg, own);
}

/* global.get and global.set; a global of references has its own operations, which the host runs. */
static void
compile_global(
	struct compile_state *state)
{
	uint32_t index;
	uint32_t source;
	uint32_t operation;
	uint32_t start;
	int reference;
	int status;

	index = state->instruction.index;
	if (index >= state->module->global_count) {
		state->error = EINVAL;
		return;
	}

	/* The kind of the global names its operations. */
	reference = wasm_type_is_reference(state->module->globals[index].type);

	/* A get gives the global's value in a new register. */
	if (state->instruction.info->code == WASM_OP_GLOBAL_GET) {
		status = compile_push_own(state, reference);
		if (status != 0)
			return;

		operation = VM_RAW_GLOBAL_GET;
		if (reference != 0)
			operation = VM_RAW_GLOBAL_GET_REF;
		start = state->word_count;
		compile_two(state, operation, compile_register(state, state->value_count - 1U), index);

		/* A global of references is the host's, which the loop does not run. */
		if (reference == 0)
			compile_result(state, start, 16U);
		return;
	}

	status = compile_require(state, 1U);
	if (status != 0)
		return;

	/* A set reads the value where it is. */
	source = compile_use(state, state->value_count - 1U);
	compile_pop(state);
	operation = VM_RAW_GLOBAL_SET;
	if (reference != 0)
		operation = VM_RAW_GLOBAL_SET_REF;
	compile_two(state, operation, source, index);
}

/* ref.null, ref.is_null and ref.func. */
static void
compile_reference(
	struct compile_state *state)
{
	uint32_t code;
	uint32_t source;
	uint32_t index;
	uint32_t start;
	int status;

	/* ref.null writes the null reference; its type does not matter. */
	code = state->instruction.info->code;
	if (code == WASM_OP_REF_NULL) {
		status = compile_push_own(state, 1);
		if (status != 0)
			return;

		start = state->word_count;
		compile_one(state, VM_RAW_REF_NULL, compile_register(state, state->value_count - 1U));
		compile_result(state, start, 16U);
		return;
	}

	/* ref.is_null takes a reference and gives a number. */
	if (code == WASM_OP_REF_IS_NULL) {
		status = compile_require(state, 1U);
		if (status != 0)
			return;

		source = compile_use(state, state->value_count - 1U);
		compile_pop(state);
		status = compile_push_own(state, 0);
		if (status != 0)
			return;

		start = state->word_count;
		compile_two(state, VM_RAW_REF_IS_NULL, compile_register(state, state->value_count - 1U), source);
		compile_result(state, start, 16U);
		return;
	}

	/* ref.func names one of the module's functions. */
	index = state->instruction.index;
	if (index >= state->module->function_count) {
		state->error = EINVAL;
		return;
	}

	status = compile_push_own(state, 1);
	if (status != 0)
		return;

	start = state->word_count;
	compile_two(state, VM_RAW_REF_FUNC, compile_register(state, state->value_count - 1U), index);
	compile_result(state, start, 16U);
}

/*
 * The table instructions and elem.drop.  Those that change a table or a
 * segment are the host's; table.get and table.size the loop runs itself.
 */
static void
compile_table(
	struct compile_state *state)
{
	uint32_t registers[3];
	uint32_t code;
	uint32_t index;
	uint32_t table;
	uint32_t source;
	uint32_t start;
	int status;

	code = state->instruction.info->code;
	index = state->instruction.index;

	/* elem.drop names a segment only. */
	if (code == WASM_OP_ELEM_DROP) {
		if (index >= state->module->element_count) {
			state->error = EINVAL;
			return;
		}

		compile_two(state, VM_RAW_ELEM_DROP, 0U, index);
		return;
	}

	/* The table: table.init names its segment first, the others the table. */
	table = index;
	if (code == WASM_OP_TABLE_INIT)
		table = state->instruction.second;
	if (table >= state->module->table_count) {
		state->error = EINVAL;
		return;
	}

	/* Each takes the values of the module's instruction and gives its result, if any, in a new register. */
	switch (code) {
	case WASM_OP_TABLE_GET:
		status = compile_take(state, 1U, registers);
		if (status != 0)
			return;

		status = compile_push_own(state, 1);
		if (status != 0)
			return;

		start = state->word_count;
		compile_three(state, VM_RAW_TABLE_GET, 0U,
			      VM_RAW_WORD(registers[0], compile_register(state, state->value_count - 1U)), table);
		compile_result(state, start + 1U, 16U);
		return;
	case WASM_OP_TABLE_SET:
		status = compile_take(state, 2U, registers);
		if (status != 0)
			return;

		compile_three(state, VM_RAW_TABLE_SET, 0U, VM_RAW_WORD(registers[0], registers[1]), table);
		return;
	case WASM_OP_TABLE_SIZE:
		status = compile_push_own(state, 0);
		if (status != 0)
			return;

		start = state->word_count;
		compile_two(state, VM_RAW_TABLE_SIZE, compile_register(state, state->value_count - 1U), table);
		compile_result(state, start, 16U);
		return;
	case WASM_OP_TABLE_GROW:
		/* The value, then the count; the host reads both before it writes the old size. */
		status = compile_take(state, 2U, registers);
		if (status != 0)
			return;

		status = compile_push_own(state, 0);
		if (status != 0)
			return;

		compile_three(state, VM_RAW_TABLE_GROW, compile_register(state, state->value_count - 1U),
			      VM_RAW_WORD(registers[1], registers[0]), table);
		return;
	case WASM_OP_TABLE_FILL:
		/* Where to, the value and the count; the count is named before the value. */
		status = compile_take(state, 3U, registers);
		if (status != 0)
			return;

		compile_three(state, VM_RAW_TABLE_FILL, registers[0], VM_RAW_WORD(registers[2], registers[1]), table);
		return;
	case WASM_OP_TABLE_COPY:
		source = state->instruction.second;
		if (source >= state->module->table_count) {
			state->error = EINVAL;
			return;
		}

		status = compile_take(state, 3U, registers);
		if (status != 0)
			return;

		compile_three(state, VM_RAW_TABLE_COPY, registers[0], VM_RAW_WORD(registers[1], registers[2]), table);
		compile_emit(state, source);
		return;
	default:
		break;
	}

	/* table.init: where to, where from in the segment and the count. */
	if (index >= state->module->element_count) {
		state->error = EINVAL;
		return;
	}

	status = compile_take(state, 3U, registers);
	if (status != 0)
		return;

	compile_three(state, VM_RAW_TABLE_INIT, registers[0], VM_RAW_WORD(registers[1], registers[2]), table);
	compile_emit(state, index);
}

/*
 * The memory's bulk instructions and data.drop.  Each of the three that write
 * the memory takes where to, what (where from, or the byte) and the count.
 */
static void
compile_bulk(
	struct compile_state *state)
{
	uint32_t registers[3];
	uint32_t code;
	uint32_t index;
	int status;

	/* A data segment's number is in the module's count. */
	code = state->instruction.info->code;
	index = state->instruction.index;
	if ((code == WASM_OP_MEMORY_INIT || code == WASM_OP_DATA_DROP) && index >= state->module->data_count) {
		state->error = EINVAL;
		return;
	}

	/* data.drop takes nothing. */
	if (code == WASM_OP_DATA_DROP) {
		compile_two(state, VM_RAW_DATA_DROP, 0U, index);
		return;
	}

	status = compile_take(state, 3U, registers);
	if (status != 0)
		return;

	/* Each has its own operation; memory.init names its segment too. */
	if (code == WASM_OP_MEMORY_COPY) {
		compile_two(state, VM_RAW_MEMORY_COPY, registers[0], VM_RAW_WORD(registers[1], registers[2]));
		return;
	}

	if (code == WASM_OP_MEMORY_FILL) {
		compile_two(state, VM_RAW_MEMORY_FILL, registers[0], VM_RAW_WORD(registers[1], registers[2]));
		return;
	}

	compile_three(state, VM_RAW_MEMORY_INIT, registers[0], VM_RAW_WORD(registers[1], registers[2]), index);
}
