/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's drawing.
 *
 * The compositor draws it alone, over everything it draws: the whole screen
 * darkened and a card of frosted glass in the middle.  The card names, in
 * this order, the dialog itself, what is asked, the site, the page and the
 * page it is embedded in, the program that asks, a warning when that is not
 * the web browser, the account and whether the key's model is asked for,
 * then what the keys wait for, with the PIN's field and keypad, the accounts
 * and the buttons.  Where each goes is kwl_key_ask_layout's answer
 * (key-ask-layout.c) from the lines each wraps into; the input is then read
 * against the frame drawn.  A name too long for its line loses its left, so
 * that what names its owner stays.  The PIN is drawn as dots from its length
 * alone: no character of it is ever drawn.  What accepts is faint until the
 * dialog is armed; Cancel is not, since it acts at once.  A PIN's field and
 * keypad are faint too while the field waits for the typing to pause.
 */

#include "kwl.h"
#include "glass.h"
#include "compose.h"
#include "lock-keypad-draw.h"

#include "userland/desktop/wayland/key-ask-secret.h"
#include "userland/desktop/wayland/key-ask-view.h"
#include "userland/desktop/wayland/key-states.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* How dark the dialog makes every display, the card's corners and the buttons', and the keys' choice's ring. */
#define KEY_DRAW_DARK		0.55f
#define KEY_DRAW_CARD_RADIUS	24.0f
#define KEY_DRAW_RADIUS		14.0f
#define KEY_DRAW_FIELD_RADIUS	10.0f
#define KEY_DRAW_RING		3

/* How faint the field and its keypad are while the field waits for the typing to pause. */
#define KEY_DRAW_WAITING	0.45f

/* The mark beside the dialog's name, and the room between them. */
#define KEY_DRAW_MARK		20U
#define KEY_DRAW_MARK_GAP	8

/* The field's inner margin, and the distance from one dot of the PIN to the next. */
#define KEY_DRAW_FIELD_MARGIN	16
#define KEY_DRAW_DOT_STEP	16
#define KEY_DRAW_DOT		10.0f

/* A line of text's step down, and the baselines below a row's top. */
#define KEY_DRAW_LINE_STEP	20
#define KEY_DRAW_BASE_BAR	15
#define KEY_DRAW_BASE_TITLE	17
#define KEY_DRAW_BASE_SITE	23

/* The most lines a text wraps into, and the most the warning and the model's note take. */
#define KEY_DRAW_LINES		4U
#define KEY_DRAW_WARNING_LINES	3U
#define KEY_DRAW_MODEL_LINES	2U

/* The room for a line with a site, a page or a program's path in it, a wrapped line, and a status line. */
#define KEY_DRAW_TEXT		1200U
#define KEY_DRAW_PIECE		512U
#define KEY_DRAW_STATUS		256U

/* The room for an account's two names and their brackets. */
#define KEY_DRAW_ACCOUNT	(2U * KWL_KEY_VIEW_NAME + 4U)

/* A text wrapped into lines: where each starts in it and how long it is. */
struct key_draw_block {
	const char *text;
	unsigned count;
	size_t start[KEY_DRAW_LINES];
	size_t length[KEY_DRAW_LINES];
};

/*
 * What a frame's card holds besides what the view keeps: the state's screen,
 * the wrapped texts, the PIN's two status lines and whether they warn.
 */
struct key_draw_card {
	struct kwl_key_screen screen;
	struct key_draw_block warning;
	struct key_draw_block model;
	struct key_draw_block body;
	const char *status_first;
	char status_second[KEY_DRAW_STATUS];
	unsigned status_warns;
	int32_t inner;
};

/* The dialog's inks: the words, the softer ones, the ones that warn. */
static const float key_draw_ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
static const float key_draw_soft[4] = { 0.30f, 0.36f, 0.46f, 1.0f };
static const float key_draw_warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };

static void key_draw_texts(struct kwl_server *server, const struct kwl_key_view *view, int32_t width, struct key_draw_card *card);
static void key_draw_status(const struct kwl_key_view *view, struct key_draw_card *card);
static void key_draw_wants(const struct kwl_server *server, const struct kwl_key_view *view, const struct key_draw_card *card, struct kwl_key_ask_wants *wants);
static void key_draw_names(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout);
static void key_draw_state(struct kwl_server *server, struct kwl_list *command, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout);
static void key_draw_pin(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_accounts(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_account_name(const struct kwl_key_view *view, unsigned index, char *out, size_t size);
static int key_draw_blank(const char *text);
static void key_draw_buttons(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_button(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, const char *label, int accent, int lit, float opacity);
static void key_draw_ring(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, float radius);
static void key_draw_wrap(struct kwl_server *server, enum glass_size size, const char *text, int32_t limit, unsigned most, struct key_draw_block *block);
static void key_draw_block(struct kwl_server *server, struct kwl_list *command, enum glass_size size, const struct key_draw_block *block, int32_t middle, int32_t baseline, int32_t limit, const float *ink);
static void key_draw_middle(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t middle, int32_t baseline, const char *text, int32_t limit, const float *ink);
static void key_draw_value(struct kwl_server *server, struct kwl_list *command, const char *pattern, const char *value, int32_t middle, int32_t baseline, int32_t limit);
static void key_draw_tail(struct kwl_server *server, enum glass_size size, const char *text, int32_t limit, char *out, size_t out_size);

/*
 * Draws the dialog over everything, while it shows over the desktop.  The
 * frame starts the clocks the dialog is armed by.
 */
void
kwl_key_ask_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_key_view *view;
	struct key_draw_card card;
	struct kwl_key_ask_wants wants;
	struct kwl_key_ask_layout layout;
	struct glass_shape shape;
	float dark[4];
	uint64_t now;
	int32_t width;
	int armed;

	/* Only while it shows, and only over the desktop. */
	view = kwl_key_view_get();
	if (!view->open)
		return;

	/* Nothing shows over a lock, a greeter or a dark screen. */
	if (server->locked || server->greeter || server->screen_off)
		return;

	/* Draws the card over everything. */
	now = kwl_milliseconds();

	/* Drawn in the output's own places, over everything: nothing of a layer, a window's cover or a backdrop. */
	server->layer_on = 0;
	server->cover_count = 0U;
	server->draw_section = KWL_SECTION_OTHER;
	kwl_backdrop_reset(server);

	/* The whole screen darkened. */
	dark[0] = 0.0f;
	dark[1] = 0.0f;
	dark[2] = 0.0f;
	dark[3] = KEY_DRAW_DARK;
	glass_draw_solid(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height, 0.0f, dark);

	/* The texts, measured, then the card laid out for them. */
	width = kwl_key_ask_inner((int32_t)server->width);
	key_draw_texts(server, view, width, &card);
	key_draw_wants(server, view, &card, &wants);
	kwl_key_ask_layout(&wants, &layout);

	/* Two columns have narrower texts, wrapped again for the left one. */
	if (layout.columns == 2U) {
		key_draw_texts(server, view, layout.text[1], &card);
		key_draw_wants(server, view, &card, &wants);
		wants.columns = 2U;
		kwl_key_ask_layout(&wants, &layout);
	}

	/* The input is read against this layout. */
	kwl_key_view_place(&layout);

	/* The card's frosted glass. */
	glass_shape_init(&shape, (float)layout.card[0], (float)layout.card[1], (float)layout.card[2], (float)layout.card[3]);
	shape.mode = MODE_GLASS;
	shape.radius = KEY_DRAW_CARD_RADIUS;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.80f;
	shape.edge = 0.70f;
	shape.opacity = 1.0f;
	glass_shape_draw(server, command, &shape);

	/* Who asks what, what the keys wait for, and what the person can do. */
	armed = kwl_key_view_armed(now);
	key_draw_names(server, command, view, &card, &layout);
	key_draw_state(server, command, &card, &layout);
	key_draw_pin(server, command, view, &layout, armed);
	key_draw_accounts(server, command, view, &layout, armed);
	key_draw_buttons(server, command, view, &card, &layout, armed);

	/* A frame was drawn. */
	kwl_key_view_drawn(now);
}

/*
 * Darkens a head of the extended desktop while the dialog shows (heads.c
 * draws each head in its own pass): the card itself is on the output, and no
 * display shows a client's picture undimmed meanwhile.
 */
void
kwl_key_ask_draw_head(
	struct kwl_server *server,
	struct kwl_list *command)
{
	const struct kwl_key_view *view;
	float dark[4];

	/* Only while it shows over the desktop, in a head's pass. */
	view = kwl_key_view_get();
	if (!view->open)
		return;

	/* Nothing shows over a lock, a greeter or a dark screen. */
	if (server->locked || server->greeter || server->screen_off)
		return;

	/* Nothing to lay out before the output has a size. */
	if (server->view_width == 0U)
		return;

	/* The head's whole part of the plane, as dark as the output. */
	dark[0] = 0.0f;
	dark[1] = 0.0f;
	dark[2] = 0.0f;
	dark[3] = KEY_DRAW_DARK;
	glass_draw_solid(server, command, (float)server->view_x, (float)server->view_y, (float)server->view_width, (float)server->view_height, 0.0f, dark);
}

/* Finds what the card says this frame, and wraps what takes more than a line. */
static void
key_draw_texts(
	struct kwl_server *server,
	const struct kwl_key_view *view,
	int32_t width,
	struct key_draw_card *card)
{
	const char *body;
	const char *note;
	int error;

	/* The state's screen; an unknown state shows nothing but the names. */
	memset(card, 0, sizeof(*card));
	card->inner = width;
	error = kwl_key_state_screen(view->state, view->notice, &card->screen);
	if (error != 0)
		memset(&card->screen, 0, sizeof(card->screen));

	/* The warning and the note about the key's model. */
	if (view->warn) {
		note = kl_tr("This app is not the web browser. Continue only if you expected it to use this site.");
		key_draw_wrap(server, SIZE_BAR, note, card->inner, KEY_DRAW_WARNING_LINES, &card->warning);
	}

	/* Says that the key's make and model are asked for. */
	if (view->model) {
		note = kl_tr("The site also asks for the make and model of your key.");
		key_draw_wrap(server, SIZE_BAR, note, card->inner, KEY_DRAW_MODEL_LINES, &card->model);
	}

	/* What to do; a touch with more than one key says which one to take. */
	if (card->screen.text != NULL) {
		body = card->screen.text;
		if (view->state == KWL_KEY_STATE_TOUCH && view->keys > 1U && card->screen.other != NULL)
			body = card->screen.other;

		/* Wraps the body. */
		key_draw_wrap(server, SIZE_TITLE, kl_tr(body), card->inner, KEY_DRAW_LINES, &card->body);
	}

	/* What is wrong with the PIN. */
	key_draw_status(view, card);
}

/* Fills the PIN's status lines: too short, or wrong, and how many tries are left. */
static void
key_draw_status(
	const struct kwl_key_view *view,
	struct key_draw_card *card)
{
	const char *pattern;
	char number[16];

	/* Only the PIN's state has them. */
	if (view->state != KWL_KEY_STATE_PIN)
		return;

	/* Warns after a wrong PIN or with few tries left. */
	if (view->wrong != 0 || (view->retries != 0U && view->retries <= 3U))
		card->status_warns = 1U;

	/* A PIN too short to be sent says only that. */
	if (view->too_short) {
		card->status_first = kl_tr("A PIN has at least 4 characters.");
		return;
	}

	/* The first status line says what became of the PIN before. */
	if (view->wrong == KL_BACKEND_SECURITY_KEY_PIN_UNANSWERED)
		card->status_first = kl_tr("The key did not answer. Enter the PIN again.");
	else if (view->wrong != 0)
		card->status_first = kl_tr("Wrong PIN.");

	/* The tries left, whenever the key told them. */
	if (view->retries == 0U)
		return;

	/* The second line counts the tries left. */
	pattern = kl_trn("{1} try left before the key is locked.", "{1} tries left before the key is locked.", view->retries);
	(void)snprintf(number, sizeof(number), "%u", view->retries);
	(void)kl_tr_format(card->status_second, sizeof(card->status_second), pattern, number, (const char *)NULL);
}

/* Tells the layout which rows the card holds and how many lines each takes. */
static void
key_draw_wants(
	const struct kwl_server *server,
	const struct kwl_key_view *view,
	const struct key_draw_card *card,
	struct kwl_key_ask_wants *wants)
{
	/* The output, and the rows always there. */
	memset(wants, 0, sizeof(*wants));
	wants->width = (int32_t)server->width;
	wants->height = (int32_t)server->height;
	wants->lines[KWL_KEY_ROW_MARK] = 1U;
	wants->lines[KWL_KEY_ROW_HEADING] = 1U;
	wants->lines[KWL_KEY_ROW_SITE] = 1U;
	wants->lines[KWL_KEY_ROW_APP] = 1U;

	/* The names a request may add. */
	if (view->origin[0] != '\0')
		wants->lines[KWL_KEY_ROW_ORIGIN] = 1U;

	/* Says which page holds the frame. */
	if (view->framed)
		wants->lines[KWL_KEY_ROW_TOP] = 1U;

	/* A registration shows the account it is for. */
	if (view->create && view->user[0] != '\0')
		wants->lines[KWL_KEY_ROW_USER] = 1U;

	/* Counts the lines of the wrapped texts. */
	wants->lines[KWL_KEY_ROW_WARNING] = (uint8_t)card->warning.count;
	wants->lines[KWL_KEY_ROW_MODEL] = (uint8_t)card->model.count;
	wants->lines[KWL_KEY_ROW_BODY] = (uint8_t)card->body.count;

	/* The PIN's field and keypad; its status keeps two lines, so that no key moves as they come and go. */
	if ((card->screen.fields & KWL_KEY_FIELD_PIN) != 0U) {
		wants->lines[KWL_KEY_ROW_FIELD] = 1U;
		wants->lines[KWL_KEY_ROW_KEYPAD] = 1U;
		wants->lines[KWL_KEY_ROW_STATUS] = 2U;
	}

	/* The accounts, and the buttons: OK beside Cancel only for a key registered already. */
	wants->accounts = kwl_key_view_rows();
	wants->buttons = 0U;
	if ((card->screen.buttons & (KWL_KEY_BUTTON_CANCEL | KWL_KEY_BUTTON_CLOSE)) != 0U)
		wants->buttons = 1U;

	/* An excluded key offers OK as well. */
	if (view->state == KWL_KEY_STATE_EXCLUDED)
		wants->buttons = 2U;
}

/* Draws the card's upper rows: the mark, what is asked and who asks. */
static void
key_draw_names(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout)
{
	char line[KEY_DRAW_TEXT];
	const char *name;
	const char *heading;
	int32_t middle;
	int32_t top;
	int32_t width;
	int32_t left;

	/* The mark and the dialog's name, together in the middle. */
	middle = layout->text[0] + layout->text[1] / 2;
	top = layout->top[KWL_KEY_ROW_MARK];
	if (top >= 0) {
		name = kl_tr("Keiland security");
		width = (int32_t)KEY_DRAW_MARK + KEY_DRAW_MARK_GAP + glass_text_width(server, SIZE_BAR, name);
		left = middle - width / 2;
		glass_draw_mark(server, command, left, top + 2, KEY_DRAW_MARK, GLASS_MARK_BAR, 1.0f);
		left += (int32_t)KEY_DRAW_MARK + KEY_DRAW_MARK_GAP;
		glass_draw_text(server, command, SIZE_BAR, left, top + 2 + KEY_DRAW_BASE_BAR, name, card->inner, key_draw_soft);
	}

	/* What is asked, and the site. */
	top = layout->top[KWL_KEY_ROW_HEADING];
	if (top >= 0) {
		heading = kl_tr("Sign in with a security key");
		if (view->create)
			heading = kl_tr("Register a security key");

		/* The site has its own line. */
		key_draw_middle(server, command, SIZE_TITLE, middle, top + KEY_DRAW_BASE_TITLE, heading, card->inner, key_draw_soft);
	}

	/* Draws the site name, keeping its end. */
	top = layout->top[KWL_KEY_ROW_SITE];
	if (top >= 0) {
		key_draw_tail(server, SIZE_SIGN, view->site, card->inner, line, sizeof(line));
		key_draw_middle(server, command, SIZE_SIGN, middle, top + KEY_DRAW_BASE_SITE, line, card->inner, key_draw_ink);
	}

	/* The page when its host is another name, and the page it is embedded in. */
	top = layout->top[KWL_KEY_ROW_ORIGIN];
	if (top >= 0)
		key_draw_value(server, command, kl_tr("Page: {1}"), view->origin, middle, top + KEY_DRAW_BASE_BAR, card->inner);

	/* Names the top page when the request is in a frame. */
	top = layout->top[KWL_KEY_ROW_TOP];
	if (top >= 0 && view->top[0] != '\0') {
		key_draw_value(server, command, kl_tr("Embedded in {1}"), view->top, middle, top + KEY_DRAW_BASE_BAR, card->inner);
	} else if (top >= 0) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Embedded in {1}"), kl_tr("a page that cannot be identified"), (const char *)NULL);
		key_draw_middle(server, command, SIZE_BAR, middle, top + KEY_DRAW_BASE_BAR, line, card->inner, key_draw_soft);
	}

	/* The program: its name, or its path cut at the left. */
	top = layout->top[KWL_KEY_ROW_APP];
	if (top >= 0 && view->app_is_path) {
		key_draw_value(server, command, kl_tr("Asked by {1}"), view->app, middle, top + KEY_DRAW_BASE_BAR, card->inner);
	} else if (top >= 0) {
		name = view->app;
		if (name[0] == '\0')
			name = kl_tr("Unknown app");

		/* Says which program asked. */
		(void)kl_tr_format(line, sizeof(line), kl_tr("Asked by {1}"), name, (const char *)NULL);
		key_draw_middle(server, command, SIZE_BAR, middle, top + KEY_DRAW_BASE_BAR, line, card->inner, key_draw_ink);
	}

	/* The warning, the account to be registered and the note about the key. */
	top = layout->top[KWL_KEY_ROW_WARNING];
	if (top >= 0)
		key_draw_block(server, command, SIZE_BAR, &card->warning, middle, top + KEY_DRAW_BASE_BAR, card->inner, key_draw_warning);

	/* Names the account of a registration. */
	top = layout->top[KWL_KEY_ROW_USER];
	if (top >= 0) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Account: {1}"), view->user, (const char *)NULL);
		key_draw_middle(server, command, SIZE_BAR, middle, top + KEY_DRAW_BASE_BAR, line, card->inner, key_draw_ink);
	}

	/* The note about the key's make and model. */
	top = layout->top[KWL_KEY_ROW_MODEL];
	if (top >= 0)
		key_draw_block(server, command, SIZE_BAR, &card->model, middle, top + KEY_DRAW_BASE_BAR, card->inner, key_draw_soft);
}

/* Draws what to do, and what is wrong with the PIN. */
static void
key_draw_state(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout)
{
	const float *ink;
	int32_t middle;
	int32_t top;
	int32_t baseline;

	/* What to do. */
	middle = layout->text[0] + layout->text[1] / 2;
	top = layout->top[KWL_KEY_ROW_BODY];
	if (top >= 0)
		key_draw_block(server, command, SIZE_TITLE, &card->body, middle, top + KEY_DRAW_BASE_TITLE, card->inner, key_draw_ink);

	/* The status lines, one under the other. */
	top = layout->top[KWL_KEY_ROW_STATUS];
	if (top < 0)
		return;

	/* The status is in the column of the field. */
	middle = layout->entry[0] + layout->entry[1] / 2;

	/* A warning uses the warning ink. */
	ink = key_draw_soft;
	if (card->status_warns)
		ink = key_draw_warning;

	/* Draws the first status line. */
	baseline = top + KEY_DRAW_BASE_BAR;
	if (card->status_first != NULL) {
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, card->status_first, layout->entry[1], ink);
		baseline += KEY_DRAW_LINE_STEP;
	}

	/* Draws the second status line. */
	if (card->status_second[0] != '\0')
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, card->status_second, layout->entry[1], ink);
}

/*
 * Draws the PIN's field with a dot a character, the arrow beside it and the
 * keypad; all faint while the field waits for the typing to pause.
 */
static void
key_draw_pin(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_layout *layout,
	int armed)
{
	static const float field[4] = { 1.0f, 1.0f, 1.0f, 0.86f };
	static const float hint[4] = { 0.10f, 0.14f, 0.22f, 0.45f };
	static const float blue[4] = { 0.20f, 0.44f, 0.86f, 1.0f };
	static const float blue_lit[4] = { 0.28f, 0.54f, 0.95f, 1.0f };
	const int32_t *rect;
	float rim[4] = { 0.26f, 0.48f, 0.86f, 0.90f };
	float fill[4];
	float box[4];
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float opacity;
	float faint;
	const char *empty;
	float x;
	float y;
	unsigned length;
	unsigned shown;
	unsigned index;
	int32_t width;

	/* Only where the card holds a field. */
	rect = layout->field;
	if (rect[3] <= 0)
		return;

	/* A blue rim, fainter while the keys' choice is elsewhere, around a white box. */
	if (view->focus != KEY_VIEW_FIELD)
		rim[3] *= 0.5f;

	/* A field that takes nothing yet is faint, and so is its keypad. */
	faint = 1.0f;
	if (view->typing_ms != 0U)
		faint = KEY_DRAW_WAITING;

	/* The white box and the rim, faint as that says. */
	memcpy(box, field, sizeof(box));
	box[3] *= faint;
	rim[3] *= faint;

	/* Frames the field. */
	glass_draw_solid(server, command, (float)rect[0] - 2.0f, (float)rect[1] - 2.0f, (float)rect[2] + 4.0f, (float)rect[3] + 4.0f, KEY_DRAW_FIELD_RADIUS + 2.0f, rim);
	glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], KEY_DRAW_FIELD_RADIUS, box);

	/* The hint while it is empty (to stop typing, once something was not taken), else a dot a character. */
	length = kwl_key_secret_length();
	if (length == 0U) {
		empty = kl_tr("Security key PIN");
		if (view->typing_ms != 0U && view->typing_dropped != 0U)
			empty = kl_tr("Stop typing for a moment.");

		/* Writes it where the dots go. */
		glass_draw_text(server, command, SIZE_TITLE, rect[0] + KEY_DRAW_FIELD_MARGIN, rect[1] + 28, empty, rect[2] - 2 * KEY_DRAW_FIELD_MARGIN, hint);
	}

	/* No more dots than the field holds. */
	shown = length;
	if (shown > (unsigned)((rect[2] - 2 * KEY_DRAW_FIELD_MARGIN) / KEY_DRAW_DOT_STEP))
		shown = (unsigned)((rect[2] - 2 * KEY_DRAW_FIELD_MARGIN) / KEY_DRAW_DOT_STEP);

	/* One dot for each character typed. */
	y = (float)rect[1] + (float)rect[3] / 2.0f - KEY_DRAW_DOT / 2.0f;
	for (index = 0U; index < shown; index++) {
		x = (float)(rect[0] + KEY_DRAW_FIELD_MARGIN + (int32_t)index * KEY_DRAW_DOT_STEP);
		glass_draw_solid(server, command, x, y, KEY_DRAW_DOT, KEY_DRAW_DOT, KEY_DRAW_DOT / 2.0f, key_draw_ink);
	}

	/* The arrow that sends it, faint until it can. */
	rect = layout->confirm;
	opacity = 1.0f;
	if (!armed || length < KWL_KEY_SECRET_MIN)
		opacity = 0.45f;

	/* The button under the pointer or a finger is lit. */
	memcpy(fill, blue, sizeof(fill));
	if (armed && (view->hover == KEY_VIEW_CONFIRM || view->pressed == KEY_VIEW_CONFIRM))
		memcpy(fill, blue_lit, sizeof(fill));

	/* The keyboard's focus is marked with a ring. */
	fill[3] = opacity;
	white[3] = opacity;
	if (view->focus == KEY_VIEW_CONFIRM)
		key_draw_ring(server, command, rect, KEY_DRAW_FIELD_RADIUS);

	/* Draws the arrow of the button. */
	glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], KEY_DRAW_FIELD_RADIUS, fill);
	width = glass_text_width(server, SIZE_SEARCH, "\xe2\x86\x92");
	glass_draw_text(server, command, SIZE_SEARCH, rect[0] + (rect[2] - width) / 2, rect[1] + rect[3] / 2 + 8, "\xe2\x86\x92", rect[2], white);

	/* The keypad, when it fits. */
	if (layout->keypad[3] > 0)
		kwl_keypad_draw(server, command, &view->keypad, view->pad_keys, view->pad_count, faint);
}

/* Draws the rows of accounts of the page shown, and the row that turns it. */
static void
key_draw_accounts(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_layout *layout,
	int armed)
{
	char label[KEY_DRAW_ACCOUNT];
	const char *text;
	float opacity;
	unsigned row;
	unsigned index;
	int item;
	int lit;

	/* Faint until armed. */
	opacity = 1.0f;
	if (!armed)
		opacity = 0.45f;

	/* Each row that holds something. */
	for (row = 0U; row < layout->accounts; row++) {
		index = view->account_page * KWL_KEY_VIEW_PAGE + row;
		if (view->account_count > KWL_KEY_VIEW_PAGE && row == KWL_KEY_VIEW_PAGE) {
			text = kl_tr("More accounts");
		} else if (index < view->account_count) {
			key_draw_account_name(view, index, label, sizeof(label));
			text = label;
		} else {
			continue;
		}

		/* Ringed when chosen, lit under the pointer or pressed. */
		item = KEY_VIEW_ACCOUNT + (int)row;
		lit = 0;
		if (armed && (view->hover == item || view->pressed == item))
			lit = 1;

		/* The keyboard's focus is marked with a ring. */
		if (view->focus == item)
			key_draw_ring(server, command, layout->account[row], KEY_DRAW_RADIUS);

		/* Draws the account's button. */
		key_draw_button(server, command, layout->account[row], text, 0, lit, opacity);
	}
}

/* Names an account: what the key calls it, both names when they differ, or its number. */
static void
key_draw_account_name(
	const struct kwl_key_view *view,
	unsigned index,
	char *out,
	size_t size)
{
	const struct kwl_key_view_account *account;
	char number[16];
	int display_blank;
	int name_blank;
	int differs;

	/* Takes the account's two names. */
	account = &view->accounts[index];
	display_blank = key_draw_blank(account->display_name);
	name_blank = key_draw_blank(account->name);

	/* Neither name: the account's number, from 1. */
	if (display_blank && name_blank) {
		(void)snprintf(number, sizeof(number), "%u", index + 1U);
		(void)kl_tr_format(out, size, kl_tr("Account {1}"), number, (const char *)NULL);
		return;
	}

	/* One name, or both when they differ. */
	if (display_blank) {
		(void)snprintf(out, size, "%s", account->name);
		return;
	}

	/* One name is enough when both are the same or one is empty. */
	differs = strcmp(account->display_name, account->name);
	if (name_blank || differs == 0) {
		(void)snprintf(out, size, "%s", account->display_name);
		return;
	}

	/* Otherwise both, the full name first. */
	(void)snprintf(out, size, "%s (%s)", account->display_name, account->name);
}

/* Tells whether a name is empty or spaces alone. */
static int
key_draw_blank(
	const char *text)
{
	while (*text == ' ')
		text++;

	/* Succeeded: blank when nothing is left. */
	return *text == '\0';
}

/* Draws Cancel or Close, and OK beside it for a key registered already. */
static void
key_draw_buttons(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout,
	int armed)
{
	const char *label;
	float opacity;
	int lit;

	/* Cancel or Close acts at once, so it is never faint. */
	if (layout->buttons >= 1U) {
		label = kl_tr("Cancel");
		if ((card->screen.buttons & KWL_KEY_BUTTON_CLOSE) != 0U)
			label = kl_tr("Close");

		/* The button under the pointer or a finger is lit. */
		lit = 0;
		if (view->hover == KEY_VIEW_CANCEL || view->pressed == KEY_VIEW_CANCEL)
			lit = 1;

		/* The keyboard's focus is marked with a ring. */
		if (view->focus == KEY_VIEW_CANCEL)
			key_draw_ring(server, command, layout->button[1], KEY_DRAW_RADIUS);

		/* Draws the Cancel button. */
		key_draw_button(server, command, layout->button[1], label, 0, lit, 1.0f);
	}

	/* OK, in the accent, faint until armed. */
	if (layout->buttons < 2U)
		return;

	/* A button that is not armed yet is faint. */
	opacity = 1.0f;
	if (!armed)
		opacity = 0.45f;

	/* The button under the pointer or a finger is lit. */
	lit = 0;
	if (armed && (view->hover == KEY_VIEW_OK || view->pressed == KEY_VIEW_OK))
		lit = 1;

	/* The keyboard's focus is marked with a ring. */
	if (view->focus == KEY_VIEW_OK)
		key_draw_ring(server, command, layout->button[0], KEY_DRAW_RADIUS);

	/* Draws the OK button. */
	key_draw_button(server, command, layout->button[0], kl_tr("OK"), 1, lit, opacity);
}

/* Draws a button: the accent with its ink, or white glass with dark words; lit a little brighter. */
static void
key_draw_button(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	const char *label,
	int accent,
	int lit,
	float opacity)
{
	float fill[4];
	float ink[4];
	int32_t width;
	unsigned kept;

	/* The accent the user chose, as it is; else white with dark words. */
	kept = server->keep_colours;
	if (accent) {
		kwl_accent_colour(server, 0, KWL_ACCENT_FILL, 0.92f * opacity, fill);
		kwl_accent_colour(server, 0, KWL_ACCENT_INK, opacity, ink);
		kept = kwl_accent_as_is(server);
	} else {
		fill[0] = 1.0f;
		fill[1] = 1.0f;
		fill[2] = 1.0f;
		fill[3] = 0.85f * opacity;
		memcpy(ink, key_draw_ink, sizeof(ink));
		ink[3] = opacity;
	}

	/* Lit: more opaque. */
	if (lit)
		fill[3] = fill[3] + (opacity - fill[3]) * 0.45f;

	/* The button and its words in its middle. */
	glass_draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], KEY_DRAW_RADIUS, fill);
	width = glass_text_width(server, SIZE_SEARCH, label);
	if (width > rect[2] - 24)
		width = rect[2] - 24;

	/* Writes the label over the button and puts the accent back. */
	glass_draw_text(server, command, SIZE_SEARCH, rect[0] + (rect[2] - width) / 2, rect[1] + rect[3] / 2 + 7, label, rect[2] - 24, ink);
	kwl_accent_done(server, kept);
}

/* Draws the ring of the keys' choice behind an item. */
static void
key_draw_ring(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	float radius)
{
	glass_draw_solid(
		server,
		command,
		(float)(rect[0] - KEY_DRAW_RING),
		(float)(rect[1] - KEY_DRAW_RING),
		(float)(rect[2] + 2 * KEY_DRAW_RING),
		(float)(rect[3] + 2 * KEY_DRAW_RING),
		radius + (float)KEY_DRAW_RING,
		key_draw_ink);
}

/*
 * Wraps a text to fit limit pixels: at its last space that fits, else at the
 * last character that fits (a text without spaces, such as Japanese), at
 * most most lines (the last one takes the rest and is cut where it is drawn).
 */
static void
key_draw_wrap(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t limit,
	unsigned most,
	struct key_draw_block *block)
{
	char piece[KEY_DRAW_PIECE];
	size_t length;
	size_t start;
	size_t end;
	size_t next;
	size_t space;
	int32_t width;

	/* No line yet. */
	block->text = text;
	block->count = 0U;
	length = strnlen(text, sizeof(piece) - 1U);

	/* Each line from where the last one ended. */
	start = 0U;
	while (start < length && block->count < most) {
		/* A line starts after the spaces that ended the last. */
		while (start < length && text[start] == ' ')
			start++;

		/* Stops when the text is used up. */
		if (start >= length)
			break;

		/* The last line takes the rest. */
		if (block->count == most - 1U) {
			block->start[block->count] = start;
			block->length[block->count] = length - start;
			block->count++;
			break;
		}

		/* The line grows a character at a time while it fits, noting its last space. */
		end = start;
		space = 0U;
		while (end < length) {
			next = end + 1U;
			while (next < length && ((unsigned char)text[next] & 0xC0U) == 0x80U)
				next++;

			/* Measures the piece so far. */
			memcpy(piece, text + start, next - start);
			piece[next - start] = '\0';
			width = glass_text_width(server, size, piece);
			if (width > limit)
				break;

			/* A space is where a line may break. */
			if (text[end] == ' ')
				space = end;

			/* Takes the character into the line. */
			end = next;
		}

		/* Cut inside the text: at its last space when there is one. */
		if (end < length && space > start)
			end = space;

		/* A character wider than the line still takes a line of its own. */
		if (end == start) {
			end = start + 1U;
			while (end < length && ((unsigned char)text[end] & 0xC0U) == 0x80U)
				end++;
		}

		/* The line. */
		block->start[block->count] = start;
		block->length[block->count] = end - start;
		block->count++;
		start = end;
	}
}

/* Draws a wrapped text's lines, each centred. */
static void
key_draw_block(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	const struct key_draw_block *block,
	int32_t middle,
	int32_t baseline,
	int32_t limit,
	const float *ink)
{
	char piece[KEY_DRAW_PIECE];
	unsigned index;

	/* Draws the block's lines, one below the other. */
	for (index = 0U; index < block->count; index++) {
		memcpy(piece, block->text + block->start[index], block->length[index]);
		piece[block->length[index]] = '\0';
		key_draw_middle(server, command, size, middle, baseline + (int32_t)index * KEY_DRAW_LINE_STEP, piece, limit, ink);
	}
}

/* Draws a line of text centred on middle, cut at limit. */
static void
key_draw_middle(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t middle,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *ink)
{
	int32_t width;

	/* A text wider than the card is cut at the limit. */
	width = glass_text_width(server, size, text);
	if (width > limit)
		width = limit;

	/* Draws it in the middle. */
	glass_draw_text(server, command, size, middle - width / 2, baseline, text, limit, ink);
}

/* Draws a line naming an address or a path, which loses its left when the line is too long for it. */
static void
key_draw_value(
	struct kwl_server *server,
	struct kwl_list *command,
	const char *pattern,
	const char *value,
	int32_t middle,
	int32_t baseline,
	int32_t limit)
{
	char line[KEY_DRAW_TEXT];
	char cut[KEY_DRAW_TEXT];
	int32_t room;

	/* What the words around it take, then what is left for it. */
	(void)kl_tr_format(line, sizeof(line), pattern, "", (const char *)NULL);
	room = limit - glass_text_width(server, SIZE_BAR, line);
	key_draw_tail(server, SIZE_BAR, value, room, cut, sizeof(cut));
	(void)kl_tr_format(line, sizeof(line), pattern, cut, (const char *)NULL);
	key_draw_middle(server, command, SIZE_BAR, middle, baseline, line, limit, key_draw_soft);
}

/*
 * Copies a text that fits limit pixels whole, else "..." and as much of its
 * right end as fits.  out holds the text and three bytes more.
 */
static void
key_draw_tail(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t limit,
	char *out,
	size_t out_size)
{
	size_t length;
	size_t low;
	size_t high;
	size_t half;
	size_t start;
	int32_t width;

	/* Whole when it fits. */
	width = glass_text_width(server, size, text);
	if (width <= limit) {
		(void)snprintf(out, out_size, "%s", text);
		return;
	}

	/* The first byte whose character starts a tail that fits, found by halves. */
	length = strlen(text);
	low = 0U;
	high = length;
	while (low < high) {
		half = low + (high - low) / 2U;
		start = half;
		while (start < length && ((unsigned char)text[start] & 0xC0U) == 0x80U)
			start++;

		/* Measures the tail with the dots in front. */
		(void)snprintf(out, out_size, "...%s", text + start);
		width = glass_text_width(server, size, out);
		if (width <= limit) {
			high = half;
		} else {
			low = half + 1U;
		}
	}

	/* Succeeded: from that character on. */
	start = low;
	while (start < length && ((unsigned char)text[start] & 0xC0U) == 0x80U)
		start++;

	/* Writes the dots and the tail. */
	(void)snprintf(out, out_size, "...%s", text + start);
}
