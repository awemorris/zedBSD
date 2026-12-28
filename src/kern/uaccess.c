/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * User memory access.
 *
 * Copies between kernel and user memory go through the current vmspace
 * after a range check.  A pin snapshots the pages behind a user range so
 * that later copies cannot fault and cannot see the range unmapped.  The
 * pin paths live in the high text section because they run during page-in.
 */

#include <kern/vm-device.h>
#include "kern/uaccess.h"
#include "kern/kmem.h"
#include "kern/process.h"
#include "kern/page.h"
#include "kern/thread.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/vmspace.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <hal/hal.h>
#include <kern/pmem.h>
#include <limits.h>

_Static_assert(UACCESS_PIN_INLINE_PAGES * sizeof(struct vmspace_pinned_page) <=
    sizeof(((struct uaccess_pin *)0)->inline_pages),
    "a pin's inline storage must hold its inline page records");
_Static_assert(_Alignof(struct vmspace_pinned_page) <= _Alignof(uint64_t),
    "a pin's inline storage must be aligned for its page records");

#define UACCESS_EXT __attribute__((section(".hightext")))
#define PAGE_SIZE KERN_PAGE_SIZE

static struct vmspace *current_vmspace(void);
static UACCESS_EXT int pinned_range(const struct uaccess_pin *pin, size_t offset, size_t size, uint32_t prot, size_t *position);
static UACCESS_EXT int pin_range(struct vmspace *vm, uintptr_t address, size_t size, uint32_t prot, struct vmspace_pinned_page *records, size_t capacity, struct uaccess_pin *pin);

/*
 * Checks that a user range is mapped with the requested protection.
 */
int
user_range_check(
	uintptr_t address,
	size_t size,
	uint32_t prot)
{
	struct vmspace *vm;
	int error;

	/* Asks the current vmspace about the range. */
	vm = current_vmspace();

	/* Reports why the check failed. */
	error = vmspace_check(vm, address, size, prot);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Adds an offset to a user address, refusing wraparound.
 */
UACCESS_EXT int
user_address_add(
	uintptr_t address,
	size_t delta,
	uintptr_t *result)
{
	/* Rejects a missing result or a sum that wraps. */
	if (result == NULL || delta > UINTPTR_MAX - address)
		return EOVERFLOW;

	*result = address + delta;

	/* Reports the sum. */
	return 0;
}

/*
 * Adds two sizes, refusing wraparound.
 */
UACCESS_EXT int
size_add_checked(
	size_t left,
	size_t right,
	size_t *result)
{
	/* Rejects a missing result or a sum that wraps. */
	if (result == NULL || right > SIZE_MAX - left)
		return EOVERFLOW;

	*result = left + right;

	/* Reports the sum. */
	return 0;
}

/*
 * Adds a size to a file offset, refusing a negative or overflowing result.
 */
UACCESS_EXT int
off_add_size(
	off_t offset,
	size_t delta,
	off_t *result)
{
	uint64_t maximum;

	/* Takes the largest offset the off_t width can represent. */
	if (sizeof(off_t) == sizeof(int64_t))
		maximum = (uint64_t)INT64_MAX;
	else
		maximum = (uint64_t)INT32_MAX;

	/* Rejects a missing result, a negative offset, or an overflowing sum. */
	if (result == NULL ||
	    offset < 0 ||
	    (uint64_t)offset > maximum ||
	    (uint64_t)delta > maximum - (uint64_t)offset)
		return EOVERFLOW;

	*result = offset + (off_t)delta;

	/* Reports the sum. */
	return 0;
}

/*
 * Pins the pages behind a user range of a vmspace.
 *
 * The pin holds its own page references, so the vmspace reference taken
 * for the lookup is dropped before returning.  An empty range pins nothing
 * and leaves the pin inactive.  A range of more than two pages keeps its
 * records in the caller's room when it gave some (capacity records), and
 * takes none from the heap.
 */
static UACCESS_EXT int
pin_range(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct vmspace_pinned_page *records,
	size_t capacity,
	struct uaccess_pin *pin)
{
	struct vmspace_pinned_page *pages;
	uintptr_t first;
	uintptr_t last;
	size_t page_count;
	int error;

	/* Rejects a missing pin. */
	if (pin == NULL)
		return EINVAL;

	/* An empty range needs no pages. */
	kern_memset(pin, 0, sizeof(*pin));
	if (size == 0)
		return 0;

	/* Holds the vmspace while its pages are looked up. */
	if (!vmspace_tryref(vm))
		return EFAULT;
	if (!vmspace_user_range_valid(address, size)) {
		vmspace_put(vm);
		return EFAULT;
	}

	/* Allocates one record per page of the range. */
	first = address & ~(uintptr_t)(PAGE_SIZE - 1U);
	last = (address + size - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);
	page_count = (size_t)((last - first) / PAGE_SIZE) + 1U;
	if (page_count > SIZE_MAX / sizeof(*pages)) {
		vmspace_put(vm);
		return ENOMEM;
	}

	/*
	 * A small range keeps its records inside the pin; a larger one takes
	 * the caller's room, or allocates them.
	 */
	if (page_count <= UACCESS_PIN_INLINE_PAGES) {
		pages = (struct vmspace_pinned_page *)pin->inline_pages;
		kern_memset(pages, 0, page_count * sizeof(*pages));
	} else if (records != NULL) {
		if (page_count > capacity) {
			vmspace_put(vm);
			return ENOMEM;
		}
		pages = records;
		kern_memset(pages, 0, page_count * sizeof(*pages));
		pin->borrowed = 1;
	} else {
		pages = kern_calloc(page_count, sizeof(*pages));
		if (pages == NULL) {
			vmspace_put(vm);
			return ENOMEM;
		}
	}

	/* Pins the pages; the pin then owns them independently of the vmspace. */
	error = vmspace_pin_user_pages(vm, address, size, prot, pages, page_count);
	vmspace_put(vm);
	if (error != 0) {
		/* Frees the records only when they were allocated. */
		if (pages != (struct vmspace_pinned_page *)pin->inline_pages && !pin->borrowed)
			kern_free(pages);
		pin->borrowed = 0;

		if (error == ENOMEM)
			return ENOMEM;
		return EFAULT;
	}

	/* Records the pinned range. */
	pin->address = address;
	pin->size = size;
	pin->prot = prot;
	pin->first_offset = address - first;
	pin->page_count = page_count;
	pin->pages = pages;
	pin->active = 1;

	/* Reports the active pin. */
	return 0;
}

/*
 * Pins the pages behind a user range of a vmspace, allocating the records
 * of a range of more than two pages.
 */
UACCESS_EXT int
uaccess_pin_vmspace(
	struct vmspace *vm,
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct uaccess_pin *pin)
{
	int error;

	/* Reports why the pin failed. */
	error = pin_range(vm, address, size, prot, NULL, 0, pin);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Pins the pages behind a user range of the current vmspace in records the
 * caller holds, which take capacity pages.  The records stay the caller's
 * own until uaccess_unpin().
 */
UACCESS_EXT int
uaccess_pin_records(
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct vmspace_pinned_page *records,
	size_t capacity,
	struct uaccess_pin *pin)
{
	int error;

	/* Reports why the pin failed. */
	error = pin_range(current_vmspace(), address, size, prot, records, capacity, pin);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Pins the pages behind a user range of the current vmspace.
 */
UACCESS_EXT int
uaccess_pin(
	uintptr_t address,
	size_t size,
	uint32_t prot,
	struct uaccess_pin *pin)
{
	struct vmspace *vm;
	int error;

	/* Pins the range in the current vmspace. */
	vm = current_vmspace();

	/* Reports why the pin failed. */
	error = uaccess_pin_vmspace(vm, address, size, prot, pin);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases a pin and its pages.
 */
UACCESS_EXT void
uaccess_unpin(
	struct uaccess_pin *pin)
{
	/* Ignores a missing or inactive pin. */
	if (pin == NULL || !pin->active)
		return;

	/* Releases the pages and clears the pin. */
	vmspace_unpin_user_pages(pin->pages, pin->page_count);

	/* Frees the records only when they were allocated. */
	if (pin->pages != (struct vmspace_pinned_page *)pin->inline_pages && !pin->borrowed)
		kern_free(pin->pages);

	kern_memset(pin, 0, sizeof(*pin));
}

/*
 * Copies bytes from a pinned user range into kernel memory.
 *
 * Each page is read through its pinned backing: a private page directly,
 * an object page through the object's pin reader.
 */
UACCESS_EXT int
copyin_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	void *destination,
	size_t size)
{
	const struct vmspace_pinned_page *page;
	uint8_t *bytes;
	size_t position;
	size_t page_offset;
	size_t chunk;
	int error;

	bytes = destination;

	/* An empty copy succeeds; a missing destination does not. */
	if (size == 0)
		return 0;
	if (destination == NULL)
		return EINVAL;

	/* Locates the range within the pin. */
	error = pinned_range(pin, offset, size, HAL_SPACE_READ, &position);
	if (error != 0)
		return error;

	/* Copies one page at a time. */
	while (size != 0) {
		page = &pin->pages[position / PAGE_SIZE];
		page_offset = position & (PAGE_SIZE - 1U);
		chunk = PAGE_SIZE - page_offset;
		if (chunk > size)
			chunk = size;

		/* Reads through the backing that pinned the page. */
		if (page->kind == VMSPACE_PINNED_PRIVATE) {
			kern_memcpy_ram(bytes, (const uint8_t *)hal_pmem_to_kernel(page->memory.paddr) +
			    page_offset, chunk);
			error = 0;
		} else if (page->kind == VMSPACE_PINNED_DEVICE) {
			/* The device pin retains the original ordered kernel alias through this copy. */
			error = vm_device_read(
				page->owner.device,
				page->device_offset + page_offset,
				bytes,
				chunk);
		} else if (page->kind == VMSPACE_PINNED_OBJECT) {
			error = vm_object_page_pin_read(page->owner.object_page,
			    page_offset, bytes, chunk);
		} else {
			error = EFAULT;
		}

		if (error != 0)
			return error;

		bytes += chunk;
		position += chunk;
		size -= chunk;
	}

	/* Reports the completed copy. */
	return 0;
}

/*
 * Copies bytes from kernel memory into a pinned user range.
 *
 * Each page is written through its pinned backing: a private page directly
 * and then marked dirty, an object page through the object's pin writer.
 */
UACCESS_EXT int
copyout_pinned(
	const struct uaccess_pin *pin,
	size_t offset,
	const void *source,
	size_t size)
{
	const struct vmspace_pinned_page *page;
	const uint8_t *bytes;
	size_t position;
	size_t page_offset;
	size_t chunk;
	int error;

	bytes = source;

	/* An empty copy succeeds; a missing source does not. */
	if (size == 0)
		return 0;
	if (source == NULL)
		return EINVAL;

	/* Locates the range within the pin. */
	error = pinned_range(pin, offset, size, HAL_SPACE_WRITE, &position);
	if (error != 0)
		return error;

	/* Copies one page at a time. */
	while (size != 0) {
		page = &pin->pages[position / PAGE_SIZE];
		page_offset = position & (PAGE_SIZE - 1U);
		chunk = PAGE_SIZE - page_offset;
		if (chunk > size)
			chunk = size;

		/* Writes through the backing that pinned the page. */
		if (page->kind == VMSPACE_PINNED_PRIVATE) {
			kern_memcpy_ram((uint8_t *)hal_pmem_to_kernel(page->memory.paddr) + page_offset,
			    bytes, chunk);

			/*
			 * The backing pin excludes reclaim I/O and fork sharing
			 * from the memcpy through dirty publication.  Unmap may
			 * remove metadata but cannot release this saved frame or
			 * its backing reference.
			 */
			vm_private_page_mark_dirty(page->owner.private_page);
			error = 0;
		} else if (page->kind == VMSPACE_PINNED_DEVICE) {
			/* The retained device alias preserves cache policy and original write authority. */
			error = vm_device_write(
				page->owner.device,
				page->device_offset + page_offset,
				bytes,
				chunk);
		} else if (page->kind == VMSPACE_PINNED_OBJECT) {
			error = vm_object_page_pin_write(page->owner.object_page,
			    page_offset, bytes, chunk);
		} else {
			error = EFAULT;
		}

		if (error != 0)
			return error;

		bytes += chunk;
		position += chunk;
		size -= chunk;
	}

	/* Reports the completed copy. */
	return 0;
}

/*
 * Copies bytes from user memory into kernel memory.
 *
 * An unreadable source range fails with EFAULT before any page of it is
 * faulted in: the copy checks the range under the same hold of the VM
 * locks that pins its pages.
 */
int
copyin(
	uintptr_t source,
	void *destination,
	size_t size)
{
	struct vmspace *vm;
	int error;

	/* An empty copy succeeds without a check. */
	if (size == 0)
		return 0;

	/* Rejects a missing destination. */
	if (destination == NULL)
		return EFAULT;

	/* Copies through the current vmspace, which checks the source range first. */
	vm = current_vmspace();
	error = vmspace_copy_from(vm, destination, source, size);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies bytes from kernel memory into user memory.
 *
 * An unwritable destination range fails with EFAULT before any page of it
 * is faulted in or written: the copy checks the range under the same hold
 * of the VM locks that pins its pages, and writes only once every page is
 * pinned.
 */
int
copyout(
	const void *source,
	uintptr_t destination,
	size_t size)
{
	struct vmspace *vm;
	int error;

	/* An empty copy succeeds without a check. */
	if (size == 0)
		return 0;

	/* Rejects a missing source. */
	if (source == NULL)
		return EFAULT;

	/* Copies through the current vmspace, which checks the destination range first. */
	vm = current_vmspace();
	error = vmspace_copy_to(vm, destination, source, size);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies a terminated string from user memory.
 *
 * The string is read one page at a time so that a terminator before an
 * unmapped page succeeds.  Without a terminator within capacity the buffer
 * is terminated anyway and ENAMETOOLONG reported.
 */
int
copyinstr(
	uintptr_t source,
	char *destination,
	size_t capacity,
	size_t *length)
{
	struct vmspace *vm;
	uintptr_t address;
	size_t used;
	size_t chunk;
	size_t terminated;
	int error;

	used = 0;

	/* Rejects a missing or empty buffer. */
	if (destination == NULL || capacity == 0)
		return EINVAL;

	/* Copies through the current vmspace. */
	vm = current_vmspace();
	if (vm == NULL)
		return EFAULT;

	/* Copies up to the terminator or the end of each page. */
	while (used < capacity) {
		error = user_address_add(source, used, &address);
		if (error != 0)
			return error;
		chunk = KERN_PAGE_SIZE -
		    (size_t)(address & (KERN_PAGE_SIZE - 1U));
		if (chunk > capacity - used)
			chunk = capacity - used;
		error = vmspace_copy_string_from(vm, destination + used, address,
		    chunk, &terminated);
		if (error != 0)
			return error;

		/* Reports the length including the terminator once found. */
		if (terminated != 0) {
			if (length != NULL)
				*length = used + terminated;
			return 0;
		}

		used += chunk;
	}

	/* Terminates the truncated string. */
	destination[capacity - 1U] = '\0';

	/* Reports an overlong string. */
	return ENAMETOOLONG;
}

/* Finds the vmspace of the current process, or none. */
static struct vmspace *
current_vmspace(
	void)
{
	/* There is no vmspace without a current thread and process. */
	if (curthread == NULL)
		return NULL;
	if (curthread->proc == NULL)
		return NULL;

	/* Reports the process vmspace. */
	return curthread->proc->vmspace;
}

/* Locates a range within an active pin and checks its protection. */
static UACCESS_EXT int
pinned_range(
	const struct uaccess_pin *pin,
	size_t offset,
	size_t size,
	uint32_t prot,
	size_t *position)
{
	/* Rejects an inactive pin, a weaker protection, or a range outside it. */
	if (pin == NULL ||
	    position == NULL ||
	    !pin->active ||
	    pin->pages == NULL ||
	    (pin->prot & prot) != prot ||
	    offset > pin->size ||
	    size > pin->size - offset ||
	    offset > SIZE_MAX - pin->first_offset)
		return EFAULT;

	*position = pin->first_offset + offset;

	/* Reports the position within the pinned pages. */
	return 0;
}
