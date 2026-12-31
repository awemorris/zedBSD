/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of sessiond's hand-over of the display from the greeter to
 * a session (userland/desktop/sessiond/session.c, greeter.c, seat.c and the
 * line reading of main.c): the seat's requests answered while sessiond
 * waits, the greeter left to end by itself and reaped later, and a lock the
 * greeter asked for passed on to the session before GO.
 *
 * The greeter and the session are children of this test on socket pairs.
 * kill and waitpid are replaced for the sources under test: session.c ends a
 * user's processes with kill(-1, ...), which on the host would end every
 * process of the person running the test.  The replacements let through only
 * the greeter children this test started; anything else ends the test at
 * once, and a --wrap of the real calls catches one that slipped past them.
 *
 *   sh tests/sessiond-handoff-host-test.sh
 */

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

/* The real calls, reached only through the replacements (--wrap makes these the names of the originals). */
int __real_kill(pid_t pid, int signal_number);
pid_t __real_waitpid(pid_t pid, int *status, int options);

/* How the replaced calls act. */
#define MODE_PASS	0	/* the real call, on a greeter child of the test's */
#define MODE_ECHILD	1	/* waitpid says there is no such child; kill is only counted */
#define MODE_STUCK	2	/* waitpid says it is still running; kill is only counted */

/* The most greeter children and signals one scenario has. */
#define CHILDREN_MAX	4
#define SIGNALS_MAX	16

static pid_t allowed_children[CHILDREN_MAX];
static unsigned allowed_count;
static int call_mode;
static unsigned kill_count;
static int kill_signals[SIGNALS_MAX];

/* The fake clock's lead over the real one (milliseconds), and the log sessiond wrote. */
static long long clock_offset;
static char log_text[65536];
static size_t log_used;

/* The checks that failed and were made. */
static unsigned checks;
static unsigned failures;

static int allowed(pid_t pid);
static void die(const char *what, long long value);
static int test_kill(pid_t pid, int signal_number);
static pid_t test_waitpid(pid_t pid, int *status, int options);
static void test_seat_give(uid_t uid, gid_t gid, int keys);
static int test_getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **found);
static int test_initgroups(const char *name, gid_t gid);
static int test_setgid(gid_t gid);
static int test_setuid(uid_t uid);
static int test_execve(const char *path, char *const arguments[], char *const environment[]);

/* A kill or a waitpid that was not replaced must never reach the host. */
int
__wrap_kill(
	pid_t pid,
	int signal_number)
{
	(void)signal_number;
	die("a real kill was called", (long long)pid);
	return -1;
}

pid_t
__wrap_waitpid(
	pid_t pid,
	int *status,
	int options)
{
	(void)status;
	(void)options;
	die("a real waitpid was called", (long long)pid);
	return -1;
}

/* From here on the sources under test reach the replacements. */
#define kill		test_kill
#define waitpid		test_waitpid
#define sessiond_seat_give	test_seat_give
#define getpwnam_r	test_getpwnam_r
#define initgroups	test_initgroups
#define setgid		test_setgid
#define setuid		test_setuid
#define execve		test_execve

#include SESSIOND_GREETER_SOURCE
#include SESSIOND_SESSION_SOURCE
#include SESSIOND_MAIN_SOURCE

#undef execve
#undef setuid
#undef setgid
#undef initgroups
#undef getpwnam_r
#undef sessiond_seat_give
#undef waitpid
#undef kill

/* Set by main.c's signal handler in sessiond; the test never stops. */
volatile sig_atomic_t sessiond_stopping;

/* sessiond's stop pipe: none here. */
int
sessiond_stop_fd(
	void)
{
	return -1;
}

/* The monotonic clock, ahead by clock_offset. */
long long
sessiond_milliseconds(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L) + clock_offset;
}

/* Keeps what sessiond logs, and shows it. */
void
sessiond_log(
	const char *format,
	...)
{
	char line[512];
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (length < 0)
		return;
	fprintf(stderr, "log: %s\n", line);
	if (log_used + strlen(line) + 2U < sizeof(log_text)) {
		memcpy(log_text + log_used, line, strlen(line));
		log_used += strlen(line);
		log_text[log_used++] = '\n';
		log_text[log_used] = '\0';
	}
}

/* The parts of sessiond the hand-over calls that are not under test. */
void
sessiond_desktop_shown(
	void)
{
}

void
sessiond_sleep_forget(
	int control)
{
	(void)control;
}

/* Tells whether a process ID is one of the test's greeter children. */
static int
allowed(
	pid_t pid)
{
	unsigned index;

	if (pid <= 0)
		return 0;
	for (index = 0U; index < allowed_count; index++) {
		if (allowed_children[index] == pid)
			return 1;
	}
	return 0;
}

/* Ends the test at once: something reached for a process that is not the test's. */
static void
die(
	const char *what,
	long long value)
{
	fprintf(stderr, "FAIL %s (%lld)\n", what, value);
	_exit(98);
}

static int
test_kill(
	pid_t pid,
	int signal_number)
{
	if (!allowed(pid))
		die("kill of a process that is not a greeter of the test", (long long)pid);
	if (kill_count < SIGNALS_MAX)
		kill_signals[kill_count] = signal_number;
	kill_count++;
	if (call_mode != MODE_PASS)
		return 0;
	return __real_kill(pid, signal_number);
}

static pid_t
test_waitpid(
	pid_t pid,
	int *status,
	int options)
{
	if (!allowed(pid))
		die("waitpid of a process that is not a greeter of the test", (long long)pid);
	if (call_mode == MODE_ECHILD) {
		errno = ECHILD;
		return -1;
	}
	if (call_mode == MODE_STUCK)
		return 0;
	return __real_waitpid(pid, status, options);
}

/* The host's devices are never given. */
static void
test_seat_give(
	uid_t uid,
	gid_t gid,
	int keys)
{
	(void)uid;
	(void)gid;
	(void)keys;
}

/* The greeter's account is the person running the test. */
static int
test_getpwnam_r(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size,
	struct passwd **found)
{
	(void)name;
	(void)buffer;
	(void)size;
	memset(account, 0, sizeof(*account));
	account->pw_name = "_greeter";
	account->pw_uid = getuid();
	account->pw_gid = getgid();
	*found = account;
	return 0;
}

static int
test_initgroups(
	const char *name,
	gid_t gid)
{
	(void)name;
	(void)gid;
	return 0;
}

static int
test_setgid(
	gid_t gid)
{
	(void)gid;
	return 0;
}

static int
test_setuid(
	uid_t uid)
{
	(void)uid;
	return 0;
}

/*
 * The greeter sessiond_greeter_prepare starts, run in place of a program in
 * the child it forked: READY after a while, then its end at the socket's.
 */
static int
test_execve(
	const char *path,
	char *const arguments[],
	char *const environment[])
{
	char byte;

	(void)path;
	(void)arguments;
	(void)environment;
	(void)alarm(20);
	usleep(1500000);
	(void)write(SESSIOND_AUTH_FD, "READY\n", 6U);
	while (read(SESSIOND_AUTH_FD, &byte, 1U) > 0)
		;
	_exit(0);
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	checks++;
	if (!passed) {
		failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* The real monotonic time in milliseconds, whatever the fake clock says. */
static long long
real_milliseconds(
	void)
{
	return sessiond_milliseconds() - clock_offset;
}

/* Writes a whole string. */
static void
say(
	int descriptor,
	const char *text)
{
	size_t length;

	length = strlen(text);
	(void)write(descriptor, text, length);
}

/* Reads one line, waiting at most wait_ms. */
static int
heard_line(
	int descriptor,
	char *line,
	size_t size,
	int wait_ms)
{
	struct pollfd entry;
	long long deadline;
	long long left;
	size_t used;
	char byte;

	used = 0U;
	deadline = real_milliseconds() + wait_ms;
	for (;;) {
		left = deadline - real_milliseconds();
		if (left <= 0)
			return 0;
		entry.fd = descriptor;
		entry.events = POLLIN;
		entry.revents = 0;
		if (poll(&entry, 1, (int)left) <= 0)
			return 0;
		if (read(descriptor, &byte, 1U) != 1)
			return 0;
		if (byte == '\n')
			break;
		if (used + 1U < size)
			line[used++] = byte;
	}
	line[used] = '\0';
	return 1;
}

/* What a fake greeter does once sessiond shuts its side down. */
struct greeter_play {
	int locked_early;	/* LOCKED before the shutdown */
	int locked_late;	/* LOCKED after the shutdown */
	int open_first;		/* OPEN on the session's seat socket before RELEASED */
	int end_after_ms;	/* ends this long after RELEASED */
	int stays;		/* never ends by itself */
};

/*
 * Starts a fake greeter on a socket pair of its own; report gets its answers
 * ("open ..." and "released <ms>").  sessiond's end goes into daemon as the
 * greeter left on the screen.
 */
static pid_t
greeter_play_start(
	struct sessiond *daemon,
	const struct greeter_play *play,
	int seat_fd,
	int *report)
{
	char line[128];
	char byte;
	pid_t child;
	int pair[2];
	int pipes[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		die("socketpair", (long long)errno);
	if (pipe(pipes) != 0)
		die("pipe", (long long)errno);
	child = fork();
	if (child < 0)
		die("fork", (long long)errno);
	if (child == 0) {
		(void)alarm(25);
		(void)close(pair[0]);
		(void)close(pipes[0]);
		if (play->locked_early)
			say(pair[1], "LOCKED\n");
		while (read(pair[1], &byte, 1U) > 0)
			;
		if (play->open_first) {
			say(seat_fd, "OPEN event9999\n");
			if (heard_line(seat_fd, line, sizeof(line), 1000))
				dprintf(pipes[1], "open %s\n", line);
			else
				dprintf(pipes[1], "open none\n");
		}
		if (play->locked_late)
			say(pair[1], "LOCKED\n");
		say(pair[1], "RELEASED\n");
		dprintf(pipes[1], "released %lld\n", real_milliseconds());
		if (play->stays) {
			for (;;)
				pause();
		}
		usleep((useconds_t)play->end_after_ms * 1000U);
		_exit(0);
	}
	(void)close(pair[1]);
	(void)close(pipes[1]);
	allowed_children[allowed_count++] = child;
	daemon->greeter_pid = child;
	daemon->greeter_socket = pair[0];
	daemon->greeter_started = time(NULL);
	*report = pipes[0];
	return child;
}

/* A session's seat socket which holds the seat; reports the session's end of it. */
static int
seat_session(
	void)
{
	int own;
	int child;

	if (sessiond_seat_socket(&own, &child) != 0)
		die("seat socket", 0);
	sessiond_seat_hold(own, 1);
	return child;
}

/* The control socket pair of the hand-over: sessiond's end and the session's. */
static void
control_pair(
	int *mine,
	int *session)
{
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
		die("socketpair", (long long)errno);
	*mine = pair[0];
	*session = pair[1];
}

/* The daemon with nothing left over. */
static void
daemon_start(
	struct sessiond *daemon)
{
	memset(daemon, 0, sizeof(*daemon));
	daemon->greeter_socket = -1;
	daemon->greeter = "/nonexistent-greeter";
}

/* An OPEN asked before the session says READY is answered while sessiond waits for READY. */
static void
scenario_ready_wait(
	void)
{
	struct sessiond daemon;
	char answer[128];
	pid_t session;
	int mine;
	int theirs;
	int seat;
	int report[2];
	int ready;

	daemon_start(&daemon);
	seat = seat_session();
	control_pair(&mine, &theirs);
	if (pipe(report) != 0)
		die("pipe", (long long)errno);
	session = fork();
	if (session < 0)
		die("fork", (long long)errno);
	if (session == 0) {
		(void)alarm(20);
		(void)close(mine);
		(void)close(report[0]);
		say(seat, "OPEN event9999\n");
		if (heard_line(seat, answer, sizeof(answer), 1000))
			dprintf(report[1], "%s\n", answer);
		else
			dprintf(report[1], "none\n");
		say(theirs, "READY\n");
		(void)heard_line(theirs, answer, sizeof(answer), 10000);
		_exit(0);
	}
	(void)close(theirs);
	(void)close(report[1]);
	ready = session_handoff(&daemon, mine);
	check(ready == 1, "READY wait: the session is ready");
	answer[0] = '\0';
	(void)heard_line(report[0], answer, sizeof(answer), 3000);
	check(strcmp(answer, "FAIL 2") == 0, "READY wait: the OPEN is answered within a second");
	(void)__real_waitpid(session, NULL, 0);
}

/* An OPEN asked before the greeter says RELEASED is answered while sessiond waits for it. */
static void
scenario_release_wait(
	void)
{
	struct greeter_play play;
	struct sessiond daemon;
	char answer[128];
	pid_t greeter;
	int mine;
	int theirs;
	int report;
	int seat;

	daemon_start(&daemon);
	seat = seat_session();
	control_pair(&mine, &theirs);
	memset(&play, 0, sizeof(play));
	play.open_first = 1;
	greeter = greeter_play_start(&daemon, &play, seat, &report);
	say(theirs, "READY\n");
	check(session_handoff(&daemon, mine) == 1, "RELEASED wait: the session is ready");
	answer[0] = '\0';
	(void)heard_line(report, answer, sizeof(answer), 3000);
	check(strcmp(answer, "open FAIL 2") == 0, "RELEASED wait: the OPEN is answered within a second");
#if TEST_HAS_LEFT
	sessiond_greeter_left_finish(&daemon);
#else
	sessiond_greeter_finish(&daemon);
#endif
	(void)greeter;
}

/* The greeter that ends late is not waited for, and is reaped by the later looks with no signal. */
static void
scenario_late_end(
	void)
{
	struct greeter_play play;
	struct sessiond daemon;
	char answer[128];
	long long released;
	long long returned;
	int mine;
	int theirs;
	int report;
	int seat;
	int turn;

	daemon_start(&daemon);
	seat = seat_session();
	control_pair(&mine, &theirs);
	memset(&play, 0, sizeof(play));
	play.end_after_ms = 3000;
	(void)greeter_play_start(&daemon, &play, seat, &report);
	say(theirs, "READY\n");
	check(session_handoff(&daemon, mine) == 1, "late end: the session is ready");
	returned = real_milliseconds();
	released = 0;
	answer[0] = '\0';
	(void)heard_line(report, answer, sizeof(answer), 3000);
	check(sscanf(answer, "released %lld", &released) == 1, "late end: the greeter said when it released");
	check(returned - released < 500, "late end: the hand-over returns within half a second of RELEASED");
#if TEST_HAS_LEFT
	check(daemon.greeter_left_pid > 0 && daemon.greeter_pid == 0, "late end: the greeter is left to end");
	for (turn = 0; turn < 100 && daemon.greeter_left_pid != 0; turn++) {
		usleep(100000);
		sessiond_greeter_left_tick(&daemon);
	}
	check(daemon.greeter_left_pid == 0, "late end: the greeter is reaped by a later look");
	check(strstr(log_text, "SESSIOND GREETER end pid=") != NULL, "late end: its end is logged");
	check(kill_count == 0U, "late end: no signal was sent");

	/* Long after, looks send nothing. */
	clock_offset += 20000;
	for (turn = 0; turn < 3; turn++)
		sessiond_greeter_left_tick(&daemon);
	check(kill_count == 0U, "after reaping: no signal, however late the look");
#else
	(void)turn;
	sessiond_greeter_finish(&daemon);
#endif
}

#if TEST_HAS_LEFT
/* A greeter waitpid no longer knows is forgotten, with no signal; greeter_kill stops at it too. */
static void
scenario_gone(
	void)
{
	struct greeter_play play;
	struct sessiond daemon;
	struct greeter greeter;
	long long started;
	pid_t child;
	int report;
	int seat;

	daemon_start(&daemon);
	seat = seat_session();
	memset(&play, 0, sizeof(play));
	play.stays = 1;
	child = greeter_play_start(&daemon, &play, seat, &report);
	sessiond_greeter_leave(&daemon);
	call_mode = MODE_ECHILD;
	clock_offset += 20000;
	sessiond_greeter_left_tick(&daemon);
	check(daemon.greeter_left_pid == 0, "no child: the greeter is forgotten");
	check(kill_count == 0U, "no child: no signal");

	/* greeter_kill asks it to go, and at ECHILD does not go on to SIGKILL. */
	memset(&greeter, 0, sizeof(greeter));
	greeter.pid = child;
	started = real_milliseconds();
	greeter_kill(&greeter);
	check(kill_count == 1U && kill_signals[0] == SIGTERM, "no child: greeter_kill sends SIGTERM only");
	check(real_milliseconds() - started < 500, "no child: greeter_kill returns at once");
	(void)__real_kill(child, SIGKILL);
	(void)__real_waitpid(child, NULL, 0);
}

/* A greeter that does not end is sent SIGTERM once at 10 seconds and SIGKILL once at 13. */
static void
scenario_stuck(
	void)
{
	struct greeter_play play;
	struct sessiond daemon;
	pid_t child;
	int report;
	int seat;
	int turn;

	daemon_start(&daemon);
	seat = seat_session();
	memset(&play, 0, sizeof(play));
	play.stays = 1;
	child = greeter_play_start(&daemon, &play, seat, &report);
	sessiond_greeter_leave(&daemon);
	call_mode = MODE_STUCK;
	sessiond_greeter_left_tick(&daemon);
	clock_offset = 9000;
	sessiond_greeter_left_tick(&daemon);
	check(kill_count == 0U, "stuck: nothing before 10 seconds");
	clock_offset = 10100;
	sessiond_greeter_left_tick(&daemon);
	sessiond_greeter_left_tick(&daemon);
	check(kill_count == 1U && kill_signals[0] == SIGTERM, "stuck: SIGTERM once at 10 seconds");
	clock_offset = 13100;
	sessiond_greeter_left_tick(&daemon);
	check(kill_count == 2U && kill_signals[1] == SIGKILL, "stuck: SIGKILL once at 13 seconds");
	clock_offset = 30000;
	for (turn = 0; turn < 3; turn++)
		sessiond_greeter_left_tick(&daemon);
	check(kill_count == 2U, "stuck: nothing more after");
	check(daemon.greeter_left_pid == child, "stuck: still kept to be reaped");
	(void)__real_kill(child, SIGKILL);
	(void)__real_waitpid(child, NULL, 0);
}

/* Leaving a second greeter reaps the first; finishing reaps what is left, both kinds. */
static void
scenario_twice(
	void)
{
	struct greeter_play play;
	struct sessiond daemon;
	pid_t first;
	pid_t second;
	pid_t third;
	int report;
	int seat;

	daemon_start(&daemon);
	seat = seat_session();
	memset(&play, 0, sizeof(play));
	first = greeter_play_start(&daemon, &play, seat, &report);
	sessiond_greeter_leave(&daemon);
	second = greeter_play_start(&daemon, &play, seat, &report);
	(void)shutdown(daemon.greeter_socket, SHUT_WR);
	sessiond_greeter_leave(&daemon);
	check(daemon.greeter_left_pid == second, "twice: the second is the one left");
	check(__real_waitpid(first, NULL, WNOHANG) < 0 && errno == ECHILD, "twice: the first was reaped");
	third = greeter_play_start(&daemon, &play, seat, &report);
	sessiond_greeter_finish(&daemon);
	check(daemon.greeter_left_pid == 0 && daemon.greeter_pid == 0, "twice: finish leaves none");
	check(__real_waitpid(second, NULL, WNOHANG) < 0 && __real_waitpid(third, NULL, WNOHANG) < 0, "twice: both reaped");
}
#endif

/*
 * The hand-over after a greeter that says LOCKED as play tells (or not at
 * all), to a session that says READY (or closes its sending side first).
 * The session is to hear wanted, the lines in order, and no more.
 */
static void
lock_hand_over(
	const struct greeter_play *play,
	int ready,
	const char *wanted_first,
	const char *wanted_second,
	int locked,
	const char *name)
{
	struct sessiond daemon;
	char line[128];
	char what[160];
	int mine;
	int theirs;
	int report;
	int seat;

	daemon_start(&daemon);
	seat = seat_session();
	control_pair(&mine, &theirs);
	(void)greeter_play_start(&daemon, play, seat, &report);
	if (ready) {
		say(theirs, "READY\n");
	} else {
		(void)shutdown(theirs, SHUT_WR);
	}
	(void)snprintf(what, sizeof(what), "%s: the hand-over's answer", name);
	check(session_handoff(&daemon, mine) == ready, what);
	line[0] = '\0';
	(void)heard_line(theirs, line, sizeof(line), 1000);
	(void)snprintf(what, sizeof(what), "%s: the session hears %s first", name, wanted_first);
	check(strcmp(line, wanted_first) == 0, what);
	line[0] = '\0';
	(void)heard_line(theirs, line, sizeof(line), 500);
	(void)snprintf(what, sizeof(what), "%s: then %s", name, wanted_second[0] != '\0' ? wanted_second : "nothing");
	check(strcmp(line, wanted_second) == 0, what);
	(void)snprintf(what, sizeof(what), "%s: the session is kept as locked=%d", name, locked);
	check(daemon.session_locked == locked, what);
#if TEST_HAS_LEFT
	sessiond_greeter_left_finish(&daemon);
#else
	sessiond_greeter_finish(&daemon);
#endif
}

/* A LOCKED said after the shutdown, just before RELEASED, reaches the session before GO. */
static void
scenario_lock(
	void)
{
	struct greeter_play play;

	memset(&play, 0, sizeof(play));
	play.locked_late = 1;
	lock_hand_over(&play, 1, "LOCK", "GO", 1, "LOCKED before RELEASED");
}

/* A LOCKED said while the session was still starting waits in the socket and reaches it the same. */
static void
scenario_lock_early(
	void)
{
	struct greeter_play play;

	memset(&play, 0, sizeof(play));
	play.locked_early = 1;
	lock_hand_over(&play, 1, "LOCK", "GO", 1, "LOCKED sent early");
}

/* Without LOCKED there is no LOCK. */
static void
scenario_no_lock(
	void)
{
	struct greeter_play play;

	memset(&play, 0, sizeof(play));
	lock_hand_over(&play, 1, "GO", "", 0, "no LOCKED");
}

/* A session that did not say READY is told LOCK all the same, and no GO. */
static void
scenario_lock_not_ready(
	void)
{
	struct greeter_play play;

	memset(&play, 0, sizeof(play));
	play.locked_late = 1;
	lock_hand_over(&play, 0, "LOCK", "", 1, "no READY");
}

/* The wait for a greeter's READY at a Log Out answers nothing on the seat (as before). */
static void
scenario_prepare(
	void)
{
	struct sessiond daemon;
	struct pollfd entry;
	int seat;
	int error;

	daemon_start(&daemon);
	seat = seat_session();
	say(seat, "OPEN event9999\n");
	error = sessiond_greeter_prepare(&daemon);
	check(error == 0, "Log Out: the greeter says READY");
	entry.fd = seat;
	entry.events = POLLIN;
	entry.revents = 0;
	check(poll(&entry, 1, 0) == 0, "Log Out: the seat is not answered while READY is waited for");
	if (daemon.greeter_pid > 0) {
		(void)__real_kill(daemon.greeter_pid, SIGKILL);
		(void)__real_waitpid(daemon.greeter_pid, NULL, 0);
	}
}

/* Runs one scenario in a process of its own. */
static void
run(
	void (*scenario)(void),
	const char *name)
{
	pid_t child;
	int status;

	child = fork();
	if (child < 0)
		die("fork", (long long)errno);
	if (child == 0) {
		/* The child counts its own. */
		checks = 0U;
		failures = 0U;
		scenario();
		fflush(stderr);
		printf("%s: %u checks, %u failures\n", name, checks, failures);
		fflush(stdout);
		_exit(failures != 0U);
	}
	status = 0;
	(void)__real_waitpid(child, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		failures++;
		printf("FAIL scenario %s status=%d\n", name, status);
	}
}

int
main(void)
{
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IOLBF, 0);
	run(scenario_ready_wait, "ready-wait");
	run(scenario_release_wait, "release-wait");
	run(scenario_late_end, "late-end");
#if TEST_HAS_LEFT
	run(scenario_gone, "gone");
	run(scenario_stuck, "stuck");
	run(scenario_twice, "twice");
#endif
	run(scenario_lock, "lock");
	run(scenario_lock_early, "lock-early");
	run(scenario_no_lock, "no-lock");
	run(scenario_lock_not_ready, "lock-not-ready");
	run(scenario_prepare, "prepare");
	printf("sessiond hand-over host test: %u scenarios failed\n", failures);
	return failures != 0U;
}
