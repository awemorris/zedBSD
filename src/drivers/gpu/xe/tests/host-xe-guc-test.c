/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's GuC interface: the image header parse on
 * synthetic images and, when a directory of the real files is given, on
 * lnl_guc_70.bin and mtl_guc_70.bin; the WOPCM split and its check; the
 * minimal ADS bytes; the ADS layout, the sorting of engines into the GuC's
 * classes and the full ADS bytes; the command transport's ring writes and
 * reads (wrap, full ring, overwritten head or tail, a message longer than
 * what was written) and the taking apart of its messages; and the
 * classification of the start status.
 *
 * Build and run from the top of the tree (plan/ws295/tests/run-xe-guc-abi-test.sh
 * does both and also checks the ADS layout against Linux's headers):
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-guc-test.c \
 *       src/drivers/gpu/xe/guc-abi.c -o build/tmp/host-xe-guc-test
 *   build/tmp/host-xe-guc-test [directory of the GuC files]
 */

#include "guc-abi.h"
#include "platform.h"

#include <uapi/errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A synthetic image: the header, 1 KiB of code and a 384-byte key. */
#define TEST_CODE_BYTES		1024U
#define TEST_KEY_BYTES		384U
#define TEST_IMAGE_BYTES	(XE_CSS_HEADER_BYTES + TEST_CODE_BYTES + TEST_KEY_BYTES)

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);
static void put32(uint8_t *bytes, size_t offset, uint32_t value);
static uint32_t get32(const uint8_t *bytes, size_t offset);
static void make_image(uint8_t *image, uint32_t version);
static void test_parse(void);
static void test_real_image(const char *directory, const char *name);
static void test_wopcm(void);
static void test_hwconfig(void);
static void test_ads(void);
static void test_layout(void);
static void test_engine_masks(void);
static void test_full_ads(void);
static void test_xelpg_workarounds(void);
static void test_ring(void);
static void test_messages(void);
static void test_status(void);

/* Runs every check and reports PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	/* Each group of checks; the real images only when their directory is given. */
	test_parse();
	if (argc > 1) {
		test_real_image(argv[1], "lnl_guc_70.bin");
		test_real_image(argv[1], "mtl_guc_70.bin");
	}
	test_wopcm();
	test_hwconfig();
	test_ads();
	test_layout();
	test_engine_masks();
	test_full_ads();
	test_xelpg_workarounds();
	test_ring();
	test_messages();
	test_status();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("FAIL %u check(s)\n", failures);
		return 1;
	}

	printf("PASS host-xe-guc-test\n");
	return 0;
}

/* Counts and names a failed check. */
static void
check(
	int condition,
	const char *what)
{
	/* A passed check says nothing. */
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", what);
}

/* Stores a little-endian word. */
static void
put32(
	uint8_t *bytes,
	size_t offset,
	uint32_t value)
{
	/* The bytes, lowest first. */
	bytes[offset] = (uint8_t)value;
	bytes[offset + 1U] = (uint8_t)(value >> 8);
	bytes[offset + 2U] = (uint8_t)(value >> 16);
	bytes[offset + 3U] = (uint8_t)(value >> 24);
}

/* Reads a little-endian word. */
static uint32_t
get32(
	const uint8_t *bytes,
	size_t offset)
{
	/* The bytes, lowest first. */
	return (uint32_t)bytes[offset] |
	       ((uint32_t)bytes[offset + 1U] << 8) |
	       ((uint32_t)bytes[offset + 2U] << 16) |
	       ((uint32_t)bytes[offset + 3U] << 24);
}

/* Builds a synthetic image whose header describes its code and key, with a release version. */
static void
make_image(
	uint8_t *image,
	uint32_t version)
{
	/* The header's size is the fixed header plus the key's three parts, in words. */
	memset(image, 0, TEST_IMAGE_BYTES);
	put32(image, XE_CSS_KEY_WORDS, TEST_KEY_BYTES / 4U);
	put32(image, XE_CSS_MODULUS_WORDS, TEST_KEY_BYTES / 4U);
	put32(image, XE_CSS_EXPONENT_WORDS, 1U);
	put32(image, XE_CSS_HEADER_WORDS, XE_CSS_HEADER_BYTES / 4U + TEST_KEY_BYTES / 4U * 2U + 1U);
	put32(image, XE_CSS_MODULE_WORDS, get32(image, XE_CSS_HEADER_WORDS) + TEST_CODE_BYTES / 4U);

	/* The versions, the private data and a debug build. */
	put32(image, XE_CSS_RELEASE_VERSION, version);
	put32(image, XE_CSS_SUBMISSION_VERSION, (1U << 16) | (26U << 8) | 0U);
	put32(image, XE_CSS_PRIVATE_DATA_BYTES, 0x10000U);
	put32(image, XE_CSS_KERNEL_INFO, 2U << XE_CSS_BUILD_TYPE_SHIFT);
}

/* Checks the parse on synthetic images. */
static void
test_parse(void)
{
	static uint8_t image[TEST_IMAGE_BYTES];
	struct xe_guc_image_info info;

	/* A consistent 70.60.0 image. */
	make_image(image, (70U << 16) | (60U << 8));
	check(drv_xe_guc_image_parse(image, sizeof(image), &info) == 0, "parse: a consistent image");
	check(info.major == 70U && info.minor == 60U && info.patch == 0U, "parse: the release");
	check(info.interface_major == 1U && info.interface_minor == 26U, "parse: the interface");
	check(info.code_bytes == TEST_CODE_BYTES && info.rsa_bytes == TEST_KEY_BYTES, "parse: code and key sizes");
	check(info.private_data_bytes == 0x10000U && info.build_type == 2U, "parse: private data and build type");

	/* Too short for its header, its code or its key. */
	check(drv_xe_guc_image_parse(image, XE_CSS_HEADER_BYTES - 1U, &info) == EINVAL, "parse: shorter than a header");
	check(drv_xe_guc_image_parse(image, TEST_IMAGE_BYTES - 1U, &info) == EINVAL, "parse: the key cut short");

	/* A header size that does not match the fixed header. */
	put32(image, XE_CSS_HEADER_WORDS, get32(image, XE_CSS_HEADER_WORDS) + 1U);
	check(drv_xe_guc_image_parse(image, sizeof(image), &info) == EINVAL, "parse: a wrong header size");

	/* Releases older than 70.29.2, and another major. */
	make_image(image, (70U << 16) | (29U << 8) | 1U);
	check(drv_xe_guc_image_parse(image, sizeof(image), &info) == ENOTSUP, "parse: 70.29.1 is too old");
	make_image(image, (70U << 16) | (29U << 8) | 2U);
	check(drv_xe_guc_image_parse(image, sizeof(image), &info) == 0, "parse: 70.29.2 is the oldest");
	make_image(image, (71U << 16));
	check(drv_xe_guc_image_parse(image, sizeof(image), &info) == ENOTSUP, "parse: major 71 is unknown");
}

/* Parses a real GuC file's header (reading its version header only). */
static void
test_real_image(
	const char *directory,
	const char *name)
{
	char path[512];
	struct xe_guc_image_info info;
	uint32_t base;
	uint32_t guc_bytes;
	uint8_t *image;
	long bytes;
	FILE *file;
	int error;

	/* Reads the file whole; a missing one is reported, not failed. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("NOTE: %s not found; its header is not checked\n", path);
		return;
	}

	fseek(file, 0L, SEEK_END);
	bytes = ftell(file);
	fseek(file, 0L, SEEK_SET);
	image = malloc((size_t)bytes);
	if (image == NULL || fread(image, 1U, (size_t)bytes, file) != (size_t)bytes) {
		fclose(file);
		free(image);
		check(0, "real image: read");
		return;
	}
	fclose(file);

	/* The header describes the file, and the release is 70.x at or past the families' minimum. */
	error = drv_xe_guc_image_parse(image, (size_t)bytes, &info);
	check(error == 0, "real image: the header parses");
	check(info.major == 70U && info.minor >= 44U, "real image: release 70.44 or later");
	check((uint64_t)XE_CSS_HEADER_BYTES + info.code_bytes + info.rsa_bytes <= (uint64_t)bytes, "real image: code and key inside the file");
	printf("  %s: %ld bytes, release %u.%u.%u, interface %u.%u.%u, code %u, key %u, private data %u, build type %u\n",
	       name,
	       bytes,
	       info.major,
	       info.minor,
	       info.patch,
	       info.interface_major,
	       info.interface_minor,
	       info.interface_patch,
	       (unsigned)info.code_bytes,
	       (unsigned)info.rsa_bytes,
	       (unsigned)info.private_data_bytes,
	       info.build_type);

	/* The GuC fits the smaller, Meteor Lake WOPCM without a HuC. */
	check(drv_xe_wopcm_partition(4U << 20, XE_CSS_HEADER_BYTES + info.code_bytes, 0U, &base, &guc_bytes) == 0,
	      "real image: the GuC fits 4 MiB of WOPCM");
	free(image);
}

/* Checks the WOPCM split and its check. */
static void
test_wopcm(void)
{
	uint32_t base;
	uint32_t bytes;

	/* 8 MiB without a HuC: the GuC at 16 KiB, up to the 36 KiB end part. */
	check(drv_xe_wopcm_partition(8U << 20, 400U * 1024U, 0U, &base, &bytes) == 0, "wopcm: 8 MiB splits");
	check(base == 16U * 1024U, "wopcm: the GuC at 16 KiB");
	check(bytes == ((8U << 20) - 36U * 1024U - 16U * 1024U), "wopcm: the GuC takes the rest");

	/* With a 500 KiB HuC the GuC moves up to the aligned 528 KiB. */
	check(drv_xe_wopcm_partition(4U << 20, 400U * 1024U, 500U * 1024U, &base, &bytes) == 0, "wopcm: 4 MiB with a HuC");
	check(base == 528U * 1024U && (base % (16U * 1024U)) == 0U, "wopcm: the GuC above the HuC, aligned");

	/* A GuC too big for what is left, and a HuC larger than the locked base allows. */
	check(drv_xe_wopcm_partition(1U << 20, 1000U * 1024U, 0U, &base, &bytes) == E2BIG, "wopcm: a GuC that does not fit");
	check(drv_xe_wopcm_check(8U << 20, 16U * 1024U, 4U << 20, 400U * 1024U, 100U * 1024U) == E2BIG, "wopcm: no room below for the HuC");
	check(drv_xe_wopcm_check(8U << 20, 2U << 20, 6U << 20, 400U * 1024U, 0U) == E2BIG, "wopcm: a part past the end");
	check(drv_xe_wopcm_check(8U << 20, 2U << 20, 4U << 20, 400U * 1024U, 0U) == 0, "wopcm: a locked split that fits");
}

/* Checks the walk of the hardware configuration table: key, length in words, values. */
static void
test_hwconfig(void)
{
	static const uint32_t table[] = {
		1U, 1U, 4U,
		68U, 0U,
		12U, 3U, 7U, 8U, 9U,
		68U, 2U, 1024U, 5U,
		70U, 1U, 3U,
	};
	static const uint32_t cut[] = {
		1U, 1U, 4U,
		68U, 9U, 1024U,
	};
	uint32_t value;

	/* The first entry of a key with a value; an entry of no value is passed over. */
	value = 0U;
	check(drv_xe_hwconfig_find(table, sizeof(table), 68U, &value) == 0, "hwconfig: the URB key is found");
	check(value == 1024U, "hwconfig: the URB key's first value");
	check(drv_xe_hwconfig_find(table, sizeof(table), 12U, &value) == 0 && value == 7U, "hwconfig: an entry of three values");
	check(drv_xe_hwconfig_find(table, sizeof(table), 70U, &value) == 0 && value == 3U, "hwconfig: the last entry");

	/* A key the table does not hold, an entry that runs past the end, and an empty table. */
	check(drv_xe_hwconfig_find(table, sizeof(table), 99U, &value) == ENOENT, "hwconfig: a missing key");
	check(drv_xe_hwconfig_find(cut, sizeof(cut), 68U, &value) == EINVAL, "hwconfig: an entry past the end");
	check(drv_xe_hwconfig_find(table, 0U, 68U, &value) == ENOENT, "hwconfig: an empty table");
	check(drv_xe_hwconfig_find(table, 6U, 1U, &value) == ENOENT, "hwconfig: a table shorter than a key and a length");
}

/* Checks the minimal ADS bytes. */
static void
test_ads(void)
{
	static uint8_t blob[XE_ADS_FIXED_BYTES + 64U];
	unsigned index;
	int unmapped;

	/* Fills the blob with garbage first: the build must clear it. */
	memset(blob, 0xa5, sizeof(blob));
	drv_xe_ads_build_minimal(blob, sizeof(blob), 0x00900000U, 0x6000U, 8U);

	/* The addresses of the policies, the system information and the private data. */
	check(get32(blob, XE_ADS_POLICIES_ADDRESS) == 0x00900000U + XE_ADS_POLICIES, "ads: the policies' address");
	check(get32(blob, XE_ADS_SYSTEM_INFO_ADDRESS) == 0x00900000U + XE_ADS_SYSTEM_INFO, "ads: the system information's address");
	check(get32(blob, XE_ADS_PRIVATE_DATA_ADDRESS) == 0x00906000U, "ads: the private data's address");

	/* The policies. */
	check(get32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_PROMOTE_TIME) == 500000U, "ads: the promote time");
	check(get32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_WORK_ITEMS) == 15U, "ads: the work items");
	check(get32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_VALID) == 1U, "ads: the policies are valid");

	/* No engine: every mapping entry unmapped, every enabled mask zero, no golden context. */
	unmapped = 1;
	for (index = 0U; index < XE_ADS_CLASSES * XE_ADS_INSTANCES; index++) {
		if (blob[XE_ADS_SYSTEM_INFO + index] != XE_ADS_UNMAPPED)
			unmapped = 0;
	}
	check(unmapped, "ads: every engine unmapped");
	check(get32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_ENGINE_MASKS) == 0U, "ads: no render engine");
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS) == 0U, "ads: no golden context");
	check(get32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_DOORBELLS) == 8U, "ads: the doorbells");
	check(blob[XE_ADS_FIXED_BYTES + 63U] == 0U, "ads: the whole blob is cleared");
}

/* Checks where the ADS's parts go for Lunar Lake's primary GT and image. */
static void
test_layout(void)
{
	struct xe_ads_layout layout;

	/* Seven engines and the 8 MiB and 4 KiB of private data lnl_guc_70.bin asks for. */
	check(drv_xe_ads_layout(7U, 8392704U, &layout) == 0, "layout: lays out");
	check(layout.register_lists == XE_ADS_FIXED_BYTES, "layout: the register lists after the fixed part");
	check(layout.golden == 28672U, "layout: the golden contexts on the page after seven engines' lists");
	check(layout.workarounds == 28672U + 64U * 4096U, "layout: the workarounds after the golden room");
	check(layout.capture == layout.workarounds + 4096U, "layout: the capture lists on the next page");
	check(layout.private_data == layout.capture + 4096U, "layout: the private data on the next page");
	check(layout.bytes == layout.private_data + 8392704U, "layout: the object ends with the private data");

	/* A private data that would take the object past 4 GiB. */
	check(drv_xe_ads_layout(7U, 0xfffff000U, &layout) == E2BIG, "layout: past 4 GiB");
}

/* Checks the sorting of the engines of platform.h into the GuC's classes. */
static void
test_engine_masks(void)
{
	uint32_t masks[XE_ADS_CLASSES];
	uint64_t engines;
	unsigned count;

	/* Xe2_LPG: the render engine, copy engines 0 and 8, four compute engines. */
	engines = XE_ENGINE_BIT(XE_ENGINE_RENDER0) | XE_ENGINE_BIT(XE_ENGINE_COPY0) | XE_ENGINE_BIT(XE_ENGINE_COPY8);
	engines |= XE_ENGINE_BIT(XE_ENGINE_COMPUTE0) | XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 3U);
	count = drv_xe_ads_engine_masks(engines, masks);
	check(count == 5U, "engines: five sorted");
	check(masks[XE_GUC_CLASS_RENDER] == 0x1U, "engines: render instance 0");
	check(masks[XE_GUC_CLASS_COPY] == 0x101U, "engines: copy instances 0 and 8");
	check(masks[XE_GUC_CLASS_COMPUTE] == 0x9U, "engines: compute instances 0 and 3");
	check(masks[XE_GUC_CLASS_VIDEO] == 0U && masks[XE_GUC_CLASS_SECURITY] == 0U, "engines: no media engine");

	/* Xe2_LPM with video decoders 0 and 2, an enhancement engine and the security engine. */
	engines = XE_ENGINE_BIT(XE_ENGINE_VIDEO0) | XE_ENGINE_BIT(XE_ENGINE_VIDEO0 + 2U);
	engines |= XE_ENGINE_BIT(XE_ENGINE_ENHANCE0) | XE_ENGINE_BIT(XE_ENGINE_SECURITY0);
	count = drv_xe_ads_engine_masks(engines, masks);
	check(count == 4U, "engines: four media engines sorted");
	check(masks[XE_GUC_CLASS_VIDEO] == 0x5U, "engines: video instances 0 and 2");
	check(masks[XE_GUC_CLASS_ENHANCE] == 0x1U, "engines: enhancement instance 0");
	check(masks[XE_GUC_CLASS_SECURITY] == 0x1U, "engines: the security engine");
	check(masks[XE_GUC_CLASS_RENDER] == 0U, "engines: no render engine");
}

/* Checks the full ADS bytes. */
static void
test_full_ads(void)
{
	static const struct xe_guc_workaround workarounds[] = {
		{ 0x9005U, 0U, 0U, { 0U, 0U } },
		{ 0x9008U, 0U, 1U, { 0xc40U, 0U } },
		{ 0x900bU, (70U << 16) | (44U << 8), 0U, { 0U, 0U } },
		{ 0x900cU, (70U << 16) | (47U << 8), 2U, { 0U, 0xfU } }
	};
	static struct xe_guc_workaround many[600];
	struct xe_ads_layout layout;
	uint8_t *blob;
	struct xe_ads_config config;
	uint32_t ads;
	uint32_t null_list;
	unsigned owner;
	unsigned index;
	int error;

	/* A small layout: two engines, two pages of private data. */
	check(drv_xe_ads_layout(2U, 8192U, &layout) == 0, "full: lays out");

	/* A blob of the layout's size and a little more, to see nothing is written past it. */
	blob = malloc(layout.bytes + 256U);
	if (blob == NULL) {
		check(0, "full: memory for the blob");
		return;
	}

	/* Render instance 0, copy instances 0 and 8, compute instances 1 and 3; release 70.44.0. */
	memset(&config, 0, sizeof(config));
	config.engine_masks[XE_GUC_CLASS_RENDER] = 0x1U;
	config.engine_masks[XE_GUC_CLASS_COPY] = 0x101U;
	config.engine_masks[XE_GUC_CLASS_COMPUTE] = 0xaU;
	config.doorbells = 4U;
	config.release = (70U << 16) | (44U << 8);
	config.workarounds = workarounds;
	config.workaround_count = sizeof(workarounds) / sizeof(workarounds[0]);

	/* Builds over garbage. */
	ads = 0x00a00000U;
	memset(blob, 0xa5, layout.bytes + 256U);
	error = drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config);
	check(error == 0, "full: builds");

	/* The masks, and the logical instances in the order of the physical ones. */
	check(get32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_ENGINE_MASKS + XE_GUC_CLASS_COPY * 4U) == 0x101U, "full: the copy mask");
	check(get32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_ENGINE_MASKS + XE_GUC_CLASS_COMPUTE * 4U) == 0xaU, "full: the compute mask");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_RENDER * 32U] == 0U, "full: render logical 0 is physical 0");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_COPY * 32U] == 0U, "full: copy logical 0 is physical 0");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_COPY * 32U + 1U] == 8U, "full: copy logical 1 is physical 8");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_COPY * 32U + 2U] == XE_ADS_UNMAPPED, "full: copy logical 2 unmapped");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_COMPUTE * 32U] == 1U, "full: compute logical 0 is physical 1");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_COMPUTE * 32U + 1U] == 3U, "full: compute logical 1 is physical 3");
	check(blob[XE_ADS_SYSTEM_INFO + XE_GUC_CLASS_VIDEO * 32U] == XE_ADS_UNMAPPED, "full: no video engine mapped");
	check(get32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_DOORBELLS) == 4U, "full: the doorbells");

	/* The parts' addresses; no golden context, no register list. */
	check(get32(blob, XE_ADS_POLICIES_ADDRESS) == ads + XE_ADS_POLICIES, "full: the policies' address");
	check(get32(blob, XE_ADS_SYSTEM_INFO_ADDRESS) == ads + XE_ADS_SYSTEM_INFO, "full: the system information's address");
	check(get32(blob, XE_ADS_PRIVATE_DATA_ADDRESS) == ads + layout.private_data, "full: the private data's address");
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS) == 0U && get32(blob, XE_ADS_ENGINE_STATE_SIZES) == 0U, "full: no golden context");
	check(get32(blob, XE_ADS_REGISTER_LISTS) == 0U && get32(blob, XE_ADS_REGISTER_LISTS + 4U) == 0U, "full: no register list");
	check(get32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_VALID) == 1U, "full: the policies are valid");

	/* The workarounds 70.44.0 knows: two without data and one with, the 70.47.0 one left out. */
	check(get32(blob, XE_ADS_WORKAROUNDS_LOW) == ads + layout.workarounds, "full: the workaround list's address");
	check(get32(blob, XE_ADS_WORKAROUNDS_HIGH) == 0U, "full: the workaround list's high address");
	check(get32(blob, XE_ADS_WORKAROUNDS_SIZE) == 16U, "full: the workaround list's size");
	check(get32(blob, layout.workarounds) == 0x90050000U, "full: the first workaround's key and length");
	check(get32(blob, layout.workarounds + 4U) == 0x90080001U, "full: the second workaround's key and length");
	check(get32(blob, layout.workarounds + 8U) == 0xc40U, "full: the second workaround's data");
	check(get32(blob, layout.workarounds + 12U) == 0x900b0000U, "full: the third workaround's key and length");
	check(get32(blob, layout.workarounds + 16U) == 0U, "full: nothing after the list");

	/* Every capture list of both owners and the five capture classes, and the global ones, is the empty one. */
	null_list = ads + layout.capture;
	for (owner = 0U; owner < 2U; owner++) {
		for (index = 0U; index < 5U; index++) {
			check(get32(blob, XE_ADS_CAPTURE_CLASS + (owner * 16U + index) * 4U) == null_list, "full: a class capture list");
			check(get32(blob, XE_ADS_CAPTURE_INSTANCE + (owner * 16U + index) * 4U) == null_list, "full: an instance capture list");
		}

		check(get32(blob, XE_ADS_CAPTURE_CLASS + (owner * 16U + 5U) * 4U) == 0U, "full: no capture class past the five");
		check(get32(blob, XE_ADS_CAPTURE_GLOBAL + owner * 4U) == null_list, "full: the global capture list");
	}
	check(get32(blob, layout.capture) == 0U && get32(blob, layout.capture + 12U) == 0U, "full: the empty capture list is zero");
	check(blob[layout.bytes - 1U] == 0U, "full: the whole blob is cleared");
	check(blob[layout.bytes] == 0xa5U, "full: nothing past the blob is written");

	/* No workaround the release knows: no list is given. */
	config.release = (70U << 16) | (29U << 8) | 2U;
	config.workaround_count = 0U;
	check(drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config) == 0, "full: builds without workarounds");
	check(get32(blob, XE_ADS_WORKAROUNDS_LOW) == 0U && get32(blob, XE_ADS_WORKAROUNDS_SIZE) == 0U, "full: no workaround list");

	/* Workarounds that overflow their page, and a blob shorter than the layout. */
	for (index = 0U; index < 600U; index++) {
		many[index].key = 0x9005U;
		many[index].words = 2U;
	}
	config.workarounds = many;
	config.workaround_count = 600U;
	check(drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config) == E2BIG, "full: too many workarounds");
	config.workaround_count = 0U;
	check(drv_xe_ads_build_full(blob, layout.bytes - 1U, ads, &layout, &config) == EINVAL, "full: a blob too short");
	free(blob);
}

/* Checks the workarounds of Xe_LPG's list for the releases around 70.44.0. */
static void
test_xelpg_workarounds(void)
{
	static const struct xe_guc_workaround workarounds[] = {
		{ XE_GUC_WA_BLOCK_INTERRUPTS_MGSR, 0U, 0U, { 0U, 0U } },
		{ XE_GUC_WA_STACK_RESET_SWITCH, 0x00462c00U, 0U, { 0U, 0U } }
	};
	static const uint32_t releases[3] = { 0x00463500U, 0x00462800U, 0x00462c00U };
	static const uint32_t sizes[3] = { 8U, 4U, 8U };
	static const char *const names[3] = {
		"xelpg: 70.53.0 keeps both",
		"xelpg: 70.40.0 drops the second",
		"xelpg: 70.44.0 keeps both"
	};
	struct xe_ads_layout layout;
	struct xe_ads_config config;
	uint8_t *blob;
	unsigned index;

	/* The names, from the control register's bit 22 and the key 0x9002. */
	check(XE_GUC_WA_TSC_CHECK_ON_RC6 == (1U << 22), "xelpg: the timestamp counter check is bit 22");
	check(XE_GUC_WA_BLOCK_INTERRUPTS_MGSR == 0x9002U, "xelpg: the key blocking interrupts");
	check((XE_GUC_WA_TSC_CHECK_ON_RC6 & XE_GUC_WA_DUAL_QUEUE) == 0U, "xelpg: the control bits are apart");

	/* Render, copy and compute instance 0. */
	check(drv_xe_ads_layout(3U, 8192U, &layout) == 0, "xelpg: lays out");
	blob = malloc(layout.bytes);
	if (blob == NULL) {
		check(0, "xelpg: memory for the blob");
		return;
	}

	memset(&config, 0, sizeof(config));
	config.engine_masks[XE_GUC_CLASS_RENDER] = 0x1U;
	config.engine_masks[XE_GUC_CLASS_COPY] = 0x1U;
	config.engine_masks[XE_GUC_CLASS_COMPUTE] = 0x1U;
	config.doorbells = 4U;
	config.workarounds = workarounds;
	config.workaround_count = 2U;

	/* Key and length words, with a word per key: the second goes from 70.44.0 on. */
	for (index = 0U; index < 3U; index++) {
		config.release = releases[index];
		check(drv_xe_ads_build_full(blob, layout.bytes, 0x00a00000U, &layout, &config) == 0, "xelpg: builds");
		check(get32(blob, XE_ADS_WORKAROUNDS_SIZE) == sizes[index], names[index]);
		check(get32(blob, layout.workarounds) == 0x90020000U, "xelpg: the first key and length");
		check(get32(blob, layout.workarounds + 4U) == (sizes[index] == 8U ? 0x900b0000U : 0U), "xelpg: the second key and length, or nothing");
		if (sizes[index] == 8U)
			check(get32(blob, layout.workarounds + 8U) == 0U, "xelpg: nothing after the list");
	}
	free(blob);
}

/* Checks the ring writes and reads. */
static void
test_ring(void)
{
	uint32_t ring[16];
	uint32_t message[XE_CT_MESSAGE_WORDS];
	uint32_t got[XE_CT_MESSAGE_WORDS];
	uint32_t head;
	uint32_t tail;
	uint32_t words;
	unsigned index;

	/* A three-word message into an empty ring of 16 words, and back out. */
	memset(ring, 0xee, sizeof(ring));
	message[0] = drv_xe_ct_header(5U, 2U);
	message[1] = 0x11111111U;
	message[2] = 0x22222222U;
	head = 0U;
	tail = 0U;
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 3U) == 0, "ring: a write");
	check(tail == 3U, "ring: the tail moves past it");
	check(drv_xe_ct_ring_read(ring, 16U, &head, tail, got, &words) == 0 && words == 3U, "ring: a read");
	check(head == 3U && got[0] == message[0] && got[2] == 0x22222222U, "ring: the same message back");
	check(drv_xe_ct_ring_read(ring, 16U, &head, tail, got, &words) == 0 && words == 0U, "ring: then empty");

	/* At word 14 a three-word message would pass the end: the end is filled with empty messages. */
	head = 14U;
	tail = 14U;
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 3U) == EAGAIN, "ring: a wrap asks to write again");
	check(tail == 0U && ring[14] == 0U && ring[15] == 0U, "ring: the end filled with empty messages");
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 3U) == 0 && tail == 3U, "ring: the message at the start");

	/* The ring keeps one word free: 15 words fill it. */
	head = 0U;
	tail = 0U;
	for (index = 0U; index < 15U; index++)
		message[index] = index;
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 16U) == ENOSPC, "ring: 16 words do not fit 16");
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 15U) == 0 && tail == 15U, "ring: 15 words fill it");
	check(drv_xe_ct_ring_write(ring, 16U, head, &tail, message, 1U) == ENOSPC, "ring: a full ring");

	/* A head or tail outside the ring, and an empty message. */
	tail = 0U;
	check(drv_xe_ct_ring_write(ring, 16U, 16U, &tail, message, 1U) == EPROTO, "ring: a head outside");
	tail = 16U;
	check(drv_xe_ct_ring_write(ring, 16U, 0U, &tail, message, 1U) == EPROTO, "ring: a tail outside");
	tail = 0U;
	check(drv_xe_ct_ring_write(ring, 16U, 0U, &tail, message, 0U) == EINVAL, "ring: an empty message");
	head = 0U;
	check(drv_xe_ct_ring_read(ring, 16U, &head, 16U, got, &words) == EPROTO, "ring: a read with the tail outside");

	/* A message the GuC wrapped past the end is gathered in order. */
	ring[14] = drv_xe_ct_header(7U, 3U);
	ring[15] = 0xaU;
	ring[0] = 0xbU;
	ring[1] = 0xcU;
	head = 14U;
	check(drv_xe_ct_ring_read(ring, 16U, &head, 2U, got, &words) == 0 && words == 4U, "ring: a wrapped message");
	check(got[1] == 0xaU && got[2] == 0xbU && got[3] == 0xcU && head == 2U, "ring: its words in order");

	/* A header saying more words than the sender wrote. */
	ring[4] = drv_xe_ct_header(1U, 9U);
	head = 4U;
	check(drv_xe_ct_ring_read(ring, 16U, &head, 8U, got, &words) == EPROTO, "ring: a message longer than written");
	check(head == 4U, "ring: the head stays");
}

/* Checks the taking apart of the GuC's messages. */
static void
test_messages(void)
{
	struct xe_ct_message parsed;
	uint32_t message[4];

	/* The header word: fence, register format, length. */
	check(drv_xe_ct_header(0x8123U, 3U) == 0x81230003U, "message: a header");

	/* A success with data and one more word. */
	message[0] = drv_xe_ct_header(0x12U, 2U);
	message[1] = XE_HXG_FROM_GUC | (7U << 28) | 0x1234U;
	message[2] = 0x55U;
	check(drv_xe_ct_parse(message, 3U, &parsed) == 0, "message: a success parses");
	check(parsed.kind == XE_CT_REPLY && parsed.fence == 0x12U && parsed.type == XE_HXG_TYPE_SUCCESS, "message: a success reply");
	check(parsed.data == 0x1234U && parsed.payload_words == 1U && parsed.payload[0] == 0x55U, "message: its data");

	/* A failure's error and hint. */
	message[1] = XE_HXG_FROM_GUC | (6U << 28) | (0x2bcU << 16) | 0x30U;
	check(drv_xe_ct_parse(message, 2U, &parsed) == 0 && parsed.type == XE_HXG_TYPE_FAILURE, "message: a failure");
	check(parsed.error == 0x30U && parsed.hint == 0x2bcU, "message: its error and hint");

	/* Busy and retry replies. */
	message[1] = XE_HXG_FROM_GUC | (3U << 28) | 4U;
	check(drv_xe_ct_parse(message, 2U, &parsed) == 0 && parsed.type == XE_HXG_TYPE_BUSY, "message: a busy reply");
	message[1] = XE_HXG_FROM_GUC | (5U << 28);
	check(drv_xe_ct_parse(message, 2U, &parsed) == 0 && parsed.type == XE_HXG_TYPE_RETRY, "message: a retry reply");

	/* An event with its action and payload. */
	message[0] = drv_xe_ct_header(0U, 3U);
	message[1] = XE_HXG_FROM_GUC | (1U << 28) | 0x8005U;
	message[2] = 1U;
	message[3] = 2U;
	check(drv_xe_ct_parse(message, 4U, &parsed) == 0 && parsed.kind == XE_CT_EVENT, "message: an event");
	check(parsed.action == XE_GUC_EVENT_EXCEPTION && parsed.payload_words == 2U && parsed.payload[1] == 2U, "message: its action and payload");

	/* What the GuC never sends: a host message, a request, another format, a header alone. */
	message[1] = (7U << 28);
	check(drv_xe_ct_parse(message, 2U, &parsed) == EPROTO, "message: from the host");
	message[1] = XE_HXG_FROM_GUC | (0U << 28) | 0x1000U;
	check(drv_xe_ct_parse(message, 2U, &parsed) == EPROTO, "message: a request");
	message[0] = drv_xe_ct_header(0U, 1U) | (1U << 12);
	message[1] = XE_HXG_FROM_GUC | (7U << 28);
	check(drv_xe_ct_parse(message, 2U, &parsed) == EPROTO, "message: another format");
	check(drv_xe_ct_parse(message, 1U, &parsed) == EPROTO, "message: a header alone");
}

/* Checks the start status classification. */
static void
test_status(void)
{
	/* Ready, still starting, and the failures of the kernel and of the boot ROM. */
	check(drv_xe_guc_status_done(0xf0U << 8) == 1, "status: ready");
	check(drv_xe_guc_status_done((0x76U << 1)) == 0, "status: the boot ROM jumped, still starting");
	check(drv_xe_guc_status_done((0x50U << 8) | (0x76U << 1)) == 0, "status: DPC ready, still starting");
	check(drv_xe_guc_status_done(0x70U << 8) == -1, "status: an exception");
	check(drv_xe_guc_status_done(0x50U << 1) == -1, "status: the RSA check failed");
	check(drv_xe_guc_status_done(0x13U << 1) == -1, "status: no key found");
	check(drv_xe_guc_status_done(0x1U) == 0, "status: held in reset");
}
