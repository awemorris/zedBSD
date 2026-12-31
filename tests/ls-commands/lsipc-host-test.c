/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the parts of lsipc that do not read the System V tables:
 * the USE% text, the classification of a file of /dev/shm, the scan of a
 * directory of POSIX objects, and the columns and the order of the list of
 * POSIX message queues.  Every expected value is worked out by hand from
 * lsipc.h, not copied from the output.
 *
 * argv[1] is an empty directory the test may make files in.
 */

#include "userland/base/lsipc/lsipc.h"

#include "check.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/*
 * One case of the USE% table: what is used, the limit, and the text the
 * hand calculation of lsipc.h gives.
 */
struct percent_case {
	uint64_t used;
	uint64_t limit;
	const char *expected;
};

/*
 * One case of the classification table: the entry, the kind it must give
 * and the name it must write.
 */
struct classify_case {
	const char *entry;
	unsigned int kind;
	const char *expected;
};

/* The cases of lsipc_use_percent, worked by hand (see lsipc.h). */
static const struct percent_case percent_cases[] = {
	/* 1 / 8 = 12.5 percent exactly. */
	{ 1, 8, "12.50%" },
	/* 1 / 3 = 33.333... percent, rounded down. */
	{ 1, 3, "33.33%" },
	/* 2 / 3 = 66.666... percent, rounded up. */
	{ 2, 3, "66.67%" },
	/* 1 / 200 = 0.5 percent. */
	{ 1, 200, "0.50%" },
	/* 1 / 40000 = 0.0025 percent, under half a hundredth. */
	{ 1, 40000, "0.00%" },
	/* 1 / 20000 = 0.005 percent, exactly half a hundredth: rounds up. */
	{ 1, 20000, "0.01%" },
	/* Nothing used. */
	{ 0, 128, "0.00%" },
	/* Everything used. */
	{ 128, 128, "100.00%" },
	/* More than the limit is written as it is. */
	{ 3, 2, "150.00%" },
	/* No limit to measure against. */
	{ 5, 0, "-" },
	/* A limit at the bound of the calculation. */
	{ (uint64_t)1 << 48, ((uint64_t)1 << 48) + 1U, "-" },
	/* The largest values inside the bound still calculate. */
	{ ((uint64_t)1 << 48) - 1U, ((uint64_t)1 << 48) - 1U, "100.00%" }
};

/* The cases of lsipc_posix_classify. */
static const struct classify_case classify_cases[] = {
	{ "foo", LSIPC_POSIX_SHM, "/foo" },
	{ "sem.bar", LSIPC_POSIX_SEM, "/bar" },
	{ "sem.", LSIPC_POSIX_NONE, "" },
	{ "sem", LSIPC_POSIX_SHM, "/sem" },
	{ ".", LSIPC_POSIX_NONE, "" },
	{ "..", LSIPC_POSIX_NONE, "" },
	{ "", LSIPC_POSIX_NONE, "" },
	{ "semaphore", LSIPC_POSIX_SHM, "/semaphore" }
};

static void test_use_percent(void);
static void test_classify(void);
static void test_scan(const char *base);
static void test_queue_order(void);
static void test_queue_columns(void);
static void test_queue_read(void);
static void make_file(const char *directory, const char *name, size_t size, int mode);

/*
 * Runs the checks and gives the exit status.
 */
int
main(
	int argc,
	char **argv)
{
	/* Refuses a run without the directory to work in. */
	if (argc < 2) {
		fprintf(stderr, "usage: lsipc-host-test DIRECTORY\n");
		return EXIT_FAILURE;
	}

	/* Runs each group of checks. */
	test_use_percent();
	test_classify();
	test_scan(argv[1]);
	test_queue_order();
	test_queue_columns();
	test_queue_read();

	/* Reports the result of every check. */
	return check_finish("lsipc");
}

/*
 * Checks the USE% text for the table of hand-worked cases, and its buffer rules.
 */
static void
test_use_percent(void)
{
	char text[LSIPC_PERCENT_TEXT_MAX];
	char small[7];
	size_t index;
	int error;

	/* Checks each case of the table. */
	for (index = 0;
	     index < sizeof(percent_cases) / sizeof(percent_cases[0]);
	     index++) {
		memset(text, 'x', sizeof(text));
		error = lsipc_use_percent(percent_cases[index].used,
					  percent_cases[index].limit,
					  text,
					  sizeof(text));
		CHECK_UNSIGNED(error, 0);
		CHECK_STRING(text, percent_cases[index].expected);
	}

	/* A buffer of exactly the text and its NUL is enough: "12.50%" is 6 bytes and a NUL. */
	memset(small, 'x', sizeof(small));
	error = lsipc_use_percent(1, 8, small, sizeof(small));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(small, "12.50%");

	/* A buffer one byte short gives ENOBUFS and an empty text. */
	memset(small, 'x', sizeof(small));
	error = lsipc_use_percent(1, 8, small, 6);
	CHECK_UNSIGNED(error, ENOBUFS);
	CHECK_STRING(small, "");

	/* The "-" needs two bytes; one byte is too small. */
	memset(small, 'x', sizeof(small));
	error = lsipc_use_percent(5, 0, small, 1);
	CHECK_UNSIGNED(error, ENOBUFS);
	CHECK_STRING(small, "");

	/* A missing buffer or a size of zero is an argument error. */
	error = lsipc_use_percent(1, 8, NULL, sizeof(text));
	CHECK_UNSIGNED(error, EINVAL);
	error = lsipc_use_percent(1, 8, text, 0);
	CHECK_UNSIGNED(error, EINVAL);
}

/*
 * Checks the classification of the entries of /dev/shm and its buffer rules.
 */
static void
test_classify(void)
{
	char name[LSIPC_POSIX_NAME_MAX];
	char small[4];
	unsigned int kind;
	size_t index;

	/* Checks each case of the table. */
	for (index = 0;
	     index < sizeof(classify_cases) / sizeof(classify_cases[0]);
	     index++) {
		memset(name, 'x', sizeof(name));
		kind = lsipc_posix_classify(classify_cases[index].entry, name, sizeof(name));
		CHECK_UNSIGNED(kind, classify_cases[index].kind);
		CHECK_STRING(name, classify_cases[index].expected);
	}

	/* "/foo" with its NUL is 5 bytes; 4 bytes are too few, and the name is empty. */
	memset(small, 'x', sizeof(small));
	kind = lsipc_posix_classify("foo", small, sizeof(small));
	CHECK_UNSIGNED(kind, LSIPC_POSIX_NONE);
	CHECK_STRING(small, "");

	/* A missing entry, a missing name and a size of zero are no object. */
	kind = lsipc_posix_classify(NULL, name, sizeof(name));
	CHECK_UNSIGNED(kind, LSIPC_POSIX_NONE);
	kind = lsipc_posix_classify("foo", NULL, sizeof(name));
	CHECK_UNSIGNED(kind, LSIPC_POSIX_NONE);
	kind = lsipc_posix_classify("foo", name, 0);
	CHECK_UNSIGNED(kind, LSIPC_POSIX_NONE);
}

/*
 * Checks the scan of a directory: it is made, listed, and the list is compared with what was made.
 */
static void
test_scan(
	const char *base)
{
	char shm[PATH_MAX];
	char empty[PATH_MAX];
	char none[PATH_MAX];
	char path[PATH_MAX + 16];
	struct lsipc_posix_object *objects;
	size_t count;
	int error;
	int status;

	/* Builds the three directory paths the checks use. */
	snprintf(shm, sizeof(shm), "%s/shm", base);
	snprintf(empty, sizeof(empty), "%s/empty", base);
	snprintf(none, sizeof(none), "%s/none", base);

	/* Makes the directory of the objects and the empty one. */
	status = mkdir(shm, 0755);
	CHECK(status == 0);
	status = mkdir(empty, 0755);
	CHECK(status == 0);

	/* Makes the files: two shared memory objects, a semaphore, and a "sem." that is no object. */
	make_file(shm, "foo", 10, 0640);
	make_file(shm, "sem.bar", 0, 0600);
	make_file(shm, "sem.", 0, 0600);
	make_file(shm, "zeta", 1, 0600);

	/* Makes a directory and a symbolic link, which are no object. */
	snprintf(path, sizeof(path), "%s/dir", shm);
	status = mkdir(path, 0755);
	CHECK(status == 0);
	snprintf(path, sizeof(path), "%s/link", shm);
	status = symlink("foo", path);
	CHECK(status == 0);

	/* Scans: shared memory in byte order of the name, then the semaphore. */
	objects = NULL;
	count = 0;
	error = lsipc_posix_scan(shm, &objects, &count);
	CHECK_UNSIGNED(error, 0);
	CHECK_UNSIGNED(count, 3);
	if (objects != NULL && count == 3) {
		CHECK_UNSIGNED(objects[0].kind, LSIPC_POSIX_SHM);
		CHECK_STRING(objects[0].name, "/foo");
		CHECK_UNSIGNED(objects[0].size, 10);
		CHECK_UNSIGNED(objects[0].mode, 0640);
		CHECK_UNSIGNED(objects[0].uid, getuid());
		CHECK_UNSIGNED(objects[0].gid, getgid());
		CHECK(objects[0].mtime != 0);

		CHECK_UNSIGNED(objects[1].kind, LSIPC_POSIX_SHM);
		CHECK_STRING(objects[1].name, "/zeta");
		CHECK_UNSIGNED(objects[1].size, 1);
		CHECK_UNSIGNED(objects[1].mode, 0600);

		CHECK_UNSIGNED(objects[2].kind, LSIPC_POSIX_SEM);
		CHECK_STRING(objects[2].name, "/bar");
		CHECK_UNSIGNED(objects[2].size, 0);
		CHECK_UNSIGNED(objects[2].mode, 0600);
	}
	free(objects);

	/* A directory that does not exist is an empty list and ENOENT. */
	objects = (struct lsipc_posix_object *)&count;
	count = 99;
	error = lsipc_posix_scan(none, &objects, &count);
	CHECK_UNSIGNED(error, ENOENT);
	CHECK(objects == NULL);
	CHECK_UNSIGNED(count, 0);

	/* An empty directory is an empty list with no array. */
	objects = (struct lsipc_posix_object *)&count;
	count = 99;
	error = lsipc_posix_scan(empty, &objects, &count);
	CHECK_UNSIGNED(error, 0);
	CHECK(objects == NULL);
	CHECK_UNSIGNED(count, 0);

	/* A missing argument is refused. */
	error = lsipc_posix_scan(NULL, &objects, &count);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsipc_posix_scan(shm, NULL, &count);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsipc_posix_scan(shm, &objects, NULL);
	CHECK_UNSIGNED(error, EINVAL);
}

/*
 * Checks the order of the message queues: by name, byte by byte, so capitals come first and a prefix before the longer name.
 */
static void
test_queue_order(void)
{
	static const char *const names[] = { "/b", "/a", "/ab", "/Z" };
	static const char *const sorted[] = { "/Z", "/a", "/ab", "/b" };
	struct system_mqueue_info queues[4];
	size_t index;
	int order;

	/* Fills the queues in an order that is not theirs. */
	memset(queues, 0, sizeof(queues));
	for (index = 0; index < 4; index++)
		snprintf(queues[index].name, sizeof(queues[index].name), "%s", names[index]);

	/* Sorts them and compares with the order worked by hand. */
	qsort(queues, 4, sizeof(queues[0]), lsipc_mqueue_compare);
	for (index = 0; index < 4; index++)
		CHECK_STRING(queues[index].name, sorted[index]);

	/* One name equals itself. */
	order = lsipc_mqueue_compare(&queues[0], &queues[0]);
	CHECK(order == 0);
}

/*
 * Checks the columns of the list of message queues: their names in order,
 * the columns shown by default, and the ones -o can add.
 */
static void
test_queue_columns(void)
{
	static const char *const names[LSIPC_MQUEUE_COUNT] = {
		"NAME", "OWNER", "PERMS", "USED-BYTES", "MSGS", "MAXMSG", "MSGSIZE", "UID", "GID"
	};
	struct lstable *table;
	struct lstable_row *row;
	char unknown[LSTABLE_NAME_MAX];
	char *text;
	size_t length;
	size_t index;
	FILE *out;
	int error;

	/* The names, in the order of the indices. */
	for (index = 0; index < LSIPC_MQUEUE_COUNT; index++)
		CHECK_STRING(lsipc_mqueue_columns[index].name, names[index]);

	/* A table of the columns with one queue, as the default columns print it. */
	table = lstable_create(lsipc_mqueue_columns, LSIPC_MQUEUE_COUNT, "posixmessages");
	CHECK(table != NULL);
	if (table == NULL)
		return;
	row = lstable_add_row(table, NULL);
	CHECK(row != NULL);
	if (row == NULL) {
		lstable_destroy(table);
		return;
	}
	(void)lstable_set_text(row, LSIPC_MQUEUE_NAME, "/jobs");
	(void)lstable_set_text(row, LSIPC_MQUEUE_OWNER, "awe");
	(void)lstable_set_text(row, LSIPC_MQUEUE_PERMS, "rw-r-----");
	(void)lstable_set_size(row, LSIPC_MQUEUE_USEDBYTES, 24);
	(void)lstable_set_number(row, LSIPC_MQUEUE_MSGS, 3);
	(void)lstable_set_number(row, LSIPC_MQUEUE_MAXMSG, 10);

	text = NULL;
	length = 0;
	out = open_memstream(&text, &length);
	CHECK(out != NULL);
	if (out == NULL) {
		lstable_destroy(table);
		return;
	}
	error = lstable_print(table, out);
	CHECK_UNSIGNED(error, 0);
	(void)fclose(out);
	CHECK_STRING(text,
		     "NAME  OWNER PERMS     USED-BYTES MSGS\n"
		     "/jobs awe   rw-r----- 24B           3\n");
	free(text);

	/* -o can add the other columns. */
	error = lstable_select(table, "+MAXMSG,MSGSIZE,UID,GID", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
	CHECK(lstable_column_shown(table, LSIPC_MQUEUE_MAXMSG) == 1);
	CHECK(lstable_column_shown(table, LSIPC_MQUEUE_GID) == 1);
	lstable_destroy(table);
}

/*
 * Checks the reading with a host C library, which has no queues to list.
 */
static void
test_queue_read(void)
{
	struct system_mqueue_info *queues;
	size_t count;
	int error;

	queues = (struct system_mqueue_info *)&count;
	count = 99;
	error = lsipc_mqueue_read(&queues, &count);
	CHECK_UNSIGNED(error, 0);
	CHECK(queues == NULL);
	CHECK_UNSIGNED(count, 0);
	error = lsipc_mqueue_read(NULL, &count);
	CHECK_UNSIGNED(error, EINVAL);
	error = lsipc_mqueue_read(&queues, NULL);
	CHECK_UNSIGNED(error, EINVAL);
}

/*
 * Makes a file of a given size and permission in a directory.
 */
static void
make_file(
	const char *directory,
	const char *name,
	size_t size,
	int mode)
{
	char path[PATH_MAX];
	char bytes[16];
	int descriptor;
	int status;
	ssize_t written;

	/* Creates the file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(descriptor >= 0);
	if (descriptor < 0)
		return;

	/* Fills it with the number of bytes asked for. */
	memset(bytes, 'a', sizeof(bytes));
	if (size > 0) {
		written = write(descriptor, bytes, size);
		CHECK(written == (ssize_t)size);
	}
	status = close(descriptor);
	CHECK(status == 0);

	/* Sets the permission exactly, whatever the umask. */
	status = chmod(path, (mode_t)mode);
	CHECK(status == 0);
}
