/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of sessiond's changes for the person at the screen
 * (userland/desktop/sessiond/confirm.c with auth.c and a passkey of the
 * test's own, a script the .sh writes): the lines on a socket pair, as the
 * session's compositor sends them, and what comes back.  Each scenario runs
 * in a child of its own, so that no count, time or ID of one is another's.
 */

#include "userland/desktop/sessiond/confirm.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <shadow.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* How long one answer is waited for (milliseconds): longer than the longest delay of a wrong secret here. */
#define TEST_WAIT_MS		20000LL

/* The files the passkey of the test reads and writes. */
#define TEST_STYLES_PATH	TEST_DIRECTORY "/styles"
#define TEST_SETPIN_PATH	TEST_DIRECTORY "/setpin"
#define TEST_STARTED_PATH	TEST_DIRECTORY "/started"

/* One end of a socket pair as the compositor holds it, and the bytes read but not yet taken. */
struct test_channel {
	int peer;
	char text[4096];
	size_t used;
};

/*
 * A session under test: its change, the other exchange of the session (the
 * lock screen's UNLOCK), their channels, and the ID of the last ASK.
 */
struct test_stage {
	struct sessiond_confirm confirm;
	struct sessiond_exchange session;
	struct test_channel changes;
	struct test_channel unlocks;
	unsigned id;
};

/* The checks that failed, the log sessiond wrote, and the shadow field of the account. */
static int failures;
static char test_log[65536];
static size_t test_log_used;
static const char *test_shadow = "$6$salt$hash";
static struct sessiond_account test_owner;

static void check(int condition, const char *what);
static void file_put(const char *path, const char *text);
static int file_says(const char *path, const char *text);
static void log_add(const char *format, va_list arguments);
static void stage_open(struct test_stage *stage);
static void pump(struct test_stage *stage);
static int channel_line(struct test_stage *stage, struct test_channel *channel, char *line, size_t size, long long wait_ms);
static void expect_line(struct test_stage *stage, const char *wanted);
static void expect_ask(struct test_stage *stage, const char *styles);
static void expect_again(struct test_stage *stage, const char *reason, const char *styles);
static void expect_need(struct test_stage *stage, const char *what);
static void expect_quiet(struct test_stage *stage, long long wait_ms);
static void say(struct test_stage *stage, const char *text, int locked, int wanted);
static void secret(struct test_stage *stage, const char *text);
static void confirm_with(struct test_stage *stage, const char *style, const char *text);
static void give_pin(struct test_stage *stage, const char *pin);
static void unlock(struct test_stage *stage);
static void settle(struct test_stage *stage);
static void expect_clean(struct test_stage *stage);
static void wait_started(struct test_stage *stage);
static void test_change(void);
static void test_recent(void);
static void test_origins(void);
static void test_again(void);
static void test_pin_off(void);
static void test_bad_lines(void);
static void test_secret_lines(void);
static void test_busy_and_locked(void);
static void test_cancel(void);
static void test_running(void);
static void test_cancel_collecting(void);
static void test_delay_busy(void);
static void test_expiry(void);
static void test_unlock_alongside(void);
static void test_recent_unchanged(void);
static void test_no_password(void);
static void test_refusals(void);
static void test_tries_kept(void);

/* sessiond's own (main.c), for the test. */
long long
sessiond_milliseconds(void)
{
	struct timespec now;

	/* The monotonic clock, in milliseconds. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + now.tv_nsec / 1000000L;
}

void
sessiond_log(
	const char *format,
	...)
{
	va_list arguments;

	/* Kept for the checks, and told on standard error. */
	va_start(arguments, format);
	log_add(format, arguments);
	va_end(arguments);
}

/* syslog, kept with the rest of the log. */
void
syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;

	va_start(arguments, format);
	log_add(format, arguments);
	va_end(arguments);
}

/* The account's shadow line, as the scenario sets it. */
int
getspnam_r(
	const char *name,
	struct spwd *result_buf,
	char *buffer,
	size_t buflen,
	struct spwd **result)
{
	(void)name;

	memset(result_buf, 0, sizeof(*result_buf));
	snprintf(buffer, buflen, "%s", test_shadow);
	result_buf->sp_pwdp = buffer;
	*result = result_buf;
	return 0;
}

int
main(void)
{
	static void (*const scenarios[])(void) = {
		test_change, test_recent, test_origins, test_again, test_pin_off, test_bad_lines, test_secret_lines,
		test_busy_and_locked, test_cancel, test_running, test_cancel_collecting, test_delay_busy, test_expiry,
		test_unlock_alongside, test_recent_unchanged, test_no_password, test_refusals, test_tries_kept,
	};
	struct passwd *found;
	unsigned index;
	unsigned failed;
	pid_t child;
	int status;
	int error;

	/* The account under test is the test's own (the passkey of the test answers its user ID). */
	found = NULL;
	error = getpwuid_r(getuid(), &test_owner.passwd, test_owner.buffer, sizeof(test_owner.buffer), &found);
	if (error != 0 || found == NULL) {
		printf("sessiond-confirm-host-test: FAIL (no account)\n");
		return 1;
	}

	/* Each scenario, with no PIN's try kept from another. */
	failed = 0U;
	for (index = 0U; index < sizeof(scenarios) / sizeof(scenarios[0]); index++) {
		file_put(SESSIOND_PIN_TRIES_PATH, "");
		file_put(TEST_STYLES_PATH, "password,pin");
		file_put(TEST_SETPIN_PATH, "");
		file_put(TEST_STARTED_PATH, "");
		fflush(stdout);
		child = fork();
		if (child == 0) {
			scenarios[index]();
			fflush(stdout);
			_exit(failures != 0);
		}

		/* The scenario's result. */
		status = 1;
		if (child > 0)
			(void)waitpid(child, &status, 0);
		if (child < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			printf("FAIL scenario %u\n", index + 1U);
			failed++;
		}
	}

	/* The result. */
	if (failed != 0U) {
		printf("sessiond-confirm-host-test: FAIL (%u scenarios)\n", failed);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("sessiond-confirm-host-test: PASS\n");
	return 0;
}

static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;
	printf("FAIL %s\n", what);
	failures++;
}

/* Writes a file whole. */
static void
file_put(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL open %s\n", path);
		failures++;
		return;
	}
	fputs(text, file);
	fclose(file);
}

/* Tells whether a file's text is the given one. */
static int
file_says(
	const char *path,
	const char *text)
{
	char read_back[1024];
	size_t length;
	FILE *file;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	fclose(file);
	read_back[length] = '\0';
	return strcmp(read_back, text) == 0;
}

/* Keeps one line of the log and tells it on standard error. */
static void
log_add(
	const char *format,
	va_list arguments)
{
	int length;

	if (test_log_used + 2U >= sizeof(test_log))
		return;
	length = vsnprintf(test_log + test_log_used, sizeof(test_log) - test_log_used - 1U, format, arguments);
	if (length < 0)
		return;
	fprintf(stderr, "%s\n", test_log + test_log_used);
	test_log_used += strlen(test_log + test_log_used);
	test_log[test_log_used++] = '\n';
	test_log[test_log_used] = '\0';
}

/* A session with its change and its own exchange, each on a socket pair. */
static void
stage_open(
	struct test_stage *stage)
{
	int changes[2];
	int unlocks[2];

	memset(stage, 0, sizeof(*stage));
	check(socketpair(AF_UNIX, SOCK_STREAM, 0, changes) == 0, "socketpair");
	check(socketpair(AF_UNIX, SOCK_STREAM, 0, unlocks) == 0, "socketpair");
	(void)fcntl(changes[1], F_SETFL, O_NONBLOCK);
	(void)fcntl(unlocks[1], F_SETFL, O_NONBLOCK);
	stage->changes.peer = changes[1];
	stage->unlocks.peer = unlocks[1];
	sessiond_confirm_init(&stage->confirm, changes[0], &test_owner);
	sessiond_exchange_init(&stage->session, unlocks[0], &test_owner, NULL);
}

/* One pass of sessiond's loop, and a short wait. */
static void
pump(
	struct test_stage *stage)
{
	struct timespec pause;

	sessiond_exchange_tick(&stage->session);
	sessiond_confirm_tick(&stage->confirm);
	pause.tv_sec = 0;
	pause.tv_nsec = 5000000L;
	(void)nanosleep(&pause, NULL);
}

/* Takes the next line of a channel, running the loop until it comes.  Returns 1 with a line. */
static int
channel_line(
	struct test_stage *stage,
	struct test_channel *channel,
	char *line,
	size_t size,
	long long wait_ms)
{
	long long deadline;
	ssize_t count;
	char *end;
	size_t length;

	deadline = sessiond_milliseconds() + wait_ms;
	for (;;) {
		end = memchr(channel->text, '\n', channel->used);
		if (end != NULL) {
			length = (size_t)(end - channel->text);
			snprintf(line, size, "%.*s", (int)length, channel->text);
			memmove(channel->text, end + 1, channel->used - length - 1U);
			channel->used -= length + 1U;
			return 1;
		}
		if (sessiond_milliseconds() >= deadline)
			return 0;
		pump(stage);
		count = read(channel->peer, channel->text + channel->used, sizeof(channel->text) - channel->used);
		if (count > 0)
			channel->used += (size_t)count;
	}
}

/* The change's next line is the given one. */
static void
expect_line(
	struct test_stage *stage,
	const char *wanted)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	got = channel_line(stage, &stage->changes, line, sizeof(line), TEST_WAIT_MS);
	if (got && strcmp(line, wanted) == 0)
		return;
	printf("FAIL answer \"%s\", wanted \"%s\"\n", got ? line : "(none)", wanted);
	failures++;
}

/* An ASK with the given ways and a new ID. */
static void
expect_ask(
	struct test_stage *stage,
	const char *styles)
{
	char line[SESSIOND_LINE_MAX];
	char wanted[SESSIOND_LINE_MAX];
	unsigned id;
	int got;

	id = 0U;
	got = channel_line(stage, &stage->changes, line, sizeof(line), TEST_WAIT_MS);
	if (got)
		(void)sscanf(line, "ASK %u", &id);
	snprintf(wanted, sizeof(wanted), "ASK %u %s", id, styles);
	if (!got || id == 0U || strcmp(line, wanted) != 0) {
		printf("FAIL answer \"%s\", wanted \"ASK id %s\"\n", got ? line : "(none)", styles);
		failures++;
		return;
	}
	check(id != stage->id, "a change has a new ID");
	stage->id = id;
}

/* An AGAIN of the change under way. */
static void
expect_again(
	struct test_stage *stage,
	const char *reason,
	const char *styles)
{
	char wanted[SESSIOND_LINE_MAX];

	snprintf(wanted, sizeof(wanted), "AGAIN %u %s %s", stage->id, reason, styles);
	expect_line(stage, wanted);
}

/* A NEED; one that comes without an ASK brings the ID. */
static void
expect_need(
	struct test_stage *stage,
	const char *what)
{
	char line[SESSIOND_LINE_MAX];
	char wanted[SESSIOND_LINE_MAX];
	unsigned id;
	int got;

	id = 0U;
	got = channel_line(stage, &stage->changes, line, sizeof(line), TEST_WAIT_MS);
	if (got)
		(void)sscanf(line, "NEED %u", &id);
	snprintf(wanted, sizeof(wanted), "NEED %u %s", id, what);
	if (!got || id == 0U || strcmp(line, wanted) != 0) {
		printf("FAIL answer \"%s\", wanted \"NEED id %s\"\n", got ? line : "(none)", what);
		failures++;
		return;
	}
	stage->id = id;
}

/* Nothing comes on the change's channel. */
static void
expect_quiet(
	struct test_stage *stage,
	long long wait_ms)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	got = channel_line(stage, &stage->changes, line, sizeof(line), wait_ms);
	if (!got)
		return;
	printf("FAIL unwanted answer \"%s\"\n", line);
	failures++;
}

/* A line of the session, which the change takes (wanted 1) or leaves as it was (0). */
static void
say(
	struct test_stage *stage,
	const char *text,
	int locked,
	int wanted)
{
	char line[SESSIOND_LINE_MAX];
	int taken;

	snprintf(line, sizeof(line), "%s", text);
	taken = sessiond_confirm_take(&stage->confirm, line, locked);
	if (taken != wanted) {
		printf("FAIL line \"%s\" taken %d, wanted %d\n", text, taken, wanted);
		failures++;
	}
	if (!wanted)
		check(strcmp(line, text) == 0, "a line left is as it was");
}

/* A secret's line, which is taken and erased. */
static void
secret(
	struct test_stage *stage,
	const char *text)
{
	char line[SESSIOND_LINE_MAX];
	size_t index;
	size_t length;
	int taken;

	snprintf(line, sizeof(line), "%s", text);
	length = strlen(line);
	taken = sessiond_confirm_take(&stage->confirm, line, 0);
	check(taken == 1, "a secret's line is the change's");
	for (index = 0U; index < length; index++)
		check(line[index] == '\0', "a secret's line is erased");
}

/* The answer to an ASK or an AGAIN. */
static void
confirm_with(
	struct test_stage *stage,
	const char *style,
	const char *text)
{
	char line[SESSIOND_LINE_MAX];

	snprintf(line, sizeof(line), "CONFIRM %u %s", stage->id, style);
	say(stage, line, 0, 1);
	secret(stage, text);
}

/* The answer to a NEED pin. */
static void
give_pin(
	struct test_stage *stage,
	const char *pin)
{
	char line[SESSIOND_LINE_MAX];

	snprintf(line, sizeof(line), "GIVE %u pin", stage->id);
	say(stage, line, 0, 1);
	secret(stage, pin);
}

/* The person unlocks the screen with the password, which starts the time when nothing is asked. */
static void
unlock(
	struct test_stage *stage)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	snprintf(line, sizeof(line), "UNLOCK password");
	check(sessiond_exchange_line(&stage->session, line) == 1, "UNLOCK taken");
	snprintf(line, sizeof(line), "right-password");
	check(sessiond_exchange_line(&stage->session, line) == 1, "UNLOCK's secret taken");
	got = channel_line(stage, &stage->unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strcmp(line, "OK") == 0, "unlocked");
}

/* Runs the loop until the change's exchange has nothing left. */
static void
settle(
	struct test_stage *stage)
{
	long long deadline;
	int busy;

	deadline = sessiond_milliseconds() + TEST_WAIT_MS;
	busy = 1;
	while (busy && sessiond_milliseconds() < deadline) {
		pump(stage);
		busy = sessiond_exchange_busy(&stage->confirm.exchange);
	}
	check(!busy, "the change's exchange ends");
	pump(stage);
}

/* After a change's end nothing of it is left, and no secret is in the log. */
static void
expect_clean(
	struct test_stage *stage)
{
	static const char *const secrets[] = {
		"right-", "wrong-", "918273", "pw-secret", "term-ok", "term-silent", "refused-pin",
	};
	static const char zero[sizeof(stage->confirm.lines) + sizeof(stage->confirm.exchange.told)];
	unsigned index;

	settle(stage);
	check(stage->confirm.state == SESSIOND_CONFIRM_NONE, "no change is under way");
	check(memcmp(stage->confirm.lines, zero, sizeof(stage->confirm.lines)) == 0, "the secrets are erased");
	check(memcmp(stage->confirm.exchange.lines, zero, sizeof(stage->confirm.exchange.lines)) == 0, "the request's secrets are erased");
	check(memcmp(stage->confirm.exchange.told, zero, sizeof(stage->confirm.exchange.told)) == 0, "no answer is kept");
	for (index = 0U; index < sizeof(secrets) / sizeof(secrets[0]); index++)
		check(strstr(test_log, secrets[index]) == NULL, "no secret in the log");
}

/* Waits for the passkey of the test to be ready for TERM. */
static void
wait_started(
	struct test_stage *stage)
{
	struct stat status;
	long long deadline;

	deadline = sessiond_milliseconds() + TEST_WAIT_MS;
	while (sessiond_milliseconds() < deadline) {
		if (stat(TEST_STARTED_PATH, &status) == 0 && status.st_size > 0) {
			file_put(TEST_STARTED_PATH, "");
			return;
		}
		pump(stage);
	}
	check(0, "passkey started");
}

/* 1: a change confirmed by the PIN, and made. */
static void
test_change(void)
{
	static struct test_stage stage;
	char wanted[256];

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "right-pin");
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	snprintf(wanted, sizeof(wanted), "set-pin\n%s\n918273\n\n", test_owner.passwd.pw_name);
	check(file_says(TEST_SETPIN_PATH, wanted), "set-pin's fields");
	snprintf(wanted, sizeof(wanted), "change of the pin of %s, confirmed by pin: changed", test_owner.passwd.pw_name);
	check(strstr(test_log, wanted) != NULL, "the change on record");
	expect_clean(&stage);
}

/* 2: just after an unlock nothing is asked. */
static void
test_recent(void)
{
	static struct test_stage stage;
	char wanted[256];

	stage_open(&stage);
	unlock(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	snprintf(wanted, sizeof(wanted), "change of the pin of %s, confirmed by recent sign-in: changed", test_owner.passwd.pw_name);
	check(strstr(test_log, wanted) != NULL, "the change on record");
	expect_clean(&stage);
}

/* 3: a stale request and another program's are confirmed even then. */
static void
test_origins(void)
{
	static struct test_stage stage;

	stage_open(&stage);
	unlock(&stage);
	say(&stage, "CHANGE stale pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	settle(&stage);
	say(&stage, "CHANGE other-program pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 4: a wrong PIN is told after the wait, and the password goes on. */
static void
test_again(void)
{
	static struct test_stage stage;
	long long started;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	started = sessiond_milliseconds();
	confirm_with(&stage, "pin", "wrong-1");
	expect_again(&stage, "bad-secret", "pin password");
	check(sessiond_milliseconds() - started >= 2000LL, "a wrong PIN waits");
	confirm_with(&stage, "password", "right-password");
	expect_need(&stage, "pin");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 5: the fifth wrong PIN takes the PIN away. */
static void
test_pin_off(void)
{
	static struct test_stage stage;
	unsigned index;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	for (index = 0U; index < 4U; index++) {
		confirm_with(&stage, "pin", "wrong-1");
		expect_again(&stage, "bad-secret", "pin password");
	}
	confirm_with(&stage, "pin", "wrong-1");
	expect_again(&stage, "bad-secret", "password");
	confirm_with(&stage, "pin", "right-pin");
	expect_line(&stage, "CHANGE ERROR");
	confirm_with(&stage, "password", "right-password");
	expect_need(&stage, "pin");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 6: broken and unawaited lines take their secrets first and change nothing. */
static void
test_bad_lines(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");

	snprintf(line, sizeof(line), "CONFIRM %u pin", stage.id + 1U);
	say(&stage, line, 0, 1);
	expect_quiet(&stage, 50LL);
	secret(&stage, "right-pin");
	expect_line(&stage, "CHANGE ERROR");

	confirm_with(&stage, "recovery", "right-recovery");
	expect_line(&stage, "CHANGE ERROR");

	say(&stage, "CONFIRM x pin", 0, 1);
	secret(&stage, "right-pin");
	expect_line(&stage, "CHANGE ERROR");

	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE ERROR");

	snprintf(line, sizeof(line), "GIVE %u account", stage.id);
	say(&stage, line, 0, 1);
	secret(&stage, "918273");
	expect_quiet(&stage, 50LL);
	secret(&stage, "pw-secret-new");
	expect_line(&stage, "CHANGE ERROR");

	say(&stage, "CHANGE - nothing", 0, 1);
	expect_line(&stage, "CHANGE ERROR");
	say(&stage, "CHANGE CANCEL now", 0, 1);
	expect_line(&stage, "CHANGE ERROR");

	/* The right lines go on. */
	confirm_with(&stage, "pin", "right-pin");
	expect_need(&stage, "pin");
	snprintf(line, sizeof(line), "GIVE %u account", stage.id);
	say(&stage, line, 0, 1);
	secret(&stage, "918273");
	secret(&stage, "pw-secret-new");
	expect_line(&stage, "CHANGE ERROR");
	snprintf(line, sizeof(line), "GIVE %u pin", stage.id + 1U);
	say(&stage, line, 0, 1);
	secret(&stage, "918273");
	expect_line(&stage, "CHANGE ERROR");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	expect_clean(&stage);
}

/* 7: a secret's line is never a request, whatever it says; no line of the socket asks sessiond's own. */
static void
test_secret_lines(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	int got;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "CHANGE - pin");
	expect_again(&stage, "bad-secret", "pin password");
	confirm_with(&stage, "pin", "UNLOCK pin");
	expect_again(&stage, "bad-secret", "pin password");
	confirm_with(&stage, "pin", "LOCKED");
	expect_again(&stage, "bad-secret", "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);

	snprintf(line, sizeof(line), "PROVE pin");
	check(sessiond_exchange_line(&stage.session, line) == 0, "PROVE is no request");
	snprintf(line, sizeof(line), "SETPIN pin");
	check(sessiond_exchange_line(&stage.session, line) == 0, "SETPIN is no request");
	snprintf(line, sizeof(line), "UNLOCK recovery");
	check(sessiond_exchange_line(&stage.session, line) == 1, "UNLOCK recovery read");
	got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strcmp(line, "ERROR") == 0, "UNLOCK recovery refused");
}

/* 8: one change at a time, and none while the screen is locked. */
static void
test_busy_and_locked(void)
{
	static struct test_stage stage;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 1, 1);
	expect_line(&stage, "CHANGE FAIL locked");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL busy");
	confirm_with(&stage, "pin", "right-pin");
	expect_need(&stage, "pin");
	say(&stage, "CHANGE stale pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL busy");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	expect_clean(&stage);
}

/* 9: CHANGE CANCEL in every state before the change is made: one answer, and nothing after. */
static void
test_cancel(void)
{
	static struct test_stage stage;

	stage_open(&stage);

	/* While passkey tells the styles, running or already done. */
	file_put(TEST_STYLES_PATH, "HANG");
	say(&stage, "CHANGE - pin", 0, 1);
	pump(&stage);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);
	file_put(TEST_STYLES_PATH, "password,pin");
	say(&stage, "CHANGE - pin", 0, 1);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);

	/* While the person is asked. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);

	/* While passkey checks. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "password", "hang");
	pump(&stage);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);

	/* While the new PIN is asked for. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "password", "right-password");
	expect_need(&stage, "pin");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);

	/* With nothing under way it is dropped. */
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_quiet(&stage, 200LL);
}

/* 10: a cancel while the change is made waits for passkey's word; the session's end waits for nothing. */
static void
test_running(void)
{
	static struct test_stage stage;
	long long started;

	stage_open(&stage);
	unlock(&stage);

	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "term-ok");
	wait_started(&stage);
	say(&stage, "CHANGE CANCEL", 0, 1);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE OK");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);

	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "term-silent");
	wait_started(&stage);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);

	/* passkey's refusal is told as it is, without a wait. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	started = sessiond_milliseconds();
	give_pin(&stage, "refused-pin");
	expect_line(&stage, "CHANGE FAIL bad-request");
	check(sessiond_milliseconds() - started < 1900LL, "a refused change does not wait");
	expect_clean(&stage);

	/* The session's end. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "term-silent");
	wait_started(&stage);
	sessiond_confirm_stop(&stage.confirm);
	check(stage.confirm.exchange.pid == 0, "passkey is gone at the session's end");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);
}

/* 11: a cancel between a GIVE's two secrets still takes the second. */
static void
test_cancel_collecting(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];

	test_shadow = "*passkey";
	stage_open(&stage);
	unlock(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "account");
	snprintf(line, sizeof(line), "GIVE %u account", stage.id);
	say(&stage, line, 0, 1);
	secret(&stage, "918273");
	sessiond_confirm_cancel(&stage.confirm);
	expect_line(&stage, "CHANGE FAIL canceled");
	secret(&stage, "pw-secret-new");
	expect_line(&stage, "CHANGE ERROR");
	say(&stage, "LOGOUT", 0, 0);
	expect_clean(&stage);
	check(file_says(TEST_SETPIN_PATH, ""), "nothing was set");
}

/* 12: a cancel does not get out of a wrong secret's wait. */
static void
test_delay_busy(void)
{
	static struct test_stage stage;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "wrong-1");
	while (stage.confirm.exchange.pid > 0)
		pump(&stage);
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL busy");
	expect_clean(&stage);
	expect_quiet(&stage, 200LL);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 13: a change is given up five minutes after it began. */
static void
test_expiry(void)
{
	static struct test_stage stage;
	long long left;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	left = stage.confirm.deadline_ms - sessiond_milliseconds();
	check(left > 299000LL && left <= 300000LL, "five minutes");
	expect_ask(&stage, "pin password");
	stage.confirm.deadline_ms = sessiond_milliseconds() - 1LL;
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 14: the lock screen's exchange and the change's answer each their own. */
static void
test_unlock_alongside(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	int got;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "right-pin");
	snprintf(line, sizeof(line), "UNLOCK password");
	check(sessiond_exchange_line(&stage.session, line) == 1, "UNLOCK taken");
	snprintf(line, sizeof(line), "wrong-2");
	check(sessiond_exchange_line(&stage.session, line) == 1, "UNLOCK's secret taken");
	expect_need(&stage, "pin");
	got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strcmp(line, "FAIL bad-secret") == 0, "the unlock's own answer");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 15: a confirmation does not start the time when nothing is asked, nor move it. */
static void
test_recent_unchanged(void)
{
	static struct test_stage stage;
	long long before;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "right-pin");
	expect_need(&stage, "pin");
	check(sessiond_recent(test_owner.passwd.pw_uid) == 0LL, "a confirmation is not a sign-in");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	check(sessiond_recent(test_owner.passwd.pw_uid) == 0LL, "a change is not a sign-in");

	unlock(&stage);
	before = sessiond_recent(test_owner.passwd.pw_uid);
	check(before != 0LL, "the unlock is kept");
	say(&stage, "CHANGE stale pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "password", "right-password");
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	check(sessiond_recent(test_owner.passwd.pw_uid) == before, "the unlock's time stays");
	expect_clean(&stage);
}

/* 16: an account without a password is never asked for one, and gets one with its PIN. */
static void
test_no_password(void)
{
	static const char *const listed[] = { "password", "" };
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	char wanted[256];
	unsigned index;

	test_shadow = "*passkey";
	stage_open(&stage);
	for (index = 0U; index < 2U; index++) {
		file_put(TEST_STYLES_PATH, listed[index]);
		file_put(TEST_SETPIN_PATH, "");
		say(&stage, "CHANGE - pin", 0, 1);
		expect_ask(&stage, "recovery");
		confirm_with(&stage, "password", "right-password");
		expect_line(&stage, "CHANGE ERROR");
		confirm_with(&stage, "recovery", "right-recovery");
		expect_need(&stage, "account");
		snprintf(line, sizeof(line), "GIVE %u account", stage.id);
		say(&stage, line, 0, 1);
		secret(&stage, "918273");
		secret(&stage, "pw-secret-new");
		expect_line(&stage, "CHANGE OK");
		snprintf(wanted, sizeof(wanted), "set-pin\n%s\n918273\npw-secret-new\n", test_owner.passwd.pw_name);
		check(file_says(TEST_SETPIN_PATH, wanted), "set-pin's two fields");
		expect_clean(&stage);
	}

	/* A PIN it has confirms; the password is still left out. */
	file_put(TEST_STYLES_PATH, "password,pin");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	settle(&stage);

	/* Just after an unlock the new PIN and password are asked for at once. */
	unlock(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "account");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 17: without passkey's word a change fails, and there is no chip for a Secure PIN. */
static void
test_refusals(void)
{
	static struct test_stage stage;

	stage_open(&stage);
	say(&stage, "CHANGE - secure-pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL chip-none");
	say(&stage, "CHANGE - secure-pin-changed", 0, 1);
	expect_line(&stage, "CHANGE FAIL chip-none");

	check(chmod(SESSIOND_PASSKEY, 0600) == 0, "passkey taken away");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL internal");
	check(chmod(SESSIOND_PASSKEY, 0700) == 0, "passkey back");
	expect_clean(&stage);

	file_put(TEST_STYLES_PATH, "FAIL");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_line(&stage, "CHANGE FAIL internal");
	expect_clean(&stage);
}

/* 18: a new PIN set after a recent sign-in is no check of its own: the PIN's wrong tries stay. */
static void
test_tries_kept(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	int got;

	stage_open(&stage);
	unlock(&stage);

	/* A wrong PIN at the screen is counted. */
	snprintf(line, sizeof(line), "UNLOCK pin");
	check(sessiond_exchange_line(&stage.session, line) == 1, "UNLOCK taken");
	snprintf(line, sizeof(line), "wrong");
	check(sessiond_exchange_line(&stage.session, line) == 1, "UNLOCK's secret taken");
	got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strncmp(line, "FAIL", 4U) == 0, "a wrong PIN is refused");
	check(stage.session.count != NULL && stage.session.count->pin_wrong == 1U, "the wrong try is counted");

	/* The change needs no confirmation after the sign-in, so it clears no count. */
	say(&stage, "CHANGE - pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	check(stage.session.count != NULL && stage.session.count->pin_wrong == 1U, "the new PIN clears no count");
	expect_clean(&stage);
}
