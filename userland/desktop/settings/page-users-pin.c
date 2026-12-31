/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Sign-in page's PIN card: the PIN of four to six digits that signs in
 * and unlocks on this computer's screen (docs/architecture/security.md,
 * "Changing the PIN from the desktop").
 *
 * The card says whether a PIN is set, as the desktop tells it
 * (libkeiland's kl_system_account_pin_state), and has Set Up PIN (Change
 * PIN when one is set).  On a computer that can hold a Secure PIN (or for
 * a person who has one) the card has a row each for the Secure PIN and the
 * PIN, one of which is used.  A button asks the desktop for the change
 * (kl_system_account_change): the desktop asks for everything secret in a
 * dialog of its own, so Settings takes and sends no password and no PIN.
 * A change that was made, or that the person did not go on with, says
 * nothing here (the card's words follow, and the desktop notifies); a chip
 * that is not the one used before is said in the Secure PIN's row, whose
 * button then makes the Secure PIN anew; any other answer is said in the
 * popup (dialog.c).  A desktop without the change (KL_SYSTEM_HAS_SIGN_IN)
 * says so and offers none.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <string.h>

/* The card's controls: the PIN's button and the Secure PIN's. */
#define SOFT_APPLY		210
#define SOFT_APPLY_SECURE	211

/* The text sizes of a row. */
#define SOFT_TEXT_SUB		13U
#define SOFT_TEXT_ROW		15U

/*
 * The card with two rows: its sides' margin; how far above the content's
 * edge of a titled card its sentence starts, and that edge below the card's
 * top (libkeiland's); the height of a name's line and of a sentence's; a
 * row's margin above and below; the space under the card's sentence and
 * under the last row; the space between a row's words and its button, the
 * button's height (libkeiland's) and the room of the dot of the one used.
 */
#define SOFT_SIDE		20
#define SOFT_LIFT		4
#define SOFT_CONTENT		46
#define SOFT_NAME_LINE		20
#define SOFT_LINE		18
#define SOFT_ROW_PAD		12
#define SOFT_UNDER		8
#define SOFT_GAP		16
#define SOFT_BUTTON		32
#define SOFT_DOT		14

/*
 * The most lines a sentence takes, the last one cut when it is longer: two,
 * and three for the chip that is not the one before, whose sentence says
 * what the next press does and does not fit in two on a narrow card.
 */
#define SOFT_LINES		2
#define SOFT_LINES_CHANGED	3

/* The room of a refusal's word. */
#define SOFT_REASON		32U

/*
 * One row of the two: what signs in by name, the sentence of its state and
 * the most lines it takes, its button and control, whether it is the one
 * used now (a dot), and whether its name is quiet (it is not used since the
 * other is).
 */
struct soft_row {
	const char *name;
	const char *state;
	const char *button;
	int lines;
	int index;
	int used;
	int quiet;
};

/*
 * The refusals that have words of their own, for the popup; any other is
 * said as a change that could not be made.  The messages are translated
 * where they are shown (they are listed in settings.keys).
 */
static const struct {
	const char *word;
	const char *message;
} soft_refusals[] = {
	{ "device", "The security chip did not answer. Nothing was changed." },
	{ "chip-gone", "The security chip did not answer. Nothing was changed." },
	{ "chip-owned", "Another system has locked the security chip, so the Secure PIN cannot be used." },
	{ "chip-unfit", "This security chip cannot hold a Secure PIN." },
	{ "chip-none", "This security chip cannot hold a Secure PIN." },
	{ "chip-locked", "The security chip takes no new PIN for now, after too many wrong tries. Leave the computer on and try again later." },
	{ "busy", "Another check is under way. Try again in a moment." },
	{ "locked-account", "Your account is locked: it cannot have a PIN." }
};

static int soft_available(const struct se_app *app);
static int soft_state(const struct se_app *app, unsigned *state, int *secure);
static int soft_has_rows(unsigned state, int secure);
static int soft_rows_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, unsigned state);
static int soft_row_room(struct se_app *app, const struct soft_row *row, int width);
static int soft_row_height(struct se_app *app, const struct soft_row *row, int width);
static int soft_row_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int width, const struct soft_row *row, int enabled);
static size_t soft_break(struct se_app *app, const char *text, int width);
static int soft_lines(struct se_app *app, const char *text, int width, int most);
static int soft_text_draw(struct se_app *app, struct kl_canvas *canvas, const char *text, int x, int y, int width, int most, kl_color color);
static void soft_ask(struct se_app *app, uint32_t what);
static const char *soft_refused(const char *reason);
static void soft_say(struct se_app *app, int error, const char *reason);
static int soft_ready(const struct se_app *app);

/*
 * Draws the PIN card from a top edge; returns the edge below it.
 */
int
se_keys_soft_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const char *apply;
	const char *words;
	unsigned state;
	int secure;
	int available;
	int busy;
	int set;
	int known;
	int rows;
	int apply_width;
	int height;
	int bottom;
	int y;

	/* Without the change, a short card that says so. */
	available = soft_available(app);
	if (!available) {
		height = 64 + 50;
		y = se_card_begin(app, canvas, x, top, width, height, kl_tr("PIN"), kl_tr("A PIN of four to six digits that signs in and unlocks on this computer's screen."));
		(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 24, kl_tr("This desktop cannot set a PIN here."), SOFT_TEXT_ROW, 0, width - 40, SE_COLOR_TEXT_SECONDARY);
		return top + height;
	}

	/* What the desktop told of the PIN, and whether there is a Secure PIN to show beside it. */
	known = soft_state(app, &state, &secure);
	rows = 0;
	if (known)
		rows = soft_has_rows(state, secure);

	/* A row each for the Secure PIN and the PIN. */
	if (rows) {
		bottom = soft_rows_draw(app, canvas, x, top, width, state);
		return bottom;
	}

	/* Otherwise the PIN alone: whether one is set now. */
	height = 64 + 36 + 56;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("PIN"), kl_tr("A PIN of four to six digits that signs in and unlocks on this computer's screen."));
	set = 0;
	words = kl_tr("Looking for your PIN...");
	if (known && state == KL_ACCOUNT_PIN_NONE)
		words = kl_tr("No PIN is set. The login and locked screens take your password.");
	if (known && state != KL_ACCOUNT_PIN_NONE) {
		set = 1;
		words = kl_tr("A PIN is set. The login and locked screens ask for it first.");
	}

	/* Said under the sentence. */
	(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 22, words, SOFT_TEXT_SUB, 0, width - 40, SE_COLOR_TEXT_SECONDARY);
	y += 36;

	/* The button at the right: Set Up PIN (Change PIN); not pressable while a change or a popup is under way. */
	apply = kl_tr("Set Up PIN");
	if (set)
		apply = kl_tr("Change PIN");
	busy = app->keys.asked || app->dialog.open;
	apply_width = se_button_width(app, apply);
	(void)se_button_draw(app, canvas, x + width - 20 - apply_width, y + 8, apply, 1, known && !busy, SOFT_APPLY);

	/* The edge below the card. */
	return top + height;
}

/*
 * Carries out a click on a control of the card.  Returns 1 when the
 * control was the card's.
 */
int
se_keys_soft_press(
	struct se_app *app,
	int index)
{
	unsigned state;
	uint32_t what;
	int secure;
	int known;
	int rows;

	/* Not the card's. */
	if (index != SOFT_APPLY && index != SOFT_APPLY_SECURE)
		return 0;

	/* One change at a time, once the desktop has told of the PIN. */
	known = soft_state(app, &state, &secure);
	if (!known || app->keys.asked || app->dialog.open)
		return 1;

	/* The PIN, or the Secure PIN of the card that shows one. */
	what = KL_ACCOUNT_CHANGE_SET_PIN;
	if (index == SOFT_APPLY_SECURE) {
		rows = soft_has_rows(state, secure);
		if (!rows)
			return 1;
		what = KL_ACCOUNT_CHANGE_SET_SECURE_PIN;

		/* A chip that is not the one before takes a new Secure PIN in place of the old one. */
		if (state == KL_ACCOUNT_PIN_AGAIN || app->keys.chip_changed)
			what = KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN;
	}

	/* The change, which the desktop carries out. */
	soft_ask(app, what);

	/* Taken. */
	return 1;
}

/* Takes the popup's action for what went wrong: Done and Cancel close it. */
void
se_keys_soft_act(
	struct se_app *app,
	unsigned action)
{
	/* Only the two buttons close it; being left alone changes nothing, there is nothing secret in it. */
	if (action != SE_DIALOG_PRIMARY && action != SE_DIALOG_CANCEL)
		return;

	/* Closed. */
	se_keys_end(app);
}

/* Takes the answer of the PIN's change. */
void
se_keys_soft_result(
	struct se_app *app,
	int error)
{
	struct se_keys *keys;
	char reason[SOFT_REASON];
	int refused;
	int same;

	/* No longer awaited, whatever page is shown now. */
	keys = &app->keys;
	keys->asked = 0;
	se_log("KEYS pin result request=%u errno=%d", keys->request, error);

	/* A change of either kind that went through forgets a chip refused before. */
	if (error == 0)
		keys->chip_changed = 0;

	/* A refusal's word. */
	reason[0] = '\0';
	if (error == EPERM) {
		refused = kl_system_account_refusal(app->system, keys->request, reason, sizeof(reason));
		if (!refused)
			reason[0] = '\0';
	}

	/* A chip that is not the one before is remembered, and said by the Secure PIN's row. */
	same = strcmp(reason, "chip-changed");
	if (same == 0)
		keys->chip_changed = 1;

	/* A popup of another wizard (not to be expected) is left as it is. */
	if (app->dialog.open) {
		se_log("KEYS pin result under a popup");
		return;
	}

	/* No change under way any more. */
	keys->flow = SE_KEYS_FLOW_NONE;

	/* Made, not gone on with, or a changed chip (said in the card): no popup. */
	if (error == 0 || error == ECANCELED || same == 0)
		return;

	/* Said in the popup. */
	soft_say(app, error, reason);
}

/* Tells whether the desktop takes the change (KL_SYSTEM_HAS_SIGN_IN). */
static int
soft_available(
	const struct se_app *app)
{
	unsigned bits;

	/* No desktop system. */
	if (app->system == NULL)
		return 0;

	/* Its sign-in. */
	bits = kl_system_capabilities(app->system);
	if ((bits & KL_SYSTEM_HAS_SIGN_IN) == 0U)
		return 0;

	/* Offered. */
	return 1;
}

/*
 * Tells whether the desktop has told the PIN's state (1), and sets the
 * state (KL_ACCOUNT_PIN_*) and whether the computer can hold a Secure PIN.
 */
static int
soft_state(
	const struct se_app *app,
	unsigned *state,
	int *secure)
{
	int password;
	int error;

	/* Not known before the desktop told it. */
	*state = KL_ACCOUNT_PIN_NONE;
	*secure = 0;
	if (app->system == NULL)
		return 0;
	error = kl_system_account_pin_state(app->system, state, secure, &password);
	if (error != 0)
		return 0;

	/* Succeeded: known. */
	return 1;
}

/* Tells whether the card has two rows: a computer that can hold a Secure PIN, or a person who has one. */
static int
soft_has_rows(
	unsigned state,
	int secure)
{
	/* A computer that can hold one. */
	if (secure)
		return 1;

	/* A Secure PIN that is there, usable or to be made again. */
	if (state == KL_ACCOUNT_PIN_SECURE || state == KL_ACCOUNT_PIN_AGAIN)
		return 1;

	/* The PIN alone. */
	return 0;
}

/* Draws the card of the Secure PIN's row and the PIN's; returns the edge below it. */
static int
soft_rows_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	unsigned state)
{
	struct soft_row secure_row;
	struct soft_row pin_row;
	const char *sentence;
	int sentence_lines;
	int secure_height;
	int pin_height;
	int height;
	int busy;
	int changed;
	int y;

	/* The Secure PIN's row: kept by the chip, taken up by a person with a PIN, or in use. */
	secure_row.name = kl_tr("Secure PIN");
	secure_row.state = kl_tr("Kept by this computer's security chip.");
	secure_row.button = kl_tr("Set Up");
	secure_row.lines = SOFT_LINES;
	secure_row.index = SOFT_APPLY_SECURE;
	secure_row.used = 0;
	secure_row.quiet = 0;
	if (state == KL_ACCOUNT_PIN_SET)
		secure_row.button = kl_tr("Use This");
	if (state == KL_ACCOUNT_PIN_SECURE) {
		secure_row.state = kl_tr("In use.");
		secure_row.button = kl_tr("Change Secure PIN");
		secure_row.used = 1;
	}

	/* A chip that is not the one before: the Secure PIN is to be set up again. */
	changed = 0;
	if (state == KL_ACCOUNT_PIN_AGAIN || app->keys.chip_changed)
		changed = 1;
	if (changed) {
		secure_row.state = kl_tr("The security chip is not the one used before. Setting it up again replaces the old Secure PIN.");
		secure_row.button = kl_tr("Set Up");
		secure_row.lines = SOFT_LINES_CHANGED;
		secure_row.used = 0;
	}

	/* The PIN's row: kept in a file, in use, or set aside for the Secure PIN. */
	pin_row.name = kl_tr("PIN");
	pin_row.state = kl_tr("Kept in a file on this computer.");
	pin_row.button = kl_tr("Set Up");
	pin_row.lines = SOFT_LINES;
	pin_row.index = SOFT_APPLY;
	pin_row.used = 0;
	pin_row.quiet = 0;
	if (state == KL_ACCOUNT_PIN_SET) {
		pin_row.state = kl_tr("In use.");
		pin_row.button = kl_tr("Change PIN");
		pin_row.used = 1;
	}

	/* A person with a Secure PIN does not use the PIN. */
	if (state == KL_ACCOUNT_PIN_SECURE || state == KL_ACCOUNT_PIN_AGAIN) {
		pin_row.state = kl_tr("Not used, since you have a Secure PIN.");
		pin_row.button = kl_tr("Use This");
		pin_row.quiet = 1;
	}

	/* The card's height, from the lines each sentence takes. */
	sentence = kl_tr("The digits that sign in and unlock on this computer's screen. One of the two is used.");
	sentence_lines = soft_lines(app, sentence, width - 2 * SOFT_SIDE, SOFT_LINES);
	secure_height = soft_row_height(app, &secure_row, width);
	pin_height = soft_row_height(app, &pin_row, width);
	height = SOFT_CONTENT - SOFT_LIFT + sentence_lines * SOFT_LINE + SOFT_UNDER + secure_height + pin_height + SOFT_UNDER;

	/* The card, its sentence drawn here since it may take two lines. */
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("PIN"), NULL);
	y -= SOFT_LIFT;
	y = soft_text_draw(app, canvas, sentence, x + SOFT_SIDE, y, width - 2 * SOFT_SIDE, SOFT_LINES, SE_COLOR_TEXT_SECONDARY);
	y += SOFT_UNDER;

	/* The rows, not pressable while a change or a popup is under way. */
	busy = app->keys.asked || app->dialog.open;
	y = soft_row_draw(app, canvas, x, y, width, &secure_row, !busy);
	(void)soft_row_draw(app, canvas, x, y, width, &pin_row, !busy);

	/* The edge below the card. */
	return top + height;
}

/* Gives the width of a row's sentence: the card's less its margins, the button, the space before it and the dot. */
static int
soft_row_room(
	struct se_app *app,
	const struct soft_row *row,
	int width)
{
	int button_width;
	int room;

	/* The words beside the button. */
	button_width = se_button_width(app, row->button);
	room = width - 2 * SOFT_SIDE - button_width - SOFT_GAP;
	if (row->used)
		room -= SOFT_DOT;

	/* The sentence's room. */
	return room;
}

/* Gives a row's height: its margins, its name and its sentence's lines. */
static int
soft_row_height(
	struct se_app *app,
	const struct soft_row *row,
	int width)
{
	int room;
	int lines;

	/* The lines the sentence takes beside the button. */
	room = soft_row_room(app, row, width);
	lines = soft_lines(app, row->state, room, row->lines);

	/* The row's height. */
	return 2 * SOFT_ROW_PAD + SOFT_NAME_LINE + lines * SOFT_LINE;
}

/* Draws one row from a top edge, under a line; returns the edge below it. */
static int
soft_row_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	int width,
	const struct soft_row *row,
	int enabled)
{
	kl_color ink;
	int height;
	int room;
	int button_width;
	int left;
	int top;
	int baseline;

	/* The line that parts it from what is above. */
	kl_canvas_line(canvas, (float)(x + SOFT_SIDE), (float)y + 0.5f, (float)(x + width - SOFT_SIDE), (float)y + 0.5f, 1.0f, SE_COLOR_SEPARATOR);

	/* The name, quiet when it is not the one used because of the other. */
	height = soft_row_height(app, row, width);
	button_width = se_button_width(app, row->button);
	ink = SE_COLOR_TEXT;
	if (row->quiet)
		ink = SE_COLOR_TEXT_SECONDARY;
	baseline = kl_text_center(SOFT_TEXT_ROW, y + SOFT_ROW_PAD, SOFT_NAME_LINE);
	(void)kl_text_draw_fit(app->text, canvas, x + SOFT_SIDE, baseline, row->name, SOFT_TEXT_ROW, 0, width - 2 * SOFT_SIDE - button_width - SOFT_GAP, ink);

	/* Its sentence, after a dot when it is the one used. */
	left = x + SOFT_SIDE;
	top = y + SOFT_ROW_PAD + SOFT_NAME_LINE;
	room = soft_row_room(app, row, width);
	if (row->used) {
		se_dot_draw(canvas, (float)left + 4.5f, (float)top + (float)SOFT_LINE * 0.5f, SE_COLOR_GOOD);
		left += SOFT_DOT;
	}

	/* The sentence's lines. */
	(void)soft_text_draw(app, canvas, row->state, left, top, room, row->lines, SE_COLOR_TEXT_SECONDARY);

	/* The button at the right, in the middle of the row. */
	(void)se_button_draw(app, canvas, x + width - SOFT_SIDE - button_width, y + (height - SOFT_BUTTON) / 2, row->button, 0, enabled, row->index);

	/* The edge below the row. */
	return y + height;
}

/* Gives how many bytes of a sentence go on its first line of a width, 0 when it fits on one. */
static size_t
soft_break(
	struct se_app *app,
	const char *text,
	int width)
{
	size_t length;

	/* Where the first line would end. */
	length = kl_text_break(app->text, text, SOFT_TEXT_SUB, 0, width);
	if (text[length] == '\0')
		return 0U;

	/* Broken there. */
	return length;
}

/* Gives how many lines a sentence takes in a width, at most the most. */
static int
soft_lines(
	struct se_app *app,
	const char *text,
	int width,
	int most)
{
	size_t length;
	int lines;

	/* Each break while there is a line more to take. */
	lines = 1;
	while (lines < most) {
		length = soft_break(app, text, width);
		if (length == 0U)
			break;
		while (text[length] == ' ')
			length++;
		text += length;
		lines++;
	}

	/* The lines it takes. */
	return lines;
}

/* Draws a sentence on lines of a width from a top edge, at most the most (the last one cut when longer); returns the edge below it. */
static int
soft_text_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	const char *text,
	int x,
	int y,
	int width,
	int most,
	kl_color color)
{
	size_t length;
	int baseline;
	int lines;

	/* Each line that breaks, without the space it broke at. */
	baseline = kl_text_center(SOFT_TEXT_SUB, y, SOFT_LINE);
	lines = 1;
	while (lines < most) {
		length = soft_break(app, text, width);
		if (length == 0U)
			break;
		(void)kl_text_draw(app->text, canvas, x, baseline, text, length, SOFT_TEXT_SUB, 0, color);
		while (text[length] == ' ')
			length++;
		text += length;
		baseline += SOFT_LINE;
		lines++;
	}

	/* The rest on the last line. */
	(void)kl_text_draw_fit(app->text, canvas, x, baseline, text, SOFT_TEXT_SUB, 0, width, color);

	/* The edge below the lines. */
	return y + lines * SOFT_LINE;
}

/* Asks the desktop for a change (KL_ACCOUNT_CHANGE_*); a desktop not asked is said at once. */
static void
soft_ask(
	struct se_app *app,
	uint32_t what)
{
	struct se_keys *keys;
	uint32_t request;
	int error;

	/* What is changed, for the words of the answer. */
	keys = &app->keys;
	keys->change = what;

	/* Asked for the window the person pressed in; the request leaves with the next flush. */
	error = kl_system_account_change(app->system, app->kl_window, what, &request);
	if (error != 0) {
		se_log("KEYS pin errno=%d", error);
		soft_say(app, error, "");
		return;
	}

	/* Succeeded: awaited until the answer. */
	keys->asked = 1;
	keys->request = request;
	keys->flow = SE_KEYS_FLOW_PIN_SET;
	app->dirty = 1;
	se_log("KEYS pin request=%u", request);
}

/* Gives the line for a refusal's word. */
static const char *
soft_refused(
	const char *reason)
{
	const char *message;
	size_t index;
	int same;

	/* The word's own line. */
	for (index = 0U; index < sizeof(soft_refusals) / sizeof(soft_refusals[0]); index++) {
		same = strcmp(reason, soft_refusals[index].word);
		if (same == 0) {
			message = kl_tr(soft_refusals[index].message);
			return message;
		}
	}

	/* Any other: not made. */
	message = kl_tr("The PIN could not be changed.");
	return message;
}

/* Says in the popup why the PIN or the Secure PIN was not changed: one line and Done. */
static void
soft_say(
	struct se_app *app,
	int error,
	const char *reason)
{
	const char *title;
	const char *message;

	/* What went wrong. */
	switch (error) {
	case EPERM:
		message = soft_refused(reason);
		break;
	case EBUSY:
		message = kl_tr("Another check is under way. Try again in a moment.");
		break;
	case ENOTSUP:
		message = kl_tr("This desktop cannot set a PIN.");
		break;
	default:
		message = kl_tr("The PIN could not be changed.");
		break;
	}

	/* Under the name of what was being changed. */
	title = kl_tr("PIN");
	if (app->keys.change != KL_ACCOUNT_CHANGE_SET_PIN)
		title = kl_tr("Secure PIN");

	/* The popup's one step, its end. */
	se_dialog_open(app, se_keys_soft_act, soft_ready);
	se_dialog_step(app, title, 0U, 0U, message, kl_tr("Done"), 0);
	se_dialog_final(app);
}

/* The popup's Done may always be pressed. */
static int
soft_ready(
	const struct se_app *app)
{
	(void)app;

	/* Ready. */
	return 1;
}
