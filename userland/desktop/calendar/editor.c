/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's editor (editor.h): the card of an event or a memo, its fields,
 * and keeping or removing it through the store.
 */

#include "calendar.h"
#include "editor.h"
#include "event-text.h"
#include "model.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The date field, and what is placed from the bottom of the editor: the calendars and the buttons. */
#define CAL_DATE_WIDTH		112
#define CAL_EDIT_LISTS		98
#define CAL_EDIT_BUTTONS	32

/* The years a date written in the editor may be in. */
#define CAL_EDIT_YEAR_FIRST	1900
#define CAL_EDIT_YEAR_LAST	2999

/* The titles of a new event, by calendar. */
static const char *const editor_titles[CAL_LISTS] = { "New Work Event", "New Personal Event", "New Family Event", "New Study Event" };

static int editor_fixed_when(const struct cal_view *view, const struct kl_style *style, int x, int y);
static void editor_delete_confirm(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, struct kl_rect *button, uint64_t now_us);
static long editor_resolve(struct cal_view *view, uint64_t now_us);
static void editor_save(struct cal_view *view, uint64_t now_us);
static void editor_delete(struct cal_view *view, uint64_t now_us);
static void editor_copy_title(char *to, size_t size, const char *from);
static int editor_parse_date(const char *text, struct cal_date *date);
static int editor_field_date(const struct cal_view *view, struct cal_date *date);
static void editor_details(struct cal_view *view, const struct cal_date *date, const char *text);
static int editor_parse_minute(const char *text, int *minute);

/*
 * Reports the title a new event of a calendar takes.
 */
const char *
editor_title(
	enum cal_list list)
{
	if ((unsigned)list >= CAL_LISTS)
		return "";
	return editor_titles[list];
}

/*
 * Opens the editor on a new event of a calendar on a day, with its title
 * and the hour from 9.
 */
void
editor_new(
	struct cal_view *view,
	enum cal_list list,
	const struct cal_date *date)
{
	/* The new event's fields. */
	memset(&view->edit, 0, sizeof(view->edit));
	view->edit.list = list;
	view->edit.date = *date;
	view->edit.start = CAL_NEW_START;
	view->edit.end = CAL_NEW_END;
	view->edit_index = -1;
	view->editing = 1;
	editor_details(view, date, NULL);
	kl_field_set(&view->edit_title, editor_title(list));
	kl_field_set(&view->edit_start, "09:00");
	kl_field_set(&view->edit_end, "10:00");
	cal_log("EDIT new list=%s", cal_list_name(list));
}

/*
 * Opens a kept item in the editor: an event's title, times and calendar;
 * a memo kept on a day can only be deleted.
 */
void
editor_open(
	struct cal_view *view,
	long index,
	const struct view_entry *turn,
	uint64_t now_us)
{
	const struct cal_item *items;
	const struct ce_group *group;
	const struct ce_event *master;
	struct cal_date day;
	int repeats;
	int spans;
	char text[16];
	size_t count;
	int start;
	int end;

	/* An item that is there. */
	items = cal_items(&count);
	if (index < 0 || (size_t)index >= count)
		return;

	/* Its fields. */
	view->edit = items[index];
	view->edit.text = NULL;
	view->edit_index = index;
	view->editing = 1;
	kl_field_set(&view->edit_title, items[index].title);

	/*
	 * A repeating event, one over more days and one whose end this program
	 * cannot write keep their days and times: they are shown, not changed.
	 */
	group = cal_store_group(index);
	day = items[index].date;
	repeats = 0;
	spans = 0;
	master = NULL;
	if (group != NULL && !items[index].memo) {
		master = group->master;
		repeats = group->rule_count != 0 || group->date_count != 0 || group->turn_count != 0 || group->change_count != 0 || master->original[0] != '\0';
		if (turn != NULL) {
			spans = !cal_same_day(&turn->first, &turn->last);
			if (repeats)
				day = turn->first;
		}
	}

	/* Its day and its details; a long text's start alone. */
	editor_details(view, &day, items[index].text);
	if (view->edit_text_rest != 0U && !items[index].memo)
		cal_view_notice(view, "Only the start of the details is shown.", now_us);

	/* What a save or delete checks the files have not changed. */
	view->edit_number = cal_store_number(index);
	if (group != NULL)
		(void)ce_group_copy(group, &view->edit_group);
	view->edit_repeats = repeats;
	view->edit_fixed = repeats || spans || (master != NULL && (master->marks & (CE_END_UNREAD | CE_LENGTH_DURATION)) != 0U);
	if (repeats && turn != NULL && (turn->marks & CAL_TURN_PARTLY) != 0U)
		cal_view_notice(view, "Only some of its repeats are shown.", now_us);
	else if (repeats)
		cal_view_notice(view, "This event repeats. Changes apply to all of it.", now_us);

	/* An event of the whole day shows the hour from 9 for when it is turned off. */
	start = items[index].start;
	end = items[index].end;
	view->edit_first = items[index].start;
	view->edit_last = items[index].end;
	if (repeats && turn != NULL && !items[index].all_day) {
		start = turn->start;
		end = turn->end;
		view->edit_first = start;
		view->edit_last = end;
	}
	if (items[index].all_day) {
		start = CAL_NEW_START;
		end = CAL_NEW_END;
	}

	/* The times in their fields. */
	(void)snprintf(text, sizeof(text), "%02d:%02d", start / 60, start % 60);
	kl_field_set(&view->edit_start, text);
	(void)snprintf(text, sizeof(text), "%02d:%02d", end / 60, end % 60);
	kl_field_set(&view->edit_end, text);
	cal_log("EDIT open index=%ld memo=%d", index, items[index].memo);
}

/*
 * Draws the editor: its title, the event's title, its date and whether all
 * day, its start and end, its details, its calendar, and Save, Delete and
 * Cancel (a memo kept on a day: its words, Delete and Cancel).  The
 * calendars and the buttons stand at the editor's bottom; the details take
 * what room is left above them.
 */
void
editor_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect field;
	struct kl_rect button;
	struct cal_date date;
	const char *heading;
	char line[96];
	unsigned changes;
	unsigned hit;
	int clicked;
	int error;
	int lists;
	int on;
	int x;
	int y;
	int i;

	/* The field asked to take the keyboard, its text all selected (typing replaces it). */
	if (view->edit_focus == CAL_ID_EDIT_TITLE) {
		view->edit_title.anchor = 0U;
		view->edit_title.caret = view->edit_title.length;
		kl_ui_set_focus(ui, view->edit_focus, 0U);
		view->edit_focus = 0U;
	} else if (view->edit_focus == CAL_ID_EDIT_DATE) {
		view->edit_date.anchor = 0U;
		view->edit_date.caret = view->edit_date.length;
		kl_ui_set_focus(ui, view->edit_focus, 0U);
		view->edit_focus = 0U;
	}

	/* The title of the editor and the day. */
	x = area->x + 4;
	y = area->y + 22;
	heading = "Edit Event";
	if (view->edit.memo)
		heading = "Memo";
	else if (view->edit_index < 0)
		heading = "New Event";
	(void)kl_text_draw(style->text, style->canvas, x, y, heading, strlen(heading), 18U, 1, style->theme->text);

	/* The day under it: the date field's while it reads, nothing while it does not. */
	date = view->edit.date;
	error = 0;
	if (!view->edit.memo)
		error = editor_field_date(view, &date);
	line[0] = '\0';
	if (error == 0)
		(void)snprintf(line, sizeof(line), "%s %d %s %d", cal_weekday_name(cal_weekday(&date)), date.day, cal_month_name(date.month), date.year);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, line, 12U, 0, area->width - 8, style->theme->text_secondary);
	y += 36;

	/* A memo: its title only. */
	if (view->edit.memo) {
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, view->edit.title, 13U, 0, area->width - 8, style->theme->text);
		y += 40;
	} else {
		/* The title. */
		field.x = x;
		field.y = y;
		field.width = area->width - 8;
		field.height = 32;
		changes = kl_field(ui, style, CAL_ID_EDIT_TITLE, &field, &view->edit_title, "Title");
		if ((changes & KL_FIELD_CHANGED) != 0U)
			view->edit_changed = 1;
		y += 42;

		/* Days and times that cannot be changed here are shown as words. */
		if (view->edit_fixed)
			y = editor_fixed_when(view, style, x, y);

		/* The date, and whether all day, on one row. */
		field.y = y;
		field.width = CAL_DATE_WIDTH;
		changes = 0U;
		if (!view->edit_fixed)
			changes = kl_field(ui, style, CAL_ID_EDIT_DATE, &field, &view->edit_date, "2026-12-31");
		if ((changes & KL_FIELD_CHANGED) != 0U) {
			/* The day under the title is drawn again. */
			view->edit_changed = 1;
			view->again = 1;
		}
		if (!view->edit_fixed) {
			(void)kl_text_draw(style->text, style->canvas, x + CAL_DATE_WIDTH + 12, y + 18, "All day", strlen("All day"), 13U, 0, style->theme->text);
			on = view->edit.all_day;
			clicked = kl_switch(ui, style, CAL_ID_EDIT_ALL_DAY, x + area->width - 60, y, &on, 0U);
			if (clicked) {
				view->edit.all_day = on;
				view->edit_changed = 1;
			}
			y += 42;
		}

		/* The start and the end, while not all day. */
		if (!view->edit.all_day && !view->edit_fixed) {
			(void)kl_text_draw(style->text, style->canvas, x, y + 21, "From", strlen("From"), 13U, 0, style->theme->text_secondary);
			field.x = x + 44;
			field.y = y;
			field.width = (area->width - 8 - 44 - 36) / 2;
			field.height = 32;
			changes = kl_field(ui, style, CAL_ID_EDIT_START, &field, &view->edit_start, "09:00");
			if ((changes & KL_FIELD_CHANGED) != 0U)
				view->edit_changed = 1;
			(void)kl_text_draw(style->text, style->canvas, field.x + field.width + 10, y + 21, "to", strlen("to"), 13U, 0, style->theme->text_secondary);
			field.x += field.width + 36;
			changes = kl_field(ui, style, CAL_ID_EDIT_END, &field, &view->edit_end, "10:00");
			if ((changes & KL_FIELD_CHANGED) != 0U)
				view->edit_changed = 1;
			y += 42;
		}

		/* The details, in the room left above the calendars. */
		lists = area->y + area->height - CAL_EDIT_LISTS;
		field.x = x;
		field.y = y;
		field.width = area->width - 8;
		field.height = lists - 10 - y;
		changes = kl_text_area(ui, style, CAL_ID_EDIT_TEXT, &field, &view->edit_text, "Details");
		if ((changes & KL_FIELD_CHANGED) != 0U) {
			view->edit_text_changed = 1;
			view->edit_changed = 1;
		}

		/* Asking before every turn of a repeating event is deleted: the words in place of the calendars. */
		if (view->edit_confirm)
			(void)kl_text_draw_fit(style->text, style->canvas, x, lists + 24, "All of its events will be deleted.", 13U, 0, area->width - 8, style->theme->text);

		/* The calendar: a dot and name for each, the one chosen ringed. */
		for (i = 0; i < CAL_LISTS && !view->edit_confirm; i++) {
			button.x = x + (i % 2) * ((area->width - 8) / 2);
			button.y = lists + (i / 2) * 30;
			button.width = (area->width - 8) / 2 - 4;
			button.height = 26;
			hit = kl_ui_hit(ui, CAL_ID_EDIT_LIST, (uint32_t)i, &button);
			if ((hit & KL_HIT_CLICKED) != 0U && view->edit.list != (enum cal_list)i) {
				view->edit.list = (enum cal_list)i;
				view->edit_changed = 1;
			}
			if ((enum cal_list)i == view->edit.list)
				kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->selection);
			else if ((hit & KL_HIT_HOT) != 0U)
				kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->hover);
			kl_canvas_circle(style->canvas, (float)button.x + 14.0f, (float)button.y + 13.0f, 5.0f, cal_list_color((enum cal_list)i));
			(void)kl_text_draw(style->text, style->canvas, button.x + 26, button.y + 18, cal_list_name((enum cal_list)i), strlen(cal_list_name((enum cal_list)i)), 12U, 0, style->theme->text);
		}

		/* The buttons at the bottom. */
		y = area->y + area->height - CAL_EDIT_BUTTONS;
	}

	/* Save (an event), Delete (one kept), Cancel. */
	button.width = 72;
	button.height = 32;
	button.y = y;
	button.x = area->x + area->width - 4 - button.width;
	if (view->edit_confirm) {
		editor_delete_confirm(view, ui, style, &button, now_us);
		return;
	}
	if (!view->edit.memo) {
		clicked = kl_button(ui, style, CAL_ID_EDIT_SAVE, &button, "Save", KL_BUTTON_PRIMARY);
		if (clicked)
			editor_save(view, now_us);
		button.x -= button.width + 6;
	}

	/* Cancel closes the editor. */
	clicked = kl_button(ui, style, CAL_ID_EDIT_CANCEL, &button, "Cancel", 0U);
	if (clicked) {
		view->editing = 0;
		cal_log("EDIT cancel");
	}

	/* Delete, for one kept; a repeating event's asks first. */
	if (view->edit_index >= 0) {
		button.x -= button.width + 6;
		clicked = kl_button(ui, style, CAL_ID_EDIT_DELETE, &button, "Delete", 0U);
		if (clicked && view->edit_repeats) {
			view->edit_confirm = 1;
			view->again = 1;
		} else if (clicked) {
			editor_delete(view, now_us);
		}
	}
}

/*
 * Draws the days and times of an event whose days and times are not changed
 * here, as words.  Returns where the next row begins.
 */
static int
editor_fixed_when(
	const struct cal_view *view,
	const struct kl_style *style,
	int x,
	int y)
{
	char line[96];
	struct cal_date date;
	int error;

	error = editor_field_date(view, &date);
	if (error != 0)
		date = view->edit.date;
	if (view->edit.all_day)
		(void)snprintf(line, sizeof(line), "%04d-%02d-%02d  All day", date.year, date.month, date.day);
	else
		(void)snprintf(line, sizeof(line), "%04d-%02d-%02d  %02d:%02d to %02d:%02d", date.year, date.month, date.day,
			view->edit_first / 60, view->edit_first % 60, view->edit_last / 60, view->edit_last % 60);
	(void)kl_text_draw(style->text, style->canvas, x, y + 18, line, strlen(line), 13U, 0, style->theme->text_secondary);

	return y + 34;
}

/* Draws the buttons that delete every turn of a repeating event or keep it. */
static void
editor_delete_confirm(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	struct kl_rect *button,
	uint64_t now_us)
{
	int clicked;

	button->width = 96;
	button->x -= 24;
	clicked = kl_button(ui, style, CAL_ID_EDIT_DELETE_ALL, button, "Delete All", KL_BUTTON_PRIMARY);
	if (clicked)
		editor_delete(view, now_us);
	button->x -= button->width + 6;
	clicked = kl_button(ui, style, CAL_ID_EDIT_KEEP, button, "Cancel", 0U);
	if (clicked) {
		view->edit_confirm = 0;
		view->again = 1;
	}
}

/*
 * Finds the item the editor opened, as the files are now: -1 with a notice
 * when it is gone or was changed elsewhere.
 */
static long
editor_resolve(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct ce_group *group;
	long index;
	int same;

	index = cal_store_index(view->edit_number);
	group = cal_store_group(index);
	same = 0;
	if (group != NULL && view->edit_group != NULL)
		same = ce_group_same(group, view->edit_group);
	if (!same) {
		cal_view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		cal_log("EVENT changed elsewhere index=%ld", index);
		return -1L;
	}

	return index;
}

/*
 * Draws the editor as a card over the months' card (a window too narrow
 * for the panel), at its right under its bar; under the card, the months
 * take no click while it is open.
 */
void
editor_over(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *main,
	uint64_t now_us)
{
	struct kl_rect card;
	struct kl_rect editor;
	const struct pn_look *look;

	/* The months' card takes the clicks the editor's card does not. */
	(void)kl_ui_hit(ui, CAL_ID_EDIT_VEIL, 0U, main);

	/* The card: fixed overlay width and inset at the right, even on glass. */
	look = cal_view_look(view);
	card.width = CAL_OVER_WIDTH;
	if (card.width > main->width - 2 * CAL_OVER_INSET)
		card.width = main->width - 2 * CAL_OVER_INSET;
	card.x = main->x + main->width - CAL_OVER_INSET - card.width;
	card.y = main->y + CAL_TOPBAR;
	card.height = 92 + 2 * (CAL_KIND_HEIGHT + 8) + 52 + 14;
	view->edit_card = card;

	/* Opaque over the months even on glass: the shadow, the card and its edge. */
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, CAL_COLOR_SURFACE);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, 1.0f, style->theme->panel_edge);

	/* The editor within it, inset as in the panel. */
	editor.x = card.x + 14;
	editor.y = card.y + 14;
	editor.width = card.width - 28;
	editor.height = card.height - 28;
	editor_draw(view, ui, style, &editor, now_us);
}

/* Keeps the event of the editor (its date and times read from their fields) and closes the editor. */
static void
editor_save(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct cal_item *items;
	struct cal_item item;
	char *kept_words;
	char *joined;
	size_t count;
	size_t shown;
	size_t rest;
	long index;
	long kept;
	int start;
	int end;
	int same;
	int error;

	/* The item the editor opened, unless it was changed elsewhere. */
	if (view->edit_index >= 0) {
		index = editor_resolve(view, now_us);
		if (index < 0)
			return;
		view->edit_index = index;
	}

	/* Its title and day; a fixed day and times stay the item's. */
	item = view->edit;
	editor_copy_title(item.title, sizeof(item.title), view->edit_title.text);
	if (item.title[0] == '\0')
		(void)snprintf(item.title, sizeof(item.title), "%s", editor_title(item.list));
	error = 0;
	if (!view->edit_fixed)
		error = editor_field_date(view, &item.date);
	if (error != 0) {
		cal_view_notice(view, "Write the date as 2026-12-31.", now_us);
		view->edit_focus = CAL_ID_EDIT_DATE;
		view->again = 1;
		return;
	}

	/* Its times. */
	if (!item.all_day && !view->edit_fixed) {
		error = editor_parse_minute(view->edit_start.text, &start);
		if (error == 0)
			error = editor_parse_minute(view->edit_end.text, &end);
		if (error != 0) {
			cal_view_notice(view, "Write the times as 09:30.", now_us);
			return;
		}

		/* An end before the start is the start. */
		if (end < start)
			end = start;
		item.start = start;
		item.end = end;
	}

	/*
	 * Its details: the kept words when the area was not typed in; else the
	 * area's, with the kept words that did not fit after them.
	 */
	items = cal_items(&count);
	kept_words = NULL;
	if (view->edit_index >= 0 && (size_t)view->edit_index < count)
		kept_words = items[view->edit_index].text;
	joined = NULL;
	if (view->edit_index >= 0 && !view->edit_text_changed) {
		item.text = kept_words;
	} else if (view->edit_text_rest == 0U || kept_words == NULL) {
		item.text = view->edit_text.text;
	} else {
		shown = view->edit_text.length;
		rest = strlen(kept_words + view->edit_text_rest);
		joined = malloc(shown + rest + 1U);
		if (joined == NULL) {
			cal_view_notice(view, "The event could not be kept.", now_us);
			return;
		}
		memcpy(joined, view->edit_text.text, shown);
		memcpy(joined + shown, kept_words + view->edit_text_rest, rest + 1U);
		item.text = joined;
	}

	/* Kept. */
	error = cal_store_save_event(view->edit_index, &item, &kept);
	free(joined);
	cal_log("EVENT saved index=%ld list=%s date=%04d-%02d-%02d all_day=%d start=%d end=%d error=%d", kept, cal_list_name(item.list), item.date.year, item.date.month, item.date.day, item.all_day, item.start, item.end, error);
	if (error == ESTALE) {
		cal_model_rescan();
		cal_view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		return;
	}
	if (error != 0) {
		cal_view_notice(view, "The event could not be kept.", now_us);
		return;
	}

	/* A new day is chosen and brought into view. */
	same = cal_same_day(&item.date, &view->edit.date);
	if (!same) {
		cal_view_select(view, &item.date, now_us);
		cal_view_reveal(view, &item.date);
	}

	/* The editor closes. */
	view->editing = 0;
	cal_view_notice(view, "Event saved.", now_us);
}

/* Deletes the item of the editor and closes the editor. */
static void
editor_delete(
	struct cal_view *view,
	uint64_t now_us)
{
	long index;
	int error;

	/* The item the editor opened, unless it was changed elsewhere. */
	index = editor_resolve(view, now_us);
	if (index < 0)
		return;
	view->edit_index = index;

	/* Removed. */
	error = cal_store_delete(view->edit_index);
	cal_log("EVENT deleted index=%ld error=%d", view->edit_index, error);
	if (error == ESTALE) {
		cal_model_rescan();
		cal_view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		return;
	}
	if (error != 0) {
		cal_view_notice(view, "It could not be deleted.", now_us);
		return;
	}

	/* The editor closes. */
	view->editing = 0;
	view->edit_index = -1;
	cal_view_notice(view, "Deleted.", now_us);
}

/* Copies a title into a room, cut before a whole UTF-8 character that does not fit. */
static void
editor_copy_title(
	char *to,
	size_t size,
	const char *from)
{
	size_t length;

	/* As much as fits with the NUL, not into the middle of a character. */
	length = strlen(from);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The bytes and the NUL. */
	memcpy(to, from, length);
	to[length] = '\0';
}

/* Reads a date "YYYY-MM-DD" of a day there is, in the years the editor takes; EINVAL for anything else. */
static int
editor_parse_date(
	const char *text,
	struct cal_date *date)
{
	int year;
	int month;
	int day;
	int days;
	int i;

	/* Ten characters: digits with a '-' after the year and after the month. */
	for (i = 0; i < 10; i++) {
		if (i == 4 || i == 7) {
			if (text[i] != '-')
				return EINVAL;
		} else if (text[i] < '0' || text[i] > '9') {
			return EINVAL;
		}
	}
	if (text[10] != '\0')
		return EINVAL;

	/* Their values. */
	year = (text[0] - '0') * 1000 + (text[1] - '0') * 100 + (text[2] - '0') * 10 + (text[3] - '0');
	month = (text[5] - '0') * 10 + (text[6] - '0');
	day = (text[8] - '0') * 10 + (text[9] - '0');
	if (year < CAL_EDIT_YEAR_FIRST || year > CAL_EDIT_YEAR_LAST || month < 1 || month > 12)
		return EINVAL;
	days = cal_days_in_month(year, month);
	if (day < 1 || day > days)
		return EINVAL;

	/* Succeeded: the day. */
	date->year = year;
	date->month = month;
	date->day = day;
	return 0;
}

/*
 * Reads the day of the editor's date field: the event's own while the field
 * is as it was filled (another program's may be outside the years the editor
 * takes), else the day written, within those years; EINVAL for anything else.
 */
static int
editor_field_date(
	const struct cal_view *view,
	struct cal_date *date)
{
	char filled[32];
	int same;
	int error;

	/* Left as it was filled. */
	(void)snprintf(filled, sizeof(filled), "%04d-%02d-%02d", view->edit.date.year, view->edit.date.month, view->edit.date.day);
	same = strcmp(view->edit_date.text, filled);
	if (same == 0) {
		*date = view->edit.date;
		return 0;
	}

	/* A day written over it. */
	error = editor_parse_date(view->edit_date.text, date);
	if (error != 0)
		return error;

	/* Succeeded: the day written. */
	return 0;
}

/*
 * Fills the editor's date and details from an event's day and words and
 * forgets any change.  Words longer than the area holds show their start,
 * cut before a character (a CR LF stays whole), with where the rest begins
 * kept for saving.
 */
static void
editor_details(
	struct cal_view *view,
	const struct cal_date *date,
	const char *text)
{
	char clean[CAL_TEXT_MAX];
	char line[32];
	size_t length;
	size_t back;
	int cut;

	/* The day. */
	(void)snprintf(line, sizeof(line), "%04d-%02d-%02d", date->year, date->month, date->day);
	kl_field_set(&view->edit_date, line);

	/* The words, and where the part not shown begins. */
	if (text == NULL)
		text = "";
	length = strlen(text);
	view->edit_text_rest = 0U;
	if (length > CAL_TEXT_MAX - 1U) {
		length = CAL_TEXT_MAX - 1U;
		for (back = 0U; back < 3U && ((unsigned char)text[length] & 0xc0U) == 0x80U; back++)
			length--;
		if (text[length - 1U] == '\r' && text[length] == '\n')
			length--;
		view->edit_text_rest = length;
	}

	/* The part shown, as the area keeps it. */
	(void)cal_text_clean(clean, sizeof(clean), text, length, &cut);
	kl_text_area_set(&view->edit_text, clean);
	view->edit_text_changed = 0;
	view->edit_changed = 0;

	/* A new editor: nothing of the event before. */
	ce_group_free(view->edit_group);
	view->edit_group = NULL;
	view->edit_number = 0;
	view->edit_repeats = 0;
	view->edit_fixed = 0;
	view->edit_confirm = 0;
}

/* Reads a time "H:MM" or "HH:MM" as minutes of the day; EINVAL for anything else. */
static int
editor_parse_minute(
	const char *text,
	int *minute)
{
	int hour;
	int minutes;
	int read;

	/* The hour and the minutes. */
	read = sscanf(text, "%d:%d", &hour, &minutes);
	if (read != 2)
		return EINVAL;
	if (hour < 0 || hour > 23 || minutes < 0 || minutes > 59)
		return EINVAL;

	/* Succeeded: the minutes of the day. */
	*minute = hour * 60 + minutes;
	return 0;
}

/*
 * Opens the editor on an event that is not kept yet, with what it holds:
 * its title, day, whether all day, times and calendar.
 */
void
editor_unsaved(
	struct cal_view *view,
	const struct cal_item *item)
{
	char text[16];

	/* The new event's fields; unsaved, it counts as changed, so that no text dropped later throws it away. */
	view->edit = *item;
	view->edit.memo = 0;
	view->edit.text = NULL;
	view->edit_index = -1;
	view->editing = 1;
	editor_details(view, &item->date, item->text);
	view->edit_changed = 1;
	kl_field_set(&view->edit_title, item->title);
	(void)snprintf(text, sizeof(text), "%02d:%02d", item->start / 60, item->start % 60);
	kl_field_set(&view->edit_start, text);
	(void)snprintf(text, sizeof(text), "%02d:%02d", item->end / 60, item->end % 60);
	kl_field_set(&view->edit_end, text);
}
