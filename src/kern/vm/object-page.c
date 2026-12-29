/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where object pages live: the descriptor slabs, page storage, the dirty
 * and busy tests, the AVL index of an object's pages, the marks of the pages
 * that locked ranges keep and the clock of the resident file pages.
 */

#include "kern/vm-object.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include "kern/vm-commit.h"
#include "kern/vm-phys.h"
#include "kern/io-pool.h"
#include "kern/disk.h"
#include "kern/cache-memory.h"
#include "kern/writeback.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include "kern/lock.h"
#include "kern/swap.h"
#include <hal/hal.h>
#include <kern/pmem.h>
#include <limits.h>
#include "kern/sched.h"
#include "kern/clock.h"
#include "kern/thread.h"
#include "kern/process.h"
#include "kern/signal.h"
#include "kern/klog.h"
#include <uapi/signal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"
#include "vm-lock-tree.h"

/*
 * The slab layout (struct vm_object_page_slab) lives in kern/vm-object.h so that
 * the commit books can count the descriptors a slab holds.
 */
_Static_assert(VM_COMMIT_PAGE_SIZE == PAGE_SIZE,
    "the commit books and the descriptor slab disagree on the page size");
_Static_assert(VM_OBJECT_PAGE_SLAB_CAPACITY(PAGE_SIZE) >= 1,
    "a page descriptor does not fit a metadata slab");

/*
 * The slabs that back the object page descriptors.
 */
static struct vm_object_page_slab *page_slabs VM_OBJECT_DATA;

/*
 * The spin word that guards the slab list above.
 */
static atomic_uint_t page_slab_lock VM_OBJECT_DATA;

/*
 * The clock of the resident pages of every file-backed object.
 *
 * A page joins it when it is published in its object's index and leaves it
 * when it is taken out of the index, so a linked page's descriptor and its
 * owner stay allocated for as long as it is linked.  Pages of anonymous
 * shared objects are not file data and stay off it.  file_clock_lock guards
 * the ring and the hand; it is taken inside an object lock and nothing is
 * taken inside it.
 */
static struct page_clock file_clock VM_OBJECT_DATA;

/*
 * The spin word that guards file_clock, taken with interrupts disabled
 * because pages are published from completion paths under object locks.
 */
static atomic_uint_t file_clock_lock VM_OBJECT_DATA;

/*
 * Optional collaborators.
 *
 * Each of these lives in a translation unit that some platforms leave out of
 * the kernel, so the reference is weak and every call site tests it first.
 */
extern void writeback_budget_clean(struct writeback_budget *, size_t) __attribute__((weak));
extern bool hal_irq_disable(void) __attribute__((weak));
extern void hal_irq_enable(void) __attribute__((weak));
extern size_t cache_memory_reclaim(size_t) __attribute__((weak));
extern int cache_memory_reserve(enum cache_memory_kind, size_t, int) __attribute__((weak));
extern void cache_memory_commit(enum cache_memory_kind, size_t) __attribute__((weak));
extern void cache_memory_cancel(enum cache_memory_kind, size_t) __attribute__((weak));
extern void cache_memory_release(enum cache_memory_kind, size_t) __attribute__((weak));

static int alloc_vm_page(struct kern_pmem *memory);
static int object_memory_reserve(enum cache_memory_kind kind, int optional);
static bool object_slab_lock(void);
static void object_slab_unlock(bool enabled);
static bool clock_lock(void);
static void clock_unlock(bool enabled);
static struct vm_object_page *clock_page(struct page_clock_node *node);
static struct vm_object_page_slab *object_slab_alloc(int optional);
static struct vm_object_page *object_descriptor_alloc(int optional);
static void object_descriptor_free(struct vm_object_page *page);
static unsigned page_index_height(const struct vm_object_page *page);
static void page_index_update(struct vm_object_page *page);
static struct vm_object_page *page_index_rotate_left(struct vm_object_page *page);
static struct vm_object_page *page_index_rotate_right(struct vm_object_page *page);
static struct vm_object_page *page_index_balance(struct vm_object_page *page);
static struct vm_object_page *page_index_insert(struct vm_object_page *root, struct vm_object_page *page);
static struct vm_object_page *page_index_extract_min(struct vm_object_page *root, struct vm_object_page **minimum);
static struct vm_object_page *page_index_remove(struct vm_object_page *root, struct vm_object_page *page);
static void page_lock_set(struct vm_object *object, struct vm_object_page *page);
static void page_lock_clear(struct vm_object *object, struct vm_object_page *page);

/*
 * Finds the cached page at an offset.
 */
struct vm_object_page *
vm_object_find_page(
	struct vm_object *object,
	off_t offset)
{
	struct vm_object_page *page;

	/* Traverses the balanced index without scanning unrelated cache pages. */
	page = object->page_index;
	while (page != NULL) {
		if (page->offset == offset)
			return page;
		if (offset < page->offset)
			page = page->index_left;
		else
			page = page->index_right;
	}

	return NULL;
}

/*
 * Finds the first cached page at or after an offset; the caller holds the
 * object lock.
 */
struct vm_object_page *
vm_object_page_at_or_after(
	const struct vm_object *object,
	uint64_t offset)
{
	struct vm_object_page *node;
	struct vm_object_page *result;

	/* Descends the balanced index, keeping the lowest page not below the offset. */
	result = NULL;
	node = object->page_index;
	while (node != NULL) {
		if ((uint64_t)node->offset >= offset) {
			result = node;
			node = node->index_left;
		} else {
			node = node->index_right;
		}
	}

	/* Reports the page, or none past the last one. */
	return result;
}

/*
 * Finds the resident page that follows a page in offset order; the caller
 * holds the object lock, and the page may already have left the index.
 */
struct vm_object_page *
vm_object_page_after(
	const struct vm_object *object,
	const struct vm_object_page *page)
{
	struct vm_object_page *next;

	/* Searches from the byte after the page, which is not itself in the index any more or is passed over. */
	next = vm_object_page_at_or_after(object, (uint64_t)page->offset + 1U);

	/* Reports the next page, or none past the last one. */
	return next;
}

/*
 * Records a hit on a resident page, so that the clock's hand passes over it
 * once before it is offered for reclaim.
 */
void
vm_object_page_touch(
	struct vm_object_page *page)
{
	page_clock_touch(&page->clock);
}

/*
 * Moves the clock's hand to the next resident file page nobody used since
 * the hand last passed it, looking at no more than *budget pages (and
 * taking those from it), and reports the page with the object and the
 * offset it had then.
 *
 * The caller holds the registry lock, so that an owner it finds registered
 * stays allocated until that lock is dropped; owner is NULL for a page whose
 * object is no longer registered.  The page itself is only a name: once this
 * returns, the caller locks the owner and looks the offset up again before it
 * trusts the page.  Reports ENOENT when the budget ran out or the clock is
 * empty.
 */
int
vm_object_clock_offer_locked(
	size_t *budget,
	struct vm_object_page **page,
	struct vm_object **owner,
	off_t *offset)
{
	struct page_clock_node *node;
	struct vm_object_page *candidate;
	bool enabled;

	/* Sweeps under the clock's lock, which keeps the candidate and its owner allocated. */
	enabled = clock_lock();

	node = page_clock_sweep(&file_clock, budget);
	candidate = NULL;
	if (node != NULL) {
		candidate = clock_page(node);
		*page = candidate;
		*offset = candidate->offset;

		/*
		 * An unregistered owner may be in its last teardown; only a
		 * registered one is kept alive by the caller's registry lock.
		 */
		*owner = NULL;
		if ((candidate->owner->flags & VM_OBJECT_REGISTERED) != 0)
			*owner = candidate->owner;
	}

	clock_unlock(enabled);

	/* Reports a sweep that found nothing to offer. */
	if (candidate == NULL)
		return ENOENT;

	/* Succeeded: the caller has a page to look up again under its owner's lock. */
	return 0;
}

/*
 * Reports how many resident file pages the clock holds.
 */
size_t
vm_object_clock_count(
	void)
{
	size_t count;
	bool enabled;

	/* Reads the count under the lock that keeps it consistent with the ring. */
	enabled = clock_lock();

	count = file_clock.count;

	clock_unlock(enabled);

	/* Reports the number of linked pages. */
	return count;
}

/*
 * Unlinks a page from a list; the caller holds the object lock.
 */
int
vm_object_unlink_page_locked(
	struct vm_object_page **head,
	struct vm_object_page *page)
{
	struct vm_object_page **link;

	for (link = head; *link != NULL; link = &(*link)->next) {
		if (*link != page)
			continue;
		*link = page->next;
		page->next = NULL;
		return 1;
	}

	return 0;
}

/*
 * Tests whether a page overlaps a byte range.
 */
int
vm_object_page_overlaps(
	const struct vm_object_page *page,
	uint64_t start,
	uint64_t end)
{
	uint64_t page_start;
	uint64_t page_end;

	/* A page without an offset covers nothing. */
	if (page->offset < 0)
		return 0;

	/* Spans the page and tests it against both ends of the range. */
	page_start = (uint64_t)page->offset;
	page_end = page_start + PAGE_SIZE;
	if (page_end <= start)
		return 0;
	if (page_start >= end)
		return 0;

	/* Reports an overlap. */
	return 1;
}

/*
 * Tests indexed dirty ownership; the caller holds the object lock.
 */
int
vm_object_has_dirty_pages_locked(
	struct vm_object *object)
{
	return object->dirty_pages != NULL;
}

/*
 * Tests whether any page or orphan is busy or held; the caller holds the
 * object lock.
 */
int
vm_object_has_busy_pages_locked(
	const struct vm_object *object)
{
	const struct vm_object_page *page;

	/* Looks for a live page that is under I/O or held, in offset order. */
	for (page = vm_object_page_at_or_after(object, 0);
	     page != NULL;
	     page = vm_object_page_after(object, page)) {
		/* A page another transaction owns or is writing out is busy. */
		if (page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK))
			return 1;

		/* So is a page some reader is still holding. */
		if (page->hold_count != 0)
			return 1;
	}

	/* Looks for an orphan that is still finishing its writeback. */
	for (page = object->orphan_pages; page != NULL; page = page->next) {
		/*
		 * An orphan is busy on the same terms: owned by another
		 * transaction, still being written out, or still held.
		 */
		if ((page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK)) != 0 ||
		    page->hold_count != 0)
			return 1;
	}

	/* Reports an object whose pages are all idle. */
	return 0;
}

/*
 * Tests whether any page or orphan is busy or held.
 */
int
vm_object_has_busy_pages(
	struct vm_object *object)
{
	unsigned long irq;
	int busy;

	irq = spin_lock_irqsave(&object->lock);

	busy = vm_object_has_busy_pages_locked(object);

	spin_unlock_irqrestore(&object->lock, irq);

	return busy;
}

/*
 * Clears a page's dirty state; the caller holds the object lock.
 */
void
vm_object_clear_page_dirty_locked(
	struct vm_object_page *page)
{
	/* Takes the page out of the object's dirty index. */
	vm_object_page_dirty_unlink(page);

	/* Gives the delayed write credit back to the budget that granted it. */
	if (page->writeback_budget != NULL) {
		if (writeback_budget_clean == NULL)
			HAL_FATAL("missing writeback credit owner");
		writeback_budget_clean(page->writeback_budget, PAGE_SIZE);
		page->writeback_budget = NULL;
	}

	/*
	 * Records the page as clean.  The stores through mappings it carried
	 * are on the disk now, and their write-back stamped the file's times.
	 */
	page->flags &= ~(VM_OBJECT_PAGE_DIRTY | VM_OBJECT_PAGE_STORED);
	page->dirty_generation = 0;
}

/*
 * Frees an unmapped, unheld page and its memory.
 */
void
vm_object_free_page(
	struct vm_object_page *page)
{
	/* Region teardown must remove every mapping before the final object ref. */
	if (page->mapping_count != 0 || page->hold_count != 0)
		HAL_FATAL("destroying mapped VM object page");

	if (page->dirty_linked)
		HAL_FATAL("destroying indexed dirty VM object page");

	/* A committed orphan/anonymous discard also retires optional ownership. */
	if (page->writeback_budget != NULL)
		vm_object_clear_page_dirty_locked(page);

	vm_object_release_page_storage(page);

	if (atomic_load_acquire(&object_pages) == 0)
		HAL_FATAL("VM object page counter underflow");

	(void)atomic_fetch_add_relaxed(&object_pages, (unsigned)-1);
}

/*
 * Allocates a fully charged private frame before any page index publication.
 */
struct vm_object_page *
vm_object_alloc_page(
	struct vm_object *object,
	off_t offset,
	int optional)
{
	struct vm_object_page *page;

	/*
	 * Reserves optional cache growth or records mandatory mapping
	 * commitment.
	 */
	if (object_memory_reserve(CACHE_MEMORY_FILE_DATA, optional) != 0)
		return NULL;

	/* Returns the reservation when no descriptor is free. */
	page = object_descriptor_alloc(optional);
	if (page == NULL) {
		if (cache_memory_cancel != NULL)
			cache_memory_cancel(CACHE_MEMORY_FILE_DATA, PAGE_SIZE);
		return NULL;
	}

	/* Returns the descriptor and the reservation when no frame is free. */
	if (alloc_vm_page(&page->pmem) != HAL_OK) {
		object_descriptor_free(page);
		if (cache_memory_cancel != NULL)
			cache_memory_cancel(CACHE_MEMORY_FILE_DATA, PAGE_SIZE);
		return NULL;
	}

	if (page->pmem.size != PAGE_SIZE || hal_pmem_to_kernel(page->pmem.paddr) == NULL)
		HAL_FATAL("unexpected VM object frame allocation");

	/*
	 * Publishes resident ownership while the initialized descriptor stays
	 * private.
	 */
	page->owner = object;
	page->offset = offset;
	page->flags = VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_FILL;

	if (cache_memory_commit != NULL)
		cache_memory_commit(CACHE_MEMORY_FILE_DATA, PAGE_SIZE);

	return page;
}

/*
 * Frees private or detached frame storage without changing publication counts.
 */
void
vm_object_release_page_storage(
	struct vm_object_page *page)
{
	/*
	 * Ends optional attribution before the descriptor or its storage can be
	 * reused.
	 */
	vm_object_prefetch_retire(page);

	/* Returns data credits only after the physical frame has retired. */
	if (hal_pmem_free(&page->pmem.paddr, page->pmem.size) != HAL_OK)
		HAL_FATAL("VM object frame retirement failed");
	vm_phys_freed(page->pmem.size / PAGE_SIZE);

	if (cache_memory_release != NULL)
		cache_memory_release(CACHE_MEMORY_FILE_DATA, PAGE_SIZE);

	object_descriptor_free(page);
}

/*
 * Publishes a descriptor under the already held object lock.
 */
void
vm_object_page_index_insert(
	struct vm_object *object,
	struct vm_object_page *page)
{
	bool enabled;
	int locked_by_range;

	/* Starts with an independent leaf before linking it into the object. */
	page->index_left = NULL;
	page->index_right = NULL;
	page->index_height = 1;
	object->page_index = page_index_insert(object->page_index, page);
	object->resident_pages++;

	/* A page that a locked range already covers is locked from the start. */
	page->locked = 0;
	locked_by_range = vm_lock_tree_covers(object->lock_tree, (uint64_t)page->offset);
	if (locked_by_range)
		page_lock_set(object, page);

	/* A file page becomes a candidate of the clock, the last the hand reaches. */
	if ((object->flags & VM_OBJECT_ANONYMOUS) == 0) {
		enabled = clock_lock();

		page_clock_link(&file_clock, &page->clock);

		clock_unlock(enabled);
	}
}

/*
 * Detaches a descriptor before it becomes an orphan or is retired.
 */
void
vm_object_page_index_remove(
	struct vm_object *object,
	struct vm_object_page *page)
{
	bool enabled;

	/*
	 * Removes the key and clears links before another owner can reuse them.
	 */
	object->page_index = page_index_remove(object->page_index, page);
	if (object->resident_pages == 0)
		HAL_FATAL("VM object resident page count underflow");
	object->resident_pages--;
	page->index_left = NULL;
	page->index_right = NULL;
	page->index_height = 0;

	/* A page out of the index is not counted as locked. */
	page_lock_clear(object, page);

	/* Takes the page off the clock, which then no longer names it. */
	enabled = clock_lock();

	page_clock_unlink(&file_clock, &page->clock);

	clock_unlock(enabled);
}

/*
 * Counts more pages of a locked range, up to one batch of resident pages.
 *
 * The range is taken out of the object's tree while what it keeps changes.
 * The counted bytes reach the first resident page not looked at, or the whole
 * size when there is none, so a sparse object is done in one call.
 */
void
vm_object_lock_extend(
	struct vm_lock_range *range)
{
	struct vm_object *object;
	struct vm_object_page *page;
	uint64_t end;
	unsigned looked;
	unsigned long irq;

	object = range->object;
	end = range->offset + range->size;

	irq = spin_lock_irqsave(&object->lock);

	/* Takes the range out of the tree before what it keeps changes. */
	if (range->counted != 0)
		object->lock_tree = vm_lock_tree_remove(object->lock_tree, range);

	/* Marks the resident pages past what is counted, a batch of them. */
	page = vm_object_page_at_or_after(object, range->offset + range->counted);
	for (looked = 0;
	     looked < VM_OBJECT_LOCK_BATCH;
	     looked++) {
		if (page == NULL || (uint64_t)page->offset >= end)
			break;
		page_lock_set(object, page);
		page = vm_object_page_after(object, page);
	}

	/* Counts up to the first page not looked at, or the whole range. */
	if (page != NULL && (uint64_t)page->offset < end)
		range->counted = (uint64_t)page->offset - range->offset;
	else
		range->counted = range->size;

	/* Puts the range back with what it now keeps. */
	object->lock_tree = vm_lock_tree_insert(object->lock_tree, range);

	spin_unlock_irqrestore(&object->lock, irq);
}

/*
 * Takes the addresses [low, high) out of what a locked range keeps.
 *
 * The counted bytes split into the part left of the removal, the removed part
 * and the part right of it.  The removed part moves to a record on this stack,
 * which stays in the tree while the pages that no other record covers lose
 * their mark, a batch per hold of the object lock.  Every CPU sees a kernel
 * stack, as the waiters of poll() rely on, so a fault elsewhere reads the
 * record while the lock is dropped.  Nothing is allocated and nothing fails.
 */
void
vm_object_lock_cut(
	struct vm_lock_range *range,
	uintptr_t low,
	uintptr_t high,
	struct vm_lock_range *right)
{
	struct vm_lock_range departing;
	struct vm_object *object;
	struct vm_object_page *page;
	uint64_t head;
	uint64_t tail;
	uint64_t counted;
	uint64_t left_counted;
	uint64_t removed_end;
	uint64_t right_counted;
	uint64_t departing_end;
	unsigned asked;
	unsigned long irq;
	int splits;
	int covered;

	/* The two ends of the removal from the start of the range. */
	object = range->object;
	head = low - range->start;
	tail = high - range->start;

	/* Something stays on both sides only when the removal is inside. */
	splits = 0;
	if (head != 0 && tail < range->size)
		splits = 1;

	irq = spin_lock_irqsave(&object->lock);

	/* Splits what is counted at the two ends of the removal. */
	counted = range->counted;
	left_counted = counted;
	if (left_counted > head)
		left_counted = head;
	removed_end = counted;
	if (removed_end < head)
		removed_end = head;
	if (removed_end > tail)
		removed_end = tail;
	right_counted = 0;
	if (counted > tail)
		right_counted = counted - tail;

	/* The removed part is a record of its own, on this stack. */
	kern_memset(&departing, 0, sizeof(departing));
	departing.object = object;
	departing.offset = range->offset + head;
	departing.size = tail - head;
	departing.counted = removed_end - head;

	/* Takes the range out of the tree before what it keeps changes. */
	if (counted != 0)
		object->lock_tree = vm_lock_tree_remove(object->lock_tree, range);

	/* Leaves the parts that stay in the range and, for a split, in right. */
	if (head != 0) {
		range->counted = left_counted;
		if (splits) {
			right->object = object;
			right->offset = range->offset + tail;
			right->counted = right_counted;
			right->tree_left = NULL;
			right->tree_right = NULL;
			right->tree_end = 0;
			right->tree_height = 0;
		}
	} else if (tail < range->size) {
		/* Only the head goes, so the range is the right side. */
		range->offset += tail;
		range->counted = right_counted;
	} else {
		/* Nothing stays, so the range keeps no pages. */
		range->object = NULL;
		range->counted = 0;
	}

	/* Puts back every part that counts pages; no mark changes yet. */
	if (range->counted != 0)
		object->lock_tree = vm_lock_tree_insert(object->lock_tree, range);
	if (splits && right->counted != 0)
		object->lock_tree = vm_lock_tree_insert(object->lock_tree, right);
	if (departing.counted != 0)
		object->lock_tree = vm_lock_tree_insert(object->lock_tree, &departing);

	/* Takes the marks off the removed pages from the head, a batch at a time. */
	while (departing.counted != 0) {
		/* Leaves the record out of the tree while the pages are asked about. */
		object->lock_tree = vm_lock_tree_remove(object->lock_tree, &departing);

		departing_end = departing.offset + departing.counted;
		page = vm_object_page_at_or_after(object, departing.offset);
		for (asked = 0;
		     asked < VM_OBJECT_LOCK_BATCH;
		     asked++) {
			if (page == NULL || (uint64_t)page->offset >= departing_end)
				break;

			/* A page another record covers keeps its mark. */
			covered = vm_lock_tree_covers(object->lock_tree, (uint64_t)page->offset);
			if (!covered)
				page_lock_clear(object, page);
			page = vm_object_page_after(object, page);
		}

		/* Keeps what is not looked at yet, and lets others in before going on. */
		if (page == NULL || (uint64_t)page->offset >= departing_end) {
			departing.counted = 0;
		} else {
			departing.counted = departing_end - (uint64_t)page->offset;
			departing.offset = (uint64_t)page->offset;
			object->lock_tree = vm_lock_tree_insert(object->lock_tree, &departing);

			spin_unlock_irqrestore(&object->lock, irq);
			irq = spin_lock_irqsave(&object->lock);
		}
	}

	spin_unlock_irqrestore(&object->lock, irq);
}

/*
 * Makes one locked range keep the pages of two that touch.
 *
 * Both are counted to the end; the caller then adds the size of the right one
 * to the left and frees it.
 */
void
vm_object_lock_join(
	struct vm_lock_range *left,
	struct vm_lock_range *right)
{
	struct vm_object *object;
	unsigned long irq;

	object = left->object;

	irq = spin_lock_irqsave(&object->lock);

	if (left->counted != left->size || right->counted != right->size)
		HAL_FATAL("VM lock join of ranges still being counted");

	/* Takes both out and puts the left one back with all they counted. */
	object->lock_tree = vm_lock_tree_remove(object->lock_tree, left);
	object->lock_tree = vm_lock_tree_remove(object->lock_tree, right);
	left->counted += right->counted;
	object->lock_tree = vm_lock_tree_insert(object->lock_tree, left);

	spin_unlock_irqrestore(&object->lock, irq);
}

/* Allocates one page of physical memory. */
static int
alloc_vm_page(
	struct kern_pmem *memory)
{
	int error;

	/* Asks the HAL for one page of ordinary memory. */
	kern_memset(memory, 0, sizeof(*memory));
	error = vm_private_page_alloc(memory);

	/* Reports why the allocation failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tries one bounded clean-pressure pass before refusing optional cache growth.
 */
static int
object_memory_reserve(
	enum cache_memory_kind kind,
	int optional)
{
	int error;

	/*
	 * Keeps standalone VM fixtures usable without installing a budget
	 * owner.
	 */
	if (cache_memory_reserve == NULL)
		return 0;

	/* Asks the budget owner for one page. */
	error = cache_memory_reserve(kind, PAGE_SIZE, optional);
	if (error == 0 || !optional || cache_memory_reclaim == NULL)
		return error;

	/*
	 * Reclaims only independent idle ownership; the current read stays
	 * active.
	 */
	if (cache_memory_reclaim(PAGE_SIZE) == 0)
		return error;

	/* Reports the failure. */
	error = cache_memory_reserve(kind, PAGE_SIZE, optional);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Serializes descriptor ownership without sleeping or taking another lock. */
static bool
object_slab_lock(
	void)
{
	unsigned expected;
	bool enabled;

	/*
	 * Preserves interrupt state while acquiring the short metadata guard.
	 */
	enabled = hal_irq_disable != NULL ? hal_irq_disable() : false;
	expected = 0;
	while (!atomic_compare_exchange(&page_slab_lock, &expected, 1)) {
		expected = 0;
		hal_compiler_barrier();
	}

	return enabled;
}

/* Releases metadata ownership before restoring interrupts. */
static void
object_slab_unlock(
	bool enabled)
{
	atomic_store_release(&page_slab_lock, 0);

	if (enabled && hal_irq_enable != NULL)
		hal_irq_enable();
}

/* Takes the clock's spin word with interrupts disabled. */
static bool
clock_lock(
	void)
{
	unsigned expected;
	bool enabled;

	/* Spins with interrupts off, as a completion may publish a page under an object lock. */
	enabled = hal_irq_disable != NULL ? hal_irq_disable() : false;
	expected = 0;
	while (!atomic_compare_exchange(&file_clock_lock, &expected, 1)) {
		expected = 0;
		hal_compiler_barrier();
	}

	/* Reports the interrupt state the unlock restores. */
	return enabled;
}

/* Releases the clock's spin word before restoring interrupts. */
static void
clock_unlock(
	bool enabled)
{
	atomic_store_release(&file_clock_lock, 0);

	if (enabled && hal_irq_enable != NULL)
		hal_irq_enable();
}

/* Finds the page descriptor a clock node is embedded in. */
static struct vm_object_page *
clock_page(
	struct page_clock_node *node)
{
	struct vm_object_page *page;

	/* Steps back from the node to the start of its descriptor. */
	page = (struct vm_object_page *)(void *)((char *)node - offsetof(struct vm_object_page, clock));

	/* Reports the descriptor. */
	return page;
}

/* Constructs a private metadata slab outside all VM and slab locks. */
static struct vm_object_page_slab *
object_slab_alloc(
	int optional)
{
	struct kern_pmem memory;
	struct vm_object_page_slab *slab;
	struct vm_object_page *page;
	size_t header;
	size_t offset;

	/*
	 * Reserves the entire physical page, including unused descriptor
	 * capacity.
	 */
	if (object_memory_reserve(CACHE_MEMORY_FILE_META, optional) != 0)
		return NULL;

	kern_memset(&memory, 0, sizeof(memory));

	if (alloc_vm_page(&memory) != HAL_OK) {
		if (cache_memory_cancel != NULL)
			cache_memory_cancel(CACHE_MEMORY_FILE_META, PAGE_SIZE);
		return NULL;
	}

	if (memory.size != PAGE_SIZE || hal_pmem_to_kernel(memory.paddr) == NULL)
		HAL_FATAL("unexpected VM descriptor slab allocation");

	/*
	 * Formats aligned descriptors without consuming the fixed kernel heap.
	 */
	slab = hal_pmem_to_kernel(memory.paddr);
	kern_memset(slab, 0, PAGE_SIZE);
	slab->memory = memory;

	/*
	 * Carves the page after the slab header into descriptors and puts
	 * every one of them on the slab's free list.  The header size is
	 * rounded up so the first descriptor is correctly aligned, and the
	 * walk stops before the last descriptor that would not fit whole.
	 */
	header = VM_OBJECT_PAGE_SLAB_HEADER;
	for (offset = header;
	     offset + sizeof(*page) <= PAGE_SIZE;
	     offset += sizeof(*page)) {
		page = (struct vm_object_page *)((char *)slab + offset);
		page->metadata_slab = slab;
		page->next = slab->free_pages;
		slab->free_pages = page;
	}

	if (slab->free_pages == NULL)
		HAL_FATAL("VM page descriptor exceeds metadata slab");

	if (cache_memory_commit != NULL)
		cache_memory_commit(CACHE_MEMORY_FILE_META, PAGE_SIZE);

	return slab;
}

/* Borrows a descriptor, adding one private slab only when no slot is free. */
static struct vm_object_page *
object_descriptor_alloc(
	int optional)
{
	struct vm_object_page_slab *slab;
	struct vm_object_page_slab *prepared;
	struct vm_object_page *page;
	bool enabled;

	/*
	 * Finds existing capacity without entering an allocator under the
	 * guard.
	 */
	enabled = object_slab_lock();
	slab = page_slabs;
	if (slab == NULL) {
		object_slab_unlock(enabled);

		prepared = object_slab_alloc(optional);
		if (prepared == NULL)
			return NULL;

		enabled = object_slab_lock();

		prepared->next = page_slabs;

		if (page_slabs != NULL)
			page_slabs->previous = prepared;

		page_slabs = prepared;
		slab = prepared;
	}

	/*
	 * Holds the slab through the descriptor's complete private/resident
	 * lifetime.
	 */
	page = slab->free_pages;
	slab->free_pages = page->next;
	slab->used++;

	/* Takes a slab that has run out off the head of the list. */
	if (slab->free_pages == NULL) {
		page_slabs = slab->next;
		if (page_slabs != NULL)
			page_slabs->previous = NULL;
		slab->next = NULL;
	}

	object_slab_unlock(enabled);

	kern_memset(page, 0, sizeof(*page));
	page->metadata_slab = slab;

	return page;
}

/*
 * Returns one descriptor and retires its slab only after the last owner leaves.
 */
static void
object_descriptor_free(
	struct vm_object_page *page)
{
	struct vm_object_page_slab *slab;
	struct kern_pmem memory;
	bool enabled;

	/*
	 * Removes empty slabs from allocation visibility before physical
	 * retirement.
	 */
	slab = page->metadata_slab;
	kern_memset(&memory, 0, sizeof(memory));

	/* A descriptor the clock still names would be swept after its reuse. */
	if (page->clock.linked)
		HAL_FATAL("VM page descriptor freed on the clock");

	enabled = object_slab_lock();
	if (slab == NULL || slab->used == 0)
		HAL_FATAL("VM page descriptor ownership underflow");

	/* A slab that had no free descriptor becomes allocatable again. */
	if (slab->free_pages == NULL) {
		slab->previous = NULL;
		slab->next = page_slabs;
		if (page_slabs != NULL)
			page_slabs->previous = slab;
		page_slabs = slab;
	}

	/* Returns the descriptor to its slab. */
	page->next = slab->free_pages;
	slab->free_pages = page;
	slab->used--;

	/* An emptied slab leaves allocation and gives its memory back. */
	if (slab->used == 0) {
		if (slab->previous != NULL)
			slab->previous->next = slab->next;
		else
			page_slabs = slab->next;
		if (slab->next != NULL)
			slab->next->previous = slab->previous;
		memory = slab->memory;
	}

	object_slab_unlock(enabled);

	/* Releases physical metadata and its credits only outside the guard. */
	if (memory.size != 0) {
		if (hal_pmem_free(&memory.paddr, memory.size) != HAL_OK)
			HAL_FATAL("VM descriptor slab retirement failed");
		vm_phys_freed(memory.size / PAGE_SIZE);
		if (cache_memory_release != NULL)
			cache_memory_release(CACHE_MEMORY_FILE_META, PAGE_SIZE);
	}
}

/* Marks a resident page that a locked range keeps; the object lock is held. */
static void
page_lock_set(
	struct vm_object *object,
	struct vm_object_page *page)
{
	/* A page that two ranges keep is counted once. */
	if (page->locked != 0)
		return;

	page->locked = 1;
	object->locked_pages++;
}

/* Takes the mark off a resident page; the object lock is held. */
static void
page_lock_clear(
	struct vm_object *object,
	struct vm_object_page *page)
{
	/* An unmarked page is not counted. */
	if (page->locked == 0)
		return;

	/* The count and the marks must agree. */
	if (object->locked_pages == 0)
		HAL_FATAL("VM object locked page count underflow");

	page->locked = 0;
	object->locked_pages--;
}

/* Reports the empty subtree height without dereferencing a missing child. */
static unsigned
page_index_height(
	const struct vm_object_page *page)
{
	if (page == NULL)
		return 0;

	return page->index_height;
}

/* Refreshes one node after its children change. */
static void
page_index_update(
	struct vm_object_page *page)
{
	unsigned left;
	unsigned right;

	/* Derives height from already balanced child subtrees. */
	left = page_index_height(page->index_left);
	right = page_index_height(page->index_right);
	page->index_height = 1U + (left > right ? left : right);
}

/* Rotates a right-heavy subtree without changing page identity. */
static struct vm_object_page *
page_index_rotate_left(
	struct vm_object_page *page)
{
	struct vm_object_page *root;

	/* Transfers the middle subtree before refreshing both heights. */
	root = page->index_right;
	page->index_right = root->index_left;
	root->index_left = page;
	page_index_update(page);
	page_index_update(root);
	return root;
}

/* Rotates a left-heavy subtree without changing page identity. */
static struct vm_object_page *
page_index_rotate_right(
	struct vm_object_page *page)
{
	struct vm_object_page *root;

	/* Transfers the middle subtree before refreshing both heights. */
	root = page->index_left;
	page->index_left = root->index_right;
	root->index_right = page;
	page_index_update(page);
	page_index_update(root);
	return root;
}

/* Restores the AVL height bound after one insertion or removal. */
static struct vm_object_page *
page_index_balance(
	struct vm_object_page *page)
{
	unsigned left;
	unsigned right;

	/* Measures the changed children before choosing a rotation. */
	page_index_update(page);
	left = page_index_height(page->index_left);

	/* Corrects a left-heavy subtree, including its inner-heavy case. */
	right = page_index_height(page->index_right);
	if (left > right + 1U) {
		/*
		 * The left subtree is at least two levels taller than the
		 * right one, so an insertion or a removal on the left has
		 * left this node out of balance.
		 */

		/*
		 * When the taller side of that left child is its own right
		 * subtree, the imbalance is the inner-heavy case: one right
		 * rotation here would only move it.  Rotating the child left
		 * first turns it into the outer-heavy case.
		 */
		if (page_index_height(page->index_left->index_right) >
		    page_index_height(page->index_left->index_left))
			page->index_left = page_index_rotate_left(page->index_left);

		/* Rotates right, which lifts the left child into this place. */
		page = page_index_rotate_right(page);
	} else if (right > left + 1U) {
		/*
		 * The mirror case: the right subtree is at least two levels
		 * taller than the left one.
		 */

		/*
		 * When the taller side of that right child is its own left
		 * subtree, this is the inner-heavy case.  Rotating the child
		 * right first turns it into the outer-heavy case.
		 */
		if (page_index_height(page->index_right->index_left) >
		    page_index_height(page->index_right->index_right))
			page->index_right = page_index_rotate_right(page->index_right);

		/* Rotates left, which lifts the right child into this place. */
		page = page_index_rotate_left(page);
	}

	/* Returns the balanced subtree root to its parent. */
	return page;
}

/* Inserts one unique page while preserving ordered child keys. */
static struct vm_object_page *
page_index_insert(
	struct vm_object_page *root,
	struct vm_object_page *page)
{
	/* Publishes a new leaf or rejects an inconsistent duplicate owner. */
	if (root == NULL)
		return page;
	if (root->offset == page->offset)
		HAL_FATAL("duplicate VM object page index key");

	/* Descends through one subtree and repairs heights on return. */
	if (page->offset < root->offset)
		root->index_left = page_index_insert(root->index_left, page);
	else
		root->index_right = page_index_insert(root->index_right, page);

	root = page_index_balance(root);

	return root;
}

/* Extracts the successor node itself, preserving all descriptor identities. */
static struct vm_object_page *
page_index_extract_min(
	struct vm_object_page *root,
	struct vm_object_page **minimum)
{
	/* Removes the smallest node and returns its surviving right subtree. */
	if (root->index_left == NULL) {
		*minimum = root;
		return root->index_right;
	}

	/* Repairs ancestors after unlinking the successor. */
	root->index_left = page_index_extract_min(root->index_left, minimum);
	root = page_index_balance(root);

	return root;
}

/* Removes the exact descriptor without copying another page's contents. */
static struct vm_object_page *
page_index_remove(
	struct vm_object_page *root,
	struct vm_object_page *page)
{
	struct vm_object_page *successor;
	struct vm_object_page *right;

	/* Detects list/index divergence at the mutation which caused it. */
	if (root == NULL)
		HAL_FATAL("missing VM object page index key");

	/* Finds the exact key, preserving a balanced path after removal. */
	if (page->offset < root->offset) {
		root->index_left = page_index_remove(root->index_left, page);
	} else if (page->offset > root->offset) {
		root->index_right = page_index_remove(root->index_right, page);
	} else {
		/* A node with at most one child is replaced by that child. */
		if (root != page)
			HAL_FATAL("VM object page index identity mismatch");
		if (root->index_left == NULL)
			return root->index_right;
		if (root->index_right == NULL)
			return root->index_left;

		/* Otherwise the in-order successor takes the node's place. */
		right = page_index_extract_min(root->index_right, &successor);
		successor->index_left = root->index_left;
		successor->index_right = right;
		root = successor;
	}

	root = page_index_balance(root);

	return root;
}
