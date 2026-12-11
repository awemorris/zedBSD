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
 * minimal ADS bytes; and the classification of the start status.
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
static void test_ads(void);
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
	test_ads();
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
