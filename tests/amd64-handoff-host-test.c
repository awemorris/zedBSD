/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/bsp-pcat/handoff-validation.c: how the
 * amd64 HAL classifies the UEFI handoff and its framebuffer.  A
 * version-eight handoff is taken with or without the framebuffer flag,
 * but not without any other flag it requires, nor with a flag it does not
 * know.  Earlier versions still require the framebuffer, and a
 * framebuffer that is flagged is still checked.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/amd64-handoff-host-test.c -o build/amd64-handoff-host-test && \
 *     ./build/amd64-handoff-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/x86_64/bsp-pcat/handoff-validation.c"

/* The flags every version-eight handoff carries, as the UEFI loader sets them. */
#define V8_REQUIRED (ZBL6_HANDOFF_FLAG_UEFI | \
		     ZBL6_HANDOFF_FLAG_MEMORY_MAP | \
		     ZBL6_HANDOFF_FLAG_ACPI_RSDP | \
		     ZBL6_HANDOFF_FLAG_BOOT_UUID | \
		     ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS | \
		     ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS)

/* A framebuffer of 1920x1080 with 32-bit pixels, in one aligned extent. */
#define GOOD_BASE	0x80000000ULL
#define GOOD_WIDTH	1920U
#define GOOD_HEIGHT	1080U
#define GOOD_SIZE	((uint64_t)GOOD_WIDTH * GOOD_HEIGHT * 4U)

static void expect(int condition, const char *what);
static void test_v8_classification(void);
static void test_earlier_versions(void);
static void test_framebuffer_handoff(void);
static void test_framebuffer_geometry(void);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_v8_classification();
	test_earlier_versions();
	test_framebuffer_handoff();
	test_framebuffer_geometry();

	/* Reports a failed check. */
	if (failures != 0) {
		printf("amd64-handoff-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("amd64-handoff-host-test: PASS\n");
	return EXIT_SUCCESS;
}

/* Counts and names a failed check. */
static void
expect(
	int condition,
	const char *what)
{
	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Names the failed check and counts it. */
	printf("FAIL: %s\n", what);
	failures++;
}

/* Classifies version-eight handoffs with and without each flag. */
static void
test_v8_classification(
	void)
{
	static const uint32_t required[] = {
		ZBL6_HANDOFF_FLAG_UEFI,
		ZBL6_HANDOFF_FLAG_MEMORY_MAP,
		ZBL6_HANDOFF_FLAG_ACPI_RSDP,
		ZBL6_HANDOFF_FLAG_BOOT_UUID,
		ZBL6_HANDOFF_FLAG_BOOT_PARAMETERS,
		ZBL6_HANDOFF_FLAG_BOOT_ALLOCATIONS
	};
	enum zbl6_handoff_form form;
	uint32_t flags;
	unsigned index;

	/* A handoff with a framebuffer, as with a monitor. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 with framebuffer accepted");

	/* A handoff without a framebuffer, as without a monitor. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 without framebuffer accepted");

	/* Either one with the firmware's runtime services. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_UEFI_RUNTIME);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 without framebuffer, with runtime accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER | ZBL6_HANDOFF_FLAG_UEFI_RUNTIME);
	expect(form == ZBL6_HANDOFF_FORM_V8_UEFI, "V8 with framebuffer and runtime accepted");

	/* Every other required flag stays required, with or without the framebuffer. */
	for (index = 0; index < sizeof(required) / sizeof(required[0]); index++) {
		flags = V8_REQUIRED & ~required[index];
		form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, flags);
		expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 without a required flag refused");

		flags |= ZBL6_HANDOFF_FLAG_FRAMEBUFFER;
		form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, flags);
		expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with framebuffer, without a required flag refused");
	}

	/* An unknown flag is refused, with or without the framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | (1U << 8));
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with an unknown flag refused");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V8_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER | (1U << 31));
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 with framebuffer and an unknown flag refused");

	/* The size stays exact. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V8_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V8 of the V7 size refused");
}

/* Classifies earlier UEFI versions, which still require the framebuffer. */
static void
test_earlier_versions(
	void)
{
	enum zbl6_handoff_form form;

	/* Version seven with and without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V7_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V7_UEFI, "V7 with framebuffer accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V7_VERSION, ZBL6_HANDOFF_V7_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V7 without framebuffer refused");

	/* Version six UEFI with and without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V6_VERSION, ZBL6_HANDOFF_V6_UEFI_SIZE, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER);
	expect(form == ZBL6_HANDOFF_FORM_V6_UEFI, "V6 UEFI with framebuffer accepted");
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V6_VERSION, ZBL6_HANDOFF_V6_UEFI_SIZE, V8_REQUIRED);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V6 UEFI without framebuffer refused");

	/* Version three without its framebuffer. */
	form = zbl6_handoff_classify(ZBL6_HANDOFF_V3_VERSION, ZBL6_HANDOFF_V3_SIZE, ZBL6_HANDOFF_FLAG_UEFI | ZBL6_HANDOFF_FLAG_MEMORY_MAP | ZBL6_HANDOFF_FLAG_ACPI_RSDP);
	expect(form == ZBL6_HANDOFF_FORM_INVALID, "V3 without framebuffer refused");
}

/* Tells which UEFI handoffs carry a framebuffer for the HAL to check. */
static void
test_framebuffer_handoff(
	void)
{
	/* Version eight carries one only when flagged. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V8_VERSION, V8_REQUIRED) == ZBL6_FRAMEBUFFER_HANDOFF_NONE,
	       "V8 without the flag carries no framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V8_VERSION, V8_REQUIRED | ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_PRESENT,
	       "V8 with the flag carries a framebuffer");

	/* Versions three to seven must carry one. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V7_VERSION, V8_REQUIRED) == ZBL6_FRAMEBUFFER_HANDOFF_MISSING,
	       "V7 without the flag is missing its framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V3_VERSION, 0U) == ZBL6_FRAMEBUFFER_HANDOFF_MISSING,
	       "V3 without the flag is missing its framebuffer");
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V5_VERSION, ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_PRESENT,
	       "V5 with the flag carries a framebuffer");

	/* Version two has no framebuffer fields. */
	expect(zbl6_uefi_framebuffer_handoff(ZBL6_HANDOFF_V2_VERSION, ZBL6_HANDOFF_FLAG_FRAMEBUFFER) == ZBL6_FRAMEBUFFER_HANDOFF_NONE,
	       "V2 carries no framebuffer");
}

/* Checks the geometry of a flagged framebuffer. */
static void
test_framebuffer_geometry(
	void)
{
	enum zbl6_framebuffer_geometry geometry;

	/* A framebuffer the HAL can map and draw. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_VALID, "good framebuffer accepted");

	/* A flagged framebuffer whose fields are all zero, as a loader that forgot to fill them. */
	geometry = zbl6_framebuffer_geometry_check(0U, 0U, 0U, 0U, 0U, 0U);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "zero framebuffer refused");

	/* Bad pictures, rows and layouts. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, 0U, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "zero width refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH - 1U, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "rows narrower than the picture refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, 3U);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "unknown pixel layout refused");
	geometry = zbl6_framebuffer_geometry_check(UINT64_MAX - 4095U, GOOD_SIZE, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_BGRX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_GEOMETRY_INVALID, "wrapping extent refused");

	/* Pictures outside their extent, and extents outside the window. */
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, GOOD_SIZE - 4U, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_RGBX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_EXTENT_INVALID, "picture larger than its extent refused");
	geometry = zbl6_framebuffer_geometry_check(GOOD_BASE, 0x3f000000ULL, GOOD_WIDTH, GOOD_HEIGHT, GOOD_WIDTH, ZBL6_FRAMEBUFFER_RGBX8888);
	expect(geometry == ZBL6_FRAMEBUFFER_EXTENT_INVALID, "extent larger than the window refused");
}
