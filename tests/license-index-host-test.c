/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reader of license indexes
 * (userland/desktop/settings/licenses.c).
 *
 *   license-index-host-test CASE...   reads each example of
 *                                     tests/license-index/ (README.md there)
 *                                     and compares with its expect
 *   license-index-host-test --unit    checks what the examples do not show
 *
 * tests/license-index-host-test.sh builds and runs both.  It links the
 * program with ld --wrap for malloc, calloc and realloc, so that the unit
 * checks can make an allocation fail.
 */

#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "licenses.h"

/* The most names a directory of an example holds, and the longest name and path. */
#define TEST_ENTRY_MAX	64
#define TEST_NAME_MAX	256
#define TEST_PATH_MAX	4096

/* The most bytes of what a reader shows of one example. */
#define TEST_SHOWN_MAX	65536

/* How many random indexes the unit checks read. */
#define TEST_MUTATIONS	20000

/* The first lines an expect may have: the verdict of a check of the index. */
static const char *const test_verdicts[] = {
	"check ok\n",
	"check warning\n",
	"check error\n"
};

/*
 * How many more allocations succeed before one fails, below 0 when none is
 * made to fail, and whether a failure was given out since it was cleared.
 */
static long test_allocations_left = -1;
static int test_allocation_failed;

/* The C library's own allocators, under the names ld --wrap gives them. */
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *old, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *old, size_t size);

/* The number of checks that failed, over the whole run. */
static int test_failures;

/* What the reader shows of the case being run, and how many bytes of it are filled. */
static char test_shown[TEST_SHOWN_MAX];
static size_t test_shown_length;

static void test_check(int holds, const char *what);
static void test_show(const char *keyword, const char *text);
static void test_show_entry(const char *keyword, const struct se_license_entry *entry);
static void test_show_table(const struct se_license_table *table);
static enum se_license_kind test_kind(const char *path);
static char *test_read_file(const char *path, size_t most, size_t *length);
static int test_case(const char *directory);
static void test_unit_fields(void);
static void test_unit_index(void);
static void test_unit_utf8(void);
static void test_unit_same(void);
static int test_names_once(const struct se_license_table *table, const struct se_license_entry *entries, size_t entry_count);
static void test_unit_random(void);
static void test_unit_dropped(void);
static int test_fail_each(const char *index, size_t length, size_t items, size_t dropped);
static void test_unit_memory(void);
static int test_fail_allocation(void);
static int test_read_text(struct se_license_table *table, const char *text, const struct se_license_entry *entries, size_t entry_count);

/*
 * Runs the examples named, or the unit checks.
 */
int
main(
	int argc,
	char **argv)
{
	int compared;
	int passed;
	int cases;
	int i;

	/* Needs something to do. */
	if (argc < 2) {
		fprintf(stderr, "usage: license-index-host-test --unit | CASE...\n");
		return 2;
	}

	/* Runs the checks that have no example. */
	compared = strcmp(argv[1], "--unit");
	if (compared == 0) {
		test_unit_fields();
		test_unit_index();
		test_unit_utf8();
		test_unit_same();
		test_unit_random();
		test_unit_dropped();
		test_unit_memory();
		printf("unit: %d failed\n", test_failures);
		if (test_failures != 0)
			return 1;

		/* Succeeded: every check holds. */
		return 0;
	}

	/* Runs every example named. */
	cases = 0;
	passed = 0;
	for (i = 1; i < argc; i++) {
		cases++;
		passed += test_case(argv[i]);
	}

	/* Reports how many examples agree. */
	printf("cases: %d of %d agree\n", passed, cases);
	if (passed != cases)
		return 1;

	/* Succeeded: every example agrees. */
	return 0;
}

/* Stands for malloc (ld --wrap). */
void *
__wrap_malloc(
	size_t size)
{
	int fails;
	void *memory;

	/* Gives NULL when this allocation is to fail. */
	fails = test_fail_allocation();
	if (fails)
		return NULL;


	/* Else the C library allocates. */
	memory = __real_malloc(size);

	/* Reports what the C library gave. */
	return memory;
}

/* Stands for calloc (ld --wrap). */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	int fails;
	void *memory;

	/* Gives NULL when this allocation is to fail. */
	fails = test_fail_allocation();
	if (fails)
		return NULL;


	/* Else the C library allocates and clears. */
	memory = __real_calloc(count, size);

	/* Reports what the C library gave. */
	return memory;
}

/* Stands for realloc (ld --wrap). */
void *
__wrap_realloc(
	void *old,
	size_t size)
{
	int fails;
	void *memory;

	/* Gives NULL, keeping the old memory, when this allocation is to fail. */
	fails = test_fail_allocation();
	if (fails)
		return NULL;


	/* Else the C library grows the memory. */
	memory = __real_realloc(old, size);

	/* Reports what the C library gave. */
	return memory;
}

/* Records one check of the unit part. */
static void
test_check(
	int holds,
	const char *what)
{
	/* Says which check does not hold. */
	if (!holds) {
		printf("FAIL %s\n", what);
		test_failures++;
	}
}

/* Adds one line of what the reader shows. */
static void
test_show(
	const char *keyword,
	const char *text)
{
	int written;
	size_t room;

	/* Appends "keyword text", or the keyword alone. */
	room = sizeof(test_shown) - test_shown_length;
	if (text == NULL) {
		written = snprintf(test_shown + test_shown_length, room, "%s\n", keyword);
	} else {
		written = snprintf(test_shown + test_shown_length, room, "%s %s\n", keyword, text);
	}

	/* A case never fills the buffer; stop rather than compare a cut text. */
	if (written < 0 || (size_t)written >= room) {
		fprintf(stderr, "license-index-host-test: the shown text is too long\n");
		exit(2);
	}

	/* Counts the line added. */
	test_shown_length += (size_t)written;
}

/* Adds the line of one name: as keyword when it can be read, else as unreadable. */
static void
test_show_entry(
	const char *keyword,
	const struct se_license_entry *entry)
{
	char name[TEST_NAME_MAX + 2];

	/* A file that can be opened is shown under its keyword. */
	if (entry->kind == SE_LICENSE_FILE) {
		test_show(keyword, entry->name);
		return;
	}

	/* A directory is told apart by a slash. */
	if (entry->kind == SE_LICENSE_DIRECTORY) {
		snprintf(name, sizeof(name), "%s/", entry->name);
		test_show("unreadable", name);
		return;
	}


	/* Anything else that cannot be read is named as it is. */
	test_show("unreadable", entry->name);
}

/* Writes a table out in the form of expect. */
static void
test_show_table(
	const struct se_license_table *table)
{
	const struct se_license_item *item;
	char heading[TEST_NAME_MAX * 4];
	char dropped[32];
	size_t i;
	size_t j;

	/* Starts an empty text. */
	test_shown_length = 0;
	test_shown[0] = '\0';

	/* Says first that there is no index. */
	if (!table->indexed)
		test_show("noindex", NULL);

	/* Shows each item with its texts and the files beside them. */
	for (i = 0; i < table->item_count; i++) {
		item = &table->items[i];
		snprintf(heading, sizeof(heading), "%s|%s|%s", item->name, item->version, item->license);
		test_show("item", heading);
		for (j = 0; j < item->file_count; j++)
			test_show_entry("file", &item->files[j]);

		/* Shows the files beside the texts. */
		for (j = 0; j < item->extra_count; j++)
			test_show_entry("extra", &item->extras[j]);
	}

	/* Says how many items a fault dropped. */
	if (table->dropped_count != 0) {
		snprintf(dropped, sizeof(dropped), "%lu", (unsigned long)table->dropped_count);
		test_show("dropped", dropped);
	}

	/* Shows the names that no item holds. */
	for (i = 0; i < table->other_count; i++)
		test_show_entry("other", &table->others[i]);
}

/* Finds what a name of an example is, without following a link. */
static enum se_license_kind
test_kind(
	const char *path)
{
	struct stat status;
	int result;
	int fd;

	/* Looks at the name itself. */
	result = lstat(path, &status);
	if (result != 0)
		return SE_LICENSE_UNREADABLE;

	/* A link, a directory and a special file are what they are. */
	if (S_ISLNK(status.st_mode))
		return SE_LICENSE_LINK;

	/* A directory is told apart from a file. */
	if (S_ISDIR(status.st_mode))
		return SE_LICENSE_DIRECTORY;

	/* A fifo, a socket or a device is special. */
	if (!S_ISREG(status.st_mode))
		return SE_LICENSE_SPECIAL;

	/* An ordinary file is readable when it can be opened. */
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return SE_LICENSE_UNREADABLE;

	/* Closes the file opened only to try it. */
	close(fd);

	/* Succeeded: a file that can be opened. */
	return SE_LICENSE_FILE;
}

/*
 * Reads at most `most` bytes of a file into a new buffer of just that size,
 * so that the sanitizer sees a read past the end.  Returns NULL when the
 * file cannot be read.
 */
static char *
test_read_file(
	const char *path,
	size_t most,
	size_t *length)
{
	FILE *file;
	char *whole;
	char *exact;
	size_t got;

	/* Opens the file. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;

	/* Reads as much as was asked for. */
	whole = malloc(most + 1);
	if (whole == NULL) {
		fclose(file);
		return NULL;
	}

	/* Reads the bytes and closes the file. */
	got = fread(whole, 1, most, file);
	fclose(file);

	/* Copies it into a buffer of exactly that size. */
	exact = malloc(got == 0 ? 1 : got);
	if (exact == NULL) {
		free(whole);
		return NULL;
	}

	/* Copies the bytes and drops the larger buffer. */
	memcpy(exact, whole, got);
	free(whole);

	/* Succeeded: the caller frees the buffer. */
	*length = got;
	return exact;
}

/* Runs one example; returns 1 when the reader shows what expect says, else 0. */
static int
test_case(
	const char *directory)
{
	static struct se_license_entry entries[TEST_ENTRY_MAX];
	static char names[TEST_ENTRY_MAX][TEST_NAME_MAX];
	struct se_license_table table;
	struct dirent *found;
	DIR *listing;
	char path[TEST_PATH_MAX];
	char *index;
	char *expect;
	const char *body;
	size_t index_length;
	size_t expect_length;
	size_t verdict_length;
	size_t length;
	size_t count;
	size_t i;
	int compared;
	int error;
	int agrees;

	/* Lists the names of D as the caller of the reader would. */
	snprintf(path, sizeof(path), "%s/D", directory);
	listing = opendir(path);
	if (listing == NULL) {
		printf("FAIL %s: cannot open D: %s\n", directory, strerror(errno));
		return 0;
	}

	/* Takes every name but "." and "..", with what it is. */
	count = 0;
	index = NULL;
	index_length = 0;
	for (;;) {
		found = readdir(listing);
		if (found == NULL)
			break;

		/* Passes over the directory itself. */
		compared = strcmp(found->d_name, ".");
		if (compared == 0)
			continue;

		/* Passes over the directory above. */
		compared = strcmp(found->d_name, "..");
		if (compared == 0)
			continue;

		/* Refuses an example of too many names. */
		if (count == TEST_ENTRY_MAX) {
			printf("FAIL %s: too many names\n", directory);
			closedir(listing);
			free(index);
			return 0;
		}

		/* Keeps the name and what it is. */
		snprintf(names[count], sizeof(names[count]), "%s", found->d_name);
		snprintf(path, sizeof(path), "%s/D/%s", directory, found->d_name);
		entries[count].name = names[count];
		entries[count].kind = test_kind(path);

		/* Reads the index when it is a file that can be opened. */
		compared = strcmp(found->d_name, SE_LICENSE_INDEX_NAME);
		if (compared == 0 && entries[count].kind == SE_LICENSE_FILE)
			index = test_read_file(path, SE_LICENSE_INDEX_MAX + 1, &index_length);

		/* Counts the name. */
		count++;
	}

	/* Closes the directory. */
	closedir(listing);

	/* Reads the expectation. */
	snprintf(path, sizeof(path), "%s/expect", directory);
	expect = test_read_file(path, TEST_SHOWN_MAX - 1, &expect_length);
	if (expect == NULL) {
		printf("FAIL %s: cannot read expect\n", directory);
		free(index);
		return 0;
	}

	/* Takes the verdict line off; the rest is what a reader shows. */
	body = memchr(expect, '\n', expect_length);
	if (body == NULL) {
		printf("FAIL %s: expect has no line\n", directory);
		free(index);
		free(expect);
		return 0;
	}

	/* Steps past the newline of the verdict. */
	body++;
	verdict_length = (size_t)(body - expect);

	/* The verdict must be one of the three. */
	agrees = 0;
	for (i = 0; i < sizeof(test_verdicts) / sizeof(test_verdicts[0]); i++) {
		length = strlen(test_verdicts[i]);
		if (verdict_length == length) {
			compared = memcmp(expect, test_verdicts[i], verdict_length);
			if (compared == 0)
				agrees = 1;
		}
	}

	/* Refuses an expect whose first line is no verdict. */
	if (!agrees) {
		printf("FAIL %s: the first line of expect is not a verdict\n", directory);
		free(index);
		free(expect);
		return 0;
	}

	/* Reads the directory, then forgets the caller's copies before looking. */
	error = se_license_table_read(&table, index, index_length, entries, count);
	free(index);
	memset(names, 0, sizeof(names));
	memset(entries, 0, sizeof(entries));
	if (error != 0) {
		printf("FAIL %s: the reader returned %d\n", directory, error);
		free(expect);
		return 0;
	}

	/* Compares what the table holds with the expectation. */
	test_show_table(&table);
	se_license_table_free(&table);
	agrees = 0;
	if (expect_length - verdict_length == test_shown_length) {
		compared = memcmp(body, test_shown, test_shown_length);
		if (compared == 0)
			agrees = 1;
	}

	/* Says how the two differ. */
	if (!agrees)
		printf("FAIL %s: expected\n%.*sshown\n%s", directory, (int)(expect_length - verdict_length), body, test_shown);

	/* Frees the expectation. */
	free(expect);

	/* Reports whether the example agrees. */
	return agrees;
}

/* Reads a text written in the test, from a buffer of just its size. */
static int
test_read_text(
	struct se_license_table *table,
	const char *text,
	const struct se_license_entry *entries,
	size_t entry_count)
{
	char *exact;
	size_t length;
	int error;

	/* Copies the text without its NUL, so a read past the end is seen. */
	length = strlen(text);
	exact = malloc(length == 0 ? 1 : length);
	if (exact == NULL)
		return ENOMEM;

	/* Copies the text. */
	memcpy(exact, text, length);

	/* Reads it and drops the copy. */
	error = se_license_table_read(table, exact, length, entries, entry_count);
	free(exact);

	/* Reports the reader's answer. */
	return error;
}

/* Checks the fields the examples do not list: www, note, version and their absence. */
static void
test_unit_fields(void)
{
	static const struct se_license_entry entries[] = {
		{ "LICENSE", SE_LICENSE_FILE },
		{ "+LICENSE", SE_LICENSE_FILE },
		{ "b", SE_LICENSE_FILE },
		{ "a", SE_LICENSE_FILE }
	};
	struct se_license_table table;
	const struct se_license_item *item;
	int compared;
	int error;

	/* One item with every field and one with only the required ones. */
	error = test_read_text(&table,
			       "name=WebP parts\nversion=1.5.0\nlicense=BSD-3-Clause\nwww=https://chromium.googlesource.com/webm/libwebp\nnote=The values and decoding steps were taken from libwebp.\nfiles=  LICENSE  \n\nname=Bare\nlicense=MIT\nfiles=\n",
			       entries, 4);
	test_check(error == 0, "fields: read");
	test_check(table.indexed == 1, "fields: indexed");
	test_check(table.item_count == 2, "fields: two items");
	test_check(table.dropped_count == 0, "fields: nothing dropped");
	if (table.item_count == 2) {
		item = &table.items[0];
		compared = strcmp(item->name, "WebP parts");
		test_check(compared == 0, "fields: name");
		compared = strcmp(item->version, "1.5.0");
		test_check(compared == 0, "fields: version");
		compared = strcmp(item->license, "BSD-3-Clause");
		test_check(compared == 0, "fields: license");
		compared = strcmp(item->www, "https://chromium.googlesource.com/webm/libwebp");
		test_check(compared == 0, "fields: www");
		compared = strcmp(item->note, "The values and decoding steps were taken from libwebp.");
		test_check(compared == 0, "fields: note");
		test_check(item->file_count == 1, "fields: spaces around one name");
		item = &table.items[1];
		compared = strcmp(item->version, "");
		test_check(compared == 0, "fields: no version");
		compared = strcmp(item->www, "");
		test_check(compared == 0, "fields: no www");
		compared = strcmp(item->note, "");
		test_check(compared == 0, "fields: no note");
		test_check(item->file_count == 0, "fields: no files");
		test_check(item->extra_count == 0, "fields: no extra");
	}

	/* The other names come in the order of their bytes, the index left out. */
	test_check(table.other_count == 2, "fields: two others");
	if (table.other_count == 2) {
		compared = strcmp(table.others[0].name, "a");
		test_check(compared == 0, "fields: first other");
		compared = strcmp(table.others[1].name, "b");
		test_check(compared == 0, "fields: second other");
	}

	/* Freeing twice is allowed. */
	se_license_table_free(&table);
	se_license_table_free(&table);
	test_check(table.item_count == 0 && table.items == NULL, "fields: freed table is empty");
}

/* Checks the ways an index is not there for the reader. */
static void
test_unit_index(void)
{
	static const struct se_license_entry plain[] = {
		{ "+LICENSE", SE_LICENSE_FILE },
		{ "LICENSE", SE_LICENSE_FILE }
	};
	static const struct se_license_entry linked[] = {
		{ "+LICENSE", SE_LICENSE_LINK },
		{ "LICENSE", SE_LICENSE_FILE }
	};
	static const struct se_license_entry special[] = {
		{ "+LICENSE", SE_LICENSE_SPECIAL }
	};
	static const char good[] = "name=Good\nlicense=Zlib\nfiles=LICENSE\n";
	struct se_license_table table;
	int error;

	/* The bytes of an index the caller could not read are not there. */
	error = se_license_table_read(&table, NULL, 0, plain, 2);
	test_check(error == 0 && table.indexed == 0, "index: not read");
	test_check(table.other_count == 2, "index: not read, two names");
	if (table.other_count == 2)
		test_check(table.others[0].kind == SE_LICENSE_UNREADABLE, "index: not read is unreadable");

	/* Frees the table. */
	se_license_table_free(&table);

	/* Bytes given for a link or a special file are not used. */
	error = test_read_text(&table, good, linked, 2);
	test_check(error == 0 && table.indexed == 0 && table.item_count == 0, "index: a link is not followed");
	se_license_table_free(&table);
	error = test_read_text(&table, good, special, 1);
	test_check(error == 0 && table.indexed == 0, "index: a special file");
	se_license_table_free(&table);

	/* A directory that holds nothing. */
	error = se_license_table_read(&table, NULL, 0, NULL, 0);
	test_check(error == 0 && table.indexed == 0 && table.other_count == 0, "index: empty directory");
	se_license_table_free(&table);

	/* An item of no files needs no name in the directory. */
	error = test_read_text(&table, "name=A\nlicense=MIT\nfiles=\n", NULL, 0);
	test_check(error == 0 && table.indexed == 1 && table.item_count == 1, "index: no names at all");
	se_license_table_free(&table);

	/* An unknown key given twice drops its item, as a known one does. */
	error = test_read_text(&table, "name=A\nlicense=MIT\nfiles=\nx=1\nx=2\n", NULL, 0);
	test_check(error == 0 && table.indexed == 0, "index: unknown key twice");
	se_license_table_free(&table);
}

/* Checks which bytes count as UTF-8, at the edges of each length. */
static void
test_unit_utf8(void)
{
	static const char *const right[] = {
		"\x7e", "\xc2\x80", "\xdf\xbf", "\xe0\xa0\x80", "\xed\x9f\xbf",
		"\xee\x80\x80", "\xef\xbf\xbf", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf",
		"\xe6\x97\xa5\xe6\x9c\xac"
	};
	static const char *const wrong[] = {
		"\x80", "\xc0\x80", "\xc1\xbf", "\xc2", "\xc2\x41", "\xe0\x80\x80",
		"\xed\xa0\x80", "\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80",
		"\xe6\x97", "\xe6\x97\x41", "\xff"
	};
	struct se_license_table table;
	char text[128];
	char label[64];
	size_t i;
	int error;

	/* Each right sequence is part of a name. */
	for (i = 0; i < sizeof(right) / sizeof(right[0]); i++) {
		snprintf(text, sizeof(text), "name=a%s\nlicense=MIT\nfiles=\n", right[i]);
		error = test_read_text(&table, text, NULL, 0);
		snprintf(label, sizeof(label), "utf8: right %u", (unsigned)i);
		test_check(error == 0 && table.item_count == 1, label);
		se_license_table_free(&table);
	}

	/* Each wrong one makes the whole index unusable, at the end of the bytes too. */
	for (i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		snprintf(text, sizeof(text), "name=A\nlicense=MIT\nfiles=\n\n#%s", wrong[i]);
		error = test_read_text(&table, text, NULL, 0);
		snprintf(label, sizeof(label), "utf8: wrong %u", (unsigned)i);
		test_check(error == 0 && table.indexed == 0, label);
		se_license_table_free(&table);
	}
}

/* Checks which items are shown as one. */
static void
test_unit_same(void)
{
	static const struct se_license_entry entries[] = {
		{ "LICENSE", SE_LICENSE_FILE },
		{ "WHENCE", SE_LICENSE_FILE },
		{ "copy", SE_LICENSE_FILE }
	};
	static const char items[] =
		"name=A\nversion=1\nlicense=MIT\nwww=w\nnote=n\nfiles=LICENSE\n\n"
		"name=A\nversion=1\nlicense=MIT\nwww=w\nnote=n\nfiles=copy\n\n"
		"name=B\nversion=1\nlicense=MIT\nwww=w\nnote=n\nfiles=LICENSE\n\n"
		"name=A\nversion=2\nlicense=MIT\nwww=w\nnote=n\nfiles=LICENSE\n\n"
		"name=A\nversion=1\nlicense=ISC\nwww=w\nnote=n\nfiles=LICENSE\n\n"
		"name=A\nversion=1\nlicense=MIT\nwww=x\nnote=n\nfiles=LICENSE\n\n"
		"name=A\nversion=1\nlicense=MIT\nwww=w\nnote=m\nfiles=LICENSE\n\n"
		"name=A\nversion=1\nlicense=MIT\nwww=w\nnote=n\nfiles=LICENSE\nextra=WHENCE\n\n"
		"name=A\nversion=1\nlicense=MIT\nwww=w\nnote=n\nfiles=LICENSE copy\n\n"
		"name=A\nlicense=MIT\nfiles=\n\n"
		"name=A\nlicense=MIT\nfiles=\n";
	struct se_license_text text;
	struct se_license_text same;
	struct se_license_text changed;
	struct se_license_text shorter;
	struct se_license_text missing;
	struct se_license_text two[2];
	struct se_license_table table;
	const struct se_license_item *item;
	char label[64];
	size_t i;
	int error;
	int result;

	/* The texts: two copies alike, one of other bytes, one cut, one not read. */
	text.bytes = "abc\n";
	text.length = 4;
	same.bytes = "abc\n";
	same.length = 4;
	changed.bytes = "abd\n";
	changed.length = 4;
	shorter.bytes = "abc";
	shorter.length = 3;
	missing.bytes = NULL;
	missing.length = 0;

	/* Reads the items to compare. */
	error = test_read_text(&table, items, entries, 3);
	test_check(error == 0 && table.item_count == 11, "same: read");
	if (table.item_count != 11) {
		se_license_table_free(&table);
		return;
	}

	/* Takes the first item to compare the others with. */
	item = &table.items[0];

	/* A copy under another name is the same; the other texts are not. */
	result = se_license_item_same(item, &text, &table.items[1], &same);
	test_check(result == 1, "same: equal items");
	result = se_license_item_same(item, &text, &table.items[1], &changed);
	test_check(result == 0, "same: other bytes");
	result = se_license_item_same(item, &text, &table.items[1], &shorter);
	test_check(result == 0, "same: other length");
	result = se_license_item_same(item, &text, &table.items[1], &missing);
	test_check(result == 0, "same: text not read");
	result = se_license_item_same(item, &missing, &table.items[1], &missing);
	test_check(result == 0, "same: neither read");

	/* A difference in any field, an extra file or one more text keeps them apart. */
	for (i = 2; i <= 8; i++) {
		two[0] = same;
		two[1] = same;
		result = se_license_item_same(item, &text, &table.items[i], two);
		snprintf(label, sizeof(label), "same: item %u differs", (unsigned)i);
		test_check(result == 0, label);
		result = se_license_item_same(&table.items[i], two, item, &text);
		test_check(result == 0, label);
	}

	/* Two items of no text are the same. */
	result = se_license_item_same(&table.items[9], NULL, &table.items[10], NULL);
	test_check(result == 1, "same: no texts");
	se_license_table_free(&table);
}

/* Tells whether every name of the directory is told once: by items, or as one other name. */
static int
test_names_once(
	const struct se_license_table *table,
	const struct se_license_entry *entries,
	size_t entry_count)
{
	const struct se_license_item *item;
	size_t named_total;
	size_t listed_total;
	size_t named;
	size_t in_item;
	size_t others;
	size_t i;
	size_t j;
	size_t k;
	int compared;
	int is_index;

	/* A table with no index has no items. */
	if (!table->indexed && table->item_count != 0)
		return 0;

	/* Looks for each name among the items and the other names. */
	named_total = 0;
	for (k = 0; k < entry_count; k++) {
		named = 0;
		for (i = 0; i < table->item_count; i++) {
			item = &table->items[i];
			in_item = 0;
			for (j = 0; j < item->file_count; j++) {
				compared = strcmp(item->files[j].name, entries[k].name);
				if (compared == 0 && item->files[j].kind == entries[k].kind)
					in_item++;
			}

			/* Counts the extra files of the name in the item. */
			for (j = 0; j < item->extra_count; j++) {
				compared = strcmp(item->extras[j].name, entries[k].name);
				if (compared == 0 && item->extras[j].kind == entries[k].kind)
					in_item++;
			}

			/* One item names a file once. */
			if (in_item > 1)
				return 0;

			/* Adds what this item names to the count. */
			named += in_item;
		}

		/* Adds the count of the name to the total. */
		named_total += named;


		/* Counts the other names that are this name. */
		others = 0;
		for (i = 0; i < table->other_count; i++) {
			compared = strcmp(table->others[i].name, entries[k].name);
			if (compared == 0 && table->others[i].kind == entries[k].kind)
				others++;
		}

		/* The index in use is told nowhere; a named file not among the others; the rest once there. */
		compared = strcmp(entries[k].name, SE_LICENSE_INDEX_NAME);
		is_index = 0;
		if (compared == 0)
			is_index = 1;

		/* Judges the counts by what the name is. */
		if (table->indexed && is_index) {
			if (named != 0 || others != 0)
				return 0;
		} else if (named != 0) {
			if (others != 0)
				return 0;
		} else if (others != 1) {
			return 0;
		}
	}

	/* The items name nothing that the directory does not hold. */
	listed_total = 0;
	for (i = 0; i < table->item_count; i++)
		listed_total += table->items[i].file_count + table->items[i].extra_count;

	/* The items name no more than was found. */
	if (listed_total != named_total)
		return 0;

	/* Succeeded: every name is told once. */
	return 1;
}

/*
 * Reads indexes made of random right items, right lines and wrong pieces,
 * and checks that every name of the directory is told once.  The sanitizers
 * check that the reader stays within its bytes.
 */
static void
test_unit_random(void)
{
	static const char *const items[] = {
		"name=A\nlicense=M\nfiles=a\n\n",
		"name=B\nlicense=M\nfiles=a b\nextra=c\n\n",
		"name=C\nlicense=M\nfiles=\n\n",
		"name=D\nlicense=M\nfiles=ab\nnote=n\n\n"
	};
	static const char *const lines[] = {
		"name=x\n", "license=y\n", "files=a\n", "files=a b\n", "files=c ab\n",
		"extra=b\n", "extra=c\n", "note=n\n", "version=1\n", "\n", "# c\n"
	};
	static const char *const wrong[] = {
		"name=", "files=", "extra=", "note= \n", "\n", " ", "  \n", "=", "#", "a",
		"..", "/", "+LICENSE", "\t", "\r", "\xc2", "\xe6\x97\xa5"
	};
	static const struct se_license_entry entries[] = {
		{ "a", SE_LICENSE_FILE },
		{ "b", SE_LICENSE_UNREADABLE },
		{ "+LICENSE", SE_LICENSE_FILE },
		{ "ab", SE_LICENSE_DIRECTORY },
		{ "c", SE_LICENSE_LINK },
		{ "d", SE_LICENSE_SPECIAL }
	};
	struct se_license_table table;
	const char *piece;
	char *exact;
	char text[2048];
	size_t length;
	size_t piece_length;
	unsigned long state;
	unsigned long kind;
	int with_items;
	int with_dropped;
	int round;
	int steps;
	int step;
	int error;
	int once;

	/* A fixed seed makes every run read the same indexes. */
	state = 1;
	with_items = 0;
	with_dropped = 0;
	for (round = 0; round < TEST_MUTATIONS; round++) {
		/* Strings pieces together: right items the most, wrong pieces the fewest. */
		length = 0;
		state = state * 1103515245UL + 12345UL;
		steps = (int)((state >> 8) % 24UL);
		for (step = 0; step < steps; step++) {
			state = state * 1103515245UL + 12345UL;
			kind = (state >> 8) % 20UL;
			state = state * 1103515245UL + 12345UL;
			if (kind < 10UL) {
				piece = items[(state >> 8) % (sizeof(items) / sizeof(items[0]))];
			} else if (kind < 18UL) {
				piece = lines[(state >> 8) % (sizeof(lines) / sizeof(lines[0]))];
			} else {
				piece = wrong[(state >> 8) % (sizeof(wrong) / sizeof(wrong[0]))];
			}

			/* Appends the piece while it fits. */
			piece_length = strlen(piece);
			if (length + piece_length > sizeof(text))
				break;

			/* Copies the piece after the others. */
			memcpy(text + length, piece, piece_length);
			length += piece_length;
		}

		/* Reads them from a buffer of just their size. */
		exact = malloc(length == 0 ? 1 : length);
		if (exact == NULL) {
			test_check(0, "random: memory");
			return;
		}

		/* Copies the pieces into it. */
		memcpy(exact, text, length);
		error = se_license_table_read(&table, exact, length, entries, 6);
		free(exact);
		test_check(error == 0, "random: read");

		/* Every name must be told once, whatever the index held. */
		once = test_names_once(&table, entries, 6);
		test_check(once, "random: every name once");
		test_check(table.dropped_count <= SE_LICENSE_ITEM_MAX, "random: dropped count");

		/* Counts the rounds that reached the items and the drops. */
		if (table.item_count != 0)
			with_items++;

		/* Counts a round with items. */
		if (table.dropped_count != 0)
			with_dropped++;

		/* Counts a round with dropped items and frees the table. */
		se_license_table_free(&table);
	}

	/* The mix must reach both, or the check above has checked little. */
	printf("random: %d of %d with items, %d with dropped items\n", with_items, TEST_MUTATIONS, with_dropped);
	test_check(with_items > TEST_MUTATIONS / 10, "random: rounds with items");
	test_check(with_dropped > TEST_MUTATIONS / 10, "random: rounds with dropped items");
}

/* Checks the count of dropped items at the limit of items. */
static void
test_unit_dropped(void)
{
	char text[(SE_LICENSE_ITEM_MAX + 1) * 3 + 1];
	struct se_license_table table;
	size_t i;
	int error;

	/* One wrong item more than the limit, each of one line and an empty line. */
	for (i = 0; i <= SE_LICENSE_ITEM_MAX; i++)
		memcpy(text + i * 3, "x\n\n", 3);

	/* Ends the text. */
	text[(SE_LICENSE_ITEM_MAX + 1) * 3] = '\0';

	/* Past the limit the index is not used, and nothing counts as dropped. */
	error = test_read_text(&table, text, NULL, 0);
	test_check(error == 0 && table.indexed == 0 && table.dropped_count == 0, "dropped: past the limit");
	se_license_table_free(&table);

	/* At the limit every one of them is counted. */
	text[SE_LICENSE_ITEM_MAX * 3] = '\0';
	error = test_read_text(&table, text, NULL, 0);
	test_check(error == 0 && table.indexed == 0 && table.dropped_count == SE_LICENSE_ITEM_MAX, "dropped: at the limit");
	se_license_table_free(&table);
}

/*
 * Fails each allocation of a reading in turn: the reader must report ENOMEM
 * and keep nothing, which the leak detector checks.  index is NULL to read
 * a directory with no index.  Returns how many allocations were failed.
 */
static int
test_fail_each(
	const char *index,
	size_t length,
	size_t items,
	size_t dropped)
{
	static const struct se_license_entry entries[] = {
		{ "a", SE_LICENSE_FILE },
		{ "b", SE_LICENSE_FILE },
		{ "+LICENSE", SE_LICENSE_FILE },
		{ "z", SE_LICENSE_FILE }
	};
	struct se_license_table table;
	long turn;
	int failed;
	int error;
	int empty;

	/* Lets one more allocation succeed on every turn, until none fails. */
	failed = 0;
	for (turn = 0; turn < 64; turn++) {
		test_allocation_failed = 0;
		test_allocations_left = turn;
		error = se_license_table_read(&table, index, length, entries, 4);
		test_allocations_left = -1;

		/* With no failure left the reading is whole. */
		if (!test_allocation_failed) {
			test_check(error == 0, "memory: whole reading");
			test_check(table.item_count == items && table.dropped_count == dropped, "memory: whole table");
			se_license_table_free(&table);
			return failed;
		}

		/* A failed allocation is reported and leaves the table empty. */
		empty = 0;
		if (table.items == NULL &&
		    table.others == NULL &&
		    table.text == NULL &&
		    table.names == NULL &&
		    table.item_count == 0 &&
		    table.other_count == 0)
			empty = 1;
		test_check(error == ENOMEM, "memory: reported");
		test_check(empty, "memory: nothing kept");
		se_license_table_free(&table);
		failed++;
	}

	/* A reading never takes this many allocations. */
	test_check(0, "memory: no end");
	return failed;
}

/* Checks every way an allocation can fail. */
static void
test_unit_memory(void)
{
	static const char text[] =
		"name=A\nlicense=M\nfiles=a\nextra=b\nk1=1\nk2=1\nk3=1\nk4=1\nk5=1\nk6=1\nk7=1\nk8=1\nk9=1\n\n"
		"name=B\nlicense=M\nfiles=a b\nextra=absent\n\n"
		"name=C\nlicense=M\nfiles=b a\n";
	int failed;

	/* Items with many keys and extra files, and one dropped after its texts were taken. */
	failed = test_fail_each(text, sizeof(text) - 1, 2, 1);
	test_check(failed >= 8, "memory: allocations of an index");
	printf("memory: %d allocations of an index failed in turn\n", failed);

	/* A directory with no index: its names are all that is allocated. */
	failed = test_fail_each(NULL, 0, 0, 0);
	test_check(failed >= 3, "memory: allocations without an index");
	printf("memory: %d allocations without an index failed in turn\n", failed);
}

/* Fails the allocation whose turn has come; the linker sends every allocation here. */
static int
test_fail_allocation(void)
{
	/* Below 0 no allocation is made to fail. */
	if (test_allocations_left < 0)
		return 0;

	/* Lets the allocations before the turn succeed. */
	if (test_allocations_left > 0) {
		test_allocations_left--;
		return 0;
	}

	/* Records that a failure was given out. */
	test_allocation_failed = 1;
	return 1;
}
