/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests how libc counts the threads of a program, over the host's threads.
 *
 * The end of the last thread is an exit(0), so a thread that is counted twice,
 * or taken out twice, either keeps the end of the process from being cleaned up
 * or ends the process under a thread that still runs.  pthread_create(),
 * pthread_exit(), pthread_detach(), the thread that joins detached threads,
 * fork() and _Fork() are cut out of the C library by the shell script beside
 * this file and included here.  The kernel's threads are the host's, and exit()
 * is a stand-in that writes its status to a record.
 *
 * Every case runs in a process of its own that has a few seconds to end, and
 * passes when exit() has been called once, with the record the case wants.
 */

#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* How long a case may take, in steps of ten milliseconds. */
#define CASE_STEPS		1000

/* The most threads a case makes. */
#define TEST_THREADS_MAX	16

/* The library's limits, as the included functions name them. */
#define THREAD_STACK_SIZE	(1024U * 1024U)
#undef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN	65536U

/* The system calls the included functions make. */
enum {
	KERN_SYS_thread_exit = 1,
	KERN_SYS_thread_create,
	KERN_SYS_thread_join,
	KERN_SYS_sigprocmask,
	KERN_SYS_fork
};

/*
 * One cleanup handler of a thread; no case pushes any.
 */
struct __pthread_cleanup {
	void (*routine)(void *);
	void *argument;
	struct __pthread_cleanup *previous;
};

struct __rtld_tcb;

/*
 * The members of a thread's control block that the included functions use.
 */
struct pthread_tcb {
	unsigned long tid;
	void *stack;
	size_t stack_size;
	void *usable_stack;
	size_t usable_stack_size;
	size_t guard_size;
	struct sched_param schedparam;
	void *(*start)(void *);
	void *argument;
	struct __pthread_cleanup *cleanup;
	unsigned detached;
	unsigned ended;
	unsigned owns_stack;
	struct pthread_tcb *next;
	struct pthread_tcb *detached_next;
	struct __rtld_tcb *runtime_tcb;
};

/*
 * The library's attributes of a thread.
 */
struct zed_attributes {
	void *stackaddr;
	size_t stacksize;
	size_t guardsize;
	struct sched_param schedparam;
	int stackset;
	int detachstate;
};

/*
 * What the C library calls on its way through the included functions.
 */
static struct pthread_tcb *self_tcb(void);
static void ensure_main(void);
static void run_destructors(struct pthread_tcb *tcb);
static int leave_program(void);
static void registry_add_locked(struct pthread_tcb *tcb);
static struct pthread_tcb *registry_find(unsigned long tid);
static struct pthread_tcb *registry_remove(unsigned long tid);
static void detached_enqueue(struct pthread_tcb *tcb);
static int ensure_detached_reaper(void);
static void *detached_reaper(void *argument);
static void thread_trampoline(void);
static void word_lock(volatile uint32_t *word);
static void word_unlock(volatile uint32_t *word);
static int usync_wait_word(volatile uint32_t *address, uint32_t value, const struct timespec *timeout);
static void usync_wake_word(volatile uint32_t *address, unsigned count);
static int test_thread_alloc(void *tcb, struct __rtld_tcb **runtime);
static void test_thread_free(struct __rtld_tcb *runtime);
static intptr_t test_call(int number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t f);
static void test_heap_thread_exit(void);
static void test_exit(int status) __attribute__((__noreturn__));
static void alarm_fork_child(void);
static void timezone_acquire(void) {}
static void timezone_release(void) {}
void __libc_atomic_fork_prepare(void);
void __libc_atomic_fork_parent(void);
void __libc_atomic_fork_child(void);
extern void __pthread_fork_prepare(void) __attribute__((weak));
extern void __pthread_fork_parent(void) __attribute__((weak));
extern void __pthread_fork_child(void) __attribute__((weak));
extern void __libc_sigev_fork_child(void) __attribute__((weak));
extern void __stdlib_fork_prepare(void) __attribute__((weak));
extern void __stdlib_fork_parent(void) __attribute__((weak));
extern void __stdlib_fork_child(void) __attribute__((weak));
extern void __account_thread_exit(void) __attribute__((weak));
extern unsigned __libc_threads_created(void) __attribute__((weak));
extern void __random_fork_lock(void) __attribute__((weak));
extern void __random_fork_unlock(void) __attribute__((weak));
extern void __random48_fork_lock(void) __attribute__((weak));
extern void __random48_fork_unlock(void) __attribute__((weak));
extern void __locale_fork_lock(void) __attribute__((weak));
extern void __locale_fork_unlock(void) __attribute__((weak));
extern void __resolver_fork_lock(void) __attribute__((weak));
extern void __resolver_fork_unlock(void) __attribute__((weak));
extern void __resolver_fork_child(void) __attribute__((weak));

int zed_create(unsigned long *result, const struct zed_attributes *attributes, void *(*start)(void *), void *argument);
void zed_thread_exit(void *value) __attribute__((__noreturn__));
int zed_detach(unsigned long thread);
pid_t zed_fork(void);
pid_t zed_Fork(void);

/* The library's state that the included functions share. */
static struct pthread_tcb main_tcb;
static struct pthread_tcb *tcb_list;
static volatile uint32_t threads_created;
static volatile uint32_t registry_lock;
static volatile uint32_t detached_lock;
static volatile uint32_t detached_generation;
static struct pthread_tcb *detached_head;
static unsigned long detached_reaper_tid;
static unsigned detached_reaper_started;
static volatile uint32_t __libc_program_threads = 1U;

/* The host's C library has names and types of its own for these. */
#define pthread_create		zed_create
#define pthread_exit		zed_thread_exit
#define pthread_detach		zed_detach
#define pthread_attr_t		struct zed_attributes
#define pthread_t		unsigned long
#define sigset_t		uint64_t
#define fork			zed_fork
#define _Fork			zed_Fork
#define exit(status)		test_exit(status)
#define RTLD_CALL(name)		test_##name
#define __libc_heap_thread_exit() test_heap_thread_exit()
#define __syscall6(number, a, b, c, d, e, f)	test_call(number, a, b, c, d, f)
#define call(number, a, b, c, d, e, f)		test_call(number, a, b, c, d, f)
#include SECTION_INC
#undef pthread_create
#undef pthread_exit
#undef pthread_detach
#undef pthread_attr_t
#undef pthread_t
#undef sigset_t
#undef fork
#undef _Fork
#undef exit
#undef call

/* The name of the running case, what it has done so far and what it has to do. */
static const char *case_name;
static char record[256];
static pthread_mutex_t record_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *wanted;
static int failures;

/* The control block of the calling thread. */
static _Thread_local struct pthread_tcb *own_tcb;

/* The host's threads that stand for the kernel's; a thread's number is its place from 1. */
static pthread_t threads[TEST_THREADS_MAX];
static int thread_count;

/* How many threads of the kernel have ended. */
static volatile int threads_ended;

/* Makes the kernel refuse new threads. */
static volatile int creation_fails;

/* How many threads must have ended before the thread that joins others may start. */
static volatile int reaper_delay;

/* Holds pthread_detach() after it has marked the thread, until the thread is freed or time is up. */
static volatile int detach_waits;
static volatile int blocks_freed;

/* Holds the kernel's answer to a creation until the thread has detached itself, or time is up. */
static volatile int answer_waits;
static volatile int self_detached;

/* Holds the creator after it has registered the thread, until the thread is freed or time is up. */
static volatile int creator_waits;

/* Lets a thread end just before the thread that joins others goes to sleep. */
static volatile int sleep_waits;

/* Makes the kernel refuse the thread that joins others. */
static volatile int reaper_fails;

/* What a thread that detaches itself is to be told. */
static int self_detach_error;

/* Raises the signal once in the calling thread after it has left the count. */
static _Thread_local int signal_at_end;

/* What exit() runs once, NULL for nothing. */
static void (*exit_handler)(void);

/* Posted to let a waiting thread of a case go on. */
static sem_t go_on;

/* Adds a word to the record. */
static void
note(
	const char *word)
{
	size_t length;

	pthread_mutex_lock(&record_lock);
	length = strlen(record);
	snprintf(record + length, sizeof(record) - length, "%s%s", length == 0 ? "" : " ", word);
	pthread_mutex_unlock(&record_lock);
}

/* Records a failed check of the running case. */
static void
check(
	int ok,
	const char *what)
{
	if (!ok) {
		printf("FAIL: %s: %s\n", case_name, what);
		failures++;
	}
}

/* Sleeps for some milliseconds. */
static void
sleep_for(
	long milliseconds)
{
	struct timespec length;

	length.tv_sec = 0;
	length.tv_nsec = milliseconds * 1000000L;
	(void)nanosleep(&length, NULL);
}

/* Waits until a number of threads have ended; gives up after some seconds. */
static void
wait_ended(
	int count)
{
	int i;

	for (i = 0; i < 500 && threads_ended < count; i++)
		sleep_for(10L);
	check(threads_ended >= count, "the threads have ended");
}

/* The calling thread's control block. */
static struct pthread_tcb *
self_tcb(
	void)
{
	return own_tcb;
}

/* Gives the main thread its control block. */
static void
ensure_main(
	void)
{
	if (own_tcb == NULL)
		own_tcb = &main_tcb;
}

/* No case has a key or a thread-local object. */
static void
run_destructors(
	struct pthread_tcb *tcb)
{
	(void)tcb;
}

/* Takes a lock. */
static void
word_lock(
	volatile uint32_t *word)
{
	while (__atomic_exchange_n(word, 1U, __ATOMIC_ACQUIRE) != 0U)
		sleep_for(1L);
}

/* Gives a lock back; pthread_detach() may be held here for a while. */
static void
word_unlock(
	volatile uint32_t *word)
{
	int i;

	__atomic_store_n(word, 0U, __ATOMIC_RELEASE);
	if (word != &registry_lock || own_tcb != &main_tcb)
		return;

	/* The new thread is known: it runs to its end before its creator goes on. */
	if (creator_waits) {
		creator_waits = 0;
		sem_post(&go_on);
		for (i = 0; i < 30 && blocks_freed == 0; i++)
			sleep_for(10L);
	}
	if (detach_waits != 1)
		return;
	if (tcb_list == NULL || (!tcb_list->detached && (tcb_list->next == NULL || !tcb_list->next->detached)))
		return;

	/* The thread is marked: it ends now, and is freed if it is queued already. */
	detach_waits = 2;
	sem_post(&go_on);
	wait_ended(1);
	for (i = 0; i < 30 && blocks_freed == 0; i++)
		sleep_for(10L);
}

/* Waits until a word has another value. */
static int
usync_wait_word(
	volatile uint32_t *address,
	uint32_t value,
	const struct timespec *timeout)
{
	if (sleep_waits) {
		sleep_waits = 0;
		sem_post(&go_on);
		wait_ended(1);
	}

	return (int)syscall(SYS_futex, address, FUTEX_WAIT_PRIVATE, value, timeout, NULL, 0);
}

/* Wakes those who wait for a word. */
static void
usync_wake_word(
	volatile uint32_t *address,
	unsigned count)
{
	(void)syscall(SYS_futex, address, FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0);
}

/* The runtime's block of a thread is its control block here. */
static int
test_thread_alloc(
	void *tcb,
	struct __rtld_tcb **runtime)
{
	*runtime = tcb;
	return 0;
}

/* Counts the thread as freed; the control block goes right after this. */
static void
test_thread_free(
	struct __rtld_tcb *runtime)
{
	(void)runtime;
	if (creation_fails)
		return;
	blocks_freed++;
}

/* Only its address is used. */
static void
thread_trampoline(
	void)
{
}

/* A thread of the kernel: it runs the start function and ends as the library ends it. */
static void *
thread_begin(
	void *argument)
{
	void *value;

	own_tcb = argument;
	if (own_tcb->start == detached_reaper && reaper_delay != 0)
		wait_ended(reaper_delay);
	value = own_tcb->start(own_tcb->argument);
	zed_thread_exit(value);
}

/* Makes a thread, or refuses. */
static intptr_t
create_thread(
	void *tcb,
	unsigned long *tid)
{
	int place;
	int error;
	int i;

	/* Refuses as a kernel without memory does. */
	if (creation_fails || (reaper_fails && ((struct pthread_tcb *)tcb)->start == detached_reaper)) {
		errno = ENOMEM;
		return -1;
	}

	/* Reports the thread's number before it runs. */
	place = __atomic_fetch_add(&thread_count, 1, __ATOMIC_ACQ_REL);
	*tid = (unsigned long)place + 1UL;
	error = pthread_create(&threads[place], NULL, thread_begin, tcb);
	check(error == 0, "a thread of the host");

	/* The new thread runs before its creator hears of it. */
	if (answer_waits) {
		answer_waits = 0;
		for (i = 0; i < 30 && self_detached == 0; i++)
			sleep_for(10L);
	}

	return 0;
}

/* Changes the calling thread's signal mask, given as the library's 64 bits. */
static void
change_mask(
	int operation,
	const uint64_t *set,
	uint64_t *old)
{
	sigset_t host_set;
	sigset_t host_old;
	int signo;

	/* Changes the host's mask. */
	sigemptyset(&host_set);
	for (signo = 1; signo < 32; signo++) {
		if ((*set >> (signo - 1) & 1U) != 0U)
			sigaddset(&host_set, signo);
	}
	pthread_sigmask(operation, &host_set, &host_old);

	/* Reports the old one. */
	if (old == NULL)
		return;
	*old = 0U;
	for (signo = 1; signo < 32; signo++) {
		if (sigismember(&host_old, signo) == 1)
			*old |= (uint64_t)1U << (signo - 1);
	}
}

/* Stands for the kernel. */
static intptr_t
test_call(
	int number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t f)
{
	pid_t child;

	switch (number) {
	case KERN_SYS_thread_exit:
		(void)__atomic_add_fetch(&threads_ended, 1, __ATOMIC_ACQ_REL);
		pthread_exit((void *)a);
	case KERN_SYS_thread_create:
		return create_thread((void *)d, (unsigned long *)f);
	case KERN_SYS_thread_join:
		pthread_join(threads[a - 1U], NULL);
		return 0;
	case KERN_SYS_sigprocmask:
		change_mask((int)a, (const uint64_t *)b, (uint64_t *)c);
		return 0;
	case KERN_SYS_fork:
		fflush(stdout);
		child = fork();
		return child;
	default:
		check(0, "a known system call");
		return -1;
	}
}

/* The last thing a thread that is not the last one does before the kernel ends it. */
static void
test_heap_thread_exit(
	void)
{
	if (signal_at_end) {
		signal_at_end = 0;
		raise(SIGUSR1);
	}
}

/* Stands for exit(): the end of the case. */
static void
test_exit(
	int status)
{
	void (*handler)(void);
	char word[16];

	/* The handler runs once, as those of atexit() do. */
	handler = exit_handler;
	exit_handler = NULL;
	if (handler != NULL)
		handler();

	/* Holds the record against the wanted one. */
	snprintf(word, sizeof(word), "exit%d", status);
	note(word);
	if (strcmp(record, wanted) != 0) {
		printf("FAIL: %s: wanted '%s', got '%s'\n", case_name, wanted, record);
		failures++;
	}
	fflush(stdout);
	_exit(failures != 0);
}

/* The host's exit: every thread has ended, and none of them called the library's. */
static void
ended_without_exit(
	void)
{
	printf("FAIL: %s: the process ended without exit(), after '%s'\n", case_name, record);
	fflush(stdout);
	_exit(1);
}

/* No case has a timer or an atomic runtime's lock. */
static void
alarm_fork_child(
	void)
{
}

/* Nothing is held. */
void
__libc_atomic_fork_prepare(
	void)
{
}

/* Nothing is given back. */
void
__libc_atomic_fork_parent(
	void)
{
}

/* Nor in the child. */
void
__libc_atomic_fork_child(
	void)
{
}

/* A thread that waits until it may go on. */
static void *
body_wait(
	void *argument)
{
	int result;

	do {
		result = sem_wait(&go_on);
	} while (result != 0);
	note("thread");
	return argument;
}

/* A thread that does nothing. */
static void *
body_nothing(
	void *argument)
{
	return argument;
}

/* A thread that ends after the main thread. */
static void *
body_after_main(
	void *argument)
{
	wait_ended(1);
	note("thread");
	return argument;
}

/* A handler that ends its thread. */
static void
handler_ends(
	int signo)
{
	(void)signo;
	zed_thread_exit(NULL);
}

/* A thread that a signal finds at its very end. */
static void *
body_signal(
	void *argument)
{
	signal(SIGUSR1, handler_ends);
	signal_at_end = 1;
	return argument;
}

/* Starts a thread of the program. */
static unsigned long
start(
	void *(*body)(void *))
{
	unsigned long thread;
	int error;

	thread = 0UL;
	error = zed_create(&thread, NULL, body, NULL);
	check(error == 0, "a creation");

	return thread;
}

/* The main thread ends before another, whose end is the end of the process. */
static void
case_two(
	void)
{
	wanted = "main thread exit0";
	(void)start(body_after_main);
	note("main");
	zed_thread_exit(NULL);
}

/* The main thread is the last of several. */
static void
case_main_last(
	void)
{
	wanted = "main exit0";
	(void)start(body_nothing);
	(void)start(body_nothing);
	wait_ended(2);
	note("main");
	zed_thread_exit(NULL);
}

/* A thread that could not be created is not waited for. */
static void
case_failed_creation(
	void)
{
	unsigned long thread;
	int error;

	wanted = "main thread exit0";
	(void)start(body_after_main);
	creation_fails = 1;
	error = zed_create(&thread, NULL, body_nothing, NULL);
	check(error == EAGAIN, "the error of a refused creation");
	creation_fails = 0;
	note("main");
	zed_thread_exit(NULL);
}

/* Nor does it end the process while the only thread runs. */
static void
case_failed_creation_alone(
	void)
{
	unsigned long thread;
	int error;

	wanted = "main exit0";
	creation_fails = 1;
	error = zed_create(&thread, NULL, body_nothing, NULL);
	check(error == EAGAIN, "the error of a refused creation");
	error = zed_create(&thread, NULL, body_nothing, NULL);
	check(error == EAGAIN, "the error of the next one");
	note("main");
	zed_thread_exit(NULL);
}

/* The child has one thread, whatever the parent had. */
static void
fork_case(
	pid_t (*make_child)(void))
{
	pid_t child;
	int status;

	(void)start(body_wait);
	(void)start(body_wait);
	child = make_child();
	if (child == 0) {
		wanted = "child exit0";
		note("child");
		zed_thread_exit(NULL);
	}

	/* The child's status tells how it went; the parent has not lost a thread. */
	status = -1;
	check(child > 0, "a child");
	(void)waitpid(child, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the child's end");
	check(__libc_program_threads == 3U, "the parent's threads");
	wanted = "main exit3";
	note("main");
	test_exit(3);
}

/* The child of fork(). */
static void
case_fork(
	void)
{
	fork_case(zed_fork);
}

/* The child of _Fork(). */
static void
case_Fork(
	void)
{
	fork_case(zed_Fork);
}

/* The thread that joins detached threads does not keep the process alive. */
static void
case_detached(
	void)
{
	unsigned long thread;
	int error;

	wanted = "main thread exit0";
	thread = start(body_after_main);
	error = zed_detach(thread);
	check(error == 0, "a detachment");
	note("main");
	zed_thread_exit(NULL);
}

/* That thread ends the process itself when it starts after all others have ended. */
static void
case_late_reaper(
	void)
{
	unsigned long thread;
	int error;

	wanted = "main exit0";
	reaper_delay = 2;
	thread = start(body_nothing);
	error = zed_detach(thread);
	check(error == 0, "a detachment");
	note("main");
	zed_thread_exit(NULL);
}

/* A detached thread is freed, whether it ends before pthread_detach() returns or not. */
static void
case_detach_ending(
	void)
{
	unsigned long thread;
	int error;
	int i;

	wanted = "thread main exit0";
	thread = start(body_wait);
	detach_waits = 1;
	error = zed_detach(thread);
	check(error == 0, "a detachment");
	check(detach_waits == 2, "the thread ended meanwhile");
	for (i = 0; i < 500 && blocks_freed == 0; i++)
		sleep_for(10L);
	check(blocks_freed == 1, "the thread is freed once");
	note("main");
	zed_thread_exit(NULL);
}

/* Waits until a number of threads have been freed, and no more. */
static void
wait_freed(
	int count)
{
	int i;

	for (i = 0; i < 500 && blocks_freed < count; i++)
		sleep_for(10L);
	sleep_for(20L);
	check(blocks_freed == count, "the threads that have ended are freed once");
}

/* Detached threads are freed as they end, whatever a detached one before them does. */
static void
case_detached_behind_running(
	void)
{
	unsigned long thread;
	int error;
	int i;

	wanted = "running thread main exit0";
	thread = start(body_wait);
	error = zed_detach(thread);
	check(error == 0, "the detachment of a thread that goes on");
	sleep_for(50L);

	/* The later ones end and go while the first one runs. */
	for (i = 0; i < 5; i++) {
		thread = start(body_nothing);
		error = zed_detach(thread);
		check(error == 0, "a detachment");
	}
	wait_freed(5);
	note("running");

	/* Then the first one goes as well. */
	sem_post(&go_on);
	wait_freed(6);
	note("main");
	zed_thread_exit(NULL);
}

/* A detached thread that ends when the joining thread has just looked at it is freed. */
static void
case_end_before_sleep(
	void)
{
	unsigned long thread;
	int error;

	wanted = "thread main exit0";
	(void)ensure_detached_reaper();
	sleep_for(50L);
	thread = start(body_wait);
	sleep_waits = 1;
	error = zed_detach(thread);
	check(error == 0, "a detachment");
	wait_freed(1);
	note("main");
	zed_thread_exit(NULL);
}

/* A thread that detaches itself. */
static void *
body_detach_self(
	void *argument)
{
	int error;

	error = zed_detach(own_tcb->tid);
	check(error == self_detach_error, "the answer to a thread that detaches itself");
	self_detached = 1;
	note("thread");
	return argument;
}

/* A thread that detaches itself when it may go on. */
static void *
body_wait_detach_self(
	void *argument)
{
	int result;

	do {
		result = sem_wait(&go_on);
	} while (result != 0);
	return body_detach_self(argument);
}

/* A thread can detach itself before its creator has heard of it. */
static void
case_self_detach_first(
	void)
{
	unsigned long thread;

	wanted = "thread main exit0";
	answer_waits = 1;
	thread = start(body_detach_self);
	check(thread != 0UL, "the thread's number");
	wait_freed(1);
	note("main");
	zed_thread_exit(NULL);
}

/* A thread that has detached itself may be gone before its creation returns. */
static void
case_self_detach_gone(
	void)
{
	unsigned long thread;

	wanted = "thread main exit0";
	creator_waits = 1;
	thread = start(body_wait_detach_self);
	check(thread != 0UL, "the thread's number");
	wait_freed(1);
	note("main");
	zed_thread_exit(NULL);
}

/* A thread that is created detached is so from its start, and is freed once. */
static void
case_created_detached(
	void)
{
	struct zed_attributes attributes;
	unsigned long thread;
	int error;

	wanted = "thread main exit0";
	memset(&attributes, 0, sizeof(attributes));
	attributes.detachstate = PTHREAD_CREATE_DETACHED;
	self_detach_error = EINVAL;
	(void)ensure_detached_reaper();
	creator_waits = 1;
	thread = 0UL;
	error = zed_create(&thread, &attributes, body_wait_detach_self, NULL);
	check(error == 0, "a creation");
	check(thread != 0UL, "the thread's number");
	wait_freed(1);
	note("main");
	zed_thread_exit(NULL);
}

/* A creation that reports an error has made no thread. */
static void
case_created_detached_fails(
	void)
{
	struct zed_attributes attributes;
	unsigned long thread;
	int error;

	wanted = "main exit0";
	memset(&attributes, 0, sizeof(attributes));
	attributes.detachstate = PTHREAD_CREATE_DETACHED;
	reaper_fails = 1;
	error = zed_create(&thread, &attributes, body_after_main, NULL);
	check(error == EAGAIN, "the error of a refused creation");
	check(thread_count == 0, "no thread was made");
	note("main");
	zed_thread_exit(NULL);
}

/* A signal whose handler ends the thread takes it out of the count only once. */
static void
case_signal_at_end(
	void)
{
	wanted = "main exit0";
	(void)start(body_signal);
	wait_ended(1);
	check(__libc_program_threads == 1U, "only the main thread is left");
	note("main");
	zed_thread_exit(NULL);
}

/* A handler that tells it has run. */
static void
handler_note(
	int signo)
{
	(void)signo;
	note("signal");
}

/* A function of atexit() that takes a signal. */
static void
exit_raise(
	void)
{
	raise(SIGUSR1);
}

/* The functions of atexit() have the signal mask of the thread that ended. */
static void
case_mask_at_exit(
	void)
{
	wanted = "signal exit0";
	signal(SIGUSR1, handler_note);
	exit_handler = exit_raise;
	zed_thread_exit(NULL);
}

/* Runs a case in a process of its own; reports whether it passed. */
static int
run_case(
	const char *name,
	void (*body)(void))
{
	pid_t child;
	pid_t ended;
	int status;
	int i;

	/* The child runs the case, whose end is always a call of exit(), in a group of its own. */
	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("FAIL: cannot start a process\n");
		return 0;
	}
	if (child == 0) {
		(void)setpgid(0, 0);
		case_name = name;
		atexit(ended_without_exit);
		ensure_main();
		body();
		_exit(1);
	}

	/* Waits for it, but not for ever. */
	ended = 0;
	for (i = 0; i < CASE_STEPS && ended == 0; i++) {
		ended = waitpid(child, &status, WNOHANG);
		if (ended == 0)
			sleep_for(10L);
	}
	if (ended == 0) {
		(void)kill(-child, SIGKILL);
		(void)waitpid(child, &status, 0);
		printf("FAIL: %s: the process never ended\n", name);
		return 0;
	}

	/* A case that dies has failed as well, and may leave a child of its own. */
	if (ended != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		(void)kill(-child, SIGKILL);
		printf("FAIL: %s\n", name);
		return 0;
	}

	/* Succeeded: the process ended by exit() as the case wants. */
	return 1;
}

int
main(
	void)
{
	static const struct {
		const char *name;
		void (*body)(void);
	} cases[] = {
		{ "a thread after the main thread", case_two },
		{ "the main thread after others", case_main_last },
		{ "a creation that fails", case_failed_creation },
		{ "a creation that fails in the only thread", case_failed_creation_alone },
		{ "the child of fork()", case_fork },
		{ "the child of _Fork()", case_Fork },
		{ "a detached thread", case_detached },
		{ "a detached thread joined late", case_late_reaper },
		{ "a thread that ends while it is detached", case_detach_ending },
		{ "detached threads behind one that runs", case_detached_behind_running },
		{ "a thread that ends as the other goes to sleep", case_end_before_sleep },
		{ "a thread that detaches itself at once", case_self_detach_first },
		{ "a thread gone before its creation returns", case_self_detach_gone },
		{ "a thread created detached", case_created_detached },
		{ "a detached creation that fails", case_created_detached_fails },
		{ "a signal at the end of a thread", case_signal_at_end },
		{ "the signal mask at exit()", case_mask_at_exit },
	};
	size_t i;
	int passed;
	int failed;

	/* Runs every case, whatever became of the ones before. */
	sem_init(&go_on, 0, 0);
	failed = 0;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		passed = run_case(cases[i].name, cases[i].body);
		if (!passed)
			failed++;
	}

	/* The line to read. */
	printf("libc-thread-count-host-test: %s, %d of %d cases\n", failed == 0 ? "PASS" : "FAIL", (int)i - failed, (int)i);
	return failed != 0;
}
