/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Code units: the table of opcodes, making a checked code unit from the
 * words a compiler wrote, and writing one out as text for the tests.
 *
 * The check is what lets the interpreter trust its code: every opcode is
 * known, every instruction ends inside the code, every register and
 * constant number is in range, every jump and handler lands on the start
 * of an instruction, and the last instruction does not run off the end.
 */

#define VM_SLOT_API 1

#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/raw.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void code_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void code_finalize(struct vm_heap *heap, struct vm_cell *cell);
static int code_check(const struct vm_code *code, uint32_t *bad_offset, int *raw);
static int code_check_operands(const struct vm_code *code, uint32_t offset, const uint8_t *starts);
static int code_create(struct vm_heap *heap, struct vm_code *model, int take, struct vm_code **code, uint32_t *bad_offset);
static void *code_array(void **array, size_t size, int take);
static int code_is_start(const uint8_t *starts, uint32_t word_count, uint32_t offset);
static int code_falls_off(const struct vm_code *code, uint32_t last);
static int code_is_unit(vm_value value);
static size_t code_own_bytes(const struct vm_code *code);
static void code_make_caches(struct vm_code *code);
static size_t code_cache_bytes(uint32_t count, uint32_t size);
static uint32_t *code_cache_places(const struct vm_code *code);
static uint32_t code_cache_sites(const struct vm_code *code, uint32_t *offsets);
static uint32_t code_cache_choose(const uint32_t *offsets, uint32_t count, uint8_t *taken, uint32_t size, uint32_t limit, uint32_t *multiplier);
static uint32_t code_cache_shared(const uint32_t *offsets, uint32_t count, uint32_t multiplier, uint32_t mask, uint8_t *taken, uint32_t stop);
static uint32_t code_cache_index(uint32_t offset, uint32_t multiplier, uint32_t mask);
/* The least size of an array that a unit takes over rather than copies: a shorter one costs less to copy than to give back the room it was grown for. */
#define CODE_TAKE_BYTES	65536U

/* The flags a call reads before a stub is filled: the fill must not change them. */
#define CODE_FILL_FLAGS	(VM_CODE_STRICT | VM_CODE_CONSTRUCTOR | VM_CODE_CLASS | VM_CODE_DERIVED | VM_CODE_GENERATOR | VM_CODE_ASYNC | VM_CODE_BROWSER)

/* How many multipliers a table of inline caches of one size is tried with. */
#define CODE_CACHE_TRIES	24U

/* The most entries a table of inline caches grows to for each instruction that looks in it. */
#define CODE_CACHE_SITE_ENTRIES	8U

/* The most entries any table of inline caches has: the hash keeps 24 bits of the product. */
#define CODE_CACHE_ENTRIES_MAX	(1U << 24)

static int dump_collect(const struct vm_code *code, const struct vm_code ***list, uint32_t *count, uint32_t *capacity);
static int dump_unit(const struct vm_code *code, uint32_t number, const struct vm_code **list, uint32_t count, struct wb_buffer *out);
static int dump_text(const struct vm_string *string, struct wb_buffer *out);
static int dump_raw(const struct vm_code *code, struct wb_buffer *out);
static int dump_raw_words(const struct vm_code *code, uint32_t offset, uint32_t length, struct wb_buffer *out);
static int code_fill_allowed(const struct vm_code *stub, const struct vm_code *model);
static int dump_find(const struct vm_code **list, uint32_t count, const struct vm_code *code, uint32_t *number);

/*
 * The multipliers tried first for a table of inline caches: the golden ratio,
 * which spreads any offsets, then 256 over 3, 4, 5 and 6 rounded up, which
 * keep the offsets' order.  An instruction with a cache is at least three
 * words, so the first of these gives each its own entry whenever the table
 * has more entries than a third of the unit's words.
 */
static const uint32_t code_cache_multipliers[] = { 0x9E3779B1U, 86U, 64U, 52U, 43U };

/* The cell type of code units: they hold their constants and their name. */
const struct vm_cell_type vm_code_type = {
	"code", code_trace, code_finalize, VM_CELL_LAZY_SWEEP | VM_CELL_PRETENURE
};

/* The opcodes: their names and operands, in the order of enum vm_opcode. */
const struct vm_opcode_info vm_opcodes[VM_OPCODE_COUNT] = {
	{ "nop", 0, { 0 } },
	{ "mov", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "load_const", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "load_int", 2, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "jump", 1, { VM_OPERAND_JUMP } },
	{ "jump_if_true", 2, { VM_OPERAND_REGISTER, VM_OPERAND_JUMP } },
	{ "jump_if_false", 2, { VM_OPERAND_REGISTER, VM_OPERAND_JUMP } },
	{ "call", 5, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_COUNT } },
	{ "return", 1, { VM_OPERAND_REGISTER } },
	{ "throw", 1, { VM_OPERAND_REGISTER } },
	{ "loop_hint", 0, { 0 } },
	{ "add", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "sub", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "mul", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "less", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "strict_eq", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "new_object", 1, { VM_OPERAND_REGISTER } },
	{ "new_array", 1, { VM_OPERAND_REGISTER } },
	{ "get_prop", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "put_prop", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "get_elem", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "put_elem", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "get_global", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "put_global", 2, { VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "div", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "mod", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "exp", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "bit_and", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "bit_or", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "bit_xor", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "shl", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "sar", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "shr", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "less_eq", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "greater", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "greater_eq", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "loose_eq", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "instanceof", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "in", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "neg", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "to_number", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "bit_not", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "not", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "typeof", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "inc", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "dec", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "get_global_typeof", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "define_global_var", 1, { VM_OPERAND_CONSTANT } },
	{ "define_global_function", 2, { VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "delete_prop", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "delete_elem", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "delete_global", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "define_prop", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "to_numeric", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "define_elem", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "define_getter", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "define_setter", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "set_proto", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "array_push", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "array_hole", 1, { VM_OPERAND_REGISTER } },
	{ "new_env", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "get_env", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE, VM_OPERAND_IMMEDIATE } },
	{ "get_import", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "put_env", 4, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE, VM_OPERAND_IMMEDIATE, VM_OPERAND_REGISTER } },
	{ "load_closure_env", 1, { VM_OPERAND_REGISTER } },
	{ "load_this", 1, { VM_OPERAND_REGISTER } },
	{ "load_callee", 1, { VM_OPERAND_REGISTER } },
	{ "new_closure", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "construct", 5, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_COUNT } },
	{ "for_in_start", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "for_in_next", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_JUMP } },
	{ "to_property_key", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "new_regexp", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_CONSTANT } },
	{ "to_string", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "load_empty", 1, { VM_OPERAND_REGISTER } },
	{ "check_init", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "throw_error", 2, { VM_OPERAND_IMMEDIATE, VM_OPERAND_CONSTANT } },
	{ "define_global_lexical", 2, { VM_OPERAND_CONSTANT, VM_OPERAND_IMMEDIATE } },
	{ "init_global_lexical", 2, { VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "iter_start", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "iter_next", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "iter_rest", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "array_spread", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "copy_data", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "object_rest", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "call_array", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "construct_array", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "check_coercible", 1, { VM_OPERAND_REGISTER } },
	{ "args_rest", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "map_arguments", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "load_new_target", 1, { VM_OPERAND_REGISTER } },
	{ "class_setup", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "define_method", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "load_home", 1, { VM_OPERAND_REGISTER } },
	{ "get_super", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "load_super_base", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "put_super", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "set_home", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "super_construct", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_COUNT } },
	{ "super_construct_array", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "super_call", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "check_unbound", 1, { VM_OPERAND_REGISTER } },
	{ "bind_this", 1, { VM_OPERAND_REGISTER } },
	{ "new_private_name", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "private_get", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "private_set", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "private_define", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "private_copy", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "private_in", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "for_of_next", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_JUMP } },
	{ "iter_close", 2, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "suspend", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "delegate_start", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "delegate_step", 5, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "suspend_result", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "async_iter_start", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "check_object", 1, { VM_OPERAND_REGISTER } },
	{ "set_function_name", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "await", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "async_delegate_start", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "async_delegate_call", 5, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "iter_result", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "find_scope", 2, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "to_object", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "has_binding", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "eval_vars", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE, VM_OPERAND_IMMEDIATE } },
	{ "is_eval", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "direct_eval", 5, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "load_script_base", 1, { VM_OPERAND_REGISTER } },
	{ "load_import_loader", 1, { VM_OPERAND_REGISTER } },
	{ "iter_skip", 1, { VM_OPERAND_REGISTER } },
	{ "put_prop_strict", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "put_elem_strict", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "put_global_strict", 2, { VM_OPERAND_CONSTANT, VM_OPERAND_REGISTER } },
	{ "delete_prop_strict", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT } },
	{ "delete_elem_strict", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "put_super_strict", 4, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "i32.const", 2, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE } },
	{ "i32.add", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "i32.sub", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "i32.mul", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "i32.lt_s", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "i32.eqz", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "br_if", 2, { VM_OPERAND_REGISTER, VM_OPERAND_JUMP } },
	{ "i64.const", 3, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE, VM_OPERAND_IMMEDIATE } },
	{ "i64.add", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "f64.const", 3, { VM_OPERAND_REGISTER, VM_OPERAND_IMMEDIATE, VM_OPERAND_IMMEDIATE } },
	{ "f64.add", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "f64.mul", 3, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "box_i32", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "box_f64", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "is_nullish", 2, { VM_OPERAND_REGISTER, VM_OPERAND_REGISTER } },
	{ "template_object", 3, { VM_OPERAND_REGISTER, VM_OPERAND_CONSTANT, VM_OPERAND_IMMEDIATE } }
};

/*
 * Makes a checked code unit from a model (its words, constants, handlers,
 * counts and name, which are copied).  Returns EINVAL with the word offset
 * of the first fault in *bad_offset when the code does not pass the check.
 */
int
vm_code_create(
	struct vm_heap *heap,
	const struct vm_code *model,
	struct vm_code **code,
	uint32_t *bad_offset)
{
	struct vm_code copied;
	int error;

	/* Every array is copied, so the model stays as it is. */
	copied = *model;
	error = code_create(heap, &copied, 0, code, bad_offset);
	return error;
}

/*
 * Makes a checked code unit from a model as vm_code_create does, whose
 * arrays of words and of positions were allocated by malloc and are the
 * caller's: a long one becomes the unit's own instead of being copied.  The
 * pointer of an array that changed hands becomes NULL in the model, also
 * when the unit then fails to be made (the unit's finalizer frees it then);
 * an array whose pointer stays is still the caller's to free.
 */
int
vm_code_create_taking(
	struct vm_heap *heap,
	struct vm_code *model,
	struct vm_code **code,
	uint32_t *bad_offset)
{
	int error;

	/* The long arrays go to the unit. */
	error = code_create(heap, model, 1, code, bad_offset);
	return error;
}

/*
 * Makes a checked code unit from a model, taking its long arrays when take
 * is set (vm_code_create_taking says who owns them then).
 */
static int
code_create(
	struct vm_heap *heap,
	struct vm_code *model,
	int take,
	struct vm_code **code,
	uint32_t *bad_offset)
{
	struct vm_code *made;
	void *array;
	int error;
	int raw;

	/* The model must pass the check before anything is made. */
	*code = NULL;
	*bad_offset = 0;
	error = code_check(model, bad_offset, &raw);
	if (error != 0)
		return error;

	/* The cell, with the model's counts and name. */
	made = vm_heap_alloc(heap, &vm_code_type, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	vm_jit_code_init(heap, made);
	made->word_count = model->word_count;
	made->register_count = model->register_count;
	made->parameter_count = model->parameter_count;
	made->constant_count = model->constant_count;
	made->handler_count = model->handler_count;
	made->flags = model->flags;
	if (raw)
		made->flags |= VM_CODE_RAW;
	made->arguments_register = model->arguments_register;
	made->length = model->length;
	made->name = model->name;
	made->inferred_name = model->inferred_name;
	made->source = model->source;
	made->source_start = model->source_start;
	made->source_end = model->source_end;
	made->raw_numbers = model->raw_numbers;
	made->raw_type = model->raw_type;
	made->raw_shape = model->raw_shape;

	/* The words. */
	array = model->words;
	made->words = code_array(&array, (size_t)model->word_count * sizeof(uint32_t), take);
	model->words = array;
	if (made->words == NULL)
		return ENOMEM;

	/* A copy of the constants. */
	made->constants = malloc((size_t)model->constant_count * sizeof(vm_value) + 1U);
	if (made->constants == NULL)
		return ENOMEM;
	if (model->constant_count != 0)
		memcpy(made->constants, model->constants, (size_t)model->constant_count * sizeof(vm_value));

	/* A copy of the handlers. */
	made->handlers = malloc((size_t)model->handler_count * sizeof(struct vm_handler) + 1U);
	if (made->handlers == NULL)
		return ENOMEM;
	if (model->handler_count != 0)
		memcpy(made->handlers, model->handlers, (size_t)model->handler_count * sizeof(struct vm_handler));

	/* The source positions (a unit made by hand has none). */
	made->position_count = model->position_count;
	array = model->positions;
	made->positions = code_array(&array, (size_t)model->position_count * sizeof(struct vm_position), take);
	model->positions = array;
	if (made->positions == NULL)
		return ENOMEM;

	/* The heap counts what the unit has outside it (a unit that failed above is freed without having been counted). */
	vm_code_tell(heap, made);

	/* Succeeded: the code unit. */
	*code = made;
	return 0;
}

/*
 * Gives a unit its own array of size bytes: a copy of *array, or, when it
 * may be taken and is long, *array itself (without the room it was grown
 * for), which becomes NULL.  Returns NULL, with *array as it was, when out
 * of memory.
 */
static void *
code_array(
	void **array,
	size_t size,
	int take)
{
	void *made;

	/* A long one changes hands; when its spare room cannot be given back, it keeps it. */
	if (take && size >= CODE_TAKE_BYTES) {
		made = realloc(*array, size);
		if (made == NULL)
			made = *array;
		*array = NULL;
		return made;
	}

	/* A copy. */
	made = malloc(size + 1U);
	if (made == NULL)
		return NULL;
	if (size != 0)
		memcpy(made, *array, size);
	return made;
}

/*
 * Makes a stub: a code unit for a function that was parsed and not
 * compiled.  The model gives what is known of the function before its
 * first call (parameter_count, length, name, the source and its range, the
 * source's line and column and the parser's state, and the flags that
 * decide what a call to it does) and, as its first constant, the record of
 * the scopes around it (with no constant, none).  The stub has no words,
 * handlers or positions and one constant; vm_code_fill compiles it in.
 * A stub needs its source, which is what the first call reads again, but for
 * one of WebAssembly's (VM_CODE_WASM): the embedder compiles that one from
 * what it keeps itself, and only raw_type and lazy_state of the model are
 * read besides the flags.
 */
int
vm_code_create_stub(
	struct vm_heap *heap,
	const struct vm_code *model,
	struct vm_code **code)
{
	struct vm_code *made;
	vm_value *constants;

	/* The stub reads its function from the source, unless it is WebAssembly's. */
	*code = NULL;
	if (model->source == NULL && (model->flags & VM_CODE_WASM) == 0U)
		return EINVAL;

	/* The one constant first, so that a failure makes no cell. */
	constants = malloc(sizeof(vm_value));
	if (constants == NULL)
		return ENOMEM;
	constants[0] = VM_VALUE_EMPTY;
	if (model->constant_count != 0 && model->constants != NULL)
		constants[0] = model->constants[0];

	/* The cell, with the model's known parts. */
	made = vm_heap_alloc(heap, &vm_code_type, sizeof(*made));
	if (made == NULL) {
		free(constants);
		return ENOMEM;
	}
	vm_jit_code_init(heap, made);
	made->parameter_count = model->parameter_count;
	made->flags = (model->flags & ~VM_CODE_SHARED) | VM_CODE_LAZY;
	made->length = model->length;
	made->name = model->name;
	made->inferred_name = model->inferred_name;
	made->source = model->source;
	made->source_start = model->source_start;
	made->source_end = model->source_end;
	made->source_line = model->source_line;
	made->source_column = model->source_column;
	made->lazy_state = model->lazy_state;

	/* A stub of WebAssembly's has a type, and a shape that no call matches. */
	if ((model->flags & VM_CODE_WASM) != 0U) {
		made->raw_type = model->raw_type;
		made->raw_shape = VM_RAW_SHAPE_NONE;
	}

	/* The constant, which the collector may now see. */
	made->constants = constants;
	made->constant_count = 1;
	vm_code_tell(heap, made);

	/* Succeeded: the stub. */
	*code = made;
	return 0;
}

/*
 * Compiles a stub in: replaces its words, constants, handlers and
 * positions by the checked copies of a model's, and its flags by the
 * model's.  All or nothing: when the model fails the check (EINVAL, with
 * the fault's offset) or a copy cannot be made (ENOMEM), the stub is as it
 * was, a valid stub that a later call tries again.  The flags a call reads
 * before the fill (strict, constructor, class, derived, generator, async,
 * browser) must be the model's, else EINVAL.  No cell is made, so
 * the collector does not run in between.  The stub's name, source and its
 * range stay.  A unit of WebAssembly's is refused (vm_raw_function_fill
 * fills those).
 */
int
vm_code_fill(
	struct vm_heap *heap,
	struct vm_code *stub,
	const struct vm_code *model,
	uint32_t *bad_offset)
{
	int error;
	int raw;
	int allowed;

	/* Only a stub that was not filled, with the flags its callers read, is filled. */
	*bad_offset = 0;
	allowed = code_fill_allowed(stub, model);
	if (!allowed)
		return EINVAL;

	/* The model must pass the check before anything is copied. */
	error = code_check(model, bad_offset, &raw);
	if (error != 0)
		return error;

	/* The model's copies take the stub's place. */
	error = vm_code_fill_checked(heap, stub, model);
	if (error != 0)
		return error;

	/* A unit with instructions of raw numbers is marked so. */
	if (raw)
		stub->flags |= VM_CODE_RAW;

	/* Succeeded: the stub is a code unit. */
	return 0;
}

/*
 * Replaces a stub's words, constants, handlers and positions by copies of a
 * model's, and its counts and flags by the model's, without checking the
 * model: whoever calls this checked it (vm_code_fill, vm_raw_function_fill).
 * All or nothing: EINVAL for a stub that was filled or whose flags are not the
 * model's, ENOMEM when a copy cannot be made, the stub as it was in both.  It
 * makes no cell, so the collector does not run.
 */
int
vm_code_fill_checked(
	struct vm_heap *heap,
	struct vm_code *stub,
	const struct vm_code *model)
{
	uint32_t *words;
	vm_value *constants;
	struct vm_handler *handlers;
	struct vm_position *positions;
	int allowed;

	/* Only a stub that was not filled, with the flags its callers read, is filled. */
	allowed = code_fill_allowed(stub, model);
	if (!allowed)
		return EINVAL;

	/* A stub has run nothing: it has no caches yet. */
	assert(stub->caches == NULL && stub->cache_state == 0 && stub->literals == NULL && stub->jit == NULL);

	/* The copies, all of them before the stub is touched. */
	constants = NULL;
	handlers = NULL;
	positions = NULL;
	words = malloc((size_t)model->word_count * sizeof(uint32_t) + 1U);
	if (words != NULL)
		constants = malloc((size_t)model->constant_count * sizeof(vm_value) + 1U);
	if (constants != NULL)
		handlers = malloc((size_t)model->handler_count * sizeof(struct vm_handler) + 1U);
	if (handlers != NULL)
		positions = malloc((size_t)model->position_count * sizeof(struct vm_position) + 1U);
	if (positions == NULL) {
		free(handlers);
		free(constants);
		free(words);
		return ENOMEM;
	}
	memcpy(words, model->words, (size_t)model->word_count * sizeof(uint32_t));
	if (model->constant_count != 0)
		memcpy(constants, model->constants, (size_t)model->constant_count * sizeof(vm_value));
	if (model->handler_count != 0)
		memcpy(handlers, model->handlers, (size_t)model->handler_count * sizeof(struct vm_handler));
	if (model->position_count != 0)
		memcpy(positions, model->positions, (size_t)model->position_count * sizeof(struct vm_position));

	/* The old constant goes, and the copies are the stub's: nothing here fails. */
	free(stub->constants);
	stub->words = words;
	stub->word_count = model->word_count;
	stub->constants = constants;
	stub->constant_count = model->constant_count;
	stub->handlers = handlers;
	stub->handler_count = model->handler_count;
	stub->positions = positions;
	stub->position_count = model->position_count;
	stub->register_count = model->register_count;
	stub->parameter_count = model->parameter_count;
	stub->arguments_register = model->arguments_register;
	stub->raw_numbers = model->raw_numbers;
	stub->raw_type = model->raw_type;
	stub->raw_shape = model->raw_shape;
	stub->flags = model->flags & ~(VM_CODE_LAZY | VM_CODE_SHARED);
	if ((model->flags & VM_CODE_WASM) != 0U)
		stub->flags |= VM_CODE_RAW;
	vm_heap_barrier_owner(heap, &stub->cell);
	vm_code_tell(heap, stub);

	/* Succeeded: the stub is a code unit. */
	return 0;
}

/*
 * Finds the source position of the instruction at a word offset.
 *
 * Returns 1 with the line and the column of the expression or statement
 * the instruction was compiled from, or 0 when the unit has no position
 * for it.
 */
int
vm_code_position(
	const struct vm_code *code,
	uint32_t offset,
	uint32_t *line,
	uint32_t *column)
{
	const struct vm_position *found;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* Searches the positions, which are in the order of their offsets, for the last one at or before the offset. */
	found = NULL;
	low = 0;
	high = code->position_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code->positions[middle].offset <= offset) {
			found = &code->positions[middle];
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* An instruction before the first position has none. */
	if (found == NULL)
		return 0;

	/* Succeeded: the position that covers the instruction. */
	*line = found->line;
	*column = found->column;
	return 1;
}

/*
 * Finds the inline cache entry of the instruction at a word offset, making
 * the table the first time; NULL when the unit has none.  This is the only
 * place that says where an instruction's entry is.  Each instruction has an
 * entry of its own unless no table within the bound gave one; an entry that
 * two share is told apart by its tag.
 */
struct vm_inline_cache *
vm_code_cache(
	struct vm_code *code,
	uint32_t offset)
{
	const uint32_t *places;

	/* The table made the first time a property instruction runs. */
	if (code->cache_state == 0)
		code_make_caches(code);
	if (code->caches == NULL)
		return NULL;

	/* The entry whose place the offset hashes to. */
	places = code_cache_places(code);
	return &code->caches[places[code_cache_index(offset, code->cache_multiplier, code->cache_mask)]];
}

/*
 * Tells the heap what a code unit's own arrays take outside it, when that
 * changed.  Whoever makes a unit calls this, and each marking of every cell
 * does for the units it reached: the inline caches and the literals are made
 * by code that runs, which does not tell of them.  It does not collect.
 */
void
vm_code_tell(
	struct vm_heap *heap,
	struct vm_code *code)
{
	size_t now;

	/* What the counts say. */
	now = code_own_bytes(code);
	vm_heap_tell_own(heap, WB_STAT_JS_CODE_BYTES, &code->told, now);
}

/*
 * Tells the heap the bytes that a cell of the engine's own (a code unit, a
 * shape) keeps outside it: the change from *told, which becomes now.  They are
 * the scripts' memory in the process's counters too, and counted under stat by
 * themselves.  It does not collect, and a finalizer may call it.
 */
void
vm_heap_tell_own(
	struct vm_heap *heap,
	enum wb_stat stat,
	size_t *told,
	size_t now)
{
	ptrdiff_t change;

	/* Nothing changed. */
	if (now == *told)
		return;

	/* The change, up or down. */
	change = (ptrdiff_t)now - (ptrdiff_t)*told;
	*told = now;
	wb_stats_add(stat, (int64_t)change);
	wb_stats_memory_add(WB_MEMORY_JS, (int64_t)change);
	vm_heap_external(heap, change);
}

/* Reports the bytes of the arrays a unit has of its own, by their counts (the allocator's rounding is not in it). */
static size_t
code_own_bytes(
	const struct vm_code *code)
{
	size_t bytes;

	/* The words, the handlers and the positions, unless a template of the process owns them. */
	bytes = 0;
	if ((code->flags & VM_CODE_SHARED) == 0U) {
		bytes += (size_t)code->word_count * sizeof(*code->words);
		bytes += (size_t)code->handler_count * sizeof(*code->handlers);
		bytes += (size_t)code->position_count * sizeof(*code->positions);
	}

	/* The constants, and the two tables made when they are first needed. */
	bytes += (size_t)code->constant_count * sizeof(*code->constants);
	if (code->caches != NULL)
		bytes += code_cache_bytes(code->cache_count, code->cache_mask + 1U);
	if (code->literals != NULL)
		bytes += ((size_t)code->constant_count + 1U) * sizeof(*code->literals);

	/* All of them. */
	return bytes;
}

/*
 * Writes a code unit as text, one instruction a line, for the tests and
 * for debugging.
 */
int
vm_code_dump(
	const struct vm_code *code,
	struct wb_buffer *out)
{
	const struct vm_opcode_info *info;
	uint32_t offset;
	uint32_t operand;
	int error;

	/* The unit's counts. */
	error = wb_buffer_printf(out, "code registers=%u parameters=%u constants=%u handlers=%u flags=%u\n",
	    code->register_count, code->parameter_count, code->constant_count, code->handler_count, code->flags);

	/* A unit of WebAssembly's has operations of its own. */
	offset = 0;
	if (error == 0 && (code->flags & VM_CODE_WASM) != 0U) {
		error = dump_raw(code, out);
		offset = code->word_count;
	}

	/* Each instruction: its offset, name and operands. */
	while (error == 0 && offset < code->word_count) {
		info = &vm_opcodes[code->words[offset]];
		error = wb_buffer_printf(out, "%5u %s", offset, info->name);

		/* The operands, each marked by its kind. */
		for (operand = 0; error == 0 && operand < info->operand_count; operand++) {
			if (info->kinds[operand] == VM_OPERAND_REGISTER)
				error = wb_buffer_printf(out, " r%u", code->words[offset + 1U + operand]);
			else if (info->kinds[operand] == VM_OPERAND_CONSTANT)
				error = wb_buffer_printf(out, " c%u", code->words[offset + 1U + operand]);
			else if (info->kinds[operand] == VM_OPERAND_JUMP)
				error = wb_buffer_printf(out, " @%d", (int)(offset + code->words[offset + 1U + operand]));
			else
				error = wb_buffer_printf(out, " %d", (int)code->words[offset + 1U + operand]);
		}

		/* The line's end, and the next instruction. */
		if (error == 0)
			error = wb_buffer_append_string(out, "\n");
		offset += 1U + info->operand_count;
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the code is written. */
	return 0;
}

/*
 * Writes a code unit and the units inside it (depth first, each once) as
 * text, for the tests that compare what a compile made with what a lazy
 * compile made: each unit's name, counts and flags, its source range, its
 * instructions, its constants (a code unit by its number in this
 * listing, never by address), its handlers and its source positions.
 */
int
vm_code_dump_full(
	const struct vm_code *code,
	struct wb_buffer *out)
{
	const struct vm_code **list;
	uint32_t count;
	uint32_t capacity;
	uint32_t index;
	int error;

	/* The units in the order they are written. */
	list = NULL;
	count = 0;
	capacity = 0;
	error = dump_collect(code, &list, &count, &capacity);

	/* Each one. */
	for (index = 0; error == 0 && index < count; index++)
		error = dump_unit(list[index], index, list, count, out);
	free(list);
	if (error != 0)
		return error;

	/* Succeeded: the units are written. */
	return 0;
}

/*
 * Writes the instructions of a unit of WebAssembly's, one a line: each
 * one's offset, its operation's name and its words.
 */
static int
dump_raw(
	const struct vm_code *code,
	struct wb_buffer *out)
{
	uint32_t offset;
	uint32_t length;
	uint32_t operation;
	int error;

	/* Each instruction, whose length the operation or, for BR_TABLE, its second word says. */
	offset = 0;
	error = 0;
	while (error == 0 && offset < code->word_count) {
		operation = code->words[offset] & 0xFFFFU;
		length = vm_raw_ops[operation].words;
		if (operation == VM_RAW_BR_TABLE)
			length = code->words[offset + 1U] + 3U;
		error = wb_buffer_printf(out, "%5u %s", offset, vm_raw_ops[operation].name);
		if (error == 0)
			error = dump_raw_words(code, offset, length, out);
		if (error == 0)
			error = wb_buffer_append_string(out, "\n");
		offset += length;
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the instructions are written. */
	return 0;
}

/* Writes the register of the first word and then the further words of an instruction: a register pair apart, a target by its offset. */
static int
dump_raw_words(
	const struct vm_code *code,
	uint32_t offset,
	uint32_t length,
	struct wb_buffer *out)
{
	const char *token;
	uint32_t index;
	uint32_t word;
	int error;

	/* The first word's register. */
	error = wb_buffer_printf(out, " a=%u", code->words[offset] >> 16);

	/* Each further word, by the operands of its operation (those with a check of their own print as numbers). */
	token = vm_raw_ops[code->words[offset] & 0xFFFFU].operands;
	for (index = 1; error == 0 && index < length; index++) {
		word = code->words[offset + index];
		while (*token != '\0' && *token != ' ')
			token++;
		if (*token == ' ')
			token++;
		if (*token == 'J')
			error = wb_buffer_printf(out, " @%u", offset + word);
		else if (*token == 'r' || *token == 'd' || *token == 's' || *token == 'e' || *token == 'x' || *token == 'y' || *token == '-')
			error = wb_buffer_printf(out, " r%u r%u", word & 0xFFFFU, word >> 16);
		else
			error = wb_buffer_printf(out, " %u", word);
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the words are written. */
	return 0;
}

/* Adds a unit to the list, then the units its constants name. */
static int
dump_collect(
	const struct vm_code *code,
	const struct vm_code ***list,
	uint32_t *count,
	uint32_t *capacity)
{
	const struct vm_code **grown;
	const struct vm_cell *cell;
	uint32_t number;
	uint32_t index;
	int is_cell;
	int listed;
	int error;

	/* A unit listed already is not listed again. */
	listed = dump_find(*list, *count, code, &number);
	if (listed)
		return 0;

	/* Room for it. */
	if (*count == *capacity) {
		*capacity = *capacity == 0 ? 16U : *capacity * 2U;
		grown = realloc(*list, (size_t)*capacity * sizeof(**list));
		if (grown == NULL)
			return ENOMEM;
		*list = grown;
	}
	(*list)[*count] = code;
	(*count)++;

	/* The units in its constants, in the order of the constants. */
	for (index = 0; index < code->constant_count; index++) {
		is_cell = vm_value_is_cell(code->constants[index]);
		if (!is_cell)
			continue;
		cell = vm_value_as_cell(code->constants[index]);
		if (cell->type != &vm_code_type)
			continue;
		error = dump_collect((const struct vm_code *)cell, list, count, capacity);
		if (error != 0)
			return error;
	}

	/* Succeeded: the unit and those inside it are listed. */
	return 0;
}

/* Finds a unit's number in the list. */
static int
dump_find(
	const struct vm_code **list,
	uint32_t count,
	const struct vm_code *code,
	uint32_t *number)
{
	uint32_t index;

	/* The list is short for a test's code, and long only for the corpus's. */
	for (index = 0; index < count; index++) {
		if (list[index] == code) {
			*number = index;
			return 1;
		}
	}

	/* Not listed. */
	return 0;
}

/* Writes one unit of the list. */
static int
dump_unit(
	const struct vm_code *code,
	uint32_t number,
	const struct vm_code **list,
	uint32_t count,
	struct wb_buffer *out)
{
	const struct vm_cell *cell;
	vm_value value;
	uint32_t index;
	uint32_t found;
	double real;
	int is_cell;
	int is_number;
	int is_int;
	int error;

	/* The heading, the name and the counts. */
	error = wb_buffer_printf(out, "\n== unit %u\nname \"", number);
	if (error == 0 && code->name != NULL)
		error = dump_text(code->name, out);
	if (error == 0)
		error = wb_buffer_printf(out, "\" length=%u parameters=%u registers=%u arguments_register=%u flags=0x%x\n",
		    code->length, code->parameter_count, code->register_count, code->arguments_register, code->flags);

	/* The source's range. */
	if (error == 0 && code->source != NULL)
		error = wb_buffer_printf(out, "source %u-%u\n", code->source_start, code->source_end);
	else if (error == 0)
		error = wb_buffer_append_string(out, "source none\n");

	/* The instructions. */
	if (error == 0)
		error = vm_code_dump(code, out);

	/* The constants. */
	for (index = 0; error == 0 && index < code->constant_count; index++) {
		value = code->constants[index];
		is_cell = vm_value_is_cell(value);
		is_number = vm_value_is_number(value);
		is_int = vm_value_is_int32(value);
		cell = NULL;
		if (is_cell)
			cell = vm_value_as_cell(value);
		real = 0;
		if (is_int)
			real = (double)vm_value_as_int32(value);
		else if (is_number)
			real = vm_value_as_double(value);
		if ((code->flags & VM_CODE_LAZY) != 0U && index == 0)
			error = wb_buffer_printf(out, "c%u record\n", index);
		else if (is_number)
			error = wb_buffer_printf(out, "c%u number %.17g\n", index, real);
		else if (is_cell && cell->type == &vm_string_type) {
			error = wb_buffer_printf(out, "c%u string \"", index);
			if (error == 0)
				error = dump_text((const struct vm_string *)cell, out);
			if (error == 0)
				error = wb_buffer_append_string(out, "\"\n");
		} else if (is_cell && cell->type == &vm_code_type) {
			found = 0;
			(void)dump_find(list, count, (const struct vm_code *)cell, &found);
			error = wb_buffer_printf(out, "c%u code %u\n", index, found);
		} else if (is_cell)
			error = wb_buffer_printf(out, "c%u other %s\n", index, cell->type->name);
		else
			error = wb_buffer_printf(out, "c%u other 0x%llx\n", index, (unsigned long long)value);
	}

	/* The handlers and the positions. */
	for (index = 0; error == 0 && index < code->handler_count; index++)
		error = wb_buffer_printf(out, "h%u %u %u %u %u\n", index, code->handlers[index].start, code->handlers[index].end,
		    code->handlers[index].handler, code->handlers[index].exception_register);
	for (index = 0; error == 0 && index < code->position_count; index++)
		error = wb_buffer_printf(out, "p%u %u %u %u\n", index, code->positions[index].offset,
		    code->positions[index].line, code->positions[index].column);

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the unit is written. */
	return 0;
}

/* Writes a string as UTF-8, with quotes, backslashes and line breaks escaped. */
static int
dump_text(
	const struct vm_string *string,
	struct wb_buffer *out)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each unit: the escapes, the rest as UTF-8. */
	error = 0;
	for (index = 0; error == 0 && index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit == '"' || unit == '\\')
			error = wb_buffer_printf(out, "\\%c", (char)unit);
		else if (unit == '\n')
			error = wb_buffer_append_string(out, "\\n");
		else if (unit < 0x20U)
			error = wb_buffer_printf(out, "\\x%02x", (unsigned)unit);
		else
			error = wb_units_to_utf8(&unit, 1, out);
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the text is written. */
	return 0;
}

#if VM_HEAP_NEW
/*
 * Has a unit's inline caches forget the shapes that a marking did not reach
 * and that are about to be freed: another shape may be made at the address of
 * one, and an entry that still had it would take the objects of that for its
 * own.
 */
void
vm_code_forget_shapes(
	const struct heap_space *space,
	struct vm_code *code)
{
	struct vm_inline_cache *entry;
	struct vm_shape *shape;
	uint32_t index;
	uint32_t level;
	int marked;

	/* A unit that has not run has no caches. */
	if (code->caches == NULL)
		return;

	/* Every place of every entry, those included that what the entry is now for does not read. */
	for (index = 0; index < code->cache_count; index++) {
		entry = &code->caches[index];
		for (level = 0; level <= VM_INLINE_CACHE_DEPTH_MAX; level++) {
			shape = entry->shapes[level];
			if (shape == NULL)
				continue;
			marked = heap_is_marked(space, (const struct vm_cell *)(const void *)shape);
			if (marked)
				continue;

			/* Without its first shape the entry answers no object; what it counted stays. */
			entry->shapes[level] = NULL;
			entry->shapes[0] = NULL;
		}
	}
}
#endif

/* Marks a code unit's constants, name and source. */
static void
code_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_code *code;

	/* The constants. */
	code = (struct vm_code *)cell;
	if (code->constants != NULL)
		vm_visit_values(visitor, code->constants, code->constant_count);

	/* The compiled patterns of the regular expression literals, and the tagged templates' strings. */
	if (code->literals != NULL)
		vm_visit_values(visitor, code->literals, code->constant_count);

	/* The names, and the source (which a compilation that reads its units pins). */
	VM_HEAP_VISIT_FIELD(visitor->heap, code->name);
	VM_HEAP_VISIT_FIELD(visitor->heap, code->inferred_name);
	VM_HEAP_VISIT_FIELD(visitor->heap, code->source);
}

/* Frees a dead code unit's copies. */
static void
code_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_code *code;

	/* The heap counts the unit's arrays no more. */
	code = (struct vm_code *)cell;
	vm_heap_tell_own(heap, WB_STAT_JS_CODE_BYTES, &code->told, 0U);

	/* The words, the handlers and the positions, unless a template of the process owns them. */
	if ((code->flags & VM_CODE_SHARED) == 0U) {
		free(code->words);
		free(code->handlers);
		free(code->positions);
	}

	/* The constants and the caches, which are the cell's own. */
	free(code->constants);
	free(code->caches);
	free(code->literals);
	code->caches = NULL;
	code->literals = NULL;
	code->words = NULL;
	code->constants = NULL;
	code->handlers = NULL;

	/* The compilers' state, which is the cell's own too. */
	vm_jit_code_free(heap, code);
}

/* Whether a model may fill a stub: the stub was not filled, and what a call reads before the fill (how it runs, suspends and constructs) is what the model says. */
static int
code_fill_allowed(
	const struct vm_code *stub,
	const struct vm_code *model)
{
	/* Only a stub is filled. */
	if ((stub->flags & VM_CODE_LAZY) == 0U)
		return 0;

	/* The flags must agree, and WebAssembly's units fill its stubs only. */
	if ((stub->flags & (CODE_FILL_FLAGS | VM_CODE_WASM)) != (model->flags & (CODE_FILL_FLAGS | VM_CODE_WASM)))
		return 0;

	/* Succeeded: the model may fill it. */
	return 1;
}

/* Checks a model of a code unit; returns EINVAL with the fault's offset, or 0 and whether it has instructions of raw numbers. */
static int
code_check(
	const struct vm_code *code,
	uint32_t *bad_offset,
	int *raw)
{
	const uint32_t *words;
	uint8_t *starts;
	uint32_t count;
	uint32_t offset;
	uint32_t last;
	uint32_t opcode;
	uint32_t next;
	uint32_t index;
	int start;
	int falls;
	int error;

	/* A unit of WebAssembly's is made only by filling a function's stub (vm/raw.c), which checks it against its instance. */
	*raw = 0;
	if ((code->flags & VM_CODE_WASM) != 0U)
		return EINVAL;

	/* A unit with no instruction, or with fewer registers than parameters, is refused. */
	if (code->word_count == 0 || code->register_count < code->parameter_count)
		return EINVAL;

	/* The arguments object's register is the frame's. */
	if ((code->flags & VM_CODE_ARGUMENTS) != 0U && code->arguments_register >= code->register_count)
		return EINVAL;

	/* One mark a word: whether an instruction starts there. */
	words = code->words;
	count = code->word_count;
	starts = calloc(count, 1);
	if (starts == NULL)
		return ENOMEM;

	/* Walks the instructions: each opcode known and whole inside the code. */
	offset = 0;
	last = 0;
	error = 0;
	while (offset < count) {
		opcode = words[offset];
		if (opcode >= VM_OPCODE_COUNT) {
			error = EINVAL;
			break;
		}

		/* The instruction's operands are inside the code. */
		next = offset + 1U + vm_opcodes[opcode].operand_count;
		if (next > count) {
			error = EINVAL;
			break;
		}

		/* An instruction of raw numbers makes every register of the frame possibly raw. */
		if (opcode >= VM_OP_I32_CONST && opcode <= VM_OP_BOX_F64)
			*raw = 1;

		/* It starts here, and the next one after its operands. */
		starts[offset] = 1;
		last = offset;
		offset = next;
	}

	/* Checks each instruction's operands against the marks. */
	offset = 0;
	while (error == 0 && offset < count) {
		error = code_check_operands(code, offset, starts);
		if (error != 0)
			break;
		offset += 1U + vm_opcodes[words[offset]].operand_count;
	}

	/* Each handler's range and target. */
	for (index = 0; error == 0 && index < code->handler_count; index++) {
		offset = code->handlers[index].start;
		if (code->handlers[index].start > code->handlers[index].end || code->handlers[index].end > code->word_count)
			error = EINVAL;
		start = code_is_start(starts, code->word_count, code->handlers[index].handler);
		if (error == 0 && !start) {
			offset = code->handlers[index].handler;
			error = EINVAL;
		}

		/* The register that takes the exception is the frame's. */
		if (error == 0 && code->handlers[index].exception_register >= code->register_count)
			error = EINVAL;
	}

	/* The code must not run off its end. */
	if (error == 0) {
		falls = code_falls_off(code, last);
		if (falls) {
			offset = code->word_count;
			error = EINVAL;
		}
	}

	/* The marks are no longer needed. */
	free(starts);
	if (error != 0) {
		*bad_offset = offset;
		return error;
	}

	/* Succeeded: the code may be run. */
	return 0;
}

/* Checks one instruction's operands: registers and constants in range, jumps onto instruction starts. */
static int
code_check_operands(
	const struct vm_code *code,
	uint32_t offset,
	const uint8_t *starts)
{
	const struct vm_opcode_info *info;
	uint32_t operand;
	uint32_t word;
	uint32_t target;
	uint32_t first;
	uint32_t count;
	int start;
	int is_code;

	/* Each operand by its kind. */
	info = &vm_opcodes[code->words[offset]];
	for (operand = 0; operand < info->operand_count; operand++) {
		word = code->words[offset + 1U + operand];
		switch (info->kinds[operand]) {
		case VM_OPERAND_REGISTER:
			/* A register of the frame. */
			if (word >= code->register_count)
				return EINVAL;
			break;
		case VM_OPERAND_CONSTANT:
			/* A constant of the table; new_closure's must be a code unit. */
			if (word >= code->constant_count)
				return EINVAL;
			if (code->words[offset] == VM_OP_NEW_CLOSURE) {
				is_code = code_is_unit(code->constants[word]);
				if (!is_code)
					return EINVAL;
			}

			/* The constant is sound. */
			break;
		case VM_OPERAND_JUMP:
			/* A jump lands on the start of an instruction. */
			target = offset + word;
			start = code_is_start(starts, code->word_count, target);
			if (!start)
				return EINVAL;
			break;
		case VM_OPERAND_COUNT:
			/* A count of registers from the operand before it stays inside the frame. */
			first = code->words[offset + operand];
			count = word;
			if (count > code->register_count || first > code->register_count - count)
				return EINVAL;
			break;
		default:
			break;
		}
	}

	/* A tagged template's constants are pairs inside the table (divided, so that nothing overflows). */
	if (code->words[offset] == VM_OP_TEMPLATE_OBJECT) {
		first = code->words[offset + 2U];
		count = code->words[offset + 3U];
		if (count < 1U || count > (code->constant_count - first) / 2U)
			return EINVAL;
	}

	/* Succeeded: the operands are sound. */
	return 0;
}

/* Tells whether an offset is the start of an instruction. */
static int
code_is_start(
	const uint8_t *starts,
	uint32_t word_count,
	uint32_t offset)
{
	/* Past the end is no instruction (this also catches a negative jump wrapping around). */
	if (offset >= word_count)
		return 0;

	/* The mark. */
	if (starts[offset])
		return 1;

	/* Inside another instruction. */
	return 0;
}

/* Tells whether the code runs off its end: its last instruction, at an offset, goes on to the next one. */
static int
code_falls_off(
	const struct vm_code *code,
	uint32_t last)
{
	uint32_t opcode;

	/* Only an instruction that never goes on to the next ends the code. */
	opcode = code->words[last];
	if (opcode == VM_OP_RETURN || opcode == VM_OP_THROW || opcode == VM_OP_JUMP)
		return 0;

	/* Anything else would run off the end. */
	return 1;
}

/* Tells whether a constant is a code unit (what new_closure makes a function of). */
static int
code_is_unit(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only cells are code units. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* A code cell. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_code_type)
		return 1;

	/* Another cell. */
	return 0;
}

/*
 * Makes the inline caches of the property, define and global variable
 * instructions: an entry for each, and a hash table of their places, a power
 * of two of them, at least two for each instruction and, when that is what it
 * takes to give each its own, up to CODE_CACHE_SITE_ENTRIES.  Instructions
 * that hash to one place share its entry, take it from each other in turn and
 * miss every time in a loop.
 *
 * The table's size and multiplier are settled here, once.  The table is
 * never remade or moved while the unit lives, so that compiled code may
 * keep the address of an instruction's entry.  Without memory the unit runs
 * uncached.
 */
static void
code_make_caches(
	struct vm_code *code)
{
	uint32_t *offsets;
	uint32_t *places;
	uint8_t *taken;
	size_t bytes;
	uint32_t count;
	uint32_t size;
	uint32_t limit;
	uint32_t index;
	uint32_t place;
	uint32_t made;

	/* Counts the instructions that look in the table. */
	code->cache_state = 1U;
	count = code_cache_sites(code, NULL);
	if (count == 0)
		return;

	/* The smallest table: a power of two of at least twice the instructions. */
	size = 2U;
	while (size < count * 2U && size < CODE_CACHE_ENTRIES_MAX)
		size *= 2U;

	/* The largest: the last doubling of it that stays within the bound. */
	limit = size;
	while (limit * 2U <= count * CODE_CACHE_SITE_ENTRIES && limit < CODE_CACHE_ENTRIES_MAX)
		limit *= 2U;

	/* Finds the size and the multiplier that give the fewest instructions the place of another. */
	offsets = malloc((size_t)count * sizeof(*offsets));
	taken = malloc((size_t)limit);
	if (offsets == NULL || taken == NULL) {
		free(offsets);
		free(taken);
		return;
	}
	code_cache_sites(code, offsets);
	size = code_cache_choose(offsets, count, taken, size, limit, &code->cache_multiplier);
	free(taken);

	/* The entries, every one unused, and the table of their places. */
	bytes = code_cache_bytes(count, size);
	code->caches = calloc(1U, bytes);
	if (code->caches == NULL) {
		free(offsets);
		return;
	}
	code->cache_count = count;
	code->cache_mask = size - 1U;

	/* Each instruction's entry, in their order: a place holds its entry's number plus one until all have theirs. */
	places = code_cache_places(code);
	made = 0;
	for (index = 0; index < count; index++) {
		place = code_cache_index(offsets[index], code->cache_multiplier, code->cache_mask);
		if (places[place] != 0U)
			continue;
		made++;
		places[place] = made;
	}
	free(offsets);

	/* A place that no instruction has is never asked for. */
	for (index = 0; index < size; index++) {
		if (places[index] != 0U)
			places[index]--;
	}
}

/* Reports the bytes of count inline caches and the table of size places that follows them. */
static size_t
code_cache_bytes(
	uint32_t count,
	uint32_t size)
{
	size_t bytes;

	/* The entries, then the places. */
	bytes = (size_t)count * sizeof(struct vm_inline_cache);
	bytes += (size_t)size * sizeof(uint32_t);

	/* The two together. */
	return bytes;
}

/* Reports the table of places of a unit that has inline caches. */
static uint32_t *
code_cache_places(
	const struct vm_code *code)
{
	/* It follows the entries. */
	return (uint32_t *)(void *)(code->caches + code->cache_count);
}

/* Counts the instructions that have an inline cache, and writes their word offsets when offsets is not NULL. */
static uint32_t
code_cache_sites(
	const struct vm_code *code,
	uint32_t *offsets)
{
	uint32_t offset;
	uint32_t opcode;
	uint32_t count;

	/* Walks the instructions, one after another. */
	count = 0;
	offset = 0;
	while (offset < code->word_count) {
		/* Only the property, define and global variable instructions have one. */
		opcode = code->words[offset];
		switch (opcode) {
		case VM_OP_GET_PROP:
		case VM_OP_PUT_PROP:
		case VM_OP_PUT_PROP_STRICT:
		case VM_OP_DEFINE_PROP:
		case VM_OP_GET_GLOBAL:
		case VM_OP_GET_GLOBAL_TYPEOF:
		case VM_OP_PUT_GLOBAL:
		case VM_OP_PUT_GLOBAL_STRICT:
			if (offsets != NULL)
				offsets[count] = offset;
			count++;
			break;
		default:
			break;
		}
		offset += 1U + vm_opcodes[opcode].operand_count;
	}

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Chooses the size, from size up to limit, and the multiplier of a table of
 * inline caches: the first that gives every instruction its own entry, or
 * else the one under which the fewest share.  Returns the size.
 */
static uint32_t
code_cache_choose(
	const uint32_t *offsets,
	uint32_t count,
	uint8_t *taken,
	uint32_t size,
	uint32_t limit,
	uint32_t *multiplier)
{
	uint32_t candidate;
	uint32_t trial;
	uint32_t shared;
	uint32_t fewest;
	uint32_t chosen;

	/* Tries each size with each candidate; no try shares as many as count. */
	fewest = count;
	chosen = size;
	for (; size <= limit; size *= 2U) {
		candidate = 0;
		for (trial = 0; trial < CODE_CACHE_TRIES; trial++) {
			/* The fixed candidates, then odd numbers scrambled from the one before. */
			if (trial < sizeof(code_cache_multipliers) / sizeof(code_cache_multipliers[0]))
				candidate = code_cache_multipliers[trial];
			else
				candidate = (candidate * 0x2C9277B5U + 0x6A09E667U) | 1U;

			/* Keeps the candidate under which the fewest share, the earlier one of equals. */
			shared = code_cache_shared(offsets, count, candidate, size - 1U, taken, fewest);
			if (shared >= fewest)
				continue;
			fewest = shared;
			chosen = size;
			*multiplier = candidate;

			/* Every instruction has its own entry. */
			if (fewest == 0)
				return chosen;
		}
	}

	/* Succeeded: the size whose table shares the fewest. */
	return chosen;
}

/* Counts the instructions that fall on an entry an earlier one took, giving up at stop. */
static uint32_t
code_cache_shared(
	const uint32_t *offsets,
	uint32_t count,
	uint32_t multiplier,
	uint32_t mask,
	uint8_t *taken,
	uint32_t stop)
{
	uint32_t index;
	uint32_t entry;
	uint32_t shared;

	/* No entry is taken yet. */
	memset(taken, 0, (size_t)mask + 1U);

	/* Places each instruction, counting those whose entry is taken. */
	shared = 0;
	for (index = 0; index < count && shared < stop; index++) {
		entry = code_cache_index(offsets[index], multiplier, mask);
		if (taken[entry] != 0)
			shared++;
		taken[entry] = 1;
	}

	/* Succeeded: how many share, or stop. */
	return shared;
}

/* Says where in a table of mask + 1 entries the instruction at a word offset is. */
static uint32_t
code_cache_index(
	uint32_t offset,
	uint32_t multiplier,
	uint32_t mask)
{
	/* The middle bits of the product. */
	return ((offset * multiplier) >> 8) & mask;
}
