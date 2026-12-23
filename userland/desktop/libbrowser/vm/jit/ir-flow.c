/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A code unit's flow (ir.h): its basic blocks, the order they are reached in
 * and the registers alive between them.
 *
 * A block begins at offset 0, at a jump's target, after an instruction that
 * does not go on to the next one, at a loop's head, at a handler's target and
 * at the first instruction at or past each end of a handler's range.  So
 * every instruction of a block is covered by the same handler.
 *
 * The registers alive are found by the backward equations of liveness over
 * the blocks.  An instruction that throws has not written its result, so a
 * handler's live registers are alive before the first such instruction of
 * the block.  What each instruction reads and writes comes from the table of
 * ir-ops.c alone.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <string.h>

/* The marks of a word of the code while the blocks are found. */
#define FLOW_INSN	0x1U	/* an instruction begins here */
#define FLOW_HEAD	0x2U	/* and a block */

/* The registers of one word of a set. */
#define FLOW_BITS	32U

/* The sets that each block's instructions give, worked out once: block_count sets each. */
struct flow_sets {
	uint32_t *use;		/* read before the block writes it */
	uint32_t *def;		/* written by the block */
	uint32_t *early;	/* written before the first instruction that may throw */
};

static int flow_build(struct vm_jit_flow *flow);
static int flow_mark(struct vm_jit_flow *flow, uint8_t *mark);
static int flow_instructions(const struct vm_code *code, uint8_t *mark);
static int flow_operands(const struct vm_code *code, uint32_t pc);
static int flow_register(const struct vm_code *code, uint32_t pc, uint32_t operand);
static int flow_cuts(const struct vm_code *code, uint8_t *mark);
static int flow_handler_cuts(const struct vm_code *code, uint8_t *mark);
static void flow_cut_from(const struct vm_code *code, uint8_t *mark, uint32_t offset);
static int flow_blocks(struct vm_jit_flow *flow, const uint8_t *mark);
static void flow_block_end(struct vm_jit_flow *flow, struct vm_jit_flow_block *block);
static uint32_t flow_handler_of(const struct vm_code *code, uint32_t offset);
static uint32_t flow_target(const struct vm_code *code, uint32_t pc);
static uint32_t flow_width(const struct vm_code *code, uint32_t pc);
static int flow_room(struct vm_jit_flow *flow);
static int flow_local_sets(struct vm_jit_flow *flow, struct flow_sets *sets);
static void flow_block_sets(const struct vm_jit_flow *flow, uint32_t block, struct flow_sets *sets, uint32_t *reads);
static int flow_solve(struct vm_jit_flow *flow, const struct flow_sets *sets);
static void flow_out(const struct vm_jit_flow *flow, uint32_t block, uint32_t *out);
static uint32_t flow_caught_word(const struct vm_jit_flow *flow, uint32_t block, uint32_t word);
static uint32_t flow_children(const struct vm_jit_flow *flow, uint32_t block, int handlers, uint32_t *children);
static void flow_add(uint32_t *set, uint32_t reg);
static void flow_drop(uint32_t *set, uint32_t reg);
static void flow_reads(const struct vm_code *code, uint32_t pc, uint32_t *set);
static uint32_t flow_writes(const struct vm_code *code, uint32_t pc, uint32_t *registers);

/*
 * Makes the flow of a code unit.  Returns 0, ENOMEM, E2BIG when the sets
 * would take too much room, or EINVAL for a unit with no instruction, an
 * unknown opcode, a jump or a handler's target that is no instruction, or a
 * register outside the frame (a handler's exception register too).  A
 * handler's range is not checked: what of it lies past the code covers no
 * instruction.  On a failure the flow is left empty and need not be released.
 */
int
vm_jit_flow_make(
	struct vm_jit_flow *flow,
	const struct vm_code *code)
{
	int error;

	/* An empty flow, whose arena every table comes from. */
	memset(flow, 0, sizeof(*flow));
	wb_arena_init(&flow->arena, 0);

	/* A unit with no instruction has no flow. */
	if (code->word_count == 0)
		return EINVAL;

	/* The unit the flow is of. */
	flow->code = code;

	/* The blocks, the order and the live registers. */
	error = flow_build(flow);
	if (error != 0) {
		vm_jit_flow_release(flow);
		return error;
	}

	/* Succeeded: the flow is made. */
	return 0;
}

/* Gives back a flow's memory and leaves it empty. */
void
vm_jit_flow_release(
	struct vm_jit_flow *flow)
{
	/* Everything it points at is in the arena. */
	wb_arena_release(&flow->arena);
	memset(flow, 0, sizeof(*flow));
}

/*
 * Writes into rows the registers alive before each instruction of a block:
 * the k-th set of rows is that of the block's k-th instruction.  rows has
 * room for insns * words words.  For a block that nothing reaches the same
 * equations are applied to empty sets; the answer means nothing.  The caller
 * makes sure that block is the number of one of the flow's blocks.
 */
void
vm_jit_flow_before(
	const struct vm_jit_flow *flow,
	uint32_t block,
	uint32_t *rows)
{
	const struct vm_jit_flow_block *entry;
	const struct vm_code *code;
	const uint32_t *after;
	uint32_t registers[2];
	uint32_t *row;
	uint32_t count;
	uint32_t index;
	uint32_t word;
	uint32_t pc;
	uint32_t written;
	uint32_t marks;

	/* The block's instructions. */
	entry = &flow->blocks[block];
	code = flow->code;

	/* Each instruction's offset, kept in the first word of its set until the set is worked out. */
	pc = entry->start;
	for (index = 0; index < entry->insns; index++) {
		rows[(size_t)index * flow->words] = pc;
		pc += flow_width(code, pc);
	}

	/* From the last instruction up: what is alive after it is the next one's set, or the block's out. */
	for (index = entry->insns; index > 0; index--) {
		row = &rows[(size_t)(index - 1U) * flow->words];
		pc = row[0];
		if (index == entry->insns)
			after = &flow->live_out[(size_t)block * flow->words];
		else
			after = &rows[(size_t)index * flow->words];

		/* What lives after, less what the instruction writes, with what it reads. */
		memcpy(row, after, (size_t)flow->words * sizeof(*row));
		count = flow_writes(code, pc, registers);
		for (written = 0; written < count; written++)
			flow_drop(row, registers[written]);
		flow_reads(code, pc, row);

		/* A throw goes to the handler before the instruction has written. */
		marks = vm_jit_ir_opcodes[code->words[pc]].marks;
		if ((marks & VM_JIT_IR_THROW) != 0U) {
			for (word = 0; word < flow->words; word++)
				row[word] |= flow_caught_word(flow, block, word);
		}
	}
}

/*
 * Writes into order the blocks reached from root in reverse postorder and
 * gives their number.  handlers says whether the edges to the handlers are
 * followed.  The successor that goes on comes first.  order has room for
 * every block; the flow's stack and marks are used.  The caller makes sure
 * that root is the number of one of the flow's blocks.
 */
uint32_t
vm_jit_flow_order(
	struct vm_jit_flow *flow,
	uint32_t root,
	int handlers,
	uint32_t *order)
{
	uint32_t children[3];
	uint32_t depth;
	uint32_t count;
	uint32_t found;
	uint32_t next;
	uint32_t block;
	uint32_t child;
	uint32_t index;
	uint32_t swap;

	/* Nothing has been seen yet; the root starts the walk. */
	memset(flow->seen, 0, flow->block_count);
	flow->seen[root] = 1;
	flow->stack[0] = root;
	flow->stack[1] = 0;
	depth = 1;
	count = 0;

	/* A depth-first walk that writes a block after all the blocks under it. */
	while (depth > 0) {
		block = flow->stack[2U * (depth - 1U)];
		next = flow->stack[2U * (depth - 1U) + 1U];
		found = flow_children(flow, block, handlers, children);

		/* Every child is done: the block is written. */
		if (next >= found) {
			order[count] = block;
			count++;
			depth--;
			continue;
		}

		/* The next child, walked unless it was seen. */
		flow->stack[2U * (depth - 1U) + 1U] = next + 1U;
		child = children[next];
		if (flow->seen[child] != 0)
			continue;
		flow->seen[child] = 1;
		flow->stack[2U * depth] = child;
		flow->stack[2U * depth + 1U] = 0;
		depth++;
	}

	/* The postorder reversed. */
	for (index = 0; index < count / 2U; index++) {
		swap = order[index];
		order[index] = order[count - 1U - index];
		order[count - 1U - index] = swap;
	}

	return count;
}

/* Makes every part of an empty flow in turn. */
static int
flow_build(
	struct vm_jit_flow *flow)
{
	struct flow_sets sets;
	uint8_t *mark;
	uint32_t index;
	int error;

	/* One mark a word of the code. */
	mark = wb_arena_zalloc(&flow->arena, flow->code->word_count);
	if (mark == NULL)
		return ENOMEM;

	/* The instructions and the block heads, then the blocks. */
	error = flow_mark(flow, mark);
	if (error != 0)
		return error;
	error = flow_blocks(flow, mark);
	if (error != 0)
		return error;

	/* The room for the sets and the walks. */
	error = flow_room(flow);
	if (error != 0)
		return error;

	/* The order from the first block, and each reached block's place in it. */
	flow->order_count = vm_jit_flow_order(flow, 0, 1, flow->order);
	for (index = 0; index < flow->order_count; index++)
		flow->blocks[flow->order[index]].number = index;

	/* What each block's instructions read and write, then the live registers. */
	error = flow_local_sets(flow, &sets);
	if (error != 0)
		return error;
	error = flow_solve(flow, &sets);
	if (error != 0)
		return error;

	/* Succeeded: the flow is complete. */
	return 0;
}

/* Marks where instructions and blocks begin. */
static int
flow_mark(
	struct vm_jit_flow *flow,
	uint8_t *mark)
{
	int error;

	/* Each instruction, whose operands are checked. */
	error = flow_instructions(flow->code, mark);
	if (error != 0)
		return error;

	/* The heads that jumps and ends give. */
	error = flow_cuts(flow->code, mark);
	if (error != 0)
		return error;

	/* The heads that the handlers give. */
	error = flow_handler_cuts(flow->code, mark);
	if (error != 0)
		return error;

	/* Succeeded: every block head is marked. */
	return 0;
}

/* Marks each instruction, checking that it is a known one whose operands are inside the code and the frame. */
static int
flow_instructions(
	const struct vm_code *code,
	uint8_t *mark)
{
	uint32_t pc;
	uint32_t width;
	uint32_t opcode;
	int error;

	/* Instruction after instruction. */
	pc = 0;
	while (pc < code->word_count) {
		/* An opcode of the table. */
		opcode = code->words[pc];
		if (opcode >= VM_OPCODE_COUNT)
			return EINVAL;

		/* Its operands are inside the code. */
		width = 1U + vm_opcodes[opcode].operand_count;
		if (width > code->word_count - pc)
			return EINVAL;

		/* Its registers are the frame's. */
		error = flow_operands(code, pc);
		if (error != 0)
			return error;

		/* It begins here. */
		mark[pc] |= FLOW_INSN;
		pc += width;
	}

	/* Succeeded: the instructions are marked. */
	return 0;
}

/* Checks that every register an instruction reads or writes is one of the frame's. */
static int
flow_operands(
	const struct vm_code *code,
	uint32_t pc)
{
	const struct vm_jit_ir_opcode *row;
	uint32_t operand;
	uint32_t first;
	uint32_t count;
	int error;

	/* The registers it reads one by one. */
	row = &vm_jit_ir_opcodes[code->words[pc]];
	for (operand = 1; operand <= VM_OPERANDS_MAX; operand++) {
		if ((row->reads & (1U << (operand - 1U))) == 0U)
			continue;
		error = flow_register(code, pc, operand);
		if (error != 0)
			return error;
	}

	/* The range of registers it reads stays inside the frame. */
	if (row->range != 0U) {
		first = code->words[pc + row->range];
		count = code->words[pc + row->range + 1U];
		if (count > code->register_count || first > code->register_count - count)
			return EINVAL;
	}

	/* The first result. */
	if (row->result != 0U) {
		error = flow_register(code, pc, row->result);
		if (error != 0)
			return error;
	}

	/* The second result. */
	if (row->second != 0U) {
		error = flow_register(code, pc, row->second);
		if (error != 0)
			return error;
	}

	/* Succeeded: the registers are in the frame. */
	return 0;
}

/* Checks that an operand's register is one of the frame's. */
static int
flow_register(
	const struct vm_code *code,
	uint32_t pc,
	uint32_t operand)
{
	/* The frame has register_count registers. */
	if (code->words[pc + operand] >= code->register_count)
		return EINVAL;

	return 0;
}

/* Marks the block heads that offset 0, the jumps, the ends of blocks and the loops' heads give. */
static int
flow_cuts(
	const struct vm_code *code,
	uint8_t *mark)
{
	const struct vm_jit_ir_opcode *row;
	uint32_t pc;
	uint32_t next;
	uint32_t target;

	/* The first instruction begins a block. */
	mark[0] |= FLOW_HEAD;

	/* What each instruction cuts. */
	for (pc = 0; pc < code->word_count; pc = next) {
		row = &vm_jit_ir_opcodes[code->words[pc]];
		next = pc + flow_width(code, pc);

		/* A jump's target is the head of a block, and is an instruction's. */
		if (row->flow == VM_JIT_FLOW_JUMP || row->flow == VM_JIT_FLOW_BRANCH || row->flow == VM_JIT_FLOW_NEXT) {
			target = flow_target(code, pc);
			if (target >= code->word_count || (mark[target] & FLOW_INSN) == 0U)
				return EINVAL;
			mark[target] |= FLOW_HEAD;
		}

		/* What goes on to the next instruction has one to go to. */
		if ((row->flow == VM_JIT_FLOW_STEP || row->flow == VM_JIT_FLOW_BRANCH || row->flow == VM_JIT_FLOW_NEXT) &&
		    next >= code->word_count)
			return EINVAL;

		/* After an instruction that does more than go on, a block begins. */
		if (row->flow != VM_JIT_FLOW_STEP && next < code->word_count)
			mark[next] |= FLOW_HEAD;

		/* A loop's head begins a block, so that a graph may be entered there. */
		if (code->words[pc] == VM_OP_LOOP_HINT)
			mark[pc] |= FLOW_HEAD;
	}

	/* Succeeded: the heads are marked. */
	return 0;
}

/* Marks the block heads that the handlers give. */
static int
flow_handler_cuts(
	const struct vm_code *code,
	uint8_t *mark)
{
	const struct vm_handler *handler;
	uint32_t index;

	/* Each handler's target and the two ends of its range. */
	for (index = 0; index < code->handler_count; index++) {
		handler = &code->handlers[index];

		/* The target is an instruction and the register is the frame's. */
		if (handler->handler >= code->word_count || (mark[handler->handler] & FLOW_INSN) == 0U)
			return EINVAL;
		if (handler->exception_register >= code->register_count)
			return EINVAL;
		mark[handler->handler] |= FLOW_HEAD;

		/* The range's ends may lie inside an instruction: the next head is meant. */
		flow_cut_from(code, mark, handler->start);
		flow_cut_from(code, mark, handler->end);
	}

	/* Succeeded: the handlers' heads are marked. */
	return 0;
}

/* Marks the head of a block at the first instruction at or past an offset, if there is one. */
static void
flow_cut_from(
	const struct vm_code *code,
	uint8_t *mark,
	uint32_t offset)
{
	/* The first instruction's head from the offset on. */
	while (offset < code->word_count) {
		if ((mark[offset] & FLOW_INSN) != 0U) {
			mark[offset] |= FLOW_HEAD;
			return;
		}
		offset++;
	}
}

/* Makes the blocks of the marked code, in the order of the bytecode, with their edges. */
static int
flow_blocks(
	struct vm_jit_flow *flow,
	const uint8_t *mark)
{
	const struct vm_code *code;
	struct vm_jit_flow_block *block;
	uint32_t pc;
	uint32_t count;
	uint32_t index;

	code = flow->code;

	/* The table that tells the block at an offset. */
	flow->block_of = wb_arena_alloc(&flow->arena, (size_t)code->word_count * sizeof(*flow->block_of));
	if (flow->block_of == NULL)
		return ENOMEM;

	/* One number a head, in order. */
	count = 0;
	for (pc = 0; pc < code->word_count; pc++) {
		flow->block_of[pc] = VM_JIT_IR_NONE;
		if ((mark[pc] & FLOW_HEAD) != 0U) {
			flow->block_of[pc] = count;
			count++;
		}
	}

	/* The blocks. */
	flow->block_count = count;
	flow->blocks = wb_arena_zalloc(&flow->arena, (size_t)count * sizeof(*flow->blocks));
	if (flow->blocks == NULL)
		return ENOMEM;

	/* Each instruction goes to the block that began last. */
	index = 0;
	block = NULL;
	for (pc = 0; pc < code->word_count; pc += flow_width(code, pc)) {
		if ((mark[pc] & FLOW_HEAD) != 0U) {
			index = flow->block_of[pc];
			block = &flow->blocks[index];
			block->start = pc;
			block->handler = flow_handler_of(code, pc);
			block->number = VM_JIT_IR_NONE;
			if (code->words[pc] == VM_OP_LOOP_HINT)
				block->flags |= VM_JIT_FLOW_LOOP;
		}

		/* The instruction is the block's last so far. */
		block->last = pc;
		block->end = pc + flow_width(code, pc);
		block->insns++;
		if ((vm_jit_ir_opcodes[code->words[pc]].marks & VM_JIT_IR_THROW) != 0U)
			block->flags |= VM_JIT_FLOW_THROWS;
	}

	/* The edges out of each block. */
	for (index = 0; index < count; index++) {
		block = &flow->blocks[index];
		flow_block_end(flow, block);
		if (block->insns > flow->insns_most)
			flow->insns_most = block->insns;
	}

	/* Succeeded: the blocks are made. */
	return 0;
}

/* Gives a block its successors, from the way control leaves its last instruction. */
static void
flow_block_end(
	struct vm_jit_flow *flow,
	struct vm_jit_flow_block *block)
{
	const struct vm_code *code;
	uint32_t kind;
	uint32_t next;
	uint32_t target;

	code = flow->code;
	kind = vm_jit_ir_opcodes[code->words[block->last]].flow;

	/* The next instruction's block comes first, then the target's. */
	block->succ_count = 0;
	if (kind == VM_JIT_FLOW_STEP || kind == VM_JIT_FLOW_BRANCH || kind == VM_JIT_FLOW_NEXT) {
		next = flow->block_of[block->end];
		block->succ[block->succ_count] = next;
		block->succ_count++;
	}

	/* The target, which a jump has alone. */
	if (kind == VM_JIT_FLOW_JUMP || kind == VM_JIT_FLOW_BRANCH || kind == VM_JIT_FLOW_NEXT) {
		target = flow_target(code, block->last);
		block->succ[block->succ_count] = flow->block_of[target];
		block->succ_count++;
	}
}

/* Gives the handler that takes a throw at an offset (the first of the code's that covers it), or NONE. */
static uint32_t
flow_handler_of(
	const struct vm_code *code,
	uint32_t offset)
{
	uint32_t index;

	/* The handlers in the order the unwinding looks at them. */
	for (index = 0; index < code->handler_count; index++) {
		if (code->handlers[index].start <= offset && offset < code->handlers[index].end)
			return index;
	}

	return VM_JIT_IR_NONE;
}

/* Gives a jump's target: the instruction's offset plus its operand, with the word's wrap. */
static uint32_t
flow_target(
	const struct vm_code *code,
	uint32_t pc)
{
	const struct vm_opcode_info *info;
	uint32_t operand;

	/* The operand that is a jump. */
	info = &vm_opcodes[code->words[pc]];
	for (operand = 0; operand < info->operand_count; operand++) {
		if (info->kinds[operand] == VM_OPERAND_JUMP)
			return pc + code->words[pc + 1U + operand];
	}

	/* An instruction with no jump operand has no target. */
	return VM_JIT_IR_NONE;
}

/* Gives the words an instruction takes. */
static uint32_t
flow_width(
	const struct vm_code *code,
	uint32_t pc)
{
	/* Its opcode and its operands. */
	return 1U + vm_opcodes[code->words[pc]].operand_count;
}

/* Takes the room for the live sets and the walks, refusing sets too large. */
static int
flow_room(
	struct vm_jit_flow *flow)
{
	uint64_t total;
	size_t bytes;

	/* The words of one set: at least one, so that no table is empty. */
	flow->words = flow->code->register_count / FLOW_BITS;
	if (flow->code->register_count % FLOW_BITS != 0U)
		flow->words++;
	if (flow->words == 0U)
		flow->words = 1U;

	/* The two sets of every block together. */
	total = (uint64_t)flow->block_count * flow->words * 2U;
	if (total > VM_JIT_FLOW_BITS_MAX)
		return E2BIG;

	/* The sets before every instruction of the longest block, which a caller takes room for. */
	total = (uint64_t)flow->insns_most * flow->words;
	if (total > VM_JIT_FLOW_BITS_MAX)
		return E2BIG;

	/* The two live sets. */
	bytes = (size_t)flow->block_count * flow->words * sizeof(uint32_t);
	flow->live_in = wb_arena_zalloc(&flow->arena, bytes);
	if (flow->live_in == NULL)
		return ENOMEM;
	flow->live_out = wb_arena_zalloc(&flow->arena, bytes);
	if (flow->live_out == NULL)
		return ENOMEM;

	/* The order, and what a walk over the blocks uses. */
	flow->order = wb_arena_alloc(&flow->arena, (size_t)flow->block_count * sizeof(*flow->order));
	if (flow->order == NULL)
		return ENOMEM;
	flow->stack = wb_arena_alloc(&flow->arena, (size_t)flow->block_count * 2U * sizeof(*flow->stack));
	if (flow->stack == NULL)
		return ENOMEM;
	flow->seen = wb_arena_alloc(&flow->arena, flow->block_count);
	if (flow->seen == NULL)
		return ENOMEM;

	/* Succeeded: the room is taken. */
	return 0;
}

/* Works out each block's read-before-written, written and written-before-throw sets. */
static int
flow_local_sets(
	struct vm_jit_flow *flow,
	struct flow_sets *sets)
{
	size_t bytes;
	uint32_t block;
	uint32_t *reads;

	/* Three sets a block, needed only while the equations are solved. */
	bytes = (size_t)flow->block_count * flow->words * sizeof(uint32_t);
	sets->use = wb_arena_zalloc(&flow->arena, bytes);
	if (sets->use == NULL)
		return ENOMEM;
	sets->def = wb_arena_zalloc(&flow->arena, bytes);
	if (sets->def == NULL)
		return ENOMEM;
	sets->early = wb_arena_zalloc(&flow->arena, bytes);
	if (sets->early == NULL)
		return ENOMEM;

	/* The set each instruction's reads are gathered in. */
	reads = wb_arena_alloc(&flow->arena, (size_t)flow->words * sizeof(*reads));
	if (reads == NULL)
		return ENOMEM;

	/* Each block's instructions in order. */
	for (block = 0; block < flow->block_count; block++)
		flow_block_sets(flow, block, sets, reads);

	/* Succeeded: the sets are made. */
	return 0;
}

/* Works out one block's local sets; reads is a set to work in. */
static void
flow_block_sets(
	const struct vm_jit_flow *flow,
	uint32_t block,
	struct flow_sets *sets,
	uint32_t *reads)
{
	const struct vm_jit_flow_block *entry;
	const struct vm_code *code;
	const struct vm_jit_ir_opcode *row;
	uint32_t registers[2];
	uint32_t *use;
	uint32_t *def;
	uint32_t *early;
	uint32_t pc;
	uint32_t index;
	uint32_t word;
	uint32_t count;
	uint32_t written;
	int thrown;

	entry = &flow->blocks[block];
	code = flow->code;
	use = &sets->use[(size_t)block * flow->words];
	def = &sets->def[(size_t)block * flow->words];
	early = &sets->early[(size_t)block * flow->words];

	/* Instruction after instruction; thrown is set from the first that may throw. */
	thrown = 0;
	pc = entry->start;
	for (index = 0; index < entry->insns; index++) {
		row = &vm_jit_ir_opcodes[code->words[pc]];

		/* What it reads that the block has not written yet. */
		memset(reads, 0, (size_t)flow->words * sizeof(*reads));
		flow_reads(code, pc, reads);
		for (word = 0; word < flow->words; word++)
			use[word] |= reads[word] & ~def[word];

		/* A throwing instruction has not written anything, and neither have those after it. */
		if ((row->marks & VM_JIT_IR_THROW) != 0U)
			thrown = 1;

		/* What it writes, and whether before any throw. */
		count = flow_writes(code, pc, registers);
		for (written = 0; written < count; written++) {
			flow_add(def, registers[written]);
			if (thrown == 0)
				flow_add(early, registers[written]);
		}

		pc += flow_width(code, pc);
	}
}

/* Solves the equations of liveness by passes over the order from its end until no set changes. */
static int
flow_solve(
	struct vm_jit_flow *flow,
	const struct flow_sets *sets)
{
	uint32_t *out;
	uint32_t *fresh;
	uint32_t *live_in;
	uint32_t *live_out;
	const uint32_t *use;
	const uint32_t *def;
	const uint32_t *early;
	uint32_t index;
	uint32_t block;
	uint32_t word;
	uint32_t caught;
	int changed;
	int differs;

	/* Two sets worked in: a block's out and its new in. */
	out = wb_arena_alloc(&flow->arena, (size_t)flow->words * sizeof(*out));
	if (out == NULL)
		return ENOMEM;
	fresh = wb_arena_alloc(&flow->arena, (size_t)flow->words * sizeof(*fresh));
	if (fresh == NULL)
		return ENOMEM;

	/* Passes until one changes nothing; the sets only grow, so this ends. */
	changed = 1;
	while (changed != 0) {
		changed = 0;
		flow->rounds++;

		/* From the last block of the order to the first. */
		for (index = flow->order_count; index > 0; index--) {
			block = flow->order[index - 1U];
			live_in = &flow->live_in[(size_t)block * flow->words];
			live_out = &flow->live_out[(size_t)block * flow->words];
			use = &sets->use[(size_t)block * flow->words];
			def = &sets->def[(size_t)block * flow->words];
			early = &sets->early[(size_t)block * flow->words];

			/* What the successors need. */
			flow_out(flow, block, out);
			memcpy(live_out, out, (size_t)flow->words * sizeof(*out));

			/* What the block reads, what passes through it, and what its handler needs. */
			for (word = 0; word < flow->words; word++) {
				caught = flow_caught_word(flow, block, word);
				fresh[word] = use[word] | (out[word] & ~def[word]) | (caught & ~early[word]);
			}

			/* A changed set asks for another pass. */
			differs = memcmp(live_in, fresh, (size_t)flow->words * sizeof(*fresh));
			if (differs != 0) {
				memcpy(live_in, fresh, (size_t)flow->words * sizeof(*fresh));
				changed = 1;
			}
		}
	}

	/* Succeeded: the sets are a fixed point. */
	return 0;
}

/* Gives the union of the successors' in sets; on the way a loop goes on, the loop's result is not needed. */
static void
flow_out(
	const struct vm_jit_flow *flow,
	uint32_t block,
	uint32_t *out)
{
	const struct vm_jit_flow_block *entry;
	const struct vm_jit_ir_opcode *row;
	const uint32_t *live;
	uint32_t index;
	uint32_t word;
	uint32_t result;
	uint32_t bits;
	uint32_t mask;

	entry = &flow->blocks[block];
	row = &vm_jit_ir_opcodes[flow->code->words[entry->last]];
	memset(out, 0, (size_t)flow->words * sizeof(*out));

	/* Each successor's in. */
	for (index = 0; index < entry->succ_count; index++) {
		live = &flow->live_in[(size_t)entry->succ[index] * flow->words];
		for (word = 0; word < flow->words; word++) {
			bits = live[word];

			/* The next value is written on the edge that goes on: nothing before needs that register there. */
			if (row->flow == VM_JIT_FLOW_NEXT && index == 0) {
				result = flow->code->words[entry->last + row->result];
				if (result / FLOW_BITS == word) {
					mask = 1U << (result % FLOW_BITS);
					bits &= ~mask;
				}
			}

			out[word] |= bits;
		}
	}
}

/*
 * Gives one word of the registers the handler of a block needs: those alive
 * at its target but for the one it receives the exception in; nothing for a
 * block that cannot throw or has no handler.
 */
static uint32_t
flow_caught_word(
	const struct vm_jit_flow *flow,
	uint32_t block,
	uint32_t word)
{
	const struct vm_jit_flow_block *entry;
	const struct vm_handler *handler;
	uint32_t target;
	uint32_t bits;

	entry = &flow->blocks[block];

	/* Only a block that throws into a handler. */
	if ((entry->flags & VM_JIT_FLOW_THROWS) == 0U)
		return 0;
	if (entry->handler == VM_JIT_IR_NONE)
		return 0;

	/* What is alive at the handler's target, less the exception's register. */
	handler = &flow->code->handlers[entry->handler];
	target = flow->block_of[handler->handler];
	bits = flow->live_in[(size_t)target * flow->words + word];
	if (handler->exception_register / FLOW_BITS == word)
		bits &= ~(1U << (handler->exception_register % FLOW_BITS));

	return bits;
}

/* Gives the blocks a block goes to in the order the walk takes them, so that the one that goes on comes out first. */
static uint32_t
flow_children(
	const struct vm_jit_flow *flow,
	uint32_t block,
	int handlers,
	uint32_t *children)
{
	const struct vm_jit_flow_block *entry;
	uint32_t count;
	uint32_t index;

	entry = &flow->blocks[block];
	count = 0;

	/* The handler's block first. */
	if (handlers != 0 && (entry->flags & VM_JIT_FLOW_THROWS) != 0U && entry->handler != VM_JIT_IR_NONE) {
		children[count] = flow->block_of[flow->code->handlers[entry->handler].handler];
		count++;
	}

	/* The successors, the second before the first. */
	for (index = entry->succ_count; index > 0; index--) {
		children[count] = entry->succ[index - 1U];
		count++;
	}

	return count;
}

/* Puts a register into a set. */
static void
flow_add(
	uint32_t *set,
	uint32_t reg)
{
	set[reg / FLOW_BITS] |= 1U << (reg % FLOW_BITS);
}

/* Takes a register out of a set. */
static void
flow_drop(
	uint32_t *set,
	uint32_t reg)
{
	set[reg / FLOW_BITS] &= ~(1U << (reg % FLOW_BITS));
}

/* Puts into a set every register an instruction reads: its operands and its range. */
static void
flow_reads(
	const struct vm_code *code,
	uint32_t pc,
	uint32_t *set)
{
	const struct vm_jit_ir_opcode *row;
	uint32_t operand;
	uint32_t count;
	uint32_t index;

	row = &vm_jit_ir_opcodes[code->words[pc]];

	/* The registers it names one by one. */
	for (operand = 1; operand <= VM_OPERANDS_MAX; operand++) {
		if ((row->reads & (1U << (operand - 1U))) != 0U)
			flow_add(set, code->words[pc + operand]);
	}

	/* The range, from the register an operand names, as many as the next operand says. */
	if (row->range != 0U) {
		count = code->words[pc + row->range + 1U];
		for (index = 0; index < count; index++)
			flow_add(set, code->words[pc + row->range] + index);
	}
}

/* Writes the registers an instruction writes, the second result first, and gives their number (up to two). */
static uint32_t
flow_writes(
	const struct vm_code *code,
	uint32_t pc,
	uint32_t *registers)
{
	const struct vm_jit_ir_opcode *row;
	uint32_t count;

	/* A loop's next value is written on the edge that goes on, not by the instruction itself. */
	row = &vm_jit_ir_opcodes[code->words[pc]];
	if (row->flow == VM_JIT_FLOW_NEXT)
		return 0;

	/* The second, then the first. */
	count = 0;
	if (row->second != 0U) {
		registers[count] = code->words[pc + row->second];
		count++;
	}
	if (row->result != 0U) {
		registers[count] = code->words[pc + row->result];
		count++;
	}

	return count;
}
