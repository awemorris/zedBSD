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
 * tests/license-index-host-test.sh builds and runs both.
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
static void test_unit_random(void);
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
		printf("unit: %d failed\n", test_failures);
		if (test_failures != 0)
			return 1;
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

	test_show("unreadable", entry->name);
}

/* Writes a table out in the form of expect. */
static void
test_show_table(
	const struct se_license_table *table)
{
	const struct se_license_item *item;
	char heading[TEST_NAME_MAX * 4];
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
		for (j = 0; j < item->extra_count; j++)
			test_show_entry("extra", &item->extras[j]);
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
	if (S_ISDIR(status.st_mode))
		return SE_LICENSE_DIRECTORY;
	if (!S_ISREG(status.st_mode))
		return SE_LICENSE_SPECIAL;

	/* An ordinary file is readable when it can be opened. */
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return SE_LICENSE_UNREADABLE;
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
	got = fread(whole, 1, most, file);
	fclose(file);

	/* Copies it into a buffer of exactly that size. */
	exact = malloc(got == 0 ? 1 : got);
	if (exact == NULL) {
		free(whole);
		return NULL;
	}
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
		compared = strcmp(found->d_name, ".");
		if (compared == 0)
			continue;
		compared = strcmp(found->d_name, "..");
		if (compared == 0)
			continue;
		if (count == TEST_ENTRY_MAX) {
			printf("FAIL %s: too many names\n", directory);
			closedir(listing);
			free(index);
			return 0;
		}
		snprintf(names[count], sizeof(names[count]), "%s", found->d_name);
		snprintf(path, sizeof(path), "%s/D/%s", directory, found->d_name);
		entries[count].name = names[count];
		entries[count].kind = test_kind(path);

		/* Reads the index when it is a file that can be opened. */
		compared = strcmp(found->d_name, SE_LICENSE_INDEX_NAME);
		if (compared == 0 && entries[count].kind == SE_LICENSE_FILE)
			index = test_read_file(path, SE_LICENSE_INDEX_MAX + 1, &index_length);
		count++;
	}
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
	if (!agrees)
		printf("FAIL %s: expected\n%.*sshown\n%s", directory, (int)(expect_length - verdict_length), body, test_shown);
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
	int error;

	/* One item with every field and one with only the required ones. */
	error = test_read_text(&table,
			       "name=JPEG parts\nversion=3.1.0\nlicense=IJG\nwww=https://libjpeg-turbo.org/\nnote=This software is based in part on the work of the Independent JPEG Group.\nfiles=  LICENSE  \n\nname=Bare\nlicense=MIT\nfiles=\n",
			       entries, 4);
	test_check(error == 0, "fields: read");
	test_check(table.indexed == 1, "fields: indexed");
	test_check(table.item_count == 2, "fields: two items");
	if (table.item_count == 2) {
		item = &table.items[0];
		test_check(strcmp(item->name, "JPEG parts") == 0, "fields: name");
		test_check(strcmp(item->version, "3.1.0") == 0, "fields: version");
		test_check(strcmp(item->license, "IJG") == 0, "fields: license");
		test_check(strcmp(item->www, "https://libjpeg-turbo.org/") == 0, "fields: www");
		test_check(strcmp(item->note, "This software is based in part on the work of the Independent JPEG Group.") == 0, "fields: note");
		test_check(item->file_count == 1, "fields: spaces around one name");
		item = &table.items[1];
		test_check(strcmp(item->version, "") == 0, "fields: no version");
		test_check(strcmp(item->www, "") == 0, "fields: no www");
		test_check(strcmp(item->note, "") == 0, "fields: no note");
		test_check(item->file_count == 0, "fields: no files");
		test_check(item->extra_count == 0, "fields: no extra");
	}

	/* The other names come in the order of their bytes, the index left out. */
	test_check(table.other_count == 2, "fields: two others");
	if (table.other_count == 2) {
		test_check(strcmp(table.others[0].name, "a") == 0, "fields: first other");
		test_check(strcmp(table.others[1].name, "b") == 0, "fields: second other");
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

/*
 * Reads indexes made of random pieces.  What they hold is not checked; the
 * sanitizers check that the reader stays within its bytes.
 */
static void
test_unit_random(void)
{
	static const char *const pieces[] = {
		"name=", "license=", "files=", "extra=", "version=", "www=", "note=",
		"\n", "\n\n", " ", "=", "#", "a", "b", "..", "/", "+LICENSE", "\t", "\r",
		"\xc2", "\xe6\x97\xa5"
	};
	static const struct se_license_entry entries[] = {
		{ "a", SE_LICENSE_FILE },
		{ "b", SE_LICENSE_UNREADABLE },
		{ "+LICENSE", SE_LICENSE_FILE },
		{ "ab", SE_LICENSE_DIRECTORY }
	};
	struct se_license_table table;
	const char *piece;
	char *exact;
	char text[2048];
	size_t length;
	size_t piece_length;
	unsigned long state;
	int round;
	int steps;
	int step;
	int error;

	/* A fixed seed makes every run read the same indexes. */
	state = 1;
	for (round = 0; round < TEST_MUTATIONS; round++) {
		/* Strings pieces together, a few hundred at most. */
		length = 0;
		state = state * 1103515245UL + 12345UL;
		steps = (int)((state >> 8) % 200UL);
		for (step = 0; step < steps; step++) {
			state = state * 1103515245UL + 12345UL;
			piece = pieces[(state >> 8) % (sizeof(pieces) / sizeof(pieces[0]))];
			piece_length = strlen(piece);
			if (length + piece_length > sizeof(text))
				break;
			memcpy(text + length, piece, piece_length);
			length += piece_length;
		}

		/* Reads them from a buffer of just their size. */
		exact = malloc(length == 0 ? 1 : length);
		if (exact == NULL) {
			test_check(0, "random: memory");
			return;
		}
		memcpy(exact, text, length);
		error = se_license_table_read(&table, exact, length, entries, 4);
		free(exact);
		test_check(error == 0, "random: read");
		se_license_table_free(&table);
	}
}
