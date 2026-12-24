/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs, on a real system, what the end of a thread and of a process has to
 * clean up: the destructors of thread-local objects, the values of keys, the
 * functions of atexit(), the destructors of static objects and the streams.
 *
 *   libc-thread-exit-hw-test          the cases the system has to pass
 *   libc-thread-exit-hw-test last     what the end of the last thread does after
 *                                     the main thread has called pthread_exit()
 *
 * libthreadexit1.so and libthreadexit2.so, built from
 * tests/libc-thread-exit-hw-lib.c with a small and a large LIBRARY_SIZE, have to
 * be in the directory of the program.  tests/libc-thread-exit-hw-test.sh builds
 * all three.
 *
 * Every case runs in a process of its own that has a few seconds to end, and
 * writes a letter for each step to its standard output.  One line is printed
 * for a case, and the last line is "libc-thread-exit: PASS n of n" or
 * "libc-thread-exit: FAIL n of m"; the status is 0 only for PASS.  Uses no
 * network, no graphics and no file but the two libraries.
 *
 * The letters: a digit is a thread-local object, k the value of a key, a an
 * atexit() function, f a static object, o the text left in a stream, q an
 * at_quick_exit() function and j a joined thread.
 *
 * The program has no zedBSD-specific call, so it runs on any system with the
 * ELF C++ ABI's registration functions.
 */

#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long a case may take before it counts as stuck. */
#define CASE_MILLISECONDS	5000

/* How often the case of a process that ends among ending threads runs, and its threads. */
#define RACE_ROUNDS		100
#define RACE_THREADS		8

/* How often a library is opened and closed, and how often one is replaced. */
#define LIBRARY_ROUNDS		200
#define REPLACE_ROUNDS		200

/* The most keys a case looks for. */
#define KEYS_MAX		4096

/*
 * What some cases write, and the status of one.  The GNU C library leaves an
 * object made by the destructor of a key, and the main thread's objects when
 * that thread ends before others, and lets a cancellation end the thread inside
 * exit(), so a run on such a host wants less.  Nor does it go on
 * when an atexit() function of the last thread starts a thread or ends, or count
 * the one thread of a child of _Fork(), so those cases are not run there.
 */
#if defined(__linux__)
#define WANTED_ADD_IN_KEY	"kj"
#define WANTED_LAST_THREAD	"3afo"
#define WANTED_CANCEL		"afo"
#define WANTED_CANCEL_STATUS	0
#else
#define WANTED_ADD_IN_KEY	"k9j"
#define WANTED_LAST_THREAD	"13afo"
#define WANTED_CANCEL		"1afo"
#define WANTED_CANCEL_STATUS	3
#endif

/* The registrations a C++ compiler calls, for a thread-local and a static object. */
extern int __cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *handle);
extern int __cxa_atexit(void (*destructor)(void *), void *object, void *handle);
extern void *__dso_handle;

/*
 * One case: its body, run in the case's own process, whose return is the return
 * from main(), and the output and the status it has to end with.
 */
struct exit_case {
	const char *name;
	int (*body)(void);
	const char *wanted;
	int status;
	int rounds;
	int last;
};

/* The directory of the program, with its slash, and the round of a repeated case. */
static char directory[PATH_MAX];
static int round_number;

/* The lock and the condition of the flags below, which threads of a case wait for. */
static pthread_mutex_t flag_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t flag_changed = PTHREAD_COND_INITIALIZER;
static int thread_ready;
static int thread_may_end;

/* How many objects of a library were destroyed, and how many of them were not whole. */
static int destroyed;
static int damaged;

/* The functions of the open library, for the threads of a case. */
static int (*library_touch)(void (*report)(int));
static int (*library_peek)(void);

/* How many values of keys were destroyed as they should be. */
static int key_values;

/* The key of the cases that need one. */
static pthread_key_t key;

/* Writes a text at once, past the streams. */
static void
put(
	const char *text)
{
	ssize_t written;

	written = write(STDOUT_FILENO, text, strlen(text));
	(void)written;
}

/* Destroys an object that names itself. */
static void
destroy(
	void *object)
{
	put(object);
}

/* Destroys an object, and makes a new one meanwhile. */
static void
destroy_and_add(
	void *object)
{
	put(object);
	(void)__cxa_thread_atexit_impl(destroy, "9", &__dso_handle);
}

/* Destroys an object and ends the process. */
static void
destroy_and_exit(
	void *object)
{
	put(object);
	exit(5);
}

/* Destroys the value of a key and ends the process. */
static void
key_and_exit(
	void *value)
{
	put(value);
	exit(4);
}

/* Destroys the value of a key and makes an object. */
static void
key_and_add(
	void *value)
{
	put(value);
	(void)__cxa_thread_atexit_impl(destroy, "9", &__dso_handle);
}

/* Makes a thread-local object of the calling thread. */
static void
add(
	void (*destructor)(void *),
	char *name)
{
	int error;

	error = __cxa_thread_atexit_impl(destructor, name, &__dso_handle);
	if (error != 0)
		put("[not registered]");
}

/* An atexit() function. */
static void
at_exit(
	void)
{
	put("a");
}

/* An atexit() function that ends the process again. */
static void
at_exit_again(
	void)
{
	put("a");
	exit(4);
}

/* An at_quick_exit() function. */
static void
at_quick(
	void)
{
	put("q");
}

/* Registers what the end of the process has to do, and leaves a text in a stream. */
static void
prepare_exit(
	void (*function)(void))
{
	(void)__cxa_atexit(destroy, "f", &__dso_handle);
	(void)atexit(function);
	printf("o");
}

/* Sets a flag and wakes who waits for it. */
static void
set_flag(
	int *flag,
	int value)
{
	pthread_mutex_lock(&flag_lock);
	*flag = value;
	pthread_cond_broadcast(&flag_changed);
	pthread_mutex_unlock(&flag_lock);
}

/* Waits until a flag is set. */
static void
wait_flag(
	int *flag)
{
	pthread_mutex_lock(&flag_lock);
	while (!*flag)
		pthread_cond_wait(&flag_changed, &flag_lock);
	pthread_mutex_unlock(&flag_lock);
}

/* Sleeps for a number of microseconds below a second. */
static void
pause_for(
	long microseconds)
{
	struct timespec length;

	length.tv_sec = 0;
	length.tv_nsec = microseconds * 1000L;
	(void)nanosleep(&length, NULL);
}

/* Starts a thread, or ends the case. */
static pthread_t
start(
	void *(*body)(void *))
{
	pthread_t thread;
	int error;

	error = pthread_create(&thread, NULL, body, NULL);
	if (error != 0) {
		put("[no thread]");
		_exit(9);
	}

	return thread;
}

/* Runs a thread to its end. */
static void
run(
	void *(*body)(void *))
{
	pthread_t thread;

	thread = start(body);
	(void)pthread_join(thread, NULL);
	put("j");
}

/* The return from main() destroys the objects, then runs the rest in its order. */
static int
case_return(
	void)
{
	prepare_exit(at_exit);
	(void)pthread_key_create(&key, destroy);
	(void)pthread_setspecific(key, "k");
	add(destroy, "1");
	add(destroy, "2");
	return 3;
}

/* exit() does the same. */
static int
case_exit(
	void)
{
	(void)case_return();
	exit(3);
}

/* An atexit() function that calls exit() leaves nothing out and repeats nothing. */
static int
case_exit_in_handler(
	void)
{
	prepare_exit(at_exit_again);
	add(destroy, "1");
	return 3;
}

/* So does a destructor. */
static int
case_exit_in_destructor(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	add(destroy_and_exit, "2");
	return 3;
}

/* A thread with an object that ends the process. */
static void *
thread_exits(
	void *argument)
{
	add(destroy, "3");
	exit(6);
	return argument;
}

/* exit() destroys the objects of the thread that calls it only. */
static int
case_exit_in_thread(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	(void)start(thread_exits);
	(void)pause();
	return 9;
}

/* A cancellation that waits for the caller of exit() does not stop it. */
static int
case_cancel_in_exit(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");

	/* The cancellation is asked for while it is disabled, so it waits. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	(void)pthread_cancel(pthread_self());
	(void)pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
	exit(3);
}

/* A thread with an object and the value of a key. */
static void *
thread_exits_in_key(
	void *argument)
{
	(void)pthread_setspecific(key, "k");
	add(destroy, "1");
	return argument;
}

/* The destructor of a key ends the process, once the thread's object is gone. */
static int
case_exit_in_key(
	void)
{
	prepare_exit(at_exit);
	(void)pthread_key_create(&key, key_and_exit);
	(void)start(thread_exits_in_key);
	(void)pause();
	return 9;
}

/* The child of a fork() has the objects of the thread that called it. */
static int
case_fork(
	void)
{
	pid_t child;

	(void)atexit(at_exit);
	add(destroy, "1");
	child = fork();
	if (child < 0)
		return 9;
	if (child == 0)
		exit(0);
	(void)waitpid(child, NULL, 0);
	return 0;
}

/* A thread with two objects and the value of a key. */
static void *
thread_two(
	void *argument)
{
	(void)pthread_setspecific(key, "k");
	add(destroy, "1");
	add(destroy, "2");
	return argument;
}

/* The end of a thread destroys its objects, the newest first, then the keys' values. */
static int
case_thread(
	void)
{
	(void)pthread_key_create(&key, destroy);
	run(thread_two);
	return 0;
}

/* A thread whose newest object makes another when it is destroyed. */
static void *
thread_adds(
	void *argument)
{
	add(destroy, "1");
	add(destroy_and_add, "2");
	return argument;
}

/* An object made by a destructor goes before the older ones. */
static int
case_add_in_destructor(
	void)
{
	run(thread_adds);
	return 0;
}

/* A thread with the value of a key alone. */
static void *
thread_key(
	void *argument)
{
	(void)pthread_setspecific(key, "k");
	return argument;
}

/* An object made by the destructor of a key is destroyed. */
static int
case_add_in_key(
	void)
{
	(void)pthread_key_create(&key, key_and_add);
	run(thread_key);
	return 0;
}

/* Every key of the process, each with a value that is its own place here. */
static pthread_key_t keys[KEYS_MAX];
static int key_count;

/* Counts a value that is one of ours. */
static void
key_value_destroy(
	void *value)
{
	pthread_key_t *place;

	place = value;
	if (place >= keys && place < keys + key_count)
		key_values++;
}

/* A thread with a value in every key, which makes its first object. */
static void *
thread_all_keys(
	void *argument)
{
	int i;

	for (i = 0; i < key_count; i++)
		(void)pthread_setspecific(keys[i], &keys[i]);
	add(destroy, "1");
	for (i = 0; i < key_count; i++) {
		if (pthread_getspecific(keys[i]) != &keys[i])
			put("[value changed]");
	}
	return argument;
}

/* With no key left an object is still kept, and no value of a key is touched. */
static int
case_no_key_left(
	void)
{
	int error;

	/* Takes every key there is. */
	error = 0;
	while (error == 0 && key_count < KEYS_MAX) {
		error = pthread_key_create(&keys[key_count], key_value_destroy);
		if (error == 0)
			key_count++;
	}

	/* Runs the thread and compares what its end destroyed. */
	run(thread_all_keys);
	if (error == EAGAIN && key_values == key_count) {
		put(" every value");
	} else {
		put(" [values lost]");
	}

	return 0;
}

/* quick_exit() destroys nothing. */
static int
case_quick_exit(
	void)
{
	prepare_exit(at_exit);
	(void)at_quick_exit(at_quick);
	add(destroy, "1");
	quick_exit(7);
}

/* Nor does _exit(). */
static int
case_immediate_exit(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	_exit(8);
}

/* Counts an object of a library. */
static void
count_destroyed(
	int whole)
{
	pthread_mutex_lock(&flag_lock);
	destroyed++;
	if (!whole)
		damaged++;
	pthread_mutex_unlock(&flag_lock);
}

/* Tells of the object of a library by a letter. */
static void
tell_destroyed(
	int whole)
{
	put(whole ? "1" : "[damaged]");
}

/* Opens a library of the program's directory with more flags, NULL when that fails. */
static void *
open_library(
	const char *name,
	int flags)
{
	char path[PATH_MAX + 32];
	void *library;

	(void)snprintf(path, sizeof(path), "%s%s", directory, name);
	library = dlopen(path, RTLD_NOW | flags);

	return library;
}

/* Opens a library and looks its functions up, or ends the case. */
static void *
need_library(
	const char *name)
{
	void *library;

	library = open_library(name, 0);
	if (library == NULL) {
		put("[cannot open ");
		put(name);
		put("]");
		_exit(9);
	}
	*(void **)&library_touch = dlsym(library, "touch");
	*(void **)&library_peek = dlsym(library, "peek");

	return library;
}

/* A thread that makes an object of the library and ends when it may. */
static void *
thread_touches(
	void *argument)
{
	int error;

	error = library_touch(count_destroyed);
	if (error != 0)
		put("[not registered]");
	set_flag(&thread_ready, 1);
	wait_flag(&thread_may_end);
	return argument;
}

/* A library closed before or after the end of a thread with an object of it. */
static int
case_library(
	void)
{
	pthread_t thread;
	void *library;
	int i;

	for (i = 0; i < LIBRARY_ROUNDS; i++) {
		/* The thread has its object. */
		library = need_library(i % 4 < 2 ? "libthreadexit1.so" : "libthreadexit2.so");
		thread_ready = 0;
		thread_may_end = 0;
		thread = start(thread_touches);
		wait_flag(&thread_ready);

		/* In every other round the library is closed under it. */
		if (i % 2 == 0)
			(void)dlclose(library);
		set_flag(&thread_may_end, 1);
		(void)pthread_join(thread, NULL);
		if (i % 2 != 0)
			(void)dlclose(library);
	}

	/* What a thread kept goes with the next dlclose() of all. */
	(void)dlclose(need_library("libthreadexit1.so"));
	(void)dlclose(need_library("libthreadexit2.so"));
	put(destroyed == LIBRARY_ROUNDS && damaged == 0 ? "all" : "[objects lost]");
	put(open_library("libthreadexit1.so", RTLD_NOLOAD) == NULL ? " gone" : " [1 stays]");
	put(open_library("libthreadexit2.so", RTLD_NOLOAD) == NULL ? " gone" : " [2 stays]");
	return 0;
}

/* The main thread's object of a closed library is destroyed at the end. */
static int
case_library_at_exit(
	void)
{
	void *library;

	prepare_exit(at_exit);
	library = need_library("libthreadexit1.so");
	(void)library_touch(tell_destroyed);
	(void)dlclose(library);
	return 0;
}

/* A thread that uses the storage of the library and ends. */
static void *
thread_peeks(
	void *argument)
{
	int fresh;

	fresh = library_peek();
	if (!fresh)
		put("[damaged]");
	set_flag(&thread_ready, 1);
	return argument;
}

/* The thread whose end thread_joins() waits for. */
static pthread_t peeking;

/* Frees that thread, storage and all, while the library is replaced. */
static void *
thread_joins(
	void *argument)
{
	(void)pthread_join(peeking, NULL);
	return argument;
}

/* A library is replaced by one of another size while a thread that used it is freed. */
static int
case_replace(
	void)
{
	static const char *const names[2] = { "libthreadexit1.so", "libthreadexit2.so" };
	pthread_t joiner;
	void *library;
	void *next;
	int i;

	for (i = 0; i < REPLACE_ROUNDS; i++) {
		/* The thread has used the library. */
		library = need_library(names[i % 2]);
		thread_ready = 0;
		peeking = start(thread_peeks);
		wait_flag(&thread_ready);

		/* Another thread frees it while the libraries change places. */
		joiner = start(thread_joins);
		pause_for(i % 8 * 10L);
		(void)dlclose(library);
		next = need_library(names[1 - i % 2]);
		if (!library_peek())
			put("[damaged]");
		(void)pthread_join(joiner, NULL);
		(void)dlclose(next);
	}
	put("replaced");
	return 0;
}

/* A thread that keeps ending: it makes objects and ends after a short while. */
static void *
thread_races(
	void *argument)
{
	(void)library_touch(count_destroyed);
	(void)__cxa_thread_atexit_impl(free, malloc(100), &__dso_handle);
	pause_for((long)(round_number * 37 % 11) * 20L);
	return argument;
}

/* The process ends while threads end. */
static int
case_race(
	void)
{
	int i;

	(void)atexit(at_exit);
	(void)need_library("libthreadexit2.so");
	add(destroy, "1");
	for (i = 0; i < RACE_THREADS; i++)
		(void)start(thread_races);
	pause_for((long)(round_number % 10) * 30L);
	return 0;
}

/* The last thread: it ends well after the main thread has, with a value that is no status. */
static void *
thread_last(
	void *argument)
{
	(void)argument;
	pause_for(100000L);
	add(destroy, "3");
	return (void *)(uintptr_t)77U;
}

/* After the main thread's pthread_exit() the end of the last thread is an exit(0). */
static int
case_last_thread(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	(void)start(thread_last);
	pthread_exit(NULL);
}

/* A thread that stays for good. */
static void *
thread_waits(
	void *argument)
{
	for (;;)
		(void)pause();
	return argument;
}

/* The main thread may be the last one itself. */
static int
case_last_main(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	pthread_exit((void *)(uintptr_t)77U);
}

/* A thread that is cancelled while it waits. */
static void *
thread_cancelled(
	void *argument)
{
	add(destroy, "3");
	pause_for(100000L);
	(void)pthread_cancel(pthread_self());
	pthread_testcancel();
	put("[not cancelled]");
	return argument;
}

/* The last thread may end by a cancellation. */
static int
case_last_cancelled(
	void)
{
	prepare_exit(at_exit);
	(void)start(thread_cancelled);
	pthread_exit(NULL);
}

/* A child has one thread, whatever the parent had. */
static int
last_in_child(
	pid_t (*make_child)(void))
{
	pid_t child;
	int status;

	/* The parent has another thread, which the child does not have. */
	(void)start(thread_waits);
	child = make_child();
	if (child < 0)
		return 9;
	if (child == 0) {
		prepare_exit(at_exit);
		add(destroy, "1");
		pthread_exit(NULL);
	}
	(void)waitpid(child, &status, 0);
	_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 9);
}

/* The child of fork(). */
static int
case_last_in_child(
	void)
{
	int status;

	status = last_in_child(fork);

	return status;
}

/* A detached thread is the last one like any other. */
static int
case_last_detached(
	void)
{
	pthread_t thread;

	prepare_exit(at_exit);
	add(destroy, "1");
	thread = start(thread_last);
	(void)pthread_detach(thread);
	pthread_exit(NULL);
}

/* A thread that ends at about the same time as the others. */
static void *
thread_ends(
	void *argument)
{
	pause_for((long)(round_number * 37 % 11) * 20L);
	return argument;
}

/* Of many threads that end together one is the last, and only one. */
static int
case_last_race(
	void)
{
	pthread_t thread;
	int i;

	(void)atexit(at_exit);
	for (i = 0; i < RACE_THREADS; i++) {
		thread = start(thread_ends);
		if (i % 2 == 0)
			(void)pthread_detach(thread);
	}
	pause_for((long)(round_number % 10) * 30L);
	pthread_exit(NULL);
}

/* The function a timer calls, long after the main thread has ended. */
static void
timer_function(
	union sigval value)
{
	(void)value;
	put("t");
	exit(0);
}

/* A timer still calls its function when the threads of the program have ended. */
static int
case_last_timer(
	void)
{
	struct sigevent event;
	struct itimerspec length;
	timer_t timer;
	int error;

	prepare_exit(at_exit);
	memset(&event, 0, sizeof(event));
	event.sigev_notify = SIGEV_THREAD;
	event.sigev_notify_function = timer_function;
	error = timer_create(CLOCK_MONOTONIC, &event, &timer);
	if (error != 0)
		put("[no timer]");

	/* The time is up after the main thread has gone. */
	memset(&length, 0, sizeof(length));
	length.it_value.tv_nsec = 200000000L;
	error = timer_settime(timer, 0, &length, NULL);
	if (error != 0)
		put("[not started]");
	pthread_exit(NULL);
}

/* A thread that tells it has run. */
static void *
thread_writes(
	void *argument)
{
	put("3");
	return argument;
}

/* Has the system refuse a number of threads for want of memory. */
static void
refuse_threads(
	void)
{
	struct rlimit before;
	struct rlimit small;
	pthread_t thread;
	int error;
	int i;

	/* The process has more memory than this already. */
	(void)getrlimit(RLIMIT_AS, &before);
	small = before;
	small.rlim_cur = 1024U * 1024U;
	error = setrlimit(RLIMIT_AS, &small);
	if (error != 0)
		put("[no limit]");
	for (i = 0; i < 20; i++) {
		error = pthread_create(&thread, NULL, thread_writes, NULL);
		if (error != EAGAIN)
			put("[not refused]");
	}
	(void)setrlimit(RLIMIT_AS, &before);
	put("r");
}

/* Refused threads neither end the process under its main thread nor keep it from ending. */
static int
case_last_refused(
	void)
{
	prepare_exit(at_exit);
	add(destroy, "1");
	refuse_threads();
	run(thread_writes);
	put("m");
	pthread_exit(NULL);
}

/* Nor do they when another thread is the last one. */
static int
case_last_refused_thread(
	void)
{
	prepare_exit(at_exit);
	(void)start(thread_last);
	refuse_threads();
	pthread_exit(NULL);
}

#if !defined(__linux__)
/* The child of _Fork(). */
static int
case_last_in_bare_child(
	void)
{
	int status;

	status = last_in_child(_Fork);

	return status;
}

/* An atexit() function that runs a thread to its end. */
static void
at_exit_thread(
	void)
{
	run(thread_writes);
}

/* A thread of an atexit() function is not the last one, whose exit() goes on. */
static int
case_last_starts(
	void)
{
	prepare_exit(at_exit);
	(void)atexit(at_exit_thread);
	add(destroy, "1");
	pthread_exit(NULL);
}

/* An atexit() function that ends the last thread leaves the rest to do. */
static void
at_exit_leave(
	void)
{
	put("e");
	pthread_exit(NULL);
}

/* What is left of the end of the process still runs. */
static int
case_last_leaves(
	void)
{
	prepare_exit(at_exit);
	(void)atexit(at_exit_leave);
	pthread_exit(NULL);
}

#endif

/* The cases, those of "last" marked by the last member. */
static const struct exit_case cases[] = {
	{ "return", case_return, "21afo", 3, 1, 0 },
	{ "exit", case_exit, "21afo", 3, 1, 0 },
	{ "exit-in-handler", case_exit_in_handler, "1afo", 4, 1, 0 },
	{ "exit-in-destructor", case_exit_in_destructor, "21afo", 5, 1, 0 },
	{ "exit-in-thread", case_exit_in_thread, "3afo", 6, 1, 0 },
	{ "cancel-in-exit", case_cancel_in_exit, WANTED_CANCEL, WANTED_CANCEL_STATUS, 1, 0 },
	{ "exit-in-key", case_exit_in_key, "1kafo", 4, 1, 0 },
	{ "fork", case_fork, "1a1a", 0, 1, 0 },
	{ "thread", case_thread, "21kj", 0, 1, 0 },
	{ "add-in-destructor", case_add_in_destructor, "291j", 0, 1, 0 },
	{ "add-in-key", case_add_in_key, WANTED_ADD_IN_KEY, 0, 1, 0 },
	{ "no-key-left", case_no_key_left, "1j every value", 0, 1, 0 },
	{ "quick-exit", case_quick_exit, "q", 7, 1, 0 },
	{ "immediate-exit", case_immediate_exit, "", 8, 1, 0 },
	{ "library", case_library, "all gone gone", 0, 1, 0 },
	{ "library-at-exit", case_library_at_exit, "1afo", 0, 1, 0 },
	{ "replace", case_replace, "replaced", 0, 1, 0 },
	{ "race", case_race, "1a", 0, RACE_ROUNDS, 0 },
	{ "last-thread", case_last_thread, WANTED_LAST_THREAD, 0, 1, 1 },
	{ "last-main", case_last_main, "1afo", 0, 1, 1 },
	{ "last-detached", case_last_detached, WANTED_LAST_THREAD, 0, 1, 1 },
	{ "last-cancelled", case_last_cancelled, "3afo", 0, 1, 1 },
	{ "last-in-child", case_last_in_child, "1afo", 0, 1, 1 },
	{ "last-refused", case_last_refused, "r3jm1afo", 0, 1, 1 },
	{ "last-refused-thread", case_last_refused_thread, "r3afo", 0, 1, 1 },
	{ "last-timer", case_last_timer, "tafo", 0, 1, 1 },
	{ "last-race", case_last_race, "a", 0, RACE_ROUNDS, 1 },
#if !defined(__linux__)
	{ "last-in-bare-child", case_last_in_bare_child, "1afo", 0, 1, 1 },
	{ "last-starts", case_last_starts, "13jafo", 0, 1, 1 },
	{ "last-leaves", case_last_leaves, "eafo", 0, 1, 1 },
#endif
};

/* How many cases there are. */
#define CASE_COUNT	((int)(sizeof(cases) / sizeof(cases[0])))

/* The milliseconds of a clock that only goes forward. */
static long
now(
	void)
{
	struct timespec time;

	(void)clock_gettime(CLOCK_MONOTONIC, &time);

	return (long)(time.tv_sec % 1000000) * 1000L + time.tv_nsec / 1000000L;
}

/* Reads what a case writes until it ends or its time is over; tells whether it ended. */
static int
read_output(
	int descriptor,
	char *output,
	size_t room)
{
	struct pollfd waiting;
	char rest[64];
	size_t length;
	ssize_t got;
	long end;
	long left;
	int ready;

	/* Reads until the case's end closes the pipe. */
	length = 0;
	end = now() + CASE_MILLISECONDS;
	for (;;) {
		left = end - now();
		if (left <= 0)
			return 0;
		waiting.fd = descriptor;
		waiting.events = POLLIN;
		ready = poll(&waiting, 1, (int)left);
		if (ready <= 0)
			continue;
		got = read(descriptor, rest, sizeof(rest));
		if (got <= 0)
			return 1;

		/* Keeps what fits. */
		if ((size_t)got > room - 1 - length)
			got = (ssize_t)(room - 1 - length);
		memcpy(output + length, rest, (size_t)got);
		length += (size_t)got;
		output[length] = '\0';
	}
}

/* Runs one round of a case in a new process; tells whether it went as it has to. */
static int
run_round(
	char *program,
	const struct exit_case *entry,
	int number)
{
	char output[256];
	char round_text[16];
	char *arguments[5];
	int ends[2];
	pid_t child;
	int status;
	int ended;

	/* Starts the program again for this case, its output in a pipe. */
	output[0] = '\0';
	(void)snprintf(round_text, sizeof(round_text), "%d", number);
	arguments[0] = program;
	arguments[1] = "case";
	arguments[2] = (char *)entry->name;
	arguments[3] = round_text;
	arguments[4] = NULL;
	if (pipe(ends) != 0) {
		printf("FAIL %s: no pipe\n", entry->name);
		return 0;
	}
	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("FAIL %s: no process\n", entry->name);
		return 0;
	}
	if (child == 0) {
		(void)dup2(ends[1], STDOUT_FILENO);
		(void)close(ends[0]);
		(void)close(ends[1]);
		(void)execv(program, arguments);
		_exit(126);
	}
	(void)close(ends[1]);

	/* Waits for its end, and ends it when it does not come. */
	ended = read_output(ends[0], output, sizeof(output));
	(void)close(ends[0]);
	if (!ended)
		(void)kill(child, SIGKILL);
	(void)waitpid(child, &status, 0);
	if (!ended) {
		printf("FAIL %s: round %d: the process never ended (%d ms), wrote '%s'\n",
		    entry->name, number, CASE_MILLISECONDS, output);
		return 0;
	}

	/* Compares how it ended and what it wrote. */
	if (WIFSIGNALED(status)) {
		printf("FAIL %s: round %d ended by signal %d, wrote '%s'\n", entry->name, number, WTERMSIG(status), output);
		return 0;
	}
	if (strcmp(output, entry->wanted) != 0 || WEXITSTATUS(status) != entry->status) {
		printf("FAIL %s: round %d: wanted '%s' and status %d, got '%s' and status %d\n",
		    entry->name, number, entry->wanted, entry->status, output, WEXITSTATUS(status));
		return 0;
	}

	/* Succeeded: the case did what it has to. */
	return 1;
}

/* Finds a case by its name and becomes it; its return is the return from main(). */
static int
become_case(
	const char *name)
{
	int status;
	int i;

	for (i = 0; i < CASE_COUNT; i++) {
		if (strcmp(cases[i].name, name) == 0) {
			status = cases[i].body();
			return status;
		}
	}

	/* No case has the name. */
	return 125;
}

int
main(
	int argc,
	char **argv)
{
	const char *slash;
	size_t length;
	int number;
	int status;
	int passed;
	int count;
	int last;
	int good;
	int i;

	/* The directory of the program holds the libraries. */
	slash = strrchr(argv[0], '/');
	if (slash == NULL || (size_t)(slash - argv[0]) + 2 > sizeof(directory)) {
		fprintf(stderr, "run the program by its path, as ./libc-thread-exit-hw-test\n");
		return 2;
	}
	length = (size_t)(slash - argv[0]) + 1;
	memcpy(directory, argv[0], length);
	directory[length] = '\0';

	/* The process of one case. */
	if (argc == 4 && strcmp(argv[1], "case") == 0) {
		round_number = atoi(argv[3]);
		status = become_case(argv[2]);
		return status;
	}

	/* The cases the command line asks for. */
	last = 0;
	if (argc == 2 && strcmp(argv[1], "last") == 0) {
		last = 1;
	} else if (argc != 1) {
		fprintf(stderr, "usage: %s [last]\n", argv[0]);
		return 2;
	}

	/* Runs each of them, up to its first round that fails. */
	passed = 0;
	count = 0;
	for (i = 0; i < CASE_COUNT; i++) {
		if (cases[i].last != last)
			continue;
		count++;
		good = 1;
		for (number = 0; good && number < cases[i].rounds; number++)
			good = run_round(argv[0], &cases[i], number);
		if (good) {
			printf("PASS %s\n", cases[i].name);
			passed++;
		}
	}

	/* The line to read. */
	printf("libc-thread-exit: %s %d of %d\n", passed == count ? "PASS" : "FAIL", passed, count);
	if (passed != count)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}
