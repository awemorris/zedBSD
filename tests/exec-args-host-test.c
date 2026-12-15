/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel's copy of exec argument and environment vectors on the host.
 *
 * User memory is a flat array the program lays vectors out in; copyin() and
 * copyinstr() are replaced by functions that read it with the kernel's
 * behavior (a fault past the end of the mapping is EFAULT, a string with no
 * terminator in the capacity is ENAMETOOLONG with the buffer terminated).
 * The allocator is replaced by one that counts, so a leak, the largest block
 * taken, and a refusal at every allocation can be observed.
 *
 * It checks that large command lines are copied whole and in order, that the
 * byte budget is exact at its edge, that the string block grows without
 * damaging what was copied, and that every refusal leaves nothing allocated.
 * Every expected value is derived from the interface, not from the output.
 *
 * Build and run from the top of the tree (LP64 user, and ILP32 user with -m32
 * or by leaving KERN_USER_ABI_LP64 undefined):
 *   cc -std=c99 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
 *      -DKERN_USER_ABI_LP64 -Iinclude src/kern/exec/exec-args.c \
 *      tests/exec-args-host-test.c -o build/tmp/exec-args-host-test
 *   build/tmp/exec-args-host-test
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kern/exec-args.h>
#include <uapi/errno.h>
#include <uapi/process.h>

/* The first address of the user memory the program lays vectors out in. */
#define USER_BASE 0x10000U

/* The size of the user memory, in bytes. */
#define USER_SIZE (2U * 1024U * 1024U)

/* The size of the string block when the first string is read. */
#define INITIAL_BYTES 4096U

/*
 * The word of a user pointer table, the same type the kernel reads.
 *
 * It follows the user ABI the program is built for, so the table the program
 * lays out is the table the kernel reads.
 */
#ifdef KERN_USER_ABI_LP64
typedef uint64_t user_word_t;
#else
typedef uint32_t user_word_t;
#endif

/*
 * One group of identical-length strings of a vector.
 *
 * Every string has the given length (not counting its terminator) and
 * content that depends on the seed and its position, so a string that lands
 * in the wrong place or is damaged by a move differs from what was laid out.
 */
struct vector_spec {
	size_t count;
	size_t length;
	unsigned seed;
};

/*
 * The checks made and the number that failed.
 *
 * Every check adds to the first; a check that does not hold also adds to
 * the second.  main reports both at the end.
 */
static unsigned test_total;
static unsigned test_failures;

/*
 * The user memory, how much of it is laid out, and where it stops being
 * mapped.
 *
 * An address at or past user_limit faults, which lets a test place a
 * vector at the edge of the mapping.
 */
static unsigned char user_memory[USER_SIZE];
static size_t user_used;
static uintptr_t user_limit;

/*
 * What the allocator replacement has seen.
 *
 * alloc_outstanding is the blocks not yet freed, alloc_largest the largest
 * block asked for since the last reset, alloc_calls the allocations made, and
 * alloc_fail_at the number of the allocation that is refused (zero for none).
 */
static size_t alloc_outstanding;
static size_t alloc_largest;
static size_t alloc_calls;
static size_t alloc_fail_at;

static void test_expect(int condition, const char *what);
static void test_reset(void);
static uintptr_t user_put_string(const char *text, size_t length);
static uintptr_t user_put_words(const uintptr_t *pointers, size_t count);
static char spec_char(const struct vector_spec *spec, size_t index, size_t position);
static uintptr_t user_put_spec(const struct vector_spec *spec, size_t *last_string);
static int spec_matches(const struct vector_spec *spec, char *const *table);
static int run_copy(struct exec_args *args, const struct vector_spec *argv_spec, const struct vector_spec *env_spec);
static int run_and_check(const struct vector_spec *argv_spec, const struct vector_spec *env_spec, const char *what);
static size_t budget_left(size_t items, size_t string_bytes);
static void test_typical(void);
static void test_budget_edge(void);
static void test_growth(void);
static void test_errors(void);
static void test_ordering(void);
static void test_allocation_failure(void);
static void test_memory_use(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Reports each failed check as it happens, even if a later check aborts. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Runs each group of checks. */
	test_typical();
	test_budget_edge();
	test_growth();
	test_errors();
	test_ordering();
	test_allocation_failure();
	test_memory_use();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("exec-args-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("exec-args-host-test: PASS %u (user word %u bytes)\n",
	       test_total,
	       (unsigned)sizeof(user_word_t));
	return 0;
}

/*
 * Reads user memory for the kernel, as the real copyin does.
 *
 * A range that is not wholly inside the mapping faults.
 */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	/* Faults a range that begins before or runs past the mapping. */
	if (source < USER_BASE)
		return EFAULT;
	if (source > user_limit)
		return EFAULT;
	if (size > user_limit - source)
		return EFAULT;

	/* Copies the bytes. */
	memcpy(destination, user_memory + (source - USER_BASE), size);

	/* Succeeded: the range was readable. */
	return 0;
}

/*
 * Reads a terminated user string for the kernel, as the real copyinstr does.
 *
 * The length includes the terminator.  A string with no terminator within the
 * capacity leaves the buffer terminated and reports ENAMETOOLONG; running off
 * the mapping first is a fault.
 */
int
copyinstr(
	uintptr_t source,
	char *destination,
	size_t capacity,
	size_t *length)
{
	size_t index;

	/* Refuses a missing or empty buffer. */
	if (destination == NULL || capacity == 0)
		return EINVAL;

	/* Copies byte by byte until the terminator or the capacity. */
	for (index = 0;
	     index < capacity;
	     index++) {
		if (source + index < USER_BASE)
			return EFAULT;
		if (source + index >= user_limit)
			return EFAULT;
		destination[index] = (char)user_memory[source + index - USER_BASE];
		if (destination[index] == '\0') {
			if (length != NULL)
				*length = index + 1U;
			return 0;
		}
	}

	/* Terminates the truncated string. */
	destination[capacity - 1U] = '\0';

	/* Reports an overlong string. */
	return ENAMETOOLONG;
}

/*
 * Takes a block for the kernel, counting it.
 *
 * The allocation numbered alloc_fail_at is refused.
 */
void *
kern_malloc(
	size_t size)
{
	void *block;

	/* Counts the allocation and refuses the one a test chose. */
	alloc_calls++;
	if (alloc_fail_at != 0 && alloc_calls == alloc_fail_at)
		return NULL;

	/* Takes the block and notes the largest request. */
	block = malloc(size);
	if (block == NULL)
		return NULL;
	alloc_outstanding++;
	if (size > alloc_largest)
		alloc_largest = size;

	/* Succeeded: the block is the caller's. */
	return block;
}

/*
 * Gives a block back to the kernel allocator, counting it.
 */
void
kern_free(
	void *pointer)
{
	/* Ignores a null pointer, as the kernel does. */
	if (pointer == NULL)
		return;

	/* Gives the block back. */
	alloc_outstanding--;
	free(pointer);
}

/* Counts a check and names it when it did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	test_total++;

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Forgets the user memory and the allocator's counts. */
static void
test_reset(
	void)
{
	/* Empties the user memory and maps all of it. */
	user_used = 0;
	user_limit = USER_BASE + USER_SIZE;

	/* Clears what the allocator replacement counted. */
	alloc_outstanding = 0;
	alloc_largest = 0;
	alloc_calls = 0;
	alloc_fail_at = 0;
}

/* Lays one terminated string out in user memory and gives its address. */
static uintptr_t
user_put_string(
	const char *text,
	size_t length)
{
	uintptr_t address;

	/* Places the string at the next 16-byte boundary. */
	user_used = (user_used + 15U) & ~(size_t)15U;
	address = USER_BASE + user_used;

	/* Copies the characters and the terminator. */
	memcpy(user_memory + user_used, text, length);
	user_memory[user_used + length] = 0;
	user_used += length + 1U;

	/* Reports where the string is. */
	return address;
}

/* Lays a pointer table out in user memory, ending with a null, and gives its address. */
static uintptr_t
user_put_words(
	const uintptr_t *pointers,
	size_t count)
{
	user_word_t word;
	size_t index;
	uintptr_t address;

	/* Places the table at the next 16-byte boundary. */
	user_used = (user_used + 15U) & ~(size_t)15U;
	address = USER_BASE + user_used;

	/* Stores each pointer in the user's word size. */
	for (index = 0;
	     index < count;
	     index++) {
		word = (user_word_t)pointers[index];
		memcpy(user_memory + user_used + index * sizeof(word), &word, sizeof(word));
	}

	/* Stores the terminating null. */
	word = 0;
	memcpy(user_memory + user_used + count * sizeof(word), &word, sizeof(word));
	user_used += (count + 1U) * sizeof(word);

	/* Reports where the table is. */
	return address;
}

/* Gives the character at a position of one string of a group. */
static char
spec_char(
	const struct vector_spec *spec,
	size_t index,
	size_t position)
{
	/* A printable letter that depends on the group, the string and the position. */
	return (char)('a' + (spec->seed + index * 7U + position) % 26U);
}

/*
 * Lays a group of strings and the table that names them out in user memory.
 *
 * Gives the address of the table.  last_string, when given, receives the
 * address of the last string.
 */
static uintptr_t
user_put_spec(
	const struct vector_spec *spec,
	size_t *last_string)
{
	uintptr_t *pointers;
	char *text;
	size_t index;
	size_t position;
	uintptr_t table;

	/* Allocates the host-side scratch for the group. */
	pointers = malloc((spec->count + 1U) * sizeof(*pointers));
	text = malloc(spec->length + 1U);
	if (pointers == NULL || text == NULL) {
		printf("FAIL: host out of memory\n");
		exit(2);
	}

	/* Lays each string out and notes its address. */
	for (index = 0;
	     index < spec->count;
	     index++) {
		for (position = 0;
		     position < spec->length;
		     position++)
			text[position] = spec_char(spec, index, position);
		pointers[index] = user_put_string(text, spec->length);
	}

	/* Lays the table out. */
	table = user_put_words(pointers, spec->count);
	if (last_string != NULL && spec->count != 0)
		*last_string = pointers[spec->count - 1U];

	/* Gives the scratch back. */
	free(text);
	free(pointers);

	/* Reports where the table is. */
	return table;
}

/* Tells whether a table holds exactly the strings of a group, in order, then a null. */
static int
spec_matches(
	const struct vector_spec *spec,
	char *const *table)
{
	size_t index;
	size_t position;

	/* Checks each string's length and every character. */
	for (index = 0;
	     index < spec->count;
	     index++) {
		if (table[index] == NULL)
			return 0;
		if (strlen(table[index]) != spec->length)
			return 0;
		for (position = 0;
		     position < spec->length;
		     position++) {
			if (table[index][position] != spec_char(spec, index, position))
				return 0;
		}
	}

	/* The table ends with a null after the last string. */
	if (table[spec->count] != NULL)
		return 0;

	/* Succeeded: the table is the group. */
	return 1;
}

/*
 * Copies an argument vector and an environment vector the way a system call does.
 *
 * A null env_spec leaves the environment address zero, as a call with no
 * environment does.  The error of the first step that failed is reported.
 */
static int
run_copy(
	struct exec_args *args,
	const struct vector_spec *argv_spec,
	const struct vector_spec *env_spec)
{
	uintptr_t argv_address;
	uintptr_t env_address;
	int error;

	/* Lays both vectors out in user memory. */
	argv_address = user_put_spec(argv_spec, NULL);
	env_address = 0;
	if (env_spec != NULL)
		env_address = user_put_spec(env_spec, NULL);

	/* Copies the vectors, then builds the tables. */
	exec_args_init(args);
	error = exec_args_copy_vector(args, argv_address, 0, 0);
	if (error != 0)
		return error;
	error = exec_args_copy_vector(args, env_address, 1, 1);
	if (error != 0)
		return error;
	error = exec_args_finish(args);
	if (error != 0)
		return error;

	/* Succeeded: both tables are built. */
	return 0;
}

/* Copies two vectors and checks the tables hold exactly what was laid out. */
static int
run_and_check(
	const struct vector_spec *argv_spec,
	const struct vector_spec *env_spec,
	const char *what)
{
	struct exec_args args;
	static const struct vector_spec none = { 0, 0, 0 };
	const struct vector_spec *expected_env;
	int error;
	int matches;

	/* Starts from an empty user memory and allocator. */
	test_reset();

	/* Copies the vectors. */
	error = run_copy(&args, argv_spec, env_spec);
	test_expect(error == 0, what);
	if (error != 0) {
		exec_args_release(&args);
		return error;
	}

	/* An absent environment is an empty table. */
	expected_env = env_spec;
	if (expected_env == NULL)
		expected_env = &none;

	/* The tables hold the strings in order, argument table first. */
	matches = spec_matches(argv_spec, args.argv);
	test_expect(matches != 0, what);
	matches = spec_matches(expected_env, args.envp);
	test_expect(matches != 0, what);
	test_expect(args.argc == argv_spec->count, what);
	test_expect(args.envc == expected_env->count, what);

	/* Gives everything back and expects nothing left behind. */
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, what);

	/* Succeeded: the vectors were copied whole. */
	return 0;
}

/* The bytes of the budget a command line leaves free, or 0 when it has none. */
static size_t
budget_left(
	size_t items,
	size_t string_bytes)
{
	size_t table_bytes;

	/* The tables the budget charges: each item and the two nulls. */
	table_bytes = (items + 2U) * sizeof(user_word_t);
	if (table_bytes + string_bytes >= KERN_ARG_MAX)
		return 0;

	/* Reports how many bytes the budget has left after both. */
	return KERN_ARG_MAX - table_bytes - string_bytes;
}

/* Checks the command lines a build tool produces, from small to 200 KB. */
static void
test_typical(
	void)
{
	struct vector_spec argv_spec;
	struct vector_spec env_spec;

	/* A few short arguments and a short environment. */
	argv_spec.count = 3;
	argv_spec.length = 6;
	argv_spec.seed = 1;
	env_spec.count = 4;
	env_spec.length = 12;
	env_spec.seed = 9;
	run_and_check(&argv_spec, &env_spec, "a short command line is copied");

	/* 100 arguments of 100 bytes (10 KB). */
	argv_spec.count = 100;
	argv_spec.length = 100;
	run_and_check(&argv_spec, &env_spec, "100 arguments of 100 bytes");

	/* 1000 arguments of 40 bytes (41 KB, the case that failed at 16 KiB). */
	argv_spec.count = 1000;
	argv_spec.length = 40;
	run_and_check(&argv_spec, &env_spec, "1000 arguments of 40 bytes");

	/* 5 arguments of 4000 bytes (20 KB). */
	argv_spec.count = 5;
	argv_spec.length = 4000;
	run_and_check(&argv_spec, &env_spec, "5 arguments of 4000 bytes");

	/* One argument of 200000 bytes. */
	argv_spec.count = 1;
	argv_spec.length = 200000;
	run_and_check(&argv_spec, &env_spec, "one argument of 200000 bytes");

	/* A large argument vector and a large environment together. */
	argv_spec.count = 2000;
	argv_spec.length = 50;
	env_spec.count = 500;
	env_spec.length = 100;
	run_and_check(&argv_spec, &env_spec, "a large command line with a large environment");

	/* No environment at all. */
	run_and_check(&argv_spec, NULL, "an absent environment is an empty one");

	/* An empty environment vector (the table is only the null). */
	env_spec.count = 0;
	env_spec.length = 0;
	run_and_check(&argv_spec, &env_spec, "an empty environment vector");
}

/* Checks that the byte budget is exact: the limit passes and one byte more does not. */
static void
test_budget_edge(
	void)
{
	struct vector_spec argv_spec;
	struct vector_spec env_spec;
	size_t room;
	int error;
	struct exec_args args;

	/*
	 * The budget is 256 KiB, a quarter of the 1 MiB user stack.  The checks
	 * below build command lines from that size, so they are skipped when it
	 * is wrong rather than run with sizes that mean nothing.
	 */
	test_expect(KERN_ARG_MAX == 256U * 1024U, "the budget is 256 KiB");
	if (KERN_ARG_MAX != 256U * 1024U)
		return;

	/* Arguments alone: one string that fills the budget to the byte. */
	argv_spec.count = 1;
	argv_spec.seed = 3;
	argv_spec.length = budget_left(1, 0) - 1U;
	test_reset();
	error = run_copy(&args, &argv_spec, NULL);
	test_expect(error == 0, "an argument that fills the budget exactly is copied");
	test_expect(error != 0 || args.used + (args.argc + args.envc + 2U) * sizeof(user_word_t) == KERN_ARG_MAX,
		    "the exact-fit argument uses the whole budget");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the exact fit leaves nothing allocated");

	/* One byte more in the argument is too large. */
	argv_spec.length++;
	test_reset();
	error = run_copy(&args, &argv_spec, NULL);
	test_expect(error == E2BIG, "an argument one byte over the budget is E2BIG");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the argument over the budget leaves nothing allocated");

	/* Environment alone: a short argument and one environment string that fills the rest. */
	argv_spec.count = 1;
	argv_spec.length = 1;
	env_spec.count = 1;
	env_spec.seed = 5;
	room = budget_left(2, 2U + 0U);
	env_spec.length = room - 1U;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == 0, "an environment string that fills the budget exactly is copied");
	exec_args_release(&args);
	env_spec.length++;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == E2BIG, "an environment string one byte over the budget is E2BIG");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the environment over the budget leaves nothing allocated");

	/* Both vectors share the budget: many strings in each, to the byte. */
	argv_spec.count = 1000;
	argv_spec.length = 40;
	env_spec.count = 1000;
	env_spec.length = 40;
	room = budget_left(2000, 2000U * 41U);
	test_expect(room > 1U, "the many-string case leaves room for a final string");
	env_spec.count = 1001;
	env_spec.length = 40;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == 0, "1000 arguments and 1001 environment strings fit");
	exec_args_release(&args);

	/*
	 * A last environment string, longer than the rest, takes the vectors across
	 * the budget at a boundary only the shared count can find.
	 */
	argv_spec.count = 3000;
	argv_spec.length = 20;
	env_spec.count = 1;
	env_spec.length = budget_left(3001, 3000U * 21U) - 1U;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == 0, "arguments and a final environment string that fill the budget exactly");
	exec_args_release(&args);
	env_spec.length++;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == E2BIG, "arguments and a final environment string one byte over");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the shared budget refusal leaves nothing allocated");

	/* A string far over the budget is refused rather than read whole. */
	argv_spec.count = 1;
	argv_spec.length = 400000;
	test_reset();
	error = run_copy(&args, &argv_spec, NULL);
	test_expect(error == E2BIG, "an argument of 400000 bytes is E2BIG");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the huge argument leaves nothing allocated");
}

/* Checks the string block's growth: lengths around each capacity, and moved strings. */
static void
test_growth(
	void)
{
	static const size_t lengths[] = {
		INITIAL_BYTES - 3U,
		INITIAL_BYTES - 2U,
		INITIAL_BYTES - 1U,
		INITIAL_BYTES,
		INITIAL_BYTES + 1U,
		2U * INITIAL_BYTES - 2U,
		2U * INITIAL_BYTES - 1U,
		2U * INITIAL_BYTES,
		2U * INITIAL_BYTES + 1U,
		4U * INITIAL_BYTES - 1U,
		4U * INITIAL_BYTES,
		4U * INITIAL_BYTES + 1U
	};
	struct vector_spec argv_spec;
	struct vector_spec env_spec;
	size_t index;

	/* One long string first, so the first read has to grow the block. */
	argv_spec.count = 1;
	argv_spec.seed = 2;
	env_spec.count = 0;
	env_spec.length = 0;
	env_spec.seed = 0;
	for (index = 0;
	     index < sizeof(lengths) / sizeof(lengths[0]);
	     index++) {
		argv_spec.length = lengths[index];
		run_and_check(&argv_spec, &env_spec, "one string around a capacity boundary");
	}

	/* Several strings of such lengths, so earlier ones must survive each move. */
	argv_spec.count = 4;
	env_spec.count = 3;
	for (index = 0;
	     index < sizeof(lengths) / sizeof(lengths[0]);
	     index++) {
		argv_spec.length = lengths[index];
		env_spec.length = lengths[index] / 2U + 1U;
		run_and_check(&argv_spec, &env_spec, "strings that move with the block");
	}

	/* Many short strings, so the offset array grows several times. */
	argv_spec.count = 500;
	argv_spec.length = 3;
	env_spec.count = 700;
	env_spec.length = 5;
	run_and_check(&argv_spec, &env_spec, "enough strings to grow the offset array");
}

/* Checks the refusals of a malformed or faulting vector. */
static void
test_errors(
	void)
{
	struct exec_args args;
	struct vector_spec spec;
	uintptr_t pointers[3];
	uintptr_t table;
	size_t last;
	int error;
	size_t index;

	/* A missing argument vector is a fault. */
	test_reset();
	exec_args_init(&args);
	error = exec_args_copy_vector(&args, 0, 0, 0);
	test_expect(error == EFAULT, "a missing argument vector is EFAULT");
	exec_args_release(&args);

	/* An argument vector with no entries is invalid. */
	test_reset();
	exec_args_init(&args);
	table = user_put_words(NULL, 0);
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == EINVAL, "an empty argument vector is EINVAL");
	exec_args_release(&args);

	/* An empty environment vector is allowed, and so is a missing one. */
	test_reset();
	exec_args_init(&args);
	spec.count = 1;
	spec.length = 4;
	spec.seed = 0;
	table = user_put_spec(&spec, NULL);
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == 0, "a one-argument vector is copied");
	table = user_put_words(NULL, 0);
	error = exec_args_copy_vector(&args, table, 1, 1);
	test_expect(error == 0, "an empty environment vector is allowed");
	error = exec_args_finish(&args);
	test_expect(error == 0, "the tables are built for an empty environment");
	test_expect(args.envp[0] == NULL, "the environment table is only a null");
	exec_args_release(&args);

	/* A pointer table that runs off the mapping faults. */
	test_reset();
	exec_args_init(&args);
	spec.count = 3;
	spec.length = 8;
	table = user_put_spec(&spec, &last);
	user_limit = table + 2U * sizeof(user_word_t) + sizeof(user_word_t) / 2U;
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == EFAULT, "a pointer slot that straddles the end of the mapping is EFAULT");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the faulting table leaves nothing allocated");

	/* A pointer to unmapped memory faults. */
	test_reset();
	exec_args_init(&args);
	pointers[0] = USER_BASE + USER_SIZE + 64U;
	table = user_put_words(pointers, 1);
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == EFAULT, "a string pointer to unmapped memory is EFAULT");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the faulting string leaves nothing allocated");

	/* A long string whose terminator is missing before the mapping ends faults after growing. */
	test_reset();
	exec_args_init(&args);
	pointers[0] = USER_BASE + 4096U;
	table = user_put_words(pointers, 1);
	memset(user_memory + 4096U, 'z', 3U * INITIAL_BYTES);
	user_limit = USER_BASE + 4096U + 3U * INITIAL_BYTES;
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == EFAULT, "an unterminated string that runs off the mapping is EFAULT");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the unterminated string leaves nothing allocated");

	/* More entries than the vector limit is too large, however short the strings. */
	test_reset();
	exec_args_init(&args);
	{
		uintptr_t *many;
		uintptr_t empty;

		many = malloc((KERN_EXEC_VECTOR_MAX + 10U) * sizeof(*many));
		if (many == NULL)
			exit(2);
		empty = user_put_string("", 0);
		for (index = 0;
		     index < KERN_EXEC_VECTOR_MAX + 10U;
		     index++)
			many[index] = empty;
		table = user_put_words(many, KERN_EXEC_VECTOR_MAX + 10U);
		free(many);
	}
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == E2BIG, "more entries than the vector limit is E2BIG");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the over-long vector leaves nothing allocated");
}

/* Checks that the vectors must arrive in order, argument vector first, once each. */
static void
test_ordering(
	void)
{
	struct exec_args args;
	struct vector_spec spec;
	uintptr_t table;
	int error;

	spec.count = 2;
	spec.length = 3;
	spec.seed = 4;

	/* The environment cannot come first. */
	test_reset();
	exec_args_init(&args);
	table = user_put_spec(&spec, NULL);
	error = exec_args_copy_vector(&args, table, 1, 1);
	test_expect(error == EINVAL, "the environment before the arguments is EINVAL");
	exec_args_release(&args);

	/* The argument vector cannot be copied twice. */
	test_reset();
	exec_args_init(&args);
	table = user_put_spec(&spec, NULL);
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == 0, "the first argument vector is copied");
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == EINVAL, "a second argument vector is EINVAL");
	exec_args_release(&args);

	/* Tables cannot be built before the argument vector is in. */
	test_reset();
	exec_args_init(&args);
	error = exec_args_finish(&args);
	test_expect(error == EINVAL, "finishing with no argument vector is EINVAL");
	exec_args_release(&args);

	/* An object that only an init touched can be released, and releasing twice is harmless. */
	test_reset();
	exec_args_init(&args);
	exec_args_release(&args);
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "releasing an untouched object frees nothing");

	/* A completed object released twice frees its blocks once. */
	test_reset();
	exec_args_init(&args);
	table = user_put_spec(&spec, NULL);
	error = exec_args_copy_vector(&args, table, 0, 0);
	test_expect(error == 0, "the argument vector is copied for the double release");
	error = exec_args_finish(&args);
	test_expect(error == 0, "the tables are built for the double release");
	exec_args_release(&args);
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "a second release frees nothing more");
}

/* Refuses each allocation in turn and checks every refusal is clean. */
static void
test_allocation_failure(
	void)
{
	struct exec_args args;
	struct vector_spec argv_spec;
	struct vector_spec env_spec;
	size_t attempt;
	size_t refused;
	size_t successes;
	int error;

	/* A command line that takes several allocations: growth, offsets, and the tables. */
	argv_spec.count = 80;
	argv_spec.length = 200;
	argv_spec.seed = 6;
	env_spec.count = 40;
	env_spec.length = 300;
	env_spec.seed = 8;

	/* Refuses the first allocation, then the second, and so on until none is refused. */
	refused = 0;
	successes = 0;
	for (attempt = 1;
	     attempt < 64U;
	     attempt++) {
		test_reset();
		alloc_fail_at = attempt;
		error = run_copy(&args, &argv_spec, &env_spec);
		if (error == ENOMEM)
			refused++;
		if (error == 0)
			successes++;
		test_expect(error == ENOMEM || error == 0, "a refused allocation is reported as ENOMEM");
		exec_args_release(&args);
		test_expect(alloc_outstanding == 0, "a refused allocation leaves nothing allocated");
	}

	/* Some attempt was refused, and attempts past the last allocation succeeded. */
	test_expect(refused >= 4U, "at least four distinct allocations were refused");
	test_expect(successes >= 1U, "an attempt beyond the last allocation succeeded");
}

/* Checks the memory a command line takes follows its size. */
static void
test_memory_use(
	void)
{
	struct exec_args args;
	struct vector_spec argv_spec;
	struct vector_spec env_spec;
	int error;

	/* A short command line takes no block larger than one initial block. */
	argv_spec.count = 3;
	argv_spec.length = 20;
	argv_spec.seed = 1;
	env_spec.count = 20;
	env_spec.length = 30;
	env_spec.seed = 2;
	test_reset();
	error = run_copy(&args, &argv_spec, &env_spec);
	test_expect(error == 0, "a short command line is copied");
	test_expect(alloc_largest <= INITIAL_BYTES, "a short command line takes no more than one initial block");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the short command line leaves nothing allocated");

	/* A 200000-byte argument takes a block of about its size, not the whole budget doubled. */
	argv_spec.count = 1;
	argv_spec.length = 200000;
	test_reset();
	error = run_copy(&args, &argv_spec, NULL);
	test_expect(error == 0, "a 200000-byte argument is copied");
	test_expect(alloc_largest <= KERN_ARG_MAX, "no block is larger than the budget");
	test_expect(alloc_largest >= 200001U, "the block holds the whole argument");
	exec_args_release(&args);
	test_expect(alloc_outstanding == 0, "the large command line leaves nothing allocated");
}
