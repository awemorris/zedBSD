/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The intermediate code of the optimizing compiler, shared by the ir*.c files.
 *
 * A code unit's bytecode becomes a flow: basic blocks, the order they are
 * reached in and the registers alive between them.  A flow depends on the
 * code alone, and one flow serves every entry.  From a flow and an entry a
 * graph is made in static single assignment form: nodes in blocks, and at
 * every node that may leave the compiled code a state, the values of the
 * registers alive before its instruction.
 *
 * What each opcode reads, writes and may do is written once, in the table
 * of ir-ops.c; the liveness, the builder and the checkers read only that.
 *
 * A graph may be made with what the unit's numbers were seen to be (struct
 * vm_jit_ir_types).  Such a graph is the one that becomes machine code: the
 * instructions on numbers turn into typed operations (typed.h), whose values
 * are held as int32s, doubles or truths (ir-type.c), and every instruction
 * that writes a value keeps a state.
 *
 * Nothing here makes a cell of the heap, collects or throws, so a unit is
 * held by a plain pointer.  The tables of a graph grow by realloc: a
 * pointer into them is good only until the next addition, so callers keep
 * ids and look the node up again where they use it.
 */

#ifndef KEILAND_BROWSER_VM_JIT_IR_H
#define KEILAND_BROWSER_VM_JIT_IR_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

struct vm_code;

/* No block, node, state or argument (0 is an ordinary id). */
#define VM_JIT_IR_NONE		UINT32_MAX

/* The marks: what an instruction or a node may do. */
#define VM_JIT_IR_THROW		0x01U	/* may throw */
#define VM_JIT_IR_STOP		0x02U	/* may report another status (no memory, a task asked to end, a broken unit) */
#define VM_JIT_IR_COLLECT	0x04U	/* a collection may have run when it completes normally */
#define VM_JIT_IR_SCRIPT	0x08U	/* may run any script */
#define VM_JIT_IR_FRAME		0x10U	/* may go on in a new frame of the interpreter instead of giving its result */
#define VM_JIT_IR_SAME		0x20U	/* the same operands and an unchanged memory give the same answer: a repeat may be dropped */
#define VM_JIT_IR_REFUSED	0x40U	/* the optimizing compiler does not take a unit with it */
#define VM_JIT_IR_EXIT		0x80U	/* a node that may leave to the baseline code at its state (no opcode has it) */

/* The classes of memory a node reads or writes. */
#define VM_JIT_MEM_ENV		0x01U	/* the slots of environments */
#define VM_JIT_MEM_PLACE	0x02U	/* objects: their shapes, and where their slots and elements are */
#define VM_JIT_MEM_OBJECT	0x04U	/* objects: what their slots and elements hold, lengths, prototypes */
#define VM_JIT_MEM_THIS		0x08U	/* the running frame's this */
#define VM_JIT_MEM_OTHER	0x10U	/* everything else a script can change (globals, home objects, literals) */

/* The marks of a block of a flow. */
#define VM_JIT_FLOW_LOOP	0x1U	/* its first instruction is a loop's head */
#define VM_JIT_FLOW_THROWS	0x2U	/* one of its instructions may throw */

/* The kinds of a block of a graph. */
#define VM_JIT_IR_BLOCK_ENTRY	0U	/* the graph's first block, which holds the entry's values alone */
#define VM_JIT_IR_BLOCK_BODY	1U	/* one block of the bytecode */
#define VM_JIT_IR_BLOCK_EDGE	2U	/* the edge on which a for-in or for-of loop goes on */

/* The marks of a block of a graph. */
#define VM_JIT_IR_BLOCK_LOOP	0x1U	/* an edge comes in from this block or a later one */

/* How a graph is entered. */
#define VM_JIT_IR_ENTRY_CALL	0U	/* at a function's first instruction */
#define VM_JIT_IR_ENTRY_LOOP	1U	/* at a loop's head, in a running frame */

/* Why the optimizing compiler does not take a unit (0: it does). */
#define VM_JIT_IR_REFUSE_LAZY		1U	/* a stub, or a unit with no instruction */
#define VM_JIT_IR_REFUSE_RAW		2U	/* raw numbers (Wasm) */
#define VM_JIT_IR_REFUSE_WORDS		3U	/* longer than the limit */
#define VM_JIT_IR_REFUSE_SUSPEND	4U	/* a generator or an async function */
#define VM_JIT_IR_REFUSE_HANDLER	5U	/* it has exception handlers */
#define VM_JIT_IR_REFUSE_OPCODE		6U	/* one of its instructions is marked VM_JIT_IR_REFUSED */

/* The limits of a flow and a graph: a unit that passes one is not optimized. */
#define VM_JIT_FLOW_BITS_MAX	(1U << 21)	/* the words of all the sets of a flow together, and of one block's rows */
#define VM_JIT_IR_NODES_MAX	(1U << 20)
#define VM_JIT_IR_ARGS_MAX	(1U << 22)
#define VM_JIT_IR_ENTRIES_MAX	(1U << 20)	/* the entries of all the states and of all the blocks' ends */

/* How control leaves an instruction. */
enum vm_jit_flow_kind {
	VM_JIT_FLOW_STEP,	/* to the next instruction */
	VM_JIT_FLOW_JUMP,	/* to its target only */
	VM_JIT_FLOW_BRANCH,	/* to the next instruction or its target */
	VM_JIT_FLOW_NEXT,	/* the same, and the result is written only on the way to the next instruction */
	VM_JIT_FLOW_END		/* nowhere: it returns, throws or always fails */
};

/*
 * The operations of the nodes.
 *
 * Four rules hold for the lower nodes that later passes add, because the
 * collector may move an object to a new place when it grows:
 * - the address of a slot or an element is never a value of the upper
 *   level: it is made and used in one place;
 * - a node that touches a slot or an element takes its object from a guard
 *   of the shape, with no write to the places of objects and no collection
 *   in between;
 * - two objects at different addresses are not thereby different objects,
 *   so identity is one node whose slow path looks further;
 * - the write barrier is one node, put right after every store that may
 *   hold a cell; nothing that would drop one is done.
 */
enum vm_jit_ir_op {
	VM_JIT_IR_NOTHING,	/* no node; a node taken out */

	/* Values the frame or the unit gives. */
	VM_JIT_IR_ENTRY,	/* aux register: what the frame held at the entry */
	VM_JIT_IR_UNDEFINED,
	VM_JIT_IR_EMPTY,
	VM_JIT_IR_INT,		/* aux the int32's bits */
	VM_JIT_IR_POOL,		/* aux the index in the unit's constants */

	/* Values of other nodes. */
	VM_JIT_IR_PHI,		/* aux register; an argument for each edge in, in their order */
	VM_JIT_IR_PROJ,		/* aux 1: the second result of its argument; aux 0: a NEXT's result, on its edge */

	/* Instructions. */
	VM_JIT_IR_GENERIC,	/* the instruction done as the interpreter does it */
	VM_JIT_IR_CALL,		/* callee, this, arguments */
	VM_JIT_IR_CONSTRUCT,	/* constructor, new.target, arguments */
	VM_JIT_IR_LOOP,		/* a loop's head */

	/* The last node of a block. */
	VM_JIT_IR_JUMP,
	VM_JIT_IR_BRANCH,	/* on its argument's truth; opcode says which way jumps */
	VM_JIT_IR_NEXT,		/* a for-in or for-of loop's next value, or its end */
	VM_JIT_IR_RETURN,
	VM_JIT_IR_THROWS,
	VM_JIT_IR_LEAVE,	/* an instruction that always throws */
	VM_JIT_IR_EXITS,	/* leaves to the baseline code at its state (no pass makes it yet) */

	/*
	 * The typed operations (typed.h, which says what each does), in the
	 * order of typed.c's table.  A specialized graph has them in the place
	 * of an instruction's node: ir-type.c makes them while the graph is
	 * built.  The boxes are never nodes: the writes into the frame call
	 * their functions.  Their marks come from the nodes' table, not from an
	 * opcode's row; they read and write no memory.
	 */
	VM_JIT_IR_CHECK_INT32,
	VM_JIT_IR_CHECK_NUMBER,
	VM_JIT_IR_CHECK_BOOL,
	VM_JIT_IR_INT32_TO_DOUBLE,
	VM_JIT_IR_DOUBLE_TO_INT32,
	VM_JIT_IR_WRAP_INT32,
	VM_JIT_IR_ADD_INT32,
	VM_JIT_IR_SUB_INT32,
	VM_JIT_IR_MUL_INT32,
	VM_JIT_IR_MOD_INT32,
	VM_JIT_IR_NEG_INT32,
	VM_JIT_IR_ADD_DOUBLE,
	VM_JIT_IR_SUB_DOUBLE,
	VM_JIT_IR_MUL_DOUBLE,
	VM_JIT_IR_DIV_DOUBLE,
	VM_JIT_IR_MOD_DOUBLE,
	VM_JIT_IR_NEG_DOUBLE,
	VM_JIT_IR_AND_INT32,
	VM_JIT_IR_OR_INT32,
	VM_JIT_IR_XOR_INT32,
	VM_JIT_IR_SHL_INT32,
	VM_JIT_IR_SAR_INT32,
	VM_JIT_IR_SHR_INT32,
	VM_JIT_IR_NOT_INT32,
	VM_JIT_IR_LT_INT32,
	VM_JIT_IR_LE_INT32,
	VM_JIT_IR_EQ_INT32,
	VM_JIT_IR_LT_DOUBLE,
	VM_JIT_IR_LE_DOUBLE,
	VM_JIT_IR_EQ_DOUBLE,
	VM_JIT_IR_NOT_BOOL,
	VM_JIT_IR_TRUTH_INT32,
	VM_JIT_IR_TRUTH_DOUBLE,
	VM_JIT_IR_BOX_INT32,
	VM_JIT_IR_BOX_BOOL,
	VM_JIT_IR_BOX_DOUBLE,
	VM_JIT_IR_OP_COUNT
};

/* What a value is held as. */
enum vm_jit_ir_repr {
	VM_JIT_REPR_NONE,	/* the node has no value */
	VM_JIT_REPR_BOXED,
	VM_JIT_REPR_INT32,
	VM_JIT_REPR_DOUBLE,
	VM_JIT_REPR_BOOL,
	VM_JIT_REPR_CELL,
	VM_JIT_REPR_POINTER	/* the inside of a cell */
};

/*
 * The rules the checkers count violations of.  The first eleven are the
 * structure of a graph and of a flow; the next ones are what the walk and the
 * builder find, and the last is the checks of the typed graphs.
 * VM_JIT_IR_RULE_POINTER and _SHAPE are checked by the later passes that make
 * the nodes they are about.
 */
enum vm_jit_ir_rule {
	VM_JIT_IR_RULE_ID,		/* every id is in range and the lists are whole */
	VM_JIT_IR_RULE_EDGE,		/* successors and predecessors agree */
	VM_JIT_IR_RULE_BLOCK,		/* phis first, the ending node last */
	VM_JIT_IR_RULE_REPR,		/* an argument has a value of the kind expected */
	VM_JIT_IR_RULE_DOMINATE,	/* a definition dominates its uses */
	VM_JIT_IR_RULE_STATE,		/* a node that may leave has the state of its instruction */
	VM_JIT_IR_RULE_ORDER,		/* nothing that may leave after an effect */
	VM_JIT_IR_RULE_POINTER,		/* a pointer into a cell is used in its block only */
	VM_JIT_IR_RULE_ARITY,		/* a node has the arguments its instruction gives */
	VM_JIT_IR_RULE_SHAPE,		/* a slot is touched only under a guard of the shape */
	VM_JIT_IR_RULE_FLOW,		/* a flow's sets are a fixed point */
	VM_JIT_IR_RULE_BUILD,		/* the builder found the unit's liveness or table wrong */
	VM_JIT_IR_RULE_PHI,		/* a phi does not agree with its register */
	VM_JIT_IR_RULE_LIST,		/* the node of an instruction is missing */
	VM_JIT_IR_RULE_LIVE,		/* a register read is taken for dead */
	VM_JIT_IR_RULE_ARG,		/* an argument does not agree with its register */
	VM_JIT_IR_RULE_FRAME,		/* a state does not agree with a register */
	VM_JIT_IR_RULE_PATH,		/* an edge does not lead where the instructions go */
	VM_JIT_IR_RULE_CHECKS,		/* a check of a value's kind was taken out though nothing made it needless */
	VM_JIT_IR_RULE_HELD,		/* a typed value used past its block is at the end of every block before the use */
	VM_JIT_IR_RULE_COUNT
};

/* What an instruction's numbers were seen to be, the bits of one record (0: nothing was recorded). */
enum vm_jit_ir_seen {
	VM_JIT_IR_SEEN_INT32 = 0x1,		/* an operand was an int32 */
	VM_JIT_IR_SEEN_DOUBLE = 0x2,		/* an operand was a number that is no int32 */
	VM_JIT_IR_SEEN_OTHER = 0x4,		/* an operand was no number */
	VM_JIT_IR_SEEN_RESULT_DOUBLE = 0x8	/* a result of int32s was no int32 */
};

/* What an instruction without a record is taken for (the tests'). */
#define VM_JIT_IR_ASSUME_NONE	0U	/* unknown: it stays generic */
#define VM_JIT_IR_ASSUME_INT32	1U	/* its operands are int32s */
#define VM_JIT_IR_ASSUME_NUMBER	2U	/* its operands are numbers */

/*
 * What a unit's numbers were seen to be, for the making of one graph, which
 * only reads it.  Whoever makes the graph keeps it and its table while the
 * graph is made.
 */
struct vm_jit_ir_types {
	const uint8_t *seen;	/* by instruction's offset (word_count entries): VM_JIT_IR_SEEN_* bits; NULL without */
	uint32_t assume;	/* VM_JIT_IR_ASSUME_*, for an instruction whose record is 0 or missing */
};

/* What the compilers know of an opcode.  Operands are numbered from 1; 0 stands for none. */
struct vm_jit_ir_opcode {
	uint16_t opcode;	/* the opcode itself: a row out of its place is found by the test */
	uint8_t op;		/* enum vm_jit_ir_op, the node it becomes (VM_JIT_IR_NOTHING for none) */
	uint8_t flow;		/* enum vm_jit_flow_kind */
	uint8_t reads;		/* bit k - 1: the register operand k is read */
	uint8_t range;		/* the operand that is the first of a range of registers read, whose count is the next operand */
	uint8_t result;		/* the operand of the first result's register */
	uint8_t second;		/* the operand of the second result's register, written before the first */
	uint8_t marks;
	uint8_t mem_reads;
	uint8_t mem_writes;
};

/* One basic block of a unit's bytecode. */
struct vm_jit_flow_block {
	uint32_t start;		/* the first instruction's offset */
	uint32_t end;		/* the offset after the last instruction */
	uint32_t last;		/* the last instruction's offset */
	uint32_t insns;
	uint32_t succ_count;	/* 0 to 2 */
	uint32_t succ[2];	/* the next instruction's block first, then the target's; a jump has its target alone */
	uint32_t handler;	/* the index of the handler that takes a throw of this block, NONE without */
	uint32_t number;	/* its place in the order; NONE when nothing reaches it */
	uint32_t flags;		/* VM_JIT_FLOW_LOOP, VM_JIT_FLOW_THROWS */
};

/*
 * A unit's blocks and the registers alive between them.  Everything it
 * points at is in its arena; it keeps a plain pointer to the unit, which
 * nothing here can collect.
 */
struct vm_jit_flow {
	struct wb_arena arena;
	const struct vm_code *code;
	uint32_t block_count;
	struct vm_jit_flow_block *blocks;	/* in the order of the bytecode */
	uint32_t *block_of;			/* by offset: the block that starts there, else NONE (word_count entries) */
	uint32_t words;				/* uint32_t's of one set of registers */
	uint32_t *live_in;			/* block_count sets */
	uint32_t *live_out;
	uint32_t *order;			/* the reached blocks, from the first */
	uint32_t order_count;
	uint32_t insns_most;			/* the most instructions of a block; insns_most * words stays within the limit, so no rows overflow */
	uint32_t rounds;			/* the passes the sets took */
	uint32_t *stack;			/* room for a walk over the blocks: 2 * block_count */
	uint8_t *seen;
};

/* One node; a value is its node's id. */
struct vm_jit_ir_node {
	uint16_t op;
	uint8_t repr;
	uint8_t reserved;
	uint32_t opcode;	/* the instruction's opcode, VM_OP_NOP for a node of none */
	uint32_t pc;		/* the instruction's offset, NONE for a node of none; the jump added after a block that
				 * falls through has its last instruction's offset and the opcode VM_OP_NOP; a PROJ of
				 * aux 1 has its instruction's offset, and the jump and the PROJ on a for-in or for-of
				 * loop's edge have the step's */
	uint32_t aux;
	uint32_t block;		/* NONE when taken out */
	uint32_t prev;		/* in the block's list */
	uint32_t next;
	uint32_t args;		/* the first of its arguments in the graph's args */
	uint32_t arg_count;
	uint32_t state;		/* NONE when it cannot leave */
};

/* One register's value at a state. */
struct vm_jit_ir_entry {
	uint32_t reg;
	uint32_t value;
};

/* The frame as it is before an instruction: the registers alive there, in rising order. */
struct vm_jit_ir_state {
	uint32_t pc;
	uint32_t first;		/* in the graph's entries */
	uint32_t count;
};

/* One block of a graph. */
struct vm_jit_ir_block {
	uint32_t kind;		/* VM_JIT_IR_BLOCK_ENTRY, _BODY, _EDGE */
	uint32_t flow;		/* the bytecode's block; for an edge the one it leaves; NONE for the entry */
	uint32_t pc;		/* its first instruction's offset; for the entry the entry's; for an edge the step's */
	uint32_t first;		/* its nodes */
	uint32_t last;
	uint32_t preds;		/* the first of the edges in, in the graph's preds (a block's id each) */
	uint32_t pred_count;
	uint32_t succ_count;
	uint32_t succ[2];
	uint32_t idom;		/* the block that dominates it, NONE for the entry */
	uint32_t depth;		/* in the dominators' tree */
	uint32_t flags;		/* VM_JIT_IR_BLOCK_LOOP */
	uint32_t outs;		/* the registers alive at its end and their values: the first in the graph's entries */
	uint32_t out_count;
};

/* The graph of one entry of a unit. */
struct vm_jit_ir {
	struct vm_jit_flow *flow;	/* the unit's, which outlives the graph */
	uint32_t entry_pc;
	uint32_t entry_kind;		/* VM_JIT_IR_ENTRY_CALL or VM_JIT_IR_ENTRY_LOOP */
	uint32_t fresh;			/* as the builder made it: no pass has changed it; 0 for a graph made with types */
	uint32_t specialized;		/* made with types: each generic instruction that writes a value has a state */
	uint32_t checks_made;		/* the CHECK_* nodes made */
	uint32_t checks_folded;		/* those a phi's kind made needless or turned into a conversion */
	struct vm_jit_ir_block *blocks;	/* block 0 is the entry; every edge but a loop's goes to a greater id */
	uint32_t block_count;
	uint32_t block_capacity;
	uint32_t *preds;
	uint32_t pred_count;
	uint32_t pred_capacity;
	struct vm_jit_ir_node *nodes;
	uint32_t node_count;
	uint32_t node_capacity;
	uint32_t *args;
	uint32_t arg_count;
	uint32_t arg_capacity;
	struct vm_jit_ir_state *states;
	uint32_t state_count;
	uint32_t state_capacity;
	struct vm_jit_ir_entry *entries;
	uint32_t entry_count;
	uint32_t entry_capacity;
};

/*
 * The instructions after which a walk goes into no further block, in all its
 * runs together: the last block may take it past.
 */
#define VM_JIT_IR_WALK_MOST	(1U << 21)

/* One value and the check of its kind that a block made. */
struct vm_jit_ir_checked {
	uint32_t value;		/* the node checked */
	uint32_t check;		/* its CHECK_INT32 or CHECK_NUMBER */
};

/*
 * What the specialization of one graph works with while the builder turns the
 * instructions into nodes (ir-type.c).  The builder keeps it and its table,
 * and empties the table at each block's start: a value is checked once in a
 * block.
 */
struct vm_jit_ir_typing {
	struct vm_jit_ir *graph;
	const struct vm_jit_ir_types *types;
	struct vm_jit_ir_checked *checked;
	uint32_t checked_count;
	uint32_t checked_room;
};

/* What an instruction's record makes of it: the typed operation and how its operands reach it. */
struct vm_jit_ir_plan {
	uint32_t operation;	/* the typed operation's enum vm_jit_ir_op, VM_JIT_IR_NOTHING when it stays generic */
	uint32_t wrap;		/* 1 when the operands of a bit operator are brought to int32 as ECMAScript does */
	uint32_t swapped;	/* 1 when the operands change places: > and >= are < and <= */
};

/* What a check found. */
struct vm_jit_ir_report {
	uint32_t counts[VM_JIT_IR_RULE_COUNT];	/* violations of each rule */
	uint32_t total;
	uint32_t rule;				/* the first violation */
	uint32_t block;
	uint32_t node;
	uint32_t pc;
	uint32_t unwalked;			/* the edges no walk went along; no violation */
};

/* The dead registers of a unit's loops' heads, kept while the unit lives (BROWSER_JIT_IR_ONLY=2, ir-mode.c). */
struct vm_jit_ir_dead {
	uint32_t count;		/* the loops' heads */
	uint32_t words;		/* uint32_t's of one set of registers */
	uint32_t data[];	/* count offsets, then a set of dead registers for each, in the same order */
};

/* Tells whether a set of registers holds one. */
static inline int
vm_jit_ir_set_has(
	const uint32_t *set,
	uint32_t reg)
{
	if ((set[reg / 32U] & (1U << (reg % 32U))) != 0U)
		return 1;

	/* Not in it. */
	return 0;
}

/* The value a block ends with in a register, NONE when the register is not in the block's list. */
static inline uint32_t
vm_jit_ir_out_value(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t reg)
{
	const struct vm_jit_ir_entry *entry;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The list is in rising order of the registers: a binary search. */
	low = graph->blocks[block].outs;
	high = low + graph->blocks[block].out_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = &graph->entries[middle];
		if (entry->reg == reg)
			return entry->value;
		if (entry->reg < reg)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Not alive there. */
	return VM_JIT_IR_NONE;
}

/* The opcodes' table (ir-ops.c): one row for each, in the order of enum vm_opcode. */
extern const struct vm_jit_ir_opcode vm_jit_ir_opcodes[];

/* What the compilers ask of a unit and of a node (ir-ops.c). */
uint32_t vm_jit_ir_refusal(const struct vm_code *code, uint32_t max_words);
uint32_t vm_jit_ir_marks(const struct vm_jit_ir_node *node);
uint32_t vm_jit_ir_mem_reads(const struct vm_jit_ir_node *node);
uint32_t vm_jit_ir_mem_writes(const struct vm_jit_ir_node *node);
const char *vm_jit_ir_op_name(uint32_t op);

/* A unit's blocks, their order and the registers alive between them (ir-flow.c). */
int vm_jit_flow_make(struct vm_jit_flow *flow, const struct vm_code *code);
void vm_jit_flow_release(struct vm_jit_flow *flow);
void vm_jit_flow_before(const struct vm_jit_flow *flow, uint32_t block, uint32_t *rows);
uint32_t vm_jit_flow_order(struct vm_jit_flow *flow, uint32_t root, int handlers, uint32_t *order);

/*
 * The tables of a graph (ir.c).  vm_jit_ir_add_state and vm_jit_ir_add_outs
 * fill their entries with NONE and vm_jit_ir_add_node its arguments, for the
 * caller to write; they return 0, ENOMEM or E2BIG.  After a failure of
 * vm_jit_ir_link_preds the graph is only to be released.
 */
void vm_jit_ir_init(struct vm_jit_ir *graph);
void vm_jit_ir_release(struct vm_jit_ir *graph);
int vm_jit_ir_add_block(struct vm_jit_ir *graph, uint32_t kind, uint32_t *block);
int vm_jit_ir_add_node(struct vm_jit_ir *graph, uint32_t block, uint32_t op, uint32_t arg_count, uint32_t *node);
int vm_jit_ir_add_state(struct vm_jit_ir *graph, uint32_t pc, uint32_t count, uint32_t *state);
int vm_jit_ir_add_outs(struct vm_jit_ir *graph, uint32_t block, uint32_t count);
int vm_jit_ir_link_preds(struct vm_jit_ir *graph);
void vm_jit_ir_unlink(struct vm_jit_ir *graph, uint32_t node);
void vm_jit_ir_move_before(struct vm_jit_ir *graph, uint32_t node, uint32_t before);
void vm_jit_ir_dominators(struct vm_jit_ir *graph);

/* The graph of one entry of a unit, specialized when types is not NULL (ir-build.c). */
int vm_jit_ir_build(struct vm_jit_ir *graph, struct vm_jit_flow *flow, uint32_t pc, uint32_t kind, const struct vm_jit_ir_types *types);

/*
 * The specialization by the numbers' types (ir-type.c).  vm_jit_ir_plan says
 * what the instruction at pc becomes with the registers' values as they are;
 * vm_jit_ir_specialize then adds the nodes of a planned one, whose exits take
 * state, and gives its result.  vm_jit_ir_truth gives the truth a conditional
 * jump takes of a value, and vm_jit_ir_type_finish types the phis, folds the
 * checks on them and takes out the typed nodes nothing needs.  The adding
 * ones return 0, ENOMEM or E2BIG.
 */
void vm_jit_ir_plan(const struct vm_jit_ir_typing *typing, uint32_t pc, const uint32_t *current, struct vm_jit_ir_plan *plan);
int vm_jit_ir_specialize(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, const uint32_t *current,
			 const struct vm_jit_ir_plan *plan, uint32_t state, uint32_t *value);
int vm_jit_ir_truth(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, uint32_t value, uint32_t *truth);
int vm_jit_ir_type_finish(struct vm_jit_ir *graph, struct wb_arena *arena);
int vm_jit_ir_removable(const struct vm_jit_ir *graph, uint32_t node);

/*
 * The checks (ir-verify.c) and the walk of a graph beside its unit's
 * instructions (ir-walk.c).  They add what is wrong to a report the caller
 * has zeroed and return 0 or ENOMEM; a report of a call that returned ENOMEM
 * may hold only part of what is wrong and is thrown away.  The walk is for a
 * graph in which vm_jit_ir_verify counted nothing, of any rule.
 * vm_jit_ir_reads_count, which the two share and the builder does not use,
 * counts the registers the instruction at pc reads.
 */
void vm_jit_ir_report_add(struct vm_jit_ir_report *report, uint32_t rule, uint32_t block, uint32_t node, uint32_t pc);
int vm_jit_ir_verify(const struct vm_jit_ir *graph, struct vm_jit_ir_report *report);
int vm_jit_flow_verify(const struct vm_jit_flow *flow, struct vm_jit_ir_report *report);
int vm_jit_ir_walk(const struct vm_jit_ir *graph, struct vm_jit_ir_report *report);
uint32_t vm_jit_ir_reads_count(const struct vm_code *code, uint32_t pc);

/* The text of a flow and of a graph (ir-dump.c). */
int vm_jit_flow_dump(const struct vm_jit_flow *flow, struct wb_buffer *out);
int vm_jit_ir_dump(const struct vm_jit_ir *graph, struct wb_buffer *out);

#endif
