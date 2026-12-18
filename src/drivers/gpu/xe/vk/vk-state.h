/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 3D state of a draw: what its slot holds and the commands that
 * program the pipeline around it.
 *
 * drv_xe_gfx_write_state() fills an operation's slot (vk-heap.h): the
 * binding tables with the render targets and the textures, the samplers,
 * the colour calculator, blend, viewport and scissor state, and the push
 * data of the vertex and the pixel kernel.  The drv_xe_gfx_emit_*()
 * writers append the commands to a batch (vk-batch.h) in the order a draw
 * takes them: the pipeline and the state bases, the vertex fetch, the URB
 * and the push constants, the fixed functions, the kernels, depth and
 * stencil, then the primitive.  Every operation programs all of them for
 * its own slot, so nothing is carried from one operation of a batch to the
 * next.  The draw and the rectangle paths share them.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_STATE_H
#define DRIVERS_GPU_XE_VK_VK_STATE_H

#include "vk-gfx.h"
#include "vk-genxml.h"
#include "vk-heap.h"
#include "vk-push.h"

#include <stdint.h>

struct xe_gfx_batch;

/*
 * The kernels of a draw (vertex, geometry when the pipeline has one, pixel)
 * and what has to be programmed around them.
 *
 * It is filled from a pipeline's compiled binaries
 * (drv_xe_gfx_pipeline_kernels()), or for a rectangle from the executor's
 * own kernels; it lives on the stack of the draw being written and borrows
 * the binaries' code and lists.
 */
struct xe_gfx_kernels {
	/* The vertex and the pixel kernel's code and size. */
	const uint32_t *vs_code;
	uint32_t vs_bytes;
	const uint32_t *ps_code;
	uint32_t ps_bytes;

	/* The geometry kernel's code and size; NULL and zero when the pipeline has no geometry stage. */
	const uint32_t *gs_code;
	uint32_t gs_bytes;

	/* Where the kernels start, as offsets from the instruction base. */
	uint32_t vs_offset;
	uint32_t ps_offset;
	uint32_t gs_offset;

	/* The vertex kernel's first payload register and push data. */
	uint32_t vs_grf_start;
	struct xe_gfx_push_layout vs_push;

	/* The attribute locations the vertex kernel reads, in payload order. */
	uint32_t vs_input_count;
	uint32_t vs_inputs[XE_GFX_MAX_VERTEX_ATTRIBUTES];

	/*
	 * The VUE slots after the position the last stage before the pixel
	 * stage writes (the geometry kernel when there is one, else the vertex
	 * kernel), and nonzero when it writes the point size.
	 */
	uint32_t varyings;
	uint32_t vs_point_size;

	/* The vertex kernel's own VUE slots after the position, which size its URB entries. */
	uint32_t vs_varyings;

	/*
	 * The geometry kernel: its first payload register and push data, the
	 * vertices of an input primitive, the output topology, the output
	 * vertex and the control data header in 32-byte units, the control
	 * data's format, the output URB entry in 64-byte units, the times it
	 * runs for each primitive, whether it reads the primitive's number,
	 * and whether it writes the layer.  All zero without a geometry kernel.
	 */
	uint32_t gs_grf_start;
	struct xe_gfx_push_layout gs_push;
	uint32_t gs_vertices_in;
	uint32_t gs_output_topology;
	uint32_t gs_output_vertex_hwords;
	uint32_t gs_control_hwords;
	uint32_t gs_control_format;
	uint32_t gs_urb_entry_size;
	uint32_t gs_invocations;
	uint32_t gs_primitive_id;
	uint32_t gs_writes_layer;

	/*
	 * The fragment inputs: when ps_inputs_mapped is nonzero, the pixel
	 * kernel reads ps_input_count inputs and input n (in its payload
	 * order) comes from VUE slot ps_input_slots[n] after the position;
	 * otherwise (a rectangle kernel) input n is slot n of the varyings.
	 */
	uint32_t ps_inputs_mapped;
	uint32_t ps_input_count;
	uint32_t ps_input_slots[XE_GFX_MAX_VARYINGS];

	/*
	 * Bit n of each mask: fragment input n is Flat (set up as the
	 * provoking vertex's value), is gl_PointCoord (the point sprite's
	 * coordinate), or is gl_PrimitiveID that no stage before writes (the
	 * setup gives it).  Zero for a rectangle.
	 */
	uint32_t ps_flat_mask;
	uint32_t ps_point_sprite_mask;
	uint32_t ps_primitive_id_mask;

	/*
	 * Nonzero for a rectangle of the executor's own (a copy, a fill or a
	 * resolve): the pixel stage keeps its statistics off, so an occlusion
	 * query around it does not count its pixels.
	 */
	uint32_t ps_no_statistics;

	/*
	 * Nonzero for a draw recorded while an occlusion query is active: the
	 * pixel stage declares a UAV, so the query counts each pixel once.
	 */
	uint32_t ps_has_uav;

	/*
	 * Nonzero when the pixel kernel writes memory, and for its
	 * EarlyFragmentTests mode, which decide when depth and stencil are
	 * tested.
	 */
	uint32_t ps_writes_memory;
	uint32_t ps_early_tests;

	/*
	 * What the pixel kernel's payload carries beyond the perspective
	 * barycentrics (the linear barycentrics, the source depth and w, the
	 * input coverage mask), and what its render-target writes carry (a
	 * computed depth, an oMask).
	 */
	uint32_t ps_linear_barycentrics;
	uint32_t ps_source_depth;
	uint32_t ps_source_w;
	uint32_t ps_coverage_mask;
	uint32_t ps_computed_depth;
	uint32_t ps_omask;

	/* Nonzero when the pixel kernel discards pixels. */
	uint32_t ps_kills;

	/* The pixel kernel's first payload register and push data, which comes in front of its setup data. */
	uint32_t ps_grf_start;
	struct xe_gfx_push_layout ps_push;

	/*
	 * The images each kernel samples and the (set, binding, array element)
	 * of each, in the kernel's order (zero and NULL for none; NULL sets
	 * for a rectangle's one texture at set 0 binding 0).
	 */
	uint32_t ps_samplers;
	const uint32_t *ps_sampler_sets;
	const uint32_t *ps_sampler_bindings;
	const uint32_t *ps_sampler_elements;
	uint32_t vs_samplers;
	const uint32_t *vs_sampler_sets;
	const uint32_t *vs_sampler_bindings;
	const uint32_t *vs_sampler_elements;
};

/*
 * The 3DPRIMITIVE of one draw.
 *
 * It lives on the caller's stack while the batch is written.
 */
struct xe_gfx_primitive {
	/* The 3D_Prim_Topo_Type. */
	uint32_t topology;

	/* Nonzero when the vertices are fetched through the index buffer. */
	int random_access;

	/* The vertices, or the indices, of each instance, and the first of them. */
	uint32_t vertex_count;
	uint32_t start_vertex;

	/* The instances and the first of them. */
	uint32_t instance_count;
	uint32_t start_instance;

	/* What is added to every index of a random-access draw. */
	int32_t base_vertex;

	/*
	 * Nonzero for an indirect draw: the GPU address of its parameters,
	 * which the primitive's registers are loaded from when the draw runs
	 * (the counts and firsts above are then not used).
	 */
	uint64_t indirect_va;
};

/*
 * How the URB past the push constants is split between the vertex and the
 * geometry stage: for each the first 8 KiB chunk, the number of entries and
 * an entry's size in 64-byte units (the geometry stage's are zero without
 * one).
 */
struct xe_gfx_urb_stage {
	uint32_t start;
	uint32_t entries;
	uint32_t entry_size;
};

struct xe_gfx_urb {
	struct xe_gfx_urb_stage vs;
	struct xe_gfx_urb_stage gs;
};

/*
 * The fixed-function state of a draw the batch programs besides the
 * kernels: the samples and the sample mask, nonzero when the rasterizer
 * discards everything, and the kernels, for their geometry stage.
 */
struct xe_gfx_fixed {
	uint32_t samples;
	uint32_t sample_mask;
	uint32_t rasterizer_discard;

	/* The draw's kernels, whose geometry kernel (if any) the geometry stage runs; NULL for none. */
	const struct xe_gfx_kernels *kernels;
};

void drv_xe_gfx_pipeline_kernels(const struct xe_gfx_pipeline *pipeline, struct xe_gfx_kernels *kernels);
int drv_xe_gfx_write_state(uint8_t *slot, const struct xe_gfx_draw_state *state, const struct xe_gfx_kernels *kernels, const struct xe_gfx_image *target, uint32_t mocs);

void drv_xe_gfx_emit_setup(struct xe_gfx_batch *batch, const struct xe2_base_addresses *bases);
uint32_t drv_xe_gfx_topology(const struct xe_gfx_pipeline *pipeline);
int drv_xe_gfx_emit_vertex_input(struct xe_gfx_batch *batch, const struct xe_gfx_draw_state *state, const struct xe_gfx_kernels *kernels, uint32_t mocs);
int drv_xe_gfx_emit_index_buffer(struct xe_gfx_batch *batch, const struct xe_gfx_draw_state *state, uint32_t mocs);
uint32_t drv_xe_gfx_vue_entry_size(const struct xe_gfx_kernels *kernels);
int drv_xe_gfx_urb_split(uint32_t urb_kb, uint32_t vs_entry_bytes, uint32_t gs_entry_bytes, struct xe_gfx_urb *urb);
int drv_xe_gfx_emit_urb(struct xe_gfx_batch *batch, uint32_t vs_entry_size, uint32_t gs_entry_size, uint32_t urb_kb, uint32_t mocs);
void drv_xe_gfx_emit_constants(struct xe_gfx_batch *batch, uint64_t vs_push_va, uint32_t vs_push_regs, uint64_t gs_push_va, uint32_t gs_push_regs, uint64_t ps_push_va, uint32_t ps_push_regs, uint32_t mocs);
void drv_xe_gfx_emit_fixed(struct xe_gfx_batch *batch, const struct xe_gfx_fixed *fixed);
uint32_t drv_xe_gfx_samples_log2(uint32_t samples);
void drv_xe_gfx_emit_vertex_shader(struct xe_gfx_batch *batch, const struct xe_gfx_kernels *kernels);
void drv_xe_gfx_emit_geometry_shader(struct xe_gfx_batch *batch, const struct xe_gfx_kernels *kernels);
void drv_xe_gfx_emit_raster(struct xe_gfx_batch *batch, const struct xe_gfx_draw_state *state, const struct xe_gfx_kernels *kernels);
void drv_xe_gfx_emit_pixel_shader(struct xe_gfx_batch *batch, const struct xe_gfx_kernels *kernels);
void drv_xe_gfx_emit_ps_blend(struct xe_gfx_batch *batch, const struct xe_gfx_pipeline *pipeline);
int drv_xe_gfx_emit_depth(struct xe_gfx_batch *batch, const struct xe_gfx_draw_state *state, const struct xe_gfx_image *depth, uint64_t scratch_va, uint32_t mocs);
void drv_xe_gfx_emit_draw(struct xe_gfx_batch *batch, uint32_t width, uint32_t height, const struct xe_gfx_primitive *primitive);
void drv_xe_gfx_emit_flush(struct xe_gfx_batch *batch);
void drv_xe_gfx_emit_pass_barrier(struct xe_gfx_batch *batch);

#endif
