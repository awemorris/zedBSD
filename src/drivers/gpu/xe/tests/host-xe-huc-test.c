/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's HuC interface: the parse of a HuC file's
 * headers (a synthetic CPD file with its manifest and CSS entry, a bare
 * CSS file, and broken files: a short directory, a missing entry, an entry
 * past the end, a CSS header that overruns the file) and the WOPCM split
 * with the HuC's room.  With file names after the options it prints, for
 * each real HuC file, what the parse found, one line a file, so the
 * caller can compare it with an independent reading:
 *
 *   NAME cpd CSS_OFFSET CODE_BYTES RSA_BYTES MAJOR.MINOR.PATCH
 *
 * Build and run from the top of the tree (plan/ws295/tests/run-xe-huc-test.sh
 * does both and compares the layout with Linux's headers):
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-huc-test.c \
 *       src/drivers/gpu/xe/guc-abi.c -o build/tmp/host-xe-huc-test
 *   build/tmp/host-xe-huc-test [HuC file...]
 */

#include "guc-abi.h"

#include <uapi/errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The synthetic CPD file: the header, three entries, a manifest, then the CSS header, 2 KiB of code and a 384-byte key. */
#define TEST_ENTRIES		3U
#define TEST_MANIFEST		0x100U
#define TEST_CSS		0x400U
#define TEST_CODE_BYTES		2048U
#define TEST_KEY_BYTES		384U
#define TEST_FILE_BYTES		(TEST_CSS + XE_CSS_HEADER_BYTES + TEST_CODE_BYTES + TEST_KEY_BYTES)

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);
static void put32(uint8_t *bytes, size_t offset, uint32_t value);
static void make_css(uint8_t *css, uint32_t code_bytes, uint32_t key_bytes, uint32_t version);
static void make_entry(uint8_t *file, unsigned index, const char *name, uint32_t offset);
static void make_cpd(uint8_t *file);
static void test_cpd(void);
static void test_bare(void);
static void test_broken(void);
static void test_wopcm(void);
static void test_wopcm_mtl(void);
static int print_real(const char *path);

/* Runs every check, prints the real files' parses, and reports PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	int index;

	/* The synthetic files and the split. */
	test_cpd();
	test_bare();
	test_broken();
	test_wopcm();
	test_wopcm_mtl();

	/* The real files given. */
	for (index = 1; index < argc; index++) {
		if (print_real(argv[index]) != 0)
			failures++;
	}

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("FAIL %u check(s)\n", failures);
		return 1;
	}

	printf("PASS host-xe-huc-test\n");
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

/* Writes a CSS header that describes its code and key, with a release version. */
static void
make_css(
	uint8_t *css,
	uint32_t code_bytes,
	uint32_t key_bytes,
	uint32_t version)
{
	/* The header's size is the fixed header plus the key's three parts, in words. */
	put32(css, XE_CSS_KEY_WORDS, key_bytes / 4U);
	put32(css, XE_CSS_MODULUS_WORDS, key_bytes / 4U);
	put32(css, XE_CSS_EXPONENT_WORDS, 1U);
	put32(css, XE_CSS_HEADER_WORDS, XE_CSS_HEADER_BYTES / 4U + key_bytes / 4U * 2U + 1U);

	/* The module is the header and the code. */
	put32(css, XE_CSS_MODULE_WORDS, XE_CSS_HEADER_BYTES / 4U + key_bytes / 4U * 2U + 1U + code_bytes / 4U);
	put32(css, XE_CSS_RELEASE_VERSION, version);
}

/* Writes one directory entry: its name and its offset. */
static void
make_entry(
	uint8_t *file,
	unsigned index,
	const char *name,
	uint32_t offset)
{
	uint8_t *entry;

	/* The entries follow the 20-byte header. */
	entry = file + XE_CPD_HEADER_BYTES + (size_t)index * XE_CPD_ENTRY_BYTES;
	memset(entry, 0, XE_CPD_ENTRY_BYTES);
	memcpy(entry, name, strlen(name));
	put32(entry, XE_CPD_ENTRY_OFFSET, offset);
}

/* Builds the synthetic CPD file: a decoy entry, the manifest (release 9.4.21) and the CSS entry. */
static void
make_cpd(
	uint8_t *file)
{
	memset(file, 0, TEST_FILE_BYTES);

	/* The header: marker, entries, header length. */
	put32(file, 0U, XE_CPD_MARKER);
	put32(file, XE_CPD_ENTRY_COUNT, TEST_ENTRIES);
	file[XE_CPD_HEADER_LENGTH] = XE_CPD_HEADER_BYTES;

	/* A decoy whose name starts like the CSS entry's, the manifest, the CSS entry (the offset's high bits are flags). */
	make_entry(file, 0U, "huc_fw.met", 0x80U);
	make_entry(file, 1U, XE_CPD_HUC_MANIFEST, TEST_MANIFEST);
	make_entry(file, 2U, XE_CPD_HUC_CSS, TEST_CSS | 0x02000000U);

	/* The manifest's version: major 9, minor 4, hotfix 21. */
	put32(file, TEST_MANIFEST + XE_CPD_MANIFEST_VERSION, 9U | (4U << 16));
	put32(file, TEST_MANIFEST + XE_CPD_MANIFEST_VERSION + 4U, 21U | (77U << 16));

	/* The CSS header of the code. */
	make_css(file + TEST_CSS, TEST_CODE_BYTES, TEST_KEY_BYTES, 0x00010203U);
}

/* A CPD file: the manifest's release, the CSS entry's place, the code and the key. */
static void
test_cpd(void)
{
	static uint8_t file[TEST_FILE_BYTES];
	struct xe_huc_image_info info;
	int error;

	make_cpd(file);
	memset(&info, 0xa5, sizeof(info));
	error = drv_xe_huc_image_parse(file, sizeof(file), &info);
	check(error == 0, "CPD: the file parses");
	check(info.cpd == 1U, "CPD: the layout is named");
	check(info.major == 9U && info.minor == 4U && info.patch == 21U, "CPD: the manifest's release");
	check(info.css_offset == TEST_CSS, "CPD: the CSS entry's offset without its flag bits");
	check(info.code_bytes == TEST_CODE_BYTES, "CPD: the code's size");
	check(info.rsa_bytes == TEST_KEY_BYTES, "CPD: the key's size");
}

/* A bare CSS file: versioned by its header. */
static void
test_bare(void)
{
	static uint8_t file[XE_CSS_HEADER_BYTES + TEST_CODE_BYTES + TEST_KEY_BYTES];
	struct xe_huc_image_info info;
	int error;

	memset(file, 0, sizeof(file));
	make_css(file, TEST_CODE_BYTES, TEST_KEY_BYTES, 0x00080102U);
	error = drv_xe_huc_image_parse(file, sizeof(file), &info);
	check(error == 0, "bare: the file parses");
	check(info.cpd == 0U && info.css_offset == 0U, "bare: no directory, the header at the start");
	check(info.major == 8U && info.minor == 1U && info.patch == 2U, "bare: the header's release");
	check(info.code_bytes == TEST_CODE_BYTES && info.rsa_bytes == TEST_KEY_BYTES, "bare: the sizes");

	/* One byte short of the key. */
	error = drv_xe_huc_image_parse(file, sizeof(file) - 1U, &info);
	check(error == EINVAL, "bare: a file one byte short of its key is refused");
}

/* Broken CPD files are refused. */
static void
test_broken(void)
{
	static uint8_t file[TEST_FILE_BYTES];
	struct xe_huc_image_info info;

	/* A directory that runs past the file. */
	make_cpd(file);
	put32(file, XE_CPD_ENTRY_COUNT, 0x10000000U);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: a directory past the end");

	/* A header length shorter than the header. */
	make_cpd(file);
	file[XE_CPD_HEADER_LENGTH] = 8U;
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: a short header length");

	/* No manifest. */
	make_cpd(file);
	make_entry(file, 1U, "HUCP.mam", TEST_MANIFEST);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: no manifest");

	/* No CSS entry (only the decoy that starts like it). */
	make_cpd(file);
	make_entry(file, 2U, "huc_fx", TEST_CSS);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: no CSS entry");

	/* A manifest past the end. */
	make_cpd(file);
	make_entry(file, 1U, XE_CPD_HUC_MANIFEST, TEST_FILE_BYTES - 16U);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: a manifest past the end");

	/* A CSS entry at the end. */
	make_cpd(file);
	make_entry(file, 2U, XE_CPD_HUC_CSS, TEST_FILE_BYTES);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: a CSS entry at the end");

	/* Code that overruns the file. */
	make_cpd(file);
	make_css(file + TEST_CSS, TEST_CODE_BYTES * 2U, TEST_KEY_BYTES, 0U);
	check(drv_xe_huc_image_parse(file, sizeof(file), &info) == EINVAL, "broken: code past the end");
}

/*
 * The WOPCM split with the HuC: the GuC above the HuC and its 16 KiB on a
 * 16 KiB boundary, the check refusing a GuC base below the HuC's room.
 * The expected bases follow Linux 6.18.67 xe_wopcm.c (xe_wopcm_init()).
 */
static void
test_wopcm(void)
{
	uint32_t base;
	uint32_t bytes;
	uint32_t guc_upload;
	uint32_t huc_upload;
	int error;

	/* LNL's 8 MiB, a GuC of 340 KiB and a HuC of 600 KiB. */
	guc_upload = 340U * 1024U;
	huc_upload = 600U * 1024U + 100U;
	error = drv_xe_wopcm_partition(8U * 1024U * 1024U, guc_upload, huc_upload, &base, &bytes);
	check(error == 0, "WOPCM: the HuC and the GuC fit 8 MiB");
	check(base == ((huc_upload + 16U * 1024U + 16U * 1024U - 1U) & ~(16U * 1024U - 1U)), "WOPCM: the GuC above the HuC and its margin, aligned");
	check(base + bytes <= 8U * 1024U * 1024U - 36U * 1024U, "WOPCM: the GuC ends before the end part");
	check(drv_xe_wopcm_check(8U * 1024U * 1024U, base, bytes, guc_upload, huc_upload) == 0, "WOPCM: the split passes its check");

	/* A split without the HuC leaves it no room. */
	error = drv_xe_wopcm_partition(8U * 1024U * 1024U, guc_upload, 0U, &base, &bytes);
	check(error == 0, "WOPCM: the GuC alone fits");
	check(drv_xe_wopcm_check(8U * 1024U * 1024U, base, bytes, guc_upload, huc_upload) == E2BIG, "WOPCM: a split without the HuC has no room for it");
	check(drv_xe_wopcm_check(8U * 1024U * 1024U, base, bytes, guc_upload, 0U) == 0, "WOPCM: the GuC fits it alone");

	/* MTL's 4 MiB cannot take a HuC of 4 MiB. */
	error = drv_xe_wopcm_partition(4U * 1024U * 1024U, guc_upload, 4U * 1024U * 1024U, &base, &bytes);
	check(error == E2BIG, "WOPCM: a HuC as large as the WOPCM does not fit");
}

/*
 * MTL's 4 MiB WOPCM with the real sizes of its firmware (a GuC upload of
 * 128 + 319808 bytes, a HuC upload of 128 + 558656 bytes), and the check
 * of a split found locked against the largest WOPCM.  The expected values
 * follow Linux 7.2 xe_wopcm.c lines 254 to 266: the GuC's base is
 * align16K(558784 + 16K) = 0x90000, its size (4 MiB - 36 KiB - 0x90000)
 * rounded down to 4 KiB = 0x367000, and it needs 319936 + 16K + 8K = 344512
 * bytes, which fits.
 */
static void
test_wopcm_mtl(void)
{
	const uint32_t mib = 1024U * 1024U;
	const uint32_t guc_upload = 319936U;
	const uint32_t huc_upload = 558784U;
	uint32_t base;
	uint32_t bytes;

	/* The split of 4 MiB. */
	check(drv_xe_wopcm_partition(4U * mib, guc_upload, huc_upload, &base, &bytes) == 0, "MTL WOPCM: the HuC and the GuC fit 4 MiB");
	check(base == 0x90000U, "MTL WOPCM: the GuC's base");
	check(bytes == 0x367000U, "MTL WOPCM: the GuC's size");
	check(drv_xe_wopcm_check(4U * mib, 0x90000U, 0x367000U, guc_upload, huc_upload) == 0, "MTL WOPCM: the split passes its check");

	/* A base 16 KiB lower leaves the HuC no room: 558784 + 16 KiB = 575168 > 0x8c000 = 573440. */
	check(drv_xe_wopcm_check(4U * mib, 0x8c000U, 0x367000U, guc_upload, huc_upload) == E2BIG, "MTL WOPCM: a base below the HuC's room");

	/* A split of 8 MiB, locked by an earlier system: base 0x90000, size 8 MiB - 36 KiB - 0x90000 = 0x767000. */
	check(XE_WOPCM_LOCKED_MAX_BYTES == 8U * mib, "MTL WOPCM: the largest WOPCM is 8 MiB");
	check(drv_xe_wopcm_check(XE_WOPCM_LOCKED_MAX_BYTES, 0x90000U, 0x767000U, guc_upload, huc_upload) == 0, "MTL WOPCM: a locked 8 MiB split passes the largest WOPCM's check");
	check(drv_xe_wopcm_check(4U * mib, 0x90000U, 0x767000U, guc_upload, huc_upload) == E2BIG, "MTL WOPCM: a locked 8 MiB split fails the 4 MiB check");

	/* The 4 MiB split is also inside the largest WOPCM. */
	check(drv_xe_wopcm_check(XE_WOPCM_LOCKED_MAX_BYTES, 0x90000U, 0x367000U, guc_upload, huc_upload) == 0, "MTL WOPCM: the 4 MiB split passes the largest WOPCM's check");
}

/* Parses a real HuC file and prints what it found. */
static int
print_real(
	const char *path)
{
	struct xe_huc_image_info info;
	const char *name;
	uint8_t *data;
	FILE *file;
	long size;
	int error;

	/* Reads the whole file. */
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL: %s cannot be opened\n", path);
		return 1;
	}
	fseek(file, 0L, SEEK_END);
	size = ftell(file);
	fseek(file, 0L, SEEK_SET);
	data = malloc((size_t)size);
	if (data == NULL || fread(data, 1U, (size_t)size, file) != (size_t)size) {
		fclose(file);
		free(data);
		printf("FAIL: %s cannot be read\n", path);
		return 1;
	}
	fclose(file);

	/* Parses it. */
	error = drv_xe_huc_image_parse(data, (size_t)size, &info);
	free(data);
	if (error != 0) {
		printf("FAIL: %s does not parse: %d\n", path, error);
		return 1;
	}

	/*
	 * One line: the name, the layout and what the headers say.  The MTL
	 * file's values were read separately from its headers: the CSS at
	 * 0x5c0, 558656 bytes of code, a 384-byte key, version 8.5.4.
	 */
	name = strrchr(path, '/');
	name = name != NULL ? name + 1 : path;
	if (strcmp(name, "mtl_huc_gsc.bin") == 0) {
		check(info.cpd == 1U, "mtl_huc_gsc.bin: a CPD file");
		check(info.css_offset == 0x5c0U, "mtl_huc_gsc.bin: the CSS offset");
		check(info.code_bytes == 558656U, "mtl_huc_gsc.bin: the code's size");
		check(info.rsa_bytes == 384U, "mtl_huc_gsc.bin: the key's size");
		check(info.major == 8U && info.minor == 5U && info.patch == 4U, "mtl_huc_gsc.bin: the version");
	}
	printf("%s %u %u %u %u %u.%u.%u\n",
	    name,
	    info.cpd,
	    (unsigned)info.css_offset,
	    (unsigned)info.code_bytes,
	    (unsigned)info.rsa_bytes,
	    info.major,
	    info.minor,
	    info.patch);
	return 0;
}
