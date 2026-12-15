/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the Mali command stream firmware from the root file system.
 *
 * The GPU is found while the board brings its devices up, before the
 * root is mounted, so the later stage's thread waits for the root, for a
 * bounded time, and then reads the file whole into kernel memory.  The
 * caller loads the sections from that copy and frees it.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

#include "drivers/gpu/mali/mali-private.h"

/* The longest the read waits for the root (90 s). */
#define ROOT_WAIT_MS		90000U

static int copy_out(struct kern_firmware_file *file, uint8_t *buffer, size_t length);

/*
 * Reads a firmware file of the root file system whole into kernel memory.
 *
 * ETIMEDOUT when the root did not come in time, ENOENT when the file is
 * absent, EFBIG when it is empty or longer than limit.  On success the
 * caller owns *bytes and frees it with kern_free.
 */
int
mali_firmware_read(
	const char *path,
	size_t limit,
	uint8_t **bytes,
	size_t *size)
{
	struct kern_firmware_file *file;
	uint64_t file_size;
	uint8_t *buffer;
	size_t length;
	int error;

	/* Hands nothing back until the whole file is read. */
	*bytes = NULL;
	*size = 0U;

	/* The root the file lives on. */
	if (kern_root_wait(clock_ticks() + kern_ms_to_ticks(ROOT_WAIT_MS)) != 0)
		return ETIMEDOUT;

	/* Opens the file from the root, with its size fixed. */
	error = kern_firmware_file_open(path, 0U, &file, &file_size);
	if (error != 0)
		return error;

	/* Refuses an empty file and one past the limit. */
	if (file_size == 0U || file_size > (uint64_t)limit) {
		kern_firmware_file_close(file);
		return EFBIG;
	}

	/* The copy the caller will own. */
	length = (size_t)file_size;
	buffer = kern_malloc(length);
	if (buffer == NULL) {
		kern_firmware_file_close(file);
		return ENOMEM;
	}

	/* Reads it all, then lets the file go whatever happened. */
	error = copy_out(file, buffer, length);
	kern_firmware_file_close(file);
	if (error != 0) {
		kern_free(buffer);
		return error;
	}

	/* Succeeded: the caller owns the bytes. */
	*bytes = buffer;
	*size = length;
	return 0;
}

/* Copies the first length bytes of an open file into a buffer; EIO on a short or long read. */
static int
copy_out(
	struct kern_firmware_file *file,
	uint8_t *buffer,
	size_t length)
{
	size_t done;
	ssize_t count;

	/* Reads part after part until the buffer is full. */
	done = 0U;
	while (done < length) {
		/* The next part, at its offset. */
		count = kern_firmware_file_pread(file, buffer + done, length - done, (uint64_t)done);
		if (count < 0)
			return (int)-count;

		/* Nothing, or more than asked, is not the file the lease measured. */
		if (count == 0 || (size_t)count > length - done)
			return EIO;

		done += (size_t)count;
	}

	/* Succeeded: the buffer holds the file. */
	return 0;
}
