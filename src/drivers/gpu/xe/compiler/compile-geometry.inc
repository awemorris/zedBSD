/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The geometry part of the code generator, included by compile.c.
 *
 * Register conventions of a SIMD16 geometry thread on Xe2, one channel to
 * an input primitive, or to an invocation of one when the shader runs
 * several times for each:
 *
 *   r0              the thread header
 *   r1              the output URB handles, a dword to a channel: a byte
 *                   offset into the URB in bits 23:0 and the instance
 *                   (gl_InvocationID) in bits 31:27
 *   r2              the input primitive's number, when the kernel reads it
 *                   (3DSTATE_GS Include Primitive ID)
 *   then vertices_in the URB handles of the input vertices (3DSTATE_GS
 *                   Include Vertex Handles): one register to a vertex, a
 *                   dword to a channel, when the shader runs once for each
 *                   primitive; one register in all, the vertex's handle in
 *                   its dword, when it runs several times (the channels are
 *                   then the invocations of one primitive)
 *   then            the push data, from the dispatch's first register after
 *                   the fixed ones (dispatch_grf_start); no input is pushed
 *                   (Vertex URB Entry Read Length 0), every input is pulled
 *   values          three registers that live for the whole run -- the
 *                   number of vertices emitted, the output handle without the
 *                   instance bits, and the byte address of the next vertex
 *                   -- and a fourth, the cut bits gathered so far, when the
 *                   shader ends strips; then the IR's values
 *   staged VUE      as a vertex shader's, r(127 - 4 slots) .. r126:
 *                   [header: shading rate, layer, viewport, point size]
 *                   [position][varyings in ascending location order]
 *
 * An input is read from the producer's VUE with one LSC load through the
 * URB port: one dword to a channel, at the vertex's handle plus 16 bytes to
 * a slot plus 4 bytes to a component.  The vertex is a constant vertex's own
 * register (or its dword of the one register, when the shader runs several
 * times), or a handle chosen channel by channel by comparing the vertex's
 * number with each vertex in turn.  An input the producer does not write
 * reads 0.
 *
 * The output URB entry, with the vertex count dynamic: the vertex count in
 * its first 32 bytes, then the control data header, then the vertices, each
 * a whole number of 32-byte units.  An emit writes the staged VUE two slots
 * at a time with LSC stores to the URB port, at the byte address of the
 * vertex, for the channels that have room for one more vertex (a shader
 * that emits past its OutputVertices loses the extra vertices instead of
 * writing past its entry); then the count and the address move on.
 *
 * A shader that ends strips has a cut bit to each vertex in the control
 * data header (one bit to a vertex, so the header is OutputVertices bits,
 * rounded up to 256): an end sets the bit of the last vertex emitted in a
 * register that gathers a dword of them.  Up to 32 bits the dword is
 * written once, as the thread ends; past 32 bits it is written each time
 * 32 more vertices start (and once more as the thread ends), at the dword's
 * byte offset in the header, which an LSC store takes without a channel
 * mask.  The thread ends with the store of the vertex count.
 *
 * Gen12.5 runs a SIMD8 thread with the same registers (one 32-byte register
 * holds a dword to each of eight channels, so every register above is one
 * register there too) and reaches the URB with the URB shared function's own
 * SIMD8 messages instead of LSC messages:
 *
 *   - the output handle is bits 15:0 of r1 (the instance is bits 31:27 as
 *     on Xe2), and the register after the output handle's value register
 *     holds, instead of the byte address of the next vertex, its per-slot
 *     offset: the vertex's place in 16-byte units (the vertices already
 *     emitted times the vertex's size), so the two registers are one
 *     message header;
 *   - an input is read with one SIMD8 read of the slot the input is in, the
 *     producer's vertex handle as the header, and a reply of a register to
 *     a component up to the one read;
 *   - an emit writes the staged VUE two slots at a time with the SIMD8
 *     write, whose header is the output handle and the per-slot offset and
 *     whose global offset is the slot's place after the vertex count and
 *     the control data header (16-byte units);
 *   - the cut bits are written at global offset 2 as the one dword when
 *     they are 32 or fewer.  Past that a channel mask picks the dword in its
 *     16 bytes (the dword's data goes out four times) and, past 128 bits, a
 *     per-slot offset picks the 16 bytes;
 *   - the thread ends with the vertex count as one data register at global
 *     offset 0.
 *
 * The file is part of compile.c's translation unit: it uses that file's
 * state, constants and helpers, and its functions are declared with the
 * others at the top of compile.c.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (gs_thread_payload, the handle mask of each generation, the instance in
 * bits 31:27), brw_compile_gs.cpp (the output URB entry layout, the control
 * data header's size), brw_eu.h (brw_urb_desc), brw_eu_defines.h
 * (GFX8_URB_OPCODE_SIMD8_READ).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_visitor.cpp
 * (emit_urb_writes, the geometry offsets), brw_fs_nir.cpp (emit_gs_vertex,
 * emit_gs_input_load, emit_gs_end_primitive, emit_gs_control_data_bits,
 * gs_urb_per_slot_dword_index, gs_urb_channel_mask),
 * brw_compile_gs.cpp (brw_emit_gs_thread_end),
 * brw_lower_logical_sends.cpp (lower_urb_write_logical_send_xe2,
 * lower_urb_read_logical_send_xe2, lower_urb_write_logical_send,
 * lower_urb_read_logical_send).
 */

/* Geometry: the output URB handles, and the input primitive's number when the kernel reads it. */
#define COMPILE_GS_OUTPUT_HANDLES_GRF	1U
#define COMPILE_GS_PRIMITIVE_ID_GRF	2U

/*
 * Geometry: the bits of an output handle that are the URB offset, on Xe2 and
 * on Gen12.5; bits 31:27 are the instance.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (gs_thread_payload).
 */
#define COMPILE_GS_HANDLE_MASK_XE2	0xFFFFFFU
#define COMPILE_GS_HANDLE_MASK_GEN125	0xFFFFU
#define COMPILE_GS_INSTANCE_SHIFT	27U

/* Geometry: the most vertices an input primitive has, a triangle with adjacency. */
#define COMPILE_GS_MAX_VERTICES_IN	6U

/*
 * Geometry: the 32-byte unit the vertex count, the control data header and
 * each output vertex take in the output URB entry, the 64-byte unit the
 * entry's size is given in, and the largest entry.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (GFX7_MAX_GS_URB_ENTRY_SIZE_BYTES, GFX7_MAX_GS_OUTPUT_VERTEX_SIZE_BYTES).
 */
#define COMPILE_GS_HWORD_BYTES		32U
#define COMPILE_GS_URB_UNIT_BYTES	64U
#define COMPILE_GS_MAX_URB_ENTRY_BYTES	(512U * 64U)
#define COMPILE_GS_MAX_VERTEX_BYTES	(62U * 16U)

/* Geometry: the registers that live for the whole run (see the conventions), without the cut bits'. */
#define COMPILE_GS_FIXED_VALUES		3U

/*
 * Geometry: the cut bits a register gathers before they are written (a
 * dword), the shift from a vertex's number to its dword, the shift from a
 * dword's number to its byte offset, and the most bits the control data
 * header holds as one dword.
 */
#define COMPILE_GS_CUT_DWORD_BITS	32U
#define COMPILE_GS_CUT_DWORD_SHIFT	5U
#define COMPILE_GS_DWORD_BYTES_SHIFT	2U

/* Geometry: the control data header's unit, in bits. */
#define COMPILE_GS_HWORD_BITS		256U

/* Geometry: the VUE header's second dword is the layer. */
#define COMPILE_VUE_LAYER		1U

/*
 * Geometry: the control data formats of 3DSTATE_GS -- cut bits (a strip
 * ends after the vertex whose bit is set) and stream IDs, which a shader
 * emitting points has.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (GFX7_GS_CONTROL_DATA_FORMAT_GSCTL_CUT,
 * GFX7_GS_CONTROL_DATA_FORMAT_GSCTL_SID).
 */
#define COMPILE_GS_CONTROL_CUT		0U
#define COMPILE_GS_CONTROL_SID		1U

/*
 * Geometry on Gen12.5, where the URB is addressed in 16-byte units: the units
 * of the vertex count's 32 bytes (where the control data header is), the
 * most cut bits one 16-byte unit holds, the shift from a dword's number to
 * its unit, the mask of the dword's place in its unit, and the registers of
 * data a write with a channel mask carries (the dword once for each place it
 * may land on).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_gs_control_data_bits, gs_urb_channel_mask).
 */
#define COMPILE_GS_COUNT_UNITS		2U
#define COMPILE_GS_CUT_UNIT_BITS	128U
#define COMPILE_GS_UNIT_DWORDS_SHIFT	2U
#define COMPILE_GS_UNIT_DWORD_MASK	3U
#define COMPILE_GS_MASKED_DATA_REGS	4U

/*
 * The URB's SIMD8 read message and the bit of the descriptor that says
 * per-slot offsets follow the handles; the write is in compile-graphics.inc.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (GFX8_URB_OPCODE_SIMD8_READ), brw_eu.h (brw_urb_desc).
 */
#define COMPILE_URB_OPCODE_SIMD8_READ	8U
#define COMPILE_URB_PER_SLOT_PRESENT	(1U << 17)

/* Returns the bits of an output handle that are the URB offset. */
static uint32_t
xe_compile_geometry_handle_mask(
	const struct xe_compile_state *state)
{
	/* Xe2 addresses the URB by LSC with a byte offset of 24 bits. */
	if (state->target->urb_through_lsc != 0U)
		return COMPILE_GS_HANDLE_MASK_XE2;

	/* Gen12.5's handle is 16 bits. */
	return COMPILE_GS_HANDLE_MASK_GEN125;
}

/*
 * Returns the descriptor of a SIMD8 URB write at 16-byte unit `global`,
 * whose first run of registers is `header_regs` long: the handles, then the
 * per-slot offsets and the channel mask when present.
 */
static uint32_t
xe_compile_geometry_simd8_write(
	uint32_t global,
	uint32_t header_regs,
	int per_slot,
	int channel_mask)
{
	uint32_t descriptor;

	/* The header run, the write and its offset. */
	descriptor = (header_regs << XE_EU_DESC_MLEN_SHIFT) | COMPILE_DESC_HEADER | COMPILE_URB_OPCODE_SIMD8_WRITE;
	descriptor |= global << COMPILE_URB_GLOBAL_OFFSET_SHIFT;

	/* What follows the handles. */
	if (per_slot != 0)
		descriptor |= COMPILE_URB_PER_SLOT_PRESENT;
	if (channel_mask != 0)
		descriptor |= COMPILE_URB_CHANNEL_MASK_PRESENT;

	/* Succeeded: the descriptor. */
	return descriptor;
}

/*
 * Returns the descriptor of a SIMD8 URB read of the slot at 16-byte unit
 * `slot`: the handle is the one-register header and the reply is `length`
 * registers, component c of the slot in register c.
 */
static uint32_t
xe_compile_geometry_simd8_read(
	uint32_t slot,
	uint32_t length)
{
	uint32_t descriptor;

	/* The header, the reply's length, the read and its offset. */
	descriptor = (1U << XE_EU_DESC_MLEN_SHIFT) | (length << XE_EU_DESC_RLEN_SHIFT) | COMPILE_DESC_HEADER | COMPILE_URB_OPCODE_SIMD8_READ;
	descriptor |= slot << COMPILE_URB_GLOBAL_OFFSET_SHIFT;

	/* Succeeded: the descriptor. */
	return descriptor;
}

/*
 * Lays out a geometry thread: where its handles and its push data are, the
 * per-vertex inputs it reads, the staged VUE and the output URB entry its
 * vertices make.  What the lowering does not cover is refused, and so is an
 * entry larger than the URB takes.
 */
static void
xe_compile_geometry_interface(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t vertex_bytes;
	uint32_t entry_bytes;
	uint32_t control_bits;
	uint32_t fixed;
	uint32_t slots;

	/* An input primitive of no vertex, or of more than a triangle with adjacency has, is inconsistent IR. */
	if (state->ir->vertices_in == 0U || state->ir->vertices_in > COMPILE_GS_MAX_VERTICES_IN) {
		state->error = 1;
		return;
	}

	/* So is a primitive other than points, line strips and triangle strips, or more vertices than the device emits. */
	if ((state->ir->output_topology != DRV_GPU_IR_OUTPUT_POINTS &&
	     state->ir->output_topology != DRV_GPU_IR_OUTPUT_LINE_STRIP &&
	     state->ir->output_topology != DRV_GPU_IR_OUTPUT_TRIANGLE_STRIP) ||
	    state->ir->max_vertices > DRV_GPU_IR_MAX_OUTPUT_VERTICES) {
		state->error = 1;
		return;
	}

	/* More invocations to a primitive than 3DSTATE_GS runs are not lowered. */
	if (state->ir->invocations > DRV_GPU_IR_MAX_GEOMETRY_INVOCATIONS) {
		state->unsupported = 1;
		return;
	}

	/* Lists the located per-vertex inputs read and the varyings written; refuses what a geometry thread has no lowering for. */
	for (index = 0U; index < state->ir->instruction_count; index++) {
		inst = &state->ir->instructions[index];
		switch (inst->op) {
		case DRV_GPU_IR_LOAD_VERTEX_INPUT:
			if (inst->location != DRV_GPU_IR_LOCATION_POSITION && inst->location != DRV_GPU_IR_LOCATION_POINT_SIZE)
				xe_compile_note(state, state->inputs, &state->input_count, inst->location);
			break;

		case DRV_GPU_IR_STORE_OUTPUT:
			/* The layer is in the VUE header, not a varying of its own. */
			if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE)
				state->writes_point_size = 1U;
			else if (inst->location != DRV_GPU_IR_LOCATION_POSITION && inst->location != DRV_GPU_IR_LOCATION_LAYER)
				xe_compile_note(state, state->varyings, &state->varying_count, inst->location);
			break;

		case DRV_GPU_IR_LOAD_INPUT:
		case DRV_GPU_IR_KILL:
		case DRV_GPU_IR_SAMPLE:
		case DRV_GPU_IR_SAMPLE_BIAS:
		case DRV_GPU_IR_SAMPLE_LOD:
		case DRV_GPU_IR_TEXTURE:
		case DRV_GPU_IR_DDX:
		case DRV_GPU_IR_DDX_FINE:
		case DRV_GPU_IR_DDY:
		case DRV_GPU_IR_DDY_FINE:
		case DRV_GPU_IR_LOAD_SHARED:
		case DRV_GPU_IR_STORE_SHARED:
		case DRV_GPU_IR_BARRIER:
			state->unsupported = 1;
			break;

		case DRV_GPU_IR_ATOMIC:
			if (inst->location == DRV_GPU_IR_LOCATION_SHARED)
				state->unsupported = 1;
			break;

		default:
			break;
		}
	}
	if (state->unsupported != 0)
		return;

	/* The input vertices' handles follow r1 and the primitive's number; the push data follows them (one register in all when the shader runs several times). */
	state->gs_handle_grf = COMPILE_GS_PRIMITIVE_ID_GRF;
	if (state->ir->uses_primitive_id != 0U)
		state->gs_handle_grf++;
	state->push_grf = state->gs_handle_grf + state->ir->vertices_in;
	state->input_grf = state->push_grf + state->push_regs;

	/* One output vertex: the header, the position and the varyings, a whole number of 32-byte units. */
	slots = 2U + state->varying_count;
	vertex_bytes = slots * COMPILE_URB_SLOT_BYTES;
	if (vertex_bytes > COMPILE_GS_MAX_VERTEX_BYTES) {
		state->unsupported = 1;
		return;
	}
	state->gs_vertex_hwords = (vertex_bytes + COMPILE_GS_HWORD_BYTES - 1U) / COMPILE_GS_HWORD_BYTES;

	/*
	 * The control data: a cut bit to each vertex when the shader ends
	 * strips, nothing for points (all on stream 0) or for a shader that
	 * never ends one.
	 */
	control_bits = 0U;
	if (state->ir->output_topology != DRV_GPU_IR_OUTPUT_POINTS && state->ir->uses_end_primitive != 0U)
		control_bits = state->ir->max_vertices;
	state->gs_control_bits = control_bits;
	state->gs_control_hwords = (control_bits + COMPILE_GS_HWORD_BITS - 1U) / COMPILE_GS_HWORD_BITS;

	/* The entry: the vertex count, the control data header, then every vertex the shader may emit. */
	entry_bytes = COMPILE_GS_HWORD_BYTES;
	entry_bytes += state->gs_control_hwords * COMPILE_GS_HWORD_BYTES;
	entry_bytes += state->ir->max_vertices * state->gs_vertex_hwords * COMPILE_GS_HWORD_BYTES;

	/* An entry larger than the URB takes is refused. */
	if (entry_bytes > COMPILE_GS_MAX_URB_ENTRY_BYTES) {
		state->unsupported = 1;
		return;
	}

	/* The entry's size in 64-byte units, as 3DSTATE_URB_ALLOC_GS takes it. */
	state->gs_urb_entry_size = (entry_bytes + COMPILE_GS_URB_UNIT_BYTES - 1U) / COMPILE_GS_URB_UNIT_BYTES;

	/* The values that live for the whole run come first, then the IR's; the staged VUE is at the top. */
	state->gs_count_grf = state->input_grf;
	state->gs_out_grf = state->gs_count_grf + 1U;
	state->gs_vertex_grf = state->gs_count_grf + 2U;
	fixed = COMPILE_GS_FIXED_VALUES;
	if (control_bits != 0U) {
		state->gs_cut_grf = state->gs_count_grf + fixed;
		fixed++;
	}
	state->first_value_grf = state->input_grf + fixed;
	state->vue_grf = COMPILE_MAX_GRF - 4U * slots;
	state->last_value_grf = state->vue_grf - 1U;
}

/*
 * Readies a geometry thread before its first instruction: no vertex is
 * emitted yet and no strip ended, the output handle is without the instance
 * bits, the first vertex goes after the vertex count and the control data,
 * and the staged VUE starts as the header's shading rate and zeros.  On
 * Gen12.5 the first vertex's place is the per-slot offset 0 (the global
 * offset of each write skips the count and the control data).
 */
static void
xe_compile_geometry_prologue(
	struct xe_compile_state *state)
{
	uint32_t grf;

	/* No vertex is emitted yet, and no strip is ended. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->gs_count_grf), drv_xe_eu_imm_ud(0U));
	if (state->gs_control_bits != 0U)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->gs_cut_grf), drv_xe_eu_imm_ud(0U));

	/* The output handle without the instance bits, and the place of the first vertex. */
	drv_xe_eu_alu2(&state->code,
		       XE_EU_AND,
		       drv_xe_eu_grf_ud(state->gs_out_grf),
		       drv_xe_eu_grf_ud(COMPILE_GS_OUTPUT_HANDLES_GRF),
		       drv_xe_eu_imm_ud(xe_compile_geometry_handle_mask(state)));
	if (state->target->urb_through_lsc != 0U) {
		drv_xe_eu_alu2(&state->code,
			       XE_EU_ADD,
			       drv_xe_eu_grf_ud(state->gs_vertex_grf),
			       drv_xe_eu_grf_ud(state->gs_out_grf),
			       drv_xe_eu_imm_ud(COMPILE_GS_HWORD_BYTES * (1U + state->gs_control_hwords)));
	} else {
		/* The per-slot offset of the first vertex: none, the global offset skips the count and the control data. */
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->gs_vertex_grf), drv_xe_eu_imm_ud(0U));
	}

	/* The VUE header: the shading rate, then the layer, the viewport and the point size as zeros. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->vue_grf), drv_xe_eu_imm_ud(COMPILE_VUE_SHADING_RATE));
	for (grf = state->vue_grf + 1U; grf < state->vue_grf + 4U; grf++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(grf), drv_xe_eu_imm_ud(0U));

	/* The position and the varyings start as zeros. */
	for (grf = state->vue_grf + 4U; grf < COMPILE_MAX_GRF; grf++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(grf), drv_xe_eu_imm_f(0U));
}

/*
 * Returns the descriptor of an LSC message of `vector` 32-bit words to each
 * channel at a 32-bit address of the URB port: a load whose reply is
 * `vector` registers or a store whose payload is the address register.
 */
static uint32_t
xe_compile_geometry_urb(
	struct xe_compile_state *state,
	uint32_t opcode,
	uint32_t vector)
{
	struct xe_eu_lsc message;

	/* A flat A32 message of D32 elements with the caches bypassed. */
	kern_memset(&message, 0, sizeof(message));
	message.opcode = opcode;
	message.addr_type = XE_EU_LSC_ADDR_FLAT;
	message.addr_size = XE_EU_LSC_ADDR_A32;
	message.data_size = XE_EU_LSC_DATA_D32;
	message.vector = vector;
	message.payload = 1U;
	if (opcode == XE_EU_LSC_OP_LOAD) {
		message.cache = state->target->lsc_load_uncached;
		message.reply = vector;
	} else {
		message.cache = state->target->lsc_store_uncached;
	}

	/* Packs it; a field out of range poisons the buffer. */
	return drv_xe_eu_lsc_desc(&state->code, &message);
}

/*
 * Returns the operand that reads vertex `vertex`'s handle: its own register
 * of the payload, a dword to a channel, or, when the shader runs several
 * times, its dword of the first register, the same for every channel.
 */
static struct xe_eu_reg
xe_compile_geometry_handle(
	const struct xe_compile_state *state,
	uint32_t vertex,
	int instanced)
{
	struct xe_eu_reg handle;

	/* One register to a vertex. */
	if (instanced == 0)
		return drv_xe_eu_grf_ud(state->gs_handle_grf + vertex);

	/* All the handles in the first register, a dword to a vertex, read by every channel. */
	handle = drv_xe_eu_grf_scalar(state->gs_handle_grf, 4U * vertex);
	handle.type = XE_EU_TYPE_UD;
	return handle;
}

/*
 * Lowers a per-vertex input load: one URB load of the dword the input is,
 * in the producer's VUE of the vertex, from the vertex's handle -- a
 * constant vertex's own register, or one chosen channel by channel.  The
 * value is the dword, bit for bit; an input the producer does not write is 0.
 * On Xe2 the load is an LSC load at the dword's byte address; on Gen12.5 a
 * SIMD8 read of the slot, the dword being the reply's register of its
 * component.
 */
static void
xe_compile_load_vertex_input(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg null;
	uint32_t index_grf;
	uint32_t handle_grf;
	uint32_t address;
	uint32_t vertex;
	uint32_t offset;
	uint32_t slot;
	uint32_t component;
	uint32_t reply_grf;
	uint32_t rank;
	uint32_t dst;
	int chosen;
	int instanced;

	/* Only a geometry shader reads a vertex of its input primitive, and only a component up to w. */
	if (state->ir->stage != DRV_GPU_STAGE_GEOMETRY || inst->component > 3U) {
		state->error = 1;
		return;
	}

	/* A constant vertex past the primitive's is inconsistent IR. */
	chosen = 0;
	if (inst->immediate == DRV_GPU_IR_VERTEX_DYNAMIC)
		chosen = 1;
	if (chosen == 0 && inst->immediate >= state->ir->vertices_in) {
		state->error = 1;
		return;
	}

	/* The dword's place in the VUE: the position follows the header, the point size is its last dword, a varying follows the position. */
	if (inst->location == DRV_GPU_IR_LOCATION_POSITION) {
		slot = 1U;
		component = inst->component;
	} else if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
		slot = 0U;
		component = COMPILE_VUE_POINT_SIZE;
	} else if (state->producer != NULL &&
		   xe_compile_rank(state->producer->varying_locations, state->producer->varying_count, inst->location, &rank) == 0) {
		slot = 2U + rank;
		component = inst->component;
	} else {
		/* The producer does not write it: it reads 0. */
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_imm_ud(0U));
		return;
	}

	/* Reads the vertex's number when it is chosen at run time, then gives the value its register. */
	index_grf = COMPILE_NO_GRF;
	if (chosen != 0)
		index_grf = xe_compile_grf(state, inst->src[0]);
	dst = xe_compile_define(state, inst->dst);

	/*
	 * A constant vertex's handle is its own register of the payload, or,
	 * when the shader runs several times, its dword of the one register that
	 * every channel reads.
	 */
	instanced = state->ir->invocations > 1U;
	handle_grf = COMPILE_NO_GRF;
	if (chosen == 0 && instanced == 0) {
		handle_grf = state->gs_handle_grf + inst->immediate;
	} else if (chosen == 0) {
		handle_grf = xe_compile_temporaries(state, 1U);
		if (state->out_of_registers != 0)
			return;
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(handle_grf), xe_compile_geometry_handle(state, inst->immediate, instanced));
	} else {
		/* A chosen vertex's handle starts as vertex 0's and takes vertex v's on the channels whose number is v. */
		handle_grf = xe_compile_temporaries(state, 1U);
		if (state->out_of_registers != 0)
			return;
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(handle_grf), xe_compile_geometry_handle(state, 0U, instanced));
		null = drv_xe_eu_null();
		null.type = XE_EU_TYPE_D;
		for (vertex = 1U; vertex < state->ir->vertices_in; vertex++) {
			drv_xe_eu_cmp(&state->code, XE_EU_COND_EQ, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_d(index_grf), drv_xe_eu_imm_d(vertex));
			drv_xe_eu_select(&state->code,
					 XE_EU_FLAG_F0_0,
					 drv_xe_eu_grf_ud(handle_grf),
					 xe_compile_geometry_handle(state, vertex, instanced),
					 drv_xe_eu_grf_ud(handle_grf));
		}
	}

	/*
	 * Gen12.5 reads the slot with the vertex's handle as the header: the
	 * reply is a register to each component up to the one read.
	 */
	if (state->target->urb_through_lsc == 0U) {
		reply_grf = xe_compile_temporaries(state, component + 1U);
		if (state->out_of_registers != 0)
			return;
		drv_xe_eu_send(&state->code,
			       drv_xe_eu_grf_ud(reply_grf),
			       drv_xe_eu_grf_ud(handle_grf),
			       drv_xe_eu_null(),
			       COMPILE_SFID_URB,
			       xe_compile_geometry_simd8_read(slot, component + 1U),
			       0U,
			       0,
			       0);

		/* The value is the component's register, bit for bit. */
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(reply_grf + component));

		/* The reply and a handle made here are free again. */
		xe_compile_free(state, reply_grf, component + 1U);
		if (chosen != 0 || instanced != 0)
			xe_compile_free(state, handle_grf, 1U);
		return;
	}

	/* The address of the dword in each channel's vertex. */
	offset = COMPILE_URB_SLOT_BYTES * slot + 4U * component;
	address = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(address), drv_xe_eu_grf_ud(handle_grf), drv_xe_eu_imm_ud(offset));

	/* Reads it into the value's register. */
	drv_xe_eu_send(&state->code,
		       drv_xe_eu_grf_ud(dst),
		       drv_xe_eu_grf_ud(address),
		       drv_xe_eu_null(),
		       COMPILE_SFID_URB,
		       xe_compile_geometry_urb(state, XE_EU_LSC_OP_LOAD, 1U),
		       0U,
		       0,
		       0);

	/* The address and a handle made here are free again. */
	xe_compile_free(state, address, 1U);
	if (chosen != 0 || instanced != 0)
		xe_compile_free(state, handle_grf, 1U);
}

/*
 * Lowers an output store: the value is moved bit for bit into its staging
 * register of the VUE, which an emit writes out.
 */
static void
xe_compile_geometry_store_output(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t rank;
	uint32_t grf;

	/* A component beyond w is not lowered. */
	if (inst->component > 3U) {
		state->unsupported = 1;
		return;
	}

	/* The point size is the header's last dword, the layer its second, the position follows the header, a varying follows the position. */
	if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
		if (inst->component != 0U) {
			state->unsupported = 1;
			return;
		}
		grf = state->vue_grf + COMPILE_VUE_POINT_SIZE;
	} else if (inst->location == DRV_GPU_IR_LOCATION_LAYER) {
		if (inst->component != 0U) {
			state->unsupported = 1;
			return;
		}
		grf = state->vue_grf + COMPILE_VUE_LAYER;
	} else if (inst->location == DRV_GPU_IR_LOCATION_POSITION) {
		grf = state->vue_grf + 4U + inst->component;
	} else if (xe_compile_rank(state->varyings, state->varying_count, inst->location, &rank) == 0) {
		grf = state->vue_grf + 8U + 4U * rank + inst->component;
	} else {
		state->unsupported = 1;
		return;
	}

	/* Moves the value into its staging register. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(grf), drv_xe_eu_grf_ud(xe_compile_grf(state, inst->src[0])));
}

/*
 * Lowers EMIT_VERTEX: for the channels of the emit's block that have room
 * for one more vertex, writes the staged VUE at the vertex's place in the
 * output entry two slots at a time, then counts the vertex and moves the
 * place on by one vertex.  Past 32 cut bits, the vertex that starts a new
 * dword of them first writes the dword before.  On Gen12.5 each write is a
 * SIMD8 write whose header is the output handle and the vertex's place (the
 * per-slot offset, in 16-byte units) and whose global offset is the slot
 * after the count and the control data.
 */
static void
xe_compile_emit_vertex(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg null;
	uint32_t predicate_grf;
	uint32_t live_grf;
	uint32_t address;
	uint32_t slots;
	uint32_t first;
	uint32_t count;
	uint32_t vertex_step;
	int flushed;

	/* Reads the predicate of the emit's block when it has one. */
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[0]);

	/* Takes the register of the channels that emit, and the address of each write (Gen12.5 has the per-slot offset instead). */
	live_grf = xe_compile_temporaries(state, 1U);
	address = COMPILE_NO_GRF;
	if (state->target->urb_through_lsc != 0U)
		address = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* The channels with room for one more vertex, and of those the ones whose block runs the emit, in f0.0. */
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_LT,
		      XE_EU_FLAG_F0_0,
		      0,
		      drv_xe_eu_grf_d(live_grf),
		      drv_xe_eu_grf_d(state->gs_count_grf),
		      drv_xe_eu_imm_d(state->ir->max_vertices));
	if (predicate_grf != COMPILE_NO_GRF)
		drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(live_grf), drv_xe_eu_grf_d(live_grf), drv_xe_eu_grf_d(predicate_grf));

	/* Past 32 cut bits, a vertex that starts a new dword writes the dword before first (which leaves f0.0 changed). */
	flushed = 0;
	if (state->gs_control_bits > COMPILE_GS_CUT_DWORD_BITS) {
		xe_compile_flush_cut_bits(state, live_grf);
		if (state->out_of_registers != 0)
			return;
		flushed = 1;
	}
	if (predicate_grf != COMPILE_NO_GRF || flushed != 0) {
		null = drv_xe_eu_null();
		null.type = XE_EU_TYPE_D;
		drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_d(live_grf), drv_xe_eu_imm_d(0U));
	}

	/* Writes the staged VUE two slots at a time at the vertex's place. */
	slots = 2U + state->varying_count;
	for (first = 0U; first < slots; first += count) {
		count = COMPILE_URB_WRITE_SLOTS;
		if (slots - first < count)
			count = slots - first;
		if (state->target->urb_through_lsc == 0U) {
			/* The output handle and the per-slot offset are the two registers of the header; the slot is after the count and the control data. */
			drv_xe_eu_send_masked(&state->code,
					      XE_EU_FLAG_F0_0,
					      drv_xe_eu_null(),
					      drv_xe_eu_grf(state->gs_out_grf),
					      drv_xe_eu_grf(state->vue_grf + 4U * first),
					      COMPILE_SFID_URB,
					      xe_compile_geometry_simd8_write(COMPILE_GS_COUNT_UNITS + 2U * state->gs_control_hwords + first, 2U, 1, 0),
					      (4U * count) << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
					      0,
					      0);
			continue;
		}
		drv_xe_eu_alu2(&state->code,
			       XE_EU_ADD,
			       drv_xe_eu_grf_ud(address),
			       drv_xe_eu_grf_ud(state->gs_vertex_grf),
			       drv_xe_eu_imm_ud(COMPILE_URB_SLOT_BYTES * first));
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      drv_xe_eu_null(),
				      drv_xe_eu_grf(address),
				      drv_xe_eu_grf(state->vue_grf + 4U * first),
				      COMPILE_SFID_URB,
				      xe_compile_geometry_urb(state, XE_EU_LSC_OP_STORE, 4U * count),
				      (4U * count) << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				      0,
				      0);
	}

	/* Counts the vertex and moves the place on by one vertex (its bytes on Xe2, its 16-byte units on Gen12.5), for the channels that emitted one. */
	drv_xe_eu_alu2_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      XE_EU_ADD,
			      drv_xe_eu_grf_d(state->gs_count_grf),
			      drv_xe_eu_grf_d(state->gs_count_grf),
			      drv_xe_eu_imm_d(1U));
	vertex_step = COMPILE_GS_HWORD_BYTES * state->gs_vertex_hwords;
	if (state->target->urb_through_lsc == 0U)
		vertex_step = COMPILE_GS_HWORD_BYTES * state->gs_vertex_hwords / COMPILE_URB_SLOT_BYTES;
	drv_xe_eu_alu2_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      XE_EU_ADD,
			      drv_xe_eu_grf_ud(state->gs_vertex_grf),
			      drv_xe_eu_grf_ud(state->gs_vertex_grf),
			      drv_xe_eu_imm_ud(vertex_step));

	/* The registers of the emit are free again. */
	xe_compile_free(state, live_grf, 1U);
	if (address != COMPILE_NO_GRF)
		xe_compile_free(state, address, 1U);
}

/*
 * Writes the cut bits gathered so far when a vertex starts a new dword of
 * them (the count a multiple of 32), for the channels in `live_grf` that
 * emit: the dword before is written unless no vertex came before, and the
 * gathering starts again from zero (which also forgets an end before the
 * first vertex).  Leaves f0.0 and f0.1 changed.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_gs_vertex, the control data bits of more than 32 vertices).
 */
static void
xe_compile_flush_cut_bits(
	struct xe_compile_state *state,
	uint32_t live_grf)
{
	struct xe_eu_reg null;
	uint32_t start_grf;
	uint32_t nonzero_grf;

	/* Takes the registers of the two decisions. */
	start_grf = xe_compile_temporaries(state, 1U);
	nonzero_grf = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* The emitting channels whose count is a multiple of 32: they start a new dword. */
	drv_xe_eu_alu2(&state->code,
		       XE_EU_AND,
		       drv_xe_eu_grf_d(start_grf),
		       drv_xe_eu_grf_d(state->gs_count_grf),
		       drv_xe_eu_imm_d(COMPILE_GS_CUT_DWORD_BITS - 1U));
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_EQ,
		      XE_EU_FLAG_F0_1,
		      0,
		      drv_xe_eu_grf_d(start_grf),
		      drv_xe_eu_grf_d(start_grf),
		      drv_xe_eu_imm_d(0U));
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(start_grf), drv_xe_eu_grf_d(start_grf), drv_xe_eu_grf_d(live_grf));

	/* Of those, the ones with a dword before to write. */
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_NE,
		      XE_EU_FLAG_F0_1,
		      0,
		      drv_xe_eu_grf_d(nonzero_grf),
		      drv_xe_eu_grf_d(state->gs_count_grf),
		      drv_xe_eu_imm_d(0U));
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(nonzero_grf), drv_xe_eu_grf_d(nonzero_grf), drv_xe_eu_grf_d(start_grf));

	/* Writes the dword before for them. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_1, 0, null, drv_xe_eu_grf_d(nonzero_grf), drv_xe_eu_imm_d(0U));
	xe_compile_control_write(state, 1);
	if (state->out_of_registers != 0)
		return;

	/* Starts gathering again on every channel that starts a new dword. */
	drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_d(start_grf), drv_xe_eu_imm_d(0U));
	drv_xe_eu_alu2_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      XE_EU_AND,
			      drv_xe_eu_grf_ud(state->gs_cut_grf),
			      drv_xe_eu_grf_ud(state->gs_cut_grf),
			      drv_xe_eu_imm_ud(0U));

	/* The registers of the decisions are free again. */
	xe_compile_free(state, start_grf, 1U);
	xe_compile_free(state, nonzero_grf, 1U);
}

/*
 * Writes the dword of cut bits the last vertex emitted falls in -- the
 * dword (count - 1) / 32 of the control data header -- for the channels of
 * f0.1 when `predicated`, all of them otherwise.  With 32 bits or fewer the
 * header is the one dword; past that its byte offset is added to the
 * header's address.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_gs_control_data_bits, gs_urb_per_slot_dword_index, the Xe2 byte
 * offset).
 */
static void
xe_compile_control_write(
	struct xe_compile_state *state,
	int predicated)
{
	uint32_t address;
	uint32_t index_grf;

	/* Gen12.5 writes the dword with the SIMD8 write. */
	if (state->target->urb_through_lsc == 0U) {
		xe_compile_control_write_simd8(state, predicated);
		return;
	}

	/* Takes the registers of the dword's address and of its index. */
	address = xe_compile_temporaries(state, 1U);
	index_grf = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* Past 32 bits the dword's byte offset: (count - 1) / 32 dwords, the dword of the last vertex's bit. */
	if (state->gs_control_bits > COMPILE_GS_CUT_DWORD_BITS) {
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(index_grf), drv_xe_eu_grf_d(state->gs_count_grf), drv_xe_eu_imm_d(0xFFFFFFFFU));
		drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(index_grf), drv_xe_eu_grf_ud(index_grf), drv_xe_eu_imm_ud(COMPILE_GS_CUT_DWORD_SHIFT));
		drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_ud(index_grf), drv_xe_eu_grf_ud(index_grf), drv_xe_eu_imm_ud(COMPILE_GS_DWORD_BYTES_SHIFT));
		drv_xe_eu_alu2(&state->code,
			       XE_EU_ADD,
			       drv_xe_eu_grf_ud(address),
			       drv_xe_eu_grf_ud(state->gs_out_grf),
			       drv_xe_eu_grf_ud(index_grf));

		/* The header follows the vertex count's 32 bytes. */
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(address), drv_xe_eu_grf_ud(address), drv_xe_eu_imm_ud(COMPILE_GS_HWORD_BYTES));
	} else {
		/* The header follows the vertex count's 32 bytes: the one dword. */
		drv_xe_eu_alu2(&state->code,
			       XE_EU_ADD,
			       drv_xe_eu_grf_ud(address),
			       drv_xe_eu_grf_ud(state->gs_out_grf),
			       drv_xe_eu_imm_ud(COMPILE_GS_HWORD_BYTES));
	}

	/* Writes the gathered dword at the address. */
	if (predicated != 0) {
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_1,
				      drv_xe_eu_null(),
				      drv_xe_eu_grf(address),
				      drv_xe_eu_grf(state->gs_cut_grf),
				      COMPILE_SFID_URB,
				      xe_compile_geometry_urb(state, XE_EU_LSC_OP_STORE, 1U),
				      1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				      0,
				      0);
	} else {
		drv_xe_eu_send(&state->code,
			       drv_xe_eu_null(),
			       drv_xe_eu_grf(address),
			       drv_xe_eu_grf(state->gs_cut_grf),
			       COMPILE_SFID_URB,
			       xe_compile_geometry_urb(state, XE_EU_LSC_OP_STORE, 1U),
			       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
			       0,
			       0);
	}

	/* The registers of the write are free again. */
	xe_compile_free(state, address, 1U);
	xe_compile_free(state, index_grf, 1U);
}

/*
 * Writes the dword of cut bits with the SIMD8 write (see
 * xe_compile_control_write()).  With 32 bits or fewer the header's one dword
 * is written whole, from the output handle and the cut bits' register
 * themselves.  Past that a channel mask picks the dword in its 16 bytes (bit
 * (index % 4) of the mask's bits 23:16, the dword sent four times) and, past
 * 128 bits, a per-slot offset picks the 16 bytes, (index / 4) of them; the
 * index is (count - 1) / 32, the dword of the last vertex's bit.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_gs_control_data_bits, gs_urb_per_slot_dword_index,
 * gs_urb_channel_mask), brw_lower_logical_sends.cpp
 * (lower_urb_write_logical_send).
 */
static void
xe_compile_control_write_simd8(
	struct xe_compile_state *state,
	int predicated)
{
	uint32_t header_grf;
	uint32_t data_grf;
	uint32_t index_grf;
	uint32_t header_regs;
	uint32_t data_regs;
	uint32_t descriptor;
	uint32_t next;
	uint32_t data;
	int per_slot;
	int channel_mask;

	/* Past 32 bits a channel mask picks the dword, past 128 bits a per-slot offset the 16 bytes. */
	channel_mask = 0;
	per_slot = 0;
	if (state->gs_control_bits > COMPILE_GS_CUT_DWORD_BITS)
		channel_mask = 1;
	if (state->gs_control_bits > COMPILE_GS_CUT_UNIT_BITS)
		per_slot = 1;

	/* The handles, the per-slot offsets and the channel mask; the dword once, or four times under a mask. */
	header_regs = 1U + (uint32_t)per_slot + (uint32_t)channel_mask;
	data_regs = 1U;
	if (channel_mask != 0)
		data_regs = COMPILE_GS_MASKED_DATA_REGS;
	descriptor = xe_compile_geometry_simd8_write(COMPILE_GS_COUNT_UNITS, header_regs, per_slot, channel_mask);

	/* The one dword of a short header goes from the registers that are already there. */
	if (header_regs == 1U) {
		if (predicated != 0) {
			drv_xe_eu_send_masked(&state->code,
					      XE_EU_FLAG_F0_1,
					      drv_xe_eu_null(),
					      drv_xe_eu_grf(state->gs_out_grf),
					      drv_xe_eu_grf(state->gs_cut_grf),
					      COMPILE_SFID_URB,
					      descriptor,
					      1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
					      0,
					      0);
		} else {
			drv_xe_eu_send(&state->code,
				       drv_xe_eu_null(),
				       drv_xe_eu_grf(state->gs_out_grf),
				       drv_xe_eu_grf(state->gs_cut_grf),
				       COMPILE_SFID_URB,
				       descriptor,
				       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				       0,
				       0);
		}
		return;
	}

	/* Takes the registers of the message and of the dword's index. */
	header_grf = xe_compile_temporaries(state, header_regs);
	data_grf = xe_compile_temporaries(state, data_regs);
	index_grf = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* The handles every write goes to. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(header_grf), drv_xe_eu_grf_ud(state->gs_out_grf));

	/* The dword of the last vertex's bit: (count - 1) / 32. */
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(index_grf), drv_xe_eu_grf_d(state->gs_count_grf), drv_xe_eu_imm_d(0xFFFFFFFFU));
	drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(index_grf), drv_xe_eu_grf_ud(index_grf), drv_xe_eu_imm_ud(COMPILE_GS_CUT_DWORD_SHIFT));

	/* The 16 bytes of the dword: its index / 4. */
	next = header_grf + 1U;
	if (per_slot != 0) {
		drv_xe_eu_alu2(&state->code,
			       XE_EU_SHR,
			       drv_xe_eu_grf_ud(next),
			       drv_xe_eu_grf_ud(index_grf),
			       drv_xe_eu_imm_ud(COMPILE_GS_UNIT_DWORDS_SHIFT));
		next++;
	}

	/* The dword in its 16 bytes: bit (index % 4) of the mask's bits 23:16. */
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(index_grf), drv_xe_eu_grf_ud(index_grf), drv_xe_eu_imm_ud(COMPILE_GS_UNIT_DWORD_MASK));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next), drv_xe_eu_imm_ud(1U));
	drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(index_grf));
	drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(next), drv_xe_eu_imm_ud(COMPILE_URB_CHANNEL_MASK_SHIFT));

	/* The cut bits, once for each dword the write may land on. */
	for (data = 0U; data < data_regs; data++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(data_grf + data), drv_xe_eu_grf_ud(state->gs_cut_grf));

	/* Writes them after the vertex count. */
	if (predicated != 0) {
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_1,
				      drv_xe_eu_null(),
				      drv_xe_eu_grf(header_grf),
				      drv_xe_eu_grf(data_grf),
				      COMPILE_SFID_URB,
				      descriptor,
				      data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
				      0,
				      0);
	} else {
		drv_xe_eu_send(&state->code,
			       drv_xe_eu_null(),
			       drv_xe_eu_grf(header_grf),
			       drv_xe_eu_grf(data_grf),
			       COMPILE_SFID_URB,
			       descriptor,
			       data_regs << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
			       0,
			       0);
	}

	/* The registers of the write are free again. */
	xe_compile_free(state, header_grf, header_regs);
	xe_compile_free(state, data_grf, data_regs);
	xe_compile_free(state, index_grf, 1U);
}

/*
 * Lowers END_PRIMITIVE: sets the cut bit of the last vertex emitted, bit
 * (count - 1) % 32 of the gathered dword (the shift reads the low five bits
 * of its count), for the channels of the end's block.  A shader without cut
 * bits (points) has no strip to end.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_gs_end_primitive).
 */
static void
xe_compile_end_primitive(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg null;
	uint32_t predicate_grf;
	uint32_t bit_grf;

	/* A shader without cut bits has no strip to end. */
	if (state->gs_control_bits == 0U)
		return;

	/* Reads the predicate of the end's block when it has one. */
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[0]);

	/* Takes the registers of the bit. */
	bit_grf = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/* The bit of the last vertex: 1 << (count - 1). */
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(bit_grf + 1U), drv_xe_eu_grf_d(state->gs_count_grf), drv_xe_eu_imm_d(0xFFFFFFFFU));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(bit_grf), drv_xe_eu_imm_ud(1U));
	drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_ud(bit_grf), drv_xe_eu_grf_ud(bit_grf), drv_xe_eu_grf_ud(bit_grf + 1U));

	/* Sets it for the channels of the block, all of them when the block always runs. */
	if (predicate_grf != COMPILE_NO_GRF) {
		null = drv_xe_eu_null();
		null.type = XE_EU_TYPE_D;
		drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_d(predicate_grf), drv_xe_eu_imm_d(0U));
		drv_xe_eu_alu2_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      XE_EU_OR,
				      drv_xe_eu_grf_ud(state->gs_cut_grf),
				      drv_xe_eu_grf_ud(state->gs_cut_grf),
				      drv_xe_eu_grf_ud(bit_grf));
	} else {
		drv_xe_eu_alu2(&state->code,
			       XE_EU_OR,
			       drv_xe_eu_grf_ud(state->gs_cut_grf),
			       drv_xe_eu_grf_ud(state->gs_cut_grf),
			       drv_xe_eu_grf_ud(bit_grf));
	}

	/* The registers of the bit are free again. */
	xe_compile_free(state, bit_grf, 2U);
}

/*
 * Lowers a geometry thread's LOAD_SYSTEM: the input primitive's number, a
 * dword to a channel of its own payload register, or the invocation's
 * number, bits 31:27 of each channel's output handle.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_fs_thread_payload.cpp (gs_thread_payload, the
 * primitive's number and the instance ID).
 */
static void
xe_compile_geometry_system(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t dst;

	/* The invocation's number is the instance in the handles' top bits. */
	if (inst->component == DRV_GPU_IR_SYSTEM_INVOCATION_ID) {
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_alu2(&state->code,
			       XE_EU_SHR,
			       drv_xe_eu_grf_ud(dst),
			       drv_xe_eu_grf_ud(COMPILE_GS_OUTPUT_HANDLES_GRF),
			       drv_xe_eu_imm_ud(COMPILE_GS_INSTANCE_SHIFT));
		return;
	}

	/* A geometry thread has no other built-in; reading this one without asking for it is inconsistent IR. */
	if (inst->component != DRV_GPU_IR_SYSTEM_PRIMITIVE_ID || state->ir->uses_primitive_id == 0U) {
		state->error = 1;
		return;
	}

	/* Moves the number into the value's register. */
	dst = xe_compile_define(state, inst->dst);
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(COMPILE_GS_PRIMITIVE_ID_GRF));
}

/*
 * Ends a geometry thread: writes the cut bits gathered last, then how many
 * vertices it emitted into the first dword of its output URB entry, and
 * retires.  The handle and the count are the payload in r126 and r127, as a
 * message that ends the thread needs; the staged VUE is dead by now.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_gs.cpp
 * (brw_emit_gs_thread_end, the dynamic vertex count).
 */
static void
xe_compile_terminate_geometry(
	struct xe_compile_state *state)
{
	struct xe_eu_reg null;

	/*
	 * The cut bits gathered since the last write: all of them in one dword
	 * when they are 32 or fewer; past that, the dword of the last vertex,
	 * for the channels that emitted one (no vertex, no dword to name).
	 */
	if (state->gs_control_bits > COMPILE_GS_CUT_DWORD_BITS) {
		null = drv_xe_eu_null();
		null.type = XE_EU_TYPE_D;
		drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_1, 0, null, drv_xe_eu_grf_d(state->gs_count_grf), drv_xe_eu_imm_d(0U));
		xe_compile_control_write(state, 1);
	} else if (state->gs_control_bits != 0U) {
		xe_compile_control_write(state, 0);
	}

	/* The handle, without the instance bits, and the count, in the last two registers. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(COMPILE_MAX_GRF - 1U), drv_xe_eu_grf_ud(state->gs_out_grf));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(COMPILE_MAX_GRF), drv_xe_eu_grf_ud(state->gs_count_grf));

	/* Gen12.5 writes the count as one data register at the entry's first 16 bytes, with no mask. */
	if (state->target->urb_through_lsc == 0U) {
		drv_xe_eu_send(&state->code,
			       drv_xe_eu_null(),
			       drv_xe_eu_grf(COMPILE_MAX_GRF - 1U),
			       drv_xe_eu_grf(COMPILE_MAX_GRF),
			       COMPILE_SFID_URB,
			       xe_compile_geometry_simd8_write(0U, 1U, 0, 0),
			       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
			       0,
			       1);
		return;
	}

	/* Writes the count at the entry's start and ends the thread. */
	drv_xe_eu_send(&state->code,
		       drv_xe_eu_null(),
		       drv_xe_eu_grf(COMPILE_MAX_GRF - 1U),
		       drv_xe_eu_grf(COMPILE_MAX_GRF),
		       COMPILE_SFID_URB,
		       xe_compile_geometry_urb(state, XE_EU_LSC_OP_STORE, 1U),
		       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
		       0,
		       1);
}

/* Records in the binary what the draw programs around a geometry kernel. */
static void
xe_compile_describe_geometry(
	const struct xe_compile_state *state,
	struct xe_shader_binary *binary)
{
	/* Where the push data starts, and the located inputs read from the producer's VUE. */
	binary->dispatch_grf_start = state->push_grf;
	binary->input_count = state->input_count;
	kern_memcpy(binary->input_locations, state->inputs, sizeof(state->inputs));

	/* The varyings it writes, as a vertex kernel's, and its point size. */
	binary->varying_count = state->varying_count;
	kern_memcpy(binary->varying_locations, state->varyings, sizeof(state->varyings));
	binary->writes_point_size = state->writes_point_size;

	/* The primitives it takes and emits. */
	binary->vertices_in = state->ir->vertices_in;
	binary->output_topology = state->ir->output_topology;

	/* The layout of its output URB entry. */
	binary->output_vertex_hwords = state->gs_vertex_hwords;
	binary->control_data_hwords = state->gs_control_hwords;
	binary->urb_entry_size = state->gs_urb_entry_size;

	/* The times it runs for each input primitive, one when the shader does not say. */
	binary->invocations = state->ir->invocations;
	if (binary->invocations == 0U)
		binary->invocations = 1U;

	/* Points carry stream IDs in their control data; strips cut bits. */
	binary->control_data_format = COMPILE_GS_CONTROL_CUT;
	if (state->ir->output_topology == DRV_GPU_IR_OUTPUT_POINTS)
		binary->control_data_format = COMPILE_GS_CONTROL_SID;

	/* What the payload carries and what the clipper reads from the VUE. */
	binary->uses_primitive_id = state->ir->uses_primitive_id;
	binary->writes_layer = state->ir->writes_layer;
}
