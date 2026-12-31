/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compute part of the SPIR-V parser, included by spirv.c.
 *
 * A GLCompute entry point is a compute shader: its workgroup size comes from
 * the LocalSize or LocalSizeId execution mode, its built-in inputs
 * (LocalInvocationId, LocalInvocationIndex, WorkgroupId, NumWorkgroups and
 * GlobalInvocationId) are read with LOAD_SYSTEM or computed from it, and it
 * reaches memory through storage buffers, whose words it may also change
 * indivisibly (OpAtomic*).  gl_NumWorkGroups is three words in memory the
 * dispatch places: the parser gives them a storage buffer of the set
 * DRV_GPU_IR_SYSTEM_SET, so the code generator reads them as it reads any
 * storage buffer.
 *
 * A Workgroup variable is shared memory: the parser lays the
 * variables out one after the other in a natural layout of its own (a
 * scalar 4 bytes, a vector 4 n, an array its elements one after the other,
 * a structure its members in order: SPIR-V gives Workgroup variables no
 * Offset or ArrayStride), and every access is a LOAD_SHARED, STORE_SHARED
 * or ATOMIC of the group's memory -- never forwarded, since another
 * invocation may have written the word.  OpControlBarrier of the workgroup
 * is a BARRIER after the fences its semantics ask for; OpMemoryBarrier and
 * the ordering semantics of an atomic are FENCEs.
 *
 * The file is part of spirv.c's translation unit: it uses that file's types,
 * constants and helpers, and its functions are declared with the others at
 * the top of spirv.c.
 */

/*
 * The execution modes the parser interprets (Khronos SPIR-V spec, section 3.6).
 */
#define EXECUTION_MODE_LOCAL_SIZE 17U

/* A fragment shader's tests before it runs (SPIR-V spec, section 3.6). */
#define EXECUTION_MODE_EARLY_FRAGMENT_TESTS 9U
#define EXECUTION_MODE_LOCAL_SIZE_ID 38U

/*
 * The largest workgroup along x, y and z (the device reports these as
 * maxComputeWorkGroupSize).
 */
#define COMPUTE_MAX_SIZE_X 128U
#define COMPUTE_MAX_SIZE_Y 128U
#define COMPUTE_MAX_SIZE_Z 64U

/*
 * The memory semantics bits that order other memory accesses around an
 * atomic (Acquire, Release, AcquireRelease, SequentiallyConsistent); the
 * storage-class bits beside them name what is ordered and order nothing by
 * themselves.
 */
#define MEMORY_SEMANTICS_ORDERING 0x1EU

/* The byte offsets of gl_NumWorkGroups' x, y and z in their storage buffer. */
#define SYSTEM_GROUP_COUNT_BYTES 4U

/*
 * The storage-class bits of memory semantics: UniformMemory (buffers) and
 * WorkgroupMemory (shared memory).
 */
#define MEMORY_SEMANTICS_UNIFORM 0x40U
#define MEMORY_SEMANTICS_WORKGROUP 0x100U

/*
 * The Acquire and AcquireRelease / SequentiallyConsistent bits, which order the
 * accesses after.
 */
#define MEMORY_SEMANTICS_ACQUIRING 0x1AU

/*
 * The largest size shared memory's layout measures, so no sum overflows; the
 * declaration refuses past the device's.
 */
#define SHARED_MEASURE_LIMIT 0x40000000U

/*
 * The execution scope of a workgroup barrier (SPIR-V spec, section 3.27,
 * Scope).
 */
#define SCOPE_WORKGROUP 2U

/* The execution scope of a subgroup (SPIR-V spec, section 3.27, Scope). */
#define SCOPE_SUBGROUP 3U

/* The memory scope of one invocation (SPIR-V spec, section 3.27, Scope). */
#define SCOPE_INVOCATION 4U

/*
 * The largest workgroup invocation count accepted when preparing shared
 * memory, the bytes of one shared-memory word, and the instructions and
 * values emitted by the zeroing sequence.
 */
#define SHARED_CLEAR_MAX_INVOCATIONS 65536U
#define SHARED_CLEAR_WORD_BYTES 4U
#define SHARED_CLEAR_INSTRUCTIONS 18U
#define SHARED_CLEAR_VALUES 12U

/*
 * Constant classification states recorded while scanning shared-memory
 * offsets: unseen, an aligned in-bounds integer constant, or anything else.
 */
#define SHARED_CONST_UNSEEN 0U
#define SHARED_CONST_SAFE 1U
#define SHARED_CONST_OTHER 2U

/*
 * Records one execution mode of the entry point.
 *
 * LocalSize gives the workgroup's size; LocalSizeId names three constants
 * that give it, which are resolved once every constant is declared
 * (drv_gpu_spirv_compute_declared()).  Any other OpExecutionMode has no effect
 * on this lowering (a fragment shader's OriginUpperLeft, for one); any other
 * OpExecutionModeId is refused, since its operands could be anything.
 */
static int
drv_gpu_spirv_declare_execution_mode(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* The instruction must name an entry point and a mode. */
	if (count < 3U)
		return EINVAL;

	/*
	 * A geometry shader's modes say what it takes and emits
	 * (spirv-geometry.inc).
	 */
	if (parser->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		error = drv_gpu_spirv_geometry_mode(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/* Succeeded: the geometry mode is recorded. */
		return 0;
	}

	/* LocalSize: the three sizes are literals. */
	if (opcode == OP_EXECUTION_MODE &&
	    word[2] == EXECUTION_MODE_LOCAL_SIZE) {
		if (count < 6U)
			return EINVAL;

		/* Records the workgroup's size along x, y and z. */
		parser->ir->local_size[0] = word[3];
		parser->ir->local_size[1] = word[4];
		parser->ir->local_size[2] = word[5];
		return 0;
	}

	/* EarlyFragmentTests: the driver runs the tests before the shader. */
	if (opcode == OP_EXECUTION_MODE &&
	    word[2] == EXECUTION_MODE_EARLY_FRAGMENT_TESTS) {
		parser->ir->early_fragment_tests = 1U;
		return 0;
	}

	/*
	 * Any other literal execution mode changes nothing the lowering does.
	 */
	if (opcode == OP_EXECUTION_MODE)
		return 0;

	/*
	 * Refuses an execution mode whose operands this parser does not
	 * interpret.
	 */
	if (word[2] != EXECUTION_MODE_LOCAL_SIZE_ID) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpExecutionModeId with a mode other than LocalSizeId");
		return error;
	}

	/*
	 * LocalSizeId names three constants, resolved after the declarations.
	 */
	if (count < 6U)
		return EINVAL;

	/*
	 * Records the constants' ids until drv_gpu_spirv_compute_declared()
	 * reads them.
	 */
	parser->local_size_id[0] = word[3];
	parser->local_size_id[1] = word[4];
	parser->local_size_id[2] = word[5];
	parser->local_size_by_id = 1;

	/* Succeeded: the mode is recorded. */
	return 0;
}

/*
 * Settles the workgroup size of a compute shader once the declarations are
 * read: the constants a LocalSizeId names, and the limits of the device.
 * A module of another stage passes unchanged.
 */
static int
drv_gpu_spirv_compute_declared(
	struct drv_gpu_spirv_parser *parser)
{
	struct drv_gpu_spirv_id *constant;
	uint32_t *size;
	uint32_t invocations;
	uint32_t axis;
	int error;

	/* Only a compute shader has a workgroup. */
	if (parser->ir->stage != DRV_GPU_STAGE_COMPUTE)
		return 0;

	/*
	 * Reads each size a LocalSizeId names from its constant; a
	 * specialization constant is refused.
	 */
	size = parser->ir->local_size;
	for (axis = 0U; parser->local_size_by_id != 0 && axis < 3U; axis++) {
		/* Resolves the id the mode names along the axis. */
		constant =
		    drv_gpu_spirv_id(parser, parser->local_size_id[axis]);
		if (constant == NULL)
			return EINVAL;

		/* Refuses a size that is not a plain constant. */
		if (constant->kind != ID_CONSTANT) {
			error = drv_gpu_spirv_refuse(
			    parser,
			    OP_EXECUTION_MODE_ID,
			    0U,
			    "LocalSizeId of something that is not a constant");
			return error;
		}

		/* The constant is the size along the axis. */
		size[axis] = constant->constant;
	}

	/* A compute shader must say how large its workgroup is. */
	if (size[0] == 0U ||
	    size[1] == 0U ||
	    size[2] == 0U) {
		error =
		    drv_gpu_spirv_refuse(parser,
					 OP_ENTRY_POINT,
					 0U,
					 "compute shader without a LocalSize");
		return error;
	}

	/* Refuses a workgroup larger than the device along any axis. */
	if (size[0] > COMPUTE_MAX_SIZE_X ||
	    size[1] > COMPUTE_MAX_SIZE_Y ||
	    size[2] > COMPUTE_MAX_SIZE_Z) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    OP_ENTRY_POINT,
		    0U,
		    "workgroup larger than the device along an axis");
		return error;
	}

	/*
	 * Refuses a workgroup of more invocations than the device runs at once.
	 */
	invocations = size[0] * size[1] * size[2];
	if (invocations > DRV_GPU_SPIRV_MAX_GROUP_INVOCATIONS) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    OP_ENTRY_POINT,
		    0U,
		    "workgroup of more invocations than the device supports");
		return error;
	}

	/*
	 * Succeeded: the workgroup size is known and within the device's
	 * limits.
	 */
	return 0;
}

/*
 * Records a compute shader's built-in input variable: one of the five the
 * dispatch gives every invocation, or one of the nine of the invocation's
 * subgroup.  Any other built-in is refused.
 */
static int
drv_gpu_spirv_declare_system(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* The built-ins a compute invocation has; any other is refused. */
	switch (record->builtin) {
	case BUILTIN_NUM_WORKGROUPS:
	case BUILTIN_WORKGROUP_ID:
	case BUILTIN_LOCAL_INVOCATION_ID:
	case BUILTIN_GLOBAL_INVOCATION_ID:
	case BUILTIN_LOCAL_INVOCATION_INDEX:
	case BUILTIN_SUBGROUP_SIZE:
	case BUILTIN_NUM_SUBGROUPS:
	case BUILTIN_SUBGROUP_ID:
	case BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID:
	case BUILTIN_SUBGROUP_EQ_MASK:
	case BUILTIN_SUBGROUP_GE_MASK:
	case BUILTIN_SUBGROUP_GT_MASK:
	case BUILTIN_SUBGROUP_LE_MASK:
	case BUILTIN_SUBGROUP_LT_MASK:
		break;
	default:
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "compute built-in input that is not lowered");
		return error;
	}

	/*
	 * A load of it reads the dispatch's values, not an interface location.
	 */
	record->ptr_kind = PTR_SYSTEM;

	/* Succeeded: the built-in is known. */
	return 0;
}

/*
 * Records gl_ViewIndex, an input of a graphics stage (a compute shader's is
 * refused with its other unknown built-ins): a load reads the view the
 * driver compiles the shader for.  Refused unless the driver binds the view
 * (the VIEW_INDEX feature).
 */
static int
drv_gpu_spirv_declare_view_index(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* A driver that renders one view only has no view to bind. */
	if ((parser->features & DRV_GPU_SPIRV_FEATURE_VIEW_INDEX) == 0U) {
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "gl_ViewIndex (multiview is not "
					     "lowered)");
		return error;
	}

	/* A load reads the bound view, not an interface location. */
	record->ptr_kind = PTR_SYSTEM;

	/* Succeeded: the built-in is known. */
	return 0;
}

/*
 * Steps a pointer to a compute built-in one index down: a constant
 * component of its vector.
 */
static int
drv_gpu_spirv_chain_system(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	struct drv_gpu_spirv_id *pointee,
	struct drv_gpu_spirv_id *index_record,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* Only a component of a vector, chosen by a constant, is selected. */
	if (pointee->kind != ID_TYPE_VECTOR ||
	    index_record->kind != ID_CONSTANT) {
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "access chain into a compute built-in "
					 "other than a constant component");
		return error;
	}

	/* A component past the vector's end is invalid SPIR-V. */
	if (index_record->constant >= pointee->count)
		return EINVAL;

	/* The pointer now addresses the one component. */
	record->component = (int32_t)index_record->constant;
	record->pointee = pointee->type;

	/* Succeeded: the pointer names the component. */
	return 0;
}

/*
 * Lowers a load of a compute built-in: each component it reads, from the
 * dispatch's values (drv_gpu_spirv_system_component()).
 */
static int
drv_gpu_spirv_lower_load_system(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *record;
	uint32_t first;
	uint32_t index;
	int error;

	/*
	 * The built-ins are integer scalars and vectors of at most three, and
	 * the subgroup's ballots of four.
	 */
	if (components > 4U) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load of a built-in wider than four components");
		return error;
	}

	/* The first component the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/* Names the loaded value's scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Reads each component the load covers. */
	for (index = 0U; index < components; index++) {
		record->comp[index] =
		    drv_gpu_spirv_system_component(parser,
						   variable->builtin,
						   first + index);
	}

	/* A value the parser could not make fails the load. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the built-in's scalars are named. */
	return 0;
}

/*
 * Returns the IR value of one component of a compute built-in, of a
 * geometry shader's gl_PrimitiveIDIn or gl_InvocationID, or of the view a
 * multiview draw renders.
 *
 * The invocation's place in its group and the group's place in the dispatch
 * are the thread's payload (LOAD_SYSTEM), as is a geometry invocation's
 * input primitive; the global invocation is the group's first invocation
 * plus the local one; the group counts are words in memory the dispatch
 * places (the system storage buffer), and so is the first group of a
 * dispatch with a base (the DISPATCH_BASE feature).  A subgroup is one
 * invocation: its size is 1, the invocation is its first, the group has
 * as many subgroups as invocations, and its ballots hold the invocation's
 * bit alone.  The view is a LOAD_SYSTEM the driver
 * binds to the view it compiles the shader for
 * (drv_gpu_shader_ir_bind_view()).
 */
static uint32_t
drv_gpu_spirv_system_component(
	struct drv_gpu_spirv_parser *parser,
	uint32_t builtin,
	uint32_t component)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t local;
	uint32_t group;
	uint32_t size;
	uint32_t size_value;
	uint32_t first;
	uint32_t place;
	uint32_t value;
	uint32_t uniform;

	/* Reads by the built-in; the group counts come after the switch. */
	switch (builtin) {
	case BUILTIN_LOCAL_INVOCATION_ID:
		/* The channel's place in its group along the axis. */
		value = drv_gpu_spirv_load_system(parser,
						  DRV_GPU_IR_SYSTEM_LOCAL_ID_X +
						      component);
		return value;

	case BUILTIN_LOCAL_INVOCATION_INDEX:
		/* The channel's linear place in its group. */
		value =
		    drv_gpu_spirv_load_system(parser,
					      DRV_GPU_IR_SYSTEM_LOCAL_INDEX);
		return value;

	case BUILTIN_WORKGROUP_ID:
		/* The group's place in the dispatch along the axis. */
		value = drv_gpu_spirv_group_component(parser, component);
		return value;

	case BUILTIN_SUBGROUP_SIZE:
		/* A subgroup is one invocation. */
		value = drv_gpu_spirv_integer_constant(parser, 1U);
		return value;

	case BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID:
		/* The invocation is the first, and only, of its subgroup. */
		value = drv_gpu_spirv_integer_constant(parser, 0U);
		return value;

	case BUILTIN_SUBGROUP_ID:
		/* Each invocation is a subgroup of its own: its linear place. */
		value =
		    drv_gpu_spirv_load_system(parser,
					      DRV_GPU_IR_SYSTEM_LOCAL_INDEX);
		return value;

	case BUILTIN_SUBGROUP_EQ_MASK:
	case BUILTIN_SUBGROUP_GE_MASK:
	case BUILTIN_SUBGROUP_LE_MASK:
		/*
		 * The invocation's own bit, the first of the first word: the
		 * one invocation is at, from and up to itself.
		 */
		value = drv_gpu_spirv_integer_constant(parser,
						       component == 0U ? 1U : 0U);
		return value;

	case BUILTIN_SUBGROUP_GT_MASK:
	case BUILTIN_SUBGROUP_LT_MASK:
		/* No invocation of the subgroup is after or before it. */
		value = drv_gpu_spirv_integer_constant(parser, 0U);
		return value;

	case BUILTIN_NUM_SUBGROUPS:
		/* As many subgroups as the group has invocations. */
		size = parser->ir->local_size[0] *
		       parser->ir->local_size[1] *
		       parser->ir->local_size[2];
		value = drv_gpu_spirv_integer_constant(parser, size);
		return value;

	case BUILTIN_VIEW_INDEX:
		/*
		 * The view the draw renders: bound to a constant when the driver
		 * compiles the shader for one view.
		 */
		parser->ir->uses_view_index = 1U;
		value =
		    drv_gpu_spirv_load_system(parser,
					      DRV_GPU_IR_SYSTEM_VIEW_INDEX);
		return value;

	case BUILTIN_PRIMITIVE_ID:
		/*
		 * A geometry invocation's input primitive: the thread's payload.
		 */
		parser->ir->uses_primitive_id = 1U;
		value =
		    drv_gpu_spirv_load_system(parser,
					      DRV_GPU_IR_SYSTEM_PRIMITIVE_ID);
		return value;

	case BUILTIN_INVOCATION_ID:
		/*
		 * Which of the primitive's geometry invocations the channel
		 * runs: the thread's payload.
		 */
		value =
		    drv_gpu_spirv_load_system(parser,
					      DRV_GPU_IR_SYSTEM_INVOCATION_ID);
		return value;

	case BUILTIN_GLOBAL_INVOCATION_ID:
		/*
		 * The group's place along the axis, and the group's size along
		 * it.
		 */
		group = drv_gpu_spirv_group_component(parser, component);
		size = parser->ir->local_size[component];

		/*
		 * A group one invocation wide along the axis has every channel
		 * at its first, the group's place.
		 */
		if (size == 1U)
			return group;

		/* The group's first invocation: its place times its size. */
		size_value = drv_gpu_spirv_integer_constant(parser, size);
		first = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_IMUL,
						 group,
						 size_value);

		/* Adds the channel's place in the group. */
		local = drv_gpu_spirv_load_system(parser,
						  DRV_GPU_IR_SYSTEM_LOCAL_ID_X +
						      component);
		value = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_IADD,
						 first,
						 local);
		return value;

	default:
		break;
	}

	/*
	 * The group counts: a word of the system storage buffer, read by every
	 * channel.
	 */
	uniform = drv_gpu_spirv_system_uniform(parser);
	place = drv_gpu_spirv_integer_constant(parser,
					       component *
						   SYSTEM_GROUP_COUNT_BYTES);
	value = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser,
				  DRV_GPU_IR_LOAD_STORAGE,
				  value,
				  place,
				  0U);

	/*
	 * The load reads the system buffer; a failed emit has latched the
	 * error.
	 */
	if (inst != NULL)
		inst->location = uniform;

	/* Succeeded: the group count along the axis. */
	return value;
}

/*
 * Returns the group's place in the dispatch along one axis: the thread's
 * payload, plus the dispatch's first group along the axis when the parse
 * lowers vkCmdDispatchBase (the DISPATCH_BASE feature), which is the word
 * of the system storage buffer after the three group counts.
 */
static uint32_t
drv_gpu_spirv_group_component(
	struct drv_gpu_spirv_parser *parser,
	uint32_t component)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t group;
	uint32_t base;
	uint32_t place;
	uint32_t uniform;
	uint32_t value;

	/* The group's place the hardware counts from zero. */
	group = drv_gpu_spirv_load_system(parser,
					  DRV_GPU_IR_SYSTEM_GROUP_ID_X +
					      component);

	/* A dispatch without a base starts at group zero. */
	if ((parser->features & DRV_GPU_SPIRV_FEATURE_DISPATCH_BASE) == 0U)
		return group;

	/* The dispatch's first group along the axis, read by every channel. */
	uniform = drv_gpu_spirv_system_uniform(parser);
	place = drv_gpu_spirv_integer_constant(parser,
					       (3U + component) *
						   SYSTEM_GROUP_COUNT_BYTES);
	base = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser,
				  DRV_GPU_IR_LOAD_STORAGE,
				  base,
				  place,
				  0U);

	/*
	 * The load reads the system buffer; a failed emit has latched the
	 * error.
	 */
	if (inst != NULL)
		inst->location = uniform;

	/* The group's place in the whole dispatch. */
	value = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IADD, group, base);

	/* Succeeded: the group's place counted from the dispatch's base. */
	return value;
}

/*
 * Lowers OpGroupNonUniformElect of the subgroup scope: true, since every
 * invocation is the only one, and so the first, of its subgroup.
 */
static int
drv_gpu_spirv_lower_elect(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *scope;
	struct drv_gpu_spirv_id *record;
	int error;

	/* The result type, the result and the execution scope. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the execution scope. */
	scope = drv_gpu_spirv_id(parser, word[3]);
	if (scope == NULL)
		return EINVAL;

	/* Only the subgroup scope, named by a constant, is lowered. */
	if (scope->kind != ID_CONSTANT || scope->constant != SCOPE_SUBGROUP) {
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "election of a scope other than "
					     "the subgroup");
		return error;
	}

	/* The result, a fresh id, is the Boolean constant true. */
	record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;
	record->kind = ID_CONSTANT;
	record->type = word[1];
	record->constant = BOOL_TRUE_BITS;

	/* Succeeded: the election is lowered. */
	return 0;
}

/*
 * Reports whether a memory scope, named by a constant, is the subgroup's or
 * the invocation's: memory one invocation alone reaches, since a subgroup
 * here is one invocation.
 */
static int
drv_gpu_spirv_invocation_scope(
	struct drv_gpu_spirv_parser *parser,
	uint32_t scope_id)
{
	struct drv_gpu_spirv_id *scope;

	/* A scope that is not a constant is taken as wide. */
	scope = drv_gpu_spirv_id(parser, scope_id);
	if (scope == NULL || scope->kind != ID_CONSTANT)
		return 0;

	/* The subgroup's and the invocation's memory are the invocation's. */
	if (scope->constant == SCOPE_SUBGROUP)
		return 1;
	if (scope->constant == SCOPE_INVOCATION)
		return 1;

	/* Succeeded: a wider scope. */
	return 0;
}

/* Emits a LOAD_SYSTEM of one built-in value and returns it. */
static uint32_t
drv_gpu_spirv_load_system(
	struct drv_gpu_spirv_parser *parser,
	uint32_t which)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t value;

	/* Reads the value from the thread's payload into a fresh value. */
	value = drv_gpu_spirv_new_value(parser);
	inst =
	    drv_gpu_spirv_emit(parser, DRV_GPU_IR_LOAD_SYSTEM, value, 0U, 0U);

	/*
	 * The load names which built-in it reads; a failed emit has latched the
	 * error.
	 */
	if (inst != NULL)
		inst->component = which;

	/* Succeeded: the built-in value. */
	return value;
}

/*
 * Returns the index of the system storage buffer in the uniform list,
 * adding it the first time gl_NumWorkGroups is read.
 */
static uint32_t
drv_gpu_spirv_system_uniform(
	struct drv_gpu_spirv_parser *parser)
{
	struct drv_gpu_shader_ir_uniform *slot;

	/* The buffer is added once; the parser keeps its index plus one. */
	if (parser->system_uniform != 0U)
		return parser->system_uniform - 1U;

	/* A full uniform list fails the parse (the error is latched). */
	if (parser->ir->uniform_count >= parser->uniform_capacity) {
		parser->error = ENOSPC;
		return 0U;
	}

	/*
	 * Takes the next slot of the uniform list for the three group counts.
	 */
	slot = &parser->ir->uniforms[parser->ir->uniform_count];
	slot->set = DRV_GPU_IR_SYSTEM_SET;
	slot->binding = 0U;
	slot->kind = DRV_GPU_IR_UNIFORM_STORAGE;
	slot->offset = 0U;
	slot->size = 0U;
	parser->ir->uniform_count++;
	parser->system_uniform = parser->ir->uniform_count;

	/* Succeeded: the buffer's index. */
	return parser->system_uniform - 1U;
}

/*
 * Lowers an atomic read-modify-write of a storage buffer word:
 * OpAtomicExchange, OpAtomicCompareExchange, OpAtomicIIncrement,
 * OpAtomicIDecrement, OpAtomicIAdd, OpAtomicISub, OpAtomicSMin, UMin, SMax,
 * UMax, And, Or and Xor on a 32-bit integer.
 *
 * The operation runs for the channels of the block it is in (its
 * predicate), in one message of the data port.  An atomic that orders other
 * accesses around it (Acquire, Release and their kind) is fenced on both
 * sides.
 */
static int
drv_gpu_spirv_lower_atomic(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *pointer;
	struct drv_gpu_spirv_id *variable;
	struct drv_gpu_spirv_id *type;
	uint32_t value_comp[4];
	uint32_t compare_comp[4];
	uint32_t components;
	uint32_t fences;
	uint32_t unequal;
	uint32_t operation;
	uint32_t operands;
	uint32_t value_word;
	uint32_t value;
	uint32_t compare;
	uint32_t place;
	uint32_t dst;
	int error;

	/*
	 * Every form names a result type, a result, a pointer, a scope and
	 * semantics.
	 */
	if (count < 6U)
		return EINVAL;

	/*
	 * The operation, how many words its instruction has and which of them
	 * is the value.
	 */
	operands = 7U;
	value_word = 6U;
	compare = NO_VALUE;
	switch (opcode) {
	case OP_ATOMIC_EXCHANGE:
		operation = DRV_GPU_IR_ATOMIC_XCHG;
		break;
	case OP_ATOMIC_COMPARE_EXCHANGE:
		operation = DRV_GPU_IR_ATOMIC_CMPXCHG;
		operands = 9U;
		value_word = 7U;
		break;
	case OP_ATOMIC_I_INCREMENT:
		operation = DRV_GPU_IR_ATOMIC_ADD;
		operands = 6U;
		break;
	case OP_ATOMIC_I_DECREMENT:
		operation = DRV_GPU_IR_ATOMIC_SUB;
		operands = 6U;
		break;
	case OP_ATOMIC_I_ADD:
		operation = DRV_GPU_IR_ATOMIC_ADD;
		break;
	case OP_ATOMIC_I_SUB:
		operation = DRV_GPU_IR_ATOMIC_SUB;
		break;
	case OP_ATOMIC_S_MIN:
		operation = DRV_GPU_IR_ATOMIC_SMIN;
		break;
	case OP_ATOMIC_U_MIN:
		operation = DRV_GPU_IR_ATOMIC_UMIN;
		break;
	case OP_ATOMIC_S_MAX:
		operation = DRV_GPU_IR_ATOMIC_SMAX;
		break;
	case OP_ATOMIC_U_MAX:
		operation = DRV_GPU_IR_ATOMIC_UMAX;
		break;
	case OP_ATOMIC_AND:
		operation = DRV_GPU_IR_ATOMIC_AND;
		break;
	case OP_ATOMIC_OR:
		operation = DRV_GPU_IR_ATOMIC_OR;
		break;
	default:
		operation = DRV_GPU_IR_ATOMIC_XOR;
		break;
	}

	/* The instruction must carry every operand of its form. */
	if (count < operands)
		return EINVAL;

	/* The fences the semantics ask for around the atomic. */
	error =
	    drv_gpu_spirv_semantics(parser, word[5], &fences, opcode, offset);
	if (error != 0)
		return error;

	/*
	 * A compare and exchange has the semantics of the unequal case too, and
	 * is fenced for both.
	 */
	if (opcode == OP_ATOMIC_COMPARE_EXCHANGE) {
		error = drv_gpu_spirv_semantics(parser,
						word[6],
						&unequal,
						opcode,
						offset);
		if (error != 0)
			return error;

		/* Either case's fences order the accesses around the atomic. */
		fences |= unequal;
	}

	/*
	 * Resolves the word the atomic works on, of a storage buffer or of
	 * shared memory.
	 */
	error = drv_gpu_spirv_atomic_pointer(parser,
					     word[3],
					     &pointer,
					     &variable,
					     opcode,
					     offset);
	if (error != 0)
		return error;

	/* Refuses a word that is not a 32-bit integer. */
	type = drv_gpu_spirv_id(parser, pointer->pointee);
	if (type == NULL ||
	    type->kind != ID_TYPE_INT ||
	    type->width != 32U) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "atomic on something that is not a 32-bit integer");
		return error;
	}

	/*
	 * The value the operation combines with the word: one for an increment
	 * or a decrement, or the operand.
	 */
	if (operands == 6U) {
		value = drv_gpu_spirv_integer_constant(parser, 1U);
	} else {
		components =
		    drv_gpu_spirv_operand(parser, word[value_word], value_comp);
		if (components != 1U) {
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "atomic whose value is not an integer scalar");
			return error;
		}

		/* The operand's one scalar is the value. */
		value = value_comp[0];
	}

	/*
	 * A compare and exchange also takes the value the word is compared
	 * with.
	 */
	if (opcode == OP_ATOMIC_COMPARE_EXCHANGE) {
		components =
		    drv_gpu_spirv_operand(parser, word[8], compare_comp);
		if (components != 1U) {
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "atomic whose comparator is not an integer scalar");
			return error;
		}

		/* The operand's one scalar is the comparator. */
		compare = compare_comp[0];
	}

	/*
	 * The word's byte offset in the buffer or in shared memory; a texel's
	 * first coordinate.
	 */
	if (pointer->ptr_kind == PTR_TEXEL) {
		place = pointer->comp[0];
	} else {
		place = drv_gpu_spirv_storage_offset(parser,
						     pointer,
						     pointer->byte_offset);
	}

	/* Names the result: the word's value before the operation. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 1U, 1);
	if (record == NULL)
		return EINVAL;
	dst = record->comp[0];

	/*
	 * An ordering atomic is fenced on both sides: this fence
	 * orders the accesses before it, for a release.
	 */
	drv_gpu_spirv_fence(parser, fences);

	/* Emits the operation on the word. */
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_ATOMIC, dst, place, value);
	if (inst == NULL)
		return parser->error;
	inst->immediate = operation;

	/*
	 * The memory the word is in: the buffer's uniform, or the group's
	 * shared memory.
	 */
	inst->location = pointer->uniform;
	if (pointer->ptr_kind == PTR_SHARED)
		inst->location = DRV_GPU_IR_LOCATION_SHARED;
	if (pointer->ptr_kind == PTR_TEXEL) {
		inst->location = pointer->uniform;
		inst->image_shape = DRV_GPU_IR_IMAGE_TEXEL;
		type = drv_gpu_spirv_id(parser, variable->pointee);
		if (type != NULL && type->kind == ID_TYPE_ARRAY)
			type = drv_gpu_spirv_id(parser, type->type);
		if (type != NULL && type->kind == ID_TYPE_IMAGE)
			inst->image_shape |= drv_gpu_spirv_image_shape(type);
	}

	/* A compare and exchange's comparator is the third source. */
	if (compare != NO_VALUE)
		inst->src[2] = compare;

	/*
	 * Under a predicate only the block's channels change the word; the
	 * predicate follows the values.
	 */
	if (parser->predicate != PREDICATE_ALWAYS) {
		inst->component = DRV_GPU_IR_ATOMIC_PREDICATED;

		/*
		 * The predicate is the source after the comparator, or after
		 * the value.
		 */
		if (compare != NO_VALUE) {
			inst->src[3] = parser->predicate;
		} else {
			inst->src[2] = parser->predicate;
		}
	}

	/*
	 * The fence after the atomic orders the accesses after it, for an
	 * acquire.
	 */
	drv_gpu_spirv_fence(parser, fences);

	/* A value the parser could not make fails the atomic. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the atomic is lowered. */
	return 0;
}

/*
 * Lowers OpAtomicLoad and OpAtomicStore of a storage buffer word without
 * ordering semantics: a load or a store of the word, which the data port
 * performs whole.
 */
static int
drv_gpu_spirv_lower_atomic_access(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *pointer;
	struct drv_gpu_spirv_id *variable;
	uint32_t scalars[4];
	uint32_t components;
	uint32_t pointer_id;
	uint32_t semantics_id;
	uint32_t fences;
	int error;

	/*
	 * A load names a result type, a result, the pointer, a scope and
	 * semantics; a store the pointer, a scope, semantics and the value.
	 */
	if (opcode == OP_ATOMIC_LOAD) {
		if (count < 6U)
			return EINVAL;

		/* The load's pointer and semantics. */
		pointer_id = word[3];
		semantics_id = word[5];
	} else {
		if (count < 5U)
			return EINVAL;

		/* The store's pointer and semantics. */
		pointer_id = word[1];
		semantics_id = word[3];
	}

	/* The fences the semantics ask for around the access. */
	error = drv_gpu_spirv_semantics(parser,
					semantics_id,
					&fences,
					opcode,
					offset);
	if (error != 0)
		return error;

	/* Resolves the word of a storage buffer or of shared memory. */
	error = drv_gpu_spirv_atomic_pointer(parser,
					     pointer_id,
					     &pointer,
					     &variable,
					     opcode,
					     offset);
	if (error != 0)
		return error;

	/* An image's texel is not loaded or stored atomically. */
	if (pointer->ptr_kind == PTR_TEXEL) {
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "atomic load or store of an image's texel");
		return error;
	}

	/*
	 * A load reads the word as any load of its memory does, fenced after
	 * for an acquire.
	 */
	if (opcode == OP_ATOMIC_LOAD) {
		/* Reads the word from shared memory or from the buffer. */
		if (pointer->ptr_kind == PTR_SHARED) {
			error = drv_gpu_spirv_lower_shared(parser,
							   word,
							   pointer,
							   NULL,
							   1U,
							   opcode,
							   offset);
		} else {
			error = drv_gpu_spirv_lower_storage(parser,
							    word,
							    pointer,
							    NULL,
							    1U,
							    opcode,
							    offset);
		}

		/* Reports a load that could not be lowered. */
		if (error != 0)
			return error;

		/*
		 * The fence after the load orders the accesses after it, for an
		 * acquire.
		 */
		drv_gpu_spirv_fence(parser, fences);
		if (parser->error != 0)
			return parser->error;

		/* Succeeded: the load is lowered. */
		return 0;
	}

	/* A store writes the one scalar value it names. */
	components = drv_gpu_spirv_operand(parser, word[4], scalars);
	if (components != 1U) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "atomic store of something that is not a scalar");
		return error;
	}

	/*
	 * The fence before the store orders the accesses before it, for a
	 * release.
	 */
	drv_gpu_spirv_fence(parser, fences);

	/* Writes the word as any store of its memory does. */
	if (pointer->ptr_kind == PTR_SHARED) {
		error = drv_gpu_spirv_lower_shared(parser,
						   word,
						   pointer,
						   scalars,
						   1U,
						   opcode,
						   offset);
	} else {
		error = drv_gpu_spirv_lower_storage(parser,
						    word,
						    pointer,
						    scalars,
						    1U,
						    opcode,
						    offset);
	}

	/* Reports a store that could not be lowered. */
	if (error != 0)
		return error;

	/* Succeeded: the access is lowered. */
	return 0;
}

/*
 * Resolves the pointer of an atomic: it must lead into a storage buffer or
 * into shared memory.  Returns 0 with the pointer and its variable, or the
 * refusal.
 */
static int
drv_gpu_spirv_atomic_pointer(
	struct drv_gpu_spirv_parser *parser,
	uint32_t pointer_id,
	struct drv_gpu_spirv_id **pointer,
	struct drv_gpu_spirv_id **variable,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *base;
	struct drv_gpu_spirv_id *owner;
	int error;

	/* Resolves the pointer. */
	base = drv_gpu_spirv_id(parser, pointer_id);
	if (base == NULL)
		return EINVAL;

	/* An atomic's pointer is a variable or an access chain into one. */
	if (base->kind != ID_VARIABLE && base->kind != ID_POINTER)
		return EINVAL;

	/* Resolves the variable the pointer leads into. */
	owner = drv_gpu_spirv_id(parser, base->var);
	if (owner == NULL)
		return EINVAL;

	/* A storage image's texel (only the GHCI features make one) is changed atomically too. */
	if (base->ptr_kind == PTR_TEXEL) {
		*pointer = base;
		*variable = owner;
		return 0;
	}

	/*
	 * Only the words of a storage buffer or of shared memory are changed
	 * atomically.
	 */
	if (base->ptr_kind != PTR_SSBO && base->ptr_kind != PTR_SHARED) {
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "atomic on something that is not a "
					 "storage buffer or shared memory");
		return error;
	}

	/*
	 * Succeeded: the atomic works on a word of a buffer or of shared
	 * memory.
	 */
	*pointer = base;
	*variable = owner;
	return 0;
}

/*
 * Reads the memory semantics of an atomic or a barrier: the fences
 * (DRV_GPU_IR_FENCE_*) an ordering (Acquire, Release, AcquireRelease,
 * SequentiallyConsistent) asks for, of the memory its storage-class bits
 * name -- buffers (UniformMemory), shared memory (WorkgroupMemory), or both
 * when it names neither -- and none for relaxed semantics.  Returns 0, or
 * the refusal of semantics that are not a constant.
 */
static int
drv_gpu_spirv_semantics(
	struct drv_gpu_spirv_parser *parser,
	uint32_t semantics_id,
	uint32_t *fences,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *semantics;
	uint32_t bits;
	int error;

	/* Resolves the semantics' id. */
	semantics = drv_gpu_spirv_id(parser, semantics_id);
	if (semantics == NULL)
		return EINVAL;

	/* The semantics must be a constant. */
	if (semantics->kind != ID_CONSTANT) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "memory semantics that are not a constant");
		return error;
	}

	/* Relaxed semantics order nothing. */
	bits = semantics->constant;
	*fences = 0U;
	if ((bits & MEMORY_SEMANTICS_ORDERING) == 0U)
		return 0;

	/* An ordering of buffers (UniformMemory) fences the buffers. */
	if ((bits & MEMORY_SEMANTICS_UNIFORM) != 0U)
		*fences |= DRV_GPU_IR_FENCE_GLOBAL;

	/* One of shared memory (WorkgroupMemory) fences shared memory. */
	if ((bits & MEMORY_SEMANTICS_WORKGROUP) != 0U)
		*fences |= DRV_GPU_IR_FENCE_SHARED;

	/* An ordering that names no memory is about all of it. */
	if (*fences == 0U)
		*fences = DRV_GPU_IR_FENCE_GLOBAL | DRV_GPU_IR_FENCE_SHARED;

	/* An acquire also waits for the writes before it. */
	if ((bits & MEMORY_SEMANTICS_ACQUIRING) != 0U)
		*fences |= DRV_GPU_IR_FENCE_ACQUIRE;

	/* Succeeded: the fences are known. */
	return 0;
}

/* Emits a FENCE of the memory `fences` names; nothing when it names none. */
static void
drv_gpu_spirv_fence(
	struct drv_gpu_spirv_parser *parser,
	uint32_t fences)
{
	struct drv_gpu_shader_ir_inst *inst;

	/* Relaxed semantics need no fence. */
	if ((fences & (DRV_GPU_IR_FENCE_GLOBAL | DRV_GPU_IR_FENCE_SHARED)) ==
	    0U)
		return;

	/*
	 * The fence orders the memory it names; a failed emit has latched the
	 * error.
	 */
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_FENCE, 0U, 0U, 0U);
	if (inst != NULL)
		inst->immediate = fences;

	/*
	 * Succeeded: the requested memory fences precede later scalar
	 * operations.
	 */
	return;
}

/*
 * Lowers OpControlBarrier and OpMemoryBarrier.
 *
 * A control barrier of the workgroup is a BARRIER after the fences its
 * semantics ask for; one of a narrower scope (a subgroup, an invocation) is
 * its fences only, as is a memory barrier.  A workgroup barrier every
 * thread of the group might not reach the same number of times is refused:
 * one after a return (a thread whose channels all returned leaves the
 * loops early).  One in a loop that not every channel enters is lowered and
 * marked, and drv_gpu_spirv_check_barriers() refuses it unless every loop
 * around it runs the same number of passes in every invocation.
 */
static int
drv_gpu_spirv_lower_barrier(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_spirv_id *scope;
	uint32_t fences;
	uint32_t level;
	int narrow;
	int nested;
	int error;

	/*
	 * A memory barrier: its scope and its semantics, which give the fences.
	 */
	if (opcode == OP_MEMORY_BARRIER) {
		if (count < 3U)
			return EINVAL;

		/*
		 * A barrier of the subgroup's memory orders nothing: the
		 * subgroup is one invocation, which sees its own accesses in
		 * order.
		 */
		narrow = drv_gpu_spirv_invocation_scope(parser, word[1]);
		if (narrow != 0)
			return 0;

		/* Reads the fences the semantics ask for. */
		error = drv_gpu_spirv_semantics(parser,
						word[2],
						&fences,
						opcode,
						offset);
		if (error != 0)
			return error;

		/* The barrier is its fences. */
		drv_gpu_spirv_fence(parser, fences);
		if (parser->error != 0)
			return parser->error;

		/* Succeeded: the memory barrier is lowered. */
		return 0;
	}

	/*
	 * A control barrier names the execution scope, the memory scope and the
	 * semantics.
	 */
	if (count < 4U)
		return EINVAL;

	/* Resolves the execution scope. */
	scope = drv_gpu_spirv_id(parser, word[1]);
	if (scope == NULL)
		return EINVAL;

	/* The execution scope must be a constant. */
	if (scope->kind != ID_CONSTANT) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "barrier whose execution scope is not a constant");
		return error;
	}

	/* Reads the fences the semantics ask for. */
	error =
	    drv_gpu_spirv_semantics(parser, word[3], &fences, opcode, offset);
	if (error != 0)
		return error;

	/*
	 * A barrier of a narrower scope than the workgroup is its fences: the
	 * channels of a thread run together.
	 */
	if (scope->constant != SCOPE_WORKGROUP) {
		/*
		 * The subgroup's memory needs no fence: the subgroup is one
		 * invocation.
		 */
		narrow = drv_gpu_spirv_invocation_scope(parser, word[2]);
		if (narrow != 0)
			return 0;

		drv_gpu_spirv_fence(parser, fences);
		if (parser->error != 0)
			return parser->error;

		/* Succeeded: the narrow barrier is lowered as its fences. */
		return 0;
	}

	/*
	 * Refuses a barrier after a return, which a thread whose channels all
	 * returned never reaches.
	 */
	if (parser->returned != 0) {
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "workgroup barrier after a return");
		return error;
	}

	/*
	 * A barrier in a loop some channel does not enter may be reached
	 * unequally often; the whole shader is checked once it is lowered.
	 */
	nested = 0;
	for (level = 0U; level < parser->loop_depth; level++) {
		if (parser->loops[level].entry_predicate != PREDICATE_ALWAYS)
			nested = 1;
	}

	/*
	 * The barrier, after its fences; a failed emit has latched the error.
	 */
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_BARRIER, 0U, 0U, 0U);
	if (inst != NULL) {
		inst->immediate = fences & (DRV_GPU_IR_FENCE_GLOBAL |
					    DRV_GPU_IR_FENCE_SHARED);
	}

	/* The word offset marks the barrier for the check of the loops around it. */
	if (inst != NULL && nested != 0) {
		inst->location = offset;
		parser->nested_barrier = 1;
	}

	/* The kernel's dispatch must give the group a barrier. */
	parser->ir->uses_barrier = 1U;

	/* A value the parser could not make fails the barrier. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the barrier is lowered. */
	return 0;
}

/*
 * Declares a Workgroup variable of a compute shader: the next
 * bytes of the group's shared memory, as many as its natural layout takes
 * (drv_gpu_spirv_shared_bytes()).  Refuses a type the layout does not cover
 * and a total past DRV_GPU_IR_MAX_SHARED_BYTES.
 */
static int
drv_gpu_spirv_declare_shared(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t bytes;
	int error;

	/*
	 * The bytes the variable takes; none for a type the layout does not
	 * cover.
	 */
	bytes = drv_gpu_spirv_shared_bytes(parser, record->pointee);
	if (bytes == 0U) {
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "Workgroup variable of a type "
					     "shared memory does not lay out");
		return error;
	}

	/* Refuses more shared memory than the device has. */
	if (bytes > DRV_GPU_IR_MAX_SHARED_BYTES ||
	    parser->ir->shared_bytes > DRV_GPU_IR_MAX_SHARED_BYTES - bytes) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "Workgroup variables larger than the shared memory");
		return error;
	}

	/* The variable starts where the ones before it end. */
	record->ptr_kind = PTR_SHARED;
	record->byte_offset = parser->ir->shared_bytes;
	record->component_stride = 4U;
	parser->ir->shared_bytes += bytes;

	/* Succeeded: the variable has its bytes. */
	return 0;
}

/*
 * Returns the bytes of a type in shared memory's natural layout: 4 for a
 * 32-bit integer or float, 4 n for a vector of n, a column's bytes times the
 * columns for a matrix, the element's times the length for an array, the
 * members' in order for a structure (a 16-bit integer takes 4 bytes too).
 * 0 for anything else (a Boolean, a run-time array, another width, more
 * than SHARED_MEASURE_LIMIT bytes), which is refused.  The answer is kept in
 * the type, so a structure whose members share a type measures it once;
 * a type names only types declared before it, so the walk ends within
 * MAX_DECLARED_TYPE_DEPTH levels.
 */
static uint32_t
drv_gpu_spirv_shared_bytes(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;
	uint32_t bytes;

	/* Resolves the type; anything but a declared type is not laid out. */
	type = drv_gpu_spirv_declared_type(parser, type_id);
	if (type == NULL)
		return 0U;

	/* A type measured before has its bytes. */
	if (type->shared_measured != 0U)
		return type->shared_size;

	/* Measures the type and remembers its bytes. */
	bytes = drv_gpu_spirv_shared_bytes_of(parser, type);
	type->shared_size = bytes;
	type->shared_measured = 1U;

	/* Succeeded: the type's bytes, or 0 when it is not laid out. */
	return bytes;
}

/* Measures a declared type's bytes in shared memory's layout (see drv_gpu_spirv_shared_bytes()). */
static uint32_t
drv_gpu_spirv_shared_bytes_of(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *type)
{
	uint32_t total;
	uint32_t part;
	uint32_t member;

	/* Measures by the kind of type. */
	switch (type->kind) {
	case ID_TYPE_INT:
	case ID_TYPE_FLOAT:
		/*
		 * A 32-bit scalar is laid out, and a 16-bit integer in a 32-bit
		 * slot of its own (shared memory's layout is the
		 * implementation's; the word holds the 32-bit value it is
		 * carried in).
		 */
		if (type->width != 32U &&
		    !(type->kind == ID_TYPE_INT &&
		    type->width == 16U))
			return 0U;

		/* Reports the scalar's 4 bytes. */
		return 4U;

	case ID_TYPE_VECTOR:
	case ID_TYPE_MATRIX:
		/* Its components or columns one after the other. */
		part = drv_gpu_spirv_shared_bytes(parser, type->type);

		/*
		 * Reports the part's bytes times the parts (0 when the part is
		 * not laid out).
		 */
		return part * type->count;

	case ID_TYPE_ARRAY:
		/*
		 * Its elements one after the other; a run-time array has no
		 * size, and a size past 1 GiB is not measured.
		 */
		part = drv_gpu_spirv_shared_bytes(parser, type->type);
		if (type->length == 0U ||
		    part == 0U ||
		    type->length > SHARED_MEASURE_LIMIT / part)
			return 0U;

		/* Reports the element's bytes times the length. */
		return part * type->length;

	case ID_TYPE_STRUCT:
		/*
		 * Its members in order, none of them unlaid and the sum within
		 * the measure.
		 */
		total = 0U;
		for (member = 0U; member < type->count; member++) {
			part = drv_gpu_spirv_shared_bytes(
			    parser,
			    type->members[member].type);
			if (part == 0U || part > SHARED_MEASURE_LIMIT - total)
				return 0U;
			total += part;
		}

		/* Reports the members' bytes together. */
		return total;

	default:
		break;
	}

	/* Anything else is not laid out. */
	return 0U;
}

/*
 * Steps a pointer into shared memory one index down, in the natural layout:
 * a member after the members before it, an element by the
 * element's bytes, a column by the column's bytes, a component by 4.  Any
 * number of dynamic indices add up to one byte offset, as a storage
 * buffer's do.
 */
static int
drv_gpu_spirv_chain_shared(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	struct drv_gpu_spirv_id *pointee,
	struct drv_gpu_spirv_id *index_record,
	uint32_t index_id,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t scalars[MAX_COMPONENTS];
	uint32_t scalar_count;
	uint32_t selected;
	uint32_t stride;
	uint32_t before;
	uint32_t after;
	uint32_t member;
	uint32_t member_bytes;
	uint32_t stride_value;
	int constant;
	int error;

	/* A constant index names its part now; any other is an IR integer. */
	constant = 0;
	selected = 0U;
	if (index_record->kind == ID_CONSTANT) {
		constant = 1;
		selected = index_record->constant;
	}

	/* Only a constant selects a structure's member. */
	if (pointee->kind == ID_TYPE_STRUCT && constant == 0) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "access chain with a dynamic index into a structure");
		return error;
	}

	/* A structure's member: after the members before it. */
	if (pointee->kind == ID_TYPE_STRUCT) {
		if (selected >= pointee->count)
			return EINVAL;

		/* Moves the byte offset past the members before it. */
		for (member = 0U; member < selected; member++) {
			member_bytes = drv_gpu_spirv_shared_bytes(
			    parser,
			    pointee->members[member].type);
			record->byte_offset += member_bytes;
		}

		/* The pointer now addresses the member's type. */
		record->pointee = pointee->members[selected].type;

		/* Succeeded: the pointer addresses the member. */
		return 0;
	}

	/*
	 * Refuses an index into a scalar: only an array, a matrix or a vector
	 * has parts.
	 */
	if (pointee->kind != ID_TYPE_ARRAY &&
	    pointee->kind != ID_TYPE_MATRIX &&
	    pointee->kind != ID_TYPE_VECTOR) {
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "access chain into a scalar");
		return error;
	}

	/*
	 * An array's element, a matrix's column or a vector's component: the
	 * part's bytes apart.
	 */
	stride = drv_gpu_spirv_shared_bytes(parser, pointee->type);
	if (stride == 0U)
		return EINVAL;
	record->pointee = pointee->type;

	/* A constant index past an array's length is invalid SPIR-V. */
	if (constant != 0 &&
	    pointee->kind == ID_TYPE_ARRAY &&
	    selected >= pointee->length)
		return EINVAL;

	/* So is one past a matrix's columns or a vector's components. */
	if (constant != 0 &&
	    pointee->kind != ID_TYPE_ARRAY &&
	    selected >= pointee->count)
		return EINVAL;

	/* A constant index moves the byte offset, and the step is done. */
	if (constant != 0) {
		record->byte_offset += selected * stride;
		return 0;
	}

	/* A dynamic index must be an integer scalar. */
	scalar_count = drv_gpu_spirv_operand(parser, index_id, scalars);
	if (scalar_count != 1U) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "dynamic index that is not an integer scalar");
		return error;
	}

	/*
	 * A 16-bit index made whole, signed as SPIR-V's indices are.
	 */
	scalars[0] = drv_gpu_spirv_extend16(
	    parser,
	    scalars[0],
	    drv_gpu_spirv_operand_int_width(parser, index_id),
	    1);

	/*
	 * Folds it with an earlier dynamic index into one in bytes, or keeps it
	 * with its stride when it is the first.
	 */
	if (record->dynamic_index != NO_VALUE) {
		stride_value =
		    drv_gpu_spirv_integer_constant(parser,
						   record->dynamic_stride);
		before = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_IMUL,
						  record->dynamic_index,
						  stride_value);
		stride_value = drv_gpu_spirv_integer_constant(parser, stride);
		after = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_IMUL,
						 scalars[0],
						 stride_value);
		record->dynamic_index =
		    drv_gpu_spirv_emit_value(parser,
					     DRV_GPU_IR_IADD,
					     before,
					     after);
		record->dynamic_stride = 1U;
	} else {
		record->dynamic_index = scalars[0];
		record->dynamic_stride = stride;
	}

	/* A value the parser could not make fails the step. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the pointer addresses the selected part. */
	return 0;
}

/*
 * Lowers a load from (`scalars` NULL) or a store to (`scalars` the stored
 * values) shared memory: one LOAD_SHARED or STORE_SHARED of
 * each scalar of a scalar or a vector, 4 bytes apart from the pointer's
 * byte offset plus the dynamic index times its stride, under the block's
 * predicate.  Never forwarded: another invocation may have written the word.
 */
static int
drv_gpu_spirv_lower_shared(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const uint32_t *scalars,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t place;
	uint32_t value;
	int error;

	/* Resolves the type the pointer addresses. */
	type = drv_gpu_spirv_id(parser, pointer->pointee);
	if (type == NULL)
		return EINVAL;

	/* Only a scalar or a vector is moved at once. */
	if (type->kind != ID_TYPE_INT &&
	    type->kind != ID_TYPE_FLOAT &&
	    type->kind != ID_TYPE_VECTOR) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load or store of something that is not a scalar or a "
		    "vector in shared memory");
		return error;
	}

	/* A load's result names fresh scalars. */
	record = NULL;
	if (scalars == NULL) {
		record = drv_gpu_spirv_result(parser,
					      word[2],
					      word[1],
					      components,
					      0);
		if (record == NULL)
			return EINVAL;
	}

	/* Each scalar at its byte, under the block's predicate. */
	for (index = 0U; index < components; index++) {
		/* The scalar's byte offset in shared memory. */
		place = drv_gpu_spirv_storage_offset(parser,
						     pointer,
						     pointer->byte_offset +
							 index * 4U);

		/* A load reads the word into a fresh value of the result. */
		if (scalars == NULL) {
			value = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_LOAD_SHARED,
						  value,
						  place,
						  0U);
			record->comp[index] = value;

			/*
			 * Under a predicate only the block's channels read; the
			 * predicate is the second source.
			 */
			if (inst != NULL &&
			    parser->predicate != PREDICATE_ALWAYS) {
				inst->src[1] = parser->predicate;
				inst->component = 1U;
			}

			/* The load is recorded; the next scalar. */
			continue;
		}

		/* A store writes the scalar to the word. */
		inst = drv_gpu_spirv_emit(parser,
					  DRV_GPU_IR_STORE_SHARED,
					  0U,
					  place,
					  scalars[index]);

		/*
		 * Under a predicate only the block's channels write; the
		 * predicate is the third source.
		 */
		if (inst != NULL && parser->predicate != PREDICATE_ALWAYS) {
			inst->src[2] = parser->predicate;
			inst->component = 1U;
		}
	}

	/* A value the parser could not make fails the lowering. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the words are loaded or stored. */
	return 0;
}

/*
 * Lowers OpArrayLength: the elements of a storage buffer's last member, a
 * run-time array, that the buffer's range holds -- the range less the
 * member's offset, divided by its stride.
 */
static int
drv_gpu_spirv_lower_array_length(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *base;
	struct drv_gpu_spirv_id *variable;
	struct drv_gpu_spirv_id *block;
	struct drv_gpu_spirv_id *array;
	uint32_t member;
	uint32_t range;
	uint32_t beyond;
	uint32_t length;
	uint32_t stride;
	uint32_t shift;
	uint32_t constant;
	int error;

	/*
	 * The instruction names a result type, a result, the structure pointer
	 * and the member.
	 */
	if (count < 5U)
		return EINVAL;

	/* Resolves the pointer to the whole block. */
	base = drv_gpu_spirv_id(parser, word[3]);
	if (base == NULL)
		return EINVAL;

	/* The pointer is a variable or an access chain into one. */
	if (base->kind != ID_VARIABLE && base->kind != ID_POINTER)
		return EINVAL;

	/*
	 * Only a storage buffer has a run-time array whose length the dispatch
	 * knows.
	 */
	if (base->ptr_kind != PTR_SSBO) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpArrayLength of something that is not a storage buffer");
		return error;
	}

	/* Resolves the buffer's variable and its block's structure. */
	variable = drv_gpu_spirv_id(parser, base->var);
	block = drv_gpu_spirv_id(parser, base->pointee);
	if (variable == NULL ||
	    block == NULL ||
	    block->kind != ID_TYPE_STRUCT)
		return EINVAL;

	/* The member must exist. */
	member = word[4];
	if (member >= block->count)
		return EINVAL;

	/* The member must be a run-time array. */
	array = drv_gpu_spirv_id(parser, block->members[member].type);
	if (array == NULL ||
	    array->kind != ID_TYPE_ARRAY ||
	    array->length != 0U)
		return EINVAL;

	/* The array must have a stride and an offset to measure it by. */
	if (array->stride == 0U || block->members[member].has_offset == 0U) {
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpArrayLength of an array without a stride or an offset");
		return error;
	}

	/* The buffer's range; a failed emit has latched the error. */
	range = drv_gpu_spirv_new_value(parser);
	inst =
	    drv_gpu_spirv_emit(parser, DRV_GPU_IR_STORAGE_SIZE, range, 0U, 0U);
	if (inst != NULL)
		inst->location = base->uniform;

	/* The bytes of the buffer from the array's start on. */
	constant = drv_gpu_spirv_integer_constant(parser,
						  block->members[member].offset);
	beyond =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ISUB, range, constant);

	/*
	 * The smallest shift whose power of two reaches the stride.  The search
	 * stops at 31: a stride past 2^31 is no power of two that a 32-bit
	 * shift makes, and a shift of 32 would wrap and never end the search.
	 */
	stride = array->stride;
	shift = 0U;
	while (shift < 31U && ((uint32_t)1U << shift) < stride)
		shift++;

	/*
	 * Whole elements of the array: a shift for a power-of-two stride, a
	 * division otherwise.
	 */
	if (((uint32_t)1U << shift) == stride) {
		constant = drv_gpu_spirv_integer_constant(parser, shift);
		length = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_SHR,
						  beyond,
						  constant);
	} else {
		constant = drv_gpu_spirv_integer_constant(parser, stride);
		length = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_UDIV,
						  beyond,
						  constant);
	}

	/* Names the result. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 1U, 0);
	if (record == NULL)
		return EINVAL;
	record->comp[0] = length;

	/* A value the parser could not make fails the instruction. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the length is named. */
	return 0;
}

/*
 * Returns why a compute shader's instruction is refused before it is
 * lowered, or NULL when it may be: images and samplers (the dispatch binds
 * none).
 */
static const char *
drv_gpu_spirv_compute_refusal(uint32_t opcode)
{
	/*
	 * An image of any kind: the dispatch gives a compute shader no binding
	 * table.
	 */
	if (opcode >= OP_IMAGE_SAMPLE_IMPLICIT_LOD &&
	    opcode <= OP_IMAGE_QUERY_LEVELS)
		return "image or sampler access in a compute shader";

	/* Succeeded: nothing refuses the instruction here. */
	return NULL;
}

/*
 * Prepares a compute shader's shared memory so that every word the shader did
 * not write reads as zero, and optionally wraps offsets past the allocated
 * shared memory back inside it.
 *
 * The workgroup's invocations share the words out by their linear index,
 * stepping by the workgroup's words on each pass until the rounded allocation
 * size is covered, and then meet at a workgroup barrier.  Every invocation
 * runs the same number of passes, so the loop condition does not diverge.
 * When `memory->contain` is nonzero, every shared-memory access whose byte
 * offset is not a known word-aligned in-bounds constant is masked with
 * `(rounded_bytes - 4)` before the access.
 *
 * Returns 0 on success, EINVAL for invalid arguments or inconsistent IR, or
 * ENOMEM on allocation failure or size overflow.  On failure the IR is left
 * unchanged.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/compiler/nir/nir_lower_variable_initializers.c
 * (nir_zero_initialize_shared_memory: the words shared out by the local
 * invocation index, then a workgroup barrier).
 */
int
drv_gpu_shader_ir_clear_shared(
	struct drv_gpu_shader_ir *ir,
	const struct drv_gpu_shader_shared_memory *memory)
{
	struct drv_gpu_shader_ir_inst *instructions;
	uint8_t *safe_const;
	uint64_t invocations;
	uint64_t added_instructions;
	uint64_t added_values;
	uint64_t total_instructions;
	uint64_t total_values;
	uint32_t rounded_bytes;
	uint32_t and_count;
	uint32_t cursor;
	uint32_t next_value;
	uint32_t mask_value;
	uint32_t stride;
	int contain;
	int reads;

	/* Refuses a missing IR or shared-memory description. */
	if (ir == NULL || memory == NULL)
		return EINVAL;

	/* Leaves non-compute stages, shaders without shared memory, and native kernels unchanged. */
	if (ir->stage != DRV_GPU_STAGE_COMPUTE ||
	    ir->shared_bytes == 0U ||
	    ir->native_abi != 0U)
		return 0;

	/* Refuses a shared-memory unit smaller than a word or not a power of two. */
	if (memory->unit < SHARED_CLEAR_WORD_BYTES ||
	    (memory->unit & (memory->unit - 1U)) != 0U)
		return EINVAL;

	/* Bitmask wrapping requires a power-of-two shared-memory allocation. */
	if (memory->contain != 0U && memory->power_of_two == 0U)
		return EINVAL;

	/* Refuses shared memory larger than the IR limit. */
	if (ir->shared_bytes > DRV_GPU_IR_MAX_SHARED_BYTES)
		return EINVAL;

	/* Refuses a workgroup with any zero axis. */
	if (ir->local_size[0] == 0U ||
	    ir->local_size[1] == 0U ||
	    ir->local_size[2] == 0U)
		return EINVAL;

	/* Refuses any single axis larger than the workgroup invocation bound before multiplying. */
	if (ir->local_size[0] > SHARED_CLEAR_MAX_INVOCATIONS ||
	    ir->local_size[1] > SHARED_CLEAR_MAX_INVOCATIONS ||
	    ir->local_size[2] > SHARED_CLEAR_MAX_INVOCATIONS)
		return EINVAL;

	/* Multiplies the first two workgroup axes in 64 bits and refuses counts past the bound. */
	invocations = (uint64_t)ir->local_size[0] * (uint64_t)ir->local_size[1];
	if (invocations > SHARED_CLEAR_MAX_INVOCATIONS)
		return EINVAL;

	/* Multiplies the third axis and refuses workgroups past the invocation bound. */
	invocations *= (uint64_t)ir->local_size[2];
	if (invocations > SHARED_CLEAR_MAX_INVOCATIONS)
		return EINVAL;

	/* Refuses a non-empty instruction count with no instruction array. */
	if (ir->instruction_count != 0U && ir->instructions == NULL)
		return EINVAL;

	/* Rounds the shared-memory size up to the hardware's allocation size. */
	rounded_bytes = drv_gpu_spirv_round_shared_bytes(ir->shared_bytes, memory);

	/* Tracks whether offsets must be wrapped inside the rounded shared memory. */
	contain = 0;
	if (memory->contain != 0U)
		contain = 1;

	/* Allocates the per-value constant table when offset wrapping is requested. */
	safe_const = NULL;
	if (contain != 0 && ir->value_count != 0U) {
		safe_const = kern_calloc(ir->value_count, sizeof(*safe_const));
		if (safe_const == NULL)
			return ENOMEM;
	}

	/* Scans the shader for shared-memory reads and accesses that need offset wrapping. */
	reads = 0;
	and_count = 0U;
	drv_gpu_spirv_scan_shared(ir,
				  rounded_bytes,
				  contain,
				  safe_const,
				  &reads,
				  &and_count);

	/* When no instruction or value is needed, only updates the rounded shared-memory size. */
	if (reads == 0 && and_count == 0U) {
		if (safe_const != NULL)
			kern_free(safe_const);
		ir->shared_bytes = rounded_bytes;
		return 0;
	}

	/* Counts the instructions and values added by the zeroing sequence when reads exist. */
	added_instructions = 0ULL;
	added_values = 0ULL;
	if (reads != 0) {
		added_instructions += SHARED_CLEAR_INSTRUCTIONS;
		added_values += SHARED_CLEAR_VALUES;
	}

	/* Counts the shared mask constant and per-access IANDs when offset wrapping is needed. */
	if (and_count != 0U) {
		added_instructions += 1ULL + (uint64_t)and_count;
		added_values += 1ULL + (uint64_t)and_count;
	}

	/* Checks addition and multiplication bounds before allocating the replacement stream. */
	total_instructions = (uint64_t)ir->instruction_count + added_instructions;
	total_values = (uint64_t)ir->value_count + added_values;
	if (total_instructions > UINT32_MAX ||
	    total_values > UINT32_MAX ||
	    total_instructions > (uint64_t)(SIZE_MAX / sizeof(*instructions))) {
		if (safe_const != NULL)
			kern_free(safe_const);
		return ENOMEM;
	}

	/* Allocates the zero-filled replacement instruction stream in one call. */
	instructions = kern_calloc((size_t)total_instructions, sizeof(*instructions));
	if (instructions == NULL) {
		if (safe_const != NULL)
			kern_free(safe_const);
		return ENOMEM;
	}

	/* Emits the shared wrap mask constant ahead of the loop when any access needs wrapping. */
	cursor = 0U;
	next_value = ir->value_count;
	mask_value = 0U;
	if (and_count != 0U) {
		mask_value = next_value;
		next_value++;
		kern_memset(&instructions[cursor], 0, sizeof(instructions[cursor]));
		instructions[cursor].op = DRV_GPU_IR_ICONST;
		instructions[cursor].dst = mask_value;
		instructions[cursor].immediate = rounded_bytes - SHARED_CLEAR_WORD_BYTES;
		cursor++;
	}

	/* Emits the workgroup zeroing loop and barrier when the shader reads shared memory. */
	if (reads != 0) {
		stride = (uint32_t)invocations * SHARED_CLEAR_WORD_BYTES;
		drv_gpu_spirv_write_clear_shared(instructions,
						 &cursor,
						 &next_value,
						 stride,
						 rounded_bytes);
	}

	/* Copies the shader's instructions, masking shared-memory offsets where needed. */
	drv_gpu_spirv_copy_shared_body(ir,
				       contain,
				       safe_const,
				       mask_value,
				       instructions,
				       &cursor,
				       &next_value);

	/* Releases the temporary constant table and the replaced instruction stream. */
	if (safe_const != NULL)
		kern_free(safe_const);
	if (ir->instructions != NULL)
		kern_free(ir->instructions);

	/* Publishes the new instruction stream and rounded shared-memory size on the IR. */
	ir->instructions = instructions;
	ir->instruction_count = cursor;
	ir->value_count = next_value;
	ir->shared_bytes = rounded_bytes;

	/* Marks that the shader now executes a workgroup barrier when the zeroing loop was added. */
	if (reads != 0)
		ir->uses_barrier = 1U;

	/* Succeeded: shared memory starts at zero and accesses stay within its bounds. */
	return 0;
}

/* Rounds a shared-memory byte size up to the device's allocation unit or power of two. */
static uint32_t
drv_gpu_spirv_round_shared_bytes(
	uint32_t bytes,
	const struct drv_gpu_shader_shared_memory *memory)
{
	uint32_t rounded;

	/* Doubles from the minimum unit until the power of two holds the requested bytes. */
	if (memory->power_of_two != 0U) {
		rounded = memory->unit;
		while (rounded < bytes)
			rounded <<= 1;

		/* Succeeded: the smallest power of two at least unit that holds bytes. */
		return rounded;
	}

	/* Rounds up to the next multiple of the power-of-two unit. */
	rounded = (bytes + (memory->unit - 1U)) & ~(memory->unit - 1U);

	/* Succeeded: the smallest multiple of unit that holds bytes. */
	return rounded;
}

/* Reports whether an IR instruction accesses the workgroup's shared memory. */
static int
drv_gpu_spirv_shared_is_access(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* A load of shared memory is a shared access. */
	if (inst->op == DRV_GPU_IR_LOAD_SHARED)
		return 1;

	/* A store to shared memory is a shared access. */
	if (inst->op == DRV_GPU_IR_STORE_SHARED)
		return 1;

	/* An atomic on shared memory is also a shared access. */
	if (inst->op == DRV_GPU_IR_ATOMIC &&
	    inst->location == DRV_GPU_IR_LOCATION_SHARED)
		return 1;

	/* Succeeded: the instruction does not touch shared memory. */
	return 0;
}

/* Reports whether a shared-memory access needs an offset-wrapping mask instruction. */
static int
drv_gpu_spirv_shared_needs_mask(
	const struct drv_gpu_shader_ir_inst *inst,
	const uint8_t *safe_const,
	uint32_t value_count)
{
	int is_access;

	/* Leaves instructions that do not touch shared memory alone. */
	is_access = drv_gpu_spirv_shared_is_access(inst);
	if (is_access == 0)
		return 0;

	/* Omits the mask when the offset is a known aligned constant inside shared memory. */
	if (safe_const != NULL &&
	    inst->src[0] < value_count &&
	    safe_const[inst->src[0]] == SHARED_CONST_SAFE)
		return 0;

	/* Succeeded: the access's offset must be wrapped. */
	return 1;
}

/* Classifies offset constants and counts shared-memory reads and accesses needing offset wrapping. */
static void
drv_gpu_spirv_scan_shared(
	const struct drv_gpu_shader_ir *ir,
	uint32_t rounded_bytes,
	int contain,
	uint8_t *safe_const,
	int *reads,
	uint32_t *and_count)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t max_offset;
	uint32_t index;
	int needs_mask;

	/* Records which IR values are single-definition aligned in-bounds integer constants. */
	max_offset = rounded_bytes - SHARED_CLEAR_WORD_BYTES;
	if (contain != 0 && safe_const != NULL) {
		for (index = 0U; index < ir->instruction_count; index++) {
			inst = &ir->instructions[index];

			/* Any MOVE destination is not treated as a constant. */
			if (inst->op == DRV_GPU_IR_MOVE) {
				if (inst->dst < ir->value_count)
					safe_const[inst->dst] = SHARED_CONST_OTHER;
				continue;
			}

			/* Leaves non-constant instructions and out-of-range destinations untouched. */
			if (inst->op != DRV_GPU_IR_ICONST ||
			    inst->dst >= ir->value_count)
				continue;

			/* Marks the first aligned in-bounds definition as safe and any other as unsafe. */
			if (safe_const[inst->dst] == SHARED_CONST_UNSEEN &&
			    (inst->immediate & (SHARED_CLEAR_WORD_BYTES - 1U)) == 0U &&
			    inst->immediate <= max_offset) {
				safe_const[inst->dst] = SHARED_CONST_SAFE;
			} else {
				safe_const[inst->dst] = SHARED_CONST_OTHER;
			}
		}
	}

	/* Counts shared-memory reads and accesses that need an offset-wrapping mask. */
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];

		/* A shared load or shared atomic can observe words the shader did not write. */
		if (inst->op == DRV_GPU_IR_LOAD_SHARED) {
			*reads = 1;
		} else if (inst->op == DRV_GPU_IR_ATOMIC &&
			   inst->location == DRV_GPU_IR_LOCATION_SHARED) {
			*reads = 1;
		}

		/* Counts shared-memory accesses that need offset wrapping when containment is enabled. */
		if (contain != 0) {
			needs_mask = drv_gpu_spirv_shared_needs_mask(inst, safe_const, ir->value_count);
			if (needs_mask != 0)
				(*and_count)++;
		}
	}

	/* Succeeded: scan outputs are populated. */
	return;
}

/* Appends the 18-instruction shared-memory zeroing loop and workgroup barrier. */
static void
drv_gpu_spirv_write_clear_shared(
	struct drv_gpu_shader_ir_inst *out,
	uint32_t *cursor,
	uint32_t *next_value,
	uint32_t stride,
	uint32_t rounded_bytes)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t pos;
	uint32_t v0;
	uint32_t v1;
	uint32_t v2;
	uint32_t v3;
	uint32_t v4;
	uint32_t v5;
	uint32_t v6;
	uint32_t v7;
	uint32_t v8;
	uint32_t v9;
	uint32_t v10;
	uint32_t v11;

	/* Reserves the twelve consecutive IR values the sequence uses. */
	v0 = *next_value;
	v1 = v0 + 1U;
	v2 = v0 + 2U;
	v3 = v0 + 3U;
	v4 = v0 + 4U;
	v5 = v0 + 5U;
	v6 = v0 + 6U;
	v7 = v0 + 7U;
	v8 = v0 + 8U;
	v9 = v0 + 9U;
	v10 = v0 + 10U;
	v11 = v0 + 11U;
	*next_value += SHARED_CLEAR_VALUES;

	/* Clears the 18 output slots before populating their fields. */
	pos = *cursor;
	kern_memset(&out[pos], 0, SHARED_CLEAR_INSTRUCTIONS * sizeof(*out));

	/* Reads the invocation's linear index in the workgroup. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_LOAD_SYSTEM;
	inst->dst = v0;
	inst->component = DRV_GPU_IR_SYSTEM_LOCAL_INDEX;

	/* Shifts the index by two to get the invocation's first word byte offset. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ICONST;
	inst->dst = v1;
	inst->immediate = 2U;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_SHL;
	inst->dst = v2;
	inst->src[0] = v0;
	inst->src[1] = v1;

	/* Defines zero, the per-pass byte stride (4 * L), and the rounded byte bound (B). */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ICONST;
	inst->dst = v3;
	inst->immediate = 0U;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ICONST;
	inst->dst = v4;
	inst->immediate = stride;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ICONST;
	inst->dst = v5;
	inst->immediate = rounded_bytes;

	/* Initializes the loop variables: this invocation's offset and the uniform pass base. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_MOVE;
	inst->dst = v6;
	inst->src[0] = v2;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_MOVE;
	inst->dst = v7;
	inst->src[0] = v3;

	/* Opens the zeroing loop. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_LOOP_BEGIN;

	/* Stores zero when this invocation's offset is inside the rounded shared memory. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ULT;
	inst->dst = v8;
	inst->src[0] = v6;
	inst->src[1] = v5;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_STORE_SHARED;
	inst->src[0] = v6;
	inst->src[1] = v3;
	inst->src[2] = v8;
	inst->component = 1U;

	/* Advances both the invocation's offset and the uniform pass base by one pass. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_IADD;
	inst->dst = v9;
	inst->src[0] = v6;
	inst->src[1] = v4;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_IADD;
	inst->dst = v10;
	inst->src[0] = v7;
	inst->src[1] = v4;

	/* Writes the next pass's values back to the loop variables. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_MOVE;
	inst->dst = v6;
	inst->src[0] = v9;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_MOVE;
	inst->dst = v7;
	inst->src[0] = v10;

	/* Continues uniformly across the workgroup while the pass base is below B. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_ULT;
	inst->dst = v11;
	inst->src[0] = v10;
	inst->src[1] = v5;
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_LOOP_END;
	inst->src[0] = v11;

	/* Synchronizes the workgroup so every zeroed word is visible before the shader runs. */
	inst = &out[pos++];
	inst->op = DRV_GPU_IR_BARRIER;
	inst->immediate = DRV_GPU_IR_FENCE_SHARED;

	/* Advances the caller's output cursor past the emitted sequence. */
	*cursor = pos;

	/* Succeeded: all 18 instructions are written. */
	return;
}

/* Copies the shader's instructions, inserting an IAND before each shared access that needs wrapping. */
static void
drv_gpu_spirv_copy_shared_body(
	const struct drv_gpu_shader_ir *ir,
	int contain,
	const uint8_t *safe_const,
	uint32_t mask_value,
	struct drv_gpu_shader_ir_inst *out,
	uint32_t *cursor,
	uint32_t *next_value)
{
	struct drv_gpu_shader_ir_inst copied;
	struct drv_gpu_shader_ir_inst *mask_inst;
	uint32_t pos;
	uint32_t value;
	uint32_t index;
	int needs_mask;

	/* Copies each original instruction in order, wrapping shared-memory offsets where needed. */
	pos = *cursor;
	value = *next_value;
	for (index = 0U; index < ir->instruction_count; index++) {
		copied = ir->instructions[index];

		/* Inserts an IAND with the precomputed mask right before an unverified shared access. */
		if (contain != 0) {
			needs_mask = drv_gpu_spirv_shared_needs_mask(&copied, safe_const, ir->value_count);
			if (needs_mask != 0) {
				mask_inst = &out[pos++];
				kern_memset(mask_inst, 0, sizeof(*mask_inst));
				mask_inst->op = DRV_GPU_IR_IAND;
				mask_inst->dst = value;
				mask_inst->src[0] = copied.src[0];
				mask_inst->src[1] = mask_value;
				copied.src[0] = value;
				value++;
			}
		}

		/* Writes the original (or offset-rewritten) instruction. */
		out[pos++] = copied;
	}

	/* Publishes the updated cursor and value counter to the caller. */
	*cursor = pos;
	*next_value = value;

	/* Succeeded: the body has been copied. */
	return;
}
