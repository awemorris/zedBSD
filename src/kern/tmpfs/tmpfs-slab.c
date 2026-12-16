/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The slab that packs tmpfs nodes and directory entries into pages.
 *
 * A slab is one physical page.  Its first bytes are the slab's record (the
 * free mask of kern/buf-slab.h, the page's memory, and the cache that owns
 * it) and the slots follow, so an object leads back to its slab by
 * clearing the low bits of its address and to its slot by its distance
 * from the first slot.  Pages are taken and given back outside the cache's
 * lock, which only ever covers a constant number of steps.
 */

#include "tmpfs-slab.h"
#include "kern/page.h"
#include "kern/pmem.h"
#include "kern/vm-phys.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <stdint.h>
#include <hal/hal.h>

/*
 * How the slots and the objects are aligned.  The kernel heap hands out
 * sixteen-byte aligned memory, and an object taken here may hold anything
 * a heap object may.
 */
#define TMPFS_SLAB_ALIGNMENT 16U

/*
 * One page of objects.
 *
 * The record comes first, so the slab index (kern/buf-slab.h) and the slab
 * name the same address.  The page lives while an object in it is in use,
 * or while the index keeps it as the one spare empty slab.  owner is the
 * cache the page belongs to, checked when an object is given back so that
 * an object freed to the wrong cache is caught instead of corrupting a
 * mask.
 */
struct tmpfs_slab {
	struct buf_slab_record record;
	struct kern_pmem memory;
	struct tmpfs_slab_cache *owner;
};

static size_t tmpfs_slab_round(size_t size);
static int tmpfs_slab_grow(struct tmpfs_slab_cache *cache);

/*
 * Prepares a cache for objects of one size.
 *
 * object_size is rounded up to the slab alignment.  Reports 0, or EOVERFLOW
 * for a size that leaves no slot in a page or more slots than a slab's
 * free mask can name.  Nothing is allocated: the first page comes with the
 * first object.
 */
int
tmpfs_slab_init(
	struct tmpfs_slab_cache *cache,
	size_t object_size,
	const char *name)
{
	size_t header_size;
	size_t rounded;
	size_t slots;

	/* Refuses an object that cannot fit in a page, before rounding can overflow. */
	if (object_size == 0 || object_size > KERN_PAGE_SIZE)
		return EOVERFLOW;

	/* Sizes the record that precedes the slots and the slots themselves. */
	header_size = tmpfs_slab_round(sizeof(struct tmpfs_slab));
	rounded = tmpfs_slab_round(object_size);
	if (header_size >= KERN_PAGE_SIZE)
		return EOVERFLOW;

	/* Counts how many slots one page holds, at most as many as the free mask has bits. */
	slots = (KERN_PAGE_SIZE - header_size) / rounded;
	if (slots == 0)
		return EOVERFLOW;
	if (slots > BUF_SLAB_SLOTS_MAX)
		slots = BUF_SLAB_SLOTS_MAX;

	/* Starts the cache with no page and no object. */
	kern_memset(cache, 0, sizeof(*cache));
	spin_init(&cache->lock, LOCK_RANK_SWAP, name);
	cache->name = name;
	cache->object_size = rounded;
	cache->header_size = header_size;
	cache->slots = (unsigned)slots;

	/* Succeeded: the cache is ready for its first object. */
	return 0;
}

/*
 * Takes a zeroed object from the cache.
 *
 * A page is added when every slot is in use.  Reports the object, or NULL
 * when no physical page can be had for a new slab.
 */
void *
tmpfs_slab_alloc(
	struct tmpfs_slab_cache *cache)
{
	struct buf_slab_record *record;
	struct tmpfs_slab *slab;
	unsigned long irq;
	unsigned slot;
	uint8_t *object;
	int taken;
	int error;

	/* Retries after growing until a slot is taken or growth fails. */
	for (;;) {
		/* Takes a free slot from the first slab that has one, in a constant number of steps. */
		irq = spin_lock_irqsave(&cache->lock);

		taken = buf_slab_take(&cache->index, &record, &slot);

		spin_unlock_irqrestore(&cache->lock, irq);

		/* A slot was taken: the object in it is the caller's. */
		if (taken == 0)
			break;

		/* No slab has a free slot: adds a page, or gives up when memory is short. */
		error = tmpfs_slab_grow(cache);
		if (error != 0)
			return NULL;
	}

	/* Clears the object, which held whatever its last user left. */
	slab = (struct tmpfs_slab *)record;
	object = (uint8_t *)slab + cache->header_size + (size_t)slot * cache->object_size;
	kern_memset(object, 0, cache->object_size);

	/* Succeeded: a zeroed object. */
	return object;
}

/*
 * Gives an object back to the cache.
 *
 * A page left with no object in use beyond the one spare the index keeps is
 * returned to the physical allocator.  An object that is not in this cache,
 * or is free already, stops the kernel: the free mask would be corrupt.
 */
void
tmpfs_slab_free(
	struct tmpfs_slab_cache *cache,
	void *object)
{
	struct tmpfs_slab *slab;
	struct kern_pmem release;
	uintptr_t address;
	uintptr_t first;
	size_t distance;
	unsigned slot;
	unsigned long irq;
	int put;
	int freed;

	/* Ignores a missing object. */
	if (object == NULL)
		return;

	/* Names the slab from the object's address: the page that holds it. */
	address = (uintptr_t)object;
	slab = (struct tmpfs_slab *)(address & ~((uintptr_t)KERN_PAGE_SIZE - 1U));
	first = (uintptr_t)slab + cache->header_size;

	/* Refuses an object that no slot of a slab of this cache could be. */
	if (address < first)
		HAL_FATAL("tmpfs slab free below the first slot");
	distance = (size_t)(address - first);
	if (distance % cache->object_size != 0)
		HAL_FATAL("tmpfs slab free off a slot boundary");
	if (slab->owner != cache)
		HAL_FATAL("tmpfs slab free to the wrong cache");
	if (distance / cache->object_size >= cache->slots)
		HAL_FATAL("tmpfs slab free past the last slot");
	slot = (unsigned)(distance / cache->object_size);

	/*
	 * Gives the slot back; a slab left with no object in use beyond the
	 * spare the index keeps has left the index, and its page is retired.
	 */
	irq = spin_lock_irqsave(&cache->lock);

	put = buf_slab_put(&cache->index, &slab->record, slot);
	if (put == 1) {
		release = slab->memory;
		cache->pages--;
	}

	spin_unlock_irqrestore(&cache->lock, irq);

	/* A slot outside the slab or already free means the mask was corrupt. */
	if (put < 0)
		HAL_FATAL("tmpfs slab free of a free slot");

	/* Releases the page unlocked. */
	if (put == 1) {
		freed = hal_pmem_free(&release.paddr, release.size);
		if (freed != HAL_OK)
			HAL_FATAL("tmpfs slab page retirement failed");
		vm_phys_kernel_freed(1U);
	}
}

/*
 * Reports what one object costs in memory: the page divided by the slots in
 * it, rounded up.
 *
 * It is the figure the ceiling on all tmpfs nodes divides physical memory
 * by, so a page holding fewer slots than it could does not undercount.
 */
size_t
tmpfs_slab_object_cost(
	const struct tmpfs_slab_cache *cache)
{
	size_t cost;

	/* An unprepared cache costs a whole page for each object, the worst case. */
	if (cache->slots == 0)
		return KERN_PAGE_SIZE;

	/* Divides the page among its slots, rounding up. */
	cost = (KERN_PAGE_SIZE + cache->slots - 1U) / cache->slots;

	/* Succeeded: the cost of one object. */
	return cost;
}

/*
 * Reports how many pages the cache holds now.
 */
unsigned
tmpfs_slab_page_count(
	struct tmpfs_slab_cache *cache)
{
	unsigned long irq;
	unsigned pages;

	/* Samples the count under the lock. */
	irq = spin_lock_irqsave(&cache->lock);

	pages = cache->pages;

	spin_unlock_irqrestore(&cache->lock, irq);

	/* Succeeded: the pages the cache holds. */
	return pages;
}

/* Rounds a size up to the slab alignment. */
static size_t
tmpfs_slab_round(
	size_t size)
{
	size_t rounded;

	/* Adds what is missing to the next multiple of the alignment. */
	rounded = (size + TMPFS_SLAB_ALIGNMENT - 1U) & ~((size_t)TMPFS_SLAB_ALIGNMENT - 1U);

	/* Succeeded: the rounded size. */
	return rounded;
}

/* Adds one page of free slots to the cache. */
static int
tmpfs_slab_grow(
	struct tmpfs_slab_cache *cache)
{
	struct kern_pmem memory;
	struct tmpfs_slab *slab;
	unsigned long irq;
	int inserted;
	int allocated;

	/* Counts the page as pinned kernel memory and claims it above the floor of the kernel. */
	if (vm_phys_kernel_take(1U) != 0)
		return ENOMEM;

	/* Takes a physical page, unlocked because the allocator may reclaim. */
	allocated = hal_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, &memory.paddr);
	if (allocated != HAL_OK) {
		vm_phys_kernel_cancel(1U);
		return ENOMEM;
	}
	vm_phys_kernel_settle(1U);
	memory.size = KERN_PAGE_SIZE;

	/*
	 * Records the memory and the cache the page belongs to.  The rest of the
	 * record is set when the slab joins the index, and an object is cleared
	 * when it is taken, so the page itself needs no clearing.
	 */
	slab = hal_pmem_to_kernel(memory.paddr);
	slab->memory = memory;
	slab->owner = cache;

	/* Publishes the slab with every slot free; the slot count was checked at init. */
	irq = spin_lock_irqsave(&cache->lock);

	inserted = buf_slab_insert(&cache->index, &slab->record, cache->slots);
	if (inserted == 0)
		cache->pages++;

	spin_unlock_irqrestore(&cache->lock, irq);

	/* A slot count the index refuses cannot happen after the check at init. */
	if (inserted != 0)
		HAL_FATAL("tmpfs slab capacity refused");

	/* Succeeded: the new page's objects can be taken. */
	return 0;
}
