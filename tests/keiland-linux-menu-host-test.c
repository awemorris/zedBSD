/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The menus' trees of the layer for a plain Wayland compositor
 * (apps/libkeiland/linux/menu-model.c): the transaction, the refusals of each
 * call with its errno value, the bounds, the order of the items, what counts
 * as a change of the tree, and running out of memory.
 *
 * The test is linked with --wrap=calloc and --wrap=realloc, so that it can
 * make the next allocation fail.
 *
 *   keiland-linux-menu-host-test
 */

#include <keiland/keiland.h>

#include "apps/libkeiland/linux/menu-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most items of one menu, and the most items a snapshot keeps. */
#define TEST_ITEMS		1024U

/* The most bytes of a list of a parent's children, written as "1 2 3". */
#define TEST_LIST		256U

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
static struct kl_menu *start(void);
static void expect(const char *what, long got, long wanted);
static void expect_list(const char *what, const struct kl_menu *menu, uint32_t parent, const char *wanted);
static void snapshot(const struct kl_menu *menu);
static void expect_unchanged(const char *what, const struct kl_menu *menu);

/* The failures counted. */
static int failures;

/* Set while the allocations are to fail. */
static int out_of_memory;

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

	/* Destroying no menu does nothing. */
	kl_menu_destroy(NULL);

	/* Any failure makes the run fail. */
	if (failures != 0) {
		printf("%d failures\nFAIL\n", failures);
		return 1;
	}

	/* Succeeded: every rule held. */
	printf("PASS\n");
	return 0;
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
