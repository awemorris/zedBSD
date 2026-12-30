/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for diskpart's GPT codec and its repair command.
 *
 * The disk is memory: every call the codec makes is logged, and a write that
 * reaches a range it must not touch fails the run.  No device is opened.
 */

#include "userland/base/diskpart/table.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The disks the test makes: their sector count and the data partitions' GUIDs. */
#define TEST_SECTORS		2048U
#define TEST_DISK_UUID		"99999999-2222-4333-8444-555555555555"
#define TEST_UUID_ONE		"11111111-2222-4333-8444-555555555551"
#define TEST_UUID_TWO		"11111111-2222-4333-8444-555555555552"
#define TEST_TYPE		"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"

/* The most calls one test logs. */
#define TEST_LOG_MAX		64U

/* What one logged call of the codec did. */
struct test_call {
	char op;
	uint64_t offset;
	size_t size;
};

/*
 * One disk in memory and the log of the calls made on it since the log was
 * last cleared.
 */
struct test_disk {
	uint8_t *bytes;
	uint32_t sector_size;
	uint64_t sectors;
	struct test_call log[TEST_LOG_MAX];
	unsigned calls;
};

/* Count of failed checks the run reports. */
static int test_failures;

/* Count of checks the run made. */
static unsigned test_checks;

static void test_check(int condition, const char *what);
static int test_read(void *context, uint64_t offset, void *data, size_t size);
static int test_write(void *context, uint64_t offset, const void *data, size_t size);
static int test_flush(void *context);
static void test_log(struct test_disk *disk, char op, uint64_t offset, size_t size);
static void test_disk_create(struct test_disk *disk, uint32_t sector_size);
static void test_disk_destroy(struct test_disk *disk);
static void test_io(struct test_disk *disk, struct dp_io *io);
static int test_make_table(struct test_disk *disk);
static void test_expect(const struct test_disk *disk, unsigned at, char op, uint64_t lba, uint64_t sectors);
static void test_write_order(uint32_t sector_size);

int
main(
	void)
{
	/* The order of the whole-table writer's calls, for both sector sizes. */
	test_write_order(512U);
	test_write_order(4096U);

	/* Reports the run's result. */
	printf("diskpart-repair-host-test: %s (%u checks, %d failures)\n",
	    test_failures == 0 ? "PASS" : "FAIL", test_checks, test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one check and prints it when it fails. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Counts every check. */
	test_checks++;

	/* Prints and counts a failed one. */
	if (!condition) {
		printf("fail %s\n", what);
		test_failures++;
	}
}

/* Reads from the disk in memory. */
static int
test_read(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	struct test_disk *disk;

	/* The call. */
	disk = context;
	test_log(disk, 'R', offset, size);
	memcpy(data, disk->bytes + offset, size);

	/* Succeeded: the bytes are read. */
	return 0;
}

/* Writes to the disk in memory. */
static int
test_write(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	struct test_disk *disk;

	/* The call. */
	disk = context;
	test_log(disk, 'W', offset, size);
	memcpy(disk->bytes + offset, data, size);

	/* Succeeded: the bytes are written. */
	return 0;
}

/* Flushes, which memory has nothing to do for. */
static int
test_flush(
	void *context)
{
	/* The call. */
	test_log(context, 'F', 0, 0);

	/* Succeeded. */
	return 0;
}

/* Keeps one call in the disk's log. */
static void
test_log(
	struct test_disk *disk,
	char op,
	uint64_t offset,
	size_t size)
{
	/* The calls past the log's room are only counted. */
	if (disk->calls < TEST_LOG_MAX) {
		disk->log[disk->calls].op = op;
		disk->log[disk->calls].offset = offset;
		disk->log[disk->calls].size = size;
	}
	disk->calls++;
}

/* Makes a blank disk of TEST_SECTORS sectors. */
static void
test_disk_create(
	struct test_disk *disk,
	uint32_t sector_size)
{
	/* The geometry and the memory behind it. */
	memset(disk, 0, sizeof(*disk));
	disk->sector_size = sector_size;
	disk->sectors = TEST_SECTORS;
	disk->bytes = calloc(TEST_SECTORS, sector_size);
	if (disk->bytes == NULL) {
		printf("fail out of memory\n");
		exit(1);
	}
}

/* Frees a disk's memory. */
static void
test_disk_destroy(
	struct test_disk *disk)
{
	/* The memory is all the disk holds. */
	free(disk->bytes);
	disk->bytes = NULL;
}

/* Fills the codec's view of the disk. */
static void
test_io(
	struct test_disk *disk,
	struct dp_io *io)
{
	/* The disk and its calls. */
	io->context = disk;
	io->sectors = disk->sectors;
	io->sector_size = disk->sector_size;
	io->read = test_read;
	io->write = test_write;
	io->flush = test_flush;
}

/* Writes a new GPT with two partitions on the disk. */
static int
test_make_table(
	struct test_disk *disk)
{
	struct dp_table table;
	struct dp_io io;
	int started;
	int error;

	/* A new table. */
	test_io(disk, &io);
	error = dp_initialize_gpt(&table, &io, TEST_DISK_UUID);
	if (error != 0)
		return error;

	/* The two partitions, then the write. */
	error = dp_add(&table, 1, 64, 64, TEST_TYPE, TEST_UUID_ONE, "one");
	if (error == 0)
		error = dp_add(&table, 2, 128, 64, TEST_TYPE, TEST_UUID_TWO, "two");
	if (error == 0)
		error = dp_write(&table, &started);
	dp_free(&table);

	/* Reports why the table could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the disk holds the table. */
	return 0;
}

/* Checks one logged call against what the description of the write says. */
static void
test_expect(
	const struct test_disk *disk,
	unsigned at,
	char op,
	uint64_t lba,
	uint64_t sectors)
{
	const struct test_call *call;
	int same;

	/* A call past the end of the log is missing. */
	same = 0;
	if (at < disk->calls && at < TEST_LOG_MAX) {
		call = &disk->log[at];
		if (call->op == op && call->offset == lba * disk->sector_size &&
		    call->size == (size_t)sectors * disk->sector_size)
			same = 1;
	}
	if (!same)
		printf("call %u: wanted %c lba %llu sectors %llu\n", at, op,
		    (unsigned long long)lba, (unsigned long long)sectors);
	test_check(same, "the writer's calls are in the described order");
}

/*
 * Checks the calls of dp_write: the old bytes are compared, then each copy,
 * the backup first, is written entries, header, flush and read back; a new
 * table's protective MBR is written last.
 */
static void
test_write_order(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct dp_table table;
	struct dp_io io;
	uint64_t blocks;
	uint64_t backup;
	uint64_t backup_entries;
	uint64_t header;
	uint64_t entries;
	unsigned index;
	int started;
	int error;

	/* Where the two copies of a 16-KiB array lie. */
	blocks = 16384U / sector_size;
	backup = TEST_SECTORS - 1U;
	backup_entries = backup - blocks;

	/* A loaded table with one partition deleted. */
	test_disk_create(&disk, sector_size);
	error = test_make_table(&disk);
	test_check(error == 0, "the table is made");
	test_io(&disk, &io);
	error = dp_load(&table, &io);
	test_check(error == 0, "the table loads");
	error = dp_delete(&table, 2);
	test_check(error == 0, "the partition is deleted");
	disk.calls = 0;
	error = dp_write(&table, &started);
	test_check(error == 0 && started == 1, "the edit is written");
	dp_free(&table);

	/* The compares: the MBR, then each copy's header and entries. */
	test_expect(&disk, 0, 'R', 0, 1);
	test_expect(&disk, 1, 'R', 1, 1);
	test_expect(&disk, 2, 'R', 2, blocks);
	test_expect(&disk, 3, 'R', backup, 1);
	test_expect(&disk, 4, 'R', backup_entries, blocks);

	/* The backup, then the primary. */
	for (index = 0; index < 2; index++) {
		header = index == 0 ? backup : 1U;
		entries = index == 0 ? backup_entries : 2U;
		test_expect(&disk, 5 + index * 5, 'W', entries, blocks);
		test_expect(&disk, 6 + index * 5, 'W', header, 1);
		test_check(disk.log[7 + index * 5].op == 'F', "each copy is flushed");
		test_expect(&disk, 8 + index * 5, 'R', header, 1);
		test_expect(&disk, 9 + index * 5, 'R', entries, blocks);
	}
	test_check(disk.calls == 15U, "an edit makes no other call");

	/* A new table adds its protective MBR after both copies. */
	test_disk_destroy(&disk);
	test_disk_create(&disk, sector_size);
	test_io(&disk, &io);
	error = dp_initialize_gpt(&table, &io, TEST_DISK_UUID);
	test_check(error == 0, "the new table is made");
	disk.calls = 0;
	error = dp_write(&table, &started);
	test_check(error == 0 && started == 1, "the new table is written");
	dp_free(&table);
	test_expect(&disk, 15, 'W', 0, 1);
	test_check(disk.log[16].op == 'F', "the MBR is flushed");
	test_expect(&disk, 17, 'R', 0, 1);
	test_check(disk.calls == 18U, "a new table makes no other call");
	test_disk_destroy(&disk);
}
