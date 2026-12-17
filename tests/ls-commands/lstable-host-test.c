/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the ls* commands' table (userland/base/common/lstable.c).
 *
 * Every expected string is worked out by hand from the rules in lstable.h,
 * not taken from the output.  The table's output is caught with
 * open_memstream, which only this test uses.
 */

#include "userland/base/common/lstable.h"

#include <errno.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"

/*
 * The columns of the test table: NAME has the tree, SIZE and RM are
 * right-aligned, and the first three are shown unless the test chooses.
 */
static const struct lstable_column test_columns[] = {
	{"NAME", "device name", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_TREE},
	{"SIZE", "size", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT},
	{"RM", "removable", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT},
	{"MAJ:MIN", "number", 0},
	{"FSUSE%", "use", 0},
	{"LABEL", "label", 0}
};

/* The index of each column of test_columns. */
#define COLUMN_NAME	0U
#define COLUMN_SIZE	1U
#define COLUMN_RM	2U
#define COLUMN_MAJMIN	3U
#define COLUMN_FSUSE	4U
#define COLUMN_LABEL	5U
#define COLUMN_COUNT	6U

static struct lstable *new_table(void);
static char *render(struct lstable *table);
static struct lstable_row *add_name(struct lstable *table, struct lstable_row *parent, const char *name);
static void add_disk(struct lstable *table, struct lstable_row *parent, const char *name, uint64_t bytes, int removable, struct lstable_row **row_out);
static void select_columns(struct lstable *table, const char *list);
static void set_format(struct lstable *table, unsigned int format, unsigned int flags);
static void check_no_trailing_space(const char *text);
static void test_create(void);
static void test_default_choice(void);
static void test_select(void);
static void test_aligned_tree(void);
static void test_deep_tree(void);
static void test_add_row_errors(void);
static void test_setters(void);
static void test_format_size(void);
static void test_raw(void);
static void test_pairs(void);
static void test_json(void);
static void test_list_columns(void);
static void test_output_errors(void);
static void test_locale(void);

/*
 * Creates a table of the test columns and checks that it was made.
 */
static struct lstable *
new_table(
	void)
{
	struct lstable *table;

	/* Makes the table every use case starts from. */
	table = lstable_create(test_columns, COLUMN_COUNT, "blockdevices");
	CHECK(table != NULL);

	/* Hands the table to the use case. */
	return table;
}

/*
 * Prints a table into a new string; the caller frees it.
 */
static char *
render(
	struct lstable *table)
{
	char *buffer;
	size_t size;
	FILE *stream;
	int error;

	/* Opens a stream that collects the output in memory. */
	buffer = NULL;
	size = 0;
	stream = open_memstream(&buffer, &size);
	if (stream == NULL) {
		CHECK(stream != NULL);
		return strdup("");
	}

	/* Prints the table into it. */
	error = lstable_print(table, stream);
	CHECK_UNSIGNED(error, 0);

	/* Closes the stream so that the buffer holds everything. */
	fclose(stream);

	/* Hands the output to the caller. */
	return buffer;
}

/*
 * Adds a row whose NAME is set.
 */
static struct lstable_row *
add_name(
	struct lstable *table,
	struct lstable_row *parent,
	const char *name)
{
	struct lstable_row *row;
	int error;

	/* Adds the row. */
	row = lstable_add_row(table, parent);
	CHECK(row != NULL);
	if (row == NULL)
		return NULL;

	/* Sets its name. */
	error = lstable_set_text(row, COLUMN_NAME, name);
	CHECK_UNSIGNED(error, 0);

	/* Hands the row to the caller. */
	return row;
}

/*
 * Adds a row with a name, a size and the removable flag.
 */
static void
add_disk(
	struct lstable *table,
	struct lstable_row *parent,
	const char *name,
	uint64_t bytes,
	int removable,
	struct lstable_row **row_out)
{
	struct lstable_row *row;
	int error;

	/* Adds the row with its name. */
	row = add_name(table, parent, name);
	if (row == NULL)
		return;

	/* Sets its size and removable flag. */
	error = lstable_set_size(row, COLUMN_SIZE, bytes);
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_bool(row, COLUMN_RM, removable);
	CHECK_UNSIGNED(error, 0);

	/* Gives the row back when the caller wants it. */
	if (row_out != NULL)
		*row_out = row;
}

/*
 * Chooses columns and checks that the choice was accepted.
 */
static void
select_columns(
	struct lstable *table,
	const char *list)
{
	char unknown[LSTABLE_NAME_MAX];
	int error;

	/* Chooses the columns. */
	error = lstable_select(table, list, unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
}

/*
 * Sets the form and checks that it was accepted.
 */
static void
set_format(
	struct lstable *table,
	unsigned int format,
	unsigned int flags)
{
	int error;

	/* Sets the form of output. */
	error = lstable_set_format(table, format, flags);
	CHECK_UNSIGNED(error, 0);
}

/*
 * Checks that no line of a text ends with a space.
 */
static void
check_no_trailing_space(
	const char *text)
{
	size_t i;
	int found;

	/* Looks for a space right before a newline. */
	found = 0;
	for (i = 1; text[i] != '\0'; i++) {
		if (text[i] == '\n' && text[i - 1] == ' ')
			found = 1;
	}
	CHECK(found == 0);
}

/*
 * Creating a table accepts good columns and refuses bad ones.
 */
static void
test_create(void)
{
	struct lstable *table;
	struct lstable_column bad[2];
	struct lstable_column many[256];
	char long_name[LSTABLE_NAME_MAX + 1];
	char fitting_name[LSTABLE_NAME_MAX];
	size_t i;

	/* A good array makes a table. */
	table = lstable_create(test_columns, COLUMN_COUNT, "blockdevices");
	CHECK(table != NULL);
	lstable_destroy(table);

	/* No columns, no array and no root name make no table. */
	CHECK(lstable_create(test_columns, 0, "x") == NULL);
	CHECK(lstable_create(NULL, COLUMN_COUNT, "x") == NULL);
	CHECK(lstable_create(test_columns, COLUMN_COUNT, NULL) == NULL);

	/* 255 columns are the most; 256 are refused. */
	for (i = 0; i < 256; i++) {
		many[i].name = "SIZE";
		many[i].help = "size";
		many[i].flags = 0;
	}
	table = lstable_create(many, 255, "x");
	CHECK(table != NULL);
	lstable_destroy(table);
	CHECK(lstable_create(many, 256, "x") == NULL);

	/* An empty name is refused. */
	bad[0] = test_columns[0];
	bad[1].name = "";
	bad[1].help = "empty";
	bad[1].flags = 0;
	CHECK(lstable_create(bad, 2, "x") == NULL);

	/* A NULL name is refused. */
	bad[1].name = NULL;
	CHECK(lstable_create(bad, 2, "x") == NULL);

	/* A name of 32 bytes is refused, one of 31 is kept. */
	memset(long_name, 'A', LSTABLE_NAME_MAX);
	long_name[LSTABLE_NAME_MAX] = '\0';
	bad[1].name = long_name;
	CHECK(lstable_create(bad, 2, "x") == NULL);
	memset(fitting_name, 'A', LSTABLE_NAME_MAX - 1);
	fitting_name[LSTABLE_NAME_MAX - 1] = '\0';
	bad[1].name = fitting_name;
	table = lstable_create(bad, 2, "x");
	CHECK(table != NULL);
	lstable_destroy(table);

	/* Two columns with a tree are refused. */
	bad[0].name = "A";
	bad[0].flags = LSTABLE_COLUMN_TREE;
	bad[1].name = "B";
	bad[1].flags = LSTABLE_COLUMN_TREE;
	CHECK(lstable_create(bad, 2, "x") == NULL);

	/* Destroying nothing is allowed. */
	lstable_destroy(NULL);
}

/*
 * A new table shows the DEFAULT columns.
 */
static void
test_default_choice(void)
{
	struct lstable *table;

	/* Checks which columns a new table shows. */
	table = new_table();
	CHECK(lstable_column_shown(table, 0) == 1);
	CHECK(lstable_column_shown(table, 1) == 1);
	CHECK(lstable_column_shown(table, 2) == 1);
	CHECK(lstable_column_shown(table, 3) == 0);
	CHECK(lstable_column_shown(table, 5) == 0);
	CHECK(lstable_column_shown(table, 6) == 0);
	CHECK(lstable_column_shown(NULL, 0) == 0);
	lstable_destroy(table);
}

/*
 * Choosing columns by name, and what a bad choice leaves.
 */
static void
test_select(void)
{
	struct lstable *table;
	char unknown[LSTABLE_NAME_MAX];
	char small[2];
	char list[64 * 5 + 16];
	char *text;
	size_t i;
	int error;

	table = new_table();

	/* A '+' adds to the default columns, without regard to case. */
	error = lstable_select(table, "+label", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(unknown, "");
	text = render(table);
	CHECK_STRING(text, "NAME SIZE RM LABEL\n");
	free(text);

	/* A list without '+' replaces the choice, in the order given. */
	error = lstable_select(table, "maj:min,Name", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "MAJ:MIN NAME\n");
	free(text);

	/* An unknown name is refused and named, and the choice stays. */
	error = lstable_select(table, "NAME,FOO", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	CHECK_STRING(unknown, "FOO");
	text = render(table);
	CHECK_STRING(text, "MAJ:MIN NAME\n");
	free(text);

	/* An empty element is refused, with an empty name. */
	error = lstable_select(table, "NAME,,SIZE", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	CHECK_STRING(unknown, "");
	error = lstable_select(table, "+", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	CHECK_STRING(unknown, "");

	/* A '+' is allowed on the first element only. */
	error = lstable_select(table, "NAME,+SIZE", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	CHECK_STRING(unknown, "+SIZE");

	/* A small buffer gets the name cut to fit. */
	error = lstable_select(table, "FOO", small, sizeof(small));
	CHECK_UNSIGNED(error, EINVAL);
	CHECK_STRING(small, "F");

	/* Nobody may want the name. */
	error = lstable_select(table, "FOO", NULL, 0);
	CHECK_UNSIGNED(error, EINVAL);

	/* A choice of 65 columns is too many, 64 is the limit. */
	list[0] = '\0';
	for (i = 0; i < 65; i++) {
		if (i > 0)
			strcat(list, ",");
		strcat(list, "NAME");
	}
	error = lstable_select(table, list, unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	list[0] = '\0';
	for (i = 0; i < 64; i++) {
		if (i > 0)
			strcat(list, ",");
		strcat(list, "NAME");
	}
	error = lstable_select(table, list, unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);

	/* The same column twice is shown twice. */
	error = lstable_select(table, "name,name", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "NAME NAME\n");
	free(text);

	/* Each call starts from what the last one left. */
	select_columns(table, "NAME");
	error = lstable_select(table, "+SIZE", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "NAME SIZE\n");
	free(text);

	/* Choosing everything shows every column in order. */
	error = lstable_select_all(table);
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "NAME SIZE RM MAJ:MIN FSUSE% LABEL\n");
	free(text);

	/* A missing table or list is refused. */
	error = lstable_select(NULL, "NAME", unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_select(table, NULL, unknown, sizeof(unknown));
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_select_all(NULL);
	CHECK_UNSIGNED(error, EINVAL);

	lstable_destroy(table);
}

/*
 * The aligned form with a tree, in UTF-8 and ASCII, with and without
 * headings, and with exact byte counts.
 */
static void
test_aligned_tree(void)
{
	struct lstable *table;
	struct lstable_row *sda;
	char *text;

	/* Builds two disks, the first with two partitions. */
	table = new_table();
	sda = NULL;
	add_disk(table, NULL, "sda", 1536, 0, &sda);
	add_disk(table, sda, "sda1", 1024, 0, NULL);
	add_disk(table, sda, "sda2", 512, 1, NULL);
	add_disk(table, NULL, "sdb", 1000204886016ULL, 0, NULL);

	/* The default form draws the tree with box-drawing characters. */
	text = render(table);
	CHECK_STRING(text,
		     "NAME     SIZE RM\n"
		     "sda      1.5K  0\n"
		     "\xe2\x94\x9c\xe2\x94\x80sda1     1K  0\n"
		     "\xe2\x94\x94\xe2\x94\x80sda2   512B  1\n"
		     "sdb    931.5G  0\n");
	check_no_trailing_space(text);
	free(text);

	/* ASCII draws the same tree with ASCII characters. */
	set_format(table, LSTABLE_FORMAT_ALIGNED, LSTABLE_ASCII);
	text = render(table);
	CHECK_STRING(text,
		     "NAME     SIZE RM\n"
		     "sda      1.5K  0\n"
		     "|-sda1     1K  0\n"
		     "`-sda2   512B  1\n"
		     "sdb    931.5G  0\n");
	free(text);

	/* No headings leaves out the first line. */
	set_format(table, LSTABLE_FORMAT_ALIGNED, LSTABLE_ASCII | LSTABLE_NO_HEADINGS);
	text = render(table);
	CHECK_STRING(text,
		     "sda      1.5K  0\n"
		     "|-sda1     1K  0\n"
		     "`-sda2   512B  1\n"
		     "sdb    931.5G  0\n");
	free(text);

	/* Bytes shows the exact sizes, which widens the column. */
	set_format(table, LSTABLE_FORMAT_ALIGNED, LSTABLE_ASCII | LSTABLE_BYTES);
	text = render(table);
	CHECK_STRING(text,
		     "NAME            SIZE RM\n"
		     "sda             1536  0\n"
		     "|-sda1          1024  0\n"
		     "`-sda2           512  1\n"
		     "sdb    1000204886016  0\n");
	free(text);

	lstable_destroy(table);
}

/*
 * A tree three levels deep draws the lines of the ancestors that go on.
 */
static void
test_deep_tree(void)
{
	struct lstable *table;
	struct lstable_row *a;
	struct lstable_row *a1;
	char *text;

	/* Builds a with children a1 (which has a1x) and a2. */
	table = new_table();
	select_columns(table, "NAME");
	a = add_name(table, NULL, "a");
	a1 = add_name(table, a, "a1");
	add_name(table, a1, "a1x");
	add_name(table, a, "a2");

	/* a1x sits under a1, which has a later sibling a2. */
	text = render(table);
	CHECK_STRING(text,
		     "NAME\n"
		     "a\n"
		     "\xe2\x94\x9c\xe2\x94\x80" "a1\n"
		     "\xe2\x94\x82 \xe2\x94\x94\xe2\x94\x80" "a1x\n"
		     "\xe2\x94\x94\xe2\x94\x80" "a2\n");
	check_no_trailing_space(text);
	free(text);

	/* The same in ASCII. */
	set_format(table, LSTABLE_FORMAT_ALIGNED, LSTABLE_ASCII);
	text = render(table);
	CHECK_STRING(text,
		     "NAME\n"
		     "a\n"
		     "|-a1\n"
		     "| `-a1x\n"
		     "`-a2\n");
	free(text);

	lstable_destroy(table);
}

/*
 * Rows may be added under the last row or its ancestors only.
 */
static void
test_add_row_errors(void)
{
	struct lstable *table;
	struct lstable *other;
	struct lstable_row *a;
	struct lstable_row *a1;
	struct lstable_row *b;
	struct lstable_row *row;
	struct lstable_row *foreign;

	/* Builds a, a1 under a, and b. */
	table = new_table();
	a = add_name(table, NULL, "a");
	a1 = add_name(table, a, "a1");
	b = add_name(table, NULL, "b");

	/* a1 is no longer open for children: the last row is b. */
	errno = 0;
	row = lstable_add_row(table, a1);
	CHECK(row == NULL);
	CHECK_UNSIGNED(errno, EINVAL);

	/* Neither is a. */
	errno = 0;
	row = lstable_add_row(table, a);
	CHECK(row == NULL);
	CHECK_UNSIGNED(errno, EINVAL);

	/* A row of another table is no parent. */
	other = new_table();
	foreign = add_name(other, NULL, "x");
	errno = 0;
	row = lstable_add_row(table, foreign);
	CHECK(row == NULL);
	CHECK_UNSIGNED(errno, EINVAL);

	/* A missing table is refused. */
	errno = 0;
	row = lstable_add_row(NULL, NULL);
	CHECK(row == NULL);
	CHECK_UNSIGNED(errno, EINVAL);

	/* The last row itself is a good parent. */
	row = lstable_add_row(table, b);
	CHECK(row != NULL);

	lstable_destroy(other);
	lstable_destroy(table);
}

/*
 * The setters: errors, replacing a value, unset cells, and numbers.
 */
static void
test_setters(void)
{
	struct lstable *table;
	struct lstable_row *row;
	char *text;
	int error;

	table = new_table();
	row = add_name(table, NULL, "r");

	/* A column outside the array is refused by every setter. */
	error = lstable_set_text(row, 6, "x");
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_number(row, 6, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_signed(row, 6, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_bool(row, 6, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_size(row, 6, 1);
	CHECK_UNSIGNED(error, EINVAL);

	/* A missing row is refused by every setter. */
	error = lstable_set_text(NULL, 0, "x");
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_number(NULL, 0, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_signed(NULL, 0, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_bool(NULL, 0, 1);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_size(NULL, 0, 1);
	CHECK_UNSIGNED(error, EINVAL);

	/* A missing text is refused. */
	error = lstable_set_text(row, 0, NULL);
	CHECK_UNSIGNED(error, EINVAL);

	/* A cell set again shows the new value. */
	error = lstable_set_text(row, COLUMN_LABEL, "x");
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_text(row, COLUMN_LABEL, "yy");
	CHECK_UNSIGNED(error, 0);
	select_columns(table, "LABEL");
	set_format(table, LSTABLE_FORMAT_RAW, LSTABLE_NO_HEADINGS);
	text = render(table);
	CHECK_STRING(text, "yy\n");
	free(text);

	/* The numbers show in decimal, 0 and the largest included. */
	error = lstable_set_number(row, COLUMN_LABEL, 0);
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "0\n");
	free(text);
	error = lstable_set_signed(row, COLUMN_LABEL, -5);
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "-5\n");
	free(text);
	error = lstable_set_number(row, COLUMN_LABEL, UINT64_MAX);
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "18446744073709551615\n");
	free(text);
	error = lstable_set_signed(row, COLUMN_LABEL, INT64_MIN);
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text, "-9223372036854775808\n");
	free(text);
	lstable_destroy(table);

	/* An unset cell keeps its column's width but not the line's end. */
	table = new_table();
	select_columns(table, "NAME,SIZE,LABEL");
	add_name(table, NULL, "sdc");
	text = render(table);
	CHECK_STRING(text,
		     "NAME SIZE LABEL\n"
		     "sdc\n");
	free(text);
	lstable_destroy(table);
}

/*
 * The short form of a size, by hand-worked values and by range.
 */
static void
test_format_size(void)
{
	static const struct {
		uint64_t bytes;
		const char *expected;
	} cases[] = {
		{0, "0B"},
		{1, "1B"},
		{1023, "1023B"},
		{1024, "1K"},
		{1075, "1K"},
		{1076, "1.1K"},
		{1280, "1.3K"},
		{1536, "1.5K"},
		{1048575, "1M"},
		{1048576, "1M"},
		{1310720, "1.3M"},
		{1000204886016ULL, "931.5G"},
		{1152921504606846976ULL, "1E"},
		{18446744073709551615ULL, "16E"}
	};
	char text[LSTABLE_SIZE_TEXT_MAX];
	char small[4];
	uint64_t value;
	uint64_t state;
	uint64_t shift;
	size_t i;
	int error;
	int bad;

	/* Checks the values worked out by hand. */
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		error = lstable_format_size(cases[i].bytes, text, sizeof(text));
		CHECK_UNSIGNED(error, 0);
		CHECK_STRING(text, cases[i].expected);
	}

	/* A buffer of 4 holds 1536 as "1.5K" only with the NUL: it does not. */
	error = lstable_format_size(1536, small, sizeof(small));
	CHECK_UNSIGNED(error, ENOBUFS);
	CHECK_STRING(small, "");

	/* A buffer of 5 does. */
	error = lstable_format_size(1536, text, 5);
	CHECK_UNSIGNED(error, 0);
	CHECK_STRING(text, "1.5K");

	/* A missing buffer and a size of 0 are refused. */
	error = lstable_format_size(1, NULL, 5);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_format_size(1, text, 0);
	CHECK_UNSIGNED(error, EINVAL);

	/* Every value up to 2^20 fits in 8 bytes and succeeds. */
	bad = 0;
	for (value = 0; value <= ((uint64_t)1 << 20); value++) {
		error = lstable_format_size(value, text, 8);
		if (error != 0)
			bad++;
	}
	CHECK(bad == 0);

	/* A hundred thousand values of every magnitude do too. */
	state = 88172645463325252ULL;
	bad = 0;
	for (i = 0; i < 100000; i++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
		shift = state % 64;
		value = (state * 2862933555777941757ULL) >> shift;
		error = lstable_format_size(value, text, 8);
		if (error != 0)
			bad++;
	}
	CHECK(bad == 0);
}

/*
 * The RAW form escapes spaces, backslashes and control characters.
 */
static void
test_raw(void)
{
	struct lstable *table;
	struct lstable_row *row;
	struct lstable_row *sdc;
	char *text;
	int error;

	/* Builds sda with an awkward label, sdb, sdc and its child. */
	table = new_table();
	select_columns(table, "NAME,LABEL");
	set_format(table, LSTABLE_FORMAT_RAW, 0);
	row = add_name(table, NULL, "sda");
	error = lstable_set_text(row, COLUMN_LABEL, "my disk\\x\t");
	CHECK_UNSIGNED(error, 0);
	add_name(table, NULL, "sdb");
	sdc = add_name(table, NULL, "sdc");
	add_name(table, sdc, "sdc1");

	/* The tree does not show, and an unset cell is empty. */
	text = render(table);
	CHECK_STRING(text,
		     "NAME LABEL\n"
		     "sda my\\x20disk\\x5cx\\x09\n"
		     "sdb \n"
		     "sdc \n"
		     "sdc1 \n");
	free(text);

	/* No headings leaves out the first line. */
	set_format(table, LSTABLE_FORMAT_RAW, LSTABLE_NO_HEADINGS);
	text = render(table);
	CHECK_STRING(text,
		     "sda my\\x20disk\\x5cx\\x09\n"
		     "sdb \n"
		     "sdc \n"
		     "sdc1 \n");
	free(text);

	lstable_destroy(table);
}

/*
 * The PAIRS form makes shell-safe KEY="value" words.
 */
static void
test_pairs(void)
{
	struct lstable *table;
	struct lstable_row *row;
	char *text;
	int error;

	/* Builds one row with awkward characters and one with gaps. */
	table = new_table();
	select_columns(table, "NAME,MAJ:MIN,FSUSE%,LABEL");
	set_format(table, LSTABLE_FORMAT_PAIRS, 0);
	row = add_name(table, NULL, "sda");
	error = lstable_set_text(row, COLUMN_MAJMIN, "8:0");
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_text(row, COLUMN_FSUSE, "12%");
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_text(row, COLUMN_LABEL, "a\"b$c`");
	CHECK_UNSIGNED(error, 0);
	row = add_name(table, NULL, "sdb");
	error = lstable_set_text(row, COLUMN_MAJMIN, "8:16");
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_text(row, COLUMN_FSUSE, "0%");
	CHECK_UNSIGNED(error, 0);

	/* An unset cell is an empty value. */
	text = render(table);
	CHECK_STRING(text,
		     "NAME=\"sda\" MAJ_MIN=\"8:0\" FSUSE_=\"12%\" LABEL=\"a\\x22b\\x24c\\x60\"\n"
		     "NAME=\"sdb\" MAJ_MIN=\"8:16\" FSUSE_=\"0%\" LABEL=\"\"\n");
	free(text);

	/* There are no headings to leave out. */
	set_format(table, LSTABLE_FORMAT_PAIRS, LSTABLE_NO_HEADINGS);
	text = render(table);
	CHECK_STRING(text,
		     "NAME=\"sda\" MAJ_MIN=\"8:0\" FSUSE_=\"12%\" LABEL=\"a\\x22b\\x24c\\x60\"\n"
		     "NAME=\"sdb\" MAJ_MIN=\"8:16\" FSUSE_=\"0%\" LABEL=\"\"\n");
	free(text);

	lstable_destroy(table);
}

/*
 * The JSON form: layout, value kinds, escapes, and no nesting.
 */
static void
test_json(void)
{
	struct lstable *table;
	struct lstable_row *sda;
	struct lstable_row *row;
	char *text;
	int error;

	/* Builds sda with an unset label and sda1 with an awkward one. */
	table = new_table();
	select_columns(table, "NAME,SIZE,RM,LABEL");
	set_format(table, LSTABLE_FORMAT_JSON, 0);

	/* A table with no rows is an empty array. */
	text = render(table);
	CHECK_STRING(text, "{\n   \"blockdevices\": [\n   ]\n}\n");
	free(text);

	sda = NULL;
	add_disk(table, NULL, "sda", 1536, 0, &sda);
	row = NULL;
	add_disk(table, sda, "sda1", 1024, 0, &row);
	error = lstable_set_text(row, COLUMN_LABEL, "a\"b\\c\x01");
	CHECK_UNSIGNED(error, 0);

	/* The tree is flat, unset is null, and a size is a string. */
	text = render(table);
	CHECK_STRING(text,
		     "{\n"
		     "   \"blockdevices\": [\n"
		     "      {\"name\": \"sda\", \"size\": \"1.5K\", \"rm\": false, \"label\": null},\n"
		     "      {\"name\": \"sda1\", \"size\": \"1K\", \"rm\": false, \"label\": \"a\\\"b\\\\c\\u0001\"}\n"
		     "   ]\n"
		     "}\n");
	free(text);

	/* Bytes makes a size a number. */
	set_format(table, LSTABLE_FORMAT_JSON, LSTABLE_BYTES);
	text = render(table);
	CHECK_STRING(text,
		     "{\n"
		     "   \"blockdevices\": [\n"
		     "      {\"name\": \"sda\", \"size\": 1536, \"rm\": false, \"label\": null},\n"
		     "      {\"name\": \"sda1\", \"size\": 1024, \"rm\": false, \"label\": \"a\\\"b\\\\c\\u0001\"}\n"
		     "   ]\n"
		     "}\n");
	free(text);
	lstable_destroy(table);

	/* Numbers, truth values and the empty text each have their form. */
	table = new_table();
	select_columns(table, "NAME,MAJ:MIN,FSUSE%,RM,LABEL");
	set_format(table, LSTABLE_FORMAT_JSON, 0);
	row = add_name(table, NULL, "r1");
	error = lstable_set_number(row, COLUMN_MAJMIN, 8);
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_signed(row, COLUMN_FSUSE, -5);
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_bool(row, COLUMN_RM, 1);
	CHECK_UNSIGNED(error, 0);
	error = lstable_set_text(row, COLUMN_LABEL, "");
	CHECK_UNSIGNED(error, 0);
	text = render(table);
	CHECK_STRING(text,
		     "{\n"
		     "   \"blockdevices\": [\n"
		     "      {\"name\": \"r1\", \"maj:min\": 8, \"fsuse%\": -5, \"rm\": true, \"label\": \"\"}\n"
		     "   ]\n"
		     "}\n");
	free(text);
	lstable_destroy(table);
}

/*
 * Listing the columns pads names to the widest.
 */
static void
test_list_columns(void)
{
	struct lstable *table;
	char *buffer;
	size_t size;
	FILE *stream;
	int error;

	/* Prints the list into memory. */
	table = new_table();
	buffer = NULL;
	size = 0;
	stream = open_memstream(&buffer, &size);
	CHECK(stream != NULL);
	error = lstable_list_columns(table, stream);
	CHECK_UNSIGNED(error, 0);
	fclose(stream);

	/* The names are padded to MAJ:MIN, and two spaces follow. */
	CHECK_STRING(buffer,
		     "NAME     device name\n"
		     "SIZE     size\n"
		     "RM       removable\n"
		     "MAJ:MIN  number\n"
		     "FSUSE%   use\n"
		     "LABEL    label\n");
	free(buffer);

	/* A missing table or stream is refused. */
	error = lstable_list_columns(NULL, stdout);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_list_columns(table, NULL);
	CHECK_UNSIGNED(error, EINVAL);

	lstable_destroy(table);
}

/*
 * A stream that fails is reported, and missing arguments are refused.
 */
static void
test_output_errors(void)
{
	struct lstable *table;
	FILE *stream;
	int error;

	/* Printing to a full device reports EIO. */
	table = new_table();
	add_name(table, NULL, "sda");
	stream = fopen("/dev/full", "w");
	CHECK(stream != NULL);
	if (stream != NULL) {
		error = lstable_print(table, stream);
		CHECK_UNSIGNED(error, EIO);
		fclose(stream);
	}

	/* So does listing the columns. */
	stream = fopen("/dev/full", "w");
	CHECK(stream != NULL);
	if (stream != NULL) {
		error = lstable_list_columns(table, stream);
		CHECK_UNSIGNED(error, EIO);
		fclose(stream);
	}

	/* A missing table or stream is refused. */
	error = lstable_print(NULL, stdout);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_print(table, NULL);
	CHECK_UNSIGNED(error, EINVAL);

	/* A form or option that does not exist is refused. */
	error = lstable_set_format(table, 4, 0);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_format(table, LSTABLE_FORMAT_ALIGNED, 8);
	CHECK_UNSIGNED(error, EINVAL);
	error = lstable_set_format(NULL, LSTABLE_FORMAT_ALIGNED, 0);
	CHECK_UNSIGNED(error, EINVAL);

	lstable_destroy(table);
}

/*
 * The codeset test follows the locale.
 */
static void
test_locale(void)
{
	char *locale;

	/* The C locale is not UTF-8. */
	locale = setlocale(LC_ALL, "C");
	CHECK(locale != NULL);
	CHECK_UNSIGNED(lstable_utf8_locale(), 0);

	/* A UTF-8 locale is, when the host has one. */
	locale = setlocale(LC_ALL, "C.UTF-8");
	if (locale == NULL) {
		printf("skipped: no C.UTF-8 locale on this host\n");
	} else {
		CHECK_UNSIGNED(lstable_utf8_locale(), 1);
	}

	/* Puts the locale back. */
	setlocale(LC_ALL, "C");
}

/*
 * Runs every use case of the table.
 */
int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

	/* Runs the use cases in the order of their dependence. */
	test_create();
	test_default_choice();
	test_select();
	test_aligned_tree();
	test_deep_tree();
	test_add_row_errors();
	test_setters();
	test_format_size();
	test_raw();
	test_pairs();
	test_json();
	test_list_columns();
	test_output_errors();
	test_locale();

	/* Reports the result. */
	return check_finish("lstable");
}
