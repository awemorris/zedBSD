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
 * reaches a range it must not touch fails the run.  No device is opened: the
 * command runs over a fake one, whose calls go to the same memory.
 */

#include "userland/base/diskpart/table.h"

#include <uapi/block.h>
#include <uapi/gpt-type.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The descriptor the fake device's open gives. */
#define TEST_FD			100

static int test_open(const char *path, int flags, ...);
static int test_fstat(int fd, struct stat *st);
static int test_ioctl(int fd, unsigned long request, ...);
static ssize_t test_pread(int fd, void *data, size_t size, off_t offset);
static ssize_t test_pwrite(int fd, const void *data, size_t size, off_t offset);
static int test_fsync(int fd);
static int test_close(int fd);

/* The command's device calls go to the fake device below. */
#define open(...)		test_open(__VA_ARGS__)
#define fstat(fd, st)		test_fstat(fd, st)
#define ioctl(...)		test_ioctl(__VA_ARGS__)
#define pread(fd, p, n, at)	test_pread(fd, p, n, at)
#define pwrite(fd, p, n, at)	test_pwrite(fd, p, n, at)
#define fsync(fd)		test_fsync(fd)
#define close(fd)		test_close(fd)
#define main			diskpart_main
#include "userland/base/diskpart/main.c"
#undef main
#undef open
#undef fstat
#undef ioctl
#undef pread
#undef pwrite
#undef fsync
#undef close

/* The disks the test makes: their sector count and the data partitions' GUIDs. */
#define TEST_SECTORS		2048U
#define TEST_DISK_UUID		"99999999-2222-4333-8444-555555555555"
#define TEST_UUID_ONE		"11111111-2222-4333-8444-555555555551"
#define TEST_UUID_TWO		"11111111-2222-4333-8444-555555555552"
#define TEST_TYPE		"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"

/* The most calls one test logs, and the most sectors one write records. */
#define TEST_LOG_MAX		64U
#define TEST_RECORD_MAX		128U

/* The random subsets of a repair's sectors each scenario tries. */
#define TEST_RANDOM_ROUNDS	500U

/* The ways one copy is damaged. */
enum test_damage {
	TEST_DAMAGE_HEADER,
	TEST_DAMAGE_ENTRIES,
	TEST_DAMAGE_RECORDS,
	TEST_DAMAGE_ZERO
};

/* The disks a repair is tried on: which copy is bad or how the two differ. */
enum test_scenario {
	TEST_PRIMARY_HEADER,
	TEST_PRIMARY_ENTRIES,
	TEST_PRIMARY_RECORDS,
	TEST_PRIMARY_ZERO,
	TEST_BACKUP_HEADER,
	TEST_BACKUP_ENTRIES,
	TEST_BACKUP_RECORDS,
	TEST_BACKUP_ZERO,
	TEST_DIFFERENT_PARTITIONS,
	TEST_DIFFERENT_DISK_UUID,
	TEST_SCENARIOS
};

/* What one logged call of the codec did. */
struct test_call {
	char op;
	uint64_t offset;
	size_t size;
};

/* One sector a recorded write put on the disk. */
struct test_sector {
	uint64_t lba;
	uint8_t data[4096];
};

/* The sectors of the writes made while recording, in the order made. */
struct test_record {
	struct test_sector sector[TEST_RECORD_MAX];
	unsigned count;
};

/*
 * One disk in memory and the log of the calls made on it since the log was
 * last cleared.
 *
 * guard_count not 0 means writes may reach only the sectors from guard_first
 * on; a fail_ counter of n makes the n-th such call from now fail with EIO
 * (a failed write stores nothing, a short one half of it).
 */
struct test_disk {
	uint8_t *bytes;
	uint32_t sector_size;
	uint64_t sectors;
	struct test_call log[TEST_LOG_MAX];
	unsigned calls;
	unsigned reads;
	unsigned writes;
	unsigned flushes;
	uint64_t guard_first;
	uint64_t guard_count;
	struct test_record *record;
	unsigned fail_read;
	unsigned fail_write;
	unsigned fail_flush;
	int short_write;
};

/* Count of failed checks the run reports. */
static int test_failures;

/* Count of checks the run made. */
static unsigned test_checks;

/* The disk behind the fake device, and how the fake answers. */
static struct test_disk *fake_disk;
static int fake_reserve_error;
static int fake_reload_error;
static int fake_read_only;

/* What the command asked of the fake device in the run. */
static int fake_open_flags;
static unsigned fake_reserves;
static unsigned fake_reloads;

static void test_check(int condition, const char *what);
static int test_read(void *context, uint64_t offset, void *data, size_t size);
static int test_write(void *context, uint64_t offset, const void *data, size_t size);
static int test_flush(void *context);
static void test_log(struct test_disk *disk, char op, uint64_t offset, size_t size);
static void test_disk_create(struct test_disk *disk, uint32_t sector_size);
static void test_disk_create_sized(struct test_disk *disk, uint32_t sector_size, uint64_t sectors);
static void test_disk_copy(struct test_disk *disk, const struct test_disk *source);
static void test_disk_destroy(struct test_disk *disk);
static void test_io(struct test_disk *disk, struct dp_io *io);
static int test_make_table(struct test_disk *disk);
static void test_expect(const struct test_disk *disk, unsigned at, char op, uint64_t lba, uint64_t sectors);
static void test_write_order(uint32_t sector_size);
static void test_repair_order(uint32_t sector_size);
static uint32_t test_get32(const uint8_t *p);
static uint64_t test_get64(const uint8_t *p);
static void test_put32(uint8_t *p, uint32_t value);
static void test_put64(uint8_t *p, uint64_t value);
static uint64_t test_blocks(const struct test_disk *disk);
static uint64_t test_header_lba(const struct test_disk *disk, unsigned index);
static uint64_t test_entries_lba(const struct test_disk *disk, unsigned index);
static uint8_t *test_sector_at(const struct test_disk *disk, uint64_t lba);
static void test_seal(const struct test_disk *disk, unsigned index);
static void test_fill_data(struct test_disk *disk);
static void test_base(struct test_disk *disk, uint32_t sector_size);
static void test_damage(struct test_disk *disk, unsigned index, enum test_damage damage);
static void test_scenario(struct test_disk *disk, uint32_t sector_size, enum test_scenario scenario);
static unsigned test_source_of(enum test_scenario scenario);
static void test_verdict(struct test_disk *disk, enum dp_repair_verdict verdict, int refusal, const char *what);
static void test_states(struct test_disk *disk, enum dp_copy_state primary, enum dp_copy_state backup, const char *what);
static void test_rows_damage(uint32_t sector_size);
static void test_rows_mbr(uint32_t sector_size);
static void test_rows_size(uint32_t sector_size);
static void test_rows_layout(uint32_t sector_size);
static void test_rows_place(uint32_t sector_size);
static void test_relay(struct test_disk *disk, unsigned index, uint32_t slots, uint32_t entry_size, uint64_t entries_lba);
static void test_repairs(uint32_t sector_size);
static void test_repair_one(struct test_disk *disk, unsigned source, const char *what);
static void test_power_loss(uint32_t sector_size);
static void test_power_case(const struct test_disk *start, const struct test_disk *current, unsigned source);
static void test_power_variants(const struct test_disk *start, const struct test_record *record, unsigned source);
static void test_interrupted_edit(uint32_t sector_size);
static void test_failures_of_writes(uint32_t sector_size);
static void test_refused_writes(uint32_t sector_size);
static void test_apply(struct test_disk *disk, const struct test_record *record, const unsigned char *chosen);
static int test_same_outside(const struct test_disk *disk, const struct test_disk *other, uint64_t first, uint64_t count);
static uint32_t test_random(uint32_t *state);
static int test_command(const char *directory, const char *line, const char *answer);
static int test_output_find(const char *directory, const char *text);
static int test_output_has(const char *directory, const char *text);
static void test_arguments(const char *directory);
static void test_report(const char *directory, uint32_t sector_size);
static void test_command_look(const char *directory, uint32_t sector_size);
static void test_command_repair(const char *directory, uint32_t sector_size);
static void test_command_refused(const char *directory, uint32_t sector_size);
static void test_fake(struct test_disk *disk);

int
main(
	int argc,
	char **argv)
{
	uint32_t sizes[2] = { 512U, 4096U };
	unsigned index;

	/* The command's output goes to files in the directory given. */
	if (argc != 2) {
		fprintf(stderr, "usage: diskpart-repair-host-test DIRECTORY\n");
		return 2;
	}

	/* Failed checks are shown even when a later one crashes. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Every check, for both sector sizes. */
	for (index = 0; index < 2; index++) {
		test_write_order(sizes[index]);
		test_repair_order(sizes[index]);
		test_rows_damage(sizes[index]);
		test_rows_mbr(sizes[index]);
		test_rows_size(sizes[index]);
		test_rows_layout(sizes[index]);
		test_rows_place(sizes[index]);
		test_repairs(sizes[index]);
		test_refused_writes(sizes[index]);
		test_failures_of_writes(sizes[index]);
		test_power_loss(sizes[index]);
		test_interrupted_edit(sizes[index]);
		test_report(argv[1], sizes[index]);
		test_command_look(argv[1], sizes[index]);
		test_command_repair(argv[1], sizes[index]);
		test_command_refused(argv[1], sizes[index]);
	}
	test_arguments(argv[1]);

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
	disk->reads++;

	/* A read that was set to fail. */
	if (disk->fail_read != 0 && disk->reads == disk->fail_read)
		return EIO;
	memcpy(data, disk->bytes + offset, size);

	/* Succeeded: the bytes are read. */
	return 0;
}

/* Writes to the disk in memory, refusing a sector outside the guard. */
static int
test_write(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	struct test_disk *disk;
	struct test_sector *sector;
	uint64_t lba;
	size_t done;

	/* The call. */
	disk = context;
	test_log(disk, 'W', offset, size);
	disk->writes++;

	/* A write outside the guarded sectors fails the run. */
	lba = offset / disk->sector_size;
	if (disk->guard_count != 0 &&
	    (lba < disk->guard_first || lba + size / disk->sector_size > disk->guard_first + disk->guard_count)) {
		printf("write at sector %llu, outside the destination\n", (unsigned long long)lba);
		test_check(0, "a write stays in its destination");
		return EIO;
	}

	/* A write that was set to fail, whole or after half of it. */
	if (disk->fail_write != 0 && disk->writes == disk->fail_write) {
		if (disk->short_write)
			memcpy(disk->bytes + offset, data, size / 2);
		return EIO;
	}

	/* Records the sectors for the stops the power test makes. */
	if (disk->record != NULL) {
		for (done = 0; done < size; done += disk->sector_size) {
			sector = &disk->record->sector[disk->record->count];
			sector->lba = (offset + done) / disk->sector_size;
			memcpy(sector->data, (const uint8_t *)data + done, disk->sector_size);
			disk->record->count++;
		}
	}
	memcpy(disk->bytes + offset, data, size);

	/* Succeeded: the bytes are written. */
	return 0;
}

/* Flushes, which memory has nothing to do for. */
static int
test_flush(
	void *context)
{
	struct test_disk *disk;

	/* The call. */
	disk = context;
	test_log(disk, 'F', 0, 0);
	disk->flushes++;

	/* A flush that was set to fail. */
	if (disk->fail_flush != 0 && disk->flushes == disk->fail_flush)
		return EIO;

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
	/* The usual size. */
	test_disk_create_sized(disk, sector_size, TEST_SECTORS);
}

/* Makes a blank disk of the size given. */
static void
test_disk_create_sized(
	struct test_disk *disk,
	uint32_t sector_size,
	uint64_t sectors)
{
	/* The geometry and the memory behind it. */
	memset(disk, 0, sizeof(*disk));
	disk->sector_size = sector_size;
	disk->sectors = sectors;
	disk->bytes = calloc((size_t)sectors, sector_size);
	if (disk->bytes == NULL) {
		printf("fail out of memory\n");
		exit(1);
	}
}

/* Makes a disk with the bytes of another, and nothing set on it. */
static void
test_disk_copy(
	struct test_disk *disk,
	const struct test_disk *source)
{
	size_t bytes;

	/* The same geometry and bytes, with nothing logged or set. */
	memset(disk, 0, sizeof(*disk));
	disk->sector_size = source->sector_size;
	disk->sectors = source->sectors;
	bytes = (size_t)source->sectors * source->sector_size;
	disk->bytes = malloc(bytes);
	if (disk->bytes == NULL) {
		printf("fail out of memory\n");
		exit(1);
	}
	memcpy(disk->bytes, source->bytes, bytes);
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

/*
 * Checks every call a repair makes, for each copy that may be kept: the MBR
 * and the kept copy are only read, and the only two writes are the other
 * copy's entries and then its header.
 */
static void
test_repair_order(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct dp_repair repair;
	struct dp_io io;
	uint64_t blocks;
	uint64_t header[2];
	uint64_t entries[2];
	unsigned source;
	unsigned target;
	int started;
	int error;

	/* Where the two copies lie. */
	blocks = 16384U / sector_size;
	header[0] = 1;
	entries[0] = 2;
	header[1] = TEST_SECTORS - 1U;
	entries[1] = TEST_SECTORS - 1U - blocks;

	/* Differing copies, repaired from each. */
	for (source = 0; source < 2; source++) {
		target = 1U - source;
		test_scenario(&disk, sector_size, TEST_DIFFERENT_PARTITIONS);
		test_io(&disk, &io);
		error = dp_inspect(&repair, &io);
		test_check(error == 0, "the table is looked at");
		disk.calls = 0;
		error = dp_repair_write(&repair, source, &started);
		test_check(error == 0 && started == 1, "the repair is made");

		/* The compares before, the write, the readback and the last look. */
		test_expect(&disk, 0, 'R', 0, 1);
		test_expect(&disk, 1, 'R', header[source], 1);
		test_expect(&disk, 2, 'R', entries[source], blocks);
		test_expect(&disk, 3, 'W', entries[target], blocks);
		test_expect(&disk, 4, 'W', header[target], 1);
		test_check(disk.log[5].op == 'F', "the copy is flushed");
		test_expect(&disk, 6, 'R', header[target], 1);
		test_expect(&disk, 7, 'R', entries[target], blocks);
		test_expect(&disk, 8, 'R', header[source], 1);
		test_expect(&disk, 9, 'R', entries[source], blocks);
		test_check(disk.calls == 10U, "a repair makes no other call");
		dp_repair_free(&repair);
		test_disk_destroy(&disk);
	}
}

/* Reads a little-endian 32-bit value. */
static uint32_t
test_get32(
	const uint8_t *p)
{
	/* The four bytes, the lowest first. */
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Reads a little-endian 64-bit value. */
static uint64_t
test_get64(
	const uint8_t *p)
{
	/* The low word, then the high one. */
	return test_get32(p) | (uint64_t)test_get32(p + 4) << 32;
}

/* Stores a little-endian 32-bit value. */
static void
test_put32(
	uint8_t *p,
	uint32_t value)
{
	/* The four bytes, the lowest first. */
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

/* Stores a little-endian 64-bit value. */
static void
test_put64(
	uint8_t *p,
	uint64_t value)
{
	/* The low word, then the high one. */
	test_put32(p, (uint32_t)value);
	test_put32(p + 4, (uint32_t)(value >> 32));
}

/* The sectors a 16-KiB entry array takes. */
static uint64_t
test_blocks(
	const struct test_disk *disk)
{
	/* 128 entries of 128 bytes. */
	return 16384U / disk->sector_size;
}

/* Where the header of a copy lies. */
static uint64_t
test_header_lba(
	const struct test_disk *disk,
	unsigned index)
{
	/* The primary in sector 1, the backup in the last sector. */
	if (index == 0)
		return 1;

	/* The backup. */
	return disk->sectors - 1;
}

/* Where the entry array of a copy lies, for 128 entries. */
static uint64_t
test_entries_lba(
	const struct test_disk *disk,
	unsigned index)
{
	/* The primary from sector 2, the backup just below its header. */
	if (index == 0)
		return 2;

	/* The backup. */
	return disk->sectors - 1 - test_blocks(disk);
}

/* The bytes of one sector. */
static uint8_t *
test_sector_at(
	const struct test_disk *disk,
	uint64_t lba)
{
	/* The sector's place in the memory. */
	return disk->bytes + lba * disk->sector_size;
}

/* Recomputes the checksums of a copy from its header and entries. */
static void
test_seal(
	const struct test_disk *disk,
	unsigned index)
{
	uint8_t *header;
	uint8_t *entries;
	size_t bytes;
	uint32_t size;

	/* The header says where the array is and how large. */
	header = test_sector_at(disk, test_header_lba(disk, index));
	entries = test_sector_at(disk, test_get64(header + 72));
	bytes = (size_t)test_get32(header + 80) * test_get32(header + 84);

	/* The array's checksum, then the header's over its size. */
	test_put32(header + 88, dp_crc32(entries, bytes));
	size = test_get32(header + 12);
	test_put32(header + 16, 0);
	test_put32(header + 16, dp_crc32(header, size));
}

/* Puts a pattern in every data sector, so that a stray write is seen. */
static void
test_fill_data(
	struct test_disk *disk)
{
	uint64_t lba;
	uint64_t first;
	uint64_t last;

	/* The usable area of a 128-entry table. */
	first = 2 + test_blocks(disk);
	last = disk->sectors - 2 - test_blocks(disk);
	for (lba = first; lba <= last; lba++)
		memset(test_sector_at(disk, lba), (int)(lba % 251U) + 1, disk->sector_size);
}

/* Makes a disk with a good table of two partitions and patterned data. */
static void
test_base(
	struct test_disk *disk,
	uint32_t sector_size)
{
	int error;

	/* The disk, its table and its data. */
	test_disk_create(disk, sector_size);
	error = test_make_table(disk);
	test_check(error == 0, "the base table is made");
	test_fill_data(disk);
}

/* Damages one copy of the base table. */
static void
test_damage(
	struct test_disk *disk,
	unsigned index,
	enum test_damage damage)
{
	uint8_t *header;
	uint8_t *entries;

	/* The copy's sectors. */
	header = test_sector_at(disk, test_header_lba(disk, index));
	entries = test_sector_at(disk, test_entries_lba(disk, index));

	/* The kind of damage. */
	switch (damage) {
	case TEST_DAMAGE_HEADER:
		/* A byte of the disk's GUID, so the header's checksum fails. */
		header[60] ^= 1U;
		break;
	case TEST_DAMAGE_ENTRIES:
		/* A byte of the first entry, so the array's checksum fails. */
		entries[5] ^= 1U;
		break;
	case TEST_DAMAGE_RECORDS:
		/* The second partition over the first, with checksums that hold. */
		memcpy(entries + 128 + 32, entries + 32, 8);
		test_seal(disk, index);
		break;
	case TEST_DAMAGE_ZERO:
		/* The header and the array wiped. */
		memset(header, 0, disk->sector_size);
		memset(entries, 0, (size_t)test_blocks(disk) * disk->sector_size);
		break;
	}
}

/* Makes the disk of a repair scenario. */
static void
test_scenario(
	struct test_disk *disk,
	uint32_t sector_size,
	enum test_scenario scenario)
{
	uint8_t *header;
	uint8_t *entries;
	unsigned index;

	/* The good table. */
	test_base(disk, sector_size);

	/* One copy damaged. */
	if (scenario < TEST_DIFFERENT_PARTITIONS) {
		index = 0;
		if (scenario >= TEST_BACKUP_HEADER)
			index = 1;
		test_damage(disk, index, (enum test_damage)((unsigned)scenario % 4U));
		return;
	}

	/* Two good copies that differ: the backup loses a partition or gets another GUID. */
	header = test_sector_at(disk, test_header_lba(disk, 1));
	entries = test_sector_at(disk, test_entries_lba(disk, 1));
	if (scenario == TEST_DIFFERENT_PARTITIONS)
		memset(entries + 128, 0, 128);
	else
		header[56] ^= 1U;
	test_seal(disk, 1);
}

/* The copy a scenario is repaired from. */
static unsigned
test_source_of(
	enum test_scenario scenario)
{
	/* A damaged copy is repaired from the other one; differing ones from either. */
	if (scenario < TEST_BACKUP_HEADER)
		return 1;

	/* The primary. */
	return 0;
}

/* Inspects a disk and checks the verdict and that nothing was written. */
static void
test_verdict(
	struct test_disk *disk,
	enum dp_repair_verdict verdict,
	int refusal,
	const char *what)
{
	struct test_disk before;
	struct dp_repair repair;
	struct dp_io io;
	int error;
	int same;

	/* The disk as it was. */
	test_disk_copy(&before, disk);

	/* The look. */
	test_io(disk, &io);
	disk->writes = 0;
	disk->flushes = 0;
	error = dp_inspect(&repair, &io);
	test_check(error == 0, what);
	if (error == 0) {
		if (repair.verdict != verdict)
			printf("%s: verdict %d, wanted %d\n", what, (int)repair.verdict, (int)verdict);
		test_check(repair.verdict == verdict, what);
		if (verdict == DP_REPAIR_REFUSED) {
			if (repair.refusal != refusal)
				printf("%s: refusal %d, wanted %d\n", what, repair.refusal, refusal);
			test_check(repair.refusal == refusal, what);
			test_check(repair.reason != NULL, what);
		}
		dp_repair_free(&repair);
	}

	/* Looking writes and flushes nothing and changes no byte. */
	test_check(disk->writes == 0 && disk->flushes == 0, "inspecting writes nothing");
	same = memcmp(before.bytes, disk->bytes, (size_t)disk->sectors * disk->sector_size);
	test_check(same == 0, "inspecting changes no byte");
	test_disk_destroy(&before);
}

/* Checks the state dp_inspect gives each copy. */
static void
test_states(
	struct test_disk *disk,
	enum dp_copy_state primary,
	enum dp_copy_state backup,
	const char *what)
{
	struct dp_repair repair;
	struct dp_io io;
	int error;

	/* The look. */
	test_io(disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, what);
	if (error != 0)
		return;
	if (repair.state[0] != primary || repair.state[1] != backup)
		printf("%s: states %d %d\n", what, (int)repair.state[0], (int)repair.state[1]);
	test_check(repair.state[0] == primary && repair.state[1] == backup, what);
	dp_repair_free(&repair);
}

/* The copies' states and the verdicts they give. */
static void
test_rows_damage(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct dp_repair repair;
	struct dp_io io;
	unsigned index;
	unsigned damage;
	enum dp_copy_state state[4];
	enum dp_copy_state primary;
	enum dp_copy_state backup;
	int error;

	/* What each damage is called. */
	state[TEST_DAMAGE_HEADER] = DP_COPY_HEADER_BAD;
	state[TEST_DAMAGE_ENTRIES] = DP_COPY_ENTRIES_BAD;
	state[TEST_DAMAGE_RECORDS] = DP_COPY_RECORDS_BAD;
	state[TEST_DAMAGE_ZERO] = DP_COPY_HEADER_BAD;

	/* A good table agrees with itself. */
	test_base(&disk, sector_size);
	test_states(&disk, DP_COPY_VALID, DP_COPY_VALID, "a good table is valid twice");
	test_verdict(&disk, DP_REPAIR_SAME, 0, "a good table has nothing to repair");
	test_disk_destroy(&disk);

	/* One damaged copy of each kind. */
	for (index = 0; index < 2; index++) {
		for (damage = 0; damage < 4; damage++) {
			test_base(&disk, sector_size);
			test_damage(&disk, index, (enum test_damage)damage);
			primary = DP_COPY_VALID;
			backup = DP_COPY_VALID;
			if (index == 0)
				primary = state[damage];
			else
				backup = state[damage];
			test_states(&disk, primary, backup, "a damaged copy is named");
			test_verdict(&disk, DP_REPAIR_ONE, 0, "one damaged copy is repairable");
			test_disk_destroy(&disk);
		}
	}

	/* Both damaged: nothing to copy from. */
	test_base(&disk, sector_size);
	test_damage(&disk, 0, TEST_DAMAGE_HEADER);
	test_damage(&disk, 1, TEST_DAMAGE_ENTRIES);
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "two damaged copies are refused");
	test_disk_destroy(&disk);

	/* Both good and different. */
	test_scenario(&disk, sector_size, TEST_DIFFERENT_PARTITIONS);
	test_verdict(&disk, DP_REPAIR_DIFFERENT, 0, "differing copies are different");
	test_disk_destroy(&disk);
	test_scenario(&disk, sector_size, TEST_DIFFERENT_DISK_UUID);
	test_verdict(&disk, DP_REPAIR_DIFFERENT, 0, "a differing disk GUID is different");
	test_disk_destroy(&disk);

	/* A copy that cannot be read is refused, whichever read fails. */
	for (index = 2; index <= 3; index++) {
		test_base(&disk, sector_size);
		test_io(&disk, &io);
		disk.reads = 0;
		disk.fail_read = index;
		error = dp_inspect(&repair, &io);
		test_check(error == 0, "an unreadable copy is looked at");
		if (error == 0) {
			test_check(repair.state[0] == DP_COPY_UNREADABLE && repair.read_error[0] == EIO, "the copy cannot be read");
			test_check(repair.verdict == DP_REPAIR_REFUSED && repair.refusal == EIO, "an unreadable copy is refused");
			dp_repair_free(&repair);
		}
		test_disk_destroy(&disk);
	}

	/* The MBR that cannot be read leaves nothing to look at. */
	test_base(&disk, sector_size);
	test_io(&disk, &io);
	disk.reads = 0;
	disk.fail_read = 1;
	error = dp_inspect(&repair, &io);
	test_check(error == EIO, "an unreadable MBR is an error");
	test_disk_destroy(&disk);
}

/* The protective MBR's refusals. */
static void
test_rows_mbr(
	uint32_t sector_size)
{
	struct test_disk disk;
	uint8_t *mbr;

	/* A blank disk. */
	test_disk_create(&disk, sector_size);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a blank disk is no GPT");
	test_disk_destroy(&disk);

	/* An MBR disk. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	mbr[446 + 4] = 0x83;
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "an MBR disk is no GPT");
	test_disk_destroy(&disk);

	/* A protective MBR without its signature. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	mbr[510] = 0;
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "a missing signature is damage");
	test_disk_destroy(&disk);

	/* A protective record with a status byte, a wrong start or no length. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	mbr[446] = 0x80;
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "a marked protective record is damage");
	mbr[446] = 0;
	test_put32(mbr + 446 + 8, 2);
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "a protective record not at 1 is damage");
	test_put32(mbr + 446 + 8, 1);
	test_put32(mbr + 446 + 12, 0);
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "an empty protective record is damage");
	test_disk_destroy(&disk);

	/* Two protective records. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	memcpy(mbr + 462, mbr + 446, 16);
	test_verdict(&disk, DP_REPAIR_REFUSED, EINVAL, "two protective records are damage");
	test_disk_destroy(&disk);

	/* A hybrid MBR. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	mbr[462 + 4] = 0x83;
	test_put32(mbr + 462 + 8, 64);
	test_put32(mbr + 462 + 12, 64);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a hybrid MBR is refused");
	test_disk_destroy(&disk);

	/* A protective length that is not the disk's, and the largest one. */
	test_base(&disk, sector_size);
	mbr = test_sector_at(&disk, 0);
	test_put32(mbr + 446 + 12, 100);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a wrong protective length is refused");
	test_put32(mbr + 446 + 12, UINT32_MAX);
	test_verdict(&disk, DP_REPAIR_SAME, 0, "the largest protective length is taken");
	test_disk_destroy(&disk);
}

/* Tables made for a disk of another size, which are never repaired. */
static void
test_rows_size(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct test_disk other;
	struct dp_repair repair;
	struct dp_io io;
	uint64_t half;
	uint8_t *header;
	unsigned source;
	int started;
	int error;
	int named;

	/* A smaller disk's table on a larger disk that still has its old backup. */
	test_base(&disk, sector_size);
	half = TEST_SECTORS / 2U;
	test_disk_create_sized(&other, sector_size, half);
	error = test_make_table(&other);
	test_check(error == 0, "the smaller table is made");
	test_put32(test_sector_at(&other, 0) + 446 + 12, UINT32_MAX);
	memcpy(disk.bytes, other.bytes, (size_t)half * sector_size);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a smaller disk's table is refused");

	/* The same without any backup at the end. */
	memset(test_sector_at(&disk, TEST_SECTORS - 1U), 0, sector_size);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a smaller disk's table is refused without a backup");
	test_disk_destroy(&other);
	test_disk_destroy(&disk);

	/* A larger disk's table on a disk with a good old backup at its end. */
	test_base(&disk, sector_size);
	test_disk_create_sized(&other, sector_size, TEST_SECTORS * 2U);
	error = test_make_table(&other);
	test_check(error == 0, "the larger table is made");
	test_put32(test_sector_at(&other, 0) + 446 + 12, UINT32_MAX);
	memcpy(disk.bytes, other.bytes, (size_t)(2 + test_blocks(&disk)) * sector_size);
	test_states(&disk, DP_COPY_HEADER_BAD, DP_COPY_VALID, "the larger disk's primary does not fit");
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a larger disk's table is refused");

	/* Neither copy can be chosen, and not one byte is written. */
	test_io(&disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "the larger table is looked at");
	if (error == 0) {
		named = 0;
		if (repair.reason != NULL && strstr(repair.reason, "another size") != NULL)
			named = 1;
		test_check(named, "the refusal says the table is another size's");
		disk.writes = 0;
		for (source = 0; source < 2; source++) {
			error = dp_repair_write(&repair, source, &started);
			test_check(error == EINVAL && started == 0, "a refused table is not written");
		}
		test_check(disk.writes == 0, "a refused table writes no byte");
		dp_repair_free(&repair);
	}

	/* A primary that only says it is for another size without a good checksum is damage. */
	header = test_sector_at(&disk, 1);
	header[60] ^= 1U;
	test_verdict(&disk, DP_REPAIR_ONE, 0, "a header without a good checksum says nothing");
	test_disk_destroy(&other);
	test_disk_destroy(&disk);
}

/*
 * Moves a copy's entries to another sector with another slot count or entry
 * size, keeping the two partitions, and reseals it.
 */
static void
test_relay(
	struct test_disk *disk,
	unsigned index,
	uint32_t slots,
	uint32_t entry_size,
	uint64_t entries_lba)
{
	uint8_t *header;
	uint8_t *array;
	uint8_t old[256];
	size_t bytes;

	/* The two entries in use. */
	header = test_sector_at(disk, test_header_lba(disk, index));
	memcpy(old, test_sector_at(disk, test_get64(header + 72)), sizeof(old));

	/* The new array, cleared, with them at their new places. */
	bytes = (size_t)slots * entry_size;
	array = test_sector_at(disk, entries_lba);
	memset(array, 0, (bytes + disk->sector_size - 1) / disk->sector_size * disk->sector_size);
	memcpy(array, old, 128);
	memcpy(array + entry_size, old + 128, 128);

	/* The header says where and how large, and is resealed. */
	test_put64(header + 72, entries_lba);
	test_put32(header + 80, slots);
	test_put32(header + 84, entry_size);
	test_seal(disk, index);
}

/* Layouts the writer does not copy. */
static void
test_rows_layout(
	uint32_t sector_size)
{
	struct test_disk disk;
	uint8_t *header;
	uint64_t few_lba;

	/* A header of another size. */
	test_base(&disk, sector_size);
	header = test_sector_at(&disk, test_header_lba(&disk, 1));
	test_put32(header + 12, 96);
	test_seal(&disk, 1);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a longer header is refused");
	test_disk_destroy(&disk);

	/* Entries of another size. */
	test_base(&disk, sector_size);
	test_relay(&disk, 0, 64, 256, 2);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "larger entries are refused");
	test_disk_destroy(&disk);

	/* An array that is not a whole number of sectors. */
	test_base(&disk, sector_size);
	few_lba = TEST_SECTORS - 2U;
	test_relay(&disk, 0, 2, 128, 2);
	test_relay(&disk, 1, 2, 128, few_lba);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "an array of part of a sector is refused");
	test_disk_destroy(&disk);

	/* A backup whose larger array would not fit where the primary's goes. */
	test_base(&disk, sector_size);
	header = test_sector_at(&disk, test_header_lba(&disk, 0));
	test_put64(header + 40, 3 + test_blocks(&disk));
	test_put64(header + 48, 1500);
	test_seal(&disk, 0);
	header = test_sector_at(&disk, test_header_lba(&disk, 1));
	test_put64(header + 40, 3 + test_blocks(&disk));
	test_put64(header + 48, 1500);
	test_relay(&disk, 1, 256, 128, TEST_SECTORS - 1U - 2U * test_blocks(&disk));
	test_states(&disk, DP_COPY_VALID, DP_COPY_VALID, "the larger backup is valid");
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a backup too large for the primary's place is refused");
	test_disk_destroy(&disk);
}

/* Entry arrays that are not in their usual place. */
static void
test_rows_place(
	uint32_t sector_size)
{
	struct test_disk disk;
	uint8_t *header;
	uint64_t gap;

	/* A valid primary whose array is higher up. */
	test_base(&disk, sector_size);
	header = test_sector_at(&disk, 1);
	test_put64(header + 40, 3 + test_blocks(&disk));
	test_seal(&disk, 0);
	test_relay(&disk, 0, 128, 128, 3);
	header = test_sector_at(&disk, test_header_lba(&disk, 1));
	test_put64(header + 40, 3 + test_blocks(&disk));
	test_seal(&disk, 1);
	test_states(&disk, DP_COPY_VALID, DP_COPY_VALID, "a higher primary array is valid");
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a primary array not at 2 is refused");

	/* The same header damaged: its signature and place are still believed. */
	header = test_sector_at(&disk, 1);
	header[60] ^= 1U;
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a damaged header pointing elsewhere is refused");

	/* Without the signature the header says nothing. */
	header[0] = 0;
	test_verdict(&disk, DP_REPAIR_ONE, 0, "a header without a signature says nothing");
	test_disk_destroy(&disk);

	/* A backup array with a gap below its header. */
	test_base(&disk, sector_size);
	gap = TEST_SECTORS - 1U - test_blocks(&disk) - 8U;
	header = test_sector_at(&disk, test_header_lba(&disk, 1));
	test_put64(header + 48, gap - 8U);
	test_seal(&disk, 1);
	test_relay(&disk, 1, 128, 128, gap);
	test_verdict(&disk, DP_REPAIR_REFUSED, EOPNOTSUPP, "a backup array away from the end is refused");
	test_disk_destroy(&disk);
}

/* Says whether two disks agree outside a run of sectors. */
static int
test_same_outside(
	const struct test_disk *disk,
	const struct test_disk *other,
	uint64_t first,
	uint64_t count)
{
	size_t before;
	size_t after;
	size_t total;
	int differs;

	/* The sectors below the run. */
	before = (size_t)first * disk->sector_size;
	differs = memcmp(disk->bytes, other->bytes, before);
	if (differs != 0)
		return 0;

	/* The sectors above it. */
	after = (size_t)(first + count) * disk->sector_size;
	total = (size_t)disk->sectors * disk->sector_size;
	differs = memcmp(disk->bytes + after, other->bytes + after, total - after);
	if (differs != 0)
		return 0;

	/* Nothing else differs. */
	return 1;
}

/* Repairs a disk from one copy and checks what is on it afterwards. */
static void
test_repair_one(
	struct test_disk *disk,
	unsigned source,
	const char *what)
{
	struct test_disk before;
	struct dp_repair repair;
	struct dp_table table;
	struct dp_io io;
	uint64_t first;
	uint64_t count;
	uint64_t source_entries;
	uint64_t target;
	size_t bytes;
	size_t at;
	int started;
	int error;
	int same;

	/* The disk as it was. */
	test_disk_copy(&before, disk);
	test_io(disk, &io);

	/* The destination: the other copy's header and array. */
	target = 1U - source;
	first = test_entries_lba(disk, (unsigned)target);
	if (target == 0)
		first = 1;
	count = test_blocks(disk) + 1;

	/* The repair, with every write kept to the destination. */
	error = dp_inspect(&repair, &io);
	test_check(error == 0, what);
	if (error != 0) {
		test_disk_destroy(&before);
		return;
	}
	disk->guard_first = first;
	disk->guard_count = count;
	error = dp_repair_write(&repair, source, &started);
	disk->guard_count = 0;
	if (error != 0)
		printf("%s: %d\n", what, error);
	test_check(error == 0 && started == 1, what);
	dp_repair_free(&repair);

	/* Nothing outside the destination changed. */
	same = test_same_outside(disk, &before, first, count);
	test_check(same, "the MBR, the source copy and the data are unchanged");

	/* The table loads whole and both copies hold the source's entries. */
	error = dp_load(&table, &io);
	test_check(error == 0, "the repaired table loads");
	if (error == 0 && table.restrictions != 0) {
		/* A copy is still bad, so there is only one array to look at. */
		test_check(0, "the repaired table has no restriction");
		dp_free(&table);
	} else if (error == 0) {
		bytes = table.copy[0].bytes;
		source_entries = test_entries_lba(&before, source);
		same = memcmp(table.copy[0].entries, test_sector_at(&before, source_entries), bytes);
		test_check(same == 0, "the primary holds the source's entries");
		same = memcmp(table.copy[1].entries, test_sector_at(&before, source_entries), bytes);
		test_check(same == 0, "the backup holds the source's entries");
		dp_free(&table);
	}

	/* The new header holds nothing past its 92 bytes. */
	for (at = 92; at < disk->sector_size; at++) {
		if (test_sector_at(disk, test_header_lba(disk, (unsigned)target))[at] != 0)
			break;
	}
	test_check(at == disk->sector_size, "the new header is zero past 92 bytes");
	test_disk_destroy(&before);
}

/* Repairs each scenario from the copy that is kept. */
static void
test_repairs(
	uint32_t sector_size)
{
	struct test_disk disk;
	unsigned scenario;
	unsigned source;

	/* Each damaged copy, and each way of differing. */
	for (scenario = 0; scenario < TEST_SCENARIOS; scenario++) {
		source = test_source_of((enum test_scenario)scenario);
		test_scenario(&disk, sector_size, (enum test_scenario)scenario);

		/* Old bytes past the source header's 92 are not carried over. */
		test_sector_at(&disk, test_header_lba(&disk, source))[200] = 0x5a;
		test_repair_one(&disk, source, "the copy is repaired");
		test_disk_destroy(&disk);
	}

	/* Differing copies repaired the other way round. */
	for (scenario = TEST_DIFFERENT_PARTITIONS; scenario < TEST_SCENARIOS; scenario++) {
		test_scenario(&disk, sector_size, (enum test_scenario)scenario);
		test_repair_one(&disk, 1, "the primary is repaired from the backup");
		test_disk_destroy(&disk);
	}
}

/* Writes that dp_repair_write does not make. */
static void
test_refused_writes(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct dp_repair repair;
	struct dp_io io;
	uint64_t changed[3];
	unsigned index;
	int started;
	int error;

	/* Copies that agree are not written. */
	test_base(&disk, sector_size);
	test_io(&disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "a good table is looked at");
	disk.writes = 0;
	error = dp_repair_write(&repair, 0, &started);
	test_check(error == EINVAL && started == 0, "agreeing copies are not written");
	dp_repair_free(&repair);
	test_disk_destroy(&disk);

	/* A damaged copy is not written from, and there are only two. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_ENTRIES);
	test_io(&disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "a damaged table is looked at");
	disk.writes = 0;
	error = dp_repair_write(&repair, 0, &started);
	test_check(error == EINVAL && started == 0, "a damaged copy is not the source");
	error = dp_repair_write(&repair, 2, &started);
	test_check(error == EINVAL && started == 0, "there is no third copy");
	test_check(disk.writes == 0, "none of it is written");
	dp_repair_free(&repair);

	/* The MBR, the source header and the source entries changed since the look. */
	changed[0] = 0;
	changed[1] = test_header_lba(&disk, 1);
	changed[2] = test_entries_lba(&disk, 1);
	for (index = 0; index < 3; index++) {
		error = dp_inspect(&repair, &io);
		test_check(error == 0, "the table is looked at again");
		test_sector_at(&disk, changed[index])[100] ^= 1U;
		disk.writes = 0;
		error = dp_repair_write(&repair, 1, &started);
		test_check(error == EBUSY && started == 0, "a change since the look is refused");
		test_check(disk.writes == 0, "nothing is written after a change");
		test_sector_at(&disk, changed[index])[100] ^= 1U;
		dp_repair_free(&repair);
	}

	/* Without a write function nothing is written. */
	io.write = NULL;
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "a read-only look works");
	error = dp_repair_write(&repair, 1, &started);
	test_check(error == EINVAL && started == 0, "a read-only disk is not written");
	dp_repair_free(&repair);
	test_disk_destroy(&disk);
}

/* Each write, flush and read of a repair failing, and a short write. */
static void
test_failures_of_writes(
	uint32_t sector_size)
{
	struct test_disk disk;
	struct test_disk before;
	struct dp_repair repair;
	struct dp_io io;
	uint64_t first;
	uint64_t count;
	unsigned kind;
	unsigned at;
	unsigned totals[4];
	int started;
	int error;
	int same;

	/* Counts the calls of one repair of the primary from the backup. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_RECORDS);
	test_io(&disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "the table is looked at");
	disk.reads = 0;
	disk.writes = 0;
	disk.flushes = 0;
	error = dp_repair_write(&repair, 1, &started);
	test_check(error == 0, "the repair works");
	totals[0] = disk.writes;
	totals[1] = disk.writes;
	totals[2] = disk.flushes;
	totals[3] = disk.reads;
	test_check(totals[0] == 2U && totals[2] == 1U && totals[3] == 7U, "a repair writes twice, flushes once and reads seven times");
	dp_repair_free(&repair);
	test_disk_destroy(&disk);

	/* Fails each: 0 a write, 1 a short write, 2 a flush, 3 a read. */
	first = 1;
	for (kind = 0; kind < 4; kind++) {
		for (at = 1; at <= totals[kind]; at++) {
			test_scenario(&disk, sector_size, TEST_PRIMARY_RECORDS);
			test_disk_copy(&before, &disk);
			count = test_blocks(&disk) + 1;
			test_io(&disk, &io);
			error = dp_inspect(&repair, &io);
			test_check(error == 0, "the table is looked at");
			disk.reads = 0;
			disk.writes = 0;
			disk.flushes = 0;
			if (kind < 2)
				disk.fail_write = at;
			if (kind == 1)
				disk.short_write = 1;
			if (kind == 2)
				disk.fail_flush = at;
			if (kind == 3)
				disk.fail_read = at;
			disk.guard_first = first;
			disk.guard_count = count;
			error = dp_repair_write(&repair, 1, &started);
			test_check(error != 0, "a failed call fails the repair");
			same = test_same_outside(&disk, &before, first, count);
			test_check(same, "a failed repair leaves the rest of the disk");
			dp_repair_free(&repair);
			test_disk_destroy(&before);
			test_disk_destroy(&disk);
		}
	}
}

/* Puts the chosen sectors of a recorded run of writes on a disk. */
static void
test_apply(
	struct test_disk *disk,
	const struct test_record *record,
	const unsigned char *chosen)
{
	unsigned index;

	/* Each chosen sector, in the order written. */
	for (index = 0; index < record->count; index++) {
		if (chosen[index])
			memcpy(test_sector_at(disk, record->sector[index].lba), record->sector[index].data, disk->sector_size);
	}
}

/* Gives a repeatable random number. */
static uint32_t
test_random(
	uint32_t *state)
{
	uint32_t value;

	/* Xorshift. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;

	/* The next number. */
	return value;
}

/*
 * Checks a disk on which a repair from source stopped part way: the source
 * copy and the rest of the disk are as at start, the tool still accepts the
 * disk, the destination is old or new where valid, and repairing again ends
 * with two copies that agree.
 */
static void
test_power_case(
	const struct test_disk *start,
	const struct test_disk *current,
	unsigned source)
{
	struct test_disk disk;
	struct dp_repair repair;
	struct dp_table table;
	struct dp_io io;
	uint64_t first;
	uint64_t count;
	uint64_t source_entries;
	uint64_t target_entries;
	size_t bytes;
	unsigned target;
	int same;
	int old;
	int new;
	int started;
	int error;

	/* Only the destination may differ from the start. */
	target = 1U - source;
	first = test_entries_lba(start, target);
	if (target == 0)
		first = 1;
	count = test_blocks(start) + 1;
	same = test_same_outside(current, start, first, count);
	test_check(same, "the source, the MBR and the data survive a stop");

	/* The tool still looks at it and finds something it may do. */
	test_disk_copy(&disk, current);
	test_io(&disk, &io);
	error = dp_inspect(&repair, &io);
	test_check(error == 0, "a stopped disk is looked at");
	if (error != 0) {
		test_disk_destroy(&disk);
		return;
	}
	test_check(repair.verdict != DP_REPAIR_REFUSED, "a stopped disk is not refused");
	test_check(repair.state[source] == DP_COPY_VALID, "the source copy stays valid");

	/* A valid destination is the old one or the new one. */
	source_entries = test_entries_lba(start, source);
	target_entries = test_entries_lba(start, target);
	bytes = 16384U;
	if (repair.state[target] == DP_COPY_VALID) {
		old = memcmp(repair.view[target].copy[target].entries, test_sector_at(start, target_entries), bytes);
		new = memcmp(repair.view[target].copy[target].entries, test_sector_at(start, source_entries), bytes);
		test_check(old == 0 || new == 0, "a valid destination is old or new");
	}

	/* A table that loads shows the source's entries or the old ones. */
	error = dp_load(&table, &io);
	if (error == 0) {
		old = memcmp(table.edited, test_sector_at(start, target_entries), bytes);
		new = memcmp(table.edited, test_sector_at(start, source_entries), bytes);
		test_check(old == 0 || new == 0, "a loaded table is old or new");
		dp_free(&table);
	}

	/* The same repair again ends with agreeing copies. */
	if (repair.verdict != DP_REPAIR_SAME) {
		error = dp_repair_write(&repair, source, &started);
		test_check(error == 0, "the repair works again");
	}
	dp_repair_free(&repair);
	error = dp_inspect(&repair, &io);
	test_check(error == 0 && repair.verdict == DP_REPAIR_SAME, "the second repair leaves agreeing copies");
	if (error == 0)
		dp_repair_free(&repair);
	test_disk_destroy(&disk);
}

/*
 * Tries every way a recorded repair can have reached the disk: a run of its
 * first sectors, all but one, only one, only the header, only the entries,
 * and random subsets (a device may reorder before the flush).
 */
static void
test_power_variants(
	const struct test_disk *start,
	const struct test_record *record,
	unsigned source)
{
	struct test_disk disk;
	unsigned char chosen[TEST_RECORD_MAX];
	uint32_t random;
	uint64_t header;
	unsigned total;
	unsigned n;
	unsigned k;
	unsigned round;

	/* The destination's header sector, which tells header from entries. */
	total = record->count;
	header = test_header_lba(start, 1U - source);

	/* The first n sectors, for every n. */
	for (n = 0; n <= total; n++) {
		for (k = 0; k < total; k++)
			chosen[k] = k < n;
		test_disk_copy(&disk, start);
		test_apply(&disk, record, chosen);
		test_power_case(start, &disk, source);
		test_disk_destroy(&disk);
	}

	/* All but one, and only one. */
	for (n = 0; n < total; n++) {
		for (k = 0; k < total; k++)
			chosen[k] = k != n;
		test_disk_copy(&disk, start);
		test_apply(&disk, record, chosen);
		test_power_case(start, &disk, source);
		test_disk_destroy(&disk);
		for (k = 0; k < total; k++)
			chosen[k] = k == n;
		test_disk_copy(&disk, start);
		test_apply(&disk, record, chosen);
		test_power_case(start, &disk, source);
		test_disk_destroy(&disk);
	}

	/* The header alone, and the entries alone. */
	for (n = 0; n < 2; n++) {
		for (k = 0; k < total; k++)
			chosen[k] = (record->sector[k].lba == header) == (n == 0);
		test_disk_copy(&disk, start);
		test_apply(&disk, record, chosen);
		test_power_case(start, &disk, source);
		test_disk_destroy(&disk);
	}

	/* Random subsets from a fixed seed. */
	random = 2463534242U;
	for (round = 0; round < TEST_RANDOM_ROUNDS; round++) {
		for (k = 0; k < total; k++)
			chosen[k] = (test_random(&random) & 1U) != 0;
		test_disk_copy(&disk, start);
		test_apply(&disk, record, chosen);
		test_power_case(start, &disk, source);
		test_disk_destroy(&disk);
	}
}

/* A power loss at every point of the writing of each repair. */
static void
test_power_loss(
	uint32_t sector_size)
{
	struct test_record *record;
	struct test_disk start;
	struct test_disk disk;
	struct dp_repair repair;
	struct dp_io io;
	unsigned scenario;
	unsigned source;
	unsigned last;
	int started;
	int error;

	/* The sectors of one repair. */
	record = calloc(1, sizeof(*record));
	if (record == NULL) {
		test_check(0, "the record is allocated");
		return;
	}

	/* Each scenario, from each copy that may be its source. */
	for (scenario = 0; scenario < TEST_SCENARIOS; scenario++) {
		source = test_source_of((enum test_scenario)scenario);
		last = source;
		if (scenario >= TEST_DIFFERENT_PARTITIONS)
			last = 1;
		for (; source <= last; source++) {
			test_scenario(&start, sector_size, (enum test_scenario)scenario);
			test_disk_copy(&disk, &start);
			test_io(&disk, &io);
			error = dp_inspect(&repair, &io);
			test_check(error == 0, "the table is looked at");
			record->count = 0;
			disk.record = record;
			error = dp_repair_write(&repair, source, &started);
			test_check(error == 0, "the repair is recorded");
			dp_repair_free(&repair);
			test_check(record->count == test_blocks(&disk) + 1, "a repair writes its array and header");
			test_power_variants(&start, record, source);
			test_disk_destroy(&disk);
			test_disk_destroy(&start);
		}
	}
	free(record);
}

/* The repair of every disk that an edit stopped part way can leave. */
static void
test_interrupted_edit(
	uint32_t sector_size)
{
	struct test_record *record;
	struct test_disk base;
	struct test_disk disk;
	struct test_disk stopped;
	struct dp_table table;
	struct dp_repair repair;
	struct dp_io io;
	unsigned char chosen[TEST_RECORD_MAX];
	unsigned source;
	unsigned n;
	unsigned k;
	int started;
	int error;

	/* Records an edit, a deletion, as dp_write makes it. */
	record = calloc(1, sizeof(*record));
	if (record == NULL) {
		test_check(0, "the record is allocated");
		return;
	}
	test_base(&base, sector_size);
	test_disk_copy(&disk, &base);
	test_io(&disk, &io);
	error = dp_load(&table, &io);
	test_check(error == 0, "the table loads");
	error = dp_delete(&table, 2);
	test_check(error == 0, "the partition is deleted");
	disk.record = record;
	error = dp_write(&table, &started);
	test_check(error == 0, "the edit is recorded");
	dp_free(&table);
	test_disk_destroy(&disk);

	/* The disk after each first n sectors of it. */
	for (n = 0; n <= record->count; n++) {
		for (k = 0; k < record->count; k++)
			chosen[k] = k < n;
		test_disk_copy(&stopped, &base);
		test_apply(&stopped, record, chosen);

		/* Repairs it from each copy that is valid. */
		for (source = 0; source < 2; source++) {
			test_disk_copy(&disk, &stopped);
			test_io(&disk, &io);
			error = dp_inspect(&repair, &io);
			test_check(error == 0, "a stopped edit is looked at");
			test_check(repair.verdict != DP_REPAIR_REFUSED, "a stopped edit is not refused");
			if (repair.verdict != DP_REPAIR_SAME && repair.state[source] == DP_COPY_VALID) {
				error = dp_repair_write(&repair, source, &started);
				test_check(error == 0, "a stopped edit is repaired");
				dp_repair_free(&repair);
				error = dp_inspect(&repair, &io);
				test_check(error == 0 && repair.verdict == DP_REPAIR_SAME, "the copies agree afterwards");
			}
			dp_repair_free(&repair);
			test_disk_destroy(&disk);
		}
		test_disk_destroy(&stopped);
	}
	test_disk_destroy(&base);
	free(record);
}

/* Opens the fake device, the only path that exists. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	int differs;

	/* Only the fake disk is there. */
	differs = strcmp(path, "/dev/tdisk");
	if (differs != 0 || fake_disk == NULL) {
		errno = ENOENT;
		return -1;
	}
	fake_open_flags = flags;

	/* The fake's descriptor. */
	return TEST_FD;
}

/* Says the fake descriptor is a block device. */
static int
test_fstat(
	int fd,
	struct stat *st)
{
	/* Only the fake descriptor is known. */
	if (fd != TEST_FD) {
		errno = EBADF;
		return -1;
	}
	memset(st, 0, sizeof(*st));
	st->st_mode = S_IFBLK;

	/* Succeeded. */
	return 0;
}

/* Answers the block device requests the command makes. */
static int
test_ioctl(
	int fd,
	unsigned long request,
	...)
{
	struct kern_block_info *info;
	va_list arguments;

	/* Only the fake descriptor is known. */
	if (fd != TEST_FD) {
		errno = EBADF;
		return -1;
	}

	/* The disk's size. */
	if (request == (unsigned long)BLKGETINFO) {
		va_start(arguments, request);
		info = va_arg(arguments, struct kern_block_info *);
		va_end(arguments);
		snprintf(info->name, sizeof(info->name), "tdisk");
		info->device = 7;
		info->sector_size = fake_disk->sector_size;
		info->sector_count = fake_disk->sectors;
		if (fake_read_only)
			info->flags = KERN_BLOCK_READ_ONLY;
		return 0;
	}

	/* The reservation, as set. */
	if (request == (unsigned long)BLKRESERVE) {
		fake_reserves++;
		if (fake_reserve_error != 0) {
			errno = fake_reserve_error;
			return -1;
		}
		return 0;
	}

	/* The reload, as set. */
	if (request == (unsigned long)BLKREREADPART) {
		fake_reloads++;
		if (fake_reload_error != 0) {
			errno = fake_reload_error;
			return -1;
		}
		return 0;
	}

	/* No other request is expected. */
	errno = EINVAL;
	return -1;
}

/* Reads through the disk's logged read. */
static ssize_t
test_pread(
	int fd,
	void *data,
	size_t size,
	off_t offset)
{
	int error;

	/* The disk behind the descriptor. */
	(void)fd;
	error = test_read(fake_disk, (uint64_t)offset, data, size);
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* The whole read. */
	return (ssize_t)size;
}

/* Writes through the disk's logged, guarded write. */
static ssize_t
test_pwrite(
	int fd,
	const void *data,
	size_t size,
	off_t offset)
{
	int error;

	/* The disk behind the descriptor. */
	(void)fd;
	error = test_write(fake_disk, (uint64_t)offset, data, size);
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* The whole write. */
	return (ssize_t)size;
}

/* Flushes through the disk's flush. */
static int
test_fsync(
	int fd)
{
	int error;

	/* The disk behind the descriptor. */
	(void)fd;
	error = test_flush(fake_disk);
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Closes the fake descriptor. */
static int
test_close(
	int fd)
{
	(void)fd;

	/* Succeeded. */
	return 0;
}

/*
 * Runs one command line, words separated by spaces, with answer on standard
 * input, and keeps what it prints in DIRECTORY/command.log.  Returns its
 * exit status.
 */
static int
test_command(
	const char *directory,
	const char *line,
	const char *answer)
{
	char words[256];
	char path[512];
	char *argument[16];
	char *word;
	FILE *input;
	int count;
	int output;
	int saved_output;
	int saved_error;
	int status;

	/* The words. */
	snprintf(words, sizeof(words), "%s", line);
	count = 0;
	for (word = strtok(words, " "); word != NULL; word = strtok(NULL, " "))
		argument[count++] = word;
	argument[count] = NULL;

	/* The answer the operator types. */
	snprintf(path, sizeof(path), "%s/answer", directory);
	input = fopen(path, "w");
	if (input == NULL)
		return -1;
	fputs(answer, input);
	fclose(input);
	if (freopen(path, "r", stdin) == NULL)
		return -1;

	/* Standard output and error go to the log for the run. */
	snprintf(path, sizeof(path), "%s/command.log", directory);
	output = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (output < 0)
		return -1;
	fflush(stdout);
	fflush(stderr);
	saved_output = dup(STDOUT_FILENO);
	saved_error = dup(STDERR_FILENO);
	dup2(output, STDOUT_FILENO);
	dup2(output, STDERR_FILENO);
	status = diskpart_main(count, argument);
	fflush(stdout);
	fflush(stderr);
	dup2(saved_output, STDOUT_FILENO);
	dup2(saved_error, STDERR_FILENO);
	close(saved_output);
	close(saved_error);
	close(output);
	clearerr(stdout);

	/* The command's exit status. */
	return status;
}

/* Looks for the text in what the last command printed. */
static int
test_output_find(
	const char *directory,
	const char *text)
{
	char path[512];
	static char buffer[65536];
	FILE *log;
	size_t length;

	/* The whole log. */
	snprintf(path, sizeof(path), "%s/command.log", directory);
	log = fopen(path, "r");
	if (log == NULL)
		return 0;
	length = fread(buffer, 1, sizeof(buffer) - 1, log);
	fclose(log);
	buffer[length] = 0;

	/* Whether the text is in it. */
	if (strstr(buffer, text) != NULL)
		return 1;

	/* It is not. */
	return 0;
}

/* Says whether the last command printed the text, and shows the output if not. */
static int
test_output_has(
	const char *directory,
	const char *text)
{
	char path[512];
	char line[256];
	FILE *log;
	int found;

	/* Looks for it. */
	found = test_output_find(directory, text);
	if (found)
		return 1;

	/* Shows what was printed instead. */
	printf("output lacks: %s\n", text);
	snprintf(path, sizeof(path), "%s/command.log", directory);
	log = fopen(path, "r");
	if (log == NULL)
		return 0;
	while (fgets(line, sizeof(line), log) != NULL)
		fputs(line, stdout);
	fclose(log);

	/* It is not there. */
	return 0;
}

/* Puts a scenario's disk behind the fake device, answering as a plain disk. */
static void
test_fake(
	struct test_disk *disk)
{
	/* The disk and the fake's usual answers. */
	fake_disk = disk;
	fake_reserve_error = 0;
	fake_reload_error = 0;
	fake_read_only = 0;
	fake_reserves = 0;
	fake_reloads = 0;
	fake_open_flags = -1;
	disk->reads = 0;
	disk->writes = 0;
	disk->flushes = 0;
}

/* The command lines that are wrong or name no disk. */
static void
test_arguments(
	const char *directory)
{
	const char *wrong[] = {
		"diskpart repair",
		"diskpart repair no/such from",
		"diskpart repair no/such from both",
		"diskpart repair no/such into primary",
		"diskpart repair no/such from primary more",
		"diskpart --machine repair no/such",
	};
	unsigned index;
	int status;

	/* Each is refused with the usage and status 2. */
	fake_disk = NULL;
	for (index = 0; index < sizeof(wrong) / sizeof(wrong[0]); index++) {
		status = test_command(directory, wrong[index], "");
		if (status != 2)
			printf("%s: status %d\n", wrong[index], status);
		test_check(status == 2, "a wrong command line exits 2");
	}

	/* A disk that cannot be named or opened is a failure. */
	status = test_command(directory, "diskpart repair no/such", "");
	test_check(status == 1, "a bad disk name exits 1");
	status = test_command(directory, "diskpart repair no/such from primary", "");
	test_check(status == 1, "a bad disk name with from exits 1");
}

/* The report of two differing copies has both tables, the slots and both commands. */
static void
test_report(
	const char *directory,
	uint32_t sector_size)
{
	struct test_disk disk;
	int status;

	/* The backup lost the second partition. */
	test_scenario(&disk, sector_size, TEST_DIFFERENT_PARTITIONS);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk", "");
	test_check(status == 4, "differing copies exit 4");
	test_check(test_output_has(directory, "Primary copy (sector 1): valid"), "the primary is reported");
	test_check(test_output_has(directory, "Backup copy (sector 2047): valid"), "the backup is reported");
	test_check(test_output_has(directory, "uuid=11111111-2222-4333-8444-555555555552"), "a table is shown");
	test_check(test_output_has(directory, "2 active partitions"), "the primary's table is shown");
	test_check(test_output_has(directory, "1 active partitions"), "the backup's table is shown");
	test_check(test_output_has(directory, "Partition entries differ in slot(s): 2\n"), "the differing slot is named");
	test_check(test_output_has(directory, "the backup is the newer one"), "the order of the writes is told");
	test_check(test_output_has(directory, "diskpart repair tdisk from primary\n"), "one command");
	test_check(test_output_has(directory, "diskpart repair tdisk from backup\n"), "and the other");
	test_disk_destroy(&disk);

	/* Only the headers differ. */
	test_scenario(&disk, sector_size, TEST_DIFFERENT_DISK_UUID);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk", "");
	test_check(status == 4, "differing headers exit 4");
	test_check(test_output_has(directory, "No partition entry differs; the headers do."), "only the headers differ");
	test_disk_destroy(&disk);
}

/* A look without "from": nothing is written, reserved or reloaded. */
static void
test_command_look(
	const char *directory,
	uint32_t sector_size)
{
	struct test_disk disk;
	struct test_disk before;
	int status;
	int same;

	/* A damaged primary: status 4 and the one command. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_ENTRIES);
	test_disk_copy(&before, &disk);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk", "WRITE tdisk:7\n");
	test_check(status == 4, "a repairable disk exits 4");
	test_check(test_output_has(directory, "Primary copy (sector 1): damaged entries"), "the damage is named");
	test_check(test_output_has(directory, "diskpart repair tdisk from backup\n"), "the repair is offered");
	test_check(fake_open_flags == O_RDONLY, "the disk is opened for reading only");
	test_check(disk.writes == 0 && disk.flushes == 0, "a look writes nothing");
	test_check(fake_reserves == 0 && fake_reloads == 0, "a look reserves and reloads nothing");
	same = memcmp(before.bytes, disk.bytes, (size_t)disk.sectors * disk.sector_size);
	test_check(same == 0, "a look changes no byte");

	/* A look works while the disk is busy. */
	fake_reserve_error = EBUSY;
	status = test_command(directory, "diskpart repair tdisk", "");
	test_check(status == 4, "a busy disk can still be looked at");
	test_disk_destroy(&before);
	test_disk_destroy(&disk);

	/* Copies that agree, and a refused disk. */
	test_base(&disk, sector_size);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk", "");
	test_check(status == 0, "agreeing copies exit 0");
	test_check(test_output_has(directory, "The two copies agree; there is nothing to repair."), "it says so");
	test_damage(&disk, 0, TEST_DAMAGE_HEADER);
	test_damage(&disk, 1, TEST_DAMAGE_HEADER);
	status = test_command(directory, "diskpart repair tdisk", "");
	test_check(status == 1, "two damaged copies exit 1");
	test_check(test_output_has(directory, "Backup copy (sector 2047): damaged header"), "the states are shown");
	test_check(test_output_has(directory, "Neither copy of the partition table is valid"), "the reason is given");
	test_check(disk.writes == 0, "a refused look writes nothing");
	test_disk_destroy(&disk);
}

/* A repair with "from": only the other copy is written. */
static void
test_command_repair(
	const char *directory,
	uint32_t sector_size)
{
	struct test_disk disk;
	struct test_disk before;
	uint64_t count;
	uint64_t first;
	int status;
	int same;

	/* A damaged primary repaired from the backup, with writes kept to the primary. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_ZERO);
	test_disk_copy(&before, &disk);
	test_fake(&disk);
	count = test_blocks(&disk) + 1;
	disk.guard_first = 1;
	disk.guard_count = count;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 0, "the repair succeeds");
	test_check(test_output_has(directory, "This writes the PRIMARY copy (sectors 1 to "), "the written sectors are told");
	test_check(test_output_has(directory, "The backup copy, the protective MBR and all partition data are not written."), "and the unwritten ones");
	test_check(test_output_has(directory, "Copy repaired, flushed, verified; kernel partition devices reloaded."), "success is told");
	test_check(fake_reserves == 1 && fake_reloads == 1, "the disk is reserved and reloaded once");
	test_check(fake_open_flags == O_RDWR, "the disk is opened for writing");
	test_check(disk.writes == 2U && disk.flushes == 1U, "one copy is written and flushed");
	same = test_same_outside(&disk, &before, 1, count);
	test_check(same, "the MBR, the backup and the data are unchanged");
	test_disk_destroy(&before);
	test_disk_destroy(&disk);

	/* A damaged backup repaired from the primary. */
	test_scenario(&disk, sector_size, TEST_BACKUP_HEADER);
	test_disk_copy(&before, &disk);
	test_fake(&disk);
	first = test_entries_lba(&disk, 1);
	disk.guard_first = first;
	disk.guard_count = count;
	status = test_command(directory, "diskpart repair tdisk from primary", "WRITE tdisk:7\n");
	test_check(status == 0, "the backup is repaired");
	test_check(test_output_has(directory, "This writes the BACKUP copy (sectors "), "the backup's sectors are told");
	test_check(!test_output_find(directory, "cannot be brought back"), "a damaged copy is not called lost");
	same = test_same_outside(&disk, &before, first, count);
	test_check(same, "the MBR, the primary and the data are unchanged");
	test_disk_destroy(&before);
	test_disk_destroy(&disk);

	/* Differing copies say that one is lost. */
	test_scenario(&disk, sector_size, TEST_DIFFERENT_PARTITIONS);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk from primary", "WRITE tdisk:7\n");
	test_check(status == 0, "differing copies are repaired");
	test_check(test_output_has(directory, "The other copy is replaced and cannot be brought back."), "the loss is told");
	test_disk_destroy(&disk);

	/* The kernel not rereading leaves status 3. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_HEADER);
	test_fake(&disk);
	fake_reload_error = EIO;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 3, "a failed reload exits 3");
	test_disk_destroy(&disk);

	/* A failed write says that the kept copy is unchanged. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_HEADER);
	test_fake(&disk);
	disk.fail_write = 2;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 1, "a failed write exits 1");
	test_check(test_output_has(directory, "The copy the repair reads from is unchanged; run the repair again."), "and says what is safe");
	test_check(fake_reloads == 0, "no reload after a failed write");
	test_disk_destroy(&disk);
}

/* The repairs with "from" that write nothing. */
static void
test_command_refused(
	const char *directory,
	uint32_t sector_size)
{
	struct test_disk disk;
	int status;

	/* A wrong answer. */
	test_scenario(&disk, sector_size, TEST_PRIMARY_HEADER);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:8\n");
	test_check(status == 1 && disk.writes == 0, "a wrong answer writes nothing");

	/* No answer at all. */
	status = test_command(directory, "diskpart repair tdisk from backup", "");
	test_check(status == 1 && disk.writes == 0, "no answer writes nothing");

	/* The damaged copy named as the one to keep. */
	status = test_command(directory, "diskpart repair tdisk from primary", "WRITE tdisk:7\n");
	test_check(status == 1 && disk.writes == 0, "a damaged source writes nothing");
	test_check(test_output_has(directory, "The copy named by \"from\" is not valid."), "it says why");

	/* A disk in use, one that cannot be reserved, and a read-only one. */
	fake_reserve_error = EBUSY;
	disk.reads = 0;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 1 && disk.writes == 0 && disk.reads == 0, "a busy disk is not read or written");
	test_check(test_output_has(directory, "The disk is in use. Unmount its partitions, or start from another medium."), "it says so");
	fake_reserve_error = EOPNOTSUPP;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 1 && disk.writes == 0, "a disk that cannot be reserved is not written");
	fake_reserve_error = 0;
	fake_read_only = 1;
	status = test_command(directory, "diskpart repair tdisk from backup", "WRITE tdisk:7\n");
	test_check(status == 1 && disk.writes == 0, "a read-only disk is not written");
	test_check(fake_reloads == 0, "nothing is reloaded");
	test_disk_destroy(&disk);

	/* Copies that agree are not written, whatever "from" says. */
	test_base(&disk, sector_size);
	test_fake(&disk);
	status = test_command(directory, "diskpart repair tdisk from primary", "WRITE tdisk:7\n");
	test_check(status == 0 && disk.writes == 0 && fake_reloads == 0, "agreeing copies are not written");

	/* A refused disk. */
	test_damage(&disk, 0, TEST_DAMAGE_HEADER);
	test_damage(&disk, 1, TEST_DAMAGE_HEADER);
	status = test_command(directory, "diskpart repair tdisk from primary", "WRITE tdisk:7\n");
	test_check(status == 1 && disk.writes == 0, "a refused disk is not written");
	test_disk_destroy(&disk);
}
