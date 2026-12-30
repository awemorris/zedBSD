/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page of a copy of one event (copy-page.h).  It lists the calendars of
 * this computer, a new one, and the accounts' that can be written; the copy
 * itself is made by the feed's thread from a wish (wish.h).  When the copy
 * lacks something, the feed writes nothing and the page first lists what is
 * lacking.  A folder made for a copy that is not kept goes again while it is
 * empty.
 */

#include "calendar.h"
#include "editor.h"
#include "side.h"
#include "wish.h"
#include "labels.h"
#include "userland/desktop/calendar/core/copy.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The height of a row, and the longest line of the page. */
#define COPY_ROW		34
#define COPY_LINE		256

/* What a copy lacks, in the order it is listed, and the words of each. */
struct copy_lack {
	unsigned lack;
	const char *words;	/* a key of the translations */
};

static const struct copy_lack copy_lack_words[] = {
	{ CE_COPY_CUT, "The end of the details" },
	{ CE_COPY_PEOPLE, "Invitation and people" },
	{ CE_COPY_MORE, "Attachments and online meeting" },
	{ CE_COPY_SPAN, NULL },
	{ CAL_COPY_OTHER, "Items of other apps" },
	{ CAL_COPY_CHANGES, "Occurrences changed on their own" },
};

static int copy_lacks(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int *end);
static int copy_places(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, const struct cal_copy_offer *offer, uint64_t now_us, int *end);
static int copy_accounts(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, const struct cal_copy_offer *offer, uint64_t now_us, int *end);
static int copy_row(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const kl_color *color, const char *name, int enabled);
static int copy_text(const struct kl_style *style, const struct kl_rect *area, int y, const char *words, kl_color color);
static int copy_new_calendar(struct cal_view *view, uint64_t now_us);

/*
 * Draws the page from y down: the places a copy can go, or what it lacks.
 * Returns CAL_COPY_CHOSEN when a place was chosen or what is lacking agreed
 * to, CAL_COPY_CLOSED when the page was given up, else CAL_COPY_NOTHING; end
 * is where it ends.
 */
int
cal_copy_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	const struct cal_copy_offer *offer,
	uint64_t now_us,
	int *end)
{
	int pressed;

	if (view->copying.lacks != 0U) {
		pressed = copy_lacks(view, ui, style, area, y, end);
		return pressed;
	}
	pressed = copy_places(view, ui, style, area, y, offer, now_us, end);
	return pressed;
}

/*
 * Fills where a wish's copy goes, as chosen on the page, and keeps the wish
 * until the window takes it.
 */
void
cal_copy_send(
	struct cal_view *view,
	struct cal_wish *wish,
	uint64_t now_us)
{
	struct cal_copying *copying;
	int error;

	copying = &view->copying;
	wish->kind = CAL_WISH_COPY;
	wish->agreed = copying->agreed;
	error = 0;
	if (copying->list >= 0)
		error = cal_store_folder((unsigned)copying->list, wish->folder, sizeof(wish->folder));
	else
		(void)snprintf(wish->calendar, sizeof(wish->calendar), "%s", copying->calendar);
	if (error != 0) {
		cal_wish_free(wish);
		cal_view_copied(view, error, 0U, NULL, now_us);
		return;
	}

	/* One waits at a time. */
	cal_wish_free(copying->wish);
	copying->wish = wish;
	copying->waits = 1;
	copying->lacks = 0U;
	view->again = 1;
	cal_log("COPY asked local=%d", copying->list >= 0);
}

/*
 * Gives the wish of a copy not handed to the feed yet: 1 with it.
 */
int
cal_copy_take(
	struct cal_view *view,
	struct cal_wish **wish)
{
	if (view->copying.wish == NULL)
		return 0;
	*wish = view->copying.wish;
	view->copying.wish = NULL;

	/* Succeeded: the wish is the caller's. */
	return 1;
}

/*
 * Leaves the page.  A folder made for a copy that is not kept goes again
 * while it is empty, unless the feed still has the wish that writes into it.
 */
void
cal_copy_give_up(
	struct cal_view *view)
{
	struct cal_copying *copying;
	int error;

	copying = &view->copying;
	copying->sheet = 0;
	copying->lacks = 0U;
	copying->agreed = 0;
	view->again = 1;
	if (copying->waits || copying->made == 0)
		return;

	/* The folder goes only empty: what came into it meanwhile stays and is shown. */
	error = cal_store_remove_empty((unsigned)copying->made);
	if (error != 0)
		cal_log("COPY folder kept errno=%d", error);
	cal_model_rescan();
	cal_side_gone(view, (unsigned)copying->made);
	copying->made = 0;
}

/*
 * Frees what a copy holds.
 */
void
cal_copy_release(
	struct cal_view *view)
{
	cal_wish_free(view->copying.wish);
	view->copying.wish = NULL;
}

/*
 * Tells whether a series cannot be kept by its rule, so that only the turns
 * held here are written, or a file of its own cannot say its rules to an
 * account: such a repeat goes to no account.
 */
int
cal_copy_spans(
	const struct ce_group *group)
{
	const struct ce_when *start;
	size_t at;
	int series;
	int readable;

	if (group == NULL || group->master == NULL)
		return 0;
	series = group->spread != 0 || group->rule_count != 0 || group->date_count != 0 ||
		 group->turn_count != 0 || group->change_count != 0 || group->gone_count != 0;
	start = &group->master->start;
	if (series != 0 && start->all_day == 0 && start->zone == NULL && start->zone_name[0] != '\0')
		return 1;
	readable = group->rule_count != 0;
	for (at = 0; at < group->rule_count; at++) {
		if (group->rules[at].strange != 0U || group->rule_text[at] == NULL)
			readable = 0;
	}
	if (readable)
		return group->rule_count > 1U;

	return group->spread != 0 || group->partly != 0U;
}

/*
 * Takes the feed's answer to a copy.  EAGAIN: lacks is what the copy lacks,
 * to be shown and agreed to on the page; span the first and last day of a
 * series kept by its turns.
 */
void
cal_view_copied(
	struct cal_view *view,
	int error,
	unsigned lacks,
	const struct cal_date *span,
	uint64_t now_us)
{
	struct cal_copying *copying;
	const char *words;
	char line[COPY_LINE];
	int shown;

	copying = &view->copying;
	copying->waits = 0;
	view->again = 1;
	shown = copying->sheet || (view->editing && view->edit_page == CAL_PAGE_COPY);
	if (error == EAGAIN && shown) {
		copying->lacks = lacks;
		if (span != NULL) {
			copying->span[0] = span[0];
			copying->span[1] = span[1];
		}
		return;
	}
	if (error == EAGAIN) {
		/* The page was left: nothing was written. */
		cal_copy_give_up(view);
		return;
	}

	if (error == 0) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Copied to {1}."), copying->name, NULL);
		cal_view_notice(view, line, now_us);
		if (copying->list >= 0) {
			cal_store_touched();
			cal_model_rescan();
		}
		copying->made = 0;
	} else {
		words = kl_tr("The copy could not be made.");
		if (error == ENOTSUP)
			words = kl_tr("This event cannot be copied: its time zone is not known.");
		if (error == EDOM)
			words = kl_tr("This repeat can only be copied to this computer.");
		if (error == ENOSPC || error == EDQUOT)
			words = kl_tr("There is no room left to keep the event.");
		cal_view_notice(view, words, now_us);
		cal_copy_give_up(view);
	}

	/* The page goes back to what it was opened from. */
	copying->sheet = 0;
	copying->lacks = 0U;
	copying->agreed = 0;
	if (view->editing && view->edit_page == CAL_PAGE_COPY) {
		view->edit_page = CAL_PAGE_MAIN;
		view->edit_top = 1;
	}
}

/* Draws what the copy lacks, with "Copy" and "Cancel". */
static int
copy_lacks(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int *end)
{
	struct cal_copying *copying;
	struct kl_rect button;
	const char *words;
	char first[24];
	char last[24];
	char line[COPY_LINE];
	size_t at;
	int agreed;
	int left;

	copying = &view->copying;
	y = copy_text(style, area, y, kl_tr("The copy will not have:"), style->theme->text);
	for (at = 0; at < sizeof(copy_lack_words) / sizeof(copy_lack_words[0]); at++) {
		if ((copying->lacks & copy_lack_words[at].lack) == 0U)
			continue;
		if (copy_lack_words[at].words != NULL) {
			words = kl_tr(copy_lack_words[at].words);
		} else {
			/* The days kept, by their months. */
			(void)snprintf(first, sizeof(first), "%04d-%02d", copying->span[0].year, copying->span[0].month);
			(void)snprintf(last, sizeof(last), "%04d-%02d", copying->span[1].year, copying->span[1].month);
			(void)kl_tr_format(line, sizeof(line), kl_tr("Occurrences outside {1} to {2}"), first, last, NULL);
			words = line;
		}
		kl_canvas_circle(style->canvas, (float)area->x + 12.0f, (float)y + 9.0f, 2.5f, style->theme->text_secondary);
		button = *area;
		button.x += 14;
		button.width -= 14;
		y = copy_text(style, &button, y, words, style->theme->text_secondary);
	}

	/* "Cancel" and "Copy". */
	y += 8;
	button.y = y;
	button.height = 32;
	button.width = kl_button_width(style, kl_tr("Copy"));
	button.x = area->x + area->width - 4 - button.width;
	agreed = kl_button(ui, style, CAL_ID_COPY_AGREE, &button, kl_tr("Copy"), KL_BUTTON_PRIMARY);
	left = kl_button_width(style, kl_tr("Cancel"));
	button.x -= left + 6;
	button.width = left;
	left = kl_button(ui, style, CAL_ID_COPY_CANCEL, &button, kl_tr("Cancel"), 0U);
	*end = y + 40;

	if (agreed) {
		copying->agreed = (int)copying->lacks;
		return CAL_COPY_CHOSEN;
	}
	if (left) {
		cal_copy_give_up(view);
		return CAL_COPY_CLOSED;
	}

	return CAL_COPY_NOTHING;
}

/* Draws the places a copy can go. */
static int
copy_places(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	const struct cal_copy_offer *offer,
	uint64_t now_us,
	int *end)
{
	const struct cal_calendar *calendars;
	unsigned lists[CAL_LOCAL_MAX];
	struct cal_copying *copying;
	struct kl_rect row;
	kl_color color;
	size_t calendar_count;
	size_t count;
	size_t at;
	unsigned list;
	int enabled;
	int clicked;
	int chosen;
	int made;

	copying = &view->copying;
	if (offer->series)
		y = copy_text(style, area, y, kl_tr("The whole repeating event is copied."), style->theme->text_secondary);
	if (offer->why != NULL)
		y = copy_text(style, area, y, offer->why, style->theme->text_secondary);
	enabled = offer->why == NULL && !copying->waits;

	/* This computer's calendars, then a new one. */
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + 8, y + 18, kl_tr("On This Computer"), 11U, 0, area->width - 16, style->theme->text_faint);
	y += 24;
	row.x = area->x + 4;
	row.width = area->width - 8;
	row.height = COPY_ROW - 2;
	chosen = CAL_COPY_NOTHING;
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);
	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		list = lists[at];
		color = cal_list_color(list);
		if (calendars != NULL && list < calendar_count && calendars[list].key[0] != '\0')
			color = calendars[list].color;
		row.y = y;
		clicked = copy_row(ui, style, CAL_ID_COPY_ROW + (uint32_t)list, &row, &color, cal_list_label(list), enabled);
		y += COPY_ROW;
		if (!clicked)
			continue;
		copying->list = (int)list;
		copying->calendar[0] = '\0';
		copying->agreed = 0;
		(void)snprintf(copying->name, sizeof(copying->name), "%s", cal_list_label(list));
		chosen = CAL_COPY_CHOSEN;
	}
	row.y = y;
	clicked = copy_row(ui, style, CAL_ID_COPY_NEW, &row, NULL, kl_tr("New Calendar..."), enabled);
	y += COPY_ROW;
	if (clicked) {
		made = copy_new_calendar(view, now_us);
		if (made)
			chosen = CAL_COPY_CHOSEN;
	}

	/* The accounts' calendars that can be written. */
	if (!offer->local_only) {
		made = copy_accounts(view, ui, style, area, y, offer, now_us, &y);
		if (made)
			chosen = CAL_COPY_CHOSEN;
	}
	*end = y;

	return chosen;
}

/* Draws the accounts' calendars under their addresses; 1 when one was chosen. */
static int
copy_accounts(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	const struct cal_copy_offer *offer,
	uint64_t now_us,
	int *end)
{
	const struct cal_calendar *calendars;
	const char *heading;
	struct cal_copying *copying;
	struct kl_rect row;
	uint32_t id;
	size_t count;
	size_t at;
	int enabled;
	int different;
	int clicked;
	int chosen;
	int said;

	copying = &view->copying;
	calendars = cal_picture_calendars(cal_model_take(), &count);
	enabled = offer->why == NULL && !copying->waits && !offer->computer_only;
	heading = "";
	said = 0;
	chosen = 0;
	row.x = area->x + 4;
	row.width = area->width - 8;
	row.height = COPY_ROW - 2;
	for (at = CAL_LOCAL_MAX; at < count; at++) {
		if (!calendars[at].can_write)
			continue;
		if (offer->computer_only && !said) {
			y = copy_text(style, area, y + 4, kl_tr("This repeat can only be copied to this computer."), style->theme->text_secondary);
			said = 1;
		}

		/* The account's address above its first. */
		different = strcmp(calendars[at].heading, heading);
		if (different != 0) {
			heading = calendars[at].heading;
			(void)kl_text_draw_fit(style->text, style->canvas, row.x + 4, y + 18, heading, 11U, 0, row.width - 8, style->theme->text_faint);
			y += 24;
		}
		row.y = y;
		id = CAL_ID_COPY_ROW + (uint32_t)at;
		clicked = copy_row(ui, style, id, &row, &calendars[at].color, calendars[at].name, enabled);
		y += COPY_ROW;
		if (!clicked)
			continue;

		/* A repeat there is named by the system's zone. */
		if (offer->zone_needed) {
			cal_view_notice(view, kl_tr("Choose a time zone in Settings to repeat this event."), now_us);
			continue;
		}
		copying->list = -1;
		copying->agreed = 0;
		(void)snprintf(copying->calendar, sizeof(copying->calendar), "%s", calendars[at].key);
		(void)snprintf(copying->name, sizeof(copying->name), "%s", calendars[at].name);
		chosen = 1;
	}
	*end = y;

	return chosen;
}

/* Draws a row of a place: its color's dot (NULL none) and its name; 1 when pressed. */
static int
copy_row(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	const kl_color *color,
	const char *name,
	int enabled)
{
	struct kl_ui *pressable;
	kl_color ink;
	int clicked;
	int x;

	pressable = enabled ? ui : NULL;
	clicked = kl_button(pressable, style, id, rect, "", KL_BUTTON_QUIET);
	x = rect->x + 10;
	if (color != NULL) {
		kl_canvas_circle(style->canvas, (float)rect->x + 14.0f, (float)rect->y + 16.0f, 5.0f, *color);
		x = rect->x + 26;
	}
	ink = style->theme->text;
	if (!enabled)
		ink = style->theme->text_faint;
	(void)kl_text_draw_fit(style->text, style->canvas, x, rect->y + 21, name, 13U, 0, rect->x + rect->width - 8 - x, ink);

	return clicked;
}

/* Draws words over as many lines as they take; returns where the next goes. */
static int
copy_text(
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	const char *words,
	kl_color color)
{
	int next;

	next = editor_wrap(style, area->x + 4, y + 15, area->width - 8, y + 80, words, 12U, color);

	return next - 9;
}

/* Makes a folder for a copy, named as a new calendar is; 1 when made. */
static int
copy_new_calendar(
	struct cal_view *view,
	uint64_t now_us)
{
	struct cal_copying *copying;
	char name[COPY_LINE];
	unsigned list;
	unsigned at;
	int error;

	copying = &view->copying;
	list = 0U;
	error = EEXIST;
	for (at = 1U; at <= CAL_LOCAL_MAX && error == EEXIST; at++) {
		if (at == 1U)
			(void)snprintf(name, sizeof(name), "%s", kl_tr("New Calendar"));
		else
			(void)snprintf(name, sizeof(name), "%s %u", kl_tr("New Calendar"), at);
		error = cal_store_make(name, &list);
	}
	if (error != 0) {
		cal_log("COPY folder errno=%d", error);
		cal_view_notice(view, kl_tr("The copy could not be made."), now_us);
		return 0;
	}
	cal_side_made(view, list);
	copying->made = (int)list;
	copying->list = (int)list;
	copying->calendar[0] = '\0';
	copying->agreed = 0;
	(void)snprintf(copying->name, sizeof(copying->name), "%s", cal_list_label(list));

	/* Succeeded: the folder is there. */
	return 1;
}
