/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bar of bookmarks under the row of tabs: the root's bookmarks and
 * folders in their order, each as wide as its title (at most
 * BAR_ITEM_WIDTH units), and a mark at the right end for those that do not
 * fit.  A folder, and the mark, open a menu of what they hold, whose rows
 * this file makes too.
 *
 * This file lays the bar out, finds what a point is on, keeps where the
 * pointer is and what it presses, and draws the picture into memory of its
 * own; it knows nothing of the views or of how the picture reaches the
 * window (shell.c and the drawing thread do).  Everything here is the
 * window's thread's.
 */

#include "shell/internal.h"

#include "shell/bookmark.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bar's height, the room at its left, the widest an item is, the room of the mark at the right, in units. */
#define BAR_HEIGHT		30
#define BAR_LEFT		4
#define BAR_ITEM_WIDTH		180
#define BAR_MORE_WIDTH		30

/* The room at each side of a title, and of the empty bar's words. */
#define BAR_PADDING		12

/* The titles' size, a lit ground's inset and its corner. */
#define BAR_TEXT_PX		13U
#define BAR_GROUND_INSET	3
#define BAR_GROUND_RADIUS	8.0f

/* The most items one menu lists, how many menus open inside one another, and the rows kept free for what closes each. */
#define BAR_MENU_ITEMS		100U
#define BAR_MENU_DEPTH		4U
#define BAR_MENU_SPARE		8U

static int bar_next(const struct bookmark_list *list, size_t *from);
static const char *bar_title(const struct bookmark *item);
static int bar_item_width(const struct shell_bar *bar, const struct bookmark *item);
static void bar_layout(struct shell_bar *bar);
static int bar_units(const struct shell_bar *bar, int pixels);
static int bar_item_place(const struct shell_bar *bar, int item, int *width);
static void bar_draw_item(struct shell_bar *bar, struct kl_canvas *canvas, const struct bookmark *item, int place, int width, int lit);
static void bar_menu_level(struct shell_bar_menu *menu, const struct bookmark_list *list, uint32_t folder, uint32_t parent, unsigned depth, unsigned skip);
static struct kl_menu_entry *bar_menu_row(struct shell_bar_menu *menu, uint32_t parent, unsigned type, const char *label, uint32_t action);
static void bar_menu_label(char *out, const char *label);

/*
 * Makes an empty bar that writes its titles with a text the caller keeps
 * open while the bar lives (NULL draws no titles).
 */
void
shell_bar_init(
	struct shell_bar *bar,
	struct kl_text *text)
{
	/* No bookmarks, no picture, nothing under the pointer. */
	memset(bar, 0, sizeof(*bar));
	bar->text = text;
	bar->scale = KL_SCALE_BASE;
	bar->hover = -1;
	bar->pressed = -1;
	bar->changed = 1;
}

/* Releases the bar's picture. */
void
shell_bar_release(
	struct shell_bar *bar)
{
	/* The pixels are the bar's own; the bookmarks are not. */
	free(bar->pixels);
	memset(bar, 0, sizeof(*bar));
}

/* Gives the height of the bar in pixels at a window's scale (96ths; 0 is KL_SCALE_BASE). */
uint32_t
shell_bar_height(
	unsigned scale)
{
	/* A window that does not tell its scale is at 100 %. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;

	/* Up to the next pixel, so that the picture covers the bar's units. */
	return (uint32_t)((BAR_HEIGHT * scale + KL_SCALE_BASE - 1U) / KL_SCALE_BASE);
}

/* Lays the bar out over a window's width in pixels at its scale. */
void
shell_bar_resize(
	struct shell_bar *bar,
	uint32_t width,
	unsigned scale)
{
	/* A window that does not tell its scale is at 100 %. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;

	/* The same size and scale change nothing. */
	if (bar->width == width && bar->scale == scale && bar->height != 0U)
		return;

	/* The new picture's size, and the items that fit in it. */
	bar->width = width;
	bar->scale = scale;
	bar->height = shell_bar_height(scale);
	bar->changed = 1;
	bar_layout(bar);
}

/*
 * Gives the bar the bookmarks as they now are (the caller keeps them while
 * the bar draws them).  What the pointer was over or pressed is forgotten,
 * since another item may be there now.
 */
void
shell_bar_set(
	struct shell_bar *bar,
	const struct bookmark_list *bookmarks)
{
	/* The new items, laid out and drawn at the next drawing. */
	bar->bookmarks = bookmarks;
	bar->hover = -1;
	bar->pressed = -1;
	bar->changed = 1;
	bar_layout(bar);
}

/* Marks the picture to be drawn again (the desktop's appearance or language changed). */
void
shell_bar_redraw(
	struct shell_bar *bar)
{
	/* The titles' widths may be others now. */
	bar->changed = 1;
	bar_layout(bar);
}

/*
 * Finds what a point of the bar (pixels from its top left corner) is on: the
 * place of an item among the root's, SHELL_BAR_MORE, or -1.
 */
int
shell_bar_hit(
	const struct shell_bar *bar,
	int x,
	int y)
{
	int across;
	int down;
	int place;
	int width;
	int item;
	int units;

	/* A point off the bar is on nothing. */
	if (x < 0 || y < 0 || (uint32_t)x >= bar->width || (uint32_t)y >= bar->height)
		return -1;

	/* The point in units. */
	across = bar_units(bar, x);
	down = bar_units(bar, y);
	if (down >= BAR_HEIGHT)
		return -1;

	/* The mark at the right end, when some items do not fit. */
	if (bar->more) {
		units = bar_units(bar, (int)bar->width);
		if (across >= units - BAR_MORE_WIDTH)
			return SHELL_BAR_MORE;
	}

	/* The item whose span holds the point. */
	for (item = 0; item < (int)bar->fits; item++) {
		place = bar_item_place(bar, item, &width);
		if (across >= place && across < place + width)
			return item;
	}

	/* The ground between and after the items. */
	return -1;
}

/* Says the pointer moved to a point of the bar. */
void
shell_bar_motion(
	struct shell_bar *bar,
	int x,
	int y)
{
	int hit;

	/* What it is over now; a change of it draws another picture. */
	hit = shell_bar_hit(bar, x, y);
	if (hit == bar->hover)
		return;

	/* Lit at the next drawing. */
	bar->hover = hit;
	bar->changed = 1;
}

/* Says the pointer left the bar. */
void
shell_bar_leave(
	struct shell_bar *bar)
{
	/* Nothing was under it. */
	if (bar->hover == -1)
		return;

	/* The light goes out at the next drawing. */
	bar->hover = -1;
	bar->changed = 1;
}

/* Takes a press at a point of the bar, kept until it is let go. */
void
shell_bar_press(
	struct shell_bar *bar,
	int x,
	int y)
{
	/* What is pressed. */
	bar->pressed = shell_bar_hit(bar, x, y);
}

/*
 * Takes the end of a press at a point of the bar.  Returns what was pressed
 * when it is let go on it again, else -1.
 */
int
shell_bar_let_go(
	struct shell_bar *bar,
	int x,
	int y)
{
	int pressed;
	int hit;

	/* The press is over. */
	pressed = bar->pressed;
	bar->pressed = -1;

	/* Only a release on what was pressed does anything. */
	hit = shell_bar_hit(bar, x, y);
	if (hit != pressed)
		return -1;

	/* Succeeded: what was pressed. */
	return pressed;
}

/* Forgets what the pointer or a finger presses (its release does nothing). */
void
shell_bar_cancel(
	struct shell_bar *bar)
{
	/* No press is held. */
	bar->pressed = -1;
}

/* Gives the bookmark or folder at a place among the root's (NULL for none). */
const struct bookmark *
shell_bar_item(
	const struct shell_bar *bar,
	int item)
{
	size_t from;
	int at;
	int index;

	/* A place among the items there are. */
	if (bar->bookmarks == NULL || item < 0)
		return NULL;

	/* The root's items in their order, up to the one asked for. */
	from = 0U;
	for (index = 0; ; index++) {
		at = bar_next(bar->bookmarks, &from);
		if (at < 0)
			return NULL;

		/* Takes the item of that place. */
		if (index == item)
			return &bar->bookmarks->items[at];
	}
}

/* Gives where an item, or the mark at the right end, starts, in pixels from the bar's left. */
int
shell_bar_left(
	const struct shell_bar *bar,
	int item)
{
	int place;
	int width;

	/* The mark keeps the right end; an item follows those before it. */
	if (item == SHELL_BAR_MORE)
		place = bar_units(bar, (int)bar->width) - BAR_MORE_WIDTH;
	else
		place = bar_item_place(bar, item, &width);

	/* Never left of the bar. */
	if (place < 0)
		place = 0;

	/* Succeeded: in pixels. */
	return (int)((long)place * (long)bar->scale / (long)KL_SCALE_BASE);
}

/*
 * Draws the bar's picture anew when it changed, and gives it (NULL when it
 * did not change, or memory ran out; bar->pixels is the latest picture).
 */
const uint32_t *
shell_bar_draw(
	struct shell_bar *bar)
{
	const struct kl_theme *theme;
	const struct bookmark *item;
	struct kl_text_line line;
	struct kl_canvas canvas;
	struct kl_rect pixels;
	struct kl_rect whole;
	struct kl_rect area;
	const char *words;
	uint32_t *grown;
	size_t count;
	int index;
	int place;
	int width;
	int lit;
	int roots;
	int error;

	/* Nothing to draw, or nowhere to draw it. */
	if (!bar->changed || bar->width == 0U || bar->height == 0U)
		return NULL;

	/* Memory for the bar at its size in pixels. */
	count = (size_t)bar->width * (size_t)bar->height;
	if (count > bar->pixel_count) {
		grown = realloc(bar->pixels, count * sizeof(uint32_t));
		if (grown == NULL) {
			printf("ZBROWSER ERROR bar-draw width=%u\n", (unsigned)bar->width);
			fflush(stdout);
			return NULL;
		}

		/* The larger picture is the bar's now. */
		bar->pixels = grown;
		bar->pixel_count = count;
	}

	/* The canvas over it, in the bar's units. */
	error = kl_canvas_init(&canvas, bar->pixels, (size_t)bar->width, (int)bar->width, (int)bar->height);
	if (error != 0) {
		printf("ZBROWSER ERROR bar-draw error=%d\n", error);
		fflush(stdout);
		return NULL;
	}

	/* Drawn in units at the window's scale, in the desktop's colours. */
	kl_canvas_set_scale(&canvas, bar->scale);
	theme = kl_theme_default();

	/* The ground: opaque, the panel over it, a line at the foot. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)bar->width;
	pixels.height = (int)bar->height;
	kl_canvas_logical(&canvas, &pixels, &whole);
	kl_canvas_fill(&canvas, &whole, theme->ground_top | 0xff000000U);
	kl_canvas_fill(&canvas, &whole, theme->panel);
	area.x = 0;
	area.y = BAR_HEIGHT - 1;
	area.width = whole.width;
	area.height = 1;
	kl_canvas_fill(&canvas, &area, theme->separator);

	/* The items that fit. */
	roots = 0;
	for (index = 0; index < (int)bar->fits; index++) {
		item = shell_bar_item(bar, index);
		if (item == NULL)
			break;

		/* Draws the item at its place. */
		place = bar_item_place(bar, index, &width);
		lit = index == bar->hover || index == bar->pressed;
		bar_draw_item(bar, &canvas, item, place, width, lit);
		roots++;
	}

	/* The mark for those that do not. */
	if (bar->more) {
		place = bar_units(bar, (int)bar->width) - BAR_MORE_WIDTH;
		lit = bar->hover == SHELL_BAR_MORE || bar->pressed == SHELL_BAR_MORE;
		if (lit) {
			kl_canvas_round(&canvas, (float)(place + BAR_GROUND_INSET), (float)BAR_GROUND_INSET,
			    (float)(BAR_MORE_WIDTH - 2 * BAR_GROUND_INSET), (float)(BAR_HEIGHT - 2 * BAR_GROUND_INSET),
			    BAR_GROUND_RADIUS, theme->hover);
		}

		/* The mark itself, in the middle of its room. */
		if (bar->text != NULL) {
			kl_text_metrics(bar->text, BAR_TEXT_PX, &line);
			width = kl_text_width(bar->text, "\xc2\xbb", 2U, BAR_TEXT_PX, 0);
			(void)kl_text_draw_fit(bar->text, &canvas, place + (BAR_MORE_WIDTH - width) / 2,
			    (BAR_HEIGHT - line.height) / 2 + line.ascent, "\xc2\xbb", BAR_TEXT_PX, 0, BAR_MORE_WIDTH, theme->text_secondary);
		}
	}

	/* An empty root says what goes here. */
	if (roots == 0 && !bar->more && bar->text != NULL) {
		words = kl_tr("Bookmarks you add are shown here");
		kl_text_metrics(bar->text, BAR_TEXT_PX, &line);
		(void)kl_text_draw_fit(bar->text, &canvas, BAR_PADDING, (BAR_HEIGHT - line.height) / 2 + line.ascent, words,
		    BAR_TEXT_PX, 0, bar_units(bar, (int)bar->width) - 2 * BAR_PADDING, theme->text_faint);
	}

	/* The picture is whole. */
	kl_canvas_release(&canvas);
	bar->changed = 0;

	/* Succeeded: the picture holds the bar as it is. */
	return bar->pixels;
}

/*
 * Makes the rows of the menu of a folder: what it holds, the folders in it as
 * submenus, and "Show All..." for what a menu does not list.
 */
void
shell_bar_menu_folder(
	struct shell_bar_menu *menu,
	const struct bookmark_list *list,
	uint32_t folder)
{
	/* The folder's level. */
	menu->count = 0U;
	bar_menu_level(menu, list, folder, KL_MENU_ROOT, 1U, 0U);
}

/* Makes the rows of the menu of the root's items after the first from (those the bar does not show). */
void
shell_bar_menu_rest(
	struct shell_bar_menu *menu,
	const struct bookmark_list *list,
	unsigned from)
{
	/* The root's level, past what the bar shows. */
	menu->count = 0U;
	bar_menu_level(menu, list, BOOKMARK_ROOT, KL_MENU_ROOT, 1U, from);
}

/* Gives the next of the root's items in the list from *from on (its index, or -1), and moves *from past it. */
static int
bar_next(
	const struct bookmark_list *list,
	size_t *from)
{
	size_t at;

	/* The next item whose parent is the root. */
	for (at = *from; at < list->count; at++) {
		if (list->items[at].parent == BOOKMARK_ROOT) {
			*from = at + 1U;
			return (int)at;
		}
	}

	/* No more. */
	return -1;
}

/* The words of an item: its title, or its URL when it has none. */
static const char *
bar_title(
	const struct bookmark *item)
{
	/* A page saved with no title shows its URL. */
	if (item->title[0] == '\0' && item->url != NULL)
		return item->url;

	/* Its title. */
	return item->title;
}

/* The width of an item in units: its title and the room beside it, at most BAR_ITEM_WIDTH. */
static int
bar_item_width(
	const struct shell_bar *bar,
	const struct bookmark *item)
{
	const char *title;
	int width;

	/* The title's width, or none without a text to write it with. */
	width = 0;
	if (bar->text != NULL) {
		title = bar_title(item);
		width = kl_text_width(bar->text, title, strlen(title), BAR_TEXT_PX, 0);
	}

	/* The room at both sides, within the widest. */
	width += 2 * BAR_PADDING;
	if (width > BAR_ITEM_WIDTH)
		width = BAR_ITEM_WIDTH;

	/* Succeeded: the item's width. */
	return width;
}

/* Counts the root's items the bar shows, and whether others are left for the mark. */
static void
bar_layout(
	struct shell_bar *bar)
{
	const struct bookmark *item;
	size_t from;
	int units;
	int place;
	int width;
	int fits;
	int narrow;
	int narrow_place;
	int at;

	/* Nothing until there are bookmarks. */
	bar->fits = 0U;
	bar->more = 0;
	if (bar->bookmarks == NULL || bar->width == 0U)
		return;

	/* The room in the bar's own units. */
	units = bar_units(bar, (int)bar->width);

	/* The items that fit in the whole width, and those that fit beside the mark. */
	from = 0U;
	place = BAR_LEFT;
	narrow_place = BAR_LEFT;
	fits = 0;
	narrow = 0;
	for (;;) {
		at = bar_next(bar->bookmarks, &from);
		if (at < 0)
			break;

		/* Takes the item's width. */
		item = &bar->bookmarks->items[at];
		width = bar_item_width(bar, item);

		/* One past the right end: the mark stands for it and those after. */
		if (place + width > units) {
			bar->more = 1;
			break;
		}

		/* Counts the item that fits. */
		place += width;
		fits++;

		/* Still room for the mark after it. */
		if (narrow_place + width <= units - BAR_MORE_WIDTH) {
			narrow_place += width;
			narrow++;
		}
	}

	/* With the mark, only what leaves it room. */
	if (bar->more)
		fits = narrow;

	/* How many fit. */
	bar->fits = (unsigned)fits;
}

/* Turns a distance in pixels into units at the bar's scale. */
static int
bar_units(
	const struct shell_bar *bar,
	int pixels)
{
	/* A bar not laid out yet is at 100 %. */
	if (bar->scale == 0U)
		return pixels;

	/* Succeeded: the units. */
	return (int)((long)pixels * (long)KL_SCALE_BASE / (long)bar->scale);
}

/* Gives where an item starts in units, and its width in *width. */
static int
bar_item_place(
	const struct shell_bar *bar,
	int item,
	int *width)
{
	size_t from;
	int place;
	int index;
	int at;

	/* The widths of those before it. */
	*width = 0;
	place = BAR_LEFT;
	if (bar->bookmarks == NULL)
		return place;

	/* Walks the items, adding their widths. */
	from = 0U;
	for (index = 0; ; index++) {
		at = bar_next(bar->bookmarks, &from);
		if (at < 0)
			return place;

		/* The item's width. */
		*width = bar_item_width(bar, &bar->bookmarks->items[at]);
		if (index == item)
			return place;

		/* Goes to the place after it. */
		place += *width;
	}
}

/* Draws one item: its ground where lit, and its title, cut to its room. */
static void
bar_draw_item(
	struct shell_bar *bar,
	struct kl_canvas *canvas,
	const struct bookmark *item,
	int place,
	int width,
	int lit)
{
	const struct kl_theme *theme;
	struct kl_text_line line;
	const char *title;

	/* The ground under the pointer. */
	theme = kl_theme_default();
	if (lit) {
		kl_canvas_round(canvas, (float)(place + BAR_GROUND_INSET), (float)BAR_GROUND_INSET,
		    (float)(width - 2 * BAR_GROUND_INSET), (float)(BAR_HEIGHT - 2 * BAR_GROUND_INSET), BAR_GROUND_RADIUS,
		    theme->hover);
	}

	/* The title. */
	if (bar->text == NULL)
		return;

	/* The title, cut to the item's width. */
	title = bar_title(item);
	kl_text_metrics(bar->text, BAR_TEXT_PX, &line);
	(void)kl_text_draw_fit(bar->text, canvas, place + BAR_PADDING, (BAR_HEIGHT - line.height) / 2 + line.ascent, title,
	    BAR_TEXT_PX, 0, width - 2 * BAR_PADDING, theme->text);
}

/*
 * Adds the rows of one folder below parent, from the item skip on: at most
 * BAR_MENU_ITEMS, folders as submenus down to BAR_MENU_DEPTH, and "Show
 * All..." for what is left out; an empty folder gets a greyed row that says
 * so.
 */
static void
bar_menu_level(
	struct shell_bar_menu *menu,
	const struct bookmark_list *list,
	uint32_t folder,
	uint32_t parent,
	unsigned depth,
	unsigned skip)
{
	const struct bookmark *item;
	struct kl_menu_entry *row;
	size_t index;
	unsigned seen;
	unsigned listed;
	int left;

	/* Each item of the folder, in its order. */
	seen = 0U;
	listed = 0U;
	left = 0;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];
		if (item->parent != folder)
			continue;

		/* The ones before the first to list. */
		seen++;
		if (seen <= skip)
			continue;

		/* A full menu leaves the rest to the library. */
		if (listed == BAR_MENU_ITEMS || menu->count + BAR_MENU_SPARE >= SHELL_BAR_MENU_ROWS) {
			left = 1;
			break;
		}

		/* A page: a row that opens it. */
		if (item->url != NULL) {
			if (item->id >= SHELL_BAR_ACTION)
				continue;

			/* A page is a row that opens it. */
			(void)bar_menu_row(menu, parent, KL_MENU_ITEM_NORMAL, bar_title(item), SHELL_BAR_ACTION + item->id);
			listed++;
			continue;
		}

		/* A folder deeper than the menus go is left to the library. */
		if (depth == BAR_MENU_DEPTH) {
			left = 1;
			continue;
		}

		/* A folder: a submenu of what it holds. */
		row = bar_menu_row(menu, parent, KL_MENU_ITEM_SUBMENU, bar_title(item), 0U);
		listed++;
		bar_menu_level(menu, list, item->id, row->id, depth + 1U, 0U);
	}

	/* What is left out is shown in the library. */
	if (left)
		(void)bar_menu_row(menu, parent, KL_MENU_ITEM_NORMAL, kl_tr("Show All..."), SHELL_MENU_ACTION + SHELL_MENU_BOOKMARKS);

	/* An empty folder says so. */
	if (listed == 0U && !left)
		(void)bar_menu_row(menu, parent, KL_MENU_ITEM_NORMAL, kl_tr("No bookmarks here"), SHELL_BAR_ACTION);
}

/* Adds a row (the caller has seen there is room). */
static struct kl_menu_entry *
bar_menu_row(
	struct shell_bar_menu *menu,
	uint32_t parent,
	unsigned type,
	const char *label,
	uint32_t action)
{
	struct kl_menu_entry *row;

	/* The next row, numbered from 1 in its order, with a copy of its words. */
	row = &menu->rows[menu->count];
	memset(row, 0, sizeof(*row));
	row->id = (uint32_t)menu->count + 1U;
	row->parent = parent;
	row->type = type;
	bar_menu_label(menu->labels[menu->count], label);
	row->label = menu->labels[menu->count];
	row->action = action;
	menu->count++;

	/* Succeeded: the row. */
	return row;
}

/* Copies a row's words, cut at a whole character within what a menu takes. */
static void
bar_menu_label(
	char *out,
	const char *label)
{
	size_t length;

	/* What fits of it. */
	length = strlen(label);
	if (length >= SHELL_BAR_MENU_LABEL)
		length = SHELL_BAR_MENU_LABEL - 1U;

	/* Not in the middle of a character. */
	while (length > 0U && ((unsigned char)label[length] & 0xc0U) == 0x80U)
		length--;

	/* The copy. */
	memcpy(out, label, length);
	out[length] = '\0';
}
