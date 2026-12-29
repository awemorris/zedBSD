/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reclaim of one object page: the choice of the page on the
 * clock, the pages it passes over, and what it does when a file is busy or
 * a write fails.
 *
 * vm_object_reclaim_one(), object_reclaim_select() and
 * object_page_writable_back() are cut out of src/kern/vm/object-cache.c by
 * the script and included here.  The clock is a list of pages whose hand
 * goes on from one call to the next, and the write-back answers what each
 * object is set to answer.
 *
 * Build and run: sh tests/vm-object-reclaim-host-test.sh
 */

#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <hal/hal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"
#include "vmspace-internal.h"

int printf(const char *, ...);
void abort(void);

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);				\
			abort();					\
		}							\
	} while (0)

static int object_reclaim_select(size_t *budget, const struct vm_object *busy_object, struct vm_object **selected, off_t *selected_offset);
static int object_page_writable_back(const struct vm_object_page *page);

#include "reclaim.inc"

#define OBJECTS		20U
#define PAGES		3000U

static struct vm_object objects[OBJECTS];
static struct vm_object_page pages[PAGES];
static struct vm_page mappings[PAGES];
static struct vmspace space;

/* The clock: the pages in order, and where the hand is. */
static unsigned clock_size;
static unsigned clock_hand;
static struct vm_object *clock_owner[PAGES];

/* What the write-back of each object answers, and what it was asked. */
static int answers[OBJECTS];
static unsigned writes;
static unsigned written[64];
static unsigned offers;
static unsigned unlinks;
static unsigned metadata_depth;
static unsigned registry_depth;
static uintptr_t locked_address;
static struct vm_object *reserved_object;

void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL hal_fatal %s:%d: %s\n", file, line, message);
	fflush(NULL);
	abort();
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

void
vm_metadata_enter(
	void)
{
	CHECK(metadata_depth == 0 && registry_depth == 0);
	metadata_depth++;
}

void
vm_metadata_leave(
	void)
{
	CHECK(metadata_depth == 1 && registry_depth == 0);
	metadata_depth--;
}

bool
vm_object_registry_lock(
	void)
{
	CHECK(registry_depth == 0);
	registry_depth++;
	return true;
}

void
vm_object_registry_unlock(
	bool enabled)
{
	(void)enabled;
	CHECK(registry_depth == 1);
	registry_depth--;
}

size_t
vm_object_clock_count(
	void)
{
	return clock_size;
}

int
vm_object_clock_offer_locked(
	size_t *budget,
	struct vm_object_page **page,
	struct vm_object **owner,
	off_t *offset)
{
	CHECK(registry_depth == 1);
	if (*budget == 0 || clock_size == 0)
		return ENOENT;
	(*budget)--;
	offers++;
	*page = &pages[clock_hand];
	*owner = clock_owner[clock_hand];
	*offset = pages[clock_hand].offset;
	clock_hand = (clock_hand + 1U) % clock_size;
	return 0;
}

int
vm_object_mount_reserved(
	const struct vm_object *object)
{
	return object == reserved_object;
}

struct vm_object_page *
vm_object_find_page(
	struct vm_object *object,
	off_t offset)
{
	unsigned index;

	for (index = 0; index < clock_size; index++) {
		if (clock_owner[index] == object && pages[index].offset == offset)
			return &pages[index];
	}

	return NULL;
}

int
vmspace_lock_covers(
	const struct vmspace *vm,
	uintptr_t address)
{
	CHECK(metadata_depth == 1);
	CHECK(vm == &space);
	return address == locked_address;
}

int
vm_object_sync_range_internal(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags,
	int detaching,
	int resize_owner,
	off_t resize_target)
{
	unsigned number;

	CHECK(metadata_depth == 0 && registry_depth == 0);
	CHECK(size == PAGE_SIZE);
	CHECK(flags == (MS_SYNC | MS_INVALIDATE | VM_OBJECT_SYNC_TRY |
	    VM_OBJECT_SYNC_BACKGROUND));
	CHECK(detaching == 0 && resize_owner == 0 && resize_target == 0);
	CHECK(object->active_operations == 1);
	(void)offset;

	number = (unsigned)(object - objects);
	if (writes < 64U)
		written[writes] = number;
	writes++;
	return answers[number];
}

int
vm_object_can_destroy(
	struct vm_object *object)
{
	(void)object;
	return 0;
}

int
vm_object_unlink_locked(
	struct vm_object *object)
{
	(void)object;
	unlinks++;
	return 0;
}

void
vm_object_operation_end(
	struct vm_object *object)
{
	CHECK(object->active_operations > 0);
	object->active_operations--;
}

void
vm_object_destroy(
	struct vm_object *object)
{
	(void)object;
	CHECK(0);
}

/* Puts every object and the clock back to empty. */
static void
begin(
	void)
{
	unsigned index;

	kern_memset(objects, 0, sizeof(objects));
	kern_memset(pages, 0, sizeof(pages));
	kern_memset(mappings, 0, sizeof(mappings));
	for (index = 0; index < OBJECTS; index++) {
		objects[index].refs.value = 1;
		answers[index] = 0;
	}
	clock_size = 0;
	clock_hand = 0;
	writes = 0;
	offers = 0;
	unlinks = 0;
	locked_address = 0;
	reserved_object = NULL;
}

/* Adds a page of an object to the clock, with one mapping of it. */
static struct vm_object_page *
add(
	unsigned object)
{
	struct vm_object_page *page;

	CHECK(clock_size < PAGES);
	page = &pages[clock_size];
	page->offset = (off_t)clock_size * PAGE_SIZE;
	mappings[clock_size].vm = &space;
	mappings[clock_size].address = (uintptr_t)(clock_size + 1U) * PAGE_SIZE;
	page->mappings = &mappings[clock_size];
	clock_owner[clock_size] = &objects[object];
	clock_size++;
	return page;
}

/* Every object taken is let go again. */
static void
check_balance(
	void)
{
	unsigned index;

	CHECK(metadata_depth == 0 && registry_depth == 0);
	for (index = 0; index < OBJECTS; index++) {
		CHECK(objects[index].active_operations == 0);
		CHECK(objects[index].refs.value == 1);
	}
}

/* A page that cannot be written is not offered again by the next call. */
static void
test_failed_write(
	void)
{
	begin();
	(void)add(0);
	(void)add(1);
	answers[0] = EIO;
	CHECK(vm_object_reclaim_one() == ENOMEM);
	CHECK(writes == 1 && written[0] == 0);
	CHECK(unlinks == 0);
	CHECK(vm_object_reclaim_one() == 0);
	CHECK(writes == 2 && written[1] == 1);
	check_balance();
}

/* A busy file is left, and another file's page is written. */
static void
test_busy_file(
	void)
{
	begin();
	(void)add(0);
	(void)add(1);
	answers[0] = EBUSY;
	CHECK(vm_object_reclaim_one() == 0);
	CHECK(writes == 2 && written[0] == 0 && written[1] == 1);
	check_balance();
}

/* The thousand pages of a busy file do not stop one call. */
static void
test_busy_large_file(
	void)
{
	unsigned index;

	begin();
	for (index = 0; index < 1000U; index++)
		(void)add(0);
	(void)add(1);
	answers[0] = EBUSY;
	CHECK(vm_object_reclaim_one() == 0);
	CHECK(writes == 2 && written[0] == 0 && written[1] == 1);
	check_balance();
}

/* Sixteen busy files end the call. */
static void
test_busy_limit(
	void)
{
	unsigned index;

	begin();
	for (index = 0; index < OBJECTS; index++) {
		(void)add(index);
		answers[index] = EBUSY;
	}
	CHECK(vm_object_reclaim_one() == ENOMEM);
	CHECK(writes == 16);
	check_balance();
}

/* Held, busy, wired and locked pages and leaving objects are passed over. */
static void
test_passed_over(
	void)
{
	struct vm_object_page *page;

	begin();
	page = add(0);
	page->flags = VM_OBJECT_PAGE_BUSY;
	page = add(1);
	page->flags = VM_OBJECT_PAGE_WRITEBACK;
	page = add(2);
	page->hold_count = 1;
	page = add(3);
	page->mappings->wire_count = 1;
	page = add(4);
	locked_address = page->mappings->address;
	(void)add(5);
	reserved_object = &objects[5];
	(void)add(6);
	objects[6].flags = VM_OBJECT_DETACHING;
	(void)add(7);
	objects[7].flags = VM_OBJECT_RESIZING;
	(void)add(8);
	clock_owner[8] = NULL;
	(void)add(9);
	CHECK(vm_object_reclaim_one() == 0);
	CHECK(writes == 1 && written[0] == 9);
	check_balance();
}

/* A call looks at two turns of the clock at most, and never more than its bound. */
static void
test_budget(
	void)
{
	struct vm_object_page *page;
	unsigned index;

	begin();
	for (index = 0; index < 10U; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_one() == ENOMEM);
	CHECK(offers == 20 && writes == 0);

	begin();
	for (index = 0; index < PAGES; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_one() == ENOMEM);
	CHECK(offers == VM_RECLAIM_SCAN_MAX && writes == 0);

	/* A busy file does not get the budget a second time. */
	begin();
	for (index = 0; index < 4U; index++)
		(void)add(0);
	answers[0] = EBUSY;
	CHECK(vm_object_reclaim_one() == ENOMEM);
	CHECK(writes == 1 && offers == 8);
	check_balance();
}

int
main(
	void)
{
	test_failed_write();
	test_busy_file();
	test_busy_large_file();
	test_busy_limit();
	test_passed_over();
	test_budget();
	printf("vm-object-reclaim-host-test: PASS\n");
	return 0;
}
