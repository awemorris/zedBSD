/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of the servers (view-list.h): the panel's title, Add Server, and
 * a row for each server by its name, with a row for the one being made.
 */

#include "userland/desktop/remotefiles/view-list.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The panel's parts: the inner margin, the title's height, the button's distance from the top and the gap below it. */
#define LIST_PAD		12
#define LIST_TITLE_HEIGHT	28
#define LIST_GAP		8

/* The text sizes. */
#define LIST_TEXT_TITLE		16U
#define LIST_TEXT_NAME		14U

/* The widgets' ids, apart from those of the other parts of the window. */
#define LIST_ID_ROWS		201U
#define LIST_ID_ADD		202U

/* The list's state: the rows' selection and scroll. */
struct rf_list {
	struct kl_list rows;
};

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
	const struct rf_client_server *server;
	struct kl_rect button;
	struct kl_rect rows;
	struct kl_rect row;
	kl_color ink;
	size_t order[RF_SERVERS_MOST];
	const char *name;
	size_t count;
	size_t offset;
	size_t first;
	size_t last;
	size_t index;
	unsigned changes;
	unsigned flags;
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

	/* The rows, under the button to the foot of the panel. */
	rows.x = place->x + LIST_PAD;
	rows.y = button.y + button.height + LIST_GAP;
	rows.width = place->width - 2 * LIST_PAD + LIST_GAP;
	rows.height = place->y + place->height - LIST_PAD - rows.y;
	if (rows.height < 0)
		rows.height = 0;
	changes = kl_list_begin(draw->ui, style, LIST_ID_ROWS, &rows, &list->rows, count + offset, &first, &last);
	for (index = first; index < last; index++) {
		/* The row's ground, then the name over it. */
		changes |= kl_list_row(draw->ui, style, LIST_ID_ROWS, &rows, &list->rows, index, &row, &ink);
		if (making && index == 0U) {
			name = kl_tr("New Server");
		} else {
			server = &servers[order[index - offset]];
			name = server->entry.name;
		}
		baseline = kl_text_center(LIST_TEXT_NAME, row.y, row.height);
		(void)kl_text_draw_fit(style->text, style->canvas, row.x + LIST_PAD, baseline, name, LIST_TEXT_NAME, 0, row.width - 2 * LIST_PAD, ink);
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
