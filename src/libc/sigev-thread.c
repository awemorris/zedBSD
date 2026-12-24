/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SIGEV_THREAD service that libc's timers, asynchronous I/O and message
 * queues share.
 *
 * Creating a user thread is a libc operation, so a notification that asks for
 * a thread cannot be made by the kernel.  The kernel raises the reserved
 * signal instead.  The handler only asks each registered source whether the
 * event is its own and wakes a private usync word; allocation and
 * pthread_create() are confined to the worker thread that the sources'
 * dispatch functions run on.
 */

#include "syscall.h"
#include "sigev-thread.h"

#include <uapi/syscall.h>
#include <uapi/usync.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LIBC_SIGEV_SOURCE_MAX 4U
#define LIBC_SIGEV_SIGNAL __KERN_SIGEV_THREAD_SIGNAL

/*
 * What a notification thread needs to call the program's function.
 *
 * One record is allocated for each thread started by
 * __libc_sigev_start_thread() and is freed by that thread before it calls
 * the function.
 */
struct sigev_thread_record {
	void (*function)(union sigval);
	union sigval value;
};

/*
 * The registered sources, in registration order.
 *
 * A slot is filled before sigev_source_count is raised, and a slot is never
 * changed afterwards, so the handler can read the first sigev_source_count
 * slots without a lock.  Only __libc_sigev_register() writes it, with
 * sigev_lock held.
 */
static const struct __libc_sigev_source *sigev_sources[LIBC_SIGEV_SOURCE_MAX];

/*
 * How many slots of sigev_sources are filled.
 *
 * The handler reads it without a lock (acquire); the registration publishes
 * a slot with a release store.  It is not reset by fork, because the child
 * may register the same sources again.
 */
static volatile uint32_t sigev_source_count;

/*
 * Serializes registration and worker start-up.
 *
 * The handler and the worker never take it.  A caller's own lock (the timer
 * lock, the message queue lock) is taken before it, and no source function
 * is called while it is held.
 */
static pthread_mutex_t sigev_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * The word the worker sleeps on.
 *
 * The handler adds one to it before waking, so a wake that arrives just
 * before the worker sleeps is seen by the worker's comparison and is not
 * lost.  Fork sets it back to zero in the child.
 */
static volatile uint32_t sigev_wake_generation;

/*
 * Whether the handler is installed and the worker runs.
 *
 * It is set with sigev_lock held and cleared in the fork child.  The service
 * is kept after the last source goes away: a notification the kernel has
 * already queued would otherwise meet the default disposition of the
 * reserved signal, which lies outside the public real-time range and is
 * therefore invisible to the program.
 */
static int sigev_service_ready;

/*
 * The action the reserved signal had before the handler was installed.
 *
 * Start-up failure and fork put it back.
 */
static struct sigaction sigev_previous_action;

extern void __signal_restorer(void);
extern void __pthread_leave_program(void);

static intptr_t sigev_syscall(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);
static int sigev_service_start_locked(void);
static void sigev_signal_handler(int signo, siginfo_t *information, void *context);
static void *sigev_worker(void *argument);
static void *sigev_thread_start(void *argument);

/*
 * Adds a source to the shared service.
 *
 * The first registration installs the handler for the reserved signal and
 * starts the worker.  Registering the same source again does nothing once the
 * service runs.  Reports 0, or an error number: EINVAL for an unusable
 * source, EAGAIN when the table is full or the worker could not be created.
 */
int
__libc_sigev_register(
	const struct __libc_sigev_source *source)
{
	uint32_t count;
	uint32_t index;
	int found;
	int error;

	/* Refuses a missing source. */
	if (source == NULL)
		return EINVAL;

	/* Refuses a source whose handler function the handler could not call. */
	if (source->mark == NULL)
		return EINVAL;

	/* Refuses a source whose dispatch function the worker could not call. */
	if (source->dispatch == NULL)
		return EINVAL;

	/* Looks for the source in the table and adds it when it is new. */
	(void)pthread_mutex_lock(&sigev_lock);

	count = __atomic_load_n(&sigev_source_count, __ATOMIC_RELAXED);
	found = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (sigev_sources[index] == source)
			found = 1;
	}

	/* Refuses a new source when the table is full. */
	if (found == 0 && count >= LIBC_SIGEV_SOURCE_MAX) {
		(void)pthread_mutex_unlock(&sigev_lock);

		/* The table is full: the caller may try again after a fork. */
		return EAGAIN;
	}

	/* Adds a source that is not in the table yet. */
	if (found == 0) {
		/*
		 * The slot is filled before the count is raised, so a handler
		 * that sees the new count sees the source.
		 */
		sigev_sources[count] = source;
		__atomic_store_n(&sigev_source_count, count + 1U,
				 __ATOMIC_RELEASE);
	}

	/* Starts the handler and the worker when this is the first source. */
	error = 0;
	if (sigev_service_ready == 0)
		error = sigev_service_start_locked();

	(void)pthread_mutex_unlock(&sigev_lock);

	/* Reports why the service could not start. */
	if (error != 0)
		return error;

	/* Succeeded: the source is registered and the worker runs. */
	return 0;
}

/*
 * Runs a function on a new detached thread.
 *
 * The thread is created with the attributes the program gave (or the
 * defaults) except that it is detached, because XSH 2.4.2 makes the
 * notification thread detached whatever the attributes say.  The reserved
 * signal is blocked while the thread is created so that the new thread does
 * not inherit a way to receive it.  Reports 0, or an error number.
 */
int
__libc_sigev_start_thread(
	void (*function)(union sigval),
	union sigval value,
	const pthread_attr_t *attributes)
{
	struct sigev_thread_record *record;
	pthread_attr_t copy;
	pthread_t thread;
	sigset_t blocked;
	sigset_t saved;
	int error;

	/* Refuses a notification that has no function to call. */
	if (function == NULL)
		return EINVAL;

	/* Allocates the record the new thread reads its function from. */
	record = malloc(sizeof(*record));
	if (record == NULL)
		return EAGAIN;

	/* Fills in the function and its argument. */
	record->function = function;
	record->value = value;

	/* Copies the program's attributes, or takes the defaults. */
	if (attributes != NULL)
		copy = *attributes;
	else
		(void)pthread_attr_init(&copy);

	/* Makes the thread detached, as the notification asks. */
	(void)pthread_attr_setdetachstate(&copy, PTHREAD_CREATE_DETACHED);

	/*
	 * The reserved signal is outside the public set, so the raw
	 * sigprocmask() blocks it; the public helpers reject it.  The old mask
	 * comes back in saved.
	 */
	blocked = (sigset_t)1ULL << (LIBC_SIGEV_SIGNAL - 1U);
	(void)sigev_syscall(KERN_SYS_sigprocmask, SIG_BLOCK,
			    (uintptr_t)&blocked, (uintptr_t)&saved, 0);

	/* Creates the thread while the reserved signal is blocked. */
	error = pthread_create(&thread, &copy, sigev_thread_start, record);

	/* Gives the calling thread back its own mask. */
	(void)sigev_syscall(KERN_SYS_sigprocmask, SIG_SETMASK,
			    (uintptr_t)&saved, 0, 0);

	/* Frees what the copy of default attributes holds. */
	if (attributes == NULL)
		(void)pthread_attr_destroy(&copy);

	/* Drops the record of a thread that was not created. */
	if (error != 0) {
		free(record);

		/* Reports why no thread was created. */
		return error;
	}

	/* Succeeded: the thread owns the record now. */
	return 0;
}

/*
 * Forgets the service in the child after fork.
 *
 * Only the calling thread survives fork, so the worker is gone.  The child
 * does not inherit timers, message queue registrations or asynchronous I/O
 * notifications (XSH fork), so every source forgets its own state.  The
 * source table stays: a source registered again in the child starts a new
 * worker.
 */
void
__libc_sigev_fork_child(
	void)
{
	uint32_t count;
	uint32_t index;
	void (*fork_child)(void);

	/* Puts the reserved signal back as it was before the service. */
	if (sigev_service_ready != 0) {
		(void)sigev_syscall(KERN_SYS_sigaction, LIBC_SIGEV_SIGNAL,
				    (uintptr_t)&sigev_previous_action, 0, 0);
	}

	/* Lets every source forget what it recorded. */
	count = __atomic_load_n(&sigev_source_count, __ATOMIC_RELAXED);
	for (index = 0;
	     index < count;
	     index++) {
		fork_child = sigev_sources[index]->fork_child;
		if (fork_child != NULL)
			fork_child();
	}

	/* Forgets the worker, and the lock another thread may have held. */
	__atomic_store_n(&sigev_wake_generation, 0, __ATOMIC_RELAXED);
	sigev_service_ready = 0;
	sigev_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}

/* Makes a raw system call and reports a failure through errno. */
static intptr_t
sigev_syscall(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d)
{
	intptr_t result;

	/* Enters the kernel without the cancellation machinery. */
	result = __syscall6(number, a, b, c, d, 0, 0);

	/* Reports a failure the way the C library does. */
	if (result < 0) {
		errno = (int)-result;

		/* The call failed: errno says why. */
		return -1;
	}

	/* Reports what the kernel returned. */
	return result;
}

/*
 * Installs the handler and starts the worker.
 *
 * The caller holds sigev_lock.  When the worker cannot be created the
 * previous action is put back and the error is reported, so a later
 * registration starts again from the beginning.
 */
static int
sigev_service_start_locked(
	void)
{
	struct sigaction action;
	pthread_attr_t attributes;
	pthread_t worker;
	sigset_t blocked;
	sigset_t saved;
	intptr_t installed;
	int error;

	/* Fills in the handler's action. */
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = sigev_signal_handler;
	action.sa_flags = SA_SIGINFO | SA_RESTART;
	action.sa_restorer = (uint64_t)(uintptr_t)__signal_restorer;

	/* Installs the handler and keeps the action it replaces. */
	installed = sigev_syscall(KERN_SYS_sigaction, LIBC_SIGEV_SIGNAL,
				  (uintptr_t)&action,
				  (uintptr_t)&sigev_previous_action, 0);
	if (installed < 0) {
		error = errno;

		/* Reports why the handler could not be installed. */
		return error;
	}

	/* Prepares the worker's attributes. */
	(void)pthread_attr_init(&attributes);
	(void)pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);

	/*
	 * The worker is a thread of the library, not of the program.  It must
	 * start with every signal blocked, or a process-directed signal that
	 * the program's threads block (to sigwait for it, say) is delivered to
	 * the worker instead and takes its default action there.  The worker
	 * unblocks only the reserved signal.  Raw sigprocmask(), because the
	 * public helpers reject the reserved signal above SIGRTMAX.
	 */
	blocked = ~(sigset_t)0;
	(void)sigev_syscall(KERN_SYS_sigprocmask, SIG_BLOCK,
			    (uintptr_t)&blocked, (uintptr_t)&saved, 0);

	/* Creates the worker with every signal blocked. */
	error = pthread_create(&worker, &attributes, sigev_worker, NULL);

	/* Gives the calling thread back its own mask. */
	(void)sigev_syscall(KERN_SYS_sigprocmask, SIG_SETMASK,
			    (uintptr_t)&saved, 0, 0);
	(void)pthread_attr_destroy(&attributes);

	/* Puts the old action back when there is no worker to serve it. */
	if (error != 0) {
		(void)sigev_syscall(KERN_SYS_sigaction, LIBC_SIGEV_SIGNAL,
				    (uintptr_t)&sigev_previous_action, 0, 0);

		/* Reports why the worker could not be created. */
		return error;
	}

	/* Records that the worker runs. */
	sigev_service_ready = 1;

	/* Succeeded: the handler is installed and the worker runs. */
	return 0;
}

/*
 * The handler of the reserved signal.
 *
 * It runs in signal context, so it takes no lock and uses neither malloc()
 * nor errno.  The first source that owns the event's si_code and accepts it
 * has recorded it; an event that no source accepts is a stale or foreign
 * one and is dropped.
 */
static void
sigev_signal_handler(
	int signo,
	siginfo_t *information,
	void *context)
{
	uint32_t count;
	uint32_t index;
	int marked;

	/* The context of the interrupted thread is not needed. */
	(void)context;

	/* Ignores a signal that is not the reserved one. */
	if (signo != LIBC_SIGEV_SIGNAL)
		return;

	/* Ignores a signal that carries no detail to match. */
	if (information == NULL)
		return;

	/* Asks each source whose code matches whether the event is its own. */
	count = __atomic_load_n(&sigev_source_count, __ATOMIC_ACQUIRE);
	for (index = 0;
	     index < count;
	     index++) {
		if (sigev_sources[index]->code != information->si_code)
			continue;

		/* Asks the source whether the event is its own. */
		marked = sigev_sources[index]->mark(information);
		if (marked != 0)
			continue;

		/*
		 * usync wake is a raw system call and therefore does not run
		 * cancellation or errno machinery in signal context.  The
		 * generation comparison in the worker makes this safe even
		 * when the wake runs just before the worker sleeps.
		 */
		(void)__atomic_add_fetch(&sigev_wake_generation, 1,
					 __ATOMIC_RELEASE);
		(void)__syscall6(KERN_SYS_usync,
				 (uintptr_t)&sigev_wake_generation,
				 KERN_USYNC_WAKE, 0, 0, UINT32_MAX,
				 KERN_USYNC_PRIVATE);

		/* One source owns the event; the others are not asked. */
		return;
	}
}

/*
 * The worker thread: runs every source's dispatch function and sleeps until
 * the handler wakes it.
 */
static void *
sigev_worker(
	void *argument)
{
	uint32_t observed;
	uint32_t count;
	uint32_t index;
	uint32_t generation;
	sigset_t signal_set;

	/* The worker takes no argument. */
	(void)argument;

	/*
	 * At least the worker must always be able to receive the reserved
	 * signal, even when the thread that registered the first source had it
	 * blocked.  Build the private bit directly because the public sigset
	 * helpers intentionally reject every signal above SIGRTMAX.
	 */
	signal_set = (sigset_t)1ULL << (LIBC_SIGEV_SIGNAL - 1U);
	(void)sigev_syscall(KERN_SYS_sigprocmask, SIG_UNBLOCK,
			    (uintptr_t)&signal_set, 0, 0);

	/* The worker does not keep a process alive whose program has ended. */
	__pthread_leave_program();

	/* Serves the sources until the process ends. */
	for (;;) {
		observed = __atomic_load_n(&sigev_wake_generation,
					   __ATOMIC_ACQUIRE);

		/* Lets each source run what its handler recorded. */
		count = __atomic_load_n(&sigev_source_count, __ATOMIC_ACQUIRE);
		for (index = 0;
		     index < count;
		     index++) {
			sigev_sources[index]->dispatch();
		}

		/* Sleeps unless a wake arrived while the sources ran. */
		generation = __atomic_load_n(&sigev_wake_generation,
					     __ATOMIC_ACQUIRE);
		if (generation == observed) {
			(void)__syscall6(KERN_SYS_usync,
					 (uintptr_t)&sigev_wake_generation,
					 KERN_USYNC_WAIT, observed, 0, 0,
					 KERN_USYNC_PRIVATE);
		}
	}

	/* Not reached: the worker serves until the process ends. */
	return NULL;
}

/* Starts a notification thread: calls the program's function and ends. */
static void *
sigev_thread_start(
	void *argument)
{
	struct sigev_thread_record *record;
	void (*function)(union sigval);
	union sigval value;

	/* Takes the function and its argument out of the record. */
	record = argument;
	function = record->function;
	value = record->value;

	/* Frees the record before the function, which may never return. */
	free(record);

	/* Runs the program's notification function. */
	function(value);

	/* Ends the thread; nobody joins a detached thread. */
	return NULL;
}
