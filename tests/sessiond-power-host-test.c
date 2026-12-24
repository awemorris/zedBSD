/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how sessiond ends the machine: the real power.c and
 * power-rules.c, the real account.c (its group lookup renamed to a mock)
 * and the real service.c (a session's SERVICE request, to see that only
 * POWER falls back on the answer of the session's start).  init's socket
 * (zsv1_client_call_within) is a stub, and kill, fork and execl are mocks,
 * so nothing reaches the host; no program is started by any case.  The
 * script that builds this test refuses to run an object that still refers
 * to one of those calls.
 */

#include <errno.h>
#include <grp.h>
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
#include "userland/base/service/rcconf.h"
#include "userland/base/service/zsv1-client.h"

#include "sessiond.h"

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

/* The lines of the system log and of sessiond's own log: how many, the last one, and what had been asked at the first. */
static int syslog_count;
static int syslog_asks;
static int syslog_kills;
static char syslog_text[256];
static int log_count;
static int log_asks;
static int log_kills;
static char log_text[256];

/* The line about an unread group file: how many, and what had been asked when it was written. */
static int unread_count;
static int unread_asks;

/*
 * The group file the mock of getgrnam shows: whether wheel names the user,
 * whether there is no wheel group, or the errno of a failed read.
 */
static int wheel_member;
static int wheel_absent;
static int wheel_errno;

/* How many times init was asked about a service. */
static int service_calls;

/* The answers written to the session. */
static char answers[128];

/* The session's account, the same for every request of one case. */
static struct sessiond_account test_account;

static int test_kill(pid_t pid, int number);
static pid_t test_fork(void);
static int test_execl(const char *path, const char *first, ...);
static ssize_t test_write(int descriptor, const void *data, size_t length);
static void test_syslog(int priority, const char *format, ...);

/* The group lookup account.c is built to call. */
struct group *test_getgrnam(const char *name);

/* What service.c is built to call. */
pid_t service_fork(void);
int service_execv(const char *path, char *const argv[]);
pid_t service_waitpid(pid_t child, int *status, int options);
ssize_t service_write(int descriptor, const void *data, size_t length);
void service_syslog(int priority, const char *format, ...);
FILE *service_fopen(const char *path, const char *mode);
int service_call(const char *path, const struct zsv1_request *request, struct zsv1_response *response);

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
static void test_scheduled_then_stopping(void);
static void test_signal_then_again(void);
static void test_socket_fails(void);
static void test_both_fail(void);
static void test_refused(void);
static void check_fallback(const char *what, int signal_number, const char *name);
static void session_start(int member);
static void session_power(const char *expected, const char *name);
static void test_wheel_rule(void);
static void test_wheel_read(void);
static void test_group_followed(void);
static void test_group_lowered(void);
static void test_group_not_raised(void);
static void test_disk_gone(void);
static void test_group_unread(void);
static void test_start_unread(void);
static void test_others_unchanged(void);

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

/* The system log is not the host's: the line is kept. */
static void
test_syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;
	if (syslog_count == 0) {
		syslog_asks = ask_count;
		syslog_kills = kill_count;
	}
	syslog_count++;
	va_start(arguments, format);
	(void)vsnprintf(syslog_text, sizeof(syslog_text), format, arguments);
	va_end(arguments);
}

/* sessiond's own log: the line is kept. */
void
sessiond_log(
	const char *format,
	...)
{
	va_list arguments;

	if (log_count == 0) {
		log_asks = ask_count;
		log_kills = kill_count;
	}
	log_count++;
	va_start(arguments, format);
	(void)vsnprintf(log_text, sizeof(log_text), format, arguments);
	va_end(arguments);
	if (strstr(log_text, "reading the group file") != NULL) {
		unread_count++;
		unread_asks = ask_count;
	}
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

/* The group wheel as the case set it; errno is left alone when there is none. */
struct group *
test_getgrnam(
	const char *name)
{
	static struct group wheel;
	static char member[] = "someone";
	static char *members[2];

	(void)name;
	if (wheel_errno != 0) {
		errno = wheel_errno;
		return NULL;
	}
	if (wheel_absent)
		return NULL;
	members[0] = wheel_member ? member : NULL;
	members[1] = NULL;
	wheel.gr_gid = 10;
	wheel.gr_mem = members;
	return &wheel;
}

/* service.c starts no program in these cases. */
pid_t
service_fork(
	void)
{
	program_count++;
	errno = EAGAIN;
	return -1;
}

int
service_execv(
	const char *path,
	char *const argv[])
{
	(void)path;
	(void)argv;
	program_count++;
	errno = ENOENT;
	return -1;
}

pid_t
service_waitpid(
	pid_t child,
	int *status,
	int options)
{
	(void)child;
	(void)status;
	(void)options;
	errno = ECHILD;
	return -1;
}

ssize_t
service_write(
	int descriptor,
	const void *data,
	size_t length)
{
	ssize_t written;

	written = test_write(descriptor, data, length);
	return written;
}

void
service_syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}

/* No file of the host is read for service.c. */
FILE *
service_fopen(
	const char *path,
	const char *mode)
{
	(void)path;
	(void)mode;
	errno = ENOENT;
	return NULL;
}

/* init, which does not answer service.c. */
int
service_call(
	const char *path,
	const struct zsv1_request *request,
	struct zsv1_response *response)
{
	(void)path;
	(void)request;
	(void)response;
	service_calls++;
	errno = ECONNREFUSED;
	return -1;
}

/* RDPUSER's reading of the next line is not under test. */
int
sessiond_read_request(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms,
	struct sessiond_fds *fds,
	int *cut)
{
	(void)descriptor;
	(void)line;
	(void)size;
	(void)timeout_ms;
	(void)fds;
	(void)cut;
	return -1;
}

void
sessiond_fds_close(
	struct sessiond_fds *fds)
{
	(void)fds;
}

/* rc.conf is neither read nor written. */
void
rcconf_model_init(
	struct rcconf_model *model)
{
	(void)model;
}

int
rcconf_load_system(
	struct rcconf_model *model)
{
	(void)model;
	return -1;
}

int
rcconf_service_enabled(
	const struct rcconf_model *model,
	const char *name,
	int *enabled)
{
	(void)model;
	(void)name;
	(void)enabled;
	return -1;
}

int
rcconf_set_enabled(
	const char *path,
	const char *name,
	int enabled)
{
	(void)path;
	(void)name;
	(void)enabled;
	return -1;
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
	power_scheduled = 0;
	sessiond_stopping = 0;
	syslog_count = 0;
	syslog_asks = 0;
	syslog_kills = 0;
	syslog_text[0] = '\0';
	log_count = 0;
	log_asks = 0;
	log_kills = 0;
	log_text[0] = '\0';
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
	unread_count = 0;
	unread_asks = 0;
	wheel_member = 1;
	wheel_absent = 0;
	wheel_errno = 0;
	service_calls = 0;

	/* A user's account whose session has not started. */
	memset(&test_account, 0, sizeof(test_account));
	(void)snprintf(test_account.buffer, sizeof(test_account.buffer), "someone");
	test_account.passwd.pw_name = test_account.buffer;
	test_account.passwd.pw_gid = 100;
}

/* One "POWER what" from a session of the user uid. */
static void
session_ask(
	const char *what,
	uid_t uid)
{
	test_account.passwd.pw_uid = uid;
	sessiond_power_session(&test_account, CONTROL_DESCRIPTOR, what);
}

/* A new session of a user read to be in wheel or not as it starts. */
static void
session_start(
	int member)
{
	reset();
	wheel_member = member;
	test_account.passwd.pw_uid = 1000;
	sessiond_power_account(&test_account);
}

/* One "POWER poweroff" of the session, with init asked afresh. */
static void
session_power(
	const char *expected,
	const char *name)
{
	int differs;

	power_scheduled = 0;
	answers[0] = '\0';
	session_ask("poweroff", 1000);
	differs = strcmp(answers, expected);
	CHECK(differs == 0, name);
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
	CHECK(syslog_count == 1 && syslog_asks == 0, "socket_ok: the system log before asking");
	CHECK(log_count == 1 && log_asks == 1, "socket_ok: sessiond's log after asking");

	reset();
	session_ask("reboot", 1000);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && asked_command == ZSV1_COMMAND_REBOOT, "socket_ok: REBOOT asked once");
	CHECK(kill_count == 0 && differs == 0 && sessiond_power_started == 1, "socket_ok: reboot OK");
}

/* A second request once init has scheduled the first: nothing is sent. */
static void
test_second_ask(
	void)
{
	int differs;
	const char *found;

	reset();
	session_ask("reboot", 1000);
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "OK\nOK\n");
	CHECK(ask_count == 1 && kill_count == 0 && differs == 0, "second_ask: nothing asked, OK");
	CHECK(syslog_count == 2 && log_count == 2, "second_ask: logged");
	found = strstr(log_text, "poweroff from=someone asked=no reason=scheduled");
	CHECK(found != NULL, "second_ask: what was not sent, and why");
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
	CHECK(syslog_count == 1 && log_count == 1, "stopping: logged");
	CHECK(strstr(log_text, "poweroff from=someone asked=no reason=stopping") != NULL, "stopping: what was not sent, and why");

	/* The login screen's path gets the same errno. */
	error = sessiond_power_way("reboot", &way);
	CHECK(error == 0, "stopping: reboot is a word");
	error = sessiond_power_ask(&way, "reboot", "the graphical login");
	CHECK(error == EBUSY && ask_count == 0 && kill_count == 0, "stopping: EBUSY");
}

/* init has scheduled and then stops sessiond: a request still hears OK. */
static void
test_scheduled_then_stopping(
	void)
{
	int differs;

	reset();
	session_ask("poweroff", 1000);
	sessiond_stopping = 1;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "OK\nOK\n");
	CHECK(ask_count == 1 && kill_count == 0 && differs == 0, "scheduled_then_stopping: OK, nothing sent");
}

/* A request only the signal carried is no promise: the next one asks again. */
static void
test_signal_then_again(
	void)
{
	int differs;

	reset();
	init_answer = ANSWER_FAILS;
	init_errno = ENOENT;
	session_ask("reboot", 1000);
	CHECK(log_count == 1 && log_asks == 1 && log_kills == 1, "signal_then_again: sessiond's log after the signal");
	CHECK(syslog_asks == 0 && syslog_kills == 0, "signal_then_again: the system log before asking");
	session_ask("poweroff", 1000);
	CHECK(ask_count == 2 && kill_count == 2 && killed_signal == SIGUSR1, "signal_then_again: asked again");

	/* The socket answers at last: that settles it. */
	init_answer = ANSWER_SCHEDULED;
	session_ask("poweroff", 1000);
	CHECK(ask_count == 3 && kill_count == 2 && asked_command == ZSV1_COMMAND_POWEROFF, "signal_then_again: the socket");
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "OK\nOK\nOK\nOK\n");
	CHECK(ask_count == 3 && kill_count == 2 && differs == 0, "signal_then_again: then nothing more");
	CHECK(sessiond_power_started == 1, "signal_then_again: the machine is ending");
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
	wheel_member = 0;
	session_ask("poweroff", 1000);
	differs = strcmp(answers, "FAIL wheel\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "refused: not in wheel");

	reset();
	session_ask("halt", 1000);
	differs = strcmp(answers, "ERROR\n");
	CHECK(ask_count == 0 && kill_count == 0 && differs == 0, "refused: another word");

	reset();
	wheel_member = 0;
	session_ask("poweroff", 0);
	differs = strcmp(answers, "OK\n");
	CHECK(ask_count == 1 && differs == 0, "refused: root needs no wheel");
}

/* The rule of a request's wheel by itself. */
static void
test_wheel_rule(
	void)
{
	CHECK(sessiond_power_wheel(0, 1, 0) == 1 && sessiond_power_wheel(0, 0, 1) == 0, "wheel_rule: a read holds");
	CHECK(sessiond_power_wheel(ENXIO, 0, 1) == 1 && sessiond_power_wheel(EIO, 0, 1) == 1, "wheel_rule: the start's yes");
	CHECK(sessiond_power_wheel(ENXIO, 1, 0) == 0 && sessiond_power_wheel(EIO, 1, 0) == 0, "wheel_rule: the start's no");
	CHECK(sessiond_power_wheel(ENOENT, 1, 1) == 0 && sessiond_power_wheel(EACCES, 1, 1) == 0 &&
	    sessiond_power_wheel(EMFILE, 1, 1) == 0, "wheel_rule: another failure says no");
	CHECK(sessiond_power_wheel(ENOMEM, 1, 1) == 0 && sessiond_power_wheel(ENFILE, 1, 1) == 0 &&
	    sessiond_power_wheel(ERANGE, 1, 1) == 0, "wheel_rule: no memory or room says no");
}

/* account_wheel_read: the errno of a failed read, 0 for a group not there. */
static void
test_wheel_read(
	void)
{
	int in_wheel;
	int error;

	reset();
	error = account_wheel_read("someone", 100, &in_wheel);
	CHECK(error == 0 && in_wheel == 1, "wheel_read: a member");
	error = account_wheel_read("other", 10, &in_wheel);
	CHECK(error == 0 && in_wheel == 1, "wheel_read: the primary group");

	wheel_absent = 1;
	errno = EMFILE;
	error = account_wheel_read("someone", 100, &in_wheel);
	CHECK(error == 0 && in_wheel == 0, "wheel_read: no wheel group is a read");

	wheel_absent = 0;
	wheel_errno = EIO;
	error = account_wheel_read("someone", 100, &in_wheel);
	CHECK(error == EIO && in_wheel == 0, "wheel_read: a failed read");
}

/* The group ID puts a user in wheel with no name in the group, as read or as the start found it. */
static void
test_primary_group(
	void)
{
	int differs;

	reset();
	wheel_member = 0;
	test_account.passwd.pw_uid = 1000;
	test_account.passwd.pw_gid = 10;
	sessiond_power_account(&test_account);
	CHECK(test_account.wheel_at_start == 1, "primary_group: noted at the start");
	session_power("OK\n", "primary_group: as read");
	wheel_errno = ENXIO;
	session_power("OK\n", "primary_group: the start's answer with the disk gone");
	wheel_errno = EIO;
	session_power("OK\n", "primary_group: the start's answer with the disk failing");

	/* The user ID is not the group ID: 10 there is no wheel. */
	reset();
	wheel_member = 0;
	test_account.passwd.pw_uid = 10;
	sessiond_power_account(&test_account);
	CHECK(test_account.wheel_at_start == 0, "primary_group: the user ID not noted");
	power_scheduled = 0;
	answers[0] = '\0';
	session_ask("poweroff", 10);
	differs = strcmp(answers, "FAIL wheel\n");
	CHECK(ask_count == 0 && differs == 0, "primary_group: the user ID is not the group");
}

/* A file that is read gives the answer, whatever the start's was. */
static void
test_group_followed(
	void)
{
	session_start(1);
	CHECK(test_account.wheel_at_start == 1, "group_followed: noted at the start");
	session_power("OK\n", "group_followed: in wheel");

	session_start(1);
	wheel_member = 0;
	session_power("FAIL wheel\n", "group_followed: removed during the session");
}

/* Once read as removed, a lost disk does not bring the start's answer back. */
static void
test_group_lowered(
	void)
{
	session_start(1);
	wheel_member = 0;
	session_power("FAIL wheel\n", "group_lowered: removed");
	CHECK(test_account.wheel_at_start == 0, "group_lowered: the start's answer taken back");
	wheel_errno = ENXIO;
	session_power("FAIL wheel\n", "group_lowered: then the disk gone");

	/* A wheel group that is gone is a read too. */
	session_start(1);
	wheel_absent = 1;
	session_power("FAIL wheel\n", "group_lowered: no group");
	wheel_errno = EIO;
	session_power("FAIL wheel\n", "group_lowered: no group, then the disk gone");
}

/* A user added during the session may now, but not once the disk is gone. */
static void
test_group_not_raised(
	void)
{
	session_start(0);
	wheel_member = 1;
	session_power("OK\n", "group_not_raised: read as added");
	CHECK(test_account.wheel_at_start == 0, "group_not_raised: the start's answer stays no");
	wheel_errno = ENXIO;
	session_power("FAIL wheel\n", "group_not_raised: then the disk gone");
}

/* With the disk gone the start's answer decides, and the line is written after asking. */
static void
test_disk_gone(
	void)
{
	static const int errors[] = { ENXIO, EIO };
	size_t index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		session_start(1);
		wheel_errno = errors[index];
		session_power("OK\n", "disk_gone: in wheel at the start");
		CHECK(ask_count == 1, "disk_gone: init asked");
		CHECK(unread_count == 1 && unread_asks == 1, "disk_gone: logged after asking");

		session_start(0);
		wheel_errno = errors[index];
		session_power("FAIL wheel\n", "disk_gone: not in wheel at the start");
		CHECK(ask_count == 0 && unread_count == 1, "disk_gone: nothing asked, logged");
	}
}

/* Another failure says no and takes nothing back. */
static void
test_group_unread(
	void)
{
	static const int errors[] = { ENOENT, EACCES, EMFILE, ENOMEM, ENFILE, ERANGE };
	size_t index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		session_start(1);
		wheel_errno = errors[index];
		session_power("FAIL wheel\n", "group_unread: no");
		CHECK(ask_count == 0 && test_account.wheel_at_start == 1, "group_unread: the start's answer kept");
	}
}

/* A start that cannot read the file leaves nothing to fall back on. */
static void
test_start_unread(
	void)
{
	static const int errors[] = { ENXIO, EIO, ENOENT };
	size_t index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		reset();
		test_account.passwd.pw_uid = 1000;
		test_account.wheel_at_start = 1;
		wheel_errno = errors[index];
		sessiond_power_account(&test_account);
		CHECK(test_account.wheel_at_start == 0, "start_unread: not in wheel");
		wheel_errno = ENXIO;
		session_power("FAIL wheel\n", "start_unread: then the disk gone");
	}
}

/* SERVICE, and what ADMIN and sudo ask, get no answer from the session's start. */
static void
test_others_unchanged(
	void)
{
	int in_wheel;
	int differs;

	/* Read, a member: the service request goes on to init (which does not answer). */
	session_start(1);
	sessiond_service(&test_account, CONTROL_DESCRIPTOR, "sshd on");
	differs = strcmp(answers, "ERROR\n");
	CHECK(service_calls == 1 && differs == 0, "others: SERVICE of a member asks init");
	in_wheel = account_in_wheel("someone", 100);
	CHECK(in_wheel == 1, "others: in wheel as read");

	/* The disk gone: refused, though the session started in wheel. */
	wheel_errno = ENXIO;
	answers[0] = '\0';
	service_calls = 0;
	sessiond_service(&test_account, CONTROL_DESCRIPTOR, "sshd on");
	differs = strcmp(answers, "DENIED\n");
	CHECK(service_calls == 0 && differs == 0, "others: SERVICE refused with the disk gone");
	in_wheel = account_in_wheel("someone", 100);
	CHECK(in_wheel == 0, "others: ADMIN and sudo see no wheel with the disk gone");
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
	test_scheduled_then_stopping();
	test_signal_then_again();
	test_socket_fails();
	test_both_fail();
	test_refused();
	test_wheel_rule();
	test_wheel_read();
	test_primary_group();
	test_group_followed();
	test_group_lowered();
	test_group_not_raised();
	test_disk_gone();
	test_group_unread();
	test_start_unread();
	test_others_unchanged();
	CHECK(program_count == 0, "no_program: no program was started");

	if (failures != 0) {
		printf("sessiond-power: %d checks failed\n", failures);
		return 1;
	}
	printf("sessiond-power: all checks passed\n");
	return 0;
}
