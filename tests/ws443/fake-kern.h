/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel interface the host tests link against.
 *
 * The kernel calls that a module that is not pure makes (locks, wait queues,
 * threads, the clock, the log, the allocator, the firmware file reads) are
 * implemented here on pthreads.  Every rule the kernel does not enforce but
 * the driver depends on is a test failure here: the lock order, a lock taken
 * twice, a sleep with a spinlock held, a wait queue woken without its
 * condition lock, a mutex_wait without the mutex, a "held" assertion that does
 * not hold, a thread reference that is not returned.
 *
 * Failures are recorded, not aborted, and fake_kern_finish() reports them.
 */

#ifndef ACE_TEST_FAKE_KERN_H
#define ACE_TEST_FAKE_KERN_H

#include <stddef.h>
#include <stdint.h>

#include <kern/lock.h>

/*
 * Begins a test: clears the failures, the log, the clock and every table.
 * The calling thread becomes the test's main thread.
 */
void
fake_kern_reset(void);

/*
 * Ends a test: reports the failures and the leaks.
 *
 * Returns the number of failures, 0 for a pass.  A thread that was created
 * and not reaped and a thread reference that was not released are failures.
 */
int
fake_kern_finish(void);

/*
 * Records a failure at a source line.
 */
void
fake_fail(
	const char *file,
	int line,
	const char *format,
	...)
__attribute__((format(printf, 3, 4)));

/*
 * The number of failures recorded since fake_kern_reset().
 */
unsigned
fake_failures(void);

/*
 * Starts and ends a section in which failures are expected.
 *
 * The failures recorded inside are not counted as test failures.
 * fake_expect_end() returns how many there were, so a test can check that a
 * deliberate violation was caught.  Sections do not nest.
 */
void
fake_expect_begin(void);

unsigned
fake_expect_end(void);

/*
 * The log: kern_logf() text is kept until the next fake_kern_reset() or
 * fake_log_clear().  A line that starts with "ace: assert" is a failure.
 */
const char *
fake_log_text(void);

void
fake_log_clear(void);

/*
 * A function that every kern_usleep_range call runs first, for a test that
 * must hold a thread inside a sleep; null when unused.
 */
extern void (*fake_usleep_hook)(void);

/*
 * A function that every mutex_unlock runs after the mutex is given back, for
 * a test that must run something between a thread's unlock and its next
 * step; null when unused.  Every thread reads it, so it is set with an atomic
 * store.
 */
extern void (*fake_mutex_unlock_hook)(struct mutex *mutex);

/*
 * The number of threads that wait in waitq_sleep on the queue now.
 */
unsigned
fake_waitq_sleepers(
	struct wait_queue *queue);

/*
 * Returns the number of times the text occurs in the log.
 */
unsigned
fake_log_count(
	const char *text);

/*
 * Makes the nth next kern_malloc or kern_calloc fail with NULL (1 is the
 * next one).  0 turns the injection off.  fake_alloc_count() is the number of
 * allocations that were made and not freed.
 */
void
fake_alloc_fail_nth(
	unsigned nth);

unsigned
fake_alloc_count(void);

/*
 * The virtual clock, in microseconds, shared with the register models.  One
 * kernel tick is one millisecond.
 */
uint64_t
fake_clock_us(void);

void
fake_clock_advance_us(
	uint64_t microseconds);

/*
 * Checks that the calling thread owns the mutex; a failure otherwise.
 */
void
fake_mutex_assert_held(
	struct mutex *mutex);

/*
 * Tells whether the calling thread holds the spinlock or mutex.
 */
int
fake_lock_held_by_me(
	void *lock);

/*
 * Tells how many locks, and how many of them spinlocks, the calling thread
 * holds.
 */
unsigned
fake_locks_held(void);

unsigned
fake_spinlocks_held(void);

/*
 * Sets the answer of kern_root_wait(): mode 0 is a root that is there, 1 is a
 * root that comes after arrive_ms of virtual time from now, 2 is a root that
 * never comes.
 */
void
fake_root_config(
	int mode,
	unsigned arrive_ms);

/*
 * The firmware file table: a path with its bytes.  An unregistered path is
 * ENOENT.  The bytes are borrowed.
 */
void
fake_firmware_add(
	const char *path,
	const void *data,
	size_t size);

void
fake_firmware_clear(void);

/*
 * Tells how many threads were created and not yet reaped.
 */
unsigned
fake_threads_live(void);

#endif
