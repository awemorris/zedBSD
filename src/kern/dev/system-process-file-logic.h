/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure cursor and pathname-truncation logic for process file and lock walks.
 */

#ifndef KERN_DEV_SYSTEM_PROCESS_FILE_LOGIC_H
#define KERN_DEV_SYSTEM_PROCESS_FILE_LOGIC_H

#include <stddef.h>
#include <stdint.h>

/* Bounded iteration limits per ioctl invocation. */
#define SYSTEM_PROCESS_FILE_MAPPED_MAX		65536U
#define SYSTEM_PROCESS_LOCK_ORDINAL_MAX		65536U

/*
 * Callback that tests whether an entry exists at (slot, index).
 *
 * Returns > 0 if present, 0 if absent at this index while later indices in
 * the same slot may exist, or < 0 if no entries remain in this slot class.
 */
typedef int (*system_process_file_probe_fn)(
	void *context,
	uint32_t slot,
	int32_t index);

/*
 * Callback that tests whether a lock exists at (descriptor, ordinal).
 *
 * Returns > 0 if present, 0 if no lock exists at this (descriptor, ordinal),
 * or < 0 if no further descriptors exist in the table.
 */
typedef int (*system_process_lock_probe_fn)(
	void *context,
	int32_t descriptor,
	uint32_t ordinal);

int
system_process_file_next_cursor(
	uint32_t current_slot,
	int32_t current_index,
	uint32_t descriptor_limit,
	uint32_t mapped_limit,
	system_process_file_probe_fn probe,
	void *context,
	uint32_t *next_slot,
	int32_t *next_index);

int
system_process_lock_next_cursor(
	int32_t current_descriptor,
	uint32_t current_ordinal,
	uint32_t descriptor_limit,
	uint32_t ordinal_limit,
	system_process_lock_probe_fn probe,
	void *context,
	int32_t *next_descriptor,
	uint32_t *next_ordinal);

uint32_t
system_process_file_copy_path(
	char *destination,
	size_t capacity,
	const char *source);

#endif
