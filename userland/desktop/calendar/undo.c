/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Taking back a deletion (undo.h).  For a while after a deletion a chip with
 * "Undo" stands at the bottom of the months, and Ctrl+Z does the same.
 *
 * A deletion from a file of this computer is made at once, and the store puts
 * the file back.  A deletion of an account's event (a single one or a whole
 * series) is held in the view instead: the event is hidden and nothing is
 * handed to the feed, so that taking it back sends nothing.  It is let go
 * when its time ends, before the next change, and when the window closes.
 * The feed takes one wish at a time, so those let go wait their turn, and
 * their events stay hidden until the feed answers.  A program that stops
 * before then sends nothing: the event stays.
 */

#include "undo.h"
#include "editor.h"
#include "model.h"
#include "wish.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a deletion may be taken back. */
#define UNDO_US			8000000U

/* The chip's size, and the space above it. */
#define UNDO_HEIGHT		40
#define UNDO_PAD		14
#define UNDO_BUTTON_PAD		14
#define UNDO_SPACE		8
#define UNDO_TEXT		13U

static int undo_wish_is(const struct cal_wish *wish, const char *calendar, const char *key);

/*
 * Ends the offer before the next change: a deletion held is let go to the
 * feed, one in the store is forgotten.
 */
void
cal_view_undo_commit(
	struct cal_view *view)
{
	struct cal_wish **end;

	if (view->undo.kind == CAL_UNDO_STORE)
		cal_store_undo_forget();
	if (view->undo.kind == CAL_UNDO_ACCOUNT) {
		/* The oldest goes first. */
		end = &view->undo_sends;
		while (*end != NULL)
			end = &(*end)->next;
		*end = view->undo.wish;
		view->again = 1;
	}
	memset(&view->undo, 0, sizeof(view->undo));
}

/*
 * Offers to put a removal from a file back; without anything to put back it
 * only says that it is gone.
 */
void
cal_view_undo_offer(
	struct cal_view *view,
	uint64_t now_us)
{
	int can;

	can = cal_store_can_undo();
	if (!can) {
		cal_view_notice(view, kl_tr("Deleted."), now_us);
		return;
	}
	view->undo.kind = CAL_UNDO_STORE;
	view->undo.until_us = now_us + UNDO_US;
	view->notice[0] = '\0';
	view->again = 1;
}

/*
 * Holds the deletion of an account's event: the one before is let go.
 */
void
cal_view_undo_hold(
	struct cal_view *view,
	struct cal_wish *wish,
	uint64_t now_us)
{
	cal_view_undo_commit(view);
	wish->held = 1;
	view->undo.kind = CAL_UNDO_ACCOUNT;
	view->undo.until_us = now_us + UNDO_US;
	view->undo.wish = wish;
	view->held_revision++;
	view->notice[0] = '\0';
	view->again = 1;
}

/*
 * Takes back the deletion offered: a held one is dropped unsent, a file is
 * put back while nothing changed it since.
 */
void
cal_view_undo(
	struct cal_view *view,
	uint64_t now_us)
{
	unsigned kind;
	int error;

	kind = view->undo.kind;
	if (kind == CAL_UNDO_NONE)
		return;
	error = 0;
	if (kind == CAL_UNDO_ACCOUNT) {
		cal_wish_free(view->undo.wish);
		view->held_revision++;
	} else {
		error = cal_store_undo();
	}
	memset(&view->undo, 0, sizeof(view->undo));
	view->again = 1;
	cal_log("EVENT undo kind=%u error=%d", kind, error);
	if (error == ESTALE) {
		cal_model_rescan();
		cal_view_notice(view, kl_tr("It was changed elsewhere, so it could not be brought back."), now_us);
		return;
	}
	if (error != 0)
		cal_view_notice(view, kl_tr("It could not be brought back."), now_us);
}

/*
 * Lets the offer go once its time ended.
 */
int
cal_view_undo_tick(
	struct cal_view *view,
	uint64_t now_us)
{
	if (view->undo.kind == CAL_UNDO_NONE || now_us < view->undo.until_us)
		return 0;
	cal_view_undo_commit(view);
	view->again = 1;

	/* The offer is gone. */
	return 1;
}

/*
 * Reports how long until the offer ends.
 */
int
cal_view_undo_wait(
	const struct cal_view *view,
	uint64_t now_us)
{
	if (view->undo.kind == CAL_UNDO_NONE)
		return -1;
	if (now_us >= view->undo.until_us)
		return 0;

	/* Rounded up, so that the wait ends past it. */
	return (int)((view->undo.until_us - now_us) / 1000U) + 1;
}

/*
 * Draws the chip of the offer, "Deleted." and its button, at the bottom of
 * an area.
 */
int
cal_view_undo_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect chip;
	struct kl_rect button;
	const char *words;
	const char *label;
	int words_width;
	int label_width;
	int pressed;

	if (view->undo.kind == CAL_UNDO_NONE || now_us >= view->undo.until_us)
		return 0;
	words = kl_tr("Deleted.");
	label = kl_tr("Undo");
	words_width = kl_text_width(style->text, words, strlen(words), UNDO_TEXT, 0);
	label_width = kl_text_width(style->text, label, strlen(label), UNDO_TEXT, 1);
	button.width = label_width + 2 * UNDO_BUTTON_PAD;
	button.height = UNDO_HEIGHT - 8;
	chip.width = UNDO_PAD + words_width + UNDO_PAD + button.width + 4;
	chip.height = UNDO_HEIGHT;
	chip.x = area->x + (area->width - chip.width) / 2;
	chip.y = area->y + area->height - 16 - chip.height;
	button.x = chip.x + chip.width - button.width - 4;
	button.y = chip.y + 4;

	/* A chip like the notices', with the button at its end. */
	kl_canvas_shadow(style->canvas, (float)chip.x, (float)chip.y + 2.0f, (float)chip.width, (float)chip.height, 12.0f, 8.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)chip.x, (float)chip.y, (float)chip.width, (float)chip.height, 12.0f, kl_theme_follow(KL_RGBA(0xffffff, 240), KL_RGBA(0x2c313b, 240)));
	kl_canvas_round_border(style->canvas, (float)chip.x, (float)chip.y, (float)chip.width, (float)chip.height, 12.0f, 1.0f, style->theme->panel_edge);
	(void)kl_text_draw(style->text, style->canvas, chip.x + UNDO_PAD, kl_text_center(UNDO_TEXT, chip.y, chip.height), words, strlen(words), UNDO_TEXT, 0, style->theme->text);
	pressed = kl_button(ui, style, CAL_ID_UNDO, &button, label, 0U);
	if (pressed)
		cal_view_undo(view, now_us);

	/* The room a notice above leaves. */
	return chip.height + UNDO_SPACE;
}

/*
 * Gives the next deletion let go, when the feed has no other of them.
 */
int
cal_view_take_held(
	struct cal_view *view,
	struct cal_wish **wish)
{
	struct cal_wish *next;

	if (view->held_out || view->undo_sends == NULL)
		return 0;
	next = view->undo_sends;
	view->undo_sends = next->next;
	next->next = NULL;

	/* Its event stays hidden until the answer; without the key it shows again until then. */
	view->held_out = 1;
	(void)snprintf(view->held_out_calendar, sizeof(view->held_out_calendar), "%s", next->calendar);
	view->held_out_key = NULL;
	if (next->key != NULL)
		view->held_out_key = strdup(next->key);
	view->held_revision++;
	*wish = next;

	/* The caller has it. */
	return 1;
}

/*
 * Reports whether a deletion let go has not been taken.
 */
int
cal_view_held_waiting(
	const struct cal_view *view)
{
	return view->undo_sends != NULL;
}

/*
 * Takes the feed's answer to a deletion that was held: its event shows again
 * when it was not sent.
 */
void
cal_view_held_done(
	struct cal_view *view,
	int error,
	uint64_t now_us)
{
	view->held_out = 0;
	free(view->held_out_key);
	view->held_out_key = NULL;
	view->held_revision++;
	view->again = 1;
	cal_log("EVENT held answered error=%d", error);
	if (error == ESTALE) {
		cal_model_rescan();
		cal_view_notice(view, kl_tr("This event was changed elsewhere. Open it again."), now_us);
		return;
	}
	if (error == ENOENT) {
		cal_view_notice(view, kl_tr("This account was removed."), now_us);
		return;
	}
	if (error != 0)
		cal_view_notice(view, kl_tr("It could not be deleted."), now_us);
}

/*
 * Reports whether an account's event is deleted on the screen: held, waiting
 * its turn, or at the feed.
 */
int
cal_view_conceals(
	const struct cal_view *view,
	const char *calendar,
	const char *key)
{
	const struct cal_wish *wish;
	int same;

	if (view->undo.kind == CAL_UNDO_ACCOUNT) {
		same = undo_wish_is(view->undo.wish, calendar, key);
		if (same)
			return 1;
	}
	for (wish = view->undo_sends; wish != NULL; wish = wish->next) {
		same = undo_wish_is(wish, calendar, key);
		if (same)
			return 1;
	}
	if (view->held_out_key == NULL)
		return 0;

	/* The one at the feed. */
	same = strcmp(view->held_out_calendar, calendar);
	if (same != 0)
		return 0;
	same = strcmp(view->held_out_key, key);

	return same == 0;
}

/*
 * Frees the deletions held, unsent.
 */
void
cal_view_undo_release(
	struct cal_view *view)
{
	struct cal_wish *next;

	if (view->undo.kind == CAL_UNDO_ACCOUNT)
		cal_wish_free(view->undo.wish);
	memset(&view->undo, 0, sizeof(view->undo));
	while (view->undo_sends != NULL) {
		next = view->undo_sends->next;
		cal_wish_free(view->undo_sends);
		view->undo_sends = next;
	}
	free(view->held_out_key);
	view->held_out_key = NULL;
	view->held_out = 0;
}

/* Reports whether a wish is about an event of a calendar. */
static int
undo_wish_is(
	const struct cal_wish *wish,
	const char *calendar,
	const char *key)
{
	int order;

	if (wish == NULL || wish->key == NULL)
		return 0;
	order = strcmp(wish->calendar, calendar);
	if (order != 0)
		return 0;
	order = strcmp(wish->key, key);

	return order == 0;
}
