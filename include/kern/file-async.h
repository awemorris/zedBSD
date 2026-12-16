/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */
#ifndef KERN_KERN_FILE_ASYNC_H
#define KERN_KERN_FILE_ASYNC_H

#include <stdint.h>

struct file;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
void
file_async_init(void);

int
file_async_start(void);

int
file_async_set(
	struct file *file,
	int enable);

int
file_async_set_owner(
	struct file *file,
	int owner,
	uint64_t generation);

void
file_async_forget(
	struct file *file);
#endif

/*
 * Tells the owners of the open files that follow an object that it became
 * ready.  Called after a readiness change with no lock held that ranks above
 * the registry's; cheap while no file has asynchronous notification on.
 */
void
file_async_notify(
	const void *key);

#endif
