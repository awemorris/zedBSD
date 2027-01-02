/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of the render paths' session objects, shared by vk-state.c,
 * vk-draw.c and vk-blit.c.
 *
 * The state object is a row of slots, one for each operation (a draw or a
 * rectangle) of the batch in progress.  A slot holds every heap its
 * operation points at, at fixed offsets from the slot's start; each
 * operation programs STATE_BASE_ADDRESS at its own slot, so the offsets
 * inside the heaps are the pointers the state packets carry, and a draw and
 * a rectangle must agree on every offset here.
 *
 *   0x0000  surface state heap: the binding table, the render target's
 *           surface state, then one surface state per sampled texture;
 *           the vertex and the geometry stage's binding tables and texture
 *           surface states after the other render targets'
 *   0x1000  dynamic state heap: colour calc, blend, viewports, scissor,
 *           coarse pixel state and the samplers (the vertex and the
 *           geometry stage's samplers at 0x3100, in what the post-sync
 *           writes leave of their page)
 *   0x2000  the vertex stage's push data (absolute address in
 *           3DSTATE_CONSTANT_VS): push constants, then uniform blocks
 *   0x2400  the pixel stage's push data, laid out the same way
 *   0x2800  the three vertices of a rectangle
 *   0x2c00  the geometry stage's push data, laid out the
 *           same way
 *   0x3000  scratch for the post-sync writes
 *
 * The kernel object is filled from its start with instruction windows, each
 * the instruction heap of the operations that run one set of kernels: the
 * vertex kernel at 0, the geometry kernel after it and the pixel kernel
 * after that, each at the next kernel alignment, and threads that only end
 * themselves everywhere else.  A window is as large as its kernels need, so
 * large pipelines and many small ones share the object.  A pipeline's
 * kernels, and the rectangle kernels, are placed in a window once and found
 * there by every later operation.
 */

#ifndef DRIVERS_GPU_I915_VK_VK_HEAP_H
#define DRIVERS_GPU_I915_VK_VK_HEAP_H

#include <stdint.h>

/* The size of one operation's slot, and how many legacy slots the state object has. */
#define I915_GFX_SLOT_BYTES		0x4000U
#define I915_GFX_SLOTS			256U

/* Packed fast-path state arena sizes (surface + dynamic fit in 64KB windows for STATE_BASE_ADDRESS). */
#define I915_GFX_PACK_WINDOW_BYTES	0x10000U
#define I915_GFX_SURF_STRIDE		0x0580U
#define I915_GFX_DYN_STRIDE		0x0500U
#define I915_GFX_SURF_ARENA_OFFSET	(I915_GFX_SLOTS * I915_GFX_SLOT_BYTES)
#define I915_GFX_SURF_ARENA_BYTES	(16U * 1024U * 1024U)
#define I915_GFX_DYN_ARENA_OFFSET	(I915_GFX_SURF_ARENA_OFFSET + I915_GFX_SURF_ARENA_BYTES)
#define I915_GFX_DYN_ARENA_BYTES	(16U * 1024U * 1024U)
#define I915_GFX_PUSH_ARENA_OFFSET	(I915_GFX_DYN_ARENA_OFFSET + I915_GFX_DYN_ARENA_BYTES)
#define I915_GFX_PUSH_ARENA_BYTES	(8U * 1024U * 1024U)

/* The total size of the state object. */
#define I915_GFX_STATE_BYTES		(I915_GFX_PUSH_ARENA_OFFSET + I915_GFX_PUSH_ARENA_BYTES)

/*
 * The surface state base, and the offsets from it: the binding table, the
 * first render target's surface state, and texture n's at RSS_TEXTURE + n *
 * RSS_BYTES for the MAX_TEXTURES textures a pixel kernel may sample.
 */
#define I915_GFX_SURFACE_HEAP		0x0000U
#define I915_GFX_BINDING_TABLE		0x0000U
#define I915_GFX_RSS_TARGET		0x0080U
#define I915_GFX_RSS_TEXTURE		0x00c0U
#define I915_GFX_RSS_BYTES		0x0040U
#define I915_GFX_MAX_TEXTURES		16U

/* The surface states of render targets 1 to 3 (I915_SHADER_RT_BTI), after the textures'. */
#define I915_GFX_RSS_EXTRA_TARGET	0x04c0U

/*
 * The vertex and the geometry stage's binding tables, and their texture n's
 * surface state at RSS + n * RSS_BYTES (entry 1 + n of the table, as the
 * pixel stage's), MAX_TEXTURES each.
 */
#define I915_GFX_VS_BINDING_TABLE	0x0580U
#define I915_GFX_VS_RSS_TEXTURE		0x0600U
#define I915_GFX_GS_BINDING_TABLE	0x0a00U
#define I915_GFX_GS_RSS_TEXTURE		0x0a80U

/* The dynamic state base, and the offsets from it. */
#define I915_GFX_DYNAMIC_HEAP		0x1000U
#define I915_GFX_DYN_COLOR_CALC		0x0000U
#define I915_GFX_DYN_BLEND		0x0040U
#define I915_GFX_DYN_CC_VIEWPORT	0x0080U
#define I915_GFX_DYN_SF_CLIP_VIEWPORT	0x00c0U
#define I915_GFX_DYN_SCISSOR		0x0100U
#define I915_GFX_DYN_CPS		0x0180U

/* The samplers, SAMPLER_BYTES apart, one per texture. */
#define I915_GFX_DYN_SAMPLER		0x0200U
#define I915_GFX_SAMPLER_BYTES		16U

/* The samplers' border colours, BORDER_BYTES apart (64-byte aligned), one per texture. */
#define I915_GFX_DYN_BORDER		0x0400U
#define I915_GFX_BORDER_BYTES		64U

/*
 * The vertex and the geometry stage's samplers and their border colours,
 * laid out as the pixel stage's, past the post-sync writes' first bytes
 * (I915_GFX_SCRATCH) to the slot's end.
 */
#define I915_GFX_DYN_VS_SAMPLER		0x2100U
#define I915_GFX_DYN_GS_SAMPLER		0x2200U
#define I915_GFX_DYN_VS_BORDER		0x2400U
#define I915_GFX_DYN_GS_BORDER		0x2800U

/*
 * The push data of the vertex, the pixel and the geometry stage, addressed
 * absolutely by 3DSTATE_CONSTANT_VS, _PS and _GS, at most PUSH_DATA_BYTES
 * each; the geometry stage's follows the rectangle's vertices.
 */
#define I915_GFX_PUSH_BUFFER		0x2000U
#define I915_GFX_PS_PUSH_BUFFER		0x2400U
#define I915_GFX_GS_PUSH_BUFFER		0x2c00U
#define I915_GFX_PUSH_DATA_BYTES	0x0400U

/* The three vertices of a rectangle, twelve floats each. */
#define I915_GFX_RECT_VERTICES		0x2800U
#define I915_GFX_RECT_VERTEX_BYTES	48U

/* Where the post-sync writes of the depth workaround land. */
#define I915_GFX_SCRATCH		0x3000U

/*
 * The most one set of kernels takes in an instruction window, and the
 * alignment of a kernel in it: a kernel start pointer (3DSTATE_VS, _GS and
 * _PS dword 1) drops the low six bits.  2 MiB is half of the kernel object,
 * so other sets stay in place beside one of the largest size; a kernel of
 * a physically based material with shadows is about 200 KiB.  The
 * instruction buffer size of STATE_BASE_ADDRESS is programmed as large as
 * it goes, so a window of any size is addressable.  A compute kernel, or a
 * blit's, has a window to itself.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen120.xml (3DSTATE_VS
 * Kernel Start Pointer, bits 63:6).
 */
#define I915_GFX_INSTRUCTION_BYTES	0x200000U
#define I915_GFX_KERNEL_ALIGN		64U

/*
 * Where one set of kernels sits in its instruction window: the offset of
 * the vertex, the geometry and the pixel kernel from the window's start,
 * and where the last of them ends.  A stage without a kernel takes no room
 * (its offset is where the next kernel starts), so its stage must be off.
 */
struct i915_gfx_kernel_layout {
	uint32_t vs_offset;
	uint32_t gs_offset;
	uint32_t ps_offset;
	uint32_t bytes;
};

/*
 * Lays out a vertex, a geometry and a pixel kernel of the given sizes (0
 * for a stage without one) one after another in an instruction window,
 * each at the kernel alignment.  Returns nonzero when all three fit the
 * window, with their offsets in `layout`, and 0 when they do not.
 */
static inline int
i915_gfx_kernel_layout(
	uint32_t vs_bytes,
	uint32_t gs_bytes,
	uint32_t ps_bytes,
	struct i915_gfx_kernel_layout *layout)
{
	uint32_t end;

	/* No kernel larger than the window fits; this also keeps the sums below from wrapping. */
	if (vs_bytes > I915_GFX_INSTRUCTION_BYTES)
		return 0;
	if (gs_bytes > I915_GFX_INSTRUCTION_BYTES)
		return 0;
	if (ps_bytes > I915_GFX_INSTRUCTION_BYTES)
		return 0;

	/* The vertex kernel starts the window. */
	layout->vs_offset = 0U;
	end = vs_bytes;

	/* The geometry kernel starts at the first aligned offset after the vertex kernel. */
	layout->gs_offset = (end + I915_GFX_KERNEL_ALIGN - 1U) & ~(I915_GFX_KERNEL_ALIGN - 1U);
	end = layout->gs_offset + gs_bytes;

	/* The pixel kernel starts at the first aligned offset after the geometry kernel. */
	layout->ps_offset = (end + I915_GFX_KERNEL_ALIGN - 1U) & ~(I915_GFX_KERNEL_ALIGN - 1U);
	end = layout->ps_offset + ps_bytes;

	/* The set ends where the pixel kernel does. */
	layout->bytes = end;

	/* The three fit when they take no more than one set may. */
	return end <= I915_GFX_INSTRUCTION_BYTES;
}

/* The size of the kernel object. */
#define I915_GFX_KERNEL_BYTES		0x400000U

/*
 * The alignment of a window in the kernel object, which is that of the
 * instruction base address a dispatch makes of it, and the room left after
 * a window's last kernel, which instruction fetch may read ahead into.
 */
#define I915_GFX_WINDOW_ALIGN		4096U
#define I915_GFX_WINDOW_GUARD		1024U

/* Returns how much of the kernel object the window of a laid out set of kernels takes. */
static inline uint32_t
i915_gfx_window_bytes(
	const struct i915_gfx_kernel_layout *layout)
{
	uint32_t end;

	/* The kernels and the room after them, up to where the next window may start. */
	end = layout->bytes + I915_GFX_WINDOW_GUARD;
	return (end + I915_GFX_WINDOW_ALIGN - 1U) & ~(I915_GFX_WINDOW_ALIGN - 1U);
}

/*
 * The size of the batch object the operations of a submission are written
 * into, and the room one operation may take at most; an operation that
 * does not find that much room left first runs what is recorded.
 */
#define I915_GFX_BATCH_BYTES		(8U * 1024U * 1024U)
#define I915_GFX_OP_MAX_DWORDS		4096U

/*
 * The largest vertex shader thread count of the target (intel_device_info
 * max_vs_threads of Alder Lake-P GT2).
 *
 * XXX: a property of the device, not of the render path; it belongs to the
 * device information and is fixed here for the one target.
 */
#define I915_GFX_MAX_VS_THREADS		546U

/*
 * The largest geometry shader thread count of the target (intel_device_info
 * max_gs_threads of Gen12, GFX12_HW_INFO).
 *
 * XXX: a property of the device fixed here for the one target, as above.
 */
#define I915_GFX_MAX_GS_THREADS		336U

/*
 * The thread ids the scratch memory of a stage has to cover: the vertex
 * stage's thread limit, and the pixel stage's, which on Gen12 is 128
 * threads per PSD on each of the 8 subslices of every slice present.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (init_max_scratch_ids, max_vs_threads, max_wm_threads).
 */
#define I915_GFX_VS_SCRATCH_IDS			I915_GFX_MAX_VS_THREADS
#define I915_GFX_PS_SCRATCH_IDS_PER_SLICE	(128U * 8U)

/*
 * The session's scratch buffer: an unused first page, so no stage's
 * scratch pointer is zero, then the vertex stage's part, the pixel
 * stage's, the compute stage's and the geometry stage's, each
 * page-aligned.  A draw whose kernels spill makes the buffer
 * the general state base, whose size is 4 GiB less a page.
 */
#define I915_GFX_SCRATCH_GUARD			4096U
#define I915_GFX_SCRATCH_ALIGN			4096U
#define I915_GFX_GENERAL_STATE_BYTES		0xfffff000ULL

/*
 * The thread ids the scratch memory of the compute stage has to cover on
 * Gen12: 16 * 8 ids a subslice, and 6 subslices for a GT2 whatever the
 * fuses left.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (init_max_scratch_ids).
 */
#define I915_GFX_CS_SCRATCH_IDS			(16U * 8U * 6U)

/*
 * The thread ids the scratch memory of the geometry stage has to cover:
 * its thread limit, as for the vertex stage.
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c
 * (init_max_scratch_ids, max_gs_threads).
 */
#define I915_GFX_GS_SCRATCH_IDS			I915_GFX_MAX_GS_THREADS

/*
 * Where a dispatch writes in its slot, as offsets from the
 * dynamic state base (the slot's dynamic heap): the interface descriptor,
 * the three group counts gl_NumWorkGroups reads, and the CURBE -- the
 * cross-thread push data, then each thread's own -- which may take up to
 * the slot's post-sync scratch (I915_GFX_SCRATCH).
 */
#define I915_GFX_DYN_INTERFACE			0x0000U
#define I915_GFX_DYN_GROUP_COUNTS		0x0040U
#define I915_GFX_DYN_CURBE			0x1000U
#define I915_GFX_CURBE_BYTES			(I915_GFX_SCRATCH - I915_GFX_DYNAMIC_HEAP - I915_GFX_DYN_CURBE)

/*
 * The Gen12 MOCS table entry the render paths use for their surfaces,
 * vertex buffers and state: index 3, uncached (see GEN12_MOCS()).  Gen9's
 * uncached entry is index 0; the render paths take the version's through
 * drv_i915_gfx_mocs_uncached().
 */
#define I915_MOCS_UNCACHED_INDEX	3U

/*
 * The Gen12 MOCS table entry of a colour target the display may scan out:
 * index 61, L3 write-back and LLC uncached.
 */
#define I915_MOCS_DISPLAY_INDEX		61U

#endif
