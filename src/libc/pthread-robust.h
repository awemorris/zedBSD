/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_LIBC_PTHREAD_ROBUST_H
#define KERN_LIBC_PTHREAD_ROBUST_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include <uapi/thread.h>

/* The outcome of one attempt to take a robust lock word. */
#define ROBUST_TAKEN		0U
#define ROBUST_TAKEN_DIED	1U
#define ROBUST_HELD		2U
#define ROBUST_UNRECOVERABLE	3U

/*
 * Decides one attempt by self on word; on ROBUST_TAKEN and
 * ROBUST_TAKEN_DIED, *next is the word to store with a compare-exchange.
 * A thread that has slept keeps the waiter flag set when it takes.
 */
unsigned __robust_take_word(uint32_t word, uint32_t self, unsigned slept, uint32_t *next);

/*
 * The word an unlock by the owner leaves: free, or unrecoverable when the
 * owner never made the state consistent.  *wake_all is set for the latter.
 */
uint32_t __robust_release_word(uint32_t word, unsigned *wake_all);

/* Pushes the link at the head of the list. */
void __robust_list_push(struct kern_robust_head *head, void *link);

/* Removes the link from the list; 0 or ENOENT. */
int __robust_list_remove(struct kern_robust_head *head, void *link);

/*
 * Locks a robust mutex.  try makes the call fail with EBUSY instead of
 * sleeping; otherwise absolute, when not NULL, is the time on clock at which
 * the call gives up with ETIMEDOUT.  Returns EOWNERDEAD when the caller now
 * holds a mutex whose owner ended without unlocking it.
 */
int __pthread_robust_lock(pthread_mutex_t *m, const struct timespec *absolute, clockid_t clock, unsigned try);

/* Unlocks a robust mutex; EPERM when the caller does not hold it. */
int __pthread_robust_unlock(pthread_mutex_t *m);

/* Marks the state a robust mutex protects as consistent again. */
int __pthread_robust_consistent(pthread_mutex_t *m);

/*
 * The calling thread's robust list head, registered with the kernel on the
 * first request; NULL when the kernel cannot take the registration.
 */
struct kern_robust_head *__pthread_robust_head(void);

/*
 * Sleeps on word while it holds value, until a wake, the absolute time on
 * clock (when absolute is not NULL), or a signal.  Returns 0 or an error.
 */
int __pthread_robust_wait(volatile uint32_t *word, uint32_t value, const struct timespec *absolute, clockid_t clock, int pshared);

/* Wakes up to count sleepers of word. */
void __pthread_robust_wake(volatile uint32_t *word, unsigned count, int pshared);

#endif
