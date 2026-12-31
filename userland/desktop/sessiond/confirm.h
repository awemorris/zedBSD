/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes sessiond keeps for the person at the screen
 * (docs/architecture/security.md, "Changing the PIN from the desktop"):
 * the session's compositor asks for a change of the PIN or the Secure PIN, sessiond decides
 * whether the person has to confirm who they are, has passkey check it, and
 * has passkey make the change.  No program of the session, its compositor
 * included, can say that the person was confirmed: it can only pass on what
 * the person typed.
 *
 * confirm.c keeps the change under way and speaks the lines of
 * confirm-rules.h on the session's socket.  A change goes through these
 * states:
 *
 *   NONE      nothing is under way
 *   LOOKING   passkey tells the account's styles
 *   ASKED     the person is asked who they are (ASK, AGAIN)
 *   CHECKING  passkey checks what they gave; a wrong one counts and waits
 *             as a wrong one of the lock screen does
 *   NEEDING   the new PIN is asked for (NEED)
 *   RUNNING   passkey makes the change
 *
 * It ends in NONE from every state: changed, refused by passkey, not gone
 * on with (CHANGE CANCEL), the screen locked, the machine about to sleep,
 * the session's end, or SESSIOND_CONFIRM_MS after it began.  Every way there
 * goes through one function, which stops the passkey under way and erases
 * the secrets.  A passkey stopped while it makes a change leaves the account
 * as it was or changed, and nothing between.
 *
 * The change has an exchange of its own (auth.h), beside the session's: the
 * lock screen's UNLOCK never waits for it, and its answers, which begin with
 * words of their own, are never taken for UNLOCK's.  The exchange answers
 * the change and not the socket.
 */

#ifndef SESSIOND_CONFIRM_H
#define SESSIOND_CONFIRM_H

#include "auth.h"
#include "confirm-rules.h"

/* How long a change may take from its CHANGE to its end (milliseconds). */
#define SESSIOND_CONFIRM_MS		300000LL

/* How long passkey may take to set a PIN, and a Secure PIN, whose chip may be slow (milliseconds). */
#define SESSIOND_SET_PIN_MS		10000LL
#define SESSIOND_SET_SECURE_PIN_MS	40000LL

/* Where the change under way is (above). */
enum sessiond_confirm_state {
	SESSIOND_CONFIRM_NONE,
	SESSIOND_CONFIRM_LOOKING,
	SESSIOND_CONFIRM_ASKED,
	SESSIOND_CONFIRM_CHECKING,
	SESSIOND_CONFIRM_NEEDING,
	SESSIOND_CONFIRM_RUNNING
};

/*
 * The change of one session: at most one at a time.
 *
 * socket and owner are the session's for as long as it runs.  id numbers
 * the change under way and is never given again; styles are the ways the
 * last ASK or AGAIN offered, style the one passkey checks (or checked, for
 * the record; 0 when nothing was asked), has_password whether the account has
 * one (known once passkey has told the styles), account whether the new
 * password is asked for too, canceled whether the change was given up while passkey made
 * it, and deadline_ms when the change is given up.  pending is the line
 * whose secrets are still to come, kept in lines until the last of them.
 */
struct sessiond_confirm {
	int socket;
	const struct sessiond_account *owner;
	enum sessiond_confirm_state state;
	uint32_t id;
	enum sessiond_change change;
	enum sessiond_change_origin origin;
	unsigned styles;
	unsigned style;
	int has_password;
	int account;
	int canceled;
	long long deadline_ms;
	struct sessiond_confirm_line pending;
	unsigned lines_have;
	char lines[2][SESSIOND_LINE_MAX];
	struct sessiond_exchange exchange;
};

void sessiond_confirm_init(struct sessiond_confirm *confirm, int socket, const struct sessiond_account *owner);
int sessiond_confirm_take(struct sessiond_confirm *confirm, char *line, int locked);
void sessiond_confirm_tick(struct sessiond_confirm *confirm);
int sessiond_confirm_fd(const struct sessiond_confirm *confirm);
int sessiond_confirm_busy(const struct sessiond_confirm *confirm);
void sessiond_confirm_cancel(struct sessiond_confirm *confirm);
void sessiond_confirm_stop(struct sessiond_confirm *confirm);

#endif
