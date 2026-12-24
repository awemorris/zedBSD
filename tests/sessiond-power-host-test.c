/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how sessiond ends the machine: the real power.c and
 * power-rules.c.  init's socket (zsv1_client_call_within) is a stub, and
 * kill, fork and execl are mocks, so nothing reaches the host; no program
 * is started by any case.  The script that builds this test refuses to run
 * an object that still refers to one of those calls.
 */

#include <errno.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/common/account.h"
#include "userland/base/service/zsv1-client.h"

/* The descriptor a session's answers are written to; no real descriptor has it. */
#define CONTROL_DESCRIPTOR 1000

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* What the stub of init's socket answers. */
enum init_answer {
	ANSWER_SCHEDULED,
	ANSWER_FAILS,
	ANSWER_REFUSED,
	ANSWER_REFUSED_UNNUMBERED,
	ANSWER_NOT_ENDED,
	ANSWER_OTHER_TOKEN,
	ANSWER_NO_OK,
	ANSWER_WITH_SERVICE,
	ANSWER_WITH_DEPENDENCY
};

/* How many checks failed. */
static int failures;

/* Set by SIGTERM in the real program (main.c). */
volatile sig_atomic_t sessiond_stopping;

/* The stub of init's socket: what it does, and what it was asked. */
static enum init_answer init_answer;
static int init_errno;
static int ask_count;
static enum zsv1_command asked_command;
static unsigned asked_seconds;
static int asked_the_init_socket;

/* The mock of kill: what it does, and what it was asked. */
static int kill_errno;
static int kill_count;
static pid_t killed_pid;
static int killed_signal;

/* Programs started, which must stay none. */
static int program_count;

/* The answers written to the session, and whether the user is in wheel. */
static char answers[128];
static int user_in_wheel;

static int test_kill(pid_t pid, int number);
static pid_t test_fork(void);
static int test_execl(const char *path, const char *first, ...);
static ssize_t test_write(int descriptor, const void *data, size_t length);
static void test_syslog(int priority, const char *format, ...);

#define kill test_kill
#define fork test_fork
#define execl test_execl
#define write test_write
#define syslog test_syslog

#ifndef SESSIOND_POWER_C
#define SESSIOND_POWER_C "userland/desktop/sessiond/power.c"
#endif
#ifndef SESSIOND_POWER_RULES_C
#define SESSIOND_POWER_RULES_C "userland/desktop/sessiond/power-rules.c"
#endif

#include SESSIOND_POWER_C
#include SESSIOND_POWER_RULES_C

#undef kill
#undef fork
#undef execl
#undef write
#undef syslog

static void reset(void);
static void session_ask(const char *what, uid_t uid);
static void test_socket_ok(void);
static void test_second_ask(void);
static void test_stopping(void);
static void test_socket_fails(void);
static void test_both_fail(void);
static void test_refused(void);
static void check_fallback(const char *what, int signal_number, const char *name);

/* Records a request for a signal and fails as told. */
static int
test_kill(
	pid_t pid,
	int number)
{
	kill_count++;
	killed_pid = pid;
	killed_signal = number;
	if (kill_errno != 0) {
		errno = kill_errno;
		return -1;
	}
	return 0;
}

/* A new process: none may be made. */
static pid_t
test_fork(
	void)
{
	program_count++;
	errno = EAGAIN;
	return -1;
}

/* A new program: none may be started. */
static int
test_execl(
	const char *path,
	const char *first,
	...)
{
	(void)path;
	(void)first;
	program_count++;
	errno = ENOENT;
	return -1;
}

/* Keeps what is written to the session. */
static ssize_t
test_write(
	int descriptor,
	const void *data,
	size_t length)
{
	size_t used;

	used = strlen(answers);
	if (descriptor == CONTROL_DESCRIPTOR && used + length < sizeof(answers)) {
		memcpy(answers + used, data, length);
		answers[used + length] = '\0';
	}
	return (ssize_t)length;
}

/* The system log is not the host's. */
static void
test_syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}

/* sessiond's own log, not needed here. */
void
sessiond_log(
	const char *format,
	...)
{
	(void)format;
}

/* The sleep is not under test. */
void
sessiond_sleep_request(
	int control,
	const char *from)
{
	(void)control;
	(void)from;
}

/* The sleep's cancel is not under test. */
void
sessiond_sleep_cancel(
	void)
{
}

/* The user's membership of wheel, as the case set it. */
int
account_in_wheel(
	const char *name,
	gid_t primary)
{
	(void)name;
	(void)primary;
	return user_in_wheel;
}

/* The stub of init's socket. */
int
zsv1_client_call_within(
	const char *path,
	const struct zsv1_request *request,
	struct zsv1_response *response,
	unsigned seconds)
{
	int differs;

	/* What was asked. */
	ask_count++;
	asked_command = request->command;
	asked_seconds = seconds;
	differs = strcmp(path, ZSV1_INIT_SOCKET);
	asked_the_init_socket = differs == 0;

	/* The call itself fails. */
	if (init_answer == ANSWER_FAILS) {
		errno = init_errno;
		return -1;
	}

	/* The whole answer that schedules, then what the case spoils. */
	memset(response, 0, sizeof(*response));
	response->ended = 1;
	response->ok_present = 1;
	(void)snprintf(response->ok_token, sizeof(response->ok_token), "scheduled");
	if (init_answer == ANSWER_REFUSED) {
		response->error_present = 1;
		response->error_number = EPERM;
	}
	if (init_answer == ANSWER_REFUSED_UNNUMBERED)
		response->error_present = 1;
	if (init_answer == ANSWER_NOT_ENDED)
		response->ended = 0;
	if (init_answer == ANSWER_OTHER_TOKEN)
		(void)snprintf(response->ok_token, sizeof(response->ok_token), "reloaded");
	if (init_answer == ANSWER_NO_OK)
		response->ok_present = 0;
	if (init_answer == ANSWER_WITH_SERVICE)
		response->service_count = 1U;
	if (init_answer == ANSWER_WITH_DEPENDENCY)
		response->dependency_count = 1U;
	return 0;
}

/* Puts everything back to a session user in wheel and an init that schedules. */
static void
reset(
	void)
{
	sessiond_power_started = 0;
	sessiond_stopping = 0;
	init_answer = ANSWER_SCHEDULED;
	init_errno = 0;
	ask_count = 0;
	asked_command = ZSV1_COMMAND_LIST;
	asked_seconds = 0U;
	asked_the_init_socket = 0;
	kill_errno = 0;
	kill_count = 0;
	killed_pid = 0;
	killed_signal = 0;
	answers[0] = '\0';
	user_in_wheel = 1;
}

/* One "POWER what" from a session of the user uid. */
static void
session_ask(
	const char *what,
	uid_t uid)
{
	struct sessiond_account account;
	char name[] = "someone";

	memset(&account, 0, sizeof(account));
	account.passwd.pw_name = name;
	account.passwd.pw_uid = uid;
	account.passwd.pw_gid = 100;
	sessiond_power_session(&account, CONTROL_DESCRIPTOR, what);
}

/* init takes the request on its socket: no signal. */
static void
test_socket_ok(
	void)
{
	int differs;

	reset();
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && asked_command == ZSV1_COMMAND_POWEROFF, "socket_ok: POWEROFF asked once");
	CHECK(asked_the_init_socket && asked_seconds == 3U, "socket_ok: init's socket, 3 seconds");
	CHECK(kill_count == 0 && differs == 0, "socket_ok: no signal, OK");
	CHECK(sessiond_power_started == 1, "socket_ok: started");

	reset();
	session_ask("reboot", 1000);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && asked_command == ZSV1_COMMAND_REBOOT, "socket_ok: REBOOT asked once");
	CHECK(kill_count == 0 && differs == 0 && sessiond_power_started == 1, "socket_ok: reboot OK");
}

/* A second request: init has the first one already. */
static void
test_second_ask(
	void)
{
	int differs;

	reset();
	sessiond_power_started = 1;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "second_ask: nothing asked, OK");
}

/* sessiond is stopping: nothing is asked and the screen is told it is busy. */
static void
test_stopping(
	void)
{
	struct sessiond_power_way way;
	int differs;
	int error;

	reset();
	sessiond_stopping = 1;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "ERROR busy\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "stopping: nothing asked, ERROR busy");
	CHECK(sessiond_power_started == 0, "stopping: not started");

	/* The login screen's path gets the same errno. */
	error = sessiond_power_way("reboot", &way);
	CHECK(error == 0, "stopping: reboot is a word");
	error = sessiond_power_ask(&way, "reboot", "the graphical login");
	CHECK(error == EBUSY && ask_count == 0 && kill_count == 0, "stopping: EBUSY");
}

/* The socket does not get init's promise: the signal asks. */
static void
test_socket_fails(
	void)
{
	static const int errors[] = { ENOENT, ECONNREFUSED, ENXIO, ETIMEDOUT, 0 };
	static const enum init_answer spoiled[] = {
		ANSWER_REFUSED, ANSWER_REFUSED_UNNUMBERED, ANSWER_NOT_ENDED, ANSWER_OTHER_TOKEN,
		ANSWER_NO_OK, ANSWER_WITH_SERVICE, ANSWER_WITH_DEPENDENCY
	};
	size_t index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		reset();
		init_answer = ANSWER_FAILS;
		init_errno = errors[index];
		check_fallback("poweroff", SIGUSR1, "socket_fails: errno");
		reset();
		init_answer = ANSWER_FAILS;
		init_errno = errors[index];
		check_fallback("reboot", SIGINT, "socket_fails: errno, reboot");
	}

	for (index = 0; index < sizeof(spoiled) / sizeof(spoiled[0]); index++) {
		reset();
		init_answer = spoiled[index];
		check_fallback("poweroff", SIGUSR1, "socket_fails: answer");
		reset();
		init_answer = spoiled[index];
		check_fallback("reboot", SIGINT, "socket_fails: answer, reboot");
	}
}

/* Asks and checks that init got exactly the signal. */
static void
check_fallback(
	const char *what,
	int signal_number,
	const char *name)
{
	int differs;

	session_ask(what, 1000);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && kill_count == 1, name);
	CHECK(killed_pid == 1 && killed_signal == signal_number, name);
	CHECK(differs == 0 && sessiond_power_started == 1, name);
}

/* Neither way reaches init: ERROR, and a later request tries again. */
static void
test_both_fail(
	void)
{
	int differs;

	reset();
	init_answer = ANSWER_FAILS;
	init_errno = ECONNREFUSED;
	kill_errno = EPERM;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "ERROR\n");
	CHECK(kill_count == 1 && differs == 0, "both_fail: ERROR");
	CHECK(sessiond_power_started == 0, "both_fail: not started");
	session_ask("poweroff", 1000);
	CHECK(ask_count == 2 && kill_count == 2, "both_fail: asked again");
}

/* A user without the right, and a word a session may not say. */
static void
test_refused(
	void)
{
	int differs;

	reset();
	user_in_wheel = 0;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "FAIL wheel\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "refused: not in wheel");

	reset();
	session_ask("halt", 1000);
	differs = strcmp(answers, "ERROR\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "refused: another word");

	reset();
	user_in_wheel = 0;
	session_ask("poweroff", 0);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && differs == 0, "refused: root needs no wheel");
}

/* Runs every case. */
int
main(
	void)
{
	if (getuid() == 0) {
		printf("FAIL: not to be run as root\n");
		return 1;
	}

	/* The mocks of a new program stay, though power.c starts none. */
	(void)test_fork;
	(void)test_execl;

	test_socket_ok();
	test_second_ask();
	test_stopping();
	test_socket_fails();
	test_both_fail();
	test_refused();
	CHECK(program_count == 0, "no_program: no program was started");

	if (failures != 0) {
		printf("sessiond-power: %d checks failed\n", failures);
		return 1;
	}
	printf("sessiond-power: all checks passed\n");
	return 0;
}
