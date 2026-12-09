/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Prepared CPU graphics snapshots freeze an independently retained primary graph until confirmed native retirement. */
#ifndef KERN_DRIVERS_GPU_BCM2711_VULKAN_PREPARED_H
#define KERN_DRIVERS_GPU_BCM2711_VULKAN_PREPARED_H

#include "drivers/gpu/videocore/vk/vulkan-draw.h"

struct bcm2711_vulkan_meta_draw;

/* One native preparation point owns only consumed descriptor copies; other immutable inputs belong to the retained pending primary. */
struct bcm2711_vulkan_prepared_event {
	struct bcm2711_vulkan_prepared_event *next;
	uint32_t opcode;
	/* The independently retained primary keeps each immutable dependency record alive until native retirement. */
	const struct bcm2711_vulkan_record *record;
	const struct bcm2711_vulkan_record *pass;
	struct bcm2711_vulkan_pipeline *pipeline;
	struct bcm2711_vulkan_resource *vertices[BCM2711_VULKAN_VERTEX_BINDINGS];
	uint64_t offsets[BCM2711_VULKAN_VERTEX_BINDINGS];
	struct bcm2711_vulkan_descriptor descriptors[BCM2711_VULKAN_PIPELINE_SETS][BCM2711_VULKAN_LAYOUT_BINDINGS];
	uint32_t used[BCM2711_VULKAN_PIPELINE_SETS];
	uint32_t push[2][BCM2711_VULKAN_PUSH_WORDS];
	uint32_t viewport[6];
	VkRect2D scissor;
	/* The other dynamic states at the draw, which the pipeline reads where it declares them dynamic. */
	struct bcm2711_vulkan_dynamic dynamic;
	/* Drawable and render bounds are copied scalars; internal transfers need no fabricated public framebuffer. */
	uint32_t width;
	uint32_t height;
	VkRect2D area;
	/* Only the private meta builder supplies this temporary description; native upload retains no pointer to it. */
	const struct bcm2711_vulkan_meta_draw *meta;
	/* An indexed draw's index buffer, offset and VkIndexType, retained by the BIND record. */
	struct bcm2711_vulkan_resource *indices;
	uint64_t index_offset;
	uint32_t index_type;
	/*
	 * The draw's words: vertices, instances, first vertex, first instance;
	 * or for GPU_OP_CMD_DRAW_INDEXED indices, instances, first index,
	 * vertex offset, first instance; or for GPU_OP_CMD_DISPATCH the
	 * workgroup counts along x, y and z.  An indirect dispatch keeps its
	 * buffer and offset in vertices[0] and offsets[0], and push[0] holds
	 * a dispatch's compute-stage words.
	 */
	uint32_t draw[5];
	/*
	 * An indirect draw's buffer (NULL for a direct draw) and its record's
	 * offset: draw holds one vertex and instance until the record is read
	 * when the draw is prepared (bcm2711_vulkan_native_draw_indirect).
	 */
	struct bcm2711_vulkan_resource *indirect;
	uint64_t indirect_offset;
	/* A direct dispatch's first workgroup along x, y and z (vkCmdDispatchBase; zero for vkCmdDispatch). */
	uint32_t base[3];
	/* A draw's active occlusion query: its pool (NULL for none) and query. */
	struct bcm2711_vulkan_occlusion_pool *occlusion;
	uint32_t occlusion_query;
};

/* One distinct recorded ordinary set is kept immutable by a pending charge, including bindings a shader does not consume. */
struct bcm2711_vulkan_prepared_set {
	struct bcm2711_vulkan_prepared_set *next;
	struct bcm2711_vulkan_descriptor_set *set;
};

/* One prepared submission owns its primary reference, descriptor copies and pending charges through queue wait, DMA and uncertainty. */
struct bcm2711_vulkan_prepared_chunk;

struct bcm2711_vulkan_prepared {
	struct bcm2711_vulkan_object *command;
	struct bcm2711_vulkan_prepared_event *first;
	struct bcm2711_vulkan_prepared_event *last;
	struct bcm2711_vulkan_prepared_set *sets;
	/* The chunks the events come from, freed when the prepared graph is released. */
	struct bcm2711_vulkan_prepared_chunk *chunks;
	uint32_t bytes;
	bool pending;
	/* While the walk is inside a render pass: whether a split (a clear of its attachments, a barrier inside it, or an implied one) came before. */
	bool split_seen;
};

/* Creation/release are serialized; release is permitted only before launch or after completion/reset proves all native DMA retired. */
int bcm2711_vulkan_prepared_create(struct bcm2711_vulkan_object *command, struct bcm2711_vulkan_prepared **prepared);
int bcm2711_vulkan_prepared_release(struct bcm2711_vulkan_prepared *prepared, bool retired);

#endif
