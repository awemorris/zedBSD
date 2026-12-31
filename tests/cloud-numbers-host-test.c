/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the table of folder numbers (cloudsync/numbers.c) alone, with
 * a small tree of its own in place of the account's.
 *
 *   cloud-numbers-host-test DIRECTORY
 *
 * DIRECTORY is empty and takes the tables.  The last line is
 * "cloud-numbers-test: PASS" or "cloud-numbers-test: FAIL (number)".
 */

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/numbers.h"
#include "userland/desktop/cloudsync/tree.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define BOOT		"0123456789abcdef0123456789abcdef"
#define OTHER_BOOT	"ffffffffffffffffffffffffffffffff"

/* The threads of the note test and the folders each notes. */
#define THREADS		4U
#define PER_THREAD	2500U

/* The numbered folders "o<n>" of the stub tree. */
#define NUMBERED	(THREADS * PER_THREAD)

#define CHECK(condition)	check((condition), __LINE__, #condition)

/* One entry of the stub tree. */
struct entry {
	const char *id;
	unsigned kind;
	int shown;
	uint64_t node;	/* 0: none yet */
};

/* One thread of the note test. */
struct noter {
	struct cl_numbers *numbers;
	unsigned at;
};

static struct entry entries[] = {
	{ "top", CL_FOLDER, 1, 1U },
	{ "DA", CL_FOLDER, 1, 0U },
	{ "DB", CL_FOLDER, 1, 0U },
	{ "DC", CL_FOLDER, 1, 0U },
	{ "gone", CL_FOLDER, 0, 0U },
	{ "F", CL_FILE, 1, 0U },
	{ "sp ace", CL_FOLDER, 1, 0U }
};
static uint64_t numbered[NUMBERED];
static struct cl_account account;
static const char *directory;
static int failures;

static void check(int passed, int line, const char *text);
static void table_path(const char *name, char *path, size_t room);
static void put_table(const char *path, const char *bytes, size_t length);
static char *get_table(const char *path);
static void tree_reset(void);
static struct entry *entry_find(const char *id);
static uint64_t node_of(const char *id);
static struct cl_numbers *open_table(const char *path, const char *boot);
static void expect_table(const char *path, const char *want);
static void test_reading(void);
static void test_restoring(void);
static void test_noting(void);
static void test_threads(void);
static void test_failing(void);
static void *note_many(void *argument);

int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}
	directory = argv[1];
	account.tree = (struct cl_tree *)(void *)&account;

	test_reading();
	test_restoring();
	test_noting();
	test_threads();
	test_failing();

	if (failures != 0) {
		printf("cloud-numbers-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-numbers-test: PASS\n");
	return 0;
}

/* The account's lock, not needed by one thread of restoring. */
void
cl_account_lock(
	struct cl_account *held)
{
	(void)held;
}

void
cl_account_unlock(
	struct cl_account *held)
{
	(void)held;
}

/* The encoding of an id: its prefix, and a space or a percent sign as %XX. */
int
cl_account_encode_object(
	const char *object,
	char *out,
	size_t room)
{
	size_t used;
	int written;
	int differs;

	differs = strncmp(object, "new-", 4U);
	if (differs == 0) {
		written = snprintf(out, room, "%s", object);
		if (written < 0 || (size_t)written >= room)
			return EMSGSIZE;
		return 0;
	}
	written = snprintf(out, room, "i/drive/");
	used = (size_t)written;
	for (; *object != '\0'; object++) {
		if (used + 4U > room)
			return EMSGSIZE;
		if (*object == ' ' || *object == '%') {
			(void)snprintf(out + used, room - used, "%%%02X", (unsigned char)*object);
			used += 3U;
		} else {
			out[used++] = *object;
		}
	}
	out[used] = '\0';
	return 0;
}

int
cl_account_decode_item_key(
	const char *key,
	char *out,
	size_t room)
{
	unsigned value;
	size_t used;
	int differs;

	differs = strncmp(key, "i/drive/", 8U);
	if (differs == 0)
		key += 8;
	used = 0U;
	while (*key != '\0') {
		if (used + 1U >= room)
			return EMSGSIZE;
		if (*key == '%' && sscanf(key + 1, "%2x", &value) == 1) {
			out[used++] = (char)value;
			key += 3;
		} else {
			out[used++] = *key++;
		}
	}
	out[used] = '\0';
	return 0;
}

/* The stub tree: "new-da" has become "DA"; "o<n>" is the n-th numbered folder. */
int
cl_tree_get(
	struct cl_tree *tree,
	const char *object,
	struct cl_seen *seen)
{
	struct entry *entry;
	unsigned long number;
	int matched;

	(void)tree;
	memset(seen, 0, sizeof(*seen));
	matched = sscanf(object, "o%lu", &number);
	if (matched == 1 && number < NUMBERED) {
		seen->object = object;
		seen->kind = CL_FOLDER;
		seen->node = numbered[number];
		return 0;
	}
	entry = entry_find(object);
	if (entry == NULL || entry->shown == 0)
		return ENOENT;
	seen->object = entry->id;
	seen->kind = entry->kind;
	seen->node = entry->node;
	return 0;
}

/* The stub tree's take: EEXIST for a number another holds, EINVAL for the top. */
int
cl_tree_take(
	struct cl_tree *tree,
	const char *object,
	uint64_t node)
{
	struct entry *entry;
	unsigned long number;
	size_t at;
	int matched;

	(void)tree;
	if (node <= 1U)
		return EINVAL;
	matched = sscanf(object, "o%lu", &number);
	if (matched == 1 && number < NUMBERED) {
		numbered[number] = node;
		return 0;
	}
	entry = entry_find(object);
	if (entry == NULL)
		return ENOENT;
	if (entry->node == 1U)
		return EINVAL;
	for (at = 0U; at < sizeof(entries) / sizeof(entries[0]); at++) {
		if (entries[at].node == node && &entries[at] != entry)
			return EEXIST;
	}
	entry->node = node;
	return 0;
}

/* Counts and reports a failed condition. */
static void
check(
	int passed,
	int line,
	const char *text)
{
	if (passed != 0)
		return;
	printf("FAIL line %d: %s\n", line, text);
	failures++;
}

/* A table's path in the test's directory. */
static void
table_path(
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/%s", directory, name);
}

/* Writes a table as a daemon before would have left it. */
static void
put_table(
	const char *path,
	const char *bytes,
	size_t length)
{
	ssize_t written;
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(descriptor >= 0);
	written = write(descriptor, bytes, length);
	CHECK(written == (ssize_t)length);
	(void)close(descriptor);
}

/* A table's text, or "" when there is none. */
static char *
get_table(
	const char *path)
{
	struct stat status;
	char *text;
	ssize_t got;
	int descriptor;
	int result;

	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return strdup("");
	result = fstat(descriptor, &status);
	CHECK(result == 0);
	text = calloc(1U, (size_t)status.st_size + 1U);
	got = read(descriptor, text, (size_t)status.st_size);
	CHECK(got == status.st_size);
	(void)close(descriptor);
	return text;
}

/* A new daemon's tree: no number given yet. */
static void
tree_reset(void)
{
	size_t at;

	for (at = 1U; at < sizeof(entries) / sizeof(entries[0]); at++)
		entries[at].node = 0U;
	memset(numbered, 0, sizeof(numbered));
}

/* The entry of an id; "new-da" has become "DA". */
static struct entry *
entry_find(
	const char *id)
{
	size_t at;
	int differs;

	differs = strcmp(id, "new-da");
	if (differs == 0)
		id = "DA";
	for (at = 0U; at < sizeof(entries) / sizeof(entries[0]); at++) {
		differs = strcmp(entries[at].id, id);
		if (differs == 0)
			return &entries[at];
	}
	return NULL;
}

/* The number an id has in the stub tree. */
static uint64_t
node_of(
	const char *id)
{
	struct entry *entry;

	entry = entry_find(id);
	return entry->node;
}

/* A daemon starting: the table opened on a new tree. */
static struct cl_numbers *
open_table(
	const char *path,
	const char *boot)
{
	struct cl_numbers *numbers;
	int error;

	tree_reset();
	numbers = NULL;
	error = cl_numbers_open(path, boot, &account, &numbers);
	CHECK(error == 0);
	CHECK(numbers != NULL);
	return numbers;
}

/* The table holds exactly want. */
static void
expect_table(
	const char *path,
	const char *want)
{
	char *text;
	int differs;

	text = get_table(path);
	differs = strcmp(text, want);
	if (differs != 0)
		printf("table:\n%swant:\n%s", text, want);
	CHECK(differs == 0);
	free(text);
}

/* Tables of every broken shape: opening succeeds and only what holds is kept. */
static void
test_reading(void)
{
	static const char good[] = BOOT "\n4294967298 i/drive/DA\n4294967299 i/drive/DB\n";
	static const char cut[] = BOOT "\n4294967298 i/drive/DA\n4294967299 i/driv";
	static const char middle[] = BOOT "\n4294967298 i/drive/DA\nbroken\n4294967299 i/drive/DB\n";
	static const char *const bad[] = {
		BOOT "\n0 i/drive/DA\n",
		BOOT "\n18446744073709551616 i/drive/DA\n",
		BOOT "\n4294967298 \n",
		BOOT "\n4294967298 i/drive/D A\n"
	};
	struct cl_numbers *numbers;
	char path[PATH_MAX];
	char *large;
	size_t length;
	size_t at;

	printf("== test_reading\n");
	table_path("reading", path, sizeof(path));

	/* None yet. */
	numbers = open_table(path, BOOT);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n");

	/* Whole. */
	put_table(path, good, strlen(good));
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 4294967298ULL);
	CHECK(node_of("DB") == 4294967299ULL);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n4294967299 i/drive/DB\n4294967298 i/drive/DA\n");

	/* Another boot's. */
	put_table(path, good, strlen(good));
	numbers = open_table(path, OTHER_BOOT);
	CHECK(node_of("DA") == 0U);
	CHECK(node_of("DB") == 0U);
	cl_numbers_close(numbers);
	expect_table(path, OTHER_BOOT "\n");

	/* The first line alone, and nothing at all. */
	put_table(path, BOOT "\n", strlen(BOOT) + 1U);
	numbers = open_table(path, BOOT);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n");
	put_table(path, "", 0U);
	numbers = open_table(path, BOOT);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n");

	/* The last line cut. */
	put_table(path, cut, strlen(cut));
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 4294967298ULL);
	CHECK(node_of("DB") == 0U);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n4294967298 i/drive/DA\n");

	/* A broken line in the middle, a byte 0, and each bad shape of a line. */
	put_table(path, middle, strlen(middle));
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 0U);
	CHECK(node_of("DB") == 0U);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n");
	put_table(path, good, sizeof(good));
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 0U);
	cl_numbers_close(numbers);
	for (at = 0U; at < sizeof(bad) / sizeof(bad[0]); at++) {
		put_table(path, bad[at], strlen(bad[at]));
		numbers = open_table(path, BOOT);
		CHECK(node_of("DA") == 0U);
		cl_numbers_close(numbers);
		expect_table(path, BOOT "\n");
	}

	/* Larger than a table is read. */
	length = 8U * 1024U * 1024U + 1U;
	large = malloc(length);
	memset(large, 'x', length);
	memcpy(large, good, strlen(good));
	large[length - 1U] = '\n';
	put_table(path, large, length);
	free(large);
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 0U);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n");
}

/* The last line of a number or a folder wins; what is not a shown folder is dropped. */
static void
test_restoring(void)
{
	static const char table[] = BOOT "\n"
		"10 i/drive/DA\n"
		"11 i/drive/DB\n"
		"12 new-da\n"
		"11 i/drive/DC\n"
		"13 i/drive/gone\n"
		"14 i/drive/F\n"
		"1 i/drive/DB\n"
		"15 i/drive/top\n"
		"16 i/drive/sp%20ace\n"
		"17 i/drive/unknown\n";
	struct cl_numbers *numbers;
	char path[PATH_MAX];

	printf("== test_restoring\n");
	table_path("restoring", path, sizeof(path));
	put_table(path, table, strlen(table));
	numbers = open_table(path, BOOT);
	CHECK(node_of("DA") == 12U);
	CHECK(node_of("DC") == 11U);
	CHECK(node_of("DB") == 0U);
	CHECK(node_of("F") == 0U);
	CHECK(node_of("top") == 1U);
	CHECK(node_of("sp ace") == 16U);
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n16 i/drive/sp%20ace\n11 i/drive/DC\n12 i/drive/DA\n");
}

/* A number is written once, also one that opening gave back. */
static void
test_noting(void)
{
	static const char table[] = BOOT "\n20 i/drive/DA\n";
	struct cl_numbers *numbers;
	char path[PATH_MAX];

	printf("== test_noting\n");
	table_path("noting", path, sizeof(path));
	put_table(path, table, strlen(table));
	numbers = open_table(path, BOOT);
	cl_numbers_note(numbers, 20U, "DA");
	cl_numbers_note(numbers, 21U, "DB");
	cl_numbers_note(numbers, 21U, "DB");
	cl_numbers_note(numbers, 22U, "sp ace");
	cl_numbers_note(numbers, 0U, "DC");
	cl_numbers_note(NULL, 23U, "DC");
	cl_numbers_close(numbers);
	expect_table(path, BOOT "\n20 i/drive/DA\n21 i/drive/DB\n22 i/drive/sp%20ace\n");

	numbers = open_table(path, BOOT);
	CHECK(node_of("DB") == 21U);
	cl_numbers_close(numbers);
}

/* Four threads noting 10000 folders: the next daemon gets every one. */
static void
test_threads(void)
{
	struct noter noters[THREADS];
	pthread_t threads[THREADS];
	struct cl_numbers *numbers;
	char path[PATH_MAX];
	unsigned wrong;
	unsigned at;
	int error;

	printf("== test_threads\n");
	table_path("threads", path, sizeof(path));
	numbers = open_table(path, BOOT);
	for (at = 0U; at < THREADS; at++) {
		noters[at].numbers = numbers;
		noters[at].at = at;
		error = pthread_create(&threads[at], NULL, note_many, &noters[at]);
		CHECK(error == 0);
	}
	for (at = 0U; at < THREADS; at++)
		(void)pthread_join(threads[at], NULL);
	cl_numbers_close(numbers);

	numbers = open_table(path, BOOT);
	wrong = 0U;
	for (at = 0U; at < NUMBERED; at++) {
		if (numbered[at] != 100U + at)
			wrong++;
	}
	CHECK(wrong == 0U);
	cl_numbers_close(numbers);
}

/* A directory that takes no file, and a disk that takes no byte: nothing fails. */
static void
test_failing(void)
{
	static const char table[] = BOOT "\n30 i/drive/DA\n";
	struct rlimit limit;
	struct rlimit before;
	struct cl_numbers *numbers;
	char folder[PATH_MAX];
	char path[PATH_MAX + 8];
	int result;

	printf("== test_failing\n");

	/* No new file can be made: the old table is emptied and nothing is written. */
	table_path("closed", folder, sizeof(folder));
	result = mkdir(folder, 0700);
	CHECK(result == 0);
	(void)snprintf(path, sizeof(path), "%s/table", folder);
	put_table(path, table, strlen(table));
	result = chmod(folder, 0500);
	CHECK(result == 0);
	numbers = open_table(path, BOOT);
	cl_numbers_note(numbers, 31U, "DB");
	cl_numbers_close(numbers);
	expect_table(path, "");
	(void)chmod(folder, 0700);

	/* A write cut short empties the table and ends the writing. */
	table_path("full", path, sizeof(path));
	numbers = open_table(path, BOOT);
	(void)signal(SIGXFSZ, SIG_IGN);
	(void)getrlimit(RLIMIT_FSIZE, &before);
	limit = before;
	limit.rlim_cur = 40U;
	(void)setrlimit(RLIMIT_FSIZE, &limit);
	cl_numbers_note(numbers, 32U, "DA");
	cl_numbers_note(numbers, 33U, "DB");
	(void)setrlimit(RLIMIT_FSIZE, &before);
	cl_numbers_note(numbers, 34U, "DC");
	cl_numbers_close(numbers);
	expect_table(path, "");
}

/* Notes this thread's quarter of the numbered folders, and some of another's. */
static void *
note_many(
	void *argument)
{
	struct noter *noter;
	char object[32];
	unsigned number;
	unsigned at;

	noter = argument;
	for (at = 0U; at < PER_THREAD; at++) {
		number = noter->at * PER_THREAD + at;
		(void)snprintf(object, sizeof(object), "o%u", number);
		cl_numbers_note(noter->numbers, 100U + number, object);
		number = (number + PER_THREAD) % NUMBERED;
		(void)snprintf(object, sizeof(object), "o%u", number);
		cl_numbers_note(noter->numbers, 100U + number, object);
	}
	return NULL;
}
