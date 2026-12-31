/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of the servers (view-list.h): the panel's title, Add Server, and
 * a row for each server by its name, with its state under it, and a row for
 * the one being made.  The row chosen has a pale ground with a band of the
 * accent at its left.  When the daemon did not start, a line over the rows
 * says so, as a narrow window shows the list alone.
 */

#include "userland/desktop/remotefiles/view-list.h"

#include "userland/desktop/remotefiles/view-text.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The panel's parts: the inner margin, the title's height, the button's distance from the top and the gap below it. */
#define LIST_PAD		12
#define LIST_TITLE_HEIGHT	28
#define LIST_GAP		8

/* A row's height, the column of the state's mark, its radius, and the band of the row chosen. */
#define LIST_ROW_HEIGHT		56
#define LIST_MARK_WIDTH		16
#define LIST_MARK_RADIUS	4.0f
#define LIST_BAND_WIDTH		4.0f

/* The text sizes. */
#define LIST_TEXT_TITLE		16U
#define LIST_TEXT_NAME		14U
#define LIST_TEXT_STATE		12U

/* The widgets' ids, apart from those of the other parts of the window. */
#define LIST_ID_ROWS		201U
#define LIST_ID_ADD		202U

/* The mark that stands before a state's words. */
enum list_mark {
	LIST_MARK_NONE,
	LIST_MARK_RING,
	LIST_MARK_GOOD,
	LIST_MARK_ASK,
	LIST_MARK_BAD
};

/* The list's state: the rows' selection and scroll. */
struct rf_list {
	struct kl_list rows;
};

static void list_row_words(const struct kl_style *style, struct rf_client *client, const struct rf_client_server *server, const struct kl_rect *row, kl_color ink);
static const char *list_state_words(struct rf_client *client, const struct rf_client_server *server, enum list_mark *mark);
static void list_mark_draw(const struct kl_style *style, enum list_mark mark, int x, int y);
static void list_order(const struct rf_client_server *servers, size_t count, size_t *order);
static int list_after(const struct rf_client_server *first, const struct rf_client_server *second);

/*
 * Makes the list's state.
 */
int
rf_list_open(
	struct rf_list **list)
{
	struct rf_list *made;
	int error;

	/* Nothing is made yet. */
	*list = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The rows' selection and scroll. */
	error = kl_list_init(&made->rows);
	if (error != 0) {
		free(made);
		return error;
	}
	*list = made;

	/* Succeeded: the list can be drawn. */
	return 0;
}

/*
 * Lets go of the list's state.
 */
void
rf_list_close(
	struct rf_list *list)
{
	/* Nothing was made. */
	if (list == NULL)
		return;

	/* The rows' scroll. */
	kl_list_release(&list->rows);
	free(list);
}

/*
 * Draws the list on its panel and tells what was chosen in it.
 */
int
rf_list_draw(
	struct rf_list *list,
	struct rf_draw *draw,
	const struct kl_rect *place,
	struct rf_client *client,
	const char *chosen,
	int making,
	char picked[RF_SERVER_ID_SIZE])
{
	const struct kl_style *style;
	const struct rf_client_server *servers;
	struct kl_theme theme;
	struct kl_style rows_style;
	struct kl_rect button;
	struct kl_rect rows;
	struct kl_rect row;
	kl_color ink;
	size_t order[RF_SERVERS_MOST];
	const char *name;
	long selected;
	size_t count;
	size_t offset;
	size_t first;
	size_t last;
	size_t index;
	unsigned changes;
	unsigned flags;
	enum rf_client_state state;
	int top;
	int broken;
	int pressed;
	int baseline;
	int same;

	/* Nothing is picked yet. */
	picked[0] = '\0';
	style = draw->style;

	/* The servers, in the order of their names. */
	servers = rf_client_servers(client, &count);
	if (count > RF_SERVERS_MOST)
		count = RF_SERVERS_MOST;
	list_order(servers, count, order);

	/* The panel's title. */
	baseline = kl_text_center(LIST_TEXT_TITLE, place->y + LIST_PAD, LIST_TITLE_HEIGHT);
	(void)kl_text_draw_fit(style->text, style->canvas, place->x + LIST_PAD + 4, baseline, kl_tr("Servers"), LIST_TEXT_TITLE, 1, place->width - 2 * LIST_PAD, style->theme->text);

	/* Add Server, off when the list cannot be read and so cannot be written. */
	button.x = place->x + LIST_PAD;
	button.y = place->y + LIST_PAD + LIST_TITLE_HEIGHT + LIST_GAP;
	button.width = place->width - 2 * LIST_PAD;
	button.height = style->theme->control_height;
	flags = 0U;
	broken = rf_client_broken(client);
	if (broken)
		flags = KL_BUTTON_DISABLED;
	pressed = kl_button(draw->ui, style, LIST_ID_ADD, &button, kl_tr("Add Server"), flags);

	/* The row of a new server comes first while it is made. */
	offset = 0U;
	if (making)
		offset = 1U;

	/* The row shown as selected: the one of the id chosen. */
	list->rows.selected = -1;
	if (making) {
		list->rows.selected = 0;
	} else {
		for (index = 0U; index < count; index++) {
			same = strcmp(servers[order[index]].entry.id, chosen);
			if (same == 0)
				list->rows.selected = (long)index;
		}
	}

	/* The rows' look: two lines, a pale ground on the one chosen with or without the keyboard. */
	theme = *style->theme;
	theme.row_height = LIST_ROW_HEIGHT;
	theme.accent = style->theme->selection;
	theme.accent_ink = style->theme->text;
	theme.selection_inactive = style->theme->selection;
	rows_style = *style;
	rows_style.theme = &theme;

	/* Why no server can be connected, when the daemon did not start. */
	top = button.y + button.height + LIST_GAP;
	state = rf_client_state(client);
	if (state == RF_CLIENT_ABSENT) {
		top = rf_text_wrapped(style, button.x + 4, top, button.width - 4, kl_tr("Remote Files did not start."), LIST_TEXT_STATE, 0, style->theme->bad, 1);
		top += LIST_GAP;
	}

	/* The rows, under the button to the foot of the panel. */
	rows.x = place->x + LIST_PAD;
	rows.y = top;
	rows.width = place->width - 2 * LIST_PAD + LIST_GAP;
	rows.height = place->y + place->height - LIST_PAD - rows.y;
	if (rows.height < 0)
		rows.height = 0;
	changes = kl_list_begin(draw->ui, &rows_style, LIST_ID_ROWS, &rows, &list->rows, count + offset, &first, &last);
	for (index = first; index < last; index++) {
		/* The row's ground, then the band of the one chosen and its words. */
		changes |= kl_list_row(draw->ui, &rows_style, LIST_ID_ROWS, &rows, &list->rows, index, &row, &ink);
		selected = list->rows.selected;
		if ((long)index == selected)
			kl_canvas_round(style->canvas, (float)row.x, (float)row.y + 2.0f, LIST_BAND_WIDTH, (float)row.height - 4.0f, LIST_BAND_WIDTH * 0.5f, style->theme->accent);
		if (making && index == 0U) {
			name = kl_tr("New Server");
			baseline = kl_text_center(LIST_TEXT_NAME, row.y, row.height);
			(void)kl_text_draw_fit(style->text, style->canvas, row.x + LIST_PAD, baseline, name, LIST_TEXT_NAME, 1, row.width - 2 * LIST_PAD, ink);
		} else {
			list_row_words(style, client, &servers[order[index - offset]], &row, ink);
		}
	}
	kl_list_end(draw->ui, style, &rows, &list->rows);

	/* Add Server asks for a new one. */
	if (pressed && !broken)
		return 2;

	/* No row was chosen. */
	if ((changes & (KL_LIST_SELECTED | KL_LIST_ACTIVATED | KL_LIST_TOUCHED)) == 0U)
		return 0;
	if (list->rows.selected < 0)
		return 0;

	/* The row of the new one stands for it. */
	if (making && list->rows.selected == 0)
		return 2;
	index = (size_t)list->rows.selected - offset;
	if (index >= count)
		return 0;
	(void)snprintf(picked, RF_SERVER_ID_SIZE, "%s", servers[order[index]].entry.id);

	/* A double click or tap, or Enter, activates the row. */
	if ((changes & KL_LIST_ACTIVATED) != 0U)
		return 3;

	/* Succeeded: the row was picked. */
	return 1;
}

/* Draws a row's two lines: the server's name, and the mark and words of its state. */
static void
list_row_words(
	const struct kl_style *style,
	struct rf_client *client,
	const struct rf_client_server *server,
	const struct kl_rect *row,
	kl_color ink)
{
	const char *words;
	enum list_mark mark;
	kl_color color;
	int baseline;
	int width;
	int x;

	/* The name, bold. */
	x = row->x + LIST_PAD;
	width = row->width - 2 * LIST_PAD;
	baseline = kl_text_center(LIST_TEXT_NAME, row->y + 8, 22);
	(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, server->entry.name, LIST_TEXT_NAME, 1, width, ink);

	/* The state under it, in the colour of its news. */
	words = list_state_words(client, server, &mark);
	color = style->theme->text_secondary;
	if (mark == LIST_MARK_GOOD)
		color = style->theme->good;
	if (mark == LIST_MARK_BAD)
		color = style->theme->bad;
	list_mark_draw(style, mark, x, row->y + 30);
	baseline = kl_text_center(LIST_TEXT_STATE, row->y + 30, 20);
	(void)kl_text_draw_fit(style->text, style->canvas, x + LIST_MARK_WIDTH, baseline, words, LIST_TEXT_STATE, 0, width - LIST_MARK_WIDTH, color);
}

/* Gives the words and the mark of where a server's connection stands. */
static const char *
list_state_words(
	struct rf_client *client,
	const struct rf_client_server *server,
	enum list_mark *mark)
{
	enum rf_client_state state;
	const char *phase;
	int same;

	/* While the daemon is on its way, what is known of a connection is not yet. */
	*mark = LIST_MARK_NONE;
	state = rf_client_state(client);
	if (state == RF_CLIENT_STARTING)
		return kl_tr("Starting...");

	/* Connected, on the way there, or lost for now. */
	phase = server->now.phase;
	same = strcmp(phase, "connected");
	if (same == 0) {
		*mark = LIST_MARK_GOOD;
		return kl_tr("Connected");
	}
	same = strcmp(phase, "connecting");
	if (same == 0)
		return kl_tr("Connecting...");
	same = strcmp(phase, "offline");
	if (same == 0)
		return kl_tr("Offline");

	/* A question waits for the user. */
	same = strcmp(phase, "question");
	if (same == 0) {
		*mark = LIST_MARK_ASK;
		return kl_tr("Needs an answer");
	}

	/* A failure, unless the user gave the connection up. */
	same = strcmp(phase, "failed");
	if (same == 0) {
		same = strcmp(server->now.error, "canceled");
		if (same != 0) {
			*mark = LIST_MARK_BAD;
			return kl_tr("Could not connect");
		}
	}

	/* Succeeded: not connected. */
	*mark = LIST_MARK_RING;
	return kl_tr("Not connected");
}

/* Draws a state's mark in the line that starts at y: a ring, a dot or an exclamation. */
static void
list_mark_draw(
	const struct kl_style *style,
	enum list_mark mark,
	int x,
	int y)
{
	kl_color color;
	float centre_x;
	float centre_y;
	int baseline;

	/* The mark stands in the middle of the line. */
	centre_x = (float)x + LIST_MARK_RADIUS + 1.0f;
	centre_y = (float)y + 10.0f;
	switch (mark) {
	case LIST_MARK_RING:
		kl_canvas_ring(style->canvas, centre_x, centre_y, LIST_MARK_RADIUS, 1.5f, 1.0f, style->theme->text_secondary);
		break;
	case LIST_MARK_GOOD:
		kl_canvas_circle(style->canvas, centre_x, centre_y, LIST_MARK_RADIUS, style->theme->good);
		break;
	case LIST_MARK_ASK:
	case LIST_MARK_BAD:
		color = style->theme->text;
		if (mark == LIST_MARK_BAD)
			color = style->theme->bad;
		baseline = kl_text_center(LIST_TEXT_STATE, y, 20);
		(void)kl_text_draw_fit(style->text, style->canvas, x + 2, baseline, "!", LIST_TEXT_STATE, 1, LIST_MARK_WIDTH, color);
		break;
	case LIST_MARK_NONE:
		break;
	}
}

/* Lists the servers' places in the order of their names (ids decide between equal names). */
static void
list_order(
	const struct rf_client_server *servers,
	size_t count,
	size_t *order)
{
	size_t index;
	size_t at;
	int after;

	/* Each one goes in before those that come after it. */
	for (index = 0U; index < count; index++) {
		for (at = index; at > 0U; at--) {
			after = list_after(&servers[order[at - 1U]], &servers[index]);
			if (!after)
				break;
			order[at] = order[at - 1U];
		}
		order[at] = index;
	}
}

/* Tells whether the first server comes after the second. */
static int
list_after(
	const struct rf_client_server *first,
	const struct rf_client_server *second)
{
	int order;

	/* By name, without regard to case. */
	order = strcasecmp(first->entry.name, second->entry.name);
	if (order > 0)
		return 1;
	if (order < 0)
		return 0;

	/* Equal names are told apart by the id. */
	order = strcmp(first->entry.id, second->entry.id);
	if (order > 0)
		return 1;

	/* Succeeded: the first does not come after. */
	return 0;
}
