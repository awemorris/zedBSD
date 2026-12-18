/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compute workgroup limits the GHCI Vulkan driver
 * reports (src/drivers/gpu/ghci/vk/vk-caps.c): the capability block is
 * built word by word, decoded by ghci_caps_boot() and ghci_caps_block(),
 * and the limits and the shortfall list are compared with values worked
 * out by hand from the rule: a workgroup runs on one shader unit, so its
 * invocations are the lanes (32) of that unit's warps, RESIDENT_WARPS
 * divided by the unit count, at most 128 (the frontend's limit), and its
 * depth at most 64.  A device that does not say how many units or warps
 * it has gets 128.
 *
 * cc -std=c11 -Wall -Wextra -Werror -Isrc -Iinclude tests/ghci-vk-caps-host-test.c \
 *    src/drivers/gpu/ghci/caps.c src/drivers/gpu/ghci/vk/vk-caps.c -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/gpu/ghci/vk/vk.h"

/* The shortfall the driver adds for a workgroup below 128 invocations. */
#define GROUP_SHORTFALL "maxComputeWorkGroupInvocations below 128: a workgroup runs on one shader unit's warps"

/* The window's words: the magic, the version, BOOT_CAPS and room to spare. */
#define WINDOW_WORDS 64U

/* How many checks failed and ran. */
static int failures;
static int checks;

/* The two routines of the executor's reply code that vk-caps.c calls for its float limits. */
uint32_t
ghci_vk_float_ratio(
	uint64_t numerator,
	uint64_t denominator)
{
	(void)numerator;
	(void)denominator;
	return 0U;
}

void
ghci_vk_set_float(
	float *destination,
	uint32_t bits)
{
	memcpy(destination, &bits, sizeof(bits));
}

static void expect(const char *name, uint64_t got, uint64_t want);
static int decode(uint32_t num_su, uint32_t resident, struct ghci_caps *caps);
static void check_case(const char *name, uint32_t num_su, uint32_t resident, uint32_t want_invocations, uint32_t want_depth);

/* Reports one comparison. */
static void
expect(
	const char *name,
	uint64_t got,
	uint64_t want)
{
	checks++;
	if (got == want)
		return;
	failures++;
	printf("FAIL %s: got %llu, want %llu\n", name, (unsigned long long)got, (unsigned long long)want);
}

/*
 * Decodes a device of num_su shader units and resident warps in all, with
 * EXT_CAP_FEATURE's widths those of BOOT_CAPS (32-bit VA, 40-bit PA).
 */
static int
decode(
	uint32_t num_su,
	uint32_t resident,
	struct ghci_caps *caps)
{
	uint32_t window[WINDOW_WORDS] = { 0 };
	uint32_t words[GHCI_CAPS_HEADER_DWORDS] = { 0 };
	int error;

	/* The window of a GHCI 1.0 GPU whose addresses are 32 and 40 bits. */
	window[GHCI_REG_MAGIC / 4U] = GHCI_MAGIC_VALUE;
	window[GHCI_REG_VERSION / 4U] = GHCI_VERSION_MAJOR << GHCI_VERSION_MAJOR_SHIFT;
	window[GHCI_REG_BOOT_CAPS / 4U] = (GHCI_VA_ENC_32 << GHCI_BOOT_VA_BITS_SHIFT) | (GHCI_PA_ENC_40 << GHCI_BOOT_PA_BITS_SHIFT);

	/* A block of the header words alone: no format table, 1 KiB of shared memory, the unit count and the warps. */
	words[GHCI_CAPS_WORD_ID] = GHCI_CAPS_ID_VALUE;
	words[GHCI_CAPS_WORD_INFO] = 1U | (GHCI_CAPS_HEADER_DWORDS << GHCI_CAPS_DWORDS_SHIFT);
	words[GHCI_CAPS_WORD_DEVICE_CAPS] = num_su << GHCI_CAP_NUM_SU_SHIFT;
	words[GHCI_CAPS_WORD_FEATURE] = GHCI_VA_ENC_32 | (GHCI_PA_ENC_40 << GHCI_FEATURE_PA_BITS_SHIFT) | (1U << GHCI_FEATURE_LDS_KB_SHIFT);
	words[GHCI_CAPS_WORD_RESIDENT_WARPS] = resident | (32U << 16);
	words[GHCI_CAPS_WORD_FMT_FIRST] = GHCI_CAPS_HEADER_DWORDS;
	words[GHCI_CAPS_WORD_FMT_COUNT] = 0U;

	/* Both decoders must accept the device. */
	error = ghci_caps_boot(window, caps);
	if (error != 0)
		return error;
	return ghci_caps_block(words, GHCI_CAPS_HEADER_DWORDS, caps);
}

/*
 * Checks one device: the limits for invocations and size[0], size[1]
 * (both the invocations) and size[2] (the depth), and the shortfall
 * present exactly when the invocations are below 128.
 */
static void
check_case(
	const char *name,
	uint32_t num_su,
	uint32_t resident,
	uint32_t want_invocations,
	uint32_t want_depth)
{
	struct ghci_caps caps;
	struct ghci_vk_formats formats;
	VkPhysicalDeviceLimits limits;
	const char *names[16];
	unsigned count;
	unsigned index;
	unsigned found;
	int error;
	char label[96];

	/* The decode succeeds. */
	memset(&formats, 0, sizeof(formats));
	memset(&limits, 0, sizeof(limits));
	error = decode(num_su, resident, &caps);
	snprintf(label, sizeof(label), "%s decode", name);
	expect(label, (uint64_t)error, 0U);
	if (error != 0)
		return;

	/* The limits. */
	ghci_vk_caps_limits(&caps, &limits);
	snprintf(label, sizeof(label), "%s invocations", name);
	expect(label, limits.maxComputeWorkGroupInvocations, want_invocations);
	snprintf(label, sizeof(label), "%s size[0]", name);
	expect(label, limits.maxComputeWorkGroupSize[0], want_invocations);
	snprintf(label, sizeof(label), "%s size[1]", name);
	expect(label, limits.maxComputeWorkGroupSize[1], want_invocations);
	snprintf(label, sizeof(label), "%s size[2]", name);
	expect(label, limits.maxComputeWorkGroupSize[2], want_depth);

	/* The shortfall list names the workgroup exactly when it is below 128. */
	count = ghci_vk_caps_shortfalls(&caps, &formats, names, 16U);
	found = 0U;
	for (index = 0U; index < count; index++) {
		if (strcmp(names[index], GROUP_SHORTFALL) == 0)
			found++;
	}
	snprintf(label, sizeof(label), "%s shortfall", name);
	expect(label, found, want_invocations < 128U ? 1U : 0U);
}

/* Runs every case and reports the count. */
int
main(void)
{
	/* The XCKU5P: one unit of two warps is 64 invocations. */
	check_case("1 unit 2 warps", 1U, 2U, 64U, 64U);

	/* A unit of four warps fills the frontend's 128, and the depth stays 64. */
	check_case("1 unit 4 warps", 1U, 4U, 128U, 64U);

	/* Eight warps a unit are capped at the frontend's 128. */
	check_case("4 units 32 warps", 4U, 32U, 128U, 64U);

	/* Two units of two warps each. */
	check_case("2 units 4 warps", 2U, 4U, 64U, 64U);

	/* A single warp is 32 invocations and the depth follows it. */
	check_case("1 unit 1 warp", 1U, 1U, 32U, 32U);

	/* Seven warps over three units is two each, rounded down. */
	check_case("3 units 7 warps", 3U, 7U, 64U, 64U);

	/* A device that does not say how many units or warps it has gets 128. */
	check_case("no units", 0U, 4U, 128U, 64U);
	check_case("no warps", 1U, 0U, 128U, 64U);

	/* A record that was only booted (the block unread) reads as not saying. */
	{
		struct ghci_caps caps;
		VkPhysicalDeviceLimits limits;
		uint32_t window[WINDOW_WORDS] = { 0 };

		memset(&limits, 0, sizeof(limits));
		window[GHCI_REG_MAGIC / 4U] = GHCI_MAGIC_VALUE;
		window[GHCI_REG_VERSION / 4U] = GHCI_VERSION_MAJOR << GHCI_VERSION_MAJOR_SHIFT;
		window[GHCI_REG_BOOT_CAPS / 4U] = GHCI_VA_ENC_32 << GHCI_BOOT_VA_BITS_SHIFT;
		expect("booted only", (uint64_t)ghci_caps_boot(window, &caps), 0U);
		ghci_vk_caps_limits(&caps, &limits);
		expect("booted only invocations", limits.maxComputeWorkGroupInvocations, 128U);
	}

	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
