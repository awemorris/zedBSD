/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the baseline compiler, shared by its files (baseline.c and
 * baseline-*.c) and the tests.
 *
 * The baseline compiler turns a code unit into machine code one instruction
 * at a time, each from a template, in the order of the bytecode.  The code
 * runs on the interpreter's own frame and holds nothing in a machine
 * register from one instruction to the next but the four the entry sets, so
 * every instruction's head is a place to enter at and to leave from.  An
 * instruction with no template, and a case its template does not take, is run
 * by its own function (vm_jit_op) with its operands as arguments, called from
 * the code, which goes on where its status says: at the next instruction, at
 * the jump's target, or out to the loop.  Only the stress of the tests leaves
 * an instruction to interpreter_step, with run->pc at it.
 *
 * The rules every template keeps:
 *
 * - Its fast path takes a part of the cases interpreter_loop finishes itself
 *   and gives the same value, bit for bit; every other case goes to a cold
 *   path from vm_jit_bl_slow before anything was written to the frame or the
 *   heap, for the instruction's function runs the whole instruction again.
 * - The result is a boxed value in the frame's register; what is written to a
 *   cell has its write barrier.
 * - A C function that may throw, collect or run script is called with
 *   vm_jit_bl_helper, which writes run->pc before it and leaves on a status
 *   that is not 0; one that does none of these with vm_jit_bl_helper_plain.
 *   After the first the values are read from the frame again.
 * - It falls through to the next instruction's head, or jumps to a head.
 *   CALL and RETURN may go on in another unit's code instead (bl->go).
 * - With bl->no_fuse set it jumps to no head but the next instruction's: the
 *   optimizing compiler, which shares the templates, binds only that head and
 *   writes the jumps' own code itself.  A template that would jump to another
 *   head looks at no_fuse (jit_bl_result_ways).  Jumps, conditional jumps,
 *   the steps of a for-in or for-of loop and a loop's head are never given to
 *   it there.
 * - It asks for no cold path that leaves to the step: the values the
 *   optimizing compiler's code keeps out of the frame would be lost.
 * - It writes at most VM_JIT_BL_INSN_MAX bytes.
 * - A conditional branch goes to a label of the same instruction, to a head,
 *   or to a cold path's label; never to the exits themselves, which may be
 *   out of its reach.
 *
 * In mode 2 a unit with a table of type feedback (feedback.h) records what
 * its numbers were: a template writes a byte on each of its paths
 * (baseline-number.c), and an instruction's own function is the one that records.
 * Without the table (modes 0 and 1, or no memory for it) nothing of this is
 * written.
 *
 * The code of one unit jumps into another's on a call and a return
 * (INTERPRETER_AGAIN, or a short function's answer), so every unit's native
 * frame has the same shape: the same registers saved, the same bytes and the
 * same scratch slots.
 */

#ifndef KEILAND_BROWSER_VM_JIT_BASELINE_H
#define KEILAND_BROWSER_VM_JIT_BASELINE_H

#include "vm/bytecode.h"
#include "vm/jit/abi.h"
#include "vm/jit/feedback.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/jit/masm.h"
#include "vm/interpreter-run.h"

#include <stddef.h>
#include <stdint.h>

/* A pcmap entry at an instruction's head: the machine code's offset, shifted, and the marks. */
#define VM_JIT_PC_STEP		0x1U	/* the template only leaves to the step: the step runs it without entering */
#define VM_JIT_PC_SHIFT		2U

/* A call and a return go on in the machine code of the next unit, without going back to the loop. */
#define VM_JIT_BL_DIRECT	1

/*
 * The indices of a unit's constant table: what every unit has, then the
 * unit's own entries from VM_JIT_K_UNIT.  No entry is a cell's address.
 */
#define VM_JIT_K_HEAP		0U	/* struct vm_heap * (its head is the barrier's ranges) */
#define VM_JIT_K_STRING_TYPE	1U	/* &vm_string_type */
#define VM_JIT_K_OBJECT_TYPE	2U	/* &vm_object_type */
#define VM_JIT_K_ARRAY_TYPE	3U	/* &vm_array_type */
#define VM_JIT_K_FUNCTION_TYPE	4U	/* &vm_function_type */
#define VM_JIT_K_ENV_TYPE	5U	/* &vm_env_type */
#define VM_JIT_K_NAN_VALUE	6U	/* VM_VALUE_NAN_BITS + VM_VALUE_DOUBLE_OFFSET */
#define VM_JIT_K_ONE_D		7U	/* 1.0's bits */
#define VM_JIT_K_CONSTANTS	8U	/* code->constants (malloc'd, never replaced once the unit is no stub) */

/* The unit's feedback slots (0 while there is no feedback). */
#define VM_JIT_K_FEEDBACK	9U

/* The first of the unit's own entries. */
#define VM_JIT_K_UNIT		10U

/* The C functions machine code calls, by number: an opcode's own function is its opcode, the others follow. */
#define VM_JIT_C_TRUTH		(VM_OPCODE_COUNT + 0U)	/* vm_to_boolean */
#define VM_JIT_C_STRICT_EQ	(VM_OPCODE_COUNT + 1U)	/* vm_strict_equals */
#define VM_JIT_C_BARRIER	(VM_OPCODE_COUNT + 2U)	/* a cell's write barrier */
#define VM_JIT_C_ENTER		(VM_OPCODE_COUNT + 3U)	/* a unit's entry */
#define VM_JIT_C_TALLY		(VM_OPCODE_COUNT + 4U)	/* the counts of the tests */
#define VM_JIT_C_NOTED		(VM_OPCODE_COUNT + 5U)	/* the instructions' own functions that record, by rank (vm_jit_op_noted) */
#define VM_JIT_C_PROP_GET	(VM_JIT_C_NOTED + VM_JIT_OP_NOTED_COUNT)	/* vm_jit_get_prop (property.h) */
#define VM_JIT_C_PROP_LENGTH	(VM_JIT_C_PROP_GET + 1U)	/* vm_jit_get_length */
#define VM_JIT_C_PROP_PUT	(VM_JIT_C_PROP_GET + 2U)	/* vm_jit_put_prop */
#define VM_JIT_C_PROP_GET_GLOBAL	(VM_JIT_C_PROP_GET + 3U)	/* vm_jit_get_global */
#define VM_JIT_C_PROP_PUT_GLOBAL	(VM_JIT_C_PROP_GET + 4U)	/* vm_jit_put_global */
#define VM_JIT_C_CALL		(VM_JIT_C_PROP_GET + 5U)	/* vm_jit_call */
#define VM_JIT_C_RETURN		(VM_JIT_C_PROP_GET + 6U)	/* vm_jit_return */
#define VM_JIT_C_LEAVE		(VM_JIT_C_PROP_GET + 7U)	/* vm_jit_leave (opt.h) */
#define VM_JIT_C_RAW_NEXT	(VM_JIT_C_LEAVE + 1U)	/* vm_jit_raw_next */
#define VM_JIT_C_RAW_GO		(VM_JIT_C_LEAVE + 2U)	/* vm_jit_raw_go */
#define VM_JIT_C_TYPED		(VM_JIT_C_LEAVE + 3U)	/* the typed operations' functions, in the order of their nodes' ops */
#define VM_JIT_C_COUNT		(VM_JIT_C_TYPED + (uint32_t)(VM_JIT_IR_OP_COUNT - VM_JIT_IR_CHECK_INT32))

/* The most words of a unit of WebAssembly's that is compiled. */
#define VM_JIT_RAW_MAX_WORDS	100000U

/* What a template did with an instruction. */
#define VM_JIT_BL_DONE		0	/* emitted: it falls through to the next instruction or jumps */
#define VM_JIT_BL_STEP		1	/* nothing emitted: the instruction is its function's, or the step's */

/* The kinds of a cold path. */
#define VM_JIT_BL_SLOW_STEP	0U	/* the instruction's function runs it, then the next one */

/*
 * The most bytes one template and one cold path may write, by which the
 * driver knows how far the next instruction can put the cold paths from their
 * branches.  A template that writes more fails the unit (EINVAL).
 */
#define VM_JIT_BL_INSN_MAX	512U
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_SYSV || VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define VM_JIT_BL_SLOW_MAX	96U
#else
#define VM_JIT_BL_SLOW_MAX	128U
#endif

/* The most arguments of an instruction's own function: the run and three of the operands, or two of them in one. */
#define VM_JIT_BL_ARGS_MAX	4U

/*
 * A call's and a return's short functions answer with a code address or a
 * status; a status is less than 1 << VM_JIT_BL_STATUS_BITS in size, which no
 * address of code is.
 */
#define VM_JIT_BL_STATUS_BITS	12U

/* No place is to note that a number's template gave a double. */
#define VM_JIT_NO_FB		UINT32_MAX

/*
 * The entry of a unit's machine code: enters at target, an instruction's
 * machine code, and returns what the dispatcher reports (vm_jit_run).
 */
typedef int (VM_JIT_ABI *vm_jit_entry)(struct interpreter *run, vm_value *registers, const uint64_t *consts, const void *target);

struct vm_jit_opt;

/*
 * One loop's head of a unit's baseline machine code that can jump straight
 * into a version of the optimizing compiler: the head's pc, and the entry of
 * the unit's constant table the head reads, which holds the version
 * (struct vm_jit_opt *) or 0.
 */
struct vm_jit_bl_loop {
	uint32_t pc;
	uint32_t index;
};

/*
 * A unit's baseline machine code and what runs it (malloc'd; struct
 * vm_jit_code's baseline).  It is of one generation of the region: a flush
 * frees it, and a unit compiled again has a new one.
 */
struct vm_jit_baseline {
	unsigned char *code;		/* in the region: the prologue at offset 0 */
	size_t size;			/* the unwind data after the code included */
	uint32_t unwind;		/* where the code ends and its unwind data begin (vm_masm_unwind); 0 when all of it is code */
	vm_jit_entry entry;		/* code as the entry's function */
	uint32_t *pcmap;		/* word_count entries: (offset << VM_JIT_PC_SHIFT) | marks at an instruction's head, 0 elsewhere */
	uint32_t word_count;
	uint64_t *consts;		/* const_count entries */
	uint32_t const_count;
	struct vm_jit_bl_loop *loops;	/* the loops' heads that can be linked to a version (NULL for none) */
	uint32_t loop_count;
	uint8_t sealed;			/* the dispatcher saw the code sealed (it stays so for the unit's generation) */
	/*
	 * Where a call or a return goes on without asking the dispatcher: the
	 * region's generation while this code is sealed and may be entered (0
	 * before), and the same for a call of the function.
	 */
	uint32_t ready;
	uint32_t ready_call;
	uint32_t islands;		/* the cold paths' islands among the instructions (the tests read it) */
	struct vm_masm_site *sites;	/* the calls to link when the code is placed, then NULL */
	uint32_t site_count;
	uint32_t far_calls;		/* and the calls emitted with their function's address */
};

/* A cold path a template asked for and the driver has not written yet. */
struct vm_jit_bl_slow {
	vm_masm_label label;
	uint32_t pc;
	uint32_t kind;			/* VM_JIT_BL_SLOW_* */
	uint32_t at;			/* the offset when its label was made: no branch to it is earlier */
};

/*
 * One compile of a unit.  A failure is kept in the macro assembler
 * (masm.error), which then writes nothing more, so the templates do not look
 * at it.
 */
struct vm_jit_bl {
	struct vm_heap *heap;
	struct vm_code *code;
	const uint32_t *words;
	uint32_t word_count;
	struct vm_masm masm;
	vm_masm_label *heads;		/* word_count entries, VM_MASM_NO_LABEL but at an instruction's head */
	uint32_t *pcmap;
	uint64_t *consts;
	uint32_t const_count;
	uint32_t const_capacity;
	struct vm_jit_bl_loop *loops;	/* the loops' heads that can be linked to a version (NULL for none) */
	uint32_t loop_count;
	uint32_t loop_capacity;
	vm_masm_label exit;		/* leaves with RET as the status */
	vm_masm_label exit_step;	/* leaves to the step */
	vm_masm_label enter;		/* goes on in another unit's code after the run moved */
	vm_masm_label go;		/* goes on where a call's or a return's short function said */
	vm_masm_label exit_ret;		/* the next island's branch to exit (VM_MASM_NO_LABEL while none goes there) */
	uint32_t exit_ret_at;		/* the offset when exit_ret was made: no branch to it is earlier */
	struct vm_jit_bl_slow *slows;	/* the cold paths not yet written */
	uint32_t slow_count;
	uint32_t slow_capacity;
	uint32_t island_reach;		/* how far from a branch its cold path may be */
	uint32_t islands;		/* the islands written among the instructions */
	uint32_t stress;		/* config.stress_exit (0 off) and its seed */
	uint32_t stress_seed;
	uint32_t unwind;		/* vm_masm_unwind's, once the code is written */
	uint8_t no_fuse;		/* a comparison does not jump on through the conditional jump after it (the optimizing compiler's) */
	uint8_t raw;			/* a unit of WebAssembly's: its words are vm/raw-ops.inc's */
	const struct vm_raw_instance *instance;	/* the raw unit's, while it is compiled: only addresses that never change are taken from it */
	uint32_t raw_memory;		/* the constant table's entry of its memory (0 until one is asked for) */
	const struct vm_jit_feedback *feedback;	/* the unit's table to record into, or NULL when the code records nothing */
};

/* The compiler (baseline.c). */
int vm_jit_baseline_compile(struct vm_heap *heap, struct vm_code *code, unsigned char **bytes, size_t *size, struct vm_jit_baseline **baseline);

/*
 * Links the head of the loop at pc of the unit's baseline code to a version
 * (NULL unlinks it); a unit with no linkable head at pc, or no baseline code,
 * is left alone (baseline.c).
 */
void vm_jit_baseline_link(struct vm_jit_baseline *baseline, uint32_t pc, const struct vm_jit_opt *version);

/* What the tests and the tools see of the machine code (jit-observe.c). */
void vm_jit_observe_placed(struct vm_heap *heap, const struct vm_code *code, const struct vm_jit_baseline *baseline);
void vm_jit_observe_step(struct vm_heap *heap, uint32_t opcode);
void VM_JIT_ABI vm_jit_observe_inside(struct interpreter *run);

/*
 * The parts of a compile that the optimizing compiler shares (baseline.c).
 * vm_jit_bl_refused tells whether the compiler never takes a unit (0 when it
 * may).  vm_jit_bl_begin makes the tables, the labels at the instructions'
 * heads and the exits' labels (on a failure the caller releases what was
 * made), and vm_jit_bl_release gives back what a compile still holds.
 * vm_jit_bl_template writes one instruction by its template, with no label at
 * its head, no stress, no entry of the map and no island: VM_JIT_BL_STEP says
 * that nothing was written and the instruction is its function's.
 * vm_jit_bl_force_island is called before each thing of at most
 * VM_JIT_BL_INSN_MAX bytes is written, and vm_jit_bl_flush_slows writes the
 * cold paths that wait.  vm_jit_bl_emit_enter writes the way into another
 * unit (baseline.c).  vm_jit_bl_callee gives the address of the C function
 * that machine code calls by its number.
 * vm_jit_bl_length gives the length in words of the instruction at a head, of
 * either kind of unit.
 */
int vm_jit_bl_refused(const struct vm_heap *heap, const struct vm_code *code);
int vm_jit_bl_begin(struct vm_jit_bl *bl, struct vm_heap *heap, struct vm_code *code);
void vm_jit_bl_release(struct vm_jit_bl *bl);
int vm_jit_bl_template(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
void vm_jit_bl_force_island(struct vm_jit_bl *bl);
void vm_jit_bl_flush_slows(struct vm_jit_bl *bl);
void vm_jit_bl_emit_enter(struct vm_jit_bl *bl, uint32_t slots, vm_masm_label bare);
uint64_t vm_jit_bl_callee(uint32_t number);
uint32_t vm_jit_bl_length(const struct vm_jit_bl *bl, uint32_t pc);

/* What the templates share (baseline.c). */

/* Calls a C function that may throw, collect or run script: run->pc is the instruction's before it, and a status other than 0 leaves the machine code. */
void vm_jit_bl_helper(struct vm_jit_bl *bl, uint32_t pc, uint32_t index, uint32_t count, const struct vm_masm_arg *args);
/* Calls a C function that does none of these; its result is in RET. */
void vm_jit_bl_helper_plain(struct vm_jit_bl *bl, uint32_t index, uint32_t count, const struct vm_masm_arg *args);
/* Has the instruction at pc run by its own function. */
void vm_jit_bl_step(struct vm_jit_bl *bl, uint32_t pc);
/* A cold path that has the instruction at pc run by its own function and goes on at the next one. */
vm_masm_label vm_jit_bl_slow(struct vm_jit_bl *bl, uint32_t pc);
/* The label that leaves with RET as the status: one of each island. */
vm_masm_label vm_jit_bl_exit_ret(struct vm_jit_bl *bl);
uint32_t vm_jit_bl_const(struct vm_jit_bl *bl, uint64_t value);
void vm_jit_bl_set_pc(struct vm_jit_bl *bl, uint32_t pc);
void vm_jit_bl_load(struct vm_jit_bl *bl, enum vm_masm_reg dst, uint32_t index);
void vm_jit_bl_store(struct vm_jit_bl *bl, enum vm_masm_reg src, uint32_t index);
/* Reads the unit's constant at index into dst when the code runs. */
void vm_jit_bl_load_constant(struct vm_jit_bl *bl, enum vm_masm_reg dst, uint32_t index);
/* Goes to stop when the running task is asked to end; T0 is lost. */
void vm_jit_bl_branch_terminate(struct vm_jit_bl *bl, vm_masm_label stop);
void vm_jit_bl_box_int32(struct vm_jit_bl *bl, enum vm_masm_reg dst, enum vm_masm_reg src);
void vm_jit_bl_box_double(struct vm_jit_bl *bl, enum vm_masm_reg dst, enum vm_masm_freg src);
void vm_jit_bl_unbox_double(struct vm_jit_bl *bl, enum vm_masm_freg dst, enum vm_masm_reg value, enum vm_masm_reg scratch);
void vm_jit_bl_is_cell(struct vm_jit_bl *bl, enum vm_masm_reg value, enum vm_masm_reg scratch, vm_masm_label not_cell);

/* The templates of moves, constants, jumps and loop heads (baseline-control.c). */
int vm_jit_bl_control(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);

/* The templates of numbers, comparisons and a value's truth (baseline-number.c). */
int vm_jit_bl_number(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
void vm_jit_bl_truth(struct vm_jit_bl *bl, vm_masm_label is_true, vm_masm_label is_false);

/*
 * The call and the return of the machine code (call.c): the code to go on in,
 * with the frame's registers in out[0] and its constant table in out[1], or a
 * status.
 */
const void *VM_JIT_ABI vm_jit_call(struct interpreter *run, uint64_t *out, const uint32_t *op);
const void *VM_JIT_ABI vm_jit_return(struct interpreter *run, uint64_t *out, const uint32_t *op);

/*
 * The units of WebAssembly's (baseline-raw.c).  vm_jit_raw_template writes one
 * instruction: VM_JIT_BL_DONE, or VM_JIT_BL_STEP with nothing written.
 * vm_jit_raw_step has the instruction run by the interpreter's own code, and
 * vm_jit_raw_ends tells whether nothing falls through to the next one.
 */
int vm_jit_raw_template(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);
void vm_jit_raw_step(struct vm_jit_bl *bl, uint32_t pc);
int vm_jit_raw_ends(uint32_t operation);

/* The templates of the memory's instructions and of the globals (baseline-raw-memory.c): as vm_jit_raw_template. */
int vm_jit_raw_memory(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);

/* The templates of the integer multiplications, divisions, rotations and i64 shifts (baseline-raw-number.c): as vm_jit_raw_template. */
int vm_jit_raw_number(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);

/* The templates of floating point's operations (baseline-raw-float.c): as vm_jit_raw_template. */
int vm_jit_raw_float(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);

/* The C functions their machine code calls: the instruction at run->pc, which goes on at the next one, or wherever the run is then (INTERPRETER_AGAIN). */
int VM_JIT_ABI vm_jit_raw_next(struct interpreter *run);
int VM_JIT_ABI vm_jit_raw_go(struct interpreter *run);

/* The templates of named properties (baseline-property.c). */
int vm_jit_bl_property(struct vm_jit_bl *bl, uint32_t pc, const uint32_t *op);

#endif
