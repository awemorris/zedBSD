/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's states (key-states.h): one table of what each
 * state shows and which states the keys may move it to, and the endings.
 * The keys' side moves the dialog between WAIT and ACCOUNT as the keys come,
 * go and answer; its last answer leads to the result, to EXCLUDED or to a
 * NOTICE; cancelling, the time running out and the lock end every state.
 */

#include "userland/desktop/wayland/key-states.h"

#include <errno.h>
#include <string.h>

/* The bit of a state in a row's set of next states. */
#define STATE_BIT(state)		(1U << (state))

/* One state's row: the states that may follow it and what it shows. */
struct state_row {
	unsigned next;
	struct kwl_key_screen screen;
};

/*
 * The rows, in the order of enum kwl_key_state (the first is no state).  A
 * NOTICE's texts are in notice_texts, one a reason.
 */
static const struct state_row state_rows[KWL_KEY_STATE_COUNT] = {
	/* No state is numbered 0. */
	{ 0U, { NULL, NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, 0U, 0U } },
	/* WAIT: looking for keys. */
	{ STATE_BIT(KWL_KEY_STATE_INSERT) | STATE_BIT(KWL_KEY_STATE_NO_ACCESS) | STATE_BIT(KWL_KEY_STATE_TOUCH) |
		STATE_BIT(KWL_KEY_STATE_PIN) | STATE_BIT(KWL_KEY_STATE_REPLUG) | STATE_BIT(KWL_KEY_STATE_WRONG_KEY) |
		STATE_BIT(KWL_KEY_STATE_NOTICE),
		{ "Looking for your security key...", NULL, NULL, NULL, KWL_KEY_PICTURE_PLUGGED, 0U, KWL_KEY_BUTTON_CANCEL } },
	/* INSERT: no key is there. */
	{ STATE_BIT(KWL_KEY_STATE_WAIT) | STATE_BIT(KWL_KEY_STATE_NO_ACCESS) | STATE_BIT(KWL_KEY_STATE_NOTICE),
		{ "Insert your key", "Insert your key again", "Insert your security key into a USB port.",
		  "The key was removed. Insert it again to continue.", KWL_KEY_PICTURE_INSERT, 0U, KWL_KEY_BUTTON_CANCEL } },
	/* NO_ACCESS: a key is there that may not be opened. */
	{ STATE_BIT(KWL_KEY_STATE_WAIT) | STATE_BIT(KWL_KEY_STATE_INSERT),
		{ "A security key is connected, but you do not have permission to use it on this computer. Ask the administrator.",
		  NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, 0U, KWL_KEY_BUTTON_CANCEL } },
	/* TOUCH: a key waits for the person's touch. */
	{ STATE_BIT(KWL_KEY_STATE_INSERT) | STATE_BIT(KWL_KEY_STATE_PIN) | STATE_BIT(KWL_KEY_STATE_REPLUG) |
		STATE_BIT(KWL_KEY_STATE_WRONG_KEY) | STATE_BIT(KWL_KEY_STATE_ACCOUNT) | STATE_BIT(KWL_KEY_STATE_EXCLUDED) |
		STATE_BIT(KWL_KEY_STATE_NOTICE) | STATE_BIT(KWL_KEY_STATE_DONE),
		{ "Touch your key", "Touch the key you want to use", "Put a finger on its metal part or button.",
		  "You may need to touch it twice.", KWL_KEY_PICTURE_TOUCH, 0U, KWL_KEY_BUTTON_CANCEL } },
	/* PIN: the person types the key's PIN. */
	{ STATE_BIT(KWL_KEY_STATE_INSERT) | STATE_BIT(KWL_KEY_STATE_TOUCH) | STATE_BIT(KWL_KEY_STATE_CHECKING) |
		STATE_BIT(KWL_KEY_STATE_WRONG_KEY) | STATE_BIT(KWL_KEY_STATE_NOTICE),
		{ "Enter your key's PIN", NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, KWL_KEY_FIELD_PIN,
		  KWL_KEY_BUTTON_CANCEL | KWL_KEY_BUTTON_OK } },
	/* CHECKING: the key is asked with the PIN. */
	{ STATE_BIT(KWL_KEY_STATE_INSERT) | STATE_BIT(KWL_KEY_STATE_TOUCH) | STATE_BIT(KWL_KEY_STATE_PIN) |
		STATE_BIT(KWL_KEY_STATE_REPLUG) | STATE_BIT(KWL_KEY_STATE_WRONG_KEY) | STATE_BIT(KWL_KEY_STATE_NOTICE),
		{ "Checking the PIN...", NULL, NULL, NULL, KWL_KEY_PICTURE_PLUGGED, 0U, KWL_KEY_BUTTON_CANCEL } },
	/* REPLUG: the key asks to be taken out and put back. */
	{ STATE_BIT(KWL_KEY_STATE_WAIT) | STATE_BIT(KWL_KEY_STATE_INSERT),
		{ "Remove the key and insert it again", NULL, "Too many wrong PINs.", NULL, KWL_KEY_PICTURE_REPLUG, 0U,
		  KWL_KEY_BUTTON_CANCEL } },
	/* WRONG_KEY: the key has no credential for the site; another may. */
	{ STATE_BIT(KWL_KEY_STATE_WAIT) | STATE_BIT(KWL_KEY_STATE_INSERT) | STATE_BIT(KWL_KEY_STATE_TOUCH) |
		STATE_BIT(KWL_KEY_STATE_PIN),
		{ "Insert another key", NULL, "This key is not registered with this site.", NULL, KWL_KEY_PICTURE_INSERT, 0U,
		  KWL_KEY_BUTTON_CANCEL } },
	/* ACCOUNT: the person chooses a row, which answers; the answer is read already, so a key going changes nothing. */
	{ STATE_BIT(KWL_KEY_STATE_DONE),
		{ "Choose an account. The names come from the key.", NULL, NULL, NULL, KWL_KEY_PICTURE_NONE,
		  KWL_KEY_FIELD_ACCOUNTS, KWL_KEY_BUTTON_CANCEL } },
	/* EXCLUDED: the touched key is registered with the site already. */
	{ 0U,
		{ "This key is already registered with this site.", NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, 0U,
		  KWL_KEY_BUTTON_CANCEL | KWL_KEY_BUTTON_OK } },
	/* NOTICE: the request cannot go on. */
	{ 0U, { NULL, NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, 0U, KWL_KEY_BUTTON_CLOSE } },
	/* DONE: answered; the dialog is gone. */
	{ 0U, { NULL, NULL, NULL, NULL, KWL_KEY_PICTURE_NONE, 0U, 0U } },
};

/* A NOTICE's text and its other wording, in the order of enum kwl_key_notice. */
static const char *const notice_texts[KWL_KEY_NOTICE_COUNT][2] = {
	{ "This key is locked after too many wrong PINs. It must be reset, which erases its registrations.", NULL },
	{ "This site needs a key with a PIN, and this key has none. Set one in Settings > Security Keys.",
	  "This site needs a key with a PIN, and this key has none. Set one with \"fidoctl set-pin\"." },
	{ "This key wants a new PIN before it can be used.", NULL },
	{ "This key cannot be used for this request.", NULL },
	{ "This key has no room for another registration.", NULL },
	{ "The security key could not be used.", NULL },
};

/* Fills what a state shows. */
int
kwl_key_state_screen(
	unsigned state,
	unsigned notice,
	struct kwl_key_screen *screen)
{
	/* The screen is empty until the state is known to be one. */
	memset(screen, 0, sizeof(*screen));
	/* No state is numbered 0, and none reaches the count. */
	if (state < KWL_KEY_STATE_WAIT || state >= KWL_KEY_STATE_COUNT)
		return EINVAL;

	/* A NOTICE takes its text from its reason. */
	if (state == KWL_KEY_STATE_NOTICE) {
		/* A reason out of the list has no text. */
		if (notice >= KWL_KEY_NOTICE_COUNT)
			return EINVAL;
		*screen = state_rows[state].screen;
		screen->text = notice_texts[notice][0];
		screen->other = notice_texts[notice][1];

		/* Succeeded: the notice and its reason. */
		return 0;
	}

	/* Every other state's screen is its row's. */
	*screen = state_rows[state].screen;

	/* Succeeded: the state's screen. */
	return 0;
}

/* Tells whether the dialog may move from one state to another. */
int
kwl_key_state_may_move(
	unsigned from,
	unsigned to)
{
	/* Only states move, to states. */
	if (from < KWL_KEY_STATE_WAIT || from >= KWL_KEY_STATE_COUNT)
		return 0;
	if (to < KWL_KEY_STATE_WAIT || to >= KWL_KEY_STATE_COUNT)
		return 0;

	/* The row says whether the other state may follow. */
	if ((state_rows[from].next & STATE_BIT(to)) == 0U)
		return 0;

	/* Succeeded: it may. */
	return 1;
}

/* Takes the keys' last answer to the dialog. */
unsigned
kwl_key_state_answer(
	unsigned answer,
	int shown,
	unsigned *state,
	unsigned *notice)
{
	/* The reason of an answer that is not in the list. */
	*notice = KWL_KEY_NOTICE_FAILED;

	/* Each answer closes the dialog or leaves it on a screen of its own. */
	switch (answer) {
	case KWL_KEY_ANSWER_OK:
		*state = KWL_KEY_STATE_DONE;
		return KWL_KEY_END_RESULT;
	case KWL_KEY_ANSWER_INVALID:
		*state = KWL_KEY_STATE_DONE;
		return KWL_KEY_END_INVALID;
	case KWL_KEY_ANSWER_REFUSED:
		*state = KWL_KEY_STATE_DONE;
		return KWL_KEY_END_NOT_ALLOWED;
	case KWL_KEY_ANSWER_TIMEOUT:
		*state = KWL_KEY_STATE_DONE;
		return KWL_KEY_END_TIMED_OUT;
	case KWL_KEY_ANSWER_EXCLUDED:
		*state = KWL_KEY_STATE_EXCLUDED;
		return KWL_KEY_END_NONE;
	case KWL_KEY_ANSWER_LOCKED:
		*notice = KWL_KEY_NOTICE_LOCKED;
		break;
	case KWL_KEY_ANSWER_NO_PIN:
		*notice = KWL_KEY_NOTICE_NO_PIN;
		break;
	case KWL_KEY_ANSWER_PIN_CHANGE:
		*notice = KWL_KEY_NOTICE_PIN_CHANGE;
		break;
	case KWL_KEY_ANSWER_UNUSABLE:
		*notice = KWL_KEY_NOTICE_UNUSABLE;
		break;
	case KWL_KEY_ANSWER_FULL:
		*notice = KWL_KEY_NOTICE_FULL;
		break;
	default:
		break;
	}

	/* A dialog that never showed has no notice to stay on: the client is told at once that it failed. */
	if (shown == 0 && *notice == KWL_KEY_NOTICE_FAILED) {
		*state = KWL_KEY_STATE_DONE;
		return KWL_KEY_END_FAILED;
	}

	*state = KWL_KEY_STATE_NOTICE;

	/* Succeeded: the dialog stays and says why. */
	return KWL_KEY_END_NONE;
}

/* Tells how the request ends when something closes the dialog. */
unsigned
kwl_key_state_close(
	unsigned state,
	unsigned cause)
{
	/* A request answered already, and no state, are not closed. */
	if (state < KWL_KEY_STATE_WAIT || state >= KWL_KEY_STATE_DONE)
		return KWL_KEY_END_NONE;

	/* What closes it says how it ends. */
	switch (cause) {
	case KWL_KEY_CLOSE_OK:
		/* OK confirms that the key is registered already; elsewhere it closes nothing. */
		if (state == KWL_KEY_STATE_EXCLUDED)
			return KWL_KEY_END_EXCLUDED;
		break;
	case KWL_KEY_CLOSE_CANCEL:
	case KWL_KEY_CLOSE_LOCK:
	case KWL_KEY_CLOSE_SURFACE_GONE:
		return KWL_KEY_END_NOT_ALLOWED;
	case KWL_KEY_CLOSE_TIMEOUT:
		return KWL_KEY_END_TIMED_OUT;
	case KWL_KEY_CLOSE_CLIENT_GONE:
	case KWL_KEY_CLOSE_DESTROYED:
		return KWL_KEY_END_SILENT;
	case KWL_KEY_CLOSE_DESTROYED_LATE:
		/* The client is gone from the request, so only the person can be told. */
		return KWL_KEY_END_SILENT_TIMED_OUT;
	default:
		break;
	}

	/* Succeeded: nothing closes it. */
	return KWL_KEY_END_NONE;
}
