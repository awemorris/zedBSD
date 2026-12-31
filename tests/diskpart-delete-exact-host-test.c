/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for diskpart batch's delete-exact: the parsing of its
 * arguments, the entries it deletes and the ones it refuses.  The table is
 * one made on a sparse file in the directory given, so no device is opened:
 * the command lines name "no/such", which diskpart refuses before opening.
 */

#define main diskpart_main
#include "userland/base/diskpart/main.c"
#undef main

#include <stdlib.h>

/* The size of the disk the test makes, and its sector size. */
#define TEST_SECTORS		131072U
#define TEST_SECTOR_BYTES	512U

/* The three entries of the test's table. */
#define TEST_UUID_ONE		"11111111-2222-4333-8444-555555555551"
#define TEST_UUID_TWO		"11111111-2222-4333-8444-55555555555a"
#define TEST_UUID_THREE		"11111111-2222-4333-8444-555555555553"
#define TEST_UUID_NEW		"11111111-2222-4333-8444-555555555554"
#define TEST_DISK_UUID		"99999999-2222-4333-8444-555555555555"

/* Count of failed checks the run reports. */
static int test_failures;

/* The file that holds the test's disk, open for the whole run. */
static int test_fd = -1;

static void test_check(int condition, const char *what);
static int test_make_disk(const char *path);
static int test_load(struct dp_table *table);
static int test_parse(const char *const *words, int count, struct batch_operation *operations, unsigned *operation_count);
static int test_apply(const char *const *words, int count, struct dp_table *table);
static void test_refused(const char *const *words, int count, const char *what);
static void test_accepted(void);
static void test_refusals(void);
static void test_arguments(void);
static int test_reload(void *context);
static void test_reservation(void);
static uint64_t test_file_sum(void);

int
main(
	int argc,
	char **argv)
{
	char path[512];
	int error;

	/* Names the disk file in the directory given. */
	if (argc != 2) {
		fprintf(stderr, "usage: diskpart-delete-exact-host-test DIRECTORY\n");
		return 2;
	}
	snprintf(path, sizeof(path), "%s/disk.img", argv[1]);

	/* Makes the disk and runs the checks. */
	error = test_make_disk(path);
	test_check(error == 0, "the test disk is made");
	if (error == 0) {
		test_accepted();
		test_refusals();
		test_arguments();
		test_reservation();
		close(test_fd);
	}

	/* Reports the run's result. */
	printf("diskpart-delete-exact-host-test: %s (%d failures)\n", test_failures == 0 ? "PASS" : "FAIL", test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one check and prints it. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints and counts a failed check. */
	if (!condition) {
		printf("fail %s\n", what);
		test_failures++;
		return;
	}
	printf("ok %s\n", what);
}

/* Writes a GPT with three entries to a new sparse file. */
static int
test_make_disk(
	const char *path)
{
	struct dp_table table;
	struct dp_io io;
	int started;
	int error;

	/* The sparse file that stands for the disk. */
	test_fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (test_fd < 0)
		return errno;
	error = ftruncate(test_fd, (off_t)TEST_SECTORS * TEST_SECTOR_BYTES);
	if (error != 0)
		return errno;

	/* A new GPT with an ESP, a basic data partition and another. */
	io.context = &test_fd;
	io.sectors = TEST_SECTORS;
	io.sector_size = TEST_SECTOR_BYTES;
	io.read = fd_read;
	io.write = fd_write;
	io.flush = fd_flush;
	error = dp_initialize_gpt(&table, &io, TEST_DISK_UUID);
	if (error != 0)
		return error;
	error = dp_add(&table, 1, 2048, 2048, KERN_GPT_TYPE_EFI_SYSTEM, TEST_UUID_ONE, "one");
	if (error == 0)
		error = dp_add(&table, 2, 4096, 4096, KERN_GPT_TYPE_BASIC_DATA, TEST_UUID_TWO, "two");
	if (error == 0)
		error = dp_add(&table, 3, 8192, 8192, KERN_GPT_TYPE_BASIC_DATA, TEST_UUID_THREE, "three");
	if (error == 0)
		error = dp_write(&table, &started);
	dp_free(&table);

	/* Reports why the disk could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the disk holds the table. */
	return 0;
}

/* Reads the test disk's table. */
static int
test_load(
	struct dp_table *table)
{
	struct dp_io io;
	int error;

	/* The file behind the table. */
	io.context = &test_fd;
	io.sectors = TEST_SECTORS;
	io.sector_size = TEST_SECTOR_BYTES;
	io.read = fd_read;
	io.write = fd_write;
	io.flush = fd_flush;
	error = dp_load(table, &io);
	if (error != 0)
		return error;

	/* Succeeded: the table is loaded. */
	return 0;
}

/* Parses the operations of a batch command line, as batch_disk does. */
static int
test_parse(
	const char *const *words,
	int count,
	struct batch_operation *operations,
	unsigned *operation_count)
{
	char *argument[64];
	int index;
	int error;

	/* Builds "diskpart batch no/such" and the operations. */
	argument[0] = "diskpart";
	argument[1] = "batch";
	argument[2] = "no/such";
	for (index = 0; index < count; index++)
		argument[index + 3] = (char *)words[index];

	/* Parses them. */
	error = batch_parse(count + 3, argument, operations, operation_count);
	if (error != 0)
		return error;

	/* Succeeded: the operations are read. */
	return 0;
}

/* Parses and applies operations to a freshly loaded table, which the caller frees. */
static int
test_apply(
	const char *const *words,
	int count,
	struct dp_table *table)
{
	struct batch_operation operations[BATCH_OPERATIONS_MAX];
	unsigned operation_count;
	int error;

	/* The table as it is on the disk. */
	error = test_load(table);
	test_check(error == 0, "the table loads");
	if (error != 0)
		return error;

	/* The operations. */
	error = test_parse(words, count, operations, &operation_count);
	if (error != 0)
		return error;
	error = batch_apply(table, operations, operation_count);

	/* Reports what the table said of the operations. */
	return error;
}

/* Checks that a batch is refused with ESTALE and writes nothing. */
static void
test_refused(
	const char *const *words,
	int count,
	const char *what)
{
	struct dp_table table;
	uint64_t before;
	uint64_t after;
	int error;

	/* The file before the batch. */
	before = test_file_sum();

	/* The refusal. */
	error = test_apply(words, count, &table);
	test_check(error == ESTALE, what);
	test_check(table.count == 3U, "the refused batch leaves three entries");
	test_check(table.changed == 0, "the refused batch changes nothing in memory");
	dp_free(&table);

	/* The file after it. */
	after = test_file_sum();
	test_check(before == after, "the disk is unchanged");
}

/* Sums the bytes of the disk file, weighted by place, to compare it. */
static uint64_t
test_file_sum(void)
{
	uint8_t buffer[4096];
	uint64_t sum;
	uint64_t at;
	ssize_t got;
	ssize_t i;

	/* Each block of the file. */
	sum = 0;
	for (at = 0;; at += (uint64_t)got) {
		got = pread(test_fd, buffer, sizeof(buffer), (off_t)at);
		if (got <= 0)
			break;

		/* Each byte, weighted by its place. */
		for (i = 0; i < got; i++)
			sum = sum * 1099511628211ULL + buffer[i];
	}

	/* The sum of the whole file. */
	return sum;
}

/* Checks the batches that delete. */
static void
test_accepted(void)
{
	const char *one[] = { "delete-exact", "2", "4096", "4096", TEST_UUID_TWO };
	const char *upper[] = { "delete-exact", "2", "4096", "4096", "11111111-2222-4333-8444-55555555555A" };
	const char *several[] = {
		"delete-exact", "1", "2048", "2048", TEST_UUID_ONE,
		"delete-exact", "3", "8192", "8192", TEST_UUID_THREE,
		"add", "4", "16384", "2048", KERN_GPT_TYPE_EFI_SYSTEM, TEST_UUID_NEW, "new",
	};
	struct dp_table table;
	int error;

	/* The entry that matches goes; the others stay. */
	error = test_apply(one, 5, &table);
	test_check(error == 0, "a matching entry is deleted");
	test_check(table.count == 2U, "two entries are left");
	test_check(table.count == 2U && table.parts[0].slot == 1U && table.parts[1].slot == 3U, "the other slots stay");
	dp_free(&table);

	/* The case of the PARTUUID does not matter. */
	error = test_apply(upper, 5, &table);
	test_check(error == 0, "an upper case PARTUUID matches");
	test_check(table.count == 2U, "the upper case batch deletes one entry");
	dp_free(&table);

	/* Two deletes and an add in one batch. */
	error = test_apply(several, 17, &table);
	test_check(error == 0, "two deletes and an add apply");
	test_check(table.count == 2U, "one kept entry and the new one");
	dp_free(&table);
}

/* Checks the batches that are refused. */
static void
test_refusals(void)
{
	const char *start[] = { "delete-exact", "2", "4097", "4096", TEST_UUID_TWO };
	const char *count[] = { "delete-exact", "2", "4096", "4095", TEST_UUID_TWO };
	const char *uuid[] = { "delete-exact", "2", "4096", "4096", TEST_UUID_THREE };
	const char *unused[] = { "delete-exact", "5", "4096", "4096", TEST_UUID_TWO };
	const char *past[] = { "delete-exact", "200", "4096", "4096", TEST_UUID_TWO };
	const char *second[] = {
		"delete-exact", "1", "2048", "2048", TEST_UUID_ONE,
		"delete-exact", "2", "4096", "4096", TEST_UUID_THREE,
	};
	struct dp_table table;
	uint64_t before;
	uint64_t after;
	int error;

	/* Another start, size or PARTUUID, or no entry in the slot. */
	test_refused(start, 5, "another first sector is refused");
	test_refused(count, 5, "another size is refused");
	test_refused(uuid, 5, "another PARTUUID is refused");
	test_refused(unused, 5, "an unused slot is refused");
	test_refused(past, 5, "a slot past the table is refused");

	/* A refusal after a delete that matched: the batch fails as a whole and nothing is written. */
	before = test_file_sum();
	error = test_apply(second, 10, &table);
	test_check(error == ESTALE, "the second operation is refused");
	dp_free(&table);
	after = test_file_sum();
	test_check(before == after, "the disk is unchanged after a half-matching batch");
}

/* Checks the argument errors, which diskpart reports with exit status 2 before any disk. */
static void
test_arguments(void)
{
	const char *missing[] = { "delete-exact", "2", "4096", "4096" };
	const char *slot[] = { "delete-exact", "0", "4096", "4096", TEST_UUID_TWO };
	const char *start[] = { "delete-exact", "2", "x", "4096", TEST_UUID_TWO };
	const char *count[] = { "delete-exact", "2", "4096", "0", TEST_UUID_TWO };
	const char *uuid[] = { "delete-exact", "2", "4096", "4096", "nope" };
	const char *null[] = { "delete-exact", "2", "4096", "4096", "00000000-0000-0000-0000-000000000000" };
	const char *plain[] = { "delete", "2" };
	const char *const *lines[6];
	int lengths[6];
	const char *names[6];
	struct batch_operation operations[BATCH_OPERATIONS_MAX];
	unsigned operation_count;
	char *argument[16];
	int index;
	int word;
	int status;
	int error;

	/* The command lines that are wrong. */
	lines[0] = missing;
	lengths[0] = 4;
	names[0] = "a missing argument";
	lines[1] = slot;
	lengths[1] = 5;
	names[1] = "slot 0";
	lines[2] = start;
	lengths[2] = 5;
	names[2] = "a start that is not a number";
	lines[3] = count;
	lengths[3] = 5;
	names[3] = "a size of 0";
	lines[4] = uuid;
	lengths[4] = 5;
	names[4] = "a PARTUUID that is not one";
	lines[5] = null;
	lengths[5] = 5;
	names[5] = "the null PARTUUID";

	/* Each is refused by the parser, and by the command with status 2. */
	for (index = 0; index < 6; index++) {
		error = test_parse(lines[index], lengths[index], operations, &operation_count);
		test_check(error == EINVAL, names[index]);
		argument[0] = "diskpart";
		argument[1] = "batch";
		argument[2] = "no/such";
		for (word = 0; word < lengths[index]; word++)
			argument[word + 3] = (char *)lines[index][word];
		status = batch_disk(lengths[index] + 3, argument);
		test_check(status == 2, "the command exits 2");
	}

	/* delete, which has no PARTUUID, is still read. */
	error = test_parse(plain, 2, operations, &operation_count);
	test_check(error == 0, "delete is still read");
}

/* What a test's reload says: busy a number of times, then its last answer. */
struct test_reload_answers {
	unsigned busy;
	int last;
	unsigned calls;
};

/* A reload that answers as the test says. */
static int
test_reload(
	void *context)
{
	struct test_reload_answers *answers;

	/* Counts the try. */
	answers = context;
	answers->calls++;
	if (answers->calls <= answers->busy)
		return EBUSY;

	/* The answer after the busy ones. */
	return answers->last;
}

/*
 * Checks what a batch does with the reservation's answer and with a reload
 * refused as busy.  The reservation and the reload themselves need the
 * kernel and are not made here.
 */
static void
test_reservation(void)
{
	struct test_reload_answers answers;
	int error;

	/* Only a disk that cannot be reserved is written without the reservation. */
	test_check(batch_reserve_result(0) == 0, "a reserved disk is written");
	test_check(batch_reserve_result(EOPNOTSUPP) == 0, "so is one that cannot be reserved");
	test_check(batch_reserve_result(EBUSY) == EBUSY, "a busy disk is not written");
	test_check(batch_reserve_result(ESTALE) == ESTALE, "nor another disk");
	test_check(batch_reserve_result(EPERM) == EPERM, "nor without the right");

	/* Busy twice, then taken. */
	memset(&answers, 0, sizeof(answers));
	answers.busy = 2U;
	error = batch_reload_written(test_reload, &answers);
	test_check(error == 0 && answers.calls == 3U, "a busy reload is tried again");

	/* Busy for good. */
	memset(&answers, 0, sizeof(answers));
	answers.busy = 100U;
	error = batch_reload_written(test_reload, &answers);
	test_check(error == EBUSY && answers.calls == BATCH_RELOAD_TRIES, "and given up after the last try");

	/* Another failure is not tried again. */
	memset(&answers, 0, sizeof(answers));
	answers.last = EIO;
	error = batch_reload_written(test_reload, &answers);
	test_check(error == EIO && answers.calls == 1U, "another failure is not tried again");
}
