/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code units of WebAssembly: instructions of raw numbers on the same
 * frames as JavaScript's (VM_CODE_WASM), which the loop of raw.c runs while
 * the frame is one of them.
 *
 * An instruction is one to four words (BR_TABLE and COLD say their own
 * length).  The first has the operation in its low half and a register in
 * its high half; the second, where there is one, has two registers, the
 * lower half's first; the rest are whole numbers.  The operations and what
 * each takes are in vm/raw-ops.inc.
 *
 * What the loop does not do itself (a trap, a function that is not ready or
 * not WebAssembly's, an instruction of the host's own) it asks the host of
 * the instance.  The host and the instance are the embedder's: this part
 * knows nothing of modules.
 *
 * The collector looks at none of a frame's registers except its reference
 * registers (struct vm_code's raw_reference_first and raw_reference_count),
 * which always hold values: a reference is always placed there, and no
 * instruction of numbers writes there.  A COLD instruction writes only values
 * there, and a parameter there is given a value by the caller.
 *
 * A code unit of raw numbers is checked when it is made, so the loop does not
 * look at a register number again.  The numbers of the functions and of the
 * globals it may name are not known from the unit alone: whoever makes one
 * writes their counts in source_start (functions) and source_end (globals),
 * the check compares with them, and a frame is only pushed for an instance
 * that has at least as many.
 */

#ifndef KEILAND_BROWSER_VM_RAW_H
#define KEILAND_BROWSER_VM_RAW_H

#include "vm/bytecode.h"
#include "vm/vm.h"

#include <stdint.h>

/* The two 16-bit halves of a word of an instruction. */
#define VM_RAW_WORD(low, high)	((uint32_t)(low) | ((uint32_t)(high) << 16))

/* The words of a CALL: a frame's return pc is that far past its call. */
#define VM_RAW_CALL_WORDS	4U

/* The most registers a frame of raw numbers has, which a 16-bit number names. */
#define VM_RAW_REGISTERS_MAX	65535U

/* The most parameters and results a function has. */
#define VM_RAW_VALUES_MAX	1000U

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
	VM_RAW_TRAP_CONVERSION
};

/* The operations, VM_RAW_<NAME>, from vm/raw-ops.inc; what each takes is there too. */
#define VM_RAW_OPERATION(name, words, operands)	VM_RAW_##name,
enum vm_raw_op {
#include "vm/raw-ops.inc"
	VM_RAW_OP_COUNT
};
#undef VM_RAW_OPERATION

/* What the check and the dump know of an operation: its name, length and operands (vm/raw-ops.inc). */
struct vm_raw_op_info {
	const char *name;
	uint32_t words;
	const char *operands;
};

/* The operations' table (raw.c). */
extern const struct vm_raw_op_info vm_raw_ops[VM_RAW_OP_COUNT];

struct vm_raw_instance;

/*
 * What the loop leaves to the owner of the instance.  Each call may collect;
 * a status that is not 0 ends the run as the loop's own would.
 */
struct vm_raw_host {
	/* Throws for the reason and returns VM_THROWN, or an errno. */
	int (*trap)(struct vm_realm *realm, enum vm_raw_trap reason);
	/* Fills functions[index], with its code ready to run. */
	int (*function)(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
	/*
	 * Runs a COLD instruction, or a CALL of a function whose code is not WebAssembly's: words is the instruction,
	 * registers those of the frame, where the results go.
	 */
	int (*cold)(struct vm_realm *realm, struct vm_raw_instance *instance, const uint32_t *words, uint64_t *registers);
};

/*
 * What a function's code reaches beside its registers: the start of a fixed
 * native body, which the data of every function of the instance refers to.
 * The memory, the tables of the globals and of the functions belong to the
 * host, which traces the functions; the loop reads the memory and its size
 * again after every call of the host and of another function.
 */
struct vm_raw_instance {
#if VM_HEAP_NEW
	struct vm_native native;
#else
	struct vm_cell cell;
	vm_value object;
#endif
	const struct vm_raw_host *host;
	unsigned char *memory;
	uint64_t memory_bytes;
	/* Where each global's 64 bits are (numbers only). */
	uint64_t **globals;
	/* VM_VALUE_EMPTY until the host filled it. */
	vm_value *functions;
	uint32_t global_count;
	uint32_t function_count;
};

/*
 * Checks a unit of WebAssembly's before it is made: 0, or EINVAL with the
 * word offset of the fault in *bad_offset (ENOMEM without memory).
 */
int vm_raw_check(const struct vm_code *code, uint32_t *bad_offset);

/*
 * Calls a function whose code is WebAssembly's.  args are count raw numbers
 * (the memory is the caller's and no cell), as many as its parameters, those
 * of parameters in reference registers being values;
 * results receives as many as its code returns, result_count, and is written
 * only on success.  Returns 0, VM_THROWN, VM_TERMINATED or an errno value
 * (EINVAL for a function that is none, or for counts that are not its own).
 */
int vm_raw_call(struct vm_realm *realm, vm_value function, const uint64_t *args, uint32_t count, uint64_t *results, uint32_t result_count);

/* Runs the instructions from run->pc on while the frame is WebAssembly's (interpreter.c's loop calls it). */
int vm_raw_run(struct interpreter *run);

#endif
