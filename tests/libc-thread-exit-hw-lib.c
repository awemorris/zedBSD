/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared library that tests/libc-thread-exit-hw-test.c opens and closes.
 *
 * It is built twice, with one page of thread-local storage and with several,
 * so that a test can replace a library by one of another size.  LIBRARY_SIZE
 * is the number of bytes behind the object.
 */

/* What names this library to the registration below; the linker defines it. */
extern void *__dso_handle;

/* The registration a C++ compiler calls for a thread-local object. */
extern int __cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *handle);

int touch(void (*report)(int));
int peek(void);

/* What a live object holds, and what it holds once it is destroyed. */
#define OBJECT_ALIVE	4242
#define OBJECT_DEAD	13

/*
 * The thread-local object, and the storage behind it that gives the library
 * its size.
 */
static _Thread_local int object = OBJECT_ALIVE;
static _Thread_local char room[LIBRARY_SIZE];

/* Where the program counts the objects destroyed; the same in every thread. */
static void (*report_to)(int);

/* Destroys the calling thread's object, and tells whether it was whole. */
static void
destroy(
	void *address)
{
	int *mine;
	int whole;

	mine = address;
	whole = mine == &object && *mine == OBJECT_ALIVE;
	*mine = OBJECT_DEAD;
	report_to(whole);
}

/* Makes the calling thread's object, whose destructor calls report. */
int
touch(
	void (*report)(int))
{
	int error;

	report_to = report;
	error = __cxa_thread_atexit_impl(destroy, &object, &__dso_handle);

	return error;
}

/* Uses the calling thread's storage without a destructor; 1 when it is as it should be. */
int
peek(
	void)
{
	int fresh;

	fresh = object == OBJECT_ALIVE && room[0] == 0 && room[sizeof(room) - 1] == 0;
	room[0] = 1;
	room[sizeof(room) - 1] = 1;

	return fresh;
}
