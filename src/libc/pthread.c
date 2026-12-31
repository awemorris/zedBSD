/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library pthread support.
 */

#include "syscall.h"
#include "src/libc/heap.h"
#include "src/libc/pthread-robust.h"
#include <uapi/syscall.h>
#include <uapi/usync.h>
#include <uapi/thread.h>
#include <rtld-abi.h>
#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/umtx.h>
#include <time.h>
#include <threads.h>

#define THREAD_STACK_SIZE (1024U * 1024U)
#define KEY_MAX ((unsigned)PTHREAD_KEYS_MAX)
#define DESTRUCTOR_ITERATIONS 4U
#define ATFORK_MAX 16U
/* The bytes of a thread's name with its NUL, as the BSD and GNU libraries keep it. */
#define THREAD_NAME_MAX 16U
/* How long pthread_join() waits before it asks again when the kernel is short of memory. */
#define JOIN_RETRY_NS 10000000L

struct atfork_handler {
	void (*prepare)(void);
	void (*parent)(void);
	void (*child)(void);
};

/*
 * The source of the tickets of the private conditions, one for the whole
 * process.  The number is alone on its cache line, as every signal of a
 * private condition takes from it.
 */
struct cond_tickets {
	_Alignas(64) volatile uint32_t last;
};

struct pthread_tcb {
	pthread_t tid;
	void *stack;
	size_t stack_size;
	void *usable_stack;
	size_t usable_stack_size;
	size_t guard_size;
	struct sched_param schedparam;
	void *(*start)(void *);
	void *argument;
	const void *keys[KEY_MAX];
	struct __pthread_cleanup *cleanup;
	int cancel_state;
	int cancel_type;
	int error;
	const void *locale_value;
	uint32_t multibyte_state[8];
	fenv_t start_environment;
#ifndef __ZED_FENV_HARDWARE
	fenv_t floating_environment;
#endif
	char ptsname_buffer[32];
	/*
	 * The name pthread_setname_np gave the thread, empty when it has none.
	 * Written and read under the registry lock, which keeps the control
	 * block from being freed meanwhile.
	 */
	char name[THREAD_NAME_MAX];
	/*
	 * Who frees the thread: its joiner, or the reaper once detached is set.
	 * Only the call that sets detached queues the thread, and from then on the
	 * block is the reaper's.  The thread itself sets ended as the last thing
	 * it does here, and the reaper takes only threads that have.
	 */
	unsigned detached;
	unsigned ended;
	unsigned owns_stack;
	struct pthread_tcb *next;
	struct pthread_tcb *detached_next;
	struct __rtld_tcb *runtime_tcb;
	/*
	 * The list of robust mutexes this thread holds, which the kernel walks
	 * when the thread ends.  It is registered with the kernel by the first
	 * robust lock, and robust_registered says whether that has happened.
	 */
	struct kern_robust_head robust_head;
	unsigned robust_registered;
	/*
	 * The thread's C++ thread-local objects whose destructors are still to
	 * run, the newest first.  Only the thread itself touches the list.
	 */
	struct cxa_thread_entry *thread_objects;
};

static struct pthread_tcb main_tcb;
static struct pthread_tcb *tcb_list;

/*
 * Fast paths for a process with one thread.  Finding the calling thread's
 * control block is a system call (the thread pointer is read back from the
 * kernel), and stdio, the cancellation points in read() and write() and
 * pthread_setcancelstate() all ask for it.  Until a second thread is created
 * the answer is main_tcb, and until pthread_cancel() is called no thread can
 * have a cancellation pending.
 */
static volatile uint32_t main_attached;
static volatile uint32_t threads_created;
static volatile uint32_t cancel_requested;
static void (*key_destructor[KEY_MAX])(void *);

/*
 * The last ticket handed to a private condition of the process.  It only
 * advances, by atomic increments, from the start of the process to its end; a
 * child of fork goes on from its parent's number.
 */
static struct cond_tickets cond_tickets;

static volatile uint32_t key_lock;
static volatile uint32_t registry_lock;
static volatile uint32_t heap_lock;
static volatile uint32_t environment_lock;
static volatile uint32_t detached_lock;
static volatile uint32_t detached_generation;
static struct pthread_tcb *detached_head;
static pthread_t detached_reaper_tid;
static unsigned detached_reaper_started;
static volatile uint32_t atfork_lock;
static struct atfork_handler atfork_handlers[ATFORK_MAX];
static unsigned atfork_count;
static unsigned atfork_active_count;

/* Whether the fork in progress took the environment and heap locks; atfork_lock guards it. */
static unsigned atfork_heap_held;

/*
 * The lock over the state of system() in stdlib-extra.c, and the function
 * that puts that state right in the child of a fork.
 *
 * fork() holds the lock across the copy, so the child never gets a change
 * that was half made.  The pointer is NULL until the first system(), which
 * sets it under the lock; a program without system() does not link it.
 */
static volatile uint32_t system_lock;
void (*__libc_system_fork_child)(void);

extern void __stdio_fork_child(void) __attribute__((weak));

void __account_fork_lock(void);
void __account_fork_unlock(void);
void __utmpx_fork_lock(void);
void __utmpx_fork_unlock(void);
void __syslog_fork_lock(void);
void __syslog_fork_unlock(void);

/*
 * Defaults for the fork hooks of the objects that own a lock or a state of
 * their own.  A static program that does not use such an object does not
 * link it, and then there is nothing to hold.  An object that is linked
 * replaces the default with its own function.
 */
__attribute__((weak)) void
__account_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__account_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__utmpx_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__utmpx_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__syslog_fork_lock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

__attribute__((weak)) void
__syslog_fork_unlock(
	void)
{
	/* Does nothing: the object that owns the state is not linked. */
}

/*
 * Optional thread-exit cleanup for the dynamic account lookup buffers.
 *
 * Weak so that a static program that does not use account.c does not pull it
 * in; when linked, pthread_exit() invokes it after all destructors have run.
 */
extern void __account_thread_exit(void) __attribute__((weak));
extern volatile uint32_t __libc_program_threads __attribute__((visibility("hidden")));

#if defined(KERN_DYNAMIC_LIBC)
#define RTLD_CALL(name) (__rtld_exports.name)
#else
#define RTLD_CALL(name) (__rtld_##name)
#endif

struct c11_start_context {
	thrd_start_t function;
	void *argument;
};

static void word_lock(volatile uint32_t *word);
static int usync_wait_word(volatile uint32_t *a, uint32_t v, const struct timespec *t);
static int usync_wait_word_flags(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared);
static int usync_wait_word_flags_cancelable(volatile uint32_t *address, uint32_t value, const struct timespec *timeout, int pshared, int cancelable, unsigned timeout_flags);
static intptr_t call(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
static void word_unlock(volatile uint32_t *word);
static void usync_wake_word(volatile uint32_t *a, unsigned n);
static void usync_wake_word_flags(volatile uint32_t *address, unsigned count, int pshared);
static struct pthread_tcb *self_tcb(void);
static void ensure_main(void);
static void registry_add_locked(struct pthread_tcb *tcb);
static void run_destructors(struct pthread_tcb *tcb);
void __pthread_run_thread_objects(void);
static int leave_program(void);
static void detached_enqueue(struct pthread_tcb *tcb);
static struct pthread_tcb *registry_find(pthread_t tid);
static struct pthread_tcb *registry_remove(pthread_t tid);
static struct pthread_tcb *registry_find_locked(pthread_t tid);
static int ensure_detached_reaper(void);
static int usync_wait_word_absolute(volatile uint32_t *address, uint32_t value, const struct timespec *absolute, int pshared, int cancelable, clockid_t clock);
static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *absolute, clockid_t clock);
static int mutex_is_robust(const pthread_mutex_t *m);
static uint32_t cond_ticket(void);

/*
 * The top bit of a condition's sequence: a thread may be waiting on it.
 *
 * While the mark is clear nobody waits.  While it is set, the low 31 bits
 * change at every signal.  A private condition holds a ticket there, new among
 * all the conditions of the process, so that a waiter which remembers one
 * cannot match the next condition at the same address.  A shared condition
 * counts signals and broadcasts instead: a ticket of one process could match
 * one of another.
 */
#define COND_WAITERS 0x80000000U

/*
 * How many times a lock that is held is looked at again, with a pause in
 * between, before the thread sleeps on it (adaptive spinning): a holder
 * running on another CPU often lets go within that time, and the sleep and
 * wakeup through the kernel are saved.  LIBC_LOCK_SPIN in the environment
 * sets it at startup; 0 sleeps at once.
 */
#define LOCK_SPIN_DEFAULT 100U
unsigned __libc_lock_spin = LOCK_SPIN_DEFAULT;
static void lock_spin(volatile uint32_t *word);

/* The top bit of a read-write lock's sequence: a thread may be waiting. */
#define RWLOCK_WAITERS 0x80000000U

/*
 * The parts of a barrier's pshared word: the attribute it was made with, the
 * mark of a destroy that waits, and above them the number of threads inside
 * pthread_barrier_wait, one BARRIER_INSIDE for each.  A destroy returns only
 * once that number is zero, so the memory is alive for as long as a thread
 * counts itself inside.
 */
#define BARRIER_SHARED 1U
#define BARRIER_DESTROYING 2U
#define BARRIER_INSIDE 4U

/*
 * The bits of a spinlock word: bit 0 records whether the lock is held, and
 * bit 31 records that the lock is process-shared.  A zero-initialized word
 * represents an unlocked process-private spinlock.
 */
#define SPIN_LOCKED 1U
#define SPIN_SHARED 0x80000000U

static int cancel_pending(void);
static void rwlock_guard_lock(pthread_rwlock_t *lock);
static void rwlock_guard_unlock(pthread_rwlock_t *lock);
static void barrier_guard_lock(pthread_barrier_t *barrier, int pshared);
static void barrier_guard_unlock(pthread_barrier_t *barrier, int pshared);
static void barrier_leave(pthread_barrier_t *barrier, int pshared);
static int c11_result(int error);
static void *detached_reaper(void *argument);
static void thread_trampoline(void);
static void *c11_start(void *argument);

/*
 * Implements the libc heap lock operation.
 */
void
__libc_heap_lock(
	void)
{
	word_lock(&heap_lock);
}

/*
 * Implements the libc heap unlock operation.
 */
void
__libc_heap_unlock(
	void)
{
	word_unlock(&heap_lock);
}

/*
 * Implements the libc environment lock operation.
 */
void
__libc_environment_lock(
	void)
{
	word_lock(&environment_lock);
}

/*
 * Implements the libc environment unlock operation.
 */
void
__libc_environment_unlock(
	void)
{
	word_unlock(&environment_lock);
}

/*
 * Takes the lock over the state of system().
 */
void
__libc_system_lock(
	void)
{
	word_lock(&system_lock);
}

/*
 * Releases the lock over the state of system().
 */
void
__libc_system_unlock(
	void)
{
	word_unlock(&system_lock);
}

/*
 * Implements the stdio thread token operation.
 */
uintptr_t
__stdio_thread_token(
	void)
{
	struct pthread_tcb *tcb;

	tcb = self_tcb();

	/* Returns the computed result. */
	return (uintptr_t)(tcb != NULL ? tcb : &main_tcb);
}

/*
 * Implements the stdio lock wait operation.
 */
void
__stdio_lock_wait(
	volatile uint32_t *word)
{
	(void)usync_wait_word(word, 2U, NULL);
}

/*
 * Implements the stdio lock wake operation.
 */
void
__stdio_lock_wake(
	volatile uint32_t *word)
{
	usync_wake_word(word, 1U);
}

/*
 * Implements the pthread cancel enabled operation.
 */
int
__pthread_cancel_enabled(
	void)
{
	struct pthread_tcb *tcb;

	ensure_main();
	tcb = self_tcb();

	/* Returns the computed result. */
	return tcb != NULL && tcb->cancel_state == PTHREAD_CANCEL_ENABLE;
}

/*
 * Reports whether a wait for a child may end on a cancellation: another thread
 * may exist to cancel the caller, and the caller has cancellation enabled.
 *
 * Unlike __pthread_cancel_enabled() it registers no thread, since waitpid() may
 * be called from a signal handler and in a program of one thread.
 */
int
__pthread_wait_cancelable(
	void)
{
	struct pthread_tcb *tcb;
	uint32_t created;

	/* Before the first pthread_create() no other thread can cancel the caller. */
	created = __atomic_load_n(&threads_created, __ATOMIC_ACQUIRE);
	if (created == 0U)
		return 0;

	/* A thread the library does not know cannot be cancelled. */
	tcb = self_tcb();
	if (tcb == NULL)
		return 0;

	/* A caller which disabled cancellation must not see the wait end for it. */
	if (tcb->cancel_state != PTHREAD_CANCEL_ENABLE)
		return 0;

	/* Succeeded: the wait may end on a cancellation. */
	return 1;
}

/*
 * Finds the calling thread's robust list head, registering it first.
 *
 * The kernel walks the list when the thread ends, so the head must be
 * registered before the first robust mutex is linked into it.  Returns NULL
 * when the kernel cannot take the registration.
 */
struct kern_robust_head *
__pthread_robust_head(
	void)
{
	struct pthread_tcb *tcb;
	intptr_t result;

	/* Finds the calling thread's control block. */
	ensure_main();
	tcb = self_tcb();

	/* Hands out the head of a thread that is already registered. */
	if (tcb->robust_registered != 0U)
		return &tcb->robust_head;

	/*
	 * Tells the kernel where the head is.  A mutex's entry is its owner
	 * field, and the lock word is the field in front of it.
	 */
	tcb->robust_head.first = 0U;
	tcb->robust_head.pending = 0U;
	tcb->robust_head.lock_offset = (int64_t)offsetof(pthread_mutex_t, locked) -
				       (int64_t)offsetof(pthread_mutex_t, owner);
	result = call(KERN_SYS_thread_self, KERN_THREAD_SELF_SET_ROBUST,
		      (uintptr_t)&tcb->robust_head, 0, 0, 0, 0);
	if (result < 0)
		return NULL;

	/* Remembers the registration, so that it is made only once. */
	tcb->robust_registered = 1U;

	/* Hands out the registered head. */
	return &tcb->robust_head;
}

/*
 * Sleeps on the lock word of a robust mutex.
 *
 * A NULL absolute time sleeps until woken.  The call is not a cancellation
 * point, as pthread_mutex_lock is not.
 */
int
__pthread_robust_wait(
	volatile uint32_t *word,
	uint32_t value,
	const struct timespec *absolute,
	clockid_t clock,
	int pshared)
{
	int error;

	/* Sleeps without a time limit. */
	if (absolute == NULL) {
		error = usync_wait_word_flags(word, value, NULL, pshared);

		/* Reports how the sleep ended. */
		return error;
	}

	/* Sleeps until the absolute time on the clock. */
	error = usync_wait_word_absolute(word, value, absolute, pshared, 0,
					 clock);

	/* Reports how the sleep ended. */
	return error;
}

/* Wakes sleepers of the lock word of a robust mutex. */
void
__pthread_robust_wake(
	volatile uint32_t *word,
	unsigned count,
	int pshared)
{
	usync_wake_word_flags(word, count, pshared);
}

/*
 * Implements the pthread locale exchange operation.
 */
const void *
__pthread_locale_exchange(
	const void *replacement,
	int change)
{
	struct pthread_tcb *tcb;
	const void *previous;

	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb availability. */
	if (tcb == NULL)
		return NULL;
	previous = tcb->locale_value;

	/* Handles the change condition. */
	if (change)
		tcb->locale_value = replacement;

	/* Returns the computed result. */
	return previous;
}

/*
 * Implements the pthread mbstate operation.
 */
void *
__pthread_mbstate(
	unsigned which)
{
	struct pthread_tcb *tcb;

	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb availability. */
	if (tcb == NULL || which > 3U)
		return NULL;

	/* Returns the computed result. */
	return &tcb->multibyte_state[which * 2U];
}

#ifndef __ZED_FENV_HARDWARE
/*
 * Implements the libc fenv location operation.
 */
fenv_t *
__libc_fenv_location(
	void)
{
#ifdef KERN_DYNAMIC_LIBC
	static _Thread_local fenv_t environment;

	/* Returns the thread-local environment cell. */
	return &environment;
#else
	static fenv_t bootstrap;
	struct pthread_tcb *tcb;

	/* Resolves the caller's thread control block when one exists. */
	tcb = self_tcb();
	if (tcb != NULL)
		return &tcb->floating_environment;

	/* Falls back to the single-thread bootstrap cell. */
	return &bootstrap;
#endif
}
#endif

/*
 * Implements the pthread ptsname buffer operation.
 */
char *
__pthread_ptsname_buffer(
	size_t *size)
{
	struct pthread_tcb *tcb;

	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb availability. */
	if (tcb == NULL)
		return NULL;

	/* Handles the size availability. */
	if (size != NULL)
		*size = sizeof(tcb->ptsname_buffer);
	/* Returns the computed result. */
	return tcb->ptsname_buffer;
}

/*
 * Implements the libc errno location operation.
 */
int *
__libc_errno_location(
	void)
{
#ifdef KERN_DYNAMIC_LIBC
	static _Thread_local int dynamic_errno;

	/* Returns the computed result. */
	return &dynamic_errno;
#else
	static int bootstrap_errno;
	struct pthread_tcb *tcb = self_tcb();

	/* Returns the computed result. */
	return tcb != NULL ? &tcb->error : &bootstrap_errno;
#endif
}

/*
 * Implements the pthread initialize main operation.
 */
void
__pthread_initialize_main(
	void)
{
	ensure_main();
}

/*
 * Implements the pthread create operation.
 */
int
pthread_create(
	pthread_t *result,
	const pthread_attr_t *attributes,
	void *(*start)(void *),
	void *argument)
{
	struct pthread_tcb *tcb;
	void *stack;
	void *usable_stack;
	uintptr_t initial_stack;
	size_t size = attributes != NULL && attributes->stacksize != 0
			  ? attributes->stacksize
			  : THREAD_STACK_SIZE;
	size_t guard = attributes != NULL ? attributes->guardsize : 4096U;
	size_t mapping_size;
	int owns_stack;
	int detached;
	int error;

	/* Handles the result availability. */
	if (result == NULL || start == NULL || size < PTHREAD_STACK_MIN)
		return EINVAL;
	ensure_main();

	/* A detached thread needs the reaper, without which it is not created. */
	detached = 0;
	if (attributes != NULL && attributes->detachstate == PTHREAD_CREATE_DETACHED) {
		detached = 1;
		error = ensure_detached_reaper();
		if (error != 0)
			return error;
	}

	/* Handles the attributes availability. */
	if (attributes != NULL && attributes->stackset) {
		stack = usable_stack = attributes->stackaddr;
		mapping_size = size;
		owns_stack = 0;

		/* Handles the stack availability. */
		if (stack == NULL)
			return EINVAL;
	} else {
		guard = (guard + 4095U) & ~(size_t)4095U;

		/* Handles the guard condition. */
		if (guard > SIZE_MAX - size)
			return EAGAIN;
		mapping_size = guard + size;
		stack = mmap(NULL, mapping_size, PROT_READ | PROT_WRITE,
			     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

		/* Handles an operation failure. */
		if (stack == MAP_FAILED)
			return EAGAIN;

		/* Handles a failed mprotect operation. */
		if (guard != 0 && mprotect(stack, guard, PROT_NONE) != 0) {
			(void)munmap(stack, mapping_size);

			/* Returns the computed result. */
			return EAGAIN;
		}
		usable_stack = (unsigned char *)stack + guard;
		owns_stack = 1;
	}
	tcb = malloc(sizeof(*tcb));

	/* Handles the tcb availability. */
	if (tcb == NULL) {
		/* Handles the owns stack condition. */
		if (owns_stack)
			(void)munmap(stack, mapping_size);

		/* Returns the computed result. */
		return EAGAIN;
	}
	memset(tcb, 0, sizeof(*tcb));
	tcb->stack = stack;
	tcb->stack_size = mapping_size;
	tcb->usable_stack = usable_stack;
	tcb->usable_stack_size = size;
	tcb->guard_size = guard;
	if (attributes != NULL)
		tcb->schedparam = attributes->schedparam;
	tcb->owns_stack = (unsigned)owns_stack;
	tcb->detached = (unsigned)detached;
	tcb->start = start;
	tcb->argument = argument;

	/* Handles a failed RTLD CALL operation. */
	if (RTLD_CALL(thread_alloc)(tcb, &tcb->runtime_tcb) != 0) {
		free(tcb);

		/* Handles the owns stack condition. */
		if (owns_stack)
			(void)munmap(stack, mapping_size);

		/* Returns the computed result. */
		return EAGAIN;
	}
	/* The kernel enters the trampoline directly, without pushing a C return address. */
	initial_stack = (uintptr_t)usable_stack + size;
#if defined(__x86_64__)
	/* AMD64 C entry requires the caller's aligned stack plus one return-address slot. */
	initial_stack &= ~(uintptr_t)15U;
	initial_stack -= sizeof(uintptr_t);
	*(uintptr_t *)initial_stack = 0U;
#elif defined(__powerpc__) && !defined(__powerpc64__)
	/*
	 * The 32-bit PowerPC ELF ABI: a function saves its return address in
	 * its caller's frame, 4 bytes above the stack pointer it was entered
	 * with, so the entry stack is a 16-byte frame whose back chain is 0.
	 */
	initial_stack &= ~(uintptr_t)15U;
	initial_stack -= 16U;
	*(uintptr_t *)initial_stack = 0U;
#elif defined(__powerpc64__)
	/*
	 * The 64-bit PowerPC ELFv2 ABI: a function saves its return address
	 * and its condition register in its caller's frame, so the entry
	 * stack is a 32-byte minimum frame whose back chain is 0.
	 */
	initial_stack &= ~(uintptr_t)15U;
	initial_stack -= 32U;
	*(uintptr_t *)initial_stack = 0U;
#endif

	/* From here on the calling thread is no longer the only one. */
	__atomic_store_n(&threads_created, 1U, __ATOMIC_SEQ_CST);
	(void)__atomic_add_fetch(&__libc_program_threads, 1U, __ATOMIC_ACQ_REL);

	/* Captures the creator's floating-point environment before starting the thread. */
	(void)fegetenv(&tcb->start_environment);

	/*
	 * Starts the trampoline with its architecture's ordinary function-entry
	 * stack.  The lock keeps the thread, which may run at once, and everyone
	 * it tells its number from looking for it before it is registered.  A
	 * joinable thread may be detached and freed as soon as the lock is given
	 * back.
	 */
	word_lock(&registry_lock);

	error =
	    (int)call(KERN_SYS_thread_create, (uintptr_t)thread_trampoline,
		      initial_stack, 0,
		      (uintptr_t)tcb->runtime_tcb, 0, (uintptr_t)&tcb->tid);
	if (error < 0) {
		error = errno;
	} else {
		registry_add_locked(tcb);
		*result = tcb->tid;
	}

	word_unlock(&registry_lock);

	/*
	 * Undoes the creation the kernel refused.  A kernel out of memory
	 * for the thread is the lack of resources that pthread_create()
	 * reports as EAGAIN.
	 */
	if (error != 0) {
		if (error == ENOMEM)
			error = EAGAIN;
		RTLD_CALL(thread_free)(tcb->runtime_tcb);
		free(tcb);

		/* Handles the owns stack condition. */
		if (owns_stack)
			(void)munmap(stack, mapping_size);
		if (leave_program())
			exit(0);

		/* Returns the computed result. */
		return error;
	}

	/* A thread created detached is the creator's until it is queued here. */
	if (detached)
		detached_enqueue(tcb);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread exit operation.
 */
void
pthread_exit(
	void *value)
{
	struct __pthread_cleanup *cleanup;
	struct pthread_tcb *tcb;
	sigset_t blocked;
	sigset_t saved;

	/* Continue while the operation condition remains true. */
	tcb = self_tcb();
	while (tcb != NULL && tcb->cleanup != NULL) {
		cleanup = tcb->cleanup;
		tcb->cleanup = cleanup->previous;
		cleanup->routine(cleanup->argument);
	}
	run_destructors(tcb);

	/*
	 * Blocks every signal until the thread is gone.  A handler that called
	 * pthread_exit() after the thread has left the count would leave it again
	 * in the place of a thread that still runs.
	 */
	blocked = ~(sigset_t)0;
	(void)__syscall6(KERN_SYS_sigprocmask, SIG_BLOCK, (uintptr_t)&blocked, (uintptr_t)&saved, 0, 0, 0);

	/* The program's last thread ends the process instead, with its own signals again. */
	if (leave_program()) {
		(void)__syscall6(KERN_SYS_sigprocmask, SIG_SETMASK, (uintptr_t)&saved, 0, 0, 0, 0);
		exit(0);
	}

	/* Releases any thread-local account lookup buffers before returning heap caches. */
	if (__account_thread_exit != NULL)
		__account_thread_exit();

	/* Gives the thread's cached small heap blocks back before it goes. */
	__libc_heap_thread_exit();

	/*
	 * Tells the reaper that a detached thread is about to end.  A detach that
	 * is not seen here queues the thread after ended is set, and wakes the
	 * reaper itself.  The block stays until the kernel has ended the thread.
	 */
	if (tcb != NULL) {
		__atomic_store_n(&tcb->ended, 1U, __ATOMIC_SEQ_CST);
		if (__atomic_load_n(&tcb->detached, __ATOMIC_SEQ_CST) != 0U) {
			__atomic_add_fetch(&detached_generation, 1, __ATOMIC_RELEASE);
			usync_wake_word(&detached_generation, 1);
		}
	}

	/* Ends the thread. */
	(void)__syscall6(KERN_SYS_thread_exit, (uintptr_t)value, 0, 0, 0, 0,
			 0);

	/* Continue until the operation reaches a terminal state. */
	for (;;)
		;
}

/*
 * Takes a thread out of the program's threads: the calling one as it ends or
 * begins to serve the library, or one that could not be created.
 *
 * Reports 0 while the program has another thread.  Reports 1 for the last one,
 * whose caller ends the process with exit(0).  That one stays counted: a thread
 * that an atexit() function starts is then not the last, and an atexit()
 * function that calls pthread_exit() goes on with what exit() has left.
 */
static int
leave_program(
	void)
{
	uint32_t count;
	int taken;

	/* Tries again when another thread has changed the count meanwhile. */
	count = __atomic_load_n(&__libc_program_threads, __ATOMIC_ACQUIRE);
	do {
		if (count == 1U)
			return 1;
		taken = __atomic_compare_exchange_n(&__libc_program_threads, &count, count - 1U, 0,
						    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	} while (!taken);

	/* Another thread of the program is left. */
	return 0;
}

/*
 * Implements the pthread join operation.
 */
int
pthread_join(
	pthread_t thread,
	void **value)
{
	struct pthread_tcb *tcb;
	struct pthread_tcb *self;
	struct timespec pause;
	intptr_t result;

	pause.tv_sec = 0;
	pause.tv_nsec = JOIN_RETRY_NS;
	pthread_testcancel();
	tcb = registry_find(thread);

	/* Handles the tcb availability. */
	if (tcb != NULL && tcb->detached)
		return EINVAL;
	self = self_tcb();
	for (;;) {
		result = call(KERN_SYS_thread_join, thread, (uintptr_t)value,
			      self != NULL && self->cancel_state ==
						  PTHREAD_CANCEL_ENABLE
				  ? KERN_THREAD_JOIN_CANCELABLE
				  : 0,
			      0, 0, 0);

		/* The thread is joined, or there is none to join. */
		if (result >= 0)
			break;
		if (errno != EINTR && errno != ENOMEM)
			return errno;

		/*
		 * Without memory to write the value into, the thread is not
		 * joined and may still run.  A caller knows of no such failure and
		 * would free what the thread uses, so the call is made again after
		 * a moment.
		 */
		if (errno == ENOMEM)
			(void)nanosleep(&pause, NULL);
		pthread_testcancel();
	}

	/* Takes the joined thread out of the table. */
	tcb = registry_remove(thread);

	/* Handles the tcb availability. */
	if (tcb != NULL && tcb != &main_tcb) {
		RTLD_CALL(thread_free)(tcb->runtime_tcb);

		/* Handles the tcb condition. */
		if (tcb->owns_stack)
			(void)munmap(tcb->stack, tcb->stack_size);
		free(tcb);
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread detach operation.
 */
int
pthread_detach(
	pthread_t thread)
{
	struct pthread_tcb *tcb;
	int error;

	ensure_main();
	tcb = registry_find(thread);

	/* Handles the tcb availability. */
	if (tcb == NULL || tcb == &main_tcb)
		return ESRCH;
	word_lock(&registry_lock);

	/* Handles the tcb condition. */
	if (tcb->detached) {
		word_unlock(&registry_lock);

		/* Returns the computed result. */
		return EINVAL;
	}
	word_unlock(&registry_lock);
	error = ensure_detached_reaper();

	/* Handles an operation failure. */
	if (error != 0)
		return error;
	word_lock(&registry_lock);

	/* Handles the tcb condition. */
	if (tcb->detached) {
		word_unlock(&registry_lock);

		/* Returns the computed result. */
		return EINVAL;
	}
	__atomic_store_n(&tcb->detached, 1U, __ATOMIC_SEQ_CST);
	word_unlock(&registry_lock);

	/*
	 * Queues the thread, whether it still runs or has ended: the reaper frees
	 * the control block after its end, and nothing may touch it from here on.
	 */
	detached_enqueue(tcb);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread atfork operation.
 */
int
pthread_atfork(
	void (*prepare)(void),
	void (*parent)(void),
	void (*child)(void))
{
	/* Handles the prepare availability. */
	if (prepare == NULL && parent == NULL && child == NULL)
		return 0;
	word_lock(&atfork_lock);

	/* Handles the atfork count condition. */
	if (atfork_count == ATFORK_MAX) {
		word_unlock(&atfork_lock);

		/* Returns the computed result. */
		return ENOMEM;
	}
	atfork_handlers[atfork_count].prepare = prepare;
	atfork_handlers[atfork_count].parent = parent;
	atfork_handlers[atfork_count].child = child;
	atfork_count++;
	word_unlock(&atfork_lock);

	/* Reports successful completion. */
	return 0;
}

unsigned __libc_threads_created(void);

/*
 * Reports whether the process has ever created a second thread.
 *
 * Fork hooks consult this once during fork prepare, after user atfork
 * prepare handlers have run, so a single-threaded process that forks from
 * a signal handler does not deadlock on a lock its own interrupted frame
 * already holds.
 */
unsigned
__libc_threads_created(
	void)
{
	unsigned created;

	/* Reads the monotonic flag set before any secondary thread is started. */
	created = __atomic_load_n(&threads_created, __ATOMIC_ACQUIRE);

	/* Reports 0 if no secondary thread was ever created, non-zero otherwise. */
	return created;
}

/*
 * Implements the pthread fork prepare operation.
 */
void
__pthread_fork_prepare(
	void)
{
	unsigned index;

	ensure_main();
	word_lock(&atfork_lock);

	/* Process each remaining element. */
	atfork_active_count = atfork_count;
	for (index = atfork_active_count; index != 0; index--) {
		/* Handles the prepare availability. */
		if (atfork_handlers[index - 1U].prepare != NULL)
			atfork_handlers[index - 1U].prepare();
	}

	/*
	 * Takes the loader's lock only after the handlers above: one of them may
	 * wait for a mutex whose holder calls into the loader, as a thread that
	 * registers a thread-local destructor does.
	 */
	RTLD_CALL(fork_prepare)();

	/* Keeps system() from changing its signals until the process is copied. */
	word_lock(&system_lock);

	/*
	 * Holds the environment and heap locks across fork() so the child
	 * inherits consistent tables and allocator state.  setenv and putenv
	 * allocate outside environment_lock, so neither lock nests inside
	 * the other; environment_lock still precedes heap_lock here to match
	 * the reverse unlock order below.  Only leaf libc spin-lock hooks
	 * (__stdlib_fork_prepare() and __libc_atomic_fork_prepare()) run after
	 * heap_lock is taken.
	 *
	 * A process that never created a thread takes neither: nothing changes
	 * the tables meanwhile, and a signal handler that forks may have
	 * interrupted malloc() or setenv() in this thread, whose lock would
	 * never be released.  The handlers above may create the first thread, so
	 * this looks only after them.
	 */
	atfork_heap_held = __atomic_load_n(&threads_created, __ATOMIC_ACQUIRE);
	if (atfork_heap_held != 0) {
		__account_fork_lock();
		__utmpx_fork_lock();
		__syslog_fork_lock();
		word_lock(&environment_lock);
		word_lock(&heap_lock);
	}
}

/*
 * Implements the pthread fork parent operation.
 */
void
__pthread_fork_parent(
	void)
{
	unsigned index;

	/* Releases internal locks in reverse acquisition order (also on failed fork). */
	if (atfork_heap_held != 0) {
		word_unlock(&heap_lock);
		word_unlock(&environment_lock);
		__syslog_fork_unlock();
		__utmpx_fork_unlock();
		__account_fork_unlock();
	}
	word_unlock(&system_lock);

	/* Gives the loader's lock back before the handlers, as it was taken after them. */
	RTLD_CALL(fork_parent)();

	/* Process each remaining element. */
	for (index = 0; index < atfork_active_count; index++) {
		/* Handles the parent availability. */
		if (atfork_handlers[index].parent != NULL)
			atfork_handlers[index].parent();
	}
	atfork_active_count = 0;
	word_unlock(&atfork_lock);
}

/*
 * Implements the pthread fork child operation.
 */
void
__pthread_fork_child(
	void)
{
	struct pthread_tcb *self;
	unsigned count;
	unsigned index;

	self = self_tcb();
	count = atfork_active_count;

	/*
	 * Only the calling thread exists in the child.  Internal locks (including
	 * heap_lock and environment_lock) and the detached-thread reaper belonged
	 * to threads that were not copied, so they are reset to zero here before
	 * the loader's fork_child hook and before any user atfork child handlers
	 * run.
	 */
	registry_lock = 0;
	heap_lock = 0;
	environment_lock = 0;
	if (atfork_heap_held != 0) {
		__syslog_fork_unlock();
		__utmpx_fork_unlock();
		__account_fork_unlock();
	}
	atfork_heap_held = 0;
	key_lock = 0;
	detached_lock = 0;
	detached_generation = 0;
	detached_head = NULL;
	detached_reaper_started = 0;
	detached_reaper_tid = 0;

	/* Handles the self availability. */
	if (self != NULL) {
		/* The child's thread has its own identity. */
		self->tid = (pthread_t)call(KERN_SYS_thread_self, 0, 0, 0, 0, 0, 0);
		self->next = NULL;
		self->detached_next = NULL;
		self->detached = 0;
		tcb_list = self;
	} else {
		tcb_list = NULL;
	}

	/*
	 * Releases the loader's lock, held for the forking thread under its old
	 * number, before the handlers below run: one that registers a
	 * thread-local destructor or calls dlsym() would wait for it forever.
	 */
	RTLD_CALL(fork_child)();

	/* Forgets the commands of system() the parent runs: this process waits for none. */
	if (__libc_system_fork_child != NULL)
		__libc_system_fork_child();
	system_lock = 0;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		/* Handles the child availability. */
		if (atfork_handlers[index].child != NULL)
			atfork_handlers[index].child();
	}
	atfork_active_count = 0;
	atfork_lock = 0;

	/* Handles the stdio fork child availability. */
	if (__stdio_fork_child != NULL)
		__stdio_fork_child();
}

/*
 * Implements the pthread self operation.
 */
pthread_t
pthread_self(
	void)
{
	pthread_t function_result;

	ensure_main();

	/* Computes the function result. */
	function_result = self_tcb()->tid;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread equal operation.
 */
int
pthread_equal(
	pthread_t left,
	pthread_t right)
{
	/* Returns the computed result. */
	return left == right;
}

/*
 * Names a thread (pthread_setname_np of the BSD and GNU libraries).
 *
 * The name, with its NUL, takes at most THREAD_NAME_MAX bytes; a longer
 * one is refused with ERANGE, as the GNU library refuses it.  A thread that
 * does not exist is ESRCH.  The name is kept by the C library for
 * pthread_getname_np: the kernel keeps no name for a thread.
 */
int
pthread_setname_np(
	pthread_t thread,
	const char *name)
{
	struct pthread_tcb *tcb;
	size_t length;

	/* A name has to be given, and has to fit. */
	if (name == NULL)
		return EINVAL;
	length = strlen(name);
	if (length >= THREAD_NAME_MAX)
		return ERANGE;

	/* The thread's control block holds the name. */
	ensure_main();
	word_lock(&registry_lock);

	tcb = registry_find_locked(thread);
	if (tcb != NULL) {
		memset(tcb->name, 0, sizeof(tcb->name));
		memcpy(tcb->name, name, length);
	}

	word_unlock(&registry_lock);

	/* A thread that is not there has no name to take. */
	if (tcb == NULL)
		return ESRCH;

	/* Succeeded: the thread has the name. */
	return 0;
}

/*
 * Copies a thread's name, empty when it has none (pthread_getname_np of
 * the BSD and GNU libraries).
 *
 * The buffer has to hold the name and its NUL (ERANGE otherwise); a
 * thread that does not exist is ESRCH.
 */
int
pthread_getname_np(
	pthread_t thread,
	char *name,
	size_t size)
{
	struct pthread_tcb *tcb;
	size_t length;
	int error;

	/* A buffer has to be given. */
	if (name == NULL)
		return EINVAL;

	/* Copies the name from the thread's control block. */
	ensure_main();
	error = ESRCH;
	word_lock(&registry_lock);

	tcb = registry_find_locked(thread);
	if (tcb != NULL) {
		length = strnlen(tcb->name, sizeof(tcb->name));
		error = ERANGE;
		if (length < size) {
			memcpy(name, tcb->name, length);
			name[length] = '\0';
			error = 0;
		}
	}

	word_unlock(&registry_lock);

	/* Reports why the name could not be given. */
	if (error != 0)
		return error;

	/* Succeeded: the name is in the buffer. */
	return 0;
}

/*
 * Gives the CPU-time clock of a thread of the calling process
 * (pthread_getcpuclockid of POSIX).
 *
 * The clock's number carries the thread's, so nothing is kept here; the
 * kernel says whether the thread is still there.  errno is left as it was.
 */
int
pthread_getcpuclockid(
	pthread_t thread,
	clockid_t *clock_id)
{
	clockid_t id;
	int saved;
	int result;

	/* Asks the kernel whether the thread's clock exists. */
	id = KERN_CLOCK_THREAD_CPUTIME | (clockid_t)thread;
	saved = errno;
	result = clock_getres(id, NULL);
	errno = saved;
	if (result != 0)
		return ESRCH;

	/* Succeeded: the clock of the thread. */
	*clock_id = id;
	return 0;
}

/*
 * Fills a thread attributes structure with the attributes of an existing
 * thread (GNU pthread_getattr_np).
 */
int
pthread_getattr_np(
	pthread_t thread,
	pthread_attr_t *attr)
{
	struct pthread_tcb *tcb;
	struct kern_proc_stack stack_info;
	int mib[4];
	size_t info_len;
	int is_main;
	int error;

	/* An attributes object has to be given. */
	if (attr == NULL)
		return EINVAL;

	/* Looks up the thread under the registry lock. */
	ensure_main();
	error = ESRCH;
	is_main = 0;
	word_lock(&registry_lock);

	tcb = registry_find_locked(thread);
	if (tcb != NULL) {
		pthread_attr_init(attr);
		attr->detachstate = tcb->detached ?
		    PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE;
		attr->schedparam = tcb->schedparam;
		if (tcb == &main_tcb) {
			is_main = 1;
			error = 0;
		} else {
			attr->stackaddr = tcb->usable_stack;
			attr->stacksize = tcb->usable_stack_size;
			attr->guardsize = tcb->guard_size;
			attr->stackset = 1;
			error = 0;
		}
	}

	word_unlock(&registry_lock);

	if (error != 0)
		return error;

	/* Queries the kernel for the initial thread's stack bounds. */
	if (is_main) {
		mib[0] = CTL_KERN;
		mib[1] = KERN_PROC;
		mib[2] = KERN_PROC_STACK;
		mib[3] = -1;
		info_len = sizeof(stack_info);
		if (sysctl(mib, 4U, &stack_info, &info_len, NULL, 0U) != 0)
			return errno;
		if (info_len != sizeof(stack_info) ||
		    stack_info.stack_top <= stack_info.stack_bottom)
			return ENOENT;
		attr->stackaddr = (void *)(uintptr_t)stack_info.stack_bottom;
		attr->stacksize = (size_t)(stack_info.stack_top - stack_info.stack_bottom);
		attr->guardsize = (size_t)stack_info.guard_size;
		attr->stackset = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Fills an initialized thread attributes structure with the attributes of an
 * existing thread (BSD pthread_attr_get_np).
 */
int
pthread_attr_get_np(
	pthread_t thread,
	pthread_attr_t *attr)
{
	/* Delegates to pthread_getattr_np, which populates every field. */
	return pthread_getattr_np(thread, attr);
}

/*
 * Performs user-space wait and wake operations by translating BSD _umtx_op
 * requests onto the kernel usync primitive.
 */
int
_umtx_op(
	void *obj,
	int op,
	unsigned long val,
	void *uaddr,
	void *uaddr2)
{
	const struct timespec *timeout;
	const struct _umtx_time *umtx_time;
	size_t timeout_size;
	unsigned usync_flags;
	unsigned wake_count;
	intptr_t result;

	/* Translates wait operations, including optional relative or absolute timeouts. */
	if (op == UMTX_OP_WAIT ||
	    op == UMTX_OP_WAIT_UINT ||
	    op == UMTX_OP_WAIT_UINT_PRIVATE) {
		usync_flags = (op == UMTX_OP_WAIT_UINT_PRIVATE) ?
		    KERN_USYNC_PRIVATE : 0U;
		timeout = NULL;
		if (uaddr2 != NULL) {
			timeout_size = (size_t)(uintptr_t)uaddr;
			if (timeout_size == sizeof(struct timespec)) {
				timeout = (const struct timespec *)uaddr2;
			} else if (timeout_size == sizeof(struct _umtx_time)) {
				umtx_time = (const struct _umtx_time *)uaddr2;
				timeout = &umtx_time->_timeout;
				if ((umtx_time->_flags & UMTX_ABSTIME) != 0U) {
					usync_flags |= KERN_USYNC_ABSTIME;
					if (umtx_time->_clockid == CLOCK_REALTIME) {
						usync_flags |= KERN_USYNC_CLOCK_REALTIME;
					} else if (umtx_time->_clockid != CLOCK_MONOTONIC) {
						errno = EINVAL;
						return -1;
					}
				}
			} else {
				errno = EINVAL;
				return -1;
			}
		}
		result = __syscall6(KERN_SYS_usync, (uintptr_t)obj,
		    KERN_USYNC_WAIT, (uint32_t)val, (uintptr_t)timeout,
		    0, usync_flags);
		if (result < 0) {
			if (result == -EAGAIN)
				return 0;
			errno = (int)-result;
			return -1;
		}
		return 0;
	}

	/* Translates wake operations with a bounded wake count. */
	if (op == UMTX_OP_WAKE || op == UMTX_OP_WAKE_PRIVATE) {
		usync_flags = (op == UMTX_OP_WAKE_PRIVATE) ?
		    KERN_USYNC_PRIVATE : 0U;
		wake_count = (val > UINT32_MAX) ? UINT32_MAX : (unsigned)val;
		result = __syscall6(KERN_SYS_usync, (uintptr_t)obj,
		    KERN_USYNC_WAKE, 0, 0, wake_count, usync_flags);
		if (result < 0) {
			errno = (int)-result;
			return -1;
		}
		return 0;
	}

	/* Rejects unsupported operations. */
	errno = EINVAL;
	return -1;
}

/*
 * Implements the pthread attr init operation.
 */
int
pthread_attr_init(
	pthread_attr_t *a)
{
	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	memset(a, 0, sizeof(*a));
	a->stacksize = THREAD_STACK_SIZE;
	a->guardsize = 4096;
	a->detachstate = 0;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr destroy operation.
 */
int
pthread_attr_destroy(
	pthread_attr_t *a)
{
	/* Returns the computed result. */
	return a != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread attr setdetachstate operation.
 */
int
pthread_attr_setdetachstate(
	pthread_attr_t *a,
	int state)
{
	/* Handles the a availability. */
	if (a == NULL || (state != 0 && state != 1))
		return EINVAL;
	a->detachstate = state;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr setstacksize operation.
 */
int
pthread_attr_setstacksize(
	pthread_attr_t *a,
	size_t size)
{
	/* Handles the a availability. */
	if (a == NULL || size < PTHREAD_STACK_MIN)
		return EINVAL;
	a->stacksize = size;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr getdetachstate operation.
 */
int
pthread_attr_getdetachstate(
	const pthread_attr_t *a,
	int *state)
{
	/* Handles the a availability. */
	if (a == NULL || state == NULL)
		return EINVAL;
	*state = a->detachstate;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr getstacksize operation.
 */
int
pthread_attr_getstacksize(
	const pthread_attr_t *a,
	size_t *size)
{
	/* Handles the a availability. */
	if (a == NULL || size == NULL)
		return EINVAL;
	*size = a->stacksize;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr setguardsize operation.
 */
int
pthread_attr_setguardsize(
	pthread_attr_t *a,
	size_t size)
{
	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	a->guardsize = size;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr getguardsize operation.
 */
int
pthread_attr_getguardsize(
	const pthread_attr_t *a,
	size_t *size)
{
	/* Handles the a availability. */
	if (a == NULL || size == NULL)
		return EINVAL;
	*size = a->guardsize;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr setstack operation.
 */
int
pthread_attr_setstack(
	pthread_attr_t *a,
	void *stack,
	size_t size)
{
	/* Handles the a availability. */
	if (a == NULL || stack == NULL || size < PTHREAD_STACK_MIN)
		return EINVAL;
	a->stackaddr = stack;
	a->stacksize = size;
	a->guardsize = 0;
	a->stackset = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr getstack operation.
 */
int
pthread_attr_getstack(
	const pthread_attr_t *a,
	void **stack,
	size_t *size)
{
	/* Handles the a availability. */
	if (a == NULL || stack == NULL || size == NULL)
		return EINVAL;
	*stack = a->stackaddr;
	*size = a->stacksize;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr getschedparam operation.
 */
int
pthread_attr_getschedparam(
	const pthread_attr_t *a,
	struct sched_param *p)
{
	/* Handles the a availability. */
	if (a == NULL || p == NULL)
		return EINVAL;
	*p = a->schedparam;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread attr setschedparam operation.
 */
int
pthread_attr_setschedparam(
	pthread_attr_t *a,
	const struct sched_param *p)
{
	/* Handles the a availability. */
	if (a == NULL || p == NULL)
		return EINVAL;

	/* Checks the current pointer. */
	if (p->sched_priority != 0)
		return ENOTSUP;
	a->schedparam = *p;

	/* Reports successful completion. */
	return 0;
}

/*
 * Reports a thread's scheduling policy and priority.
 *
 * Every thread runs under SCHED_OTHER at priority 0, the one setting the
 * scheduler offers to a thread, so only the thread's existence is looked
 * up.  A thread that does not exist is ESRCH.
 */
int
pthread_getschedparam(
	pthread_t thread,
	int *policy,
	struct sched_param *param)
{
	struct pthread_tcb *tcb;

	/* Both answers have to have a place. */
	if (policy == NULL || param == NULL)
		return EINVAL;

	/* Looks the thread up. */
	ensure_main();
	word_lock(&registry_lock);
	tcb = registry_find_locked(thread);
	word_unlock(&registry_lock);

	/* A thread that is not there has no setting. */
	if (tcb == NULL)
		return ESRCH;

	/* Reports the one setting there is. */
	memset(param, 0, sizeof(*param));
	param->sched_priority = 0;
	*policy = SCHED_OTHER;

	/* Reports successful completion. */
	return 0;
}

/*
 * Sets a thread's scheduling policy and priority.
 *
 * SCHED_OTHER at priority 0 is the one setting there is: asking for it
 * succeeds, another priority under it is EINVAL, and another policy is
 * ENOTSUP.  A thread that does not exist is ESRCH.
 */
int
pthread_setschedparam(
	pthread_t thread,
	int policy,
	const struct sched_param *param)
{
	struct pthread_tcb *tcb;

	/* The parameters have to be given. */
	if (param == NULL)
		return EINVAL;

	/* Looks the thread up. */
	ensure_main();
	word_lock(&registry_lock);
	tcb = registry_find_locked(thread);
	word_unlock(&registry_lock);

	/* A thread that is not there cannot be changed. */
	if (tcb == NULL)
		return ESRCH;

	/* Refuses a setting the scheduler does not offer. */
	if (policy == SCHED_FIFO || policy == SCHED_RR)
		return ENOTSUP;
	if (policy != SCHED_OTHER || param->sched_priority != 0)
		return EINVAL;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex init operation.
 */
int
pthread_mutex_init(
	pthread_mutex_t *m,
	const pthread_mutexattr_t *a)
{
	/* Handles the m availability. */
	if (m == NULL)
		return EINVAL;
	memset(m, 0, sizeof(*m));

	/* Handles the a availability. */
	if (a != NULL) {
		m->type = a->type;
		m->pshared = a->pshared;
		m->robust = a->robust;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex destroy operation.
 */
int
pthread_mutex_destroy(
	pthread_mutex_t *m)
{
	int function_result;
	int robust;
	uint32_t word;
	uint32_t owner;

	/* Handles the m availability. */
	if (m == NULL)
		return EINVAL;

	/*
	 * A robust mutex is busy only while a live thread holds it.  A word
	 * left with only flags, or with the unrecoverable mark, has no owner,
	 * and a program that met ENOTRECOVERABLE must be able to destroy it.
	 */
	robust = mutex_is_robust(m);
	if (robust) {
		word = __atomic_load_n(&m->locked, __ATOMIC_ACQUIRE);
		owner = word & KERN_ROBUST_TID_MASK;
		if (owner == 0U || owner == KERN_ROBUST_NOTRECOVERABLE)
			return 0;

		/* A live thread holds the mutex. */
		return EBUSY;
	}

	/* Computes the function result. */
	function_result = __atomic_load_n(&m->locked, __ATOMIC_ACQUIRE) ? EBUSY
									: 0;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread mutexattr init operation.
 */
int
pthread_mutexattr_init(
	pthread_mutexattr_t *a)
{
	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	a->type = PTHREAD_MUTEX_NORMAL;
	a->pshared = PTHREAD_PROCESS_PRIVATE;
	a->robust = PTHREAD_MUTEX_STALLED;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutexattr destroy operation.
 */
int
pthread_mutexattr_destroy(
	pthread_mutexattr_t *a)
{
	/* Returns the computed result. */
	return a != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread mutexattr gettype operation.
 */
int
pthread_mutexattr_gettype(
	const pthread_mutexattr_t *a,
	int *type)
{
	/* Handles the a availability. */
	if (a == NULL || type == NULL)
		return EINVAL;
	*type = (int)a->type;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutexattr settype operation.
 */
int
pthread_mutexattr_settype(
	pthread_mutexattr_t *a,
	int type)
{
	/* Handles an operation failure. */
	if (a == NULL || type < PTHREAD_MUTEX_NORMAL ||
	    type > PTHREAD_MUTEX_ERRORCHECK)

		/* Returns the computed result. */
		return EINVAL;
	a->type = (unsigned)type;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutexattr setpshared operation.
 */
int
pthread_mutexattr_setpshared(
	pthread_mutexattr_t *a,
	int shared)
{
	/* Handles the a availability. */
	if (a == NULL || (shared != PTHREAD_PROCESS_PRIVATE &&
			  shared != PTHREAD_PROCESS_SHARED))

		/* Returns the computed result. */
		return EINVAL;
	a->pshared = (unsigned)shared;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutexattr getrobust operation.
 */
int
pthread_mutexattr_getrobust(
	const pthread_mutexattr_t *a,
	int *robust)
{
	/* Handles the a availability. */
	if (a == NULL || robust == NULL)
		return EINVAL;
	*robust = (int)a->robust;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutexattr setrobust operation.
 */
int
pthread_mutexattr_setrobust(
	pthread_mutexattr_t *a,
	int robust)
{
	/* Handles the a availability. */
	if (a == NULL ||
	    (robust != PTHREAD_MUTEX_STALLED && robust != PTHREAD_MUTEX_ROBUST))

		/* Returns the computed result. */
		return EINVAL;

	/* Stores the requested robustness. */
	a->robust = (unsigned)robust;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex consistent operation.
 */
int
pthread_mutex_consistent(
	pthread_mutex_t *m)
{
	int robust;

	/* Refuses a mutex that is missing or is not robust. */
	robust = mutex_is_robust(m);
	if (!robust)
		return EINVAL;

	/* Marks the state of the robust mutex consistent. */
	return __pthread_robust_consistent(m);
}

/*
 * Implements the pthread mutex trylock operation.
 */
int
pthread_mutex_trylock(
	pthread_mutex_t *m)
{
	pthread_t self;
	uint32_t expected;
	int robust;

	/* Handles the m availability. */
	if (m == NULL)
		return EINVAL;

	/* Takes a robust mutex apart from the other types. */
	robust = mutex_is_robust(m);
	if (robust)
		return __pthread_robust_lock(m, NULL, CLOCK_REALTIME, 1U);
	self = pthread_self();

	/* Handles the m condition. */
	if (m->owner == self) {
		/* Handles the m condition. */
		if (m->type == PTHREAD_MUTEX_RECURSIVE) {
			m->count++;

			/* Reports successful completion. */
			return 0;
		}

		/* Handles an operation failure. */
		if (m->type == PTHREAD_MUTEX_ERRORCHECK)
			return EDEADLK;
	}

	/*
	 * Takes a free mutex as held without waiters (1).  The word is 0 when
	 * free, 1 when held, and 2 when held with a thread asleep on it, so
	 * that unlocking wakes the kernel only when someone waits.
	 */
	expected = 0;
	if (!__atomic_compare_exchange_n(&m->locked, &expected, 1, 0,
					 __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return EBUSY;
	m->owner = self;
	m->count = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex lock operation.
 */
int
pthread_mutex_lock(
	pthread_mutex_t *m)
{
	int error;
	int robust;

	/* Takes a robust mutex apart from the other types. */
	robust = mutex_is_robust(m);
	if (robust)
		return __pthread_robust_lock(m, NULL, CLOCK_REALTIME, 0U);

	/* Takes a free mutex without entering the kernel. */
	error = pthread_mutex_trylock(m);
	if (error != EBUSY)
		return error;

	/* Spins briefly for a holder on another CPU, then tries again. */
	lock_spin(&m->locked);
	error = pthread_mutex_trylock(m);
	if (error != EBUSY)
		return error;

	/*
	 * Marks the mutex as waited on (2) and sleeps until an unlock frees
	 * it; the exchange that finds it free takes it, still marked, so the
	 * next unlock wakes any other sleeper.
	 */
	while (__atomic_exchange_n(&m->locked, 2, __ATOMIC_ACQUIRE) != 0)
		(void)usync_wait_word_flags(&m->locked, 2, NULL, m->pshared);
	m->owner = pthread_self();
	m->count = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex clocklock operation.
 */
int
pthread_mutex_clocklock(
	pthread_mutex_t *m,
	clockid_t clock,
	const struct timespec *absolute)
{
	int error;
	int robust;

	/* Handles the m availability. */
	if (m == NULL)
		return EINVAL;

	/* Takes a robust mutex apart from the other types. */
	robust = mutex_is_robust(m);
	if (robust)
		return __pthread_robust_lock(m, absolute, clock, 0U);

	/* Takes a free mutex without entering the kernel. */
	error = pthread_mutex_trylock(m);
	if (error != EBUSY)
		return error;

	/* Marks the mutex as waited on and sleeps until it is free or late. */
	while (__atomic_exchange_n(&m->locked, 2, __ATOMIC_ACQUIRE) != 0) {
		error = usync_wait_word_absolute(&m->locked, 2, absolute,
						 m->pshared, 0, clock);

		/* Handles an operation failure. */
		if (error != 0 && error != EAGAIN && error != EINTR)
			return error;
	}
	m->owner = pthread_self();
	m->count = 1;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread mutex timedlock operation.
 */
int
pthread_mutex_timedlock(
	pthread_mutex_t *m,
	const struct timespec *absolute)
{
	int function_result;

	/* Obtains the pthread mutex clocklock result. */
	function_result = pthread_mutex_clocklock(m, CLOCK_REALTIME, absolute);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread mutex unlock operation.
 */
int
pthread_mutex_unlock(
	pthread_mutex_t *m)
{
	int pshared;
	int robust;

	/* Unlocks a robust mutex apart from the other types. */
	robust = mutex_is_robust(m);
	if (robust)
		return __pthread_robust_unlock(m);

	/* Handles a failed pthread self operation. */
	if (m == NULL || !m->locked || m->owner != pthread_self())
		return EPERM;

	/* Handles the m condition. */
	if (m->type == PTHREAD_MUTEX_RECURSIVE && --m->count != 0)
		return 0;
	m->owner = 0;
	m->count = 0;

	/*
	 * Frees the mutex, waking one sleeper only when one may wait.  Another
	 * thread may destroy it at once, so only its address is used after that.
	 */
	pshared = (int)m->pshared;
	if (__atomic_exchange_n(&m->locked, 0, __ATOMIC_RELEASE) == 2)
		usync_wake_word_flags(&m->locked, 1, pshared);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread cond init operation.
 */
int
pthread_cond_init(
	pthread_cond_t *c,
	const pthread_condattr_t *a)
{
	/* Handles the c availability. */
	if (c == NULL)
		return EINVAL;
	c->sequence = 0;
	c->pshared = a != NULL ? a->pshared : 0;
	c->clock = a != NULL ? a->clock : CLOCK_REALTIME;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread cond destroy operation.
 */
int
pthread_cond_destroy(
	pthread_cond_t *c)
{
	/* Returns the computed result. */
	return c != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread condattr init operation.
 */
int
pthread_condattr_init(
	pthread_condattr_t *a)
{
	/* Handles the a availability. */
	if (a == NULL)
		return EINVAL;
	a->clock = CLOCK_REALTIME;
	a->pshared = PTHREAD_PROCESS_PRIVATE;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread condattr destroy operation.
 */
int
pthread_condattr_destroy(
	pthread_condattr_t *a)
{
	/* Returns the computed result. */
	return a != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread condattr setpshared operation.
 */
int
pthread_condattr_setpshared(
	pthread_condattr_t *a,
	int shared)
{
	/* Handles the a availability. */
	if (a == NULL || (shared != PTHREAD_PROCESS_PRIVATE &&
			  shared != PTHREAD_PROCESS_SHARED))

		/* Returns the computed result. */
		return EINVAL;
	a->pshared = (unsigned)shared;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread condattr setclock operation.
 */
int
pthread_condattr_setclock(
	pthread_condattr_t *a,
	clockid_t clock)
{
	/* Handles the a availability. */
	if (a == NULL || (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC))
		return EINVAL;
	a->clock = (unsigned)clock;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread condattr getclock operation.
 */
int
pthread_condattr_getclock(
	const pthread_condattr_t *a,
	clockid_t *clock)
{
	/* Handles the a availability. */
	if (a == NULL || clock == NULL)
		return EINVAL;
	*clock = (clockid_t)a->clock;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread cond wait operation.
 */
int
pthread_cond_wait(
	pthread_cond_t *c,
	pthread_mutex_t *m)
{
	int function_result;

	/* Obtains the cond wait result. */
	function_result = cond_wait(c, m, NULL, CLOCK_REALTIME);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread cond timedwait operation.
 */
int
pthread_cond_timedwait(
	pthread_cond_t *c,
	pthread_mutex_t *m,
	const struct timespec *absolute)
{
	int function_result;

	/* Handles the c availability. */
	if (c == NULL || m == NULL)
		return EINVAL;

	/* Obtains the cond wait result. */
	function_result = cond_wait(c, m, absolute, (clockid_t)c->clock);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread cond clockwait operation.
 */
int
pthread_cond_clockwait(
	pthread_cond_t *c,
	pthread_mutex_t *m,
	clockid_t clock,
	const struct timespec *absolute)
{
	int function_result;

	/* Handles the c availability. */
	if (c == NULL || m == NULL)
		return EINVAL;

	/* Obtains the cond wait result. */
	function_result = cond_wait(c, m, absolute, clock);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread cond signal operation.
 */
int
pthread_cond_signal(
	pthread_cond_t *c)
{
	uint32_t old;
	uint32_t advanced;
	int exchanged;
	int pshared;

	/* Handles the c availability. */
	if (c == NULL)
		return EINVAL;

	/* Reads what the wake needs before the store that lets a waiter go. */
	pshared = (int)c->pshared;

	/* Moves the sequence, keeping the waiters mark for the other sleepers. */
	old = __atomic_load_n(&c->sequence, __ATOMIC_RELAXED);
	for (;;) {
		/* Succeeded: without the mark nobody waits, and nothing is woken. */
		if ((old & COND_WAITERS) == 0)
			return 0;

		/* A shared condition counts on; a private one takes a ticket. */
		if (pshared != 0)
			advanced = COND_WAITERS | ((old + 1U) & ~COND_WAITERS);
		else
			advanced = cond_ticket();

		/* Publishes the new value, or reads the word again after another change. */
		exchanged = __atomic_compare_exchange_n(&c->sequence, &old, advanced, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		if (exchanged)
			break;
	}

	/* Wakes one sleeper. */
	usync_wake_word_flags(&c->sequence, 1, pshared);

	/* Succeeded: a waiter was let go. */
	return 0;
}

/*
 * Implements the pthread cond broadcast operation.
 */
int
pthread_cond_broadcast(
	pthread_cond_t *c)
{
	uint32_t old;
	uint32_t advanced;
	int exchanged;
	int pshared;

	/* Handles the c availability. */
	if (c == NULL)
		return EINVAL;

	/* Reads what the wake needs before the store that lets a waiter go. */
	pshared = (int)c->pshared;

	/* Clears the waiters mark and moves the sequence: all will wake. */
	old = __atomic_load_n(&c->sequence, __ATOMIC_RELAXED);
	for (;;) {
		/* Succeeded: without the mark nobody waits, and nothing is woken. */
		if ((old & COND_WAITERS) == 0)
			return 0;

		/* A shared condition counts on; a private one's next waiter takes a ticket. */
		if (pshared != 0)
			advanced = (old + 1U) & ~COND_WAITERS;
		else
			advanced = 0U;

		/* Publishes the new value, or reads the word again after another change. */
		exchanged = __atomic_compare_exchange_n(&c->sequence, &old, advanced, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		if (exchanged)
			break;
	}

	/* Wakes every sleeper. */
	usync_wake_word_flags(&c->sequence, UINT32_MAX, pshared);

	/* Succeeded: every waiter was let go. */
	return 0;
}

/*
 * Implements the pthread rwlock init operation.
 */
int
pthread_rwlock_init(
	pthread_rwlock_t *lock,
	const pthread_rwlockattr_t *attr)
{
	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;
	memset(lock, 0, sizeof(*lock));
	lock->pshared = attr != NULL ? attr->pshared : PTHREAD_PROCESS_PRIVATE;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread rwlock destroy operation.
 */
int
pthread_rwlock_destroy(
	pthread_rwlock_t *lock)
{
	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;

	/* Returns the computed result. */
	return lock->guard != 0 || lock->readers != 0 || lock->writer != 0
		   ? EBUSY
		   : 0;
}

/*
 * Implements the pthread rwlock tryrdlock operation.
 */
int
pthread_rwlock_tryrdlock(
	pthread_rwlock_t *lock)
{
	int error;

	error = 0;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;
	rwlock_guard_lock(lock);

	/* Handles the lock condition. */
	if (lock->writer != 0)
		error = EBUSY;
	else if (lock->readers == UINT32_MAX)
		error = EAGAIN;
	else
		lock->readers++;
	rwlock_guard_unlock(lock);

	/* Returns the computed result. */
	return error;
}

/*
 * Implements the pthread rwlock rdlock operation.
 */
int
pthread_rwlock_rdlock(
	pthread_rwlock_t *lock)
{
	uint32_t sequence;
	int error;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		error = pthread_rwlock_tryrdlock(lock);

		/* Handles an operation failure. */
		if (error != EBUSY)
			return error;

		/*
		 * Marks the lock as waited on and tries once more, so that an
		 * unlock before the mark is not slept through.
		 */
		sequence = __atomic_or_fetch(&lock->sequence, RWLOCK_WAITERS,
					     __ATOMIC_ACQ_REL);
		error = pthread_rwlock_tryrdlock(lock);
		if (error != EBUSY)
			return error;
		error = usync_wait_word_flags(&lock->sequence, sequence, NULL,
					      lock->pshared);

		/* Handles an operation failure. */
		if (error != 0 && error != EAGAIN && error != EINTR)
			return error;
	}
}

/*
 * Implements the pthread rwlock clockrdlock operation.
 */
int
pthread_rwlock_clockrdlock(
	pthread_rwlock_t *lock,
	clockid_t clock,
	const struct timespec *absolute)
{
	uint32_t sequence;
	int error;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		error = pthread_rwlock_tryrdlock(lock);

		/* Handles an operation failure. */
		if (error != EBUSY)
			return error;

		/*
		 * Marks the lock as waited on and tries once more, so that an
		 * unlock before the mark is not slept through.
		 */
		sequence = __atomic_or_fetch(&lock->sequence, RWLOCK_WAITERS,
					     __ATOMIC_ACQ_REL);
		error = pthread_rwlock_tryrdlock(lock);
		if (error != EBUSY)
			return error;
		error =
		    usync_wait_word_absolute(&lock->sequence, sequence,
					     absolute, lock->pshared, 0, clock);

		/* Handles an operation failure. */
		if (error != 0 && error != EAGAIN && error != EINTR)
			return error;
	}
}

/*
 * Implements the pthread rwlock timedrdlock operation.
 */
int
pthread_rwlock_timedrdlock(
	pthread_rwlock_t *lock,
	const struct timespec *absolute)
{
	int function_result;

	/* Obtains the pthread rwlock clockrdlock result. */
	function_result = pthread_rwlock_clockrdlock(lock, CLOCK_REALTIME, absolute);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread rwlock trywrlock operation.
 */
int
pthread_rwlock_trywrlock(
	pthread_rwlock_t *lock)
{
	int error;

	error = 0;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;
	rwlock_guard_lock(lock);

	/* Handles the lock condition. */
	if (lock->writer != 0 || lock->readers != 0)
		error = EBUSY;
	else
		lock->writer = 1;
	rwlock_guard_unlock(lock);

	/* Returns the computed result. */
	return error;
}

/*
 * Implements the pthread rwlock wrlock operation.
 */
int
pthread_rwlock_wrlock(
	pthread_rwlock_t *lock)
{
	uint32_t sequence;
	int error;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		error = pthread_rwlock_trywrlock(lock);

		/* Handles an operation failure. */
		if (error != EBUSY)
			return error;

		/*
		 * Marks the lock as waited on and tries once more, so that an
		 * unlock before the mark is not slept through.
		 */
		sequence = __atomic_or_fetch(&lock->sequence, RWLOCK_WAITERS,
					     __ATOMIC_ACQ_REL);
		error = pthread_rwlock_trywrlock(lock);
		if (error != EBUSY)
			return error;
		error = usync_wait_word_flags(&lock->sequence, sequence, NULL,
					      lock->pshared);

		/* Handles an operation failure. */
		if (error != 0 && error != EAGAIN && error != EINTR)
			return error;
	}
}

/*
 * Implements the pthread rwlock clockwrlock operation.
 */
int
pthread_rwlock_clockwrlock(
	pthread_rwlock_t *lock,
	clockid_t clock,
	const struct timespec *absolute)
{
	uint32_t sequence;
	int error;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		error = pthread_rwlock_trywrlock(lock);

		/* Handles an operation failure. */
		if (error != EBUSY)
			return error;

		/*
		 * Marks the lock as waited on and tries once more, so that an
		 * unlock before the mark is not slept through.
		 */
		sequence = __atomic_or_fetch(&lock->sequence, RWLOCK_WAITERS,
					     __ATOMIC_ACQ_REL);
		error = pthread_rwlock_trywrlock(lock);
		if (error != EBUSY)
			return error;
		error =
		    usync_wait_word_absolute(&lock->sequence, sequence,
					     absolute, lock->pshared, 0, clock);

		/* Handles an operation failure. */
		if (error != 0 && error != EAGAIN && error != EINTR)
			return error;
	}
}

/*
 * Implements the pthread rwlock timedwrlock operation.
 */
int
pthread_rwlock_timedwrlock(
	pthread_rwlock_t *lock,
	const struct timespec *absolute)
{
	int function_result;

	/* Obtains the pthread rwlock clockwrlock result. */
	function_result = pthread_rwlock_clockwrlock(lock, CLOCK_REALTIME, absolute);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread rwlock unlock operation.
 */
int
pthread_rwlock_unlock(
	pthread_rwlock_t *lock)
{
	uint32_t old;
	int pshared;
	int error;

	error = 0;

	/* Handles the lock availability. */
	if (lock == NULL)
		return EINVAL;
	rwlock_guard_lock(lock);
	pshared = (int)lock->pshared;

	/* Handles the lock condition. */
	if (lock->writer != 0)
		lock->writer = 0;
	else if (lock->readers != 0)
		lock->readers--;
	else
		error = EPERM;

	/* Advances the count and clears the waiters mark: all will wake. */
	old = 0;
	if (error == 0) {
		old = __atomic_load_n(&lock->sequence, __ATOMIC_RELAXED);
		while (!__atomic_compare_exchange_n(&lock->sequence, &old,
		    (old + 1U) & ~RWLOCK_WAITERS, 0, __ATOMIC_RELEASE,
		    __ATOMIC_RELAXED))
			;
	}
	rwlock_guard_unlock(lock);

	/* Wakes the sleepers when one may wait; the lock itself may be gone. */
	if (error == 0 && (old & RWLOCK_WAITERS) != 0)
		usync_wake_word_flags(&lock->sequence, UINT32_MAX, pshared);

	/* Returns the computed result. */
	return error;
}

/*
 * Implements the pthread rwlockattr init operation.
 */
int
pthread_rwlockattr_init(
	pthread_rwlockattr_t *attr)
{
	/* Handles the attr availability. */
	if (attr == NULL)
		return EINVAL;
	attr->pshared = PTHREAD_PROCESS_PRIVATE;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread rwlockattr destroy operation.
 */
int
pthread_rwlockattr_destroy(
	pthread_rwlockattr_t *attr)
{
	/* Returns the computed result. */
	return attr != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread rwlockattr setpshared operation.
 */
int
pthread_rwlockattr_setpshared(
	pthread_rwlockattr_t *attr,
	int shared)
{
	/* Handles the attr availability. */
	if (attr == NULL || (shared != PTHREAD_PROCESS_PRIVATE &&
			     shared != PTHREAD_PROCESS_SHARED))

		/* Returns the computed result. */
		return EINVAL;
	attr->pshared = (unsigned)shared;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread barrier init operation.
 */
int
pthread_barrier_init(
	pthread_barrier_t *barrier,
	const pthread_barrierattr_t *attr,
	unsigned count)
{
	/* Handles the barrier availability. */
	if (barrier == NULL || count == 0)
		return EINVAL;
	memset(barrier, 0, sizeof(*barrier));
	barrier->trip = count;
	barrier->pshared =
	    attr != NULL ? attr->pshared : PTHREAD_PROCESS_PRIVATE;

	/* Only the sharing flag is kept: the bits above count the threads inside. */
	barrier->pshared &= BARRIER_SHARED;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread barrier destroy operation.
 *
 * A barrier with a trip under way is busy.  Otherwise the threads of the last
 * trip may still be on their way out, so this call waits until the last of
 * them has left the memory.  It is not a cancellation point.
 */
int
pthread_barrier_destroy(
	pthread_barrier_t *barrier)
{
	uint32_t word;
	unsigned count;
	int error;

	/* Handles the barrier availability. */
	if (barrier == NULL)
		return EINVAL;

	/* Refuses a barrier that threads wait in, before it is marked. */
	count = __atomic_load_n(&barrier->count, __ATOMIC_ACQUIRE);
	if (count != 0)
		return EBUSY;

	/* Asks the last thread out to wake this one. */
	(void)__atomic_fetch_or(&barrier->pshared, BARRIER_DESTROYING, __ATOMIC_ACQ_REL);

	/* Waits until no thread counts itself inside. */
	for (;;) {
		word = __atomic_load_n(&barrier->pshared, __ATOMIC_ACQUIRE);
		if (word < BARRIER_INSIDE)
			break;

		/* Sleeps until the word changes; a failed sleep only gives up the processor. */
		error = usync_wait_word_flags(&barrier->pshared, word, NULL, (int)(word & BARRIER_SHARED));
		if (error != 0 &&
		    error != EAGAIN &&
		    error != EINTR)
			(void)sched_yield();
	}

	/* Succeeded: the memory may be released or used again. */
	return 0;
}

/*
 * Implements the pthread barrier wait operation.
 */
int
pthread_barrier_wait(
	pthread_barrier_t *barrier)
{
	uint32_t generation;
	unsigned entered;
	int pshared;
	int error;

	/* Handles the barrier availability. */
	if (barrier == NULL || barrier->trip == 0)
		return EINVAL;

	/*
	 * Counts this thread in, which a destroy waits for.  The sharing flag does
	 * not change while a thread is inside, so it is taken from the same look.
	 */
	entered = __atomic_fetch_add(&barrier->pshared, BARRIER_INSIDE, __ATOMIC_ACQUIRE);
	pshared = (int)(entered & BARRIER_SHARED);

	/* Takes a place in the current trip. */
	barrier_guard_lock(barrier, pshared);

	generation = barrier->sequence;
	barrier->count++;

	/* The last thread completes the trip and wakes the others. */
	if (barrier->count == barrier->trip) {
		barrier->count = 0;
		(void)__atomic_add_fetch(&barrier->sequence, 1,
					 __ATOMIC_RELEASE);
		barrier_guard_unlock(barrier, pshared);
		usync_wake_word_flags(&barrier->sequence, UINT32_MAX,
				      pshared);
		barrier_leave(barrier, pshared);

		/* Succeeded: this thread is the one told apart from the others. */
		return PTHREAD_BARRIER_SERIAL_THREAD;
	}

	barrier_guard_unlock(barrier, pshared);

	/* Sleeps until the trip this thread joined completes. */
	for (;;) {
		/* A moved sequence is a completed trip. */
		if (__atomic_load_n(&barrier->sequence, __ATOMIC_ACQUIRE) !=
		    generation) {
			barrier_leave(barrier, pshared);

			/* Succeeded: the trip is complete. */
			return 0;
		}

		error = usync_wait_word_flags(&barrier->sequence, generation,
					      NULL, pshared);

		/*
		 * usync buckets deliberately wake colliding addresses.  A zero
		 * return is therefore only a hint; the generation is the
		 * barrier predicate.
		 */
		if (error == 0 || error == EAGAIN || error == EINTR)
			continue;

		/* Takes the place back, unless the trip has completed meanwhile. */
		barrier_guard_lock(barrier, pshared);

		/* A completed trip has given the others their results: report it too. */
		if (barrier->sequence != generation) {
			barrier_guard_unlock(barrier, pshared);
			barrier_leave(barrier, pshared);

			/* Succeeded: the trip is complete. */
			return 0;
		}

		barrier->count--;

		barrier_guard_unlock(barrier, pshared);
		barrier_leave(barrier, pshared);

		/* Reports why the thread could not wait. */
		return error;
	}
}

/*
 * Implements the pthread barrierattr init operation.
 */
int
pthread_barrierattr_init(
	pthread_barrierattr_t *attr)
{
	/* Handles the attr availability. */
	if (attr == NULL)
		return EINVAL;
	attr->pshared = PTHREAD_PROCESS_PRIVATE;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread barrierattr destroy operation.
 */
int
pthread_barrierattr_destroy(
	pthread_barrierattr_t *attr)
{
	/* Returns the computed result. */
	return attr != NULL ? 0 : EINVAL;
}

/*
 * Implements the pthread barrierattr setpshared operation.
 */
int
pthread_barrierattr_setpshared(
	pthread_barrierattr_t *attr,
	int shared)
{
	/* Handles the attr availability. */
	if (attr == NULL || (shared != PTHREAD_PROCESS_PRIVATE &&
			     shared != PTHREAD_PROCESS_SHARED))

		/* Returns the computed result. */
		return EINVAL;
	attr->pshared = (unsigned)shared;

	/* Reports successful completion. */
	return 0;
}

/*
 * Initializes a spinlock with process-private or process-shared scope.
 */
int
pthread_spin_init(
	pthread_spinlock_t *lock,
	int shared)
{
	/* Rejects a null lock or an unrecognized sharing attribute. */
	if (lock == NULL || (shared != PTHREAD_PROCESS_PRIVATE &&
			     shared != PTHREAD_PROCESS_SHARED))
		return EINVAL;

	/* Records process-shared scope in bit 31 while leaving the lock unlocked. */
	if (shared == PTHREAD_PROCESS_SHARED) {
		*lock = SPIN_SHARED;
	} else {
		*lock = 0;
	}

	/* Succeeded: the spinlock is initialized and unlocked. */
	return 0;
}

/*
 * Destroys an unlocked spinlock.
 */
int
pthread_spin_destroy(
	pthread_spinlock_t *lock)
{
	uint32_t word;

	/* Rejects a null lock pointer. */
	if (lock == NULL)
		return EINVAL;

	/* Refuses to destroy a spinlock that is currently held. */
	word = __atomic_load_n(lock, __ATOMIC_RELAXED);
	if ((word & SPIN_LOCKED) != 0)
		return EBUSY;

	/* Succeeded: the spinlock is not held and may be discarded. */
	return 0;
}

/*
 * Attempts to acquire a spinlock without blocking.
 */
int
pthread_spin_trylock(
	pthread_spinlock_t *lock)
{
	uint32_t previous;

	/* Rejects a null lock pointer. */
	if (lock == NULL)
		return EINVAL;

	/*
	 * Sets the held bit while preserving the process-shared bit.
	 * A caller that sees bit 0 already set does not own the lock.
	 */
	previous = __atomic_fetch_or(lock, SPIN_LOCKED, __ATOMIC_ACQUIRE);
	if ((previous & SPIN_LOCKED) != 0)
		return EBUSY;

	/* Succeeded: the caller now holds the spinlock. */
	return 0;
}

/*
 * Acquires a spinlock, blocking until it is available.
 */
int
pthread_spin_lock(
	pthread_spinlock_t *lock)
{
	uint32_t word;
	int error;
	int pshared;

	/* Rejects a null lock pointer. */
	if (lock == NULL)
		return EINVAL;

	/* Retries acquisition, sleeping on the exact observed held word. */
	for (;;) {
		error = pthread_spin_trylock(lock);
		if (error != EBUSY)
			break;

		word = __atomic_load_n(lock, __ATOMIC_RELAXED);
		if ((word & SPIN_LOCKED) != 0) {
			pshared = 0;
			if ((word & SPIN_SHARED) != 0)
				pshared = 1;

			(void)usync_wait_word_flags(lock, word, NULL, pshared);
		}
	}

	/* Propagates an unexpected acquisition error. */
	if (error != 0)
		return error;

	/* Succeeded: the caller now holds the spinlock. */
	return 0;
}

/*
 * Releases a held spinlock and wakes one waiter.
 */
int
pthread_spin_unlock(
	pthread_spinlock_t *lock)
{
	uint32_t word;
	int pshared;

	/* Rejects a null lock pointer. */
	if (lock == NULL)
		return EPERM;

	/*
	 * Reads the held and process-shared bits before releasing the lock.
	 * Once bit 0 is cleared, another thread or process may destroy or
	 * unmap the lock word, so the lock memory is not read again after
	 * the atomic release.
	 */
	word = __atomic_load_n(lock, __ATOMIC_RELAXED);
	if ((word & SPIN_LOCKED) == 0)
		return EPERM;

	pshared = 0;
	if ((word & SPIN_SHARED) != 0)
		pshared = 1;

	/* Clears bit 0 while keeping bit 31 intact, then wakes one waiter. */
	(void)__atomic_fetch_and(lock, ~SPIN_LOCKED, __ATOMIC_RELEASE);
	usync_wake_word_flags(lock, 1, pshared);

	/* Succeeded: the spinlock has been released. */
	return 0;
}

/*
 * Implements the pthread once operation.
 */
int
pthread_once(
	pthread_once_t *once,
	void (*function)(void))
{
	uint32_t previous;

	/* Handles the once availability. */
	if (once == NULL || function == NULL)
		return EINVAL;

	/*
	 * Returns at once when the function has run, the usual case, without
	 * writing the word.  The state is 0 before, 1 while it runs, 3 while
	 * it runs with a thread waiting, and 2 after.
	 */
	if (__atomic_load_n(&once->state, __ATOMIC_ACQUIRE) == 2)
		return 0;

	/* The thread that moves 0 to 1 runs the function. */
	previous = 0;
	if (__atomic_compare_exchange_n(&once->state, &previous, 1, 0,
					__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		function();
		previous = __atomic_exchange_n(&once->state, 2, __ATOMIC_RELEASE);
		if (previous == 3)
			usync_wake_word(&once->state, UINT32_MAX);
	} else {
		/* Marks the run as waited on, then sleeps until it is done. */
		while (previous != 2) {
			if (previous == 1)
				(void)__atomic_compare_exchange_n(&once->state,
				    &previous, 3, 0, __ATOMIC_ACQ_REL,
				    __ATOMIC_ACQUIRE);
			if (previous != 2)
				(void)usync_wait_word(&once->state, 3, NULL);
			previous = __atomic_load_n(&once->state, __ATOMIC_ACQUIRE);
		}
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread key create operation.
 */
int
pthread_key_create(
	pthread_key_t *key,
	void (*destructor)(void *))
{
	unsigned i;

	/* Handles the key availability. */
	if (key == NULL)
		return EINVAL;
	word_lock(&key_lock);

	/* Process each element required by the operation. */
	for (i = 0; i < KEY_MAX; i++) {
		/* Handles the key destructor condition. */
		if (key_destructor[i] == NULL) {
			key_destructor[i] = destructor != NULL
						? destructor
						: (void (*)(void *))1;
			*key = i;
			word_unlock(&key_lock);

			/* Reports successful completion. */
			return 0;
		}
	}
	word_unlock(&key_lock);

	/* Returns the computed result. */
	return EAGAIN;
}

/*
 * Implements the pthread key delete operation.
 */
int
pthread_key_delete(
	pthread_key_t key)
{
	/* Handles the selected key. */
	if (key >= KEY_MAX)
		return EINVAL;
	word_lock(&key_lock);
	key_destructor[key] = NULL;
	word_unlock(&key_lock);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread setspecific operation.
 */
int
pthread_setspecific(
	pthread_key_t key,
	const void *value)
{
	struct pthread_tcb *tcb;

	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb availability. */
	if (key >= KEY_MAX || key_destructor[key] == NULL || tcb == NULL)
		return EINVAL;
	tcb->keys[key] = value;

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread getspecific operation.
 */
void *
pthread_getspecific(
	pthread_key_t key)
{
	struct pthread_tcb *tcb;

	ensure_main();
	tcb = self_tcb();

	/* Returns the computed result. */
	return key < KEY_MAX && tcb != NULL ? (void *)tcb->keys[key] : NULL;
}

/*
 * Implements the pthread sigmask operation.
 */
int
pthread_sigmask(
	int how,
	const sigset_t *set,
	sigset_t *old)
{
	int function_result;

	/* Computes the function result. */
	function_result = sigprocmask(how, set, old) == 0 ? 0 : errno;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the pthread kill operation.
 */
int
pthread_kill(
	pthread_t thread,
	int signo)
{
	intptr_t result;

	/* Handles the signo condition. */
	if (signo < 0 || signo > SIGRTMAX)
		return EINVAL;
	result = call(KERN_SYS_thread_kill, thread, signo, 0, 0, 0, 0);

	/* Returns the computed result. */
	return result < 0 ? errno : 0;
}

/*
 * Implements the pthread cancel operation.
 */
int
pthread_cancel(
	pthread_t thread)
{
	intptr_t result;

	/* Published before the request, so the target's check sees it. */
	__atomic_store_n(&cancel_requested, 1U, __ATOMIC_SEQ_CST);
	result = call(KERN_SYS_thread_cancel, thread,
			       KERN_THREAD_CANCEL_REQUEST, 0, 0, 0, 0);

	/* Checks the operation result. */
	if (result < 0)
		return errno;

	/* Handles a failed pthread self operation. */
	if (thread == pthread_self())
		pthread_testcancel();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread setcancelstate operation.
 */
int
pthread_setcancelstate(
	int state,
	int *old_state)
{
	struct pthread_tcb *tcb;

	/* Handles the state condition. */
	if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE)
		return EINVAL;
	ensure_main();
	tcb = self_tcb();

	/* Handles the old state availability. */
	if (old_state != NULL)
		*old_state = tcb->cancel_state;
	tcb->cancel_state = state;

	/* Handles the state condition. */
	if (state == PTHREAD_CANCEL_ENABLE &&
	    tcb->cancel_type == PTHREAD_CANCEL_ASYNCHRONOUS)
		pthread_testcancel();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread setcanceltype operation.
 */
int
pthread_setcanceltype(
	int type,
	int *old_type)
{
	struct pthread_tcb *tcb;

	/* Handles the type condition. */
	if (type != PTHREAD_CANCEL_DEFERRED &&
	    type != PTHREAD_CANCEL_ASYNCHRONOUS)

		/* Returns the computed result. */
		return EINVAL;
	ensure_main();
	tcb = self_tcb();

	/* Handles the old type availability. */
	if (old_type != NULL)
		*old_type = tcb->cancel_type;
	tcb->cancel_type = type;

	/* Handles the type condition. */
	if (type == PTHREAD_CANCEL_ASYNCHRONOUS &&
	    tcb->cancel_state == PTHREAD_CANCEL_ENABLE)
		pthread_testcancel();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the pthread testcancel operation.
 */
void
pthread_testcancel(
	void)
{
	struct pthread_tcb *tcb;
	intptr_t pending;

	/* Handles a process in which nothing was ever cancelled. */
	if (__atomic_load_n(&cancel_requested, __ATOMIC_ACQUIRE) == 0)
		return;
	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb availability. */
	if (tcb == NULL || tcb->cancel_state == PTHREAD_CANCEL_DISABLE)
		return;
	pending = call(KERN_SYS_thread_cancel, 0, KERN_THREAD_CANCEL_CLEAR,
		       0, 0, 0, 0);

	/* Handles the pending condition. */
	if (pending > 0)
		pthread_exit(PTHREAD_CANCELED);
}

/*
 * Implements the pthread cancel point operation.
 */
void
__pthread_cancel_point(
	void)
{
	pthread_testcancel();
}

/*
 * Implements the pthread cleanup push operation.
 */
void
__pthread_cleanup_push(
	struct __pthread_cleanup *cleanup,
	void (*routine)(void *),
	void *argument)
{
	struct pthread_tcb *tcb;

	/* Handles the cleanup availability. */
	if (cleanup == NULL || routine == NULL)
		return;
	ensure_main();
	tcb = self_tcb();
	cleanup->routine = routine;
	cleanup->argument = argument;
	cleanup->previous = tcb->cleanup;
	tcb->cleanup = cleanup;
}

/*
 * Implements the pthread cleanup pop operation.
 */
void
__pthread_cleanup_pop(
	struct __pthread_cleanup *cleanup,
	int execute)
{
	struct pthread_tcb *tcb;

	/* Handles the cleanup availability. */
	if (cleanup == NULL)
		return;
	ensure_main();
	tcb = self_tcb();

	/* Handles the tcb condition. */
	if (tcb->cleanup == cleanup)
		tcb->cleanup = cleanup->previous;

	/* Handles the execute condition. */
	if (execute)
		cleanup->routine(cleanup->argument);
}

/*
 * Implements the call once operation.
 */
void
call_once(
	once_flag *flag,
	void (*function)(void))
{
	(void)pthread_once(flag, function);
}

/*
 * Implements the cnd broadcast operation.
 */
int
cnd_broadcast(
	cnd_t *condition)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_cond_broadcast(condition));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the cnd destroy operation.
 */
void
cnd_destroy(
	cnd_t *condition)
{
	(void)pthread_cond_destroy(condition);
}

/*
 * Implements the cnd init operation.
 */
int
cnd_init(
	cnd_t *condition)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_cond_init(condition, NULL));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the cnd signal operation.
 */
int
cnd_signal(
	cnd_t *condition)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_cond_signal(condition));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the cnd timedwait operation.
 */
int
cnd_timedwait(
	cnd_t *condition,
	mtx_t *mutex,
	const struct timespec *absolute)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_cond_timedwait(condition, mutex, absolute));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the cnd wait operation.
 */
int
cnd_wait(
	cnd_t *condition,
	mtx_t *mutex)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_cond_wait(condition, mutex));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mtx destroy operation.
 */
void
mtx_destroy(
	mtx_t *mutex)
{
	(void)pthread_mutex_destroy(mutex);
}

/*
 * Implements the mtx init operation.
 */
int
mtx_init(
	mtx_t *mutex,
	int type)
{
	int function_result;
	pthread_mutexattr_t attributes;
	int error;

	/* Handles the type condition. */
	if ((type & ~(mtx_recursive | mtx_timed)) != 0)
		return thrd_error;
	error = pthread_mutexattr_init(&attributes);

	/* Handles an operation failure. */
	if (error == 0 && (type & mtx_recursive) != 0) {
		error = pthread_mutexattr_settype(&attributes,
						  PTHREAD_MUTEX_RECURSIVE);
	}

	/* Handles an operation failure. */
	if (error == 0)
		error = pthread_mutex_init(mutex, &attributes);
	(void)pthread_mutexattr_destroy(&attributes);

	/* Obtains the c11 result result. */
	function_result = c11_result(error);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mtx lock operation.
 */
int
mtx_lock(
	mtx_t *mutex)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_mutex_lock(mutex));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mtx timedlock operation.
 */
int
mtx_timedlock(
	mtx_t *mutex,
	const struct timespec *absolute)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_mutex_timedlock(mutex, absolute));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mtx trylock operation.
 */
int
mtx_trylock(
	mtx_t *mutex)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_mutex_trylock(mutex));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the mtx unlock operation.
 */
int
mtx_unlock(
	mtx_t *mutex)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_mutex_unlock(mutex));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd create operation.
 */
int
thrd_create(
	thrd_t *thread,
	thrd_start_t function,
	void *argument)
{
	int function_result;
	struct c11_start_context *context;
	int error;

	/* Handles the thread availability. */
	if (thread == NULL || function == NULL)
		return thrd_error;
	context = malloc(sizeof(*context));

	/* Handles the context availability. */
	if (context == NULL)
		return thrd_nomem;
	context->function = function;
	context->argument = argument;
	error = pthread_create(thread, NULL, c11_start, context);

	/* Handles an operation failure. */
	if (error != 0)
		free(context);

	/* Obtains the c11 result result. */
	function_result = c11_result(error);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd current operation.
 */
thrd_t
thrd_current(
	void)
{
	thrd_t function_result;

	/* Obtains the pthread self result. */
	function_result = pthread_self();

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd detach operation.
 */
int
thrd_detach(
	thrd_t thread)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_detach(thread));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd equal operation.
 */
int
thrd_equal(
	thrd_t left,
	thrd_t right)
{
	int function_result;

	/* Obtains the pthread equal result. */
	function_result = pthread_equal(left, right);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd exit operation.
 */
_Noreturn void
thrd_exit(
	int result)
{
	pthread_exit((void *)(intptr_t)result);
}

/*
 * Implements the thrd join operation.
 */
int
thrd_join(
	thrd_t thread,
	int *result)
{
	int function_result;
	void *value;
	int error;

	error = pthread_join(thread, &value);

	/* Handles an operation failure. */
	if (error == 0 && result != NULL)
		*result = (int)(intptr_t)value;
	/* Obtains the c11 result result. */
	function_result = c11_result(error);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the thrd sleep operation.
 */
int
thrd_sleep(
	const struct timespec *duration,
	struct timespec *remaining)
{
	/* Handles a failed nanosleep operation. */
	if (nanosleep(duration, remaining) == 0)
		return 0;

	/* Returns the computed result. */
	return errno == EINTR ? -1 : -2;
}

/*
 * Implements the thrd yield operation.
 */
void
thrd_yield(
	void)
{
	(void)sched_yield();
}

/*
 * Implements the tss create operation.
 */
int
tss_create(
	tss_t *key,
	tss_dtor_t destructor)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_key_create(key, destructor));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the tss delete operation.
 */
void
tss_delete(
	tss_t key)
{
	(void)pthread_key_delete(key);
}

/*
 * Implements the tss get operation.
 */
void *
tss_get(
	tss_t key)
{
	void *function_result;

	/* Obtains the pthread getspecific result. */
	function_result = pthread_getspecific(key);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the tss set operation.
 */
int
tss_set(
	tss_t key,
	void *value)
{
	int function_result;

	/* Obtains the c11 result result. */
	function_result = c11_result(pthread_setspecific(key, value));

	/* Returns the computed result. */
	return function_result;
}

/* Supports the word lock operation. */
static void
word_lock(
	volatile uint32_t *word)
{
	uint32_t expected;

	/*
	 * Takes a free word as held (1); otherwise marks it waited on (2) and
	 * sleeps, so that an unlock enters the kernel only for a sleeper.
	 */
	expected = 0;
	if (__atomic_compare_exchange_n(word, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;

	/* Spins briefly for a holder on another CPU, then tries again. */
	lock_spin(word);
	expected = 0;
	if (__atomic_compare_exchange_n(word, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	while (__atomic_exchange_n(word, 2, __ATOMIC_ACQUIRE) != 0)
		(void)usync_wait_word(word, 2, NULL);
}

/* Supports the usync wait word operation. */
static int
usync_wait_word(
	volatile uint32_t *a,
	uint32_t v,
	const struct timespec *t)
{
	int function_result;

	/* Obtains the usync wait word flags result. */
	function_result = usync_wait_word_flags(a, v, t, 0);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the usync wait word flags operation. */
static int
usync_wait_word_flags(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *timeout,
	int pshared)
{
	int function_result;

	/* Obtains the usync wait word flags cancelable result. */
	function_result = usync_wait_word_flags_cancelable(address, value, timeout,
						pshared, 0, 0);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the usync wait word flags cancelable operation. */
static int
usync_wait_word_flags_cancelable(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *timeout,
	int pshared,
	int cancelable,
	unsigned timeout_flags)
{
	intptr_t result;

	result = call(KERN_SYS_usync, (uintptr_t)address,
			       KERN_USYNC_WAIT, value, (uintptr_t)timeout, 0,
			       (pshared ? 0 : KERN_USYNC_PRIVATE) |
				   (cancelable ? KERN_USYNC_CANCELABLE : 0) |
				   timeout_flags);

	/* Returns the computed result. */
	return result < 0 ? errno : 0;
}

/* Supports the call operation. */
static intptr_t
call(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	intptr_t function_result;

	/* Obtains the syscall result result. */
	function_result = syscall_result(__syscall6(number, a, b, c, d, e, f));

	/* Returns the computed result. */
	return function_result;
}

/* Supports the word unlock operation. */
static void
word_unlock(
	volatile uint32_t *word)
{
	/* Frees the word, waking one sleeper only when one may wait. */
	if (__atomic_exchange_n(word, 0, __ATOMIC_RELEASE) == 2)
		usync_wake_word(word, 1);
}

/* Supports the usync wake word operation. */
static void
usync_wake_word(
	volatile uint32_t *a,
	unsigned n)
{
	usync_wake_word_flags(a, n, 0);
}

/* Supports the usync wake word flags operation. */
static void
usync_wake_word_flags(
	volatile uint32_t *address,
	unsigned count,
	int pshared)
{
	/* The word may be gone by now: that is no error, and errno stays. */
	(void)__syscall6(KERN_SYS_usync, (uintptr_t)address, KERN_USYNC_WAKE, 0,
			 0, count, pshared ? 0 : KERN_USYNC_PRIVATE);
}

/* Supports the self tcb operation. */
static struct pthread_tcb *
self_tcb(
	void)
{
	struct pthread_tcb *function_result;

	/* Handles a process whose only thread is the attached main thread. */
	if (__atomic_load_n(&threads_created, __ATOMIC_ACQUIRE) == 0 &&
	    __atomic_load_n(&main_attached, __ATOMIC_ACQUIRE) != 0)
		return &main_tcb;

	/* Computes the function result. */
	function_result = (struct pthread_tcb *)RTLD_CALL(pthread_private)();

	/* Returns the computed result. */
	return function_result;
}

/* Supports the ensure main operation. */
static void
ensure_main(
	void)
{
	/* Handles a failed self tcb operation. */
	if (self_tcb() != NULL)
		return;
	memset(&main_tcb, 0, sizeof(main_tcb));
	main_tcb.tid =
	    (pthread_t)call(KERN_SYS_thread_self, 0, 0, 0, 0, 0, 0);

	/* Handles a failed RTLD CALL operation. */
	if (RTLD_CALL(thread_attach)(&main_tcb) != 0) {
		/* Continue until the operation reaches a terminal state. */
		for (;;)
			;
	}
	main_tcb.runtime_tcb = (struct __rtld_tcb *)(uintptr_t)__syscall6(
	    KERN_SYS_thread_self, KERN_THREAD_SELF_GET_TLS, 0, 0, 0, 0, 0);
	__atomic_store_n(&main_attached, 1U, __ATOMIC_RELEASE);
}

/* Adds a thread to the registry, whose lock the caller holds. */
static void
registry_add_locked(
	struct pthread_tcb *tcb)
{
	tcb->next = tcb_list;
	tcb_list = tcb;
}

/* Supports the run destructors operation. */
static void
run_destructors(
	struct pthread_tcb *tcb)
{
	void (*destructor)(void *);
	void *value;
	int invoked;
	unsigned pass, key;

	/* Handles the tcb availability. */
	if (tcb == NULL)
		return;

	/* Destroys the thread-local objects while the keys still have their values. */
	__pthread_run_thread_objects();

	/* Process each element required by the operation. */
	for (pass = 0; pass < DESTRUCTOR_ITERATIONS; pass++) {
		/* Process each element required by the operation. */
		invoked = 0;
		for (key = 0; key < KEY_MAX; key++) {
			destructor = key_destructor[key];
			value = (void *)tcb->keys[key];

			/* Handles a failed void operation. */
			if (value == NULL || destructor == NULL ||
			    destructor == (void (*)(void *))1)
				continue;
			tcb->keys[key] = NULL;
			destructor(value);
			invoked = 1;
		}

		/* Handles the invoked condition. */
		if (!invoked)
			break;

		/* Destroys the thread-local objects those destructors made. */
		__pthread_run_thread_objects();
	}
}

/* Supports the detached enqueue operation. */
static void
detached_enqueue(
	struct pthread_tcb *tcb)
{
	word_lock(&detached_lock);
	tcb->detached_next = detached_head;
	detached_head = tcb;
	__atomic_add_fetch(&detached_generation, 1, __ATOMIC_RELEASE);
	word_unlock(&detached_lock);
	usync_wake_word(&detached_generation, 1);
}

/* Supports the registry find operation. */
static struct pthread_tcb *
registry_find(
	pthread_t tid)
{
	struct pthread_tcb *tcb;

	word_lock(&registry_lock);

	/* Process each linked entry. */
	for (tcb = tcb_list; tcb != NULL; tcb = tcb->next) {
		/* Handles the tcb condition. */
		if (tcb->tid == tid)
			break;
	}
	word_unlock(&registry_lock);

	/* Returns the computed result. */
	return tcb;
}

/*
 * Finds a thread's control block in the registry, whose lock the caller
 * holds.  Reports NULL for a thread that is not there.
 */
static struct pthread_tcb *
registry_find_locked(
	pthread_t tid)
{
	struct pthread_tcb *tcb;

	/* Walks the registry for the thread. */
	for (tcb = tcb_list; tcb != NULL; tcb = tcb->next) {
		if (tcb->tid == tid)
			break;
	}

	/* The first thread is not in the registry: its block lives as long as the process. */
	if (tcb == NULL && main_attached != 0U && main_tcb.tid == tid)
		tcb = &main_tcb;

	/* Reports the block, or NULL. */
	return tcb;
}

/* Supports the registry remove operation. */
static struct pthread_tcb *
registry_remove(
	pthread_t tid)
{
	struct pthread_tcb **link, *found;

	found = NULL;
	word_lock(&registry_lock);

	/* Process each linked entry. */
	for (link = &tcb_list; *link != NULL; link = &(*link)->next) {
		/* Handles the link condition. */
		if ((*link)->tid == tid) {
			found = *link;
			*link = found->next;
			found->next = NULL;
			break;
		}
	}
	word_unlock(&registry_lock);

	/* Returns the computed result. */
	return found;
}

/* Supports the ensure detached reaper operation. */
static int
ensure_detached_reaper(
	void)
{
	int error;
	sigset_t blocked;
	sigset_t saved;

	error = 0;

	word_lock(&detached_lock);

	/* Handles the detached reaper started condition. */
	if (!detached_reaper_started) {
		detached_reaper_started = 1;

		/*
		 * The reaper is a thread of the library, not of the program.
		 * It starts with every signal blocked, or a process-directed
		 * signal that the program's threads block (to sigwait for it)
		 * is delivered to the reaper and takes its default action
		 * there.  Raw sigprocmask: the mask is all bits, beyond what
		 * the public helpers accept.
		 */
		blocked = ~(sigset_t)0;
		(void)__syscall6(KERN_SYS_sigprocmask, SIG_BLOCK,
				 (uintptr_t)&blocked, (uintptr_t)&saved, 0, 0, 0);
		error = pthread_create(&detached_reaper_tid, NULL,
				       detached_reaper, NULL);
		(void)__syscall6(KERN_SYS_sigprocmask, SIG_SETMASK,
				 (uintptr_t)&saved, 0, 0, 0, 0);

		/* Handles an operation failure. */
		if (error != 0)
			detached_reaper_started = 0;
	}
	word_unlock(&detached_lock);

	/* Returns the computed result. */
	return error;
}

/* Supports the usync wait word absolute operation. */
static int
usync_wait_word_absolute(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *absolute,
	int pshared,
	int cancelable,
	clockid_t clock)
{
	int function_result;
	unsigned flags;

	flags = KERN_USYNC_ABSTIME;

	/* Handles the clock condition. */
	if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
		return EINVAL;

	/* Handles the clock condition. */
	if (clock == CLOCK_REALTIME)
		flags |= KERN_USYNC_CLOCK_REALTIME;

	/* Obtains the usync wait word flags cancelable result. */
	function_result = usync_wait_word_flags_cancelable(address, value, absolute,
						pshared, cancelable, flags);

	/* Returns the computed result. */
	return function_result;
}

/* Takes the next ticket for the sequence of a private condition, with the waiters mark. */
static uint32_t
cond_ticket(
	void)
{
	uint32_t last;

	/* Advances the counter; only the number matters, so no order is asked. */
	last = __atomic_add_fetch(&cond_tickets.last, 1U, __ATOMIC_RELAXED);

	/* The low bits name this ticket; the top bit is the waiters mark. */
	return COND_WAITERS | (last & ~COND_WAITERS);
}

/* Supports the cond wait operation. */
static int
cond_wait(
	pthread_cond_t *c,
	pthread_mutex_t *m,
	const struct timespec *absolute,
	clockid_t clock)
{
	int lock_error;
	uint32_t sequence;
	uint32_t marked;
	int exchanged;
	int pshared;
	int pending;
	int error;

	/* Handles the c availability. */
	if (c == NULL || m == NULL)
		return EINVAL;
	pthread_testcancel();

	/*
	 * Marks the condition as waited on, so that a signal wakes the kernel,
	 * and remembers the marked value.  A mark that is there stays: this
	 * waiter writes nothing.  Once the mutex is free, a broadcast may wake
	 * this thread and the condition be destroyed, so only its address is
	 * used after that.
	 */
	pshared = (int)c->pshared;
	sequence = __atomic_load_n(&c->sequence, __ATOMIC_RELAXED);
	while ((sequence & COND_WAITERS) == 0) {
		/* A shared condition keeps its count; a private one takes a ticket. */
		if (pshared != 0)
			marked = sequence | COND_WAITERS;
		else
			marked = cond_ticket();

		/* Publishes the mark, or reads the word again after another change. */
		exchanged = __atomic_compare_exchange_n(&c->sequence, &sequence, marked, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
		if (exchanged)
			sequence = marked;
	}

	/* Frees the mutex; a signal from now on finds the mark. */
	error = pthread_mutex_unlock(m);

	/* Handles an operation failure. */
	if (error != 0)
		return error;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Handles the absolute availability. */
		if (absolute != NULL) {
			error = usync_wait_word_absolute(
			    &c->sequence, sequence, absolute, pshared,
			    __pthread_cancel_enabled(), clock);
		} else {
			error = usync_wait_word_flags_cancelable(
			    &c->sequence, sequence, NULL, pshared,
			    __pthread_cancel_enabled(), 0);
		}

		/* A sequence that has moved, or whose memory is gone, is a wake. */
		if (error == 0 || error == EAGAIN || error == EFAULT) {
			error = 0;
			break;
		}

		/* Handles an operation failure. */
		if (error != EINTR)
			break;

		/* Handles the cancel pending condition. */
		if (cancel_pending()) {
			/*
 * Do not clear/act on the request until the
			 * condition-wait contract has reacquired the caller's
			 * mutex. */
			error = 0;
			break;
		}

		/*
 * POSIX condition waits do not expose EINTR.  A timed wait
		 * always recomputes from its absolute deadline so caught
		 * signals cannot extend the timeout. */
	}

	lock_error = pthread_mutex_lock(m);

	/* Looks for a cancel request once the mutex is held. */
	pending = 0;
	if (lock_error == 0)
		pending = cancel_pending();

	/*
	 * A cancelled waiter hands the wake on before it ends: POSIX forbids it
	 * to consume a signal while others wait on the condition, and whether a
	 * signal woke this thread cannot be told.  Only the address is used, and
	 * a wake too many only makes a waiter look at its predicate again.  A
	 * request that comes after the look is acted on at the next cancellation
	 * point.
	 */
	if (pending) {
		usync_wake_word_flags(&c->sequence, 1, pshared);
		pthread_testcancel();
	}

	/* Returns the computed result. */
	return error != 0 ? error : lock_error;
}

/* Tells whether a mutex was made robust by its attribute; a missing mutex is not. */
static int
mutex_is_robust(
	const pthread_mutex_t *m)
{
	unsigned kind;

	/* A missing mutex is left to the caller's own check. */
	if (m == NULL)
		return 0;

	/*
	 * The low byte of the robust field is the attribute; the bits above
	 * it count the recursion depth of a robust mutex.
	 */
	kind = m->robust & 0xffU;
	if (kind == (unsigned)PTHREAD_MUTEX_ROBUST)
		return 1;

	/* Any other kind is an ordinary mutex. */
	return 0;
}

/* Supports the cancel pending operation. */
static int
cancel_pending(
	void)
{
	intptr_t pending;
	int enabled;

	/* Handles a process in which nothing was ever cancelled. */
	if (__atomic_load_n(&cancel_requested, __ATOMIC_ACQUIRE) == 0)
		return 0;

	/* A thread that has disabled cancellation acts on no request. */
	enabled = __pthread_cancel_enabled();
	if (!enabled)
		return 0;
	pending = call(KERN_SYS_thread_cancel, 0, KERN_THREAD_CANCEL_TEST,
		       0, 0, 0, 0);

	/* Returns the computed result. */
	return pending > 0;
}

/* Supports the rwlock guard lock operation. */
static void
rwlock_guard_lock(
	pthread_rwlock_t *lock)
{
	uint32_t expected;

	/*
	 * Takes a free guard as held (1); otherwise marks it waited on (2)
	 * and sleeps, so that only an unlock with a sleeper enters the kernel.
	 */
	expected = 0;
	if (__atomic_compare_exchange_n(&lock->guard, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;

	/* Spins briefly for a holder on another CPU, then tries again. */
	lock_spin(&lock->guard);
	expected = 0;
	if (__atomic_compare_exchange_n(&lock->guard, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	while (__atomic_exchange_n(&lock->guard, 2, __ATOMIC_ACQUIRE) != 0) {
		(void)usync_wait_word_flags(&lock->guard, 2, NULL,
					    lock->pshared);
	}
}

/* Supports the rwlock guard unlock operation. */
static void
rwlock_guard_unlock(
	pthread_rwlock_t *lock)
{
	int pshared;

	/* Frees the guard, waking one sleeper only when one may wait. */
	pshared = (int)lock->pshared;
	if (__atomic_exchange_n(&lock->guard, 0, __ATOMIC_RELEASE) == 2)
		usync_wake_word_flags(&lock->guard, 1, pshared);
}

/* Supports the barrier guard lock operation. */
static void
barrier_guard_lock(
	pthread_barrier_t *barrier,
	int pshared)
{
	uint32_t expected;

	/*
	 * Takes a free guard as held (1); otherwise marks it waited on (2)
	 * and sleeps, so that only an unlock with a sleeper enters the kernel.
	 */
	expected = 0;
	if (__atomic_compare_exchange_n(&barrier->guard, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;

	/* Spins briefly for a holder on another CPU, then tries again. */
	lock_spin(&barrier->guard);
	expected = 0;
	if (__atomic_compare_exchange_n(&barrier->guard, &expected, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	while (__atomic_exchange_n(&barrier->guard, 2, __ATOMIC_ACQUIRE) != 0) {
		(void)usync_wait_word_flags(&barrier->guard, 2, NULL,
					    pshared);
	}
}

/* Supports the barrier guard unlock operation. */
static void
barrier_guard_unlock(
	pthread_barrier_t *barrier,
	int pshared)
{
	/* Frees the guard, waking one sleeper only when one may wait. */
	if (__atomic_exchange_n(&barrier->guard, 0, __ATOMIC_RELEASE) == 2)
		usync_wake_word_flags(&barrier->guard, 1, pshared);
}

/* Counts the calling thread out of a barrier: its last access of the memory. */
static void
barrier_leave(
	pthread_barrier_t *barrier,
	int pshared)
{
	unsigned old;

	/* Counts this thread out.  From here on only the address is used. */
	old = __atomic_fetch_sub(&barrier->pshared, BARRIER_INSIDE, __ATOMIC_RELEASE);

	/* Wakes a destroy that waits, when this was the last thread inside. */
	if (old / BARRIER_INSIDE == 1U && (old & BARRIER_DESTROYING) != 0U)
		usync_wake_word_flags(&barrier->pshared, UINT32_MAX, pshared);
}

/* Supports the c11 result operation. */
static int
c11_result(
	int error)
{
	/* Handles an operation failure. */
	if (error == 0)
		return thrd_success;

	/* Handles an operation failure. */
	if (error == ENOMEM || error == EAGAIN)
		return thrd_nomem;

	/* Handles an operation failure. */
	if (error == ETIMEDOUT)
		return thrd_timedout;

	/* Handles an operation failure. */
	if (error == EBUSY)
		return thrd_busy;

	/* Returns the computed result. */
	return thrd_error;
}

/* Supports the detached reaper operation. */
static void *
detached_reaper(
	void *argument)
{
	struct pthread_tcb **link;
	struct pthread_tcb *tcb;
	uint32_t generation;

	(void)argument;

	/* The reaper does not keep a process alive whose program has ended. */
	if (leave_program())
		exit(0);

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/*
		 * Takes a thread that has ended, past those that still run.  The
		 * generation is read first: a thread that ends after it was looked
		 * at changes it, and the wait below returns at once.
		 */
		word_lock(&detached_lock);

		generation =
		    __atomic_load_n(&detached_generation, __ATOMIC_ACQUIRE);
		link = &detached_head;
		while (*link != NULL && __atomic_load_n(&(*link)->ended, __ATOMIC_SEQ_CST) == 0U)
			link = &(*link)->detached_next;
		tcb = *link;
		if (tcb != NULL)
			*link = tcb->detached_next;

		word_unlock(&detached_lock);

		/* Handles the tcb availability. */
		if (tcb == NULL) {
			(void)usync_wait_word(&detached_generation, generation,
					      NULL);
			continue;
		}
		(void)call(KERN_SYS_thread_join, tcb->tid, 0, 0, 0, 0, 0);
		(void)registry_remove(tcb->tid);
		RTLD_CALL(thread_free)(tcb->runtime_tcb);

		/* Handles the tcb condition. */
		if (tcb->owns_stack)
			(void)munmap(tcb->stack, tcb->stack_size);
		free(tcb);
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the thread trampoline operation. */
static void
thread_trampoline(
	void)
{
	struct pthread_tcb *tcb;
	void *result;

	/* Installs the floating-point environment inherited from pthread_create. */
	tcb = self_tcb();
	if (tcb != NULL)
		(void)fesetenv(&tcb->start_environment);

	/* Runs the thread's start routine and exits with its return value. */
	result = tcb != NULL ? tcb->start(tcb->argument) : NULL;
	pthread_exit(result);
}

/* Supports the c11 start operation. */
static void *
c11_start(
	void *argument)
{
	struct c11_start_context *context;
	thrd_start_t function;
	void *function_argument;
	int result;

	context = argument;
	function = context->function;
	function_argument = context->argument;

	free(context);
	result = function(function_argument);

	/* Returns the computed result. */
	return (void *)(intptr_t)result;
}

/*
 * Destruction of thread-local objects with non-trivial destructors.
 *
 * The C++ ABI has a compiler-generated initialiser register each such object
 * here as it is constructed, and expects the registered destructors to run in
 * reverse order when the thread ends.  The list hangs off the thread's control
 * block, so it takes none of the program's keys.  Each thread destroys its own
 * objects when it ends by returning or by pthread_exit(), and the thread that
 * calls exit(), the main thread's return included, destroys its own before any
 * atexit() function or static object's destructor runs.
 *
 * These are the Itanium C++ ABI's names, which every C++ implementation on
 * ELF emits calls to.  Nothing else in the C library uses them.
 */

struct cxa_thread_entry {
	struct cxa_thread_entry *next;
	void (*destructor)(void *);
	void *object;
	/* The loader's hold on the library of the destructor, NULL when none. */
	void *library;
};

static void *cxa_library_hold(const void *address);
static void cxa_library_drop(void *library);

/*
 * Destroys the thread-local objects of the calling thread, the newest first,
 * when it ends or calls exit().
 */
void
__pthread_run_thread_objects(
	void)
{
	struct cxa_thread_entry *entry;
	struct pthread_tcb *tcb;
	void *library;

	/* A thread the library does not know has no objects. */
	tcb = self_tcb();
	if (tcb == NULL)
		return;

	/*
	 * Nothing cancels the thread from here on, whether it has objects or not.
	 * A destructor or an atexit() function that reached a cancellation point
	 * would otherwise turn exit() into the end of this thread alone, or change
	 * the value the thread ends with.
	 */
	tcb->cancel_state = PTHREAD_CANCEL_DISABLE;

	/* Takes the newest off the list, so that no exit() in its destructor runs it again. */
	while (tcb->thread_objects != NULL) {
		entry = tcb->thread_objects;
		tcb->thread_objects = entry->next;
		library = entry->library;
		entry->destructor(entry->object);
		free(entry);

		/* Only now: once released, a dlclose() elsewhere may unmap the destructor's code. */
		cxa_library_drop(library);
	}
}

/*
 * Keeps the shared object that holds an address loaded, and answers what
 * cxa_library_drop() takes to release it, NULL when nothing was held.
 */
static void *
cxa_library_hold(
	const void *address)
{
#if defined(KERN_DYNAMIC_LIBC)
	size_t needed_size;
	void *library;

	/* A loader whose table ends before these entries keeps nothing. */
	needed_size = offsetof(struct __rtld_exports, object_drop) + sizeof(__rtld_exports.object_drop);
	if (__rtld_exports.struct_size < needed_size)
		return NULL;

	/* Asks the loader to keep the object. */
	library = __rtld_exports.object_hold(address);

	/* The hold, or NULL when the object needs none. */
	return library;
#else
	(void)address;

	/* A static program unloads nothing. */
	return NULL;
#endif
}

/* Releases what cxa_library_hold() answered. */
static void
cxa_library_drop(
	void *library)
{
	/* Nothing was held. */
	if (library == NULL)
		return;

#if defined(KERN_DYNAMIC_LIBC)
	/* Lets a later dlclose() unload the object once nothing else keeps it. */
	__rtld_exports.object_drop(library);
#endif
}

/*
 * Registers the destructor of a thread-local object of the calling thread.
 *
 * The handle names the shared object the object belongs to.  The loader is
 * asked to keep that object loaded until the destructor has returned, so that
 * dlclose() cannot unmap code or thread-local storage the destructor uses.
 */
int
__cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *handle)
{
	struct cxa_thread_entry *entry;
	struct pthread_tcb *tcb;
	const void *address;

	/* Rejects a registration with nothing to run. */
	if (destructor == NULL)
		return -1;

	/* Finds the calling thread's list. */
	ensure_main();
	tcb = self_tcb();
	if (tcb == NULL)
		return -1;

	/* Reports an allocation failure to the caller. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL)
		return -1;

	/* Names the library by the handle, or by the destructor without one. */
	address = handle;
	if (address == NULL)
		address = (const void *)(uintptr_t)destructor;

	/* Keeps that library loaded until the destructor has run. */
	entry->library = cxa_library_hold(address);

	/* Pushes onto the front, which makes the run order the reverse. */
	entry->destructor = destructor;
	entry->object = object;
	entry->next = tcb->thread_objects;
	tcb->thread_objects = entry;

	/* Succeeded: the thread's end or its exit() destroys the object. */
	return 0;
}

/* The name a compiler emits when it does not look for the _impl form. */
int
__cxa_thread_atexit(void (*destructor)(void *), void *object, void *handle)
{
	/* Returns the computed result. */
	return __cxa_thread_atexit_impl(destructor, object, handle);
}

/*
 * Waits a little, in user space, for a held lock word to become free.
 */
static void
lock_spin(
	volatile uint32_t *word)
{
	unsigned count;

	/* Looks again until the word is free or the budget is spent. */
	for (count = 0; count < __libc_lock_spin; count++) {
		if (__atomic_load_n(word, __ATOMIC_RELAXED) == 0)
			return;
#if defined(__x86_64__) || defined(__i386__)
		__asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__) || defined(__arm__)
		__asm__ volatile("yield" ::: "memory");
#elif defined(__riscv)
		/*
		 * The pause hint is a fence encoding, so a hart without the
		 * Zihintpause extension runs it as an ordinary fence.
		 */
		__asm__ volatile("pause" ::: "memory");
#endif
	}
}

