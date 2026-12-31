/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sessiond's authentication (docs/architecture/security.md, "Login
 * authentication"): every password, PIN and security key attempt, and every
 * change of a PIN or a key, is /usr/sbin/passkey's.  sessiond starts it for
 * the attempt, serves its own loop while passkey works (the answer is a
 * descriptor it polls), keeps the failure counts in memory and delays the
 * answers to wrong ones.
 *
 * auth-policy.c holds the counts' rules (pure, host-tested); auth.c the
 * attempts, the requests of the greeter and the session, and the answers.
 */

#ifndef SESSIOND_AUTH_H
#define SESSIOND_AUTH_H

#include "sessiond.h"

/* The most accounts with counts, the PIN's wrong tries before it is turned off, and the delays. */
#define SESSIOND_COUNTS_MAX		64U
#define SESSIOND_PIN_TRIES		5U
#define SESSIOND_DELAY_SECONDS		2U
#define SESSIOND_DELAY_MAX		16U

/*
 * /usr/sbin/passkey, and how long sessiond lets it run (passkey sets no
 * limit of its own on a password or a PIN; a key's work waits longer, for
 * the touch), then its grace after TERM.
 * The host test sets its own.
 */
#ifndef SESSIOND_PASSKEY
#define SESSIOND_PASSKEY		"/usr/sbin/passkey"
#define SESSIOND_PASSKEY_MS		10000LL
#define SESSIOND_PASSKEY_KEY_MS		35000LL
#define SESSIOND_PASSKEY_GRACE_MS	2000LL
#endif

/* How long the PIN stays away after the chip did not answer or refused everybody (milliseconds). */
#ifndef SESSIOND_CHIP_WAIT_MS
#define SESSIOND_CHIP_WAIT_MS		600000LL
#endif

/* A key's reset: the key plugged in again (30 s) and touched (33 s), with room. */
#ifndef SESSIOND_PASSKEY_RESET_MS
#define SESSIOND_PASSKEY_RESET_MS	75000LL
#endif

/* The fewest milliseconds between two KEYOWNER of the whole sessiond (the screen asks for the last key of a burst). */
#ifndef SESSIOND_KEYOWNER_MS
#define SESSIOND_KEYOWNER_MS		1000LL
#endif

/* The longest request written to passkey (its own bound), and how often a busy exchange is looked at (milliseconds). */
#define SESSIOND_REQUEST_SIZE		4096U
#define SESSIOND_EXCHANGE_TICK_MS	100

/* The styles. */
#define SESSIOND_STYLE_PASSWORD		0
#define SESSIOND_STYLE_PIN		1
#define SESSIOND_STYLE_FIDO2		2
#define SESSIOND_STYLE_RECOVERY		3	/* the recovery code of an account without a password */

/* The requests of the greeter and the session that are about credentials. */
enum sessiond_command {
	SESSIOND_COMMAND_STYLES,
	SESSIOND_COMMAND_AUTH,
	SESSIOND_COMMAND_UNLOCK,
	SESSIOND_COMMAND_ENROLLED,
	SESSIOND_COMMAND_ENROLL,
	SESSIOND_COMMAND_REMOVE,
	SESSIOND_COMMAND_KEYINFO,
	SESSIOND_COMMAND_KEYPIN,
	SESSIOND_COMMAND_KEYRESET,
	SESSIOND_COMMAND_SETOPTIONS,
	SESSIOND_COMMAND_KEYOWNER,
	SESSIOND_COMMAND_SETMETHODS,
	/* What sessiond itself asks (confirm.c), no line's words. */
	SESSIOND_COMMAND_PROVE,
	SESSIOND_COMMAND_SET_PIN,
	SESSIOND_COMMAND_SET_SECURE_PIN,
	SESSIOND_COMMAND_COUNT
};

/* The commands that have a line's words. */
#define SESSIOND_COMMAND_LINES		SESSIOND_COMMAND_PROVE

/*
 * The file that keeps the PIN's wrong tries in a row across restarts (root's
 * alone), and its directory; the host test sets its own.
 */
#ifndef SESSIOND_PIN_TRIES_PATH
#define SESSIOND_PIN_TRIES_DIRECTORY	"/var/db/sessiond"
#define SESSIOND_PIN_TRIES_PATH		"/var/db/sessiond/pin-tries"
#endif

/* The longest text of that file. */
#define SESSIOND_PIN_TRIES_TEXT		2048U

/* What a refused PIN says of the chip. */
enum sessiond_chip {
	SESSIOND_CHIP_JUDGED,	/* the PIN was judged, or nobody knows: it counts */
	SESSIOND_CHIP_BUSY,	/* not judged; another try may work at once */
	SESSIOND_CHIP_AWAY,	/* not judged; the PIN stays away for SESSIOND_CHIP_WAIT_MS */
	SESSIOND_CHIP_LOST	/* not judged; the PIN stays away until a new one is set */
};

/*
 * One account's counts (by user ID; the names no account has share one
 * entry): the failures in a row of every style, and those of the PIN (kept
 * in SESSIOND_PIN_TRIES_PATH too, so that a restart gives no new tries), and
 * when a PIN the chip could not check may be tried again (kept in memory
 * only, so that a restart asks the chip anew).  Whether the account has no
 * password is looked up anew at each request.
 */
struct sessiond_count {
	uid_t uid;
	int used;
	unsigned wrong;
	unsigned pin_wrong;
	/* When a PIN the chip could not check may be tried again (monotonic milliseconds; 0 now, -1 not until a new PIN). */
	long long pin_back_ms;
	/* 1 when the account has *passkey for a password: it signs in with its recovery code, and passkey makes its PIN wait. */
	int no_password;
};

/* Every account's counts, for sessiond's life. */
struct sessiond_policy {
	struct sessiond_count counts[SESSIOND_COUNTS_MAX];
	struct sessiond_count unknown;
};

struct sessiond_count *sessiond_policy_count(struct sessiond_policy *policy, int known, uid_t uid);
char *sessiond_policy_word(char **cursor, char separator);
int sessiond_policy_style(const char *word);
void sessiond_policy_attempt(struct sessiond_count *count, int style);
void sessiond_policy_success(struct sessiond_count *count, int style);
unsigned sessiond_policy_delay(const struct sessiond_count *count);
void sessiond_policy_tries_read(struct sessiond_policy *policy, const char *text);
size_t sessiond_policy_tries_write(const struct sessiond_policy *policy, char *out, size_t size);
const char *sessiond_policy_reason(const char *passkey_reason);
void sessiond_policy_styles(const char *listed, const struct sessiond_count *count, int secure, long long now_ms, char *out, size_t size);
int sessiond_policy_key_counts(const char *passkey_reason);
enum sessiond_chip sessiond_policy_chip(const char *passkey_reason);
void sessiond_policy_forgive(struct sessiond_count *count, int style);
const char *sessiond_policy_pin_refusal(const struct sessiond_count *count, long long now_ms);

/*
 * A request in progress on one socket (the greeter's or the session's):
 * the request waiting for its secret lines, the passkey running for it,
 * and an answer held back by a failure's delay.
 */
struct sessiond_exchange {
	int socket;
	int session;
	const struct sessiond_account *owner;
	/* The request whose lines are still to come. */
	enum sessiond_command command;
	char name[SESSIOND_NAME_MAX];
	char argument[64];
	int style;
	unsigned lines_wanted;
	unsigned lines_have;
	char lines[2][SESSIOND_LINE_MAX];
	/* passkey: its process (its own group), its output, its deadline and when TERM went. */
	pid_t pid;
	int output;
	long long deadline_ms;
	long long term_ms;
	char answer[SESSIOND_LINE_MAX];
	size_t used;
	int done;
	int eof;
	struct sessiond_count *count;
	uid_t uid;
	/* A failure's answer, sent at reply_ms. */
	char held[SESSIOND_LINE_MAX];
	long long reply_ms;
	/* A key's reset whose password passkey-fido2 found right (status verified). */
	int verified;
	/* 1 when the person typed a secret that is not empty for this sign-in or unlock. */
	int typed;
	/* A login that passkey granted (the greeter's): the account, in the greeter's login. */
	int logged_in;
	struct sessiond_account *login;
	/* 1 for an exchange that answers its owner and not the socket; told is its answer, until it is taken. */
	int asked;
	char told[SESSIOND_LINE_MAX];
	/* How long passkey may take for this request, 0 for the request's own time. */
	long long timeout_ms;
};

void sessiond_exchange_init(struct sessiond_exchange *exchange, int socket, const struct sessiond_account *owner, struct sessiond_account *login);
int sessiond_exchange_line(struct sessiond_exchange *exchange, char *line);
void sessiond_exchange_tick(struct sessiond_exchange *exchange);
int sessiond_exchange_fd(const struct sessiond_exchange *exchange);
int sessiond_exchange_busy(const struct sessiond_exchange *exchange);
void sessiond_exchange_stop(struct sessiond_exchange *exchange);

/*
 * For an exchange of sessiond's own (confirm.c): starts a request, takes its
 * answer once, whether a PIN may be tried now, and stops passkey.
 */
int sessiond_exchange_ask(struct sessiond_exchange *exchange, enum sessiond_command command, int style, char *first, char *second, long long timeout_ms);
int sessiond_exchange_told(struct sessiond_exchange *exchange, char *answer, size_t size);
int sessiond_exchange_pin_allowed(struct sessiond_exchange *exchange);
void sessiond_exchange_cancel(struct sessiond_exchange *exchange);

/*
 * When the person last signed in or unlocked the screen by typing a secret
 * (the monotonic milliseconds, for sessiond's life; 0 for never, and for
 * another account than uid): a change asked for just after is not confirmed
 * again (confirm-rules.h).  An automatic login, a security key alone and a
 * screen that opens without a secret do not count.  It is forgotten when the
 * screen locks, the machine sleeps or the session ends.
 */
long long sessiond_recent(uid_t uid);
void sessiond_recent_forget(void);

/* Tells 0 for an account whose password is *passkey, 1 for every other, also one whose shadow line cannot be read. */
int sessiond_account_password(const char *name);

#endif
