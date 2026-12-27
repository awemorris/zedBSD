/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types every part of the Vulkan executor shares.
 *
 * The executor decodes the Vulkan command stream that libvulkan submits
 * through the GPU node (the zedBSD GPU command protocol, uapi/gpu-op.h) and
 * turns it into work for the device's generation (vk-gen.h).  This header
 * holds the executor's device and session.  The wire cursors, the
 * per-command arena and the record codec are the GPU core's
 * (drv_i915_wire_*, i915_vkc_*; see i915/vk/vk-codec.h), shared by every
 * Intel executor.  Types private to one part are defined inside that part.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_INTERNAL_H
#define DRIVERS_GPU_XE_VK_VK_INTERNAL_H

#include "../../i915/vk/vk-internal.h"

#include <kern/lock.h>
#include <uapi/gpu-op.h>
#include <stddef.h>
#include <stdint.h>

struct xe_device;
struct xe_eu_target;
struct xe_vk_gen;
struct xe_session;
struct xe_user_object;
struct xe_gfx_memory;
struct xe_gfx_session;
struct xe_object_table;

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* The size of the scratch one command decodes its records into. */
#define XE_VK_ARENA_BYTES		(256U * 1024U)

/* The largest capset the executor reports, in 32-bit words (at least 156 bytes). */
#define XE_VK_CAPSET_WORDS		64U

/*
 * The kinds of object the object table tells apart.
 *
 * The same wire identity may name objects of two kinds, so every lookup
 * names the kind it expects.
 */
enum xe_vk_object_kind {
	XE_VK_OBJ_NONE = 0,
	XE_VK_OBJ_INSTANCE,
	XE_VK_OBJ_PHYSICAL_DEVICE,
	XE_VK_OBJ_DEVICE,
	XE_VK_OBJ_QUEUE,
	XE_VK_OBJ_MEMORY,
	XE_VK_OBJ_BUFFER,
	XE_VK_OBJ_BUFFER_VIEW,
	XE_VK_OBJ_IMAGE,
	XE_VK_OBJ_IMAGE_VIEW,
	XE_VK_OBJ_SAMPLER,
	XE_VK_OBJ_DESCRIPTOR_SET_LAYOUT,
	XE_VK_OBJ_DESCRIPTOR_POOL,
	XE_VK_OBJ_DESCRIPTOR_SET,
	XE_VK_OBJ_PIPELINE_LAYOUT,
	XE_VK_OBJ_PIPELINE,
	XE_VK_OBJ_SHADER_MODULE,
	XE_VK_OBJ_RENDER_PASS,
	XE_VK_OBJ_FRAMEBUFFER,
	XE_VK_OBJ_COMMAND_POOL,
	XE_VK_OBJ_COMMAND_BUFFER,
	XE_VK_OBJ_FENCE,
	XE_VK_OBJ_SEMAPHORE,
	XE_VK_OBJ_EVENT,
	XE_VK_OBJ_QUERY_POOL,
	XE_VK_OBJ_SWAPCHAIN,
	XE_VK_OBJ_VIDEO_SESSION,
	XE_VK_OBJ_VIDEO_SESSION_PARAMETERS,
	XE_VK_OBJ_KIND_COUNT
};

/*
 * The executor of one xe device.
 *
 * It is attached before the GPU node is published and detached after the
 * node is withdrawn, so every session it serves opened and closed within
 * its lifetime.
 */
struct xe_vk_device {
	/* The hardware device the executor serves. */
	struct xe_device *xe;

	/* Every Vulkan object the sessions of this device created, by kind and identity. */
	struct xe_object_table *objects;

	/*
	 * Every live VkDeviceMemory of the device's sessions, newest first, and
	 * the lock of the list: a session's command stream, another session's
	 * and a blob's attach or detach change or search it at once on
	 * different CPUs.
	 */
	struct xe_gfx_memory *memories;
	struct mutex memories_lock;

	/*
	 * The URB's size in KiB the GuC's hardware configuration table gives,
	 * read once when the executor attaches; zero when the table has none,
	 * and the draws then take the fallback size (vk-state.c).
	 */
	uint32_t urb_kb;

	/*
	 * The table of the commands the device's generation writes
	 * differently (vk-gen.h) and the compiler's target for its kernels
	 * (compiler.h), chosen once when the executor attaches from the
	 * graphics IP version.  Both are NULL for a generation the executor
	 * writes no commands for: the device's capset and command streams
	 * are then refused (ENOTSUP), while the node stays for its display.
	 */
	const struct xe_vk_gen *gen;
	const struct xe_eu_target *shader_target;

	/*
	 * The MOCS field values (the index into the device's MOCS table
	 * shifted left by one) of the executor's own state and buffers,
	 * cached; of images another process or the display reads; and of
	 * memory read uncached.  Taken when the executor attaches from the
	 * graphics IP's mocs_internal, mocs_external and
	 * mocs_executor_uncached.  Xe2: 2, 2 and 0.  Graphics 12.70 to
	 * 12.74: 2, 28 and 10.
	 */
	uint32_t mocs_internal;
	uint32_t mocs_external;
	uint32_t mocs_uncached;

	/*
	 * Nonzero when the device offers Vulkan video decode: its generation's
	 * table writes video commands and the media GT has its first video
	 * decoder.  Set once when the executor attaches; it gates the NV12
	 * pictures, the second queue family and every video command.
	 */
	int video;

	/* The capset libvulkan reads before it opens the node, and its length in bytes. */
	uint32_t capset[XE_VK_CAPSET_WORDS];
	uint32_t capset_bytes;
};

/*
 * The executor's side of one open of the GPU node.
 *
 * It wraps the node session (its address space and contexts) from the
 * node's open to its close.
 */
struct xe_vk_session {
	/* The executor the session belongs to. */
	struct xe_vk_device *vk;

	/* The node session whose address space the session draws into. */
	struct xe_session *gpu;

	/* The scratch the session's commands decode their records into. */
	struct i915_wire_arena arena;

	/* What the session's work keeps between submissions; NULL until the first. */
	struct xe_gfx_session *gfx;

	/* The batches handed to the GPU so far (counted before each runs). */
	uint64_t gpu_sends;

	/*
	 * How deep the command streams being run are nested, and the bytes the
	 * current frame has copied for them.  The GPU core admits one operation
	 * of a session at a time, so one frame uses them at once.
	 */
	uint32_t stream_depth;
	uint64_t stream_copied;
};

int drv_xe_vk_errno(int vk_result);

#endif
