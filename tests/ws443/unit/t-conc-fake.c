/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A concurrent test of the fake kernel itself, built under ThreadSanitizer
 * too: several threads hand a counter over with a mutex and a wait queue, a
 * spinlock-protected flag is read from another thread, and the fake's own
 * state must not race.
 */

#include <errno.h>
#include <string.h>

#include <kern/lock.h>
#include <kern/thread.h>
#include <kern/waitq.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"

#define WORKERS		3U
#define ROUNDS		200U

static struct mutex gate;
static struct spinlock flag_lock;
static struct wait_queue ready;
static unsigned counter;
static unsigned turn;
static unsigned flag;

static void
worker(void *argument)
{
	unsigned id;
	unsigned round;
	uint64_t observed;

	id = (unsigned)(uintptr_t)argument;
	for (round = 0; round < ROUNDS; round++) {
		mutex_lock(&gate);
		for (;;) {
			observed = waitq_sequence(&ready);
			if (turn % WORKERS == id)
				break;
			(void)mutex_wait(&gate, &ready, observed, 0, 0);
		}
		counter++;
		turn++;
		waitq_wake_all(&ready);
		mutex_unlock(&gate);
	}
	spin_lock(&flag_lock);
	flag++;
	spin_unlock(&flag_lock);
}

static void
test_handoff(void)
{
	struct thread *thread[WORKERS];
	unsigned index;
	unsigned seen;

	mutex_init(&gate, 10, "gate");
	spin_init(&flag_lock, 20, "flag");
	waitq_init(&ready, "ready");
	ACE_WAITQ_BIND(&ready, &gate);
	counter = 0;
	turn = 0;
	flag = 0;
	for (index = 0; index < WORKERS; index++) {
		CHECK_EQ_INT(kthread_create(worker,
					    (void *)(uintptr_t)index, 0,
					    &thread[index]), 0);
		thread_start(thread[index]);
	}
	for (index = 0; index < WORKERS; index++)
		CHECK_EQ_INT(thread_wait(thread[index], NULL), 0);
	spin_lock(&flag_lock);
	seen = flag;
	spin_unlock(&flag_lock);
	CHECK_EQ_U32(seen, WORKERS);
	CHECK_EQ_U32(counter, WORKERS * ROUNDS);
}

int
main(void)
{
	fake_kern_reset();
	test_handoff();
	return fake_kern_finish() != 0;
}
