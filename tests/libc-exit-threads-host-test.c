/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that only one thread goes through __libc_exit_enter() of
 * src/libc/stdlib-extra.c, that the thread it let through may come again, and
 * that a child of fork() is let through whatever its parent was doing.
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include FUNCTIONS_INC

/* How many threads try to end the process at once. */
#define THREADS 8

/* How many threads went through. */
static int passed;

/* Tries to go through once. */
static void *
try_exit(
	void *argument)
{
	(void)argument;

	/* Counts the thread when it is let through. */
	__libc_exit_enter();
	(void)__atomic_add_fetch(&passed, 1, __ATOMIC_ACQ_REL);

	/* The one let through may come again, as a handler that calls exit() does. */
	__libc_exit_enter();
	(void)__atomic_add_fetch(&passed, 100, __ATOMIC_ACQ_REL);
	return NULL;
}

int
main(
	void)
{
	pthread_t threads[THREADS];
	pid_t child;
	int index;
	int status;
	int count;

	/* Starts the threads, and gives them ample time to try. */
	for (index = 0; index < THREADS; index++) {
		status = pthread_create(&threads[index], NULL, try_exit, NULL);
		if (status != 0)
			return 2;
	}
	(void)usleep(300000);

	/* Exactly one went through, and it came through twice. */
	count = __atomic_load_n(&passed, __ATOMIC_ACQUIRE);
	if (count != 101) {
		printf("FAIL: passed is %d, not 101\n", count);
		return 1;
	}

	/* A child of fork() starts with nobody in exit(). */
	child = fork();
	if (child == 0) {
		(void)alarm(5);
		__atomic_store_n(&exit_owner, 0U, __ATOMIC_RELEASE);
		__libc_exit_enter();
		_exit(7);
	}

	(void)waitpid(child, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 7) {
		printf("FAIL: the child does not go through (status %#x)\n", (unsigned)status);
		return 1;
	}

	return 0;
}
