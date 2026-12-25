/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* FIFO native preparation owns every uploaded input independently of public Vulkan identities. */
#ifndef KERN_DRIVERS_GPU_BCM2711_VULKAN_NATIVE_DRAW_H
#define KERN_DRIVERS_GPU_BCM2711_VULKAN_NATIVE_DRAW_H

#include "drivers/gpu/videocore/native-storage.h"
#include "drivers/gpu/videocore/native-bin.h"
#include "drivers/gpu/videocore/v3d-job.h"
#include "drivers/gpu/videocore/vk/vulkan-uniform.h"

/* Each canonical slot needs at most one image and one descriptor allocation, plus three code/uniform pairs and fetch/default/shader storage. */
#define BCM2711_VULKAN_DRAW_STORAGE (BCM2711_VULKAN_PIPELINE_SETS * BCM2711_VULKAN_LAYOUT_BINDINGS * 2U + 9U)

/* The most storage buffer ranges a draw's vertex programs may write. */
#define BCM2711_VULKAN_DRAW_STORED 8U

/* One converted raster belongs to the draw that allocated it; a pass may borrow it until whole-pass retirement. */
struct bcm2711_vulkan_native_texture_copy {
	const struct bcm2711_vulkan_resource *image;
	/* Where in the image the texture's raster starts: a picture's planes are two textures of one image. */
	uint64_t offset;
	struct bcm2711_native_storage *pixels;
	/* A space-owned snapshot lends pixels to this draw, which holds one use of it until it retires. */
	struct bcm2711_native_snapshot *snapshot;
	/* The texture formatting unit fills pixels from the raster image when the pass runs, before its draws. */
	bool convert;
	struct bcm2711_v3d_tfu_job tfu;
	/* The mip levels converted: level 0 by tfu, the smaller ones by bcm2711_vulkan_native_mip_job. */
	uint32_t levels;
	/*
	 * The array layers converted (zero or one: one), each by the same jobs
	 * moved by input_stride bytes in the image's raster and output_stride
	 * bytes in pixels for every layer after the first.
	 */
	uint32_t layers;
	uint64_t input_stride;
	uint32_t output_stride;
	/*
	 * The layers are a 3D texture's slices: a tree of them keeps each
	 * level's slices together (bcm2711_vulkan_native_volume_job places
	 * each), and one level's are layers as above.
	 */
	bool volume;
};

/*
 * Draws one chunk of a pass's draw pool holds.  A chunk is one physically
 * contiguous run, kept under 64 KiB so that fragmented memory still has it.
 */
#define BCM2711_VULKAN_DRAW_CHUNK 8U

struct bcm2711_vulkan_native_draw_chunk;
struct bcm2711_vulkan_native_upload_chunk;

/*
 * A pass's draws come from chunks of BCM2711_VULKAN_DRAW_CHUNK draws instead
 * of one kernel allocation each, and their small uploads (texture and shader
 * records, uniform streams, defaults, vertex fetch) are carved from shared
 * upload chunks instead of one mapped page each.  The pass releases both
 * after releasing every draw.  Only the controller-serialized pass owner
 * touches it.
 */
struct bcm2711_vulkan_native_draw_pool {
	struct bcm2711_vulkan_native_draw_chunk *chunks;
	struct bcm2711_vulkan_native_upload_chunk *uploads;
};

/* One complete draw owns its uploads and borrows earlier immutable pass inputs; the pass retains all draws through uncertainty. */
struct bcm2711_vulkan_native_draw {
	/* The enclosing pass links fully owned draw roots; individual release never traverses this link. */
	struct bcm2711_vulkan_native_draw *next;
	/* The pass pool whose chunk holds this draw, or NULL for a draw allocated on its own. */
	struct bcm2711_vulkan_native_draw_pool *pool;
	struct bcm2711_v3d_space *space;
	struct bcm2711_native_storage *storage[BCM2711_VULKAN_DRAW_STORAGE];
	struct bcm2711_vulkan_native_binding bindings[BCM2711_VULKAN_PIPELINE_SETS][BCM2711_VULKAN_LAYOUT_BINDINGS];
	/* Earlier draws belong to the same unsubmitted pass; this construction-only link is cleared before publication. */
	const struct bcm2711_vulkan_native_draw *earlier;
	struct bcm2711_vulkan_native_texture_copy textures[BCM2711_VULKAN_PIPELINE_SETS * BCM2711_VULKAN_LAYOUT_BINDINGS];
	uint32_t texture_count;
	/* Exact compiled objects identify immutable code; storage belongs to this or an earlier retained draw. */
	const struct bcm2711_shader_binary *programs[3];
	struct bcm2711_native_storage *code[3];
	/*
	 * The memory of the storage buffers the vertex programs may write, and
	 * where each bound range starts in it: once the pass ran, each is told
	 * its bytes may have changed.
	 */
	struct bcm2711_buffer *stored[BCM2711_VULKAN_DRAW_STORED];
	uint64_t stored_offsets[BCM2711_VULKAN_DRAW_STORED];
	uint32_t stored_count;
	/* Each program's uniform stream as the CPU writes it, in the draw's uploads. */
	uint8_t *uniform_words[3];
	/*
	 * What the draw adds to the hardware's vertex id for gl_VertexIndex:
	 * the first vertex or lowest index a packed copy of its vertices
	 * moved to zero, zero when the vertices are read in place.
	 */
	uint32_t vertex_base;
	/* The view of a multiview pass the draw renders (its programs' gl_ViewIndex), zero outside multiview. */
	uint32_t view;
	/* All draws use the same immutable sixteen float (0,0,0,1) defaults. */
	struct bcm2711_native_storage *defaults;
	uint64_t bytes;
	uint32_t count;
	uint32_t shader;
	uint32_t attributes;
	/* The VCM Cache Size packet's byte for its shader (bcm2711_native_shader_vcm). */
	uint32_t vcm;
	/* The draw's vertices or indices, instances and bases, in bcm2711_native_bin's meanings. */
	uint32_t vertices;
	uint32_t instances;
	uint32_t first;
	uint32_t base_vertex;
	uint32_t base_instance;
	/* One: an indexed draw reading index_bytes of index_size indices at the GPU's index_address. */
	uint32_t indexed;
	uint32_t index_address;
	uint32_t index_bytes;
	uint32_t index_size;
	/* A space-owned 16-bit copy of the draw's 32-bit indices, of which the draw holds one use until it retires. */
	struct bcm2711_native_snapshot *index_snapshot;
	/*
	 * The draw's clip window in the framebuffer's pixels (x, y, width,
	 * height): the drawable, render area, viewport and scissor together.
	 * No pixel outside it is written; the pass renders only the tiles
	 * its draws' windows meet.
	 */
	uint32_t window[4];
	/* The pass's occlusion counter the draw adds to, plus one; zero counts nothing. */
	uint32_t occlusion;
	/* Numerical BCL state refers only to this draw or retained earlier draws in the same pass. */
	uint32_t bin_bytes;
	uint8_t bin[BCM2711_NATIVE_BIN_BYTES];
};

/* One unpublished internal texture quad borrows an actual retained source and owns copied geometry/programs until native upload finishes. */
struct bcm2711_vulkan_meta_draw {
	struct bcm2711_vulkan_pipeline pipeline;
	struct bcm2711_shader_key key;
	struct bcm2711_vulkan_resource *image;
	/* The source's mip level as an image of its own, which image points to; the primary retains the real image. */
	struct bcm2711_vulkan_resource level;
	uint32_t vertices[36];
	uint32_t viewport[6];
	uint32_t width;
	uint32_t height;
	VkRect2D area;
	VkFilter filter;
	/* Copy preserves raw channel bytes; blit instead uses the source's canonical colour interpretation. */
	bool raw;
};

int bcm2711_vulkan_native_meta_draw_create(struct bcm2711_v3d_space *space, const struct bcm2711_vulkan_meta_draw *meta, uint64_t *available, struct bcm2711_vulkan_native_draw **draw);

/*
 * Controller serialization and prior queue visibility are required; available is the remaining padded job budget.
 * Earlier draws must belong to this same pass and remain alive until the entire pass retires; NULL gives an independent draw.
 * view is the view of a multiview pass the draw renders (zero outside multiview).
 */
/* Reads an indirect draw's counts from its buffer into the prepared draw, once the work before it has retired. */
int bcm2711_vulkan_native_draw_indirect(struct bcm2711_vulkan_prepared_event *event);

int bcm2711_vulkan_native_draw_create(struct bcm2711_v3d_space *space, const struct bcm2711_vulkan_prepared_event *event, uint32_t view, uint64_t *available, const struct bcm2711_vulkan_native_draw *earlier, struct bcm2711_vulkan_native_draw_pool *pool, struct bcm2711_vulkan_native_draw **draw);

/* Frees a pass pool's chunks and releases its upload chunks; every draw from it has been released and its DMA retired. */
int bcm2711_vulkan_native_draw_pool_release(struct bcm2711_vulkan_native_draw_pool *pool);

/* true consumes/nulls all storage even when translation teardown fails; false keeps the whole root unchanged. */
int bcm2711_vulkan_native_draw_release(struct bcm2711_vulkan_native_draw **draw, bool retired);

/* Internal lowering runs only while the unpublished draw root and prepared event are protected by the controller mutex. */
int bcm2711_vulkan_native_bin_prepare(const struct bcm2711_vulkan_prepared_event *event, struct bcm2711_vulkan_native_draw *draw);

int bcm2711_vulkan_native_mip_job(const struct bcm2711_vulkan_native_texture_copy *entry, uint32_t index, struct bcm2711_v3d_tfu_job *tfu);

/* Describes the conversion of one slice of one level of a converted 3D mip tree, and the slices the level has. */
int bcm2711_vulkan_native_volume_job(const struct bcm2711_vulkan_native_texture_copy *entry, uint32_t level, uint32_t slice, struct bcm2711_v3d_tfu_job *tfu, uint32_t *slices);

#endif
