/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests fm_dir_refresh: a listing follows the files written after it was
 * read, keeps its order, and looks only at the items asked for.
 */

#include "files.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* How many checks failed. */
static int failures;

static void check(int holds, const char *what);
static void write_file(const char *path, const char *text);
static const struct fm_entry *entry_of(const struct fm_listing *listing, const char *name);

/* The trash is not listed here. */
int
fm_trash_list(
	char ***trashes,
	size_t *count)
{
	(void)trashes;
	(void)count;

	/* No trash. */
	return ENOENT;
}

/* Runs the checks in the folder named by the argument. */
int
main(
	int argc,
	char **argv)
{
	struct fm_listing listing;
	const struct fm_entry *entry;
	size_t changed;
	int error;

	/* The folder: two files, a link to one of them and a folder. */
	if (argc != 2 || chdir(argv[1]) != 0)
		return 2;
	write_file("a.txt", "one");
	write_file("b.txt", "two");
	(void)symlink("a.txt", "c.txt");
	(void)mkdir("d", 0755);

	/* Read, and nothing written since. */
	memset(&listing, 0, sizeof(listing));
	error = fm_dir_read(&listing, ".", 0);
	check(error == 0 && listing.count == 4U, "the folder is read");
	fm_dir_sort(&listing, FM_SORT_NAME, 0);
	changed = fm_dir_refresh(&listing, 0U, 128U);
	check(changed == 0U, "nothing written, nothing changed");

	/* A file that grew keeps its place and shows its new size. */
	write_file("b.txt", "two and more");
	changed = fm_dir_refresh(&listing, 0U, 128U);
	entry = entry_of(&listing, "b.txt");
	check(changed == 1U, "the written file is told");
	check(entry != NULL && entry->size == 12U, "its size is the new one");
	check(entry == &listing.entries[2], "it keeps its place");
	entry = entry_of(&listing, "c.txt");
	check(entry != NULL && entry->link != 0 && entry->size == 3U, "a link shows its file's size");

	/* A folder's items are counted again. */
	listing.entries[0].child_count = 0;
	sleep(1);
	write_file("d/x", "x");
	changed = fm_dir_refresh(&listing, 0U, 128U);
	check(changed == 1U && listing.entries[0].child_count == -1, "a folder is counted again");

	/* Only the items asked for are looked at, and one that went stays listed. */
	write_file("b.txt", "2");
	changed = fm_dir_refresh(&listing, 0U, 2U);
	check(changed == 0U, "an item past the count is not looked at");
	(void)unlink("a.txt");
	changed = fm_dir_refresh(&listing, 0U, 128U);
	entry = entry_of(&listing, "a.txt");
	check(changed == 1U && entry != NULL && entry->size == 3U, "a file that went keeps what it had");
	changed = fm_dir_refresh(&listing, 9U, 128U);
	check(changed == 0U, "past the end there is nothing");
	fm_dir_free(&listing);

	/* The outcome. */
	if (failures != 0) {
		printf("files-dir-refresh: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("files-dir-refresh: PASS\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	int holds,
	const char *what)
{
	/* One that holds says nothing. */
	if (holds)
		return;

	/* The check that failed. */
	printf("not so: %s\n", what);
	failures++;
}

/* Writes a file anew. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	/* The whole text. */
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Finds an item by its name; NULL when it is not listed. */
static const struct fm_entry *
entry_of(
	const struct fm_listing *listing,
	const char *name)
{
	size_t index;
	int same;

	/* Each item. */
	for (index = 0; index < listing->count; index++) {
		same = strcmp(listing->entries[index].name, name);
		if (same == 0)
			return &listing->entries[index];
	}

	/* Not listed. */
	return NULL;
}
