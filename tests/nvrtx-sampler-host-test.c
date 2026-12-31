/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the nvrtx Vulkan executor's sampler: the eight words for each
 * maximum anisotropy, linear and nearest, and for each bias of the level of
 * detail.
 *
 * The expected words are the fields of NVB097_TEXSAMP (clb097tex.h) set as
 * Mesa 25.0.7 src/nouveau/vulkan/nvk_sampler.c sets them, not the
 * executor's code.
 *
 * Build and run:
 *   sh tests/nvrtx-sampler-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <libc/vulkan/vulkan_core.h>

#include "drivers/gpu/nvrtx/vk/nvrtx-exec.h"

/* A sampler that wraps: MAG and MIN filters 1:0 and 5:4 (point 1, linear 2, anisotropic 3), MIP_FILTER 7:6 (none 1, point 2). */
#define TEST_WORD0		((1U << 13) | (1U << 14) | (1U << 17))
#define TEST_WORD1_BASE		((2U << 6) | (2U << 8))

/* One maximum anisotropy: its float's bits, whether it is enabled, and the fields it gives. */
struct test_case {
	const char *name;
	uint32_t enable;
	uint32_t bits;
	uint32_t ratio;
	uint32_t trilin;
};

static const struct test_case test_cases[] = {
	{ "off, 16", 0U, 0x41800000U, 0U, 0U },
	{ "1", 1U, 0x3f800000U, 0U, 0U },
	{ "1.5", 1U, 0x3fc00000U, 0U, 0U },
	{ "2", 1U, 0x40000000U, 1U, 4U },
	{ "4", 1U, 0x40800000U, 2U, 6U },
	{ "8", 1U, 0x41000000U, 4U, 6U },
	{ "12", 1U, 0x41400000U, 6U, 0U },
	{ "16", 1U, 0x41800000U, 7U, 0U },
	{ "64", 1U, 0x42800000U, 7U, 0U },
	{ "negative", 1U, 0xc1800000U, 0U, 0U },
	{ "NaN", 1U, 0x7fc00000U, 0U, 0U }
};

/* One mipLodBias: its float's bits and word 1's MIP_LOD_BIAS (24:12, signed 4.8) it gives. */
struct test_bias {
	const char *name;
	uint32_t bits;
	uint32_t field;
};

static const struct test_bias test_biases[] = {
	{ "zero", 0U, 0U },
	{ "-1.5", 0xbfc00000U, 0x1e80U },
	{ "1.5", 0x3fc00000U, 0x0180U },
	{ "40", 0x42200000U, 0x0fffU },
	{ "-40", 0xc2200000U, 0x1000U }
};

/* The checks that failed. */
static unsigned test_failures;

static void test_sampler(const struct test_case *one, uint32_t filter);
static void test_lod_bias(const struct test_bias *one);

/* Runs every anisotropy, linear and nearest, then every bias. */
int
main(void)
{
	size_t index;

	/* The words of each sampler. */
	for (index = 0U; index < sizeof(test_cases) / sizeof(test_cases[0]); index++) {
		test_sampler(&test_cases[index], VK_FILTER_LINEAR);
		test_sampler(&test_cases[index], VK_FILTER_NEAREST);
	}

	/* The word of each bias. */
	for (index = 0U; index < sizeof(test_biases) / sizeof(test_biases[0]); index++)
		test_lod_bias(&test_biases[index]);

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every sampler is as it should be. */
	printf("nvrtx sampler ok\n");
	return 0;
}

/* Checks the eight words of a sampler of one filter both ways and one anisotropy. */
static void
test_sampler(
	const struct test_case *one,
	uint32_t filter)
{
	struct nvrtx_exec_sampler sampler;
	uint32_t words[8];
	uint32_t expected[8];
	uint32_t mag;
	uint32_t min;
	uint32_t index;

	/* The sampler: wrapping, mip points, level 0 alone. */
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag_filter = filter;
	sampler.min_filter = filter;
	sampler.anisotropy_enable = one->enable;
	sampler.max_anisotropy = one->bits;
	nvrtx_exec_sampler_words(words, &sampler);

	/* The magnifying filter is never anisotropic; a linear minifying one is when enabled. */
	mag = 1U;
	min = 1U;
	if (filter == VK_FILTER_LINEAR) {
		mag = 2U;
		min = 2U;
		if (one->enable != 0U)
			min = 3U;
	}

	/* MAX_ANISOTROPY is word 0's 22:20, TRILIN_OPT word 1's 30:26. */
	kern_memset(expected, 0, sizeof(expected));
	expected[0] = TEST_WORD0 | (one->ratio << 20);
	expected[1] = TEST_WORD1_BASE | mag | (min << 4) | (one->trilin << 26);

	/* Every word. */
	for (index = 0U; index < 8U; index++) {
		if (words[index] == expected[index])
			continue;
		printf("FAIL %s filter %u: word %u is 0x%08x, expected 0x%08x\n", one->name, filter, index, words[index], expected[index]);
		test_failures++;
	}
}

/* Checks word 1 of a nearest sampler with a bias: MAG and MIN filters point, mip points, the bias at 24:12. */
static void
test_lod_bias(
	const struct test_bias *one)
{
	struct nvrtx_exec_sampler sampler;
	uint32_t words[8];
	uint32_t expected;

	/* The sampler. */
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag_filter = VK_FILTER_NEAREST;
	sampler.min_filter = VK_FILTER_NEAREST;
	sampler.lod_bias = one->bits;
	nvrtx_exec_sampler_words(words, &sampler);

	/* Word 1. */
	expected = TEST_WORD1_BASE | 1U | (1U << 4) | (one->field << 12);
	if (words[1] == expected)
		return;
	printf("FAIL bias %s: word 1 is 0x%08x, expected 0x%08x\n", one->name, words[1], expected);
	test_failures++;
}
