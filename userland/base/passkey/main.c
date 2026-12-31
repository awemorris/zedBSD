/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /usr/sbin/passkey (ws172-p002; docs/architecture/security.md, "Login
 * authentication"): checks one credential, or changes /etc/passkey, for
 * sessiond.
 *
 * It runs as root and only as root (its real user ID), with mode 0500 and
 * not set-user-ID.  It reads one request on its standard input (passkey.h,
 * request.c), does that one thing and writes the answer on its standard
 * output: "status touch" lines, then "ok uid=N ..." or "fail REASON".  Its
 * exit status is 0 for ok, 1 for fail, 2 for an internal error.  It reads
 * nothing from its command line or its environment.
 *
 * A Secure PIN (an account's "tpm" line, and no "pin" line) is kept by the
 * security chip: its sign-in, enroll-tpm, chip-state and make-line go to
 * passkey-tpm (/usr/libexec/passkey-tpm), whose one line of answer is given
 * once the count of wrong PINs is settled; a PIN that the chip did not
 * judge is not counted.
 *
 * set-pin also writes a password into /etc/shadow.  Passwords, PINs and
 * recovery codes are checked here with the C library's crypt() alone;
 * the security key style is passkey-fido2's (/usr/libexec/passkey-fido2,
 * ws172-p003), which gets the same request, as do a key's own operations
 * (ws199-p001: key-info, key-set-pin, key-change-pin, key-reset,
 * key-owner).  While
 * passkey-fido2 runs, passkey ignores SIGTERM, SIGHUP and SIGPIPE and
 * waits for it: sessiond's TERM reaches passkey-fido2 and its helper in
 * the same process group, which end the key's work (a cancel the key
 * answers) before passkey-fido2 answers and exits.
 *
 * The wrong PINs in a row are counted here (tries.h), whichever program
 * asks; five turn the PIN off until the password or a key proves the account.
 * An account without a password has none to prove, so its PIN is off for a
 * wait and then looked at once more.
 *
 * An account without a password may also sign in with its recovery code
 * (recovery.h).  Wrong codes are not counted: a code of 100 bits cannot be
 * guessed, and a count would let anybody shut the account's last way in.
 */

#include "passkey.h"
#include "recovery.h"
#include "tries.h"

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The security key style's program (a build without it names a path that is not installed, ws172-p011), and the first user ID of a person's account. */
#ifndef PASSKEY_FIDO2_PATH
#define PASSKEY_FIDO2_PATH	"/usr/libexec/passkey-fido2"
#endif
#define PASSKEY_UID_FIRST	1000U

/* The Secure PIN's program (a build without it names a path that is not installed). */
#ifndef PASSKEY_TPM_PATH
#define PASSKEY_TPM_PATH	"/usr/libexec/passkey-tpm"
#endif

/* The largest /etc/passkey, read and written whole. */
#define PASSKEY_FILE_MAX	65536U

/* The largest text that can be read again: a file that fills the room it is read into is refused. */
#define PASSKEY_TEXT_MAX	(PASSKEY_FILE_MAX - 1U)

/* The kinds of lines that go when the account is given a new PIN, and when its PIN is removed (the recovery code stays). */
#define PASSKEY_NEW_PIN_KINDS		3U
#define PASSKEY_REMOVED_PIN_KINDS	2U

/* What PIN an account has, as enrolled tells it: none, a hash in /etc/passkey, or a Secure PIN of the security chip. */
#define PASSKEY_PIN_NONE	0
#define PASSKEY_PIN_HASH	1
#define PASSKEY_PIN_SECURE	3

/* What an options line's change sets: the key's PIN and touch (set-options), or the sign-in methods (set-methods, WS200). */
#define PASSKEY_CHANGE_KEY	1
#define PASSKEY_CHANGE_METHODS	2

/* The exit statuses. */
#define PASSKEY_EXIT_OK		0
#define PASSKEY_EXIT_FAIL	1
#define PASSKEY_EXIT_INTERNAL	2

/* A new PIN ends the old PINs and the recovery code; the new one's own kind is last, where its line is added. */
static const char *const passkey_new_pin_kinds[PASSKEY_NEW_PIN_KINDS] = { "tpm", "recovery", "pin" };

/* Removing a PIN ends both kinds of PIN. */
static const char *const passkey_removed_pin_kinds[PASSKEY_REMOVED_PIN_KINDS] = { "tpm", "pin" };

static void passkey_setup(void);
static int passkey_read(char *buffer, size_t capacity, size_t *length);
static int passkey_fail(const char *reason);
static int passkey_ok(uid_t uid, const char *extra);
static int passkey_account(const char *name, struct passwd *account, char *buffer, size_t size);
static enum account_kind passkey_shadow_kind(const char *name, uid_t uid);
static int passkey_usable(const char *name, uid_t uid);
static int passkey_waits(const char *name, uid_t uid);
static int passkey_file(char *text, size_t capacity, size_t *length, int need_private);
static int passkey_pin_kind(const char *text, size_t length, const char *name, uid_t uid);
static int passkey_auth_pin(const char *name, uid_t uid, char *pin);
static int passkey_auth_tpm(const char *name, uid_t uid, char *pin);
static int passkey_not_judged(const char *answer);
static int passkey_secure_pin(int operation, uid_t uid, const char *request, size_t length);
static int passkey_tpm(const char *request, size_t length, char *answer, size_t size);
static int passkey_tpm_told(const char *answer);
static int passkey_auth_recovery(const char *name, uid_t uid, char *code);
static int passkey_styles(const char *name, uid_t uid, int enrolled);
static int passkey_change_pin(const char *name, uid_t uid, const char *pin);
static int passkey_set_pin(const char *name, uid_t uid, const char *pin, const char *password);
static int passkey_lines_write(const char *name, const char *const *kinds, unsigned count, const char *line);
static int passkey_set_options(const char *name, uid_t uid, const char *key_pin, const char *key_touch);
static int passkey_set_methods(const char *name, uid_t uid, const char *text);
static int passkey_options_write(const char *name, uid_t uid, int change, int key_pin, int key_touch, unsigned methods);
static int passkey_method_off(const char *name, uid_t uid, unsigned method);
static int passkey_fido2(const char *request, size_t length);
static void passkey_keys_listed(const char *text, size_t length, const char *name, uid_t uid, char *extra, size_t size);

/* Answers one request. */
int
main(
	void)
{
	struct passkey_request request;
	struct passwd account;
	char buffer[PASSKEY_REQUEST_MAX + 1U];
	char copy[PASSKEY_REQUEST_MAX + 1U];
	char strings[LOGIN_VERIFY_BUFFER];
	char *secret;
	size_t length;
	unsigned method;
	int proves;
	int kept;
	int found;
	int same;
	int off;
	int error;
	int status;

	/* Root alone, a clean environment, no core file, standard descriptors that are there. */
	if (getuid() != 0)
		return PASSKEY_EXIT_INTERNAL;
	passkey_setup();

	/* The request. */
	error = passkey_read(buffer, sizeof(buffer), &length);
	if (error != 0)
		return passkey_fail("bad-request");
	memcpy(copy, buffer, length);
	error = passkey_request_parse(buffer, length, &request);
	if (error != 0) {
		passkey_wipe(buffer, sizeof(buffer));
		passkey_wipe(copy, sizeof(copy));
		return passkey_fail("bad-request");
	}

	/* The security key style goes to passkey-fido2 with the whole request. */
	same = request.operation == PASSKEY_OP_ENROLL_FIDO2 || request.operation == PASSKEY_OP_REMOVE_FIDO2;
	if (request.operation >= PASSKEY_OP_KEY_INFO && request.operation <= PASSKEY_OP_KEY_RESET)
		same = 1;
	if (request.operation == PASSKEY_OP_AUTH_FIDO2 || request.operation == PASSKEY_OP_KEY_OWNER)
		same = 1;
	if (request.operation == PASSKEY_OP_AUTH && strcmp(request.fields[2], "fido2") == 0)
		same = 1;
	if (same) {
		/* A sign-in or a change with a key, and a reset (the password), prove the account, whose PIN's tries then start again. */
		proves = 0;
		if (request.operation == PASSKEY_OP_AUTH || request.operation == PASSKEY_OP_AUTH_FIDO2)
			proves = 1;
		if (request.operation == PASSKEY_OP_ENROLL_FIDO2 || request.operation == PASSKEY_OP_REMOVE_FIDO2)
			proves = 1;
		if (request.operation == PASSKEY_OP_KEY_RESET)
			proves = 1;

		/* Its user ID, looked up before the request (and the name in it) is wiped; none for an unknown name. */
		found = 0;
		if (proves)
			found = passkey_account(request.fields[1], &account, strings, sizeof(strings));
		passkey_wipe(buffer, sizeof(buffer));

		/* passkey-fido2's work and answer. */
		status = passkey_fido2(copy, length);
		passkey_wipe(copy, sizeof(copy));
		if (found && status == PASSKEY_EXIT_OK)
			passkey_tries_clear(account.pw_uid);
		return status;
	}

	/* A line for another system's account is passkey-tpm's alone, with no account here. */
	if (request.operation == PASSKEY_OP_MAKE_LINE) {
		passkey_wipe(buffer, sizeof(buffer));
		status = passkey_secure_pin(request.operation, 0U, copy, length);
		passkey_wipe(copy, sizeof(copy));
		return status;
	}

	/* The key of a Secure PIN and the chip's state give passkey-tpm the request, so its copy is kept for them. */
	kept = 0;
	if (request.operation == PASSKEY_OP_ENROLL_TPM || request.operation == PASSKEY_OP_CHIP_STATE)
		kept = 1;
	if (!kept)
		passkey_wipe(copy, sizeof(copy));

	/* The account. */
	found = passkey_account(request.fields[1], &account, strings, sizeof(strings));
	if (!found) {
		passkey_wipe(buffer, sizeof(buffer));
		passkey_wipe(copy, sizeof(copy));
		return passkey_fail("no-such-user");
	}

	/* Each operation. */
	switch (request.operation) {
	case PASSKEY_OP_STYLES:
		status = passkey_styles(request.fields[1], account.pw_uid, 0);
		break;
	case PASSKEY_OP_ENROLLED:
		status = passkey_styles(request.fields[1], account.pw_uid, 1);
		break;
	case PASSKEY_OP_AUTH:
		/* The recovery code is none of the sign-in methods, so the account's choice of them does not turn it off. */
		same = strcmp(request.fields[2], "recovery");
		if (same == 0) {
			status = passkey_auth_recovery(request.fields[1], account.pw_uid, request.fields[3]);
			break;
		}

		/* A method the account turned off is refused before its secret is looked at (WS200). */
		secret = request.fields[3];
		method = PASSKEY_METHOD_PASSWORD;
		same = strcmp(request.fields[2], "pin");
		if (same == 0)
			method = PASSKEY_METHOD_PIN;
		off = passkey_method_off(request.fields[1], account.pw_uid, method);
		if (off) {
			passkey_wipe(secret, strlen(secret));
			status = passkey_fail("style-off");
			break;
		}

		/* The password, or the PIN. */
		if (strcmp(request.fields[2], "password") == 0) {
			error = login_verify(request.fields[1], secret, &account, strings, sizeof(strings));
			if (error != 0) {
				status = passkey_fail("bad-secret");
			} else {
				/* The password proved the account, before the answer is out. */
				passkey_tries_clear(account.pw_uid);
				status = passkey_ok(account.pw_uid, NULL);
			}
		} else if (strcmp(request.fields[2], "pin") == 0) {
			status = passkey_auth_pin(request.fields[1], account.pw_uid, secret);
		} else {
			status = passkey_fail("bad-request");
		}
		break;
	case PASSKEY_OP_ENROLL_PIN:
	case PASSKEY_OP_REMOVE_PIN:
		/* The user's current password first; the PIN's rules for a new one. */
		error = login_verify(request.fields[1], request.fields[2], &account, strings, sizeof(strings));
		if (error != 0) {
			status = passkey_fail("bad-secret");
			break;
		}
		if (request.operation == PASSKEY_OP_ENROLL_PIN) {
			if (!passkey_is_pin(request.fields[3])) {
				status = passkey_fail("bad-request");
				break;
			}
			status = passkey_change_pin(request.fields[1], account.pw_uid, request.fields[3]);
		} else {
			status = passkey_change_pin(request.fields[1], account.pw_uid, NULL);
		}
		break;
	case PASSKEY_OP_SET_OPTIONS:
		/* The user's password, then the key's PIN and touch for signing in (ws199-p001). */
		error = login_verify(request.fields[1], request.fields[2], &account, strings, sizeof(strings));
		if (error != 0) {
			status = passkey_fail("bad-secret");
			break;
		}

		/* The options written. */
		status = passkey_set_options(request.fields[1], account.pw_uid, request.fields[3], request.fields[4]);
		break;
	case PASSKEY_OP_SET_METHODS:
		/* The user's password, then the methods the login and locked screens take (WS200). */
		error = login_verify(request.fields[1], request.fields[2], &account, strings, sizeof(strings));
		if (error != 0) {
			status = passkey_fail("bad-secret");
			break;
		}

		/* The methods written. */
		status = passkey_set_methods(request.fields[1], account.pw_uid, request.fields[3]);
		break;
	case PASSKEY_OP_SET_PIN:
		/* sessiond confirmed the person: no old password is asked for. */
		status = passkey_set_pin(request.fields[1], account.pw_uid, request.fields[2], request.fields[3]);
		break;
	case PASSKEY_OP_ENROLL_TPM:
	case PASSKEY_OP_CHIP_STATE:
		/* passkey-tpm's work on the request as it came; the parsed copy, with its PIN, is not needed. */
		passkey_wipe(buffer, sizeof(buffer));
		status = passkey_secure_pin(request.operation, account.pw_uid, copy, length);
		break;
	default:
		status = passkey_fail("bad-request");
		break;
	}

	/* Nothing secret stays. */
	passkey_wipe(buffer, sizeof(buffer));
	passkey_wipe(copy, sizeof(copy));
	passkey_wipe(strings, sizeof(strings));
	return status;
}

/* Clears the environment, keeps no core file, takes the default signals and gives fd 2 to /dev/null. */
static void
passkey_setup(
	void)
{
	struct rlimit none;
	sigset_t all;
	int descriptor;
	int signal_number;

	/* No variable of the caller's. */
	(void)clearenv();
	(void)setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);

	/* No core file of a process that held secrets. */
	none.rlim_cur = 0;
	none.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &none);

	/* The signals as a new process has them. */
	for (signal_number = 1; signal_number < 32; signal_number++)
		(void)signal(signal_number, SIG_DFL);
	sigemptyset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, NULL);

	/* fd 2 is /dev/null, so a new file never takes it (and nothing is written into one). */
	descriptor = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (descriptor >= 0 && descriptor != 2) {
		(void)dup2(descriptor, 2);
		(void)close(descriptor);
	}
}

/* Reads the whole request (at most PASSKEY_REQUEST_MAX bytes) from standard input. */
static int
passkey_read(
	char *buffer,
	size_t capacity,
	size_t *length)
{
	ssize_t count;
	size_t used;

	/* Nothing read yet (also what a failure leaves). */
	*length = 0U;

	/* Until the end of input, one byte beyond the bound being an error. */
	used = 0U;
	for (;;) {
		count = read(0, buffer + used, capacity - used);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return errno;
		if (count == 0)
			break;
		used += (size_t)count;
		if (used == capacity)
			return EMSGSIZE;
	}

	/* The request. */
	*length = used;
	return 0;
}

/* Answers a failure. */
static int
passkey_fail(
	const char *reason)
{
	printf("fail %s\n", reason);
	(void)fflush(stdout);
	return PASSKEY_EXIT_FAIL;
}

/* Answers a success, with the account's user ID. */
static int
passkey_ok(
	uid_t uid,
	const char *extra)
{
	if (extra != NULL && extra[0] != '\0')
		printf("ok uid=%u %s\n", (unsigned)uid, extra);
	else
		printf("ok uid=%u\n", (unsigned)uid);
	(void)fflush(stdout);
	return PASSKEY_EXIT_OK;
}

/* Looks an account up in passwd; 1 when it is there. */
static int
passkey_account(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size)
{
	struct passwd *found;
	int error;

	found = NULL;
	error = getpwnam_r(name, account, buffer, size, &found);
	if (error != 0 || found == NULL)
		return 0;
	return 1;
}

/*
 * Tells what an account's shadow line stands for.  A system account (user
 * ID below 1000), one without a line and an expired one are answered as a
 * locked one.
 */
static enum account_kind
passkey_shadow_kind(
	const char *name,
	uid_t uid)
{
	struct spwd shadow;
	struct spwd *found;
	char buffer[LOGIN_VERIFY_BUFFER];
	enum account_kind kind;
	int expired;
	int error;

	/* A person's account. */
	if (uid < PASSKEY_UID_FIRST)
		return ACCOUNT_KIND_LOCKED;

	/* Its shadow line. */
	found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL) {
		passkey_wipe(buffer, sizeof(buffer));
		return ACCOUNT_KIND_LOCKED;
	}

	/* What its password field stands for; an expired account is as a locked one. */
	kind = account_password_kind(shadow.sp_pwdp, strlen(shadow.sp_pwdp));
	expired = login_expired(&shadow);
	if (expired != 0)
		kind = ACCOUNT_KIND_LOCKED;
	passkey_wipe(buffer, sizeof(buffer));

	/* Succeeded: what the line allows. */
	return kind;
}

/*
 * Tells whether an account may use a PIN or a key: a person's (user ID 1000
 * and up), not expired, with a password or with *passkey in its place.
 */
static int
passkey_usable(
	const char *name,
	uid_t uid)
{
	enum account_kind kind;

	/* A password, or *passkey in its place; not locked, and not without a password at all. */
	kind = passkey_shadow_kind(name, uid);
	if (kind != ACCOUNT_KIND_HASH && kind != ACCOUNT_KIND_PASSKEY)
		return 0;

	/* It may. */
	return 1;
}

/* Tells whether the account's PIN waits instead of staying off: it has no password to turn it on again with. */
static int
passkey_waits(
	const char *name,
	uid_t uid)
{
	enum account_kind kind;

	/* *passkey in its password's place. */
	kind = passkey_shadow_kind(name, uid);
	if (kind != ACCOUNT_KIND_PASSKEY)
		return 0;

	/* It waits. */
	return 1;
}

/*
 * Reads /etc/passkey whole: a missing file is empty.  With need_private, a
 * file not root's or readable by anyone else is refused (EPERM).
 */
static int
passkey_file(
	char *text,
	size_t capacity,
	size_t *length,
	int need_private)
{
	struct stat status;
	int error;

	/* Its owner and mode. */
	*length = 0U;
	error = stat(PASSKEY_FILE, &status);
	if (error != 0 && errno == ENOENT)
		return 0;
	if (error != 0)
		return errno;
	if (need_private && (status.st_uid != 0 || (status.st_mode & 077) != 0))
		return EPERM;

	/* Its text. */
	error = account_file_read(PASSKEY_FILE, text, capacity, length);
	if (error != 0)
		return error;
	return 0;
}

/*
 * Tells what PIN an account has: a pin line's hash, or else a tpm line's
 * Secure PIN.  The pin line alone counts when both are there.
 */
static int
passkey_pin_kind(
	const char *text,
	size_t length,
	const char *name,
	uid_t uid)
{
	int lines;

	/* A hashed PIN. */
	lines = passkey_record_count(text, length, name, uid, "pin");
	if (lines > 0)
		return PASSKEY_PIN_HASH;

	/* A Secure PIN. */
	lines = passkey_record_count(text, length, name, uid, "tpm");
	if (lines > 0)
		return PASSKEY_PIN_SECURE;

	/* None. */
	return PASSKEY_PIN_NONE;
}

/* Checks a PIN against the account's line. */
static int
passkey_auth_pin(
	const char *name,
	uid_t uid,
	char *pin)
{
	static char text[PASSKEY_FILE_MAX];
	char line[PASSKEY_REQUEST_MAX];
	const char *hash;
	char *made;
	size_t length;
	unsigned before;
	int waits;
	int descriptor;
	int good;
	int same;
	int error;
	int usable;
	int pin_kind;
	int status;

	/* Six digits, a usable account, a private file with the account's PIN. */
	if (!passkey_is_pin(pin)) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("bad-secret");
	}
	usable = passkey_usable(name, uid);
	if (!usable) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("locked-account");
	}
	error = passkey_file(text, sizeof(text), &length, 1);
	pin_kind = PASSKEY_PIN_NONE;
	if (error == 0)
		pin_kind = passkey_pin_kind(text, length, name, uid);

	/* A Secure PIN is the security chip's to check, through passkey-tpm. */
	if (pin_kind == PASSKEY_PIN_SECURE) {
		status = passkey_auth_tpm(name, uid, pin);
		return status;
	}

	/* Its hash's line. */
	if (error == 0)
		error = passkey_record_find(text, length, name, uid, "pin", 0U, line, sizeof(line));
	if (error != 0) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail(error == EPERM ? "internal" : "not-enrolled");
	}

	/* The hash after "name:uid:pin:". */
	hash = strstr(line, ":pin:");
	if (hash == NULL) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("not-enrolled");
	}
	hash += 5;

	/* The try counted before the PIN is looked at; a PIN that is off, or uncountable, is not looked at. */
	waits = passkey_waits(name, uid);
	error = passkey_tries_begin(uid, waits, &descriptor, &before);
	if (error != 0) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("pin-off");
	}

	/* The PIN hashed as the account's was. */
	made = crypt(pin, hash);
	passkey_wipe(pin, strlen(pin));
	good = 0;
	if (made != NULL) {
		same = strcmp(made, hash);
		if (same == 0)
			good = 1;
	}

	/* The count settled before the answer is out. */
	passkey_tries_end(descriptor, good);
	if (!good)
		return passkey_fail("bad-secret");

	/* Succeeded. */
	return passkey_ok(uid, NULL);
}

/*
 * Checks a Secure PIN with passkey-tpm, and wipes it.  The try is counted
 * before the chip is asked; a PIN the chip did not judge gives the try back,
 * and every other answer but the account's ok counts it as wrong.
 */
static int
passkey_auth_tpm(
	const char *name,
	uid_t uid,
	char *pin)
{
	char request[PASSKEY_REQUEST_MAX];
	char answer[PASSKEY_REQUEST_MAX];
	char expected[32];
	unsigned before;
	int waits;
	int descriptor;
	int written;
	int proven;
	int unjudged;
	int differs;
	int status;
	int error;

	/* Without the program nothing is judged, and nothing is counted. */
	error = access(PASSKEY_TPM_PATH, X_OK);
	if (error != 0) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("chip-gone");
	}

	/* The try counted before the chip is asked; a PIN that is off, or uncountable, is not asked about. */
	waits = passkey_waits(name, uid);
	error = passkey_tries_begin(uid, waits, &descriptor, &before);
	if (error != 0) {
		passkey_wipe(pin, strlen(pin));
		return passkey_fail("pin-off");
	}

	/* passkey-tpm's request; the PIN goes on only in it. */
	written = snprintf(request, sizeof(request), "auth\n%s\npin\n%s\n", name, pin);
	passkey_wipe(pin, strlen(pin));
	error = passkey_tpm(request, (size_t)written, answer, sizeof(answer));
	passkey_wipe(request, sizeof(request));

	/* The account is proved by an ok with its own user ID; a program gone meanwhile judged nothing. */
	proven = 0;
	unjudged = 0;
	if (error == 0) {
		(void)snprintf(expected, sizeof(expected), "ok uid=%u\n", (unsigned)uid);
		differs = strcmp(answer, expected);
		if (differs == 0)
			proven = 1;
		unjudged = passkey_not_judged(answer);
	} else if (error == ENOENT) {
		unjudged = 1;
	}

	/* The count settled before the answer is out. */
	if (unjudged) {
		passkey_tries_undo(descriptor, before);
	} else {
		passkey_tries_end(descriptor, proven);
	}

	/* The program's answer as it came, but for another's ok; none is an internal error. */
	differs = strncmp(answer, "ok ", 3U);
	if (error == ENOENT) {
		status = passkey_fail("chip-gone");
	} else if (error != 0) {
		status = passkey_fail("internal");
	} else if (differs == 0 && !proven) {
		status = passkey_fail("internal");
	} else {
		status = passkey_tpm_told(answer);
	}

	/* Nothing of the answer stays. */
	passkey_wipe(answer, sizeof(answer));
	return status;
}

/*
 * Tells whether passkey-tpm's answer says that the chip did not judge the
 * PIN.  A word not listed counts, so that a new one never leaves the tries
 * unbounded.
 */
static int
passkey_not_judged(
	const char *answer)
{
	/* The failures that come before the chip is asked to sign. */
	static const char *const unjudged[] = {
		"fail chip-gone\n",
		"fail chip-changed\n",
		"fail chip-locked\n",
		"fail chip-owned\n",
		"fail device\n",
		"fail busy\n"
	};
	size_t index;
	int differs;

	/* Each of them. */
	for (index = 0U; index < sizeof(unjudged) / sizeof(unjudged[0]); index++) {
		differs = strcmp(answer, unjudged[index]);
		if (differs == 0)
			return 1;
	}

	/* The answer is a judged one. */
	return 0;
}

/*
 * Hands enroll-tpm, chip-state or make-line to passkey-tpm and gives its
 * answer.  A new key proved by the chip starts the account's tries again.
 */
static int
passkey_secure_pin(
	int operation,
	uid_t uid,
	const char *request,
	size_t length)
{
	char answer[PASSKEY_REQUEST_MAX];
	int differs;
	int status;
	int error;

	/* passkey-tpm's work. */
	error = passkey_tpm(request, length, answer, sizeof(answer));

	/* A system without the program has no chip to tell of, or to make a key in. */
	if (error == ENOENT && operation == PASSKEY_OP_CHIP_STATE) {
		status = passkey_ok(uid, "chip=none key=none owner-auth=0 lockout-auth=0 weak=0 tries=0 max=0 interval=0");
		return status;
	}

	/* For the others, the same is a failure. */
	if (error == ENOENT)
		return passkey_fail("chip-none");

	/* No answer. */
	if (error != 0) {
		passkey_wipe(answer, sizeof(answer));
		return passkey_fail("internal");
	}

	/* The account's tries start again for its new key, before the answer is out. */
	differs = strncmp(answer, "ok ", 3U);
	if (operation == PASSKEY_OP_ENROLL_TPM && differs == 0)
		passkey_tries_clear(uid);

	/* The answer as it came. */
	status = passkey_tpm_told(answer);
	passkey_wipe(answer, sizeof(answer));
	return status;
}

/*
 * Runs passkey-tpm with the request on its standard input and takes its
 * answer, one line beginning "ok " or "fail ", into answer (size bytes, at
 * least 2).  Returns 0, ENOENT when there is no program, EIO for no answer,
 * more than one line or one too long, or an errno value.  While it runs,
 * passkey ignores SIGTERM, SIGHUP and SIGPIPE: sessiond's end of the work is
 * passkey-tpm's to take, and its answer is still counted.
 */
static int
passkey_tpm(
	const char *request,
	size_t length,
	char *answer,
	size_t size)
{
	char *argv[2];
	char excess[256];
	const char *newline;
	int input[2];
	int output[2];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t sent;
	size_t used;
	size_t room;
	size_t text_length;
	int over;
	int not_ok;
	int not_fail;
	int error;

	/* No answer until the program gives one. */
	answer[0] = '\0';

	/* The program; without it nothing is asked of the chip. */
	error = access(PASSKEY_TPM_PATH, X_OK);
	if (error != 0)
		return ENOENT;

	/* Its standard input and output. */
	error = pipe(input);
	if (error != 0)
		return errno;
	error = pipe(output);
	if (error != 0) {
		error = errno;
		(void)close(input[0]);
		(void)close(input[1]);
		return error;
	}

	/* The program, on the two pipes. */
	(void)fflush(stdout);
	child = fork();
	if (child < 0) {
		error = errno;
		(void)close(input[0]);
		(void)close(input[1]);
		(void)close(output[0]);
		(void)close(output[1]);
		return error;
	}

	/* In the child, passkey-tpm in passkey's place. */
	if (child == 0) {
		(void)dup2(input[0], 0);
		(void)dup2(output[1], 1);
		(void)close(input[0]);
		(void)close(input[1]);
		(void)close(output[0]);
		(void)close(output[1]);
		argv[0] = "passkey-tpm";
		argv[1] = NULL;
		(void)execv(PASSKEY_TPM_PATH, argv);
		_exit(PASSKEY_EXIT_INTERNAL);
	}

	/* The child's ends are its own; the signals are ignored only now, so that it starts with the default ones. */
	(void)close(input[0]);
	(void)close(output[1]);
	(void)signal(SIGTERM, SIG_IGN);
	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGPIPE, SIG_IGN);

	/* The whole request, then the end of its input. */
	sent = 0U;
	while (sent < length) {
		count = write(input[1], request + sent, length - sent);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			break;
		sent += (size_t)count;
	}

	/* The end of the request. */
	(void)close(input[1]);

	/* The answer to its end; what does not fit is read and thrown away, so that the program is not left writing. */
	used = 0U;
	over = 0;
	for (;;) {
		room = size - 1U - used;
		if (room == 0U) {
			count = read(output[0], excess, sizeof(excess));
			if (count > 0)
				over = 1;
		} else {
			count = read(output[0], answer + used, room);
			if (count > 0)
				used += (size_t)count;
		}

		/* The end, or a failure to read. */
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			break;
	}

	/* The answer read. */
	answer[used] = '\0';
	(void)close(output[0]);
	passkey_wipe(excess, sizeof(excess));

	/* The program's end; how it ended does not matter, its answer does. */
	do {
		waited = waitpid(child, NULL, 0);
	} while (waited < 0 && errno == EINTR);

	/* One whole line, with no NUL in it. */
	text_length = strlen(answer);
	newline = strchr(answer, '\n');
	if (over || text_length != used || newline == NULL || newline != answer + used - 1U)
		return EIO;

	/* A success or a failure. */
	not_ok = strncmp(answer, "ok ", 3U);
	not_fail = strncmp(answer, "fail ", 5U);
	if (not_ok != 0 && not_fail != 0)
		return EIO;

	/* Succeeded: the answer. */
	return 0;
}

/* Gives passkey-tpm's line of answer as this one's, with the status it stands for. */
static int
passkey_tpm_told(
	const char *answer)
{
	int differs;

	/* The line, out at once. */
	(void)fputs(answer, stdout);
	(void)fflush(stdout);

	/* A failure's status. */
	differs = strncmp(answer, "ok ", 3U);
	if (differs != 0)
		return PASSKEY_EXIT_FAIL;

	/* Succeeded: an ok. */
	return PASSKEY_EXIT_OK;
}

/*
 * Checks a recovery code against the account's line, and wipes it.  Only an
 * account without a password signs in with one; the line stays, and signs in
 * again until a password is set.
 */
static int
passkey_auth_recovery(
	const char *name,
	uid_t uid,
	char *code)
{
	static char text[PASSKEY_FILE_MAX];
	char line[PASSKEY_REQUEST_MAX];
	char typed[PASSKEY_RECOVERY_SIZE];
	enum account_kind kind;
	const char *hash;
	char *made;
	size_t length;
	int good;
	int same;
	int error;

	/* An account with a password signs in with it, whatever line was left behind. */
	kind = passkey_shadow_kind(name, uid);
	if (kind == ACCOUNT_KIND_HASH) {
		passkey_wipe(code, strlen(code));
		return passkey_fail("not-enrolled");
	}

	/* A locked, empty or expired account, or one of the system's, signs in with nothing. */
	if (kind != ACCOUNT_KIND_PASSKEY) {
		passkey_wipe(code, strlen(code));
		return passkey_fail("locked-account");
	}

	/* The code as it is hashed, however it was typed; the typed text is not needed after it. */
	error = passkey_recovery_normalize(code, typed);
	passkey_wipe(code, strlen(code));
	if (error != 0)
		return passkey_fail("bad-secret");

	/* A private file with the account's recovery line. */
	error = passkey_file(text, sizeof(text), &length, 1);
	if (error == 0)
		error = passkey_record_find(text, length, name, uid, "recovery", 0U, line, sizeof(line));
	if (error != 0) {
		passkey_wipe(typed, sizeof(typed));
		return passkey_fail(error == EPERM ? "internal" : "not-enrolled");
	}

	/* The hash after "name:uid:recovery:". */
	hash = strstr(line, ":recovery:");
	if (hash == NULL) {
		passkey_wipe(typed, sizeof(typed));
		return passkey_fail("not-enrolled");
	}
	hash += strlen(":recovery:");

	/* The code hashed as the account's was. */
	made = crypt(typed, hash);
	passkey_wipe(typed, sizeof(typed));
	good = 0;
	if (made != NULL) {
		same = strcmp(made, hash);
		if (same == 0)
			good = 1;
	}

	/* A wrong code is only refused; nothing is counted. */
	if (!good)
		return passkey_fail("bad-secret");

	/* The account is proved, so its PIN's tries start again, before the answer is out. */
	passkey_tries_clear(uid);

	/* Succeeded. */
	return passkey_ok(uid, NULL);
}

/* Answers the account's styles (styles), or its PIN and keys without secrets (enrolled). */
static int
passkey_styles(
	const char *name,
	uid_t uid,
	int enrolled)
{
	static char text[PASSKEY_FILE_MAX];
	struct passkey_options options;
	char extra[PASSKEY_REQUEST_MAX];
	char styles[PASSKEY_METHODS_MAX];
	enum account_kind kind;
	const char *secure;
	size_t length;
	unsigned methods;
	unsigned effective;
	int pin_kind;
	int keys;
	int usable;
	int has_password;
	int error;

	/* What the file holds for the account (none when it cannot be read as it must be). */
	pin_kind = PASSKEY_PIN_NONE;
	keys = 0;
	error = passkey_file(text, sizeof(text), &length, 1);
	if (error == 0) {
		pin_kind = passkey_pin_kind(text, length, name, uid);
		keys = passkey_record_count(text, length, name, uid, "fido2");
	}

	/* Whether its PIN and keys may be used, and whether it has a password: the shadow line read once. */
	kind = passkey_shadow_kind(name, uid);
	usable = 0;
	if (kind == ACCOUNT_KIND_HASH || kind == ACCOUNT_KIND_PASSKEY)
		usable = 1;
	has_password = 1;
	if (kind == ACCOUNT_KIND_PASSKEY)
		has_password = 0;

	/* The account's options, and its sign-in methods (WS200). */
	passkey_options_default(&options);
	if (error == 0)
		(void)passkey_options_read(text, length, name, uid, &options);
	methods = passkey_options_methods(&options);

	/* styles: those of the methods set up and turned on, the PIN and the keys only when usable. */
	if (!enrolled) {
		effective = passkey_methods_effective(methods, has_password, usable && pin_kind != PASSKEY_PIN_NONE, usable && keys > 0);
		passkey_methods_text(effective, styles, sizeof(styles));

		/* A Secure PIN is told before styles=, which a reader takes to the line's end. */
		secure = "";
		if (pin_kind == PASSKEY_PIN_SECURE)
			secure = "secure-pin=1 ";
		snprintf(extra, sizeof(extra), "%sstyles=%s", secure, styles);
		return passkey_ok(uid, extra);
	}

	/*
	 * enrolled: the counts, the key's PIN and touch for signing in
	 * (ws199-p001), the methods turned on as bits (WS200), then each key's
	 * reference and label (ws172-p003).
	 */
	snprintf(extra, sizeof(extra), "pin=%d fido2=%d key-pin=%d key-touch=%d methods=%u", pin_kind, keys, options.key_pin, options.key_touch,
	    methods);
	if (error == 0)
		passkey_keys_listed(text, length, name, uid, extra, sizeof(extra));
	return passkey_ok(uid, extra);
}

/*
 * Adds " key=REF/LABEL" for each of the account's keys to a listing: the
 * key's reference (passkey_record_ref) and its label in hexadecimal, so
 * that the line has no space of the label's and stays short.
 */
static void
passkey_keys_listed(
	const char *text,
	size_t length,
	const char *name,
	uid_t uid,
	char *extra,
	size_t size)
{
	static const char digits[] = "0123456789abcdef";
	char line[PASSKEY_REQUEST_MAX];
	char id[PASSKEY_REQUEST_MAX];
	char label[PASSKEY_FIELD_MAX];
	char ref[PASSKEY_REF_SIZE];
	size_t wanted;
	size_t used;
	size_t place;
	unsigned index;
	int error;

	/* Each key line that has its ID and label. */
	for (index = 0U; index < PASSKEY_FIDO2_MAX; index++) {
		error = passkey_record_find(text, length, name, uid, "fido2", index, line, sizeof(line));
		if (error != 0)
			break;
		error = passkey_record_field(line, 3U, id, sizeof(id));
		if (error == 0)
			error = passkey_record_field(line, 7U, label, sizeof(label));
		if (error != 0)
			continue;

		/* " key=", the reference, "/", the label's bytes as digits, while there is room. */
		passkey_record_ref(id, ref, sizeof(ref));
		used = strlen(extra);
		wanted = 6U + strlen(ref);
		wanted += 2U * strlen(label);
		if (used + wanted + 1U > size)
			break;
		used += (size_t)snprintf(extra + used, size - used, " key=%s/", ref);
		for (place = 0U; label[place] != '\0'; place++) {
			extra[used++] = digits[(unsigned char)label[place] >> 4];
			extra[used++] = digits[(unsigned char)label[place] & 0x0fU];
		}

		/* The listing ends after it. */
		extra[used] = '\0';
	}
}

/* Sets (pin not NULL) or removes the account's PIN, under the account files' lock. */
static int
passkey_change_pin(
	const char *name,
	uid_t uid,
	const char *pin)
{
	const char *const *kinds;
	const char *added;
	char hash[ACCOUNT_HASH_MAX];
	char line[PASSKEY_REQUEST_MAX];
	sigset_t held;
	sigset_t previous;
	unsigned count;
	int usable;
	int error;

	/* Removing drops both kinds of PIN; a new PIN, only for a usable account and hashed like a password, drops the recovery code too. */
	line[0] = '\0';
	added = NULL;
	kinds = passkey_removed_pin_kinds;
	count = PASSKEY_REMOVED_PIN_KINDS;
	if (pin != NULL) {
		usable = passkey_usable(name, uid);
		if (!usable)
			return passkey_fail("locked-account");
		error = account_password_hash(pin, hash, sizeof(hash));
		if (error != 0)
			return passkey_fail("internal");
		snprintf(line, sizeof(line), "%s:%u:pin:%s", name, (unsigned)uid, hash);
		added = line;
		kinds = passkey_new_pin_kinds;
		count = PASSKEY_NEW_PIN_KINDS;
	}

	/* The signals that would stop the change are held while the file changes. */
	sigfillset(&held);
	(void)sigprocmask(SIG_BLOCK, &held, &previous);
	error = account_files_lock();
	if (error != 0) {
		(void)sigprocmask(SIG_SETMASK, &previous, NULL);
		return passkey_fail("busy");
	}

	/* The account's PIN lines gone and the new one there, in one write. */
	error = passkey_lines_write(name, kinds, count, added);
	account_files_unlock();
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	passkey_wipe(hash, sizeof(hash));
	passkey_wipe(line, sizeof(line));
	if (error != 0)
		return passkey_fail("internal");

	/* The password proved the account to set or remove its PIN: its tries start again, before the answer is out. */
	passkey_tries_clear(uid);

	/* Succeeded. */
	return passkey_ok(uid, NULL);
}

/*
 * Sets the account's PIN and, unless password is empty, its password,
 * without asking for the old ones: sessiond has confirmed the person.  An
 * account without a password gets one here.  The password is written first,
 * so that a failure part way leaves a password to sign in with.  A PIN kept
 * by the security chip and a recovery code go with the old PIN, in the same
 * rewrite of the file.
 */
static int
passkey_set_pin(
	const char *name,
	uid_t uid,
	const char *pin,
	const char *password)
{
	char pin_hash[ACCOUNT_HASH_MAX];
	char password_hash[ACCOUNT_HASH_MAX];
	char line[PASSKEY_REQUEST_MAX];
	enum account_kind kind;
	sigset_t held;
	sigset_t previous;
	int changes;
	int good;
	int error;

	/* The new PIN's form. */
	good = passkey_is_pin(pin);
	if (!good)
		return passkey_fail("bad-request");

	/* An account that may have a PIN. */
	kind = passkey_shadow_kind(name, uid);
	if (kind != ACCOUNT_KIND_HASH && kind != ACCOUNT_KIND_PASSKEY)
		return passkey_fail("locked-account");

	/* An empty password changes none, which an account without one cannot have. */
	changes = 0;
	if (password[0] != '\0')
		changes = 1;
	if (kind == ACCOUNT_KIND_PASSKEY && !changes)
		return passkey_fail("bad-request");

	/* A new password keeps the rules of one a user chooses. */
	if (changes) {
		error = account_password_check(password, NULL, 0);
		if (error != ACCOUNT_PASSWORD_OK)
			return passkey_fail("bad-request");
	}

	/* Both hashed before anything is locked, hashing being slow. */
	error = account_password_hash(pin, pin_hash, sizeof(pin_hash));
	if (error != 0)
		return passkey_fail("internal");
	password_hash[0] = '\0';
	if (changes) {
		error = account_password_hash(password, password_hash, sizeof(password_hash));
		if (error != 0) {
			passkey_wipe(pin_hash, sizeof(pin_hash));
			return passkey_fail("internal");
		}
	}
	snprintf(line, sizeof(line), "%s:%u:pin:%s", name, (unsigned)uid, pin_hash);

	/* The signals that would stop the change are held while the files change. */
	sigfillset(&held);
	(void)sigprocmask(SIG_BLOCK, &held, &previous);

	/* The password, under a lock of its own; a failure leaves passkey's file as it was. */
	error = 0;
	if (changes)
		error = account_shadow_set(name, password_hash);

	/* Under the lock: the old PINs and code gone and the new PIN there, written once. */
	if (error == 0)
		error = account_files_lock();
	if (error == 0) {
		error = passkey_lines_write(name, passkey_new_pin_kinds, PASSKEY_NEW_PIN_KINDS, line);
		account_files_unlock();
	}

	/* No hash stays in memory, and the signals come again. */
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	passkey_wipe(pin_hash, sizeof(pin_hash));
	passkey_wipe(password_hash, sizeof(password_hash));
	passkey_wipe(line, sizeof(line));

	/* A lock another holds, or a file that could not be written. */
	if (error == EBUSY)
		return passkey_fail("busy");
	if (error != 0)
		return passkey_fail("internal");

	/* sessiond proved the account: its PIN's tries start again, before the answer is out. */
	passkey_tries_clear(uid);

	/* Succeeded. */
	return passkey_ok(uid, NULL);
}

/* Under the lock: drops the account's lines of each kind, adds line unless NULL, and writes the file once. */
static int
passkey_lines_write(
	const char *name,
	const char *const *kinds,
	unsigned count,
	const char *line)
{
	static char text[PASSKEY_FILE_MAX];
	static char first[PASSKEY_FILE_MAX + PASSKEY_REQUEST_MAX];
	static char second[PASSKEY_FILE_MAX + PASSKEY_REQUEST_MAX];
	const char *source;
	const char *added;
	char *target;
	size_t capacity;
	size_t length;
	size_t written;
	unsigned index;
	int version;
	int error;

	/* The file read again under the lock, in a version this passkey may write. */
	error = passkey_file(text, sizeof(text), &length, 0);
	version = passkey_record_version(text, length);
	if (error == 0 && version > PASSKEY_VERSION)
		error = EROFS;

	/* Each kind goes, from one buffer into the other; the line goes in with the last, bounded by what can be read again. */
	source = text;
	target = first;
	for (index = 0U; error == 0 && index < count; index++) {
		added = NULL;
		capacity = sizeof(first);
		if (index + 1U == count) {
			added = line;
			capacity = PASSKEY_TEXT_MAX;
		}

		/* The text without the kind's lines. */
		error = passkey_record_replace(source, length, name, kinds[index], added, target, capacity, &written);
		if (error != 0)
			break;

		/* It is the next turn's source. */
		source = target;
		length = written;
		if (target == first) {
			target = second;
		} else {
			target = first;
		}
	}

	/* The whole change, written once. */
	if (error == 0)
		error = account_file_write(PASSKEY_FILE, 0600, source, length);

	/* The copies held every hash of the file. */
	passkey_wipe(text, sizeof(text));
	passkey_wipe(first, sizeof(first));
	passkey_wipe(second, sizeof(second));

	/* A file that could not be read, was of a later version, or was too large to write. */
	if (error != 0)
		return error;

	/* Succeeded: the file holds the change. */
	return 0;
}

/*
 * Sets whether the account's key asks its PIN and its touch to sign in
 * (ws199-p001 section 2): "1" or "0" each, the touch left out only with
 * the PIN; the account must have a key.  The methods of the line are kept
 * (WS200's).
 */
static int
passkey_set_options(
	const char *name,
	uid_t uid,
	const char *key_pin,
	const char *key_touch)
{
	int pin;
	int touch;
	int valid;
	int status;

	/* "0" or "1" each; no touch only without the PIN. */
	pin = strcmp(key_pin, "1") == 0;
	touch = strcmp(key_touch, "1") == 0;
	valid = (pin || strcmp(key_pin, "0") == 0) && (touch || strcmp(key_touch, "0") == 0);
	if (!valid || (pin && !touch))
		return passkey_fail("bad-request");

	/* Written, the methods kept. */
	status = passkey_options_write(name, uid, PASSKEY_CHANGE_KEY, pin, touch, 0U);
	return status;
}

/*
 * Sets the methods the login and locked screens take (WS200): known words,
 * each once, with the password or a key among them (the PIN alone is no
 * first sign-in); without the password the account must have a key.  The
 * key's PIN and touch of the line are kept.
 */
static int
passkey_set_methods(
	const char *name,
	uid_t uid,
	const char *text)
{
	unsigned methods;
	int status;
	int error;

	/* The words, and a first sign-in among them. */
	error = passkey_methods_parse(text, &methods);
	if (error != 0)
		return passkey_fail("bad-request");
	if ((methods & (PASSKEY_METHOD_PASSWORD | PASSKEY_METHOD_FIDO2)) == 0U)
		return passkey_fail("bad-request");

	/* Written, the key's options kept. */
	status = passkey_options_write(name, uid, PASSKEY_CHANGE_METHODS, 0, 0, methods);
	return status;
}

/*
 * Writes the account's options line with one change (the key's PIN and
 * touch, or the methods), the other fields as they were, under the
 * account files' lock; a line of the defaults is not kept.  A change of
 * the key's options needs a key, as do methods without the password.
 */
static int
passkey_options_write(
	const char *name,
	uid_t uid,
	int change,
	int key_pin,
	int key_touch,
	unsigned methods)
{
	static char text[PASSKEY_FILE_MAX];
	static char output[PASSKEY_FILE_MAX + PASSKEY_REQUEST_MAX];
	struct passkey_options options;
	char line[PASSKEY_REQUEST_MAX];
	sigset_t held;
	sigset_t previous;
	size_t length;
	size_t written;
	const char *added;
	int keyless;
	int keys;
	int defaults;
	int version;
	int error;

	/* The signals that would stop the change are held while the file changes. */
	sigfillset(&held);
	(void)sigprocmask(SIG_BLOCK, &held, &previous);
	error = account_files_lock();
	if (error != 0) {
		(void)sigprocmask(SIG_SETMASK, &previous, NULL);
		return passkey_fail("busy");
	}

	/* The file read again under the lock, and whether the account has a key. */
	error = passkey_file(text, sizeof(text), &length, 0);
	version = passkey_record_version(text, length);
	if (error == 0 && version > PASSKEY_VERSION)
		error = EROFS;
	keys = 0;
	if (error == 0)
		keys = passkey_record_count(text, length, name, uid, "fido2");

	/* A change that needs a key the account does not have. */
	keyless = 0;
	if (change == PASSKEY_CHANGE_KEY)
		keyless = 1;
	if (change == PASSKEY_CHANGE_METHODS && (methods & PASSKEY_METHOD_PASSWORD) == 0U)
		keyless = 1;
	if (error == 0 && keyless && keys == 0) {
		account_files_unlock();
		(void)sigprocmask(SIG_SETMASK, &previous, NULL);
		return passkey_fail("not-enrolled");
	}

	/* The new line (none for the defaults), in place of the old one. */
	passkey_options_default(&options);
	if (error == 0) {
		(void)passkey_options_read(text, length, name, uid, &options);
		if (change == PASSKEY_CHANGE_KEY) {
			options.key_pin = key_pin;
			options.key_touch = key_touch;
		} else {
			passkey_methods_text(methods, options.methods, sizeof(options.methods));
		}

		/* The line. */
		error = passkey_options_line(name, uid, &options, line, sizeof(line));
	}

	/* The defaults need no line. */
	defaults = passkey_options_is_default(&options);
	added = line;
	if (defaults)
		added = NULL;
	if (error == 0)
		error = passkey_record_replace(text, length, name, "options", added, output, PASSKEY_TEXT_MAX, &written);
	if (error == 0)
		error = account_file_write(PASSKEY_FILE, 0600, output, written);
	account_files_unlock();
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	if (error != 0)
		return passkey_fail("internal");

	/* The password proved the account to change its sign-in settings: its PIN's tries start again, before the answer is out. */
	passkey_tries_clear(uid);

	/* Succeeded. */
	return passkey_ok(uid, NULL);
}

/*
 * Tells whether the account turned a method off for the login and locked
 * screens (WS200): not among its methods, and not taken in its stead
 * (the password when nothing else is a first sign-in).  An account whose
 * file does not read has every method.
 */
static int
passkey_method_off(
	const char *name,
	uid_t uid,
	unsigned method)
{
	static char text[PASSKEY_FILE_MAX];
	struct passkey_options options;
	enum account_kind kind;
	size_t length;
	unsigned methods;
	unsigned effective;
	int pin_kind;
	int keys;
	int has_password;
	int error;

	/* The file, its options and what the account has. */
	error = passkey_file(text, sizeof(text), &length, 1);
	if (error != 0)
		return 0;
	passkey_options_default(&options);
	(void)passkey_options_read(text, length, name, uid, &options);
	methods = passkey_options_methods(&options);
	pin_kind = passkey_pin_kind(text, length, name, uid);
	keys = passkey_record_count(text, length, name, uid, "fido2");
	kind = passkey_shadow_kind(name, uid);
	has_password = 1;
	if (kind == ACCOUNT_KIND_PASSKEY)
		has_password = 0;
	effective = passkey_methods_effective(methods, has_password, pin_kind != PASSKEY_PIN_NONE, keys > 0);

	/* Among the methods, or taken in their stead. */
	if ((methods & method) != 0U)
		return 0;
	if ((effective & method) != 0U)
		return 0;

	/* Turned off. */
	return 1;
}

/* Hands the whole request to passkey-fido2 on its standard input; its answer and status are this one's. */
static int
passkey_fido2(
	const char *request,
	size_t length)
{
	char *argv[2];
	int pipes[2];
	int status;
	pid_t child;

	/* The program (ws172-p003). */
	if (access(PASSKEY_FIDO2_PATH, X_OK) != 0)
		return passkey_fail("no-key");

	/* Its input. */
	if (pipe(pipes) != 0)
		return passkey_fail("internal");
	(void)fflush(stdout);
	child = fork();
	if (child < 0)
		return passkey_fail("internal");
	if (child == 0) {
		(void)dup2(pipes[0], 0);
		(void)close(pipes[0]);
		(void)close(pipes[1]);
		argv[0] = "passkey-fido2";
		argv[1] = NULL;
		(void)execv(PASSKEY_FIDO2_PATH, argv);
		_exit(PASSKEY_EXIT_INTERNAL);
	}
	(void)close(pipes[0]);
	(void)write(pipes[1], request, length);
	(void)close(pipes[1]);

	/* sessiond's end of the work is passkey-fido2's to finish: passkey waits for it whatever comes (ws199-p001). */
	(void)signal(SIGTERM, SIG_IGN);
	(void)signal(SIGHUP, SIG_IGN);
	(void)signal(SIGPIPE, SIG_IGN);

	/* Its status. */
	while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		continue;
	if (!WIFEXITED(status))
		return PASSKEY_EXIT_INTERNAL;
	return WEXITSTATUS(status);
}
