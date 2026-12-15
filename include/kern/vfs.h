/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * VFS
 */

#ifndef KERN_KERN_VFS_H
#define KERN_KERN_VFS_H

#include <stdint.h>
#include "kern/boot.h"
#ifndef KERN_HEADER_DRIVER_ONLY
#include "kern/namei.h"
#endif

struct root_image_info;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
extern struct cwdinfo kern_cwdinfo;
int kern_vfs_root_image_info(struct root_image_info *result);
#endif

/*
 * Reports whether the root file system is mounted and live.
 *
 * Output: 1 when it is, 0 when it is not (yet).  No argument.
 *
 * Precondition: any context that may take the namespace lock, which is every
 * context but an interrupt handler.
 *
 * Errors: none.  The answer can be out of date as soon as it is given.
 */
int
kern_root_mounted(void);

/*
 * Waits until the root file system is mounted, or a deadline passes.
 *
 * Input: deadline is a time in clock ticks, the same unit as clock_ticks().
 * 0, or any time that has already passed, means the wait is already over:
 * the root is looked at once and nothing more.  It never means no deadline.
 *
 * Output: 0 when the root is mounted, with any deadline.  ETIMEDOUT when the
 * deadline comes first.  While it waits it looks again every 10 ms and never
 * sleeps past the deadline.
 *
 * Precondition: a context that may sleep, and not one that holds a spinlock.
 * In the idle thread, or before there is a thread, it does not sleep: it
 * looks once and gives ETIMEDOUT when the root is not there.
 *
 * Errors: ETIMEDOUT only.
 */
int
kern_root_wait(
	uint64_t deadline);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
int
kern_vfs_init(
	const struct kern_boot_handoff *handoff,
	const struct kern_boot_device *devices,
	unsigned device_count);
#endif

#endif
