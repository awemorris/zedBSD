/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts the pages of the system indicator's popup are drawn with, and
 * the list of a pane's places: the card, the switch, the slider, the bar of
 * a fraction, the heading, the row of a list and the button (status-page.h).
 *
 * The card, the switch, the slider and the bar are given their places in the
 * plane.  The heading, the row and the button are given theirs in a pane's
 * contents and draw nothing when none of them is in the part of the pane
 * that is seen; one seen in part is drawn whole and cut by the frame.
 *
 * The accent's colours are drawn as they are: the fill under things and for
 * what is on, and the one that reads on the ground for words and icons.
 * The other colours are the light appearance's; the glass turns them over in
 * the dark one.  Only the event loop's thread calls these, and nothing here
 * keeps state.
 */

#include "glass.h"
#include "status-page.h"

#include <errno.h>
#include <stddef.h>

/* The corners of a place that takes a press, of a row and of a button. */
#define STATUS_PLACE_RADIUS	9

/* The switch: its size and its knob. */
#define STATUS_SWITCH_WIDTH	52
#define STATUS_SWITCH_HEIGHT	32
#define STATUS_SWITCH_KNOB	26

/* The slider's line, and the bar of a fraction with its corners. */
#define STATUS_LINE_HEIGHT	8
#define STATUS_BAR_HEIGHT	6
#define STATUS_BAR_RADIUS	3.0f

/* A heading's words from its left, and their baseline from its top. */
#define STATUS_HEADING_LEFT	10
#define STATUS_HEADING_BASELINE	19

/*
 * A row: its icon from the left and its size, the name's start with and
 * without one, the mark from the right and its size, the word from the right
 * and from the mark, and the name from what stands right of it.
 */
#define STATUS_ICON_LEFT	10
#define STATUS_ICON_SIDE	20
#define STATUS_NAME_LEFT	40
#define STATUS_NAME_ALONE	12
#define STATUS_MARK_RIGHT	10
#define STATUS_MARK_SIDE	16
#define STATUS_WORD_RIGHT	12
#define STATUS_WORD_GAP		6
#define STATUS_NAME_GAP		8

/* A line's baseline below the middle of a row or a button. */
#define STATUS_BASELINE_DROP	5

/* What a button is wider than its words. */
#define STATUS_BUTTON_PADDING	28

/* The colour of names and titles. */
const float kwl_status_ink[4] = { 0.12f, 0.16f, 0.24f, 1.0f };

/* The colour of the words that say a state, and of headings and marks. */
const float kwl_status_soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };

/* The colour of what needs attention or failed. */
const float kwl_status_warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };

static int status_draw_seen(const struct kwl_status_area *area, int32_t top, int32_t height);
static int status_draw_hover(struct kwl_server *server, const struct kwl_status_area *area, int32_t x, int32_t y, int32_t width, int32_t height);
static void status_draw_accent_fill(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width, int32_t height, float radius, float alpha);
static void status_draw_accent_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, float alpha);

/*
 * Adds a place that takes a press to a pane's list, with no flags and the
 * corners of a row; returns 0, or ENOSPC when the list is full and nothing
 * is changed.
 */
int
kwl_status_list_add(
	struct kwl_status_list *list,
	unsigned action,
	unsigned index,
	const char *name,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct kwl_status_item *item;

	/* Refuses a place past the most a pane has. */
	if (list->count >= KWL_STATUS_ITEMS)
		return ENOSPC;

	/* What the place does, and to which of the page's things. */
	item = &list->items[list->count];
	item->action = action;
	item->index = index;
	item->flags = 0U;
	item->name = name;

	/* Where it stands in the pane's contents. */
	item->rect.x = x;
	item->rect.y = y;
	item->rect.width = width;
	item->rect.height = height;
	item->radius = STATUS_PLACE_RADIUS;

	/* Counts it among the pane's places. */
	list->count++;

	/* Succeeded: the place is the list's last. */
	return 0;
}

/*
 * Draws a card at a place of the plane: white, or filled with the accent
 * when lit, whose words and icons the caller draws in the accent's ink.
 */
void
kwl_status_draw_card(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	unsigned lit)
{
	/* A lit card is the accent alone, with no white over or under it. */
	if (lit != 0U) {
		status_draw_accent_fill(server, command, x, y, width, height, (float)KWL_STATUS_CARD_RADIUS, 1.0f);
		return;
	}

	/* The card of the popup's ground. */
	kwl_status_draw_plate(server, command, x, y, width, height, (float)KWL_STATUS_CARD_RADIUS);
}

/*
 * Draws the empty card the pages and the frame put their words on: white on
 * the light ground, and in the dark appearance a grey lighter than the
 * ground, where the glass's own remapping of white would make it black.
 */
void
kwl_status_draw_plate(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	float radius)
{
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 0.92f };
	static const float grey[4] = { 0.20f, 0.24f, 0.30f, 1.0f };
	unsigned kept;

	/* The dark appearance's, drawn as it is. */
	if (server->dark) {
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)height, radius, grey);
		kwl_accent_done(server, kept);
		return;
	}

	/* The light one's. */
	glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)height, radius, white);
}

/*
 * Draws a switch with its top left at a place of the plane: on or off, and
 * faint when it cannot be used.
 */
void
kwl_status_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	unsigned on,
	unsigned usable)
{
	float pill[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float fade;
	int32_t inset;
	int32_t knob;
	unsigned kept;

	/* The pill is the accent when on, drawn as it is with its knob. */
	kept = server->keep_colours;
	if (on != 0U) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, pill);
		kept = kwl_accent_as_is(server);
	}

	/* Faint when it cannot be used. */
	fade = 1.0f;
	if (usable == 0U)
		fade = 0.35f;
	pill[3] *= fade;
	white[3] *= fade;

	/* Draws the pill. */
	glass_draw_solid(server, command, (float)x, (float)y, (float)STATUS_SWITCH_WIDTH, (float)STATUS_SWITCH_HEIGHT, (float)STATUS_SWITCH_HEIGHT / 2.0f, pill);

	/* The knob stands at the left, or at the right when on. */
	inset = (STATUS_SWITCH_HEIGHT - STATUS_SWITCH_KNOB) / 2;
	knob = x + inset;
	if (on != 0U)
		knob = x + STATUS_SWITCH_WIDTH - inset - STATUS_SWITCH_KNOB;
	glass_draw_solid(server, command, (float)knob, (float)(y + inset), (float)STATUS_SWITCH_KNOB, (float)STATUS_SWITCH_KNOB, (float)STATUS_SWITCH_KNOB / 2.0f, white);

	/* The accent's colours given back. */
	kwl_accent_done(server, kept);
}

/*
 * Draws a slider in its track, a rectangle of the plane as high as its
 * knob: the line in the middle, filled up to the knob, and the knob at the
 * value (0 to 100).  It is faint when it cannot be used.
 */
void
kwl_status_draw_slider(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_rect *track,
	unsigned value,
	unsigned usable)
{
	static const float line[4] = { 0.62f, 0.66f, 0.72f, 0.55f };
	float edge[4] = { 0.12f, 0.16f, 0.24f, 0.25f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float fill[4];
	float fade;
	int32_t middle;
	int32_t knob;
	int32_t top;
	int32_t filled;
	unsigned kept;

	/* The accent, the knob and its edge are faint when it cannot be used. */
	fade = 1.0f;
	if (usable == 0U)
		fade = 0.35f;
	edge[3] *= fade;
	white[3] *= fade;

	/* The line across the middle of the track. */
	middle = track->y + track->height / 2;
	glass_draw_solid(server, command, (float)track->x, (float)(middle - STATUS_LINE_HEIGHT / 2), (float)track->width, (float)STATUS_LINE_HEIGHT, (float)STATUS_LINE_HEIGHT / 2.0f, line);

	/* Where the knob stands, and the filled part up to its middle. */
	knob = kwl_status_slider_knob(track, value);
	top = middle - KWL_STATUS_KNOB / 2;
	filled = knob - track->x + KWL_STATUS_KNOB / 2;

	/* The accent, drawn as it is with the knob (white in the dark appearance too). */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, fill);
	kept = kwl_accent_as_is(server);

	/* The filled part, the knob's edge one unit around it, and the knob. */
	glass_draw_solid(server, command, (float)track->x, (float)(middle - STATUS_LINE_HEIGHT / 2), (float)filled, (float)STATUS_LINE_HEIGHT, (float)STATUS_LINE_HEIGHT / 2.0f, fill);
	glass_draw_solid(server, command, (float)knob - 1.0f, (float)top - 1.0f, (float)KWL_STATUS_KNOB + 2.0f, (float)KWL_STATUS_KNOB + 2.0f, (float)KWL_STATUS_KNOB / 2.0f + 1.0f, edge);
	glass_draw_solid(server, command, (float)knob, (float)top, (float)KWL_STATUS_KNOB, (float)KWL_STATUS_KNOB, (float)KWL_STATUS_KNOB / 2.0f, white);

	/* The accent's colours given back. */
	kwl_accent_done(server, kept);
}

/*
 * Draws a bar at a place of the plane, filled with the accent to a fraction
 * of its width; a fraction below 0 is 0 and one above 1 is 1.
 */
void
kwl_status_draw_bar(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width,
	float fraction)
{
	static const float ground[4] = { 0.62f, 0.66f, 0.72f, 0.55f };
	float filled[4];
	unsigned kept;

	/* The ground the whole width. */
	glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)STATUS_BAR_HEIGHT, STATUS_BAR_RADIUS, ground);

	/* Nothing filled at 0, below it, or at what is not a number. */
	if (!(fraction > 0.0f))
		return;

	/* A fraction past the whole is the whole. */
	if (fraction > 1.0f)
		fraction = 1.0f;

	/* The filled part, the accent drawn as it is. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, filled);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x, (float)y, (float)width * fraction, (float)STATUS_BAR_HEIGHT, STATUS_BAR_RADIUS, filled);
	kwl_accent_done(server, kept);
}

/*
 * Draws a list's heading at a height of a pane's contents.
 */
void
kwl_status_draw_heading(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	int32_t y,
	const char *text)
{
	int32_t top;
	int seen;

	/* Draws nothing of a heading out of sight. */
	top = area->y + y;
	seen = status_draw_seen(area, top, KWL_STATUS_HEADING);
	if (!seen)
		return;

	/* The words, cut as far from the right as they start from the left. */
	glass_draw_text(server, command, SIZE_BAR, area->x + STATUS_HEADING_LEFT, top + STATUS_HEADING_BASELINE, text, area->width - 2 * STATUS_HEADING_LEFT, kwl_status_soft);
}

/*
 * Draws a row of a list in its rectangle of a pane's contents: an icon, a
 * name, a word at the right, and a mark after it or the check of the chosen
 * row.  A row without a name is nothing.
 */
void
kwl_status_draw_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct kwl_status_rect *rect,
	const struct kwl_status_row *row)
{
	static const float light[4] = { 0.12f, 0.16f, 0.24f, 0.08f };
	float name_colour[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	float check_colour[4];
	float alpha;
	int32_t left;
	int32_t top;
	int32_t baseline;
	int32_t word_end;
	int32_t name_end;
	int32_t name_x;
	int32_t limit;
	int32_t word_width;
	int32_t check_width;
	int32_t check_x;
	int32_t mark_x;
	unsigned kept;
	int seen;
	int hovered;

	/* A row without a name has nothing to show. */
	if (row->name == NULL)
		return;

	/* Draws nothing of a row out of sight. */
	left = area->x + rect->x;
	top = area->y + rect->y;
	seen = status_draw_seen(area, top, rect->height);
	if (!seen)
		return;

	/* The chosen row's pale ground of the accent, a little inside it. */
	if (row->chosen != 0U)
		status_draw_accent_fill(server, command, left + 2, top + 2, rect->width - 4, rect->height - 4, (float)STATUS_PLACE_RADIUS, 0.16f);

	/* A row that can be used lights under the pointer. */
	if (row->faint == 0U) {
		hovered = status_draw_hover(server, area, left, top, rect->width, rect->height);
		if (hovered)
			glass_draw_solid(server, command, (float)left, (float)top, (float)rect->width, (float)rect->height, (float)STATUS_PLACE_RADIUS, light);
	}

	/* What cannot be used has a faint name and icon. */
	alpha = 1.0f;
	if (row->faint != 0U)
		alpha = 0.45f;
	name_colour[3] = alpha;

	/* With nothing after them, the word and the name end the same way from the right. */
	baseline = top + rect->height / 2 + STATUS_BASELINE_DROP;
	word_end = left + rect->width - STATUS_WORD_RIGHT;
	name_end = word_end;
	check_width = 0;
	check_x = 0;
	mark_x = 0;

	/* The chosen row's check takes the right end (a font without it draws none); else the mark does. */
	if (row->chosen != 0U) {
		check_width = glass_glyph_advance(server, SIZE_BAR, GLASS_CHECK_GLYPH);
		if (check_width > 0) {
			check_x = word_end - check_width;
			word_end = check_x - STATUS_WORD_GAP;
			name_end = check_x - STATUS_NAME_GAP;
		}
	} else if (row->mark != (unsigned)GLASS_ICON_COUNT) {
		mark_x = left + rect->width - STATUS_MARK_RIGHT - STATUS_MARK_SIDE;
		word_end = mark_x - STATUS_WORD_GAP;
		name_end = mark_x - STATUS_NAME_GAP;
	}

	/* The word takes at most half the row, which leaves the name its room. */
	word_width = 0;
	if (row->word != NULL) {
		word_width = glass_text_width(server, SIZE_BAR, row->word);
		if (word_width > rect->width / 2)
			word_width = rect->width / 2;
		name_end = word_end - word_width - STATUS_NAME_GAP;
	}

	/* The icon, and the name after it. */
	name_x = left + STATUS_NAME_ALONE;
	if (row->icon != (unsigned)GLASS_ICON_COUNT) {
		status_draw_accent_icon(server, command, row->icon, left + STATUS_ICON_LEFT, top + (rect->height - STATUS_ICON_SIDE) / 2, alpha);
		name_x = left + STATUS_NAME_LEFT;
	}

	/* The name, cut before what stands right of it. */
	limit = name_end - name_x;
	if (limit < 0)
		limit = 0;
	glass_draw_text(server, command, SIZE_BAR, name_x, baseline, row->name, limit, name_colour);

	/* The word at the right. */
	if (row->word != NULL)
		glass_draw_text(server, command, SIZE_BAR, word_end - word_width, baseline, row->word, word_width, kwl_status_soft);

	/* The chosen row's check, in the accent. */
	if (check_width > 0) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, check_colour);
		kept = kwl_accent_as_is(server);
		glass_draw_glyph(server, command, SIZE_BAR, GLASS_CHECK_GLYPH, check_x, baseline, check_colour);
		kwl_accent_done(server, kept);
	}

	/* Another row's mark. */
	if (row->chosen == 0U && row->mark != (unsigned)GLASS_ICON_COUNT)
		glass_draw_icon(server, command, row->mark, mark_x, top + (rect->height - STATUS_MARK_SIDE) / 2, (unsigned)STATUS_MARK_SIDE, kwl_status_soft);
}

/*
 * Draws a button in its rectangle of a pane's contents: a pale ground of
 * the accent, darker under the pointer, and its words in the middle.
 */
void
kwl_status_draw_button(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct kwl_status_rect *rect,
	const char *text)
{
	float words[4];
	float ground;
	int32_t left;
	int32_t top;
	unsigned kept;
	int seen;
	int hovered;

	/* Draws nothing of a button out of sight. */
	left = area->x + rect->x;
	top = area->y + rect->y;
	seen = status_draw_seen(area, top, rect->height);
	if (!seen)
		return;

	/* The ground is stronger under the pointer. */
	ground = 0.14f;
	hovered = status_draw_hover(server, area, left, top, rect->width, rect->height);
	if (hovered)
		ground = 0.24f;
	status_draw_accent_fill(server, command, left, top, rect->width, rect->height, (float)STATUS_PLACE_RADIUS, ground);

	/* The words, in the accent that reads on the ground. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, words);
	kept = kwl_accent_as_is(server);
	glass_draw_text_centred(server, command, SIZE_BAR, left + rect->width / 2, top + rect->height / 2 + STATUS_BASELINE_DROP, text, rect->width, words);
	kwl_accent_done(server, kept);
}

/*
 * Gives the width a button with these words takes.
 */
int32_t
kwl_status_button_width(
	struct kwl_server *server,
	const char *text)
{
	int32_t words;

	/* The words' width and the room about them. */
	words = glass_text_width(server, SIZE_BAR, text);
	return words + STATUS_BUTTON_PADDING;
}

/* Tells whether any of what stands from a top, a height down, is in the seen part of a pane. */
static int
status_draw_seen(
	const struct kwl_status_area *area,
	int32_t top,
	int32_t height)
{
	/* It ends above the seen part. */
	if (top + height <= area->top)
		return 0;

	/* It starts below the seen part. */
	if (top >= area->top + area->height)
		return 0;

	/* Some of it is seen. */
	return 1;
}

/*
 * Records the hover probe of what is seen of a place in a pane and tells
 * whether the pointer is on it; the part cut off by the pane does not take
 * the pointer.  The place is at least partly seen.
 */
static int
status_draw_hover(
	struct kwl_server *server,
	const struct kwl_status_area *area,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	int32_t first;
	int32_t last;

	/* The place's rows of the plane, cut to the seen part. */
	first = y;
	if (first < area->top)
		first = area->top;
	last = y + height;
	if (last > area->top + area->height)
		last = area->top + area->height;

	/* A move of the pointer into or out of this redraws. */
	kwl_hover_probe(server, x, first, width, last - first);

	/* The pointer beside it. */
	if (server->pointer_x < x || server->pointer_x >= x + width)
		return 0;

	/* The pointer above or below it. */
	if (server->pointer_y < first || server->pointer_y >= last)
		return 0;

	/* The pointer is on it. */
	return 1;
}

/* Fills a rounded place of the plane with the accent's fill at an opacity, drawn as it is. */
static void
status_draw_accent_fill(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	float radius,
	float alpha)
{
	float fill[4];
	unsigned kept;

	/* The accent's colour for the appearance, and the shape in it. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, alpha, fill);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)height, radius, fill);
	kwl_accent_done(server, kept);
}

/* Draws a row's icon in the accent that reads on the ground, at an opacity. */
static void
status_draw_accent_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned icon,
	int32_t x,
	int32_t y,
	float alpha)
{
	float colour[4];
	unsigned kept;

	/* The accent's colour for the appearance, and the icon in it. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, alpha, colour);
	kept = kwl_accent_as_is(server);
	glass_draw_icon(server, command, icon, x, y, (unsigned)STATUS_ICON_SIDE, colour);
	kwl_accent_done(server, kept);
}
