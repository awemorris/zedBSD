/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 tables the GPU drivers share
 * (src/drivers/gpu/video/vp9-tables.c): the number of values of each table
 * and their sum, the unused rows of the coefficients, the range of the
 * probabilities and the quantizers' order and ends.  The counts and sums are
 * those of the specification's tables.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "drivers/gpu/video/vp9-tables.h"

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

/* One table: its name, its bytes, and the count and sum of its values. */
struct table {
	const char *name;
	const uint8_t *values;
	size_t size;
	size_t count;
	uint32_t sum;
};

#define PROBABILITY_TABLE(object, member, count, sum) \
	{ #member, (const uint8_t *)object.member, sizeof(object.member), count, sum }

static void check(const char *name, int ok);
static void test_sums(void);
static void test_coefficients(void);
static void test_ranges(void);
static void test_quantizers(void);

/* Records one check. */
static void
check(
	const char *name,
	int ok)
{
	g_checks++;
	if (ok)
		return;
	g_failures++;
	printf("FAIL %s\n", name);
}

/* The count and the sum of every table. */
static void
test_sums(void)
{
	const struct table tables[] = {
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, transform8, 2U, 166U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, transform16, 4U, 288U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, transform32, 6U, 246U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, coefficient, 1728U, 131598U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, skip, 3U, 384U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, inter_mode, 21U, 1180U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, filter, 8U, 1018U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, inter, 4U, 523U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, compound, 5U, 678U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, single_reference, 10U, 1311U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, compound_reference, 5U, 746U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, y_mode, 36U, 3957U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, uv_mode, 90U, 8214U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, partition, 48U, 3674U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_joint, 3U, 192U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_sign, 2U, 256U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_class, 20U, 3757U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_class0, 2U, 424U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_bits, 20U, 3768U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_class0_fraction, 12U, 1184U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_fraction, 6U, 448U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_class0_high, 2U, 320U),
		PROBABILITY_TABLE(drv_gpu_vp9_default_probabilities, motion_high, 2U, 256U),
		PROBABILITY_TABLE(drv_gpu_vp9_key_probabilities, y_mode, 900U, 80141U),
		PROBABILITY_TABLE(drv_gpu_vp9_key_probabilities, uv_mode, 90U, 8532U),
		PROBABILITY_TABLE(drv_gpu_vp9_key_probabilities, partition, 48U, 2621U),
	};
	size_t index;
	size_t at;
	uint32_t sum;

	for (index = 0U; index < sizeof(tables) / sizeof(tables[0]); index++) {
		sum = 0U;
		for (at = 0U; at < tables[index].size; at++)
			sum += tables[index].values[at];
		check(tables[index].name, tables[index].size == tables[index].count);
		check(tables[index].name, sum == tables[index].sum);
	}
}

/* Band 0 has three contexts; everything else is a probability of 1 to 255. */
static void
test_coefficients(void)
{
	unsigned size;
	unsigned plane;
	unsigned reference;
	unsigned band;
	unsigned context;
	unsigned node;
	uint8_t value;
	int unused_zero;
	int used_set;

	unused_zero = 1;
	used_set = 1;
	for (size = 0U; size < 4U; size++) {
		for (plane = 0U; plane < 2U; plane++) {
			for (reference = 0U; reference < 2U; reference++) {
				for (band = 0U; band < 6U; band++) {
					for (context = 0U; context < 6U; context++) {
						for (node = 0U; node < 3U; node++) {
							value = drv_gpu_vp9_default_probabilities.coefficient[size][plane][reference][band][context][node];
							if (band == 0U && context >= 3U)
								unused_zero = unused_zero && value == 0U;
							else
								used_set = used_set && value != 0U;
						}
					}
				}
			}
		}
	}
	check("unused contexts of band 0 are zero", unused_zero);
	check("every other coefficient probability is set", used_set);
}

/* No other probability is zero, which a decoder could not use. */
static void
test_ranges(void)
{
	const uint8_t *values;
	size_t at;
	int ok;

	/* Everything after the coefficients, and the transform tables before them. */
	values = (const uint8_t *)&drv_gpu_vp9_default_probabilities;
	ok = 1;
	for (at = 0U; at < offsetof(struct drv_gpu_vp9_probabilities, coefficient); at++)
		ok = ok && values[at] != 0U;
	for (at = offsetof(struct drv_gpu_vp9_probabilities, skip); at < sizeof(drv_gpu_vp9_default_probabilities); at++)
		ok = ok && values[at] != 0U;
	check("default probabilities are set", ok);

	values = (const uint8_t *)&drv_gpu_vp9_key_probabilities;
	ok = 1;
	for (at = 0U; at < sizeof(drv_gpu_vp9_key_probabilities); at++)
		ok = ok && values[at] != 0U;
	check("key probabilities are set", ok);
}

/* The quantizers grow with the index and have the specification's ends. */
static void
test_quantizers(void)
{
	uint32_t dc_sum;
	uint32_t ac_sum;
	unsigned index;
	int ordered;

	ordered = 1;
	dc_sum = 0U;
	ac_sum = 0U;
	for (index = 0U; index < 256U; index++) {
		dc_sum += drv_gpu_vp9_dc_quantizer8[index];
		ac_sum += drv_gpu_vp9_ac_quantizer8[index];
		if (index == 0U)
			continue;
		ordered = ordered && drv_gpu_vp9_dc_quantizer8[index] >= drv_gpu_vp9_dc_quantizer8[index - 1U];
		ordered = ordered && drv_gpu_vp9_ac_quantizer8[index] >= drv_gpu_vp9_ac_quantizer8[index - 1U];
	}
	check("quantizers never decrease", ordered);
	check("dc sum", dc_sum == 63571U);
	check("ac sum", ac_sum == 98156U);
	check("dc ends", drv_gpu_vp9_dc_quantizer8[0] == 4U && drv_gpu_vp9_dc_quantizer8[255] == 1336U);
	check("ac ends", drv_gpu_vp9_ac_quantizer8[0] == 4U && drv_gpu_vp9_ac_quantizer8[255] == 1828U);
}

int
main(void)
{
	test_sums();
	test_coefficients();
	test_ranges();
	test_quantizers();
	printf("gpu-vp9-tables-host-test: %d checks, %d failures\n", g_checks, g_failures);
	if (g_failures != 0)
		return 1;
	puts("gpu-vp9-tables-host-test: PASS");
	return 0;
}
