/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the tree of the locked ranges that keep pages of an object
 * (src/kern/vm/vm-lock-tree.c): insertion, removal, the covering search, the
 * order, the balance and the highest end of every subtree.
 *
 * The named checks give the expected answers by hand.  The model checks keep
 * the set of records beside the tree, recompute every node from scratch after
 * each step and compare the covering search with a scan of the set.
 *
 * Build and run: sh tests/vm-lock-tree-host-test.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include "kern/page.h"
#include "kern/vm/vm-lock-tree.h"

/* The byte offset of page number n of an object. */
#define AT(n)		((uint64_t)(n) * KERN_PAGE_SIZE)

#define POOL_RECORDS	10000U
#define MODEL_RECORDS	200U
#define RANDOM_STEPS	40000U

static unsigned checks;
static unsigned failures;
static int fatal_expected;
static void *fatal_jump[5];

/*
 * The records of the checks.  Their addresses rise with their index, which
 * lets a check choose the order of the addresses.
 */
static struct vm_lock_range pool[POOL_RECORDS];

/* Whether each record of the pool is in the tree under check. */
static unsigned char inside[POOL_RECORDS];

/* The records of one in-order walk of a tree. */
static const struct vm_lock_range *walked[POOL_RECORDS];
static unsigned walked_count;

static uint64_t random_state = 0x123456789abcdef1ULL;

/* Reports one failed check with the line it is at. */
#define CHECK(condition) \
	do { \
		checks++; \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
			if (failures > 20U) \
				exit(1); \
		} \
	} while (0)

/* Checks that a statement stops the kernel. */
#define CHECK_FATAL(statement) \
	do { \
		checks++; \
		fatal_expected = 1; \
		if (__builtin_setjmp(fatal_jump) == 0) { \
			statement; \
			printf("FAIL line %d: no fatal stop\n", __LINE__); \
			failures++; \
		} \
		fatal_expected = 0; \
	} while (0)

/* The kernel's fatal stop: the checks that expect one come back from it. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	if (fatal_expected)
		__builtin_longjmp(fatal_jump, 1);
	printf("FAIL: HAL_FATAL %s:%d %s\n", file, line, message);
	exit(3);
}

/* A number that looks random but is the same on every run. */
static unsigned
random_below(
	unsigned limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (unsigned)(random_state % limit);
}

/* Sets a record that is not in a tree to a range of pages of the object. */
static void
range_set(
	struct vm_lock_range *range,
	unsigned first,
	unsigned past)
{
	range->offset = AT(first);
	range->counted = AT(past) - AT(first);
}

/*
 * Recomputes a subtree from scratch, checks every node against it and collects
 * the records in order.  The height and the highest end it computed come back.
 */
static void
walk(
	const struct vm_lock_range *node,
	unsigned *height,
	uint64_t *end)
{
	unsigned left_height;
	unsigned right_height;
	uint64_t left_end;
	uint64_t right_end;
	uint64_t highest;

	if (node == NULL) {
		*height = 0;
		*end = 0;
		return;
	}

	walk(node->tree_left, &left_height, &left_end);
	if (walked_count < POOL_RECORDS)
		walked[walked_count] = node;
	walked_count++;
	walk(node->tree_right, &right_height, &right_end);

	highest = node->offset + node->counted;
	if (left_end > highest)
		highest = left_end;
	if (right_end > highest)
		highest = right_end;

	CHECK(node->tree_end == highest);
	CHECK(left_height <= right_height + 1U);
	CHECK(right_height <= left_height + 1U);
	*height = 1U + (left_height > right_height ? left_height : right_height);
	CHECK(node->tree_height == *height);
	*end = highest;
}

/* Checks the whole tree against the set of records that should be in it. */
static void
check_tree(
	const struct vm_lock_range *root)
{
	unsigned height;
	unsigned expected;
	unsigned index;
	uint64_t end;
	const struct vm_lock_range *before;
	const struct vm_lock_range *after;

	walked_count = 0;
	walk(root, &height, &end);

	expected = 0;
	for (index = 0; index < POOL_RECORDS; index++)
		expected += inside[index];
	CHECK(walked_count == expected);
	if (walked_count != expected || walked_count > POOL_RECORDS)
		return;

	/* Every record of the walk is one that should be there. */
	for (index = 0; index < walked_count; index++)
		CHECK(inside[walked[index] - pool] == 1);

	/* The order is by offset, then by address. */
	for (index = 1; index < walked_count; index++) {
		before = walked[index - 1U];
		after = walked[index];
		CHECK(before->offset < after->offset ||
		    (before->offset == after->offset && (uintptr_t)before < (uintptr_t)after));
	}
}

/* Answers the covering question by scanning the set of records. */
static int
model_covers(
	uint64_t offset)
{
	unsigned index;

	for (index = 0; index < POOL_RECORDS; index++) {
		if (!inside[index])
			continue;
		if (offset >= pool[index].offset && offset < pool[index].offset + pool[index].counted)
			return 1;
	}

	return 0;
}

/* Puts record number index of the pool into the tree. */
static void
put(
	struct vm_lock_range **root,
	unsigned index)
{
	*root = vm_lock_tree_insert(*root, &pool[index]);
	inside[index] = 1;
}

/* Takes record number index of the pool out of the tree. */
static void
take(
	struct vm_lock_range **root,
	unsigned index)
{
	*root = vm_lock_tree_remove(*root, &pool[index]);
	inside[index] = 0;
	CHECK(pool[index].tree_left == NULL);
	CHECK(pool[index].tree_right == NULL);
	CHECK(pool[index].tree_height == 0);
	CHECK(pool[index].tree_end == 0);
}

/* Forgets every record of the set, for a check that starts a new tree. */
static void
forget_all(
	void)
{
	unsigned index;

	for (index = 0; index < POOL_RECORDS; index++)
		inside[index] = 0;
}

/* The empty tree and a tree of one record. */
static void
check_single(
	void)
{
	struct vm_lock_range *root = NULL;

	forget_all();

	CHECK(vm_lock_tree_covers(NULL, 0) == 0);
	CHECK(vm_lock_tree_covers(NULL, AT(1)) == 0);
	CHECK(vm_lock_tree_covers(NULL, ~(uint64_t)0) == 0);

	/* Pages [2, 5). */
	range_set(&pool[0], 2, 5);
	put(&root, 0);
	check_tree(root);
	CHECK(root == &pool[0]);
	CHECK(vm_lock_tree_covers(root, AT(2) - 1U) == 0);
	CHECK(vm_lock_tree_covers(root, AT(2)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(5) - 1U) == 1);
	CHECK(vm_lock_tree_covers(root, AT(5)) == 0);

	take(&root, 0);
	CHECK(root == NULL);
}

/* Ranges that only touch, and the two ways the search goes down. */
static void
check_touching(
	void)
{
	struct vm_lock_range *root = NULL;

	forget_all();

	/* [0, 10) and [10, 20) pages: the end belongs to the second only. */
	range_set(&pool[0], 0, 10);
	range_set(&pool[1], 10, 20);
	put(&root, 0);
	put(&root, 1);
	check_tree(root);
	CHECK(vm_lock_tree_covers(root, AT(10) - 1U) == 1);
	CHECK(vm_lock_tree_covers(root, AT(10)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(20)) == 0);
	take(&root, 1);
	CHECK(vm_lock_tree_covers(root, AT(10)) == 0);
	take(&root, 0);

	/*
	 * The left subtree ends exactly at the offset, so only the right one
	 * can cover it: left [0, 10), middle [5, 6), right [8, 20).
	 */
	range_set(&pool[0], 5, 6);
	range_set(&pool[1], 0, 10);
	range_set(&pool[2], 8, 20);
	put(&root, 0);
	put(&root, 1);
	put(&root, 2);
	check_tree(root);
	CHECK(root == &pool[0]);
	CHECK(vm_lock_tree_covers(root, AT(10)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(19)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(20)) == 0);
	take(&root, 0);
	take(&root, 1);
	take(&root, 2);
	CHECK(root == NULL);

	/*
	 * The left subtree reaches past the offset: left [0, 100), middle
	 * [5, 6), right [8, 9).
	 */
	range_set(&pool[0], 5, 6);
	range_set(&pool[1], 0, 100);
	range_set(&pool[2], 8, 9);
	put(&root, 0);
	put(&root, 1);
	put(&root, 2);
	check_tree(root);
	CHECK(root == &pool[0]);
	CHECK(vm_lock_tree_covers(root, AT(50)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(7)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(100)) == 0);
}

/* Many records that start at the same offset, which many processes make. */
static void
check_same_offset(
	void)
{
	struct vm_lock_range *root = NULL;
	unsigned step;
	unsigned index;

	forget_all();

	/* 200 records from page 4, of one to seven pages; the longest ends at 11. */
	for (step = 0; step < 200U; step++) {
		index = (step * 73U) % 200U;
		range_set(&pool[index], 4, 5 + index % 7U);
		put(&root, index);
		check_tree(root);
	}
	CHECK(vm_lock_tree_covers(root, AT(3)) == 0);
	CHECK(vm_lock_tree_covers(root, AT(4)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(10)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(11)) == 0);

	for (step = 0; step < 200U; step++) {
		index = (step * 37U) % 200U;
		take(&root, index);
		check_tree(root);
		CHECK(vm_lock_tree_covers(root, AT(10)) == model_covers(AT(10)));
	}
	CHECK(root == NULL);

	/* The addresses fall in the order of insertion. */
	for (step = 0; step < 200U; step++) {
		index = 199U - step;
		range_set(&pool[index], 4, 5);
		put(&root, index);
		check_tree(root);
	}
	for (step = 0; step < 200U; step++) {
		take(&root, step);
		check_tree(root);
	}
	CHECK(root == NULL);
}

/* Ranges that hold one another, and one apart from them. */
static void
check_nested(
	void)
{
	struct vm_lock_range *root = NULL;

	forget_all();

	range_set(&pool[0], 0, 100);
	range_set(&pool[1], 10, 90);
	range_set(&pool[2], 20, 80);
	range_set(&pool[3], 30, 70);
	range_set(&pool[4], 40, 60);
	range_set(&pool[5], 45, 46);
	range_set(&pool[6], 200, 210);
	put(&root, 0);
	put(&root, 1);
	put(&root, 2);
	put(&root, 3);
	put(&root, 4);
	put(&root, 5);
	put(&root, 6);
	check_tree(root);

	CHECK(vm_lock_tree_covers(root, AT(0)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(99)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(100)) == 0);
	CHECK(vm_lock_tree_covers(root, AT(150)) == 0);
	CHECK(vm_lock_tree_covers(root, AT(200)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(210)) == 0);

	/* Without the outermost one the first ten pages are not covered. */
	take(&root, 0);
	check_tree(root);
	CHECK(vm_lock_tree_covers(root, AT(5)) == 0);
	CHECK(vm_lock_tree_covers(root, AT(15)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(89)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(90)) == 0);
}

/* Rising and falling offsets, checked after every step. */
static void
check_sorted(
	void)
{
	struct vm_lock_range *root = NULL;
	unsigned index;

	forget_all();

	for (index = 0; index < 300U; index++) {
		range_set(&pool[index], index, index + 1U + index % 4U);
		put(&root, index);
		check_tree(root);
	}
	CHECK(vm_lock_tree_covers(root, AT(302)) == 1);
	CHECK(vm_lock_tree_covers(root, AT(303)) == 0);
	for (index = 0; index < 300U; index++) {
		take(&root, index);
		check_tree(root);
	}
	CHECK(root == NULL);

	for (index = 0; index < 300U; index++) {
		range_set(&pool[index], 300U - index, 301U - index);
		put(&root, index);
		check_tree(root);
	}
	for (index = 300U; index > 0; index--) {
		take(&root, index - 1U);
		check_tree(root);
	}
	CHECK(root == NULL);
}

/* Random insertions and removals against the set of records. */
static void
check_random(
	void)
{
	struct vm_lock_range *root = NULL;
	unsigned step;
	unsigned index;
	unsigned first;
	uint64_t offset;

	forget_all();

	for (step = 0; step < RANDOM_STEPS; step++) {
		index = random_below(MODEL_RECORDS);
		if (inside[index]) {
			take(&root, index);
		} else {
			first = random_below(100);
			range_set(&pool[index], first, first + 1U + random_below(20));
			put(&root, index);
		}
		check_tree(root);

		offset = AT(random_below(130));
		CHECK(vm_lock_tree_covers(root, offset) == model_covers(offset));
		offset = AT(random_below(130)) + KERN_PAGE_SIZE - 1U;
		CHECK(vm_lock_tree_covers(root, offset) == model_covers(offset));
		if (failures != 0)
			return;
	}
}

/*
 * Ten thousand records: the tree stays low and a search looks at no more
 * nodes than the tree is high.
 */
static void
check_large(
	void)
{
	struct vm_lock_range *root = NULL;
	unsigned index;
	unsigned query;
	unsigned first;
	unsigned height;
	uint64_t offset;
	int answer;

	forget_all();

	for (index = 0; index < POOL_RECORDS; index++) {
		first = random_below(100000);
		range_set(&pool[index], first, first + 1U + random_below(3));
		put(&root, index);
	}
	check_tree(root);

	/* An AVL tree of 10000 nodes is 14 to 18 nodes high. */
	height = root->tree_height;
	CHECK(height >= 14U);
	CHECK(height <= 18U);

	for (query = 0; query < 20000U; query++) {
		offset = AT(random_below(100000));
		vm_lock_tree_visits = 0;
		answer = vm_lock_tree_covers(root, offset);
		CHECK(vm_lock_tree_visits >= 1U);
		CHECK(vm_lock_tree_visits <= height);
		if (query % 10U == 0)
			CHECK(answer == model_covers(offset));
		if (failures != 0)
			return;
	}

	for (index = 0; index < POOL_RECORDS; index += 2U)
		take(&root, index);
	check_tree(root);
	height = root->tree_height;
	for (query = 0; query < 2000U; query++) {
		offset = AT(random_below(100000));
		vm_lock_tree_visits = 0;
		answer = vm_lock_tree_covers(root, offset);
		CHECK(vm_lock_tree_visits <= height);
		CHECK(answer == model_covers(offset));
		if (failures != 0)
			return;
	}
}

/* What stops the kernel. */
static void
check_refusals(
	void)
{
	struct vm_lock_range *root = NULL;

	forget_all();

	range_set(&pool[0], 1, 2);
	range_set(&pool[1], 3, 4);
	range_set(&pool[2], 3, 4);
	CHECK_FATAL((void)vm_lock_tree_remove(NULL, &pool[0]));

	root = vm_lock_tree_insert(NULL, &pool[0]);
	root = vm_lock_tree_insert(root, &pool[1]);

	/* A record that was never put in, with the offset of one that was. */
	CHECK_FATAL((void)vm_lock_tree_remove(root, &pool[2]));
	CHECK_FATAL((void)vm_lock_tree_insert(root, &pool[0]));
}

int
main(
	void)
{
	check_single();
	check_touching();
	check_same_offset();
	check_nested();
	check_sorted();
	check_random();
	check_large();
	check_refusals();

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("vm-lock-tree-host-test: FAIL\n");
		return 1;
	}

	printf("vm-lock-tree-host-test: PASS\n");
	return 0;
}
