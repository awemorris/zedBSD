/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calendars in the sidebar (side.h): this computer's and each account's,
 * each account's under its address with its mark, a click showing or hiding
 * one, and the row that adds an account.
 *
 * A "+" by this computer's heading makes a folder of its own, its name typed
 * in a field in the column.  A row's "…", a right click or a long press
 * opens the calendar's menu, drawn in the window after the rest of the
 * frame: a new name (a folder of the user's), its color, its alerts and
 * deleting it (a folder of the user's), which is asked first.
 */

#include "side.h"

#include "editor.h"
#include "labels.h"
#include "model.h"
#include "undo.h"
#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The sidebar's measures: a row, from row to row, a heading, the room under the last and an account's mark. */
#define CAL_SIDE_ROW		32
#define CAL_SIDE_STEP		34
#define CAL_SIDE_HEADING	30
#define CAL_SIDE_BOTTOM		8
#define CAL_SIDE_MARK		24

/* A row's "…" and the heading's "+", a field, the two lines under a field and a quiet calendar's mark. */
#define CAL_SIDE_MORE		24
#define CAL_SIDE_FIELD		30
#define CAL_SIDE_MESSAGE	30
#define CAL_SIDE_QUIET		14

/* The menu: its width, a row, its padding and a color's cell (four across). */
#define CAL_MENU_WIDTH		220
#define CAL_MENU_ROW		32
#define CAL_MENU_PAD		6
#define CAL_MENU_CELL		52
#define CAL_MENU_ACROSS		4U

/* The menu's items; a color's is SIDE_MENU_COLOR and its number. */
#define SIDE_MENU_RENAME	0
#define SIDE_MENU_COLOR		1
#define SIDE_MENU_OWN		(SIDE_MENU_COLOR + (int)CAL_PALETTE)
#define SIDE_MENU_QUIET		(SIDE_MENU_OWN + 1)
#define SIDE_MENU_DELETE	(SIDE_MENU_OWN + 2)
#define SIDE_MENU_ALL		(SIDE_MENU_OWN + 3)
#define SIDE_MENU_ITEMS		(SIDE_MENU_OWN + 4)

/* The card shown while a copy of a calendar runs. */
#define SIDE_ALL_WIDTH		280
#define SIDE_ALL_HEIGHT		104

/* The check in a filled box. */
#define CAL_COLOR_WHITE		KL_RGB(0xffffff)

static void side_calendar_row(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y, size_t index, const struct cal_calendar *calendar, const char *name, kl_color color, int shown);
static void side_row_more(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, const struct kl_rect *row, size_t index, const char *key, int lit);
static void side_quiet_mark(const struct kl_style *style, float x, float y);
static void side_add_calendar(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y);
static int side_name_field(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y);
static void side_name_start(struct cal_view *view, int naming, unsigned list, const char *name);
static void side_name_stop(struct cal_view *view, struct kl_ui *ui);
static void side_name_submit(struct cal_view *view, uint64_t now_us);
static void side_renamed(struct cal_view *view, const char *was, unsigned old, unsigned now);
static void side_menu_open(struct cal_view *view, const char *key, size_t index, const struct kl_rect *row);
static size_t side_menu_items(const struct cal_view *view, int items[SIDE_MENU_ITEMS]);
static void side_menu_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static void side_menu_place(const struct cal_view *view, int width, int height, int wide, size_t count, struct kl_rect *card);
static int side_menu_wide(const struct cal_view *view, const struct kl_style *style);
static void side_menu_item(const struct cal_view *view, const struct kl_style *style, int item, const struct kl_rect *rect);
static void side_menu_act(struct cal_view *view, int item);
static int side_all_can(const struct cal_view *view, size_t index);
static void side_all_ask(struct cal_view *view, size_t index);
static void side_all_question(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *window);
static void side_all_running(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, int width, int height);
static void side_all_end(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *window);
static void side_all_month(char *text, size_t size, const char *day);
static int side_quiet(const struct cal_view *view, size_t index);
static void side_ask_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
static void side_remove(struct cal_view *view, unsigned list, uint64_t now_us);
static int side_point_in(const struct kl_rect *rect, double x, double y);
static void side_account_heading(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y, size_t index, uint64_t now_us);
static void side_offline_mark(struct kl_canvas *canvas, float x, float y, kl_color color);
static unsigned side_hit(struct kl_ui *ui, const struct kl_rect *region, uint32_t id, uint32_t index, const struct kl_rect *rect);

/*
 * Draws the calendars of the sidebar in the room under the places: this
 * computer's, each account's under its address, and the row that adds an
 * account; under them the card of encouragement, when all fits and there is
 * room for it.
 */
void
cal_side_calendars(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	uint64_t now_us)
{
	const struct cal_calendar *calendars;
	const struct cal_account *account;
	struct kl_rect row;
	struct kl_rect tip;
	const char *line;
	unsigned lists[CAL_LOCAL_MAX];
	size_t calendar_count;
	size_t local_count;
	size_t length;
	size_t at;
	size_t i;
	unsigned hit;
	unsigned list;
	kl_color color;
	int content;
	int scrolls;
	int shown;
	int y;

	/* The calendars of the picture, the accounts' after this computer's. */
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);

	/* The height of what there is, and whether it scrolls. */
	local_count = cal_lists_sorted(lists);
	content = 3 + CAL_SIDE_HEADING + (int)local_count * CAL_SIDE_STEP + CAL_SIDE_ROW + CAL_SIDE_BOTTOM;
	if (view->side.naming == CAL_NAMING_NEW)
		content += CAL_SIDE_STEP;
	if (view->side.naming != CAL_NAMING_NONE && view->side.name_taken)
		content += CAL_SIDE_MESSAGE;
	for (at = 0; at < view->account_count; at++)
		content += CAL_SIDE_HEADING + (int)view->accounts[at].count * CAL_SIDE_STEP;
	scrolls = 0;
	if (content > region->height)
		scrolls = 1;
	kl_scroll_set_size(&view->side_scroll, (double)region->width, (double)content, (double)region->width, (double)region->height);
	if (scrolls)
		kl_ui_scroll_region(ui, CAL_ID_SIDE, region, &view->side_scroll);
	kl_canvas_clip_push(style->canvas, region);

	/* This computer's calendars: a box of its color each, filled while shown; a click shows or hides it. */
	y = region->y + 3 - (int)view->side_scroll.y;
	side_add_calendar(view, ui, style, region, y);
	y = kl_sidebar_section(style, region->x + 8, y, region->width - 16, kl_tr("On This Computer"));
	for (i = 0; i < local_count; i++) {
		list = lists[i];

		/* The folder being renamed is the field. */
		if (view->side.naming == CAL_NAMING_RENAME && view->side.naming_list == list) {
			y += side_name_field(view, ui, style, region, y);
			continue;
		}
		shown = 1;
		if ((view->hidden & ((uint64_t)1 << list)) != 0U)
			shown = 0;

		/* The color the picture shows it in: the user's choice, else its own. */
		color = cal_list_color(list);
		if (calendars != NULL && list < calendar_count && calendars[list].key[0] != '\0')
			color = calendars[list].color;
		side_calendar_row(view, ui, style, region, y, list, NULL, cal_list_label(list), color, shown);
		y += CAL_SIDE_STEP;
	}

	/* A new folder's name, where it will be listed. */
	if (view->side.naming == CAL_NAMING_NEW)
		y += side_name_field(view, ui, style, region, y);

	/* Each account's calendars under its address. */
	for (at = 0; at < view->account_count; at++) {
		account = &view->accounts[at];
		side_account_heading(view, ui, style, region, y, at, now_us);
		y += CAL_SIDE_HEADING;
		for (i = account->first; i < account->first + account->count; i++) {
			if (calendars != NULL && i < calendar_count)
				side_calendar_row(view, ui, style, region, y, i, &calendars[i], calendars[i].name, calendars[i].color, calendars[i].shown);
			y += CAL_SIDE_STEP;
		}
	}

	/* The row that adds an account: the ground under the pointer, a plus and the words. */
	row.x = region->x + 8;
	row.y = y;
	row.width = region->width - 16;
	row.height = CAL_SIDE_ROW;
	hit = side_hit(ui, region, CAL_ID_ADD_LIST, 0U, &row);
	if ((hit & KL_HIT_CLICKED) != 0U)
		view->ask = CAL_ACTION_ACCOUNTS;
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)row.x + 9.0f, (float)row.y + 7.0f, 18.0f, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, row.x + 38, row.y + 21, kl_tr("Add Account..."), 14U, 0, row.width - 40, style->theme->text_secondary);

	/* The clip goes; a sidebar that scrolls shows its bar, and has no room for the card. */
	kl_canvas_clip_pop(style->canvas);
	if (scrolls) {
		(void)kl_scroll_draw_bars(&view->side_scroll, style->canvas, region, style->theme, now_us);
		return;
	}

	/* The card of encouragement at the bottom, when there is room. */
	tip.x = region->x + 12;
	tip.width = region->width - 24;
	tip.height = 122;
	tip.y = region->y + region->height - 12 - tip.height;
	if (tip.y < y + 44)
		return;
	kl_canvas_round(style->canvas, (float)tip.x, (float)tip.y, (float)tip.width, (float)tip.height, 14.0f, KL_RGBA(style->theme->accent, 22));
	kl_canvas_image(style->canvas, &view->icons[SC_ICON_STUDY], (float)tip.x + 8.0f, (float)tip.y + 6.0f, 40.0f, 40.0f, 0.0f, 1.0f);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 66, kl_tr("A more organized you"), 13U, 1, tip.width - 24, style->theme->text);
	line = kl_tr("Plan today for a brighter tomorrow.");
	length = kl_text_break(style->text, line, 12U, 0, tip.width - 24);
	(void)kl_text_draw(style->text, style->canvas, tip.x + 12, tip.y + 88, line, length, 12U, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 106, line + length, 12U, 0, tip.width - 24, style->theme->text_secondary);
}

/*
 * Draws the menu and the question over the window, after the rest of the
 * frame; a menu or a name field whose row the frame did not draw (scrolled,
 * or no sidebar) is given up.
 */
void
cal_side_menu(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct cal_side *side;

	side = &view->side;
	if (side->naming != CAL_NAMING_NONE && !side->name_seen && !side->name_focus)
		side_name_stop(view, ui);
	side->name_seen = 0;
	if (side->menu && !side->menu_seen) {
		side->menu = 0;
		view->again = 1;
	}
	side->menu_seen = 0;
	side->context = 0;

	/* The menu, else the question. */
	if (side->menu)
		side_menu_draw(view, ui, style, width, height);
	if (side->asking)
		side_ask_draw(view, ui, style, width, height, now_us);
}

/*
 * Takes a key while the menu or the question is over the window: the
 * question's own keys reach it first; the menu closes on Esc, moves with the
 * arrows and does its item on Enter or Space.
 */
int
cal_side_key(
	struct cal_view *view,
	uint32_t key)
{
	struct cal_side *side;
	int items[SIDE_MENU_ITEMS];
	size_t count;
	int last;

	side = &view->side;
	if (side->asking || view->all.state == CAL_ALL_ASK || view->all.state == CAL_ALL_END)
		return 1;
	if (!side->menu)
		return 0;

	count = side_menu_items(view, items);
	last = (int)count - 1;
	switch (key) {
	case KL_KEY_ESC:
		side->menu = 0;
		break;
	case KL_KEY_UP:
	case KL_KEY_LEFT:
		if (side->menu_at <= 0)
			side->menu_at = (int)count;
		side->menu_at--;
		break;
	case KL_KEY_DOWN:
	case KL_KEY_RIGHT:
		if (side->menu_at >= last)
			side->menu_at = -1;
		side->menu_at++;
		break;
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
	case KL_KEY_SPACE:
		if (side->menu_at >= 0 && side->menu_at <= last)
			side_menu_act(view, items[side->menu_at]);
		break;
	default:
		break;
	}
	view->again = 1;

	/* The menu had the key. */
	return 1;
}

/*
 * Takes a right click or a long press at a point: an open menu closes (the
 * press is outside it), and the menu of the row at the point opens at the
 * next frame.
 */
void
cal_side_context(
	struct cal_view *view,
	double x,
	double y)
{
	if (view->side.asking)
		return;
	view->side.menu = 0;
	view->side.context = 1;
	view->side.context_x = x;
	view->side.context_y = y;
	view->again = 1;
}

/*
 * Readies a calendar of this computer just made: shown, its alerts told and
 * its own color, as nothing is chosen for it yet.
 */
void
cal_side_made(
	struct cal_view *view,
	unsigned list)
{
	char key[CAL_KEY_ROOM];

	view->hidden &= ~((uint64_t)1 << list);
	view->quiet &= ~((uint64_t)1 << list);
	(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(list));
	cal_model_show(key, 1);
	cal_model_color_own(key);
	cal_view_keep(view, CAL_CHOICE_SHOWN, key, NULL, 1, 0);
	cal_view_keep(view, CAL_CHOICE_QUIET, key, NULL, 0, 0);
	cal_view_keep(view, CAL_CHOICE_COLOR, key, NULL, 0, -1);
	cal_log("LIST made");
}

/*
 * Clears what was chosen for a calendar of this computer whose folder is
 * gone, so that a later one of its name starts anew.
 */
void
cal_side_gone(
	struct cal_view *view,
	unsigned list)
{
	char key[CAL_KEY_ROOM];
	int there;

	there = cal_list_there(list);
	if (there)
		return;
	view->hidden &= ~((uint64_t)1 << list);
	view->quiet &= ~((uint64_t)1 << list);
	(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(list));
	cal_model_color_own(key);
	cal_view_keep(view, CAL_CHOICE_GONE, key, NULL, 0, 0);
}

/*
 * Draws the card of a copy of a whole calendar: its questions over the window,
 * and while it runs a small card at the foot of the panel (width 0: of the
 * window).
 */
void
cal_side_all(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	int width,
	int height)
{
	struct kl_rect window;

	window.x = 0;
	window.y = 0;
	window.width = width;
	window.height = height;
	view->all.card.width = 0;
	if (view->all.state == CAL_ALL_ASK)
		side_all_question(view, ui, style, &window);
	else if (view->all.state == CAL_ALL_RUNNING)
		side_all_running(view, ui, style, panel, width, height);
	else if (view->all.state == CAL_ALL_END)
		side_all_end(view, ui, style, &window);
}

/*
 * Takes what the user asked of the copy of a calendar: CAL_ALL_START with the
 * calendar's key, CAL_ALL_STOP, or 0.
 */
int
cal_view_take_all(
	struct cal_view *view,
	char *key,
	size_t size)
{
	int asked;

	asked = view->all.asked;
	view->all.asked = 0;
	if (asked == CAL_ALL_START)
		(void)snprintf(key, size, "%s", view->all.key);

	return asked;
}

/*
 * Takes how far the copy of a calendar is.  Its end is shown on the card; a
 * copy stopped shows nothing.
 */
void
cal_view_all(
	struct cal_view *view,
	const struct ca_all_state *state)
{
	if (view->all.state != CAL_ALL_RUNNING)
		return;
	view->all.progress = *state;
	view->again = 1;
	if (!state->finished)
		return;
	view->all.asked = 0;
	view->all.state = CAL_ALL_END;
	if (state->error == ECANCELED)
		view->all.state = CAL_ALL_NONE;
}

/*
 * Draws a calendar's row at y: its box, filled with a check while shown, its
 * name, the mark of quiet alerts and its "…"; a click shows or hides it and
 * leaves the choice for the window, a right click or a long press asked for
 * opens its menu.  calendar is an account's (NULL: this computer's, index
 * its list).
 */
static void
side_calendar_row(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y,
	size_t index,
	const struct cal_calendar *calendar,
	const char *name,
	kl_color color,
	int shown)
{
	struct kl_rect row;
	struct kl_rect seen;
	char key[CAL_KEY_ROOM];
	unsigned hit;
	int bottom;
	int inside;
	int quiet;
	int order;
	int width;
	int room;
	int lit;

	/* The row, its input and its calendar's key. */
	row.x = region->x + 8;
	row.y = y;
	row.width = region->width - 16;
	row.height = CAL_SIDE_ROW;
	hit = side_hit(ui, region, CAL_ID_LIST, (uint32_t)index, &row);
	if (calendar == NULL)
		(void)snprintf(key, sizeof(key), "local/%s", cal_list_name((unsigned)index));
	else
		(void)snprintf(key, sizeof(key), "%s", calendar->key);

	/* The open menu's row is where it was; a row that moved closes it. */
	if (view->side.menu) {
		order = strcmp(view->side.menu_key, key);
		if (order == 0 && view->side.menu_row.x == row.x && view->side.menu_row.y == row.y)
			view->side.menu_seen = 1;
	}

	/* A right click or a long press on the part of it that shows opens its menu. */
	if (view->side.context) {
		seen = row;
		bottom = seen.y + seen.height;
		if (bottom > region->y + region->height)
			bottom = region->y + region->height;
		if (seen.y < region->y)
			seen.y = region->y;
		seen.height = bottom - seen.y;
		inside = side_point_in(&seen, view->side.context_x, view->side.context_y);
		if (inside)
			side_menu_open(view, key, index, &row);
	}

	/* A click shows or hides it: an account's calendar in the model at once. */
	if ((hit & KL_HIT_CLICKED) != 0U) {
		shown = !shown;
		if (calendar == NULL) {
			view->hidden ^= (uint64_t)1 << index;
			cal_log("LIST %s shown=%d", cal_list_log((unsigned)index), shown);
		} else {
			cal_log("LIST calendar=%zu shown=%d", index, shown);
		}

		/* The model, the window's choice, and the whole view again. */
		cal_model_show(key, shown);
		cal_view_choose(view, key, shown);
		view->again = 1;
	}

	/* The ground under the pointer. */
	lit = 0;
	if ((hit & KL_HIT_HOT) != 0U)
		lit = 1;
	if (lit)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);

	/* The box: filled with a check while shown, an outline while hidden. */
	if (shown) {
		kl_canvas_round(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, color);
		kl_canvas_line(style->canvas, (float)row.x + 13.5f, (float)row.y + 16.0f, (float)row.x + 17.0f, (float)row.y + 19.5f, 2.0f, CAL_COLOR_WHITE);
		kl_canvas_line(style->canvas, (float)row.x + 17.0f, (float)row.y + 19.5f, (float)row.x + 22.5f, (float)row.y + 12.5f, 2.0f, CAL_COLOR_WHITE);
	} else {
		kl_canvas_round_border(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, 1.5f, color);
	}

	/* Its name, then the mark of quiet alerts, before the "…"'s room. */
	quiet = side_quiet(view, index);
	room = row.width - 40 - CAL_SIDE_MORE;
	if (quiet)
		room -= CAL_SIDE_QUIET + 6;
	(void)kl_text_draw_fit(style->text, style->canvas, row.x + 38, row.y + 21, name, 14U, 0, room, style->theme->text);
	if (quiet) {
		width = kl_text_width(style->text, name, strlen(name), 14U, 0);
		if (width > room)
			width = room;
		side_quiet_mark(style, (float)(row.x + 38 + width + 5), (float)row.y + 9.0f);
	}

	/* The "…" of its menu. */
	side_row_more(view, ui, style, region, &row, index, key, lit);
}

/*
 * Draws the "…" at a row's right: its dots show while the pointer is on the
 * row or on it, while it has the keyboard and while its menu is open; a
 * press opens the menu.
 */
static void
side_row_more(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	const struct kl_rect *row,
	size_t index,
	const char *key,
	int lit)
{
	struct kl_rect more;
	struct kl_rect none;
	double x;
	double y;
	uint32_t id;
	int pressed;
	int focused;
	int inside;
	int order;
	int at;

	/* Its place; one not all in the room takes no input. */
	more.x = row->x + row->width - CAL_SIDE_MORE - 2;
	more.y = row->y + (row->height - CAL_SIDE_MORE) / 2;
	more.width = CAL_SIDE_MORE;
	more.height = CAL_SIDE_MORE;
	if (more.y < region->y || more.y + more.height > region->y + region->height)
		return;

	/* A button for its input and the keyboard's focus alone, clipped away: the dots are drawn here. */
	id = CAL_ID_ROW_MORE + (uint32_t)index;
	memset(&none, 0, sizeof(none));
	kl_canvas_clip_push(style->canvas, &none);
	pressed = kl_icon_button(ui, style, id, 0U, &more, KL_ICON_PLUS, 0, KL_BUTTON_QUIET);
	kl_canvas_clip_pop(style->canvas);
	if (pressed)
		side_menu_open(view, key, index, row);
	kl_ui_pointer(ui, &x, &y);
	inside = side_point_in(&more, x, y);
	focused = kl_ui_has_focus(ui, id, 0U);
	order = 1;
	if (view->side.menu)
		order = strcmp(view->side.menu_key, key);
	if (!lit && !inside && !focused && order != 0)
		return;
	if (inside)
		kl_canvas_round(style->canvas, (float)more.x, (float)more.y, (float)more.width, (float)more.height, 6.0f, style->theme->hover);
	if (focused)
		kl_canvas_round_border(style->canvas, (float)more.x, (float)more.y, (float)more.width, (float)more.height, 6.0f, 1.5f, style->theme->accent);
	for (at = 0; at < 3; at++)
		kl_canvas_round(style->canvas, (float)more.x + 4.5f + (float)at * 6.0f, (float)more.y + 10.5f, 3.0f, 3.0f, 1.5f, style->theme->text_secondary);
}

/* Draws the mark of quiet alerts, a faint bell struck through, its left and top at x, y. */
static void
side_quiet_mark(
	const struct kl_style *style,
	float x,
	float y)
{
	kl_icon_draw(style->canvas, KL_ICON_BELL, x, y, (float)CAL_SIDE_QUIET, style->theme->text_faint);
	kl_canvas_line(style->canvas, x + 1.5f, y + 12.5f, x + 12.5f, y + 1.5f, 1.5f, style->theme->text_faint);
}

/*
 * Draws an account's heading at y: its address, cut before the mark at the
 * right, and the mark: "!" for something to do in Settings or changes not
 * made (a click says which), "Not found", a faint cloud offline, the
 * arrows while it synchronizes.
 */
static void
side_account_heading(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y,
	size_t index,
	uint64_t now_us)
{
	const struct cal_account *account;
	struct kl_rect mark;
	const char *words;
	unsigned hit;
	size_t length;
	int width;
	int right;
	int room;

	account = &view->accounts[index];
	right = region->x + region->width - 16;
	room = region->width - 32 - CAL_SIDE_MARK;

	/* The mark's place at the right, taking input while it means something to do. */
	mark.x = right - CAL_SIDE_MARK;
	mark.y = y;
	mark.width = CAL_SIDE_MARK;
	mark.height = CAL_SIDE_HEADING;
	if (account->mark == CAL_ACCOUNT_TROUBLE || account->mark == CAL_ACCOUNT_REFUSED) {
		hit = side_hit(ui, region, CAL_ID_ACCOUNT, (uint32_t)index, &mark);
		if ((hit & KL_HIT_CLICKED) != 0U && account->mark == CAL_ACCOUNT_TROUBLE)
			view->ask = CAL_ACTION_ACCOUNTS;
		if ((hit & KL_HIT_CLICKED) != 0U && account->mark == CAL_ACCOUNT_REFUSED)
			cal_view_troubles_show(view, account->id, now_us);
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)mark.x, (float)mark.y + 3.0f, (float)mark.width, (float)mark.width, 8.0f, style->theme->hover);
		width = kl_text_width(style->text, "!", 1U, 14U, 1);
		(void)kl_text_draw(style->text, style->canvas, mark.x + mark.width / 2 - width / 2, y + 21, "!", 1U, 14U, 1, style->theme->danger);
	}

	/* The other marks take no input. */
	if (account->mark == CAL_ACCOUNT_SYNCING)
		kl_icon_draw(style->canvas, KL_ICON_REFRESH, (float)mark.x + 5.0f, (float)y + 9.0f, 14.0f, style->theme->text_secondary);
	if (account->mark == CAL_ACCOUNT_OFFLINE)
		side_offline_mark(style->canvas, (float)mark.x + 4.0f, (float)y + 9.0f, style->theme->text_faint);
	if (account->mark == CAL_ACCOUNT_MISSING) {
		words = kl_tr("Not found");
		length = strlen(words);
		width = kl_text_width(style->text, words, length, 10U, 0);
		(void)kl_text_draw(style->text, style->canvas, right - width, y + 20, words, length, 10U, 0, style->theme->text_faint);
		room = right - width - 4 - (region->x + 16);
	}

	/* The address. */
	(void)kl_text_draw_fit(style->text, style->canvas, region->x + 16, y + 20, account->address, 11U, 1, room, style->theme->text_secondary);
}

/* Draws a small cloud, 16 by 12, its left and top at x, y. */
static void
side_offline_mark(
	struct kl_canvas *canvas,
	float x,
	float y,
	kl_color color)
{
	kl_canvas_round(canvas, x, y + 5.0f, 16.0f, 7.0f, 3.5f, color);
	kl_canvas_round(canvas, x + 3.0f, y + 2.0f, 8.0f, 8.0f, 4.0f, color);
	kl_canvas_round(canvas, x + 7.0f, y, 7.0f, 7.0f, 3.5f, color);
}

/* Records the part of a row of the sidebar within its room, for input; a row out of it takes none. */
static unsigned
side_hit(
	struct kl_ui *ui,
	const struct kl_rect *region,
	uint32_t id,
	uint32_t index,
	const struct kl_rect *rect)
{
	struct kl_rect seen;
	unsigned hit;
	int bottom;

	/* The part within the room. */
	seen = *rect;
	bottom = seen.y + seen.height;
	if (bottom > region->y + region->height)
		bottom = region->y + region->height;
	if (seen.y < region->y)
		seen.y = region->y;
	seen.height = bottom - seen.y;
	if (seen.height <= 0)
		return 0U;

	hit = kl_ui_hit(ui, id, index, &seen);

	return hit;
}

/*
 * Draws the "+" at the right of this computer's heading, at the heading's y;
 * a press asks for a new folder's name.
 */
static void
side_add_calendar(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y)
{
	struct kl_rect add;
	int pressed;

	add.x = region->x + region->width - 18 - CAL_SIDE_MORE;
	add.y = y + 3;
	add.width = CAL_SIDE_MORE;
	add.height = CAL_SIDE_MORE;
	if (add.y < region->y || add.y + add.height > region->y + region->height)
		return;
	pressed = kl_icon_button(ui, style, CAL_ID_ADD_CALENDAR, 0U, &add, KL_ICON_PLUS, 16, KL_BUTTON_QUIET);
	if (pressed)
		side_name_start(view, CAL_NAMING_NEW, 0U, kl_tr("New Calendar"));
}

/*
 * Draws the name field at y, with the line that says the name is taken, and
 * takes what was typed; a field that lost the keyboard (a press elsewhere)
 * is given up.  Returns the height used.
 */
static int
side_name_field(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *region,
	int y)
{
	struct cal_side *side;
	struct kl_rect rect;
	const char *line;
	size_t length;
	unsigned flags;
	int focused;
	int below;
	int height;

	side = &view->side;
	side->name_seen = 1;
	focused = kl_ui_has_focus(ui, CAL_ID_NAME, 0U);
	if (!focused && !side->name_focus) {
		side_name_stop(view, ui);
		return CAL_SIDE_STEP;
	}

	/* The field, scrolled into the room when it opens. */
	rect.x = region->x + 8;
	rect.y = y + 1;
	rect.width = region->width - 16;
	rect.height = CAL_SIDE_FIELD;
	flags = kl_field(ui, style, CAL_ID_NAME, &rect, &side->name, NULL);
	if (side->name_focus) {
		kl_ui_set_focus(ui, CAL_ID_NAME, 0U);
		side->name_focus = 0;
		below = rect.y + rect.height - (region->y + region->height);
		if (below > 0)
			view->side_scroll.y += (double)below;
		view->again = 1;
	}

	/* What was done in it. */
	if ((flags & KL_FIELD_CHANGED) != 0U) {
		side->name_taken = 0;
		side->name_bad = 0;
		view->again = 1;
	}
	if ((flags & KL_FIELD_SUBMITTED) != 0U) {
		side_name_submit(view, 0U);
		if (side->naming == CAL_NAMING_NONE)
			kl_ui_clear_focus(ui);
	}
	if ((flags & KL_FIELD_CANCELLED) != 0U)
		side_name_stop(view, ui);

	/* A name that cannot be a folder's has a red edge; one taken, a line under it. */
	if (side->name_bad)
		kl_canvas_round_border(style->canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, style->theme->control_radius, 1.5f, style->theme->danger);
	height = CAL_SIDE_STEP;
	if (side->name_taken) {
		line = kl_tr("There is a calendar with this name.");
		length = kl_text_break(style->text, line, 11U, 0, rect.width - 8);
		(void)kl_text_draw(style->text, style->canvas, rect.x + 4, y + CAL_SIDE_STEP + 10, line, length, 11U, 0, style->theme->danger);
		(void)kl_text_draw_fit(style->text, style->canvas, rect.x + 4, y + CAL_SIDE_STEP + 24, line + length, 11U, 0, rect.width - 8, style->theme->danger);
		height += CAL_SIDE_MESSAGE;
	}

	return height;
}

/* Opens the name field on a name, all of it selected, for a new folder or a folder renamed. */
static void
side_name_start(
	struct cal_view *view,
	int naming,
	unsigned list,
	const char *name)
{
	struct cal_side *side;

	side = &view->side;
	side->menu = 0;
	side->naming = naming;
	side->naming_list = list;
	kl_field_set(&side->name, name);
	side->name.anchor = 0;
	side->name_taken = 0;
	side->name_bad = 0;
	side->name_focus = 1;
	view->again = 1;
}

/* Gives up the name field, and the keyboard when it still has it. */
static void
side_name_stop(
	struct cal_view *view,
	struct kl_ui *ui)
{
	int focused;

	view->side.naming = CAL_NAMING_NONE;
	view->side.name_focus = 0;
	view->again = 1;
	focused = kl_ui_has_focus(ui, CAL_ID_NAME, 0U);
	if (focused)
		kl_ui_clear_focus(ui);
}

/*
 * Makes or renames the folder with the name typed.  A name taken, or one
 * that cannot be a folder's, keeps the field open and says so.
 */
static void
side_name_submit(
	struct cal_view *view,
	uint64_t now_us)
{
	struct cal_side *side;
	char was[CAL_KEY_ROOM];
	unsigned list;
	unsigned now;
	int error;

	side = &view->side;
	if (side->naming == CAL_NAMING_NEW) {
		error = cal_store_make(side->name.text, &list);
		if (error == 0)
			cal_side_made(view, list);
	} else {
		(void)snprintf(was, sizeof(was), "local/%s", cal_list_name(side->naming_list));
		error = cal_store_rename(side->naming_list, side->name.text, &now);
		if (error == 0)
			side_renamed(view, was, side->naming_list, now);
	}
	view->again = 1;
	if (error == 0) {
		side->naming = CAL_NAMING_NONE;
		return;
	}

	/* The field stays open; the reason is shown. */
	cal_log("LIST name error=%d", error);
	if (error == EEXIST) {
		side->name_taken = 1;
		return;
	}
	side->name_bad = 1;
	if (error != EINVAL)
		cal_view_notice(view, kl_tr("The choice could not be saved."), now_us);
}

/* Carries a renamed folder's showing and alerts to its new number, and leaves the new name for the window to keep. */
static void
side_renamed(
	struct cal_view *view,
	const char *was,
	unsigned old,
	unsigned now)
{
	char key[CAL_KEY_ROOM];
	uint64_t old_bit;
	uint64_t new_bit;
	int hidden;
	int quiet;
	int order;

	/* A name unchanged is nothing to keep. */
	(void)snprintf(key, sizeof(key), "local/%s", cal_list_name(now));
	order = strcmp(key, was);
	if (order == 0)
		return;

	old_bit = (uint64_t)1 << old;
	new_bit = (uint64_t)1 << now;
	hidden = (view->hidden & old_bit) != 0U;
	quiet = (view->quiet & old_bit) != 0U;
	view->hidden &= ~(old_bit | new_bit);
	view->quiet &= ~(old_bit | new_bit);
	if (hidden)
		view->hidden |= new_bit;
	if (quiet)
		view->quiet |= new_bit;
	cal_model_show(key, !hidden);
	cal_view_keep(view, CAL_CHOICE_NAME, key, was, 0, 0);
	cal_log("LIST renamed");
}

/* Opens a calendar's menu at its row. */
static void
side_menu_open(
	struct cal_view *view,
	const char *key,
	size_t index,
	const struct kl_rect *row)
{
	struct cal_side *side;

	side = &view->side;
	(void)snprintf(side->menu_key, sizeof(side->menu_key), "%s", key);
	side->menu = 1;
	side->menu_index = index;
	side->menu_row = *row;
	side->menu_seen = 1;
	side->menu_fresh = 1;
	side->menu_at = -1;
	side->context = 0;
	side->naming = CAL_NAMING_NONE;
	view->again = 1;
	cal_log("MENU open");
}

/*
 * The items of the open menu, in order: a folder of the user's may also be
 * renamed and deleted (not while the editor is open).  Returns their number.
 */
static size_t
side_menu_items(
	const struct cal_view *view,
	int items[SIDE_MENU_ITEMS])
{
	size_t count;
	unsigned color;
	int folder;

	folder = 0;
	if (view->side.menu_index >= CAL_LISTS && view->side.menu_index < CAL_LOCAL_MAX && !view->editing)
		folder = 1;
	count = 0;
	if (folder)
		items[count++] = SIDE_MENU_RENAME;
	for (color = 0; color < CAL_PALETTE; color++)
		items[count++] = SIDE_MENU_COLOR + (int)color;
	items[count++] = SIDE_MENU_OWN;
	items[count++] = SIDE_MENU_QUIET;
	if (folder)
		items[count++] = SIDE_MENU_DELETE;
	if (view->side.menu_index >= CAL_LOCAL_MAX)
		items[count++] = SIDE_MENU_ALL;

	return count;
}

/*
 * Draws the menu over the window and takes its presses: one on an item does
 * it, one outside the card closes the menu.
 */
static void
side_menu_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	struct cal_side *side;
	struct kl_rect window;
	struct kl_rect card;
	struct kl_rect item;
	int items[SIDE_MENU_ITEMS];
	size_t count;
	size_t at;
	unsigned hit;
	unsigned color;
	int chosen;
	int code;
	int wide;
	int can;
	int y;

	side = &view->side;

	/* The keys go to the menu: no widget keeps them. */
	if (side->menu_fresh) {
		kl_ui_clear_focus(ui);
		side->menu_fresh = 0;
	}

	/* A press outside the card closes the menu. */
	window.x = 0;
	window.y = 0;
	window.width = width;
	window.height = height;
	hit = kl_ui_hit_still(ui, CAL_ID_MENU, 0U, &window);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		side->menu = 0;
		view->again = 1;
		return;
	}

	/* The card. */
	count = side_menu_items(view, items);
	wide = side_menu_wide(view, style);
	side_menu_place(view, width, height, wide, count, &card);
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, 10.0f, 10.0f, KL_RGBA(0x1f3a66, 40));
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 10.0f, style->theme->panel);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 10.0f, 1.0f, style->theme->panel_edge);
	(void)kl_ui_hit_still(ui, CAL_ID_MENU, 1U, &card);

	/* The items: rows, but the colors four across. */
	chosen = -1;
	y = card.y + CAL_MENU_PAD;
	for (at = 0; at < count; at++) {
		code = items[at];
		item.x = card.x + CAL_MENU_PAD;
		item.y = y;
		item.width = card.width - 2 * CAL_MENU_PAD;
		item.height = CAL_MENU_ROW;
		if (code >= SIDE_MENU_COLOR && code < SIDE_MENU_OWN) {
			color = (unsigned)(code - SIDE_MENU_COLOR);
			item.x += (int)(color % CAL_MENU_ACROSS) * CAL_MENU_CELL;
			item.y += (int)(color / CAL_MENU_ACROSS) * CAL_MENU_ROW;
			item.width = CAL_MENU_CELL;
			if (color + 1U == CAL_PALETTE)
				y += (int)(CAL_PALETTE / CAL_MENU_ACROSS) * CAL_MENU_ROW;
		} else {
			y += CAL_MENU_ROW;
		}

		/* The ground under the pointer or the keys, then the item. */
		hit = 0U;
		can = code != SIDE_MENU_ALL || side_all_can(view, side->menu_index);
		if (can)
			hit = kl_ui_hit(ui, CAL_ID_MENU, 2U + (uint32_t)code, &item);
		if ((hit & KL_HIT_HOT) != 0U || side->menu_at == (int)at)
			kl_canvas_round(style->canvas, (float)item.x, (float)item.y, (float)item.width, (float)item.height, 8.0f, style->theme->hover);
		side_menu_item(view, style, code, &item);
		if ((hit & KL_HIT_CLICKED) != 0U)
			chosen = code;
	}

	/* The item pressed. */
	if (chosen >= 0)
		side_menu_act(view, chosen);
}

/*
 * Puts the menu's card under its row, or over it when it does not fit under;
 * always inside the window.
 */
static void
side_menu_place(
	const struct cal_view *view,
	int width,
	int height,
	int wide,
	size_t count,
	struct kl_rect *card)
{
	const struct kl_rect *row;

	row = &view->side.menu_row;
	card->width = wide;
	card->height = (int)(count - CAL_PALETTE) * CAL_MENU_ROW + (int)(CAL_PALETTE / CAL_MENU_ACROSS) * CAL_MENU_ROW + 2 * CAL_MENU_PAD;
	card->x = row->x;
	if (card->x + card->width > width - 4)
		card->x = width - 4 - card->width;
	if (card->x < 4)
		card->x = 4;
	card->y = row->y + row->height + 2;
	if (card->y + card->height > height - 4)
		card->y = row->y - card->height - 2;
	if (card->y < 4)
		card->y = 4;
}

/* How wide the menu's card is: an account's copy item may need more than the usual. */
static int
side_menu_wide(
	const struct cal_view *view,
	const struct kl_style *style)
{
	const char *words;
	int wide;
	int needed;

	/* A calendar of this computer has the usual width. */
	if (view->side.menu_index < CAL_LOCAL_MAX)
		return CAL_MENU_WIDTH;

	/* The copy item's words with the card's and the item's margins. */
	words = kl_tr("Copy All to This Computer...");
	needed = kl_text_width(style->text, words, strlen(words), 14U, 0) + 2 * CAL_MENU_PAD + 20;
	wide = CAL_MENU_WIDTH;
	if (needed > wide)
		wide = needed;

	return wide;
}

/* Draws one item of the menu in its rectangle. */
static void
side_menu_item(
	const struct cal_view *view,
	const struct kl_style *style,
	int item,
	const struct kl_rect *rect)
{
	const struct cal_calendar *calendars;
	const char *words;
	kl_color color;
	kl_color ink;
	size_t count;
	float x;
	float y;
	int quiet;
	int can;

	/* A color: a dot, ringed when it is the calendar's. */
	if (item >= SIDE_MENU_COLOR && item < SIDE_MENU_OWN) {
		color = cal_palette_color((unsigned)(item - SIDE_MENU_COLOR));
		x = (float)(rect->x + rect->width / 2);
		y = (float)(rect->y + rect->height / 2);
		kl_canvas_round(style->canvas, x - 8.0f, y - 8.0f, 16.0f, 16.0f, 8.0f, color);
		calendars = cal_picture_calendars(cal_model_take(), &count);
		if (calendars != NULL && view->side.menu_index < count && calendars[view->side.menu_index].color == color)
			kl_canvas_round_border(style->canvas, x - 11.0f, y - 11.0f, 22.0f, 22.0f, 11.0f, 1.5f, style->theme->text);
		return;
	}

	/* The others: their words, Delete in red. */
	ink = style->theme->text;
	switch (item) {
	case SIDE_MENU_RENAME:
		words = kl_tr("Rename...");
		break;
	case SIDE_MENU_OWN:
		words = kl_tr("Default Color");
		break;
	case SIDE_MENU_QUIET:
		quiet = side_quiet(view, view->side.menu_index);
		words = kl_tr("Mute Alerts");
		if (quiet)
			words = kl_tr("Allow Alerts");
		break;
	case SIDE_MENU_ALL:
		words = kl_tr("Copy All to This Computer...");
		can = side_all_can(view, view->side.menu_index);
		if (!can)
			ink = style->theme->text_faint;
		break;
	default:
		words = kl_tr("Delete...");
		ink = style->theme->danger;
		break;
	}
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + 10, rect->y + 21, words, 14U, 0, rect->width - 20, ink);
}

/* Does what a menu's item asks, and closes the menu. */
static void
side_menu_act(
	struct cal_view *view,
	int item)
{
	char key[CAL_KEY_ROOM];
	kl_color color;
	size_t index;
	int quiet;

	index = view->side.menu_index;
	(void)snprintf(key, sizeof(key), "%s", view->side.menu_key);
	view->side.menu = 0;
	view->again = 1;

	/* A color of the palette. */
	if (item >= SIDE_MENU_COLOR && item < SIDE_MENU_OWN) {
		color = cal_palette_color((unsigned)(item - SIDE_MENU_COLOR));
		cal_model_color(key, color);
		cal_view_keep(view, CAL_CHOICE_COLOR, key, NULL, 0, (long)(color & 0xffffffU));
		cal_log("LIST color");
		return;
	}

	switch (item) {
	case SIDE_MENU_RENAME:
		side_name_start(view, CAL_NAMING_RENAME, (unsigned)index, cal_list_name((unsigned)index));
		break;
	case SIDE_MENU_OWN:
		cal_model_color_own(key);
		cal_view_keep(view, CAL_CHOICE_COLOR, key, NULL, 0, -1);
		cal_log("LIST color own");
		break;
	case SIDE_MENU_QUIET:
		quiet = side_quiet(view, index);
		cal_view_quiet(view, key, !quiet);
		cal_view_keep(view, CAL_CHOICE_QUIET, key, NULL, !quiet, 0);
		cal_log("LIST quiet=%d", !quiet);
		break;
	case SIDE_MENU_ALL:
		side_all_ask(view, index);
		break;
	default:
		view->side.asking = 1;
		view->side.asking_list = (unsigned)index;
		break;
	}
}

/*
 * Reports whether all of an account's calendar can be copied now: it holds
 * events, no copy runs, and another calendar can be made.
 */
static int
side_all_can(
	const struct cal_view *view,
	size_t index)
{
	const struct cal_calendar *calendars;
	size_t count;
	int room;

	if (index < CAL_LOCAL_MAX || view->all.state != CAL_ALL_NONE)
		return 0;
	calendars = cal_picture_calendars(cal_model_take(), &count);
	if (calendars == NULL || index >= count || calendars[index].events == 0U)
		return 0;
	room = cal_store_room();

	return room;
}

/* Opens the question whether all of an account's calendar is copied. */
static void
side_all_ask(
	struct cal_view *view,
	size_t index)
{
	const struct cal_calendar *calendars;
	const struct cal_calendar *calendar;
	size_t count;
	int can;

	can = side_all_can(view, index);
	if (!can)
		return;
	calendars = cal_picture_calendars(cal_model_take(), &count);
	calendar = &calendars[index];
	(void)snprintf(view->all.key, sizeof(view->all.key), "%s", calendar->key);
	(void)snprintf(view->all.name, sizeof(view->all.name), "%s", calendar->name);
	view->all.events = calendar->events;
	(void)snprintf(view->all.from, sizeof(view->all.from), "%s", calendar->from);
	(void)snprintf(view->all.to, sizeof(view->all.to), "%s", calendar->to);
	view->all.state = CAL_ALL_ASK;
	view->again = 1;
	cal_log("COPY all asked events=%u", view->all.events);
}

/* Asks whether the calendar is copied, saying how many events are kept here and of when. */
static void
side_all_question(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *window)
{
	const char *labels[2];
	const char *words;
	char title[256];
	char body[256];
	char number[32];
	char from[64];
	char to[64];
	int answer;

	(void)kl_tr_format(title, sizeof(title), kl_tr("Copy \"{1}\" to this computer?"), view->all.name, NULL);
	(void)snprintf(number, sizeof(number), "%u", view->all.events);
	if (view->all.from[0] != '\0' && view->all.to[0] != '\0') {
		side_all_month(from, sizeof(from), view->all.from);
		side_all_month(to, sizeof(to), view->all.to);
		words = kl_trn("{1} event is kept here, from {2} to {3}.", "{1} events are kept here, from {2} to {3}.", view->all.events);
		(void)kl_tr_format(body, sizeof(body), words, number, from, to, NULL);
	} else {
		words = kl_trn("{1} event is kept here.", "{1} events are kept here.", view->all.events);
		(void)kl_tr_format(body, sizeof(body), words, number, NULL);
	}
	labels[0] = kl_tr("Copy");
	labels[1] = kl_tr("Cancel");
	answer = kl_dialog(ui, style, CAL_ID_ALL, window, title, body, labels, 2);
	if (answer < 0)
		return;

	/* Answered: "Copy" asks the window to start. */
	view->all.state = CAL_ALL_NONE;
	view->again = 1;
	kl_ui_clear_focus(ui);
	if (answer != 0)
		return;
	memset(&view->all.progress, 0, sizeof(view->all.progress));
	view->all.progress.count = view->all.events;
	view->all.asked = CAL_ALL_START;
	view->all.state = CAL_ALL_RUNNING;
}

/* Draws how far the copy is, with a bar and "Stop". */
static void
side_all_running(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	int width,
	int height)
{
	const struct ca_all_state *progress;
	struct kl_rect card;
	struct kl_rect button;
	char line[96];
	char done[32];
	char count[32];
	float bar;
	float filled;
	int clicked;

	/* At the foot of the panel, or of the window when there is none. */
	card.width = SIDE_ALL_WIDTH;
	card.height = SIDE_ALL_HEIGHT;
	card.x = width - card.width - 16;
	card.y = height - card.height - 16;
	if (panel->width > 0) {
		card.width = panel->width - 16;
		card.x = panel->x + 8;
		card.y = panel->y + panel->height - card.height - 8;
	}
	view->all.card = card;
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, 12.0f, 10.0f, KL_RGBA(0x1f3a66, 40));
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 12.0f, style->theme->panel);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 12.0f, 1.0f, style->theme->panel_edge);
	(void)kl_ui_hit_still(ui, CAL_ID_ALL, 1U, &card);

	/* "{done} of {n}", the bar under it. */
	progress = &view->all.progress;
	(void)snprintf(done, sizeof(done), "%zu", progress->done);
	(void)snprintf(count, sizeof(count), "%zu", progress->count);
	(void)kl_tr_format(line, sizeof(line), kl_tr("{1} of {2}"), done, count, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, card.x + 14, card.y + 26, line, 13U, 0, card.width - 28, style->theme->text);
	bar = (float)(card.width - 28);
	filled = 0.0f;
	if (progress->count != 0U)
		filled = bar * (float)progress->done / (float)progress->count;
	kl_canvas_round(style->canvas, (float)card.x + 14.0f, (float)card.y + 40.0f, bar, 6.0f, 3.0f, style->theme->hover);
	if (filled > 0.0f)
		kl_canvas_round(style->canvas, (float)card.x + 14.0f, (float)card.y + 40.0f, filled, 6.0f, 3.0f, style->theme->accent);

	button.width = kl_button_width(style, kl_tr("Stop"));
	button.height = 32;
	button.x = card.x + card.width - 14 - button.width;
	button.y = card.y + card.height - 12 - button.height;
	clicked = kl_button(ui, style, CAL_ID_ALL + 1U, &button, kl_tr("Stop"), 0U);
	if (!clicked)
		return;
	view->all.asked = CAL_ALL_STOP;
}

/* Says what was copied and what was not, or why the whole failed, until "OK". */
static void
side_all_end(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *window)
{
	const struct ca_all_state *progress;
	const char *labels[1];
	const char *words;
	char body[640];
	char line[320];
	char number[32];
	size_t copied;
	size_t length;
	int answer;

	progress = &view->all.progress;
	body[0] = '\0';
	if (progress->error != 0) {
		words = kl_tr("The calendar could not be copied.");
		if (progress->error == ENOSPC || progress->error == EDQUOT)
			words = kl_tr("There is no room left on this computer.");
		(void)snprintf(body, sizeof(body), "%s", words);
	} else {
		copied = progress->done - progress->left_out;
		(void)snprintf(number, sizeof(number), "%zu", copied);
		words = kl_trn("{1} event was copied to \"{2}\".", "{1} events were copied to \"{2}\".", (unsigned long)copied);
		(void)kl_tr_format(body, sizeof(body), words, number, progress->name, NULL);
		if (progress->left_out != 0U) {
			(void)snprintf(number, sizeof(number), "%zu", progress->left_out);
			words = kl_trn("{1} could not be copied.", "{1} could not be copied.", (unsigned long)progress->left_out);
			(void)kl_tr_format(line, sizeof(line), words, number, NULL);
			length = strlen(body);
			(void)snprintf(body + length, sizeof(body) - length, "\n%s", line);
		}
		if (progress->lacking != 0U) {
			(void)snprintf(number, sizeof(number), "%zu", progress->lacking);
			words = kl_trn("{1} lacks some of its contents.", "{1} lack some of their contents.", (unsigned long)progress->lacking);
			(void)kl_tr_format(line, sizeof(line), words, number, NULL);
			length = strlen(body);
			(void)snprintf(body + length, sizeof(body) - length, "\n%s", line);
		}
	}
	labels[0] = kl_tr("OK");
	answer = kl_dialog(ui, style, CAL_ID_ALL, window, kl_tr("Copy All to This Computer"), body, labels, 1);
	if (answer < 0)
		return;
	view->all.state = CAL_ALL_NONE;
	view->again = 1;
	kl_ui_clear_focus(ui);
}

/* Writes the month of a day YYYYMMDD in words. */
static void
side_all_month(
	char *text,
	size_t size,
	const char *day)
{
	char year[5];
	int month;

	memcpy(year, day, 4U);
	year[4] = '\0';
	month = (day[4] - '0') * 10 + (day[5] - '0');
	(void)kl_tr_format(text, size, kl_trc("month of a year", "{1} {2}"), cal_month_label(month), year, NULL);
}

/* Reports whether a calendar of the picture has its alerts kept quiet. */
static int
side_quiet(
	const struct cal_view *view,
	size_t index)
{
	const struct cal_calendar *calendars;
	size_t count;

	if (index < CAL_LOCAL_MAX)
		return (view->quiet & ((uint64_t)1 << index)) != 0U;
	calendars = cal_picture_calendars(cal_model_take(), &count);
	if (calendars == NULL || index >= count)
		return 0;

	return calendars[index].quiet;
}

/* Asks whether a folder of the user's and its events are deleted, and deletes it when so. */
static void
side_ask_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	const struct cal_item *items;
	const char *labels[2];
	struct kl_rect window;
	char title[256];
	char body[128];
	char number[32];
	unsigned list;
	size_t count;
	size_t events;
	size_t at;
	int answer;

	/* The question, with the events that would go. */
	list = view->side.asking_list;
	items = cal_items(&count);
	events = 0;
	for (at = 0; at < count; at++) {
		if (!items[at].memo && items[at].list == list)
			events++;
	}
	(void)kl_tr_format(title, sizeof(title), kl_tr("Delete \"{1}\"?"), cal_list_name(list), NULL);
	body[0] = '\0';
	if (events != 0U) {
		(void)snprintf(number, sizeof(number), "%zu", events);
		(void)kl_tr_format(body, sizeof(body), kl_trn("{1} event will be deleted.", "{1} events will be deleted.", (unsigned long)events), number, NULL);
	}
	labels[0] = kl_tr("Delete");
	labels[1] = kl_tr("Cancel");
	window.x = 0;
	window.y = 0;
	window.width = width;
	window.height = height;
	answer = kl_dialog(ui, style, CAL_ID_ASK_DELETE, &window, title, body, labels, 2);
	if (answer < 0)
		return;

	/* Answered: the question goes; Delete removes. */
	view->side.asking = 0;
	view->again = 1;
	kl_ui_clear_focus(ui);
	if (answer == 0)
		side_remove(view, list, now_us);
}

/* Deletes a folder's events, and the folder when nothing else is in it; what stayed is told. */
static void
side_remove(
	struct cal_view *view,
	unsigned list,
	uint64_t now_us)
{
	size_t left;
	int error;

	left = 0;
	cal_view_undo_commit(view);
	error = cal_store_remove(list, &left);
	cal_log("LIST removed error=%d left=%zu", error, left);

	/* A folder gone leaves nothing chosen for a folder of its name later. */
	cal_side_gone(view, list);

	if (error != 0)
		cal_view_notice(view, kl_tr("Some events could not be deleted."), now_us);
	else if (left != 0U)
		cal_view_notice(view, kl_tr("Other files are in it, so the folder was kept."), now_us);
}

/* Reports whether a point lies in a rectangle. */
static int
side_point_in(
	const struct kl_rect *rect,
	double x,
	double y)
{
	if (rect->width <= 0 || rect->height <= 0)
		return 0;
	if (x < (double)rect->x || x >= (double)(rect->x + rect->width))
		return 0;

	return y >= (double)rect->y && y < (double)(rect->y + rect->height);
}
