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
 * PIN when one is set).  The button asks the desktop for the change
 * (kl_system_account_change): the desktop asks for everything secret in a
 * dialog of its own, so Settings takes and sends no password and no PIN.
 * A change that was made, or that the person did not go on with, says
 * nothing here (the card's words follow, and the desktop notifies); any
 * other answer is said in the popup (dialog.c).  A desktop without the
 * change (KL_SYSTEM_HAS_SIGN_IN) says so and offers none.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <string.h>

/* The card's control: Set Up PIN (or Change PIN). */
#define SOFT_APPLY		210

/* The text sizes of a row. */
#define SOFT_TEXT_SUB		13U
#define SOFT_TEXT_ROW		15U

/* The room of a refusal's word. */
#define SOFT_REASON		32U

static int soft_available(const struct se_app *app);
static int soft_is_set(const struct se_app *app, int *set);
static void soft_ask(struct se_app *app);
static void soft_say(struct se_app *app, int error, int locked);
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
	const char *state;
	int available;
	int busy;
	int set;
	int known;
	int apply_width;
	int height;
	int y;

	/* Without the change, a short card that says so. */
	available = soft_available(app);
	height = 64 + 36 + 56;
	if (!available)
		height = 64 + 50;
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("PIN"), kl_tr("A PIN of four to six digits that signs in and unlocks on this computer's screen."));
	if (!available) {
		(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 24, kl_tr("This desktop cannot set a PIN here."), SOFT_TEXT_ROW, 0, width - 40, SE_COLOR_TEXT_SECONDARY);
		return top + height;
	}

	/* Whether a PIN is set now, once the desktop has told it. */
	known = soft_is_set(app, &set);
	state = kl_tr("Looking for your PIN...");
	if (known && !set)
		state = kl_tr("No PIN is set. The login and locked screens take your password.");
	if (known && set)
		state = kl_tr("A PIN is set. The login and locked screens ask for it first.");
	(void)kl_text_draw_fit(app->text, canvas, x + 20, y + 22, state, SOFT_TEXT_SUB, 0, width - 40, SE_COLOR_TEXT_SECONDARY);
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
	int set;
	int known;

	/* Not the card's. */
	if (index != SOFT_APPLY)
		return 0;

	/* One change at a time, once the desktop has told whether a PIN is set. */
	known = soft_is_set(app, &set);
	if (!known || app->keys.asked || app->dialog.open)
		return 1;

	/* The change, which the desktop carries out. */
	soft_ask(app);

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
	int locked;
	int same;

	/* No longer awaited, whatever page is shown now. */
	keys = &app->keys;
	keys->asked = 0;
	se_log("KEYS pin result request=%u errno=%d", keys->request, error);

	/* A popup of another wizard (not to be expected) is left as it is. */
	if (app->dialog.open) {
		se_log("KEYS pin result under a popup");
		return;
	}

	/* No change under way any more. */
	keys->flow = SE_KEYS_FLOW_NONE;

	/* Made, or not gone on with: nothing to say. */
	if (error == 0 || error == ECANCELED)
		return;

	/* A refusal's word tells a locked account. */
	locked = 0;
	if (error == EPERM) {
		refused = kl_system_account_refusal(app->system, keys->request, reason, sizeof(reason));
		if (refused) {
			same = strcmp(reason, "locked-account");
			if (same == 0)
				locked = 1;
		}
	}

	/* Said in the popup. */
	soft_say(app, error, locked);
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

/* Tells whether the desktop has told the PIN's state (1), and sets *set to whether a PIN of any kind is set. */
static int
soft_is_set(
	const struct se_app *app,
	int *set)
{
	unsigned state;
	int secure;
	int password;
	int error;

	/* Not known before the desktop told it. */
	*set = 0;
	if (app->system == NULL)
		return 0;
	error = kl_system_account_pin_state(app->system, &state, &secure, &password);
	if (error != 0)
		return 0;

	/* Succeeded: known, and whether a PIN is set. */
	if (state != KL_ACCOUNT_PIN_NONE)
		*set = 1;
	return 1;
}

/* Asks the desktop to set or change the PIN; a desktop not asked is said at once. */
static void
soft_ask(
	struct se_app *app)
{
	struct se_keys *keys;
	uint32_t request;
	int error;

	/* Asked for the window the person pressed in; the request leaves with the next flush. */
	error = kl_system_account_change(app->system, app->kl_window, KL_ACCOUNT_CHANGE_SET_PIN, &request);
	if (error != 0) {
		se_log("KEYS pin errno=%d", error);
		soft_say(app, error, 0);
		return;
	}

	/* Succeeded: awaited until the answer. */
	keys = &app->keys;
	keys->asked = 1;
	keys->request = request;
	keys->flow = SE_KEYS_FLOW_PIN_SET;
	app->dirty = 1;
	se_log("KEYS pin request=%u", request);
}

/* Says in the popup why the PIN was not changed: one line and Done. */
static void
soft_say(
	struct se_app *app,
	int error,
	int locked)
{
	const char *message;

	/* What went wrong. */
	switch (error) {
	case EPERM:
		message = kl_tr("The PIN could not be changed.");
		if (locked)
			message = kl_tr("Your account is locked: it cannot have a PIN.");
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

	/* The popup's one step, its end. */
	se_dialog_open(app, se_keys_soft_act, soft_ready);
	se_dialog_step(app, kl_tr("PIN"), 0U, 0U, message, kl_tr("Done"), 0);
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
