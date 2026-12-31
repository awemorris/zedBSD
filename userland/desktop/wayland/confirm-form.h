/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The states of the dialog that confirms who the person is and takes their
 * new PIN (confirm-form.c): what each step shows and takes, what was typed,
 * and what a press or a key leads to.
 *
 * The session manager drives it: an ASK opens it at PROVE, an AGAIN brings
 * PROVE back with what was wrong, a NEED goes on to the new PIN, and the
 * change's end closes it.  The person types; the form then says that a
 * proof or the new secrets are ready, the caller (confirm-ask.c) sends
 * them, and the form waits (CHECKING, WORKING) for the manager's next word.
 *
 *   PROVE           the PIN, the password or the recovery code
 *   CHECKING        the manager checks it
 *   PIN             the new PIN
 *   PIN_AGAIN       the new PIN once more
 *   PASSWORD        the new password, for an account that has none
 *   PASSWORD_AGAIN  the new password once more
 *   WORKING         the change is made
 *
 * It knows nothing of the server, the backend, the clock or the fonts, so
 * the host tests run it alone.  Its texts are the English msgids that the
 * dialog translates when it draws.  The secrets are in the form alone:
 * kwl_confirm_form_wipe erases them all, and each is erased as soon as it
 * is not needed.
 */

#ifndef KWL_CONFIRM_FORM_H
#define KWL_CONFIRM_FORM_H

#include <stddef.h>
#include <stdint.h>

/* The digits of a PIN, the fewest characters of a new password, and the room for a secret with its NUL. */
#define KWL_CONFIRM_PIN_MIN		4U
#define KWL_CONFIRM_PIN_MAX		6U
#define KWL_CONFIRM_PASSWORD_MIN	8U
#define KWL_CONFIRM_SECRET_SIZE		257U

/* The ways to confirm, as bits, in the order the dialog lists them. */
#define KWL_CONFIRM_WAY_PASSWORD	0x1U
#define KWL_CONFIRM_WAY_RECOVERY	0x2U
#define KWL_CONFIRM_WAY_PIN		0x4U

/* What the form shows. */
enum kwl_confirm_step {
	KWL_CONFIRM_CLOSED,
	KWL_CONFIRM_PROVE,
	KWL_CONFIRM_CHECKING,
	KWL_CONFIRM_PIN,
	KWL_CONFIRM_PIN_AGAIN,
	KWL_CONFIRM_PASSWORD,
	KWL_CONFIRM_PASSWORD_AGAIN,
	KWL_CONFIRM_WORKING
};

/* What is changed: the PIN, or the Secure PIN the security chip keeps. */
enum kwl_confirm_change {
	KWL_CONFIRM_CHANGE_PIN,
	KWL_CONFIRM_CHANGE_SECURE_PIN
};

/* The PIN the person has now. */
enum kwl_confirm_have {
	KWL_CONFIRM_HAVE_NONE,
	KWL_CONFIRM_HAVE_PIN,
	KWL_CONFIRM_HAVE_SECURE_PIN
};

/* Where the keys go: the field, a way to confirm (which one is way_focus), or Cancel. */
enum kwl_confirm_focus {
	KWL_CONFIRM_FOCUS_FIELD,
	KWL_CONFIRM_FOCUS_WAY,
	KWL_CONFIRM_FOCUS_CANCEL
};

/* What a press or a key asks of the caller. */
enum kwl_confirm_action {
	/* Nothing but drawing the form again. */
	KWL_CONFIRM_STAY,
	/* The proof is in secret, for way: send it; the form is at CHECKING. */
	KWL_CONFIRM_SEND_PROOF,
	/* The new PIN is in pin, and the new password in password (empty when none was asked): send them; the form is at WORKING. */
	KWL_CONFIRM_SEND_SECRETS,
	/* The person does not go on. */
	KWL_CONFIRM_CANCEL
};

/*
 * The form: one dialog's, from the first ASK or NEED to the change's end.
 *
 * ways are the KWL_CONFIRM_WAY_* bits that can be used now and way the one
 * chosen.  typed is what is in the field, typed_length its bytes; first is
 * the first typing of what is typed twice.  message is the msgid of the line
 * under the field, empty for none.  secret, pin and password are what the
 * caller sends, until it has (kwl_confirm_form_sent).
 */
struct kwl_confirm_form {
	enum kwl_confirm_step step;
	enum kwl_confirm_change change;
	enum kwl_confirm_have have;
	int account;
	unsigned ways;
	unsigned way;
	enum kwl_confirm_focus focus;
	unsigned way_focus;
	const char *message;
	char typed[KWL_CONFIRM_SECRET_SIZE];
	size_t typed_length;
	char first[KWL_CONFIRM_SECRET_SIZE];
	char secret[KWL_CONFIRM_SECRET_SIZE];
	char pin[KWL_CONFIRM_PIN_MAX + 1U];
	char password[KWL_CONFIRM_SECRET_SIZE];
};

/* The dialog's texts for the form's step, msgids, "" for one it does not have; "\n" is where a line ends. */
struct kwl_confirm_texts {
	/* The heading, and what is changed or what to type under it. */
	const char *title;
	const char *line;
	/* What the empty field says. */
	const char *hint;
	/* What is under way, in place of the field and the keypad. */
	const char *waiting;
};

/* The manager's words. */
void kwl_confirm_form_open(struct kwl_confirm_form *form, enum kwl_confirm_change change, enum kwl_confirm_have have);
void kwl_confirm_form_ask(struct kwl_confirm_form *form, unsigned ways, unsigned first);
void kwl_confirm_form_again(struct kwl_confirm_form *form, const char *reason, unsigned ways, unsigned first);
void kwl_confirm_form_need(struct kwl_confirm_form *form, int account);
void kwl_confirm_form_wipe(struct kwl_confirm_form *form);

/* The person's: a character typed, the last one taken back, the field entered, a way chosen, the keys' choice moved and pressed. */
void kwl_confirm_form_type(struct kwl_confirm_form *form, char character);
void kwl_confirm_form_erase(struct kwl_confirm_form *form);
enum kwl_confirm_action kwl_confirm_form_enter(struct kwl_confirm_form *form);
void kwl_confirm_form_choose(struct kwl_confirm_form *form, unsigned way);
void kwl_confirm_form_move(struct kwl_confirm_form *form, int step);
enum kwl_confirm_action kwl_confirm_form_press(struct kwl_confirm_form *form);

/* The secrets were sent: they are erased. */
void kwl_confirm_form_sent(struct kwl_confirm_form *form);

/* What the dialog draws. */
void kwl_confirm_form_texts(const struct kwl_confirm_form *form, struct kwl_confirm_texts *texts);
const char *kwl_confirm_form_way_name(const struct kwl_confirm_form *form, unsigned way);
int kwl_confirm_form_takes_text(const struct kwl_confirm_form *form);
int kwl_confirm_form_digits(const struct kwl_confirm_form *form);

#endif
