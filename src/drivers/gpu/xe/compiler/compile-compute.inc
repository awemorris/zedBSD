/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compute part of the code generator, included by compile.c.
 *
 * Register conventions of a compute thread (COMPUTE_WALKER).  A register is
 * the target's grf_bytes and a thread has the target's simd channels: 64 bytes
 * and 16 channels on Xe2, 32 bytes and 8 channels on Gen12.5.
 *
 *   r0              the thread header: the address of the dispatch's
 *                   indirect data in dword 0 bits 31:6, the thread's number
 *                   in its group in dword 2 bits 7:0, the workgroup's place
 *                   in the dispatch in dwords 1 (x), 6 (y) and 7 (z)
 *   r1 ..           the cross-thread push data every thread of a group reads:
 *                   the push constants, then the uniform blocks and the
 *                   addresses (xe_compile_blocks()) -- push_regs registers,
 *                   which the thread loads itself from the start of the
 *                   indirect data
 *   then 4          the thread's own data, when the kernel reads a local ID:
 *                   the x, y and z of each channel's invocation in its group
 *                   and its linear index, a register each, loaded from the
 *                   indirect data after the cross-thread data, at the
 *                   thread's number times the bytes of those registers
 *   after them      the values
 *   r127            the thread's end: a copy of r0 sent to the message
 *                   gateway
 *
 * The dispatch writes no register but r0: the push data and the local IDs
 * are read by transposed LSC loads of one 32-bit flat address, up to four
 * registers to a message.
 *
 * A storage buffer word, read, written or changed atomically, is an A64 LSC
 * message of the channels that run it, with its address built as for a
 * load (xe_compile_address()); an atomic asks for the old value only when
 * an instruction reads it.  Shared memory is the SLM port's messages, one
 * register of byte offsets as the address payload.  A fence is a SIMD1 LSC
 * fence message of r0 whose reply the thread waits for; a workgroup barrier
 * is the gateway's barrier message, then sync.bar.
 *
 * The file is part of compile.c's translation unit: it uses that file's
 * state, constants and helpers, and its functions are declared with the
 * others at the top of compile.c.
 */

/*
 * The bytes of r0 holding the workgroup's place along x, y and z.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_work_group_id_setup, the dwords 1, 6 and 7 of r0).
 */
#define COMPILE_CS_GROUP_X_BYTE		4U
#define COMPILE_CS_GROUP_Y_BYTE		24U
#define COMPILE_CS_GROUP_Z_BYTE		28U

/*
 * The indirect data's address in dword 0 of r0 (bits 31:6), and the thread's
 * number in its group in dword 2 (bits 7:0).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs.cpp
 * (assign_curb_setup, the push data's address from Gen12.5 on),
 * brw_fs_thread_payload.cpp (cs_thread_payload, load_subgroup_id).
 */
#define COMPILE_CS_INDIRECT_MASK	0xFFFFFFC0U
#define COMPILE_CS_THREAD_BYTE		8U
#define COMPILE_CS_THREAD_MASK		0xFFU

/* The push data starts right after the thread header. */
#define COMPILE_CS_PUSH_GRF		1U

/* The registers one transposed load of the push data reads at most (64 dwords on Xe2, 32 on Gen12.5). */
#define COMPILE_CS_LOAD_REGS		4U

/* The register the message that ends a compute thread is sent from: the last one. */
#define COMPILE_CS_END_GRF		COMPILE_MAX_GRF

/*
 * The gateway's barrier message (descriptor bits 2:0), and the bits of
 * the barrier's dword 2: the barrier ID from r0.2 bits 31:24 in bits 31:24
 * and again in 23:16.  Bit 8, which waits only for the group's threads that
 * are still running, is in the dword on Xe2 alone (xe_compile_barrier_active()).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (BRW_MESSAGE_GATEWAY_SFID_BARRIER_MSG), brw_fs_nir.cpp
 * (setup_barrier_message_payload_gfx125).
 */
#define COMPILE_GATEWAY_BARRIER		4U
#define COMPILE_BARRIER_DWORD_BYTE	8U
#define COMPILE_BARRIER_ID_MASK		0xFF000000U
#define COMPILE_BARRIER_COPY_MASK	0x00FF0000U
#define COMPILE_BARRIER_COPY_SHIFT	8U

/*
 * Returns the shift that turns a thread's number into the byte offset of
 * its own data: the log2 of the bytes of XE_SHADER_PER_THREAD_REGS
 * registers (8 on Xe2, 7 on Gen12.5), which is a power of two.
 */
static uint32_t
xe_compile_per_thread_shift(
	const struct xe_compile_state *state)
{
	uint32_t bytes;
	uint32_t shift;

	/* Counts the doublings from one byte. */
	bytes = XE_SHADER_PER_THREAD_REGS * state->target->grf_bytes;
	shift = 0U;
	while (bytes > 1U) {
		bytes >>= 1;
		shift++;
	}
	return shift;
}

/*
 * Checks what a compute shader reads and writes, and places its payload:
 * the push data from r1, then the thread's own data when a local ID is read,
 * then the values.
 */
static void
xe_compile_compute_interface(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;

	/* A group more than the dispatch can hold is refused. */
	if (xe_compile_group_threads(state) == 0U || state->ir->shared_bytes > DRV_GPU_IR_MAX_SHARED_BYTES) {
		state->unsupported = 1;
		return;
	}

	/* The thread's own data is read only when a local ID is. */
	state->per_thread_regs = 0U;
	for (index = 0U; index < state->ir->instruction_count; index++) {
		inst = &state->ir->instructions[index];
		if (inst->op == DRV_GPU_IR_LOAD_SYSTEM && inst->component <= DRV_GPU_IR_SYSTEM_LOCAL_INDEX)
			state->per_thread_regs = XE_SHADER_PER_THREAD_REGS;
	}

	/* The push data, the thread's own data, then the values up to the register below the thread's end. */
	state->push_grf = COMPILE_CS_PUSH_GRF;
	state->per_thread_grf = COMPILE_CS_PUSH_GRF + state->push_regs;
	state->first_value_grf = state->per_thread_grf + state->per_thread_regs;
	state->last_value_grf = COMPILE_LAST_VALUE_GRF;
}

/*
 * Loads the push data and the thread's own data from the dispatch's
 * indirect data: transposed LSC loads of one flat 32-bit address, outside
 * the channel mask, the address from r0.  The push data comes in loads of
 * four, two or one register; the thread's own data in one load of its four
 * registers at the thread's number times the bytes of those registers past it.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs.cpp
 * (assign_curb_setup, the compute push data from Gen12.5 on).
 */
static void
xe_compile_compute_prologue(
	struct xe_compile_state *state)
{
	struct xe_eu_lsc message;
	struct xe_eu_reg header;
	struct xe_eu_reg base_word;
	struct xe_eu_reg address_word;
	uint32_t descriptor;
	uint32_t base;
	uint32_t address;
	uint32_t loaded;
	uint32_t chunk;

	/* Nothing to load. */
	if (state->push_regs == 0U && state->per_thread_regs == 0U)
		return;

	/* The base address and the address of each load. */
	base = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;
	address = base + 1U;

	/* The indirect data's address, out of r0. */
	header = drv_xe_eu_grf_scalar(0U, 0U);
	header.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(base), header, drv_xe_eu_imm_ud(COMPILE_CS_INDIRECT_MASK));
	base_word = drv_xe_eu_grf_scalar(base, 0U);
	base_word.type = XE_EU_TYPE_UD;
	address_word = drv_xe_eu_grf_scalar(address, 0U);
	address_word.type = XE_EU_TYPE_UD;

	/* Describes a transposed load of 32-bit words at a flat 32-bit address; each load sets its own length. */
	kern_memset(&message, 0, sizeof(message));
	message.opcode = XE_EU_LSC_OP_LOAD;
	message.addr_type = XE_EU_LSC_ADDR_FLAT;
	message.addr_size = XE_EU_LSC_ADDR_A32;
	message.data_size = XE_EU_LSC_DATA_D32;
	message.transpose = 1U;
	message.cache = COMPILE_LSC_CACHE_DEFAULT;
	message.payload = 1U;

	/* Loads the push data, four, two or one register at a time. */
	loaded = 0U;
	while (loaded < state->push_regs) {
		chunk = state->push_regs - loaded;
		if (chunk >= COMPILE_CS_LOAD_REGS) {
			chunk = COMPILE_CS_LOAD_REGS;
		} else if (chunk >= 2U) {
			chunk = 2U;
		}

		/* The load's address: the base, plus what was loaded before. */
		drv_xe_eu_alu2_scalar(&state->code,
				      XE_EU_ADD,
				      drv_xe_eu_grf_ud(address),
				      base_word,
				      drv_xe_eu_imm_ud(loaded * state->target->grf_bytes));

		/* Loads the registers' words. */
		message.vector = chunk * (state->target->grf_bytes / 4U);
		message.reply = chunk;
		descriptor = drv_xe_eu_lsc_desc(&state->code, &message);
		drv_xe_eu_send_scalar(&state->code, drv_xe_eu_grf_ud(state->push_grf + loaded), drv_xe_eu_grf_ud(address), XE_EU_SFID_UGM, descriptor);
		loaded += chunk;
	}

	/* A kernel that reads no local ID has no data of its own to load. */
	if (state->per_thread_regs == 0U) {
		xe_compile_free(state, base, 2U);
		return;
	}

	/* The thread's own data: its number in the group times the bytes of its registers, past the base and the cross-thread data. */
	header = drv_xe_eu_grf_scalar(0U, COMPILE_CS_THREAD_BYTE);
	header.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(address), header, drv_xe_eu_imm_ud(COMPILE_CS_THREAD_MASK));
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_SHL, drv_xe_eu_grf_ud(address), address_word, drv_xe_eu_imm_ud(xe_compile_per_thread_shift(state)));
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(base), base_word, drv_xe_eu_imm_ud(state->push_regs * state->target->grf_bytes));
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(address), address_word, base_word);

	/* Loads its four registers in one message. */
	message.vector = state->per_thread_regs * (state->target->grf_bytes / 4U);
	message.reply = state->per_thread_regs;
	descriptor = drv_xe_eu_lsc_desc(&state->code, &message);
	drv_xe_eu_send_scalar(&state->code, drv_xe_eu_grf_ud(state->per_thread_grf), drv_xe_eu_grf_ud(address), XE_EU_SFID_UGM, descriptor);

	/* The address registers are free again. */
	xe_compile_free(state, base, 2U);
}

/*
 * Lowers LOAD_SYSTEM: a compute built-in value of each channel, from the
 * thread's own data (its invocation's place in the group) or from the
 * header (the group's place in the dispatch, the same for every channel).
 */
static void
xe_compile_load_system(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg source;
	uint32_t byte;
	uint32_t dst;

	/* Only a compute thread's built-ins are lowered here. */
	if (state->ir->stage != DRV_GPU_STAGE_COMPUTE) {
		state->unsupported = 1;
		return;
	}

	/* The invocation's place in its group: a register of the thread's own data. */
	if (inst->component <= DRV_GPU_IR_SYSTEM_LOCAL_INDEX) {
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(state->per_thread_grf + inst->component));
		return;
	}

	/* The group's place along the axis: a dword of the header. */
	if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_X) {
		byte = COMPILE_CS_GROUP_X_BYTE;
	} else if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_Y) {
		byte = COMPILE_CS_GROUP_Y_BYTE;
	} else if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_Z) {
		byte = COMPILE_CS_GROUP_Z_BYTE;
	} else {
		/* A built-in a compute thread does not have is inconsistent IR. */
		state->error = 1;
		return;
	}

	/* Every channel reads the same dword. */
	dst = xe_compile_define(state, inst->dst);
	source = drv_xe_eu_grf_scalar(0U, byte);
	source.type = XE_EU_TYPE_UD;
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), source);
}

/*
 * Lowers STORAGE_SIZE: the range of a storage buffer, which the dispatch
 * puts in the word after the buffer's address.
 */
static void
xe_compile_storage_size(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t block;
	uint32_t dst;
	int found;

	/* Finds the buffer's address in the push data. */
	found = xe_compile_address_block(state, inst->location, &block);
	if (!found)
		return;

	/* Every channel reads the range beside the address. */
	dst = xe_compile_define(state, inst->dst);
	drv_xe_eu_mov(&state->code,
		      drv_xe_eu_grf_ud(dst),
		      xe_compile_push_word(state, state->block_push_offset[block] + COMPILE_ADDRESS_RANGE_BYTE));
}

/*
 * Picks the LSC atomic operation of an IR atomic (DRV_GPU_IR_ATOMIC_*).
 * Returns 1 with it, or 0 for an operation the IR does not define, which is
 * inconsistent IR.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_nir.c
 * (lsc_op_for_nir_intrinsic: an exchange is the atomic store).
 */
static int
xe_compile_atomic_opcode(
	struct xe_compile_state *state,
	uint32_t operation,
	uint32_t *opcode)
{
	/* Maps the operation. */
	switch (operation) {
	case DRV_GPU_IR_ATOMIC_AND:
		*opcode = XE_EU_LSC_OP_ATOMIC_AND;
		break;

	case DRV_GPU_IR_ATOMIC_OR:
		*opcode = XE_EU_LSC_OP_ATOMIC_OR;
		break;

	case DRV_GPU_IR_ATOMIC_XOR:
		*opcode = XE_EU_LSC_OP_ATOMIC_XOR;
		break;

	case DRV_GPU_IR_ATOMIC_XCHG:
		*opcode = XE_EU_LSC_OP_ATOMIC_STORE;
		break;

	case DRV_GPU_IR_ATOMIC_ADD:
		*opcode = XE_EU_LSC_OP_ATOMIC_ADD;
		break;

	case DRV_GPU_IR_ATOMIC_SUB:
		*opcode = XE_EU_LSC_OP_ATOMIC_SUB;
		break;

	case DRV_GPU_IR_ATOMIC_SMAX:
		*opcode = XE_EU_LSC_OP_ATOMIC_MAX;
		break;

	case DRV_GPU_IR_ATOMIC_SMIN:
		*opcode = XE_EU_LSC_OP_ATOMIC_MIN;
		break;

	case DRV_GPU_IR_ATOMIC_UMAX:
		*opcode = XE_EU_LSC_OP_ATOMIC_UMAX;
		break;

	case DRV_GPU_IR_ATOMIC_UMIN:
		*opcode = XE_EU_LSC_OP_ATOMIC_UMIN;
		break;

	case DRV_GPU_IR_ATOMIC_CMPXCHG:
		*opcode = XE_EU_LSC_OP_ATOMIC_CMPXCHG;
		break;

	default:
		/* An operation the IR does not define. */
		state->error = 1;
		return 0;
	}

	/* Succeeded: the LSC operation. */
	return 1;
}

/*
 * Lowers ATOMIC: one A64 LSC atomic message of the channels that run it, to
 * the buffer's address plus each channel's byte offset, built as a load
 * builds it; the L1 cache is bypassed, as an atomic must.
 *
 * The data run is the value, or for a compare and exchange the comparator
 * then the new value.  The old value comes back only when an instruction
 * reads it.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp (lower_lsc_memory_logical_send:
 * the data run and the atomic's cache control).
 */
static void
xe_compile_atomic(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg reply;
	uint32_t descriptor;
	uint32_t opcode;
	uint32_t block;
	uint32_t offset_grf;
	uint32_t value_grf;
	uint32_t compare_grf;
	uint32_t predicate_grf;
	uint32_t data_grf;
	uint32_t data_regs;
	uint32_t operands;
	uint32_t payload;
	uint32_t dst;
	int returns;
	int found;

	/* A word of shared memory is changed by its own message. */
	if (inst->location == DRV_GPU_IR_LOCATION_SHARED) {
		xe_compile_atomic_shared(state, inst);
		return;
	}

	/* An atomic on a storage image's texel is not lowered here. */
	if (inst->image_shape != 0U) {
		state->unsupported = 1;
		return;
	}

	/* Finds the buffer's address and the operation. */
	found = xe_compile_address_block(state, inst->location, &block);
	if (!found)
		return;
	found = xe_compile_atomic_opcode(state, inst->immediate, &opcode);
	if (!found)
		return;

	/* Reads the operands' registers: the offset, the value, a compare and exchange's comparator, a predicate. */
	operands = xe_compile_operands(inst);
	offset_grf = xe_compile_grf(state, inst->src[0]);
	value_grf = xe_compile_grf(state, inst->src[1]);
	compare_grf = COMPILE_NO_GRF;
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
		compare_grf = xe_compile_grf(state, inst->src[2]);
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[operands - 1U]);

	/* The old value is asked for only when a later instruction reads it; the result gets its register either way. */
	returns = 0;
	if (inst->dst < state->ir->value_count && state->last_use[inst->dst] > state->index)
		returns = 1;
	dst = xe_compile_define(state, inst->dst);

	/* Takes the address payload, and a compare and exchange's run of two data values. */
	payload = xe_compile_temporaries(state, 2U);
	data_grf = value_grf;
	data_regs = 1U;
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG) {
		data_grf = xe_compile_temporaries(state, 2U);
		data_regs = 2U;
	}
	if (state->out_of_registers != 0)
		return;

	/* The address of the word in each channel. */
	xe_compile_address(state, block, drv_xe_eu_grf_ud(offset_grf), payload);

	/* A compare and exchange sends the comparator, then the new value. */
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(data_grf), drv_xe_eu_grf_ud(compare_grf));
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(data_grf + 1U), drv_xe_eu_grf_ud(value_grf));
	}

	/* The message: two address registers, the data run, and one reply register when the old value is read. */
	reply = drv_xe_eu_null();
	if (returns != 0) {
		reply = drv_xe_eu_grf(dst);
		descriptor = xe_compile_lsc(state, opcode, XE_EU_LSC_ADDR_A64, state->target->lsc_store_l3_writeback, 2U, 1U);
	} else {
		descriptor = xe_compile_lsc(state, opcode, XE_EU_LSC_ADDR_A64, state->target->lsc_store_l3_writeback, 2U, 0U);
	}

	/* A predicated atomic changes the word only for the channels whose predicate is not zero. */
	if (predicate_grf != COMPILE_NO_GRF) {
		xe_compile_predicate(state, predicate_grf);
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      reply,
				      drv_xe_eu_grf(payload),
				      drv_xe_eu_grf(data_grf),
				      XE_EU_SFID_UGM,
				      descriptor,
				      data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				      0,
				      0);
	} else {
		drv_xe_eu_send(&state->code,
			       reply,
			       drv_xe_eu_grf(payload),
			       drv_xe_eu_grf(data_grf),
			       XE_EU_SFID_UGM,
			       descriptor,
			       data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
			       0,
			       0);
	}

	/* The address payload, and a compare and exchange's data run, are free again. */
	xe_compile_free(state, payload, 2U);
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
		xe_compile_free(state, data_grf, 2U);
}

/*
 * Ends a compute thread: a copy of the header, for all the thread's channels,
 * sent to the message gateway with the end-of-thread bit.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_visitor.cpp
 * (emit_cs_terminate, from Gen12.5 on).
 */
static void
xe_compile_terminate_compute(
	struct xe_compile_state *state)
{
	/* Copies the header into the last register, outside the mask. */
	drv_xe_eu_mov_all(&state->code, drv_xe_eu_grf_ud(COMPILE_CS_END_GRF), drv_xe_eu_grf_ud(0U));

	/* Retires the thread: a message of one register. */
	drv_xe_eu_send_all_end(&state->code, drv_xe_eu_grf(COMPILE_CS_END_GRF), XE_EU_SFID_GATEWAY, 1U << XE_EU_DESC_MLEN_SHIFT);
}

/*
 * Records what a dispatch has to program around a compute kernel: the
 * workgroup size, the indirect data the threads read, the threads of a
 * group and the group's shared memory and barrier.
 */
static void
xe_compile_describe_compute(
	const struct xe_compile_state *state,
	struct xe_shader_binary *binary)
{
	/* The workgroup's size along each axis. */
	binary->local_size[0] = state->ir->local_size[0];
	binary->local_size[1] = state->ir->local_size[1];
	binary->local_size[2] = state->ir->local_size[2];

	/* Every thread reads the push data, then its own data when it has any. */
	binary->cross_thread_regs = state->push_regs;
	binary->per_thread_regs = state->per_thread_regs;

	/* The threads of a group, and the group's shared memory. */
	binary->group_threads = xe_compile_group_threads(state);
	binary->shared_bytes = state->ir->shared_bytes;

	/* The barrier, when the kernel has one and a group has more than one thread to wait for. */
	binary->uses_barrier = 0U;
	if (state->ir->uses_barrier != 0U && binary->group_threads > 1U)
		binary->uses_barrier = 1U;
}

/*
 * Returns how many threads a group of the kernel takes: its invocations,
 * one to each channel of a thread (the target's simd); zero for a group of no invocation or of more than
 * the parser allows.
 */
static uint32_t
xe_compile_group_threads(
	const struct xe_compile_state *state)
{
	uint64_t invocations;

	/* The invocations of one group, counted wide so no product wraps. */
	invocations = (uint64_t)state->ir->local_size[0] * state->ir->local_size[1] * state->ir->local_size[2];
	if (invocations == 0U || invocations > DRV_GPU_SPIRV_MAX_GROUP_INVOCATIONS)
		return 0U;

	/* Reports the invocations rounded up to whole threads. */
	return (uint32_t)((invocations + state->target->simd - 1U) / state->target->simd);
}

/*
 * Lowers LOAD_SHARED and STORE_SHARED: an SLM message of one 32-bit word to
 * each channel, the byte offsets as the one address register.  A predicated
 * access runs for the channels whose predicate is not zero; a load's other
 * channels keep what the register held.
 */
static void
xe_compile_shared(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg reply;
	struct xe_eu_reg data;
	uint32_t offset_grf;
	uint32_t predicate_grf;
	uint32_t predicate_operand;
	uint32_t descriptor;
	uint32_t ex_descriptor;
	uint32_t dst;

	/* Reads the register of each channel's byte offset. */
	offset_grf = xe_compile_grf(state, inst->src[0]);

	/* A store sends its word, the second operand; a load sends none, and its predicate is the second operand. */
	data = drv_xe_eu_null();
	predicate_operand = 1U;
	if (inst->op == DRV_GPU_IR_STORE_SHARED) {
		data = drv_xe_eu_grf(xe_compile_grf(state, inst->src[1]));
		predicate_operand = 2U;
	}

	/* A predicated access reads its predicate after the other operands. */
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[predicate_operand]);

	/* The message: one address register, and for a load one reply register, for a store one data register. */
	reply = drv_xe_eu_null();
	if (inst->op == DRV_GPU_IR_LOAD_SHARED) {
		dst = xe_compile_define(state, inst->dst);
		reply = drv_xe_eu_grf(dst);
		descriptor = xe_compile_lsc(state, XE_EU_LSC_OP_LOAD, XE_EU_LSC_ADDR_A32, COMPILE_LSC_CACHE_DEFAULT, 1U, 1U);
		ex_descriptor = 0U;
	} else {
		descriptor = xe_compile_lsc(state, XE_EU_LSC_OP_STORE, XE_EU_LSC_ADDR_A32, COMPILE_LSC_CACHE_DEFAULT, 1U, 0U);
		ex_descriptor = 1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT;
	}

	/* An access outside every predicate runs for every channel. */
	if (predicate_grf == COMPILE_NO_GRF) {
		drv_xe_eu_send(&state->code,
			       reply,
			       drv_xe_eu_grf(offset_grf),
			       data,
			       XE_EU_SFID_SLM,
			       descriptor,
			       ex_descriptor,
			       0,
			       0);
		return;
	}

	/* A predicated one runs where the predicate is not zero. */
	xe_compile_predicate(state, predicate_grf);
	drv_xe_eu_send_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      reply,
			      drv_xe_eu_grf(offset_grf),
			      data,
			      XE_EU_SFID_SLM,
			      descriptor,
			      ex_descriptor,
			      0,
			      0);
}

/*
 * Lowers ATOMIC on a word of shared memory: one SLM atomic message of the
 * channels that run it, the byte offsets as the one address register and
 * the value -- or the comparator then the new value -- as the data run.
 * The old value comes back only when an instruction reads it.
 */
static void
xe_compile_atomic_shared(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg reply;
	uint32_t descriptor;
	uint32_t opcode;
	uint32_t offset_grf;
	uint32_t value_grf;
	uint32_t compare_grf;
	uint32_t predicate_grf;
	uint32_t data_grf;
	uint32_t data_regs;
	uint32_t operands;
	uint32_t dst;
	int returns;
	int found;

	/* The operation. */
	found = xe_compile_atomic_opcode(state, inst->immediate, &opcode);
	if (!found)
		return;

	/* Reads the operands' registers: the offset, the value, a compare and exchange's comparator, a predicate. */
	operands = xe_compile_operands(inst);
	offset_grf = xe_compile_grf(state, inst->src[0]);
	value_grf = xe_compile_grf(state, inst->src[1]);
	compare_grf = COMPILE_NO_GRF;
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
		compare_grf = xe_compile_grf(state, inst->src[2]);
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[operands - 1U]);

	/* The old value is asked for only when a later instruction reads it; the result gets its register either way. */
	returns = 0;
	if (inst->dst < state->ir->value_count && state->last_use[inst->dst] > state->index)
		returns = 1;
	dst = xe_compile_define(state, inst->dst);

	/* A compare and exchange sends the comparator, then the new value, in a run of two. */
	data_grf = value_grf;
	data_regs = 1U;
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG) {
		data_grf = xe_compile_temporaries(state, 2U);
		if (state->out_of_registers != 0)
			return;
		data_regs = 2U;

		/* Copies the comparator and the new value into the run. */
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(data_grf), drv_xe_eu_grf_ud(compare_grf));
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(data_grf + 1U), drv_xe_eu_grf_ud(value_grf));
	}

	/* The message: one address register, the data run, and one reply register when the old value is read. */
	reply = drv_xe_eu_null();
	if (returns != 0) {
		reply = drv_xe_eu_grf(dst);
		descriptor = xe_compile_lsc(state, opcode, XE_EU_LSC_ADDR_A32, COMPILE_LSC_CACHE_DEFAULT, 1U, 1U);
	} else {
		descriptor = xe_compile_lsc(state, opcode, XE_EU_LSC_ADDR_A32, COMPILE_LSC_CACHE_DEFAULT, 1U, 0U);
	}

	/* A predicated atomic changes the word only for the channels whose predicate is not zero. */
	if (predicate_grf != COMPILE_NO_GRF) {
		xe_compile_predicate(state, predicate_grf);
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      reply,
				      drv_xe_eu_grf(offset_grf),
				      drv_xe_eu_grf(data_grf),
				      XE_EU_SFID_SLM,
				      descriptor,
				      data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				      0,
				      0);
	} else {
		drv_xe_eu_send(&state->code,
			       reply,
			       drv_xe_eu_grf(offset_grf),
			       drv_xe_eu_grf(data_grf),
			       XE_EU_SFID_SLM,
			       descriptor,
			       data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
			       0,
			       0);
	}

	/* A compare and exchange's data run is free again. */
	if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
		xe_compile_free(state, data_grf, 2U);
}

/*
 * Lowers the fences `fences` names (DRV_GPU_IR_FENCE_*): a sync.allwr, so
 * every reply the thread asked for is in, then an LSC fence message for
 * buffers -- to the whole tile, the L1 cache written back -- and one for
 * shared memory -- to the workgroup -- each SIMD1 of r0; the encoder waits
 * for each reply before going on, so the thread's earlier accesses are
 * done when the next instruction runs.  A shared-memory fence is left out
 * when the group is one thread, whose messages to shared memory are done
 * in order.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (the memory barrier with LSC, lsc_fence_descriptor_for_intrinsic;
 * Wa_14014063774, the SLM fence), brw_eu_emit.c (brw_memory_fence,
 * gfx12_set_memory_fence_message).
 */
static void
xe_compile_fence(
	struct xe_compile_state *state,
	uint32_t fences)
{
	uint32_t descriptor;
	uint32_t reply;
	int global;
	int shared;

	/* Which memories to order: shared memory only when it exists and is shared between threads. */
	global = 0;
	if ((fences & DRV_GPU_IR_FENCE_GLOBAL) != 0U)
		global = 1;
	shared = 0;
	if ((fences & DRV_GPU_IR_FENCE_SHARED) != 0U && state->ir->shared_bytes != 0U && xe_compile_group_threads(state) > 1U)
		shared = 1;

	/* Nothing to order. */
	if (!global && !shared)
		return;

	/* A register for the replies. */
	reply = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* Every reply in before the fences. */
	drv_xe_eu_sync_function(&state->code, XE_EU_SYNC_ALLWR);

	/* The buffers' fence. */
	if (global) {
		descriptor = drv_xe_eu_lsc_fence_desc(&state->code, XE_EU_LSC_FENCE_TILE, XE_EU_LSC_FLUSH_EVICT, 1U, 1U);
		drv_xe_eu_send_scalar(&state->code, drv_xe_eu_grf_ud(reply), drv_xe_eu_grf_ud(0U), XE_EU_SFID_UGM, descriptor);
	}

	/*
	 * Then shared memory's.  Where the target asks (Gen12.5), every reply is in again right
	 * before it, after the buffers' fence's own wait; without a buffers' fence the sync above
	 * is that one.
	 */
	if (shared) {
		if (state->target->slm_fence_after_allwr != 0U && global)
			drv_xe_eu_sync_function(&state->code, XE_EU_SYNC_ALLWR);
		descriptor = drv_xe_eu_lsc_fence_desc(&state->code, XE_EU_LSC_FENCE_THREADGROUP, XE_EU_LSC_FLUSH_NONE, 1U, 1U);
		drv_xe_eu_send_scalar(&state->code, drv_xe_eu_grf_ud(reply), drv_xe_eu_grf_ud(0U), XE_EU_SFID_SLM, descriptor);
	}

	/* The register is free again. */
	xe_compile_free(state, reply, 1U);
}

/*
 * Lowers BARRIER: its fences, then -- for a group of more than one thread
 * -- the gateway's barrier message, whose payload is zero but for dword 2
 * (the barrier ID from r0.2 twice, and the bit that waits only for the
 * threads still running), and sync.bar, which waits until every thread of
 * the group has sent its message.  The message goes for the whole thread,
 * outside the execution mask: a thread whose channels are all disabled
 * still waits once.  A group of one thread needs no message.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_barrier, setup_barrier_message_payload_gfx125) and brw_generator.cpp
 * (generate_barrier).
 */
static void
xe_compile_barrier(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg dword;
	struct xe_eu_reg identity;
	struct xe_eu_reg copy;
	uint32_t payload;
	uint32_t active;

	/* The fences before the barrier. */
	xe_compile_fence(state, inst->immediate);

	/* A group of one thread waits for nobody. */
	if (xe_compile_group_threads(state) <= 1U)
		return;

	/* The payload and a register to build its dword 2 in. */
	payload = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/* The payload: cleared, then the barrier ID in bits 31:24 of dword 2. */
	drv_xe_eu_mov_all(&state->code, drv_xe_eu_grf_ud(payload), drv_xe_eu_imm_ud(0U));
	dword = drv_xe_eu_grf_ud(payload);
	dword.subnr = COMPILE_BARRIER_DWORD_BYTE;
	identity = drv_xe_eu_grf_scalar(0U, COMPILE_BARRIER_DWORD_BYTE);
	identity.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_AND, dword, identity, drv_xe_eu_imm_ud(COMPILE_BARRIER_ID_MASK));

	/* The ID again in bits 23:16, built in the second register's first dword. */
	copy = drv_xe_eu_grf_scalar(payload + 1U, 0U);
	copy.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(payload + 1U), identity, drv_xe_eu_imm_ud(COMPILE_BARRIER_COPY_SHIFT));
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(payload + 1U), copy, drv_xe_eu_imm_ud(COMPILE_BARRIER_COPY_MASK));

	/* Joins it to dword 2, with the bit of the threads still running where the target has it. */
	identity = drv_xe_eu_grf_scalar(payload, COMPILE_BARRIER_DWORD_BYTE);
	identity.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_OR, dword, identity, copy);
	active = xe_compile_barrier_active(state->target);
	if (active != 0U)
		drv_xe_eu_alu2_scalar(&state->code, XE_EU_OR, dword, identity, drv_xe_eu_imm_ud(active));

	/* The gateway message for the whole thread, then the wait for the group. */
	drv_xe_eu_send_all(&state->code,
			   drv_xe_eu_null(),
			   drv_xe_eu_grf(payload),
			   drv_xe_eu_null(),
			   XE_EU_SFID_GATEWAY,
			   (1U << XE_EU_DESC_MLEN_SHIFT) | COMPILE_GATEWAY_BARRIER,
			   0U);
	drv_xe_eu_sync_function(&state->code, XE_EU_SYNC_BAR);

	/* The registers are free again. */
	xe_compile_free(state, payload, 2U);
}
