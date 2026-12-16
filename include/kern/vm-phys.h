/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floors of physical memory (kernel's own header)
 *
 * A user frame may be taken only while the free memory stays at or above
 * the frame floor, so that the page tables and records the same fault
 * needs next can still be allocated.
 */

#ifndef KERN_KERN_VM_PHYS_H
#define KERN_KERN_VM_PHYS_H

#include <stddef.h>

/*
 * Reports the free pages a user frame may not take.
 *
 * It is the larger of the reserve the kernel has always kept (a share of
 * the physical memory, at least 1 MiB) and the frame floor the commit
 * books publish when they start.  Until they do, it is the first alone.
 */
size_t
vm_free_min_pages(void);

/*
 * Publishes the frame floor, in pages.  Only the commit books call it, once
 * when they start; 0 withdraws it.
 */
void
vm_phys_floor_frame_set(
	size_t pages);

#endif
