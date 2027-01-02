/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The menus of the layer for a plain Wayland compositor.  Of the trees
 * (apps/libkeiland/linux/menu-model.c): the transaction, the refusals of each
 * call with its errno value, the bounds, the order of the items, what counts
 * as a change of the tree, and running out of memory.  Of the rows
 * (apps/libkeiland/linux/menu-rows.c): the size of a popup, where its rows
 * are, and how the keys move the selection and the scroll.  Of the shortcuts
 * (apps/libkeiland/linux/menu-keys.c): their texts, the keysym of a key event
 * and the item chosen.  A text is measured as 8 units a byte.  The popups
 * and the windows are not linked; the test takes the notice that a menu is
 * destroyed in their place.
 *
 * The test is linked with --wrap=calloc and --wrap=realloc, so that it can
 * make the next allocation fail.
 *
 *   keiland-linux-menu-host-test
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-private.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most items of one menu, and the most items a snapshot keeps. */
#define TEST_ITEMS		1024U

/* The most bytes of a list of a parent's children, written as "1 2 3". */
#define TEST_LIST		256U

/* The width the test measures each byte of a text as. */
#define TEST_BYTE		8

void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *pointer, size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *pointer, size_t size);

static void test_example(void);
static void test_transaction(void);
static void test_arguments(void);
static void test_before(void);
static void test_kinds(void);
static void test_label_none(void);
static void test_item_bound(void);
static void test_depth_bound(void);
static void test_text_bound(void);
static void test_order(void);
static void test_remove(void);
static void test_changes(void);
static void test_memory(void);
static void test_rows(void);
static void test_rows_hidden(void);
static void test_widths(void);
static void test_step(void);
static void test_nothing_to_choose(void);
static void test_letter(void);
static void test_scroll(void);
static void test_shortcut_text(void);
static void test_key_names(void);
static void test_event_keysym(void);
static void test_shortcut(void);
static void test_destroy(void);
static struct kl_menu *start(void);
static void add(struct kl_menu *menu, uint32_t id, uint32_t parent, unsigned type, const char *label);
static int measure(void *context, const char *text);
static void expect_size(const char *what, const struct kl_menu *menu, uint32_t parent, int wanted_width, int wanted_height);
static void expect_text(const char *what, unsigned modifiers, uint32_t keysym, const char *wanted);
static void expect_key(const char *what, uint32_t code, const char *text, unsigned modifiers, uint32_t wanted_keysym, unsigned wanted_modifiers);
static void expect_chosen(const char *what, const struct kl_menu *menu, uint32_t keysym, unsigned modifiers, uint32_t wanted);
static void expect(const char *what, long got, long wanted);
static void expect_list(const char *what, const struct kl_menu *menu, uint32_t parent, const char *wanted);
static void snapshot(const struct kl_menu *menu);
static void expect_unchanged(const char *what, const struct kl_menu *menu);

/* The failures counted. */
static int failures;

/* Set while the allocations are to fail. */
static int out_of_memory;

/* The address of the menu last told as destroyed, and how often one was. */
static uintptr_t forgotten_menu;
static long forgotten_count;

/* The tree the last snapshot kept: its items, their count and whether the transaction had a change. */
static struct menu_item saved_items[TEST_ITEMS];
static unsigned saved_count;
static unsigned saved_touched;

int
main(void)
{
	/* Each rule of the menus' trees in turn. */
	test_example();
	test_transaction();
	test_arguments();
	test_before();
	test_kinds();
	test_label_none();
	test_item_bound();
	test_depth_bound();
	test_text_bound();
	test_order();
	test_remove();
	test_changes();
	test_memory();

	/* Each rule of the rows, the keys and the shortcuts. */
	test_rows();
	test_rows_hidden();
	test_widths();
	test_step();
	test_nothing_to_choose();
	test_letter();
	test_scroll();
	test_shortcut_text();
	test_key_names();
	test_event_keysym();
	test_shortcut();

	/* What destroying a menu tells. */
	test_destroy();

	/* Any failure makes the run fail. */
	if (failures != 0) {
		printf("%d failures\nFAIL\n", failures);
		return 1;
	}

	/* Succeeded: every rule held. */
	printf("PASS\n");
	return 0;
}

/*
 * Takes the notice that a menu is destroyed, in the place of the popups and
 * the windows that would forget it (menu-popup.c).
 */
void
keiui_menus_forget(
	const struct kl_menu *menu)
{
	/* Which menu, and once more. */
	forgotten_menu = (uintptr_t)menu;
	forgotten_count++;
}

/* A menu destroyed is told once, with itself; destroying no menu tells nothing and does nothing. */
static void
test_destroy(void)
{
	struct kl_menu *menu;
	uintptr_t address;
	long count;

	/* Destroying no menu. */
	count = forgotten_count;
	kl_menu_destroy(NULL);
	expect("destroying no menu tells nothing", forgotten_count - count, 0);

	/* Destroying a menu. */
	menu = start();
	address = (uintptr_t)menu;
	kl_menu_destroy(menu);
	expect("destroying a menu tells once", forgotten_count - count, 1);
	expect("destroying a menu tells which", forgotten_menu == address, 1);
}

/* The heights and the places of the rows: three items, a separator and one item make 143. */
static void
test_rows(void)
{
	struct kl_menu *menu;
	const struct menu_item *item;
	uint32_t row;
	int top;

	/* A popup of five rows, and a submenu's child that is not one of them. */
	menu = start();
	expect("rows: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "One");
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Two");
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Three");
	add(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "");
	add(menu, 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Four");
	add(menu, 6U, 3U, KL_MENU_ITEM_NORMAL, "Under Three");
	expect("rows: disable two", kl_menu_set_enabled(menu, 2U, 0), 0);
	expect("rows: commit", kl_menu_commit(menu), 0);

	/* The walk takes the parent's children in order. */
	item = keiui_menu_next(menu, KL_MENU_ROOT, NULL);
	expect("rows: the first", item != NULL && item->id == 1U, 1);
	item = keiui_menu_next(menu, KL_MENU_ROOT, item);
	expect("rows: the second", item != NULL && item->id == 2U, 1);
	item = keiui_menu_next(menu, 3U, NULL);
	expect("rows: the submenu's first", item != NULL && item->id == 6U, 1);
	item = keiui_menu_next(menu, 3U, item);
	expect("rows: the submenu's end", item == NULL, 1);

	/* A separator is lower than an item. */
	item = keiui_menu_find(menu, 1U);
	expect("rows: an item's height", keiui_menu_row_height(item), 30);
	item = keiui_menu_find(menu, 3U);
	expect("rows: a submenu's height", keiui_menu_row_height(item), 30);
	item = keiui_menu_find(menu, 4U);
	expect("rows: a separator's height", keiui_menu_row_height(item), 11);

	/* The whole: 6 above, four rows of 30, one of 11, 6 below. */
	expect_size("rows: the example", menu, KL_MENU_ROOT, 200, 143);
	expect_size("rows: the submenu", menu, 3U, 200, 42);

	/* Where each row starts. */
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 1U);
	expect("rows: top of 1", top, 6);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 3U);
	expect("rows: top of 3", top, 66);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 4U);
	expect("rows: top of the separator", top, 96);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 5U);
	expect("rows: top of 5", top, 107);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 99U);
	expect("rows: top of an unknown ID", top, -1);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 6U);
	expect("rows: top of another parent's child", top, -1);

	/* A point gives the row it is on, and nothing in the spaces above and below. */
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, -1);
	expect("rows: above the popup", (long)row, 0);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 5);
	expect("rows: the space above", (long)row, 0);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 6);
	expect("rows: the first line of 1", (long)row, 1);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 35);
	expect("rows: the last line of 1", (long)row, 1);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 36);
	expect("rows: a disabled row is told too", (long)row, 2);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 96);
	expect("rows: the separator is told too", (long)row, 4);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 106);
	expect("rows: the separator's last line", (long)row, 4);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 107);
	expect("rows: the first line of 5", (long)row, 5);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 136);
	expect("rows: the last line of 5", (long)row, 5);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 137);
	expect("rows: the space below", (long)row, 0);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 1000);
	expect("rows: below the popup", (long)row, 0);

	kl_menu_destroy(menu);
}

/* An item that is not shown takes no room, is not walked and is not chosen. */
static void
test_rows_hidden(void)
{
	struct kl_menu *menu;
	const struct menu_item *item;
	uint32_t row;
	uint32_t chosen;
	int top;

	/* Three items, the middle one hidden, with a long label and a shortcut. */
	menu = start();
	expect("hidden: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Alpha");
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Beta with a very long label that would widen the popup");
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Gamma");
	expect("hidden: a shortcut", kl_menu_set_shortcut(menu, 2U, KL_MENU_CTRL, 'b'), 0);
	expect("hidden: hide", kl_menu_set_visible(menu, 2U, 0), 0);
	expect("hidden: commit", kl_menu_commit(menu), 0);

	/* Two rows are left. */
	expect_size("hidden: two rows", menu, KL_MENU_ROOT, 200, 72);
	item = keiui_menu_next(menu, KL_MENU_ROOT, NULL);
	item = keiui_menu_next(menu, KL_MENU_ROOT, item);
	expect("hidden: walked past", item != NULL && item->id == 3U, 1);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 3U);
	expect("hidden: the row moves up", top, 36);
	top = keiui_menu_row_top(menu, KL_MENU_ROOT, 2U);
	expect("hidden: no top of its own", top, -1);
	row = keiui_menu_row_at(menu, KL_MENU_ROOT, 36);
	expect("hidden: not at a point", (long)row, 3);

	/* Neither the keys nor its shortcut choose it. */
	item = keiui_menu_find(menu, 2U);
	expect("hidden: not selectable", keiui_menu_selectable(item), 0);
	chosen = keiui_menu_step(menu, KL_MENU_ROOT, 1U, 1);
	expect("hidden: stepped over", (long)chosen, 3);
	chosen = keiui_menu_letter(menu, KL_MENU_ROOT, 1U, 'b');
	expect("hidden: no letter", (long)chosen, 1);
	expect_chosen("hidden: no shortcut", menu, 'b', KL_MENU_CTRL, 0U);

	kl_menu_destroy(menu);
}

/* The width of the widest row, between 200 and 480. */
static void
test_widths(void)
{
	struct kl_menu *menu;

	/* A label of 10 bytes (30 + 80 + 14) leaves the least width. */
	menu = start();
	expect("widths: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "0123456789");
	expect("widths: commit", kl_menu_commit(menu), 0);
	expect_size("widths: the least", menu, KL_MENU_ROOT, 200, 42);

	/* A label of 30 bytes: 30 + 240 + 14. */
	expect("widths: begin 2", kl_menu_begin(menu), 0);
	expect("widths: label 30", kl_menu_set_label(menu, 1U, "012345678901234567890123456789"), 0);
	expect("widths: commit 2", kl_menu_commit(menu), 0);
	expect_size("widths: a label", menu, KL_MENU_ROOT, 284, 42);

	/* A label of 20 bytes with "Ctrl+Shift+T" (12 bytes): 30 + 160 + 14 + 40 + 96. */
	expect("widths: begin 3", kl_menu_begin(menu), 0);
	expect("widths: label 20", kl_menu_set_label(menu, 1U, "01234567890123456789"), 0);
	expect("widths: shortcut", kl_menu_set_shortcut(menu, 1U, KL_MENU_CTRL | KL_MENU_SHIFT, 't'), 0);
	expect("widths: commit 3", kl_menu_commit(menu), 0);
	expect_size("widths: a shortcut", menu, KL_MENU_ROOT, 340, 42);

	/* A submenu's row with 25 bytes, the only one then: 30 + 200 + 14 + 16. */
	expect("widths: begin 4", kl_menu_begin(menu), 0);
	expect("widths: remove", kl_menu_remove(menu, 1U), 0);
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "0123456789012345678901234");
	expect("widths: commit 4", kl_menu_commit(menu), 0);
	expect_size("widths: a submenu", menu, KL_MENU_ROOT, 260, 42);

	/* The widest row decides, and no popup is wider than 480 (60 bytes would make 524). */
	expect("widths: begin 5", kl_menu_begin(menu), 0);
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "012345678901234567890123456789012345678901234567890123456789");
	add(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "x");
	expect("widths: commit 5", kl_menu_commit(menu), 0);
	expect_size("widths: the most", menu, KL_MENU_ROOT, 480, 102);

	kl_menu_destroy(menu);
}

/* Up and down go round the rows that can be chosen. */
static void
test_step(void)
{
	struct kl_menu *menu;
	const struct menu_item *item;
	uint32_t chosen;
	unsigned index;
	char what[64];

	/* Where the selection is, which way it goes and where it must come to. */
	static const struct {
		uint32_t selected;
		int direction;
		uint32_t wanted;
	} steps[] = {
		{ 0U, 1, 1U },		/* Nothing selected: the first. */
		{ 1U, 1, 4U },		/* Past a disabled row and a separator. */
		{ 4U, 1, 6U },		/* Past a hidden row. */
		{ 6U, 1, 1U },		/* After the last, the first. */
		{ 0U, -1, 6U },		/* Nothing selected: the last. */
		{ 6U, -1, 4U },
		{ 4U, -1, 1U },
		{ 1U, -1, 6U },		/* Before the first, the last. */
		{ 2U, 1, 4U },		/* From a disabled row, its place counts. */
		{ 2U, -1, 1U },
		{ 3U, 1, 4U },
		{ 99U, 1, 1U },		/* An ID that has gone: as nothing selected. */
		{ 99U, -1, 6U },
		{ 5U, 1, 1U },		/* A hidden row too. */
		{ 5U, -1, 6U }
	};

	/* Items 1, 4 (a submenu) and 6 can be chosen; 2 is disabled, 3 a separator, 5 hidden. */
	menu = start();
	expect("step: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "One");
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Two");
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "");
	add(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Four");
	add(menu, 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Five");
	add(menu, 6U, KL_MENU_ROOT, KL_MENU_ITEM_CHECKBOX, "Six");
	expect("step: disable", kl_menu_set_enabled(menu, 2U, 0), 0);
	expect("step: hide", kl_menu_set_visible(menu, 5U, 0), 0);
	expect("step: commit", kl_menu_commit(menu), 0);

	/* What can be chosen. */
	item = keiui_menu_find(menu, 1U);
	expect("step: an item", keiui_menu_selectable(item), 1);
	item = keiui_menu_find(menu, 2U);
	expect("step: a disabled item", keiui_menu_selectable(item), 0);
	item = keiui_menu_find(menu, 3U);
	expect("step: a separator", keiui_menu_selectable(item), 0);
	item = keiui_menu_find(menu, 4U);
	expect("step: a submenu", keiui_menu_selectable(item), 1);

	/* Each move in turn. */
	for (index = 0U; index < sizeof(steps) / sizeof(steps[0]); index++) {
		(void)snprintf(what, sizeof(what), "step: from %u by %d", (unsigned)steps[index].selected, steps[index].direction);
		chosen = keiui_menu_step(menu, KL_MENU_ROOT, steps[index].selected, steps[index].direction);
		expect(what, (long)chosen, (long)steps[index].wanted);
	}

	kl_menu_destroy(menu);
}

/* An empty popup, one whose rows are all disabled and one whose rows are all hidden. */
static void
test_nothing_to_choose(void)
{
	struct kl_menu *menu;
	const struct menu_item *item;

	/* No items at all: the spaces above and below, and the least width. */
	menu = start();
	expect_size("nothing: empty", menu, KL_MENU_ROOT, 200, 12);
	item = keiui_menu_next(menu, KL_MENU_ROOT, NULL);
	expect("nothing: empty walk", item == NULL, 1);
	expect("nothing: empty down", (long)keiui_menu_step(menu, KL_MENU_ROOT, 0U, 1), 0);
	expect("nothing: empty up", (long)keiui_menu_step(menu, KL_MENU_ROOT, 0U, -1), 0);
	expect("nothing: empty letter", (long)keiui_menu_letter(menu, KL_MENU_ROOT, 0U, 'a'), 0);
	expect("nothing: empty point", (long)keiui_menu_row_at(menu, KL_MENU_ROOT, 6), 0);
	expect("nothing: empty top", keiui_menu_row_top(menu, KL_MENU_ROOT, 1U), -1);
	expect("nothing: empty scroll", keiui_menu_scroll(menu, KL_MENU_ROOT, 0U, 5, 12, 12), 0);
	expect_chosen("nothing: empty shortcut", menu, 'a', KL_MENU_CTRL, 0U);

	/* All disabled: the rows are there, and none is chosen. */
	expect("nothing: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Alpha");
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "");
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Beta");
	expect("nothing: disable 1", kl_menu_set_enabled(menu, 1U, 0), 0);
	expect("nothing: disable 3", kl_menu_set_enabled(menu, 3U, 0), 0);
	expect("nothing: commit", kl_menu_commit(menu), 0);
	expect_size("nothing: disabled", menu, KL_MENU_ROOT, 200, 83);
	expect("nothing: disabled down", (long)keiui_menu_step(menu, KL_MENU_ROOT, 0U, 1), 0);
	expect("nothing: disabled up", (long)keiui_menu_step(menu, KL_MENU_ROOT, 1U, -1), 0);
	expect("nothing: disabled letter", (long)keiui_menu_letter(menu, KL_MENU_ROOT, 0U, 'a'), 0);
	expect("nothing: disabled point", (long)keiui_menu_row_at(menu, KL_MENU_ROOT, 6), 1);

	/* All hidden: as an empty popup. */
	expect("nothing: begin 2", kl_menu_begin(menu), 0);
	expect("nothing: hide 1", kl_menu_set_visible(menu, 1U, 0), 0);
	expect("nothing: hide 2", kl_menu_set_visible(menu, 2U, 0), 0);
	expect("nothing: hide 3", kl_menu_set_visible(menu, 3U, 0), 0);
	expect("nothing: commit 2", kl_menu_commit(menu), 0);
	expect_size("nothing: hidden", menu, KL_MENU_ROOT, 200, 12);
	item = keiui_menu_next(menu, KL_MENU_ROOT, NULL);
	expect("nothing: hidden walk", item == NULL, 1);
	expect("nothing: hidden down", (long)keiui_menu_step(menu, KL_MENU_ROOT, 0U, 1), 0);
	expect("nothing: hidden point", (long)keiui_menu_row_at(menu, KL_MENU_ROOT, 6), 0);

	kl_menu_destroy(menu);
}

/* A letter selects the next row that starts with it, going round to the selection itself. */
static void
test_letter(void)
{
	struct kl_menu *menu;
	uint32_t chosen;
	unsigned index;
	char what[64];

	/* Where the selection is, the letter typed and where the selection must come to. */
	static const struct {
		uint32_t selected;
		int letter;
		uint32_t wanted;
	} letters[] = {
		{ 0U, 'a', 1U },
		{ 1U, 'a', 3U },
		{ 3U, 'a', 1U },	/* Round to the first, past the disabled "apricot". */
		{ 1U, 'A', 3U },	/* A capital is the same letter. */
		{ 0U, 'B', 2U },
		{ 2U, 'b', 2U },	/* The only one: the selection itself is found last. */
		{ 6U, 'z', 6U },	/* None: the selection stays. */
		{ 0U, 'z', 0U },
		{ 99U, 'a', 1U },	/* An ID that has gone: as nothing selected. */
		{ 99U, 'z', 0U },
		{ 1U, 0xe3, 1U },	/* A byte of a Japanese label matches nothing. */
		{ 0U, 0, 0U }		/* Nor does no letter match an empty label. */
	};

	/* "Apple", "banana", "Avocado", a disabled "apricot", a Japanese label, "Cherry" and an empty one. */
	menu = start();
	expect("letter: begin", kl_menu_begin(menu), 0);
	add(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Apple");
	add(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "banana");
	add(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Avocado");
	add(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "apricot");
	add(menu, 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "\xe3\x81\x82");
	add(menu, 6U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Cherry");
	add(menu, 7U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "");
	expect("letter: disable", kl_menu_set_enabled(menu, 4U, 0), 0);
	expect("letter: commit", kl_menu_commit(menu), 0);

	/* Each key in turn. */
	for (index = 0U; index < sizeof(letters) / sizeof(letters[0]); index++) {
		(void)snprintf(what, sizeof(what), "letter: from %u key %d", (unsigned)letters[index].selected, letters[index].letter);
		chosen = keiui_menu_letter(menu, KL_MENU_ROOT, letters[index].selected, letters[index].letter);
		expect(what, (long)chosen, (long)letters[index].wanted);
	}

	kl_menu_destroy(menu);
}

/* The scroll that shows a row of a popup taller than its room, at both ends of 1024 rows. */
static void
test_scroll(void)
{
	struct kl_menu *menu;
	uint32_t id;

	/* 1024 rows make 12 + 1024 * 30 = 30732; the room is 300. */
	menu = start();
	expect("scroll: begin", kl_menu_begin(menu), 0);

	/* Every row of the largest menu. */
	for (id = 1U; id <= TEST_ITEMS; id++)
		add(menu, id, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "Row");
	expect("scroll: commit", kl_menu_commit(menu), 0);
	expect_size("scroll: 1024 rows", menu, KL_MENU_ROOT, 200, 30732);

	/* The ends: the last row's bottom at 294, and the first back at the top. */
	expect("scroll: to the last", keiui_menu_scroll(menu, KL_MENU_ROOT, 1024U, 0, 30732, 300), 30432);
	expect("scroll: to the first", keiui_menu_scroll(menu, KL_MENU_ROOT, 1U, 30432, 30732, 300), 0);

	/* A row that is shown already moves nothing. */
	expect("scroll: shown already", keiui_menu_scroll(menu, KL_MENU_ROOT, 11U, 100, 30732, 300), 100);

	/* A row above comes to the top space (36 - 6), one below to the bottom space (606 - 294). */
	expect("scroll: up to a row", keiui_menu_scroll(menu, KL_MENU_ROOT, 2U, 100, 30732, 300), 30);
	expect("scroll: down to a row", keiui_menu_scroll(menu, KL_MENU_ROOT, 20U, 0, 30732, 300), 312);

	/* No row, or a row that is not there, only keeps the scroll within its ends. */
	expect("scroll: before the start", keiui_menu_scroll(menu, KL_MENU_ROOT, 0U, -5, 30732, 300), 0);
	expect("scroll: past the end", keiui_menu_scroll(menu, KL_MENU_ROOT, 0U, 99999, 30732, 300), 30432);
	expect("scroll: kept", keiui_menu_scroll(menu, KL_MENU_ROOT, 0U, 100, 30732, 300), 100);
	expect("scroll: an unknown ID", keiui_menu_scroll(menu, KL_MENU_ROOT, 5000U, 100, 30732, 300), 100);
	expect("scroll: an unknown ID past the end", keiui_menu_scroll(menu, KL_MENU_ROOT, 5000U, 99999, 30732, 300), 30432);

	/* A popup that fits does not scroll. */
	expect("scroll: all fits", keiui_menu_scroll(menu, KL_MENU_ROOT, 5U, 50, 30732, 30732), 0);
	expect("scroll: more room than rows", keiui_menu_scroll(menu, KL_MENU_ROOT, 0U, 50, 143, 300), 0);

	kl_menu_destroy(menu);
}

/* How a shortcut is written: the modifiers in a fixed order, then the key. */
static void
test_shortcut_text(void)
{
	struct menu_item item;
	char text[32];

	/* The examples of the rule, and all four modifiers at once. */
	expect_text("text: none", KL_MENU_CTRL, 0U, "");
	expect_text("text: F11", 0U, 0xffc8U, "F11");
	expect_text("text: Ctrl+Shift+T", KL_MENU_SHIFT | KL_MENU_CTRL, 't', "Ctrl+Shift+T");
	expect_text("text: Ctrl++", KL_MENU_CTRL, '+', "Ctrl++");
	expect_text("text: Enter", 0U, 0xff0dU, "Enter");
	expect_text("text: PgDn", 0U, 0xff56U, "PgDn");
	expect_text("text: all four", KL_MENU_SUPER | KL_MENU_SHIFT | KL_MENU_ALT | KL_MENU_CTRL, 'a', "Ctrl+Alt+Shift+Super+A");
	expect_text("text: Alt", KL_MENU_ALT, 0xff51U, "Alt+Left");

	/* A short buffer takes what fits, ended. */
	memset(&item, 0, sizeof(item));
	item.modifiers = KL_MENU_CTRL;
	item.keysym = 't';
	memset(text, 'x', sizeof(text));
	keiui_menu_shortcut_text(&item, text, 4U);
	expect("text: cut short", strcmp(text, "Ctr"), 0);
	expect("text: nothing past the buffer", text[4], 'x');

	/* A buffer of no size is not written. */
	memset(text, 'x', sizeof(text));
	keiui_menu_shortcut_text(&item, text, 0U);
	expect("text: no size", text[0], 'x');
}

/* The names of every key of the table, of letters, symbols and keys that have none. */
static void
test_key_names(void)
{
	unsigned index;

	/* Each keysym and its name. */
	static const struct {
		uint32_t keysym;
		const char *name;
	} names[] = {
		{ 0xff0dU, "Enter" }, { 0xff1bU, "Esc" }, { 0xff09U, "Tab" }, { 0xff08U, "Backspace" },
		{ 0xffffU, "Del" }, { 0xff63U, "Ins" }, { 0xff50U, "Home" }, { 0xff57U, "End" },
		{ 0xff55U, "PgUp" }, { 0xff56U, "PgDn" }, { 0xff51U, "Left" }, { 0xff52U, "Up" },
		{ 0xff53U, "Right" }, { 0xff54U, "Down" }, { 0x20U, "Space" },
		{ 0xffbeU, "F1" }, { 0xffbfU, "F2" }, { 0xffc0U, "F3" }, { 0xffc1U, "F4" },
		{ 0xffc2U, "F5" }, { 0xffc3U, "F6" }, { 0xffc4U, "F7" }, { 0xffc5U, "F8" },
		{ 0xffc6U, "F9" }, { 0xffc7U, "F10" }, { 0xffc8U, "F11" }, { 0xffc9U, "F12" },
		{ 'a', "A" }, { 'z', "Z" }, { 'Q', "Q" }, { '1', "1" }, { '!', "!" }, { '~', "~" },
		{ 0xffbdU, "?" }, { 0xffcaU, "?" }, { 0x7fU, "?" }, { 0xe9U, "?" }
	};

	/* Each name in turn, without a modifier. */
	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++)
		expect_text(names[index].name, 0U, names[index].keysym, names[index].name);
}

/* The keysym of a key event: from the key's code, or from the character it types. */
static void
test_event_keysym(void)
{
	unsigned index;
	char what[64];

	/* Each key of the table: its evdev code and its keysym. */
	static const struct {
		uint32_t code;
		uint32_t keysym;
	} keys[] = {
		{ 1U, 0xff1bU }, { 14U, 0xff08U }, { 15U, 0xff09U }, { 28U, 0xff0dU }, { 96U, 0xff0dU },
		{ 57U, 0x20U },
		{ 59U, 0xffbeU }, { 60U, 0xffbfU }, { 61U, 0xffc0U }, { 62U, 0xffc1U }, { 63U, 0xffc2U },
		{ 64U, 0xffc3U }, { 65U, 0xffc4U }, { 66U, 0xffc5U }, { 67U, 0xffc6U }, { 68U, 0xffc7U },
		{ 87U, 0xffc8U }, { 88U, 0xffc9U },
		{ 102U, 0xff50U }, { 103U, 0xff52U }, { 104U, 0xff55U }, { 105U, 0xff51U }, { 106U, 0xff53U },
		{ 107U, 0xff57U }, { 108U, 0xff54U }, { 109U, 0xff56U }, { 110U, 0xff63U }, { 111U, 0xffffU }
	};

	/* A key of the table keeps its modifiers, Shift too, whatever it types. */
	for (index = 0U; index < sizeof(keys) / sizeof(keys[0]); index++) {
		(void)snprintf(what, sizeof(what), "key: code %u", (unsigned)keys[index].code);
		expect_key(what, keys[index].code, "", KL_MENU_SHIFT | KL_MENU_CTRL, keys[index].keysym, KL_MENU_SHIFT | KL_MENU_CTRL);
	}

	/* The table wins over the control character a key types. */
	expect_key("key: Tab with its character", 15U, "\t", 0U, 0xff09U, 0U);
	expect_key("key: Enter with its character", 28U, "\r", 0U, 0xff0dU, 0U);
	expect_key("key: F11", 87U, "", 0U, 0xffc8U, 0U);

	/* With Ctrl held a letter types a control character. */
	expect_key("key: Ctrl+T", 20U, "\x14", KL_MENU_CTRL, 't', KL_MENU_CTRL);
	expect_key("key: Ctrl+Shift+T", 20U, "\x14", KL_MENU_CTRL | KL_MENU_SHIFT, 't', KL_MENU_CTRL | KL_MENU_SHIFT);
	expect_key("key: the first control character", 30U, "\x01", KL_MENU_CTRL, 'a', KL_MENU_CTRL);
	expect_key("key: the last control character", 44U, "\x1a", KL_MENU_CTRL, 'z', KL_MENU_CTRL);

	/* A letter is its small form, with Shift kept. */
	expect_key("key: a", 30U, "a", 0U, 'a', 0U);
	expect_key("key: Shift+T", 20U, "T", KL_MENU_SHIFT, 't', KL_MENU_SHIFT);

	/* A symbol has Shift in it already. */
	expect_key("key: Ctrl++", 13U, "+", KL_MENU_CTRL | KL_MENU_SHIFT, '+', KL_MENU_CTRL);
	expect_key("key: !", 2U, "!", KL_MENU_SHIFT, '!', 0U);
	expect_key("key: 1", 2U, "1", KL_MENU_ALT, '1', KL_MENU_ALT);

	/* What is not known is 0, and the modifiers stay. */
	expect_key("key: no character", 200U, "", KL_MENU_SHIFT, 0U, KL_MENU_SHIFT);
	expect_key("key: a Japanese character", 30U, "\xe3\x81\x82", KL_MENU_SHIFT, 0U, KL_MENU_SHIFT);
	expect_key("key: two characters", 30U, "ab", 0U, 0U, 0U);
	expect_key("key: another control character", 26U, "\x1b", KL_MENU_CTRL, 0U, KL_MENU_CTRL);
	expect_key("key: the delete character", 200U, "\x7f", 0U, 0U, 0U);
}

/* The item a shortcut chooses. */
static void
test_shortcut(void)
{
	struct kl_menu *menu;
	unsigned modifiers;
	uint32_t keysym;

	/* A menu of shortcuts, with submenus that are hidden or disabled. */
	menu = start();
	expect("shortcut: begin", kl_menu_begin(menu), 0);
	add(menu, 10U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File");
	add(menu, 11U, 10U, KL_MENU_ITEM_NORMAL, "New Tab");
	add(menu, 12U, 10U, KL_MENU_ITEM_NORMAL, "Reopen");
	add(menu, 13U, 10U, KL_MENU_ITEM_NORMAL, "Zoom In");
	add(menu, 14U, 10U, KL_MENU_ITEM_CHECKBOX, "Full Screen");
	add(menu, 15U, 10U, KL_MENU_ITEM_NORMAL, "Quit");
	add(menu, 16U, 10U, KL_MENU_ITEM_NORMAL, "Quit again");
	add(menu, 17U, 10U, KL_MENU_ITEM_NORMAL, "Second New Tab");
	add(menu, 18U, 10U, KL_MENU_ITEM_NORMAL, "Close");
	add(menu, 20U, 10U, KL_MENU_ITEM_SUBMENU, "Hidden");
	add(menu, 21U, 20U, KL_MENU_ITEM_NORMAL, "Under hidden");
	add(menu, 30U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Disabled");
	add(menu, 31U, 30U, KL_MENU_ITEM_SUBMENU, "Between");
	add(menu, 32U, 31U, KL_MENU_ITEM_NORMAL, "Under disabled");
	add(menu, 40U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "Has a shortcut");
	add(menu, 41U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "");
	expect("shortcut: 11", kl_menu_set_shortcut(menu, 11U, KL_MENU_CTRL, 't'), 0);
	expect("shortcut: 12", kl_menu_set_shortcut(menu, 12U, KL_MENU_CTRL | KL_MENU_SHIFT, 't'), 0);
	expect("shortcut: 13", kl_menu_set_shortcut(menu, 13U, KL_MENU_CTRL, '+'), 0);
	expect("shortcut: 14", kl_menu_set_shortcut(menu, 14U, 0U, 0xffc8U), 0);
	expect("shortcut: 15", kl_menu_set_shortcut(menu, 15U, KL_MENU_CTRL, 'q'), 0);
	expect("shortcut: 16", kl_menu_set_shortcut(menu, 16U, KL_MENU_CTRL, 'q'), 0);
	expect("shortcut: 17", kl_menu_set_shortcut(menu, 17U, KL_MENU_CTRL, 't'), 0);
	expect("shortcut: 18", kl_menu_set_shortcut(menu, 18U, KL_MENU_CTRL, 'W'), 0);
	expect("shortcut: 21", kl_menu_set_shortcut(menu, 21U, KL_MENU_CTRL, 'm'), 0);
	expect("shortcut: 32", kl_menu_set_shortcut(menu, 32U, KL_MENU_CTRL, 'n'), 0);
	expect("shortcut: 40", kl_menu_set_shortcut(menu, 40U, KL_MENU_CTRL, 's'), 0);
	expect("shortcut: 41", kl_menu_set_shortcut(menu, 41U, KL_MENU_CTRL, 'r'), 0);
	expect("shortcut: disable 15", kl_menu_set_enabled(menu, 15U, 0), 0);
	expect("shortcut: hide 20", kl_menu_set_visible(menu, 20U, 0), 0);
	expect("shortcut: disable 30", kl_menu_set_enabled(menu, 30U, 0), 0);
	expect("shortcut: commit", kl_menu_commit(menu), 0);

	/* The first item with the key and the modifiers. */
	expect_chosen("shortcut: Ctrl+T", menu, 't', KL_MENU_CTRL, 11U);
	expect_chosen("shortcut: Ctrl+Shift+T", menu, 't', KL_MENU_CTRL | KL_MENU_SHIFT, 12U);
	expect_chosen("shortcut: Ctrl++", menu, '+', KL_MENU_CTRL, 13U);
	expect_chosen("shortcut: F11", menu, 0xffc8U, 0U, 14U);

	/* A disabled item is passed for a usable one of the same shortcut. */
	expect_chosen("shortcut: past a disabled one", menu, 'q', KL_MENU_CTRL, 16U);

	/* A letter is the same in both cases. */
	expect_chosen("shortcut: a capital in the menu", menu, 'w', KL_MENU_CTRL, 18U);
	expect_chosen("shortcut: a capital typed", menu, 'T', KL_MENU_CTRL, 11U);

	/* Other modifiers, no key, and no item with the key. */
	expect_chosen("shortcut: other modifiers", menu, 't', KL_MENU_ALT, 0U);
	expect_chosen("shortcut: F11 with Ctrl", menu, 0xffc8U, KL_MENU_CTRL, 0U);
	expect_chosen("shortcut: no key", menu, 0U, 0U, 0U);
	expect_chosen("shortcut: no item", menu, 'z', KL_MENU_CTRL, 0U);

	/* Every menu above an item must be shown and usable. */
	expect_chosen("shortcut: under a hidden menu", menu, 'm', KL_MENU_CTRL, 0U);
	expect_chosen("shortcut: under a disabled menu", menu, 'n', KL_MENU_CTRL, 0U);

	/* A submenu and a separator are not chosen by a key. */
	expect_chosen("shortcut: a submenu", menu, 's', KL_MENU_CTRL, 0U);
	expect_chosen("shortcut: a separator", menu, 'r', KL_MENU_CTRL, 0U);

	/* The key of '+' without Shift is '=', and chooses the item of '+' with the same modifiers. */
	expect_chosen("shortcut: Ctrl+= for Ctrl++", menu, '=', KL_MENU_CTRL, 13U);
	expect_chosen("shortcut: = with other modifiers", menu, '=', KL_MENU_ALT, 0U);

	/* From a key event to the item, as the layer does it. */
	modifiers = KL_MENU_CTRL;
	keysym = keiui_menu_event_keysym(20U, "\x14", &modifiers);
	expect_chosen("shortcut: the event of Ctrl+T", menu, keysym, modifiers, 11U);
	modifiers = KL_MENU_CTRL | KL_MENU_SHIFT;
	keysym = keiui_menu_event_keysym(13U, "+", &modifiers);
	expect_chosen("shortcut: the event of Ctrl++", menu, keysym, modifiers, 13U);
	modifiers = KL_MENU_CTRL;
	keysym = keiui_menu_event_keysym(13U, "=", &modifiers);
	expect_chosen("shortcut: the event of Ctrl+=", menu, keysym, modifiers, 13U);

	/* An item of '=' itself, even after the one of '+', is the one Ctrl+= chooses. */
	expect("shortcut: begin 2", kl_menu_begin(menu), 0);
	add(menu, 19U, 10U, KL_MENU_ITEM_NORMAL, "Actual Size");
	expect("shortcut: 19", kl_menu_set_shortcut(menu, 19U, KL_MENU_CTRL, '='), 0);
	expect("shortcut: commit 2", kl_menu_commit(menu), 0);
	expect_chosen("shortcut: Ctrl+= with its own item", menu, '=', KL_MENU_CTRL, 19U);
	expect_chosen("shortcut: Ctrl++ beside it", menu, '+', KL_MENU_CTRL, 13U);

	/* The item of '=' is not chosen by '+'. */
	expect("shortcut: begin 3", kl_menu_begin(menu), 0);
	expect("shortcut: remove 13", kl_menu_remove(menu, 13U), 0);
	expect("shortcut: commit 3", kl_menu_commit(menu), 0);
	expect_chosen("shortcut: Ctrl++ with only =", menu, '+', KL_MENU_CTRL, 0U);

	kl_menu_destroy(menu);
}

/* Fails when the test says memory has run out. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	/* The allocation that is to fail. */
	if (out_of_memory != 0) {
		errno = ENOMEM;
		return NULL;
	}

	/* The real allocation. */
	pointer = __real_calloc(count, size);
	return pointer;
}

/* Fails when the test says memory has run out. */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *grown;

	/* The allocation that is to fail. */
	if (out_of_memory != 0) {
		errno = ENOMEM;
		return NULL;
	}

	/* The real allocation. */
	grown = __real_realloc(pointer, size);
	return grown;
}

/* A submenu with one item; removing the submenu takes both. */
static void
test_example(void)
{
	struct kl_menu *menu;
	const struct menu_item *item;

	/* Builds the tree in one transaction. */
	menu = start();
	expect("example: begin", kl_menu_begin(menu), 0);
	expect("example: append File", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "File", 0U), 0);
	expect("example: append New Tab", kl_menu_append(menu, 2U, 1U, KL_MENU_ITEM_NORMAL, "New Tab", 7U), 0);
	expect("example: commit", kl_menu_commit(menu), 0);
	expect("example: two items", (long)menu->count, 2);
	expect("example: one change", (long)menu->changes, 1);

	/* The second item is under the first, usable and shown, with no shortcut. */
	item = keiui_menu_find(menu, 2U);
	expect("example: item 2 found", item != NULL, 1);
	if (item != NULL) {
		expect("example: parent", (long)item->parent, 1);
		expect("example: type", (long)item->type, KL_MENU_ITEM_NORMAL);
		expect("example: action", (long)item->action, 7);
		expect("example: label", strcmp(item->label, "New Tab"), 0);
		expect("example: enabled", (long)item->enabled, 1);
		expect("example: visible", (long)item->visible, 1);
		expect("example: checked", (long)item->checked, 0);
		expect("example: modifiers", (long)item->modifiers, 0);
		expect("example: keysym", (long)item->keysym, 0);
	}

	/* The root and an unknown ID name no item. */
	expect("example: root is no item", keiui_menu_find(menu, KL_MENU_ROOT) == NULL, 1);
	expect("example: unknown is no item", keiui_menu_find(menu, 3U) == NULL, 1);

	/* Removing the submenu removes what is under it. */
	expect("example: begin again", kl_menu_begin(menu), 0);
	expect("example: remove File", kl_menu_remove(menu, 1U), 0);
	expect("example: commit again", kl_menu_commit(menu), 0);
	expect("example: empty", (long)menu->count, 0);
	expect("example: two changes", (long)menu->changes, 2);

	kl_menu_destroy(menu);
}

/* begin twice, and commit and every change outside a transaction. */
static void
test_transaction(void)
{
	struct kl_menu *menu;

	/* A menu with a submenu and a checkbox, committed. */
	menu = start();
	expect("transaction: commit of a new menu", kl_menu_commit(menu), EINVAL);
	expect("transaction: begin", kl_menu_begin(menu), 0);
	expect("transaction: begin twice", kl_menu_begin(menu), EBUSY);
	expect("transaction: append submenu", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "View", 0U), 0);
	expect("transaction: append checkbox", kl_menu_append(menu, 2U, 1U, KL_MENU_ITEM_CHECKBOX, "Bar", 1U), 0);
	expect("transaction: commit", kl_menu_commit(menu), 0);
	expect("transaction: commit twice", kl_menu_commit(menu), EINVAL);

	/* Every change is refused outside a transaction and leaves the tree. */
	snapshot(menu);
	expect("outside: append", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("outside: insert", kl_menu_insert(menu, 3U, KL_MENU_ROOT, 1U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("outside: remove", kl_menu_remove(menu, 2U), EINVAL);
	expect("outside: set_label", kl_menu_set_label(menu, 2U, "x"), EINVAL);
	expect("outside: set_action", kl_menu_set_action(menu, 2U, 9U), EINVAL);
	expect("outside: set_enabled", kl_menu_set_enabled(menu, 2U, 0), EINVAL);
	expect("outside: set_visible", kl_menu_set_visible(menu, 2U, 0), EINVAL);
	expect("outside: set_checked", kl_menu_set_checked(menu, 2U, 1), EINVAL);
	expect("outside: set_role", kl_menu_set_role(menu, 2U, KL_MENU_ROLE_COPY), EINVAL);
	expect("outside: set_icon_name", kl_menu_set_icon_name(menu, 2U, "edit-copy"), EINVAL);
	expect("outside: set_shortcut", kl_menu_set_shortcut(menu, 2U, KL_MENU_CTRL, 'c'), EINVAL);
	expect_unchanged("outside: the tree", menu);
	expect("outside: no change counted", (long)menu->changes, 1);

	kl_menu_destroy(menu);
}

/* IDs, types, parents and the changes of an item that is not there. */
static void
test_arguments(void)
{
	struct kl_menu *menu;

	/* A submenu, an ordinary item, a checkbox and a separator. */
	menu = start();
	expect("arguments: begin", kl_menu_begin(menu), 0);
	expect("arguments: append 1", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "a", 0U), 0);
	expect("arguments: append 2", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "b", 0U), 0);
	expect("arguments: append 3", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_CHECKBOX, "c", 0U), 0);
	expect("arguments: append 4", kl_menu_append(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U), 0);
	snapshot(menu);

	/* ID 0, a type past the last, an ID in use. */
	expect("id 0", kl_menu_append(menu, 0U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("type 5", kl_menu_append(menu, 5U, KL_MENU_ROOT, 5U, "x", 0U), EINVAL);
	expect("id in use", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "x", 0U), EEXIST);
	expect("id in use under another parent", kl_menu_append(menu, 2U, 1U, KL_MENU_ITEM_NORMAL, "x", 0U), EEXIST);

	/* A parent that is not there, or is no submenu. */
	expect("no parent", kl_menu_append(menu, 5U, 99U, KL_MENU_ITEM_NORMAL, "x", 0U), ENOENT);
	expect("parent normal", kl_menu_append(menu, 5U, 2U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("parent checkbox", kl_menu_append(menu, 5U, 3U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("parent separator", kl_menu_append(menu, 5U, 4U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);

	/* Changing an item that is not there. */
	expect("missing: remove", kl_menu_remove(menu, 99U), ENOENT);
	expect("missing: set_label", kl_menu_set_label(menu, 99U, "x"), ENOENT);
	expect("missing: set_action", kl_menu_set_action(menu, 99U, 1U), ENOENT);
	expect("missing: set_enabled", kl_menu_set_enabled(menu, 99U, 0), ENOENT);
	expect("missing: set_visible", kl_menu_set_visible(menu, 99U, 0), ENOENT);
	expect("missing: set_checked", kl_menu_set_checked(menu, 99U, 1), ENOENT);
	expect("missing: set_role", kl_menu_set_role(menu, 99U, KL_MENU_ROLE_NONE), ENOENT);
	expect("missing: set_icon_name", kl_menu_set_icon_name(menu, 99U, ""), ENOENT);
	expect("missing: set_shortcut", kl_menu_set_shortcut(menu, 99U, 0U, 0U), ENOENT);
	expect("root: remove", kl_menu_remove(menu, KL_MENU_ROOT), ENOENT);
	expect_unchanged("arguments: the tree", menu);

	kl_menu_destroy(menu);
}

/* The sibling an item goes before. */
static void
test_before(void)
{
	struct kl_menu *menu;

	/* A submenu with a child, and an item beside the submenu. */
	menu = start();
	expect("before: begin", kl_menu_begin(menu), 0);
	expect("before: append 1", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "a", 0U), 0);
	expect("before: append 2", kl_menu_append(menu, 2U, 1U, KL_MENU_ITEM_NORMAL, "b", 0U), 0);
	expect("before: append 3", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "c", 0U), 0);
	snapshot(menu);

	/* One that is not there, and one under another parent. */
	expect("before: missing", kl_menu_insert(menu, 4U, KL_MENU_ROOT, 99U, KL_MENU_ITEM_NORMAL, "x", 0U), ENOENT);
	expect("before: another's child", kl_menu_insert(menu, 4U, KL_MENU_ROOT, 2U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect("before: top level under submenu", kl_menu_insert(menu, 4U, 1U, 3U, KL_MENU_ITEM_NORMAL, "x", 0U), EINVAL);
	expect_unchanged("before: the tree", menu);

	kl_menu_destroy(menu);
}

/* The checked state, the roles and the modifiers. */
static void
test_kinds(void)
{
	struct kl_menu *menu;

	/* One item of each kind. */
	menu = start();
	expect("kinds: begin", kl_menu_begin(menu), 0);
	expect("kinds: normal", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "a", 0U), 0);
	expect("kinds: separator", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_SEPARATOR, "", 0U), 0);
	expect("kinds: checkbox", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_CHECKBOX, "c", 0U), 0);
	expect("kinds: radio", kl_menu_append(menu, 4U, KL_MENU_ROOT, KL_MENU_ITEM_RADIO, "d", 0U), 0);
	expect("kinds: submenu", kl_menu_append(menu, 5U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "e", 0U), 0);
	snapshot(menu);

	/* Only a checkbox and a radio item have a checked state. */
	expect("checked: normal", kl_menu_set_checked(menu, 1U, 1), EINVAL);
	expect("checked: separator", kl_menu_set_checked(menu, 2U, 1), EINVAL);
	expect("checked: submenu", kl_menu_set_checked(menu, 5U, 0), EINVAL);
	expect_unchanged("checked: the tree", menu);
	expect("checked: checkbox", kl_menu_set_checked(menu, 3U, 1), 0);
	expect("checked: radio", kl_menu_set_checked(menu, 4U, 1), 0);
	expect("checked: checkbox state", (long)keiui_menu_find(menu, 3U)->checked, 1);
	expect("checked: radio state", (long)keiui_menu_find(menu, 4U)->checked, 1);

	/* The last role is taken, the next is not. */
	expect("role 19", kl_menu_set_role(menu, 1U, KL_MENU_ROLE_ZOOM_OUT), 0);
	expect("role 20", kl_menu_set_role(menu, 1U, 20U), EINVAL);

	/* The four modifiers together are taken, another bit is not. */
	expect("modifiers 15", kl_menu_set_shortcut(menu, 1U, 15U, 'a'), 0);
	expect("modifiers 16", kl_menu_set_shortcut(menu, 1U, 16U, 'b'), EINVAL);
	expect("modifiers kept", (long)keiui_menu_find(menu, 1U)->modifiers, 15);
	expect("keysym kept", (long)keiui_menu_find(menu, 1U)->keysym, 'a');

	kl_menu_destroy(menu);
}

/* A NULL label and a NULL icon name are empty strings. */
static void
test_label_none(void)
{
	struct kl_menu *menu;

	/* An item appended with no label, and one whose label is taken away. */
	menu = start();
	expect("none: begin", kl_menu_begin(menu), 0);
	expect("none: append NULL", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, NULL, 0U), 0);
	expect("none: append 2", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "two", 0U), 0);
	expect("none: label 1", (long)strlen(keiui_menu_find(menu, 1U)->label), 0);
	expect("none: set_label NULL", kl_menu_set_label(menu, 2U, NULL), 0);
	expect("none: label 2", (long)strlen(keiui_menu_find(menu, 2U)->label), 0);
	expect("none: icon NULL", kl_menu_set_icon_name(menu, 2U, NULL), 0);

	kl_menu_destroy(menu);
}

/* 1024 items are taken, the 1025th is not. */
static void
test_item_bound(void)
{
	struct kl_menu *menu;
	uint32_t id;
	int error;
	int refused;

	/* Fills the menu to its bound. */
	menu = start();
	expect("bound: begin", kl_menu_begin(menu), 0);
	refused = 0;
	for (id = 1U; id <= TEST_ITEMS; id++) {
		error = kl_menu_append(menu, id, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "item", 0U);
		if (error != 0)
			refused++;
	}
	expect("bound: 1024 taken", refused, 0);
	expect("bound: count", (long)menu->count, 1024);

	/* One more is too many. */
	expect("bound: 1025th", kl_menu_append(menu, 2000U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "item", 0U), E2BIG);
	expect("bound: count after", (long)menu->count, 1024);

	kl_menu_destroy(menu);
}

/* Eight levels are taken (the top level is 1), the ninth is not. */
static void
test_depth_bound(void)
{
	struct kl_menu *menu;
	uint32_t id;
	int error;
	int refused;

	/* A chain of submenus, item N at level N. */
	menu = start();
	expect("depth: begin", kl_menu_begin(menu), 0);
	refused = 0;
	for (id = 1U; id <= 8U; id++) {
		error = kl_menu_append(menu, id, id - 1U, KL_MENU_ITEM_SUBMENU, "level", 0U);
		if (error != 0)
			refused++;
	}
	expect("depth: 8 taken", refused, 0);

	/* A child of the eighth level would be at the ninth. */
	expect("depth: 9", kl_menu_append(menu, 9U, 8U, KL_MENU_ITEM_NORMAL, "deep", 0U), E2BIG);
	expect("depth: count", (long)menu->count, 8);

	kl_menu_destroy(menu);
}

/* Labels and icon names of 255 bytes are taken, of 256 are not. */
static void
test_text_bound(void)
{
	struct kl_menu *menu;
	char longest[256];
	char over[257];

	/* The two strings. */
	memset(longest, 'a', sizeof(longest) - 1U);
	longest[sizeof(longest) - 1U] = '\0';
	memset(over, 'b', sizeof(over) - 1U);
	over[sizeof(over) - 1U] = '\0';

	/* The label of a new item. */
	menu = start();
	expect("text: begin", kl_menu_begin(menu), 0);
	expect("text: append 255", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, longest, 0U), 0);
	expect("text: label kept", strcmp(keiui_menu_find(menu, 1U)->label, longest), 0);
	expect("text: append 256", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, over, 0U), E2BIG);
	expect("text: insert 256", kl_menu_insert(menu, 2U, KL_MENU_ROOT, 1U, KL_MENU_ITEM_NORMAL, over, 0U), E2BIG);
	expect("text: count", (long)menu->count, 1);

	/* A new label and an icon name. */
	expect("text: set_label 256", kl_menu_set_label(menu, 1U, over), E2BIG);
	expect("text: label after", strcmp(keiui_menu_find(menu, 1U)->label, longest), 0);
	expect("text: set_label 255", kl_menu_set_label(menu, 1U, longest), 0);
	expect("text: icon 255", kl_menu_set_icon_name(menu, 1U, longest), 0);
	expect("text: icon 256", kl_menu_set_icon_name(menu, 1U, over), E2BIG);

	kl_menu_destroy(menu);
}

/* Before 0 goes last among the parent's children; before a sibling goes just before it. */
static void
test_order(void)
{
	struct kl_menu *menu;

	/* Three top-level items, one a submenu with two children. */
	menu = start();
	expect("order: begin", kl_menu_begin(menu), 0);
	expect("order: 1", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "a", 0U), 0);
	expect("order: 2", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "b", 0U), 0);
	expect("order: 3", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "c", 0U), 0);
	expect("order: 21", kl_menu_append(menu, 21U, 2U, KL_MENU_ITEM_NORMAL, "d", 0U), 0);
	expect("order: 22", kl_menu_append(menu, 22U, 2U, KL_MENU_ITEM_NORMAL, "e", 0U), 0);
	expect_list("order: appended", menu, KL_MENU_ROOT, "1 2 3");
	expect_list("order: children", menu, 2U, "21 22");

	/* Before a sibling, at the front, and before 0. */
	expect("order: before 3", kl_menu_insert(menu, 4U, KL_MENU_ROOT, 3U, KL_MENU_ITEM_NORMAL, "f", 0U), 0);
	expect_list("order: after before 3", menu, KL_MENU_ROOT, "1 2 4 3");
	expect("order: before 1", kl_menu_insert(menu, 5U, KL_MENU_ROOT, 1U, KL_MENU_ITEM_NORMAL, "g", 0U), 0);
	expect_list("order: after before 1", menu, KL_MENU_ROOT, "5 1 2 4 3");
	expect("order: before 0", kl_menu_insert(menu, 6U, KL_MENU_ROOT, 0U, KL_MENU_ITEM_NORMAL, "h", 0U), 0);
	expect_list("order: after before 0", menu, KL_MENU_ROOT, "5 1 2 4 3 6");
	expect("order: before 22", kl_menu_insert(menu, 23U, 2U, 22U, KL_MENU_ITEM_NORMAL, "i", 0U), 0);
	expect_list("order: children after", menu, 2U, "21 23 22");

	/* The labels moved with their items. */
	expect("order: label of 3", strcmp(keiui_menu_find(menu, 3U)->label, "c"), 0);
	expect("order: label of 22", strcmp(keiui_menu_find(menu, 22U)->label, "e"), 0);

	kl_menu_destroy(menu);
}

/* Removing takes the whole subtree and keeps the order of what stays. */
static void
test_remove(void)
{
	struct kl_menu *menu;

	/* Two submenus, one inside the other, between two items. */
	menu = start();
	expect("remove: begin", kl_menu_begin(menu), 0);
	expect("remove: 1", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "a", 0U), 0);
	expect("remove: 2", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "b", 0U), 0);
	expect("remove: 3", kl_menu_append(menu, 3U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "c", 0U), 0);
	expect("remove: 4", kl_menu_append(menu, 4U, 2U, KL_MENU_ITEM_SUBMENU, "d", 0U), 0);
	expect("remove: 5", kl_menu_append(menu, 5U, 4U, KL_MENU_ITEM_NORMAL, "e", 0U), 0);
	expect("remove: 6", kl_menu_append(menu, 6U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "f", 0U), 0);
	expect("remove: 7", kl_menu_append(menu, 7U, 2U, KL_MENU_ITEM_NORMAL, "g", 0U), 0);

	/* The outer submenu goes with everything under it. */
	expect("remove: submenu", kl_menu_remove(menu, 2U), 0);
	expect("remove: count", (long)menu->count, 3);
	expect_list("remove: order", menu, KL_MENU_ROOT, "1 3 6");
	expect("remove: grandchild gone", keiui_menu_find(menu, 5U) == NULL, 1);
	expect("remove: again", kl_menu_remove(menu, 2U), ENOENT);

	/* A removed ID can be used again. */
	expect("remove: reuse", kl_menu_append(menu, 5U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "e", 0U), 0);
	expect_list("remove: reused", menu, KL_MENU_ROOT, "1 3 6 5");

	kl_menu_destroy(menu);
}

/* A commit counts one change when something changed, and none when the values were the same. */
static void
test_changes(void)
{
	struct kl_menu *menu;

	/* An empty transaction changes nothing. */
	menu = start();
	expect("changes: new", (long)menu->changes, 0);
	expect("changes: empty begin", kl_menu_begin(menu), 0);
	expect("changes: empty commit", kl_menu_commit(menu), 0);
	expect("changes: empty", (long)menu->changes, 0);

	/* Several additions in one transaction count once. */
	expect("changes: begin", kl_menu_begin(menu), 0);
	expect("changes: append 1", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_CHECKBOX, "a", 3U), 0);
	expect("changes: append 2", kl_menu_append(menu, 2U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "b", 4U), 0);
	expect("changes: commit", kl_menu_commit(menu), 0);
	expect("changes: once", (long)menu->changes, 1);
	expect("changes: closed", (long)menu->updating, 0);

	/* Saying the values the items have already changes nothing; so do the role and the icon, which are not kept. */
	expect("same: begin", kl_menu_begin(menu), 0);
	expect("same: label", kl_menu_set_label(menu, 1U, "a"), 0);
	expect("same: action", kl_menu_set_action(menu, 1U, 3U), 0);
	expect("same: enabled", kl_menu_set_enabled(menu, 1U, 7), 0);
	expect("same: visible", kl_menu_set_visible(menu, 1U, 1), 0);
	expect("same: checked", kl_menu_set_checked(menu, 1U, 0), 0);
	expect("same: shortcut", kl_menu_set_shortcut(menu, 1U, 0U, 0U), 0);
	expect("same: role", kl_menu_set_role(menu, 1U, KL_MENU_ROLE_COPY), 0);
	expect("same: icon", kl_menu_set_icon_name(menu, 1U, "edit-copy"), 0);
	expect("same: commit", kl_menu_commit(menu), 0);
	expect("same: no change", (long)menu->changes, 1);

	/* Each value changed alone counts. */
	expect("label: begin", kl_menu_begin(menu), 0);
	expect("label: set", kl_menu_set_label(menu, 1U, "A"), 0);
	expect("label: commit", kl_menu_commit(menu), 0);
	expect("label: change", (long)menu->changes, 2);
	expect("action: begin", kl_menu_begin(menu), 0);
	expect("action: set", kl_menu_set_action(menu, 1U, 30U), 0);
	expect("action: commit", kl_menu_commit(menu), 0);
	expect("action: change", (long)menu->changes, 3);
	expect("enabled: begin", kl_menu_begin(menu), 0);
	expect("enabled: set", kl_menu_set_enabled(menu, 1U, 0), 0);
	expect("enabled: commit", kl_menu_commit(menu), 0);
	expect("enabled: change", (long)menu->changes, 4);
	expect("visible: begin", kl_menu_begin(menu), 0);
	expect("visible: set", kl_menu_set_visible(menu, 1U, 0), 0);
	expect("visible: commit", kl_menu_commit(menu), 0);
	expect("visible: change", (long)menu->changes, 5);
	expect("checked: begin", kl_menu_begin(menu), 0);
	expect("checked: set", kl_menu_set_checked(menu, 1U, 5), 0);
	expect("checked: commit", kl_menu_commit(menu), 0);
	expect("checked: change", (long)menu->changes, 6);
	expect("keysym: begin", kl_menu_begin(menu), 0);
	expect("keysym: set", kl_menu_set_shortcut(menu, 1U, 0U, 0xffc8U), 0);
	expect("keysym: commit", kl_menu_commit(menu), 0);
	expect("keysym: change", (long)menu->changes, 7);
	expect("modifiers: begin", kl_menu_begin(menu), 0);
	expect("modifiers: set", kl_menu_set_shortcut(menu, 1U, KL_MENU_CTRL, 0xffc8U), 0);
	expect("modifiers: commit", kl_menu_commit(menu), 0);
	expect("modifiers: change", (long)menu->changes, 8);

	/* The values are the ones set; a true state is kept as 1. */
	expect("values: label", strcmp(keiui_menu_find(menu, 1U)->label, "A"), 0);
	expect("values: action", (long)keiui_menu_find(menu, 1U)->action, 30);
	expect("values: enabled", (long)keiui_menu_find(menu, 1U)->enabled, 0);
	expect("values: visible", (long)keiui_menu_find(menu, 1U)->visible, 0);
	expect("values: checked", (long)keiui_menu_find(menu, 1U)->checked, 1);
	expect("values: keysym", (long)keiui_menu_find(menu, 1U)->keysym, 0xffc8);
	expect("values: modifiers", (long)keiui_menu_find(menu, 1U)->modifiers, KL_MENU_CTRL);
	expect("values: other item", (long)keiui_menu_find(menu, 2U)->action, 4);

	/* Removing an item is a change. */
	expect("removal: begin", kl_menu_begin(menu), 0);
	expect("removal: remove", kl_menu_remove(menu, 2U), 0);
	expect("removal: commit", kl_menu_commit(menu), 0);
	expect("removal: change", (long)menu->changes, 9);

	/* A refused call changes nothing. */
	expect("refused: begin", kl_menu_begin(menu), 0);
	expect("refused: append", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "x", 0U), EEXIST);
	expect("refused: commit", kl_menu_commit(menu), 0);
	expect("refused: no change", (long)menu->changes, 9);

	kl_menu_destroy(menu);
}

/* Out of memory: ENOMEM, and the tree as it was. */
static void
test_memory(void)
{
	struct kl_menu *menu;
	struct kl_menu *none;
	uint32_t id;
	unsigned capacity;
	int error;

	/* No menu can be made. */
	out_of_memory = 1;
	errno = 0;
	none = kl_menu_create(NULL);
	error = errno;
	out_of_memory = 0;
	expect("memory: create", none == NULL, 1);
	expect("memory: create errno", error, ENOMEM);

	/* The first item of a menu cannot be added. */
	menu = start();
	expect("memory: begin", kl_menu_begin(menu), 0);
	snapshot(menu);
	out_of_memory = 1;
	error = kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "a", 0U);
	out_of_memory = 0;
	expect("memory: first item", error, ENOMEM);
	expect_unchanged("memory: after the first item", menu);

	/* Items are added until the room is used up, then one more that needs room. */
	expect("memory: submenu", kl_menu_append(menu, 1U, KL_MENU_ROOT, KL_MENU_ITEM_SUBMENU, "a", 0U), 0);
	capacity = menu->capacity;
	for (id = 2U; id <= capacity; id++) {
		error = kl_menu_append(menu, id, 1U, KL_MENU_ITEM_NORMAL, "b", 0U);
		expect("memory: filling", error, 0);
	}
	expect("memory: full", (long)menu->count, (long)capacity);
	expect("memory: commit", kl_menu_commit(menu), 0);
	expect("memory: begin again", kl_menu_begin(menu), 0);
	snapshot(menu);
	out_of_memory = 1;
	error = kl_menu_insert(menu, 500U, KL_MENU_ROOT, 1U, KL_MENU_ITEM_NORMAL, "c", 0U);
	out_of_memory = 0;
	expect("memory: growth", error, ENOMEM);
	expect_unchanged("memory: after the growth", menu);

	/* Removing needs memory too. */
	out_of_memory = 1;
	error = kl_menu_remove(menu, 1U);
	out_of_memory = 0;
	expect("memory: remove", error, ENOMEM);
	expect_unchanged("memory: after the removal", menu);

	/* With memory again the same calls work. */
	expect("memory: insert again", kl_menu_insert(menu, 500U, KL_MENU_ROOT, 1U, KL_MENU_ITEM_NORMAL, "c", 0U), 0);
	expect("memory: remove again", kl_menu_remove(menu, 1U), 0);
	expect("memory: left", (long)menu->count, 1);

	kl_menu_destroy(menu);
}

/* Makes an empty menu, and stops the test when there is none. */
static struct kl_menu *
start(void)
{
	struct kl_menu *menu;

	/* The layer's menus need no service. */
	menu = kl_menu_create(NULL);
	if (menu == NULL) {
		printf("kl_menu_create: NULL (errno %d)\nFAIL\n", errno);
		exit(1);
	}

	/* Succeeded: an empty menu. */
	return menu;
}

/* Adds an item inside an open transaction; its action is its ID. */
static void
add(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	unsigned type,
	const char *label)
{
	int error;

	/* Every item of the scenes is accepted. */
	error = kl_menu_append(menu, id, parent, type, label, id);
	if (error == 0)
		return;

	/* Says which item was refused. */
	printf("FAIL add %u: %d\n", (unsigned)id, error);
	failures++;
}

/* Measures a text as 8 units a byte. */
static int
measure(
	void *context,
	const char *text)
{
	size_t length;

	(void)context;

	/* Succeeded: the width. */
	length = strlen(text);
	return (int)length * TEST_BYTE;
}

/* Counts a popup that is not of the size wanted. */
static void
expect_size(
	const char *what,
	const struct kl_menu *menu,
	uint32_t parent,
	int wanted_width,
	int wanted_height)
{
	int width;
	int height;

	/* The size the layout gives. */
	keiui_menu_size(menu, parent, measure, NULL, &width, &height);
	expect(what, width, wanted_width);
	expect(what, height, wanted_height);
}

/* Counts a shortcut that is not written as wanted. */
static void
expect_text(
	const char *what,
	unsigned modifiers,
	uint32_t keysym,
	const char *wanted)
{
	struct menu_item item;
	char text[32];
	int difference;

	/* An item with the shortcut. */
	memset(&item, 0, sizeof(item));
	item.modifiers = modifiers;
	item.keysym = keysym;

	/* Its text. */
	memset(text, 'x', sizeof(text));
	keiui_menu_shortcut_text(&item, text, sizeof(text));
	difference = strcmp(text, wanted);
	if (difference == 0)
		return;

	/* Says which text failed, and what it was. */
	printf("FAIL %s: \"%s\", wanted \"%s\"\n", what, text, wanted);
	failures++;
}

/* Counts a key event that does not give the keysym and the modifiers wanted. */
static void
expect_key(
	const char *what,
	uint32_t code,
	const char *text,
	unsigned modifiers,
	uint32_t wanted_keysym,
	unsigned wanted_modifiers)
{
	uint32_t keysym;

	/* The event's key, its modifiers changed in place. */
	keysym = keiui_menu_event_keysym(code, text, &modifiers);
	expect(what, (long)keysym, (long)wanted_keysym);
	expect(what, (long)modifiers, (long)wanted_modifiers);
}

/* Counts a shortcut that does not choose the item wanted (0 for none). */
static void
expect_chosen(
	const char *what,
	const struct kl_menu *menu,
	uint32_t keysym,
	unsigned modifiers,
	uint32_t wanted)
{
	const struct menu_item *item;
	uint32_t id;

	/* The chosen item's ID. */
	item = keiui_menu_shortcut(menu, keysym, modifiers);
	id = 0U;
	if (item != NULL)
		id = item->id;

	/* The item the rule asks for. */
	expect(what, (long)id, (long)wanted);
}

/* Counts a value that is not the one wanted. */
static void
expect(
	const char *what,
	long got,
	long wanted)
{
	/* The value the rule asks for. */
	if (got == wanted)
		return;

	/* Says which rule failed, and with what. */
	printf("FAIL %s: %ld, wanted %ld\n", what, got, wanted);
	failures++;
}

/* Counts a parent's children that are not the IDs wanted, in that order. */
static void
expect_list(
	const char *what,
	const struct kl_menu *menu,
	uint32_t parent,
	const char *wanted)
{
	char got[TEST_LIST];
	size_t used;
	unsigned index;
	int written;
	int difference;

	/* Writes the IDs of the parent's children in the array's order. */
	got[0] = '\0';
	used = 0U;
	for (index = 0U; index < menu->count; index++) {
		/* Another parent's child. */
		if (menu->items[index].parent != parent)
			continue;

		/* The ID, after a space when it is not the first. */
		written = snprintf(got + used, sizeof(got) - used, "%s%u", used == 0U ? "" : " ", (unsigned)menu->items[index].id);
		used += (size_t)written;
	}

	/* The order the rule asks for. */
	difference = strcmp(got, wanted);
	if (difference == 0)
		return;

	/* Says which order failed, and what it was. */
	printf("FAIL %s: \"%s\", wanted \"%s\"\n", what, got, wanted);
	failures++;
}

/* Keeps a copy of a menu's tree, to compare after a refused call. */
static void
snapshot(
	const struct kl_menu *menu)
{
	/* The items, their count and the transaction's mark. */
	saved_count = menu->count;
	saved_touched = menu->touched;
	if (menu->count != 0U)
		memcpy(saved_items, menu->items, menu->count * sizeof(saved_items[0]));
}

/* Counts a tree that is not the one the snapshot kept. */
static void
expect_unchanged(
	const char *what,
	const struct kl_menu *menu)
{
	int difference;

	/* The same count and mark. */
	expect(what, (long)menu->count, (long)saved_count);
	expect(what, (long)menu->touched, (long)saved_touched);
	if (menu->count != saved_count || menu->count == 0U)
		return;

	/* The same items, byte for byte. */
	difference = memcmp(saved_items, menu->items, menu->count * sizeof(saved_items[0]));
	expect(what, difference, 0);
}
