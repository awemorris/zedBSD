/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 3D state of a draw (see vk-state.h).
 *
 * A draw's slot holds its surfaces, samplers and dynamic state, and its
 * batch programs the pipeline from nothing: the 3D pipeline and the slot's
 * state bases, the state no draw changes, the vertex fetch, the URB, the
 * push constants, the fixed functions, the vertex and the pixel kernels
 * (SIMD16, as the compiler makes them), depth and stencil (Tile4), then the
 * primitive.  Tessellation, geometry, stream output and the mesh stages
 * stay off.
 */

#include "vk-state.h"
#include "vk-batch.h"
#include "vk-format.h"
#include "vk-gen.h"
#include "vk-genxml.h"
#include "vk-genxml-3d.h"
#include "vk-genxml-gen125.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-math.h"
#include "vk-push.h"
#include "vk-surface.h"
#include "vk-texture.h"
#include "../compiler/compiler.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stdint.h>

#include "../../compiler/spirv.h"

/*
 * The push constant space (32 KiB) of every draw: 8 KiB to the vertex
 * stage from 0 and 16 KiB to the pixel stage from 16 KiB, the 8 KiB
 * between left to a geometry stage, so the allocation never changes from
 * one draw to the next.  A stage's push data is at most
 * XE_GFX_PUSH_DATA_BYTES.
 */
#define XE_GFX_PUSH_ALLOC_VS_KB	8U
#define XE_GFX_PUSH_ALLOC_GS_KB	8U
#define XE_GFX_PUSH_ALLOC_PS_KB	16U

/*
 * The most threads of the vertex stage, of the geometry stage, and of one
 * pixel shader dispatcher.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (XEHP_FEATURES max_vs_threads 546, max_gs_threads 336 and
 * max_threads_per_psd 64, which XE2_FEATURES keeps).
 */
#define XE_GFX_VS_THREADS		546U
#define XE_GFX_GS_THREADS		336U
#define XE_GFX_PS_THREADS_PER_PSD	64U

/*
 * The URB of a device whose GuC does not say how large it is: smaller than
 * the URB of any Xe2 part, so the allocation fits whatever the size.
 */
#define XE_GFX_URB_FALLBACK_KB		256U

/*
 * An URB entry's unit (64 bytes), the largest entry a stage allocates (512
 * units, the most a geometry kernel's output takes) and the bytes of an 8
 * KiB chunk.
 *
 * Values referenced: Mesa 25.0.7 src/intel/common/intel_urb_config.c
 * (intel_get_urb_config: 64 bytes to an entry size, 8 KiB chunks),
 * src/intel/compiler/brw_eu_defines.h (GFX7_MAX_GS_URB_ENTRY_SIZE_BYTES).
 */
#define XE_GFX_URB_UNIT_BYTES		64U
#define XE_GFX_URB_MAX_ENTRY_UNITS	512U
#define XE_GFX_URB_CHUNK_BYTES		(XE2_URB_CHUNK_KB * 1024U)

/*
 * The R32G32B32A32_FLOAT surface format of the element a generated index
 * goes into.
 *
 * Value referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (SURFACE_FORMAT R32G32B32A32_FLOAT).
 */
#define XE_GFX_SURFACE_R32G32B32A32_FLOAT	0x000U

/*
 * Half the guardband's width in pixels: the rasterizer's 16384, less what
 * whole-pixel rounding of the viewport may take from it.
 */
#define XE_GFX_GUARDBAND_PIXELS	16000

/* The attribute of a vertex kernel's input that the fetcher generates instead of reading (gl_VertexIndex, gl_InstanceIndex). */
#define XE_GFX_NO_ATTRIBUTE		0xffffffffU

/*
 * The hardware form of the colour blend of one attachment.
 *
 * It is worked out from the pipeline for each draw, on the stack, and read
 * by BLEND_STATE and 3DSTATE_PS_BLEND, which must agree.
 */
struct xe_gfx_blend {
	/* Nonzero when the colour buffer blends. */
	uint32_t enable;

	/* The BLENDFACTORs of the colour and of the alpha. */
	uint32_t src_color;
	uint32_t dst_color;
	uint32_t src_alpha;
	uint32_t dst_alpha;

	/* The BLENDFUNCTIONs of the colour and of the alpha. */
	uint32_t color_function;
	uint32_t alpha_function;

	/* Nonzero when the alpha blends by other factors or another function than the colour. */
	uint32_t independent_alpha;
};

/*
 * The COMPAREFUNCTION of each VkCompareOp: NEVER .. GREATER_OR_EQUAL shift
 * up by one and ALWAYS is zero.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (vk_to_intel_compare_op).
 */
static const uint32_t xe_gfx_compare_functions[8] = {
	1U,
	2U,
	3U,
	4U,
	5U,
	6U,
	7U,
	0U,
};

/*
 * The unit of a 3DSTATE_CONSTANT_* read length, in bytes.
 *
 * Value referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_draw.c
 * (cmd_buffer_emit_push_constant(): ReadLength is the push range's length,
 * which counts 32-byte units).
 */
#define XE_GFX_CONSTANT_UNIT_BYTES	32U

/* The 3DSTATE_CONSTANT_* commands of the five stages, the vertex stage first (the geometry stage's is the fourth). */
static const uint32_t xe_gfx_constant_opcodes[5] = {
	XE2_CMD_CONSTANT_VS,
	XE2_CMD_CONSTANT_HS,
	XE2_CMD_CONSTANT_DS,
	XE2_CMD_CONSTANT_GS,
	XE2_CMD_CONSTANT_PS,
};

/*
 * The BLENDFACTOR of each VkBlendFactor: ZERO, ONE, SRC_COLOR,
 * ONE_MINUS_SRC_COLOR, DST_COLOR, ONE_MINUS_DST_COLOR, SRC_ALPHA,
 * ONE_MINUS_SRC_ALPHA, DST_ALPHA, ONE_MINUS_DST_ALPHA, CONSTANT_COLOR,
 * ONE_MINUS_CONSTANT_COLOR, CONSTANT_ALPHA, ONE_MINUS_CONSTANT_ALPHA,
 * SRC_ALPHA_SATURATE, SRC1_COLOR, ONE_MINUS_SRC1_COLOR, SRC1_ALPHA and
 * ONE_MINUS_SRC1_ALPHA.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (vk_to_intel_blend).
 */
static const uint32_t xe_gfx_blend_factors[19] = {
	XE2_BLENDFACTOR_ZERO,
	XE2_BLENDFACTOR_ONE,
	XE2_BLENDFACTOR_SRC_COLOR,
	XE2_BLENDFACTOR_INV_SRC_COLOR,
	XE2_BLENDFACTOR_DST_COLOR,
	XE2_BLENDFACTOR_INV_DST_COLOR,
	XE2_BLENDFACTOR_SRC_ALPHA,
	XE2_BLENDFACTOR_INV_SRC_ALPHA,
	XE2_BLENDFACTOR_DST_ALPHA,
	XE2_BLENDFACTOR_INV_DST_ALPHA,
	XE2_BLENDFACTOR_CONST_COLOR,
	XE2_BLENDFACTOR_INV_CONST_COLOR,
	XE2_BLENDFACTOR_CONST_ALPHA,
	XE2_BLENDFACTOR_INV_CONST_ALPHA,
	XE2_BLENDFACTOR_SRC_ALPHA_SATURATE,
	XE2_BLENDFACTOR_SRC1_COLOR,
	XE2_BLENDFACTOR_INV_SRC1_COLOR,
	XE2_BLENDFACTOR_SRC1_ALPHA,
	XE2_BLENDFACTOR_INV_SRC1_ALPHA,
};

/* The BLENDFUNCTION of each VkBlendOp: ADD, SUBTRACT, REVERSE_SUBTRACT, MIN and MAX. */
static const uint32_t xe_gfx_blend_functions[5] = {
	XE2_BLENDFUNCTION_ADD,
	XE2_BLENDFUNCTION_SUBTRACT,
	XE2_BLENDFUNCTION_REVERSE_SUBTRACT,
	XE2_BLENDFUNCTION_MIN,
	XE2_BLENDFUNCTION_MAX,
};

/*
 * The 3D_Stencil_Operation of each VkStencilOp: KEEP, ZERO, REPLACE,
 * INCRSAT, DECRSAT, INVERT (7), INCR (5) and DECR (6).
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (vk_to_intel_stencil_op).
 */
static const uint32_t xe_gfx_stencil_ops[8] = {
	0U,
	1U,
	2U,
	3U,
	4U,
	7U,
	5U,
	6U,
};

static int xe_state_write_targets(uint8_t *slot, const struct xe_gfx_draw_state *state, const struct xe_gfx_image *target, uint32_t mocs);
static void xe_state_target_range(const struct xe_gfx_draw_state *state, uint32_t slot, struct xe_image_range *range);
static const struct xe_gfx_view *xe_state_target_view(const struct xe_gfx_draw_state *state, uint32_t slot);
static int xe_state_target_integer(const struct xe_gfx_draw_state *state, uint32_t slot);
static uint32_t xe_blend_write_disables(uint32_t disable);
static void xe_state_stencil(const struct xe_gfx_draw_state *state, uint32_t *depth_state, uint32_t *masks, uint32_t *references);
static int xe_state_depth_surface(const struct xe_gfx_draw_state *state, const struct xe_gfx_image *image, int stencil, uint32_t mocs, struct xe2_depth_surface *surface);
static void xe_state_depth_layers(const struct xe_gfx_draw_state *state, uint32_t *layer, uint32_t *layers);
static void xe_state_push_alloc(struct xe_gfx_batch *batch, int geometry, uint32_t mocs);
static uint32_t xe_state_round_share(uint32_t wants, uint32_t remaining, uint32_t total);
static void xe_state_emit_urb_stage(struct xe_gfx_batch *batch, uint32_t opcode, const struct xe_gfx_urb_stage *stage);
static int xe_state_viewport_source(const struct xe_gfx_draw_state *state, const uint32_t **viewport, const VkRect2D **scissor);
static void xe_state_write_viewport(uint32_t *dynamic, const uint32_t *viewport, const VkRect2D *scissor);
static void xe_state_write_blend(uint32_t *dynamic, const struct xe_gfx_draw_state *state, const struct xe_gfx_image *target);
static uint32_t xe_state_target_format(const struct xe_gfx_draw_state *state, uint32_t slot, const struct xe_gfx_image *target);
static int xe_state_format_takes_logic_op(uint32_t format);
static uint32_t xe_blend_logic_op(uint32_t op);
static void xe_blend_equation(const struct xe_gfx_pipeline *pipeline, uint32_t slot, struct xe_gfx_blend *equation);
static void xe_blend_attachment(const struct xe_gfx_pipeline *pipeline, uint32_t slot, struct xe_gfx_attachment_blend *blend);
static uint32_t xe_blend_entry(const struct xe_gfx_blend *equation);
static uint32_t xe_blend_factor(uint32_t factor);
static uint32_t xe_blend_function(uint32_t op);
static int xe_blend_uses_second_source(uint32_t factor);
static uint32_t xe_state_input_slot(const struct xe_gfx_kernels *kernels, uint32_t inputs, uint32_t input);
static uint32_t xe_state_primitive_id_override(const struct xe_gfx_kernels *kernels);
static uint32_t xe_state_binding_instanced(const struct xe_gfx_pipeline *pipeline, uint32_t binding);
static void xe_state_load_register(struct xe_gfx_batch *batch, uint32_t reg, uint64_t address);
static int xe_state_points_or_lines(const struct xe_gfx_pipeline *pipeline, const struct xe_gfx_kernels *kernels);
static void xe_state_guardband(uint32_t origin, uint32_t extent, uint32_t *low, uint32_t *high);
static void xe_state_textures(struct xe_gfx_textures *textures, uint32_t count, const uint32_t *sets, const uint32_t *bindings, const uint32_t *elements, int vertex);

/*
 * Describes a prepared pipeline's kernels for the state and the batch of a
 * draw.
 *
 * The code pointers and lists borrow the pipeline's binaries, which live
 * until the pipeline is released.  Each fragment input takes the VUE slot
 * the last stage before the pixel stage (the geometry kernel when there is
 * one, else the vertex kernel) writes its location to (the fit check made
 * sure there is one), or the point sprite's coordinate, or the primitive's
 * number the setup gives for gl_PrimitiveID no stage writes.
 */
void
drv_xe_gfx_pipeline_kernels(
	const struct xe_gfx_pipeline *pipeline,
	struct xe_gfx_kernels *kernels)
{
	const struct xe_shader_binary *vertex;
	const struct xe_shader_binary *geometry;
	const struct xe_shader_binary *fragment;
	const struct xe_shader_binary *last;
	uint32_t location;
	uint32_t index;
	uint32_t slot;

	/* Starts from nothing. */
	kern_memset(kernels, 0, sizeof(*kernels));
	vertex = pipeline->vs_binary;
	geometry = pipeline->gs_binary;
	fragment = pipeline->fs_binary;

	/* The last stage before the pixel stage writes the VUE the setup reads. */
	last = vertex;
	if (geometry != NULL)
		last = geometry;

	/* Takes the code of both kernels. */
	kernels->vs_code = vertex->code;
	kernels->vs_bytes = vertex->code_bytes;
	kernels->ps_code = fragment->code;
	kernels->ps_bytes = fragment->code_bytes;

	/* Takes the vertex kernel's payload start, push data and attribute locations. */
	kernels->vs_grf_start = vertex->dispatch_grf_start;
	kernels->vs_push.regs = vertex->push_regs;
	kernels->vs_push.grf_bytes = vertex->grf_bytes;
	kernels->vs_push.constant_bytes = vertex->push_constant_bytes;
	kernels->vs_push.block_count = vertex->block_count;
	kernels->vs_push.blocks = vertex->blocks;
	kernels->vs_input_count = vertex->input_count;
	for (index = 0U; index < kernels->vs_input_count && index < XE_GFX_MAX_VERTEX_ATTRIBUTES; index++)
		kernels->vs_inputs[index] = vertex->input_locations[index];

	/* Takes the last stage's varyings and whether it writes the point size, the vertex kernel's own varyings, and the images the vertex kernel samples. */
	kernels->varyings = last->varying_count;
	kernels->vs_point_size = last->writes_point_size;
	kernels->vs_varyings = vertex->varying_count;
	kernels->vs_samplers = vertex->sampler_count;
	kernels->vs_sampler_sets = vertex->sampler_set;
	kernels->vs_sampler_bindings = vertex->sampler_binding;
	kernels->vs_sampler_elements = vertex->sampler_element;

	/* Takes the geometry kernel's code, payload, push data and what 3DSTATE_GS and the URB are given. */
	if (geometry != NULL) {
		kernels->gs_code = geometry->code;
		kernels->gs_bytes = geometry->code_bytes;
		kernels->gs_grf_start = geometry->dispatch_grf_start;
		kernels->gs_push.regs = geometry->push_regs;
		kernels->gs_push.grf_bytes = geometry->grf_bytes;
		kernels->gs_push.constant_bytes = geometry->push_constant_bytes;
		kernels->gs_push.block_count = geometry->block_count;
		kernels->gs_push.blocks = geometry->blocks;
		kernels->gs_vertices_in = geometry->vertices_in;
		kernels->gs_output_topology = geometry->output_topology;
		kernels->gs_output_vertex_hwords = geometry->output_vertex_hwords;
		kernels->gs_control_hwords = geometry->control_data_hwords;
		kernels->gs_control_format = geometry->control_data_format;
		kernels->gs_urb_entry_size = geometry->urb_entry_size;
		kernels->gs_invocations = geometry->invocations;
		kernels->gs_primitive_id = geometry->uses_primitive_id;
		kernels->gs_writes_layer = geometry->writes_layer;
	}

	/* Finds the VUE slot of each fragment input. */
	kernels->ps_inputs_mapped = 1U;
	kernels->ps_input_count = fragment->input_count;
	kernels->ps_flat_mask = fragment->input_flat_mask;
	for (index = 0U; index < fragment->input_count && index < XE_GFX_MAX_VARYINGS; index++) {
		/* gl_PointCoord is the point sprite's coordinate, which the setup makes in place of a slot. */
		location = fragment->input_locations[index];
		if (location == DRV_GPU_SHADER_LOCATION_POINT_COORD) {
			kernels->ps_point_sprite_mask |= 1U << index;
			kernels->ps_input_slots[index] = 0U;
			continue;
		}

		/* Any other input comes from the slot the last stage writes its location to. */
		for (slot = 0U; slot < last->varying_count; slot++) {
			if (last->varying_locations[slot] == location)
				break;
		}

		/* gl_PrimitiveID that no stage writes is the setup's. */
		if (slot == last->varying_count) {
			slot = 0U;
			if (location == DRV_GPU_SHADER_LOCATION_PRIMITIVE_ID)
				kernels->ps_primitive_id_mask |= 1U << index;
		}
		kernels->ps_input_slots[index] = slot;
	}

	/* Takes what the pixel kernel's payload carries and what its writes carry. */
	kernels->ps_linear_barycentrics = fragment->uses_linear_barycentrics;
	kernels->ps_source_depth = fragment->uses_source_depth;
	kernels->ps_source_w = fragment->uses_source_w;
	kernels->ps_coverage_mask = fragment->uses_coverage_mask;
	kernels->ps_computed_depth = fragment->writes_depth;
	kernels->ps_omask = fragment->writes_sample_mask;

	/* Takes the pixel kernel's first payload register, push data and sampled images. */
	kernels->ps_grf_start = fragment->dispatch_grf_start;
	kernels->ps_push.regs = fragment->push_regs;
	kernels->ps_push.grf_bytes = fragment->grf_bytes;
	kernels->ps_push.constant_bytes = fragment->push_constant_bytes;
	kernels->ps_push.block_count = fragment->block_count;
	kernels->ps_push.blocks = fragment->blocks;
	kernels->ps_samplers = fragment->sampler_count;
	kernels->ps_sampler_sets = fragment->sampler_set;
	kernels->ps_sampler_bindings = fragment->sampler_binding;
	kernels->ps_sampler_elements = fragment->sampler_element;

	/* Takes whether the pixel kernel discards, writes memory, and asks for its tests first. */
	kernels->ps_kills = fragment->uses_kill;
	kernels->ps_writes_memory = fragment->writes_memory;
	kernels->ps_early_tests = fragment->early_fragment_tests;
}

/*
 * Writes the state of a draw into its slot.
 *
 * The slot's surface and dynamic heaps are cleared and refilled: the
 * binding table with the render targets and the sampled textures, the
 * samplers, the coarse pixel state (none), blend, the viewports and the
 * scissor, then each kernel's push data (the geometry kernel's when there
 * is one).  The viewport and the scissor are
 * the pipeline's, or the ones the command buffer set when the pipeline
 * declares them dynamic.  Returns EINVAL or ENOTSUP for a draw whose
 * bindings cannot be written; the slot is then partly written.
 */
int
drv_xe_gfx_write_state(
	uint8_t *slot,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_kernels *kernels,
	const struct xe_gfx_image *target,
	uint32_t mocs)
{
	struct xe_gfx_textures textures;
	const uint32_t *viewport;
	const VkRect2D *scissor;
	uint32_t *dynamic;
	int error;

	/* Clears the surface and the dynamic heaps: what is not written below is zero. */
	kern_memset(slot + XE_GFX_SURFACE_HEAP, 0, XE_GFX_DYNAMIC_HEAP - XE_GFX_SURFACE_HEAP);
	kern_memset(slot + XE_GFX_DYNAMIC_HEAP, 0, XE_GFX_DYNAMIC_BYTES);
	dynamic = (uint32_t *)(void *)(slot + XE_GFX_DYNAMIC_HEAP);

	/* Points the render targets' binding table entries at the levels and layers their views write. */
	error = xe_state_write_targets(slot, state, target, mocs);
	if (error != 0)
		return error;

	/* Writes the textures the pixel kernel samples, then the vertex kernel's. */
	xe_state_textures(&textures,
			  kernels->ps_samplers,
			  kernels->ps_sampler_sets,
			  kernels->ps_sampler_bindings,
			  kernels->ps_sampler_elements,
			  0);
	error = drv_xe_gfx_write_textures(slot, state->dset, &textures, mocs);
	if (error != 0)
		return error;
	xe_state_textures(&textures,
			  kernels->vs_samplers,
			  kernels->vs_sampler_sets,
			  kernels->vs_sampler_bindings,
			  kernels->vs_sampler_elements,
			  1);
	error = drv_xe_gfx_write_textures(slot, state->dset, &textures, mocs);
	if (error != 0)
		return error;

	/* Chooses the viewport and the scissor the draw uses: the pipeline's or the dynamic ones. */
	error = xe_state_viewport_source(state, &viewport, &scissor);
	if (error != 0)
		return error;

	/* Writes the viewports and the scissor, then the blend state and its constants. */
	xe_state_write_viewport(dynamic, viewport, scissor);
	xe_state_write_blend(dynamic, state, target);

	/* Fills the vertex and the pixel kernel's push data. */
	error = drv_xe_gfx_write_push(slot + XE_GFX_PUSH_BUFFER, state, &kernels->vs_push);
	if (error != 0)
		return error;
	error = drv_xe_gfx_write_push(slot + XE_GFX_PS_PUSH_BUFFER, state, &kernels->ps_push);
	if (error != 0)
		return error;

	/* And the geometry kernel's, when the draw has one. */
	if (kernels->gs_code != NULL) {
		error = drv_xe_gfx_write_push(slot + XE_GFX_GS_PUSH_BUFFER, state, &kernels->gs_push);
		if (error != 0)
			return error;
	}

	/* Succeeded: the slot holds everything the batch points at. */
	return 0;
}

/*
 * Emits the start of one operation of a 3D batch: the 3D pipeline, the
 * slot's state bases and binding table pool, and the state the executor
 * keeps the same for every draw.
 *
 * A stalling flush precedes the pipeline select and the bases, so whatever
 * an earlier operation of the batch wrote is flushed first; the caches
 * that hold state, constants, textures, instructions and vertices are
 * invalidated after them.  The hierarchical depth operation, the AA line,
 * chroma key and stipple state, the depth bounds and the binding tables of
 * the stages that stay off are cleared, the mesh and task stages are
 * turned off, and the sample pattern is the standard one.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_init_state.c
 * (init_render_queue_state: the cleared state, the sample pattern, and on
 * version 12.5 and later 3DSTATE_MESH_CONTROL and 3DSTATE_TASK_CONTROL of
 * zeros).
 */
void
drv_xe_gfx_emit_setup(
	struct xe_gfx_batch *batch,
	const struct xe2_base_addresses *bases)
{
	uint32_t words[XE2_STATE_BASE_ADDRESS_DWORDS];
	uint32_t index;
	uint32_t pattern;

	/* Flushes and stalls before the pipeline is switched to 3D. */
	drv_xe_batch_pipe_control(batch,
				  0U,
				  XE2_PIPE_CONTROL_CS_STALL |
				  XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
				  XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
				  XE2_PIPE_CONTROL_DC_FLUSH |
				  XE2_PIPE_CONTROL_FLUSH_ENABLE);
	drv_xe_batch_pipeline_select(batch, XE2_PIPELINE_3D);

	/* Sets the slot's state bases and its binding table pool. */
	xe2_pack_state_base_address(words, bases);
	drv_xe_batch_words(batch, words, XE2_STATE_BASE_ADDRESS_DWORDS);
	xe2_pack_binding_table_pool(words, bases);
	drv_xe_batch_words(batch, words, XE2_BINDING_TABLE_POOL_DWORDS);

	/*
	 * Invalidates the caches that may hold state from before the new
	 * bases, and the vertex fetch cache, which may hold a buffer an earlier
	 * operation wrote.
	 */
	drv_xe_batch_pipe_control(batch,
				  0U,
				  XE2_PIPE_CONTROL_CS_STALL |
				  XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_CONSTANT_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_VF_CACHE_INVALIDATE);

	/* Clears the state no draw of the executor uses. */
	drv_xe_batch_zero(batch, XE2_CMD_WM_HZ_OP, XE2_WM_HZ_OP_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_AA_LINE_PARAMETERS, XE2_AA_LINE_PARAMETERS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_WM_CHROMAKEY, XE2_WM_CHROMAKEY_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_POLY_STIPPLE_OFFSET, XE2_POLY_STIPPLE_OFFSET_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_LINE_STIPPLE, XE2_LINE_STIPPLE_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_DEPTH_BOUNDS, XE2_DEPTH_BOUNDS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_MESH_CONTROL, XE2_MESH_CONTROL_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_TASK_CONTROL, XE2_TASK_CONTROL_DWORDS);

	/* Places the single sample at the pixel centre, and two and four samples at the standard positions. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SAMPLE_PATTERN, XE2_SAMPLE_PATTERN_DWORDS));
	for (index = 1U; index < XE2_SAMPLE_PATTERN_DWORDS; index++) {
		/* Dword 7 carries the 4x pattern, dword 8 the 1x and 2x ones; the 8x and 16x dwords are zero. */
		pattern = 0U;
		if (index == 7U)
			pattern = XE2_SAMPLE_PATTERN_4X;
		if (index == 8U)
			pattern = XE2_SAMPLE_PATTERN_1X_CENTRE | XE2_SAMPLE_PATTERN_2X;
		drv_xe_batch_emit(batch, pattern);
	}

	/* Clears the binding tables of the stages that stay off. */
	drv_xe_batch_zero(batch, XE2_CMD_BINDING_TABLE_POINTERS_HS, XE2_POINTERS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_BINDING_TABLE_POINTERS_DS, XE2_POINTERS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_BINDING_TABLE_POINTERS_GS, XE2_POINTERS_DWORDS);
}

/*
 * Returns the 3D_Prim_Topo_Type of a pipeline's Vulkan topology: the
 * point, line and triangle lists, the line and triangle strips and the
 * triangle fan, and the lists and strips with adjacency for a pipeline
 * with a geometry kernel; 0 for one with adjacency and no geometry kernel,
 * or of patches, which the draw path does not take.
 */
uint32_t
drv_xe_gfx_topology(
	const struct xe_gfx_pipeline *pipeline)
{
	/* The topologies with adjacency, which only a geometry kernel reads, pass on as the hardware names them. */
	if (pipeline->gs_binary != NULL) {
		switch (pipeline->topology) {
		case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
			return XE2_3DPRIM_LINELIST_ADJ;
		case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
			return XE2_3DPRIM_LINESTRIP_ADJ;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
			return XE2_3DPRIM_TRILIST_ADJ;
		case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY:
			return XE2_3DPRIM_TRISTRIP_ADJ;
		default:
			break;
		}
	}

	/* Vulkan's topology, as the hardware names it. */
	switch (pipeline->topology) {
	case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
		return XE2_3DPRIM_POINTLIST;
	case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
		return XE2_3DPRIM_LINELIST;
	case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
		return XE2_3DPRIM_LINESTRIP;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
		return XE2_3DPRIM_TRILIST;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
		return XE2_3DPRIM_TRISTRIP;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
		return XE2_3DPRIM_TRIFAN;
	default:
		break;
	}

	/* A topology the draw path does not take. */
	return 0U;
}

/*
 * Emits the vertex buffers, the vertex elements and the rest of the vertex
 * fetch of a draw.
 *
 * One vertex element feeds each attribute the vertex kernel reads, in the
 * kernel's payload order, which is the ascending order of the locations.
 * gl_VertexIndex and gl_InstanceIndex are elements of zeros: the fetcher
 * writes the zero-based number into component x (3DSTATE_VF_SGVS) and the
 * draw's base into component y (3DSTATE_VF_SGVS_2: extended parameter 0,
 * the first vertex or the vertex offset, and the start instance), which
 * the kernel adds.  The vertex fetch is spread over the geometry pipes in
 * batches (3DSTATE_VFG).  Returns EINVAL for an attribute, binding or
 * buffer the draw lacks and ENOTSUP for a vertex format or topology the
 * path does not take; the batch is then incomplete and must not run.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_vertex_input, emit_3dstate_vfg) and genX_gfx_state.c (3DSTATE_VF
 * with geometry distribution on version 12.5 and later).
 */
int
drv_xe_gfx_emit_vertex_input(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_kernels *kernels,
	uint32_t mocs)
{
	const struct xe_gfx_pipeline *pipeline;
	const struct xe_gfx_vertex_format *vertex_format;
	struct xe_gfx_buffer *buffer;
	uint32_t order[XE_GFX_MAX_VERTEX_ATTRIBUTES];
	uint32_t words[XE2_VFG_DWORDS];
	uint32_t granularity;
	uint32_t index;
	uint32_t other;
	uint32_t count;
	uint32_t elements;
	uint32_t binding;
	uint32_t attribute;
	uint32_t component_y;
	uint32_t component_z;
	uint32_t component_w;
	uint32_t topology;
	uint32_t instanced;
	uint32_t sgvs;
	uint32_t sgvs2;
	uint64_t va;
	int error;

	/*
	 * The fetcher needs at least one vertex element, so a kernel that reads
	 * no input is given one of zeros, as for a generated index, which it
	 * does not read.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/gallium/drivers/iris/iris_state.c
	 * (iris_create_vertex_elements).
	 */
	pipeline = state->pipeline;
	count = kernels->vs_input_count;
	elements = count;
	if (count == 0U) {
		elements = 1U;
		order[0] = XE_GFX_NO_ATTRIBUTE;
	}

	/* Finds the pipeline attribute of every location the kernel reads; a generated index has none. */
	sgvs = 0U;
	sgvs2 = 0U;
	for (index = 0U; index < count; index++) {
		/* gl_VertexIndex. */
		if (kernels->vs_inputs[index] == DRV_GPU_SHADER_LOCATION_VERTEX_INDEX) {
			sgvs |= index | XE2_SGVS_VERTEX_ID_ENABLE;
			sgvs2 |= index | (1U << XE2_SGVS2_XP0_COMPONENT_SHIFT) | XE2_SGVS2_XP0_ENABLE;
			order[index] = XE_GFX_NO_ATTRIBUTE;
			continue;
		}

		/* gl_InstanceIndex likewise, its element named in the instance half of the dword. */
		if (kernels->vs_inputs[index] == DRV_GPU_SHADER_LOCATION_INSTANCE_INDEX) {
			sgvs |= (index << XE2_SGVS_INSTANCE_ID_SHIFT) | XE2_SGVS_INSTANCE_ID_ENABLE;
			sgvs2 |= (index << XE2_SGVS2_XP1_ELEMENT_SHIFT) |
			    XE2_SGVS2_XP1_START_INSTANCE |
			    (1U << XE2_SGVS2_XP1_COMPONENT_SHIFT) |
			    XE2_SGVS2_XP1_ENABLE;
			order[index] = XE_GFX_NO_ATTRIBUTE;
			continue;
		}

		/* Looks the location up among the pipeline's attributes. */
		for (other = 0U; other < pipeline->attribute_count; other++) {
			if (pipeline->attributes[other].location == kernels->vs_inputs[index])
				break;
		}

		/* Refuses a location the pipeline does not describe. */
		if (other == pipeline->attribute_count) {
			kern_logf("xe: vk: draw refused: the vertex shader reads location %u and the pipeline has no such attribute\n",
				  kernels->vs_inputs[index]);
			return EINVAL;
		}

		/* Keeps the attribute that feeds this input. */
		order[index] = other;
	}

	/* Emits one VERTEX_BUFFER_STATE for each binding of the pipeline (none for a pipeline without). */
	if (pipeline->binding_count != 0U)
		drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VERTEX_BUFFERS, 1U + pipeline->binding_count * XE2_VERTEX_BUFFER_STATE_DWORDS));
	for (index = 0U; index < pipeline->binding_count; index++) {
		/* Refuses a binding number past the bindings a command buffer tracks. */
		binding = pipeline->bindings[index].binding;
		if (binding >= XE_GFX_MAX_VERTEX_BINDINGS)
			return EINVAL;

		/* Refuses a binding with no buffer bound. */
		buffer = state->vertex[binding].buffer;
		if (buffer == NULL)
			return EINVAL;

		/* Refuses an offset past the end of the buffer. */
		if (state->vertex[binding].offset > buffer->size)
			return EINVAL;

		/* Resolves the buffer range to its GPU address. */
		va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + state->vertex[binding].offset);
		if (va == 0U)
			return EINVAL;

		/* Writes the binding, the L3 bypass disable, the MOCS, the address modify enable and the stride; the address; the size. */
		drv_xe_batch_emit(batch,
				  (binding << 26) |
				  XE2_VERTEX_BUFFER_L3_BYPASS_DISABLE |
				  (drv_xe_gfx_memory_mocs(buffer->memory, mocs) << 16) |
				  XE2_VERTEX_BUFFER_MODIFY |
				  (pipeline->bindings[index].stride & 0xfffU));
		drv_xe_batch_emit(batch, (uint32_t)va);
		drv_xe_batch_emit(batch, (uint32_t)(va >> 32));
		drv_xe_batch_emit(batch, (uint32_t)(buffer->size - state->vertex[binding].offset));
	}

	/* Emits one VERTEX_ELEMENT_STATE for each attribute, in payload order. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VERTEX_ELEMENTS, 1U + elements * XE2_VERTEX_ELEMENT_STATE_DWORDS));
	for (index = 0U; index < elements; index++) {
		/* A generated index: an element of zeros the fetcher writes the index into. */
		attribute = order[index];
		if (attribute == XE_GFX_NO_ATTRIBUTE) {
			drv_xe_batch_emit(batch, XE2_VERTEX_ELEMENT_VALID | (XE_GFX_SURFACE_R32G32B32A32_FLOAT << 16));
			drv_xe_batch_emit(batch,
					  (XE2_VFCOMP_STORE_0 << 28) |
					  (XE2_VFCOMP_STORE_0 << 24) |
					  (XE2_VFCOMP_STORE_0 << 20) |
					  (XE2_VFCOMP_STORE_0 << 16));
			continue;
		}

		/* Refuses a vertex format the fetcher is not given. */
		error = drv_xe_gfx_vertex_format(pipeline->attributes[attribute].format, &vertex_format);
		if (error != 0)
			return ENOTSUP;

		/* Stores the components the format has; a missing y or z is 0 and a missing w is 1.0 (the integer 1 for an integer format). */
		component_y = XE2_VFCOMP_STORE_0;
		if (vertex_format->components > 1U)
			component_y = XE2_VFCOMP_STORE_SRC;
		component_z = XE2_VFCOMP_STORE_0;
		if (vertex_format->components > 2U)
			component_z = XE2_VFCOMP_STORE_SRC;
		component_w = XE2_VFCOMP_STORE_1_FP;
		if (vertex_format->integer != 0U)
			component_w = XE2_VFCOMP_STORE_1_INT;
		if (vertex_format->components > 3U)
			component_w = XE2_VFCOMP_STORE_SRC;

		/* Writes the binding, the valid bit, the format and the offset; the component controls. */
		drv_xe_batch_emit(batch,
				  (pipeline->attributes[attribute].binding << 26) |
				  XE2_VERTEX_ELEMENT_VALID |
				  (vertex_format->surface_format << 16) |
				  (pipeline->attributes[attribute].offset & 0xfffU));
		drv_xe_batch_emit(batch,
				  (XE2_VFCOMP_STORE_SRC << 28) |
				  (component_y << 24) |
				  (component_z << 20) |
				  (component_w << 16));
	}

	/*
	 * Counts the fetched vertices, spreads the fetch over the geometry
	 * pipes, and writes the generated indices and the draw's bases.
	 */
	drv_xe_batch_emit(batch, (XE2_CMD_VF_STATISTICS << 16) | 1U);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF, XE2_VF_DWORDS) | XE2_VF_GEOMETRY_DISTRIBUTION);
	drv_xe_batch_emit(batch, 0U);

	/*
	 * Distributes whole instances when the primitive's number reaches the
	 * pixel stage from the setup or the geometry kernel reads it, which the
	 * generation's packer may need (Wa_14019166699).
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
	 * lines 1950 to 1985 (needs_instance_granularity).
	 */
	granularity = 0U;
	if (xe_state_primitive_id_override(kernels) != 0U || (kernels->gs_code != NULL && kernels->gs_primitive_id != 0U))
		granularity = 1U;
	batch->gen->pack_vfg(words, 0U, granularity);
	drv_xe_batch_words(batch, words, XE2_VFG_DWORDS);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_SGVS, XE2_VF_SGVS_DWORDS));
	drv_xe_batch_emit(batch, sgvs);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_SGVS_2, XE2_VF_SGVS_2_DWORDS));
	drv_xe_batch_emit(batch, sgvs2);
	drv_xe_batch_emit(batch, 0U);

	/*
	 * Steps an element once an instance when its binding's input rate is
	 * VK_VERTEX_INPUT_RATE_INSTANCE (instancing enable, step rate 1); every
	 * other element steps per vertex.
	 */
	for (index = 0U; index < elements; index++) {
		instanced = 0U;
		attribute = order[index];
		if (attribute != XE_GFX_NO_ATTRIBUTE)
			instanced = xe_state_binding_instanced(pipeline, pipeline->attributes[attribute].binding);
		drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_INSTANCING, XE2_VF_INSTANCING_DWORDS));
		drv_xe_batch_emit(batch, index | (instanced * XE2_VF_INSTANCING_ENABLE));
		drv_xe_batch_emit(batch, instanced);
	}

	/* Refuses a topology the draw path does not take (adjacency and patches). */
	topology = drv_xe_gfx_topology(pipeline);
	if (topology == 0U) {
		kern_logf("xe: vk: XXX unimplemented path: primitive topology %u\n", pipeline->topology);
		return ENOTSUP;
	}

	/* Draws the pipeline's topology. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_TOPOLOGY, XE2_VF_TOPOLOGY_DWORDS));
	drv_xe_batch_emit(batch, topology);

	/* Succeeded: the vertex fetcher is programmed. */
	return 0;
}

/*
 * Emits 3DSTATE_INDEX_BUFFER for the bound index buffer of an indexed draw.
 *
 * The buffer runs from the bound offset to its end.  Returns EINVAL for an
 * index buffer that is not bound, not bound to storage, or bound at an
 * offset past its end or not aligned to its index size, and ENOTSUP for an
 * index type the path does not take; the batch is then incomplete and
 * must not run.
 */
int
drv_xe_gfx_emit_index_buffer(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_draw_state *state,
	uint32_t mocs)
{
	struct xe_gfx_buffer *buffer;
	uint64_t offset;
	uint64_t va;
	uint32_t format;
	uint32_t index_bytes;

	/* Refuses an indexed draw with no index buffer bound. */
	buffer = state->index.buffer;
	offset = state->index.offset;
	if (buffer == NULL) {
		kern_logf("xe: vk: draw refused: an indexed draw with no index buffer bound\n");
		return EINVAL;
	}

	/* Picks the index format and size of the index type (one byte: VK_EXT_index_type_uint8). */
	if (state->index.type == VK_INDEX_TYPE_UINT8_EXT) {
		format = XE2_INDEX_BYTE;
		index_bytes = 1U;
	} else if (state->index.type == VK_INDEX_TYPE_UINT16) {
		format = XE2_INDEX_WORD;
		index_bytes = 2U;
	} else if (state->index.type == VK_INDEX_TYPE_UINT32) {
		format = XE2_INDEX_DWORD;
		index_bytes = 4U;
	} else {
		kern_logf("xe: vk: XXX unimplemented path: index type %u\n", state->index.type);
		return ENOTSUP;
	}

	/* Refuses an offset at or past the end of the buffer. */
	if (offset >= buffer->size)
		return EINVAL;

	/* Refuses an offset that does not start an index. */
	if ((offset % index_bytes) != 0U)
		return EINVAL;

	/* Resolves the bound range to its GPU address. */
	va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + offset);
	if (va == 0U)
		return EINVAL;

	/* Writes the MOCS, the index format and the L3 bypass disable; the address; the bytes up to the end of the buffer. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_INDEX_BUFFER, XE2_INDEX_BUFFER_DWORDS));
	drv_xe_batch_emit(batch, drv_xe_gfx_memory_mocs(buffer->memory, mocs) | (format << XE2_INDEX_FORMAT_SHIFT) | XE2_INDEX_BUFFER_L3_BYPASS_DISABLE);
	drv_xe_batch_emit(batch, (uint32_t)va);
	drv_xe_batch_emit(batch, (uint32_t)(va >> 32));
	drv_xe_batch_emit(batch, (uint32_t)(buffer->size - offset));

	/* Succeeded: the index buffer is programmed. */
	return 0;
}

/*
 * Returns a draw's vertex VUE entry size in 64-byte units of four 16-byte
 * slots: the vertex fetcher writes the attributes into the entry the vertex
 * kernel then overwrites with the header, the position and the varyings,
 * so it holds the larger of the two.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_vs.cpp
 * (urb_entry_size).
 */
uint32_t
drv_xe_gfx_vue_entry_size(
	const struct xe_gfx_kernels *kernels)
{
	uint32_t slots;

	/* The header and the position, then the vertex kernel's own varyings; or the attributes when there are more. */
	slots = 2U + kernels->vs_varyings;
	if (kernels->vs_input_count > slots)
		slots = kernels->vs_input_count;

	/* Succeeded: four slots to a unit. */
	return (slots + 3U) / 4U;
}

/*
 * Splits the URB past the push constants between the vertex and the
 * geometry stage.
 *
 * Each stage first gets the chunks its fewest entries take (64 vertex
 * entries, 2 geometry entries), and what the URB has left goes in
 * proportion to what each stage could still use, up to its most entries
 * (3832 vertex, 1548 geometry); the geometry stage takes what the vertex
 * stage's share leaves.  The stages lie one after the other after the 32
 * KiB of push constants, the vertex stage first.  An entry of fewer than
 * nine units is allocated in multiples of eight entries.  Entry sizes are
 * given in bytes and taken up to whole 64-byte units; gs_entry_bytes 0 is
 * a pipeline without a geometry stage.  Returns 0, EINVAL for an entry of
 * no or of an impossible size, or ENOSPC when the fewest entries do not
 * fit.
 *
 * The share is worked out in whole numbers: a stage's part of what is
 * left is its wants times what is left over what all want, rounded to the
 * nearest chunk (halves up), where Mesa rounds the same quotient in
 * single precision.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/common/intel_urb_config.c
 * (intel_get_urb_config).
 */
int
drv_xe_gfx_urb_split(
	uint32_t urb_kb,
	uint32_t vs_entry_bytes,
	uint32_t gs_entry_bytes,
	struct xe_gfx_urb *urb)
{
	uint64_t vs_bytes;
	uint64_t gs_bytes;
	uint32_t vs_size;
	uint32_t gs_size;
	uint32_t vs_granularity;
	uint32_t gs_granularity;
	uint32_t vs_min;
	uint32_t gs_min;
	uint32_t vs_chunks;
	uint32_t gs_chunks;
	uint32_t vs_wants;
	uint32_t gs_wants;
	uint32_t urb_chunks;
	uint32_t needs;
	uint32_t wants;
	uint32_t remaining;
	uint32_t share;
	uint32_t entries;

	/* An entry has a size; the largest the compilers make is 512 units. */
	vs_size = (vs_entry_bytes + XE_GFX_URB_UNIT_BYTES - 1U) / XE_GFX_URB_UNIT_BYTES;
	gs_size = (gs_entry_bytes + XE_GFX_URB_UNIT_BYTES - 1U) / XE_GFX_URB_UNIT_BYTES;
	if (vs_size == 0U || vs_size > XE_GFX_URB_MAX_ENTRY_UNITS || gs_size > XE_GFX_URB_MAX_ENTRY_UNITS)
		return EINVAL;
	vs_bytes = (uint64_t)vs_size * XE_GFX_URB_UNIT_BYTES;
	gs_bytes = (uint64_t)gs_size * XE_GFX_URB_UNIT_BYTES;

	/* The fewest entries each stage takes, in multiples of eight when an entry is small. */
	vs_granularity = 1U;
	if (vs_size < 9U)
		vs_granularity = 8U;
	gs_granularity = 1U;
	if (gs_size < 9U)
		gs_granularity = 8U;
	vs_min = (XE2_URB_VS_MIN_ENTRIES + vs_granularity - 1U) / vs_granularity * vs_granularity;
	gs_min = 0U;
	if (gs_size != 0U)
		gs_min = (XE2_URB_GS_MIN_ENTRIES + gs_granularity - 1U) / gs_granularity * gs_granularity;

	/* Gives each stage the chunks its fewest entries take, and notes how many more it could use. */
	urb_chunks = urb_kb / XE2_URB_CHUNK_KB;
	vs_chunks = (uint32_t)((vs_min * vs_bytes + XE_GFX_URB_CHUNK_BYTES - 1U) / XE_GFX_URB_CHUNK_BYTES);
	vs_wants = (uint32_t)((XE2_URB_VS_MAX_ENTRIES * vs_bytes + XE_GFX_URB_CHUNK_BYTES - 1U) / XE_GFX_URB_CHUNK_BYTES) - vs_chunks;
	gs_chunks = 0U;
	gs_wants = 0U;
	if (gs_size != 0U) {
		gs_chunks = (uint32_t)((gs_min * gs_bytes + XE_GFX_URB_CHUNK_BYTES - 1U) / XE_GFX_URB_CHUNK_BYTES);
		gs_wants = (uint32_t)((XE2_URB_GS_MAX_ENTRIES * gs_bytes + XE_GFX_URB_CHUNK_BYTES - 1U) / XE_GFX_URB_CHUNK_BYTES) - gs_chunks;
	}

	/* The fewest entries must fit past the push constants. */
	needs = XE2_URB_VS_START_CHUNK + vs_chunks + gs_chunks;
	if (needs > urb_chunks)
		return ENOSPC;

	/* Metes out what is left in proportion to the wants: the vertex stage's share, then all the rest to the geometry stage. */
	wants = vs_wants + gs_wants;
	remaining = urb_chunks - needs;
	if (remaining > wants)
		remaining = wants;
	if (remaining > 0U) {
		share = xe_state_round_share(vs_wants, remaining, wants);
		vs_chunks += share;
		remaining -= share;
		gs_chunks += remaining;
	}

	/* Counts the entries each stage's chunks hold, no more than it takes and in its multiples. */
	urb->vs.entries = 0U;
	urb->gs.entries = 0U;
	entries = (uint32_t)((uint64_t)vs_chunks * XE_GFX_URB_CHUNK_BYTES / vs_bytes);
	if (entries > XE2_URB_VS_MAX_ENTRIES)
		entries = XE2_URB_VS_MAX_ENTRIES;
	urb->vs.entries = entries / vs_granularity * vs_granularity;
	if (gs_size != 0U) {
		entries = (uint32_t)((uint64_t)gs_chunks * XE_GFX_URB_CHUNK_BYTES / gs_bytes);
		if (entries > XE2_URB_GS_MAX_ENTRIES)
			entries = XE2_URB_GS_MAX_ENTRIES;
		urb->gs.entries = entries / gs_granularity * gs_granularity;
	}
	if (urb->vs.entries < vs_min || urb->gs.entries < gs_min)
		return ENOSPC;

	/* Lays the stages out one after the other past the push constants; a stage with no entries starts at the first. */
	urb->vs.start = XE2_URB_VS_START_CHUNK;
	urb->vs.entry_size = vs_size;
	urb->gs.start = XE2_URB_VS_START_CHUNK;
	urb->gs.entry_size = 0U;
	if (gs_size != 0U) {
		urb->gs.start = XE2_URB_VS_START_CHUNK + vs_chunks;
		urb->gs.entry_size = gs_size;
	}

	/* Succeeded: the stages have their chunks. */
	return 0;
}

/*
 * Returns a stage's share of the chunks left: wants * remaining / total,
 * rounded to the nearest whole chunk, halves up.
 */
static uint32_t
xe_state_round_share(
	uint32_t wants,
	uint32_t remaining,
	uint32_t total)
{
	uint64_t product;

	/* Nothing wanted shares nothing. */
	if (total == 0U)
		return 0U;

	/* Rounds the quotient to the nearest in whole numbers. */
	product = (uint64_t)wants * remaining;
	return (uint32_t)((2U * product + total) / (2U * (uint64_t)total));
}

/*
 * Emits the 3DSTATE_URB_ALLOC command of one stage: its first chunk and
 * entry size, and its number of entries (zero for none).
 */
static void
xe_state_emit_urb_stage(
	struct xe_gfx_batch *batch,
	uint32_t opcode,
	const struct xe_gfx_urb_stage *stage)
{
	/* The command; the chunk it starts at (as every slice's) and the entry's size less one; the entries. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(opcode, XE2_URB_ALLOC_DWORDS));
	if (stage->entries == 0U) {
		drv_xe_batch_emit(batch, (stage->start << 10) | (stage->start << 21));
		drv_xe_batch_emit(batch, 0U);
		return;
	}
	drv_xe_batch_emit(batch, (stage->start << 10) | (stage->start << 21) | (stage->entry_size - 1U));
	drv_xe_batch_emit(batch, stage->entries | (stage->entries << 16));
}

/*
 * Emits the push constant and URB allocations.
 *
 * The push constant space goes 8 KiB to the vertex stage, 8 KiB to the
 * geometry stage when the draw has one, and 16 KiB to the pixel stage.  The
 * URB past the push constants is the vertex stage's and the geometry
 * stage's, as drv_xe_gfx_urb_split() splits it: entries of vs_entry_size
 * and gs_entry_size 64-byte units (the geometry stage's zero for none), as
 * many as fit in urb_kb (the GuC's figure, or XE_GFX_URB_FALLBACK_KB when
 * it gave none).  The hull and domain stages get none.  mocs is the MOCS of
 * the empty constant command a generation writes after the push constant
 * allocation (struct xe_vk_gen's constant_all_after_alloc); Xe2 does not use
 * it.  Returns ENOSPC when the fewest entries do not fit; nothing is emitted
 * then.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/common/intel_urb_config.c
 * (intel_get_urb_config).
 */
int
drv_xe_gfx_emit_urb(
	struct xe_gfx_batch *batch,
	uint32_t vs_entry_size,
	uint32_t gs_entry_size,
	uint32_t urb_kb,
	uint32_t mocs)
{
	struct xe_gfx_urb urb;
	struct xe_gfx_urb_stage none;
	uint32_t opcode;
	int error;

	/* Splits the URB past the push constants, sized by the GuC. */
	if (urb_kb == 0U)
		urb_kb = XE_GFX_URB_FALLBACK_KB;
	error = drv_xe_gfx_urb_split(urb_kb, vs_entry_size * XE_GFX_URB_UNIT_BYTES, gs_entry_size * XE_GFX_URB_UNIT_BYTES, &urb);
	if (error != 0)
		return error;

	/* Splits the push constant space between the stages. */
	xe_state_push_alloc(batch, gs_entry_size != 0U, mocs);

	/* Gives the vertex stage its URB past the push constants. */
	xe_state_emit_urb_stage(batch, XE2_CMD_URB_ALLOC_VS, &urb.vs);

	/* Gives the hull and domain stages no URB entries. */
	none.start = XE2_URB_VS_START_CHUNK;
	none.entries = 0U;
	none.entry_size = 0U;
	for (opcode = XE2_CMD_URB_ALLOC_HS; opcode < XE2_CMD_URB_ALLOC_GS; opcode++)
		xe_state_emit_urb_stage(batch, opcode, &none);

	/* Gives the geometry stage its chunks and entries, or none as the hull and domain stages. */
	xe_state_emit_urb_stage(batch, XE2_CMD_URB_ALLOC_GS, &urb.gs);

	/* Succeeded: the push constants and the URB are allocated. */
	return 0;
}

/*
 * Emits the 3DSTATE_CONSTANT_* commands of all five stages.
 *
 * The vertex, the geometry and the pixel stage each read their own push
 * data, as many registers as the kernel uses, from buffer 3, whose address
 * is a GPU address (buffer 0's alone may be relative to the dynamic state
 * base); a stage that reads nothing gets an empty command.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_draw.c
 * (cmd_buffer_emit_push_constant).
 */
void
drv_xe_gfx_emit_constants(
	struct xe_gfx_batch *batch,
	uint64_t vs_push_va,
	uint32_t vs_push_regs,
	uint64_t gs_push_va,
	uint32_t gs_push_regs,
	uint64_t ps_push_va,
	uint32_t ps_push_regs,
	uint32_t mocs)
{
	unsigned stage;
	unsigned index;
	uint32_t push_regs;
	uint64_t push_va;

	/* Emits one command for each stage. */
	for (stage = 0U; stage < 5U; stage++) {
		drv_xe_batch_emit(batch, XE2_3D_HEADER(xe_gfx_constant_opcodes[stage], XE2_CONSTANT_DWORDS) | (mocs << 8));

		/* The vertex stage (first), the geometry stage (fourth) and the pixel stage (last) read push data; the others none. */
		push_regs = 0U;
		push_va = 0U;
		if (stage == 0U) {
			push_regs = vs_push_regs;
			push_va = vs_push_va;
		} else if (stage == 3U) {
			push_regs = gs_push_regs;
			push_va = gs_push_va;
		} else if (stage == 4U) {
			push_regs = ps_push_regs;
			push_va = ps_push_va;
		}

		/*
		 * A stage with push data reads it from buffer 3; the read length
		 * counts 32-byte units, as many to each register as its bytes hold
		 * (two on Xe2, one on Gen12.5).
		 */
		if (push_regs != 0U) {
			drv_xe_batch_emit(batch, 0U);
			drv_xe_batch_emit(batch, (push_regs * (batch->gen->grf_bytes / XE_GFX_CONSTANT_UNIT_BYTES)) << 16);
			for (index = 3U; index < 9U; index++)
				drv_xe_batch_emit(batch, 0U);
			drv_xe_batch_emit(batch, (uint32_t)push_va);
			drv_xe_batch_emit(batch, (uint32_t)(push_va >> 32));
			continue;
		}

		/* Every other command reads nothing. */
		for (index = 1U; index < XE2_CONSTANT_DWORDS; index++)
			drv_xe_batch_emit(batch, 0U);
	}
}

/*
 * Emits the fixed functions a draw programs besides its kernels: the
 * pointers to the colour calculator, blend, viewport, scissor and coarse
 * pixel state in the slot's dynamic heap; the hull, tessellation and
 * domain stages off; the geometry stage, off unless the draw's kernels
 * have one; stream output only for rasterizer discard; one replica of each
 * primitive; the samples and the sample mask.
 */
void
drv_xe_gfx_emit_fixed(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_fixed *fixed)
{
	uint32_t samples;
	uint32_t sample_mask;
	uint32_t streamout;

	/* Points the pipeline at the dynamic state, the blend and colour calculator pointers marked valid. */
	drv_xe_batch_pointer(batch, XE2_CMD_CC_STATE_POINTERS, XE_GFX_DYN_COLOR_CALC | 1U);
	drv_xe_batch_pointer(batch, XE2_CMD_BLEND_STATE_POINTERS, XE_GFX_DYN_BLEND | 1U);
	drv_xe_batch_pointer(batch, XE2_CMD_VIEWPORT_STATE_POINTERS_CC, XE_GFX_DYN_CC_VIEWPORT);
	drv_xe_batch_pointer(batch, XE2_CMD_VIEWPORT_STATE_POINTERS_SF_CLIP, XE_GFX_DYN_SF_CLIP_VIEWPORT);
	drv_xe_batch_pointer(batch, XE2_CMD_SCISSOR_STATE_POINTERS, XE_GFX_DYN_SCISSOR);
	drv_xe_batch_pointer(batch, XE2_CMD_CPS_POINTERS, XE_GFX_DYN_CPS);

	/* Turns the stages the executor does not use off, and the geometry stage on or off as the draw has it. */
	drv_xe_batch_zero(batch, XE2_CMD_HS, batch->gen->hs_dwords);
	drv_xe_batch_zero(batch, XE2_CMD_TE, batch->gen->te_dwords);
	drv_xe_batch_zero(batch, XE2_CMD_DS, XE2_DS_DWORDS);
	drv_xe_gfx_emit_geometry_shader(batch, fixed->kernels);
	drv_xe_batch_zero(batch, XE2_CMD_PRIMITIVE_REPLICATION, XE2_PRIMITIVE_REPLICATION_DWORDS);

	/* Stops the primitives before the rasterizer when the pipeline discards them. */
	streamout = 0U;
	if (fixed->rasterizer_discard != 0U) {
		streamout = XE2_STREAMOUT_RENDERING_DISABLE;
	} else if (fixed->kernels != NULL && fixed->kernels->ps_has_uav != 0U) {
		/*
		 * While an occlusion query counts (ps_has_uav), the generation may
		 * need the stream output stage forced to pass the primitives on
		 * (Wa_18022508906).
		 */
		streamout = batch->gen->streamout_force_rendering;
	}
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_STREAMOUT, XE2_STREAMOUT_DWORDS));
	drv_xe_batch_emit(batch, streamout);
	drv_xe_batch_emit(batch, 0U);
	drv_xe_batch_emit(batch, 0U);
	drv_xe_batch_emit(batch, 0U);

	/* One sample, all of it covered, when the pipeline names none. */
	samples = fixed->samples;
	sample_mask = fixed->sample_mask;
	if (samples == 0U) {
		samples = 1U;
		sample_mask = 1U;
	}

	/* Programs the samples and the mask of the samples that are written. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_MULTISAMPLE, XE2_MULTISAMPLE_DWORDS));
	drv_xe_batch_emit(batch, drv_xe_gfx_samples_log2(samples) << XE2_MULTISAMPLE_COUNT_SHIFT);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SAMPLE_MASK, XE2_SAMPLE_MASK_DWORDS));
	drv_xe_batch_emit(batch, sample_mask & ((1U << samples) - 1U));
}

/*
 * Emits 3DSTATE_VS for the vertex kernel.
 *
 * The kernel runs at the generation's width (sixteen vertices to a thread
 * on Xe2, eight on Gen12.5), with statistics; it reads its attributes from
 * the URB in pairs from slot 0, after its URB handles and push data (the
 * binary's dispatch_grf_start), and samples through its own binding table.
 */
void
drv_xe_gfx_emit_vertex_shader(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_kernels *kernels)
{
	struct xe2_vertex_stage stage;
	uint32_t words[XE2_VS_DWORDS];

	/* Describes the kernel, its textures and its attributes. */
	kern_memset(&stage, 0, sizeof(stage));
	stage.kernel_offset = kernels->vs_offset;
	stage.samplers = kernels->vs_samplers;
	if (kernels->vs_samplers != 0U)
		stage.binding_entries = 1U + kernels->vs_samplers;
	stage.grf_start = kernels->vs_grf_start;
	stage.attributes = kernels->vs_input_count;
	stage.threads = XE_GFX_VS_THREADS;

	/* Packs the command and appends it. */
	batch->gen->pack_vertex_shader(words, &stage);
	drv_xe_batch_words(batch, words, XE2_VS_DWORDS);
}

/*
 * Emits 3DSTATE_GS: the geometry kernel when the draw has one (NULL kernels
 * or none: the stage off, an empty command).
 *
 * The kernel runs SIMD16, one input primitive to a channel (an invocation
 * of one, when it runs several times for each), with statistics.  Its
 * payload carries the input vertices' URB handles and, when it reads it,
 * the primitive's number, then its push data from the binary's
 * dispatch_grf_start; no vertex data is pushed (the URB read length is 0),
 * the kernel pulls every input through the handles.  The vertex count of
 * each thread's output is dynamic, written by the kernel at the start of
 * its output URB entry.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_gs).
 */
void
drv_xe_gfx_emit_geometry_shader(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_kernels *kernels)
{
	struct xe2_geometry_stage stage;
	uint32_t words[XE2_GS_DWORDS];

	/* A draw without a geometry kernel turns the stage off. */
	if (kernels == NULL || kernels->gs_code == NULL) {
		drv_xe_batch_zero(batch, XE2_CMD_GS, XE2_GS_DWORDS);
		return;
	}

	/* Describes the kernel and what it takes and gives. */
	kern_memset(&stage, 0, sizeof(stage));
	stage.kernel_offset = kernels->gs_offset;
	stage.vertices_in = kernels->gs_vertices_in;
	stage.grf_start = kernels->gs_grf_start;
	stage.topology = kernels->gs_output_topology;
	stage.vertex_hwords = kernels->gs_output_vertex_hwords;
	stage.control_hwords = kernels->gs_control_hwords;
	stage.control_format = kernels->gs_control_format;
	stage.invocations = kernels->gs_invocations;
	stage.primitive_id = kernels->gs_primitive_id;
	stage.threads = XE_GFX_GS_THREADS;

	/* Packs the command and appends it. */
	batch->gen->pack_geometry_shader(words, &stage);
	drv_xe_batch_words(batch, words, XE2_GS_DWORDS);
}

/*
 * Emits 3DSTATE_CLIP, SF and RASTER of an ordinary Vulkan pipeline.
 *
 * A last stage that writes the point size has the setup take the point
 * width from each vertex; any other draws its points one pixel wide.  The
 * clipper takes each primitive's layer from the VUE only when the last
 * stage writes it (a geometry kernel), else layer 0; the setup
 * dereferences the URB a primitive at a time when a geometry kernel is the
 * last stage.  The rasterizer fills, outlines or dots polygons as
 * the pipeline's polygon mode says, clips at the near and far planes
 * unless the depth is clamped (to the viewport's depth range, by
 * CC_VIEWPORT), and offsets the depth by the pipeline's depth bias, or the
 * one vkCmdSetDepthBias set for a pipeline that declares it dynamic.
 *
 * The clipper tests filled polygons against the viewport's sides, and leaves
 * out points and lines, which are drawn wherever their pixels are in the
 * viewport: a wide point is not dropped for a centre outside it.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_clip), genX_gfx_state.c (3DSTATE_SF, 3DSTATE_RASTER).
 */
void
drv_xe_gfx_emit_raster(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_kernels *kernels)
{
	const struct xe_gfx_pipeline *pipeline;
	const uint32_t *bias;
	uint32_t clip;
	uint32_t fill;
	uint32_t offset;
	uint32_t cull;
	uint32_t counter_clockwise;
	uint32_t point_width;
	uint32_t linear;
	uint32_t multisample;
	uint32_t zero_layer;
	uint32_t deref;
	uint32_t viewport_test;

	/* The clipper prepares the linear barycentrics when the pixel kernel reads them. */
	pipeline = state->pipeline;
	linear = 0U;
	if (kernels->ps_linear_barycentrics != 0U)
		linear = XE2_CLIP_NON_PERSPECTIVE_BARYCENTRIC;

	/* Forces render target array index 0 unless the last stage writes the layer (Vulkan: a layer not written is layer 0). */
	zero_layer = XE2_CLIP_FORCE_ZERO_RTA_INDEX;
	if (kernels->gs_writes_layer != 0U)
		zero_layer = 0U;

	/* The setup dereferences the URB a primitive at a time when a geometry kernel is the last stage, 32 entries at a time otherwise. */
	deref = 0U;
	if (kernels->gs_code != NULL)
		deref = XE2_SF_DEREF_PER_POLY;

	/* Points and lines are not tested against the viewport's sides: the setup draws the pixels inside it. */
	viewport_test = XE2_CLIP_VIEWPORT_XY_TEST;
	if (xe_state_points_or_lines(pipeline, kernels) != 0)
		viewport_test = 0U;

	/*
	 * Clips with statistics, early cull and 8-bit subpixel precision; the
	 * D3D API mode (z in [0, 1]), the viewport XY test, the guardband, and the
	 * linear barycentrics when asked; a fan's provoking vertex is the
	 * second of each triangle (Vulkan's first-vertex convention); point
	 * widths 0.125 .. 255.875 and the forced layer 0 (unless a stage writes
	 * the layer).
	 */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_CLIP, XE2_CLIP_DWORDS));
	drv_xe_batch_emit(batch, (1U << 10) | (1U << 18));
	drv_xe_batch_emit(batch,
			  (1U << 31) | (1U << 30) | viewport_test | (1U << 26) | linear |
			  (XE2_FAN_PROVOKING_SECOND << XE2_CLIP_FAN_PROVOKING_SHIFT));
	drv_xe_batch_emit(batch, (1U << 17) | (2047U << 6) | zero_layer);

	/* The point width comes from the vertices when the vertex kernel writes it, else it is 1.0 from state. */
	point_width = XE2_SF_POINT_WIDTH_ONE | XE2_SF_POINT_WIDTH_FROM_STATE;
	if (kernels->vs_point_size != 0U)
		point_width = XE2_SF_POINT_WIDTH_ONE;

	/*
	 * Sets up with the viewport transform, statistics and line width 1.0;
	 * the URB dereferenced 32 entries at a time; the point width, the AA
	 * line distance and the fan's provoking vertex as the clipper's.
	 */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SF, XE2_SF_DWORDS));
	drv_xe_batch_emit(batch, (1U << 1) | (1U << 10) | (128U << 12));
	drv_xe_batch_emit(batch, deref);
	drv_xe_batch_emit(batch, point_width | (1U << 14) | (XE2_FAN_PROVOKING_SECOND << XE2_SF_FAN_PROVOKING_SHIFT));

	/* Translates the pipeline's cull mode; front and back together cull both. */
	switch (pipeline->cull_mode) {
	case VK_CULL_MODE_NONE:
		cull = XE2_CULLMODE_NONE;
		break;
	case VK_CULL_MODE_FRONT_BIT:
		cull = XE2_CULLMODE_FRONT;
		break;
	case VK_CULL_MODE_BACK_BIT:
		cull = XE2_CULLMODE_BACK;
		break;
	default:
		cull = XE2_CULLMODE_BOTH;
		break;
	}

	/* A counter-clockwise front face sets the front winding bit. */
	counter_clockwise = 0U;
	if (pipeline->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE)
		counter_clockwise = 1U;

	/* A pipeline of several samples rasterizes on the sample pattern. */
	multisample = 0U;
	if (pipeline->samples > 1U)
		multisample = XE2_RASTER_DX_MULTISAMPLE_ENABLE;

	/* The near and far planes clip, unless the depth is clamped instead. */
	clip = XE2_RASTER_Z_FAR_CLIP | XE2_RASTER_Z_NEAR_CLIP;
	if (pipeline->depth_clamp != 0U)
		clip = 0U;

	/* Both faces are filled, outlined or dotted alike (VkPolygonMode is the fill mode). */
	fill = ((pipeline->polygon_mode & XE2_RASTER_FILL_MODE_MASK) << XE2_RASTER_FRONT_FILL_SHIFT) |
	    ((pipeline->polygon_mode & XE2_RASTER_FILL_MODE_MASK) << XE2_RASTER_BACK_FILL_SHIFT);

	/*
	 * The depth bias, on every fill mode, when the pipeline turns it on:
	 * the pipeline's values, or the dynamic ones (zero before any
	 * vkCmdSetDepthBias, which Vulkan leaves undefined).
	 */
	offset = 0U;
	bias = pipeline->depth_bias;
	if (pipeline->depth_bias_enable != 0U)
		offset = XE2_RASTER_DEPTH_OFFSET_ALL;
	if (pipeline->dynamic_depth_bias != 0)
		bias = state->depth_bias;

	/*
	 * Rasterizes with the clip tests, scissor, the fill modes, the depth
	 * offset, the cull mode, the winding, the DX10.1+ API mode and the
	 * samples; then the depth offset's constant, scale (the slope factor)
	 * and clamp.
	 */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_RASTER, XE2_RASTER_DWORDS));
	drv_xe_batch_emit(batch,
			  clip |
			  XE2_RASTER_SCISSOR_ENABLE |
			  fill |
			  offset |
			  (cull << XE2_RASTER_CULL_SHIFT) |
			  (counter_clockwise << XE2_RASTER_FRONT_CCW_SHIFT) |
			  XE2_RASTER_API_DX101 |
			  multisample);
	drv_xe_batch_emit(batch, bias[0]);
	drv_xe_batch_emit(batch, bias[2]);
	drv_xe_batch_emit(batch, bias[1]);
}

/*
 * Emits SBE, SBE_SWIZ, WM, PS and PS_EXTRA for the pixel kernel.
 *
 * Every varying the vertex kernel writes is read from VUE slot 2 on, and
 * fragment input n takes the slot the pipeline routed it from (the n-th
 * for a rectangle kernel).  The kernel is kernel 0, SIMD16, one polygon a
 * thread; its push data and then its setup data start at the binary's
 * dispatch_grf_start.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_sbe, emit_3dstate_wm, emit_3dstate_ps,
 * emit_3dstate_ps_extra) and src/intel/common/intel_genX_state_brw.h
 * (intel_set_ps_dispatch_state on version 20).
 */
void
drv_xe_gfx_emit_pixel_shader(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_kernels *kernels)
{
	struct xe2_pixel_stage stage;
	uint32_t words[XE2_PS_DWORDS];
	uint32_t index;
	uint32_t read_length;
	uint32_t inputs;
	uint32_t low;
	uint32_t high;
	uint32_t barycentrics;
	uint32_t statistics;
	uint32_t early;
	uint32_t extra;

	/* Reads the varyings in pairs of slots, at least one pair. */
	read_length = 1U;
	if (kernels->varyings != 0U)
		read_length = (kernels->varyings + 1U) / 2U;

	/* Counts the fragment inputs: the routed ones, or every varying of a rectangle. */
	inputs = kernels->varyings;
	if (kernels->ps_inputs_mapped != 0U)
		inputs = kernels->ps_input_count;

	/*
	 * Programs SBE: the read length and offset forced, the number of
	 * attributes, the swizzle, the point sprite's origin at the upper left
	 * (Vulkan's), the read length and the read offset of slot 2; the
	 * attributes the point sprite's coordinate replaces; the Flat inputs'
	 * constant interpolation; every attribute with all four components
	 * active.
	 */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SBE, XE2_SBE_DWORDS));
	drv_xe_batch_emit(batch,
			  XE2_SBE_FORCE_READ_LENGTH |
			  XE2_SBE_FORCE_READ_OFFSET |
			  (inputs << XE2_SBE_ATTRIBUTES_SHIFT) |
			  XE2_SBE_SWIZZLE_ENABLE |
			  (read_length << XE2_SBE_READ_LENGTH_SHIFT) |
			  (1U << XE2_SBE_READ_OFFSET_SHIFT) |
			  xe_state_primitive_id_override(kernels));
	drv_xe_batch_emit(batch, kernels->ps_point_sprite_mask);
	drv_xe_batch_emit(batch, kernels->ps_flat_mask);
	drv_xe_batch_emit(batch, 0xffffffffU);
	drv_xe_batch_emit(batch, 0xffffffffU);

	/* Programs SBE_SWIZ: the source slot of each fragment input, two inputs to a dword. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SBE_SWIZ, XE2_SBE_SWIZ_DWORDS));
	for (index = 0U; index < XE_GFX_MAX_VARYINGS; index += 2U) {
		low = xe_state_input_slot(kernels, inputs, index);
		high = xe_state_input_slot(kernels, inputs, index + 1U);
		drv_xe_batch_emit(batch, low | (high << 16));
	}

	/* Leaves the two swizzle control dwords at zero. */
	drv_xe_batch_emit(batch, 0U);
	drv_xe_batch_emit(batch, 0U);

	/* The perspective barycentrics always; the linear ones when the kernel interpolates without perspective. */
	barycentrics = XE2_WM_BARYCENTRIC_PERSPECTIVE_PIXEL;
	if (kernels->ps_linear_barycentrics != 0U)
		barycentrics |= XE2_WM_BARYCENTRIC_LINEAR_PIXEL;

	/* Counts the pixel statistics (an occlusion query's count) but for a rectangle of the executor's own. */
	statistics = XE2_WM_STATISTICS;
	if (kernels->ps_no_statistics != 0U)
		statistics = 0U;

	/*
	 * When depth and stencil are tested: before a shader of early tests,
	 * which then never runs for a fragment they fail; after a shader that
	 * writes memory, which runs for every fragment (Vulkan's late tests);
	 * else where the hardware chooses.
	 */
	early = 0U;
	if (kernels->ps_early_tests != 0U) {
		early = XE2_WM_EDSC_PREPS;
	} else if (kernels->ps_writes_memory != 0U) {
		early = XE2_WM_EDSC_PSEXEC;
	}

	/* Programs WM: the statistics, the tests, the barycentrics, line AA width 1.0 and the 64x64 walk. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_WM, XE2_WM_DWORDS));
	drv_xe_batch_emit(batch, statistics | early | barycentrics | XE2_WM_LINE_AA_WIDTH_1_0 | XE2_WM_WALK_64X64);

	/*
	 * Programs PS: kernel 0 with the vector mask, its textures and the
	 * binding table entries up to the last render target's, the threads of
	 * a dispatcher, and the first payload register.
	 */
	kern_memset(&stage, 0, sizeof(stage));
	stage.kernel_offset = kernels->ps_offset;
	stage.samplers = kernels->ps_samplers;
	stage.binding_entries = 1U + XE_SHADER_RT_BTI(XE_SHADER_MAX_COLOR_OUTPUTS - 1U);
	stage.grf_start = kernels->ps_grf_start;
	stage.threads_per_psd = XE_GFX_PS_THREADS_PER_PSD;
	stage.vector_mask = 1U;
	batch->gen->pack_pixel_shader(words, &stage, kernels->ps_push.regs);
	drv_xe_batch_words(batch, words, XE2_PS_DWORDS);

	/* Says whether the kernel discards, and what its payload and its writes carry. */
	extra = XE2_PS_EXTRA_VALID;
	if (kernels->ps_kills != 0U)
		extra |= XE2_PS_EXTRA_KILLS_PIXEL;
	if (kernels->ps_source_depth != 0U)
		extra |= XE2_PS_EXTRA_USES_SOURCE_DEPTH;
	if (kernels->ps_source_w != 0U)
		extra |= XE2_PS_EXTRA_USES_SOURCE_W;
	if (kernels->ps_coverage_mask != 0U)
		extra |= XE2_PS_EXTRA_COVERAGE_MASK_NORMAL;
	if (kernels->ps_computed_depth != 0U)
		extra |= XE2_PS_EXTRA_COMPUTED_DEPTH;
	if (kernels->ps_omask != 0U)
		extra |= XE2_PS_EXTRA_OMASK;

	/*
	 * A draw while an occlusion query is active declares a UAV, so the
	 * query counts each pixel once, as does a kernel that writes memory.
	 */
	if (kernels->ps_has_uav != 0U || kernels->ps_writes_memory != 0U)
		extra |= XE2_PS_EXTRA_HAS_UAV;

	/*
	 * The pixel kernel reads attributes: a generation may need it said
	 * (Gen12.5 Attribute Enable).
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
	 * lines 1630 to 1640 (3DSTATE_PS_EXTRA's attribute enable before
	 * version 20).
	 */
	if (inputs != 0U)
		extra |= batch->gen->ps_extra_attribute_enable;

	/* Programs PS_EXTRA. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PS_EXTRA, XE2_PS_EXTRA_DWORDS));
	drv_xe_batch_emit(batch, extra);
}

/*
 * Emits 3DSTATE_PS_BLEND for the pipeline's colour blend.
 *
 * It repeats what BLEND_STATE says of attachment 0, so the two stay
 * consistent: the render target is writeable.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (3DSTATE_PS_BLEND).
 */
void
drv_xe_gfx_emit_ps_blend(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_pipeline *pipeline)
{
	struct xe_gfx_blend equation;
	uint32_t word;

	/* Works out the hardware blend of attachment 0. */
	xe_blend_equation(pipeline, 0U, &equation);

	/* The render target is writeable; a blending one names its factors. */
	word = XE2_PS_BLEND_HAS_WRITEABLE_RT;
	if (pipeline->alpha_to_coverage != 0U)
		word |= XE2_PS_BLEND_ALPHA_TO_COVERAGE;
	if (equation.enable != 0U) {
		word |= XE2_PS_BLEND_ENABLE |
		    (equation.src_color << XE2_PS_BLEND_SRC_FACTOR_SHIFT) |
		    (equation.dst_color << XE2_PS_BLEND_DST_FACTOR_SHIFT) |
		    (equation.src_alpha << XE2_PS_BLEND_SRC_ALPHA_FACTOR_SHIFT) |
		    (equation.dst_alpha << XE2_PS_BLEND_DST_ALPHA_FACTOR_SHIFT);
	}

	/* An alpha that blends its own way says so. */
	if (equation.independent_alpha != 0U)
		word |= XE2_PS_BLEND_INDEPENDENT_ALPHA;

	/* Emits the command. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PS_BLEND, XE2_PS_BLEND_DWORDS));
	drv_xe_batch_emit(batch, word);
}

/*
 * Emits the depth and stencil tests, the depth and stencil buffers and the
 * post-sync write after them.
 *
 * Without a depth attachment the depth buffer is null and the test off; an
 * attachment without stencil has a null stencil buffer.  Both planes are
 * in Tile4.  The post-sync write after the depth state goes to the slot's
 * scratch quadword at scratch_va.  Returns EINVAL for a depth attachment
 * with no storage or in a format other than D32_SFLOAT, D32_SFLOAT_S8_UINT
 * and D16_UNORM.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_emit_depth_stencil.c
 * (isl_genX(emit_depth_stencil_hiz_s)) and src/intel/vulkan/genX_cmd_buffer.c
 * (the post-sync write after the depth state).
 */
int
drv_xe_gfx_emit_depth(
	struct xe_gfx_batch *batch,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_image *depth,
	uint64_t scratch_va,
	uint32_t mocs)
{
	const struct xe_gfx_pipeline *pipeline;
	struct xe2_depth_surface surface;
	uint32_t words[XE_VK_GEN_MAX_DEPTH_BUFFER_DWORDS];
	uint32_t depth_state;
	uint32_t stencil_masks;
	uint32_t stencil_references;
	uint32_t write_enable;
	uint32_t test_enable;
	int has_depth;
	int error;

	/* Packs the depth write, the depth test and its compare function when there is a depth buffer. */
	pipeline = state->pipeline;
	depth_state = 0U;
	stencil_masks = 0U;
	stencil_references = 0U;
	has_depth = 0;
	if (depth != NULL && depth->format != VK_FORMAT_S8_UINT)
		has_depth = 1;
	if (has_depth != 0) {
		write_enable = 0U;
		if (pipeline->depth_write != 0U)
			write_enable = 1U;
		test_enable = 0U;
		if (pipeline->depth_test != 0U)
			test_enable = 1U;
		depth_state = write_enable | (test_enable << 1) | (xe_gfx_compare_functions[pipeline->depth_compare & 7U] << 5);
	}

	/* Adds the stencil test when the depth attachment has stencil and the pipeline tests it. */
	if (depth != NULL && depth->stencil != 0U && pipeline->stencil_test != 0U)
		xe_state_stencil(state, &depth_state, &stencil_masks, &stencil_references);

	/* Programs the depth and stencil tests. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_WM_DEPTH_STENCIL, XE2_WM_DEPTH_STENCIL_DWORDS));
	drv_xe_batch_emit(batch, depth_state);
	drv_xe_batch_emit(batch, stencil_masks);
	drv_xe_batch_emit(batch, stencil_references);

	/* Describes the depth buffer, or a null one. */
	kern_memset(&surface, 0, sizeof(surface));
	surface.type = XE2_DEPTH_SURFTYPE_NULL;
	surface.format = XE2_DEPTH_FORMAT_D32_FLOAT;
	if (has_depth != 0) {
		error = xe_state_depth_surface(state, depth, 0, mocs, &surface);
		if (error != 0)
			return error;
	}
	batch->gen->pack_depth_surface(words, XE2_CMD_DEPTH_BUFFER, &surface);
	drv_xe_batch_words(batch, words, batch->gen->depth_buffer_dwords);

	/* Describes the stencil plane of an attachment with stencil, or a null one. */
	kern_memset(&surface, 0, sizeof(surface));
	surface.type = XE2_DEPTH_SURFTYPE_NULL;
	if (depth != NULL && depth->stencil != 0U) {
		error = xe_state_depth_surface(state, depth, 1, mocs, &surface);
		if (error != 0)
			return error;
	}
	batch->gen->pack_depth_surface(words, XE2_CMD_STENCIL_BUFFER, &surface);
	drv_xe_batch_words(batch, words, XE2_STENCIL_BUFFER_DWORDS);

	/* No hierarchical depth. */
	drv_xe_batch_zero(batch, XE2_CMD_HIER_DEPTH_BUFFER, XE2_HIER_DEPTH_BUFFER_DWORDS);

	/*
	 * No depth clear value: the generation takes it after the hierarchical
	 * depth buffer.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_emit_depth_stencil.c
	 * lines 300 to 310 and 445 to 455 (the clear parameters before version
	 * 20).
	 */
	if (batch->gen->clear_params != 0)
		drv_xe_batch_zero(batch, GEN125_CMD_CLEAR_PARAMS, GEN125_CLEAR_PARAMS_DWORDS);

	/* Makes a post-sync write after the depth state. */
	drv_xe_batch_pipe_control_write(batch, 0U, XE2_PIPE_CONTROL_WRITE_IMMEDIATE, scratch_va, 0U);

	/* Succeeded: the depth state is programmed. */
	return 0;
}

/*
 * Emits the end of one draw of a 3D batch: the stages' sampler and binding
 * table pointers, the drawing rectangle, the primitive and the closing
 * flush.
 *
 * The pixel pipeline is synced before the primitive, and every cache the
 * primitive wrote through is flushed after it.  A random-access primitive
 * reads its vertices through the index buffer programmed before it; an
 * indirect one loads its counts and firsts from its record when it runs:
 * the vertex (or index) count, the instance count, the first vertex (or
 * index), then for an indexed draw the vertex offset and the first
 * instance, for a draw the first instance and a base vertex of 0.  The
 * primitive's extended parameters are the base a vertex index starts from
 * (an indexed draw's vertex offset, a draw's first vertex), the first
 * instance, and zero (3DSTATE_VF_SGVS_2).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_draw.c
 * (genX(CmdDraw), genX(CmdDrawIndexed), load_indirect_parameters).
 */
void
drv_xe_gfx_emit_draw(
	struct xe_gfx_batch *batch,
	uint32_t width,
	uint32_t height,
	const struct xe_gfx_primitive *primitive)
{
	uint32_t header;
	uint32_t access;
	uint32_t base;

	/* Points the pixel and the vertex stage at their samplers and binding tables. */
	drv_xe_batch_pointer(batch, XE2_CMD_SAMPLER_STATE_POINTERS_PS, XE_GFX_DYN_SAMPLER);
	drv_xe_batch_pointer(batch, XE2_CMD_BINDING_TABLE_POINTERS_PS, XE_GFX_BINDING_TABLE);
	drv_xe_batch_pointer(batch, XE2_CMD_SAMPLER_STATE_POINTERS_VS, XE_GFX_DYN_VS_SAMPLER);
	drv_xe_batch_pointer(batch, XE2_CMD_BINDING_TABLE_POINTERS_VS, XE_GFX_VS_BINDING_TABLE);

	/* Limits drawing to the target. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_DRAWING_RECTANGLE, XE2_DRAWING_RECTANGLE_DWORDS));
	drv_xe_batch_emit(batch, 0U);
	drv_xe_batch_emit(batch, (width - 1U) | ((height - 1U) << 16));
	drv_xe_batch_emit(batch, 0U);

	/* Syncs the pixel pipeline before the primitive. */
	drv_xe_batch_pipe_control(batch,
				  0U,
				  XE2_PIPE_CONTROL_CS_STALL |
				  XE2_PIPE_CONTROL_STALL_AT_SCOREBOARD |
				  XE2_PIPE_CONTROL_DEPTH_STALL);

	/* An indexed draw fetches its vertices at random through the index buffer. */
	access = 0U;
	if (primitive->random_access != 0)
		access = XE2_3DPRIMITIVE_RANDOM;

	/* The base of gl_VertexIndex: the vertex offset of an indexed draw, the first vertex of another. */
	base = primitive->start_vertex;
	if (primitive->random_access != 0)
		base = (uint32_t)primitive->base_vertex;

	/* An indirect draw loads the primitive's registers from its record when it runs. */
	header = XE2_3D_HEADER(XE2_CMD_3DPRIMITIVE, XE2_3DPRIMITIVE_DWORDS) | XE2_3DPRIMITIVE_EXTENDED;
	if (primitive->indirect_va != 0U) {
		xe_state_load_register(batch, XE2_REG_3DPRIM_VERTEX_COUNT, primitive->indirect_va);
		xe_state_load_register(batch, XE2_REG_3DPRIM_INSTANCE_COUNT, primitive->indirect_va + 4U);
		xe_state_load_register(batch, XE2_REG_3DPRIM_START_VERTEX, primitive->indirect_va + 8U);
		if (primitive->random_access != 0) {
			xe_state_load_register(batch, XE2_REG_3DPRIM_BASE_VERTEX, primitive->indirect_va + 12U);
			xe_state_load_register(batch, XE2_REG_3DPRIM_START_INSTANCE, primitive->indirect_va + 16U);
			xe_state_load_register(batch, XE2_REG_3DPRIM_XP0, primitive->indirect_va + 12U);
		} else {
			xe_state_load_register(batch, XE2_REG_3DPRIM_START_INSTANCE, primitive->indirect_va + 12U);
			drv_xe_batch_emit(batch, XE2_MI_LOAD_REGISTER_IMM(1));
			drv_xe_batch_emit(batch, XE2_REG_3DPRIM_BASE_VERTEX);
			drv_xe_batch_emit(batch, 0U);
			xe_state_load_register(batch, XE2_REG_3DPRIM_XP0, primitive->indirect_va + 8U);
		}
		header |= XE2_3DPRIMITIVE_INDIRECT;
	}

	/*
	 * Draws the primitive: the topology and the vertex access; the
	 * vertices of an instance and the first of them; the instances and the
	 * first of them; the base vertex; the extended parameters.
	 */
	drv_xe_batch_emit(batch, header);
	drv_xe_batch_emit(batch, primitive->topology | access);
	drv_xe_batch_emit(batch, primitive->vertex_count);
	drv_xe_batch_emit(batch, primitive->start_vertex);
	drv_xe_batch_emit(batch, primitive->instance_count);
	drv_xe_batch_emit(batch, primitive->start_instance);
	drv_xe_batch_emit(batch, (uint32_t)primitive->base_vertex);
	drv_xe_batch_emit(batch, base);
	drv_xe_batch_emit(batch, primitive->start_instance);
	drv_xe_batch_emit(batch, 0U);

	/* Flushes what the primitive wrote. */
	drv_xe_gfx_emit_flush(batch);
}

/* Appends the flush of what a draw wrote: the render target, depth and data caches, with a stall. */
void
drv_xe_gfx_emit_flush(
	struct xe_gfx_batch *batch)
{
	/* Flushes and waits. */
	drv_xe_batch_pipe_control(batch,
				  0U,
				  XE2_PIPE_CONTROL_CS_STALL |
				  XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
				  XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
				  XE2_PIPE_CONTROL_DC_FLUSH |
				  XE2_PIPE_CONTROL_FLUSH_ENABLE);
}

/*
 * Appends the barrier between a render pass's writes and what reads them
 * next: the flush of the render target, depth and data caches, and the
 * invalidation of the texture, state and constant caches.
 */
void
drv_xe_gfx_emit_pass_barrier(
	struct xe_gfx_batch *batch)
{
	/* Flushes, invalidates and waits. */
	drv_xe_batch_pipe_control(batch,
				  0U,
				  XE2_PIPE_CONTROL_CS_STALL |
				  XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
				  XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
				  XE2_PIPE_CONTROL_DC_FLUSH |
				  XE2_PIPE_CONTROL_FLUSH_ENABLE |
				  XE2_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE |
				  XE2_PIPE_CONTROL_CONSTANT_CACHE_INVALIDATE);
}

/*
 * Returns the log2 of a sample count, as the multisample fields take it:
 * 0 for one sample (or none), 1 for two, 2 for four.
 */
uint32_t
drv_xe_gfx_samples_log2(
	uint32_t samples)
{
	/* Four samples. */
	if (samples >= 4U)
		return 2U;

	/* Two samples. */
	if (samples == 2U)
		return 1U;

	/* Succeeded: one sample. */
	return 0U;
}

/*
 * Writes the render targets: slot n's view at binding table entry
 * XE_SHADER_RT_BTI(n), and a null surface of the draw's extent for a slot
 * the subpass does not draw into (a fragment shader may still write that
 * location; the write goes nowhere).  A draw without a framebuffer (a
 * test's) writes `target` as slot 0.
 */
static int
xe_state_write_targets(
	uint8_t *slot,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_image *target,
	uint32_t mocs)
{
	const struct xe_gfx_view *view;
	const struct xe_gfx_image *image;
	struct xe_image_range range;
	uint32_t *table;
	uint32_t *rss;
	uint32_t color;
	uint32_t offset;
	uint64_t va;
	int error;

	/* Every colour location a fragment shader may write. */
	table = (uint32_t *)(void *)(slot + XE_GFX_SURFACE_HEAP + XE_GFX_BINDING_TABLE);
	for (color = 0U; color < XE_SHADER_MAX_COLOR_OUTPUTS; color++) {
		/* The location's surface state and its binding table entry. */
		offset = XE_GFX_RSS_TARGET;
		if (color != 0U)
			offset = XE_GFX_RSS_EXTRA_TARGET + (color - 1U) * XE_GFX_RSS_BYTES;
		table[XE_SHADER_RT_BTI(color)] = offset;
		rss = (uint32_t *)(void *)(slot + XE_GFX_SURFACE_HEAP + offset);

		/* The location's view, or for a test's state the given target as location 0. */
		view = xe_state_target_view(state, color);
		image = NULL;
		if (view != NULL) {
			image = view->image;
		} else if (color == 0U && state->framebuffer == NULL) {
			image = target;
		}

		/* An image's level and layers, written as a render target. */
		if (image != NULL) {
			xe_state_target_range(state, color, &range);
			va = drv_xe_gfx_memory_va(image->memory, image->offset);
			error = drv_xe_gfx_image_surface_write(rss, image, va, &range, drv_xe_gfx_memory_mocs(image->memory, mocs));
			if (error != 0)
				return error;
			continue;
		}

		/* A null target of the draw's extent: the given target's, or the framebuffer's for a pass without attachments. */
		if (target != NULL) {
			drv_xe_gfx_null_surface_write(rss, target->width, target->height);
		} else {
			drv_xe_gfx_null_surface_write(rss, state->framebuffer->width, state->framebuffer->height);
		}
	}

	/* Succeeded: every render target is described. */
	return 0;
}

/*
 * Finds what render target `slot` of the draw writes: the level and the
 * layer (a 3D image's slice) its colour attachment view starts at; level 0
 * of layer 0 when the draw has no framebuffer (a test's state).
 */
static void
xe_state_target_range(
	const struct xe_gfx_draw_state *state,
	uint32_t slot,
	struct xe_image_range *range)
{
	const struct xe_gfx_view *view;

	/* One level and one layer, of a render target. */
	kern_memset(range, 0, sizeof(*range));
	range->view_type = VK_IMAGE_VIEW_TYPE_2D;
	range->level_count = 1U;
	range->layer_count = 1U;
	range->render_target = 1;

	/* The colour attachment view names the level, the layer and how many layers a draw may reach. */
	view = xe_state_target_view(state, slot);
	if (view == NULL)
		return;
	range->base_level = view->base_level;
	range->base_layer = view->base_layer;
	range->format = drv_xe_gfx_view_format(view);

	/*
	 * A view of several layers is a layered target: the render target
	 * view extent covers them.  A 3D image's view keeps its one slice.
	 */
	if (view->layer_count > 1U && view->image != NULL && view->image->type != VK_IMAGE_TYPE_3D)
		range->layer_count = view->layer_count;
}

/* Finds the view colour slot `slot` of the draw's subpass draws into; NULL for none. */
static const struct xe_gfx_view *
xe_state_target_view(
	const struct xe_gfx_draw_state *state,
	uint32_t slot)
{
	uint32_t attachment;

	/* A draw without a framebuffer (a test's) has none. */
	if (state->framebuffer == NULL || state->pass == NULL)
		return NULL;

	/* The slot's attachment, when the framebuffer has a view for it. */
	attachment = drv_xe_gfx_pass_color(state->pass, slot);
	if (attachment >= state->framebuffer->view_count)
		return NULL;

	/* Succeeded: the view, or NULL for an attachment without one. */
	return state->framebuffer->views[attachment];
}

/*
 * Fills where one kernel's textures go: the pixel kernel's binding table,
 * surface states, samplers and border colours, or the vertex kernel's.
 */
static void
xe_state_textures(
	struct xe_gfx_textures *textures,
	uint32_t count,
	const uint32_t *sets,
	const uint32_t *bindings,
	const uint32_t *elements,
	int vertex)
{
	/* The kernel's textures. */
	textures->count = count;
	textures->sets = sets;
	textures->bindings = bindings;
	textures->elements = elements;

	/* The vertex kernel's places. */
	if (vertex != 0) {
		textures->binding_table = XE_GFX_VS_BINDING_TABLE;
		textures->rss = XE_GFX_VS_RSS_TEXTURE;
		textures->sampler = XE_GFX_DYN_VS_SAMPLER;
		textures->border = XE_GFX_DYN_VS_BORDER;
		textures->stage = "vertex";
		return;
	}

	/* The pixel kernel's places. */
	textures->binding_table = XE_GFX_BINDING_TABLE;
	textures->rss = XE_GFX_RSS_TEXTURE;
	textures->sampler = XE_GFX_DYN_SAMPLER;
	textures->border = XE_GFX_DYN_BORDER;
	textures->stage = "fragment";
}

/*
 * Describes the depth plane (stencil zero) or the stencil plane of a depth
 * attachment for 3DSTATE_DEPTH_BUFFER or 3DSTATE_STENCIL_BUFFER: 2D, the
 * format, writable (the tests decide what is written), the plane's pitch
 * and address, the extent, the layers the pass's depth view writes, and
 * the rows from layer to layer (0 for one layer).  Returns EINVAL for a
 * plane with no storage or a depth format the buffer cannot hold.
 */
static int
xe_state_depth_surface(
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_image *image,
	int stencil,
	uint32_t mocs,
	struct xe2_depth_surface *surface)
{
	uint32_t layer;
	uint32_t layers;
	uint64_t va;

	/* The depth plane's format, its address, pitch and rows. */
	kern_memset(surface, 0, sizeof(*surface));
	if (stencil == 0) {
		/* Refuses a format the depth buffer cannot hold. */
		if (image->format == VK_FORMAT_D32_SFLOAT || image->format == VK_FORMAT_D32_SFLOAT_S8_UINT) {
			surface->format = XE2_DEPTH_FORMAT_D32_FLOAT;
		} else if (image->format == VK_FORMAT_D16_UNORM) {
			surface->format = XE2_DEPTH_FORMAT_D16_UNORM;
		} else {
			return EINVAL;
		}
		va = drv_xe_gfx_memory_va(image->memory, image->offset);
		surface->pitch = image->pitch;
		surface->qpitch = image->slice_rows;
	} else {
		/* The stencil plane's address, pitch and rows. */
		va = drv_xe_gfx_memory_va(image->memory, image->offset + image->stencil_offset);
		surface->pitch = image->stencil_pitch;
		surface->qpitch = image->stencil_slice_rows;
	}

	/* Refuses a plane with no storage. */
	if (va == 0U)
		return EINVAL;

	/* The layers the pass's depth view writes: the first, and the count less one. */
	xe_state_depth_layers(state, &layer, &layers);

	/* The rest of the plane. */
	surface->type = XE2_DEPTH_SURFTYPE_2D;
	surface->write = 1U;
	surface->address = va;
	surface->width = image->width;
	surface->height = image->height;
	surface->min_array_element = layer;
	surface->depth = layers - 1U;
	surface->mocs = drv_xe_gfx_memory_mocs(image->memory, mocs);

	/* A multisampled plane is in Tile64, its samples interleaved. */
	if (image->samples > 1U)
		surface->tile64 = 1U;

	/* Succeeded: the plane is described. */
	return 0;
}

/*
 * Splits the 32 KiB of push constants between the stages: 8 KiB to the
 * vertex stage, none to the hull and domain stages, 8 KiB from 8 KiB to
 * the geometry stage when the draw has one (none otherwise), and 16 KiB to
 * the pixel stage from 16 KiB.  mocs is the MOCS of the empty constant
 * command a generation writes after the allocation.
 */
static void
xe_state_push_alloc(
	struct xe_gfx_batch *batch,
	int geometry,
	uint32_t mocs)
{
	uint32_t opcode;

	/* Gives the vertex stage the first 8 KiB of the push constant space. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PUSH_CONSTANT_ALLOC_VS, XE2_PUSH_CONSTANT_ALLOC_DWORDS));
	drv_xe_batch_emit(batch, XE_GFX_PUSH_ALLOC_VS_KB);

	/* Gives the hull and domain stages none. */
	for (opcode = XE2_CMD_PUSH_CONSTANT_ALLOC_HS; opcode < XE2_CMD_PUSH_CONSTANT_ALLOC_GS; opcode++)
		drv_xe_batch_zero(batch, opcode, XE2_PUSH_CONSTANT_ALLOC_DWORDS);

	/* Gives the geometry stage the 8 KiB after the vertex stage's, or none. */
	if (geometry != 0) {
		drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PUSH_CONSTANT_ALLOC_GS, XE2_PUSH_CONSTANT_ALLOC_DWORDS));
		drv_xe_batch_emit(batch, (XE_GFX_PUSH_ALLOC_VS_KB << 16) | XE_GFX_PUSH_ALLOC_GS_KB);
	} else {
		drv_xe_batch_zero(batch, XE2_CMD_PUSH_CONSTANT_ALLOC_GS, XE2_PUSH_CONSTANT_ALLOC_DWORDS);
	}

	/* Gives the pixel stage the last 16 KiB. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PUSH_CONSTANT_ALLOC_PS, XE2_PUSH_CONSTANT_ALLOC_DWORDS));
	drv_xe_batch_emit(batch, ((XE_GFX_PUSH_ALLOC_VS_KB + XE_GFX_PUSH_ALLOC_GS_KB) << 16) | XE_GFX_PUSH_ALLOC_PS_KB);

	/*
	 * Gives all five stages an empty constant command right after, with
	 * nothing between the two, where the generation needs one
	 * (Wa_18022330953).
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_draw.c
	 * lines 88 to 106 (an empty constant command for all five stages right
	 * after the pixel stage's push constant allocation).
	 */
	if (batch->gen->constant_all_after_alloc != 0) {
		drv_xe_batch_emit(batch, XE2_3D_HEADER(GEN125_CMD_CONSTANT_ALL, GEN125_CONSTANT_ALL_DWORDS) | GEN125_CONSTANT_ALL_UPDATE_ALL);
		drv_xe_batch_emit(batch, mocs);
	}
}

/* Emits an MI_LOAD_REGISTER_MEM of one register from a word at a GPU address. */
static void
xe_state_load_register(
	struct xe_gfx_batch *batch,
	uint32_t reg,
	uint64_t address)
{
	/* The command, the register and the address's two words. */
	drv_xe_batch_emit(batch, XE2_MI_LOAD_REGISTER_MEM);
	drv_xe_batch_emit(batch, reg);
	drv_xe_batch_emit(batch, (uint32_t)address);
	drv_xe_batch_emit(batch, (uint32_t)(address >> 32));
}

/*
 * Chooses the viewport and the scissor of a draw: the pipeline's own, or
 * the ones the command buffer set for a pipeline that declares them
 * dynamic; EINVAL when dynamic state was never set.
 */
static int
xe_state_viewport_source(
	const struct xe_gfx_draw_state *state,
	const uint32_t **viewport,
	const VkRect2D **scissor)
{
	const struct xe_gfx_pipeline *pipeline;

	/* Starts from the pipeline's own viewport and scissor. */
	pipeline = state->pipeline;
	*viewport = pipeline->viewport;
	*scissor = &pipeline->scissor;

	/* A dynamic viewport is the one vkCmdSetViewport recorded. */
	if (pipeline->dynamic_viewport != 0) {
		/* Refuses a draw that comes before any vkCmdSetViewport. */
		if (state->viewport_set == 0) {
			kern_logf("xe: vk: draw refused: the pipeline's viewport is dynamic and no viewport was set\n");
			return EINVAL;
		}

		/* Publishes the viewport set by the recorded dynamic command. */
		*viewport = state->viewport;
	}

	/* A dynamic scissor is the one vkCmdSetScissor recorded. */
	if (pipeline->dynamic_scissor != 0) {
		/* Refuses a draw that comes before any vkCmdSetScissor. */
		if (state->scissor_set == 0) {
			kern_logf("xe: vk: draw refused: the pipeline's scissor is dynamic and no scissor was set\n");
			return EINVAL;
		}

		/* Publishes the scissor set by the recorded dynamic command. */
		*scissor = &state->scissor;
	}

	/* Succeeded: the draw has its viewport and its scissor. */
	return 0;
}

/*
 * Writes the viewports and the scissor of a draw.
 *
 * The viewport is x, y, width, height, minDepth and maxDepth as float bits.
 * A negative height (VK_KHR_maintenance1) flips y: the transform takes it
 * as it is, and the viewport's rectangle runs from y + height to y.
 * XXX: the guardband is the viewport itself ([-1, 1] in NDC): correct, and
 * every primitive that leaves the viewport is clipped rather than trivially
 * accepted.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (YMinViewPort, YMaxViewPort).
 */
static void
xe_state_write_viewport(
	uint32_t *dynamic,
	const uint32_t *viewport,
	const VkRect2D *scissor)
{
	uint32_t *words;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t half_width;
	uint32_t half_height;
	uint32_t right_edge;
	uint32_t top_edge;
	uint32_t bottom_edge;
	uint32_t near;
	uint32_t far;

	/*
	 * Gives CC_VIEWPORT the depth range, its lower end first (Vulkan
	 * allows minDepth above maxDepth): the depth every pixel is clamped
	 * to, which with the clip tests off is a pipeline's depth clamp.  The
	 * depths are in [0, 1], whose float bits order as the floats do.
	 */
	near = viewport[4];
	far = viewport[5];
	if (far < near) {
		near = viewport[5];
		far = viewport[4];
	}
	dynamic[XE_GFX_DYN_CC_VIEWPORT / 4U] = near;
	dynamic[XE_GFX_DYN_CC_VIEWPORT / 4U + 1U] = far;

	/* Takes the viewport rectangle and its half extent. */
	x = viewport[0];
	y = viewport[1];
	width = viewport[2];
	height = viewport[3];
	half_width = drv_xe_float_half(width);
	half_height = drv_xe_float_half(height);

	/* Finds the far edges of the viewport, one pixel short of x + width and y + height. */
	right_edge = drv_xe_float_add(x, width);
	right_edge = drv_xe_float_sub(right_edge, XE_VK_FLOAT_ONE);
	top_edge = y;
	bottom_edge = drv_xe_float_add(y, height);
	bottom_edge = drv_xe_float_sub(bottom_edge, XE_VK_FLOAT_ONE);

	/* A negative height (its sign bit) runs up from y: the rectangle is y + height to one pixel short of y. */
	if ((height & XE_VK_FLOAT_SIGN) != 0U) {
		top_edge = drv_xe_float_add(y, height);
		bottom_edge = drv_xe_float_sub(y, XE_VK_FLOAT_ONE);
	}

	/*
	 * Fills SF_CLIP_VIEWPORT: the transform m00 m11 m22 m30 m31 m32, two
	 * reserved words, the guardband x- x+ y- y+ and the viewport x- x+ y- y+.
	 */
	words = &dynamic[XE_GFX_DYN_SF_CLIP_VIEWPORT / 4U];
	words[0] = half_width;
	words[1] = half_height;
	words[2] = drv_xe_float_sub(viewport[5], viewport[4]);
	words[3] = drv_xe_float_add(x, half_width);
	words[4] = drv_xe_float_add(y, half_height);
	words[5] = viewport[4];
	xe_state_guardband(x, width, &words[8], &words[9]);
	xe_state_guardband(y, height, &words[10], &words[11]);
	words[12] = x;
	words[13] = right_edge;
	words[14] = top_edge;
	words[15] = bottom_edge;

	/* Fills SCISSOR_RECT with the inclusive corners of the scissor. */
	words = &dynamic[XE_GFX_DYN_SCISSOR / 4U];
	words[0] = ((uint32_t)scissor->offset.x & 0xffffU) |
	    (((uint32_t)scissor->offset.y & 0xffffU) << 16);
	words[1] = (((uint32_t)scissor->offset.x + scissor->extent.width - 1U) & 0xffffU) |
	    ((((uint32_t)scissor->offset.y + scissor->extent.height - 1U) & 0xffffU) << 16);
}

/*
 * Gives the guardband along one axis of a viewport (its origin and its
 * extent, float bits; the extent may be negative) in normalized device
 * coordinates: 16384 pixels either side of the middle of the screen area
 * from 0 to the viewport's far edge, as wide as the rasterizer takes, so
 * that the clipper only cuts what lies past it and leaves a primitive that
 * merely leaves the viewport whole (the scissor and the drawing rectangle
 * keep it in).  Pixel positions are taken whole (rounded), and the
 * guardband is a little narrower than the rasterizer's for that.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/common/intel_guardband.h
 * (intel_calculate_guardband_size).
 */
static void
xe_state_guardband(
	uint32_t origin,
	uint32_t extent,
	uint32_t *low,
	uint32_t *high)
{
	int64_t start;
	int64_t end;
	int64_t first;
	int64_t last;
	int64_t centre;
	int64_t span;
	int64_t magnitude;
	int64_t edges[2];
	uint32_t bits[2];
	uint32_t index;

	/* The viewport's edges in whole pixels; an empty one has an empty guardband. */
	start = drv_xe_float_to_fixed(origin, 0U, -32768, 32767);
	end = start + drv_xe_float_to_fixed(extent, 0U, -32768, 32767);
	if (end == start) {
		*low = 0U;
		*high = 0U;
		return;
	}

	/* The screen area from 0 to the viewport's edges, and its middle, in half pixels. */
	first = 0;
	last = 0;
	if (start < first)
		first = start;
	if (end < first)
		first = end;
	if (start > last)
		last = start;
	if (end > last)
		last = end;
	centre = first + last;

	/* The guardband's edges, in half pixels, and in device coordinates: (edge - viewport middle) / half the extent. */
	edges[0] = centre - 2 * XE_GFX_GUARDBAND_PIXELS;
	edges[1] = centre + 2 * XE_GFX_GUARDBAND_PIXELS;
	span = end - start;
	magnitude = span;
	if (magnitude < 0)
		magnitude = -magnitude;
	for (index = 0U; index < 2U; index++) {
		/* The quotient's size, then its sign: the edge's against the extent's. */
		edges[index] -= start + end;
		if (edges[index] < 0) {
			bits[index] = drv_xe_float_ratio((uint32_t)-edges[index], (uint32_t)magnitude) ^ XE_VK_FLOAT_SIGN;
		} else {
			bits[index] = drv_xe_float_ratio((uint32_t)edges[index], (uint32_t)magnitude);
		}
		if (span < 0)
			bits[index] ^= XE_VK_FLOAT_SIGN;
		if ((bits[index] & ~XE_VK_FLOAT_SIGN) == 0U)
			bits[index] = 0U;
	}

	/* Succeeded: the lower edge first (a negative extent flips them). */
	*low = bits[0];
	*high = bits[1];
	if (span < 0) {
		*low = bits[1];
		*high = bits[0];
	}
}

/*
 * Writes BLEND_STATE with an entry for each colour attachment and the blend
 * constants of COLOR_CALC_STATE.
 *
 * Every entry clamps before and after blending to the render target's
 * format; each entry blends as the pipeline says for its attachment and
 * leaves the components the pipeline masks unwritten.  The blend constants
 * are the pipeline's, or the ones the command buffer set when the pipeline
 * declares them dynamic (zero until one is set, which Vulkan leaves
 * undefined).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (BLEND_STATE).
 */
static void
xe_state_write_blend(
	uint32_t *dynamic,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_image *target)
{
	const struct xe_gfx_pipeline *pipeline;
	struct xe_gfx_blend equation;
	const uint32_t *constants;
	uint32_t *words;
	uint32_t index;
	uint32_t slot;
	uint32_t disable;
	int integer;
	int takes_logic;
	uint32_t format;

	/*
	 * Fills BLEND_STATE: alpha to coverage and to one, then an entry and
	 * its clamps for every render target, each by its own attachment's
	 * equation, except that an integer target does not blend; the alpha
	 * blends independently when any target's does.
	 */
	pipeline = state->pipeline;
	words = &dynamic[XE_GFX_DYN_BLEND / 4U];
	words[0] = 0U;
	if (pipeline->alpha_to_coverage != 0U)
		words[0] |= XE2_BLEND_ALPHA_TO_COVERAGE;
	if (pipeline->alpha_to_one != 0U)
		words[0] |= XE2_BLEND_ALPHA_TO_ONE;
	for (slot = 0U; slot < XE_SHADER_MAX_COLOR_OUTPUTS; slot++) {
		/* The slot's own write mask and equation. */
		disable = pipeline->color_write_disable;
		if (slot != 0U)
			disable = pipeline->extra_write_disable[slot - 1U];
		xe_blend_equation(pipeline, slot, &equation);

		/* An integer target never blends. */
		integer = xe_state_target_integer(state, slot);
		if (integer != 0)
			equation.enable = 0U;
		words[1U + 2U * slot] = xe_blend_write_disables(disable);
		if (equation.enable != 0U) {
			words[1U + 2U * slot] |= xe_blend_entry(&equation);
			if (equation.independent_alpha != 0U)
				words[0] |= XE2_BLEND_INDEPENDENT_ALPHA;
		}
		words[2U + 2U * slot] = 1U | (1U << 1) | (XE2_COLORCLAMP_RTFORMAT << 2);

		/*
		 * The logic operation, on every target that takes one whether it
		 * blends or not, an integer one too; a float or an sRGB target
		 * passes the colour through (Vulkan, VkLogicOp).
		 */
		if (pipeline->logic_op_enable != 0U) {
			/* Resolves this attachment's format before selecting its logic operation. */
			format = xe_state_target_format(state, slot, target);
			takes_logic = xe_state_format_takes_logic_op(format);
			if (takes_logic != 0) {
				words[2U + 2U * slot] |= XE2_BLEND_LOGIC_OP_ENABLE |
							 (xe_blend_logic_op(pipeline->logic_op) << XE2_BLEND_LOGIC_OP_FUNCTION_SHIFT);
			}
		}
	}

	/* Takes the pipeline's blend constants, or the dynamic ones vkCmdSetBlendConstants set. */
	constants = pipeline->blend_constants;
	if (pipeline->dynamic_blend_constants != 0) {
		/* Names a draw before any vkCmdSetBlendConstants, whose constants Vulkan leaves undefined: it reads zeros. */
		if (state->blend_constants_set == 0) {
			static int blend_warned;

			if (!blend_warned) {
				blend_warned = 1;
				kern_logf("xe: vk: the pipeline's blend constants are dynamic and none were set; the draw blends with zeros\n");
			}
		}
		constants = state->blend_constants;
	}

	/* Gives COLOR_CALC_STATE the blend constants a constant factor reads. */
	words = &dynamic[XE_GFX_DYN_COLOR_CALC / 4U];
	for (index = 0U; index < 4U; index++)
		words[XE2_CC_BLEND_CONSTANT_DWORD + index] = constants[index];
}

/* Packs a blending BLEND_STATE_ENTRY's factors and functions (dword 0, without the write disables). */
static uint32_t
xe_blend_entry(
	const struct xe_gfx_blend *equation)
{
	/* Succeeded: the enable, the colour's factors and function, the alpha's. */
	return XE2_BLEND_ENABLE |
	       (equation->src_color << XE2_BLEND_SRC_FACTOR_SHIFT) |
	       (equation->dst_color << XE2_BLEND_DST_FACTOR_SHIFT) |
	       (equation->color_function << XE2_BLEND_COLOR_FUNCTION_SHIFT) |
	       (equation->src_alpha << XE2_BLEND_SRC_ALPHA_FACTOR_SHIFT) |
	       (equation->dst_alpha << XE2_BLEND_DST_ALPHA_FACTOR_SHIFT) |
	       (equation->alpha_function << XE2_BLEND_ALPHA_FUNCTION_SHIFT);
}

/*
 * Gives the Vulkan blend of colour slot `slot`: attachment 0's own; for the
 * others their own when the pipeline's blend state gave each one, else
 * attachment 0's (a pipeline filled by hand), not blending where the slot
 * is marked off.
 */
static void
xe_blend_attachment(
	const struct xe_gfx_pipeline *pipeline,
	uint32_t slot,
	struct xe_gfx_attachment_blend *blend)
{
	/* A slot with its own equation. */
	if (slot != 0U && pipeline->extra_blend_own != 0U) {
		*blend = pipeline->extra_blend[slot - 1U];
		return;
	}

	/* Attachment 0's. */
	blend->enable = pipeline->blend_enable;
	blend->src_color = pipeline->blend_src_color;
	blend->dst_color = pipeline->blend_dst_color;
	blend->color_op = pipeline->blend_color_op;
	blend->src_alpha = pipeline->blend_src_alpha;
	blend->dst_alpha = pipeline->blend_dst_alpha;
	blend->alpha_op = pipeline->blend_alpha_op;

	/* Succeeded: another slot that does not blend while attachment 0 does is off. */
	if (slot != 0U && pipeline->extra_blend_off[slot - 1U] != 0U)
		blend->enable = 0U;
}

/*
 * Works out the hardware blend of colour slot `slot`: MIN and MAX use no
 * factors, so theirs are ONE (the hardware applies the factors whatever
 * the function), and the alpha blends independently when its factors or
 * its function differ from the colour's.  An equation that reads a second
 * colour source is not blended unless the fragment kernel writes one.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (BLEND_STATE).
 */
static void
xe_blend_equation(
	const struct xe_gfx_pipeline *pipeline,
	uint32_t slot,
	struct xe_gfx_blend *equation)
{
	struct xe_gfx_attachment_blend blend;
	int second;

	/* Starts with blending off, which is all a slot without blending, or a pipeline with a logic operation, asks for. */
	kern_memset(equation, 0, sizeof(*equation));
	xe_blend_attachment(pipeline, slot, &blend);
	if (blend.enable == 0U || pipeline->logic_op_enable != 0U)
		return;

	/* Translates the colour's factors and function. */
	equation->color_function = xe_blend_function(blend.color_op);
	equation->src_color = xe_blend_factor(blend.src_color);
	equation->dst_color = xe_blend_factor(blend.dst_color);

	/* MIN and MAX of the colour take ONE, so the factors leave the values as they are. */
	if (blend.color_op == VK_BLEND_OP_MIN || blend.color_op == VK_BLEND_OP_MAX) {
		equation->src_color = XE2_BLENDFACTOR_ONE;
		equation->dst_color = XE2_BLENDFACTOR_ONE;
	}

	/* Translates the alpha's factors and function. */
	equation->alpha_function = xe_blend_function(blend.alpha_op);
	equation->src_alpha = xe_blend_factor(blend.src_alpha);
	equation->dst_alpha = xe_blend_factor(blend.dst_alpha);

	/* MIN and MAX of the alpha take ONE the same way. */
	if (blend.alpha_op == VK_BLEND_OP_MIN || blend.alpha_op == VK_BLEND_OP_MAX) {
		equation->src_alpha = XE2_BLENDFACTOR_ONE;
		equation->dst_alpha = XE2_BLENDFACTOR_ONE;
	}

	/* Notes an equation that reads the second colour source of a dual-source write. */
	second = xe_blend_uses_second_source(blend.src_color);
	if (second == 0) {
		/* Tries the destination colour only when the source colour uses no second input. */
		second = xe_blend_uses_second_source(blend.dst_color);
	}

	/* Tries alpha factors only while neither colour factor needs a second source. */
	if (second == 0) {
		second = xe_blend_uses_second_source(blend.src_alpha);
	}

	/* Keeps the destination alpha lookup last in the original short-circuit order. */
	if (second == 0) {
		second = xe_blend_uses_second_source(blend.dst_alpha);
	}

	/* An equation of the second source blends only when the fragment kernel writes one (dual source). */
	if (second != 0 && pipeline->dual_source == 0U) {
		kern_memset(equation, 0, sizeof(*equation));
		return;
	}

	/* The alpha blends independently when anything of it differs from the colour. */
	if (blend.src_color != blend.src_alpha) {
		equation->independent_alpha = 1U;
	} else if (blend.dst_color != blend.dst_alpha) {
		equation->independent_alpha = 1U;
	} else if (blend.color_op != blend.alpha_op) {
		equation->independent_alpha = 1U;
	}

	/* Succeeded: the colour buffer blends. */
	equation->enable = 1U;
}

/* Translates a VkBlendFactor to its BLENDFACTOR; a value past the table is ONE. */
static uint32_t
xe_blend_factor(
	uint32_t factor)
{
	/* A factor the table does not know blends as ONE. */
	if (factor >= sizeof(xe_gfx_blend_factors) / sizeof(xe_gfx_blend_factors[0]))
		return XE2_BLENDFACTOR_ONE;

	/* Succeeded: the hardware factor. */
	return xe_gfx_blend_factors[factor];
}

/* Translates a VkBlendOp to its BLENDFUNCTION; an operation past the table adds. */
static uint32_t
xe_blend_function(
	uint32_t op)
{
	/* An operation the table does not know adds. */
	if (op >= sizeof(xe_gfx_blend_functions) / sizeof(xe_gfx_blend_functions[0]))
		return XE2_BLENDFUNCTION_ADD;

	/* Succeeded: the hardware function. */
	return xe_gfx_blend_functions[op];
}

/* Reports whether a VkBlendFactor reads the second colour source of a dual-source write. */
static int
xe_blend_uses_second_source(
	uint32_t factor)
{
	/* The four factors of the second source. */
	if (factor >= VK_BLEND_FACTOR_SRC1_COLOR && factor <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA)
		return 1;

	/* Succeeded: any other factor reads the first source only. */
	return 0;
}

/*
 * Translates a VkLogicOp to its 3D_Logic_Op_Function; a value past the table
 * copies.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_gfx_state.c
 * (vk_to_intel_logic_op), genxml/gen40.xml (3D_Logic_Op_Function).
 */
static uint32_t
xe_blend_logic_op(
	uint32_t op)
{
	static const uint8_t functions[16] = {
		0U,	/* CLEAR */
		8U,	/* AND */
		4U,	/* AND_REVERSE */
		12U,	/* COPY */
		2U,	/* AND_INVERTED */
		10U,	/* NO_OP */
		6U,	/* XOR */
		14U,	/* OR */
		1U,	/* NOR */
		9U,	/* EQUIVALENT */
		5U,	/* INVERT */
		13U,	/* OR_REVERSE */
		3U,	/* COPY_INVERTED */
		11U,	/* OR_INVERTED */
		7U,	/* NAND */
		15U	/* SET */
	};

	/* An operation the table does not know copies. */
	if (op >= sizeof(functions))
		return 12U;

	/* Succeeded: the hardware function. */
	return functions[op];
}

/*
 * Gives the VkFormat colour slot `slot` of the draw writes: its view's (as
 * the view reads the texels), or for a test's state without a framebuffer
 * the given target's as slot 0; 0 for a slot without a target.
 */
static uint32_t
xe_state_target_format(
	const struct xe_gfx_draw_state *state,
	uint32_t slot,
	const struct xe_gfx_image *target)
{
	const struct xe_gfx_view *view;
	uint32_t format;

	/* The slot's view. */
	view = xe_state_target_view(state, slot);
	if (view != NULL) {
		/* Uses the retained attachment view's selected format. */
		format = drv_xe_gfx_view_format(view);
		return format;
	}

	/* A test's state draws slot 0 into the target it gives. */
	if (slot == 0U && state->framebuffer == NULL && target != NULL)
		return target->format;

	/* No target. */
	return 0U;
}

/* Tells whether a logic operation applies to a target of a VkFormat: not to a float or an sRGB one, nor to none. */
static int
xe_state_format_takes_logic_op(
	uint32_t format)
{
	/* The float and sRGB formats the executor draws into, and no format. */
	switch (format) {
	case 0U:
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R16G16_SFLOAT:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_B8G8R8A8_SRGB:
		return 0;
	default:
		/* Succeeded: a normalized or an integer format. */
		return 1;
	}
}

/*
 * Returns the SBE_SWIZ attribute of fragment input `input`: the VUE slot
 * after the position it is read from (the one the pipeline routed it from,
 * or for a rectangle kernel the input's own number; an input past the
 * kernel's `inputs` takes slot 0), or for gl_PrimitiveID that no stage
 * writes the primitive's number as a constant source.
 */
static uint32_t
xe_state_input_slot(
	const struct xe_gfx_kernels *kernels,
	uint32_t inputs,
	uint32_t input)
{
	/* An input the kernel does not read takes slot 0. */
	if (input >= inputs)
		return 0U;

	/* gl_PrimitiveID that no stage writes is the primitive's number in all four components. */
	if (input < 32U && ((kernels->ps_primitive_id_mask >> input) & 1U) != 0U)
		return XE2_SBE_SWIZ_PRIMITIVE_ID;

	/* A rectangle kernel reads its slots in order. */
	if (kernels->ps_inputs_mapped == 0U)
		return input;

	/* Succeeded: the slot the pipeline routed the input from. */
	return kernels->ps_input_slots[input];
}

/*
 * Returns the Primitive ID Override bits of 3DSTATE_SBE dword 1 for the
 * fragment input that is gl_PrimitiveID no stage writes: its attribute
 * number and all four components, set together with the constant source of
 * SBE_SWIZ; 0 when there is none.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
 * (emit_3dstate_sbe).
 */
static uint32_t
xe_state_primitive_id_override(
	const struct xe_gfx_kernels *kernels)
{
	uint32_t input;

	/* Finds the input; there is at most one gl_PrimitiveID. */
	for (input = 0U; input < XE_GFX_MAX_VARYINGS; input++) {
		if (((kernels->ps_primitive_id_mask >> input) & 1U) != 0U)
			return input | XE2_SBE_PRIMITIVE_ID_OVERRIDE_XYZW;
	}

	/* Succeeded: no input the setup gives. */
	return 0U;
}

/* Reports 1 when the pipeline's vertex binding `binding` advances per instance, 0 otherwise. */
static uint32_t
xe_state_binding_instanced(
	const struct xe_gfx_pipeline *pipeline,
	uint32_t binding)
{
	uint32_t index;

	/* Finds the binding among the pipeline's. */
	for (index = 0U; index < pipeline->binding_count; index++) {
		if (pipeline->bindings[index].binding != binding)
			continue;

		/* An instance-rate binding steps per instance. */
		if (pipeline->bindings[index].input_rate == VK_VERTEX_INPUT_RATE_INSTANCE)
			return 1U;
		return 0U;
	}

	/* Succeeded: a binding the pipeline does not describe steps per vertex. */
	return 0U;
}

/* Reports 1 when colour slot `slot` of the draw draws into an integer format, which does not blend. */
static int
xe_state_target_integer(
	const struct xe_gfx_draw_state *state,
	uint32_t slot)
{
	const struct xe_gfx_view *view;

	/* A slot without a view blends nothing either way. */
	view = xe_state_target_view(state, slot);
	if (view == NULL)
		return 0;

	/* The integer formats the executor lays out, as the view reads the texels. */
	switch (drv_xe_gfx_view_format(view)) {
	case VK_FORMAT_R8_UINT:
	case VK_FORMAT_R8_SINT:
	case VK_FORMAT_R8G8_UINT:
	case VK_FORMAT_R8G8_SINT:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R16_UINT:
	case VK_FORMAT_R16_SINT:
	case VK_FORMAT_R16G16_UINT:
	case VK_FORMAT_R16G16_SINT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
	case VK_FORMAT_A2B10G10R10_UINT_PACK32:
		return 1;
	default:
		/* Succeeded: a normalized or float format blends. */
		return 0;
	}
}

/* Reports a BLEND_STATE entry's write disable bits for the components a VkColorComponentFlags complement names. */
static uint32_t
xe_blend_write_disables(
	uint32_t disable)
{
	uint32_t bits;

	/* One bit a component. */
	bits = 0U;
	if ((disable & VK_COLOR_COMPONENT_R_BIT) != 0U)
		bits |= XE2_BLEND_WRITE_DISABLE_RED;
	if ((disable & VK_COLOR_COMPONENT_G_BIT) != 0U)
		bits |= XE2_BLEND_WRITE_DISABLE_GREEN;
	if ((disable & VK_COLOR_COMPONENT_B_BIT) != 0U)
		bits |= XE2_BLEND_WRITE_DISABLE_BLUE;
	if ((disable & VK_COLOR_COMPONENT_A_BIT) != 0U)
		bits |= XE2_BLEND_WRITE_DISABLE_ALPHA;

	/* Succeeded: the entry's disable bits. */
	return bits;
}

/*
 * Adds the stencil test to 3DSTATE_WM_DEPTH_STENCIL's words, both faces
 * (double-sided): write and test enable, the functions and operations in
 * dword 1, the test and write masks in dword 2, the references in dword 3.
 * A dynamic mask or reference is the one vkCmdSetStencil* recorded.
 */
static void
xe_state_stencil(
	const struct xe_gfx_draw_state *state,
	uint32_t *depth_state,
	uint32_t *masks,
	uint32_t *references)
{
	const struct xe_gfx_pipeline *pipeline;
	uint32_t compare[2];
	uint32_t write[2];
	uint32_t reference[2];
	uint32_t face;

	/* The masks and references, from the pipeline or the command buffer. */
	pipeline = state->pipeline;
	for (face = 0U; face < 2U; face++) {
		compare[face] = pipeline->stencil_compare_mask[face];
		if (pipeline->dynamic_stencil_compare != 0)
			compare[face] = state->stencil_compare_mask[face];
		write[face] = pipeline->stencil_write_mask[face];
		if (pipeline->dynamic_stencil_write != 0)
			write[face] = state->stencil_write_mask[face];
		reference[face] = pipeline->stencil_reference[face];
		if (pipeline->dynamic_stencil_reference != 0)
			reference[face] = state->stencil_reference[face];
	}

	/* Write and test enable, double-sided; the front face's function and operations, then the back face's. */
	*depth_state |= (1U << 2) | (1U << 3) | (1U << 4) |
	    (xe_gfx_compare_functions[pipeline->stencil_compare[0] & 7U] << 8) |
	    (xe_gfx_stencil_ops[pipeline->stencil_pass[1] & 7U] << 11) |
	    (xe_gfx_stencil_ops[pipeline->stencil_depth_fail[1] & 7U] << 14) |
	    (xe_gfx_stencil_ops[pipeline->stencil_fail[1] & 7U] << 17) |
	    (xe_gfx_compare_functions[pipeline->stencil_compare[1] & 7U] << 20) |
	    (xe_gfx_stencil_ops[pipeline->stencil_pass[0] & 7U] << 23) |
	    (xe_gfx_stencil_ops[pipeline->stencil_depth_fail[0] & 7U] << 26) |
	    (xe_gfx_stencil_ops[pipeline->stencil_fail[0] & 7U] << 29);

	/* The back write and test masks, then the front ones; the back reference, then the front one. */
	*masks = (write[1] & 0xffU) | ((compare[1] & 0xffU) << 8) | ((write[0] & 0xffU) << 16) | ((compare[0] & 0xffU) << 24);
	*references = (reference[1] & 0xffU) | ((reference[0] & 0xffU) << 8);
}

/* Finds the first layer the pass's depth view writes and how many (one without a view). */
static void
xe_state_depth_layers(
	const struct xe_gfx_draw_state *state,
	uint32_t *layer,
	uint32_t *layers)
{
	const struct xe_gfx_view *view;

	/* One layer from 0 unless the depth attachment has a view of more. */
	*layer = 0U;
	*layers = 1U;
	if (state->framebuffer == NULL || state->pass == NULL)
		return;
	if (state->pass->depth_attachment >= state->framebuffer->view_count)
		return;
	view = state->framebuffer->views[state->pass->depth_attachment];
	if (view == NULL)
		return;

	/* The view's first layer, and its layers when it has more than one. */
	*layer = view->base_layer;
	if (view->layer_count > 1U)
		*layers = view->layer_count;
}

/*
 * Tells whether the rasterizer of a pipeline receives points or lines: by
 * its polygon mode, by the geometry kernel's output, or by its topology.
 */
static int
xe_state_points_or_lines(
	const struct xe_gfx_pipeline *pipeline,
	const struct xe_gfx_kernels *kernels)
{
	uint32_t topology;

	/* Polygons that are outlined or dotted are lines and points. */
	if (pipeline->polygon_mode != VK_POLYGON_MODE_FILL)
		return 1;

	/* What the rasterizer receives: the draw's own primitives, or the geometry kernel's output. */
	topology = drv_xe_gfx_topology(pipeline);
	if (kernels->gs_code != NULL)
		topology = kernels->gs_output_topology;

	/* The points and lines among the primitive types. */
	switch (topology) {
	case XE2_3DPRIM_POINTLIST:
	case XE2_3DPRIM_LINELIST:
	case XE2_3DPRIM_LINESTRIP:
	case XE2_3DPRIM_LINELIST_ADJ:
	case XE2_3DPRIM_LINESTRIP_ADJ:
		return 1;
	default:
		break;
	}

	/* Filled triangles. */
	return 0;
}
