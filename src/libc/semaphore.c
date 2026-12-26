/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library semaphore support.
 */

#include "syscall.h"
#include <uapi/syscall.h>
#include <uapi/usync.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define SEM_MAGIC 0x5a53454dU
#define SEM_WAITERS_BIT 0x80000000U
#define SEM_COUNT_MASK 0x7fffffffU

_Static_assert(SEM_VALUE_MAX == SEM_COUNT_MASK, "SEM_VALUE_MAX must match the lower 31 bits of sem->value");

extern void __pthread_cancel_point(void) __attribute__((weak));
extern int __pthread_cancel_enabled(void) __attribute__((weak));

static int sem_wait_common(sem_t *sem, clockid_t clock, const struct timespec *absolute);
static void cancel_point(void);
static int sem_usync_wait(sem_t *sem, const struct timespec *timeout, clockid_t clock);
static uintptr_t cancelable_flag(void);
static void sem_usync_wake(sem_t *sem, int pshared);
static int named_sem_name(const char *name, char output[PATH_MAX]);

/*
 * Implements the sem init operation.
 */
int
sem_init(
	sem_t *sem,
	int pshared,
	unsigned value)
{
	/* Handles the sem availability. */
	if (sem == NULL || value > SEM_VALUE_MAX) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	sem->value = value;
	sem->waiters = 0;
	sem->guard = 0;
	sem->pshared = pshared != 0;
	__atomic_store_n(&sem->magic, SEM_MAGIC, __ATOMIC_RELEASE);

	/* Reports successful completion. */
	return 0;
}

/*
 * Destroys an initialized semaphore when no threads are waiting on it.
 */
int
sem_destroy(
	sem_t *sem)
{
	/* Rejects a null or uninitialized semaphore. */
	if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != SEM_MAGIC) {
		errno = EINVAL;
		return -1;
	}

	/* Refuses to destroy a semaphore with active waiters. */
	if (__atomic_load_n(&sem->waiters, __ATOMIC_ACQUIRE) != 0) {
		errno = EBUSY;
		return -1;
	}

	/* Marks the semaphore destroyed. */
	sem->magic = 0;

	/* Succeeded: the semaphore has been destroyed. */
	return 0;
}

/*
 * Attempts to decrement a semaphore count without blocking.
 */
int
sem_trywait(
	sem_t *sem)
{
	uint32_t word;
	uint32_t count;
	uint32_t next;
	int swapped;

	/* Rejects a null or uninitialized semaphore. */
	if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != SEM_MAGIC) {
		errno = EINVAL;
		return -1;
	}

	/* Decrements the count while preserving the sticky waiter bit. */
	word = __atomic_load_n(&sem->value, __ATOMIC_RELAXED);
	for (;;) {
		count = word & SEM_COUNT_MASK;
		if (count == 0) {
			errno = EAGAIN;
			return -1;
		}

		next = (word & SEM_WAITERS_BIT) | (count - 1U);
		swapped = __atomic_compare_exchange_n(&sem->value,
						      &word,
						      next,
						      0,
						      __ATOMIC_ACQUIRE,
						      __ATOMIC_RELAXED);
		if (swapped != 0)
			break;
	}

	/* Succeeded: one count has been acquired. */
	return 0;
}

/*
 * Implements the sem wait operation.
 */
int
sem_wait(
	sem_t *sem)
{
	int function_result;

	/* Obtains the sem wait common result. */
	function_result = sem_wait_common(sem, CLOCK_REALTIME, NULL);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sem timedwait operation.
 */
int
sem_timedwait(
	sem_t *sem,
	const struct timespec *absolute)
{
	int function_result;

	/* Handles the absolute availability. */
	if (absolute == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Obtains the sem wait common result. */
	function_result = sem_wait_common(sem, CLOCK_REALTIME, absolute);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sem clockwait operation.
 */
int
sem_clockwait(
	sem_t *sem,
	clockid_t clock,
	const struct timespec *absolute)
{
	int function_result;

	/* Handles the absolute availability. */
	if (absolute == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Obtains the sem wait common result. */
	function_result = sem_wait_common(sem, clock, absolute);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Increments a semaphore count and wakes one waiter if sleepers may exist.
 *
 * This function is async-signal-safe: it updates sem->value with a lock-free
 * compare-and-exchange and never reads sem_t fields after the count becomes
 * visible to waiters.
 */
int
sem_post(
	sem_t *sem)
{
	uint32_t word;
	uint32_t count;
	uint32_t next;
	int pshared;
	int swapped;

	/* Rejects a null or uninitialized semaphore. */
	if (sem == NULL || __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != SEM_MAGIC) {
		errno = EINVAL;
		return -1;
	}

	/* Reads the sharing flag before publishing the incremented count. */
	pshared = 0;
	if (sem->pshared != 0)
		pshared = 1;

	/* Atomically increments the count while preserving the sticky waiter bit. */
	word = __atomic_load_n(&sem->value, __ATOMIC_RELAXED);
	for (;;) {
		count = word & SEM_COUNT_MASK;
		if (count >= SEM_VALUE_MAX) {
			errno = EOVERFLOW;
			return -1;
		}

		next = (word & SEM_WAITERS_BIT) | (count + 1U);
		swapped = __atomic_compare_exchange_n(&sem->value,
						      &word,
						      next,
						      0,
						      __ATOMIC_RELEASE,
						      __ATOMIC_RELAXED);
		if (swapped != 0)
			break;
	}

	/*
	 * Inspects only the old value from the CAS to decide whether to wake.
	 * Once the CAS succeeds, a waiter may immediately acquire, destroy, and
	 * unmap the semaphore, so no field of sem may be read afterward.
	 */
	if ((word & SEM_WAITERS_BIT) != 0)
		sem_usync_wake(sem, pshared);

	/* Succeeded: the semaphore count has been incremented. */
	return 0;
}

/*
 * Reports the current semaphore count without the sticky waiter bit.
 */
int
sem_getvalue(
	sem_t *sem,
	int *result)
{
	uint32_t word;

	/* Rejects a null pointer or uninitialized semaphore. */
	if (sem == NULL || result == NULL ||
	    __atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) != SEM_MAGIC) {
		errno = EINVAL;
		return -1;
	}

	/* Masks out the sticky waiter bit to expose only the count. */
	word = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
	*result = (int)(word & SEM_COUNT_MASK);

	/* Succeeded: the current semaphore count has been stored. */
	return 0;
}

/*
 * Implements the sem open operation.
 */
sem_t *
sem_open(
	const char *name,
	int flags,
	...)
{
	char object_name[PATH_MAX];
	mode_t mode;
	unsigned value;
	sem_t *sem;
	int descriptor, created;

	va_list args;

	mode = 0;
	value = 0;
	created = 0;

	/* Handles a failed named sem name operation. */
	if (named_sem_name(name, object_name) != 0)
		return SEM_FAILED;

	/* Checks the active flags. */
	if ((flags & O_CREAT) != 0) {
		va_start(args, flags);
		mode = va_arg(args, mode_t);
		value = va_arg(args, unsigned);
		va_end(args);

		/* Validates the current value. */
		if (value > SEM_VALUE_MAX) {
			errno = EINVAL;

			/* Returns the computed result. */
			return SEM_FAILED;
		}
	}

	/* Checks the active flags. */
	if ((flags & O_CREAT) != 0) {
		descriptor =
		    shm_open(object_name, O_RDWR | O_CREAT | O_EXCL, mode);

		/* Checks the file descriptor. */
		if (descriptor >= 0)
			created = 1;
		else if (errno == EEXIST && (flags & O_EXCL) == 0)
			descriptor = shm_open(object_name, O_RDWR, mode);
	} else {
		descriptor = shm_open(object_name, O_RDWR, mode);
	}

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return SEM_FAILED;

	/* Handles a failed ftruncate operation. */
	if (created && ftruncate(descriptor, (off_t)sizeof(*sem)) != 0) {
		(void)close(descriptor);
		(void)shm_unlink(object_name);

		/* Returns the computed result. */
		return SEM_FAILED;
	}
	sem = mmap(NULL, sizeof(*sem), PROT_READ | PROT_WRITE, MAP_SHARED,
		   descriptor, 0);
	(void)close(descriptor);

	/* Handles an operation failure. */
	if (sem == MAP_FAILED) {
		/* Handles the created condition. */
		if (created)
			(void)shm_unlink(object_name);

		/* Returns the computed result. */
		return SEM_FAILED;
	}

	/* Handles the created condition. */
	if (created) {
		(void)sem_init(sem, 1, value);
	} else if (__atomic_load_n(&sem->magic, __ATOMIC_ACQUIRE) !=
		   SEM_MAGIC) {
		(void)munmap(sem, sizeof(*sem));
		errno = EINVAL;

		/* Returns the computed result. */
		return SEM_FAILED;
	}

	/* Returns the computed result. */
	return sem;
}

/*
 * Implements the sem close operation.
 */
int
sem_close(
	sem_t *sem)
{
	int function_result;

	/* Handles an operation failure. */
	if (sem == NULL || sem == SEM_FAILED) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	(void)msync(sem, sizeof(*sem), MS_SYNC);

	/* Obtains the munmap result. */
	function_result = munmap(sem, sizeof(*sem));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sem unlink operation.
 */
int
sem_unlink(
	const char *name)
{
	int function_result;
	char object_name[PATH_MAX];

	/* Computes the function result. */
	function_result = named_sem_name(name, object_name) == 0 ? shm_unlink(object_name)
						      : -1;

	/* Returns the computed result. */
	return function_result;
}

/* Waits until a semaphore count is acquired or the wait fails. */
static int
sem_wait_common(
	sem_t *sem,
	clockid_t clock,
	const struct timespec *absolute)
{
	uint32_t word;
	uint32_t expected;
	int saved_errno;
	int pshared;
	int taken;
	int marked;

	cancel_point();

	/* Rejects an unsupported clock when an absolute deadline is supplied. */
	if (absolute != NULL &&
	    (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)) {
		errno = EINVAL;
		return -1;
	}

	/* Loops until a count is acquired or a terminal wait error occurs. */
	for (;;) {
		/*
		 * Takes a count.  A cancel request that arrives from here on waits
		 * for the next cancellation point, so that the count is not lost.
		 */
		taken = sem_trywait(sem);
		if (taken == 0)
			return 0;

		/* Propagates any error other than an empty semaphore. */
		if (errno != EAGAIN)
			return -1;

		/*
		 * Reads pshared and registers this waiter before setting the sticky
		 * waiter bit, keeping sem_destroy from reclaiming the semaphore.
		 */
		pshared = 0;
		if (sem->pshared != 0)
			pshared = 1;

		(void)__atomic_add_fetch(&sem->waiters, 1, __ATOMIC_RELAXED);

		/*
		 * Transitions an empty word from 0 to SEM_WAITERS_BIT so subsequent
		 * posts wake sleepers.  If a count arrived concurrently, rolls back
		 * waiter accounting and retries acquisition immediately.
		 */
		expected = 0;
		marked = __atomic_compare_exchange_n(&sem->value,
						     &expected,
						     SEM_WAITERS_BIT,
						     0,
						     __ATOMIC_RELAXED,
						     __ATOMIC_RELAXED);
		if (marked == 0 && expected != SEM_WAITERS_BIT) {
			(void)__atomic_sub_fetch(&sem->waiters, 1, __ATOMIC_RELAXED);
			continue;
		}

		/* Sleeps while sem->value holds only SEM_WAITERS_BIT (count == 0). */
		if (sem_usync_wait(sem, absolute, clock) != 0) {
			saved_errno = errno;

			/* Retries immediately if sem->value changed before sleeping. */
			if (saved_errno == EAGAIN) {
				(void)__atomic_sub_fetch(&sem->waiters, 1, __ATOMIC_RELAXED);
				continue;
			}

			/*
			 * This thread leaves without a count.  A post may have woken
			 * it, so it hands the wake to the next sleeper while it is
			 * still counted, which keeps the semaphore from being
			 * destroyed.
			 */
			word = __atomic_load_n(&sem->value, __ATOMIC_ACQUIRE);
			if ((word & SEM_COUNT_MASK) != 0)
				sem_usync_wake(sem, pshared);

			(void)__atomic_sub_fetch(&sem->waiters, 1, __ATOMIC_RELAXED);

			/*
			 * A cancellation request must be acted on only after
			 * waiter accounting is rolled back.  An ordinary signal
			 * remains EINTR.
			 */
			if (saved_errno == EINTR)
				cancel_point();

			errno = saved_errno;
			return -1;
		}

		/* Looks again; a request is acted on where the next wait reports it. */
		(void)__atomic_sub_fetch(&sem->waiters, 1, __ATOMIC_RELAXED);
	}
}

/* Supports the cancel point operation. */
static void
cancel_point(
	void)
{
	/* Handles the pthread cancel point availability. */
	if (__pthread_cancel_point != NULL)
		__pthread_cancel_point();
}

/* Supports the sem usync wait operation. */
static int
sem_usync_wait(
	sem_t *sem,
	const struct timespec *timeout,
	clockid_t clock)
{
	intptr_t result;
	uintptr_t timeout_flags;

	timeout_flags = 0;

	/* Handles the timeout availability. */
	if (timeout != NULL) {
		timeout_flags = KERN_USYNC_ABSTIME;

		/* Handles the clock condition. */
		if (clock == CLOCK_REALTIME)
			timeout_flags |= KERN_USYNC_CLOCK_REALTIME;
	}
	result = syscall_result(
	    __syscall6(KERN_SYS_usync, (uintptr_t)&sem->value,
		       KERN_USYNC_WAIT, SEM_WAITERS_BIT, (uintptr_t)timeout, 0,
		       (sem->pshared ? 0 : KERN_USYNC_PRIVATE) |
			   cancelable_flag() | timeout_flags));

	/* Returns the computed result. */
	return result < 0 ? -1 : 0;
}

/* Supports the cancelable flag operation. */
static uintptr_t
cancelable_flag(
	void)
{
	uintptr_t function_result;

	/* Computes the function result. */
	function_result = __pthread_cancel_enabled != NULL && __pthread_cancel_enabled()
		   ? KERN_USYNC_CANCELABLE
		   : 0;

	/* Returns the computed result. */
	return function_result;
}

/* Supports the sem usync wake operation. */
static void
sem_usync_wake(
	sem_t *sem,
	int pshared)
{
	(void)__syscall6(KERN_SYS_usync, (uintptr_t)&sem->value,
			 KERN_USYNC_WAKE, 0, 0, 1,
			 pshared ? 0 : KERN_USYNC_PRIVATE);
}

/* Supports the named sem name operation. */
static int
named_sem_name(
	const char *name,
	char output[PATH_MAX])
{
	size_t length;

	/* Handles a failed strchr operation. */
	if (name == NULL || name[0] != '/' || name[1] == '\0' ||
	    strchr(name + 1, '/') != NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	length = strlen(name + 1);

	/* Checks the current data length. */
	if (length > PATH_MAX - sizeof("/sem.")) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	memcpy(output, "/sem.", sizeof("/sem.") - 1U);
	memcpy(output + sizeof("/sem.") - 1U, name + 1, length + 1U);

	/* Reports successful completion. */
	return 0;
}
