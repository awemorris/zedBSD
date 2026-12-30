/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Taking back a deletion (undo.c): the chip with "Undo" over the months, and
 * the deletions of accounts' events held back before they are sent.
 */

#ifndef CALENDAR_UNDO_H
#define CALENDAR_UNDO_H

#include "calendar.h"

/* The id of the chip's "Undo". */
#define CAL_ID_UNDO		0x500U

/* The next change is made: the deletion held is let go, the one kept in the store forgotten. */
void cal_view_undo_commit(struct cal_view *view);

/* A file of this computer was just removed from: offer to put it back. */
void cal_view_undo_offer(struct cal_view *view, uint64_t now_us);

/* An account's deletion is held before it is sent; the wish is the view's from now on. */
void cal_view_undo_hold(struct cal_view *view, struct cal_wish *wish, uint64_t now_us);

/* Takes back the deletion offered. */
void cal_view_undo(struct cal_view *view, uint64_t now_us);

/* Lets the offer go once its time ended: 1 when it did. */
int cal_view_undo_tick(struct cal_view *view, uint64_t now_us);

/* How long until the offer ends (ms), or -1. */
int cal_view_undo_wait(const struct cal_view *view, uint64_t now_us);

/* Draws the offer at the bottom of an area: the height it took, 0 for none. */
int cal_view_undo_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);

/* Gives the next deletion let go, for the feed: 1 with it (the caller's). */
int cal_view_take_held(struct cal_view *view, struct cal_wish **wish);

/* 1: a deletion let go waits for the feed to take it. */
int cal_view_held_waiting(const struct cal_view *view);

/* The feed's answer to a deletion that was held. */
void cal_view_held_done(struct cal_view *view, int error, uint64_t now_us);

/* 1: an account's event is deleted on the screen and not yet answered. */
int cal_view_conceals(const struct cal_view *view, const char *calendar, const char *key);

/* Frees what is held. */
void cal_view_undo_release(struct cal_view *view);

#endif
