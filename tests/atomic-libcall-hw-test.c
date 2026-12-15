/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the memory order between an inline seq_cst atomic and an atomic
 * object that is too wide to be lock free, which the compiler turns into the
 * __atomic_load, __atomic_store, __atomic_exchange library calls and the
 * kernel runs under one lock (BUG-853).  The libcall operations must be full
 * fences, so the outcome a sequentially consistent program forbids must
 * never be seen.  Run it on a machine with more than one CPU; a single CPU
 * cannot show the failure.
 *
 * Usage: atomic-libcall-hw-test MODE [ITERATIONS]
 *   sb        store buffering (Dekker).  x is an inline _Atomic uint32_t, y
 *             is a 32-byte _Atomic struct (libcall).  Thread 0 does
 *             x = 1; r1 = load(y).  Thread 1 does y = 1; r2 = load(x).
 *             FAIL when r1 == 0 and r2 == 0 is seen.
 *   sb-xchg   as sb, but thread 0 reads y with an exchange that stores 0.
 *   mp        message passing.  Thread 0 writes a plain data word and then
 *             stores a counter to the libcall flag with release; thread 1
 *             loads the flag with acquire and then reads the data word.
 *             FAIL when the data is older than the flag it followed.
 *   all       runs sb, sb-xchg and mp.
 *
 * ITERATIONS defaults to 10000000.  Each mode prints one line
 * `MODE: PASS (iterations=N seen=K)` or `MODE: FAIL (iterations=N seen=K)`,
 * where K is the number of forbidden outcomes; the exit status is 0 only when
 * every mode that ran passes.
 *
 * Build for zedBSD with the clang of build/llvm and the sysroot of the
 * platform (SYSROOT is the sysroot directory, for example
 * build/vf2/sysroot after `make PLATFORM=vf2 sysroot`; CC is
 * build/llvm/bin/clang).  The link line is the one of the sysroot smoke link:
 *   riscv64 (VF2):
 *     $CC --target=riscv64-unknown-zedbsd --sysroot=$SYSROOT \
 *       -march=rv64gc -mabi=lp64d -mno-relax -O2 -Wall -Wextra -Werror \
 *       -c tests/atomic-libcall-hw-test.c -o atomic-libcall-hw-test.o
 *     $CC --target=riscv64-unknown-zedbsd --sysroot=$SYSROOT -nostdlib \
 *       -static -Wl,--build-id=none \
 *       -Wl,-T,$SYSROOT/usr/lib/zedbsd/riscv64/user.ld \
 *       $SYSROOT/usr/lib/crt0.o atomic-libcall-hw-test.o \
 *       -Wl,--start-group $SYSROOT/usr/lib/libc.a \
 *       $SYSROOT/usr/lib/libzedbsd-compiler-rt.a \
 *       $SYSROOT/usr/lib/libclang_rt.builtins.a -Wl,--end-group \
 *       -o atomic-libcall-hw-test
 *   x86_64: the same with --target=x86_64-unknown-zedbsd, no -march/-mabi/
 *     -mno-relax (use -m64) and .../zedbsd/x86_64/user.ld.
 * pthread_create is in libc.  The program has no zedBSD-specific call, so it
 * also builds on a POSIX host to try the logic:
 *   cc -O2 -Wall -Wextra tests/atomic-libcall-hw-test.c -lpthread -latomic
 *
 * It must be run twice, with the kernel before the fix and with the kernel
 * after it: the first is expected to show K > 0 on a machine with several
 * CPUs where the platform reorders a store with a later load, the second
 * must show K == 0.  A run of K == 0 on the old kernel proves nothing.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_ITERATIONS 10000000UL

/* The wide object is meant to take the library path; clang warns about it. */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/*
 * An atomic object this wide is never lock free, so every operation on it is
 * a call into the atomic library (and the atomic(2) system call on zedBSD).
 */
struct wide {
	uint64_t value;
	uint64_t pad1;
	uint64_t pad2;
	uint64_t pad3;
} __attribute__((aligned(32)));

static _Atomic uint32_t x;
static _Atomic struct wide y;
static _Atomic struct wide flag;
static volatile uint64_t data;

/* The progress counters of the barrier, one per thread. */
static _Atomic uint64_t arrived[2];

/* The results of one round, written by each thread before the barrier. */
static volatile uint32_t result0;
static volatile uint32_t result1;

static unsigned long iterations;
static int use_xchg;
static unsigned long seen;

static void barrier_wait(int self, uint64_t round);
static struct wide make_wide(uint64_t value);
static void *sb_thread0(void *argument);
static void *sb_thread1(void *argument);
static void *mp_thread0(void *argument);
static void *mp_thread1(void *argument);
static int run_two(void *(*first)(void *), void *(*second)(void *));
static int run_sb(const char *name, int xchg);
static int run_mp(void);
static int report(const char *name, int ran, int failed);

/* Waits until the other thread reaches the same round of the barrier. */
static void
barrier_wait(
	int self,
	uint64_t round)
{
	atomic_store(&arrived[self], round);
	while (atomic_load(&arrived[1 - self]) < round)
		;
}

/* Returns a wide object holding the value. */
static struct wide
make_wide(
	uint64_t value)
{
	struct wide w;

	memset(&w, 0, sizeof(w));
	w.value = value;
	return w;
}

/* The thread 0 of the store buffering test: inline store, libcall read. */
static void *
sb_thread0(
	void *argument)
{
	unsigned long i;
	uint64_t round;
	struct wide zero;

	(void)argument;
	zero = make_wide(0);
	round = 0;
	for (i = 0; i < iterations; i++) {
		struct wide r;

		barrier_wait(0, ++round);
		atomic_store(&x, 1);
		if (use_xchg)
			r = atomic_exchange(&y, zero);
		else
			r = atomic_load(&y);
		result0 = (uint32_t)r.value;
		barrier_wait(0, ++round);
		if (result0 == 0 && result1 == 0)
			seen++;
		atomic_store(&x, 0);
		atomic_store(&y, make_wide(0));
	}
	return NULL;
}

/* The thread 1 of the store buffering test: libcall store, inline read. */
static void *
sb_thread1(
	void *argument)
{
	unsigned long i;
	uint64_t round;

	(void)argument;
	round = 0;
	for (i = 0; i < iterations; i++) {
		barrier_wait(1, ++round);
		atomic_store(&y, make_wide(1));
		result1 = atomic_load(&x);
		barrier_wait(1, ++round);
	}
	return NULL;
}

/* The thread 0 of the message passing test: plain data, libcall release. */
static void *
mp_thread0(
	void *argument)
{
	unsigned long i;

	(void)argument;
	for (i = 1; i <= iterations; i++) {
		data = i;
		atomic_store_explicit(&flag, make_wide(i), memory_order_release);
	}
	return NULL;
}

/* The thread 1 of the message passing test: libcall acquire, plain data. */
static void *
mp_thread1(
	void *argument)
{
	uint64_t last;

	(void)argument;
	last = 0;
	while (last < iterations) {
		struct wide f;
		uint64_t d;

		f = atomic_load_explicit(&flag, memory_order_acquire);
		if (f.value == last)
			continue;
		d = data;
		if (d < f.value)
			seen++;
		last = f.value;
	}
	return NULL;
}

/* Runs two threads to completion; returns 0 on success. */
static int
run_two(
	void *(*first)(void *),
	void *(*second)(void *))
{
	pthread_t a;
	pthread_t b;

	if (pthread_create(&a, NULL, first, NULL) != 0)
		return -1;
	if (pthread_create(&b, NULL, second, NULL) != 0) {
		(void)pthread_join(a, NULL);
		return -1;
	}
	(void)pthread_join(a, NULL);
	(void)pthread_join(b, NULL);
	return 0;
}

/* Runs one store buffering test; returns 0 for PASS. */
static int
run_sb(
	const char *name,
	int xchg)
{
	use_xchg = xchg;
	seen = 0;
	atomic_store(&x, 0);
	atomic_store(&y, make_wide(0));
	atomic_store(&arrived[0], 0);
	atomic_store(&arrived[1], 0);
	if (run_two(sb_thread0, sb_thread1) != 0)
		return report(name, 0, 1);
	return report(name, 1, seen != 0);
}

/* Runs the message passing test; returns 0 for PASS. */
static int
run_mp(
	void)
{
	seen = 0;
	data = 0;
	atomic_store(&flag, make_wide(0));
	if (run_two(mp_thread0, mp_thread1) != 0)
		return report("mp", 0, 1);
	return report("mp", 1, seen != 0);
}

/* Prints the line of one mode; returns 0 for PASS. */
static int
report(
	const char *name,
	int ran,
	int failed)
{
	if (!ran) {
		printf("%s: FAIL (could not start the threads)\n", name);
		return 1;
	}
	printf("%s: %s (iterations=%lu seen=%lu)\n", name,
	       failed ? "FAIL" : "PASS", iterations, seen);
	fflush(stdout);
	return failed ? 1 : 0;
}

int
main(
	int argc,
	char **argv)
{
	const char *mode;
	int failed;

	if (argc < 2 || argc > 3) {
		fprintf(stderr, "usage: %s sb|sb-xchg|mp|all [ITERATIONS]\n",
			argv[0]);
		return 2;
	}
	mode = argv[1];
	iterations = DEFAULT_ITERATIONS;
	if (argc == 3) {
		iterations = strtoul(argv[2], NULL, 10);
		if (iterations == 0) {
			fprintf(stderr, "bad ITERATIONS\n");
			return 2;
		}
	}
	if (atomic_is_lock_free(&y))
		fprintf(stderr, "note: the wide object is lock free here, "
				"the libcall path is not tested\n");
	failed = 0;
	if (strcmp(mode, "sb") == 0 || strcmp(mode, "all") == 0)
		failed |= run_sb("sb", 0);
	if (strcmp(mode, "sb-xchg") == 0 || strcmp(mode, "all") == 0)
		failed |= run_sb("sb-xchg", 1);
	if (strcmp(mode, "mp") == 0 || strcmp(mode, "all") == 0)
		failed |= run_mp();
	if (strcmp(mode, "sb") != 0 && strcmp(mode, "sb-xchg") != 0 &&
	    strcmp(mode, "mp") != 0 && strcmp(mode, "all") != 0) {
		fprintf(stderr, "unknown mode %s\n", mode);
		return 2;
	}
	return failed;
}
