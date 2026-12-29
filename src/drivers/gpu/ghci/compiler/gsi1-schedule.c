/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GSI1 compiler's scheduling: the pure instructions sunk to their
 * readers, for a program that does not fit its registers as the parser
 * ordered it.
 *
 * A value lives from its definition to its last read, so a value made
 * long before it is read holds a register all that time.  An instruction
 * that only computes from its sources (the arithmetic, the comparisons,
 * the selections, a push-constant word, a uniform block's word and a
 * fragment input) can move down to just before the first instruction
 * that reads it.  The instructions are visited from the last one up, so
 * a chain that only feeds one reader moves down with it.  A program that
 * reads many uniform words at its start holds them all at once where the
 * parser put them, and holds each only from its read to its use once
 * sunk.
 *
 * The rules of the move:
 * - It never crosses the start or the end of a loop or of a skippable
 *   block: the instructions between the old and the new place run under
 *   the same EXEC, so the value is the same for every lane.  A first
 *   reader inside a block that starts later takes the instruction to just
 *   before that block, and the end of the block the instruction is in
 *   stops it there.
 * - It never crosses a definition of one of its sources (the MOVE into a
 *   loop variable): the sources read the same values where it lands.
 * - Only a value defined once (not a loop variable) moves.
 * - A uniform word never crosses a write to memory (a storage store, an
 *   atomic, an image store, a raw store or a raw atomic), a barrier or a
 *   fence: a shader cannot write a uniform block, but the same memory
 *   may be bound as a storage buffer too.
 */

#include "gsi1-private.h"

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/* The link past the last instruction, or before the first. */
#define GSI1_NO_LINK UINT32_MAX

static int movable(const struct drv_gpu_shader_ir *ir, const struct drv_gpu_shader_ir_inst *instruction, const uint8_t *definitions);
static uint32_t find_place(const struct drv_gpu_shader_ir_inst *list, const uint32_t *next, uint32_t at);
static int reads_value(const struct drv_gpu_shader_ir_inst *instruction, uint32_t value);
static int defines_value(const struct drv_gpu_shader_ir_inst *instruction, uint32_t value);
static int opens_block(const struct drv_gpu_shader_ir_inst *instruction);
static int closes_block(const struct drv_gpu_shader_ir_inst *instruction);
static int reads_memory(const struct drv_gpu_shader_ir_inst *instruction);
static int orders_memory(const struct drv_gpu_shader_ir_inst *instruction);

/*
 * Makes a copy of the instructions with each pure one moved down to its
 * first reader.
 *
 * Returns 0 with the copy in *instructions (the caller frees it with
 * kern_free()), or ENOMEM.
 */
int
gsi1_schedule_sink(
	const struct drv_gpu_shader_ir *ir,
	struct drv_gpu_shader_ir_inst **instructions)
{
	struct drv_gpu_shader_ir_inst *list;
	uint8_t *definitions;
	uint32_t *next;
	uint32_t *previous;
	uint32_t head;
	uint32_t index;
	uint32_t at;
	uint32_t place;
	uint32_t before;
	uint32_t node;
	uint32_t value;
	int defines;
	int can_move;

	/* Nothing is handed over until the copy is made. */
	*instructions = NULL;

	/* Allocates the copy of the instructions. */
	list = kern_calloc(ir->instruction_count + 1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* An empty program has nothing to move. */
	if (ir->instruction_count == 0U) {
		*instructions = list;
		return 0;
	}

	/*
	 * Allocates the count of each value's definitions, and the links of
	 * the order: an instruction moves by relinking it, without moving
	 * every instruction it passes.
	 */
	definitions = kern_calloc(ir->value_count + 1U, sizeof(*definitions));
	next = kern_calloc(ir->instruction_count, sizeof(*next));
	previous = kern_calloc(ir->instruction_count, sizeof(*previous));
	if (definitions == NULL || next == NULL || previous == NULL) {
		kern_free(previous);
		kern_free(next);
		kern_free(definitions);
		kern_free(list);
		return ENOMEM;
	}

	/* Links the instructions as the parser ordered them (GSI1_NO_LINK ends the list). */
	head = 0U;
	for (index = 0U; index < ir->instruction_count; index++) {
		previous[index] = index - 1U;
		next[index] = index + 1U;
	}
	previous[0] = GSI1_NO_LINK;
	next[ir->instruction_count - 1U] = GSI1_NO_LINK;

	/* Counts each value's definitions (two for a loop variable), up to two. */
	for (index = 0U; index < ir->instruction_count; index++) {
		defines = gsi1_ir_defines(&ir->instructions[index]);
		for (value = 0U; value < (uint32_t)defines; value++) {
			if (ir->instructions[index].dst + value >= ir->value_count)
				continue;
			if (definitions[ir->instructions[index].dst + value] < 2U)
				definitions[ir->instructions[index].dst + value]++;
		}

		/* A MOVE's target is a loop variable even when it is defined once. */
		if (ir->instructions[index].op == DRV_GPU_IR_MOVE && ir->instructions[index].dst < ir->value_count)
			definitions[ir->instructions[index].dst] = 2U;
	}

	/*
	 * From the last instruction up: each pure one moves down to its place.
	 * The instructions above the one being moved have not moved yet, so
	 * the parser's array still holds them.
	 */
	for (at = ir->instruction_count; at > 0U; at--) {
		index = at - 1U;
		can_move = movable(ir, &ir->instructions[index], definitions);
		if (can_move == 0)
			continue;

		/* The place it goes to: before the instruction `place`, unless it stays. */
		place = find_place(ir->instructions, next, index);
		if (place == GSI1_NO_LINK || place == next[index])
			continue;

		/* Takes the instruction out of the order. */
		if (previous[index] != GSI1_NO_LINK)
			next[previous[index]] = next[index];
		else
			head = next[index];
		if (next[index] != GSI1_NO_LINK)
			previous[next[index]] = previous[index];

		/* Puts it back just before the place. */
		before = previous[place];
		previous[index] = before;
		next[index] = place;
		previous[place] = index;
		if (before != GSI1_NO_LINK)
			next[before] = index;
		else
			head = index;
	}

	/* Copies the instructions in the order the links ended with. */
	node = head;
	index = 0U;
	while (node != GSI1_NO_LINK) {
		list[index] = ir->instructions[node];
		index++;
		node = next[node];
	}

	/* The counts and the links are only the scheduling's. */
	kern_free(previous);
	kern_free(next);
	kern_free(definitions);

	/* Succeeded: the caller owns the copy. */
	*instructions = list;
	return 0;
}

/*
 * Reports whether an instruction is pure and may move: it defines one
 * value, defined nowhere else, from its sources alone.
 */
static int
movable(
	const struct drv_gpu_shader_ir *ir,
	const struct drv_gpu_shader_ir_inst *instruction,
	const uint8_t *definitions)
{
	int defines;

	/* One value, of the program, defined only here. */
	defines = gsi1_ir_defines(instruction);
	if (defines != 1)
		return 0;
	if (instruction->dst >= ir->value_count)
		return 0;
	if (definitions[instruction->dst] != 1U)
		return 0;

	/*
	 * The operations that compute from their sources alone.  A fragment
	 * input interpolates the barycentrics, which stay put; a vertex input
	 * is a copy of its attribute's register, which would only live longer
	 * in its place.
	 */
	switch (instruction->op) {
	case DRV_GPU_IR_FADD:
	case DRV_GPU_IR_FSUB:
	case DRV_GPU_IR_FMUL:
	case DRV_GPU_IR_FMIN:
	case DRV_GPU_IR_FMAX:
	case DRV_GPU_IR_PACK_HALF:
	case DRV_GPU_IR_FNEG:
	case DRV_GPU_IR_FABS:
	case DRV_GPU_IR_RSQ:
	case DRV_GPU_IR_RCP:
	case DRV_GPU_IR_SQRT:
	case DRV_GPU_IR_EXP2:
	case DRV_GPU_IR_LOG2:
	case DRV_GPU_IR_SIN:
	case DRV_GPU_IR_COS:
	case DRV_GPU_IR_FLOOR:
	case DRV_GPU_IR_FRACT:
	case DRV_GPU_IR_FTRUNC:
	case DRV_GPU_IR_FROUND_EVEN:
	case DRV_GPU_IR_UNPACK_HALF:
	case DRV_GPU_IR_I2F:
	case DRV_GPU_IR_U2F:
	case DRV_GPU_IR_F2I:
	case DRV_GPU_IR_F2U:
	case DRV_GPU_IR_AND:
	case DRV_GPU_IR_OR:
	case DRV_GPU_IR_NOT:
	case DRV_GPU_IR_IADD:
	case DRV_GPU_IR_ISUB:
	case DRV_GPU_IR_IMUL:
	case DRV_GPU_IR_INEG:
	case DRV_GPU_IR_IAND:
	case DRV_GPU_IR_IOR:
	case DRV_GPU_IR_IXOR:
	case DRV_GPU_IR_INOT:
	case DRV_GPU_IR_SHL:
	case DRV_GPU_IR_SHR:
	case DRV_GPU_IR_ASR:
	case DRV_GPU_IR_UDIV:
	case DRV_GPU_IR_UMOD:
	case DRV_GPU_IR_IDIV:
	case DRV_GPU_IR_IREM:
	case DRV_GPU_IR_FLT:
	case DRV_GPU_IR_FGE:
	case DRV_GPU_IR_FEQ:
	case DRV_GPU_IR_FNEU:
	case DRV_GPU_IR_ILT:
	case DRV_GPU_IR_IGE:
	case DRV_GPU_IR_ULT:
	case DRV_GPU_IR_UGE:
	case DRV_GPU_IR_IEQ:
	case DRV_GPU_IR_INE:
	case DRV_GPU_IR_SELECT:
	case DRV_GPU_IR_LOAD_PUSH:
	case DRV_GPU_IR_LOAD_UBO:
	case DRV_GPU_IR_LOAD_UBO_INDIRECT:
		return 1;
	case DRV_GPU_IR_LOAD_INPUT:
		/* Only a fragment program's input moves. */
		if (ir->stage == DRV_GPU_STAGE_FRAGMENT)
			return 1;
		return 0;
	default:
		/* Anything else stays where it is. */
		return 0;
	}
}

/*
 * Finds where the instruction at `at` goes, following the links of the
 * order: the instruction it is put before.  Returns GSI1_NO_LINK when it
 * stays.
 */
static uint32_t
find_place(
	const struct drv_gpu_shader_ir_inst *list,
	const uint32_t *next,
	uint32_t at)
{
	const struct drv_gpu_shader_ir_inst *instruction;
	uint32_t sources[GSI1_MAX_SOURCES];
	uint32_t source_count;
	uint32_t depth;
	uint32_t block_start;
	uint32_t index;
	uint32_t source;
	int listed;
	int reads;
	int defines;
	int opens;
	int closes;
	int loads;

	/* The sources whose definitions the instruction must not cross. */
	instruction = &list[at];
	listed = gsi1_ir_sources(instruction, sources);
	source_count = 0U;
	if (listed > 0)
		source_count = (uint32_t)listed;
	loads = reads_memory(instruction);

	/* Walks down, following the blocks that start below the instruction. */
	depth = 0U;
	block_start = next[at];
	for (index = next[at]; index != GSI1_NO_LINK; index = next[index]) {
		/* The first reader: just before it, or before the block it is in. */
		reads = reads_value(&list[index], instruction->dst);
		if (reads != 0) {
			if (depth == 0U)
				return index;
			return block_start;
		}

		/* A definition of a source stops the walk the same way. */
		for (source = 0U; source < source_count; source++) {
			defines = defines_value(&list[index], sources[source]);
			if (defines == 0)
				continue;
			if (depth == 0U)
				return index;
			return block_start;
		}

		/* A read of memory stops at a write to memory or a barrier the same way. */
		if (loads != 0 && orders_memory(&list[index]) != 0) {
			if (depth == 0U)
				return index;
			return block_start;
		}

		/* A block that starts here: the first one at this depth is where a reader inside it sends the instruction. */
		opens = opens_block(&list[index]);
		if (opens != 0) {
			if (depth == 0U)
				block_start = index;
			depth++;
			continue;
		}

		/* The end of the instruction's own block stops it before the end. */
		closes = closes_block(&list[index]);
		if (closes != 0) {
			if (depth == 0U)
				return index;
			depth--;
		}
	}

	/* Nothing reads it: it stays (the lowering drops it). */
	return GSI1_NO_LINK;
}

/* Reports whether an instruction reads a value. */
static int
reads_value(
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t value)
{
	uint32_t sources[GSI1_MAX_SOURCES];
	uint32_t source;
	int count;

	/* The values it reads. */
	count = gsi1_ir_sources(instruction, sources);
	for (source = 0U; count > 0 && source < (uint32_t)count; source++) {
		if (sources[source] == value)
			return 1;
	}

	/* The value is not among them. */
	return 0;
}

/* Reports whether an instruction defines a value. */
static int
defines_value(
	const struct drv_gpu_shader_ir_inst *instruction,
	uint32_t value)
{
	int defines;

	/* The run of values it defines from its destination. */
	defines = gsi1_ir_defines(instruction);
	if (defines == 0)
		return 0;
	if (value < instruction->dst)
		return 0;
	if (value - instruction->dst >= (uint32_t)defines)
		return 0;

	/* The value is in the run. */
	return 1;
}

/* Reports whether an instruction starts a loop or a skippable block. */
static int
opens_block(
	const struct drv_gpu_shader_ir_inst *instruction)
{
	/* The two starts of a block. */
	if (instruction->op == DRV_GPU_IR_LOOP_BEGIN)
		return 1;
	if (instruction->op == DRV_GPU_IR_SKIP_BEGIN)
		return 1;

	/* Anything else is inside a block. */
	return 0;
}

/* Reports whether an instruction ends a loop or a skippable block. */
static int
closes_block(
	const struct drv_gpu_shader_ir_inst *instruction)
{
	/* The two ends of a block. */
	if (instruction->op == DRV_GPU_IR_LOOP_END)
		return 1;
	if (instruction->op == DRV_GPU_IR_SKIP_END)
		return 1;

	/* Anything else is inside a block. */
	return 0;
}

/* Reports whether a movable instruction reads memory (a uniform block's word). */
static int
reads_memory(
	const struct drv_gpu_shader_ir_inst *instruction)
{
	/* The two reads of a uniform block. */
	if (instruction->op == DRV_GPU_IR_LOAD_UBO)
		return 1;
	if (instruction->op == DRV_GPU_IR_LOAD_UBO_INDIRECT)
		return 1;

	/* The others compute from their sources. */
	return 0;
}

/* Reports whether an instruction writes memory or orders its accesses. */
static int
orders_memory(
	const struct drv_gpu_shader_ir_inst *instruction)
{
	/* The writes, barriers and fences a read of memory must not pass. */
	switch (instruction->op) {
	case DRV_GPU_IR_STORE_STORAGE:
	case DRV_GPU_IR_ATOMIC:
	case DRV_GPU_IR_IMAGE_WRITE:
	case DRV_GPU_IR_STORE_RAW:
	case DRV_GPU_IR_ATOMIC_RAW:
	case DRV_GPU_IR_BARRIER:
	case DRV_GPU_IR_FENCE:
		return 1;
	default:
		/* Anything else leaves memory as it was. */
		return 0;
	}
}
