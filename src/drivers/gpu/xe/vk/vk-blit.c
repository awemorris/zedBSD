/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Rectangles on the GPU: the copies, scaled blits, clears and resolves the
 * recorded transfer and render pass commands are made of.
 *
 * A rectangle has no vertex kernel: the vertex fetcher writes each VUE
 * itself ([header][position][one attribute]) from three vertices in the
 * slot, and the setup feeds the attribute to one of four pixel kernels
 * the executor builds from IR with its own compiler:
 *
 *   fill     colour = the attribute; for a clear the attribute is the
 *            clear value at every vertex
 *   copy     colour = texture(source, attribute); the attribute is the
 *            normalized source coordinate, sampled nearest or linear
 *   resolve  colour = the mean of four samples of the multisampled source
 *            at the texel the attribute names, sample k & m for k = 0 to
 *            3, where m (the attribute's third value) is the samples less
 *            one: a two-sample source gives each sample twice
 *   fetch    colour = one sample of the multisampled source, the one the
 *            attribute's third value names, at the texel it names
 *
 * The two multisample kernels read the sample through the sampler's
 * multisample fetch, which knows the Tile64 layout of the samples: no
 * sample is read or written by the CPU.  Their attribute is the source
 * coordinate in texels, interpolated across the rectangle, so a pixel's
 * centre falls inside the texel it copies; the rectangles are the same
 * size.  A rectangle writes the samples of a multisampled destination that
 * its sample mask lets through: every sample for a fill, the sample read
 * for a fetch.
 *
 * The positions are in screen space: the clipper passes them through and
 * the viewport transform is off for a rectangle list.
 */

#include "vk-batch.h"
#include "vk-genxml.h"
#include "vk-genxml-3d.h"
#include "vk-gen.h"
#include "vk-genxml-gen125.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-internal.h"
#include "vk-math.h"
#include "vk-session.h"
#include "vk-state.h"
#include "vk-surface.h"
#include "../compiler/compiler.h"
#include "../session.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/* How many rectangles are logged even when they succeed. */
#define XE_VK_BLIT_LOGGED_RECTANGLES	4U

/* The float bits of 0.25, the weight of each of the resolve kernel's four samples, and of 0.5. */
#define XE_VK_BLIT_FLOAT_QUARTER	0x3e800000U
#define XE_VK_BLIT_FLOAT_HALF		0x3f000000U

/* The samples the resolve kernel fetches and averages. */
#define XE_VK_BLIT_RESOLVE_SAMPLES	4U

/* The IR values of the multisample kernels' inputs: u, v, and the sample (or the samples less one). */
#define XE_VK_BLIT_VALUE_U		0U
#define XE_VK_BLIT_VALUE_V		1U
#define XE_VK_BLIT_VALUE_EXTRA		2U

/*
 * The R32G32B32A32_FLOAT surface format each of a rectangle's three vertex
 * elements is fetched as.
 *
 * Value referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (SURFACE_FORMAT R32G32B32A32_FLOAT).
 */
#define XE_VK_BLIT_FORMAT_RGBA32F	0x000U

/*
 * 3DSTATE_CLIP dword 1 bit 10 and 3DSTATE_SF dword 1 bit 10, the statistics
 * enables; 3DSTATE_CLIP dword 2 bit 9, the guardband clip test; 3DSTATE_SF
 * dword 2 bits 30:29, the URB dereference block size of 32 entries; and
 * 3DSTATE_VS dword 7 bit 10, the statistics enable of a stage left off.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (3DSTATE_CLIP, 3DSTATE_SF, 3DSTATE_VS).
 */
#define XE_VK_BLIT_STATISTICS		(1U << 10)
#define XE_VK_BLIT_CLIP_GUARDBAND	(1U << 9)
#define XE_VK_BLIT_SF_DEREF_32		(1U << 29)
#define XE_VK_BLIT_VS_STATISTICS_DWORD	7U

/*
 * The BLEND_STATE_ENTRY's second dword: the post-blend and the pre-blend
 * colour clamps on, clamped to the render target's format.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (BLEND_STATE_ENTRY: Post-Blend Color Clamp Enable, Pre-Blend Color Clamp
 * Enable, Color Clamp Range).
 */
#define XE_VK_BLIT_BLEND_CLAMPS	(1U | (1U << 1) | (XE2_COLORCLAMP_RTFORMAT << 2))

/*
 * One rectangle: the device it is drawn on, its kernel and what the log calls it, the destination
 * surface and rectangle, the source and its rectangle (none for a fill),
 * the clear value of a fill, the filter and mirroring of a copy
 * (XE_GFX_RECT_*), nonzero when the attribute is the source coordinate in
 * texels (the multisample kernels), the value the attribute carries after
 * the coordinate, and the samples of the destination it writes.
 */
struct xe_blit_job {
	/* The device the rectangle is drawn on: its MOCS and its URB. */
	const struct xe_vk_device *vk;
	const struct xe_shader_binary *kernel;
	const char *what;
	const struct xe_gfx_surface *dst;
	const struct xe_gfx_rect *dst_rect;
	const struct xe_gfx_surface *src;
	const struct xe_gfx_rect *src_rect;
	const uint32_t *clear;
	int flags;
	int texels;
	uint32_t extra;
	uint32_t sample_mask;
};

/*
 * The fill, copy, resolve and fetch kernels.
 *
 * They are compiled by the first rectangle and kept for the life of the
 * kernel; every session and every device shares them, which holds while
 * one generation of GPU is driven: a device of another generation is
 * refused (drv_xe_gfx_rect_prepare()).  A NULL kernel has not been
 * compiled yet.
 * XXX: the kernels belong to the device and should be released with it.
 */
static struct xe_shader_binary *xe_blit_fill_kernel;
static struct xe_shader_binary *xe_blit_copy_kernel;
static struct xe_shader_binary *xe_blit_resolve_kernel;
static struct xe_shader_binary *xe_blit_fetch_kernel;

/*
 * How many rectangles have been logged.
 *
 * The first few are logged whether they succeed or not, every failure is
 * logged, and the count only grows.
 * XXX: shared by every device and session rather than kept by its owner.
 */
static unsigned xe_blit_logged;

static int xe_blit_compile(const struct xe_eu_target *target, int copy, struct xe_shader_binary **result);
static int xe_blit_compile_multisample(const struct xe_eu_target *target, int resolve, struct xe_shader_binary **result);
static uint32_t xe_blit_fetch_sample(struct drv_gpu_shader_ir_inst *instructions, uint32_t *count, uint32_t run, uint32_t sample, uint32_t dst);
static int xe_blit_run(struct xe_vk_session *session, const struct xe_blit_job *job);
static int xe_blit_window(struct xe_vk_session *session, struct xe_gfx_session *work, const struct xe_shader_binary *kernel, struct xe_gfx_op_space *space);
static int xe_blit_record(const struct xe_gfx_op_space *space, const struct xe_blit_job *job);
static int xe_blit_check_rect(const struct xe_gfx_surface *surface, const struct xe_gfx_rect *rect);
static int xe_blit_write_state(uint8_t *slot, const struct xe_blit_job *job);
static void xe_blit_write_vertices(uint8_t *slot, const struct xe_blit_job *job);
static void xe_blit_build_batch(const struct xe_gfx_op_space *space, const struct xe_blit_job *job, const struct xe_gfx_kernels *kernels);
static uint32_t xe_blit_samples(const struct xe_gfx_surface *surface);
static void xe_blit_log(const struct xe_blit_job *job, int error);

/*
 * Compiles the fill, copy, resolve and fetch kernels once, and makes the
 * session's objects.
 *
 * Returns the compiler's error, or ENOSPC when the session's objects cannot
 * be made.
 */
int
drv_xe_gfx_rect_prepare(
	struct xe_vk_session *session)
{
	struct xe_gfx_session *work;
	int error;

	/* Compiles the fill kernel the first time. */
	if (xe_blit_fill_kernel == NULL) {
		error = xe_blit_compile(session->vk->shader_target, 0, &xe_blit_fill_kernel);
		if (error != 0) {
			kern_logf("xe: vk: the fill kernel does not compile: %d\n", error);
			return error;
		}
	}

	/* Compiles the copy kernel the first time. */
	if (xe_blit_copy_kernel == NULL) {
		error = xe_blit_compile(session->vk->shader_target, 1, &xe_blit_copy_kernel);
		if (error != 0) {
			kern_logf("xe: vk: the copy kernel does not compile: %d\n", error);
			return error;
		}
	}

	/* Compiles the resolve kernel the first time. */
	if (xe_blit_resolve_kernel == NULL) {
		error = xe_blit_compile_multisample(session->vk->shader_target, 1, &xe_blit_resolve_kernel);
		if (error != 0) {
			kern_logf("xe: vk: the resolve kernel does not compile: %d\n", error);
			return error;
		}
	}

	/* Compiles the fetch kernel the first time, and says what the four came to. */
	if (xe_blit_fetch_kernel == NULL) {
		error = xe_blit_compile_multisample(session->vk->shader_target, 0, &xe_blit_fetch_kernel);
		if (error != 0) {
			kern_logf("xe: vk: the sample fetch kernel does not compile: %d\n", error);
			return error;
		}

		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: vk: transfer kernels compiled: fill %u bytes, copy %u bytes, resolve %u bytes, fetch %u bytes\n",
				xe_blit_fill_kernel->code_bytes,
				xe_blit_copy_kernel->code_bytes,
				xe_blit_resolve_kernel->code_bytes,
				xe_blit_fetch_kernel->code_bytes);
	}

	/*
	 * Refuses a device of another generation than the one the shared
	 * kernels were compiled for: their registers and width would not be
	 * its.
	 */
	error = drv_xe_vk_gen_check_binary(session->vk->gen, xe_blit_fill_kernel);
	if (error == 0)
		error = drv_xe_vk_gen_check_binary(session->vk->gen, xe_blit_copy_kernel);
	if (error == 0)
		error = drv_xe_vk_gen_check_binary(session->vk->gen, xe_blit_resolve_kernel);
	if (error == 0)
		error = drv_xe_vk_gen_check_binary(session->vk->gen, xe_blit_fetch_kernel);
	if (error != 0) {
		kern_logf("xe: vk: the transfer kernels were compiled for another generation: %d\n", error);
		return error;
	}

	/* Makes the session's objects. */
	work = drv_xe_gfx_session_get(session);
	if (work == NULL)
		return ENOSPC;

	/* Succeeded: the kernels and the session's objects exist. */
	return 0;
}

/*
 * Records one rectangle into the submission's batch, or runs it to its end
 * on the GPU outside a submission: the recorded clears, copies and blits.
 *
 * A copy of src_rect of `src` into dst_rect of `dst` when src is not NULL
 * (scaled with the filter and mirrored as `flags` says), or a fill of
 * dst_rect with the four words of `clear`, on every sample of a
 * multisampled destination.  Both rectangles must be non-empty and lie
 * inside their surfaces.  The first few rectangles and every failed one
 * are logged.  Returns EINVAL for a rectangle or a surface that cannot be
 * drawn, ENOSPC when it does not fit a batch, or the error of the
 * kernels' preparation or of a GPU run.
 */
int
drv_xe_gfx_rect(
	struct xe_vk_session *session,
	const struct xe_gfx_surface *dst,
	const struct xe_gfx_rect *dst_rect,
	const struct xe_gfx_surface *src,
	const struct xe_gfx_rect *src_rect,
	const uint32_t clear[4],
	int flags)
{
	struct xe_blit_job job;
	int error;

	/* Makes sure the kernels exist before one is named. */
	error = drv_xe_gfx_rect_prepare(session);
	if (error != 0)
		return error;

	/* A copy runs the copy kernel and a fill the fill kernel, on every sample the destination has. */
	kern_memset(&job, 0, sizeof(job));
	job.vk = session->vk;
	job.kernel = xe_blit_fill_kernel;
	job.what = "fill";
	if (src != NULL) {
		job.kernel = xe_blit_copy_kernel;
		job.what = "copy";
	}
	job.dst = dst;
	job.dst_rect = dst_rect;
	job.src = src;
	job.src_rect = src_rect;
	job.clear = clear;
	job.flags = flags;
	job.sample_mask = (1U << xe_blit_samples(dst)) - 1U;

	/* Records or runs the rectangle. */
	error = xe_blit_run(session, &job);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Records the resolve of a rectangle of a multisampled colour surface into
 * the submission's batch, or runs it outside a submission.
 *
 * Each pixel of dst_rect of `dst` (one sample) is the mean of the samples
 * of the matching pixel of src_rect of `src`.  The rectangles have the
 * same size.  Returns what drv_xe_gfx_rect() returns, or EINVAL for a
 * source of one sample.
 */
int
drv_xe_gfx_resolve(
	struct xe_vk_session *session,
	const struct xe_gfx_surface *dst,
	const struct xe_gfx_rect *dst_rect,
	const struct xe_gfx_surface *src,
	const struct xe_gfx_rect *src_rect)
{
	struct xe_blit_job job;
	int error;

	/* Refuses a source of one sample, and rectangles of different sizes. */
	if (xe_blit_samples(src) < 2U)
		return EINVAL;
	if (dst_rect->w != src_rect->w || dst_rect->h != src_rect->h)
		return EINVAL;

	/* Makes sure the kernels exist before one is named. */
	error = drv_xe_gfx_rect_prepare(session);
	if (error != 0)
		return error;

	/* The resolve kernel, which masks its four sample numbers with the samples less one. */
	kern_memset(&job, 0, sizeof(job));
	job.vk = session->vk;
	job.kernel = xe_blit_resolve_kernel;
	job.what = "resolve";
	job.dst = dst;
	job.dst_rect = dst_rect;
	job.src = src;
	job.src_rect = src_rect;
	job.texels = 1;
	job.extra = xe_blit_samples(src) - 1U;
	job.sample_mask = 1U;

	/* Records or runs the rectangle. */
	error = xe_blit_run(session, &job);
	if (error != 0)
		return error;

	/* Succeeded: the resolve is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Records the copy of one sample of a rectangle of a multisampled surface
 * into the submission's batch, or runs it outside a submission.
 *
 * Each pixel of dst_rect of `dst` is sample `sample` of the matching pixel
 * of src_rect of `src`: the pixel itself of a destination of one sample,
 * the same sample of a multisampled one (whose other samples are kept).
 * The rectangles have the same size.  Returns what drv_xe_gfx_rect()
 * returns, or EINVAL for a source of one sample or a sample it does not
 * have.
 */
int
drv_xe_gfx_rect_sample(
	struct xe_vk_session *session,
	const struct xe_gfx_surface *dst,
	const struct xe_gfx_rect *dst_rect,
	const struct xe_gfx_surface *src,
	const struct xe_gfx_rect *src_rect,
	uint32_t sample)
{
	struct xe_blit_job job;
	int error;

	/* Refuses a source of one sample, a sample past its last, and rectangles of different sizes. */
	if (xe_blit_samples(src) < 2U || sample >= xe_blit_samples(src))
		return EINVAL;
	if (dst_rect->w != src_rect->w || dst_rect->h != src_rect->h)
		return EINVAL;

	/* Makes sure the kernels exist before one is named. */
	error = drv_xe_gfx_rect_prepare(session);
	if (error != 0)
		return error;

	/* The fetch kernel of the sample, into the same sample of a multisampled destination. */
	kern_memset(&job, 0, sizeof(job));
	job.vk = session->vk;
	job.kernel = xe_blit_fetch_kernel;
	job.what = "sample copy";
	job.dst = dst;
	job.dst_rect = dst_rect;
	job.src = src;
	job.src_rect = src_rect;
	job.texels = 1;
	job.extra = sample;
	job.sample_mask = 1U;
	if (xe_blit_samples(dst) > 1U)
		job.sample_mask = 1U << sample;

	/* Records or runs the rectangle. */
	error = xe_blit_run(session, &job);
	if (error != 0)
		return error;

	/* Succeeded: the sample is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Compiles the fill kernel (copy zero) or the copy kernel from IR, for the
 * instruction set of `target`.
 *
 * The fill kernel stores its four inputs (Flat) as the colour.  The copy
 * kernel loads its two inputs as a coordinate, samples set 0 binding 0 at
 * it, and stores the four sampled components.
 */
static int
xe_blit_compile(
	const struct xe_eu_target *target,
	int copy,
	struct xe_shader_binary **result)
{
	struct drv_gpu_shader_ir_inst instructions[8];
	struct drv_gpu_shader_ir_uniform uniform;
	struct drv_gpu_shader_ir_io input;
	struct drv_gpu_shader_ir ir;
	uint32_t index;
	uint32_t count;
	uint32_t first;
	int error;

	/* Starts from an empty shader. */
	kern_memset(instructions, 0, sizeof(instructions));
	kern_memset(&ir, 0, sizeof(ir));
	kern_memset(&uniform, 0, sizeof(uniform));
	kern_memset(&input, 0, sizeof(input));
	count = 0U;

	/* Produces the colour values: sampled at the coordinate for a copy, the inputs for a fill. */
	if (copy) {
		/* Loads the coordinate into values 0 and 1. */
		for (index = 0U; index < 2U; index++) {
			instructions[count].op = DRV_GPU_IR_LOAD_INPUT;
			instructions[count].dst = index;
			instructions[count].component = index;
			count++;
		}

		/* Samples set 0 binding 0 at it into values 2 to 5. */
		instructions[count].op = DRV_GPU_IR_SAMPLE;
		instructions[count].dst = 2U;
		instructions[count].src[0] = 0U;
		instructions[count].src[1] = 1U;
		count++;

		/* Declares the one sampled image. */
		uniform.kind = DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE;
		ir.uniforms = &uniform;
		ir.uniform_count = 1U;
		first = 2U;
	} else {
		/* Loads the four inputs into values 0 to 3. */
		for (index = 0U; index < 4U; index++) {
			instructions[count].op = DRV_GPU_IR_LOAD_INPUT;
			instructions[count].dst = index;
			instructions[count].component = index;
			count++;
		}

		/*
		 * The input is Flat: the provoking vertex's words reach the
		 * target bit for bit (an integer clear, a NaN pattern), which
		 * interpolating them would not keep.
		 */
		input.location = 0U;
		input.components = 4U;
		input.flat = 1U;
		ir.inputs = &input;
		ir.input_count = 1U;

		/* The colour values start at value 0. */
		first = 0U;
	}

	/* Stores the four colour values as the output. */
	for (index = 0U; index < 4U; index++) {
		instructions[count].op = DRV_GPU_IR_STORE_OUTPUT;
		instructions[count].src[0] = first + index;
		instructions[count].component = index;
		count++;
	}

	/* Completes the fragment shader. */
	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.instructions = instructions;
	ir.instruction_count = count;
	ir.value_count = first + 4U;

	/* Compiles it. */
	error = drv_xe_shader_compile_for(target, &ir, NULL, result);
	if (error != 0)
		return error;

	/* Succeeded: the kernel is compiled. */
	return 0;
}

/*
 * Compiles a multisample kernel from IR, for the instruction set of
 * `target`: the resolve kernel, or (resolve zero) the fetch kernel.
 *
 * Both load their three inputs, the source texel's u and v and a third
 * value, and turn them into integers: u and v rounded toward zero (the
 * pixel's centre lies inside its texel), the third value rounded to the
 * nearest (the same at every vertex).  The fetch kernel fetches the sample
 * the third value names from the multisampled image of set 0 binding 0 and
 * stores it.  The resolve kernel fetches samples 0 to 3, each number
 * masked with the third value (the samples less one), and stores a
 * quarter of their sum, component by component.
 */
static int
xe_blit_compile_multisample(
	const struct xe_eu_target *target,
	int resolve,
	struct xe_shader_binary **result)
{
	struct drv_gpu_shader_ir_inst instructions[96];
	struct drv_gpu_shader_ir_uniform uniform;
	struct drv_gpu_shader_ir ir;
	uint32_t replies[XE_VK_BLIT_RESOLVE_SAMPLES];
	uint32_t count;
	uint32_t index;
	uint32_t sample;
	uint32_t component;
	uint32_t sum;
	uint32_t quarter;
	uint32_t next;
	int error;

	/* Starts from an empty shader. */
	kern_memset(instructions, 0, sizeof(instructions));
	kern_memset(&uniform, 0, sizeof(uniform));
	kern_memset(&ir, 0, sizeof(ir));
	count = 0U;

	/* Loads u, v and the third value into values 0 to 2. */
	for (index = 0U; index < 3U; index++) {
		instructions[count].op = DRV_GPU_IR_LOAD_INPUT;
		instructions[count].dst = index;
		instructions[count].component = index;
		count++;
	}

	/* Value 3 is a half, value 4 the third value and a half, value 5 its integer: the nearest. */
	instructions[count].op = DRV_GPU_IR_CONST;
	instructions[count].dst = 3U;
	instructions[count].immediate = XE_VK_BLIT_FLOAT_HALF;
	count++;
	instructions[count].op = DRV_GPU_IR_FADD;
	instructions[count].dst = 4U;
	instructions[count].src[0] = XE_VK_BLIT_VALUE_EXTRA;
	instructions[count].src[1] = 3U;
	count++;
	instructions[count].op = DRV_GPU_IR_F2I;
	instructions[count].dst = 5U;
	instructions[count].src[0] = 4U;
	count++;

	/* Values 6 and 7 are the texel's u and v as integers, rounded toward zero. */
	instructions[count].op = DRV_GPU_IR_F2I;
	instructions[count].dst = 6U;
	instructions[count].src[0] = XE_VK_BLIT_VALUE_U;
	count++;
	instructions[count].op = DRV_GPU_IR_F2I;
	instructions[count].dst = 7U;
	instructions[count].src[0] = XE_VK_BLIT_VALUE_V;
	count++;
	next = 8U;

	/* The fetch kernel fetches the sample named, and stores it. */
	if (resolve == 0) {
		replies[0] = xe_blit_fetch_sample(instructions, &count, next, 5U, next + 4U);
		next += 8U;
		for (component = 0U; component < 4U; component++) {
			instructions[count].op = DRV_GPU_IR_STORE_OUTPUT;
			instructions[count].src[0] = replies[0] + component;
			instructions[count].component = component;
			count++;
		}
	} else {
		/* Fetches samples 0 to 3, each number masked with the samples less one. */
		for (sample = 0U; sample < XE_VK_BLIT_RESOLVE_SAMPLES; sample++) {
			/* The masked number: the sample, and it masked with value 5. */
			instructions[count].op = DRV_GPU_IR_ICONST;
			instructions[count].dst = next;
			instructions[count].immediate = sample;
			count++;
			instructions[count].op = DRV_GPU_IR_IAND;
			instructions[count].dst = next + 1U;
			instructions[count].src[0] = next;
			instructions[count].src[1] = 5U;
			count++;

			/* Fetches it. */
			replies[sample] = xe_blit_fetch_sample(instructions, &count, next + 2U, next + 1U, next + 6U);
			next += 10U;
		}

		/* The weight of each sample. */
		quarter = next;
		instructions[count].op = DRV_GPU_IR_CONST;
		instructions[count].dst = quarter;
		instructions[count].immediate = XE_VK_BLIT_FLOAT_QUARTER;
		count++;
		next++;

		/* Sums each component over the four samples, weighs the sum and stores it. */
		for (component = 0U; component < 4U; component++) {
			/* Adds the samples' component one after another. */
			sum = replies[0] + component;
			for (sample = 1U; sample < XE_VK_BLIT_RESOLVE_SAMPLES; sample++) {
				instructions[count].op = DRV_GPU_IR_FADD;
				instructions[count].dst = next;
				instructions[count].src[0] = sum;
				instructions[count].src[1] = replies[sample] + component;
				count++;
				sum = next;
				next++;
			}

			/* Takes a quarter of the sum. */
			instructions[count].op = DRV_GPU_IR_FMUL;
			instructions[count].dst = next;
			instructions[count].src[0] = sum;
			instructions[count].src[1] = quarter;
			count++;

			/* Stores it as the output's component. */
			instructions[count].op = DRV_GPU_IR_STORE_OUTPUT;
			instructions[count].src[0] = next;
			instructions[count].component = component;
			count++;
			next++;
		}
	}

	/* Declares the one sampled image, set 0 binding 0. */
	uniform.kind = DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE;

	/* Completes the fragment shader. */
	ir.stage = DRV_GPU_STAGE_FRAGMENT;
	ir.instructions = instructions;
	ir.instruction_count = count;
	ir.value_count = next;
	ir.uniforms = &uniform;
	ir.uniform_count = 1U;

	/* Compiles it. */
	error = drv_xe_shader_compile_for(target, &ir, NULL, result);
	if (error != 0)
		return error;

	/* Succeeded: the kernel is compiled. */
	return 0;
}

/*
 * Appends the fetch of one sample of the multisampled image of set 0
 * binding 0 to a multisample kernel's IR: the run of parameters from value
 * `run` (u and v, values 6 and 7, moved; the level 0; the sample, value
 * `sample`, moved), then the message into the four values from `dst`.
 * Returns dst.
 */
static uint32_t
xe_blit_fetch_sample(
	struct drv_gpu_shader_ir_inst *instructions,
	uint32_t *count,
	uint32_t run,
	uint32_t sample,
	uint32_t dst)
{
	uint32_t at;

	/* The parameters: u, v, the level and the sample, consecutive values. */
	at = *count;
	instructions[at].op = DRV_GPU_IR_MOVE;
	instructions[at].dst = run;
	instructions[at].src[0] = 6U;
	instructions[at + 1U].op = DRV_GPU_IR_MOVE;
	instructions[at + 1U].dst = run + 1U;
	instructions[at + 1U].src[0] = 7U;
	instructions[at + 2U].op = DRV_GPU_IR_ICONST;
	instructions[at + 2U].dst = run + 2U;
	instructions[at + 2U].immediate = 0U;
	instructions[at + 3U].op = DRV_GPU_IR_MOVE;
	instructions[at + 3U].dst = run + 3U;
	instructions[at + 3U].src[0] = sample;

	/* The fetch of a multisampled 2D image. */
	instructions[at + 4U].op = DRV_GPU_IR_TEXTURE;
	instructions[at + 4U].dst = dst;
	instructions[at + 4U].src[0] = run;
	instructions[at + 4U].src[1] = 4U;
	instructions[at + 4U].component = DRV_GPU_IR_TEXTURE_LD;
	instructions[at + 4U].image_shape = DRV_GPU_IR_IMAGE_2D | DRV_GPU_IR_IMAGE_MULTISAMPLED;
	*count = at + 5U;

	/* Succeeded: the sample's four values start at dst. */
	return dst;
}

/*
 * Records one rectangle into the submission's batch, or runs it outside a
 * submission: finds its kernel's window, takes its slot and its room in
 * the batch, and writes it.  The first few rectangles and every failed one
 * are logged.  Returns EINVAL for a rectangle or a surface that cannot be
 * drawn, ENOSPC when it does not fit a batch, or the error of a GPU run.
 */
static int
xe_blit_run(
	struct xe_vk_session *session,
	const struct xe_blit_job *job)
{
	struct xe_gfx_session *work;
	struct xe_gfx_op_space space;
	int error;

	/* Finds the kernel's instruction window. */
	work = session->gfx;
	error = xe_blit_window(session, work, job->kernel, &space);
	if (error != 0) {
		xe_blit_log(job, error);
		return error;
	}

	/* Takes the rectangle's slot and its room in the batch. */
	error = drv_xe_gfx_op_begin(session, work, &space);
	if (error != 0) {
		xe_blit_log(job, error);
		return error;
	}

	/* Writes the rectangle's state and commands. */
	error = xe_blit_record(&space, job);

	/* A recorded rectangle may write a buffer that a later operation copies on the CPU as uniform data. */
	if (error == 0)
		work->transfer_pending = 1;

	/* Keeps the rectangle in the batch, or takes it back; outside a submission it runs now. */
	error = drv_xe_gfx_op_end(session, work, error);

	/* Logs a failure, and the first few rectangles whatever their outcome. */
	if (error != 0 || xe_blit_logged < XE_VK_BLIT_LOGGED_RECTANGLES)
		xe_blit_log(job, error);

	/* Reports why the rectangle failed. */
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is recorded, or has run outside a submission. */
	return 0;
}

/*
 * Finds the instruction window of one of the four kernels, placing it the
 * first time; each kernel keeps a window of its own.
 */
static int
xe_blit_window(
	struct xe_vk_session *session,
	struct xe_gfx_session *work,
	const struct xe_shader_binary *kernel,
	struct xe_gfx_op_space *space)
{
	uint32_t *window;
	uint32_t *generation;
	int error;

	/* Takes the kernel's window record. */
	if (kernel == xe_blit_copy_kernel) {
		window = &work->copy_window;
		generation = &work->copy_generation;
	} else if (kernel == xe_blit_resolve_kernel) {
		window = &work->resolve_window;
		generation = &work->resolve_generation;
	} else if (kernel == xe_blit_fetch_kernel) {
		window = &work->fetch_window;
		generation = &work->fetch_generation;
	} else {
		window = &work->fill_window;
		generation = &work->fill_generation;
	}

	/* Places the pixel kernel alone in the window: a rectangle has no vertex kernel. */
	error = drv_xe_gfx_window(session,
				  work,
				  NULL,
				  window,
				  generation,
				  NULL,
				  0U,
				  kernel->code,
				  kernel->code_bytes,
				  NULL,
				  0U,
				  space);
	if (error != 0)
		return error;

	/* Succeeded: the kernel is in its window. */
	return 0;
}

/*
 * Writes one rectangle into its slot and appends its commands to the batch,
 * the URB divided as the device's urb_kb allows.
 *
 * Returns EINVAL for a rectangle or a surface that cannot be drawn.
 */
static int
xe_blit_record(
	const struct xe_gfx_op_space *space,
	const struct xe_blit_job *job)
{
	struct xe_gfx_kernels kernels;
	int error;

	/* Refuses a destination rectangle outside its surface. */
	error = xe_blit_check_rect(job->dst, job->dst_rect);
	if (error != 0)
		return error;

	/* Refuses a source rectangle outside its surface. */
	if (job->src != NULL) {
		error = xe_blit_check_rect(job->src, job->src_rect);
		if (error != 0)
			return error;
	}

	/* Writes the surfaces, the sampler and the vertices into the slot. */
	error = xe_blit_write_state(space->slot, job);
	if (error != 0)
		return error;

	/*
	 * Describes the pixel kernel for its commands: one attribute (Flat for
	 * the fill kernel), statistics off, the kernel's payload start, its
	 * sampled images and its place.
	 */
	kern_memset(&kernels, 0, sizeof(kernels));
	kernels.varyings = 1U;
	kernels.ps_no_statistics = 1U;
	kernels.ps_grf_start = job->kernel->dispatch_grf_start;
	kernels.ps_samplers = job->kernel->sampler_count;
	kernels.ps_flat_mask = job->kernel->input_flat_mask;
	kernels.ps_offset = drv_xe_gfx_kernel_offset(space, space->kernels.ps_offset);

	/* Appends the rectangle's commands, with the URB the GuC gives. */
	xe_blit_build_batch(space, job, &kernels);

	/* Succeeded: the rectangle is written. */
	return 0;
}

/* Refuses (EINVAL) a rectangle that is empty or does not lie inside its surface. */
static int
xe_blit_check_rect(
	const struct xe_gfx_surface *surface,
	const struct xe_gfx_rect *rect)
{
	/* Refuses a rectangle that starts left of or above the surface. */
	if (rect->x < 0 || rect->y < 0)
		return EINVAL;

	/* Refuses an empty rectangle. */
	if (rect->w == 0U || rect->h == 0U)
		return EINVAL;

	/* Refuses a rectangle that runs past the right edge. */
	if ((uint32_t)rect->x + rect->w > surface->width)
		return EINVAL;

	/* Refuses a rectangle that runs past the bottom edge. */
	if ((uint32_t)rect->y + rect->h > surface->height)
		return EINVAL;

	/* Succeeded: the rectangle lies inside the surface. */
	return 0;
}

/*
 * Writes everything a rectangle's batch points at into its slot.
 *
 * Binding table entry 0 is the destination and entry 1 the source; the
 * sampler clamps to the edge with the requested filter (a multisample
 * fetch reads whole texels and no sampler); blending clamps to the
 * target's format and the depth range is [0, 1].  Returns EINVAL for a
 * surface that cannot be described.
 */
static int
xe_blit_write_state(
	uint8_t *slot,
	const struct xe_blit_job *job)
{
	struct xe_gfx_sampler sampler;
	uint32_t *surface;
	uint32_t *dynamic;
	uint32_t filter;
	int error;

	/* Locates the two heaps of the slot, which drv_xe_gfx_op_begin() cleared. */
	surface = (uint32_t *)(void *)(slot + XE_GFX_SURFACE_HEAP);
	dynamic = (uint32_t *)(void *)(slot + XE_GFX_DYNAMIC_HEAP);

	/* Points the binding table at the destination and the source. */
	surface[XE_GFX_BINDING_TABLE / 4U] = XE_GFX_RSS_TARGET;
	surface[XE_GFX_BINDING_TABLE / 4U + 1U] = XE_GFX_RSS_TEXTURE;

	/* Describes the destination. */
	error = drv_xe_gfx_surface_write(&surface[XE_GFX_RSS_TARGET / 4U],
					 job->dst,
					 drv_xe_gfx_memory_mocs(job->dst->memory, job->vk->mocs_internal),
					 0);
	if (error != 0)
		return error;

	/* Describes the source of a copy. */
	if (job->src != NULL) {
		error = drv_xe_gfx_surface_write(&surface[XE_GFX_RSS_TEXTURE / 4U],
						 job->src,
						 drv_xe_gfx_memory_mocs(job->src->memory, job->vk->mocs_internal),
						 1);
		if (error != 0)
			return error;
	}

	/*
	 * Samples with the requested filter, clamped to the edge, at LOD 0 of
	 * the source's one level: a surface here is always one level, a mip
	 * level of an image being described as a surface of its own.
	 */
	filter = VK_FILTER_NEAREST;
	if ((job->flags & XE_GFX_RECT_LINEAR) != 0)
		filter = VK_FILTER_LINEAR;
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag_filter = filter;
	sampler.min_filter = filter;
	sampler.address_u = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.address_v = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.address_w = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.mipmap_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	drv_xe_gfx_sampler_write(&dynamic[XE_GFX_DYN_SAMPLER / 4U], &sampler);
	drv_xe_gfx_sampler_border_write(&dynamic[XE_GFX_DYN_SAMPLER / 4U],
					&dynamic[XE_GFX_DYN_BORDER / 4U],
					XE_GFX_DYN_BORDER,
					&sampler);

	/* Clamps before and after blending to the target's format; the depth range ends at 1.0. */
	dynamic[(XE_GFX_DYN_BLEND / 4U) + 2U] = XE_VK_BLIT_BLEND_CLAMPS;
	dynamic[(XE_GFX_DYN_CC_VIEWPORT / 4U) + 1U] = XE_VK_FLOAT_ONE;

	/* Writes the three corners of the rectangle and their attributes. */
	xe_blit_write_vertices(slot, job);

	/* Succeeded: the slot holds everything the batch points at. */
	return 0;
}

/*
 * Writes the three vertices of a RECTLIST: the corners (x1, y1), (x0, y1)
 * and (x0, y0) of the destination rectangle.
 *
 * Each vertex is a VUE of twelve floats: a zero header, the position
 * (x, y, 0, 1) and one attribute.  The attribute of a copy is the matching
 * source corner normalized by the source extent, the opposite corner along
 * a mirrored direction (XE_GFX_RECT_MIRROR_X and _Y); that of a
 * multisample kernel the matching source corner in texels and the job's
 * extra value; that of a fill the clear value.
 */
static void
xe_blit_write_vertices(
	uint8_t *slot,
	const struct xe_blit_job *job)
{
	uint32_t attributes[3][4];
	uint32_t *vertices;
	uint32_t *vertex;
	uint32_t index;
	uint32_t x0;
	uint32_t y0;
	uint32_t x1;
	uint32_t y1;
	uint32_t source_x;
	uint32_t source_y;
	int right;
	int bottom;

	/* Takes the corners of the destination rectangle. */
	x0 = (uint32_t)job->dst_rect->x;
	y0 = (uint32_t)job->dst_rect->y;
	x1 = x0 + job->dst_rect->w;
	y1 = y0 + job->dst_rect->h;

	/* Gives every corner its attribute. */
	for (index = 0U; index < 3U; index++) {
		/* A fill carries the clear value at every corner. */
		if (job->src == NULL) {
			kern_memcpy(attributes[index], job->clear, sizeof(attributes[index]));
			continue;
		}

		/* The first corner is at the source's right edge, the first two at its bottom edge, unless mirrored. */
		right = 0;
		if (index == 0U)
			right = 1;
		if ((job->flags & XE_GFX_RECT_MIRROR_X) != 0)
			right = !right;
		bottom = 0;
		if (index < 2U)
			bottom = 1;
		if ((job->flags & XE_GFX_RECT_MIRROR_Y) != 0)
			bottom = !bottom;

		/* The corner in source pixels. */
		source_x = (uint32_t)job->src_rect->x;
		if (right != 0)
			source_x += job->src_rect->w;
		source_y = (uint32_t)job->src_rect->y;
		if (bottom != 0)
			source_y += job->src_rect->h;

		/* A multisample kernel carries the coordinate in texels and the extra value. */
		if (job->texels != 0) {
			attributes[index][0] = drv_xe_float_from_u32(source_x);
			attributes[index][1] = drv_xe_float_from_u32(source_y);
			attributes[index][2] = drv_xe_float_from_u32(job->extra);
			attributes[index][3] = 0U;
			continue;
		}

		/* A copy carries the normalized source coordinate. */
		attributes[index][0] = drv_xe_float_ratio(source_x, job->src->width);
		attributes[index][1] = drv_xe_float_ratio(source_y, job->src->height);
		attributes[index][2] = 0U;
		attributes[index][3] = 0U;
	}

	/* Writes the three vertices. */
	vertices = (uint32_t *)(void *)(slot + XE_GFX_RECT_VERTICES);
	for (index = 0U; index < 3U; index++) {
		vertex = vertices + index * (XE_GFX_RECT_VERTEX_BYTES / 4U);

		/* The first corner is at the right edge, the other two at the left. */
		if (index == 0U) {
			vertex[4] = drv_xe_float_from_u32(x1);
		} else {
			vertex[4] = drv_xe_float_from_u32(x0);
		}

		/* The first two corners are at the bottom edge, the last at the top. */
		if (index < 2U) {
			vertex[5] = drv_xe_float_from_u32(y1);
		} else {
			vertex[5] = drv_xe_float_from_u32(y0);
		}

		/* Completes the position and copies the attribute after it; the header stays zero. */
		vertex[6] = 0U;
		vertex[7] = XE_VK_FLOAT_ONE;
		kern_memcpy(&vertex[8], attributes[index], sizeof(attributes[index]));
	}
}

/*
 * Appends the commands of one rectangle to the batch.
 *
 * The 3D pipeline at the slot's bases; one vertex buffer of three vertices
 * whose three elements are VUE slots 0 (header), 1 (position) and 2 (the
 * attribute), fetched without statistics and without the geometry
 * distribution; one-slot URB entries and no push data; the vertex and the
 * other geometry stages off, so the fetcher feeds the clipper; the
 * destination's samples, of which the job's sample mask are written (the
 * rectangle rasterized at the pixel centres, each covered pixel covering
 * every sample); a screen-space rectangle with no clipping, perspective
 * divide or viewport transform; the pixel kernel with a writeable target;
 * no depth (the null depth state with what the generation adds after it);
 * the primitive with its closing flush.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/blorp/blorp_genX_exec_brw.h
 * (blorp_emit_vertex_elements(), blorp_emit_pipeline(), blorp_exec_3d():
 * a rectangle list fed by the vertex fetcher with the vertex stage off).
 */
static void
xe_blit_build_batch(
	const struct xe_gfx_op_space *space,
	const struct xe_blit_job *job,
	const struct xe_gfx_kernels *kernels)
{
	struct xe2_base_addresses bases;
	struct xe_gfx_primitive primitive;
	struct xe_gfx_batch *batch;
	const struct xe_vk_gen *gen;
	uint64_t vertices_va;
	uint32_t words[XE_VK_GEN_MAX_DEPTH_BUFFER_DWORDS];
	struct xe2_depth_surface depth;
	uint32_t index;
	uint32_t vs_dword;

	batch = space->batch;
	gen = batch->gen;

	/* Switches to 3D at the slot's bases, as a draw does. */
	kern_memset(&bases, 0, sizeof(bases));
	bases.surface = space->slot_va + XE_GFX_SURFACE_HEAP;
	bases.dynamic = space->slot_va + XE_GFX_DYNAMIC_HEAP;
	bases.instruction = space->instruction_va;
	bases.dynamic_bytes = XE_GFX_DYNAMIC_BYTES;
	bases.instruction_bytes = XE_GFX_KERNEL_BYTES;
	bases.mocs = job->vk->mocs_internal;
	bases.binding_table_pool = space->slot_va + XE_GFX_SURFACE_HEAP;
	bases.binding_table_pool_bytes = XE_GFX_SLOT_BYTES;
	drv_xe_gfx_emit_setup(batch, &bases);

	/* Describes the one vertex buffer: its MOCS, the address modify enable and the stride; the address; the size. */
	vertices_va = space->slot_va + XE_GFX_RECT_VERTICES;
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VERTEX_BUFFERS, 1U + XE2_VERTEX_BUFFER_STATE_DWORDS));
	drv_xe_batch_emit(batch,
			  XE2_VERTEX_BUFFER_L3_BYPASS_DISABLE |
			  (job->vk->mocs_internal << 16) |
			  XE2_VERTEX_BUFFER_MODIFY |
			  XE_GFX_RECT_VERTEX_BYTES);
	drv_xe_batch_emit(batch, (uint32_t)vertices_va);
	drv_xe_batch_emit(batch, (uint32_t)(vertices_va >> 32));
	drv_xe_batch_emit(batch, 3U * XE_GFX_RECT_VERTEX_BYTES);

	/* Describes three vec4 elements, one for each VUE slot, stored as they are. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VERTEX_ELEMENTS, 1U + 3U * XE2_VERTEX_ELEMENT_STATE_DWORDS));
	for (index = 0U; index < 3U; index++) {
		drv_xe_batch_emit(batch, XE2_VERTEX_ELEMENT_VALID | (XE_VK_BLIT_FORMAT_RGBA32F << 16) | (index * 16U));
		drv_xe_batch_emit(batch,
				  (XE2_VFCOMP_STORE_SRC << 28) |
				  (XE2_VFCOMP_STORE_SRC << 24) |
				  (XE2_VFCOMP_STORE_SRC << 20) |
				  (XE2_VFCOMP_STORE_SRC << 16));
	}

	/*
	 * Keeps the vertex fetch statistics off (a rectangle of the executor's
	 * own counts nothing, as its pixel stage does not), the fetch on one
	 * geometry pipe, and clears the generated values.
	 */
	drv_xe_batch_emit(batch, XE2_CMD_VF_STATISTICS << 16);
	drv_xe_batch_zero(batch, XE2_CMD_VF, XE2_VF_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_VF_SGVS, XE2_VF_SGVS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_VF_SGVS_2, XE2_VF_SGVS_2_DWORDS);

	/* Turns instancing off for every vertex element. */
	for (index = 0U; index < 3U; index++) {
		drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_INSTANCING, XE2_VF_INSTANCING_DWORDS));
		drv_xe_batch_emit(batch, index);
		drv_xe_batch_emit(batch, 0U);
	}

	/* Draws rectangle lists. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VF_TOPOLOGY, XE2_VF_TOPOLOGY_DWORDS));
	drv_xe_batch_emit(batch, XE2_3DPRIM_RECTLIST);

	/*
	 * Gives the vertex stage one-unit URB entries, which fit any URB, and
	 * points no stage at push data.
	 */
	(void)drv_xe_gfx_emit_urb(batch, 1U, 0U, job->vk->urb_kb, job->vk->mocs_internal);
	drv_xe_gfx_emit_constants(batch, 0U, 0U, 0U, 0U, 0U, 0U, job->vk->mocs_internal);

	/* Points the pipeline at the colour calculator, blend, viewport and coarse pixel state. */
	drv_xe_batch_pointer(batch, XE2_CMD_CC_STATE_POINTERS, XE_GFX_DYN_COLOR_CALC | 1U);
	drv_xe_batch_pointer(batch, XE2_CMD_BLEND_STATE_POINTERS, XE_GFX_DYN_BLEND | 1U);
	drv_xe_batch_pointer(batch, XE2_CMD_VIEWPORT_STATE_POINTERS_CC, XE_GFX_DYN_CC_VIEWPORT);
	drv_xe_batch_pointer(batch, XE2_CMD_CPS_POINTERS, XE_GFX_DYN_CPS);

	/* Renders the destination's samples (at the pixel centres), writing those of the sample mask. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_MULTISAMPLE, XE2_MULTISAMPLE_DWORDS));
	drv_xe_batch_emit(batch, drv_xe_gfx_samples_log2(xe_blit_samples(job->dst)) << XE2_MULTISAMPLE_COUNT_SHIFT);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SAMPLE_MASK, XE2_SAMPLE_MASK_DWORDS));
	drv_xe_batch_emit(batch, job->sample_mask);

	/* Leaves the vertex stage off with its statistics only; the vertex fetcher feeds the clipper. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_VS, XE2_VS_DWORDS));
	for (index = 1U; index < XE2_VS_DWORDS; index++) {
		vs_dword = 0U;
		if (index == XE_VK_BLIT_VS_STATISTICS_DWORD)
			vs_dword = XE_VK_BLIT_STATISTICS;
		drv_xe_batch_emit(batch, vs_dword);
	}

	/* Enables no other geometry stage, no stream output and no primitive replication. */
	drv_xe_batch_zero(batch, XE2_CMD_HS, gen->hs_dwords);
	drv_xe_batch_zero(batch, XE2_CMD_TE, gen->te_dwords);
	drv_xe_batch_zero(batch, XE2_CMD_DS, XE2_DS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_STREAMOUT, XE2_STREAMOUT_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_GS, XE2_GS_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_PRIMITIVE_REPLICATION, XE2_PRIMITIVE_REPLICATION_DWORDS);

	/* Clips with statistics only, and passes the screen-space positions through. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_CLIP, XE2_CLIP_DWORDS));
	drv_xe_batch_emit(batch, XE_VK_BLIT_STATISTICS);
	drv_xe_batch_emit(batch, XE_VK_BLIT_CLIP_GUARDBAND);
	drv_xe_batch_emit(batch, 0U);

	/* Sets up with statistics and no viewport transform. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_SF, XE2_SF_DWORDS));
	drv_xe_batch_emit(batch, XE_VK_BLIT_STATISTICS);
	drv_xe_batch_emit(batch, XE_VK_BLIT_SF_DEREF_32);
	drv_xe_batch_emit(batch, 0U);

	/* Rasterizes without culling. */
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_RASTER, XE2_RASTER_DWORDS));
	drv_xe_batch_emit(batch, XE2_CULLMODE_NONE << XE2_RASTER_CULL_SHIFT);
	for (index = 2U; index < XE2_RASTER_DWORDS; index++)
		drv_xe_batch_emit(batch, 0U);

	/* Programs the pixel stage for the kernel, with a writeable render target. */
	drv_xe_gfx_emit_pixel_shader(batch, kernels);
	drv_xe_batch_emit(batch, XE2_3D_HEADER(XE2_CMD_PS_BLEND, XE2_PS_BLEND_DWORDS));
	drv_xe_batch_emit(batch, XE2_PS_BLEND_HAS_WRITEABLE_RT);

	/* Turns the depth test off and describes null depth and stencil buffers. */
	drv_xe_batch_zero(batch, XE2_CMD_WM_DEPTH_STENCIL, XE2_WM_DEPTH_STENCIL_DWORDS);
	kern_memset(&depth, 0, sizeof(depth));
	depth.type = XE2_DEPTH_SURFTYPE_NULL;
	depth.format = XE2_DEPTH_FORMAT_D32_FLOAT;
	gen->pack_depth_surface(words, XE2_CMD_DEPTH_BUFFER, &depth);
	drv_xe_batch_words(batch, words, gen->depth_buffer_dwords);
	kern_memset(&depth, 0, sizeof(depth));
	depth.type = XE2_DEPTH_SURFTYPE_NULL;
	gen->pack_depth_surface(words, XE2_CMD_STENCIL_BUFFER, &depth);
	drv_xe_batch_words(batch, words, XE2_STENCIL_BUFFER_DWORDS);
	drv_xe_batch_zero(batch, XE2_CMD_HIER_DEPTH_BUFFER, XE2_HIER_DEPTH_BUFFER_DWORDS);

	/*
	 * No depth clear value: the generation takes it after the hierarchical
	 * depth buffer.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_emit_depth_stencil.c
	 * lines 300 to 310 and 445 to 455 (the clear parameters before version
	 * 20).
	 */
	if (gen->clear_params != 0)
		drv_xe_batch_zero(batch, GEN125_CMD_CLEAR_PARAMS, GEN125_CLEAR_PARAMS_DWORDS);

	/* Where the generation asks for it, a post-sync write after the depth state, to the slot's scratch quadword. */
	if (gen->depth_state_post_sync != 0U) {
		drv_xe_batch_pipe_control_write(batch,
						0U,
						XE2_PIPE_CONTROL_WRITE_IMMEDIATE,
						space->slot_va + XE_GFX_DYNAMIC_HEAP + XE_GFX_DYN_SCRATCH,
						0U);
	}

	/* Describes the one rectangle: three vertices in order, one instance. */
	kern_memset(&primitive, 0, sizeof(primitive));
	primitive.topology = XE2_3DPRIM_RECTLIST;
	primitive.vertex_count = 3U;
	primitive.instance_count = 1U;

	/* Draws the rectangle over the destination and flushes what it wrote. */
	drv_xe_gfx_emit_draw(batch, job->dst->width, job->dst->height, &primitive);
}

/* Returns the samples of a surface's pixel: its count, one when it says none. */
static uint32_t
xe_blit_samples(
	const struct xe_gfx_surface *surface)
{
	/* A surface that names no samples has one. */
	if (surface->samples == 0U)
		return 1U;

	/* Succeeded: the samples it names. */
	return surface->samples;
}

/* Logs one rectangle: what it was, where it went and how it ended. */
static void
xe_blit_log(
	const struct xe_blit_job *job,
	int error)
{
	uint32_t read_width;
	uint32_t read_height;

	/* Counts the logged rectangle; once past the first few, only failures are logged. */
	xe_blit_logged++;

	/* A copy reads its source rectangle; a fill covers its destination rectangle. */
	read_width = job->dst_rect->w;
	read_height = job->dst_rect->h;
	if (job->src != NULL) {
		read_width = job->src_rect->w;
		read_height = job->src_rect->h;
	}

	/* Says what the rectangle was and how it ended: a failure for everyone, a success only for a reader of the diagnostics. */
	if (error != 0) {
		kern_logf("xe: vk: GPU %s %ux%u -> %ux%u at (%d,%d) of a %ux%u surface of %u samples: %d\n",
			  job->what,
			  read_width,
			  read_height,
			  job->dst_rect->w,
			  job->dst_rect->h,
			  job->dst_rect->x,
			  job->dst_rect->y,
			  job->dst->width,
			  job->dst->height,
			  xe_blit_samples(job->dst),
			  error);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: vk: GPU %s %ux%u -> %ux%u at (%d,%d) of a %ux%u surface of %u samples: %d\n",
				job->what,
				read_width,
				read_height,
				job->dst_rect->w,
				job->dst_rect->h,
				job->dst_rect->x,
				job->dst_rect->y,
				job->dst->width,
				job->dst->height,
				xe_blit_samples(job->dst),
				error);
	}
}
