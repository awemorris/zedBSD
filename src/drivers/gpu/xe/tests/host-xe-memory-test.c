/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's memory encodings and bookkeeping: the Xe2
 * page attribute and object control state tables against their fields,
 * the GGTT and page-table entries, the stolen memory's size codes, the
 * size of the firmware's lit plane, and the range set, including a GGTT
 * clear that writes only the holes around the firmware's range.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-memory-test.c \
 *       src/drivers/gpu/xe/platform.c src/drivers/gpu/xe/pte.c \
 *       src/drivers/gpu/xe/range.c -o build/tmp/host-xe-memory-test
 *   build/tmp/host-xe-memory-test
 */

#include "memory.h"
#include "platform.h"
#include "regs.h"

#include <uapi/errno.h>
#include <stdio.h>
#include <stdlib.h>

/* The GGTT the clear test models: 64 pages, of which the managed part starts at page 8. */
#define TEST_GGTT_PAGES		64U
#define TEST_GGTT_MANAGED	8U

/* What a model GGTT entry holds before the clear: the firmware's value. */
#define TEST_FIRMWARE_ENTRY	0xf1f1f1f1ULL
#define TEST_SCRATCH_ENTRY	0x5c5c5c5cULL

/*
 * One Xe2 page attribute entry by its fields: no-promote, compression, L3
 * class of service, L3 policy, L4 policy, coherency.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pat.c
 * (xe2_pat_table, xe2_pat_ats).
 */
struct test_pat_fields {
	unsigned no_promote;
	unsigned compression;
	unsigned l3_class;
	unsigned l3_policy;
	unsigned l4_policy;
	unsigned coherency;
};

static const struct test_pat_fields test_pat_xe2[32] = {
	{ 0, 0, 0, 0, 3, 0 }, { 0, 0, 0, 0, 3, 2 }, { 0, 0, 0, 0, 3, 3 }, { 0, 0, 0, 3, 3, 0 },
	{ 0, 0, 0, 3, 0, 2 }, { 0, 0, 0, 3, 3, 2 }, { 1, 0, 0, 1, 3, 0 }, { 0, 0, 0, 3, 0, 3 },
	{ 0, 0, 0, 3, 0, 0 }, { 0, 1, 0, 0, 3, 0 }, { 0, 1, 0, 3, 0, 0 }, { 1, 1, 0, 1, 3, 0 },
	{ 0, 1, 0, 3, 3, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0, 0 }, { 1, 1, 0, 1, 1, 0 },
	{ 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0 },
	{ 0, 0, 1, 0, 3, 0 }, { 0, 1, 1, 0, 3, 0 }, { 0, 0, 1, 0, 3, 2 }, { 0, 0, 1, 0, 3, 3 },
	{ 0, 0, 2, 0, 3, 0 }, { 0, 1, 2, 0, 3, 0 }, { 0, 0, 2, 0, 3, 2 }, { 0, 0, 2, 0, 3, 3 },
	{ 0, 0, 3, 0, 3, 0 }, { 0, 1, 3, 0, 3, 0 }, { 0, 0, 3, 0, 3, 2 }, { 0, 0, 3, 0, 3, 3 }
};

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);
static uint32_t test_pat_value(const struct test_pat_fields *fields);
static void test_tables(void);
static void test_entries(void);
static void test_stolen_and_plane(void);
static void test_ranges(void);
static void test_clear(void);

/* Runs every check and reports PASS or FAIL. */
int
main(void)
{
	/* Each group of checks. */
	test_tables();
	test_entries();
	test_stolen_and_plane();
	test_ranges();
	test_clear();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("FAIL %u check(s)\n", failures);
		return 1;
	}

	printf("PASS host-xe-memory-test\n");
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

/* Builds a page attribute register value from its fields. */
static uint32_t
test_pat_value(
	const struct test_pat_fields *fields)
{
	uint32_t value;

	/* Places each field where the register holds it. */
	value = fields->no_promote << 10;
	value |= fields->compression << 9;
	value |= fields->l3_class << 6;
	value |= fields->l3_policy << 4;
	value |= fields->l4_policy << 2;
	value |= fields->coherency;

	/* The value. */
	return value;
}

/* Checks the Xe2 tables of the graphics IP against their fields. */
static void
test_tables(void)
{
	const struct xe_graphics_ip *ip;
	struct test_pat_fields translation = { 0, 0, 0, 0, 3, 3 };
	unsigned index;
	int same;

	/* The page attribute table: all 32 values, and the indices the kernel uses. */
	ip = drv_xe_platform_graphics_ip(2004U);
	check(ip != NULL && ip->pat_table != NULL && ip->pat_count == 32U, "Xe2_LPG has a 32-entry page attribute table");
	if (ip == NULL || ip->pat_table == NULL)
		return;

	same = 1;
	for (index = 0U; index < 32U; index++) {
		if (ip->pat_table[index] != test_pat_value(&test_pat_xe2[index])) {
			printf("  PAT %u: 0x%03x, the fields give 0x%03x\n",
			       index,
			       (unsigned)ip->pat_table[index],
			       (unsigned)test_pat_value(&test_pat_xe2[index]));
			same = 0;
		}
	}
	check(same, "every Xe2 page attribute value matches its fields");
	check(ip->pat_translation == test_pat_value(&translation), "the translation entry matches its fields");

	/* The kernel's indices: 2 is cached and two-way coherent, 3 uncached, neither compresses. */
	check(ip->pat_kernel_cached == 2U, "kernel objects use index 2");
	check((ip->pat_table[2] & 0x3U) == 3U, "index 2 is two-way coherent");
	check(((ip->pat_table[2] >> 4) & 0x3U) == 0U, "index 2 is cached in L3");
	check(ip->pat_kernel_uncached == 3U, "uncached kernel objects use index 3");
	check(((ip->pat_table[3] >> 4) & 0x3U) == 3U, "index 3 is uncached in L3");
	check((ip->pat_table[2] & 0x200U) == 0U && (ip->pat_table[3] & 0x200U) == 0U, "the kernel's indices do not compress");
	check(ip->pat_kernel_cached < XE_GGTT_PAT_LIMIT && ip->pat_kernel_uncached < XE_GGTT_PAT_LIMIT, "a GGTT entry can name both");

	/*
	 * The control states: 0 defers to the PAT, 1 to 4 ignore it, 3 is
	 * uncached in L3 and L4, and the rest repeat 4.
	 *
	 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_mocs.c
	 * (xe2_mocs_table).
	 */
	check(ip->mocs_count == 16U && ip->mocs_uncached == 3U, "16 control states, index 3 uncached");
	check(ip->mocs_table[0] == ((3U << 2)), "control state 0: L3 WB, L4 UC, PAT not ignored");
	check(ip->mocs_table[1] == (0x100U | (3U << 2)), "control state 1: L3 WB, L4 UC");
	check(ip->mocs_table[2] == (0x100U | (3U << 4)), "control state 2: L3 UC, L4 WB");
	check(ip->mocs_table[3] == (0x100U | (3U << 4) | (3U << 2)), "control state 3: L3 UC, L4 UC");
	same = 1;
	for (index = 4U; index < 16U; index++) {
		if (ip->mocs_table[index] != 0x100U)
			same = 0;
	}
	check(same, "control states 4 to 15 cache in both");

	/* The not yet driven versions have no tables, so a GT of theirs is never programmed. */
	ip = drv_xe_platform_graphics_ip(1270U);
	check(ip != NULL && ip->pat_table == NULL && ip->mocs_table == NULL, "Xe_LPG has no tables yet");
}

/* Checks the GGTT and page-table entries. */
static void
test_entries(void)
{
	uint64_t entry;
	int error;

	/* A system page with index 2: present, bit 53 only. */
	error = drv_xe_ggtt_entry(0x123456000ULL, 2U, 0U, &entry);
	check(error == 0 && entry == (0x123456000ULL | 0x1ULL | (1ULL << 53)), "GGTT: system page, index 2");

	/* A stolen page with index 3: present, device memory, bits 52 and 53. */
	error = drv_xe_ggtt_entry(0x800000ULL, 3U, 1U, &entry);
	check(error == 0 && entry == (0x800000ULL | 0x3ULL | (3ULL << 52)), "GGTT: stolen page, index 3");

	/* The GGTT refuses an index above 3, an unaligned page and an address past 46 bits. */
	check(drv_xe_ggtt_entry(0x1000ULL, 4U, 0U, &entry) == EINVAL, "GGTT: index 4 is refused");
	check(drv_xe_ggtt_entry(0x1800ULL, 0U, 0U, &entry) == EINVAL, "GGTT: an unaligned page is refused");
	check(drv_xe_ggtt_entry(1ULL << 46, 0U, 0U, &entry) == EINVAL, "GGTT: a 47-bit address is refused");

	/* A 4 KiB page with index 31: bits 3, 4, 7, 62 and 61, present and writable. */
	error = drv_xe_pt_page_entry(0x7000ULL, 0U, 31U, 1U, &entry);
	check(error == 0 &&
	      entry == (0x7000ULL | 0x3ULL | 0x8ULL | 0x10ULL | 0x80ULL | (1ULL << 62) | (1ULL << 61)),
	      "PT: 4 KiB page, index 31");

	/* A 2 MiB page with index 4: bit 2 of the index moves to bit 12, bit 7 says it is a page. */
	error = drv_xe_pt_page_entry(0x200000ULL, 1U, 4U, 0U, &entry);
	check(error == 0 && entry == (0x200000ULL | 0x1ULL | 0x80ULL | 0x1000ULL), "PT: 2 MiB page, index 4, read-only");

	/* A 1 GiB page with index 6 (the scanout index): bits 4 and 12, bit 7. */
	error = drv_xe_pt_page_entry(0x40000000ULL, 2U, 6U, 1U, &entry);
	check(error == 0 && entry == (0x40000000ULL | 0x3ULL | 0x10ULL | 0x80ULL | 0x1000ULL), "PT: 1 GiB page, index 6");

	/* Pages are refused above level 2, misaligned for their level, or with index 32. */
	check(drv_xe_pt_page_entry(0x0ULL, 3U, 0U, 1U, &entry) == EINVAL, "PT: no page at level 3");
	check(drv_xe_pt_page_entry(0x1000ULL, 1U, 0U, 1U, &entry) == EINVAL, "PT: a 2 MiB page must be 2 MiB aligned");
	check(drv_xe_pt_page_entry(0x1000ULL, 0U, 32U, 1U, &entry) == EINVAL, "PT: index 32 is refused");

	/* A table pointer with index 2: present, writable, bit 4. */
	error = drv_xe_pt_table_entry(0x55000ULL, 2U, &entry);
	check(error == 0 && entry == (0x55000ULL | 0x3ULL | 0x10ULL), "PT: table pointer, index 2");
	check(drv_xe_pt_table_entry(0x55000ULL, 4U, &entry) == EINVAL, "PT: a table pointer names only indices 0 to 3");

	/* The null entries: level 0 plain, levels 1 and 2 large pages; all read zeros. */
	check(drv_xe_pt_null_entry(0U, 2U) == (0x3ULL | 0x200ULL | 0x10ULL), "PT: null 4 KiB page");
	check(drv_xe_pt_null_entry(1U, 2U) == (0x3ULL | 0x200ULL | 0x80ULL | 0x10ULL), "PT: null 2 MiB page");
	check(drv_xe_pt_null_entry(2U, 2U) == (0x3ULL | 0x200ULL | 0x80ULL | 0x10ULL), "PT: null 1 GiB page");

	/* The walk: nine bits per level above the page offset; five levels cover 48 bits with root entry 0. */
	check(drv_xe_pt_index(0x0000123456789000ULL, 0U) == 0x189U, "PT: level 0 index");
	check(drv_xe_pt_index(0x0000123456789000ULL, 1U) == 0x0b3U, "PT: level 1 index");
	check(drv_xe_pt_index(0x0000123456789000ULL, 2U) == 0x0d1U, "PT: level 2 index");
	check(drv_xe_pt_index(0x0000123456789000ULL, 3U) == 0x024U, "PT: level 3 index");
	check(drv_xe_pt_index(0x0000ffffffffffffULL, 4U) == 0U, "PT: a 48-bit address uses root entry 0");
	check(drv_xe_pt_entry_span(2U) == (1ULL << 30) && drv_xe_pt_entry_span(4U) == (1ULL << 48), "PT: entry spans");
}

/* Checks the stolen memory's size codes and the lit plane's size. */
static void
test_stolen_and_plane(void)
{
	uint64_t stolen;
	uint64_t reserved;
	uint64_t bytes;

	/* GMS 0x04 is 128 MiB; reserved code 3 is 8 MiB. */
	check(drv_xe_stolen_decode((0x04U << 8) | (3U << 6), 3ULL << 7, &stolen, &reserved) == 0 &&
	      stolen == 128ULL << 20 && reserved == 8ULL << 20,
	      "stolen: 128 MiB with 8 MiB reserved");

	/* GMS 0xf0 is 4 MiB, 0xfe 60 MiB; reserved codes 5 and 6 are 16 and 32 MiB. */
	check(drv_xe_stolen_decode((0xfeU << 8) | (3U << 6), 6ULL << 7, &stolen, &reserved) == 0 &&
	      stolen == 60ULL << 20 && reserved == 32ULL << 20,
	      "stolen: 60 MiB with 32 MiB reserved");
	check(drv_xe_stolen_decode((0xf0U << 8) | (3U << 6), 0ULL, &stolen, &reserved) == 0 &&
	      stolen == 4ULL << 20 && reserved == 1ULL << 20,
	      "stolen: 4 MiB with 1 MiB reserved");

	/* A GGTT table other than 8 MiB, an unknown GMS, a reserved code 4 and a part larger than the whole are refused. */
	check(drv_xe_stolen_decode((0x04U << 8) | (2U << 6), 0ULL, &stolen, &reserved) == EINVAL, "stolen: a 4 MiB GGTT table is refused");
	check(drv_xe_stolen_decode((0x10U << 8) | (3U << 6), 0ULL, &stolen, &reserved) == ENODEV, "stolen: GMS 0x10 is unknown");
	check(drv_xe_stolen_decode((0x04U << 8) | (3U << 6), 4ULL << 7, &stolen, &reserved) == ENODEV, "stolen: reserved code 4 is unknown");
	check(drv_xe_stolen_decode((0xf0U << 8) | (3U << 6), 3ULL << 7, &stolen, &reserved) == ENODEV, "stolen: 8 MiB reserved of 4 MiB is refused");

	/* A linear 2880x1800 plane with a 11520-byte stride: 180 units of 64 bytes, 1800 rows. */
	check(drv_xe_plane_bytes(0x80000000U, 180U, (1799U << 16) | 2879U, &bytes) == 0 && bytes == 11520ULL * 1800ULL,
	      "plane: linear 2880x1800");

	/* A Tile4 1920x1080 plane: 60 tiles of 128 bytes, rows rounded up to 1088. */
	check(drv_xe_plane_bytes(0x80000000U | (5U << 10), 60U, (1079U << 16) | 1919U, &bytes) == 0 && bytes == 7680ULL * 1088ULL,
	      "plane: Tile4 1920x1080");

	/* An X-tiled plane: 512-byte tiles, rows rounded up to 8. */
	check(drv_xe_plane_bytes(0x80000000U | (1U << 10), 15U, (1078U << 16) | 1919U, &bytes) == 0 && bytes == 7680ULL * 1080ULL,
	      "plane: X-tiled 1079 rows");

	/* A plane that is off, an unknown tiling and a zero stride are refused. */
	check(drv_xe_plane_bytes(0x00000000U, 180U, 1799U << 16, &bytes) == EINVAL, "plane: off");
	check(drv_xe_plane_bytes(0x80000000U | (2U << 10), 180U, 1799U << 16, &bytes) == EINVAL, "plane: unknown tiling");
	check(drv_xe_plane_bytes(0x80000000U, 0U, 1799U << 16, &bytes) == EINVAL, "plane: zero stride");
}

/* Checks the range set's reserve, allocate, release and holes. */
static void
test_ranges(void)
{
	static struct xe_range_set set;
	uint64_t first;
	uint64_t end;
	uint64_t at;
	unsigned index;
	int error;

	/* A space of 0x1000 to 0x10000 with a firmware range at 0x3000-0x5000. */
	drv_xe_range_set_init(&set, 0x1000U, 0x10000U);
	check(drv_xe_range_reserve(&set, 0x3000U, 0x2000U, XE_RANGE_FIRMWARE) == 0, "ranges: reserve the firmware's");
	check(drv_xe_range_reserve(&set, 0x4000U, 0x1000U, XE_RANGE_OBJECT) == EEXIST, "ranges: an overlap is refused");
	check(drv_xe_range_reserve(&set, 0x2000U, 0x1001U, XE_RANGE_OBJECT) == EEXIST, "ranges: an overlap from below is refused");
	check(drv_xe_range_reserve(&set, 0x0U, 0x1000U, XE_RANGE_OBJECT) == EINVAL, "ranges: below the space is refused");
	check(drv_xe_range_reserve(&set, 0xf000U, 0x2000U, XE_RANGE_OBJECT) == EINVAL, "ranges: past the space is refused");
	check(drv_xe_range_reserve(&set, 0x2000U, 0U, XE_RANGE_OBJECT) == EINVAL, "ranges: an empty range is refused");

	/* First fit: 0x1000 fits below the firmware's, 0x3000 only above it, 64 KiB alignment nowhere. */
	error = drv_xe_range_allocate(&set, 0x1000U, 0x1000U, XE_RANGE_OBJECT, &at);
	check(error == 0 && at == 0x1000U, "ranges: the first page goes to the bottom");
	error = drv_xe_range_allocate(&set, 0x3000U, 0x1000U, XE_RANGE_OBJECT, &at);
	check(error == 0 && at == 0x5000U, "ranges: three pages go above the firmware's");
	error = drv_xe_range_allocate(&set, 0x1000U, 0x10000U, XE_RANGE_OBJECT, &at);
	check(error == ENOSPC, "ranges: no 64 KiB aligned page is free");
	error = drv_xe_range_allocate(&set, 0x1000U, 0x2000U, XE_RANGE_OBJECT, &at);
	check(error == 0 && at == 0x2000U, "ranges: an 8 KiB aligned page fills the gap");
	check(drv_xe_range_allocate(&set, 0x1000U, 0x1800U, XE_RANGE_OBJECT, &at) == EINVAL, "ranges: an alignment that is not a power of two");

	/* The holes are what is left: 0x8000 to the end. */
	check(drv_xe_range_next_hole(&set, 0U, &first, &end) == 0 && first == 0x8000U && end == 0x10000U, "ranges: one hole is left");

	/* Releasing the bottom page opens a hole there; the firmware's range stays. */
	check(drv_xe_range_release(&set, 0x1000U) == 0, "ranges: release");
	check(drv_xe_range_release(&set, 0x1000U) == ENOENT, "ranges: a second release is refused");
	check(drv_xe_range_next_hole(&set, 0U, &first, &end) == 0 && first == 0x1000U && end == 0x2000U, "ranges: the released page is a hole");
	check(drv_xe_range_next_hole(&set, 0x1800U, &first, &end) == 0 && first == 0x1800U && end == 0x2000U, "ranges: a hole from inside");
	check(drv_xe_range_next_hole(&set, 0x2000U, &first, &end) == 0 && first == 0x8000U, "ranges: the next hole skips the used ranges");
	check(drv_xe_range_next_hole(&set, 0x10000U, &first, &end) == ENOENT, "ranges: nothing past the end");

	/* The array stays sorted and apart. */
	for (index = 1U; index < set.count; index++)
		check(set.ranges[index - 1U].end <= set.ranges[index].first, "ranges: sorted and apart");

	/* A full set refuses more. */
	drv_xe_range_set_init(&set, 0U, (uint64_t)XE_RANGE_SET_MAX * 2U * 0x1000U);
	for (index = 0U; index < XE_RANGE_SET_MAX; index++)
		(void)drv_xe_range_reserve(&set, (uint64_t)index * 2U * 0x1000U, 0x1000U, XE_RANGE_OBJECT);
	check(set.count == XE_RANGE_SET_MAX, "ranges: the set fills");
	check(drv_xe_range_allocate(&set, 0x1000U, 0x1000U, XE_RANGE_OBJECT, &at) == ENOSPC, "ranges: a full set refuses an allocation");
}

/*
 * Models the GGTT clear: the managed part starts at page 8, the firmware's
 * plane reads pages 4 to 20.  Only the holes of the managed part take the
 * scratch entry; the pages below it and the plane's keep the firmware's.
 */
static void
test_clear(void)
{
	static struct xe_range_set set;
	uint64_t entries[TEST_GGTT_PAGES];
	uint64_t plane_first;
	uint64_t plane_end;
	uint64_t first;
	uint64_t end;
	uint64_t page;
	int kept;
	int scratched;

	/* Every entry starts as the firmware left it. */
	for (page = 0U; page < TEST_GGTT_PAGES; page++)
		entries[page] = TEST_FIRMWARE_ENTRY;

	/* The managed part, and the plane's range clipped to it as the GGTT start does. */
	drv_xe_range_set_init(&set, TEST_GGTT_MANAGED * 0x1000ULL, TEST_GGTT_PAGES * 0x1000ULL);
	plane_first = 4U * 0x1000ULL;
	plane_end = 21U * 0x1000ULL;
	if (plane_first < set.first)
		plane_first = set.first;
	check(drv_xe_range_reserve(&set, plane_first, plane_end - plane_first, XE_RANGE_FIRMWARE) == 0, "clear: the plane's range is kept");

	/* Writes the scratch entry over each hole. */
	first = set.first;
	while (drv_xe_range_next_hole(&set, first, &first, &end) == 0) {
		for (page = first / 0x1000U; page < end / 0x1000U; page++)
			entries[page] = TEST_SCRATCH_ENTRY;
		first = end;
	}

	/* Pages 0 to 20 keep the firmware's entries; 21 to 63 are scratched. */
	kept = 1;
	for (page = 0U; page <= 20U; page++) {
		if (entries[page] != TEST_FIRMWARE_ENTRY)
			kept = 0;
	}
	scratched = 1;
	for (page = 21U; page < TEST_GGTT_PAGES; page++) {
		if (entries[page] != TEST_SCRATCH_ENTRY)
			scratched = 0;
	}
	check(kept, "clear: the pages below the managed part and the plane's keep the firmware's entries");
	check(scratched, "clear: every other managed page names the scratch page");
}
