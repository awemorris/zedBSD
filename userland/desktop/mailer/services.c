/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page of a new account (mailer.h): a row for each service whose mail
 * the resident keeps and the system can add, and one for the form of an IMAP
 * account.  Pressing a service's row asks the window to add the account in
 * Settings, where an account already signed in with its mail off is turned
 * on; the window shows the account once it is there.
 */

#include "mailer.h"

#include <stdio.h>
#include <string.h>

/* The ids of the page's rows and of its Cancel, apart from the view's own (view.c). */
#define ML_ID_SERVICES		40U
#define ML_ID_SERVICES_CANCEL	41U

/* The page's margin and width, its rows' height and gap, and the lower ones of a low card. */
#define SERVICES_PAD		24
#define SERVICES_WIDTH		560
#define SERVICES_ROW		62
#define SERVICES_ROW_LOW	52
#define SERVICES_GAP		8
#define SERVICES_GAP_LOW	4
#define SERVICES_LOW_CARD	560

/* The badge of a row, its letter's size, the icon at the right and the focus's frame. */
#define SERVICES_BADGE		36
#define SERVICES_LETTER		15U
#define SERVICES_ICON		16
#define SERVICES_FRAME		3

/* The text sizes: the title, a row's name and the small words. */
#define SERVICES_TITLE		22U
#define SERVICES_NAME		14U
#define SERVICES_SMALL		12U

/* The most rows: the four services and IMAP. */
#define SERVICES_ROWS		5U

/* One row of the page: the service (0 for IMAP), its badge and its words. */
struct services_row {
	unsigned service;	/* KL_ONLINE_SERVICE_*; 0: IMAP */
	const char *letter;
	kl_color color;
	const char *name;
	const char *about;
};

/* Every row the page may show, in the order it shows them. */
static const struct services_row services_table[SERVICES_ROWS] = {
	{ KL_ONLINE_SERVICE_MICROSOFT_WORK, "M", KL_RGB(0x4a6fa5), "Microsoft 365 \xc2\xb7 Exchange Online", "Work or school account" },
	{ KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "O", KL_RGB(0x4a6fa5), "Outlook.com", "Personal Microsoft account" },
	{ KL_ONLINE_SERVICE_GOOGLE, "G", KL_RGB(0x5a8f6a), "Google", "Gmail" },
	{ KL_ONLINE_SERVICE_APPLE, "A", KL_RGB(0x6c7a90), "Apple Account", "iCloud Mail" },
	{ 0U, "@", KL_RGB(0x8a7a60), "Other (IMAP)", "Enter the servers' names and a password" }
};

static unsigned services_rows(struct ml_view *view, unsigned *indexes);
static int services_row_offered(const struct ml_view *view, unsigned service);
static const char *services_off_address(const struct ml_view *view, unsigned service);
static void services_row_draw(struct ml_view *view, struct kl_ui *ui, const struct kl_style *style, const struct services_row *row, unsigned number, const struct kl_rect *rect);
static void services_press(struct ml_view *view, unsigned service);
static int services_note(const struct kl_style *style, const char *text, int x, int baseline, int width, int step);

/*
 * Draws the page of a new account in a card: the title, a row for each
 * service offered and one for IMAP, what the services' rows do, and Cancel
 * when there is an account to go back to.
 */
void
ml_services_draw(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int cancel,
	uint64_t now_us)
{
	unsigned indexes[SERVICES_ROWS];
	struct kl_rect rect;
	const char *words;
	unsigned count;
	unsigned number;
	int needed;
	int differs;
	int clicked;
	int height;
	int gap;
	int step;
	int width;
	int x;
	int y;

	/* The keyboard moved the choice: a button that held the focus must not take its Enter. */
	if (view->unfocus) {
		view->unfocus = 0;
		kl_ui_clear_focus(ui);
	}

	/* The column in the middle of the card. */
	width = area->width - 2 * SERVICES_PAD;
	if (width > SERVICES_WIDTH)
		width = SERVICES_WIDTH;
	x = area->x + (area->width - width) / 2;

	/* The title and what to do. */
	words = kl_tr("Add an Account");
	(void)kl_text_draw(style->text, style->canvas, x, area->y + 76, words, strlen(words), SERVICES_TITLE, 1, style->theme->text);
	(void)kl_text_draw_fit(style->text, style->canvas, x, area->y + 103, kl_tr("Choose the mail you use."), SERVICES_SMALL, 0, width, style->theme->text_secondary);

	/* A low card has lower rows. */
	height = SERVICES_ROW;
	gap = SERVICES_GAP;
	step = 22;
	if (area->height < SERVICES_LOW_CARD) {
		height = SERVICES_ROW_LOW;
		gap = SERVICES_GAP_LOW;
		step = 14;
	}

	/* The rows offered; a choice past them is none. */
	count = services_rows(view, indexes);
	if (view->choice >= (int)count)
		view->choice = -1;
	y = area->y + 126;
	for (number = 0; number < count; number++) {
		rect.x = x;
		rect.y = y;
		rect.width = width;
		rect.height = height;
		services_row_draw(view, ui, style, &services_table[indexes[number]], number, &rect);
		y += height + gap;
	}

	/* Where the services' rows lead, when there is one beside IMAP's. */
	if (count > 1U) {
		words = kl_tr("The others sign in under Online Accounts in Settings. The account then appears here.");
		if (view->asked)
			words = kl_tr("Finish signing in in Settings. The account appears here by itself.");
		y = services_note(style, words, x, y - gap + step, width, step);
	} else {
		y -= gap;
	}

	/* Cancel, when an account is there to go back to. */
	if (!cancel)
		return;
	words = kl_tr("Cancel");
	rect.width = 110;
	differs = strcmp(words, "Cancel");
	needed = kl_button_width(style, words);
	if (differs != 0 && needed > rect.width)
		rect.width = needed;
	rect.height = 34;
	rect.x = x + width - rect.width;
	rect.y = y + 12;
	clicked = kl_button(ui, style, ML_ID_SERVICES_CANCEL, &rect, words, 0U);
	if (clicked)
		ml_view_action(view, ML_ACTION_CANCEL, now_us);
}

/*
 * Takes a key the widgets did not while the page of a new account shows: Up
 * and Down choose a row, Enter presses it and Esc leaves the page when there
 * is an account to go back to.  Returns 1 when the key was taken.
 */
int
ml_services_key(
	struct ml_view *view,
	uint32_t key,
	int cancel,
	uint64_t now_us)
{
	unsigned indexes[SERVICES_ROWS];
	unsigned count;

	/* The rows offered now. */
	count = services_rows(view, indexes);

	/* Each key of the page. */
	switch (key) {
	case KL_KEY_UP:
		/* One up, within the rows (the first when none was chosen). */
		if (view->choice > 0)
			view->choice--;
		else
			view->choice = 0;
		view->unfocus = 1;
		return 1;
	case KL_KEY_DOWN:
		/* One down, within the rows (the first when none was chosen). */
		if (view->choice + 1 < (int)count)
			view->choice++;
		view->unfocus = 1;
		return 1;
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
		/* The row chosen is pressed. */
		if (view->choice >= 0 && view->choice < (int)count)
			services_press(view, services_table[indexes[view->choice]].service);
		return 1;
	case KL_KEY_ESC:
		/* Back to what showed before, when there is something to show. */
		if (cancel)
			ml_view_action(view, ML_ACTION_CANCEL, now_us);
		return 1;
	default:
		break;
	}

	/* Not one of the page's keys. */
	return 0;
}

/* Tells whether the page of a new account has a row for a service. */
int
ml_services_has(
	const struct ml_view *view,
	unsigned service)
{
	int offered;

	/* As the rows are chosen. */
	offered = services_row_offered(view, service);
	return offered;
}

/*
 * Lists the rows offered (their places in the table) and reports how many
 * there are.  A choice made on other rows than these is dropped.
 */
static unsigned
services_rows(
	struct ml_view *view,
	unsigned *indexes)
{
	unsigned rows;
	unsigned count;
	unsigned index;
	int offered;

	/* IMAP, and each service offered. */
	rows = 0;
	count = 0;
	for (index = 0; index < SERVICES_ROWS; index++) {
		offered = services_row_offered(view, services_table[index].service);
		if (!offered)
			continue;
		indexes[count] = index;
		rows |= 1U << index;
		count++;
	}

	/* Other rows than last time: the number chosen would name another. */
	if (view->offered_rows != 0U && view->offered_rows != rows)
		view->choice = -1;
	view->offered_rows = rows;

	/* The count. */
	return count;
}

/*
 * Tells whether the page offers the row of a service (0: IMAP, always): one
 * the resident keeps the mail of and, once the system's answer is in, one it
 * can add or one signed in with its mail off.
 */
static int
services_row_offered(
	const struct ml_view *view,
	unsigned service)
{
	const char *address;

	/* IMAP. */
	if (service == 0U)
		return 1;

	/* A service whose mail Mail does not keep. */
	if ((ML_ONLINE_SERVICES & (1U << service)) == 0U)
		return 0;

	/* Before an answer, every one. */
	if (!view->offers.known)
		return 1;

	/* One the system can add. */
	if ((view->offers.services & (1U << service)) != 0U)
		return 1;

	/* Or one already signed in, whose mail can be turned on. */
	address = services_off_address(view, service);
	if (address != NULL)
		return 1;

	/* Not offered. */
	return 0;
}

/* Gives the address of the account of a service whose mail is off; NULL for none. */
static const char *
services_off_address(
	const struct ml_view *view,
	unsigned service)
{
	/* IMAP, and a service out of the answer's range, have none. */
	if (service == 0U || service > KL_ONLINE_SERVICE_APPLE)
		return NULL;
	if (view->offers.off[service][0] == '\0')
		return NULL;

	/* The account's address. */
	return view->offers.off[service];
}

/* Draws one row, and presses it when it was clicked. */
static void
services_row_draw(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct services_row *row,
	unsigned number,
	const struct kl_rect *rect)
{
	char off_words[ML_TEXT_MAX + 256];
	const char *address;
	const char *about;
	unsigned hit;
	int badge_x;
	int badge_y;
	int letter;
	int words;
	int icon_x;
	float left;
	float top;
	float wide;
	float high;

	/* The row's place for the pointer. */
	hit = kl_ui_hit(ui, ML_ID_SERVICES, number, rect);

	/* Its ground and edge, lit under the pointer, and framed when the keyboard is on it. */
	left = (float)rect->x;
	top = (float)rect->y;
	wide = (float)rect->width;
	high = (float)rect->height;
	kl_canvas_round(style->canvas, left, top, wide, high, 12.0f, style->theme->control);
	kl_canvas_round_border(style->canvas, left, top, wide, high, 12.0f, 1.0f, style->theme->control_edge);
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, left, top, wide, high, 12.0f, style->theme->hover);
	if (view->choice == (int)number) {
		kl_canvas_round_border(style->canvas,
				       left - (float)SERVICES_FRAME,
				       top - (float)SERVICES_FRAME,
				       wide + 2.0f * (float)SERVICES_FRAME,
				       high + 2.0f * (float)SERVICES_FRAME,
				       15.0f,
				       2.0f,
				       style->theme->accent);
	}

	/* The badge with its letter. */
	badge_x = rect->x + 14;
	badge_y = rect->y + (rect->height - SERVICES_BADGE) / 2;
	kl_canvas_round(style->canvas, (float)badge_x, (float)badge_y, (float)SERVICES_BADGE, (float)SERVICES_BADGE, 10.0f, row->color);
	letter = kl_text_width(style->text, row->letter, strlen(row->letter), SERVICES_LETTER, 1);
	(void)kl_text_draw(style->text, style->canvas, badge_x + (SERVICES_BADGE - letter) / 2, kl_text_center(SERVICES_LETTER, badge_y, SERVICES_BADGE), row->letter, strlen(row->letter), SERVICES_LETTER, 1, KL_RGB(0xffffff));

	/* What it is, or the account signed in whose mail is off. */
	about = kl_tr(row->about);
	address = services_off_address(view, row->service);
	if (address != NULL) {
		(void)kl_tr_format(off_words, sizeof(off_words), kl_tr("{1} is signed in. Turn on Mail in Settings."), address, (const char *)NULL);
		about = off_words;
	}

	/* The name and what it is, up to the icon. */
	icon_x = rect->x + rect->width - 14 - SERVICES_ICON;
	words = icon_x - (rect->x + 62) - 8;
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + 62, rect->y + rect->height / 2 - 4, kl_tr(row->name), SERVICES_NAME, 1, words, style->theme->text);
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + 62, rect->y + rect->height / 2 + 14, about, SERVICES_SMALL, 0, words, style->theme->text_secondary);
	kl_icon_draw(style->canvas, KL_ICON_DISCLOSURE, (float)icon_x, (float)(rect->y + (rect->height - SERVICES_ICON) / 2), (float)SERVICES_ICON, style->theme->text_faint);

	/* A click presses it. */
	if ((hit & KL_HIT_CLICKED) != 0U)
		services_press(view, row->service);
}

/* Presses a row: IMAP shows the form, a service is added in Settings. */
static void
services_press(
	struct ml_view *view,
	unsigned service)
{
	/* The form of an IMAP account, with what was written in it before. */
	if (service == 0U) {
		view->choosing = 0;
		return;
	}

	/* The window starts Settings. */
	ml_view_ask_service(view, service);
}

/* Draws the small words under the rows, broken into two lines at most; reports the baseline of the last. */
static int
services_note(
	const struct kl_style *style,
	const char *text,
	int x,
	int baseline,
	int width,
	int step)
{
	size_t length;
	size_t first;

	/* How much the first line takes. */
	length = strlen(text);
	first = kl_text_break(style->text, text, SERVICES_SMALL, 0, width);
	if (first >= length) {
		(void)kl_text_draw(style->text, style->canvas, x, baseline, text, length, SERVICES_SMALL, 0, style->theme->text_secondary);
		return baseline;
	}

	/* The first line, then the rest cut to the width. */
	(void)kl_text_draw(style->text, style->canvas, x, baseline, text, first, SERVICES_SMALL, 0, style->theme->text_secondary);
	if (step > 16)
		step = 16;
	(void)kl_text_draw_fit(style->text, style->canvas, x, baseline + step, text + first, SERVICES_SMALL, 0, width, style->theme->text_secondary);

	/* The second line's baseline. */
	return baseline + step;
}
