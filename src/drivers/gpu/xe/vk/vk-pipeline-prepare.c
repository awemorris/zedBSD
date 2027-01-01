/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernels of a pipeline: compiling a graphics pipeline's vertex,
 * geometry (when it has one) and fragment stages or a compute pipeline's
 * one with the xe compiler, and checking that the draw or the dispatch
 * can place what it made.
 *
 * The kernels together must fit one instruction window (vk-heap.h), the
 * pixel kernel's inputs must be outputs of the last stage before it (the
 * geometry kernel when there is one, else the vertex kernel), and no stage
 * may read more push constants than a command buffer carries.  A compute kernel must fit a window and its indirect data a
 * slot.
 */

#include "vk-gen.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "../compiler/compiler.h"

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../compiler/spirv.h"

/* The smallest shared local memory allocation a workgroup takes, in bytes (1 KiB). */
#define XE_PIPELINE_SHARED_UNIT		1024U

/* The fragment shader of a pipeline without one. */
static const struct xe_gfx_shader xe_pipeline_empty_fragment = { drv_gpu_shader_empty_fragment, DRV_GPU_SHADER_EMPTY_FRAGMENT_WORDS };

static int xe_pipeline_compile_stage(struct xe_vk_session *session, const struct xe_gfx_shader *shader, enum drv_gpu_shader_stage stage, const struct xe_shader_binary *producer, uint32_t features, uint32_t view, uint32_t *reads_view, struct xe_shader_binary **result);
static int xe_pipeline_prepare_view(struct xe_vk_session *session, struct xe_gfx_pipeline *pipeline, uint32_t view, uint32_t *reads_view);
static uint32_t xe_pipeline_first_view(uint32_t view_mask);
static int xe_pipeline_kernels_fit(const struct xe_gfx_pipeline *pipeline);
static int xe_pipeline_writes_location(const struct xe_shader_binary *writer, uint32_t location);
static const struct xe_shader_binary *xe_pipeline_last_stage(const struct xe_gfx_pipeline *pipeline);
static int xe_pipeline_geometry_fits(const struct xe_shader_binary *geometry);
static const char *xe_pipeline_stage_name(enum drv_gpu_shader_stage stage);
static int xe_pipeline_compute_fits(const struct xe_shader_binary *binary);

/*
 * Compiles a pipeline's vertex, geometry (when it has one) and fragment
 * kernels, for every view of its subpass that reads gl_ViewIndex.
 *
 * Returns the parser's or the compiler's error, or ENOTSUP for kernels the
 * draw path cannot place or connect; the pipeline is then left without
 * kernels.
 */
int
drv_xe_gfx_pipeline_prepare(
	struct xe_vk_session *session,
	struct xe_gfx_pipeline *pipeline)
{
	struct xe_gfx_pipeline *variant;
	uint32_t first;
	uint32_t view;
	uint32_t reads_view;
	uint32_t ignored;
	int error;

	/* The pipeline's own kernels render the subpass's first view (view 0 without multiview). */
	first = xe_pipeline_first_view(pipeline->view_mask);
	error = xe_pipeline_prepare_view(session, pipeline, first, &reads_view);
	if (error != 0)
		return error;

	/* Kernels that do not read gl_ViewIndex render every view. */
	if (reads_view == 0U)
		return 0;

	/* Each other view of the subpass gets a copy of the pipeline with kernels for that view. */
	for (view = first + 1U; view < XE_GFX_MAX_VIEWS; view++) {
		/* A view the subpass does not render needs no kernels. */
		if ((pipeline->view_mask & (1U << view)) == 0U)
			continue;

		/* The copy shares the pipeline's shaders and state and owns no kernels yet. */
		variant = kern_calloc(1U, sizeof(*variant));
		if (variant == NULL) {
			drv_xe_gfx_pipeline_release(pipeline);
			return ENOMEM;
		}
		*variant = *pipeline;
		kern_memset(variant->view_pipelines, 0, sizeof(variant->view_pipelines));
		variant->kernel_owner = NULL;
		variant->kernel_window = 0U;
		variant->kernel_generation = 0U;
		variant->vs_binary = NULL;
		variant->gs_binary = NULL;
		variant->fs_binary = NULL;
		variant->kernels_ready = 0;

		/* Compiles the copy's kernels for the view. */
		error = xe_pipeline_prepare_view(session, variant, view, &ignored);
		if (error != 0) {
			kern_free(variant);
			drv_xe_gfx_pipeline_release(pipeline);
			return error;
		}
		pipeline->view_pipelines[view] = variant;
	}

	/* Succeeded: every view of the subpass has its kernels. */
	return 0;
}

/*
 * Compiles a compute pipeline's kernel.
 *
 * The kernel must fit an instruction window and its indirect data a slot.
 * Returns the parser's or the compiler's error, or ENOTSUP for a kernel
 * the dispatch cannot place; the pipeline is then left without a kernel.
 */
int
drv_xe_gfx_compute_prepare(
	struct xe_vk_session *session,
	struct xe_gfx_pipeline *pipeline)
{
	uint32_t features;
	uint32_t reads_view;
	int fits;
	int error;

	/* Refuses a pipeline without its compute stage. */
	if (pipeline->compute == NULL)
		return EINVAL;

	/* A pipeline made for vkCmdDispatchBase numbers its groups from the dispatch's base. */
	features = 0U;
	if (pipeline->dispatch_base != 0U)
		features = DRV_GPU_SPIRV_FEATURE_DISPATCH_BASE;

	/* Compiles the compute stage. */
	error = xe_pipeline_compile_stage(session, pipeline->compute, DRV_GPU_STAGE_COMPUTE, NULL, features, 0U, &reads_view, &pipeline->cs_binary);
	if (error != 0) {
		drv_xe_gfx_pipeline_release(pipeline);
		return error;
	}

	/* Refuses a kernel the dispatch cannot place. */
	fits = xe_pipeline_compute_fits(pipeline->cs_binary);
	if (fits == 0) {
		kern_logf("xe: vk: compute kernel refused: %u bytes / %u push registers (%u bytes of push constants) / group %u x %u x %u\n",
			  pipeline->cs_binary->code_bytes,
			  pipeline->cs_binary->cross_thread_regs,
			  pipeline->cs_binary->push_constant_bytes,
			  pipeline->cs_binary->local_size[0],
			  pipeline->cs_binary->local_size[1],
			  pipeline->cs_binary->local_size[2]);
		drv_xe_gfx_pipeline_release(pipeline);
		return ENOTSUP;
	}

	/* Says what the compiler made of the pipeline. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: vk: compute pipeline compiled: %u bytes, group %u x %u x %u in %u threads, %u push registers\n",
			pipeline->cs_binary->code_bytes,
			pipeline->cs_binary->local_size[0],
			pipeline->cs_binary->local_size[1],
			pipeline->cs_binary->local_size[2],
			pipeline->cs_binary->group_threads,
			pipeline->cs_binary->cross_thread_regs);

	/* Marks the pipeline dispatchable. */
	pipeline->kernels_ready = 1;

	/* Succeeded: the kernel is compiled and fits the dispatch. */
	return 0;
}

/*
 * Releases a pipeline's kernels, and its views' copies, and marks it not
 * drawable.
 */
void
drv_xe_gfx_pipeline_release(
	struct xe_gfx_pipeline *pipeline)
{
	uint32_t view;

	/* Releases and frees each view's copy, whose kernels are its own. */
	for (view = 0U; view < XE_GFX_MAX_VIEWS; view++) {
		if (pipeline->view_pipelines[view] == NULL)
			continue;
		drv_xe_gfx_pipeline_release(pipeline->view_pipelines[view]);
		kern_free(pipeline->view_pipelines[view]);
		pipeline->view_pipelines[view] = NULL;
	}

	/* Frees every binary; a stage never compiled has none. */
	drv_xe_shader_binary_free(pipeline->vs_binary);
	drv_xe_shader_binary_free(pipeline->gs_binary);
	drv_xe_shader_binary_free(pipeline->fs_binary);
	drv_xe_shader_binary_free(pipeline->cs_binary);

	/* Forgets them, so the pipeline cannot be drawn or dispatched with. */
	pipeline->vs_binary = NULL;
	pipeline->gs_binary = NULL;
	pipeline->fs_binary = NULL;
	pipeline->cs_binary = NULL;
	pipeline->kernels_ready = 0;
}

/*
 * Compiles a pipeline's kernels for one view of its subpass (the value its
 * stages read as gl_ViewIndex) and says whether any stage reads it.
 */
static int
xe_pipeline_prepare_view(
	struct xe_vk_session *session,
	struct xe_gfx_pipeline *pipeline,
	uint32_t view,
	uint32_t *reads_view)
{
	const struct xe_shader_binary *geometry;
	const struct xe_gfx_shader *fragment;
	uint32_t stage_reads;
	int fits;
	int error;

	/* No stage has read the view yet. */
	*reads_view = 0U;

	/* Refuses a pipeline whose create asked for what the draw path does not do (the decode logged it). */
	if (pipeline->refused != 0)
		return pipeline->refused;

	/* Refuses a pipeline without the vertex stage. */
	if (pipeline->vertex == NULL)
		return EINVAL;

	/* A pipeline without a fragment stage runs one that does nothing: every draw programs a pixel kernel. */
	fragment = pipeline->fragment;
	if (fragment == NULL)
		fragment = &xe_pipeline_empty_fragment;

	/* Compiles the vertex stage. */
	error = xe_pipeline_compile_stage(session, pipeline->vertex, DRV_GPU_STAGE_VERTEX, NULL, DRV_GPU_SPIRV_FEATURE_VIEW_INDEX, view, &stage_reads, &pipeline->vs_binary);
	if (error != 0) {
		drv_xe_gfx_pipeline_release(pipeline);
		return error;
	}
	*reads_view |= stage_reads;

	/* Compiles the geometry stage, when there is one, against the vertex kernel's VUE. */
	if (pipeline->geometry != NULL) {
		error = xe_pipeline_compile_stage(session, pipeline->geometry, DRV_GPU_STAGE_GEOMETRY, pipeline->vs_binary, DRV_GPU_SPIRV_FEATURE_VIEW_INDEX, view, &stage_reads, &pipeline->gs_binary);
		if (error != 0) {
			drv_xe_gfx_pipeline_release(pipeline);
			return error;
		}
		*reads_view |= stage_reads;
	}

	/* Compiles the fragment stage, after the geometry kernel when there is one. */
	error = xe_pipeline_compile_stage(session, fragment, DRV_GPU_STAGE_FRAGMENT, pipeline->gs_binary, DRV_GPU_SPIRV_FEATURE_VIEW_INDEX, view, &stage_reads, &pipeline->fs_binary);
	if (error != 0) {
		drv_xe_gfx_pipeline_release(pipeline);
		return error;
	}
	*reads_view |= stage_reads;

	/* Refuses kernels the draw path cannot place or connect. */
	fits = xe_pipeline_kernels_fit(pipeline);
	if (fits == 0) {
		kern_logf("xe: vk: pipeline refused: vs %u bytes / %u varyings / %u push registers, "
			  "fs %u bytes / %u inputs / %u push registers / %u sampled images\n",
			  pipeline->vs_binary->code_bytes,
			  pipeline->vs_binary->varying_count,
			  pipeline->vs_binary->push_regs,
			  pipeline->fs_binary->code_bytes,
			  pipeline->fs_binary->input_count,
			  pipeline->fs_binary->push_regs,
			  pipeline->fs_binary->sampler_count);

		/* The geometry kernel's numbers, when there is one. */
		geometry = pipeline->gs_binary;
		if (geometry != NULL) {
			kern_logf("xe: vk: pipeline refused: gs %u bytes / %u varyings / %u push registers (%u bytes of push constants)\n",
				  geometry->code_bytes,
				  geometry->varying_count,
				  geometry->push_regs,
				  geometry->push_constant_bytes);
		}
		drv_xe_gfx_pipeline_release(pipeline);
		return ENOTSUP;
	}

	/* Says what the compiler made of the pipeline. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: vk: pipeline compiled: vs %u bytes (%u attributes, %u push registers, %u varyings), "
			"fs %u bytes (%u inputs, %u push registers, %u sampled images)\n",
			pipeline->vs_binary->code_bytes,
			pipeline->vs_binary->input_count,
			pipeline->vs_binary->push_regs,
			pipeline->vs_binary->varying_count,
			pipeline->fs_binary->code_bytes,
			pipeline->fs_binary->input_count,
			pipeline->fs_binary->push_regs,
			pipeline->fs_binary->sampler_count);

	/* Says what it made of the geometry stage, when there is one. */
	geometry = pipeline->gs_binary;
	if (geometry != NULL) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: vk: geometry stage compiled: gs %u bytes (%u inputs of %u vertices, %u push registers, "
				"%u varyings, topology %u, vertex %u x 32 bytes, URB entry %u x 64 bytes)\n",
				geometry->code_bytes,
				geometry->input_count,
				geometry->vertices_in,
				geometry->push_regs,
				geometry->varying_count,
				geometry->output_topology,
				geometry->output_vertex_hwords,
				geometry->urb_entry_size);
	}

	/* Keeps whether the fragment kernel writes dual source, which the blend reads. */
	pipeline->dual_source = pipeline->fs_binary->dual_source;

	/* Marks the pipeline drawable. */
	pipeline->kernels_ready = 1;

	/* Succeeded: both kernels are compiled and fit the draw path. */
	return 0;
}

/*
 * Compiles one shader module's stage: parses its SPIR-V with the features
 * the xe compiler lowers, binds gl_ViewIndex to the view, and compiles the
 * IR for the device's instruction set (its graphics version's target)
 * against the stage before it (`producer`: the vertex kernel for a
 * geometry stage, the geometry kernel for a fragment stage that follows
 * one; NULL for any other), and refuses a binary of another generation's
 * registers or width.  A refusal is logged with the stage and, for
 * the parser, the refused instruction.
 */
static int
xe_pipeline_compile_stage(
	struct xe_vk_session *session,
	const struct xe_gfx_shader *shader,
	enum drv_gpu_shader_stage stage,
	const struct xe_shader_binary *producer,
	uint32_t features,
	uint32_t view,
	uint32_t *reads_view,
	struct xe_shader_binary **result)
{
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_shader_shared_memory shared;
	struct drv_gpu_compile_diagnostic diagnostic;
	const char *reason;
	int error;

	/*
	 * Parses the SPIR-V into the compiler's IR, with what this compiler
	 * lowers beyond the shared profile and the arrays of descriptors, each
	 * element of which the draw and the dispatch bind.
	 */
	*reads_view = 0U;
	kern_memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(shader->words,
					      shader->word_count,
					      stage,
					      XE_SHADER_SPIRV_FEATURES | XE_SHADER_SPIRV_FEATURES_ARRAYS | features,
					      &ir,
					      &diagnostic);
	if (error != 0) {
		reason = "?";
		if (diagnostic.reason != NULL)
			reason = diagnostic.reason;
		kern_logf("xe: vk: %s shader refused by the SPIR-V parser: error %d (%s; opcode %u at word %u)\n",
			  xe_pipeline_stage_name(stage),
			  error,
			  reason,
			  diagnostic.opcode,
			  diagnostic.word_offset);
		return error;
	}

	/*
	 * Refuses a module whose entry point is of another stage than the one it
	 * is used for: it would be compiled as what it is and run as what it is
	 * not.
	 */
	if (ir->stage != stage) {
		kern_logf("xe: vk: %s stage given a %s shader\n",
			  xe_pipeline_stage_name(stage),
			  xe_pipeline_stage_name(ir->stage));
		drv_gpu_shader_ir_free(ir);
		return EINVAL;
	}

	/*
	 * The push constants the shader reads must be within what a command
	 * buffer carries.  Refused before the compiler, which rounds the count up
	 * to whole units: a count near the end of 32 bits would wrap to zero and
	 * pass the checks of the compiled kernel.
	 */
	if (ir->push_bytes > XE_GFX_PUSH_BYTES) {
		kern_logf("xe: vk: %s shader reads %u bytes of push constants, more than the %u a command buffer carries\n",
			  xe_pipeline_stage_name(stage),
			  (unsigned)ir->push_bytes,
			  (unsigned)XE_GFX_PUSH_BYTES);
		drv_gpu_shader_ir_free(ir);
		return ENOTSUP;
	}

	/* gl_ViewIndex reads the view the kernel is compiled for (0 outside a multiview subpass). */
	*reads_view = ir->uses_view_index;
	drv_gpu_shader_ir_bind_view(ir, view);

	/* Prepares a compute shader's shared memory so unwritten words read as zero and offsets wrap inside it. */
	shared.unit = XE_PIPELINE_SHARED_UNIT;
	shared.power_of_two = 1U;
	shared.contain = 1U;
	error = drv_gpu_shader_ir_clear_shared(ir, &shared);
	if (error != 0) {
		kern_logf("xe: vk: %s shader refused while preparing shared memory: error %d\n",
			  xe_pipeline_stage_name(stage),
			  error);
		drv_gpu_shader_ir_free(ir);
		return error;
	}

	/* Compiles the IR for the device's instruction set, after the producer when there is one; the IR is freed either way. */
	error = drv_xe_shader_compile_for(session->vk->shader_target, ir, producer, result);
	if (error != 0) {
		kern_logf("xe: vk: %s shader refused by the compiler: error %d\n", xe_pipeline_stage_name(stage), error);

		/* A geometry shader's input primitive and output vertices, which size its output URB entry. */
		if (stage == DRV_GPU_STAGE_GEOMETRY) {
			kern_logf("xe: vk: the refused geometry shader: %u vertices in, at most %u vertices out (topology %u)\n",
				  ir->vertices_in,
				  ir->max_vertices,
				  ir->output_topology);
		}
		drv_gpu_shader_ir_free(ir);
		return error;
	}
	drv_gpu_shader_ir_free(ir);

	/* Refuses a kernel whose registers and width are not the device's generation's. */
	error = drv_xe_vk_gen_check_binary(session->vk->gen, *result);
	if (error != 0) {
		kern_logf("xe: vk: %s kernel not of the device's generation: %u-byte registers, SIMD%u\n",
			  xe_pipeline_stage_name(stage),
			  (*result)->grf_bytes,
			  (*result)->simd);
		drv_xe_shader_binary_free(*result);
		*result = NULL;
		return error;
	}

	/* Succeeded: the stage has its binary. */
	return 0;
}

/*
 * Reports whether a pipeline's compiled kernels fit the draw path.
 *
 * The vertex, the pixel and the geometry kernel (when there is one), one
 * after the other, must fit one instruction window; the last stage before
 * the pixel stage (the geometry kernel when there is one, else the vertex
 * kernel) must write every location the fragment kernel reads (but
 * gl_PointCoord and gl_PrimitiveID, which the setup makes); no stage may
 * read more push constants than a command buffer carries, nor more
 * textures than its binding table has room for.
 */
static int
xe_pipeline_kernels_fit(
	const struct xe_gfx_pipeline *pipeline)
{
	struct xe_gfx_kernel_layout layout;
	const struct xe_shader_binary *last;
	uint32_t gs_bytes;
	uint32_t location;
	uint32_t index;
	int fits;
	int written;

	/* The geometry kernel, when there is one, must fit its stage's limits. */
	gs_bytes = 0U;
	if (pipeline->gs_binary != NULL) {
		fits = xe_pipeline_geometry_fits(pipeline->gs_binary);
		if (fits == 0)
			return 0;
		gs_bytes = pipeline->gs_binary->code_bytes;
	}

	/* The kernels, one after the other, must fit one instruction window. */
	fits = xe_gfx_kernel_layout(pipeline->vs_binary->code_bytes, pipeline->fs_binary->code_bytes, gs_bytes, &layout);
	if (fits == 0)
		return 0;

	/* The pixel kernel reads no more inputs than the setup can route. */
	if (pipeline->fs_binary->input_count > XE_GFX_MAX_VARYINGS)
		return 0;

	/* Every location the fragment kernel reads is one the last stage before it writes. */
	last = xe_pipeline_last_stage(pipeline);
	for (index = 0U; index < pipeline->fs_binary->input_count; index++) {
		location = pipeline->fs_binary->input_locations[index];
		if (location == DRV_GPU_SHADER_LOCATION_POINT_COORD || location == DRV_GPU_SHADER_LOCATION_PRIMITIVE_ID)
			continue;
		written = xe_pipeline_writes_location(last, location);
		if (written == 0) {
			kern_logf("xe: vk: the fragment shader reads location %u, which the %s shader does not write\n",
				  location,
				  xe_pipeline_stage_name(last->stage));
			return 0;
		}
	}

	/* Neither stage may read more push constants than a command buffer carries. */
	if (pipeline->vs_binary->push_constant_bytes > XE_GFX_PUSH_BYTES)
		return 0;
	if (pipeline->fs_binary->push_constant_bytes > XE_GFX_PUSH_BYTES)
		return 0;

	/* Each stage's push data must fit its buffer. */
	if (pipeline->vs_binary->push_regs * pipeline->vs_binary->grf_bytes > XE_GFX_PUSH_DATA_BYTES)
		return 0;
	if (pipeline->fs_binary->push_regs * pipeline->fs_binary->grf_bytes > XE_GFX_PUSH_DATA_BYTES)
		return 0;

	/* Each kernel's textures must fit its binding table. */
	if (pipeline->vs_binary->sampler_count > XE_GFX_MAX_TEXTURES)
		return 0;
	if (pipeline->fs_binary->sampler_count > XE_GFX_MAX_TEXTURES)
		return 0;

	/* Succeeded: the kernels fit. */
	return 1;
}

/* Gives the last stage before a pipeline's fragment stage: its geometry kernel, or its vertex kernel. */
static const struct xe_shader_binary *
xe_pipeline_last_stage(
	const struct xe_gfx_pipeline *pipeline)
{
	/* A geometry kernel comes after the vertex kernel. */
	if (pipeline->gs_binary != NULL)
		return pipeline->gs_binary;

	/* Succeeded: the vertex kernel is the last. */
	return pipeline->vs_binary;
}

/*
 * Reports whether a geometry kernel fits the draw path: the push constants
 * a command buffer carries, the push data room of its stage (as the other
 * stages'), and no sampled image: the draw writes no texture table for this
 * stage.
 */
static int
xe_pipeline_geometry_fits(
	const struct xe_shader_binary *geometry)
{
	/* Its push constants come from the command buffer's block. */
	if (geometry->push_constant_bytes > XE_GFX_PUSH_BYTES)
		return 0;

	/* Its push data must fit its buffer. */
	if (geometry->push_regs * geometry->grf_bytes > XE_GFX_PUSH_DATA_BYTES)
		return 0;

	/* It samples nothing. */
	if (geometry->sampler_count != 0U) {
		kern_logf("xe: vk: pipeline refused: the geometry shader samples %u images, which the draw path does not give it\n",
			  geometry->sampler_count);
		return 0;
	}

	/* Succeeded: the draw path can place the geometry kernel. */
	return 1;
}

/* Reports whether a vertex or geometry kernel writes a location among its varyings. */
static int
xe_pipeline_writes_location(
	const struct xe_shader_binary *writer,
	uint32_t location)
{
	uint32_t index;

	/* Looks the location up among the slots the kernel writes. */
	for (index = 0U; index < writer->varying_count && index < XE_SHADER_MAX_INPUTS; index++) {
		if (writer->varying_locations[index] == location)
			return 1;
	}

	/* The kernel does not write the location. */
	return 0;
}

/* Names a stage in the log lines. */
static const char *
xe_pipeline_stage_name(
	enum drv_gpu_shader_stage stage)
{
	/* The vertex, the compute and the geometry stage by name. */
	if (stage == DRV_GPU_STAGE_VERTEX)
		return "vertex";
	if (stage == DRV_GPU_STAGE_COMPUTE)
		return "compute";
	if (stage == DRV_GPU_STAGE_GEOMETRY)
		return "geometry";

	/* Succeeded: every other stage is the fragment stage. */
	return "fragment";
}

/*
 * Reports whether a compute kernel fits the dispatch: the kernel an
 * instruction window, its push constants what a command buffer carries,
 * and its indirect data (the push data, then each thread's IDs) a slot.
 */
static int
xe_pipeline_compute_fits(
	const struct xe_shader_binary *binary)
{
	uint32_t invocations;
	uint32_t data_bytes;

	/* The kernel takes a whole instruction window. */
	if (binary->code_bytes > XE_GFX_INSTRUCTION_BYTES)
		return 0;

	/* The push constants come from the command buffer's block. */
	if (binary->push_constant_bytes > XE_GFX_PUSH_BYTES)
		return 0;

	/* The compiler refused larger groups; one past the device's limit is inconsistent. */
	invocations = binary->local_size[0] * binary->local_size[1] * binary->local_size[2];
	if (invocations == 0U || invocations > DRV_GPU_SPIRV_MAX_GROUP_INVOCATIONS)
		return 0;

	/* The indirect data fits the slot's room for it. */
	data_bytes = (binary->cross_thread_regs + binary->group_threads * binary->per_thread_regs) * binary->grf_bytes;
	if (data_bytes > XE_GFX_COMPUTE_DATA_BYTES)
		return 0;

	/* Succeeded: the dispatch can place the kernel. */
	return 1;
}

/* Returns the lowest view of a subpass's view mask; view 0 for a pass of one view. */
static uint32_t
xe_pipeline_first_view(
	uint32_t view_mask)
{
	uint32_t view;

	/* The lowest bit set. */
	for (view = 0U; view < XE_GFX_MAX_VIEWS; view++) {
		if ((view_mask & (1U << view)) != 0U)
			return view;
	}

	/* A pass of one view renders view 0. */
	return 0U;
}
