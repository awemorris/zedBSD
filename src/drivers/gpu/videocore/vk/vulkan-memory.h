/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Native device memory retains one allocation and GPU address independently of its BLOB aliases and wire identity. */
#ifndef KERN_DRIVERS_GPU_BCM2711_VULKAN_MEMORY_H
#define KERN_DRIVERS_GPU_BCM2711_VULKAN_MEMORY_H

#include "drivers/gpu/videocore/vk/vulkan-private.h"
#include <uapi/gpu-scanout.h>

/*
 * The one heap the physical query reports, and the budget every live
 * allocation declaration of all sessions shares.  Each physical run is
 * charged once, however many declarations (an export and its imports) hold
 * it.  One allocation may take all of it, which Vulkan 1.1 needs to be at
 * least 1 GiB (maxMemoryAllocationSize); the GPU's 4 GiB address space
 * holds it with the kernel's own mappings.
 */
#define BCM2711_VULKAN_MEMORY_BUDGET (1024ULL << 20)

/*
 * The memory type indices the physical query reports.  The coherent type's RAM
 * is mapped non-cacheable for the CPU.  The cached type (V3D 7.1 only) is
 * mapped cacheable, is not coherent, and is only ever written by the CPU: the
 * GPU reads it after the client's flush.  A run has one CPU mapping, so every
 * holder of it names the same type.
 */
#define BCM2711_VULKAN_MEMORY_COHERENT 0U
#define BCM2711_VULKAN_MEMORY_CACHED 1U

struct bcm2711_buffer;
struct bcm2711_v3d_view;

/* Lazy physical backing lets the first BLOB's actual placement requirements precede allocation and GPU publication. */
struct bcm2711_vulkan_memory {
	struct bcm2711_vulkan_object *device;
	struct bcm2711_v3d_view *view;
	uint64_t bytes;
	/* The budget this declaration holds itself, while it has no run; a bound declaration's charge is its run's. */
	uint64_t charged;
	uint32_t external_type;
	/* Which of the two types the declaration named; it fixes the run's CPU cache policy. */
	uint32_t memory_type;
};

bool bcm2711_vulkan_memory_type_matches(const struct bcm2711_buffer *buffer, uint32_t memory_type);
int bcm2711_vulkan_memory_dispatch(struct bcm2711_vulkan_session *session, uint32_t opcode, uint32_t requested, struct i915_wire_reader *reader, struct i915_wire_writer *reply, int *handled);
int bcm2711_vulkan_memory_blob(struct bcm2711_vulkan_session *session, const struct gpu_blob_create *request, const struct gpu_placement *placement, struct bcm2711_buffer **buffer);

#endif
