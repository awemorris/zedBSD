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
#define TEST_CALLS_PATH		TEST_DIRECTORY "/calls"

/* A chip's word at a PIN's unlock, what the screen is told, and whether the PIN goes away. */
struct test_chip_case {
	const char *word;
	const char *told;
	int marked;
};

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
static void wait_ms(struct test_stage *stage, long long length_ms);
static void unlock_pin(struct test_stage *stage, const char *text, const char *wanted);
static void session_styles(struct test_stage *stage, const char *wanted);
static void tries_seed(void);
static void check_counts(struct test_stage *stage, unsigned wrong, unsigned pin_wrong, const char *what);
static void chip_unjudged(const struct test_chip_case *chip);
static void test_chip_unjudged(void);
static void test_chip_judged(void);
static void test_chip_back(void);
static void test_chip_accounts(void);
static void test_secure_styles(void);
static void test_secure_change(void);
static void test_enroll_fails(void);
static void test_confirm_chip(void);
static void test_confirm_chip_meanwhile(void);
static void test_reasons(void);
static void check_cleared(struct test_stage *stage, const char *what);
static void greeter_says(struct test_stage *stage, const char *request, const char *secret_text, const char *wanted);
static void unlock_recovery(struct test_stage *stage, const char *text, const char *wanted);
static void test_no_password_styles(void);
static void test_pin_wait(void);
static void test_pin_past_five(void);
static void test_recovery(void);
static void test_confirm_pin_wait(void);
static void test_no_password_chip(void);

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
		test_chip_unjudged, test_chip_judged, test_chip_back, test_chip_accounts, test_secure_styles, test_secure_change,
		test_enroll_fails, test_confirm_chip, test_confirm_chip_meanwhile, test_reasons,
		test_no_password_styles, test_pin_wait, test_pin_past_five, test_recovery, test_confirm_pin_wait, test_no_password_chip,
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
		file_put(TEST_CALLS_PATH, "");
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
		"right-", "wrong-", "918273", "pw-secret", "term-ok", "term-silent", "refused-pin", "say-",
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
	snprintf(line, sizeof(line), "SETSECUREPIN pin");
	check(sessiond_exchange_line(&stage.session, line) == 0, "SETSECUREPIN is no request");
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

	/* A PIN it has confirms, or the recovery code; the password is still left out. */
	file_put(TEST_STYLES_PATH, "password,pin");
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin recovery");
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

/* 17: without passkey's word a change fails, and a system without a chip says so at the enrolment. */
static void
test_refusals(void)
{
	static const char *const whats[] = { "secure-pin", "secure-pin-changed" };
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	unsigned index;

	stage_open(&stage);
	for (index = 0U; index < 2U; index++) {
		snprintf(line, sizeof(line), "CHANGE - %s", whats[index]);
		say(&stage, line, 0, 1);
		expect_ask(&stage, "pin password");
		confirm_with(&stage, "password", "right-password");
		expect_need(&stage, "pin");
		give_pin(&stage, "say-chip-none");
		expect_line(&stage, "CHANGE FAIL chip-none");
		settle(&stage);
	}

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

/* Runs the loop for a while. */
static void
wait_ms(
	struct test_stage *stage,
	long long length_ms)
{
	long long deadline;

	deadline = sessiond_milliseconds() + length_ms;
	while (sessiond_milliseconds() < deadline)
		pump(stage);
}

/* The screen's PIN and its answer. */
static void
unlock_pin(
	struct test_stage *stage,
	const char *text,
	const char *wanted)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	snprintf(line, sizeof(line), "UNLOCK pin");
	check(sessiond_exchange_line(&stage->session, line) == 1, "UNLOCK taken");
	snprintf(line, sizeof(line), "%s", text);
	check(sessiond_exchange_line(&stage->session, line) == 1, "UNLOCK's secret taken");
	got = channel_line(stage, &stage->unlocks, line, sizeof(line), TEST_WAIT_MS);
	if (got && strcmp(line, wanted) == 0)
		return;
	printf("FAIL unlock answer \"%s\", wanted \"%s\"\n", got ? line : "(none)", wanted);
	failures++;
}

/* The styles the screen is told. */
static void
session_styles(
	struct test_stage *stage,
	const char *wanted)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	snprintf(line, sizeof(line), "STYLES");
	check(sessiond_exchange_line(&stage->session, line) == 1, "STYLES taken");
	got = channel_line(stage, &stage->unlocks, line, sizeof(line), TEST_WAIT_MS);
	if (got && strcmp(line, wanted) == 0)
		return;
	printf("FAIL styles \"%s\", wanted \"%s\"\n", got ? line : "(none)", wanted);
	failures++;
}

/* Two wrong PINs of the account already on record. */
static void
tries_seed(void)
{
	char text[128];

	snprintf(text, sizeof(text), "# sessiond pin-tries 1\n%u 2\n", (unsigned)test_owner.passwd.pw_uid);
	file_put(SESSIOND_PIN_TRIES_PATH, text);
}

/* The account's counts, and the PIN's in the file. */
static void
check_counts(
	struct test_stage *stage,
	unsigned wrong,
	unsigned pin_wrong,
	const char *what)
{
	char text[128];

	check(stage->session.count != NULL && stage->session.count->wrong == wrong, what);
	check(stage->session.count != NULL && stage->session.count->pin_wrong == pin_wrong, what);
	snprintf(text, sizeof(text), "# sessiond pin-tries 1\n%u %u\n", (unsigned)test_owner.passwd.pw_uid, pin_wrong);
	check(file_says(SESSIOND_PIN_TRIES_PATH, text), what);
}

/* One chip's word: the try is given back without a wait, and the PIN goes away or stays. */
static void
chip_unjudged(
	const struct test_chip_case *chip)
{
	static struct test_stage stage;
	char secret_text[64];
	char wanted[64];
	char logged[128];
	long long started;

	tries_seed();
	stage_open(&stage);
	snprintf(secret_text, sizeof(secret_text), "say-%s", chip->word);
	snprintf(wanted, sizeof(wanted), "FAIL %s", chip->told);
	started = sessiond_milliseconds();
	unlock_pin(&stage, secret_text, wanted);
	check(sessiond_milliseconds() - started < 1500LL, "an unjudged PIN does not wait");
	check_counts(&stage, 0U, 2U, "the try is given back");
	snprintf(logged, sizeof(logged), "could not check the PIN for unlock of %s on the graphical seat (%s)",
	    test_owner.passwd.pw_name, chip->word);
	check(strstr(test_log, logged) != NULL, "the chip's word on record");
	check(strstr(test_log, "in a row") == NULL, "no failure in a row");

	file_put(TEST_CALLS_PATH, "");
	if (!chip->marked) {
		session_styles(&stage, "STYLES password pin");
		unlock_pin(&stage, "right-pin", "OK");
		return;
	}
	session_styles(&stage, "STYLES password");
	unlock_pin(&stage, "right-pin", "FAIL chip-gone");
	check(file_says(TEST_CALLS_PATH, ""), "passkey is not asked while the PIN is away");
	check_counts(&stage, 0U, 2U, "a refused PIN is not counted");
}

/* 19: the chip's words, each in a process of its own. */
static void
test_chip_unjudged(void)
{
	static const struct test_chip_case cases[] = {
		{ "chip-gone", "chip-gone", 1 },
		{ "chip-changed", "chip-gone", 1 },
		{ "chip-locked", "chip-gone", 1 },
		{ "chip-owned", "chip-gone", 1 },
		{ "device", "device", 1 },
		{ "busy", "busy", 0 },
	};
	unsigned index;
	pid_t child;
	int status;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fflush(stdout);
		child = fork();
		if (child == 0) {
			chip_unjudged(&cases[index]);
			fflush(stdout);
			_exit(failures != 0);
		}
		status = 1;
		if (child > 0)
			(void)waitpid(child, &status, 0);
		check(child > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0, cases[index].word);
	}
}

/* 20: a word the chip did not give counts and waits as ever. */
static void
test_chip_judged(void)
{
	static struct test_stage stage;
	long long started;

	tries_seed();
	stage_open(&stage);
	started = sessiond_milliseconds();
	unlock_pin(&stage, "say-internal", "FAIL internal");
	check(sessiond_milliseconds() - started >= 2000LL, "a judged PIN waits");
	check_counts(&stage, 1U, 3U, "the try counts");
	session_styles(&stage, "STYLES password pin");
}

/* 21: when the PIN comes back. */
static void
test_chip_back(void)
{
	static struct test_stage stage;
	static const char *const away[] = { "say-chip-locked", "say-device" };
	static const char *const told[] = { "FAIL chip-gone", "FAIL device" };
	static const char *const changes[] = { "ENROLL pin", "REMOVE pin" };
	char line[SESSIOND_LINE_MAX];
	unsigned index;
	int got;

	stage_open(&stage);

	/* A locked or unanswering chip is tried again after a while. */
	for (index = 0U; index < 2U; index++) {
		unlock_pin(&stage, away[index], told[index]);
		session_styles(&stage, "STYLES password");
		wait_ms(&stage, SESSIOND_CHIP_WAIT_MS + 100LL);
		session_styles(&stage, "STYLES password pin");
		unlock_pin(&stage, "right-pin", "OK");
	}

	/* A chip that cannot check the key is not, until a new PIN is set or removed. */
	for (index = 0U; index < 2U; index++) {
		unlock_pin(&stage, "say-chip-changed", "FAIL chip-gone");
		wait_ms(&stage, SESSIOND_CHIP_WAIT_MS + 100LL);
		session_styles(&stage, "STYLES password");
		snprintf(line, sizeof(line), "%s", changes[index]);
		check(sessiond_exchange_line(&stage.session, line) == 1, "the change taken");
		snprintf(line, sizeof(line), "right-password");
		check(sessiond_exchange_line(&stage.session, line) == 1, "the password taken");
		if (index == 0U) {
			snprintf(line, sizeof(line), "918273");
			check(sessiond_exchange_line(&stage.session, line) == 1, "the PIN taken");
		}
		got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
		check(got && strcmp(line, "OK") == 0, "the change made");
		session_styles(&stage, "STYLES password pin");
	}

	/* A change of sessiond's own gives the PIN back too. */
	unlock_pin(&stage, "say-chip-gone", "FAIL chip-gone");
	say(&stage, "CHANGE stale pin", 0, 1);
	expect_ask(&stage, "password");
	confirm_with(&stage, "password", "right-password");
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	session_styles(&stage, "STYLES password pin");
}

/* 22: the mark is the account's, and the rules alone. */
static void
test_chip_accounts(void)
{
	static struct sessiond_policy policy;
	struct sessiond_count *first;
	struct sessiond_count *second;
	const char *refusal;

	first = sessiond_policy_count(&policy, 1, 1000);
	second = sessiond_policy_count(&policy, 1, 1001);
	first->pin_back_ms = -1LL;
	refusal = sessiond_policy_pin_refusal(first, 5000LL);
	check(refusal != NULL && strcmp(refusal, "chip-gone") == 0, "a lost chip");
	check(sessiond_policy_pin_refusal(second, 5000LL) == NULL, "another account's PIN stays");

	first->pin_back_ms = 5000LL;
	check(sessiond_policy_pin_refusal(first, 4999LL) != NULL, "away until then");
	check(sessiond_policy_pin_refusal(first, 5000LL) == NULL, "back then");

	first->pin_wrong = SESSIOND_PIN_TRIES;
	refusal = sessiond_policy_pin_refusal(first, 0LL);
	check(refusal != NULL && strcmp(refusal, "pin-off") == 0, "five wrong");

	sessiond_policy_forgive(second, SESSIOND_STYLE_PIN);
	check(second->wrong == 0U && second->pin_wrong == 0U, "nothing to give back below none");
}

/* 23: a Secure PIN is told as one to the screens, not to a change of sessiond's own */
static void
test_secure_styles(void)
{
	static struct test_stage stage;
	struct sessiond_exchange greeter;
	struct test_channel channel;
	char line[SESSIOND_LINE_MAX];
	char wanted[SESSIOND_LINE_MAX];
	int pair[2];
	int got;

	file_put(TEST_STYLES_PATH, "secure:password,pin,fido2");
	stage_open(&stage);
	session_styles(&stage, "STYLES password secure-pin fido2");

	/* The greeter's, by name. */
	memset(&channel, 0, sizeof(channel));
	check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "socketpair");
	(void)fcntl(pair[1], F_SETFL, O_NONBLOCK);
	channel.peer = pair[1];
	sessiond_exchange_init(&greeter, pair[0], NULL, NULL);
	snprintf(line, sizeof(line), "STYLES %s", test_owner.passwd.pw_name);
	check(sessiond_exchange_line(&greeter, line) == 1, "STYLES taken");
	while (sessiond_exchange_busy(&greeter)) {
		sessiond_exchange_tick(&greeter);
		pump(&stage);
	}
	got = channel_line(&stage, &channel, line, sizeof(line), TEST_WAIT_MS);
	snprintf(wanted, sizeof(wanted), "STYLES password secure-pin fido2");
	check(got && strcmp(line, wanted) == 0, "the greeter's styles");

	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	settle(&stage);

	unlock_pin(&stage, "right-pin", "OK");
	unlock_pin(&stage, "say-chip-gone", "FAIL chip-gone");
	session_styles(&stage, "STYLES password fido2");
}

/* 24: a Secure PIN is made by enroll-tpm after the same confirmation */
static void
test_secure_change(void)
{
	static struct test_stage stage;
	char line[SESSIOND_LINE_MAX];
	char wanted[256];

	file_put(TEST_STYLES_PATH, "secure:password,pin");
	stage_open(&stage);
	unlock(&stage);
	unlock_pin(&stage, "wrong-1", "FAIL bad-secret");
	unlock_pin(&stage, "say-chip-gone", "FAIL chip-gone");
	say(&stage, "CHANGE - secure-pin", 0, 1);
	expect_need(&stage, "pin");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	snprintf(wanted, sizeof(wanted), "enroll-tpm\n%s\n918273\nsame\n", test_owner.passwd.pw_name);
	check(file_says(TEST_SETPIN_PATH, wanted), "enroll-tpm's fields");
	snprintf(wanted, sizeof(wanted), "change of the Secure PIN of %s, confirmed by recent sign-in: changed",
	    test_owner.passwd.pw_name);
	check(strstr(test_log, wanted) != NULL, "the change on record");
	check(stage.session.count != NULL && stage.session.count->pin_wrong == 1U, "the new key clears no count");
	session_styles(&stage, "STYLES password secure-pin");
	expect_clean(&stage);

	/* An account without a password is asked for the PIN alone. */
	test_shadow = "*passkey";
	say(&stage, "CHANGE stale secure-pin-changed", 0, 1);
	expect_ask(&stage, "pin recovery");
	confirm_with(&stage, "pin", "right-pin");
	expect_need(&stage, "pin");
	snprintf(line, sizeof(line), "GIVE %u account", stage.id);
	say(&stage, line, 0, 1);
	secret(&stage, "918273");
	secret(&stage, "pw-secret-new");
	expect_line(&stage, "CHANGE ERROR");
	give_pin(&stage, "918273");
	expect_line(&stage, "CHANGE OK");
	snprintf(wanted, sizeof(wanted), "enroll-tpm\n%s\n918273\nchanged\n", test_owner.passwd.pw_name);
	check(file_says(TEST_SETPIN_PATH, wanted), "enroll-tpm's fields of a changed chip");
	expect_clean(&stage);
}

/* 25: a failed enrolment is told as passkey said it, and changes no count or mark */
static void
test_enroll_fails(void)
{
	static const char *const words[] = {
		"chip-changed", "chip-unfit", "chip-owned", "chip-locked", "device", "busy", "changed-meanwhile",
	};
	static struct test_stage stage;
	char text[64];
	char wanted[256];
	long long started;
	unsigned index;

	file_put(TEST_STYLES_PATH, "secure:password,pin");
	stage_open(&stage);
	unlock(&stage);
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++) {
		say(&stage, "CHANGE - secure-pin", 0, 1);
		expect_need(&stage, "pin");
		started = sessiond_milliseconds();
		snprintf(text, sizeof(text), "say-%s", words[index]);
		give_pin(&stage, text);
		snprintf(wanted, sizeof(wanted), "CHANGE FAIL %s", words[index]);
		expect_line(&stage, wanted);
		check(sessiond_milliseconds() - started < 1900LL, "a failed enrolment does not wait");
		settle(&stage);
		snprintf(wanted, sizeof(wanted), "change of the Secure PIN of %s, confirmed by recent sign-in: not changed (%s)",
		    test_owner.passwd.pw_name, words[index]);
		check(strstr(test_log, wanted) != NULL, "the failure on record");
	}
	session_styles(&stage, "STYLES password secure-pin");
	check(stage.session.count != NULL && stage.session.count->wrong == 0U && stage.session.count->pin_wrong == 0U,
	    "a failed enrolment counts nothing");
	expect_clean(&stage);
}

/* 26: a PIN the chip cannot check goes from the confirmation at once */
static void
test_confirm_chip(void)
{
	static struct test_stage stage;

	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin password");
	confirm_with(&stage, "pin", "say-busy");
	expect_again(&stage, "busy", "pin password");
	confirm_with(&stage, "pin", "say-chip-gone");
	expect_again(&stage, "chip-gone", "password");
	confirm_with(&stage, "pin", "right-pin");
	expect_line(&stage, "CHANGE ERROR");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	settle(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "password");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 27: a PIN that went away while the person was asked is refused without passkey */
static void
test_confirm_chip_meanwhile(void)
{
	static struct test_stage stage;

	test_shadow = "*passkey";
	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin recovery");
	unlock_pin(&stage, "say-device", "FAIL device");
	file_put(TEST_CALLS_PATH, "");
	confirm_with(&stage, "pin", "right-pin");
	expect_again(&stage, "chip-gone", "recovery");
	check(file_says(TEST_CALLS_PATH, ""), "passkey is not asked");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/* 28: every word passkey may answer a sign-in or a change with is told as itself or as what it means. */
static void
test_reasons(void)
{
	static const char *const words[] = {
		"bad-request", "busy", "chip-changed", "chip-gone", "chip-locked", "chip-none", "chip-owned", "chip-unfit",
		"changed-meanwhile", "internal", "locked-account", "no-key", "many-keys", "pin-off", "style-off", "key-locked",
		"key-replug", "canceled", "no-pin", "not-allowed", "pin-set", "timeout", "device", "cloned", "pin-required",
	};
	const char *told;
	unsigned index;

	/* Only the words that mean a wrong or unknown secret are told as one. */
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++) {
		told = sessiond_policy_reason(words[index]);
		check(strcmp(told, "bad-secret") != 0, words[index]);
	}
	check(strcmp(sessiond_policy_reason("chip-owned"), "chip-gone") == 0, "a chip's word");
	check(strcmp(sessiond_policy_reason("chip-none"), "chip-none") == 0, "an enrolment's word");
}

/* No failure is left, and the PIN's file names no account. */
static void
check_cleared(
	struct test_stage *stage,
	const char *what)
{
	check(stage->session.count != NULL && stage->session.count->wrong == 0U, what);
	check(stage->session.count != NULL && stage->session.count->pin_wrong == 0U, what);
	check(file_says(SESSIOND_PIN_TRIES_PATH, "# sessiond pin-tries 1\n"), what);
}

/* A request of the greeter's, by name, with its secret's line when it has one, and its answer. */
static void
greeter_says(
	struct test_stage *stage,
	const char *request,
	const char *secret_text,
	const char *wanted)
{
	static struct sessiond_exchange greeter;
	static struct sessiond_account login;
	static struct test_channel channel;
	char line[SESSIOND_LINE_MAX];
	int pair[2];
	int got;

	/* A greeter of its own for each request. */
	memset(&channel, 0, sizeof(channel));
	check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "socketpair");
	(void)fcntl(pair[1], F_SETFL, O_NONBLOCK);
	channel.peer = pair[1];
	sessiond_exchange_init(&greeter, pair[0], NULL, &login);
	snprintf(line, sizeof(line), "%s", request);
	check(sessiond_exchange_line(&greeter, line) == 1, "the greeter's request taken");
	if (secret_text != NULL) {
		snprintf(line, sizeof(line), "%s", secret_text);
		check(sessiond_exchange_line(&greeter, line) == 1, "the greeter's secret taken");
	}

	/* Run until the answer, held back or not, has gone out. */
	while (sessiond_exchange_busy(&greeter)) {
		sessiond_exchange_tick(&greeter);
		pump(stage);
	}
	got = channel_line(stage, &channel, line, sizeof(line), TEST_WAIT_MS);
	if (got && strcmp(line, wanted) == 0)
		return;
	printf("FAIL greeter \"%s\": \"%s\", wanted \"%s\"\n", request, got ? line : "(none)", wanted);
	failures++;
}

/* The screen's recovery code and its answer. */
static void
unlock_recovery(
	struct test_stage *stage,
	const char *text,
	const char *wanted)
{
	char line[SESSIOND_LINE_MAX];
	int got;

	snprintf(line, sizeof(line), "UNLOCK recovery");
	check(sessiond_exchange_line(&stage->session, line) == 1, "UNLOCK recovery taken");
	snprintf(line, sizeof(line), "%s", text);
	check(sessiond_exchange_line(&stage->session, line) == 1, "the code's line taken");
	got = channel_line(stage, &stage->unlocks, line, sizeof(line), TEST_WAIT_MS);
	if (got && strcmp(line, wanted) == 0)
		return;
	printf("FAIL recovery answer \"%s\", wanted \"%s\"\n", got ? line : "(none)", wanted);
	failures++;
}

/* 29: an account without a password is offered its recovery code first and never the password. */
static void
test_no_password_styles(void)
{
	static const struct {
		const char *listed;
		const char *told;
	} cases[] = {
		{ "password,pin,fido2", "STYLES recovery pin fido2" },
		{ "secure:password,pin", "STYLES recovery secure-pin" },
		{ "password,fido2", "STYLES recovery fido2" },
		{ "password", "STYLES recovery" },
		{ "", "STYLES recovery" },
		{ "FAIL", "STYLES recovery" },
	};
	static struct test_stage stage;
	char request[SESSIOND_LINE_MAX];
	unsigned index;

	test_shadow = "*passkey";
	stage_open(&stage);

	/* Without passkey at all, asked before anything else was. */
	check(chmod(SESSIOND_PASSKEY, 0600) == 0, "passkey taken away");
	session_styles(&stage, "STYLES recovery");
	check(chmod(SESSIOND_PASSKEY, 0700) == 0, "passkey back");

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		file_put(TEST_STYLES_PATH, cases[index].listed);
		session_styles(&stage, cases[index].told);
	}

	/* The greeter's, and a name of no account, which looks like an account with a password. */
	file_put(TEST_STYLES_PATH, "password,pin");
	snprintf(request, sizeof(request), "STYLES %s", test_owner.passwd.pw_name);
	greeter_says(&stage, request, NULL, "STYLES recovery pin");
	greeter_says(&stage, "STYLES nobody-of-this-test", NULL, "STYLES password");

	/* An account with a password is as before. */
	test_shadow = "$6$salt$hash";
	session_styles(&stage, "STYLES password pin");
	file_put(TEST_STYLES_PATH, "FAIL");
	session_styles(&stage, "STYLES password");
}

/* 30: a PIN that waits for its next try is told pin-wait at once, counts nothing and stays offered. */
static void
test_pin_wait(void)
{
	static struct test_stage stage;
	long long started;

	test_shadow = "*passkey";
	tries_seed();
	stage_open(&stage);
	started = sessiond_milliseconds();
	unlock_pin(&stage, "say-pin-off", "FAIL pin-wait");
	check(sessiond_milliseconds() - started < 1500LL, "a waiting PIN does not wait more");
	check_counts(&stage, 0U, 2U, "the try is given back");
	check(strstr(test_log, "in a row") == NULL, "no failure in a row");
	session_styles(&stage, "STYLES recovery pin");

	/* A password account is told pin-off and waits, as before. */
	test_shadow = "$6$salt$hash";
	started = sessiond_milliseconds();
	unlock_pin(&stage, "say-pin-off", "FAIL pin-off");
	check(sessiond_milliseconds() - started >= 2000LL, "a refused PIN waits");
}

/* 31: after five wrong PINs sessiond still asks passkey for an account without a password, and for none with one. */
static void
test_pin_past_five(void)
{
	static struct test_stage stage;
	char text[128];

	snprintf(text, sizeof(text), "# sessiond pin-tries 1\n%u 5\n", (unsigned)test_owner.passwd.pw_uid);
	file_put(SESSIOND_PIN_TRIES_PATH, text);
	stage_open(&stage);

	/* With a password: not offered, and passkey not asked. */
	session_styles(&stage, "STYLES password");
	file_put(TEST_CALLS_PATH, "");
	unlock_pin(&stage, "right-pin", "FAIL pin-off");
	check(file_says(TEST_CALLS_PATH, ""), "passkey is not asked about a PIN that is off");

	/* Without one: offered, and passkey's to judge. */
	test_shadow = "*passkey";
	session_styles(&stage, "STYLES recovery pin");
	unlock_pin(&stage, "right-pin", "OK");
	check_cleared(&stage, "a right PIN clears the counts");
}

/* 32: the recovery code signs in and unlocks, is delayed when wrong, and sets no PIN or key. */
static void
test_recovery(void)
{
	static struct test_stage stage;
	char request[SESSIOND_LINE_MAX];
	char line[SESSIOND_LINE_MAX];
	long long started;
	int got;

	test_shadow = "*passkey";
	tries_seed();
	stage_open(&stage);

	/* A wrong code waits and is no PIN's try. */
	started = sessiond_milliseconds();
	unlock_recovery(&stage, "wrong-code", "FAIL bad-secret");
	check(sessiond_milliseconds() - started >= 2000LL, "a wrong code waits");
	check_counts(&stage, 1U, 2U, "a wrong code counts only as a failure");

	/* A right one unlocks, clears the counts and is a sign-in just made. */
	unlock_recovery(&stage, "right-recovery", "OK");
	check_cleared(&stage, "a right code clears the counts");
	check(sessiond_recent(test_owner.passwd.pw_uid) != 0LL, "a sign-in just made");

	/* The greeter's sign-in. */
	snprintf(request, sizeof(request), "AUTH %s recovery", test_owner.passwd.pw_name);
	greeter_says(&stage, request, "right-recovery", "OK");

	/* No change names it. */
	snprintf(line, sizeof(line), "ENROLL recovery");
	check(sessiond_exchange_line(&stage.session, line) == 1, "ENROLL recovery read");
	got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strcmp(line, "ERROR") == 0, "ENROLL recovery refused");
	snprintf(line, sizeof(line), "REMOVE recovery");
	check(sessiond_exchange_line(&stage.session, line) == 1, "REMOVE recovery read");
	got = channel_line(&stage, &stage.unlocks, line, sizeof(line), TEST_WAIT_MS);
	check(got && strcmp(line, "ERROR") == 0, "REMOVE recovery refused");

	/* An account with a password, and a name of no account, are told a wrong secret after a wait. */
	test_shadow = "$6$salt$hash";
	started = sessiond_milliseconds();
	unlock_recovery(&stage, "say-not-enrolled", "FAIL bad-secret");
	check(sessiond_milliseconds() - started >= 2000LL, "a refused code waits");
	started = sessiond_milliseconds();
	greeter_says(&stage, "AUTH nobody-of-this-test recovery", "say-no-such-user", "FAIL bad-secret");
	check(sessiond_milliseconds() - started >= 2000LL, "an unknown name waits");
}

/* 33: the card of a change hears pin-off for a waiting PIN, and the recovery code is left. */
static void
test_confirm_pin_wait(void)
{
	static struct test_stage stage;
	long long started;

	test_shadow = "*passkey";
	stage_open(&stage);
	say(&stage, "CHANGE - pin", 0, 1);
	expect_ask(&stage, "pin recovery");
	started = sessiond_milliseconds();
	confirm_with(&stage, "pin", "say-pin-off");
	expect_again(&stage, "pin-off", "recovery");
	check(sessiond_milliseconds() - started < 1500LL, "a waiting PIN does not wait more");
	check(stage.confirm.exchange.count != NULL && stage.confirm.exchange.count->pin_wrong == 0U, "nothing counted");
	confirm_with(&stage, "pin", "right-pin");
	expect_line(&stage, "CHANGE ERROR");
	confirm_with(&stage, "recovery", "right-recovery");
	expect_need(&stage, "account");
	say(&stage, "CHANGE CANCEL", 0, 1);
	expect_line(&stage, "CHANGE FAIL canceled");
	expect_clean(&stage);
}

/*
 * 34: while the chip cannot check the PIN of an account without a password,
 * for a while or until a new one is set, the recovery code is still offered
 * and the password never is.
 */
static void
test_no_password_chip(void)
{
	static struct test_stage stage;

	test_shadow = "*passkey";
	file_put(TEST_STYLES_PATH, "secure:password,pin");
	stage_open(&stage);

	/* Away for a while. */
	unlock_pin(&stage, "say-chip-locked", "FAIL chip-gone");
	session_styles(&stage, "STYLES recovery");
	wait_ms(&stage, SESSIOND_CHIP_WAIT_MS + 100LL);
	session_styles(&stage, "STYLES recovery secure-pin");

	/* Away until a new PIN is set, with a security key beside it. */
	unlock_pin(&stage, "say-chip-changed", "FAIL chip-gone");
	wait_ms(&stage, SESSIOND_CHIP_WAIT_MS + 100LL);
	session_styles(&stage, "STYLES recovery");
	file_put(TEST_STYLES_PATH, "secure:password,pin,fido2");
	session_styles(&stage, "STYLES recovery fido2");
	unlock_recovery(&stage, "right-recovery", "OK");
}
