/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware files of the amdrdna driver.
 *
 * The files live below /lib/firmware/amdgpu/ (the amd-navi-firmware
 * package).  Each one is read whole into kernel memory; the largest is
 * about 270 KB.  A read waits for the root file system, so it runs on the
 * bring-up thread.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/vfs.h>
#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-private.h"

/* The directory the files are read from. */
#define FIRMWARE_DIRECTORY		"/lib/firmware/amdgpu/"

/* The longest path a read builds, with its terminating zero. */
#define FIRMWARE_PATH_BYTES		128U

/* How long a read waits for the root file system (60 s). */
#define FIRMWARE_ROOT_WAIT_TICKS	kern_ms_to_ticks(60000U)

/*
 * One firmware file open for reading.
 *
 * The kernel's handle fixes the size the reads see; the file stays open
 * until the close.
 */
struct firmware_file {
	struct kern_firmware_file *file;
	size_t size;
};

static int firmware_open(const char *name, struct firmware_file *open);
static void firmware_close(struct firmware_file *open);
static int firmware_pread(struct firmware_file *open, uint8_t *buffer, size_t length);

/*
 * Reads one firmware file whole into kernel memory.
 *
 * Returns 0 with the bytes in blob (the caller frees them with
 * amdrdna_firmware_free), ENOENT when the file is absent (the firmware
 * package is not installed), or EFBIG when it is empty or larger than the
 * limit.
 */
int
amdrdna_firmware_read(
	const char *name,
	size_t limit,
	struct amdrdna_blob *blob)
{
	struct firmware_file open;
	uint8_t *data;
	int error;

	/* Starts with nothing, so a failure hands back no bytes. */
	blob->data = NULL;
	blob->size = 0U;

	/* Opens the file. */
	error = firmware_open(name, &open);
	if (error != 0)
		return error;

	/* Refuses an empty file and one past the limit. */
	if (open.size == 0U || open.size > limit) {
		firmware_close(&open);
		return EFBIG;
	}

	/* Allocates the buffer the file is handed back in. */
	data = kern_malloc(open.size);
	if (data == NULL) {
		firmware_close(&open);
		return ENOMEM;
	}

	/* Reads the whole file, then closes it. */
	error = firmware_pread(&open, data, open.size);
	firmware_close(&open);
	if (error != 0) {
		kern_free(data);
		return error;
	}

	/* Succeeded: the caller owns the bytes until it frees them. */
	blob->data = data;
	blob->size = open.size;
	return 0;
}

/*
 * Frees a file read whole.
 */
void
amdrdna_firmware_free(
	struct amdrdna_blob *blob)
{
	/* A blob that never loaded holds nothing. */
	if (blob->data != NULL)
		kern_free(blob->data);

	/* Forgets the bytes. */
	blob->data = NULL;
	blob->size = 0U;
}

/* Opens a file of the firmware directory on the root file system, with its size fixed. */
static int
firmware_open(
	const char *name,
	struct firmware_file *open)
{
	char path[FIRMWARE_PATH_BYTES];
	size_t directory_length;
	size_t name_length;
	uint64_t size;
	int error;

	/* Joins the directory and the name, refusing a path that does not fit. */
	directory_length = kern_strlen(FIRMWARE_DIRECTORY);
	name_length = kern_strlen(name);
	if (name_length >= FIRMWARE_PATH_BYTES - directory_length)
		return ENAMETOOLONG;

	/* Builds the path: the directory, then the name with its zero. */
	kern_memcpy(path, FIRMWARE_DIRECTORY, directory_length);
	kern_memcpy(path + directory_length, name, name_length + 1U);

	/* Waits for the root file system the file lives on; none in time is an absent file. */
	if (kern_root_wait(clock_ticks() + FIRMWARE_ROOT_WAIT_TICKS) != 0)
		return ENOENT;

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
firmware_close(
	struct firmware_file *open)
{
	/* Closes the file, which ends its lease. */
	kern_firmware_file_close(open->file);
	open->file = NULL;
}

/* Reads the first length bytes of an open file whole, refusing a short read. */
static int
firmware_pread(
	struct firmware_file *open,
	uint8_t *buffer,
	size_t length)
{
	size_t done;
	ssize_t count;

	/* The range must lie inside the file. */
	if (length > open->size)
		return EINVAL;

	/* Reads until the whole range is in the buffer. */
	done = 0U;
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
