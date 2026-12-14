/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library mqueue support.
 *
 * A message queue lives in the kernel (uapi/posix-mq.h) and this file is a
 * thin wrapper around its system call.  An mqd_t is the kernel's descriptor
 * for the queue.  Nothing is kept in shared memory, there is no table of open
 * queues, and no wait is done in user space.
 *
 * A program linked statically against an older C library keeps using that
 * library's queues under /dev/shm and shares no name with a program linked
 * against this one.
 *
 * The only state kept here is the table of SIGEV_THREAD registrations: the
 * kernel signals the process, and the worker thread that libc's timers and
 * asynchronous I/O share starts the user's function.
 */

#include "syscall.h"
#include "sigev-thread.h"
#include "mqueue-token.h"
#include <uapi/syscall.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

_Static_assert(MQ_PRIO_MAX == KERN_POSIX_MQ_PRIO_MAX, "mq priority limit");

/*
 * The state of one SIGEV_THREAD registration slot.
 */
enum mq_notify_state {
	MQ_NOTIFY_FREE = 0,
	MQ_NOTIFY_ACTIVE = 1
};

/*
 * One SIGEV_THREAD registration.
 *
 * A record lives from mq_notify() until the kernel's signal has been turned
 * into a thread, the descriptor is closed, the registration is removed or the
 * process forks.  Every field except state, pending and generation is read
 * and written under mq_notify_lock; those three are read by the signal
 * handler, which takes no lock.
 */
struct mq_notify_record {
	volatile uint32_t state;
	volatile uint32_t pending;
	volatile uint32_t generation;
	int descriptor;
	void (*function)(union sigval);
	union sigval value;
	int has_attributes;
	pthread_attr_t attributes;
};

extern void __pthread_cancel_point(void) __attribute__((weak));
extern int __pthread_cancel_enabled(void) __attribute__((weak));

/*
 * The SIGEV_THREAD registrations of the process.
 *
 * A registration is made by the kernel's queue, which holds the record's token
 * and returns it in the signal.  A free record has state MQ_NOTIFY_FREE; its
 * generation has moved on from the last token it handed out, so a signal that
 * was queued for that token is dropped.  The table is empty in a forked child.
 */
static struct mq_notify_record mq_notify_records[LIBC_MQ_NOTIFY_MAX];

/*
 * The lock of mq_notify_records, taken before the SIGEV_THREAD service's lock.
 *
 * It is replaced in a forked child, which cannot know what a thread of the
 * parent held.
 */
static pthread_mutex_t mq_notify_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * Whether this process has handed mq_source to the SIGEV_THREAD service.
 *
 * It is cleared in a forked child, whose service has to start its own worker.
 * It is protected by mq_notify_lock.
 */
static int mq_source_registered;

static int mq_notify_mark(const siginfo_t *information);
static void mq_notify_dispatch(void);
static void mq_notify_fork_child(void);

/*
 * The message queues' share of the SIGEV_THREAD service.
 *
 * The service keeps this table's address from the first SIGEV_THREAD
 * registration on, so it is constant and lives as long as the process.
 */
static const struct __libc_sigev_source mq_source = {
	SI_MESGQ,
	mq_notify_mark,
	mq_notify_dispatch,
	mq_notify_fork_child
};

static intptr_t mq_call(uint32_t operation, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);
static void cancel_point(void);
static uint32_t cancelable_flag(void);
static int mq_transfer(uint32_t operation, mqd_t descriptor, void *message, size_t length, unsigned priority, unsigned *priority_result, const struct timespec *absolute_timeout, ssize_t *transferred);
static int mq_thread_acquire(mqd_t descriptor, const struct sigevent *notification, uint32_t *token);
static void mq_thread_release_token(uint32_t token);
static void mq_thread_release_descriptor(mqd_t descriptor);
static void mq_record_release_locked(struct mq_notify_record *record);

/*
 * Implements the mq open operation.
 *
 * The attributes and the mode are read only when the queue may be created.
 * The kernel checks the name, so an error number is the same whichever side
 * would have found the fault.
 */
mqd_t
mq_open(
	const char *name,
	int flags,
	...)
{
	va_list arguments;
	struct kern_posix_mq_attr kernel_attribute;
	const struct mq_attr *attribute;
	uintptr_t attribute_address;
	int mode;
	intptr_t descriptor;

	/* Starts with no mode and the default attributes. */
	mode = 0;
	attribute = NULL;
	attribute_address = 0;

	/* Reads the mode and the attributes that only a creating open takes. */
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, int);
		attribute = va_arg(arguments, const struct mq_attr *);
		va_end(arguments);
	}

	/* Passes the attributes in the kernel's form; NULL asks for the defaults. */
	if (attribute != NULL) {
		__mq_attr_to_kernel(attribute, &kernel_attribute);
		attribute_address = (uintptr_t)&kernel_attribute;
	}

	/* Opens or creates the queue. */
	descriptor = mq_call(KERN_POSIX_MQ_OPEN, (uintptr_t)name, (uintptr_t)flags, (uintptr_t)mode, attribute_address);
	if (descriptor < 0)
		return (mqd_t)-1;

	/* Succeeded: the kernel's descriptor is the queue descriptor. */
	return (mqd_t)descriptor;
}

/*
 * Implements the mq close operation.
 *
 * The kernel drops the registration that was made through this descriptor
 * when the descriptor closes; the record that stands for a SIGEV_THREAD
 * registration is dropped here first, so a signal already on its way is
 * ignored.  mq_close is not a cancellation point, so the plain descriptor
 * close is not used.
 */
int
mq_close(
	mqd_t descriptor)
{
	struct kern_posix_mq_attr kernel_attribute;
	intptr_t result;

	/* Refuses a descriptor that is not a queue. */
	result = mq_call(KERN_POSIX_MQ_GETATTR, (uintptr_t)descriptor, (uintptr_t)&kernel_attribute, 0, 0);
	if (result < 0)
		return -1;

	/* Forgets the SIGEV_THREAD registration made through the descriptor. */
	mq_thread_release_descriptor(descriptor);

	/* Closes the descriptor without a cancellation point. */
	result = syscall_result(__syscall6(KERN_SYS_close, (uintptr_t)descriptor, 0, 0, 0, 0, 0));
	if (result < 0)
		return -1;

	/* Succeeded: the descriptor is closed. */
	return 0;
}

/*
 * Implements the mq unlink operation.
 */
int
mq_unlink(
	const char *name)
{
	intptr_t result;

	/* Removes the name; open descriptors keep working. */
	result = mq_call(KERN_POSIX_MQ_UNLINK, (uintptr_t)name, 0, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: the name is removed. */
	return 0;
}

/*
 * Implements the mq send operation.
 */
int
mq_send(
	mqd_t descriptor,
	const char *message,
	size_t length,
	unsigned priority)
{
	int error;

	/* Sends the message, waiting without a time limit when the queue is full. */
	error = mq_transfer(KERN_POSIX_MQ_SEND, descriptor, (void *)message, length, priority, NULL, NULL, NULL);
	if (error != 0)
		return -1;

	/* Succeeded: the message is queued. */
	return 0;
}

/*
 * Implements the mq timedsend operation.
 */
int
mq_timedsend(
	mqd_t descriptor,
	const char *message,
	size_t length,
	unsigned priority,
	const struct timespec *absolute)
{
	int error;

	/* Sends the message, waiting until the time when the queue is full. */
	error = mq_transfer(KERN_POSIX_MQ_SEND, descriptor, (void *)message, length, priority, NULL, absolute, NULL);
	if (error != 0)
		return -1;

	/* Succeeded: the message is queued. */
	return 0;
}

/*
 * Implements the mq receive operation.
 */
ssize_t
mq_receive(
	mqd_t descriptor,
	char *message,
	size_t length,
	unsigned *priority)
{
	ssize_t transferred;
	int error;

	/* Receives a message, waiting without a time limit when the queue is empty. */
	transferred = 0;
	error = mq_transfer(KERN_POSIX_MQ_RECEIVE, descriptor, message, length, 0, priority, NULL, &transferred);
	if (error != 0)
		return -1;

	/* Succeeded: the length of the message. */
	return transferred;
}

/*
 * Implements the mq timedreceive operation.
 */
ssize_t
mq_timedreceive(
	mqd_t descriptor,
	char *message,
	size_t length,
	unsigned *priority,
	const struct timespec *absolute)
{
	ssize_t transferred;
	int error;

	/* Receives a message, waiting until the time when the queue is empty. */
	transferred = 0;
	error = mq_transfer(KERN_POSIX_MQ_RECEIVE, descriptor, message, length, 0, priority, absolute, &transferred);
	if (error != 0)
		return -1;

	/* Succeeded: the length of the message. */
	return transferred;
}

/*
 * Implements the mq getattr operation.
 *
 * mq_flags holds O_NONBLOCK or nothing.
 */
int
mq_getattr(
	mqd_t descriptor,
	struct mq_attr *attribute)
{
	struct kern_posix_mq_attr kernel_attribute;
	intptr_t result;

	/* Refuses a missing result buffer. */
	if (attribute == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Reads the queue's attributes. */
	result = mq_call(KERN_POSIX_MQ_GETATTR, (uintptr_t)descriptor, (uintptr_t)&kernel_attribute, 0, 0);
	if (result < 0)
		return -1;

	/* Hands the attributes over in the public form. */
	__mq_attr_from_kernel(&kernel_attribute, attribute);

	/* Succeeded: the attributes are filled in. */
	return 0;
}

/*
 * Implements the mq setattr operation.
 *
 * Only O_NONBLOCK of mq_flags changes anything.
 */
int
mq_setattr(
	mqd_t descriptor,
	const struct mq_attr *attribute,
	struct mq_attr *old_attribute)
{
	struct kern_posix_mq_attr new_attribute;
	struct kern_posix_mq_attr old_kernel_attribute;
	uintptr_t old_address;
	intptr_t result;

	/* Refuses a missing new value. */
	if (attribute == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Asks for the previous attributes only when the caller wants them. */
	old_address = 0;
	if (old_attribute != NULL)
		old_address = (uintptr_t)&old_kernel_attribute;

	/* Changes the descriptor's blocking mode. */
	__mq_attr_to_kernel(attribute, &new_attribute);
	result = mq_call(KERN_POSIX_MQ_SETATTR, (uintptr_t)descriptor, (uintptr_t)&new_attribute, old_address, 0);
	if (result < 0)
		return -1;

	/* Hands the previous attributes over in the public form. */
	if (old_attribute != NULL)
		__mq_attr_from_kernel(&old_kernel_attribute, old_attribute);

	/* Succeeded: the attributes are changed. */
	return 0;
}

/*
 * Implements the mq notify operation.
 *
 * The kernel takes at most one registration per queue.  A SIGEV_THREAD
 * registration is given a record here, and the record's token is what the
 * kernel signals back.
 */
int
mq_notify(
	mqd_t descriptor,
	const struct sigevent *notification)
{
	struct kern_posix_mq_notify kernel_notify;
	uint32_t token;
	intptr_t result;
	int error;

	/* Removes the registration. */
	if (notification == NULL) {
		result = mq_call(KERN_POSIX_MQ_NOTIFY, (uintptr_t)descriptor, 0, 0, 0);
		if (result < 0)
			return -1;

		/* Forgets the SIGEV_THREAD registration made through the descriptor. */
		mq_thread_release_descriptor(descriptor);

		/* Succeeded: the registration is removed. */
		return 0;
	}

	/* Builds the kernel's request from the kind of notification. */
	memset(&kernel_notify, 0, sizeof(kernel_notify));
	token = 0;
	if (notification->sigev_notify == SIGEV_NONE) {
		/* Occupies the queue's registration and signals nothing. */
		kernel_notify.kind = KERN_POSIX_MQ_NOTIFY_NONE;
	} else if (notification->sigev_notify == SIGEV_SIGNAL) {
		/* The kernel checks the signal number. */
		kernel_notify.kind = KERN_POSIX_MQ_NOTIFY_SIGNAL;
		kernel_notify.signo = notification->sigev_signo;
		kernel_notify.value = notification->sigev_value.__sival_pad;
	} else if (notification->sigev_notify == SIGEV_THREAD) {
		/* Takes a record and lets the kernel carry its token. */
		error = mq_thread_acquire(descriptor, notification, &token);
		if (error != 0) {
			errno = error;
			return -1;
		}

		/* Names the record by its token. */
		kernel_notify.kind = KERN_POSIX_MQ_NOTIFY_THREAD;
		kernel_notify.value = token;
	} else {
		/* Refuses a kind of notification a queue does not take. */
		errno = EINVAL;
		return -1;
	}

	/* Registers the notification. */
	result = mq_call(KERN_POSIX_MQ_NOTIFY, (uintptr_t)descriptor, (uintptr_t)&kernel_notify, 0, 0);
	if (result < 0) {
		/* Gives the record back and keeps the kernel's error number. */
		error = errno;
		if (token != 0U) {
			mq_thread_release_token(token);
		}

		/* Restores the error number the release may have changed. */
		errno = error;
		return -1;
	}

	/* Succeeded: the notification is registered. */
	return 0;
}

/*
 * Calls the kernel's queue system call.
 *
 * Reports the result, or -1 with errno set.
 */
static intptr_t
mq_call(
	uint32_t operation,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d)
{
	intptr_t result;

	/* Makes the call and turns a negative error into errno. */
	result = syscall_result(__syscall6(KERN_SYS_posix_mq, operation, a, b, c, d, 0));

	/* Passes on what the kernel answered. */
	return result;
}

/*
 * Lets a pending thread cancellation act here.
 */
static void
cancel_point(
	void)
{
	/* Runs the cancellation point when the thread library is linked. */
	if (__pthread_cancel_point != NULL)
		__pthread_cancel_point();
}

/*
 * Reports the flag that lets a thread cancellation interrupt a wait.
 *
 * It is set only when the thread is cancelable now; the kernel then returns
 * EINTR and the cancellation point after the call ends the thread.
 */
static uint32_t
cancelable_flag(
	void)
{
	int enabled;

	/* Leaves the wait uncancelable when the thread library is not linked. */
	if (__pthread_cancel_enabled == NULL)
		return 0U;

	/* Asks the thread library whether the thread is cancelable now. */
	enabled = __pthread_cancel_enabled();
	if (enabled == 0)
		return 0U;

	/* The wait may be interrupted by a cancellation. */
	return KERN_POSIX_MQ_CANCELABLE;
}

/*
 * Sends or receives one message.
 *
 * Both are cancellation points, before and after the call and also when the
 * call fails.  A NULL absolute time waits without a limit.  Reports 0 with the
 * length in transferred (receive), or -1 with errno set.
 */
static int
mq_transfer(
	uint32_t operation,
	mqd_t descriptor,
	void *message,
	size_t length,
	unsigned priority,
	unsigned *priority_result,
	const struct timespec *absolute_timeout,
	ssize_t *transferred)
{
	struct kern_posix_mq_xfer transfer;
	intptr_t result;
	int error;

	/* Fills in the message, and the limit of the wait when there is one. */
	memset(&transfer, 0, sizeof(transfer));
	transfer.buffer = (uint64_t)(uintptr_t)message;
	transfer.length = (uint64_t)length;
	transfer.priority = (uint32_t)priority;
	if (absolute_timeout != NULL) {
		transfer.timeout_sec = (int64_t)absolute_timeout->tv_sec;
		transfer.timeout_nsec = (int64_t)absolute_timeout->tv_nsec;
		transfer.flags |= KERN_POSIX_MQ_TIMED;
	}

	/* Acts on a cancellation that arrived before the call. */
	cancel_point();

	/* Lets the kernel return EINTR when a cancellation arrives during the wait. */
	transfer.flags |= cancelable_flag();

	/* Sends or receives the message. */
	result = mq_call(operation, (uintptr_t)descriptor, (uintptr_t)&transfer, 0, 0);
	error = errno;

	/* Acts on a cancellation that interrupted the wait or arrived during the call. */
	cancel_point();

	/* Reports a failed call with the error the kernel gave. */
	if (result < 0) {
		errno = error;
		return -1;
	}

	/* Hands over the length and the priority of a received message. */
	if (operation == KERN_POSIX_MQ_RECEIVE) {
		if (priority_result != NULL) {
			*priority_result = (unsigned)transfer.priority;
		}

		/* Reports the length of the message. */
		if (transferred != NULL) {
			*transferred = (ssize_t)result;
		}
	}

	/* Succeeded: the message moved. */
	return 0;
}

/*
 * Takes a record for a SIGEV_THREAD registration and reports its token.
 *
 * The first registration hands the service this library's source.  Reports 0,
 * or an error number: EINVAL for a missing function, EAGAIN when every
 * record is in use.
 */
static int
mq_thread_acquire(
	mqd_t descriptor,
	const struct sigevent *notification,
	uint32_t *token)
{
	struct mq_notify_record *record;
	unsigned slot;
	unsigned found;
	uint32_t generation;
	int error;

	/* Refuses a SIGEV_THREAD request that names no function. */
	if (notification->sigev_notify_function == NULL)
		return EINVAL;

	/* Takes the table, so that two registrations never get the same record. */
	(void)pthread_mutex_lock(&mq_notify_lock);

	/* Finds a free record. */
	found = LIBC_MQ_NOTIFY_MAX;
	for (slot = 0;
	     slot < LIBC_MQ_NOTIFY_MAX;
	     slot++) {
		if (mq_notify_records[slot].state == MQ_NOTIFY_FREE) {
			found = slot;
			break;
		}
	}

	/* Reports that every record is in use. */
	if (found == LIBC_MQ_NOTIFY_MAX) {
		(void)pthread_mutex_unlock(&mq_notify_lock);
		return EAGAIN;
	}

	/* Makes sure the service's handler and worker exist before a signal can come. */
	if (mq_source_registered == 0) {
		error = __libc_sigev_register(&mq_source);
		if (error != 0) {
			(void)pthread_mutex_unlock(&mq_notify_lock);
			return error;
		}

		/* Remembers that the service has this source. */
		mq_source_registered = 1;
	}

	/* Fills the record in; the state is published last, after everything the handler may read. */
	record = &mq_notify_records[found];
	record->descriptor = descriptor;
	record->function = notification->sigev_notify_function;
	record->value = notification->sigev_value;
	record->has_attributes = 0;
	if (notification->sigev_notify_attributes != NULL) {
		record->attributes = *notification->sigev_notify_attributes;
		record->has_attributes = 1;
	}

	/* Names the registration by its slot and the record's current generation. */
	generation = __atomic_load_n(&record->generation, __ATOMIC_RELAXED);
	*token = __mq_token_make(found, generation);

	/* Publishes the record to the signal handler. */
	__atomic_store_n(&record->pending, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&record->state, MQ_NOTIFY_ACTIVE, __ATOMIC_RELEASE);

	/* Lets other threads use the table. */
	(void)pthread_mutex_unlock(&mq_notify_lock);

	/* Succeeded: the record is in use and the token is its name. */
	return 0;
}

/*
 * Gives back the record a token names, if it is still the current one.
 */
static void
mq_thread_release_token(
	uint32_t token)
{
	unsigned slot;
	uint32_t generation;
	uint32_t current_generation;
	int matches;
	int error;

	/* Ignores a value that is no token. */
	error = __mq_token_split(token, &slot, &generation);
	if (error != 0)
		return;

	/* Takes the table, so that the record is not released twice. */
	(void)pthread_mutex_lock(&mq_notify_lock);

	/* Releases the record when it is still the registration the token names. */
	current_generation = __atomic_load_n(&mq_notify_records[slot].generation, __ATOMIC_RELAXED);
	matches = __mq_token_matches(token, slot, current_generation);
	if (matches != 0) {
		if (mq_notify_records[slot].state == MQ_NOTIFY_ACTIVE) {
			mq_record_release_locked(&mq_notify_records[slot]);
		}
	}

	/* Lets other threads use the table. */
	(void)pthread_mutex_unlock(&mq_notify_lock);
}

/*
 * Gives back every record made through a descriptor.
 *
 * The kernel has dropped, or is about to drop, the registration that went
 * with them.  A signal still in flight for such a record is ignored because
 * its generation has moved on.
 */
static void
mq_thread_release_descriptor(
	mqd_t descriptor)
{
	unsigned slot;

	/* Takes the table, so that no record changes while the descriptor's are released. */
	(void)pthread_mutex_lock(&mq_notify_lock);

	/* Releases each active record of the descriptor. */
	for (slot = 0;
	     slot < LIBC_MQ_NOTIFY_MAX;
	     slot++) {
		if (mq_notify_records[slot].state != MQ_NOTIFY_ACTIVE)
			continue;

		/* Skips a record that belongs to another descriptor. */
		if (mq_notify_records[slot].descriptor != descriptor)
			continue;

		/* Ends the registration of a record that belongs to the descriptor. */
		mq_record_release_locked(&mq_notify_records[slot]);
	}

	/* Lets other threads use the table. */
	(void)pthread_mutex_unlock(&mq_notify_lock);
}

/*
 * Frees a record and ends the generation its token belonged to.
 *
 * The lock is held.  The generation wraps in 16 bits, so a token is
 * recognized as stale unless its slot was reused 65536 times meanwhile.
 */
static void
mq_record_release_locked(
	struct mq_notify_record *record)
{
	uint32_t generation;

	/* Ends the generation, so a signal carrying the old token is dropped. */
	generation = __atomic_load_n(&record->generation, __ATOMIC_RELAXED);
	generation = (generation + 1U) & LIBC_MQ_TOKEN_GENERATION_MASK;
	__atomic_store_n(&record->generation, generation, __ATOMIC_RELEASE);

	/* Frees the record; a mark that is still running can no longer match it. */
	__atomic_store_n(&record->pending, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&record->state, MQ_NOTIFY_FREE, __ATOMIC_RELEASE);
}

/*
 * Records that the kernel signaled a registration, in the signal handler.
 *
 * It takes no lock and calls nothing but atomic loads and stores.  Reports 0
 * when the signal belongs to a live registration, so that the service wakes the
 * worker, and 1 for a token that is stale or is not this library's.  A mark
 * that runs while its record is released and reused leaves the new
 * registration's pending token alone because dispatch compares the token
 * with the current one.
 */
static int
mq_notify_mark(
	const siginfo_t *information)
{
	struct mq_notify_record *record;
	uint64_t token;
	unsigned slot;
	uint32_t generation;
	uint32_t state;
	int matches;
	int error;

	/* Splits the token the kernel returned in the signal's value. */
	token = information->si_value.__sival_pad;
	error = __mq_token_split(token, &slot, &generation);
	if (error != 0)
		return 1;

	/* Drops a token whose registration was released. */
	record = &mq_notify_records[slot];
	state = __atomic_load_n(&record->state, __ATOMIC_ACQUIRE);
	if (state != MQ_NOTIFY_ACTIVE)
		return 1;

	/* Drops a token from before the record was reused. */
	generation = __atomic_load_n(&record->generation, __ATOMIC_ACQUIRE);
	matches = __mq_token_matches(token, slot, generation);
	if (matches == 0)
		return 1;

	/* Leaves the token for the worker. */
	__atomic_store_n(&record->pending, (uint32_t)token, __ATOMIC_RELEASE);

	/* Succeeded: the signal belongs to a live registration. */
	return 0;
}

/*
 * Starts the thread of every registration the kernel signaled, in the worker.
 *
 * A registration fires once, so the record is freed before its thread starts
 * and the user's function may register again.
 */
static void
mq_notify_dispatch(
	void)
{
	struct mq_notify_record *record;
	void (*function)(union sigval);
	union sigval value;
	pthread_attr_t attributes;
	int has_attributes;
	unsigned slot;
	uint32_t signaled;
	uint32_t token;
	uint32_t generation;
	int matches;
	int fire;

	/* Visits every record for a signaled registration. */
	for (slot = 0;
	     slot < LIBC_MQ_NOTIFY_MAX;
	     slot++) {
		record = &mq_notify_records[slot];

		/* Skips a record nobody signaled, without taking the lock. */
		signaled = __atomic_load_n(&record->pending, __ATOMIC_ACQUIRE);
		if (signaled == 0U) {
			continue;
		}

		/* Takes the table, so that the record is not released while it is read. */
		(void)pthread_mutex_lock(&mq_notify_lock);

		/* Takes the signal, and confirms the record is still the registration it was for. */
		token = __atomic_exchange_n(&record->pending, 0, __ATOMIC_ACQ_REL);
		generation = __atomic_load_n(&record->generation, __ATOMIC_RELAXED);
		matches = __mq_token_matches(token, slot, generation);
		fire = 0;
		if (token != 0U) {
			if (record->state == MQ_NOTIFY_ACTIVE) {
				if (matches != 0) {
					fire = 1;
				}
			}
		}

		/* Copies what the thread needs and frees the record. */
		function = NULL;
		value.__sival_pad = 0;
		has_attributes = 0;
		if (fire != 0) {
			function = record->function;
			value = record->value;
			has_attributes = record->has_attributes;
			if (has_attributes != 0) {
				attributes = record->attributes;
			}

			/* Ends the registration: it fires once. */
			mq_record_release_locked(record);
		}

		/* Lets other threads use the table. */
		(void)pthread_mutex_unlock(&mq_notify_lock);

		/* Starts the thread of the signaled registration; a failure to start drops it. */
		if (fire != 0 && has_attributes != 0) {
			(void)__libc_sigev_start_thread(function, value, &attributes);
		} else if (fire != 0) {
			(void)__libc_sigev_start_thread(function, value, NULL);
		}
	}
}

/*
 * Forgets every registration in a forked child.
 *
 * A child does not inherit its parent's registrations, and the service must
 * be handed this source again before the child's first registration.
 */
static void
mq_notify_fork_child(
	void)
{
	unsigned slot;
	int used;

	/* Frees each record that is in use; a record already free is left as it is. */
	for (slot = 0;
	     slot < LIBC_MQ_NOTIFY_MAX;
	     slot++) {
		used = 0;
		if (mq_notify_records[slot].state != MQ_NOTIFY_FREE)
			used = 1;
		else if (mq_notify_records[slot].pending != 0U)
			used = 1;

		/* Ends the generation of a record that was in use. */
		if (used != 0) {
			mq_record_release_locked(&mq_notify_records[slot]);
		}
	}

	/* Makes the child hand its service the source again. */
	mq_source_registered = 0;

	/* Replaces the lock that a thread of the parent may have held. */
	mq_notify_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}
