/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reclaim of a file page that nobody has used for a while,
 * mapped or not: which pages it takes, the two turns of the clock a mapped
 * page goes through, what a store seen while its mappings go does, and the
 * bounds of one call.
 *
 * vm_object_reclaim_mapped(), mapped_turn_budget(),
 * object_page_unused_mapped(), object_mapped_select() and
 * object_mapped_revoke() are cut out of src/kern/vm/object-cache.c by the
 * script and included here.  The clock is the real ring of
 * kern/page-clock.h; the locks, the revoke of the mappings, the time and the
 * freeing of a page are fakes that check the order the kernel must keep.
 *
 * Build and run: sh tests/vm-object-mapped-reclaim-host-test.sh
 */

#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include "kern/sched.h"
#include "kern/clock.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <hal/hal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"

int printf(const char *, ...);
int fflush(void *);
void abort(void);

extern int vmspace_object_page_revoke(struct vm_object_page *, uint32_t *) __attribute__((weak));

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

static size_t mapped_turn_budget(void);
static int object_page_unused_mapped(const struct vm_object_page *page);
static int object_mapped_select(size_t *budget, struct vm_object **selected, struct vm_object_page **selected_page);
static void object_mapped_revoke(struct vm_object *object, struct vm_object_page *page);

#include "mapped.inc"

#define OBJECTS		4U
#define PAGES		2100U
#define MAPPINGS	6U

static struct vm_object objects[OBJECTS];
static struct vm_object_page pages[PAGES];
static struct vm_page mappings[PAGES][MAPPINGS];
static struct vm_object *owners[PAGES];
static int removed[PAGES];
static int freed[PAGES];
static unsigned page_count;

/* The real ring of resident pages. */
static struct page_clock ring;

/* The regions the mappings belong to: one plain and one that executes. */
static struct vm_region plain_region;
static struct vm_region exec_region;

/* The time the worker reads, in milliseconds (one tick is one here). */
static uint64_t now;

/* The locks held. */
static unsigned metadata_depth;
static unsigned registry_depth;
static unsigned object_depth;

/* What the clock was asked to look at, in all and in the running hold. */
static size_t looked;
static size_t hold_looked;
static size_t hold_looked_max;

/* The revoke: how often, what it reports, and what is observed for which page. */
static unsigned revokes;
static unsigned wakes;
static int revoke_error;
static struct vm_object_page *dirty_page;
static struct vm_object_page *revoking;

static unsigned frees;
static struct vm_object *reserved_object;

/* A page the index does not have at its offset any more. */
static struct vm_object_page *replaced_page;

/* The one page a case itself set busy; no other may be left so. */
static struct vm_object_page *preset_busy;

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

uint64_t
sched_ticks(
	void)
{
	return now;
}

uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

void
vm_metadata_enter(
	void)
{
	/* The metadata lock is taken first. */
	CHECK(metadata_depth == 0);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
	metadata_depth++;
}

void
vm_metadata_leave(
	void)
{
	CHECK(metadata_depth == 1);
	CHECK(registry_depth == 0);
	metadata_depth--;
}

bool
vm_object_registry_lock(
	void)
{
	CHECK(metadata_depth == 1);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
	registry_depth++;
	hold_looked = 0;
	return true;
}

void
vm_object_registry_unlock(
	bool enabled)
{
	(void)enabled;
	CHECK(registry_depth == 1);
	CHECK(object_depth == 0);
	CHECK(hold_looked <= 512U);
	if (hold_looked > hold_looked_max)
		hold_looked_max = hold_looked;
	registry_depth--;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	CHECK(object_depth == 0);
	object_depth++;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
	CHECK(object_depth == 1);
	object_depth--;
}

/* The waiters are woken as the page is let go: what they would see then. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
	CHECK(object_depth == 1);
	CHECK(revoking != NULL);
	CHECK((revoking->flags & VM_OBJECT_PAGE_BUSY) == 0);

	/* A page a store was seen on is dirty before anyone can look at it. */
	if (revoking == dirty_page)
		CHECK((revoking->flags & VM_OBJECT_PAGE_DIRTY) != 0);
	revoking = NULL;
	wakes++;
}

void
vm_object_page_store_mark(
	struct vm_object_page *page)
{
	CHECK(object_depth == 1);
	page->flags |= VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED;
}

int
vmspace_object_page_revoke(
	struct vm_object_page *page,
	uint32_t *observed_flags)
{
	/* The kernel takes the metadata lock itself and may wait: nothing is held. */
	CHECK(metadata_depth == 0);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
	CHECK((page->flags & VM_OBJECT_PAGE_BUSY) != 0);
	revoking = page;
	revokes++;
	*observed_flags = 0;
	if (page == dirty_page)
		*observed_flags = HAL_SPACE_PAGE_DIRTY;
	if (revoke_error != 0)
		return revoke_error;
	page->mappings = NULL;
	page->mapping_count = 0;
	return 0;
}

size_t
vm_object_clock_count(
	void)
{
	return ring.count;
}

int
vm_object_clock_offer_locked(
	size_t *budget,
	struct vm_object_page **page,
	struct vm_object **owner,
	off_t *offset)
{
	struct page_clock_node *node;
	size_t before;
	unsigned index;

	CHECK(metadata_depth == 1);
	CHECK(registry_depth == 1);
	before = *budget;
	node = page_clock_sweep(&ring, budget);
	looked += before - *budget;
	hold_looked += before - *budget;
	if (node == NULL)
		return ENOENT;
	*page = (struct vm_object_page *)((char *)node -
	    offsetof(struct vm_object_page, clock));
	index = (unsigned)(*page - pages);
	*owner = owners[index];
	*offset = (*page)->offset;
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

	CHECK(object_depth == 1);
	index = (unsigned)(offset / PAGE_SIZE);
	if (index >= page_count || owners[index] != object || removed[index])
		return NULL;
	if (&pages[index] == replaced_page)
		return &pages[PAGES - 1U];
	return &pages[index];
}

void
vm_object_page_index_remove(
	struct vm_object *object,
	struct vm_object_page *page)
{
	unsigned index;

	CHECK(registry_depth == 1);
	CHECK(object_depth == 1);
	index = (unsigned)(page - pages);
	CHECK(owners[index] == object);
	CHECK(!removed[index]);
	removed[index] = 1;
	page_clock_unlink(&ring, &page->clock);
}

void
vm_object_free_page(
	struct vm_object_page *page)
{
	unsigned index;

	CHECK(metadata_depth == 0);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
	index = (unsigned)(page - pages);
	CHECK(removed[index]);
	CHECK(!freed[index]);
	CHECK(page->mapping_count == 0 && page->mappings == NULL);
	CHECK(page->hold_count == 0 && page->pin_count == 0 && page->locked == 0);
	CHECK((page->flags & (VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_BUSY)) == 0);
	freed[index] = 1;
	frees++;
}

void
vm_object_operation_end(
	struct vm_object *object)
{
	CHECK(metadata_depth == 0);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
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

/* Puts every object, page and count back to the start. */
static void
begin(
	void)
{
	unsigned index;

	kern_memset(objects, 0, sizeof(objects));
	kern_memset(pages, 0, sizeof(pages));
	kern_memset(mappings, 0, sizeof(mappings));
	kern_memset(owners, 0, sizeof(owners));
	kern_memset(removed, 0, sizeof(removed));
	kern_memset(freed, 0, sizeof(freed));
	kern_memset(&ring, 0, sizeof(ring));
	kern_memset(&exec_region, 0, sizeof(exec_region));
	kern_memset(&plain_region, 0, sizeof(plain_region));
	plain_region.prot = HAL_SPACE_READ;
	exec_region.prot = HAL_SPACE_READ | HAL_SPACE_EXEC;
	for (index = 0; index < OBJECTS; index++)
		objects[index].refs.value = 1;
	page_count = 0;
	now = 1000U;
	looked = 0;
	hold_looked = 0;
	hold_looked_max = 0;
	revokes = 0;
	wakes = 0;
	revoke_error = 0;
	dirty_page = NULL;
	revoking = NULL;
	frees = 0;
	reserved_object = NULL;
	replaced_page = NULL;
	preset_busy = NULL;
	mapped_turn_left = 0;
	mapped_turn_next = 0;
}

/* Adds a clean page of an object to the clock. */
static struct vm_object_page *
add(
	unsigned object)
{
	struct vm_object_page *page;

	CHECK(page_count < PAGES - 1U);
	page = &pages[page_count];
	page->offset = (off_t)page_count * PAGE_SIZE;
	owners[page_count] = &objects[object];
	page_count++;
	page_clock_link(&ring, &page->clock);
	return page;
}

/* Maps a page a number of times, each mapping a plain, established one. */
static void
map(
	struct vm_object_page *page,
	unsigned count)
{
	struct vm_page *mapping;
	unsigned index;
	unsigned number;

	CHECK(count <= MAPPINGS);
	index = (unsigned)(page - pages);
	for (number = 0; number < count; number++) {
		mapping = &mappings[index][number];
		mapping->flags = VM_MAPPING_MAPPED;
		mapping->region = &plain_region;
		mapping->object_page = page;
		mapping->object_next = page->mappings;
		page->mappings = mapping;
		page->mapping_count++;
	}
}

/* Every object taken is let go again, no lock stays and no page stays busy. */
static void
check_balance(
	void)
{
	unsigned index;

	CHECK(metadata_depth == 0);
	CHECK(registry_depth == 0);
	CHECK(object_depth == 0);
	CHECK(wakes == revokes);
	for (index = 0; index < OBJECTS; index++) {
		CHECK(objects[index].active_operations == 0);
		CHECK(objects[index].refs.value == 1);
	}
	for (index = 0; index < page_count; index++) {
		if (&pages[index] == preset_busy)
			continue;
		CHECK((pages[index].flags & VM_OBJECT_PAGE_BUSY) == 0);
	}
}

/* Nothing on the clock, or no page that can be taken: ENOMEM. */
static void
test_empty(
	void)
{
	begin();
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(looked == 0 && frees == 0);
	check_balance();
}

/* A clean page nobody maps goes at the first look, one page a call. */
static void
test_unmapped(
	void)
{
	struct vm_object_page *page;
	unsigned index;

	begin();
	page = add(0);
	CHECK(vm_object_reclaim_mapped(0) == 0);
	CHECK(frees == 1 && freed[0] && revokes == 0);
	check_balance();

	/* An error kept and the note of the instruction stream do not keep it. */
	begin();
	page = add(0);
	page->flags = VM_OBJECT_PAGE_ERROR;
	CHECK(vm_object_reclaim_mapped(0) == 0);
	begin();
	page = add(0);
	page->flags = VM_OBJECT_PAGE_ISYNCED;
	CHECK(vm_object_reclaim_mapped(0) == 0);

	/* One call gives back one page, and the next the next. */
	begin();
	for (index = 0; index < 3U; index++)
		(void)add(0);
	CHECK(vm_object_reclaim_mapped(0) == 0);
	CHECK(frees == 1);
	CHECK(vm_object_reclaim_mapped(0) == 0);
	CHECK(frees == 2);
	check_balance();
}

/* A mapped page loses its mappings in one turn and is freed in the next. */
static void
test_mapped(
	void)
{
	struct vm_object_page *page;
	unsigned count;

	for (count = 1; count <= 4U; count++) {
		begin();
		page = add(1);
		map(page, count);
		CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
		CHECK(revokes == 1 && frees == 0 && !removed[0]);
		CHECK(page->mappings == NULL && page->mapping_count == 0);
		CHECK((page->flags & VM_OBJECT_PAGE_BUSY) == 0);
		check_balance();

		/* The next turn, no earlier than 100 ms later, frees it. */
		CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
		CHECK(frees == 0);
		now += 100U;
		CHECK(vm_object_reclaim_mapped(0) == 0);
		CHECK(frees == 1 && revokes == 1);
		check_balance();
	}
}

/* A page used again after its mappings went stays. */
static void
test_used_again(
	void)
{
	struct vm_object_page *page;

	begin();
	page = add(0);
	map(page, 1);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(revokes == 1);
	page_clock_touch(&page->clock);
	now += 100U;
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(frees == 0 && !removed[0]);
	now += 100U;
	CHECK(vm_object_reclaim_mapped(0) == 0);
	check_balance();
}

/* A page used since the hand last passed gets one more turn. */
static void
test_referenced(
	void)
{
	struct vm_object_page *page;

	begin();
	page = add(0);
	page_clock_touch(&page->clock);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(frees == 0);
	now += 100U;
	CHECK(vm_object_reclaim_mapped(0) == 0);
	check_balance();

	/* A mapped one is not even revoked in its first turn. */
	begin();
	page = add(0);
	map(page, 2);
	page_clock_touch(&page->clock);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(revokes == 0);
	now += 100U;
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(revokes == 1 && frees == 0);
	now += 100U;
	CHECK(vm_object_reclaim_mapped(0) == 0);
	check_balance();
}

/* A page the pass must not touch stays, with its mappings, through any turns. */
static void
check_left_alone(
	struct vm_object_page *page)
{
	struct vm_page *first;
	unsigned flags;
	unsigned count;
	unsigned turn;
	unsigned index;

	first = page->mappings;
	count = page->mapping_count;
	flags = page->flags;
	index = (unsigned)(page - pages);
	for (turn = 0; turn < 3U; turn++) {
		CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
		now += 100U;
		CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	}
	CHECK(revokes == 0 && frees == 0 && !removed[index]);
	CHECK(page->flags == flags);
	CHECK(page->mappings == first && page->mapping_count == count);
	check_balance();
}

/* Every page that is not to be touched, mapped and unmapped, one reason at a time. */
static void
test_left_alone(
	void)
{
	static const unsigned flags[] = {
		VM_OBJECT_PAGE_DIRTY, VM_OBJECT_PAGE_BUSY,
		VM_OBJECT_PAGE_WRITEBACK, VM_OBJECT_PAGE_FILL,
		VM_OBJECT_PAGE_ORPHANED, VM_OBJECT_PAGE_WRITE_FAILED,
		VM_OBJECT_PAGE_STORED,
	};
	static const unsigned object_flags[] = {
		VM_OBJECT_DETACHING, VM_OBJECT_RESIZING, VM_OBJECT_CONTENT,
	};
	struct vm_object_page *page;
	unsigned mapped;
	unsigned index;

	for (mapped = 0; mapped <= 2U; mapped += 2U) {
		for (index = 0; index < sizeof(flags) / sizeof(flags[0]); index++) {
			begin();
			page = add(0);
			map(page, mapped);
			page->flags = flags[index];
			if (flags[index] == VM_OBJECT_PAGE_BUSY)
				preset_busy = page;
			check_left_alone(page);
		}

		begin();
		page = add(0);
		map(page, mapped);
		page->hold_count = 1;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, mapped);
		page->pin_count = 1;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, mapped);
		page->locked = 1;
		check_left_alone(page);

		for (index = 0; index < 3U; index++) {
			begin();
			page = add(0);
			map(page, mapped);
			objects[0].flags = object_flags[index];
			check_left_alone(page);
		}

		begin();
		page = add(0);
		map(page, mapped);
		reserved_object = &objects[0];
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, mapped);
		owners[0] = NULL;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, mapped);
		replaced_page = page;
		check_left_alone(page);
	}

	/* One bad mapping of two keeps the page, whichever it is. */
	for (index = 0; index < 2U; index++) {
		begin();
		page = add(0);
		map(page, 2);
		mappings[0][index].wire_count = 1;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, 2);
		mappings[0][index].flags |= VM_MAPPING_BUSY;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, 2);
		mappings[0][index].flags &= ~VM_MAPPING_MAPPED;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, 2);
		mappings[0][index].region = NULL;
		check_left_alone(page);

		begin();
		page = add(0);
		map(page, 2);
		mappings[0][index].region = &exec_region;
		check_left_alone(page);
	}

	/* Five places share it. */
	begin();
	page = add(0);
	map(page, 5);
	check_left_alone(page);
}

/* A store seen while the mappings go keeps the page, dirty, for the write-back. */
static void
test_store_during_revoke(
	void)
{
	struct vm_object_page *page;
	unsigned turn;

	begin();
	page = add(0);
	map(page, 1);
	dirty_page = page;
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(revokes == 1);
	CHECK((page->flags & VM_OBJECT_PAGE_DIRTY) != 0);
	CHECK((page->flags & VM_OBJECT_PAGE_STORED) != 0);
	CHECK((page->flags & VM_OBJECT_PAGE_BUSY) == 0);
	for (turn = 0; turn < 4U; turn++)
		CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(frees == 0 && !removed[0] && revokes == 1);
	check_balance();
}

/* A revoke that cannot finish leaves the page mapped, and everything is let go. */
static void
test_revoke_fails(
	void)
{
	struct vm_object_page *page;

	begin();
	page = add(0);
	map(page, 1);
	revoke_error = EBUSY;
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(revokes == 1 && frees == 0 && !removed[0]);
	CHECK(page->mapping_count == 1);
	CHECK((page->flags & VM_OBJECT_PAGE_BUSY) == 0);
	check_balance();
}

/* The bounds of one call, and of one hold of the registry lock. */
static void
test_bounds(
	void)
{
	struct vm_object_page *page;
	unsigned index;

	/* Without urgency a call takes the mappings off 64 pages at most. */
	begin();
	for (index = 0; index < 1000U; index++) {
		page = add(0);
		map(page, 1);
	}
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(revokes == 64 && looked <= 512U);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(revokes == 128);
	check_balance();

	/* And looks at 512 pages at most. */
	begin();
	for (index = 0; index < 1000U; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 512U && hold_looked_max <= 512U);
	check_balance();

	/* With urgency it looks at one turn of the clock and stops. */
	begin();
	for (index = 0; index < 2000U; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(looked == 2000U && hold_looked_max <= 512U);
	check_balance();

	/* A turn of used pages ends too. */
	begin();
	for (index = 0; index < 700U; index++) {
		page = add(0);
		page_clock_touch(&page->clock);
	}
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(looked == 700U && frees == 0);
	check_balance();

	/* With urgency the mappings come off as many pages as the turn has. */
	begin();
	for (index = 0; index < 200U; index++) {
		page = add(0);
		map(page, 1);
	}
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(revokes == 200 && looked == 200U);
	check_balance();
}

/* A new turn waits 100 ms after the last began; urgency neither waits nor counts. */
static void
test_turns(
	void)
{
	struct vm_object_page *page;
	unsigned index;

	begin();
	for (index = 0; index < 10U; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 10U);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 10U);
	now += 99U;
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 10U);
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(looked == 20U);
	now += 1U;
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 30U);

	/* A turn that is running goes on at once, and urgency leaves its count. */
	begin();
	for (index = 0; index < 1000U; index++) {
		page = add(0);
		page->hold_count = 1;
	}
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 512U);
	CHECK(vm_object_reclaim_mapped(1) == ENOMEM);
	CHECK(looked == 1512U);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 2000U);
	CHECK(vm_object_reclaim_mapped(0) == ENOMEM);
	CHECK(looked == 2000U);
	check_balance();
}

int
main(
	void)
{
	test_empty();
	test_unmapped();
	test_mapped();
	test_used_again();
	test_referenced();
	test_left_alone();
	test_store_during_revoke();
	test_revoke_fails();
	test_bounds();
	test_turns();
	printf("vm-object-mapped-reclaim-host-test: PASS\n");
	return 0;
}
