/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What passes between Calendar's window and the thread that reads the
 * accounts (wish.c): an account's event as the window hands it to the
 * editor, and the operation of the user on it that the thread turns into
 * changes waiting to be sent.
 */

#ifndef CALENDAR_WISH_H
#define CALENDAR_WISH_H

#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/model.h"

/* What the user did with an account's event. */
#define CAL_WISH_CREATE	1U
#define CAL_WISH_EDIT	2U
#define CAL_WISH_REMOVE	3U
#define CAL_WISH_ANSWER	4U

/* One operation of the editor, for the feed to turn into changes. */
struct cal_wish {
	unsigned kind;
	char calendar[CAL_KEY_ROOM];	/* "<account>/<stream>" */
	char *key;		/* of the event as it was opened; NULL: a new one */
	char *etag;		/* as it was opened; NULL: none */
	struct ce_group *group;	/* as it was opened; NULL: a new one */
	struct ce_event *event;	/* the new values; NULL: a removal */
	unsigned fields;	/* CE_F_* */
	char rule[256];		/* "": once */
	unsigned reach;
	char name[20];		/* of the turn */
	int tell;		/* the user agreed that others are told */
	unsigned answer;	/* CE_ANSWER_YES, _MAYBE or _NO (an answer's) */
};

struct cal_wish *cal_wish_new(void);		/* empty; NULL without memory */
void cal_wish_free(struct cal_wish *wish);

/* An event of an account as the window hands it to the editor; lent. */
struct cal_opened {
	const struct ce_group *group;
	const char *key;
	const char *etag;	/* as the service has it; NULL: none */
	const char *calendar;
	const char *calendar_name;
	int can_write;
	int alarm_before;	/* an alert may only be before the start */
};

#endif
