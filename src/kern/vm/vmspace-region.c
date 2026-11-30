/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The region list of an address space: range checks, insertion and
 * lookup, the per-region page index, and the search for free ranges.
 *
 * The list is sorted by start address, and an AVL tree of the same regions
 * by start (struct vmspace's region_index) finds the region of an address in
 * logarithmic time: a process such as a web browser has thousands of
 * regions, and every system call that reads or writes user memory looks one
 * up.  Whatever links a region into the list or unlinks one indexes it
 * (vmspace_insert_region, vmspace_region_index_add) or takes it out of the
 * index (vmspace_region_index_remove) under the same hold of the VM lock.
 *
 * A region's pages are on a doubly linked list and, past a few, in a hash
 * index by address, so that a page joins or leaves its region in constant
 * time, and a split or a join of regions moves only the pages of the part
 * that changes hands (vmspace_region_pages_move, vmspace_region_pages_join):
 * a just-in-time compiler or an allocator flips the protection of a few
 * pages of a large region many times a second.
 */

#include "kern/vmspace.h"
#include "kern/vm-device.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/sched.h"
#include "kern/swap.h"
#include "kern/vm-commit.h"
#include "kern/vm-lock.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <kern/kcrt.h>
#include "kern/clock.h"
#include "vmspace-internal.h"

static unsigned region_index_height(const struct vm_region *region);
static void region_index_update(struct vm_region *region);
static struct vm_region *region_index_rotate_left(struct vm_region *region);
static struct vm_region *region_index_rotate_right(struct vm_region *region);
static struct vm_region *region_index_balance(struct vm_region *region);
static struct vm_region *region_index_insert(struct vm_region *root, struct vm_region *region);
static struct vm_region *region_index_extract_min(struct vm_region *root, struct vm_region **minimum);
static struct vm_region *region_index_remove(struct vm_region *root, struct vm_region *region);
static struct vm_region *region_index_before(struct vmspace *vm, uintptr_t address);
static int region_page_index_rebuild(struct vm_region *region, int keep);
static void region_page_index_insert(struct vm_region *region, struct vm_page *page);
static void region_page_index_remove(struct vm_region *region, struct vm_page *page);
static void region_page_move(struct vm_region *from, struct vm_region *to, struct vm_page *page);

/*
 * Tests whether a page-aligned range lies inside the user address range.
 */
int
vmspace_range_valid(
	uintptr_t start,
	size_t size)
{
	vmspace_layout_init();

	if (size == 0)
		return 0;

	if ((start & (PAGE_SIZE - 1U)) != 0)
		return 0;

	if ((size & (PAGE_SIZE - 1U)) != 0)
		return 0;

	if (start < vm_layout.user_minimum)
		return 0;

	if (start >= vm_layout.user_limit)
		return 0;

	if (size > vm_layout.user_limit - start)
		return 0;

	return 1;
}

/*
 * Tests whether a range intersects any region.
 */
int
vmspace_overlaps(
	struct vmspace *vm,
	uintptr_t start,
	size_t size)
{
	struct vm_region *region;
	uintptr_t end;

	/*
	 * Only the first region that ends past the start can share a byte
	 * with the range: the regions are sorted and do not overlap, so every
	 * later one starts after it.
	 */
	end = start + size;
	region = vmspace_region_from(vm, start);
	if (region != NULL && region->start < end)
		return 1;

	/* Reports a range no region touches. */
	return 0;
}

/*
 * Links a region into the address-sorted list and its index.
 */
void
vmspace_insert_region(
	struct vmspace *vm,
	struct vm_region *region)
{
	struct vm_region **link;

	/* Links the region after the last one that starts before it. */
	link = vmspace_region_link(vm, region->start);
	region->next = *link;
	*link = region;

	/* Indexes it. */
	vmspace_region_index_add(vm, region);
}

/*
 * Finds the region that contains a whole range; the caller holds the VM lock.
 */
struct vm_region *
vmspace_find_region_locked(
	struct vmspace *vm,
	uintptr_t address,
	size_t size)
{
	struct vm_region *region;

	/* Rejects a malformed query. */
	if (vm == NULL || size == 0 || address > UINTPTR_MAX - size)
		return NULL;

	/* The region the address falls in, if any, must hold the whole range. */
	region = vmspace_region_from(vm, address);
	if (region == NULL || address < region->start)
		return NULL;
	if (address + size > region->start + region->size)
		return NULL;

	/* Succeeded: the region that contains the whole range. */
	return region;
}

/*
 * Finds the first region of the list that ends past an address: the one
 * that holds the address, or else the first one after it; NULL when no
 * region ends past it.  A walk of the regions from an address starts
 * here and follows the list.  The caller holds the VM lock.
 */
struct vm_region *
vmspace_region_from(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *node;
	struct vm_region *found;

	/* Descends the index, keeping the leftmost region that ends past the address. */
	found = NULL;
	node = vm->region_index;
	while (node != NULL) {
		if (address < node->start + node->size) {
			/* This one ends past it; an earlier one may too. */
			found = node;
			node = node->index_left;
		} else {
			/* This one ends at or before it; only later ones can. */
			node = node->index_right;
		}
	}

	/* Succeeded: the region, or NULL past the last one. */
	return found;
}

/*
 * Finds the link of the list where a region that starts at an address
 * belongs: the next field of the last region that starts before the
 * address, or the list head when none does.  The caller holds the VM lock.
 */
struct vm_region **
vmspace_region_link(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *before;

	/* The last region that starts before the address. */
	before = region_index_before(vm, address);
	if (before == NULL)
		return &vm->regions;

	/* Succeeded: the link after it. */
	return &before->next;
}

/*
 * Adds a region the caller has just linked into the list to the index.
 * The caller holds the VM lock.
 */
void
vmspace_region_index_add(
	struct vmspace *vm,
	struct vm_region *region)
{
	/* A leaf, rebalanced into place. */
	region->index_left = NULL;
	region->index_right = NULL;
	region->index_height = 1U;
	vm->region_index = region_index_insert(vm->region_index, region);
}

/*
 * Removes a region the caller unlinks from the list from the index, while
 * its start is still the one it was indexed by.  The caller holds the VM
 * lock.
 */
void
vmspace_region_index_remove(
	struct vmspace *vm,
	struct vm_region *region)
{
	/* Takes it out and forgets its place. */
	vm->region_index = region_index_remove(vm->region_index, region);
	region->index_left = NULL;
	region->index_right = NULL;
	region->index_height = 0U;
}

/*
 * Finds the page record of an address within a region.
 */
struct vm_page *
vmspace_find_page(
	struct vm_region *region,
	uintptr_t address)
{
	struct vm_page *page;
	size_t bucket;

	/* Looks for the page that starts at the containing page address. */
	address &= ~(uintptr_t)(PAGE_SIZE - 1U);

	/* Walks one bucket of the index when the region has one. */
	if (region->page_index != NULL) {
		bucket = (address / PAGE_SIZE) & (region->page_index_size - 1U);
		for (page = region->page_index[bucket]; page != NULL; page = page->index_next) {
			if (page->address == address)
				return page;
		}

		/* The index holds every page of the region. */
		return NULL;
	}

	/* Otherwise walks the region's list. */
	for (page = region->pages; page != NULL; page = page->next) {
		if (page->address == address)
			return page;
	}

	/* No page starts there. */
	return NULL;
}

/*
 * Links a page into a region's list and index.  The caller has set the
 * page's region and holds the VM lock.
 */
void
vmspace_region_page_link(
	struct vm_region *region,
	struct vm_page *page)
{
	/* Puts it at the head of the list. */
	page->prev = NULL;
	page->next = region->pages;
	if (page->next != NULL)
		page->next->prev = page;
	region->pages = page;

	/* Counts and indexes it. */
	region_page_index_insert(region, page);
}

/*
 * Unlinks a page from its region's list and index, without a walk of the
 * list.  The caller holds the VM lock.
 */
void
vmspace_region_page_unlink(
	struct vm_region *region,
	struct vm_page *page)
{
	int linked;

	/* A page the list does not hold means the list and the page diverged. */
	linked = vmspace_region_page_linked(region, page);
	if (!linked)
		HAL_FATAL("VM page missing from its region list");

	/* Joins its neighbours. */
	if (page->prev != NULL)
		page->prev->next = page->next;
	else
		region->pages = page->next;
	if (page->next != NULL)
		page->next->prev = page->prev;
	page->next = NULL;
	page->prev = NULL;

	/* Uncounts it and takes it out of the index. */
	region_page_index_remove(region, page);
}

/*
 * Tells whether a page is on a region's list: 1 when it is, 0 for one
 * that was never linked or was unlinked.  The caller holds the VM lock.
 */
int
vmspace_region_page_linked(
	const struct vm_region *region,
	const struct vm_page *page)
{
	/* The head has no predecessor. */
	if (region->pages == page)
		return 1;

	/* Any other page of a list has one; an unlinked page has none. */
	if (page->prev != NULL && page->region == region)
		return 1;

	/* Succeeded: the page is on no list of this region. */
	return 0;
}

/*
 * Moves the pages of a region that lie in [start, end) to another region,
 * pointing each at its new region.
 *
 * The cost follows the pages that move, not the region: when the range
 * holds fewer page addresses than the region holds pages, each address of
 * the range is looked up in the index; otherwise the list is walked once.
 * An index left far larger than its pages is shrunk.  The caller holds
 * the VM lock.
 */
void
vmspace_region_pages_move(
	struct vm_region *from,
	struct vm_region *to,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_page *page;
	struct vm_page *next;
	uintptr_t address;
	size_t span;

	/* Looks each address of a short range up in the index. */
	span = (end - start) / PAGE_SIZE;
	if (from->page_index != NULL && span < from->page_count) {
		for (address = start; address < end; address += PAGE_SIZE) {
			/* Moves every page at the address (a fault's placeholder may share it). */
			page = vmspace_find_page(from, address);
			while (page != NULL) {
				region_page_move(from, to, page);
				page = vmspace_find_page(from, address);
			}
		}
	} else {
		/* Otherwise walks the list once, keeping each next page before its page moves. */
		page = from->pages;
		while (page != NULL) {
			next = page->next;
			if (page->address >= start && page->address < end)
				region_page_move(from, to, page);
			page = next;
		}
	}

	/*
	 * Shrinks an index that holds under an eighth of its buckets in
	 * pages; one built for them has twice as many buckets, so a region
	 * that gains its pages back does not rebuild at once.  A region left
	 * with few pages loses its index.
	 */
	if (from->page_index != NULL &&
	    from->page_count < from->page_index_size / 8U)
		(void)region_page_index_rebuild(from, 1);
}

/*
 * Moves every page of a region to another one, before the first region
 * is freed.  The caller holds the VM lock.
 */
void
vmspace_region_pages_join(
	struct vm_region *into,
	struct vm_region *from)
{
	/* Moves the pages one by one from the head. */
	while (from->pages != NULL)
		region_page_move(from, into, from->pages);

	/* The emptied region keeps no index. */
	vmspace_region_page_index_free(from);
	from->page_index_retry = 0;
}

/*
 * Tells whether a region has a wired page in [start, end): 1 when it has,
 * 0 otherwise.  As vmspace_region_pages_move does, it looks the addresses
 * of a range shorter than the region's pages up in the index, and walks
 * the list otherwise.  The caller holds the VM lock.
 */
int
vmspace_region_range_wired(
	struct vm_region *region,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_page *page;
	uintptr_t address;
	size_t span;

	/* Clips the range to the region. */
	if (start < region->start)
		start = region->start;
	if (end > region->start + region->size)
		end = region->start + region->size;
	if (start >= end)
		return 0;

	/* Looks each address of a short range up in the index. */
	span = (end - start) / PAGE_SIZE;
	if (region->page_index != NULL && span < region->page_count) {
		for (address = start; address < end; address += PAGE_SIZE) {
			/* Looks at every page of the address's bucket that is at the address. */
			for (page = region->page_index[(address / PAGE_SIZE) & (region->page_index_size - 1U)];
			     page != NULL;
			     page = page->index_next) {
				if (page->address == address && page->wire_count != 0)
					return 1;
			}
		}

		/* Succeeded: no page of the range is wired. */
		return 0;
	}

	/* Otherwise walks the list once. */
	for (page = region->pages; page != NULL; page = page->next) {
		if (page->address >= start &&
		    page->address < end &&
		    page->wire_count != 0)
			return 1;
	}

	/* Succeeded: no page of the range is wired. */
	return 0;
}

/*
 * Frees a region's page index; the pages stay on the list.
 */
void
vmspace_region_page_index_free(
	struct vm_region *region)
{
	/* Gives the buckets back and leaves the region without an index. */
	kern_free(region->page_index);
	region->page_index = NULL;
	region->page_index_size = 0;
}

/*
 * Finds a free aligned range between two bounds; the caller holds the VM lock.
 */
int
vmspace_find_free_range_bounded_locked(
	struct vmspace *vm,
	uintptr_t minimum,
	uintptr_t maximum,
	size_t size,
	size_t alignment,
	uintptr_t *mapped)
{
	uintptr_t start;
	uintptr_t limit;
	struct vm_region *region;
	int moved;

	vmspace_layout_init();

	/* Validates the bounds and rounds the size up to pages. */
	if (vm == NULL ||
	    mapped == NULL ||
	    size == 0 ||
	    alignment < PAGE_SIZE ||
	    (alignment & (alignment - 1U)) != 0 ||
	    minimum < vm_layout.user_minimum ||
	    maximum > vm_layout.user_limit ||
	    minimum >= maximum ||
	    size > (size_t)(maximum - minimum))
		return EINVAL;

	if (size > SIZE_MAX - (PAGE_SIZE - 1U))
		return EOVERFLOW;

	/* Rounds the size up to whole pages at the full address width. */
	size = (size + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);
	limit = maximum;
	if (vm->stack_guard_bottom != 0 && vm->stack_guard_bottom < limit)
		limit = vm->stack_guard_bottom;

	start = minimum;
	if (start > UINTPTR_MAX - (alignment - 1U))
		return ENOMEM;

	start = (start + alignment - 1U) & ~(uintptr_t)(alignment - 1U);

	/* Slides the candidate past every region it collides with. */
	for (;;) {
		moved = 0;

		if (start >= limit || size > limit - start)
			return ENOMEM;

		for (region = vmspace_region_from(vm, start);
		     region != NULL;
		     region = region->next) {
			if (start + size <= region->start)
				break;

			/* Moves the candidate past a region it overlaps. */
			if (start < region->start + region->size &&
			    region->start < start + size) {
				if (region->start > UINTPTR_MAX - region->size ||
				    region->start + region->size >
				    UINTPTR_MAX - (alignment - 1U))
					return ENOMEM;
				start = (region->start + region->size + alignment - 1U) &
					~(uintptr_t)(alignment - 1U);
				moved = 1;
				break;
			}
		}

		if (!moved)
			break;
	}

	*mapped = start;
	return 0;
}

/*
 * Finds a free aligned range at or above a hint in the mmap area; the caller
 * holds the VM lock.
 */
int
vmspace_find_free_range_locked(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	size_t alignment,
	uintptr_t *mapped)
{
	int error;

	/* Clamps the hint into the mapping area of the layout. */
	vmspace_layout_init();
	if (hint < vm_layout.mmap_base)
		hint = vm_layout.mmap_base;

	/* Searches from the hint up to the end of the user area, then wraps. */
	if (hint < vm_layout.user_limit)
		error = vmspace_find_free_range_bounded_locked(vm, hint, vm_layout.user_limit, size, alignment, mapped);
	else
		error = ENOMEM;
	if (error == ENOMEM && hint > vm_layout.mmap_base)
		error = vmspace_find_free_range_bounded_locked(vm, vm_layout.mmap_base, vm_layout.user_limit, size, alignment, mapped);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Maps anonymous memory at a free range near a hint; the caller holds the VM
 * locks.
 */
int
vmspace_map_find_locked(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	uintptr_t *mapped)
{
	uintptr_t start;
	int error;

	error = vmspace_find_free_range_locked(vm, hint, size, PAGE_SIZE, &start);
	if (error == 0)
		error = vmspace_map_anon_locked(vm, start,
		    (size + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U), prot, NULL);
	if (error == 0)
		*mapped = start;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Maps a private file region at a free range near a hint; the caller holds
 * the VM locks.
 */
int
vmspace_map_file_find_locked(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	struct vm_object *object,
	uintptr_t *mapped)
{
	uintptr_t start;
	size_t rounded;
	int error;

	/* Finds a free range large enough for the mapping. */
	error = vmspace_find_free_range_locked(vm, hint, size, PAGE_SIZE, &start);
	if (error != 0)
		return error;

	/* Maps the file there, clamping the data to the mapping. */
	rounded = (size + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);

	if (data_size > size)
		data_size = size;

	/* Maps the region, which takes the object reference. */
	error = vmspace_map_file_locked(vm, start, rounded, prot, file, offset, start, data_size, object, NULL);
	if (error == 0)
		*mapped = start;

	/* Reports why the mapping failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Maps a shared file region at a free range near a hint; the caller holds
 * the VM locks.
 */
int
vmspace_map_file_shared_find_locked(
	struct vmspace *vm,
	uintptr_t hint,
	size_t size,
	uint32_t prot,
	struct file *file,
	off_t offset,
	size_t data_size,
	struct vm_object *object,
	uintptr_t *mapped)
{
	uintptr_t start;
	size_t rounded;
	int error;

	/* Finds a valid page-aligned destination before publishing a region. */
	error = vmspace_find_free_range_locked(vm, hint, size, PAGE_SIZE, &start);
	if (error != 0)
		return error;

	/* Bounds the file portion to the requested mapping length. */
	rounded = (size + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);
	if (data_size > size)
		data_size = size;

	/* Publishes the prepared object only after address selection succeeds. */
	error = vmspace_map_file_shared_locked(
		vm, start, rounded, prot, file, offset, data_size, object, NULL);
	if (error == 0)
		*mapped = start;

	/* Reports the mapping outcome to the prepared-object owner. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the height of an index subtree, zero for an empty one. */
static unsigned
region_index_height(
	const struct vm_region *region)
{
	/* An empty subtree. */
	if (region == NULL)
		return 0U;

	/* Succeeded: the height kept in its root. */
	return region->index_height;
}

/* Refreshes one index node's height after its children change. */
static void
region_index_update(
	struct vm_region *region)
{
	unsigned left;
	unsigned right;

	/* One more than the taller child. */
	left = region_index_height(region->index_left);
	right = region_index_height(region->index_right);
	if (left > right)
		region->index_height = left + 1U;
	else
		region->index_height = right + 1U;
}

/* Rotates a right-heavy index subtree left; returns its new root. */
static struct vm_region *
region_index_rotate_left(
	struct vm_region *region)
{
	struct vm_region *root;

	/* The right child rises; its left subtree moves under the old root. */
	root = region->index_right;
	region->index_right = root->index_left;
	root->index_left = region;
	region_index_update(region);
	region_index_update(root);

	/* Succeeded: the subtree's new root. */
	return root;
}

/* Rotates a left-heavy index subtree right; returns its new root. */
static struct vm_region *
region_index_rotate_right(
	struct vm_region *region)
{
	struct vm_region *root;

	/* The left child rises; its right subtree moves under the old root. */
	root = region->index_left;
	region->index_left = root->index_right;
	root->index_right = region;
	region_index_update(region);
	region_index_update(root);

	/* Succeeded: the subtree's new root. */
	return root;
}

/* Restores the AVL height bound at one index node after an insertion or a removal below it. */
static struct vm_region *
region_index_balance(
	struct vm_region *region)
{
	unsigned left;
	unsigned right;

	/* Measures the children before choosing a rotation. */
	region_index_update(region);
	left = region_index_height(region->index_left);
	right = region_index_height(region->index_right);

	if (left > right + 1U) {
		/*
		 * Left-heavy.  When the left child leans right (the inner
		 * case), it is first rotated left so that one right rotation
		 * here balances the node.
		 */
		if (region_index_height(region->index_left->index_right) >
		    region_index_height(region->index_left->index_left))
			region->index_left = region_index_rotate_left(region->index_left);
		region = region_index_rotate_right(region);
	} else if (right > left + 1U) {
		/* Right-heavy, the mirror of the case above. */
		if (region_index_height(region->index_right->index_left) >
		    region_index_height(region->index_right->index_right))
			region->index_right = region_index_rotate_right(region->index_right);
		region = region_index_rotate_left(region);
	}

	/* Succeeded: the balanced subtree's root. */
	return region;
}

/* Inserts a region into an index subtree by its start; returns the subtree's new root. */
static struct vm_region *
region_index_insert(
	struct vm_region *root,
	struct vm_region *region)
{
	/* An empty subtree becomes the region. */
	if (root == NULL)
		return region;

	/* Two regions never start at one address: they would overlap. */
	if (region->start == root->start)
		HAL_FATAL("duplicate VM region index key");

	/* Descends to the side the start falls on, then rebalances on the way back. */
	if (region->start < root->start)
		root->index_left = region_index_insert(root->index_left, region);
	else
		root->index_right = region_index_insert(root->index_right, region);
	root = region_index_balance(root);

	/* Succeeded: the subtree's new root. */
	return root;
}

/* Takes the leftmost node out of an index subtree; returns the subtree's new root. */
static struct vm_region *
region_index_extract_min(
	struct vm_region *root,
	struct vm_region **minimum)
{
	/* The leftmost node leaves its right subtree in its place. */
	if (root->index_left == NULL) {
		*minimum = root;
		return root->index_right;
	}

	/* Descends left, then rebalances on the way back. */
	root->index_left = region_index_extract_min(root->index_left, minimum);
	root = region_index_balance(root);

	/* Succeeded: the subtree's new root. */
	return root;
}

/* Removes a region from an index subtree by its start; returns the subtree's new root. */
static struct vm_region *
region_index_remove(
	struct vm_region *root,
	struct vm_region *region)
{
	struct vm_region *successor;
	struct vm_region *right;

	/* A region missing from the index means the list and the index diverged. */
	if (root == NULL)
		HAL_FATAL("missing VM region index key");

	/* Finds the region by its start. */
	if (region->start < root->start) {
		root->index_left = region_index_remove(root->index_left, region);
	} else if (region->start > root->start) {
		root->index_right = region_index_remove(root->index_right, region);
	} else {
		/* The node of that start must be the region itself. */
		if (root != region)
			HAL_FATAL("VM region index identity mismatch");

		/* A node with at most one child is replaced by that child. */
		if (root->index_left == NULL)
			return root->index_right;
		if (root->index_right == NULL)
			return root->index_left;

		/* Otherwise its in-order successor takes its place. */
		right = region_index_extract_min(root->index_right, &successor);
		successor->index_left = root->index_left;
		successor->index_right = right;
		root = successor;
	}
	root = region_index_balance(root);

	/* Succeeded: the subtree's new root. */
	return root;
}

/* Finds the last region that starts before an address, or NULL; the caller holds the VM lock. */
static struct vm_region *
region_index_before(
	struct vmspace *vm,
	uintptr_t address)
{
	struct vm_region *node;
	struct vm_region *found;

	/* Descends the index, keeping the rightmost region that starts before the address. */
	found = NULL;
	node = vm->region_index;
	while (node != NULL) {
		if (node->start < address) {
			/* This one starts before it; a later one may too. */
			found = node;
			node = node->index_right;
		} else {
			/* This one starts at or after it; only earlier ones can start before. */
			node = node->index_left;
		}
	}

	/* Succeeded: the region, or NULL before the first one. */
	return found;
}

/*
 * Rebuilds a region's page index from its page list.
 *
 * The index has two buckets for every page, rounded up to a power of two and
 * at most VM_REGION_INDEX_MAXIMUM, once the region has enough pages to make
 * the list slow; below that the region has no index and faults walk the list
 * (a walk made faulting in a large library quadratic).  The new
 * buckets are had before the old ones go: without memory for them, keep
 * leaves a valid old index in place (its chains grow longer), and the next
 * try waits until the region has twice the pages, so that a failed try does
 * not make every fault walk the list.  Without keep
 * (the old index no longer matches the list) a failure leaves the region
 * without an index.  Returns 1 when the index was rebuilt, 0 otherwise.
 * The caller holds the VM lock.
 */
static int
region_page_index_rebuild(
	struct vm_region *region,
	int keep)
{
	struct vm_page **index;
	struct vm_page *page;
	size_t count;
	size_t size;
	size_t bucket;

	/* Counts the pages. */
	count = 0;
	for (page = region->pages; page != NULL; page = page->next)
		count++;
	region->page_count = count;

	/* A region with few pages keeps to its list. */
	if (count < VM_REGION_INDEX_MINIMUM) {
		vmspace_region_page_index_free(region);
		region->page_index_retry = 0;
		return 0;
	}

	/* Sizes the buckets to twice the pages, a power of two, within the maximum. */
	size = VM_REGION_INDEX_MINIMUM;
	while (size < count * 2U && size < VM_REGION_INDEX_MAXIMUM)
		size *= 2U;

	/* The new buckets, before the old ones go. */
	index = kern_calloc(size, sizeof(*index));
	if (index == NULL) {
		/* Not tried again until the region has twice the pages. */
		region->page_index_retry = count * 2U;

		/* A valid old index serves on; otherwise the list does. */
		if (!keep)
			vmspace_region_page_index_free(region);
		return 0;
	}

	/* The old index goes. */
	vmspace_region_page_index_free(region);
	region->page_index_retry = 0;

	/* Chains every page into its bucket. */
	for (page = region->pages; page != NULL; page = page->next) {
		bucket = (page->address / PAGE_SIZE) & (size - 1U);
		page->index_next = index[bucket];
		index[bucket] = page;
	}

	/* Publishes the index. */
	region->page_index = index;
	region->page_index_size = size;

	/* Succeeded: every page is in the new index. */
	return 1;
}

/*
 * Adds a page the caller has just linked into a region's list to the index
 * and counts it.
 *
 * An index that the page count has outgrown is rebuilt twice as large (up to
 * the maximum), which also takes in the new page; when that cannot be had,
 * the page joins the old index.  The caller holds the VM lock.
 */
static void
region_page_index_insert(
	struct vm_region *region,
	struct vm_page *page)
{
	size_t bucket;
	int rebuilt;

	/* Counts the page. */
	region->page_count++;

	/* Builds an index once the region has enough pages (and is not waiting after a failure). */
	if (region->page_index == NULL) {
		if (region->page_count >= VM_REGION_INDEX_MINIMUM &&
		    region->page_count >= region->page_index_retry)
			(void)region_page_index_rebuild(region, 0);
		return;
	}

	/* Rebuilds an index the count has outgrown, unless it is at its largest or waiting after a failure. */
	if (region->page_count > region->page_index_size &&
	    region->page_index_size < VM_REGION_INDEX_MAXIMUM &&
	    region->page_count >= region->page_index_retry) {
		rebuilt = region_page_index_rebuild(region, 1);
		if (rebuilt)
			return;
	}

	/* Chains the page into its bucket. */
	bucket = (page->address / PAGE_SIZE) & (region->page_index_size - 1U);
	page->index_next = region->page_index[bucket];
	region->page_index[bucket] = page;
}

/* Uncounts a page the caller is unlinking from a region's list and takes it out of the index. */
static void
region_page_index_remove(
	struct vm_region *region,
	struct vm_page *page)
{
	struct vm_page **link;
	size_t bucket;

	/* Uncounts the page. */
	if (region->page_count == 0)
		HAL_FATAL("VM region page count underflow");
	region->page_count--;

	/* A region without an index has nothing more to update. */
	if (region->page_index == NULL)
		return;

	/* Unchains the page from its bucket. */
	bucket = (page->address / PAGE_SIZE) & (region->page_index_size - 1U);
	link = &region->page_index[bucket];
	while (*link != NULL && *link != page)
		link = &(*link)->index_next;
	if (*link != page)
		HAL_FATAL("VM page missing from its region index");

	/* Leaves the page out of the chain. */
	*link = page->index_next;
	page->index_next = NULL;
}

/* Moves one page from a region's list and index to another region's. */
static void
region_page_move(
	struct vm_region *from,
	struct vm_region *to,
	struct vm_page *page)
{
	/* Leaves the old region and joins the new one. */
	vmspace_region_page_unlink(from, page);
	page->region = to;
	vmspace_region_page_link(to, page);
}
