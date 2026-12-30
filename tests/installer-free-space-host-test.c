/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for the installer's free spaces: the free ranges of a disk
 * with and without partitions marked for deletion, and the refusals of
 * the ways of using a disk.  The expected numbers are worked out by hand
 * from the layouts given here.
 */

#include "userland/desktop/installer/installer.h"

#include <uapi/block.h>
#include <uapi/gpt-type.h>

#include <stdio.h>
#include <string.h>

/* The base unit's bytes the catalog of the test holds. */
#define TEST_BASE_BYTES		(4ULL * INST_GIB)

/* Count of failed assertions reported by the run. */
static int test_failures;

/* The application under test. */
static struct inst_app test_app;

static void test_check(int condition, const char *what);
static void test_disk(uint32_t sector_bytes, uint64_t mib, const char *table);
static void test_part(unsigned slot, uint64_t start_mib, uint64_t end_mib, const char *type);
static void test_part_sectors(unsigned slot, uint64_t start, uint64_t sectors, const char *type);
static void test_mark(unsigned slot);
static void test_rooms(const char *what, uint32_t sector_bytes, unsigned count, const uint64_t (*expected)[2]);
static void test_windows(uint32_t sector_bytes);
static void test_off_grid(uint32_t sector_bytes);
static void test_chosen(void);
static void test_refusals(void);
static void test_refusal(const char *what, const char *got, const char *expected);

/*
 * Stubs for installer symbols outside disk.c.
 */
int
inst_catalog_unit_find(
	const struct inst_catalog *catalog,
	const char *name)
{
	int same;

	/* The only unit of the test is the base. */
	(void)catalog;
	same = strcmp(name, "base");
	if (same == 0)
		return 0;
	return -1;
}

const char *
kl_tr(
	const char *english)
{
	/* Returns the English string unchanged. */
	return english;
}

/*
 * Runs the checks.
 */
int
main(void)
{
	/* The catalog: the base unit's size. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.catalog.unit[0].bytes = TEST_BASE_BYTES;
	test_app.catalog.unit_count = 1U;

	/* Runs the suites and summarizes the result. */
	test_windows(512U);
	test_windows(4096U);
	test_off_grid(512U);
	test_off_grid(4096U);
	test_chosen();
	test_refusals();
	printf("installer-free-space-host-test: %s (%d failures)\n",
	       test_failures == 0 ? "PASS" : "FAIL",
	       test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Records one assertion outcome. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints ok or FAIL and counts failures. */
	if (condition) {
		printf("ok %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	test_failures++;
}

/* Makes the probe hold one disk of a size in MiB, with no partitions and no marks. */
static void
test_disk(
	uint32_t sector_bytes,
	uint64_t mib,
	const char *table)
{
	struct inst_disk *disk;

	/* An empty probe of one disk. */
	memset(&test_app.probe, 0, sizeof(test_app.probe));
	test_app.removed_count = 0U;
	test_app.has_room = 0;
	disk = &test_app.probe.disk[0];
	(void)snprintf(disk->name, sizeof(disk->name), "nvme0n1");
	disk->registration = 7U;
	disk->sector_bytes = sector_bytes;
	disk->sectors = mib * INST_MIB / sector_bytes;
	(void)snprintf(disk->table, sizeof(disk->table), "%s", table);
	test_app.probe.disk_count = 1U;
}

/* Adds a partition between two places given in MiB. */
static void
test_part(
	unsigned slot,
	uint64_t start_mib,
	uint64_t end_mib,
	const char *type)
{
	uint64_t per;

	/* The sectors of a MiB on the disk. */
	per = INST_MIB / test_app.probe.disk[0].sector_bytes;
	test_part_sectors(slot, start_mib * per, (end_mib - start_mib) * per, type);
}

/* Adds a partition given in sectors. */
static void
test_part_sectors(
	unsigned slot,
	uint64_t start,
	uint64_t sectors,
	const char *type)
{
	struct inst_part *part;

	/* The next partition of the disk. */
	part = &test_app.probe.part[test_app.probe.part_count];
	part->disk = 7U;
	part->slot = slot;
	part->start = start;
	part->sectors = sectors;
	(void)snprintf(part->type, sizeof(part->type), "%s", type);
	(void)snprintf(part->partuuid, sizeof(part->partuuid), "11111111-2222-4333-8444-%012u", slot);
	test_app.probe.part_count++;
	test_app.probe.disk[0].part_count++;
}

/* Marks the partition of a slot for deletion. */
static void
test_mark(
	unsigned slot)
{
	unsigned i;

	/* The partition with the slot. */
	for (i = 0; i < test_app.probe.part_count; i++) {
		if (test_app.probe.part[i].slot != slot)
			continue;
		inst_tuple_of(&test_app.probe.part[i], &test_app.removed[test_app.removed_count]);
		test_app.removed_count++;
	}
}

/* Checks the free ranges: each as its first and last-plus-one place in MiB. */
static void
test_rooms(
	const char *what,
	uint32_t sector_bytes,
	unsigned count,
	const uint64_t (*expected)[2])
{
	struct inst_room room[16];
	uint64_t per;
	unsigned found;
	unsigned i;
	int matched;

	/* The ranges the installer finds. */
	found = inst_rooms(&test_app, &test_app.probe.disk[0], room, 16U);
	per = INST_MIB / sector_bytes;
	matched = found == count;
	for (i = 0; matched && i < count; i++) {
		if (room[i].start != expected[i][0] * per || room[i].sectors != (expected[i][1] - expected[i][0]) * per)
			matched = 0;
	}
	if (!matched) {
		printf("  found %u:", found);
		for (i = 0; i < found; i++)
			printf(" [%llu,+%llu]", (unsigned long long)room[i].start, (unsigned long long)room[i].sectors);
		printf("\n");
	}
	test_check(matched, what);
}

/*
 * A disk of the Windows shape of 100000 MiB: an ESP [1,101), a reserved
 * partition [101,117), data [117,40117), free [40117,60117), data
 * [60117,99000), free [99000,99200), recovery [99200,99950) and free up
 * to the last MiB, which the backup table keeps.
 */
static void
test_windows(
	uint32_t sector_bytes)
{
	static const uint64_t none[][2] = { { 40117, 60117 }, { 99000, 99200 }, { 99950, 99999 } };
	static const uint64_t last_data[][2] = { { 40117, 99200 }, { 99950, 99999 } };
	static const uint64_t both_ends[][2] = { { 40117, 99999 } };
	static const uint64_t first_data[][2] = { { 117, 60117 }, { 99000, 99200 }, { 99950, 99999 } };
	static const uint64_t all[][2] = { { 1, 99999 } };
	char what[128];

	/* The layout. */
	test_disk(sector_bytes, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 117U, KERN_GPT_TYPE_MICROSOFT_RESERVED);
	test_part(3U, 117U, 40117U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(4U, 60117U, 99000U, KERN_GPT_TYPE_BASIC_DATA);
	test_part(5U, 99200U, 99950U, KERN_GPT_TYPE_WINDOWS_RECOVERY);

	/* No mark: the three free ranges. */
	(void)snprintf(what, sizeof(what), "%u: rooms with no mark", sector_bytes);
	test_rooms(what, sector_bytes, 3U, none);

	/* The last data marked joins the free range before and after it. */
	test_mark(4U);
	(void)snprintf(what, sizeof(what), "%u: the last data marked joins both sides", sector_bytes);
	test_rooms(what, sector_bytes, 2U, last_data);

	/* The recovery marked too: one range to the end. */
	test_mark(5U);
	(void)snprintf(what, sizeof(what), "%u: the recovery marked too", sector_bytes);
	test_rooms(what, sector_bytes, 1U, both_ends);

	/* The first data alone: the range begins after the reserved partition. */
	test_app.removed_count = 0U;
	test_mark(3U);
	(void)snprintf(what, sizeof(what), "%u: the first data marked", sector_bytes);
	test_rooms(what, sector_bytes, 3U, first_data);

	/* Every partition marked: the whole disk between its first and last MiB. */
	test_mark(1U);
	test_mark(2U);
	test_mark(4U);
	test_mark(5U);
	(void)snprintf(what, sizeof(what), "%u: every partition marked", sector_bytes);
	test_rooms(what, sector_bytes, 1U, all);
}

/* A partition off the MiB grid cuts its neighbours' free ranges inwards. */
static void
test_off_grid(
	uint32_t sector_bytes)
{
	static const uint64_t expected[][2] = { { 1, 200 }, { 301, 999 } };
	static const uint64_t marked[][2] = { { 1, 999 } };
	char what[128];
	uint64_t per;

	/* One partition from 200 MiB and 3 sectors to 300 MiB and 3 sectors, on 1000 MiB. */
	per = INST_MIB / sector_bytes;
	test_disk(sector_bytes, 1000U, "gpt");
	test_part_sectors(1U, 200U * per + 3U, 100U * per, KERN_GPT_TYPE_BASIC_DATA);
	(void)snprintf(what, sizeof(what), "%u: off-grid partition", sector_bytes);
	test_rooms(what, sector_bytes, 2U, expected);

	/* Marked, it leaves the disk whole. */
	test_mark(1U);
	(void)snprintf(what, sizeof(what), "%u: off-grid partition marked", sector_bytes);
	test_rooms(what, sector_bytes, 1U, marked);
}

/* The chosen free range is the one starting where it was chosen. */
static void
test_chosen(void)
{
	struct inst_room room;
	int chosen;

	/* A partition [1000,2000) on 4000 MiB, with 512-byte sectors. */
	test_disk(512U, 4000U, "gpt");
	test_part(1U, 1000U, 2000U, KERN_GPT_TYPE_BASIC_DATA);

	/* No choice. */
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 0, "no room chosen");

	/* The range after the partition. */
	test_app.has_room = 1;
	test_app.room_start = 2000U * 2048U;
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 1 && room.sectors == 1999U * 2048U, "chosen room found");

	/* A start no range has any more. */
	test_app.room_start = 1500U * 2048U;
	chosen = inst_room_chosen(&test_app, &test_app.probe.disk[0], &room);
	test_check(chosen == 0, "a gone room is not chosen");

	/* The partition is removed only while marked. */
	chosen = inst_part_removed(&test_app, &test_app.probe.part[0]);
	test_check(chosen == 0, "an unmarked partition");
	test_mark(1U);
	chosen = inst_part_removed(&test_app, &test_app.probe.part[0]);
	test_check(chosen == 1, "a marked partition");
}

/* Checks a refusal against the words expected (NULL for none). */
static void
test_refusal(
	const char *what,
	const char *got,
	const char *expected)
{
	int matched;

	/* Both none, or the same words. */
	matched = 0;
	if (got == NULL && expected == NULL)
		matched = 1;
	if (got != NULL && expected != NULL && strcmp(got, expected) == 0)
		matched = 1;
	if (!matched)
		printf("  got: %s\n", got != NULL ? got : "(none)");
	test_check(matched, what);
}

/*
 * The refusals of S2 and S3.  The base unit of 4 GiB needs a root of
 * 4 GiB, a tenth and 1 GiB (5798205849 bytes, 5529.6 MiB); with 512 MiB of
 * ESP and 16 GiB of swap a free space needs 22425.6 MiB, so 22426 MiB.
 */
static void
test_refusals(void)
{
	const struct inst_disk *disk;
	const char *gpt_only;
	uint64_t least;

	/* The smallest size of a free space. */
	least = inst_free_least_bytes(&test_app);
	test_check(least == 22426ULL * INST_MIB, "the least free size");

	/* S2: the free space's size and the first and last MiB (22428 MiB). */
	disk = &test_app.probe.disk[0];
	test_disk(512U, 22428U, "gpt");
	test_refusal("S2 just large enough", inst_disk_refusal(&test_app, disk), NULL);
	test_app.probe.disk[0].sectors--;
	test_refusal("S2 one sector less", inst_disk_refusal(&test_app, disk), "This disk is too small.");

	/* S3 whole: 512 MiB, 16 GiB, 5529.6 MiB and 3 MiB (22428.6 MiB). */
	test_disk(512U, 22429U, "gpt");
	test_refusal("whole just large enough", inst_whole_refusal(&test_app, disk), NULL);
	test_disk(512U, 22428U, "gpt");
	test_refusal("whole a MiB short", inst_whole_refusal(&test_app, disk), "The disk is too small to use this way.");

	/* S3 free: no GPT, and a table with restrictions. */
	gpt_only = "Free space can be used only on a disk with a GPT partition table. Use the whole disk instead.";
	test_disk(512U, 100000U, "mbr");
	test_refusal("free on MBR", inst_free_refusal(&test_app, disk), gpt_only);
	test_disk(512U, 100000U, "none");
	test_refusal("free without a table", inst_free_refusal(&test_app, disk), gpt_only);
	test_disk(512U, 100000U, "gpt");
	test_app.probe.disk[0].restrictions = 1U;
	test_refusal("free on a restricted table", inst_free_refusal(&test_app, disk), "The disk's partition table cannot be edited here.");

	/* S3 free: another installation and an ESP not read are no reason. */
	test_disk(512U, 100000U, "gpt");
	test_part(1U, 1U, 101U, KERN_GPT_TYPE_EFI_SYSTEM);
	test_part(2U, 101U, 2000U, KERN_GPT_TYPE_ZEDBSD_UFS);
	test_app.probe.part[1].fat = 1;
	test_app.probe.part[1].cfg = INST_YES;
	test_app.probe.part[1].zedbsd_loader = INST_YES;
	test_refusal("free beside another installation", inst_free_refusal(&test_app, disk), NULL);
}
