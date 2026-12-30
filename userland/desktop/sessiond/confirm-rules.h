/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the changes sessiond keeps for the person at the screen
 * (confirm.h): the session's lines about them, whether the person has to
 * confirm who they are, and the ways they may.  Pure: no file, no process,
 * no clock, so the host tests run them alone.
 *
 * The session's lines, each with its secrets on the lines after it:
 *   CHANGE ORIGIN WHAT      begins a change.  ORIGIN is - (the person just
 *                           used the settings), stale (nobody pressed
 *                           anything for a while) or other-program (another
 *                           program asks).  WHAT is pin, secure-pin or
 *                           secure-pin-changed (a Secure PIN again, knowing
 *                           that the chip is not the one of before)
 *   CHANGE CANCEL           the person does not go on
 *   CONFIRM ID STYLE        the answer to an ASK or an AGAIN.  STYLE is
 *                           password, pin or recovery; one secret line
 *   GIVE ID pin             the answer to a NEED pin: the new PIN's line
 *   GIVE ID account         the answer to a NEED account: the new PIN's
 *                           line, then the new password's
 * sessiond's:
 *   ASK ID STYLES           who is there has to be confirmed; the ways,
 *                           separated by a space, the one to show first first
 *   AGAIN ID REASON STYLES  that was wrong, told after the delay of a wrong
 *                           password; the ways that are left
 *   NEED ID pin|account     the new PIN, with a new password where the
 *                           account has none
 *   CHANGE OK               changed
 *   CHANGE FAIL REASON      not changed; nothing is kept
 *   CHANGE ERROR            the last line was not understood or not awaited;
 *                           what was under way goes on
 * ID is a number from 1 to 4294967295, another one for each change.
 */

#ifndef SESSIOND_CONFIRM_RULES_H
#define SESSIOND_CONFIRM_RULES_H

#include <stddef.h>
#include <stdint.h>

/* How long after the person signed in or unlocked the screen a change asks nothing (milliseconds). */
#define SESSIOND_RECENT_MS		300000LL

/* The room for an answer's list of ways, with its NUL. */
#define SESSIOND_CONFIRM_STYLES_TEXT	32U

/* The ways to confirm, as bits. */
#define SESSIOND_CONFIRM_PASSWORD	0x1U
#define SESSIOND_CONFIRM_PIN		0x2U
#define SESSIOND_CONFIRM_RECOVERY	0x4U

/* Which of the session's lines one is; NONE is a line about something else. */
enum sessiond_confirm_verb {
	SESSIOND_CONFIRM_VERB_NONE,
	SESSIOND_CONFIRM_VERB_CHANGE,
	SESSIOND_CONFIRM_VERB_CANCEL,
	SESSIOND_CONFIRM_VERB_CONFIRM,
	SESSIOND_CONFIRM_VERB_GIVE
};

/* What a change changes. */
enum sessiond_change {
	SESSIOND_CHANGE_NONE,
	SESSIOND_CHANGE_PIN,
	SESSIOND_CHANGE_SECURE_PIN,
	SESSIOND_CHANGE_SECURE_PIN_CHANGED
};

/* Who a change comes from, as the session's compositor judged it. */
enum sessiond_change_origin {
	SESSIOND_ORIGIN_PERSON,
	SESSIOND_ORIGIN_STALE,
	SESSIOND_ORIGIN_OTHER_PROGRAM
};

/*
 * One of the session's lines, read.
 *
 * malformed is set for a line that begins as one of the four but cannot be
 * carried out; it is answered CHANGE ERROR.  secrets is how many secret
 * lines follow, for a malformed line too, so that none of them is ever
 * taken for a request.  The other members are those the verb has, the rest
 * zero; style is one SESSIOND_CONFIRM_* bit, account 1 for a GIVE of the
 * new password as well.
 */
struct sessiond_confirm_line {
	enum sessiond_confirm_verb verb;
	int malformed;
	unsigned secrets;
	enum sessiond_change change;
	enum sessiond_change_origin origin;
	uint32_t id;
	unsigned style;
	int account;
};

void sessiond_confirm_line_read(const char *text, struct sessiond_confirm_line *line);
int sessiond_confirm_recent(long long now_ms, long long recent_ms);
int sessiond_confirm_wanted(enum sessiond_change_origin origin, long long now_ms, long long recent_ms);
unsigned sessiond_confirm_styles(const char *listed, int has_password);
size_t sessiond_confirm_styles_text(unsigned styles, char *text, size_t size);

#endif
