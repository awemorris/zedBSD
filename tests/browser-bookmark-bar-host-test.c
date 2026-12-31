/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser shell's bar of bookmarks (bookmark-bar.c) with a list of the
 * test's (made with bookmark.c's changes): where its items lie, what a point
 * is on, the mark for those that do not fit, presses, the picture drawn again
 * when something changes, and the rows of its menus.  With an argument,
 * pictures of the bar are written into that directory as PPM files.
 */

#include "shell/internal.h"

#include "shell/bookmark.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A width of window in which every item of the first list fits. */
#define TEST_WIDE	1280U

static int failures;
static struct kl_text text;
static struct shell_bar bar;
static struct bookmark_list list;
static struct shell_bar_menu menu;
static const char *pictures_to;

static void check(int ok, const char *what);
static uint32_t add(uint32_t parent, const char *url, const char *title);
static int item_width(const char *title);
static int title_width(int item);
static int item_start(int item);
static int hit_at(int unit);
static void write_picture(const char *name);
static size_t ink_in(int from, int to);
static void test_empty(void);
static void test_items(void);
static void test_overflow(void);
static void test_presses(void);
static void test_changes(void);
static void test_menus(void);

int
main(
	int argc,
	char **argv)
{
	char fonts[1024];
	char primary[1100];
	char fallback[1100];
	int error;

	/* The desktop's fonts, as the shell opens them. */
	pictures_to = argc > 1 ? argv[1] : NULL;
	error = kl_data_directory(fonts, sizeof(fonts));
	check(error == 0, "data directory");
	(void)snprintf(primary, sizeof(primary), "%s/fonts/keiland.ttf", fonts);
	(void)snprintf(fallback, sizeof(fallback), "%s/fonts/keiland-fallback.ttf", fonts);
	error = kl_text_open(&text, primary, fallback);
	check(error == 0, "fonts");
	if (error != 0) {
		printf("browser-bookmark-bar-host-test: FAIL\n");
		return 1;
	}

	/* The scenes, on the same bar. */
	shell_bar_init(&bar, &text);
	test_empty();
	test_items();
	test_overflow();
	test_presses();
	test_changes();
	test_menus();

	shell_bar_release(&bar);
	bookmark_release(&list);
	kl_text_close(&text);
	if (failures != 0) {
		printf("browser-bookmark-bar-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-bookmark-bar-host-test: PASS\n");
	return 0;
}

/* Says one line of the test. */
static void
check(
	int ok,
	const char *what)
{
	/* A line for each, and the failures counted. */
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* Adds a page (url) or a folder (url NULL) at the end of parent, and gives its id. */
static uint32_t
add(
	uint32_t parent,
	const char *url,
	const char *title)
{
	struct bookmark_change change;
	int error;

	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_ADD;
	change.parent = parent;
	change.url = url;
	change.title = title;
	error = bookmark_apply(&list, &change);
	if (error != 0)
		check(0, "adding a bookmark");
	return change.id;
}

/* An item's width in units: its title and 12 units at each side, at most 180. */
static int
item_width(
	const char *title)
{
	int width;

	width = kl_text_width(&text, title, strlen(title), 13U, 0) + 24;
	if (width > 180)
		width = 180;
	return width;
}

/* The width of the root's item at a place, from its words. */
static int
title_width(
	int item)
{
	const struct bookmark *found;

	/* A page with no title shows its URL. */
	found = shell_bar_item(&bar, item);
	if (found == NULL)
		return 0;
	if (found->title[0] == '\0')
		return item_width(found->url);
	return item_width(found->title);
}

/* Where the root's item at a place starts: 4 units, then those before it packed. */
static int
item_start(
	int item)
{
	int place;
	int index;

	place = 4;
	for (index = 0; index < item; index++)
		place += title_width(index);
	return place;
}

/* What the middle of the bar's height is on at a place across, at 100 %. */
static int
hit_at(
	int unit)
{
	return shell_bar_hit(&bar, unit, 15);
}

/* Writes the bar's picture, when pictures were asked for. */
static void
write_picture(
	const char *name)
{
	FILE *file;
	char path[1200];
	size_t index;

	if (pictures_to == NULL || bar.pixels == NULL)
		return;
	(void)snprintf(path, sizeof(path), "%s/%s.ppm", pictures_to, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%u %u\n255\n", (unsigned)bar.width, (unsigned)bar.height);
	for (index = 0; index < (size_t)bar.width * bar.height; index++) {
		fputc((int)((bar.pixels[index] >> 16) & 0xffU), file);
		fputc((int)((bar.pixels[index] >> 8) & 0xffU), file);
		fputc((int)(bar.pixels[index] & 0xffU), file);
	}
	(void)fclose(file);
}

/* Counts the pixels of the picture's middle rows, from, to across, that differ from the ground at the left edge (the words). */
static size_t
ink_in(
	int from,
	int to)
{
	uint32_t ground;
	size_t found;
	uint32_t x;
	uint32_t y;

	ground = bar.pixels[bar.width * 8U];
	found = 0U;
	for (y = 8U; y < 22U && y < bar.height; y++) {
		for (x = (uint32_t)from; x < (uint32_t)to && x < bar.width; x++) {
			if (bar.pixels[y * bar.width + x] != ground)
				found++;
		}
	}
	return found;
}

/* The height, and an empty root that says what goes there. */
static void
test_empty(void)
{
	const uint32_t *drawn;

	check(shell_bar_height(96U) == 30U && shell_bar_height(0U) == 30U, "30 high at 100 %");
	check(shell_bar_height(144U) == 45U && shell_bar_height(120U) == 38U, "scaled, up to the next pixel");

	shell_bar_set(&bar, &list);
	shell_bar_resize(&bar, TEST_WIDE, 96U);
	drawn = shell_bar_draw(&bar);
	check(drawn != NULL && bar.width == TEST_WIDE && bar.height == 30U, "an empty bar is drawn");
	check(ink_in(12, 400) > 50U && ink_in(700, 1200) == 0U, "with faint words at its left");
	check(hit_at(20) == -1 && shell_bar_item(&bar, 0) == NULL, "nothing to choose");
	check(shell_bar_draw(&bar) == NULL, "unchanged: not drawn again");
	write_picture("empty");
}

/* The items in their order, each as wide as its title, at most 180. */
static void
test_items(void)
{
	static const char long_title[] = "A very long title that goes on and on and on, well past the widest an item of the bar is";
	uint32_t alpha;
	uint32_t work;
	uint32_t longer;
	uint32_t bare;
	const struct bookmark *found;
	uint32_t ids[4];
	int index;

	alpha = add(BOOKMARK_ROOT, "https://example.com/a", "Alpha");
	work = add(BOOKMARK_ROOT, NULL, "Work");
	(void)add(work, "https://example.com/inside", "Inside");
	longer = add(BOOKMARK_ROOT, "https://example.com/long", long_title);
	bare = add(BOOKMARK_ROOT, "https://example.com/bare", "");
	ids[0] = alpha;
	ids[1] = work;
	ids[2] = longer;
	ids[3] = bare;
	shell_bar_set(&bar, &list);
	(void)shell_bar_draw(&bar);
	write_picture("items");

	check(bar.fits == 4U && bar.more == 0, "the root's four, all fit; what a folder holds is not on the bar");
	check(item_width(long_title) == 180, "the long title is cut at 180");
	for (index = 0; index < 4; index++) {
		found = shell_bar_item(&bar, index);
		check(found != NULL && found->id == ids[index], "the items in their order");
		check(hit_at(item_start(index)) == index && hit_at(item_start(index) + title_width(index) - 1) == index,
		    "each item's span is its title and 24 units, packed");
		check(shell_bar_left(&bar, index) == item_start(index), "its left edge");
	}
	check(hit_at(3) == -1 && hit_at(item_start(4)) == -1 && hit_at(1000) == -1, "the ground between and after");
	check(shell_bar_hit(&bar, 10, -1) == -1 && shell_bar_hit(&bar, 10, 30) == -1, "above and below the bar is nothing");
	check(ink_in(item_start(2) + 12, item_start(2) + 168) > 100U, "the long title is written within its room");
}

/* The items that do not fit are behind the mark at the right end. */
static void
test_overflow(void)
{
	static const char title[] = "Item";
	int width;
	int index;

	bookmark_release(&list);
	for (index = 0; index < 6; index++)
		(void)add(BOOKMARK_ROOT, "https://example.com/i", title);
	shell_bar_set(&bar, &list);
	width = item_width(title);

	/* All six exactly. */
	shell_bar_resize(&bar, (uint32_t)(4 + 6 * width), 96U);
	check(bar.fits == 6U && bar.more == 0, "six that fit need no mark");

	/* Room for three and the mark. */
	shell_bar_resize(&bar, (uint32_t)(4 + 3 * width + 31), 96U);
	(void)shell_bar_draw(&bar);
	write_picture("overflow");
	check(bar.fits == 3U && bar.more == 1, "three, then the mark");
	check(hit_at((int)bar.width - 1) == SHELL_BAR_MORE && hit_at((int)bar.width - 30) == SHELL_BAR_MORE, "the mark at the right end");
	check(hit_at((int)bar.width - 31) == -1 && hit_at(item_start(2)) == 2, "the third before it");
	check(shell_bar_left(&bar, SHELL_BAR_MORE) == (int)bar.width - 30, "the mark's left edge");
	check(ink_in((int)bar.width - 30, (int)bar.width) > 5U, "the mark is drawn");

	/* Three would fit alone, but not beside the mark. */
	shell_bar_resize(&bar, (uint32_t)(4 + 3 * width + 10), 96U);
	check(bar.fits == 2U && bar.more == 1, "the mark takes the third's room");
}

/* A press acts when it is let go on what it pressed. */
static void
test_presses(void)
{
	shell_bar_resize(&bar, TEST_WIDE, 96U);
	shell_bar_press(&bar, item_start(1) + 2, 15);
	check(shell_bar_let_go(&bar, item_start(1) + 5, 10) == 1, "let go on the pressed item");
	shell_bar_press(&bar, item_start(1) + 2, 15);
	check(shell_bar_let_go(&bar, item_start(2) + 2, 15) == -1, "let go on another: nothing");
	shell_bar_press(&bar, item_start(1) + 2, 15);
	shell_bar_cancel(&bar);
	check(shell_bar_let_go(&bar, item_start(1) + 2, 15) == -1, "cancelled: nothing");
}

/* The picture is drawn again when the pointer, the bookmarks, the size or the appearance changes. */
static void
test_changes(void)
{
	struct bookmark_change change;
	int error;

	(void)shell_bar_draw(&bar);
	shell_bar_motion(&bar, item_start(0) + 3, 15);
	check(bar.hover == 0 && shell_bar_draw(&bar) != NULL, "the pointer lights an item");
	shell_bar_motion(&bar, item_start(0) + 4, 15);
	check(shell_bar_draw(&bar) == NULL, "still on it: nothing new");
	shell_bar_leave(&bar);
	check(bar.hover == -1 && shell_bar_draw(&bar) != NULL, "left: the light goes out");

	/* A removal. */
	shell_bar_press(&bar, item_start(0) + 3, 15);
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = list.items[0].id;
	error = bookmark_apply(&list, &change);
	shell_bar_set(&bar, &list);
	check(error == 0 && bar.fits == 5U && bar.pressed == -1, "a removal: five, and nothing pressed");
	check(shell_bar_draw(&bar) != NULL, "drawn anew");

	/* The width, the scale and the appearance. */
	shell_bar_resize(&bar, TEST_WIDE, 96U);
	check(shell_bar_draw(&bar) == NULL, "the same size: nothing new");
	shell_bar_resize(&bar, 900U, 96U);
	check(shell_bar_draw(&bar) != NULL && bar.width == 900U, "another width: drawn");
	shell_bar_resize(&bar, 900U, 192U);
	check(shell_bar_draw(&bar) != NULL && bar.height == 60U, "twice the scale: twice the height");
	check(shell_bar_hit(&bar, 2 * item_start(1) + 2, 50) == 1, "points in pixels at the scale");
	check(shell_bar_left(&bar, 1) == 2 * item_start(1), "and the left edges");
	shell_bar_redraw(&bar);
	check(shell_bar_draw(&bar) != NULL, "drawn again for another appearance");
}

/* The menus of a folder and of the items that do not fit. */
static void
test_menus(void)
{
	static const char *const names[] = { "F1", "F2", "F3", "F4", "F5", "F6" };
	static char accented[401];
	uint32_t folder[6];
	uint32_t empty;
	uint32_t many;
	uint32_t huge;
	uint32_t page;
	uint32_t parent;
	size_t index;
	size_t other;
	size_t rows;
	int ok;
	int level;
	int count;

	/* Six folders inside one another, a page in each first. */
	bookmark_release(&list);
	parent = BOOKMARK_ROOT;
	for (level = 0; level < 6; level++) {
		folder[level] = add(parent, NULL, names[level]);
		(void)add(folder[level], "https://example.com/p", names[level]);
		parent = folder[level];
	}
	shell_bar_menu_folder(&menu, &list, folder[0]);
	check(menu.count == 8U, "four levels: eight rows");
	ok = menu.count == 8U;
	if (ok) {
		ok = menu.rows[0].parent == KL_MENU_ROOT && menu.rows[1].type == KL_MENU_ITEM_SUBMENU &&
		    strcmp(menu.rows[1].label, "F2") == 0 && menu.rows[2].parent == menu.rows[1].id &&
		    menu.rows[3].parent == menu.rows[1].id && menu.rows[5].parent == menu.rows[3].id &&
		    strcmp(menu.rows[5].label, "F4") == 0 && menu.rows[6].parent == menu.rows[5].id;
		check(ok, "each folder is a submenu in its parent's");
		check(strcmp(menu.rows[7].label, "Show All...") == 0 && menu.rows[7].parent == menu.rows[5].id &&
		    menu.rows[7].action == SHELL_MENU_ACTION + SHELL_MENU_BOOKMARKS, "the fifth level is left to Show All");
	}
	check(menu.count != 0U && menu.rows[0].action == SHELL_BAR_ACTION + list.items[1].id, "a page's row asks for its bookmark");

	/* An empty folder, and one with more than a menu lists. */
	empty = add(BOOKMARK_ROOT, NULL, "Empty");
	shell_bar_menu_folder(&menu, &list, empty);
	check(menu.count == 1U && strcmp(menu.rows[0].label, "No bookmarks here") == 0 && menu.rows[0].action == SHELL_BAR_ACTION,
	    "an empty folder says so");
	many = add(BOOKMARK_ROOT, NULL, "Many");
	for (count = 0; count < 150; count++)
		(void)add(many, "https://example.com/m", "m");
	shell_bar_menu_folder(&menu, &list, many);
	check(menu.count == 101U && strcmp(menu.rows[100].label, "Show All...") == 0, "a hundred, then Show All");

	/* More than a menu can hold at all: cut, with every submenu holding a row. */
	huge = add(BOOKMARK_ROOT, NULL, "Huge");
	for (count = 0; count < 100; count++) {
		page = add(huge, NULL, "sub");
		for (level = 0; level < 20; level++)
			(void)add(page, "https://example.com/h", "h");
	}
	shell_bar_menu_folder(&menu, &list, huge);
	rows = menu.count;
	check(rows > 900U && rows <= SHELL_BAR_MENU_ROWS, "no more rows than a menu takes");
	ok = 1;
	for (index = 0U; index < rows; index++) {
		if (menu.rows[index].id != index + 1U)
			ok = 0;
		if (menu.rows[index].type != KL_MENU_ITEM_SUBMENU)
			continue;
		for (other = 0U; other < rows; other++) {
			if (menu.rows[other].parent == menu.rows[index].id)
				break;
		}
		if (other == rows)
			ok = 0;
	}
	check(ok, "numbered in order, no submenu empty");
	check(strcmp(menu.rows[rows - 1U].label, "Show All...") == 0 && menu.rows[rows - 1U].parent == KL_MENU_ROOT,
	    "the rest of the folder is left to Show All");

	/* The items of the root after the first two, a long title cut at a whole character. */
	bookmark_release(&list);
	for (index = 0U; index < 400U; index += 2U) {
		accented[index] = (char)0xc3;
		accented[index + 1U] = (char)0xa9;
	}
	(void)add(BOOKMARK_ROOT, "https://example.com/1", "one");
	(void)add(BOOKMARK_ROOT, "https://example.com/2", "two");
	page = add(BOOKMARK_ROOT, "https://example.com/3", accented);
	(void)add(BOOKMARK_ROOT, "https://example.com/4", "");
	shell_bar_menu_rest(&menu, &list, 2U);
	check(menu.count == 2U && menu.rows[0].action == SHELL_BAR_ACTION + page, "the rest starts at the third");
	check(strlen(menu.rows[0].label) == 254U, "cut to 255 bytes at a whole character");
	check(strcmp(menu.rows[1].label, "https://example.com/4") == 0, "a page with no title shows its URL");
}
