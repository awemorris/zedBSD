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
 * offsets, a media GT moves exactly its GT-relative offsets, the Meteor
 * Lake and Arrow Lake descriptions hold the values the hardware's
 * references give, and the products' traits, the TLB invalidation range,
 * the L3 bank target and the gathered register settings come out as they
 * are worked out by hand from those references.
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

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Makes a list of the i915 driver's products from its id macros. */
#define I915_PRODUCT(product)	(product)
#include "../../i915/intel/pci-ids.h"

/* The most registers the test gathers for one engine. */
#define TEST_VALUES_MAX		XE_SETTINGS_PER_ENGINE

/* The graphics versions of Xe_LPG and Xe_LPG+, which share their tables but for one setting. */
#define TEST_XELPG_VERSIONS	3U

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

/* The graphics versions of Meteor Lake and Arrow Lake. */
static const unsigned test_xelpg_versions[TEST_XELPG_VERSIONS] = { 1270U, 1271U, 1274U };

static void check(int condition, const char *what);
static void test_traits(void);
static void test_display_traits(void);
static void test_xelpg_steering(void);
static void test_xelpmp_steering(void);
static void test_xelpg_flags(void);
static void test_xe2_flags(void);
static void test_xelpmp_flags(void);
static void test_tlb(void);
static void test_l3_bank_target(void);
static void test_settings(void);
static void test_register(const struct xe_register_value *value, uint32_t offset, uint32_t clear, uint32_t set, unsigned flags, const char *what);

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

	/* The new descriptions and the three pure functions. */
	test_traits();
	test_display_traits();
	test_xelpg_steering();
	test_xelpmp_steering();
	test_xelpg_flags();
	test_xe2_flags();
	test_xelpmp_flags();
	test_tlb();
	test_l3_bank_target();
	test_settings();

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

/* Checks the traits of each product. */
static void
test_traits(void)
{
	static const uint16_t u_series[3] = { 0x7d40U, 0x7d45U, 0x7d41U };
	static const uint16_t others[10] = {
		0x7d55U, 0x7d60U, 0x7dd5U, 0x7d51U, 0x7dd1U, 0x7d67U, 0xb640U, 0x6420U, 0x64a0U, 0x64b0U
	};
	unsigned index;

	/* The low power parts of Meteor Lake and Arrow Lake are the U series. */
	for (index = 0U; index < 3U; index++)
		check(drv_xe_platform_product_traits(u_series[index]) == XE_PRODUCT_U_SERIES, "a U-series product has the U-series trait");

	/* Every other attached product has no trait. */
	for (index = 0U; index < 10U; index++)
		check(drv_xe_platform_product_traits(others[index]) == 0U, "another attached product has no trait");

	/* A product the table does not have has no trait. */
	check(drv_xe_platform_product_traits(0x1234U) == 0U, "an unknown product has no trait");
}

/* Checks the traits of each display version, and what a product adds to them. */
static void
test_display_traits(void)
{
	static const uint16_t u_series[3] = { 0x7d40U, 0x7d45U, 0x7d41U };
	static const uint16_t others[3] = { 0x7d55U, 0x7dd5U, 0x1234U };
	struct xe_display_ip with_term2;
	struct xe_display_ip without;
	const struct xe_display_ip *display;
	uint32_t all;
	unsigned index;

	/* Display 20 does nothing differently; display 14 has its word, DC6 at most, no wake lock, and keeps the firmware's framebuffer. */
	display = drv_xe_platform_display_ip(2000U);
	check(display != NULL && display->traits == 0U, "display 20 has no trait");
	check(display != NULL && display->dc_allowed == 0x2U, "display 20 allows DC6 at most");
	check(display != NULL && display->pipe_count == 4U && display->native == 1U, "display 20 has four pipes and is driven natively");
	check(display != NULL && display->dmc_max_bytes == 0x8000U && display->wake_lock == 0U, "display 20's DMC room and wake lock are unchanged");
	display = drv_xe_platform_display_ip(1400U);
	check(display != NULL && display->traits == XE_DISPLAY_TRAITS_XE_LPDP, "display 14 has its word");
	check(display != NULL && display->dc_allowed == 0x2U, "display 14 allows DC6 at most");
	check(display != NULL && display->native == 0U, "display 14 is not driven natively");
	check(display != NULL && display->wake_lock == 0U, "display 14 takes no wake lock");

	/* A display the driver does not know has none. */
	check(drv_xe_platform_display_traits(NULL, 0x7d45U) == 0U, "no display has no trait");

	/* A version with the termination 2 takes the control 3 on the U series only. */
	memset(&with_term2, 0, sizeof(with_term2));
	with_term2.traits = XE_DISPLAY_C20_HDMI_TERM2;
	for (index = 0U; index < 3U; index++)
		check(drv_xe_platform_display_traits(&with_term2, u_series[index]) == (XE_DISPLAY_C20_HDMI_TERM2 | XE_DISPLAY_C20_HDMI_MISC3), "a U-series product takes the miscellaneous control 3");
	for (index = 0U; index < 3U; index++)
		check(drv_xe_platform_display_traits(&with_term2, others[index]) == XE_DISPLAY_C20_HDMI_TERM2, "another product keeps the miscellaneous control 7");

	/* A version without the termination 2 takes nothing from the product. */
	memset(&without, 0, sizeof(without));
	check(drv_xe_platform_display_traits(&without, 0x7d45U) == 0U, "display 20 on a U-series product has no trait");

	/* Display 14's word is the eighteen version bits, without the product's. */
	all = XE_DISPLAY_LEGACY_AB | XE_DISPLAY_D2D_PORT | XE_DISPLAY_NO_PICA | XE_DISPLAY_TC_FIA_PIN |
	    XE_DISPLAY_HPD_FILTER | XE_DISPLAY_HOLD_PHY | XE_DISPLAY_DMC_PIPE_D | XE_DISPLAY_PIPEDMC_GATE |
	    XE_DISPLAY_NO_FLIPQ | XE_DISPLAY_NO_GMBUS_GATE | XE_DISPLAY_CDCLK_MTL | XE_DISPLAY_DBOX_BW |
	    XE_DISPLAY_FEC_JITTER | XE_DISPLAY_DPLS_GATE | XE_DISPLAY_DPT_CHICKEN | XE_DISPLAY_NO_ALPM |
	    XE_DISPLAY_NO_EMP_SDP | XE_DISPLAY_C20_HDMI_TERM2;
	check(XE_DISPLAY_TRAITS_XE_LPDP == all, "display 14's word is the OR of bits 0 to 17");
	check((XE_DISPLAY_TRAITS_XE_LPDP & XE_DISPLAY_C20_HDMI_MISC3) == 0U, "display 14's word leaves the product's bit out");
	check((XE_DISPLAY_TRAITS_XE_LPDP & XE_DISPLAY_C20_HDMI_TERM2) != 0U, "display 14's word has the termination 2");
}

/* Checks how the Xe_LPG and Xe_LPG+ steering tables classify offsets, and that Xe2_LPG's do not change. */
static void
test_xelpg_steering(void)
{
	static const uint32_t l3_bank[2] = { 0xb100U, 0xb3ffU };
	static const uint32_t instance0[6] = { 0xb000U, 0xb0ffU, 0x4800U, 0x48ffU, 0x0b00U, 0x8700U };
	static const uint32_t outside[4] = { 0x4900U, 0x8800U, 0xe900U, 0xb400U };
	static const uint32_t dss[4] = { 0x5500U, 0xde80U, 0xe8ffU, 0x8150U };
	const struct xe_graphics_ip *ip;
	unsigned version;
	unsigned index;

	/* Each of the three versions classifies the same offsets the same way. */
	for (version = 0U; version < TEST_XELPG_VERSIONS; version++) {
		ip = drv_xe_platform_graphics_ip(test_xelpg_versions[version]);
		check(ip != NULL, "an Xe_LPG version is known");
		if (ip == NULL)
			continue;

		for (index = 0U; index < 2U; index++)
			check(drv_xe_platform_steering_kind(ip->steering, l3_bank[index]) == XE_STEERING_L3_BANK, "an L3 bank register has its own target");
		for (index = 0U; index < 6U; index++)
			check(drv_xe_platform_steering_kind(ip->steering, instance0[index]) == XE_STEERING_INSTANCE0, "an instance 0 register reads from instance 0");
		for (index = 0U; index < 4U; index++)
			check(drv_xe_platform_steering_kind(ip->steering, outside[index]) == XE_STEERING_KIND_COUNT, "a register past the ranges is not replicated");
		for (index = 0U; index < 4U; index++)
			check(drv_xe_platform_steering_kind(ip->steering, dss[index]) == XE_STEERING_DSS, "a DSS register reads from a DSS");
		check(ip->steering[XE_STEERING_NODE] == NULL, "Xe_LPG has no node ranges");
		check(ip->steering[XE_STEERING_MEDIA_SLICE] == NULL, "a graphics GT has no media slice ranges");
	}

	/* Xe2_LPG reads the L3 bank registers through instance 0, as before. */
	ip = drv_xe_platform_graphics_ip(2004U);
	check(drv_xe_platform_steering_kind(ip->steering, 0xb100U) == XE_STEERING_INSTANCE0, "Xe2_LPG reads 0xb100 from instance 0");
	check(drv_xe_platform_steering_kind(ip->steering, 0x13000U) == XE_STEERING_DSS, "Xe2_LPG reads 0x13000 from a DSS");
}

/* Checks the Xe_LPM+ steering table and that Xe2_LPM's does not change. */
static void
test_xelpmp_steering(void)
{
	static const uint32_t slice[4] = { 0x393200U, 0x39323fU, 0x393400U, 0x3934ffU };
	const struct xe_media_ip *media;
	unsigned index;

	/* The media slice ranges of media 13.00. */
	media = drv_xe_platform_media_ip(1300U);
	check(media != NULL, "Xe_LPM+ is known");
	if (media == NULL)
		return;

	for (index = 0U; index < 4U; index++)
		check(drv_xe_platform_steering_kind(media->steering, slice[index]) == XE_STEERING_MEDIA_SLICE, "a media 13.00 slice register reads from a media slice");
	check(drv_xe_platform_steering_kind(media->steering, 0x393240U) == XE_STEERING_KIND_COUNT, "0x393240 is not replicated");
	check(drv_xe_platform_steering_kind(media->steering, 0x384000U) == XE_STEERING_KIND_COUNT, "media 13.00 has no instance 0 ranges");

	/* Media 20.00 keeps its instance 0 range. */
	media = drv_xe_platform_media_ip(2000U);
	check(drv_xe_platform_steering_kind(media->steering, 0x384000U) == XE_STEERING_INSTANCE0, "media 20.00 reads 0x384000 from instance 0");
}

/* Checks every field of the Xe_LPG and Xe_LPG+ descriptions. */
static void
test_xelpg_flags(void)
{
	const struct xe_graphics_ip *ip;
	uint64_t engines;
	unsigned version;

	/* The engines every one of the three versions may have. */
	engines = XE_ENGINE_BIT(XE_ENGINE_RENDER0) |
		  XE_ENGINE_BIT(XE_ENGINE_COPY0) |
		  XE_ENGINE_BIT(XE_ENGINE_COMPUTE0);

	for (version = 0U; version < TEST_XELPG_VERSIONS; version++) {
		ip = drv_xe_platform_graphics_ip(test_xelpg_versions[version]);
		check(ip != NULL, "an Xe_LPG version is known");
		if (ip == NULL)
			continue;

		/* Not driven, and the engines and geometry of the IP. */
		check(ip->driven == 0U, "Xe_LPG is not driven");
		check(ip->engine_mask == engines, "Xe_LPG has a render, a copy and a compute engine");
		check(ip->page_table_levels == 4U, "Xe_LPG has 4 page table levels");
		check(ip->has_flat_ccs == 0U, "Xe_LPG has no flat CCS");
		check(ip->dss_per_group == 4U, "Xe_LPG has 4 DSS per group");

		/* The page attributes. */
		check(ip->pat_table != NULL && ip->pat_count == 5U, "Xe_LPG has 5 page attributes");
		check(ip->pat_translation == 0U, "Xe_LPG has no translation attribute value");
		check(ip->pat_kernel_cached == 3U && ip->pat_kernel_uncached == 2U, "Xe_LPG's kernel attributes are 3 and 2");
		check(ip->pat_user_cached == 3U && ip->pat_user_uncached == 1U, "Xe_LPG's program attributes are 3 and 1");

		/* The object control states. */
		check(ip->mocs_table != NULL && ip->mocs_count == 16U && ip->mocs_uncached == 9U, "Xe_LPG has 16 control states, 9 uncached");
		check(ip->mocs_l3_table != NULL && ip->mocs_l3_count == 8U, "Xe_LPG has 8 L3 control registers");
		check(ip->mocs_internal == 1U && ip->mocs_external == 14U, "Xe_LPG's executor uses states 1 and 14");
		check(ip->mocs_executor_uncached == 5U && ip->mocs_blitter == 9U, "Xe_LPG's executor uses states 5 and 9");

		/* The GuC's workarounds. */
		check(ip->guc_workaround_count == 2U && ip->guc_workarounds != NULL, "Xe_LPG has two GuC workarounds");
		if (ip->guc_workarounds != NULL && ip->guc_workaround_count == 2U) {
			check(ip->guc_workarounds[0].key == 0x9002U && ip->guc_workarounds[0].oldest_release == 0U, "the first GuC workaround is 0x9002 for every release");
			check(ip->guc_workarounds[0].words == 0U, "0x9002 carries no data");
			check(ip->guc_workarounds[1].key == XE_GUC_WA_STACK_RESET_SWITCH && ip->guc_workarounds[1].oldest_release == 0x00462c00U, "the second GuC workaround is the stack reset from 70.44.0");
		}
		check(ip->guc_control_workarounds == 0x00400000U, "the GuC control word has bit 22");
		check(ip->no_guc_shim_mocs == 1U, "the GuC shim control has no control state");

		/* The context layout, and the flags of the differences. */
		check(ip->contexts != NULL, "Xe_LPG has a context layout");
		check(ip->priority_memory_read == 0U && ip->save_idle_delay == 0U, "Xe_LPG reads at no priority and saves no idle delay");
		check(ip->single_dss_fuse == 1U && ip->ccs_fixed == 1U && ip->no_pat_translation == 1U, "Xe_LPG's fuse, compute and translation flags are 1");
		check(ip->has_range_tlb_invalidation == 1U, "Xe_LPG has range invalidations");
		check(ip->has_address_space_id == 0U, "Xe_LPG has no address space IDs");
		check(ip->ggtt_invalidation_descriptor == 0U, "Xe_LPG has no GGTT invalidation descriptors");
		check(ip->render_flush_depth_first == 1U && ip->no_untyped_flush == 1U && ip->cmd_cctl_all_engines == 1U, "Xe_LPG's flush and command control flags are 1");
	}

	/* The settings: the atomic chaining one is Xe_LPG's only. */
	check(drv_xe_platform_graphics_ip(1270U)->setting_count == 9U, "graphics 12.70 has 9 settings");
	check(drv_xe_platform_graphics_ip(1271U)->setting_count == 9U, "graphics 12.71 has 9 settings");
	check(drv_xe_platform_graphics_ip(1274U)->setting_count == 8U, "graphics 12.74 has 8 settings");
}

/* Checks the Xe2_LPG fields the new differences add. */
static void
test_xe2_flags(void)
{
	const struct xe_graphics_ip *ip;

	/* Xe2_LPG keeps its values and none of Xe_LPG's differences. */
	ip = drv_xe_platform_graphics_ip(2004U);
	check(ip != NULL, "Xe2_LPG is known");
	if (ip == NULL)
		return;

	check(ip->has_range_tlb_invalidation == 1U && ip->has_address_space_id == 1U && ip->ggtt_invalidation_descriptor == 1U, "Xe2_LPG has range invalidations, address space IDs and descriptors");
	check(ip->single_dss_fuse == 0U && ip->ccs_fixed == 0U && ip->no_pat_translation == 0U, "Xe2_LPG has three DSS fuses, a fused compute and a translation attribute");
	check(ip->mocs_l3_table == NULL && ip->mocs_l3_count == 0U, "Xe2_LPG has no L3 control table");
	check(ip->mocs_internal == 1U && ip->mocs_external == 1U && ip->mocs_executor_uncached == 0U && ip->mocs_blitter == 1U, "Xe2_LPG's executor uses states 1, 1, 0 and 1");
	check(ip->guc_control_workarounds == 0U && ip->no_guc_shim_mocs == 0U, "Xe2_LPG's GuC words are as before");
	check(ip->render_flush_depth_first == 0U && ip->no_untyped_flush == 0U && ip->cmd_cctl_all_engines == 0U, "Xe2_LPG's flush and command control flags are 0");
	check(ip->contexts != NULL, "Xe2_LPG has its context layout");
}

/* Checks every field of the Xe_LPM+ description and the ones Xe2_LPM keeps. */
static void
test_xelpmp_flags(void)
{
	const struct xe_media_ip *media;
	uint64_t engines;

	/* Eight video decoders, four enhancement engines and the security engine. */
	engines = (0xffULL << XE_ENGINE_VIDEO0) |
		  (0xfULL << XE_ENGINE_ENHANCE0) |
		  XE_ENGINE_BIT(XE_ENGINE_SECURITY0);

	media = drv_xe_platform_media_ip(1300U);
	check(media != NULL, "Xe_LPM+ is known");
	if (media == NULL)
		return;

	check(media->driven == 0U && media->engine_mask == engines, "Xe_LPM+ is not driven and has the media engines");
	check(media->ggtt_write_flush == 0U, "Xe_LPM+ needs no write after GGTT writes");
	check(media->security_memory_in_stolen == 1U, "Xe_LPM+ may have the security controller's memory in the stolen memory");
	check(media->guc_workaround_count == 2U && media->guc_workarounds != NULL, "Xe_LPM+ has two GuC workarounds");
	if (media->guc_workarounds != NULL && media->guc_workaround_count == 2U) {
		check(media->guc_workarounds[0].key == 0x9002U && media->guc_workarounds[0].oldest_release == 0U, "the first media GuC workaround is 0x9002");
		check(media->guc_workarounds[1].key == XE_GUC_WA_STACK_RESET_SWITCH && media->guc_workarounds[1].oldest_release == 0x00462c00U, "the second media GuC workaround is the stack reset");
	}
	check(media->save_idle_delay == 0U, "Xe_LPM+ saves no idle delay");
	check(media->setting_count == 2U, "Xe_LPM+ has 2 settings");
	check(media->mocs_unicast == 1U, "Xe_LPM+ writes its control states as plain registers");
	check(media->guc_control_workarounds == 0x00400000U, "Xe_LPM+'s GuC control word has bit 22");

	/* Xe2_LPM keeps its own values. */
	media = drv_xe_platform_media_ip(2000U);
	check(media->mocs_unicast == 0U && media->guc_control_workarounds == 0U, "Xe2_LPM has replicated control states and no GuC control bit");
	check(media->ggtt_write_flush == 63U && media->save_idle_delay == 1U, "Xe2_LPM keeps its GGTT write flush and idle delay");
}

/* Checks the length and the address space of a TLB invalidation. */
static void
test_tlb(void)
{
	const struct xe_graphics_ip *xe2;
	const struct xe_graphics_ip *xelpg;
	const struct xe_graphics_ip *xelpg_plus;
	struct xe_graphics_ip copy;
	const uint64_t top = ((uint64_t)1) << 63;

	xe2 = drv_xe_platform_graphics_ip(2004U);
	xelpg = drv_xe_platform_graphics_ip(1270U);
	xelpg_plus = drv_xe_platform_graphics_ip(1274U);

	/* A range that fits stays as asked, on every IP that has range invalidations. */
	check(drv_xe_platform_tlb_length(xe2, 0x10000U, 0x3000U) == 0x3000U, "Xe2_LPG keeps a 12 KiB range");
	check(drv_xe_platform_tlb_length(xelpg, 0x10000U, 0x3000U) == 0x3000U, "Xe_LPG keeps a 12 KiB range");
	check(drv_xe_platform_tlb_length(xelpg_plus, 0x200000U, 0x200000U) == 0x200000U, "Xe_LPG+ keeps a 2 MiB range");

	/* No description, or an empty range, reports 0. */
	check(drv_xe_platform_tlb_length(NULL, 0x10000U, 0x3000U) == 0U, "no description reports 0");
	check(drv_xe_platform_tlb_length(xe2, 0x10000U, 0U) == 0U, "an empty range reports 0");

	/* The longest range is 2^63, and one byte more drops everything. */
	check(drv_xe_platform_tlb_length(xe2, 0U, top) == top, "a range of 2^63 stays");
	check(drv_xe_platform_tlb_length(xe2, 0U, top + 1U) == 0U, "a range of 2^63 + 1 drops everything");
	check(drv_xe_platform_tlb_length(xe2, 0U, UINT64_MAX) == 0U, "the longest 64-bit length drops everything");

	/* A range that ends past 2^63 drops everything, one that ends there stays. */
	check(drv_xe_platform_tlb_length(xe2, 1U, top) == 0U, "a range ending past 2^63 drops everything");
	check(drv_xe_platform_tlb_length(xe2, top - 0x1000U, 0x1000U) == 0x1000U, "a range ending at 2^63 stays");
	check(drv_xe_platform_tlb_length(xe2, top - 0x1000U, 0x1001U) == 0U, "a range ending one byte past 2^63 drops everything");
	check(drv_xe_platform_tlb_length(xe2, UINT64_MAX, 1U) == 0U, "a range whose end would overflow drops everything");

	/* An IP without range invalidations drops everything. */
	copy = *xe2;
	copy.has_range_tlb_invalidation = 0U;
	check(drv_xe_platform_tlb_length(&copy, 0U, 0x3000U) == 0U, "an IP without range invalidations reports 0");

	/* The address space is named only by an IP that tags translations with one. */
	check(drv_xe_platform_tlb_address_space(xe2, 7U) == 7U, "Xe2_LPG names the address space");
	check(drv_xe_platform_tlb_address_space(xelpg, 7U) == 0U, "Xe_LPG names no address space");
	check(drv_xe_platform_tlb_address_space(xelpg_plus, 0xfffffU) == 0U, "Xe_LPG+ names no address space, whatever the ID");
	check(drv_xe_platform_tlb_address_space(NULL, 7U) == 0U, "no description names no address space");
	check(drv_xe_platform_tlb_address_space(xe2, 0U) == 0U, "address space 0 stays 0");
}

/* Checks the L3 bank target worked out from the two fuses. */
static void
test_l3_bank_target(void)
{
	static const struct {
		uint32_t memory_fuse;
		uint32_t compute_fuse;
		unsigned group;
		unsigned instance;
	} cases[6] = {
		{ 0x0U, 0x10U, 0U, 0U },
		{ 0x1U, 0x70U, 0U, 0U },
		{ 0x6U, 0x20U, 1U, 2U },
		{ 0x8U, 0x00U, 3U, 2U },
		{ 0xfff0U, 0x10U, 0U, 0U },
		{ 0x2U, 0xffffff8fU, 1U, 2U }
	};
	unsigned group;
	unsigned instance;
	unsigned index;

	/* Each case's group and instance. */
	for (index = 0U; index < 6U; index++) {
		group = 99U;
		instance = 99U;
		drv_xe_platform_l3_bank_target(cases[index].memory_fuse, cases[index].compute_fuse, &group, &instance);
		check(group == cases[index].group, "the L3 bank group is the lowest memory slice");
		check(instance == cases[index].instance, "the L3 bank instance is bank 0 or 2");
	}
}

/* Checks one gathered register. */
static void
test_register(
	const struct xe_register_value *value,
	uint32_t offset,
	uint32_t clear,
	uint32_t set,
	unsigned flags,
	const char *what)
{
	/* The register's offset, bits, value and flags. */
	check(value->offset == offset, what);
	check(value->clear == clear, what);
	check(value->set == set, what);
	check(value->flags == flags, what);
}

/* Checks the registers gathered from the Xe_LPG, Xe_LPG+ and Xe_LPM+ settings. */
static void
test_settings(void)
{
	struct xe_register_value values[TEST_VALUES_MAX];
	const struct xe_graphics_ip *xelpg;
	const struct xe_graphics_ip *xelpg_plus;
	const struct xe_media_ip *media;
	const struct xe_engine_info *rcs0;
	const struct xe_engine_info *bcs0;
	const struct xe_engine_info *ccs0;
	const struct xe_engine_info *vcs0;
	const struct xe_engine_info *vecs0;
	unsigned count;
	unsigned version;
	unsigned engine;
	const struct xe_graphics_ip *ip;

	xelpg = drv_xe_platform_graphics_ip(1270U);
	xelpg_plus = drv_xe_platform_graphics_ip(1274U);
	media = drv_xe_platform_media_ip(1300U);
	rcs0 = drv_xe_platform_engine(XE_ENGINE_RENDER0);
	bcs0 = drv_xe_platform_engine(XE_ENGINE_COPY0);
	ccs0 = drv_xe_platform_engine(XE_ENGINE_COMPUTE0);
	vcs0 = drv_xe_platform_engine(XE_ENGINE_VIDEO0);
	vecs0 = drv_xe_platform_engine(XE_ENGINE_ENHANCE0);

	/* The render reset domain of graphics 12.70: row chicken 3, the data cache's chicken bits 0 and row chicken 2, all masked. */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_RESET_DOMAIN, rcs0, 1U, values, TEST_VALUES_MAX);
	check(count == 3U, "graphics 12.70's reset domain has 3 registers");
	if (count == 3U) {
		test_register(&values[0], 0xe49cU, 0x200U, 0x200U, XE_SETTING_MASKED, "row chicken 3");
		test_register(&values[1], 0xe5f0U, 0x8U, 0x8U, XE_SETTING_MASKED, "the data cache's chicken bits 0");
		test_register(&values[2], 0xe4f4U, 0x2U, 0x2U, XE_SETTING_MASKED, "row chicken 2");
	}

	/* Graphics 12.74 has no atomic chaining setting. */
	count = drv_xe_platform_gather_settings(xelpg_plus->settings, xelpg_plus->setting_count, XE_SETTING_RESET_DOMAIN, rcs0, 1U, values, TEST_VALUES_MAX);
	check(count == 2U, "graphics 12.74's reset domain has 2 registers");
	if (count == 2U) {
		test_register(&values[0], 0xe49cU, 0x200U, 0x200U, XE_SETTING_MASKED, "row chicken 3 of 12.74");
		test_register(&values[1], 0xe4f4U, 0x2U, 0x2U, XE_SETTING_MASKED, "row chicken 2 of 12.74");
	}

	/* An engine that is not the first render or compute engine takes none. */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_RESET_DOMAIN, rcs0, 0U, values, TEST_VALUES_MAX);
	check(count == 0U, "the reset domain's settings go on the first render or compute engine only");

	/* The GT's own registers: the compute module's control and the shader queue's. */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_GT, NULL, 0U, values, TEST_VALUES_MAX);
	check(count == 2U, "graphics 12.70 has 2 GT registers");
	if (count == 2U) {
		test_register(&values[0], 0xcf30U, 0x8U, 0x8U, 0U, "the compute module's control");
		test_register(&values[1], 0x8718U, 0x800000U, 0x800000U, 0U, "the shader queue's control");
	}

	/* The render engine's sampler mode, and nothing on a compute engine. */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_ENGINE, rcs0, 0U, values, TEST_VALUES_MAX);
	check(count == 1U, "the render engine has 1 register");
	if (count == 1U)
		test_register(&values[0], 0xe18cU, 0x1U, 0x1U, XE_SETTING_MASKED, "the sampler mode");
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_ENGINE, ccs0, 0U, values, TEST_VALUES_MAX);
	check(count == 0U, "a compute engine has no engine register");

	/* The render context: the pixel shader's chicken bits, cache mode 1 and the L3 power timer (not masked). */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_CONTEXT, rcs0, 0U, values, TEST_VALUES_MAX);
	check(count == 3U, "the render context has 3 registers");
	if (count == 3U) {
		test_register(&values[0], 0x7044U, 0x20U, 0x20U, XE_SETTING_MASKED, "the pixel shader's chicken bits");
		test_register(&values[1], 0x7004U, 0x800U, 0x800U, XE_SETTING_MASKED, "cache mode 1");
		test_register(&values[2], 0xb158U, 0x3ffU, 0x7fU, 0U, "the L3 power timer");
	}

	/* The copy and compute contexts take cache mode 1 only. */
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_CONTEXT, bcs0, 0U, values, TEST_VALUES_MAX);
	check(count == 1U, "a copy context has 1 register");
	if (count == 1U)
		test_register(&values[0], 0x7004U, 0x800U, 0x800U, XE_SETTING_MASKED, "cache mode 1 of a copy context");
	count = drv_xe_platform_gather_settings(xelpg->settings, xelpg->setting_count, XE_SETTING_CONTEXT, ccs0, 0U, values, TEST_VALUES_MAX);
	check(count == 1U, "a compute context has 1 register");
	if (count == 1U)
		test_register(&values[0], 0x7004U, 0x800U, 0x800U, XE_SETTING_MASKED, "cache mode 1 of a compute context");

	/* The media GT: the shader queue's control, and the codec pipe's gating on each video decoder only. */
	count = drv_xe_platform_gather_settings(media->settings, media->setting_count, XE_SETTING_GT, NULL, 0U, values, TEST_VALUES_MAX);
	check(count == 1U, "the media GT has 1 GT register");
	if (count == 1U)
		test_register(&values[0], 0x8718U, 0x800000U, 0x800000U, 0U, "the media GT's shader queue control");
	count = drv_xe_platform_gather_settings(media->settings, media->setting_count, XE_SETTING_GT, vcs0, 0U, values, TEST_VALUES_MAX);
	check(count == 1U, "a video decoder has 1 register");
	if (count == 1U)
		test_register(&values[0], 0x1c3f1cU, 0x8U, 0x8U, 0U, "the video decoder's codec pipe gating");
	count = drv_xe_platform_gather_settings(media->settings, media->setting_count, XE_SETTING_GT, vecs0, 0U, values, TEST_VALUES_MAX);
	check(count == 0U, "an enhancement engine has no register");

	/* No version and engine gathers more than a place can hold. */
	for (version = 0U; version < TEST_XELPG_VERSIONS; version++) {
		ip = drv_xe_platform_graphics_ip(test_xelpg_versions[version]);
		for (engine = 0U; engine < XE_ENGINE_COUNT; engine++) {
			count = drv_xe_platform_gather_settings(ip->settings, ip->setting_count, XE_SETTING_CONTEXT, drv_xe_platform_engine(engine), 0U, values, TEST_VALUES_MAX);
			check(count <= XE_SETTINGS_PER_ENGINE, "a place gathers at most the most one engine takes");
			count = drv_xe_platform_gather_settings(ip->settings, ip->setting_count, XE_SETTING_ENGINE, drv_xe_platform_engine(engine), 1U, values, TEST_VALUES_MAX);
			check(count <= XE_SETTINGS_PER_ENGINE, "the engine place gathers at most the most one engine takes");
			count = drv_xe_platform_gather_settings(ip->settings, ip->setting_count, XE_SETTING_RESET_DOMAIN, drv_xe_platform_engine(engine), 1U, values, TEST_VALUES_MAX);
			check(count <= XE_SETTINGS_PER_ENGINE, "the reset domain place gathers at most the most one engine takes");
		}
	}
}
