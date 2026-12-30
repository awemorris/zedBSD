/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sheets of the library's window (see library-view.h), which stand in the
 * right panel in place of the search and the list: the card that asks how far
 * back to clear the history.  What is not drawn takes no input, so that the
 * rows wait behind a sheet unused.
 */

#include "shell/library-view.h"

#include <string.h>

/* The card: the sizes of its title and words, their lines' height, the items' width and the room between its parts. */
#define SHEET_TEXT_CARD		16U
#define SHEET_TEXT_BODY		13U
#define SHEET_LINE		20
#define SHEET_CARD_ITEMS	320
#define SHEET_CARD_GAP		12
#define SHEET_BODY_LINES	6
#define SHEET_BODY_MAX		512U

static void sheet_clear_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
static int sheet_body(const struct kl_style *style, const char *body, int x, int y, int width);
static void sheet_clear(struct library_view *view, struct library_act *act);

/*
 * Draws the sheet shown and says in *act what the person chose in it.
 */
void
library_sheet_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	/* The card that clears the history. */
	if (view->sheet == LIBRARY_SHEET_CLEAR)
		sheet_clear_draw(view, ui, style, panel, act);
}

/*
 * Shows the card that asks what to clear, the last hour chosen and the
 * keyboard on Cancel.
 */
void
library_sheet_clear(
	struct library_view *view)
{
	/* The card, and nothing of the rows left waiting. */
	view->sheet = LIBRARY_SHEET_CLEAR;
	view->span = LIBRARY_SPAN_HOUR;
	view->message[0] = '\0';
	view->opening = LIBRARY_ACT_NONE;
	view->menu_wanted = 0;
	view->focus_wanted = LIBRARY_ID_CANCEL;
	view->redraw = 1;
}

/*
 * Takes the sheet away with nothing done, the keyboard going back to what
 * opened it.
 */
void
library_sheet_close(
	struct library_view *view)
{
	/* The keyboard returns to the button of the card that clears. */
	view->sheet = LIBRARY_SHEET_NONE;
	view->focus_wanted = LIBRARY_ID_CLEAR_OPEN;
	view->redraw = 1;
}

/* Draws the card that asks how far back to clear, in the panel. */
static void
sheet_clear_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	static const enum kl_icon icons[LIBRARY_SPANS] = { KL_ICON_RECENTS, KL_ICON_TODAY, KL_ICON_LIST, KL_ICON_TRASH };
	const char *labels[LIBRARY_SPANS];
	struct kl_rect item;
	struct kl_rect button;
	int inner;
	int index;
	int current;
	int pressed;
	int x;
	int y;

	/* The title. */
	x = panel->x + LIBRARY_PADDING;
	y = panel->y + LIBRARY_PADDING;
	inner = panel->width - 2 * LIBRARY_PADDING;
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_CARD, y, style->theme->control_height),
	    kl_tr("Clear history?"), SHEET_TEXT_CARD, 1, inner, style->theme->text);
	y += style->theme->control_height;

	/* What goes and what stays. */
	y = sheet_body(style, kl_tr("The pages you visited are removed from this computer. Bookmarks, cookies and signed-in sites stay."), x, y, inner);
	y += LIBRARY_GAP;

	/* How far back. */
	labels[LIBRARY_SPAN_HOUR] = kl_tr("Last hour");
	labels[LIBRARY_SPAN_TODAY] = kl_tr("Today");
	labels[LIBRARY_SPAN_WEEK] = kl_tr("Last 7 days");
	labels[LIBRARY_SPAN_ALL] = kl_tr("All time");
	item.x = x;
	item.width = inner;
	if (item.width > SHEET_CARD_ITEMS)
		item.width = SHEET_CARD_ITEMS;
	item.height = style->theme->row_height;
	for (index = 0; index < LIBRARY_SPANS; index++) {
		item.y = y;
		current = 0;
		if (index == view->span)
			current = 1;
		pressed = kl_sidebar_item(ui, style, LIBRARY_ID_SPAN, (uint32_t)index, &item, icons[index], labels[index], current);
		if (pressed) {
			view->span = index;
			view->redraw = 1;
		}
		y += item.height;
	}

	/* Clear, and Cancel beside it. */
	button.x = x;
	button.y = y + SHEET_CARD_GAP;
	button.width = kl_button_width(style, kl_tr("Clear"));
	button.height = style->theme->control_height;
	pressed = kl_button(ui, style, LIBRARY_ID_CLEAR, &button, kl_tr("Clear"), KL_BUTTON_DANGER);
	if (pressed)
		sheet_clear(view, act);
	button.x += button.width + LIBRARY_GAP;
	button.width = kl_button_width(style, kl_tr("Cancel"));
	pressed = kl_button(ui, style, LIBRARY_ID_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (pressed && view->sheet != LIBRARY_SHEET_NONE)
		library_sheet_close(view);
}

/* Writes a card's words broken into lines, and gives the height they end at. */
static int
sheet_body(
	const struct kl_style *style,
	const char *body,
	int x,
	int y,
	int width)
{
	char line[SHEET_BODY_MAX];
	size_t length;
	int lines;

	/* Each line holds what fits; the spaces that ended it are passed over. */
	for (lines = 0; lines < SHEET_BODY_LINES && body[0] != '\0'; lines++) {
		length = kl_text_break(style->text, body, SHEET_TEXT_BODY, 0, width);
		if (length == 0U)
			break;
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;
		memcpy(line, body, length);
		line[length] = '\0';
		(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, y, SHEET_LINE), line, SHEET_TEXT_BODY, 0, width, style->theme->text_secondary);
		y += SHEET_LINE;
		body += length;
		while (body[0] == ' ')
			body++;
	}

	/* Succeeded: where the words end. */
	return y;
}

/* Asks to remove every visit of the time the card chose, up to any later one (a clock that went back). */
static void
sheet_clear(
	struct library_view *view,
	struct library_act *act)
{
	int64_t today;
	int64_t unused;
	int64_t from;

	/* One removal at a time. */
	library_sheet_close(view);
	if (view->busy)
		return;

	/* Where the time begins. */
	from = INT64_MIN;
	if (view->span == LIBRARY_SPAN_HOUR)
		from = view->now_ms - 60LL * 60LL * 1000LL;
	if (view->span == LIBRARY_SPAN_TODAY) {
		library_day(view->now_ms, &today, &unused);
		from = today;
	}
	if (view->span == LIBRARY_SPAN_WEEK)
		from = view->now_ms - 7LL * 24LL * 60LL * 60LL * 1000LL;

	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = from;
	act->erase.to_ms = INT64_MAX;
	act->erase.url = NULL;
	act->erase.host = NULL;
	library_view_erasing(view, view->list.selected);
}
