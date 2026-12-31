/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes sessiond keeps for the person at the screen (confirm.h): the
 * session's lines, the answers of the change's passkey, the change's end,
 * and the record of what was changed.
 *
 * Secrets stay only in the change's own buffers and in passkey's request,
 * and each is erased as soon as it has been passed on.  A line that carries
 * secrets takes all of them before anything is said about it, so none is
 * ever read as a request.  The change reaches NONE through confirm_end
 * alone.
 */

#include "confirm.h"
#include "../../base/common/account.h"

#include <shadow.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

/* The room for an account's shadow line. */
#define CONFIRM_SHADOW_SIZE	4096U

/* The longest reason word of passkey's that is passed on. */
#define CONFIRM_REASON_MAX	32

/* The ID of the last change; 0 is never given. */
static uint32_t confirm_last_id;

static void confirm_line(struct sessiond_confirm *confirm, int locked);
static void confirm_change(struct sessiond_confirm *confirm, int locked);
static void confirm_answer_of(struct sessiond_confirm *confirm);
static void confirm_give(struct sessiond_confirm *confirm);
static void confirm_told(struct sessiond_confirm *confirm, const char *answer);
static void confirm_styles_told(struct sessiond_confirm *confirm, const char *answer);
static void confirm_checked(struct sessiond_confirm *confirm, const char *answer);
static void confirm_made(struct sessiond_confirm *confirm, const char *answer);
static void confirm_ask(struct sessiond_confirm *confirm);
static void confirm_need(struct sessiond_confirm *confirm);
static void confirm_record(const struct sessiond_confirm *confirm, const char *reason);
static void confirm_end(struct sessiond_confirm *confirm);
static void confirm_answer(const struct sessiond_confirm *confirm, const char *line);
static int confirm_password(const struct sessiond_confirm *confirm);
static void confirm_wipe(void *memory, size_t size);

/*
 * Starts a session's changes, with none under way.
 */
void
sessiond_confirm_init(
	struct sessiond_confirm *confirm,
	int socket,
	const struct sessiond_account *owner)
{
	/* The session's socket and user. */
	memset(confirm, 0, sizeof(*confirm));
	confirm->socket = socket;
	confirm->owner = owner;

	/* The change's own exchange, which answers the change and no socket. */
	sessiond_exchange_init(&confirm->exchange, -1, owner, NULL);
	confirm->exchange.asked = 1;
}

/*
 * Takes one line of the session's socket; locked says that its lock screen
 * shows.  Returns 1 when it was a change's (a request, or a secret's line,
 * which is erased), 0 when it is another request (the line is left as it
 * was).
 */
int
sessiond_confirm_take(
	struct sessiond_confirm *confirm,
	char *line,
	int locked)
{
	size_t length;

	/* A secret's line of the line waiting for it: kept, erased from the line. */
	if (confirm->pending.secrets > confirm->lines_have) {
		length = strlen(line);
		snprintf(confirm->lines[confirm->lines_have], sizeof(confirm->lines[0]), "%s", line);
		confirm_wipe(line, length);
		confirm->lines_have++;

		/* The last of its lines carries the line out. */
		if (confirm->lines_have == confirm->pending.secrets)
			confirm_line(confirm, locked);
		return 1;
	}

	/* A line about something else is the caller's. */
	sessiond_confirm_line_read(line, &confirm->pending);
	if (confirm->pending.verb == SESSIOND_CONFIRM_VERB_NONE) {
		memset(&confirm->pending, 0, sizeof(confirm->pending));
		return 0;
	}

	/* A line without secrets is carried out at once. */
	confirm->lines_have = 0U;
	if (confirm->pending.secrets == 0U)
		confirm_line(confirm, locked);
	return 1;
}

/*
 * Moves the change on: passkey's answer, and the change's end when it took
 * too long.  Called every pass of the loop that serves the socket.
 */
void
sessiond_confirm_tick(
	struct sessiond_confirm *confirm)
{
	char answer[SESSIOND_LINE_MAX];
	long long now;
	int told;

	/* passkey's work, and its answer, once. */
	sessiond_exchange_tick(&confirm->exchange);
	told = sessiond_exchange_told(&confirm->exchange, answer, sizeof(answer));
	if (told) {
		confirm_told(confirm, answer);
		confirm_wipe(answer, sizeof(answer));
	}

	/* A change that took too long is given up. */
	if (confirm->state == SESSIOND_CONFIRM_NONE)
		return;
	now = sessiond_milliseconds();
	if (now >= confirm->deadline_ms)
		sessiond_confirm_cancel(confirm);
}

/*
 * Gives the output of the change's passkey to poll, or -1.
 */
int
sessiond_confirm_fd(
	const struct sessiond_confirm *confirm)
{
	/* The exchange's. */
	return sessiond_exchange_fd(&confirm->exchange);
}

/*
 * Tells whether passkey runs for the change or an answer waits, so that the
 * loop looks often.
 */
int
sessiond_confirm_busy(
	const struct sessiond_confirm *confirm)
{
	int busy;

	/* passkey, a held answer, or one not taken yet. */
	busy = sessiond_exchange_busy(&confirm->exchange);
	if (busy)
		return 1;
	if (confirm->exchange.told[0] != '\0')
		return 1;

	/* Nothing is under way. */
	return 0;
}

/*
 * Ends the change under way because the screen locked or the machine is
 * about to sleep: it is answered CHANGE FAIL canceled.  A change passkey is
 * making is told to stop and answered once passkey says how it went.
 */
void
sessiond_confirm_cancel(
	struct sessiond_confirm *confirm)
{
	/* Nothing to end. */
	if (confirm->state == SESSIOND_CONFIRM_NONE)
		return;

	/* passkey is making it: it may still make it, so its word is waited for. */
	if (confirm->state == SESSIOND_CONFIRM_RUNNING) {
		confirm->canceled = 1;
		sessiond_exchange_cancel(&confirm->exchange);
		return;
	}

	/* Given up now; what passkey still says is taken and dropped. */
	sessiond_exchange_cancel(&confirm->exchange);
	confirm_answer(confirm, "CHANGE FAIL canceled");
	confirm_end(confirm);
}

/*
 * Ends the change under way without an answer: the session is over.
 */
void
sessiond_confirm_stop(
	struct sessiond_confirm *confirm)
{
	/* A change cut off while passkey made it is recorded, as nobody hears how it went. */
	if (confirm->state == SESSIOND_CONFIRM_RUNNING)
		confirm_record(confirm, "cut off by the end of the session, may have been made");

	/* passkey is killed, and nothing secret or half read is left. */
	sessiond_exchange_stop(&confirm->exchange);
	confirm_end(confirm);
	memset(&confirm->pending, 0, sizeof(confirm->pending));
	confirm->lines_have = 0U;
}

/* Carries out a line whose secrets have all come, then forgets it and them. */
static void
confirm_line(
	struct sessiond_confirm *confirm,
	int locked)
{
	/* A line that cannot be carried out changes nothing. */
	if (confirm->pending.malformed) {
		confirm_answer(confirm, "CHANGE ERROR");
	} else {
		switch (confirm->pending.verb) {
		case SESSIOND_CONFIRM_VERB_CHANGE:
			confirm_change(confirm, locked);
			break;
		case SESSIOND_CONFIRM_VERB_CANCEL:
			sessiond_confirm_cancel(confirm);
			break;
		case SESSIOND_CONFIRM_VERB_CONFIRM:
			confirm_answer_of(confirm);
			break;
		case SESSIOND_CONFIRM_VERB_GIVE:
			confirm_give(confirm);
			break;
		case SESSIOND_CONFIRM_VERB_NONE:
			break;
		}
	}

	/* Neither the line nor its secrets are kept. */
	confirm_wipe(confirm->lines, sizeof(confirm->lines));
	memset(&confirm->pending, 0, sizeof(confirm->pending));
	confirm->lines_have = 0U;
}

/* CHANGE: begins a change by asking passkey for the account's styles. */
static void
confirm_change(
	struct sessiond_confirm *confirm,
	int locked)
{
	char answer[SESSIOND_LINE_MAX];
	int busy;
	int error;

	/* One at a time. */
	if (confirm->state != SESSIOND_CONFIRM_NONE) {
		confirm_answer(confirm, "CHANGE FAIL busy");
		return;
	}

	/* None on the lock screen. */
	if (locked) {
		confirm_answer(confirm, "CHANGE FAIL locked");
		return;
	}

	/* The passkey of the change before, or its wrong secret's wait, is not over yet. */
	busy = sessiond_exchange_busy(&confirm->exchange);
	if (busy) {
		confirm_answer(confirm, "CHANGE FAIL busy");
		return;
	}

	/* What an ended change's passkey still said is dropped. */
	(void)sessiond_exchange_told(&confirm->exchange, answer, sizeof(answer));
	confirm_wipe(answer, sizeof(answer));

	/* The new change, with an ID of its own. */
	confirm_last_id++;
	if (confirm_last_id == 0U)
		confirm_last_id = 1U;
	confirm->id = confirm_last_id;
	confirm->change = confirm->pending.change;
	confirm->origin = confirm->pending.origin;
	confirm->deadline_ms = sessiond_milliseconds() + SESSIOND_CONFIRM_MS;
	confirm->state = SESSIOND_CONFIRM_LOOKING;

	/* The ways the account can confirm itself. */
	error = sessiond_exchange_ask(&confirm->exchange, SESSIOND_COMMAND_STYLES, SESSIOND_STYLE_PASSWORD, NULL, NULL, 0LL);
	if (error != 0) {
		confirm_answer(confirm, "CHANGE FAIL internal");
		confirm_end(confirm);
	}
}

/* CONFIRM: has passkey check what the person gave, in a way that was offered. */
static void
confirm_answer_of(
	struct sessiond_confirm *confirm)
{
	int style;
	int error;

	/* Only the answer the change awaits, in a way it offered. */
	if (confirm->state != SESSIOND_CONFIRM_ASKED ||
	    confirm->pending.id != confirm->id ||
	    (confirm->pending.style & confirm->styles) == 0U) {
		confirm_answer(confirm, "CHANGE ERROR");
		return;
	}

	/* The way, as passkey's request names it. */
	style = SESSIOND_STYLE_PASSWORD;
	if (confirm->pending.style == SESSIOND_CONFIRM_PIN)
		style = SESSIOND_STYLE_PIN;
	if (confirm->pending.style == SESSIOND_CONFIRM_RECOVERY)
		style = SESSIOND_STYLE_RECOVERY;

	/* passkey checks it. */
	confirm->style = confirm->pending.style;
	confirm->state = SESSIOND_CONFIRM_CHECKING;
	error = sessiond_exchange_ask(&confirm->exchange, SESSIOND_COMMAND_PROVE, style, confirm->lines[0], NULL, 0LL);
	if (error != 0) {
		confirm_answer(confirm, "CHANGE FAIL internal");
		confirm_end(confirm);
	}
}

/* GIVE: has passkey set the new PIN (with a new password where the account has none) or make the new Secure PIN's key. */
static void
confirm_give(
	struct sessiond_confirm *confirm)
{
	char *password;
	char chip[8];
	int error;

	/* Only the new PIN the change awaits, with a password exactly when one is asked for. */
	if (confirm->state != SESSIOND_CONFIRM_NEEDING ||
	    confirm->pending.id != confirm->id ||
	    confirm->pending.account != confirm->account) {
		confirm_answer(confirm, "CHANGE ERROR");
		return;
	}

	/* passkey sets it. */
	confirm->state = SESSIOND_CONFIRM_RUNNING;
	if (confirm->change == SESSIOND_CHANGE_PIN) {
		/* The new password's line, if there is one. */
		password = NULL;
		if (confirm->account)
			password = confirm->lines[1];
		error = sessiond_exchange_ask(&confirm->exchange, SESSIOND_COMMAND_SET_PIN, SESSIOND_STYLE_PIN, confirm->lines[0],
		    password, SESSIOND_SET_PIN_MS);
	} else {
		/* Whether the person was told that the chip is not the one of before. */
		snprintf(chip, sizeof(chip), "same");
		if (confirm->change == SESSIOND_CHANGE_SECURE_PIN_CHANGED)
			snprintf(chip, sizeof(chip), "changed");
		error = sessiond_exchange_ask(&confirm->exchange, SESSIOND_COMMAND_SET_SECURE_PIN, SESSIOND_STYLE_PIN, confirm->lines[0],
		    chip, SESSIOND_SET_SECURE_PIN_MS);
	}

	/* A passkey that cannot be asked ends the change. */
	if (error != 0) {
		confirm_answer(confirm, "CHANGE FAIL internal");
		confirm_end(confirm);
	}
}

/*
 * passkey's answer for the change.  A line that is not an answer (a
 * status), and an answer for a change that has ended, say nothing.
 */
static void
confirm_told(
	struct sessiond_confirm *confirm,
	const char *answer)
{
	/* By what passkey was asked. */
	switch (confirm->state) {
	case SESSIOND_CONFIRM_LOOKING:
		confirm_styles_told(confirm, answer);
		break;
	case SESSIOND_CONFIRM_CHECKING:
		confirm_checked(confirm, answer);
		break;
	case SESSIOND_CONFIRM_RUNNING:
		confirm_made(confirm, answer);
		break;
	case SESSIOND_CONFIRM_NONE:
	case SESSIOND_CONFIRM_ASKED:
	case SESSIOND_CONFIRM_NEEDING:
		break;
	}
}

/* The account's styles: asks the person who they are, or goes straight to the new PIN. */
static void
confirm_styles_told(
	struct sessiond_confirm *confirm,
	const char *answer)
{
	long long now;
	long long recent;
	int match;
	int password;
	int wanted;

	/* Without the styles nothing can be confirmed, and that is said as it is. */
	match = strncmp(answer, "STYLES ", 7U);
	if (match != 0) {
		confirm_answer(confirm, "CHANGE FAIL internal");
		confirm_end(confirm);
		return;
	}

	/* The ways; an account without a password is never asked for one. */
	password = confirm_password(confirm);
	confirm->styles = sessiond_confirm_styles(answer + 7, password);
	if (!password) {
		confirm->styles &= ~SESSIOND_CONFIRM_PASSWORD;
		if (confirm->styles == 0U)
			confirm->styles = SESSIOND_CONFIRM_RECOVERY;
	}
	confirm->has_password = password;

	/* A new password comes with the new PIN of an account that has none; a Secure PIN alone is set. */
	confirm->account = 0;
	if (confirm->change == SESSIOND_CHANGE_PIN && !password)
		confirm->account = 1;

	/* Asked unless the person has just typed a secret. */
	now = sessiond_milliseconds();
	recent = sessiond_recent(confirm->owner->passwd.pw_uid);
	wanted = sessiond_confirm_wanted(confirm->origin, now, recent);
	if (wanted) {
		confirm_ask(confirm);
	} else {
		confirm_need(confirm);
	}
}

/* The check of what the person gave: the new PIN, or the ways that are left. */
static void
confirm_checked(
	struct sessiond_confirm *confirm,
	const char *answer)
{
	char line[SESSIOND_LINE_MAX];
	char styles[SESSIOND_CONFIRM_STYLES_TEXT];
	const char *reason;
	int match;
	int off;
	int allowed;

	/* Right: the new PIN is asked for. */
	match = strcmp(answer, "OK");
	if (match == 0) {
		confirm_need(confirm);
		return;
	}

	/* Anything but a failure says nothing. */
	match = strncmp(answer, "FAIL ", 5U);
	if (match != 0)
		return;

	/* The PIN goes once it is off; an account left with no way has its password, or its recovery code. */
	reason = answer + 5;
	off = strcmp(reason, "pin-off");
	allowed = sessiond_exchange_pin_allowed(&confirm->exchange);
	if (off == 0 || !allowed)
		confirm->styles &= ~SESSIOND_CONFIRM_PIN;
	if (confirm->styles == 0U) {
		confirm->styles = SESSIOND_CONFIRM_PASSWORD;
		if (!confirm->has_password)
			confirm->styles = SESSIOND_CONFIRM_RECOVERY;
	}

	/* Asked again (the exchange held the answer for the wrong secret's wait). */
	confirm->state = SESSIOND_CONFIRM_ASKED;
	(void)sessiond_confirm_styles_text(confirm->styles, styles, sizeof(styles));
	snprintf(line, sizeof(line), "AGAIN %u %.*s %s", (unsigned)confirm->id, CONFIRM_REASON_MAX, reason, styles);
	confirm_answer(confirm, line);
}

/* passkey has made the change or has not: told and recorded, and the change ends. */
static void
confirm_made(
	struct sessiond_confirm *confirm,
	const char *answer)
{
	char line[SESSIOND_LINE_MAX];
	const char *reason;
	int match;

	/* Made, even if it was given up meanwhile. */
	match = strcmp(answer, "OK");
	if (match == 0) {
		confirm_record(confirm, NULL);
		confirm_answer(confirm, "CHANGE OK");
		confirm_end(confirm);
		return;
	}

	/* Anything but a failure says nothing. */
	match = strncmp(answer, "FAIL ", 5U);
	if (match != 0)
		return;

	/* Not made: passkey's word, or that it was given up. */
	reason = answer + 5;
	if (confirm->canceled)
		reason = "canceled";
	confirm_record(confirm, reason);
	snprintf(line, sizeof(line), "CHANGE FAIL %.*s", CONFIRM_REASON_MAX, reason);
	confirm_answer(confirm, line);
	confirm_end(confirm);
}

/* ASK: who is there has to be confirmed. */
static void
confirm_ask(
	struct sessiond_confirm *confirm)
{
	char line[SESSIOND_LINE_MAX];
	char styles[SESSIOND_CONFIRM_STYLES_TEXT];

	/* The ways, the one to show first first. */
	confirm->state = SESSIOND_CONFIRM_ASKED;
	(void)sessiond_confirm_styles_text(confirm->styles, styles, sizeof(styles));
	snprintf(line, sizeof(line), "ASK %u %s", (unsigned)confirm->id, styles);
	confirm_answer(confirm, line);
}

/* NEED: the new PIN, with a new password where the account has none. */
static void
confirm_need(
	struct sessiond_confirm *confirm)
{
	char line[SESSIOND_LINE_MAX];
	const char *what;

	/* What is asked for. */
	what = "pin";
	if (confirm->account)
		what = "account";

	/* Asked. */
	confirm->state = SESSIOND_CONFIRM_NEEDING;
	snprintf(line, sizeof(line), "NEED %u %s", (unsigned)confirm->id, what);
	confirm_answer(confirm, line);
}

/*
 * Records a change that passkey was asked to make: what was changed, the
 * account, how the person was confirmed, and how it went (reason NULL when
 * it was made).  No secret and nothing of one is told.
 */
static void
confirm_record(
	const struct sessiond_confirm *confirm,
	const char *reason)
{
	char styles[SESSIOND_CONFIRM_STYLES_TEXT];
	const char *method;
	const char *what;

	/* The PIN, or the Secure PIN the chip checks. */
	what = "pin";
	if (confirm->change != SESSIOND_CHANGE_PIN)
		what = "Secure PIN";

	/* The way the person was confirmed, or that nothing was asked. */
	method = "recent sign-in";
	if (confirm->style != 0U) {
		(void)sessiond_confirm_styles_text(confirm->style, styles, sizeof(styles));
		method = styles;
	}

	/* Made, or not. */
	if (reason == NULL) {
		syslog(LOG_NOTICE, "change of the %s of %s, confirmed by %s: changed", what, confirm->owner->passwd.pw_name, method);
	} else {
		syslog(LOG_WARNING, "change of the %s of %s, confirmed by %s: not changed (%s)", what, confirm->owner->passwd.pw_name,
		    method, reason);
	}
}

/* The one way to NONE: the change is forgotten and its secrets erased. */
static void
confirm_end(
	struct sessiond_confirm *confirm)
{
	/* No change, and nothing of the last one. */
	confirm->state = SESSIOND_CONFIRM_NONE;
	confirm->styles = 0U;
	confirm->style = 0U;
	confirm->has_password = 0;
	confirm->account = 0;
	confirm->canceled = 0;
	confirm->deadline_ms = 0LL;
	confirm_wipe(confirm->lines, sizeof(confirm->lines));
}

/* Writes one line on the session's socket. */
static void
confirm_answer(
	const struct sessiond_confirm *confirm,
	const char *line)
{
	char text[SESSIOND_LINE_MAX + 2U];
	int length;

	/* The line and its end, in one write. */
	length = snprintf(text, sizeof(text), "%s\n", line);
	if (length > 0 && (size_t)length < sizeof(text))
		(void)write(confirm->socket, text, (size_t)length);
}

/*
 * Tells whether the account has a password: every account but one whose
 * shadow field is just *passkey.  One that cannot be read is taken to have
 * one, so that no password is asked for that is not needed.
 */
static int
confirm_password(
	const struct sessiond_confirm *confirm)
{
	struct spwd shadow;
	struct spwd *found;
	char buffer[CONFIRM_SHADOW_SIZE];
	enum account_kind kind;
	int password;
	int error;

	/* The account's shadow line. */
	found = NULL;
	error = getspnam_r(confirm->owner->passwd.pw_name, &shadow, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL)
		return 1;

	/* Its password field. */
	kind = account_password_kind(shadow.sp_pwdp, strlen(shadow.sp_pwdp));
	password = 1;
	if (kind == ACCOUNT_KIND_PASSKEY)
		password = 0;
	confirm_wipe(buffer, sizeof(buffer));

	/* Succeeded: whether there is one. */
	return password;
}

/* Wipes a secret through a volatile pointer, which the compiler may not drop. */
static void
confirm_wipe(
	void *memory,
	size_t size)
{
	volatile unsigned char *byte;
	size_t index;

	/* Every byte. */
	byte = memory;
	for (index = 0U; index < size; index++)
		byte[index] = 0U;
}
