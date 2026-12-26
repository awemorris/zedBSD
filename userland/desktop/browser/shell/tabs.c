/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The row of a window's tabs: the picture over the page while the window has
 * two tabs or more.  The tabs share the width equally, a share at most
 * TABS_MAX_WIDTH and at least TABS_MIN_WIDTH units; a row that cannot hold
 * them all is scrolled so that the front tab shows.  The front tab is lit
 * with a ground of the accent and an underline; its close mark, and the one
 * of the tab under the pointer, show; a "+" at the right end asks for a new
 * tab.
 *
 * This file lays the row out, finds what a point is on, keeps where the
 * pointer is and what it presses, and draws the picture into memory of its
 * own; it knows nothing of the views or of how the picture reaches the
 * window (shell.c and the drawing thread do).  Everything here is the
 * window's thread's.
 */

#include "shell/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The widest and the narrowest a tab is, and the width of the "+" and of a close mark's target, in units. */
#define TABS_MAX_WIDTH		200
#define TABS_MIN_WIDTH		80
#define TABS_TARGET		30

/* The names' size, the room kept left of a name, and the size of the close mark and the "+", in units. */
#define TABS_TEXT_PX		13U
#define TABS_TEXT_LEFT		10
#define TABS_ICON		16

/* A lit ground's inset from its tab and its corner, and the underline's thickness. */
#define TABS_GROUND_INSET	3
#define TABS_GROUND_RADIUS	8.0f
#define TABS_LINE		2

/* How strong the accent of the front tab's ground is, out of 255. */
#define TABS_FRONT_ALPHA	28U

static void tabs_place(struct shell_tab_row *row);
static void tabs_draw_tab(struct shell_tab_row *row, struct kl_canvas *canvas, unsigned index);
static void tabs_draw_plus(struct shell_tab_row *row, struct kl_canvas *canvas);
static int tabs_units(const struct shell_tab_row *row, int pixels);
static void tabs_cut(char *text);

/*
 * Makes an empty row that writes its names with a text the caller keeps
 * open while the row lives (NULL draws no names).
 */
void
shell_tabs_init(
	struct shell_tab_row *row,
	struct kl_text *text)
{
	/* No tabs, no picture, nothing under the pointer. */
	memset(row, 0, sizeof(*row));
	row->text = text;
	row->scale = KL_SCALE_BASE;
	row->changed = 1;
}

/* Releases the row's picture. */
void
shell_tabs_release(
	struct shell_tab_row *row)
{
	/* The pixels are the row's own. */
	free(row->pixels);
	memset(row, 0, sizeof(*row));
}

/* Gives the height of the row in pixels at a window's scale (96ths; 0 is KL_SCALE_BASE). */
uint32_t
shell_tabs_height(
	unsigned scale)
{
	/* A window that does not tell its scale is at 100 %. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;

	/* Up to the next pixel, so that the picture covers the row's units. */
	return (uint32_t)((SHELL_TABS_HEIGHT * scale + KL_SCALE_BASE - 1U) / KL_SCALE_BASE);
}

/* Lays the row out over a window's width in pixels at its scale. */
void
shell_tabs_resize(
	struct shell_tab_row *row,
	uint32_t width,
	unsigned scale)
{
	/* A window that does not tell its scale is at 100 %. */
	if (scale == 0U)
		scale = KL_SCALE_BASE;

	/* The same size and scale change nothing. */
	if (row->width == width && row->scale == scale && row->height != 0U)
		return;

	/* The new picture's size, and the tabs laid out in it. */
	row->width = width;
	row->scale = scale;
	row->height = shell_tabs_height(scale);
	row->changed = 1;
	tabs_place(row);
}

/*
 * Says how many tabs the row has and which is in front.  Another count
 * forgets what the pointer pressed, as its tab may be another one now.
 */
void
shell_tabs_set(
	struct shell_tab_row *row,
	unsigned count,
	unsigned front)
{
	/* At most the tabs a window holds, the front one among them. */
	if (count > SHELL_TABS_MAX)
		count = SHELL_TABS_MAX;

	/* The front one among them. */
	if (count != 0U && front >= count)
		front = count - 1U;

	/* Nothing changed. */
	if (row->count == count && row->front == front)
		return;

	/* Another count: the press and the pointer's place were over other tabs. */
	if (row->count != count) {
		row->pressed.part = SHELL_TABS_NONE;
		row->hover.part = SHELL_TABS_NONE;
	}

	/* The row is laid out and drawn anew. */
	row->count = count;
	row->front = front;
	row->changed = 1;
	tabs_place(row);
}

/* Says the name a tab shows (cut to what the row keeps). */
void
shell_tabs_label(
	struct shell_tab_row *row,
	unsigned index,
	const char *label)
{
	char name[SHELL_TABS_LABEL_MAX];

	/* A tab the row does not have. */
	if (index >= SHELL_TABS_MAX)
		return;

	/* The same name draws the same picture. */
	(void)snprintf(name, sizeof(name), "%s", label);
	tabs_cut(name);
	if (strcmp(row->labels[index], name) == 0)
		return;

	/* The new name, drawn at the next drawing. */
	(void)snprintf(row->labels[index], sizeof(row->labels[index]), "%s", name);
	row->changed = 1;
}

/* Marks the picture to be drawn again (the desktop's appearance or language changed). */
void
shell_tabs_redraw(
	struct shell_tab_row *row)
{
	/* The next drawing takes the colours and words of now. */
	row->changed = 1;
}

/*
 * Finds what a point of the row (pixels from its top left corner) is on.
 * pointed says the point is the pointer's, whose tab shows its close mark;
 * a finger's is not, so that a tap near the right end of a tab not in front
 * chooses the tab and does not close it.
 */
void
shell_tabs_hit(
	const struct shell_tab_row *row,
	int x,
	int y,
	int pointed,
	struct shell_tabs_hit *hit)
{
	int across;
	int down;
	int place;
	int index;

	/* Nothing, until the point is found on something. */
	hit->part = SHELL_TABS_NONE;
	hit->index = 0U;
	if (x < 0 || y < 0 || (uint32_t)x >= row->width || (uint32_t)y >= row->height)
		return;

	/* The point in units. */
	across = tabs_units(row, x);
	down = tabs_units(row, y);
	if (down >= SHELL_TABS_HEIGHT)
		return;

	/* The "+" at the right end. */
	if (across >= row->plus) {
		hit->part = SHELL_TABS_NEW;
		return;
	}

	/* The tab under the point, in the scrolled row. */
	if (row->each <= 0)
		return;

	/* Which tab's share it is in, if any has it. */
	place = across + row->offset;
	index = place / row->each;
	if (index < 0 || (unsigned)index >= row->count)
		return;

	/* On that tab. */
	hit->part = SHELL_TABS_TAB;
	hit->index = (unsigned)index;

	/* Its close mark at its right end, where one shows. */
	if (place - index * row->each < row->each - TABS_TARGET)
		return;

	/* The front tab's, or the one under the pointer. */
	if ((unsigned)index == row->front || pointed)
		hit->part = SHELL_TABS_CLOSE;
}

/* Says the pointer moved to a point of the row. */
void
shell_tabs_motion(
	struct shell_tab_row *row,
	int x,
	int y)
{
	struct shell_tabs_hit hit;

	/* What it is over now; a change of it draws another picture. */
	shell_tabs_hit(row, x, y, 1, &hit);
	if (hit.part == row->hover.part && hit.index == row->hover.index)
		return;

	/* Lit at the next drawing. */
	row->hover = hit;
	row->changed = 1;
}

/* Says the pointer left the row. */
void
shell_tabs_leave(
	struct shell_tab_row *row)
{
	/* Nothing was under it. */
	if (row->hover.part == SHELL_TABS_NONE)
		return;

	/* The light goes out at the next drawing. */
	row->hover.part = SHELL_TABS_NONE;
	row->hover.index = 0U;
	row->changed = 1;
}

/*
 * Takes a button of the pointer (or a finger's press, as the left button
 * with pointed 0) pressed or let go at a point of the row, and gives what it
 * asks (SHELL_TABS_ACTION_*), with the tab it asks it of in *index.  The
 * pointer's left button chooses a tab as it is pressed; the close mark, the
 * "+" and the middle button's close, and a finger's choice, act when let go
 * where they were pressed.
 */
int
shell_tabs_button(
	struct shell_tab_row *row,
	int x,
	int y,
	uint32_t button,
	int pressed,
	int pointed,
	unsigned *index)
{
	struct shell_tabs_hit hit;
	struct shell_tabs_hit held;

	/* Only the left and the middle button do anything on the row. */
	*index = 0U;
	if (button != SHELL_BUTTON_LEFT && button != SHELL_BUTTON_MIDDLE)
		return SHELL_TABS_ACTION_NONE;

	/* What the point is on; the middle button does not tell the close mark from its tab. */
	shell_tabs_hit(row, x, y, pointed, &hit);
	if (button == SHELL_BUTTON_MIDDLE && hit.part == SHELL_TABS_CLOSE)
		hit.part = SHELL_TABS_TAB;

	/* A press is kept until it is let go. */
	if (pressed) {
		row->pressed = hit;
		row->pressed_button = button;

		/* The pointer's left button on another tab chooses it at once. */
		if (button == SHELL_BUTTON_LEFT && pointed && hit.part == SHELL_TABS_TAB && hit.index != row->front) {
			row->pressed.part = SHELL_TABS_NONE;
			*index = hit.index;
			return SHELL_TABS_ACTION_SWITCH;
		}

		/* Succeeded: what it asks is known when it is let go. */
		return SHELL_TABS_ACTION_NONE;
	}

	/* A release of the button that pressed, where it pressed. */
	held = row->pressed;
	row->pressed.part = SHELL_TABS_NONE;
	if (held.part == SHELL_TABS_NONE || row->pressed_button != button)
		return SHELL_TABS_ACTION_NONE;

	/* A release elsewhere does nothing. */
	if (hit.part != held.part || hit.index != held.index)
		return SHELL_TABS_ACTION_NONE;

	/* The "+" asks for a new tab. */
	*index = held.index;
	if (held.part == SHELL_TABS_NEW) {
		*index = 0U;
		if (button != SHELL_BUTTON_LEFT)
			return SHELL_TABS_ACTION_NONE;

		/* Succeeded: a new tab. */
		return SHELL_TABS_ACTION_NEW;
	}

	/* The close mark, and the middle button on a tab, close it. */
	if (held.part == SHELL_TABS_CLOSE || button == SHELL_BUTTON_MIDDLE)
		return SHELL_TABS_ACTION_CLOSE;

	/* A finger's tap on another tab chooses it. */
	if (held.index != row->front)
		return SHELL_TABS_ACTION_SWITCH;

	/* The front tab is chosen already. */
	return SHELL_TABS_ACTION_NONE;
}

/*
 * Gives the place, among count tabs, of the tab shown when the one at closed
 * closes while it is in front: the one on its right, else the one on its
 * left (0 when no other is left).
 */
unsigned
shell_tabs_after_close(
	unsigned count,
	unsigned closed)
{
	/* The right neighbor, where there is one. */
	if (closed + 1U < count)
		return closed + 1U;

	/* A row with no other tab has no neighbor. */
	if (closed == 0U)
		return 0U;

	/* Succeeded: the left neighbor. */
	return closed - 1U;
}

/* Forgets what the pointer or a finger presses (its release does nothing). */
void
shell_tabs_cancel(
	struct shell_tab_row *row)
{
	/* No press is held. */
	row->pressed.part = SHELL_TABS_NONE;
}

/*
 * Draws the row's picture anew when it changed, and gives it (NULL when it
 * did not change, or memory ran out; row->pixels is the latest picture).
 */
const uint32_t *
shell_tabs_draw(
	struct shell_tab_row *row)
{
	const struct kl_theme *theme;
	struct kl_canvas canvas;
	struct kl_rect pixels;
	struct kl_rect whole;
	struct kl_rect area;
	uint32_t *grown;
	size_t count;
	unsigned index;
	int error;

	/* Nothing to draw, or nowhere to draw it. */
	if (!row->changed || row->width == 0U || row->height == 0U)
		return NULL;

	/* Memory for the row at its size in pixels. */
	count = (size_t)row->width * (size_t)row->height;
	if (count > row->pixel_count) {
		grown = realloc(row->pixels, count * sizeof(uint32_t));
		if (grown == NULL) {
			printf("ZBROWSER ERROR tabs-draw width=%u\n", (unsigned)row->width);
			fflush(stdout);
			return NULL;
		}

		/* The larger picture is the row's now. */
		row->pixels = grown;
		row->pixel_count = count;
	}

	/* The canvas over it, in the row's units. */
	error = kl_canvas_init(&canvas, row->pixels, (size_t)row->width, (int)row->width, (int)row->height);
	if (error != 0) {
		printf("ZBROWSER ERROR tabs-draw error=%d\n", error);
		fflush(stdout);
		return NULL;
	}

	/* Drawn in units at the window's scale, in the desktop's colours. */
	kl_canvas_set_scale(&canvas, row->scale);
	theme = kl_theme_default();

	/* The ground: opaque, as it lies over nothing of the page, with the panel over it and a line at the foot. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = (int)row->width;
	pixels.height = (int)row->height;
	kl_canvas_logical(&canvas, &pixels, &whole);
	kl_canvas_fill(&canvas, &whole, theme->ground_top | 0xff000000U);
	kl_canvas_fill(&canvas, &whole, theme->panel);
	area.x = 0;
	area.y = SHELL_TABS_HEIGHT - 1;
	area.width = whole.width;
	area.height = 1;
	kl_canvas_fill(&canvas, &area, theme->separator);

	/* The tabs, cut at the "+" when the row is scrolled. */
	area.x = 0;
	area.y = 0;
	area.width = row->plus;
	area.height = SHELL_TABS_HEIGHT;
	kl_canvas_clip_push(&canvas, &area);
	for (index = 0U; index < row->count; index++)
		tabs_draw_tab(row, &canvas, index);

	/* The whole row again. */
	kl_canvas_clip_pop(&canvas);

	/* The "+". */
	tabs_draw_plus(row, &canvas);
	kl_canvas_release(&canvas);

	/* Succeeded: the picture holds the row as it is. */
	row->changed = 0;
	return row->pixels;
}

/*
 * Writes the name a tab shows for a page: its title, else its location's
 * host, else the words for a new tab (the view gives the location as the
 * title of a page without one).
 */
void
shell_tabs_name(
	const char *title,
	const char *url,
	char *out,
	size_t size)
{
	const char *host;
	const char *words;
	const char *at;
	size_t length;

	/* The title, when the page has one of its own. */
	if (title != NULL && title[0] != '\0' && (url == NULL || strcmp(title, url) != 0)) {
		(void)snprintf(out, size, "%s", title);
		tabs_cut(out);
		return;
	}

	/* The host, between "//" and the path, without a user's name before it. */
	host = NULL;
	if (url != NULL)
		host = strstr(url, "://");

	/* The label's bytes, from none. */
	length = 0U;
	if (host != NULL) {
		host += 3;
		length = strcspn(host, "/?#");
		at = memchr(host, '@', length);
		if (at != NULL) {
			length -= (size_t)(at + 1 - host);
			host = at + 1;
		}
	}

	/* The host, when the location has one. */
	if (length != 0U) {
		(void)snprintf(out, size, "%.*s", (int)length, host);
		tabs_cut(out);
		return;
	}

	/* A page without either: a new tab, in the desktop's words where they are. */
	words = kl_tr("New Tab");
	if (words == NULL)
		words = "New Tab";

	/* Succeeded: the words, cut to what the row keeps. */
	(void)snprintf(out, size, "%s", words);
	tabs_cut(out);
}

/* Lays the tabs out in the row's width, and scrolls so that the front one shows. */
static void
tabs_place(
	struct shell_tab_row *row)
{
	int total;
	int left;
	int right;

	/* The row in units, and the "+" at its right end. */
	row->units = tabs_units(row, (int)row->width);
	row->plus = row->units - TABS_TARGET;
	if (row->plus < 0)
		row->plus = 0;

	/* Each tab's share. */
	row->each = TABS_MAX_WIDTH;
	if (row->count != 0U)
		row->each = row->plus / (int)row->count;

	/* No wider than a tab is ever drawn. */
	if (row->each > TABS_MAX_WIDTH)
		row->each = TABS_MAX_WIDTH;

	/* Not below the width a name can be read in (the row is scrolled then). */
	if (row->each < TABS_MIN_WIDTH)
		row->each = TABS_MIN_WIDTH;

	/* A row that holds them all is not scrolled. */
	total = row->each * (int)row->count;
	if (total <= row->plus) {
		row->offset = 0;
		return;
	}

	/* The scroll kept as it was, within its range, then moved until the front tab shows (its left end first). */
	if (row->offset > total - row->plus)
		row->offset = total - row->plus;

	/* Never before the first tab. */
	if (row->offset < 0)
		row->offset = 0;

	/* The front tab's place in the row. */
	left = row->each * (int)row->front;
	right = left + row->each;
	if (right > row->offset + row->plus)
		row->offset = right - row->plus;

	/* Its left end, when the row is narrower than it. */
	if (left < row->offset)
		row->offset = left;
}

/* Draws one tab: its ground where lit, its name, the front one's underline, and its close mark where it shows. */
static void
tabs_draw_tab(
	struct shell_tab_row *row,
	struct kl_canvas *canvas,
	unsigned index)
{
	const struct kl_theme *theme;
	struct kl_text_line line;
	struct kl_rect under;
	kl_color color;
	const char *label;
	int hovered;
	int front;
	int width;
	int room;
	int drawn;
	int left;
	int text;

	/* A tab scrolled out of sight is not drawn. */
	left = row->each * (int)index - row->offset;
	if (left + row->each <= 0 || left >= row->plus)
		return;

	/* What lights it. */
	theme = kl_theme_default();
	front = index == row->front;
	hovered = row->hover.part != SHELL_TABS_NONE && row->hover.part != SHELL_TABS_NEW && row->hover.index == index;

	/* The ground: the accent's for the front tab, the hover's for one under the pointer. */
	if (front) {
		color = (theme->accent & 0x00ffffffU) | (TABS_FRONT_ALPHA << 24);
		kl_canvas_round(canvas, (float)(left + TABS_GROUND_INSET), (float)TABS_GROUND_INSET,
		    (float)(row->each - 2 * TABS_GROUND_INSET), (float)(SHELL_TABS_HEIGHT - 2 * TABS_GROUND_INSET),
		    TABS_GROUND_RADIUS, color);
	} else if (hovered) {
		kl_canvas_round(canvas, (float)(left + TABS_GROUND_INSET), (float)TABS_GROUND_INSET,
		    (float)(row->each - 2 * TABS_GROUND_INSET), (float)(SHELL_TABS_HEIGHT - 2 * TABS_GROUND_INSET),
		    TABS_GROUND_RADIUS, theme->hover);
	}

	/* The name: centred when it fits clear of the close mark, else from the left and cut with an ellipsis. */
	label = row->labels[index];
	if (row->text != NULL) {
		color = theme->text_secondary;
		if (front)
			color = theme->accent_text;

		/* The label's place in the tab, across and down. */
		kl_text_metrics(row->text, TABS_TEXT_PX, &line);
		width = kl_text_width(row->text, label, strlen(label), TABS_TEXT_PX, 0);
		room = row->each - TABS_TEXT_LEFT - TABS_TARGET;
		text = left + TABS_TEXT_LEFT;
		if (width <= row->each - 2 * TABS_TARGET) {
			text = left + (row->each - width) / 2;
			room = width;
		}

		/* The label, cut to its room. */
		drawn = kl_text_draw_fit(row->text, canvas, text, (SHELL_TABS_HEIGHT - line.height) / 2 + line.ascent, label,
		    TABS_TEXT_PX, 0, room, color);

		/* The front tab's underline, under its name. */
		if (front) {
			under.x = text;
			under.y = SHELL_TABS_HEIGHT - 1 - TABS_LINE;
			under.width = drawn;
			under.height = TABS_LINE;
			kl_canvas_fill(canvas, &under, theme->accent);
		}
	}

	/* The close mark, on the front tab and the one under the pointer, lit while the pointer is on it. */
	if (!front && !hovered)
		return;

	/* Its ground, lit under the pointer. */
	if (hovered && row->hover.part == SHELL_TABS_CLOSE) {
		kl_canvas_round(canvas, (float)(left + row->each - TABS_TARGET + TABS_GROUND_INSET),
		    (float)TABS_GROUND_INSET, (float)(TABS_TARGET - 2 * TABS_GROUND_INSET),
		    (float)(SHELL_TABS_HEIGHT - 2 * TABS_GROUND_INSET), (float)(TABS_TARGET / 2 - TABS_GROUND_INSET), theme->hover);
	}

	/* The mark itself. */
	kl_icon_draw(canvas, KL_ICON_CLOSE, (float)(left + row->each - TABS_TARGET + (TABS_TARGET - TABS_ICON) / 2),
	    (float)(SHELL_TABS_HEIGHT - TABS_ICON) / 2.0f, (float)TABS_ICON, theme->text_secondary);
}

/* Draws the "+" at the right end, lit while the pointer is on it. */
static void
tabs_draw_plus(
	struct shell_tab_row *row,
	struct kl_canvas *canvas)
{
	const struct kl_theme *theme;

	/* A row with no room for it (a window narrower than it) draws it cut at the right edge. */
	theme = kl_theme_default();
	if (row->hover.part == SHELL_TABS_NEW) {
		kl_canvas_round(canvas, (float)(row->plus + TABS_GROUND_INSET), (float)TABS_GROUND_INSET,
		    (float)(TABS_TARGET - 2 * TABS_GROUND_INSET), (float)(SHELL_TABS_HEIGHT - 2 * TABS_GROUND_INSET),
		    TABS_GROUND_RADIUS, theme->hover);
	}

	/* The mark itself. */
	kl_icon_draw(canvas, KL_ICON_PLUS, (float)(row->plus + (TABS_TARGET - TABS_ICON) / 2),
	    (float)(SHELL_TABS_HEIGHT - TABS_ICON) / 2.0f, (float)TABS_ICON, theme->text_secondary);
}

/* Turns a distance in pixels into units at the row's scale. */
static int
tabs_units(
	const struct shell_tab_row *row,
	int pixels)
{
	/* 96 over the scale, down to the unit. */
	return (int)(((int64_t)pixels * KL_SCALE_BASE) / (int64_t)row->scale);
}

/* Cuts a text written into a buffer back to the start of a character, when its last one was cut. */
static void
tabs_cut(
	char *text)
{
	size_t length;
	size_t start;
	unsigned char lead;
	size_t need;

	/* The start of the last character (its first byte is not a continuation byte). */
	length = strlen(text);
	if (length == 0U)
		return;

	/* Back over the continuation bytes. */
	start = length - 1U;
	while (start > 0U && ((unsigned char)text[start] & 0xc0U) == 0x80U)
		start--;

	/* How many bytes that character has by its first. */
	lead = (unsigned char)text[start];
	need = 1U;
	if ((lead & 0xe0U) == 0xc0U)
		need = 2U;
	else if ((lead & 0xf0U) == 0xe0U)
		need = 3U;
	else if ((lead & 0xf8U) == 0xf0U)
		need = 4U;

	/* A character missing bytes is taken off whole. */
	if (length - start < need)
		text[start] = '\0';
}
