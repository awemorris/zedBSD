/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the formats the i915 and xe Vulkan executors say a sampler
 * filters: every float format of 16 and 32 bits, and no integer format.
 * It is built once for each driver (TEST_XE for xe).
 *
 * The expected values are the filtering column of Mesa 25.0.7's
 * src/intel/isl/isl_format.c (format_info), not the executors' code.
 *
 * Build and run:
 *   sh tests/intel-format-host-test.sh [WORKDIR]
 */

#include <stdio.h>

#ifdef TEST_XE
#include "drivers/gpu/xe/vk/vk-instance.c"
#define test_format_features	xe_instance_format_features
#else
#include "drivers/gpu/i915/vk/vk-instance.c"
#define test_format_features	i915_instance_format_features
#endif

/* One format: its name and whether a sampler filters it. */
struct test_format {
	const char *name;
	uint32_t format;
	bool filtered;
};

static const struct test_format test_formats[] = {
	{ "R16_SFLOAT", VK_FORMAT_R16_SFLOAT, true },
	{ "R16G16_SFLOAT", VK_FORMAT_R16G16_SFLOAT, true },
	{ "R16G16B16A16_SFLOAT", VK_FORMAT_R16G16B16A16_SFLOAT, true },
	{ "R32_SFLOAT", VK_FORMAT_R32_SFLOAT, true },
	{ "R32G32_SFLOAT", VK_FORMAT_R32G32_SFLOAT, true },
	{ "R32G32B32A32_SFLOAT", VK_FORMAT_R32G32B32A32_SFLOAT, true },
	{ "R32_UINT", VK_FORMAT_R32_UINT, false },
	{ "R32G32_UINT", VK_FORMAT_R32G32_UINT, false },
	{ "R32G32B32A32_UINT", VK_FORMAT_R32G32B32A32_UINT, false },
	{ "R32G32B32A32_SINT", VK_FORMAT_R32G32B32A32_SINT, false }
};

/* Runs the checks on every format. */
int
main(void)
{
	VkFormatProperties properties;
	VkFormatFeatureFlags features;
	unsigned failures;
	size_t index;
	bool filtered;

	/* Each format is sampled, and filtered or not. */
	failures = 0U;
	for (index = 0U; index < sizeof(test_formats) / sizeof(test_formats[0]); index++) {
		test_format_features(test_formats[index].format, 0, &properties);
		features = properties.optimalTilingFeatures;
		filtered = (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0U;
		if ((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0U ||
		    filtered != test_formats[index].filtered) {
			printf("FAIL %s: features 0x%x\n", test_formats[index].name, (unsigned)features);
			failures++;
		}
	}

	/* A failure is the exit status. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every format is as it should be. */
	printf("%u formats ok\n", (unsigned)index);
	return 0;
}
