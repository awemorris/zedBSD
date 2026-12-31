/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memories, tables, globals, tags and exceptions of WebAssembly
 * (wasm/memory.c, wasm/table.c, wasm/tag.c) and the process's numbers of
 * function types (wasm/types.c).
 *
 * The four files are built with this test's allocator and address space, so
 * that any request of theirs can be failed and every reservation counted.  The
 * expected values are worked out from the rules of WebAssembly and of the
 * store, not read from the code.
 */

#include "vm/internal.h"
#include "vm/vm.h"
#include "vm/core.h"
#include "wasm/store.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"
#include "base/os-system.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The bytes of a page, written out here rather than taken from the code under test. */
#define TEST_PAGE		((size_t)65536U)

/* The values the test keeps pinned. */
#define TEST_SLOTS		8U

/* The types each thread asks for, and the threads. */
#define TEST_TYPES		10000U
#define TEST_THREADS		4U

/* The loop that makes memories and lets them go, and how many may wait to be collected. */
#define TEST_LIVES		200U
#define TEST_LIVES_WAITING	100U

/* The most parameters a tag takes, half numbers and half references in this test. */
#define TEST_TAG_PARAMETERS	1000U
#define TEST_TAG_HALF		500U

/* The heap, and the values it follows. */
static struct vm_heap *test_heap;
static vm_value test_slots[TEST_SLOTS];

/* The requests of the three files so far, and the one of them to fail (0 for none). */
static unsigned long test_requests;
static unsigned long test_fail_at;

/* The most bytes a reservation may ask for, the calls of reserve and of release that did something, and the live allocations. */
static size_t test_reserve_limit = SIZE_MAX;
static unsigned long test_reserve_calls;
static unsigned long test_reserves;
static unsigned long test_releases;
static long test_allocations;

/* The times a lent buffer of a memory told that it went. */
static unsigned test_buffers_gone;

/* The checks that failed. */
static unsigned test_failures;

/* What each thread was told of each type. */
static uint32_t test_numbers[TEST_THREADS][TEST_TYPES];

static void check(int condition, const char *row, const char *what);
static int test_request(void);
static void test_collect(void);
static unsigned long test_live(void);
static unsigned long test_map_lines(void);
static void test_type_bytes(uint32_t index, uint32_t length, uint8_t *bytes);
static void test_young_object(struct vm_weak *weak, vm_value *value);
static int test_followed(struct vm_weak *weak, vm_value slot, vm_value before);
static void test_memory_making(void);
static void test_memory_growing(void);
static void test_memory_life(void);
static void test_buffer_done(void *context);
static int test_buffer_give(struct vm_heap *heap, struct vm_realm *realm, struct wasm_memory *memory);
static void test_memory_buffer(void);
static void test_table_making(void);
static void test_table_writing(void);
static void test_table_collecting(void);
static void test_table_external(void);
static void test_variables(void);
static void test_tags(void);
static void test_tag_exceptions(struct vm_heap *heap, struct vm_realm *realm, uint32_t empty, uint32_t wide, uint32_t script);
static void test_bodies_of(void);
static void test_failing(void);
static void test_numbering_failing(void);
static void test_numbering(void);
static void test_numbering_full(void);
static void *test_number_thread(void *context);

/*
 * Makes a heap and runs every group of cases.
 */
int
main(
	void)
{
	int status;
	uint32_t slot;

	/* A line at a time, so that what was said stays when a case dies. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The program's threads, which the numbers of types are kept behind. */
	status = browser_threads_set(browser_threads_posix());
	if (status != 0)
		return 2;

	/* The heap, and the values the test holds. */
	status = vm_heap_create(&test_heap, 0);
	if (status != 0)
		return 2;
	vm_heap_set_stack_base(test_heap, __builtin_frame_address(0));
	memset(test_slots, 0, sizeof(test_slots));
	for (slot = 0; slot < TEST_SLOTS; slot++) {
		status = vm_pin_global(test_heap, &test_slots[slot]);
		if (status != 0)
			return 2;
	}

	/* The numbers of types come first, while the table of them was never made. */
	test_numbering_failing();

	/* What a memory, a table and a global do. */
	test_memory_making();
	test_memory_growing();
	test_memory_life();
	test_memory_buffer();
	test_table_making();
	test_table_writing();
	test_table_collecting();
	test_table_external();
	test_variables();
	test_tags();
	test_bodies_of();
	test_failing();

	/* The numbers again, from threads, and then until there are no more. */
	test_numbering();
	test_numbering_full();

	/* Everything the heap still has goes with it: no reservation and none of the tables' memory stays. */
	memset(test_slots, 0, sizeof(test_slots));
	vm_heap_destroy(test_heap);
	check(test_live() == 0UL, "destroy", "every reservation was given back");

	/*
	 * What stays is the types' table, which lasts as long as the process: its
	 * 1000000 entries, one array of chains, and the 977 chunks of 1024 types
	 * each that give the type of a number.
	 */
	check(test_allocations == 1000978L, "destroy", "only the types' table stays");

	/* The result. */
	if (test_failures != 0U) {
		printf("%u checks failed\n", test_failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all checks passed\n");
	return 0;
}

/* The three files' malloc. */
void *
wasm_test_malloc(
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* Counted while it is held. */
	memory = malloc(size);
	if (memory != NULL)
		test_allocations++;
	return memory;
}

/* The three files' calloc. */
void *
wasm_test_calloc(
	size_t count,
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* Counted while it is held. */
	memory = calloc(count, size);
	if (memory != NULL)
		test_allocations++;
	return memory;
}

/* The three files' realloc. */
void *
wasm_test_realloc(
	void *pointer,
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* A block that did not exist is a new one. */
	memory = realloc(pointer, size);
	if (memory != NULL && pointer == NULL)
		test_allocations++;
	return memory;
}

/* The three files' free. */
void
wasm_test_free(
	void *pointer)
{
	/* One less held. */
	if (pointer != NULL)
		test_allocations--;
	free(pointer);
}

/* The three files' reservation of address space. */
int
wasm_test_reserve(
	size_t size,
	void **memory)
{
	int failed;
	int status;

	/* Counted whether it is given or not. */
	test_reserve_calls++;
	*memory = NULL;

	/* The request may be the one to fail, or larger than the test allows. */
	failed = test_request();
	if (failed || size > test_reserve_limit)
		return ENOMEM;

	/* The real one. */
	status = wb_os_reserve(size, memory);
	if (status == 0)
		test_reserves++;
	return status;
}

/* The three files' commit. */
int
wasm_test_commit(
	void *memory,
	size_t offset,
	size_t size)
{
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return ENOMEM;

	/* The real one. */
	return wb_os_commit(memory, offset, size);
}

/* The three files' release. */
void
wasm_test_release(
	void *memory,
	size_t size)
{
	/* A block of nothing is not counted. */
	if (memory != NULL)
		test_releases++;
	wb_os_release(memory, size);
}

/* Records a failed check. */
static void
check(
	int condition,
	const char *row,
	const char *what)
{
	/* Only failures are reported. */
	if (condition)
		return;

	/* One line per failed check. */
	printf("FAIL %s: %s\n", row, what);
	test_failures++;
}

/* Counts a request and reports whether it is the one to fail. */
static int
test_request(
	void)
{
	/* The number of this one, from 1. */
	test_requests++;
	if (test_fail_at != 0UL && test_requests == test_fail_at)
		return 1;

	/* It goes on. */
	return 0;
}

/* A full collection, freeing the fixed bodies nothing reaches. */
static void
test_collect(
	void)
{
	struct vm_cover cover;

	/* A cover of a task with no script running above it. */
	cover = vm_cover_task_begin(test_heap);
	vm_heap_collect_covered(test_heap, cover);
	vm_cover_task_end(test_heap, cover);
}

/* The reservations that are held. */
static unsigned long
test_live(
	void)
{
	/* Those made and not given back. */
	return test_reserves - test_releases;
}

/* The mappings of the process, one line each. */
static unsigned long
test_map_lines(
	void)
{
	FILE *maps;
	unsigned long lines;
	int character;

	/* The kernel's list. */
	maps = fopen("/proc/self/maps", "r");
	if (maps == NULL)
		return 0UL;

	/* Counts the ends of lines. */
	lines = 0UL;
	for (;;) {
		character = fgetc(maps);
		if (character == EOF)
			break;
		if (character == '\n')
			lines++;
	}
	fclose(maps);

	/* The count. */
	return lines;
}

/* The bytes of the index-th type of length values: the digits of index in base six. */
static void
test_type_bytes(
	uint32_t index,
	uint32_t length,
	uint8_t *bytes)
{
	static const uint8_t kinds[6] = { 0x7f, 0x7e, 0x7d, 0x7c, 0x70, 0x6f };
	uint32_t at;

	/* One digit a value. */
	for (at = 0; at < length; at++) {
		bytes[at] = kinds[index % 6U];
		index /= 6U;
	}
}

/* Makes a young object, follows it weakly and keeps no pin of it. */
static void
test_young_object(
	struct vm_weak *weak,
	vm_value *value)
{
	struct vm_object *object;
	int status;

	/* The object, then the weak reference, which does not collect. */
	object = vm_object_create(test_heap, NULL);
	if (object == NULL)
		exit(2);
	*value = vm_value_cell(object);
	memset(weak, 0, sizeof(*weak));
	status = vm_weak_add(test_heap, weak, *value);
	if (status != 0)
		exit(2);
}

/* Tells whether a slot still names the object that the weak reference followed, after it was moved from before. */
static int
test_followed(
	struct vm_weak *weak,
	vm_value slot,
	vm_value before)
{
	/* It is alive, it moved, and the slot says where. */
	if (weak->value == VM_VALUE_EMPTY)
		return 0;
	if (weak->value == before)
		return 0;
	if (slot != weak->value)
		return 0;

	/* It was kept and followed. */
	return 1;
}

/* Creation of memories, where the address space runs short, and memories of no page. */
static void
test_memory_making(
	void)
{
	struct wasm_memory *memory;
	struct wasm_limits limits;
	unsigned long calls;
	size_t index;
	int status;
	int zero;

	/* One page, which may grow to three. */
	limits.minimum = 1U;
	limits.maximum = 3U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == 0, "create", "a memory of 1 to 3 pages is made");
	memory = wasm_memory_of(test_slots[0]);
	check(memory != NULL, "create", "the value is a memory");
	if (memory == NULL)
		return;
	check(memory->block->raw.size == TEST_PAGE, "create", "its size is one page");
	check(memory->block->pages == 1U && memory->block->most == 3U, "create", "one page now, three at most");
	check(memory->maximum == 3U, "create", "the declared maximum is kept");
	check(memory->block->raw.bytes != NULL && memory->block->reserved == 3U * TEST_PAGE, "create", "three pages are reserved");
	zero = 1;
	for (index = 0; index < TEST_PAGE; index++) {
		if (memory->block->raw.bytes[index] != 0U)
			zero = 0;
	}
	check(zero, "create", "the bytes are zero");

	/* No maximum, and one above what is allowed: both are reserved up to 32768 pages. */
	limits.minimum = 0U;
	limits.maximum = WASM_NONE;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL, "create", "a memory without a maximum is made");
	if (memory != NULL) {
		check(memory->block->most == 32768U, "create", "it may grow to 32768 pages");
		check(memory->block->reserved == (size_t)32768U * TEST_PAGE, "create", "which are reserved");
		check(memory->block->raw.size == 0U, "empty", "and has no bytes yet");
	}
	limits.maximum = 40000U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL && memory->block->most == 32768U, "create", "a larger maximum is cut to 32768 pages");

	/* A start above 32768 pages asks for nothing. */
	calls = test_reserve_calls;
	limits.minimum = 32769U;
	limits.maximum = WASM_NONE;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == ENOMEM, "create", "a start above 32768 pages is refused");
	check(test_reserve_calls == calls, "create", "without a reservation");
	check(test_slots[0] == VM_VALUE_UNDEFINED, "failure", "and without a value");

	/* A maximum below the start is no memory. */
	limits.minimum = 4U;
	limits.maximum = 3U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == EINVAL, "create", "a maximum below the start is refused");

	/* The address space runs short: halves until it is small enough (64 pages under a limit of 100). */
	test_reserve_limit = 100U * TEST_PAGE;
	limits.minimum = 1U;
	limits.maximum = WASM_NONE;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL, "reserve", "a memory is made where only a little space is left");
	if (memory != NULL)
		check(memory->block->most == 64U, "reserve", "which halves from 32768 pages to 64");

	/* The halving stops at the start. */
	test_reserve_limit = 40U * TEST_PAGE;
	limits.minimum = 40U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL && memory->block->most == 40U, "reserve", "the start is reserved where halving passes it");

	/* Not even the start: 32768 halves to 8 and then the start of 5 are tried (14 attempts). */
	test_reserve_limit = 0U;
	limits.minimum = 5U;
	calls = test_reserve_calls;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == ENOMEM, "reserve", "no space for the start is ENOMEM");
	check(test_reserve_calls - calls == 14UL, "reserve", "after 14 attempts");
	limits.minimum = 0U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == ENOMEM, "reserve", "a memory of no page asks for at least one");
	test_reserve_limit = SIZE_MAX;

	/* Nothing to hold and nothing to grow to: nothing is reserved. */
	calls = test_reserve_calls;
	limits.minimum = 0U;
	limits.maximum = 0U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL, "empty", "a memory of 0 pages is made");
	check(test_reserve_calls == calls, "empty", "without a reservation");
	if (memory != NULL) {
		check(memory->block->raw.bytes == NULL && memory->block->raw.size == 0U, "empty", "it has no bytes");
		check(wasm_memory_grow(test_heap, memory, 0U) == 0, "grow", "growing by 0 reports 0 pages");
		check(wasm_memory_grow(test_heap, memory, 1U) == -1, "grow", "it cannot grow");
	}

	/* A memory of no page that may have one. */
	limits.maximum = 1U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL && wasm_memory_grow(test_heap, memory, 1U) == 0, "empty", "0 pages grow to 1");
	if (memory != NULL)
		check(memory->block->raw.size == TEST_PAGE, "empty", "of 65536 bytes");
	test_slots[0] = VM_VALUE_UNDEFINED;
}

/* Growing, what the collector is told of, and the users of a block. */
static void
test_memory_growing(
	void)
{
	struct wasm_memory *memory;
	struct wasm_memory_block *block;
	struct vm_raw_memory *seen;
	struct wasm_limits limits;
	unsigned char *base;
	size_t external;
	unsigned long releases;
	size_t index;
	int status;
	int zero;

	/* The example: 1 page of at most 3 grows by 2 and then by no more. */
	limits.minimum = 1U;
	limits.maximum = 3U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL, "grow", "the memory is made");
	if (memory == NULL)
		return;
	seen = &memory->block->raw;
	base = seen->bytes;
	base[10] = 0x5aU;
	check(wasm_memory_grow(test_heap, memory, 2U) == 1, "grow", "grow(2) reports 1");
	check(seen->size == 196608U, "grown", "the size is 196608, which what points at the block sees");
	check(seen->bytes == base, "grown", "the address stays");
	check(base[10] == 0x5aU, "grown", "what was written stays");
	zero = 1;
	for (index = TEST_PAGE; index < 3U * TEST_PAGE; index++) {
		if (base[index] != 0U)
			zero = 0;
	}
	check(zero, "grown", "the new bytes are zero");
	base[3U * TEST_PAGE - 1U] = 1U;
	check(wasm_memory_grow(test_heap, memory, 1U) == -1, "grow", "grow(1) past the maximum reports -1");
	check(seen->size == 196608U, "grow", "and changes nothing");
	check(wasm_memory_grow(test_heap, memory, 0U) == 3, "grow", "grow(0) reports 3 pages");
	check(wasm_memory_grow(test_heap, memory, UINT32_MAX) == -1, "grow", "a huge count is refused");

	/* A commit that is refused changes nothing, and a later one works. */
	status = wasm_memory_new(test_heap, limits, &test_slots[1]);
	memory = wasm_memory_of(test_slots[1]);
	check(status == 0 && memory != NULL, "grow", "a second memory");
	if (memory == NULL)
		return;
	external = test_heap->space.external_used;
	test_requests = 0UL;
	test_fail_at = 1UL;
	check(wasm_memory_grow(test_heap, memory, 1U) == -1, "grow", "a refused commit reports -1");
	test_fail_at = 0UL;
	check(memory->block->raw.size == TEST_PAGE && memory->block->pages == 1U, "grow", "and changes nothing");
	check(test_heap->space.external_used == external, "pressure", "nor what the collector was told");
	check(wasm_memory_grow(test_heap, memory, 1U) == 1, "grow", "the next one succeeds");

	/* No page beyond 32768, whatever the maximum. */
	limits.minimum = 1U;
	limits.maximum = WASM_NONE;
	status = wasm_memory_new(test_heap, limits, &test_slots[2]);
	memory = wasm_memory_of(test_slots[2]);
	check(status == 0 && memory != NULL && wasm_memory_grow(test_heap, memory, 32768U) == -1, "grow", "32769 pages are refused");

	/* The collector is told of the committed bytes, and forgets them when the last user goes. */
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
	test_collect();
	external = test_heap->space.external_used;
	limits.minimum = 2U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && test_heap->space.external_used == external + 2U * TEST_PAGE, "pressure", "two pages are told of");
	if (memory != NULL)
		(void)wasm_memory_grow(test_heap, memory, 1U);
	check(test_heap->space.external_used == external + 3U * TEST_PAGE, "pressure", "grow adds its page");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_collect();
	check(test_heap->space.external_used == external, "pressure", "a dead memory is told of no more");

	/* A block that something else uses stays when the body dies. */
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	memory = wasm_memory_of(test_slots[0]);
	check(status == 0 && memory != NULL, "release", "a memory to share");
	if (memory == NULL)
		return;
	block = memory->block;
	check(block->uses == 1U, "release", "one user at first");
	block->uses++;
	releases = test_releases;
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_collect();
	check(test_releases == releases && block->uses == 1U, "release", "the block stays while it has a user");
	check(block->raw.bytes[0] == 0U, "release", "and its bytes are there");
	wasm_memory_block_release(block);
	check(test_releases == releases + 1UL, "release", "the last user gives the addresses back");
	wasm_memory_block_release(NULL);
}

/* The life of many memories: what nothing holds is collected, by the pressure of its bytes or by a collection asked for. */
static void
test_memory_life(
	void)
{
	struct wasm_limits limits;
	unsigned long lines;
	unsigned long after;
	unsigned long baseline;
	unsigned long most;
	unsigned index;
	int status;

	/* The memories of the earlier cases go first. */
	test_collect();
	baseline = test_live();
	lines = test_map_lines();

	/* Sixteen pages each (1 MiB), made and dropped; the end of a round is all the program visits. */
	limits.minimum = 16U;
	limits.maximum = WASM_NONE;
	most = 0UL;
	for (index = 0; index < TEST_LIVES; index++) {
		status = wasm_memory_new(test_heap, limits, &test_slots[0]);
		check(status == 0, "pressure", "a memory in the loop");
		test_slots[0] = VM_VALUE_UNDEFINED;
		vm_pin_round_end(test_heap);
		if (test_live() - baseline > most)
			most = test_live() - baseline;
	}
	printf("memories waiting to be collected, at most: %lu of %u\n", most, TEST_LIVES);
	check(most < TEST_LIVES_WAITING, "pressure", "the pressure of their bytes has them collected");

	/* And with a collection after each. */
	for (index = 0; index < TEST_LIVES; index++) {
		status = wasm_memory_new(test_heap, limits, &test_slots[0]);
		check(status == 0, "release", "a memory in the second loop");
		test_slots[0] = VM_VALUE_UNDEFINED;
		test_collect();
	}
	test_collect();
	check(test_live() == baseline, "release", "every memory gave its addresses back");
	after = test_map_lines();
	check(after <= lines + 8UL, "release", "the mappings do not add up");
}

/* What a lent buffer of a memory does when it goes, as the one Memory.buffer makes. */
static void
test_buffer_done(
	void *context)
{
	test_buffers_gone++;
	wasm_memory_block_release(context);
}

/* Lends the bytes of a memory as an ArrayBuffer its body keeps, as Memory.buffer does: 0 on success. */
static int
test_buffer_give(
	struct vm_heap *heap,
	struct vm_realm *realm,
	struct wasm_memory *memory)
{
	struct wasm_memory_block *block;
	vm_value buffer;
	size_t mark;
	int status;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &buffer);
	block = memory->block;
	wasm_memory_block_keep(block);
	status = js_typed_buffer_lend(realm, block->raw.bytes, (size_t)block->raw.size, test_buffer_done, block, &buffer);
	if (status != 0) {
		wasm_memory_block_release(block);
	} else {
		js_typed_buffer_hold(buffer);
		vm_native_write(heap, &memory->native, &memory->buffer, buffer);
	}
	vm_pin_leave(heap, mark);
	return status;
}

/* The buffer a memory gave: kept by its body, detached by a growth, and a user of the block of its own. */
static void
test_memory_buffer(
	void)
{
	static vm_value body;
	static vm_value seen;
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct wasm_memory *memory;
	struct wasm_memory_block *block;
	struct wasm_limits limits;
	unsigned long live;
	int64_t grown;
	int status;
	int held;

	/* A heap of its own, with a realm for the buffers. */
	test_collect();
	live = test_live();
	test_buffers_gone = 0U;
	status = vm_heap_create(&heap, 0);
	check(status == 0, "buffer", "a heap");
	vm_heap_set_stack_base(heap, __builtin_frame_address(0));
	status = vm_realm_create(heap, &realm);
	check(status == 0, "buffer", "a realm");
	status = js_install_builtins(realm);
	check(status == 0, "buffer", "the builtins");
	vm_heap_set_stack_base(heap, NULL);
	body = VM_VALUE_UNDEFINED;
	seen = VM_VALUE_UNDEFINED;
	status = vm_pin_global(heap, &body);
	check(status == 0, "buffer", "the body's slot");
	status = vm_pin_global(heap, &seen);
	check(status == 0, "buffer", "the buffer's slot");

	/* A memory of one page that may grow to four. */
	limits.minimum = 1U;
	limits.maximum = 4U;
	status = wasm_memory_new(heap, limits, &body);
	memory = wasm_memory_of(body);
	check(status == 0 && memory != NULL && memory->buffer == VM_VALUE_EMPTY, "buffer", "a memory without a buffer");
	if (memory == NULL)
		return;
	block = memory->block;

	/* The test takes a use of its own, so that the block can be read once the heap is done with it. */
	wasm_memory_block_keep(block);
	check(block->uses == 2U, "buffer", "the block counts a new user");

	/* The body alone keeps the buffer, which is a user of the block of its own. */
	status = test_buffer_give(heap, realm, memory);
	check(status == 0 && block->uses == 3U, "buffer", "a buffer uses the block");
	vm_heap_collect(heap);
	vm_heap_collect(heap);
	memory = wasm_memory_of(body);
	seen = vm_value_newest(memory->buffer);
	held = js_typed_buffer_held(seen);
	check(test_buffers_gone == 0U && held == 1 && !js_typed_detached(seen), "buffer", "the body keeps its buffer through collections");

	/* A growth that fails leaves it. */
	grown = wasm_memory_grow(heap, memory, 4U);
	check(grown == -1 && !js_typed_detached(seen) && memory->buffer != VM_VALUE_EMPTY, "buffer", "a failed growth leaves the buffer");

	/* A growth by nothing detaches it and forgets it. */
	grown = wasm_memory_grow(heap, memory, 0U);
	check(grown == 1 && js_typed_detached(seen) && memory->buffer == VM_VALUE_EMPTY, "buffer", "a growth by nothing detaches");

	/* And so does a growth by a page, with the address left where it was. */
	status = test_buffer_give(heap, realm, memory);
	seen = vm_value_newest(memory->buffer);
	grown = wasm_memory_grow(heap, memory, 1U);
	check(status == 0 && grown == 1 && js_typed_detached(seen) && memory->buffer == VM_VALUE_EMPTY, "buffer", "a growth detaches");
	check(memory->block == block && block->pages == 2U, "buffer", "the block is the same and larger");

	/* A buffer of the new size, then everything goes: the body and both buffers give up their uses. */
	status = test_buffer_give(heap, realm, memory);
	check(status == 0 && block->uses == 5U, "buffer", "each buffer is a user until it goes");
	body = VM_VALUE_UNDEFINED;
	seen = VM_VALUE_UNDEFINED;
	vm_heap_collect(heap);
	vm_heap_collect(heap);
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(test_buffers_gone == 3U && block->uses == 1U, "buffer", "every buffer told once and gave its use back");
	wasm_memory_block_release(block);
	check(test_live() == live, "buffer", "the addresses went back with the last use");
}

/* Creation of tables and their limits. */
static void
test_table_making(
	void)
{
	struct wasm_table *table;
	struct wasm_limits limits;
	uint32_t index;
	int status;
	int all;

	/* A table of nulls. */
	limits.minimum = 3U;
	limits.maximum = WASM_NONE;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[0]);
	table = wasm_table_of(test_slots[0]);
	check(status == 0 && table != NULL, "table", "a table of 3 nulls is made");
	if (table != NULL) {
		check(table->raw.count == 3U && table->type == WASM_TYPE_FUNCREF && table->maximum == WASM_NONE, "table", "its shape");
		all = 1;
		for (index = 0; index < table->raw.count; index++) {
			if (table->raw.items[index] != VM_VALUE_NULL)
				all = 0;
		}
		check(all, "table", "every item is null");
	}

	/* A table of one given value. */
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, vm_value_int32(7), &test_slots[1]);
	table = wasm_table_of(test_slots[1]);
	check(status == 0 && table != NULL, "table", "a table of a value is made");
	if (table != NULL)
		check(table->raw.items[0] == vm_value_int32(7) && table->raw.items[2] == vm_value_int32(7), "table", "every item is it");

	/* The most items, and one more. */
	limits.minimum = 10000000U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	check(status == 0, "table", "10000000 items are allowed");
	limits.minimum = 10000001U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	check(status == ENOMEM, "table", "10000001 are not");

	/* No items at all. */
	limits.minimum = 0U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	table = wasm_table_of(test_slots[2]);
	check(status == 0 && table != NULL && table->raw.count == 0U, "table", "an empty table");

	/* A type that is no reference, and a maximum below the start. */
	limits.minimum = 2U;
	status = wasm_table_new(test_heap, WASM_TYPE_I32, limits, VM_VALUE_NULL, &test_slots[2]);
	check(status == EINVAL, "table", "a table holds references only");
	limits.maximum = 1U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	check(status == EINVAL, "table", "a maximum below the start is refused");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
}

/* Reading, writing, filling, copying and growing tables. */
static void
test_table_writing(
	void)
{
	struct wasm_table *table;
	struct wasm_table *other;
	struct wasm_limits limits;
	vm_value values[3];
	vm_value got;
	uint32_t index;
	int status;
	int all;

	/* Eight items holding 0 to 7. */
	limits.minimum = 8U;
	limits.maximum = WASM_NONE;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[0]);
	table = wasm_table_of(test_slots[0]);
	check(status == 0 && table != NULL, "items", "a table of 8");
	if (table == NULL)
		return;
	for (index = 0; index < 8U; index++)
		(void)wasm_table_set(test_heap, table, index, vm_value_int32((int32_t)index));
	got = VM_VALUE_UNDEFINED;
	check(wasm_table_get(table, 7U, &got) == 0 && got == vm_value_int32(7), "items", "get reads");
	check(wasm_table_get(table, 8U, &got) == ERANGE, "items", "get past the end");
	check(wasm_table_set(test_heap, table, 8U, VM_VALUE_NULL) == ERANGE, "items", "set past the end");
	check(wasm_table_set(test_heap, table, UINT32_MAX, VM_VALUE_NULL) == ERANGE, "items", "set far past the end");

	/* A copy to the right over itself gives 0 1 0 1 2 3 4 5. */
	check(wasm_table_copy(test_heap, table, 2U, table, 0U, 6U) == 0, "items", "an overlapping copy upward");
	all = table->raw.items[0] == vm_value_int32(0) && table->raw.items[1] == vm_value_int32(1) &&
	    table->raw.items[2] == vm_value_int32(0) && table->raw.items[3] == vm_value_int32(1) &&
	    table->raw.items[4] == vm_value_int32(2) && table->raw.items[5] == vm_value_int32(3) &&
	    table->raw.items[6] == vm_value_int32(4) && table->raw.items[7] == vm_value_int32(5);
	check(all, "items", "reads the source before it writes");

	/* And to the left: from 2, six items to 0, gives 0 1 2 3 4 5 4 5. */
	check(wasm_table_copy(test_heap, table, 0U, table, 2U, 6U) == 0, "items", "an overlapping copy downward");
	all = table->raw.items[0] == vm_value_int32(0) && table->raw.items[1] == vm_value_int32(1) &&
	    table->raw.items[2] == vm_value_int32(2) && table->raw.items[5] == vm_value_int32(5) &&
	    table->raw.items[6] == vm_value_int32(4) && table->raw.items[7] == vm_value_int32(5);
	check(all, "items", "keeps the order");

	/* Ranges outside either table write nothing. */
	check(wasm_table_copy(test_heap, table, 7U, table, 0U, 2U) == ERANGE, "items", "a destination past the end");
	check(table->raw.items[7] == vm_value_int32(5), "items", "is not written");
	check(wasm_table_copy(test_heap, table, 0U, table, 7U, 2U) == ERANGE, "items", "a source past the end");
	check(table->raw.items[0] == vm_value_int32(0), "items", "writes nothing");
	check(wasm_table_copy(test_heap, table, UINT32_MAX, table, 0U, 2U) == ERANGE, "items", "an index that would wrap");
	check(wasm_table_copy(test_heap, table, 8U, table, 8U, 0U) == 0, "items", "no items at the end");
	check(wasm_table_copy(test_heap, table, 9U, table, 0U, 0U) == ERANGE, "items", "no items past the end");

	/* Between two tables. */
	limits.minimum = 4U;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[1]);
	other = wasm_table_of(test_slots[1]);
	check(status == 0 && other != NULL, "items", "a second table");
	if (other != NULL) {
		check(wasm_table_copy(test_heap, other, 1U, table, 3U, 3U) == 0, "items", "a copy between tables");
		check(other->raw.items[0] == VM_VALUE_NULL && other->raw.items[1] == vm_value_int32(3) &&
		    other->raw.items[3] == vm_value_int32(5), "items", "puts them in place");
		check(wasm_table_copy(test_heap, other, 2U, table, 0U, 3U) == ERANGE, "items", "the second table's end is checked");
	}

	/* Fill: two items from 1; past the end writes nothing. */
	check(wasm_table_fill(test_heap, table, 1U, 2U, vm_value_int32(9)) == 0, "items", "fill");
	check(table->raw.items[0] == vm_value_int32(0) && table->raw.items[1] == vm_value_int32(9) &&
	    table->raw.items[2] == vm_value_int32(9) && table->raw.items[3] == vm_value_int32(3), "items", "fills just those");
	check(wasm_table_fill(test_heap, table, 7U, 2U, vm_value_int32(9)) == ERANGE, "items", "fill past the end");
	check(table->raw.items[7] == vm_value_int32(5), "items", "writes nothing");
	check(wasm_table_fill(test_heap, table, 8U, 0U, VM_VALUE_NULL) == 0, "items", "an empty fill at the end");
	check(wasm_table_fill(test_heap, table, 9U, 0U, VM_VALUE_NULL) == ERANGE, "items", "an empty fill past the end");

	/* The copy of a segment's values into a table. */
	values[0] = vm_value_int32(100);
	values[1] = vm_value_int32(101);
	values[2] = vm_value_int32(102);
	check(wasm_table_init(test_heap, table, 5U, values, 3U) == 0, "items", "init");
	check(table->raw.items[5] == vm_value_int32(100) && table->raw.items[7] == vm_value_int32(102), "items", "copies the values");
	check(wasm_table_init(test_heap, table, 6U, values, 3U) == ERANGE, "items", "init past the end");
	check(table->raw.items[6] == vm_value_int32(101), "items", "writes nothing");
	check(wasm_table_init(test_heap, table, 8U, NULL, 0U) == 0, "items", "an empty init at the end");

	/* Grow: 2 items of at most 5. */
	limits.minimum = 2U;
	limits.maximum = 5U;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[2]);
	other = wasm_table_of(test_slots[2]);
	check(status == 0 && other != NULL, "items", "a table to grow");
	if (other != NULL) {
		check(wasm_table_grow(test_heap, other, 2U, vm_value_int32(4)) == 2, "items", "grow(2) reports 2");
		check(other->raw.count == 4U && other->raw.items[1] == VM_VALUE_NULL && other->raw.items[2] == vm_value_int32(4) &&
		    other->raw.items[3] == vm_value_int32(4), "items", "with the value in the new items");
		check(wasm_table_grow(test_heap, other, 2U, VM_VALUE_NULL) == -1, "items", "past the maximum is -1");
		check(other->raw.count == 4U, "items", "and changes nothing");
		check(wasm_table_grow(test_heap, other, 1U, VM_VALUE_NULL) == 4, "items", "to the maximum");
		check(wasm_table_grow(test_heap, other, 0U, VM_VALUE_NULL) == 5, "items", "grow(0) reports the count");
		check(wasm_table_grow(test_heap, other, UINT32_MAX, VM_VALUE_NULL) == -1, "items", "a huge count is refused");
	}
	limits.minimum = 1U;
	limits.maximum = WASM_NONE;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	other = wasm_table_of(test_slots[2]);
	check(status == 0 && other != NULL && wasm_table_grow(test_heap, other, 10000000U, VM_VALUE_NULL) == -1, "items",
	    "past 10000000 items is -1");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
}

/* The collector sees the items of a table that is not young, however they were written. */
static void
test_table_collecting(
	void)
{
	struct wasm_table *table;
	struct wasm_table *other;
	struct wasm_limits limits;
	struct vm_weak weak;
	vm_value object;
	vm_value before;
	vm_value values[1];
	uint32_t way;
	int status;

	/* A table and a second one, which have been through a collection. */
	limits.minimum = 4U;
	limits.maximum = WASM_NONE;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[0]);
	check(status == 0, "collect", "a table");
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[1]);
	check(status == 0, "collect", "another table");
	test_collect();
	table = wasm_table_of(test_slots[0]);
	other = wasm_table_of(test_slots[1]);
	if (table == NULL || other == NULL)
		return;

	/* A young object written in each way is kept by the table alone, and followed. */
	for (way = 0; way < 5U; way++) {
		test_young_object(&weak, &object);
		before = object;
		switch (way) {
		case 0U:
			status = wasm_table_set(test_heap, table, 0U, object);
			break;
		case 1U:
			status = wasm_table_fill(test_heap, table, 0U, 1U, object);
			break;
		case 2U:
			(void)wasm_table_set(test_heap, other, 0U, object);
			status = wasm_table_copy(test_heap, table, 0U, other, 0U, 1U);
			(void)wasm_table_set(test_heap, other, 0U, VM_VALUE_NULL);
			break;
		case 3U:
			values[0] = object;
			status = wasm_table_init(test_heap, table, 0U, values, 1U);
			break;
		default:
			status = 0;
			if (wasm_table_grow(test_heap, table, 1U, object) < 0)
				status = ENOMEM;
			break;
		}

		/* The write worked, and no value of the object stays outside the table. */
		check(status == 0, "collect", "the object is written");
		object = VM_VALUE_UNDEFINED;
		values[0] = VM_VALUE_UNDEFINED;

		/* A copy of the young cells, then a full collection. */
		vm_heap_minor_collect(test_heap);
		if (way == 4U)
			check(test_followed(&weak, table->raw.items[table->raw.count - 1U], before), "collect", "a grown item is followed");
		else
			check(test_followed(&weak, table->raw.items[0], before), "collect", "an item is followed");
		test_collect();
		check(weak.value != VM_VALUE_EMPTY, "collect", "a full collection keeps it too");
		vm_weak_remove(test_heap, &weak);
		(void)wasm_table_set(test_heap, table, 0U, VM_VALUE_NULL);
	}

	/* The first values of a new table are seen too. */
	test_young_object(&weak, &object);
	before = object;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, object, &test_slots[2]);
	object = VM_VALUE_UNDEFINED;
	table = wasm_table_of(test_slots[2]);
	vm_heap_minor_collect(test_heap);
	check(status == 0 && table != NULL && test_followed(&weak, table->raw.items[3], before), "collect", "the first values are followed");
	vm_weak_remove(test_heap, &weak);
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
}

/*
 * The collector is told of the 8 bytes each item of a table's room takes: at
 * the making, at each growth that needs more room (twice the room, or what is
 * asked, never past the maximum), and taken back when the table dies.
 */
static void
test_table_external(
	void)
{
	struct wasm_table *table;
	struct wasm_limits limits;
	size_t external;
	int status;

	/* The bodies of earlier cases go first. */
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
	test_collect();
	external = test_heap->space.external_used;

	/* Four items take 32 bytes; a table of none takes nothing. */
	limits.minimum = 4U;
	limits.maximum = WASM_NONE;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[0]);
	table = wasm_table_of(test_slots[0]);
	check(status == 0 && table != NULL, "external", "a table of 4");
	if (table == NULL)
		return;
	check(test_heap->space.external_used == external + 32U, "external", "4 items are told of");
	limits.minimum = 0U;
	status = wasm_table_new(test_heap, WASM_TYPE_EXTERNREF, limits, VM_VALUE_NULL, &test_slots[1]);
	check(status == 0 && test_heap->space.external_used == external + 32U, "external", "none are not");

	/* A growth past the room doubles it; one within the room tells nothing. */
	check(wasm_table_grow(test_heap, table, 1U, VM_VALUE_NULL) == 4, "external", "grow(1) past the room");
	check(test_heap->space.external_used == external + 64U, "external", "8 items of room are told of");
	check(wasm_table_grow(test_heap, table, 2U, VM_VALUE_NULL) == 5, "external", "grow(2) within the room");
	check(test_heap->space.external_used == external + 64U, "external", "and tells nothing");

	/* A growth whose memory is refused tells nothing. */
	test_requests = 0UL;
	test_fail_at = 1UL;
	check(wasm_table_grow(test_heap, table, 100U, VM_VALUE_NULL) == -1, "external", "a refused grow");
	test_fail_at = 0UL;
	check(test_heap->space.external_used == external + 64U, "external", "tells nothing either");

	/* A growth past twice the room takes what is asked: 107 items. */
	check(wasm_table_grow(test_heap, table, 100U, VM_VALUE_NULL) == 7, "external", "grow(100)");
	check(test_heap->space.external_used == external + 856U, "external", "107 items of room are told of");

	/* The maximum caps the room: 2 items of at most 3 have room for 3. */
	limits.minimum = 2U;
	limits.maximum = 3U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[2]);
	table = wasm_table_of(test_slots[2]);
	check(status == 0 && table != NULL, "external", "a table of 2 of at most 3");
	if (table != NULL)
		check(wasm_table_grow(test_heap, table, 1U, VM_VALUE_NULL) == 2, "external", "grow(1) to the maximum");
	check(test_heap->space.external_used == external + 856U + 24U, "external", "3 items of room, not 4");

	/* Dead tables are told of no more. */
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
	test_collect();
	check(test_heap->space.external_used == external, "external", "the dead tables give it back");
}

/* Globals. */
static void
test_variables(
	void)
{
	struct wasm_variable *variable;
	struct vm_weak weak;
	vm_value object;
	vm_value before;
	uint64_t *bits;
	int status;

	/* A mutable number. */
	status = wasm_variable_new(test_heap, WASM_TYPE_I64, 1U, 0x123456789abcdef0ULL, VM_VALUE_NULL, &test_slots[0]);
	variable = wasm_variable_of(test_slots[0]);
	check(status == 0 && variable != NULL, "global", "a global is made");
	if (variable == NULL)
		return;
	check(variable->type == WASM_TYPE_I64 && variable->changes == 1U && variable->bits == 0x123456789abcdef0ULL, "global",
	    "its type, whether it changes, and its bits");
	bits = &variable->bits;
	test_collect();
	variable = wasm_variable_of(test_slots[0]);
	check(variable != NULL && &variable->bits == bits, "global", "the place of its bits stays");

	/* A reference that is young. */
	test_young_object(&weak, &object);
	before = object;
	status = wasm_variable_new(test_heap, WASM_TYPE_EXTERNREF, 0U, 0U, object, &test_slots[1]);
	object = VM_VALUE_UNDEFINED;
	variable = wasm_variable_of(test_slots[1]);
	vm_heap_minor_collect(test_heap);
	check(status == 0 && variable != NULL && test_followed(&weak, variable->reference, before), "global", "a reference is followed");
	vm_weak_remove(test_heap, &weak);

	/* A type that is none. */
	status = wasm_variable_new(test_heap, 0x11U, 0U, 0U, VM_VALUE_NULL, &test_slots[2]);
	check(status == EINVAL, "global", "an unknown type is refused");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
}

/* Tags and the exceptions of them, in a heap and a realm of their own. */
static void
test_tags(
	void)
{
	static uint8_t bytes[TEST_TAG_PARAMETERS];
	struct vm_heap *heap;
	struct vm_realm *realm;
	uint32_t empty;
	uint32_t wide;
	uint32_t script;
	uint32_t index;
	int status;

	/* A heap with a realm, whose objects are the exceptions. */
	status = vm_heap_create(&heap, 0);
	check(status == 0, "tag", "a heap");
	vm_heap_set_stack_base(heap, __builtin_frame_address(0));
	status = vm_realm_create(heap, &realm);
	check(status == 0, "tag", "a realm");
	status = js_install_builtins(realm);
	check(status == 0, "tag", "the builtins");
	vm_heap_set_stack_base(heap, NULL);

	/* The types: no parameters, the most of them with references at each odd place, and one externref. */
	for (index = 0U; index < TEST_TAG_PARAMETERS; index++) {
		bytes[index] = WASM_TYPE_I32;
		if (index % 2U != 0U)
			bytes[index] = WASM_TYPE_EXTERNREF;
	}

	status = wasm_type_number(bytes, 0U, 0U, &empty);
	check(status == 0, "tag", "a type of nothing");
	status = wasm_type_number(bytes, TEST_TAG_PARAMETERS, 0U, &wide);
	check(status == 0, "tag", "a type of a thousand parameters");
	bytes[0] = WASM_TYPE_EXTERNREF;
	status = wasm_type_number(bytes, 1U, 0U, &script);
	check(status == 0, "tag", "a type of one externref");

	test_tag_exceptions(heap, realm, empty, wide, script);

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* Makes tags of the types and exceptions of them, writes them and reads them back after collections. */
static void
test_tag_exceptions(
	struct vm_heap *heap,
	struct vm_realm *realm,
	uint32_t empty,
	uint32_t wide,
	uint32_t script)
{
	static vm_value tag;
	static vm_value other;
	static vm_value prototype;
	static vm_value exception;
	static vm_value value;
	static vm_value object;
	static uint8_t result_type[] = {WASM_TYPE_I32};
	struct wasm_tag_body *body;
	struct wasm_exception *carried;
	struct vm_weak weak;
	uint64_t *numbers;
	vm_value *references;
	vm_value before;
	uint32_t results;
	uint32_t index;
	int whole;
	int status;

	/* Slots of this heap's. */
	tag = VM_VALUE_UNDEFINED;
	other = VM_VALUE_UNDEFINED;
	exception = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	object = VM_VALUE_UNDEFINED;
	prototype = vm_value_cell(realm->object_prototype);
	status = vm_pin_global(heap, &tag);
	if (status == 0)
		status = vm_pin_global(heap, &other);
	if (status == 0)
		status = vm_pin_global(heap, &prototype);
	if (status == 0)
		status = vm_pin_global(heap, &exception);
	if (status == 0)
		status = vm_pin_global(heap, &value);
	if (status == 0)
		status = vm_pin_global(heap, &object);
	check(status == 0, "tag", "the slots");

	/* A tag of nothing, and the script's tag of one externref. */
	status = wasm_tag_new(heap, empty, 0, &tag);
	body = wasm_tag_of(tag);
	check(status == 0 && body != NULL && body->type_number == empty && body->numbers == 0U && body->references == 0U &&
	    body->script == 0U, "tag", "a tag of nothing");
	status = wasm_tag_new(heap, script, 1, &other);
	body = wasm_tag_of(other);
	check(status == 0 && body != NULL && body->numbers == 0U && body->references == 1U && body->script == 1U, "tag",
	    "a script's tag");

	/* What is refused. */
	status = wasm_tag_new(heap, UINT32_MAX, 0, &value);
	check(status == EINVAL, "tag", "a number of no type is refused");
	status = wasm_tag_new(heap, wide, 1, &value);
	check(status == EINVAL, "tag", "a script's tag of another type is refused");
	status = wasm_type_number(result_type, 0U, 1U, &results);
	if (status == 0)
		status = wasm_tag_new(heap, results, 0, &value);
	check(status == EINVAL, "tag", "a type with a result is refused");

	/* An exception of nothing. */
	status = wasm_exception_new(realm, &tag, &prototype, &exception);
	carried = wasm_exception_of_object(exception);
	check(status == 0 && carried != NULL && carried->numbers == 0U && carried->references == 0U && carried->tag == tag,
	    "exception", "one of nothing");
	check(wasm_tag_of_object(exception) == NULL && wasm_tag_of(exception) == NULL, "exception", "it is no tag");
	check(wasm_exception_of_object(vm_value_int32(3)) == NULL && wasm_exception_of_object(VM_VALUE_NULL) == NULL &&
	    wasm_exception_of_object(VM_VALUE_EMPTY) == NULL && wasm_exception_of_object(VM_VALUE_UNDEFINED) == NULL &&
	    wasm_exception_of_object(tag) == NULL && wasm_exception_of_object(prototype) == NULL, "exception",
	    "numbers, constants, a tag's body and a plain object are none");
	status = wasm_exception_new(realm, &prototype, &prototype, &value);
	check(status == EINVAL, "exception", "a value that is no tag is refused");

	/* The object of a tag shows its body; the body of the value is no object. */
	status = vm_object_new(heap, realm->object_prototype, &object);
	body = wasm_tag_of(tag);
	if (status == 0 && body != NULL)
		vm_native_tie(heap, &body->native, &vm_object_of(object)->cell);
	check(status == 0 && wasm_tag_of_object(object) == body && wasm_tag_of(object) == NULL &&
	    wasm_exception_of_object(object) == NULL, "tag", "the object of a tag");

	/* The most parameters: numbers and references apart, written after it is made. */
	status = wasm_tag_new(heap, wide, 0, &tag);
	body = wasm_tag_of(tag);
	check(status == 0 && body != NULL && body->numbers == TEST_TAG_HALF && body->references == TEST_TAG_HALF, "exception",
	    "a tag of a thousand parameters");
	status = wasm_exception_new(realm, &tag, &prototype, &exception);
	carried = wasm_exception_of_object(exception);
	check(status == 0 && carried != NULL && carried->numbers == TEST_TAG_HALF && carried->references == TEST_TAG_HALF,
	    "exception", "one of a thousand");
	if (carried == NULL)
		return;

	numbers = wasm_exception_numbers(carried);
	references = wasm_exception_references(carried);
	whole = 1;
	for (index = 0U; index < TEST_TAG_HALF; index++) {
		if (numbers[index] != 0U || references[index] != VM_VALUE_NULL)
			whole = 0;
		numbers[index] = 0x100000000ULL * index + 7U;
	}

	check(whole == 1, "exception", "the numbers are zero and the references null");

	/* Each reference is a young object of its own; what the body refers to is followed. */
	for (index = 0U; index < TEST_TAG_HALF; index++) {
		status = vm_object_new(heap, realm->object_prototype, &value);
		if (status != 0)
			break;
		status = vm_property_put_own(heap, &value, vm_value_int32(0), &tag, VM_PROPERTY_DEFAULT);
		if (status != 0)
			break;
		vm_native_write(heap, &carried->native, &references[index], value);
	}

	check(status == 0, "exception", "the references are written");
	before = references[0];
	memset(&weak, 0, sizeof(weak));
	status = vm_weak_add(heap, &weak, before);
	check(status == 0, "exception", "a weak reference");
	value = VM_VALUE_UNDEFINED;
	tag = VM_VALUE_UNDEFINED;
	vm_heap_minor_collect(heap);
	vm_heap_collect(heap);
	carried = wasm_exception_of_object(exception);
	check(carried != NULL, "exception", "it is kept through collections");
	if (carried == NULL)
		return;

	numbers = wasm_exception_numbers(carried);
	references = wasm_exception_references(carried);
	whole = 1;
	for (index = 0U; index < TEST_TAG_HALF; index++) {
		if (numbers[index] != 0x100000000ULL * index + 7U || !vm_value_is_object(references[index]))
			whole = 0;
	}

	check(whole == 1, "exception", "the numbers and the references are what was written");
	check(weak.value != VM_VALUE_EMPTY && vm_same_object(weak.value, references[0]), "exception", "a reference is followed");
	body = wasm_tag_of(carried->tag);
	check(body != NULL && body->numbers == TEST_TAG_HALF, "exception", "the exception keeps its tag");
	vm_weak_remove(heap, &weak);
}

/* Which values are which body. */
static void
test_bodies_of(
	void)
{
	struct wasm_limits limits;
	struct vm_object *object;
	int status;

	/* One of each. */
	limits.minimum = 1U;
	limits.maximum = 1U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	check(status == 0, "of", "a memory");
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[1]);
	check(status == 0, "of", "a table");
	status = wasm_variable_new(test_heap, WASM_TYPE_I32, 0U, 1U, VM_VALUE_NULL, &test_slots[2]);
	check(status == 0, "of", "a global");
	object = vm_object_create(test_heap, NULL);
	test_slots[3] = vm_value_cell(object);

	/* Each is its own kind and no other. */
	check(wasm_memory_of(test_slots[0]) != NULL && wasm_table_of(test_slots[0]) == NULL && wasm_variable_of(test_slots[0]) == NULL,
	    "of", "a memory is a memory");
	check(wasm_table_of(test_slots[1]) != NULL && wasm_memory_of(test_slots[1]) == NULL, "of", "a table is a table");
	check(wasm_variable_of(test_slots[2]) != NULL && wasm_table_of(test_slots[2]) == NULL, "of", "a global is a global");
	check(wasm_memory_of(test_slots[3]) == NULL && wasm_table_of(test_slots[3]) == NULL, "of", "an object is none");
	check(wasm_memory_of(vm_value_int32(1)) == NULL && wasm_memory_of(VM_VALUE_NULL) == NULL &&
	    wasm_table_of(VM_VALUE_UNDEFINED) == NULL, "of", "numbers and constants are none");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_slots[2] = VM_VALUE_UNDEFINED;
	test_slots[3] = VM_VALUE_UNDEFINED;
}

/* Every request of the three files failed once, and the heap's own for a body. */
static void
test_failing(
	void)
{
	struct wasm_memory *memory;
	struct wasm_table *table;
	struct wasm_limits limits;
	unsigned long live;
	long allocations;
	size_t external;
	unsigned long at;
	vm_value *items;
	int64_t grown;
	int status;

	/* The bodies of earlier cases go first. */
	test_collect();
	live = test_live();
	allocations = test_allocations;
	external = test_heap->space.external_used;
	limits.minimum = 2U;
	limits.maximum = 4U;

	/* A memory: its block, its reservation and its commit. */
	for (at = 1UL; at < 100UL; at++) {
		test_requests = 0UL;
		test_fail_at = at;
		status = wasm_memory_new(test_heap, limits, &test_slots[0]);
		test_fail_at = 0UL;
		if (test_requests < at)
			break;

		/* A reservation that fails is halved and tried again, which may still succeed. */
		if (status == 0) {
			test_slots[0] = VM_VALUE_UNDEFINED;
			test_collect();
			continue;
		}
		check(status == ENOMEM && test_slots[0] == VM_VALUE_UNDEFINED, "failure", "a memory that fails is ENOMEM");
		check(test_live() == live && test_allocations == allocations, "failure", "and leaves nothing");
		check(test_heap->space.external_used == external, "failure", "and tells of nothing");
	}
	check(at > 3UL, "failure", "the requests of a memory were failed one by one");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_collect();

	/* The body of a memory. */
	test_heap->space.modes.fail = test_heap->space.allocations + 1U;
	status = wasm_memory_new(test_heap, limits, &test_slots[0]);
	test_heap->space.modes.fail = 0U;
	check(status == ENOMEM && test_slots[0] == VM_VALUE_UNDEFINED, "failure", "no body is ENOMEM");
	check(test_live() == live && test_allocations == allocations, "failure", "and the block goes");

	/* A table and its items. */
	limits.minimum = 100U;
	limits.maximum = WASM_NONE;
	for (at = 1UL; at < 100UL; at++) {
		test_requests = 0UL;
		test_fail_at = at;
		status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[0]);
		test_fail_at = 0UL;
		if (test_requests < at)
			break;
		check(status == ENOMEM && test_slots[0] == VM_VALUE_UNDEFINED, "failure", "a table that fails is ENOMEM");
		check(test_allocations == allocations, "failure", "and leaves nothing");
	}
	check(at == 2UL, "failure", "a table asks for its items");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_collect();
	allocations = test_allocations;
	test_heap->space.modes.fail = test_heap->space.allocations + 1U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[0]);
	test_heap->space.modes.fail = 0U;
	check(status == ENOMEM && test_slots[0] == VM_VALUE_UNDEFINED, "failure", "no body for a table is ENOMEM");
	check(test_allocations == allocations, "failure", "and the items go");

	/* Growing a table past its room. */
	limits.minimum = 2U;
	status = wasm_table_new(test_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &test_slots[0]);
	table = wasm_table_of(test_slots[0]);
	check(status == 0 && table != NULL, "failure", "a table to grow");
	if (table != NULL) {
		items = table->raw.items;
		test_requests = 0UL;
		test_fail_at = 1UL;
		grown = wasm_table_grow(test_heap, table, 100U, VM_VALUE_NULL);
		test_fail_at = 0UL;
		check(grown == -1, "failure", "a refused growth of the items is -1");
		check(table->raw.count == 2U && table->room == 2U && table->raw.items == items, "failure", "and changes nothing");
		check(wasm_table_grow(test_heap, table, 100U, VM_VALUE_NULL) == 2, "failure", "the next one succeeds");
	}

	/* A memory that cannot commit more. */
	limits.minimum = 1U;
	limits.maximum = 8U;
	status = wasm_memory_new(test_heap, limits, &test_slots[1]);
	memory = wasm_memory_of(test_slots[1]);
	check(status == 0 && memory != NULL, "failure", "a memory to grow");
	if (memory != NULL) {
		test_requests = 0UL;
		test_fail_at = 1UL;
		grown = wasm_memory_grow(test_heap, memory, 2U);
		test_fail_at = 0UL;
		check(grown == -1 && memory->block->pages == 1U, "failure", "a refused commit is -1 and changes nothing");
	}

	/* The body of a global. */
	test_heap->space.modes.fail = test_heap->space.allocations + 1U;
	status = wasm_variable_new(test_heap, WASM_TYPE_I32, 0U, 0U, VM_VALUE_NULL, &test_slots[2]);
	test_heap->space.modes.fail = 0U;
	check(status == ENOMEM && test_slots[2] == VM_VALUE_UNDEFINED, "failure", "no body for a global is ENOMEM");
	test_slots[0] = VM_VALUE_UNDEFINED;
	test_slots[1] = VM_VALUE_UNDEFINED;
	test_collect();
}

/* A failed request leaves the numbers as they were, also while the table of them is made and grows. */
static void
test_numbering_failing(
	void)
{
	uint8_t bytes[8];
	uint32_t number;
	uint32_t first;
	uint32_t again;
	unsigned long at;
	uint32_t index;
	int status;

	/* The very first type needs the table and an entry; each may fail. */
	test_type_bytes(0U, 5U, bytes);
	for (at = 1UL; at < 10UL; at++) {
		test_requests = 0UL;
		test_fail_at = at;
		status = wasm_type_number(bytes, 3U, 2U, &number);
		test_fail_at = 0UL;
		if (test_requests < at)
			break;
		check(status == ENOMEM && number == 0U, "failure", "a type that cannot be kept is ENOMEM");
	}
	check(at == 3UL && status == 0 && number == 1U, "number", "the first type is number 1");

	/* Past the first size of the table, with the first request of each one failed. */
	first = number;
	for (index = 1U; index < 1200U; index++) {
		test_type_bytes(index, 5U, bytes);
		test_requests = 0UL;
		test_fail_at = 1UL;
		status = wasm_type_number(bytes, 3U, 2U, &number);
		test_fail_at = 0UL;
		if (status == ENOMEM)
			status = wasm_type_number(bytes, 3U, 2U, &number);
		if (status != 0 || number != first + index) {
			check(0, "number", "types are numbered one after another");
			break;
		}
	}

	/* And each is found again. */
	for (index = 0U; index < 1200U; index++) {
		test_type_bytes(index, 5U, bytes);
		status = wasm_type_number(bytes, 3U, 2U, &again);
		if (status != 0 || again != first + index) {
			check(0, "number", "a type keeps its number");
			break;
		}
	}

	/* The same values as parameters or as results are other types; no values are a type too. */
	bytes[0] = 0x7fU;
	check(wasm_type_number(bytes, 1U, 0U, &number) == 0, "number", "(i32) -> ()");
	check(wasm_type_number(bytes, 0U, 1U, &again) == 0, "number", "() -> (i32)");
	check(number != again, "number", "differ");
	check(wasm_type_number(NULL, 0U, 0U, &number) == 0 && wasm_type_number(NULL, 0U, 0U, &again) == 0 && number == again &&
	    number != 0U, "number", "() -> () has one number");
	check(wasm_type_number(bytes, 1001U, 0U, &number) == EINVAL, "number", "more parameters than a module may have are refused");
}

/* Four threads ask for the same 10000 types in other orders. */
static void
test_numbering(
	void)
{
	static const uint32_t steps[TEST_THREADS] = { 1U, 3U, 7U, 9U };
	pthread_t threads[TEST_THREADS];
	uint32_t arguments[TEST_THREADS];
	unsigned char *seen;
	uint32_t highest;
	uint32_t index;
	uint32_t thread;
	int status;
	int same;

	/* Each thread walks the types by its own step. */
	for (thread = 0; thread < TEST_THREADS; thread++) {
		arguments[thread] = steps[thread] | (thread << 16);
		status = pthread_create(&threads[thread], NULL, test_number_thread, &arguments[thread]);
		check(status == 0, "number", "a thread starts");
	}
	for (thread = 0; thread < TEST_THREADS; thread++)
		(void)pthread_join(threads[thread], NULL);

	/* All were told the same, and no two types the same number. */
	same = 1;
	highest = 0U;
	for (index = 0; index < TEST_TYPES; index++) {
		for (thread = 1; thread < TEST_THREADS; thread++) {
			if (test_numbers[thread][index] != test_numbers[0][index])
				same = 0;
		}
		if (test_numbers[0][index] > highest)
			highest = test_numbers[0][index];
	}
	check(same, "number", "every thread is told the same numbers");
	seen = calloc((size_t)highest + 1U, 1U);
	if (seen == NULL)
		exit(2);
	same = 1;
	for (index = 0; index < TEST_TYPES; index++) {
		if (test_numbers[0][index] == 0U || seen[test_numbers[0][index]] != 0U)
			same = 0;
		seen[test_numbers[0][index]] = 1U;
	}
	free(seen);
	check(same, "number", "and no two types share one");
}

/* One thread's walk of the types; its argument is the step, and the thread's number above it. */
static void *
test_number_thread(
	void *context)
{
	uint8_t bytes[6];
	uint32_t argument;
	uint32_t step;
	uint32_t thread;
	uint32_t turn;
	uint32_t index;
	uint32_t number;
	int status;

	/* What this one does. */
	argument = *(const uint32_t *)context;
	step = argument & 0xffffU;
	thread = argument >> 16;

	/* Every type once, three parameters and three results. */
	for (turn = 0; turn < TEST_TYPES; turn++) {
		index = (turn * step + thread) % TEST_TYPES;
		test_type_bytes(index, 6U, bytes);
		status = wasm_type_number(bytes, 3U, 3U, &number);
		if (status == 0)
			test_numbers[thread][index] = number;
	}
	return NULL;
}

/* At most 1000000 kinds of types. */
static void
test_numbering_full(
	void)
{
	uint8_t bytes[8];
	uint32_t number;
	uint32_t last;
	uint32_t index;
	int status;

	/* Eight parameters give enough kinds; goes on until one is refused. */
	last = 0U;
	status = 0;
	for (index = 0; index < 1100000U; index++) {
		test_type_bytes(index, 8U, bytes);
		status = wasm_type_number(bytes, 8U, 0U, &number);
		if (status != 0)
			break;
		last = number;
	}
	check(status == ENOMEM, "full", "the type past the limit is ENOMEM");
	check(last == 1000000U, "full", "the last number is 1000000");

	/* What has a number keeps it. */
	test_type_bytes(0U, 8U, bytes);
	status = wasm_type_number(bytes, 8U, 0U, &number);
	check(status == 0 && number != 0U && number <= 1000000U, "full", "an old type is still found");
}
