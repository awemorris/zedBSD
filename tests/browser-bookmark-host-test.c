/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's bookmarks (bookmark.c) and their file (bookmark-store.c):
 * reading and writing the form, adding, editing, moving and removing, what a
 * damaged or newer file gives, two processes changing the file at once, and a
 * write that fails or a process killed while writing.  The argument is an
 * empty folder the test works in.
 */

#include "shell/bookmark.h"
#include "shell/library-file.h"

#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The bookmarks each of the two writing processes adds. */
#define TEST_ADDS	200

/* The moment the bookmarks are added at. */
#define TEST_NOW	1767052800000LL

/* The number of failed checks, and the folder the test works in. */
static int failures;
static char root[512];

static void check(int ok, const char *what);
static void in_root(char *out, size_t size, const char *name);
static void write_raw(const char *folder, const char *name, const char *text);
static char *read_raw(const char *folder, const char *name, size_t *length);
static int raw_is(const char *folder, const char *name, const char *expected);
static void change_add(struct bookmark_change *change, uint32_t parent, uint32_t before, const char *url, const char *title);
static int add(struct bookmark_list *list, uint32_t parent, uint32_t before, const char *url, const char *title, uint32_t *id);
static int apply(struct bookmark_list *list, enum bookmark_change_kind kind, uint32_t id, uint32_t parent, uint32_t before);
static void names(const struct bookmark_list *list, uint32_t parent, char *out, size_t size);
static int ordered(const struct bookmark_list *list);
static void test_no_file(void);
static void test_add(void);
static void test_edit(void);
static void test_move(void);
static void test_remove(void);
static void test_gone(void);
static void test_most(void);
static void test_url(void);
static void test_round_trip(void);
static void test_damaged(void);
static void test_saved(void);
static void test_version(void);
static void test_writers(void);
static void test_bar(void);
static void test_all_or_none(void);
static void test_crash(void);
static void test_unreadable(void);
static void test_full_disk(void);

/* Records one check's outcome and says it. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* The path of a name within the test's folder. */
static void
in_root(
	char *out,
	size_t size,
	const char *name)
{
	int written;

	written = snprintf(out, size, "%s/%s", root, name);
	if (written < 0 || (size_t)written >= size)
		exit(1);
}

/* Writes a file of a folder, making the folder. */
static void
write_raw(
	const char *folder,
	const char *name,
	const char *text)
{
	char path[1024];
	FILE *file;

	(void)library_folder_make(folder);
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "wb");
	if (file == NULL)
		exit(1);
	(void)fputs(text, file);
	fclose(file);
}

/* Reads a whole file of a folder; NULL for none. */
static char *
read_raw(
	const char *folder,
	const char *name,
	size_t *length)
{
	char *data;
	int error;

	data = NULL;
	*length = 0U;
	error = library_file_read(folder, name, 1U << 24, &data, length);
	if (error != 0)
		return NULL;
	return data;
}

/* Tells whether a file of a folder holds exactly the expected text. */
static int
raw_is(
	const char *folder,
	const char *name,
	const char *expected)
{
	char *data;
	size_t length;
	int same;

	data = read_raw(folder, name, &length);
	same = 0;
	if (data != NULL && length == strlen(expected) && memcmp(data, expected, length) == 0)
		same = 1;
	free(data);
	return same;
}

/* Fills an addition. */
static void
change_add(
	struct bookmark_change *change,
	uint32_t parent,
	uint32_t before,
	const char *url,
	const char *title)
{
	memset(change, 0, sizeof(*change));
	change->kind = BOOKMARK_ADD;
	change->parent = parent;
	change->before = before;
	change->url = url;
	change->title = title;
	change->when_ms = TEST_NOW;
}

/* Adds to a list, and gives the id made. */
static int
add(
	struct bookmark_list *list,
	uint32_t parent,
	uint32_t before,
	const char *url,
	const char *title,
	uint32_t *id)
{
	struct bookmark_change change;
	int error;

	change_add(&change, parent, before, url, title);
	error = bookmark_apply(list, &change);
	if (error == 0 && id != NULL)
		*id = change.id;
	return error;
}

/* Makes a change that names an item. */
static int
apply(
	struct bookmark_list *list,
	enum bookmark_change_kind kind,
	uint32_t id,
	uint32_t parent,
	uint32_t before)
{
	struct bookmark_change change;

	memset(&change, 0, sizeof(change));
	change.kind = kind;
	change.id = id;
	change.parent = parent;
	change.before = before;
	return bookmark_apply(list, &change);
}

/* Writes the titles of one folder's items, in their order, with spaces between. */
static void
names(
	const struct bookmark_list *list,
	uint32_t parent,
	char *out,
	size_t size)
{
	size_t i;
	size_t used;
	int written;

	out[0] = '\0';
	used = 0U;
	for (i = 0U; i < list->count; i++) {
		if (list->items[i].parent != parent)
			continue;
		written = snprintf(out + used, size - used, "%s%s", used == 0U ? "" : " ", list->items[i].title);
		if (written < 0 || (size_t)written >= size - used)
			return;
		used += (size_t)written;
	}
}

/* Tells whether every folder comes before what is in it. */
static int
ordered(
	const struct bookmark_list *list)
{
	size_t i;
	size_t j;
	int found;

	for (i = 0U; i < list->count; i++) {
		if (list->items[i].parent == 0U)
			continue;
		found = 0;
		for (j = 0U; j < i; j++) {
			if (list->items[j].id == list->items[i].parent)
				found = 1;
		}
		if (!found)
			return 0;
	}
	return 1;
}

/* Case 1: no file. */
static void
test_no_file(void)
{
	struct bookmark_list list;
	char folder[640];
	int error;

	in_root(folder, sizeof(folder), "none");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 0U && list.bar == 0 && list.next_id == 1U && list.skipped == 0U, "1 no folder is an empty tree, bar off, next id 1");
	bookmark_release(&list);

	(void)library_folder_make(folder);
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 0U && list.next_id == 1U, "1 no file is an empty tree");
	bookmark_release(&list);
}

/* Case 2: adding. */
static void
test_add(void)
{
	struct bookmark_list list;
	char text[256];
	uint32_t folder;
	uint32_t first;
	uint32_t second;
	uint32_t inside;
	uint32_t third;
	int error;

	memset(&list, 0, sizeof(list));
	error = add(&list, 0U, 0U, "https://a.test/", "a", &first);
	check(error == 0 && first == 1U && list.last_folder == 0U, "2 the first gets id 1");
	error = add(&list, 0U, 0U, NULL, "work", &folder);
	error |= add(&list, 0U, 0U, "https://b.test/", "b", &second);
	check(error == 0 && folder == 2U && second == 3U, "2 a folder, then another page");
	names(&list, 0U, text, sizeof(text));
	check(strcmp(text, "a work b") == 0, "2 each goes last in its folder");
	error = add(&list, folder, 0U, "https://c.test/", "c", &inside);
	check(error == 0 && list.last_folder == folder, "2 the folder added to is kept");
	error = add(&list, 0U, second, "https://d.test/", "d", &third);
	names(&list, 0U, text, sizeof(text));
	check(error == 0 && strcmp(text, "a work d b") == 0 && list.last_folder == 0U, "2 before names the place");
	check(ordered(&list), "2 a folder stays before what is in it");
	check(add(&list, folder, second, "https://e.test/", "e", NULL) == ENOENT, "2 a place in another folder is not there");
	check(add(&list, first, 0U, "https://e.test/", "e", NULL) == EINVAL, "2 a page holds nothing");
	check(bookmark_of_url(&list, "https://c.test/") == bookmark_find(&list, inside), "2 found by URL");
	check(bookmark_of_url(&list, "https://z.test/") == NULL && bookmark_find(&list, 0U) == NULL, "2 no URL and no root");
	bookmark_release(&list);
}

/* Case 3: editing. */
static void
test_edit(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	uint32_t page;
	uint32_t folder;
	int error;

	memset(&list, 0, sizeof(list));
	(void)add(&list, 0U, 0U, "https://a.test/", "a", &page);
	(void)add(&list, 0U, 0U, NULL, "work", &folder);

	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_EDIT;
	change.id = page;
	change.title = "Cats\tand\nDogs";
	error = bookmark_apply(&list, &change);
	check(error == 0 && strcmp(bookmark_find(&list, page)->title, "Cats and Dogs") == 0, "3 a new title, cleaned");
	check(strcmp(bookmark_find(&list, page)->url, "https://a.test/") == 0, "3 no URL keeps the URL");
	change.url = "https://other.test/";
	error = bookmark_apply(&list, &change);
	check(error == 0 && strcmp(bookmark_find(&list, page)->url, "https://other.test/") == 0, "3 a new URL");
	change.id = folder;
	error = bookmark_apply(&list, &change);
	check(error == EINVAL && strcmp(bookmark_find(&list, folder)->title, "work") == 0, "3 a folder has no URL");
	change.url = NULL;
	error = bookmark_apply(&list, &change);
	check(error == 0 && strcmp(bookmark_find(&list, folder)->title, "Cats and Dogs") == 0, "3 a folder is renamed");
	bookmark_release(&list);
}

/* Case 4: moving. */
static void
test_move(void)
{
	struct bookmark_list list;
	char text[256];
	uint32_t a;
	uint32_t f;
	uint32_t g;
	uint32_t b;
	uint32_t inside;
	int error;

	memset(&list, 0, sizeof(list));
	(void)add(&list, 0U, 0U, "https://a.test/", "a", &a);
	(void)add(&list, 0U, 0U, NULL, "f", &f);
	(void)add(&list, f, 0U, "https://x.test/", "x", &inside);
	(void)add(&list, f, 0U, NULL, "g", &g);
	(void)add(&list, 0U, 0U, "https://b.test/", "b", &b);

	check(apply(&list, BOOKMARK_MOVE, f, f, 0U) == EINVAL, "4 a folder cannot go into itself");
	check(apply(&list, BOOKMARK_MOVE, f, g, 0U) == EINVAL, "4 nor into what is in it");
	error = apply(&list, BOOKMARK_MOVE, a, f, 0U);
	names(&list, f, text, sizeof(text));
	check(error == 0 && strcmp(text, "x g a") == 0 && ordered(&list), "4 a page moves into a folder, last");
	error = apply(&list, BOOKMARK_MOVE, a, f, inside);
	names(&list, f, text, sizeof(text));
	check(error == 0 && strcmp(text, "a x g") == 0, "4 before names the place");
	error = apply(&list, BOOKMARK_MOVE, a, f, a);
	names(&list, f, text, sizeof(text));
	check(error == 0 && strcmp(text, "a x g") == 0, "4 before itself changes nothing");
	check(apply(&list, BOOKMARK_MOVE, a, 0U, inside) == ENOENT, "4 a place that is not in the folder is not there");
	error = apply(&list, BOOKMARK_MOVE, f, 0U, 0U);
	names(&list, 0U, text, sizeof(text));
	check(error == 0 && strcmp(text, "b f") == 0 && ordered(&list), "4 a folder moves with what is in it");
	error = apply(&list, BOOKMARK_MOVE, g, 0U, b);
	names(&list, 0U, text, sizeof(text));
	check(error == 0 && strcmp(text, "g b f") == 0 && ordered(&list), "4 a folder comes out of a folder to a place");

	/* A folder moved below a later folder has its contents come after. */
	(void)add(&list, g, 0U, "https://y.test/", "y", NULL);
	error = apply(&list, BOOKMARK_MOVE, g, f, 0U);
	names(&list, g, text, sizeof(text));
	check(error == 0 && strcmp(text, "y") == 0 && ordered(&list), "4 folders stay before what is in them after a move");
	bookmark_release(&list);
}

/* Case 5: removing. */
static void
test_remove(void)
{
	struct bookmark_list list;
	char text[256];
	uint32_t a;
	uint32_t f;
	uint32_t g;
	uint32_t b;
	int error;

	memset(&list, 0, sizeof(list));
	(void)add(&list, 0U, 0U, "https://a.test/", "a", &a);
	(void)add(&list, 0U, 0U, NULL, "f", &f);
	(void)add(&list, f, 0U, NULL, "g", &g);
	(void)add(&list, g, 0U, "https://x.test/", "x", NULL);
	(void)add(&list, f, 0U, "https://y.test/", "y", NULL);
	(void)add(&list, 0U, 0U, "https://b.test/", "b", &b);
	list.last_folder = g;
	error = apply(&list, BOOKMARK_REMOVE, f, 0U, 0U);
	names(&list, 0U, text, sizeof(text));
	check(error == 0 && list.count == 2U && strcmp(text, "a b") == 0, "5 a folder goes with all that is in it");
	check(list.last_folder == 0U, "5 the folder added to gives way to the root");
	error = apply(&list, BOOKMARK_REMOVE, a, 0U, 0U);
	check(error == 0 && list.count == 1U, "5 a page goes");
	bookmark_release(&list);
}

/* Case 6: an id that is not there. */
static void
test_gone(void)
{
	struct bookmark_list list;
	struct bookmark_change change;

	memset(&list, 0, sizeof(list));
	(void)add(&list, 0U, 0U, "https://a.test/", "a", NULL);
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_EDIT;
	change.id = 99U;
	change.title = "n";
	check(bookmark_apply(&list, &change) == ENOENT, "6 editing what is not there");
	check(apply(&list, BOOKMARK_MOVE, 99U, 0U, 0U) == ENOENT, "6 moving what is not there");
	check(apply(&list, BOOKMARK_REMOVE, 99U, 0U, 0U) == ENOENT, "6 removing what is not there");
	check(apply(&list, BOOKMARK_MOVE, 1U, 99U, 0U) == ENOENT, "6 moving into what is not there");
	check(add(&list, 99U, 0U, "https://b.test/", "b", NULL) == ENOENT, "6 adding into what is not there");
	check(list.count == 1U, "6 the tree is unchanged");
	bookmark_release(&list);
}

/* Case 7: the most and the deepest. */
static void
test_most(void)
{
	struct bookmark_list list;
	uint32_t folder;
	uint32_t id;
	uint32_t previous;
	uint32_t top;
	size_t i;
	int error;

	/* Thirty-two deep fits, one deeper does not. */
	memset(&list, 0, sizeof(list));
	previous = 0U;
	error = 0;
	top = 0U;
	for (i = 0U; i < BOOKMARK_DEEPEST && error == 0; i++) {
		error = add(&list, previous, 0U, NULL, "d", &folder);
		previous = folder;
		if (i == 0U)
			top = folder;
	}
	check(error == 0, "7 32 folders deep");
	check(add(&list, previous, 0U, "https://a.test/", "a", NULL) == ENOSPC, "7 a 33rd level is refused");
	(void)add(&list, 0U, 0U, NULL, "wide", &folder);
	check(apply(&list, BOOKMARK_MOVE, top, folder, 0U) == ENOSPC, "7 a move that would be too deep is refused");
	bookmark_release(&list);

	/* Twenty thousand fit, one more does not. */
	memset(&list, 0, sizeof(list));
	error = 0;
	for (i = 0U; i < BOOKMARK_MOST && error == 0; i++)
		error = add(&list, 0U, 0U, "https://a.test/", "a", &id);
	check(error == 0 && list.count == BOOKMARK_MOST, "7 20000 bookmarks");
	check(add(&list, 0U, 0U, "https://a.test/", "a", NULL) == ENOSPC, "7 the 20001st is refused");
	bookmark_release(&list);
}

/* Case 8: the URL. */
static void
test_url(void)
{
	struct bookmark_list list;
	char *url;
	size_t i;

	memset(&list, 0, sizeof(list));
	url = malloc(8193U + 1U);
	if (url == NULL)
		exit(1);
	for (i = 0U; i < 8192U; i++)
		url[i] = 'a';
	url[8192] = '\0';
	check(add(&list, 0U, 0U, url, "a", NULL) == EINVAL, "8 a URL over 8191 bytes");
	url[8191] = '\0';
	check(add(&list, 0U, 0U, url, "a", NULL) == 0, "8 a URL of 8191 bytes");
	free(url);
	check(add(&list, 0U, 0U, "", "a", NULL) == EINVAL, "8 an empty URL");
	check(add(&list, 0U, 0U, "https://a.test/\n", "a", NULL) == EINVAL, "8 a control byte");
	check(add(&list, 0U, 0U, "javascript:alert(\"a b\")", "a", NULL) == 0 &&
	    add(&list, 0U, 0U, "about:blank", "a", NULL) == 0, "8 any scheme");
	check(list.count == 3U, "8 the refused ones are not added");
	bookmark_release(&list);
}

/* The form: what is written is read, and written the same again. */
static void
test_round_trip(void)
{
	struct bookmark_list list;
	struct bookmark_list again;
	uint32_t folder;
	uint32_t a;
	char *text;
	char *second;
	size_t length;
	size_t second_length;
	int error;

	memset(&list, 0, sizeof(list));
	(void)add(&list, 0U, 0U, NULL, "Work", &folder);
	(void)add(&list, folder, 0U, "https://example.org/?a=1&b=2", "Cats", NULL);
	(void)add(&list, 0U, 0U, "https://site.test/x", "", &a);
	list.bar = 1;
	list.generation = 7U;
	error = bookmark_text(&list, &text, &length);
	check(error == 0 && strncmp(text, "keiland-bookmarks 1 7 1 0 4\n", 28U) == 0, "the header");
	check(strstr(text, "F\t1\t0\t1767052800000\tWork\n") != NULL, "a folder's line");
	check(strstr(text, "B\t2\t1\t1767052800000\thttps://example.org/?a=1&b=2\tCats\n") != NULL, "a page's line");
	check(strstr(text, "B\t3\t0\t1767052800000\thttps://site.test/x\t\n") != NULL, "a page with no title");

	memset(&again, 0, sizeof(again));
	error = bookmark_parse(&again, text, length);
	check(error == 0 && again.skipped == 0U && again.count == 3U && again.bar == 1 && again.generation == 7U && again.next_id == 4U && again.last_folder == 0U, "read back");
	error = bookmark_text(&again, &second, &second_length);
	check(error == 0 && second_length == length && memcmp(second, text, length) == 0, "written the same again");
	free(second);
	free(text);
	bookmark_release(&again);
	bookmark_release(&list);
}

/* Case 9: a file that is damaged. */
static void
test_damaged(void)
{
	static const char file[] =
	    "keiland-bookmarks 1 2 0 0 10\n"
	    "F\t1\t0\t5\tWork\n"
	    "B\t2\t1\t5\thttps://a.test/\ta\n"
	    "B\t3\t9\t5\thttps://no-parent.test/\tno parent\n"
	    "B\t2\t0\t5\thttps://twice.test/\tsame id\n"
	    "F\t4\t5\t5\tcycle one\n"
	    "F\t5\t4\t5\tcycle two\n"
	    "B\t6\t2\t5\thttps://in-a-page.test/\tin a page\n"
	    "X\t7\t0\t5\tunknown kind\n"
	    "B\t8\t0\t5\thttps://b.test/\tb\n"
	    "B\t0\t0\t5\thttps://zero.test/\tid zero\n"
	    "B\t9\t0\tx\thttps://bad.test/\tbad time\n"
	    "B\t11\t0\t5\t\tempty URL\n"
	    "B\t12\t0\t5\thttps://cut.test/\tcut";
	struct bookmark_list list;
	char text[256];
	int error;

	memset(&list, 0, sizeof(list));
	error = bookmark_parse(&list, file, sizeof(file) - 1U);
	check(error == 0 && list.count == 3U, "9 only the good lines are read");
	names(&list, 0U, text, sizeof(text));
	check(strcmp(text, "Work b") == 0, "9 the good ones keep their places");
	check(list.skipped == 10U, "9 the others are counted");
	check(list.next_id == 10U, "9 the next id is the header's");
	bookmark_release(&list);

	/* A header alone cut off, and a file that is none. */
	memset(&list, 0, sizeof(list));
	error = bookmark_parse(&list, "keiland-bookmarks 1 2 0 0 10", 28U);
	check(error == 0 && list.skipped != 0U && list.count == 0U, "9 a header cut off counts as damaged");
	bookmark_release(&list);
	memset(&list, 0, sizeof(list));
	error = bookmark_parse(&list, "something else\n", 15U);
	check(error == 0 && list.skipped != 0U && list.count == 0U, "9 a file that is not ours counts as damaged");
	bookmark_release(&list);
	memset(&list, 0, sizeof(list));
	error = bookmark_parse(&list, "", 0U);
	check(error == 0 && list.skipped == 0U && list.next_id == 1U, "9 an empty file is an empty tree");
	bookmark_release(&list);
}

/* Case 10: the old file is kept aside before a damaged one is written over. */
static void
test_saved(void)
{
	static const char damaged[] =
	    "keiland-bookmarks 1 2 0 0 10\n"
	    "B\t1\t0\t5\thttps://a.test/\ta\n"
	    "not a line\n";
	struct bookmark_list list;
	struct bookmark_change change;
	char folder[640];
	char path[700];
	size_t length;
	char *data;
	struct stat information;
	int error;
	int status;

	in_root(folder, sizeof(folder), "saved");
	write_raw(folder, "bookmarks", damaged);

	/* Reading alone changes nothing. */
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 1U && list.skipped == 1U, "10 a damaged file is read");
	bookmark_release(&list);
	check(raw_is(folder, "bookmarks", damaged), "10 reading leaves it");
	snprintf(path, sizeof(path), "%s/bookmarks.saved", folder);
	status = stat(path, &information);
	check(status != 0, "10 reading saves nothing");

	/* A change saves the old bytes first. */
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error == 0 && list.count == 2U && list.skipped == 0U, "10 changed");
	bookmark_release(&list);
	check(raw_is(folder, "bookmarks.saved", damaged), "10 the old bytes are in bookmarks.saved");
	data = read_raw(folder, "bookmarks", &length);
	check(data != NULL && strstr(data, "not a line") == NULL && strstr(data, "https://b.test/") != NULL, "10 the new file holds the good lines and the new one");
	free(data);

	/* A file that cannot be saved aside is not written over. */
	in_root(folder, sizeof(folder), "saved-fails");
	write_raw(folder, "bookmarks", damaged);
	snprintf(path, sizeof(path), "%s/bookmarks.saved", folder);
	if (mkdir(path, 0700) != 0)
		exit(1);
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error != 0 && list.count == 0U, "10 with no place to save, the change fails");
	check(raw_is(folder, "bookmarks", damaged), "10 and the file is left as it was");
}

/* Case 11: another version. */
static void
test_version(void)
{
	static const char newer[] = "keiland-bookmarks 2 2 0 0 10\nZ\tnew form\n";
	struct bookmark_list list;
	struct bookmark_change change;
	char folder[640];
	int error;

	in_root(folder, sizeof(folder), "version");
	write_raw(folder, "bookmarks", newer);
	error = bookmark_store_load(folder, &list);
	check(error == ENOTSUP && list.count == 0U, "11 a newer version is not read");
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error == ENOTSUP && list.count == 0U, "11 nor changed");
	check(raw_is(folder, "bookmarks", newer), "11 the file is as it was");
}

/* Case 12: two processes adding at once. */
static void
test_writers(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	char folder[640];
	char url[64];
	pid_t children[2];
	int status;
	int error;
	int process;
	int i;
	size_t a;
	size_t b;
	int unique;

	in_root(folder, sizeof(folder), "writers");
	for (process = 0; process < 2; process++) {
		fflush(stdout);
		children[process] = fork();
		if (children[process] < 0)
			exit(1);
		if (children[process] != 0)
			continue;
		for (i = 0; i < TEST_ADDS; i++) {
			snprintf(url, sizeof(url), "https://p%d.test/%d", process, i);
			change_add(&change, 0U, 0U, url, "n");
			/* A writer that never gets the lock between the other's writes asks again. */
			do {
				error = bookmark_store_change(folder, &change, 1U, &list);
			} while (error == EBUSY);
			if (error != 0)
				_exit(1);
			bookmark_release(&list);
		}
		_exit(0);
	}
	for (process = 0; process < 2; process++) {
		(void)waitpid(children[process], &status, 0);
		check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "12 a writer ends well");
	}
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 2U * TEST_ADDS, "12 all 400 are there");
	unique = 1;
	for (a = 0U; a < list.count; a++) {
		for (b = a + 1U; b < list.count; b++) {
			if (list.items[a].id == list.items[b].id)
				unique = 0;
		}
	}
	check(unique, "12 no id twice");
	check(list.generation == 2U * TEST_ADDS, "12 each write is a generation");
	bookmark_release(&list);
}

/* Case 13: the bar's mark. */
static void
test_bar(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	char folder[640];
	int error;

	in_root(folder, sizeof(folder), "bar");
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_BAR;
	change.bar = 1;
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error == 0 && list.bar == 1, "13 the bar is set");
	bookmark_release(&list);
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.bar == 1, "13 and kept");
	bookmark_release(&list);
	change.bar = 0;
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error == 0 && list.bar == 0, "13 and cleared");
	bookmark_release(&list);
	change.bar = 2;
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error == EINVAL, "13 only 0 or 1");
}

/* Several changes are all made or none; a write that fails keeps the old file. */
static void
test_all_or_none(void)
{
	struct bookmark_list list;
	struct bookmark_change changes[2];
	char folder[640];
	char path[700];
	char *before;
	size_t length;
	int error;

	in_root(folder, sizeof(folder), "all");
	change_add(&changes[0], 0U, 0U, "https://a.test/", "a");
	error = bookmark_store_change(folder, changes, 1U, &list);
	check(error == 0, "a first bookmark");
	bookmark_release(&list);
	before = read_raw(folder, "bookmarks", &length);

	change_add(&changes[0], 0U, 0U, "https://b.test/", "b");
	change_add(&changes[1], 99U, 0U, "https://c.test/", "c");
	error = bookmark_store_change(folder, changes, 2U, &list);
	check(error == ENOENT && list.count == 0U, "a change that fails");
	check(before != NULL && raw_is(folder, "bookmarks", before), "leaves the file as it was");

	/* A new file that cannot be written leaves the old one whole. */
	snprintf(path, sizeof(path), "%s/bookmarks.new", folder);
	if (mkdir(path, 0700) != 0)
		exit(1);
	change_add(&changes[0], 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, changes, 1U, &list);
	check(error != 0, "a write that cannot be made fails");
	check(before != NULL && raw_is(folder, "bookmarks", before), "and the old file is whole");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 1U && list.skipped == 0U, "which still reads");
	bookmark_release(&list);
	free(before);
}

/* A process killed while it writes leaves a whole file, old or new. */
static void
test_crash(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	struct timespec pause;
	char folder[640];
	char url[64];
	pid_t child;
	int status;
	int error;
	int round;
	int i;
	int whole;
	size_t last;

	in_root(folder, sizeof(folder), "crash");

	/* What a process left behind half written is not read. */
	change_add(&change, 0U, 0U, "https://first.test/", "first");
	error = bookmark_store_change(folder, &change, 1U, &list);
	bookmark_release(&list);
	write_raw(folder, "bookmarks.new", "keiland-bookmarks 1 9 0 0 9\nB\t1\t0\t5\thttps://half");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 1U && list.skipped == 0U, "a half written new file is not read");
	bookmark_release(&list);

	whole = 1;
	last = 1U;
	for (round = 0; round < 20; round++) {
		fflush(stdout);
		child = fork();
		if (child < 0)
			exit(1);
		if (child == 0) {
			for (i = 0; i < 1000; i++) {
				snprintf(url, sizeof(url), "https://r%d.test/%d", round, i);
				change_add(&change, 0U, 0U, url, "a title that takes some room");
				if (bookmark_store_change(folder, &change, 1U, &list) != 0)
					_exit(1);
				bookmark_release(&list);
			}
			_exit(0);
		}
		pause.tv_sec = 0;
		pause.tv_nsec = 1000000L + (long)round * 700000L;
		nanosleep(&pause, NULL);
		(void)kill(child, SIGKILL);
		(void)waitpid(child, &status, 0);
		error = bookmark_store_load(folder, &list);
		if (error != 0 || list.skipped != 0U || list.count < last)
			whole = 0;
		last = list.count;
		bookmark_release(&list);
	}
	check(whole, "after each kill the file is whole and nothing is lost");
}

/* A file that is there but cannot be read is not written over, and no change gives an empty list in its place. */
static void
test_unreadable(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	char folder[640];
	char path[700];
	char inside[720];
	struct stat information;
	uid_t user;
	int error;
	int status;
	FILE *file;

	/* A folder where the file should be fails at the read, as a broken disk would. */
	in_root(folder, sizeof(folder), "unreadable");
	(void)library_folder_make(folder);
	snprintf(path, sizeof(path), "%s/bookmarks", folder);
	if (mkdir(path, 0700) != 0)
		exit(1);
	snprintf(inside, sizeof(inside), "%s/kept", path);
	file = fopen(inside, "wb");
	if (file == NULL)
		exit(1);
	fclose(file);
	error = bookmark_store_load(folder, &list);
	check(error != 0 && list.count == 0U, "14 a file that cannot be read is an error, not an empty tree");
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error != 0 && list.count == 0U, "14 nothing is added");
	change.kind = BOOKMARK_REMOVE;
	change.id = 1U;
	error = bookmark_store_change(folder, &change, 1U, &list);
	check(error != 0 && list.count == 0U, "14 nothing is removed");
	status = stat(inside, &information);
	check(status == 0 && S_ISREG(information.st_mode), "14 what was there stays");

	/* A file without the right to read it, which the super user has anyway. */
	in_root(folder, sizeof(folder), "forbidden");
	write_raw(folder, "bookmarks", "keiland-bookmarks 1 1 0 0 2\nB\t1\t0\t5\thttps://a.test/\ta\n");
	snprintf(path, sizeof(path), "%s/bookmarks", folder);
	if (chmod(path, 0) != 0)
		exit(1);
	user = geteuid();
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	if (user != 0)
		check(error == EACCES && list.count == 0U, "14 a file not to be read is not changed");
	bookmark_release(&list);
	if (chmod(path, 0600) != 0)
		exit(1);
	if (user != 0)
		check(raw_is(folder, "bookmarks", "keiland-bookmarks 1 1 0 0 2\nB\t1\t0\t5\thttps://a.test/\ta\n"), "14 and is as it was");

	/* A file too large to read is left alone. */
	in_root(folder, sizeof(folder), "large");
	write_raw(folder, "bookmarks", "keiland-bookmarks 1 1 0 0 2\n");
	snprintf(path, sizeof(path), "%s/bookmarks", folder);
	if (truncate(path, (off_t)257 * 1024 * 1024) != 0)
		exit(1);
	change_add(&change, 0U, 0U, "https://b.test/", "b");
	error = bookmark_store_change(folder, &change, 1U, &list);
	status = stat(path, &information);
	check(error == EFBIG && list.count == 0U && status == 0 && information.st_size == (off_t)257 * 1024 * 1024, "14 a file too large is not written over");
}

/* A write cut short, as on a full disk, leaves the old file whole. */
static void
test_full_disk(void)
{
	struct bookmark_list list;
	struct bookmark_change change;
	struct rlimit limit;
	char folder[640];
	char url[64];
	char *before;
	size_t length;
	pid_t child;
	int status;
	int error;
	int i;

	/* Some bookmarks to lose. */
	in_root(folder, sizeof(folder), "full");
	for (i = 0; i < 20; i++) {
		snprintf(url, sizeof(url), "https://full.test/%d", i);
		change_add(&change, 0U, 0U, url, "n");
		if (bookmark_store_change(folder, &change, 1U, &list) != 0)
			exit(1);
		bookmark_release(&list);
	}
	before = read_raw(folder, "bookmarks", &length);

	/* In a process that cannot write a file as long as the new one. */
	fflush(stdout);
	child = fork();
	if (child < 0)
		exit(1);
	if (child == 0) {
		(void)signal(SIGXFSZ, SIG_IGN);
		limit.rlim_cur = (rlim_t)(length / 2U);
		limit.rlim_max = (rlim_t)(length / 2U);
		if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
			_exit(2);
		change_add(&change, 0U, 0U, "https://more.test/", "more");
		error = bookmark_store_change(folder, &change, 1U, &list);
		if (error != EFBIG || list.count != 0U)
			_exit(1);
		_exit(0);
	}
	(void)waitpid(child, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "15 a write cut short fails");
	check(before != NULL && raw_is(folder, "bookmarks", before), "15 and the old file is whole");
	free(before);
}

/* Runs the tests in an empty folder given. */
int
main(
	int argc,
	char **argv)
{
	int written;

	if (argc != 2) {
		printf("usage: %s folder\n", argv[0]);
		return 2;
	}
	written = snprintf(root, sizeof(root), "%s", argv[1]);
	if (written < 0 || (size_t)written >= sizeof(root))
		return 2;

	test_no_file();
	test_add();
	test_edit();
	test_move();
	test_remove();
	test_gone();
	test_most();
	test_url();
	test_round_trip();
	test_damaged();
	test_saved();
	test_version();
	test_writers();
	test_bar();
	test_all_or_none();
	test_crash();
	test_unreadable();
	test_full_disk();

	if (failures != 0) {
		printf("browser-bookmark-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-bookmark-host-test: PASS\n");
	return 0;
}
