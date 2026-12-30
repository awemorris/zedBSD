/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the mark sessiond keeps while the login screen or a
 * desktop is on the display (userland/desktop/sessiond/login-mark.c).
 *
 * It calls sessiond_login_shown and sessiond_login_gone in the order
 * sessiond does at each step of a login, on a file in a directory of its
 * own, and looks at the file after each step.  An old file is told from a
 * new one by holding the old one open, so its inode is not used again.
 *
 *   sh tests/sessiond-login-mark-host-test.sh
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The mark of this run, in the directory the script gives. */
static char mark_path[512];
#define SESSIOND_LOGIN_MARK	mark_path

#ifndef LOGIN_MARK_SOURCE
#define LOGIN_MARK_SOURCE	"userland/desktop/sessiond/login-mark.c"
#endif
#include LOGIN_MARK_SOURCE

/* The modification time given to a mark, so that a later change shows. */
#define OLD_SECONDS	1000000

/* The checks that failed, the checks made, and the lines logged. */
static unsigned failures;
static unsigned checks;
static unsigned log_lines;

/* Counts what login-mark.c logs. */
void
sessiond_log(
	const char *format,
	...)
{
	(void)format;
	log_lines++;
}

static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/* Tells whether the mark is there. */
static int
present(void)
{
	struct stat status;

	return stat(mark_path, &status) == 0;
}

/* Opens the mark there is, so that its inode is kept while it is compared. */
static int
hold(void)
{
	return open(mark_path, O_RDONLY | O_CLOEXEC);
}

/* Tells whether the mark there is now is the file held. */
static int
is_held(
	int held)
{
	struct stat old;
	struct stat now;

	if (fstat(held, &old) != 0 || stat(mark_path, &now) != 0)
		return 0;
	return old.st_dev == now.st_dev && old.st_ino == now.st_ino;
}

/* Gives the mark an old modification time. */
static void
age(void)
{
	struct timespec times[2];

	times[0].tv_sec = OLD_SECONDS;
	times[0].tv_nsec = 0;
	times[1] = times[0];
	check(utimensat(AT_FDCWD, mark_path, times, 0) == 0, "the mark is aged");
}

/* Tells whether the mark still has the old modification time. */
static int
is_old(void)
{
	struct stat status;

	if (stat(mark_path, &status) != 0)
		return 0;
	return status.st_mtime == OLD_SECONDS;
}

/* The steps of a boot with a login, a crash, a Log Out and the end. */
static void
steps(void)
{
	struct sessiond daemon;
	struct stat status;
	int held;
	int descriptor;

	memset(&daemon, 0, sizeof(daemon));

	/* sessiond starts: a mark left from before goes; none to remove is fine. */
	descriptor = open(mark_path, O_WRONLY | O_CREAT, 0644);
	check(descriptor >= 0, "start: a stale mark is planted");
	(void)close(descriptor);
	sessiond_login_gone(NULL);
	check(!present(), "start: the stale mark goes");
	sessiond_login_gone(NULL);
	sessiond_login_gone(&daemon);
	check(!present() && log_lines == 0U, "start: nothing to remove is not an error");

	/* The greeter says READY. */
	sessiond_login_shown();
	check(present(), "greeter ready: the mark is made");
	memset(&status, 0, sizeof(status));
	check(stat(mark_path, &status) == 0 && status.st_size == 0, "greeter ready: the mark is empty");
	check((status.st_mode & 07777) == 0644, "greeter ready: the mark's mode is 0644");
	held = hold();
	age();

	/* A login: the greeter stays on the screen until the session is ready. */
	daemon.greeter_pid = 123;
	sessiond_login_gone(&daemon);
	check(is_held(held) && is_old(), "login: a greeter on the screen keeps the mark");

	/* The session says READY: the same mark, untouched. */
	sessiond_login_shown();
	check(is_held(held) && is_old(), "session ready: the mark is left as it is");
	check(log_lines == 0U, "session ready: an existing mark is not an error");

	/* The session crashes, no greeter left: gone after session.c's and main.c's calls. */
	daemon.greeter_pid = 0;
	sessiond_login_gone(&daemon);
	check(!present(), "crash: the mark goes");
	sessiond_login_gone(&daemon);
	check(!present() && log_lines == 0U, "crash: removing again is fine");

	/* The same user's session again says READY: a new mark. */
	sessiond_login_shown();
	check(present() && !is_held(held), "restart: a new mark is made");
	(void)close(held);
	held = hold();
	age();

	/* Log Out: the next greeter is up before the session ends. */
	daemon.greeter_pid = 456;
	sessiond_login_gone(&daemon);
	sessiond_login_gone(&daemon);
	check(is_held(held) && is_old(), "log out: the mark stays");
	sessiond_login_shown();
	check(is_held(held) && is_old(), "log out: the new greeter keeps the mark");

	/* The greeter failed, or ended by itself. */
	daemon.greeter_pid = 0;
	sessiond_login_gone(NULL);
	check(!present(), "greeter end: the mark goes");

	/* The console takes over, or sessiond is stopped, even with a greeter recorded. */
	sessiond_login_shown();
	check(present() && !is_held(held), "greeter again: a new mark is made");
	daemon.greeter_pid = 456;
	sessiond_login_gone(&daemon);
	check(present(), "stop: the greeter still recorded keeps the mark");
	sessiond_login_gone(NULL);
	check(!present(), "stop: the mark goes with no greeter");
	(void)close(held);
	check(log_lines == 0U, "no step logged an error");
}

/* A directory that cannot be written: the mark is only noted as missed. */
static void
unwritable(
	const char *directory)
{
	check(chmod(directory, 0500) == 0, "unwritable: the directory is closed");
	log_lines = 0U;
	sessiond_login_shown();
	check(!present() && log_lines == 1U, "unwritable: a mark that cannot be made is one line");

	check(chmod(directory, 0700) == 0, "unwritable: the directory is opened");
	sessiond_login_shown();
	check(chmod(directory, 0500) == 0, "unwritable: the directory is closed again");
	log_lines = 0U;
	sessiond_login_gone(NULL);
	check(present() && log_lines == 1U, "unwritable: a mark that cannot be removed is one line");

	check(chmod(directory, 0700) == 0, "unwritable: the directory is opened again");
	sessiond_login_gone(NULL);
}

int
main(
	int count,
	char **arguments)
{
	if (count != 2) {
		printf("usage: %s DIRECTORY\n", arguments[0]);
		return 2;
	}
	(void)snprintf(mark_path, sizeof(mark_path), "%s/login-shown", arguments[1]);

	/* A tight umask must not narrow the mark's mode. */
	(void)umask(077);
	steps();
	unwritable(arguments[1]);

	printf("sessiond-login-mark: %u checks, %u failures\n", checks, failures);
	return failures == 0U ? 0 : 1;
}
