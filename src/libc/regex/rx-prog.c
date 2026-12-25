/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The programs made from the tree.
 */

#include "src/libc/regex/rx-prog.h"

#include <stdlib.h>
#include <string.h>

/* How many places the array of instructions and the array of programs start with. */
#define POOL_INST_ROOM_FIRST 16U
#define POOL_PROGRAM_ROOM_FIRST 2U

static int pool_emit(struct zed_rx_pool *pool, enum zed_rx_op op, uint32_t arg, size_t *index);
static int mark_before(struct zed_rx_pool *pool, int mark, uint32_t arg, uint32_t other, size_t *entry);
static int pool_grow_inst(struct zed_rx_pool *pool);
static int pool_reserve_program(struct zed_rx_pool *pool);
static int compile_node(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward, int relaxed, size_t *entry, size_t *leave);
static int compile_leaf(struct zed_rx_pool *pool, const struct zed_rx_node *node, size_t *entry, size_t *leave);
static int compile_backref(struct zed_rx_pool *pool, int relaxed, size_t *entry, size_t *leave);
static int compile_group(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward, int relaxed, size_t *entry, size_t *leave);
static int compile_cat(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward, int relaxed, size_t *entry, size_t *leave);
static int compile_alt(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward, int relaxed, size_t *entry, size_t *leave);
static int compile_repeat(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward, int relaxed, size_t *entry, size_t *leave);
static size_t node_leave(const struct zed_rx_node *node, int backward);

/*
 * Makes an empty pool.
 */
void
__zed_rx_pool_init(struct zed_rx_pool *pool)
{
	/* Starts with no instruction and no program. */
	memset(pool, 0, sizeof *pool);
}

/*
 * Appends the program of the whole tree to the pool.
 *
 * On failure the pool holds what it held before the call.
 */
int
__zed_rx_compile(struct zed_rx_pool *pool, struct zed_rx_tree *tree,
		int backward, int relaxed, size_t *number)
{
	struct zed_rx_program *program;
	size_t first;
	size_t entry;
	size_t leave;
	size_t match;
	int status;

	/* Makes room for the program first, so that nothing can fail once the instructions are made. */
	status = pool_reserve_program(pool);
	if (status != REG_OK)
		return status;

	/* Makes the part of the whole tree. */
	first = pool->count;
	status = compile_node(pool, tree->root, backward, relaxed, &entry, &leave);
	if (status != REG_OK) {
		/* The instructions made so far are taken back. */
		pool->count = first;
		return status;
	}

	/* Makes the end of the program. */
	status = pool_emit(pool, ZED_RX_OP_MATCH, 0, &match);
	if (status != REG_OK) {
		/* The instructions made so far are taken back. */
		pool->count = first;
		return status;
	}

	/* Leads the way out of the root to the end. */
	pool->inst[leave].next = (uint32_t)match;

	/* Records the program. */
	program = &pool->program[pool->program_count];
	program->first = first;
	program->count = pool->count - first;
	program->start = entry;
	program->backward = 0;
	if (backward != 0)
		program->backward = 1;

	/* Gives the program the next number. */
	*number = pool->program_count;
	pool->program_count++;

	/* Succeeded: the pool holds one more program. */
	return REG_OK;
}

/*
 * Makes the forward and the backward program of a finished tree.
 */
int
__zed_rx_plan(struct zed_rx_pool *pool, struct zed_rx_tree *tree)
{
	size_t number;
	int status;

	/* Makes the forward program, relaxed when the tree has back references. */
	status = __zed_rx_compile(pool, tree, 0, tree->has_backref, &number);
	if (status != REG_OK)
		return status;

	/* Makes the backward program the same way. */
	status = __zed_rx_compile(pool, tree, 1, tree->has_backref, &number);
	if (status != REG_OK)
		return status;

	/* Succeeded: both programs are in the pool. */
	return REG_OK;
}

/*
 * Frees every instruction and program of a pool; the pool is then empty.
 */
void
__zed_rx_pool_free(struct zed_rx_pool *pool)
{
	/* Gives the two arrays back. */
	free(pool->inst);
	free(pool->program);

	/* Leaves nothing behind, so that a second call finds nothing to free. */
	__zed_rx_pool_init(pool);
}

/* Appends one instruction that leads nowhere yet and stores its index. */
static int
pool_emit(struct zed_rx_pool *pool, enum zed_rx_op op, uint32_t arg,
		size_t *index)
{
	struct zed_rx_inst *inst;
	int status;

	/* Refuses an instruction past the most that all programs may have. */
	if (pool->count >= ZED_RX_PROGRAM_MAX)
		return REG_ESPACE;

	/* Makes room when the array is full. */
	if (pool->count == pool->room) {
		status = pool_grow_inst(pool);
		if (status != REG_OK)
			return status;
	}

	/* Writes the instruction; the caller sets where it leads. */
	inst = &pool->inst[pool->count];
	inst->op = (unsigned char)op;
	inst->icase = 0;
	inst->mark = ZED_RX_MARK_NONE;
	inst->arg = arg;
	inst->next = 0;
	inst->other = 0;

	/* Tells the caller where the instruction is. */
	*index = pool->count;
	pool->count++;

	/* Succeeded: the pool owns the instruction. */
	return REG_OK;
}

/* Doubles the room for instructions, never past the limit. */
static int
pool_grow_inst(struct zed_rx_pool *pool)
{
	struct zed_rx_inst *list;
	size_t room;

	/*
	 * Chooses the new size.  The room never passes the limit, so neither the
	 * doubling nor the size in bytes can overflow.
	 */
	if (pool->room == 0) {
		room = POOL_INST_ROOM_FIRST;
	} else {
		room = pool->room * 2;
	}
	if (room > ZED_RX_PROGRAM_MAX)
		room = ZED_RX_PROGRAM_MAX;

	/* Grows the array; the old one stays when this fails. */
	list = realloc(pool->inst, room * sizeof *list);
	if (list == NULL)
		return REG_ESPACE;

	pool->inst = list;
	pool->room = room;

	/* Succeeded: there is room for more instructions. */
	return REG_OK;
}

/* Makes room for one more program. */
static int
pool_reserve_program(struct zed_rx_pool *pool)
{
	struct zed_rx_program *list;
	size_t room;

	/* There is room already. */
	if (pool->program_count < pool->program_room)
		return REG_OK;

	/* Chooses the new size: twice the old one. */
	if (pool->program_room == 0) {
		room = POOL_PROGRAM_ROOM_FIRST;
	} else {
		room = pool->program_room * 2;
	}

	/* Refuses a list too long to be sized. */
	if (room > SIZE_MAX / sizeof *list)
		return REG_ESPACE;

	/* Grows the list; the old one stays when this fails. */
	list = realloc(pool->program, room * sizeof *list);
	if (list == NULL)
		return REG_ESPACE;

	pool->program = list;
	pool->program_room = room;

	/* Succeeded: there is room for another program. */
	return REG_OK;
}

/*
 * Makes the part of a node and records its entry and its exit for the direction.
 *
 * Every part ends in a JUMP of its own, its exit, which is the one way out of
 * the part and leads nowhere until the parent connects it.  The part from the
 * entry to the exit therefore accepts just what the node matches.  The
 * recursion goes as deep as the tree.
 *
 * Procedure referenced: Ken Thompson, "Programming Techniques: Regular
 * expression search algorithm", Communications of the ACM 11(6), June 1968,
 * pp. 419-422 (the program built from the parts of the subexpressions);
 * POSIX.1-2024 XBD 9.3.6 and 9.4.6 (concatenation and repetition of
 * expressions) and XBD 9.4.7 (ERE alternation).
 */
static int
compile_node(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward,
		int relaxed, size_t *entry, size_t *leave)
{
	int status;

	/* Makes the part that suits the kind of the node. */
	status = REG_ESPACE;
	switch (node->kind) {
	case ZED_RX_EMPTY:
	case ZED_RX_CHAR:
	case ZED_RX_ANY:
	case ZED_RX_SET:
	case ZED_RX_ASSERT:
		status = compile_leaf(pool, node, entry, leave);
		break;
	case ZED_RX_BACKREF:
		status = compile_backref(pool, relaxed, entry, leave);
		break;
	case ZED_RX_GROUP:
		status = compile_group(pool, node, backward, relaxed, entry, leave);
		break;
	case ZED_RX_CAT:
		status = compile_cat(pool, node, backward, relaxed, entry, leave);
		break;
	case ZED_RX_ALT:
		status = compile_alt(pool, node, backward, relaxed, entry, leave);
		break;
	case ZED_RX_OPT:
	case ZED_RX_STAR:
		status = compile_repeat(pool, node, backward, relaxed, entry, leave);
		break;
	}
	if (status != REG_OK)
		return status;

	/* A repetition that holds groups clears them as it begins, in the forward program. */
	if (backward == 0 && (node->flags & ZED_RX_NODE_ITERATION) != 0 && node->group_low < node->group_high) {
		status = mark_before(pool, ZED_RX_MARK_UNSET, (uint32_t)node->group_low, (uint32_t)node->group_high, entry);
		if (status != REG_OK)
			return status;
	}

	/* Records where the node's part of this program begins and ends. */
	if (backward != 0) {
		node->backward_entry = *entry;
		node->backward_exit = *leave;
	} else {
		node->forward_entry = *entry;
		node->forward_exit = *leave;
	}

	/* Succeeded: the node has its part. */
	return REG_OK;
}

/* Makes the part of a node with no child that is not a back reference. */
static int
compile_leaf(struct zed_rx_pool *pool, const struct zed_rx_node *node,
		size_t *entry, size_t *leave)
{
	enum zed_rx_op op;
	uint32_t arg;
	size_t first;
	int status;

	/* The empty string is the exit alone. */
	if (node->kind == ZED_RX_EMPTY) {
		status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
		if (status != REG_OK)
			return status;

		/* Succeeded: the part begins and ends at the one instruction. */
		*entry = *leave;
		return REG_OK;
	}

	/* Chooses the instruction and its argument from the kind. */
	arg = 0;
	if (node->kind == ZED_RX_CHAR) {
		op = ZED_RX_OP_CHAR;
		arg = (uint32_t)node->code;
	} else if (node->kind == ZED_RX_ANY) {
		op = ZED_RX_OP_ANY;
		if ((node->flags & ZED_RX_NODE_NO_NEWLINE) != 0)
			arg = 1;
	} else if (node->kind == ZED_RX_SET) {
		op = ZED_RX_OP_SET;
		arg = (uint32_t)node->value;
	} else {
		op = ZED_RX_OP_ASSERT;
		arg = (uint32_t)node->value;
	}

	/* Makes the instruction of the atom. */
	status = pool_emit(pool, op, arg, &first);
	if (status != REG_OK)
		return status;

	/* A character is compared without case when the node says so. */
	if (op == ZED_RX_OP_CHAR && (node->flags & ZED_RX_NODE_ICASE) != 0)
		pool->inst[first].icase = 1;

	/* Makes the exit and leads the atom to it. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;
	pool->inst[first].next = (uint32_t)*leave;

	/* Succeeded: the part begins at the atom. */
	*entry = first;
	return REG_OK;
}

/* Makes the part of a back reference in a relaxed program: any string. */
static int
compile_backref(struct zed_rx_pool *pool, int relaxed, size_t *entry,
		size_t *leave)
{
	size_t split;
	size_t any;
	int status;

	/*
	 * A program that is not relaxed cannot say what a back reference matches.
	 * No caller asks for one; it is refused as running out of room.
	 */
	if (relaxed == 0)
		return REG_ESPACE;

	/* Makes the loop: take one more character, or leave. */
	status = pool_emit(pool, ZED_RX_OP_SPLIT, 0, &split);
	if (status != REG_OK)
		return status;

	/* Makes the one character of any code. */
	status = pool_emit(pool, ZED_RX_OP_ANY_ALL, 0, &any);
	if (status != REG_OK)
		return status;

	/* Makes the exit. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;

	/* Connects the loop. */
	pool->inst[split].next = (uint32_t)any;
	pool->inst[split].other = (uint32_t)*leave;
	pool->inst[any].next = (uint32_t)split;

	/* Succeeded: the part begins at the choice. */
	*entry = split;
	return REG_OK;
}

/* Makes the part of a group: the part of its child and an exit of its own. */
static int
compile_group(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward,
		int relaxed, size_t *entry, size_t *leave)
{
	size_t child_leave;
	int status;

	/* Makes the part of the child. */
	status = compile_node(pool, node->child[0], backward, relaxed, entry, &child_leave);
	if (status != REG_OK)
		return status;

	/* Makes the exit and leads the child to it. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;
	pool->inst[child_leave].next = (uint32_t)*leave;

	/* The forward program writes where the group begins and ends. */
	if (backward == 0) {
		pool->inst[*leave].mark = ZED_RX_MARK_CLOSE;
		pool->inst[*leave].arg = (uint32_t)node->value;
		status = mark_before(pool, ZED_RX_MARK_OPEN, (uint32_t)node->value, 0, entry);
		if (status != REG_OK)
			return status;
	}

	/* Succeeded: the part begins at the group's start. */
	return REG_OK;
}

/*
 * Puts a marked JUMP before the instruction *entry and makes it the entry.  The
 * mark says what passing the instruction does to the groups; it is kept in the
 * program so that a table made of the program need not look at the tree.
 */
static int
mark_before(struct zed_rx_pool *pool, int mark, uint32_t arg, uint32_t other,
		size_t *entry)
{
	size_t jump;
	int status;

	/* Makes the JUMP that carries the mark. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, arg, &jump);
	if (status != REG_OK)
		return status;

	/* Writes the mark and leads the JUMP to the old entry. */
	pool->inst[jump].mark = (unsigned char)mark;
	pool->inst[jump].other = other;
	pool->inst[jump].next = (uint32_t)*entry;
	*entry = jump;

	/* Succeeded: the part begins at the mark. */
	return REG_OK;
}

/*
 * Makes the part of a concatenation: the parts of the children one after
 * another, in the opposite order for a backward program.
 */
static int
compile_cat(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward,
		int relaxed, size_t *entry, size_t *leave)
{
	struct zed_rx_node *child;
	size_t child_entry;
	size_t child_leave;
	size_t previous;
	size_t i;
	int status;

	/* Makes each child's part and leads the one before it into it. */
	previous = 0;
	for (i = 0;
	     i < node->child_count;
	     i++) {
		if (backward != 0) {
			child = node->child[node->child_count - 1 - i];
		} else {
			child = node->child[i];
		}

		status = compile_node(pool, child, backward, relaxed, &child_entry, &child_leave);
		if (status != REG_OK)
			return status;

		/* The first part is where the whole begins. */
		if (i == 0) {
			*entry = child_entry;
		} else {
			pool->inst[previous].next = (uint32_t)child_entry;
		}

		/* The next child is connected to the way out of this one. */
		previous = child_leave;
	}

	/* Makes the exit and leads the last child to it. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;
	pool->inst[previous].next = (uint32_t)*leave;

	/* Succeeded: the children follow one another. */
	return REG_OK;
}

/*
 * Makes the part of an alternation: a chain of choices, one branch each, the
 * last choice leading to the last two.
 */
static int
compile_alt(struct zed_rx_pool *pool, struct zed_rx_node *node, int backward,
		int relaxed, size_t *entry, size_t *leave)
{
	size_t first_split;
	size_t split;
	size_t last;
	size_t child_entry;
	size_t child_leave;
	size_t i;
	int status;

	/*
	 * Makes one choice fewer than there are branches, one after another, each
	 * leading on to the next.
	 */
	last = node->child_count - 1;
	first_split = pool->count;
	for (i = 0;
	     i < last;
	     i++) {
		status = pool_emit(pool, ZED_RX_OP_SPLIT, 0, &split);
		if (status != REG_OK)
			return status;
		if (i > 0)
			pool->inst[split - 1].other = (uint32_t)split;
	}

	/* Makes each branch and gives it to its choice; the last one takes the other way of the last choice. */
	for (i = 0;
	     i < node->child_count;
	     i++) {
		status = compile_node(pool, node->child[i], backward, relaxed, &child_entry, &child_leave);
		if (status != REG_OK)
			return status;

		if (i < last) {
			pool->inst[first_split + i].next = (uint32_t)child_entry;
		} else {
			pool->inst[first_split + last - 1].other = (uint32_t)child_entry;
		}
	}

	/* Makes the exit. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;

	/* Leads every branch to the exit. */
	for (i = 0;
	     i < node->child_count;
	     i++) {
		child_leave = node_leave(node->child[i], backward);
		pool->inst[child_leave].next = (uint32_t)*leave;
	}

	/* Succeeded: the part begins at the first choice. */
	*entry = first_split;
	return REG_OK;
}

/* Makes the part of an optional child (OPT) or a child any number of times (STAR). */
static int
compile_repeat(struct zed_rx_pool *pool, struct zed_rx_node *node,
		int backward, int relaxed, size_t *entry, size_t *leave)
{
	size_t split;
	size_t child_entry;
	size_t child_leave;
	int status;

	/* Makes the choice between the child and leaving. */
	status = pool_emit(pool, ZED_RX_OP_SPLIT, 0, &split);
	if (status != REG_OK)
		return status;

	/* Makes the part of the child. */
	status = compile_node(pool, node->child[0], backward, relaxed, &child_entry, &child_leave);
	if (status != REG_OK)
		return status;

	/* Makes the exit. */
	status = pool_emit(pool, ZED_RX_OP_JUMP, 0, leave);
	if (status != REG_OK)
		return status;

	/* Connects the choice. */
	pool->inst[split].next = (uint32_t)child_entry;
	pool->inst[split].other = (uint32_t)*leave;

	/* The child leaves an OPT, and goes back to the choice in a STAR. */
	if (node->kind == ZED_RX_STAR) {
		pool->inst[child_leave].next = (uint32_t)split;
	} else {
		pool->inst[child_leave].next = (uint32_t)*leave;
	}

	/* Succeeded: the part begins at the choice. */
	*entry = split;
	return REG_OK;
}

/* Gives the exit of a node's part in the program of one direction. */
static size_t
node_leave(const struct zed_rx_node *node, int backward)
{
	/* The two directions keep their exits apart. */
	if (backward != 0)
		return node->backward_exit;

	/* The forward exit. */
	return node->forward_exit;
}
