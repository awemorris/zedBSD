/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Validating the functions, constant expressions and segments of a module, by
 * the algorithm of the specification's appendix: a stack of the types of the
 * values and a stack of the open blocks.  After an instruction that leaves a
 * block (unreachable, br, br_table, return), the values below what the rest of
 * the block pushes stand for any type.
 *
 * A module that passes is safe to compile without checking types again.
 * Nothing here knows about the heap, a realm or JavaScript, and the module is
 * not written, so functions can be checked on any thread.
 */

#include "wasm/validate.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The number of values and blocks the stacks first have room for. */
#define VALIDATE_FIRST_ROOM	32U

/*
 * The most values a function's stack holds.  Far past what can be compiled (a
 * register's number is 16 bits), it keeps a module that pushes many results
 * again and again from taking all the memory.
 */
#define VALIDATE_MAX_HEIGHT	(1U << 24)

/* The opcode of the block that is the whole function or expression. */
#define VALIDATE_OUTERMOST	0xffffffffU

/* The two forms of the exception instructions, as bits: one function may use only one. */
#define VALIDATE_LEGACY_EXCEPTIONS	1U	/* try and rethrow */
#define VALIDATE_EXNREF_EXCEPTIONS	2U	/* try_table and throw_ref */

/* A list of value types. */
struct validate_types {
	const uint8_t *types;
	uint32_t count;
};

/* One open block: what opened it, the types it takes and gives, and where its values start. */
struct validate_block {
	uint32_t opcode;
	struct validate_types takes;
	struct validate_types gives;
	uint32_t height;		/* of the value stack at its start, below what it takes */
	uint8_t unreachable;		/* the rest of the block is never run */
};

/* One value on the stack: its type (WASM_TYPE_NONE for any) and the code of what pushed it. */
struct validate_value {
	uint8_t type;
	uint16_t made;
};

/*
 * The state of checking one function, or the constant expressions of a module:
 * the reader over its bytes, the instruction being checked, the locals and the
 * two stacks.  constant says that only what may stand in a constant expression
 * is read, and that globals_below is the first global it may not get.
 */
struct validator {
	const struct wasm_module *module;
	const uint8_t *declared;
	struct wasm_reader reader;
	struct wasm_instruction instruction;
	const uint8_t *locals;
	uint32_t local_count;
	struct validate_value *values;
	uint32_t value_count;
	uint32_t value_room;
	struct validate_block *blocks;
	uint32_t block_count;
	uint32_t block_room;
	uint32_t globals_below;
	int constant;
	uint8_t exception_forms;	/* the forms of exception instructions seen so far */
};

/* The one-type lists of the blocks whose type is a single value type, and of i32. */
static const uint8_t validate_single_types[] = {
	WASM_TYPE_I32,
	WASM_TYPE_I64,
	WASM_TYPE_F32,
	WASM_TYPE_F64,
	WASM_TYPE_FUNCREF,
	WASM_TYPE_EXTERNREF,
	WASM_TYPE_EXNREF
};

static const char *validate_type_name(uint8_t type);
static uint8_t validate_letter_type(char letter);
static void validate_release(struct validator *validator);
static int validate_push(struct validator *validator, uint8_t type);
static int validate_pop(struct validator *validator, uint8_t expected, uint32_t operand, uint8_t *actual);
static int validate_pop_types(struct validator *validator, struct validate_types types);
static int validate_push_types(struct validator *validator, struct validate_types types);
static int validate_match_types(struct validator *validator, struct validate_types types);
static int validate_type_error(struct validator *validator, uint8_t expected, uint32_t operand, const struct validate_value *found);
static int validate_push_block(struct validator *validator, uint32_t opcode, struct validate_types takes, struct validate_types gives);
static int validate_close_values(struct validator *validator);
static void validate_unreachable(struct validator *validator);
static int validate_label(struct validator *validator, uint32_t depth, struct validate_types *types);
static int validate_block_type(struct validator *validator, struct validate_types *takes, struct validate_types *gives);
static struct validate_types validate_signature_types(const struct wasm_module *module, uint32_t type, int results);
static int validate_run(struct validator *validator);
static int validate_step(struct validator *validator);
static int validate_step_control(struct validator *validator);
static int validate_step_exception(struct validator *validator);
static int validate_step_clause(struct validator *validator);
static int validate_try_table(struct validator *validator);
static int validate_catch_clause(struct validator *validator, const struct wasm_clause *clause);
static int validate_note_form(struct validator *validator, uint8_t form);
static int validate_tag(struct validator *validator, uint32_t tag, struct validate_types *takes);
static int validate_step_branch(struct validator *validator);
static int validate_br_table(struct validator *validator);
static int validate_step_call(struct validator *validator);
static int validate_step_value(struct validator *validator);
static int validate_step_variable(struct validator *validator);
static int validate_step_table(struct validator *validator);
static int validate_step_plain(struct validator *validator);
static int validate_check_memory(struct validator *validator);
static int validate_check_data(struct validator *validator, uint32_t segment);
static int validate_constant(struct validator *validator, const uint8_t *expected);
static void validate_constant_range(struct validator *validator, struct wasm_span span);
static int validate_declare(const struct wasm_module *module, uint8_t *declared, struct wasm_error *error);
static int validate_declare_expressions(const struct wasm_module *module, struct wasm_span span, uint8_t *declared, struct wasm_error *error);
static int validate_globals(struct validator *validator);
static int validate_elements(struct validator *validator);
static int validate_element(struct validator *validator, const struct wasm_elements *element);
static int validate_data(struct validator *validator);
static void validate_name_function(struct wasm_error *error, uint32_t function);

/*
 * Validates one function the module defines.
 *
 * declared has a byte for each function of the module, set for the ones that
 * ref.func may name.  An imported function has nothing to check.
 */
int
wasm_function_check(
	const struct wasm_module *module,
	uint32_t function,
	const uint8_t *declared,
	struct wasm_error *error)
{
	struct validator validator;
	const struct wasm_function *entry;
	struct validate_types takes;
	struct validate_types gives;
	uint8_t *locals;
	uint32_t count;
	int status;

	/* Starts with no error. */
	memset(error, 0, sizeof(*error));
	memset(&validator, 0, sizeof(validator));
	validator.module = module;
	validator.declared = declared;
	validator.reader.bytes = module->bytes;
	validator.reader.error = error;

	/* Only a function the module has can be checked, and an imported one has no body. */
	if (function >= module->function_count)
		return wasm_reader_fail(&validator.reader, 0U, "unknown function %u", (unsigned)function);

	entry = &module->functions[function];
	if (entry->import != WASM_NONE)
		return 0;

	/* Reads the locals from the body. */
	validator.reader.at = entry->body.offset;
	validator.reader.end = entry->body.offset + entry->body.length;
	status = wasm_body_locals(&validator.reader, module, function, &locals, &count);
	if (status != 0)
		return status;

	validator.locals = locals;
	validator.local_count = count;

	/* The whole function is a block that gives its results. */
	takes.types = NULL;
	takes.count = 0U;
	gives = validate_signature_types(module, entry->type, 1);
	status = validate_push_block(&validator, VALIDATE_OUTERMOST, takes, gives);
	if (status == 0)
		status = validate_run(&validator);

	/* The last end is the last byte of the body. */
	if (status == 0 && validator.reader.at != validator.reader.end)
		status = wasm_reader_fail(&validator.reader, validator.reader.at, "operators after the end of function");

	validate_release(&validator);
	free(locals);
	if (status != 0)
		return status;

	/* Succeeded: the function is valid. */
	return 0;
}

/*
 * Validates every constant expression, segment and function of a module that
 * wasm_module_read has read.
 */
int
wasm_module_check(
	const struct wasm_module *module,
	struct wasm_error *error)
{
	int status;

	/* Checks it all, with nothing to stop it. */
	status = wasm_module_check_until(module, NULL, NULL, error);
	if (status != 0)
		return status;

	/* Succeeded: the module is valid. */
	return 0;
}

/*
 * As wasm_module_check, but asks stop (NULL: none), given context, before
 * each function, and ends with ECANCELED once it says so.
 */
int
wasm_module_check_until(
	const struct wasm_module *module,
	wasm_check_stop stop,
	void *context,
	struct wasm_error *error)
{
	struct validator validator;
	uint8_t *declared;
	uint32_t function;
	int stopped;
	int status;

	/* Starts with no error. */
	memset(error, 0, sizeof(*error));

	/* Marks the functions that ref.func may name. */
	declared = calloc((size_t)module->function_count + 1U, 1U);
	if (declared == NULL)
		return ENOMEM;

	status = validate_declare(module, declared, error);

	/* Checks the constant expressions of the globals and the segments. */
	memset(&validator, 0, sizeof(validator));
	validator.module = module;
	validator.declared = declared;
	validator.constant = 1;
	validator.reader.bytes = module->bytes;
	validator.reader.error = error;
	if (status == 0)
		status = validate_globals(&validator);
	if (status == 0)
		status = validate_elements(&validator);
	if (status == 0)
		status = validate_data(&validator);
	validate_release(&validator);

	/* Checks each function, naming the one that is wrong. */
	for (function = module->imported_functions; status == 0 && function < module->function_count; function++) {
		/* Nothing may want the answer any more. */
		stopped = 0;
		if (stop != NULL)
			stopped = stop(context);
		if (stopped != 0) {
			status = ECANCELED;
			break;
		}

		status = wasm_function_check(module, function, declared, error);
		if (status == EINVAL)
			validate_name_function(error, function);
	}

	free(declared);
	if (status != 0)
		return status;

	/* Succeeded: the module is valid. */
	return 0;
}

/* Puts "Compiling function #N failed: " before the text of an error, which is cut at its end when too long. */
static void
validate_name_function(
	struct wasm_error *error,
	uint32_t function)
{
	char text[WASM_ERROR_TEXT];

	/* A copy of the text, for it is written over from its start. */
	memcpy(text, error->text, sizeof(text));
	text[sizeof(text) - 1U] = '\0';

	/* The number counts the imported functions too; 120 bytes of text always fit after it. */
	snprintf(error->text, sizeof(error->text), "Compiling function #%u failed: %.120s", (unsigned)function, text);
}

/* The name of a value type, for a message. */
static const char *
validate_type_name(
	uint8_t type)
{
	/* Names each type. */
	switch (type) {
	case WASM_TYPE_I32:
		return "i32";
	case WASM_TYPE_I64:
		return "i64";
	case WASM_TYPE_F32:
		return "f32";
	case WASM_TYPE_F64:
		return "f64";
	case WASM_TYPE_FUNCREF:
		return "funcref";
	case WASM_TYPE_EXTERNREF:
		return "externref";
	case WASM_TYPE_EXNREF:
		return "exnref";
	default:
		break;
	}

	/* The type of a value that may be anything. */
	return "any";
}

/* The type a letter of the table stands for. */
static uint8_t
validate_letter_type(
	char letter)
{
	/* The four number types have one letter each. */
	switch (letter) {
	case 'i':
		return WASM_TYPE_I32;
	case 'I':
		return WASM_TYPE_I64;
	case 'f':
		return WASM_TYPE_F32;
	default:
		break;
	}

	/* The last is f64. */
	return WASM_TYPE_F64;
}

/* Frees the two stacks. */
static void
validate_release(
	struct validator *validator)
{
	free(validator->values);
	free(validator->blocks);
	validator->values = NULL;
	validator->blocks = NULL;
	validator->value_count = 0U;
	validator->value_room = 0U;
	validator->block_count = 0U;
	validator->block_room = 0U;
}

/* Pushes a value of a type, made by the instruction being checked. */
static int
validate_push(
	struct validator *validator,
	uint8_t type)
{
	struct validate_value *values;
	uint32_t room;

	/* A stack that would grow without end is refused like a memory that runs out. */
	if (validator->value_count >= VALIDATE_MAX_HEIGHT)
		return ENOMEM;

	/* Makes room for the value. */
	if (validator->value_count == validator->value_room) {
		room = VALIDATE_FIRST_ROOM;
		if (validator->value_room != 0U)
			room = validator->value_room * 2U;
		values = realloc(validator->values, (size_t)room * sizeof(*values));
		if (values == NULL)
			return ENOMEM;

		validator->values = values;
		validator->value_room = room;
	}

	validator->values[validator->value_count].type = type;
	validator->values[validator->value_count].made = 0U;
	if (validator->instruction.info != NULL)
		validator->values[validator->value_count].made = validator->instruction.info->code;
	validator->value_count++;

	/* Succeeded: the value is on the stack. */
	return 0;
}

/*
 * Pops a value of the expected type (WASM_TYPE_NONE for any), which is the
 * instruction's operand of that number; actual gets the type found, which is
 * WASM_TYPE_NONE when it is not known.
 */
static int
validate_pop(
	struct validator *validator,
	uint8_t expected,
	uint32_t operand,
	uint8_t *actual)
{
	const struct validate_block *block;
	const struct validate_value *value;

	/* At the block's bottom there is nothing, or anything at all when the rest is not run. */
	block = &validator->blocks[validator->block_count - 1U];
	if (validator->value_count == block->height) {
		if (block->unreachable == 0U)
			return validate_type_error(validator, expected, operand, NULL);

		*actual = WASM_TYPE_NONE;
		return 0;
	}

	/* The value's type must be the expected one, when both are known. */
	value = &validator->values[validator->value_count - 1U];
	if (expected != WASM_TYPE_NONE && value->type != WASM_TYPE_NONE && value->type != expected)
		return validate_type_error(validator, expected, operand, value);

	validator->value_count--;
	*actual = value->type;

	/* Succeeded: the value is popped. */
	return 0;
}

/* Pops values of a list of types, the last first. */
static int
validate_pop_types(
	struct validator *validator,
	struct validate_types types)
{
	uint32_t index;
	uint8_t actual;
	int status;

	/* The last type of the list is on top. */
	for (index = types.count; index > 0U; index--) {
		status = validate_pop(validator, types.types[index - 1U], index - 1U, &actual);
		if (status != 0)
			return status;
	}

	/* Succeeded: the values are popped. */
	return 0;
}

/* Pushes values of a list of types, the first first. */
static int
validate_push_types(
	struct validator *validator,
	struct validate_types types)
{
	uint32_t index;
	int status;

	/* Pushes each in order. */
	for (index = 0U; index < types.count; index++) {
		status = validate_push(validator, types.types[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the values are on the stack. */
	return 0;
}

/* Checks that the top of the stack holds a list of types, and leaves it as it is. */
static int
validate_match_types(
	struct validator *validator,
	struct validate_types types)
{
	const struct validate_block *block;
	const struct validate_value *value;
	uint32_t index;
	uint32_t depth;
	uint8_t expected;

	/* Looks at the values from the top down, the last type first. */
	block = &validator->blocks[validator->block_count - 1U];
	depth = 0U;
	for (index = types.count; index > 0U; index--) {
		expected = types.types[index - 1U];
		if (validator->value_count - depth == block->height) {
			if (block->unreachable == 0U)
				return validate_type_error(validator, expected, index - 1U, NULL);

			return 0;
		}

		value = &validator->values[validator->value_count - depth - 1U];
		if (value->type != WASM_TYPE_NONE && value->type != expected)
			return validate_type_error(validator, expected, index - 1U, value);

		depth++;
	}

	/* Succeeded: the values are of those types. */
	return 0;
}

/* Reports a value of the wrong type, or none (found NULL), for an operand of the instruction. */
static int
validate_type_error(
	struct validator *validator,
	uint8_t expected,
	uint32_t operand,
	const struct validate_value *found)
{
	const struct wasm_opcode_info *made;
	const char *name;
	const char *maker;
	uint32_t offset;

	name = validator->instruction.info->text;
	offset = validator->instruction.offset;

	/* Nothing is on the stack for the operand. */
	if (found == NULL) {
		if (expected == WASM_TYPE_NONE)
			return wasm_reader_fail(&validator->reader, offset, "%s[%u] expected a value, found nothing", name, (unsigned)operand);

		return wasm_reader_fail(&validator->reader, offset, "%s[%u] expected type %s, found nothing",
					name, (unsigned)operand, validate_type_name(expected));
	}

	/* Names the instruction that made the value. */
	maker = "a value";
	made = wasm_opcode_find(found->made);
	if (made != NULL)
		maker = made->text;

	return wasm_reader_fail(&validator->reader, offset, "%s[%u] expected type %s, found %s of type %s",
				name, (unsigned)operand, validate_type_name(expected), maker, validate_type_name(found->type));
}

/* Opens a block, then pushes what it takes. */
static int
validate_push_block(
	struct validator *validator,
	uint32_t opcode,
	struct validate_types takes,
	struct validate_types gives)
{
	struct validate_block *blocks;
	struct validate_block *block;
	uint32_t room;
	int status;

	/* Makes room for the block; a body's size bounds how many there are. */
	if (validator->block_count == validator->block_room) {
		room = VALIDATE_FIRST_ROOM;
		if (validator->block_room != 0U)
			room = validator->block_room * 2U;
		blocks = realloc(validator->blocks, (size_t)room * sizeof(*blocks));
		if (blocks == NULL)
			return ENOMEM;

		validator->blocks = blocks;
		validator->block_room = room;
	}

	/* Records the block, whose values start below what it takes. */
	block = &validator->blocks[validator->block_count];
	block->opcode = opcode;
	block->takes = takes;
	block->gives = gives;
	block->height = validator->value_count;
	block->unreachable = 0U;
	validator->block_count++;

	/* What it takes is inside it. */
	status = validate_push_types(validator, takes);
	if (status != 0)
		return status;

	/* Succeeded: the block is open. */
	return 0;
}

/* Checks the end of the block on top: what it gives is there, and nothing else. */
static int
validate_close_values(
	struct validator *validator)
{
	const struct validate_block *block;
	int status;

	/* Takes what the block gives. */
	block = &validator->blocks[validator->block_count - 1U];
	status = validate_pop_types(validator, block->gives);
	if (status != 0)
		return status;

	/* Nothing may be left. */
	if (validator->value_count != block->height)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "%s: %u values are left on the stack",
					validator->instruction.info->text, (unsigned)(validator->value_count - block->height));

	/* Succeeded: the block's values are right. */
	return 0;
}

/* Throws away the block's values, as the rest of it is never run. */
static void
validate_unreachable(
	struct validator *validator)
{
	struct validate_block *block;

	block = &validator->blocks[validator->block_count - 1U];
	validator->value_count = block->height;
	block->unreachable = 1U;
}

/* Finds the types a branch to the label of that depth takes. */
static int
validate_label(
	struct validator *validator,
	uint32_t depth,
	struct validate_types *types)
{
	const struct validate_block *block;

	/* The depth counts the open blocks from the innermost. */
	if (depth >= validator->block_count)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "unknown label %u", (unsigned)depth);

	/* A branch to a loop starts it again with what it takes; to any other block, leaves it with what it gives. */
	block = &validator->blocks[validator->block_count - 1U - depth];
	if (block->opcode == WASM_OP_LOOP) {
		*types = block->takes;
	} else {
		*types = block->gives;
	}

	/* Succeeded: the label exists. */
	return 0;
}

/* Finds what a block, loop or if takes and gives from its block type. */
static int
validate_block_type(
	struct validator *validator,
	struct validate_types *takes,
	struct validate_types *gives)
{
	int64_t block;
	uint32_t type;
	uint32_t index;

	/* A function type gives both lists. */
	block = validator->instruction.block;
	takes->types = NULL;
	takes->count = 0U;
	gives->types = NULL;
	gives->count = 0U;
	if ((block & WASM_BLOCK_NUMBER) != 0) {
		block &= ~WASM_BLOCK_NUMBER;
		if (block >= (int64_t)validator->module->type_count)
			return wasm_reader_fail(&validator->reader, validator->instruction.offset, "unknown type %u", (unsigned)block);

		type = (uint32_t)block;
		*takes = validate_signature_types(validator->module, type, 0);
		*gives = validate_signature_types(validator->module, type, 1);
		return 0;
	}

	/* The empty type gives nothing; a value type gives one value. */
	for (index = 0U; index < sizeof(validate_single_types); index++) {
		if ((int64_t)validate_single_types[index] == block) {
			gives->types = &validate_single_types[index];
			gives->count = 1U;
		}
	}

	/* Succeeded: the lists are found. */
	return 0;
}

/* The parameters (results 0) or results (results 1) of a function type. */
static struct validate_types
validate_signature_types(
	const struct wasm_module *module,
	uint32_t type,
	int results)
{
	const struct wasm_signature *signature;
	struct validate_types types;

	/* The results follow the parameters in the module's list. */
	signature = &module->types[type];
	types.types = module->value_types + signature->first;
	types.count = signature->parameters;
	if (results != 0) {
		types.types += signature->parameters;
		types.count = signature->results;
	}

	/* Succeeded: the list. */
	return types;
}

/* Checks instructions until the outermost block ends. */
static int
validate_run(
	struct validator *validator)
{
	int status;

	/* The last end closes the outermost block. */
	while (validator->block_count > 0U) {
		status = wasm_instruction_read(&validator->reader, &validator->instruction);
		if (status != 0)
			return status;

		status = validate_step(validator);
		if (status != 0)
			return status;
	}

	/* Succeeded: the outermost block is closed. */
	return 0;
}

/* Checks one instruction, by what kind of thing it does. */
static int
validate_step(
	struct validator *validator)
{
	uint16_t code;
	int status;

	/* The instructions whose types the table gives are checked from it, the rest by hand. */
	code = validator->instruction.info->code;
	switch (code) {
	case WASM_OP_UNREACHABLE:
	case WASM_OP_NOP:
	case WASM_OP_BLOCK:
	case WASM_OP_LOOP:
	case WASM_OP_IF:
	case WASM_OP_ELSE:
	case WASM_OP_END:
	case WASM_OP_TRY:
		status = validate_step_control(validator);
		break;
	case WASM_OP_TRY_TABLE:
		status = validate_try_table(validator);
		break;
	case WASM_OP_CATCH:
	case WASM_OP_CATCH_ALL:
	case WASM_OP_THROW:
	case WASM_OP_RETHROW:
	case WASM_OP_THROW_REF:
	case WASM_OP_DELEGATE:
		status = validate_step_exception(validator);
		break;
	case WASM_OP_BR:
	case WASM_OP_BR_IF:
	case WASM_OP_BR_TABLE:
	case WASM_OP_RETURN:
		status = validate_step_branch(validator);
		break;
	case WASM_OP_CALL:
	case WASM_OP_CALL_INDIRECT:
	case WASM_OP_RETURN_CALL:
	case WASM_OP_RETURN_CALL_INDIRECT:
		status = validate_step_call(validator);
		break;
	case WASM_OP_DROP:
	case WASM_OP_SELECT:
	case WASM_OP_SELECT_TYPED:
	case WASM_OP_REF_NULL:
	case WASM_OP_REF_IS_NULL:
	case WASM_OP_REF_FUNC:
		status = validate_step_value(validator);
		break;
	case WASM_OP_LOCAL_GET:
	case WASM_OP_LOCAL_SET:
	case WASM_OP_LOCAL_TEE:
	case WASM_OP_GLOBAL_GET:
	case WASM_OP_GLOBAL_SET:
		status = validate_step_variable(validator);
		break;
	case WASM_OP_TABLE_GET:
	case WASM_OP_TABLE_SET:
	case WASM_OP_DATA_DROP:
	case WASM_OP_TABLE_INIT:
	case WASM_OP_ELEM_DROP:
	case WASM_OP_TABLE_COPY:
	case WASM_OP_TABLE_GROW:
	case WASM_OP_TABLE_SIZE:
	case WASM_OP_TABLE_FILL:
		status = validate_step_table(validator);
		break;
	default:
		status = validate_step_plain(validator);
		break;
	}

	/* Reports what was wrong. */
	if (status != 0)
		return status;

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* unreachable, nop, block, loop, if, else, try and end. */
static int
validate_step_control(
	struct validator *validator)
{
	struct validate_block *block;
	struct validate_types takes;
	struct validate_types gives;
	uint32_t offset;
	uint16_t code;
	uint8_t actual;
	int differs;
	int status;

	code = validator->instruction.info->code;
	offset = validator->instruction.offset;

	/* Each of these has its own rule. */
	switch (code) {
	case WASM_OP_UNREACHABLE:
		validate_unreachable(validator);
		break;
	case WASM_OP_NOP:
		break;
	case WASM_OP_BLOCK:
	case WASM_OP_LOOP:
	case WASM_OP_IF:
	case WASM_OP_TRY:
		if (code == WASM_OP_TRY) {
			status = validate_note_form(validator, VALIDATE_LEGACY_EXCEPTIONS);
			if (status != 0)
				return status;
		}

		status = validate_block_type(validator, &takes, &gives);
		if (status != 0)
			return status;

		/* if takes its condition from the top, above what the block takes. */
		if (code == WASM_OP_IF) {
			status = validate_pop(validator, WASM_TYPE_I32, takes.count, &actual);
			if (status != 0)
				return status;
		}

		status = validate_pop_types(validator, takes);
		if (status != 0)
			return status;

		status = validate_push_block(validator, code, takes, gives);
		if (status != 0)
			return status;

		break;
	case WASM_OP_ELSE:
		block = &validator->blocks[validator->block_count - 1U];
		if (block->opcode != WASM_OP_IF)
			return wasm_reader_fail(&validator->reader, offset, "else without an if");

		status = validate_close_values(validator);
		if (status != 0)
			return status;

		/* The other arm starts as the first one did. */
		block->opcode = WASM_OP_ELSE;
		block->unreachable = 0U;
		status = validate_push_types(validator, block->takes);
		if (status != 0)
			return status;

		break;
	default:
		status = validate_close_values(validator);
		if (status != 0)
			return status;

		/* Without an else, an if gives what it takes when the condition is false. */
		block = &validator->blocks[validator->block_count - 1U];
		if (block->opcode == WASM_OP_IF) {
			differs = 0;
			if (block->takes.count != block->gives.count)
				differs = 1;
			else if (block->takes.count != 0U)
				differs = memcmp(block->takes.types, block->gives.types, block->takes.count);
			if (differs != 0)
				return wasm_reader_fail(&validator->reader, offset, "if without else: type mismatch");
		}

		/* What it gives goes onto the block around it. */
		gives = block->gives;
		validator->block_count--;
		if (validator->block_count == 0U)
			break;

		status = validate_push_types(validator, gives);
		if (status != 0)
			return status;

		break;
	}

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* throw, rethrow, throw_ref, delegate, and the clauses of a try: catch and catch_all. */
static int
validate_step_exception(
	struct validator *validator)
{
	const struct validate_block *block;
	struct validate_types takes;
	struct validate_types gives;
	uint32_t depth;
	uint32_t offset;
	uint16_t code;
	uint8_t actual;
	int status;

	code = validator->instruction.info->code;
	offset = validator->instruction.offset;
	depth = validator->instruction.index;

	/* Each of these has its own rule. */
	switch (code) {
	case WASM_OP_CATCH:
	case WASM_OP_CATCH_ALL:
		status = validate_step_clause(validator);
		if (status != 0)
			return status;

		break;
	case WASM_OP_THROW:
		status = validate_tag(validator, validator->instruction.index, &takes);
		if (status != 0)
			return status;

		status = validate_pop_types(validator, takes);
		if (status != 0)
			return status;

		validate_unreachable(validator);
		break;
	case WASM_OP_THROW_REF:
		status = validate_note_form(validator, VALIDATE_EXNREF_EXCEPTIONS);
		if (status != 0)
			return status;

		status = validate_pop(validator, WASM_TYPE_EXNREF, 0U, &actual);
		if (status != 0)
			return status;

		validate_unreachable(validator);
		break;
	case WASM_OP_RETHROW:
		status = validate_note_form(validator, VALIDATE_LEGACY_EXCEPTIONS);
		if (status != 0)
			return status;

		if (depth >= validator->block_count)
			return wasm_reader_fail(&validator->reader, offset, "unknown label %u", (unsigned)depth);

		/* Only a block that is in a catch has an exception to throw again. */
		block = &validator->blocks[validator->block_count - 1U - depth];
		if (block->opcode != WASM_OP_CATCH && block->opcode != WASM_OP_CATCH_ALL)
			return wasm_reader_fail(&validator->reader, offset, "rethrow not targeting catch or catch-all");

		validate_unreachable(validator);
		break;
	default:
		block = &validator->blocks[validator->block_count - 1U];
		if (block->opcode != WASM_OP_TRY)
			return wasm_reader_fail(&validator->reader, offset, "delegate does not match a try");

		/* The label is counted among the blocks around this one, which the delegation closes. */
		if (depth >= validator->block_count - 1U)
			return wasm_reader_fail(&validator->reader, offset, "invalid branch depth: %u", (unsigned)depth);

		status = validate_close_values(validator);
		if (status != 0)
			return status;

		/* What it gives goes onto the block around it. */
		gives = block->gives;
		validator->block_count--;
		status = validate_push_types(validator, gives);
		if (status != 0)
			return status;

		break;
	}

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* catch and catch_all: what the try or the catch before gives ends it, and a catch begins with what its tag carries. */
static int
validate_step_clause(
	struct validator *validator)
{
	struct validate_block *block;
	struct validate_types takes;
	uint32_t offset;
	uint16_t code;
	int status;

	code = validator->instruction.info->code;
	offset = validator->instruction.offset;

	/* A clause follows the body of a try or an earlier catch, and nothing follows a catch_all. */
	block = &validator->blocks[validator->block_count - 1U];
	if (block->opcode == WASM_OP_CATCH_ALL) {
		if (code == WASM_OP_CATCH)
			return wasm_reader_fail(&validator->reader, offset, "catch after catch-all for try");

		return wasm_reader_fail(&validator->reader, offset, "catch-all already present for try");
	}

	if (block->opcode != WASM_OP_TRY && block->opcode != WASM_OP_CATCH) {
		if (code == WASM_OP_CATCH)
			return wasm_reader_fail(&validator->reader, offset, "catch does not match a try");

		return wasm_reader_fail(&validator->reader, offset, "catch-all does not match a try");
	}

	takes.types = NULL;
	takes.count = 0U;
	if (code == WASM_OP_CATCH) {
		status = validate_tag(validator, validator->instruction.index, &takes);
		if (status != 0)
			return status;
	}

	status = validate_close_values(validator);
	if (status != 0)
		return status;

	/* The clause starts with what the exception carries, and is reached on its own. */
	block->opcode = code;
	block->unreachable = 0U;
	status = validate_push_types(validator, takes);
	if (status != 0)
		return status;

	/* Succeeded: the clause is open. */
	return 0;
}

/*
 * try_table: the labels of its clauses are counted outside it, so they are
 * checked before its block opens.
 */
static int
validate_try_table(
	struct validator *validator)
{
	struct validate_types takes;
	struct validate_types gives;
	struct wasm_reader clauses;
	struct wasm_clause clause;
	uint32_t index;
	int status;

	status = validate_note_form(validator, VALIDATE_EXNREF_EXCEPTIONS);
	if (status != 0)
		return status;

	status = validate_block_type(validator, &takes, &gives);
	if (status != 0)
		return status;

	status = validate_pop_types(validator, takes);
	if (status != 0)
		return status;

	/* Reads the clauses again from where the instruction keeps them. */
	clauses = validator->reader;
	clauses.at = validator->instruction.targets.offset;
	clauses.end = clauses.at + validator->instruction.targets.length;
	for (index = 0U; index < validator->instruction.index; index++) {
		status = wasm_clause_read(&clauses, &clause);
		if (status != 0)
			return status;

		status = validate_catch_clause(validator, &clause);
		if (status != 0)
			return status;
	}

	status = validate_push_block(validator, WASM_OP_TRY_TABLE, takes, gives);
	if (status != 0)
		return status;

	/* Succeeded: the block is open. */
	return 0;
}

/* A clause's label takes exactly what the clause gives: what the tag carries, then the exception for the _ref kinds. */
static int
validate_catch_clause(
	struct validator *validator,
	const struct wasm_clause *clause)
{
	struct validate_types carried;
	struct validate_types target;
	uint32_t given;
	int differs;
	int status;

	/* The kinds that name a tag give what it carries. */
	carried.types = NULL;
	carried.count = 0U;
	if (clause->kind == WASM_CLAUSE_CATCH || clause->kind == WASM_CLAUSE_CATCH_REF) {
		status = validate_tag(validator, clause->tag, &carried);
		if (status != 0)
			return status;
	}

	status = validate_label(validator, clause->label, &target);
	if (status != 0)
		return status;

	/* The _ref kinds give the exception after that. */
	given = carried.count;
	if (clause->kind == WASM_CLAUSE_CATCH_REF || clause->kind == WASM_CLAUSE_CATCH_ALL_REF)
		given++;

	/* The label's types must be those, one for one. */
	differs = 0;
	if (target.count != given) {
		differs = 1;
	} else if (carried.count != 0U) {
		differs = memcmp(target.types, carried.types, carried.count);
	}

	if (differs == 0 && given != carried.count && target.types[carried.count] != WASM_TYPE_EXNREF)
		differs = 1;

	if (differs != 0)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset,
					"try_table: a clause's types do not match label %u", (unsigned)clause->label);

	/* Succeeded: the clause fits its label. */
	return 0;
}

/* Notes a form of exception instruction; a function may not use both. */
static int
validate_note_form(
	struct validator *validator,
	uint8_t form)
{
	uint8_t both;

	validator->exception_forms |= form;
	both = VALIDATE_LEGACY_EXCEPTIONS | VALIDATE_EXNREF_EXCEPTIONS;
	if (validator->exception_forms == both)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset,
					"module uses a mix of legacy and new exception handling instructions");

	/* Succeeded: only one form so far. */
	return 0;
}

/* Finds what an exception of a tag of the module carries. */
static int
validate_tag(
	struct validator *validator,
	uint32_t tag,
	struct validate_types *takes)
{
	/* The tag must be one of the module's. */
	if (tag >= validator->module->tag_count)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "unknown tag %u", (unsigned)tag);

	*takes = validate_signature_types(validator->module, validator->module->tags[tag].type, 0);

	/* Succeeded: the list. */
	return 0;
}

/* br, br_if, br_table and return. */
static int
validate_step_branch(
	struct validator *validator)
{
	struct validate_types types;
	uint16_t code;
	uint8_t actual;
	int status;

	/* Each leaves the block, or may. */
	code = validator->instruction.info->code;
	if (code == WASM_OP_BR_TABLE) {
		status = validate_br_table(validator);
		if (status != 0)
			return status;

		return 0;
	}

	/* return leaves the function with its results; br and br_if a label with its types. */
	if (code == WASM_OP_RETURN) {
		types = validator->blocks[0].gives;
	} else {
		status = validate_label(validator, validator->instruction.index, &types);
		if (status != 0)
			return status;
	}

	/* br_if takes its condition first, and keeps the values when it does not branch. */
	if (code == WASM_OP_BR_IF) {
		status = validate_pop(validator, WASM_TYPE_I32, types.count, &actual);
		if (status != 0)
			return status;
	}

	status = validate_pop_types(validator, types);
	if (status != 0)
		return status;

	if (code == WASM_OP_BR_IF) {
		status = validate_push_types(validator, types);
		if (status != 0)
			return status;
	} else {
		validate_unreachable(validator);
	}

	/* Succeeded: the branch is valid. */
	return 0;
}

/* br_table: every target takes as many values as the default, and they suit each. */
static int
validate_br_table(
	struct validator *validator)
{
	struct validate_types fallback;
	struct validate_types types;
	struct validate_types checked;
	struct wasm_reader targets;
	uint32_t depth;
	uint32_t index;
	uint8_t actual;
	int status;

	/* The default target says how many values the targets take. */
	status = validate_label(validator, validator->instruction.second, &fallback);
	if (status != 0)
		return status;

	/* Takes the index. */
	status = validate_pop(validator, WASM_TYPE_I32, fallback.count, &actual);
	if (status != 0)
		return status;

	/* Looks at each target's values without taking them; one list checked once need not be again. */
	targets = validator->reader;
	targets.at = validator->instruction.targets.offset;
	targets.end = validator->instruction.targets.offset + validator->instruction.targets.length;
	checked.types = NULL;
	checked.count = 0U;
	for (index = 0U; index < validator->instruction.index; index++) {
		status = wasm_read_u32(&targets, &depth, "label");
		if (status != 0)
			return status;

		status = validate_label(validator, depth, &types);
		if (status != 0)
			return status;

		if (types.count != fallback.count)
			return wasm_reader_fail(&validator->reader, validator->instruction.offset, "br_table arity mismatch");

		if (types.types == checked.types && types.count == checked.count)
			continue;

		status = validate_match_types(validator, types);
		if (status != 0)
			return status;

		checked = types;
	}

	/* Takes the default's values; the rest of the block is never run. */
	status = validate_pop_types(validator, fallback);
	if (status != 0)
		return status;

	validate_unreachable(validator);

	/* Succeeded: every target is right. */
	return 0;
}

/* call and call_indirect, and the same in the place of a return. */
static int
validate_step_call(
	struct validator *validator)
{
	const struct wasm_module *module;
	const struct wasm_instruction *instruction;
	struct validate_types takes;
	struct validate_types gives;
	uint32_t type;
	uint32_t code;
	uint8_t actual;
	int indirect;
	int tail;
	int differs;
	int status;

	/* A direct call names a function; an indirect one a type and a table, and takes the index last. */
	module = validator->module;
	instruction = &validator->instruction;
	code = instruction->info->code;
	indirect = 0;
	if (code == WASM_OP_CALL_INDIRECT || code == WASM_OP_RETURN_CALL_INDIRECT)
		indirect = 1;
	tail = 0;
	if (code == WASM_OP_RETURN_CALL || code == WASM_OP_RETURN_CALL_INDIRECT)
		tail = 1;
	if (indirect == 0) {
		if (instruction->index >= module->function_count)
			return wasm_reader_fail(&validator->reader, instruction->offset, "unknown function %u", (unsigned)instruction->index);

		type = module->functions[instruction->index].type;
	} else {
		if (instruction->second >= module->table_count)
			return wasm_reader_fail(&validator->reader, instruction->offset, "unknown table %u", (unsigned)instruction->second);

		if (module->tables[instruction->second].element != WASM_TYPE_FUNCREF)
			return wasm_reader_fail(&validator->reader, instruction->offset, "%s needs a table of funcref", instruction->info->text);

		type = instruction->index;
		if (type >= module->type_count)
			return wasm_reader_fail(&validator->reader, instruction->offset, "unknown type %u", (unsigned)type);
	}

	takes = validate_signature_types(module, type, 0);
	gives = validate_signature_types(module, type, 1);

	/* A call in the place of a return gives the function's results, so the callee's must be the same. */
	if (tail != 0) {
		differs = 1;
		if (gives.count == validator->blocks[0].gives.count)
			differs = memcmp(gives.types, validator->blocks[0].gives.types, gives.count);
		if (differs != 0)
			return wasm_reader_fail(&validator->reader, instruction->offset, "%s: tail call type error", instruction->info->text);
	}

	if (indirect != 0) {
		status = validate_pop(validator, WASM_TYPE_I32, takes.count, &actual);
		if (status != 0)
			return status;
	}

	/* Takes the arguments and gives the results. */
	status = validate_pop_types(validator, takes);
	if (status != 0)
		return status;

	/* Nothing after a call in the place of a return is run. */
	if (tail != 0) {
		validate_unreachable(validator);
		return 0;
	}

	status = validate_push_types(validator, gives);
	if (status != 0)
		return status;

	/* Succeeded: the call is valid. */
	return 0;
}

/* drop, the two selects and the reference instructions. */
static int
validate_step_value(
	struct validator *validator)
{
	const struct wasm_instruction *instruction;
	uint32_t offset;
	uint8_t condition;
	uint8_t first;
	uint8_t second;
	uint8_t type;
	int first_reference;
	int second_reference;
	int status;

	instruction = &validator->instruction;
	offset = instruction->offset;

	/* Each of these has its own rule. */
	status = 0;
	switch (instruction->info->code) {
	case WASM_OP_DROP:
		status = validate_pop(validator, WASM_TYPE_NONE, 0U, &first);
		break;
	case WASM_OP_SELECT:
		/* Without a type, select takes two numbers of one type. */
		status = validate_pop(validator, WASM_TYPE_I32, 2U, &condition);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_NONE, 1U, &second);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_NONE, 0U, &first);
		if (status != 0)
			break;

		first_reference = wasm_type_is_reference(first);
		second_reference = wasm_type_is_reference(second);
		if (first_reference != 0 || second_reference != 0)
			return wasm_reader_fail(&validator->reader, offset, "select: a number type is expected");

		if (first != WASM_TYPE_NONE && second != WASM_TYPE_NONE && first != second)
			return wasm_reader_fail(&validator->reader, offset, "select: types %s and %s differ",
						validate_type_name(first), validate_type_name(second));

		type = first;
		if (type == WASM_TYPE_NONE)
			type = second;
		status = validate_push(validator, type);
		break;
	case WASM_OP_SELECT_TYPED:
		if (instruction->index != 1U)
			return wasm_reader_fail(&validator->reader, offset, "select: invalid result arity %u", (unsigned)instruction->index);

		type = (uint8_t)instruction->value;
		status = validate_pop(validator, WASM_TYPE_I32, 2U, &condition);
		if (status == 0)
			status = validate_pop(validator, type, 1U, &second);
		if (status == 0)
			status = validate_pop(validator, type, 0U, &first);
		if (status == 0)
			status = validate_push(validator, type);
		break;
	case WASM_OP_REF_NULL:
		status = validate_push(validator, (uint8_t)instruction->index);
		break;
	case WASM_OP_REF_IS_NULL:
		status = validate_pop(validator, WASM_TYPE_NONE, 0U, &first);
		if (status != 0)
			break;

		first_reference = wasm_type_is_reference(first);
		if (first != WASM_TYPE_NONE && first_reference == 0)
			return wasm_reader_fail(&validator->reader, offset, "ref.is_null needs a reference, found %s", validate_type_name(first));

		status = validate_push(validator, WASM_TYPE_I32);
		break;
	default:
		if (instruction->index >= validator->module->function_count)
			return wasm_reader_fail(&validator->reader, offset, "unknown function %u", (unsigned)instruction->index);

		/* In a function body, only a function named outside of the bodies can be referred to. */
		if (validator->constant == 0 && validator->declared[instruction->index] == 0U)
			return wasm_reader_fail(&validator->reader, offset, "undeclared function reference %u", (unsigned)instruction->index);

		status = validate_push(validator, WASM_TYPE_FUNCREF);
		break;
	}

	/* Reports what was wrong. */
	if (status != 0)
		return status;

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* The local and global instructions. */
static int
validate_step_variable(
	struct validator *validator)
{
	const struct wasm_instruction *instruction;
	const struct wasm_global *global;
	uint32_t offset;
	uint16_t code;
	uint8_t type;
	uint8_t actual;
	int status;

	instruction = &validator->instruction;
	offset = instruction->offset;
	code = instruction->info->code;

	/* A global instruction names a global; a local one a local. */
	if (code == WASM_OP_GLOBAL_GET || code == WASM_OP_GLOBAL_SET) {
		if (instruction->index >= validator->module->global_count || (validator->constant != 0 && instruction->index >= validator->globals_below))
			return wasm_reader_fail(&validator->reader, offset, "unknown global %u", (unsigned)instruction->index);

		global = &validator->module->globals[instruction->index];
		if (code == WASM_OP_GLOBAL_SET && global->changes == 0U)
			return wasm_reader_fail(&validator->reader, offset, "global.set of an immutable global %u", (unsigned)instruction->index);

		if (validator->constant != 0 && global->changes != 0U)
			return wasm_reader_fail(&validator->reader, offset, "a constant expression cannot read a mutable global");

		type = global->type;
	} else {
		if (instruction->index >= validator->local_count)
			return wasm_reader_fail(&validator->reader, offset, "unknown local %u", (unsigned)instruction->index);

		type = validator->locals[instruction->index];
	}

	/* set and tee take a value of the type; get and tee give one. */
	status = 0;
	if (code == WASM_OP_LOCAL_SET || code == WASM_OP_GLOBAL_SET || code == WASM_OP_LOCAL_TEE)
		status = validate_pop(validator, type, 0U, &actual);
	if (status == 0 && (code == WASM_OP_LOCAL_GET || code == WASM_OP_GLOBAL_GET || code == WASM_OP_LOCAL_TEE))
		status = validate_push(validator, type);
	if (status != 0)
		return status;

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* The table instructions, data.drop and elem.drop. */
static int
validate_step_table(
	struct validator *validator)
{
	const struct wasm_module *module;
	const struct wasm_instruction *instruction;
	uint32_t offset;
	uint32_t table;
	uint32_t source;
	uint16_t code;
	uint8_t element;
	uint8_t other;
	uint8_t actual;
	int status;

	module = validator->module;
	instruction = &validator->instruction;
	offset = instruction->offset;
	code = instruction->info->code;

	/* data.drop names a data segment only. */
	if (code == WASM_OP_DATA_DROP) {
		status = validate_check_data(validator, instruction->index);
		if (status != 0)
			return status;

		return 0;
	}

	/* elem.drop and table.init name an element segment. */
	if (code == WASM_OP_ELEM_DROP || code == WASM_OP_TABLE_INIT) {
		if (instruction->index >= module->element_count)
			return wasm_reader_fail(&validator->reader, offset, "unknown element segment %u", (unsigned)instruction->index);

		if (code == WASM_OP_ELEM_DROP)
			return 0;
	}

	/* The table they work on; table.init's is its second number, and table.copy's destination its first. */
	table = instruction->index;
	if (code == WASM_OP_TABLE_INIT)
		table = instruction->second;
	if (table >= module->table_count)
		return wasm_reader_fail(&validator->reader, offset, "unknown table %u", (unsigned)table);

	element = module->tables[table].element;

	/* The source of an init or a copy holds the same type as the destination. */
	if (code == WASM_OP_TABLE_INIT || code == WASM_OP_TABLE_COPY) {
		if (code == WASM_OP_TABLE_INIT) {
			other = module->elements[instruction->index].type;
		} else {
			source = instruction->second;
			if (source >= module->table_count)
				return wasm_reader_fail(&validator->reader, offset, "unknown table %u", (unsigned)source);

			other = module->tables[source].element;
		}

		if (other != element)
			return wasm_reader_fail(&validator->reader, offset, "%s: type mismatch between %s and %s",
						instruction->info->text, validate_type_name(element), validate_type_name(other));
	}

	/* Takes and gives by the instruction. */
	status = 0;
	switch (code) {
	case WASM_OP_TABLE_GET:
		status = validate_pop(validator, WASM_TYPE_I32, 0U, &actual);
		if (status == 0)
			status = validate_push(validator, element);
		break;
	case WASM_OP_TABLE_SET:
		status = validate_pop(validator, element, 1U, &actual);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_I32, 0U, &actual);
		break;
	case WASM_OP_TABLE_INIT:
	case WASM_OP_TABLE_COPY:
		status = validate_pop(validator, WASM_TYPE_I32, 2U, &actual);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_I32, 1U, &actual);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_I32, 0U, &actual);
		break;
	case WASM_OP_TABLE_GROW:
		status = validate_pop(validator, WASM_TYPE_I32, 1U, &actual);
		if (status == 0)
			status = validate_pop(validator, element, 0U, &actual);
		if (status == 0)
			status = validate_push(validator, WASM_TYPE_I32);
		break;
	case WASM_OP_TABLE_SIZE:
		status = validate_push(validator, WASM_TYPE_I32);
		break;
	default:
		status = validate_pop(validator, WASM_TYPE_I32, 2U, &actual);
		if (status == 0)
			status = validate_pop(validator, element, 1U, &actual);
		if (status == 0)
			status = validate_pop(validator, WASM_TYPE_I32, 0U, &actual);
		break;
	}

	if (status != 0)
		return status;

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* An instruction whose types the table gives: the constants, the memory instructions and the numeric ones. */
static int
validate_step_plain(
	struct validator *validator)
{
	const struct wasm_opcode_info *info;
	size_t length;
	size_t index;
	uint8_t actual;
	uint8_t type;
	int status;

	/* Checks what the immediates name. */
	info = validator->instruction.info;
	status = validate_check_memory(validator);
	if (status != 0)
		return status;

	if (info->immediate == WASM_IMMEDIATE_INDEX_MEMORY) {
		status = validate_check_data(validator, validator->instruction.index);
		if (status != 0)
			return status;
	}

	/* Takes the operands, the last first, and gives the results. */
	length = strlen(info->takes);
	for (index = length; index > 0U; index--) {
		type = validate_letter_type(info->takes[index - 1U]);
		status = validate_pop(validator, type, (uint32_t)(index - 1U), &actual);
		if (status != 0)
			return status;
	}

	for (index = 0U; info->gives[index] != '\0'; index++) {
		type = validate_letter_type(info->gives[index]);
		status = validate_push(validator, type);
		if (status != 0)
			return status;
	}

	/* Succeeded: the instruction is valid. */
	return 0;
}

/* Checks that a memory instruction has a memory and an alignment no larger than its width. */
static int
validate_check_memory(
	struct validator *validator)
{
	const struct wasm_opcode_info *info;
	unsigned width;
	int aligned;

	/* Only the memory instructions have one of these immediates. */
	info = validator->instruction.info;
	aligned = 0;
	width = 0U;
	switch (info->immediate) {
	case WASM_IMMEDIATE_MEMORY0:
	case WASM_IMMEDIATE_MEMORY1:
	case WASM_IMMEDIATE_MEMORY2:
	case WASM_IMMEDIATE_MEMORY3:
		aligned = 1;
		width = info->immediate - WASM_IMMEDIATE_MEMORY0;
		break;
	case WASM_IMMEDIATE_MEMORY:
	case WASM_IMMEDIATE_INDEX_MEMORY:
	case WASM_IMMEDIATE_MEMORY_MEMORY:
		break;
	default:
		return 0;
	}

	if (validator->module->has_memory == 0U)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "%s: unknown memory 0", info->text);

	if (aligned != 0 && validator->instruction.index > width)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "%s: alignment must not be larger than natural",
					info->text);

	/* Succeeded: the memory and the alignment are right. */
	return 0;
}

/* Checks that a data segment can be named: the module has a data count, and the segment is within it. */
static int
validate_check_data(
	struct validator *validator,
	uint32_t segment)
{
	/* The data section comes after the code, so only the data count lets the code name a segment. */
	if (validator->module->has_data_count == 0U)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "%s needs a data count section",
					validator->instruction.info->text);

	if (segment >= validator->module->data_count)
		return wasm_reader_fail(&validator->reader, validator->instruction.offset, "unknown data segment %u", (unsigned)segment);

	/* Succeeded: the segment exists. */
	return 0;
}

/*
 * Checks the constant expression at the reader, which gives one value of the
 * expected type; the reader is left after its end.
 */
static int
validate_constant(
	struct validator *validator,
	const uint8_t *expected)
{
	struct validate_types takes;
	struct validate_types gives;
	int status;

	/* The expression is a block that gives its value. */
	takes.types = NULL;
	takes.count = 0U;
	gives.types = expected;
	gives.count = 1U;
	validator->value_count = 0U;
	validator->block_count = 0U;
	validator->instruction.info = NULL;
	status = validate_push_block(validator, VALIDATE_OUTERMOST, takes, gives);
	if (status != 0)
		return status;

	status = validate_run(validator);
	if (status != 0)
		return status;

	/* Succeeded: the expression is valid. */
	return 0;
}

/* Puts the reader over the bytes of an expression or of a segment's items. */
static void
validate_constant_range(
	struct validator *validator,
	struct wasm_span span)
{
	validator->reader.at = span.offset;
	validator->reader.end = span.offset + span.length;
}

/* Marks the functions that ref.func may name: the exported ones and those the globals and element segments name. */
static int
validate_declare(
	const struct wasm_module *module,
	uint8_t *declared,
	struct wasm_error *error)
{
	const struct wasm_elements *element;
	struct wasm_reader reader;
	uint32_t index;
	uint32_t item;
	uint32_t function;
	uint32_t start;
	int status;

	/* The exports name their functions, which the module reader has checked. */
	for (index = 0U; index < module->export_count; index++) {
		if (module->exports[index].kind == WASM_KIND_FUNCTION)
			declared[module->exports[index].index] = 1U;
	}

	/* The element segments name functions, as numbers or in expressions. */
	for (index = 0U; index < module->element_count; index++) {
		element = &module->elements[index];
		if (element->expressions != 0U) {
			status = validate_declare_expressions(module, element->items, declared, error);
			if (status != 0)
				return status;

			continue;
		}

		memset(&reader, 0, sizeof(reader));
		reader.bytes = module->bytes;
		reader.error = error;
		reader.at = element->items.offset;
		reader.end = element->items.offset + element->items.length;
		for (item = 0U; item < element->count; item++) {
			start = reader.at;
			status = wasm_read_u32(&reader, &function, "function index");
			if (status != 0)
				return status;

			if (function >= module->function_count)
				return wasm_reader_fail(&reader, start, "unknown function %u", (unsigned)function);

			declared[function] = 1U;
		}
	}

	/* The first values of the globals name functions. */
	for (index = module->imported_globals; index < module->global_count; index++) {
		status = validate_declare_expressions(module, module->globals[index].start, declared, error);
		if (status != 0)
			return status;
	}

	/* Succeeded: the functions are marked. */
	return 0;
}

/* Marks the functions named by ref.func in the expressions of a range. */
static int
validate_declare_expressions(
	const struct wasm_module *module,
	struct wasm_span span,
	uint8_t *declared,
	struct wasm_error *error)
{
	struct wasm_reader reader;
	struct wasm_instruction instruction;
	int status;

	/* Reads the instructions of the range. */
	memset(&reader, 0, sizeof(reader));
	reader.bytes = module->bytes;
	reader.error = error;
	reader.at = span.offset;
	reader.end = span.offset + span.length;
	while (reader.at < reader.end) {
		status = wasm_instruction_read(&reader, &instruction);
		if (status != 0)
			return status;

		if (instruction.info->code != WASM_OP_REF_FUNC)
			continue;

		if (instruction.index >= module->function_count)
			return wasm_reader_fail(&reader, instruction.offset, "unknown function %u", (unsigned)instruction.index);

		declared[instruction.index] = 1U;
	}

	/* Succeeded: the range is read. */
	return 0;
}

/* Checks the first value of each global the module defines, which may read the globals before it. */
static int
validate_globals(
	struct validator *validator)
{
	const struct wasm_module *module;
	const struct wasm_global *global;
	uint32_t index;
	int status;

	/* Checks each in order. */
	module = validator->module;
	for (index = module->imported_globals; index < module->global_count; index++) {
		global = &module->globals[index];
		validator->globals_below = index;
		validate_constant_range(validator, global->start);
		status = validate_constant(validator, &global->type);
		if (status != 0)
			return status;
	}

	/* Succeeded: the globals are right. */
	return 0;
}

/* Checks each element segment. */
static int
validate_elements(
	struct validator *validator)
{
	const struct wasm_module *module;
	uint32_t index;
	int status;

	/* A segment may read every global. */
	module = validator->module;
	validator->globals_below = module->global_count;
	for (index = 0U; index < module->element_count; index++) {
		status = validate_element(validator, &module->elements[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the segments are right. */
	return 0;
}

/* Checks an element segment: where it goes and what its items are. */
static int
validate_element(
	struct validator *validator,
	const struct wasm_elements *element)
{
	const struct wasm_module *module;
	uint32_t item;
	int status;

	/* An active segment goes into a table of its type, at an i32 place. */
	module = validator->module;
	if (element->mode == WASM_SEGMENT_ACTIVE) {
		if (element->table >= module->table_count)
			return wasm_reader_fail(&validator->reader, element->place.offset, "unknown table %u", (unsigned)element->table);

		if (module->tables[element->table].element != element->type)
			return wasm_reader_fail(&validator->reader, element->place.offset, "element segment type %s does not match table type %s",
						validate_type_name(element->type), validate_type_name(module->tables[element->table].element));

		validate_constant_range(validator, element->place);
		status = validate_constant(validator, &validate_single_types[0]);
		if (status != 0)
			return status;
	}

	/* Items that are function numbers were checked when the functions were marked. */
	if (element->expressions == 0U)
		return 0;

	validate_constant_range(validator, element->items);
	for (item = 0U; item < element->count; item++) {
		status = validate_constant(validator, &element->type);
		if (status != 0)
			return status;
	}

	/* Succeeded: the segment is right. */
	return 0;
}

/* Checks each data segment: an active one goes into the memory, at an i32 place. */
static int
validate_data(
	struct validator *validator)
{
	const struct wasm_module *module;
	const struct wasm_data *data;
	uint32_t index;
	int status;

	/* Checks each active one. */
	module = validator->module;
	validator->globals_below = module->global_count;
	for (index = 0U; index < module->data_count; index++) {
		data = &module->data[index];
		if (data->mode != WASM_SEGMENT_ACTIVE)
			continue;

		if (module->has_memory == 0U)
			return wasm_reader_fail(&validator->reader, data->place.offset, "unknown memory 0");

		validate_constant_range(validator, data->place);
		status = validate_constant(validator, &validate_single_types[0]);
		if (status != 0)
			return status;
	}

	/* Succeeded: the segments are right. */
	return 0;
}
