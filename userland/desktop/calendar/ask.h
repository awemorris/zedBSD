/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Calendar asks before it changes or removes an event of an account
 * (ask.c): who the service tells of it, and what does not carry over to a
 * new repeat; and the question page that asks it.
 */

#ifndef CALENDAR_ASK_H
#define CALENDAR_ASK_H

#include "userland/desktop/calendar/core/event.h"

#include <stddef.h>
#include <stdint.h>

struct cal_view;
struct kl_rect;
struct kl_style;
struct kl_ui;

/* What telling others an operation brings. */
#define CAL_TELL_NONE		0U
#define CAL_TELL_CHANGE		1U	/* people are told of the change */
#define CAL_TELL_ALARM		2U	/* people may be told of a new alert */
#define CAL_TELL_CANCEL		3U	/* one's own meeting is canceled */
#define CAL_TELL_DECLINE	4U	/* an invitation is removed */

/* The question an operation asks. */
struct cal_tell {
	unsigned what;		/* CAL_TELL_* */
	size_t people;		/* the others with an address, each once */
	int quiet;		/* it can be done without telling */
};

/* fields: the CE_F_* of a change; not used for a removal. */
void cal_tell_of(const struct ce_group *group, unsigned reach, const char *name, int remove, unsigned fields, struct cal_tell *tell);

/* The sentence of who is told, as the question page says it. */
void cal_tell_sentence(const struct cal_tell *tell, char *line, size_t room);

/* The CE_MORE_* marks in words, cut at a word with "…" past the room; returns the bytes written, 0 for none. */
size_t cal_more_words(unsigned more, char *text, size_t room);

/*
 * Draws the question page the editor shows (view->edit_confirm) from top;
 * returns the id of the button pressed (CAL_ID_EDIT_*), 0 for none, and
 * *end where the content ends.
 */
uint32_t cal_ask_page(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, int *end);

#endif
