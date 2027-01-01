/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of large images, kept between frames (the GPU renderer's,
 * vulkan.c).
 *
 * An image that is large is drawn from a texture of its own, not from the
 * atlas: the atlas then holds only glyphs and small images, which fit it for a
 * long time, and a large image is copied to the GPU once, when it is first
 * drawn, however many frames show it.  A texture is kept under the serial of
 * the image it holds (the same serial is the same pixels), the rectangle of the
 * image's texels it holds and the step, the texels of the image on a side that
 * one of its texels stands for (their mean): a picture shown smaller than it is
 * takes a copy of the shown rectangle with about a texel a pixel, one shown as
 * it is or larger takes the whole image at step 1.  Its objects are the image,
 * its memory (host-visible, mapped for good), its view and the descriptor set
 * the image's instances are drawn through.  Only the drawing
 * thread touches the pool, with the renderer.
 *
 * A texture is destroyed, or given another image of the same size, only when
 * no frame that can still be running reads it: a frame that has not been
 * staged yet gives a texture up when the frame it was last drawn in is older
 * than the one being staged (the last frame has finished by then).  The
 * textures are held to a budget of bytes, which a single frame may exceed up to
 * twice, and a texture nobody drew for a while is destroyed.
 */

#ifndef KEILAND_BROWSER_PAINT_TEXTURE_H
#define KEILAND_BROWSER_PAINT_TEXTURE_H

#include "paint/gpu.h"

struct paint_canvas_target;

/*
 * A texture nobody drew for this long (microseconds), nor in this many of the
 * last frames, is destroyed: a page that was not drawn for a while keeps the
 * textures of what it shows for the frame that draws it again.
 */
#define TEXTURE_IDLE_US		10000000
#define TEXTURE_IDLE_FRAMES	2U

/* The textures of one frame's barriers are made in groups of this many. */
#define TEXTURE_BARRIERS	16U

/*
 * One image's texture: the serial of the image it holds (0 for a place that
 * holds none) and that image's lineage (img_bitmap), the step and the
 * rectangle (left, top, right, bottom, in the image's texels) it holds (0 for
 * a canvas's picture), its size in texels (rounded up), and its Vulkan
 * objects.  map
 * is where the first row is and pitch the bytes between rows.  used is the
 * frame it was last drawn in and stamp the time of that, in microseconds.
 * fresh says it is still in the layout it was made in (texture_fresh lists
 * such textures, texture_settled tells they left it), written that the host
 * wrote it since the last barrier, and live that its objects were all made.
 * canvas is the target of a canvas's picture drawn on the GPU (canvas-gpu.h;
 * NULL for an image): such an entry is counted and given up by the canvases'
 * pool, not by the textures' budget.  shared is the number of a shared image
 * imported into the place (shared-image.h; 0 for any other), which is not
 * counted in the budget either, and acquire marks a picture of it still to be
 * taken from its drawer.
 */
struct paint_gpu_texture {
	uint64_t serial;
	uint64_t lineage;
	/* Where the pixels may differ from the picture the bitmap had at changed_since, as the bitmap told when they were copied (image/image.h). */
	uint64_t changed_since;
	int changed[4];
	uint32_t step;
	int region[4];
	uint32_t width;
	uint32_t height;
	VkImage image;
	VkDeviceMemory memory;
	size_t memory_bytes;
	VkImageView view;
	VkDescriptorSet set;
	unsigned char *map;
	size_t pitch;
	uint64_t used;
	int64_t stamp;
	int fresh;
	int written;
	int live;
	struct paint_canvas_target *canvas;
	uint64_t shared;
	int acquire;
};

/*
 * The pool of textures: the table of places (an index stays the same for the
 * life of its texture, and an empty place is used again), how many textures are
 * live and the bytes of their memory, the bytes (of texels) the frame being
 * staged has copied in so far, the descriptor pool their sets come from,
 * the largest side a texture may have (0 when none can be made) and the budget
 * of bytes, which the frame being staged sets from its target.  disabled
 * says the pool could not be made: every image then goes to the atlas.
 */
struct paint_gpu_textures {
	struct wb_vector table;
	size_t count;
	size_t bytes;
	size_t frame_bytes;
	uint32_t edge;
	size_t budget;
	int disabled;
	VkDescriptorPool pool;
};

/* The textures (texture.c). */
VkResult texture_pool_open(struct paint_gpu *gpu);
void texture_pool_close(struct paint_gpu *gpu);
uint32_t texture_step(const struct paint_gpu *gpu, const struct img_bitmap *image, uint32_t step);
int texture_wanted(const struct paint_gpu *gpu, const struct img_bitmap *image, const int *rect, uint32_t step);
int texture_take(struct paint_gpu *gpu, const struct img_bitmap *image, const int *rect, uint32_t step, int exact, size_t *index, uint32_t *held);
int texture_held(struct paint_gpu *gpu, const struct img_bitmap *image);
int texture_touch(struct paint_gpu *gpu, const struct img_bitmap *image);
int texture_touch_drawn(struct paint_gpu *gpu, size_t index, uint64_t serial);
int texture_prefetch(struct paint_gpu *gpu, const struct img_bitmap *image, const int *rect, uint32_t step, size_t limit);
void texture_frame_begin(struct paint_gpu *gpu, VkExtent2D extent);
void texture_record(struct paint_gpu *gpu, VkCommandBuffer commands);
size_t texture_fresh(const struct paint_gpu *gpu, VkImage *images, size_t room);
void texture_settled(struct paint_gpu *gpu);
VkDescriptorSet texture_set(const struct paint_gpu *gpu, size_t index);
void texture_size(const struct paint_gpu *gpu, size_t index, uint32_t *width, uint32_t *height);
int texture_place(struct paint_gpu *gpu, size_t *index);
void texture_shrink(unsigned char *map, size_t pitch, const struct img_bitmap *image, const int *region, uint32_t step);
void texture_drop(struct paint_gpu *gpu, size_t index);

#endif
