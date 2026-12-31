/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the part that runs WebGPU on Vulkan: the Vulkan device of one
 * session, what its GPU lets WebGPU be, and its memory.  Only the run*.c
 * files include this.
 *
 * The level of WebGPU a device offers ("core" or "compatibility") comes from
 * what the GPU can do, not from its name: every limit, feature and texture
 * format of the level has to be there.  The limits offered are the defaults
 * of that level, never larger, so that they say little about the machine.
 *
 * A run is used by one thread at a time.  Fallible functions return 0 or an
 * errno value: ENOMEM for memory or a limit, EIO for a lost device and ENOTSUP
 * for what the GPU cannot do.
 */

#ifndef KEILAND_BROWSER_WEBGPU_RUN_INTERNAL_H
#define KEILAND_BROWSER_WEBGPU_RUN_INTERNAL_H

#include "gpu/share.h"
#include "webgpu/format.h"
#include "webgpu/limits.h"

#include <vulkan/vulkan.h>

#include <stdint.h>

/* How a run is opened. */
struct webgpu_run_options {
	struct gpu_share *share;	/* the pages' shared images: the run is on its GPU; NULL takes any GPU */
	const char *origin;		/* the site the run works for */
	int force;			/* open also on a GPU below both levels, offering its own smaller limits */
};

/* What a piece of memory is for. */
enum webgpu_memory_kind {
	WEBGPU_MEMORY_GPU,		/* buffers the GPU alone uses */
	WEBGPU_MEMORY_IMAGE,		/* optimally tiled images, kept apart from buffers */
	WEBGPU_MEMORY_UPLOAD,		/* mapped, written by the CPU */
	WEBGPU_MEMORY_READBACK		/* mapped, read by the CPU */
};

/* One VkDeviceMemory: shared by the small pieces, or one large piece's own. */
struct webgpu_memory_block;

/*
 * One piece of memory handed out by webgpu_memory_take; a zeroed one holds
 * nothing.  It is given back by webgpu_memory_give.
 */
struct webgpu_memory {
	VkDeviceMemory memory;
	VkDeviceSize offset, size;	/* where the piece is in the memory, and its bytes */
	uint8_t *mapped;		/* the piece's first byte for UPLOAD and READBACK; NULL else */
	struct webgpu_memory_block *block;
	VkMemoryPropertyFlags flags;	/* of its memory type: a flush is needed without COHERENT */
};

/* Which levels' texture formats lack something on a GPU. */
#define WEBGPU_RUN_LACKS_CORE_FORMATS	(1U << 0)
#define WEBGPU_RUN_LACKS_COMPAT_FORMATS	(1U << 1)

/* The VkFormat chosen for each texture format, and what the formats give. */
struct webgpu_run_formats {
	VkFormat chosen[WEBGPU_FORMAT_COUNT];	/* VK_FORMAT_UNDEFINED where no VkFormat serves */
	uint32_t lacking;			/* WEBGPU_RUN_LACKS_ bits */
	uint32_t optional;			/* the optional features the formats give */
};

/* What a GPU has that decides which level and features it offers. */
struct webgpu_run_facts {
	VkPhysicalDeviceLimits limits;
	VkPhysicalDeviceFeatures features;
	uint64_t heap;			/* the bytes of the largest memory heap */
	uint32_t lacking;		/* WEBGPU_RUN_LACKS_ bits */
	uint32_t optional;		/* the optional features the formats give */
};

/* What a GPU offers to WebGPU. */
struct webgpu_run_offer {
	uint32_t features;		/* WEBGPU_FEATURE_ bits */
	struct webgpu_limits limits;
	int compatibility;		/* 1 for a "compatibility" device */
};

/*
 * One session's Vulkan device.  The caller zeroes it before webgpu_run_device_open;
 * the parts above the device add their members here.
 */
struct webgpu_run {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkPhysicalDeviceLimits limits;
	VkPhysicalDeviceMemoryProperties memory;
	uint32_t features;		/* what is offered, WEBGPU_FEATURE_ bits */
	struct webgpu_limits offered;
	int compatibility;
	char vendor[16], architecture[16];	/* as GPUAdapterInfo gives them; "" when unknown */

	/* The formats (run-format.c). */
	VkFormat formats[WEBGPU_FORMAT_COUNT];

	/* The memory (run-memory.c). */
	struct webgpu_memory_block *blocks;
	uint64_t memory_used;		/* the bytes of the pieces not given back */
	uint32_t allocations;		/* the VkDeviceMemory objects that live */
};

/* Opening and closing the device (run-device.c). */
int webgpu_run_device_open(const struct webgpu_run_options *options, struct webgpu_run *run);
void webgpu_run_device_close(struct webgpu_run *run);
int webgpu_run_judge(const struct webgpu_run_facts *facts, int force, struct webgpu_run_offer *offer);
int webgpu_run_error(VkResult result);

/* The texture formats (run-format.c). */
void webgpu_run_formats(VkPhysicalDevice physical, struct webgpu_run_formats *formats);
VkFormat webgpu_run_format(const struct webgpu_run *run, enum webgpu_format format);

/* The memory (run-memory.c). */
int webgpu_memory_take(struct webgpu_run *run, const VkMemoryRequirements *requirements, enum webgpu_memory_kind kind, struct webgpu_memory *memory);
void webgpu_memory_give(struct webgpu_run *run, struct webgpu_memory *memory);
void webgpu_memory_close(struct webgpu_run *run);

#endif
