#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of pthread_join() of src/libc/pthread.c: the function is cut out of
# the source and run over a system call that says what the test wants.
#
#   sh tests/libc-thread-join-host-test.sh [WORKDIR]
#
# The last line is "libc-thread-join-host-test: PASS".
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${JOIN_TEST_SOURCE:-$ROOT/src/libc/pthread.c}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/thread-join.XXXXXX")}
mkdir -p "$WORK"

{
	grep '^#define JOIN_RETRY_NS' "$SRC"
	awk '/^int$/ { line = $0; next }
	    line != "" && /^pthread_join\($/ { on = 1; print line }
	    { line = "" }
	    on { print }
	    on && /^}$/ { exit }' "$SRC" | sed 's/^pthread_join(/zed_join(/'
} >"$WORK/join.inc"
grep -q '^zed_join(' "$WORK/join.inc" || { echo "cannot find pthread_join() in $SRC"; exit 2; }

cat >"$WORK/test.c" <<'C'
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

#define KERN_SYS_thread_join 1
#define KERN_THREAD_JOIN_CANCELABLE 1U
#define RTLD_CALL(name) test_##name
#define pthread_testcancel test_testcancel

struct pthread_tcb {
	int detached;
	int cancel_state;
	int owns_stack;
	void *stack;
	size_t stack_size;
	void *runtime_tcb;
};

static struct pthread_tcb main_tcb;
static struct pthread_tcb *joined;	/* the table's one thread */
static int answers[8];			/* what the system call says, one after another */
static unsigned calls;
static unsigned cancels;
static unsigned freed;

static struct pthread_tcb *registry_find(pthread_t thread) { (void)thread; return joined; }
static struct pthread_tcb *registry_remove(pthread_t thread) { struct pthread_tcb *found = joined; (void)thread; joined = NULL; return found; }
static struct pthread_tcb *self_tcb(void) { return &main_tcb; }
static void test_testcancel(void) { cancels++; }
static void test_thread_free(void *tcb) { (void)tcb; freed++; }

static intptr_t
call(unsigned number, uintptr_t a, uintptr_t value, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f)
{
	int answer;

	(void)number; (void)a; (void)c; (void)d; (void)e; (void)f;
	answer = answers[calls++];
	if (answer != 0) {
		errno = answer;
		return -1;
	}
	*(void **)value = &main_tcb;
	return 0;
}

#include "join.inc"

static int
check(const char *name, int first, int second, int third, int want, unsigned want_calls)
{
	void *value = NULL;
	int got;

	answers[0] = first;
	answers[1] = second;
	answers[2] = third;
	calls = cancels = freed = 0U;
	joined = calloc(1, sizeof(*joined));
	got = zed_join((pthread_t)1, &value);
	if (got != want || calls != want_calls || freed != (want == 0 ? 1U : 0U) ||
	    (value != NULL) != (want == 0) || cancels != want_calls) {
		printf("FAIL %s: %d after %u calls, %u freed\n", name, got, calls, freed);
		return 1;
	}
	if (want != 0)
		free(joined);
	return 0;
}

int
main(void)
{
	int failed = 0;

	failed |= check("joined at once", 0, 0, 0, 0, 1U);
	failed |= check("a signal", EINTR, EINTR, 0, 0, 3U);
	failed |= check("short of memory twice", ENOMEM, ENOMEM, 0, 0, 3U);
	failed |= check("no such thread", ESRCH, 0, 0, ESRCH, 1U);
	failed |= check("short of memory, then joined by another", ENOMEM, EINVAL, 0, EINVAL, 2U);
	return failed;
}
C
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -D_GNU_SOURCE \
    -fsanitize=address,undefined "$WORK/test.c" -o "$WORK/test" || exit 2
if timeout 60 "$WORK/test"; then
	echo "libc-thread-join-host-test: PASS"
	exit 0
fi
echo "libc-thread-join-host-test: FAIL"
exit 1
