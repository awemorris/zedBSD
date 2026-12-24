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

static VkResult texture_create(struct paint_gpu *gpu, struct paint_gpu_textures *textures, uint32_t width, uint32_t height, struct paint_gpu_texture *texture);
static void texture_destroy(struct paint_gpu *gpu, struct paint_gpu_textures *textures, struct paint_gpu_texture *texture);
static int texture_slot(struct paint_gpu_textures *textures, size_t *index);
static int texture_oldest(const struct paint_gpu_textures *textures, uint64_t before, size_t *index);
static uint32_t texture_round(uint32_t value);
static int texture_patchable(const struct paint_gpu_texture *texture, const struct img_bitmap *image);
static void texture_fill(struct paint_gpu *gpu, struct paint_gpu_texture *texture, const struct img_bitmap *image, const int *part, int64_t now);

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
	pool_size.descriptorCount = PAINT_GPU_TEXTURES_MAX;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool.maxSets = PAINT_GPU_TEXTURES_MAX;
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
 * Says whether an image is drawn from a texture of its own: the pool is on,
 * the image has pixels and a serial to be known by, it has at least
 * PAINT_GPU_TEXTURE_TEXELS_MIN texels, and its texture (the sides rounded up)
 * fits the device's limit and half the budget.
 */
int
texture_wanted(
	const struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	const struct paint_gpu_textures *textures;
	uint64_t texels;
	uint32_t width;
	uint32_t height;

	/* No pool, or one that is off. */
	textures = gpu->textures;
	if (textures == NULL || textures->disabled || textures->edge == 0U)
		return 0;

	/* An image with no pixels (a video's stand-in), or no serial to know it by, goes the atlas's way. */
	if (image->pixels == NULL || image->serial == 0U)
		return 0;
	if (image->width <= 0 || image->height <= 0)
		return 0;

	/* A small image goes into the atlas. */
	texels = (uint64_t)(uint32_t)image->width * (uint64_t)(uint32_t)image->height;
	if (texels < (uint64_t)PAINT_GPU_TEXTURE_TEXELS_MIN)
		return 0;

	/* A texture the device does not take. */
	if ((uint32_t)image->width > textures->edge || (uint32_t)image->height > textures->edge)
		return 0;
	width = texture_round((uint32_t)image->width);
	height = texture_round((uint32_t)image->height);
	if (width > textures->edge || height > textures->edge)
		return 0;

	/* A texture larger than half the budget would leave room for nothing else. */
	if ((size_t)width * (size_t)height * 4U > PAINT_GPU_TEXTURE_BUDGET / 2U)
		return 0;

	/* Succeeded: the image is drawn from a texture. */
	return 1;
}

/*
 * Finds the texture of an image, or makes it (copying the pixels in), for the
 * frame being staged: 1 when the image is drawn from the texture at *index, 0
 * when it goes to the atlas.  A texture of the same serial is the same pixels,
 * so it is used as it is, and one of an older serial of the image's lineage
 * holds a picture nobody draws again, which the new one takes the place of
 * (only the texels that may differ from it are copied when the image tells
 * which they are).
 * Room is made by giving up the least recently used texture that the frame
 * being staged has not drawn (a texture of the same size takes the new image
 * in place).
 */
int
texture_take(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
	size_t *index)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t slot;
	size_t victim;
	size_t need;
	size_t at;
	uint32_t width;
	uint32_t height;
	int64_t now;
	int reused;
	int patch;
	VkResult error;

	textures = gpu->textures;
	now = wb_stats_now_us();

	/* A texture made for this image before is the image. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->serial != image->serial)
			continue;
		texture->used = gpu->frame;
		texture->stamp = now;
		*index = at;
		return 1;
	}

	/* The texture's size, and the bytes it needs. */
	width = texture_round((uint32_t)image->width);
	height = texture_round((uint32_t)image->height);
	need = (size_t)width * (size_t)height * 4U;

	/*
	 * An older picture of the same bitmap (a video's or a canvas's, drawn again) that the frame being staged has not
	 * drawn is not drawn again: its texture takes the new picture when it is of the size, and goes when it is not.
	 */
	slot = 0;
	reused = 0;
	patch = 0;
	for (at = 0; image->lineage != 0U && at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->lineage != image->lineage || texture->used >= gpu->frame)
			continue;
		if (texture->canvas == NULL && texture->width == width && texture->height == height) {
			slot = at;
			reused = 1;
			patch = texture_patchable(texture, image);
			break;
		}
		texture_destroy(gpu, textures, texture);
	}

	/* Room: the least recently used textures that no frame being staged has drawn go, until the table and the budget take one more. */
	while (!reused && (textures->count >= PAINT_GPU_TEXTURES_MAX || textures->bytes + need > PAINT_GPU_TEXTURE_BUDGET)) {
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

	/* No texture to reuse: a new one, unless the frame alone has filled the table or twice the budget. */
	if (!reused) {
		if (textures->count >= PAINT_GPU_TEXTURES_MAX || textures->bytes + need > 2U * PAINT_GPU_TEXTURE_BUDGET)
			return 0;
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
	texture_fill(gpu, texture, image, patch ? image->changed : NULL, now);
	*index = slot;
	return 1;
}

/*
 * Says whether a texture that holds an older picture of an image's lineage
 * differs from the image only where the image says its pixels changed since
 * the serial changed_since: the texture's picture is that one or a later one,
 * and older than the image's (the changes are counted from changed_since on,
 * so a picture between them differs from the image only there too).
 */
static int
texture_patchable(
	const struct paint_gpu_texture *texture,
	const struct img_bitmap *image)
{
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
 * Marks the texture an image has as wanted by the frame being staged, so that
 * nothing gives it up in this frame (the screen the page scrolls to is held
 * this way): 1 when the image has a texture, 0 when it has none.
 */
int
texture_touch(
	struct paint_gpu *gpu,
	const struct img_bitmap *image)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t at;

	/* No pool, no texture. */
	textures = gpu->textures;
	if (textures == NULL)
		return 0;

	/* A texture made for this image before is the image. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->serial != image->serial)
			continue;
		texture->used = gpu->frame;
		texture->stamp = wb_stats_now_us();
		return 1;
	}
	return 0;
}

/*
 * Makes a texture of an image before any frame draws it, for the image the page
 * will scroll to: 1 when it was made, 0 when the image goes to the atlas, has
 * a texture already, would take the frame's uploads past limit bytes (the
 * first upload of a frame may pass it), or has no room.  Room is made by
 * giving up the least recently used textures that the frame being staged does
 * not draw, and only when they make enough room for the image.
 */
int
texture_prefetch(
	struct paint_gpu *gpu,
	const struct img_bitmap *image,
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
	int64_t now;
	VkResult error;

	/* An image the pool does not hold textures of. */
	if (!texture_wanted(gpu, image))
		return 0;
	textures = gpu->textures;

	/* A texture made for this image before is the image. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (texture->live && texture->serial == image->serial)
			return 0;
	}

	/* The frame's uploads are held to the limit, except that its first may be larger. */
	need = (size_t)texture_round((uint32_t)image->width) * (size_t)texture_round((uint32_t)image->height) * 4U;
	if (textures->frame_bytes != 0 && textures->frame_bytes + need > limit)
		return 0;

	/* What the textures the frame does not draw would free: when it is not enough for the image, none of them is given up. */
	gone_count = 0;
	gone_bytes = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (texture->live && texture->canvas == NULL && texture->used < gpu->frame) {
			gone_count++;
			gone_bytes += texture->memory_bytes;
		}
	}
	if (textures->count - gone_count >= PAINT_GPU_TEXTURES_MAX || textures->bytes - gone_bytes + need > PAINT_GPU_TEXTURE_BUDGET)
		return 0;

	/* Room for one more in the table and the budget: the least recently used of them go. */
	while (textures->count >= PAINT_GPU_TEXTURES_MAX || textures->bytes + need > PAINT_GPU_TEXTURE_BUDGET) {
		if (!texture_oldest(textures, gpu->frame, &victim))
			return 0;
		texture_destroy(gpu, textures, wb_vector_at(&textures->table, victim));
	}
	if (!texture_slot(textures, &slot))
		return 0;
	texture = wb_vector_at(&textures->table, slot);
	error = texture_create(gpu, textures, texture_round((uint32_t)image->width), texture_round((uint32_t)image->height), texture);
	if (error != VK_SUCCESS) {
		texture_destroy(gpu, textures, texture);
		return 0;
	}

	/* Succeeded: the texture holds the image, which the next frame to draw it finds. */
	now = wb_stats_now_us();
	texture_fill(gpu, texture, image, NULL, now);
	return 1;
}

/*
 * Copies an image's pixels into a texture of its size and makes it the
 * texture of the image, drawn in the frame being staged: all of them, or
 * those of the rectangle part (left, top, right, bottom) when the texture
 * holds a picture that differs from the image only there.
 */
static void
texture_fill(
	struct paint_gpu *gpu,
	struct paint_gpu_texture *texture,
	const struct img_bitmap *image,
	const int *part,
	int64_t now)
{
	size_t row;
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
	for (row = (size_t)top; row < (size_t)bottom; row++)
		paint_gpu_premultiply_row((uint32_t *)(void *)(texture->map + row * texture->pitch) + left, image->pixels + row * (size_t)image->width + left, (size_t)(right - left));
	wb_stats_add(WB_STAT_GPU_TEXTURE_UPLOAD_BYTES, (int64_t)(right - left) * (int64_t)(bottom - top) * 4);
	gpu->textures->frame_bytes += part != NULL ? (size_t)(right - left) * (size_t)(bottom - top) * 4U : (size_t)texture->width * (size_t)texture->height * 4U;
	if (bottom > top)
		texture->written = 1;
	texture->serial = image->serial;
	texture->lineage = image->lineage;
	texture->changed_since = image->changed_since;
	memcpy(texture->changed, image->changed, sizeof(texture->changed));
	texture->used = gpu->frame;
	texture->stamp = now;
}

/*
 * Starts the next frame's staging, after the last frame's fence: the textures
 * nobody drew for a while nor in the last TEXTURE_IDLE_FRAMES frames go, and
 * then the least recently used ones, but not those the last frame drew, until
 * the textures are under their budget.  The count of textures kept is
 * published.
 */
void
texture_frame_begin(
	struct paint_gpu *gpu)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t index;
	int64_t now;

	/* No pool, nothing to keep. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* A new frame has uploaded nothing yet. */
	textures->frame_bytes = 0;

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
	while (textures->bytes > PAINT_GPU_TEXTURE_BUDGET) {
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
	if (texture->live && !canvas) {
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

	/* The table's limit: the textures of images, and the canvases' pictures. */
	if (textures->table.count >= PAINT_GPU_TEXTURES_MAX + PAINT_GPU_CANVASES_MAX)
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
		if (!texture->live || texture->canvas != NULL || texture->used >= before)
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
