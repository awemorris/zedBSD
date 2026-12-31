/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of a command list that name a texture: between a buffer and a
 * texture, either way, and between textures.  Each is one command's scope,
 * with its barriers, and one Vulkan copy an image (one layer of a 2d texture,
 * one slice of a 3d one), each image in the layout its part is in.
 *
 * Bytes that Vulkan cannot name (an offset of a 1 or 2 byte format that is not
 * a multiple of 4) go through a place in staging memory, which is aligned.  So
 * does a copy between textures that Vulkan cannot make in one command: blocks
 * cut differently at the edge of the two levels, or between a 2d and a 3d
 * texture on a GPU without VK_KHR_maintenance1.
 *
 * A part a copy writes all of needs no zeros first.
 */

#include "webgpu/run-internal.h"

#include "webgpu/buffer.h"
#include "webgpu/copy.h"
#include "webgpu/encoder.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <string.h>

/* The most regions of one command that copies rows back into a buffer. */
#define RUN_ROWS_MOST	32U

/* How the bytes of a buffer copy lie. */
struct run_lay {
	uint64_t offset;		/* of the first image in the buffer */
	uint64_t stride;		/* from a row of blocks to the next */
	uint64_t image;			/* from an image to the next */
	uint64_t needed;		/* from the offset to the end of the last row */
	uint32_t row;			/* the bytes of one row of blocks */
	uint32_t rows;			/* of blocks in an image */
	uint32_t row_length;		/* in texels, for Vulkan */
};

static void run_lay_of(const struct webgpu_layout *layout, const struct webgpu_extent *size, const struct webgpu_run_block *block, struct run_lay *lay);
static int run_offset_aligned(uint32_t bytes, uint64_t offset);
static void run_buffer_region(const struct webgpu_texture_place *place, const struct webgpu_extent *size, uint32_t image, uint64_t offset, uint32_t row_length, VkBufferImageCopy *region);
static void run_transfer_barrier(VkCommandBuffer command);
static void run_rows_back(VkCommandBuffer command, VkBuffer from, uint64_t from_offset, VkBuffer to, const struct run_lay *lay, uint32_t images);
static int run_textures_direct(const struct webgpu_run *run, const struct webgpu_step *step);
static void run_image_copy(VkCommandBuffer command, const struct webgpu_step *step);
static int run_image_staged(struct webgpu_run *run, const struct webgpu_step *step);

/* Records copyBufferToTexture: 0, ENOMEM or EIO. */
int
webgpu_run_copy_buffer_texture(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *place;
	const struct webgpu_extent *size;
	const struct webgpu_run_whole *whole;
	const struct webgpu_run_texture *image;
	const struct webgpu_run_buffer *kept;
	struct webgpu_buffer *buffer;
	struct webgpu_run_whole room;
	struct webgpu_run_block block;
	struct webgpu_staging staging;
	struct run_lay lay;
	VkBufferImageCopy region;
	VkBufferCopy bytes;
	VkCommandBuffer command;
	VkImageLayout layout;
	VkBuffer from;
	uint64_t offset;
	uint32_t index;
	int aligned;
	int error;

	/* The two sides and how the bytes lie. */
	buffer = step->u.texel.buffer.buffer;
	place = &step->u.texel.texture;
	size = &step->u.texel.size;
	webgpu_run_copy_block(place->texture, place->aspects, &block);
	run_lay_of(&step->u.texel.buffer.layout, size, &block, &lay);

	/* The buffer is read and the texture written. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;
	error = webgpu_run_use(run, buffer, WEBGPU_USE_COPY_SRC);
	if (error != 0)
		return error;
	error = webgpu_run_use_place(run, place, size, WEBGPU_USE_COPY_DST);
	if (error != 0)
		return error;
	whole = webgpu_run_whole_of(place, size, &room);
	error = webgpu_run_enter(run, run->scope, whole);
	if (error != 0)
		return error;

	/* Bytes Vulkan cannot name are first copied to a place it can. */
	kept = buffer->object.native;
	from = kept->buffer;
	offset = lay.offset;
	aligned = run_offset_aligned(block.bytes, lay.offset);
	if (!aligned) {
		error = webgpu_run_staging(run, lay.needed, 16U, &staging);
		if (error != 0)
			return error;
		from = staging.buffer;
		offset = staging.offset;
	}
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;
	if (!aligned) {
		bytes.srcOffset = lay.offset;
		bytes.dstOffset = offset;
		bytes.size = lay.needed;
		vkCmdCopyBuffer(command, kept->buffer, from, 1U, &bytes);
		run_transfer_barrier(command);
	}

	/* Each image into its layer or slice. */
	image = place->texture->object.native;
	for (index = 0U; index < size->layers; index++) {
		run_buffer_region(place, size, index, offset + index * lay.image, lay.row_length, &region);
		layout = webgpu_run_part_layout(place->texture, place->level, region.imageSubresource.baseArrayLayer, place->aspects);
		vkCmdCopyBufferToImage(command, from, image->image, layout, 1U, &region);
	}
	webgpu_run_written(whole);

	/* Succeeded: the copy is recorded. */
	return 0;
}

/* Records copyTextureToBuffer: 0, ENOMEM or EIO. */
int
webgpu_run_copy_texture_buffer(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *place;
	const struct webgpu_extent *size;
	const struct webgpu_run_texture *image;
	struct webgpu_run_buffer *kept;
	struct webgpu_buffer *buffer;
	struct webgpu_run_block block;
	struct webgpu_staging staging;
	struct run_lay lay;
	VkBufferImageCopy region;
	VkCommandBuffer command;
	VkImageLayout layout;
	VkBuffer to;
	uint64_t offset;
	uint32_t index;
	int aligned;
	int error;

	/* The two sides and how the bytes lie. */
	buffer = step->u.texel.buffer.buffer;
	place = &step->u.texel.texture;
	size = &step->u.texel.size;
	webgpu_run_copy_block(place->texture, place->aspects, &block);
	run_lay_of(&step->u.texel.buffer.layout, size, &block, &lay);

	/* The texture is read and the buffer written. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;
	error = webgpu_run_use_place(run, place, size, WEBGPU_USE_COPY_SRC);
	if (error != 0)
		return error;
	error = webgpu_run_use(run, buffer, WEBGPU_USE_COPY_DST);
	if (error != 0)
		return error;
	error = webgpu_run_enter(run, run->scope, NULL);
	if (error != 0)
		return error;

	/* Bytes Vulkan cannot name are written to a place first, then row by row. */
	kept = buffer->object.native;
	to = kept->buffer;
	offset = lay.offset;
	aligned = run_offset_aligned(block.bytes, lay.offset);
	if (!aligned) {
		error = webgpu_run_staging(run, lay.needed, 16U, &staging);
		if (error != 0)
			return error;
		to = staging.buffer;
		offset = staging.offset;
	}
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Each image out of its layer or slice. */
	image = place->texture->object.native;
	for (index = 0U; index < size->layers; index++) {
		run_buffer_region(place, size, index, offset + index * lay.image, lay.row_length, &region);
		layout = webgpu_run_part_layout(place->texture, place->level, region.imageSubresource.baseArrayLayer, place->aspects);
		vkCmdCopyImageToBuffer(command, image->image, layout, to, 1U, &region);
	}

	/* Only the rows go back, so that the bytes between them stay. */
	if (!aligned) {
		run_transfer_barrier(command);
		run_rows_back(command, to, offset, kept->buffer, &lay, size->layers);
	}
	kept->cleared = 1U;

	/* Succeeded: the copy is recorded. */
	return 0;
}

/* Records copyTextureToTexture: 0, ENOMEM or EIO. */
int
webgpu_run_copy_textures(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *source;
	const struct webgpu_texture_place *target;
	const struct webgpu_extent *size;
	const struct webgpu_run_whole *whole;
	struct webgpu_run_whole room;
	VkCommandBuffer command;
	int direct;
	int error;

	/* The two sides. */
	source = &step->u.textures.source;
	target = &step->u.textures.target;
	size = &step->u.textures.size;

	/* The source is read and the destination written; they share no part. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;
	error = webgpu_run_use_place(run, source, size, WEBGPU_USE_COPY_SRC);
	if (error != 0)
		return error;
	error = webgpu_run_use_place(run, target, size, WEBGPU_USE_COPY_DST);
	if (error != 0)
		return error;
	whole = webgpu_run_whole_of(target, size, &room);
	error = webgpu_run_enter(run, run->scope, whole);
	if (error != 0)
		return error;

	/* In one command an image, or through staging memory. */
	direct = run_textures_direct(run, step);
	if (direct) {
		error = webgpu_run_record(run, &command);
		if (error != 0)
			return error;
		run_image_copy(command, step);
	} else {
		error = run_image_staged(run, step);
		if (error != 0)
			return error;
	}
	webgpu_run_written(whole);

	/* Succeeded: the copy is recorded. */
	return 0;
}

/* Gives the blocks of a texture in the one aspect a copy with linear memory names. */
void
webgpu_run_copy_block(
	const struct webgpu_texture *texture,
	uint32_t aspects,
	struct webgpu_run_block *block)
{
	const struct webgpu_format_info *info;

	/* The color's blocks, or a depth's or stencil's bytes. */
	info = webgpu_format_info(texture->shape.format);
	block->width = info->block_width;
	block->height = info->block_height;
	block->bytes = info->block_bytes;
	if (aspects == WEBGPU_ASPECT_STENCIL)
		block->bytes = 1U;
	if (aspects == WEBGPU_ASPECT_DEPTH)
		block->bytes = info->depth_bytes;
}

/* Adds the parts a copy's region names to run->scope. */
int
webgpu_run_use_place(
	struct webgpu_run *run,
	const struct webgpu_texture_place *place,
	const struct webgpu_extent *size,
	uint16_t use)
{
	uint32_t base;
	uint32_t layers;
	int error;

	/* A 3d level is one part; a 2d one has its layers. */
	base = place->origin.layers;
	layers = size->layers;
	if (place->texture->shape.dimension == WEBGPU_DIMENSION_3D) {
		base = 0U;
		layers = 1U;
	}

	error = webgpu_run_use_texture(run, place->texture, place->level, base, layers, place->aspects, use);
	if (error != 0)
		return error;

	/* Succeeded: the scope has the use. */
	return 0;
}

/*
 * Gives the parts a region writes all of, in whole, or NULL when it writes no
 * part whole: every aspect of the format and every texel of the level.
 */
const struct webgpu_run_whole *
webgpu_run_whole_of(
	const struct webgpu_texture_place *place,
	const struct webgpu_extent *size,
	struct webgpu_run_whole *whole)
{
	const struct webgpu_format_info *info;
	struct webgpu_texture *texture;
	struct webgpu_extent level;

	/* One aspect of two leaves the other to be zeros. */
	texture = place->texture;
	info = webgpu_format_info(texture->shape.format);
	if (place->aspects != info->aspects)
		return NULL;

	/* From the corner to the far edge of the level. */
	webgpu_level_size(&texture->shape, place->level, 0, &level);
	if (place->origin.width != 0U || place->origin.height != 0U)
		return NULL;
	if (size->width < level.width || size->height < level.height)
		return NULL;

	/* The layers it names, or the whole depth of a 3d level. */
	memset(whole, 0, sizeof(*whole));
	whole->resource = &texture->object;
	whole->range.base_level = place->level;
	whole->range.levels = 1U;
	whole->range.base_layer = place->origin.layers;
	whole->range.layers = size->layers;
	if (texture->shape.dimension == WEBGPU_DIMENSION_3D) {
		if (place->origin.layers != 0U || size->layers < level.layers)
			return NULL;
		whole->range.base_layer = 0U;
		whole->range.layers = 1U;
	}

	/* The parts written whole. */
	return whole;
}

/*
 * Gives Vulkan's region of one image of a copy: its layer of a 2d texture or
 * slice of a 3d one, and the texels of it, cut at the level's edge as Vulkan
 * asks of blocks that reach past it.
 */
void
webgpu_run_copy_region(
	const struct webgpu_texture_place *place,
	const struct webgpu_extent *size,
	uint32_t image,
	VkImageSubresourceLayers *subresource,
	VkOffset3D *offset,
	VkExtent3D *extent)
{
	const struct webgpu_texture *texture;
	struct webgpu_extent level;

	texture = place->texture;
	webgpu_level_size(&texture->shape, place->level, 0, &level);

	/* The aspects of the copy. */
	memset(subresource, 0, sizeof(*subresource));
	if ((place->aspects & WEBGPU_ASPECT_COLOR) != 0U)
		subresource->aspectMask |= VK_IMAGE_ASPECT_COLOR_BIT;
	if ((place->aspects & WEBGPU_ASPECT_DEPTH) != 0U)
		subresource->aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if ((place->aspects & WEBGPU_ASPECT_STENCIL) != 0U)
		subresource->aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
	subresource->mipLevel = place->level;
	subresource->baseArrayLayer = place->origin.layers + image;
	subresource->layerCount = 1U;

	/* Where it starts; a 3d texture's images are slices. */
	offset->x = (int32_t)place->origin.width;
	offset->y = (int32_t)place->origin.height;
	offset->z = 0;
	if (texture->shape.dimension == WEBGPU_DIMENSION_3D) {
		subresource->baseArrayLayer = 0U;
		offset->z = (int32_t)(place->origin.layers + image);
	}

	/* The texels, no further than the level's edge. */
	extent->width = size->width;
	if (extent->width > level.width - place->origin.width)
		extent->width = level.width - place->origin.width;
	extent->height = size->height;
	if (extent->height > level.height - place->origin.height)
		extent->height = level.height - place->origin.height;
	extent->depth = 1U;
}

/* Works out how the bytes of a buffer copy lie; the steps left out were put into the layout. */
static void
run_lay_of(
	const struct webgpu_layout *layout,
	const struct webgpu_extent *size,
	const struct webgpu_run_block *block,
	struct run_lay *lay)
{
	/* The rows of blocks of one image. */
	lay->offset = layout->offset;
	lay->row = size->width / block->width * block->bytes;
	lay->rows = size->height / block->height;
	lay->stride = layout->row_bytes;
	lay->image = (uint64_t)layout->row_bytes * layout->rows;
	lay->needed = (uint64_t)(size->layers - 1U) * lay->image + (uint64_t)(lay->rows - 1U) * lay->stride + lay->row;

	/*
	 * The step of rows is a multiple of 256 and so of the block's bytes when
	 * there is more than one row; one row is laid out as it is.
	 */
	lay->row_length = size->width;
	if (lay->rows > 1U)
		lay->row_length = layout->row_bytes / block->bytes * block->width;
}

/* Tells whether Vulkan can name a buffer's offset for blocks of so many bytes. */
static int
run_offset_aligned(
	uint32_t bytes,
	uint64_t offset)
{
	/* A multiple of the block's bytes it is already; one of 4 too for the small ones. */
	if (bytes >= 4U)
		return 1;
	if (offset % 4U == 0U)
		return 1;

	/* Not one Vulkan takes. */
	return 0;
}

/* Fills the region of one image of a copy with a buffer. */
static void
run_buffer_region(
	const struct webgpu_texture_place *place,
	const struct webgpu_extent *size,
	uint32_t image,
	uint64_t offset,
	uint32_t row_length,
	VkBufferImageCopy *region)
{
	/* The image's texels, and the bytes from its offset. */
	memset(region, 0, sizeof(*region));
	webgpu_run_copy_region(place, size, image, &region->imageSubresource, &region->imageOffset, &region->imageExtent);
	region->bufferOffset = offset;
	region->bufferRowLength = row_length;
	region->bufferImageHeight = size->height;
}

/* Makes what the transfers wrote into staging memory readable by the next ones. */
static void
run_transfer_barrier(
	VkCommandBuffer command)
{
	VkMemoryBarrier barrier;

	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
}

/* Copies the rows of the images from a staging place into a buffer, some rows a command. */
static void
run_rows_back(
	VkCommandBuffer command,
	VkBuffer from,
	uint64_t from_offset,
	VkBuffer to,
	const struct run_lay *lay,
	uint32_t images)
{
	VkBufferCopy regions[RUN_ROWS_MOST];
	uint32_t count;
	uint32_t image;
	uint32_t row;
	uint64_t at;

	/* Each row of each image, in the same place from the offset on both sides. */
	count = 0U;
	for (image = 0U; image < images; image++) {
		for (row = 0U; row < lay->rows; row++) {
			at = image * lay->image + row * lay->stride;
			regions[count].srcOffset = from_offset + at;
			regions[count].dstOffset = lay->offset + at;
			regions[count].size = lay->row;
			count++;
			if (count < RUN_ROWS_MOST)
				continue;
			vkCmdCopyBuffer(command, from, to, count, regions);
			count = 0U;
		}
	}

	/* The last ones. */
	if (count > 0U)
		vkCmdCopyBuffer(command, from, to, count, regions);
}

/* Tells whether vkCmdCopyImage can make a copy between textures as it is. */
static int
run_textures_direct(
	const struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *source;
	const struct webgpu_texture_place *target;
	VkImageSubresourceLayers subresource;
	VkOffset3D offset;
	VkExtent3D from;
	VkExtent3D to;
	int solid;

	source = &step->u.textures.source;
	target = &step->u.textures.target;

	/* Between a 3d texture and a 2d one only with VK_KHR_maintenance1. */
	solid = source->texture->shape.dimension == WEBGPU_DIMENSION_3D;
	if (solid != (target->texture->shape.dimension == WEBGPU_DIMENSION_3D) && run->sliced_views == 0U)
		return 0;

	/* One extent serves both sides only when their levels cut it alike. */
	webgpu_run_copy_region(source, &step->u.textures.size, 0U, &subresource, &offset, &from);
	webgpu_run_copy_region(target, &step->u.textures.size, 0U, &subresource, &offset, &to);
	if (from.width != to.width || from.height != to.height)
		return 0;

	/* As it is. */
	return 1;
}

/* Records vkCmdCopyImage of each image, with every aspect of the VkImage. */
static void
run_image_copy(
	VkCommandBuffer command,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *source;
	const struct webgpu_texture_place *target;
	const struct webgpu_extent *size;
	const struct webgpu_run_texture *from;
	const struct webgpu_run_texture *to;
	VkImageCopy region;
	VkExtent3D extent;
	VkImageLayout from_layout;
	VkImageLayout to_layout;
	uint32_t index;

	source = &step->u.textures.source;
	target = &step->u.textures.target;
	size = &step->u.textures.size;
	from = source->texture->object.native;
	to = target->texture->object.native;

	/* Image by image, each with its layouts. */
	for (index = 0U; index < size->layers; index++) {
		memset(&region, 0, sizeof(region));
		webgpu_run_copy_region(source, size, index, &region.srcSubresource, &region.srcOffset, &region.extent);
		webgpu_run_copy_region(target, size, index, &region.dstSubresource, &region.dstOffset, &extent);
		region.srcSubresource.aspectMask = from->aspects;
		region.dstSubresource.aspectMask = to->aspects;
		from_layout = webgpu_run_part_layout(source->texture, source->level, region.srcSubresource.baseArrayLayer, source->aspects);
		to_layout = webgpu_run_part_layout(target->texture, target->level, region.dstSubresource.baseArrayLayer, target->aspects);
		vkCmdCopyImage(command, from->image, from_layout, to->image, to_layout, 1U, &region);
	}
}

/*
 * Records a copy between textures through staging memory, whose rows hold the
 * whole blocks of the copy; only color textures need it.
 */
static int
run_image_staged(
	struct webgpu_run *run,
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *source;
	const struct webgpu_texture_place *target;
	const struct webgpu_extent *size;
	const struct webgpu_run_texture *from;
	const struct webgpu_run_texture *to;
	struct webgpu_run_block block;
	struct webgpu_staging staging;
	VkBufferImageCopy region;
	VkCommandBuffer command;
	VkImageLayout layout;
	VkDeviceSize image;
	uint32_t index;
	int error;

	source = &step->u.textures.source;
	target = &step->u.textures.target;
	size = &step->u.textures.size;
	from = source->texture->object.native;
	to = target->texture->object.native;
	assert(from->aspects == VK_IMAGE_ASPECT_COLOR_BIT);

	/* The bytes of one image's blocks, and a place for them all. */
	webgpu_run_copy_block(source->texture, source->aspects, &block);
	image = (VkDeviceSize)(size->width / block.width) * (size->height / block.height) * block.bytes;
	error = webgpu_run_staging(run, image * size->layers, 16U, &staging);
	if (error != 0)
		return error;
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Out of the source. */
	for (index = 0U; index < size->layers; index++) {
		run_buffer_region(source, size, index, staging.offset + index * image, size->width, &region);
		layout = webgpu_run_part_layout(source->texture, source->level, region.imageSubresource.baseArrayLayer, source->aspects);
		vkCmdCopyImageToBuffer(command, from->image, layout, staging.buffer, 1U, &region);
	}
	run_transfer_barrier(command);

	/* Into the destination. */
	for (index = 0U; index < size->layers; index++) {
		run_buffer_region(target, size, index, staging.offset + index * image, size->width, &region);
		layout = webgpu_run_part_layout(target->texture, target->level, region.imageSubresource.baseArrayLayer, target->aspects);
		vkCmdCopyBufferToImage(command, staging.buffer, to->image, layout, 1U, &region);
	}

	/* Succeeded: the copy is recorded. */
	return 0;
}
