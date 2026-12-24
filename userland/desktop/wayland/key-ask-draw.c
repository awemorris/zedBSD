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
 * darkened and a card of frosted glass in the middle.  The card names what is
 * checked (the dialog itself, what is asked, the site, the page and the page
 * it is embedded in, the program that asks, a warning when that is not the
 * web browser, the account and whether the key's model is asked for), then
 * what is to be done in large words, with the PIN's field and keypad, a
 * picture of the key and a note, or the accounts; the buttons stand apart.
 * Which columns and places they take is the output's shape and
 * kwl_key_ask_layout's answer (key-ask-layout.c) from the lines each wraps
 * into; the input is then read against the frame drawn.  The site and the
 * page take more lines in two columns before they are cut; a name too long
 * for its lines loses its left, so that what names its owner stays.  The line
 * saying that the time is nearly over has its place from the start, so that
 * nothing moves when it comes.  The PIN is
 * drawn as dots from its length alone: no character of it is ever drawn.
 * What accepts is faint until the dialog is armed; Cancel is not, since it
 * acts at once.  A PIN's field and keypad are faint too while the field waits
 * for the typing to pause.
 */

#include "kwl.h"
#include "glass.h"
#include "compose.h"
#include "lock-keypad-draw.h"
#include "text-wrap.h"

#include "userland/desktop/wayland/key-ask-picture.h"
#include "userland/desktop/wayland/key-ask-secret.h"
#include "userland/desktop/wayland/key-ask-view.h"
#include "userland/desktop/wayland/key-states.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/*
 * How dark the dialog makes every display, the card's corners (those of a
 * low card smaller) and the buttons', and the rings of the keys' choice (a
 * thinner and softer one around the buttons).
 */
#define KEY_DRAW_DARK		0.55f
#define KEY_DRAW_CARD_RADIUS	24.0f
#define KEY_DRAW_LOW_RADIUS	16.0f
#define KEY_DRAW_RADIUS		14.0f
#define KEY_DRAW_FIELD_RADIUS	10.0f
#define KEY_DRAW_RING		3
#define KEY_DRAW_BUTTON_RING	2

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
#define KEY_DRAW_BASE_BUTTON	6

/* The baseline of what to do at each size below its row's top, and its line's step at 24 (a low card's are smaller). */
#define KEY_DRAW_BASE_BIG	34
#define KEY_DRAW_BASE_WORDS	23
#define KEY_DRAW_BASE_LOW_WORDS	22
#define KEY_DRAW_BASE_SIGN	20
#define KEY_DRAW_BASE_PLAIN	15
#define KEY_DRAW_WORDS_STEP	30
#define KEY_DRAW_LOW_WORDS_STEP	28

/*
 * The most lines a text wraps into (the warning and a long text of a state
 * are not cut), and the most the heading, the program's line, the model's
 * note, the body at 24 and the picture's note take.
 */
#define KEY_DRAW_LINES		9U
#define KEY_DRAW_NAME_LINES	2U
#define KEY_DRAW_MODEL_LINES	4U
#define KEY_DRAW_BODY_LINES	3U
#define KEY_DRAW_NOTE_LINES	2U

/*
 * The most lines the site takes in two columns, and the page: a narrow left
 * column gives the page a third line, so that no less of it shows than one
 * line across the card would.  And the site's step from line to line.
 */
#define KEY_DRAW_SITE_LINES	2U
#define KEY_DRAW_PAGE_LINES	2U
#define KEY_DRAW_LOW_PAGE_LINES	3U
#define KEY_DRAW_SITE_STEP	24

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
 * What a frame's card holds besides what the view keeps: the state's screen
 * and picture, the wrapped texts, the line saying that the time is nearly
 * over, the PIN's status (what became of it, the tries left and their short
 * form) and whether it warns.
 */
struct key_draw_card {
	struct kwl_key_screen screen;
	unsigned picture;
	unsigned plain;
	unsigned pin;
	unsigned late;
	enum glass_size site_size;
	unsigned site_lines;
	unsigned origin_lines;
	struct key_draw_block heading;
	struct key_draw_block app;
	struct key_draw_block warning;
	struct key_draw_block model;
	struct key_draw_block words;
	struct key_draw_block note;
	char app_line[KEY_DRAW_TEXT];
	char late_line[KEY_DRAW_STATUS];
	const char *status_first;
	char status_tries[KEY_DRAW_STATUS];
	char status_short[KEY_DRAW_STATUS];
	unsigned status_warns;
};

/* The dialog's inks: the words, the softer ones, the ones that warn. */
static const float key_draw_ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
static const float key_draw_soft[4] = { 0.30f, 0.36f, 0.46f, 1.0f };
static const float key_draw_warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };

static void key_draw_dim(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height);
static void key_draw_address(struct kwl_server *server, const struct kwl_key_view *view, const struct kwl_key_ask_space *space,
    struct key_draw_card *card);
static void key_draw_texts(struct kwl_server *server, const struct kwl_key_view *view, const struct kwl_key_ask_space *space, uint64_t now,
    struct key_draw_card *card);
static void key_draw_body(struct kwl_server *server, const struct kwl_key_view *view, const struct kwl_key_ask_space *space,
    struct key_draw_card *card);
static void key_draw_status(const struct kwl_key_view *view, struct key_draw_card *card);
static void key_draw_wants(struct kwl_server *server, const struct kwl_key_view *view, const struct kwl_key_ask_space *space,
    const struct key_draw_card *card, struct kwl_key_ask_wants *wants);
static void key_draw_names(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout);
static void key_draw_state(struct kwl_server *server, struct kwl_list *command, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout);
static void key_draw_lines(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct key_draw_card *card,
    const struct kwl_key_ask_layout *layout);
static void key_draw_pin(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_accounts(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_account_name(const struct kwl_key_view *view, unsigned index, char *out, size_t size);
static int key_draw_blank(const char *text);
static void key_draw_buttons(struct kwl_server *server, struct kwl_list *command, const struct kwl_key_view *view, const struct key_draw_card *card, const struct kwl_key_ask_layout *layout, int armed);
static void key_draw_button(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, const char *label, int accent, int lit, float opacity);
static void key_draw_ring(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, float radius, int width, const float *ink);
static void key_draw_wrap(struct kwl_server *server, enum glass_size size, const char *text, int32_t limit, unsigned most, struct key_draw_block *block);
static void key_draw_block(struct kwl_server *server, struct kwl_list *command, enum glass_size size, const struct key_draw_block *block, int32_t middle, int32_t baseline, int32_t step, int32_t limit, const float *ink);
static void key_draw_middle(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t middle, int32_t baseline, const char *text, int32_t limit, const float *ink);
static void key_draw_value(struct kwl_server *server, struct kwl_list *command, const char *pattern, const char *value, int32_t middle, int32_t baseline, int32_t limit);
static void key_draw_fit(struct kwl_server *server, enum glass_size size, const char *pattern, const char *value, int32_t limit, unsigned most,
    char *out, size_t out_size, struct key_draw_block *block);
static int key_draw_split(struct kwl_server *server, enum glass_size size, const char *text, int32_t limit, unsigned most, struct key_draw_block *block);
static void key_draw_site(struct kwl_server *server, enum glass_size size, const char *site, int32_t limit, unsigned most, char *out,
    size_t out_size, struct key_draw_block *block);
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
	struct kwl_key_ask_space space;
	struct kwl_key_ask_wants wants;
	struct kwl_key_ask_layout layout;
	struct glass_shape shape;
	uint64_t now;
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
	key_draw_dim(server, command, 0.0f, 0.0f, (float)server->width, (float)server->height);

	/* The columns the output gives, the texts measured for them, then the card laid out for those. */
	kwl_key_ask_shape((int32_t)server->width, (int32_t)server->height, view->side, &space);
	key_draw_texts(server, view, &space, now, &card);
	key_draw_wants(server, view, &space, &card, &wants);
	kwl_key_ask_layout(&wants, &layout);

	/* The input is read against this layout. */
	kwl_key_view_place(&layout);

	/* The card's frosted glass. */
	glass_shape_init(&shape, (float)layout.card[0], (float)layout.card[1], (float)layout.card[2], (float)layout.card[3]);
	shape.mode = MODE_GLASS;
	shape.radius = KEY_DRAW_CARD_RADIUS;
	if (layout.space.shape == KWL_KEY_SHAPE_LOW)
		shape.radius = KEY_DRAW_LOW_RADIUS;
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
	key_draw_lines(server, command, view, &card, &layout);
	key_draw_pin(server, command, view, &layout, armed);
	key_draw_accounts(server, command, view, &layout, armed);
	key_draw_buttons(server, command, view, &card, &layout, armed);

	/* A whole frame was drawn: the clocks the dialog is armed by do not count a frame of a part alone. */
	if (server->dirty != 0)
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
	key_draw_dim(server, command, (float)server->view_x, (float)server->view_y, (float)server->view_width, (float)server->view_height);
}

/* Darkens a rectangle; in its light colours in the dark appearance too, which would turn the black over into white. */
static void
key_draw_dim(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height)
{
	struct glass_shape shape;

	/* A solid black that the appearance leaves alone. */
	glass_shape_init(&shape, x, y, width, height);
	shape.mode = MODE_SOLID;
	shape.color[0] = 0.0f;
	shape.color[1] = 0.0f;
	shape.color[2] = 0.0f;
	shape.color[3] = KEY_DRAW_DARK;
	shape.light = 1U;
	glass_shape_draw(server, command, &shape);
}

/* Finds what the card says this frame, and wraps what takes more than a line into the columns of the space. */
static void
key_draw_texts(
	struct kwl_server *server,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_space *space,
	uint64_t now,
	struct key_draw_card *card)
{
	const char *heading;
	const char *name;
	const char *note;
	char seconds[16];
	unsigned most;
	int error;

	/* The state's screen; an unknown state shows nothing but the names. */
	memset(card, 0, sizeof(*card));
	error = kwl_key_state_screen(view->state, view->notice, &card->screen);
	if (error != 0)
		memset(&card->screen, 0, sizeof(card->screen));

	/* A side by side card may break its heading and the program's line in two. */
	most = 1U;
	if (space->shape != KWL_KEY_SHAPE_TALL)
		most = KEY_DRAW_NAME_LINES;

	/* The site and the page, in as many lines as the column allows. */
	key_draw_address(server, view, space, card);

	/* What is asked. */
	heading = kl_tr("Sign in with a security key");
	if (view->create)
		heading = kl_tr("Register a security key");
	key_draw_wrap(server, SIZE_TITLE, heading, space->text, most, &card->heading);

	/* The program's line; a path is one line, cut at its left where it is drawn. */
	if (!view->app_is_path) {
		name = view->app;
		if (name[0] == '\0')
			name = kl_tr("Unknown app");
		(void)kl_tr_format(card->app_line, sizeof(card->app_line), kl_tr("Asked by {1}"), name, (const char *)NULL);
		key_draw_wrap(server, SIZE_BAR, card->app_line, space->text, most, &card->app);
	}

	/* The warning and the note about the key's model. */
	if (view->warn) {
		note = kl_tr("This app is not the web browser. Continue only if you expected it to use this site.");
		key_draw_wrap(server, SIZE_BAR, note, space->text, KEY_DRAW_LINES, &card->warning);
	}

	/* Says that the key's make and model are asked for. */
	if (view->model) {
		note = kl_tr("The site also asks for the make and model of your key.");
		key_draw_wrap(server, SIZE_BAR, note, space->text, KEY_DRAW_MODEL_LINES, &card->model);
	}

	/* What to do, the picture and its note. */
	key_draw_body(server, view, space, card);

	/* The line saying that the time is nearly over. */
	if (view->late_ms != 0U && now >= view->late_ms) {
		card->late = 1U;
		(void)snprintf(seconds, sizeof(seconds), "%u", KWL_KEY_VIEW_LATE_SECONDS);
		(void)kl_tr_format(card->late_line, sizeof(card->late_line), kl_tr("Less than {1} seconds left."), seconds, (const char *)NULL);
	}

	/* What is wrong with the PIN. */
	key_draw_status(view, card);
}

/*
 * Finds how many lines the site and the page take: one in one column, more in
 * two.  A low card's column takes the site smaller before it breaks it.
 */
static void
key_draw_address(
	struct kwl_server *server,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_space *space,
	struct key_draw_card *card)
{
	struct key_draw_block block;
	char line[KEY_DRAW_TEXT];
	unsigned most;
	int32_t width;

	/* The site's size. */
	card->site_size = SIZE_SIGN;
	width = glass_text_width(server, SIZE_SIGN, view->site);
	if (width > space->text && space->shape == KWL_KEY_SHAPE_LOW)
		card->site_size = SIZE_TITLE;

	/* Its lines. */
	most = 1U;
	if (space->shape != KWL_KEY_SHAPE_TALL)
		most = KEY_DRAW_SITE_LINES;
	key_draw_site(server, card->site_size, view->site, space->text, most, line, sizeof(line), &block);
	card->site_lines = block.count;

	/* The page's, when the card names one. */
	if (view->origin[0] == '\0')
		return;
	most = 1U;
	if (space->shape == KWL_KEY_SHAPE_WIDE)
		most = KEY_DRAW_PAGE_LINES;
	if (space->shape == KWL_KEY_SHAPE_LOW)
		most = KEY_DRAW_LOW_PAGE_LINES;
	key_draw_fit(server, SIZE_BAR, kl_tr("Page: {1}"), view->origin, space->text, most, line, sizeof(line), &block);
	card->origin_lines = block.count;
}

/*
 * Finds what to do, the picture of the state and the picture's note: a touch
 * with more than one key says which to take, and an empty port asks again for
 * a key that was there.
 */
static void
key_draw_body(
	struct kwl_server *server,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_space *space,
	struct key_draw_card *card)
{
	const char *text;
	const char *note;
	unsigned other;
	unsigned most;

	/* The PIN's state, and the states with a long text of their own at 15. */
	card->pin = 0U;
	if ((card->screen.fields & KWL_KEY_FIELD_PIN) != 0U)
		card->pin = 1U;
	card->picture = card->screen.picture;
	card->plain = 0U;
	if (card->picture == KWL_KEY_PICTURE_NONE && !card->pin && view->state != KWL_KEY_STATE_WAIT)
		card->plain = 1U;

	/* A state without a text shows no more. */
	if (card->screen.text == NULL)
		return;

	/* The other wording: more than one key to touch, or a key that was taken out. */
	other = 0U;
	if (view->state == KWL_KEY_STATE_TOUCH && view->keys > 1U) {
		other = 1U;
		card->picture = KWL_KEY_PICTURE_TOUCH_MANY;
	}

	/* An empty port after a key was there asks for it again. */
	if (view->state == KWL_KEY_STATE_INSERT && view->had_key)
		other = 1U;

	/* The words and the note that go together. */
	text = card->screen.text;
	note = card->screen.note;
	if (other && card->screen.other != NULL)
		text = card->screen.other;
	if (other && card->screen.other_note != NULL)
		note = card->screen.other_note;

	/* A long text is wrapped at 15, the others at 24. */
	most = KEY_DRAW_BODY_LINES;
	if (card->plain) {
		most = KEY_DRAW_LINES;
		key_draw_wrap(server, SIZE_TITLE, kl_tr(text), space->entry, most, &card->words);
	} else {
		key_draw_wrap(server, SIZE_SEARCH, kl_tr(text), space->entry, most, &card->words);
	}

	/* The note under the picture. */
	if (note != NULL)
		key_draw_wrap(server, SIZE_BAR, kl_tr(note), space->entry, KEY_DRAW_NOTE_LINES, &card->note);
}

/*
 * Fills the PIN's status: too short, or the time nearly over or wrong, and how
 * many tries are left, whole and short.
 */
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

	/* The first line says that the time is nearly over, or what became of the PIN before. */
	if (card->late)
		card->status_first = card->late_line;
	else if (view->wrong == KL_BACKEND_SECURITY_KEY_PIN_UNANSWERED)
		card->status_first = kl_tr("The key did not answer. Enter the PIN again.");
	else if (view->wrong != 0)
		card->status_first = kl_tr("Wrong PIN.");

	/* The tries left, whenever the key told them. */
	if (view->retries == 0U)
		return;

	/* The second line counts the tries left, and a short form of it for a narrow column. */
	(void)snprintf(number, sizeof(number), "%u", view->retries);
	pattern = kl_trn("{1} try left before the key is locked.", "{1} tries left before the key is locked.", view->retries);
	(void)kl_tr_format(card->status_tries, sizeof(card->status_tries), pattern, number, (const char *)NULL);
	pattern = kl_trn("{1} try left.", "{1} tries left.", view->retries);
	(void)kl_tr_format(card->status_short, sizeof(card->status_short), pattern, number, (const char *)NULL);
}

/* Tells the layout which rows the card holds and how many lines each takes. */
static void
key_draw_wants(
	struct kwl_server *server,
	const struct kwl_key_view *view,
	const struct kwl_key_ask_space *space,
	const struct key_draw_card *card,
	struct kwl_key_ask_wants *wants)
{
	const char *text;
	int32_t width;

	/* The output, the side shown before, and the rows always there. */
	memset(wants, 0, sizeof(*wants));
	wants->width = (int32_t)server->width;
	wants->height = (int32_t)server->height;
	wants->before = view->side;
	wants->lines[KWL_KEY_ROW_MARK] = 1U;
	wants->lines[KWL_KEY_ROW_HEADING] = (uint8_t)card->heading.count;
	wants->lines[KWL_KEY_ROW_SITE] = (uint8_t)card->site_lines;
	wants->lines[KWL_KEY_ROW_APP] = 1U;
	if (card->app.count != 0U)
		wants->lines[KWL_KEY_ROW_APP] = (uint8_t)card->app.count;

	/* The names a request may add. */
	if (view->origin[0] != '\0')
		wants->lines[KWL_KEY_ROW_ORIGIN] = (uint8_t)card->origin_lines;

	/* Says which page holds the frame. */
	if (view->framed)
		wants->lines[KWL_KEY_ROW_TOP] = 1U;

	/* A registration shows the account it is for. */
	if (view->create && view->user[0] != '\0')
		wants->lines[KWL_KEY_ROW_USER] = 1U;

	/* Counts the lines of the wrapped texts. */
	wants->lines[KWL_KEY_ROW_WARNING] = (uint8_t)card->warning.count;
	wants->lines[KWL_KEY_ROW_MODEL] = (uint8_t)card->model.count;
	wants->lines[KWL_KEY_ROW_NOTE] = (uint8_t)card->note.count;

	/* What to do, a long text's lines, or the sizes a short one may take. */
	if (card->words.count != 0U) {
		wants->lines[KWL_KEY_ROW_BODY] = 1U;
		text = card->words.text;
		wants->body_lines = card->words.count;

		/* It takes 36 unless it only waits, and 20 where it fits one line at it. */
		width = glass_text_width(server, SIZE_ICON, text);
		if (width <= space->entry && view->state != KWL_KEY_STATE_CHECKING && view->state != KWL_KEY_STATE_WAIT)
			wants->body_big = 1U;
		width = glass_text_width(server, SIZE_SIGN, text);
		if (width <= space->entry)
			wants->body_sign = 1U;
	}

	/* A long text counts its own lines at 15. */
	if (card->plain) {
		wants->plain = 1U;
		wants->lines[KWL_KEY_ROW_BODY] = (uint8_t)card->words.count;
	}

	/* The PIN's field with its keypad and status, or the picture. */
	if (card->pin)
		wants->lines[KWL_KEY_ROW_FIELD] = 1U;
	if (card->picture != KWL_KEY_PICTURE_NONE)
		wants->lines[KWL_KEY_ROW_PICTURE] = 1U;

	/*
	 * The time nearly over takes a line of its own where the PIN's status
	 * does not say it; a request long enough to say it keeps the line from
	 * the start, so that nothing moves when it comes.
	 */
	if (view->late_ms != 0U && !card->pin)
		wants->note_late = 1U;

	/* The accounts, and the buttons: OK beside Cancel only for a key registered already. */
	wants->accounts = kwl_key_view_rows();
	wants->buttons = 0U;
	if ((card->screen.buttons & (KWL_KEY_BUTTON_CANCEL | KWL_KEY_BUTTON_CLOSE)) != 0U)
		wants->buttons = 1U;

	/* An excluded key offers OK as well. */
	if (view->state == KWL_KEY_STATE_EXCLUDED)
		wants->buttons = 2U;

	/* A last screen is as tall as what it says. */
	if (view->state == KWL_KEY_STATE_EXCLUDED || view->state == KWL_KEY_STATE_NOTICE)
		wants->shrinks = 1U;
}

/* Draws the card's names: the mark, what is asked and who asks. */
static void
key_draw_names(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout)
{
	struct key_draw_block block;
	char line[KEY_DRAW_TEXT];
	const char *name;
	int32_t middle;
	int32_t limit;
	int32_t top;
	int32_t width;
	int32_t left;
	unsigned kept;

	/* The mark and the dialog's name, together in the middle. */
	middle = layout->text[0] + layout->text[1] / 2;
	limit = layout->text[1];
	top = layout->top[KWL_KEY_ROW_MARK];
	if (top >= 0) {
		name = kl_tr("Keiland security");
		width = (int32_t)KEY_DRAW_MARK + KEY_DRAW_MARK_GAP + glass_text_width(server, SIZE_BAR, name);
		left = middle - width / 2;

		/* The mark in its own colours: turned over for the dark appearance its pale petals would be black. */
		kept = kwl_accent_as_is(server);
		glass_draw_mark(server, command, left, top + 2, KEY_DRAW_MARK, GLASS_MARK_BAR, 1.0f);
		kwl_accent_done(server, kept);
		left += (int32_t)KEY_DRAW_MARK + KEY_DRAW_MARK_GAP;
		glass_draw_text(server, command, SIZE_BAR, left, top + 2 + KEY_DRAW_BASE_BAR, name, limit, key_draw_soft);
	}

	/* What is asked. */
	top = layout->top[KWL_KEY_ROW_HEADING];
	if (top >= 0)
		key_draw_block(server, command, SIZE_TITLE, &card->heading, middle, top + KEY_DRAW_BASE_TITLE, KEY_DRAW_LINE_STEP, limit, key_draw_soft);

	/* The site, keeping its end. */
	top = layout->top[KWL_KEY_ROW_SITE];
	if (top >= 0) {
		key_draw_site(server, card->site_size, view->site, limit, layout->site_lines, line, sizeof(line), &block);
		key_draw_block(server, command, card->site_size, &block, middle, top + KEY_DRAW_BASE_SITE, KEY_DRAW_SITE_STEP, limit, key_draw_ink);
	}

	/* The page when its host is another name, and the page it is embedded in. */
	top = layout->top[KWL_KEY_ROW_ORIGIN];
	if (top >= 0) {
		key_draw_fit(server, SIZE_BAR, kl_tr("Page: {1}"), view->origin, limit, layout->origin_lines, line, sizeof(line), &block);
		key_draw_block(server, command, SIZE_BAR, &block, middle, top + KEY_DRAW_BASE_BAR, KEY_DRAW_LINE_STEP, limit, key_draw_soft);
	}

	/* Names the top page when the request is in a frame. */
	top = layout->top[KWL_KEY_ROW_TOP];
	if (top >= 0 && view->top[0] != '\0') {
		key_draw_value(server, command, kl_tr("Embedded in {1}"), view->top, middle, top + KEY_DRAW_BASE_BAR, limit);
	} else if (top >= 0) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Embedded in {1}"), kl_tr("a page that cannot be identified"), (const char *)NULL);
		key_draw_middle(server, command, SIZE_BAR, middle, top + KEY_DRAW_BASE_BAR, line, limit, key_draw_soft);
	}

	/* The program: its name, or its path cut at the left. */
	top = layout->top[KWL_KEY_ROW_APP];
	if (top >= 0 && view->app_is_path)
		key_draw_value(server, command, kl_tr("Asked by {1}"), view->app, middle, top + KEY_DRAW_BASE_BAR, limit);
	else if (top >= 0)
		key_draw_block(server, command, SIZE_BAR, &card->app, middle, top + KEY_DRAW_BASE_BAR, KEY_DRAW_LINE_STEP, limit, key_draw_ink);

	/* The warning, the account to be registered and the note about the key. */
	top = layout->top[KWL_KEY_ROW_WARNING];
	if (top >= 0)
		key_draw_block(server, command, SIZE_BAR, &card->warning, middle, top + KEY_DRAW_BASE_BAR, KEY_DRAW_LINE_STEP, limit, key_draw_warning);

	/* Names the account of a registration. */
	top = layout->top[KWL_KEY_ROW_USER];
	if (top >= 0) {
		(void)kl_tr_format(line, sizeof(line), kl_tr("Account: {1}"), view->user, (const char *)NULL);
		key_draw_middle(server, command, SIZE_BAR, middle, top + KEY_DRAW_BASE_BAR, line, limit, key_draw_ink);
	}

	/* The note about the key's make and model. */
	top = layout->top[KWL_KEY_ROW_MODEL];
	if (top >= 0)
		key_draw_block(server, command, SIZE_BAR, &card->model, middle, top + KEY_DRAW_BASE_BAR, KEY_DRAW_LINE_STEP, limit, key_draw_soft);
}

/* Draws what to do at its size, the picture of the key and the note under it. */
static void
key_draw_state(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout)
{
	enum glass_size size;
	int32_t middle;
	int32_t limit;
	int32_t top;
	int32_t baseline;
	int32_t step;

	/* What to do, in the column of what is done. */
	middle = layout->entry[0] + layout->entry[1] / 2;
	limit = layout->entry[1];
	top = layout->top[KWL_KEY_ROW_BODY];
	if (top >= 0 && card->plain) {
		key_draw_block(server, command, SIZE_TITLE, &card->words, middle, top + KEY_DRAW_BASE_PLAIN, KEY_DRAW_LINE_STEP, limit, key_draw_ink);
	} else if (top >= 0 && layout->body_size == 24U) {
		/* At 24 it may take several lines, closer in a low card. */
		baseline = top + KEY_DRAW_BASE_WORDS;
		step = KEY_DRAW_WORDS_STEP;
		if (layout->space.shape == KWL_KEY_SHAPE_LOW) {
			baseline = top + KEY_DRAW_BASE_LOW_WORDS;
			step = KEY_DRAW_LOW_WORDS_STEP;
		}

		/* Its lines. */
		key_draw_block(server, command, SIZE_SEARCH, &card->words, middle, baseline, step, limit, key_draw_ink);
	} else if (top >= 0) {
		/* One line, at the size the layout chose. */
		size = SIZE_TITLE;
		baseline = top + KEY_DRAW_BASE_PLAIN;
		if (layout->body_size == 36U) {
			size = SIZE_ICON;
			baseline = top + KEY_DRAW_BASE_BIG;
		} else if (layout->body_size == 20U) {
			size = SIZE_SIGN;
			baseline = top + KEY_DRAW_BASE_SIGN;
		}

		/* The line. */
		key_draw_middle(server, command, size, middle, baseline, card->words.text, limit, key_draw_ink);
	}

	/* The picture, when it fits. */
	if (layout->picture[3] > 0)
		kwl_key_picture_draw(server, command, card->picture, layout->picture);

	/* The picture's note, then the line saying that the time is nearly over. */
	top = layout->top[KWL_KEY_ROW_NOTE];
	if (top < 0)
		return;
	baseline = top + KEY_DRAW_BASE_BAR;
	if (layout->note) {
		key_draw_block(server, command, SIZE_BAR, &card->note, middle, baseline, KEY_DRAW_LINE_STEP, limit, key_draw_soft);
		baseline += (int32_t)card->note.count * KEY_DRAW_LINE_STEP;
	}

	/* The PIN's status says it there instead. */
	if (card->late && !card->pin)
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, card->late_line, limit, key_draw_warning);
}

/* Draws the PIN's status under its field: two lines, or the one that matters most. */
static void
key_draw_lines(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_key_view *view,
	const struct key_draw_card *card,
	const struct kwl_key_ask_layout *layout)
{
	const char *tries;
	const char *first;
	const char *only;
	const float *ink;
	char both[2U * KEY_DRAW_STATUS];
	int32_t middle;
	int32_t limit;
	int32_t top;
	int32_t baseline;
	int32_t width;

	/* Only where the card holds them. */
	top = layout->top[KWL_KEY_ROW_STATUS];
	if (top < 0)
		return;

	/* The status is in the column of the field. */
	middle = layout->entry[0] + layout->entry[1] / 2;
	limit = layout->entry[1];
	baseline = top + KEY_DRAW_BASE_BAR;
	first = card->status_first;

	/* The tries left, short where the whole line does not fit. */
	tries = card->status_tries;
	width = glass_text_width(server, SIZE_BAR, tries);
	if (width > limit)
		tries = card->status_short;

	/* A warning uses the warning ink; so does the time nearly over, on its line. */
	ink = key_draw_soft;
	if (card->status_warns || (first != NULL && first == card->late_line))
		ink = key_draw_warning;

	/*
	 * One line: the tries when few are left, after "Wrong PIN." where both
	 * fit; else what happened, else the tries.
	 */
	if (layout->status_lines < 2U) {
		only = first;
		if (only == NULL)
			only = tries;
		if (view->retries != 0U && view->retries <= 3U && tries[0] != '\0') {
			only = tries;
			if (view->wrong != 0 && first != NULL && first != card->late_line) {
				(void)snprintf(both, sizeof(both), "%s %s", first, card->status_short);
				width = glass_text_width(server, SIZE_BAR, both);
				if (width <= limit)
					only = both;
			}
		}
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, only, limit, ink);
		return;
	}

	/* The first line. */
	if (first != NULL) {
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, first, limit, ink);
		baseline += KEY_DRAW_LINE_STEP;
	}

	/* The tries, warning only as they or a wrong PIN warn. */
	ink = key_draw_soft;
	if (card->status_warns)
		ink = key_draw_warning;
	if (tries[0] != '\0')
		key_draw_middle(server, command, SIZE_BAR, middle, baseline, tries, limit, ink);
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
	static const float rim_wrong[4] = { 0.72f, 0.12f, 0.10f, 0.90f };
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

	/* A blue rim (the warning's after a wrong PIN), fainter while the keys' choice is elsewhere, around a white box. */
	if (view->wrong != 0)
		memcpy(rim, rim_wrong, sizeof(rim));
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
		key_draw_ring(server, command, rect, KEY_DRAW_FIELD_RADIUS, KEY_DRAW_RING, key_draw_ink);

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
			key_draw_ring(server, command, layout->account[row], KEY_DRAW_RADIUS, KEY_DRAW_RING, key_draw_ink);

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
			key_draw_ring(server, command, layout->button[1], KEY_DRAW_RADIUS, KEY_DRAW_BUTTON_RING, key_draw_soft);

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
		key_draw_ring(server, command, layout->button[0], KEY_DRAW_RADIUS, KEY_DRAW_BUTTON_RING, key_draw_soft);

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
	width = glass_text_width(server, SIZE_TITLE, label);
	if (width > rect[2] - 24)
		width = rect[2] - 24;

	/* Writes the label over the button and puts the accent back. */
	glass_draw_text(server, command, SIZE_TITLE, rect[0] + (rect[2] - width) / 2, rect[1] + rect[3] / 2 + KEY_DRAW_BASE_BUTTON, label,
	    rect[2] - 24, ink);
	kwl_accent_done(server, kept);
}

/* Draws the ring of the keys' choice behind an item, of a width and an ink. */
static void
key_draw_ring(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	float radius,
	int width,
	const float *ink)
{
	glass_draw_solid(
		server,
		command,
		(float)(rect[0] - width),
		(float)(rect[1] - width),
		(float)(rect[2] + 2 * width),
		(float)(rect[3] + 2 * width),
		radius + (float)width,
		ink);
}

/*
 * Wraps a text to fit limit pixels, at most most lines (text-wrap.c).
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
	/* The text and where its lines are. */
	block->text = text;
	block->count = kwl_text_wrap(server, size, text, limit, most, block->start, block->length);
}

/* Draws a wrapped text's lines, each centred, step below the one before. */
static void
key_draw_block(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	const struct key_draw_block *block,
	int32_t middle,
	int32_t baseline,
	int32_t step,
	int32_t limit,
	const float *ink)
{
	char piece[KEY_DRAW_PIECE];
	unsigned index;

	/* Draws the block's lines, one below the other. */
	for (index = 0U; index < block->count; index++) {
		memcpy(piece, block->text + block->start[index], block->length[index]);
		piece[block->length[index]] = '\0';
		key_draw_middle(server, command, size, middle, baseline + (int32_t)index * step, piece, limit, ink);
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

/*
 * Formats pattern with value and breaks it into at most most lines of limit
 * pixels, losing the value's left (marked with "...") when the lines cannot
 * hold it whole.  out, of at least the pattern, the value and three bytes
 * more, is what block's lines are in.
 */
static void
key_draw_fit(
	struct kwl_server *server,
	enum glass_size size,
	const char *pattern,
	const char *value,
	int32_t limit,
	unsigned most,
	char *out,
	size_t out_size,
	struct key_draw_block *block)
{
	char tail[KEY_DRAW_TEXT];
	size_t length;
	size_t low;
	size_t high;
	size_t half;
	size_t start;
	int fits;

	/* Whole when it fits. */
	(void)kl_tr_format(out, out_size, pattern, value, (const char *)NULL);
	fits = key_draw_split(server, size, out, limit, most, block);
	if (fits)
		return;

	/* The first byte whose character starts a tail that fits, found by halves. */
	length = strlen(value);
	low = 0U;
	high = length;
	while (low < high) {
		half = low + (high - low) / 2U;
		start = half;
		while (start < length && ((unsigned char)value[start] & 0xC0U) == 0x80U)
			start++;

		/* Breaks the tail with the dots in front. */
		(void)snprintf(tail, sizeof(tail), "...%s", value + start);
		(void)kl_tr_format(out, out_size, pattern, tail, (const char *)NULL);
		fits = key_draw_split(server, size, out, limit, most, block);
		if (fits) {
			high = half;
		} else {
			low = half + 1U;
		}
	}

	/* Succeeded: from that character on. */
	start = low;
	while (start < length && ((unsigned char)value[start] & 0xC0U) == 0x80U)
		start++;

	/* Writes the dots and the tail, and breaks them. */
	(void)snprintf(tail, sizeof(tail), "...%s", value + start);
	(void)kl_tr_format(out, out_size, pattern, tail, (const char *)NULL);
	(void)key_draw_split(server, size, out, limit, most, block);
}

/*
 * Breaks a text into at most most lines of limit pixels, at characters, the
 * lines filled from its end: a later line holds as much of the end as fits,
 * the first line what is left.  Returns 1 when every line fits, 0 when the
 * first is still too long (it is cut where it is drawn).
 */
static int
key_draw_split(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t limit,
	unsigned most,
	struct key_draw_block *block)
{
	char piece[KEY_DRAW_TEXT];
	size_t from[KEY_DRAW_LINES];
	size_t to[KEY_DRAW_LINES];
	size_t end;
	size_t low;
	size_t high;
	size_t half;
	size_t start;
	unsigned count;
	unsigned index;
	int32_t width;

	/* A block holds no more lines than this. */
	if (most > KEY_DRAW_LINES)
		most = KEY_DRAW_LINES;

	/* The later lines, from the end. */
	end = strlen(text);
	count = 0U;
	while (count + 1U < most) {
		/* What is left fits one line. */
		(void)snprintf(piece, sizeof(piece), "%.*s", (int)end, text);
		width = glass_text_width(server, size, piece);
		if (width <= limit)
			break;

		/* The first byte whose character starts a tail of what is left that fits, found by halves. */
		low = 0U;
		high = end;
		while (low < high) {
			half = low + (high - low) / 2U;
			start = half;
			while (start < end && ((unsigned char)text[start] & 0xC0U) == 0x80U)
				start++;

			/* Measures the tail. */
			(void)snprintf(piece, sizeof(piece), "%.*s", (int)(end - start), text + start);
			width = glass_text_width(server, size, piece);
			if (width <= limit) {
				high = half;
			} else {
				low = half + 1U;
			}
		}
		start = low;
		while (start < end && ((unsigned char)text[start] & 0xC0U) == 0x80U)
			start++;

		/* Not one character fits: the first line takes what is left. */
		if (start >= end)
			break;

		/* Keeps the line. */
		from[count] = start;
		to[count] = end;
		count++;
		end = start;
	}

	/* The first line: what is left, its end where it is too long to draw. */
	from[count] = 0U;
	if (end >= KEY_DRAW_PIECE) {
		from[count] = end - (KEY_DRAW_PIECE - 1U);
		while (from[count] < end && ((unsigned char)text[from[count]] & 0xC0U) == 0x80U)
			from[count]++;
	}
	to[count] = end;
	count++;

	/* The block's lines, the first one first. */
	block->text = text;
	block->count = count;
	for (index = 0U; index < count; index++) {
		block->start[index] = from[count - 1U - index];
		block->length[index] = to[count - 1U - index] - from[count - 1U - index];
	}

	/* Succeeded when the first line fits too. */
	(void)snprintf(piece, sizeof(piece), "%.*s", (int)end, text);
	width = glass_text_width(server, size, piece);
	return width <= limit;
}

/*
 * Breaks the site as key_draw_fit does, and two lines right after a '.' where
 * one leaves the second line at least half full, so that the second line does
 * not read as another name.  A site the lines hold whole is broken at a '.'
 * only when the first line holds what is before it; one they cannot hold may
 * lose a little more of its left.  The end is always kept.
 */
static void
key_draw_site(
	struct kwl_server *server,
	enum glass_size size,
	const char *site,
	int32_t limit,
	unsigned most,
	char *out,
	size_t out_size,
	struct key_draw_block *block)
{
	char head[KEY_DRAW_TEXT];
	char cut[KEY_DRAW_TEXT];
	size_t length;
	size_t at;
	size_t first;
	int32_t width;
	int whole;
	int differs;

	/* Broken at characters. */
	key_draw_fit(server, size, "{1}", site, limit, most, out, out_size, block);
	if (block->count != 2U)
		return;
	differs = strncmp(out, "...", 3U);
	whole = differs != 0;

	/* The earliest '.' after which the rest fits one line, which makes the longest second line. */
	length = strlen(site);
	width = 0;
	for (at = 1U; at < length; at++) {
		if (site[at - 1U] != '.')
			continue;
		width = glass_text_width(server, size, site + at);
		if (width <= limit)
			break;
	}

	/* None, or too little after it. */
	if (at >= length || 2 * width < limit)
		return;

	/* What comes before it: cut at its left only where the two lines could not hold the site anyway. */
	(void)snprintf(head, sizeof(head), "%.*s", (int)at, site);
	width = glass_text_width(server, size, head);
	if (whole && width > limit)
		return;
	key_draw_tail(server, size, head, limit, cut, sizeof(cut));

	/* The two lines, one after the other. */
	first = strlen(cut);
	(void)snprintf(out, out_size, "%s%s", cut, site + at);
	block->text = out;
	block->count = 2U;
	block->start[0] = 0U;
	block->length[0] = first;
	block->start[1] = first;
	block->length[1] = length - at;
}
