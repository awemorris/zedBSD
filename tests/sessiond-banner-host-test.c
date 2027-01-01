/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026-2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the line sessiond shows on the text console before the first
 * desktop of a boot: userland/desktop/sessiond/main.c, unchanged.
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

/* The pretended time in milliseconds, and what reached the console and when. */
static long long now_ms;
static char console_text[512];
static size_t console_used;
static int console_writes;
static int console_closed;
static long long written_at;

static int test_access(const char *path, int mode);
static int test_sysctlbyname(const char *name, void *value, size_t *size, const void *new_value, size_t new_size);
static int test_open(const char *path, int flags, ...);
static ssize_t test_write(int descriptor, const void *bytes, size_t size);
static int test_close(int descriptor);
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

/* The included source meets the test's calls, not the system's. */
#define access test_access
#define sysctlbyname test_sysctlbyname
#define open test_open
#define write test_write
#define close test_close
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

/* Waits in the pretended time; the stop pipe wakes it when the stop comes. */
static int
test_poll(
	struct pollfd *entries,
	nfds_t count,
	int milliseconds)
{
	(void)count;
	pass_time(milliseconds);
	if (!sessiond_stopping)
		return 0;
	entries[0].revents = POLLIN;
	return 1;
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
	int differs;

	reset();
	main_boot_banner();
	differs = strcmp(console_text, "\n" BANNER_LINE "\n");
	CHECK(differs == 0, "first desktop: the line under an empty one");
	CHECK(console_writes == 1, "first desktop: one write");
	CHECK(console_closed == 1, "first desktop: the console is closed");
	CHECK(written_at == 5000, "first desktop: the line comes at once");
	CHECK(now_ms == 6000, "first desktop: a second passes");

	/* The debug boot has its console on the screen too, and a kernel without the variable. */
	reset();
	kmsg_value = "console";
	main_boot_banner();
	CHECK(console_writes == 1 && now_ms == 6000, "debug boot: the line and the second");
	reset();
	kmsg_value = NULL;
	main_boot_banner();
	CHECK(console_writes == 1 && now_ms == 6000, "no kern.boot.kmsg: the line and the second");
}

/* After a desktop of the boot: nothing. */
static void
case_shown_once(
	void)
{
	reset();
	mark_there = 1;
	main_boot_banner();
	CHECK(console_writes == 0, "after a desktop: no line");
	CHECK(now_ms == 5000, "after a desktop: no wait");
}

/* A console that is not on the screen: nothing. */
static void
case_quiet(
	void)
{
	reset();
	kmsg_value = "quiet";
	main_boot_banner();
	CHECK(console_writes == 0, "quiet boot: no line");
	CHECK(now_ms == 5000, "quiet boot: no wait");
}

/* A kernel that does not give the line, or gives an empty one. */
static void
case_no_line(
	void)
{
	reset();
	banner_value = NULL;
	main_boot_banner();
	CHECK(console_writes == 0 && now_ms == 5000, "no kern.banner: no line and no wait");
	reset();
	banner_value = "";
	main_boot_banner();
	CHECK(console_writes == 0 && now_ms == 5000, "empty kern.banner: no line and no wait");
}

/* A console that cannot be opened. */
static void
case_no_console(
	void)
{
	reset();
	console_there = 0;
	main_boot_banner();
	CHECK(console_writes == 0 && now_ms == 5000, "no console: no line and no wait");
}

/* A request to stop ends the wait, with the stop pipe and without it. */
static void
case_stopped(
	int pipe_there)
{
	reset();
	if (!pipe_there)
		main_stop_pipe[0] = -1;
	stop_at = 5300;
	main_boot_banner();
	CHECK(console_writes == 1, "stopped: the line was shown");
	CHECK(now_ms == 5300, "stopped: the wait ends with the request");
}
