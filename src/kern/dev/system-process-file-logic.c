/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure cursor advancement and pathname tail-truncation helpers.
 *
 * Kept free of kernel locks and allocators so host tests exercise the exact
 * cursor and boundary rules directly.
 */

#include "kern/dev/system-process-file-logic.h"

#include <uapi/errno.h>
#include <uapi/system.h>

static int cursor_start_position(uint32_t current_slot, int32_t current_index, uint32_t descriptor_limit, uint32_t mapped_limit, uint32_t *start_slot, int32_t *start_index);
static size_t string_length(const char *text);

/*
 * Advances the process-file cursor to the next present entry.
 *
 * Validates current_slot and current_index when starting after START,
 * walks CWD, ROOT, DESCRIPTOR 0..descriptor_limit-1, and MAPPED 0..mapped_limit-1
 * in order, skipping holes, and returns ENOENT past the last entry.
 */
int
system_process_file_next_cursor(
	uint32_t current_slot,
	int32_t current_index,
	uint32_t descriptor_limit,
	uint32_t mapped_limit,
	system_process_file_probe_fn probe,
	void *context,
	uint32_t *next_slot,
	int32_t *next_index)
{
	uint32_t start_slot;
	int32_t start_index;
	uint32_t index;
	int found;
	int error;

	/* Rejects missing callback or output pointers. */
	if (probe == NULL || next_slot == NULL || next_index == NULL)
		return EINVAL;

	/* Validates the input cursor and picks the first candidate to probe. */
	error = cursor_start_position(current_slot,
				      current_index,
				      descriptor_limit,
				      mapped_limit,
				      &start_slot,
				      &start_index);
	if (error != 0)
		return error;

	/* Checks the working directory first when starting from START. */
	if (start_slot == KERN_SYSTEM_PROCESS_FILE_CWD) {
		found = probe(context, KERN_SYSTEM_PROCESS_FILE_CWD, 0);
		if (found > 0) {
			*next_slot = KERN_SYSTEM_PROCESS_FILE_CWD;
			*next_index = 0;
			return 0;
		}
		start_slot = KERN_SYSTEM_PROCESS_FILE_ROOT;
		start_index = 0;
	}

	/* Checks the root directory next. */
	if (start_slot == KERN_SYSTEM_PROCESS_FILE_ROOT) {
		found = probe(context, KERN_SYSTEM_PROCESS_FILE_ROOT, 0);
		if (found > 0) {
			*next_slot = KERN_SYSTEM_PROCESS_FILE_ROOT;
			*next_index = 0;
			return 0;
		}
		start_slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
		start_index = 0;
	}

	/* Scans open descriptors up to the table limit. */
	if (start_slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
		for (index = (uint32_t)start_index;
		     index < descriptor_limit;
		     index++) {
			found = probe(context,
				      KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR,
				      (int32_t)index);
			if (found > 0) {
				*next_slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
				*next_index = (int32_t)index;
				return 0;
			}
			if (found < 0)
				break;
		}
		start_slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
		start_index = 0;
	}

	/* Scans file-backed memory mappings by ordinal index. */
	if (start_slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		for (index = (uint32_t)start_index;
		     index < mapped_limit;
		     index++) {
			found = probe(context,
				      KERN_SYSTEM_PROCESS_FILE_MAPPED,
				      (int32_t)index);
			if (found > 0) {
				*next_slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
				*next_index = (int32_t)index;
				return 0;
			}
			if (found < 0)
				break;
		}
	}

	/* Reached the end of the process's entries. */
	return ENOENT;
}

/*
 * Advances the process-lock cursor to the next held lock.
 *
 * A walk begins with current_descriptor equal to -1.  Otherwise
 * current_descriptor and current_ordinal must lie within their limits, and
 * probing starts at the next ordinal on the same descriptor before moving on
 * to subsequent descriptors.
 */
int
system_process_lock_next_cursor(
	int32_t current_descriptor,
	uint32_t current_ordinal,
	uint32_t descriptor_limit,
	uint32_t ordinal_limit,
	system_process_lock_probe_fn probe,
	void *context,
	int32_t *next_descriptor,
	uint32_t *next_ordinal)
{
	uint32_t descriptor;
	uint32_t ordinal;
	uint32_t start_descriptor;
	uint32_t start_ordinal;
	int found;

	/* Rejects missing callback or output pointers. */
	if (probe == NULL || next_descriptor == NULL || next_ordinal == NULL)
		return EINVAL;

	/* Validates the input cursor and sets the first position to probe. */
	if (current_descriptor == -1) {
		start_descriptor = 0U;
		start_ordinal = 0U;
	} else {
		if (current_descriptor < 0 ||
		    (uint32_t)current_descriptor >= descriptor_limit ||
		    current_ordinal >= ordinal_limit)
			return EINVAL;
		if (current_ordinal + 1U < ordinal_limit) {
			start_descriptor = (uint32_t)current_descriptor;
			start_ordinal = current_ordinal + 1U;
		} else {
			start_descriptor = (uint32_t)current_descriptor + 1U;
			start_ordinal = 0U;
		}
	}

	/* Probes the current descriptor's next ordinal, then later descriptors. */
	ordinal = start_ordinal;
	for (descriptor = start_descriptor;
	     descriptor < descriptor_limit;
	     descriptor++) {
		found = probe(context, (int32_t)descriptor, ordinal);
		if (found > 0) {
			*next_descriptor = (int32_t)descriptor;
			*next_ordinal = ordinal;
			return 0;
		}
		if (found < 0)
			break;
		ordinal = 0U;
	}

	/* Reached the end of the process's descriptors. */
	return ENOENT;
}

/*
 * Copies a pathname into a fixed buffer, keeping its tail when too long.
 *
 * Returns KERN_SYSTEM_PROCESS_FILE_PATH_CUT when the head of source was
 * dropped so that the trailing bytes fit with a terminating NUL, and 0
 * otherwise.
 */
uint32_t
system_process_file_copy_path(
	char *destination,
	size_t capacity,
	const char *source)
{
	size_t length;
	size_t offset;
	size_t index;

	/* Ignores a missing or zero-capacity buffer. */
	if (destination == NULL || capacity == 0U)
		return 0U;

	/* Leaves an empty string when no source path is given. */
	if (source == NULL || source[0] == '\0') {
		destination[0] = '\0';
		return 0U;
	}

	/* Measures the source path and keeps its trailing bytes if it overflows. */
	length = string_length(source);
	if (length < capacity) {
		for (index = 0U; index <= length; index++)
			destination[index] = source[index];
		return 0U;
	}

	/* Drops the leading prefix so the last capacity - 1 bytes remain. */
	offset = length - (capacity - 1U);
	for (index = 0U; index < capacity - 1U; index++)
		destination[index] = source[offset + index];
	destination[capacity - 1U] = '\0';

	/* Reports that the path was truncated at its head. */
	return KERN_SYSTEM_PROCESS_FILE_PATH_CUT;
}

/* Validates an input cursor and computes the first slot and index to probe. */
static int
cursor_start_position(
	uint32_t current_slot,
	int32_t current_index,
	uint32_t descriptor_limit,
	uint32_t mapped_limit,
	uint32_t *start_slot,
	int32_t *start_index)
{
	/* Selects the successor position from the caller's last slot. */
	switch (current_slot) {
	case KERN_SYSTEM_PROCESS_FILE_START:
		*start_slot = KERN_SYSTEM_PROCESS_FILE_CWD;
		*start_index = 0;
		return 0;
	case KERN_SYSTEM_PROCESS_FILE_CWD:
		if (current_index != 0)
			return EINVAL;
		*start_slot = KERN_SYSTEM_PROCESS_FILE_ROOT;
		*start_index = 0;
		return 0;
	case KERN_SYSTEM_PROCESS_FILE_ROOT:
		if (current_index != 0)
			return EINVAL;
		*start_slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
		*start_index = 0;
		return 0;
	case KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR:
		if (current_index < 0 ||
		    (uint32_t)current_index >= descriptor_limit)
			return EINVAL;
		if ((uint32_t)current_index + 1U < descriptor_limit) {
			*start_slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
			*start_index = current_index + 1;
		} else {
			*start_slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
			*start_index = 0;
		}
		return 0;
	case KERN_SYSTEM_PROCESS_FILE_MAPPED:
		if (current_index < 0 ||
		    (uint32_t)current_index >= mapped_limit)
			return EINVAL;
		*start_slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
		*start_index = current_index + 1;
		return 0;
	default:
		return EINVAL;
	}
}

/* Computes the byte length of a NUL-terminated string. */
static size_t
string_length(
	const char *text)
{
	size_t length;

	/* Counts bytes up to the terminator. */
	length = 0U;
	while (text[length] != '\0')
		length++;

	/* Reports the measured length. */
	return length;
}
