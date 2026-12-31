#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of the CPU-time clocks of the C library: clock_getcpuclockid() and
# clock() of src/libc/posix.c and pthread_getcpuclockid() of src/libc/pthread.c
# are cut out of the sources and run over calls that say what the test wants.
#
#   sh tests/cpu-clock-libc-host-test.sh [WORKDIR]
#
# The last line is "cpu-clock-libc-host-test: PASS (N checks)".
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/cpu-clock-libc.XXXXXX")}
mkdir -p "$WORK"

# extract FILE NAME: prints the function NAME, renamed zed_NAME.
extract() {
	awk -v name="$2" '
	    !on && $0 == name "(" { on = 1; print previous; sub("^" name, "zed_" name) }
	    on { print }
	    on && /^}$/ { exit }
	    { previous = $0 }' "$1"
}

{
	grep '^#define CLOCK_PROCESS_CPUTIME_ID\|^#define CLOCK_THREAD_CPUTIME_ID\|^#define KERN_CLOCK_THREAD_CPUTIME' "$ROOT/include/uapi/time.h"
	grep '^#define KERN_PROCESS_TIMES_HZ' "$ROOT/include/uapi/process.h"
} >"$WORK/constants.inc"

{
	extract "$ROOT/src/libc/posix.c" clock_getcpuclockid
	extract "$ROOT/src/libc/posix.c" clock
	extract "$ROOT/src/libc/pthread.c" pthread_getcpuclockid
} >"$WORK/functions.inc"
for name in zed_clock_getcpuclockid zed_clock zed_pthread_getcpuclockid; do
	grep -q "^$name($" "$WORK/functions.inc" || { echo "cannot find $name in the sources"; exit 2; }
done

cat >"$WORK/test.c" <<'C'
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef long time_t;
typedef long clock_t;
typedef int clockid_t;
typedef int pid_t;
typedef int pthread_t;
struct timespec { time_t tv_sec; long tv_nsec; };
struct process_times_record { uint64_t self_ticks; };

#define CLOCKS_PER_SEC 1000000L
#define KERN_SYS_times 1

#include "constants.inc"

/* What the fake calls answer. */
static int getres_answer;		/* 0, or the errno clock_getres fails with */
static clockid_t getres_id;
static int gettime_answer;		/* 0, or the errno clock_gettime fails with */
static struct timespec gettime_value;
static clockid_t gettime_id;
static int kill_answer;			/* 0, or the errno kill fails with */
static pid_t kill_pid;
static unsigned kill_calls;
static uint64_t times_ticks;
static unsigned times_calls;

static int clock_getres(clockid_t id, struct timespec *result)
{
	(void)result;
	getres_id = id;
	if (getres_answer != 0) {
		errno = getres_answer;
		return -1;
	}
	return 0;
}

static int clock_gettime(clockid_t id, struct timespec *result)
{
	gettime_id = id;
	if (gettime_answer != 0) {
		errno = gettime_answer;
		return -1;
	}
	*result = gettime_value;
	return 0;
}

static pid_t getpid(void) { return 100; }

static int kill(pid_t pid, int signo)
{
	(void)signo;
	kill_pid = pid;
	kill_calls++;
	if (kill_answer != 0) {
		errno = kill_answer;
		return -1;
	}
	return 0;
}

static intptr_t
call(unsigned number, uintptr_t record, uintptr_t size, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f)
{
	(void)number; (void)size; (void)c; (void)d; (void)e; (void)f;
	times_calls++;
	((struct process_times_record *)record)->self_ticks = times_ticks;
	return 0;
}

#include "functions.inc"

static unsigned checks;
static unsigned failures;

static void check(const char *name, long got, long want)
{
	checks++;
	if (got != want) {
		printf("FAIL %s: %ld, expected %ld\n", name, got, want);
		failures++;
	}
}

static void test_thread_clock(void)
{
	clockid_t id;

	/* A live thread: the number with the thread bit. */
	id = -1;
	getres_answer = 0;
	errno = 1234;
	check("thread clock result", zed_pthread_getcpuclockid(7, &id), 0);
	check("thread clock id", id, 0x40000007);
	check("thread clock asked", getres_id, 0x40000007);
	check("thread clock errno", errno, 1234);

	/* A thread that is gone: ESRCH, the id left alone, errno unchanged. */
	id = -1;
	getres_answer = EINVAL;
	errno = 1234;
	check("gone thread result", zed_pthread_getcpuclockid(8, &id), ESRCH);
	check("gone thread id", id, -1);
	check("gone thread errno", errno, 1234);
}

static void test_process_clock(void)
{
	clockid_t id;
	static const struct {
		const char *name;
		pid_t pid;
		int answer;
		int want;
		int asks;
	} cases[] = {
		{ "zero", 0, 0, 0, 0 },
		{ "self", 100, 0, 0, 0 },
		{ "another process", 200, 0, EPERM, 1 },
		{ "another, not ours", 200, EPERM, EPERM, 1 },
		{ "no process", 300, ESRCH, ESRCH, 1 },
		{ "negative", -5, 0, ESRCH, 0 }
	};
	unsigned index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		id = -1;
		kill_answer = cases[index].answer;
		kill_calls = 0U;
		errno = 1234;
		check(cases[index].name, zed_clock_getcpuclockid(cases[index].pid, &id), cases[index].want);
		check("process clock errno", errno, 1234);
		check("process clock id", id, cases[index].want == 0 ? CLOCK_PROCESS_CPUTIME_ID : -1);
		check("process clock asks", (long)kill_calls, cases[index].asks);
		if (cases[index].asks != 0)
			check("process clock pid", kill_pid, cases[index].pid);
	}
}

static void test_clock(void)
{
	/* 1.5 s of CPU time. */
	gettime_answer = 0;
	gettime_value.tv_sec = 1;
	gettime_value.tv_nsec = 500000000L;
	times_calls = 0U;
	errno = 1234;
	check("clock", zed_clock(), 1500000L);
	check("clock id", gettime_id, CLOCK_PROCESS_CPUTIME_ID);
	check("clock without times", (long)times_calls, 0);
	check("clock errno", errno, 1234);

	/* Rounds down to whole microseconds. */
	gettime_value.tv_sec = 2;
	gettime_value.tv_nsec = 1999L;
	check("clock rounding", zed_clock(), 2000001L);

	/* A time that does not fit a clock_t. */
	gettime_value.tv_sec = LONG_MAX / 1000000L + 1L;
	gettime_value.tv_nsec = 0L;
	errno = 0;
	check("clock overflow", zed_clock(), -1L);
	check("clock overflow errno", errno, EOVERFLOW);

	/* Without the clock, the ticks of times(). */
	gettime_answer = EINVAL;
	times_ticks = 150U;
	times_calls = 0U;
	errno = 1234;
	check("clock from times", zed_clock(), 1500000L);
	check("times asked", (long)times_calls, 1);
	check("clock from times errno", errno, 1234);
}

int main(void)
{
	test_thread_clock();
	test_process_clock();
	test_clock();
	if (failures != 0U) {
		printf("cpu-clock-libc-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}
	printf("cpu-clock-libc-host-test: PASS (%u checks)\n", checks);
	return 0;
}
C
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    "$WORK/test.c" -o "$WORK/test" || exit 2
if timeout 60 "$WORK/test"; then
	exit 0
fi
echo "cpu-clock-libc-host-test: FAIL"
exit 1
