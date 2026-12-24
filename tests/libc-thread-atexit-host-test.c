/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests the registration of thread-local destructors of libc over the host's C
 * library.
 *
 * The registration is cut out of src/libc/pthread.c by the shell script beside
 * this file and included here; the thread-specific key is the host's, so a
 * thread that ends runs the list as it would.  The loader's table and the
 * allocation are stand-ins that write what they are asked to a record, and may
 * fail for one case.  Every case registers in a thread of its own and reads the
 * record after joining it.  Built without KERN_DYNAMIC_LIBC the loader is never
 * asked.
 */

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The table the C library asks the loader through, as its own header lays it out. */
#include "include/libc/rtld-abi.h"

/* The host's C library has names of its own for these two. */
#define __cxa_thread_atexit_impl	zed_thread_atexit_impl
#define __cxa_thread_atexit		zed_thread_atexit

/* The most holds one case takes. */
#define TEST_HOLDS_MAX	8

static void *test_malloc(size_t size);
static int test_setspecific(pthread_key_t key, const void *value);
int zed_thread_atexit_impl(void (*destructor)(void *), void *object, void *handle);
int zed_thread_atexit(void (*destructor)(void *), void *object, void *handle);

#if defined(KERN_DYNAMIC_LIBC)
static void *test_object_hold(const void *address);
static void test_object_drop(void *held);

/*
 * The stand-in for the loader's table; a case shortens struct_size.  The shell
 * script points the section's uses of the table's members here.
 */
static struct __rtld_exports test_exports;
#endif

#define malloc(size) test_malloc(size)
#define pthread_setspecific(key, value) test_setspecific(key, value)
#include SECTION_INC
#undef malloc
#undef pthread_setspecific

/* What the running case has been asked to do, words separated by a space. */
static char record[512];

/* Makes the allocation or the setspecific of one registration fail. */
static int malloc_fails;
static int setspecific_fails;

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

/* How many checks of the running case have failed. */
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

/* Sets the thread's value, or fails for the case that asks for it. */
static int
test_setspecific(
	pthread_key_t key,
	const void *value)
{
	int error;

	if (setspecific_fails)
		return 1;
	error = pthread_setspecific(key, value);

	return error;
}

#if defined(KERN_DYNAMIC_LIBC)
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
#endif

/* A destructor that records the digit of its object. */
static void
destroy(
	void *object)
{
	char word[8];

	snprintf(word, sizeof(word), "d%s", (const char *)object);
	note(word);
}

/* A destructor that registers the object "9" while it runs. */
static void
destroy_and_register(
	void *object)
{
	int error;

	destroy(object);
	error = zed_thread_atexit_impl(destroy, "9", &library_handle);
	if (error != 0)
		note("refused");
}

/* Records a failed check of the running case. */
static void
check(
	int ok,
	const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Checks the record against the one wanted, the loader's words left out without a loader. */
static void
check_record(
	const char *dynamic,
	const char *static_build,
	const char *what)
{
	const char *wanted;

#if defined(KERN_DYNAMIC_LIBC)
	wanted = dynamic;
	(void)static_build;
#else
	wanted = static_build;
	(void)dynamic;
#endif
	if (strcmp(record, wanted) != 0) {
		printf("FAIL: %s: wanted '%s', got '%s'\n", what, wanted, record);
		failures++;
	}
}

/* Runs a body in a thread of its own, which ends and so runs its list. */
static void
run_thread(
	void *(*body)(void *))
{
	pthread_t thread;
	int error;

	error = pthread_create(&thread, NULL, body, NULL);
	if (error != 0) {
		printf("FAIL: cannot start a thread\n");
		exit(1);
	}
	pthread_join(thread, NULL);
}

/* Registers two objects, and marks in the record where the thread stops registering. */
static void *
register_two(
	void *argument)
{
	(void)argument;
	check(zed_thread_atexit_impl(destroy, "1", &library_handle) == 0, "first registration");
	check(zed_thread_atexit(destroy, "2", &library_handle) == 0, "second registration");
	note("|");
	return NULL;
}

/* Registers one object without a handle. */
static void *
register_without_handle(
	void *argument)
{
	(void)argument;
	check(zed_thread_atexit_impl(destroy, "1", NULL) == 0, "registration without a handle");
	return NULL;
}

/* Registers one object. */
static void *
register_one(
	void *argument)
{
	(void)argument;
	check(zed_thread_atexit_impl(destroy, "1", &library_handle) == 0, "registration");
	return NULL;
}

/* Registers an object whose destructor registers another. */
static void *
register_from_destructor(
	void *argument)
{
	(void)argument;
	check(zed_thread_atexit_impl(destroy_and_register, "1", &library_handle) == 0, "registration");
	return NULL;
}

/* A registration that fails to allocate, and one that fails to be kept. */
static void *
register_that_fails(
	void *argument)
{
	int result;

	(void)argument;
	result = zed_thread_atexit_impl(destroy, "1", &library_handle);
	check(result == -1, "a registration that cannot be kept reports -1");
	return NULL;
}

/* Clears what the cases share. */
static void
reset(
	void)
{
	record[0] = '\0';
	malloc_fails = 0;
	setspecific_fails = 0;
#if defined(KERN_DYNAMIC_LIBC)
	hold_refuses = 0;
	hold_count = 0;
	test_exports.struct_size = sizeof(test_exports);
	test_exports.object_hold = test_object_hold;
	test_exports.object_drop = test_object_drop;
#endif
}

int
main(
	void)
{
	/* The destructors run in the reverse order, each before its release. */
	reset();
	run_thread(register_two);
	check_record("hold hold | d2 drop2 d1 drop1", "| d2 d1", "two registrations");

	/* Without a handle the destructor's address names the library. */
	reset();
	run_thread(register_without_handle);
	check_record("hold d1 drop1", "d1", "a registration without a handle");
#if defined(KERN_DYNAMIC_LIBC)
	check(held_addresses[0] == (const void *)(uintptr_t)destroy, "the destructor's address is held");

	/* With a handle its address is held. */
	reset();
	run_thread(register_one);
	check(held_addresses[0] == &library_handle, "the handle is held");
#endif

	/* A library that needs no hold is not released, and the destructor runs. */
	reset();
#if defined(KERN_DYNAMIC_LIBC)
	hold_refuses = 1;
#endif
	run_thread(register_one);
	check_record("hold d1", "d1", "no hold to release");

	/* A failed allocation takes no hold. */
	reset();
	malloc_fails = 1;
	run_thread(register_that_fails);
	check_record("", "", "a failed allocation");

	/* A registration that cannot be kept releases the library once. */
	reset();
	setspecific_fails = 1;
	run_thread(register_that_fails);
	check_record("hold drop1", "", "a failed setspecific");

#if defined(KERN_DYNAMIC_LIBC)
	/* A table that ends before object_hold is not asked. */
	reset();
	test_exports.struct_size = offsetof(struct __rtld_exports, object_hold);
	run_thread(register_one);
	check_record("d1", "d1", "a table that ends before object_hold");

	/* Nor is one that ends inside object_drop. */
	reset();
	test_exports.struct_size = offsetof(struct __rtld_exports, object_drop) + sizeof(test_exports.object_drop) - 1;
	run_thread(register_one);
	check_record("d1", "d1", "a table that ends inside object_drop");
#endif

	/* What a destructor registers runs in the next round. */
	reset();
	run_thread(register_from_destructor);
	check_record("hold d1 hold drop1 d9 drop2", "d1 d9", "a registration from a destructor");

#if defined(KERN_DYNAMIC_LIBC)
	printf("%s: the dynamic C library\n", failures == 0 ? "PASS" : "FAIL");
#else
	printf("%s: the static C library\n", failures == 0 ? "PASS" : "FAIL");
#endif
	return failures != 0;
}
