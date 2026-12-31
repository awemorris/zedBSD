/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pool of the textures of large images (texture.h): the objects of each
 * texture, the pixels copied into it, and the budget and the order in which
 * textures are given up.
 */

#include "paint/canvas-gpu.h"
#include "paint/layer.h"
#include "paint/texture.h"

#include "base/stats.h"

#include <stdlib.h>
#include <string.h>

/* The most texels of an image read along each side of a step to make one texel of a shrunk texture. */
#define TEXTURE_SAMPLES		4U

/* How many times the step is doubled when there is no room for a texture at the one asked for. */
#define TEXTURE_COARSER		3U

static VkResult texture_create(struct paint_gpu *gpu, struct paint_gpu_textures *textures, uint32_t width, uint32_t height, struct paint_gpu_texture *texture);
static void texture_destroy(struct paint_gpu *gpu, struct paint_gpu_textures *textures, struct paint_gpu_texture *texture);
static int texture_slot(struct paint_gpu_textures *textures, size_t *index);
static int texture_oldest(const struct paint_gpu_textures *textures, uint64_t before, size_t *index);
static uint32_t texture_round(uint32_t value);
static void texture_region(const struct img_bitmap *image, const int *rect, uint32_t step, int *region);
static void texture_texels(const int *region, uint32_t step, uint32_t *across, uint32_t *down);
static int texture_find(const struct paint_gpu_textures *textures, uint64_t serial, const int *region, uint32_t step, int finer, size_t *index);
static int texture_room(const struct paint_gpu_textures *textures, uint64_t frame, size_t need);
static int texture_make(struct paint_gpu *gpu, const struct img_bitmap *image, const int *rect, uint32_t step, int64_t now, size_t *index);
static int texture_patchable(const struct paint_gpu_texture *texture, const struct img_bitmap *image, uint32_t step);
static void texture_fill(struct paint_gpu *gpu, struct paint_gpu_texture *texture, const struct img_bitmap *image, const int *part, const int *region, uint32_t step, int64_t now);
static void texture_shrink(struct paint_gpu_texture *texture, const struct img_bitmap *image, const int *region, uint32_t step);
static uint32_t texture_mean(const uint32_t *samples, uint32_t count);

/*
 * Makes the pool of textures for a renderer: the descriptor pool the textures'
 * sets come from, and the largest side the device takes for the textures'
 * format.  When it cannot be made the pool is switched off (every image goes to
 * the atlas) and the Vulkan error is reported; gpu->operation names the call.
 * The renderer is not made to fail by it.
 */
VkResult
texture_pool_open(
	struct paint_gpu *gpu)
{
	struct paint_gpu_textures *textures;
	VkImageFormatProperties properties;
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	uint32_t edge;
	VkResult error;

	/* The pool's own table; without memory for it there are no textures. */
	textures = calloc(1U, sizeof(*textures));
	if (textures == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	wb_vector_init(&textures->table, sizeof(struct paint_gpu_texture));
	textures->budget = PAINT_GPU_TEXTURE_BUDGET;
	gpu->textures = textures;

	/* The largest side the device takes for a linear sampled image of the texture's format, and the renderer's own limit. */
	memset(&properties, 0, sizeof(properties));
	gpu->operation = "vkGetPhysicalDeviceImageFormatProperties";
	error = vkGetPhysicalDeviceImageFormatProperties(gpu->physical, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0U, &properties);
	if (error != VK_SUCCESS) {
		textures->disabled = 1;
		return error;
	}
	edge = properties.maxExtent.width;
	if (properties.maxExtent.height < edge)
		edge = properties.maxExtent.height;
	if (edge > PAINT_GPU_TEXTURE_EDGE)
		edge = PAINT_GPU_TEXTURE_EDGE;
	edge -= edge % PAINT_GPU_TEXTURE_STEP;
	if (edge == 0U) {
		textures->disabled = 1;
		return VK_ERROR_FEATURE_NOT_PRESENT;
	}
	textures->edge = edge;

	/* The sets: one for each texture the table may hold, freed one by one when a texture goes. */
	memset(&pool_size, 0, sizeof(pool_size));
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = PAINT_GPU_TEXTURES_MAX + PAINT_GPU_SHARED_MAX;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets = PAINT_GPU_TEXTURES_MAX + PAINT_GPU_SHARED_MAX;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	gpu->operation = "vkCreateDescriptorPool";
	error = vkCreateDescriptorPool(gpu->device, &pool, NULL, &textures->pool);
	if (error != VK_SUCCESS) {
		textures->disabled = 1;
		return error;
	}

	/* Succeeded: textures can be taken. */
	return VK_SUCCESS;
}

/*
 * Destroys every texture and the descriptor pool, once the device has finished
 * with them.
 */
void
texture_pool_close(
	struct paint_gpu *gpu)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t index;

	/* No pool was made. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* Each texture's objects. */
	for (index = 0; index < textures->table.count; index++) {
		texture = wb_vector_at(&textures->table, index);
		texture_destroy(gpu, textures, texture);
	}

	/* The pool's objects, then the pool. */
	if (textures->pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(gpu->device, textures->pool, NULL);
	wb_vector_release(&textures->table);
	free(textures);
	gpu->textures = NULL;
}

/*
 * The step an image shown with step texels to a pixel is drawn at from a texture:
 * that one, or 1 for a picture that is drawn again (a video's or a canvas's)
 * while all its texels fit half the budget, so that only the changed ones are
 * copied into it.
 */
uint32_t
texture_step(
	const struct paint_gpu *gpu,
	const struct img_bitmap *image,
	uint32_t step)
{
	const struct paint_gpu_textures *textures;
	uint32_t width;
	uint32_t height;

	/* A picture that was never drawn again, or no pool: the step as it is. */
	textures = gpu->textures;
	if (textures == NULL || image->serial == image->lineage)
		return step;

	/* All its texels, when a texture of them fits. */
	width = texture_round((uint32_t)image->width);
	height = texture_round((uint32_t)image->height);
	if (width <= textures->edge && height <= textures->edge && (size_t)width * (size_t)height * 4U <= textures->budget / 2U)
		return 1U;

	/* Succeeded: it is shrunk as any other picture. */
	return step;
}

/*
 * Says whether an image is drawn from a texture of its own at a step, rect
 * being the rectangle of its texels that is shown (left, top, right, bottom):
 * the pool is on, the image has pixels and a serial to be known by, the
 * texture of the step has at least PAINT_GPU_TEXTURE_TEXELS_MIN texels, and it
 * (the sides rounded up) fits the device's limit and half the budget.
 */
int
texture_wanted(
	const struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const int *rect,
	uint32_t step)
{
	const struct paint_gpu_textures *textures;
	uint64_t texels;
	uint32_t across;
	uint32_t down;
	uint32_t width;
	uint32_t height;
	int region[4];

	/* No pool, or one that is off. */
	textures = gpu->textures;
	if (textures == NULL || textures->disabled || textures->edge == 0U)
		return 0;

	/* An image with no pixels (a video's stand-in), or no serial to know it by, goes the atlas's way. */
	if (image->pixels == NULL || image->serial == 0U)
		return 0;
	if (image->width <= 0 || image->height <= 0)
		return 0;

	/* A small texture's picture goes into the atlas. */
	texture_region(image, rect, step, region);
	texture_texels(region, step, &across, &down);
	texels = (uint64_t)across * (uint64_t)down;
	if (texels < (uint64_t)PAINT_GPU_TEXTURE_TEXELS_MIN)
		return 0;

	/* A texture the device does not take. */
	if (across > textures->edge || down > textures->edge)
		return 0;
	width = texture_round(across);
	height = texture_round(down);
	if (width > textures->edge || height > textures->edge)
		return 0;

	/* A texture larger than half the budget would leave room for nothing else. */
	if ((size_t)width * (size_t)height * 4U > textures->budget / 2U)
		return 0;

	/* Succeeded: the image is drawn from a texture. */
	return 1;
}

/*
 * Finds the texture of an image at a step, or makes it (copying the pixels in),
 * for the frame being staged: 1 when the image is drawn from the texture at
 * *index, which holds *held texels of the image on a side in each of its own
 * (the whole image when *held is 1, otherwise the rectangle rect), 0 when it
 * goes to the atlas.  A texture of the same serial and rectangle with the same
 * step or a finer one is used, the coarsest of them, so that a picture shown
 * smaller is not made anew.  When there is no room for one at the step, a
 * coarser one is used, or one of the step doubled up to TEXTURE_COARSER times
 * is made; not with exact, for a picture that is never averaged.
 */
int
texture_take(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const int *rect,
	uint32_t step,
	int exact,
	size_t *index,
	uint32_t *held)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	uint32_t doubled;
	size_t at;
	size_t tries;
	int64_t now;
	int region[4];
	int found;
	int made;

	textures = gpu->textures;
	now = wb_stats_now_us();

	/* A texture made for this image before that is fine enough. */
	texture_region(image, rect, step, region);
	found = texture_find(textures, image->serial, region, step, 1, &at);
	if (found) {
		texture = wb_vector_at(&textures->table, at);
		texture->used = gpu->frame;
		texture->stamp = now;
		*index = at;
		*held = texture->step;
		return 1;
	}

	/* One made now at the step. */
	made = texture_make(gpu, image, rect, step, now, index);
	if (made) {
		*held = step;
		return 1;
	}

	/* A coarser copy would be an average. */
	if (exact != 0)
		return 0;

	/* No room: a coarser one there is. */
	texture_region(image, rect, step * 2U, region);
	found = texture_find(textures, image->serial, region, step, 0, &at);
	if (found) {
		texture = wb_vector_at(&textures->table, at);
		texture->used = gpu->frame;
		texture->stamp = now;
		*index = at;
		*held = texture->step;
		return 1;
	}

	/* Or one with fewer texels. */
	doubled = step;
	for (tries = 0; tries < TEXTURE_COARSER; tries++) {
		doubled *= 2U;
		made = texture_make(gpu, image, rect, doubled, now, index);
		if (made) {
			*held = doubled;
			return 1;
		}
	}

	/* No room at all: the atlas's way. */
	return 0;
}

/*
 * Says whether a texture that holds an older picture of an image's lineage
 * differs from the image only where the image says its pixels changed since
 * the serial changed_since: the texture's picture is that one or a later one,
 * and older than the image's (the changes are counted from changed_since on,
 * so a picture between them differs from the image only there too).  Only a
 * texture of the whole image at step 1 (the step it is filled at now as well)
 * can be patched: a shrunk one is written whole.
 */
static int
texture_patchable(
	const struct paint_gpu_texture *texture,
	const struct img_bitmap *image,
	uint32_t step)
{
	/* A shrunk texture, old or new, has no texel of the image's own. */
	if (step != 1U || texture->step != 1U)
		return 0;

	/* Nothing known of what changed: every texel may differ. */
	if (image->changed_since == 0U || image->lineage == 0U || texture->lineage != image->lineage)
		return 0;

	/* A picture older than the one the changes are counted from, or newer than the image's, may differ anywhere. */
	if (texture->serial < image->changed_since || texture->serial >= image->serial)
		return 0;

	/* Succeeded: only the changed rectangle is copied. */
	return 1;
}

/*
 * Marks every texture an image has as wanted by the frame being staged, so that
 * nothing gives them up in this frame (the screen the page scrolls to is held
 * this way): 1 when the image has one, 0 when it has none.
 */
int
texture_touch(
	struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t at;
	int64_t now;
	int found;

	/* No pool, no texture. */
	textures = gpu->textures;
	if (textures == NULL)
		return 0;

	/* Each texture made for this image holds it, at its own step. */
	now = wb_stats_now_us();
	found = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->serial != image->serial)
			continue;
		texture->used = gpu->frame;
		texture->stamp = now;
		found = 1;
	}

	/* Succeeded: whether there was one. */
	return found;
}

/*
 * Marks the texture at an index, which a command of the last frame draws, as
 * wanted by the frame being staged: 1 when it still holds the picture of the
 * serial, 0 when it does not.
 */
int
texture_touch_drawn(
	struct paint_gpu *gpu,
	size_t index,
	uint64_t serial)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;

	/* No pool, no texture. */
	textures = gpu->textures;
	if (textures == NULL || index >= textures->table.count)
		return 0;

	/* The place holds another picture now, or none. */
	texture = wb_vector_at(&textures->table, index);
	if (!texture->live || texture->serial != serial)
		return 0;

	/* Succeeded: the frame draws it. */
	texture->used = gpu->frame;
	texture->stamp = wb_stats_now_us();
	return 1;
}

/*
 * Says whether a texture holds every texel of an image (step 1), marking it as
 * wanted by the frame being staged: the image can then be staged without its
 * pixels.  A shrunk copy does not do, since a finer one would be made from them.
 */
int
texture_held(
	struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	int region[4];
	size_t at;
	int found;

	/* No pool, no texture. */
	textures = gpu->textures;
	if (textures == NULL)
		return 0;

	/* The whole image at step 1. */
	region[0] = 0;
	region[1] = 0;
	region[2] = image->width;
	region[3] = image->height;
	found = texture_find(textures, image->serial, region, 1U, 1, &at);
	if (!found)
		return 0;

	/* Succeeded: the frame draws it. */
	texture = wb_vector_at(&textures->table, at);
	texture->used = gpu->frame;
	texture->stamp = wb_stats_now_us();
	return 1;
}

/*
 * Makes a texture of an image before any frame draws it, for the image the page
 * will scroll to (rect and step as texture_take's): 1 when it was made, 0 when
 * the image goes to the atlas, has a texture fine enough already, would take the
 * frame's uploads past limit bytes (the first upload of a frame may pass it),
 * or has no room.  Room is made by giving up the least recently used textures
 * that the frame being staged does not draw, and only when they make enough
 * room for the image.
 */
int
texture_prefetch(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const int *rect,
	uint32_t step,
	size_t limit)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t slot;
	size_t victim;
	size_t need;
	size_t at;
	size_t gone_count;
	size_t gone_bytes;
	uint32_t across;
	uint32_t down;
	int region[4];
	int wanted;
	int same;
	int64_t now;
	VkResult error;

	/* An image the pool does not hold textures of. */
	wanted = texture_wanted(gpu, image, rect, step);
	if (!wanted)
		return 0;
	textures = gpu->textures;

	/* A texture made for this image before is the image, when it is fine enough (a canvas's picture is too). */
	texture_region(image, rect, step, region);
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->serial != image->serial)
			continue;
		if (texture->canvas != NULL)
			return 0;
		same = memcmp(texture->region, region, sizeof(texture->region));
		if (same == 0 && texture->step <= step)
			return 0;
	}

	/* The frame's uploads are held to the limit, except that its first may be larger. */
	texture_texels(region, step, &across, &down);
	need = (size_t)texture_round(across) * (size_t)texture_round(down) * 4U;
	if (textures->frame_bytes != 0 && textures->frame_bytes + need > limit)
		return 0;

	/* What the textures the frame does not draw would free: when it is not enough for the image, none of them is given up. */
	gone_count = 0;
	gone_bytes = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (texture->live && texture->canvas == NULL && texture->shared == 0U && texture->used < gpu->frame) {
			gone_count++;
			gone_bytes += texture->memory_bytes;
		}
	}
	if (textures->count - gone_count >= PAINT_GPU_TEXTURES_MAX || textures->bytes - gone_bytes + need > textures->budget)
		return 0;

	/* Room for one more in the table and the budget: the least recently used of them go. */
	while (textures->count >= PAINT_GPU_TEXTURES_MAX || textures->bytes + need > textures->budget) {
		if (!texture_oldest(textures, gpu->frame, &victim))
			return 0;
		texture_destroy(gpu, textures, wb_vector_at(&textures->table, victim));
	}
	if (!texture_slot(textures, &slot))
		return 0;
	texture = wb_vector_at(&textures->table, slot);
	error = texture_create(gpu, textures, texture_round(across), texture_round(down), texture);
	if (error != VK_SUCCESS) {
		texture_destroy(gpu, textures, texture);
		return 0;
	}

	/* Succeeded: the texture holds the image, which the next frame to draw it finds. */
	now = wb_stats_now_us();
	texture_fill(gpu, texture, image, NULL, region, step, now);
	return 1;
}

/*
 * Copies an image's pixels into a texture of its size and makes it the
 * texture of the image, drawn in the frame being staged: at step 1 all of them
 * (the region is the whole image), or those of the rectangle part (left, top,
 * right, bottom) when the texture holds a picture that differs from the image
 * only there; at a larger step the region shrunk.
 */
static void
texture_fill(
	struct paint_gpu *gpu,
	struct paint_gpu_texture *texture,
	const struct img_bitmap *image,
	const int *part,
	const int *region,
	uint32_t step,
	int64_t now)
{
	size_t row;
	size_t copied;
	uint32_t across;
	uint32_t down;
	int left;
	int top;
	int right;
	int bottom;

	/* The texels copied: every one, or the rectangle on the image (none when it is empty). */
	left = part != NULL && part[0] > 0 ? part[0] : 0;
	top = part != NULL && part[1] > 0 ? part[1] : 0;
	right = part != NULL && part[2] < image->width ? part[2] : image->width;
	bottom = part != NULL && part[3] < image->height ? part[3] : image->height;
	if (right <= left || bottom <= top) {
		right = left;
		bottom = top;
	}

	/* The pixels, 0xAARRGGBB, become the texture's B8G8R8A8 texels (their colors premultiplied by their alpha) as they lie in a little-endian memory; the rows' padding is not written (the shader never reads it). */
	if (step == 1U) {
		for (row = (size_t)top; row < (size_t)bottom; row++)
			paint_gpu_premultiply_row((uint32_t *)(void *)(texture->map + row * texture->pitch) + left, image->pixels + row * (size_t)image->width + left, (size_t)(right - left));
		copied = (size_t)(right - left) * (size_t)(bottom - top) * 4U;
	} else {
		texture_shrink(texture, image, region, step);
		texture_texels(region, step, &across, &down);
		copied = (size_t)across * (size_t)down * 4U;
	}
	wb_stats_add(WB_STAT_GPU_TEXTURE_UPLOAD_BYTES, (int64_t)copied);
	gpu->textures->frame_bytes += part != NULL ? copied : (size_t)texture->width * (size_t)texture->height * 4U;
	if (copied != 0U)
		texture->written = 1;

	/* What the texture holds now.  Only the whole image at step 1 has the image's texels, so only it tells what changed. */
	texture->serial = image->serial;
	texture->lineage = image->lineage;
	texture->step = step;
	memcpy(texture->region, region, sizeof(texture->region));
	texture->changed_since = 0U;
	memset(texture->changed, 0, sizeof(texture->changed));
	if (step == 1U) {
		texture->changed_since = image->changed_since;
		memcpy(texture->changed, image->changed, sizeof(texture->changed));
	}
	texture->used = gpu->frame;
	texture->stamp = now;
}

/*
 * Writes a rectangle of an image into a texture with step texels of the image on
 * a side made one: the mean of their premultiplied values, over at most
 * TEXTURE_SAMPLES of them along each side, spread over the step.
 */
static void
texture_shrink(
	struct paint_gpu_texture *texture,
	const struct img_bitmap *image,
	const int *region,
	uint32_t step)
{
	uint32_t samples[TEXTURE_SAMPLES * TEXTURE_SAMPLES];
	const uint32_t *line;
	uint32_t *out;
	uint32_t columns;
	uint32_t rows;
	uint32_t column;
	uint32_t row;
	uint32_t first_x;
	uint32_t first_y;
	uint32_t width;
	uint32_t height;
	uint32_t across;
	uint32_t down;
	uint32_t at_x;
	uint32_t at_y;
	uint32_t count;

	/* The texture's texels, a row at a time. */
	texture_texels(region, step, &columns, &rows);
	for (row = 0U; row < rows; row++) {
		/* The step's rows of the image, fewer at the region's end. */
		first_y = (uint32_t)region[1] + row * step;
		height = (uint32_t)region[3] - first_y;
		if (height > step)
			height = step;
		down = height;
		if (down > TEXTURE_SAMPLES)
			down = TEXTURE_SAMPLES;
		out = (uint32_t *)(void *)(texture->map + (size_t)row * texture->pitch);

		/* Each texel of the row from its own step's texels. */
		for (column = 0U; column < columns; column++) {
			first_x = (uint32_t)region[0] + column * step;
			width = (uint32_t)region[2] - first_x;
			if (width > step)
				width = step;
			across = width;
			if (across > TEXTURE_SAMPLES)
				across = TEXTURE_SAMPLES;

			/* The texels read, the middle of each of the equal parts of the step. */
			count = 0U;
			for (at_y = 0U; at_y < down; at_y++) {
				line = image->pixels + (size_t)(first_y + (2U * at_y + 1U) * height / (2U * down)) * (size_t)image->width;
				for (at_x = 0U; at_x < across; at_x++)
					samples[count++] = line[first_x + (2U * at_x + 1U) * width / (2U * across)];
			}

			/* Their mean, after their colors are premultiplied by their alpha. */
			paint_gpu_premultiply_row(samples, samples, count);
			out[column] = texture_mean(samples, count);
		}
	}
}

/* The mean of premultiplied texels, channel by channel, rounded to the nearest. */
static uint32_t
texture_mean(
	const uint32_t *samples,
	uint32_t count)
{
	uint32_t sum[4];
	uint32_t mean;
	uint32_t at;
	uint32_t channel;

	/* The sum of each channel. */
	memset(sum, 0, sizeof(sum));
	for (at = 0U; at < count; at++) {
		for (channel = 0U; channel < 4U; channel++)
			sum[channel] += (samples[at] >> (8U * channel)) & 0xffU;
	}

	/* The word of the means. */
	mean = 0U;
	for (channel = 0U; channel < 4U; channel++)
		mean |= ((sum[channel] + count / 2U) / count) << (8U * channel);

	/* Succeeded: the mean texel. */
	return mean;
}

/*
 * Starts the next frame's staging, after the last frame's fence: the textures
 * nobody drew for a while nor in the last TEXTURE_IDLE_FRAMES frames go, and
 * then the least recently used ones, but not those the last frame drew, until
 * the textures are under their budget, which the frame's target (extent) sets.
 * The count of textures kept is published.
 */
void
texture_frame_begin(
	struct paint_gpu *gpu,
	VkExtent2D extent)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	uint64_t wanted;
	size_t index;
	int64_t now;

	/* No pool, nothing to keep. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* A new frame has uploaded nothing yet. */
	textures->frame_bytes = 0;

	/* The budget grows with the target: room for the pictures a screen shows at a texel a pixel, not on a small machine. */
	wanted = (uint64_t)extent.width * (uint64_t)extent.height * 16U;
	if (gpu->layers != NULL && gpu->layers->budget <= PAINT_GPU_LAYER_BUDGET_SMALL)
		wanted = PAINT_GPU_TEXTURE_BUDGET;
	if (wanted < PAINT_GPU_TEXTURE_BUDGET)
		wanted = PAINT_GPU_TEXTURE_BUDGET;
	if (wanted > PAINT_GPU_TEXTURE_BUDGET_MAX)
		wanted = PAINT_GPU_TEXTURE_BUDGET_MAX;
	textures->budget = (size_t)wanted;

	/* The ones nobody wanted for a while, nor in the last frames (time alone passes while nothing is drawn). */
	now = wb_stats_now_us();
	for (index = 0; index < textures->table.count; index++) {
		texture = wb_vector_at(&textures->table, index);
		if (!texture->live || texture->used + TEXTURE_IDLE_FRAMES >= gpu->frame)
			continue;
		if (now - texture->stamp > TEXTURE_IDLE_US)
			texture_destroy(gpu, textures, texture);
	}

	/* Over the budget: the ones used longest ago go, but not the ones the last frame drew. */
	while (textures->bytes > textures->budget) {
		if (gpu->frame < 1U || !texture_oldest(textures, gpu->frame - 1U, &index))
			break;
		texture = wb_vector_at(&textures->table, index);
		texture_destroy(gpu, textures, texture);
	}
	wb_stats_set(WB_STAT_GPU_TEXTURES_COUNT, (int64_t)textures->count);
}

/*
 * Records the barriers that make the host's writes to the textures visible to
 * the fragment shader, for every texture written since the last frame was
 * recorded.
 */
void
texture_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	VkImageMemoryBarrier barriers[TEXTURE_BARRIERS];
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	uint32_t pending;
	size_t index;

	/* No pool, nothing written. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* A barrier for each written texture, sent in groups. */
	pending = 0U;
	for (index = 0; index < textures->table.count; index++) {
		texture = wb_vector_at(&textures->table, index);
		if (!texture->live || !texture->written)
			continue;
		memset(&barriers[pending], 0, sizeof(barriers[pending]));
		barriers[pending].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barriers[pending].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
		barriers[pending].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barriers[pending].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		barriers[pending].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barriers[pending].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[pending].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[pending].image = texture->image;
		barriers[pending].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barriers[pending].subresourceRange.levelCount = 1U;
		barriers[pending].subresourceRange.layerCount = 1U;
		texture->written = 0;
		pending++;
		if (pending == TEXTURE_BARRIERS) {
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, pending, barriers);
			pending = 0U;
		}
	}
	if (pending != 0U)
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, pending, barriers);
}

/*
 * Collects the images of the textures that are still in the layout they were
 * made in, at most room of them, and returns how many.
 */
size_t
texture_fresh(
	const struct paint_gpu *gpu,
	VkImage *images,
	size_t room)
{
	const struct paint_gpu_texture *texture;
	const struct paint_gpu_textures *textures;
	size_t count;
	size_t index;

	/* No pool, no textures. */
	textures = gpu->textures;
	if (textures == NULL)
		return 0;

	/* Each live texture that was not moved yet. */
	count = 0;
	for (index = 0; index < textures->table.count && count < room; index++) {
		texture = wb_vector_at(&textures->table, index);
		if (texture->live && texture->fresh)
			images[count++] = texture->image;
	}
	return count;
}

/* Tells that every texture left the layout it was made in (the images texture_fresh listed were moved). */
void
texture_settled(
	struct paint_gpu *gpu)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t index;

	/* No pool, no textures. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* Each texture. */
	for (index = 0; index < textures->table.count; index++) {
		texture = wb_vector_at(&textures->table, index);
		texture->fresh = 0;
	}
}

/* The descriptor set a texture is drawn through. */
VkDescriptorSet
texture_set(
	const struct paint_gpu *gpu,
	size_t index)
{
	const struct paint_gpu_texture *texture;

	texture = wb_vector_at(&gpu->textures->table, index);
	return texture->set;
}

/* A texture's size in texels (its sides rounded up). */
void
texture_size(
	const struct paint_gpu *gpu,
	size_t index,
	uint32_t *width,
	uint32_t *height)
{
	const struct paint_gpu_texture *texture;

	texture = wb_vector_at(&gpu->textures->table, index);
	*width = texture->width;
	*height = texture->height;
}

/* Gives an empty place of the table for an entry made outside this pool (a canvas's picture); 0 when the table is full. */
int
texture_place(
	struct paint_gpu *gpu,
	size_t *index)
{
	int placed;

	/* The pool's table. */
	placed = texture_slot(gpu->textures, index);
	if (!placed)
		return 0;

	/* Succeeded: the place is empty. */
	return 1;
}

/* Destroys what an entry of the table holds and leaves its place empty.  No work may read it. */
void
texture_drop(
	struct paint_gpu *gpu,
	size_t index)
{
	struct paint_gpu_texture *texture;

	texture = wb_vector_at(&gpu->textures->table, index);
	texture_destroy(gpu, gpu->textures, texture);
}

/*
 * Makes the objects of a texture of a size in texels (linear, host-written,
 * mapped for good) in an empty place, and binds it to a set of its own.  When
 * it fails what was made is left in the place, for texture_destroy.
 */
static VkResult
texture_create(
	struct paint_gpu *gpu,
	struct paint_gpu_textures *textures,
	uint32_t width,
	uint32_t height,
	struct paint_gpu_texture *texture)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkDeviceMemory memory;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkImageViewCreateInfo view;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	void *map;
	VkResult error;

	/* The image: linear so the host writes its rows, sampled by the fragment shader. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = VK_FORMAT_B8G8R8A8_UNORM;
	image.extent.width = width;
	image.extent.height = height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_LINEAR;
	image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
	gpu->operation = "vkCreateImage";
	error = vkCreateImage(gpu->device, &image, NULL, &texture->image);
	if (error != VK_SUCCESS) {
		texture->image = VK_NULL_HANDLE;
		return error;
	}

	/* Its memory, which the host sees and keeps coherent. */
	vkGetImageMemoryRequirements(gpu->device, texture->image, &requirements);
	memory = VK_NULL_HANDLE;
	error = paint_gpu_memory(gpu->physical, gpu->device, &requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &memory, &gpu->operation);
	if (error != VK_SUCCESS)
		return error;
	texture->memory = memory;
	texture->memory_bytes = (size_t)requirements.size;

	/* Binds the memory to the image. */
	gpu->operation = "vkBindImageMemory";
	error = vkBindImageMemory(gpu->device, texture->image, texture->memory, 0U);
	if (error != VK_SUCCESS)
		return error;

	/* Maps it for the host's writes, for good. */
	gpu->operation = "vkMapMemory";
	error = vkMapMemory(gpu->device, texture->memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (error != VK_SUCCESS)
		return error;

	/* Where the rows start and how far apart they are. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkGetImageSubresourceLayout(gpu->device, texture->image, &subresource, &layout);
	texture->map = (unsigned char *)map + layout.offset;
	texture->pitch = (size_t)layout.rowPitch;

	/* The view the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = texture->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_B8G8R8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &texture->view);
	if (error != VK_SUCCESS) {
		texture->view = VK_NULL_HANDLE;
		return error;
	}

	/* The set, from the renderer's layout (the atlas's), naming the texture in the general layout it is kept in. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = textures->pool;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &gpu->set_layout;
	gpu->operation = "vkAllocateDescriptorSets";
	error = vkAllocateDescriptorSets(gpu->device, &allocate, &texture->set);
	if (error != VK_SUCCESS) {
		texture->set = VK_NULL_HANDLE;
		return error;
	}
	memset(&image_info, 0, sizeof(image_info));
	image_info.sampler = gpu->sampler;
	image_info.imageView = texture->view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = texture->set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(gpu->device, 1U, &write, 0U, NULL);

	/* The texture counts against the budget, and it holds no image yet. */
	texture->width = width;
	texture->height = height;
	texture->fresh = 1;
	texture->written = 0;
	texture->live = 1;
	textures->count++;
	textures->bytes += texture->memory_bytes;
	wb_stats_add(WB_STAT_GPU_TEXTURE_CREATES_COUNT, 1);

	/* Succeeded: the texture's objects. */
	return VK_SUCCESS;
}

/*
 * Destroys the objects of a texture that were made and leaves its place empty,
 * giving its memory back to the budget.  No work may read it.
 */
static void
texture_destroy(
	struct paint_gpu *gpu,
	struct paint_gpu_textures *textures,
	struct paint_gpu_texture *texture)
{
	int canvas;

	/* A canvas's picture gives back its framebuffer, its set and its count to the canvases' pool first. */
	canvas = texture->canvas != NULL;
	if (canvas)
		canvas_target_release(gpu, texture);

	/* The objects, children before the image they were made from. */
	if (texture->set != VK_NULL_HANDLE)
		(void)vkFreeDescriptorSets(gpu->device, textures->pool, 1U, &texture->set);
	if (texture->view != VK_NULL_HANDLE)
		vkDestroyImageView(gpu->device, texture->view, NULL);
	if (texture->image != VK_NULL_HANDLE)
		vkDestroyImage(gpu->device, texture->image, NULL);

	/* The memory is given back to the process's count, and to the pool's budget when the texture was counted in it. */
	if (texture->memory != VK_NULL_HANDLE) {
		vkFreeMemory(gpu->device, texture->memory, NULL);
		wb_stats_memory_add(WB_MEMORY_GPU, -(int64_t)texture->memory_bytes);
	}
	if (texture->live && !canvas && texture->shared == 0U) {
		textures->count--;
		textures->bytes -= texture->memory_bytes;
	}

	/* The place holds nothing now. */
	memset(texture, 0, sizeof(*texture));
}

/* Finds a place in the table for a new texture: an empty one, or a new one at the end; 0 when the table is full. */
static int
texture_slot(
	struct paint_gpu_textures *textures,
	size_t *index)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_texture empty;
	size_t at;

	/* An empty place, where nothing was ever made or everything was given back. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live && texture->image == VK_NULL_HANDLE && texture->memory == VK_NULL_HANDLE) {
			*index = at;
			return 1;
		}
	}

	/* The table's limit: the textures of images, the canvases' pictures and the shared images. */
	if (textures->table.count >= PAINT_GPU_TEXTURES_MAX + PAINT_GPU_CANVASES_MAX + PAINT_GPU_SHARED_MAX)
		return 0;

	/* A new place at the end. */
	memset(&empty, 0, sizeof(empty));
	if (wb_vector_push(&textures->table, &empty) != 0)
		return 0;
	*index = textures->table.count - 1U;
	return 1;
}

/* Finds the live texture of an image (not a canvas's picture) used longest ago among those last drawn in a frame before the one given; 0 when there is none. */
static int
texture_oldest(
	const struct paint_gpu_textures *textures,
	uint64_t before,
	size_t *index)
{
	const struct paint_gpu_texture *texture;
	size_t at;
	int found;

	found = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->canvas != NULL || texture->shared != 0U || texture->used >= before)
			continue;
		if (found && texture->used >= ((const struct paint_gpu_texture *)wb_vector_at(&textures->table, *index))->used)
			continue;
		*index = at;
		found = 1;
	}
	return found;
}

/* A side of a texture: the value rounded up to a multiple of PAINT_GPU_TEXTURE_STEP. */
static uint32_t
texture_round(
	uint32_t value)
{
	return (value + PAINT_GPU_TEXTURE_STEP - 1U) / PAINT_GPU_TEXTURE_STEP * PAINT_GPU_TEXTURE_STEP;
}

/*
 * The rectangle of an image's texels (left, top, right, bottom) a texture at a
 * step holds: the whole image at step 1, the shown rectangle (rect) otherwise,
 * so that no other picture of a sheet is mixed into its texels.
 */
static void
texture_region(
	const struct img_bitmap *image,
	const int *rect,
	uint32_t step,
	int *region)
{
	/* A shrunk copy is of the shown texels alone. */
	if (step != 1U) {
		memcpy(region, rect, 4U * sizeof(region[0]));
		return;
	}

	/* The whole image. */
	region[0] = 0;
	region[1] = 0;
	region[2] = image->width;
	region[3] = image->height;
}

/* The texels of a texture that holds a region with step texels of the image on a side in one (the last may stand for fewer). */
static void
texture_texels(
	const int *region,
	uint32_t step,
	uint32_t *across,
	uint32_t *down)
{
	*across = ((uint32_t)(region[2] - region[0]) + step - 1U) / step;
	*down = ((uint32_t)(region[3] - region[1]) + step - 1U) / step;
}

/*
 * Finds the live texture of an image (not a canvas's picture) of a serial and a
 * region: with finer, the coarsest whose step is at most step, otherwise the
 * finest whose step is larger; 0 when there is none.
 */
static int
texture_find(
	const struct paint_gpu_textures *textures,
	uint64_t serial,
	const int *region,
	uint32_t step,
	int finer,
	size_t *index)
{
	const struct paint_gpu_texture *texture;
	uint32_t best;
	size_t at;
	int same;
	int found;

	/* Every texture of the serial and region. */
	found = 0;
	best = 0U;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->canvas != NULL || texture->shared != 0U || texture->serial != serial)
			continue;
		same = memcmp(texture->region, region, sizeof(texture->region));
		if (same != 0)
			continue;

		/* The coarsest of those fine enough, or the finest of the coarser ones. */
		if (finer != 0 && (texture->step > step || (found && texture->step <= best)))
			continue;
		if (finer == 0 && (texture->step <= step || (found && texture->step >= best)))
			continue;
		best = texture->step;
		*index = at;
		found = 1;
	}

	/* Succeeded: whether there was one. */
	return found;
}

/*
 * Says whether a texture of need bytes can be made for the frame being staged:
 * what the frame drew already (which is not given up), with it, stays within
 * the table and twice the budget.
 */
static int
texture_room(
	const struct paint_gpu_textures *textures,
	uint64_t frame,
	size_t need)
{
	const struct paint_gpu_texture *texture;
	size_t bytes;
	size_t count;
	size_t at;

	/* The textures of images the frame holds. */
	bytes = 0;
	count = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->canvas != NULL || texture->shared != 0U || texture->used < frame)
			continue;
		bytes += texture->memory_bytes;
		count++;
	}

	/* Succeeded: whether one more fits. */
	return count < PAINT_GPU_TEXTURES_MAX && bytes + need <= 2U * textures->budget;
}

/*
 * Makes the texture of an image at a step, for the frame being staged: 1 with
 * its place, 0 when there is no room.  An older picture of the image's lineage
 * that the frame has not drawn is not drawn again, and neither is a coarser copy
 * of the same rectangle: a texture of the same size takes the new picture in
 * place (only the texels that may differ from it are copied when the image tells
 * which they are).  Room is made by giving up the least recently used texture
 * that the frame being staged has not drawn.  Nothing is given up when the
 * frame has no room for one more texture: the copies kept from the last frame
 * are then what the frame can still use.
 */
static int
texture_make(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	const int *rect,
	uint32_t step,
	int64_t now,
	size_t *index)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t slot;
	size_t victim;
	size_t need;
	size_t at;
	uint32_t across;
	uint32_t down;
	uint32_t width;
	uint32_t height;
	int region[4];
	int same;
	int reused;
	int patch;
	int room;
	VkResult error;

	/* The texture's size, and the bytes it needs. */
	textures = gpu->textures;
	texture_region(image, rect, step, region);
	texture_texels(region, step, &across, &down);
	width = texture_round(across);
	height = texture_round(down);
	need = (size_t)width * (size_t)height * 4U;

	/* Whether what the frame drew already leaves room for one more. */
	room = texture_room(textures, gpu->frame, need);

	/*
	 * An older picture of the same bitmap (a video's or a canvas's, drawn again) that the frame being staged has not
	 * drawn is not drawn again: its texture takes the new picture when it is of the size, and goes when it is not.
	 * So does a copy of this rectangle of another step; a copy of another rectangle of this picture stays.
	 */
	slot = 0;
	reused = 0;
	patch = 0;
	for (at = 0; image->lineage != 0U && at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->shared != 0U || texture->lineage != image->lineage || texture->used >= gpu->frame)
			continue;
		same = memcmp(texture->region, region, sizeof(texture->region));
		if (texture->canvas == NULL && texture->serial == image->serial && same != 0)
			continue;
		if (texture->canvas == NULL && texture->width == width && texture->height == height) {
			slot = at;
			reused = 1;
			patch = texture_patchable(texture, image, step);
			break;
		}
		if (room != 0)
			texture_destroy(gpu, textures, texture);
	}

	/* A new one would not fit; one of the size taken in place adds nothing. */
	if (!reused && room == 0)
		return 0;

	/* Room: the least recently used textures that no frame being staged has drawn go, until the table and the budget take one more. */
	while (!reused && (textures->count >= PAINT_GPU_TEXTURES_MAX || textures->bytes + need > textures->budget)) {
		if (!texture_oldest(textures, gpu->frame, &victim))
			break;
		texture = wb_vector_at(&textures->table, victim);

		/* One of the size the image needs takes it in place of the one it held. */
		if (texture->width == width && texture->height == height) {
			slot = victim;
			reused = 1;
			break;
		}
		texture_destroy(gpu, textures, texture);
	}

	/* No texture to reuse: a new one. */
	if (!reused) {
		if (!texture_slot(textures, &slot))
			return 0;
		texture = wb_vector_at(&textures->table, slot);
		error = texture_create(gpu, textures, width, height, texture);
		if (error != VK_SUCCESS) {
			texture_destroy(gpu, textures, texture);
			return 0;
		}
	}
	texture = wb_vector_at(&textures->table, slot);

	/* The texture holds this image now (an older picture of it only where the two may differ), and the frame draws it. */
	texture_fill(gpu, texture, image, patch ? image->changed : NULL, region, step, now);
	*index = slot;
	return 1;
}
