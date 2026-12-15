/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware files in kernel memory.
 *
 * Declared in mt792x-hw.h.  A file is read whole from /lib/firmware and
 * kept only when its size and its SHA-256 are the ones the device table
 * pins, so a changed or damaged file never reaches the chip.  Nothing here
 * takes a lock: the read sleeps on the file system.  The file is looked up
 * from the mounted root file system directly, so it can be read as soon as
 * the root is mounted, before the kernel's own working directory is bound
 * to it.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/firmware-file.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/sha256.h>
#include <uapi/errno.h>

#include "mt792x-hw.h"

/* The directory the firmware files are looked up in. */
#define MT792X_FIRMWARE_DIRECTORY "/lib/firmware/"

/* The room for the whole path of one firmware file, with its end. */
#define MT792X_FIRMWARE_PATH_CAPACITY 256U

static int fwimage_read(const char *path, size_t size, uint8_t *bytes);

/*
 * Reads one firmware file and accepts it only when it is the pinned one.
 *
 * It returns ENOENT when the row is not pinned, the file cannot be read or
 * its size or digest is not the pinned one, and ENOMEM when the buffer
 * cannot be had.  On any failure the image is empty.
 */
int
drv_mt792x_fwimage_load(
	const struct mt792x_firmware_file *file,
	struct mt792x_fwimage *image)
{
	char path[MT792X_FIRMWARE_PATH_CAPACITY];
	uint8_t digest[KERN_SHA256_DIGEST_SIZE];
	uint8_t difference;
	uint8_t *bytes;
	unsigned index;
	int length;
	int error;

	/* Refuses missing arguments. */
	if (file == NULL || image == NULL)
		return EINVAL;

	/* Starts with an empty image. */
	image->bytes = NULL;
	image->size = 0U;
	if (file->path == NULL)
		return EINVAL;

	/* A row that is not pinned is refused without reading. */
	if (file->size == 0U) {
		kern_logf("mt792x: firmware %s refused (size)\n", file->path);
		return ENOENT;
	}

	/* Builds the path, refusing one that does not fit. */
	length = kern_snprintf(path, sizeof(path), "%s%s",
			       MT792X_FIRMWARE_DIRECTORY, file->path);
	if (length < 0 || (size_t)length >= sizeof(path))
		return ENOENT;

	/* Takes the room for the whole file. */
	bytes = kern_malloc(file->size);
	if (bytes == NULL)
		return ENOMEM;

	/* Reads the file; a missing or unreadable file is not found. */
	error = fwimage_read(path, file->size, bytes);
	if (error == EFBIG) {
		kern_logf("mt792x: firmware %s refused (size)\n", file->path);
		kern_free(bytes);
		return ENOENT;
	}
	if (error != 0) {
		kern_logf("mt792x: firmware %s not found error=%d\n",
			  file->path, error);
		kern_free(bytes);
		return ENOENT;
	}

	/* Checks the digest of what was read, looking at every byte. */
	error = kern_sha256(bytes, file->size, digest);
	difference = 0U;
	if (error == 0) {
		for (index = 0U; index < KERN_SHA256_DIGEST_SIZE; index++)
			difference |= (uint8_t)(digest[index] ^
						file->sha256[index]);
	}
	if (error != 0 || difference != 0U) {
		kern_logf("mt792x: firmware %s refused (digest)\n",
			  file->path);
		kern_free(bytes);
		return ENOENT;
	}

	/* Succeeded. */
	image->bytes = bytes;
	image->size = file->size;
	return 0;
}

/*
 * Gives the bytes back and empties the image.
 *
 * An empty image and NULL do nothing, so it may be called twice.
 */
void
drv_mt792x_fwimage_release(
	struct mt792x_fwimage *image)
{
	/* Nothing to release without an image. */
	if (image == NULL)
		return;

	/* Frees the bytes and empties the image. */
	if (image->bytes != NULL)
		kern_free(image->bytes);
	image->bytes = NULL;
	image->size = 0U;
}

/*
 * Reads a file of an exact size into a buffer of that size.
 *
 * It returns EFBIG when the file is of another size, and another error for
 * a file that cannot be opened or read.
 */
static int
fwimage_read(
	const char *path,
	size_t size,
	uint8_t *bytes)
{
	struct kern_firmware_file *file = NULL;
	uint64_t file_size;
	ssize_t count;
	size_t offset = 0U;
	int error;

	/*
	 * Opens the file from the mounted root without following a symbolic
	 * link; the kernel reports a root that is not mounted as an absent
	 * file.
	 */
	error = kern_firmware_file_open(path, KERN_FIRMWARE_FILE_NOFOLLOW,
					&file, &file_size);
	if (error != 0)
		return error;

	/* Refuses a file of another size. */
	if (file_size != (uint64_t)size) {
		kern_firmware_file_close(file);
		return EFBIG;
	}

	/* Reads until the buffer is full. */
	while (error == 0 && offset < size) {
		count = kern_firmware_file_pread(file, bytes + offset,
						 size - offset,
						 (uint64_t)offset);

		/* A failed, empty or overlong read ends the loop. */
		if (count < 0)
			error = (int)-count;
		else if (count == 0 || (size_t)count > size - offset)
			error = EIO;
		else
			offset += (size_t)count;
	}

	/* Closes the file, which ends its lease. */
	kern_firmware_file_close(file);

	return error;
}
