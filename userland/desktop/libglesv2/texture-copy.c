/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies between images OpenGL ES makes on the device, without the CPU
 * and without waiting for it: a texture's levels newer there, from the image
 * before into the one made again, a framebuffer's pixels into a level of a
 * texture (glCopyTexImage2D, glCopyTexSubImage2D), and the mipmaps, each
 * level blitted from the one above it (glGenerateMipmap).
 */

#include <string.h>

#include "gles.h"

static void copy_barrier(VkCommandBuffer command, VkImage image, VkImageAspectFlags aspects, uint32_t level, uint32_t levels,
			 uint32_t layer, uint32_t layers, VkImageLayout from, VkImageLayout to);

/*
 * Records copies of levels of an image a texture had, at rest to be sampled,
 * into the one made again, which is ready to be copied into.
 */
void
gles_record_level_copies(
	VkCommandBuffer command,
	VkImage from,
	VkImage to,
	VkImageAspectFlags aspects,
	uint32_t count,
	const VkImageCopy *copies)
{
	/* The image before is read, after everything that wrote it. */
	copy_barrier(command, from, aspects, 0U, VK_REMAINING_MIP_LEVELS, 0U, VK_REMAINING_ARRAY_LAYERS,
		     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	vkCmdCopyImage(command, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, copies);

	/* At rest again, until it is let go. */
	copy_barrier(command, from, aspects, 0U, VK_REMAINING_MIP_LEVELS, 0U, VK_REMAINING_ARRAY_LAYERS,
		     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/*
 * Records the copy of a rectangle of the image a framebuffer object is read
 * from into a level of a texture's image, both at rest before and after.
 */
void
gles_record_copy(
	VkCommandBuffer command,
	const struct gles_read *source,
	VkImage to,
	const VkImageCopy *region)
{
	const VkImageSubresourceLayers *into;

	/* The source's level and layer to be read, the texture's to be written. */
	into = &region->dstSubresource;
	copy_barrier(command, source->image, VK_IMAGE_ASPECT_COLOR_BIT, source->level, 1U, source->layer, 1U,
		     source->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	copy_barrier(command, to, VK_IMAGE_ASPECT_COLOR_BIT, into->mipLevel, 1U, into->baseArrayLayer, 1U,
		     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	vkCmdCopyImage(command, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, region);

	/* Both at rest again. */
	copy_barrier(command, source->image, VK_IMAGE_ASPECT_COLOR_BIT, source->level, 1U, source->layer, 1U,
		     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source->layout);
	copy_barrier(command, to, VK_IMAGE_ASPECT_COLOR_BIT, into->mipLevel, 1U, into->baseArrayLayer, 1U,
		     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/*
 * Records the mipmaps of an image at rest to be sampled: every level below
 * the first (of levels, of a size, in every layer) blitted from the one above
 * it with a linear filter, and every level at rest again.
 */
void
gles_record_mipmaps(
	VkCommandBuffer command,
	VkImage image,
	uint32_t levels,
	uint32_t layers,
	int width,
	int height,
	int depth)
{
	VkImageLayout written;
	VkImageBlit blit;
	uint32_t level;

	/* The first level holds what the others are made of. */
	written = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	/* Each level from the one above it, which is read once it is written. */
	for (level = 1U; level < levels; level++) {
		copy_barrier(command, image, VK_IMAGE_ASPECT_COLOR_BIT, level - 1U, 1U, 0U, layers,
			     written, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		copy_barrier(command, image, VK_IMAGE_ASPECT_COLOR_BIT, level, 1U, 0U, layers,
			     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		/* The whole of the level above into the whole of this one, halved. */
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.mipLevel = level - 1U;
		blit.srcSubresource.layerCount = layers;
		blit.srcOffsets[1].x = width;
		blit.srcOffsets[1].y = height;
		blit.srcOffsets[1].z = depth;
		if (width > 1)
			width /= 2;
		if (height > 1)
			height /= 2;
		if (depth > 1)
			depth /= 2;
		blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.dstSubresource.mipLevel = level;
		blit.dstSubresource.layerCount = layers;
		blit.dstOffsets[1].x = width;
		blit.dstOffsets[1].y = height;
		blit.dstOffsets[1].z = depth;
		vkCmdBlitImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			       1U, &blit, VK_FILTER_LINEAR);

		/* The level above at rest again. */
		copy_barrier(command, image, VK_IMAGE_ASPECT_COLOR_BIT, level - 1U, 1U, 0U, layers,
			     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		written = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	}

	/* The last level at rest too. */
	copy_barrier(command, image, VK_IMAGE_ASPECT_COLOR_BIT, levels - 1U, 1U, 0U, layers,
		     written, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* Records a change of the layout of levels and layers of an image, after everything recorded before and ahead of everything after. */
static void
copy_barrier(
	VkCommandBuffer command,
	VkImage image,
	VkImageAspectFlags aspects,
	uint32_t level,
	uint32_t levels,
	uint32_t layer,
	uint32_t layers,
	VkImageLayout from,
	VkImageLayout to)
{
	VkImageMemoryBarrier barrier;

	/* The levels and layers named, from one layout to the other. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = aspects;
	barrier.subresourceRange.baseMipLevel = level;
	barrier.subresourceRange.levelCount = levels;
	barrier.subresourceRange.baseArrayLayer = layer;
	barrier.subresourceRange.layerCount = layers;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}
