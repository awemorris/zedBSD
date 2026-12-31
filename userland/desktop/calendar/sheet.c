/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes that could not be made (sheet.h): the band over the panel
 * while there are any, and the page that takes the panel, one change at a
 * time: what it is, why, the two sides where they differ, the choices and
 * the service's details.
 *
 * A choice that cannot be taken back, or one that tells others, is asked
 * first.  The choice goes to the window, which hands it to the feed; while
 * it waits for the daemon nothing else can be pressed, and the view stays on
 * the same change while it is still there.  A request to open the page that
 * comes during an edit, or before the first list, is kept until it can be
 * met.
 */

#include "sheet.h"

#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/calendar/feed.h"
#include "userland/desktop/calendar/wish.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The height of a button, the step to the next, and the lines of a value shown. */
#define SHEET_BUTTON		32
#define SHEET_BUTTON_TALL	50
#define SHEET_STEP		40
#define SHEET_LABEL		13U
#define SHEET_LABEL_SIDE	8
#define SHEET_VALUE_LINES	3
#define SHEET_LINE		512U

/* How long a request to open the page is kept before the first list. */
#define SHEET_WANTED_US		5000000U

/* The most lines of the reasons and questions, and of the details. */
#define SHEET_SENTENCE_HEIGHT	(8 * 18)
#define SHEET_DETAIL_HEIGHT	(24 * 18)

/* What ends words cut short. */
#define SHEET_ELLIPSIS		"\xe2\x80\xa6"

/* One choice of the page. */
struct sheet_choice {
	const char *label;
	unsigned how;		/* CF_SETTLE_* */
	int asks;		/* it is asked first */
};

static int sheet_at(struct cal_sheet *sheet, const char *account, uint64_t seq, size_t *at);
static void sheet_turn(struct cal_sheet *sheet, size_t at);
static void sheet_close(struct cal_sheet *sheet);
static int sheet_tried_is(const struct cal_sheet *sheet, const struct cal_trouble *trouble);
static size_t sheet_choices(const struct cal_sheet *sheet, const struct cal_trouble *trouble, struct sheet_choice *choices);
static void sheet_choose(struct cal_view *view, unsigned how, int tell);
static void sheet_press(struct cal_view *view, const struct sheet_choice *choice);
static int sheet_header(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top);
static int sheet_arrow(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, unsigned icon, int enabled);
static int sheet_body(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y);
static int sheet_rows(const struct cal_trouble *trouble, const struct kl_style *style, const struct kl_rect *area, int y);
static int sheet_buttons(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y);
static int sheet_question(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y);
static int sheet_details(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y);
static int sheet_value(const struct kl_style *style, int x, int y, int width, const char *text, int lines, kl_color color);
static int sheet_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, struct kl_rect *button, const char *label, unsigned flags);
static void sheet_two_lines(const struct kl_style *style, const struct kl_rect *button, const char *label, kl_color ink);
static void sheet_copy(struct cal_sheet *sheet, const char *text);
static void sheet_copy_of(struct cal_view *view);
static int sheet_copy_page(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, uint64_t now_us);

/*
 * Takes the changes that could not be made from now on (allocated, freed by
 * the view), staying on the change shown while it is there, else at its
 * place.  Returns 1 when what is shown changed.
 */
int
cal_view_troubles(
	struct cal_view *view,
	struct cal_trouble *troubles,
	size_t count)
{
	struct cal_sheet *sheet;
	char account[33];
	uint64_t seq;
	size_t at;
	size_t i;
	int shown;
	int found;

	/* The change shown now. */
	sheet = &view->sheet;
	shown = sheet->count != 0U;
	account[0] = '\0';
	seq = 0U;
	if (sheet->at < sheet->count) {
		(void)snprintf(account, sizeof(account), "%s", sheet->troubles[sheet->at].account);
		seq = sheet->troubles[sheet->at].seq;
	}

	/* The new list in place of the old. */
	for (i = 0U; i < sheet->count; i++)
		cal_trouble_clear(&sheet->troubles[i]);
	free(sheet->troubles);
	sheet->troubles = troubles;
	sheet->count = count;
	sheet->listed = 1;

	/* The same change, or the one now at its place; none closes the page. */
	found = sheet_at(sheet, account, seq, &at);
	if (found) {
		sheet->at = at;
	} else if (count == 0U) {
		sheet_close(sheet);
		sheet->wanted = 0;
	} else {
		if (sheet->at >= count)
			sheet->at = count - 1U;
		sheet_turn(sheet, sheet->at);
	}
	if (!shown && count == 0U)
		return 0;
	view->again = 1;

	/* Succeeded: what is shown changed. */
	return 1;
}

/* Asks for the page at an account's first change (NULL: the first of all). */
void
cal_view_troubles_show(
	struct cal_view *view,
	const char *account,
	uint64_t now_us)
{
	struct cal_sheet *sheet;

	sheet = &view->sheet;
	if (sheet->listed && sheet->count == 0U)
		return;
	sheet->wanted = 1;
	sheet->wanted_until_us = now_us + SHEET_WANTED_US;
	sheet->wanted_account[0] = '\0';
	if (account != NULL)
		(void)snprintf(sheet->wanted_account, sizeof(sheet->wanted_account), "%s", account);
	view->again = 1;
}

/* Gives the choice the window has not taken yet. */
int
cal_view_take_settle(
	struct cal_view *view,
	char account[33],
	uint64_t *seq,
	unsigned *how,
	int *tell)
{
	struct cal_sheet *sheet;

	sheet = &view->sheet;
	if (!sheet->asked)
		return 0;
	sheet->asked = 0;
	(void)snprintf(account, 33U, "%s", sheet->account);
	*seq = sheet->seq;
	*how = sheet->how;
	*tell = sheet->tell;

	/* Succeeded: the choice is the window's. */
	return 1;
}

/*
 * Takes the feed's answer to a choice, after the list it brought was given:
 * the next change is shown, or the page closed when none is left.
 */
void
cal_view_settled(
	struct cal_view *view,
	int error,
	uint64_t now_us)
{
	struct cal_sheet *sheet;
	struct cal_sheet_tried *tried;
	const char *words;

	sheet = &view->sheet;
	sheet->waits = 0;
	view->again = 1;

	/* Sent again once: the same change coming back asks differently. */
	if (error == 0 && sheet->how == CF_SETTLE_AGAIN) {
		tried = &sheet->tried[sheet->tried_next];
		(void)snprintf(tried->account, sizeof(tried->account), "%s", sheet->account);
		tried->seq = sheet->seq;
		sheet->tried_next = (sheet->tried_next + 1U) % CAL_SHEET_TRIED;
		if (sheet->tried_count < CAL_SHEET_TRIED)
			sheet->tried_count++;
	}

	/* Done: the rest, or that all are settled. */
	if (error == 0) {
		if (sheet->count == 0U) {
			sheet_close(sheet);
			cal_view_notice(view, kl_tr("All changes are settled."), now_us);
		}
		return;
	}
	if (error == ENOENT)
		return;

	/* Why not. */
	if (error == ENOTCONN)
		words = kl_tr("Synchronization is not running.");
	else if (error == EBUSY)
		words = kl_tr("This change is being sent now.");
	else
		words = kl_tr("That could not be done. Try again.");
	cal_view_notice(view, words, now_us);
}

/* Gives the text the Copy button asked to be on the clipboard. */
int
cal_view_take_copy(
	struct cal_view *view,
	char **text)
{
	if (view->sheet.copy == NULL)
		return 0;
	*text = view->sheet.copy;
	view->sheet.copy = NULL;

	/* Succeeded: the text is the caller's. */
	return 1;
}

/* Frees what an item holds and empties it. */
void
cal_trouble_clear(
	struct cal_trouble *trouble)
{
	free(trouble->detail);
	memset(trouble, 0, sizeof(*trouble));
}

/* Readies the page's scroll; ENOMEM and its errors. */
int
cal_sheet_init(
	struct cal_sheet *sheet)
{
	int error;

	error = kl_scroll_init(&sheet->scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* Succeeded: an empty page. */
	return 0;
}

/* Frees the list and the rest the page holds. */
void
cal_sheet_release(
	struct cal_sheet *sheet)
{
	size_t at;

	for (at = 0U; at < sheet->count; at++)
		cal_trouble_clear(&sheet->troubles[at]);
	free(sheet->troubles);
	sheet->troubles = NULL;
	sheet->count = 0U;
	free(sheet->copy);
	sheet->copy = NULL;
	kl_scroll_release(&sheet->scroll);
}

/*
 * Meets a request to open the page when it can be, and tells whether the
 * page takes the panel: open, with changes to show and no edit in the way.
 */
int
cal_sheet_shown(
	struct cal_view *view,
	uint64_t now_us)
{
	struct cal_sheet *sheet;
	size_t at;
	int order;

	sheet = &view->sheet;
	if (sheet->wanted && !sheet->listed && now_us > sheet->wanted_until_us)
		sheet->wanted = 0;
	if (sheet->wanted && !view->editing && sheet->count != 0U) {
		for (at = 0U; at < sheet->count; at++) {
			order = strcmp(sheet->troubles[at].account, sheet->wanted_account);
			if (order == 0 || sheet->wanted_account[0] == '\0')
				break;
		}
		sheet->wanted = 0;
		if (at < sheet->count) {
			sheet->open = 1;
			sheet_turn(sheet, at);
		}
	}

	return sheet->open && !view->editing && sheet->count != 0U;
}

/*
 * Draws the band that says how many changes could not be synchronized at the
 * top of the panel, in two lines where one is too short; returns the height
 * it takes, 0 for none.
 */
int
cal_sheet_band(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	struct cal_sheet *sheet;
	struct kl_rect band;
	const char *form;
	char line[SHEET_LINE];
	char number[24];
	unsigned hit;
	kl_color ground;
	size_t length;
	int width;
	int room;
	int y;

	sheet = &view->sheet;
	if (sheet->count == 0U || view->editing)
		return 0;

	/* The words, and how many lines they take. */
	(void)snprintf(number, sizeof(number), "%zu", sheet->count);
	form = kl_trn("{1} change could not be synchronized", "{1} changes could not be synchronized", (unsigned long)sheet->count);
	(void)kl_tr_format(line, sizeof(line), form, number, NULL);
	band.x = area->x + 14;
	band.y = area->y + 14;
	band.width = area->width - 28;
	room = band.width - 40;
	length = strlen(line);
	width = kl_text_width(style->text, line, length, 12U, 0);
	band.height = 34;
	if (width > room)
		band.height = 50;

	/* Pressed, it opens the page. */
	hit = kl_ui_hit(ui, CAL_ID_SHEET_BAND, 0U, &band);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		sheet->open = 1;
		sheet_turn(sheet, sheet->at);
		view->again = 1;
		cal_log("SHEET open");
	}
	ground = (style->theme->danger & 0xffffffU) | 0x22000000U;
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		ground = (style->theme->danger & 0xffffffU) | 0x38000000U;
	kl_canvas_round(style->canvas, (float)band.x, (float)band.y, (float)band.width, (float)band.height, 8.0f, ground);
	y = band.y + 21;
	(void)sheet_value(style, band.x + 10, y, room, line, 2, style->theme->text);
	kl_icon_draw(style->canvas, KL_ICON_CHEVRON, (float)(band.x + band.width - 22), (float)(band.y + band.height / 2 - 7), 14.0f, style->theme->text_secondary);

	return band.height + 12;
}

/* Draws the page in an area, scrolled where it does not fit. */
void
cal_sheet_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct cal_sheet *sheet;
	struct kl_rect region;
	int content;
	int top;
	int end;

	sheet = &view->sheet;
	if (sheet->count == 0U)
		return;

	/* Its scroll, from the top on a change just shown. */
	region = *area;
	kl_scroll_set_size(&sheet->scroll, (double)region.width, (double)sheet->content, (double)region.width, (double)region.height);
	if (sheet->top) {
		kl_scroll_move_to(&sheet->scroll, 0.0, 0.0, 0, now_us);
		sheet->top = 0;
	}
	kl_ui_scroll_region(ui, CAL_ID_SHEET_SCROLL, &region, &sheet->scroll);
	kl_canvas_clip_push(style->canvas, &region);
	top = area->y - (int)sheet->scroll.y;

	/* The way back and between, then the change. */
	sheet_copy_of(view);
	if (sheet->open && view->copying.sheet) {
		end = sheet_copy_page(view, ui, style, area, top, now_us);
	} else {
		end = sheet_header(view, ui, style, area, top);
		if (sheet->open)
			end = sheet_body(view, ui, style, area, end);
	}
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&sheet->scroll, style->canvas, &region, style->theme, now_us);

	/* A content of another height is scrolled by it in the next frame. */
	content = end - top;
	if (content != sheet->content) {
		sheet->content = content;
		view->again = 1;
	}
}

/* Draws the page as a card over the months' card, in a window too narrow for the panel. */
void
cal_sheet_over(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *main,
	uint64_t now_us)
{
	struct kl_rect card;
	struct kl_rect page;
	const struct pn_look *look;

	/* The months' card takes the clicks the page's card does not. */
	(void)kl_ui_hit(ui, CAL_ID_SHEET_VEIL, 0U, main);

	/* The card, as the editor's over the months. */
	look = cal_view_look(view);
	card.width = CAL_OVER_WIDTH;
	if (card.width > main->width - 2 * CAL_OVER_INSET)
		card.width = main->width - 2 * CAL_OVER_INSET;
	card.x = main->x + main->width - CAL_OVER_INSET - card.width;
	card.y = main->y + CAL_OVER_INSET;
	card.height = main->height - 2 * CAL_OVER_INSET;
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, CAL_COLOR_SURFACE);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, 1.0f, style->theme->panel_edge);

	/* The page within it. */
	page.x = card.x + 14;
	page.y = card.y + 14;
	page.width = card.width - 28;
	page.height = card.height - 28;
	cal_sheet_draw(view, ui, style, &page, now_us);
}

/* Takes Escape: a question goes back to the change, the page closes; 1 when it did either. */
int
cal_sheet_escape(
	struct cal_view *view)
{
	struct cal_sheet *sheet;

	sheet = &view->sheet;
	if (!sheet->open || view->editing || sheet->count == 0U)
		return 0;
	if (view->copying.sheet)
		cal_copy_give_up(view);
	else if (sheet->question != CAL_SHEET_ASK_NONE)
		sheet->question = CAL_SHEET_ASK_NONE;
	else
		sheet_close(sheet);
	view->again = 1;

	/* Succeeded: the key is taken. */
	return 1;
}

/* Finds a change by its account and number. */
static int
sheet_at(
	struct cal_sheet *sheet,
	const char *account,
	uint64_t seq,
	size_t *at)
{
	size_t i;
	int order;

	if (account[0] == '\0')
		return 0;
	for (i = 0U; i < sheet->count; i++) {
		order = strcmp(sheet->troubles[i].account, account);
		if (order == 0 && sheet->troubles[i].seq == seq) {
			*at = i;
			return 1;
		}
	}

	return 0;
}

/* Shows the change at a place from its top, with nothing asked. */
static void
sheet_turn(
	struct cal_sheet *sheet,
	size_t at)
{
	sheet->at = at;
	sheet->question = CAL_SHEET_ASK_NONE;
	sheet->details = 0;
	sheet->top = 1;
}

/* Closes the page. */
static void
sheet_close(
	struct cal_sheet *sheet)
{
	sheet->open = 0;
	sheet->question = CAL_SHEET_ASK_NONE;
	sheet->details = 0;
	sheet->top = 1;
}

/* Tells whether a change was already tried again once. */
static int
sheet_tried_is(
	const struct cal_sheet *sheet,
	const struct cal_trouble *trouble)
{
	size_t at;
	int order;

	for (at = 0U; at < sheet->tried_count; at++) {
		order = strcmp(sheet->tried[at].account, trouble->account);
		if (order == 0 && sheet->tried[at].seq == trouble->seq)
			return 1;
	}

	return 0;
}

/* The choices of a change, the first the main one; returns how many. */
static size_t
sheet_choices(
	const struct cal_sheet *sheet,
	const struct cal_trouble *trouble,
	struct sheet_choice *choices)
{
	struct sheet_choice discard;
	int tried;

	discard.label = kl_tr("Discard Change...");
	discard.how = CF_SETTLE_DROP;
	discard.asks = 1;
	choices[0] = discard;
	memset(&choices[1], 0, sizeof(choices[1]));

	/* A conflict: the other side's or this computer's. */
	switch (trouble->kind) {
	case CAL_TROUBLE_CHANGED:
	case CAL_TROUBLE_REMOVAL:
		choices[0].label = kl_tr("Use the Cloud's");
		choices[0].how = CF_SETTLE_DROP;
		choices[0].asks = 0;
		choices[1].label = kl_tr("Use This Computer's");
		if (trouble->kind == CAL_TROUBLE_REMOVAL)
			choices[1].label = kl_tr("Delete Anyway");
		choices[1].how = CF_SETTLE_MINE;
		return 2U;
	case CAL_TROUBLE_JOINED:
		choices[0].label = kl_tr("Use This Computer's");
		choices[0].how = CF_SETTLE_MINE;
		choices[0].asks = 0;
		choices[1] = discard;
		return 2U;
	case CAL_TROUBLE_DELETED:
		choices[0].label = kl_tr("Leave It Deleted");
		choices[0].how = CF_SETTLE_DROP;
		choices[0].asks = 0;
		if (!trouble->remakes)
			return 1U;
		choices[1] = choices[0];
		choices[0].label = kl_tr("Make It Again");
		choices[0].how = CF_SETTLE_REMAKE;
		return 2U;
	case CAL_TROUBLE_UNKNOWN:
		tried = sheet_tried_is(sheet, trouble);
		choices[0].label = kl_tr("Try Again");
		choices[0].how = CF_SETTLE_AGAIN;
		if (tried) {
			choices[0].label = kl_tr("Send Again Even If It Arrives Twice");
			choices[0].how = CF_SETTLE_TWICE;
		}
		choices[0].asks = 0;
		choices[1] = discard;
		return 2U;
	case CAL_TROUBLE_SEND:
		choices[0].label = kl_tr("Send");
		choices[0].how = CF_SETTLE_AGAIN;
		choices[0].asks = 0;
		choices[1] = discard;
		return 2U;
	case CAL_TROUBLE_OTHER:
		choices[0].label = kl_tr("Start Over");
		choices[0].how = CF_SETTLE_AGAIN;
		choices[0].asks = 0;
		choices[1] = discard;
		return 2U;
	default:
		return 1U;
	}
}

/* Hands a choice to the window and waits. */
static void
sheet_choose(
	struct cal_view *view,
	unsigned how,
	int tell)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;

	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	(void)snprintf(sheet->account, sizeof(sheet->account), "%s", trouble->account);
	sheet->seq = trouble->seq;
	sheet->how = how;
	sheet->tell = tell;
	sheet->asked = 1;
	sheet->waits = 1;
	sheet->question = CAL_SHEET_ASK_NONE;
	view->again = 1;
	cal_log("SHEET choose how=%u", how);
}

/* Takes a choice pressed: asked first where it loses something or tells others. */
static void
sheet_press(
	struct cal_view *view,
	const struct sheet_choice *choice)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;

	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	if (choice->asks) {
		sheet->question = CAL_SHEET_ASK_DISCARD;
		sheet->top = 1;
		view->again = 1;
		return;
	}
	if (choice->how == CF_SETTLE_MINE && trouble->asks_tell != (int)CAL_TELL_NONE) {
		sheet->question = CAL_SHEET_ASK_TELL;
		sheet->top = 1;
		view->again = 1;
		return;
	}
	sheet_choose(view, choice->how, 0);
}

/* Draws Back, and the way between the changes where there are several; returns where the change starts. */
static int
sheet_header(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top)
{
	struct cal_sheet *sheet;
	struct kl_rect button;
	char place[64];
	char at[24];
	char all[24];
	size_t length;
	int width;
	int clicked;
	int pressed;
	int x;

	/* Back to the calendar. */
	sheet = &view->sheet;
	button.x = area->x + 4;
	button.y = top;
	button.width = kl_button_width(style, kl_tr("Back"));
	button.height = 30;
	clicked = kl_button(ui, style, CAL_ID_SHEET_BACK, &button, kl_tr("Back"), 0U);
	if (clicked) {
		sheet_close(sheet);
		view->again = 1;
	}
	if (sheet->count < 2U)
		return top + 40;

	/* The place among them, and the arrows at its sides. */
	(void)snprintf(at, sizeof(at), "%zu", sheet->at + 1U);
	(void)snprintf(all, sizeof(all), "%zu", sheet->count);
	(void)kl_tr_format(place, sizeof(place), kl_tr("{1} of {2}"), at, all, NULL);
	length = strlen(place);
	width = kl_text_width(style->text, place, length, 12U, 0);
	button.width = 30;
	button.x = area->x + area->width - 4 - button.width;
	pressed = sheet_arrow(ui, style, CAL_ID_SHEET_NEXT, &button, KL_ICON_FORWARD, sheet->at + 1U < sheet->count);
	if (pressed) {
		sheet_turn(sheet, sheet->at + 1U);
		view->again = 1;
	}
	x = button.x - 8 - width;
	(void)kl_text_draw(style->text, style->canvas, x, top + 20, place, length, 12U, 0, style->theme->text_secondary);
	button.x = x - 8 - button.width;
	pressed = sheet_arrow(ui, style, CAL_ID_SHEET_PREVIOUS, &button, KL_ICON_BACK, sheet->at > 0U);
	if (pressed) {
		sheet_turn(sheet, sheet->at - 1U);
		view->again = 1;
	}

	return top + 40;
}

/* Draws a round arrow button; 1 when pressed. */
static int
sheet_arrow(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	unsigned icon,
	int enabled)
{
	unsigned hit;
	kl_color color;

	hit = 0U;
	if (enabled)
		hit = kl_ui_hit(ui, id, 0U, rect);
	color = style->theme->icon;
	if (!enabled)
		color = style->theme->text_faint;
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		kl_canvas_circle(style->canvas, (float)rect->x + 15.0f, (float)rect->y + 15.0f, 15.0f, style->theme->hover);
	kl_icon_draw(style->canvas, icon, (float)rect->x + 7.0f, (float)rect->y + 7.0f, 16.0f, color);

	return (hit & KL_HIT_CLICKED) != 0U;
}

/* Draws the change shown; returns where it ends. */
static int
sheet_body(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;
	const char *sentence;
	const char *next;
	int width;
	int x;

	/* The event and its calendar. */
	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	x = area->x + 4;
	width = area->width - 8;
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 18, trouble->title, 16U, 1, width, style->theme->text);
	y += 26;
	if (trouble->calendar[0] != '\0') {
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 12, trouble->calendar, 12U, 0, width, style->theme->text_secondary);
		y += 18;
	}
	y += 8;

	/* A question stands alone under them. */
	if (sheet->question != CAL_SHEET_ASK_NONE)
		return sheet_question(view, ui, style, area, y);

	/* Why, and what to do next. */
	sentence = trouble->reason;
	next = trouble->next;
	switch (trouble->kind) {
	case CAL_TROUBLE_CHANGED:
		sentence = kl_tr("This event was also changed elsewhere.");
		next = "";
		break;
	case CAL_TROUBLE_JOINED:
		sentence = kl_tr("Other people have joined this event.");
		next = "";
		break;
	case CAL_TROUBLE_DELETED:
		sentence = kl_tr("This event was deleted elsewhere.");
		next = "";
		break;
	case CAL_TROUBLE_REMOVAL:
		sentence = kl_tr("You deleted this event. It was also changed elsewhere.");
		next = "";
		break;
	case CAL_TROUBLE_UNKNOWN:
		sentence = kl_tr("It is not known whether this was sent.");
		break;
	case CAL_TROUBLE_SPLIT:
		sentence = kl_tr("The new repeat was discarded, so this change is not needed. The old repeat stays as it is.");
		next = "";
		break;
	default:
		break;
	}
	y = editor_wrap(style, x, y + 14, width, y + SHEET_SENTENCE_HEIGHT, sentence, 13U, style->theme->text) - 8;
	if (next[0] != '\0')
		y = editor_wrap(style, x, y + 14, width, y + SHEET_SENTENCE_HEIGHT, next, 12U, style->theme->text_secondary) - 8;
	y += 8;

	/* The two sides, the choices and the details. */
	if (trouble->row_count != 0U)
		y = sheet_rows(trouble, style, area, y);
	y = sheet_buttons(view, ui, style, area, y);
	if (sheet->open && trouble->detail != NULL)
		y = sheet_details(view, ui, style, area, y);

	return y;
}

/* Draws the two sides of each field that differs; returns where they end. */
static int
sheet_rows(
	const struct cal_trouble *trouble,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	const struct cal_trouble_row *row;
	size_t at;
	int column;
	int left;
	int right;
	int mine;
	int theirs;

	/* The sides' names over two columns. */
	left = area->x + 4;
	column = (area->width - 8 - 10) / 2;
	right = left + column + 10;
	(void)kl_text_draw_fit(style->text, style->canvas, left, y + 12, kl_tr("On This Computer"), 11U, 1, column, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, right, y + 12, kl_tr("In the Cloud"), 11U, 1, column, style->theme->text_secondary);
	y += 20;

	/* Each field's name, then its two values side by side. */
	for (at = 0U; at < trouble->row_count; at++) {
		row = &trouble->rows[at];
		kl_canvas_line(style->canvas, (float)left, (float)y, (float)(area->x + area->width - 4), (float)y, 1.0f, style->theme->separator);
		(void)kl_text_draw_fit(style->text, style->canvas, left, y + 16, kl_tr(row->label), 11U, 0, area->width - 8, style->theme->text_faint);
		y += 22;
		mine = sheet_value(style, left, y + 12, column, row->mine, SHEET_VALUE_LINES, style->theme->text);
		theirs = sheet_value(style, right, y + 12, column, row->theirs, SHEET_VALUE_LINES, style->theme->text);
		if (theirs > mine)
			mine = theirs;
		y = mine - 8;
	}

	return y + 8;
}

/* Draws the choices, and what making an event again leaves out; returns where they end. */
static int
sheet_buttons(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;
	struct sheet_choice choices[2];
	struct kl_rect button;
	const char *form;
	char line[SHEET_LINE];
	char number[24];
	unsigned flags;
	size_t count;
	size_t at;
	int pressed;

	/* The turns changed on their own that a new one would not have. */
	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	if (trouble->remakes && trouble->lost != 0U) {
		(void)snprintf(number, sizeof(number), "%zu", trouble->lost);
		form = kl_trn("{1} changed event will not be made again.", "{1} changed events will not be made again.", (unsigned long)trouble->lost);
		(void)kl_tr_format(line, sizeof(line), form, number, NULL);
		y = editor_wrap(style, area->x + 4, y + 14, area->width - 8, y + SHEET_SENTENCE_HEIGHT, line, 12U, style->theme->text_secondary) - 8;
	}

	/* One button under another, the first the main one; none can be pressed while one waits. */
	button.x = area->x + 4;
	button.y = y + 6;
	button.width = area->width - 8;
	button.height = SHEET_BUTTON;
	count = sheet_choices(sheet, trouble, choices);
	for (at = 0U; at < count; at++) {
		flags = 0U;
		if (at == 0U)
			flags = KL_BUTTON_PRIMARY;
		if (sheet->waits)
			flags |= KL_BUTTON_DISABLED;
		pressed = sheet_button(ui, style, CAL_ID_SHEET_FIRST + (uint32_t)at, &button, choices[at].label, flags);
		if (pressed)
			sheet_press(view, &choices[at]);
	}

	/* What was meant may be kept on this computer, whatever is chosen after. */
	if (trouble->keeps && view->copying.offered) {
		flags = 0U;
		if (sheet->waits || view->copying.waits)
			flags |= KL_BUTTON_DISABLED;
		pressed = sheet_button(ui, style, CAL_ID_COPY_KEEP, &button, kl_tr("Keep a Copy"), flags);
		if (pressed) {
			view->copying.sheet = 1;
			view->copying.lacks = 0U;
			(void)snprintf(view->copying.account, sizeof(view->copying.account), "%s", trouble->account);
			view->copying.seq = trouble->seq;
			sheet->top = 1;
			view->again = 1;
		}
	}

	return button.y;
}

/* Leaves a copy's page when the change it was opened from is no longer the one shown. */
static void
sheet_copy_of(
	struct cal_view *view)
{
	const struct cal_sheet *sheet;
	const struct cal_trouble *trouble;
	int different;

	if (!view->copying.sheet)
		return;
	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	different = strcmp(view->copying.account, trouble->account);
	if (!sheet->open || different != 0 || view->copying.seq != trouble->seq)
		cal_copy_give_up(view);
}

/* Draws the page of the copy of what was meant: to this computer alone. */
static int
sheet_copy_page(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	uint64_t now_us)
{
	struct cal_sheet *sheet;
	struct cal_copy_offer offer;
	struct cal_wish *wish;
	struct kl_rect button;
	char label[64];
	int clicked;
	int pressed;
	int end;

	sheet = &view->sheet;
	(void)snprintf(label, sizeof(label), "\xe2\x80\xb9 %s", kl_tr("Copy to..."));
	button.x = area->x;
	button.y = top;
	button.width = kl_button_width(style, label);
	button.height = 32;
	clicked = kl_button(ui, style, CAL_ID_SHEET_BACK, &button, label, KL_BUTTON_QUIET);
	if (clicked) {
		cal_copy_give_up(view);
		return top + 44;
	}

	memset(&offer, 0, sizeof(offer));
	offer.local_only = 1;
	offer.series = sheet->troubles[sheet->at].series;
	pressed = cal_copy_draw(view, ui, style, area, top + 44, &offer, now_us, &end);
	if (pressed == CAL_COPY_CHOSEN) {
		wish = cal_wish_new();
		if (wish == NULL) {
			cal_view_copied(view, ENOMEM, 0U, NULL, now_us);
		} else {
			(void)snprintf(wish->source, sizeof(wish->source), "%s/", view->copying.account);
			wish->seq = view->copying.seq;
			cal_copy_send(view, wish, now_us);
		}
	}

	return end;
}

/* Draws the question asked before a choice; returns where it ends. */
static int
sheet_question(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;
	struct cal_tell tell;
	struct kl_rect button;
	const char *words;
	char line[SHEET_LINE];
	unsigned how;
	int agreed;
	int quiet;
	int pressed;

	/* What is lost, or who is told. */
	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	tell.what = (unsigned)trouble->asks_tell;
	tell.people = trouble->people;
	tell.quiet = trouble->quiet;
	if (sheet->question == CAL_SHEET_ASK_TELL) {
		cal_tell_sentence(&tell, line, sizeof(line));
	} else {
		words = kl_tr("This change will be lost.");
		if (trouble->creates)
			words = kl_tr("This event will be lost.");
		(void)snprintf(line, sizeof(line), "%s", words);
	}
	y = editor_wrap(style, area->x + 4, y + 14, area->width - 8, y + SHEET_SENTENCE_HEIGHT, line, 13U, style->theme->text) - 8;

	/* The ways to go on, or back. */
	button.x = area->x + 4;
	button.y = y + 8;
	button.width = area->width - 8;
	button.height = SHEET_BUTTON;
	quiet = 0;
	how = CF_SETTLE_MINE;
	if (sheet->question == CAL_SHEET_ASK_DISCARD) {
		how = CF_SETTLE_DROP;
		agreed = sheet_button(ui, style, CAL_ID_SHEET_FIRST, &button, kl_tr("Discard"), KL_BUTTON_DANGER);
	} else if (tell.what == CAL_TELL_CHANGE || tell.what == CAL_TELL_ALARM) {
		agreed = sheet_button(ui, style, CAL_ID_SHEET_FIRST, &button, kl_tr("Continue"), KL_BUTTON_PRIMARY);
	} else if (tell.what == CAL_TELL_DECLINE && tell.quiet) {
		agreed = sheet_button(ui, style, CAL_ID_SHEET_FIRST, &button, kl_tr("Tell and Delete"), KL_BUTTON_PRIMARY);
		quiet = sheet_button(ui, style, CAL_ID_SHEET_SECOND, &button, kl_tr("Delete Without Telling"), 0U);
	} else {
		agreed = sheet_button(ui, style, CAL_ID_SHEET_FIRST, &button, kl_tr("Delete"), 0U);
	}
	pressed = sheet_button(ui, style, CAL_ID_SHEET_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (pressed) {
		sheet->question = CAL_SHEET_ASK_NONE;
		view->again = 1;
	} else if (agreed) {
		sheet_choose(view, how, sheet->question == CAL_SHEET_ASK_TELL);
	} else if (quiet) {
		sheet_choose(view, how, 0);
	}

	return button.y;
}

/* Draws the details, closed until pressed, with Copy; returns where they end. */
static int
sheet_details(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	struct cal_sheet *sheet;
	const struct cal_trouble *trouble;
	struct kl_rect button;
	int clicked;

	/* The line that opens them. */
	sheet = &view->sheet;
	trouble = &sheet->troubles[sheet->at];
	button.x = area->x + 4;
	button.y = y + 4;
	button.width = kl_button_width(style, kl_tr("Details"));
	button.height = 28;
	clicked = kl_button(ui, style, CAL_ID_SHEET_DETAILS, &button, kl_tr("Details"), KL_BUTTON_QUIET);
	if (clicked) {
		sheet->details = !sheet->details;
		view->again = 1;
	}
	y = button.y + button.height + 4;
	if (!sheet->details)
		return y;

	/* The service's words, and Copy. */
	y = editor_wrap(style, area->x + 4, y + 14, area->width - 8, y + SHEET_DETAIL_HEIGHT, trouble->detail, 11U, style->theme->text_secondary) - 8;
	button.y = y + 6;
	button.width = kl_button_width(style, kl_tr("Copy"));
	clicked = kl_button(ui, style, CAL_ID_SHEET_COPY, &button, kl_tr("Copy"), 0U);
	if (clicked)
		sheet_copy(sheet, trouble->detail);

	return button.y + button.height + 4;
}

/*
 * Draws a value in at most some lines from the baseline y, the last ending
 * with an ellipsis when there is more; returns the next line's baseline.
 */
static int
sheet_value(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	const char *text,
	int lines,
	kl_color color)
{
	char segment[SHEET_LINE];
	const char *end;
	size_t length;
	size_t taken;
	size_t fit;
	int line;
	int more;

	for (line = 0; line < lines && text[0] != '\0'; line++) {
		/* The words up to the next break of the text. */
		end = strchr(text, '\n');
		length = strlen(text);
		if (end != NULL)
			length = (size_t)(end - text);
		if (length >= sizeof(segment) - sizeof(SHEET_ELLIPSIS))
			length = sizeof(segment) - sizeof(SHEET_ELLIPSIS) - 1U;
		memcpy(segment, text, length);
		segment[length] = '\0';

		/* As much as fits on the line, and where the next starts. */
		fit = kl_text_break(style->text, segment, 12U, 0, width);
		if (fit == 0U || fit > length)
			fit = length;
		taken = fit;
		while (text[taken] == ' ')
			taken++;
		if (text[taken] == '\r')
			taken++;
		if (text[taken] == '\n')
			taken++;
		while (fit > 0U && (segment[fit - 1U] == ' ' || segment[fit - 1U] == '\r'))
			fit--;
		segment[fit] = '\0';

		/* The last line shows that there is more. */
		more = line == lines - 1 && text[taken] != '\0';
		if (more)
			(void)snprintf(segment + fit, sizeof(segment) - fit, "%s", SHEET_ELLIPSIS);
		(void)kl_text_draw_fit(style->text, style->canvas, x, y, segment, 12U, 0, width, color);
		y += 18;
		text += taken;
	}

	return y;
}

/*
 * Draws one button and moves to the next place; 1 when pressed.  Words too
 * long for one line take two, in a taller button.
 */
static int
sheet_button(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	struct kl_rect *button,
	const char *label,
	unsigned flags)
{
	struct kl_rect tall;
	kl_color ink;
	int clicked;
	int width;

	/* Most words fit on one line. */
	width = kl_text_width(style->text, label, strlen(label), SHEET_LABEL, 1);
	if (width <= button->width - 2 * SHEET_LABEL_SIDE) {
		clicked = kl_button(ui, style, id, button, label, flags);
		button->y += SHEET_STEP;
		return clicked;
	}

	/* The button without words, then the two lines of them in its colour. */
	tall = *button;
	tall.height = SHEET_BUTTON_TALL;
	clicked = kl_button(ui, style, id, &tall, "", flags);
	ink = style->theme->text;
	if ((flags & KL_BUTTON_PRIMARY) != 0U)
		ink = style->theme->accent_ink;
	if ((flags & KL_BUTTON_DANGER) != 0U)
		ink = KL_RGB(0xffffff);
	if ((flags & KL_BUTTON_DISABLED) != 0U && (flags & (KL_BUTTON_PRIMARY | KL_BUTTON_DANGER)) == 0U)
		ink = style->theme->text_faint;
	sheet_two_lines(style, &tall, label, ink);
	button->y += SHEET_BUTTON_TALL + SHEET_STEP - SHEET_BUTTON;

	return clicked;
}

/* Draws a button's words in two lines, centred, the second cut where it is still too long. */
static void
sheet_two_lines(
	const struct kl_style *style,
	const struct kl_rect *button,
	const char *label,
	kl_color ink)
{
	char first[SHEET_LINE];
	const char *rest;
	size_t length;
	size_t fit;
	int room;
	int width;
	int x;

	/* The words that fit the first line. */
	room = button->width - 2 * SHEET_LABEL_SIDE;
	length = strlen(label);
	fit = kl_text_break(style->text, label, SHEET_LABEL, 1, room);
	if (fit == 0U || fit > length || fit >= sizeof(first))
		fit = length;
	rest = label + fit;
	while (rest[0] == ' ')
		rest++;
	while (fit > 0U && label[fit - 1U] == ' ')
		fit--;
	memcpy(first, label, fit);
	first[fit] = '\0';

	/* Each line in the middle. */
	width = kl_text_width(style->text, first, fit, SHEET_LABEL, 1);
	x = button->x + (button->width - width) / 2;
	(void)kl_text_draw(style->text, style->canvas, x, button->y + 20, first, fit, SHEET_LABEL, 1, ink);
	width = kl_text_width(style->text, rest, strlen(rest), SHEET_LABEL, 1);
	if (width > room)
		width = room;
	x = button->x + (button->width - width) / 2;
	(void)kl_text_draw_fit(style->text, style->canvas, x, button->y + 38, rest, SHEET_LABEL, 1, room, ink);
}

/* Keeps a text for the window to put on the clipboard. */
static void
sheet_copy(
	struct cal_sheet *sheet,
	const char *text)
{
	char *copy;

	copy = strdup(text);
	if (copy == NULL)
		return;
	free(sheet->copy);
	sheet->copy = copy;
}
