/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Uncached views of RAM for devices that do not snoop the CPU caches.
 *
 * Built only for architectures whose HAL provides hal_pmem_map_uncached();
 * the DMA layer refers to these calls weakly.
 */

#include "kern/hal-window.h"
#include <hal/hal.h>
#include <kern/pmem.h>
#include <uapi/errno.h>

static int uncached_error(int status);

/*
 * Maps a physical run a second time, without caching.
 */
int
kern_pmem_map_uncached(
	const struct kern_pmem *run,
	void **mapped)
{
	struct kern_hal_window_ticket ticket;
	int status;
	int error;

	/* Refuses a missing run or destination. */
	if (run == NULL || mapped == NULL)
		return EINVAL;

	/* Counts the tables the view may need and claims the memory for them. */
	error = kern_hal_window_begin(KERN_HAL_WINDOW_UNCACHED, 0ULL,
	    (uint64_t)run->size, &ticket);
	if (error != 0)
		return error;

	/* Asks the HAL for the view. */
	status = hal_pmem_map_uncached(run->paddr, run->size, mapped);

	/* Ends the claim, with the address the view was given when it was. */
	if (status == HAL_OK)
		kern_hal_window_end(&ticket, status, (uint64_t)(uintptr_t)*mapped);
	else
		kern_hal_window_end(&ticket, status, 0ULL);

	/* Reports why the view could not be made. */
	if (status != HAL_OK)
		return uncached_error(status);

	/* Succeeded: the run is reachable uncached at mapped. */
	return 0;
}

/*
 * Removes an uncached view.
 */
int
kern_pmem_unmap_uncached(
	void *mapped,
	size_t size)
{
	int status;

	/* Asks the HAL to remove the view. */
	status = hal_pmem_unmap_uncached(mapped, size);

	/* Tells the books the view is gone; its tables stay. */
	kern_hal_window_unmapped(KERN_HAL_WINDOW_UNCACHED, (uint64_t)(uintptr_t)mapped, status);

	/* Reports why the view could not be removed. */
	if (status != HAL_OK)
		return uncached_error(status);

	/* Succeeded: the run is reachable through the direct map only. */
	return 0;
}

/* Reports an errno for one HAL status. */
static int
uncached_error(
	int status)
{
	/* Maps the statuses the uncached calls report. */
	switch (status) {
	case HAL_ERR_INVALID:
		return EINVAL;
	case HAL_ERR_NOMEM:
		return ENOMEM;
	case HAL_ERR_UNSUPPORTED:
		return ENOTSUP;
	default:
		return EIO;
	}
}
