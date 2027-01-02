/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of the objects a session's operations write: the state
 * object's slots, the kernel object's instruction windows and the batch
 * object.
 *
 * Each operation (a draw, a rectangle, a dispatch) takes one slot of the
 * state object for everything it points the GPU at -- its binding tables
 * and surface states, its dynamic state, its push data, a dispatch's
 * indirect data -- and appends its commands to the batch.  The state
 * bases are the slot's, so every offset below is from the slot's start
 * (the surface heap) or from its dynamic heap.  The objects lie below
 * 4 GiB in the session's address space, where a compute thread's 32-bit
 * address of its indirect data reaches.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_HEAP_H
#define DRIVERS_GPU_XE_VK_VK_HEAP_H

#include <stdint.h>

/* One slot of the state object, and how many slots it has. */
#define XE_GFX_SLOT_BYTES		0x8000U
#define XE_GFX_SLOTS			128U
#define XE_GFX_STATE_BYTES		(XE_GFX_SLOTS * XE_GFX_SLOT_BYTES)

/*
 * The surface heap, from the slot's start (the surface state base): the
 * pixel (or compute) kernel's binding table and the vertex kernel's, then
 * the surface states of the render targets and of the textures, 64 bytes
 * each.  A binding table entry is a surface state's offset from the base.
 */
#define XE_GFX_SURFACE_HEAP		0x0000U
#define XE_GFX_BINDING_TABLE		0x0000U
#define XE_GFX_VS_BINDING_TABLE	0x0080U
#define XE_GFX_RSS_BYTES		0x0040U
#define XE_GFX_RSS_TARGET		0x0100U
#define XE_GFX_RSS_EXTRA_TARGET	0x0140U
#define XE_GFX_MAX_TEXTURES		16U
#define XE_GFX_RSS_TEXTURE		0x0200U
#define XE_GFX_VS_RSS_TEXTURE		0x0600U

/*
 * The dynamic heap (the dynamic state base), and where in it each state
 * lies: the colour calculator, blend, the viewports and the scissor; the
 * pixel (or compute) kernel's samplers and their border colours, then the
 * vertex kernel's; the group counts (then the base group) a compute
 * kernel reads as its system buffer; the coarse pixel state of a draw (all
 * zeros: no coarse shading); and a quadword a draw's post-sync writes go
 * to.
 */
#define XE_GFX_DYNAMIC_HEAP		0x1000U
#define XE_GFX_DYNAMIC_BYTES		0x1000U
#define XE_GFX_DYN_COLOR_CALC		0x0000U
#define XE_GFX_DYN_BLEND		0x0040U
#define XE_GFX_DYN_CC_VIEWPORT		0x0080U
#define XE_GFX_DYN_SF_CLIP_VIEWPORT	0x00c0U
#define XE_GFX_DYN_SCISSOR		0x0100U
#define XE_GFX_DYN_SAMPLER		0x0200U
#define XE_GFX_SAMPLER_BYTES		16U
#define XE_GFX_DYN_VS_SAMPLER		0x0300U
#define XE_GFX_DYN_BORDER		0x0400U
#define XE_GFX_BORDER_BYTES		64U
#define XE_GFX_DYN_VS_BORDER		0x0800U
#define XE_GFX_DYN_GROUP_COUNTS	0x0c00U
#define XE_GFX_DYN_CPS			0x0c40U
#define XE_GFX_DYN_SCRATCH		0x0c80U

/* The push data of the vertex, the pixel and the geometry kernel, and the vertices of a rectangle. */
#define XE_GFX_PUSH_BUFFER		0x2000U
#define XE_GFX_PS_PUSH_BUFFER		0x2400U
#define XE_GFX_PUSH_DATA_BYTES		0x0400U
#define XE_GFX_RECT_VERTICES		0x2800U
#define XE_GFX_RECT_VERTEX_BYTES	48U
#define XE_GFX_GS_PUSH_BUFFER		0x2c00U

/*
 * A dispatch's indirect data: the push data, then each thread's local IDs
 * (vk-compute.h), for a group of up to 1024 invocations.
 */
#define XE_GFX_COMPUTE_DATA		0x3000U
#define XE_GFX_COMPUTE_DATA_BYTES	(XE_GFX_SLOT_BYTES - XE_GFX_COMPUTE_DATA)

/*
 * The kernel object, filled from its start with instruction windows: each
 * holds the kernels of one draw (vertex, then pixel, then geometry when it
 * has one) or one dispatch, each at a 64-byte aligned offset, and is as
 * large as they need.  One set of kernels takes at most half of the object
 * (XE_GFX_INSTRUCTION_BYTES), so others stay in place beside one of the
 * largest size.  A window starts at a page, and some room is left after its
 * last kernel, which instruction fetch may read ahead into.
 */
#define XE_GFX_INSTRUCTION_BYTES	0x200000U
#define XE_GFX_KERNEL_ALIGN		64U
#define XE_GFX_KERNEL_BYTES		0x400000U
#define XE_GFX_WINDOW_ALIGN		4096U
#define XE_GFX_WINDOW_GUARD		1024U

/* The batch object, and the most dwords one operation writes. */
#define XE_GFX_BATCH_BYTES		(1024U * 1024U)
#define XE_GFX_OP_MAX_DWORDS		4096U

/*
 * Where a window's kernels start: the vertex kernel at the window's
 * start, the pixel kernel at the first aligned offset after it and the
 * geometry kernel (when there is one) at the first aligned offset after
 * that; and where the last of them ends.
 */
struct xe_gfx_kernel_layout {
	uint32_t vs_offset;
	uint32_t ps_offset;
	uint32_t gs_offset;
	uint32_t bytes;
};

/*
 * Lays a vertex, a pixel and a geometry kernel (gs_bytes zero for none)
 * out in one window.  Returns nonzero when all fit.
 */
static inline int
xe_gfx_kernel_layout(
	uint32_t vs_bytes,
	uint32_t ps_bytes,
	uint32_t gs_bytes,
	struct xe_gfx_kernel_layout *layout)
{
	uint32_t end;

	/* No kernel larger than the window fits; this also keeps the sums below from wrapping. */
	if (vs_bytes > XE_GFX_INSTRUCTION_BYTES)
		return 0;
	if (ps_bytes > XE_GFX_INSTRUCTION_BYTES)
		return 0;
	if (gs_bytes > XE_GFX_INSTRUCTION_BYTES)
		return 0;

	/* The vertex kernel starts the window, the pixel kernel follows it aligned, the geometry kernel that. */
	layout->vs_offset = 0U;
	layout->ps_offset = (vs_bytes + XE_GFX_KERNEL_ALIGN - 1U) & ~(XE_GFX_KERNEL_ALIGN - 1U);
	end = layout->ps_offset + ps_bytes;
	layout->gs_offset = (end + XE_GFX_KERNEL_ALIGN - 1U) & ~(XE_GFX_KERNEL_ALIGN - 1U);
	if (gs_bytes != 0U)
		end = layout->gs_offset + gs_bytes;

	/* All fit when they take no more than one set may. */
	layout->bytes = end;
	if (end > XE_GFX_INSTRUCTION_BYTES)
		return 0;

	/* Succeeded: the kernels have their offsets. */
	return 1;
}

/* Returns how much of the kernel object the window of a laid out set of kernels takes. */
static inline uint32_t
xe_gfx_window_bytes(
	const struct xe_gfx_kernel_layout *layout)
{
	uint32_t end;

	/* The kernels and the room after them, up to where the next window may start. */
	end = layout->bytes + XE_GFX_WINDOW_GUARD;
	return (end + XE_GFX_WINDOW_ALIGN - 1U) & ~(XE_GFX_WINDOW_ALIGN - 1U);
}

#endif
