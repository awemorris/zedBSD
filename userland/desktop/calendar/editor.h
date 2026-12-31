/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's editor (editor.c): the card that shows an event or a memo,
 * takes its new values and keeps or removes it, in the panel or over the
 * months; and what it shares with the view (view.c).
 */

#ifndef CALENDAR_EDITOR_H
#define CALENDAR_EDITOR_H

#include "calendar.h"

/* The bar over the months, the editor card's inset and width over them, and a kind card's height. */
#define CAL_OVER_INSET		12
#define CAL_OVER_WIDTH		300
#define CAL_TOPBAR		60
#define CAL_KIND_HEIGHT		108

/* The new event's hours: from 9 to 10. */
#define CAL_NEW_START		(9 * 60)
#define CAL_NEW_END		(10 * 60)

/* The cards' surface. */
#define CAL_COLOR_SURFACE	kl_theme_choose(KL_RGB(0xffffff), KL_RGB(0x23272f))

/* The editor's pages. */
#define CAL_PAGE_MAIN		0
#define CAL_PAGE_CALENDAR	1
#define CAL_PAGE_ALERT		2
#define CAL_PAGE_REPEAT		3
#define CAL_PAGE_ASK		4
#define CAL_PAGE_PEOPLE		5
#define CAL_PAGE_COPY		6

/* The editor's widgets (ids above those of the view). */
#define CAL_ID_EDIT_TITLE	17U
#define CAL_ID_EDIT_START	18U
#define CAL_ID_EDIT_END		19U
#define CAL_ID_EDIT_ALL_DAY	20U
#define CAL_ID_EDIT_SAVE	22U
#define CAL_ID_EDIT_DELETE	23U
#define CAL_ID_EDIT_CANCEL	24U
#define CAL_ID_EDIT_VEIL	26U
#define CAL_ID_EDIT_DATE	28U
#define CAL_ID_EDIT_TEXT	29U
#define CAL_ID_EDIT_DELETE_ALL	30U
#define CAL_ID_EDIT_KEEP	31U
#define CAL_ID_EDIT_ONE		32U
#define CAL_ID_EDIT_LATER	33U
#define CAL_ID_EDIT_CONTINUE	34U
#define CAL_ID_EDIT_TELL	35U	/* delete, others told */
#define CAL_ID_EDIT_QUIET	36U	/* delete, nobody told */
#define CAL_ID_EDIT_WEB		37U
#define CAL_ID_EDIT_END_DATE	40U
#define CAL_ID_EDIT_PLACE	41U
#define CAL_ID_EDIT_CALENDAR	42U
#define CAL_ID_EDIT_REPEAT	43U
#define CAL_ID_EDIT_ALERT	44U
#define CAL_ID_EDIT_BACK	45U
#define CAL_ID_EDIT_INTERVAL	46U
#define CAL_ID_EDIT_UNTIL	47U
#define CAL_ID_EDIT_TIMES	48U
#define CAL_ID_EDIT_SCROLL	49U
#define CAL_ID_EDIT_OPTION	50U
#define CAL_ID_EDIT_WEEKDAY	60U
#define CAL_ID_EDIT_ENDS	70U
#define CAL_ID_EDIT_ANSWER	80U	/* and the next two: going, maybe, not going */
#define CAL_ID_EDIT_ANSWER_ONE	83U
#define CAL_ID_EDIT_ANSWER_ALL	84U
#define CAL_ID_EDIT_PEOPLE	85U
#define CAL_ID_EDIT_ACCOUNT	0x100U	/* and on, one for each account's calendar */
#define CAL_ID_EDIT_LOCAL	0x200U	/* and on, by number, one for each calendar past the four */

/*
 * One item of a day: an event or a memo kept there (its words), its time
 * as words (empty for all day or a later day of a long one), its calendar,
 * and its index in the store.  An account's event (account set) has no list
 * of the store's, only its calendar's color; index is then its number in the
 * accounts' snapshot, and the window hands it to the editor.
 */
struct view_entry {
	const char *title;
	char time[16];
	unsigned list;
	kl_color color;
	int account;
	const char *memo;
	long index;
	int start;
	int end;
	int all_day;
	int continued;
	unsigned marks;
	struct cal_date first;
	struct cal_date last;
	char name[20];
};

/* The editor (editor.c). */
const char *editor_title(unsigned list);
void editor_new(struct cal_view *view, unsigned list, const struct cal_date *date);
void editor_open(struct cal_view *view, long index, const struct view_entry *turn, uint64_t now_us);
void editor_unsaved(struct cal_view *view, const struct cal_item *item);
void editor_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
void editor_over(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *main, uint64_t now_us);
int editor_escape(struct cal_view *view);
void editor_release(struct cal_view *view);
void editor_open_account(struct cal_view *view, const struct cal_opened *opened, uint64_t now_us);
int editor_take_wish(struct cal_view *view, struct cal_wish **wish);
void editor_wish_done(struct cal_view *view, int error, int half, uint64_t now_us);
int editor_take_link(struct cal_view *view, char *link, size_t room);
int editor_wrap(const struct kl_style *style, int x, int y, int width, int bottom, const char *text, uint32_t size, kl_color color);
void editor_reveal(struct cal_view *view, struct kl_ui *ui, uint32_t id, const struct kl_rect *rect, int top, uint64_t now_us);
void editor_meeting_pressed(struct cal_view *view, struct kl_ui *ui, uint32_t id, uint64_t now_us);

/* The editor's words for what an event holds, also shown for the changes that could not be made (trouble.c). */
void editor_shown(const struct ce_when *when, struct cal_date *date, int *minute);
void editor_values_end(const struct ce_event *values, struct cal_date *date, int *minute);
void editor_long_date(char *text, size_t size, const struct cal_date *date);
void editor_alarm_words(const struct ce_event *values, int all_day, int alarm, char *text, size_t size);
void editor_rule_form(const struct ce_group *group, const struct cal_date *date, struct cal_repeat_form *form, struct cal_date *anchor, char *words, size_t room);
void editor_repeat_words(int kind, const struct cal_date *anchor, int last, const char *special, char *text, size_t size);

/* The meeting's part of the editor (meeting-draw.c). */
int meeting_shown(const struct cal_view *view);
int meeting_answerable(const struct cal_view *view);
int meeting_draw(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int top, uint64_t now_us);
int meeting_page(const struct cal_view *view, const struct kl_style *style, const struct kl_rect *area, int y);

/* What the editor asks of the view (view.c). */
void cal_view_notice(struct cal_view *view, const char *message, uint64_t now_us);
void cal_view_select(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
void cal_view_reveal(struct cal_view *view, const struct cal_date *date);
const struct pn_look *cal_view_look(const struct cal_view *view);

#endif
