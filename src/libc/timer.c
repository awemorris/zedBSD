/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * POSIX process timers are kernel objects.  SIGEV_THREAD is implemented here
 * because creating a user thread is necessarily a libc operation.  The timers
 * are one source of the shared SIGEV_THREAD service (sigev-thread.c): the
 * service's handler calls timer_mark(), which only updates preallocated atomic
 * state, and the service's worker calls timer_dispatch(), where allocation and
 * pthread_create() are confined.
 */

#include "syscall.h"
#include "sigev-thread.h"

#include <uapi/syscall.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LIBC_TIMER_MAX 128U
#define LIBC_TIMER_SLOT_SHIFT 8U
#define LIBC_TIMER_GENERATION_SHIFT 16U
#define LIBC_TIMER_GENERATION_MASK 0xffffU
#define LIBC_TIMER_WAKE_SIGNAL __KERN_SIGEV_THREAD_SIGNAL

enum timer_slot_state {
	TIMER_SLOT_FREE = 0,
	TIMER_SLOT_ACTIVE = 1,
	TIMER_SLOT_DELETING = 2
};

struct libc_timer_slot {
	volatile uint32_t state;
	volatile uint32_t public_id;
	volatile uint32_t pending;
	volatile uint32_t handler_refs;
	uint32_t generation;
	timer_t kernel_id;
	void (*function)(union sigval);
	union sigval value;
	pthread_attr_t attributes;
};

struct timer_callback {
	uint32_t public_id;
	void (*function)(union sigval);
	union sigval value;
	pthread_attr_t attributes;
};

static struct libc_timer_slot timer_slots[LIBC_TIMER_MAX];
static pthread_mutex_t timer_lock = PTHREAD_MUTEX_INITIALIZER;

static intptr_t timer_syscall(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);
static uint32_t timer_new_id(struct libc_timer_slot *record, unsigned slot);
static int timer_is_libc_id(timer_t timer);
static struct libc_timer_slot *timer_lookup_locked(timer_t timer);
static int timer_id_slot(uint32_t id, unsigned *slot);
static void timer_pending_increment(volatile uint32_t *pending);
static int timer_callback_still_valid(uint32_t id);
static void *timer_callback_start(void *argument);
static void timer_dispatch_pending(unsigned slot, uint32_t id, uint32_t count);
static void timer_dispatch_slot(unsigned slot);
static int timer_mark(const siginfo_t *information);
static void timer_dispatch(void);
static void timer_fork_child(void);

/*
 * The timers' share of the SIGEV_THREAD service.
 *
 * The service keeps this table's address from the first SIGEV_THREAD timer on,
 * so it is constant and lives as long as the process.
 */
static const struct __libc_sigev_source timer_source = {
	SI_TIMER,
	timer_mark,
	timer_dispatch,
	timer_fork_child
};

/*
 * Implements the timer create operation.
 */
int
timer_create(
	clockid_t clock,
	const struct sigevent *event,
	timer_t *result)
{
	int function_result;
	struct sigevent kernel_event;
	struct libc_timer_slot *record;
	timer_t kernel_id;
	uint32_t public_id;
	unsigned slot;
	int error;

	record = NULL;

	/* Handles the result availability. */
	if (result == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the event availability. */
	if (event != NULL && event->sigev_notify == SIGEV_SIGNAL &&
	    event->sigev_signo > SIGRTMAX) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the event availability. */
	if (event == NULL || event->sigev_notify != SIGEV_THREAD) {
		/* Computes the function result. */
		function_result = (int)timer_syscall(KERN_SYS_timer_create, clock,
					  (uintptr_t)event, (uintptr_t)result,
					  0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles the sigev notify function availability. */
	if (event->sigev_notify_function == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	(void)pthread_mutex_lock(&timer_lock);
	error = __libc_sigev_register(&timer_source);

	/* Handles an operation failure. */
	if (error != 0)
		goto fail_locked;

	/* Process each element required by the operation. */
	for (slot = 0; slot < LIBC_TIMER_MAX; slot++) {
		/* Handles a failed atomic load n operation. */
		if (__atomic_load_n(&timer_slots[slot].state,
				    __ATOMIC_RELAXED) == TIMER_SLOT_FREE) {
			record = &timer_slots[slot];
			break;
		}
	}

	/* Handles the record availability. */
	if (record == NULL) {
		error = EAGAIN;
		goto fail_locked;
	}
	public_id = timer_new_id(record, slot);
	memset(&kernel_event, 0, sizeof(kernel_event));
	kernel_event.sigev_notify = SIGEV_SIGNAL;
	kernel_event.sigev_signo = LIBC_TIMER_WAKE_SIGNAL;
	kernel_event.sigev_value.__sival_pad = public_id;

	/* Handles a failed timer syscall operation. */
	if (timer_syscall(KERN_SYS_timer_create, clock,
			  (uintptr_t)&kernel_event, (uintptr_t)&kernel_id,
			  0) < 0) {
		error = errno;
		goto fail_locked;
	}
	record->kernel_id = kernel_id;
	record->function = event->sigev_notify_function;
	record->value = event->sigev_value;

	/* Handles the sigev notify attributes availability. */
	if (event->sigev_notify_attributes != NULL)
		record->attributes = *event->sigev_notify_attributes;
	else
		(void)pthread_attr_init(&record->attributes);
	record->attributes.detachstate = PTHREAD_CREATE_DETACHED;
	__atomic_store_n(&record->pending, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&record->handler_refs, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&record->public_id, public_id, __ATOMIC_RELAXED);
	__atomic_store_n(&record->state, TIMER_SLOT_ACTIVE, __ATOMIC_RELEASE);
	*result = (timer_t)public_id;
	(void)pthread_mutex_unlock(&timer_lock);

	/* Reports successful completion. */
	return 0;

fail_locked:
	(void)pthread_mutex_unlock(&timer_lock);
	errno = error;

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the timer delete operation.
 */
int
timer_delete(
	timer_t timer)
{
	int function_result;
	struct libc_timer_slot *record;
	int error;

	/* Handles a failed timer is libc id operation. */
	if (!timer_is_libc_id(timer)) {
		/* Computes the function result. */
		function_result = (int)timer_syscall(KERN_SYS_timer_delete,
					  (uintptr_t)timer, 0, 0, 0);

		/* Returns the computed result. */
		return function_result;
	}
	(void)pthread_mutex_lock(&timer_lock);
	record = timer_lookup_locked(timer);

	/* Handles the record availability. */
	if (record == NULL) {
		(void)pthread_mutex_unlock(&timer_lock);
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	__atomic_store_n(&record->state, TIMER_SLOT_DELETING, __ATOMIC_RELEASE);

	/* Handles a failed timer syscall operation. */
	if (timer_syscall(KERN_SYS_timer_delete, (uintptr_t)record->kernel_id,
			  0, 0, 0) < 0) {
		error = errno;
		__atomic_store_n(&record->state, TIMER_SLOT_ACTIVE,
				 __ATOMIC_RELEASE);
		(void)pthread_mutex_unlock(&timer_lock);
		errno = error;

		/* Reports operation failure. */
		return -1;
	}

	/*
 * A handler that observed the old generation must finish before this
	 * slot becomes reusable.  It never blocks, allocates, or takes
	 * timer_lock. */
	while (__atomic_load_n(&record->handler_refs, __ATOMIC_ACQUIRE) != 0)
		(void)sched_yield();
	__atomic_store_n(&record->pending, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&record->public_id, 0, __ATOMIC_RELAXED);
	record->kernel_id = 0;
	record->function = NULL;
	__atomic_store_n(&record->state, TIMER_SLOT_FREE, __ATOMIC_RELEASE);
	(void)pthread_mutex_unlock(&timer_lock);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the timer settime operation.
 */
int
timer_settime(
	timer_t timer,
	int flags,
	const struct itimerspec *value,
	struct itimerspec *old_value)
{
	int function_result;
	struct libc_timer_slot *record;
	intptr_t result;
	int saved_errno;

	/* Handles a failed timer is libc id operation. */
	if (!timer_is_libc_id(timer)) {
		/* Computes the function result. */
		function_result = (int)timer_syscall(
		    KERN_SYS_timer_settime, (uintptr_t)timer, flags,
		    (uintptr_t)value, (uintptr_t)old_value);

		/* Returns the computed result. */
		return function_result;
	}
	(void)pthread_mutex_lock(&timer_lock);
	record = timer_lookup_locked(timer);

	/* Handles the record availability. */
	if (record == NULL) {
		(void)pthread_mutex_unlock(&timer_lock);
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	result = timer_syscall(KERN_SYS_timer_settime,
			       (uintptr_t)record->kernel_id, flags,
			       (uintptr_t)value, (uintptr_t)old_value);
	saved_errno = errno;
	(void)pthread_mutex_unlock(&timer_lock);
	errno = saved_errno;

	/* Returns the computed result. */
	return (int)result;
}

/*
 * Implements the timer gettime operation.
 */
int
timer_gettime(
	timer_t timer,
	struct itimerspec *value)
{
	int function_result;
	struct libc_timer_slot *record;
	intptr_t result;
	int saved_errno;

	/* Handles a failed timer is libc id operation. */
	if (!timer_is_libc_id(timer)) {
		/* Computes the function result. */
		function_result = (int)timer_syscall(KERN_SYS_timer_gettime,
					  (uintptr_t)timer, (uintptr_t)value, 0,
					  0);

		/* Returns the computed result. */
		return function_result;
	}
	(void)pthread_mutex_lock(&timer_lock);
	record = timer_lookup_locked(timer);

	/* Handles the record availability. */
	if (record == NULL) {
		(void)pthread_mutex_unlock(&timer_lock);
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	result =
	    timer_syscall(KERN_SYS_timer_gettime,
			  (uintptr_t)record->kernel_id, (uintptr_t)value, 0, 0);
	saved_errno = errno;
	(void)pthread_mutex_unlock(&timer_lock);
	errno = saved_errno;

	/* Returns the computed result. */
	return (int)result;
}

/*
 * Implements the timer getoverrun operation.
 */
int
timer_getoverrun(
	timer_t timer)
{
	int function_result;
	struct libc_timer_slot *record;
	intptr_t result;
	int saved_errno;

	/* Handles a failed timer is libc id operation. */
	if (!timer_is_libc_id(timer)) {
		/* Computes the function result. */
		function_result = (int)timer_syscall(KERN_SYS_timer_getoverrun,
					  (uintptr_t)timer, 0, 0, 0);

		/* Returns the computed result. */
		return function_result;
	}
	(void)pthread_mutex_lock(&timer_lock);
	record = timer_lookup_locked(timer);

	/* Handles the record availability. */
	if (record == NULL) {
		(void)pthread_mutex_unlock(&timer_lock);
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	result = timer_syscall(KERN_SYS_timer_getoverrun,
			       (uintptr_t)record->kernel_id, 0, 0, 0);
	saved_errno = errno;
	(void)pthread_mutex_unlock(&timer_lock);
	errno = saved_errno;

	/* Returns the computed result. */
	return (int)result;
}

/* Supports the timer syscall operation. */
static intptr_t
timer_syscall(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d)
{
	intptr_t result;

	result = __syscall6(number, a, b, c, d, 0, 0);

	/* Checks the operation result. */
	if (result < 0) {
		errno = (int)-result;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return result;
}

/* Supports the timer new id operation. */
static uint32_t
timer_new_id(
	struct libc_timer_slot *record,
	unsigned slot)
{
	record->generation =
	    (record->generation + 1U) & LIBC_TIMER_GENERATION_MASK;

	/* Handles the record condition. */
	if (record->generation == 0)
		record->generation = 1;

	/* Returns the computed result. */
	return (record->generation << LIBC_TIMER_GENERATION_SHIFT) |
	       ((slot + 1U) << LIBC_TIMER_SLOT_SHIFT);
}

/* Supports the timer is libc id operation. */
static int
timer_is_libc_id(
	timer_t timer)
{
	uint32_t raw;

	raw = (uint32_t)timer;

	/*
 * Kernel timer handles always encode slot+1 in the low byte.  Reserving
	 * zero there gives libc a disjoint namespace even after the kernel's
	 * generation counter crosses the sign bit. */
	return raw != 0 && (raw & 0xffU) == 0;
}

/* Supports the timer lookup locked operation. */
static struct libc_timer_slot *
timer_lookup_locked(
	timer_t timer)
{
	struct libc_timer_slot *record;
	unsigned slot;
	uint32_t id;

	id = (uint32_t)timer;

	/* Handles a failed timer id slot operation. */
	if (timer_id_slot(id, &slot) != 0)
		return NULL;
	record = &timer_slots[slot];

	/* Handles a failed atomic load n operation. */
	if (__atomic_load_n(&record->state, __ATOMIC_ACQUIRE) !=
		TIMER_SLOT_ACTIVE ||
	    __atomic_load_n(&record->public_id, __ATOMIC_RELAXED) != id)

		/* Reports that no result is available. */
		return NULL;

	/* Returns the computed result. */
	return record;
}

/* Supports the timer id slot operation. */
static int
timer_id_slot(
	uint32_t id,
	unsigned *slot)
{
	unsigned encoded;

	/* Handles a failed timer is libc id operation. */
	if (!timer_is_libc_id((timer_t)id))
		return EINVAL;
	encoded = (id >> LIBC_TIMER_SLOT_SHIFT) & 0xffU;

	/* Handles the encoded condition. */
	if (encoded == 0 || encoded > LIBC_TIMER_MAX)
		return EINVAL;
	*slot = encoded - 1U;
	/* Reports successful completion. */
	return 0;
}

/* The kernel's per-process RT queue bounds outstanding notifications far below UINT32_MAX.  Atomic add is sufficient here and, unlike compare-exchange, remains an inline pre-CMPXCHG operation in the i386 user ABI. */
static void
timer_pending_increment(
	volatile uint32_t *pending)
{
	(void)__atomic_add_fetch(pending, 1U, __ATOMIC_RELEASE);
}

/*
 * Records a timer expiry for the worker.
 *
 * The service's handler calls this in signal context after it has matched the
 * si_code, so it only looks the timer up by the id the kernel carried back and
 * counts one pending notification.  It drops its reference before the handler
 * wakes the worker: the wake touches no slot, so timer_delete() waiting for
 * the reference to go is not made to wait for it.  Reports 0 when the expiry
 * belongs to a live timer, and 1 when the id is stale.
 */
static int
timer_mark(
	const siginfo_t *information)
{
	struct libc_timer_slot *record;
	uint32_t id;
	unsigned slot;
	uint32_t state;
	uint32_t current_id;
	int error;

	/* Decodes the timer's public id and finds its slot. */
	id = (uint32_t)information->si_value.__sival_pad;
	error = timer_id_slot(id, &slot);
	if (error != 0)
		return 1;

	/* Holds the slot so that timer_delete() waits for this check. */
	record = &timer_slots[slot];
	(void)__atomic_add_fetch(&record->handler_refs, 1, __ATOMIC_ACQUIRE);

	/* Drops a stale expiry: the slot was deleted or reused. */
	state = __atomic_load_n(&record->state, __ATOMIC_ACQUIRE);
	current_id = __atomic_load_n(&record->public_id, __ATOMIC_RELAXED);
	if (state != TIMER_SLOT_ACTIVE || current_id != id) {
		(void)__atomic_sub_fetch(&record->handler_refs, 1,
					 __ATOMIC_RELEASE);

		/* The expiry is not this timer's: the service must not wake. */
		return 1;
	}

	/* Counts the expiry for the worker, then lets the slot go. */
	timer_pending_increment(&record->pending);
	(void)__atomic_sub_fetch(&record->handler_refs, 1, __ATOMIC_RELEASE);

	/* Succeeded: the expiry is recorded and the service wakes the worker. */
	return 0;
}

/* Supports the timer callback still valid operation. */
static int
timer_callback_still_valid(
	uint32_t id)
{
	struct libc_timer_slot *record;
	int valid;

	(void)pthread_mutex_lock(&timer_lock);
	record = timer_lookup_locked((timer_t)id);
	valid = record != NULL;
	(void)pthread_mutex_unlock(&timer_lock);

	/* Returns the computed result. */
	return valid;
}

/* Supports the timer callback start operation. */
static void *
timer_callback_start(
	void *argument)
{
	struct timer_callback *callback;
	void (*function)(union sigval);
	union sigval value;
	uint32_t id;
	int valid;

	callback = argument;
	function = callback->function;
	value = callback->value;
	id = callback->public_id;
	valid = timer_callback_still_valid(id);

	free(callback);

	/* Handles the valid condition. */
	if (valid)
		function(value);

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the timer dispatch pending operation. */
static void
timer_dispatch_pending(
	unsigned slot,
	uint32_t id,
	uint32_t count)
{
	struct libc_timer_slot *record;
	struct timer_callback *callback;
	pthread_t thread;
	sigset_t wake_signal;
	int error;

	/* The worker's own wake bit, kept out of the threads it creates. */
	wake_signal = (sigset_t)1ULL << (LIBC_TIMER_WAKE_SIGNAL - 1U);

	/* Process each remaining element. */
	while (count-- != 0) {
		callback = malloc(sizeof(*callback));

		/* Handles the callback availability. */
		if (callback == NULL)
			continue;
		(void)pthread_mutex_lock(&timer_lock);
		record = &timer_slots[slot];

		/* Handles a failed atomic load n operation. */
		if (__atomic_load_n(&record->state, __ATOMIC_ACQUIRE) !=
			TIMER_SLOT_ACTIVE ||
		    __atomic_load_n(&record->public_id, __ATOMIC_RELAXED) !=
			id) {
			(void)pthread_mutex_unlock(&timer_lock);
			free(callback);
			break;
		}
		callback->public_id = id;
		callback->function = record->function;
		callback->value = record->value;
		callback->attributes = record->attributes;
		(void)pthread_mutex_unlock(&timer_lock);

		/*
		 * The callback thread must not inherit the worker's unblocked
		 * wake signal, or a later wake could interrupt the program's
		 * callback instead of reaching the worker.
		 */
		(void)timer_syscall(KERN_SYS_sigprocmask, SIG_BLOCK,
				    (uintptr_t)&wake_signal, 0, 0);
		error = pthread_create(&thread, &callback->attributes,
				       timer_callback_start, callback);
		(void)timer_syscall(KERN_SYS_sigprocmask, SIG_UNBLOCK,
				    (uintptr_t)&wake_signal, 0, 0);

		/*
 * Notification happens asynchronously, so POSIX provides no
		 * caller to which resource-exhaustion can be reported.  The
		 * kernel overrun value remains authoritative; a callback whose
		 * thread cannot be allocated is dropped instead of spinning the
		 * single delivery worker forever. */
		if (error != 0)
			free(callback);
	}
}

/* Supports the timer dispatch slot operation. */
static void
timer_dispatch_slot(
	unsigned slot)
{
	uint32_t id, count;

	/*
 * Pair the ID with the pending count while delete/reuse is excluded.  A
	 * lock-free load followed by exchange could otherwise sample an old ID
	 * and consume a newly-created timer's first notification from the same
	 * slot. */
	(void)pthread_mutex_lock(&timer_lock);
	id = __atomic_load_n(&timer_slots[slot].public_id, __ATOMIC_ACQUIRE);
	count = __atomic_exchange_n(&timer_slots[slot].pending, 0,
				    __ATOMIC_ACQ_REL);
	(void)pthread_mutex_unlock(&timer_lock);

	/*
 * Keep the ID sampled with the pending count.  If delete/recreate
	 * reuses this slot while the worker waits for timer_lock, the
	 * generation check in timer_dispatch_pending() rejects the old work
	 * instead of invoking the new timer's callback. */
	timer_dispatch_pending(slot, id, count);
}

/* Runs the callback of every timer that has expired since the last pass. */
static void
timer_dispatch(
	void)
{
	unsigned slot;
	uint32_t pending;

	/* Serves each slot that has a pending expiry. */
	for (slot = 0;
	     slot < LIBC_TIMER_MAX;
	     slot++) {
		pending = __atomic_load_n(&timer_slots[slot].pending,
					  __ATOMIC_ACQUIRE);
		if (pending != 0)
			timer_dispatch_slot(slot);
	}
}

/*
 * Forgets every timer in the child after fork.
 *
 * POSIX timers are not inherited.  Only the calling thread survives, so
 * discard the copied slots and invalidate every public ID.  The fixed slot
 * array intentionally needs no allocation or freeing here.  The service puts
 * the reserved signal back and forgets the worker itself.
 */
static void
timer_fork_child(
	void)
{
	unsigned slot;
	uint32_t state;
	uint32_t pending;
	uint32_t references;
	uint32_t public_id;
	int used;

	/*
	 * Process each slot.  A slot already free is left as it is: where the
	 * processor has no atomic instructions every atomic store is a library
	 * call that takes a lock, and most processes never use a timer.
	 */
	for (slot = 0;
	     slot < LIBC_TIMER_MAX;
	     slot++) {
		/* Samples the fields that a used slot leaves non-zero. */
		state = __atomic_load_n(&timer_slots[slot].state,
					__ATOMIC_RELAXED);
		pending = __atomic_load_n(&timer_slots[slot].pending,
					  __ATOMIC_RELAXED);
		references = __atomic_load_n(&timer_slots[slot].handler_refs,
					     __ATOMIC_RELAXED);
		public_id = __atomic_load_n(&timer_slots[slot].public_id,
					    __ATOMIC_RELAXED);

		/* A slot is used when any of the sampled fields is set. */
		used = 0;
		if (state != TIMER_SLOT_FREE)
			used = 1;
		else if (pending != 0)
			used = 1;
		else if (references != 0)
			used = 1;
		else if (public_id != 0)
			used = 1;

		/* Frees a used slot. */
		if (used != 0) {
			__atomic_store_n(&timer_slots[slot].state,
					 TIMER_SLOT_FREE, __ATOMIC_RELAXED);
			__atomic_store_n(&timer_slots[slot].pending, 0,
					 __ATOMIC_RELAXED);
			__atomic_store_n(&timer_slots[slot].handler_refs, 0,
					 __ATOMIC_RELAXED);
			__atomic_store_n(&timer_slots[slot].public_id, 0,
					 __ATOMIC_RELAXED);
		}

		/* Invalidates every public ID the slot handed out. */
		timer_slots[slot].kernel_id = 0;
		timer_slots[slot].generation =
		    (timer_slots[slot].generation + 1U) &
		    LIBC_TIMER_GENERATION_MASK;
	}

	/* Replaces the lock that a thread of the parent may have held. */
	timer_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}
