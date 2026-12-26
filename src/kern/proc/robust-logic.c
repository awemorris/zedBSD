/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The walk over the list of robust mutexes a thread holds when it ends.
 *
 * The list lives in user memory and is the thread's own word, so nothing
 * in it is trusted: every access can fail, and a loop or a very long list
 * stops at KERN_ROBUST_LIST_MAX entries.  The accesses go through a table
 * of operations so that the walk runs unchanged in a host test.
 */

#include <kern/robust-logic.h>

/* Forward declarations. */
static unsigned robust_logic_mark_entry(const struct robust_walk_ops *ops, void *context, uint64_t link, int64_t lock_offset, uint32_t tid, unsigned pending);

/*
 * Computes the lock word after its owner ended.
 *
 * A word whose owner field is not the ending thread is left alone; so is
 * the word of a mutex nobody owns or one that can never be locked again.
 */
uint32_t
robust_logic_died_word(
	uint32_t word,
	uint32_t tid,
	unsigned *marked)
{
	uint32_t owner;

	/* Starts out as not marked. */
	*marked = 0;

	/* A thread ID of zero, or the unrecoverable value, owns no mutex. */
	if (tid == 0)
		return word;

	/* The unrecoverable value is nobody's thread ID either. */
	if (tid == KERN_ROBUST_NOTRECOVERABLE)
		return word;

	/* Leaves a word another thread owns as it is. */
	owner = word & KERN_ROBUST_TID_MASK;
	if (owner != tid)
		return word;

	/*
	 * The owner field is cleared and the owner-died flag set, so the
	 * next locker learns that the data may be inconsistent.  The waiter
	 * flag stays, so the next unlocker still wakes the other waiters.
	 */
	*marked = 1;

	/* Reports the word the next locker finds. */
	return (word & KERN_ROBUST_WAITERS) | KERN_ROBUST_OWNER_DIED;
}

/*
 * Walks a thread's robust list and marks every mutex it still holds.
 *
 * The pending entry goes first because the thread may have ended between
 * taking a mutex and linking it, or between unlinking it and releasing it.
 * An entry the list also holds is marked once: the second visit finds the
 * owner field already cleared.
 */
unsigned
robust_logic_walk(
	const struct robust_walk_ops *ops,
	void *context,
	uint64_t head,
	uint32_t tid)
{
	struct kern_robust_head registered;
	uint64_t link;
	uint64_t next;
	unsigned count;
	unsigned marked;
	int error;

	/* Starts out with nothing marked. */
	marked = 0;

	/* Reads the registered head, and stops when it cannot be read. */
	error = ops->read_head(context, head, &registered);
	if (error != 0)
		return 0;

	/* Marks the mutex being taken or released, if there is one. */
	if (registered.pending != 0) {
		marked += robust_logic_mark_entry(ops, context,
		    registered.pending, registered.lock_offset, tid, 1U);
	}

	/* Marks each mutex of the list, within the bound on its length. */
	link = registered.first;
	count = 0;
	while (link != 0 && count < KERN_ROBUST_LIST_MAX) {
		marked += robust_logic_mark_entry(ops, context, link,
		    registered.lock_offset, tid, 0U);

		/* Follows the link to the next entry, and stops when it cannot be read. */
		error = ops->read_link(context, link, &next);
		if (error != 0)
			break;

		/* Moves on to the entry the link names. */
		link = next;
		count++;
	}

	/* Reports how many mutexes were marked. */
	return marked;
}

/*
 * Marks the mutex of one list entry when the ending thread holds it.
 *
 * Returns 1 when the word was rewritten and a waiter woken, otherwise 0.
 */
static unsigned
robust_logic_mark_entry(
	const struct robust_walk_ops *ops,
	void *context,
	uint64_t link,
	int64_t lock_offset,
	uint32_t tid,
	unsigned pending)
{
	uint64_t word_address;
	uint32_t word;
	uint32_t died;
	unsigned marked;
	unsigned wake_all;
	int error;

	/* Locates the lock word; the address wraps like a pointer would. */
	word_address = link + (uint64_t)lock_offset;

	/* Reads the lock word, and skips an entry whose word cannot be read. */
	error = ops->read_word(context, word_address, &word);
	if (error != 0)
		return 0;

	/* Works out the word the next locker should find. */
	died = robust_logic_died_word(word, tid, &marked);
	if (marked == 0) {
		/*
		 * A thread killed right after releasing the lock word (or a
		 * woken waiter killed before taking it) still names the mutex
		 * in pending; wake sleepers without rewriting the word.  When
		 * the mutex is unrecoverable, every sleeper must wake because
		 * none of them will take or unlock the mutex again.
		 */
		if (pending != 0U) {
			wake_all = (word & KERN_ROBUST_TID_MASK) == KERN_ROBUST_NOTRECOVERABLE ? 1U : 0U;
			ops->wake(context, word_address, wake_all);
		}
		return 0;
	}

	/* Stores the word, and does not count an entry it cannot be stored to. */
	error = ops->write_word(context, word_address, died);
	if (error != 0)
		return 0;

	/* Wakes one waiter, which finds the owner-died flag. */
	ops->wake(context, word_address, 0U);

	/* Succeeded: one more mutex is marked. */
	return 1;
}
