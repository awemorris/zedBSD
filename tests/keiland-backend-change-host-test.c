/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the compositor's backend for a change of the PIN
 * (userland/desktop/wayland/backend/zedbsd/session-zedbsd.c): the CHANGE,
 * CONFIRM and GIVE lines it writes, its reading of sessiond's ASK, AGAIN,
 * NEED and CHANGE lines, the one change under way, the lines that are not
 * the change's, the end of the session manager, and that nothing of a
 * secret stays in the backend.  The test plays sessiond on the other end of
 * a socket pair, on Linux as an ordinary user.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The most answers one test keeps. */
#define TEST_ANSWERS	8

/* Counts of the checks. */
static unsigned test_passed;
static unsigned test_failed;

/* The backend, and sessiond's end of its socket. */
static struct kl_backend test_backend;
static int test_peer = -1;

/* The changes' answers the host heard, with their reasons copied. */
static struct kl_backend_change_answer test_answers[TEST_ANSWERS];
static char test_reasons[TEST_ANSWERS][64];
static unsigned test_answer_count;

/* What the host does from inside session_change: 1 to confirm with the answer's id. */
static unsigned test_confirm_inside;
static int test_confirm_status;

/* The other requests' answers the host heard. */
static unsigned test_session_request;
static int test_session_error;
static unsigned test_session_count;

/* 1 to refuse the next write of the backend for want of memory. */
static unsigned test_write_short;

static void check(int condition, const char *what, ...) __attribute__((format(printf, 2, 3)));
static void test_secure_pin(void);
static void test_recovery(void);

ssize_t __real_write(int descriptor, const void *bytes, size_t size);

/* Refuses the backend's write once when asked to, as a socket without memory does. */
ssize_t
__wrap_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	if (test_write_short && descriptor == test_backend.options.session_descriptor) {
		test_write_short = 0U;
		errno = ENOBUFS;
		return -1;
	}
	return __real_write(descriptor, bytes, size);
}

/* Stands in for sharing-zedbsd.c: no SERVICE is asked here. */
int
kl_backend_sharing_take(
	struct kl_backend *backend,
	const char *line)
{
	(void)backend;
	(void)line;
	return 0;
}

int
kl_backend_sharing_take_rdp(
	struct kl_backend *backend,
	const char *line)
{
	(void)backend;
	(void)line;
	return 0;
}

int
kl_backend_sharing_take_rdp_user(
	struct kl_backend *backend,
	const char *line)
{
	(void)backend;
	(void)line;
	return 0;
}

/* Records one check. */
static void
check(
	int condition,
	const char *what,
	...)
{
	va_list arguments;

	if (condition) {
		test_passed++;
		return;
	}
	test_failed++;
	va_start(arguments, what);
	fprintf(stderr, "FAIL: ");
	vfprintf(stderr, what, arguments);
	fprintf(stderr, "\n");
	va_end(arguments);
}

/* The host's session_change: records the answer, and answers it from inside when asked to. */
static void
host_change(
	void *data,
	const struct kl_backend_change_answer *answer)
{
	(void)data;
	if (test_answer_count >= TEST_ANSWERS)
		return;
	test_answers[test_answer_count] = *answer;
	test_reasons[test_answer_count][0] = '\0';
	if (answer->reason != NULL)
		snprintf(test_reasons[test_answer_count], sizeof(test_reasons[0]), "%s", answer->reason);
	test_answer_count++;
	if (test_confirm_inside) {
		test_confirm_inside = 0U;
		test_confirm_status = kl_backend_session_confirm(&test_backend, answer->id, KL_BACKEND_STYLE_PIN, "4321");
	}
}

/* The host's session_answer: records the other requests' answers. */
static void
host_answer(
	void *data,
	unsigned request,
	int error)
{
	(void)data;
	test_session_request = request;
	test_session_error = error;
	test_session_count++;
}

/* Starts a fresh backend on a fresh socket pair, as a session's compositor. */
static void
fresh(
	void)
{
	int pair[2];
	int flags;

	if (test_peer >= 0)
		close(test_peer);
	if (test_backend.options.session_descriptor > 0 && !test_backend.session_gone)
		close(test_backend.options.session_descriptor);
	memset(&test_backend, 0, sizeof(test_backend));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
		perror("socketpair");
		exit(2);
	}
	flags = fcntl(pair[0], F_GETFL);
	fcntl(pair[0], F_SETFL, flags | O_NONBLOCK);
	test_backend.options.greeter_descriptor = -1;
	test_backend.options.session_descriptor = pair[0];
	test_backend.options.seat_descriptor = -1;
	test_backend.host.session_change = host_change;
	test_backend.host.session_answer = host_answer;
	test_backend.events_descriptor = -1;
	test_peer = pair[1];
	test_answer_count = 0;
	test_confirm_inside = 0;
	test_confirm_status = -1;
	test_session_count = 0;
	test_session_request = 0;
	test_session_error = 0;
	test_write_short = 0;
}

/* Reads all the backend has written to sessiond (nothing is "" at once). */
static const char *
peer_read(
	void)
{
	static char text[2048];
	struct pollfd entry;
	size_t used;
	ssize_t got;

	used = 0;
	for (;;) {
		entry.fd = test_peer;
		entry.events = POLLIN;
		entry.revents = 0;
		if (poll(&entry, 1, 0) <= 0)
			break;
		got = recv(test_peer, text + used, sizeof(text) - 1 - used, MSG_DONTWAIT);
		if (got <= 0)
			break;
		used += (size_t)got;
	}
	text[used] = '\0';
	return text;
}

/* Writes what sessiond says and lets the backend read it. */
static void
say(
	const char *text)
{
	if (__real_write(test_peer, text, strlen(text)) != (ssize_t)strlen(text)) {
		perror("write");
		exit(2);
	}
	kl_backend_session_tick(&test_backend, 1000);
}

/* Tells whether the backend's memory holds text. */
static int
backend_holds(
	const char *text)
{
	return memmem(&test_backend, sizeof(test_backend), text, strlen(text)) != NULL;
}

/* Begins a change and drops what it wrote. */
static void
begin(
	void)
{
	int status;

	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == 0, "begin: %d", status);
	(void)peer_read();
}

/* The lines of the four requests, and their refusals. */
static void
test_requests(
	void)
{
	static const struct {
		unsigned origin;
		unsigned what;
		const char *line;
	} changes[] = {
		{ KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN, "CHANGE - pin\n" },
		{ KL_BACKEND_ORIGIN_STALE, KL_BACKEND_CHANGE_SECURE_PIN, "CHANGE stale secure-pin\n" },
		{ KL_BACKEND_ORIGIN_OTHER_PROGRAM, KL_BACKEND_CHANGE_SECURE_PIN_CHANGED, "CHANGE other-program secure-pin-changed\n" }
	};
	char longest[258];
	const char *sent;
	size_t index;
	int status;

	fresh();
	for (index = 0; index < sizeof(changes) / sizeof(changes[0]); index++) {
		status = kl_backend_session_change(&test_backend, changes[index].origin, changes[index].what);
		sent = peer_read();
		check(status == 0 && strcmp(sent, changes[index].line) == 0, "change %zu: %d '%s'", index, status, sent);
		say("CHANGE FAIL canceled\n");
	}

	/* Unknown values send nothing. */
	fresh();
	status = kl_backend_session_change(&test_backend, 3U, KL_BACKEND_CHANGE_PIN);
	check(status == EINVAL, "origin 3: %d", status);
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, 0U);
	check(status == EINVAL, "what 0: %d", status);
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, 4U);
	check(status == EINVAL, "what 4: %d", status);
	sent = peer_read();
	check(sent[0] == '\0', "unknown values sent '%s'", sent);

	/* One change at a time. */
	begin();
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == EBUSY, "second change: %d", status);
	check(peer_read()[0] == '\0', "second change sent a line");

	/* No answer before a question. */
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOENT, "confirm before ASK: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "123456", NULL);
	check(status == ENOENT, "give before NEED: %d", status);
	status = kl_backend_session_confirm(&test_backend, 0U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOENT, "confirm id 0: %d", status);
	check(peer_read()[0] == '\0', "an answer before a question sent");

	/* Secrets and styles that are not ones. */
	say("ASK 7 pin password recovery\n");
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_KEY, "1234");
	check(status == EINVAL, "confirm with a key: %d", status);
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "");
	check(status == EINVAL, "confirm empty: %d", status);
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "12\n34");
	check(status == EINVAL, "confirm with a line end: %d", status);
	memset(longest, 'a', sizeof(longest) - 1);
	longest[sizeof(longest) - 1] = '\0';
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PASSWORD, longest);
	check(status == EINVAL, "confirm too long: %d", status);
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PASSWORD, NULL);
	check(status == EINVAL, "confirm NULL: %d", status);
	status = kl_backend_session_confirm(&test_backend, 8U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOENT, "confirm another id: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "123456", NULL);
	check(status == ENOENT, "give for an ASK: %d", status);
	check(peer_read()[0] == '\0', "a refused answer sent");

	/* The answer, once; the secret does not stay. */
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PASSWORD, "hunter2secret");
	sent = peer_read();
	check(status == 0 && strcmp(sent, "CONFIRM 7 password\nhunter2secret\n") == 0, "confirm: %d '%s'", status, sent);
	check(!backend_holds("hunter2secret"), "the password stayed");
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PASSWORD, "hunter2secret");
	check(status == ENOENT, "confirm twice: %d", status);
	say("AGAIN 7 bad-secret pin recovery\n");
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_RECOVERY, "ABCD-EFGH");
	sent = peer_read();
	check(status == 0 && strcmp(sent, "CONFIRM 7 recovery\nABCD-EFGH\n") == 0, "confirm recovery: %d '%s'", status, sent);

	/* The new PIN, alone and with a password. */
	say("NEED 7 pin\n");
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOENT, "confirm for a NEED: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "", NULL);
	check(status == EINVAL, "give empty: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "123456", "");
	check(status == EINVAL, "give an empty password: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "123456", longest);
	check(status == EINVAL, "give a long password: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, NULL, NULL);
	check(status == EINVAL, "give NULL: %d", status);
	status = kl_backend_session_give(&test_backend, 9U, "123456", NULL);
	check(status == ENOENT, "give another id: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "864209", NULL);
	sent = peer_read();
	check(status == 0 && strcmp(sent, "GIVE 7 pin\n864209\n") == 0, "give pin: %d '%s'", status, sent);
	check(!backend_holds("864209"), "the PIN stayed");
	status = kl_backend_session_give(&test_backend, 7U, "864209", NULL);
	check(status == ENOENT, "give twice: %d", status);
	say("NEED 7 account\n");
	status = kl_backend_session_give(&test_backend, 7U, "135790", "newpassword9");
	sent = peer_read();
	check(status == 0 && strcmp(sent, "GIVE 7 account\n135790\nnewpassword9\n") == 0, "give account: %d '%s'", status, sent);
	check(!backend_holds("135790") && !backend_holds("newpassword9"), "the account's secrets stayed");

	/* Cancel: the change goes on until its end comes. */
	status = kl_backend_session_change_cancel(&test_backend);
	sent = peer_read();
	check(status == 0 && strcmp(sent, "CHANGE CANCEL\n") == 0, "cancel: %d '%s'", status, sent);
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == EBUSY, "change after cancel: %d", status);
	say("CHANGE FAIL canceled\n");
	status = kl_backend_session_change_cancel(&test_backend);
	check(status == ENOENT, "cancel without a change: %d", status);
	check(peer_read()[0] == '\0', "a cancel without a change sent");
}

/* The words of sessiond. */
static void
test_answers_read(
	void)
{
	static const struct {
		const char *word;
		int error;
	} failures[] = {
		{ "canceled", ECANCELED },
		{ "busy", EBUSY },
		{ "locked", EBUSY },
		{ "internal", EIO },
		{ "bad-secret", EACCES },
		{ "no-chip", EACCES }
	};
	const struct kl_backend_change_answer *answer;
	char line[64];
	size_t index;
	int status;

	/* ASK: the ways as bits, the first known first; unknown ones skipped. */
	fresh();
	begin();
	say("ASK 7 pin password\n");
	answer = &test_answers[0];
	check(test_answer_count == 1 && answer->kind == KL_BACKEND_CHANGE_ASK && answer->id == 7U &&
	    answer->styles == (KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_PASSWORD) && answer->first == KL_BACKEND_STYLE_PIN, "ASK: count %u kind %u id %u styles %u first %u", test_answer_count, answer->kind, answer->id, answer->styles, answer->first);
	check(test_reasons[0][0] == '\0', "ASK reason '%s'", test_reasons[0]);
	say("AGAIN 7 bad-secret face recovery password\n");
	answer = &test_answers[1];
	check(test_answer_count == 2 && answer->kind == KL_BACKEND_CHANGE_AGAIN && answer->id == 7U &&
	    answer->styles == (KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PASSWORD) && answer->first == KL_BACKEND_STYLE_RECOVERY, "AGAIN: count %u styles %u first %u", test_answer_count, answer->styles, answer->first);
	check(strcmp(test_reasons[1], "bad-secret") == 0, "AGAIN reason '%s'", test_reasons[1]);
	say("NEED 4294967295 pin\n");
	answer = &test_answers[2];
	check(test_answer_count == 3 && answer->kind == KL_BACKEND_CHANGE_NEED && answer->id == 4294967295U && answer->account == 0U, "NEED pin: count %u id %u account %u", test_answer_count, answer->id, answer->account);
	say("NEED 7 account\n");
	answer = &test_answers[3];
	check(test_answer_count == 4 && answer->kind == KL_BACKEND_CHANGE_NEED && answer->account == 1U, "NEED account: count %u account %u", test_answer_count, answer->account);

	/* CHANGE ERROR and lines that do not read say nothing; the change goes on. */
	say("CHANGE ERROR\n");
	say("ASK 0 pin\n");
	say("ASK 4294967296 pin\n");
	say("ASK x pin\n");
	say("ASK 7\n");
	say("ASK 7 face\n");
	say("ASKED 7 pin\n");
	say("AGAIN 7 bad-secret\n");
	say("AGAIN 7\n");
	say("NEED 7\n");
	say("NEED 7 both\n");
	say("NEED 0 pin\n");
	say("CHANGE FAIL\n");
	say("CHANGE MAYBE\n");
	check(test_answer_count == 4, "lines that do not read answered: %u", test_answer_count);
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == EBUSY, "the change ended by a broken line: %d", status);

	/* DONE. */
	say("CHANGE OK\n");
	answer = &test_answers[4];
	check(test_answer_count == 5 && answer->kind == KL_BACKEND_CHANGE_DONE && test_reasons[4][0] == '\0', "CHANGE OK: count %u kind %u", test_answer_count, answer->kind);
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOENT, "confirm after DONE: %d", status);
	status = kl_backend_session_change_cancel(&test_backend);
	check(status == ENOENT, "cancel after DONE: %d", status);

	/* Lines without a change are nobody's (ASKED above was left to the other requests, of which none was asked). */
	test_answer_count = 0;
	test_session_count = 0;
	say("ASK 7 pin\n");
	say("NEED 7 pin\n");
	say("CHANGE OK\n");
	say("CHANGE FAIL canceled\n");
	check(test_answer_count == 0 && test_session_count == 0, "lines without a change: %u %u", test_answer_count, test_session_count);

	/* Each FAIL word. */
	for (index = 0; index < sizeof(failures) / sizeof(failures[0]); index++) {
		fresh();
		begin();
		snprintf(line, sizeof(line), "CHANGE FAIL %s\n", failures[index].word);
		say(line);
		answer = &test_answers[0];
		check(test_answer_count == 1 && answer->kind == KL_BACKEND_CHANGE_FAILED && answer->error == failures[index].error &&
		    strcmp(test_reasons[0], failures[index].word) == 0, "FAIL %s: count %u error %d reason '%s'", failures[index].word, test_answer_count, answer->error, test_reasons[0]);
		status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
		check(status == 0, "FAIL %s did not end the change: %d", failures[index].word, status);
	}

	/* A long word is cut to 31 bytes. */
	fresh();
	begin();
	say("CHANGE FAIL abcdefghijklmnopqrstuvwxyz0123456789\n");
	check(test_answer_count == 1 && strlen(test_reasons[0]) == 31, "long reason '%s'", test_reasons[0]);
}

/* How the lines come: together, cut, mixed with others, answered from inside, and the manager's end. */
static void
test_flow(
	void)
{
	const char *sent;
	int status;

	/* Two lines in one write, and a line cut in two. */
	fresh();
	begin();
	say("ASK 7 pin\nCHANGE FAIL canceled\n");
	check(test_answer_count == 2 && test_answers[0].kind == KL_BACKEND_CHANGE_ASK && test_answers[1].kind == KL_BACKEND_CHANGE_FAILED, "two lines: %u", test_answer_count);
	fresh();
	begin();
	say("AS");
	check(test_answer_count == 0, "half a line answered");
	say("K 7 pin\n");
	check(test_answer_count == 1 && test_answers[0].id == 7U, "the whole line: %u", test_answer_count);

	/* The change's lines answer no other request, and the others' lines no change. */
	fresh();
	status = kl_backend_session_unlock(&test_backend, KL_BACKEND_STYLE_PASSWORD, "unlockpw");
	check(status == 0, "unlock: %d", status);
	(void)peer_read();
	begin();
	say("ASK 7 pin\nADMIN SHOW 9 consent\nNEED 7 pin\n");
	check(test_session_count == 0 && test_answer_count == 2, "the change's lines answered the unlock: %u %u", test_session_count, test_answer_count);
	say("OK\n");
	check(test_session_count == 1 && test_session_request == KL_BACKEND_SESSION_UNLOCK && test_session_error == 0 && test_answer_count == 2, "the unlock's OK: %u %u %d", test_session_count, test_session_request, test_session_error);
	say("CHANGE OK\n");
	check(test_session_count == 1 && test_answer_count == 3 && test_answers[2].kind == KL_BACKEND_CHANGE_DONE, "CHANGE OK: %u %u", test_session_count, test_answer_count);

	/* A question answered from inside session_change. */
	fresh();
	begin();
	test_confirm_inside = 1U;
	say("ASK 11 pin\n");
	sent = peer_read();
	check(test_confirm_status == 0 && strcmp(sent, "CONFIRM 11 pin\n4321\n") == 0, "confirm inside: %d '%s'", test_confirm_status, sent);
	status = kl_backend_session_confirm(&test_backend, 11U, KL_BACKEND_STYLE_PIN, "4321");
	check(status == ENOENT, "confirm again after the inside one: %d", status);

	/* Without memory the lines are kept and sent later; then nothing of the secret stays. */
	fresh();
	begin();
	say("NEED 7 pin\n");
	test_write_short = 1U;
	status = kl_backend_session_give(&test_backend, 7U, "975310", NULL);
	check(status == 0 && peer_read()[0] == '\0', "give without memory: %d", status);
	kl_backend_session_tick(&test_backend, 2000);
	kl_backend_session_tick(&test_backend, 3000);
	sent = peer_read();
	check(strcmp(sent, "GIVE 7 pin\n975310\n") == 0, "give sent later: '%s'", sent);
	check(!backend_holds("975310"), "the kept PIN stayed");

	/* The manager goes: a change under way fails, without one nothing is said. */
	fresh();
	begin();
	say("ASK 7 pin\n");
	close(test_peer);
	test_peer = -1;
	kl_backend_session_tick(&test_backend, 1000);
	check(test_answer_count == 2 && test_answers[1].kind == KL_BACKEND_CHANGE_FAILED && test_answers[1].error == EPIPE && test_reasons[1][0] == '\0', "manager gone: %u", test_answer_count);
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == ENOTSUP, "change without a manager: %d", status);
	status = kl_backend_session_confirm(&test_backend, 7U, KL_BACKEND_STYLE_PIN, "1234");
	check(status == ENOTSUP, "confirm without a manager: %d", status);
	status = kl_backend_session_give(&test_backend, 7U, "123456", NULL);
	check(status == ENOTSUP, "give without a manager: %d", status);
	status = kl_backend_session_change_cancel(&test_backend);
	check(status == ENOTSUP, "cancel without a manager: %d", status);
	fresh();
	close(test_peer);
	test_peer = -1;
	kl_backend_session_tick(&test_backend, 1000);
	check(test_answer_count == 0, "manager gone without a change: %u", test_answer_count);

	/* The login screen changes nothing. */
	fresh();
	test_backend.options.greeter_descriptor = test_backend.options.session_descriptor;
	test_backend.options.session_descriptor = -1;
	status = kl_backend_session_change(&test_backend, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == ENOTSUP, "change on the login screen: %d", status);
	check(peer_read()[0] == '\0', "the login screen sent a change");
	close(test_backend.options.greeter_descriptor);
	test_backend.options.greeter_descriptor = -1;

	/* No backend. */
	status = kl_backend_session_change(NULL, KL_BACKEND_ORIGIN_PERSON, KL_BACKEND_CHANGE_PIN);
	check(status == EINVAL, "change NULL: %d", status);
	status = kl_backend_session_change_cancel(NULL);
	check(status == EINVAL, "cancel NULL: %d", status);
}

/* The styles and what is enrolled, with a Secure PIN. */
static void
test_secure_pin(
	void)
{
	static const struct {
		const char *line;
		unsigned pin;
	} enrolled[] = {
		{ "ENROLLED pin=0 fido2=0 key-pin=1 key-touch=1 methods=7\n", KL_BACKEND_PIN_NONE },
		{ "ENROLLED pin=1 fido2=0 key-pin=1 key-touch=1 methods=7\n", KL_BACKEND_PIN_SET },
		{ "ENROLLED pin=3 fido2=0 key-pin=1 key-touch=1 methods=7\n", KL_BACKEND_PIN_SECURE },
		{ "ENROLLED pin=7 fido2=0 key-pin=1 key-touch=1 methods=7\n", KL_BACKEND_PIN_SET }
	};
	static const struct {
		const char *line;
		unsigned styles;
	} styles[] = {
		{ "STYLES password secure-pin fido2\n",
		  KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN | KL_BACKEND_STYLE_KEY },
		{ "STYLES secure-pin\n", KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN },
		{ "STYLES password pin\n", KL_BACKEND_STYLE_PASSWORD | KL_BACKEND_STYLE_PIN },
		{ "STYLES recovery secure-pin fido2\n",
		  KL_BACKEND_STYLE_RECOVERY | KL_BACKEND_STYLE_PIN | KL_BACKEND_STYLE_SECURE_PIN | KL_BACKEND_STYLE_KEY },
		{ "STYLES recovery\n", KL_BACKEND_STYLE_RECOVERY }
	};
	unsigned got;
	unsigned pin;
	unsigned keys;
	size_t index;
	int status;

	/* A secure-pin is a PIN that is the Secure PIN. */
	for (index = 0U; index < sizeof(styles) / sizeof(styles[0]); index++) {
		fresh();
		status = kl_backend_session_styles(&test_backend, NULL);
		check(status == 0, "styles %zu: %d", index, status);
		(void)peer_read();
		say(styles[index].line);
		got = kl_backend_session_styles_get(&test_backend);
		check(got == styles[index].styles, "styles %zu: %u", index, got);
	}

	/* pin=3 is the Secure PIN; any other number but 0 is a PIN. */
	for (index = 0U; index < sizeof(enrolled) / sizeof(enrolled[0]); index++) {
		fresh();
		status = kl_backend_session_enrolled(&test_backend);
		check(status == 0, "enrolled %zu: %d", index, status);
		(void)peer_read();
		say(enrolled[index].line);
		kl_backend_session_enrolled_get(&test_backend, &pin, &keys);
		check(pin == enrolled[index].pin, "enrolled %zu: pin %u", index, pin);
	}
}

/* The recovery code of an account without a password goes to sessiond by its word, at an unlock and at a login. */
static void
test_recovery(
	void)
{
	const char *sent;
	int status;

	/* The lock screen's unlock, the code as it was typed. */
	fresh();
	status = kl_backend_session_unlock(&test_backend, KL_BACKEND_STYLE_RECOVERY, "abcd-1234 efgh");
	sent = peer_read();
	check(status == 0 && strcmp(sent, "UNLOCK recovery\nabcd-1234 efgh\n") == 0, "unlock recovery: %d '%s'", status, sent);
	check(!backend_holds("abcd-1234 efgh"), "the code stayed");

	/* The login screen's login. */
	fresh();
	test_backend.options.greeter_descriptor = test_backend.options.session_descriptor;
	test_backend.options.session_descriptor = -1;
	status = kl_backend_session_authenticate(&test_backend, "alice", KL_BACKEND_STYLE_RECOVERY, "ABCD-1234");
	sent = peer_read();
	check(status == 0 && strcmp(sent, "AUTH alice recovery\nABCD-1234\n") == 0, "login recovery: %d '%s'", status, sent);
	close(test_backend.options.greeter_descriptor);
	test_backend.options.greeter_descriptor = -1;
}

int
main(
	void)
{
	test_requests();
	test_answers_read();
	test_flow();
	test_secure_pin();
	test_recovery();
	printf("keiland-backend-change-host-test: %u checks, %u failed\n", test_passed + test_failed, test_failed);
	return test_failed != 0;
}
