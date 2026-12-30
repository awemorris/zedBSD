/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The meeting's part of the editor, under an account's event with others:
 * who invites, the buttons that answer, the host, how many said what and the
 * first of the others, with a page of them all.  The answers are marked by
 * a check, "?", a cross and a dot, not by color alone.  The presses go to
 * the editor (editor.c), which makes the wish.
 */

#include "calendar.h"
#include "editor.h"
#include "labels.h"
#include "meeting.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The others named on the event's page, and the room of a line. */
#define MEETING_SHOWN		6U
#define MEETING_LINE		512U
#define MEETING_NUMBER		24

/* A mark's room, a line's height, and the gap between two names in a row. */
#define MEETING_MARK		14
#define MEETING_ROW		18
#define MEETING_GAP		12

/* The answer buttons' height and the gap between them. */
#define MEETING_BUTTON		30
#define MEETING_SPACE		6

static int meeting_buttons(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int x, int y, int width, int top, uint64_t now_us);
static int meeting_chips(const struct kl_style *style, int x, int y, int width, const struct ce_person **people, size_t count);
static void meeting_mark(const struct kl_style *style, int x, int baseline, unsigned answer);

/*
 * Whether the event opened has a part for its people: an account's event
 * with someone besides the user.
 */
int
meeting_shown(
	const struct cal_view *view)
{
	const struct ce_event *values;
	size_t at;

	values = view->edit_values;
	if (!view->edit_foreign || values == NULL)
		return 0;
	for (at = 0U; at < values->person_count; at++) {
		if (!values->people[at].self)
			return 1;
	}

	/* Succeeded: others may be known to the service only. */
	return values->people_all > values->person_count;
}

/*
 * Whether the user may answer the event opened: invited, in a calendar that
 * can be written, to an event that takes an answer.
 */
int
meeting_answerable(
	const struct cal_view *view)
{
	struct cal_meeting meeting;

	if (!view->edit_foreign || view->edit_values == NULL || !view->edit_can_write)
		return 0;
	if ((view->edit_values->can & CE_CAN_ANSWER) == 0U)
		return 0;
	cal_meeting_of(view->edit_values, &meeting);

	/* Succeeded: one's own meeting takes no answer. */
	return !meeting.mine;
}

/*
 * Draws the people's part from y down and returns where it ends.
 */
int
meeting_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y,
	int top,
	uint64_t now_us)
{
	const struct ce_person *people[MEETING_SHOWN];
	struct cal_meeting meeting;
	struct kl_rect row;
	const char *host;
	const char *label;
	char line[MEETING_LINE];
	char first[MEETING_NUMBER];
	char second[MEETING_NUMBER];
	char third[MEETING_NUMBER];
	char fourth[MEETING_NUMBER];
	size_t listed;
	size_t shown;
	size_t rest;
	size_t counted;
	int invited;
	int clicked;
	int width;
	int x;

	x = area->x + 4;
	width = area->width - 8;
	cal_meeting_of(view->edit_values, &meeting);
	host = NULL;
	if (meeting.host != NULL)
		host = cal_person_name(meeting.host);

	/* Who invites, or the people, under a line. */
	kl_canvas_line(style->canvas, (float)x, (float)y + 4.0f, (float)(x + width), (float)y + 4.0f, 1.0f, style->theme->separator);
	invited = !meeting.mine && (view->edit_values->can & CE_CAN_ANSWER) != 0U;
	if (invited && host != NULL)
		(void)kl_tr_format(line, sizeof(line), kl_tr("Invitation from {1}"), host, NULL);
	else
		(void)snprintf(line, sizeof(line), "%s", kl_tr("People"));
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 24, line, 13U, 1, width, style->theme->text);
	y += 32;

	/* The answers, where one may be given. */
	y = meeting_buttons(view, ui, style, x, y, width, top, now_us);

	/* The host. */
	if (host != NULL) {
		label = kl_tr("Organizer");
		cal_label_draw(style, x, y + 13, label, 12U, 0, style->theme->text_secondary);
		counted = (size_t)kl_text_width(style->text, label, strlen(label), 12U, 0) + 12U;
		if (counted < 72U)
			counted = 72U;
		(void)kl_text_draw_fit(style->text, style->canvas, x + (int)counted, y + 13, host, 12U, 0, width - (int)counted, style->theme->text);
		y += MEETING_ROW + 2;
	}

	/* How many of the others said what. */
	counted = meeting.yes + meeting.maybe + meeting.no + meeting.none;
	if (counted != 0U) {
		(void)snprintf(first, sizeof(first), "%zu", meeting.yes);
		(void)snprintf(second, sizeof(second), "%zu", meeting.maybe);
		(void)snprintf(third, sizeof(third), "%zu", meeting.no);
		(void)snprintf(fourth, sizeof(fourth), "%zu", meeting.none);
		(void)kl_tr_format(line, sizeof(line), kl_tr("Going {1}, Maybe {2}, Not going {3}, No answer {4}"), first, second, third, fourth, NULL);
		y = editor_wrap(style, x, y + 13, width, y + 13 + 4 * MEETING_ROW, line, 12U, style->theme->text_secondary) - 13 + 2;
	}

	/* The first of the others by name. */
	listed = cal_meeting_order(view->edit_values, people, MEETING_SHOWN);
	shown = listed;
	if (shown > MEETING_SHOWN)
		shown = MEETING_SHOWN;
	y = meeting_chips(style, x, y, width, people, shown);

	/* The row to the page of them all, where there are more. */
	rest = listed - shown + meeting.unseen;
	if (rest != 0U) {
		row.x = x;
		row.y = y;
		row.width = width;
		row.height = 28;
		clicked = kl_button(ui, style, CAL_ID_EDIT_PEOPLE, &row, "", KL_BUTTON_QUIET);
		(void)snprintf(first, sizeof(first), "%zu", rest);
		(void)kl_tr_format(line, sizeof(line), kl_tr("and {1} more"), first, NULL);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 4, y + 19, line, 12U, 0, width - 24, style->theme->text);
		(void)kl_text_draw(style->text, style->canvas, x + width - 14, y + 19, "\xe2\x80\xba", strlen("\xe2\x80\xba"), 15U, 0, style->theme->text_secondary);
		editor_reveal(view, ui, CAL_ID_EDIT_PEOPLE, &row, top, now_us);
		if (clicked)
			editor_meeting_pressed(view, ui, CAL_ID_EDIT_PEOPLE, now_us);
		y += 32;
	}

	return y + 4;
}

/*
 * Draws the list of all the others from y down and returns where it ends.
 */
int
meeting_page(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area,
	int y)
{
	const struct ce_person **people;
	struct cal_meeting meeting;
	const char *name;
	char line[MEETING_LINE];
	char number[MEETING_NUMBER];
	size_t listed;
	size_t at;
	int width;
	int x;

	x = area->x + 4;
	width = area->width - 8;
	if (view->edit_values == NULL)
		return y;

	/* Every one with a name or an address, by their answers. */
	listed = view->edit_values->person_count;
	people = NULL;
	if (listed != 0U)
		people = calloc(listed, sizeof(*people));
	if (people != NULL) {
		listed = cal_meeting_order(view->edit_values, people, listed);
		for (at = 0U; at < listed; at++) {
			name = cal_person_name(people[at]);
			meeting_mark(style, x, y + 15, people[at]->answer);
			(void)kl_text_draw_fit(style->text, style->canvas, x + MEETING_MARK + 4, y + 15, name, 13U, 0, width - MEETING_MARK - 4, style->theme->text);
			y += 24;
		}
		free(people);
	}

	/* Those the service keeps to itself. */
	cal_meeting_of(view->edit_values, &meeting);
	if (meeting.unseen != 0U) {
		(void)snprintf(number, sizeof(number), "%zu", meeting.unseen);
		(void)kl_tr_format(line, sizeof(line), kl_trn("{1} more person is not shown.", "{1} more people are not shown.", (unsigned long)meeting.unseen), number, NULL);
		y = editor_wrap(style, x, y + 15, width, y + 15 + 4 * MEETING_ROW, line, 12U, style->theme->text_secondary) - 15 + 4;
	}

	return y;
}

/* Draws the three answers, the current one in the accent, where one may be given; returns where the next part begins. */
static int
meeting_buttons(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int x,
	int y,
	int width,
	int top,
	uint64_t now_us)
{
	static const char *const labels[3] = { "Going", "Maybe", "Not Going" };
	static const unsigned answers[3] = { CE_ANSWER_YES, CE_ANSWER_MAYBE, CE_ANSWER_NO };
	struct kl_rect button;
	struct kl_ui *pressable;
	uint32_t flags;
	uint32_t id;
	int answerable;
	int clicked;
	int i;

	answerable = meeting_answerable(view);
	if (!answerable)
		return y;

	/* None is pressed while an answer is being put. */
	pressable = view->edit_waits ? NULL : ui;
	button.x = x;
	button.y = y;
	button.width = (width - 2 * MEETING_SPACE) / 3;
	button.height = MEETING_BUTTON;
	for (i = 0; i < 3; i++) {
		id = CAL_ID_EDIT_ANSWER + (uint32_t)i;
		flags = 0U;
		if (view->edit_values->answer == answers[i])
			flags = KL_BUTTON_PRIMARY;
		clicked = kl_button(pressable, style, id, &button, kl_tr(labels[i]), flags);
		editor_reveal(view, ui, id, &button, top, now_us);
		if (clicked)
			editor_meeting_pressed(view, ui, id, now_us);
		button.x += button.width + MEETING_SPACE;
	}

	return y + MEETING_BUTTON + 10;
}

/* Draws names with their marks in rows; returns where the next part begins. */
static int
meeting_chips(
	const struct kl_style *style,
	int x,
	int y,
	int width,
	const struct ce_person **people,
	size_t count)
{
	const char *name;
	size_t at;
	int chip;
	int room;
	int cx;

	if (count == 0U)
		return y;

	/* Each name after the one before, on a new row when it does not fit. */
	cx = x;
	room = width - MEETING_MARK;
	for (at = 0U; at < count; at++) {
		name = cal_person_name(people[at]);
		chip = kl_text_width(style->text, name, strlen(name), 12U, 0);
		if (chip > room)
			chip = room;
		chip += MEETING_MARK;
		if (cx > x && cx + chip > x + width) {
			cx = x;
			y += MEETING_ROW;
		}
		meeting_mark(style, cx, y + 13, people[at]->answer);
		(void)kl_text_draw_fit(style->text, style->canvas, cx + MEETING_MARK, y + 13, name, 12U, 0, chip - MEETING_MARK, style->theme->text);
		cx += chip + MEETING_GAP;
	}

	return y + MEETING_ROW + 4;
}

/* Draws the mark of an answer left of a name whose baseline is given. */
static void
meeting_mark(
	const struct kl_style *style,
	int x,
	int baseline,
	unsigned answer)
{
	const char *mark;
	float middle;

	/* A check, as the sidebar's boxes have it. */
	if (answer == CE_ANSWER_YES) {
		middle = (float)baseline - 4.0f;
		kl_canvas_line(style->canvas, (float)x + 1.0f, middle, (float)x + 4.0f, middle + 3.0f, 1.5f, style->theme->text);
		kl_canvas_line(style->canvas, (float)x + 4.0f, middle + 3.0f, (float)x + 9.0f, middle - 3.0f, 1.5f, style->theme->text);
		return;
	}

	/* The others by a letter. */
	mark = "\xc2\xb7";
	if (answer == CE_ANSWER_MAYBE)
		mark = "?";
	else if (answer == CE_ANSWER_NO)
		mark = "\xc3\x97";
	(void)kl_text_draw(style->text, style->canvas, x + 2, baseline, mark, strlen(mark), 12U, 1, style->theme->text_secondary);
}
