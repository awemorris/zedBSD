/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2026, Awe Morris
 */

/*
 * Allocation failure regression test.
 *
 * Refuses the first allocation of an operation, then the second one, and so
 * on, until the operation succeeds.  Each failure must come back as an
 * ordinary error.
 */

#include <noct/noct.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Heap sizes that keep the repeated creation of a VM quick. */
#define NURSERY_SIZE	65536
#define GRADUATE_SIZE	16384
#define TENURE_SIZE	262144

/* More allocations than any tested operation makes. */
#define MAX_ALLOCS	100000

/*
 * Allocations that may still succeed, or -1 while none is refused.  Every
 * allocation after them fails, as it does when the memory has run out.
 */
static long allocs_left = -1;

/* Number of blocks that the library holds. */
static long live_blocks;

/* Name that the errors of the compiled source must show. */
static const char source_name[] = "alloc-failure.noct";

/* Uses functions, containers, loops, and an anonymous function. */
static const char source[] =
	"let base = 1;\n"
	"func add(a: int, b): int { return a + b; }\n"
	"func table(x) { var d = {a: x, \"b\": [1, 2, 3]}; return d; }\n"
	"func main(): int {\n"
	"    var s = 0;\n"
	"    for (i in 0..10) { s = add(s, i); table(i); }\n"
	"    var twice = (y) => { return y * 2; };\n"
	"    return twice(s) + base;\n"
	"}\n";

/* Set when an allocation was refused since start_refusing(). */
static bool refused;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);

/* Forward declarations. */
static bool refuse_allocation(void);
static void start_refusing(long count);
static void stop_refusing(void);
static void set_config(NoctConfig *config);
static bool test_create_vm(void);
static bool test_register_source(int optimize_level);
static bool check_source_error(NoctEnv *env);

int
main(void)
{
	if (!test_create_vm() ||
	    !test_register_source(0) ||
	    !test_register_source(2))
		return 1;

	puts("Allocation failure tests passed.");
	return 0;
}

/*
 * Replaces malloc() in the library.
 */
void *
__wrap_malloc(
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_malloc(size);
	if (p != NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces calloc() in the library.
 */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_calloc(count, size);
	if (p != NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces realloc() in the library.
 */
void *
__wrap_realloc(
	void *old,
	size_t size)
{
	void *p;

	if (refuse_allocation())
		return NULL;

	p = __real_realloc(old, size);
	if (p != NULL && old == NULL)
		live_blocks++;

	return p;
}

/*
 * Replaces strdup() in the library.
 */
char *
__wrap_strdup(
	const char *s)
{
	char *p;
	size_t size;

	size = strlen(s) + 1;
	p = __wrap_malloc(size);
	if (p == NULL)
		return NULL;

	memcpy(p, s, size);

	return p;
}

/*
 * Replaces free() in the library.
 */
void
__wrap_free(
	void *p)
{
	if (p != NULL)
		live_blocks--;

	__real_free(p);
}

/* Decides whether the current allocation fails. */
static bool
refuse_allocation(void)
{
	if (allocs_left < 0)
		return false;

	if (allocs_left == 0) {
		refused = true;
		return true;
	}

	allocs_left--;

	return false;
}

/* Lets the given number of allocations succeed and refuses the rest. */
static void
start_refusing(
	long count)
{
	refused = false;
	allocs_left = count;
}

/* Lets every allocation succeed again. */
static void
stop_refusing(void)
{
	allocs_left = -1;
}

/* Fills a configuration with the heap sizes of this test. */
static void
set_config(
	NoctConfig *config)
{
	noct_set_default_config(config);
	config->gc_nursery_size = NURSERY_SIZE;
	config->gc_graduate_size = GRADUATE_SIZE;
	config->gc_tenure_size = TENURE_SIZE;
}

/* Checks that a VM that cannot be created leaves nothing behind. */
static bool
test_create_vm(void)
{
	NoctConfig config;
	NoctVM *vm;
	NoctEnv *env;
	long blocks;
	long i;
	bool ok;

	set_config(&config);

	/* Refuses one allocation less each time, until none is refused. */
	for (i = 0; i < MAX_ALLOCS; i++) {
		blocks = live_blocks;

		start_refusing(i);
		ok = noct_create_vm(&vm, &env, &config);
		stop_refusing();

		if (ok) {
			(void)noct_destroy_vm(vm);
			break;
		}

		if (vm != NULL || env != NULL) {
			fprintf(stderr, "failed VM was returned after %ld allocations\n", i);
			return false;
		}
		if (live_blocks != blocks) {
			fprintf(stderr, "failed VM kept memory after %ld allocations\n", i);
			return false;
		}
	}

	if (refused || i == 0 || i == MAX_ALLOCS) {
		fprintf(stderr, "VM creation did not report a refused allocation\n");
		return false;
	}

	return true;
}

/* Checks that a source that cannot be compiled is an ordinary error. */
static bool
test_register_source(
	int optimize_level)
{
	NoctConfig config;
	NoctVM *vm;
	NoctEnv *env;
	NoctValue result;
	long i;
	int value;
	bool ok;

	set_config(&config);
	config.optimize_level = optimize_level;

	/* Refuses one allocation less each time, until none is refused. */
	refused = true;
	for (i = 0; i < MAX_ALLOCS && refused; i++) {
		if (!noct_create_vm(&vm, &env, &config))
			return false;

		start_refusing(i);
		ok = noct_register_source(env, source_name, source);
		stop_refusing();

		if (ok) {
			/* An optional allocation may fail without an error. */
			if (!noct_enter_vm(env, "main", 0, NULL, &result) ||
			    !noct_get_int(env, &result, &value) ||
			    value != 91) {
				fprintf(stderr, "wrong program after %ld allocations\n", i);
				return false;
			}
		} else if (!check_source_error(env)) {
			fprintf(stderr, "wrong error after %ld allocations\n", i);
			return false;
		}

		if (!noct_destroy_vm(vm))
			return false;
	}

	if (refused || i == 1) {
		fprintf(stderr, "source registration made no allocation\n");
		return false;
	}

	return true;
}

/* Checks the file name and the message of a failed registration. */
static bool
check_source_error(
	NoctEnv *env)
{
	const char *file;
	const char *message;

	if (!noct_get_error_file(env, &file) ||
	    !noct_get_error_message(env, &message))
		return false;

	/* A failure outside the compiler has a message only. */
	if (file[0] != '\0' && strcmp(file, source_name) != 0) {
		fprintf(stderr, "error in a wrong file \"%s\"\n", file);
		return false;
	}
	if (strstr(message, "ut of memory") == NULL) {
		fprintf(stderr, "unexpected message \"%s\"\n", message);
		return false;
	}

	return true;
}
