/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Wait queues.
 *
 * A wait queue pairs a sequence number with a list of sleeping threads.  A
 * sleeper passes the sequence it observed under the caller's condition lock,
 * so a wakeup that races the decision to sleep is never lost.  Interruptible
 * sleepers re-check signals, stop, cancellation, and termination requests on
 * both sides of the scheduler handoff.  Killable sleepers end their sleep only
 * for a fatal request, like a task that may only be woken by a kill.
 */

#include <kern/waitq.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <kern/process.h>
#include <kern/sched.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/test-checkpoint.h>

#include <uapi/errno.h>

static void waitq_remove(struct wait_queue *queue, struct wait_token *token);

/*
 * Initializes an empty wait queue.
 */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	/* Starts empty at the first valid sequence. */
	queue->head = NULL;
	queue->tail = NULL;
	queue->sequence = 1;
	queue->name = name;
}

/*
 * Reads the current wakeup sequence of a wait queue.
 */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	uint64_t sequence;

	/* Reads the sequence with acquire ordering against wakeups. */
	sequence = atomic_u64_load_acquire(&queue->sequence);

	/* Reports the observed sequence. */
	return sequence;
}

/*
 * Sleeps on a wait queue until it is woken, interrupted, or timed out.
 *
 * The caller holds condition_lock and passes the sequence it observed; the
 * sleep is refused with EAGAIN when a wakeup already advanced it.  With
 * WAITQ_INTERRUPTIBLE a pending signal, stop, cancellation, or termination
 * request ends the sleep with EINTR.  With WAITQ_KILLABLE only a kill or a
 * retirement of the thread does.  A zero deadline waits indefinitely.
 *
 * The caller takes condition_lock with interrupts disabled
 * (spin_lock_irqsave()).  A spinlock does not hold off preemption, so a
 * thread holding one with interrupts enabled can be preempted by the clock
 * tick and resume on another CPU, and the release of the lock there traps.
 */
int
waitq_sleep(
	struct wait_queue *queue,
	struct spinlock *condition_lock,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct thread *thread;
	struct wait_token *token;
	uint64_t interrupt_generation;
	int pending;
	int recorded;
	int killable;
	enum signal_fatal fatal;

	thread = thread_current();
	interrupt_generation = 0;

	/* Rejects a malformed request or an unknown flag combination. */
	if (queue == NULL ||
	    condition_lock == NULL ||
	    thread == NULL ||
	    (flags & ~(WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE |
	    WAITQ_KILLABLE)) != 0 ||
	    ((flags & WAITQ_CANCELABLE) != 0 &&
	     (flags & WAITQ_INTERRUPTIBLE) == 0) ||
	    ((flags & WAITQ_KILLABLE) != 0 &&
	     (flags & (WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE)) != 0))
		return EINVAL;
	killable = (flags & WAITQ_KILLABLE) != 0;

	/* Refuses to sleep past a wakeup that already happened. */
	if (waitq_sequence(queue) != observed)
		return EAGAIN;

	/* Surfaces any interruption that is already pending. */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0) {
		/*
		 * Snapshot before inspecting pending state.  An interrupt
		 * delivered after this point is caught by the scheduler handoff
		 * even if its signal is consumed by another process thread before
		 * we inspect it.
		 */
		interrupt_generation = atomic_u64_load_acquire(
			&thread->interrupt_generation);
		spin_unlock(condition_lock);
		pending = signal_pending_unblocked(thread);
		spin_lock(condition_lock);

		/*
		 * A cancellation request advances interrupt_generation before
		 * waking the target.  Atomic pending state handles requests before
		 * this check; the scheduler generation handles the check-to-sleep
		 * handoff.
		 */
		if ((flags & WAITQ_CANCELABLE) != 0 &&
		    atomic_raw_load_acquire(&thread->cancel_pending) != 0)
			return EINTR;
		if (thread->terminate_requested)
			return EINTR;
		if (process_stop_requested(thread)) {
			thread->stop_interrupted = 1;
			return EINTR;
		}

		if (pending)
			return EINTR;

		/* Refuses to sleep past a wakeup delivered while unlocked. */
		if (waitq_sequence(queue) != observed)
			return EAGAIN;
	}

	/* Surfaces a kill or a retirement that is already pending. */
	if (killable) {
		/* Snapshots the generation before the check, as above. */
		interrupt_generation = atomic_u64_load_acquire(
			&thread->interrupt_generation);

		/* The inspection takes process->lock, so it runs unlocked. */
		spin_unlock(condition_lock);
		fatal = signal_fatal_pending(thread);
		spin_lock(condition_lock);

		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;

		/* Refuses to sleep past a wakeup delivered while unlocked. */
		if (waitq_sequence(queue) != observed)
			return EAGAIN;
	}

	KERN_TEST_CHECKPOINT(KERN_TEST_WAIT_BEFORE_REGISTER, queue);

	/* Rejects a thread that is already registered on a queue. */
	token = &thread->wait_token;
	if (token->queue != NULL)
		return EBUSY;

	/* Appends the thread's token to the queue. */
	token->thread = thread;
	token->next = NULL;
	token->queue = queue;
	if (queue->tail != NULL)
		queue->tail->next = token;
	else
		queue->head = token;
	queue->tail = token;

	KERN_TEST_CHECKPOINT(KERN_TEST_WAIT_AFTER_REGISTER, queue);

	/*
	 * Sleeps under the condition lock.  The wakeup reason is re-derived
	 * from the thread and queue state below rather than from the
	 * scheduler's result.
	 */
	recorded = thread_wait_begin(
		thread,
		(uintptr_t)__builtin_return_address(0),
		queue->name,
		(flags & WAITQ_INTERRUPTIBLE) != 0 ? 1U : 0U);
	if ((flags & (WAITQ_INTERRUPTIBLE | WAITQ_KILLABLE)) != 0)
		(void)sched_sleep_locked_interruptible(
			deadline,
			condition_lock,
			interrupt_generation);
	else
		sched_sleep_locked(deadline, condition_lock);

	/* Awake: the thread no longer waits where it recorded. */
	thread_wait_end(thread, recorded);

	/* Unregisters a token that no wakeup removed. */
	if (token->queue == queue)
		waitq_remove(queue, token);

	/*
	 * exec and process exit use an out-of-band retirement request.  Every
	 * interruptible wait must surface it even when no ordinary signal is
	 * pending, otherwise a target can register itself again forever.
	 */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0 &&
	    thread->terminate_requested)
		return EINTR;
	if ((flags & WAITQ_CANCELABLE) != 0 &&
	    atomic_raw_load_acquire(&thread->cancel_pending) != 0)
		return EINTR;
	if ((flags & WAITQ_INTERRUPTIBLE) != 0 &&
	    process_stop_requested(thread)) {
		thread->stop_interrupted = 1;
		return EINTR;
	}

	/* Reports a wakeup that advanced the sequence. */
	if (waitq_sequence(queue) != observed)
		return 0;

	/* Surfaces a kill or a retirement that arrived during the sleep. */
	if (killable) {
		/* The inspection takes process->lock, so it runs unlocked. */
		spin_unlock(condition_lock);
		fatal = signal_fatal_pending(thread);
		spin_lock(condition_lock);
		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;

		/* Reports a wakeup delivered while unlocked. */
		if (waitq_sequence(queue) != observed)
			return 0;
	}

	/* Surfaces a signal that arrived during the sleep. */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0) {
		/*
		 * The caller's condition lock can have any rank, including the
		 * process lock itself.  Signal inspection takes process->lock, so
		 * it must never run while the condition lock is held.  The
		 * wait-queue sequence closes the interval while the condition lock
		 * is dropped.
		 */
		spin_unlock(condition_lock);
		pending = signal_pending_unblocked(thread);
		spin_lock(condition_lock);
		if (pending)
			return EINTR;

		/* Reports a wakeup delivered while unlocked. */
		if (waitq_sequence(queue) != observed)
			return 0;
	}

	/* Reports an expired deadline. */
	if (deadline != 0 && sched_ticks() >= deadline)
		return ETIMEDOUT;

	/* Reports a spurious wakeup for the caller to re-check its condition. */
	return 0;
}

/*
 * Registers a sleeper on a wait queue whose wakers serialize on a sleeping
 * lock (a mutex) rather than on a spinlock.
 *
 * The caller holds that lock and passes a token of its own, which stays on
 * the queue until waitq_leave() takes it off under the same lock.  The
 * registration is refused with EAGAIN when a wakeup already advanced the
 * observed sequence, and with EINTR when WAITQ_INTERRUPTIBLE is set and an
 * interruption is pending; *generation receives the interrupt generation
 * that the scheduler's interruptible sleep compares.  The caller then makes
 * the sleep visible to the scheduler before it lets the lock go, so that a
 * waker, which needs the lock, finds the thread asleep or about to switch
 * and its wakeup is not lost.
 */
int
waitq_enter(
	struct wait_queue *queue,
	struct wait_token *token,
	uint64_t observed,
	unsigned flags,
	uint64_t *generation)
{
	struct thread *thread;
	int pending;

	thread = thread_current();

	/* Rejects a malformed request or an unknown flag combination. */
	if (queue == NULL ||
	    token == NULL ||
	    generation == NULL ||
	    thread == NULL ||
	    (flags & ~(WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE)) != 0 ||
	    ((flags & WAITQ_CANCELABLE) != 0 &&
	     (flags & WAITQ_INTERRUPTIBLE) == 0))
		return EINVAL;

	/* Refuses to sleep past a wakeup that already happened. */
	*generation = 0;
	if (waitq_sequence(queue) != observed)
		return EAGAIN;

	/*
	 * Surfaces any interruption that is already pending.  The lock the
	 * caller holds is a sleeping lock, so the signal state, which takes
	 * process->lock, is inspected without letting it go.  The generation
	 * is read first: an interrupt delivered after it refuses the sleep in
	 * the scheduler even when its signal is consumed before this check.
	 */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0) {
		*generation = atomic_u64_load_acquire(&thread->interrupt_generation);
		pending = signal_pending_unblocked(thread);
		if ((flags & WAITQ_CANCELABLE) != 0 &&
		    atomic_raw_load_acquire(&thread->cancel_pending) != 0)
			return EINTR;
		if (thread->terminate_requested)
			return EINTR;
		if (process_stop_requested(thread)) {
			thread->stop_interrupted = 1;
			return EINTR;
		}
		if (pending)
			return EINTR;
	}

	/* Appends the caller's token to the queue. */
	token->thread = thread;
	token->next = NULL;
	token->queue = queue;
	if (queue->tail != NULL)
		queue->tail->next = token;
	else
		queue->head = token;
	queue->tail = token;

	/* Succeeded: the token is on the queue and a wakeup will find it. */
	return 0;
}

/*
 * Ends a sleep that waitq_enter() registered, under the same lock, and
 * reports why it ended: 0 for a wakeup (or a spurious return, which the
 * caller re-checks), ETIMEDOUT for an expired deadline, and EINTR for an
 * interruption when WAITQ_INTERRUPTIBLE is set.
 */
int
waitq_leave(
	struct wait_queue *queue,
	struct wait_token *token,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct thread *thread;
	int pending;

	thread = thread_current();

	/* Rejects a malformed request. */
	if (queue == NULL || token == NULL || thread == NULL)
		return EINVAL;

	/* Unregisters a token that no wakeup removed. */
	if (token->queue == queue)
		waitq_remove(queue, token);

	/* Surfaces an out-of-band retirement, cancellation, or stop request. */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0 &&
	    thread->terminate_requested)
		return EINTR;
	if ((flags & WAITQ_CANCELABLE) != 0 &&
	    atomic_raw_load_acquire(&thread->cancel_pending) != 0)
		return EINTR;
	if ((flags & WAITQ_INTERRUPTIBLE) != 0 &&
	    process_stop_requested(thread)) {
		thread->stop_interrupted = 1;
		return EINTR;
	}

	/* Reports a wakeup that advanced the sequence. */
	if (waitq_sequence(queue) != observed)
		return 0;

	/* Surfaces a signal that arrived during the sleep. */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0) {
		pending = signal_pending_unblocked(thread);
		if (pending)
			return EINTR;
	}

	/* Reports an expired deadline. */
	if (deadline != 0 && sched_ticks() >= deadline)
		return ETIMEDOUT;

	/* Reports a spurious wakeup for the caller to re-check its condition. */
	return 0;
}

/*
 * Wakes the longest-waiting thread on a wait queue.
 *
 * The sequence advances even when no thread is sleeping, so a sleeper that
 * observed the old sequence refuses to sleep.
 */
void
waitq_wake_one(
	struct wait_queue *queue)
{
	(void)waitq_wake_head(queue);
}

/*
 * Wakes the longest-waiting thread like waitq_wake_one(), and returns it, or
 * NULL when nobody sleeps.
 */
struct thread *
waitq_wake_head(
	struct wait_queue *queue)
{
	struct wait_token *token;
	struct thread *thread;

	/* Ignores a missing queue. */
	if (queue == NULL)
		return NULL;

	/* Publishes the wakeup before touching any sleeper. */
	(void)atomic_u64_fetch_add_relaxed(&queue->sequence, 1U);

	/* Returns when nobody is sleeping. */
	token = queue->head;
	if (token == NULL)
		return NULL;

	/* Reads the sleeper before the wakeup lets its token be reused. */
	thread = token->thread;

	/* Unregisters and wakes the head sleeper. */
	waitq_remove(queue, token);
	sched_wakeup(thread);

	/* Reports the thread woken. */
	return thread;
}

/*
 * Wakes every thread sleeping on a wait queue.
 */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	struct wait_token *token;

	/* Ignores a missing queue. */
	if (queue == NULL)
		return;

	/* Publishes the wakeup before touching any sleeper. */
	(void)atomic_u64_fetch_add_relaxed(&queue->sequence, 1U);

	/* Unregisters and wakes every sleeper in queue order. */
	while (queue->head != NULL) {
		token = queue->head;
		waitq_remove(queue, token);
		sched_wakeup(token->thread);
	}
}

/* Unlinks one token from a wait queue and detaches it from the queue. */
static void
waitq_remove(
	struct wait_queue *queue,
	struct wait_token *token)
{
	struct wait_token **link;
	struct wait_token *previous;

	previous = NULL;

	/* Finds the link that points at the token and splices it out. */
	for (link = &queue->head; *link != NULL; link = &(*link)->next) {
		if (*link == token) {
			*link = token->next;
			if (queue->tail == token)
				queue->tail = previous;
			token->next = NULL;
			token->queue = NULL;
			return;
		}

		previous = *link;
	}
}
