/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The states of the dialog that confirms who the person is and takes their
 * new PIN (confirm-form.h).
 *
 * Every change of step goes through form_step, which empties the field and
 * erases each secret the new step has no use for, so that nothing typed at
 * one step is left in the form at the next.
 */

#include "confirm-form.h"
#include "pin-words.h"

#include <string.h>

/* Every way to confirm there is. */
#define FORM_WAYS_ALL	(KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_RECOVERY | KWL_CONFIRM_WAY_PIN)

/* The most places the keys can be: the field, the three ways and Cancel. */
#define FORM_STOPS_MAX	5U

/*
 * One place the keys' choice can be; way names the way when focus is
 * KWL_CONFIRM_FOCUS_WAY and is 0 otherwise.
 */
struct form_stop {
	enum kwl_confirm_focus focus;
	unsigned way;
};

static void form_wipe_secret(char *secret, size_t size);
static void form_field_clear(struct kwl_confirm_form *form);
static void form_step(struct kwl_confirm_form *form, enum kwl_confirm_step step, const char *message);
static unsigned form_ways(unsigned ways);
static int form_way_offered(unsigned ways, unsigned way);
static unsigned form_way_default(unsigned ways, unsigned first);
static const char *form_again_message(const char *reason, unsigned tried, unsigned ways);
static int form_pin_shape(const struct kwl_confirm_form *form);
static enum kwl_confirm_action form_enter_prove(struct kwl_confirm_form *form);
static enum kwl_confirm_action form_enter_pin(struct kwl_confirm_form *form);
static enum kwl_confirm_action form_enter_pin_again(struct kwl_confirm_form *form);
static enum kwl_confirm_action form_enter_password(struct kwl_confirm_form *form);
static enum kwl_confirm_action form_enter_password_again(struct kwl_confirm_form *form);
static unsigned form_stops(const struct kwl_confirm_form *form, struct form_stop *stops);
static const char *form_change_line(const struct kwl_confirm_form *form);
static const char *form_pin_title(const struct kwl_confirm_form *form);

/*
 * Starts a form for a change, closed until the manager's first word; have
 * is the PIN the person has now.
 */
void
kwl_confirm_form_open(
	struct kwl_confirm_form *form,
	enum kwl_confirm_change change,
	enum kwl_confirm_have have)
{
	/* Nothing typed and nothing said. */
	memset(form, 0, sizeof(*form));
	form->change = change;
	form->have = have;
	form->message = "";
}

/*
 * Takes an ASK: the ways that can be used now and the one to show first.
 */
void
kwl_confirm_form_ask(
	struct kwl_confirm_form *form,
	unsigned ways,
	unsigned first)
{
	/* Keeps what is offered and picks the way to show. */
	form->ways = form_ways(ways);
	form->way = form_way_default(form->ways, first);

	/* Asks for the proof, with nothing to report. */
	form_step(form, KWL_CONFIRM_PROVE, "");
}

/*
 * Takes an AGAIN: what was given is wrong (the manager's word for why), and
 * the ways that are left.
 */
void
kwl_confirm_form_again(
	struct kwl_confirm_form *form,
	const char *reason,
	unsigned ways,
	unsigned first)
{
	const char *message;
	unsigned offered;
	unsigned tried;
	int kept;

	/* Words the refusal against the way that was tried. */
	offered = form_ways(ways);
	tried = form->way;
	message = form_again_message(reason, tried, offered);

	/* Stays on the way tried while it is offered. */
	kept = form_way_offered(offered, tried);
	if (!kept)
		form->way = form_way_default(offered, first);
	form->ways = offered;

	/* Asks for the proof again. */
	form_step(form, KWL_CONFIRM_PROVE, message);
}

/*
 * Takes a NEED: the new PIN is asked for, and a new password after it when
 * account is 1.
 */
void
kwl_confirm_form_need(
	struct kwl_confirm_form *form,
	int account)
{
	/* Remembers whether a password follows the PIN. */
	form->account = account;

	/* Asks for the new PIN, with nothing to report. */
	form_step(form, KWL_CONFIRM_PIN, "");
}

/*
 * Erases every secret of the form and closes it.
 */
void
kwl_confirm_form_wipe(
	struct kwl_confirm_form *form)
{
	/* Zeroes the whole form, which leaves it closed. */
	form_wipe_secret((char *)form, sizeof(*form));

	/* The message is never a null pointer. */
	form->message = "";
}

/*
 * Puts a character typed at the end of the field; one the field does not
 * take is left out.
 */
void
kwl_confirm_form_type(
	struct kwl_confirm_form *form,
	char character)
{
	unsigned char byte;
	size_t limit;
	int takes;
	int digits;

	/* A step with no field takes nothing. */
	takes = kwl_confirm_form_takes_text(form);
	if (!takes)
		return;

	/* Takes digits alone where the field is a PIN, and printable bytes elsewhere. */
	byte = (unsigned char)character;
	digits = kwl_confirm_form_digits(form);
	if (digits) {
		if (byte < '0' || byte > '9')
			return;
		limit = KWL_CONFIRM_PIN_MAX;
	} else {
		if (byte < 0x20 || byte == 0x7f)
			return;
		limit = KWL_CONFIRM_SECRET_SIZE - 1U;
	}

	/* A full field takes no more. */
	if (form->typed_length >= limit)
		return;

	/* Appends it; what was wrong with the last try is no longer said. */
	form->typed[form->typed_length] = character;
	form->typed_length++;
	form->message = "";
	form->focus = KWL_CONFIRM_FOCUS_FIELD;
}

/*
 * Takes back the last character of the field.
 */
void
kwl_confirm_form_erase(
	struct kwl_confirm_form *form)
{
	unsigned char byte;
	int takes;

	/* A step with no field has nothing to take back. */
	takes = kwl_confirm_form_takes_text(form);
	if (!takes)
		return;

	/* Nothing was typed. */
	if (form->typed_length == 0)
		return;

	/* Erases back to the first byte of the last UTF-8 character. */
	do {
		form->typed_length--;
		byte = (unsigned char)form->typed[form->typed_length];
		form_wipe_secret(&form->typed[form->typed_length], 1);
	} while (form->typed_length > 0 && (byte & 0xc0) == 0x80);

	form->message = "";
}

/*
 * Enters what the field has (Enter, the keypad's OK, the arrow beside it).
 */
enum kwl_confirm_action
kwl_confirm_form_enter(
	struct kwl_confirm_form *form)
{
	enum kwl_confirm_action action;

	/* An empty field does nothing and keeps what was said. */
	if (form->typed_length == 0)
		return KWL_CONFIRM_STAY;

	/* Each step with a field takes it in its own way. */
	switch (form->step) {
	case KWL_CONFIRM_PROVE:
		action = form_enter_prove(form);
		break;
	case KWL_CONFIRM_PIN:
		action = form_enter_pin(form);
		break;
	case KWL_CONFIRM_PIN_AGAIN:
		action = form_enter_pin_again(form);
		break;
	case KWL_CONFIRM_PASSWORD:
		action = form_enter_password(form);
		break;
	case KWL_CONFIRM_PASSWORD_AGAIN:
		action = form_enter_password_again(form);
		break;
	default:
		action = KWL_CONFIRM_STAY;
		break;
	}

	/* Reports what the caller has to do. */
	return action;
}

/*
 * Chooses another way to confirm (one KWL_CONFIRM_WAY_* bit).
 */
void
kwl_confirm_form_choose(
	struct kwl_confirm_form *form,
	unsigned way)
{
	int offered;

	/* A way is chosen only while the proof is asked for. */
	if (form->step != KWL_CONFIRM_PROVE)
		return;

	/* Refuses a way that is not offered. */
	offered = form_way_offered(form->ways, way);
	if (!offered)
		return;

	/* The way already chosen keeps what is in the field. */
	if (way == form->way)
		return;

	/* Starts over with an empty field for the new way. */
	form->way = way;
	form_step(form, KWL_CONFIRM_PROVE, "");
}

/*
 * Moves the keys' choice on (1, Tab) or back (-1, Shift+Tab).
 */
void
kwl_confirm_form_move(
	struct kwl_confirm_form *form,
	int step)
{
	struct form_stop stops[FORM_STOPS_MAX];
	unsigned count;
	unsigned at;
	unsigned i;

	/* No way to go. */
	if (step == 0)
		return;

	/* Lists where the keys can be at this step. */
	count = form_stops(form, stops);
	if (count == 0)
		return;

	/* Finds where they are now. */
	at = 0;
	for (i = 0; i < count; i++) {
		if (stops[i].focus == form->focus &&
		    (form->focus != KWL_CONFIRM_FOCUS_WAY || stops[i].way == form->way_focus))
			at = i;
	}

	/* Goes round to the next or the previous place. */
	if (step > 0)
		at = (at + 1U) % count;
	else
		at = (at + count - 1U) % count;

	form->focus = stops[at].focus;
	form->way_focus = stops[at].way;
}

/*
 * Presses what the keys' choice is on (Enter): the field, a way or Cancel.
 */
enum kwl_confirm_action
kwl_confirm_form_press(
	struct kwl_confirm_form *form)
{
	enum kwl_confirm_action action;

	/* A closed form has nothing to press. */
	if (form->step == KWL_CONFIRM_CLOSED)
		return KWL_CONFIRM_STAY;

	/* Nor has one that is making the change. */
	if (form->step == KWL_CONFIRM_WORKING)
		return KWL_CONFIRM_STAY;

	/* Does what the chosen place does. */
	switch (form->focus) {
	case KWL_CONFIRM_FOCUS_WAY:
		kwl_confirm_form_choose(form, form->way_focus);
		action = KWL_CONFIRM_STAY;
		break;
	case KWL_CONFIRM_FOCUS_CANCEL:
		action = KWL_CONFIRM_CANCEL;
		break;
	default:
		action = kwl_confirm_form_enter(form);
		break;
	}

	/* Reports what the caller has to do. */
	return action;
}

/*
 * Erases what the caller has sent.
 */
void
kwl_confirm_form_sent(
	struct kwl_confirm_form *form)
{
	/* The proof. */
	form_wipe_secret(form->secret, sizeof(form->secret));

	/* The new PIN and password. */
	form_wipe_secret(form->pin, sizeof(form->pin));
	form_wipe_secret(form->password, sizeof(form->password));
}

/*
 * Gives the texts of the form's step.
 */
void
kwl_confirm_form_texts(
	const struct kwl_confirm_form *form,
	struct kwl_confirm_texts *texts)
{
	/* A step has none but what is set for it. */
	texts->title = "";
	texts->line = "";
	texts->hint = "";
	texts->waiting = "";

	/* Words the step. */
	switch (form->step) {
	case KWL_CONFIRM_PROVE:
		texts->title = "Confirm it is you";
		texts->line = form_change_line(form);
		texts->hint = kwl_confirm_form_way_name(form, form->way);
		break;
	case KWL_CONFIRM_CHECKING:
		texts->title = "Confirm it is you";
		texts->line = form_change_line(form);
		texts->waiting = "Checking...";
		break;
	case KWL_CONFIRM_PIN:
		texts->title = form_pin_title(form);
		if (form->have == KWL_CONFIRM_HAVE_NONE)
			texts->line = "Choose four to six digits.";
		else
			texts->line = "Choose four to six digits.\nThey take the place of the PIN you have now.";
		texts->hint = "New PIN";
		break;
	case KWL_CONFIRM_PIN_AGAIN:
		texts->title = form_pin_title(form);
		texts->line = "Type it once more.";
		texts->hint = "The same again";
		break;
	case KWL_CONFIRM_PASSWORD:
		texts->title = "Password";
		texts->line = "Choose a password. It is for SSH, the text screen, and when the PIN cannot be used.";
		texts->hint = "New password";
		break;
	case KWL_CONFIRM_PASSWORD_AGAIN:
		texts->title = "Password";
		texts->line = "Type it once more.";
		texts->hint = "The same again";
		break;
	case KWL_CONFIRM_WORKING:
		texts->title = form_pin_title(form);
		if (form->change == KWL_CONFIRM_CHANGE_SECURE_PIN)
			texts->waiting = "Setting up the security chip. This can take a few seconds...";
		else
			texts->waiting = "Setting the PIN...";
		break;
	default:
		break;
	}
}

/*
 * Gives the name of a way to confirm, a msgid.
 */
const char *
kwl_confirm_form_way_name(
	const struct kwl_confirm_form *form,
	unsigned way)
{
	/* The password and the recovery code have one name each. */
	if (way == KWL_CONFIRM_WAY_PASSWORD)
		return "Password";
	if (way == KWL_CONFIRM_WAY_RECOVERY)
		return "Recovery code";

	/* Anything else but the PIN is no way. */
	if (way != KWL_CONFIRM_WAY_PIN)
		return "";

	/* The PIN is named after the one the person has. */
	if (form->have == KWL_CONFIRM_HAVE_SECURE_PIN)
		return "Secure PIN";

	/* The ordinary PIN. */
	return "PIN";
}

/*
 * Tells whether the step has a field (and its keypad).
 */
int
kwl_confirm_form_takes_text(
	const struct kwl_confirm_form *form)
{
	int takes;

	/* The steps where something is typed. */
	switch (form->step) {
	case KWL_CONFIRM_PROVE:
	case KWL_CONFIRM_PIN:
	case KWL_CONFIRM_PIN_AGAIN:
	case KWL_CONFIRM_PASSWORD:
	case KWL_CONFIRM_PASSWORD_AGAIN:
		takes = 1;
		break;
	default:
		takes = 0;
		break;
	}

	/* Reports whether there is a field. */
	return takes;
}

/*
 * Tells whether the field takes digits alone, so that the keypad shows
 * them alone.
 */
int
kwl_confirm_form_digits(
	const struct kwl_confirm_form *form)
{
	/* A new PIN, typed once or twice. */
	if (form->step == KWL_CONFIRM_PIN)
		return 1;
	if (form->step == KWL_CONFIRM_PIN_AGAIN)
		return 1;

	/* The PIN given as the proof. */
	if (form->step == KWL_CONFIRM_PROVE && form->way == KWL_CONFIRM_WAY_PIN)
		return 1;

	/* Any other field takes text, and a step with none takes neither. */
	return 0;
}

/* Erases bytes through a volatile pointer, so the write is never dropped. */
static void
form_wipe_secret(
	char *secret,
	size_t size)
{
	volatile char *bytes;
	size_t i;

	/* Writes zero over every byte. */
	bytes = secret;
	for (i = 0; i < size; i++)
		bytes[i] = 0;
}

/* Empties the field. */
static void
form_field_clear(
	struct kwl_confirm_form *form)
{
	/* Erases what was typed and counts it as none. */
	form_wipe_secret(form->typed, sizeof(form->typed));
	form->typed_length = 0;
}

/*
 * Goes to a step with an empty field and a message, erasing every secret
 * the step has no use for.  A secret that the step is to hold has to be in
 * place before the call.
 */
static void
form_step(
	struct kwl_confirm_form *form,
	enum kwl_confirm_step step,
	const char *message)
{
	int keeps_first;
	int keeps_secret;
	int keeps_pin;
	int keeps_password;

	/* Lists what the new step holds on to. */
	keeps_first = 0;
	keeps_secret = 0;
	keeps_pin = 0;
	keeps_password = 0;
	switch (step) {
	case KWL_CONFIRM_CHECKING:
		keeps_secret = 1;
		break;
	case KWL_CONFIRM_PIN_AGAIN:
		keeps_first = 1;
		break;
	case KWL_CONFIRM_PASSWORD:
		keeps_pin = 1;
		break;
	case KWL_CONFIRM_PASSWORD_AGAIN:
		keeps_first = 1;
		keeps_pin = 1;
		break;
	case KWL_CONFIRM_WORKING:
		keeps_pin = 1;
		keeps_password = 1;
		break;
	default:
		break;
	}

	/* Erases the field and every secret not held on to. */
	form_field_clear(form);
	if (!keeps_first)
		form_wipe_secret(form->first, sizeof(form->first));
	if (!keeps_secret)
		form_wipe_secret(form->secret, sizeof(form->secret));
	if (!keeps_pin)
		form_wipe_secret(form->pin, sizeof(form->pin));
	if (!keeps_password)
		form_wipe_secret(form->password, sizeof(form->password));

	/* Shows the new step; the keys start on the field, or on Cancel while the proof is checked. */
	form->step = step;
	form->message = message;
	form->way_focus = 0;
	if (step == KWL_CONFIRM_CHECKING)
		form->focus = KWL_CONFIRM_FOCUS_CANCEL;
	else
		form->focus = KWL_CONFIRM_FOCUS_FIELD;
}

/* Gives the ways offered; none at all means the password. */
static unsigned
form_ways(
	unsigned ways)
{
	unsigned offered;

	/* Bits that name no way are dropped. */
	offered = ways & FORM_WAYS_ALL;
	if (offered == 0)
		return KWL_CONFIRM_WAY_PASSWORD;

	/* The ways that are there. */
	return offered;
}

/* Tells whether way is one single way among those offered. */
static int
form_way_offered(
	unsigned ways,
	unsigned way)
{
	/* No bit, or more than one, is no way. */
	if (way == 0)
		return 0;
	if ((way & (way - 1U)) != 0)
		return 0;

	/* The way has to be one of those offered. */
	if ((ways & way) == 0)
		return 0;

	/* It is offered. */
	return 1;
}

/* Picks the way to show: first if offered, else the PIN, the password or the recovery code. */
static unsigned
form_way_default(
	unsigned ways,
	unsigned first)
{
	int offered;

	/* The manager's first choice. */
	offered = form_way_offered(ways, first);
	if (offered)
		return first;

	/* Otherwise the PIN, then the password. */
	if ((ways & KWL_CONFIRM_WAY_PIN) != 0)
		return KWL_CONFIRM_WAY_PIN;
	if ((ways & KWL_CONFIRM_WAY_PASSWORD) != 0)
		return KWL_CONFIRM_WAY_PASSWORD;

	/* The recovery code is what is left. */
	return KWL_CONFIRM_WAY_RECOVERY;
}

/* Words why the proof was refused; tried is the way it was given by. */
static const char *
form_again_message(
	const char *reason,
	unsigned tried,
	unsigned ways)
{
	const char *said;
	unsigned left;
	int differs;
	int pin_lost;
	int lost;

	/* A PIN the security chip did not judge says why, and names what is left. */
	if (tried == KWL_CONFIRM_WAY_PIN) {
		left = 0U;
		if ((ways & KWL_CONFIRM_WAY_PASSWORD) != 0U)
			left |= KWL_PIN_LEFT_PASSWORD;
		if ((ways & KWL_CONFIRM_WAY_RECOVERY) != 0U)
			left |= KWL_PIN_LEFT_RECOVERY;

		/* The ways offered are sessiond's, which has already taken the PIN away or kept it. */
		said = kwl_pin_words(reason, left, &lost);
		if (said != NULL)
			return said;
	}

	/* The PIN is lost when it is turned off, or when it was tried and is no longer offered. */
	pin_lost = 0;
	if (reason != NULL) {
		differs = strcmp(reason, "pin-off");
		if (differs == 0)
			pin_lost = 1;
	}
	if (tried == KWL_CONFIRM_WAY_PIN && (ways & KWL_CONFIRM_WAY_PIN) == 0)
		pin_lost = 1;

	/* Says what to do instead of the PIN. */
	if (pin_lost) {
		if ((ways & KWL_CONFIRM_WAY_PASSWORD) != 0)
			return "Too many wrong PINs. Use your password.";
		return "Too many wrong PINs. Try again in 5 minutes.";
	}

	/* A refusal with no word. */
	if (reason == NULL)
		return "That did not work. Try again.";

	/* A wrong secret names what was tried. */
	differs = strcmp(reason, "bad-secret");
	if (differs == 0) {
		if (tried == KWL_CONFIRM_WAY_PIN)
			return "Wrong PIN. Try again.";
		if (tried == KWL_CONFIRM_WAY_PASSWORD)
			return "Wrong password. Try again.";
		if (tried == KWL_CONFIRM_WAY_RECOVERY)
			return "That recovery code is wrong. Try again.";
	}

	/* The check ran out of time. */
	differs = strcmp(reason, "timeout");
	if (differs == 0)
		return "That took too long. Try again.";

	/* Any other reason. */
	return "That did not work. Try again.";
}

/* Tells whether the field holds a PIN: four to six digits. */
static int
form_pin_shape(
	const struct kwl_confirm_form *form)
{
	size_t i;

	/* The number of digits. */
	if (form->typed_length < KWL_CONFIRM_PIN_MIN)
		return 0;
	if (form->typed_length > KWL_CONFIRM_PIN_MAX)
		return 0;

	/* Refuses anything but a digit. */
	for (i = 0; i < form->typed_length; i++) {
		if (form->typed[i] < '0' || form->typed[i] > '9')
			return 0;
	}

	/* It is a PIN's shape. */
	return 1;
}

/* Enters the proof: the field becomes the secret to send. */
static enum kwl_confirm_action
form_enter_prove(
	struct kwl_confirm_form *form)
{
	int shape;

	/* A PIN of another length is refused before it is sent. */
	if (form->way == KWL_CONFIRM_WAY_PIN) {
		shape = form_pin_shape(form);
		if (!shape) {
			form_step(form, KWL_CONFIRM_PROVE, "A PIN has four to six digits.");
			return KWL_CONFIRM_STAY;
		}
	}

	/* Keeps the proof for the caller and waits for the answer. */
	memcpy(form->secret, form->typed, sizeof(form->secret));
	form_step(form, KWL_CONFIRM_CHECKING, "");

	/* The caller sends it. */
	return KWL_CONFIRM_SEND_PROOF;
}

/* Enters the new PIN for the first time. */
static enum kwl_confirm_action
form_enter_pin(
	struct kwl_confirm_form *form)
{
	int shape;

	/* A PIN of another length is refused. */
	shape = form_pin_shape(form);
	if (!shape) {
		form_step(form, KWL_CONFIRM_PIN, "Use four to six digits.");
		return KWL_CONFIRM_STAY;
	}

	/* Keeps it to compare with the second typing. */
	memcpy(form->first, form->typed, sizeof(form->first));
	form_step(form, KWL_CONFIRM_PIN_AGAIN, "");

	/* Nothing to send yet. */
	return KWL_CONFIRM_STAY;
}

/* Enters the new PIN once more. */
static enum kwl_confirm_action
form_enter_pin_again(
	struct kwl_confirm_form *form)
{
	int differs;

	/* The two have to be the same, else both go. */
	differs = strcmp(form->typed, form->first);
	if (differs != 0) {
		form_step(form, KWL_CONFIRM_PIN, "The two do not match. Choose again.");
		return KWL_CONFIRM_STAY;
	}

	/* Keeps the PIN; its length was checked at the first typing. */
	memcpy(form->pin, form->first, sizeof(form->pin));

	/* An account with no password takes one next. */
	if (form->account) {
		form_step(form, KWL_CONFIRM_PASSWORD, "");
		return KWL_CONFIRM_STAY;
	}

	/* The caller sends the PIN, with no password. */
	form_step(form, KWL_CONFIRM_WORKING, "");
	return KWL_CONFIRM_SEND_SECRETS;
}

/* Enters the new password for the first time. */
static enum kwl_confirm_action
form_enter_password(
	struct kwl_confirm_form *form)
{
	/* A password of too few bytes is refused. */
	if (form->typed_length < KWL_CONFIRM_PASSWORD_MIN) {
		form_step(form, KWL_CONFIRM_PASSWORD, "Use at least 8 characters.");
		return KWL_CONFIRM_STAY;
	}

	/* Keeps it to compare with the second typing. */
	memcpy(form->first, form->typed, sizeof(form->first));
	form_step(form, KWL_CONFIRM_PASSWORD_AGAIN, "");

	/* Nothing to send yet. */
	return KWL_CONFIRM_STAY;
}

/* Enters the new password once more. */
static enum kwl_confirm_action
form_enter_password_again(
	struct kwl_confirm_form *form)
{
	int differs;

	/* The two have to be the same, else the password is chosen again. */
	differs = strcmp(form->typed, form->first);
	if (differs != 0) {
		form_step(form, KWL_CONFIRM_PASSWORD, "The two do not match. Choose again.");
		return KWL_CONFIRM_STAY;
	}

	/* Keeps the password beside the PIN for the caller. */
	memcpy(form->password, form->typed, sizeof(form->password));
	form_step(form, KWL_CONFIRM_WORKING, "");

	/* The caller sends both. */
	return KWL_CONFIRM_SEND_SECRETS;
}

/* Lists the places the keys can be at the form's step, in Tab's order; gives how many. */
static unsigned
form_stops(
	const struct kwl_confirm_form *form,
	struct form_stop *stops)
{
	unsigned count;
	unsigned listed;
	unsigned way;
	int takes;

	/* While the proof is checked there is Cancel alone. */
	count = 0;
	if (form->step == KWL_CONFIRM_CHECKING) {
		stops[count].focus = KWL_CONFIRM_FOCUS_CANCEL;
		stops[count].way = 0;
		count++;
		return count;
	}

	/* A closed or working form has none. */
	takes = kwl_confirm_form_takes_text(form);
	if (!takes)
		return count;

	/* The field comes first. */
	stops[count].focus = KWL_CONFIRM_FOCUS_FIELD;
	stops[count].way = 0;
	count++;

	/* Counts the ways offered. */
	listed = 0;
	for (way = KWL_CONFIRM_WAY_PASSWORD; way <= KWL_CONFIRM_WAY_PIN; way <<= 1) {
		if ((form->ways & way) != 0)
			listed++;
	}

	/* The ways are listed only for the proof, and only when there is a choice. */
	if (form->step == KWL_CONFIRM_PROVE && listed >= 2) {
		for (way = KWL_CONFIRM_WAY_PASSWORD; way <= KWL_CONFIRM_WAY_PIN; way <<= 1) {
			if ((form->ways & way) != 0) {
				stops[count].focus = KWL_CONFIRM_FOCUS_WAY;
				stops[count].way = way;
				count++;
			}
		}
	}

	/* Cancel comes last. */
	stops[count].focus = KWL_CONFIRM_FOCUS_CANCEL;
	stops[count].way = 0;
	count++;

	/* How many places there are. */
	return count;
}

/* Gives the line that says what the proof is asked for. */
static const char *
form_change_line(
	const struct kwl_confirm_form *form)
{
	/* A change of the PIN, or a first one in its place. */
	if (form->change == KWL_CONFIRM_CHANGE_PIN) {
		if (form->have == KWL_CONFIRM_HAVE_PIN)
			return "To change the PIN";
		return "To set the PIN";
	}

	/* A change of the Secure PIN. */
	if (form->have == KWL_CONFIRM_HAVE_SECURE_PIN)
		return "To change the Secure PIN";

	/* The first Secure PIN. */
	return "To set up the Secure PIN";
}

/* Gives the heading of the steps that set the new PIN. */
static const char *
form_pin_title(
	const struct kwl_confirm_form *form)
{
	/* The Secure PIN has its own. */
	if (form->change == KWL_CONFIRM_CHANGE_SECURE_PIN)
		return "Set up the Secure PIN";

	/* The ordinary PIN. */
	return "Set up the PIN";
}
