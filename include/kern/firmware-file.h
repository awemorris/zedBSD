/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading firmware files of the root file system.
 *
 * A driver names a file by an absolute path and reads it either whole into
 * a new buffer, or part by part through an open handle.  The file is looked
 * up from the root of the mounted root file system, with the credential of
 * the calling thread, and its size is fixed for as long as the handle is
 * open.  None of these functions waits for the root file system: a root
 * that is not mounted yet is reported as ENOENT, the same value as a file
 * that does not exist.  A caller that must wait calls kern_root_wait()
 * (kern/vfs.h) first.
 *
 * Error values follow the kernel's convention: a function that returns int
 * returns 0 or a positive errno; kern_firmware_file_pread() returns a count
 * or a negative errno.
 */

#ifndef KERN_KERN_FIRMWARE_FILE_H
#define KERN_KERN_FIRMWARE_FILE_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

/*
 * Refuses a symbolic link at the last component of the path.  A link in an
 * earlier component is followed as in any other open.
 */
#define KERN_FIRMWARE_FILE_NOFOLLOW	0x0001U

/*
 * For kern_firmware_file_read() only: the file must be exactly max_size
 * bytes long, not merely no larger than that.
 */
#define KERN_FIRMWARE_FILE_EXACT	0x0002U

/*
 * One firmware file opened for reading.
 *
 * It stands for the open file and for the content lease that keeps the
 * file's size and bytes fixed.  The handle is private to the kernel: the
 * caller owns the pointer from a successful open until it passes it to
 * kern_firmware_file_close(), and never looks inside.  The lease is held
 * for as long as the handle is open, so a caller keeps a handle open only
 * while it reads, and closes it on the thread that opened it.
 */
struct kern_firmware_file;

/*
 * Opens a file of the root file system for reading and fixes its size.
 *
 * Input: path is an absolute path (it starts with '/'), not NULL.  flags is
 * 0 or KERN_FIRMWARE_FILE_NOFOLLOW; any other bit is refused.  result and
 * size are not NULL.
 *
 * Output: on success *result is the open handle, which the caller closes
 * with kern_firmware_file_close(), and *size is the size of the file in
 * bytes, which is also the number of bytes that can be read.  On error
 * *result is NULL and *size is 0.
 *
 * Precondition: a context that may sleep, and not one that holds a
 * spinlock.  The credential of the calling thread decides whether the open
 * is allowed.
 *
 * Errors: EINVAL (bad argument or flag, a path that is not absolute),
 * ENOENT (no such file, or the root file system is not mounted),
 * ENOMEM, and the errors of an ordinary open for reading (EACCES, ELOOP
 * for a refused symbolic link, EISDIR, EOPNOTSUPP for a file that cannot be
 * leased, and so on).
 *
 * Untrusted input: the path is bounded by the kernel's path limit; a longer
 * path is refused by the open.
 */
int
kern_firmware_file_open(
	const char *path,
	unsigned flags,
	struct kern_firmware_file **result,
	uint64_t *size);

/*
 * Reads part of an open firmware file.
 *
 * Input: file is a handle from kern_firmware_file_open(), not NULL.
 * buffer holds length bytes.  offset is a position in the file.
 *
 * Output: returns the number of bytes stored in buffer, which may be fewer
 * than length; the caller reads again for the rest.  A read that starts at
 * or after the size fixed at the open, or a length of 0, returns 0.  A read
 * never goes past that size.  A negative value is the negated errno.
 *
 * Precondition: the handle is open; no other thread closes it meanwhile.
 *
 * Errors: -EINVAL (file or buffer is NULL, offset is negative), -EIO (the
 * file system reports a read longer than asked), and the errors of the
 * file system.
 *
 * Untrusted input: offset and length are clamped to the fixed size, so no
 * read goes outside the file.
 */
ssize_t
kern_firmware_file_pread(
	struct kern_firmware_file *file,
	void *buffer,
	size_t length,
	uint64_t offset);

/*
 * Ends the lease, closes the file and frees the handle.
 *
 * Input: file is a handle from kern_firmware_file_open(), or NULL, which
 * does nothing.
 *
 * Output: none.  A failure to close is not reported.  The handle is gone
 * after the call.
 *
 * Precondition: the handle is closed once, on the thread that opened it.
 *
 * Errors: none.
 */
void
kern_firmware_file_close(
	struct kern_firmware_file *file);

/*
 * Reads a whole firmware file into a new buffer.
 *
 * Input: path and flags are as for kern_firmware_file_open(), except that
 * flags may also contain KERN_FIRMWARE_FILE_EXACT.  max_size is the
 * largest size accepted (the exact size, with EXACT) and is not 0.  image
 * and size are not NULL.
 *
 * Output: on success *image is a buffer from kern_malloc() holding the file
 * and *size is its length; the caller frees the buffer with kern_free().
 * On error *image is NULL and *size is 0, and any buffer that was begun is
 * freed without being cleared.
 *
 * Precondition: as for kern_firmware_file_open().
 *
 * Errors: EINVAL (bad argument; the file is empty, or with EXACT its size is
 * not max_size), EFBIG (without EXACT, the file is larger than max_size),
 * ENOENT (no such file, or the root file system is not mounted), ENOMEM
 * (the buffer cannot be allocated), EIO (the file ends early or a read
 * returns more than asked), the error of a failed close, and the errors of
 * kern_firmware_file_open().
 *
 * Untrusted input: the buffer is never larger than max_size, whatever the
 * file says.
 */
int
kern_firmware_file_read(
	const char *path,
	unsigned flags,
	size_t max_size,
	void **image,
	size_t *size);

#endif
