/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue's writeTexture: the page's rows, packed tight into staging memory,
 * and copied into the texture in the order of the queue.  A write larger than
 * RUN_WRITE_MOST goes in pieces of some rows of one image each.  The part
 * the write covers whole needs no zeros first.
 */

#include "webgpu/run-internal.h"

#include "webgpu/copy.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The most bytes of one piece of a write. */
#define RUN_WRITE_MOST	((uint64_t)16U << 20)

static int run_write_rows(struct webgpu_run *run, const struct webgpu_texture_write *write, const unsigned char *bytes, const struct webgpu_run_block *block, uint32_t image, uint32_t first, uint32_t rows);

/*
 * Records writeTexture: 0, ENOMEM or EIO.  The device layer checked the region
 * and that bytes hold it, and put the steps left out into the layout.
 */
int
webgpu_run_write_texture(
	void *native,
	const struct webgpu_texture_write *write,
	const void *bytes)
{
	struct webgpu_run *run;
	const struct webgpu_run_whole *whole;
	struct webgpu_run_whole room;
	struct webgpu_run_block block;
	uint64_t row;
	uint64_t most;
	uint32_t block_rows;
	uint32_t image;
	uint32_t first;
	uint32_t rows;
	int error;

	/* A lost run records nothing. */
	run = native;
	if (run->lost)
		return EIO;

	/* The texture is written, without zeros where all of it is. */
	error = webgpu_run_scope_begin(run);
	if (error != 0)
		return error;
	error = webgpu_run_use_place(run, &write->target, &write->size, WEBGPU_USE_COPY_DST);
	if (error != 0)
		return error;
	whole = webgpu_run_whole_of(&write->target, &write->size, &room);
	error = webgpu_run_enter(run, run->scope, whole);
	if (error != 0)
		return error;

	/* The rows of blocks of one image, and how many go in a piece. */
	webgpu_run_copy_block(write->target.texture, write->target.aspects, &block);
	row = (uint64_t)(write->size.width / block.width) * block.bytes;
	block_rows = write->size.height / block.height;
	most = RUN_WRITE_MOST / row;
	if (most == 0U)
		most = 1U;

	/* Each image, some rows at a time. */
	for (image = 0U; image < write->size.layers; image++) {
		for (first = 0U; first < block_rows; first += rows) {
			rows = block_rows - first;
			if (rows > most)
				rows = (uint32_t)most;
			error = run_write_rows(run, write, bytes, &block, image, first, rows);
			if (error != 0)
				return error;
		}
	}
	webgpu_run_written(whole);

	/* Succeeded: the write is in the batch. */
	return 0;
}

/* Records the copy of some rows of one image, from staging memory. */
static int
run_write_rows(
	struct webgpu_run *run,
	const struct webgpu_texture_write *write,
	const unsigned char *bytes,
	const struct webgpu_run_block *block,
	uint32_t image,
	uint32_t first,
	uint32_t rows)
{
	const struct webgpu_run_texture *kept;
	struct webgpu_staging staging;
	VkBufferImageCopy region;
	VkCommandBuffer command;
	VkImageLayout layout;
	uint64_t row;
	uint64_t at;
	uint32_t index;
	uint32_t height;
	int error;

	/* A place for the rows, packed; asking for it may send the batch. */
	row = (uint64_t)(write->size.width / block->width) * block->bytes;
	error = webgpu_run_staging(run, row * rows, 16U, &staging);
	if (error != 0)
		return error;

	/* Each of the page's rows. */
	for (index = 0U; index < rows; index++) {
		at = write->layout.offset + (uint64_t)image * write->layout.rows * write->layout.row_bytes;
		at += (uint64_t)(first + index) * write->layout.row_bytes;
		assert(at + row <= write->bytes);
		memcpy(staging.mapped + index * row, bytes + at, (size_t)row);
	}
	error = webgpu_run_record(run, &command);
	if (error != 0)
		return error;

	/* Into the image's rows from first on, no further than the level's edge. */
	memset(&region, 0, sizeof(region));
	webgpu_run_copy_region(&write->target, &write->size, image, &region.imageSubresource, &region.imageOffset, &region.imageExtent);
	region.bufferOffset = staging.offset;
	region.bufferRowLength = write->size.width;
	region.bufferImageHeight = rows * block->height;
	region.imageOffset.y += (int32_t)(first * block->height);
	height = region.imageExtent.height - first * block->height;
	if (height > rows * block->height)
		height = rows * block->height;
	region.imageExtent.height = height;

	kept = write->target.texture->object.native;
	layout = webgpu_run_part_layout(write->target.texture, write->target.level, region.imageSubresource.baseArrayLayer, write->target.aspects);
	vkCmdCopyBufferToImage(command, staging.buffer, kept->image, layout, 1U, &region);

	/* Succeeded: the rows are recorded. */
	return 0;
}
