/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The check of a workgroup barrier in a loop some channel might not enter,
 * included by spirv.c.
 *
 * A loop of the IR runs its body at least once for a thread, and a BARRIER
 * waits once each time a thread passes it, whatever its channels' block
 * predicates are.  So the threads of a group reach a barrier the same number
 * of times when every loop around it runs the same number of passes in every
 * invocation: when the value each such loop goes round by (LOOP_END's source)
 * is the same in all of them.  The check reads the finished IR, where the
 * variables, the phis and the inlined functions are already values, and marks
 * a value as the same in every invocation only when it is computed from
 * inputs that are: constants, push constants, uniform blocks, the length of a
 * storage buffer, the workgroup's number, and arithmetic of such values.
 * Everything else -- the invocation's own number, the memory's contents, an
 * atomic, and any operation not listed -- may differ.
 *
 * The file is part of spirv.c's translation unit: it uses that file's types,
 * constants and helpers, and its functions are declared with the others at
 * the top of spirv.c.
 */

/*
 * The most passes over the IR the values are spread for: a module that has
 * not settled by then is refused.  Each pass carries a difference one step
 * further round a loop, and the module is the user's, so the work is bounded.
 */
#define BARRIER_PASSES 32U

/* The refusal of a barrier whose loops the check cannot tell alike. */
#define BARRIER_REASON "workgroup barrier in a loop not every invocation enters"

/*
 * How many sources an instruction computes its result from when the result is
 * the same in every invocation whenever the sources are; -1 for every other
 * instruction.
 */
static int
drv_gpu_spirv_uniform_sources(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* The operations listed give the same result for the same sources. */
	switch (inst->op) {
	case DRV_GPU_IR_CONST:
	case DRV_GPU_IR_ICONST:
	case DRV_GPU_IR_BOOL:
	case DRV_GPU_IR_LOAD_PUSH:
	case DRV_GPU_IR_LOAD_UBO:
	case DRV_GPU_IR_STORAGE_SIZE:
		/* A value the whole dispatch shares, from no source. */
		return 0;

	case DRV_GPU_IR_LOAD_SYSTEM:
		/* Only the workgroup's number is shared by the group. */
		if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_X)
			return 0;
		if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_Y)
			return 0;
		if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_Z)
			return 0;
		return -1;

	case DRV_GPU_IR_FNEG:
	case DRV_GPU_IR_FABS:
	case DRV_GPU_IR_FLOOR:
	case DRV_GPU_IR_FRACT:
	case DRV_GPU_IR_FTRUNC:
	case DRV_GPU_IR_FROUND_EVEN:
	case DRV_GPU_IR_NOT:
	case DRV_GPU_IR_INEG:
	case DRV_GPU_IR_INOT:
	case DRV_GPU_IR_I2F:
	case DRV_GPU_IR_U2F:
	case DRV_GPU_IR_F2I:
	case DRV_GPU_IR_F2U:
	case DRV_GPU_IR_MOVE:
	case DRV_GPU_IR_LOAD_UBO_INDIRECT:
		/* One source. */
		return 1;

	case DRV_GPU_IR_FADD:
	case DRV_GPU_IR_FSUB:
	case DRV_GPU_IR_FMUL:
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
		/* Two sources. */
		return 2;

	case DRV_GPU_IR_SELECT:
		/* The condition and the two values. */
		return 3;

	default:
		/*
		 * A load from memory, an atomic, a texture, an invocation's
		 * own number, or an operation added later.
		 */
		return -1;
	}
}

/*
 * Carries, in one pass over the IR, which values may differ between the
 * invocations: a result takes it from its sources, and a loop some
 * invocations leave before others gives it to every variable moved into
 * inside it.  `*changed` is nonzero when the pass marked a value.
 */
static int
drv_gpu_spirv_spread_varying(
	struct drv_gpu_spirv_parser *parser,
	uint8_t *varying,
	int *changed)
{
	const struct drv_gpu_shader_ir_inst *inst;
	const struct drv_gpu_shader_ir_inst *inner;
	struct drv_gpu_shader_ir *ir;
	uint32_t begin[MAX_LOOP_DEPTH];
	uint32_t depth;
	uint32_t index;
	uint32_t other;
	int sources;
	int source;

	ir = parser->ir;
	depth = 0U;
	*changed = 0;

	/* Walks the instructions from the first, keeping the loops open. */
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];

		/* A result of the listed operations differs when a source does. */
		sources = drv_gpu_spirv_uniform_sources(inst);
		if (sources >= 0 && varying[inst->dst] == 0U) {
			for (source = 0; source < sources; source++) {
				if (varying[inst->src[source]] == 0U)
					continue;
				varying[inst->dst] = 1U;
				*changed = 1;
			}
		}

		/* Remembers where each loop starts. */
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN) {
			if (depth >= MAX_LOOP_DEPTH)
				return EINVAL;
			begin[depth] = index;
			depth++;
			continue;
		}

		/* Only a loop's end decides how its channels leave. */
		if (inst->op != DRV_GPU_IR_LOOP_END)
			continue;
		if (depth == 0U)
			return EINVAL;
		depth--;

		/* Every channel going round alike leaves the variables alike. */
		if (varying[inst->src[0]] == 0U)
			continue;

		/*
		 * A channel that left keeps what its variables held then, so
		 * every variable moved into in the loop may differ.
		 */
		for (other = begin[depth]; other < index; other++) {
			inner = &ir->instructions[other];
			if (inner->op != DRV_GPU_IR_MOVE)
				continue;
			if (varying[inner->dst] != 0U)
				continue;
			varying[inner->dst] = 1U;
			*changed = 1;
		}
	}

	/* Succeeded: the pass is done. */
	return 0;
}

/*
 * Accepts or refuses the barriers lowered in a loop some channel might not
 * enter: each loop around such a barrier must go round by a value the same in
 * every invocation.  An accepted barrier loses its mark (the word offset of
 * its OpControlBarrier in `location`).
 */
static int
drv_gpu_spirv_check_barriers(
	struct drv_gpu_spirv_parser *parser)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_shader_ir *ir;
	uint8_t *varying;
	uint8_t loop_varies[MAX_LOOP_DEPTH];
	uint32_t depth;
	uint32_t varying_loops;
	uint32_t index;
	uint32_t pass;
	int changed;
	int sources;
	int error;

	ir = parser->ir;

	/* Every value may differ until it is shown to be computed from alike ones. */
	varying = kern_malloc(ir->value_count);
	if (varying == NULL)
		return ENOMEM;
	kern_memset(varying, 1, ir->value_count);
	for (index = 0U; index < ir->instruction_count; index++) {
		sources = drv_gpu_spirv_uniform_sources(&ir->instructions[index]);
		if (sources >= 0)
			varying[ir->instructions[index].dst] = 0U;
	}

	/* Spreads the differences until a pass marks nothing more. */
	changed = 1;
	for (pass = 0U; pass < BARRIER_PASSES && changed != 0; pass++) {
		error = drv_gpu_spirv_spread_varying(parser, varying, &changed);
		if (error != 0) {
			kern_free(varying);
			return error;
		}
	}

	/* Values that never settled refuse the first barrier to be checked. */
	if (changed != 0) {
		for (index = 0U; index < ir->instruction_count; index++) {
			inst = &ir->instructions[index];
			if (inst->op != DRV_GPU_IR_BARRIER || inst->location == 0U)
				continue;
			error = drv_gpu_spirv_refuse(parser, OP_CONTROL_BARRIER, inst->location, BARRIER_REASON);
			kern_free(varying);
			return error;
		}
	}

	/*
	 * Walks from the last instruction, so each loop's end, which says how
	 * it goes round, is met before the barriers in it.
	 */
	depth = 0U;
	varying_loops = 0U;
	error = 0;
	for (index = ir->instruction_count; index > 0U && error == 0; index--) {
		inst = &ir->instructions[index - 1U];
		if (inst->op == DRV_GPU_IR_LOOP_END) {
			/* Enters a loop from its end. */
			if (depth >= MAX_LOOP_DEPTH) {
				error = EINVAL;
				break;
			}
			loop_varies[depth] = varying[inst->src[0]];
			varying_loops += loop_varies[depth];
			depth++;
		} else if (inst->op == DRV_GPU_IR_LOOP_BEGIN) {
			/* Leaves it at its start. */
			if (depth == 0U) {
				error = EINVAL;
				break;
			}
			depth--;
			varying_loops -= loop_varies[depth];
		} else if (inst->op == DRV_GPU_IR_BARRIER && inst->location != 0U) {
			/* A marked barrier stands when no loop around it varies. */
			if (varying_loops != 0U) {
				error = drv_gpu_spirv_refuse(parser, OP_CONTROL_BARRIER, inst->location, BARRIER_REASON);
			} else {
				inst->location = 0U;
			}
		}
	}
	kern_free(varying);

	/* Reports the refusal, or a malformed stream. */
	if (error != 0)
		return error;

	/* Succeeded: every barrier is reached alike. */
	return 0;
}
