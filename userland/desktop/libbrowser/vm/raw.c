/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly's code units (vm/raw.h): the functions of an instance and their
 * code, the check of a unit, the frames of its calls and the loop that runs
 * one.
 */

#define VM_SLOT_API 1

#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "vm/jit/jit.h"
#include "vm/raw.h"
#include "vm/raw-float.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The operations of vm/raw-ops.inc: their names, lengths and operands. */
#define VM_RAW_OPERATION(name, words, operands)	{ #name, words, operands },
const struct vm_raw_op_info vm_raw_ops[VM_RAW_OP_COUNT] = {
#include "vm/raw-ops.inc"
};
#undef VM_RAW_OPERATION

/*
 * The memory of an instance that has none: no address is in it.  Nothing
 * writes it, and it lives as long as the program.
 */
struct vm_raw_memory vm_raw_no_memory = { NULL, 0U };

/* Where the four counts of a shape (VM_RAW_SHAPE) are, each 16 bits. */
#define RAW_PARAMETERS		0U
#define RAW_RESULTS		16U
#define RAW_REFERENCES		32U
#define RAW_REFERENCE_RESULTS	48U

/* The copies of raw_loop: the plain loop, the loop of a heap that compiles these units, and one instruction. */
#define RAW_LOOP_PLAIN		0
#define RAW_LOOP_COUNTED	1
#define RAW_LOOP_SINGLE		2

/*
 * The shapes of the loop's cases, which use the loop's own locals: an
 * operation of two registers with the i32s or the i64s in left and right, a
 * comparison of them that gives an i32, an operation of one register (value),
 * a load or a store at the address of one register plus the offset, which
 * traps when the bytes are not all in the memory, the same operation and
 * comparison with the right value in the third word, and a branch on a
 * comparison of two registers.
 *
 * A branch backwards, a loop's, counts against the unit's budget when
 * counted is set, and leaves for the outer loop when the machine code is to
 * go on from the target (raw_back).
 */
#define RAW_I32_BINARY(operation, expression) \
	case operation: \
		second = words[pc + 1U]; \
		left32 = (uint32_t)registers[second & 0xFFFFU]; \
		right32 = (uint32_t)registers[second >> 16]; \
		registers[a] = (uint32_t)(expression); \
		pc += 2U; \
		continue

#define RAW_I32_TEST(operation, condition) \
	case operation: \
		second = words[pc + 1U]; \
		left32 = (uint32_t)registers[second & 0xFFFFU]; \
		right32 = (uint32_t)registers[second >> 16]; \
		registers[a] = 0; \
		if (condition) \
			registers[a] = 1; \
		pc += 2U; \
		continue

#define RAW_I32_IMMEDIATE(operation, expression) \
	case operation: \
		left32 = (uint32_t)registers[words[pc + 1U] & 0xFFFFU]; \
		right32 = words[pc + 2U]; \
		registers[a] = (uint32_t)(expression); \
		pc += 3U; \
		continue

#define RAW_I32_IMMEDIATE_TEST(operation, condition) \
	case operation: \
		left32 = (uint32_t)registers[words[pc + 1U] & 0xFFFFU]; \
		right32 = words[pc + 2U]; \
		registers[a] = 0; \
		if (condition) \
			registers[a] = 1; \
		pc += 3U; \
		continue

#define RAW_BRANCH_I32(operation, condition) \
	case operation: \
		left32 = (uint32_t)registers[a]; \
		right32 = (uint32_t)registers[words[pc + 1U] & 0xFFFFU]; \
		target = pc + 3U; \
		if (condition) \
			target = pc + words[pc + 2U]; \
		if (target <= pc) { \
			status = raw_look(run, agent, pc); \
			if (status != 0) \
				return status; \
			if (counted) { \
				moved = raw_back(run, target); \
				if (moved) \
					break; \
			} \
		} \
		pc = target; \
		continue

#define RAW_I64_BINARY(operation, expression) \
	case operation: \
		second = words[pc + 1U]; \
		left64 = registers[second & 0xFFFFU]; \
		right64 = registers[second >> 16]; \
		registers[a] = (uint64_t)(expression); \
		pc += 2U; \
		continue

#define RAW_I64_TEST(operation, condition) \
	case operation: \
		second = words[pc + 1U]; \
		left64 = registers[second & 0xFFFFU]; \
		right64 = registers[second >> 16]; \
		registers[a] = 0; \
		if (condition) \
			registers[a] = 1; \
		pc += 2U; \
		continue

#define RAW_UNARY(operation, expression) \
	case operation: \
		value = registers[words[pc + 1U] & 0xFFFFU]; \
		registers[a] = (expression); \
		pc += 2U; \
		continue

#define RAW_LOAD(operation, width, expression) \
	case operation: \
		second = words[pc + 1U]; \
		address = (uint64_t)(uint32_t)registers[second & 0xFFFFU] + words[pc + 2U]; \
		if (address + (width) > memory_bytes) { \
			status = raw_trap(run, instance, pc, VM_RAW_TRAP_MEMORY); \
			return status; \
		} \
		place = memory + address; \
		registers[second >> 16] = (expression); \
		pc += 3U; \
		continue

#define RAW_STORE(operation, width, statement) \
	case operation: \
		second = words[pc + 1U]; \
		address = (uint64_t)(uint32_t)registers[second & 0xFFFFU] + words[pc + 2U]; \
		if (address + (width) > memory_bytes) { \
			status = raw_trap(run, instance, pc, VM_RAW_TRAP_MEMORY); \
			return status; \
		} \
		place = memory + address; \
		value = registers[second >> 16]; \
		statement; \
		pc += 3U; \
		continue

static PORTABLE_ALWAYS_INLINE int raw_loop(struct interpreter *run, const int mode);
static PORTABLE_NOINLINE int raw_dispatch(struct interpreter *run, int *status);
static __inline int raw_back(struct interpreter *run, uint32_t target);
static __inline uint32_t raw_count_ones(uint64_t value);
static __inline uint32_t raw_count_leading(uint64_t value, uint32_t width);
static __inline uint32_t raw_count_trailing(uint64_t value, uint32_t width);
static int raw_divide32(uint32_t operation, uint32_t left, uint32_t right, uint64_t *result);
static int raw_divide64(uint32_t operation, uint64_t left, uint64_t right, uint64_t *result);
static int raw_convert(uint32_t operation, uint64_t value, uint64_t *result);
static int raw_make(struct interpreter *run, struct vm_raw_instance *instance, uint32_t index);
static int raw_find_indirect(struct interpreter *run, struct vm_raw_instance *instance, uint32_t pc, const struct vm_raw_table *table,
    uint32_t index, uint32_t type, uint64_t shape, vm_value *callee);
static __inline int raw_little_endian(void);
static __inline uint16_t raw_load_16(const unsigned char *place);
static __inline uint32_t raw_load_32(const unsigned char *place);
static __inline uint64_t raw_load_64(const unsigned char *place);
static __inline void raw_store_16(unsigned char *place, uint16_t value);
static __inline void raw_store_32(unsigned char *place, uint32_t value);
static __inline void raw_store_64(unsigned char *place, uint64_t value);
static __inline uint32_t raw_shape_count(uint64_t shape, uint32_t field);
static __inline int raw_look(struct interpreter *run, struct vm_agent *agent, uint32_t pc);
static __inline int raw_enter(struct interpreter *run);
static int raw_replace(struct interpreter *run, vm_value callee, uint32_t numbers, uint32_t references);
static int raw_trap(struct interpreter *run, const struct vm_raw_instance *instance, uint32_t pc, enum vm_raw_trap reason);
static PORTABLE_NOINLINE int raw_ready(struct interpreter *run, struct vm_raw_instance *instance, uint32_t index, uint64_t shape, vm_value *callee);
static int raw_return(struct interpreter *run, const uint64_t *numbers, const uint64_t *references);
static int raw_check_shape(const struct vm_code *code);
static int raw_check_handlers(const struct vm_code *code, const uint8_t *starts, uint32_t *bad_offset);
static int raw_check_handler(const struct vm_code *code, const struct vm_handler *handler, const uint8_t *starts);
static int raw_check_operands(const struct vm_code *code, const struct vm_raw_instance *instance, uint32_t offset, const uint8_t *starts);
static int raw_check_register(const struct vm_code *code, char kind, uint32_t number);
static int raw_check_target(const struct vm_code *code, uint32_t offset, const uint8_t *starts, uint32_t difference);
static int raw_check_range(uint32_t first, uint32_t count, uint32_t low, uint32_t high);
static int raw_check_special(const struct vm_code *code, const struct vm_raw_instance *instance, uint32_t offset, const uint8_t *starts);
static int raw_check_values(const struct vm_code *code, uint32_t first, uint32_t counts, uint32_t reference_first);
static int raw_check_call(const struct vm_code *code, uint32_t first, uint32_t numbers, uint32_t references, uint32_t reference_first);
static int raw_check_table_call(const struct vm_code *code, const struct vm_raw_instance *instance, uint32_t index_register, uint32_t table);
static int raw_check_tail_call(const struct vm_code *code, const struct vm_raw_instance *instance, uint32_t offset);

/*
 * Makes a function of an instance whose code is a stub of a function type.
 *
 * instance is a slot the collector knows that holds the instance's body, which
 * the function's data refers to from now on; index is kept in the stub's
 * lazy_state for the host.  The function is stored in result.  It may collect.
 */
int
vm_raw_function_new(
	struct vm_realm *realm,
	const vm_value *instance,
	uint32_t type,
	uint32_t index,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_function *function;
	struct vm_code model;
	struct vm_code *stub;
	int is_cell;
	int status;

	/* The instance is a native body, a cell. */
	is_cell = vm_value_is_cell(*instance);
	if (!is_cell)
		return EINVAL;

	/* The stub: no source, the type, and the index the host reads back. */
	heap = realm->heap;
	memset(&model, 0, sizeof(model));
	model.flags = VM_CODE_WASM | VM_CODE_RAW;
	model.raw_type = type;
	model.lazy_state = index;
	status = vm_code_create_stub(heap, &model, &stub);
	if (status != 0)
		return status;

	/* The function of the stub, which keeps the code while it is made. */
	status = vm_function_new(realm, stub, result);
	if (status != 0)
		return status;

	/* The instance is the function's data. */
	function = vm_function_of(*result);
	vm_write(heap, function, &function->data, *instance);

	/* Succeeded: the function, whose code is still a stub. */
	return 0;
}

/*
 * Gives a stub of vm_raw_function_new its code.
 *
 * The model is checked against the instance the function is of, so what runs
 * it is what it was checked against.  EINVAL, with the word offset of a fault
 * in *bad_offset, for a model that fails, for one of another function type, or
 * for a function that has code; ENOMEM without memory.  It never collects.
 */
int
vm_raw_function_fill(
	struct vm_heap *heap,
	vm_value function,
	const struct vm_code *model,
	uint32_t *bad_offset)
{
	const struct vm_cell *cell;
	const struct vm_raw_instance *instance;
	struct vm_code *stub;
	vm_value data;
	int is_cell;
	int status;

	/* Only a function of WebAssembly's. */
	*bad_offset = 0;
	is_cell = vm_value_is_cell(function);
	if (!is_cell)
		return EINVAL;
	cell = vm_value_as_cell(function);
	if (cell->type != &vm_function_type)
		return EINVAL;
	stub = vm_function_fixed_part(function)->code;
	if (stub == NULL || (stub->flags & VM_CODE_WASM) == 0U)
		return EINVAL;

	/* The model is WebAssembly's and of the stub's type. */
	if ((model->flags & VM_CODE_WASM) == 0U || model->raw_type != stub->raw_type)
		return EINVAL;

	/* The instance the function is of. */
	data = vm_function_of(function)->data;
	is_cell = vm_value_is_cell(data);
	if (!is_cell)
		return EINVAL;
	instance = (const struct vm_raw_instance *)(const void *)vm_value_as_cell(data);

	/* The check against that instance, before anything is copied. */
	status = vm_raw_check(model, instance, bad_offset);
	if (status != 0)
		return status;

	/* The stub takes the model's copies. */
	status = vm_code_fill_checked(heap, stub, model);
	if (status != 0)
		return status;

	/* Succeeded: the function has its code. */
	return 0;
}

/*
 * Checks a unit of WebAssembly's against the instance that will run it: the
 * frame's two kinds of registers and the shape agree, every operation is known
 * and whole, every register read or written is of the kind the operation says,
 * every branch, function, global, table, segment and tag number is in range,
 * each handler covers whole instructions and goes to one with a reference
 * register, and the code cannot run off its end.  Returns 0, or EINVAL with
 * the word offset of the fault (the number of words for running off; a
 * handler's start, or the number of words when that is past them), or ENOMEM.
 */
int
vm_raw_check(
	const struct vm_code *code,
	const struct vm_raw_instance *instance,
	uint32_t *bad_offset)
{
	uint8_t *starts;
	uint32_t offset;
	uint32_t length;
	uint32_t last;
	uint32_t operation;
	int error;

	/* A unit with no instruction or with more registers than a number names is refused. */
	*bad_offset = 0;
	if (code->word_count == 0 || code->register_count > VM_RAW_REGISTERS_MAX)
		return EINVAL;

	/* The frame's kinds of registers and the call's shape. */
	error = raw_check_shape(code);
	if (error != 0)
		return error;

	/* The kinds of a JavaScript function do not apply. */
	if ((code->flags & ~(VM_CODE_WASM | VM_CODE_RAW)) != 0U)
		return EINVAL;

	/* A function of WebAssembly's takes its arguments by its shape alone. */
	if (code->parameter_count != 0U)
		return EINVAL;

	/* One mark a word: whether an instruction starts there. */
	starts = calloc(code->word_count, 1);
	if (starts == NULL)
		return ENOMEM;

	/* Walks the instructions: each operation known and whole inside the code. */
	offset = 0;
	last = 0;
	error = 0;
	while (offset < code->word_count) {
		error = vm_raw_length(code, offset, &length);
		if (error != 0)
			break;
		starts[offset] = 1;
		last = offset;
		offset += length;
	}

	/* Checks each instruction's operands against the marks. */
	if (error == 0) {
		offset = 0;
		while (offset < code->word_count) {
			error = raw_check_operands(code, instance, offset, starts);
			if (error != 0)
				break;
			(void)vm_raw_length(code, offset, &length);
			offset += length;
		}
	}

	/* Checks each handler against the marks too. */
	if (error == 0)
		error = raw_check_handlers(code, starts, &offset);

	/* The code must not run off its end. */
	if (error == 0) {
		operation = code->words[last] & 0xFFFFU;
		if (operation != VM_RAW_JUMP && operation != VM_RAW_BR_TABLE &&
		    operation != VM_RAW_RETURN && operation != VM_RAW_UNREACHABLE &&
		    operation != VM_RAW_THROW && operation != VM_RAW_THROW_REF &&
		    operation != VM_RAW_RETURN_CALL && operation != VM_RAW_RETURN_CALL_WIDE &&
		    operation != VM_RAW_RETURN_CALL_INDIRECT && operation != VM_RAW_RETURN_CALL_INDIRECT_WIDE) {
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

/*
 * Runs the instructions of the frame and of the frames of WebAssembly it
 * calls, until the run's entry frame returned (INTERPRETER_DONE), something
 * was thrown (VM_THROWN, with run->pc at the instruction that threw) or the
 * run cannot go on (VM_TERMINATED or an errno value).  A unit was checked
 * against the instance its function is of, so the numbers of the instructions
 * are not looked at again.
 */
int
vm_raw_run(
	struct interpreter *run)
{
	struct vm_heap *heap;
	int status;

	/* A heap that does not compile these units runs the plain loop, with nothing counted. */
	heap = run->realm->heap;
	if (heap->jit.wasm == 0U) {
		status = raw_loop(run, RAW_LOOP_PLAIN);
		return status;
	}

	/* The loop that counts the units' budgets and offers their frames to the machine code. */
	status = raw_loop(run, RAW_LOOP_COUNTED);
	return status;
}

/*
 * Runs the one instruction at run->pc as vm_raw_run would: 0 with the run at
 * the next one (in another frame after a call or a return), or what
 * vm_raw_run would have returned.  The machine code calls it for every
 * instruction, and every case of one, that it does not write itself, so a
 * meaning of an instruction is in one place only.
 */
int
vm_raw_one(
	struct interpreter *run)
{
	int status;

	/* The loop, for one instruction. */
	status = raw_loop(run, RAW_LOOP_SINGLE);
	return status;
}

/*
 * The loop of vm_raw_run and of vm_raw_one.  It is inlined with a constant
 * mode, so that the plain loop, the loop of a heap that compiles units and
 * the loop of one instruction are each compiled by themselves, and the plain
 * one pays nothing for the others.
 */
static PORTABLE_ALWAYS_INLINE int
raw_loop(
	struct interpreter *run,
	const int mode)
{
	struct vm_realm *realm;
	struct vm_agent *agent;
	struct vm_raw_instance *instance;
	struct vm_function *function;
	const uint32_t *words;
	uint64_t *registers;
	unsigned char *memory;
	unsigned char *place;
	uint64_t memory_bytes;
	uint64_t address;
	uint64_t shape;
	uint64_t callee_shape;
	vm_value callee;
	uint32_t operation;
	uint32_t pc;
	uint32_t word;
	uint32_t a;
	uint32_t target;
	uint32_t count;
	uint32_t index;
	uint32_t second;
	uint32_t left32;
	uint32_t right32;
	uint64_t left64;
	uint64_t right64;
	uint64_t value;
	uint64_t quotient;
	uint64_t source;
	uint64_t length;
	const struct vm_raw_table *table;
	uint32_t type;
	uint32_t ran;
	int counted;
	int moved;
	int reason;
	int status;

	/* The heap whose frames these are, and the agent whose requests the branches look at. */
	realm = run->realm;
	agent = realm->heap->agent;

	/* Whether the loops count against their units' budgets (an instruction run for the machine code does not). */
	ran = 0;
	counted = 0;
	if (mode == RAW_LOOP_COUNTED)
		counted = 1;

	/* Frame after frame: the running frame read into the locals, then its instructions. */
	for (;;) {
		/* The one instruction ran, and the frame it moved to is the caller's to go on with. */
		if (mode == RAW_LOOP_SINGLE && ran != 0U)
			return 0;

		/* A frame whose unit has a state of the compilers is offered to its machine code first. */
		if (mode == RAW_LOOP_COUNTED && run->code->jit != NULL) {
			status = 0;
			moved = raw_dispatch(run, &status);
			if (status != 0)
				return status;
			if (moved)
				continue;
		}
		words = run->code->words;
		registers = &realm->stack[run->base + FRAME_HEADER];
		function = vm_function_of(realm->stack[run->base + FRAME_FUNCTION]);
		instance = (struct vm_raw_instance *)(void *)vm_value_as_cell(function->data);
		memory = instance->memory->bytes;
		memory_bytes = instance->memory->size;
		pc = run->pc;

		/* Instruction after instruction until the frame changes; a case that goes on in the frame continues. */
		for (;;) {
			/* The one instruction ran and stays in its frame. */
			if (mode == RAW_LOOP_SINGLE && ran != 0U) {
				run->pc = pc;
				return 0;
			}
			ran = 1;

			word = words[pc];
			a = word >> 16;
			switch (word & 0xFFFFU) {
			case VM_RAW_ENTER:
				/* The registers the code begins with at zero. */
				memset(&registers[a], 0, (size_t)words[pc + 1U] * sizeof(uint64_t));
				pc += 2U;
				continue;
			case VM_RAW_JUMP:
				/* A branch backwards is a loop's: a task asked to end leaves there. */
				target = pc + words[pc + 1U];
				if (target <= pc) {
					status = raw_look(run, agent, pc);
					if (status != 0)
						return status;
					if (counted) {
						moved = raw_back(run, target);
						if (moved)
							break;
					}
				}
				pc = target;
				continue;
			case VM_RAW_BR_IF:
			case VM_RAW_BR_UNLESS:
				/* Taken when the i32 is not zero, or for BR_UNLESS when it is. */
				target = pc + 2U;
				left32 = (uint32_t)registers[a];
				if ((left32 != 0U && (word & 0xFFFFU) == VM_RAW_BR_IF) ||
				    (left32 == 0U && (word & 0xFFFFU) == VM_RAW_BR_UNLESS))
					target = pc + words[pc + 1U];
				if (target <= pc) {
					status = raw_look(run, agent, pc);
					if (status != 0)
						return status;
					if (counted) {
						moved = raw_back(run, target);
						if (moved)
							break;
					}
				}
				pc = target;
				continue;
			RAW_BRANCH_I32(VM_RAW_BR_I32_EQ, left32 == right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_NE, left32 != right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_LT_S, (int32_t)left32 < (int32_t)right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_LT_U, left32 < right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_GT_S, (int32_t)left32 > (int32_t)right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_GT_U, left32 > right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_LE_S, (int32_t)left32 <= (int32_t)right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_LE_U, left32 <= right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_GE_S, (int32_t)left32 >= (int32_t)right32);
			RAW_BRANCH_I32(VM_RAW_BR_I32_GE_U, left32 >= right32);
			case VM_RAW_BR_TABLE:
				/* The target of the index, or the last one for every index past the count. */
				count = words[pc + 1U];
				index = (uint32_t)registers[a];
				if (index > count)
					index = count;
				target = pc + words[pc + 2U + index];
				if (target <= pc) {
					status = raw_look(run, agent, pc);
					if (status != 0)
						return status;
					if (counted) {
						moved = raw_back(run, target);
						if (moved)
							break;
					}
				}
				pc = target;
				continue;
			case VM_RAW_RETURN:
				/* The frame goes, and the caller's goes on after its call, or the run ends. */
				run->pc = pc;
				second = words[pc + 1U] & 0xFFFFU;
				status = raw_return(run, &registers[a], &registers[second]);
				if (status != 0)
					return status;
				break;
			case VM_RAW_UNREACHABLE:
				/* A trap. */
				status = raw_trap(run, instance, pc, VM_RAW_TRAP_UNREACHABLE);
				return status;
			case VM_RAW_CALL:
				/* The function and the shape the call asks for, numbers only. */
				run->pc = pc;
				index = words[pc + 2U];
				shape = words[pc + 1U];
				callee = instance->functions[index];
				callee_shape = VM_RAW_SHAPE_NONE;
				if (callee != VM_VALUE_EMPTY)
					callee_shape = vm_function_fixed_part(callee)->code->raw_shape;

				/* One not there, not compiled or of another shape takes the long way. */
				if (callee_shape != shape) {
					status = raw_ready(run, instance, index, shape, &callee);
					if (status != 0)
						return status;
				}
				status = vm_raw_push(run, callee, run->base + 1U, pc, &registers[a], NULL);
				if (status != 0)
					return status;
				break;
			case VM_RAW_CALL_WIDE:
				/* The same, with a run of references too. */
				run->pc = pc;
				index = words[pc + 4U];
				shape = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
				callee = instance->functions[index];
				callee_shape = VM_RAW_SHAPE_NONE;
				if (callee != VM_VALUE_EMPTY)
					callee_shape = vm_function_fixed_part(callee)->code->raw_shape;

				/* One not there, not compiled or of another shape takes the long way. */
				if (callee_shape != shape) {
					status = raw_ready(run, instance, index, shape, &callee);
					if (status != 0)
						return status;
				}
				second = words[pc + 3U] & 0xFFFFU;
				status = vm_raw_push(run, callee, run->base + 1U, pc, &registers[a], &registers[second]);
				if (status != 0)
					return status;
				break;
			case VM_RAW_CALL_INDIRECT:
				/* Through a table: the index from a number register, the type and the table; numbers only. */
				run->pc = pc;
				index = (uint32_t)registers[words[pc + 2U] & 0xFFFFU];
				type = words[pc + 3U];
				table = instance->tables[words[pc + 4U]];
				shape = words[pc + 1U];
				status = raw_find_indirect(run, instance, pc, table, index, type, shape, &callee);
				if (status != 0)
					return status;
				status = vm_raw_push(run, callee, run->base + 1U, pc, &registers[a], NULL);
				if (status != 0)
					return status;
				break;
			case VM_RAW_CALL_INDIRECT_WIDE:
				/* The same, with a run of references too, whose first register shares the index's word. */
				run->pc = pc;
				second = words[pc + 3U];
				index = (uint32_t)registers[second >> 16];
				type = words[pc + 4U];
				table = instance->tables[words[pc + 5U]];
				shape = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
				status = raw_find_indirect(run, instance, pc, table, index, type, shape, &callee);
				if (status != 0)
					return status;
				status = vm_raw_push(run, callee, run->base + 1U, pc, &registers[a], &registers[second & 0xFFFFU]);
				if (status != 0)
					return status;
				break;
			case VM_RAW_RETURN_CALL:
				/* As CALL, with the callee's frame in the place of the running one. */
				run->pc = pc;
				index = words[pc + 2U];
				shape = words[pc + 1U];
				callee = instance->functions[index];
				callee_shape = VM_RAW_SHAPE_NONE;
				if (callee != VM_VALUE_EMPTY)
					callee_shape = vm_function_fixed_part(callee)->code->raw_shape;

				/* One not there, not compiled or of another shape takes the long way. */
				if (callee_shape != shape) {
					status = raw_ready(run, instance, index, shape, &callee);
					if (status != 0)
						return status;
				}
				status = raw_replace(run, callee, a, 0U);
				if (status != 0)
					return status;
				break;
			case VM_RAW_RETURN_CALL_WIDE:
				/* The same, with a run of references too. */
				run->pc = pc;
				index = words[pc + 4U];
				shape = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
				callee = instance->functions[index];
				callee_shape = VM_RAW_SHAPE_NONE;
				if (callee != VM_VALUE_EMPTY)
					callee_shape = vm_function_fixed_part(callee)->code->raw_shape;

				/* One not there, not compiled or of another shape takes the long way. */
				if (callee_shape != shape) {
					status = raw_ready(run, instance, index, shape, &callee);
					if (status != 0)
						return status;
				}
				second = words[pc + 3U] & 0xFFFFU;
				status = raw_replace(run, callee, a, second);
				if (status != 0)
					return status;
				break;
			case VM_RAW_RETURN_CALL_INDIRECT:
				/* Through a table, the faults trapped with the running frame whole. */
				run->pc = pc;
				index = (uint32_t)registers[words[pc + 2U] & 0xFFFFU];
				type = words[pc + 3U];
				table = instance->tables[words[pc + 4U]];
				shape = words[pc + 1U];
				status = raw_find_indirect(run, instance, pc, table, index, type, shape, &callee);
				if (status != 0)
					return status;
				status = raw_replace(run, callee, a, 0U);
				if (status != 0)
					return status;
				break;
			case VM_RAW_RETURN_CALL_INDIRECT_WIDE:
				/* The same, with a run of references too. */
				run->pc = pc;
				second = words[pc + 3U];
				index = (uint32_t)registers[second >> 16];
				type = words[pc + 4U];
				table = instance->tables[words[pc + 5U]];
				shape = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
				status = raw_find_indirect(run, instance, pc, table, index, type, shape, &callee);
				if (status != 0)
					return status;
				status = raw_replace(run, callee, a, second & 0xFFFFU);
				if (status != 0)
					return status;
				break;
			case VM_RAW_MOVE:
			case VM_RAW_REF_MOVE:
				registers[a] = registers[words[pc + 1U] & 0xFFFFU];
				pc += 2U;
				continue;
			case VM_RAW_CONST32:
				registers[a] = (uint64_t)words[pc + 1U];
				pc += 2U;
				continue;
			case VM_RAW_CONST64:
				/* The low half, then the high one. */
				registers[a] = (uint64_t)words[pc + 1U] | ((uint64_t)words[pc + 2U] << 32);
				pc += 3U;
				continue;
			case VM_RAW_SELECT:
			case VM_RAW_REF_SELECT:
				/* The first when the condition's i32 is not zero. */
				second = words[pc + 1U];
				left32 = (uint32_t)registers[words[pc + 2U] & 0xFFFFU];
				index = second >> 16;
				if (left32 != 0U)
					index = second & 0xFFFFU;
				registers[a] = registers[index];
				pc += 3U;
				continue;
			case VM_RAW_GLOBAL_GET:
				registers[a] = *instance->globals[words[pc + 1U]];
				pc += 2U;
				continue;
			case VM_RAW_GLOBAL_SET:
				*instance->globals[words[pc + 1U]] = registers[a];
				pc += 2U;
				continue;
			RAW_I32_BINARY(VM_RAW_I32_ADD, left32 + right32);
			RAW_I32_BINARY(VM_RAW_I32_SUB, left32 - right32);
			RAW_I32_BINARY(VM_RAW_I32_MUL, left32 * right32);
			RAW_I32_BINARY(VM_RAW_I32_AND, left32 & right32);
			RAW_I32_BINARY(VM_RAW_I32_OR, left32 | right32);
			RAW_I32_BINARY(VM_RAW_I32_XOR, left32 ^ right32);
			RAW_I32_BINARY(VM_RAW_I32_SHL, left32 << (right32 & 31U));
			RAW_I32_BINARY(VM_RAW_I32_SHR_S, (int32_t)left32 >> (right32 & 31U));
			RAW_I32_BINARY(VM_RAW_I32_SHR_U, left32 >> (right32 & 31U));
			RAW_I32_BINARY(VM_RAW_I32_ROTL, (left32 << (right32 & 31U)) | (left32 >> ((32U - right32) & 31U)));
			RAW_I32_BINARY(VM_RAW_I32_ROTR, (left32 >> (right32 & 31U)) | (left32 << ((32U - right32) & 31U)));
			RAW_I32_TEST(VM_RAW_I32_EQ, left32 == right32);
			RAW_I32_TEST(VM_RAW_I32_NE, left32 != right32);
			RAW_I32_TEST(VM_RAW_I32_LT_S, (int32_t)left32 < (int32_t)right32);
			RAW_I32_TEST(VM_RAW_I32_LT_U, left32 < right32);
			RAW_I32_TEST(VM_RAW_I32_GT_S, (int32_t)left32 > (int32_t)right32);
			RAW_I32_TEST(VM_RAW_I32_GT_U, left32 > right32);
			RAW_I32_TEST(VM_RAW_I32_LE_S, (int32_t)left32 <= (int32_t)right32);
			RAW_I32_TEST(VM_RAW_I32_LE_U, left32 <= right32);
			RAW_I32_TEST(VM_RAW_I32_GE_S, (int32_t)left32 >= (int32_t)right32);
			RAW_I32_TEST(VM_RAW_I32_GE_U, left32 >= right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_ADD_IMM, left32 + right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_MUL_IMM, left32 * right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_AND_IMM, left32 & right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_OR_IMM, left32 | right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_XOR_IMM, left32 ^ right32);
			RAW_I32_IMMEDIATE(VM_RAW_I32_SHL_IMM, left32 << (right32 & 31U));
			RAW_I32_IMMEDIATE(VM_RAW_I32_SHR_S_IMM, (int32_t)left32 >> (right32 & 31U));
			RAW_I32_IMMEDIATE(VM_RAW_I32_SHR_U_IMM, left32 >> (right32 & 31U));
			RAW_I32_IMMEDIATE(VM_RAW_I32_ROTL_IMM, (left32 << (right32 & 31U)) | (left32 >> ((32U - right32) & 31U)));
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_EQ_IMM, left32 == right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_NE_IMM, left32 != right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_LT_S_IMM, (int32_t)left32 < (int32_t)right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_LT_U_IMM, left32 < right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_GT_S_IMM, (int32_t)left32 > (int32_t)right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_GT_U_IMM, left32 > right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_LE_S_IMM, (int32_t)left32 <= (int32_t)right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_LE_U_IMM, left32 <= right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_GE_S_IMM, (int32_t)left32 >= (int32_t)right32);
			RAW_I32_IMMEDIATE_TEST(VM_RAW_I32_GE_U_IMM, left32 >= right32);
			case VM_RAW_I32_DIV_S:
			case VM_RAW_I32_DIV_U:
			case VM_RAW_I32_REM_S:
			case VM_RAW_I32_REM_U:
				/* A division, which may trap. */
				second = words[pc + 1U];
				reason = raw_divide32(word & 0xFFFFU, (uint32_t)registers[second & 0xFFFFU],
				    (uint32_t)registers[second >> 16], &quotient);
				if (reason >= 0) {
					status = raw_trap(run, instance, pc, (enum vm_raw_trap)reason);
					return status;
				}
				registers[a] = quotient;
				pc += 2U;
				continue;
			RAW_UNARY(VM_RAW_I32_EQZ, (uint32_t)value == 0U);
			RAW_UNARY(VM_RAW_I32_CLZ, raw_count_leading((uint32_t)value, 32U));
			RAW_UNARY(VM_RAW_I32_CTZ, raw_count_trailing((uint32_t)value, 32U));
			RAW_UNARY(VM_RAW_I32_POPCNT, raw_count_ones((uint32_t)value));
			RAW_UNARY(VM_RAW_I32_EXTEND8_S, (uint32_t)(int32_t)(int8_t)(uint8_t)value);
			RAW_UNARY(VM_RAW_I32_EXTEND16_S, (uint32_t)(int32_t)(int16_t)(uint16_t)value);
			RAW_I64_BINARY(VM_RAW_I64_ADD, left64 + right64);
			RAW_I64_BINARY(VM_RAW_I64_SUB, left64 - right64);
			RAW_I64_BINARY(VM_RAW_I64_MUL, left64 * right64);
			RAW_I64_BINARY(VM_RAW_I64_AND, left64 & right64);
			RAW_I64_BINARY(VM_RAW_I64_OR, left64 | right64);
			RAW_I64_BINARY(VM_RAW_I64_XOR, left64 ^ right64);
			RAW_I64_BINARY(VM_RAW_I64_SHL, left64 << (right64 & 63U));
			RAW_I64_BINARY(VM_RAW_I64_SHR_S, (int64_t)left64 >> (right64 & 63U));
			RAW_I64_BINARY(VM_RAW_I64_SHR_U, left64 >> (right64 & 63U));
			RAW_I64_BINARY(VM_RAW_I64_ROTL, (left64 << (right64 & 63U)) | (left64 >> ((64U - right64) & 63U)));
			RAW_I64_BINARY(VM_RAW_I64_ROTR, (left64 >> (right64 & 63U)) | (left64 << ((64U - right64) & 63U)));
			RAW_I64_TEST(VM_RAW_I64_EQ, left64 == right64);
			RAW_I64_TEST(VM_RAW_I64_NE, left64 != right64);
			RAW_I64_TEST(VM_RAW_I64_LT_S, (int64_t)left64 < (int64_t)right64);
			RAW_I64_TEST(VM_RAW_I64_LT_U, left64 < right64);
			RAW_I64_TEST(VM_RAW_I64_GT_S, (int64_t)left64 > (int64_t)right64);
			RAW_I64_TEST(VM_RAW_I64_GT_U, left64 > right64);
			RAW_I64_TEST(VM_RAW_I64_LE_S, (int64_t)left64 <= (int64_t)right64);
			RAW_I64_TEST(VM_RAW_I64_LE_U, left64 <= right64);
			RAW_I64_TEST(VM_RAW_I64_GE_S, (int64_t)left64 >= (int64_t)right64);
			RAW_I64_TEST(VM_RAW_I64_GE_U, left64 >= right64);
			case VM_RAW_I64_DIV_S:
			case VM_RAW_I64_DIV_U:
			case VM_RAW_I64_REM_S:
			case VM_RAW_I64_REM_U:
				/* A division, which may trap. */
				second = words[pc + 1U];
				reason = raw_divide64(word & 0xFFFFU, registers[second & 0xFFFFU], registers[second >> 16], &quotient);
				if (reason >= 0) {
					status = raw_trap(run, instance, pc, (enum vm_raw_trap)reason);
					return status;
				}
				registers[a] = quotient;
				pc += 2U;
				continue;
			RAW_UNARY(VM_RAW_I64_EQZ, value == 0U);
			RAW_UNARY(VM_RAW_I64_CLZ, raw_count_leading(value, 64U));
			RAW_UNARY(VM_RAW_I64_CTZ, raw_count_trailing(value, 64U));
			RAW_UNARY(VM_RAW_I64_POPCNT, raw_count_ones(value));
			RAW_UNARY(VM_RAW_I64_EXTEND8_S, (uint64_t)(int64_t)(int8_t)(uint8_t)value);
			RAW_UNARY(VM_RAW_I64_EXTEND16_S, (uint64_t)(int64_t)(int16_t)(uint16_t)value);
			RAW_UNARY(VM_RAW_I64_EXTEND32_S, (uint64_t)(int64_t)(int32_t)(uint32_t)value);
			RAW_UNARY(VM_RAW_I32_WRAP_I64, (uint32_t)value);
			RAW_UNARY(VM_RAW_I64_EXTEND_I32_S, (uint64_t)(int64_t)(int32_t)(uint32_t)value);
			RAW_UNARY(VM_RAW_I64_EXTEND_I32_U, (uint32_t)value);
			RAW_LOAD(VM_RAW_I32_LOAD8_S, 1U, (uint32_t)(int32_t)(int8_t)place[0]);
			RAW_LOAD(VM_RAW_I32_LOAD8_U, 1U, place[0]);
			RAW_LOAD(VM_RAW_I32_LOAD16_S, 2U, (uint32_t)(int32_t)(int16_t)raw_load_16(place));
			RAW_LOAD(VM_RAW_I32_LOAD16_U, 2U, raw_load_16(place));
			RAW_LOAD(VM_RAW_I32_LOAD, 4U, raw_load_32(place));
			RAW_LOAD(VM_RAW_I64_LOAD8_S, 1U, (uint64_t)(int64_t)(int8_t)place[0]);
			RAW_LOAD(VM_RAW_I64_LOAD8_U, 1U, place[0]);
			RAW_LOAD(VM_RAW_I64_LOAD16_S, 2U, (uint64_t)(int64_t)(int16_t)raw_load_16(place));
			RAW_LOAD(VM_RAW_I64_LOAD16_U, 2U, raw_load_16(place));
			RAW_LOAD(VM_RAW_I64_LOAD32_S, 4U, (uint64_t)(int64_t)(int32_t)raw_load_32(place));
			RAW_LOAD(VM_RAW_I64_LOAD32_U, 4U, raw_load_32(place));
			RAW_LOAD(VM_RAW_I64_LOAD, 8U, raw_load_64(place));
			RAW_STORE(VM_RAW_STORE8, 1U, place[0] = (unsigned char)value);
			RAW_STORE(VM_RAW_STORE16, 2U, raw_store_16(place, (uint16_t)value));
			RAW_STORE(VM_RAW_STORE32, 4U, raw_store_32(place, (uint32_t)value));
			RAW_STORE(VM_RAW_STORE64, 8U, raw_store_64(place, value));
			case VM_RAW_MEMORY_SIZE:
				/* In pages. */
				registers[a] = (uint32_t)(memory_bytes / VM_RAW_PAGE_BYTES);
				pc += 1U;
				continue;
			case VM_RAW_MEMORY_COPY:
				/* Both runs wholly in the memory, or nothing is written; they may overlap. */
				second = words[pc + 1U];
				address = (uint32_t)registers[a];
				source = (uint32_t)registers[second & 0xFFFFU];
				length = (uint32_t)registers[second >> 16];
				if (address + length > memory_bytes || source + length > memory_bytes) {
					status = raw_trap(run, instance, pc, VM_RAW_TRAP_MEMORY);
					return status;
				}
				if (length != 0U)
					memmove(memory + address, memory + source, (size_t)length);
				pc += 2U;
				continue;
			case VM_RAW_MEMORY_FILL:
				/* The byte is the low one of the second register's. */
				second = words[pc + 1U];
				address = (uint32_t)registers[a];
				value = registers[second & 0xFFFFU];
				length = (uint32_t)registers[second >> 16];
				if (address + length > memory_bytes) {
					status = raw_trap(run, instance, pc, VM_RAW_TRAP_MEMORY);
					return status;
				}
				if (length != 0U)
					memset(memory + address, (int)(value & 0xFFU), (size_t)length);
				pc += 2U;
				continue;
			case VM_RAW_REF_NULL:
				registers[a] = VM_VALUE_NULL;
				pc += 1U;
				continue;
			case VM_RAW_REF_IS_NULL:
				/* Only null: undefined is a value of JavaScript's, not the null reference. */
				value = registers[words[pc + 1U] & 0xFFFFU];
				registers[a] = 0;
				if (value == VM_VALUE_NULL)
					registers[a] = 1;
				pc += 2U;
				continue;
			case VM_RAW_REF_FUNC:
				/* The function of the number, which the host makes if it is not there; making it may grow the memory. */
				index = words[pc + 1U];
				run->pc = pc;
				status = raw_make(run, instance, index);
				if (status != 0)
					return status;
				registers[a] = instance->functions[index];
				memory = instance->memory->bytes;
				memory_bytes = instance->memory->size;
				pc += 2U;
				continue;
			case VM_RAW_TABLE_GET:
				/* The item at the index, which is in the table. */
				second = words[pc + 1U];
				table = instance->tables[words[pc + 2U]];
				index = (uint32_t)registers[second & 0xFFFFU];
				if (index >= table->count) {
					status = raw_trap(run, instance, pc, VM_RAW_TRAP_TABLE);
					return status;
				}
				registers[second >> 16] = table->items[index];
				pc += 3U;
				continue;
			case VM_RAW_TABLE_SIZE:
				table = instance->tables[words[pc + 1U]];
				registers[a] = table->count;
				pc += 2U;
				continue;
			RAW_UNARY(VM_RAW_F32_ABS, raw_f32_abs((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_NEG, raw_f32_neg((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_CEIL, raw_f32_ceil((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_FLOOR, raw_f32_floor((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_TRUNC, raw_f32_trunc((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_NEAREST, raw_f32_nearest((uint32_t)value));
			RAW_UNARY(VM_RAW_F32_SQRT, raw_f32_sqrt((uint32_t)value));
			RAW_I32_BINARY(VM_RAW_F32_ADD, raw_f32_add(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_SUB, raw_f32_sub(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_MUL, raw_f32_mul(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_DIV, raw_f32_div(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_MIN, raw_f32_min(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_MAX, raw_f32_max(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_COPYSIGN, raw_f32_copysign(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_EQ, raw_f32_eq(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_NE, raw_f32_ne(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_LT, raw_f32_lt(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_GT, raw_f32_gt(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_LE, raw_f32_le(left32, right32));
			RAW_I32_BINARY(VM_RAW_F32_GE, raw_f32_ge(left32, right32));
			RAW_UNARY(VM_RAW_F64_ABS, raw_f64_abs(value));
			RAW_UNARY(VM_RAW_F64_NEG, raw_f64_neg(value));
			RAW_UNARY(VM_RAW_F64_CEIL, raw_f64_ceil(value));
			RAW_UNARY(VM_RAW_F64_FLOOR, raw_f64_floor(value));
			RAW_UNARY(VM_RAW_F64_TRUNC, raw_f64_trunc(value));
			RAW_UNARY(VM_RAW_F64_NEAREST, raw_f64_nearest(value));
			RAW_UNARY(VM_RAW_F64_SQRT, raw_f64_sqrt(value));
			RAW_I64_BINARY(VM_RAW_F64_ADD, raw_f64_add(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_SUB, raw_f64_sub(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_MUL, raw_f64_mul(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_DIV, raw_f64_div(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_MIN, raw_f64_min(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_MAX, raw_f64_max(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_COPYSIGN, raw_f64_copysign(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_EQ, raw_f64_eq(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_NE, raw_f64_ne(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_LT, raw_f64_lt(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_GT, raw_f64_gt(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_LE, raw_f64_le(left64, right64));
			RAW_I64_BINARY(VM_RAW_F64_GE, raw_f64_ge(left64, right64));
			case VM_RAW_I32_TRUNC_F32_S:
			case VM_RAW_I32_TRUNC_F32_U:
			case VM_RAW_I32_TRUNC_F64_S:
			case VM_RAW_I32_TRUNC_F64_U:
			case VM_RAW_I64_TRUNC_F32_S:
			case VM_RAW_I64_TRUNC_F32_U:
			case VM_RAW_I64_TRUNC_F64_S:
			case VM_RAW_I64_TRUNC_F64_U:
			case VM_RAW_I32_TRUNC_SAT_F32_S:
			case VM_RAW_I32_TRUNC_SAT_F32_U:
			case VM_RAW_I32_TRUNC_SAT_F64_S:
			case VM_RAW_I32_TRUNC_SAT_F64_U:
			case VM_RAW_I64_TRUNC_SAT_F32_S:
			case VM_RAW_I64_TRUNC_SAT_F32_U:
			case VM_RAW_I64_TRUNC_SAT_F64_S:
			case VM_RAW_I64_TRUNC_SAT_F64_U:
			case VM_RAW_F32_CONVERT_I32_S:
			case VM_RAW_F32_CONVERT_I32_U:
			case VM_RAW_F32_CONVERT_I64_S:
			case VM_RAW_F32_CONVERT_I64_U:
			case VM_RAW_F32_DEMOTE_F64:
			case VM_RAW_F64_CONVERT_I32_S:
			case VM_RAW_F64_CONVERT_I32_U:
			case VM_RAW_F64_CONVERT_I64_S:
			case VM_RAW_F64_CONVERT_I64_U:
			case VM_RAW_F64_PROMOTE_F32:
				/* A conversion, of which a truncation that does not saturate may trap. */
				value = registers[words[pc + 1U] & 0xFFFFU];
				status = raw_convert(word & 0xFFFFU, value, &quotient);
				if (status != 0) {
					status = raw_trap(run, instance, pc, VM_RAW_TRAP_CONVERSION);
					return status;
				}
				registers[a] = quotient;
				pc += 2U;
				continue;
			default:
				/* An instruction of the host's (the check lets no other in), after which the memory is read again. */
				run->pc = pc;
				operation = word & 0xFFFFU;
				if (operation < VM_RAW_HOST_FIRST || operation >= VM_RAW_OP_COUNT)
					return EINVAL;
				status = instance->host->operation(realm, instance, run->code, &words[pc], registers);
				if (status != 0)
					return status;

				/* A throw that comes back has thrown nothing, and may be the unit's last instruction. */
				if (operation == VM_RAW_THROW || operation == VM_RAW_THROW_REF)
					return EINVAL;

				/* The host may have moved or grown the memory. */
				memory = instance->memory->bytes;
				memory_bytes = instance->memory->size;
				pc += vm_raw_ops[operation].words;
				continue;
			}

			/* A call pushed a frame, a return popped one, or the machine code is to go on. */
			break;
		}
	}
}

/*
 * Pushes the frame of a function of WebAssembly's whose code is compiled and
 * whose shape the caller compared: the header, the number arguments in the
 * first registers, the reference arguments from raw_numbers on and
 * VM_VALUE_NULL in the other reference registers (the other number registers
 * are what the code writes before it reads them).
 *
 * caller is the caller's base plus one (0 for the run's entry frame),
 * return_pc the start of the calling instruction.  The arguments are in a
 * frame's registers or in slots the collector knows.  A stack that does not
 * fit, or commits no more, is a RangeError.  It may collect once the frame is
 * whole.
 */
int
vm_raw_push(
	struct interpreter *run,
	vm_value callee,
	uint32_t caller,
	uint32_t return_pc,
	const uint64_t *numbers,
	const vm_value *references)
{
	struct vm_realm *realm;
	const struct vm_code *code;
	const vm_value undefined = VM_VALUE_UNDEFINED;
	const uint32_t result_register = 0;
	vm_value *frame;
	vm_value *registers;
	uint32_t base;
	uint32_t size;
	uint32_t index;
	uint32_t count;
	uint32_t parameters;
	uint32_t reference_parameters;
	int status;

	/* A frame that does not fit is a stack overflow for the script. */
	realm = run->realm;
	code = vm_function_fixed_part(callee)->code;
	size = FRAME_HEADER + code->register_count;
	if (size > realm->stack_capacity - realm->stack_top) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* Its slots are committed before they are written; a system that commits no more is an overflow too. */
	if (size > realm->stack_committed - realm->stack_top &&
	    vm_realm_stack_commit(realm, realm->stack_top + size) != 0) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* The frame goes on top of the stack: the header, with the count of all parameters. */
	base = realm->stack_top;
	frame = &realm->stack[base];
	realm->stack_top += size;
	parameters = raw_shape_count(code->raw_shape, RAW_PARAMETERS);
	reference_parameters = raw_shape_count(code->raw_shape, RAW_REFERENCES);
	count = parameters + reference_parameters;
	interpreter_frame_header(frame, caller, return_pc, callee, &result_register, 0, &undefined, &count, VM_VALUE_UNDEFINED);

	/* The number arguments. */
	registers = &frame[FRAME_HEADER];
	for (index = 0; index < parameters; index++)
		registers[index] = numbers[index];

	/* The reference registers, which the collector reads: the arguments, then null. */
	if (code->register_count != code->raw_numbers) {
		for (index = 0; index < reference_parameters; index++)
			registers[code->raw_numbers + index] = references[index];
		for (index = code->raw_numbers + reference_parameters; index < code->register_count; index++)
			registers[index] = VM_VALUE_NULL;
	}

	/* The run goes on at the callee's first instruction. */
	run->base = base;
	run->code = (struct vm_code *)code;
	run->pc = 0;

	/* A function's entry, with the frame whole. */
	status = raw_enter(run);
	if (status != 0)
		return status;

	/* Succeeded: the frame is pushed. */
	return 0;
}

/*
 * What a function's entry does once its frame is whole: takes its weight from
 * the unit's budget, a budget run out going to the compilers, and looks for a
 * task asked to end.
 */
static __inline int
raw_enter(
	struct interpreter *run)
{
	struct vm_heap *heap;
	int status;

	/* The unit's budget, where the heap compiles these units. */
	heap = run->realm->heap;
	if (heap->jit.wasm != 0U) {
		run->code->jit_budget -= heap->jit.call_weight;
		if (run->code->jit_budget < 0)
			(void)vm_jit_raw_hot(run, VM_JIT_HOT_CALL, 0);
	}

	/* The look for a task asked to end. */
	status = raw_look(run, heap->agent, 0);
	if (status != 0)
		return status;

	/* Succeeded: the function runs. */
	return 0;
}

/*
 * Puts the frame of a function in the place of the running one, whose
 * registers hold the arguments: numbers and references are the first
 * registers of each run, in the frame.  With no room the running frame is
 * whole and the RangeError is thrown from it.
 */
static int
raw_replace(
	struct interpreter *run,
	vm_value callee,
	uint32_t numbers,
	uint32_t references)
{
	struct vm_realm *realm;
	const struct vm_code *code;
	const vm_value undefined = VM_VALUE_UNDEFINED;
	const uint32_t result_register = 0;
	vm_value *frame;
	vm_value *registers;
	uint32_t caller;
	uint32_t return_pc;
	uint32_t parameters;
	uint32_t reference_parameters;
	uint32_t count;
	uint32_t size;
	uint32_t index;
	int status;

	/* A frame that does not fit is a stack overflow, thrown before the running frame is touched. */
	realm = run->realm;
	code = vm_function_fixed_part(callee)->code;
	size = FRAME_HEADER + code->register_count;
	if (size > realm->stack_capacity - run->base) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}

	/* Its slots are committed before they are written. */
	if (size > realm->stack_committed - run->base) {
		status = vm_realm_stack_commit(realm, run->base + size);
		if (status != 0) {
			status = vm_throw_stack_overflow(realm);
			return status;
		}
	}

	/* What stays of the running frame, where it returns to, and the callee's counts, whose arguments are in it. */
	frame = &realm->stack[run->base];
	caller = (uint32_t)frame[FRAME_CALLER];
	return_pc = (uint32_t)frame[FRAME_RETURN];
	parameters = raw_shape_count(code->raw_shape, RAW_PARAMETERS);
	reference_parameters = raw_shape_count(code->raw_shape, RAW_REFERENCES);
	count = parameters + reference_parameters;

	/*
	 * The arguments move to the first registers of their kinds: the numbers
	 * stay below the running frame's references, and the references go above
	 * the numbers already moved.  Nothing between here and the header may
	 * collect.
	 */
	registers = &frame[FRAME_HEADER];
	memmove(registers, registers + numbers, (size_t)parameters * sizeof(*registers));
	memmove(registers + code->raw_numbers, registers + references, (size_t)reference_parameters * sizeof(*registers));
	for (index = code->raw_numbers + reference_parameters; index < code->register_count; index++)
		registers[index] = VM_VALUE_NULL;

	/* The callee's header over the running one, and its frame's end on top of the stack. */
	interpreter_frame_header(frame, caller, return_pc, callee, &result_register, 0, &undefined, &count, VM_VALUE_UNDEFINED);
	realm->stack_top = run->base + size;
	run->code = (struct vm_code *)code;
	run->pc = 0;

	/* A function's entry, with the frame whole. */
	status = raw_enter(run);
	if (status != 0)
		return status;

	/* Succeeded: the callee runs next. */
	return 0;
}

/*
 * Offers the run's frame to its machine code and runs the instruction the
 * code leaves to the step.  Gives 1 when the run moved, so that the frame is
 * to be read again, with *status what ends the run (0 for none), and 0 when
 * the interpreter runs the frame.
 */
static PORTABLE_NOINLINE int
raw_dispatch(
	struct interpreter *run,
	int *status)
{
	int reported;
	int ran;

	/* No machine code to run: the interpreter's. */
	reported = 0;
	ran = vm_jit_run(run, &reported);
	if (!ran) {
		*status = 0;
		return 0;
	}

	/* An instruction the code leaves to the step is run by itself. */
	if (reported == INTERPRETER_STEP) {
		*status = vm_raw_one(run);
		return 1;
	}

	/* What the code reported. */
	*status = reported;
	return 1;
}

/*
 * Counts a branch backwards against the running unit's budget.  Gives 1 when
 * the run is to go on in the machine code from the target.
 */
static __inline int
raw_back(
	struct interpreter *run,
	uint32_t target)
{
	int result;

	/* The budget lasts. */
	run->code->jit_budget--;
	if (run->code->jit_budget >= 0)
		return 0;

	/* The compilers look at the unit, with the run at the head. */
	run->pc = target;
	result = vm_jit_raw_hot(run, VM_JIT_HOT_LOOP, target);
	if (result != VM_JIT_HOT_REDISPATCH)
		return 0;

	/* Succeeded: the head goes on in the machine code. */
	return 1;
}

/* How many bits of a value are one. */
static __inline uint32_t
raw_count_ones(
	uint64_t value)
{
	/* The sums of pairs, then of nibbles, then of bytes, added by the multiplication. */
	value -= (value >> 1) & 0x5555555555555555ULL;
	value = (value & 0x3333333333333333ULL) + ((value >> 2) & 0x3333333333333333ULL);
	value = (value + (value >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
	return (uint32_t)((value * 0x0101010101010101ULL) >> 56);
}

/* How many zero bits lead a value of a width of bits (the width for zero). */
static __inline uint32_t
raw_count_leading(
	uint64_t value,
	uint32_t width)
{
	uint32_t ones;

	/* Every bit below the highest one is set. */
	value |= value >> 1;
	value |= value >> 2;
	value |= value >> 4;
	value |= value >> 8;
	value |= value >> 16;
	value |= value >> 32;
	ones = raw_count_ones(value);

	/* The rest of the width. */
	return width - ones;
}

/* How many zero bits trail a value of a width of bits (the width for zero). */
static __inline uint32_t
raw_count_trailing(
	uint64_t value,
	uint32_t width)
{
	uint32_t ones;

	/* Zero has no one bit. */
	if (value == 0U)
		return width;

	/* The bits below the lowest one, set. */
	ones = raw_count_ones((value & (0U - value)) - 1U);
	return ones;
}

/* An i32 division or remainder: -1 with the result, or the trap's reason. */
static int
raw_divide32(
	uint32_t operation,
	uint32_t left,
	uint32_t right,
	uint64_t *result)
{
	/* Nothing divides by zero, and a remainder by zero has a reason of its own. */
	if (right == 0U) {
		if (operation == VM_RAW_I32_REM_S || operation == VM_RAW_I32_REM_U)
			return VM_RAW_TRAP_REMAINDER;
		return VM_RAW_TRAP_DIVIDE;
	}

	/* The division of the operation; the most negative number by -1 does not fit, and its remainder is zero. */
	switch (operation) {
	case VM_RAW_I32_DIV_S:
		if (left == 0x80000000U && right == 0xFFFFFFFFU)
			return VM_RAW_TRAP_OVERFLOW;
		*result = (uint32_t)((int32_t)left / (int32_t)right);
		break;
	case VM_RAW_I32_REM_S:
		*result = 0;
		if (right != 0xFFFFFFFFU)
			*result = (uint32_t)((int32_t)left % (int32_t)right);
		break;
	case VM_RAW_I32_DIV_U:
		*result = left / right;
		break;
	default:
		*result = left % right;
		break;
	}

	/* Succeeded: the result is set. */
	return -1;
}

/* An i64 division or remainder: -1 with the result, or the trap's reason. */
static int
raw_divide64(
	uint32_t operation,
	uint64_t left,
	uint64_t right,
	uint64_t *result)
{
	/* Nothing divides by zero, and a remainder by zero has a reason of its own. */
	if (right == 0U) {
		if (operation == VM_RAW_I64_REM_S || operation == VM_RAW_I64_REM_U)
			return VM_RAW_TRAP_REMAINDER;
		return VM_RAW_TRAP_DIVIDE;
	}

	/* The division of the operation; the most negative number by -1 does not fit, and its remainder is zero. */
	switch (operation) {
	case VM_RAW_I64_DIV_S:
		if (left == 0x8000000000000000ULL && right == 0xFFFFFFFFFFFFFFFFULL)
			return VM_RAW_TRAP_OVERFLOW;
		*result = (uint64_t)((int64_t)left / (int64_t)right);
		break;
	case VM_RAW_I64_REM_S:
		*result = 0;
		if (right != 0xFFFFFFFFFFFFFFFFULL)
			*result = (uint64_t)((int64_t)left % (int64_t)right);
		break;
	case VM_RAW_I64_DIV_U:
		*result = left / right;
		break;
	default:
		*result = left % right;
		break;
	}

	/* Succeeded: the result is set. */
	return -1;
}

/* A conversion of the operation: 0 with the result, or -1 for a truncation whose number does not fit. */
static int
raw_convert(
	uint32_t operation,
	uint64_t value,
	uint64_t *result)
{
	uint32_t narrow;
	uint32_t word;
	int status;

	/* The i32 and f32 operands are the low 32 bits; an i32 result stays zero-extended. */
	narrow = (uint32_t)value;
	word = 0;
	status = 0;
	switch (operation) {
	case VM_RAW_I32_TRUNC_F32_S:
		status = raw_f32_to_i32(narrow, 1, 0, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_F32_U:
		status = raw_f32_to_i32(narrow, 0, 0, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_F64_S:
		status = raw_f64_to_i32(value, 1, 0, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_F64_U:
		status = raw_f64_to_i32(value, 0, 0, &word);
		*result = word;
		break;
	case VM_RAW_I64_TRUNC_F32_S:
		status = raw_f32_to_i64(narrow, 1, 0, result);
		break;
	case VM_RAW_I64_TRUNC_F32_U:
		status = raw_f32_to_i64(narrow, 0, 0, result);
		break;
	case VM_RAW_I64_TRUNC_F64_S:
		status = raw_f64_to_i64(value, 1, 0, result);
		break;
	case VM_RAW_I64_TRUNC_F64_U:
		status = raw_f64_to_i64(value, 0, 0, result);
		break;
	case VM_RAW_I32_TRUNC_SAT_F32_S:
		status = raw_f32_to_i32(narrow, 1, 1, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_SAT_F32_U:
		status = raw_f32_to_i32(narrow, 0, 1, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_SAT_F64_S:
		status = raw_f64_to_i32(value, 1, 1, &word);
		*result = word;
		break;
	case VM_RAW_I32_TRUNC_SAT_F64_U:
		status = raw_f64_to_i32(value, 0, 1, &word);
		*result = word;
		break;
	case VM_RAW_I64_TRUNC_SAT_F32_S:
		status = raw_f32_to_i64(narrow, 1, 1, result);
		break;
	case VM_RAW_I64_TRUNC_SAT_F32_U:
		status = raw_f32_to_i64(narrow, 0, 1, result);
		break;
	case VM_RAW_I64_TRUNC_SAT_F64_S:
		status = raw_f64_to_i64(value, 1, 1, result);
		break;
	case VM_RAW_I64_TRUNC_SAT_F64_U:
		status = raw_f64_to_i64(value, 0, 1, result);
		break;
	case VM_RAW_F32_CONVERT_I32_S:
		*result = raw_i32_to_f32(narrow, 1);
		break;
	case VM_RAW_F32_CONVERT_I32_U:
		*result = raw_i32_to_f32(narrow, 0);
		break;
	case VM_RAW_F32_CONVERT_I64_S:
		*result = raw_i64_to_f32(value, 1);
		break;
	case VM_RAW_F32_CONVERT_I64_U:
		*result = raw_i64_to_f32(value, 0);
		break;
	case VM_RAW_F32_DEMOTE_F64:
		*result = raw_f64_demote(value);
		break;
	case VM_RAW_F64_CONVERT_I32_S:
		*result = raw_i32_to_f64(narrow, 1);
		break;
	case VM_RAW_F64_CONVERT_I32_U:
		*result = raw_i32_to_f64(narrow, 0);
		break;
	case VM_RAW_F64_CONVERT_I64_S:
		*result = raw_i64_to_f64(value, 1);
		break;
	case VM_RAW_F64_CONVERT_I64_U:
		*result = raw_i64_to_f64(value, 0);
		break;
	default:
		*result = raw_f32_promote(narrow);
		break;
	}

	/* A truncation that does not fit trapped. */
	if (status != 0)
		return status;

	/* Succeeded: the result is set. */
	return 0;
}

/* Whether this machine keeps the low byte first (the compiler folds it). */
static __inline int
raw_little_endian(
	void)
{
	const uint16_t probe = 1U;

	/* The first byte of the number one. */
	return *(const unsigned char *)&probe;
}

/* The 16 bits at a place, little endian, which need not be aligned. */
static __inline uint16_t
raw_load_16(
	const unsigned char *place)
{
	uint16_t value;
	int little;

	/* The bytes, turned on a machine that keeps the high one first. */
	memcpy(&value, place, sizeof(value));
	little = raw_little_endian();
	if (!little)
		value = (uint16_t)((uint32_t)(value >> 8) | ((uint32_t)value << 8));
	return value;
}

/* The 32 bits at a place, little endian. */
static __inline uint32_t
raw_load_32(
	const unsigned char *place)
{
	uint32_t value;
	int little;

	/* The bytes, turned on a machine that keeps the high one first. */
	memcpy(&value, place, sizeof(value));
	little = raw_little_endian();
	if (!little)
		value = (value >> 24) | ((value >> 8) & 0xFF00U) | ((value << 8) & 0xFF0000U) | (value << 24);
	return value;
}

/* The 64 bits at a place, little endian. */
static __inline uint64_t
raw_load_64(
	const unsigned char *place)
{
	uint64_t low;
	uint64_t high;

	/* The two halves, the low one first. */
	low = raw_load_32(place);
	high = raw_load_32(place + 4);
	return low | (high << 32);
}

/* Puts 16 bits at a place, little endian. */
static __inline void
raw_store_16(
	unsigned char *place,
	uint16_t value)
{
	int little;

	/* Turned on a machine that keeps the high byte first. */
	little = raw_little_endian();
	if (!little)
		value = (uint16_t)((uint32_t)(value >> 8) | ((uint32_t)value << 8));
	memcpy(place, &value, sizeof(value));
}

/* Puts 32 bits at a place, little endian. */
static __inline void
raw_store_32(
	unsigned char *place,
	uint32_t value)
{
	int little;

	/* Turned on a machine that keeps the high byte first. */
	little = raw_little_endian();
	if (!little)
		value = (value >> 24) | ((value >> 8) & 0xFF00U) | ((value << 8) & 0xFF0000U) | (value << 24);
	memcpy(place, &value, sizeof(value));
}

/* Puts 64 bits at a place, little endian. */
static __inline void
raw_store_64(
	unsigned char *place,
	uint64_t value)
{
	/* The two halves, the low one first. */
	raw_store_32(place, (uint32_t)value);
	raw_store_32(place + 4, (uint32_t)(value >> 32));
}

/* One of the four counts of a shape, at the bits field. */
static __inline uint32_t
raw_shape_count(
	uint64_t shape,
	uint32_t field)
{
	/* The 16 bits from field on. */
	return (uint32_t)(shape >> field) & 0xFFFFU;
}

/* At a branch backwards or a function's entry: a task asked to end, or a collection that waits, is looked at with run->pc there. */
static __inline int
raw_look(
	struct interpreter *run,
	struct vm_agent *agent,
	uint32_t pc)
{
	uint32_t asked;
	int status;

	/* The word nobody writes, in the common case. */
	asked = portable_atomic_load(&agent->terminate, PORTABLE_RELAXED);
	if (asked == 0U)
		return 0;

	/* Looks with the frame as it stands. */
	run->pc = pc;
	status = vm_loop_look(run->realm->heap);
	if (status != 0)
		return status;

	/* Succeeded: the code goes on. */
	return 0;
}

/* Has the host throw for a trap at pc; the status the host gives ends the instruction. */
static int
raw_trap(
	struct interpreter *run,
	const struct vm_raw_instance *instance,
	uint32_t pc,
	enum vm_raw_trap reason)
{
	int status;

	/* The place of the trap, then the host's error. */
	run->pc = pc;
	status = instance->host->trap(run->realm, reason);
	if (status == 0)
		return EINVAL;

	/* The host's status. */
	return status;
}

/*
 * The long way of a call: the host fills the function when it is not there
 * and compiles its stub, then the function is read again from the table
 * (a collection moves it).  EINVAL when it is still of another shape than the
 * call's: the translator's fault, which breaks no memory.
 */
static PORTABLE_NOINLINE int
raw_ready(
	struct interpreter *run,
	struct vm_raw_instance *instance,
	uint32_t index,
	uint64_t shape,
	vm_value *callee)
{
	const struct vm_code *code;
	int status;

	/* The host makes a function that is not there yet. */
	status = raw_make(run, instance, index);
	if (status != 0)
		return status;

	/* A stub is compiled by its first call, through the slot of the table, which the collector knows. */
	code = vm_function_fixed_part(instance->functions[index])->code;
	if ((code->flags & VM_CODE_LAZY) != 0U) {
		status = instance->host->ready(run->realm, &instance->functions[index]);
		if (status != 0)
			return status;
	}

	/* The shape must be the call's now. */
	*callee = instance->functions[index];
	code = vm_function_fixed_part(*callee)->code;
	if (code->raw_shape != shape)
		return EINVAL;

	/* Succeeded: the function to run. */
	return 0;
}

/* Has the host fill functions[index] when it is empty. */
static int
raw_make(
	struct interpreter *run,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	int status;

	/* Most functions are there already. */
	if (instance->functions[index] != VM_VALUE_EMPTY)
		return 0;

	/* The host makes it, and must leave one there. */
	status = instance->host->function(run->realm, instance, index);
	if (status != 0)
		return status;
	if (instance->functions[index] == VM_VALUE_EMPTY)
		return EINVAL;

	/* Succeeded: the function is there. */
	return 0;
}

/*
 * The function a call through a table runs: the index must be in the table,
 * the item a function of the type the call names, and a stub is compiled
 * first and read again from the table (a collection moves it).  The trap's
 * status, the host's, or EINVAL for a function of the type and of another
 * shape (the translator's fault).
 */
static int
raw_find_indirect(
	struct interpreter *run,
	struct vm_raw_instance *instance,
	uint32_t pc,
	const struct vm_raw_table *table,
	uint32_t index,
	uint32_t type,
	uint64_t shape,
	vm_value *callee)
{
	const struct vm_code *code;
	vm_value item;
	int status;

	/* The three faults the call traps on, in this order. */
	if (index >= table->count) {
		status = raw_trap(run, instance, pc, VM_RAW_TRAP_TABLE);
		return status;
	}
	item = table->items[index];
	if (item == VM_VALUE_NULL) {
		status = raw_trap(run, instance, pc, VM_RAW_TRAP_NULL);
		return status;
	}
	code = vm_function_fixed_part(item)->code;
	if (code->raw_type != type) {
		status = raw_trap(run, instance, pc, VM_RAW_TRAP_SIGNATURE);
		return status;
	}

	/* A stub of the type is compiled through the table's slot, which the collector knows. */
	if (code->raw_shape != shape && (code->flags & VM_CODE_LAZY) != 0U) {
		status = instance->host->ready(run->realm, &table->items[index]);
		if (status != 0)
			return status;
		item = table->items[index];
		if (item == VM_VALUE_NULL)
			return EINVAL;
		code = vm_function_fixed_part(item)->code;
		if (code->raw_type != type)
			return EINVAL;
	}
	if (code->raw_shape != shape)
		return EINVAL;

	/* Succeeded: the function to run. */
	*callee = item;
	return 0;
}

/*
 * Returns the running frame's results, as many as its unit's shape gives: to
 * C from the run's entry frame (INTERPRETER_DONE), else to the caller's
 * registers that its calling instruction names, the run going on after it (0).
 */
static int
raw_return(
	struct interpreter *run,
	const uint64_t *numbers,
	const uint64_t *references)
{
	struct vm_realm *realm;
	struct vm_code *code;
	const vm_value *frame;
	const uint32_t *words;
	uint64_t *target;
	uint32_t caller;
	uint32_t return_pc;
	uint32_t number_results;
	uint32_t reference_results;
	uint32_t first;
	uint32_t index;

	/* The frame's header and the unit's counts, read before the frame is popped. */
	realm = run->realm;
	frame = &realm->stack[run->base];
	caller = (uint32_t)frame[FRAME_CALLER];
	return_pc = (uint32_t)frame[FRAME_RETURN];
	number_results = raw_shape_count(run->code->raw_shape, RAW_RESULTS);
	reference_results = raw_shape_count(run->code->raw_shape, RAW_REFERENCE_RESULTS);

	/* The entry frame's results go to C, whose arrays the shape says. */
	if (caller == 0U) {
		if (number_results != 0U && run->raw_results.numbers == NULL)
			return EINVAL;
		if (reference_results != 0U && run->raw_results.references == NULL)
			return EINVAL;
		for (index = 0; index < number_results; index++)
			run->raw_results.numbers[index] = numbers[index];
		for (index = 0; index < reference_results; index++)
			run->raw_results.references[index] = references[index];
		realm->stack_top = run->base;
		return INTERPRETER_DONE;
	}

	/* The frame is popped; the caller's must be one of WebAssembly's. */
	realm->stack_top = run->base;
	run->base = caller - 1U;
	code = vm_function_fixed_part(realm->stack[run->base + FRAME_FUNCTION])->code;
	if ((code->flags & VM_CODE_WASM) == 0U)
		return EINVAL;

	/* The calling instruction names the caller's registers, whose counts its shape and the callee's are one. */
	words = &code->words[return_pc];
	target = &realm->stack[run->base + FRAME_HEADER + (words[0] >> 16)];
	for (index = 0; index < number_results; index++)
		target[index] = numbers[index];

	/* Only a wide call has references, from the register in the low half of its fourth word. */
	if (reference_results != 0U) {
		first = words[3] & 0xFFFFU;
		target = &realm->stack[run->base + FRAME_HEADER + first];
		for (index = 0; index < reference_results; index++)
			target[index] = references[index];
	}

	/* The caller goes on after its calling instruction. */
	run->code = code;
	run->pc = return_pc + vm_raw_ops[words[0] & 0xFFFFU].words;

	/* Succeeded: the caller runs next. */
	return 0;
}

/* The length in words of the instruction at offset: 0, or EINVAL for one that is unknown or not whole. */
int
vm_raw_length(
	const struct vm_code *code,
	uint32_t offset,
	uint32_t *length)
{
	uint32_t operation;
	uint32_t left;
	uint64_t whole;

	/* The operation must be one there is. */
	operation = code->words[offset] & 0xFFFFU;
	if (operation >= VM_RAW_OP_COUNT)
		return EINVAL;

	/* The words from here to the end; a fixed length must fit in them. */
	left = code->word_count - offset;
	whole = vm_raw_ops[operation].words;

	/* BR_TABLE says its length in its second word. */
	if (operation == VM_RAW_BR_TABLE) {
		if (left < 2U)
			return EINVAL;
		whole = (uint64_t)code->words[offset + 1U] + 3U;
	}

	/* The whole instruction is inside the code. */
	if (whole > left)
		return EINVAL;

	/* Succeeded: its length. */
	*length = (uint32_t)whole;
	return 0;
}

/* Checks that the shape's counts are few enough and fit the frame's two kinds of registers. */
static int
raw_check_shape(
	const struct vm_code *code)
{
	uint32_t parameters;
	uint32_t results;
	uint32_t references;
	uint32_t reference_results;

	/* The number registers are the first of the frame's. */
	if (code->raw_numbers > code->register_count)
		return EINVAL;

	/* No count is past the most a function has (so no shape is a stub's). */
	parameters = raw_shape_count(code->raw_shape, RAW_PARAMETERS);
	results = raw_shape_count(code->raw_shape, RAW_RESULTS);
	references = raw_shape_count(code->raw_shape, RAW_REFERENCES);
	reference_results = raw_shape_count(code->raw_shape, RAW_REFERENCE_RESULTS);
	if (parameters > VM_RAW_VALUES_MAX || results > VM_RAW_VALUES_MAX)
		return EINVAL;
	if (references > VM_RAW_VALUES_MAX || reference_results > VM_RAW_VALUES_MAX)
		return EINVAL;

	/* The parameters are registers of their kind. */
	if (parameters > code->raw_numbers || references > code->register_count - code->raw_numbers)
		return EINVAL;

	/* Succeeded: the shape fits. */
	return 0;
}

/*
 * Checks the handlers against the marks of the instructions: each as
 * raw_check_handler has it.  EINVAL with the first bad handler's start in
 * *bad_offset, or the number of words when the start is past them.
 */
static int
raw_check_handlers(
	const struct vm_code *code,
	const uint8_t *starts,
	uint32_t *bad_offset)
{
	const struct vm_handler *handler;
	uint32_t index;
	int error;

	/* Each handler in turn. */
	for (index = 0; index < code->handler_count; index++) {
		handler = &code->handlers[index];
		error = raw_check_handler(code, handler, starts);
		if (error == 0)
			continue;

		/* The fault is reported at the range's start, kept inside the code's words. */
		*bad_offset = handler->start;
		if (handler->start > code->word_count)
			*bad_offset = code->word_count;
		return error;
	}

	/* Succeeded: every handler is sound. */
	return 0;
}

/*
 * Checks one handler: a range of whole instructions that is not empty, a
 * place that is an instruction, a register that holds a reference.
 */
static int
raw_check_handler(
	const struct vm_code *code,
	const struct vm_handler *handler,
	const uint8_t *starts)
{
	/* The range is not empty and is inside the code. */
	if (handler->start >= handler->end || handler->end > code->word_count)
		return EINVAL;

	/* It begins and ends at instructions; its end may be the code's. */
	if (starts[handler->start] == 0)
		return EINVAL;
	if (handler->end != code->word_count && starts[handler->end] == 0)
		return EINVAL;

	/* The place is an instruction. */
	if (handler->handler >= code->word_count || starts[handler->handler] == 0)
		return EINVAL;

	/* The register is one the collector reads. */
	if (handler->exception_register < code->raw_numbers || handler->exception_register >= code->register_count)
		return EINVAL;

	/* Succeeded: the handler is sound. */
	return 0;
}

/* Checks the operands of the instruction at offset. */
static int
raw_check_operands(
	const struct vm_code *code,
	const struct vm_raw_instance *instance,
	uint32_t offset,
	const uint8_t *starts)
{
	const struct vm_raw_op_info *info;
	const char *token;
	uint32_t operation;
	uint32_t word;
	uint32_t index;
	int error;

	/* The operation's own check for those the table cannot say. */
	operation = code->words[offset] & 0xFFFFU;
	info = &vm_raw_ops[operation];
	if (info->operands[0] == 'C') {
		error = raw_check_special(code, instance, offset, starts);
		if (error != 0)
			return error;
		return 0;
	}

	/* The register in the first word's high half. */
	token = info->operands;
	error = raw_check_register(code, *token, code->words[offset] >> 16);
	if (error != 0)
		return error;
	token++;

	/* Each further word, by its token. */
	for (index = 1; *token != '\0'; index++) {
		token++;
		word = code->words[offset + index];
		switch (*token) {
		case 'I':
			token++;
			break;
		case 'J':
			error = raw_check_target(code, offset, starts, word);
			token++;
			break;
		case 'G':
			/* A global of numbers has a place for its bits. */
			if (word >= instance->global_count || instance->globals[word] == NULL)
				error = EINVAL;
			token++;
			break;
		case 'H':
			/* A global of references has none. */
			if (word >= instance->global_count || instance->globals[word] != NULL)
				error = EINVAL;
			token++;
			break;
		case 'F':
			if (word >= instance->function_count)
				error = EINVAL;
			token++;
			break;
		case 'T':
			if (word >= instance->table_count)
				error = EINVAL;
			token++;
			break;
		case 'L':
			if (word >= instance->element_count)
				error = EINVAL;
			token++;
			break;
		case 'D':
			if (word >= instance->data_count)
				error = EINVAL;
			token++;
			break;
		case 'X':
			if (word >= instance->tag_count)
				error = EINVAL;
			token++;
			break;
		default:
			/* Two register halves, the low one first. */
			error = raw_check_register(code, token[0], word & 0xFFFFU);
			if (error == 0)
				error = raw_check_register(code, token[1], word >> 16);
			token += 2;
			break;
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the operands are in range. */
	return 0;
}

/* Checks one register half: a register of numbers or of references as the operation says, an unused half zero. */
static int
raw_check_register(
	const struct vm_code *code,
	char kind,
	uint32_t number)
{
	/* The kind the operand's letter says. */
	switch (kind) {
	case '-':
		/* The unused half is zero. */
		if (number != 0U)
			return EINVAL;
		break;
	case 'd':
	case 'r':
		/* A number register, which the collector does not read. */
		if (number >= code->raw_numbers)
			return EINVAL;
		break;
	case 'e':
	case 's':
		/* A reference register, which it does. */
		if (number < code->raw_numbers || number >= code->register_count)
			return EINVAL;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the register is of its kind. */
	return 0;
}

/* Checks a branch: its target is the start of an instruction. */
static int
raw_check_target(
	const struct vm_code *code,
	uint32_t offset,
	const uint8_t *starts,
	uint32_t difference)
{
	uint32_t target;

	/* The difference is signed: the sum wraps back for a branch backwards. */
	target = offset + difference;
	if (target >= code->word_count || starts[target] == 0)
		return EINVAL;

	/* Succeeded: the branch lands on an instruction. */
	return 0;
}

/* Checks that the count registers from first are all from low up to below high; for none, first is not past high. */
static int
raw_check_range(
	uint32_t first,
	uint32_t count,
	uint32_t low,
	uint32_t high)
{
	/* The end of the run is inside (compared wide, so that no sum wraps). */
	if ((uint64_t)first + count > high)
		return EINVAL;

	/* A run of some registers starts at low at the earliest. */
	if (count != 0U && first < low)
		return EINVAL;

	/* Succeeded: the run is in the range. */
	return 0;
}

/* Checks the operations whose operands the table cannot say. */
static int
raw_check_special(
	const struct vm_code *code,
	const struct vm_raw_instance *instance,
	uint32_t offset,
	const uint8_t *starts)
{
	uint32_t operation;
	uint32_t first;
	uint32_t count;
	uint32_t second;
	uint32_t parameters;
	uint32_t results;
	uint32_t index;
	int error;

	/* The operation and the register of the first word. */
	operation = code->words[offset] & 0xFFFFU;
	first = code->words[offset] >> 16;
	error = 0;
	switch (operation) {
	case VM_RAW_ENTER:
		/* It zeroes numbers only. */
		count = code->words[offset + 1U];
		error = raw_check_range(first, count, 0, code->raw_numbers);
		break;
	case VM_RAW_RETURN:
		/* The results of each kind, as many as the unit's shape gives. */
		second = code->words[offset + 1U];
		if ((second >> 16) != 0U)
			return EINVAL;
		results = raw_shape_count(code->raw_shape, RAW_RESULTS);
		error = raw_check_range(first, results, 0, code->raw_numbers);
		if (error != 0)
			return error;
		results = raw_shape_count(code->raw_shape, RAW_REFERENCE_RESULTS);
		error = raw_check_range(second & 0xFFFFU, results, code->raw_numbers, code->register_count);
		break;
	case VM_RAW_BR_TABLE:
		/* The index's register, then each target. */
		if (first >= code->raw_numbers)
			return EINVAL;
		count = code->words[offset + 1U];
		for (index = 0; index <= count; index++) {
			error = raw_check_target(code, offset, starts, code->words[offset + 2U + index]);
			if (error != 0)
				return error;
		}
		break;
	case VM_RAW_CALL:
		/* Numbers only, then the function's number. */
		error = raw_check_call(code, first, code->words[offset + 1U], 0U, 0U);
		if (error == 0 && code->words[offset + 2U] >= instance->function_count)
			error = EINVAL;
		break;
	case VM_RAW_CALL_WIDE:
		/* The references' first register is the fourth word's low half. */
		second = code->words[offset + 3U];
		if ((second >> 16) != 0U)
			return EINVAL;
		error = raw_check_call(code, first, code->words[offset + 1U], code->words[offset + 2U], second & 0xFFFFU);
		if (error == 0 && code->words[offset + 4U] >= instance->function_count)
			error = EINVAL;
		break;
	case VM_RAW_CALL_INDIRECT:
		/* The index's register is the third word's low half; the type is any number, which the call compares. */
		second = code->words[offset + 2U];
		if ((second >> 16) != 0U)
			return EINVAL;
		error = raw_check_call(code, first, code->words[offset + 1U], 0U, 0U);
		if (error == 0)
			error = raw_check_table_call(code, instance, second & 0xFFFFU, code->words[offset + 4U]);
		break;
	case VM_RAW_CALL_INDIRECT_WIDE:
		/* The fourth word has the references' first register and the index's. */
		second = code->words[offset + 3U];
		error = raw_check_call(code, first, code->words[offset + 1U], code->words[offset + 2U], second & 0xFFFFU);
		if (error == 0)
			error = raw_check_table_call(code, instance, second >> 16, code->words[offset + 5U]);
		break;
	case VM_RAW_RETURN_CALL:
	case VM_RAW_RETURN_CALL_WIDE:
	case VM_RAW_RETURN_CALL_INDIRECT:
	case VM_RAW_RETURN_CALL_INDIRECT_WIDE:
		error = raw_check_tail_call(code, instance, offset);
		break;
	case VM_RAW_CALL_HOST:
		/* The unit's own arguments and results, in registers of both kinds that hold the larger. */
		if (first != 0U)
			return EINVAL;
		parameters = raw_shape_count(code->raw_shape, RAW_PARAMETERS);
		results = raw_shape_count(code->raw_shape, RAW_RESULTS);
		if (parameters > code->raw_numbers || results > code->raw_numbers)
			return EINVAL;
		parameters = raw_shape_count(code->raw_shape, RAW_REFERENCES);
		results = raw_shape_count(code->raw_shape, RAW_REFERENCE_RESULTS);
		if (parameters > code->register_count - code->raw_numbers || results > code->register_count - code->raw_numbers)
			return EINVAL;
		break;
	case VM_RAW_THROW:
		/* The numbers and the references the exception takes, then the tag's number. */
		second = code->words[offset + 1U];
		error = raw_check_values(code, first, second, code->words[offset + 2U]);
		if (error == 0 && code->words[offset + 3U] >= instance->tag_count)
			error = EINVAL;
		break;
	case VM_RAW_TAG_TAKE:
		/* The same, with the references' first register and the exception's in the third word. */
		second = code->words[offset + 2U];
		error = raw_check_values(code, first, code->words[offset + 1U], second & 0xFFFFU);
		if (error != 0)
			return error;
		error = raw_check_register(code, 's', second >> 16);
		if (error == 0 && code->words[offset + 3U] >= instance->tag_count)
			error = EINVAL;
		break;
	default:
		return EINVAL;
	}
	if (error != 0)
		return error;

	/* Succeeded: the operands are in range. */
	return 0;
}

/*
 * Checks the two runs of an exception's values: counts' low half numbers from
 * first, its high half references from reference_first, each at most as many
 * as a function has.
 */
static int
raw_check_values(
	const struct vm_code *code,
	uint32_t first,
	uint32_t counts,
	uint32_t reference_first)
{
	uint32_t numbers;
	uint32_t references;
	int error;

	/* The two counts. */
	numbers = counts & 0xFFFFU;
	references = counts >> 16;
	if (numbers > VM_RAW_VALUES_MAX || references > VM_RAW_VALUES_MAX)
		return EINVAL;

	/* Each run is of registers of its kind. */
	error = raw_check_range(first, numbers, 0, code->raw_numbers);
	if (error != 0)
		return error;
	error = raw_check_range(reference_first, references, code->raw_numbers, code->register_count);
	if (error != 0)
		return error;

	/* Succeeded: the runs are whole. */
	return 0;
}

/*
 * Checks a call's two runs: the arguments and results of each kind are
 * registers of that kind, as many as the larger of the two.  numbers and
 * references are the words of the two counts (arguments, then results).
 */
static int
raw_check_call(
	const struct vm_code *code,
	uint32_t first,
	uint32_t numbers,
	uint32_t references,
	uint32_t reference_first)
{
	uint32_t arguments;
	uint32_t results;
	uint32_t count;
	int error;

	/* The numbers. */
	arguments = numbers & 0xFFFFU;
	results = numbers >> 16;
	if (arguments > VM_RAW_VALUES_MAX || results > VM_RAW_VALUES_MAX)
		return EINVAL;
	count = arguments;
	if (results > count)
		count = results;
	error = raw_check_range(first, count, 0, code->raw_numbers);
	if (error != 0)
		return error;

	/* The references. */
	arguments = references & 0xFFFFU;
	results = references >> 16;
	if (arguments > VM_RAW_VALUES_MAX || results > VM_RAW_VALUES_MAX)
		return EINVAL;
	count = arguments;
	if (results > count)
		count = results;
	error = raw_check_range(reference_first, count, code->raw_numbers, code->register_count);
	if (error != 0)
		return error;

	/* Succeeded: the runs are whole. */
	return 0;
}

/* Checks a call through a table: the index is in a number register and the table is the instance's. */
static int
raw_check_table_call(
	const struct vm_code *code,
	const struct vm_raw_instance *instance,
	uint32_t index_register,
	uint32_t table)
{
	/* The index is a number the collector does not read. */
	if (index_register >= code->raw_numbers)
		return EINVAL;
	if (table >= instance->table_count)
		return EINVAL;

	/* Succeeded: the call's table and index are good. */
	return 0;
}

/*
 * Checks a call in the place of a return: the counts of results it names are
 * the unit's own, the arguments are runs of registers of their kinds, and
 * the function, or the index and the table, are good.
 */
static int
raw_check_tail_call(
	const struct vm_code *code,
	const struct vm_raw_instance *instance,
	uint32_t offset)
{
	uint32_t operation;
	uint32_t first;
	uint32_t numbers;
	uint32_t references;
	uint32_t places;
	uint32_t results;
	uint32_t function;
	int error;

	/* The counts, the references' only in a wide call, whose next word names their first register. */
	operation = code->words[offset] & 0xFFFFU;
	first = code->words[offset] >> 16;
	numbers = code->words[offset + 1U];
	references = 0U;
	places = 0U;
	if (operation == VM_RAW_RETURN_CALL_WIDE || operation == VM_RAW_RETURN_CALL_INDIRECT_WIDE) {
		references = code->words[offset + 2U];
		places = code->words[offset + 3U];
	}

	/* The results are the unit's own, which its return would give. */
	results = raw_shape_count(code->raw_shape, RAW_RESULTS);
	if ((numbers >> 16) != results)
		return EINVAL;
	results = raw_shape_count(code->raw_shape, RAW_REFERENCE_RESULTS);
	if ((references >> 16) != results)
		return EINVAL;

	/* The arguments, the only registers the call uses. */
	error = raw_check_call(code, first, numbers & 0xFFFFU, references & 0xFFFFU, places & 0xFFFFU);
	if (error != 0)
		return error;

	/* Through a table: the index's register is the third word's low half, or the fourth's high half. */
	if (operation == VM_RAW_RETURN_CALL_INDIRECT) {
		places = code->words[offset + 2U];
		if ((places >> 16) != 0U)
			return EINVAL;
		error = raw_check_table_call(code, instance, places & 0xFFFFU, code->words[offset + 4U]);
		return error;
	}

	if (operation == VM_RAW_RETURN_CALL_INDIRECT_WIDE) {
		error = raw_check_table_call(code, instance, places >> 16, code->words[offset + 5U]);
		return error;
	}

	/* A direct call's function is the instance's. */
	if ((places >> 16) != 0U)
		return EINVAL;
	function = code->words[offset + 2U];
	if (operation == VM_RAW_RETURN_CALL_WIDE)
		function = code->words[offset + 4U];
	if (function >= instance->function_count)
		return EINVAL;

	/* Succeeded: the call is whole. */
	return 0;
}
