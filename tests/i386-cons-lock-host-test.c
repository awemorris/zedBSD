/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the i386 early consoles' output lock.
 *
 * It includes src/hal/i386/cons-lock.h with I386_CONS_LOCK_TEST and
 * I386_CONS_FATAL_WAIT_SPINS set small, and drives it with threads that
 * stand for CPUs: each thread names its CPU by a thread-local value and
 * counts its spin hints.  One case per process:
 *
 *   i386-cons-lock-host-test T1 .. T6
 *
 * tests/i386-cons-lock-host-test.sh builds it, runs every case in a process
 * of its own under timeout, runs the mutation check and the static checks.
 * The cases:
 *
 *   T1  a free lock is taken and given; word and owner are 0 again
 *   T2  the CPU that holds the lock takes it again without waiting; the
 *       sticky mark stays clear; the outer give frees the lock
 *   T3  another CPU holds the lock and no fatal report has started: the
 *       waiter keeps waiting, and takes the lock after the holder gives it
 *   T4  another CPU holds the lock for good and a fatal report has started:
 *       the wait ends at the bound with the lockless mark set; the next take
 *       does not spin at all
 *   T5  the holder abandons: the lock is free at once; an abandon by a CPU
 *       that does not hold it changes nothing
 *   T6  a CPU without a value is never taken for the holder: a fatal wait
 *       for it ends at the bound
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define I386_CONS_LOCK_TEST
#define I386_CONS_FATAL_WAIT_SPINS 1000U
#include "cons-lock.h"

static _Thread_local unsigned test_self;
static _Thread_local unsigned test_relax_count;

unsigned
i386_cons_lock_test_self(void)
{
	return test_self;
}

void
i386_cons_lock_test_relax(void)
{
	test_relax_count++;
}

static int failures;

#define CHECK(cond)							\
	do {								\
		if (!(cond)) {						\
			printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
			failures++;					\
		}							\
	} while (0)

static struct i386_cons_lock lock;

static void
lock_reset(void)
{
	memset((void *)&lock, 0, sizeof lock);
}

static void
t1(void)
{
	test_self = 1;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);
	CHECK(lock.word == 1);
	CHECK(lock.owner == 1);
	i386_cons_lock_give(&lock, 1);
	CHECK(lock.word == 0);
	CHECK(lock.owner == 0);
	CHECK(lock.lockless == 0);
}

static void
t2(void)
{
	int outer;
	int inner;

	test_self = 3;
	outer = i386_cons_lock_take(&lock, i386_cons_lock_self());
	CHECK(outer == 1);
	test_relax_count = 0;
	inner = i386_cons_lock_take(&lock, i386_cons_lock_self());
	CHECK(inner == 0);
	CHECK(test_relax_count == 0);
	CHECK(lock.lockless == 0);

	/* The inner give does nothing; the lock stays held. */
	i386_cons_lock_give(&lock, inner);
	CHECK(lock.word == 1);
	CHECK(lock.owner == 3);

	i386_cons_lock_give(&lock, outer);
	CHECK(lock.word == 0);
	CHECK(lock.owner == 0);
}

static volatile int t3_given;
static volatile int t3_waiter_took;

static void *
t3_waiter(void *arg)
{
	(void)arg;
	test_self = 1;
	if (i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1) {
		/* Taking must come after the holder gave. */
		t3_waiter_took = t3_given ? 1 : -1;
		i386_cons_lock_give(&lock, 1);
	} else {
		t3_waiter_took = -2;
	}
	return NULL;
}

static void
t3(void)
{
	pthread_t th;

	test_self = 2;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);
	pthread_create(&th, NULL, t3_waiter, NULL);

	/* Gives the waiter time to run far past the fatal bound. */
	usleep(200 * 1000);
	CHECK(t3_waiter_took == 0);
	t3_given = 1;
	i386_cons_lock_give(&lock, 1);
	pthread_join(th, NULL);
	CHECK(t3_waiter_took == 1);
	CHECK(lock.lockless == 0);
	CHECK(lock.word == 0);
}

static void
t4(void)
{
	unsigned before;

	test_self = 2;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);

	/* Another CPU, a fatal report, and a holder that never gives. */
	test_self = 1;
	i386_cons_lock_fatal(&lock);
	test_relax_count = 0;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 0);
	CHECK(lock.lockless == 1);
	CHECK(test_relax_count > 0);
	before = test_relax_count;

	/* The mark is sticky: the next wait does not spin. */
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 0);
	CHECK(test_relax_count == before);

	/* Neither side's give frees a lock the caller does not hold. */
	i386_cons_lock_give(&lock, 0);
	CHECK(lock.word == 1);
	CHECK(lock.owner == 2);
}

static void
t5(void)
{
	test_self = 2;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);

	/* A CPU that does not hold the lock cannot abandon it. */
	test_self = 1;
	i386_cons_lock_abandon(&lock, i386_cons_lock_self());
	CHECK(lock.word == 1);
	CHECK(lock.owner == 2);

	/* The holder does, and the next CPU gets the lock at once. */
	test_self = 2;
	i386_cons_lock_abandon(&lock, i386_cons_lock_self());
	CHECK(lock.word == 0);
	CHECK(lock.owner == 0);
	test_self = 1;
	test_relax_count = 0;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);
	CHECK(test_relax_count == 0);
	CHECK(lock.owner == 1);
}

static void
t6(void)
{
	test_self = I386_CONS_OWNER_UNKNOWN;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 1);
	CHECK(lock.owner == I386_CONS_OWNER_UNKNOWN);

	/* The same unnamed CPU is not taken for the holder: only the bound ends the wait. */
	i386_cons_lock_fatal(&lock);
	test_relax_count = 0;
	CHECK(i386_cons_lock_take(&lock, i386_cons_lock_self()) == 0);
	CHECK(test_relax_count > 0);
	CHECK(lock.lockless == 1);

	/* An unnamed CPU cannot abandon. */
	i386_cons_lock_abandon(&lock, i386_cons_lock_self());
	CHECK(lock.word == 1);
}

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s T1..T6\n", argv[0]);
		return 2;
	}
	lock_reset();
	if (strcmp(argv[1], "T1") == 0)
		t1();
	else if (strcmp(argv[1], "T2") == 0)
		t2();
	else if (strcmp(argv[1], "T3") == 0)
		t3();
	else if (strcmp(argv[1], "T4") == 0)
		t4();
	else if (strcmp(argv[1], "T5") == 0)
		t5();
	else if (strcmp(argv[1], "T6") == 0)
		t6();
	else {
		fprintf(stderr, "unknown case %s\n", argv[1]);
		return 2;
	}
	if (failures != 0) {
		printf("FAIL %s (%d)\n", argv[1], failures);
		return 1;
	}
	printf("PASS %s\n", argv[1]);
	return 0;
}
