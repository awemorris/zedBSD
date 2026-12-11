/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's platform tables and register windows: the
 * attach table names only the families' products and none of the i915
 * driver's, the IP version registers decode, the known versions resolve
 * (and only the Lunar Lake ones are driven), the steering tables classify
 * offsets, and a media GT moves exactly its GT-relative offsets.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=c99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-platform-test.c \
 *       src/drivers/gpu/xe/platform.c -o build/tmp/host-xe-platform-test
 *   build/tmp/host-xe-platform-test
 */

#include "platform.h"
#include "mmio.h"
#include "regs.h"

#include <stdio.h>
#include <stdlib.h>

/* Makes a list of the i915 driver's products from its id macros. */
#define I915_PRODUCT(product)	(product)
#include "../../i915/intel/pci-ids.h"

/* The most products the test copies out of the xe table. */
#define TEST_PRODUCTS_MAX	64U

/*
 * The i915 driver's products, all of its lists.  The test keeps the list
 * the i915 driver registers: Ice Lake to Raptor Lake and the Gen9 parts.
 */
static const unsigned i915_products[] = {
	I915_PCI_ICL_IDS(I915_PRODUCT),
	I915_PCI_TGL_IDS(I915_PRODUCT),
	I915_PCI_RKL_IDS(I915_PRODUCT),
	I915_PCI_ADLS_IDS(I915_PRODUCT),
	I915_PCI_RPLS_IDS(I915_PRODUCT),
	I915_PCI_ADLP_IDS(I915_PRODUCT),
	I915_PCI_ADLN_IDS(I915_PRODUCT),
	I915_PCI_RPLU_IDS(I915_PRODUCT),
	I915_PCI_RPLP_IDS(I915_PRODUCT),
	I915_PCI_SKL_IDS(I915_PRODUCT),
	I915_PCI_KBL_IDS(I915_PRODUCT),
	I915_PCI_CFL_IDS(I915_PRODUCT),
	I915_PCI_CML_IDS(I915_PRODUCT)
};

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);

/* Runs every check and reports PASS or FAIL. */
int
main(void)
{
	uint16_t products[TEST_PRODUCTS_MAX];
	struct xe_ip_version version;
	struct xe_mmio mmio;
	const struct xe_graphics_ip *graphics;
	const struct xe_media_ip *media;
	const struct xe_family_info *family;
	size_t count;
	size_t index;
	size_t other;

	/* The attach table: thirteen products, each in a family, none twice, none the i915's. */
	count = drv_xe_platform_products(products, TEST_PRODUCTS_MAX);
	check(count == 13U, "the attach table holds 13 products");
	for (index = 0U; index < count; index++) {
		check(drv_xe_platform_family(products[index]) != XE_FAMILY_NONE, "every product has a family");
		for (other = index + 1U; other < count; other++)
			check(products[index] != products[other], "no product is listed twice");
		for (other = 0U; other < sizeof(i915_products) / sizeof(i915_products[0]); other++)
			check(products[index] != i915_products[other], "no product is also the i915 driver's");
	}

	/* The families: Lunar Lake and Meteor Lake products, nothing else. */
	check(drv_xe_platform_family(0x64a0U) == XE_FAMILY_LUNAR_LAKE, "0x64a0 is Lunar Lake");
	check(drv_xe_platform_family(0x7d55U) == XE_FAMILY_METEOR_LAKE, "0x7d55 is Meteor Lake");
	check(drv_xe_platform_family(0xb640U) == XE_FAMILY_METEOR_LAKE, "0xb640 (Arrow Lake-S) uses the Meteor Lake family");
	check(drv_xe_platform_family(0x46a6U) == XE_FAMILY_NONE, "an Alder Lake-P product is not xe's");
	check(drv_xe_platform_family(0xe202U) == XE_FAMILY_NONE, "a Battlemage product is not xe's");

	/* The families' firmware. */
	family = drv_xe_platform_family_info(XE_FAMILY_LUNAR_LAKE);
	check(family != NULL && family->wopcm_bytes == 8U * 1024U * 1024U, "Lunar Lake has 8 MiB of WOPCM");
	family = drv_xe_platform_family_info(XE_FAMILY_METEOR_LAKE);
	check(family != NULL && family->wopcm_bytes == 4U * 1024U * 1024U, "Meteor Lake has 4 MiB of WOPCM");
	check(drv_xe_platform_family_info(XE_FAMILY_NONE) == NULL, "no family has no description");

	/* The version register: 20.04 revision 4, 12.70, and zero for an absent IP. */
	drv_xe_platform_decode_version((20U << 22) | (4U << 14) | 4U, &version);
	check(version.present == 1U && version.version_x100 == 2004U && version.revision == 4U, "20.04 rev 4 decodes");
	drv_xe_platform_decode_version((12U << 22) | (70U << 14), &version);
	check(version.version_x100 == 1270U && version.revision == 0U, "12.70 decodes");
	drv_xe_platform_decode_version(0U, &version);
	check(version.present == 0U && version.version_x100 == 0U, "zero is an absent IP");

	/* The descriptions: Lunar Lake's are driven, Meteor Lake's known and not driven, others unknown. */
	graphics = drv_xe_platform_graphics_ip(2004U);
	check(graphics != NULL && graphics->driven == 1U && graphics->page_table_levels == 5U, "Xe2_LPG is driven with 5 page table levels");
	check(graphics != NULL && (graphics->engine_mask & XE_ENGINE_BIT(XE_ENGINE_COPY8)) != 0U, "Xe2_LPG may have the second copy engine");
	graphics = drv_xe_platform_graphics_ip(1270U);
	check(graphics != NULL && graphics->driven == 0U, "Xe_LPG is known and not driven");
	check(drv_xe_platform_graphics_ip(3000U) == NULL, "Xe3_LPG is unknown");
	check(drv_xe_platform_graphics_ip(2001U) == NULL, "Xe2_HPG (discrete) is unknown");
	media = drv_xe_platform_media_ip(2000U);
	check(media != NULL && media->driven == 1U, "Xe2_LPM is driven");
	check(media != NULL && (media->engine_mask & XE_ENGINE_BIT(XE_ENGINE_SECURITY0)) != 0U, "Xe2_LPM may have the security engine");
	media = drv_xe_platform_media_ip(1300U);
	check(media != NULL && media->driven == 0U, "Xe_LPM+ is known and not driven");
	check(drv_xe_platform_display_ip(2000U) != NULL, "display 20 is known");
	check(drv_xe_platform_display_ip(1401U) == NULL, "display 14.1 (discrete) is unknown");

	/* The steering tables classify the offsets at their ends and outside. */
	graphics = drv_xe_platform_graphics_ip(2004U);
	check(drv_xe_platform_steering_kind(graphics->steering, 0x004000U) == XE_STEERING_INSTANCE0, "0x4000 reads from instance 0");
	check(drv_xe_platform_steering_kind(graphics->steering, 0x0135ffU) == XE_STEERING_INSTANCE0, "0x135ff reads from instance 0");
	check(drv_xe_platform_steering_kind(graphics->steering, 0x005200U) == XE_STEERING_DSS, "0x5200 reads from a DSS");
	check(drv_xe_platform_steering_kind(graphics->steering, 0x001000U) == XE_STEERING_NODE, "0x1000 reads from a node");
	check(drv_xe_platform_steering_kind(graphics->steering, 0x00d8cU) == XE_STEERING_KIND_COUNT, "the version register is not replicated");
	check(drv_xe_platform_steering_kind(graphics->steering, 0x013600U) == XE_STEERING_KIND_COUNT, "0x13600 is not replicated");
	media = drv_xe_platform_media_ip(2000U);
	check(drv_xe_platform_steering_kind(media->steering, 0x384000U) == XE_STEERING_INSTANCE0, "media 0x384000 reads from instance 0");
	check(drv_xe_platform_steering_kind(media->steering, 0x389480U) == XE_STEERING_MEDIA_SLICE, "media 0x389480 reads from a media slice");
	check(drv_xe_platform_steering_kind(media->steering, 0x004000U) == XE_STEERING_KIND_COUNT, "the media GT does not steer graphics offsets");

	/* The media window: GT-relative offsets move, absolute ones stay; the primary GT moves nothing. */
	mmio.base = NULL;
	mmio.size = XE_REGISTER_BLOCK_BYTES;
	mmio.window_base = XE_MEDIA_WINDOW_BASE;
	mmio.window_length = XE_MEDIA_WINDOW_LENGTH;
	check(drv_xe_mmio_offset(&mmio, XE_REG_IP_VERSION) == 0x380d8cU, "the media version register moves into the window");
	check(drv_xe_mmio_offset(&mmio, XE_REG_WAKE_GT) == 0x38a188U, "the media GT wake request moves into the window");
	check(drv_xe_mmio_offset(&mmio, 0x3ffffU) == 0x3bffffU, "the last relative offset moves");
	check(drv_xe_mmio_offset(&mmio, 0x40000U) == 0x40000U, "the first absolute offset stays");
	check(drv_xe_mmio_offset(&mmio, 0x190304U) == 0x190304U, "the media GuC doorbell stays");
	check(drv_xe_mmio_offset(&mmio, XE_REG_TILE_INTERRUPT) == XE_REG_TILE_INTERRUPT, "the tile master stays");
	mmio.window_base = 0U;
	mmio.window_length = 0U;
	check(drv_xe_mmio_offset(&mmio, XE_REG_IP_VERSION) == XE_REG_IP_VERSION, "the primary GT moves nothing");

	/* Reports the result. */
	if (failures != 0U) {
		printf("host-xe-platform-test: FAIL (%u)\n", failures);
		return EXIT_FAILURE;
	}

	printf("host-xe-platform-test: PASS\n");
	return EXIT_SUCCESS;
}

/* Counts and names a failed check. */
static void
check(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	printf("FAIL: %s\n", what);
	failures++;
}
