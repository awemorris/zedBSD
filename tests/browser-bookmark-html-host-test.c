/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HTML file of bookmarks (bookmark-html.c): reading files shaped as
 * Chrome, Firefox and Safari write them, damaged and large files, writing and
 * reading back, and putting a reading into the file of bookmarks all at once.
 * The argument is an empty folder the test works in.  Every file is also read
 * cut short at every length, so that the sanitizer sees a read past its end.
 */

#include "shell/bookmark.h"

#include <sys/stat.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The moment of the reading. */
#define TEST_NOW	1767052800000LL

/* The room of a tree written as words. */
#define TEST_TREE	32768

/* The nesting of the file with folders too deep. */
#define TEST_DEEP	40

/* The number of failed checks, and the folder the test works in. */
static int failures;
static char root[512];

/* A file shaped as Chrome writes it. */
static const char chrome[] =
    "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
    "<!-- This is an automatically generated file.\n"
    "     <DT><A HREF=\"https://comment.example/\">no</A> -->\n"
    "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
    "<TITLE>Bookmarks</TITLE>\n"
    "<H1>Bookmarks</H1>\n"
    "<DL><p>\n"
    "    <DT><H3 ADD_DATE=\"1700000001\" LAST_MODIFIED=\"1700000002\" PERSONAL_TOOLBAR_FOLDER=\"true\">Bookmarks bar</H3>\n"
    "    <DL><p>\n"
    "        <DT><A HREF=\"https://one.example/\" ADD_DATE=\"1700000003\" ICON=\"data:image/png;base64,iVBORw0KGgo<A HREF=x>\">One</A>\n"
    "        <DT><H3 ADD_DATE=\"1700000004\">Inner</H3>\n"
    "        <DL><p>\n"
    "            <DT><A HREF=\"https://two.example/?a=1&amp;b=%20\" ADD_DATE=\"1700000005\">Two &lt;2&gt; &quot;q&quot; &#39; &#65; &#x263a; &nbsp; &#0; &</A>\n"
    "        </DL><p>\n"
    "    </DL><p>\n"
    "    <DT><A HREF=\"https://three.example/\" ADD_DATE=\"1700000006\">Three</A>\n"
    "</DL><p>\n";

/* What the Chrome file gives. */
static const char chrome_tree[] =
    "In{Bookmarks bar{One<https://one.example/> Inner{Two <2> \"q\" ' A \xe2\x98\xba &nbsp; &#0; &<https://two.example/?a=1&b=%20>}} "
    "Three<https://three.example/>}";

/* A file shaped as Firefox writes it, with the forms of attributes and tags there may be. */
static const char firefox[] =
    "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
    "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
    "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'self'\">\n"
    "<TITLE>Bookmarks</TITLE>\n"
    "<H1>Bookmarks Menu</H1>\n"
    "\n"
    "<DL><p>\n"
    "    <DT><A HREF='https://user:secret@one.example/x' ADD_DATE='1700000011' LAST_MODIFIED='1700000012'>One &amp; <b>bold</b></A>\n"
    "    <DD>A description of one.\n"
    "    <HR>\n"
    "    <dt><h3 add_date=\"1700000013\">Toolbar</h3>\n"
    "    <DD>Add bookmarks to this folder to see them on the toolbar\n"
    "    <dl><p>\n"
    "        <dt><a href=https://two.example/y add_date=1700000014>Two</a>\n"
    "        <DT><A HREF=\"place:sort=8&maxResults=10\">Most Visited</A>\n"
    "        <DT><A HREF=\"javascript:alert(1)\">Script</A>\n"
    "        <DT><A HREF=\"  https://spaced.example/  \">Spaced</A>\n"
    "        <DT><A NAME=\"nothing\">No address</A>\n"
    "    </dl><p>\n"
    "</DL>\n";

/* What the Firefox file gives. */
static const char firefox_tree[] =
    "In{One & bold<https://one.example/x> Toolbar{Two<https://two.example/y> Spaced<https://spaced.example/>}}";

/* A file shaped as Safari writes it, with white space before its first line. */
static const char safari[] =
    "  \n\t<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
    "<HTML>\n"
    "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
    "<Title>Bookmarks</Title>\n"
    "<H1>Bookmarks</H1>\n"
    "<DL>\n"
    "\t<DT><H3 FOLDED>Favorites</H3>\n"
    "\t<DL><p>\n"
    "\t\t<DT><A HREF=\"https://none.example/\">None</A>\n"
    "\t\t<DT><A HREF=\"https://zero.example/\" ADD_DATE=\"0\">Zero</A>\n"
    "\t\t<DT><A HREF=\"https://large.example/\" ADD_DATE=\"99999999999999999999999\">Large</A>\n"
    "\t\t<DT><A HREF=\"https://micro.example/\" ADD_DATE=\"1700000000000000\">Micro</A>\n"
    "\t\t<DT><A HREF=\"https://words.example/\" ADD_DATE=\"yesterday\">Words</A>\n"
    "\t\t<DT><A HREF=\"https://good.example/\" ADD_DATE=\"1700000020\">Good</A>\n"
    "\t</DL><p>\n"
    "\t<DT><H3>Empty</H3>\n"
    "\t<DT><A HREF=\"https://after.example/\">After</A>\n"
    "</DL>\n"
    "</HTML>\n";

/* What the Safari file gives. */
static const char safari_tree[] =
    "In{Favorites{None<https://none.example/> Zero<https://zero.example/> Large<https://large.example/> "
    "Micro<https://micro.example/> Words<https://words.example/> Good<https://good.example/>} Empty{} After<https://after.example/>}";

/* A file with no end of its folders, and then one with ends too many. */
static const char unclosed[] =
    "<DL><p><DT><H3>a</H3><DL><p><DT><H3>b</H3><DL><p><DT><A HREF=\"https://x.example/\">x";
static const char extra[] =
    "</DL></DL><DL><p><DT><H3>a</H3><DL></DL></DL></DL></DL><DT><A HREF=\"https://y.example/\">y</A>"
    "<DL><DT><A HREF=\"https://z.example/\">z</A></DL>";

/* A quoted value with no end, and tags with none. */
static const char unquoted[] =
    "<DL><DT><A HREF=\"https://w.example/\">w</A><DT><A HREF=\"https://cut.example/>cut</A></DL>";

static void check(int ok, const char *what);
static void words_of(const struct bookmark_list *list, uint32_t parent, char *out, size_t size);
static void words_add(char *out, size_t size, const char *word);
static int import(const char *folder, const char *data, size_t length, const char *name, struct bookmark_list *list);
static void in_root(char *out, size_t size, const char *name);
static const struct bookmark *titled(const struct bookmark_list *list, const char *title);
static unsigned depth_of(const struct bookmark_list *list, const struct bookmark *item);
static void test_browsers(void);
static void test_dates(void);
static void test_edges(void);
static void test_deep(void);
static void test_most(void);
static void test_all_or_none(void);
static void test_round_trip(void);
static void test_short(const char *data, const char *what);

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

/* Puts a word after what is there. */
static void
words_add(
	char *out,
	size_t size,
	const char *word)
{
	size_t used;

	used = strlen(out);
	(void)snprintf(out + used, size - used, "%s", word);
}

/* Writes what is in a folder as words: a folder as name{...}, a page as name<url>. */
static void
words_of(
	const struct bookmark_list *list,
	uint32_t parent,
	char *out,
	size_t size)
{
	const struct bookmark *item;
	size_t i;
	int first;

	first = 1;
	for (i = 0U; i < list->count; i++) {
		item = &list->items[i];
		if (item->parent != parent)
			continue;
		if (!first)
			words_add(out, size, " ");
		first = 0;
		words_add(out, size, item->title);
		if (item->url != NULL) {
			words_add(out, size, "<");
			words_add(out, size, item->url);
			words_add(out, size, ">");
			continue;
		}
		words_add(out, size, "{");
		words_of(list, item->id, out, size);
		words_add(out, size, "}");
	}
}

/* Reads a file into the bookmarks of a folder; 0, or the errno of the reading or the store. */
static int
import(
	const char *folder,
	const char *data,
	size_t length,
	const char *name,
	struct bookmark_list *list)
{
	struct bookmark_change *changes;
	size_t count;
	int error;

	memset(list, 0, sizeof(*list));
	error = bookmark_html_read(data, length, name, TEST_NOW, &changes, &count);
	if (error != 0)
		return error;
	error = bookmark_store_change(folder, changes, count, list);
	bookmark_changes_free(changes, count);
	return error;
}

/* The path of a name in the test's folder. */
static void
in_root(
	char *out,
	size_t size,
	const char *name)
{
	(void)snprintf(out, size, "%s/%s", root, name);
}

/* The first item of a title, or NULL. */
static const struct bookmark *
titled(
	const struct bookmark_list *list,
	const char *title)
{
	size_t i;
	int differs;

	for (i = 0U; i < list->count; i++) {
		differs = strcmp(list->items[i].title, title);
		if (differs == 0)
			return &list->items[i];
	}
	return NULL;
}

/* How deep an item is (a child of the root is 1). */
static unsigned
depth_of(
	const struct bookmark_list *list,
	const struct bookmark *item)
{
	unsigned depth;

	depth = 1U;
	while (item != NULL && item->parent != BOOKMARK_ROOT) {
		item = bookmark_find(list, item->parent);
		depth++;
	}
	return depth;
}

/* The three browsers' files give their trees. */
static void
test_browsers(void)
{
	static const struct {
		const char *name;
		const char *data;
		const char *tree;
	} files[] = {
		{ "chrome", chrome, chrome_tree },
		{ "firefox", firefox, firefox_tree },
		{ "safari", safari, safari_tree }
	};
	static char words[TEST_TREE];
	struct bookmark_list list;
	char folder[640];
	char what[64];
	size_t length;
	size_t i;
	int error;
	int differs;

	for (i = 0U; i < sizeof(files) / sizeof(files[0]); i++) {
		in_root(folder, sizeof(folder), files[i].name);
		length = strlen(files[i].data);
		error = import(folder, files[i].data, length, "In", &list);
		words[0] = '\0';
		words_of(&list, BOOKMARK_ROOT, words, sizeof(words));
		differs = strcmp(words, files[i].tree);
		if (differs != 0)
			printf("     error=%d got  %s\n     want %s\n", error, words, files[i].tree);
		(void)snprintf(what, sizeof(what), "the %s file gives its tree", files[i].name);
		check(error == 0 && differs == 0, what);
		check(list.last_folder == BOOKMARK_ROOT, "a reading leaves the folder added to");
		bookmark_release(&list);
	}
}

/* ADD_DATE is seconds; one missing or unfit is the moment of the reading. */
static void
test_dates(void)
{
	static const char *const now[] = { "In", "Favorites", "None", "Zero", "Large", "Micro", "Words", "Empty", "After" };
	const struct bookmark *item;
	struct bookmark_list list;
	char folder[640];
	size_t length;
	size_t i;
	int all;
	int error;

	in_root(folder, sizeof(folder), "dates");
	length = strlen(safari);
	error = import(folder, safari, length, "In", &list);
	item = titled(&list, "Good");
	check(error == 0 && item != NULL && item->added_ms == 1700000020000LL, "ADD_DATE is in seconds");
	all = 1;
	for (i = 0U; i < sizeof(now) / sizeof(now[0]); i++) {
		item = titled(&list, now[i]);
		if (item == NULL || item->added_ms != TEST_NOW)
			all = 0;
	}
	check(all, "a date missing, zero, too large or not a number is now");
	bookmark_release(&list);
}

/* Folders not closed, closed too often, a value not closed, and files with nothing. */
static void
test_edges(void)
{
	static const char *const nothing[] = {
		"",
		"<",
		"<!",
		"<!--",
		"<A",
		"<A HREF=",
		"<DL><p></DL><p>",
		"<DL><p><DT><H3>Only a folder</H3><DL><p></DL><p></DL><p>",
		"<DL><DT><A HREF=\"javascript:1\">s</A></DL>",
		"Just words, no tags at all."
	};
	static char words[TEST_TREE];
	struct bookmark_change *changes;
	struct bookmark_list list;
	char folder[640];
	size_t count;
	size_t length;
	size_t i;
	int error;
	int all;
	int differs;

	in_root(folder, sizeof(folder), "unclosed");
	length = strlen(unclosed);
	error = import(folder, unclosed, length, "In", &list);
	words[0] = '\0';
	words_of(&list, BOOKMARK_ROOT, words, sizeof(words));
	differs = strcmp(words, "In{a{b{x<https://x.example/>}}}");
	check(error == 0 && differs == 0, "folders with no end are read as far as they go");
	bookmark_release(&list);

	in_root(folder, sizeof(folder), "extra");
	length = strlen(extra);
	error = import(folder, extra, length, "In", &list);
	words[0] = '\0';
	words_of(&list, BOOKMARK_ROOT, words, sizeof(words));
	differs = strcmp(words, "In{a{} y<https://y.example/> z<https://z.example/>}");
	check(error == 0 && differs == 0, "an end too many never leaves the folder of the reading");
	bookmark_release(&list);

	in_root(folder, sizeof(folder), "unquoted");
	length = strlen(unquoted);
	error = import(folder, unquoted, length, "In", &list);
	words[0] = '\0';
	words_of(&list, BOOKMARK_ROOT, words, sizeof(words));
	differs = strcmp(words, "In{w<https://w.example/>}");
	check(error == 0 && differs == 0, "a value with no end takes the rest, and its tag is left out");
	bookmark_release(&list);

	all = 1;
	for (i = 0U; i < sizeof(nothing) / sizeof(nothing[0]); i++) {
		length = strlen(nothing[i]);
		changes = NULL;
		error = bookmark_html_read(nothing[i], length, "In", TEST_NOW, &changes, &count);
		if (error != ENOENT || changes != NULL || count != 0U) {
			printf("     \"%s\" error=%d count=%zu\n", nothing[i], error, count);
			all = 0;
		}
		bookmark_changes_free(changes, count);
	}
	check(all, "a file with no page gives ENOENT and no folder");
}

/* Folders deeper than are kept give their pages to the deepest folder. */
static void
test_deep(void)
{
	static char data[TEST_DEEP * 160];
	const struct bookmark *item;
	struct bookmark_list list;
	char folder[640];
	char piece[160];
	unsigned deepest;
	unsigned depth;
	size_t pages;
	size_t folders;
	size_t length;
	size_t i;
	int error;

	data[0] = '\0';
	words_add(data, sizeof(data), "<DL>");
	for (i = 0U; i < TEST_DEEP; i++) {
		(void)snprintf(piece, sizeof(piece), "<DT><H3>f%zu</H3><DL><DT><A HREF=\"https://deep.example/%zu\">p%zu</A>", i, i, i);
		words_add(data, sizeof(data), piece);
	}
	for (i = 0U; i < TEST_DEEP; i++)
		words_add(data, sizeof(data), "</DL>");
	words_add(data, sizeof(data), "<DT><A HREF=\"https://top.example/\">top</A></DL>");

	in_root(folder, sizeof(folder), "deep");
	length = strlen(data);
	error = import(folder, data, length, "In", &list);
	pages = 0U;
	folders = 0U;
	deepest = 0U;
	for (i = 0U; i < list.count; i++) {
		depth = depth_of(&list, &list.items[i]);
		if (depth > deepest)
			deepest = depth;
		if (list.items[i].url != NULL)
			pages++;
		else
			folders++;
	}
	check(error == 0 && pages == TEST_DEEP + 1U, "every page of folders too deep is read");
	check(deepest == BOOKMARK_DEEPEST && folders == BOOKMARK_DEEPEST - 1U, "the folders stop where their pages still fit");
	item = titled(&list, "top");
	check(item != NULL && depth_of(&list, item) == 2U, "the folders close back to the folder of the reading");
	bookmark_release(&list);
}

/* As many as are kept are read; one more, or too many with what is there, changes nothing. */
static void
test_most(void)
{
	static const char one[] = "<DL><DT><A HREF=\"https://one.example/\">one</A></DL>";
	struct bookmark_change *changes;
	struct bookmark_list list;
	char folder[640];
	char *data;
	char piece[96];
	size_t count;
	size_t used;
	size_t length;
	size_t i;
	int written;
	int error;

	data = malloc((size_t)BOOKMARK_MOST * sizeof(piece));
	if (data == NULL)
		return;

	/* One less than the most pages, and the folder they are read into. */
	used = 0U;
	for (i = 0U; i < BOOKMARK_MOST - 1U; i++) {
		written = snprintf(piece, sizeof(piece), "<DT><A HREF=\"https://m.example/%zu\">m</A>\n", i);
		memcpy(data + used, piece, (size_t)written);
		used += (size_t)written;
	}
	in_root(folder, sizeof(folder), "most");
	error = import(folder, data, used, "In", &list);
	check(error == 0 && list.count == BOOKMARK_MOST, "as many bookmarks as are kept are read");
	bookmark_release(&list);

	/* With one bookmark already there the same file no longer fits. */
	in_root(folder, sizeof(folder), "full");
	length = strlen(one);
	error = import(folder, one, length, "Before", &list);
	bookmark_release(&list);
	error = import(folder, data, used, "In", &list);
	check(error == ENOSPC, "a file that does not fit beside what is there is refused");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 2U, "and nothing of it is kept");
	bookmark_release(&list);

	/* One page more than fits. */
	written = snprintf(piece, sizeof(piece), "<DT><A HREF=\"https://m.example/over\">m</A>\n");
	memcpy(data + used, piece, (size_t)written);
	used += (size_t)written;
	changes = NULL;
	error = bookmark_html_read(data, used, "In", TEST_NOW, &changes, &count);
	check(error == ENOSPC && changes == NULL, "a file of more than are kept is refused");
	bookmark_changes_free(changes, count);
	free(data);
}

/* A change that fails leaves the file as it was, and a made folder is named by its change. */
static void
test_all_or_none(void)
{
	static char words[TEST_TREE];
	struct bookmark_change changes[3];
	struct bookmark_list list;
	char folder[640];
	int error;
	int differs;

	memset(changes, 0, sizeof(changes));
	changes[0].kind = BOOKMARK_ADD;
	changes[0].title = "F";
	changes[1].kind = BOOKMARK_ADD;
	changes[1].parent = BOOKMARK_MADE | 0U;
	changes[1].title = "p";
	changes[1].url = "https://p.example/";
	in_root(folder, sizeof(folder), "made");
	error = bookmark_store_change(folder, changes, 2U, &list);
	words[0] = '\0';
	words_of(&list, BOOKMARK_ROOT, words, sizeof(words));
	differs = strcmp(words, "F{p<https://p.example/>}");
	check(error == 0 && differs == 0, "a change goes into the folder an earlier change made");
	bookmark_release(&list);

	/* A folder named by a change that has not been made yet. */
	changes[1].parent = BOOKMARK_MADE | 0U;
	changes[2] = changes[1];
	changes[2].parent = BOOKMARK_MADE | 2U;
	error = bookmark_store_change(folder, changes, 3U, &list);
	check(error == EINVAL, "a folder made by no earlier change is refused");
	error = bookmark_store_load(folder, &list);
	check(error == 0 && list.count == 2U, "and the file is as it was");
	bookmark_release(&list);
}

/* What is written reads back as the same tree. */
static void
test_round_trip(void)
{
	static char before[TEST_TREE];
	static char after[TEST_TREE];
	static const char head[] =
	    "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
	    "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
	    "<TITLE>Bookmarks</TITLE>\n"
	    "<H1>Bookmarks</H1>\n"
	    "<DL><p>\n";
	static const char body[] =
	    "    <DT><H3 ADD_DATE=\"1767052800\">Work &amp; &lt;play&gt;</H3>\n"
	    "    <DL><p>\n"
	    "        <DT><A HREF=\"https://example.org/?a=1&amp;b=&quot;2&quot;\" ADD_DATE=\"1767052801\">Cats</A>\n"
	    "        <DT><H3 ADD_DATE=\"1767052802\">Empty</H3>\n"
	    "        <DL><p>\n"
	    "        </DL><p>\n"
	    "    </DL><p>\n"
	    "    <DT><A HREF=\"file:///tmp/x\" ADD_DATE=\"1767052803\"></A>\n"
	    "</DL><p>\n";
	static const char tree[] =
	    "Work & <play>{Cats<https://example.org/?a=1&b=\"2\"> Empty{}} <file:///tmp/x>";
	struct bookmark_change changes[4];
	struct bookmark_list list;
	struct bookmark_list read;
	const struct bookmark *item;
	const struct bookmark *back;
	char folder[640];
	char expected[640];
	char *text;
	size_t length;
	size_t head_length;
	size_t body_length;
	size_t i;
	int all;
	int error;
	int differs;

	/* A tree made by changes, with characters the form has to write as references. */
	memset(changes, 0, sizeof(changes));
	for (i = 0U; i < 4U; i++)
		changes[i].kind = BOOKMARK_ADD;
	changes[0].title = "Work & <play>";
	changes[0].when_ms = TEST_NOW + 250;
	changes[1].parent = BOOKMARK_MADE | 0U;
	changes[1].title = "Cats";
	changes[1].url = "https://example.org/?a=1&b=\"2\"";
	changes[1].when_ms = TEST_NOW + 1000;
	changes[2].parent = BOOKMARK_MADE | 0U;
	changes[2].title = "Empty";
	changes[2].when_ms = TEST_NOW + 2000;
	changes[3].title = "";
	changes[3].url = "file:///tmp/x";
	changes[3].when_ms = TEST_NOW + 3000;
	in_root(folder, sizeof(folder), "written");
	error = bookmark_store_change(folder, changes, 4U, &list);
	check(error == 0, "a tree is made");

	/* The bytes written. */
	text = NULL;
	length = 0U;
	error = bookmark_html_write(&list, &text, &length);
	head_length = strlen(head);
	body_length = strlen(body);
	differs = 1;
	if (error == 0 && length == head_length + body_length)
		differs = memcmp(text, head, head_length) != 0 || memcmp(text + head_length, body, body_length) != 0;
	if (differs && text != NULL)
		printf("     got:\n%.*s", (int)length, text);
	check(error == 0 && !differs, "the file is written in the form");

	/* Read back into an empty store: the same tree under the folder of the reading. */
	in_root(folder, sizeof(folder), "back");
	error = EINVAL;
	memset(&read, 0, sizeof(read));
	if (text != NULL)
		error = import(folder, text, length, "In", &read);
	before[0] = '\0';
	words_of(&list, BOOKMARK_ROOT, before, sizeof(before));
	after[0] = '\0';
	words_of(&read, BOOKMARK_ROOT, after, sizeof(after));
	(void)snprintf(expected, sizeof(expected), "In{%s}", tree);
	differs = strcmp(before, tree) != 0 || strcmp(after, expected) != 0;
	if (differs)
		printf("     before %s\n     after  %s\n", before, after);
	check(error == 0 && !differs, "what is written reads back as the same tree");
	all = 1;
	for (i = 0U; i < list.count && read.count == list.count + 1U; i++) {
		item = &list.items[i];
		back = &read.items[i + 1U];
		if (item->added_ms / 1000 != back->added_ms / 1000)
			all = 0;
	}
	check(all && read.count == list.count + 1U, "with the same moments to the second");
	free(text);
	bookmark_release(&list);
	bookmark_release(&read);
}

/* Reads a file cut short at every length, from a buffer of just that length. */
static void
test_short(
	const char *data,
	const char *what)
{
	struct bookmark_change *changes;
	char *copy;
	size_t whole;
	size_t length;
	size_t count;
	int error;
	int all;

	whole = strlen(data);
	all = 1;
	for (length = 0U; length <= whole; length++) {
		copy = malloc(length + (length == 0U));
		if (copy == NULL)
			return;
		memcpy(copy, data, length);
		changes = NULL;
		error = bookmark_html_read(copy, length, "In", TEST_NOW, &changes, &count);
		if (error != 0 && error != ENOENT)
			all = 0;
		bookmark_changes_free(changes, count);
		free(copy);
	}
	check(all, what);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		printf("usage: %s FOLDER\n", argv[0]);
		return 2;
	}
	(void)snprintf(root, sizeof(root), "%s", argv[1]);

	test_browsers();
	test_dates();
	test_edges();
	test_deep();
	test_most();
	test_all_or_none();
	test_round_trip();
	test_short(chrome, "the Chrome file cut short anywhere reads");
	test_short(firefox, "the Firefox file cut short anywhere reads");
	test_short(safari, "the Safari file cut short anywhere reads");
	test_short(unquoted, "a value with no end cut short anywhere reads");

	if (failures != 0) {
		printf("browser-bookmark-html-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-bookmark-html-host-test: PASS\n");
	return 0;
}
