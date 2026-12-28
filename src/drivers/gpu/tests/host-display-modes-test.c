/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared display code (../display/) on the host: the EDID decode on
 * real sinks' EDIDs (the Latitude 5330 panel, an HDMI LCD) and on built
 * ones (a dummy plug whose preferred timing is 1920x1080 at 30 Hz, a
 * 2560x1440 monitor with and without HDMI, a 4K television, a monitor
 * with only range limits and standard timings), damaged EDIDs, the named
 * and computed timings, the link limits at their edges, and the mode list
 * with its default.  The ThinkPad X9 panel's EDID, whose timings are in a
 * DisplayID section only, and the DisplayID sections built case by case.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE -Iinclude -Isrc -I. \
 *      src/drivers/gpu/tests/host-display-modes-test.c src/drivers/gpu/display/edid.c \
 *      src/drivers/gpu/display/timing.c src/drivers/gpu/display/link.c src/drivers/gpu/display/modes.c \
 *      -o <out> && <out>
 */

#include "drivers/gpu/display/edid.h"
#include "drivers/gpu/display/link.h"
#include "drivers/gpu/display/modes.h"
#include "drivers/gpu/display/timing.h"
#include "drivers/gpu/i915/tests/display/dp-fixture-latitude5330.h"
#include "drivers/gpu/tests/edid-fixture-thinkpad-x9.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>

/* The bytes a built EDID has room for: a base block and three extensions. */
#define TEST_EDID_BYTES		(GPU_EDID_BLOCK_BYTES * GPU_EDID_BLOCKS_MAX)

/*
 * One timing for the EDID builder: the pixel clock in kHz (a multiple of
 * 10), the line and the frame, and the descriptor's flags byte.
 */
struct test_detail {
	uint32_t pixel_khz;
	uint32_t h_active;
	uint32_t h_front;
	uint32_t h_sync;
	uint32_t h_back;
	uint32_t v_active;
	uint32_t v_front;
	uint32_t v_sync;
	uint32_t v_back;
	uint8_t flags;
};

/*
 * One DisplayID detailed timing for the builder: the clock in the units of
 * its data block (10 kHz for Type I, kHz for Type VII), the options byte,
 * the line and the frame, and the polarity (bit 0 horizontal positive, bit
 * 1 vertical positive).
 */
struct test_did {
	uint32_t clock;
	uint32_t options;
	uint32_t h_active;
	uint32_t h_front;
	uint32_t h_sync;
	uint32_t h_back;
	uint32_t v_active;
	uint32_t v_front;
	uint32_t v_sync;
	uint32_t v_back;
	uint32_t polarity;
};

/* The bytes of one DisplayID detailed timing. */
#define DID_TIMING_BYTES	20U

/* The checks run, and the checks failed; the result of the whole run. */
static unsigned test_checks;
static unsigned test_failures;

/* The decode and list every test case writes into (large: kept off the stack). */
static struct gpu_edid test_edid;
static struct gpu_mode_list test_list;

/*
 * The HDMI LCD's EDID as read on the Latitude 5330's HDMI port
 * (plan/tools/i915-hw/hdmi/lcd-edid.hex): 1920x1280, an HDMI vendor block
 * that limits TMDS to 225 MHz, range limits of 48 to 60 Hz.
 */
static const uint8_t test_lcd_edid[256] = {
	0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x2a, 0x87, 0x30, 0x12, 0x00, 0x00, 0x00, 0x00,
	0x32, 0x23, 0x01, 0x03, 0x80, 0x1a, 0x11, 0x78, 0xea, 0x1e, 0xc5, 0xae, 0x4f, 0x34, 0xb1, 0x26,
	0x0e, 0x50, 0x54, 0x21, 0x08, 0x00, 0x81, 0xc0, 0x81, 0x00, 0x81, 0x80, 0x95, 0x00, 0xb3, 0x00,
	0xd1, 0xc0, 0x01, 0x01, 0x01, 0x01, 0x34, 0x40, 0x80, 0xa0, 0x70, 0x00, 0x25, 0x50, 0x30, 0x20,
	0x3a, 0x00, 0x03, 0xad, 0x10, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0xff, 0x00, 0x4e, 0x41, 0x0a,
	0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x53,
	0x31, 0x32, 0x33, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd,
	0x00, 0x30, 0x3c, 0x1e, 0xb4, 0x3c, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x61,
	0x02, 0x03, 0x1a, 0xf1, 0x45, 0x01, 0x02, 0x03, 0x04, 0x10, 0x23, 0x09, 0x07, 0x07, 0x83, 0x01,
	0x00, 0x00, 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x38, 0x2d, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38,
	0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0x03, 0xad, 0x10, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x57
};

/*
 * The built sinks' detailed timings: 1920x1080 at 30.002 Hz (the dummy
 * plug's preferred timing), 2560x1440 at 59.951 Hz (CVT reduced blanking,
 * 241.5 MHz) and at 29.976 Hz, and 3840x2160 at 60 Hz (CTA-861 format 97).
 */
static const struct test_detail test_plug_30 = { 69330U, 1920U, 48U, 32U, 80U, 1080U, 3U, 5U, 23U, 0x1aU };
static const struct test_detail test_qhd_60 = { 241500U, 2560U, 48U, 32U, 80U, 1440U, 3U, 5U, 33U, 0x1aU };
static const struct test_detail test_qhd_30 = { 120750U, 2560U, 48U, 32U, 80U, 1440U, 3U, 5U, 33U, 0x1aU };
static const struct test_detail test_uhd_60 = { 594000U, 3840U, 176U, 88U, 296U, 2160U, 8U, 10U, 72U, 0x1eU };

static void check(int good, const char *format, ...);
static void build_base(uint8_t *bytes, const char *vendor, uint32_t product, uint32_t serial);
static void build_detail(uint8_t *descriptor, const struct test_detail *detail);
static void build_text(uint8_t *descriptor, uint8_t tag, const char *text);
static void build_range(uint8_t *descriptor, uint32_t v_min, uint32_t v_max, uint32_t h_min, uint32_t h_max, uint32_t clock_10mhz);
static void build_standard(uint8_t *bytes, uint32_t slot, uint32_t width, uint32_t aspect, uint32_t refresh);
static void build_sum(uint8_t *block);
static void build_cta(uint8_t *block, const uint8_t *formats, uint32_t format_count, uint32_t hdmi_tmds_5mhz, uint32_t forum_tmds_5mhz, const struct test_detail *detail);
static void build_plug(uint8_t *bytes);
static void build_qhd(uint8_t *bytes, int hdmi);
static void build_tv(uint8_t *bytes);
static void build_range_only(uint8_t *bytes);
static void caps_set(struct gpu_link_caps *caps, uint32_t kind, uint32_t tmds_khz, uint32_t lanes, uint32_t symbol_khz);
static int list_has(uint32_t width, uint32_t height, uint32_t refresh_mhz);
static int list_ordered(void);
static void test_timings(void);
static void test_panel(void);
static void test_lcd(void);
static void test_plug(void);
static void test_qhd(void);
static void test_tv(void);
static void test_range_only(void);
static void test_damaged(void);
static void test_link_edges(void);
static int test_fits_1080(void *context, const struct gpu_display_timing *timing);
static void test_driver_limits(void);
static uint8_t section_balance(const uint8_t *block, uint32_t position);
static void did_put(uint8_t *out, const struct test_did *timing);
static uint32_t did_block(uint8_t *out, uint32_t tag, const struct test_did *timings, uint32_t count);
static void did_extension(uint8_t *block, uint32_t version_byte, const uint8_t *payload, uint32_t length);
static void did_edid(uint8_t *bytes, uint32_t version_byte, const uint8_t *payload, uint32_t length);
static int did_decode(const uint8_t *bytes);
static int did_find(uint32_t width, uint32_t height, uint32_t refresh_mhz);
static void test_displayid_x9(void);
static void test_displayid_preferred(void);
static void test_displayid_types(void);
static void test_displayid_refused(void);
static void test_displayid_walk(void);
static void test_displayid_full(void);
static void test_displayid_invalid(void);
static void test_displayid_counts(void);
static void test_displayid_damaged(void);
static void test_displayid_modes(void);
static void test_displayid_range(void);
static void test_displayid(void);

/*
 * Runs every case and reports PASS or FAIL with the counts.
 */
int
main(void)
{
	/* The cases. */
	test_timings();
	test_panel();
	test_lcd();
	test_plug();
	test_qhd();
	test_tv();
	test_range_only();
	test_damaged();
	test_link_edges();
	test_driver_limits();
	test_displayid();

	/* The verdict. */
	if (test_failures != 0U) {
		printf("host-display-modes-test: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("host-display-modes-test: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Counts one check and prints it when it fails. */
static void
check(
	int good,
	const char *format,
	...)
{
	va_list arguments;

	/* Counts the check. */
	test_checks++;
	if (good)
		return;

	/* Prints what failed. */
	test_failures++;
	printf("FAIL: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Writes an EDID 1.4 digital base block with no timings and every standard slot unused. */
static void
build_base(
	uint8_t *bytes,
	const char *vendor,
	uint32_t product,
	uint32_t serial)
{
	static const uint8_t header[8] = { 0x00U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0x00U };
	uint32_t letters;
	uint32_t index;

	/* An empty EDID with its header. */
	memset(bytes, 0, TEST_EDID_BYTES);
	memcpy(bytes, header, sizeof(header));

	/* The vendor letters, product and serial. */
	letters = ((uint32_t)(vendor[0] - 'A' + 1) << 10) | ((uint32_t)(vendor[1] - 'A' + 1) << 5) | (uint32_t)(vendor[2] - 'A' + 1);
	bytes[8] = (uint8_t)(letters >> 8);
	bytes[9] = (uint8_t)letters;
	bytes[10] = (uint8_t)product;
	bytes[11] = (uint8_t)(product >> 8);
	bytes[12] = (uint8_t)serial;
	bytes[13] = (uint8_t)(serial >> 8);
	bytes[14] = (uint8_t)(serial >> 16);
	bytes[15] = (uint8_t)(serial >> 24);

	/* Version 1.4, digital, 60 cm by 34 cm. */
	bytes[18] = 1U;
	bytes[19] = 4U;
	bytes[20] = 0xa5U;
	bytes[21] = 60U;
	bytes[22] = 34U;

	/* Every standard timing slot unused. */
	for (index = 0U; index < 16U; index++)
		bytes[38U + index] = 0x01U;

	/* Every descriptor a dummy one (tag 0x10). */
	for (index = 0U; index < 4U; index++)
		bytes[54U + index * 18U + 3U] = 0x10U;
}

/* Writes a detailed timing descriptor. */
static void
build_detail(
	uint8_t *descriptor,
	const struct test_detail *detail)
{
	uint32_t clock;
	uint32_t h_blank;
	uint32_t v_blank;

	/* The clock in 10 kHz, and the blanks. */
	clock = detail->pixel_khz / 10U;
	h_blank = detail->h_front + detail->h_sync + detail->h_back;
	v_blank = detail->v_front + detail->v_sync + detail->v_back;

	/* The fields, each split into its low byte and high bits. */
	memset(descriptor, 0, 18U);
	descriptor[0] = (uint8_t)clock;
	descriptor[1] = (uint8_t)(clock >> 8);
	descriptor[2] = (uint8_t)detail->h_active;
	descriptor[3] = (uint8_t)h_blank;
	descriptor[4] = (uint8_t)(((detail->h_active >> 8) << 4) | (h_blank >> 8));
	descriptor[5] = (uint8_t)detail->v_active;
	descriptor[6] = (uint8_t)v_blank;
	descriptor[7] = (uint8_t)(((detail->v_active >> 8) << 4) | (v_blank >> 8));
	descriptor[8] = (uint8_t)detail->h_front;
	descriptor[9] = (uint8_t)detail->h_sync;
	descriptor[10] = (uint8_t)(((detail->v_front & 0x0fU) << 4) | (detail->v_sync & 0x0fU));
	descriptor[11] = (uint8_t)(((detail->h_front >> 8) << 6) | ((detail->h_sync >> 8) << 4) | ((detail->v_front >> 4) << 2) | (detail->v_sync >> 4));
	descriptor[17] = detail->flags;
}

/* Writes a text display descriptor (name 0xfc, serial 0xff). */
static void
build_text(
	uint8_t *descriptor,
	uint8_t tag,
	const char *text)
{
	size_t length;
	size_t index;

	/* The header, then the text ended by a line feed and padded with spaces. */
	memset(descriptor, 0, 18U);
	descriptor[3] = tag;
	length = strlen(text);
	for (index = 0U; index < 13U; index++) {
		if (index < length) {
			descriptor[5U + index] = (uint8_t)text[index];
		} else if (index == length) {
			descriptor[5U + index] = 0x0aU;
		} else {
			descriptor[5U + index] = 0x20U;
		}
	}
}

/* Writes a range limits descriptor. */
static void
build_range(
	uint8_t *descriptor,
	uint32_t v_min,
	uint32_t v_max,
	uint32_t h_min,
	uint32_t h_max,
	uint32_t clock_10mhz)
{
	/* The tag and the limits, with no offsets. */
	memset(descriptor, 0, 18U);
	descriptor[3] = 0xfdU;
	descriptor[5] = (uint8_t)v_min;
	descriptor[6] = (uint8_t)v_max;
	descriptor[7] = (uint8_t)h_min;
	descriptor[8] = (uint8_t)h_max;
	descriptor[9] = (uint8_t)clock_10mhz;
	descriptor[10] = 0x01U;
}

/* Writes a standard timing (aspect 0 16:10, 1 4:3, 2 5:4, 3 16:9). */
static void
build_standard(
	uint8_t *bytes,
	uint32_t slot,
	uint32_t width,
	uint32_t aspect,
	uint32_t refresh)
{
	/* The width code, then the aspect and refresh. */
	bytes[38U + slot * 2U] = (uint8_t)(width / 8U - 31U);
	bytes[39U + slot * 2U] = (uint8_t)((aspect << 6) | (refresh - 60U));
}

/* Sets a block's checksum byte so the block sums to 0. */
static void
build_sum(
	uint8_t *block)
{
	uint32_t sum;
	uint32_t index;

	/* Adds up the other bytes. */
	sum = 0U;
	for (index = 0U; index < 127U; index++)
		sum += block[index];
	block[127] = (uint8_t)(256U - (sum & 0xffU));
}

/*
 * Writes a CTA-861 revision 3 extension: a video block with the formats,
 * an HDMI vendor block when hdmi_tmds_5mhz is not zero (with that TMDS
 * limit; 255 means no limit given), an HDMI Forum block when
 * forum_tmds_5mhz is not zero (with the control channel), then one
 * detailed timing when detail is not NULL.
 */
static void
build_cta(
	uint8_t *block,
	const uint8_t *formats,
	uint32_t format_count,
	uint32_t hdmi_tmds_5mhz,
	uint32_t forum_tmds_5mhz,
	const struct test_detail *detail)
{
	uint32_t offset;
	uint32_t index;

	/* The header. */
	memset(block, 0, GPU_EDID_BLOCK_BYTES);
	block[0] = 0x02U;
	block[1] = 0x03U;
	offset = 4U;

	/* The video block. */
	block[offset] = (uint8_t)((2U << 5) | format_count);
	offset++;
	for (index = 0U; index < format_count; index++) {
		block[offset] = formats[index];
		offset++;
	}

	/* The HDMI vendor block: OUI, address 1.0.0.0, flags, and the TMDS limit unless none. */
	if (hdmi_tmds_5mhz != 0U) {
		if (hdmi_tmds_5mhz == 255U) {
			block[offset] = (uint8_t)((3U << 5) | 5U);
		} else {
			block[offset] = (uint8_t)((3U << 5) | 7U);
		}
		block[offset + 1U] = 0x03U;
		block[offset + 2U] = 0x0cU;
		block[offset + 3U] = 0x00U;
		block[offset + 4U] = 0x10U;
		block[offset + 5U] = 0x00U;
		if (hdmi_tmds_5mhz == 255U) {
			offset += 6U;
		} else {
			block[offset + 6U] = 0x00U;
			block[offset + 7U] = (uint8_t)hdmi_tmds_5mhz;
			offset += 8U;
		}
	}

	/* The HDMI Forum block: OUI, version, the TMDS rate, and the control channel. */
	if (forum_tmds_5mhz != 0U) {
		block[offset] = (uint8_t)((3U << 5) | 6U);
		block[offset + 1U] = 0xd8U;
		block[offset + 2U] = 0x5dU;
		block[offset + 3U] = 0xc4U;
		block[offset + 4U] = 0x01U;
		block[offset + 5U] = (uint8_t)forum_tmds_5mhz;
		block[offset + 6U] = 0x80U;
		offset += 7U;
	}

	/* The detailed timings start after the blocks. */
	block[2] = (uint8_t)offset;
	if (detail != NULL)
		build_detail(block + offset, detail);
	build_sum(block);
}

/*
 * The dummy plug: preferred 1920x1080 at 30.002 Hz, then 2560x1440 at
 * 59.951 Hz, standard timings 1920x1080 and 1280x720 at 60 Hz, the
 * established 640x480, 800x600 and 1024x768 at 60 Hz, and no extension
 * (a DVI sink).
 */
static void
build_plug(
	uint8_t *bytes)
{
	/* The base block. */
	build_base(bytes, "PLG", 0x1080U, 0U);
	build_detail(bytes + 54U, &test_plug_30);
	build_detail(bytes + 72U, &test_qhd_60);
	build_text(bytes + 90U, 0xfcU, "DUMMY PLUG");
	build_standard(bytes, 0U, 1920U, 3U, 60U);
	build_standard(bytes, 1U, 1280U, 3U, 60U);
	bytes[35] = 0x21U;
	bytes[36] = 0x08U;
	build_sum(bytes);
}

/*
 * The 2560x1440 monitor: preferred 2560x1440 at 59.951 Hz, 2560x1440 at
 * 29.976 Hz, range limits 24 to 75 Hz, 30 to 160 kHz, 250 MHz, standard
 * timings 1920x1080, 1680x1050 and 1280x1024 at 60 Hz; with hdmi, a CTA-861
 * extension with formats 16 and 4 and an HDMI vendor block without a TMDS
 * limit.
 */
static void
build_qhd(
	uint8_t *bytes,
	int hdmi)
{
	static const uint8_t formats[2] = { 0x90U, 0x04U };

	/* The base block. */
	build_base(bytes, "QHD", 0x2714U, 0x01234567U);
	build_detail(bytes + 54U, &test_qhd_60);
	build_detail(bytes + 72U, &test_qhd_30);
	build_range(bytes + 90U, 24U, 75U, 30U, 160U, 25U);
	build_text(bytes + 108U, 0xfcU, "QHD 27");
	build_standard(bytes, 0U, 1920U, 3U, 60U);
	build_standard(bytes, 1U, 1680U, 0U, 60U);
	build_standard(bytes, 2U, 1280U, 2U, 60U);

	/* The extension, for the HDMI sink. */
	if (hdmi) {
		bytes[126] = 1U;
		build_cta(bytes + 128U, formats, 2U, 255U, 0U, NULL);
	}
	build_sum(bytes);
}

/*
 * The 4K television: preferred 3840x2160 at 60 Hz, and a CTA-861 extension
 * with formats 97, 96, 95, 16, 31, 4 and 3, an HDMI vendor block of
 * 340 MHz and an HDMI Forum block of 600 MHz with the control channel.
 */
static void
build_tv(
	uint8_t *bytes)
{
	static const uint8_t formats[7] = { 0x61U, 0x60U, 0x5fU, 0x10U, 0x1fU, 0x04U, 0x03U };

	/* The base block, then the extension. */
	build_base(bytes, "TVS", 0x4000U, 0U);
	build_detail(bytes + 54U, &test_uhd_60);
	build_text(bytes + 72U, 0xfcU, "TELEVISION");
	bytes[126] = 1U;
	build_cta(bytes + 128U, formats, 7U, 68U, 120U, NULL);
	build_sum(bytes);
}

/*
 * A monitor with only range limits and standard timings: 56 to 76 Hz,
 * 30 to 83 kHz, 150 MHz; 1920x1200, 1680x1050, 1600x1200 and 1280x1024 at
 * 60 Hz, 1280x1024 at 75 Hz, and the established 1024x768 at 75 Hz.
 */
static void
build_range_only(
	uint8_t *bytes)
{
	/* The base block. */
	build_base(bytes, "RNG", 0x0001U, 0U);
	build_range(bytes + 54U, 56U, 76U, 30U, 83U, 15U);
	build_standard(bytes, 0U, 1920U, 0U, 60U);
	build_standard(bytes, 1U, 1680U, 0U, 60U);
	build_standard(bytes, 2U, 1600U, 1U, 60U);
	build_standard(bytes, 3U, 1280U, 2U, 60U);
	build_standard(bytes, 4U, 1280U, 2U, 75U);
	bytes[36] = 0x02U;
	build_sum(bytes);
}

/* Fills link caps of one kind with no controller limit. */
static void
caps_set(
	struct gpu_link_caps *caps,
	uint32_t kind,
	uint32_t tmds_khz,
	uint32_t lanes,
	uint32_t symbol_khz)
{
	/* The kind and its limits. */
	memset(caps, 0, sizeof(*caps));
	caps->kind = kind;
	caps->tmds_max_khz = tmds_khz;
	caps->dp_lanes = lanes;
	caps->dp_symbol_khz = symbol_khz;
}

/*
 * Tells whether the built list has a mode of a size and rate.
 *
 * Returns 1 when it has, 0 when it has not.
 */
static int
list_has(
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz)
{
	uint32_t index;
	int error;

	/* Looks the mode up as a driver would. */
	error = gpu_modes_find(&test_list, width, height, refresh_mhz, &index);
	if (error != 0)
		return 0;
	return 1;
}

/*
 * Tells whether the built list after its default is in order: more pixels
 * first, then a higher refresh.
 *
 * Returns 1 when it is, 0 when it is not.
 */
static int
list_ordered(void)
{
	uint64_t previous;
	uint64_t current;
	uint32_t index;

	/* Compares each mode after the second with the one before it. */
	for (index = 2U; index < test_list.count; index++) {
		previous = (uint64_t)test_list.modes[index - 1U].h_active * test_list.modes[index - 1U].v_active;
		current = (uint64_t)test_list.modes[index].h_active * test_list.modes[index].v_active;
		if (current > previous)
			return 0;
		if (current == previous && test_list.modes[index].refresh_mhz > test_list.modes[index - 1U].refresh_mhz)
			return 0;
	}
	return 1;
}

/* The named and computed timings and the rate comparison. */
static void
test_timings(void)
{
	struct gpu_display_timing timing;
	int error;

	/* CVT reduced blanking: 2560x1440 at 60 Hz is 241.5 MHz, 2720x1481, 59.951 Hz. */
	error = gpu_display_timing_reduced(2560U, 1440U, 60U, &timing);
	check(error == 0 && timing.pixel_khz == 241500U, "cvt-rb 2560x1440: %d %u kHz", error, timing.pixel_khz);
	check(timing.h_active + timing.h_front + timing.h_sync + timing.h_back == 2720U, "cvt-rb 2560x1440: htotal");
	check(timing.v_active + timing.v_front + timing.v_sync + timing.v_back == 1481U && timing.v_sync == 5U,
	    "cvt-rb 2560x1440: vtotal %u vsync %u", timing.v_active + timing.v_front + timing.v_sync + timing.v_back, timing.v_sync);
	check(timing.refresh_mhz == 59951U, "cvt-rb 2560x1440: %u mHz", timing.refresh_mhz);
	check(timing.flags == GPU_DISPLAY_TIMING_H_POSITIVE, "cvt-rb: +h -v");

	/* CVT reduced blanking: 1920x1080 at 60 Hz is 138.5 MHz; 1920x1200 is 154 MHz with a 6-line sync. */
	error = gpu_display_timing_reduced(1920U, 1080U, 60U, &timing);
	check(error == 0 && timing.pixel_khz == 138500U, "cvt-rb 1920x1080: %u kHz", timing.pixel_khz);
	error = gpu_display_timing_reduced(1920U, 1200U, 60U, &timing);
	check(error == 0 && timing.pixel_khz == 154000U && timing.v_sync == 6U, "cvt-rb 1920x1200: %u kHz", timing.pixel_khz);

	/* CVT refuses nothing to work with. */
	error = gpu_display_timing_reduced(0U, 1080U, 60U, &timing);
	check(error == EINVAL, "cvt-rb: zero width");
	error = gpu_display_timing_reduced(1920U, 1080U, 0U, &timing);
	check(error == EINVAL, "cvt-rb: zero rate");
	error = gpu_display_timing_reduced(1920U, 1080U, 3000U, &timing);
	check(error == EINVAL, "cvt-rb: a frame shorter than the blank");

	/* Monitor timings: 1920x1080@60 is 148.5 MHz at exactly 60 Hz; 640x480@60 is 59.94 Hz. */
	error = gpu_display_timing_monitor(1920U, 1080U, 60U, &timing);
	check(error == 0 && timing.pixel_khz == 148500U && timing.refresh_mhz == 60000U, "dmt 1920x1080@60: %u mHz", timing.refresh_mhz);
	error = gpu_display_timing_monitor(640U, 480U, 60U, &timing);
	check(error == 0 && timing.refresh_mhz == 59940U, "dmt 640x480@60: %u mHz", timing.refresh_mhz);
	error = gpu_display_timing_monitor(2560U, 1440U, 60U, &timing);
	check(error == ENOENT, "dmt: no 2560x1440");

	/* CTA formats: 16 is 1080p60, 95 is 2160p30 at 297 MHz, 97 is 2160p60 at 594 MHz; 5 (interlaced) is not listed. */
	error = gpu_display_timing_format(16U, &timing);
	check(error == 0 && timing.h_active == 1920U && timing.refresh_mhz == 60000U, "vic 16");
	error = gpu_display_timing_format(95U, &timing);
	check(error == 0 && timing.pixel_khz == 297000U && timing.refresh_mhz == 30000U, "vic 95: %u mHz", timing.refresh_mhz);
	error = gpu_display_timing_format(97U, &timing);
	check(error == 0 && timing.pixel_khz == 594000U && timing.refresh_mhz == 60000U, "vic 97");
	error = gpu_display_timing_format(32U, &timing);
	check(error == 0 && timing.refresh_mhz == 24000U, "vic 32: %u mHz", timing.refresh_mhz);
	error = gpu_display_timing_format(5U, &timing);
	check(error == ENOENT, "vic 5 interlaced");

	/* The same rate: within 0.05 Hz. */
	check(gpu_display_timing_same_rate(60000U, 60049U) == 1, "60.049 is 60");
	check(gpu_display_timing_same_rate(60049U, 60000U) == 1, "60 is 60.049");
	check(gpu_display_timing_same_rate(60000U, 60050U) == 0, "60.050 is not 60");
	check(gpu_display_timing_same_rate(59940U, 60000U) == 0, "59.94 is not 60");
}

/* The Latitude 5330 panel on its eDP link (HBR, 2 lanes). */
static void
test_panel(void)
{
	struct gpu_link_caps caps;
	int error;

	/* The decode: AUO, two detailed timings of 1920x1080 at 60.011 and 48.009 Hz. */
	error = gpu_edid_decode(i915_dp_fixture_edid, sizeof(i915_dp_fixture_edid), &test_edid);
	check(error == 0, "panel: decode %d", error);
	check(strcmp(test_edid.vendor, "AUO") == 0 && test_edid.product == 0x2b99U, "panel: AUO 0x%x", test_edid.product);
	check(test_edid.width_mm == 290U && test_edid.height_mm == 170U && test_edid.digital == 1U, "panel: size");
	check(test_edid.has_preferred == 1U && test_edid.preferred.pixel_khz == 140800U && test_edid.preferred.refresh_mhz == 60011U,
	    "panel: preferred %u kHz %u mHz", test_edid.preferred.pixel_khz, test_edid.preferred.refresh_mhz);
	check(test_edid.timing_count == 2U && test_edid.timings[1].refresh_mhz == 48009U, "panel: two timings (%u)", test_edid.timing_count);
	check(test_edid.cta == 0U && test_edid.hdmi == 0U, "panel: no extension");

	/* The list on eDP: both rates, the 60 Hz one the default. */
	caps_set(&caps, GPU_LINK_EDP, 0U, 2U, 270000U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 2U, "panel: two modes (%d, %u)", error, test_list.count);
	check(test_list.modes[0].refresh_mhz == 60011U && test_list.modes[1].refresh_mhz == 48009U, "panel: default 60 Hz");

	/* A panel takes no standard or established timing. */
	error = gpu_display_timing_monitor(1280U, 720U, 60U, &test_list.modes[1]);
	test_list.modes[1].source = GPU_DISPLAY_TIMING_STANDARD;
	check(error == 0 && gpu_link_check(&caps, &test_edid, &test_list.modes[1]) == GPU_LINK_PANEL, "panel: no 720p");
}

/* The HDMI LCD on an HDMI output, and on a DVI output. */
static void
test_lcd(void)
{
	struct gpu_link_caps caps;
	int error;

	/* The decode: JTG "S123", HDMI with a 225 MHz limit, range 48 to 60 Hz and 600 MHz. */
	error = gpu_edid_decode(test_lcd_edid, sizeof(test_lcd_edid), &test_edid);
	check(error == 0 && test_edid.blocks == 2U, "lcd: decode %d blocks %u", error, test_edid.blocks);
	check(strcmp(test_edid.vendor, "JTG") == 0 && strcmp(test_edid.name, "S123") == 0 && strcmp(test_edid.serial_text, "NA") == 0,
	    "lcd: '%s' '%s' '%s'", test_edid.vendor, test_edid.name, test_edid.serial_text);
	check(test_edid.cta == 1U && test_edid.hdmi == 1U && test_edid.hdmi_tmds_max_khz == 225000U, "lcd: hdmi %u", test_edid.hdmi_tmds_max_khz);
	check(test_edid.has_range == 1U && test_edid.v_min_hz == 48U && test_edid.v_max_hz == 60U && test_edid.range_pixel_max_khz == 600000U,
	    "lcd: range");
	check(test_edid.preferred.h_active == 1920U && test_edid.preferred.v_active == 1280U && test_edid.preferred.refresh_mhz == 59999U,
	    "lcd: preferred %ux%u@%u", test_edid.preferred.h_active, test_edid.preferred.v_active, test_edid.preferred.refresh_mhz);
	check(test_edid.timing_count == 11U, "lcd: eleven timings (%u)", test_edid.timing_count);

	/* On HDMI: all eleven, 1920x1280 the default, the rest in order. */
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 11U, "lcd hdmi: %u modes", test_list.count);
	check(test_list.modes[0].h_active == 1920U && test_list.modes[0].v_active == 1280U, "lcd hdmi: default 1920x1280");
	check(test_list.modes[1].v_active == 1080U && test_list.modes[10].h_active == 640U, "lcd hdmi: order");
	check(list_ordered(), "lcd hdmi: ordered");
	check(list_has(720U, 480U, 59940U) && list_has(1440U, 900U, 0U) && list_has(1024U, 768U, 60000U), "lcd hdmi: 480p, 1440x900, 1024x768");
	check(list_has(1920U, 1080U, 60020U) == 1 && list_has(1920U, 1080U, 59940U) == 0, "lcd hdmi: 1080p at 60.02 is 60, at 59.94 is not");
}

/*
 * The dummy plug: its preferred 1920x1080 at 30 Hz is listed but is not
 * the default; 1920x1080 at 60 Hz is.
 */
static void
test_plug(void)
{
	uint8_t bytes[TEST_EDID_BYTES];
	struct gpu_link_caps caps;
	int error;

	/* The decode. */
	build_plug(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.preferred.refresh_mhz == 30002U, "plug: preferred %u mHz", test_edid.preferred.refresh_mhz);
	check(strcmp(test_edid.name, "DUMMY PLUG") == 0 && strcmp(test_edid.vendor, "PLG") == 0, "plug: name");

	/* On a single-link DVI output: 2560x1440 does not fit, 1920x1080@60 is the default (the preferred size). */
	caps_set(&caps, GPU_LINK_DVI, 165000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 1920U && test_list.modes[0].refresh_mhz == 60000U,
	    "plug dvi: default %ux%u@%u", test_list.modes[0].h_active, test_list.modes[0].v_active, test_list.modes[0].refresh_mhz);
	check(list_has(1920U, 1080U, 30002U) && !list_has(2560U, 1440U, 0U), "plug dvi: 30 Hz listed, 2560x1440 not");
	check(list_has(1280U, 720U, 60000U) && list_has(640U, 480U, 59940U) && list_has(1024U, 768U, 60000U), "plug dvi: 720p, 640, 1024");
	check(list_ordered(), "plug dvi: ordered");

	/* On an HDMI output the sink is still DVI: the same list. */
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(2560U, 1440U, 0U) && test_list.modes[0].refresh_mhz == 60000U, "plug hdmi: a DVI sink");

	/* On DP HBR2 with 4 lanes: 2560x1440 fits, yet the default stays at the preferred size. */
	caps_set(&caps, GPU_LINK_DP, 0U, 4U, 540000U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && list_has(2560U, 1440U, 59951U), "plug dp: 2560x1440 listed");
	check(test_list.modes[0].h_active == 1920U && test_list.modes[0].refresh_mhz == 60000U, "plug dp: default 1080p60");
	check(test_list.modes[1].h_active == 2560U, "plug dp: 2560x1440 next");
}

/*
 * The 2560x1440 monitor: as a DVI sink its preferred timing is too fast for
 * one link and the default falls to the largest 50 Hz mode; as an HDMI
 * sink its preferred timing is the default.
 */
static void
test_qhd(void)
{
	uint8_t bytes[TEST_EDID_BYTES];
	struct gpu_link_caps caps;
	int error;

	/* The DVI sink on a single-link DVI output: 1920x1080@60. */
	build_qhd(bytes, 0);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.serial == 0x01234567U && test_edid.has_range == 1U, "qhd: decode");
	caps_set(&caps, GPU_LINK_DVI, 165000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 1920U && test_list.modes[0].refresh_mhz == 60000U,
	    "qhd dvi: default %ux%u@%u", test_list.modes[0].h_active, test_list.modes[0].v_active, test_list.modes[0].refresh_mhz);
	check(list_has(2560U, 1440U, 29976U) && !list_has(2560U, 1440U, 59951U), "qhd dvi: 1440p30 listed, 1440p60 not");
	check(list_has(1680U, 1050U, 0U) && list_has(1280U, 1024U, 60000U), "qhd dvi: standard timings");

	/* On a dual-link DVI output the preferred timing fits. */
	caps_set(&caps, GPU_LINK_DVI, 330000U, 0U, 0U);
	caps.flags = GPU_LINK_DUAL_LINK;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 2560U && test_list.modes[0].refresh_mhz == 59951U, "qhd dual: default 1440p60");

	/* The HDMI sink on an HDMI output: 2560x1440@59.951, and the CTA formats 1080p60 and 720p60. */
	build_qhd(bytes, 1);
	error = gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.hdmi == 1U && test_edid.hdmi_tmds_max_khz == 0U, "qhd hdmi: decode");
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 2560U && test_list.modes[0].refresh_mhz == 59951U, "qhd hdmi: default 1440p60");
	check(list_has(1280U, 720U, 60000U) && list_ordered(), "qhd hdmi: 720p, ordered");

	/* The range limits drop a standard timing above 250 MHz: none here; 1280x1024@60 at 64 kHz passes. */
	check(list_has(1280U, 1024U, 60000U), "qhd hdmi: 1280x1024 in range");
}

/*
 * The 4K television: without scrambling 2160p60 and 2160p50 do not fit
 * and the default falls to 1080p60 (2160p30 is listed); with scrambling
 * 2160p60 is the default.
 */
static void
test_tv(void)
{
	uint8_t bytes[TEST_EDID_BYTES];
	struct gpu_link_caps caps;
	int error;

	/* The decode: HDMI 340 MHz, HDMI Forum 600 MHz with the control channel. */
	build_tv(bytes);
	error = gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.hdmi_tmds_max_khz == 340000U && test_edid.forum_tmds_max_khz == 600000U && test_edid.scdc == 1U,
	    "tv: decode %d %u %u %u", error, test_edid.hdmi_tmds_max_khz, test_edid.forum_tmds_max_khz, test_edid.scdc);

	/* HDMI without scrambling. */
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 1920U && test_list.modes[0].refresh_mhz == 60000U,
	    "tv 340: default %ux%u@%u", test_list.modes[0].h_active, test_list.modes[0].v_active, test_list.modes[0].refresh_mhz);
	check(list_has(3840U, 2160U, 30000U) && !list_has(3840U, 2160U, 60000U) && !list_has(3840U, 2160U, 50000U), "tv 340: 2160p30 only");
	check(test_list.modes[1].h_active == 3840U, "tv 340: 2160p30 after the default");
	check(list_has(1920U, 1080U, 50000U) && list_has(720U, 480U, 59940U), "tv 340: 1080p50, 480p");

	/* HDMI with scrambling up to 600 MHz. */
	caps_set(&caps, GPU_LINK_HDMI, 600000U, 0U, 0U);
	caps.flags = GPU_LINK_SCRAMBLING;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.modes[0].h_active == 3840U && test_list.modes[0].refresh_mhz == 60000U, "tv 600: default 2160p60");
	check(list_has(3840U, 2160U, 50000U) && list_ordered(), "tv 600: 2160p50, ordered");

	/* Without the control channel the sink cannot scramble. */
	test_edid.scdc = 0U;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(3840U, 2160U, 60000U), "tv 600 without scdc: no 2160p60");
}

/*
 * A monitor with only range limits and standard timings: no preferred
 * timing, so the default is the largest 50 Hz mode the range lets through.
 */
static void
test_range_only(void)
{
	uint8_t bytes[TEST_EDID_BYTES];
	struct gpu_link_caps caps;
	int error;

	/* The decode: no preferred timing, six timings. */
	build_range_only(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.has_preferred == 0U && test_edid.timing_count == 6U, "range: decode %d %u", error, test_edid.timing_count);

	/* 1920x1200 RB (154 MHz) and 1600x1200 (162 MHz) are above 150 MHz; 1280x1024@75 is 80 kHz, inside 83. */
	caps_set(&caps, GPU_LINK_DVI, 165000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(1920U, 1200U, 0U) && !list_has(1600U, 1200U, 0U), "range: 150 MHz limit");
	check(test_list.modes[0].h_active == 1680U && test_list.modes[0].v_active == 1050U, "range: default 1680x1050");
	check(list_has(1280U, 1024U, 75025U) && list_has(1024U, 768U, 75029U), "range: 75 Hz modes");

	/* A tighter horizontal limit drops 1280x1024@75 (80 kHz). */
	test_edid.h_max_khz = 79U;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(1280U, 1024U, 75025U) && list_has(1280U, 1024U, 60020U), "range: 79 kHz limit");

	/* A vertical limit of 56 to 70 Hz drops the 75 Hz modes. */
	test_edid.h_max_khz = 83U;
	test_edid.v_max_hz = 70U;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(1024U, 768U, 0U) && list_has(1680U, 1050U, 0U), "range: 70 Hz limit");
}

/* Damaged and odd EDIDs. */
static void
test_damaged(void)
{
	uint8_t bytes[TEST_EDID_BYTES];
	struct gpu_link_caps caps;
	int error;

	/* A base block with a wrong checksum is refused whole. */
	build_plug(bytes);
	bytes[127] ^= 1U;
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == EINVAL && test_edid.timing_count == 0U, "damaged base: %d", error);

	/* A wrong header, a wrong version, a short buffer, none at all. */
	build_plug(bytes);
	bytes[1] = 0x00U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == EINVAL, "no header: %d", error);
	build_plug(bytes);
	bytes[18] = 2U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == EINVAL, "version 2: %d", error);
	error = gpu_edid_decode(bytes, 127U, &test_edid);
	check(error == EINVAL, "short: %d", error);
	error = gpu_edid_decode(NULL, 128U, &test_edid);
	check(error == EINVAL, "null: %d", error);

	/* An extension with a wrong checksum is dropped; the base block stays. */
	build_tv(bytes);
	bytes[255] ^= 1U;
	error = gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.blocks == 1U && test_edid.bad_blocks == 1U && test_edid.hdmi == 0U, "damaged extension: %d", error);
	check(test_edid.timing_count == 1U && test_edid.preferred.h_active == 3840U, "damaged extension: base timing kept");

	/* An extension count beyond the bytes read reads only what is there. */
	build_tv(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.blocks == 1U && test_edid.cta == 0U, "count beyond the bytes: %d", error);

	/* A video block that claims more bytes than the collection holds ends the walk without reading past it. */
	build_tv(bytes);
	bytes[128U + 4U] = (uint8_t)((2U << 5) | 31U);
	build_sum(bytes + 128U);
	error = gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.cta == 1U && test_edid.hdmi == 0U && test_edid.timing_count == 1U, "overlong data block: %u", test_edid.timing_count);

	/* An interlaced preferred timing is not decoded, and with no EDID nothing is listed. */
	build_plug(bytes);
	bytes[54U + 17U] |= 0x80U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.has_preferred == 0U && !(test_edid.timings[0].refresh_mhz == 30002U), "interlaced preferred");
	caps_set(&caps, GPU_LINK_DVI, 165000U, 0U, 0U);
	error = gpu_modes_build(NULL, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_list.count == 0U, "no edid: ENOENT");

	/* Only modes below 50 Hz: the largest is the default. */
	build_base(bytes, "SLO", 1U, 0U);
	build_detail(bytes + 54U, &test_plug_30);
	build_detail(bytes + 72U, &test_qhd_30);
	build_sum(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	caps_set(&caps, GPU_LINK_DP, 0U, 4U, 270000U);
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 2U && test_list.modes[0].h_active == 2560U, "slow only: default 1440p30");
}

/* The link limits at their edges. */
static void
test_link_edges(void)
{
	struct gpu_display_timing timing;
	struct gpu_link_caps caps;
	uint32_t answer;
	int error;

	/* A 1080p60 timing to change the clock of. */
	error = gpu_display_timing_format(16U, &timing);
	check(error == 0, "edges: vic 16");

	/* DVI single link: 165.000 MHz fits, 165.001 does not, from an HDMI output to a DVI sink alike. */
	caps_set(&caps, GPU_LINK_DVI, 0U, 0U, 0U);
	timing.pixel_khz = 165000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dvi 165.000");
	timing.pixel_khz = 165001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DVI_CLOCK, "dvi 165.001");
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	caps.flags = GPU_LINK_DUAL_LINK;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DVI_CLOCK, "hdmi to dvi sink 165.001, dual flag ignored");

	/* DVI dual link: 330.000 fits, 330.001 does not. */
	caps_set(&caps, GPU_LINK_DVI, 0U, 0U, 0U);
	caps.flags = GPU_LINK_DUAL_LINK;
	timing.pixel_khz = 330000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dual 330.000");
	timing.pixel_khz = 330001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DVI_CLOCK, "dual 330.001");

	/* HDMI to an HDMI sink: 340.000 fits, 340.001 does not without scrambling. */
	memset(&test_edid, 0, sizeof(test_edid));
	test_edid.hdmi = 1U;
	caps_set(&caps, GPU_LINK_HDMI, 600000U, 0U, 0U);
	timing.pixel_khz = 340000U;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_FITS, "hdmi 340.000");
	timing.pixel_khz = 340001U;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_TMDS_SOURCE, "hdmi 340.001");

	/* With scrambling the sink's Forum block decides; without it, no more than 340. */
	caps.flags = GPU_LINK_SCRAMBLING;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_TMDS_SINK, "hdmi 340.001 to a sink without a Forum block");
	test_edid.forum_tmds_max_khz = 600000U;
	test_edid.scdc = 1U;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_FITS, "hdmi 340.001 scrambled");
	timing.pixel_khz = 600001U;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_TMDS_SOURCE, "hdmi 600.001");

	/* The sink's HDMI block lower limit (225 MHz). */
	test_edid.hdmi_tmds_max_khz = 225000U;
	timing.pixel_khz = 225000U;
	check(gpu_link_check(&caps, &test_edid, &timing) == GPU_LINK_FITS, "hdmi sink 225.000");
	timing.pixel_khz = 225001U;
	answer = gpu_link_check(&caps, &test_edid, &timing);
	check(answer == GPU_LINK_TMDS_SINK, "hdmi sink 225.001: %u", answer);

	/* DP, 24 bits a pixel: RBR x4 216 MHz, HBR x1 90 MHz, HBR x2 180 MHz, HBR2 x4 720 MHz, HBR3 x4 1080 MHz. */
	caps_set(&caps, GPU_LINK_DP, 0U, 4U, 162000U);
	timing.pixel_khz = 216000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dp rbr x4 216.000");
	timing.pixel_khz = 216001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DP_BANDWIDTH, "dp rbr x4 216.001");
	caps_set(&caps, GPU_LINK_DP, 0U, 1U, 270000U);
	timing.pixel_khz = 90000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dp hbr x1 90.000");
	timing.pixel_khz = 90001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DP_BANDWIDTH, "dp hbr x1 90.001");
	caps_set(&caps, GPU_LINK_DP, 0U, 2U, 270000U);
	timing.pixel_khz = 180000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dp hbr x2 180.000");
	timing.pixel_khz = 180001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DP_BANDWIDTH, "dp hbr x2 180.001");
	caps_set(&caps, GPU_LINK_DP, 0U, 4U, 540000U);
	timing.pixel_khz = 720000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dp hbr2 x4 720.000");
	timing.pixel_khz = 720001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DP_BANDWIDTH, "dp hbr2 x4 720.001");
	caps_set(&caps, GPU_LINK_DP, 0U, 4U, 810000U);
	timing.pixel_khz = 1080000U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "dp hbr3 x4 1080.000");
	timing.pixel_khz = 1080001U;
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_DP_BANDWIDTH, "dp hbr3 x4 1080.001");

	/* No lanes, an unknown kind, a virtual output. */
	caps_set(&caps, GPU_LINK_DP, 0U, 0U, 270000U);
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_NO_LINK, "dp no lanes");
	caps_set(&caps, 99U, 0U, 0U, 0U);
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_NO_LINK, "unknown kind");
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	check(gpu_link_check(&caps, NULL, &timing) == GPU_LINK_FITS, "virtual");
}

/* A driver's own check that takes only 1920x1080, as a table-driven controller does. */
static int
test_fits_1080(
	void *context,
	const struct gpu_display_timing *timing)
{
	unsigned *calls;

	/* Counts the call. */
	calls = context;
	(*calls)++;

	/* Only 1920x1080 is in the table. */
	if (timing->h_active == 1920U && timing->v_active == 1080U)
		return 0;
	return 1;
}

/* The controller's limits and the driver's own check. */
static void
test_driver_limits(void)
{
	struct gpu_display_timing timing;
	struct gpu_link_caps caps;
	unsigned calls;
	uint32_t answer;
	int error;

	/* The LCD on a virtual output limited to 1680 pixels wide and 150 MHz. */
	error = gpu_edid_decode(test_lcd_edid, sizeof(test_lcd_edid), &test_edid);
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	caps.width_max = 1680U;
	caps.pixel_max_khz = 150000U;
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && !list_has(1920U, 1280U, 0U) && !list_has(1920U, 1080U, 0U) && list_has(1680U, 1050U, 0U), "limits: width");
	check(test_list.modes[0].h_active == 1680U, "limits: default 1680x1050 (%u)", test_list.modes[0].h_active);

	/* The check answers name the limit. */
	error = gpu_display_timing_format(16U, &timing);
	answer = gpu_modes_check(&test_edid, &caps, NULL, NULL, &timing);
	check(error == 0 && answer == GPU_MODES_SIZE, "check: size %u", answer);
	caps.width_max = 0U;
	answer = gpu_modes_check(&test_edid, &caps, NULL, NULL, &timing);
	check(answer == GPU_MODES_FITS, "check: 148.5 MHz fits 150 (%u)", answer);
	caps.pixel_max_khz = 148499U;
	answer = gpu_modes_check(&test_edid, &caps, NULL, NULL, &timing);
	check(answer == GPU_MODES_CLOCK, "check: clock %u", answer);
	caps_set(&caps, GPU_LINK_DVI, 0U, 0U, 0U);
	timing.pixel_khz = 200000U;
	answer = gpu_modes_check(&test_edid, &caps, NULL, NULL, &timing);
	check(answer == GPU_MODES_LINK + GPU_LINK_DVI_CLOCK, "check: link %u", answer);
	error = gpu_display_timing_format(32U, &timing);
	timing.pixel_khz = 70000U;
	timing.refresh_mhz = gpu_display_timing_refresh(&timing);
	answer = gpu_modes_check(&test_edid, &caps, NULL, NULL, &timing);
	check(error == 0 && timing.refresh_mhz < 23000U && answer == GPU_MODES_SLOW, "check: slow %u mHz %u", timing.refresh_mhz, answer);

	/* The driver's check: only 1920x1080 remains, and it was asked once per passing timing. */
	calls = 0U;
	caps_set(&caps, GPU_LINK_HDMI, 340000U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, test_fits_1080, &calls, &test_list);
	check(error == 0 && test_list.count == 1U && test_list.modes[0].v_active == 1080U && calls == 11U,
	    "driver check: %u modes, %u calls", test_list.count, calls);

	/* A driver that refuses everything leaves no list. */
	caps.width_max = 100U;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_list.count == 0U, "nothing fits: ENOENT");
}

/*
 * The ThinkPad X9 panel and the DisplayID sections.  The panel's EDID is
 * read by the decode alone (the base block's range and name and the two
 * timings of its DisplayID block), then each rule of the section walk has
 * its own case on built EDIDs: the preferred timing against the base
 * block's, Type I and Type VII in sections of either version, the timings
 * and sections not added, a data block past its section, a timing block of
 * a length not a multiple of 20, padding, repeats and a full list, the
 * refusals, the extensions counted, the mode list a DisplayID timing joins,
 * and the range descriptor's fields.
 */

/*
 * Returns the byte that, put at a position of a section, makes the bytes
 * from 1 to that position sum to 0 modulo 256 (the bytes before it are
 * read from the block's start, past its end when the position is).
 */
static uint8_t
section_balance(
	const uint8_t *block,
	uint32_t position)
{
	uint32_t sum;
	uint32_t index;

	/* The sum of the bytes before the position. */
	sum = 0U;
	for (index = 1U; index < position; index++)
		sum += block[index];
	return (uint8_t)(256U - (sum & 0xffU));
}

/*
 * Writes a DisplayID detailed timing of 20 bytes in the layout the data
 * blocks use: the clock less one, the options, and each field less one.
 */
static void
did_put(
	uint8_t *out,
	const struct test_did *timing)
{
	uint32_t h_front;
	uint32_t v_front;
	uint32_t clock;

	/* The clock less one, in three bytes, and the options. */
	memset(out, 0, DID_TIMING_BYTES);
	clock = timing->clock - 1U;
	out[0] = (uint8_t)clock;
	out[1] = (uint8_t)(clock >> 8);
	out[2] = (uint8_t)(clock >> 16);
	out[3] = (uint8_t)timing->options;

	/* The porches carry the sync polarity in their bit 15. */
	h_front = timing->h_front - 1U;
	if ((timing->polarity & 1U) != 0U)
		h_front |= 0x8000U;
	v_front = timing->v_front - 1U;
	if ((timing->polarity & 2U) != 0U)
		v_front |= 0x8000U;

	/* The line: active, blank, front porch, sync width. */
	out[4] = (uint8_t)(timing->h_active - 1U);
	out[5] = (uint8_t)((timing->h_active - 1U) >> 8);
	out[6] = (uint8_t)(timing->h_front + timing->h_sync + timing->h_back - 1U);
	out[7] = (uint8_t)((timing->h_front + timing->h_sync + timing->h_back - 1U) >> 8);
	out[8] = (uint8_t)h_front;
	out[9] = (uint8_t)(h_front >> 8);
	out[10] = (uint8_t)(timing->h_sync - 1U);
	out[11] = (uint8_t)((timing->h_sync - 1U) >> 8);

	/* The frame, the same way. */
	out[12] = (uint8_t)(timing->v_active - 1U);
	out[13] = (uint8_t)((timing->v_active - 1U) >> 8);
	out[14] = (uint8_t)(timing->v_front + timing->v_sync + timing->v_back - 1U);
	out[15] = (uint8_t)((timing->v_front + timing->v_sync + timing->v_back - 1U) >> 8);
	out[16] = (uint8_t)v_front;
	out[17] = (uint8_t)(v_front >> 8);
	out[18] = (uint8_t)(timing->v_sync - 1U);
	out[19] = (uint8_t)((timing->v_sync - 1U) >> 8);
}

/*
 * Writes a timing data block (tag, revision 0, length, then the timings).
 *
 * Returns the bytes written.
 */
static uint32_t
did_block(
	uint8_t *out,
	uint32_t tag,
	const struct test_did *timings,
	uint32_t count)
{
	uint32_t index;

	/* The header, then each timing. */
	out[0] = (uint8_t)tag;
	out[1] = 0U;
	out[2] = (uint8_t)(count * DID_TIMING_BYTES);
	for (index = 0U; index < count; index++)
		did_put(out + 3U + index * DID_TIMING_BYTES, &timings[index]);
	return 3U + count * DID_TIMING_BYTES;
}

/*
 * Writes a DisplayID extension block (tag 0x70, the section from byte 1
 * with the version and revision byte given, its payload, its checksum and
 * the block's checksum).  The block is cleared first.
 */
static void
did_extension(
	uint8_t *block,
	uint32_t version_byte,
	const uint8_t *payload,
	uint32_t length)
{
	uint32_t sum;
	uint32_t index;

	/* The block, the section header and the payload. */
	memset(block, 0, GPU_EDID_BLOCK_BYTES);
	block[0] = 0x70U;
	block[1] = (uint8_t)version_byte;
	block[2] = (uint8_t)length;
	memcpy(block + 5U, payload, length);

	/* The section's checksum byte follows the payload. */
	sum = 0U;
	for (index = 1U; index < 5U + length; index++)
		sum += block[index];
	block[5U + length] = (uint8_t)(256U - (sum & 0xffU));
	build_sum(block);
}

/*
 * Writes an EDID of a base block (EDID 1.4, no timing) and one DisplayID
 * extension, version 2.0, whose payload is given.
 */
static void
did_edid(
	uint8_t *bytes,
	uint32_t version_byte,
	const uint8_t *payload,
	uint32_t length)
{
	/* The base block names one extension. */
	build_base(bytes, "DID", 0x0d1dU, 0U);
	bytes[126] = 1U;
	build_sum(bytes);
	did_extension(bytes + GPU_EDID_BLOCK_BYTES, version_byte, payload, length);
}

/* Decodes the one-extension EDID of did_edid() into test_edid; returns the decode's result. */
static int
did_decode(
	const uint8_t *bytes)
{
	return gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid);
}

/*
 * Finds a decoded timing by size and refresh.
 *
 * Returns its index, or -1 when there is none.
 */
static int
did_find(
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz)
{
	uint32_t index;

	/* The first timing of the size and the rate. */
	for (index = 0U; index < test_edid.timing_count; index++) {
		if (test_edid.timings[index].h_active == width &&
		    test_edid.timings[index].v_active == height &&
		    test_edid.timings[index].refresh_mhz == refresh_mhz)
			return (int)index;
	}
	return -1;
}

/* The decoded X9 panel: the DisplayID timings are in the decode, the range as the panel gives it. */
static void
test_displayid_x9(void)
{
	struct gpu_link_caps caps;
	struct gpu_display_timing first;
	uint32_t added;
	int error;

	/* The decode alone: the base block's range and name, and the two timings of the DisplayID block. */
	error = gpu_edid_decode(gpu_test_x9_edid, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.blocks == 3U && test_edid.bad_blocks == 0U, "x9: decode %d, %u blocks", error, test_edid.blocks);
	check(strcmp(test_edid.vendor, "SDC") == 0 && strcmp(test_edid.name, "ATNA53JB01-0") == 0, "x9: %s %s", test_edid.vendor, test_edid.name);
	check(test_edid.width_mm == 330U && test_edid.height_mm == 210U, "x9: size %ux%u", test_edid.width_mm, test_edid.height_mm);
	check(test_edid.has_range == 1U && test_edid.v_min_hz == 30U && test_edid.v_max_hz == 120U, "x9: range %u-%u Hz", test_edid.v_min_hz, test_edid.v_max_hz);
	check(test_edid.h_max_khz == 230U && test_edid.range_pixel_max_khz == 710000U, "x9: range %u kHz %u kHz", test_edid.h_max_khz, test_edid.range_pixel_max_khz);
	check(test_edid.cta == 1U && test_edid.timing_count == 2U, "x9: %u timings", test_edid.timing_count);

	/* The first timing: 2880x1800 at 709633 kHz, front 8, sync 32, back 160, and 80, 16, 24 lines, 120 Hz. */
	first = test_edid.timings[0];
	check(first.pixel_khz == 709633U && first.h_active == 2880U && first.h_front == 8U && first.h_sync == 32U && first.h_back == 160U,
	    "x9: line %u kHz %u/%u/%u/%u", first.pixel_khz, first.h_active, first.h_front, first.h_sync, first.h_back);
	check(first.v_active == 1800U && first.v_front == 80U && first.v_sync == 16U && first.v_back == 24U, "x9: frame %u/%u/%u/%u", first.v_active, first.v_front, first.v_sync, first.v_back);
	check(first.refresh_mhz == 120000U && first.flags == 0U && first.source == GPU_DISPLAY_TIMING_DISPLAYID, "x9: %u mHz flags %u source %u", first.refresh_mhz, first.flags, first.source);

	/* The second: the same line, 2000 lines of front porch, 60 Hz, and the preferred one. */
	first = test_edid.timings[1];
	check(first.pixel_khz == 709633U && first.h_active == 2880U && first.v_active == 1800U && first.v_front == 2000U && first.v_sync == 16U && first.v_back == 24U,
	    "x9: 60 Hz frame %u/%u/%u/%u", first.v_active, first.v_front, first.v_sync, first.v_back);
	check(first.refresh_mhz == 60000U && first.flags == 0U && first.source == GPU_DISPLAY_TIMING_DISPLAYID, "x9: %u mHz", first.refresh_mhz);
	check(test_edid.has_preferred == 1U && test_edid.preferred.refresh_mhz == 60000U && test_edid.preferred.v_front == 2000U && test_edid.preferred.h_active == 2880U,
	    "x9: preferred %u mHz", test_edid.preferred.refresh_mhz);

	/* The panel's range holds only limits, and any frequency in them is taken. */
	check(test_edid.range_limits_only == 1U && test_edid.continuous == 1U, "x9: range only %u continuous %u", test_edid.range_limits_only, test_edid.continuous);

	/* A second call adds nothing: both timings are repeats. */
	added = 99U;
	error = gpu_edid_displayid(gpu_test_x9_edid, sizeof(gpu_test_x9_edid), &test_edid, &added);
	check(error == 0 && added == 0U && test_edid.timing_count == 2U && test_edid.preferred.refresh_mhz == 60000U, "x9: again %d, %u added", error, added);

	/* The mode list on an output with no limits: the preferred 60 Hz first, then 120 Hz (the range of 30 to 120 Hz holds both). */
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 2U, "x9 list: %d, %u modes", error, test_list.count);
	check(test_list.modes[0].refresh_mhz == 60000U && test_list.modes[1].refresh_mhz == 120000U, "x9 list: %u then %u", test_list.modes[0].refresh_mhz, test_list.modes[1].refresh_mhz);

	/* An embedded panel on i915 still lists only its own base-block timings. */
	caps_set(&caps, GPU_LINK_EDP, 0U, 4U, 810000U);
	check(gpu_link_check(&caps, &test_edid, &test_edid.timings[0]) == GPU_LINK_PANEL, "x9: eDP link keeps to detailed timings");
}

/* The preferred timing: a DisplayID timing marked preferred wins over a base block's only with more pixels. */
static void
test_displayid_preferred(void)
{
	static const struct test_did hd_60 = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did hd_50 = { 148500U, 0x80U, 1920U, 528U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did hd_720 = { 74250U, 0x80U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 0U };
	static const struct test_did uhd_60 = { 594000U, 0x80U, 3840U, 176U, 88U, 296U, 2160U, 8U, 10U, 72U, 0U };
	static const struct test_did same_as_base = { 148500U, 0x80U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 3U };
	static const struct test_detail base_hd = { 148500U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0x1eU };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct test_did two[2];
	uint32_t length;

	/* A base block with a preferred 1080p60 DTD and a DisplayID preferred 4K: the larger wins, and both are kept. */
	length = did_block(payload, 0x22U, &uhd_60, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_detail(bytes + 54U, &base_hd);
	build_sum(bytes);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U, "preferred 4K: %u timings", test_edid.timing_count);
	check(test_edid.has_preferred == 1U && test_edid.preferred.h_active == 3840U && test_edid.preferred.v_active == 2160U, "preferred 4K: %ux%u", test_edid.preferred.h_active, test_edid.preferred.v_active);
	check(test_edid.timings[0].source == GPU_DISPLAY_TIMING_DETAILED && test_edid.timings[1].source == GPU_DISPLAY_TIMING_DISPLAYID, "preferred 4K: order");

	/* A DisplayID preferred of the same pixels (1080p50) leaves the base block's. */
	length = did_block(payload, 0x22U, &hd_50, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_detail(bytes + 54U, &base_hd);
	build_sum(bytes);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U && test_edid.preferred.refresh_mhz == 60000U && test_edid.preferred.source == GPU_DISPLAY_TIMING_DETAILED,
	    "preferred same pixels: %u mHz", test_edid.preferred.refresh_mhz);

	/* A smaller one (720p) leaves it too, and is still added. */
	length = did_block(payload, 0x22U, &hd_720, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_detail(bytes + 54U, &base_hd);
	build_sum(bytes);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U && test_edid.preferred.h_active == 1920U, "preferred smaller: %u", test_edid.preferred.h_active);
	check(did_find(1280U, 720U, 60000U) == 1, "preferred smaller: 720p added");

	/* A preferred mark on the first only: a smaller first one decides, so the larger second does not replace the base block's. */
	two[0] = hd_720;
	two[1] = uhd_60;
	length = did_block(payload, 0x22U, two, 2U);
	did_edid(bytes, 0x20U, payload, length);
	build_detail(bytes + 54U, &base_hd);
	build_sum(bytes);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 3U && test_edid.preferred.h_active == 1920U, "preferred first mark decides: %u", test_edid.preferred.h_active);

	/* With no base preferred, the first marked one is taken even when a later one is larger. */
	two[0] = hd_720;
	two[1] = uhd_60;
	length = did_block(payload, 0x22U, two, 2U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.has_preferred == 1U && test_edid.preferred.h_active == 1280U, "no base: first mark %u", test_edid.preferred.h_active);

	/* A timing not marked preferred never becomes the preferred one. */
	length = did_block(payload, 0x22U, &hd_60, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.has_preferred == 0U, "unmarked: %u", test_edid.has_preferred);

	/* A preferred timing that repeats the base block's own (same fields) adds nothing and changes nothing. */
	length = did_block(payload, 0x22U, &same_as_base, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_detail(bytes + 54U, &base_hd);
	build_sum(bytes);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.preferred.source == GPU_DISPLAY_TIMING_DETAILED, "repeat of base: %u timings", test_edid.timing_count);
}

/* A Type I section (10 kHz clock) and the Type I and Type VII mix of both versions. */
static void
test_displayid_types(void)
{
	static const struct test_did type_i = { 14850U, 0x80U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 3U };
	static const struct test_did h_only = { 7425U, 0x00U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 1U };
	static const struct test_did v_only = { 7425U, 0x00U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 2U };
	static const struct test_did type_vii = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct test_did three[3];
	uint32_t length;
	int index;

	/* Version 1, Type I: clock value 14849 (stored) is 148500 kHz; the preferred mark and both polarities. */
	length = did_block(payload, 0x03U, &type_i, 1U);
	did_edid(bytes, 0x10U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "type I: %u timings", test_edid.timing_count);
	check(test_edid.timings[0].pixel_khz == 148500U && test_edid.timings[0].h_active == 1920U && test_edid.timings[0].v_active == 1080U, "type I: %u kHz", test_edid.timings[0].pixel_khz);
	check(test_edid.timings[0].h_front == 88U && test_edid.timings[0].h_sync == 44U && test_edid.timings[0].h_back == 148U, "type I: line");
	check(test_edid.timings[0].v_front == 4U && test_edid.timings[0].v_sync == 5U && test_edid.timings[0].v_back == 36U, "type I: frame");
	check(test_edid.timings[0].refresh_mhz == 60000U && test_edid.timings[0].source == GPU_DISPLAY_TIMING_DISPLAYID, "type I: %u mHz", test_edid.timings[0].refresh_mhz);
	check(test_edid.timings[0].flags == (GPU_DISPLAY_TIMING_H_POSITIVE | GPU_DISPLAY_TIMING_V_POSITIVE), "type I: flags %u", test_edid.timings[0].flags);
	check(test_edid.has_preferred == 1U && test_edid.preferred.pixel_khz == 148500U, "type I: preferred");

	/* The two polarities one at a time. */
	three[0] = h_only;
	three[1] = v_only;
	length = did_block(payload, 0x03U, three, 2U);
	did_edid(bytes, 0x10U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U, "polarity: %u timings", test_edid.timing_count);
	check(test_edid.timings[0].flags == GPU_DISPLAY_TIMING_H_POSITIVE && test_edid.timings[1].flags == GPU_DISPLAY_TIMING_V_POSITIVE,
	    "polarity: %u %u", test_edid.timings[0].flags, test_edid.timings[1].flags);
	check(test_edid.timings[0].h_front == 110U && test_edid.timings[1].v_front == 5U, "polarity: porches without the bit");

	/* Version 1 reads Type VII (kHz), version 2 reads Type I (10 kHz): the tag decides the unit. */
	length = did_block(payload, 0x22U, &type_vii, 1U);
	did_edid(bytes, 0x10U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].pixel_khz == 148500U, "v1 type VII: %u", test_edid.timing_count);
	length = did_block(payload, 0x03U, &type_i, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].pixel_khz == 148500U, "v2 type I: %u", test_edid.timing_count);

	/* The revision nibble does not matter, and a section with both tags adds both. */
	three[0] = type_vii;
	three[1] = h_only;
	length = did_block(payload, 0x22U, &three[0], 1U);
	length += did_block(payload + length, 0x03U, &three[1], 1U);
	did_edid(bytes, 0x23U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U && test_edid.timings[0].pixel_khz == 148500U && test_edid.timings[1].pixel_khz == 74250U,
	    "both tags: %u", test_edid.timing_count);

	/* Version 3, version 0 and version 15 sections add nothing; a section with an unknown tag adds nothing. */
	length = did_block(payload, 0x22U, &type_vii, 1U);
	did_edid(bytes, 0x30U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "version 3: %u", test_edid.timing_count);
	did_edid(bytes, 0x00U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "version 0: %u", test_edid.timing_count);
	did_edid(bytes, 0xf0U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "version 15: %u", test_edid.timing_count);
	length = did_block(payload, 0x23U, &type_vii, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "other tag: %u", test_edid.timing_count);
	index = did_find(1920U, 1080U, 60000U);
	check(index == -1, "other tag: not found");
}

/* Timings and sections the walk does not add. */
static void
test_displayid_refused(void)
{
	static const struct test_did good = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did interlaced = { 148500U, 0x10U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did no_back = { 148500U, 0x00U, 1920U, 88U, 44U, 0U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did no_v_back = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 0U, 0U };
	static const struct test_did narrow = { 148500U, 0x00U, 15U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did short_frame = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 15U, 4U, 5U, 36U, 0U };
	static const struct test_did no_clock = { 1U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did small = { 148500U, 0x00U, 16U, 1U, 1U, 1U, 16U, 1U, 1U, 1U, 0U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct test_did list[2];
	uint32_t length;
	int error;

	/* The good timing is read, so each refusal below is the one change. */
	length = did_block(payload, 0x22U, &good, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "refused: control %u", test_edid.timing_count);

	/* An interlaced timing. */
	length = did_block(payload, 0x22U, &interlaced, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U && test_edid.has_preferred == 0U, "interlaced: %u", test_edid.timing_count);

	/* A blank that the porch and sync fill up, or overrun (no back porch), in the line and in the frame. */
	length = did_block(payload, 0x22U, &no_back, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "no back porch: %u", test_edid.timing_count);
	length = did_block(payload, 0x22U, &no_v_back, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "no frame back porch: %u", test_edid.timing_count);

	/* A blank shorter than the porch and sync: the stored blank of 101 pixels, then of 6 lines. */
	length = did_block(payload, 0x22U, &good, 1U);
	payload[3U + 6U] = 100U;
	payload[3U + 7U] = 0U;
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "short blank: %u", test_edid.timing_count);
	length = did_block(payload, 0x22U, &good, 1U);
	payload[3U + 14U] = 5U;
	payload[3U + 15U] = 0U;
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "short frame blank: %u", test_edid.timing_count);

	/* An active area of 15 in the line or the frame; 16 is read. */
	length = did_block(payload, 0x22U, &narrow, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "15 wide: %u", test_edid.timing_count);
	length = did_block(payload, 0x22U, &short_frame, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "15 high: %u", test_edid.timing_count);
	length = did_block(payload, 0x22U, &small, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].h_active == 16U && test_edid.timings[0].v_active == 16U, "16x16: %u", test_edid.timing_count);

	/* A clock of 1 kHz has no refresh to name. */
	length = did_block(payload, 0x22U, &no_clock, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "no refresh: %u", test_edid.timing_count);

	/* An interlaced timing does not become the preferred one either, and a good one after it is added. */
	list[0] = interlaced;
	list[0].options = 0x90U;
	list[1] = good;
	list[1].options = 0x80U;
	length = did_block(payload, 0x22U, list, 2U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.has_preferred == 1U && test_edid.preferred.h_active == 1920U, "interlaced mark: %u", test_edid.has_preferred);

	/* A wrong section checksum (the byte after the payload), and a wrong payload byte under it. */
	length = did_block(payload, 0x22U, &good, 1U);
	did_edid(bytes, 0x20U, payload, length);
	bytes[GPU_EDID_BLOCK_BYTES + 5U + length] ^= 1U;
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "section sum: %u", test_edid.timing_count);
	did_edid(bytes, 0x20U, payload, length);
	bytes[GPU_EDID_BLOCK_BYTES + 5U + 3U + 4U] ^= 1U;
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "section payload byte: %u", test_edid.timing_count);

	/* A section sum that is off by 128 is as wrong as one off by 1. */
	did_edid(bytes, 0x20U, payload, length);
	bytes[GPU_EDID_BLOCK_BYTES + 5U + length] ^= 0x80U;
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "section sum off by 128: %u", test_edid.timing_count);

	/* A wrong extension checksum drops the whole block, section and all. */
	did_edid(bytes, 0x20U, payload, length);
	bytes[255] ^= 1U;
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U && test_edid.bad_blocks == 1U, "block sum: %u", test_edid.timing_count);

	/* A block with another tag is not a DisplayID block, whatever it holds. */
	did_edid(bytes, 0x20U, payload, length);
	bytes[128] = 0x02U;
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "other block tag: %u", test_edid.timing_count);

	/* A section whose checksum would sit at byte 127 is not read (its sum cannot be 0 with the block tag 0x70). */
	did_edid(bytes, 0x20U, payload, length);
	bytes[130] = 122U;
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "checksum at 127: %u", test_edid.timing_count);

	/* A section whose checksum byte is the next block's first byte (position 128) is not read even when the sum works out. */
	build_base(bytes, "DID", 0x0d1dU, 0U);
	bytes[126] = 2U;
	build_sum(bytes);
	length = did_block(payload, 0x22U, &good, 1U);
	did_extension(bytes + GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	bytes[GPU_EDID_BLOCK_BYTES + 2U] = 123U;
	bytes[GPU_EDID_BLOCK_BYTES + 5U + length] = 0U;
	memset(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0, GPU_EDID_BLOCK_BYTES);
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	bytes[2U * GPU_EDID_BLOCK_BYTES] = section_balance(bytes + GPU_EDID_BLOCK_BYTES, 128U);
	build_sum(bytes + 2U * GPU_EDID_BLOCK_BYTES);
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 0U && test_edid.blocks == 3U, "checksum at 128: %u", test_edid.timing_count);

	/* A section whose checksum byte lies past its block, in the next one, is not read even when the sum works out. */
	build_base(bytes, "DID", 0x0d1dU, 0U);
	bytes[126] = 2U;
	build_sum(bytes);
	length = did_block(payload, 0x22U, &good, 1U);
	did_extension(bytes + GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	bytes[GPU_EDID_BLOCK_BYTES + 2U] = 200U;
	bytes[GPU_EDID_BLOCK_BYTES + 5U + length] = 0U;
	memset(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0, GPU_EDID_BLOCK_BYTES);
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	bytes[2U * GPU_EDID_BLOCK_BYTES + 77U] = section_balance(bytes + GPU_EDID_BLOCK_BYTES, 205U);
	build_sum(bytes + 2U * GPU_EDID_BLOCK_BYTES);
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 0U && test_edid.blocks == 3U, "checksum past the block: %u", test_edid.timing_count);
}

/* The data block walk: a block past its section, a length not a multiple of 20, a padding that leaves bytes over. */
static void
test_displayid_walk(void)
{
	static const struct test_did first = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did second = { 74250U, 0x00U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 0U };
	static const struct test_did third = { 594000U, 0x00U, 3840U, 176U, 88U, 296U, 2160U, 8U, 10U, 72U, 0U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct test_did list[2];
	uint32_t length;
	uint32_t index;

	/* A second data block longer than what is left: the first one stands, the second and its timings are not read. */
	length = did_block(payload, 0x22U, &first, 1U);
	list[0] = second;
	list[1] = third;
	did_block(payload + length, 0x22U, list, 2U);
	payload[length + 2U] = 100U;
	did_edid(bytes, 0x20U, payload, length + 3U + 40U);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].h_active == 1920U, "past the section: %u timings", test_edid.timing_count);

	/* A data block that fits the section by one byte is read, and by one byte too long is not. */
	length = did_block(payload, 0x22U, &first, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "exact fit: %u", test_edid.timing_count);
	did_edid(bytes, 0x20U, payload, length - 1U);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "one byte short: %u", test_edid.timing_count);

	/* The same with a checksum byte of 0, which would read as the timing's last byte: the block is still short. */
	did_edid(bytes, 0x20U, payload, length - 1U);
	bytes[GPU_EDID_BLOCK_BYTES + 3U] = 0U;
	bytes[GPU_EDID_BLOCK_BYTES + 5U + length - 1U] = 0U;
	bytes[GPU_EDID_BLOCK_BYTES + 3U] = section_balance(bytes + GPU_EDID_BLOCK_BYTES, 5U + length - 1U);
	build_sum(bytes + GPU_EDID_BLOCK_BYTES);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "one byte short, checksum 0: %u", test_edid.timing_count);

	/* A timing block of 30 bytes adds none of its timings; the next block's are added. */
	memset(payload, 0, sizeof(payload));
	length = did_block(payload, 0x22U, &first, 1U);
	payload[2] = 30U;
	length = 3U + 30U;
	length += did_block(payload + length, 0x22U, &second, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].h_active == 1280U, "30 bytes: %u timings", test_edid.timing_count);

	/* A length of 40 reads two timings, and of 0 none. */
	list[0] = first;
	list[1] = second;
	length = did_block(payload, 0x22U, list, 2U);
	length += did_block(payload + length, 0x22U, list, 0U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 2U, "40 and 0 bytes: %u", test_edid.timing_count);

	/* Blocks of other tags are stepped over by their length. */
	memset(payload, 0, sizeof(payload));
	payload[0] = 0x20U;
	payload[2] = 12U;
	length = 3U + 12U;
	length += did_block(payload + length, 0x22U, &third, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U && test_edid.timings[0].h_active == 3840U, "other block first: %u", test_edid.timing_count);

	/* Padding after the timings: whole empty blocks, then one or two bytes that make no block header. */
	for (index = 0U; index < 9U; index++) {
		length = did_block(payload, 0x22U, &first, 1U);
		memset(payload + length, 0, 8U);
		did_edid(bytes, 0x20U, payload, length + index);
		check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "padding of %u bytes: %u", index, test_edid.timing_count);
	}

	/* Padding before the timings is empty blocks of length 0 (one tag 0, 3 bytes each) and the timings after are read. */
	memset(payload, 0, sizeof(payload));
	length = 9U;
	length += did_block(payload + length, 0x22U, &first, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "padding first: %u", test_edid.timing_count);

	/* A section of no payload adds nothing, and reads nothing past its checksum byte. */
	did_edid(bytes, 0x20U, payload, 0U);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 0U, "empty section: %u", test_edid.timing_count);

	/* A payload of 121 bytes puts the checksum at byte 126, the last place it can be; the block before it is read. */
	memset(payload, 0, sizeof(payload));
	length = did_block(payload, 0x22U, &first, 1U);
	did_edid(bytes, 0x20U, payload, 121U);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "checksum at 126: %u", test_edid.timing_count);
}

/* Repeats and a full list. */
static void
test_displayid_full(void)
{
	static const struct test_did first = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did second = { 74250U, 0x00U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 0U };
	static const struct test_did big = { 594000U, 0x80U, 3840U, 176U, 88U, 296U, 2160U, 8U, 10U, 72U, 0U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct test_did list[3];
	uint32_t added;
	uint32_t length;
	uint32_t index;
	int error;

	/* The same timing twice in one block, and again in a second block, is one timing. */
	list[0] = first;
	list[1] = first;
	length = did_block(payload, 0x22U, list, 2U);
	length += did_block(payload + length, 0x22U, &first, 1U);
	did_edid(bytes, 0x20U, payload, length);
	check(did_decode(bytes) == 0 && test_edid.timing_count == 1U, "repeats: %u", test_edid.timing_count);

	/* A decode with 63 timings kept: one more is added, the next is dropped, and the dropped preferred one is still the preferred. */
	memset(&test_edid, 0, sizeof(test_edid));
	test_edid.blocks = 1U;
	for (index = 0U; index < 63U; index++) {
		test_edid.timings[index].pixel_khz = 25000U + index;
		test_edid.timings[index].h_active = 640U;
		test_edid.timings[index].h_front = 16U;
		test_edid.timings[index].h_sync = 96U;
		test_edid.timings[index].h_back = 48U;
		test_edid.timings[index].v_active = 480U;
		test_edid.timings[index].v_front = 10U;
		test_edid.timings[index].v_sync = 2U;
		test_edid.timings[index].v_back = 33U;
		test_edid.timings[index].source = GPU_DISPLAY_TIMING_STANDARD;
		test_edid.timings[index].refresh_mhz = 60000U;
	}
	test_edid.timing_count = 63U;
	list[0] = first;
	list[1] = big;
	list[2] = second;
	length = did_block(payload, 0x22U, list, 3U);
	did_edid(bytes, 0x20U, payload, length);
	added = 99U;
	error = gpu_edid_displayid(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid, &added);
	check(error == 0 && added == 1U && test_edid.timing_count == 64U, "full: %d, %u added, %u kept", error, added, test_edid.timing_count);
	check(test_edid.timings[63].h_active == 1920U, "full: the first fit");
	check(test_edid.has_preferred == 1U && test_edid.preferred.h_active == 3840U, "full: preferred though dropped (%u)", test_edid.preferred.h_active);

	/* A full list takes nothing more. */
	added = 99U;
	error = gpu_edid_displayid(bytes, 2U * GPU_EDID_BLOCK_BYTES, &test_edid, &added);
	check(error == 0 && added == 0U && test_edid.timing_count == 64U, "full again: %d, %u added", error, added);
}

/* The refusals of gpu_edid_displayid(). */
static void
test_displayid_invalid(void)
{
	static const struct test_did first = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static struct gpu_edid copy;
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	uint32_t added;
	uint32_t length;
	int error;

	/* A decode of an EDID with a DisplayID block, and its copy to compare with. */
	length = did_block(payload, 0x22U, &first, 1U);
	did_edid(bytes, 0x20U, payload, length);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 0U && test_edid.blocks == 1U, "invalid: base only %d", error);
	memcpy(&copy, &test_edid, sizeof(copy));

	/* A missing argument, or a short buffer: EINVAL, nothing added, the decode as it was. */
	added = 99U;
	error = gpu_edid_displayid(NULL, 256U, &test_edid, &added);
	check(error == EINVAL && added == 0U && memcmp(&copy, &test_edid, sizeof(copy)) == 0, "NULL bytes: %d", error);
	added = 99U;
	error = gpu_edid_displayid(bytes, 256U, NULL, &added);
	check(error == EINVAL && added == 0U, "NULL edid: %d", error);
	error = gpu_edid_displayid(bytes, 256U, &test_edid, NULL);
	check(error == EINVAL && memcmp(&copy, &test_edid, sizeof(copy)) == 0, "NULL added: %d", error);
	added = 99U;
	error = gpu_edid_displayid(bytes, 127U, &test_edid, &added);
	check(error == EINVAL && added == 0U && memcmp(&copy, &test_edid, sizeof(copy)) == 0, "length 127: %d", error);
	added = 99U;
	error = gpu_edid_displayid(bytes, 0U, &test_edid, &added);
	check(error == EINVAL && added == 0U, "length 0: %d", error);

	/* An edid that holds no decode is refused, with nothing written. */
	memset(&test_edid, 0, sizeof(test_edid));
	memset(&copy, 0, sizeof(copy));
	added = 99U;
	error = gpu_edid_displayid(bytes, 256U, &test_edid, &added);
	check(error == EINVAL && added == 0U && memcmp(&copy, &test_edid, sizeof(copy)) == 0, "no decode: %d", error);

	/* A decode of the base block alone takes the timing from a later call on the whole bytes. */
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	added = 99U;
	error = gpu_edid_displayid(bytes, 256U, &test_edid, &added);
	check(error == 0 && added == 1U && test_edid.timing_count == 1U, "later call: %d, %u added", error, added);

	/* A length of exactly one block reads no extension. */
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	added = 99U;
	error = gpu_edid_displayid(bytes, GPU_EDID_BLOCK_BYTES, &test_edid, &added);
	check(error == 0 && added == 0U && test_edid.timing_count == 0U, "one block: %d, %u added", error, added);

	/* A buffer that ends inside the extension reads only its whole blocks. */
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	added = 99U;
	error = gpu_edid_displayid(bytes, 255U, &test_edid, &added);
	check(error == 0 && added == 0U, "partial block: %d, %u added", error, added);
}

/* More extensions counted than given or kept, and the count that limits the walk. */
static void
test_displayid_counts(void)
{
	static const struct test_did first = { 148500U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did second = { 74250U, 0x00U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 0U };
	static const struct test_did third = { 594000U, 0x00U, 3840U, 176U, 88U, 296U, 2160U, 8U, 10U, 72U, 0U };
	static const struct test_did fourth = { 297000U, 0x00U, 2560U, 48U, 32U, 80U, 1440U, 3U, 5U, 33U, 0U };
	uint8_t bytes[5U * GPU_EDID_BLOCK_BYTES];
	uint8_t payload[128];
	uint32_t length;
	uint32_t index;
	int error;

	/* Four blocks follow the base block and each holds one timing, but the decode keeps three extensions. */
	build_base(bytes, "CNT", 0x0c07U, 0U);
	bytes[126] = 4U;
	build_sum(bytes);
	length = did_block(payload, 0x22U, &first, 1U);
	did_extension(bytes + 1U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	length = did_block(payload, 0x22U, &second, 1U);
	did_extension(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	length = did_block(payload, 0x22U, &third, 1U);
	did_extension(bytes + 3U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	length = did_block(payload, 0x22U, &fourth, 1U);
	did_extension(bytes + 4U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	error = gpu_edid_decode(bytes, 5U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 3U, "four extensions: %u timings", test_edid.timing_count);
	check(did_find(1920U, 1080U, 60000U) == 0 && did_find(1280U, 720U, 60000U) == 1 && did_find(3840U, 2160U, 60000U) == 2, "four extensions: order");

	/* A count of 4 with bytes for two extensions reads those two. */
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 2U, "bytes for two: %u", test_edid.timing_count);

	/* A count of 1 reads the first block only, though the bytes hold more. */
	bytes[126] = 1U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, 5U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 1U && did_find(1920U, 1080U, 60000U) == 0, "count of one: %u", test_edid.timing_count);

	/* A count of 0 reads none. */
	bytes[126] = 0U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, 5U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 0U, "count of none: %u", test_edid.timing_count);

	/* A count of 255 is held to the bytes and the blocks the decode keeps. */
	bytes[126] = 255U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, 5U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 3U, "count of 255: %u", test_edid.timing_count);

	/* A bad block in the middle drops only its own timing. */
	bytes[126] = 3U;
	build_sum(bytes);
	bytes[2U * GPU_EDID_BLOCK_BYTES + 127U] ^= 1U;
	error = gpu_edid_decode(bytes, 4U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == 2U && test_edid.bad_blocks == 1U && did_find(1280U, 720U, 60000U) == -1, "bad middle block: %u", test_edid.timing_count);

	/* A CTA-861 block between: the DisplayID timings come after the CTA ones in the list. */
	build_base(bytes, "CNT", 0x0c07U, 0U);
	bytes[126] = 2U;
	build_sum(bytes);
	build_cta(bytes + 1U * GPU_EDID_BLOCK_BYTES, (const uint8_t *)"\x10", 1U, 0U, 0U, NULL);
	length = did_block(payload, 0x22U, &fourth, 1U);
	did_extension(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	index = test_edid.timing_count;
	check(error == 0 && index == 2U && test_edid.timings[0].source == GPU_DISPLAY_TIMING_CTA_FORMAT && test_edid.timings[1].source == GPU_DISPLAY_TIMING_DISPLAYID,
	    "after the CTA block: %u timings", index);
}

/* A damaged DisplayID section leaves the rest of the decode as it was. */
static void
test_displayid_damaged(void)
{
	static const struct test_did first = { 148500U, 0x80U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static struct gpu_edid plain;
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	uint32_t length;
	int error;

	/* The television without the extra block. */
	build_tv(bytes);
	error = gpu_edid_decode(bytes, 2U * GPU_EDID_BLOCK_BYTES, &plain);
	check(error == 0 && plain.timing_count > 1U, "damaged: television %d", error);

	/* The same with a DisplayID block whose section sum is wrong, as a third block. */
	bytes[126] = 2U;
	build_sum(bytes);
	length = did_block(payload, 0x22U, &first, 1U);
	did_extension(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	bytes[2U * GPU_EDID_BLOCK_BYTES + 5U + length] ^= 1U;
	build_sum(bytes + 2U * GPU_EDID_BLOCK_BYTES);
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.blocks == 3U && test_edid.timing_count == plain.timing_count, "damaged section: %d, %u timings", error, test_edid.timing_count);
	check(test_edid.preferred.h_active == plain.preferred.h_active && test_edid.hdmi == plain.hdmi && test_edid.hdmi_tmds_max_khz == plain.hdmi_tmds_max_khz, "damaged section: base results");

	/* With a good section the same timings come first and the DisplayID one is last. */
	did_extension(bytes + 2U * GPU_EDID_BLOCK_BYTES, 0x20U, payload, length);
	error = gpu_edid_decode(bytes, 3U * GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.timing_count == plain.timing_count + 1U && test_edid.timings[plain.timing_count].source == GPU_DISPLAY_TIMING_DISPLAYID,
	    "good section: %u timings", test_edid.timing_count);
	check(memcmp(test_edid.timings, plain.timings, plain.timing_count * sizeof(plain.timings[0])) == 0, "good section: the others as they were");
}

/* The mode list: a DisplayID timing is the sink's own, held to no range but to the link and the controller. */
static void
test_displayid_modes(void)
{
	static const struct test_did fast = { 297000U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	static const struct test_did slow = { 24750U, 0x00U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 0U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint8_t payload[128];
	struct gpu_display_timing standard;
	struct test_did same;
	struct gpu_link_caps caps;
	uint32_t length;
	int error;

	/* A sink of 30 to 60 Hz (30 to 100 kHz, 150 MHz) with a DisplayID timing of 120 Hz, 135 kHz and 297 MHz: all out of range, and listed. */
	length = did_block(payload, 0x22U, &fast, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_range(bytes + 54U, 30U, 60U, 30U, 100U, 15U);
	build_sum(bytes);
	error = did_decode(bytes);
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 1U && test_list.modes[0].refresh_mhz == 120000U, "range: %u modes", test_list.count);

	/* The same timing named as a standard timing, which the range holds to, is not listed (the first naming keeps its source). */
	error = gpu_display_timing_monitor(1280U, 1024U, 75U, &standard);
	check(error == 0, "range: standard 1280x1024@75 %d", error);
	same.clock = standard.pixel_khz;
	same.options = 0U;
	same.h_active = standard.h_active;
	same.h_front = standard.h_front;
	same.h_sync = standard.h_sync;
	same.h_back = standard.h_back;
	same.v_active = standard.v_active;
	same.v_front = standard.v_front;
	same.v_sync = standard.v_sync;
	same.v_back = standard.v_back;
	same.polarity = 0U;
	if ((standard.flags & GPU_DISPLAY_TIMING_H_POSITIVE) != 0U)
		same.polarity |= 1U;
	if ((standard.flags & GPU_DISPLAY_TIMING_V_POSITIVE) != 0U)
		same.polarity |= 2U;
	length = did_block(payload, 0x22U, &same, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_range(bytes + 54U, 30U, 60U, 30U, 100U, 15U);
	build_standard(bytes, 0U, 1280U, 2U, 75U);
	build_sum(bytes);
	error = did_decode(bytes);
	check(error == 0 && test_edid.timing_count == 1U && test_edid.timings[0].source == GPU_DISPLAY_TIMING_STANDARD, "range: standard first, %u timings", test_edid.timing_count);
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_list.count == 0U, "range: the standard timing falls to the range (%d)", error);

	/* Without the standard timing the DisplayID one is listed. */
	did_edid(bytes, 0x20U, payload, length);
	build_range(bytes + 54U, 30U, 60U, 30U, 100U, 15U);
	build_sum(bytes);
	error = did_decode(bytes);
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == 0 && test_list.count == 1U && test_list.modes[0].h_active == 1280U && test_list.modes[0].v_active == 1024U, "range: DisplayID 1280x1024 (%u modes)", test_list.count);

	/* The link's limit still drops it: a DVI output of 165 MHz does not take 297 MHz. */
	length = did_block(payload, 0x22U, &fast, 1U);
	did_edid(bytes, 0x20U, payload, length);
	build_range(bytes + 54U, 30U, 60U, 30U, 100U, 15U);
	build_sum(bytes);
	error = did_decode(bytes);
	caps_set(&caps, GPU_LINK_DVI, 165000U, 0U, 0U);
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_list.count == 0U, "link: 297 MHz on DVI (%d)", error);

	/* And so does the controller's pixel clock. */
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	caps.pixel_max_khz = 250000U;
	error = gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_list.count == 0U, "controller: 297 MHz over 250 (%d)", error);

	/* A timing of 10 Hz is below the lowest refresh whatever its source. */
	length = did_block(payload, 0x22U, &slow, 1U);
	did_edid(bytes, 0x20U, payload, length);
	error = did_decode(bytes);
	caps_set(&caps, GPU_LINK_VIRTUAL, 0U, 0U, 0U);
	error |= gpu_modes_build(&test_edid, &caps, NULL, NULL, &test_list);
	check(error == ENOENT && test_edid.timing_count == 1U && test_edid.timings[0].refresh_mhz == 10000U, "slow: %u mHz", test_edid.timings[0].refresh_mhz);
	check(test_list.count == 0U, "slow: not listed (%u)", test_list.count);
}

/* The range descriptor's extra fields and the 255 offsets that only an EDID 1.4 has. */
static void
test_displayid_range(void)
{
	static const uint8_t bits[4] = { 0x01U, 0x02U, 0x04U, 0x08U };
	uint8_t bytes[TEST_EDID_BYTES];
	uint32_t expect[4];
	uint32_t index;
	int error;

	/* The panel's range holds limits only (byte 10 is 0x01), and the feature byte of its 1.4 EDID says continuous. */
	memcpy(bytes, gpu_test_x9_edid, sizeof(gpu_test_x9_edid));
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.range_limits_only == 1U && test_edid.continuous == 1U, "range fields: %u %u", test_edid.range_limits_only, test_edid.continuous);

	/* Another timing support byte (default GTF 0x00, secondary GTF 0x02, CVT 0x04) is not limits only. */
	bytes[82] = 0x00U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.range_limits_only == 0U && test_edid.continuous == 1U && test_edid.has_range == 1U, "default GTF: %u", test_edid.range_limits_only);
	bytes[82] = 0x02U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.range_limits_only == 0U, "secondary GTF: %u", test_edid.range_limits_only);
	bytes[82] = 0x04U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.range_limits_only == 0U, "CVT: %u", test_edid.range_limits_only);
	bytes[82] = 0x03U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.range_limits_only == 0U, "timing support 3: %u", test_edid.range_limits_only);
	bytes[82] = 0x01U;

	/* Continuous frequency off in the feature byte. */
	bytes[24] &= 0xfeU;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.continuous == 0U && test_edid.range_limits_only == 1U, "not continuous: %u", test_edid.continuous);
	bytes[24] |= 0x01U;

	/* An EDID 1.3 with the bit set is not continuous (the bit means nothing before 1.4), and its limits are still limits only. */
	bytes[19] = 3U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.revision == 3U && test_edid.continuous == 0U && test_edid.range_limits_only == 1U, "1.3: %u %u", test_edid.continuous, test_edid.range_limits_only);
	bytes[19] = 4U;

	/* The offsets: in 1.4 each flag adds 255 to its own rate; in 1.3 nothing is added. */
	for (index = 0U; index < 4U; index++) {
		/* The four rates as the descriptor gives them, the flagged one 255 higher. */
		expect[0] = 30U;
		expect[1] = 120U;
		expect[2] = 230U;
		expect[3] = 230U;
		expect[index] += 255U;
		bytes[76] = bits[index];
		build_sum(bytes);
		error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
		check(error == 0 && test_edid.v_min_hz == expect[0] && test_edid.v_max_hz == expect[1] &&
		    test_edid.h_min_khz == expect[2] && test_edid.h_max_khz == expect[3],
		    "offset bit %u: %u %u %u %u", index, test_edid.v_min_hz, test_edid.v_max_hz, test_edid.h_min_khz, test_edid.h_max_khz);
	}
	bytes[76] = 0x0fU;
	bytes[19] = 3U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, sizeof(gpu_test_x9_edid), &test_edid);
	check(error == 0 && test_edid.v_min_hz == 30U && test_edid.v_max_hz == 120U && test_edid.h_min_khz == 230U && test_edid.h_max_khz == 230U,
	    "1.3 offsets: %u %u %u %u", test_edid.v_min_hz, test_edid.v_max_hz, test_edid.h_min_khz, test_edid.h_max_khz);

	/* Without a range descriptor neither field is set, though the feature byte is. */
	build_plug(bytes);
	bytes[24] |= 0x01U;
	build_sum(bytes);
	error = gpu_edid_decode(bytes, GPU_EDID_BLOCK_BYTES, &test_edid);
	check(error == 0 && test_edid.has_range == 0U && test_edid.range_limits_only == 0U && test_edid.continuous == 0U, "no range: %u %u", test_edid.range_limits_only, test_edid.continuous);
}

/* The DisplayID decode, case by case. */
static void
test_displayid(void)
{
	test_displayid_x9();
	test_displayid_preferred();
	test_displayid_types();
	test_displayid_refused();
	test_displayid_walk();
	test_displayid_full();
	test_displayid_invalid();
	test_displayid_counts();
	test_displayid_damaged();
	test_displayid_modes();
	test_displayid_range();
}
