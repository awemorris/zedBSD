/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The left panel of the library's window (see library-view.h): "History",
 * "Bookmarks", and below it the folders of the bookmarks, each moved right by
 * its depth.  The panel scrolls when the folders do not fit; choosing a row
 * shows it in the right panel.
 */

#include "shell/library-view.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room inside the panel, how far one depth moves right, and the fixed rows before the folders. */
#define SIDE_PADDING		8
#define SIDE_INDENT		16
#define SIDE_FIXED		2

static void side_list(const struct kl_rect *panel, struct kl_rect *list);
static void side_add_folders(struct library_view *view, const size_t *candidates, size_t count, uint32_t parent, unsigned depth);
static void side_row(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *list, int place_row, uint32_t index, enum kl_icon icon, const char *label, int depth, int place);

/*
 * Puts the folders in the order the panel lists them: each folder followed by
 * the folders in it.
 */
int
library_side_build(
	struct library_view *view)
{
	const struct bookmark_list *bookmarks;
	size_t *candidates;
	size_t *folders;
	uint8_t *depths;
	size_t count;
	size_t i;

	/* The old order goes. */
	free(view->folders);
	free(view->folder_depths);
	view->folders = NULL;
	view->folder_depths = NULL;
	view->folder_count = 0U;
	bookmarks = view->bookmarks;
	if (bookmarks == NULL || bookmarks->count == 0U)
		return 0;

	/* The folders alone, which the order is made of. */
	candidates = malloc(bookmarks->count * sizeof(*candidates));
	if (candidates == NULL)
		return ENOMEM;

	/* Takes the folders, not the pages. */
	count = 0U;
	for (i = 0U; i < bookmarks->count; i++) {
		if (bookmarks->items[i].url == NULL) {
			candidates[count] = i;
			count++;
		}
	}

	/* No folder leaves only the fixed rows. */
	if (count == 0U) {
		free(candidates);
		return 0;
	}

	/* Room for every folder. */
	folders = malloc(count * sizeof(*folders));
	depths = malloc(count * sizeof(*depths));
	if (folders == NULL || depths == NULL) {
		free(folders);
		free(depths);
		free(candidates);
		return ENOMEM;
	}

	/* The view owns the folders and their depths. */
	view->folders = folders;
	view->folder_depths = depths;

	/* From the root down. */
	side_add_folders(view, candidates, count, BOOKMARK_ROOT, 1U);
	free(candidates);

	/* Succeeded: the panel can list them. */
	return 0;
}

/*
 * Draws the panel: the two fixed rows and the folders, scrolled, the one
 * shown marked.
 */
void
library_side_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel)
{
	const struct bookmark *folder;
	struct kl_rect list;
	double total;
	size_t i;

	/* The rows' place inside the panel. */
	side_list(panel, &list);
	if (list.width <= 0 || list.height <= 0)
		return;

	/* What does not fit is scrolled. */
	total = (double)(SIDE_FIXED + view->folder_count) * (double)style->theme->row_height;
	kl_scroll_set_size(&view->side_scroll, (double)list.width, total, (double)list.width, (double)list.height);
	kl_ui_scroll_region(ui, LIBRARY_ID_SIDE_SCROLL, &list, &view->side_scroll);
	kl_canvas_clip_push(style->canvas, &list);

	/* The history, the bookmarks, then each folder moved right by its depth. */
	side_row(view, ui, style, &list, 0, 0U, KL_ICON_RECENTS, kl_tr("History"), 0, LIBRARY_PLACE_HISTORY);
	side_row(view, ui, style, &list, 1, 1U, KL_ICON_FOLDER_LINE, kl_tr("Bookmarks"), 0, BOOKMARK_ROOT);
	for (i = 0U; i < view->folder_count; i++) {
		folder = &view->bookmarks->items[view->folders[i]];
		side_row(view, ui, style, &list, SIDE_FIXED + (int)i, SIDE_FIXED + (uint32_t)i, KL_ICON_FOLDER_LINE, folder->title, view->folder_depths[i], (int)folder->id);
	}

	/* Nothing draws outside the panel after this. */
	kl_canvas_clip_pop(style->canvas);
}

/*
 * Tells whether a point of the panel is on the bookmarks' root or on a folder,
 * and gives which (0 the root).
 */
int
library_side_row_at(
	const struct library_view *view,
	const struct kl_style *style,
	const struct kl_rect *panel,
	int x,
	int y,
	uint32_t *folder)
{
	struct kl_rect list;
	long row;

	/* The point has to be among the rows. */
	side_list(panel, &list);
	if (x < list.x || x >= list.x + list.width)
		return 0;

	/* A point outside the list is on no row. */
	if (y < list.y || y >= list.y + list.height)
		return 0;

	/* The row the scroll has under it: after "History" the root, then the folders. */
	row = (long)(y - list.y + (int)view->side_scroll.y) / (long)style->theme->row_height;
	if (row == 1L) {
		*folder = BOOKMARK_ROOT;
		return 1;
	}

	/* A point past the last folder is on no row. */
	if (row < SIDE_FIXED || (size_t)(row - SIDE_FIXED) >= view->folder_count)
		return 0;

	/* The folder of the row. */
	*folder = view->bookmarks->items[view->folders[row - SIDE_FIXED]].id;

	/* Succeeded: a folder. */
	return 1;
}

/* Places the rows inside the panel. */
static void
side_list(
	const struct kl_rect *panel,
	struct kl_rect *list)
{
	list->x = panel->x + SIDE_PADDING;
	list->y = panel->y + SIDE_PADDING;
	list->width = panel->width - 2 * SIDE_PADDING;
	list->height = panel->height - 2 * SIDE_PADDING;
}

/* Adds the folders of one folder, each with the folders in it after it. */
static void
side_add_folders(
	struct library_view *view,
	const size_t *candidates,
	size_t count,
	uint32_t parent,
	unsigned depth)
{
	const struct bookmark *folder;
	size_t i;

	/* The tree is never deeper than the bookmarks allow. */
	if (depth > BOOKMARK_DEEPEST)
		return;

	/* Takes the folders under this one, each with those under it. */
	for (i = 0U; i < count; i++) {
		folder = &view->bookmarks->items[candidates[i]];
		if (folder->parent != parent)
			continue;

		/* Keeps the folder and how deep it is. */
		view->folders[view->folder_count] = candidates[i];
		view->folder_depths[view->folder_count] = (uint8_t)depth;
		view->folder_count++;
		side_add_folders(view, candidates, count, folder->id, depth + 1U);
	}
}

/* Draws one row of the panel when it shows, and goes there when it is chosen. */
static void
side_row(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *list,
	int place_row,
	uint32_t index,
	enum kl_icon icon,
	const char *label,
	int depth,
	int place)
{
	struct kl_rect item;
	int indent;
	int current;
	int pressed;

	/* One out of the panel is not drawn. */
	item.y = list->y + place_row * style->theme->row_height - (int)view->side_scroll.y;
	item.height = style->theme->row_height;
	if (item.y + item.height < list->y || item.y > list->y + list->height)
		return;

	/* A deep folder stays at least half as wide as the panel. */
	indent = depth * SIDE_INDENT;
	if (indent > list->width / 2)
		indent = list->width / 2;

	/* The row is inset by its depth. */
	item.x = list->x + indent;
	item.width = list->width - indent;

	/* The row, marked when it is what shows. */
	current = 0;
	if (view->place == place)
		current = 1;

	/* Draws the row and goes to its place when pressed. */
	pressed = kl_sidebar_item(ui, style, LIBRARY_ID_SIDE, index, &item, icon, label, current);
	if (pressed)
		library_view_go(view, place);
}
