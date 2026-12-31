/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the amdrdna Vulkan executor's sampler: the descriptor's
 * four words for each maximum anisotropy, linear and nearest, the range and
 * the bias of the levels of detail, and the feature and the limit the device
 * reports.
 *
 * The expected words are the fields of SQ_IMG_SAMP_WORD0..3 in Mesa
 * 25.0.7 src/amd/registers/gfx10-rsrc.json, set as its
 * ac_build_sampler_descriptor and radv_sampler.c set them, not the
 * executor's code.
 *
 * Build and run:
 *   sh tests/amdrdna-sampler-host-test.sh [WORKDIR]
 */

#include <stdio.h>

#include "drivers/gpu/amdrdna/vk/vk-device.c"
#include <kern/klog.h>

/* A sampler that wraps, of level 0 to 15 (maxLod 15.0's bits) in points: MAX_LOD 23:12, MIP_FILTER 27:26 (point 1), TRUNC_COORD 27. */
#define TEST_LOD_15		0x41700000U
#define TEST_MAX_LOD		0x00f00000U
#define TEST_MIP_POINT		(1U << 26)
#define TEST_TRUNCATE		(1U << 27)

/* One maximum anisotropy: its float's bits, whether anisotropy is enabled and the ratio's power of two the words hold. */
struct test_case {
	const char *name;
	uint32_t enable;
	uint32_t bits;
	uint32_t ratio;
};

static const struct test_case test_cases[] = {
	{ "off, 16", 0U, 0x41800000U, 0U },
	{ "1", 1U, 0x3f800000U, 0U },
	{ "1.5", 1U, 0x3fc00000U, 0U },
	{ "2", 1U, 0x40000000U, 1U },
	{ "3.999", 1U, 0x407fffffU, 1U },
	{ "4", 1U, 0x40800000U, 2U },
	{ "8", 1U, 0x41000000U, 3U },
	{ "12", 1U, 0x41400000U, 3U },
	{ "16", 1U, 0x41800000U, 4U },
	{ "64", 1U, 0x42800000U, 4U },
	{ "negative", 1U, 0xc1800000U, 0U },
	{ "NaN", 1U, 0x7fc00000U, 0U }
};

/*
 * A sampler's minLod, maxLod and mipLodBias (floats' bits) and the fields
 * they make: MIN_LOD 11:0 and MAX_LOD 23:12 of word 1 in 4.8 held to 0..15,
 * LOD_BIAS 13:0 of word 2 in signed 5.8 held to -32..31.
 */
struct test_lod {
	const char *name;
	uint32_t min_bits;
	uint32_t max_bits;
	uint32_t bias_bits;
	uint32_t min_field;
	uint32_t max_field;
	uint32_t bias_field;
};

static const struct test_lod test_lods[] = {
	{ "all zero", 0U, 0U, 0U, 0U, 0U, 0U },
	{ "maxLod 0.25", 0U, 0x3e800000U, 0U, 0U, 0x40U, 0U },
	{ "maxLod 1000", 0U, 0x447a0000U, 0U, 0U, 0xf00U, 0U },
	{ "minLod 1.5", 0x3fc00000U, 0x447a0000U, 0U, 0x180U, 0xf00U, 0U },
	{ "minLod -2", 0xc0000000U, 0x447a0000U, 0U, 0U, 0xf00U, 0U },
	{ "bias -1.5", 0U, 0U, 0xbfc00000U, 0U, 0U, 0x3e80U },
	{ "bias 40", 0U, 0U, 0x42200000U, 0U, 0U, 0x1f00U },
	{ "bias -40", 0U, 0U, 0xc2200000U, 0U, 0U, 0x2000U }
};

/* The checks that failed. */
static unsigned test_failures;

static void test_check(const char *name, const char *what, uint64_t actual, uint64_t expected);
static void test_sampler(const struct test_case *one, uint32_t filter);
static void test_levels(const struct test_lod *one);
static void test_reported(void);

/* The executor's log and command scratch, which the test stands in for. */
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

void *
amdrdna_vk_arena_take(
	struct amdrdna_vk_session *session,
	size_t bytes)
{
	static uint64_t scratch[512];

	(void)session;

	/* The one record the test asks for. */
	if (bytes > sizeof(scratch))
		return NULL;
	kern_memset(scratch, 0, sizeof(scratch));
	return scratch;
}

/* Runs every anisotropy, linear and nearest, then what the device reports. */
int
main(void)
{
	size_t index;

	/* The words of each sampler. */
	for (index = 0U; index < sizeof(test_cases) / sizeof(test_cases[0]); index++) {
		test_sampler(&test_cases[index], VK_FILTER_LINEAR);
		test_sampler(&test_cases[index], VK_FILTER_NEAREST);
	}
	for (index = 0U; index < sizeof(test_lods) / sizeof(test_lods[0]); index++)
		test_levels(&test_lods[index]);
	test_reported();

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("%u failures\n", test_failures);
		return 1;
	}

	/* Succeeded: every sampler is as it should be. */
	printf("amdrdna sampler ok\n");
	return 0;
}

/* Counts and prints a value that is not the expected one. */
static void
test_check(
	const char *name,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	/* The value is the expected one. */
	if (actual == expected)
		return;

	/* Otherwise the check failed. */
	printf("FAIL %s: %s is 0x%llx, expected 0x%llx\n", name, what, (unsigned long long)actual, (unsigned long long)expected);
	test_failures++;
}

/* Checks the four words of a sampler of one filter both ways and one anisotropy. */
static void
test_sampler(
	const struct test_case *one,
	uint32_t filter)
{
	struct amdrdna_vk_sampler sampler;
	uint32_t words[AMDRDNA_SAMPLER_WORDS];
	uint32_t expected[AMDRDNA_SAMPLER_WORDS];
	uint32_t code;

	/* The sampler: wrapping, mip points. */
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag_filter = filter;
	sampler.min_filter = filter;
	sampler.max_lod = TEST_LOD_15;
	sampler.anisotropy_enable = one->enable;
	sampler.max_anisotropy = one->bits;
	amdrdna_vk_sampler_descriptor(&sampler, words);

	/* MAX_ANISO_RATIO 11:9, ANISO_THRESHOLD 18:16, ANISO_BIAS 26:21; PERF_MIP 27:24; the XY filters 21:20 and 23:22. */
	code = 0U;
	if (filter == VK_FILTER_LINEAR)
		code = 1U;
	expected[0] = (one->ratio << 9) | ((one->ratio >> 1) << 16) | (one->ratio << 21);
	if (filter == VK_FILTER_NEAREST)
		expected[0] |= TEST_TRUNCATE;
	expected[1] = TEST_MAX_LOD;
	if (one->ratio != 0U) {
		expected[1] |= (one->ratio + 6U) << 24;
		code += 2U;
	}
	expected[2] = (code << 20) | (code << 22) | TEST_MIP_POINT;
	expected[3] = 0U;

	test_check(one->name, "word 0", words[0], expected[0]);
	test_check(one->name, "word 1", words[1], expected[1]);
	test_check(one->name, "word 2", words[2], expected[2]);
	test_check(one->name, "word 3", words[3], expected[3]);
}

/* Checks the levels of detail and the bias of a nearest sampler without anisotropy. */
static void
test_levels(
	const struct test_lod *one)
{
	struct amdrdna_vk_sampler sampler;
	uint32_t words[AMDRDNA_SAMPLER_WORDS];

	/* The sampler: wrapping, nearest, mip points. */
	kern_memset(&sampler, 0, sizeof(sampler));
	sampler.mag_filter = VK_FILTER_NEAREST;
	sampler.min_filter = VK_FILTER_NEAREST;
	sampler.min_lod = one->min_bits;
	sampler.max_lod = one->max_bits;
	sampler.lod_bias = one->bias_bits;
	amdrdna_vk_sampler_descriptor(&sampler, words);

	test_check(one->name, "word 1", words[1], one->min_field | (one->max_field << 12));
	test_check(one->name, "word 2", words[2], TEST_MIP_POINT | one->bias_field);
}

/* Checks that the device says it filters anisotropically, up to 16. */
static void
test_reported(void)
{
	VkPhysicalDeviceFeatures *features;
	VkPhysicalDeviceLimits limits;
	uint32_t bits;

	/* The feature. */
	features = device_feature_record(NULL);
	test_check("feature", "samplerAnisotropy", features->samplerAnisotropy, VK_TRUE);

	/* The limit, as its float's bits. */
	kern_memset(&limits, 0, sizeof(limits));
	device_limits(&limits);
	kern_memcpy(&bits, &limits.maxSamplerAnisotropy, sizeof(bits));
	test_check("limit", "maxSamplerAnisotropy", bits, 0x41800000U);
}
