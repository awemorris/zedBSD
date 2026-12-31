/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The card of the calculations made.  Under its title are the calculations,
 * the newest first, with a heading where the day changes (today, yesterday,
 * earlier, by the local time).  Each shows its expression over its answer,
 * both ending at the right; a long expression is cut after its beginning, a
 * long answer takes a power of ten with fewer digits.  Only the rows in sight
 * are drawn.  A press asks to put the answer into the expression, a second
 * press at once to take the whole expression back.
 */

#include "history-view.h"
#include "view-text.h"

#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>
#include <keiland/keiland_tr.h>

#include <string.h>
#include <time.h>

/* The margins inside the card, and the height of its title's row. */
#define HISTORY_MARGIN		12
#define HISTORY_FOOT		8
#define HISTORY_TITLE		44

/* The height of a heading and of a row, and the space beside a row's ground and its corner. */
#define HISTORY_HEADING		28
#define HISTORY_ROW		52
#define HISTORY_ROW_SIDE	6
#define HISTORY_ROW_RADIUS	8.0f

/* The text sizes of a heading, an expression and an answer. */
#define HISTORY_TEXT_HEADING	12U
#define HISTORY_TEXT_EXPRESSION	13U
#define HISTORY_TEXT_ANSWER	17U

/* The room beside the Clear button's word, and the space between the title's buttons. */
#define HISTORY_BUTTON_PAD	14
#define HISTORY_BUTTON_GAP	6

/* The room of an expression as shown in a row, and the mark of what is cut off. */
#define HISTORY_TEXT_ROOM	1024
#define HISTORY_ELLIPSIS	"\xe2\x80\xa6"

/* Where today and yesterday begin, in seconds since 1970. */
struct history_days {
	int64_t today;
	int64_t yesterday;
};

/*
 * The headings, in English; translated when drawn.
 */
static const char *const history_headings[] = {"Today", "Yesterday", "Earlier"};

static void history_find_days(int64_t now, struct history_days *days);
static int history_group(const struct calc_history_entry *entry, const struct history_days *days);
static int history_height(const struct calc_history *history, const struct history_days *days);
static void history_list_rect(const struct kl_rect *rect, struct kl_rect *list);
static enum calc_history_choice history_draw_title(struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, const struct calc_history *history, int over);
static void history_draw_empty(const struct kl_style *style, const struct kl_rect *list);
static enum calc_history_choice history_draw_rows(struct calc_history_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *list, const struct calc_history *history, const struct calc_locale *locale, const struct history_days *days);
static enum calc_history_choice history_draw_row(struct calc_history_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *list, const struct calc_history *history, const struct calc_locale *locale, int index, int top);
static size_t history_fit_expression(const struct kl_style *style, const struct calc_expression *expression, const struct calc_locale *locale, int room, char *text, size_t size);
static size_t history_fit_answer(const struct kl_style *style, const struct number *answer, const struct calc_locale *locale, int room, char *text, size_t size);

/*
 * Starts a history's view at its top.
 */
int
calc_history_view_init(
	struct calc_history_view *view)
{
	int error;

	/* Nothing chosen yet. */
	memset(view, 0, sizeof(*view));
	view->chosen = -1;

	/* The rows scroll up and down. */
	error = kl_scroll_init(&view->scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* Succeeded: the view is ready. */
	return 0;
}

/*
 * Lets go what the history's view holds.
 */
void
calc_history_view_release(
	struct calc_history_view *view)
{
	/* The scroll holds a finger's scroller. */
	kl_scroll_release(&view->scroll);
}

/*
 * Draws the card of the history and takes what is pressed on it.
 */
enum calc_history_choice
calc_history_view_draw(
	struct calc_history_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	const struct calc_history *history,
	const struct calc_locale *locale,
	int over,
	int64_t now,
	uint64_t now_us)
{
	struct history_days days;
	struct kl_rect list;
	enum calc_history_choice choice;
	enum calc_history_choice row;
	int moving;

	/* The rows' height and where they are scrolled to. */
	view->chosen = -1;
	view->moving = 0;
	history_find_days(now, &days);
	history_list_rect(rect, &list);
	view->content_height = history_height(history, &days);
	kl_scroll_set_size(&view->scroll, (double)list.width, (double)view->content_height,
	    (double)list.width, (double)list.height);
	moving = kl_scroll_step(&view->scroll, now_us);
	if (moving != 0)
		view->moving = 1;

	/* The title and its buttons, then the rows or that there are none. */
	choice = history_draw_title(ui, style, rect, history, over);
	if (history->count == 0) {
		history_draw_empty(style, &list);
		return choice;
	}

	/* Takes the finger's scroll, then draws the rows inside the viewport. */
	kl_ui_scroll_region(ui, CALC_ID_HISTORY, &list, &view->scroll);
	kl_canvas_clip_push(style->canvas, &list);
	row = history_draw_rows(view, ui, style, &list, history, locale, &days);
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->scroll, style->canvas, &list, style->theme, now_us);
	if (row != CALC_HISTORY_NOTHING)
		return row;

	/* Succeeded: what the title's buttons chose. */
	return choice;
}

/*
 * Finds the entry at a height of the window.
 */
int
calc_history_view_at(
	const struct calc_history_view *view,
	const struct kl_rect *rect,
	const struct calc_history *history,
	int64_t now,
	double y)
{
	struct history_days days;
	struct kl_rect list;
	int group;
	int before;
	int top;
	int i;

	/* Only within the rows' viewport. */
	history_list_rect(rect, &list);
	if (y < (double)list.y || y >= (double)(list.y + list.height))
		return -1;

	/* Down the headings and the rows, where they are scrolled to. */
	history_find_days(now, &days);
	top = list.y - (int)view->scroll.y;
	before = -1;
	for (i = 0; i < history->count; i++) {
		group = history_group(&history->entries[i], &days);
		if (group != before)
			top += HISTORY_HEADING;

		/* A new heading's group. */
		before = group;
		if (y >= (double)top && y < (double)(top + HISTORY_ROW))
			return i;

		/* Passes the row. */
		top += HISTORY_ROW;
	}

	/* No row stands there. */
	return -1;
}

/*
 * Asks whether all the calculations are to be removed.
 */
int
calc_history_view_confirm(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	const char *labels[2];
	const char *question;
	const char *detail;
	int chosen;

	/* "Clear" is the main button; Esc keeps them. */
	labels[0] = kl_tr("Clear");
	labels[1] = kl_tr("Cancel");
	question = kl_tr("Clear the history?");
	detail = kl_tr("Every calculation in it is removed.");
	chosen = kl_dialog(ui, style, CALC_ID_HISTORY_DIALOG, area, question, detail, labels, 2);

	/* Succeeded: the button chosen, or -1. */
	return chosen;
}

/* Finds where today and yesterday began, by the local time. */
static void
history_find_days(
	int64_t now,
	struct history_days *days)
{
	struct tm local;
	struct tm *found;
	time_t seconds;
	time_t start;

	/* A time the calendar cannot tell puts everything in today. */
	days->today = 0;
	days->yesterday = 0;
	seconds = (time_t)now;
	found = localtime_r(&seconds, &local);
	if (found == NULL)
		return;

	/* Midnight of today. */
	local.tm_hour = 0;
	local.tm_min = 0;
	local.tm_sec = 0;
	local.tm_isdst = -1;
	start = mktime(&local);
	days->today = (int64_t)start;

	/* Midnight a day before, whatever that day's length. */
	local.tm_mday -= 1;
	local.tm_hour = 0;
	local.tm_min = 0;
	local.tm_sec = 0;
	local.tm_isdst = -1;
	start = mktime(&local);
	days->yesterday = (int64_t)start;
}

/* Tells which heading an entry is under: 0 today, 1 yesterday, 2 earlier. */
static int
history_group(
	const struct calc_history_entry *entry,
	const struct history_days *days)
{
	/* Today. */
	if (entry->when >= days->today)
		return 0;

	/* Yesterday. */
	if (entry->when >= days->yesterday)
		return 1;

	/* Succeeded: before yesterday. */
	return 2;
}

/* Adds up the heights of the headings and the rows. */
static int
history_height(
	const struct calc_history *history,
	const struct history_days *days)
{
	int group;
	int before;
	int height;
	int i;

	/* A heading where the group changes, and a row for each entry. */
	height = 0;
	before = -1;
	for (i = 0; i < history->count; i++) {
		group = history_group(&history->entries[i], days);
		if (group != before)
			height += HISTORY_HEADING;

		/* The group of this entry. */
		before = group;
		height += HISTORY_ROW;
	}

	/* Succeeded: the whole height. */
	return height;
}

/* Gives the rows' viewport: the card below its title, above its foot. */
static void
history_list_rect(
	const struct kl_rect *rect,
	struct kl_rect *list)
{
	list->x = rect->x;
	list->y = rect->y + HISTORY_TITLE;
	list->width = rect->width;
	list->height = rect->height - HISTORY_TITLE - HISTORY_FOOT;

	/* A card too small has no rows in sight. */
	if (list->height < 0)
		list->height = 0;
}

/* Draws the title, Clear, and the close button of a card over the keys. */
static enum calc_history_choice
history_draw_title(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	const struct calc_history *history,
	int over)
{
	struct kl_rect button;
	enum calc_history_choice choice;
	const char *words;
	unsigned flags;
	int side;
	int right;
	int baseline;
	int pressed;
	int width;

	/* The title at the left. */
	choice = CALC_HISTORY_NOTHING;
	words = kl_tr("History");
	baseline = kl_text_center(style->theme->text_title, rect->y, HISTORY_TITLE);
	(void)kl_text_draw(style->text, style->canvas, rect->x + HISTORY_MARGIN, baseline, words, strlen(words),
	    style->theme->text_title, 1, style->theme->text);

	/* The close button at the far right of a card over the keys. */
	side = style->theme->control_height;
	right = rect->x + rect->width - HISTORY_MARGIN;
	if (over != 0) {
		button.x = right - side;
		button.y = rect->y + (HISTORY_TITLE - side) / 2;
		button.width = side;
		button.height = side;
		pressed = kl_icon_button(ui, style, CALC_ID_HISTORY_CLOSE, 0U, &button, KL_ICON_CLOSE, side / 2, KL_BUTTON_QUIET);
		if (pressed != 0)
			choice = CALC_HISTORY_CLOSE;

		/* Clear stands before the close button. */
		right = button.x - HISTORY_BUTTON_GAP;
	}

	/* Clear before it; it does nothing while there is nothing. */
	words = kl_tr("Clear");
	width = kl_text_width(style->text, words, strlen(words), style->theme->text_body, 1);
	button.width = width + 2 * HISTORY_BUTTON_PAD;
	button.height = side;
	button.x = right - button.width;
	button.y = rect->y + (HISTORY_TITLE - side) / 2;
	flags = 0U;
	if (history->count == 0)
		flags = KL_BUTTON_DISABLED;

	/* Draws Clear. */
	pressed = kl_button(ui, style, CALC_ID_HISTORY_CLEAR, &button, words, flags);
	if (pressed != 0)
		choice = CALC_HISTORY_CLEAR_ASKED;

	/* Succeeded: what was pressed. */
	return choice;
}

/* Says in the middle of the viewport that there is no calculation. */
static void
history_draw_empty(
	const struct kl_style *style,
	const struct kl_rect *list)
{
	const char *words;
	int width;
	int baseline;

	/* Measures the words, then draws them in the middle. */
	words = kl_tr("No calculations yet");
	width = kl_text_width(style->text, words, strlen(words), style->theme->text_body, 0);
	baseline = kl_text_center(style->theme->text_body, list->y, list->height);
	(void)kl_text_draw(style->text, style->canvas, list->x + (list->width - width) / 2, baseline, words,
	    strlen(words), style->theme->text_body, 0, style->theme->text_faint);
}

/* Draws the headings and the rows in sight and takes the press on one. */
static enum calc_history_choice
history_draw_rows(
	struct calc_history_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *list,
	const struct calc_history *history,
	const struct calc_locale *locale,
	const struct history_days *days)
{
	enum calc_history_choice choice;
	enum calc_history_choice row;
	const char *words;
	int bottom;
	int group;
	int before;
	int top;
	int baseline;
	int i;

	/* Walks down from the top of the scrolled rows. */
	choice = CALC_HISTORY_NOTHING;
	bottom = list->y + list->height;
	top = list->y - (int)view->scroll.y;
	before = -1;
	for (i = 0; i < history->count && top < bottom; i++) {
		/* A heading where the day changes. */
		group = history_group(&history->entries[i], days);
		if (group != before) {
			if (top + HISTORY_HEADING > list->y) {
				words = kl_tr(history_headings[group]);
				baseline = kl_text_center(HISTORY_TEXT_HEADING, top, HISTORY_HEADING);
				(void)kl_text_draw(style->text, style->canvas, list->x + HISTORY_MARGIN, baseline, words,
				    strlen(words), HISTORY_TEXT_HEADING, 1, style->theme->text_secondary);
			}

			/* The rows of the day start below the heading. */
			top += HISTORY_HEADING;
			before = group;
		}

		/* The row, when in sight. */
		if (top + HISTORY_ROW > list->y && top < bottom) {
			row = history_draw_row(view, ui, style, list, history, locale, i, top);
			if (row != CALC_HISTORY_NOTHING)
				choice = row;
		}

		/* Passes the row. */
		top += HISTORY_ROW;
	}

	/* Succeeded: what was pressed. */
	return choice;
}

/* Draws one calculation with its top at top, and takes a press on it. */
static enum calc_history_choice
history_draw_row(
	struct calc_history_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *list,
	const struct calc_history *history,
	const struct calc_locale *locale,
	int index,
	int top)
{
	char expression[HISTORY_TEXT_ROOM];
	char answer[CALC_ANSWER_ROOM];
	const struct calc_history_entry *entry;
	struct kl_rect ground;
	struct kl_rect hit;
	size_t length;
	unsigned state;
	int room;
	int right;
	int width;
	int baseline;
	int end;

	/* The part of the row in sight takes the pointer. */
	hit.x = list->x;
	hit.y = top;
	hit.width = list->width;
	hit.height = HISTORY_ROW;
	if (hit.y < list->y) {
		hit.height -= list->y - hit.y;
		hit.y = list->y;
	}

	/* Cuts the part below the viewport. */
	end = list->y + list->height;
	if (hit.y + hit.height > end)
		hit.height = end - hit.y;

	/* Asks about the pointer over that part. */
	state = kl_ui_hit(ui, CALC_ID_HISTORY_ROW, (uint32_t)index, &hit);

	/* Its ground under the pointer. */
	if ((state & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U) {
		ground.x = list->x + HISTORY_ROW_SIDE;
		ground.y = top;
		ground.width = list->width - 2 * HISTORY_ROW_SIDE;
		ground.height = HISTORY_ROW;
		kl_canvas_round(style->canvas, (float)ground.x, (float)ground.y, (float)ground.width, (float)ground.height,
		    HISTORY_ROW_RADIUS, style->theme->hover);
	}

	/* The expression over the answer, both ending at the right. */
	entry = &history->entries[index];
	room = list->width - 2 * HISTORY_MARGIN;
	right = list->x + list->width - HISTORY_MARGIN;
	length = history_fit_expression(style, &entry->expression, locale, room, expression, sizeof(expression));
	width = calc_view_text_width(style, expression, length, HISTORY_TEXT_EXPRESSION, 0);
	baseline = kl_text_center(HISTORY_TEXT_EXPRESSION, top + 5, 20);
	(void)calc_view_text_draw(style, right - width, baseline, expression, length, HISTORY_TEXT_EXPRESSION, 0,
	    style->theme->text_secondary);
	length = history_fit_answer(style, &entry->answer, locale, room, answer, sizeof(answer));
	width = calc_view_text_width(style, answer, length, HISTORY_TEXT_ANSWER, 0);
	baseline = kl_text_center(HISTORY_TEXT_ANSWER, top + 25, 22);
	(void)calc_view_text_draw(style, right - width, baseline, answer, length, HISTORY_TEXT_ANSWER, 0, style->theme->text);

	/* The second press of two at once comes with a click too. */
	if ((state & KL_HIT_CLICKED) == 0U)
		return CALC_HISTORY_NOTHING;

	/* A click is about this row. */
	view->chosen = index;
	if ((state & KL_HIT_DOUBLE) != 0U)
		return CALC_HISTORY_RECALL;

	/* Succeeded: a single press. */
	return CALC_HISTORY_INSERT;
}

/* Writes an expression as shown, cut after its beginning when wider than room. */
static size_t
history_fit_expression(
	const struct kl_style *style,
	const struct calc_expression *expression,
	const struct calc_locale *locale,
	int room,
	char *text,
	size_t size)
{
	char item[CALC_ANSWER_ROOM];
	size_t length;
	size_t used;
	size_t kept;
	int ellipsis;
	int width;
	int cut;
	int i;

	/* Item by item; kept is the longest beginning that leaves room for the mark. */
	ellipsis = calc_view_text_width(style, HISTORY_ELLIPSIS, strlen(HISTORY_ELLIPSIS), HISTORY_TEXT_EXPRESSION, 0);
	used = 0U;
	kept = 0U;
	width = 0;
	cut = 0;
	for (i = 0; i < expression->count; i++) {
		length = calc_format_item(expression, i, locale, item, sizeof(item));
		if (used + length + sizeof(HISTORY_ELLIPSIS) > size) {
			cut = 1;
			break;
		}

		/* Appends the item. */
		memcpy(text + used, item, length);
		used += length;
		width += calc_view_text_width(style, item, length, HISTORY_TEXT_EXPRESSION, 0);
		if (width + ellipsis <= room)
			kept = used;

		/* A row already too wide is cut. */
		if (width > room) {
			cut = 1;
			break;
		}
	}

	/* What does not fit gives way to the mark. */
	if (cut != 0) {
		used = kept;
		memcpy(text + used, HISTORY_ELLIPSIS, strlen(HISTORY_ELLIPSIS));
		used += strlen(HISTORY_ELLIPSIS);
	}

	/* Ends the text. */
	text[used] = '\0';

	/* Succeeded: the text's length. */
	return used;
}

/* Writes an answer as shown; when wider than room, as a power of ten with fewer digits. */
static size_t
history_fit_answer(
	const struct kl_style *style,
	const struct number *answer,
	const struct calc_locale *locale,
	int room,
	char *text,
	size_t size)
{
	enum calc_form form;
	size_t length;
	int digits;
	int width;

	/* All the digits shown first, then a power of ten with one digit less each time. */
	form = CALC_FORM_SHOWN;
	digits = CALC_SHOWN_DIGITS;
	for (;;) {
		length = calc_format_answer(answer, locale, form, digits, text, size);
		width = calc_view_text_width(style, text, length, HISTORY_TEXT_ANSWER, 0);
		if (width <= room)
			break;

		/* The fewest digits are what there is. */
		if (form == CALC_FORM_SCIENTIFIC && digits == 1)
			break;

		/* Each further try has one digit less. */
		if (form == CALC_FORM_SCIENTIFIC)
			digits--;

		/* Tries with a power of ten next. */
		form = CALC_FORM_SCIENTIFIC;
	}

	/* Succeeded: the text's length. */
	return length;
}
