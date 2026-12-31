/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The details of one server (view-detail.h): its name, the state of its
 * connection, and the line of trouble the window said about it.
 */

#include "userland/desktop/remotefiles/view-detail.h"

#include "userland/desktop/remotefiles/view-text.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The panel's parts: the inner margin and the space between them. */
#define DETAIL_PAD		20
#define DETAIL_GAP		8

/* The text sizes. */
#define DETAIL_TEXT_NAME	20U
#define DETAIL_TEXT_STATE	14U

/* The room of the name's line. */
#define DETAIL_NAME_HEIGHT	30

/* What the details keep between frames: the registration they drew last. */
struct rf_detail {
	char id[RF_SERVER_ID_SIZE];
};

static const char *detail_state(struct rf_client *client, const struct rf_client_server *server);
static kl_color detail_state_color(const struct kl_theme *theme, const struct rf_client_server *server);

/*
 * Makes the details' state.
 */
int
rf_detail_open(
	struct rf_detail **detail)
{
	struct rf_detail *made;

	/* The state is small and starts empty. */
	made = calloc(1U, sizeof(*made));
	*detail = made;
	if (made == NULL)
		return ENOMEM;

	/* Succeeded. */
	return 0;
}

/*
 * Lets go of the details' state.
 */
void
rf_detail_close(
	struct rf_detail *detail)
{
	/* Nothing else is held. */
	free(detail);
}

/*
 * Draws the details of a server, or what stands there without one.
 */
int
rf_detail_draw(
	struct rf_detail *detail,
	struct rf_draw *draw,
	const struct kl_rect *place,
	struct rf_client *client,
	const struct rf_client_server *server,
	const char *trouble,
	struct rf_view_wish *wish)
{
	const struct kl_style *style;
	const struct kl_theme *theme;
	enum rf_client_state state;
	const char *words;
	int baseline;
	int width;
	int x;
	int y;

	/* The choices of the panel come with its buttons. */
	(void)wish;
	style = draw->style;
	theme = style->theme;
	x = place->x + DETAIL_PAD;
	y = place->y + DETAIL_PAD;
	width = place->width - 2 * DETAIL_PAD;

	/* Without a server, that there is none yet, or that the daemon is on its way. */
	if (server == NULL) {
		detail->id[0] = '\0';
		words = kl_tr("No servers yet");
		state = rf_client_state(client);
		if (state == RF_CLIENT_STARTING)
			words = kl_tr("Starting...");
		(void)rf_text_wrapped(style, x, y, width, words, DETAIL_TEXT_NAME, 1, theme->text, 1);
		return 0;
	}
	memcpy(detail->id, server->entry.id, sizeof(detail->id));

	/* The server's name. */
	baseline = kl_text_center(DETAIL_TEXT_NAME, y, DETAIL_NAME_HEIGHT);
	(void)kl_text_draw_fit(style->text, style->canvas, x, baseline, server->entry.name, DETAIL_TEXT_NAME, 1, width, theme->text);
	y += DETAIL_NAME_HEIGHT + DETAIL_GAP;

	/* Where its connection stands. */
	words = detail_state(client, server);
	y = rf_text_wrapped(style, x, y, width, words, DETAIL_TEXT_STATE, 0, detail_state_color(theme, server), 1);

	/* What the window said went wrong. */
	if (trouble != NULL && trouble[0] != '\0') {
		y += DETAIL_GAP;
		(void)rf_text_wrapped(style, x, y, width, trouble, DETAIL_TEXT_STATE, 0, theme->danger, 1);
	}

	/* Succeeded: nothing is chosen here yet. */
	return 0;
}

/* Gives the words of where a server's connection stands. */
static const char *
detail_state(
	struct rf_client *client,
	const struct rf_client_server *server)
{
	enum rf_client_state state;
	const char *phase;
	int same;

	/* While the daemon is on its way, what is known of a connection is not yet. */
	state = rf_client_state(client);
	if (state == RF_CLIENT_STARTING)
		return kl_tr("Starting...");

	/* Each phase has its words. */
	phase = server->now.phase;
	same = strcmp(phase, "connected");
	if (same == 0)
		return kl_tr("Connected");
	same = strcmp(phase, "connecting");
	if (same == 0)
		return kl_tr("Connecting...");
	same = strcmp(phase, "offline");
	if (same == 0)
		return kl_tr("Offline");
	same = strcmp(phase, "question");
	if (same == 0)
		return kl_tr("Needs an answer");

	/* A connection the user gave up reads as not connected. */
	same = strcmp(phase, "failed");
	if (same == 0) {
		same = strcmp(server->now.error, "canceled");
		if (same != 0)
			return kl_tr("Could not connect");
	}

	/* Succeeded: not connected. */
	return kl_tr("Not connected");
}

/* Gives the colour of the state's words. */
static kl_color
detail_state_color(
	const struct kl_theme *theme,
	const struct rf_client_server *server)
{
	int same;

	/* Good news. */
	same = strcmp(server->now.phase, "connected");
	if (same == 0)
		return theme->good;

	/* Bad news, unless the user gave the connection up. */
	same = strcmp(server->now.phase, "failed");
	if (same == 0) {
		same = strcmp(server->now.error, "canceled");
		if (same != 0)
			return theme->bad;
	}

	/* Succeeded: the quiet ink. */
	return theme->text_secondary;
}
