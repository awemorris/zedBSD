/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the PowerVR firmware file from the root file system.
 *
 * The core is found while the board brings its devices up, before any
 * file system is mounted, so the read waits, for a bounded time, for the
 * root to become live.  The file is read whole into kernel memory and
 * kept there by the caller.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

#include "drivers/gpu/powervr/firmware-file.h"

/* How long the read waits for the root file system (60 s). */
#define ROOT_WAIT_TICKS		kern_ms_to_ticks(60000U)

/*
 * The file being read.
 *
 * The kernel's handle fixes the size the reads see; the file stays open
 * until the close.
 */
struct open_firmware {
	struct kern_firmware_file *file;
	size_t size;
};

static int open_file(const char *path, struct open_firmware *open);
static void close_file(struct open_firmware *open);
static int read_whole(struct open_firmware *open, uint8_t *buffer, size_t length);

/*
 * Reads a firmware file whole into kernel memory.
 *
 * ETIMEDOUT means the root file system did not come up in time; ENOENT
 * that the file is absent; EFBIG that it is empty or past the limit.
 * On success the caller owns *bytes and frees it with kern_free.
 */
int
powervr_firmware_read(
	const char *path,
	size_t limit,
	uint8_t **bytes,
	size_t *size)
{
	struct open_firmware open;
	uint8_t *buffer;
	int error;

	/* Starts with nothing, so a failure hands back no bytes. */
	*bytes = NULL;
	*size = 0;

	/* Opens the file once the root is live. */
	error = open_file(path, &open);
	if (error != 0)
		return error;

	/* Refuses an empty file and one past the limit. */
	if (open.size == 0U || open.size > limit) {
		close_file(&open);
		return EFBIG;
	}

	/* Allocates the buffer the file is handed back in. */
	buffer = kern_malloc(open.size);
	if (buffer == NULL) {
		close_file(&open);
		return ENOMEM;
	}

	/* Reads the whole file, then closes it. */
	error = read_whole(&open, buffer, open.size);
	close_file(&open);
	if (error != 0) {
		kern_free(buffer);
		return error;
	}

	/* Succeeded: the caller owns the bytes. */
	*bytes = buffer;
	*size = open.size;
	return 0;
}

/* Opens a file of the root file system, with its size fixed. */
static int
open_file(
	const char *path,
	struct open_firmware *open)
{
	uint64_t size;
	int error;

	/* Waits for the root file system the file lives on. */
	error = kern_root_wait(clock_ticks() + ROOT_WAIT_TICKS);
	if (error != 0)
		return ETIMEDOUT;

	/* Opens the file with its size fixed; an absent one is ENOENT. */
	open->file = NULL;
	error = kern_firmware_file_open(path, 0U, &open->file, &size);
	if (error != 0)
		return error;

	/* Succeeded: the file is open with its size fixed. */
	open->size = (size_t)size;
	return 0;
}

/* Closes the file. */
static void
close_file(
	struct open_firmware *open)
{
	/* Closes the file, which ends its lease. */
	kern_firmware_file_close(open->file);
	open->file = NULL;
}

/* Reads the first length bytes of an open file, refusing a short read. */
static int
read_whole(
	struct open_firmware *open,
	uint8_t *buffer,
	size_t length)
{
	size_t done;
	ssize_t count;

	/* Reads until the whole range is in the buffer. */
	done = 0;
	while (done < length) {
		/* Reads the next part. */
		count = kern_firmware_file_pread(open->file, buffer + done, length - done, (uint64_t)done);
		if (count < 0)
			return (int)-count;

		/* A read that returns nothing, or more than asked, is not the file the lease measured. */
		if (count == 0 || (size_t)count > length - done)
			return EIO;

		/* Moves past what was read. */
		done += (size_t)count;
	}

	/* Succeeded: the range is in the buffer. */
	return 0;
}
