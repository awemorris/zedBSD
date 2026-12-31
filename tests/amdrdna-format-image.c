/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The image half of tests/amdrdna-format-host-test.c: it includes
 * vk-resource.c to reach the check of an image's usages and its layout,
 * which are private to that file.
 */

#include "drivers/gpu/amdrdna/vk/vk-resource.c"
#include "tests/amdrdna-format-host-test.h"

/* The size of the images. */
#define IMAGE_WIDTH	64U
#define IMAGE_HEIGHT	32U

/*
 * Reports whether a 64x32 image of one level, a format and usages is made,
 * and its bytes a texel and a row.
 */
bool
test_format_image(
	uint32_t format,
	uint32_t usage,
	uint32_t *texel_bytes,
	uint32_t *pitch)
{
	VkImageCreateInfo info;
	struct amdrdna_vk_image image;
	int supported;

	/* The image as an application asks for it. */
	kern_memset(&info, 0, sizeof(info));
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = (VkFormat)format;
	info.extent.width = IMAGE_WIDTH;
	info.extent.height = IMAGE_HEIGHT;
	info.extent.depth = 1U;
	info.mipLevels = 1U;
	info.arrayLayers = 1U;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.usage = usage;

	/* An image the executor refuses. */
	supported = resource_image_supported(&info);
	if (supported == 0)
		return false;

	/* The layout of one it makes. */
	kern_memset(&image, 0, sizeof(image));
	image.type = VK_IMAGE_TYPE_2D;
	image.format = format;
	image.width = IMAGE_WIDTH;
	image.height = IMAGE_HEIGHT;
	image.samples = 1U;
	image.slices = 1U;
	image.levels = 1U;
	image.usage = usage;
	resource_lay_out(&image);
	*texel_bytes = image.texel_bytes;
	*pitch = image.pitch;

	/* Succeeded: the image is laid out. */
	return true;
}
