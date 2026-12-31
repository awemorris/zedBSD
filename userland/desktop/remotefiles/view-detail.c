/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The details of one server (view-detail.h).  From the top: its name, where
 * its connection stands, why it did not work, the buttons of the connection,
 * where it is (its address, its folder, the free space), the two switches,
 * and Edit and Remove.  What does not fit on the panel scrolls.  Without a
 * server to show, the panel says why: the list cannot be read, the daemon did
 * not come, or there is none yet.  While the server asks something, its card
 * (ask.h) stands where the reason would.
 *
 * The parts are laid out twice a frame: once to measure them for the scroll,
 * once to draw them; only the drawing pass takes input.
 */

#include "userland/desktop/remotefiles/view-detail.h"

#include "userland/desktop/remotefiles/ask.h"
#include "userland/desktop/remotefiles/view-text.h"
#include "userland/desktop/remotefiles/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The panel's parts: the inner margin, the space between parts and between buttons. */
#define DETAIL_PAD		20
#define DETAIL_GAP		8
#define DETAIL_PART_GAP		16
#define DETAIL_BUTTON_GAP	8

/* Below this inner width labels go above their values and the buttons stand one under another. */
#define DETAIL_STACKED		420

/* The room of the name's line, the column of the state's mark and its radius, and the card's inner margin. */
#define DETAIL_NAME_HEIGHT	30
#define DETAIL_MARK_WIDTH	18
#define DETAIL_MARK_RADIUS	5.0f
#define DETAIL_CARD_PAD		12

/* The space between a label and its value, and the disclosure's mark in the Details button. */
#define DETAIL_LABEL_GAP	16
#define DETAIL_DISCLOSURE	14

/* The text sizes. */
#define DETAIL_TEXT_NAME	20U
#define DETAIL_TEXT_STATE	14U
#define DETAIL_TEXT_BODY	14U
#define DETAIL_TEXT_NOTE	12U

/* The room of a reason and of an address or a folder. */
#define DETAIL_REASON		1024U
#define DETAIL_VALUE		2048U

/* The folder of the servers under the home folder, for a server that is not shown yet. */
#define DETAIL_SERVERS		"~/Servers/"

/* What the panel's choices give the view. */
#define DETAIL_NOTHING		0
#define DETAIL_EDIT		1
#define DETAIL_NEW		2

/* The widgets' ids, apart from those of the other parts of the window. */
#define DETAIL_ID_SCROLL	301U
#define DETAIL_ID_OPEN		302U
#define DETAIL_ID_CONNECT	303U
#define DETAIL_ID_DISCONNECT	304U
#define DETAIL_ID_CANCEL	305U
#define DETAIL_ID_DETAILS	307U
#define DETAIL_ID_EDIT		308U
#define DETAIL_ID_REMOVE	309U
#define DETAIL_ID_AUTOMATIC	310U
#define DETAIL_ID_REMEMBER	311U
#define DETAIL_ID_ADD		312U
#define DETAIL_ID_TRY		313U
#define DETAIL_ID_GUEST		314U

/* The mark that stands before the state's words. */
enum detail_mark {
	DETAIL_MARK_NONE,
	DETAIL_MARK_RING,
	DETAIL_MARK_GOOD,
	DETAIL_MARK_ASK,
	DETAIL_MARK_BAD
};

/* One button of a row, and whether it was pressed. */
struct detail_choice {
	uint32_t id;
	const char *label;
	unsigned flags;
	int pressed;
};

/* One pass over the panel's parts: where the next one goes, and whether it is drawn. */
struct detail_layout {
	struct rf_draw *draw;
	const struct kl_style *style;
	const struct kl_rect *view;	/* the panel, above whose top a widget takes no press */
	int x;
	int y;
	int width;
	int stacked;
	int drawing;
};

/*
 * What the details keep between frames: the server they showed last, the
 * scroll, whether the server's words are open, and a switch's new value while
 * the list does not show it yet (-1 for none).
 */
struct rf_detail {
	char id[RF_SERVER_ID_SIZE];
	struct kl_scroll scroll;
	int details_open;
	int pending_automatic;
	int pending_remember;
};

static void detail_without(struct detail_layout *layout, const char *title, const char *sentence);
static void detail_server(struct rf_detail *detail, struct detail_layout *layout, struct rf_client *client, const struct rf_client_server *server, const char *trouble, struct rf_view_wish *wish, int *chosen);
static void detail_parts(struct rf_detail *detail, struct detail_layout *layout, struct rf_client *client, const struct rf_client_server *server, const char *trouble, struct rf_view_wish *wish, int *chosen);
static void detail_state(struct detail_layout *layout, struct rf_client *client, const struct rf_client_server *server);
static const char *detail_state_words(struct rf_client *client, const struct rf_client_server *server, enum detail_mark *mark);
static void detail_card(struct rf_detail *detail, struct detail_layout *layout, const struct rf_client_server *server, struct rf_view_wish *wish);
static void detail_card_parts(struct rf_detail *detail, struct detail_layout *layout, const struct rf_client_server *server, const char *reason, const char *words, struct rf_view_wish *wish);
static void detail_guest(struct detail_layout *layout, const struct rf_client_server *server, struct rf_view_wish *wish);
static void detail_question(struct detail_layout *layout, struct rf_view_wish *wish);
static void detail_details_button(struct rf_detail *detail, struct detail_layout *layout);
static void detail_connection(struct detail_layout *layout, struct rf_client *client, const struct rf_client_server *server, struct rf_view_wish *wish);
static void detail_places(struct detail_layout *layout, const struct rf_client_server *server);
static void detail_value(struct detail_layout *layout, int label_width, const char *label, const char *value);
static void detail_switches(struct rf_detail *detail, struct detail_layout *layout, const struct rf_client_server *server, struct rf_view_wish *wish);
static int detail_switch(struct detail_layout *layout, uint32_t id, const char *label, int on);
static void detail_foot(struct detail_layout *layout, const struct rf_client_server *server, struct rf_view_wish *wish, int *chosen);
static void detail_choices(struct detail_layout *layout, struct detail_choice *choices, size_t count);
static int detail_button(struct detail_layout *layout, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
static void detail_line(struct detail_layout *layout);
static void detail_text(struct detail_layout *layout, const char *text, unsigned pixels, int bold, kl_color color);
static void detail_words(const char *detail, char *words, size_t room);
static void detail_address(const struct rf_place *place, char *text, size_t room);
static void detail_folder(const struct rf_client_server *server, char *text, size_t room);
static void detail_ask(const char *id, struct rf_view_wish *wish, enum rf_view_action action);

/*
 * Makes the details' state.
 */
int
rf_detail_open(
	struct rf_detail **detail)
{
	struct rf_detail *made;
	int error;

	/* Nothing is made yet. */
	*detail = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The panel scrolls down only. */
	error = kl_scroll_init(&made->scroll, KL_SCROLL_Y);
	if (error != 0) {
		free(made);
		return error;
	}
	made->pending_automatic = -1;
	made->pending_remember = -1;
	*detail = made;

	/* Succeeded: the details can be drawn. */
	return 0;
}

/*
 * Lets go of the details' state.
 */
void
rf_detail_close(
	struct rf_detail *detail)
{
	/* Nothing was made. */
	if (detail == NULL)
		return;

	/* The panel's scroll. */
	kl_scroll_release(&detail->scroll);
	free(detail);
}

/*
 * Draws the details of a server, or what stands there without one; returns
 * whether Edit or a new server was asked for.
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
	struct detail_layout layout;
	struct detail_choice choice;
	enum rf_client_state state;
	int broken;
	int chosen;

	/* The parts stand within the panel's margin. */
	layout.draw = draw;
	layout.style = draw->style;
	layout.view = place;
	layout.x = place->x + DETAIL_PAD;
	layout.y = place->y + DETAIL_PAD;
	layout.width = place->width - 2 * DETAIL_PAD;
	layout.drawing = 1;
	layout.stacked = 0;
	if (layout.width < DETAIL_STACKED)
		layout.stacked = 1;

	/* A list that cannot be read is left as it is. */
	broken = rf_client_broken(client);
	if (broken) {
		detail->id[0] = '\0';
		detail_without(&layout, NULL, kl_tr("The list of servers cannot be read, so it is left as it is."));
		return DETAIL_NOTHING;
	}

	/* A daemon that did not come can be asked for again. */
	state = rf_client_state(client);
	if (state == RF_CLIENT_ABSENT) {
		detail->id[0] = '\0';
		detail_without(&layout, NULL, kl_tr("Remote Files did not start."));
		choice.id = DETAIL_ID_TRY;
		choice.label = kl_tr("Try Again");
		choice.flags = KL_BUTTON_PRIMARY;
		detail_choices(&layout, &choice, 1U);
		if (choice.pressed)
			wish->action = RF_VIEW_TRY_START;
		return DETAIL_NOTHING;
	}

	/* Without a server, that there is none yet, or that the daemon is on its way. */
	if (server == NULL) {
		detail->id[0] = '\0';
		if (state == RF_CLIENT_STARTING) {
			detail_without(&layout, kl_tr("Starting..."), NULL);
			return DETAIL_NOTHING;
		}
		detail_without(&layout, kl_tr("No servers yet"), kl_tr("Add a server to open its files like a folder of this computer."));
		choice.id = DETAIL_ID_ADD;
		choice.label = kl_tr("Add Server");
		choice.flags = KL_BUTTON_PRIMARY;
		detail_choices(&layout, &choice, 1U);
		if (choice.pressed)
			return DETAIL_NEW;
		return DETAIL_NOTHING;
	}

	/* The server's own parts, scrolled. */
	chosen = DETAIL_NOTHING;
	detail_server(detail, &layout, client, server, trouble, wish, &chosen);

	/* Succeeded: what was chosen of Edit. */
	return chosen;
}

/* Draws the title and the sentence of a panel without a server, and leaves a gap for what follows. */
static void
detail_without(
	struct detail_layout *layout,
	const char *title,
	const char *sentence)
{
	const struct kl_theme *theme;

	theme = layout->style->theme;

	/* The title, when there is one. */
	if (title != NULL) {
		detail_text(layout, title, DETAIL_TEXT_NAME, 1, theme->text);
		layout->y += DETAIL_GAP;
	}

	/* The sentence under it. */
	if (sentence != NULL)
		detail_text(layout, sentence, DETAIL_TEXT_BODY, 0, theme->text_secondary);
	layout->y += DETAIL_PART_GAP;
}

/*
 * Shows one server: keeps what belongs to it, measures the parts, scrolls the
 * panel by them and draws them.
 */
static void
detail_server(
	struct rf_detail *detail,
	struct detail_layout *layout,
	struct rf_client *client,
	const struct rf_client_server *server,
	const char *trouble,
	struct rf_view_wish *wish,
	int *chosen)
{
	const struct kl_rect *panel;
	struct kl_canvas *canvas;
	int height;
	int same;

	panel = layout->view;
	canvas = layout->style->canvas;

	/* Another server starts at the top with its own words closed. */
	same = strcmp(detail->id, server->entry.id);
	if (same != 0) {
		(void)snprintf(detail->id, sizeof(detail->id), "%s", server->entry.id);
		detail->details_open = 0;
		detail->pending_automatic = -1;
		detail->pending_remember = -1;
		kl_scroll_move_to(&detail->scroll, 0.0, 0.0, 0, layout->draw->now_us);
	}

	/* A switch's new value stands until the list shows it, or a failure takes it back. */
	if (trouble != NULL && trouble[0] != '\0') {
		detail->pending_automatic = -1;
		detail->pending_remember = -1;
	}
	if (detail->pending_automatic == server->entry.automatic)
		detail->pending_automatic = -1;
	if (detail->pending_remember == server->entry.remember)
		detail->pending_remember = -1;

	/* Measures the parts' height. */
	layout->drawing = 0;
	layout->y = 0;
	detail_parts(detail, layout, client, server, trouble, wish, chosen);
	height = layout->y + 2 * DETAIL_PAD;

	/* The wheel and a finger scroll what does not fit. */
	kl_scroll_set_size(&detail->scroll, (double)panel->width, (double)height, (double)panel->width, (double)panel->height);
	kl_ui_scroll_region(layout->draw->ui, DETAIL_ID_SCROLL, panel, &detail->scroll);

	/* Draws the parts within the panel. */
	layout->drawing = 1;
	layout->y = panel->y + DETAIL_PAD - (int)detail->scroll.y;
	kl_canvas_clip_push(canvas, panel);
	detail_parts(detail, layout, client, server, trouble, wish, chosen);
	kl_canvas_clip_pop(canvas);
	(void)kl_scroll_draw_bars(&detail->scroll, canvas, panel, layout->style->theme, layout->draw->now_us);
}

/* Lays out a server's parts from layout->y, drawing them in the drawing pass. */
static void
detail_parts(
	struct rf_detail *detail,
	struct detail_layout *layout,
	struct rf_client *client,
	const struct rf_client_server *server,
	const char *trouble,
	struct rf_view_wish *wish,
	int *chosen)
{
	const struct kl_theme *theme;
	int baseline;

	theme = layout->style->theme;

	/* The server's name, cut when it is long. */
	if (layout->drawing) {
		baseline = kl_text_center(DETAIL_TEXT_NAME, layout->y, DETAIL_NAME_HEIGHT);
		(void)kl_text_draw_fit(layout->style->text, layout->style->canvas, layout->x, baseline, server->entry.name, DETAIL_TEXT_NAME, 1, layout->width, theme->text);
	}
	layout->y += DETAIL_NAME_HEIGHT + DETAIL_GAP;

	/* Where the connection stands, and what it asks or why it did not work. */
	detail_state(layout, client, server);
	if (layout->draw->card != NULL)
		detail_question(layout, wish);
	else
		detail_card(detail, layout, server, wish);

	/* What the window said went wrong. */
	if (trouble != NULL && trouble[0] != '\0') {
		layout->y += DETAIL_GAP;
		detail_text(layout, trouble, DETAIL_TEXT_BODY, 0, theme->danger);
	}

	/* The buttons of the connection. */
	layout->y += DETAIL_PART_GAP;
	detail_connection(layout, client, server, wish);

	/* Where the server is, what is free on it, and that it is read only. */
	detail_line(layout);
	detail_places(layout, server);

	/* The two switches. */
	detail_line(layout);
	detail_switches(detail, layout, server, wish);

	/* Changing and removing it. */
	layout->y += DETAIL_PART_GAP;
	detail_foot(layout, server, wish, chosen);
}

/* Draws the mark and the words of where the connection stands. */
static void
detail_state(
	struct detail_layout *layout,
	struct rf_client *client,
	const struct rf_client_server *server)
{
	const struct kl_theme *theme;
	struct kl_canvas *canvas;
	const char *words;
	enum detail_mark mark;
	kl_color color;
	float centre_x;
	float centre_y;
	int baseline;
	int top;

	theme = layout->style->theme;
	canvas = layout->style->canvas;
	words = detail_state_words(client, server, &mark);

	/* The words take the colour of their news. */
	color = theme->text_secondary;
	if (mark == DETAIL_MARK_GOOD)
		color = theme->good;
	if (mark == DETAIL_MARK_BAD)
		color = theme->bad;

	/* The words, after the column of the mark. */
	top = layout->y;
	layout->x += DETAIL_MARK_WIDTH;
	layout->width -= DETAIL_MARK_WIDTH;
	detail_text(layout, words, DETAIL_TEXT_STATE, 0, color);
	layout->x -= DETAIL_MARK_WIDTH;
	layout->width += DETAIL_MARK_WIDTH;
	if (!layout->drawing)
		return;

	/* The mark beside the first line: a ring, a dot or an exclamation. */
	centre_x = (float)layout->x + DETAIL_MARK_RADIUS + 1.0f;
	centre_y = (float)top + 10.0f;
	switch (mark) {
	case DETAIL_MARK_RING:
		kl_canvas_ring(canvas, centre_x, centre_y, DETAIL_MARK_RADIUS, 1.5f, 1.0f, theme->text_secondary);
		break;
	case DETAIL_MARK_GOOD:
		kl_canvas_circle(canvas, centre_x, centre_y, DETAIL_MARK_RADIUS, theme->good);
		break;
	case DETAIL_MARK_ASK:
	case DETAIL_MARK_BAD:
		color = theme->text;
		if (mark == DETAIL_MARK_BAD)
			color = theme->bad;
		baseline = kl_text_center(DETAIL_TEXT_STATE, top, 20);
		(void)kl_text_draw_fit(layout->style->text, canvas, layout->x + 3, baseline, "!", DETAIL_TEXT_STATE, 1, DETAIL_MARK_WIDTH, color);
		break;
	case DETAIL_MARK_NONE:
		break;
	}
}

/* Gives the words and the mark of where a server's connection stands. */
static const char *
detail_state_words(
	struct rf_client *client,
	const struct rf_client_server *server,
	enum detail_mark *mark)
{
	enum rf_client_state state;
	const char *phase;
	int same;

	/* While the daemon is on its way, what is known of a connection is not yet. */
	*mark = DETAIL_MARK_NONE;
	state = rf_client_state(client);
	if (state == RF_CLIENT_STARTING)
		return kl_tr("Starting...");

	/* Connected, on the way there, or lost for now. */
	phase = server->now.phase;
	same = strcmp(phase, "connected");
	if (same == 0) {
		*mark = DETAIL_MARK_GOOD;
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
		*mark = DETAIL_MARK_ASK;
		return kl_tr("Needs an answer");
	}

	/* A failure, unless the user gave the connection up. */
	same = strcmp(phase, "failed");
	if (same == 0) {
		same = strcmp(server->now.error, "canceled");
		if (same != 0) {
			*mark = DETAIL_MARK_BAD;
			return kl_tr("Could not connect");
		}
	}

	/* Succeeded: not connected. */
	*mark = DETAIL_MARK_RING;
	return kl_tr("Not connected");
}

/*
 * Draws the card of why a connection did not work, when it failed or was lost:
 * the reason, that it is tried again, and the server's own words.
 */
static void
detail_card(
	struct rf_detail *detail,
	struct detail_layout *layout,
	const struct rf_client_server *server,
	struct rf_view_wish *wish)
{
	struct detail_layout inner;
	struct kl_rect rect;
	char reason[DETAIL_REASON];
	char words[sizeof(server->now.detail)];
	const char *pattern;
	int offline;
	int failed;
	int same;
	int height;
	int top;

	/* Only a lost connection or a failure the user did not ask for. */
	offline = 0;
	same = strcmp(server->now.phase, "offline");
	if (same == 0)
		offline = 1;
	failed = 0;
	same = strcmp(server->now.phase, "failed");
	if (same == 0) {
		same = strcmp(server->now.error, "canceled");
		if (same != 0)
			failed = 1;
	}
	if (!offline && !failed)
		return;

	/* The sentence of the reason, translated before the server's details go in. */
	pattern = rf_word_text(server->now.error, server->entry.place.scheme);
	rf_word_fill(kl_tr(pattern), server->now.error, &server->entry, reason, sizeof(reason));
	detail_words(server->now.detail, words, sizeof(words));

	/* The card is as tall as what stands on it. */
	layout->y += DETAIL_GAP;
	top = layout->y;
	inner = *layout;
	inner.x += DETAIL_CARD_PAD;
	inner.width -= 2 * DETAIL_CARD_PAD;
	inner.drawing = 0;
	inner.y = top + DETAIL_CARD_PAD;
	detail_card_parts(detail, &inner, server, reason, words, wish);
	height = inner.y + DETAIL_CARD_PAD - top;

	/* Its ground and edge, then what stands on it. */
	if (layout->drawing) {
		rect.x = layout->x;
		rect.y = top;
		rect.width = layout->width;
		rect.height = height;
		(void)kl_card(layout->style, &rect, NULL, NULL);
	}
	inner.drawing = layout->drawing;
	inner.y = top + DETAIL_CARD_PAD;
	detail_card_parts(detail, &inner, server, reason, words, wish);
	layout->y = top + height;
}

/* Lays out what stands on the card of a failure. */
static void
detail_card_parts(
	struct rf_detail *detail,
	struct detail_layout *layout,
	const struct rf_client_server *server,
	const char *reason,
	const char *words,
	struct rf_view_wish *wish)
{
	const struct kl_theme *theme;
	int same;

	theme = layout->style->theme;

	/* The reason. */
	detail_text(layout, reason, DETAIL_TEXT_BODY, 0, theme->text);

	/* A lost connection is tried again without the user. */
	same = strcmp(server->now.phase, "offline");
	if (same == 0) {
		layout->y += DETAIL_GAP;
		detail_text(layout, kl_tr("Trying again by itself."), DETAIL_TEXT_NOTE, 0, theme->text_secondary);
	}

	/* A server that lets guests in offers to go on as one. */
	same = strcmp(server->now.error, "guest");
	if (same == 0)
		detail_guest(layout, server, wish);

	/* The server's own words, folded away until asked for. */
	if (words[0] == '\0')
		return;
	layout->y += DETAIL_GAP;
	detail_details_button(detail, layout);
	if (!detail->details_open)
		return;
	layout->y += DETAIL_GAP;
	detail_text(layout, words, DETAIL_TEXT_NOTE, 0, theme->text_secondary);
}

/* Says what a guest's connection does not do, and offers it. */
static void
detail_guest(
	struct detail_layout *layout,
	const struct rf_client_server *server,
	struct rf_view_wish *wish)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	const char *label;
	int pressed;

	theme = layout->style->theme;
	layout->y += DETAIL_GAP;
	detail_text(layout, kl_tr("What is sent and received as a guest is not protected."), DETAIL_TEXT_BODY, 0, theme->text_secondary);
	layout->y += DETAIL_GAP;

	/* The button under the sentence. */
	label = kl_tr("Connect as Guest");
	rect.x = layout->x;
	rect.y = layout->y;
	rect.width = kl_button_width(layout->style, label);
	rect.height = theme->control_height;
	if (rect.width > layout->width)
		rect.width = layout->width;
	pressed = detail_button(layout, DETAIL_ID_GUEST, &rect, label, 0U);
	layout->y += rect.height;
	if (pressed)
		detail_ask(server->entry.id, wish, RF_VIEW_CONNECT_GUEST);
}

/* Draws the card of the server's question, without input once its buttons are above the panel. */
static void
detail_question(
	struct detail_layout *layout,
	struct rf_view_wish *wish)
{
	int drawing;
	int bottom;

	/* As with the other buttons, none scrolled above the panel takes a press. */
	layout->y += DETAIL_GAP;
	bottom = rf_ask_draw(layout->draw->card, layout->draw, layout->x, layout->y, layout->width, 0, wish);
	drawing = layout->drawing;
	if (bottom - layout->style->theme->control_height < layout->view->y)
		drawing = 0;
	layout->y = rf_ask_draw(layout->draw->card, layout->draw, layout->x, layout->y, layout->width, drawing, wish);
}

/* Draws the button that opens and closes the server's words. */
static void
detail_details_button(
	struct rf_detail *detail,
	struct detail_layout *layout)
{
	const struct kl_theme *theme;
	struct kl_rect rect;
	enum kl_icon icon;
	const char *label;
	float mark_y;
	int pressed;

	theme = layout->style->theme;
	label = kl_tr("Details");

	/* The button, with room for the mark beside its label. */
	rect.x = layout->x;
	rect.y = layout->y;
	rect.width = kl_button_width(layout->style, label) + DETAIL_DISCLOSURE * 2;
	rect.height = theme->control_height;
	if (rect.width > layout->width)
		rect.width = layout->width;
	pressed = detail_button(layout, DETAIL_ID_DETAILS, &rect, label, 0U);
	layout->y += rect.height;

	/* The mark points right while closed and down while open. */
	if (layout->drawing) {
		icon = KL_ICON_DISCLOSURE;
		if (detail->details_open)
			icon = KL_ICON_DOWN;
		mark_y = (float)rect.y + (float)(rect.height - DETAIL_DISCLOSURE) * 0.5f;
		kl_icon_draw(layout->style->canvas, icon, (float)rect.x + 8.0f, mark_y, (float)DETAIL_DISCLOSURE, theme->text_secondary);
	}

	/* A press opens or closes; the next frame shows it. */
	if (pressed) {
		detail->details_open = !detail->details_open;
		layout->draw->again = 1;
	}
}

/* Draws the buttons of the connection, as its phase offers them. */
static void
detail_connection(
	struct detail_layout *layout,
	struct rf_client *client,
	const struct rf_client_server *server,
	struct rf_view_wish *wish)
{
	struct detail_choice choices[2];
	enum rf_client_state state;
	const char *phase;
	unsigned off;
	size_t count;
	int connected;
	int connecting;
	int offline;
	int question;
	int same;

	/* Nothing can be asked of a daemon that is on its way. */
	off = 0U;
	state = rf_client_state(client);
	if (state == RF_CLIENT_STARTING)
		off = KL_BUTTON_DISABLED;

	/* Where the connection stands. */
	phase = server->now.phase;
	connected = 0;
	same = strcmp(phase, "connected");
	if (same == 0)
		connected = 1;
	connecting = 0;
	same = strcmp(phase, "connecting");
	if (same == 0)
		connecting = 1;
	offline = 0;
	same = strcmp(phase, "offline");
	if (same == 0)
		offline = 1;
	question = 0;
	same = strcmp(phase, "question");
	if (same == 0)
		question = 1;

	/* A question's card has its own buttons. */
	if (question && layout->draw->card != NULL)
		return;

	/* The first of the phase's buttons is the main one. */
	memset(choices, 0, sizeof(choices));
	count = 1U;
	if (connected) {
		choices[0].id = DETAIL_ID_OPEN;
		choices[0].label = kl_tr("Open in Files");
		choices[1].id = DETAIL_ID_DISCONNECT;
		choices[1].label = kl_tr("Disconnect");
		count = 2U;
	} else if (connecting) {
		choices[0].id = DETAIL_ID_CANCEL;
		choices[0].label = kl_tr("Cancel");
	} else if (offline) {
		choices[0].id = DETAIL_ID_CONNECT;
		choices[0].label = kl_tr("Try Again");
		choices[1].id = DETAIL_ID_DISCONNECT;
		choices[1].label = kl_tr("Disconnect");
		count = 2U;
	} else {
		choices[0].id = DETAIL_ID_CONNECT;
		choices[0].label = kl_tr("Connect");
	}
	choices[0].flags = off;
	if (!connecting)
		choices[0].flags |= KL_BUTTON_PRIMARY;
	choices[1].flags = off;
	detail_choices(layout, choices, count);

	/* What was pressed. */
	if (choices[0].pressed) {
		if (connected) {
			detail_ask(server->entry.id, wish, RF_VIEW_OPEN);
		} else if (connecting) {
			detail_ask(server->entry.id, wish, RF_VIEW_GIVE_UP);
		} else {
			detail_ask(server->entry.id, wish, RF_VIEW_CONNECT);
		}
	}
	if (choices[1].pressed)
		detail_ask(server->entry.id, wish, RF_VIEW_DISCONNECT);
}

/* Draws the address, the folder on this computer, the free space and that the files are read only. */
static void
detail_places(
	struct detail_layout *layout,
	const struct rf_client_server *server)
{
	const struct kl_theme *theme;
	char address[DETAIL_VALUE];
	char folder[DETAIL_VALUE];
	char space[256];
	char left[64];
	char total[64];
	const char *labels[3];
	size_t index;
	int label_width;
	int width;

	theme = layout->style->theme;

	/* The labels' column is as wide as its widest one. */
	labels[0] = kl_tr("Address");
	labels[1] = kl_tr("On This Computer");
	labels[2] = kl_tr("Free Space");
	label_width = 0;
	for (index = 0U; index < 3U; index++) {
		width = kl_text_width(layout->style->text, labels[index], strlen(labels[index]), DETAIL_TEXT_BODY, 0);
		if (width > label_width)
			label_width = width;
	}

	/* Where the server is, and where it is shown here. */
	detail_address(&server->entry.place, address, sizeof(address));
	detail_folder(server, folder, sizeof(folder));
	detail_value(layout, label_width, labels[0], address);
	detail_value(layout, label_width, labels[1], folder);

	/* What is free on it, when the server told. */
	if (server->now.total != 0U) {
		rf_text_size(server->now.left, left, sizeof(left));
		rf_text_size(server->now.total, total, sizeof(total));
		(void)kl_tr_format(space, sizeof(space), kl_tr("{1} free of {2}"), left, total, (const char *)NULL);
		detail_value(layout, label_width, labels[2], space);
	}

	/* That nothing on it can be changed. */
	detail_text(layout, kl_tr("The files can be read, but not changed."), DETAIL_TEXT_NOTE, 0, theme->text_secondary);
}

/* Draws one label and its value, beside each other or one under the other. */
static void
detail_value(
	struct detail_layout *layout,
	int label_width,
	const char *label,
	const char *value)
{
	const struct kl_theme *theme;
	int column;
	int width;
	int x;

	theme = layout->style->theme;

	/* A narrow panel puts the label above. */
	if (layout->stacked) {
		detail_text(layout, label, DETAIL_TEXT_NOTE, 0, theme->text_secondary);
		detail_text(layout, value, DETAIL_TEXT_BODY, 0, theme->text);
		layout->y += DETAIL_GAP;
		return;
	}

	/* Else the label stands in its column and the value wraps in the rest. */
	column = label_width + DETAIL_LABEL_GAP;
	x = layout->x;
	width = layout->width;
	if (layout->drawing)
		(void)rf_text_wrapped(layout->style, x, layout->y, label_width + 1, label, DETAIL_TEXT_BODY, 0, theme->text_secondary, 1);
	layout->x += column;
	layout->width -= column;
	detail_text(layout, value, DETAIL_TEXT_BODY, 0, theme->text);
	layout->x = x;
	layout->width = width;
	layout->y += DETAIL_GAP;
}

/* Draws the two switches of a server and asks to save one that was pressed. */
static void
detail_switches(
	struct rf_detail *detail,
	struct detail_layout *layout,
	const struct rf_client_server *server,
	struct rf_view_wish *wish)
{
	int automatic;
	int remember;
	int pressed_automatic;
	int pressed_remember;

	/* The value shown is the one asked for while the list does not show it yet. */
	automatic = server->entry.automatic;
	if (detail->pending_automatic >= 0)
		automatic = detail->pending_automatic;
	remember = server->entry.remember;
	if (detail->pending_remember >= 0)
		remember = detail->pending_remember;

	/* The two rows. */
	pressed_automatic = detail_switch(layout, DETAIL_ID_AUTOMATIC, kl_tr("Connect when I log in"), automatic);
	layout->y += DETAIL_GAP;
	pressed_remember = detail_switch(layout, DETAIL_ID_REMEMBER, kl_tr("Remember the password"), remember);
	if (!pressed_automatic && !pressed_remember)
		return;

	/* A press takes the other value of that switch. */
	if (pressed_automatic) {
		automatic = !automatic;
		detail->pending_automatic = automatic;
	}
	if (pressed_remember) {
		remember = !remember;
		detail->pending_remember = remember;
	}

	/* The registration is asked to be saved with the values shown. */
	wish->action = RF_VIEW_SWITCHES;
	wish->entry = server->entry;
	wish->entry.automatic = automatic;
	wish->entry.remember = remember;
}

/* Draws one switch's row, label at the left, switch at the right; 1 when it was pressed. */
static int
detail_switch(
	struct detail_layout *layout,
	uint32_t id,
	const char *label,
	int on)
{
	const struct kl_theme *theme;
	int label_width;
	int text_height;
	int height;
	int switch_x;
	int switch_y;
	int value;
	int pressed;
	int top;

	theme = layout->style->theme;
	label_width = layout->width - theme->switch_width - DETAIL_LABEL_GAP;
	text_height = rf_text_wrapped(layout->style, 0, 0, label_width, label, DETAIL_TEXT_BODY, 0, theme->text, 0);

	/* The row is as tall as its taller part. */
	height = theme->control_height;
	if (text_height > height)
		height = text_height;
	top = layout->y;
	layout->y += height;
	if (!layout->drawing)
		return 0;

	/* The label, in the middle of the row. */
	(void)rf_text_wrapped(layout->style, layout->x, top + (height - text_height) / 2, label_width, label, DETAIL_TEXT_BODY, 0, theme->text, 1);
	switch_x = layout->x + layout->width - theme->switch_width;
	switch_y = top + (height - theme->switch_height) / 2;
	value = on;

	/* A switch scrolled above the panel takes no press. */
	if (switch_y + theme->switch_height / 2 < layout->view->y) {
		(void)kl_switch(layout->draw->ui, layout->style, id, switch_x, switch_y, &value, KL_BUTTON_DISABLED);
		return 0;
	}
	pressed = kl_switch(layout->draw->ui, layout->style, id, switch_x, switch_y, &value, KL_SWITCH_HELD);

	/* Succeeded: whether it was pressed. */
	return pressed;
}

/* Draws Edit and Remove, and why Edit is off when it is. */
static void
detail_foot(
	struct detail_layout *layout,
	const struct rf_client_server *server,
	struct rf_view_wish *wish,
	int *chosen)
{
	const struct kl_theme *theme;
	struct detail_choice choices[2];
	int fixed;
	int same;

	theme = layout->style->theme;

	/* A server that is shown here keeps its address and name. */
	fixed = 0;
	if (server->now.path[0] != '\0')
		fixed = 1;
	same = strcmp(server->now.phase, "connected");
	if (same == 0)
		fixed = 1;

	/* The two buttons. */
	memset(choices, 0, sizeof(choices));
	choices[0].id = DETAIL_ID_EDIT;
	choices[0].label = kl_tr("Edit");
	if (fixed)
		choices[0].flags = KL_BUTTON_DISABLED;
	choices[1].id = DETAIL_ID_REMOVE;
	choices[1].label = kl_tr("Remove");
	detail_choices(layout, choices, 2U);

	/* Why Edit is off. */
	if (fixed) {
		layout->y += DETAIL_GAP;
		detail_text(layout, kl_tr("Disconnect first to change the address or the name."), DETAIL_TEXT_NOTE, 0, theme->text_secondary);
	}

	/* What was pressed. */
	if (choices[0].pressed)
		*chosen = DETAIL_EDIT;
	if (choices[1].pressed)
		detail_ask(server->entry.id, wish, RF_VIEW_REMOVE);
}

/*
 * Draws buttons side by side, or one under another on a narrow panel or when
 * they do not fit; each tells whether it was pressed.
 */
static void
detail_choices(
	struct detail_layout *layout,
	struct detail_choice *choices,
	size_t count)
{
	struct kl_rect rect;
	size_t index;
	int height;
	int total;
	int stacked;
	int width;
	int x;

	height = layout->style->theme->control_height;

	/* Whether they all fit in one row. */
	total = 0;
	for (index = 0U; index < count; index++) {
		width = kl_button_width(layout->style, choices[index].label);
		total += width + DETAIL_BUTTON_GAP;
		choices[index].pressed = 0;
	}
	total -= DETAIL_BUTTON_GAP;
	stacked = layout->stacked;
	if (total > layout->width)
		stacked = 1;

	/* Draws each one in turn. */
	x = layout->x;
	for (index = 0U; index < count; index++) {
		rect.x = x;
		rect.y = layout->y;
		rect.width = kl_button_width(layout->style, choices[index].label);
		rect.height = height;
		if (stacked) {
			rect.x = layout->x;
			rect.width = layout->width;
		}
		choices[index].pressed = detail_button(layout, choices[index].id, &rect, choices[index].label, choices[index].flags);
		if (stacked) {
			layout->y += height + DETAIL_BUTTON_GAP;
		} else {
			x += rect.width + DETAIL_BUTTON_GAP;
		}
	}

	/* The next part goes under them. */
	if (stacked) {
		layout->y -= DETAIL_BUTTON_GAP;
	} else {
		layout->y += height;
	}
}

/* Draws one button in the drawing pass; one scrolled above the panel takes no press. */
static int
detail_button(
	struct detail_layout *layout,
	uint32_t id,
	const struct kl_rect *rect,
	const char *label,
	unsigned flags)
{
	struct kl_ui *ui;
	int pressed;

	/* The measuring pass draws nothing. */
	if (!layout->drawing)
		return 0;

	/* What is above the panel must not take a press meant for what stands there. */
	ui = layout->draw->ui;
	if (rect->y + rect->height / 2 < layout->view->y)
		ui = NULL;
	pressed = kl_button(ui, layout->style, id, rect, label, flags);

	/* Succeeded: whether it was pressed. */
	return pressed;
}

/* Draws a line across the panel with the space round it. */
static void
detail_line(
	struct detail_layout *layout)
{
	float left;
	float right;
	float y;

	/* The space, then the line. */
	layout->y += DETAIL_PART_GAP;
	if (layout->drawing) {
		left = (float)layout->x;
		right = (float)(layout->x + layout->width);
		y = (float)layout->y;
		kl_canvas_line(layout->style->canvas, left, y, right, y, 1.0f, layout->style->theme->separator);
	}
	layout->y += DETAIL_PART_GAP;
}

/* Sets a text across the layout's width and moves below it. */
static void
detail_text(
	struct detail_layout *layout,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color)
{
	/* The same lines are measured and drawn. */
	layout->y = rf_text_wrapped(layout->style, layout->x, layout->y, layout->width, text, pixels, bold, color, layout->drawing);
}

/*
 * Gives the server's own words without the leading word a backend puts before
 * them, control characters as spaces.
 */
static void
detail_words(
	const char *detail,
	char *words,
	size_t room)
{
	static const char *const heads[] = { "password: ", "method: ", "key-changed: ", "key-revoked: ", "key-unknown: ", "guest: ", "share: ", "folder: " };
	const char *from;
	size_t length;
	size_t index;
	int same;

	/* Skips one leading word. */
	from = detail;
	for (index = 0U; index < sizeof(heads) / sizeof(heads[0]); index++) {
		length = strlen(heads[index]);
		same = strncmp(from, heads[index], length);
		if (same == 0) {
			from += length;
			break;
		}
	}

	/* Copies the rest, as one paragraph. */
	(void)snprintf(words, room, "%s", from);
	for (index = 0U; words[index] != '\0'; index++) {
		if ((unsigned char)words[index] < 0x20U)
			words[index] = ' ';
	}
}

/* Writes a server's address as a URL, its host alone when it does not fit. */
static void
detail_address(
	const struct rf_place *place,
	char *text,
	size_t room)
{
	int error;

	/* The URL the command also writes. */
	error = rf_place_write(place, text, room);
	if (error != 0)
		(void)snprintf(text, room, "%s", place->host);
}

/*
 * Writes the folder a server is shown as, or will be, with the home folder as
 * "~".
 */
static void
detail_folder(
	const struct rf_client_server *server,
	char *text,
	size_t room)
{
	const char *path;
	const char *home;
	size_t length;
	int same;

	/* A server not shown yet names the folder it will have. */
	path = server->now.path;
	if (path[0] == '\0') {
		(void)snprintf(text, room, "%s%s", DETAIL_SERVERS, server->entry.name);
		return;
	}

	/* The home folder is shortened. */
	home = getenv("HOME");
	if (home != NULL && home[0] != '\0') {
		length = strlen(home);
		same = strncmp(path, home, length);
		if (same == 0 && path[length] == '/') {
			(void)snprintf(text, room, "~%s", path + length);
			return;
		}
	}
	(void)snprintf(text, room, "%s", path);
}

/* Says the choice of a button about a server. */
static void
detail_ask(
	const char *id,
	struct rf_view_wish *wish,
	enum rf_view_action action)
{
	wish->action = action;
	(void)snprintf(wish->id, sizeof(wish->id), "%s", id);
}
