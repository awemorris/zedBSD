/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026-2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the line sessiond shows on the text console before the first
 * desktop of a boot, and of Ctrl-C under it: userland/desktop/sessiond/main.c, unchanged.
 *
 * The mark of the desktop, the kernel's variables, the console and the clock
 * are the test's own, and sessiond's main is never run.  It is built and run
 * by tests/sessiond-banner-host-test.sh.
 */

#include "sessiond.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>

/* The line the pretend kernel gives. */
#define BANNER_LINE "zedBSD Release 1.0 Version Generic"

/* The descriptor of the pretend console; no real descriptor has it. */
#define CONSOLE_DESCRIPTOR 1000

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* How many checks failed. */
static int failures;

/* What the case gives: the mark, kmsg=, the line (NULL for none), a console, and when a stop comes (-1: never). */
static int mark_there;
static const char *kmsg_value;
static const char *banner_value;
static int console_there;
static long long stop_at;

/* What is typed on the console and when (-1: nothing), whether its settings can be read, and a broken console. */
static long long typed_at;
static const char *typed_text;
static int settings_there;
static int console_broken;

/* The pretended time in milliseconds, and what reached the console and when. */
static long long now_ms;
static char console_text[512];
static size_t console_used;
static int console_writes;
static int console_closed;
static long long written_at;

/* The console's settings now, those of the moment the line came, and how often they were changed. */
static struct termios console_settings;
static struct termios settings_at_line;
static int settings_changes;

static int test_access(const char *path, int mode);
static int test_sysctlbyname(const char *name, void *value, size_t *size, const void *new_value, size_t new_size);
static int test_open(const char *path, int flags, ...);
static ssize_t test_write(int descriptor, const void *bytes, size_t size);
static int test_close(int descriptor);
static ssize_t test_read(int descriptor, void *bytes, size_t size);
static int test_tcgetattr(int descriptor, struct termios *settings);
static int test_tcsetattr(int descriptor, int action, const struct termios *settings);
static int test_poll(struct pollfd *entries, nfds_t count, int milliseconds);
static int test_nanosleep(const struct timespec *wanted, struct timespec *left);
static int test_clock_gettime(clockid_t clock, struct timespec *result);
static void pass_time(long long milliseconds);
static void reset(void);
static void case_first_desktop(void);
static void case_shown_once(void);
static void case_quiet(void);
static void case_no_line(void);
static void case_no_console(void);
static void case_stopped(int pipe_there);
static void case_interrupt(int pipe_there);
static void case_other_keys(void);
static void case_stop_wins(void);
static void case_no_settings(void);
static void case_broken_console(void);
static void check_settings_back(void);

/* The included source meets the test's calls, not the system's. */
#define access test_access
#define sysctlbyname test_sysctlbyname
#define open test_open
#define write test_write
#define close test_close
#define read test_read
#define tcgetattr test_tcgetattr
#define tcsetattr test_tcsetattr
#define poll test_poll
#define nanosleep test_nanosleep
#define clock_gettime test_clock_gettime
#define main sessiond_main
#ifndef SESSIOND_MAIN_C
#define SESSIOND_MAIN_C "userland/desktop/sessiond/main.c"
#endif
#include SESSIOND_MAIN_C
#undef main
#undef access
#undef sysctlbyname
#undef open
#undef write
#undef close
#undef read
#undef tcgetattr
#undef tcsetattr
#undef poll
#undef nanosleep
#undef clock_gettime

/*
 * Runs the cases.
 */
int
main(
	void)
{
	/* Each starts from the first state. */
	case_first_desktop();
	case_shown_once();
	case_quiet();
	case_no_line();
	case_no_console();
	case_stopped(1);
	case_stopped(0);
	case_interrupt(1);
	case_interrupt(0);
	case_other_keys();
	case_stop_wins();
	case_no_settings();
	case_broken_console();

	/* Reports the failed checks. */
	if (failures != 0) {
		printf("%d failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Reports whether the mark of a desktop is there; no other path is asked for. */
static int
test_access(
	const char *path,
	int mode)
{
	int differs;

	(void)mode;
	differs = strcmp(path, "/run/desktop-shown");
	CHECK(differs == 0, "the mark is the one asked for");
	if (mark_there)
		return 0;
	errno = ENOENT;
	return -1;
}

/* Gives the pretend kernel's variables. */
static int
test_sysctlbyname(
	const char *name,
	void *value,
	size_t *size,
	const void *new_value,
	size_t new_size)
{
	const char *text;
	size_t length;
	int differs;

	(void)new_value;
	(void)new_size;

	/* kmsg= of the boot; a boot without it gives an empty value. */
	text = NULL;
	differs = strcmp(name, "kern.boot.kmsg");
	if (differs == 0)
		text = kmsg_value;

	/* The line of the system. */
	differs = strcmp(name, "kern.banner");
	if (differs == 0)
		text = banner_value;
	if (text == NULL) {
		errno = ENOENT;
		return -1;
	}

	/* The text with its NUL. */
	length = strlen(text) + 1U;
	if (length > *size) {
		errno = ENOMEM;
		return -1;
	}
	memcpy(value, text, length);
	*size = length;
	return 0;
}

/* Opens the pretend console, for writing and not as the controlling terminal. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	int differs;

	differs = strcmp(path, "/dev/console");
	if (differs != 0 || !console_there) {
		errno = ENOENT;
		return -1;
	}
	CHECK((flags & O_NOCTTY) != 0, "the console is not made the controlling terminal");
	return CONSOLE_DESCRIPTOR;
}

/* Keeps what reaches the console. */
static ssize_t
test_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	CHECK(descriptor == CONSOLE_DESCRIPTOR, "only the console is written");
	if (size < sizeof(console_text) - console_used) {
		memcpy(console_text + console_used, bytes, size);
		console_used += size;
	}
	console_writes++;
	written_at = now_ms;
	settings_at_line = console_settings;
	return (ssize_t)size;
}

/* Notes that the console was given back. */
static int
test_close(
	int descriptor)
{
	if (descriptor == CONSOLE_DESCRIPTOR)
		console_closed++;
	return 0;
}

/* Gives what was typed, once. */
static ssize_t
test_read(
	int descriptor,
	void *bytes,
	size_t size)
{
	size_t length;

	CHECK(descriptor == CONSOLE_DESCRIPTOR, "only the console is read");
	if (console_broken) {
		errno = EIO;
		return -1;
	}
	length = strlen(typed_text);
	if (length > size)
		length = size;
	memcpy(bytes, typed_text, length);
	typed_at = -1;
	return (ssize_t)length;
}

/* Gives the console's settings. */
static int
test_tcgetattr(
	int descriptor,
	struct termios *settings)
{
	CHECK(descriptor == CONSOLE_DESCRIPTOR, "the settings are the console's");
	if (!settings_there) {
		errno = ENOTTY;
		return -1;
	}
	*settings = console_settings;
	return 0;
}

/* Changes the console's settings. */
static int
test_tcsetattr(
	int descriptor,
	int action,
	const struct termios *settings)
{
	(void)action;
	CHECK(descriptor == CONSOLE_DESCRIPTOR, "the settings changed are the console's");
	console_settings = *settings;
	settings_changes++;
	return 0;
}

/* Waits in the pretended time; the stop pipe and the console's keys wake it. */
static int
test_poll(
	struct pollfd *entries,
	nfds_t count,
	int milliseconds)
{
	nfds_t index;
	int ready;

	/* A key already typed, or a broken console, is there at once; else the time goes by up to what comes first. */
	for (index = 0; index < count; index++) {
		entries[index].revents = 0;
		if (entries[index].fd == CONSOLE_DESCRIPTOR && typed_at >= 0 && typed_at - now_ms < milliseconds)
			milliseconds = typed_at > now_ms ? (int)(typed_at - now_ms) : 0;
		if (entries[index].fd == CONSOLE_DESCRIPTOR && console_broken)
			milliseconds = 0;
	}
	pass_time(milliseconds);

	/* What woke the wait. */
	ready = 0;
	for (index = 0; index < count; index++) {
		if (entries[index].fd == 3 && sessiond_stopping)
			entries[index].revents = POLLIN;
		if (entries[index].fd == CONSOLE_DESCRIPTOR && typed_at >= 0 && now_ms >= typed_at)
			entries[index].revents = POLLIN;
		if (entries[index].fd == CONSOLE_DESCRIPTOR && console_broken)
			entries[index].revents = POLLERR;
		if (entries[index].revents != 0)
			ready++;
	}
	return ready;
}

/* Sleeps in the pretended time. */
static int
test_nanosleep(
	const struct timespec *wanted,
	struct timespec *left)
{
	(void)left;
	pass_time((long long)wanted->tv_sec * 1000LL + wanted->tv_nsec / 1000000L);
	return 0;
}

/* Gives the pretended time. */
static int
test_clock_gettime(
	clockid_t clock,
	struct timespec *result)
{
	(void)clock;
	result->tv_sec = (time_t)(now_ms / 1000LL);
	result->tv_nsec = (long)(now_ms % 1000LL) * 1000000L;
	return 0;
}

/* Moves the time on, no further than the moment a stop comes. */
static void
pass_time(
	long long milliseconds)
{
	if (stop_at >= 0 && now_ms + milliseconds >= stop_at) {
		now_ms = stop_at;
		sessiond_stopping = 1;
		return;
	}
	now_ms += milliseconds;
}

/* The first state: a boot with the text console on the screen and no desktop yet. */
static void
reset(
	void)
{
	mark_there = 0;
	kmsg_value = "";
	banner_value = BANNER_LINE;
	console_there = 1;
	stop_at = -1;
	typed_at = -1;
	typed_text = "";
	settings_there = 1;
	console_broken = 0;
	memset(&console_settings, 0, sizeof(console_settings));
	console_settings.c_lflag = ECHO | ICANON | IEXTEN | ISIG;
	console_settings.c_cc[VMIN] = 7;
	settings_changes = 0;
	now_ms = 5000;
	memset(console_text, 0, sizeof(console_text));
	console_used = 0;
	console_writes = 0;
	console_closed = 0;
	written_at = -1;
	sessiond_stopping = 0;
	main_desktop_marked = 0;
	main_stop_pipe[0] = 3;
}

/* The line as the getty shows it, then a second. */
static void
case_first_desktop(
	void)
{
	int interrupted;
	int differs;

	reset();
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	differs = strcmp(console_text, "\n" BANNER_LINE "\n");
	CHECK(differs == 0, "first desktop: the line under an empty one");
	CHECK(console_writes == 1, "first desktop: one write");
	CHECK(console_closed == 1, "first desktop: the console is closed");
	CHECK(written_at == 5000, "first desktop: the line comes at once");
	CHECK(now_ms == 6000, "first desktop: a second passes");
	check_settings_back();

	/* The debug boot has its console on the screen too, and a kernel without the variable. */
	reset();
	kmsg_value = "console";
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 1 && now_ms == 6000, "debug boot: the line and the second");
	reset();
	kmsg_value = NULL;
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 1 && now_ms == 6000, "no kern.boot.kmsg: the line and the second");
}

/* After a desktop of the boot: nothing. */
static void
case_shown_once(
	void)
{
	int interrupted;

	reset();
	mark_there = 1;
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 0, "after a desktop: no line");
	CHECK(now_ms == 5000, "after a desktop: no wait");
}

/* A console that is not on the screen: nothing. */
static void
case_quiet(
	void)
{
	int interrupted;

	reset();
	kmsg_value = "quiet";
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 0, "quiet boot: no line");
	CHECK(now_ms == 5000, "quiet boot: no wait");
}

/* A kernel that does not give the line, or gives an empty one. */
static void
case_no_line(
	void)
{
	int interrupted;

	reset();
	banner_value = NULL;
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 0 && now_ms == 5000, "no kern.banner: no line and no wait");
	reset();
	banner_value = "";
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 0 && now_ms == 5000, "empty kern.banner: no line and no wait");
}

/* A console that cannot be opened. */
static void
case_no_console(
	void)
{
	int interrupted;

	reset();
	console_there = 0;
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 0 && now_ms == 5000, "no console: no line and no wait");
}

/* A request to stop ends the wait, with the stop pipe and without it. */
static void
case_stopped(
	int pipe_there)
{
	int interrupted;

	reset();
	if (!pipe_there)
		main_stop_pipe[0] = -1;
	stop_at = 5300;
	interrupted = main_boot_banner();
	CHECK(!interrupted, "no Ctrl-C: a desktop");
	CHECK(console_writes == 1, "stopped: the line was shown");
	CHECK(now_ms == 5300, "stopped: the wait ends with the request");
	check_settings_back();
}

/* Ctrl-C under the line: the console's login, at once, with the stop pipe and without it. */
static void
case_interrupt(
	int pipe_there)
{
	int interrupted;

	reset();
	if (!pipe_there)
		main_stop_pipe[0] = -1;
	typed_at = 5400;
	typed_text = "\003";
	interrupted = main_boot_banner();
	CHECK(interrupted == 1, "Ctrl-C: the console is wanted");
	CHECK(now_ms == 5400, "Ctrl-C: the wait ends with it");
	CHECK((settings_at_line.c_lflag & (ECHO | ICANON | ISIG)) == 0, "Ctrl-C: it is a byte, unseen, when the line comes");
	CHECK(console_closed == 1, "Ctrl-C: the console is closed");
	check_settings_back();

	/* Among other keys too, and when it was typed by the time the wait begins. */
	reset();
	typed_at = 5000;
	typed_text = "ab\003c";
	interrupted = main_boot_banner();
	CHECK(interrupted == 1 && now_ms == 5000, "Ctrl-C among other keys");
	check_settings_back();
}

/* Other keys change nothing. */
static void
case_other_keys(
	void)
{
	int interrupted;

	reset();
	typed_at = 5400;
	typed_text = "abc\r";
	interrupted = main_boot_banner();
	CHECK(!interrupted, "other keys: a desktop");
	CHECK(now_ms == 6000, "other keys: the whole second");
	check_settings_back();
}

/* A request to stop at the same moment wins over Ctrl-C. */
static void
case_stop_wins(
	void)
{
	int interrupted;

	reset();
	stop_at = 5300;
	typed_at = 5300;
	typed_text = "\003";
	interrupted = main_boot_banner();
	CHECK(!interrupted, "stop and Ctrl-C: the stop wins");
	check_settings_back();
}

/* A console whose settings cannot be read: the line and the second, and no keys. */
static void
case_no_settings(
	void)
{
	int interrupted;

	reset();
	settings_there = 0;
	typed_at = 5400;
	typed_text = "\003";
	interrupted = main_boot_banner();
	CHECK(!interrupted && now_ms == 6000, "no settings: the line and the whole second");
	CHECK(settings_changes == 0, "no settings: none are changed");
}

/* A console that fails is listened to no more, and the second goes by. */
static void
case_broken_console(
	void)
{
	int interrupted;

	reset();
	console_broken = 1;
	interrupted = main_boot_banner();
	CHECK(!interrupted && now_ms == 6000, "broken console: the whole second");
	check_settings_back();
}

/* Checks that the console has the settings the case began with. */
static void
check_settings_back(
	void)
{
	CHECK(settings_changes == 2, "the settings are changed and given back");
	CHECK(console_settings.c_lflag == (ECHO | ICANON | IEXTEN | ISIG), "the modes are as before");
	CHECK(console_settings.c_cc[VMIN] == 7, "the characters are as before");
}
