/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The photos selected in Photos' grid: a flag for each photo of the library
 * (view->picked, as many as the thumbnails) and how many are set.  The
 * photo the keys act on (view->chosen) and where a range starts
 * (view->anchor) go with them.  Nothing here draws or reads the library;
 * the view gives the list it shows as indices into the library's photos.
 */

#include "app.h"

#include <string.h>

static void pick_clear(struct ph_view *view);
static void pick_set(struct ph_view *view, size_t photo);

/* Chooses one photo only, a range starting at it (-1 chooses none). */
void
ph_pick_only(
	struct ph_view *view,
	long photo)
{
	/* The others are taken away and the finger's picking ends. */
	pick_clear(view);
	view->picking = 0;

	/* A photo the library no longer has chooses none. */
	if (photo < 0 || (size_t)photo >= view->thumb_count) {
		view->chosen = -1;
		view->anchor = -1;
		return;
	}

	pick_set(view, (size_t)photo);
	view->chosen = photo;
	view->anchor = photo;
}

/* Adds a photo to the selection or takes it away (Ctrl+click); the keys and a range start at it. */
void
ph_pick_toggle(
	struct ph_view *view,
	long photo)
{
	/* A photo the library has not changes nothing. */
	if (photo < 0 || (size_t)photo >= view->thumb_count || view->picked == NULL)
		return;

	/* The flag is turned over and counted. */
	if (view->picked[photo] != 0) {
		view->picked[photo] = 0;
		view->picked_count--;
	} else {
		pick_set(view, (size_t)photo);
	}

	view->chosen = photo;
	view->anchor = photo;

	/* The finger's picking ends when nothing is left. */
	if (view->picked_count == 0U)
		view->picking = 0;
}

/*
 * Picks the photos of the list from the anchor to a photo (Shift+click);
 * the anchor stays.  An anchor the list does not show picks the photo only.
 */
void
ph_pick_range(
	struct ph_view *view,
	const size_t *indices,
	size_t count,
	long photo)
{
	size_t anchor_place;
	size_t photo_place;
	size_t first;
	size_t last;
	size_t place;

	/* Finds the two ends in the list's order. */
	anchor_place = count;
	photo_place = count;
	for (place = 0U; place < count; place++) {
		if (view->anchor >= 0 && indices[place] == (size_t)view->anchor)
			anchor_place = place;

		if (photo >= 0 && indices[place] == (size_t)photo)
			photo_place = place;
	}

	if (anchor_place == count || photo_place == count) {
		ph_pick_only(view, photo);
		return;
	}

	first = anchor_place < photo_place ? anchor_place : photo_place;
	last = anchor_place < photo_place ? photo_place : anchor_place;

	/* The range replaces what was picked. */
	pick_clear(view);
	for (place = first; place <= last; place++)
		pick_set(view, indices[place]);
	view->chosen = photo;
}

/* Picks every photo of the list shown (Ctrl+A). */
void
ph_pick_all(
	struct ph_view *view,
	const size_t *indices,
	size_t count)
{
	size_t place;

	pick_clear(view);
	for (place = 0U; place < count; place++)
		pick_set(view, indices[place]);

	/* The keys act on the first photo when they had none. */
	if (view->chosen < 0 && count != 0U)
		view->chosen = (long)indices[0];

	if (view->anchor < 0)
		view->anchor = view->chosen;
}

/* Takes every photo out of the selection; the range's start and the finger's picking go with it. */
void
ph_pick_none(
	struct ph_view *view)
{
	pick_clear(view);
	view->anchor = -1;
	view->picking = 0;
}

/* Clears every flag. */
static void
pick_clear(
	struct ph_view *view)
{
	if (view->picked != NULL && view->thumb_count != 0U)
		memset(view->picked, 0, view->thumb_count);
	view->picked_count = 0U;
}

/* Sets a photo's flag, counting it once. */
static void
pick_set(
	struct ph_view *view,
	size_t photo)
{
	if (view->picked == NULL || photo >= view->thumb_count)
		return;

	if (view->picked[photo] != 0)
		return;

	view->picked[photo] = 1;
	view->picked_count++;
}
