/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decisions and the list handling of the robust mutex.
 *
 * They touch no system call, so a host test can run them; the lock and
 * unlock that use them are in pthread-robust.c.
 */

#include "src/libc/pthread-robust.h"

#include <errno.h>
#include <stdint.h>
#include <uapi/thread.h>

/* Forward declarations. */
static uintptr_t link_read(const void *link);
static void link_write(void *link, uintptr_t next);

/*
 * Decides one attempt to take a robust lock word.
 *
 * A word whose owner field is NOTRECOVERABLE never lets anyone in.  A free
 * word is taken: the owner-died flag stays, so the new owner learns the
 * state is inconsistent, and the waiter flag stays or is set when the
 * caller has slept, because other sleepers may still be behind it.
 */
unsigned
__robust_take_word(
	uint32_t word,
	uint32_t self,
	unsigned slept,
	uint32_t *next)
{
	uint32_t owner;
	uint32_t waiters;

	/* Reads the thread ID the word holds. */
	owner = word & KERN_ROBUST_TID_MASK;

	/* A mutex that can never be locked again refuses everyone. */
	if (owner == KERN_ROBUST_NOTRECOVERABLE)
		return ROBUST_UNRECOVERABLE;

	/* A word with an owner is held. */
	if (owner != 0U)
		return ROBUST_HELD;

	/* Decides whether the new owner leaves the waiter flag set. */
	waiters = word & KERN_ROBUST_WAITERS;
	if (slept != 0U)
		waiters = KERN_ROBUST_WAITERS;

	/* Builds the word the taker stores. */
	*next = self | (word & KERN_ROBUST_OWNER_DIED) | waiters;

	/* Tells a taker of a dead owner's mutex from a taker of a free one. */
	if ((word & KERN_ROBUST_OWNER_DIED) != 0U)
		return ROBUST_TAKEN_DIED;

	/* A free word with no dead owner behind it is an ordinary take. */
	return ROBUST_TAKEN;
}

/*
 * Computes the word an unlock by the owner leaves.
 *
 * An owner that never called pthread_mutex_consistent() leaves the mutex
 * unrecoverable and every sleeper has to learn it, so *wake_all is set.
 */
uint32_t
__robust_release_word(
	uint32_t word,
	unsigned *wake_all)
{
	/* An inconsistent state is never handed on. */
	if ((word & KERN_ROBUST_OWNER_DIED) != 0U) {
		*wake_all = 1U;

		/* The mark that refuses every later lock. */
		return KERN_ROBUST_NOTRECOVERABLE;
	}

	/* A consistent state is handed on free, and one sleeper is enough. */
	*wake_all = 0U;

	/* The free word. */
	return 0U;
}

/*
 * Pushes the link at the head of the list.
 *
 * The link is the owner and count fields of a mutex, which sit at an
 * offset the pointer need not be aligned to, so it is written by bytes.
 */
void
__robust_list_push(
	struct kern_robust_head *head,
	void *link)
{
	/* Makes the new entry point at the old first entry. */
	link_write(link, (uintptr_t)head->first);

	/* Makes the new entry the first one. */
	head->first = (uint64_t)(uintptr_t)link;
}

/*
 * Removes the link from the list.
 *
 * Returns 0, or ENOENT when the list does not hold the link within the
 * length the kernel walks.
 */
int
__robust_list_remove(
	struct kern_robust_head *head,
	void *link)
{
	uintptr_t current;
	uintptr_t next;
	void *previous;
	unsigned count;

	/* Looks for the link from the first entry on. */
	current = (uintptr_t)head->first;
	previous = NULL;
	count = 0U;
	while (current != 0U && count < KERN_ROBUST_LIST_MAX) {
		next = link_read((const void *)current);

		/* Joins the entry before the link to the entry after it. */
		if (current == (uintptr_t)link) {
			if (previous == NULL)
				head->first = (uint64_t)next;
			else
				link_write(previous, next);

			/* Reports that the link was found and removed. */
			return 0;
		}

		/* Moves on to the entry this one points at. */
		previous = (void *)current;
		current = next;
		count++;
	}

	/* The list does not hold the link. */
	return ENOENT;
}

/* Reads the pointer an entry holds, which may sit at an unaligned address. */
static uintptr_t
link_read(
	const void *link)
{
	uintptr_t next;

	/* Copies the bytes out, since the entry may be unaligned. */
	__builtin_memcpy(&next, link, sizeof(next));

	/* Reports the pointer. */
	return next;
}

/* Writes the pointer an entry holds, which may sit at an unaligned address. */
static void
link_write(
	void *link,
	uintptr_t next)
{
	__builtin_memcpy(link, &next, sizeof(next));
}
