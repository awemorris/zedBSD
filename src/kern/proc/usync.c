/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * User-space synchronization waits.
 *
 * A wait compares one aligned user word against an expected value and
 * sleeps until a wake on the same key.  Keys are hashed into buckets, each
 * with its own lock and wait queue, so unrelated waiters rarely share a
 * queue but sharing is always safe.  A wake wakes every waiter of its
 * bucket, and a waiter on another key goes back to user mode and waits
 * again, so the buckets are many and the hash spreads the keys a process
 * uses (words a cache line apart, in a few pages) over all of them: a web
 * browser has hundreds of threads waiting at once.
 */

#include "kern/usync.h"
#include "kern/clock.h"
#include "kern/lock.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/uaccess.h"
#include "kern/waitq.h"
#include <uapi/errno.h>
#include <hal/hal.h>

/* How many buckets there are, a power of two, and its logarithm. */
#define USYNC_BUCKETS		1024U
#define USYNC_BUCKET_BITS	10U

/* The odd 64-bit multiplier of the key's Fibonacci hash (2^64 divided by the golden ratio). */
#define USYNC_HASH_MULTIPLIER	0x9e3779b97f4a7c15ULL

/* How long a wait whose word cannot be read sleeps before its caller looks again. */
#define USYNC_PAUSE_MS		10U

struct usync_bucket {
	struct spinlock lock;
	struct wait_queue waiters;
};

_Static_assert(USYNC_BUCKETS == 1U << USYNC_BUCKET_BITS, "usync bucket count must be two to the bucket bits");

static struct usync_bucket buckets[USYNC_BUCKETS];

static int usync_pause_bucket(struct usync_bucket *bucket, uint64_t sequence, uint64_t deadline, int cancelable);
static struct usync_bucket *usync_bucket_for(uintptr_t key_object, uintptr_t key_offset);

/*
 * Initializes every wait bucket.
 */
void
usync_init(
	void)
{
	unsigned i;

	/* Creates the lock and wait queue of each bucket. */
	for (i = 0; i < USYNC_BUCKETS; i++) {
		spin_init(&buckets[i].lock, LOCK_RANK_USYNC, "usync");
		waitq_init(&buckets[i].waiters, "usync wait");
	}
}

/*
 * Wakes every waiter after the realtime clock changed.
 *
 * Absolute realtime deadlines may have moved, so every sleeper must
 * re-evaluate its own timeout.
 */
void
usync_realtime_changed(
	void)
{
	struct usync_bucket *bucket;
	unsigned long irq;
	unsigned i;

	/* Wakes each bucket in turn. */
	for (i = 0; i < USYNC_BUCKETS; i++) {
		bucket = &buckets[i];
		irq = spin_lock_irqsave(&bucket->lock);
		waitq_wake_all(&bucket->waiters);
		spin_unlock_irqrestore(&bucket->lock, irq);
	}
}

/*
 * Sleeps until a wake on the key while the user word still holds the
 * expected value.
 *
 * A word that already differs returns EAGAIN without sleeping, as does a
 * wake that arrives between the value check and the sleep; the caller
 * re-evaluates its condition in both cases.  A word that cannot be read
 * because memory is short ends the same way after a short sleep, as a
 * program that ignores a failed lock call would go on without the lock.
 */
int
usync_wait(
	uintptr_t address,
	uint32_t expected,
	uintptr_t process_key,
	uintptr_t key_offset,
	uint64_t deadline,
	int cancelable)
{
	struct usync_bucket *bucket;
	struct uaccess_pin pin;
	uint32_t actual;
	uint64_t sequence;
	unsigned flags;
	unsigned long irq;
	int error;

	/* Rejects a missing key or a misaligned word. */
	if (process_key == 0 || address == 0 || (address & 3U) != 0)
		return EINVAL;

	bucket = usync_bucket_for(process_key, key_offset);

	/*
	 * Observe the wake generation before reading the user word.  A wake in
	 * any later gap makes waitq_sleep() return EAGAIN instead of registering
	 * a lost waiter.  No user backing pin is held while sleeping.
	 */
	irq = spin_lock_irqsave(&bucket->lock);

	sequence = waitq_sequence(&bucket->waiters);

	spin_unlock_irqrestore(&bucket->lock, irq);

	/* Reads the user word through a bounded pin. */
	error = uaccess_pin(address, sizeof(actual), HAL_SPACE_READ, &pin);
	if (error == ENOMEM) {
		/* Sleeps shortly instead, from the generation seen above. */
		error = usync_pause_bucket(bucket, sequence, deadline, cancelable);
		return error;
	}
	if (error != 0)
		return error;
	error = copyin_pinned(&pin, 0, &actual, sizeof(actual));
	uaccess_unpin(&pin);
	if (error != 0)
		return error;

	/* Refuses to sleep on a word that already changed. */
	if (actual != expected)
		return EAGAIN;

	/* Sleeps on the bucket; a lost-wake refusal counts as a wake. */
	flags = WAITQ_INTERRUPTIBLE;
	if (cancelable)
		flags |= WAITQ_CANCELABLE;
	irq = spin_lock_irqsave(&bucket->lock);

	error = waitq_sleep(&bucket->waiters, &bucket->lock, sequence, deadline, flags);
	if (error == EAGAIN)
		error = 0;

	spin_unlock_irqrestore(&bucket->lock, irq);

	/* Reports why the sleep failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sleeps for a short while on the key of a wait that could not read its
 * user memory because memory is short, and reports EAGAIN, for the caller
 * to look at its condition and wait again.  A signal is reported as EINTR.
 */
int
usync_pause(
	uintptr_t process_key,
	uintptr_t key_offset,
	int cancelable)
{
	struct usync_bucket *bucket;
	uint64_t sequence;
	unsigned long irq;
	int error;

	/* No condition was looked at yet, so the wakes from now on are the ones to see. */
	bucket = usync_bucket_for(process_key, key_offset);
	irq = spin_lock_irqsave(&bucket->lock);

	sequence = waitq_sequence(&bucket->waiters);

	spin_unlock_irqrestore(&bucket->lock, irq);

	/* Reports how the short sleep ended. */
	error = usync_pause_bucket(bucket, sequence, 0, cancelable);
	return error;
}

/*
 * Wakes waiters on one key.
 */
int
usync_wake(
	uintptr_t address,
	uintptr_t process_key,
	uintptr_t key_offset,
	unsigned count)
{
	struct usync_bucket *bucket;
	unsigned long irq;

	/* Rejects a missing key or a misaligned word. */
	if (process_key == 0 || address == 0 || (address & 3U) != 0)
		return EINVAL;

	/* Wakes nobody when asked for nobody. */
	if (count == 0)
		return 0;

	bucket = usync_bucket_for(process_key, key_offset);

	/*
	 * Buckets deliberately combine multiple synchronization keys.  A
	 * single-waiter wake could therefore select a waiter for another key
	 * and leave the requested key asleep indefinitely.  Wake the bucket
	 * and let every waiter revalidate its own value instead.
	 */
	irq = spin_lock_irqsave(&bucket->lock);

	waitq_wake_all(&bucket->waiters);

	spin_unlock_irqrestore(&bucket->lock, irq);

	/* Reports the wake. */
	return 0;
}

/*
 * Sleeps for a short while on a bucket, from the wake sequence the caller
 * saw before it tried to read its user memory.
 *
 * A wake since then, or during the sleep, and the end of the sleep are all
 * reported as EAGAIN: look again.  So a wake that came while the read waited
 * for memory is never taken for the caller's time-out.  A deadline that
 * passes without one is reported as ETIMEDOUT, and a signal as EINTR.  The
 * caller holds no lock.
 */
static int
usync_pause_bucket(
	struct usync_bucket *bucket,
	uint64_t sequence,
	uint64_t deadline,
	int cancelable)
{
	uint64_t until;
	unsigned flags;
	unsigned long irq;
	int shortened;
	int error;

	/* Ends the sleep at the caller's deadline when that comes first. */
	until = sched_ticks() + kern_ms_to_ticks(USYNC_PAUSE_MS);
	shortened = 1;
	if (deadline != 0 && deadline <= until) {
		until = deadline;
		shortened = 0;
	}

	/* Sleeps unless a wake has already moved the sequence. */
	flags = WAITQ_INTERRUPTIBLE;
	if (cancelable)
		flags |= WAITQ_CANCELABLE;
	irq = spin_lock_irqsave(&bucket->lock);

	error = waitq_sleep(&bucket->waiters, &bucket->lock, sequence, until, flags);

	spin_unlock_irqrestore(&bucket->lock, irq);

	/* A wake means: look again. */
	if (error == 0)
		return EAGAIN;

	/* The end of the short sleep, before the caller's deadline, means the same. */
	if (error == ETIMEDOUT && shortened)
		return EAGAIN;

	/* Reports a wake already missed (EAGAIN), the caller's own deadline or an interruption. */
	return error;
}

/* Hashes a synchronization key to its bucket. */
static struct usync_bucket *
usync_bucket_for(
	uintptr_t key_object,
	uintptr_t key_offset)
{
	uint64_t key;
	uint64_t hash;

	/*
	 * Mixes the object identity with the word offset, then takes the top
	 * bits of their product with the multiplier, which every bit of the
	 * key reaches: the low bits of the offset of words a cache line apart
	 * are all zero, and a bare modulus would leave most buckets unused.
	 */
	key = (uint64_t)(key_object >> 4) ^ ((uint64_t)key_offset >> 2);
	hash = key * USYNC_HASH_MULTIPLIER;

	/* Reports the bucket. */
	return &buckets[hash >> (64U - USYNC_BUCKET_BITS)];
}
