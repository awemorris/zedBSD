/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP builders and the outlining pass, independent of the source
 * language: a front end describes a construct with an IR builder, the
 * operands it computed and the small descriptions below, and the
 * functions here emit the IR and the calls of the OpenMP runtime
 * (__zomp_* of the runtime's ABI version 1).  After the front end, the
 * outlining pass moves every parallel region into a function of its own
 * that the runtime runs on each thread of the team.  Nothing here reads
 * the C syntax tree.
 *
 * Conventions of every builder:
 *  - When builder->block is NULL (after a terminator, as when a structured
 *    block ended with goto or return), the builder first makes a new block
 *    and puts the builder there, then emits.  That block is unreachable
 *    and -O1 removes it; made inside a region's range it belongs to the
 *    region.
 *  - The front end checks the program first, so a description that breaks
 *    the rules here (a clause out of range, a type the builder does not
 *    know) is an internal error, not a diagnostic.
 *  - Every call of the runtime goes through the table of entries in
 *    om_rt.c (the name, the result type and the argument types, in one
 *    place), and the first one sets module->omp_runtime_used.
 *  - Registers and blocks are made in the builder's function; a slot a
 *    builder makes inside a region's range is private to each thread.
 *
 * The part after "Internal to omp" is shared by the om_*.c files only.
 */

#ifndef ZCC_OMP_OM_H
#define ZCC_OMP_OM_H

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

/*
 * The schedule argument of __zomp_ws_loop (the runtime's ABI version 1):
 * a kind in the low 8 bits and modifier bits above.
 *
 * Values referenced: [OMP52] 11.5.3 (schedule kinds and modifiers) and the
 * runtime's ABI version 1 (the same values in its zomp.h).
 */
#define OM_SCHED_STATIC		1U
#define OM_SCHED_DYNAMIC	2U
#define OM_SCHED_GUIDED		3U
#define OM_SCHED_AUTO		4U
#define OM_SCHED_RUNTIME	5U
#define OM_SCHED_KIND_MASK	0xffU
#define OM_SCHED_MONOTONIC	0x100U
#define OM_SCHED_NONMONOTONIC	0x200U
#define OM_SCHED_ORDERED	0x400U

/*
 * The flags argument of __zomp_ws_end and the serial bit of __zomp_fork's
 * flags (the runtime's ABI version 1; the same values in its zomp.h).  The
 * proc_bind bits of the fork flags are IR_OMP_F_PROC_BIND_* of ir.h.
 */
#define OM_WS_NOWAIT		0x1U
#define OM_FORK_SERIAL		0x1U

/*
 * What a region is told when it begins.  Every operand is computed by the
 * front end before om_region_begin (in the enclosing code, so the
 * registers are made outside the region's range).
 */
struct om_region_options {
	struct ir_operand num_threads;	/* I32 VREG or IMM, the clause's value converted to int by the front end, or NONE (ir_opd_none) without the clause */
	struct ir_operand if_value;	/* I32 VREG or IMM, 0 or 1 (the front end computes expr != 0 in the expression's type, so a wide value is not cut down), or NONE without the clause */
	unsigned flags;			/* IR_OMP_F_* (proc_bind; TASK: untied, mergeable) */
	struct ir_operand priority;	/* TASK: I32, or NONE */
	struct ir_operand final_value;	/* TASK: I32, or NONE */
};

/*
 * The operations of reductions and atomic updates.  ADD to MIN are the
 * reduction identifiers (C's &, |, ^ are AND, OR, XOR; && and || are LAND
 * and LOR; Fortran's iand, ior, ieor are AND, OR, XOR and .and., .or.,
 * .eqv., .neqv. are LAND, LOR, EQV, NEQV); DIV, SHL and SHR occur only in
 * atomic updates.
 *
 * Values referenced: [OMP52] 5.5.3 (Table 5.1, Table 5.2) and 4.3.1.3
 * (the binop of an atomic update: + * - / & ^ | << >>).
 */
enum om_op {
	OM_OP_ADD, OM_OP_SUB, OM_OP_MUL, OM_OP_AND, OM_OP_OR, OM_OP_XOR,
	OM_OP_LAND, OM_OP_LOR, OM_OP_EQV, OM_OP_NEQV, OM_OP_MAX, OM_OP_MIN,
	OM_OP_DIV, OM_OP_SHL, OM_OP_SHR
};

/* Flags of struct om_type. */
#define OM_T_SIGNED	0x1U	/* a signed integer (division, shifts, comparisons and MIN, MAX are signed) */
#define OM_T_BOOL	0x2U	/* a boolean: results are made 0 or 1 */
#define OM_T_POINTER	0x4U	/* a pointer: ADD and SUB scale the integer operand by elem_size */
#define OM_T_COMPLEX	0x8U	/* a complex number in memory (agg); only in om_reduce_init and om_reduce_combine (ADD, SUB) */

/*
 * A source-language type as the builders need it; a front end makes it
 * from its own type.
 */
struct om_type {
	enum ir_type ir;		/* the IR type of the value; IR_BLK for a complex number */
	unsigned flags;			/* OM_T_* */
	uint64_t elem_size;		/* OM_T_POINTER: the size of the pointed-to type, 1 or more */
	const struct ir_agg *agg;	/* OM_T_COMPLEX: the layout (two floating parts), else NULL */
};

/*
 * What a worksharing loop is told.
 */
struct om_loop_options {
	struct ir_operand count;	/* I64 VREG or IMM: the iteration count, computed by the front end (unsigned) */
	uint32_t schedule;		/* OM_SCHED_* kind and modifiers */
	struct ir_operand chunk;	/* I64 VREG or IMM; IMM 0 for no chunk size */
	int ordered;			/* 1 with the ordered clause (not supported yet): adds OM_SCHED_ORDERED */
};

/*
 * The state of one worksharing loop between om_loop_begin and om_loop_end;
 * written by the builders, read by the front end.  The front end keeps it
 * (any storage) until om_loop_end returns.
 *
 * The emitted shape:
 *   __zomp_ws_loop(count, schedule, chunk)
 *   dispatch: if (!__zomp_ws_next(&b, &e)) goto done
 *   chunk:    begin = b; index = b              (front end: var = lb + b * step)
 *   header:   if (index >= e) goto chunk_end
 *   body:     ...                               (front end: the loop body)
 *   latch:    ...                               (front end: var += step)
 *             index = index + 1; goto header
 *   chunk_end: if (e == count) last = 1; goto dispatch
 *   done:     if (count == 0) last = (thread number == 0)
 * When count is 0, last is set in thread 0 so that the iteration variable
 * of a lastprivate clause gets its value after sequential execution; the
 * front end decides from count that the other lastprivate items (whose
 * value is then unspecified) are not written back.
 *
 * Procedure referenced: [OMP52] 11.5 (worksharing-loop), 5.4.5 (the last
 * iteration of lastprivate, and the encountering thread when there is no
 * iteration).
 */
struct om_loop {
	struct ir_operand count;	/* copied from the options */
	uint32_t begin_slot;		/* I64 slot: b, passed by address to __zomp_ws_next */
	uint32_t end_slot;		/* I64 slot: e */
	uint32_t last;			/* I32 slot: 0 at the start, 1 in the thread that ran the logical iteration count - 1 (or thread 0 when count is 0) */
	ir_vreg begin;			/* I64: the first logical iteration of the chunk; valid from om_loop_begin on, in the chunk block */
	ir_vreg index;			/* I64: the logical iteration; valid from om_loop_body on */
	struct ir_block *dispatch_block;
	struct ir_block *header_block;
	struct ir_block *latch_block;	/* the target of continue in the body; made by om_loop_body */
	struct ir_block *chunk_end_block;
	struct ir_block *done_block;
};

/*
 * The kinds of atomic operations.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (atomic structured blocks) and
 * 15.8.4 (atomic).
 */
enum om_atomic_kind {
	OM_ATOMIC_READ,			/* result = x */
	OM_ATOMIC_WRITE,		/* x = value */
	OM_ATOMIC_UPDATE,		/* x = x op value, or x = value op x */
	OM_ATOMIC_CAPTURE_OLD,		/* as UPDATE, the result is x before */
	OM_ATOMIC_CAPTURE_NEW		/* as UPDATE, the result is x after */
};

/*
 * One atomic operation on the object at x.
 *
 * The memory order is the effective one of the construct (from its clause,
 * from requires atomic_default_mem_order, else relaxed); om_atomic lowers
 * it by the kind of operation: a read takes the acquire half only, a write
 * the release half only, an update both (so acq_rel is acquire for a read
 * and release for a write, release on a read and acquire on a write become
 * relaxed).  The failure order of a compare-exchange loop is relaxed.
 *
 * type is an integer, _Bool, pointer, float or double type (one the
 * target accesses inline); any other type is an internal error.  An
 * atomic on another type (long double, complex) is made by the front end:
 * om_atomic_lock_enter, then the operation as its own ordinary expression
 * code, then om_atomic_lock_exit, so the arithmetic is the front end's.
 *
 * op_type (UPDATE and CAPTURE), which the front end computes:
 *  - ADD, SUB, MUL, DIV, AND, OR, XOR: the type of the usual arithmetic
 *    conversions of x and the expression; value is the expression
 *    converted to it; x is converted to op_type, the operation done there,
 *    and the result converted back to type (to _Bool as result != 0).  So
 *    signed char x /= -1 divides in int, and int x += 0.5 adds in double
 *    and truncates.
 *  - SHL, SHR: the type of x after the integer promotions; value is the
 *    shift count converted to op_type's IR type, used as it is (no range
 *    check).
 *  - A pointer x (ADD, SUB only): op_type is type; value is an integer of
 *    the pointer's width, sign-extended by the front end, which om_atomic
 *    scales by type.elem_size.
 *
 * Procedure referenced: [OMP52] 15.8.4 (printed page 311, lines 22 to 35:
 * the flushes implied by each memory order and kind of atomic operation).
 */
struct om_atomic {
	enum om_atomic_kind kind;
	enum om_op op;			/* UPDATE and CAPTURE: ADD, SUB, MUL, DIV, AND, OR, XOR, SHL, SHR */
	int value_on_left;		/* UPDATE and CAPTURE: the form x = value op x */
	struct om_type type;		/* the type of x */
	struct om_type op_type;		/* UPDATE and CAPTURE: the type the operation is computed in (see above) */
	struct ir_operand x;		/* the address of x (VREG or GLOBAL) */
	struct ir_operand value;	/* WRITE: the value in type; UPDATE and CAPTURE: the operand as described above */
	enum ir_memory_order order;	/* the effective memory order: RELAXED, ACQUIRE, RELEASE, ACQ_REL or SEQ_CST */
};

/*
 * One field of an outlined region's context, as the report records it.
 */
struct om_outline_field {
	const char *slot_name;		/* the name of the enclosing function's slot whose address the field holds; NULL for a value */
	ir_vreg vreg;			/* the enclosing function's register whose value the field holds; 0 for an address */
	int by_address;			/* 1 for a slot's address, 0 for a register's value */
	uint32_t slot;			/* the enclosing function's slot number for a slot's address (named or not), IR_NONE for a value */
};

/*
 * One outlined region, as the report records it.
 */
struct om_outline_region {
	const char *child_name;		/* the name of the function made for it ("<parent>.region<n>"), in the module's arena */
	struct zc_vec fields;		/* struct om_outline_field, in context order */
};

/*
 * What om_outline_run did, for tests.
 */
struct om_outline_report {
	struct zc_vec regions;		/* struct om_outline_region, in the order the regions were outlined */
};

/*
 * Begins a region of kind: branches from the current block to a new entry
 * block, records the description (with the current numbers of blocks,
 * slots and registers as the range's begin, and parent the region the
 * builder is inside, or IR_NONE) in the function's omp_regions, and puts
 * the builder at the entry.  Returns the region's index.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel).
 */
uint32_t om_region_begin(struct ir_builder *b, enum ir_omp_kind kind, const struct om_region_options *o);

/*
 * Ends region: makes the exit block (its number becomes block_end),
 * branches to it from the current block, records the ends of the slot and
 * register ranges, and puts the builder at the exit.
 */
void om_region_end(struct ir_builder *b, uint32_t region);

/*
 * Emits __zomp_thread_num() and returns its I32 result.  Outlining
 * replaces such calls in the region's own blocks by the thread number
 * argument of the outlined function.
 *
 * Procedure referenced: [OMP52] 18.2.4 (omp_get_thread_num).
 */
ir_vreg om_thread_num(struct ir_builder *b);

/*
 * Emits __zomp_barrier().  Procedure referenced: [OMP52] 15.3.1.
 */
void om_barrier(struct ir_builder *b);

/*
 * Emits a seq_cst fence and no call.  Procedure referenced: [OMP52]
 * 15.8.5 (flush without a list orders every memory access).
 */
void om_flush(struct ir_builder *b);

/*
 * Emits __zomp_ws_single() and returns its I32 result: 1 in the thread
 * that runs the single block.  Procedure referenced: [OMP52] 11.1.
 */
ir_vreg om_single_begin(struct ir_builder *b);

/*
 * Emits __zomp_ws_end(nowait ? OM_WS_NOWAIT : 0), the end of a
 * worksharing construct (with the implicit barrier unless nowait).
 *
 * Procedure referenced: [OMP52] 15.3.2 (implicit barriers), 15.6 (nowait).
 */
void om_ws_end(struct ir_builder *b, int nowait);

/*
 * Emits __zomp_critical_enter(&cache, name): cache is an internal
 * pointer-sized object of value 0 made once per name and translation
 * unit, and name an internal string object of the name (NUL-terminated);
 * NULL name for the unnamed critical (the name argument is then a null
 * pointer).
 *
 * Procedure referenced: [OMP52] 15.2 (critical: one lock per name).
 */
void om_critical_enter(struct ir_builder *b, const char *name);

/*
 * Emits __zomp_critical_exit(&cache) for the cache of name.
 */
void om_critical_exit(struct ir_builder *b, const char *name);

/*
 * Begins a worksharing loop: emits __zomp_ws_loop(count, schedule,
 * chunk), the dispatch block and the chunk block, fills l (slots, begin,
 * blocks) and puts the builder in the chunk block, where l->begin is the
 * chunk's first logical iteration.
 */
void om_loop_begin(struct ir_builder *b, struct om_loop *l, const struct om_loop_options *o);

/*
 * Makes the inner loop's header (index below the chunk's end) and the body
 * block, and puts the builder in the body, where l->index is the logical
 * iteration.  Also makes l->latch_block (not yet entered).
 */
void om_loop_body(struct ir_builder *b, struct om_loop *l);

/*
 * Branches from the current block to the latch block and puts the builder
 * there, where the front end emits the step of its loop variable.
 */
void om_loop_latch(struct ir_builder *b, struct om_loop *l);

/*
 * Ends the loop: index + 1 and the branch back to the header, the chunk
 * end (last = 1 when the chunk ended at count) and the branch to the
 * dispatch, and the done block (last = 1 in thread 0 when count is 0).
 * Puts the builder in the done block, where the front end emits
 * lastprivate and reduction code and then om_ws_end.
 */
void om_loop_end(struct ir_builder *b, struct om_loop *l);

/*
 * Stores the identity value of op for type t at the address priv (for a
 * complex t, the identity in the real part and 0 in the imaginary part,
 * for every op C allows on it; for a boolean t, 0 or 1: 1 for AND, MUL and
 * LAND, and for MIN, 0 for the others).
 *
 * Values referenced: [OMP52] 5.5.3 (Table 5.1: 0 for + - | ^ || and
 * .neqv., 1 for * and && and .eqv., all bits one for &; Table 5.2: the
 * least value of the type for max, the greatest for min; for floating
 * types minus and plus infinity).
 */
void om_reduce_init(struct ir_builder *b, enum om_op op, const struct om_type *t, struct ir_operand priv);

/*
 * Emits __zomp_reduce_enter().
 */
void om_reduce_lock(struct ir_builder *b);

/*
 * Emits __zomp_reduce_exit().
 */
void om_reduce_unlock(struct ir_builder *b);

/*
 * Emits *orig = *orig op *priv for type t (a boolean result is made 0 or
 * 1; max and min compare in t's signedness).  SUB combines with + (the
 * combiner of the - identifier is omp_out += omp_in).  LAND and LOR
 * compare each operand with 0 in t and store 1 or 0 converted to t.  For
 * a complex t only ADD and SUB (the parts are added); the front end emits
 * the combiner of *, && and || on complex numbers itself, as its own
 * expression code between om_reduce_lock and om_reduce_unlock.  Any other
 * pair is an internal error.
 *
 * Values referenced: [OMP52] 5.5.3 (Table 5.1 and Table 5.2, the
 * combiners).
 */
void om_reduce_combine(struct ir_builder *b, enum om_op op, const struct om_type *t, struct ir_operand orig, struct ir_operand priv);

/*
 * Emits the atomic operation a and returns its result register (READ and
 * the CAPTURE kinds, in a->type), or 0 (WRITE, UPDATE).
 */
ir_vreg om_atomic(struct ir_builder *b, const struct om_atomic *a);

/*
 * Begins an atomic operation the front end emits as ordinary code (a type
 * om_atomic does not take): a seq_cst fence when order is SEQ_CST, then
 * __zomp_atomic_enter().  order is the effective memory order, as in
 * struct om_atomic.
 *
 * Procedure referenced: [OMP52] 15.8.4 (the flushes implied by seq_cst).
 */
void om_atomic_lock_enter(struct ir_builder *b, enum ir_memory_order order);

/*
 * Ends it: __zomp_atomic_exit(), then a seq_cst fence when order is
 * SEQ_CST.
 */
void om_atomic_lock_exit(struct ir_builder *b, enum ir_memory_order order);

/*
 * Emits __zomp_ordered_enter(iteration), the start of an ordered region
 * (not supported yet).  iteration is the I64 logical iteration.  These
 * entries need the iteration, so they serve an ordered region inside the
 * loop's own function only; an orphaned ordered region (in a function the
 * loop calls) cannot be made with them.
 *
 * Procedure referenced: [OMP52] 15.10.2 (block-associated ordered: the
 * regions run in the order of the iterations, at most once each).
 */
void om_ordered_enter(struct ir_builder *b, struct ir_operand iteration);

/*
 * Emits __zomp_ordered_exit(iteration) (not supported yet).
 */
void om_ordered_exit(struct ir_builder *b, struct ir_operand iteration);

/*
 * Emits __zomp_ordered_skip(iteration), at the end of an iteration that
 * did not run its ordered region (not supported yet).
 */
void om_ordered_skip(struct ir_builder *b, struct ir_operand iteration);

/*
 * Emits __zomp_copyprivate(own, executed) and returns the pointer register
 * of the source object (the one of the thread that ran the single block);
 * the front end copies from it and then calls om_barrier.  own is the
 * address of the thread's own object, executed the I32 result of
 * om_single_begin.  Called after om_ws_end(b, 1) (not supported yet).
 *
 * Procedure referenced: [OMP52] 5.7.2 (copyprivate).
 */
ir_vreg om_copyprivate(struct ir_builder *b, struct ir_operand own, struct ir_operand executed);

/*
 * Outlines every OpenMP region of the module: each outermost region of a
 * function, in the order of block_begin, becomes an internal function
 * "<parent>.region<n>" (n counts in the module) with a context pointer and
 * a thread number, the parent's entry block of the region becomes the
 * context set-up and the call of __zomp_fork, and inner regions move to the
 * child and are outlined when the child is reached.  The parent's dead
 * blocks and moved slots are then renumbered once.  When
 * module->omp_runtime_used is 1 an internal kept object referring to
 * __zomp_abi_v1 is added.  report may be NULL; otherwise it is filled
 * (initialized by the caller with om_outline_report_init).  Returns 0;
 * a broken region is an internal error.  The output depends only on the
 * order of the regions and of the first uses of the values.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block runs
 * as the implicit task of each thread).
 */
int om_outline_run(struct ir_module *m, struct om_outline_report *r);

/*
 * Initializes an empty report.
 */
void om_outline_report_init(struct om_outline_report *r);

/*
 * Frees the vectors of a report (the names belong to the module).
 */
void om_outline_report_free(struct om_outline_report *r);

/*
 * Internal to omp: the table of runtime entries and the shared helpers.
 */

/*
 * The runtime entries the builders call (the runtime's ABI version 1).
 */
enum om_rt_entry {
	OM_RT_FORK,			/* void __zomp_fork(void (*)(void *, int32_t), void *, int32_t, uint32_t) */
	OM_RT_THREAD_NUM,		/* int32_t __zomp_thread_num(void) */
	OM_RT_TEAM_SIZE,		/* int32_t __zomp_team_size(void) */
	OM_RT_BARRIER,			/* void __zomp_barrier(void) */
	OM_RT_WS_LOOP,			/* void __zomp_ws_loop(uint64_t, uint32_t, uint64_t) */
	OM_RT_WS_NEXT,			/* int __zomp_ws_next(uint64_t *, uint64_t *) */
	OM_RT_WS_SINGLE,		/* int32_t __zomp_ws_single(void) */
	OM_RT_WS_END,			/* void __zomp_ws_end(uint32_t) */
	OM_RT_ORDERED_ENTER,		/* void __zomp_ordered_enter(uint64_t) */
	OM_RT_ORDERED_EXIT,		/* void __zomp_ordered_exit(uint64_t) */
	OM_RT_ORDERED_SKIP,		/* void __zomp_ordered_skip(uint64_t) */
	OM_RT_COPYPRIVATE,		/* void *__zomp_copyprivate(void *, int32_t) */
	OM_RT_CRITICAL_ENTER,		/* void __zomp_critical_enter(void **, const char *) */
	OM_RT_CRITICAL_EXIT,		/* void __zomp_critical_exit(void **) */
	OM_RT_REDUCE_ENTER,		/* void __zomp_reduce_enter(void) */
	OM_RT_REDUCE_EXIT,		/* void __zomp_reduce_exit(void) */
	OM_RT_ATOMIC_ENTER,		/* void __zomp_atomic_enter(void) */
	OM_RT_ATOMIC_EXIT,		/* void __zomp_atomic_exit(void) */
	OM_RT_COUNT
};

/*
 * Returns the module symbol of entry (an undefined external function,
 * made at first use).
 */
uint32_t om_rt_symbol(struct ir_module *m, enum om_rt_entry entry);

/*
 * Emits a direct call of entry with the arguments of the table's types
 * (arg_count must be the table's count, args may be NULL for none) and
 * returns the result register (0 for void).  Sets
 * module->omp_runtime_used.
 */
ir_vreg om_rt_call(struct ir_builder *b, enum om_rt_entry entry, const struct ir_operand *args, unsigned arg_count);

/*
 * Adds the internal kept object that refers to __zomp_abi_v1 (once per
 * module), so a program built against this ABI cannot link with a runtime
 * without it.
 */
void om_rt_abi_mark(struct ir_module *m);

/*
 * Makes sure the builder has a current block: when builder->block is NULL
 * a new block is made and the builder put there.
 */
void om_builder_ready(struct ir_builder *b);

#endif
