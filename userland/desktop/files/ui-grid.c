/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The content panel of files: the place's title and its items as
 * a grid of icons.
 *
 * Only the rows in sight are drawn.  A folder's item count, shown under
 * its icon, is counted the first time the folder is drawn and kept with
 * the entry.
 */

#include "files.h"
#include "mounts.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The panel's padding, and the height of its title row. */
#define GRID_PADDING		16
#define GRID_TITLE_HEIGHT	58

/* One cell of the grid, and the icon in it. */
#define GRID_CELL_WIDTH		112
#define GRID_CELL_HEIGHT	132
#define GRID_ICON		64

/* The text sizes of the panel. */
#define GRID_TEXT_TITLE		20U
#define GRID_TEXT_COUNT		13U
#define GRID_TEXT_NAME		13U
#define GRID_TEXT_DETAIL	11U

/* libkeiland's field of a changed name: its text's size, and its two sides with room for the caret. */
#define GRID_TEXT_FIELD		14U
#define GRID_FIELD_SIDES	28

/* The panel's corner radius. */
#define GRID_RADIUS		16.0f

/* The faint mark over an empty place's words, in units a side. */
#define GRID_MARK		72

static void grid_panel(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
static void grid_title(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
static void grid_show_cursor(struct fm_app *app);
static void grid_items(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner);
static void grid_field(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner, const struct kl_rect *slot);
static void grid_cell(struct fm_app *app, struct kl_canvas *canvas, struct fm_entry *entry, int index, const struct kl_rect *slot);
static void grid_message(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner, const char *message, const char *hint);
static void grid_band(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner);
static void grid_status(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
static int grid_trash_buttons(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
static int grid_scope_chips(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
static int grid_button(struct fm_app *app, struct kl_canvas *canvas, int right, int y, const char *label, int index, int enabled);
static void grid_thumbnail(struct kl_canvas *canvas, const struct kl_image *thumb, float x, float y, float size);
static int grid_unanswered(const struct fm_tab *tab);

/*
 * Draws the content panel for the place the tab shows.
 */
void
fm_grid_draw(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	struct kl_rect inner;
	struct fm_tab *tab;
	char message[512];
	uint64_t waited;
	int unanswered;

	/* The panel. */
	grid_panel(app, canvas, area);
	tab = fm_ui_tab(app);

	/* Today, the dashboard, fills the panel itself. */
	if (tab->history[tab->history_index].location.kind == FM_LOCATION_TODAY) {
		inner.x = area->x + GRID_PADDING;
		inner.y = area->y + GRID_PADDING;
		inner.width = area->width - 2 * GRID_PADDING;
		inner.height = area->height - 2 * GRID_PADDING;
		app->layout.items = inner;
		fm_ui_hit(app, area, FM_HIT_CONTENT, 0);
		fm_home_draw(app, canvas, &inner);
		grid_status(app, canvas, area);
		return;
	}


	/* The whole panel's ground can be clicked (a rubber band starts there); what is drawn on it comes after. */
	fm_ui_hit(app, area, FM_HIT_CONTENT, 0);
	grid_title(app, canvas, area);

	/* The items' part of the panel, under the title. */
	inner.x = area->x + GRID_PADDING;
	inner.y = area->y + GRID_TITLE_HEIGHT;
	inner.width = area->width - 2 * GRID_PADDING;
	inner.height = area->height - GRID_TITLE_HEIGHT - 4;
	app->layout.content_height = 0;
	app->layout.items = inner;

	/* A folder none of whose names came yet shows nothing for a moment, then says that it is loading, and later that it still waits. */
	if (tab->listed == 0 && tab->named == 0 && tab->reading != NULL) {
		waited = fm_ui_waited(app);
		if (waited >= FM_WAITING_MS) {
			grid_message(app, canvas, &inner, kl_tr("Loading\xe2\x80\xa6"), kl_tr("Still waiting for an answer."));
		} else if (waited >= FM_LOADING_MS) {
			grid_message(app, canvas, &inner, kl_tr("Loading\xe2\x80\xa6"), NULL);
		}
		return;
	}

	/* A folder that could not be read says so, and a mount whose server does not answer says that. */
	if (tab->listing.error != 0) {
		snprintf(message, sizeof(message), "%s", kl_tr("This folder can't be opened."));
		unanswered = grid_unanswered(tab);
		if (unanswered != 0)
			snprintf(message, sizeof(message), "%s", kl_tr("The server doesn't answer."));
		grid_message(app, canvas, &inner, message, NULL);
		return;
	}

	/* Empty Recents while the list is stopped says why, and where to start it. */
	if (tab->listing.count == 0 &&
	    tab->history[tab->history_index].location.kind == FM_LOCATION_RECENTS &&
	    app->recents_off) {
		grid_message(app, canvas, &inner, kl_tr("Recent items are not kept"), kl_tr("Turn on Keep recent items in Settings > Storage."));
		return;
	}

	/* An empty place says so too. */
	if (tab->listing.count == 0) {
		grid_message(app, canvas, &inner, kl_tr("Nothing here"), NULL);
		return;
	}

	/* The items, as a list or a grid, and the rubber band over them. */
	kl_canvas_clip_push(canvas, &inner);
	if (app->view == FM_VIEW_LIST) {
		grid_show_cursor(app);
		fm_list_draw(app, canvas, &inner);
	} else {
		grid_items(app, canvas, &inner);
	}

	/* The rubber band over the items. */
	grid_band(app, canvas, &inner);
	kl_canvas_clip_pop(canvas);

	/* The status pill, when there is something to say. */
	grid_status(app, canvas, area);
}

/*
 * Reports where an item is drawn in the last frame's layout (scroll
 * included), for the keyboard and the rubber band.
 */
void
fm_view_item_rect(
	struct fm_app *app,
	int index,
	struct kl_rect *rect)
{
	struct fm_tab *tab;
	int columns;

	/* The list: one row an item under the header. */
	tab = fm_ui_tab(app);
	if (app->view == FM_VIEW_LIST) {
		rect->x = app->layout.items.x;
		rect->y = app->layout.items.y + FM_LIST_HEADER + index * FM_LIST_ROW - tab->scroll;
		rect->width = app->layout.items.width;
		rect->height = FM_LIST_ROW;
		return;
	}

	/* The grid: the cell of its row and column. */
	columns = app->layout.columns;
	if (columns < 1)
		columns = 1;
	rect->x = app->layout.grid_left + (index % columns) * GRID_CELL_WIDTH + 4;
	rect->y = app->layout.items.y + (index / columns) * GRID_CELL_HEIGHT - tab->scroll + 2;
	rect->width = GRID_CELL_WIDTH - 8;
	rect->height = GRID_CELL_HEIGHT - 4;
}

/*
 * Draws an entry's icon in a square box: a folder, a picture's thumbnail
 * once it is made, or a page of its kind's color.
 */
void
fm_grid_entry_icon(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct fm_entry *entry,
	float x,
	float y,
	float size)
{
	const struct kl_image *thumb;
	char label[8];
	float corner[6];
	float fold;
	float page_x;
	float page_y;
	float page_w;
	float page_h;
	float stroke;
	int kind;

	/* A folder is blue. */
	if (entry->folder != 0) {
		kl_icon_folder(canvas, x, y, size, FM_COLOR_FOLDER);
		return;
	}

	/* A web link is a white page with a folded corner and a blue arrow. */
	if (entry->mime != NULL && entry->mime->category == FM_CATEGORY_LINK) {
		page_x = x + 0.20f * size;
		page_y = y + 0.08f * size;
		page_w = 0.60f * size;
		page_h = 0.84f * size;
		fold = 0.16f * size;
		kl_canvas_shadow(canvas, page_x, page_y + 0.02f * size, page_w, page_h, 0.06f * size, 0.05f * size, KL_RGBA(0x1f3a66, 36));
		kl_canvas_round(canvas, page_x, page_y, page_w, page_h, 0.06f * size, KL_RGB(0xffffff));
		kl_canvas_round_border(canvas, page_x, page_y, page_w, page_h, 0.06f * size, 1.0f, KL_RGB(0xd6dce6));
		corner[0] = page_x + page_w - fold;
		corner[1] = page_y;
		corner[2] = page_x + page_w;
		corner[3] = page_y + fold;
		corner[4] = page_x + page_w - fold;
		corner[5] = page_y + fold;
		kl_canvas_polygon(canvas, corner, 3, KL_RGB(0xe3e8ef));

		stroke = 0.055f * size;
		if (stroke < 1.2f)
			stroke = 1.2f;
		kl_canvas_line(canvas, x + 0.42f * size, y + 0.64f * size, x + 0.62f * size, y + 0.44f * size, stroke, KL_RGB(0x2f6fd6));
		kl_canvas_line(canvas, x + 0.47f * size, y + 0.44f * size, x + 0.62f * size, y + 0.44f * size, stroke, KL_RGB(0x2f6fd6));
		kl_canvas_line(canvas, x + 0.62f * size, y + 0.44f * size, x + 0.62f * size, y + 0.59f * size, stroke, KL_RGB(0x2f6fd6));
		return;
	}

	/* A picture with a path shows its thumbnail, once it is made (it is asked for until then); none is asked before its time of change is known. */
	thumb = NULL;
	kind = 0;
	if (entry->known != 0)
		kind = fm_thumb_kind(entry);
	if (kind != 0)
		thumb = fm_thumb_get(app, entry->path, entry->modified);
	if (thumb != NULL) {
		grid_thumbnail(canvas, thumb, x, y, size);
		return;
	}

	/* A file is a page with its kind's band and its extension. */
	fm_mime_label(entry->name, label, sizeof(label));
	kl_icon_file(canvas, app->text, x, y, size, fm_mime_color(entry->mime->category), label);
}

/* Draws the content's card: the white panel with its shadow and edge, or its tint on the compositor's glass. */
static void
grid_panel(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	/* The whole card, the row of tabs included (the content is under the row). */
	area = &app->layout.card;

	/* On glass, the compositor draws the card, its rim and its shadow: only a light white tint for reading. */
	if (app->glass != 0) {
		kl_canvas_round(canvas, (float)area->x, (float)area->y, (float)area->width, (float)area->height, GRID_RADIUS, FM_COLOR_GLASS_CONTENT);
		return;
	}

	/* The shadow, the white panel and its thin edge. */
	kl_canvas_shadow(canvas, (float)area->x, (float)area->y + 4.0f, (float)area->width, (float)area->height, GRID_RADIUS, 14.0f, FM_COLOR_SHADOW);
	kl_canvas_round(canvas, (float)area->x, (float)area->y, (float)area->width, (float)area->height, GRID_RADIUS, FM_COLOR_PANEL);
	kl_canvas_round_border(canvas, (float)area->x, (float)area->y, (float)area->width, (float)area->height, GRID_RADIUS, 1.0f, FM_COLOR_PANEL_EDGE);
}

/* Draws the place's name and how many items it holds. */
static void
grid_title(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	struct fm_tab *tab;
	const struct fm_location *location;
	const char *name;
	char title[FM_PATH_MAX + 8];
	char count[160];
	char items[64];
	int baseline;
	int width;
	int left;
	int right;
	int room;

	/* The place's name, large (a search says what it looks for). */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	name = kl_tr(fm_location_name(location, app->home));
	if (location->kind == FM_LOCATION_SEARCH) {
		snprintf(title, sizeof(title), "\u201c%s\u201d", location->path);
		name = title;
	}

	/* Its baseline and left end. */
	baseline = area->y + 38;
	left = area->x + 24;

	/* What is at the right of the title ends the room it has. */
	right = area->x + area->width - 20;

	/* In the trash: Put Back (for a selection) and Empty Trash at the right. */
	if (location->kind == FM_LOCATION_TRASH)
		right = grid_trash_buttons(app, canvas, area);

	/* In the recent files: Clear Recents at the right. */
	if (location->kind == FM_LOCATION_RECENTS)
		right = grid_button(app, canvas, right, area->y + 18, "Clear Recents", FM_BUTTON_CLEAR_RECENTS, tab->listing.count != 0U);

	/* A search: where it looks, as three chips at the right. */
	if (location->kind == FM_LOCATION_SEARCH)
		right = grid_scope_chips(app, canvas, area);

	/* The name itself, in half the area at most and clear of what is at the right. */
	room = right - 12 - left;
	if (room > area->width / 2)
		room = area->width / 2;
	left += kl_text_draw_fit(app->text, canvas, left, baseline, name, GRID_TEXT_TITLE, 1, room, FM_COLOR_TEXT) + 12;

	/* How many items, after it, quietly, where there is room (a search still walking and a folder still being asked say so); none for a folder with no names yet. */
	if (tab->listing.error != 0)
		return;
	if (tab->listed == 0 && tab->named == 0 && tab->reading != NULL)
		return;
	fm_dir_items_text((long)tab->listing.count, count, sizeof(count));
	if (tab->named != 0) {
		snprintf(items, sizeof(items), "%s", count);
		(void)kl_tr_format(count, sizeof(count), kl_tr("{1}, loading\xe2\x80\xa6"), items, (const char *)NULL);
	}
	if (location->kind == FM_LOCATION_SEARCH && app->search.active != 0) {
		snprintf(items, sizeof(items), "%s", count);
		(void)kl_tr_format(count, sizeof(count), kl_tr("{1}, searching\xe2\x80\xa6"), items, (const char *)NULL);
	}
	width = kl_text_width(app->text, count, strlen(count), GRID_TEXT_COUNT, 0);
	if (left + width + 12 <= right)
		(void)kl_text_draw(app->text, canvas, left, baseline, count, strlen(count), GRID_TEXT_COUNT, 0, FM_COLOR_TEXT_SECONDARY);
}

/* Scrolls the item with the cursor into sight, once, when it was selected by a path (the items' place is laid out by now). */
static void
grid_show_cursor(
	struct fm_app *app)
{
	struct fm_tab *tab;
	struct kl_rect item;
	int top;
	int bottom;

	/* Only when asked for. */
	if (app->show_cursor == 0)
		return;
	app->show_cursor = 0;

	/* An item that is still there. */
	tab = fm_ui_tab(app);
	if (tab->cursor < 0 || (size_t)tab->cursor >= tab->listing.count)
		return;

	/* Above the top: up to it; below the bottom: down to it; one in sight moves nothing. */
	fm_view_item_rect(app, tab->cursor, &item);
	top = app->layout.items.y;
	if (app->view == FM_VIEW_LIST)
		top += FM_LIST_HEADER;
	bottom = app->layout.items.y + app->layout.items.height;
	if (item.y < top)
		tab->scroll -= top - item.y;
	else if (item.y + item.height > bottom)
		tab->scroll += item.y + item.height - bottom;
	if (tab->scroll < 0)
		tab->scroll = 0;
}

/* Draws the rows of cells that are in sight with libkeiland's grid, and records each cell. */
static void
grid_items(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *inner)
{
	struct kl_grid grid;
	struct kl_rect cell;
	struct fm_tab *tab;
	size_t index;
	int match;

	/* As many columns as fit, the grid centred. */
	tab = fm_ui_tab(app);
	kl_grid_layout(inner, GRID_CELL_WIDTH, GRID_CELL_HEIGHT, tab->listing.count, &grid);

	/* The grid's measure, which scrolling and the keyboard use. */
	app->layout.columns = grid.columns;
	app->layout.grid_left = grid.left;
	app->layout.cell_width = GRID_CELL_WIDTH;
	app->layout.cell_height = GRID_CELL_HEIGHT;
	app->layout.content_height = grid.content_height + GRID_TITLE_HEIGHT + 8;
	grid_show_cursor(app);

	/* Each cell whose row is in sight. */
	for (index = 0; index < tab->listing.count; index++) {
		kl_grid_cell(&grid, index, tab->scroll, &cell);
		if (cell.y + GRID_CELL_HEIGHT < inner->y || cell.y > inner->y + inner->height)
			continue;
		grid_cell(app, canvas, &tab->listing.entries[index], (int)index, &cell);
	}

	/* The name being changed, over the cells beside it. */
	if (app->focus == FM_FOCUS_RENAME) {
		for (index = 0; index < tab->listing.count; index++) {
			match = strcmp(tab->listing.entries[index].path, app->rename_path);
			if (match == 0)
				break;
		}

		/* The cell in sight that has it. */
		if (index < tab->listing.count) {
			kl_grid_cell(&grid, index, tab->scroll, &cell);
			if (cell.y + GRID_CELL_HEIGHT >= inner->y && cell.y <= inner->y + inner->height)
				grid_field(app, canvas, inner, &cell);
		}
	}
}

/* Draws the field of the name being changed under an item's icon: as wide as the name, from one cell to two. */
static void
grid_field(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *inner,
	const struct kl_rect *slot)
{
	struct kl_rect field;

	/* As wide as the name with the field's sides and the caret. */
	field.width = kl_text_width(app->text, app->rename.text, app->rename.length, GRID_TEXT_FIELD, 0) + GRID_FIELD_SIDES;
	if (field.width < GRID_CELL_WIDTH - 4)
		field.width = GRID_CELL_WIDTH - 4;
	if (field.width > 2 * GRID_CELL_WIDTH)
		field.width = 2 * GRID_CELL_WIDTH;

	/* Centred under the icon, inside the panel. */
	field.x = slot->x + (GRID_CELL_WIDTH - field.width) / 2;
	if (field.x + field.width > inner->x + inner->width)
		field.x = inner->x + inner->width - field.width;
	if (field.x < inner->x)
		field.x = inner->x;
	field.y = slot->y + GRID_ICON + 16;
	field.height = 24;

	/* The field, white with the accent edge. */
	fm_rename_draw(app, canvas, &field);
}

/* Draws one cell: libkeiland's ground and name, the icon and the detail line. */
static void
grid_cell(
	struct fm_app *app,
	struct kl_canvas *canvas,
	struct fm_entry *entry,
	int index,
	const struct kl_rect *slot)
{
	struct kl_style style;
	struct kl_rect cell;
	struct kl_rect icon;
	const char *name;
	char detail[64];
	unsigned state;
	int renaming;
	int match;
	int baseline;
	int width;

	/* The cell's rectangle, recorded as the item. */
	cell.x = slot->x + 4;
	cell.y = slot->y + 2;
	cell.width = GRID_CELL_WIDTH - 8;
	cell.height = GRID_CELL_HEIGHT - 4;

	/* The name being changed is a field, drawn after the cells. */
	renaming = 0;
	if (app->focus == FM_FOCUS_RENAME) {
		match = strcmp(entry->path, app->rename_path);
		if (match == 0)
			renaming = 1;
	}

	/* The ground for the item's state and its name (none while it is being changed). */
	state = 0U;
	if (entry->selected != 0)
		state |= KL_ITEM_SELECTED;
	if (app->focused != 0)
		state |= KL_ITEM_FOCUSED;
	if (app->hover_kind == FM_HIT_ITEM && app->hover_index == index)
		state |= KL_ITEM_HOVER;
	name = entry->name;
	if (renaming != 0)
		name = NULL;
	fm_style(app, canvas, &style);
	baseline = kl_grid_item(&style, slot, GRID_ICON, name, GRID_TEXT_NAME, state);

	/* The icon, faded when the item is cut, with any cloud state badge. */
	kl_grid_icon(slot, GRID_ICON, &icon);
	fm_grid_entry_icon(app, canvas, entry, (float)icon.x, (float)icon.y, (float)GRID_ICON);
	if (entry->cut != 0)
		kl_canvas_round(canvas, (float)icon.x, (float)icon.y, (float)GRID_ICON, (float)GRID_ICON, 8.0f, FM_COLOR_TILE);
	fm_cloud_draw_entry_badge(app, canvas, entry, (float)icon.x, (float)icon.y, (float)GRID_ICON);

	/* The field is where the name and the detail were (grid_field, after every cell). */
	if (renaming != 0) {
		fm_ui_hit(app, &cell, FM_HIT_ITEM, index);
		return;
	}

	/* The detail: a folder's item count, a cloud web link's label, or a file's size; nothing for an item still being asked about. */
	if (entry->known == 0) {
		detail[0] = '\0';
	} else if (entry->folder != 0) {
		if (entry->child_count == FM_COUNT_UNKNOWN)
			fm_count_want(app, entry);
		fm_dir_items_text(entry->child_count, detail, sizeof(detail));
	} else if (entry->mime != NULL && entry->mime->category == FM_CATEGORY_LINK &&
		   fm_cloud_inside(app, entry->path) != 0) {
		snprintf(detail, sizeof(detail), "%s", kl_tr("Open in cloud"));
	} else {
		fm_dir_size_text(entry->size, detail, sizeof(detail));
	}

	/* The detail, centred under the name. */
	width = kl_text_width(app->text, detail, strlen(detail), GRID_TEXT_DETAIL, 0);
	(void)kl_text_draw(app->text, canvas, slot->x + (GRID_CELL_WIDTH - width) / 2, baseline + 16, detail, strlen(detail), GRID_TEXT_DETAIL, 0, FM_COLOR_TEXT_SECONDARY);

	/* The cell can be clicked. */
	fm_ui_hit(app, &cell, FM_HIT_ITEM, index);
}

/* Draws a quiet message in the middle of the panel. */
static void
grid_message(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *inner,
	const char *message,
	const char *hint)
{
	int width;

	/* The mark, faint, above the words. */
	fm_mark_draw(canvas, inner->x + (inner->width - GRID_MARK) / 2, inner->y + inner->height / 2 - 44 - GRID_MARK, (unsigned)GRID_MARK, 0.45f);

	/* Centred, faint. */
	width = kl_text_width(app->text, message, strlen(message), 15U, 0);
	(void)kl_text_draw(app->text, canvas, inner->x + (inner->width - width) / 2, inner->y + inner->height / 2 - 20, message, strlen(message), 15U, 0, FM_COLOR_TEXT_FAINT);

	/* What to do, smaller under it, when there is something. */
	if (hint == NULL)
		return;
	width = kl_text_width(app->text, hint, strlen(hint), 13U, 0);
	(void)kl_text_draw(app->text, canvas, inner->x + (inner->width - width) / 2, inner->y + inner->height / 2 + 4, hint, strlen(hint), 13U, 0, FM_COLOR_TEXT_SECONDARY);
}

/* Draws the rubber band being dragged with libkeiland's helper. */
static void
grid_band(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *inner)
{
	struct kl_style style;
	struct kl_rect band;
	struct fm_tab *tab;
	int left;
	int top;
	int right;
	int bottom;

	/* No band is being dragged. */
	if (app->band == 0)
		return;

	/* Its corners in order, on the screen. */
	tab = fm_ui_tab(app);
	left = app->band_x0;
	right = app->band_x1;
	if (left > right) {
		left = app->band_x1;
		right = app->band_x0;
	}

	/* And its top and bottom. */
	top = app->band_y0;
	bottom = app->band_y1;
	if (top > bottom) {
		top = app->band_y1;
		bottom = app->band_y0;
	}

	/* On the screen, the scroll taken off. */
	(void)inner;
	band.x = left;
	band.y = top - tab->scroll;
	band.width = right - left;
	band.height = bottom - top;

	/* The box and its edge. */
	fm_style(app, canvas, &style);
	kl_band(&style, &band);
}

/* Draws the status pill at the bottom of the panel: a message, or the selection's count and size. */
static void
grid_status(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	struct kl_style style;
	struct fm_tab *tab;
	uint64_t bytes;
	size_t count;
	char text[512];
	char size[32];
	char number[24];

	/* A message while it lasts. */
	tab = fm_ui_tab(app);
	text[0] = '\0';
	if (app->message[0] != '\0' && app->now < app->message_until)
		snprintf(text, sizeof(text), "%s", kl_tr(app->message));

	/* Otherwise the running operation's progress. */
	if (text[0] == '\0' && app->task_count > 0)
		fm_task_text(app->tasks[0], text, sizeof(text));

	/* Or one whose names are still being looked at. */
	if (text[0] == '\0' && app->task_count == 0 && app->collision_look != NULL)
		fm_task_text(app->collision_task, text, sizeof(text));
	if (text[0] == '\0')
		(void)fm_extract_text(app, text, sizeof(text));

	/* Otherwise two or more selected items: how many and how large. */
	if (text[0] == '\0') {
		count = fm_select_count(tab, &bytes);
		if (count < 2U)
			return;
		snprintf(number, sizeof(number), "%lu", (unsigned long)count);
		(void)kl_tr_format(text, sizeof(text), kl_tr("{1} items selected"), number, (const char *)NULL);

		/* The size, when files (not only folders) are among them. */
		if (bytes != 0U) {
			fm_dir_size_text(bytes, size, sizeof(size));
			snprintf(text + strlen(text), sizeof(text) - strlen(text), " \xe2\x80\x94 %s", size);
		}
	}

	/* libkeiland's chip, centred at the bottom. */
	fm_style(app, canvas, &style);
	kl_chip(&style, area->x + area->width / 2, area->y + area->height - 16, text);
}

/* Draws the trash's buttons at the right of the title: Put Back (with a selection) and Empty Trash; returns their left end. */
static int
grid_trash_buttons(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	struct fm_tab *tab;
	uint64_t bytes;
	size_t selected;
	int right;

	/* Empty Trash at the right end, Put Back before it. */
	tab = fm_ui_tab(app);
	selected = fm_select_count(tab, &bytes);
	right = area->x + area->width - 20;
	right = grid_button(app, canvas, right, area->y + 18, "Empty Trash", FM_BUTTON_EMPTY_TRASH, tab->listing.count != 0U);
	return grid_button(app, canvas, right - 8, area->y + 18, "Put Back", FM_BUTTON_PUT_BACK, selected != 0U);
}

/* Draws a small pill button ending at a right edge; a disabled one is pale and not clickable.  Returns its left end. */
static int
grid_button(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int right,
	int y,
	const char *label,
	int index,
	int enabled)
{
	struct kl_rect rect;
	unsigned flags;

	/* libkeiland's button, its label in the display language, ending at the right edge; a disabled one is faded and not clickable. */
	label = kl_tr(label);
	rect.width = fm_button_width(app, label);
	rect.x = right - rect.width;
	rect.y = y;
	rect.height = 28;
	flags = 0U;
	if (enabled == 0)
		flags = KL_BUTTON_DISABLED;
	fm_button(app, canvas, &rect, label, index, flags);
	return rect.x;
}

/* Draws the search's scope as three chips at the right of the title: This Folder, Home, Computer; returns their left end. */
static int
grid_scope_chips(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *area)
{
	static const char *const words[] = { "This Folder", "Home", "Computer" };
	const char *labels[3];
	struct kl_rect chip;
	kl_color ground;
	kl_color ink;
	int widths[3];
	int right;
	int index;

	/* The chips' labels in the display language, and their widths, laid out from the right edge. */
	for (index = 0; index < 3; index++)
		labels[index] = kl_tr(words[index]);
	right = area->x + area->width - 20;
	for (index = 2; index >= 0; index--) {
		widths[index] = kl_text_width(app->text, labels[index], strlen(labels[index]), 12U, 1) + 24;
		right -= widths[index] + 6;
	}

	/* Each chip, the scope in force in the accent. */
	chip.x = right + 6;
	chip.y = area->y + 20;
	chip.height = 26;
	for (index = 0; index < 3; index++) {
		chip.width = widths[index];
		ground = FM_COLOR_BUTTON;
		ink = FM_COLOR_TEXT_SECONDARY;
		if ((unsigned)index == app->search_scope) {
			ground = FM_COLOR_SELECTION;
			ink = FM_COLOR_ACCENT_TEXT;
		} else if (app->hover_kind == FM_HIT_SCOPE && app->hover_index == index) {
			ground = FM_COLOR_BUTTON_LIT;
		}

		/* The chip and its label. */
		kl_canvas_round(canvas, (float)chip.x, (float)chip.y, (float)chip.width, (float)chip.height, 13.0f, ground);
		(void)kl_text_draw(app->text, canvas, chip.x + 12, kl_text_center(12U, chip.y, chip.height), labels[index], strlen(labels[index]), 12U, 1, ink);
		fm_ui_hit(app, &chip, FM_HIT_SCOPE, index);
		chip.x += chip.width + 6;
	}

	/* Where the first begins. */
	return right + 6;
}

/* Draws a thumbnail fitted in an icon's square: a large one in a white frame with a shadow, a small one bare. */
static void
grid_thumbnail(
	struct kl_canvas *canvas,
	const struct kl_image *thumb,
	float x,
	float y,
	float size)
{
	float left;
	float top;
	float frame;
	int width;
	int height;

	/* The frame's width: none for a small icon (a list's row). */
	frame = 0.0f;
	if (size >= 48.0f)
		frame = 3.0f;

	/* The picture fitted in the square inside the frame, in its middle. */
	fm_image_fit(thumb->width, thumb->height, (int)(size - 2.0f * frame), (int)(size - 2.0f * frame), &width, &height);
	left = x + (size - (float)width) * 0.5f;
	top = y + (size - (float)height) * 0.5f;

	/* A large icon's white frame and soft shadow. */
	if (frame > 0.0f) {
		kl_canvas_shadow(canvas, left - frame, top - frame + 2.0f, (float)width + 2.0f * frame, (float)height + 2.0f * frame, 5.0f, 6.0f, FM_COLOR_SHADOW);
		kl_canvas_round(canvas, left - frame, top - frame, (float)width + 2.0f * frame, (float)height + 2.0f * frame, 5.0f, FM_COLOR_PANEL);
	}

	/* The picture. */
	kl_canvas_image(canvas, thumb, left, top, (float)width, (float)height, 3.0f, 1.0f);
}

/* Tells whether the shown folder failed because its server did not answer: such an error, under a mount. */
static int
grid_unanswered(
	const struct fm_tab *tab)
{
	char mount[FM_PATH_MAX];
	int unanswered;

	/* The computer's own disk has no server to answer. */
	unanswered = fm_dir_unanswered(tab->listing.error);
	if (unanswered == 0)
		return 0;
	fm_mounts_of(tab->history[tab->history_index].location.path, mount, sizeof(mount));
	if (mount[0] == '\0')
		return 0;

	/* A mount whose server did not answer. */
	return 1;
}
