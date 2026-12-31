/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sessiond's authentication requests (auth.h).
 *
 * The greeter's (docs/architecture/keiland.md):
 *   STYLES name                     STYLES password[ pin][ fido2], or
 *                                   STYLES recovery[ pin][ fido2] for an
 *                                   account without a password
 *   AUTH name style, then the secret's line (the recovery code's for
 *                                   "recovery")
 *                                   TOUCH..., then OK, or FAIL reason after the delay
 *   KEYOWNER                        KEYOWNER user=NAME key-pin=0|1 key-touch=0|1 card=0|1,
 *                                   or KEYOWNER REASON (none, many-owners, no-key,
 *                                   many-keys, ...): whose the key there is
 *   CANCEL                          stops a security key attempt (FAIL timeout)
 * The session's:
 *   STYLES                          the session user's
 *   UNLOCK style, then the secret's line
 *   ENROLLED                        ENROLLED pin=0|1|3 fido2=N (3 is a Secure PIN)
 *   ENROLL pin, then the password's and the PIN's lines
 *   ENROLL fido2 label, then the password's and the key PIN's lines
 *   REMOVE pin, then the password's line
 *   REMOVE fido2 id, then the password's line
 *   KEYINFO                         KEYINFO count=N [name=HEX pin=0|1 retries=N min=N]
 *   KEYPIN set, then the new key PIN's line
 *   KEYPIN change, then the key PIN's and the new one's lines
 *   SETOPTIONS PIN TOUCH, then the password's line: the key's PIN and touch
 *                                   for signing in (each 0 or 1)
 *   KEYRESET, then the password's line
 *                                   REPLUG while the key is to be plugged in again,
 *                                   TOUCH..., then OK removed=N or FAIL reason
 *   KEYOWNER                        as the greeter's, the session user's keys only
 *   SETMETHODS METHODS, then the password's line: the methods the login
 *                                   and locked screens take ("password,pin,fido2"
 *                                   or part of it)
 *   CANCEL
 * (the keys' own requests: KEYINFO and KEYPIN are
 * not attempts of the account and touch no count; KEYRESET counts as a
 * password attempt until passkey-fido2 says the password was right, which
 * clears the counts as a password does, and its later failures are told
 * at once.  ENROLL, REMOVE and the keys' requests are told passkey's own
 * reason word; AUTH and UNLOCK the greeter's words.  KEYOWNER is no
 * attempt either: it touches no count, has no delay and is not logged as
 * a failure; sessiond answers at most one a second, the others ERROR busy.)
 * A request that comes while another is answered is ERROR busy.  The lines
 * after a request are always its secrets, never requests.  Every secret is
 * written to passkey's standard input and erased.
 *
 * A change of the PIN that sessiond keeps (confirm.c) has an exchange of its
 * own, which answers confirm.c and no socket: it asks STYLES as above, and
 * two requests no line of a socket can name, PROVE (check who is there, as
 * an unlock does, without unlocking anything or counting as a sign-in),
 * SETPIN (passkey's set-pin) and SETSECUREPIN (passkey's enroll-tpm), after
 * sessiond confirmed the person.
 */

#include "auth.h"
#include "../../base/common/account.h"

#include <errno.h>
#include <fcntl.h>
#include <shadow.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The most of passkey's answer after its user ID that is passed on (styles=, pin= fido2= key=..., id=); ENROLLED's line must hold it. */
#define AUTH_EXTRA_MAX		480U

/* The longest reason word passkey answers. */
#define AUTH_REASON_MAX		32U

/* The room for an account's shadow line. */
#define AUTH_SHADOW_SIZE	4096U

/* The descriptors a passkey child closes (all but its pipes). */
#define AUTH_DESCRIPTORS_MAX	256

/* The exit of a child that could not start passkey (passkey itself exits 0, 1 or 2). */
#define AUTH_EXEC_FAILED	127

/* The words of the requests, by enum sessiond_command. */
static const char *const auth_commands[SESSIOND_COMMAND_COUNT] = {
	"STYLES",
	"AUTH",
	"UNLOCK",
	"ENROLLED",
	"ENROLL",
	"REMOVE",
	"KEYINFO",
	"KEYPIN",
	"KEYRESET",
	"SETOPTIONS",
	"KEYOWNER",
	"SETMETHODS",
	"PROVE",
	"SETPIN",
	"SETSECUREPIN",
};

/* The words of the styles, by SESSIOND_STYLE_*. */
static const char *const auth_styles[] = {
	"password",
	"pin",
	"fido2",
	"recovery",
};

/*
 * The counts, for sessiond's life; the PIN's wrong tries are read from
 * their file once, before the first request that needs them.
 */
static struct sessiond_policy auth_policy;
static int auth_tries_loaded;

/* When sessiond last started a KEYOWNER (the monotonic milliseconds; 0 before the first), for its once a second. */
static long long auth_owner_ms;

/*
 * When a person last signed in or unlocked the screen by typing a secret
 * (the monotonic milliseconds; 0 for never, or once forgotten), and whose
 * account it was.  Memory only; a change asked for just after is not
 * confirmed again.
 */
static long long auth_recent_ms;
static uid_t auth_recent_uid;

static int auth_command_find(const char *line);
static int auth_parse(struct sessiond_exchange *exchange, const char *line);
static void auth_begin(struct sessiond_exchange *exchange);
static void auth_count_take(struct sessiond_exchange *exchange);
static int auth_request(struct sessiond_exchange *exchange, char *request, size_t size);
static int auth_start(struct sessiond_exchange *exchange, const char *request, size_t length, long long timeout_ms);
static void auth_read(struct sessiond_exchange *exchange);
static void auth_kill(struct sessiond_exchange *exchange, int signal_number);
static void auth_finish(struct sessiond_exchange *exchange, int status);
static void auth_listing(struct sessiond_exchange *exchange, int ok, const char *extra);
static void auth_granted(struct sessiond_exchange *exchange, unsigned answer_uid, const char *extra);
static void auth_recent_keep(const struct sessiond_exchange *exchange, uid_t uid);
static void auth_refused(struct sessiond_exchange *exchange, const char *reason);
static void auth_chip_unjudged(struct sessiond_exchange *exchange, enum sessiond_chip chip);
static void auth_forgive(struct sessiond_exchange *exchange);
static void auth_key_answer(struct sessiond_exchange *exchange, int ok, const char *reason, const char *extra);
static void auth_owner_answer(struct sessiond_exchange *exchange, int ok, unsigned answer_uid, const char *reason, const char *extra);
static int auth_status(struct sessiond_exchange *exchange, const char *line);
static void auth_reply(struct sessiond_exchange *exchange, const char *line);
static int auth_lookup(const char *name, uid_t *uid);
static void auth_wipe(void *memory, size_t size);
static void auth_tries_load(void);
static void auth_tries_keep(const struct sessiond_exchange *exchange, unsigned before);

/*
 * Starts the exchange of one socket: a session's, whose user owner is, or
 * (owner NULL) the greeter's, whose granted login is written to login.
 */
void
sessiond_exchange_init(
	struct sessiond_exchange *exchange,
	int socket,
	const struct sessiond_account *owner,
	struct sessiond_account *login)
{
	memset(exchange, 0, sizeof(*exchange));
	exchange->socket = socket;
	exchange->owner = owner;
	exchange->session = 0;
	if (owner != NULL)
		exchange->session = 1;
	exchange->login = login;
	exchange->output = -1;
}

/* Tells whether a request is being answered (passkey runs, or an answer is held back). */
int
sessiond_exchange_busy(
	const struct sessiond_exchange *exchange)
{
	/* passkey runs. */
	if (exchange->pid > 0)
		return 1;

	/* A failure's answer waits out its delay. */
	if (exchange->held[0] != '\0')
		return 1;

	/* Nothing is under way. */
	return 0;
}

/* Gives passkey's output to poll, or -1 (none, or it has ended). */
int
sessiond_exchange_fd(
	const struct sessiond_exchange *exchange)
{
	/* Only a running passkey's output that is still open. */
	if (exchange->pid <= 0)
		return -1;
	if (exchange->eof)
		return -1;

	/* The descriptor to poll. */
	return exchange->output;
}

/*
 * Takes one line of the socket.  Returns 1 when it was the exchange's (a
 * request of its own, or a secret's line, which is erased), 0 when it is
 * another request (the line is left as it was).
 */
int
sessiond_exchange_line(
	struct sessiond_exchange *exchange,
	char *line)
{
	long long now;
	size_t length;
	int command;
	int match;
	int error;
	int busy;

	/* A secret's line of the request waiting for it: kept for passkey, erased from the line. */
	if (exchange->lines_wanted > exchange->lines_have) {
		length = strlen(line);
		snprintf(exchange->lines[exchange->lines_have], sizeof(exchange->lines[0]), "%s", line);
		auth_wipe(line, length);
		exchange->lines_have++;

		/* The last of its lines starts the request. */
		if (exchange->lines_have == exchange->lines_wanted)
			auth_begin(exchange);
		return 1;
	}

	/* CANCEL stops passkey (its answer is FAIL timeout); without one it does nothing. */
	match = strcmp(line, "CANCEL");
	if (match == 0) {
		sessiond_exchange_cancel(exchange);
		return 1;
	}

	/* A request that is not about credentials is the caller's. */
	command = auth_command_find(line);
	if (command < 0)
		return 0;

	/* One at a time. */
	busy = sessiond_exchange_busy(exchange);
	if (busy) {
		auth_reply(exchange, "ERROR busy");
		return 1;
	}

	/* A key's owner is asked at most once a second of the whole sessiond (R10). */
	if (command == SESSIOND_COMMAND_KEYOWNER) {
		now = sessiond_milliseconds();
		if (auth_owner_ms != 0 && now - auth_owner_ms < SESSIOND_KEYOWNER_MS) {
			auth_reply(exchange, "ERROR busy");
			return 1;
		}

		/* This one starts the next second. */
		auth_owner_ms = now;
	}

	/* The request's words; a malformed one is answered ERROR. */
	error = auth_parse(exchange, line);
	if (error != 0) {
		auth_reply(exchange, "ERROR");
		return 1;
	}

	/* A request without secret lines starts at once. */
	if (exchange->lines_wanted == 0U)
		auth_begin(exchange);
	return 1;
}

/*
 * Moves the exchange on: passkey's output read, its deadline kept (TERM,
 * then KILL), its answer handled, a held answer sent when its delay is
 * over.  Called every pass of the loop that serves the socket.
 */
void
sessiond_exchange_tick(
	struct sessiond_exchange *exchange)
{
	long long now;
	pid_t waited;
	int status;

	/* A held answer whose delay is over. */
	now = sessiond_milliseconds();
	if (exchange->pid <= 0 && exchange->held[0] != '\0' && now >= exchange->reply_ms) {
		auth_reply(exchange, exchange->held);
		exchange->held[0] = '\0';
	}

	/* Nothing more without a passkey running. */
	if (exchange->pid <= 0)
		return;

	/* What passkey wrote. */
	auth_read(exchange);

	/* The deadline: TERM, then KILL after the grace. */
	if (exchange->term_ms == 0 && now >= exchange->deadline_ms)
		auth_kill(exchange, SIGTERM);
	if (exchange->term_ms != 0 && now >= exchange->term_ms + SESSIOND_PASSKEY_GRACE_MS)
		(void)kill(-exchange->pid, SIGKILL);

	/* passkey's end, with what it wrote last. */
	waited = waitpid(exchange->pid, &status, WNOHANG);
	if (waited != exchange->pid)
		return;
	auth_read(exchange);

	/* Its answer, or none (it was killed, could not start, or died before it answered). */
	auth_finish(exchange, status);
}

/* Ends what runs (sessiond stops, or the socket went): passkey is killed and reaped. */
void
sessiond_exchange_stop(
	struct sessiond_exchange *exchange)
{
	int status;

	/* passkey's group goes. */
	if (exchange->pid > 0) {
		(void)kill(-exchange->pid, SIGKILL);
		(void)waitpid(exchange->pid, &status, 0);
		exchange->pid = 0;
	}

	/* Its output is closed. */
	if (exchange->output >= 0)
		(void)close(exchange->output);
	exchange->output = -1;

	/* No secret, request or answer is left. */
	auth_wipe(exchange->lines, sizeof(exchange->lines));
	auth_wipe(exchange->answer, sizeof(exchange->answer));
	auth_wipe(exchange->told, sizeof(exchange->told));
	exchange->held[0] = '\0';
	exchange->lines_wanted = 0U;
	exchange->lines_have = 0U;
}

/*
 * Starts a request of sessiond's own: command in style, with its secrets
 * first and second (NULL for none), for the owner of the exchange's
 * account, passkey given timeout_ms (0 for the request's own time).  Both
 * secrets are taken and erased.  Returns 0 once it started or its answer is
 * there (sessiond_exchange_told), or EBUSY while another is under way.
 */
int
sessiond_exchange_ask(
	struct sessiond_exchange *exchange,
	enum sessiond_command command,
	int style,
	char *first,
	char *second,
	long long timeout_ms)
{
	const char *lines[2];
	char *given[2];
	unsigned index;
	int busy;

	/* One at a time, and the answer before it taken. */
	given[0] = first;
	given[1] = second;
	busy = sessiond_exchange_busy(exchange);
	if (busy || exchange->lines_wanted > exchange->lines_have || exchange->told[0] != '\0') {
		for (index = 0U; index < 2U; index++) {
			if (given[index] != NULL)
				auth_wipe(given[index], strlen(given[index]));
		}
		return EBUSY;
	}

	/* The request, with its secrets moved from the caller's buffers. */
	for (index = 0U; index < 2U; index++) {
		lines[index] = given[index];
		if (lines[index] == NULL)
			lines[index] = "";
		snprintf(exchange->lines[index], sizeof(exchange->lines[0]), "%s", lines[index]);
		if (given[index] != NULL)
			auth_wipe(given[index], strlen(given[index]));
	}

	/* The account is the exchange's owner. */
	memset(exchange->name, 0, sizeof(exchange->name));
	memset(exchange->argument, 0, sizeof(exchange->argument));
	if (exchange->owner != NULL)
		snprintf(exchange->name, sizeof(exchange->name), "%s", exchange->owner->passwd.pw_name);
	exchange->command = command;
	exchange->style = style;
	exchange->timeout_ms = timeout_ms;
	exchange->verified = 0;
	exchange->lines_wanted = 0U;
	exchange->lines_have = 0U;

	/* Succeeded: passkey runs, or the answer says why not. */
	auth_begin(exchange);
	return 0;
}

/* Takes the answer of an exchange of sessiond's own, once.  Returns 1 when there was one. */
int
sessiond_exchange_told(
	struct sessiond_exchange *exchange,
	char *answer,
	size_t size)
{
	/* None waits. */
	if (exchange->told[0] == '\0')
		return 0;

	/* It is taken. */
	snprintf(answer, size, "%s", exchange->told);
	auth_wipe(exchange->told, sizeof(exchange->told));
	return 1;
}

/* Tells whether the PIN of the exchange's owner may be tried now. */
int
sessiond_exchange_pin_allowed(
	struct sessiond_exchange *exchange)
{
	struct sessiond_count *count;
	const char *refusal;
	long long now;

	/* Only an account's own. */
	if (exchange->owner == NULL)
		return 0;

	/* Its counts, with the tries kept across restarts. */
	auth_tries_load();
	count = sessiond_policy_count(&auth_policy, 1, exchange->owner->passwd.pw_uid);
	now = sessiond_milliseconds();
	refusal = sessiond_policy_pin_refusal(count, now);
	if (refusal != NULL)
		return 0;

	/* Succeeded: it may be tried. */
	return 1;
}

/* Stops the passkey under way with TERM, once; its answer comes through the tick as ever. */
void
sessiond_exchange_cancel(
	struct sessiond_exchange *exchange)
{
	/* Only a running passkey not told to stop yet. */
	if (exchange->pid > 0 && exchange->term_ms == 0)
		auth_kill(exchange, SIGTERM);
}

/*
 * Gives when the account's person last signed in or unlocked the screen by
 * typing a secret (monotonic milliseconds), or 0.
 */
long long
sessiond_recent(
	uid_t uid)
{
	/* Nobody has, or it was forgotten. */
	if (auth_recent_ms == 0LL)
		return 0LL;

	/* It was another account's. */
	if (uid != auth_recent_uid)
		return 0LL;

	/* When it was. */
	return auth_recent_ms;
}

/*
 * Forgets when the person last signed in or unlocked the screen.
 */
void
sessiond_recent_forget(
	void)
{
	/* Nothing is recent until a secret is typed again. */
	auth_recent_ms = 0LL;
	auth_recent_uid = (uid_t)-1;
}

/*
 * Tells whether an account has a password: every account but one whose
 * shadow field is just *passkey.  One that cannot be read is taken to have
 * one, so that no password is asked for that is not needed.
 */
int
sessiond_account_password(
	const char *name)
{
	struct spwd shadow;
	struct spwd *found;
	char buffer[AUTH_SHADOW_SIZE];
	enum account_kind kind;
	int password;
	int error;

	/* The account's shadow line. */
	found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL)
		return 1;

	/* Its password field. */
	kind = account_password_kind(shadow.sp_pwdp, strlen(shadow.sp_pwdp));
	password = 1;
	if (kind == ACCOUNT_KIND_PASSKEY)
		password = 0;
	auth_wipe(buffer, sizeof(buffer));

	/* Succeeded: whether there is one. */
	return password;
}

/* Gives the enum sessiond_command of a line's first word, or -1. */
static int
auth_command_find(
	const char *line)
{
	size_t length;
	int command;
	int match;

	/* The first word's length. */
	length = strcspn(line, " ");

	/* The request whose word it is, among those a line names. */
	for (command = 0; command < SESSIOND_COMMAND_LINES; command++) {
		match = strncmp(line, auth_commands[command], length);
		if (match == 0 && auth_commands[command][length] == '\0')
			return command;
	}

	/* Not a request about credentials. */
	return -1;
}

/*
 * Reads a request's words into the exchange: its command, the account it
 * is about (the greeter names it; a session's is always its own user), its
 * style and argument, and how many secret lines follow.  Returns 0, or -1
 * for a malformed request or one the socket may not ask.
 */
static int
auth_parse(
	struct sessiond_exchange *exchange,
	const char *line)
{
	char split[SESSIOND_LINE_MAX];
	char *word[4];
	char *cursor;
	const char *argument;
	size_t length;
	unsigned count;
	int command;
	int match;
	int set;
	int greeter_only;
	int session_only;
	int style;

	/* The words, at most four (a label's spaces are taken again below). */
	snprintf(split, sizeof(split), "%s", line);
	memset(word, 0, sizeof(word));
	cursor = split;
	count = 0U;
	word[0] = sessiond_policy_word(&cursor, ' ');
	while (word[count] != NULL && count < 3U) {
		count++;
		word[count] = sessiond_policy_word(&cursor, ' ');
	}

	/* The command. */
	command = auth_command_find(line);
	if (command < 0)
		return -1;
	memset(exchange->name, 0, sizeof(exchange->name));
	memset(exchange->argument, 0, sizeof(exchange->argument));
	exchange->command = (enum sessiond_command)command;
	exchange->style = SESSIOND_STYLE_PASSWORD;
	exchange->lines_wanted = 0U;
	exchange->lines_have = 0U;

	/* The greeter may only ask STYLES, AUTH and KEYOWNER; a session anything but AUTH. */
	greeter_only = 0;
	if (command == SESSIOND_COMMAND_AUTH)
		greeter_only = 1;
	session_only = 1;
	if (command == SESSIOND_COMMAND_STYLES || command == SESSIOND_COMMAND_AUTH || command == SESSIOND_COMMAND_KEYOWNER)
		session_only = 0;
	if (exchange->session && greeter_only)
		return -1;
	if (!exchange->session && session_only)
		return -1;

	/*
	 * KEYOWNER takes nothing more: the greeter's looks for every account
	 * ("-"), a session's for its user's alone.
	 */
	if (command == SESSIOND_COMMAND_KEYOWNER) {
		exchange->style = SESSIOND_STYLE_FIDO2;
		exchange->verified = 0;
		snprintf(exchange->name, sizeof(exchange->name), "-");
		if (exchange->session && exchange->owner != NULL)
			snprintf(exchange->name, sizeof(exchange->name), "%s", exchange->owner->passwd.pw_name);
		return 0;
	}

	/* The greeter names the account in its second word; the session's is its user. */
	if (!exchange->session) {
		if (count < 2U)
			return -1;
		length = strlen(word[1]);
		if (length >= sizeof(exchange->name))
			return -1;
		memcpy(exchange->name, word[1], length + 1U);
		word[1] = word[2];
		word[2] = word[3];
		count--;
	} else if (exchange->owner != NULL) {
		snprintf(exchange->name, sizeof(exchange->name), "%s", exchange->owner->passwd.pw_name);
	}

	/* STYLES, ENROLLED and KEYINFO take nothing more. */
	exchange->verified = 0;
	if (command == SESSIOND_COMMAND_STYLES || command == SESSIOND_COMMAND_ENROLLED)
		return 0;
	if (command == SESSIOND_COMMAND_KEYINFO) {
		exchange->style = SESSIOND_STYLE_FIDO2;
		return 0;
	}

	/* KEYRESET takes the password's line. */
	if (command == SESSIOND_COMMAND_KEYRESET) {
		exchange->style = SESSIOND_STYLE_FIDO2;
		exchange->lines_wanted = 1U;
		return 0;
	}

	/* SETOPTIONS takes the key's PIN and touch (0 or 1 each), then the password's line. */
	if (command == SESSIOND_COMMAND_SETOPTIONS) {
		if (count < 3U)
			return -1;
		match = strcmp(word[1], "0") == 0 || strcmp(word[1], "1") == 0;
		set = strcmp(word[2], "0") == 0 || strcmp(word[2], "1") == 0;
		if (!match || !set)
			return -1;
		snprintf(exchange->argument, sizeof(exchange->argument), "%s\n%s", word[1], word[2]);
		exchange->lines_wanted = 1U;
		return 0;
	}

	/* SETMETHODS takes the methods (passkey checks their words), then the password's line. */
	if (command == SESSIOND_COMMAND_SETMETHODS) {
		if (count < 2U)
			return -1;
		length = strlen(word[1]);
		if (length >= sizeof(exchange->argument))
			return -1;
		memcpy(exchange->argument, word[1], length + 1U);
		exchange->lines_wanted = 1U;
		return 0;
	}

	/* KEYPIN set takes the new key PIN's line, KEYPIN change the key PIN's and the new one's. */
	if (command == SESSIOND_COMMAND_KEYPIN) {
		if (count < 2U)
			return -1;
		exchange->style = SESSIOND_STYLE_FIDO2;
		exchange->lines_wanted = 1U;
		match = strcmp(word[1], "change");
		if (match == 0)
			exchange->lines_wanted = 2U;
		set = strcmp(word[1], "set");
		if (match != 0 && set != 0)
			return -1;
		snprintf(exchange->argument, sizeof(exchange->argument), "%s", word[1]);
		return 0;
	}

	/* The others name a style, and AUTH and UNLOCK take its secret. */
	if (count < 2U)
		return -1;
	style = sessiond_policy_style(word[1]);
	if (style < 0)
		return -1;
	exchange->style = style;
	if (command == SESSIOND_COMMAND_AUTH || command == SESSIOND_COMMAND_UNLOCK) {
		exchange->lines_wanted = 1U;
		return 0;
	}

	/* ENROLL and REMOVE are about the PIN or a key, not the password or the recovery code. */
	if (style == SESSIOND_STYLE_PASSWORD || style == SESSIOND_STYLE_RECOVERY)
		return -1;

	/*
	 * A key's: a label (which may have spaces: the rest of the line) to
	 * enroll, an ID (one word) to remove.  A longer one is refused.
	 */
	argument = NULL;
	if (style == SESSIOND_STYLE_FIDO2 && count >= 3U) {
		argument = word[2];
		if (command == SESSIOND_COMMAND_ENROLL)
			argument = line + (word[2] - split);
	}

	/* A key's request needs its label or ID, which is kept. */
	if (style == SESSIOND_STYLE_FIDO2 && argument == NULL)
		return -1;
	if (argument != NULL) {
		length = strlen(argument);
		if (length >= sizeof(exchange->argument))
			return -1;
		memcpy(exchange->argument, argument, length + 1U);
	}

	/* ENROLL takes the password and the new secret, REMOVE the password. */
	exchange->lines_wanted = 1U;
	if (command == SESSIOND_COMMAND_ENROLL)
		exchange->lines_wanted = 2U;

	/* Succeeded: the request is read. */
	return 0;
}

/* The request has all its lines: the counts' rules, then passkey. */
static void
auth_begin(
	struct sessiond_exchange *exchange)
{
	char request[SESSIOND_REQUEST_SIZE];
	char reply[SESSIOND_LINE_MAX];
	const char *refusal;
	long long timeout;
	long long now;
	unsigned tries;
	int missing;
	int length;
	int error;

	/*
	 * Without passkey nothing can be checked: refused at once and logged,
	 * not counted (the system's fault, not a guess).  STYLES and ENROLLED
	 * answer as when passkey gave no answer.
	 */
	missing = access(SESSIOND_PASSKEY, X_OK);
	if (missing != 0) {
		sessiond_log("SESSIOND passkey missing path=%s errno=%d", SESSIOND_PASSKEY, errno);
		auth_wipe(exchange->lines, sizeof(exchange->lines));
		exchange->lines_wanted = 0U;
		exchange->lines_have = 0U;
		if (exchange->command == SESSIOND_COMMAND_STYLES || exchange->command == SESSIOND_COMMAND_ENROLLED) {
			auth_count_take(exchange);
			auth_listing(exchange, 0, "");
			return;
		}

		/* The others fail. */
		auth_reply(exchange, "FAIL internal");
		return;
	}

	/* A key's owner is no attempt: no count is looked at, and passkey runs as for KEYINFO. */
	if (exchange->command == SESSIOND_COMMAND_KEYOWNER) {
		exchange->uid = (uid_t)-1;
		exchange->count = NULL;
		length = auth_request(exchange, request, sizeof(request));
		if (length < 0) {
			auth_reply(exchange, "FAIL internal");
			return;
		}

		/* passkey runs. */
		error = auth_start(exchange, request, (size_t)length, SESSIOND_PASSKEY_MS);
		if (error != 0) {
			sessiond_log("SESSIOND passkey start errno=%d", error);
			auth_reply(exchange, "FAIL internal");
		}

		/* Its answer comes through the exchange's tick. */
		return;
	}

	/* The account's counts. */
	auth_count_take(exchange);
	tries = exchange->count->pin_wrong;

	/* The PIN is tried only while it is offered; that is no attempt. */
	refusal = NULL;
	if (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	    exchange->command == SESSIOND_COMMAND_PROVE) {
		if (exchange->style == SESSIOND_STYLE_PIN) {
			now = sessiond_milliseconds();
			refusal = sessiond_policy_pin_refusal(exchange->count, now);
		}
	}

	/* A PIN that is not offered is refused at once. */
	if (refusal != NULL) {
		auth_wipe(exchange->lines, sizeof(exchange->lines));
		exchange->lines_wanted = 0U;
		exchange->lines_have = 0U;
		snprintf(reply, sizeof(reply), "FAIL %s", refusal);
		auth_reply(exchange, reply);
		return;
	}

	/*
	 * An attempt counts before passkey runs: a login, an unlock or a
	 * confirmation in its style, a change by its password.  A change
	 * sessiond already confirmed (SETPIN, SETSECUREPIN) is not one.
	 */
	if ((exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	     exchange->command == SESSIOND_COMMAND_PROVE) &&
	    exchange->style != SESSIOND_STYLE_FIDO2) {
		sessiond_policy_attempt(exchange->count, exchange->style);
	} else if (exchange->command == SESSIOND_COMMAND_ENROLL || exchange->command == SESSIOND_COMMAND_REMOVE ||
		   exchange->command == SESSIOND_COMMAND_KEYRESET || exchange->command == SESSIOND_COMMAND_SETOPTIONS ||
		   exchange->command == SESSIOND_COMMAND_SETMETHODS) {
		sessiond_policy_attempt(exchange->count, SESSIOND_STYLE_PASSWORD);
	}

	/* A sign-in or an unlock with a secret the person typed; a security key's line is empty without its PIN. */
	exchange->typed = 0;
	if (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK) {
		if (exchange->lines[0][0] != '\0')
			exchange->typed = 1;
	}

	/* A PIN's try is in the file before passkey runs, so that a restart in the middle counts it too. */
	auth_tries_keep(exchange, tries);

	/* passkey's request; the secrets are in it only. */
	length = auth_request(exchange, request, sizeof(request));
	auth_wipe(exchange->lines, sizeof(exchange->lines));
	exchange->lines_wanted = 0U;
	exchange->lines_have = 0U;
	if (length < 0) {
		auth_wipe(request, sizeof(request));
		auth_reply(exchange, "FAIL internal");
		return;
	}

	/* passkey runs (a key's touch is waited for longer, a reset's plugging in again and touch longer still; what a key is, not). */
	timeout = SESSIOND_PASSKEY_MS;
	if (exchange->style == SESSIOND_STYLE_FIDO2)
		timeout = SESSIOND_PASSKEY_KEY_MS;
	if (exchange->command == SESSIOND_COMMAND_KEYINFO)
		timeout = SESSIOND_PASSKEY_MS;
	if (exchange->command == SESSIOND_COMMAND_KEYRESET)
		timeout = SESSIOND_PASSKEY_RESET_MS;
	if (exchange->timeout_ms != 0)
		timeout = exchange->timeout_ms;
	error = auth_start(exchange, request, (size_t)length, timeout);
	auth_wipe(request, sizeof(request));
	if (error != 0) {
		sessiond_log("SESSIOND passkey start errno=%d", error);
		auth_reply(exchange, "FAIL internal");
	}
}

/*
 * Finds the account's counts (the names of no account share one) and whether
 * it has a password, asked anew each time, since it may be given or taken
 * away while sessiond runs.
 */
static void
auth_count_take(
	struct sessiond_exchange *exchange)
{
	uid_t uid;
	int known;
	int password;

	/* The account of the name. */
	uid = (uid_t)-1;
	known = auth_lookup(exchange->name, &uid);
	exchange->uid = uid;

	/* Its counts, with the PIN's tries kept across restarts. */
	auth_tries_load();
	exchange->count = sessiond_policy_count(&auth_policy, known, uid);

	/* A name of no account is taken to have a password, as any account is. */
	password = 1;
	if (known)
		password = sessiond_account_password(exchange->name);
	exchange->count->no_password = 0;
	if (!password)
		exchange->count->no_password = 1;
}

/*
 * Writes passkey's request for the exchange (docs/architecture/security.md,
 * "The request"): one field per line.  Returns its length, or -1 when it
 * does not fit.
 */
static int
auth_request(
	struct sessiond_exchange *exchange,
	char *request,
	size_t size)
{
	const char *context;
	const char *style;
	int length;

	/* Each request's fields. */
	style = auth_styles[exchange->style];
	length = -1;
	switch (exchange->command) {
	case SESSIOND_COMMAND_STYLES:
		length = snprintf(request, size, "styles\n%s\n", exchange->name);
		break;
	case SESSIOND_COMMAND_ENROLLED:
		length = snprintf(request, size, "enrolled\n%s\n", exchange->name);
		break;
	case SESSIOND_COMMAND_AUTH:
	case SESSIOND_COMMAND_UNLOCK:
		/* A key's: the login or the unlock, as the account's options ask. */
		if (exchange->style == SESSIOND_STYLE_FIDO2) {
			context = "login";
			if (exchange->command == SESSIOND_COMMAND_UNLOCK)
				context = "unlock";
			length = snprintf(request, size, "auth-fido2\n%s\n%s\n%s\n", exchange->name, context, exchange->lines[0]);
			break;
		}

		/* A password's or a PIN's. */
		length = snprintf(request, size, "auth\n%s\n%s\n%s\n", exchange->name, style, exchange->lines[0]);
		break;
	case SESSIOND_COMMAND_SETOPTIONS:
		length = snprintf(request, size, "set-options\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->argument);
		break;
	case SESSIOND_COMMAND_ENROLL:
		if (exchange->style == SESSIOND_STYLE_PIN) {
			length = snprintf(request, size, "enroll-pin\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->lines[1]);
		} else {
			length = snprintf(
				request,
				size,
				"enroll-fido2\n%s\n%s\n%s\n%s\n",
				exchange->name,
				exchange->lines[0],
				exchange->argument,
				exchange->lines[1]);
		}

		/* The enrollment's request is written. */
		break;
	case SESSIOND_COMMAND_REMOVE:
		if (exchange->style == SESSIOND_STYLE_PIN) {
			length = snprintf(request, size, "remove-pin\n%s\n%s\n", exchange->name, exchange->lines[0]);
		} else {
			length = snprintf(request, size, "remove-fido2\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->argument);
		}

		/* The removal's request is written. */
		break;
	case SESSIOND_COMMAND_KEYINFO:
		length = snprintf(request, size, "key-info\n%s\n", exchange->name);
		break;
	case SESSIOND_COMMAND_KEYPIN:
		if (exchange->lines_wanted == 2U) {
			length = snprintf(request, size, "key-change-pin\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->lines[1]);
		} else {
			length = snprintf(request, size, "key-set-pin\n%s\n%s\n", exchange->name, exchange->lines[0]);
		}

		/* The key PIN's request is written. */
		break;
	case SESSIOND_COMMAND_KEYRESET:
		length = snprintf(request, size, "key-reset\n%s\n%s\n", exchange->name, exchange->lines[0]);
		break;
	case SESSIOND_COMMAND_KEYOWNER:
		length = snprintf(request, size, "key-owner\n%s\n", exchange->name);
		break;
	case SESSIOND_COMMAND_SETMETHODS:
		length = snprintf(request, size, "set-methods\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->argument);
		break;
	case SESSIOND_COMMAND_PROVE:
		length = snprintf(request, size, "auth\n%s\n%s\n%s\n", exchange->name, style, exchange->lines[0]);
		break;
	case SESSIOND_COMMAND_SET_PIN:
		/* The new PIN, then the new password, which is empty when it does not change. */
		length = snprintf(request, size, "set-pin\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->lines[1]);
		break;
	case SESSIOND_COMMAND_SET_SECURE_PIN:
		/* The new PIN, then whether the person was told that the chip is not the one of before (same or changed). */
		length = snprintf(request, size, "enroll-tpm\n%s\n%s\n%s\n", exchange->name, exchange->lines[0], exchange->lines[1]);
		break;
	case SESSIOND_COMMAND_COUNT:
		break;
	}

	/* A request that did not fit is none. */
	if (length < 0 || (size_t)length >= size)
		return -1;

	/* Succeeded: the request's length. */
	return length;
}

/* Starts passkey in a process group of its own, the request on its input, its output to poll. */
static int
auth_start(
	struct sessiond_exchange *exchange,
	const char *request,
	size_t length,
	long long timeout_ms)
{
	char *argv[2];
	char *environment[1];
	int input[2];
	int output[2];
	int descriptor;
	int error;
	pid_t child;

	/* The request's pipe. */
	error = pipe(input);
	if (error != 0)
		return errno;

	/* The answer's pipe. */
	error = pipe(output);
	if (error != 0) {
		error = errno;
		(void)close(input[0]);
		(void)close(input[1]);
		return error;
	}

	/* The child. */
	child = fork();
	if (child < 0) {
		error = errno;
		(void)close(input[0]);
		(void)close(input[1]);
		(void)close(output[0]);
		(void)close(output[1]);
		return error;
	}

	/* passkey: its own group, the pipes as 0 and 1, /dev/null as 2, nothing else open, no environment. */
	if (child == 0) {
		(void)setpgid(0, 0);
		(void)dup2(input[0], 0);
		(void)dup2(output[1], 1);
		for (descriptor = 2; descriptor < AUTH_DESCRIPTORS_MAX; descriptor++)
			(void)close(descriptor);
		descriptor = open("/dev/null", O_WRONLY);
		if (descriptor >= 0 && descriptor != 2) {
			(void)dup2(descriptor, 2);
			(void)close(descriptor);
		}

		/* passkey itself, or an exit that sessiond reads as no answer (and logs). */
		argv[0] = "passkey";
		argv[1] = NULL;
		environment[0] = NULL;
		(void)execve(SESSIOND_PASSKEY, argv, environment);
		_exit(AUTH_EXEC_FAILED);
	}

	/* The group is passkey's whichever of the two runs first. */
	(void)setpgid(child, child);

	/* The request, then the end of its input. */
	(void)close(input[0]);
	(void)close(output[1]);
	(void)write(input[1], request, length);
	(void)close(input[1]);

	/* Its answer is read without waiting, and no other child inherits it. */
	(void)fcntl(output[0], F_SETFL, O_NONBLOCK);
	(void)fcntl(output[0], F_SETFD, FD_CLOEXEC);

	/* Succeeded: passkey runs. */
	exchange->pid = child;
	exchange->output = output[0];
	exchange->deadline_ms = sessiond_milliseconds() + timeout_ms;
	exchange->term_ms = 0;
	exchange->used = 0U;
	exchange->done = 0;
	exchange->eof = 0;
	exchange->answer[0] = '\0';
	return 0;
}

/*
 * Reads what passkey wrote, without waiting: a TOUCH for each "status
 * touch", and its last line (its answer) kept.  The end of its output is
 * noted, so that the loop does not poll it again.
 */
static void
auth_read(
	struct sessiond_exchange *exchange)
{
	ssize_t count;
	size_t consumed;
	char *end;
	int match;

	/* Until nothing more is there, the answer has come, or the buffer is full. */
	while (!exchange->done && !exchange->eof && exchange->used + 1U < sizeof(exchange->answer)) {
		count = read(exchange->output, exchange->answer + exchange->used, sizeof(exchange->answer) - 1U - exchange->used);
		if (count == 0)
			exchange->eof = 1;
		if (count <= 0)
			break;
		exchange->used += (size_t)count;
		exchange->answer[exchange->used] = '\0';

		/* Each whole line: a status is taken at once (auth_status), anything else is the answer. */
		end = strchr(exchange->answer, '\n');
		while (end != NULL) {
			*end = '\0';
			match = auth_status(exchange, exchange->answer);
			if (!match) {
				exchange->done = 1;
				break;
			}

			/* The status's line goes. */
			consumed = (size_t)(end + 1 - exchange->answer);
			memmove(exchange->answer, end + 1, exchange->used - consumed + 1U);
			exchange->used -= consumed;
			end = strchr(exchange->answer, '\n');
		}
	}
}

/* Sends a signal to passkey's group (TERM: the time of it is kept). */
static void
auth_kill(
	struct sessiond_exchange *exchange,
	int signal_number)
{
	(void)kill(-exchange->pid, signal_number);
	if (signal_number == SIGTERM)
		exchange->term_ms = sessiond_milliseconds();
}

/*
 * passkey ended (status is waitpid's): its answer handled and told.  No
 * answer is a timeout when sessiond stopped it (its deadline or CANCEL),
 * and otherwise an internal failure, which is logged with how it ended (an
 * exit of AUTH_EXEC_FAILED: passkey is missing or could not run).
 */
static void
auth_finish(
	struct sessiond_exchange *exchange,
	int status)
{
	char extra[AUTH_EXTRA_MAX];
	char said[AUTH_REASON_MAX];
	const char *rest;
	const char *reason;
	unsigned answer_uid;
	int scanned;
	int signaled;
	int exited;
	int match;
	int ok;

	/* The process and its output are gone. */
	exchange->pid = 0;
	(void)close(exchange->output);
	exchange->output = -1;

	/* Its answer: ok uid=N [extra], or fail REASON; anything else is an internal failure. */
	ok = 0;
	reason = "internal";
	answer_uid = 0U;
	extra[0] = '\0';
	scanned = 0;
	match = -1;
	if (exchange->done) {
		scanned = sscanf(exchange->answer, "ok uid=%u", &answer_uid);
		match = strncmp(exchange->answer, "fail ", 5U);
	}

	/* No answer: stopped by sessiond (a timeout), or ended by itself, which is logged. */
	exited = WIFEXITED(status);
	signaled = WIFSIGNALED(status);
	if (!exchange->done && exchange->term_ms != 0) {
		reason = "timeout";
	} else if (!exchange->done && exited) {
		sessiond_log("SESSIOND passkey gave no answer exit=%d", WEXITSTATUS(status));
	} else if (!exchange->done && signaled) {
		sessiond_log("SESSIOND passkey gave no answer signal=%d", WTERMSIG(status));
	}

	/* What the answer says: the rest after the user ID, or the reason. */
	if (scanned == 1) {
		ok = 1;
		rest = strchr(exchange->answer + 3, ' ');
		if (rest != NULL)
			snprintf(extra, sizeof(extra), "%.*s", (int)sizeof(extra) - 1, rest + 1);
	} else if (match == 0) {
		snprintf(said, sizeof(said), "%.*s", (int)sizeof(said) - 1, exchange->answer + 5);
		reason = said;
	}

	/* The answer is not kept. */
	auth_wipe(exchange->answer, sizeof(exchange->answer));

	/* A key's owner is told as it is, touching no count. */
	if (exchange->command == SESSIOND_COMMAND_KEYOWNER) {
		auth_owner_answer(exchange, ok, answer_uid, reason, extra);
		return;
	}

	/* An answer about another user than the one asked about is a failure. */
	if (ok && exchange->uid == (uid_t)-1) {
		ok = 0;
		reason = "bad-secret";
	} else if (ok && answer_uid != (unsigned)exchange->uid) {
		ok = 0;
		reason = "bad-secret";
		sessiond_log("SESSIOND passkey answered uid=%u for user=%s", answer_uid, exchange->name);
	}

	/* STYLES and ENROLLED are told as they are. */
	if (exchange->command == SESSIOND_COMMAND_STYLES || exchange->command == SESSIOND_COMMAND_ENROLLED) {
		auth_listing(exchange, ok, extra);
		return;
	}

	/* The keys' own requests touch no count, but a reset's wrong password. */
	if (exchange->command == SESSIOND_COMMAND_KEYINFO || exchange->command == SESSIOND_COMMAND_KEYPIN ||
	    exchange->command == SESSIOND_COMMAND_KEYRESET) {
		if (!ok && exchange->command == SESSIOND_COMMAND_KEYRESET && !exchange->verified) {
			auth_refused(exchange, reason);
			return;
		}

		/* Told as it is. */
		auth_key_answer(exchange, ok, reason, extra);
		return;
	}

	/* A success, or a failure. */
	if (ok) {
		auth_granted(exchange, answer_uid, extra);
	} else {
		auth_refused(exchange, reason);
	}
}

/* Answers STYLES (filtered by the counts: the PIN only while it is offered) or ENROLLED. */
static void
auth_listing(
	struct sessiond_exchange *exchange,
	int ok,
	const char *extra)
{
	char reply[SESSIOND_LINE_MAX];
	char styles[AUTH_EXTRA_MAX];
	const char *listed;
	const char *marked;
	const char *fallback;
	long long now;
	int secure;

	/* ENROLLED: the account's PIN and keys, nothing when passkey did not answer. */
	if (exchange->command == SESSIOND_COMMAND_ENROLLED) {
		if (!ok)
			extra = "pin=0 fido2=0";
		snprintf(reply, sizeof(reply), "ENROLLED %s", extra);
		auth_reply(exchange, reply);
		return;
	}

	/* A change of sessiond's own says what it could not learn, rather than offer the password alone. */
	if (exchange->asked && !ok) {
		auth_reply(exchange, "FAIL internal");
		return;
	}

	/*
	 * STYLES: the password at least (an unknown name looks like an account
	 * with one), and the recovery code for an account without one.
	 */
	fallback = "password";
	if (exchange->count->no_password)
		fallback = "recovery";
	listed = NULL;
	if (ok)
		listed = strstr(extra, "styles=");
	snprintf(styles, sizeof(styles), "%s", fallback);
	if (listed != NULL) {
		/* A Secure PIN is told apart to the screens; a change of sessiond's own only asks for a PIN. */
		secure = 0;
		marked = strstr(extra, "secure-pin=1");
		if (marked != NULL && !exchange->asked)
			secure = 1;
		now = sessiond_milliseconds();
		sessiond_policy_styles(listed + strlen("styles="), exchange->count, secure, now, styles, sizeof(styles));
	}

	/* Nothing left to offer (none had, or the PIN alone and it is off): a way in is named, so the screen has one. */
	if (styles[0] == '\0')
		snprintf(styles, sizeof(styles), "%s", fallback);
	snprintf(reply, sizeof(reply), "STYLES %s", styles);
	auth_reply(exchange, reply);
}

/* passkey granted the request: the counts cleared, a login's account taken, OK told. */
static void
auth_granted(
	struct sessiond_exchange *exchange,
	unsigned answer_uid,
	const char *extra)
{
	char reply[SESSIOND_LINE_MAX];
	struct passwd *found;
	const char *style;
	unsigned tries;
	int error;
	int match;

	/*
	 * The counts start again, in the file too.  A change (a key set or
	 * removed, an option set) is checked by the account's password, so it
	 * proves the password as a login does.  A new PIN set after sessiond's
	 * own confirmation is no check: what the person confirmed by, if
	 * anything, cleared the counts when it was proved.
	 */
	style = auth_styles[exchange->style];
	tries = exchange->count->pin_wrong;
	if (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	    exchange->command == SESSIOND_COMMAND_PROVE) {
		sessiond_policy_success(exchange->count, exchange->style);
	} else if (exchange->command != SESSIOND_COMMAND_SET_PIN && exchange->command != SESSIOND_COMMAND_SET_SECURE_PIN) {
		sessiond_policy_success(exchange->count, SESSIOND_STYLE_PASSWORD);
	}
	auth_tries_keep(exchange, tries);

	/* A PIN set or removed is one the chip has not failed: it may be tried again. */
	if (exchange->command == SESSIOND_COMMAND_SET_PIN || exchange->command == SESSIOND_COMMAND_SET_SECURE_PIN) {
		exchange->count->pin_back_ms = 0LL;
	} else if (exchange->command == SESSIOND_COMMAND_ENROLL || exchange->command == SESSIOND_COMMAND_REMOVE) {
		if (exchange->style == SESSIOND_STYLE_PIN)
			exchange->count->pin_back_ms = 0LL;
	}

	/* A greeter's login: the account sessiond starts the session for. */
	if (exchange->command == SESSIOND_COMMAND_AUTH) {
		found = NULL;
		error = -1;
		if (exchange->login != NULL)
			error = getpwnam_r(exchange->name, &exchange->login->passwd, exchange->login->buffer, sizeof(exchange->login->buffer), &found);
		if (error != 0 || found == NULL || found->pw_uid != (uid_t)answer_uid) {
			if (exchange->login != NULL)
				memset(exchange->login, 0, sizeof(*exchange->login));
			auth_reply(exchange, "FAIL internal");
			return;
		}

		/* The login is granted and on record. */
		exchange->logged_in = 1;
		auth_recent_keep(exchange, (uid_t)answer_uid);
		syslog(LOG_NOTICE, "login %s on the graphical seat (%s)", exchange->name, style);
		sessiond_log("SESSIOND AUTH ok user=%s uid=%u style=%s", exchange->name, answer_uid, style);
	}

	/* A lock screen's unlock. */
	if (exchange->command == SESSIOND_COMMAND_UNLOCK) {
		auth_recent_keep(exchange, (uid_t)answer_uid);
		syslog(LOG_NOTICE, "unlock %s on the graphical seat (%s)", exchange->name, style);
		sessiond_log("SESSIOND UNLOCK ok user=%s style=%s", exchange->name, style);
	}

	/* A change of the PIN, a key, the key's options, or the methods. */
	if (exchange->command == SESSIOND_COMMAND_ENROLL || exchange->command == SESSIOND_COMMAND_REMOVE ||
	    exchange->command == SESSIOND_COMMAND_SETOPTIONS || exchange->command == SESSIOND_COMMAND_SETMETHODS) {
		syslog(LOG_NOTICE, "%s %s of %s", auth_commands[exchange->command], style, exchange->name);
		sessiond_log("SESSIOND %s %s ok user=%s", auth_commands[exchange->command], style, exchange->name);
	}

	/* OK, with a new key's ID. */
	snprintf(reply, sizeof(reply), "OK");
	match = strncmp(extra, "id=", 3U);
	if (match == 0)
		snprintf(reply, sizeof(reply), "OK %s", extra);
	auth_reply(exchange, reply);
}

/* Keeps when the person of uid signed in or unlocked the screen, if a secret was typed for it. */
static void
auth_recent_keep(
	const struct sessiond_exchange *exchange,
	uid_t uid)
{
	/* A sign-in without a typed secret says nothing about who is there. */
	if (!exchange->typed)
		return;

	/* The account and the time, on the clock the changes are judged by. */
	auth_recent_uid = uid;
	auth_recent_ms = sessiond_milliseconds();
}

/* passkey refused the request: on record, the answer held for the failure's delay. */
static void
auth_refused(
	struct sessiond_exchange *exchange,
	const char *reason)
{
	enum sessiond_chip chip;
	const char *what;
	const char *told;
	unsigned delay;
	int confirmed;
	int timeout;
	int counts;
	int waiting;
	int match;

	/*
	 * What failed, for syslog; the word told (the greeter's words for a
	 * login, an unlock or a confirmation, passkey's own for a change).
	 */
	told = reason;
	if (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	    exchange->command == SESSIOND_COMMAND_PROVE)
		told = sessiond_policy_reason(reason);
	what = "change";
	if (exchange->command == SESSIOND_COMMAND_AUTH)
		what = "login";
	if (exchange->command == SESSIOND_COMMAND_UNLOCK)
		what = "unlock";
	if (exchange->command == SESSIOND_COMMAND_PROVE)
		what = "confirm";

	/*
	 * A key's login or unlock counts by its answer: a wrong key PIN,
	 * a clone or an answer that does not verify; the others are told at
	 * once.
	 */
	counts = 1;
	if ((exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK) &&
	    exchange->style == SESSIOND_STYLE_FIDO2) {
		counts = sessiond_policy_key_counts(reason);
		if (counts)
			sessiond_policy_attempt(exchange->count, exchange->style);
	}

	/* A Secure PIN the chip did not judge counts for nothing. */
	chip = SESSIOND_CHIP_JUDGED;
	if (exchange->style == SESSIOND_STYLE_PIN &&
	    (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	     exchange->command == SESSIOND_COMMAND_PROVE))
		chip = sessiond_policy_chip(reason);
	if (chip != SESSIOND_CHIP_JUDGED)
		auth_chip_unjudged(exchange, chip);

	/*
	 * passkey's pin-off for an account without a password is its wait for
	 * the next try: nothing was looked at, so nothing counts, and the PIN is
	 * still offered.
	 */
	waiting = 0;
	if (exchange->style == SESSIOND_STYLE_PIN &&
	    (exchange->command == SESSIOND_COMMAND_AUTH || exchange->command == SESSIOND_COMMAND_UNLOCK ||
	     exchange->command == SESSIOND_COMMAND_PROVE)) {
		match = strcmp(reason, "pin-off");
		if (match == 0 && exchange->count->no_password)
			waiting = 1;
	}
	if (waiting) {
		auth_forgive(exchange);
		told = "pin-wait";
	}

	/* A change sessiond confirmed is no guess: confirm.c records it. */
	confirmed = 0;
	if (exchange->command == SESSIOND_COMMAND_SET_PIN || exchange->command == SESSIOND_COMMAND_SET_SECURE_PIN)
		confirmed = 1;

	/*
	 * The failure goes on record.  One sessiond ended (CANCEL, the
	 * deadline) without passkey's judgment is told at once: it says
	 * nothing of the secret.
	 */
	delay = sessiond_policy_delay(exchange->count);
	if (!counts || chip != SESSIOND_CHIP_JUDGED || confirmed || waiting)
		delay = 0U;
	timeout = strcmp(reason, "timeout") == 0 || strcmp(reason, "canceled") == 0;
	if (exchange->term_ms != 0 && timeout)
		delay = 0U;

	/* A PIN that was not checked is no failure in a row; a confirmed change's record is confirm.c's. */
	if (chip != SESSIOND_CHIP_JUDGED) {
		syslog(LOG_WARNING, "could not check the PIN for %s of %s on the graphical seat (%s)", what, exchange->name, reason);
	} else if (waiting) {
		syslog(LOG_WARNING, "the PIN is not looked at yet for %s of %s on the graphical seat", what, exchange->name);
	} else if (!confirmed) {
		syslog(LOG_WARNING, "failed %s %s on the graphical seat (%u in a row)", what, exchange->name, exchange->count->wrong);
	}
	sessiond_log(
		"SESSIOND %s fail user=%s wrong=%u delay=%u style=%s reason=%s",
		auth_commands[exchange->command],
		exchange->name,
		exchange->count->wrong,
		delay,
		auth_styles[exchange->style],
		reason);

	/* The answer waits out the delay (sessiond_exchange_tick sends it). */
	snprintf(exchange->held, sizeof(exchange->held), "FAIL %s", told);
	exchange->reply_ms = sessiond_milliseconds() + (long long)delay * 1000LL;
}

/*
 * The chip did not judge the PIN: the try is given back, in the file too, and
 * the PIN goes away as the chip's word says.
 */
static void
auth_chip_unjudged(
	struct sessiond_exchange *exchange,
	enum sessiond_chip chip)
{
	long long now;

	/* The counts before the attempt. */
	auth_forgive(exchange);

	/* A busy chip may answer the next try. */
	if (chip == SESSIOND_CHIP_BUSY)
		return;

	/* A chip that cannot check the key keeps the PIN away until a new one is set. */
	if (chip == SESSIOND_CHIP_LOST) {
		exchange->count->pin_back_ms = -1LL;
		return;
	}

	/* One that refused everybody or did not answer is asked again after a while (never sooner than a lost one). */
	if (exchange->count->pin_back_ms != -1LL) {
		now = sessiond_milliseconds();
		exchange->count->pin_back_ms = now + SESSIOND_CHIP_WAIT_MS;
	}
}

/* Gives back the try counted for an attempt nobody judged, in memory and in the PIN's file. */
static void
auth_forgive(
	struct sessiond_exchange *exchange)
{
	unsigned tries;

	/* The counts before the attempt. */
	tries = exchange->count->pin_wrong;
	sessiond_policy_forgive(exchange->count, exchange->style);
	auth_tries_keep(exchange, tries);
}

/*
 * Answers a key's own request: KEYINFO's facts, OK for a PIN, OK removed=N
 * for a reset; a failure at once with passkey's word, without a delay or a
 * failed change on record (the key counts its own wrong PINs).
 */
static void
auth_key_answer(
	struct sessiond_exchange *exchange,
	int ok,
	const char *reason,
	const char *extra)
{
	char reply[SESSIOND_LINE_MAX];
	const char *word;

	/* What it was. */
	word = auth_commands[exchange->command];

	/* A failure, told at once. */
	if (!ok) {
		sessiond_log("SESSIOND %s fail user=%s reason=%s", word, exchange->name, reason);
		snprintf(reply, sizeof(reply), "FAIL %s", reason);
		auth_reply(exchange, reply);
		return;
	}

	/* KEYINFO: the key's facts. */
	if (exchange->command == SESSIOND_COMMAND_KEYINFO) {
		snprintf(reply, sizeof(reply), "KEYINFO %s", extra);
		auth_reply(exchange, reply);
		return;
	}

	/* A PIN set or changed, or a key reset, on record. */
	syslog(LOG_NOTICE, "%s of %s", word, exchange->name);
	sessiond_log("SESSIOND %s ok user=%s %s", word, exchange->name, extra);
	snprintf(reply, sizeof(reply), "OK");
	if (extra[0] != '\0')
		snprintf(reply, sizeof(reply), "OK %s", extra);
	auth_reply(exchange, reply);
}

/*
 * Answers KEYOWNER: the owner passkey named, its name looked up again in
 * passwd with the user ID passkey gave (and a session's own user only), with
 * its key's options and whether the key is a card; or passkey's reason.
 * Nothing is counted, delayed or logged as a failure.
 */
static void
auth_owner_answer(
	struct sessiond_exchange *exchange,
	int ok,
	unsigned answer_uid,
	const char *reason,
	const char *extra)
{
	struct passwd account;
	struct passwd *found;
	char buffer[SESSIOND_ACCOUNT_BUFFER];
	char reply[SESSIOND_LINE_MAX];
	char name[SESSIOND_NAME_MAX];
	unsigned key_pin;
	unsigned key_touch;
	unsigned card;
	int scanned;
	int same;
	int error;

	/* passkey's reason, as it said it. */
	if (!ok) {
		snprintf(reply, sizeof(reply), "KEYOWNER %s", reason);
		auth_reply(exchange, reply);
		return;
	}

	/* The owner's name and its key's options. */
	scanned = sscanf(extra, "user=%63s key-pin=%u key-touch=%u card=%u", name, &key_pin, &key_touch, &card);
	if (scanned != 4 || key_pin > 1U || key_touch > 1U || card > 1U) {
		auth_reply(exchange, "KEYOWNER internal");
		return;
	}

	/* The name is an account's, with the user ID passkey gave. */
	found = NULL;
	error = getpwnam_r(name, &account, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL || account.pw_uid != (uid_t)answer_uid) {
		sessiond_log("SESSIOND KEYOWNER answered uid=%u user=%s", answer_uid, name);
		auth_reply(exchange, "KEYOWNER internal");
		return;
	}

	/* A session hears of its own user alone. */
	if (exchange->session) {
		same = strcmp(name, exchange->name);
		if (same != 0) {
			auth_reply(exchange, "KEYOWNER none");
			return;
		}
	}

	/* Succeeded: the owner. */
	snprintf(reply, sizeof(reply), "KEYOWNER user=%s key-pin=%u key-touch=%u card=%u", name, key_pin, key_touch, card);
	auth_reply(exchange, reply);
}

/*
 * Takes one of passkey's status lines: "status touch" is told as TOUCH,
 * "status replug" as REPLUG, and "status verified" (a reset's password was
 * right) clears the counts as a password does.  Returns 1 when the line
 * was a status, 0 when it is the answer.
 */
static int
auth_status(
	struct sessiond_exchange *exchange,
	const char *line)
{
	unsigned tries;
	int match;

	/* The touch. */
	match = strcmp(line, "status touch");
	if (match == 0) {
		auth_reply(exchange, "TOUCH");
		return 1;
	}

	/* The key to plug in again. */
	match = strcmp(line, "status replug");
	if (match == 0) {
		auth_reply(exchange, "REPLUG");
		return 1;
	}

	/* The reset's password was right: from here its failures are told at once. */
	match = strcmp(line, "status verified");
	if (match == 0) {
		if (exchange->command == SESSIOND_COMMAND_KEYRESET && !exchange->verified) {
			exchange->verified = 1;
			tries = exchange->count->pin_wrong;
			sessiond_policy_success(exchange->count, SESSIOND_STYLE_PASSWORD);
			auth_tries_keep(exchange, tries);
		}

		/* Taken. */
		return 1;
	}

	/* The answer. */
	return 0;
}

/* Writes one line on the socket. */
static void
auth_reply(
	struct sessiond_exchange *exchange,
	const char *line)
{
	char text[SESSIOND_LINE_MAX + 2U];
	int length;

	/* An exchange of sessiond's own keeps the answer for its owner. */
	if (exchange->asked) {
		snprintf(exchange->told, sizeof(exchange->told), "%s", line);
		return;
	}

	/* The line and its end, in one write. */
	length = snprintf(text, sizeof(text), "%s\n", line);
	if (length > 0 && (size_t)length < sizeof(text))
		(void)write(exchange->socket, text, (size_t)length);
}

/* Looks a name's user ID up; 1 when it is an account's. */
static int
auth_lookup(
	const char *name,
	uid_t *uid)
{
	struct passwd account;
	struct passwd *found;
	char buffer[SESSIOND_ACCOUNT_BUFFER];
	int error;

	/* The account in /etc/passwd. */
	found = NULL;
	error = getpwnam_r(name, &account, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL)
		return 0;

	/* Succeeded: the account's user ID. */
	*uid = account.pw_uid;
	return 1;
}

/* Wipes a secret through a volatile pointer, which the compiler may not drop. */
static void
auth_wipe(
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

/*
 * Reads the PIN's wrong tries from their file, once in sessiond's life.  A
 * file that is not there (none yet) leaves every count at 0; one that is
 * not root's alone is not believed and is replaced at the next try.
 */
static void
auth_tries_load(
	void)
{
	char text[SESSIOND_PIN_TRIES_TEXT];
	struct stat status;
	ssize_t count;
	int descriptor;
	int error;

	/* Once. */
	if (auth_tries_loaded)
		return;
	auth_tries_loaded = 1;

	/* The file, not a link, root's and read by root alone. */
	descriptor = open(SESSIOND_PIN_TRIES_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		if (errno != ENOENT)
			sessiond_log("SESSIOND PIN tries open errno=%d", errno);
		return;
	}
	error = fstat(descriptor, &status);
	if (error != 0 || !S_ISREG(status.st_mode) || status.st_uid != geteuid() || (status.st_mode & 0077) != 0) {
		sessiond_log("SESSIOND PIN tries refused");
		(void)close(descriptor);
		return;
	}

	/* Its text, which is short. */
	count = read(descriptor, text, sizeof(text) - 1U);
	(void)close(descriptor);
	if (count < 0) {
		sessiond_log("SESSIOND PIN tries read errno=%d", errno);
		return;
	}
	text[count] = '\0';

	/* Succeeded: the tries are counted. */
	sessiond_policy_tries_read(&auth_policy, text);
}

/*
 * Writes the PIN's wrong tries to their file when an account's changed
 * (before is its number before the change): a new file renamed over the
 * old one.  A failure is logged; the count in memory still holds.
 */
static void
auth_tries_keep(
	const struct sessiond_exchange *exchange,
	unsigned before)
{
	char text[SESSIOND_PIN_TRIES_TEXT];
	char temporary[sizeof(SESSIOND_PIN_TRIES_PATH) + 8U];
	ssize_t written;
	size_t length;
	int descriptor;
	int error;

	/* Only a change of an account's (the names of no account have no PIN). */
	if (exchange->count == NULL || exchange->count->pin_wrong == before)
		return;
	if (exchange->count == &auth_policy.unknown)
		return;

	/* The text. */
	length = sessiond_policy_tries_write(&auth_policy, text, sizeof(text));
	if (length == 0U) {
		sessiond_log("SESSIOND PIN tries too many");
		return;
	}

	/* The directory, root's alone (a new root has none). */
	(void)mkdir("/var/db", 0755);
	(void)mkdir(SESSIOND_PIN_TRIES_DIRECTORY, 0700);

	/* The new file, written whole and flushed, then renamed over the old. */
	snprintf(temporary, sizeof(temporary), "%s.new", SESSIOND_PIN_TRIES_PATH);
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0) {
		sessiond_log("SESSIOND PIN tries create errno=%d", errno);
		return;
	}
	written = write(descriptor, text, length);
	error = 0;
	if (written != (ssize_t)length)
		error = EIO;
	if (error == 0 && fsync(descriptor) != 0)
		error = errno;
	(void)close(descriptor);
	if (error == 0 && rename(temporary, SESSIOND_PIN_TRIES_PATH) != 0)
		error = errno;
	if (error != 0) {
		sessiond_log("SESSIOND PIN tries write errno=%d", error);
		(void)unlink(temporary);
		return;
	}

	/* Succeeded: the file says what memory does. */
	sessiond_log("SESSIOND PIN tries uid=%u tries=%u", (unsigned)exchange->count->uid, exchange->count->pin_wrong);
}
