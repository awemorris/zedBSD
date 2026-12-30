/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is asked before an account's event is changed or removed (ask.h),
 * and the editor's question page.  A service sends its mail to the others
 * of a meeting at once and cannot take it back, so the editor asks first
 * who is told.  The rules look at the turn alone when only it is changed,
 * and at every part of the series otherwise, since one turn may have a
 * guest of its own.  Before a series is parted, the page says what does not
 * carry over to the new repeat.
 */

#include "ask.h"
#include "calendar.h"
#include "editor.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>

/* The buttons' height and the step from one to the next, and the room of a line on the page. */
#define ASK_BUTTON		32
#define ASK_STEP		40
#define ASK_LINE		512U

/* What ends words cut short. */
#define ASK_ELLIPSIS		"\xe2\x80\xa6"

/* The words of the CE_MORE_* marks, in the order of their bits (also in locale/calendar.keys). */
static const char *const ask_more_words[] = {
	"Attachments", "Online meeting", "Categories", "Color", "Private", "Shown as", "Formatted details", "Items of other apps"
};

static const struct ce_event *ask_turn(const struct ce_group *group, const char *name);
static const struct ce_event *ask_part(const struct ce_group *group, size_t index);
static int ask_hosts(const struct ce_event *event);
static size_t ask_people(const struct ce_group *group, const struct ce_event *only);
static int ask_unaddressed(const struct ce_event *event);
static void ask_add(char *text, size_t room, size_t *used, const char *piece);
static uint32_t ask_reach_page(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int *end);
static uint32_t ask_lost_page(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int *end);
static uint32_t ask_tell_page(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int *end);
static uint32_t ask_answer_page(struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int y, int *end);
static void ask_sentence(const struct cal_tell *tell, char *line, size_t room);
static uint32_t ask_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, struct kl_rect *button, const char *label, uint32_t flags);
static const char *ask_repeats_words(unsigned frequency);

/*
 * Tells what an operation on an account's event brings to the others: the
 * removal, or the change of the fields given, of the turn of a name at a
 * reach (CE_REACH_*).
 */
void
cal_tell_of(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	int remove,
	unsigned fields,
	struct cal_tell *tell)
{
	const struct ce_event *event;
	const struct ce_event *only;
	unsigned marks;
	unsigned can;
	unsigned quiet;
	size_t index;
	int hosts;

	tell->what = CAL_TELL_NONE;
	tell->people = 0U;
	tell->quiet = 0;
	if (group == NULL || group->master == NULL)
		return;

	/* This turn's marks and permissions, or the whole series's. */
	only = NULL;
	if (reach == CE_REACH_ONE)
		only = ask_turn(group, name);
	if (only != NULL) {
		marks = only->marks;
		can = only->can;
		quiet = CE_CAN_QUIET_ONE;
		hosts = ask_hosts(only);
	} else {
		marks = ce_group_tells(group);
		can = group->master->can;
		quiet = CE_CAN_QUIET;
		hosts = 0;
		for (index = 0U; !hosts; index++) {
			event = ask_part(group, index);
			if (event == NULL)
				break;
			hosts = ask_hosts(event);
		}
	}

	/* The question the marks ask: of a removal by who holds the meeting, of a change by what changes. */
	if (remove) {
		if ((marks & CE_TELLS_DELETE) == 0U)
			return;
		tell->what = hosts ? CAL_TELL_CANCEL : CAL_TELL_DECLINE;
		if (tell->what == CAL_TELL_DECLINE)
			tell->quiet = (can & quiet) != 0U;
	} else if ((fields & ~CE_F_ALARMS) != 0U && (marks & CE_TELLS_CHANGE) != 0U) {
		tell->what = CAL_TELL_CHANGE;
	} else if ((fields & CE_F_ALARMS) != 0U && (marks & CE_TELLS_ALARM) != 0U) {
		tell->what = CAL_TELL_ALARM;
	} else {
		return;
	}

	/* The others it reaches. */
	tell->people = ask_people(group, only);
}

/*
 * Writes the words of the CE_MORE_* marks, with the list's separator, cut
 * at a word with an ellipsis when the room is too small.
 */
size_t
cal_more_words(
	unsigned more,
	char *text,
	size_t room)
{
	const char *separator;
	const char *word;
	size_t length;
	size_t tail;
	size_t used;
	size_t at;
	size_t count;

	if (room == 0U)
		return 0U;
	text[0] = '\0';
	used = 0U;
	count = sizeof(ask_more_words) / sizeof(ask_more_words[0]);
	more &= (1U << count) - 1U;

	/* Each mark's word, while it and the ellipsis a later one may need fit. */
	for (at = 0U; at < count; at++) {
		if ((more & (1U << at)) == 0U)
			continue;
		word = kl_tr(ask_more_words[at]);
		separator = "";
		if (used != 0U)
			separator = kl_tr(", ");
		length = strlen(separator) + strlen(word);
		tail = 0U;
		if ((more >> (at + 1U)) != 0U)
			tail = strlen(ASK_ELLIPSIS);
		if (used + length + tail >= room) {
			ask_add(text, room, &used, ASK_ELLIPSIS);
			break;
		}
		ask_add(text, room, &used, separator);
		ask_add(text, room, &used, word);
	}

	return used;
}

/*
 * Draws the question page from top: how far a change of a series reaches,
 * what a new repeat does not take over, or who is told.  Returns the id of
 * the button pressed, 0 for none.
 */
uint32_t
cal_ask_page(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	int *end)
{
	const char *heading;
	uint32_t pressed;
	int y;

	/* The heading: of the event for who is told and an answer, of the series else. */
	y = top + 22;
	if (view->edit_confirm == CAL_ASK_TELL || view->edit_confirm == CAL_ASK_ANSWER)
		heading = view->edit.title;
	else if (view->edit_confirm == CAL_ASK_DELETE)
		heading = kl_tr("Delete a repeating event");
	else
		heading = kl_tr("Change a repeating event");
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + 4, y, heading, 16U, 1, area->width - 8, style->theme->text);
	y += 26;

	/* The question and its buttons. */
	if (view->edit_confirm == CAL_ASK_TELL)
		pressed = ask_tell_page(view, ui, style, area, y, end);
	else if (view->edit_confirm == CAL_ASK_ANSWER)
		pressed = ask_answer_page(ui, style, area, y, end);
	else if (view->edit_confirm == CAL_ASK_LOST)
		pressed = ask_lost_page(view, ui, style, area, y, end);
	else
		pressed = ask_reach_page(view, ui, style, area, y, end);

	return pressed;
}

/* The turn of a name as it was changed on its own, else the master. */
static const struct ce_event *
ask_turn(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	for (at = 0U; at < group->change_count && name[0] != '\0'; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			return group->changes[at];
	}

	return group->master;
}

/* The master, the changed turns and the spread turns, by index; NULL past them. */
static const struct ce_event *
ask_part(
	const struct ce_group *group,
	size_t index)
{
	if (index == 0U)
		return group->master;
	index--;
	if (index < group->change_count)
		return group->changes[index];
	index -= group->change_count;
	if (index < group->turn_count)
		return group->turns[index];

	return NULL;
}

/* Tells whether the meeting is the account's own at this event. */
static int
ask_hosts(
	const struct ce_event *event)
{
	size_t at;

	if (event->answer == CE_ANSWER_HOST)
		return 1;
	for (at = 0U; at < event->person_count; at++) {
		if (event->people[at].self && event->people[at].host)
			return 1;
	}

	return 0;
}

/*
 * The others with an address, each once: of one event, or (only NULL) of
 * every part of the series.  The core counts those without an address as
 * one, which is taken off.
 */
static size_t
ask_people(
	const struct ce_group *group,
	const struct ce_event *only)
{
	const struct ce_event *event;
	struct ce_group one;
	size_t people;
	size_t index;
	int unaddressed;

	/* A group of one event, to count that event alone. */
	if (only != NULL) {
		memset(&one, 0, sizeof(one));
		one.master = (struct ce_event *)only;
		group = &one;
	}
	people = ce_group_people(group);

	/* Whether one of those counted has no address. */
	unaddressed = 0;
	for (index = 0U; !unaddressed; index++) {
		event = ask_part(group, index);
		if (event == NULL)
			break;
		unaddressed = ask_unaddressed(event);
	}
	if (unaddressed && people != 0U)
		people--;

	return people;
}

/* Tells whether another in the event has no address. */
static int
ask_unaddressed(
	const struct ce_event *event)
{
	const char *mail;
	size_t at;

	for (at = 0U; at < event->person_count; at++) {
		mail = event->people[at].mail;
		if (!event->people[at].self && (mail == NULL || mail[0] == '\0'))
			return 1;
	}

	return 0;
}

/* Adds a piece to a text where it fits whole. */
static void
ask_add(
	char *text,
	size_t room,
	size_t *used,
	const char *piece)
{
	size_t length;

	length = strlen(piece);
	if (*used + length >= room)
		return;
	memcpy(text + *used, piece, length + 1U);
	*used += length;
}

/* How often a series repeats, and the reaches offered, the first of them the one to take. */
static uint32_t
ask_reach_page(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int *end)
{
	static const char *const labels[3] = { "This Event", "This and Later Events", "All Events" };
	static const uint32_t ids[3] = { CAL_ID_EDIT_ONE, CAL_ID_EDIT_LATER, CAL_ID_EDIT_DELETE_ALL };
	const struct ce_group *group;
	const char *question;
	struct kl_rect button;
	char line[160];
	unsigned frequency;
	unsigned reach;
	uint32_t pressed;
	uint32_t clicked;
	uint32_t flags;
	int x;
	int i;

	/* The event and how often it repeats. */
	x = area->x + 4;
	group = view->edit_group;
	frequency = 0U;
	if (group != NULL && group->rule_count == 1U)
		frequency = group->rules[0].freq;
	(void)kl_tr_format(line, sizeof(line), ask_repeats_words(frequency), view->edit.title, NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y, line, 12U, 0, area->width - 8, style->theme->text_secondary);
	y += 20;
	question = kl_tr("How much of it should change?");
	if (view->edit_confirm == CAL_ASK_DELETE)
		question = kl_tr("How much of it should be deleted?");
	(void)kl_text_draw_fit(style->text, style->canvas, x, y, question, 12U, 0, area->width - 8, style->theme->text_secondary);
	y += 16;

	/* The reaches offered. */
	button.x = x;
	button.y = y;
	button.width = area->width - 8;
	button.height = ASK_BUTTON;
	pressed = 0U;
	flags = KL_BUTTON_PRIMARY;
	for (i = 0; i < 3; i++) {
		reach = (unsigned)i + CE_REACH_ONE;
		if ((view->edit_offer & (1U << reach)) == 0U)
			continue;
		clicked = ask_button(ui, style, ids[i], &button, kl_tr(labels[i]), flags);
		flags = 0U;
		if (clicked != 0U)
			pressed = clicked;
	}
	clicked = ask_button(ui, style, CAL_ID_EDIT_KEEP, &button, kl_tr("Cancel"), 0U);
	if (clicked != 0U)
		pressed = clicked;
	*end = button.y;

	return pressed;
}

/* What a new repeat does not take over, and whether to go on. */
static uint32_t
ask_lost_page(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int *end)
{
	struct kl_rect button;
	char line[ASK_LINE];
	char words[ASK_LINE];
	char number[24];
	unsigned more;
	uint32_t pressed;
	uint32_t clicked;
	size_t length;
	int later;
	int x;

	/* The changed and removed turns lost; an account's later turns go back to their usual day. */
	x = area->x + 4;
	later = view->edit_foreign && view->edit_reach == CE_REACH_LATER;
	(void)snprintf(number, sizeof(number), "%u", view->edit_lost_changed);
	if (view->edit_lost_changed != 0U && later) {
		(void)kl_tr_format(line, sizeof(line), kl_trn("{1} changed event will go back to its usual day and words.", "{1} changed events will go back to their usual day and words.", view->edit_lost_changed), number, NULL);
		y = editor_wrap(style, x, y, area->width - 8, y + 5 * 18, line, 12U, style->theme->text_secondary) + 2;
	} else if (view->edit_lost_changed != 0U) {
		(void)kl_tr_format(line, sizeof(line), kl_trn("{1} changed event will lose its changes.", "{1} changed events will lose their changes.", view->edit_lost_changed), number, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, x, y, line, 12U, 0, area->width - 8, style->theme->text_secondary);
		y += 20;
	}
	if (view->edit_lost_gone != 0U) {
		(void)snprintf(number, sizeof(number), "%u", view->edit_lost_gone);
		(void)kl_tr_format(line, sizeof(line), kl_trn("{1} deleted event will not carry over.", "{1} deleted events will not carry over.", view->edit_lost_gone), number, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, x, y, line, 12U, 0, area->width - 8, style->theme->text_secondary);
		y += 20;
	}

	/* The things of an account's series that the new one does not take. */
	more = 0U;
	if (later)
		more = view->edit_group->master->more;
	length = cal_more_words(more, words, sizeof(words));
	if (length != 0U) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("These do not carry over to the new repeat: {1}"), words, NULL);
		y = editor_wrap(style, x, y, area->width - 8, y + 8 * 18, line, 12U, style->theme->text_secondary) + 2;
	}

	/* Go on, or back to the fields. */
	button.x = x;
	button.y = y + 4;
	button.width = area->width - 8;
	button.height = ASK_BUTTON;
	pressed = ask_button(ui, style, CAL_ID_EDIT_CONTINUE, &button, kl_tr("Continue"), KL_BUTTON_PRIMARY);
	clicked = ask_button(ui, style, CAL_ID_EDIT_KEEP, &button, kl_tr("Cancel"), 0U);
	if (clicked != 0U)
		pressed = clicked;
	*end = button.y;

	return pressed;
}

/* Asks for which turns of a series an answer is; returns the button pressed. */
static uint32_t
ask_answer_page(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int *end)
{
	struct kl_rect button;
	uint32_t pressed;
	uint32_t clicked;
	int x;

	/* The question. */
	x = area->x + 4;
	(void)kl_text_draw_fit(style->text, style->canvas, x, y, kl_tr("Answer for"), 13U, 0, area->width - 8, style->theme->text);
	y += 16;

	/* This turn, every turn, or back. */
	button.x = x;
	button.y = y;
	button.width = area->width - 8;
	button.height = ASK_BUTTON;
	pressed = ask_button(ui, style, CAL_ID_EDIT_ANSWER_ONE, &button, kl_tr("This Event Only"), KL_BUTTON_PRIMARY);
	clicked = ask_button(ui, style, CAL_ID_EDIT_ANSWER_ALL, &button, kl_tr("All Events"), 0U);
	if (clicked != 0U)
		pressed = clicked;
	clicked = ask_button(ui, style, CAL_ID_EDIT_KEEP, &button, kl_tr("Cancel"), 0U);
	if (clicked != 0U)
		pressed = clicked;
	*end = button.y;

	return pressed;
}

/* Who is told, and the ways to go on. */
static uint32_t
ask_tell_page(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int *end)
{
	const struct cal_tell *tell;
	struct kl_rect button;
	char line[ASK_LINE];
	uint32_t pressed;
	uint32_t clicked;
	int x;

	/* The question. */
	x = area->x + 4;
	tell = &view->edit_question;
	ask_sentence(tell, line, sizeof(line));
	y = editor_wrap(style, x, y, area->width - 8, y + 8 * 18, line, 13U, style->theme->text) + 2;

	/* To go on: the change, or the removal with others told or not. */
	button.x = x;
	button.y = y;
	button.width = area->width - 8;
	button.height = ASK_BUTTON;
	clicked = 0U;
	if (tell->what == CAL_TELL_CHANGE || tell->what == CAL_TELL_ALARM) {
		pressed = ask_button(ui, style, CAL_ID_EDIT_CONTINUE, &button, kl_tr("Continue"), KL_BUTTON_PRIMARY);
	} else if (tell->what == CAL_TELL_DECLINE && tell->quiet) {
		pressed = ask_button(ui, style, CAL_ID_EDIT_TELL, &button, kl_tr("Tell and Delete"), KL_BUTTON_PRIMARY);
		clicked = ask_button(ui, style, CAL_ID_EDIT_QUIET, &button, kl_tr("Delete Without Telling"), 0U);
	} else {
		pressed = ask_button(ui, style, CAL_ID_EDIT_TELL, &button, kl_tr("Delete"), 0U);
	}
	if (clicked != 0U)
		pressed = clicked;
	clicked = ask_button(ui, style, CAL_ID_EDIT_KEEP, &button, kl_tr("Cancel"), 0U);
	if (clicked != 0U)
		pressed = clicked;
	*end = button.y;

	return pressed;
}

/* The sentence of who is told; others counted by none are "other people". */
static void
ask_sentence(
	const struct cal_tell *tell,
	char *line,
	size_t room)
{
	char number[24];

	(void)snprintf(number, sizeof(number), "%zu", tell->people);
	if (tell->what == CAL_TELL_ALARM)
		(void)snprintf(line, room, "%s", kl_tr("The people invited may be told about this change."));
	else if (tell->what == CAL_TELL_DECLINE)
		(void)snprintf(line, room, "%s", kl_tr("The organizer may be told that you will not attend."));
	else if (tell->people == 0U)
		(void)snprintf(line, room, "%s", kl_tr("Other people will be told."));
	else if (tell->what == CAL_TELL_CANCEL)
		(void)kl_tr_format(line, room, kl_trn("{1} person will be told that this event is canceled.", "{1} people will be told that this event is canceled.", (unsigned long)tell->people), number, NULL);
	else
		(void)kl_tr_format(line, room, kl_trn("{1} person will be told about this change.", "{1} people will be told about this change.", (unsigned long)tell->people), number, NULL);
}

/* Draws one button of the page and moves to the next place; its id when pressed, else 0. */
static uint32_t
ask_button(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	struct kl_rect *button,
	const char *label,
	uint32_t flags)
{
	int clicked;

	clicked = kl_button(ui, style, id, button, label, flags);
	button->y += ASK_STEP;
	if (!clicked)
		return 0U;

	return id;
}

/* The sentence that tells how often the event repeats, {1} being its title. */
static const char *
ask_repeats_words(
	unsigned frequency)
{
	switch (frequency) {
	case CE_FREQ_DAILY:
		return kl_tr("\"{1}\" repeats every day.");
	case CE_FREQ_WEEKLY:
		return kl_tr("\"{1}\" repeats every week.");
	case CE_FREQ_MONTHLY:
		return kl_tr("\"{1}\" repeats every month.");
	case CE_FREQ_YEARLY:
		return kl_tr("\"{1}\" repeats every year.");
	default:
		return kl_tr("\"{1}\" repeats.");
	}
}
