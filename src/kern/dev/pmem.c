/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Physical memory and device mappings for drivers.
 *
 * Each call forwards to the HAL. RAM is reached through the direct map, so
 * kern_pmem_to_kernel() is a pure address translation; device memory is not
 * direct-mapped and needs kern_device_map().
 */

#include <uapi/errno.h>
#include <hal/hal.h>

#include "kern/clock.h"
#include "kern/hal-window.h"
#include "kern/klog.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/platform.h"
#include "kern/pmem.h"
#include "kern/vm-phys.h"
#include "kern/vm-reclaim.h"
#include "kern/waitq.h"

/* The longest name of one boot framebuffer value, terminator included. */
#define BOOT_FRAMEBUFFER_NAME_MAX	64U

/* The part of kern_device_map()'s attributes that names the cache policy. */
#define DEVICE_CACHE_POLICY_MASK	0xffU

/* How far apart two lines about a run that could not be had are, in milliseconds. */
#define PMEM_REFUSAL_LOG_GAP_MS		10000U

static int boot_framebuffer_value(const char *prefix, const char *value_name, uint64_t *value);
static int pmem_release(struct kern_pmem *run, int counted);
static size_t pmem_run_pages(size_t size);
static void pmem_report_refusal(size_t size, uint64_t max_address, uint64_t waited_ms);

/*
 * When a run that could not be had was last logged, in clock ticks, zero
 * before the first, and how many were not logged since.  The lock protects
 * both; nothing is taken inside it.
 */
static struct spinlock pmem_refusal_lock = {
	{ 0 }, LOCK_RANK_RANDOM, "pmem refusal", 0, 0
};
static uint64_t pmem_refusal_logged;
static uint32_t pmem_refusal_unlogged;

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * The runs kern_pmem_alloc*() handed out and kern_pmem_free() has not yet
 * taken back, by (physical address, size).  A debug build keeps it so that
 * kern_pmem_free() can stop on a run that came from another allocator.
 *
 * pmem_verify_lock protects the table.  A slot with size 0 is empty and one
 * with PMEM_VERIFY_DELETED is a deleted run, which a probe passes over.  A
 * table that fills up drops the runs it cannot record; from then on a run
 * missing from it is not an error.
 */
#define PMEM_VERIFY_SLOTS	16384U
#define PMEM_VERIFY_DELETED	((size_t)-1)

struct pmem_verify_slot {
	kern_physaddr_t paddr;
	size_t size;
};

static struct spinlock pmem_verify_lock = {
	{ 0 }, LOCK_RANK_RANDOM, "pmem verify", 0, 0
};
static struct pmem_verify_slot pmem_verify_table[PMEM_VERIFY_SLOTS];
static unsigned pmem_verify_dropped;

static unsigned pmem_verify_start(kern_physaddr_t paddr);
static void pmem_verify_add(const struct kern_pmem *run);
static int pmem_verify_remove(const struct kern_pmem *run);
#endif

/*
 * Logs a run that could not be had, at most one in PMEM_REFUSAL_LOG_GAP_MS.
 *
 * Free memory well above the run's size says that no run of that length was
 * left in one piece, or that the limit of the kernel's own memory was met.
 */
static void
pmem_report_refusal(
	size_t size,
	uint64_t max_address,
	uint64_t waited_ms)
{
	struct hal_memstat memory;
	uint64_t now;
	uint32_t unlogged;
	unsigned long irq;
	int log;

	/* Decides whether this one gets a line, and counts it when it does not. */
	now = clock_ticks();
	unlogged = 0;
	irq = spin_lock_irqsave(&pmem_refusal_lock);

	log = 1;
	if (pmem_refusal_logged != 0 && now - pmem_refusal_logged < kern_ms_to_ticks(PMEM_REFUSAL_LOG_GAP_MS))
		log = 0;
	if (log) {
		unlogged = pmem_refusal_unlogged;
		pmem_refusal_unlogged = 0;
		pmem_refusal_logged = now;
	} else {
		pmem_refusal_unlogged++;
	}

	spin_unlock_irqrestore(&pmem_refusal_lock, irq);

	/* A line too soon after the last one is left out. */
	if (!log)
		return;

	/* Names the run, the wait and the free memory. */
	hal_get_memstat(&memory);
	kern_logf("pmem: no run of %llu KiB up to address 0x%llx after %llu ms, %llu KiB free (%u not logged)\n",
		  (unsigned long long)(size / 1024U),
		  (unsigned long long)max_address,
		  (unsigned long long)waited_ms,
		  (unsigned long long)(memory.physical_free / 1024U),
		  (unsigned)unlogged);
}

/*
 * Reports an errno for one HAL status.
 */
static int
pmem_error(
	int status)
{
	/* Maps the statuses the memory paths can report. */
	switch (status) {
	case HAL_OK:
		return 0;
	case HAL_ERR_INVALID:
		return EINVAL;
	case HAL_ERR_NOMEM:
		return ENOMEM;
	case HAL_ERR_BUSY:
		return EBUSY;
	case HAL_ERR_UNSUPPORTED:
		return ENOTSUP;
	default:
		return EIO;
	}
}

/*
 * Allocates one physical RAM run.
 */
int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	size_t pages;
	int status;

	/* Requires a destination for the run. */
	if (run == NULL)
		return EINVAL;

	/* Counts the pages as pinned kernel memory and claims them above the floor of the kernel. */
	pages = pmem_run_pages(size);
	if (vm_phys_kernel_take(pages) != 0)
		return ENOMEM;

	/* Records the requested size so the release can repeat it. */
	status = hal_pmem_alloc(size, alignment, &run->paddr);
	if (status != HAL_OK) {
		vm_phys_kernel_cancel(pages);
		return pmem_error(status);
	}
	vm_phys_kernel_settle(pages);
	run->size = size;
#ifdef CONFIG_VM_COMMIT_VERIFY
	pmem_verify_add(run);
#endif
	return 0;
}

/*
 * Allocates one physical RAM run a device can reach.
 *
 * max_address is the highest physical address the device can address, and
 * boundary, when not zero, is a power-of-two block the run must not cross.
 */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	size_t pages;
	int status;

	/* Requires a destination for the run. */
	if (run == NULL)
		return EINVAL;

	/* Counts the pages as pinned kernel memory and claims them above the floor of the kernel. */
	pages = pmem_run_pages(size);
	if (vm_phys_kernel_take(pages) != 0)
		return ENOMEM;

	/* Searches only the range the device can reach. */
	status = hal_pmem_alloc_limited(size, alignment,
					(hal_physaddr_t)max_address, boundary,
					&run->paddr);
	if (status != HAL_OK) {
		vm_phys_kernel_cancel(pages);
		return pmem_error(status);
	}
	vm_phys_kernel_settle(pages);
	run->size = size;
#ifdef CONFIG_VM_COMMIT_VERIFY
	pmem_verify_add(run);
#endif
	return 0;
}

/*
 * Allocates one physical RAM run a device can reach, waiting for memory.
 *
 * The run is asked for again after each wait, until it is there, wait_ms
 * milliseconds have passed or the wait is refused or cut by a signal
 * (EINTR).  The waits are those of a page fault: the page-out worker, a
 * caller inside the VM's metadata lock or inside a fault, and a thread being
 * killed are refused one at once, so that none of them waits for memory that
 * only it can free.  With a wait_ms of 0 nothing sleeps.
 */
int
kern_pmem_alloc_limited_wait(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	uint32_t wait_ms,
	struct kern_pmem *run)
{
	uint64_t begun;
	uint64_t waited;
	uint64_t retry;
	int error;
	int refused;

	/* Tries until the run is there or no further wait is allowed. */
	begun = clock_ticks();
	retry = 0;
	for (;;) {
		/* Asks for the run; only a shortage of memory is worth a wait. */
		error = kern_pmem_alloc_limited(size, alignment, max_address, boundary, run);
		if (error != ENOMEM)
			return error;

		/* Gives up after the caller's time. */
		waited = clock_ticks() - begun;
		if (waited >= kern_ms_to_ticks(wait_ms))
			break;

		/* Lets memory be freed, briefly, or stops where the thread may not wait. */
		refused = vm_reclaim_wait_retry(&retry, VM_STALL_RETRY_MEMORY, WAITQ_INTERRUPTIBLE);
		if (refused == EINTR)
			return EINTR;
		if (refused != 0)
			break;
	}

	/* Says what could not be had: the callers report only that memory ran out. */
	waited = clock_ticks() - begun;
	pmem_report_refusal(size, max_address, kern_ticks_to_ms(waited));
	return ENOMEM;
}

/*
 * Releases one physical RAM run.
 *
 * The run is one kern_pmem_alloc*() took.  A frame from another allocator
 * goes back through kern_pmem_free_uncharged().
 */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	/* Ignores an empty run so a failed allocation is safe to release. */
	if (run == NULL)
		return EINVAL;
	if (run->size == 0)
		return 0;

#ifdef CONFIG_VM_COMMIT_VERIFY
	/* A debug build stops on a run this allocator did not hand out. */
	if (!pmem_verify_remove(run)) {
		kern_logf("kern_pmem_free: run %lx size %lx is not a kern_pmem_alloc run, caller %p\n",
			  (unsigned long)run->paddr, (unsigned long)run->size,
			  __builtin_return_address(0));
		HAL_FATAL("kern_pmem_free of a run kern_pmem_alloc did not take");
	}
#endif

	/* Releases the run, and takes its pages out of the books. */
	return pmem_release(run, 1);
}

/*
 * Releases one physical RAM run another allocator took.
 *
 * The frame of the VM's private allocator goes back here.  The run is not
 * one of kern_pmem_alloc*()'s, so nothing it accounts is given back.
 */
int
kern_pmem_free_uncharged(
	struct kern_pmem *run)
{
	/* Ignores an empty run so a failed allocation is safe to release. */
	if (run == NULL)
		return EINVAL;
	if (run->size == 0)
		return 0;

	/* Releases the run; its pages are not in the books. */
	return pmem_release(run, 0);
}

/*
 * Gives one run back to the HAL and empties the caller's record.
 *
 * counted says whether the run's pages are in the books as pinned kernel
 * memory, which they leave when the run goes back.
 */
static int
pmem_release(
	struct kern_pmem *run,
	int counted)
{
	size_t pages;
	int status;

	/* Counts the pages before the record is emptied. */
	pages = pmem_run_pages(run->size);

	/* Releases the run and empties the caller's record. */
	status = hal_pmem_free(&run->paddr, run->size);
	if (status != HAL_OK)
		return pmem_error(status);
	run->size = 0;

	/* Takes the pages out of the books, and notes them freed. */
	if (counted)
		vm_phys_kernel_freed(pages);
	else
		vm_phys_freed(pages);
	return 0;
}

/*
 * Gives the pages a run of a size takes.
 */
static size_t
pmem_run_pages(
	size_t size)
{
	size_t pages;

	/* Rounds the size up to whole pages. */
	pages = size / KERN_PAGE_SIZE;
	if ((size % KERN_PAGE_SIZE) != 0)
		pages++;

	/* Reports the pages. */
	return pages;
}

/*
 * Translates a physical RAM address to its kernel address.
 */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	/* RAM is direct-mapped; device memory has no kernel alias. */
	return hal_pmem_to_kernel(address);
}

/*
 * Maps one device range into kernel space.
 */
int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	struct kern_hal_window_ticket ticket;
	uint64_t length;
	uint64_t offset;
	uint32_t flags;
	int status;
	int error;

	/* Refuses attribute bits the kernel does not define. */
	if ((attributes & ~(DEVICE_CACHE_POLICY_MASK | KERN_DEVICE_READONLY)) != 0)
		return EINVAL;

	/* A read-only view is never writable; every other view is both. */
	flags = HAL_SPACE_READ;
	if ((attributes & KERN_DEVICE_READONLY) == 0)
		flags |= HAL_SPACE_WRITE;

	/* Translates the one cache policy the caller named. */
	switch (attributes & DEVICE_CACHE_POLICY_MASK) {
	case KERN_DEVICE_UNCACHED:
		flags |= HAL_SPACE_NOCACHE;
		break;
	case KERN_DEVICE_WRITETHROUGH:
		flags |= HAL_SPACE_WRITETHRU;
		break;
	case KERN_DEVICE_WRITECOMBINE:
		flags |= HAL_SPACE_WC;
		break;
	default:
		return EINVAL;
	}

	/*
	 * Works out the length of the view the HAL maps: the pages the range
	 * touches, the partial page at each end included.  A range too long to
	 * count is told as the longest one, which the HAL refuses.
	 */
	offset = address & (KERN_PAGE_SIZE - 1U);
	if ((uint64_t)size > UINT64_MAX - offset - (KERN_PAGE_SIZE - 1U))
		length = UINT64_MAX;
	else
		length = ((uint64_t)size + offset + (KERN_PAGE_SIZE - 1U)) &
		    ~(uint64_t)(KERN_PAGE_SIZE - 1U);

	/*
	 * Counts the tables the view may need and claims the memory for them.
	 * The view is counted from the page the range starts in: the length
	 * above reaches from that page, not from the address.
	 */
	error = kern_hal_window_begin(KERN_HAL_WINDOW_DEVICE,
	    KERN_HAL_WINDOW_DEVICE_ADDRESS(address - offset), length, &ticket);
	if (error != 0)
		return error;

	/* Maps the range; the platform refuses a policy it cannot provide. */
	status = hal_space_map_device((hal_physaddr_t)address, size, flags,
				      mapped);

	/* Ends the claim, with the address the view was given when it was. */
	if (status == HAL_OK)
		kern_hal_window_end(&ticket, status, (uint64_t)(uintptr_t)*mapped);
	else
		kern_hal_window_end(&ticket, status, 0ULL);

	/* Reports why the view could not be made. */
	if (status != HAL_OK)
		return pmem_error(status);

	/* Succeeded: the caller owns the view until kern_device_unmap(). */
	return 0;
}

/*
 * Removes one device mapping.
 */
int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	int status;

	/* Releases the kernel window the mapping occupied. */
	status = hal_space_unmap_device(mapped, size);

	/* Gives back the record the books kept of the view; its tables stay. */
	kern_hal_window_unmapped(KERN_HAL_WINDOW_DEVICE, (uint64_t)(uintptr_t)mapped, status);

	/* Reports what the HAL reported. */
	return pmem_error(status);
}

/*
 * Maps one firmware range at the kernel address the firmware was told.
 */
int
kern_firmware_map(
	uint64_t address,
	void *mapped,
	size_t size,
	unsigned protection,
	unsigned attributes)
{
	struct kern_hal_window_ticket ticket;
	uint32_t flags;
	int status;
	int error;

	/* Translates the access rights the firmware's range needs. */
	flags = 0;
	if ((protection & KERN_PROT_READ) != 0)
		flags |= HAL_SPACE_READ;
	if ((protection & KERN_PROT_WRITE) != 0)
		flags |= HAL_SPACE_WRITE;
	if ((protection & KERN_PROT_EXEC) != 0)
		flags |= HAL_SPACE_EXEC;

	/* Refuses an unknown cache attribute. */
	if (attributes != KERN_FIRMWARE_CACHED && attributes != KERN_FIRMWARE_UNCACHED)
		return EINVAL;

	/* Keeps the firmware's device ranges, such as its flash, out of the caches. */
	if (attributes == KERN_FIRMWARE_UNCACHED)
		flags |= HAL_SPACE_NOCACHE;

	/* Counts the tables the range may need and claims the memory for them. */
	error = kern_hal_window_begin(KERN_HAL_WINDOW_FIRMWARE,
	    (uint64_t)(uintptr_t)mapped, (uint64_t)size, &ticket);
	if (error != 0)
		return error;

	/* Maps the range into the system space at the named address. */
	status = hal_space_map(HAL_SPACE_SYS, mapped, (hal_physaddr_t)address, size, flags);

	/* Ends the claim; the view is at the address it was asked for. */
	kern_hal_window_end(&ticket, status, (uint64_t)(uintptr_t)mapped);

	/* Reports why the range could not be mapped. */
	if (status != HAL_OK)
		return pmem_error(status);

	/* Succeeded: the range stays mapped for the kernel's life. */
	return 0;
}

/*
 * Reports the page size of one translation level.
 */
size_t
kern_page_size(
	int level)
{
	/* Level 1 is the smallest page the architecture supports. */
	return hal_space_get_page_size(level);
}

/*
 * Reports physical memory accounting.
 */
void
kern_memstat(
	struct kern_memstat *statistics)
{
	struct hal_memstat platform;

	/* Ignores an absent destination. */
	if (statistics == NULL)
		return;

	/* Copies the subset the kernel states portably. */
	hal_get_memstat(&platform);
	statistics->physical_total = platform.physical_total;
	statistics->physical_reserved = platform.physical_reserved;
	statistics->physical_allocated = platform.physical_allocated;
	statistics->physical_free = platform.physical_free;
	statistics->task_stack_bytes = platform.task_stack_bytes;
	statistics->task_count = platform.task_count;
	statistics->space_count = platform.space_count;
	statistics->page_table_count = platform.page_table_count;
}

/*
 * Looks up one boot handoff object by name.
 */
void *
kern_boot_handoff(
	const char *name)
{
	/* The platform keeps ownership of the object. */
	return hal_get_arch_handoff(name);
}

/*
 * Reads the boot framebuffer the platform hands over under a name prefix.
 *
 * The platform names each value <prefix>.phys, .size, .width, .height,
 * .pitch and .format; all of them are there or none is.
 */
int
kern_boot_framebuffer(
	const char *prefix,
	struct kern_boot_framebuffer *framebuffer)
{
	uint64_t physical_base;
	uint64_t size;
	uint64_t width;
	uint64_t height;
	uint64_t pitch;
	uint64_t format;
	int error;

	/* Refuses a missing prefix or destination. */
	if (prefix == NULL || framebuffer == NULL)
		return EINVAL;

	/* Starts from no framebuffer, which is what a failure leaves. */
	framebuffer->physical_base = 0;
	framebuffer->size = 0;
	framebuffer->width = 0;
	framebuffer->height = 0;
	framebuffer->pitch = 0;
	framebuffer->format = 0;

	/* Finds the framebuffer's physical base; without it there is no screen. */
	error = boot_framebuffer_value(prefix, "phys", &physical_base);
	if (error != 0)
		return error;

	/* Reads the size of the framebuffer's window. */
	error = boot_framebuffer_value(prefix, "size", &size);
	if (error != 0)
		return error;

	/* Reads the width in pixels. */
	error = boot_framebuffer_value(prefix, "width", &width);
	if (error != 0)
		return error;

	/* Reads the height in pixels. */
	error = boot_framebuffer_value(prefix, "height", &height);
	if (error != 0)
		return error;

	/* Reads the distance from one row to the next. */
	error = boot_framebuffer_value(prefix, "pitch", &pitch);
	if (error != 0)
		return error;

	/* Reads the pixel format. */
	error = boot_framebuffer_value(prefix, "format", &format);
	if (error != 0)
		return error;

	/* Refuses a value the kernel's record cannot hold. */
	if (width > UINT32_MAX ||
	    height > UINT32_MAX ||
	    pitch > UINT32_MAX ||
	    format > UINT32_MAX)
		return EINVAL;

	/* Fills the kernel's record. */
	framebuffer->physical_base = physical_base;
	framebuffer->size = size;
	framebuffer->width = (uint32_t)width;
	framebuffer->height = (uint32_t)height;
	framebuffer->pitch = (uint32_t)pitch;
	framebuffer->format = (uint32_t)format;

	/* Succeeded: the platform handed over a framebuffer. */
	return 0;
}

/*
 * Writes one character to the early console.
 *
 * Before the kernel console exists the platform's own early console
 * shows it; once the kernel console is published the character goes
 * there instead.
 */
void
kern_console_early_putc(
	int character)
{
	/* The platform chooses which console is current; the log does not record it. */
	kern_log_console_putc(character);
}

/*
 * Reads the monotonic counter and its frequency.
 */
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	/* Only differences between samples are meaningful. */
	return hal_rtc_read_counter(counter, frequency_hz);
}

/*
 * Reads one boot framebuffer value by its name, <prefix>.<value_name>.
 */
static int
boot_framebuffer_value(
	const char *prefix,
	const char *value_name,
	uint64_t *value)
{
	char name[BOOT_FRAMEBUFFER_NAME_MAX];
	const uint64_t *object;
	size_t length;
	size_t index;

	/* Copies the prefix, leaving room for the separator. */
	length = 0;
	while (prefix[length] != '\0') {
		/* Refuses a prefix that leaves no room for a value's name. */
		if (length + 2U >= sizeof(name))
			return EINVAL;

		name[length] = prefix[length];
		length++;
	}
	name[length++] = '.';

	/* Appends the value's own name and the terminator. */
	for (index = 0; value_name[index] != '\0'; index++) {
		/* Refuses a name too long for the buffer. */
		if (length + 1U >= sizeof(name))
			return EINVAL;

		name[length++] = value_name[index];
	}
	name[length] = '\0';

	/* Asks the platform for the value; a missing one means no framebuffer. */
	object = hal_get_arch_handoff(name);
	if (object == NULL)
		return ENOENT;

	/* Succeeded: the value the platform keeps under the name. */
	*value = *object;
	return 0;
}

#ifdef CONFIG_VM_COMMIT_VERIFY
/*
 * Starts the probe of one run at the slot its address names.
 */
static unsigned
pmem_verify_start(
	kern_physaddr_t paddr)
{
	/* Spreads the page number over the table. */
	return (unsigned)(((uint64_t)paddr >> 12) * 0x9e3779b97f4a7c15ULL >> 40) &
	    (PMEM_VERIFY_SLOTS - 1U);
}

/*
 * Records a run kern_pmem_alloc*() handed out.
 */
static void
pmem_verify_add(
	const struct kern_pmem *run)
{
	struct pmem_verify_slot *entry;
	unsigned long irq;
	unsigned slot;
	unsigned index;
	unsigned reuse;
	int found;

	/* Looks for the run's own slot, and for the first free one on the way. */
	irq = spin_lock_irqsave(&pmem_verify_lock);
	slot = pmem_verify_start(run->paddr);
	reuse = PMEM_VERIFY_SLOTS;
	found = 0;
	for (index = 0; index < PMEM_VERIFY_SLOTS; index++) {
		entry = &pmem_verify_table[(slot + index) & (PMEM_VERIFY_SLOTS - 1U)];

		/* An empty slot ends the probe; a deleted one may be taken. */
		if (entry->size == 0) {
			if (reuse == PMEM_VERIFY_SLOTS)
				reuse = (slot + index) & (PMEM_VERIFY_SLOTS - 1U);
			break;
		}
		if (entry->size == PMEM_VERIFY_DELETED) {
			if (reuse == PMEM_VERIFY_SLOTS)
				reuse = (slot + index) & (PMEM_VERIFY_SLOTS - 1U);
			continue;
		}

		/* The same address again replaces the older record. */
		if (entry->paddr == run->paddr) {
			entry->size = run->size;
			found = 1;
			break;
		}
	}

	/* Takes the free slot, or drops the run when the table is full. */
	if (!found) {
		if (reuse == PMEM_VERIFY_SLOTS) {
			pmem_verify_dropped++;
		} else {
			pmem_verify_table[reuse].paddr = run->paddr;
			pmem_verify_table[reuse].size = run->size;
		}
	}
	spin_unlock_irqrestore(&pmem_verify_lock, irq);
}

/*
 * Takes a run out of the table.
 *
 * Reports 1 when the run was recorded, or when the table dropped runs and
 * so cannot say; 0 when the run was never handed out.
 */
static int
pmem_verify_remove(
	const struct kern_pmem *run)
{
	struct pmem_verify_slot *entry;
	unsigned long irq;
	unsigned slot;
	unsigned index;
	int result;

	/* Probes for the run until an empty slot. */
	irq = spin_lock_irqsave(&pmem_verify_lock);
	slot = pmem_verify_start(run->paddr);
	result = 0;
	for (index = 0; index < PMEM_VERIFY_SLOTS; index++) {
		entry = &pmem_verify_table[(slot + index) & (PMEM_VERIFY_SLOTS - 1U)];
		if (entry->size == 0)
			break;
		if (entry->size == PMEM_VERIFY_DELETED)
			continue;

		/* The record matches only for the size the run was taken with. */
		if (entry->paddr == run->paddr && entry->size == run->size) {
			entry->size = PMEM_VERIFY_DELETED;
			result = 1;
			break;
		}
	}

	/* A table that dropped runs may have lost this one. */
	if (!result && pmem_verify_dropped != 0)
		result = 1;
	spin_unlock_irqrestore(&pmem_verify_lock, irq);
	return result;
}
#endif
