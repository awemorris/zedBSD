/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the formats the amdrdna Vulkan executor says a shader
 * samples: the float formats of 16 and 32 bits are sampled and filtered,
 * the integer formats are sampled only; an image of each is made with the
 * usages a texture has, with the format's bytes a texel; and its image
 * descriptor carries the format's number and its missing channels.
 *
 * The expected values are the Vulkan specification's sizes and required
 * features and the numbers of the GFX10_FORMAT enum of Mesa 25.0.7
 * (src/amd/registers/gfx10-rsrc.json), not the executor's code.
 *
 * Build and run:
 *   sh tests/amdrdna-format-host-test.sh [WORKDIR]
 */

#include <stdio.h>

#include "drivers/gpu/amdrdna/vk/vk-device.c"
#include "tests/amdrdna-format-host-test.h"
#include <kern/klog.h>

/* The usages of a texture: sampled, written and read back; and of one a shader also stores into. */
#define TEST_TEXTURE_USAGES	(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
#define TEST_STORED_USAGES	(TEST_TEXTURE_USAGES | VK_IMAGE_USAGE_STORAGE_BIT)

/* The place of the format in the descriptor's second word, and of the four channel selects in its fourth. */
#define TEST_CODE_SHIFT		20U
#define TEST_CODE_MASK		0x1ffU
#define TEST_SELECT_MASK	0xfffU

/* The channel selects of the formats of one, two and four channels: zero 0, one 1, red 4, green 5, blue 6, alpha 7. */
#define TEST_SELECT_ONE		(4U | (0U << 3) | (0U << 6) | (1U << 9))
#define TEST_SELECT_TWO		(4U | (5U << 3) | (0U << 6) | (1U << 9))
#define TEST_SELECT_FOUR	(4U | (5U << 3) | (6U << 6) | (7U << 9))

/* One format: its name, whether it is filtered and drawn into, its bytes a texel, its GFX10 number and its selects. */
struct test_format {
	const char *name;
	uint32_t format;
	bool filtered;
	bool drawn;
	uint32_t bytes;
	uint32_t code;
	uint32_t select;
};

static const struct test_format test_formats[] = {
	{ "R16_SFLOAT", VK_FORMAT_R16_SFLOAT, true, false, 2U, 13U, TEST_SELECT_ONE },
	{ "R16G16_SFLOAT", VK_FORMAT_R16G16_SFLOAT, true, false, 4U, 29U, TEST_SELECT_TWO },
	{ "R16G16B16A16_SFLOAT", VK_FORMAT_R16G16B16A16_SFLOAT, true, true, 8U, 71U, TEST_SELECT_FOUR },
	{ "R32_SFLOAT", VK_FORMAT_R32_SFLOAT, true, true, 4U, 22U, TEST_SELECT_ONE },
	{ "R32G32_SFLOAT", VK_FORMAT_R32G32_SFLOAT, true, true, 8U, 64U, TEST_SELECT_TWO },
	{ "R32G32B32A32_SFLOAT", VK_FORMAT_R32G32B32A32_SFLOAT, true, true, 16U, 77U, TEST_SELECT_FOUR },
	{ "R8G8B8A8_SNORM", VK_FORMAT_R8G8B8A8_SNORM, true, true, 4U, 57U, TEST_SELECT_FOUR },
	{ "R8G8B8A8_UINT", VK_FORMAT_R8G8B8A8_UINT, false, true, 4U, 60U, TEST_SELECT_FOUR },
	{ "R8G8B8A8_SINT", VK_FORMAT_R8G8B8A8_SINT, false, true, 4U, 61U, TEST_SELECT_FOUR },
	{ "R16G16B16A16_UINT", VK_FORMAT_R16G16B16A16_UINT, false, true, 8U, 69U, TEST_SELECT_FOUR },
	{ "R16G16B16A16_SINT", VK_FORMAT_R16G16B16A16_SINT, false, true, 8U, 70U, TEST_SELECT_FOUR },
	{ "R32_UINT", VK_FORMAT_R32_UINT, false, true, 4U, 20U, TEST_SELECT_ONE },
	{ "R32_SINT", VK_FORMAT_R32_SINT, false, true, 4U, 21U, TEST_SELECT_ONE },
	{ "R32G32_UINT", VK_FORMAT_R32G32_UINT, false, true, 8U, 62U, TEST_SELECT_TWO },
	{ "R32G32_SINT", VK_FORMAT_R32G32_SINT, false, true, 8U, 63U, TEST_SELECT_TWO },
	{ "R32G32B32A32_UINT", VK_FORMAT_R32G32B32A32_UINT, false, true, 16U, 75U, TEST_SELECT_FOUR },
	{ "R32G32B32A32_SINT", VK_FORMAT_R32G32B32A32_SINT, false, true, 16U, 76U, TEST_SELECT_FOUR }
};

/* The checks that failed. */
static unsigned test_failures;

static void test_check(const struct test_format *format, const char *what, uint64_t actual, uint64_t expected);
static void test_features(const struct test_format *format);
static void test_image(const struct test_format *format);
static void test_descriptor(const struct test_format *format);

/* The executor's log and allocations, which the test does not look at. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

/* Runs every check on every format. */
int
main(void)
{
	size_t index;

	/* The features, the image and the descriptor of each format. */
	for (index = 0U; index < sizeof(test_formats) / sizeof(test_formats[0]); index++) {
		test_features(&test_formats[index]);
		test_image(&test_formats[index]);
		test_descriptor(&test_formats[index]);
	}

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every format is as it should be. */
	printf("%u formats ok\n", (unsigned)index);
	return 0;
}

/* Counts and prints a value that is not the expected one. */
static void
test_check(
	const struct test_format *format,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	/* The value is the expected one. */
	if (actual == expected)
		return;

	/* Otherwise the check failed. */
	printf("FAIL %s: %s is 0x%llx, expected 0x%llx\n", format->name, what, (unsigned long long)actual, (unsigned long long)expected);
	test_failures++;
}

/* Checks the features of a format: sampled and copied, filtered or not, a colour attachment or not, in both tilings. */
static void
test_features(
	const struct test_format *format)
{
	VkFormatProperties properties;
	VkFormatFeatureFlags features;

	/* What the executor answers. */
	device_format_features(format->format, false, &properties);
	features = properties.optimalTilingFeatures;

	/* The sampling, the filter, the storage image, the copies and the colour attachment. */
	test_check(format, "SAMPLED_IMAGE", (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0U, true);
	test_check(format, "FILTER_LINEAR", (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0U, format->filtered);
	test_check(format, "STORAGE_IMAGE", (features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0U, true);
	test_check(format, "TRANSFER_DST", (features & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) != 0U, true);
	test_check(format, "COLOR_ATTACHMENT", (features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0U, format->drawn);
	test_check(format, "BLEND", (features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0U, format->drawn && format->filtered);
	test_check(format, "linear tiling", properties.linearTilingFeatures, features);
}

/* Checks that an image of a format is said to be possible, and is made, with a texture's usages. */
static void
test_image(
	const struct test_format *format)
{
	VkImageFormatProperties limits;
	uint32_t texel_bytes;
	uint32_t pitch;
	uint32_t result;
	bool made;

	/* What an application is told of such an image. */
	result = device_image_limits(format->format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, TEST_STORED_USAGES, 0U, false, &limits);
	test_check(format, "image limits", result, (uint32_t)VK_SUCCESS);

	/* A texture, and one a shader stores into too. */
	texel_bytes = 0U;
	pitch = 0U;
	made = test_format_image(format->format, TEST_TEXTURE_USAGES, &texel_bytes, &pitch);
	test_check(format, "a texture", made, true);
	made = test_format_image(format->format, TEST_STORED_USAGES, &texel_bytes, &pitch);
	test_check(format, "a stored texture", made, true);

	/* 64 texels a row, the rows 256 bytes apart. */
	test_check(format, "texel bytes", texel_bytes, format->bytes);
	test_check(format, "pitch", pitch, (64U * format->bytes + 255U) & ~255U);
}

/* Checks the format's number and the channels a shader reads in the image descriptor. */
static void
test_descriptor(
	const struct test_format *format)
{
	uint32_t words[AMDRDNA_IMAGE_WORDS];
	int error;

	/* The descriptor of an image of 64x32. */
	kern_memset(words, 0, sizeof(words));
	error = amdrdna_vk_image_descriptor(0x100000U, 64U, 32U, format->format, NULL, words);
	test_check(format, "descriptor error", (uint32_t)error, 0U);
	test_check(format, "format number", (words[1] >> TEST_CODE_SHIFT) & TEST_CODE_MASK, format->code);
	test_check(format, "channel selects", words[3] & TEST_SELECT_MASK, format->select);
}
