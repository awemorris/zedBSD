/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the registration of thread-local destructors of libc, and what runs
 * them when a thread or the process ends, over the host's C library.
 *
 * The registration, the thread-specific keys, pthread_exit(), exit() and
 * quick_exit() are cut out of the C library by the shell script beside this
 * file and included here.  The control block of a thread, the loader's table,
 * the lists of exit handlers and the end of the process are stand-ins that
 * write what they are asked to a record.  Every case runs in a process of its
 * own, because some of them end it, and holds the record against the one it
 * wants.  Built without KERN_DYNAMIC_LIBC the loader is never asked.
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
#include <sys/wait.h>
#include <unistd.h>

/* The table the C library asks the loader through, as its own header lays it out. */
#include "include/libc/rtld-abi.h"

/* How many keys a process has here: few, so that a case can take them all. */
#define KEY_MAX	4U

/* How many times the end of a thread looks at its keys, as in the library. */
#define DESTRUCTOR_ITERATIONS	4U

/* The system calls the included functions make, and what they ask of the cancellation. */
#define KERN_SYS_thread_exit		1
#define KERN_SYS_thread_cancel		2
#define KERN_SYS_sigprocmask		3
#define KERN_THREAD_CANCEL_CLEAR	2U

/* The most holds one case takes. */
#define TEST_HOLDS_MAX	8

/*
 * One cleanup handler of a thread; no case pushes any.
 */
struct __pthread_cleanup {
	struct __pthread_cleanup *previous;
	void (*routine)(void *);
	void *argument;
};

struct cxa_thread_entry;

/*
 * The members of a thread's control block that the included functions use.
 */
struct pthread_tcb {
	const void *keys[KEY_MAX];
	struct __pthread_cleanup *cleanup;
	struct cxa_thread_entry *thread_objects;
	int cancel_state;
	unsigned detached;
	unsigned ended;
};

/*
 * What the C library calls on its way through the included functions.
 */
static struct pthread_tcb *self_tcb(void);
static void ensure_main(void);
static void word_lock(volatile uint32_t *word);
static void word_unlock(volatile uint32_t *word);
static void test_heap_thread_exit(void);
static void usync_wake_word(volatile uint32_t *address, unsigned count);
static intptr_t test_syscall(int number, uintptr_t value);
static intptr_t test_cancel(int number, uintptr_t request);
static void *test_malloc(size_t size);
static void test_flush(void);
static void test_end(int status) __attribute__((__noreturn__));
void __libc_run_exit_handlers(void);
void __libc_run_quick_exit_handlers(void);
void __pthread_run_thread_objects(void) __attribute__((weak));
void __account_thread_exit(void) __attribute__((weak));
static int leave_program(void);

/* The host's C library has names of its own for these. */
#define pthread_key_create		zed_key_create
#define pthread_key_delete		zed_key_delete
#define pthread_setspecific		zed_setspecific
#define pthread_getspecific		zed_getspecific
#define pthread_exit			zed_pthread_exit
#define pthread_testcancel		zed_testcancel
#define exit				zed_exit
#define quick_exit			zed_quick_exit
#define __cxa_thread_atexit_impl	zed_thread_atexit_impl
#define __cxa_thread_atexit		zed_thread_atexit
#define sigset_t			uint64_t

int zed_key_create(pthread_key_t *key, void (*destructor)(void *));
int zed_key_delete(pthread_key_t key);
int zed_setspecific(pthread_key_t key, const void *value);
void *zed_getspecific(pthread_key_t key);
void zed_pthread_exit(void *value) __attribute__((__noreturn__));
void zed_testcancel(void);
void zed_exit(int status) __attribute__((__noreturn__));
void zed_quick_exit(int status) __attribute__((__noreturn__));
int zed_thread_atexit_impl(void (*destructor)(void *), void *object, void *handle);
int zed_thread_atexit(void (*destructor)(void *), void *object, void *handle);

/* The destructors of the keys, as in the library, and the lock over them. */
static void (*key_destructor[KEY_MAX])(void *);
static volatile uint32_t key_lock;

/* Whether the process has cancelled a thread, as in the library. */
static volatile uint32_t cancel_requested;

/* How many threads of the program have not ended, as in the library. */
static volatile uint32_t __libc_program_threads = 1U;

/* What the thread that joins detached threads waits for; no case detaches one. */
static volatile uint32_t detached_generation;

#if defined(KERN_DYNAMIC_LIBC)
static void *test_object_hold(const void *address);
static void test_object_drop(void *held);
static void test_process_fini(void);

/*
 * The stand-in for the loader's table; a case shortens struct_size.  The shell
 * script points the uses of the table's members here.
 */
static struct __rtld_exports test_exports = {
	.struct_size = sizeof(struct __rtld_exports),
	.process_fini = test_process_fini,
	.object_hold = test_object_hold,
	.object_drop = test_object_drop,
};
#else
static void static_process_fini(void);
#endif

#define malloc(size)				test_malloc(size)
#define fflush(stream)				(test_flush(), 0)
#define _exit(status)				test_end(status)
#define _Exit(status)				test_end(status)
#define __libc_heap_thread_exit()		test_heap_thread_exit()
#define __syscall6(number, a, b, c, d, e, f)	((void)(b), (void)(c), test_syscall(number, a))
#define call(number, a, b, c, d, e, f)		test_cancel(number, b)
#include SECTION_INC
#undef malloc
#undef fflush
#undef _exit
#undef _Exit
#undef pthread_exit
#undef exit
#undef sigset_t

/* What the running case has been asked to do, words separated by a space. */
static char record[512];

/* The record a case wants when it ends the process itself, NULL before it is known. */
static const char *wanted_at_end;

/* The control block of the main thread, and that of the calling thread. */
static struct pthread_tcb main_tcb;
static _Thread_local struct pthread_tcb *own_tcb;

/* A cancellation of the calling thread that has not been acted upon. */
static _Thread_local int cancel_waits;

/* Posted when the main thread has ended before another, which waits for it. */
static sem_t main_left;

/* Posted when a thread of the library serves it. */
static sem_t library_serves;

/* Whether a thread waits for that. */
static int thread_stays;

/* Leaves the calling thread without a control block. */
static int control_block_missing;

/* Makes the allocation of one registration fail. */
static int malloc_fails;

/* What the stand-in for the exit handlers runs once, NULL for nothing. */
static void (*exit_handler)(void);

#if defined(KERN_DYNAMIC_LIBC)
/* The addresses the holds were asked for, and how many holds were taken. */
static const void *held_addresses[TEST_HOLDS_MAX];
static unsigned hold_count;

/* Makes the loader answer that nothing has to be released. */
static int hold_refuses;

/* The tokens the stand-in loader hands out, one for each hold. */
static char tokens[TEST_HOLDS_MAX];
#endif

/* Stands for the dso handle of a library. */
static char library_handle;

/* The name of the running case, and how many of its checks have failed. */
static const char *case_name;
static int failures;

/* Adds a word to the record. */
static void
note(
	const char *word)
{
	size_t length;

	length = strlen(record);
	snprintf(record + length, sizeof(record) - length, "%s%s", length == 0 ? "" : " ", word);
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

/* Checks the record against the one wanted. */
static void
check_record(
	const char *wanted)
{
	if (strcmp(record, wanted) != 0) {
		printf("FAIL: %s: wanted '%s', got '%s'\n", case_name, wanted, record);
		failures++;
	}
}

/* Picks the record wanted with a loader or without one. */
static const char *
pick(
	const char *dynamic,
	const char *static_build)
{
#if defined(KERN_DYNAMIC_LIBC)
	(void)static_build;
	return dynamic;
#else
	(void)dynamic;
	return static_build;
#endif
}

/* The calling thread's control block. */
static struct pthread_tcb *
self_tcb(
	void)
{
	return own_tcb;
}

/* Gives the main thread its control block, as the library does on first use. */
static void
ensure_main(
	void)
{
	if (own_tcb == NULL && !control_block_missing)
		own_tcb = &main_tcb;
}

/* No case has two threads at the keys at once. */
static void
word_lock(
	volatile uint32_t *word)
{
	*word = 1U;
}

/* Lets the keys go. */
static void
word_unlock(
	volatile uint32_t *word)
{
	*word = 0U;
}

/* Wakes nobody. */
static void
usync_wake_word(
	volatile uint32_t *address,
	unsigned count)
{
	(void)address;
	(void)count;
}

/* Gives back nothing. */
static void
test_heap_thread_exit(
	void)
{
}

/* Ends the calling thread; the main thread may only go when another one stays. */
static intptr_t
test_syscall(
	int number,
	uintptr_t value)
{
	/* No case has a signal. */
	if (number == KERN_SYS_sigprocmask)
		return 0;

	/* Ends the thread. */
	check(number == KERN_SYS_thread_exit, "the call that ends a thread");
	if (own_tcb == &main_tcb) {
		note("left");
		if (!thread_stays)
			test_end((int)value);
		sem_post(&main_left);
	}
	pthread_exit((void *)value);
}

/* Takes the cancellation that waits for the calling thread. */
static intptr_t
test_cancel(
	int number,
	uintptr_t request)
{
	int waits;

	check(number == KERN_SYS_thread_cancel && request == KERN_THREAD_CANCEL_CLEAR,
	      "the call that takes a cancellation");
	waits = cancel_waits;
	cancel_waits = 0;

	return waits;
}

/* Records that the streams are flushed. */
static void
test_flush(
	void)
{
	note("flush");
}

/* Ends the process: the last word of the record, which is then checked. */
static void
test_end(
	int status)
{
	char word[16];

	snprintf(word, sizeof(word), "end%d", status);
	note(word);
	if (wanted_at_end == NULL) {
		check(0, "the process ended");
	} else {
		check_record(wanted_at_end);
	}
	fflush(stdout);
	_exit(failures != 0);
}

/* Stands for the atexit() functions and the destructors of static objects. */
void
__libc_run_exit_handlers(
	void)
{
	void (*handler)(void);

	note("handlers");
	handler = exit_handler;
	exit_handler = NULL;
	if (handler != NULL)
		handler();
}

/* Stands for the at_quick_exit() functions. */
void
__libc_run_quick_exit_handlers(
	void)
{
	note("quick");
}

#if defined(KERN_DYNAMIC_LIBC)
/* Stands for the destructors the loader runs. */
static void
test_process_fini(
	void)
{
	note("fini");
}

/* Takes a hold as the loader would, and records it. */
static void *
test_object_hold(
	const void *address)
{
	note("hold");
	held_addresses[hold_count] = address;
	hold_count++;
	if (hold_refuses)
		return NULL;

	return &tokens[hold_count - 1];
}

/* Records the release of a hold by the number it was taken under, from 1. */
static void
test_object_drop(
	void *held)
{
	char word[16];

	snprintf(word, sizeof(word), "drop%d", (int)((char *)held - tokens) + 1);
	note(word);
}
#else
/* Stands for the fini table of a static program. */
static void
static_process_fini(
	void)
{
	note("fini");
}
#endif

/* Allocates, or fails for the case that asks for it. */
static void *
test_malloc(
	size_t size)
{
	void *block;

	if (malloc_fails)
		return NULL;
	block = malloc(size);

	return block;
}

/* A destructor that records the digit of its object. */
static void
destroy(
	void *object)
{
	char word[8];

	snprintf(word, sizeof(word), "d%s", (const char *)object);
	note(word);
}

/* Registers an object with a destructor of the library. */
static void
add(
	void (*destructor)(void *),
	const char *object)
{
	int error;

	error = zed_thread_atexit_impl(destructor, (void *)(uintptr_t)object, &library_handle);
	check(error == 0, "a registration");
}

/* A destructor that registers the object "9" while it runs. */
static void
destroy_and_register(
	void *object)
{
	destroy(object);
	add(destroy, "9");
}

/* A destructor that ends the process. */
static void
destroy_and_exit(
	void *object)
{
	destroy(object);
	zed_exit(5);
}

/* An exit handler that ends the process again. */
static void
exit_again(
	void)
{
	zed_exit(4);
}

/* The destructor of a key, which records the value it is given. */
static void
key_destroy(
	void *value)
{
	char word[8];

	snprintf(word, sizeof(word), "k%s", (const char *)value);
	note(word);
}

/* The destructor of a key that uses a thread-local object for the first time. */
static void
key_destroy_and_register(
	void *value)
{
	key_destroy(value);
	add(destroy, "9");
}

/* A destructor that comes by a cancellation point. */
static void
destroy_and_test(
	void *object)
{
	destroy(object);
	zed_testcancel();
}

/* An exit handler that comes by a cancellation point. */
static void
handler_test(
	void)
{
	zed_testcancel();
	note("handled");
}

/* The destructor of a key that comes by a cancellation point. */
static void
key_destroy_and_test(
	void *value)
{
	key_destroy(value);
	zed_testcancel();
}

/* Leaves the calling thread with a cancellation it has not acted upon. */
static void
cancel_self(
	void)
{
	ensure_main();
	cancel_requested = 1U;
	cancel_waits = 1;
}

/* Gives the calling thread a value of a new key. */
static void
add_key(
	void (*destructor)(void *),
	const char *value)
{
	pthread_key_t key;
	int error;

	error = zed_key_create(&key, destructor);
	check(error == 0, "a key");
	error = zed_setspecific(key, value);
	check(error == 0, "the value of a key");
}

/* The body of a thread: gives it a control block, runs the case's part and ends it. */
static void *
thread_start(
	void *argument)
{
	struct pthread_tcb tcb;
	void (*body)(void);

	memset(&tcb, 0, sizeof(tcb));
	own_tcb = &tcb;
	*(void **)&body = argument;
	body();
	zed_pthread_exit(NULL);
}

/* Runs a part of a case in a thread of its own, waits for its end and checks its value. */
static void
run_thread(
	void (*body)(void))
{
	pthread_t thread;
	void *value;
	int error;

	(void)__atomic_add_fetch(&__libc_program_threads, 1U, __ATOMIC_ACQ_REL);
	error = pthread_create(&thread, NULL, thread_start, *(void **)&body);
	if (error != 0) {
		printf("FAIL: cannot start a thread\n");
		_exit(1);
	}
	value = &thread;
	pthread_join(thread, &value);
	check(value == NULL, "the value a thread ends with");
}

/* Starts a part of a case in a thread that stays when the main thread has ended. */
static void
start_staying(
	void (*body)(void))
{
	pthread_t thread;
	int error;

	thread_stays = 1;
	(void)__atomic_add_fetch(&__libc_program_threads, 1U, __ATOMIC_ACQ_REL);
	error = pthread_create(&thread, NULL, thread_start, *(void **)&body);
	check(error == 0, "a thread");
}

/* Registers two objects, and marks in the record where the thread stops registering. */
static void
register_two(
	void)
{
	add(destroy, "1");
	check(zed_thread_atexit(destroy, (void *)(uintptr_t)"2", &library_handle) == 0, "second registration");
	note("|");
}

/* Registers one object without a handle. */
static void
register_without_handle(
	void)
{
	check(zed_thread_atexit_impl(destroy, (void *)(uintptr_t)"1", NULL) == 0, "registration without a handle");
}

/* Registers one object. */
static void
register_one(
	void)
{
	add(destroy, "1");
}

/* Registers an object, then one whose destructor registers another. */
static void
register_from_destructor(
	void)
{
	add(destroy, "1");
	add(destroy_and_register, "2");
}

/* A registration that fails. */
static void
register_that_fails(
	void)
{
	int result;

	result = zed_thread_atexit_impl(destroy, (void *)(uintptr_t)"1", &library_handle);
	check(result == -1, "a registration that cannot be kept reports -1");
}

/* Registers an object and gives a key a value. */
static void
register_with_key(
	void)
{
	add_key(key_destroy, "1");
	add(destroy, "1");
}

/* Gives a key whose destructor registers an object a value. */
static void
register_from_key(
	void)
{
	add_key(key_destroy_and_register, "1");
}

/* The value the case below gives each key. */
static const char *const key_values[KEY_MAX] = { "0", "1", "2", "3" };

/* Takes every key with a value for each, and then registers an object. */
static void
register_with_every_key(
	void)
{
	pthread_key_t key;
	unsigned i;
	int error;

	/* Takes every key. */
	for (i = 0; i < KEY_MAX; i++)
		add_key(key_destroy, key_values[i]);
	error = zed_key_create(&key, key_destroy);
	check(error == EAGAIN, "no key is left");

	/* The registration touches none of them. */
	register_one();
	for (i = 0; i < KEY_MAX; i++)
		check(zed_getspecific(i) == key_values[i], "a key keeps its value");
}

/* Ends with a cancellation waiting, an object and the value of a key. */
static void
register_and_cancel(
	void)
{
	add_key(key_destroy_and_test, "1");
	add(destroy, "1");
	add(destroy_and_test, "2");
	cancel_self();
}

/* Waits until the main thread has ended. */
static void
wait_main(
	void)
{
	int result;

	do {
		result = sem_wait(&main_left);
	} while (result != 0);
}

/* Stays until the main thread has ended, and ends the process with an object. */
static void
exit_after_main(
	void)
{
	wait_main();
	add(destroy, "3");
	zed_exit(6);
}

/* Stays until the main thread has ended, and then ends itself with an object. */
static void
end_after_main(
	void)
{
	wait_main();
	add(destroy, "3");
}

/* A thread of the library that serves until the process ends. */
static void
serve(
	void)
{
	check(leave_program() == 0, "another thread is left");
	sem_post(&library_serves);
	for (;;)
		pause();
}

/* A thread of the library that starts to serve once the main thread has ended. */
static void
serve_after_main(
	void)
{
	wait_main();
	if (leave_program())
		zed_exit(0);
	note("serves");
}

/* An exit handler that runs a thread to its end. */
static void
handler_thread(
	void)
{
	run_thread(register_one);
	note("handled");
}

/* An exit handler that ends its thread. */
static void
handler_leaves(
	void)
{
	zed_pthread_exit(NULL);
}

/* Ends the process from a thread that has an object. */
static void
exit_from_thread(
	void)
{
	add(destroy, "2");
	zed_exit(0);
}

/* The destructors run in the reverse order, each before its release. */
static void
case_two(
	void)
{
	run_thread(register_two);
	check_record(pick("hold hold | d2 drop2 d1 drop1", "| d2 d1"));
}

/* Without a handle the destructor's address names the library. */
static void
case_without_handle(
	void)
{
	run_thread(register_without_handle);
	check_record(pick("hold d1 drop1", "d1"));
#if defined(KERN_DYNAMIC_LIBC)
	check(held_addresses[0] == (const void *)(uintptr_t)destroy, "the destructor's address is held");
#endif
}

/* With a handle its address is held. */
static void
case_with_handle(
	void)
{
	run_thread(register_one);
	check_record(pick("hold d1 drop1", "d1"));
#if defined(KERN_DYNAMIC_LIBC)
	check(held_addresses[0] == &library_handle, "the handle is held");
#endif
}

/* A failed allocation takes no hold. */
static void
case_no_memory(
	void)
{
	malloc_fails = 1;
	run_thread(register_that_fails);
	check_record("");
}

/* A thread the library does not know keeps nothing. */
static void
case_no_control_block(
	void)
{
	control_block_missing = 1;
	register_that_fails();
	check_record("");
}

#if defined(KERN_DYNAMIC_LIBC)
/* A library that needs no hold is not released, and the destructor runs. */
static void
case_no_hold(
	void)
{
	hold_refuses = 1;
	run_thread(register_one);
	check_record("hold d1");
}

/* A table that ends before object_hold is not asked. */
static void
case_old_table(
	void)
{
	test_exports.struct_size = offsetof(struct __rtld_exports, object_hold);
	run_thread(register_one);
	check_record("d1");
}

/* Nor is one that ends inside object_drop. */
static void
case_cut_table(
	void)
{
	test_exports.struct_size = offsetof(struct __rtld_exports, object_drop) + sizeof(test_exports.object_drop) - 1;
	run_thread(register_one);
	check_record("d1");
}
#endif

/* An object a destructor makes goes before the ones made earlier. */
static void
case_from_destructor(
	void)
{
	run_thread(register_from_destructor);
	check_record(pick("hold hold d2 hold drop2 d9 drop3 d1 drop1", "d2 d9 d1"));
}

/* The objects go while the thread still has the values of its keys. */
static void
case_before_keys(
	void)
{
	run_thread(register_with_key);
	check_record(pick("hold d1 drop1 k1", "d1 k1"));
}

/* An object made by the destructor of a key is destroyed too. */
static void
case_from_key(
	void)
{
	run_thread(register_from_key);
	check_record(pick("k1 hold d9 drop1", "k1 d9"));
}

/* A process that has used every key registers, and its keys keep their values. */
static void
case_no_key_left(
	void)
{
	run_thread(register_with_every_key);
	check_record(pick("hold d1 drop1 k0 k1 k2 k3", "d1 k0 k1 k2 k3"));
}

/* A cancellation that waits when a thread ends does not change how it ends. */
static void
case_cancel_at_thread_end(
	void)
{
	run_thread(register_and_cancel);
	check_record(pick("hold hold d2 drop2 d1 drop1 k1", "d2 d1 k1"));
}

/* Nor does it stop exit(), whose destructors and handlers come by a cancellation point. */
static void
case_cancel_at_exit(
	void)
{
	add(destroy, "1");
	add(destroy_and_test, "2");
	cancel_self();
	exit_handler = handler_test;
	wanted_at_end = pick("hold hold d2 drop2 d1 drop1 handlers handled fini flush end3",
	    "d2 d1 handlers handled fini flush end3");
	zed_exit(3);
}

/* That holds for a thread without an object too. */
static void
case_cancel_at_exit_without_objects(
	void)
{
	cancel_self();
	exit_handler = handler_test;
	wanted_at_end = "handlers handled fini flush end3";
	zed_exit(3);
}

/* exit() destroys the caller's objects before the static ones, and runs no key. */
static void
case_exit(
	void)
{
	add_key(key_destroy, "1");
	register_two();
	wanted_at_end = pick("hold hold | d2 drop2 d1 drop1 handlers fini flush end3", "| d2 d1 handlers fini flush end3");
	zed_exit(3);
}

/* exit() of a program without such an object goes on as before. */
static void
case_exit_without_objects(
	void)
{
	control_block_missing = 1;
	wanted_at_end = "handlers fini flush end3";
	zed_exit(3);
}

/* An exit handler that calls exit() does not destroy the objects again. */
static void
case_exit_in_handler(
	void)
{
	register_one();
	exit_handler = exit_again;
	wanted_at_end = pick("hold d1 drop1 handlers handlers fini flush end4", "d1 handlers handlers fini flush end4");
	zed_exit(3);
}

/* A destructor that calls exit() leaves the older objects to that call. */
static void
case_exit_in_destructor(
	void)
{
	add(destroy, "1");
	add(destroy_and_exit, "2");
	wanted_at_end = pick("hold hold d2 d1 drop1 handlers fini flush end5", "d2 d1 handlers fini flush end5");
	zed_exit(3);
}

/* exit() destroys the objects of the thread that calls it and of no other. */
static void
case_exit_from_thread(
	void)
{
	add(destroy, "1");
	wanted_at_end = pick("hold hold d2 drop2 handlers fini flush end0", "d2 handlers fini flush end0");
	run_thread(exit_from_thread);
}

/* pthread_exit() of the main thread destroys its objects; the rest waits for the end of the process. */
static void
case_main_thread_ends(
	void)
{
	/* Another thread stays, and ends the process once the main thread has gone. */
	start_staying(exit_after_main);

	/* The main thread ends first. */
	register_two();
	wanted_at_end = pick("hold hold | d2 drop2 d1 drop1 left hold d3 drop3 handlers fini flush end6",
	    "| d2 d1 left d3 handlers fini flush end6");
	zed_pthread_exit(NULL);
}

/* The end of the only thread is an exit(0), whatever its value. */
static void
case_only_thread_ends(
	void)
{
	add_key(key_destroy, "1");
	register_two();
	wanted_at_end = pick("hold hold | d2 drop2 d1 drop1 k1 handlers fini flush end0", "| d2 d1 k1 handlers fini flush end0");
	zed_pthread_exit((void *)(uintptr_t)77U);
}

/* So is the end of the last of two. */
static void
case_last_thread_ends(
	void)
{
	start_staying(end_after_main);
	register_two();
	wanted_at_end = pick("hold hold | d2 drop2 d1 drop1 left hold d3 drop3 handlers fini flush end0",
	    "| d2 d1 left d3 handlers fini flush end0");
	zed_pthread_exit(NULL);
}

/* A thread that serves the library does not count. */
static void
case_library_thread(
	void)
{
	int result;

	start_staying(serve);
	do {
		result = sem_wait(&library_serves);
	} while (result != 0);
	wanted_at_end = "handlers fini flush end0";
	zed_pthread_exit(NULL);
}

/* One that starts to serve after the program's last thread has ended ends the process. */
static void
case_late_library_thread(
	void)
{
	ensure_main();
	start_staying(serve_after_main);
	wanted_at_end = "left handlers fini flush end0";
	zed_pthread_exit(NULL);
}

/* A thread of an exit handler is not the last one. */
static void
case_thread_in_handler(
	void)
{
	exit_handler = handler_thread;
	wanted_at_end = pick("handlers hold d1 drop1 handled fini flush end0", "handlers d1 handled fini flush end0");
	zed_pthread_exit(NULL);
}

/* An exit handler that ends the last thread goes on with the rest. */
static void
case_pthread_exit_in_handler(
	void)
{
	exit_handler = handler_leaves;
	wanted_at_end = "handlers handlers fini flush end0";
	zed_pthread_exit(NULL);
}

/* quick_exit() destroys nothing. */
static void
case_quick_exit(
	void)
{
	register_one();
	wanted_at_end = pick("hold quick end6", "quick end6");
	zed_quick_exit(6);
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

	/* The child runs the case and tells how it went by its status. */
	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("FAIL: cannot start a process\n");
		return 0;
	}
	if (child == 0) {
		case_name = name;
		body();
		check(wanted_at_end == NULL, "the process did not end");
		fflush(stdout);
		_exit(failures != 0);
	}

	/* A case that dies has failed as well. */
	ended = waitpid(child, &status, 0);
	if (ended != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: %s\n", name);
		return 0;
	}

	/* Succeeded: every check of the case held. */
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
		{ "two registrations", case_two },
		{ "a registration without a handle", case_without_handle },
		{ "a registration with a handle", case_with_handle },
		{ "a failed allocation", case_no_memory },
		{ "a thread without a control block", case_no_control_block },
#if defined(KERN_DYNAMIC_LIBC)
		{ "no hold to release", case_no_hold },
		{ "a table that ends before object_hold", case_old_table },
		{ "a table that ends inside object_drop", case_cut_table },
#endif
		{ "a registration from a destructor", case_from_destructor },
		{ "objects before keys", case_before_keys },
		{ "a registration from the destructor of a key", case_from_key },
		{ "no key left", case_no_key_left },
		{ "a cancellation at the end of a thread", case_cancel_at_thread_end },
		{ "exit()", case_exit },
		{ "exit() without objects", case_exit_without_objects },
		{ "exit() in an exit handler", case_exit_in_handler },
		{ "exit() in a destructor", case_exit_in_destructor },
		{ "exit() from a thread", case_exit_from_thread },
		{ "a cancellation at exit()", case_cancel_at_exit },
		{ "a cancellation at exit() without objects", case_cancel_at_exit_without_objects },
		{ "pthread_exit() of the main thread", case_main_thread_ends },
		{ "the end of the only thread", case_only_thread_ends },
		{ "the end of the last thread", case_last_thread_ends },
		{ "a thread of the library", case_library_thread },
		{ "a thread of the library that starts late", case_late_library_thread },
		{ "a thread in an exit handler", case_thread_in_handler },
		{ "pthread_exit() in an exit handler", case_pthread_exit_in_handler },
		{ "quick_exit()", case_quick_exit },
	};
	size_t i;
	int passed;
	int failed;

	/* Every case has the semaphores as they are here. */
	sem_init(&main_left, 0, 0);
	sem_init(&library_serves, 0, 0);

	/* Runs every case, whatever became of the ones before. */
	failed = 0;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		passed = run_case(cases[i].name, cases[i].body);
		if (!passed)
			failed++;
	}

#if defined(KERN_DYNAMIC_LIBC)
	printf("%s: the dynamic C library, %d of %d cases\n", failed == 0 ? "PASS" : "FAIL", (int)i - failed, (int)i);
#else
	printf("%s: the static C library, %d of %d cases\n", failed == 0 ? "PASS" : "FAIL", (int)i - failed, (int)i);
#endif
	return failed != 0;
}
