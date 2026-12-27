/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the row pitch of an image the GHCI Vulkan driver draws
 * into (src/drivers/gpu/ghci/vk/vk-execute.c, vk-layout.c and layout.h).
 *
 * The driver's own blits, resolves and clears make a render pass of an
 * image that need not have been made as an attachment, so every image's
 * rows must keep the attachment's rule: at least roundup(width, 2) x
 * samples x texel bytes, and a multiple of min(64, 2 x samples x texel
 * bytes).  The texture unit works the row out for itself from the width and
 * the descriptor's ROW_ALIGN_LOG2, so the descriptors made of the same
 * image must name the same row.
 *
 * The rules are written out here from the specification, not taken from the
 * driver.  Every width from 1 to 65, every level of it, texels of 1, 2, 4,
 * 8 and 16 bytes and 1 and 4 samples are tried, and the 4x4 block formats,
 * whose rows are never aligned.
 *
 * The driver's two files are compiled within the test, to reach the static
 * functions that fill the target of a draw and the descriptors; what the
 * test does not call is dropped by the linker
 * (tests/ghci-image-pitch-host-test.sh).
 *
 * Values referenced: lumiere-gpu 7ad94ef2 ghci-1.1.md (section 8.4, Strict
 * Linear Layout & Row Pitch; section 8.5.2, the row bytes of a level).
 */

#include "drivers/gpu/ghci/vk/vk-execute.c"
#include "drivers/gpu/ghci/vk/vk-layout.c"

#include <stdio.h>
#include <string.h>

/* The widths tried, 1 to this. */
#define WIDTH_MAX 65U

/* The rows of a level looked at for a pair of pixels cut by a memory line. */
#define PAIR_ROWS 8U

/* The bytes of a memory line, which the attachment's writes are made in. */
#define LINE_BYTES 64U

/* A format of a texel (or block) size. */
struct pitch_format {
	uint32_t format;
	uint32_t bytes;
};

/* The checks that failed, and all of them. */
static unsigned failures;
static unsigned checks;

/* One format of each texel size a colour attachment has. */
static const struct pitch_format texel_formats[] = {
	{ VK_FORMAT_R8_UNORM, 1U },
	{ VK_FORMAT_R8G8_UNORM, 2U },
	{ VK_FORMAT_R8G8B8A8_UNORM, 4U },
	{ VK_FORMAT_R16G16B16A16_SFLOAT, 8U },
	{ VK_FORMAT_R32G32B32A32_SFLOAT, 16U }
};

/* One format of each block size. */
static const struct pitch_format block_formats[] = {
	{ VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8U },
	{ VK_FORMAT_BC3_UNORM_BLOCK, 16U }
};

static void expect(int condition, const char *what, const struct ghci_vk_image *image, uint32_t level, uint32_t got, uint32_t want);
static void image_fill(struct ghci_vk_image *image, const struct pitch_format *format, uint32_t block, uint32_t type, uint32_t width, uint32_t samples);
static uint32_t field(const uint8_t *descriptor, uint32_t offset, uint32_t bytes);
static uint32_t sampler_row(const uint8_t *descriptor, uint32_t bytes, uint32_t block);
static void check_target(const struct ghci_vk_image *image, uint32_t level);
static void check_descriptors(const struct ghci_vk_image *image, uint32_t level);
static void check_view(const struct ghci_vk_image *image, uint32_t level);

int
main(void)
{
	struct ghci_vk_image image;
	uint32_t width;
	uint32_t level;
	size_t index;

	/* Each texel size and width: every level of one sample, 2D and 3D, and the one level of four samples. */
	for (index = 0U; index < sizeof(texel_formats) / sizeof(texel_formats[0]); index++) {
		for (width = 1U; width <= WIDTH_MAX; width++) {
			image_fill(&image, &texel_formats[index], 0U, (uint32_t)VK_IMAGE_TYPE_2D, width, 1U);
			for (level = 0U; level < image.layout.levels; level++) {
				check_target(&image, level);
				check_descriptors(&image, level);
				check_view(&image, level);
			}
			image_fill(&image, &texel_formats[index], 0U, (uint32_t)VK_IMAGE_TYPE_3D, width, 1U);
			for (level = 0U; level < image.layout.levels; level++) {
				check_target(&image, level);
				check_descriptors(&image, level);
			}
			image_fill(&image, &texel_formats[index], 0U, (uint32_t)VK_IMAGE_TYPE_2D, width, 4U);
			check_target(&image, 0U);
			check_descriptors(&image, 0U);
			check_view(&image, 0U);
		}
	}

	/* The block formats, which are sampled alone. */
	for (index = 0U; index < sizeof(block_formats) / sizeof(block_formats[0]); index++) {
		for (width = 1U; width <= WIDTH_MAX; width++) {
			image_fill(&image, &block_formats[index], 1U, (uint32_t)VK_IMAGE_TYPE_2D, width, 1U);
			for (level = 0U; level < image.layout.levels; level++) {
				check_descriptors(&image, level);
				check_view(&image, level);
			}
		}
	}

	/* The count, last. */
	printf("ghci-image-pitch-host-test: %u passed, %u failed\n", checks - failures, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every row keeps both rules. */
	return 0;
}

/* Reports one check, the first failures of them in words. */
static void
expect(
	int condition,
	const char *what,
	const struct ghci_vk_image *image,
	uint32_t level,
	uint32_t got,
	uint32_t want)
{
	/* One that holds is only counted. */
	checks++;
	if (condition)
		return;

	/* The first few say which image it is. */
	failures++;
	if (failures <= 10U) {
		printf("FAIL %s: format %u, width %u, level %u, %u samples: %u, wanted %u\n",
		       what,
		       (unsigned)image->format,
		       (unsigned)image->layout.width,
		       (unsigned)level,
		       (unsigned)image->layout.samples,
		       (unsigned)got,
		       (unsigned)want);
	}
}

/* Fills an image that no attachment usage was asked for, with every level its width has (one of a multisampled image). */
static void
image_fill(
	struct ghci_vk_image *image,
	const struct pitch_format *format,
	uint32_t block,
	uint32_t type,
	uint32_t width,
	uint32_t samples)
{
	uint32_t levels;

	/* The levels down to one texel. */
	levels = 1U;
	while (samples == 1U && (width >> levels) != 0U)
		levels++;

	/* The image: sampled, and written by copies, blits and clears. */
	memset(image, 0, sizeof(*image));
	image->format = format->format;
	image->type = type;
	image->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	image->layout.texel_bytes = format->bytes;
	image->layout.block = block;
	image->layout.width = width;
	image->layout.height = 5U;
	image->layout.depth = 1U;
	if (type == (uint32_t)VK_IMAGE_TYPE_3D)
		image->layout.depth = 3U;
	image->layout.levels = levels;
	image->layout.layers = 1U;
	image->layout.samples = samples;
}

/* Reads a little-endian field of a descriptor. */
static uint32_t
field(
	const uint8_t *descriptor,
	uint32_t offset,
	uint32_t bytes)
{
	uint32_t value;
	uint32_t index;

	/* Each byte, the lowest first. */
	value = 0U;
	for (index = 0U; index < bytes; index++)
		value |= (uint32_t)descriptor[offset + index] << (8U * index);

	/* Succeeded: the field. */
	return value;
}

/* Reports the row the texture unit works out from a descriptor's width, samples and ROW_ALIGN_LOG2. */
static uint32_t
sampler_row(
	const uint8_t *descriptor,
	uint32_t bytes,
	uint32_t block)
{
	uint32_t width;
	uint32_t samples;
	uint32_t align;

	/* The fields it reads. */
	width = field(descriptor, 0x08U, 2U);
	samples = field(descriptor, 0x18U, 1U);
	align = 1U << ((field(descriptor, 0x1AU, 2U) >> 3) & 3U);

	/* Blocks, whole. */
	if (block != 0U)
		return (width + 3U) / 4U * bytes;

	/* An even number of pixels, each with its samples. */
	if (samples > 1U)
		return (width + 1U) / 2U * 2U * samples * bytes;

	/* Succeeded: texels, rounded up as the descriptor says. */
	return (width + align - 1U) / align * align * bytes;
}

/* Checks the pitch of a draw's target, and that no pair of pixels of its rows is cut by a memory line. */
static void
check_target(
	const struct ghci_vk_image *image,
	uint32_t level)
{
	struct slice_target target;
	uint32_t pixel;
	uint32_t least;
	uint32_t multiple;
	uint32_t x;
	uint32_t y;
	uint32_t first;
	uint32_t last;
	uint32_t cut;

	/* The target of a draw, as the driver's blits, resolves and clears make it. */
	meta_target(image, 0x100000U, level, 0U, &target);

	/* The rule of an attachment's row pitch. */
	pixel = image->layout.samples * image->layout.texel_bytes;
	least = (target.width + 1U) / 2U * 2U * pixel;
	multiple = 2U * pixel;
	if (multiple > LINE_BYTES)
		multiple = LINE_BYTES;
	expect(target.pitch >= least, "a target's pitch is its even row or more", image, level, target.pitch, least);
	expect(target.pitch % multiple == 0U, "a target's pitch is a multiple of its pixel pairs", image, level, target.pitch % multiple, 0U);
	expect(target.va % LINE_BYTES == 0U, "a target starts on a memory line", image, level, (uint32_t)(target.va % LINE_BYTES), 0U);

	/* The same said of the memory: the first texels (sample 0) of a pair of pixels share a line. */
	if (multiple == LINE_BYTES)
		return;
	cut = 0U;
	for (y = 0U; y < PAIR_ROWS; y++) {
		for (x = 0U; x < target.width; x += 2U) {
			first = y * target.pitch + x * pixel;
			last = first + 2U * pixel - 1U;
			if (first / LINE_BYTES != last / LINE_BYTES)
				cut++;
		}
	}
	expect(cut == 0U, "pairs of pixels cut by a memory line", image, level, cut, 0U);
}

/* Checks that the descriptor of a draw's source names the row the texture unit works out. */
static void
check_descriptors(
	const struct ghci_vk_image *image,
	uint32_t level)
{
	uint8_t descriptor[GHCI_TEXTURE_DESC_BYTES];
	uint32_t want;
	uint32_t got;

	/* A 3D image's level, or one layer of a 2D image. */
	memset(descriptor, 0, sizeof(descriptor));
	if (image->type == (uint32_t)VK_IMAGE_TYPE_3D)
		meta_texture_3d(image, 0x100000U, level, descriptor);
	else
		meta_texture(image, 0x100000U, level, 0U, descriptor);

	/* The row it names is the one the texture unit steps by. */
	got = field(descriptor, 0x10U, 4U);
	want = sampler_row(descriptor, image->layout.texel_bytes, image->layout.block);
	expect(got == want, "a source descriptor's row", image, level, got, want);

	/* Blocks have no alignment in texels. */
	if (image->layout.block != 0U) {
		got = field(descriptor, 0x1AU, 2U);
		expect((got & (3U << 3)) == 0U, "a block source's ROW_ALIGN_LOG2", image, level, got, 0U);
	}
}

/* Checks the two descriptors of an image view in the same way. */
static void
check_view(
	const struct ghci_vk_image *image,
	uint32_t level)
{
	VkImageViewCreateInfo info;
	struct ghci_vk_image_view view;
	struct ghci_caps caps;
	uint32_t rows;
	uint32_t result;
	uint32_t want;
	uint32_t got;

	/* A 2D view from the level to the last. */
	memset(&info, 0, sizeof(info));
	info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	info.format = (VkFormat)image->format;
	memset(&view, 0, sizeof(view));
	view.format = image->format;
	view.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	view.base_level = level;
	view.levels = image->layout.levels - level;
	view.layers = 1U;
	view.samples = image->layout.samples;
	view.width = ghci_layout_extent(image->layout.width, level);
	view.height = ghci_layout_extent(image->layout.height, level);
	view.row_pitch = ghci_layout_row(&image->layout, level);
	view.va = 0x100000U;

	/* A texture unit that reads every level. */
	memset(&caps, 0, sizeof(caps));
	caps.max_mip_levels = 13U;
	result = image_view_descriptors(&caps, image, &info, &view);
	expect(result == (uint32_t)VK_SUCCESS, "a view's descriptors", image, level, result, (uint32_t)VK_SUCCESS);

	/* The sampled image's descriptor. */
	got = field(view.sampled, 0x10U, 4U);
	want = sampler_row(view.sampled, image->layout.texel_bytes, image->layout.block);
	expect(got == want, "a sampled view's row", image, level, got, want);

	/* The storage image's and input attachment's. */
	got = field(view.single, 0x10U, 4U);
	want = sampler_row(view.single, image->layout.texel_bytes, image->layout.block);
	expect(got == want, "a single view's row", image, level, got, want);

	/* The next level starts where the texture unit looks for it: past this one's rows, on a memory line. */
	if (level + 1U >= image->layout.levels)
		return;
	rows = view.height;
	if (image->layout.block != 0U)
		rows = (rows + 3U) / 4U;
	want = sampler_row(view.sampled, image->layout.texel_bytes, image->layout.block) * rows;
	want = (want + LINE_BYTES - 1U) / LINE_BYTES * LINE_BYTES;
	got = ghci_layout_level_offset(&image->layout, level + 1U) - ghci_layout_level_offset(&image->layout, level);
	expect(got == want, "the next level's place", image, level, got, want);
}
