/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the processes top takes and compares
 * (userland/base/top/main.c): the snapshot holds every process however many
 * there are, the sample kept for the next draw holds them all too, the
 * match of a process with the sample finds it by one pass over both (the
 * processes and the sample are in the order of their IDs) whether the two
 * hold the same processes or not, and a draw counts every process.  The
 * expected values are worked out from the processes the fake kernel gives
 * (its ioctl replaces the real one), not taken from the code.
 *
 * main.c is included, not linked, so that its static functions can be
 * called; its main is renamed.  The host has no <sys/sysctl.h>, so a stub
 * of it is on the include path.
 *
 * cc -std=c99 -D_DEFAULT_SOURCE -O1 -Wall -Wextra -Werror -Dmain=top_main \
 *    -Wno-format-truncation -Itests/top-host-stubs -Iinclude -I. \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    -include tests/host-getprogname.h \
 *    tests/top-process-host-test.c userland/base/common/command.c \
 *    userland/base/ps/state.c -o <out> && <out>
 *
 * The last line is "top-process-host-test: PASS".
 */

#ifndef TOP_SOURCE
#define TOP_SOURCE "../userland/base/top/main.c"
#endif
#include TOP_SOURCE
#undef main

#include <stdarg.h>

/* The memory of the fake machine: 1 GiB. */
#define FAKE_MEMORY	(1024ULL * 1024U * 1024U)

/* The number of checks that failed. */
static unsigned failures;

/* The number of checks made. */
static unsigned checks;

/* How many processes the fake kernel has, and which GET_PROCESS call fails (0 for none). */
static size_t fake_total;
static size_t fake_fail_at;
static size_t fake_calls;

static void check_number(const char *what, uint64_t actual, uint64_t expected);
static int32_t fake_pid(size_t index);
static uint64_t fake_ticks(size_t index);
static unsigned fake_state(size_t index);
static unsigned fake_kernel_state(size_t index);
static void check_snapshot(size_t total);
static void check_remember(size_t total);
static void check_match(const char *what, size_t previous_total, size_t previous_step, size_t current_total,
    size_t current_step);
static void check_draw(size_t total);
static void check_memory(void);
static void check_memory_line(const char *text, size_t index, const char *expected);
static void forget(void);

/* The fake kernel: the processes of the system device. */
int
ioctl(
	int fd,
	unsigned long request,
	...)
{
	struct process_info *process;
	struct vm_statistics *vm;
	struct system_process_memory *usage;
	va_list ap;
	void *argument;
	size_t index;

	(void)fd;
	va_start(ap, request);
	argument = va_arg(ap, void *);
	va_end(ap);

	/* The memory statistics: all zero. */
	if (request == KERN_SYSTEM_GET_VMSTAT) {
		vm = argument;
		memset(vm, 0, sizeof(*vm));
		vm->physical_total = FAKE_MEMORY;
		return 0;
	}

	/* The memory of the first process; the second has ended, and the third's is not told. */
	if (request == KERN_SYSTEM_GET_PROCESS_MEMORY) {
		usage = argument;
		if (usage->pid == fake_pid(0) && usage->flags == 0) {
			usage->valid = KERN_SYSTEM_PROCESS_MEMORY_HAS_RESIDENT;
			usage->resident = FAKE_MEMORY / 8U;
			usage->shared = FAKE_MEMORY / 64U;
			usage->valid |= KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU;
			usage->gpu_system = 3U * 1024U * 1024U;
			usage->gpu_local = 2U * 1024U * 1024U;
			return 0;
		}
		if (usage->pid == fake_pid(2))
			return 0;
		errno = ENOENT;
		return -1;
	}

	/* The process after an ID, or the end. */
	if (request == KERN_SYSTEM_GET_PROCESS) {
		process = argument;
		fake_calls++;
		if (fake_fail_at != 0 && fake_calls == fake_fail_at) {
			errno = EIO;
			return -1;
		}
		if (process->pid == -1)
			index = 0;
		else
			index = ((size_t)process->pid - 2U) / 3U + 1U;
		if (index >= fake_total) {
			errno = ENOENT;
			return -1;
		}
		process->pid = fake_pid(index);
		process->state = fake_kernel_state(index);

		/* A sleeping process is a running one whose only thread sleeps. */
		process->threads = 1;
		if (fake_state(index) == 0U)
			process->sleeping_threads = 1;
		process->cpu_ticks = fake_ticks(index);
		snprintf(process->command, sizeof(process->command), "/bin/cmd%zu", index);
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

/* The CPU times are not read in this check. */
int
sysctlbyname(
	const char *name,
	void *old,
	size_t *old_length,
	const void *new_value,
	size_t new_length)
{
	(void)name;
	(void)old;
	(void)old_length;
	(void)new_value;
	(void)new_length;
	return -1;
}

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	static const size_t totals[] = { 0, 1, 255, 256, 257, 511, 512, 513, 1000, 5000 };
	struct process_info *processes;
	size_t count;
	size_t index;

	/* Every count around the first space and its doublings is held whole. */
	for (index = 0; index < sizeof(totals) / sizeof(totals[0]); index++) {
		check_snapshot(totals[index]);
		check_remember(totals[index]);
	}

	/* A failure of the kernel gives -1 and holds nothing (ASan finds a leak). */
	fake_total = 1000;
	fake_fail_at = 700;
	fake_calls = 0;
	processes = NULL;
	check_number("kernel failure: result", (uint64_t)(snapshot(0, &processes, &count) + 1), 0);
	check_number("kernel failure: no space", processes == NULL, 1);
	fake_fail_at = 0;

	/* The same processes before and after, and then ones that came and went. */
	check_match("same 1000", 1000, 3, 1000, 3);
	check_match("same 5000", 5000, 3, 5000, 3);
	check_match("none before", 0, 3, 1000, 3);
	check_match("none now", 1000, 3, 0, 3);
	check_match("shifted 1000", 1000, 3, 1000, 1);
	check_match("fewer before", 400, 3, 1000, 3);
	check_match("fewer now", 1000, 3, 400, 3);

	/* A draw counts every process, running and not. */
	check_draw(1);
	check_draw(255);
	check_draw(256);
	check_draw(257);
	check_draw(1000);
	check_draw(5000);

	/* The memory columns. */
	check_memory();

	/* Reports the result. */
	if (failures != 0) {
		printf("top-process-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}
	printf("top-process-host-test: PASS\n");
	return 0;
}

/* Counts one check of a number, and reports it when it is wrong. */
static void
check_number(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL %s: got %llu, expected %llu\n", what, (unsigned long long)actual,
		    (unsigned long long)expected);
	}
}

/* The process ID of the index'th fake process: ascending, with gaps. */
static int32_t
fake_pid(
	size_t index)
{
	return (int32_t)(index * 3U + 2U);
}

/* The CPU time the index'th fake process has used. */
static uint64_t
fake_ticks(
	size_t index)
{
	return (uint64_t)index * 7U + 11U;
}

/* The state number of the index'th fake process: 1 running, 2 stopped, 4 zombie, 0 and 3 the rest. */
static unsigned
fake_state(
	size_t index)
{
	static const unsigned states[] = { 1, 0, 2, 3, 4, 0 };

	return states[index % (sizeof(states) / sizeof(states[0]))];
}

/* Gives the state the kernel has for the process at an index: a sleeping one is in the running state. */
static unsigned
fake_kernel_state(
	size_t index)
{
	unsigned state;

	state = fake_state(index);
	if (state == 0U)
		return 1U;
	return state;
}

/* Takes the snapshot of total processes and checks each is held, in order, whole. */
static void
check_snapshot(
	size_t total)
{
	struct process_info *processes;
	size_t count;
	size_t index;
	size_t wrong;
	char expected[KERN_SYSTEM_PROCESS_COMMAND_MAX];
	char what[64];

	fake_total = total;
	fake_calls = 0;
	processes = NULL;
	count = 0;
	snprintf(what, sizeof(what), "snapshot N=%zu result", total);
	check_number(what, (uint64_t)snapshot(0, &processes, &count), 0);
	snprintf(what, sizeof(what), "snapshot N=%zu count", total);
	check_number(what, count, total);

	/* Every process is what the kernel gave, at its place. */
	wrong = 0;
	for (index = 0; index < count && index < total; index++) {
		snprintf(expected, sizeof(expected), "/bin/cmd%zu", index);
		if (processes[index].pid != fake_pid(index) || processes[index].state != fake_kernel_state(index) ||
		    processes[index].cpu_ticks != fake_ticks(index) ||
		    strcmp(processes[index].command, expected) != 0)
			wrong++;
	}
	snprintf(what, sizeof(what), "snapshot N=%zu wrong processes", total);
	check_number(what, wrong, 0);
	free(processes);
}

/* Keeps total processes as the sample and checks it holds every one. */
static void
check_remember(
	size_t total)
{
	struct process_info *processes;
	struct timespec when;
	size_t count;
	size_t index;
	size_t wrong;
	char what[64];

	fake_total = total;
	fake_calls = 0;
	processes = NULL;
	count = 0;
	check_number("remember: snapshot", (uint64_t)snapshot(0, &processes, &count), 0);
	memset(&when, 0, sizeof(when));
	cpu_remember(processes, count, &when);
	snprintf(what, sizeof(what), "remember N=%zu count", total);
	check_number(what, top_previous_count, total);
	wrong = 0;
	for (index = 0; index < top_previous_count && index < total; index++) {
		if (top_previous[index].pid != fake_pid(index) || top_previous[index].cpu_ticks != fake_ticks(index))
			wrong++;
	}
	snprintf(what, sizeof(what), "remember N=%zu wrong entries", total);
	check_number(what, wrong, 0);
	free(processes);
}

/* Empties the sample. */
static void
forget(void)
{
	top_previous_count = 0;
}

/*
 * Matches the processes of one set with a sample of another, in order of
 * their IDs: the sample holds previous_total processes whose IDs step by
 * previous_step from 2, the processes current_total whose IDs step by
 * current_step from 2.  A process is found when the sample has its ID, and
 * then its %CPU is worked out from the sample's time.  The cursor ends
 * within the sample: one pass.
 */
static void
check_match(
	const char *what,
	size_t previous_total,
	size_t previous_step,
	size_t current_total,
	size_t current_step)
{
	struct process_info process;
	size_t index;
	size_t cursor;
	size_t wrong;
	size_t found_count;
	size_t expected_found;
	size_t other;
	uint64_t ticks;
	uint64_t expected_ticks;
	double expected_share;
	double share;
	double elapsed;
	char name[96];

	/* The sample: IDs 2, 2 + step, ...; each one's time is its own number's. */
	forget();
	if (previous_total != 0) {
		while (top_previous_capacity < previous_total) {
			if (grow((void **)(void *)&top_previous, &top_previous_capacity, sizeof(*top_previous),
			    previous_total) != 0)
				abort();
		}
	}
	for (index = 0; index < previous_total; index++) {
		top_previous[index].pid = (int32_t)(2U + index * previous_step);
		top_previous[index].cpu_ticks = 1000U + (uint64_t)index;
	}
	top_previous_count = previous_total;

	/* Each current process, in order, against the sample. */
	cursor = 0;
	wrong = 0;
	found_count = 0;
	expected_found = 0;
	elapsed = 2.0;
	memset(&process, 0, sizeof(process));
	for (index = 0; index < current_total; index++) {
		process.pid = (int32_t)(2U + index * current_step);
		process.cpu_ticks = 5000U + (uint64_t)index;

		/* What the sample holds of it, by the rule: the same ID. */
		expected_ticks = 0;
		other = 0;
		if (process.pid >= 2 && ((size_t)process.pid - 2U) % previous_step == 0) {
			other = ((size_t)process.pid - 2U) / previous_step;
			if (other < previous_total) {
				expected_ticks = 1000U + (uint64_t)other;
				expected_found++;
			}
		}

		ticks = 0;
		if (cpu_previous_ticks(&cursor, process.pid, &ticks))
			found_count++;
		if (ticks != expected_ticks)
			wrong++;
	}
	snprintf(name, sizeof(name), "match %s: wrong times", what);
	check_number(name, wrong, 0);
	snprintf(name, sizeof(name), "match %s: found", what);
	check_number(name, found_count, expected_found);
	snprintf(name, sizeof(name), "match %s: one pass", what);
	check_number(name, cursor <= previous_total, 1);

	/* The share, over the same processes with a fresh cursor, as cpu_percent does. */
	cursor = 0;
	wrong = 0;
	for (index = 0; index < current_total; index++) {
		process.pid = (int32_t)(2U + index * current_step);
		process.cpu_ticks = 5000U + (uint64_t)index;
		expected_ticks = 0;
		if (((size_t)process.pid - 2U) % previous_step == 0 &&
		    ((size_t)process.pid - 2U) / previous_step < previous_total)
			expected_ticks = 1000U + (uint64_t)(((size_t)process.pid - 2U) / previous_step);
		expected_share = 100.0 * (double)(process.cpu_ticks - expected_ticks) /
		    (elapsed * (double)KERN_PROCESS_TIMES_HZ);
		share = cpu_percent(&process, elapsed, &cursor);
		if (share < expected_share - 0.0001 || share > expected_share + 0.0001)
			wrong++;
	}
	snprintf(name, sizeof(name), "match %s: wrong shares", what);
	check_number(name, wrong, 0);
}

/* Draws total processes in batch mode and checks the counts it writes and the lines. */
static void
check_draw(
	size_t total)
{
	char *text;
	size_t length;
	FILE *saved;
	FILE *memory;
	const char *position;
	size_t lines;
	unsigned running;
	unsigned stopped;
	unsigned zombie;
	unsigned sleeping;
	size_t index;
	unsigned long reported_total;
	unsigned reported_running;
	unsigned reported_sleeping;
	unsigned reported_stopped;
	unsigned reported_zombie;
	int matched;
	char what[64];

	fake_total = total;
	fake_calls = 0;
	forget();

	/* The counts by the rule: state 1 running, 2 stopped, 4 zombie, 0 sleeping here; 3, exiting, is in the total only. */
	running = 0;
	stopped = 0;
	zombie = 0;
	sleeping = 0;
	for (index = 0; index < total; index++) {
		if (fake_state(index) == 1U)
			running++;
		else if (fake_state(index) == 2U)
			stopped++;
		else if (fake_state(index) == 4U)
			zombie++;
		else if (fake_state(index) == 0U)
			sleeping++;
	}

	/* Draws into memory. */
	text = NULL;
	length = 0;
	memory = open_memstream(&text, &length);
	if (memory == NULL)
		abort();
	saved = stdout;
	stdout = memory;
	draw(0, 1);
	fflush(stdout);
	stdout = saved;
	fclose(memory);

	/* The Tasks line. */
	position = strstr(text, "Tasks:");
	matched = 0;
	reported_total = 0;
	reported_running = 0;
	reported_sleeping = 0;
	reported_stopped = 0;
	reported_zombie = 0;
	if (position != NULL)
		matched = sscanf(position, "Tasks: %lu total, %u running, %u sleeping, %u stopped, %u zombie",
		    &reported_total, &reported_running, &reported_sleeping, &reported_stopped, &reported_zombie);
	snprintf(what, sizeof(what), "draw N=%zu tasks line", total);
	check_number(what, (uint64_t)matched, 5);
	snprintf(what, sizeof(what), "draw N=%zu total", total);
	check_number(what, reported_total, total);
	snprintf(what, sizeof(what), "draw N=%zu running", total);
	check_number(what, reported_running, running);
	snprintf(what, sizeof(what), "draw N=%zu sleeping", total);
	check_number(what, reported_sleeping, sleeping);
	snprintf(what, sizeof(what), "draw N=%zu stopped", total);
	check_number(what, reported_stopped, stopped);
	snprintf(what, sizeof(what), "draw N=%zu zombie", total);
	check_number(what, reported_zombie, zombie);

	/* One line for each process after the column header. */
	lines = 0;
	position = strstr(text, "COMMAND\n");
	if (position != NULL) {
		for (position += strlen("COMMAND\n"); *position != '\0'; position++) {
			if (*position == '\n')
				lines++;
		}
	}
	snprintf(what, sizeof(what), "draw N=%zu process lines", total);
	check_number(what, lines, total);

	/* The sample kept for the next draw holds them all. */
	snprintf(what, sizeof(what), "draw N=%zu sample", total);
	check_number(what, top_previous_count, total);
	free(text);
}

/*
 * The memory columns of a draw: an eighth and a sixty-fourth of 1 GiB and
 * 12.5 %, 5 MiB for the GPU, and "-" for a process that ended and for one whose memory the
 * kernel does not tell.
 */
static void
check_memory(
	void)
{
	FILE *memory;
	FILE *saved;
	char *text;
	size_t length;

	/* Draws three processes into memory. */
	fake_total = 3;
	fake_calls = 0;
	fake_fail_at = 0;
	forget();
	text = NULL;
	length = 0;
	memory = open_memstream(&text, &length);
	if (memory == NULL)
		abort();
	saved = stdout;
	stdout = memory;
	draw(0, 1);
	fflush(stdout);
	stdout = saved;
	fclose(memory);

	/* Each process's line. */
	check_memory_line(text, 0, "128M 16M 5M 12.5");
	check_memory_line(text, 1, "- - - -");
	check_memory_line(text, 2, "- - - -");
	free(text);
}

/* Checks RES, SHR, GPU and %MEM of the line of one process, found by its command. */
static void
check_memory_line(
	const char *text,
	size_t index,
	const char *expected)
{
	char command[32];
	char actual[64];
	char fields[4][16];
	const char *end;
	const char *line;
	int matched;

	checks++;

	/* Finds the line that ends with the command. */
	snprintf(command, sizeof(command), " cmd%zu\n", index);
	end = strstr(text, command);
	if (end == NULL) {
		failures++;
		printf("FAIL: no line of process %zu\n", index);
		return;
	}
	line = end;
	while (line > text && line[-1] != '\n')
		line--;

	/* The columns before the command leave an 80-column line room for it. */
	check_number("the command's column", (uint64_t)(end + 1 - line), TOP_COMMAND_COLUMN);

	/* PID USER NI VIRT RES SHR GPU S %CPU %MEM. */
	matched = sscanf(line, "%*s %*s %*s %*s %15s %15s %15s %*s %*s %15s", fields[0], fields[1], fields[2], fields[3]);
	snprintf(actual, sizeof(actual), "%s %s %s %s", fields[0], fields[1], fields[2], fields[3]);
	if (matched != 4 || strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL: process %zu has \"%s\", not \"%s\"\n", index, actual, expected);
	}
}
