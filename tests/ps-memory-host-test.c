/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the memory ps shows (userland/base/ps/main.c): the rss,
 * pss, uss and gpu columns are the sizes the kernel gives in KiB, "-" for what it
 * does not give, and the kernel is asked only for the processes that are
 * written, only when a column shows memory, and for the walk of the pages
 * only when pss or uss does.  The expected values are worked out from the
 * sizes the fake kernel gives, not taken from the code.
 *
 * main.c is included, not linked, so that the check can put a fake kernel
 * in place of ioctl, open and close.
 *
 * cc -std=c99 -D_GNU_SOURCE -O1 -Wall -Wextra -Werror -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ps-memory-host-test.c userland/base/ps/snapshot.c \
 *    userland/base/ps/state.c -o <out> && <out>
 *
 * The last line is "ps-memory-host-test: PASS".
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int fake_open(const char *path, int flags);
static int fake_close(int descriptor);
static int fake_ioctl(int descriptor, unsigned long request, void *argument);

#define open(path, flags) fake_open(path, flags)
#define close(descriptor) fake_close(descriptor)
#define ioctl(descriptor, request, argument) fake_ioctl(descriptor, request, argument)
#define main ps_main
#ifndef PS_MAIN_SOURCE
#define PS_MAIN_SOURCE "../userland/base/ps/main.c"
#endif
#include PS_MAIN_SOURCE
#undef main
#undef open
#undef close
#undef ioctl

/*
 * The processes of the fake kernel: one the caller may see whole, one of
 * another user, one that ended meanwhile, and one that is not selected.
 */
#define PID_OWN		10
#define PID_OTHER	11
#define PID_GONE	12
#define PID_UNASKED	13

/* The sizes of the fake processes: none is a whole number of KiB but the resident one. */
#define OWN_RESIDENT	(300U * 4096U)
#define OWN_PROPORTIONAL	(100U * 4096U + 1365U)
#define OWN_UNIQUE	(7U * 4096U)
#define OTHER_RESIDENT	(5ULL * 1024U * 1024U * 1024U)

/* How many times the memory was asked for, with which flags last, and whether the kernel has the request. */
static unsigned asked;
static uint32_t asked_flags;
static int asked_unselected;
static int kernel_old;

/* The number of checks that failed, and of those made. */
static unsigned failures;
static unsigned checks;

static void take(const char *format, struct ps_request *request, struct ps_snapshot *snapshot);
static void check_number(const char *what, uint64_t actual, uint64_t expected);
static void check_value(const struct ps_request *request, const struct ps_snapshot *snapshot, size_t process, size_t column, const char *expected);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	struct ps_request request;
	struct ps_snapshot snapshot;
	char *arguments[2];

	/* Without a memory column the kernel is not asked. */
	take("pid,vsz", &request, &snapshot);
	check_number("asked for vsz", asked, 0);

	/* The resident size takes no walk, and is known of every user's process. */
	take("pid,rss", &request, &snapshot);
	check_number("asked for rss", asked, 3);
	check_number("flags for rss", asked_flags, 0);
	check_number("not written, not asked", (uint64_t)asked_unselected, 0);
	check_value(&request, &snapshot, 0, 1, "1200");
	check_value(&request, &snapshot, 1, 1, "5242880");
	check_value(&request, &snapshot, 2, 1, "-");

	/* The walk is asked for, and what the kernel keeps back is not shown as zero. */
	take("rss,pss,uss", &request, &snapshot);
	check_number("asked for pss", asked, 3);
	check_number("flags for pss", asked_flags, KERN_SYSTEM_PROCESS_MEMORY_DETAIL);
	check_value(&request, &snapshot, 0, 0, "1200");
	check_value(&request, &snapshot, 0, 1, "401");
	check_value(&request, &snapshot, 0, 2, "28");
	check_value(&request, &snapshot, 1, 0, "5242880");
	check_value(&request, &snapshot, 1, 1, "-");
	check_value(&request, &snapshot, 1, 2, "-");

	/* The GPU's memory takes no walk, and is not known where the driver does not count. */
	take("gpu,gpulocal,gpuimp", &request, &snapshot);
	check_number("flags for gpu", asked_flags, 0);
	check_value(&request, &snapshot, 0, 0, "64");
	check_value(&request, &snapshot, 0, 1, "0");
	check_value(&request, &snapshot, 0, 2, "8192");
	check_value(&request, &snapshot, 1, 0, "-");
	check_value(&request, &snapshot, 1, 1, "-");

	/* A kernel without the request. */
	kernel_old = 1;
	take("rss,uss", &request, &snapshot);
	check_value(&request, &snapshot, 0, 0, "-");
	check_value(&request, &snapshot, 0, 1, "-");
	kernel_old = 0;

	/* The form of "ps aux" has the resident size after the virtual one. */
	memset(&request, 0, sizeof(request));
	arguments[0] = "ps";
	arguments[1] = "aux";
	check_number("aux", (uint64_t)ps_parse_options(2, arguments, &request), 0);
	check_number("column after vsz", (uint64_t)request.columns[4].kind, PS_FIELD_RSS);
	check_number("heading", (uint64_t)strcmp(request.columns[4].header, "RSS"), 0);

	/* Reports the result. */
	if (failures != 0) {
		printf("ps-memory-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}
	printf("ps-memory-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Takes a snapshot of the four processes, of which three are selected, in a format. */
static void
take(
	const char *format,
	struct ps_request *request,
	struct ps_snapshot *snapshot)
{
	static struct ps_process items[4];
	size_t index;

	/* Selects the first three by their IDs. */
	memset(request, 0, sizeof(*request));
	request->pids.given = 1;
	request->pids.count = 3;
	request->pids.values[0] = PID_OWN;
	request->pids.values[1] = PID_OTHER;
	request->pids.values[2] = PID_GONE;
	check_number("format", (uint64_t)ps_parse_format(format, request), 0);

	/* The processes, in the order of their IDs. */
	memset(items, 0, sizeof(items));
	for (index = 0; index < 4; index++)
		items[index].info.pid = (int32_t)(PID_OWN + index);
	snapshot->items = items;
	snapshot->count = 4;
	snapshot->capacity = 4;

	/* Asks for the memory the format needs. */
	asked = 0;
	asked_flags = 0;
	asked_unselected = 0;
	ps_memory_load(request, snapshot, 1);
}

/* Checks the text of one column of one process. */
static void
check_value(
	const struct ps_request *request,
	const struct ps_snapshot *snapshot,
	size_t process,
	size_t column,
	const char *expected)
{
	char buffer[64];
	int differs;

	checks++;
	ps_value(&request->columns[column], &snapshot->items[process], buffer, sizeof(buffer));
	differs = strcmp(buffer, expected);
	if (differs != 0) {
		failures++;
		printf("FAIL: process %zu column %zu is \"%s\", not \"%s\"\n", process, column, buffer, expected);
	}
}

/* Checks one number. */
static void
check_number(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL: %s is %llu, not %llu\n", what, (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Opens the fake system device. */
static int
fake_open(
	const char *path,
	int flags)
{
	(void)path;
	(void)flags;
	return 3;
}

/* Closes it. */
static int
fake_close(
	int descriptor)
{
	(void)descriptor;
	return 0;
}

/* The fake kernel: the memory of its processes, the walk only of the caller's own. */
static int
fake_ioctl(
	int descriptor,
	unsigned long request,
	void *argument)
{
	struct system_process_memory *memory;

	/* Answers only the request for memory. */
	(void)descriptor;
	if (kernel_old || request != (unsigned long)KERN_SYSTEM_GET_PROCESS_MEMORY) {
		errno = ENOTTY;
		return -1;
	}

	/* Counts the question. */
	memory = argument;
	asked++;
	asked_flags = memory->flags;
	if (memory->pid == PID_UNASKED)
		asked_unselected = 1;

	/* A process that ended has no memory to tell. */
	if (memory->pid != PID_OWN && memory->pid != PID_OTHER) {
		errno = ENOENT;
		return -1;
	}

	/* The resident size of any process, and the walk of the caller's own. */
	memory->valid = KERN_SYSTEM_PROCESS_MEMORY_HAS_RESIDENT;
	memory->resident = OTHER_RESIDENT;
	if (memory->pid == PID_OWN) {
		memory->resident = OWN_RESIDENT;
		memory->valid |= KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU;
		memory->gpu_system = 64U * 1024U;
		memory->gpu_imported = 8U * 1024U * 1024U;
		if (memory->flags != 0) {
			memory->valid |= KERN_SYSTEM_PROCESS_MEMORY_HAS_DETAIL;
			memory->proportional = OWN_PROPORTIONAL;
			memory->unique = OWN_UNIQUE;
		}
	}
	return 0;
}
