/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The states of the security key dialog (key-states.c): what each shows,
 * which screen may follow which as the keys tell it, where the keys' last
 * answer leads, and how the dialog ends when something closes it first.
 * The texts are the English msgids the dialog translates when it draws.
 */

#ifndef KWL_KEY_STATES_H
#define KWL_KEY_STATES_H

/*
 * What the dialog shows.  It opens in WAIT.  WAIT to ACCOUNT are the states
 * the keys' side reports, numbered as it numbers them; EXCLUDED and NOTICE
 * follow its last answer and stay until closed; DONE is a request answered
 * (the dialog closes).
 */
enum kwl_key_state {
	KWL_KEY_STATE_WAIT = 1,
	KWL_KEY_STATE_INSERT = 2,
	KWL_KEY_STATE_NO_ACCESS = 3,
	KWL_KEY_STATE_TOUCH = 4,
	KWL_KEY_STATE_PIN = 5,
	KWL_KEY_STATE_CHECKING = 6,
	KWL_KEY_STATE_REPLUG = 7,
	KWL_KEY_STATE_WRONG_KEY = 8,
	KWL_KEY_STATE_ACCOUNT = 9,
	KWL_KEY_STATE_EXCLUDED = 10,
	KWL_KEY_STATE_NOTICE = 11,
	KWL_KEY_STATE_DONE = 12,
	KWL_KEY_STATE_COUNT
};

/* Why a NOTICE says the request cannot go on. */
enum kwl_key_notice {
	KWL_KEY_NOTICE_LOCKED,
	KWL_KEY_NOTICE_NO_PIN,
	KWL_KEY_NOTICE_PIN_CHANGE,
	KWL_KEY_NOTICE_UNUSABLE,
	KWL_KEY_NOTICE_FULL,
	KWL_KEY_NOTICE_FAILED,
	KWL_KEY_NOTICE_COUNT
};

/* The keys' last answer, numbered as the keys' side numbers it. */
enum kwl_key_answer {
	KWL_KEY_ANSWER_OK = 0,
	KWL_KEY_ANSWER_INVALID = 1,
	KWL_KEY_ANSWER_EXCLUDED = 2,
	KWL_KEY_ANSWER_NO_PIN = 3,
	KWL_KEY_ANSWER_PIN_CHANGE = 4,
	KWL_KEY_ANSWER_LOCKED = 5,
	KWL_KEY_ANSWER_UNUSABLE = 6,
	KWL_KEY_ANSWER_FULL = 7,
	KWL_KEY_ANSWER_REFUSED = 8,
	KWL_KEY_ANSWER_TIMEOUT = 9,
	KWL_KEY_ANSWER_FAILED = 10,
	KWL_KEY_ANSWER_COUNT
};

/* What closes the dialog before the keys are done with it. */
enum kwl_key_close {
	/* The OK button. */
	KWL_KEY_CLOSE_OK,
	/* The Cancel or Close button, Esc, the power button. */
	KWL_KEY_CLOSE_CANCEL,
	/* The request's time ran out. */
	KWL_KEY_CLOSE_TIMEOUT,
	/* The screen locked, the seat was lost, the machine sleeps. */
	KWL_KEY_CLOSE_LOCK,
	/* The request's window went. */
	KWL_KEY_CLOSE_SURFACE_GONE,
	/* The client died. */
	KWL_KEY_CLOSE_CLIENT_GONE,
	/* The client destroyed the request with more than 3 seconds of its time left. */
	KWL_KEY_CLOSE_DESTROYED,
	/* The client destroyed the request with 3 seconds or less of its time left: its own timer ran out. */
	KWL_KEY_CLOSE_DESTROYED_LATE,
	KWL_KEY_CLOSE_COUNT
};

/* What happens to the request. */
enum kwl_key_end {
	/* The dialog stays (and nothing is sent). */
	KWL_KEY_END_NONE,
	/* The dialog closes and the keys' result goes to the client. */
	KWL_KEY_END_RESULT,
	/* failed(not_allowed). */
	KWL_KEY_END_NOT_ALLOWED,
	/* failed(not_allowed), and the person is told that the time ran out. */
	KWL_KEY_END_TIMED_OUT,
	/* failed(excluded). */
	KWL_KEY_END_EXCLUDED,
	/* failed(invalid): the request never showed. */
	KWL_KEY_END_INVALID,
	/* The dialog closes and nothing is sent. */
	KWL_KEY_END_SILENT,
	/* failed(failed): the request never showed. */
	KWL_KEY_END_FAILED,
	/* The dialog closes, nothing is sent, and the person is told that the time ran out. */
	KWL_KEY_END_SILENT_TIMED_OUT
};

/* The fields a state shows besides its text. */
#define KWL_KEY_FIELD_PIN		0x01U
#define KWL_KEY_FIELD_ACCOUNTS		0x02U

/* The buttons a state shows. */
#define KWL_KEY_BUTTON_CANCEL		0x01U
#define KWL_KEY_BUTTON_OK		0x02U
#define KWL_KEY_BUTTON_CLOSE		0x04U

/* The picture of the key a state shows under its text (key-ask-picture.c). */
enum kwl_key_picture {
	KWL_KEY_PICTURE_NONE,
	/* One key in its port, a finger on its disc. */
	KWL_KEY_PICTURE_TOUCH,
	/* Two keys in their ports, each with a ring: no finger, so that neither is the one asked for. */
	KWL_KEY_PICTURE_TOUCH_MANY,
	/* A key beside an empty port and an arrow into it. */
	KWL_KEY_PICTURE_INSERT,
	/* As INSERT: the key is to be taken out and put back. */
	KWL_KEY_PICTURE_REPLUG,
	/* A key in its port alone. */
	KWL_KEY_PICTURE_PLUGGED
};

/*
 * What a state shows: its text (NULL when nothing is shown, in DONE); the
 * other wording of it (NULL: there is one only), which TOUCH takes when
 * there is more than one key, INSERT when the key was there before and the
 * NO_PIN notice when the system has no settings page for keys; the note
 * under the picture and its other wording (NULL: none), which go with the
 * text's; the picture (enum kwl_key_picture); its fields and its buttons.
 */
struct kwl_key_screen {
	const char *text;
	const char *other;
	const char *note;
	const char *other_note;
	unsigned picture;
	unsigned fields;
	unsigned buttons;
};

/*
 * Fills what a state shows; notice says why in NOTICE and is not looked at
 * otherwise.  Returns 0, or EINVAL (a state or a notice out of range), with
 * the screen empty.
 */
int kwl_key_state_screen(unsigned state, unsigned notice, struct kwl_key_screen *screen);

/*
 * Tells whether the dialog may move from one state to another.  Staying in
 * a state is no move (the keys may report the same state again with new
 * counts), and neither is closing: kwl_key_state_close and
 * kwl_key_state_answer tell that.  Returns 1 or 0.
 *
 * The table is what the keys' side is expected to report, not a filter: the
 * dialog takes a state the table does not list too, since reports may skip
 * states (waiting reports are replaced by the newest, and a key that goes
 * sends the search back).
 */
int kwl_key_state_may_move(unsigned from, unsigned to);

/*
 * Takes the keys' last answer (enum kwl_key_answer): returns how the
 * request ends (enum kwl_key_end), KWL_KEY_END_NONE when the dialog stays,
 * on *state and, when that is NOTICE, with *notice.  shown is not 0 once
 * the dialog shows.  An answer that is not one of the list is taken as
 * FAILED, which stays on the FAILED notice once shown; before that, the
 * request ends at once with KWL_KEY_END_FAILED.
 */
unsigned kwl_key_state_answer(unsigned answer, int shown, unsigned *state, unsigned *notice);

/*
 * Tells how the request ends when something closes the dialog (enum
 * kwl_key_close) in a state: cancelling, the time running out, the lock, the
 * window going, the client dying and the client destroying the request end
 * it in every state but DONE; OK ends EXCLUDED only (in PIN it sends the
 * PIN).  Returns one of enum kwl_key_end.
 */
unsigned kwl_key_state_close(unsigned state, unsigned cause);

#endif
