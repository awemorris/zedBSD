/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Secure PIN and recovery code of an account without a password
 * (docs/architecture/security.md, "The recovery code"), as login and passwd
 * ask for them on a text terminal.  Only /usr/sbin/passkey judges them; this
 * file sends one "auth" request and reads the one line it answers.
 *
 * passkey is run with nothing of the caller's: its own session, root in every
 * ID, "/", standard descriptors alone, default signals and an empty
 * environment.  passwd is set-user-ID, so both of the last two matter: passkey
 * runs only for the real user root, and with the real and effective IDs the
 * same the run-time linker would take LD_* from an environment.
 */

#include "passkey-check.h"

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"
#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The program that checks the secret; the host test names its own. */
#ifndef LOGIN_PASSKEY_PROGRAM
#define LOGIN_PASSKEY_PROGRAM		"/usr/sbin/passkey"
#endif

/* How long passkey has to answer (the security chip takes less than ten seconds). */
#ifndef LOGIN_PASSKEY_WAIT_MS
#define LOGIN_PASSKEY_WAIT_MS		15000
#endif

/* How long a passkey that does not end has after SIGTERM before SIGKILL. */
#ifndef LOGIN_PASSKEY_END_MS
#define LOGIN_PASSKEY_END_MS		1000
#endif

/* The pause between two looks for passkey's end. */
#define PASSKEY_CHECK_REAP_MS		20

/* The first user ID of a person's account; no other signs in with a PIN or a code. */
#define PASSKEY_CHECK_UID_FIRST		1000U

/* The room of a request (the word, the name, the kind and the secret) and of an answer. */
#define PASSKEY_CHECK_REQUEST_ROOM	512U
#define PASSKEY_CHECK_ANSWER_ROOM	128U

/* A refusal of passkey that the person is told about, as its whole answer. */
struct passkey_check_refusal {
	const char *answer;
	const char *said;
};

/*
 * The refusals that are more than a wrong secret: the PIN turned off after
 * too many wrong ones, a security chip that cannot judge, and a passkey that
 * is busy.  It never changes; every other answer but the account's ok is
 * just "wrong".
 */
static const struct passkey_check_refusal passkey_check_refusals[] = {
	{ "fail pin-off\n", "Too many wrong PINs. Try again in 5 minutes, or use your recovery code." },
	{ "fail chip-gone\n", "The Secure PIN cannot be used now. Use your recovery code." },
	{ "fail chip-changed\n", "The Secure PIN cannot be used now. Use your recovery code." },
	{ "fail chip-locked\n", "The Secure PIN cannot be used now. Use your recovery code." },
	{ "fail chip-owned\n", "The Secure PIN cannot be used now. Use your recovery code." },
	{ "fail device\n", "The Secure PIN cannot be used now. Use your recovery code." },
	{ "fail busy\n", "Busy. Try again." },
};

static size_t passkey_check_request(const char *name, char *secret, char *request, size_t size);
static int passkey_check_unprintable(const char *text);
static int passkey_check_run(char *request, size_t length, char *answer, size_t size);
static void passkey_check_child(int input, int output);
static int passkey_check_reap(pid_t child, int closed, uint64_t deadline);
static uint64_t passkey_check_now_ms(void);

/*
 * Tells whether an account signs in with its Secure PIN or recovery code.
 *
 * It is a person's account whose shadow entry says *passkey and has not
 * expired.  Whatever cannot be read answers 0: the password is then asked,
 * which no *passkey account takes.
 */
int
login_without_password(
	const char *name)
{
	struct passwd account;
	struct passwd *found;
	struct spwd shadow;
	struct spwd *shadow_found;
	char buffer[LOGIN_VERIFY_BUFFER];
	enum account_kind kind;
	size_t length;
	int expired;
	int error;

	/* Looks the account up in passwd; only a person's has a PIN. */
	found = NULL;
	error = getpwnam_r(name, &account, buffer, sizeof(buffer), &found);
	if (error != 0 || found == NULL)
		return 0;
	if (account.pw_uid < PASSKEY_CHECK_UID_FIRST)
		return 0;

	/* Looks its password field up in shadow. */
	shadow_found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &shadow_found);
	if (error != 0 || shadow_found == NULL)
		return 0;

	/* Reads what the field stands for and the expiry day, then forgets the line. */
	length = strlen(shadow.sp_pwdp);
	kind = account_password_kind(shadow.sp_pwdp, length);
	expired = login_expired(&shadow);
	passkey_wipe(buffer, sizeof(buffer));

	/* An account with a password or a lock, and an expired one, are asked for a password. */
	if (kind != ACCOUNT_KIND_PASSKEY)
		return 0;
	if (expired)
		return 0;

	/* Succeeded: the account has no password. */
	return 1;
}

/*
 * Checks a Secure PIN or a recovery code of an account without a password
 * with passkey, and wipes it.
 */
int
login_passkey_check(
	const char *name,
	uid_t uid,
	char *secret,
	const char **said)
{
	char request[PASSKEY_CHECK_REQUEST_ROOM];
	char answer[PASSKEY_CHECK_ANSWER_ROOM];
	char right[32];
	size_t length;
	size_t index;
	size_t count;
	int answered;
	int differs;

	/* Nothing to tell the person unless passkey says more than "wrong". */
	*said = NULL;

	/* Makes the request, which takes the secret; what cannot be sent is wrong. */
	length = passkey_check_request(name, secret, request, sizeof(request));
	if (length == 0U)
		return 1;

	/* Has passkey judge it, the request wiped once written. */
	answered = passkey_check_run(request, length, answer, sizeof(answer));
	if (!answered)
		return 1;

	/* The secret is right only when the whole answer is this account's ok. */
	(void)snprintf(right, sizeof(right), "ok uid=%u\n", (unsigned)uid);
	differs = strcmp(answer, right);
	if (differs == 0)
		return 0;

	/* Picks the line of a refusal that is more than a wrong secret. */
	count = sizeof(passkey_check_refusals) / sizeof(passkey_check_refusals[0]);
	for (index = 0U; index < count; index++) {
		differs = strcmp(answer, passkey_check_refusals[index].answer);
		if (differs == 0)
			*said = passkey_check_refusals[index].said;
	}

	/* Refused. */
	return 1;
}

/*
 * Makes the request "auth NAME pin PIN" or "auth NAME recovery CODE" and wipes
 * the secret.  Returns its length, or 0 for a name or a secret that cannot be
 * a line of it.
 */
static size_t
passkey_check_request(
	const char *name,
	char *secret,
	char *request,
	size_t size)
{
	const char *kind;
	size_t secret_length;
	int name_bad;
	int secret_bad;
	int pin;
	int length;

	/* A line end or another control character would make other fields of them. */
	secret_length = strlen(secret);
	name_bad = passkey_check_unprintable(name);
	secret_bad = passkey_check_unprintable(secret);
	if (name_bad || secret_bad) {
		passkey_wipe(secret, secret_length);
		return 0U;
	}

	/* Four to six digits are a PIN; anything else is a recovery code, which passkey tidies. */
	kind = "recovery";
	pin = passkey_is_pin(secret);
	if (pin)
		kind = "pin";

	/* Writes the request, the only other copy of the secret. */
	length = snprintf(request, size, "auth\n%s\n%s\n%s\n", name, kind, secret);
	passkey_wipe(secret, secret_length);
	if (length < 0 || (size_t)length >= size) {
		passkey_wipe(request, size);
		return 0U;
	}

	/* Succeeded: the request's length. */
	return (size_t)length;
}

/* Tells whether text has a control character: 1 or 0. */
static int
passkey_check_unprintable(
	const char *text)
{
	const unsigned char *byte;

	/* Looks at every byte; those above 0x7f are UTF-8's and may stay. */
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (*byte < 0x20U || *byte == 0x7fU)
			return 1;
	}

	/* Succeeded: it is one line of printable text. */
	return 0;
}

/*
 * Runs passkey with the request, which is wiped once written, and reads its
 * answer.  Returns 1 with the answer, a NUL after it, when passkey wrote it,
 * closed it and ended in time, else 0; passkey is gone either way.
 */
static int
passkey_check_run(
	char *request,
	size_t length,
	char *answer,
	size_t size)
{
	struct sigaction ignored;
	struct sigaction broken;
	struct pollfd wait;
	uint64_t deadline;
	uint64_t now;
	size_t done;
	size_t used;
	size_t text_length;
	ssize_t amount;
	pid_t child;
	int input[2];
	int output[2];
	int closed;
	int finished;
	int ready;
	int error;

	/* Opens the pipe of the request and the pipe of the answer. */
	error = pipe2(input, O_CLOEXEC);
	if (error != 0) {
		passkey_wipe(request, length);
		return 0;
	}
	error = pipe2(output, O_CLOEXEC);
	if (error != 0) {
		passkey_wipe(request, length);
		(void)close(input[0]);
		(void)close(input[1]);
		return 0;
	}

	/* Starts passkey. */
	child = fork();
	if (child == 0)
		passkey_check_child(input[0], output[1]);
	(void)close(input[0]);
	(void)close(output[1]);
	if (child < 0) {
		passkey_wipe(request, length);
		(void)close(input[1]);
		(void)close(output[0]);
		return 0;
	}

	/* A passkey that ended before reading must not end this program with it. */
	memset(&ignored, 0, sizeof(ignored));
	(void)sigemptyset(&ignored.sa_mask);
	ignored.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &ignored, &broken);

	/* Writes the whole request, then nothing more; a passkey that is gone is found by its answer. */
	done = 0U;
	while (done < length) {
		amount = write(input[1], request + done, length - done);
		if (amount < 0 && errno == EINTR)
			continue;
		if (amount <= 0)
			break;
		done += (size_t)amount;
	}
	passkey_wipe(request, length);
	(void)close(input[1]);
	(void)sigaction(SIGPIPE, &broken, NULL);

	/* Reads the answer until its end, the deadline or a full buffer. */
	now = passkey_check_now_ms();
	deadline = now + (uint64_t)LOGIN_PASSKEY_WAIT_MS;
	used = 0U;
	closed = 0;
	while (used + 1U < size) {
		now = passkey_check_now_ms();
		if (now >= deadline)
			break;
		wait.fd = output[0];
		wait.events = POLLIN;
		wait.revents = 0;
		ready = poll(&wait, 1U, (int)(deadline - now));
		if (ready < 0 && errno != EINTR)
			break;
		if (ready <= 0)
			continue;
		amount = read(output[0], answer + used, size - 1U - used);
		if (amount < 0 && errno == EINTR)
			continue;
		if (amount == 0)
			closed = 1;
		if (amount <= 0)
			break;
		used += (size_t)amount;
	}
	answer[used] = '\0';

	/* Waits for passkey to be gone, ending it when it does not go. */
	finished = passkey_check_reap(child, closed, deadline);
	(void)close(output[0]);

	/* One that had to be ended has not answered, nor has one with a NUL in its text. */
	if (!finished)
		return 0;
	text_length = strlen(answer);
	if (text_length != used)
		return 0;

	/* Succeeded: the whole answer. */
	return 1;
}

/*
 * The child that becomes passkey: a session and process group of its own, root
 * in every ID, "/", the pipes on 0 and 1, /dev/null on 2, nothing else open,
 * default signals, and no environment.  It does not return.
 */
static void
passkey_check_child(
	int input,
	int output)
{
	static char program[] = "passkey";
	static char *arguments[] = { program, NULL };
	static char *environment[] = { NULL };
	struct sigaction action;
	sigset_t none;
	pid_t session;
	int descriptor;
	int number;
	int error;

	/* Leads a process group of its own, so that all of it can be ended. */
	session = setsid();
	if (session < 0)
		_exit(127);

	/* Takes root's identity alone, with no group of the caller's. */
	error = setgroups(0, NULL);
	if (error != 0)
		_exit(127);
	error = setgid(0);
	if (error != 0)
		_exit(127);
	error = setuid(0);
	if (error != 0)
		_exit(127);
	error = chdir("/");
	if (error != 0)
		_exit(127);

	/* Puts the pipes on 0 and 1. */
	error = dup2(input, 0);
	if (error < 0)
		_exit(127);
	error = dup2(output, 1);
	if (error < 0)
		_exit(127);

	/* Puts /dev/null on 2, and closes everything else. */
	descriptor = open("/dev/null", O_RDWR);
	if (descriptor < 0)
		_exit(127);
	error = dup2(descriptor, 2);
	if (error < 0)
		_exit(127);
	error = closefrom(3);
	if (error != 0)
		_exit(127);

	/* Sets every signal to its default and holds none. */
	memset(&action, 0, sizeof(action));
	(void)sigemptyset(&action.sa_mask);
	action.sa_handler = SIG_DFL;
	for (number = 1; number < NSIG; number++)
		(void)sigaction(number, &action, NULL);
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
	(void)umask(077);

	/* Becomes passkey with an empty environment, or nothing. */
	(void)execve(LOGIN_PASSKEY_PROGRAM, arguments, environment);
	_exit(127);
}

/*
 * Waits for passkey and reaps it.  One that closed its answer has until the
 * deadline to end; one that did not, or does not end, gets SIGTERM and then
 * SIGKILL, its whole group, so that it holds nothing when this returns.
 * Returns 1 when it ended by itself, else 0.
 */
static int
passkey_check_reap(
	pid_t child,
	int closed,
	uint64_t deadline)
{
	uint64_t now;
	pid_t reaped;
	int status;

	/* Waits for an answering passkey's own end; an ignored SIGCHLD reaps it for us. */
	while (closed) {
		reaped = waitpid(child, &status, WNOHANG);
		if (reaped < 0 && errno == EINTR)
			continue;
		if (reaped != 0)
			return 1;
		now = passkey_check_now_ms();
		if (now >= deadline)
			break;
		(void)poll(NULL, 0, PASSKEY_CHECK_REAP_MS);
	}

	/* Asks its group to end, then makes it: passkey may hold the lock of the wrong tries. */
	(void)kill(-child, SIGTERM);
	(void)kill(child, SIGTERM);
	(void)poll(NULL, 0, LOGIN_PASSKEY_END_MS);
	(void)kill(-child, SIGKILL);
	(void)kill(child, SIGKILL);

	/* Reaps it; SIGKILL has no refusal. */
	for (;;) {
		reaped = waitpid(child, &status, 0);
		if (reaped >= 0 || errno != EINTR)
			break;
	}

	/* It was ended. */
	return 0;
}

/* The monotonic clock in milliseconds. */
static uint64_t
passkey_check_now_ms(void)
{
	struct timespec now;

	/* Reads the clock no date setting moves. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: the time. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
