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
 * an input primitive:
 *
 *   r0              the thread header
 *   r1              the output URB handles, a dword to a channel: a byte
 *                   offset into the URB in bits 23:0 and the instance
 *                   (gl_InvocationID) in bits 31:27
 *   r2              the input primitive's number, when the kernel reads it
 *                   (3DSTATE_GS Include Primitive ID)
 *   then vertices_in the URB handles of the input vertices, one register to
 *                   a vertex (3DSTATE_GS Include Vertex Handles)
 *   then            the push data, from the dispatch's first register after
 *                   the fixed ones (dispatch_grf_start); no input is pushed
 *                   (Vertex URB Entry Read Length 0), every input is pulled
 *   values          three registers that live for the whole run -- the
 *                   number of vertices emitted, the output handle without the
 *                   instance bits, and the byte address of the next vertex
 *                   -- then the IR's values
 *   staged VUE      as a vertex shader's, r(127 - 4 slots) .. r126:
 *                   [header: shading rate, layer, viewport, point size]
 *                   [position][varyings in ascending location order]
 *
 * An input is read from the producer's VUE with one LSC load through the
 * URB port: one dword to a channel, at the vertex's handle plus 16 bytes to
 * a slot plus 4 bytes to a component.  The vertex is a constant vertex's own
 * register, or a handle chosen channel by channel by comparing the vertex's
 * number with each vertex in turn.  An input the producer does not write
 * reads 0.
 *
 * The output URB entry, with the vertex count dynamic: the vertex count in
 * its first 32 bytes, then the control data header, then the vertices, each
 * a whole number of 32-byte units.  An emit writes the staged VUE two slots
 * at a time with LSC stores to the URB port, at the byte address of the
 * vertex, for the channels that have room for one more vertex (a shader
 * that emits past its OutputVertices loses the extra vertices instead of
 * writing past its entry); then the count and the address move on.  The
 * thread ends with the store of the vertex count.
 *
 * The file is part of compile.c's translation unit: it uses that file's
 * state, constants and helpers, and its functions are declared with the
 * others at the top of compile.c.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (gs_thread_payload, the Gfx20 handle mask), brw_compile_gs.cpp (the output
 * URB entry layout).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_visitor.cpp
 * (emit_urb_writes, the geometry offsets), brw_fs_nir.cpp (emit_gs_vertex,
 * emit_gs_input_load), brw_lower_logical_sends.cpp
 * (lower_urb_write_logical_send_xe2, lower_urb_read_logical_send_xe2).
 */

/* Geometry: the output URB handles, and the input primitive's number when the kernel reads it. */
#define COMPILE_GS_OUTPUT_HANDLES_GRF	1U
#define COMPILE_GS_PRIMITIVE_ID_GRF	2U

/* Geometry: the bits of an output handle that are the URB offset; bits 31:27 are the instance. */
#define COMPILE_GS_HANDLE_MASK		0xFFFFFFU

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

/* Geometry: the registers that live for the whole run (see the conventions). */
#define COMPILE_GS_FIXED_VALUES		3U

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

	/* Ending a strip, several invocations, the primitive's number and the layer are not lowered. */
	if (state->ir->uses_end_primitive != 0U || state->ir->invocations > 1U ||
	    state->ir->uses_primitive_id != 0U || state->ir->writes_layer != 0U) {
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
			if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE)
				state->writes_point_size = 1U;
			else if (inst->location != DRV_GPU_IR_LOCATION_POSITION)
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
		case DRV_GPU_IR_END_PRIMITIVE:
		case DRV_GPU_IR_LOAD_SYSTEM:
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

	/* The input vertices' handles follow r1; the push data follows them. */
	state->gs_handle_grf = COMPILE_GS_PRIMITIVE_ID_GRF;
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

	/* No control data: the shader never ends a strip, and points are all on stream 0. */
	state->gs_control_hwords = 0U;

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
	state->first_value_grf = state->input_grf + COMPILE_GS_FIXED_VALUES;
	state->vue_grf = COMPILE_MAX_GRF - 4U * slots;
	state->last_value_grf = state->vue_grf - 1U;
}

/*
 * Readies a geometry thread before its first instruction: no vertex is
 * emitted yet, the output handle is without the instance bits, the first
 * vertex goes after the vertex count and the control data, and the staged
 * VUE starts as the header's shading rate and zeros.
 */
static void
xe_compile_geometry_prologue(
	struct xe_compile_state *state)
{
	uint32_t grf;

	/* No vertex is emitted yet. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->gs_count_grf), drv_xe_eu_imm_ud(0U));

	/* The output handle without the instance bits, and the place of the first vertex. */
	drv_xe_eu_alu2(&state->code,
		       XE_EU_AND,
		       drv_xe_eu_grf_ud(state->gs_out_grf),
		       drv_xe_eu_grf_ud(COMPILE_GS_OUTPUT_HANDLES_GRF),
		       drv_xe_eu_imm_ud(COMPILE_GS_HANDLE_MASK));
	drv_xe_eu_alu2(&state->code,
		       XE_EU_ADD,
		       drv_xe_eu_grf_ud(state->gs_vertex_grf),
		       drv_xe_eu_grf_ud(state->gs_out_grf),
		       drv_xe_eu_imm_ud(COMPILE_GS_HWORD_BYTES * (1U + state->gs_control_hwords)));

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
		message.cache = XE2_EU_LSC_LOAD_L1UC_L3UC;
		message.reply = vector;
	} else {
		message.cache = XE2_EU_LSC_STORE_L1UC_L3UC;
	}

	/* Packs it; a field out of range poisons the buffer. */
	return drv_xe_eu_lsc_desc(&state->code, &message);
}

/*
 * Lowers a per-vertex input load: one URB load of the dword the input is,
 * in the producer's VUE of the vertex, from the vertex's handle -- a
 * constant vertex's own register, or one chosen channel by channel.  The
 * value is the dword, bit for bit; an input the producer does not write is 0.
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
	uint32_t rank;
	uint32_t dst;
	int chosen;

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
		offset = COMPILE_URB_SLOT_BYTES + 4U * inst->component;
	} else if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
		offset = 4U * COMPILE_VUE_POINT_SIZE;
	} else if (state->producer != NULL &&
		   xe_compile_rank(state->producer->varying_locations, state->producer->varying_count, inst->location, &rank) == 0) {
		offset = COMPILE_URB_SLOT_BYTES * (2U + rank) + 4U * inst->component;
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

	/* A constant vertex's handle is its own register of the payload. */
	handle_grf = COMPILE_NO_GRF;
	if (chosen == 0) {
		handle_grf = state->gs_handle_grf + inst->immediate;
	} else {
		/* A chosen vertex's handle starts as vertex 0's and takes vertex v's on the channels whose number is v. */
		handle_grf = xe_compile_temporaries(state, 1U);
		if (state->out_of_registers != 0)
			return;
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(handle_grf), drv_xe_eu_grf_ud(state->gs_handle_grf));
		null = drv_xe_eu_null();
		null.type = XE_EU_TYPE_D;
		for (vertex = 1U; vertex < state->ir->vertices_in; vertex++) {
			drv_xe_eu_cmp(&state->code, XE_EU_COND_EQ, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_d(index_grf), drv_xe_eu_imm_d(vertex));
			drv_xe_eu_select(&state->code,
					 XE_EU_FLAG_F0_0,
					 drv_xe_eu_grf_ud(handle_grf),
					 drv_xe_eu_grf_ud(state->gs_handle_grf + vertex),
					 drv_xe_eu_grf_ud(handle_grf));
		}
	}

	/* The address of the dword in each channel's vertex. */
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

	/* The address and a chosen handle are free again. */
	xe_compile_free(state, address, 1U);
	if (chosen != 0)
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

	/* The point size is the header's last dword, the position follows the header, a varying follows the position. */
	if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
		if (inst->component != 0U) {
			state->unsupported = 1;
			return;
		}
		grf = state->vue_grf + COMPILE_VUE_POINT_SIZE;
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
 * place on by one vertex.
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

	/* Reads the predicate of the emit's block when it has one. */
	predicate_grf = COMPILE_NO_GRF;
	if (inst->component != 0U)
		predicate_grf = xe_compile_grf(state, inst->src[0]);

	/* Takes the register of the channels that emit, and the address of each write. */
	live_grf = xe_compile_temporaries(state, 1U);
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
	if (predicate_grf != COMPILE_NO_GRF) {
		drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(live_grf), drv_xe_eu_grf_d(live_grf), drv_xe_eu_grf_d(predicate_grf));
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

	/* Counts the vertex and moves the place on by one vertex, for the channels that emitted one. */
	drv_xe_eu_alu2_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      XE_EU_ADD,
			      drv_xe_eu_grf_d(state->gs_count_grf),
			      drv_xe_eu_grf_d(state->gs_count_grf),
			      drv_xe_eu_imm_d(1U));
	drv_xe_eu_alu2_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      XE_EU_ADD,
			      drv_xe_eu_grf_ud(state->gs_vertex_grf),
			      drv_xe_eu_grf_ud(state->gs_vertex_grf),
			      drv_xe_eu_imm_ud(COMPILE_GS_HWORD_BYTES * state->gs_vertex_hwords));

	/* The registers of the emit are free again. */
	xe_compile_free(state, live_grf, 1U);
	xe_compile_free(state, address, 1U);
}

/*
 * Ends a geometry thread: writes how many vertices it emitted into the
 * first dword of its output URB entry and retires.  The handle and the count
 * are the payload in r126 and r127, as a message that ends the thread needs;
 * the staged VUE is dead by now.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_gs.cpp
 * (brw_emit_gs_thread_end, the dynamic vertex count).
 */
static void
xe_compile_terminate_geometry(
	struct xe_compile_state *state)
{
	/* The handle, without the instance bits, and the count, in the last two registers. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(COMPILE_MAX_GRF - 1U), drv_xe_eu_grf_ud(state->gs_out_grf));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(COMPILE_MAX_GRF), drv_xe_eu_grf_ud(state->gs_count_grf));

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
