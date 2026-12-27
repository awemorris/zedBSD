/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the values of a specialized graph are held when it becomes machine
 * code, and the plan of everything that moves them (opt-slots.c).
 *
 * A BOXED value, which may be a cell, has one home: the registers of the
 * bytecode in the VM's frame.  It is never held in the native frame or in a
 * machine register from one node to another.  A typed value (an int32, a
 * double or a truth) has a slot of the native frame, shared with other typed
 * values whose lives do not meet.  A constant (undefined, empty, an int32, a
 * constant of the unit) has no home: it is made where it is used.
 *
 * The plan says, for each node, where its operands are read from, what is
 * converted and moved into the frame before it, and how the frame is made
 * whole when it leaves (its exit record); and, for each edge, what is copied
 * into the typed phis it comes to.  Whoever writes the machine code emits
 * the plan and decides nothing again.  Code that leaves calls vm_jit_leave
 * (opt-leave.c), the one place that puts its values back into the frame.
 *
 * When a version is made of a unit, where the dispatcher enters it and what
 * its exits do to it are opt-run.c's: rows of the instructions that were hot
 * (vm_jit_versions), and each version's machine code, kept as long as the
 * code of the region it was made in.
 *
 * The plan follows what each register of the frame holds, node after node.
 * The frame is written only as said here, and the code must keep to it:
 * - At a block's start, a register alive there holds its phi when it has one
 *   of a boxed kind, nothing known when its phi is typed, else the value
 *   every predecessor's end has for it when they agree and it is boxed (a
 *   constant is), else nothing known.  On the block on the edge a for-in or
 *   for-of loop goes on, the loop's result register holds nothing known: the
 *   loop's function wrote it.
 * - An ENTRY node's register holds it.
 * - Before an instruction done generically, a call, a construction, a for-in
 *   or for-of step, a return or a throw, the frame holds what the node reads,
 *   the boxed and constant values of its state and, when it may go on in a
 *   new frame (FRAME), every value of its state.
 * - Before a block's last node the frame also holds the values alive at the
 *   block's end: the boxed and constant ones, and the typed ones a successor
 *   takes in a boxed phi.
 * - After an instruction done generically, a call or a construction, its
 *   second result register holds the second result and then its result
 *   register the result.  Its function writes no other register of the frame:
 *   scripts it runs have their own frames, and a collector changes addresses
 *   in place, so the values stay the same.  A function that fails may have
 *   written the second result already.  A unit with handlers is not optimized
 *   now; when it is, a handler's entry must take that register as not known.
 * - A for-in or for-of step writes its result register only on the way on.
 * - A typed operation, a loop's head, a jump and the constants' nodes write
 *   no register of the frame (a MOV is no node at all).
 */

#ifndef KEILAND_BROWSER_VM_JIT_OPT_H
#define KEILAND_BROWSER_VM_JIT_OPT_H

#include "vm/jit/abi.h"
#include "vm/jit/baseline.h"
#include "vm/jit/ir.h"
#include "vm/jit/jit.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

struct interpreter;
struct vm_masm_site;

/* The most local slots a version has: the reach of a one-instruction load on riscv64. */
#define VM_JIT_OPT_SLOTS_MAX	240U

/* No slot, no exit. */
#define VM_JIT_OPT_NONE		UINT32_MAX

/* An exit record can be forced: vm_jit_opt_exit has the field forced. */
#define VM_JIT_OPT_FORCIBLE	1

/* The most instructions of one unit that are counted, given a version or refused (vm_jit_versions). */
#define VM_JIT_OPT_ENTRIES_MAX	8U

/* The times a version that exits too often is made again, and the times one is for the stress. */
#define VM_JIT_OPT_REBUILDS_MAX		3U
#define VM_JIT_OPT_STRESS_BUILDS_MAX	8U

/* The doublings of the wait of a row whose versions find no memory or no place. */
#define VM_JIT_OPT_SHORTAGES_MAX	6U

/* Where a value is read from or written to. */
enum vm_jit_opt_place_kind {
	VM_JIT_OPT_PLACE_REGISTER,	/* where: a register of the frame */
	VM_JIT_OPT_PLACE_SLOT,		/* where: a local slot of the native frame */
	VM_JIT_OPT_PLACE_SCRATCH,	/* the one machine register a cycle of moves is broken with */
	VM_JIT_OPT_PLACE_BITS,		/* bits: an immediate (a value that is no cell, or a typed slot's bits) */
	VM_JIT_OPT_PLACE_POOL		/* where: a constant of the unit, read when the code runs */
};

/* One place. */
struct vm_jit_opt_place {
	uint32_t kind;		/* VM_JIT_OPT_PLACE_* */
	uint32_t where;
	uint64_t bits;
};

/*
 * One copy of 64 bits.  The moves of a list are done in their order; none of
 * them calls a function, so the scratch register may hold a value of the
 * frame between two of them.
 */
struct vm_jit_opt_move {
	struct vm_jit_opt_place to;
	struct vm_jit_opt_place from;
};

/*
 * A call of a typed operation's function (BOX_INT32, BOX_BOOL, BOX_DOUBLE or
 * INT32_TO_DOUBLE) that turns a local slot's value into a temporary slot.
 * The conversions of a list are all done before its moves, so no function is
 * called while a move is under way.
 */
struct vm_jit_opt_convert {
	uint32_t operation;	/* the typed operation's enum vm_jit_ir_op */
	uint32_t from;		/* the slot it reads */
	uint32_t to;		/* the temporary slot it writes */
};

/* What is written before a node, or on an edge: the conversions, then the moves, both in their order. */
struct vm_jit_opt_writes {
	uint32_t first_convert;		/* in the plan's converts */
	uint32_t convert_count;
	uint32_t first_move;		/* in the plan's moves */
	uint32_t move_count;
};

/*
 * What is done at one node.  A typed operation reads its operands from the
 * places of its operands and writes its result into its slot.  A conditional
 * jump has one operand: a slot holding its truth, or a boxed value (a
 * register or a constant), whose truth the code takes into the truth slot
 * before it does the writes and then branches on.
 */
struct vm_jit_opt_node {
	struct vm_jit_opt_writes writes;	/* before the node, after a jump's truth */
	uint32_t first_operand;			/* in the plan's operands */
	uint32_t operand_count;
	uint32_t exit;				/* its exit record, VM_JIT_OPT_NONE for none */
};

/* What is written on a block's edges, by successor. */
struct vm_jit_opt_block {
	struct vm_jit_opt_writes edges[2];
};

/* How a register's value is made when the code leaves. */
enum vm_jit_opt_from {
	VM_JIT_OPT_FROM_INT32,		/* a local slot holding an int32 (where: the slot) */
	VM_JIT_OPT_FROM_DOUBLE,		/* a local slot holding a double */
	VM_JIT_OPT_FROM_BOOL,		/* a local slot holding a truth */
	VM_JIT_OPT_FROM_REGISTER,	/* another register of the frame (where: it) */
	VM_JIT_OPT_FROM_CONSTANT_INT32,	/* an int32 constant (where: its bits) */
	VM_JIT_OPT_FROM_POOL,		/* a constant of the unit (where: its index) */
	VM_JIT_OPT_FROM_UNDEFINED,
	VM_JIT_OPT_FROM_EMPTY
};

/* One register an exit writes, and where its value comes from. */
struct vm_jit_opt_value {
	uint32_t reg;
	uint32_t kind;		/* VM_JIT_OPT_FROM_* */
	uint32_t where;
};

/* Why the code leaves at an exit. */
enum vm_jit_opt_why {
	VM_JIT_OPT_WHY_OPERATION,	/* a typed operation that would not take its operands */
	VM_JIT_OPT_WHY_LOOP,		/* a loop's head asked to end; not a failure of the code */
	VM_JIT_OPT_WHY_STRESS		/* an operation the stress of the versions forced (BROWSER_JIT_STRESS_EXIT; opt-run.c); one the tests force keeps its reason */
};

/*
 * One exit record: the instruction the interpreter goes on at, and the
 * registers written before it does, those whose frame does not already hold
 * their value.  All the values are read before any is written, so a record
 * may exchange registers.
 *
 * A record marked forced is always taken: its node's conditional branch to it
 * is an unconditional one.  The plan is made with none; whoever makes a
 * version may mark any of them before it lowers the plan.
 */
struct vm_jit_opt_exit {
	uint32_t pc;
	uint32_t first;		/* in the plan's values */
	uint32_t count;
	uint8_t why;		/* VM_JIT_OPT_WHY_* */
	uint8_t forced;		/* 1 when the code always takes it */
	uint8_t note;		/* VM_JIT_TYPED_NOTE_*: what the type feedback of pc gets */
	uint8_t seen;		/* BROWSER_JIT_VERIFY_IR: what the record of pc had when the version was made */
};

/*
 * The plan of one graph.  slot, nodes and blocks are by the graph's ids; the
 * vectors hold what they name.  The slots are the values' first
 * (value_slots), then the conversions' temporaries (temp_slots), then the
 * truth of a conditional jump.
 *
 * A node's result never takes the slot of one of its own operands, though the
 * operand is used no more.  Giving it that slot would be right only as long
 * as all three of these hold: a typed operation's function writes its result
 * only when it does not leave, the code reads every operand before it writes
 * the result, and a node's exit record does not read its result.
 */
struct vm_jit_opt_plan {
	uint32_t node_count;
	uint32_t block_count;
	uint32_t value_slots;
	uint32_t temp_slots;
	uint32_t truth_slot;
	uint32_t slot_count;
	uint32_t *slot;				/* by node: its value's slot, VM_JIT_OPT_NONE for one with none */
	struct vm_jit_opt_node *nodes;		/* by node */
	struct vm_jit_opt_block *blocks;	/* by block */
	struct wb_vector converts;		/* struct vm_jit_opt_convert */
	struct wb_vector moves;			/* struct vm_jit_opt_move */
	struct wb_vector operands;		/* struct vm_jit_opt_place */
	struct wb_vector exits;			/* struct vm_jit_opt_exit */
	struct wb_vector values;		/* struct vm_jit_opt_value */
};

/*
 * Makes the plan of a specialized graph (opt-slots.c).  Returns 0, ENOMEM,
 * ENOTSUP for a unit the optimizing compiler does not take (vm_jit_ir_refusal
 * gives a reason, such as handlers, a generator or an async function), E2BIG
 * when it needs more slots than VM_JIT_OPT_SLOTS_MAX (the entry is not
 * optimized), or EINVAL for a graph not specialized or one a boxed value has
 * no home in.  After a failure the plan holds nothing and needs no release.
 */
int vm_jit_opt_plan_make(struct vm_jit_opt_plan *plan, const struct vm_jit_ir *graph);
void vm_jit_opt_plan_release(struct vm_jit_opt_plan *plan);

/*
 * Puts copies that are to happen at once into an order that does the same one
 * at a time: each place is read before it is written over, and a cycle is
 * broken with the scratch register.  The places written are all different,
 * which the caller sees to; ordered has room for twice the copies.  Returns
 * 0, ENOMEM, or EINVAL for a write of a place that is no register or slot.
 */
int vm_jit_opt_copies(const struct vm_jit_opt_move *wanted, uint32_t count, struct vm_jit_opt_move *ordered, uint32_t *ordered_count);

/*
 * What vm_jit_leave reads of a version of a unit: its exit records, the
 * values they name, and room for the values of the record with the most.
 * The tables are the version's own and do not change once it is made; the
 * room is written by each exit and holds nothing between two, so a version is
 * run by one thread at a time.
 *
 * work has room for work_count values, which is the largest count of all the
 * exit records.  Whoever makes a version checks this once, and that every
 * exit the code names is below exit_count: vm_jit_leave checks them by assert
 * alone.
 *
 * The rest is what opt-run.c keeps of a version that is placed; a version that
 * is only lowered has none of it.
 */
struct vm_jit_opt {
	struct vm_jit_opt_exit *exits;
	uint32_t exit_count;
	struct vm_jit_opt_value *values;
	uint32_t value_count;
	vm_value *work;
	uint32_t work_count;
	uint32_t slots;			/* the local slots the code takes on the native stack */
	unsigned char *code;		/* in the region: the prologue at offset 0 */
	size_t size;			/* the unwind data after the code included */
	uint32_t entry;			/* the offset where the version's frame is made */
	uint32_t unwind;		/* where the code ends and its unwind data begin (vm_masm_unwind) */
	vm_jit_entry enter;		/* code as the entry's function */
	const void *target;		/* where the version's frame is made: code + entry */
	uint64_t *consts;		/* the table the code reads (vm_jit_opt_free frees it) */
	uint32_t pc;			/* the instruction it is entered at */
	uint32_t deopts;		/* the exits of operations that would not take their operands */
	uint32_t stress_deopts;		/* and those the stress forced */
	uint8_t stress;			/* the stress forced some of its exits */
	uint8_t sealed;			/* the dispatcher saw the code sealed */
	uint8_t linked;			/* the code goes into it by itself: a loop's head jumps, or a call's entrance does */
	struct vm_jit_opt *next;	/* the unit's versions (vm_jit_versions' all) */
};

/* The state of a row of one instruction of a unit. */
enum vm_jit_opt_row_state {
	VM_JIT_OPT_COUNTING,		/* its hots are counted until a version is made */
	VM_JIT_OPT_READY,		/* it has a version to enter (which may wait for its seal) */
	VM_JIT_OPT_REFUSED		/* no version is made for it again */
};

/* One instruction of a unit that was hot: a function's first one or a loop's head. */
struct vm_jit_opt_entry {
	uint32_t pc;
	uint8_t state;			/* VM_JIT_OPT_COUNTING and the like */
	uint8_t rebuilds;		/* times it was made again for its exits */
	uint8_t stress_builds;		/* and for the stress */
	uint8_t shortages;		/* compiles in a row that found no memory or no place */
	uint8_t plain;			/* its versions are made without types, the rebuilds being spent */
	int64_t left;			/* VM_JIT_OPT_COUNTING: what is still to be counted before its compile */
	struct vm_jit_opt *version;	/* VM_JIT_OPT_READY: the one that is entered */
};

/*
 * The optimizing compiler's part of a code unit (malloc'd; struct
 * vm_jit_code's versions).  A version given up is only taken out of its row:
 * a frame outside may still run in it, so every version stays on all until the
 * region's code goes (vm_jit_opt_dropped) or the unit dies.
 */
struct vm_jit_versions {
	uint32_t count;			/* the rows of entries in use */
	int32_t given;			/* the budget the unit was given last */
	struct vm_jit_opt_entry entries[VM_JIT_OPT_ENTRIES_MAX];	/* the instructions that were hot, in the order they came */
	struct vm_jit_opt *all;		/* every version made of the region's generation */
	struct vm_jit_opt *called;	/* the sealed version of the first instruction, which a call's entrance goes into, or NULL */
};

/* The numbers the states' steps go by (vm_jit_opt_rules_make). */
struct vm_jit_opt_rules {
	int64_t base;			/* BROWSER_JIT_OPT times the loop weight, at most INT32_MAX - 1 */
	int32_t weight;			/* what a function's entry takes from a budget */
	uint32_t deopt_max;		/* BROWSER_JIT_DEOPT_MAX */
	int stressed;			/* BROWSER_JIT_STRESS_EXIT is on: no loop's head is linked to a version */
};

/* How the making of a version ended (vm_jit_opt_built). */
enum vm_jit_opt_built_how {
	VM_JIT_OPT_BUILT,		/* a version is placed */
	VM_JIT_OPT_BUILT_UNIT,		/* the unit's code is not one the compiler takes */
	VM_JIT_OPT_BUILT_SIZE,		/* the graph of this instruction is too large */
	VM_JIT_OPT_BUILT_BUG,		/* something that is not to happen */
	VM_JIT_OPT_BUILT_SHORT,		/* no memory or no place now */
	VM_JIT_OPT_BUILT_OFF		/* the region failed: the compilers are off */
};

/* What an exit of a version did to it (vm_jit_opt_exited). */
enum vm_jit_opt_outcome {
	VM_JIT_OPT_EXIT_LOOP,		/* a loop's head asked to end: nothing is counted */
	VM_JIT_OPT_EXIT_TEST,		/* a test forced it: counted nowhere */
	VM_JIT_OPT_EXIT_OLD,		/* a version its row no longer enters: the statistics alone */
	VM_JIT_OPT_EXIT_COUNTED,	/* counted in the version */
	VM_JIT_OPT_EXIT_REBUILD,	/* the version is given up and its instruction counted again */
	VM_JIT_OPT_EXIT_REFUSED		/* the version without types is given up too and no other is made */
};

/*
 * The steps of the states of a unit's versions, which write no machine code
 * and read no heap (opt-run.c).  vm_jit_opt_count counts a hot of the
 * instruction at pc (why: VM_JIT_HOT_*) and gives the row whose version is to
 * be made now, or NULL; vm_jit_opt_built takes what its making gave, and the
 * unit's flags; vm_jit_opt_exited takes an exit of a version;
 * vm_jit_opt_budget gives the unit's budget, which is at least 1;
 * vm_jit_opt_dropped frees every version and counts their rows again, and
 * vm_jit_opt_versions_free frees them and versions.
 */
void vm_jit_opt_rules_make(struct vm_jit_opt_rules *rules, const struct vm_jit_heap *jit);
struct vm_jit_opt_entry *vm_jit_opt_find(struct vm_jit_versions *versions, uint32_t pc);
struct vm_jit_opt_entry *vm_jit_opt_count(const struct vm_jit_opt_rules *rules, struct vm_jit_versions *versions, uint32_t pc, unsigned why);
void vm_jit_opt_built(const struct vm_jit_opt_rules *rules, struct vm_jit_opt_entry *row, uint32_t *flags, int how, struct vm_jit_opt *version);
int vm_jit_opt_exited(const struct vm_jit_opt_rules *rules, struct vm_jit_versions *versions, struct vm_jit_opt *version,
		      const struct vm_jit_opt_exit *record);
int32_t vm_jit_opt_budget(const struct vm_jit_opt_rules *rules, const struct vm_jit_versions *versions, uint32_t flags, uint32_t mode);
void vm_jit_opt_dropped(const struct vm_jit_opt_rules *rules, struct vm_jit_versions *versions);
void vm_jit_opt_versions_free(struct vm_jit_versions *versions);

/*
 * The engine's part (opt-run.c): a hot of a unit whose baseline code may run
 * (vm_jit_opt_hot, for the baseline compiler), the version the dispatcher
 * enters at pc or NULL (vm_jit_opt_entered), and an exit of a version
 * (vm_jit_opt_left, for vm_jit_leave: it frees nothing and makes nothing).
 */
void vm_jit_opt_hot(struct vm_heap *heap, struct vm_code *code, struct vm_jit_code *state, unsigned why, uint32_t pc);
struct vm_jit_opt *vm_jit_opt_entered(const struct vm_jit_region *region, const struct vm_jit_versions *versions, uint32_t pc);
void vm_jit_opt_left(struct interpreter *run, struct vm_jit_opt *version, uint32_t exit);
/* The dump of a version's code, when one is asked for (jit-observe.c). */
void vm_jit_observe_opt_placed(struct vm_heap *heap, const struct vm_code *code, const struct vm_jit_opt *version);

/*
 * Leaves a version at its exit (opt-leave.c): restores the registers of the
 * run's frame from the slots (locals), the other registers and the
 * constants, sets run->pc and returns INTERPRETER_STEP.  It allocates
 * nothing, runs nothing and cannot fail.
 */
int VM_JIT_ABI vm_jit_leave(struct interpreter *run, struct vm_jit_opt *version, uint32_t exit, const uint64_t *locals);

/*
 * The machine code of a version before it is placed (opt-lower.c).  The code
 * begins with the prologue, which jumps to the address it is given: the
 * version's entry is at entry.  consts is the table the code reads (the
 * common entries of the baseline compiler's first), sites the calls to link
 * when the code is placed, and version what vm_jit_leave reads, whose address
 * is in the code: it lives as long as the code does.  unwind is where the
 * code ends and its unwind data begin (vm_masm_unwind's), for vm_jit_place;
 * the size includes them.  Whoever takes a part
 * over sets its field to NULL.
 */
struct vm_jit_opt_code {
	unsigned char *bytes;
	size_t size;
	uint32_t entry;
	uint32_t unwind;
	uint64_t *consts;
	uint32_t const_count;
	struct vm_masm_site *sites;
	uint32_t site_count;
	uint32_t far_calls;
	uint32_t direct_ops;
	uint32_t call_ops;
	struct vm_jit_opt *version;
};

/*
 * Writes the machine code of a version of code from the graph of one of its
 * entries and the graph's plan (opt-lower.c), reserving the heap's code
 * region if it has none yet.  Returns 0; ENOTSUP for a unit the compilers do
 * not take (one vm_jit_ir_refusal gives a reason for among them), compilers
 * that are off, a machine no code is made for or an instruction with no
 * function; ENOMEM; E2BIG for code too large; or EINVAL
 * for a graph or a plan it cannot write.  After a failure made holds nothing.
 * It makes no cell and runs no script.
 */
int vm_jit_opt_lower(struct vm_heap *heap, struct vm_code *code, const struct vm_jit_ir *graph, const struct vm_jit_opt_plan *plan,
		     struct vm_jit_opt_code *made);
void vm_jit_opt_code_release(struct vm_jit_opt_code *made);
void vm_jit_opt_free(struct vm_jit_opt *version);

#endif
