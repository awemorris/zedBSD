/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vertex and fragment part of the code generator, included by
 * compile.c.
 *
 * Register conventions of a SIMD16 vertex thread on Xe2:
 *
 *   r0              the thread header
 *   r1              the URB handles of the sixteen vertices, a byte offset each
 *   r2 ..           the push data (push_regs registers, scalar regions)
 *   then            four registers to an attribute (x, y, z, w of each
 *                   vertex), attributes in ascending location order -- the
 *                   order of the vertex elements the draw programs
 *   after them      the values, up to the staged VUE
 *   r(127 - 4 s) .. r126
 *                   the VUE of s slots, [header][position][varyings in
 *                   ascending location order], four registers to a slot; its
 *                   last two slots are the data of the URB write that ends
 *                   the thread, whose addresses are in r127
 *
 * A URB write is an LSC store to the URB port of one 32-bit address to each
 * vertex -- its handle plus 16 bytes to a slot -- and of up to eight
 * registers of data, two slots; the slots go out two at a time from the
 * end, a lone first slot on its own.
 *
 * A vertex shader whose staged VUE would leave fewer than
 * COMPILE_VS_MIN_VALUES registers to its values (sixteen attributes and
 * sixteen varyings, say) writes its VUE directly instead: zeros to every
 * slot at the start, then each store as a URB write of the one component it
 * stores (a store of a component mask), and at the end the header's first
 * dword, which ends the thread from r126 (addresses) and r127 (data).
 *
 * On Gen12.5 a vertex thread has eight channels, so every register above
 * holds the eight vertices of the thread (32 bytes), r1 holds their URB
 * handles, which the write message takes as they are, and the attributes,
 * the staged VUE and the values are laid out in the same registers as on
 * Xe2.  A URB write is the URB shared function's SIMD8 write message, not
 * an LSC store: its first run of registers is the handles (and, for a
 * write of some components only, a register of channel masks after them),
 * its second run the data, a register to a component of a slot, and the
 * slot to write is the message's global offset, in 16-byte units, not an
 * address.  The slots still go out two at a time from the end; the last
 * write ends the thread with the handles copied to r127.  A
 * write of some components only carries the data a register to a component
 * of the slot, from its first -- the component takes its own place, and the
 * registers before it are not read -- so it sends as many registers as its
 * highest component is high.  A vertex shader that writes its VUE directly
 * ends the thread from r125 (handles, channel masks) and r127 (data); the
 * registers of its values stop at r124.
 *
 * Register conventions of a SIMD16 fragment thread on Xe2:
 *
 *   r0              the thread header in bytes 0 .. 31; the pixel
 *                   positions, the facing and the dispatched pixels in bytes
 *                   32 .. 63
 *   r1, r2          the two perspective barycentrics of each pixel
 *   then            only when the kernel reads them, a register each: the
 *                   two linear barycentrics (two registers), the source depth,
 *                   the source w and the input coverage mask
 *   then            the push data
 *   then            the inputs' setup data: five components to a register,
 *                   twelve bytes each -- the value at the provoking vertex
 *                   a0, then a1 - a0 and a2 - a0 -- an input taking four
 *                   components in ascending location order
 *   after them      the values, up to the staged outputs
 *   r(124 - 4 n) .. r(127 - 4 n)
 *                   colour location n (0 to 3); a dual-source shader's second
 *                   colour takes location 1's registers
 *   below them      the stored gl_FragDepth and gl_SampleMask, when stored
 *
 * Each colour location the shader stores goes out with its own render-target
 * write, in ascending order, to binding table entry XE_SHADER_RT_BTI(n) with
 * render target index n; the last one ends the thread.  A shader that
 * discards keeps its live pixels in f1.0, loaded from the dispatched pixels
 * at the start, and writes only to them.
 *
 * On Gen12.5 a fragment thread has eight channels, two subspans, and a
 * register of 32 bytes holds the eight pixels' value of one 32-bit quantity,
 * so the register counts of the colours, the staged outputs and every
 * message are Xe2's.  What differs is where the thread's payload puts things
 * (struct xe_compile_fs_layout, one table to a target):
 *
 *   r0              the thread header, nothing else
 *   r1              the dispatched pixels, the facing and the x and y of the
 *                   two subspans
 *   r2, r3          the two perspective barycentrics of each pixel
 *   then            only when the kernel reads them, as on Xe2 but for the
 *                   sample position offsets, which the compiler never reads:
 *                   the two linear barycentrics (two registers), the source
 *                   depth, the source w and the input coverage mask
 *   then            the push data
 *   then            the inputs' setup data: two components to a register,
 *                   sixteen bytes each, whose last dword is a0 and whose
 *                   first two are the differences the two multiply-adds use
 *
 * The render-target write is the SIMD8 form of the message: its control is
 * the subspan-0-and-1 single-source or dual-source one, its render target
 * index is in the extended descriptor from bit 12, and the extended
 * descriptor does not say that a depth or an oMask is present (the pixel
 * shader state does), so every write of a shader that stores either carries
 * both the oMask and the depth slots it stores, whichever render target it
 * goes to.
 *
 * A sampler message is a payload of consecutive registers -- a header when
 * it has a texel offset, is a gather or is the sample count query (sampleinfo,
 * which has no parameter), then one register to a parameter --
 * and a reply of four registers.  The n-th sampled image of the shader's
 * uniforms is binding table entry 1 + n and sampler n, in every stage.  The
 * message's parameters, their order and its type are the same on both
 * targets; its SIMD mode is the same two bits (the one-register mode and the
 * half-width mode a 16-bit payload takes), which mean sixteen channels on Xe2
 * and eight on Gen12.5.
 *
 * The file is part of compile.c's translation unit: it uses that file's
 * state, constants and helpers, and its functions are declared with the
 * others at the top of compile.c.
 */

/*
 * Vertex: the URB handles, then the push data; an attribute takes four
 * registers after it.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (vs_thread_payload), brw_fs_nir.cpp (the vertex load_input offsets).
 */
#define COMPILE_VS_HANDLE_GRF		1U
#define COMPILE_VS_PUSH_GRF		2U

/*
 * Where one target's fragment thread puts what the code generator reads, and
 * how its render-target write says what it carries.
 *
 * One constant table exists for each target (xe_compile_fs_xe2,
 * xe_compile_fs_gen125); a compile of a fragment shader keeps a pointer to its
 * target's in the state.  Registers are numbered from r0; a byte is a byte of
 * the register named.
 *
 *  - bary_grf: the first register of the perspective barycentrics, two
 *    registers: the barycentric the first difference multiplies, then the one
 *    the second multiplies.
 *  - setup_grf: the first register after the barycentrics, where what the
 *    kernel asks for follows in order.
 *  - subspan_grf, subspan_x_byte, subspan_y_byte: the register of the subspan
 *    coordinates, and the byte of the x and of the y of subspan 0 in it, as
 *    16-bit words; subspan k's are four bytes on from each.
 *  - facing_grf, facing_byte, back_facing: the register and byte of the dword
 *    that holds the facing word, and the bit of it set for a back face.
 *  - dispatch_grf, dispatch_byte: the register and byte of the 16-bit word of
 *    the dispatched pixels, a bit to a pixel.
 *  - setup_components, setup_bytes: the components of an input's setup data
 *    that one register holds, and the bytes of one component's plane.
 *  - plane_a0_byte, plane_d1_byte, plane_d2_byte: in a component's plane, the
 *    byte of the value at the provoking vertex, of the difference the first
 *    barycentric multiplies and of the one the second multiplies.
 *  - rt_single, rt_dual: the message control of the render-target write for
 *    one colour and for two (dual source), at bit 8 of the descriptor.
 *  - rt_index_shift: the bit of the extended descriptor where the render
 *    target index starts.
 *  - rt_present_bits: nonzero when the extended descriptor says that the
 *    payload carries a source depth and an oMask (Xe2); zero when the pixel
 *    shader state does (Gen12.5).
 */
struct xe_compile_fs_layout {
	uint32_t bary_grf;
	uint32_t setup_grf;
	uint32_t subspan_grf;
	uint32_t subspan_x_byte;
	uint32_t subspan_y_byte;
	uint32_t facing_grf;
	uint32_t facing_byte;
	uint32_t back_facing;
	uint32_t dispatch_grf;
	uint32_t dispatch_byte;
	uint32_t setup_components;
	uint32_t setup_bytes;
	uint32_t plane_a0_byte;
	uint32_t plane_d1_byte;
	uint32_t plane_d2_byte;
	uint32_t rt_single;
	uint32_t rt_dual;
	uint32_t rt_index_shift;
	uint32_t rt_present_bits;
};

/*
 * The fragment layout of Xe2: the pixel positions, the facing and the
 * dispatched pixels in bytes 32 .. 63 of r0; the perspective barycentrics in
 * r1 and r2; five components of twelve bytes to a setup register, a0 first
 * and then the two differences; the SIMD16 render-target write with its
 * index at bit 21 of the extended descriptor.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (setup_fs_payload_gfx20), brw_builder.cpp (the Gfx20 barycentric
 * registers), brw_compile_fs.cpp (brw_emit_interpolation_setup, the Gfx20
 * subspan coordinates; brw_assign_urb_setup, the Gfx20 vertex setup data; the
 * dispatch mask in R0.15), brw_fs_nir.cpp (emit_frontfacing_interpolation:
 * bit 11 of the facing word at byte 36; the Gfx20 order of the plane
 * parameters), brw_eu_defines.h (the SIMD16 single-source and dual-source
 * render-target write controls), brw_lower_logical_sends.cpp
 * (lower_fb_write_logical_send, the Gfx20 extended descriptor).
 */
static const struct xe_compile_fs_layout xe_compile_fs_xe2 = {
	1U,	/* bary_grf */
	3U,	/* setup_grf */
	0U,	/* subspan_grf */
	40U,	/* subspan_x_byte */
	42U,	/* subspan_y_byte */
	0U,	/* facing_grf */
	36U,	/* facing_byte */
	0x800U,	/* back_facing */
	0U,	/* dispatch_grf */
	60U,	/* dispatch_byte */
	5U,	/* setup_components */
	12U,	/* setup_bytes */
	0U,	/* plane_a0_byte */
	4U,	/* plane_d1_byte */
	8U,	/* plane_d2_byte */
	0U,	/* rt_single */
	2U,	/* rt_dual */
	21U,	/* rt_index_shift */
	1U	/* rt_present_bits */
};

/*
 * The fragment layout of Gen12.5: the dispatched pixels, the facing and the
 * subspan coordinates in r1; the perspective barycentrics in r2 and r3; two
 * components of sixteen bytes to a setup register, whose last dword is a0 and
 * whose first two are the two differences; the SIMD8 render-target write
 * (subspans 0 and 1) with its index at bit 12 of the extended descriptor.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_thread_payload.cpp
 * (setup_fs_payload_gfx9), brw_compile_fs.cpp (brw_emit_interpolation_setup:
 * the subspan coordinates at R1.4 and R1.5 as words; brw_assign_urb_setup,
 * the vertex setup data of four dwords to a component), brw_fs_nir.cpp
 * (brw_interp_reg and the order of the plane parameters before Gfx20: a0 in
 * component 3, the differences in components 1 and 0; the dispatch mask in
 * R1.7; emit_frontfacing_interpolation: bit 15 of the word at R1.1),
 * brw_eu_defines.h (BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD8_SINGLE_SOURCE_SUBSPAN01,
 * BRW_DATAPORT_RENDER_TARGET_WRITE_SIMD8_DUAL_SOURCE_SUBSPAN01),
 * brw_lower_logical_sends.cpp (lower_fb_write_logical_send: the render
 * target index in the extended descriptor from bit 12, and no depth or oMask
 * bit there).
 */
static const struct xe_compile_fs_layout xe_compile_fs_gen125 = {
	2U,	/* bary_grf */
	4U,	/* setup_grf */
	1U,	/* subspan_grf */
	8U,	/* subspan_x_byte */
	10U,	/* subspan_y_byte */
	1U,	/* facing_grf */
	4U,	/* facing_byte */
	0x8000U,	/* back_facing */
	1U,	/* dispatch_grf */
	28U,	/* dispatch_byte */
	2U,	/* setup_components */
	16U,	/* setup_bytes */
	12U,	/* plane_a0_byte */
	0U,	/* plane_d1_byte */
	4U,	/* plane_d2_byte */
	4U,	/* rt_single */
	2U,	/* rt_dual */
	12U,	/* rt_index_shift */
	0U	/* rt_present_bits */
};

/*
 * Fragment: the offsets of the pixels of a subspan (x 0 1 0 1, y 0 0 1 1) as
 * immediates of eight nibbles, repeated for the channels.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_fs.cpp
 * (brw_emit_interpolation_setup, the pixel position).
 */
#define COMPILE_FS_PIXEL_X		0x10101010U
#define COMPILE_FS_PIXEL_Y		0x11001100U

/* The bits of the float 0.5: the centre of a pixel. */
#define COMPILE_FLOAT_HALF		0x3F000000U

/*
 * Vertex: the VUE header's first dword, the coarse pixel shading rate of
 * the primitive (1x1, two half floats of 1.0), and its point size, dword 3.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_visitor.cpp
 * (emit_urb_writes, has_coarse_pixel_primitive_and_cb).
 */
#define COMPILE_VUE_SHADING_RATE	0x3C003C00U
#define COMPILE_VUE_POINT_SIZE		3U

/* Vertex: the fewest value registers a staged VUE leaves; fewer write the VUE directly. */
#define COMPILE_VS_MIN_VALUES		32U

/* Vertex: the slots of one URB write, and the bytes of one slot. */
#define COMPILE_URB_WRITE_SLOTS		2U
#define COMPILE_URB_SLOT_BYTES		16U

/*
 * Vertex: the registers at the top that a VUE written directly keeps for
 * the write that ends the thread -- addresses and data on Xe2, handles,
 * channel masks and data on Gen12.5.
 */
#define COMPILE_DIRECT_VUE_REGS_LSC	2U
#define COMPILE_DIRECT_VUE_REGS_SIMD8	3U

/*
 * The URB's SIMD8 write message of Gen12.5: the message type (bits 3:0),
 * the global offset, in 16-byte units, of the first slot (bits 14:4), the
 * channel masks present after the handles (bit 15); the mask of a write
 * of some components is the components' bits at bit 16 of each channel's
 * dword.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h (brw_urb_desc),
 * brw_eu_defines.h (GFX8_URB_OPCODE_SIMD8_WRITE),
 * brw_lower_logical_sends.cpp (lower_urb_write_logical_send), brw_fs_nir.cpp
 * (the channel mask of a masked write, mask << 16).
 */
#define COMPILE_URB_OPCODE_SIMD8_WRITE	7U
#define COMPILE_URB_GLOBAL_OFFSET_SHIFT	4
#define COMPILE_URB_CHANNEL_MASK_PRESENT	(1U << 15)
#define COMPILE_URB_CHANNEL_MASK_SHIFT	16

/*
 * The shared functions: the sampler, the render cache and the URB.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h (enum
 * brw_message_target).
 */
#define COMPILE_SFID_SAMPLER		2U
#define COMPILE_SFID_RENDER_CACHE	5U
#define COMPILE_SFID_URB		6U

/*
 * The render-target write's descriptor and extended descriptor: in the
 * descriptor the message type (bits 17:14), the message control (bits 13:8,
 * the layout's rt_single and rt_dual) and the last render target (bit 12);
 * in the extended descriptor the render target index (the layout's
 * rt_index_shift), and on Xe2 the source depth and the oMask present (bits 13
 * and 12).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h
 * (brw_fb_write_desc), brw_eu_defines.h
 * (GFX6_DATAPORT_WRITE_MESSAGE_RENDER_TARGET_WRITE),
 * brw_lower_logical_sends.cpp (lower_fb_write_logical_send).
 */
#define COMPILE_DESC_RT_WRITE		(12U << 14)
#define COMPILE_DESC_RT_CONTROL_SHIFT	8
#define COMPILE_DESC_RT_LAST		(1U << 12)
#define COMPILE_EX_RT_DEPTH		(1U << 13)
#define COMPILE_EX_RT_OMASK		(1U << 12)

/* A message descriptor's header-present bit. */
#define COMPILE_DESC_HEADER		(1U << 19)

/*
 * The sampler's descriptor: the sampler (bits 11:8), the low five bits of
 * the message type (16:12) and its sixth (31, which no message the
 * compiler sends sets, and which Gen12.5 has no use for), the SIMD mode
 * (bits 18:17 and 29: mode 1 is the form whose parameters are 32-bit, to a
 * register each -- SIMD16 on Xe2, SIMD8 on Gen12.5 -- and with bit 29 mode 5,
 * the half-width form, SIMD16H or SIMD8H, whose parameters are 16-bit), and
 * 32-bit replies (bit 30 clear).  The header takes the texel offsets and a
 * gather's channel in dword 2, and the sampler state pointer of r0.3 without
 * its low five bits in dword 3.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu.h
 * (brw_sampler_desc), brw_eu_defines.h (XE2_SAMPLER_SIMD_MODE_SIMD16,
 * XE2_SAMPLER_SIMD_MODE_SIMD16H, BRW_SAMPLER_SIMD_MODE_SIMD8,
 * GFX10_SAMPLER_SIMD_MODE_SIMD8H),
 * brw_lower_logical_sends.cpp (lower_sampler_logical_send).
 */
#define COMPILE_SAMPLER_INDEX_SHIFT	8
#define COMPILE_SAMPLER_TYPE_SHIFT	12
#define COMPILE_SAMPLER_TYPE_LOW	0x1FU
#define COMPILE_SAMPLER_TYPE_HIGH_SHIFT	31
#define COMPILE_SAMPLER_SIMD_MODE_FULL	(1U << 17)
#define COMPILE_SAMPLER_HALF		(1U << 29)
#define COMPILE_SAMPLER_REPLY_REGS	4U
#define COMPILE_SAMPLER_OFFSET_BYTE	8U
#define COMPILE_SAMPLER_STATE_BYTE	12U
#define COMPILE_SAMPLER_STATE_MASK	0xFFFFFFE0U
#define COMPILE_GATHER_CHANNEL_SHIFT	16

/* The highest sampler a descriptor names. */
#define COMPILE_MAX_SAMPLER		15U

/*
 * The sampler's fetch of one sample of a multisampled surface (ld2dms_w),
 * and its parameters: the sample, the four words of the multisample control
 * surface (zero: no surface here is compressed), then the integer u and v
 * and, for an array, r -- each a 16-bit value per channel, the channels of
 * a parameter packed into the low half of a register of its own (SIMD16H on
 * Xe2 and SIMD8H on Gen12.5, the only mode the message has from Gfx12.5 on).
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_eu_defines.h
 * (GFX9_SAMPLER_MESSAGE_SAMPLE_LD2DMS_W, XE2_SAMPLER_SIMD_MODE_SIMD16H) and
 * brw_lower_logical_sends.cpp (lower_sampler_logical_send: the ld2dms_w
 * parameters, the 16-bit payload from Gfx12.5 on, a register to each).
 */
#define COMPILE_SAMPLER_LD2DMS_W	28U
#define COMPILE_MULTISAMPLE_CONTROL	4U

/* The IR sampler messages a sample with a bias, a level of detail or neither sends. */
#define COMPILE_SAMPLE			0U
#define COMPILE_SAMPLE_BIAS		1U
#define COMPILE_SAMPLE_LOD		2U

/*
 * A cube array's sample_l and sample_b on Xe2 take the level of detail or
 * the bias and the layer in one parameter: the layer, rounded to even and
 * clamped to 0..511, in the low nine bits, the level's or bias's bits above
 * them.
 *
 * Values referenced: Mesa 25.0.7
 * src/intel/compiler/intel_nir_lower_texture.c (pack_lod_and_array_index).
 */
#define COMPILE_LAYER_MAX		511U
#define COMPILE_LEVEL_LAYER_MASK	0xFFFFFE00U

/*
 * Reads what a vertex or fragment shader reads and writes, and places its
 * payload, its values and its staged outputs (see the conventions).
 */
static void
xe_compile_graphics_interface(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t next;
	uint32_t top;
	uint32_t outputs;
	uint32_t highest;

	/* Lists every input read and every output written; notes what else the shader does. */
	for (index = 0U; index < state->ir->instruction_count; index++) {
		inst = &state->ir->instructions[index];
		if (inst->op == DRV_GPU_IR_LOAD_INPUT && state->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
		    inst->location == DRV_GPU_SHADER_LOCATION_FRONT_FACING) {
			/* The facing bit is in r0, not an input of its own. */
			continue;
		} else if (inst->op == DRV_GPU_IR_LOAD_INPUT && state->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
			   inst->location == DRV_GPU_SHADER_LOCATION_FRAG_COORD) {
			/* The pixel position needs no input; its depth and w come in the payload when read. */
			if (inst->component == 2U)
				state->uses_depth = 1U;
			if (inst->component == 3U)
				state->uses_w = 1U;
		} else if (inst->op == DRV_GPU_IR_LOAD_INPUT && state->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
			   inst->location == DRV_GPU_SHADER_LOCATION_SAMPLE_MASK) {
			/* gl_SampleMaskIn is the payload's input coverage mask. */
			state->uses_coverage_mask = 1U;
		} else if (inst->op == DRV_GPU_IR_LOAD_INPUT) {
			/* An attribute or an input, which the linear barycentrics interpolate when it has no perspective. */
			xe_compile_note(state, state->inputs, &state->input_count, inst->location);
			if (state->ir->stage == DRV_GPU_STAGE_FRAGMENT && xe_compile_input_linear(state, inst->location))
				state->uses_linear = 1U;
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT && state->ir->stage == DRV_GPU_STAGE_VERTEX) {
			/* The point size is in the VUE header; the position has its slot; a varying gets one. */
			if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE)
				state->writes_point_size = 1U;
			else if (inst->location != DRV_GPU_IR_LOCATION_POSITION)
				xe_compile_note(state, state->varyings, &state->varying_count, inst->location);
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT && inst->location == DRV_GPU_IR_LOCATION_SECOND_COLOR) {
			/* The second colour of a dual-source write, which goes with location 0's. */
			state->uses_second_color = 1U;
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT && inst->location == DRV_GPU_IR_LOCATION_FRAG_DEPTH) {
			/* gl_FragDepth goes out as the source depth of every render-target write. */
			state->writes_depth = 1U;
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT && inst->location == DRV_GPU_IR_LOCATION_SAMPLE_MASK) {
			/* gl_SampleMask goes out as the oMask of every render-target write. */
			state->writes_sample_mask = 1U;
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT && inst->location < XE_SHADER_MAX_COLOR_OUTPUTS) {
			/* A colour location gets a render-target write. */
			state->fs_outputs |= 1U << inst->location;
		} else if (inst->op == DRV_GPU_IR_STORE_OUTPUT) {
			/* Any other output (a colour past the render targets, the stencil reference) is not lowered. */
			state->unsupported = 1U;
		} else if (inst->op == DRV_GPU_IR_KILL) {
			state->uses_kill = 1U;
		}
	}

	/* A discard belongs to a fragment shader. */
	if (state->uses_kill != 0U && state->ir->stage != DRV_GPU_STAGE_FRAGMENT)
		state->unsupported = 1;

	/* A second colour goes with location 0's alone (Vulkan: dual source writes attachment 0). */
	if (state->uses_second_color != 0U && state->fs_outputs != 1U)
		state->unsupported = 1;

	/* The depth and the oMask go with single-source writes. */
	if ((state->writes_depth != 0U || state->writes_sample_mask != 0U) && state->uses_second_color != 0U)
		state->unsupported = 1;
	if (state->unsupported != 0)
		return;

	/* A vertex thread: the handles, the push data, the attributes; the VUE at the top. */
	if (state->ir->stage == DRV_GPU_STAGE_VERTEX) {
		state->push_grf = COMPILE_VS_PUSH_GRF;
		state->input_grf = state->push_grf + state->push_regs;
		state->first_value_grf = state->input_grf + 4U * state->input_count;
		state->vue_grf = COMPILE_MAX_GRF - 4U * (2U + state->varying_count);
		state->last_value_grf = state->vue_grf - 1U;

		/* A VUE that leaves too few registers to the values is written directly; the top registers end the thread. */
		if (state->vue_grf < state->first_value_grf + COMPILE_VS_MIN_VALUES) {
			state->direct_vue = 1U;
			state->vue_grf = COMPILE_NO_GRF;
			if (state->target->urb_through_lsc != 0U)
				state->last_value_grf = COMPILE_MAX_GRF - COMPILE_DIRECT_VUE_REGS_LSC;
			else
				state->last_value_grf = COMPILE_MAX_GRF - COMPILE_DIRECT_VUE_REGS_SIMD8;
		}
		return;
	}

	/* A fragment thread: the target's payload places, then after the perspective barycentrics what the kernel reads, in the order of the conventions. */
	state->fs = xe_compile_fs_layout_of(state->target);
	next = state->fs->setup_grf;
	if (state->uses_linear != 0U) {
		state->fs_linear_grf = next;
		next += 2U;
	}
	if (state->uses_depth != 0U) {
		state->fs_depth_grf = next;
		next++;
	}
	if (state->uses_w != 0U) {
		state->fs_w_grf = next;
		next++;
	}
	if (state->uses_coverage_mask != 0U) {
		state->fs_coverage_grf = next;
		next++;
	}

	/* The push data, then the setup data of four components to an input, as many to a register as the target's setup data holds. */
	state->push_grf = next;
	state->input_grf = state->push_grf + state->push_regs;
	state->first_value_grf = state->input_grf +
		(4U * state->input_count + state->fs->setup_components - 1U) / state->fs->setup_components;

	/* The colours staged at the top, up to the highest location written (location 1 for a second colour). */
	outputs = xe_compile_fs_outputs(state);
	if (state->uses_second_color != 0U)
		outputs |= 1U << 1;
	for (highest = XE_SHADER_MAX_COLOR_OUTPUTS - 1U; (outputs & (1U << highest)) == 0U; highest--)
		;
	top = COMPILE_MAX_GRF + 1U - 4U * (highest + 1U);

	/* The stored depth and oMask below them, then the values. */
	if (state->writes_depth != 0U)
		top--;
	if (state->writes_sample_mask != 0U)
		top--;
	state->last_value_grf = top - 1U;
}

/* Adds `location` to an ascending list without duplicates; more than the list holds is refused. */
static void
xe_compile_note(
	struct xe_compile_state *state,
	uint32_t *list,
	uint32_t *count,
	uint32_t location)
{
	uint32_t index;
	uint32_t at;

	/* Finds where the location belongs in ascending order. */
	for (at = 0U; at < *count && list[at] < location; at++)
		;

	/* A location already listed is not listed twice. */
	if (at < *count && list[at] == location)
		return;

	/* A list that is full refuses the shader. */
	if (*count >= XE_SHADER_MAX_INPUTS) {
		state->unsupported = 1;
		return;
	}

	/* Shifts the larger locations up to open the place, and inserts the location. */
	for (index = *count; index > at; index--)
		list[index] = list[index - 1U];
	list[at] = location;
	(*count)++;
}

/* Finds the position of `location` in an ascending list: 0 and its rank, or ENOENT. */
static int
xe_compile_rank(
	const uint32_t *list,
	uint32_t count,
	uint32_t location,
	uint32_t *rank)
{
	uint32_t index;

	/* Looks the location up. */
	for (index = 0U; index < count; index++) {
		if (list[index] == location) {
			*rank = index;
			return 0;
		}
	}

	/* The location is not in the list. */
	return ENOENT;
}

/* Reports whether the IR input of a location is Flat. */
static int
xe_compile_input_flat(
	const struct xe_compile_state *state,
	uint32_t location)
{
	uint32_t index;

	/* The input of the location. */
	for (index = 0U; index < state->ir->input_count; index++) {
		if (state->ir->inputs[index].location == location && state->ir->inputs[index].flat != 0U)
			return 1;
	}

	/* Interpolated. */
	return 0;
}

/* Reports whether the IR input of a location is interpolated without perspective. */
static int
xe_compile_input_linear(
	const struct xe_compile_state *state,
	uint32_t location)
{
	uint32_t index;

	/* The input of the location. */
	for (index = 0U; index < state->ir->input_count; index++) {
		if (state->ir->inputs[index].location == location && state->ir->inputs[index].noperspective != 0U)
			return 1;
	}

	/* With perspective. */
	return 0;
}

/*
 * Reports the colour locations a fragment shader writes: the ones it
 * stores, or location 0 alone for a shader that stores none (its thread
 * still ends with a render-target write, of zeros).
 */
static uint32_t
xe_compile_fs_outputs(
	const struct xe_compile_state *state)
{
	/* A shader with no colour store writes zeros to location 0. */
	if (state->fs_outputs == 0U)
		return 1U;

	/* Succeeded: the locations the shader stores. */
	return state->fs_outputs;
}

/* Returns the fragment payload layout of a target. */
static const struct xe_compile_fs_layout *
xe_compile_fs_layout_of(
	const struct xe_eu_target *target)
{
	/* Xe2: the SIMD16 payload. */
	if (target == &xe_eu_target_xe2)
		return &xe_compile_fs_xe2;

	/* Gen12.5, the only other target: the SIMD8 payload. */
	return &xe_compile_fs_gen125;
}

/*
 * Names a register as one value of `type` to each channel of the dispatch,
 * read packed: <16;16,1> on a 16-channel target, <8;8,1> on an 8-channel one.
 * Used for the 16-bit words the pixel positions and the oMask are built in,
 * which a whole-register operand (32-bit channels) does not name.
 */
static struct xe_eu_reg
xe_compile_row(
	const struct xe_compile_state *state,
	uint32_t nr,
	uint32_t type)
{
	/* A 16-channel dispatch reads sixteen packed elements in a row. */
	if (state->target->simd == 16U)
		return drv_xe_eu_grf_region(nr, 0U, type, XE_EU_VSTRIDE_16, XE_EU_WIDTH_16, XE_EU_HSTRIDE_1);

	/* An 8-channel dispatch reads eight. */
	return drv_xe_eu_grf_region(nr, 0U, type, XE_EU_VSTRIDE_8, XE_EU_WIDTH_8, XE_EU_HSTRIDE_1);
}

/*
 * Names the low 16 bits of each channel of a register as words, one to a
 * channel: <32;16,2>:uw on a 16-channel target (the whole register), <16;8,2>:uw
 * on an 8-channel one.
 */
static struct xe_eu_reg
xe_compile_low_words(
	const struct xe_compile_state *state,
	uint32_t nr)
{
	/* A 16-channel dispatch takes every second word of the 64-byte register. */
	if (state->target->simd == 16U)
		return drv_xe_eu_grf_region(nr, 0U, XE_EU_TYPE_UW, XE_EU_VSTRIDE_32, XE_EU_WIDTH_16, XE_EU_HSTRIDE_2);

	/* An 8-channel dispatch takes every second word of the 32-byte register. */
	return drv_xe_eu_grf_region(nr, 0U, XE_EU_TYPE_UW, XE_EU_VSTRIDE_16, XE_EU_WIDTH_8, XE_EU_HSTRIDE_2);
}

/*
 * Readies a vertex or fragment shader's outputs before its first
 * instruction: the VUE header and the components no store always writes,
 * or the colours, the depth and the oMask; a fragment shader that discards
 * also loads its live pixels into f1.0.
 */
static void
xe_compile_graphics_prologue(
	struct xe_compile_state *state)
{
	uint8_t written[COMPILE_MAX_GRF + 1U];
	uint32_t outputs;
	uint32_t grf;

	/* A fragment shader's colours start as zeros. */
	if (state->ir->stage == DRV_GPU_STAGE_FRAGMENT) {
		outputs = xe_compile_fs_outputs(state);
		if (state->uses_second_color != 0U)
			outputs |= 1U << 1;
		for (grf = COMPILE_MAX_GRF + 1U - 4U * XE_SHADER_MAX_COLOR_OUTPUTS; grf <= COMPILE_MAX_GRF; grf++) {
			if ((outputs & (1U << ((COMPILE_MAX_GRF - grf) / 4U))) == 0U)
				continue;
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf(grf), drv_xe_eu_imm_f(0U));
		}

		/*
		 * A depth the shader does not store on every path is 0, and an oMask
		 * it does not store keeps every sample (the values are undefined
		 * then; these are the ones a run gives).
		 */
		grf = state->last_value_grf + 1U;
		if (state->writes_depth != 0U) {
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf(grf), drv_xe_eu_imm_f(0U));
			grf++;
		}
		if (state->writes_sample_mask != 0U)
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(grf), drv_xe_eu_imm_ud(0xFFFFFFFFU));

		/* One that discards starts with every dispatched pixel live in f1.0. */
		if (state->uses_kill != 0U)
			drv_xe_eu_flag_load(&state->code, XE_EU_FLAG_F1_0, state->fs->dispatch_grf, state->fs->dispatch_byte);
		return;
	}

	/* A VUE written directly starts as zeros in the URB. */
	if (state->direct_vue != 0U) {
		xe_compile_direct_vue_prologue(state);
		return;
	}

	/* The VUE header: the shading rate, then the layer, the viewport and the point size as zeros. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(state->vue_grf), drv_xe_eu_imm_ud(COMPILE_VUE_SHADING_RATE));
	for (grf = state->vue_grf + 1U; grf < state->vue_grf + 4U; grf++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(grf), drv_xe_eu_imm_ud(0U));

	/* The position and the varyings start as zeros, but for the registers a store always writes. */
	xe_compile_vue_written(state, written);
	for (grf = state->vue_grf + 4U; grf < COMPILE_MAX_GRF; grf++) {
		if (written[grf] != 0U)
			continue;
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(grf), drv_xe_eu_imm_f(0U));
	}
}

/*
 * Marks in `written` (one entry per register) the VUE staging registers
 * that a store writes whatever the run: a STORE_OUTPUT of the position or of
 * a varying outside every loop and skippable region.  Every other register
 * of the staged VUE keeps its zero.
 */
static void
xe_compile_vue_written(
	const struct xe_compile_state *state,
	uint8_t written[COMPILE_MAX_GRF + 1U])
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t depth;
	uint32_t rank;
	uint32_t grf;

	/* Nothing is known written to start with. */
	kern_memset(written, 0, COMPILE_MAX_GRF + 1U);

	/* The stores at the top level, in order. */
	depth = 0U;
	for (index = 0U; index < state->ir->instruction_count; index++) {
		inst = &state->ir->instructions[index];
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN || inst->op == DRV_GPU_IR_SKIP_BEGIN)
			depth++;
		if ((inst->op == DRV_GPU_IR_LOOP_END || inst->op == DRV_GPU_IR_SKIP_END) && depth != 0U)
			depth--;
		if (inst->op != DRV_GPU_IR_STORE_OUTPUT || depth != 0U || inst->component > 3U)
			continue;

		/* The position follows the header; a varying follows the position, in ascending location order. */
		if (inst->location == DRV_GPU_IR_LOCATION_POSITION) {
			grf = state->vue_grf + 4U;
		} else if (xe_compile_rank(state->varyings, state->varying_count, inst->location, &rank) == 0) {
			grf = state->vue_grf + 8U + 4U * rank;
		} else {
			continue;
		}

		/* The component's staging register. */
		grf += inst->component;
		if (grf < COMPILE_MAX_GRF)
			written[grf] = 1U;
	}
}

/*
 * Lowers an input load: an attribute register of a vertex, the facing,
 * the pixel position or the coverage mask of a pixel, or an interpolation
 * over the input's plane.
 */
static void
xe_compile_load_input(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg facing;
	struct xe_eu_reg origin;
	uint32_t component;
	uint32_t plane;
	uint32_t byte;
	uint32_t bary;
	uint32_t rank;
	uint32_t dst;

	/* A component beyond w is not lowered. */
	if (inst->component > 3U) {
		state->unsupported = 1;
		return;
	}

	/*
	 * gl_FrontFacing: the facing bit (bit 11 of a word of r0 on Xe2, bit 15
	 * of a word of r1 on Gen12.5) is set for a back face; the Boolean is all
	 * ones where it is clear.
	 */
	if (state->ir->stage == DRV_GPU_STAGE_FRAGMENT && inst->location == DRV_GPU_SHADER_LOCATION_FRONT_FACING) {
		dst = xe_compile_define(state, inst->dst);
		facing = drv_xe_eu_grf_scalar(state->fs->facing_grf, state->fs->facing_byte);
		facing.type = XE_EU_TYPE_D;
		drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(dst), facing, drv_xe_eu_imm_d(state->fs->back_facing));
		drv_xe_eu_cmp(&state->code, XE_EU_COND_EQ, XE_EU_FLAG_F0_0, 0, drv_xe_eu_grf_d(dst), drv_xe_eu_grf_d(dst), drv_xe_eu_imm_d(0U));
		return;
	}

	/* gl_FragCoord comes from the pixel positions, the source depth and the source w. */
	if (state->ir->stage == DRV_GPU_STAGE_FRAGMENT && inst->location == DRV_GPU_SHADER_LOCATION_FRAG_COORD) {
		xe_compile_frag_coord(state, inst);
		return;
	}

	/* gl_SampleMaskIn: the samples of each pixel the primitive covers. */
	if (state->ir->stage == DRV_GPU_STAGE_FRAGMENT && inst->location == DRV_GPU_SHADER_LOCATION_SAMPLE_MASK) {
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(state->fs_coverage_grf));
		return;
	}

	/* Finds the input's place in the payload order. */
	if (xe_compile_rank(state->inputs, state->input_count, inst->location, &rank) != 0) {
		state->error = 1;
		return;
	}
	dst = xe_compile_define(state, inst->dst);

	/*
	 * gl_VertexIndex and gl_InstanceIndex: the fetcher's zero-based vertex
	 * or instance number (component x of the element) plus the draw's
	 * first vertex (its vertex offset for an indexed draw) or first
	 * instance, which the fetcher writes into component y.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compiler.c
	 * (vertex_id_zero_based) and src/intel/vulkan/genX_cmd_draw.c (the
	 * base vertex and the base instance as extended parameters 0 and 1).
	 */
	if (state->ir->stage == DRV_GPU_STAGE_VERTEX && inst->component == 0U &&
	    (inst->location == DRV_GPU_SHADER_LOCATION_VERTEX_INDEX || inst->location == DRV_GPU_SHADER_LOCATION_INSTANCE_INDEX)) {
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(dst),
			       drv_xe_eu_grf_d(state->input_grf + 4U * rank),
			       drv_xe_eu_grf_d(state->input_grf + 4U * rank + 1U));
		return;
	}

	/* An attribute component of a vertex is a payload register of its own, moved bit for bit. */
	if (state->ir->stage == DRV_GPU_STAGE_VERTEX) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(state->input_grf + 4U * rank + inst->component));
		return;
	}

	/* Locates the component's plane: the (4 rank + component)-th of the setup data, as many to a register as the target's hold. */
	component = 4U * rank + inst->component;
	plane = state->input_grf + component / state->fs->setup_components;
	byte = state->fs->setup_bytes * (component % state->fs->setup_components);

	/* A Flat input is the provoking vertex's value, moved bit for bit (an integer stays one). */
	if (xe_compile_input_flat(state, inst->location)) {
		origin = drv_xe_eu_grf_scalar(plane, byte + state->fs->plane_a0_byte);
		origin.type = XE_EU_TYPE_UD;
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), origin);
		return;
	}

	/* An input without perspective is interpolated with the linear barycentrics. */
	bary = state->fs->bary_grf;
	if (xe_compile_input_linear(state, inst->location))
		bary = state->fs_linear_grf;

	/*
	 * a0 + (a1 - a0) b1 + (a2 - a0) b2, two multiply-adds: Xe2 has no PLN, and
	 * Gen12.5's is not used, so both targets take the same form.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_generator.cpp
	 * (generate_linterp, Gfx11+).
	 */
	drv_xe_eu_mad(&state->code, drv_xe_eu_grf(dst),
		      drv_xe_eu_grf_scalar(plane, byte + state->fs->plane_a0_byte),
		      drv_xe_eu_grf(bary),
		      drv_xe_eu_grf_scalar(plane, byte + state->fs->plane_d1_byte));
	drv_xe_eu_mad(&state->code, drv_xe_eu_grf(dst),
		      drv_xe_eu_grf(dst),
		      drv_xe_eu_grf(bary + 1U),
		      drv_xe_eu_grf_scalar(plane, byte + state->fs->plane_d2_byte));
}

/*
 * Lowers a component of gl_FragCoord: x and y are the pixel's integer
 * position plus 0.5 -- the x or the y of each subspan (a word of the
 * payload's subspan register) replicated to its four pixels and the offsets
 * of the pixels in the subspan added as words, widened and made a float -- z
 * is the source depth, w the reciprocal of the source w.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_fs.cpp
 * (brw_emit_interpolation_setup, the pixel position before Gfx20 and from
 * Gfx20 on),
 * src/intel/vulkan/anv_pipeline.c (nir_lower_wpos_center).
 */
static void
xe_compile_frag_coord(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg subspans;
	uint32_t offsets;
	uint32_t words;
	uint32_t byte;
	uint32_t dst;

	/* Gives the component its register. */
	dst = xe_compile_define(state, inst->dst);

	/* z: the interpolated depth, moved. */
	if (inst->component == 2U) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_grf(state->fs_depth_grf));
		return;
	}

	/* w: the reciprocal of the interpolated w. */
	if (inst->component == 3U) {
		drv_xe_eu_math(&state->code, XE_EU_MATH_INV, drv_xe_eu_grf(dst), drv_xe_eu_grf(state->fs_w_grf), drv_xe_eu_null());
		return;
	}

	/* x or y: the subspan's word four times (<2;4,0> from its first), plus the pixel's offset in it. */
	byte = state->fs->subspan_x_byte;
	offsets = COMPILE_FS_PIXEL_X;
	if (inst->component == 1U) {
		byte = state->fs->subspan_y_byte;
		offsets = COMPILE_FS_PIXEL_Y;
	}
	/* A vector immediate is added into packed words only: the words of the channels go to a temporary first. */
	words = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;
	subspans = drv_xe_eu_grf_region(state->fs->subspan_grf, byte, XE_EU_TYPE_UW, XE_EU_VSTRIDE_2, XE_EU_WIDTH_4, XE_EU_HSTRIDE_0);
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, xe_compile_row(state, words, XE_EU_TYPE_UW), subspans, drv_xe_eu_imm_v(offsets));

	/*
	 * The words widened to dwords, then made floats in place (a float
	 * keeps its channel's bytes where its source has them), and the centre
	 * of the pixel.
	 */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), xe_compile_row(state, words, XE_EU_TYPE_UW));
	xe_compile_free(state, words, 1U);
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_grf_ud(dst));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf(dst), drv_xe_eu_grf(dst), drv_xe_eu_imm_f(COMPILE_FLOAT_HALF));
}

/*
 * Lowers an output store: the value is moved bit for bit into its staging
 * register -- a VUE component of a vertex shader, a colour component, the
 * depth or the oMask of a fragment shader -- which the thread's end writes.
 */
static void
xe_compile_store_output(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t source_grf;
	uint32_t address;
	uint32_t component;
	uint32_t rank;
	uint32_t slot;
	uint32_t grf;

	/* A component beyond w is not lowered. */
	if (inst->component > 3U) {
		state->unsupported = 1;
		return;
	}

	/* A VUE written directly takes the component to its slot in the URB now. */
	if (state->direct_vue != 0U) {
		if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
			slot = 0U;
		} else if (inst->location == DRV_GPU_IR_LOCATION_POSITION) {
			slot = 1U;
		} else if (xe_compile_rank(state->varyings, state->varying_count, inst->location, &rank) == 0) {
			slot = 2U + rank;
		} else {
			state->error = 1;
			return;
		}
		if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE && inst->component != 0U) {
			state->unsupported = 1;
			return;
		}
		source_grf = xe_compile_grf(state, inst->src[0]);
		if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE)
			component = COMPILE_VUE_POINT_SIZE;
		else
			component = inst->component;

		/* The SIMD8 write takes the handles and the channel masks in two registers, then a register to each component up to the one stored. */
		if (state->target->urb_through_lsc == 0U) {
			address = xe_compile_temporaries(state, 3U + component);
			if (state->out_of_registers != 0)
				return;
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(address + 2U + component), drv_xe_eu_grf_ud(source_grf));
			xe_compile_urb_write(state, slot, 1U, 1U << component, address + 2U, address, 0);
			xe_compile_free(state, address, 3U + component);
			return;
		}

		/* The LSC store takes the addresses in a register and the component's register as it is. */
		address = xe_compile_temporaries(state, 1U);
		if (state->out_of_registers != 0)
			return;
		xe_compile_urb_write(state, slot, 1U, 1U << component, source_grf, address, 0);
		xe_compile_free(state, address, 1U);
		return;
	}

	/* Finds the staging register of the output. */
	if (state->ir->stage == DRV_GPU_STAGE_VERTEX) {
		if (inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) {
			/* The point size is the header's last dword. */
			grf = state->vue_grf + COMPILE_VUE_POINT_SIZE;
		} else if (inst->location == DRV_GPU_IR_LOCATION_POSITION) {
			/* The position follows the VUE header. */
			grf = state->vue_grf + 4U + inst->component;
		} else if (xe_compile_rank(state->varyings, state->varying_count, inst->location, &rank) == 0) {
			/* A varying follows the position, in ascending location order. */
			grf = state->vue_grf + 8U + 4U * rank + inst->component;
		} else {
			state->error = 1;
			return;
		}
	} else if (inst->location == DRV_GPU_IR_LOCATION_FRAG_DEPTH) {
		/* gl_FragDepth waits right below the colours. */
		grf = state->last_value_grf + 1U;
	} else if (inst->location == DRV_GPU_IR_LOCATION_SAMPLE_MASK) {
		/* gl_SampleMask waits below the colours, after the depth when that is stored too. */
		grf = state->last_value_grf + 1U + state->writes_depth;
	} else if (inst->location == DRV_GPU_IR_LOCATION_SECOND_COLOR) {
		/* The second colour of a dual-source write takes location 1's registers. */
		grf = COMPILE_MAX_GRF - 7U + inst->component;
	} else if (inst->location < XE_SHADER_MAX_COLOR_OUTPUTS) {
		/* Colour location n goes to r(124 - 4 n) .. r(127 - 4 n). */
		grf = COMPILE_MAX_GRF - 3U - 4U * inst->location + inst->component;
	} else {
		state->unsupported = 1;
		return;
	}

	/* The depth and the oMask have one component. */
	if ((inst->location == DRV_GPU_IR_LOCATION_FRAG_DEPTH || inst->location == DRV_GPU_IR_LOCATION_SAMPLE_MASK ||
	     inst->location == DRV_GPU_IR_LOCATION_POINT_SIZE) && inst->component != 0U) {
		state->unsupported = 1;
		return;
	}

	/* Moves the value into its staging register. */
	source_grf = xe_compile_grf(state, inst->src[0]);
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(grf), drv_xe_eu_grf_ud(source_grf));
}

/*
 * Lowers a discard: of the live pixels in f1.0, those where the condition
 * is true are no longer live (the comparison keeps the ones where it is
 * zero, predicated on f1.0 itself).
 */
static void
xe_compile_kill(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg null;
	uint32_t condition_grf;

	/* Reads the condition. */
	condition_grf = xe_compile_grf(state, inst->src[0]);

	/* Keeps, of the live pixels, those where the condition is false. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	drv_xe_eu_cmp(&state->code, XE_EU_COND_EQ, XE_EU_FLAG_F1_0, 1, null, drv_xe_eu_grf_d(condition_grf), drv_xe_eu_imm_d(0U));
}

/*
 * Finds the sampled image an instruction names by its set, binding and
 * array element: its place n among the shader's sampled images, which is
 * its sampler.  Returns nonzero when found and the descriptor can name it.
 */
static int
xe_compile_sampler_index(
	const struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst,
	uint32_t *sampler)
{
	const struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t index;

	/* Counts the sampled images before the one named. */
	*sampler = 0U;
	for (index = 0U; index < state->ir->uniform_count; index++) {
		uniform = &state->ir->uniforms[index];
		if (uniform->kind != DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE)
			continue;
		if (uniform->set == inst->location && uniform->binding == inst->immediate && uniform->element == inst->element)
			break;
		(*sampler)++;
	}

	/* An unknown image, or one past what the descriptor can name, is not found. */
	if (index == state->ir->uniform_count || *sampler > COMPILE_MAX_SAMPLER)
		return 0;

	/* Succeeded: the image is the sampler-th. */
	return 1;
}

/*
 * Lowers texture(), with a bias or a level of detail or neither: a header
 * when there is a texel offset, then the bias or the level, then u and v,
 * each copied into consecutive temporaries.
 */
static void
xe_compile_sample(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t u_grf;
	uint32_t v_grf;
	uint32_t level_grf;
	uint32_t sampler;
	uint32_t message;
	uint32_t payload;
	uint32_t length;
	uint32_t header;
	uint32_t next;
	uint32_t dst;

	/* Finds the sampled image the instruction names. */
	if (xe_compile_sampler_index(state, inst, &sampler) == 0) {
		state->unsupported = 1;
		return;
	}

	/* Reads the coordinate and the bias or the level of detail. */
	u_grf = xe_compile_grf(state, inst->src[0]);
	v_grf = xe_compile_grf(state, inst->src[1]);
	level_grf = COMPILE_NO_GRF;
	message = COMPILE_SAMPLE;
	if (inst->op == DRV_GPU_IR_SAMPLE_BIAS)
		message = COMPILE_SAMPLE_BIAS;
	if (inst->op == DRV_GPU_IR_SAMPLE_LOD)
		message = COMPILE_SAMPLE_LOD;
	if (message != COMPILE_SAMPLE)
		level_grf = xe_compile_grf(state, inst->src[2]);

	/* An implicit level of detail needs the pixels' derivatives. */
	if (message != COMPILE_SAMPLE_LOD && state->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		state->unsupported = 1;
		return;
	}

	/* Gives the four reply values four consecutive registers. */
	dst = xe_compile_reply(state, inst);
	if (state->out_of_registers != 0 || state->error != 0)
		return;

	/* The message: a header for an offset, the bias or the level, u and v. */
	header = 0U;
	if (inst->component != 0U)
		header = 1U;
	length = header + 2U;
	if (level_grf != COMPILE_NO_GRF)
		length++;
	payload = xe_compile_temporaries(state, length);
	if (state->out_of_registers != 0)
		return;

	/* Writes the header with the offsets, then the parameters after it. */
	next = payload;
	if (header != 0U) {
		xe_compile_sampler_header(state, payload, inst->component);
		next++;
	}
	if (level_grf != COMPILE_NO_GRF) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(level_grf));
		next++;
	}
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(u_grf));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next + 1U), drv_xe_eu_grf_ud(v_grf));

	/* Sends the message, and frees its registers. */
	xe_compile_sampler_send(state, dst, payload, length, header, message, sampler, 0);
	xe_compile_free(state, payload, length);
}

/*
 * Lowers a texture message (DRV_GPU_IR_TEXTURE): a header when there is a
 * texel offset or the message is a gather, whose channel the header names,
 * or the message is the sample count query (sampleinfo, a header and
 * nothing else), then the parameters in the order the IR gives them, each copied bit for
 * bit into consecutive temporaries.  Where the target packs a cube array's
 * layer with its level of detail or bias (sampler_level_layer_packed), the
 * layer is no parameter of its own: the one after the coordinate is folded
 * into the level's (xe_compile_level_layer()).  Xe2's sample_d takes the derivatives
 * of a 1D or 2D coordinate only; one of a 3D or cube image is refused.  A
 * fetch from a multisampled image is the multisample fetch
 * (xe_compile_multisample_fetch()).
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp (lower_sampler_logical_send,
 * the sample_d layout from Gfx12.5 on), brw_fs_nir.cpp
 * (fs_nir_emit_texture, the gather's channel), intel_nir_lower_texture.c
 * (pack_lod_and_array_index), brw_nir.c (combined_lod_and_array_index).
 */
static void
xe_compile_texture(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t sampler;
	uint32_t message;
	uint32_t param_count;
	uint32_t sent;
	uint32_t header_bits;
	uint32_t kind;
	uint32_t payload;
	uint32_t length;
	uint32_t header;
	uint32_t source_grf;
	uint32_t next;
	uint32_t dst;
	uint32_t index;
	uint32_t level_index;
	uint32_t packed;
	uint32_t layer_grf;
	int gather;

	/* Finds the sampled image the instruction names. */
	if (xe_compile_sampler_index(state, inst, &sampler) == 0) {
		state->unsupported = 1;
		return;
	}

	/* Refuses a message longer than the IR allows. */
	param_count = inst->src[1];
	if (param_count == 0U || param_count > DRV_GPU_IR_TEXTURE_MAX_PARAMS) {
		state->error = 1;
		return;
	}

	/* A fetch from a multisampled image reads one sample through a message of its own. */
	message = inst->component & DRV_GPU_IR_TEXTURE_MESSAGE_MASK;
	if (message == DRV_GPU_IR_TEXTURE_LD && (inst->image_shape & DRV_GPU_IR_IMAGE_MULTISAMPLED) != 0U) {
		xe_compile_multisample_fetch(state, inst, sampler);
		return;
	}

	/* Refuses the derivatives of a 3D or cube coordinate. */
	kind = inst->image_shape & DRV_GPU_IR_IMAGE_KIND_MASK;
	if ((message == DRV_GPU_IR_TEXTURE_SAMPLE_DERIVS || message == DRV_GPU_IR_TEXTURE_SAMPLE_DERIV_COMPARE) &&
	    (kind == DRV_GPU_IR_IMAGE_3D || kind == DRV_GPU_IR_IMAGE_CUBE)) {
		state->unsupported = 1;
		return;
	}

	/* An implicit level of detail needs the pixels' derivatives. */
	if (state->ir->stage != DRV_GPU_STAGE_FRAGMENT &&
	    (message == DRV_GPU_IR_TEXTURE_SAMPLE || message == DRV_GPU_IR_TEXTURE_SAMPLE_BIAS ||
	     message == DRV_GPU_IR_TEXTURE_SAMPLE_COMPARE || message == DRV_GPU_IR_TEXTURE_SAMPLE_BIAS_COMPARE ||
	     message == DRV_GPU_IR_TEXTURE_LOD)) {
		state->unsupported = 1;
		return;
	}

	/* Notes a gather, whose channel the header selects. */
	gather = 0;
	if (message == DRV_GPU_IR_TEXTURE_GATHER4 || message == DRV_GPU_IR_TEXTURE_GATHER4_COMPARE)
		gather = 1;

	/* Gives the four reply values four consecutive registers. */
	dst = xe_compile_reply(state, inst);
	if (state->out_of_registers != 0 || state->error != 0)
		return;

	/*
	 * The message: a header for an offset or for a gather (its dword 2 holds
	 * both), then the parameters.  The sample count query has a header and
	 * no parameter: its one parameter in the IR is zero and is not sent.
	 */
	header_bits = inst->component >> 8;
	if (gather != 0)
		header_bits |= DRV_GPU_IR_TEXTURE_CHANNEL(inst->component) << COMPILE_GATHER_CHANNEL_SHIFT;
	header = 0U;
	if (header_bits != 0U || gather != 0)
		header = 1U;
	sent = param_count;
	if (message == DRV_GPU_IR_TEXTURE_SAMPLES) {
		header = 1U;
		header_bits = 0U;
		sent = 0U;
	}

	/*
	 * A cube array's level or bias and layer share one parameter where the
	 * target packs them: the parameters are [reference] level u v r layer,
	 * and the layer, the fifth after the level, is folded into the level.
	 */
	packed = 0U;
	level_index = 0U;
	if (state->target->sampler_level_layer_packed != 0U && kind == DRV_GPU_IR_IMAGE_CUBE &&
	    (inst->image_shape & DRV_GPU_IR_IMAGE_ARRAYED) != 0U &&
	    (message == DRV_GPU_IR_TEXTURE_SAMPLE_BIAS || message == DRV_GPU_IR_TEXTURE_SAMPLE_LOD ||
	     message == DRV_GPU_IR_TEXTURE_SAMPLE_BIAS_COMPARE || message == DRV_GPU_IR_TEXTURE_SAMPLE_LOD_COMPARE)) {
		if (message == DRV_GPU_IR_TEXTURE_SAMPLE_BIAS_COMPARE || message == DRV_GPU_IR_TEXTURE_SAMPLE_LOD_COMPARE)
			level_index = 1U;
		if (param_count != level_index + 5U) {
			state->unsupported = 1;
			return;
		}
		packed = 1U;
	}

	/* One more register than the message holds, for the packing's scratch. */
	length = header + sent - packed;
	payload = xe_compile_temporaries(state, header + sent);
	if (state->out_of_registers != 0)
		return;

	/* Writes the header, then copies each parameter's bits after it. */
	next = payload;
	if (header != 0U) {
		xe_compile_sampler_header(state, payload, header_bits);
		next++;
	}
	for (index = 0U; index < sent; index++) {
		if (packed != 0U && index == level_index + 4U)
			continue;
		source_grf = xe_compile_grf(state, xe_compile_source(inst, index));
		if (packed != 0U && index == level_index) {
			layer_grf = xe_compile_grf(state, xe_compile_source(inst, level_index + 4U));
			xe_compile_level_layer(state, next, source_grf, layer_grf, payload + length);
		} else {
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(source_grf));
		}
		next++;
	}

	/* Sends the message, and frees its registers. */
	xe_compile_sampler_send(state, dst, payload, length, header, message, sampler, 0);
	xe_compile_free(state, payload, header + sent);
}

/*
 * Packs a cube array's level of detail or bias and its layer into the one
 * parameter register `dst`: the level's bits with the low nine cleared, or
 * the layer, rounded to even and clamped to 0..511, through `scratch`.  The
 * layer is a float, a negative one saturates to 0 in the conversion.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/intel_nir_lower_texture.c (pack_lod_and_array_index).
 */
static void
xe_compile_level_layer(
	struct xe_compile_state *state,
	uint32_t dst,
	uint32_t level_grf,
	uint32_t layer_grf,
	uint32_t scratch)
{
	drv_xe_eu_alu1(&state->code, XE_EU_RNDE, drv_xe_eu_grf(scratch), drv_xe_eu_grf(layer_grf));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(scratch), drv_xe_eu_grf(scratch));
	drv_xe_eu_minmax(&state->code, XE_EU_COND_LT, drv_xe_eu_grf_ud(scratch), drv_xe_eu_grf_ud(scratch), drv_xe_eu_imm_ud(COMPILE_LAYER_MAX));
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(level_grf), drv_xe_eu_imm_ud(COMPILE_LEVEL_LAYER_MASK));
	drv_xe_eu_alu2(&state->code, XE_EU_OR, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(scratch));
}

/*
 * Lowers a fetch from a multisampled image (DRV_GPU_IR_TEXTURE_LD of a
 * DRV_GPU_IR_IMAGE_MULTISAMPLED shape) to ld2dms_w: the IR's parameters
 * are u, v, the level (a multisampled image has one), for an array the
 * layer, and last the sample.  The message takes the sample, the four
 * control words (zero), u, v and the layer, each the low halves of its
 * value's channels packed into a register of its own, and replies with
 * the sample's four 32-bit values as any fetch does.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp (lower_sampler_logical_send
 * of SHADER_OPCODE_TXF_CMS_W_GFX12_LOGICAL with no control surface).
 */
static void
xe_compile_multisample_fetch(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst,
	uint32_t sampler)
{
	uint32_t sources[3];
	uint32_t source_count;
	uint32_t sample_grf;
	uint32_t payload;
	uint32_t length;
	uint32_t next;
	uint32_t dst;
	uint32_t index;

	/* Refuses parameters that are not u, v, the level, perhaps the layer, and the sample. */
	if (inst->src[1] != 4U && inst->src[1] != 5U) {
		state->error = 1;
		return;
	}

	/* The sample is the last parameter; u, v and an array's layer the coordinate. */
	sample_grf = xe_compile_grf(state, xe_compile_source(inst, inst->src[1] - 1U));
	sources[0] = xe_compile_grf(state, xe_compile_source(inst, 0U));
	sources[1] = xe_compile_grf(state, xe_compile_source(inst, 1U));
	source_count = 2U;
	if (inst->src[1] == 5U) {
		sources[2] = xe_compile_grf(state, xe_compile_source(inst, 3U));
		source_count = 3U;
	}

	/* Gives the four reply values four consecutive registers. */
	dst = xe_compile_reply(state, inst);
	if (state->out_of_registers != 0 || state->error != 0)
		return;

	/* The message: the sample, the control words, the coordinate, a register to each. */
	length = 1U + COMPILE_MULTISAMPLE_CONTROL + source_count;
	payload = xe_compile_temporaries(state, length);
	if (state->out_of_registers != 0)
		return;

	/* Packs the sample's low halves into the first register (each channel's sample fits 16 bits). */
	drv_xe_eu_mov(&state->code, xe_compile_row(state, payload, XE_EU_TYPE_UW), drv_xe_eu_grf_uw_half(sample_grf, 0));

	/* Zeroes the control words: no surface here is compressed. */
	for (index = 0U; index < COMPILE_MULTISAMPLE_CONTROL; index++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(payload + 1U + index), drv_xe_eu_imm_ud(0U));

	/* Packs u, v and the layer the same way after them. */
	next = payload + 1U + COMPILE_MULTISAMPLE_CONTROL;
	for (index = 0U; index < source_count; index++) {
		drv_xe_eu_mov(&state->code, xe_compile_row(state, next + index, XE_EU_TYPE_UW), drv_xe_eu_grf_uw_half(sources[index], 0));
	}

	/* Sends the 16-bit message, and frees its registers. */
	xe_compile_sampler_send(state, dst, payload, length, 0U, COMPILE_SAMPLER_LD2DMS_W, sampler, 1);
	xe_compile_free(state, payload, length);
}

/*
 * Gives a sampler message's four reply values, from inst->dst on, four
 * consecutive free registers and returns the first.  SSA: each value is
 * defined once.
 */
static uint32_t
xe_compile_reply(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t index;
	uint32_t dst;

	/* The four values must exist in the IR and have no register yet. */
	for (index = 0U; index < COMPILE_SAMPLER_REPLY_REGS; index++) {
		if (inst->dst + index >= state->ir->value_count || state->value_grf[inst->dst + index] != COMPILE_NO_GRF) {
			state->error = 1;
			return state->first_value_grf;
		}
	}

	/* Takes four consecutive registers; none free ends the attempt. */
	dst = xe_compile_temporaries(state, COMPILE_SAMPLER_REPLY_REGS);
	if (state->out_of_registers != 0)
		return dst;

	/* Succeeded: the values live in them from here on. */
	for (index = 0U; index < COMPILE_SAMPLER_REPLY_REGS; index++)
		state->value_grf[inst->dst + index] = dst + index;
	return dst;
}

/*
 * Sends a SIMD16 sampler message of `length` registers from `payload`
 * (`header` nonzero when the first is a header) to the n-th sampled image,
 * binding table entry 1 + n and sampler n, with a four-register reply of
 * 32-bit values into `dst`.  With `half` the parameters are 16-bit
 * (SIMD16H), each in the low half of its register.
 */
static void
xe_compile_sampler_send(
	struct xe_compile_state *state,
	uint32_t dst,
	uint32_t payload,
	uint32_t length,
	uint32_t header,
	uint32_t message,
	uint32_t sampler,
	int half)
{
	uint32_t descriptor;

	/* A message longer than the descriptor can say is refused. */
	if (length > XE_EU_DESC_MLEN_MAX) {
		state->unsupported = 1;
		return;
	}

	/* The descriptor: the lengths, the header, the SIMD mode, the message type, the sampler and the entry. */
	descriptor = (length << XE_EU_DESC_MLEN_SHIFT) |
		     (COMPILE_SAMPLER_REPLY_REGS << XE_EU_DESC_RLEN_SHIFT) |
		     COMPILE_SAMPLER_SIMD_MODE_FULL |
		     ((message & COMPILE_SAMPLER_TYPE_LOW) << COMPILE_SAMPLER_TYPE_SHIFT) |
		     ((message >> 5) << COMPILE_SAMPLER_TYPE_HIGH_SHIFT) |
		     (sampler << COMPILE_SAMPLER_INDEX_SHIFT) |
		     (1U + sampler);
	if (header != 0U)
		descriptor |= COMPILE_DESC_HEADER;
	if (half != 0)
		descriptor |= COMPILE_SAMPLER_HALF;

	/* Emits the message. */
	drv_xe_eu_send(&state->code,
		       drv_xe_eu_grf(dst),
		       drv_xe_eu_grf(payload),
		       drv_xe_eu_null(),
		       COMPILE_SFID_SAMPLER,
		       descriptor,
		       0U,
		       0,
		       0);
}

/*
 * Writes the header of a sampler message into register `header_grf`:
 * zeros, `bits` (the texel offsets, a gather's channel) in dword 2, and
 * r0.3's sampler state pointer without its low five bits in dword 3.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp (lower_sampler_logical_send).
 */
static void
xe_compile_sampler_header(
	struct xe_compile_state *state,
	uint32_t header_grf,
	uint32_t bits)
{
	struct xe_eu_reg dword;
	struct xe_eu_reg thread;

	/* Zeros for every channel, then the offsets and the channel. */
	drv_xe_eu_mov_all(&state->code, drv_xe_eu_grf_ud(header_grf), drv_xe_eu_imm_ud(0U));
	dword = drv_xe_eu_grf_ud(header_grf);
	dword.subnr = COMPILE_SAMPLER_OFFSET_BYTE;
	drv_xe_eu_mov_scalar(&state->code, dword, drv_xe_eu_imm_ud(bits));

	/* The sampler state pointer without its low bits. */
	dword.subnr = COMPILE_SAMPLER_STATE_BYTE;
	thread = drv_xe_eu_grf_scalar(0U, COMPILE_SAMPLER_STATE_BYTE);
	thread.type = XE_EU_TYPE_UD;
	drv_xe_eu_alu2_scalar(&state->code, XE_EU_AND, dword, thread, drv_xe_eu_imm_ud(COMPILE_SAMPLER_STATE_MASK));
}

/*
 * Lowers a derivative: the difference of two pixels of each 2x2 quad,
 * right minus left (x) or bottom minus top (y), of the quad's top left pixel
 * for all four (coarse) or of each row or column (fine).  The two pixels are
 * first gathered by integer moves outside the mask (on Xe2 a float move keeps
 * a channel's bytes where its source has them), then subtracted, on both
 * targets.  A register holds the quads of its channels, four dwords (sixteen
 * bytes) to a quad: four of them on Xe2, two on Gen12.5.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_lower.cpp
 * (brw_lower_derivatives), brw_generator.cpp (generate_quad_swizzle).
 */
static void
xe_compile_derivative(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg target;
	uint32_t source_grf;
	uint32_t subtrahend;
	uint32_t second;
	uint32_t vstride;
	uint32_t width;
	uint32_t quad;
	uint32_t dst;

	/* Only pixels come in quads. */
	if (state->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		state->unsupported = 1;
		return;
	}

	/* Reads the source, and takes the result's register and one for the pixels subtracted. */
	source_grf = xe_compile_grf(state, inst->src[0]);
	dst = xe_compile_define(state, inst->dst);
	subtrahend = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/*
	 * The fine y derivative: each quad's top row twice (<0;2,1>), and its
	 * bottom row twice, one quad at a time -- no one region of the
	 * dispatch's channels repeats a row of every quad.
	 */
	if (inst->op == DRV_GPU_IR_DDY_FINE) {
		for (quad = 0U; quad < state->target->simd / 4U; quad++) {
			target = drv_xe_eu_grf_ud(subtrahend);
			target.subnr = 16U * quad;
			drv_xe_eu_mov_four(&state->code, target,
					   drv_xe_eu_grf_region(source_grf, 16U * quad, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_2, XE_EU_HSTRIDE_1));
			target = drv_xe_eu_grf_ud(dst);
			target.subnr = 16U * quad;
			drv_xe_eu_mov_four(&state->code, target,
					   drv_xe_eu_grf_region(source_grf, 16U * quad + 8U, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_2, XE_EU_HSTRIDE_1));
		}
	} else {
		/*
		 * The other three: the quad's top left pixel and its right neighbour
		 * <4;4,0> (coarse x), each row's left and right pixel <2;2,0> (fine
		 * x), the top left pixel and the one below it <4;4,0> (coarse y).
		 */
		vstride = XE_EU_VSTRIDE_4;
		width = XE_EU_WIDTH_4;
		second = 4U;
		if (inst->op == DRV_GPU_IR_DDX_FINE) {
			vstride = XE_EU_VSTRIDE_2;
			width = XE_EU_WIDTH_2;
		}
		if (inst->op == DRV_GPU_IR_DDY)
			second = 8U;
		drv_xe_eu_mov_all(&state->code, drv_xe_eu_grf_ud(subtrahend),
				  drv_xe_eu_grf_region(source_grf, 0U, XE_EU_TYPE_UD, vstride, width, XE_EU_HSTRIDE_0));
		drv_xe_eu_mov_all(&state->code, drv_xe_eu_grf_ud(dst),
				  drv_xe_eu_grf_region(source_grf, second, XE_EU_TYPE_UD, vstride, width, XE_EU_HSTRIDE_0));
	}

	/* The difference, and the temporary is free again. */
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf(dst), drv_xe_eu_grf(dst), drv_xe_eu_negate(drv_xe_eu_grf(subtrahend)));
	xe_compile_free(state, subtrahend, 1U);
}

/*
 * Writes to the URB at slot `slot` of each vertex: `count` whole slots
 * (mask 0), or of one slot the components of `mask`, from register `data`
 * on; `end_of_thread` ends the thread.
 *
 * On a target that writes the URB through the LSC, the data of a mask is a
 * register to each component in it, and register `address` gets the
 * addresses -- the handles plus 16 bytes to a slot.  On Gen12.5 the
 * message is the SIMD8 write: the data of a mask is a register to each
 * component up to its highest (the highest component's data is the last
 * one), and register `address` gets the handles, with the channel masks in
 * the register after it when there is a mask; a write that has neither a
 * mask nor the end of the thread takes the handles from r1 itself.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp
 * (lower_urb_write_logical_send_xe2, lower_urb_write_logical_send).
 */
static void
xe_compile_urb_write(
	struct xe_compile_state *state,
	uint32_t slot,
	uint32_t count,
	uint32_t mask,
	uint32_t data,
	uint32_t address,
	int end_of_thread)
{
	struct xe_eu_lsc message;
	uint32_t descriptor;
	uint32_t registers;

	/* Gen12.5 sends the URB's own message. */
	if (state->target->urb_through_lsc == 0U) {
		xe_compile_urb_write_simd8(state, slot, count, mask, data, address, end_of_thread);
		return;
	}

	/* The addresses: each vertex's handle plus its slots before. */
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(address), drv_xe_eu_grf_ud(COMPILE_VS_HANDLE_GRF),
		       drv_xe_eu_imm_ud(COMPILE_URB_SLOT_BYTES * slot));

	/* A store of 32-bit words to one A32 address per vertex, the caches bypassed: whole slots, or the masked components. */
	kern_memset(&message, 0, sizeof(message));
	message.opcode = XE_EU_LSC_OP_STORE;
	message.addr_type = XE_EU_LSC_ADDR_FLAT;
	message.addr_size = XE_EU_LSC_ADDR_A32;
	message.data_size = XE_EU_LSC_DATA_D32;
	message.vector = 4U * count;
	message.cache = state->target->lsc_store_uncached;
	message.payload = 1U;
	registers = 4U * count;
	if (mask != 0U) {
		message.opcode = XE_EU_LSC_OP_STORE_CMASK;
		message.vector = 1U;
		registers = 0U;
		for (descriptor = mask; descriptor != 0U; descriptor >>= 1)
			registers += descriptor & 1U;
	}
	descriptor = drv_xe_eu_lsc_desc(&state->code, &message);
	if (mask != 0U)
		descriptor |= mask << XE_EU_LSC_CMASK_SHIFT;

	/* Sends the data. */
	drv_xe_eu_send(&state->code,
		       drv_xe_eu_null(),
		       drv_xe_eu_grf(address),
		       drv_xe_eu_grf(data),
		       COMPILE_SFID_URB,
		       descriptor,
		       registers << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
		       0,
		       end_of_thread);
}

/*
 * Writes to the URB with the SIMD8 write message of Gen12.5 (see
 * xe_compile_urb_write()): the handles, and the channel masks after them
 * when `mask` is not 0, are the message's own registers, and the data
 * follows in a second run of registers.  The slot is the global offset.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp
 * (lower_urb_write_logical_send), brw_eu.h (brw_urb_desc).
 */
static void
xe_compile_urb_write_simd8(
	struct xe_compile_state *state,
	uint32_t slot,
	uint32_t count,
	uint32_t mask,
	uint32_t data,
	uint32_t address,
	int end_of_thread)
{
	uint32_t descriptor;
	uint32_t header;
	uint32_t registers;
	uint32_t first;
	uint32_t bits;

	/* The handles of a write that neither masks nor ends the thread are read in place; any other write has them in the message's registers. */
	header = 1U;
	first = COMPILE_VS_HANDLE_GRF;
	if (mask != 0U || end_of_thread != 0) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(address), drv_xe_eu_grf_ud(COMPILE_VS_HANDLE_GRF));
		first = address;
	}

	/* The channel masks, the same for every vertex, follow the handles. */
	descriptor = COMPILE_DESC_HEADER | COMPILE_URB_OPCODE_SIMD8_WRITE | (slot << COMPILE_URB_GLOBAL_OFFSET_SHIFT);
	registers = 4U * count;
	if (mask != 0U) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(address + 1U), drv_xe_eu_imm_ud(mask << COMPILE_URB_CHANNEL_MASK_SHIFT));
		header = 2U;
		descriptor |= COMPILE_URB_CHANNEL_MASK_PRESENT;

		/* The data reaches as far as the highest component. */
		registers = 0U;
		for (bits = mask; bits != 0U; bits >>= 1)
			registers++;
	}
	descriptor |= header << XE_EU_DESC_MLEN_SHIFT;

	/* Sends the handles and the data. */
	drv_xe_eu_send(&state->code,
		       drv_xe_eu_null(),
		       drv_xe_eu_grf(first),
		       drv_xe_eu_grf(data),
		       COMPILE_SFID_URB,
		       descriptor,
		       registers << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
		       0,
		       end_of_thread);
}

/*
 * Starts a VUE written directly: zeros to every slot, two slots to a
 * write, from eight temporaries of zeros.
 */
static void
xe_compile_direct_vue_prologue(
	struct xe_compile_state *state)
{
	uint32_t zeros;
	uint32_t address;
	uint32_t slots;
	uint32_t first;
	uint32_t count;
	uint32_t index;

	/* Takes the zeros and, where the write needs one, the addresses' register; the SIMD8 write of whole slots takes the handles of r1. */
	zeros = xe_compile_temporaries(state, 4U * COMPILE_URB_WRITE_SLOTS);
	address = COMPILE_NO_GRF;
	if (state->target->urb_through_lsc != 0U)
		address = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;
	for (index = 0U; index < 4U * COMPILE_URB_WRITE_SLOTS; index++)
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(zeros + index), drv_xe_eu_imm_ud(0U));

	/* Every slot, two to a write. */
	slots = 2U + state->varying_count;
	for (first = 0U; first < slots; first += count) {
		count = COMPILE_URB_WRITE_SLOTS;
		if (slots - first < count)
			count = slots - first;
		xe_compile_urb_write(state, first, count, 0U, zeros, address, 0);
	}

	/* The registers are free again. */
	xe_compile_free(state, zeros, 4U * COMPILE_URB_WRITE_SLOTS);
	if (address != COMPILE_NO_GRF)
		xe_compile_free(state, address, 1U);
}

/*
 * Writes the staged VUE, two slots at a time from its end: each write's
 * addresses are the handles of r1 plus 16 bytes to a slot, in a temporary
 * register, or in r127 for the last write, which ends the thread with its
 * two slots from r119 .. r126.  On Gen12.5 each write but the last reads
 * the handles from r1, and the last has them copied to r127.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_visitor.cpp
 * (emit_urb_writes), brw_lower_logical_sends.cpp
 * (lower_urb_write_logical_send_xe2, lower_urb_write_logical_send).
 */
static void
xe_compile_terminate_vertex(
	struct xe_compile_state *state)
{
	uint32_t address;
	uint32_t slots;
	uint32_t first;
	uint32_t count;

	/*
	 * A VUE written directly ends with the header's first dword, the shading
	 * rate: from r126 (addresses) and r127 (data), or on Gen12.5 from r125
	 * (handles), r126 (channel masks) and r127.
	 */
	if (state->direct_vue != 0U) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(COMPILE_MAX_GRF), drv_xe_eu_imm_ud(COMPILE_VUE_SHADING_RATE));
		if (state->target->urb_through_lsc != 0U)
			xe_compile_urb_write(state, 0U, 1U, 1U, COMPILE_MAX_GRF, COMPILE_MAX_GRF - 1U, 1);
		else
			xe_compile_urb_write(state, 0U, 1U, 1U, COMPILE_MAX_GRF, COMPILE_MAX_GRF - 2U, 1);
		return;
	}

	/* The slots before the last two go out first, one write to a pair, a lone first slot on its own; the SIMD8 write takes the handles of r1. */
	slots = 2U + state->varying_count;
	first = 0U;
	address = COMPILE_NO_GRF;
	if (slots > COMPILE_URB_WRITE_SLOTS && state->target->urb_through_lsc != 0U) {
		address = xe_compile_temporaries(state, 1U);
		if (state->out_of_registers != 0)
			return;
	}
	while (first + COMPILE_URB_WRITE_SLOTS < slots) {
		/* The first write takes one slot when the slots before the last pair are odd. */
		count = COMPILE_URB_WRITE_SLOTS;
		if (((slots - COMPILE_URB_WRITE_SLOTS - first) % COMPILE_URB_WRITE_SLOTS) != 0U)
			count = 1U;
		xe_compile_urb_write(state, first, count, 0U, state->vue_grf + 4U * first, address, 0);
		first += count;
	}
	if (address != COMPILE_NO_GRF)
		xe_compile_free(state, address, 1U);

	/* Writes the last slots and ends the thread: addresses (or handles) in r127, data in r119 .. r126. */
	xe_compile_urb_write(state, first, slots - first, 0U, state->vue_grf + 4U * first, COMPILE_MAX_GRF, 1);
}

/*
 * Writes each colour location to its render target, in ascending order;
 * the last write ends the thread.  A dual-source shader writes both colours
 * with one write; one that stores the depth or the oMask builds each write's
 * payload [oMask][R G B A][depth] in temporaries, the last one moved to the
 * top registers first.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_logical_sends.cpp
 * (lower_fb_write_logical_send).
 */
static void
xe_compile_terminate_fragment(
	struct xe_compile_state *state)
{
	uint32_t extended;
	uint32_t location;
	uint32_t outputs;
	uint32_t length;
	uint32_t build;
	uint32_t payload;
	uint32_t stored;
	uint32_t next;
	uint32_t index;
	int last;

	/* Both colours of a dual-source blend in one write to render target 0, which ends the thread. */
	if (state->uses_second_color != 0U) {
		xe_compile_rt_write(state, 0U, COMPILE_MAX_GRF - 3U, COMPILE_MAX_GRF - 7U, 4U, 0U, 1);
		return;
	}

	/* Each colour location to its render target, in ascending order; the last write ends the thread. */
	outputs = xe_compile_fs_outputs(state);
	if (state->writes_depth == 0U && state->writes_sample_mask == 0U) {
		for (location = 0U; location < XE_SHADER_MAX_COLOR_OUTPUTS; location++) {
			if ((outputs & (1U << location)) == 0U)
				continue;
			last = (outputs >> (location + 1U)) == 0U;
			xe_compile_rt_write(state, location, COMPILE_MAX_GRF - 3U - 4U * location, COMPILE_NO_GRF, 4U, 0U, last);
		}
		return;
	}

	/*
	 * The writes carry the oMask before the colour and the depth after it,
	 * every write the same slots; the extended descriptor says so where the
	 * target's does (Xe2), and on Gen12.5 the pixel shader state does.
	 */
	length = 4U + state->writes_sample_mask + state->writes_depth;
	extended = 0U;
	if (state->fs->rt_present_bits != 0U) {
		if (state->writes_sample_mask != 0U)
			extended |= COMPILE_EX_RT_OMASK;
		if (state->writes_depth != 0U)
			extended |= COMPILE_EX_RT_DEPTH;
	}
	build = xe_compile_temporaries(state, length);
	if (state->out_of_registers != 0)
		return;
	stored = state->last_value_grf + 1U;
	for (location = 0U; location < XE_SHADER_MAX_COLOR_OUTPUTS; location++) {
		if ((outputs & (1U << location)) == 0U)
			continue;

		/* The oMask first, a word to each pixel: the low halves of the stored value. */
		next = build;
		if (state->writes_sample_mask != 0U) {
			drv_xe_eu_mov(&state->code, xe_compile_row(state, next, XE_EU_TYPE_UW),
				      xe_compile_low_words(state, stored + state->writes_depth));
			next++;
		}

		/* The colour's four registers, then the depth. */
		for (index = 0U; index < 4U; index++)
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next + index), drv_xe_eu_grf_ud(COMPILE_MAX_GRF - 3U - 4U * location + index));
		next += 4U;
		if (state->writes_depth != 0U)
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(next), drv_xe_eu_grf_ud(stored));

		/* Only the last write ends the thread; its payload moves to r(128 - length) .. r127. */
		last = (outputs >> (location + 1U)) == 0U;
		payload = build;
		if (last) {
			payload = COMPILE_MAX_GRF + 1U - length;
			for (index = 0U; index < length; index++)
				drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(payload + index), drv_xe_eu_grf_ud(build + index));
		}
		xe_compile_rt_write(state, location, payload, COMPILE_NO_GRF, length, extended, last);
	}
	xe_compile_free(state, build, length);
}

/*
 * Sends one render-target write (SIMD16 on Xe2, SIMD8 on Gen12.5) of colour location `location`:
 * `length` registers from `payload`, and for a dual-source write the second
 * colour's four from `second`, `extended` naming what the payload carries
 * besides the colour; `last` ends the thread.  A shader that discards
 * writes only the pixels f1.0 still holds.
 */
static void
xe_compile_rt_write(
	struct xe_compile_state *state,
	uint32_t location,
	uint32_t payload,
	uint32_t second,
	uint32_t length,
	uint32_t extended,
	int last)
{
	struct xe_eu_reg source1;
	uint32_t descriptor;
	uint32_t control;

	/* The descriptor: the payload's length, the target's entry, single or dual source, the last target. */
	descriptor = (length << XE_EU_DESC_MLEN_SHIFT) | COMPILE_DESC_RT_WRITE | XE_SHADER_RT_BTI(location);
	extended |= location << state->fs->rt_index_shift;
	source1 = drv_xe_eu_null();
	control = state->fs->rt_single;
	if (second != COMPILE_NO_GRF) {
		control = state->fs->rt_dual;
		extended |= 4U << XE_EU_EX_DESC_SRC1_LEN_SHIFT;
		source1 = drv_xe_eu_grf(second);
	}
	descriptor |= control << COMPILE_DESC_RT_CONTROL_SHIFT;
	if (last)
		descriptor |= COMPILE_DESC_RT_LAST;

	/* A shader that discards writes only to the pixels f1.0 still holds. */
	if (state->uses_kill != 0U) {
		drv_xe_eu_send_masked(&state->code, XE_EU_FLAG_F1_0, drv_xe_eu_null(), drv_xe_eu_grf(payload), source1,
				      COMPILE_SFID_RENDER_CACHE, descriptor, extended, 1, last);
		return;
	}

	/* The write to the render target: SENDC, as a render-target write must be. */
	drv_xe_eu_send(&state->code, drv_xe_eu_null(), drv_xe_eu_grf(payload), source1,
		       COMPILE_SFID_RENDER_CACHE, descriptor, extended, 1, last);
}

/* Records what a draw has to program around a vertex or fragment kernel. */
static void
xe_compile_describe_graphics(
	const struct xe_compile_state *state,
	struct xe_shader_binary *binary)
{
	const struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t index;
	uint32_t rank;

	/* The push data's first register, and the inputs in payload order with the Flat ones marked. */
	binary->dispatch_grf_start = state->push_grf;
	binary->input_count = state->input_count;
	kern_memcpy(binary->input_locations, state->inputs, sizeof(state->inputs));
	for (rank = 0U; rank < state->input_count; rank++) {
		if (xe_compile_input_flat(state, state->inputs[rank]))
			binary->input_flat_mask |= 1U << rank;
	}

	/* The sampled images in the order the kernel numbers them. */
	for (index = 0U; index < state->ir->uniform_count; index++) {
		uniform = &state->ir->uniforms[index];
		if (uniform->kind != DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE)
			continue;
		if (binary->sampler_count >= XE_SHADER_MAX_SAMPLERS)
			break;
		binary->sampler_set[binary->sampler_count] = uniform->set;
		binary->sampler_binding[binary->sampler_count] = uniform->binding;
		binary->sampler_element[binary->sampler_count] = uniform->element;
		binary->sampler_count++;
	}

	/* A vertex shader passes its varyings on, and its point size when it writes one. */
	if (state->ir->stage == DRV_GPU_STAGE_VERTEX) {
		binary->varying_count = state->varying_count;
		kern_memcpy(binary->varying_locations, state->varyings, sizeof(state->varyings));
		binary->writes_point_size = state->writes_point_size;
		return;
	}

	/* A fragment shader's varyings are its inputs. */
	binary->varying_count = state->input_count;
	kern_memcpy(binary->varying_locations, state->inputs, sizeof(state->inputs));

	/* What the draw declares: a discard, memory written, early tests, a second colour. */
	binary->uses_kill = state->uses_kill;
	for (index = 0U; index < state->ir->instruction_count; index++) {
		if (state->ir->instructions[index].op == DRV_GPU_IR_STORE_STORAGE ||
		    state->ir->instructions[index].op == DRV_GPU_IR_ATOMIC)
			binary->writes_memory = 1U;
	}
	binary->early_fragment_tests = state->ir->early_fragment_tests;
	binary->dual_source = state->uses_second_color;

	/* What the payload carries beyond the perspective barycentrics, and what every write carries. */
	binary->uses_linear_barycentrics = state->uses_linear;
	binary->uses_source_depth = state->uses_depth;
	binary->uses_source_w = state->uses_w;
	binary->uses_coverage_mask = state->uses_coverage_mask;
	binary->writes_depth = state->writes_depth;
	binary->writes_sample_mask = state->writes_sample_mask;
}
