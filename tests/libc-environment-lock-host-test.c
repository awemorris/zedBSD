/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that setenv and putenv allocate and free memory only outside
 * environment_lock, preserve state on allocation failure, and remain safe
 * under concurrent setenv/getenv/unsetenv across four threads.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KERNEL_EINVAL 3
#define KERNEL_ENOMEM 4

#define THREAD_COUNT 4
#define OPS_PER_THREAD 25000

extern char **zed_environ;
void zed_environment_start(char **envp);
char *zed_getenv(const char *name);
int zed_setenv(const char *name, const char *value, int overwrite);
int zed_unsetenv(const char *name);
int zed_putenv(char *entry);
int zed_clearenv(void);

int *__libc_errno_location(void);
void __libc_environment_lock(void);
void __libc_environment_unlock(void);
void *test_malloc(size_t size);
void test_free(void *pointer);

static int test_errno;
static pthread_mutex_t env_mutex = PTHREAD_MUTEX_INITIALIZER;
static __thread int env_lock_depth;

static unsigned long alloc_under_lock;
static unsigned long free_under_lock;
static int fail_malloc_countdown;

static int total;
static int failed;

/* Records one check result. */
static void
check(
	long got,
	long expected,
	const char *what)
{
	total++;
	if (got == expected)
		return;

	failed++;
	printf("FAIL %s: expected %ld got %ld\n", what, expected, got);
}

/* Provides per-call errno storage for environment.c. */
int *
__libc_errno_location(void)
{
	static __thread int tls_errno;

	(void)test_errno;
	return &tls_errno;
}

/* Acquires the test environment lock and tracks nesting on this thread. */
void
__libc_environment_lock(void)
{
	pthread_mutex_lock(&env_mutex);
	env_lock_depth++;
}

/* Releases the test environment lock. */
void
__libc_environment_unlock(void)
{
	env_lock_depth--;
	pthread_mutex_unlock(&env_mutex);
}

/* Counts allocations made while environment_lock is held and supports ENOMEM injection. */
void *
test_malloc(
	size_t size)
{
	if (env_lock_depth != 0)
		__atomic_fetch_add(&alloc_under_lock, 1UL, __ATOMIC_RELAXED);
	if (fail_malloc_countdown > 0) {
		if (--fail_malloc_countdown == 0)
			return NULL;
	}
	return malloc(size);
}

/* Counts frees made while environment_lock is held. */
void
test_free(
	void *pointer)
{
	if (pointer != NULL && env_lock_depth != 0)
		__atomic_fetch_add(&free_under_lock, 1UL, __ATOMIC_RELAXED);
	free(pointer);
}

/* Runs mixed setenv/getenv/unsetenv operations across threads. */
static void *
worker_main(
	void *argument)
{
	int id;
	int iter;
	char name[32];
	char value[32];
	const char *got;

	id = *(int *)argument;
	for (iter = 0; iter < OPS_PER_THREAD; iter++) {
		snprintf(name, sizeof(name), "KEY_%d_%d", id, iter % 64);
		snprintf(value, sizeof(value), "VAL_%d_%d", id, iter);
		if (zed_setenv(name, value, (iter & 1) != 0) != 0) {
			printf("FAIL worker setenv failed\n");
			return (void *)1;
		}
		got = zed_getenv(name);
		if (got == NULL) {
			printf("FAIL worker getenv returned NULL\n");
			return (void *)1;
		}
		if ((iter % 3) == 0 && zed_unsetenv(name) != 0) {
			printf("FAIL worker unsetenv failed\n");
			return (void *)1;
		}
	}
	return NULL;
}

/* Verifies single-threaded edge cases including grow, putenv, overwrite=0, and ENOMEM. */
static void
test_single_thread(void)
{
	static char *initial_env[] = { "INIT=1", NULL };
	static char put_entry[] = "PUTKEY=alpha";
	static char put_replace[] = "PUTKEY=beta";
	char name[32];
	int i;
	int rc;

	zed_environment_start(initial_env);
	check(strcmp(zed_getenv("INIT"), "1"), 0, "initial getenv");

	/* Invalid arguments leave environment unchanged and set EINVAL. */
	*__libc_errno_location() = 0;
	rc = zed_setenv("BAD=NAME", "x", 1);
	check(rc, -1, "setenv bad name");
	check(*__libc_errno_location(), KERNEL_EINVAL, "setenv EINVAL");

	*__libc_errno_location() = 0;
	rc = zed_putenv("NOEQUALS");
	check(rc, -1, "putenv without equals");
	check(*__libc_errno_location(), KERNEL_EINVAL, "putenv EINVAL");

	/* overwrite=0 keeps existing entry and must not allocate under lock. */
	rc = zed_setenv("INIT", "2", 0);
	check(rc, 0, "setenv overwrite=0");
	check(strcmp(zed_getenv("INIT"), "1"), 0, "overwrite=0 kept original");

	/* Force array growth past initial capacity (16) and also test putenv. */
	for (i = 0; i < 40; i++) {
		snprintf(name, sizeof(name), "GROW_%d", i);
		check(zed_setenv(name, "v", 1), 0, "setenv grow");
	}
	check(zed_putenv(put_entry), 0, "putenv new");
	check(strcmp(zed_getenv("PUTKEY"), "alpha"), 0, "putenv value");
	check(zed_putenv(put_replace), 0, "putenv replace");
	check(strcmp(zed_getenv("PUTKEY"), "beta"), 0, "putenv replaced value");

	/* Inject ENOMEM on entry allocation (1st malloc) and array grow (2nd malloc). */
	fail_malloc_countdown = 1;
	*__libc_errno_location() = 0;
	rc = zed_setenv("FAIL1", "val", 1);
	check(rc, -1, "setenv entry ENOMEM");
	check(*__libc_errno_location(), KERNEL_ENOMEM, "entry ENOMEM errno");
	check(zed_getenv("FAIL1") == NULL ? 1 : 0, 1, "FAIL1 absent");

	/* Fill up to next grow boundary then fail array allocation. */
	for (i = 40; i < 80; i++) {
		snprintf(name, sizeof(name), "GROW_%d", i);
		check(zed_setenv(name, "v", 1), 0, "setenv fill");
	}
	fail_malloc_countdown = 2;
	*__libc_errno_location() = 0;
	rc = zed_setenv("FAIL2", "val", 1);
	if (rc == -1) {
		check(*__libc_errno_location(), KERNEL_ENOMEM, "grow ENOMEM errno");
		check(zed_getenv("FAIL2") == NULL ? 1 : 0, 1, "FAIL2 absent");
	}
	fail_malloc_countdown = 0;
}

int
main(void)
{
	pthread_t threads[THREAD_COUNT];
	int ids[THREAD_COUNT];
	void *status;
	int i;

	test_single_thread();

	for (i = 0; i < THREAD_COUNT; i++) {
		ids[i] = i;
		if (pthread_create(&threads[i], NULL, worker_main, &ids[i]) != 0) {
			printf("FAIL pthread_create\n");
			return 1;
		}
	}
	for (i = 0; i < THREAD_COUNT; i++) {
		status = NULL;
		pthread_join(threads[i], &status);
		if (status != NULL)
			failed++;
	}

	check((long)__atomic_load_n(&alloc_under_lock, __ATOMIC_RELAXED), 0,
	      "malloc calls under environment_lock");
	check((long)__atomic_load_n(&free_under_lock, __ATOMIC_RELAXED), 0,
	      "free calls under environment_lock");

	printf("%d checks, %d failed (alloc_under_lock=%lu, free_under_lock=%lu)\n",
	       total, failed, alloc_under_lock, free_under_lock);
	return failed != 0 ? 1 : 0;
}
