/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs init's lock of its own memory (userland/base/init/resident.c,
 * unchanged) over two pretend objects, with a pretend mlock that keeps what
 * it was asked to lock.
 *
 * Build and run it with tests/init-resident-host-test.sh.  Last line: PASS or
 * FAIL.
 */

#include <errno.h>
#include <link.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

/* The most locks a case asks for, and the segments of a pretend object. */
#define LOCKS_MAX	16U
#define SEGMENTS	5U

/* How far below this test's own frame the locked stack may begin. */
#define STACK_NEAR	(1024U * 1024U)

/* Counts a condition that does not hold, and says it. */
#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			failures++;					\
		}							\
	} while (0)

/* One lock that was asked for. */
struct lock {
	uintptr_t start;
	size_t size;
};

/* The locks, how many, and the errors the first ones answer (0 for a success). */
static struct lock locks[LOCKS_MAX];
static unsigned lock_count;
static int lock_errors[LOCKS_MAX];

/* What was said on stderr, and how often. */
static char said[256];
static unsigned said_count;

/* The conditions that did not hold. */
static unsigned failures;

/* The segments of both objects: two loaded ones, an empty one, and two of other kinds. */
static const ElfW(Phdr) segments[SEGMENTS] = {
	{ .p_type = PT_PHDR, .p_vaddr = 0x40, .p_memsz = 0x1f8 },
	{ .p_type = PT_LOAD, .p_vaddr = 0, .p_filesz = 0x1234, .p_memsz = 0x1234 },
	{ .p_type = PT_LOAD, .p_vaddr = 0x2910, .p_filesz = 0x10, .p_memsz = 0x5000 },
	{ .p_type = PT_LOAD, .p_vaddr = 0x9000, .p_memsz = 0 },
	{ .p_type = PT_TLS, .p_vaddr = 0x2910, .p_memsz = 0x80 }
};

static void reset(void);
static void check_ranges(void);
static void test_all_locked(void);
static void test_failures(void);
static int test_mlock(const void *start, size_t size);
static int test_iterate(int (*callback)(struct dl_phdr_info *, size_t, void *), void *argument);
static int test_fprintf(FILE *stream, const char *format, ...);

#define mlock test_mlock
#define dl_iterate_phdr test_iterate
#define fprintf test_fprintf
#include "userland/base/init/resident.c"
#undef fprintf

/*
 * Runs every case.
 */
int
main(
	void)
{
	test_all_locked();
	test_failures();

	/* Reports the outcome as the last line. */
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every condition held. */
	printf("PASS\n");
	return 0;
}

/* Every loaded segment of every object and the stack are locked, and nothing is said. */
static void
test_all_locked(
	void)
{
	reset();
	stay_resident();
	check_ranges();
	CHECK(said_count == 0);
}

/* A lock that fails keeps no other from being tried, and the first error is said once. */
static void
test_failures(
	void)
{
	reset();
	lock_errors[1] = EAGAIN;
	lock_errors[3] = ENOMEM;
	stay_resident();
	check_ranges();
	CHECK(said_count == 1);
	CHECK(strstr(said, strerror(EAGAIN)) != NULL);

	/* A failure of the stack alone is said too. */
	reset();
	lock_errors[4] = ENOMEM;
	stay_resident();
	check_ranges();
	CHECK(said_count == 1);
	CHECK(strstr(said, strerror(ENOMEM)) != NULL);
}

/* Checks that what was locked is the four loaded segments, in order, and the stack below this frame. */
static void
check_ranges(
	void)
{
	unsigned char here;
	uintptr_t frame;

	CHECK(lock_count == 5);
	CHECK(locks[0].start == 0x400000 && locks[0].size == 0x1234);
	CHECK(locks[1].start == 0x402910 && locks[1].size == 0x5000);
	CHECK(locks[2].start == 0x7000000 && locks[2].size == 0x1234);
	CHECK(locks[3].start == 0x7002910 && locks[3].size == 0x5000);

	/* The stack is as long as init's shutdown is given, and close to this frame. */
	frame = (uintptr_t)&here;
	CHECK(locks[4].size == 64U * 1024U);
	CHECK(locks[4].start < frame && frame - locks[4].start < STACK_NEAR);
}

/* Forgets what was locked and said. */
static void
reset(
	void)
{
	memset(locks, 0, sizeof(locks));
	memset(lock_errors, 0, sizeof(lock_errors));
	memset(said, 0, sizeof(said));
	lock_count = 0;
	said_count = 0;
}

/* Keeps a lock that is asked for, and answers as the case says. */
static int
test_mlock(
	const void *start,
	size_t size)
{
	int error;

	/* One more than a case expects is counted and not kept. */
	if (lock_count >= LOCKS_MAX) {
		failures++;
		return 0;
	}

	/* Keeps it. */
	locks[lock_count].start = (uintptr_t)start;
	locks[lock_count].size = size;
	error = lock_errors[lock_count];
	lock_count++;

	/* Fails as the case says. */
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* Succeeded: the range counts as locked. */
	return 0;
}

/* Shows the two pretend objects, and stops where the callback asks to. */
static int
test_iterate(
	int (*callback)(struct dl_phdr_info *, size_t, void *),
	void *argument)
{
	static const uintptr_t bases[] = { 0x400000, 0x7000000 };
	struct dl_phdr_info information;
	unsigned index;
	int result;

	/* Each of them, with the same segments at its own place. */
	for (index = 0; index < 2U; index++) {
		memset(&information, 0, sizeof(information));
		information.dlpi_addr = (ElfW(Addr))bases[index];
		information.dlpi_name = "object";
		information.dlpi_phdr = segments;
		information.dlpi_phnum = SEGMENTS;
		result = callback(&information, sizeof(information), argument);
		if (result != 0)
			return result;
	}

	/* Succeeded: both were shown. */
	return 0;
}

/* Keeps what is said on stderr. */
static int
test_fprintf(
	FILE *stream,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	(void)stream;
	said_count++;
	va_start(arguments, format);
	length = vsnprintf(said, sizeof(said), format, arguments);
	va_end(arguments);
	return length;
}
