/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared images (shared-image.h): their counting, and their textures in the
 * GPU renderer.
 */

#include "paint/shared-image.h"
#include "paint/texture.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many frames may try an image that cannot be read: the first and three more. */
#define SHARED_ATTEMPTS		4U

/* An image the renderer could not read: its number, how many frames tried it, and the last that did. */
struct shared_failure {
	uint64_t number;
	unsigned count;
	uint64_t frame;
};

static void shared_lock(struct paint_shared_image *image);
static void shared_unlock(struct paint_shared_image *image);
static void shared_destroy(struct paint_shared_image *image);
static void shared_bitmap_release(void *owner);
static int shared_find(const struct paint_gpu_textures *textures, uint64_t number, size_t *index);
static int shared_import(struct paint_gpu *gpu, struct paint_shared_image *image, size_t *index);
static int shared_room(struct paint_gpu *gpu);
static VkResult shared_view(struct paint_gpu *gpu, struct paint_gpu_texture *texture);
static struct shared_failure *shared_failed(struct paint_gpu *gpu, uint64_t number);
static void shared_fail(struct paint_gpu *gpu, uint64_t number);

/*
 * Makes a shared image of a layout and its descriptor, held once by the
 * maker.
 */
int
paint_shared_image_make(
	const struct gpu_share_layout *layout,
	int descriptor,
	void (*free_image)(void *context, struct paint_shared_image *image),
	void *context,
	struct paint_shared_image **image)
{
	struct paint_shared_image *made;

	*image = NULL;

	/* A layout of no picture, or no descriptor. */
	if (layout->width == 0U || layout->height == 0U || layout->bytes == 0U || descriptor < 0)
		return EINVAL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* What the image is, and the maker's hold. */
	made->layout = *layout;
	made->descriptor = descriptor;
	made->number = img_serial_next();
	made->holds = 1U;
	made->free = free_image;
	made->context = context;

	/* Succeeded: the image owns the descriptor. */
	*image = made;
	return 0;
}

/*
 * Releases the maker's hold.  After it returns, the maker is told nothing
 * more of the image.
 */
void
paint_shared_image_release(
	struct paint_shared_image *image)
{
	unsigned holds;

	/* No image. */
	if (image == NULL)
		return;

	/* The lock keeps a drop from telling the maker after this. */
	shared_lock(image);

	image->released = 1;
	holds = portable_atomic_sub_fetch(&image->holds, 1U, PORTABLE_ACQ_REL);

	shared_unlock(image);

	/* Nothing else holds it. */
	if (holds == 0U)
		shared_destroy(image);
}

/*
 * Takes one more hold on an image the caller already holds, directly or
 * through a bitmap.
 */
void
paint_shared_image_retain(
	struct paint_shared_image *image)
{
	portable_atomic_add_fetch(&image->holds, 1U, PORTABLE_RELAXED);
}

/*
 * Lets one hold go.  The last but the maker's tells the maker that the image
 * may be drawn into again.
 */
void
paint_shared_image_drop(
	struct paint_shared_image *image)
{
	unsigned holds;

	/* The count and the telling of the maker, against the maker's release. */
	shared_lock(image);

	holds = portable_atomic_sub_fetch(&image->holds, 1U, PORTABLE_ACQ_REL);
	if (holds == 1U && !image->released && image->free != NULL)
		image->free(image->context, image);

	shared_unlock(image);

	/* The last of all, after the maker released. */
	if (holds == 0U)
		shared_destroy(image);
}

/*
 * Makes a bitmap of a picture of the image: no pixels, a new serial, and a
 * hold on the image that the bitmap and the commits that show it keep.
 */
int
paint_shared_image_bitmap(
	struct paint_shared_image *image,
	uint64_t lineage,
	struct img_bitmap *bitmap)
{
	struct img_hold *hold;

	/* The hold first counted, then made: its release gives the count back. */
	paint_shared_image_retain(image);
	hold = img_hold_owned(image, shared_bitmap_release);
	if (hold == NULL) {
		portable_atomic_sub_fetch(&image->holds, 1U, PORTABLE_ACQ_REL);
		return ENOMEM;
	}

	/* The picture: its size, its own serial, the lineage of what shows it. */
	memset(bitmap, 0, sizeof(*bitmap));
	bitmap->width = (int)image->layout.width;
	bitmap->height = (int)image->layout.height;
	bitmap->serial = img_serial_next();
	bitmap->lineage = lineage;
	bitmap->shared = image;
	bitmap->hold = hold;

	/* Succeeded: the bitmap holds the image. */
	return 0;
}

/*
 * The transparent pixels that stand for the image on the CPU, made the first
 * time they are asked for, by any thread.
 */
uint32_t *
paint_shared_image_blank(
	struct paint_shared_image *image)
{
	uint32_t *pixels;
	uint32_t *made;
	uint32_t *expected;
	size_t count;
	int swapped;

	/* Made already. */
	pixels = portable_atomic_load(&image->blank, PORTABLE_ACQUIRE);
	if (pixels != NULL)
		return pixels;

	/* The pixels, all zero; one of two threads that make them publishes its own. */
	count = (size_t)image->layout.width * (size_t)image->layout.height;
	made = calloc(count, sizeof(*made));
	if (made == NULL)
		return NULL;
	expected = NULL;
	swapped = portable_atomic_compare_exchange(&image->blank, &expected, made, 0, PORTABLE_RELEASE, PORTABLE_ACQUIRE);
	if (!swapped) {
		free(made);
		return expected;
	}

	/* Succeeded: these are the image's. */
	return made;
}

/*
 * Makes the renderer's lists of shared images, empty.
 */
void
shared_image_open(
	struct paint_gpu *gpu)
{
	wb_vector_init(&gpu->shared_held, sizeof(struct paint_shared_image *));
	wb_vector_init(&gpu->shared_failures, sizeof(struct shared_failure));
}

/*
 * Lets go of the images the frame holds and releases the renderer's lists;
 * the textures go with their pool.
 */
void
shared_image_close(
	struct paint_gpu *gpu)
{
	shared_image_frame_done(gpu);
	wb_vector_release(&gpu->shared_held);
	wb_vector_release(&gpu->shared_failures);
}

/*
 * Gives the place of the texture of a bitmap's shared image for the frame
 * being staged, imported the first time, and holds the image for the frame.
 * A picture the renderer has not read yet is marked to be taken from its
 * drawer.  0 when the image cannot be read; the bitmap then draws nothing.
 */
int
shared_image_take(
	struct paint_gpu *gpu,
	const struct img_bitmap *bitmap,
	size_t *index)
{
	struct paint_shared_image *image;
	struct paint_gpu_textures *textures;
	struct paint_gpu_texture *texture;
	size_t at;
	int found;
	int imported;
	int held;

	/* A device that reads no images of other devices, or one without textures. */
	image = bitmap->shared;
	textures = gpu->textures;
	if (!gpu->shared_images || textures == NULL || textures->disabled)
		return 0;

	/* The place that holds the image, or a new one. */
	found = shared_find(textures, image->number, &at);
	if (!found) {
		imported = shared_import(gpu, image, &at);
		if (!imported)
			return 0;
	}
	texture = wb_vector_at(&textures->table, at);

	/* A picture not read yet is taken from the drawer before the frame reads it. */
	if (texture->serial != bitmap->serial) {
		texture->serial = bitmap->serial;
		texture->lineage = bitmap->lineage;
		texture->acquire = 1;
	}

	/* The frame reads it until its fence. */
	held = shared_image_hold(gpu, image);
	if (held != 0) {
		gpu->replay_blocked = 1;
		gpu->image_missing = 1;
		return 0;
	}
	texture->used = gpu->frame;
	texture->stamp = wb_stats_now_us();

	/* Succeeded: the frame draws from the place. */
	*index = at;
	return 1;
}

/*
 * Keeps an image until the frame being staged has finished; once for each
 * image and frame.  0, or ENOMEM.
 */
int
shared_image_hold(
	struct paint_gpu *gpu,
	struct paint_shared_image *image)
{
	struct paint_shared_image **kept;
	size_t at;
	int error;

	/* Held for this frame already. */
	for (at = 0; at < gpu->shared_held.count; at++) {
		kept = wb_vector_at(&gpu->shared_held, at);
		if (*kept == image)
			return 0;
	}

	/* Listed and counted. */
	error = wb_vector_push(&gpu->shared_held, &image);
	if (error != 0)
		return error;
	paint_shared_image_retain(image);

	/* Succeeded: the frame holds it. */
	return 0;
}

/*
 * Lets go of the images the last frame held, which has finished.
 */
void
shared_image_frame_done(
	struct paint_gpu *gpu)
{
	struct paint_shared_image **kept;
	size_t at;

	/* Each image the frame held. */
	for (at = 0; at < gpu->shared_held.count; at++) {
		kept = wb_vector_at(&gpu->shared_held, at);
		paint_shared_image_drop(*kept);
	}
	wb_vector_clear(&gpu->shared_held);
}

/*
 * Tells whether a shared image holds a picture to be taken from its drawer.
 */
int
shared_image_pending(
	const struct paint_gpu *gpu)
{
	const struct paint_gpu_texture *texture;
	const struct paint_gpu_textures *textures;
	size_t at;

	/* No pool, no images. */
	textures = gpu->textures;
	if (textures == NULL)
		return 0;

	/* Any marked one. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (texture->live && texture->acquire)
			return 1;
	}

	/* None waits. */
	return 0;
}

/*
 * Records the barriers that take the new pictures from their drawers: from
 * the external queue family, in the layouts the drawer released them in, to
 * the general one they are sampled in.
 */
void
shared_image_record(
	struct paint_gpu *gpu,
	VkCommandBuffer commands)
{
	VkImageMemoryBarrier barriers[TEXTURE_BARRIERS];
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	uint32_t pending;
	size_t at;

	/* No pool, no images. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* A barrier for each marked image, sent in groups. */
	pending = 0U;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || !texture->acquire)
			continue;
		memset(&barriers[pending], 0, sizeof(barriers[pending]));
		barriers[pending].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barriers[pending].srcAccessMask = 0U;
		barriers[pending].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barriers[pending].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barriers[pending].newLayout = VK_IMAGE_LAYOUT_GENERAL;
		barriers[pending].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		barriers[pending].dstQueueFamilyIndex = gpu->family;
		barriers[pending].image = texture->image;
		barriers[pending].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barriers[pending].subresourceRange.levelCount = 1U;
		barriers[pending].subresourceRange.layerCount = 1U;
		pending++;
		if (pending == TEXTURE_BARRIERS) {
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, pending, barriers);
			pending = 0U;
		}
	}
	if (pending != 0U)
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, pending, barriers);
}

/*
 * Notes that the barriers shared_image_record recorded were submitted.
 */
void
shared_image_settled(
	struct paint_gpu *gpu)
{
	struct paint_gpu_texture *texture;
	struct paint_gpu_textures *textures;
	size_t at;

	/* No pool, no images. */
	textures = gpu->textures;
	if (textures == NULL)
		return;

	/* Each place. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		texture->acquire = 0;
	}
}

/* Takes an image's lock (held only for a count and the telling of the maker). */
static void
shared_lock(
	struct paint_shared_image *image)
{
	unsigned taken;

	do {
		taken = portable_atomic_exchange(&image->lock, 1U, PORTABLE_ACQUIRE);
	} while (taken != 0U);
}

/* Gives an image's lock back. */
static void
shared_unlock(
	struct paint_shared_image *image)
{
	portable_atomic_store(&image->lock, 0U, PORTABLE_RELEASE);
}

/* Frees an image nothing holds: its descriptor, its blank pixels and its record. */
static void
shared_destroy(
	struct paint_shared_image *image)
{
	gpu_share_discard(image->descriptor);
	free(image->blank);
	free(image);
}

/* Lets go of the hold a bitmap of the image kept (img_hold_owned's release). */
static void
shared_bitmap_release(
	void *owner)
{
	paint_shared_image_drop(owner);
}

/* Finds the live place of the textures' table that holds the image of a number; 0 when there is none. */
static int
shared_find(
	const struct paint_gpu_textures *textures,
	uint64_t number,
	size_t *index)
{
	const struct paint_gpu_texture *texture;
	size_t at;

	/* Every place. */
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->shared != number)
			continue;
		*index = at;
		return 1;
	}

	/* Not imported yet. */
	return 0;
}

/*
 * Imports an image into a new place of the textures' table, with its view and
 * descriptor set; 0 when it cannot be read now.  An image that failed in this
 * frame, or in as many frames as are tried, is not tried again.
 */
static int
shared_import(
	struct paint_gpu *gpu,
	struct paint_shared_image *image,
	size_t *index)
{
	struct paint_gpu_textures *textures;
	struct paint_gpu_texture *texture;
	struct shared_failure *failure;
	size_t at;
	int room;
	int placed;
	int error;
	VkResult result;

	/* An image that could not be read. */
	failure = shared_failed(gpu, image->number);
	if (failure != NULL) {
		if (failure->count >= SHARED_ATTEMPTS)
			return 0;

		/* Once tried in this frame: the next one tries again. */
		if (failure->frame == gpu->frame) {
			gpu->replay_blocked = 1;
			gpu->image_missing = 1;
			return 0;
		}
	}

	/* A place for it, among the shared images' share of the table. */
	room = shared_room(gpu);
	if (!room)
		return 0;
	textures = gpu->textures;
	placed = texture_place(gpu, &at);
	if (!placed)
		return 0;
	texture = wb_vector_at(&textures->table, at);

	/* The memory imported, counted as the renderer's while it is imported. */
	error = gpu_share_import(gpu->physical, gpu->device, &image->layout, image->descriptor, &texture->image, &texture->memory);
	if (error != 0) {
		shared_fail(gpu, image->number);
		return 0;
	}
	texture->memory_bytes = (size_t)image->layout.bytes;
	wb_stats_memory_add(WB_MEMORY_GPU, (int64_t)texture->memory_bytes);

	/* The view and the set the image is drawn through. */
	result = shared_view(gpu, texture);
	if (result != VK_SUCCESS) {
		texture_drop(gpu, at);
		shared_fail(gpu, image->number);
		return 0;
	}

	/* The place is the image's, whole and at a texel for a texel. */
	texture->shared = image->number;
	texture->width = image->layout.width;
	texture->height = image->layout.height;
	texture->step = 1U;
	texture->region[2] = (int)image->layout.width;
	texture->region[3] = (int)image->layout.height;
	texture->live = 1;

	/* Succeeded: the image can be drawn. */
	*index = at;
	return 1;
}

/*
 * Keeps the shared images to their places: when they hold as many as they
 * may, the one drawn longest ago, not by the frame being staged, goes.  0
 * when the frame holds them all.
 */
static int
shared_room(
	struct paint_gpu *gpu)
{
	const struct paint_gpu_textures *textures;
	const struct paint_gpu_texture *texture;
	size_t count;
	size_t victim;
	size_t at;
	uint64_t oldest;
	int found;

	/* The places shared images hold, and the oldest of them the frame does not draw. */
	textures = gpu->textures;
	count = 0;
	victim = 0;
	oldest = 0U;
	found = 0;
	for (at = 0; at < textures->table.count; at++) {
		texture = wb_vector_at(&textures->table, at);
		if (!texture->live || texture->shared == 0U)
			continue;
		count++;
		if (texture->used >= gpu->frame)
			continue;
		if (found && texture->used >= oldest)
			continue;
		victim = at;
		oldest = texture->used;
		found = 1;
	}

	/* Room as it is. */
	if (count < PAINT_GPU_SHARED_MAX)
		return 1;
	if (!found)
		return 0;

	/* Succeeded: the oldest went. */
	texture_drop(gpu, victim);
	return 1;
}

/* Makes the view of an imported image and the descriptor set that samples it in the general layout. */
static VkResult
shared_view(
	struct paint_gpu *gpu,
	struct paint_gpu_texture *texture)
{
	VkImageViewCreateInfo view;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	VkResult error;

	/* The view the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = texture->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_R8G8B8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	gpu->operation = "vkCreateImageView";
	error = vkCreateImageView(gpu->device, &view, NULL, &texture->view);
	if (error != VK_SUCCESS) {
		texture->view = VK_NULL_HANDLE;
		return error;
	}

	/* The set, from the renderer's layout, as a texture's. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = gpu->textures->pool;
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

	/* Succeeded: the image can be bound. */
	return VK_SUCCESS;
}

/* The record of an image that could not be read, or NULL. */
static struct shared_failure *
shared_failed(
	struct paint_gpu *gpu,
	uint64_t number)
{
	struct shared_failure *failure;
	size_t at;

	/* Every record. */
	for (at = 0; at < gpu->shared_failures.count; at++) {
		failure = wb_vector_at(&gpu->shared_failures, at);
		if (failure->number == number)
			return failure;
	}

	/* The image never failed. */
	return NULL;
}

/* Notes a frame that could not read an image; the next one tries again while there are tries left. */
static void
shared_fail(
	struct paint_gpu *gpu,
	uint64_t number)
{
	struct shared_failure *failure;
	struct shared_failure first;

	/* One more try spent; without memory to remember it, the image is tried again all the same. */
	failure = shared_failed(gpu, number);
	if (failure != NULL) {
		failure->count++;
		failure->frame = gpu->frame;
		if (failure->count >= SHARED_ATTEMPTS)
			return;
	} else {
		first.number = number;
		first.count = 1U;
		first.frame = gpu->frame;
		(void)wb_vector_push(&gpu->shared_failures, &first);
	}

	/* The next frame tries again, rather than repeat this one without the picture. */
	gpu->replay_blocked = 1;
	gpu->image_missing = 1;
}
