/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Firmware file access: waiting for the root file system, reading a file
 * into memory with a size limit, and the pure construction of the file names
 * a CS35L56 amplifier looks for.
 */

#ifndef ACE_FW_H
#define ACE_FW_H

#include <stddef.h>
#include <stdint.h>

#include "ace-io.h"

/*
 * The longest firmware file name, including the terminating NUL.
 */
#define ACE_FW_NAME_MAX 128U

/*
 * A firmware file held in memory.
 *
 * One instance stands for one loaded file.  It is filled by ace_fw_load,
 * lent to the code that needs the bytes and returned with ace_fw_free by the
 * code that loaded it, in the same job.
 */
struct ace_fw_image {
	/* fields: begin */
	/* The bytes of the file, from the kernel allocator; NULL when empty. */
	uint8_t *data;
	/* The number of bytes in data. */
	size_t size;
	unsigned reserved;
	/* fields: end */
};

/*
 * The facts that select an amplifier's firmware files.
 *
 * One instance stands for one amplifier: the chip revision, the secured
 * flag, the firmware version, the subsystem identifier, the speaker
 * identifier and which side it is.
 */
struct cs35l56_fw_key {
	/* fields: begin */
	/* The subsystem identifier: the vendor in bits 31:16, the device below. */
	uint32_t ssid;
	/* The chip revision byte, for example 0xb0. */
	unsigned rev;
	/* Nonzero when the chip is in secured mode. */
	unsigned secured;
	/* Nonzero when a firmware already runs (the reinit path). */
	unsigned reinit;
	/* The version of the running firmware, 24 bits; used by the reinit path. */
	uint32_t fw_version;
	/* The speaker identifier, or a negative value when there is none. */
	int speaker_id;
	/* 0 for the left amplifier, 1 for the right. */
	unsigned side;
	unsigned reserved;
	/* fields: end */
};

/*
 * Waits until the root file system is mounted.
 *
 * Input: cancel may be NULL; timeout_ms is the deadline.
 * Output: returns 0 once the root file system is available.
 * Precondition: the caller may sleep and holds no spinlock.
 * Errors: ETIMEDOUT at the deadline, ECANCELED when a stop is requested (the
 * stop is checked at least every 100 ms).
 * Spec: none.
 * Untrusted input: the wait is bounded.
 * Locks: none held across the wait.
 */
int
ace_fw_wait_root(
	const struct ace_cancel *cancel,
	unsigned timeout_ms);

/*
 * Reads a firmware file into memory.
 *
 * Input: path is a NUL-terminated absolute path; max_bytes is the largest
 * size accepted; image is not NULL.
 * Output: on success image owns a copy of the whole file.
 * Precondition: the root file system is available.
 * Errors: ENOENT when the file does not exist, EFBIG when it is larger than
 * max_bytes, ENOMEM on allocation failure, EIO on a read error.
 * Spec: none.
 * Untrusted input: the size is checked before the allocation.
 * Locks: none; the call may sleep.
 */
int
ace_fw_load(
	const char *path,
	size_t max_bytes,
	struct ace_fw_image *image);

/*
 * Frees a loaded firmware file.
 *
 * Input: image was filled by ace_fw_load or is zeroed.
 * Output: the memory is released and image is empty.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable.
 * Locks: none.
 */
void
ace_fw_free(
	struct ace_fw_image *image);

/*
 * Builds the list of file names an amplifier tries, in the order it tries
 * them.
 *
 * Input: key is not NULL; names is an array of max strings of
 * ACE_FW_NAME_MAX bytes; count is not NULL.
 * Output: on success *count names are written.  For the patch path the
 * names are the firmware image names and the tuning names; for the reinit
 * path only the tuning names, with the version in the name.  Names of other
 * machines are never produced.
 * Precondition: none.
 * Errors: EINVAL for a NULL argument or an unusable key, ENOMEM when max is
 * too small for the list.
 * Spec: none; the naming scheme is the vendor's.
 * Untrusted input: every name is length checked against ACE_FW_NAME_MAX.
 * Locks: none; the function is pure.
 */
int
ace_fw_cs35l56_names(
	const struct cs35l56_fw_key *key,
	char names[][ACE_FW_NAME_MAX],
	unsigned max,
	unsigned *count);

#endif
