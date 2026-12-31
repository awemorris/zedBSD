/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */
#ifndef KERN_KERN_WAITQ_H
#define KERN_KERN_WAITQ_H

#include <stdint.h>

struct spinlock;
struct thread;
struct wait_queue;

struct wait_token {
	struct thread *thread;
	struct wait_token *next;
	struct wait_queue *queue;
};

struct wait_queue {
	struct wait_token *head;
	struct wait_token *tail;
	uint64_t sequence;
	const char *name;
};

#define WAITQ_INTERRUPTIBLE	0x0001U

/*
 * Cancellation uses the thread's atomic sticky request plus the scheduler's
 * interrupt-generation handoff.  The condition lock need not be proc->lock.
 */
#define WAITQ_CANCELABLE	0x0002U

/*
 * The sleep ends with EINTR only when the thread is going to die or be
 * retired without returning from this wait (signal_fatal_pending() is not
 * SIGNAL_FATAL_NONE).  Other signals, stop requests and cancellation do not
 * end it.  It cannot be combined with WAITQ_INTERRUPTIBLE or
 * WAITQ_CANCELABLE.  It is not used in the cleanup of an exiting process.
 */
#define WAITQ_KILLABLE		0x0004U

void
waitq_init(
	struct wait_queue *queue,
	const char *name);

uint64_t
waitq_sequence(
	const struct wait_queue *queue);

int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags);

int
waitq_enter(
	struct wait_queue *queue,
	struct wait_token *token,
	uint64_t observed,
	unsigned flags,
	uint64_t *generation);

int
waitq_leave(
	struct wait_queue *queue,
	struct wait_token *token,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags);

void
waitq_wake_one(
	struct wait_queue *queue);

/*
 * Wakes the longest-waiting thread like waitq_wake_one(), and returns it,
 * or NULL when nobody sleeps.
 */
struct thread *
waitq_wake_head(
	struct wait_queue *queue);

void
waitq_wake_all(
	struct wait_queue *queue);

#endif
