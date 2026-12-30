/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page of a copy of one event (copy-page.c): where it goes, and what it
 * lacks, shown before anything is written.  The editor shows it for the event
 * open, and the page of changes for a change that could not be made.
 */

#ifndef CALENDAR_COPY_PAGE_H
#define CALENDAR_COPY_PAGE_H

#include "date.h"
#include "model.h"

#include <keiland/keiland.h>

#include <stdint.h>

struct cal_view;
struct cal_wish;

/* The page's widgets; a row of a calendar has its number in the picture added. */
#define CAL_ID_COPY_OPEN	0x9bU	/* the "..." beside an event's heading */
#define CAL_ID_COPY_NEW		0x9cU
#define CAL_ID_COPY_AGREE	0x9dU
#define CAL_ID_COPY_CANCEL	0x9eU
#define CAL_ID_COPY_KEEP	0x9fU	/* "Keep a Copy" of a change */
#define CAL_ID_COPY_ROW		0x400U

/* What is offered on the page. */
struct cal_copy_offer {
	const char *why;	/* NULL, else why nothing may be chosen */
	int local_only;		/* this computer's calendars alone */
	int computer_only;	/* the repeat cannot go to an account: its rows cannot be pressed */
	int series;		/* a repeating event, copied whole */
	int zone_needed;	/* a repeating event's copy to an account needs the system's zone, which has no name */
};

/* What the view keeps of a copy being made. */
struct cal_copying {
	int offered;		/* the window can make copies */
	int sheet;		/* the page shows on the page of changes */
	char account[33];	/* and its change: the account and the number */
	uint64_t seq;
	int list;		/* the folder chosen, by number; -1: an account's calendar */
	char calendar[CAL_KEY_ROOM];	/* the account's calendar chosen */
	char name[128];		/* the chosen one's name, for what is said */
	int made;		/* a folder made for this copy, its number; 0: none */
	int agreed;		/* what was lacking, as shown and agreed to */
	unsigned lacks;		/* shown to be agreed to; 0: the places show */
	struct cal_date span[2];	/* of a series kept by its turns */
	int waits;		/* the feed has not answered */
	struct cal_wish *wish;	/* to be handed to the window */
};

/* What was pressed on the page. */
#define CAL_COPY_NOTHING	0
#define CAL_COPY_CHOSEN		1	/* copying.list, calendar and agreed say where: the caller makes the wish */
#define CAL_COPY_CLOSED		2	/* the page was given up */

int cal_copy_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, const struct cal_copy_offer *offer, uint64_t now_us, int *end);
void cal_copy_send(struct cal_view *view, struct cal_wish *wish, uint64_t now_us);	/* fills where to, takes the wish */
int cal_copy_take(struct cal_view *view, struct cal_wish **wish);	/* 1: one to hand to the feed, the caller's */
void cal_copy_give_up(struct cal_view *view);				/* the page is left: a folder made for it goes */
void cal_copy_release(struct cal_view *view);
int cal_copy_spans(const struct ce_group *group);			/* 1: a series a file cannot keep by its rule */
void cal_view_copied(struct cal_view *view, int error, unsigned lacks, const struct cal_date *span, uint64_t now_us);	/* EAGAIN: lacks is to be shown and agreed to */

#endif
