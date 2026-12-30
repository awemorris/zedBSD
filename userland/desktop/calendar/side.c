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
 */

#include "side.h"

#include "labels.h"
#include "model.h"
#include "userland/desktop/typed-log.h"

#include <stdio.h>
#include <string.h>

/* The sidebar's measures: a row, from row to row, a heading, the room under the last and an account's mark. */
#define CAL_SIDE_ROW		32
#define CAL_SIDE_STEP		34
#define CAL_SIDE_HEADING	30
#define CAL_SIDE_BOTTOM		8
#define CAL_SIDE_MARK		24

/* The check in a filled box. */
#define CAL_COLOR_WHITE		KL_RGB(0xffffff)

static void side_calendar_row(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, int y, size_t index, const struct cal_calendar *calendar, const char *name, kl_color color, int shown);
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
	y = kl_sidebar_section(style, region->x + 8, y, region->width - 16, kl_tr("On This Computer"));
	for (i = 0; i < local_count; i++) {
		list = lists[i];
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
 * Draws a calendar's row at y: its box, filled with a check while shown, and
 * its name; a click shows or hides it and leaves the choice for the window.
 * calendar is an account's (NULL: this computer's, index its list).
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
	char key[CAL_KEY_ROOM];
	unsigned hit;

	/* The row and its input. */
	row.x = region->x + 8;
	row.y = y;
	row.width = region->width - 16;
	row.height = CAL_SIDE_ROW;
	hit = side_hit(ui, region, CAL_ID_LIST, (uint32_t)index, &row);

	/* A click shows or hides it: an account's calendar in the model at once. */
	if ((hit & KL_HIT_CLICKED) != 0U) {
		shown = !shown;
		if (calendar == NULL) {
			view->hidden ^= (uint64_t)1 << index;
			(void)snprintf(key, sizeof(key), "local/%s", cal_list_name((unsigned)index));
			cal_log("LIST %s shown=%d", cal_list_log((unsigned)index), shown);
		} else {
			(void)snprintf(key, sizeof(key), "%s", calendar->key);
			cal_log("LIST calendar=%zu shown=%d", index, shown);
		}

		/* The model, the window's choice, and the whole view again. */
		cal_model_show(key, shown);
		cal_view_choose(view, key, shown);
		view->again = 1;
	}

	/* The ground under the pointer. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);

	/* The box: filled with a check while shown, an outline while hidden. */
	if (shown) {
		kl_canvas_round(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, color);
		kl_canvas_line(style->canvas, (float)row.x + 13.5f, (float)row.y + 16.0f, (float)row.x + 17.0f, (float)row.y + 19.5f, 2.0f, CAL_COLOR_WHITE);
		kl_canvas_line(style->canvas, (float)row.x + 17.0f, (float)row.y + 19.5f, (float)row.x + 22.5f, (float)row.y + 12.5f, 2.0f, CAL_COLOR_WHITE);
	} else {
		kl_canvas_round_border(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, 1.5f, color);
	}

	/* Its name. */
	(void)kl_text_draw_fit(style->text, style->canvas, row.x + 38, row.y + 21, name, 14U, 0, row.width - 40, style->theme->text);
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
