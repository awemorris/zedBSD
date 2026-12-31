/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pictures of canvases that keep a record of their drawing
 * (canvas/canvas-log.h), drawn on the GPU (the GPU renderer's, vulkan.c).
 *
 * A canvas's picture is a color image (B8G8R8A8, premultiplied, its sides
 * rounded up to a multiple of PAINT_GPU_CANVAS_STEP) that takes one place in
 * the textures' table (texture.h), so that the page composes it like any
 * texture.  A frame draws only the runs the picture does not hold yet, over
 * what it has (a pass that loads it), or all of them over the ground color
 * (a pass that clears it).  A gradient's run is colored by a shader of its
 * own from its ramp, kept in the last rows of the pictures' place.  A run of a
 * picture drawImage placed samples the picture from another place, where each
 * part of a picture stays from frame to frame once copied there.
 *
 * The renderer's frame goes: canvas_frame_begin; canvas_target_take for each
 * canvas item the page draws (the job of what is to be drawn);
 * canvas_jobs_stage (the masks and pictures copied into the canvases' own
 * places, the instances made; a canvas that does not fit is refused and the
 * frame is staged again); canvas_targets_record (the passes, before the
 * page's own); canvas_frame_done (whether the frame was submitted).  Only the
 * drawing thread touches it, with the renderer; the last frame has finished on
 * the GPU when the next is staged.
 */

#ifndef KEILAND_BROWSER_PAINT_CANVAS_GPU_H
#define KEILAND_BROWSER_PAINT_CANVAS_GPU_H

#include "paint/gpu.h"

#include "canvas/canvas-log.h"

/* The most canvases' pictures kept at once, and the bytes of them kept between frames (a frame that needs more may hold up to twice as many). */
#define PAINT_GPU_CANVASES_MAX		32U
#define PAINT_GPU_CANVAS_BUDGET		((size_t)128U * 1024U * 1024U)

/* A picture's sides are rounded up to a multiple of this many pixels, so that the framebuffers have few shapes. */
#define PAINT_GPU_CANVAS_STEP		64U

/* The place the masks are read from: the glyphs' band from the top, then the band of the other shapes, which every frame fills anew. */
#define PAINT_GPU_CANVAS_MASKS_WIDTH	2048U
#define PAINT_GPU_CANVAS_MASKS_HEIGHT	3072U
#define PAINT_GPU_CANVAS_GLYPHS_HEIGHT	2048U

/*
 * The side of the place the pictures of the runs are read from, which every
 * frame fills anew, and its last rows, one for each gradient's ramp (as wide
 * as the place).
 */
#define PAINT_GPU_CANVAS_SHEET_SIDE	2048U
#define PAINT_GPU_CANVAS_RAMPS		128U

/* The side of the place the pictures drawImage placed are read from, which keeps them from frame to frame. */
#define PAINT_GPU_CANVAS_RESIDENT_SIDE	2048U

/* A quad of one color, without a mask, at least this large is drawn without blending. */
#define PAINT_GPU_CANVAS_FLAT_AREA	4096

/* The pipelines a canvas's quads are drawn by; from ATOP on, a picture laid by a compositing mode, each made when first drawn. */
#define CANVAS_PIPELINE_MASK		0
#define CANVAS_PIPELINE_CLEAR		1
#define CANVAS_PIPELINE_PICTURE		2
#define CANVAS_PIPELINE_FLAT		3
#define CANVAS_PIPELINE_GRADIENT	4
#define CANVAS_PIPELINE_IMAGE		5
#define CANVAS_PIPELINE_TEXTURE		6
#define CANVAS_PIPELINE_ATOP		7
#define CANVAS_PIPELINE_UNDER		8
#define CANVAS_PIPELINE_OUT		9
#define CANVAS_PIPELINE_LIGHTER		10
#define CANVAS_PIPELINE_XOR		11
#define CANVAS_PIPELINES		12

struct paint_gpu_texture;

/*
 * One quad as the vertex shader reads it (one instance): its rectangle in
 * pixels, the texel at its top left with the texels a pixel moves (z: 1 or
 * 0), and its color premultiplied by its alpha and coverage.  A part of a
 * placed picture has instead the point of the place its edges read and the
 * texels a pixel moves (texel), whether it is smoothed and its coverage
 * (color), and the picture's texels in the place (part).
 */
struct paint_canvas_instance {
	float rect[4];
	float texel[4];
	float color[4];
	float part[4];
};

/*
 * One place the shaders of the canvases read (the masks', or the pictures'):
 * a linear image the host writes, mapped for good, with its set.  fresh says
 * it is still in the layout it was made in, written that the host wrote it
 * since the last barrier.
 */
struct paint_canvas_store {
	VkFormat format;
	uint32_t width;
	uint32_t height;
	VkImage image;
	VkDeviceMemory memory;
	size_t memory_bytes;
	VkImageView view;
	VkDescriptorSet set;
	unsigned char *map;
	size_t pitch;
	int fresh;
	int written;
};

/*
 * Shelves in a band of a store: rows top to bottom (from top up to bottom, up
 * to width texels wide), each as tall as its tallest rectangle.  x, y and
 * height are where the next rectangle goes.
 */
struct paint_canvas_shelf {
	uint32_t top;
	uint32_t bottom;
	uint32_t width;
	uint32_t x;
	uint32_t y;
	uint32_t height;
};

/*
 * A kept mask placed in the glyphs' band: the mask's serial (0 for an empty
 * slot), where it is, and how many masks were placed before it.
 */
struct paint_canvas_glyph {
	uint64_t serial;
	uint32_t x;
	uint32_t y;
	size_t order;
};

/*
 * The picture of a canvas in its texture's place: whether it holds the runs
 * up to end, and the end the job of the frame being staged draws to (pending).
 */
struct paint_canvas_target {
	VkFramebuffer framebuffer;
	uint64_t end;
	int valid;
	int pending;
	uint64_t pending_end;
};

/*
 * What one frame draws into one target: the runs from first on, over the
 * ground (clear) or over what is there, in area (left, top, right, bottom);
 * its draws.
 */
struct paint_canvas_job {
	size_t texture;
	const struct canvas_frame *frame;
	uint64_t first;
	int clear;
	int area[4];
	size_t draw_first;
	size_t draw_count;
	int recorded;
};

/*
 * Instances drawn one after the other by one pipeline; a gradient's draw by
 * the fill and its ramp's row too (NULL and 0 otherwise).
 */
struct paint_canvas_draw {
	int pipeline;
	const struct canvas_fill *fill;
	uint32_t row;
	size_t first;
	size_t count;
};

/*
 * What the canvases' pictures are drawn with, made when the first canvas is
 * met: the passes, the pipelines, the places the shaders read, the table of
 * the glyphs placed, the instances' buffer, the frame's staging, and the
 * count and bytes of the pictures with their limits.  disabled says it could
 * not be made: canvases are then drawn by the CPU.
 */
struct paint_canvases {
	int disabled;
	/* The largest side a picture may have. */
	uint32_t edge;
	VkRenderPass pass_clear;
	VkRenderPass pass_load;
	VkPipelineLayout layout;
	/* The gradient pipeline's: the masks' and the pictures' sets, and the fragment shader's words. */
	VkPipelineLayout gradient_layout;
	VkPipeline pipelines[CANVAS_PIPELINES];
	VkSampler sampler;
	VkDescriptorPool pool;
	struct paint_canvas_store masks;
	struct paint_canvas_store pictures;
	struct paint_canvas_shelf glyphs;
	struct paint_canvas_shelf tiles;
	struct paint_canvas_shelf sheet;
	/* The serials of the ramps in the pictures' place, in the order of their rows. */
	uint64_t ramps[PAINT_GPU_CANVAS_RAMPS];
	size_t ramp_count;
	/* The place of the placed pictures' parts, its shelves and where each part is (by its key). */
	struct paint_canvas_store residents;
	struct paint_canvas_shelf resident_shelf;
	struct canvas_keys resident_keys;
	struct paint_canvas_glyph *table;
	size_t table_capacity;
	size_t table_count;
	VkBuffer instances;
	VkDeviceMemory instance_memory;
	size_t instance_memory_bytes;
	void *instance_map;
	size_t instance_capacity;
	/* The frame's instances (struct paint_canvas_instance), draws and jobs. */
	struct wb_vector staged;
	struct wb_vector draws;
	struct wb_vector jobs;
	size_t count;
	size_t bytes;
	size_t count_max;
	size_t bytes_max;
};

/* The canvases' pictures (canvas-gpu.c). */
unsigned paint_gpu_canvas_edge(VkPhysicalDevice physical, int forced);
void canvas_pool_close(struct paint_gpu *gpu);
void canvas_frame_begin(struct paint_gpu *gpu);
int canvas_target_take(struct paint_gpu *gpu, const struct img_bitmap *image, size_t *index);
int canvas_jobs_stage(struct paint_gpu *gpu);
void canvas_frame_reset(struct paint_gpu *gpu);
void canvas_targets_record(struct paint_gpu *gpu, VkCommandBuffer commands);
void canvas_frame_done(struct paint_gpu *gpu, int submitted);
size_t canvas_fresh(const struct paint_gpu *gpu, VkImage *images, size_t room);
void canvas_settled(struct paint_gpu *gpu);
void canvas_target_release(struct paint_gpu *gpu, struct paint_gpu_texture *texture);

#endif
