/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which blocks of the scalar shader IR a thread may jump over (see skip.h).
 */
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>

#include "skip.h"

/*
 * The most IR instructions a shader may have for its skippable regions to be
 * checked; a longer one runs every region.  The check walks the
 * rest of the shader once per region.
 */
#define SKIP_MAX_INSTRUCTIONS	16384U

/* How deep skip_bool_table() follows ANDs, ORs and NOTs. */
#define SKIP_MAX_DEPTH	16U

/*
 * The Booleans a region check works out truth tables over, at most, and the
 * 64-bit words of one table (one entry per assignment of the atoms).
 */
#define SKIP_ATOMS	8U
#define SKIP_WORDS	4U

/* The check of one shader, and of one region of it at a time. */
struct skip_check {
	/* The shader. */
	const struct drv_gpu_shader_ir *ir;

	/* What the backend asks for beside the proof (DRV_GPU_IR_SKIP_*). */
	uint32_t flags;

	/* Per value: made inside the region being checked, or from such a value. */
	uint32_t *taint;

	/* Per value: the instruction that defines it, plus one; zero for none. */
	uint32_t *def;

	/* Per value: the channels it may be garbage on, SKIP_WORDS words each. */
	uint64_t *garbage;

	/* The Booleans the region's tables are over. */
	uint32_t atoms[SKIP_ATOMS];
	uint32_t atom_count;
};

static uint32_t skip_short_end(const struct skip_check *check, uint32_t begin, uint32_t end);
static int skip_region(struct skip_check *check, uint32_t begin, uint32_t end);
static int skip_constant(const struct skip_check *check, const struct drv_gpu_shader_ir_inst *inst);
static void skip_mark_constants(const struct skip_check *check, uint32_t begin, uint32_t end, uint32_t *ok);
static int skip_volatile_load(const struct drv_gpu_shader_ir_inst *inst);
static int skip_garbage(struct skip_check *check, const struct drv_gpu_shader_ir_inst *inst, uint64_t garbage[SKIP_WORDS]);
static const uint64_t *skip_value_garbage(const struct skip_check *check, uint32_t value);
static int skip_loop_mask(const struct skip_check *check, uint32_t value, uint32_t *start);
static int skip_bool_table(struct skip_check *check, uint32_t value, uint64_t table[SKIP_WORDS], uint32_t depth);
static int skip_reads_memory(const struct skip_check *check, const struct drv_gpu_shader_ir_inst *inst);
static int skip_reads_quad(const struct skip_check *check, const struct drv_gpu_shader_ir_inst *inst);
static int skip_table_within(const uint64_t table[SKIP_WORDS], const uint64_t within[SKIP_WORDS]);

/*
 * Returns how many values an instruction reads: its operands, and the guard
 * of a guarded texture message after them (see drv_gpu_ir_source()).
 */
uint32_t
drv_gpu_ir_sources(
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t operands;

	/* The operands the operation names. */
	operands = drv_gpu_ir_operands(inst);

	/* A guard is read last. */
	if (inst->guard != 0U)
		return operands + 1U;

	/* Succeeded: only the operands. */
	return operands;
}

/* Returns how many of an instruction's src[] name values. */
uint32_t
drv_gpu_ir_operands(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* The operation decides how many sources it reads. */
	switch (inst->op) {
	case DRV_GPU_IR_STORE_OUTPUT:
	case DRV_GPU_IR_FNEG:
	case DRV_GPU_IR_RSQ:
	case DRV_GPU_IR_SIN:
	case DRV_GPU_IR_COS:
	case DRV_GPU_IR_RCP:
	case DRV_GPU_IR_SQRT:
	case DRV_GPU_IR_EXP2:
	case DRV_GPU_IR_LOG2:
	case DRV_GPU_IR_FABS:
	case DRV_GPU_IR_FLOOR:
	case DRV_GPU_IR_FRACT:
	case DRV_GPU_IR_NOT:
	case DRV_GPU_IR_KILL:
	case DRV_GPU_IR_FTRUNC:
	case DRV_GPU_IR_FROUND_EVEN:
	case DRV_GPU_IR_INEG:
	case DRV_GPU_IR_INOT:
	case DRV_GPU_IR_I2F:
	case DRV_GPU_IR_U2F:
	case DRV_GPU_IR_F2I:
	case DRV_GPU_IR_F2U:
	case DRV_GPU_IR_MOVE:
	case DRV_GPU_IR_LOOP_END:
	case DRV_GPU_IR_DDX:
	case DRV_GPU_IR_DDX_FINE:
	case DRV_GPU_IR_DDY:
	case DRV_GPU_IR_DDY_FINE:
	case DRV_GPU_IR_UNPACK_HALF:
	case DRV_GPU_IR_SKIP_BEGIN:
	case DRV_GPU_IR_LOAD_UBO_INDIRECT:
		return 1U;

	case DRV_GPU_IR_LOAD_STORAGE:
	case DRV_GPU_IR_LOAD_SHARED:
		/* The offset, and the predicate of a predicated load. */
		return 1U + inst->component;

	case DRV_GPU_IR_ATOMIC:
		/* The offset and the value, the comparator of a compare and exchange, then a predicate. */
		if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
			return 3U + inst->component;
		return 2U + inst->component;

	case DRV_GPU_IR_FADD:
	case DRV_GPU_IR_FSUB:
	case DRV_GPU_IR_FMUL:
	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_FMIN:
	case DRV_GPU_IR_FMAX:
	case DRV_GPU_IR_FLT:
	case DRV_GPU_IR_FGE:
	case DRV_GPU_IR_FEQ:
	case DRV_GPU_IR_FNEU:
	case DRV_GPU_IR_AND:
	case DRV_GPU_IR_OR:
	case DRV_GPU_IR_IADD:
	case DRV_GPU_IR_ISUB:
	case DRV_GPU_IR_IMUL:
	case DRV_GPU_IR_UDIV:
	case DRV_GPU_IR_UMOD:
	case DRV_GPU_IR_IDIV:
	case DRV_GPU_IR_IREM:
	case DRV_GPU_IR_IAND:
	case DRV_GPU_IR_IOR:
	case DRV_GPU_IR_IXOR:
	case DRV_GPU_IR_SHL:
	case DRV_GPU_IR_SHR:
	case DRV_GPU_IR_ASR:
	case DRV_GPU_IR_ILT:
	case DRV_GPU_IR_IGE:
	case DRV_GPU_IR_ULT:
	case DRV_GPU_IR_UGE:
	case DRV_GPU_IR_IEQ:
	case DRV_GPU_IR_INE:
	case DRV_GPU_IR_PACK_HALF:
		return 2U;

	case DRV_GPU_IR_SELECT:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_SAMPLE_LOD:
		return 3U;

	case DRV_GPU_IR_TEXTURE:
		/* A texture message reads its run of parameters. */
		return inst->src[1];

	case DRV_GPU_IR_STORE_STORAGE:
	case DRV_GPU_IR_STORE_SHARED:
		/* The offset and the word, and the predicate of a predicated store. */
		return 2U + inst->component;

	case DRV_GPU_IR_LOAD_RAW:
		/* The address's two words, and the predicate of a predicated load. */
		return 2U + inst->component;

	case DRV_GPU_IR_STORE_RAW:
		/* The address's two words and the value, and the predicate of a predicated store. */
		return 3U + inst->component;

	case DRV_GPU_IR_ATOMIC_RAW:
		/* The address's two words and the value, the comparator of a compare and exchange, then a predicate. */
		if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
			return 4U + inst->component;
		return 3U + inst->component;

	case DRV_GPU_IR_LOAD_VERTEX_INPUT:
		/* The vertex's number when it is chosen at run time. */
		if (inst->immediate == DRV_GPU_IR_VERTEX_DYNAMIC)
			return 1U;
		return 0U;

	case DRV_GPU_IR_EMIT_VERTEX:
	case DRV_GPU_IR_END_PRIMITIVE:
		/* The predicate of an emit or an end under one. */
		return inst->component;

	default:
		break;
	}

	/* Constants, loads, loop starts and unknown operations read no value. */
	return 0U;
}

/*
 * Returns the value an instruction reads as its index-th source: src[index],
 * or for a texture message the index-th value of its run; the source after
 * the operands is a guard.
 */
uint32_t
drv_gpu_ir_source(
	const struct drv_gpu_shader_ir_inst *inst,
	uint32_t index)
{
	uint32_t operands;

	/* The source after the operands is the guard, stored plus one. */
	operands = drv_gpu_ir_operands(inst);
	if (inst->guard != 0U && index == operands)
		return inst->guard - 1U;

	/* A texture message's parameters are consecutive values from src[0]. */
	if (inst->op == DRV_GPU_IR_TEXTURE)
		return inst->src[0] + index;

	/* Succeeded: any other instruction names each source. */
	return inst->src[index];
}

/* Returns how many consecutive values an instruction defines from its dst. */
uint32_t
drv_gpu_ir_results(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* A sample defines four; a store, a discard, a loop mark or a no-op none; anything else one. */
	switch (inst->op) {
	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_SAMPLE_LOD:
	case DRV_GPU_IR_TEXTURE:
		return 4U;

	case DRV_GPU_IR_STORE_OUTPUT:
	case DRV_GPU_IR_STORE_STORAGE:
	case DRV_GPU_IR_STORE_SHARED:
	case DRV_GPU_IR_STORE_RAW:
	case DRV_GPU_IR_BARRIER:
	case DRV_GPU_IR_FENCE:
	case DRV_GPU_IR_KILL:
	case DRV_GPU_IR_NOP:
	case DRV_GPU_IR_LOOP_BEGIN:
	case DRV_GPU_IR_LOOP_END:
	case DRV_GPU_IR_SKIP_BEGIN:
	case DRV_GPU_IR_SKIP_END:
	case DRV_GPU_IR_EMIT_VERTEX:
	case DRV_GPU_IR_END_PRIMITIVE:
		return 0U;

	default:
		break;
	}

	/* Succeeded: one value. */
	return 1U;
}

/*
 * Decides which skippable regions (SKIP_BEGIN .. SKIP_END, one block of the
 * parser each) are really skipped: each is checked by
 * skip_region().  A shader longer than SKIP_MAX_INSTRUCTIONS
 * skips none.
 */
void
drv_gpu_ir_skip_regions(
	const struct drv_gpu_shader_ir *ir,
	uint32_t flags,
	uint32_t *ok)
{
	struct skip_check check;
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t end;
	uint32_t value;
	uint32_t results;
	int sound;

	/* Nothing is skipped until proven safe. */
	for (index = 0U; index < ir->instruction_count; index++)
		ok[index] = 0U;

	/* A long shader is not checked. */
	if (ir->instruction_count > SKIP_MAX_INSTRUCTIONS)
		return;

	/* The check's tables: the garbage, then the taint and the definitions in one allocation; without them nothing is skipped. */
	kern_memset(&check, 0, sizeof(check));
	check.ir = ir;
	check.flags = flags;
	check.garbage = kern_calloc((size_t)ir->value_count * SKIP_WORDS + 1U, sizeof(uint64_t));
	if (check.garbage == NULL)
		return;
	check.taint = kern_calloc((size_t)ir->value_count * 2U + 1U, sizeof(uint32_t));
	if (check.taint == NULL) {
		kern_free(check.garbage);
		return;
	}

	/* The definitions are the second half of the taint's allocation. */
	check.def = check.taint + ir->value_count;

	/* The instruction that defines each value, plus one (zero for none). */
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];
		results = drv_gpu_ir_results(inst);
		for (value = inst->dst; results != 0U && value < ir->value_count; value++, results--) {
			if (check.def[value] == 0U)
				check.def[value] = index + 1U;
		}
	}

	/* Checks each region: from its SKIP_BEGIN to the next SKIP_END. */
	for (index = 0U; index < ir->instruction_count; index++) {
		if (ir->instructions[index].op != DRV_GPU_IR_SKIP_BEGIN)
			continue;

		/* Its end; a region without one is not skipped. */
		for (end = index + 1U; end < ir->instruction_count; end++) {
			if (ir->instructions[end].op == DRV_GPU_IR_SKIP_END)
				break;
			if (ir->instructions[end].op == DRV_GPU_IR_SKIP_BEGIN)
				break;
		}

		/* A region is a SKIP_BEGIN closed by its own SKIP_END, with nothing opened in between. */
		if (end >= ir->instruction_count || ir->instructions[end].op != DRV_GPU_IR_SKIP_END)
			continue;

		/* Leaves out of it the selections and the output writes at its end, for a backend that closes it before them. */
		end = skip_short_end(&check, index, end);

		/* Skipped only when what leaves it is proven masked; the backend is told where it ends. */
		sound = skip_region(&check, index, end);
		if (!sound)
			continue;
		ok[index] = end;
		skip_mark_constants(&check, index, end, ok);
	}

	/* The tables are needed no more. */
	kern_free(check.garbage);
	kern_free(check.taint);
}

/*
 * Returns where the region from SKIP_BEGIN `begin` to SKIP_END `end` may
 * end earlier: before the selections and the output writes it closes with.
 *
 * A branch that writes an output ends with a selection between its own
 * value and the one before it, and the write of the selection, which every
 * channel needs.  Run for every thread they cost little, and the long part
 * before them can be skipped.  Returns `end` for a backend that closes a
 * region only at its SKIP_END.
 */
static uint32_t
skip_short_end(
	const struct skip_check *check,
	uint32_t begin,
	uint32_t end)
{
	enum drv_gpu_shader_ir_op op;

	/* Only where the backend asks for it. */
	if ((check->flags & DRV_GPU_IR_SKIP_SHORT_END) == 0U)
		return end;

	/* Steps back over the selections and the output writes. */
	while (end > begin + 1U) {
		op = check->ir->instructions[end - 1U].op;
		if (op != DRV_GPU_IR_SELECT && op != DRV_GPU_IR_STORE_OUTPUT)
			break;
		end--;
	}

	/* Succeeded: the first instruction every thread runs. */
	return end;
}

/*
 * Reports whether the region from SKIP_BEGIN `begin` up to, not with,
 * instruction `end` may be skipped: when a thread skips it, no channel is in its predicate P, so a
 * channel where P holds does not exist, and a value the region would have
 * made may only be seen on such channels.
 *
 * Booleans are worked out as truth tables over the comparisons and other
 * Booleans they are made of (at most SKIP_ATOMS "atoms").  Each
 * value made in the region is garbage on every channel; each value made
 * from garbage records the table of the channels it may be garbage on (a
 * selection only where it takes the garbage, an AND only where the other
 * side is true, an OR only where it is false).  A value whose garbage is
 * confined to channels inside P is clean.  The region may not be skipped
 * when garbage outside P could reach an output, a storage, shared-memory or
 * raw store, an atomic, a raw load, a discard, a loop move, a loop end or
 * another region's predicate, or when its body has an effect that is not
 * under P (a volatile raw load is one) or a workgroup barrier or a fence
 * (every thread of the group must reach a barrier).  Returns 1 when it may be
 * skipped.
 */
static int
skip_region(
	struct skip_check *check,
	uint32_t begin,
	uint32_t end)
{
	const struct drv_gpu_shader_ir *ir;
	const struct drv_gpu_shader_ir_inst *inst;
	uint64_t inside[SKIP_WORDS];
	uint64_t garbage[SKIP_WORDS];
	uint64_t table[SKIP_WORDS];
	uint32_t index;
	uint32_t value;
	uint32_t results;
	uint32_t operands;
	int volatile_load;
	int memory;
	int constant;
	int known;
	int clean;
	int word;

	/* The shader being compiled. */
	ir = check->ir;

	/* No atom yet, nothing garbage yet. */
	check->atom_count = 0U;
	for (value = 0U; value < ir->value_count; value++)
		check->taint[value] = 0U;

	/* The channels of P. */
	known = skip_bool_table(check, ir->instructions[begin].src[0], inside, 0U);
	if (!known)
		return 0;

	/* The body: effects only under P, and every value it makes is garbage everywhere. */
	for (index = begin + 1U; index < end; index++) {
		inst = &ir->instructions[index];

		/*
		 * A loop, a loop move, an output write or a geometry shader's emit
		 * or end inside is not skipped over; nor a workgroup barrier, which
		 * every thread of the group must reach, nor a fence.
		 */
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN ||
		    inst->op == DRV_GPU_IR_LOOP_END ||
		    inst->op == DRV_GPU_IR_MOVE ||
		    inst->op == DRV_GPU_IR_STORE_OUTPUT ||
		    inst->op == DRV_GPU_IR_EMIT_VERTEX ||
		    inst->op == DRV_GPU_IR_END_PRIMITIVE ||
		    inst->op == DRV_GPU_IR_BARRIER ||
		    inst->op == DRV_GPU_IR_FENCE)
			return 0;

		/* A discard must be under P. */
		if (inst->op == DRV_GPU_IR_KILL) {
			known = skip_bool_table(check, inst->src[0], table, 0U);
			if (!known)
				return 0;
			clean = skip_table_within(table, inside);
			if (!clean)
				return 0;
		}

		/* A storage or shared-memory store must be predicated on something under P. */
		if (inst->op == DRV_GPU_IR_STORE_STORAGE || inst->op == DRV_GPU_IR_STORE_SHARED) {
			if (inst->component == 0U)
				return 0;
			known = skip_bool_table(check, inst->src[2], table, 0U);
			if (!known)
				return 0;
			clean = skip_table_within(table, inside);
			if (!clean)
				return 0;
		}

		/* So must a raw store or atomic, and a volatile raw load, whose predicate is its last source. */
		volatile_load = skip_volatile_load(inst);
		if (inst->op == DRV_GPU_IR_STORE_RAW ||
		    inst->op == DRV_GPU_IR_ATOMIC_RAW ||
		    volatile_load != 0) {
			if (inst->component == 0U)
				return 0;
			operands = drv_gpu_ir_operands(inst);
			known = skip_bool_table(check, inst->src[operands - 1U], table, 0U);
			if (!known)
				return 0;
			clean = skip_table_within(table, inside);
			if (!clean)
				return 0;
		}

		/* So must an atomic, whose predicate is its last source. */
		if (inst->op == DRV_GPU_IR_ATOMIC) {
			if (inst->component == 0U)
				return 0;
			operands = drv_gpu_ir_operands(inst);
			known = skip_bool_table(check, inst->src[operands - 1U], table, 0U);
			if (!known)
				return 0;
			clean = skip_table_within(table, inside);
			if (!clean)
				return 0;
		}

		/* A constant is there for a thread that jumps, when the backend makes it first. */
		constant = skip_constant(check, inst);
		if (constant != 0)
			continue;

		/* Marks what it makes as garbage on every channel. */
		results = drv_gpu_ir_results(inst);
		for (value = inst->dst; results != 0U && value < ir->value_count; value++, results--) {
			check->taint[value] = 1U;
			for (word = 0; word < (int)SKIP_WORDS; word++)
				check->garbage[(size_t)value * SKIP_WORDS + (size_t)word] = ~(uint64_t)0;
		}
	}

	/* After it: follows the garbage in order. */
	for (index = end; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];

		/* Where the instruction's results may be garbage; nothing when it reads none. */
		known = skip_garbage(check, inst, garbage);
		results = drv_gpu_ir_results(inst);

		/* Garbage confined to P's channels does not exist: the results are clean. */
		clean = 1;
		if (known)
			clean = skip_table_within(garbage, inside);

		/*
		 * Garbage that could be seen must not reach an effect or control; a
		 * raw load is one whatever reads its word, since its address and
		 * predicate reach memory, and so is a load of a buffer for a backend
		 * that asks for it.
		 */
		memory = skip_reads_memory(check, inst);
		if (!clean &&
		    (memory != 0 ||
		     inst->op == DRV_GPU_IR_LOAD_RAW ||
		     inst->op == DRV_GPU_IR_STORE_RAW ||
		     inst->op == DRV_GPU_IR_ATOMIC_RAW ||
		     inst->op == DRV_GPU_IR_STORE_OUTPUT ||
		     inst->op == DRV_GPU_IR_EMIT_VERTEX ||
		     inst->op == DRV_GPU_IR_END_PRIMITIVE ||
		     inst->op == DRV_GPU_IR_STORE_STORAGE ||
		     inst->op == DRV_GPU_IR_STORE_SHARED ||
		     inst->op == DRV_GPU_IR_ATOMIC ||
		     inst->op == DRV_GPU_IR_KILL ||
		     inst->op == DRV_GPU_IR_MOVE ||
		     inst->op == DRV_GPU_IR_LOOP_END ||
		     inst->op == DRV_GPU_IR_SKIP_BEGIN))
			return 0;

		/* Records the results' garbage (a loop move may make a value clean again). */
		for (value = inst->dst; results != 0U && value < ir->value_count; value++, results--) {
			check->taint[value] = 0U;
			if (clean)
				continue;
			check->taint[value] = 1U;
			for (word = 0; word < (int)SKIP_WORDS; word++)
				check->garbage[(size_t)value * SKIP_WORDS + (size_t)word] = garbage[word];
		}
	}

	/* Succeeded: nothing the region makes is seen where it could exist. */
	return 1;
}

/* Says whether an instruction only makes a constant, for a backend that makes the constants read after a region before its jump. */
static int
skip_constant(
	const struct skip_check *check,
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* Only where the backend asks for it. */
	if ((check->flags & DRV_GPU_IR_SKIP_CONSTANTS_FIRST) == 0U)
		return 0;

	/* A float, an integer or a Boolean constant reads nothing. */
	if (inst->op == DRV_GPU_IR_CONST || inst->op == DRV_GPU_IR_ICONST || inst->op == DRV_GPU_IR_BOOL)
		return 1;

	/* Anything else is made where it stands. */
	return 0;
}

/* Marks in `ok` the constants of the proven region from `begin` up to `end` that something reads after it. */
static void
skip_mark_constants(
	const struct skip_check *check,
	uint32_t begin,
	uint32_t end,
	uint32_t *ok)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t source;
	uint32_t sources;
	uint32_t value;
	uint32_t def;
	int constant;

	/* Looks at what every instruction after the region reads. */
	for (index = end; index < check->ir->instruction_count; index++) {
		inst = &check->ir->instructions[index];
		sources = drv_gpu_ir_sources(inst);
		for (source = 0U; source < sources; source++) {
			value = drv_gpu_ir_source(inst, source);
			if (value >= check->ir->value_count)
				continue;

			/* Made in the region, by an instruction that makes a constant. */
			def = check->def[value];
			if (def <= begin + 1U || def > end)
				continue;
			constant = skip_constant(check, &check->ir->instructions[def - 1U]);
			if (constant != 0)
				ok[def - 1U] = 1U;
		}
	}
}

/* Says whether an instruction is a raw load that must happen even when nothing reads it. */
static int
skip_volatile_load(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* Only a LOAD_RAW carries the mark beside its size. */
	if (inst->op != DRV_GPU_IR_LOAD_RAW)
		return 0;
	if ((inst->immediate & DRV_GPU_IR_RAW_VOLATILE) == 0U)
		return 0;

	/* Succeeded: a volatile load. */
	return 1;
}

/*
 * Works out where an instruction's results may be garbage, from the garbage
 * of what it reads.  Returns 0 when it reads no garbage (clean), 1 with the
 * table in `garbage` otherwise.
 */
static int
skip_garbage(
	struct skip_check *check,
	const struct drv_gpu_shader_ir_inst *inst,
	uint64_t garbage[SKIP_WORDS])
{
	uint64_t condition[SKIP_WORDS];
	uint64_t other[SKIP_WORDS];
	const uint64_t *first;
	const uint64_t *second;
	uint32_t sources;
	uint32_t source;
	uint32_t read;
	int tainted;
	int quad;
	int known;
	int word;

	/* Nothing garbage until a source is. */
	tainted = 0;
	for (word = 0; word < (int)SKIP_WORDS; word++)
		garbage[word] = 0U;

	/* A value outside the IR is refused where it is lowered; nothing is known of it here. */
	if ((inst->op == DRV_GPU_IR_SELECT || inst->op == DRV_GPU_IR_AND || inst->op == DRV_GPU_IR_OR) &&
	    (inst->src[0] >= check->ir->value_count || inst->src[1] >= check->ir->value_count)) {
		for (word = 0; word < (int)SKIP_WORDS; word++)
			garbage[word] = ~(uint64_t)0;
		return 1;
	}

	/* A selection by a clean condition: the garbage of each side where it is taken. */
	if (inst->op == DRV_GPU_IR_SELECT && check->taint[inst->src[0]] == 0U) {
		first = skip_value_garbage(check, inst->src[1]);
		second = skip_value_garbage(check, inst->src[2]);
		if (first == NULL && second == NULL)
			return 0;

		/* The condition's channels; an unknown condition takes either side anywhere. */
		known = skip_bool_table(check, inst->src[0], condition, 0U);
		for (word = 0; word < (int)SKIP_WORDS; word++) {
			if (!known)
				condition[word] = ~(uint64_t)0;
			if (first != NULL)
				garbage[word] |= first[word] & condition[word];
			if (!known)
				condition[word] = 0U;
			if (second != NULL)
				garbage[word] |= second[word] & ~condition[word];
		}

		/* Garbage where the chosen side's is. */
		return 1;
	}

	/* An AND is garbage only where the other side is true; an OR only where it is false. */
	if ((inst->op == DRV_GPU_IR_AND || inst->op == DRV_GPU_IR_OR) &&
	    (check->taint[inst->src[0]] == 0U || check->taint[inst->src[1]] == 0U)) {
		first = skip_value_garbage(check, inst->src[0]);
		read = inst->src[1];
		if (first == NULL) {
			first = skip_value_garbage(check, inst->src[1]);
			read = inst->src[0];
		}

		/* Neither side garbage: the result is clean. */
		if (first == NULL)
			return 0;

		/* The clean side's channels; an unknown one leaves the garbage everywhere. */
		known = skip_bool_table(check, read, other, 0U);
		for (word = 0; word < (int)SKIP_WORDS; word++) {
			if (!known) {
				garbage[word] = first[word];
			} else if (inst->op == DRV_GPU_IR_AND) {
				garbage[word] = first[word] & other[word];
			} else {
				garbage[word] = first[word] & ~other[word];
			}
		}

		/* Garbage where the garbage side decides. */
		return 1;
	}

	/* Anything else is garbage wherever a source is. */
	sources = drv_gpu_ir_sources(inst);
	for (source = 0U; source < sources; source++) {
		read = drv_gpu_ir_source(inst, source);
		first = skip_value_garbage(check, read);
		if (first == NULL)
			continue;
		tainted = 1;
		for (word = 0; word < (int)SKIP_WORDS; word++)
			garbage[word] |= first[word];
	}

	/* A derivative is garbage on a channel whose neighbour's operand is: the tables do not know neighbours, so it is garbage everywhere. */
	quad = skip_reads_quad(check, inst);
	if (tainted && quad != 0) {
		for (word = 0; word < (int)SKIP_WORDS; word++)
			garbage[word] = ~(uint64_t)0;
	}

	/* Reports whether it read garbage. */
	return tainted;
}

/* Says whether an instruction reads a buffer or the shared memory, for a backend that asks that no garbage reaches such an offset. */
static int
skip_reads_memory(
	const struct skip_check *check,
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* Only where the backend asks for it. */
	if ((check->flags & DRV_GPU_IR_SKIP_CLEAN_LOADS) == 0U)
		return 0;

	/* The loads at an offset of the program's own. */
	if (inst->op == DRV_GPU_IR_LOAD_STORAGE || inst->op == DRV_GPU_IR_LOAD_SHARED)
		return 1;

	/* Anything else reads no buffer at such an offset. */
	return 0;
}

/* Says whether a channel's result depends on its neighbours' operands, for a backend that asks that no garbage reaches them. */
static int
skip_reads_quad(
	const struct skip_check *check,
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* Only where the backend asks for it, and only a fragment shader has neighbours. */
	if ((check->flags & DRV_GPU_IR_SKIP_CLEAN_QUADS) == 0U || check->ir->stage != DRV_GPU_STAGE_FRAGMENT)
		return 0;

	/* The derivatives, and the texture messages that choose their level by one. */
	switch (inst->op) {
	case DRV_GPU_IR_DDX:
	case DRV_GPU_IR_DDX_FINE:
	case DRV_GPU_IR_DDY:
	case DRV_GPU_IR_DDY_FINE:
	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_TEXTURE:
		return 1;

	default:
		break;
	}

	/* Anything else is worked out in each channel alone. */
	return 0;
}

/* Returns the garbage table of a value, or NULL for a clean one (or one outside the IR). */
static const uint64_t *
skip_value_garbage(
	const struct skip_check *check,
	uint32_t value)
{
	/* A value outside the IR, or a clean one, has no garbage. */
	if (value >= check->ir->value_count)
		return NULL;
	if (check->taint[value] == 0U)
		return NULL;

	/* Succeeded: its table. */
	return &check->garbage[(size_t)value * SKIP_WORDS];
}

/*
 * Says whether `value` is a loop's mask: a loop variable first moved from
 * `*start`, a Boolean that is no loop variable itself, and moved afterwards
 * only from an AND of itself with something.  A channel true in it is then
 * true in `*start`.
 */
static int
skip_loop_mask(
	const struct skip_check *check,
	uint32_t value,
	uint32_t *start)
{
	const struct drv_gpu_shader_ir_inst *inst;
	const struct drv_gpu_shader_ir_inst *made;
	uint32_t index;
	uint32_t def;

	/* Only where the backend asks for it. */
	if ((check->flags & DRV_GPU_IR_SKIP_LOOP_MASKS) == 0U)
		return 0;

	/* The first move, and what it moves: made once, before it. */
	index = check->def[value] - 1U;
	*start = check->ir->instructions[index].src[0];
	if (*start >= check->ir->value_count)
		return 0;
	def = check->def[*start];
	if (def == 0U || def > index || check->ir->instructions[def - 1U].op == DRV_GPU_IR_MOVE)
		return 0;

	/* Every later move takes an AND of the mask itself. */
	for (index++; index < check->ir->instruction_count; index++) {
		inst = &check->ir->instructions[index];
		if (inst->op != DRV_GPU_IR_MOVE || inst->dst != value)
			continue;
		if (inst->src[0] >= check->ir->value_count)
			return 0;
		def = check->def[inst->src[0]];
		if (def == 0U || def > index)
			return 0;
		made = &check->ir->instructions[def - 1U];
		if (made->op != DRV_GPU_IR_AND || (made->src[0] != value && made->src[1] != value))
			return 0;
	}

	/* Succeeded: the mask only loses channels. */
	return 1;
}

/*
 * Works out the truth table of a clean Boolean over the atoms of the region
 * check: an AND, OR or NOT of Booleans is combined, a constant is all true
 * or all false, and any other Boolean is an atom (a new one while there is
 * room).  Returns 0 when the table cannot be made (too many atoms, too deep,
 * or a value outside the IR).
 */
static int
skip_bool_table(
	struct skip_check *check,
	uint32_t value,
	uint64_t table[SKIP_WORDS],
	uint32_t depth)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint64_t left[SKIP_WORDS];
	uint64_t right[SKIP_WORDS];
	uint32_t def;
	uint32_t atom;
	uint32_t entry;
	uint32_t start;
	int entered;
	int known;
	int word;

	/* Too deep, or a value outside the IR. */
	if (depth >= SKIP_MAX_DEPTH || value >= check->ir->value_count)
		return 0;

	/* A Boolean made by an AND, OR, NOT or constant is combined. */
	def = check->def[value];
	inst = NULL;
	if (def != 0U)
		inst = &check->ir->instructions[def - 1U];

	/* A constant: all true or all false. */
	if (inst != NULL && inst->op == DRV_GPU_IR_BOOL) {
		for (word = 0; word < (int)SKIP_WORDS; word++) {
			table[word] = 0U;
			if (inst->immediate != 0U)
				table[word] = ~(uint64_t)0;
		}

		/* The constant's table is known. */
		return 1;
	}

	/* NOT, AND and OR of their operands' tables. */
	if (inst != NULL && (inst->op == DRV_GPU_IR_NOT || inst->op == DRV_GPU_IR_AND || inst->op == DRV_GPU_IR_OR)) {
		known = skip_bool_table(check, inst->src[0], left, depth + 1U);
		if (!known)
			return 0;
		if (inst->op != DRV_GPU_IR_NOT) {
			known = skip_bool_table(check, inst->src[1], right, depth + 1U);
			if (!known)
				return 0;
		}

		/* Combined channel by channel. */
		for (word = 0; word < (int)SKIP_WORDS; word++) {
			if (inst->op == DRV_GPU_IR_NOT) {
				table[word] = ~left[word];
			} else if (inst->op == DRV_GPU_IR_AND) {
				table[word] = left[word] & right[word];
			} else {
				table[word] = left[word] | right[word];
			}
		}

		/* The combination's table is known. */
		return 1;
	}

	/* The channels still in a loop are some of those that entered it: the entering ones' table and the value's own atom. */
	entered = 0;
	if (inst != NULL && inst->op == DRV_GPU_IR_MOVE)
		entered = skip_loop_mask(check, value, &start);
	if (entered) {
		known = skip_bool_table(check, start, left, depth + 1U);
		if (!known)
			entered = 0;
	}

	/* Any other Boolean is an atom: found, or added while there is room. */
	for (atom = 0U; atom < check->atom_count; atom++) {
		if (check->atoms[atom] == value)
			break;
	}

	/* A new atom takes the next slot; more than the tables hold is unknown. */
	if (atom == check->atom_count) {
		if (check->atom_count >= SKIP_ATOMS)
			return 0;
		check->atoms[atom] = value;
		check->atom_count++;
	}

	/* The atom is true on the table's entries whose bit `atom` is set. */
	for (word = 0; word < (int)SKIP_WORDS; word++)
		table[word] = 0U;
	for (entry = 0U; entry < 64U * SKIP_WORDS; entry++) {
		if (((entry >> atom) & 1U) != 0U)
			table[entry / 64U] |= (uint64_t)1 << (entry % 64U);
	}

	/* A loop's channels are within the ones that entered it. */
	for (word = 0; entered && word < (int)SKIP_WORDS; word++)
		table[word] &= left[word];

	/* Succeeded: the atom's table. */
	return 1;
}

/* Reports whether every entry true in `table` is also true in `within`. */
static int
skip_table_within(
	const uint64_t table[SKIP_WORDS],
	const uint64_t within[SKIP_WORDS])
{
	int word;

	/* An entry of the table outside `within` breaks it. */
	for (word = 0; word < (int)SKIP_WORDS; word++) {
		if ((table[word] & ~within[word]) != 0U)
			return 0;
	}

	/* Succeeded: the table is within. */
	return 1;
}
