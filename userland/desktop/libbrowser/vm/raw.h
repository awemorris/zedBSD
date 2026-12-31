/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code units of WebAssembly: instructions of raw numbers and of references
 * on the same frames as JavaScript's (VM_CODE_WASM), which the loop of raw.c
 * runs while the frame is one of them.
 *
 * An instruction is one to six words (BR_TABLE says its own length).  The
 * first has the operation in its low half and a register in its high half; the
 * second, where there is one, has two registers, the lower half's first; the
 * rest are whole numbers.  The operations and what each takes are in
 * vm/raw-ops.inc.
 *
 * What the loop does not do itself (a trap, a function that is not ready or
 * whose code is not compiled, an instruction of the host's own) it asks the
 * host of the instance.  The host and the instance are the embedder's: this
 * part knows nothing of modules.
 *
 * The registers of a frame are of two kinds fixed by the unit: the first
 * raw_numbers hold raw numbers, which the collector does not look at; the
 * others hold references (values, null among them), which it does.  Numbers
 * and references are passed apart: a call's arguments and results are a run of
 * number registers and a run of reference registers.
 *
 * A code unit is made only for a function's stub and checked then against the
 * instance the function is of (vm_raw_function_fill), so the loop does not
 * look at a register, function, global, table or segment number again.  The
 * instance's counts are set before a function of it is made and never change.
 * The functions an instance names (functions[]) are functions this file made
 * (vm_raw_function_new) or VM_VALUE_EMPTY.
 *
 * A unit may have handlers (struct vm_handler), which catch what an
 * instruction in their range threw, its calls among them, as JavaScript's do:
 * the first one that covers the instruction puts the thrown value in its
 * reference register and the frame goes on at its place.  A null a script
 * threw is VM_VALUE_EMPTY there.  An error marked as one WebAssembly's code
 * never catches (a trap's, a stack overflow's) passes every handler of these
 * units.  A tag is a number of the instance's, below tag_count.
 */

#ifndef KEILAND_BROWSER_VM_RAW_H
#define KEILAND_BROWSER_VM_RAW_H

#include "vm/bytecode.h"
#include "vm/vm.h"

#include <stdint.h>

/* The two 16-bit halves of a word of an instruction. */
#define VM_RAW_WORD(low, high)	((uint32_t)(low) | ((uint32_t)(high) << 16))

/* The most registers a frame of raw numbers has, which a 16-bit number names. */
#define VM_RAW_REGISTERS_MAX	65535U

/*
 * The most parameters and results a function has of each kind.  A module
 * allows 1,000 values, of which a v128 is two numbers.
 */
#define VM_RAW_VALUES_MAX	2000U

/*
 * What a call takes and gives: parameters and results that are numbers, then
 * those that are references.  Each is at most VM_RAW_VALUES_MAX, so no shape
 * is VM_RAW_SHAPE_NONE, which a stub has.
 */
#define VM_RAW_SHAPE(numbers, number_results, references, reference_results) \
	((uint64_t)(numbers) | ((uint64_t)(number_results) << 16) | \
	 ((uint64_t)(references) << 32) | ((uint64_t)(reference_results) << 48))
#define VM_RAW_SHAPE_NONE	UINT64_MAX

/* The bytes of one page of the memory. */
#define VM_RAW_PAGE_BYTES	65536U

/* Why an instruction cannot go on. */
enum vm_raw_trap {
	VM_RAW_TRAP_UNREACHABLE,
	VM_RAW_TRAP_MEMORY,
	VM_RAW_TRAP_DIVIDE,
	VM_RAW_TRAP_OVERFLOW,
	VM_RAW_TRAP_TABLE,
	VM_RAW_TRAP_SIGNATURE,
	VM_RAW_TRAP_CONVERSION,
	VM_RAW_TRAP_REMAINDER,
	VM_RAW_TRAP_NULL,
	VM_RAW_TRAP_RETHROW_NULL
};

/* The operations, VM_RAW_<NAME>, from vm/raw-ops.inc; what each takes is there too. */
#define VM_RAW_OPERATION(name, words, operands)	VM_RAW_##name,
enum vm_raw_op {
#include "vm/raw-ops.inc"
	VM_RAW_OP_COUNT
};
#undef VM_RAW_OPERATION

/* The first operation of the vector group (vm/raw-vector.c), which ends before the host's. */
#define VM_RAW_VECTOR_FIRST	VM_RAW_V128_MOVE

/* The first operation of the host's group, which every operation after it is of. */
#define VM_RAW_HOST_FIRST	VM_RAW_MEMORY_GROW

/* What the check and the dump know of an operation: its name, length and operands (vm/raw-ops.inc). */
struct vm_raw_op_info {
	const char *name;
	uint32_t words;
	const char *operands;
};

/* The operations' table (raw.c). */
extern const struct vm_raw_op_info vm_raw_ops[VM_RAW_OP_COUNT];

/*
 * A memory.  Its owner changes both fields, and every instance that has it
 * sees that: the loop reads them again after anything that may have grown it.
 * One of no bytes stands for none.
 */
struct vm_raw_memory {
	unsigned char *bytes;
	uint64_t size;
};

/* The memory of an instance that has none (raw.c). */
extern struct vm_raw_memory vm_raw_no_memory;

/*
 * A table: a native body, whose class visits the items.  Each item is
 * VM_VALUE_NULL or a reference; one that a call goes through holds only
 * VM_VALUE_NULL and functions of WebAssembly's, which whoever writes it keeps.
 */
struct vm_raw_table {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
	vm_value object;
#endif
	vm_value *items;
	uint32_t count;
};

/*
 * The arguments or the results of a call from C: numbers, and references in
 * slots the collector knows.  Either is NULL where there are none.
 */
struct vm_raw_values {
	uint64_t *numbers;
	vm_value *references;
};

struct vm_raw_instance;

/*
 * What the loop leaves to the owner of the instance.  Each call may collect;
 * a status that is not 0 ends the run as the loop's own would.
 */
struct vm_raw_host {
	/* Throws for the reason and returns VM_THROWN, or an errno. */
	int (*trap)(struct vm_realm *realm, enum vm_raw_trap reason);
	/* Fills functions[index] with the function, whose code may still be a stub. */
	int (*function)(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
	/* Compiles the stub of a function; the slot stays pinned while it does. */
	int (*ready)(struct vm_realm *realm, const vm_value *function);
	/* Runs one instruction of the host's group (VM_RAW_HOST_FIRST and after) of the running function. */
	int (*operation)(struct vm_realm *realm, struct vm_raw_instance *instance, const struct vm_code *code, const uint32_t *words, uint64_t *registers);
};

/*
 * What a function's code reaches beside its registers: the start of a fixed
 * native body, which the data of every function of the instance refers to.
 * The memory, the globals, the functions and the tables belong to the host,
 * whose class traces the functions and the tables; the loop reads the memory
 * and its size again after every call of the host and of another function.
 * The memory and the places of the globals are set before a function of the
 * instance runs and never change, so the machine code keeps their addresses.
 */
struct vm_raw_instance {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
	vm_value object;
#endif
	const struct vm_raw_host *host;
	/* Never NULL: vm_raw_no_memory for none. */
	struct vm_raw_memory *memory;
	/* Where each global's 64 bits are; NULL at a global of references.  A global of a v128 is two words in a row. */
	uint64_t **globals;
	/* VM_VALUE_EMPTY until the host filled it. */
	vm_value *functions;
	struct vm_raw_table **tables;
	uint32_t global_count;
	uint32_t function_count;
	uint32_t table_count;
	uint32_t element_count;
	uint32_t data_count;
	uint32_t tag_count;
};

/*
 * Makes a function of an instance (a slot the collector knows that holds its
 * body) whose code is a stub of a function type: index is for the host, which
 * reads it from code->lazy_state.
 */
int vm_raw_function_new(struct vm_realm *realm, const vm_value *instance, uint32_t type, uint32_t index, vm_value *result);

/*
 * Gives a stub its code, a model of WebAssembly's checked against the instance
 * the function is of; it never collects.  0, or EINVAL with the word offset of
 * a fault in *bad_offset, or ENOMEM.
 */
int vm_raw_function_fill(struct vm_heap *heap, vm_value function, const struct vm_code *model, uint32_t *bad_offset);

/*
 * Checks a unit of WebAssembly's against an instance: 0, or EINVAL with the
 * word offset of the fault in *bad_offset (ENOMEM without memory).
 */
int vm_raw_check(const struct vm_code *code, const struct vm_raw_instance *instance, uint32_t *bad_offset);

/*
 * Calls a function whose code is WebAssembly's from C, of the shape given
 * (VM_RAW_SHAPE).  arguments holds as many numbers and references as the shape
 * takes, results receives as many as it gives and is written only on success;
 * the references are in slots the collector knows.  Returns 0, VM_THROWN,
 * VM_TERMINATED or an errno value (EINVAL for a function that is none, or
 * whose shape is another).
 */
int vm_raw_call(struct vm_realm *realm, vm_value function, uint64_t shape, struct vm_raw_values arguments, struct vm_raw_values results);

/* Runs the instructions from run->pc on while the frame is WebAssembly's (interpreter.c's loop calls it). */
int vm_raw_run(struct interpreter *run);

/*
 * Runs the one instruction at run->pc as vm_raw_run would: 0 with the run at
 * the next one (in another frame after a call or a return), or what
 * vm_raw_run would have returned.  The machine code calls it for every
 * instruction, and every case of one, that it does not write itself.
 */
int vm_raw_one(struct interpreter *run);

/* The length in words of the instruction at an offset: 0, or EINVAL for one that is unknown or not whole. */
int vm_raw_length(const struct vm_code *code, uint32_t offset, uint32_t *length);

#endif
