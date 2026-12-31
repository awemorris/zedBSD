/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of an account's events that could not be made (sheet.c): a band
 * over the panel while there are any, and a page in the panel on which the
 * user chooses, one change at a time, what becomes of each.  It draws and
 * asks; the window makes the items (trouble.c) and hands on the choices.
 */

#ifndef CALENDAR_SHEET_H
#define CALENDAR_SHEET_H

#include "userland/desktop/calendar/ask.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

struct cal_view;

/* What a change that could not be made is, which sets its words and choices. */
#define CAL_TROUBLE_CHANGED	1U	/* both changed the same fields */
#define CAL_TROUBLE_JOINED	2U	/* changed elsewhere in nothing this form shows */
#define CAL_TROUBLE_DELETED	3U	/* the service removed what was changed */
#define CAL_TROUBLE_REMOVAL	4U	/* a removal of what was also changed elsewhere */
#define CAL_TROUBLE_UNKNOWN	5U	/* it may or may not have been sent */
#define CAL_TROUBLE_SEND	6U	/* to be sent again or discarded */
#define CAL_TROUBLE_SPLIT	7U	/* a series' cut whose new repeat was discarded */
#define CAL_TROUBLE_DISCARD	8U	/* it can only be discarded */
#define CAL_TROUBLE_OTHER	9U	/* started over or discarded */

/* The page's widgets (ids above those of the view and the editor). */
#define CAL_ID_SHEET_BACK	0x90U
#define CAL_ID_SHEET_PREVIOUS	0x91U
#define CAL_ID_SHEET_NEXT	0x92U
#define CAL_ID_SHEET_FIRST	0x93U	/* the choices, from the top */
#define CAL_ID_SHEET_SECOND	0x94U
#define CAL_ID_SHEET_DETAILS	0x95U
#define CAL_ID_SHEET_COPY	0x96U
#define CAL_ID_SHEET_BAND	0x97U
#define CAL_ID_SHEET_SCROLL	0x98U
#define CAL_ID_SHEET_VEIL	0x99U
#define CAL_ID_SHEET_CANCEL	0x9aU

/* What is asked before a choice is made. */
#define CAL_SHEET_ASK_NONE	0
#define CAL_SHEET_ASK_DISCARD	1
#define CAL_SHEET_ASK_TELL	2

/* The most rows of a change's two sides, and the room of one of their values. */
#define CAL_TROUBLE_ROWS	6U
#define CAL_TROUBLE_VALUE	512U

/* How many changes tried again the view remembers. */
#define CAL_SHEET_TRIED		32U

/* One field on the two sides. */
struct cal_trouble_row {
	const char *label;	/* a key of the translations */
	char mine[CAL_TROUBLE_VALUE];
	char theirs[CAL_TROUBLE_VALUE];
};

/* One change that could not be made, as shown. */
struct cal_trouble {
	char account[33];
	uint64_t seq;
	char title[256];
	char calendar[128];
	char word[17];
	char reason[256];	/* translated */
	char next[256];		/* translated; "": none */
	char *detail;		/* the service's details as lines; NULL: none */
	unsigned kind;		/* CAL_TROUBLE_* */
	int creates;		/* discarding it loses the event itself */
	int remakes;		/* the removed event can be made anew */
	size_t lost;		/* changed turns making it anew leaves out */
	int asks_tell;		/* CAL_TELL_* of using this computer's */
	int quiet;		/* that can be done without telling */
	size_t people;		/* the others it tells */
	int keeps;		/* what the user meant is known, so a copy can be kept */
	int series;		/* and it repeats */
	size_t row_count;
	struct cal_trouble_row rows[CAL_TROUBLE_ROWS];
};

/* A change tried again once. */
struct cal_sheet_tried {
	char account[33];
	uint64_t seq;
};

/* What the view keeps of the band and the page. */
struct cal_sheet {
	struct cal_trouble *troubles;	/* owned, in the order shown */
	size_t count;
	size_t at;			/* the one shown */
	int listed;			/* a list has come at least once */
	int open;
	int question;			/* CAL_SHEET_ASK_* */
	int details;			/* the details are shown */

	/* The choice made: taken by the window, then waited for. */
	int asked;
	int waits;
	unsigned how;
	int tell;
	char account[33];
	uint64_t seq;

	/* A request to open the page that came too early. */
	int wanted;
	uint64_t wanted_until_us;
	char wanted_account[33];

	/* The changes tried again once, the oldest overwritten first. */
	struct cal_sheet_tried tried[CAL_SHEET_TRIED];
	size_t tried_count;
	size_t tried_next;

	/* The page's scroll and content's height, and text to copy. */
	struct kl_scroll scroll;
	int content;
	int top;
	char *copy;
};

int cal_view_troubles(struct cal_view *view, struct cal_trouble *troubles, size_t count);	/* taken over, freed by the view; 1: what is shown changed */
void cal_view_troubles_show(struct cal_view *view, const char *account, uint64_t now_us);	/* NULL: the first of all */
int cal_view_take_settle(struct cal_view *view, char account[33], uint64_t *seq, unsigned *how, int *tell);	/* 1: a choice for cf_settle */
void cal_view_settled(struct cal_view *view, int error, uint64_t now_us);	/* after the new list was given */
int cal_view_take_copy(struct cal_view *view, char **text);			/* 1: text for the clipboard, the caller's */
void cal_trouble_clear(struct cal_trouble *trouble);

/* The view's parts (view.c). */
int cal_sheet_init(struct cal_sheet *sheet);
void cal_sheet_release(struct cal_sheet *sheet);
int cal_sheet_shown(struct cal_view *view, uint64_t now_us);	/* the page takes the panel */
int cal_sheet_band(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area);	/* the height it took */
void cal_sheet_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
void cal_sheet_over(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *main, uint64_t now_us);
int cal_sheet_escape(struct cal_view *view);

#endif
