/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The card of a question (ask.h), drawn where the details or the form have
 * room for it.  A password or a passphrase has its field, which takes the
 * keyboard unless the user types somewhere else.  A new key is shown with its
 * whole fingerprint, and its card never takes the keyboard by itself, so that
 * a key pressed for something else does not accept it.  Long names, hosts and
 * fingerprints are broken over lines, never cut.  Another question, or none,
 * wipes what was typed.
 */

#include "userland/desktop/remotefiles/ask.h"

#include "userland/desktop/remotefiles/view-text.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The card's inner margin, the space between its parts and between buttons, and the buttons' least width. */
#define ASK_PAD			12
#define ASK_GAP			8
#define ASK_BUTTON_MIN		88

/* The text sizes. */
#define ASK_TEXT_TITLE		16U
#define ASK_TEXT_BODY		14U
#define ASK_TEXT_NOTE		12U

/* The room of the title. */
#define ASK_TITLE		1024U

/* The widgets' ids, apart from those of the other parts of the window. */
#define ASK_ID_FIELD		501U
#define ASK_ID_CANCEL		502U
#define ASK_ID_CONNECT		503U

/*
 * The card: the question shown, whether there is one, whether it is new (its
 * keyboard not yet given), and what is typed, which is wiped with the question.
 */
struct rf_ask {
	struct rf_client_question question;
	int shown;
	int fresh;
	struct kl_field field;
};

static int ask_parts(struct rf_ask *ask, struct rf_draw *draw, int x, int y, int width, int drawing, struct rf_view_wish *wish);
static void ask_keyboard(struct rf_ask *ask, struct rf_draw *draw);
static int ask_buttons(struct rf_ask *ask, struct rf_draw *draw, int x, int y, int width, int drawing, struct rf_view_wish *wish);
static void ask_choose(const struct rf_ask *ask, struct rf_view_wish *wish, enum rf_view_action action);

/*
 * Makes the card, with no question.
 */
int
rf_ask_open(
	struct rf_ask **ask)
{
	struct rf_ask *made;

	/* Nothing is shown at the start. */
	made = calloc(1U, sizeof(*made));
	*ask = made;
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the card can be shown. */
	return 0;
}

/*
 * Lets go of the card, wiping what was typed.
 */
void
rf_ask_close(
	struct rf_ask *ask)
{
	/* Nothing was made. */
	if (ask == NULL)
		return;

	/* What was typed goes first. */
	rf_ask_wipe(ask);
	free(ask);
}

/*
 * Shows a question, or none; what was typed for another one is wiped.
 */
void
rf_ask_show(
	struct rf_ask *ask,
	const struct rf_client_question *question)
{
	/* No question: the card is empty. */
	if (question == NULL) {
		rf_ask_wipe(ask);
		ask->shown = 0;
		return;
	}

	/* The same question keeps what was typed. */
	if (ask->shown && ask->question.number == question->number)
		return;

	/* Another one starts empty. */
	rf_ask_wipe(ask);
	ask->question = *question;
	ask->shown = 1;
	ask->fresh = 1;
	ask->field.secret = 1;
	if (question->echo)
		ask->field.secret = 0;
}

/*
 * Draws the card from y, or only measures it when drawing is 0; returns its
 * bottom, y when no question is shown.
 */
int
rf_ask_draw(
	struct rf_ask *ask,
	struct rf_draw *draw,
	int x,
	int y,
	int width,
	int drawing,
	struct rf_view_wish *wish)
{
	struct kl_rect rect;
	int bottom;

	/* Nothing to ask. */
	if (!ask->shown)
		return y;

	/* The card is as tall as its parts. */
	bottom = ask_parts(ask, draw, x + ASK_PAD, y + ASK_PAD, width - 2 * ASK_PAD, 0, wish);
	bottom += ASK_PAD;
	if (!drawing)
		return bottom;

	/* Its ground and edge, then the parts on it. */
	rect.x = x;
	rect.y = y;
	rect.width = width;
	rect.height = bottom - y;
	(void)kl_card(draw->style, &rect, NULL, NULL);
	ask_keyboard(ask, draw);
	(void)ask_parts(ask, draw, x + ASK_PAD, y + ASK_PAD, width - 2 * ASK_PAD, 1, wish);

	/* Succeeded: where the next part starts. */
	return bottom;
}

/*
 * Gives what was typed, "" for a new key.
 */
const char *
rf_ask_secret(
	const struct rf_ask *ask)
{
	/* The field's text. */
	return ask->field.text;
}

/*
 * Wipes what was typed.
 */
void
rf_ask_wipe(
	struct rf_ask *ask)
{
	/* Every byte of the field, then its places. */
	explicit_bzero(ask->field.text, sizeof(ask->field.text));
	ask->field.length = 0U;
	ask->field.caret = 0U;
	ask->field.anchor = 0U;
	ask->field.scroll = 0;
}

/* Lays out the card's parts from (x, y) and gives their bottom. */
static int
ask_parts(
	struct rf_ask *ask,
	struct rf_draw *draw,
	int x,
	int y,
	int width,
	int drawing,
	struct rf_view_wish *wish)
{
	const struct kl_theme *theme;
	const struct rf_client_question *question;
	struct kl_rect rect;
	const char *wrong;
	const char *hint;
	char title[ASK_TITLE];
	unsigned changes;

	theme = draw->style->theme;
	question = &ask->question;

	/* The title, about the server, the key file or the host. */
	if (question->kind == RF_ASK_PASSPHRASE) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Unlock the key {1}"), question->subject, (const char *)NULL);
	} else if (question->kind == RF_ASK_NEW_KEY) {
		(void)kl_tr_format(title, sizeof(title), kl_tr("{1} is new to this computer"), question->subject, (const char *)NULL);
	} else {
		(void)kl_tr_format(title, sizeof(title), kl_tr("Sign in to {1}"), question->name, (const char *)NULL);
	}
	y = rf_text_wrapped(draw->style, x, y, width, title, ASK_TEXT_TITLE, 1, theme->text, drawing);
	y += ASK_GAP;

	/* A new key: its whole fingerprint, to be checked. */
	if (question->kind == RF_ASK_NEW_KEY) {
		y = rf_text_wrapped(draw->style, x, y, width, kl_tr("Check that this is its key:"), ASK_TEXT_BODY, 0, theme->text_secondary, drawing);
		y += ASK_GAP;
		y = rf_text_wrapped(draw->style, x, y, width, question->detail, ASK_TEXT_BODY, 0, theme->text, drawing);
		y += ASK_GAP;

		/* Succeeded: the buttons under it. */
		return ask_buttons(ask, draw, x, y, width, drawing, wish);
	}

	/* A password names who signs in where, so that the user sees where it goes. */
	hint = kl_tr("Passphrase");
	wrong = kl_tr("The passphrase was not right. Try again.");
	if (question->kind == RF_ASK_PASSWORD) {
		hint = kl_tr("Password");
		wrong = kl_tr("The password was not right. Try again.");
		y = rf_text_wrapped(draw->style, x, y, width, question->subject, ASK_TEXT_NOTE, 0, theme->text_secondary, drawing);
		y += ASK_GAP;
	}

	/* What was wrong with the last one. */
	if (question->again) {
		y = rf_text_wrapped(draw->style, x, y, width, wrong, ASK_TEXT_BODY, 0, theme->danger, drawing);
		y += ASK_GAP;
	}

	/* The field, whose Enter answers and Esc gives the question up. */
	rect.x = x;
	rect.y = y;
	rect.width = width;
	rect.height = theme->control_height;
	if (drawing) {
		changes = kl_field(draw->ui, draw->style, ASK_ID_FIELD, &rect, &ask->field, hint);
		if ((changes & KL_FIELD_SUBMITTED) != 0U)
			ask_choose(ask, wish, RF_VIEW_ANSWER);
		if ((changes & KL_FIELD_CANCELLED) != 0U)
			ask_choose(ask, wish, RF_VIEW_REFUSE);
	}
	y += rect.height + ASK_GAP;

	/* Succeeded: the buttons under it. */
	return ask_buttons(ask, draw, x, y, width, drawing, wish);
}

/* Gives a new question's field the keyboard, unless the user types elsewhere; a new key's card takes none. */
static void
ask_keyboard(
	struct rf_ask *ask,
	struct rf_draw *draw)
{
	int typing;
	int focused;

	/* Only once for a question. */
	if (!ask->fresh)
		return;
	ask->fresh = 0;

	/* A key pressed for the question before must not accept a new key. */
	if (ask->question.kind == RF_ASK_NEW_KEY) {
		focused = kl_ui_has_focus(draw->ui, ASK_ID_CONNECT, 0U);
		if (focused)
			kl_ui_clear_focus(draw->ui);
		return;
	}

	/* What is typed elsewhere is not taken away. */
	typing = kl_ui_text_wanted(draw->ui, NULL);
	if (!typing)
		typing = kl_ui_text_secret(draw->ui, NULL);
	if (!typing)
		kl_ui_set_focus(draw->ui, ASK_ID_FIELD, 0U);
}

/* Cancel and Connect at the right, one above the other when they do not fit; gives their bottom. */
static int
ask_buttons(
	struct rf_ask *ask,
	struct rf_draw *draw,
	int x,
	int y,
	int width,
	int drawing,
	struct rf_view_wish *wish)
{
	struct kl_rect cancel;
	struct kl_rect connect;
	int cancel_width;
	int connect_width;
	int height;
	int pressed;

	height = draw->style->theme->control_height;

	/* Each one's width. */
	cancel_width = kl_button_width(draw->style, kl_tr("Cancel"));
	if (cancel_width < ASK_BUTTON_MIN)
		cancel_width = ASK_BUTTON_MIN;
	connect_width = kl_button_width(draw->style, kl_tr("Connect"));
	if (connect_width < ASK_BUTTON_MIN)
		connect_width = ASK_BUTTON_MIN;

	/* Side by side at the right. */
	connect.x = x + width - connect_width;
	connect.y = y;
	connect.width = connect_width;
	connect.height = height;
	cancel = connect;
	cancel.x = connect.x - ASK_GAP - cancel_width;
	cancel.width = cancel_width;

	/* Else each across the card. */
	if (cancel.x < x) {
		cancel.x = x;
		cancel.width = width;
		connect.x = x;
		connect.width = width;
		connect.y = y + height + ASK_GAP;
	}
	if (!drawing)
		return connect.y + height;

	/* Draws them and takes a press. */
	pressed = kl_button(draw->ui, draw->style, ASK_ID_CANCEL, &cancel, kl_tr("Cancel"), 0U);
	if (pressed)
		ask_choose(ask, wish, RF_VIEW_REFUSE);
	pressed = kl_button(draw->ui, draw->style, ASK_ID_CONNECT, &connect, kl_tr("Connect"), KL_BUTTON_PRIMARY);
	if (pressed)
		ask_choose(ask, wish, RF_VIEW_ANSWER);

	/* Succeeded: under the buttons. */
	return connect.y + height;
}

/* Says what was chosen about the question shown. */
static void
ask_choose(
	const struct rf_ask *ask,
	struct rf_view_wish *wish,
	enum rf_view_action action)
{
	wish->action = action;
	wish->question = ask->question.number;
}
