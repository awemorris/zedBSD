/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for zbl_edid_preferred_size() in bootloader/uefi/video.c: the
 * size the UEFI loader reads from a monitor's EDID.  The main input is the
 * three-block EDID of a panel that lists its timings only in a DisplayID 2.0
 * extension (2880x1800); the others are an EDID with an ordinary detailed
 * timing and damaged or foreign variants of the DisplayID extension.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/uefi-video-edid-host-test.c bootloader/uefi/video.c \
 *     -o build/uefi-video-edid-host-test && \
 *     ./build/uefi-video-edid-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/uefi/video.h"

/* The sizes of an EDID block and of a DisplayID timing. */
#define BLOCK		128U
#define TIMING		20U

/* Where the Type VII data block starts in the panel's DisplayID section. */
#define TYPE_VII_AT	20U

/* The first timing of the Type VII block, and the second, in the extension. */
#define TIMING_1_AT	(TYPE_VII_AT + 3U)
#define TIMING_2_AT	(TIMING_1_AT + TIMING)

/* An EDID under test: the base block and up to three extensions. */
struct edid {
	uint8_t bytes[BLOCK * 4U];
	size_t size;
};

/*
 * The panel's base block.  Its first descriptor is a display descriptor,
 * not a timing, and it announces two extension blocks.
 */
static const uint8_t panel_base[BLOCK] = {
	0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x4c, 0x83, 0x06, 0x42, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x22, 0x01, 0x04, 0xb5, 0x21, 0x15, 0x78, 0x03, 0x66, 0x85, 0xae, 0x51, 0x38, 0xb9, 0x24,
	0x0a, 0x50, 0x54, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
	0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x1e, 0x78, 0xe6,
	0xe6, 0x47, 0x01, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfe, 0x00, 0x53,
	0x44, 0x43, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfc,
	0x00, 0x41, 0x54, 0x4e, 0x41, 0x35, 0x33, 0x4a, 0x42, 0x30, 0x31, 0x2d, 0x30, 0x20, 0x02, 0x28
};

/*
 * The panel's DisplayID 2.0 extension: a product identification block, a
 * Type VII block of two 2880x1800 timings (the second one marked preferred)
 * and an adaptive-sync block.
 */
static const uint8_t panel_displayid[BLOCK] = {
	0x70, 0x20, 0x79, 0x02, 0x00, 0x20, 0x00, 0x0c, 0xba, 0x41, 0x59, 0x06, 0x42, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x18, 0x00, 0x22, 0x00, 0x28, 0x00, 0xd4, 0x0a, 0x05, 0x3f, 0x0b, 0xc7, 0x00, 0x07,
	0x00, 0x1f, 0x00, 0x07, 0x07, 0x77, 0x00, 0x4f, 0x00, 0x0f, 0x00, 0x00, 0xd4, 0x0a, 0x85, 0x3f,
	0x0b, 0xc7, 0x00, 0x07, 0x00, 0x1f, 0x00, 0x07, 0x07, 0xf7, 0x07, 0xcf, 0x07, 0x0f, 0x00, 0x2b,
	0x00, 0x0c, 0x27, 0x00, 0x1e, 0x77, 0x00, 0x00, 0x27, 0x00, 0x1e, 0x3b, 0x00, 0x00, 0x2e, 0x00,
	0x06, 0x18, 0x10, 0xd0, 0x5f, 0x4c, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x90
};

/* How many checks failed. */
static int failures;

static void expect(int condition, const char *what);
static void expect_size(const struct edid *edid, int found, UINT32 width, UINT32 height, const char *what);
static void sum_fix(uint8_t *block, size_t from, size_t to, size_t at);
static void section_fix(uint8_t *block);
static void panel_make(struct edid *edid);
static void dtd_make(struct edid *edid, unsigned flags);
static void timing_make(uint8_t *timing, unsigned options, unsigned width, unsigned height);
static void test_panel(void);
static void test_base_timing(void);
static void test_checksum(void);
static void test_length(void);
static void test_tag(void);
static void test_preferred(void);
static void test_version_1(void);
static void test_every_byte(void);
static void test_bad_arguments(void);

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_panel();
	test_base_timing();
	test_checksum();
	test_length();
	test_tag();
	test_preferred();
	test_version_1();
	test_every_byte();
	test_bad_arguments();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("uefi-video-edid-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("uefi-video-edid-host-test: PASS\n");
	return EXIT_SUCCESS;
}

/*
 * Counts and prints one failed check.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Reports a failure with what was checked. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Checks what zbl_edid_preferred_size() returns for an EDID: found with the
 * size, or not found.
 */
static void
expect_size(
	const struct edid *edid,
	int found,
	UINT32 width,
	UINT32 height,
	const char *what)
{
	UINT32 got_width;
	UINT32 got_height;
	int got;

	/* Asks for the size, with sentinels that a refusal must not touch. */
	got_width = 0xdeadU;
	got_height = 0xbeefU;
	got = zbl_edid_preferred_size(edid->bytes, edid->size, &got_width, &got_height);

	/* Checks the answer. */
	expect(got == found, what);
	if (found) {
		expect(got_width == width, what);
		expect(got_height == height, what);
	} else {
		expect(got_width == 0xdeadU, what);
		expect(got_height == 0xbeefU, what);
	}
}

/*
 * Makes the bytes from..to (inclusive) plus the byte at sum to 0 modulo 256
 * by storing the byte at sum.
 */
static void
sum_fix(
	uint8_t *block,
	size_t from,
	size_t to,
	size_t at)
{
	unsigned sum;
	size_t index;

	/* Adds the bytes the checksum covers, leaving out its own place. */
	sum = 0;
	for (index = from; index <= to; index++) {
		if (index != at)
			sum += block[index];
	}

	/* Stores the byte that brings the sum to 0 modulo 256. */
	block[at] = (uint8_t)(0x100U - (sum & 0xffU));
}

/*
 * Makes a DisplayID extension block's section checksum, and the block's own,
 * right after a test changed bytes in it.
 */
static void
section_fix(
	uint8_t *block)
{
	size_t at;

	/* Fixes the section's checksum when its length fits the block. */
	at = 5U + block[2];
	if (at < 127U)
		sum_fix(block, 1U, at, at);

	/* Fixes the extension block's own checksum. */
	sum_fix(block, 0U, 126U, 127U);
}

/*
 * Builds the panel's three-block EDID: the base block, a stand-in
 * CTA-861 extension without a timing, and the DisplayID extension.
 */
static void
panel_make(
	struct edid *edid)
{
	/* Lays the blocks out one after the other. */
	memset(edid->bytes, 0, sizeof(edid->bytes));
	memcpy(edid->bytes, panel_base, BLOCK);
	memcpy(edid->bytes + (2U * BLOCK), panel_displayid, BLOCK);

	/* Makes block 1 a CTA-861 extension (tag 2, revision 3) with no timing. */
	edid->bytes[BLOCK + 0U] = 0x02U;
	edid->bytes[BLOCK + 1U] = 0x03U;
	edid->bytes[BLOCK + 2U] = 0x04U;
	sum_fix(edid->bytes + BLOCK, 0U, 126U, 127U);
	edid->size = 3U * BLOCK;
}

/*
 * Builds a one-block EDID whose first descriptor is a 1920x1080 timing with
 * the given flags byte, and a valid checksum.
 */
static void
dtd_make(
	struct edid *edid,
	unsigned flags)
{
	uint8_t *timing;

	/* Starts from the panel's base block, which has the header and version. */
	memset(edid->bytes, 0, sizeof(edid->bytes));
	memcpy(edid->bytes, panel_base, BLOCK);
	edid->bytes[126] = 0U;

	/* Writes the first descriptor as a 148.5 MHz timing of 1920x1080. */
	timing = edid->bytes + 0x36U;
	memset(timing, 0, 18U);
	timing[0] = 0x02U;
	timing[1] = 0x3aU;
	timing[2] = 0x80U;
	timing[4] = 0x70U;
	timing[5] = 0x38U;
	timing[7] = 0x40U;
	timing[17] = (uint8_t)flags;

	/* Fixes the base block's checksum. */
	sum_fix(edid->bytes, 0U, 126U, 127U);
	edid->size = BLOCK;
}

/*
 * Writes a 20-byte DisplayID detailed timing of a size with an options byte.
 */
static void
timing_make(
	uint8_t *timing,
	unsigned options,
	unsigned width,
	unsigned height)
{
	/* Clears the timing, then writes the options and the sizes minus one. */
	memset(timing, 0, TIMING);
	timing[0] = 0x10U;
	timing[3] = (uint8_t)options;
	timing[4] = (uint8_t)((width - 1U) & 0xffU);
	timing[5] = (uint8_t)((width - 1U) >> 8);
	timing[12] = (uint8_t)((height - 1U) & 0xffU);
	timing[13] = (uint8_t)((height - 1U) >> 8);
}

/*
 * The panel's own EDID gives its native size, and only when the DisplayID
 * extension is there.
 */
static void
test_panel(void)
{
	struct edid edid;

	/* Reads the 2880x1800 the DisplayID extension lists. */
	panel_make(&edid);
	expect_size(&edid, 1, 2880U, 1800U, "panel: three blocks give 2880x1800");

	/* The input data is itself consistent. */
	expect((uint8_t)(edid.bytes[2U * BLOCK + 1U] + 0U) == 0x20U, "panel: DisplayID 2.0");

	/* An EDID cut before the extension has no timing to read. */
	edid.size = 2U * BLOCK;
	expect_size(&edid, 0, 0U, 0U, "panel: DisplayID extension missing");

	/* Only the base block is no better. */
	edid.size = BLOCK;
	expect_size(&edid, 0, 0U, 0U, "panel: base block alone");

	/* A base block that announces no extension ignores the DisplayID data. */
	panel_make(&edid);
	edid.bytes[126] = 0U;
	sum_fix(edid.bytes, 0U, 126U, 127U);
	expect_size(&edid, 0, 0U, 0U, "panel: no extension announced");

	/* A base block that announces one extension reads only block 1 (no timing). */
	panel_make(&edid);
	edid.bytes[126] = 1U;
	sum_fix(edid.bytes, 0U, 126U, 127U);
	expect_size(&edid, 0, 0U, 0U, "panel: one extension announced");

	/* Extra data past the announced blocks is not read. */
	panel_make(&edid);
	edid.size = 4U * BLOCK;
	expect_size(&edid, 1, 2880U, 1800U, "panel: longer data");
}

/*
 * A base block with a detailed timing keeps being read as it was, and the
 * DisplayID extension does not override it.
 */
static void
test_base_timing(void)
{
	struct edid edid;

	/* An ordinary EDID gives its first timing's size. */
	dtd_make(&edid, 0U);
	expect_size(&edid, 1, 1920U, 1080U, "base timing: 1920x1080");

	/* An interlaced first timing is still refused. */
	dtd_make(&edid, 0x80U);
	expect_size(&edid, 0, 0U, 0U, "base timing: interlaced refused");

	/* A base block that is damaged is still refused. */
	dtd_make(&edid, 0U);
	edid.bytes[127] = (uint8_t)(edid.bytes[127] + 1U);
	expect_size(&edid, 0, 0U, 0U, "base timing: bad checksum");

	/* An extension block carrying a different size does not override the base timing. */
	dtd_make(&edid, 0U);
	memcpy(edid.bytes + BLOCK, panel_displayid, BLOCK);
	edid.size = 2U * BLOCK;
	edid.bytes[126] = 1U;
	sum_fix(edid.bytes, 0U, 126U, 127U);
	expect_size(&edid, 1, 1920U, 1080U, "base timing: the base timing wins");
}

/*
 * A DisplayID section whose checksum is wrong is dropped.
 */
static void
test_checksum(void)
{
	struct edid edid;
	uint8_t *ext;

	/* A changed timing byte breaks the section's sum. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[TIMING_2_AT + 4U] = (uint8_t)(ext[TIMING_2_AT + 4U] ^ 0x01U);
	expect_size(&edid, 0, 0U, 0U, "checksum: changed timing byte");

	/* A changed checksum byte breaks it too. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[126] = (uint8_t)(ext[126] + 1U);
	expect_size(&edid, 0, 0U, 0U, "checksum: changed checksum byte");

	/* A section whose own checksum is repaired is read again. */
	section_fix(ext);
	expect_size(&edid, 1, 2880U, 1800U, "checksum: repaired section");

	/* The extension's own checksum byte is not part of the section. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[127] = (uint8_t)(ext[127] + 1U);
	expect_size(&edid, 1, 2880U, 1800U, "checksum: extension byte is outside the section");
}

/*
 * A section or data block whose length is wrong is dropped.
 */
static void
test_length(void)
{
	struct edid edid;
	uint8_t *ext;

	/* A section longer than the extension block holds. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[2] = 122U;
	sum_fix(ext, 1U, 127U, 127U);
	expect_size(&edid, 0, 0U, 0U, "length: section runs into the block checksum");

	/* A section with a huge length. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[2] = 0xffU;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "length: section length 255");

	/* A section cut short, so that the Type VII block runs past its end. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[2] = 40U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "length: Type VII block overruns the section");

	/* A Type VII block that is not a whole number of timings. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[TYPE_VII_AT + 2U] = 0x27U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "length: 39 bytes of timings");

	/* A Type VII block that holds no timing gives nothing. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[TYPE_VII_AT + 2U] = 0x00U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "length: empty Type VII block");

	/* A data block that declares more bytes than the section has left. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[63 + 2U] = 0x7fU;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "length: last block overruns the section");
}

/*
 * A section of another kind, or an extension of another kind, is not read.
 */
static void
test_tag(void)
{
	struct edid edid;
	uint8_t *ext;

	/* A data block of another tag is not a timing list. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[TYPE_VII_AT] = 0x23U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "tag: 0x23 is not Type VII");

	/* A Type I tag in a version 2 section is not a timing list either. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[TYPE_VII_AT] = 0x03U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "tag: Type I tag in a DisplayID 2.0 section");

	/* An extension of another tag is not DisplayID. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[0] = 0x71U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "tag: extension tag 0x71");

	/* A section of an unknown major version is not read. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	ext[1] = 0x30U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "tag: DisplayID version 3");
	ext[1] = 0x00U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "tag: DisplayID version 0");

	/* An extension that is the CTA-861 one is passed over, not an error. */
	panel_make(&edid);
	memcpy(edid.bytes + BLOCK, edid.bytes + (2U * BLOCK), BLOCK);
	memcpy(edid.bytes + (2U * BLOCK), panel_displayid, BLOCK);
	edid.bytes[BLOCK] = 0x02U;
	expect_size(&edid, 1, 2880U, 1800U, "tag: foreign extension before DisplayID");
}

/*
 * The preferred timing wins; without a mark, the first one.
 */
static void
test_preferred(void)
{
	struct edid edid;
	uint8_t *ext;

	/* The unmarked first timing and the marked second one: the second is the same size. */
	panel_make(&edid);
	ext = edid.bytes + (2U * BLOCK);
	timing_make(ext + TIMING_1_AT, 0x05U, 1920U, 1080U);
	section_fix(ext);
	expect_size(&edid, 1, 2880U, 1800U, "preferred: the marked second timing wins");

	/* Both unmarked: the first one. */
	timing_make(ext + TIMING_2_AT, 0x05U, 1280U, 800U);
	section_fix(ext);
	expect_size(&edid, 1, 1920U, 1080U, "preferred: no mark takes the first");

	/* The first marked, the second not: the first. */
	timing_make(ext + TIMING_1_AT, 0x85U, 1920U, 1080U);
	section_fix(ext);
	expect_size(&edid, 1, 1920U, 1080U, "preferred: the marked first timing");

	/* Two marked ones: the first marked one. */
	timing_make(ext + TIMING_2_AT, 0x85U, 1280U, 800U);
	section_fix(ext);
	expect_size(&edid, 1, 1920U, 1080U, "preferred: first of two marked");

	/* An interlaced timing is passed over even when marked. */
	timing_make(ext + TIMING_1_AT, 0x95U, 1920U, 1080U);
	timing_make(ext + TIMING_2_AT, 0x05U, 1280U, 800U);
	section_fix(ext);
	expect_size(&edid, 1, 1280U, 800U, "preferred: interlaced timing skipped");

	/* Only an interlaced timing leaves nothing to take. */
	timing_make(ext + TIMING_2_AT, 0x15U, 1280U, 800U);
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "preferred: only interlaced timings");

	/* A size that needs the high byte. */
	timing_make(ext + TIMING_1_AT, 0x85U, 3840U, 2160U);
	timing_make(ext + TIMING_2_AT, 0x05U, 1280U, 800U);
	section_fix(ext);
	expect_size(&edid, 1, 3840U, 2160U, "preferred: 3840x2160");
}

/*
 * A DisplayID 1.3 section lists its timings in Type I blocks.
 */
static void
test_version_1(void)
{
	struct edid edid;
	uint8_t *ext;

	/* Builds a 1.3 section: header, one Type I block of two timings. */
	memset(edid.bytes, 0, sizeof(edid.bytes));
	memcpy(edid.bytes, panel_base, BLOCK);
	edid.bytes[126] = 1U;
	sum_fix(edid.bytes, 0U, 126U, 127U);
	ext = edid.bytes + BLOCK;
	ext[0] = 0x70U;
	ext[1] = 0x13U;
	ext[2] = (uint8_t)(3U + (2U * TIMING));
	ext[3] = 0x03U;
	ext[5] = 0x03U;
	ext[6] = 0x01U;
	ext[7] = (uint8_t)(2U * TIMING);
	timing_make(ext + 8U, 0x00U, 1366U, 768U);
	timing_make(ext + 8U + TIMING, 0x80U, 2560U, 1600U);
	section_fix(ext);
	edid.size = 2U * BLOCK;

	/* Reads the preferred Type I timing. */
	expect_size(&edid, 1, 2560U, 1600U, "version 1: Type I preferred");

	/* A Type VII tag in a 1.3 section is not a timing list. */
	ext[5] = 0x22U;
	section_fix(ext);
	expect_size(&edid, 0, 0U, 0U, "version 1: Type VII tag in a 1.3 section");

	/* A damaged 1.3 section is dropped. */
	ext[5] = 0x03U;
	section_fix(ext);
	ext[8] = (uint8_t)(ext[8] + 1U);
	expect_size(&edid, 0, 0U, 0U, "version 1: bad checksum");
}

/*
 * Changing any single byte the section's checksum covers, in any way, makes
 * the panel's DisplayID extension unreadable, and no change to any byte of
 * the extension reads out of bounds (the build runs with sanitizers).
 */
static void
test_every_byte(void)
{
	struct edid edid;
	size_t at;
	unsigned bit;
	UINT32 width;
	UINT32 height;
	int found;

	/* Flips each bit of the section (bytes 1 to 126) once. */
	for (at = 1U; at <= 126U; at++) {
		for (bit = 0U; bit < 8U; bit++) {
			panel_make(&edid);
			edid.bytes[(2U * BLOCK) + at] = (uint8_t)(edid.bytes[(2U * BLOCK) + at] ^ (1U << bit));
			width = 0U;
			height = 0U;
			found = zbl_edid_preferred_size(edid.bytes, edid.size, &width, &height);
			expect(found == 0, "every byte: a changed section is refused");
		}
	}

	/* Flips each bit of the extension's tag and checksum bytes. */
	for (at = 0U; at < BLOCK; at += 127U) {
		for (bit = 0U; bit < 8U; bit++) {
			panel_make(&edid);
			edid.bytes[(2U * BLOCK) + at] = (uint8_t)(edid.bytes[(2U * BLOCK) + at] ^ (1U << bit));
			width = 0U;
			height = 0U;
			found = zbl_edid_preferred_size(edid.bytes, edid.size, &width, &height);

			/* The tag decides; the extension's checksum does not. */
			if (at == 0U)
				expect(found == 0, "every byte: a changed extension tag is refused");
			else
				expect(found == 1 && width == 2880U && height == 1800U, "every byte: the extension checksum is not read");
		}
	}
}

/*
 * Absent or short input is refused.
 */
static void
test_bad_arguments(void)
{
	struct edid edid;
	UINT32 width;
	UINT32 height;

	/* No block. */
	expect(zbl_edid_preferred_size(0, BLOCK, &width, &height) == 0, "arguments: null edid");

	/* A block shorter than the base block. */
	panel_make(&edid);
	expect(zbl_edid_preferred_size(edid.bytes, BLOCK - 1U, &width, &height) == 0, "arguments: short block");

	/* A block whose header is wrong. */
	edid.bytes[1] = 0x00U;
	expect(zbl_edid_preferred_size(edid.bytes, edid.size, &width, &height) == 0, "arguments: bad header");
}
