/* Boot-parameter selected swap sources.
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib */
#ifndef KERN_KERN_SWAP_BOOT_H
#define KERN_KERN_SWAP_BOOT_H

#include <kern/swap-source.h>

struct kern_boot_parameters;
struct kern_boot_source_context;

struct disk;

/*
 * Prepares the swap sources the boot parameters name.  A source that cannot
 * be used is skipped with one log line and the boot goes on; its parameter
 * number is set in *skipped_mask (may be NULL).  root_partition (may be
 * NULL) is the native root: a raw source that overlaps it is skipped.  Only
 * a programming error or an allocation failure is returned as an error.
 */
int
kern_swap_boot_prepare(
	const struct kern_boot_parameters *parameters,
	struct kern_boot_source_context *boot_sources,
	struct kern_swap_source_set *swap_sources,
	struct disk *root_partition,
	unsigned *skipped_mask);

#endif
