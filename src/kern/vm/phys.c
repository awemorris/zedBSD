/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floors of physical memory.
 */

#include "kern/vm-phys.h"
#include "kern/atomic.h"
#include "vm-commit-logic.h"
#include <hal/hal.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The reserve the kernel has always kept, in pages, once it has been
 * worked out (0 until then), and the frame floor the commit books publish
 * (0 until they start).
 *
 * The first depends on the managed memory only, which does not change, so
 * it is worked out when it is first needed.  The floor is a separate
 * variable so that the answer is the same whenever the books start: nothing
 * holds on to an earlier answer.
 */
static atomic_uint_t free_min_old_pages;
static atomic_uint_t floor_frame_pages;

/*
 * Reports the reserve of free pages a user frame may not take.
 */
size_t
vm_free_min_pages(
	void)
{
	struct hal_memstat stats;
	size_t minimum;
	size_t floor;

	/* Works the old reserve out when it is first needed. */
	minimum = atomic_load_acquire(&free_min_old_pages);
	if (minimum == 0) {
		/* Takes a share of managed memory, with a floor for a small machine. */
		hal_get_memstat(&stats);
		minimum = (size_t)vm_free_min_old(
		    (uint64_t)stats.physical_total / VM_COMMIT_PAGE_SIZE);
		atomic_store_release(&free_min_old_pages, (unsigned)minimum);
	}

	/* Reports the larger of the old reserve and the published floor. */
	floor = atomic_load_acquire(&floor_frame_pages);
	return floor > minimum ? floor : minimum;
}

/*
 * Publishes the frame floor.
 */
void
vm_phys_floor_frame_set(
	size_t pages)
{
	atomic_store_release(&floor_frame_pages, (unsigned)pages);
}
