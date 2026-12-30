/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Photos' selection of several photos (pick.c): choosing one, Ctrl+click's
 * toggle, Shift+click's range from the anchor, every photo of the list, and
 * none.  Only pick.c is linked; the view is filled by hand.
 *
 *   sh tests/photos-pick-host-test.sh [OUTDIR]
 *
 * The last line is `photos-pick-host-test: PASS` or FAIL.
 */

#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The library's photos the view has a flag for. */
#define TEST_PHOTOS	10U

/* The checks that failed. */
static unsigned test_failures;

static void test_expect(const char *name, int truth);
static void test_marks(const struct ph_view *view, const char *name, const char *expected);
static void test_only(struct ph_view *view);
static void test_toggle(struct ph_view *view);
static void test_range(struct ph_view *view);
static void test_all_none(struct ph_view *view);

/* Records a check that is not true. */
static void
test_expect(
	const char *name,
	int truth)
{
	if (truth)
		return;

	printf("FAIL %s\n", name);
	test_failures++;
}

/* Checks the flags, one character a photo ('1' picked), and the count. */
static void
test_marks(
	const struct ph_view *view,
	const char *name,
	const char *expected)
{
	char found[TEST_PHOTOS + 1U];
	size_t count;
	size_t photo;

	/* Writes the flags as text and counts them. */
	count = 0U;
	for (photo = 0U; photo < TEST_PHOTOS; photo++) {
		found[photo] = view->picked[photo] != 0 ? '1' : '0';
		count += view->picked[photo] != 0 ? 1U : 0U;
	}
	found[TEST_PHOTOS] = '\0';

	if (strcmp(found, expected) == 0 && view->picked_count == count)
		return;

	printf("FAIL %s: picked %s (count %lu), expected %s\n",
	    name, found, (unsigned long)view->picked_count, expected);
	test_failures++;
}

/* A click chooses one photo only and sets the anchor. */
static void
test_only(
	struct ph_view *view)
{
	ph_pick_only(view, 3);
	test_marks(view, "only: one photo", "0001000000");
	test_expect("only: anchor", view->anchor == 3);

	ph_pick_only(view, 5);
	test_marks(view, "only: another replaces it", "0000010000");
	test_expect("only: anchor moves", view->anchor == 5);

	ph_pick_only(view, -1);
	test_marks(view, "only: none", "0000000000");
	test_expect("only: none chooses none", view->chosen == -1 && view->anchor == -1);
}

/* Ctrl+click adds or takes away and keeps the anchor on the photo. */
static void
test_toggle(
	struct ph_view *view)
{
	ph_pick_only(view, 1);
	ph_pick_toggle(view, 6);
	test_marks(view, "toggle: adds", "0100001000");
	test_expect("toggle: anchor", view->anchor == 6);

	ph_pick_toggle(view, 1);
	test_marks(view, "toggle: takes away", "0000001000");
	test_expect("toggle: anchor of the one taken", view->anchor == 1);
	test_expect("toggle: the keys stay on it", view->chosen == 1);

	/* Picking with a finger ends when the last photo is taken away. */
	view->picking = 1;
	ph_pick_toggle(view, 6);
	test_marks(view, "toggle: the last one", "0000000000");
	test_expect("toggle: picking ends at none", view->picking == 0);
}

/* Shift+click picks from the anchor in the list's order, not the library's. */
static void
test_range(
	struct ph_view *view)
{
	/* The list shows seven of the library's photos in its own order. */
	static const size_t indices[] = { 9U, 8U, 2U, 5U, 0U, 7U, 3U };

	/* Forward from the anchor. */
	ph_pick_only(view, 8);
	ph_pick_range(view, indices, sizeof(indices) / sizeof(indices[0]), 0);
	test_marks(view, "range: forward", "1010010010");
	test_expect("range: forward keeps the anchor", view->anchor == 8);
	test_expect("range: the keys go to its end", view->chosen == 0);

	/* Backward from the same anchor replaces the range. */
	ph_pick_range(view, indices, sizeof(indices) / sizeof(indices[0]), 9);
	test_marks(view, "range: backward", "0000000011");

	/* A range also replaces photos picked apart from it. */
	ph_pick_only(view, 5);
	ph_pick_toggle(view, 9);
	ph_pick_range(view, indices, sizeof(indices) / sizeof(indices[0]), 3);
	test_marks(view, "range: from the toggled anchor", "1011010111");

	/* An anchor that is not listed picks the photo only. */
	ph_pick_only(view, 4);
	ph_pick_range(view, indices, sizeof(indices) / sizeof(indices[0]), 7);
	test_marks(view, "range: anchor not listed", "0000000100");
	test_expect("range: the photo becomes the anchor", view->anchor == 7);

	/* No anchor picks the photo only. */
	ph_pick_none(view);
	ph_pick_range(view, indices, sizeof(indices) / sizeof(indices[0]), 2);
	test_marks(view, "range: no anchor", "0010000000");
}

/* Ctrl+A picks what the list shows; a click in the empty part picks none. */
static void
test_all_none(
	struct ph_view *view)
{
	static const size_t indices[] = { 1U, 4U, 6U };

	ph_pick_only(view, 9);
	ph_pick_all(view, indices, sizeof(indices) / sizeof(indices[0]));
	test_marks(view, "all: the list", "0100101000");

	view->picking = 1;
	ph_pick_none(view);
	test_marks(view, "none", "0000000000");
	test_expect("none: no anchor", view->anchor == -1);
	test_expect("none: picking ends", view->picking == 0);
}

/* Runs the checks on a view of ten photos. */
int
main(void)
{
	struct ph_view view;

	/* A view holding only what the selection needs. */
	memset(&view, 0, sizeof(view));
	view.thumb_count = TEST_PHOTOS;
	view.chosen = -1;
	view.anchor = -1;
	view.picked = calloc(TEST_PHOTOS, 1U);
	if (view.picked == NULL)
		return 1;

	test_only(&view);
	test_toggle(&view);
	test_range(&view);
	test_all_none(&view);

	free(view.picked);

	if (test_failures != 0U) {
		printf("photos-pick-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("photos-pick-host-test: PASS\n");
	return 0;
}
