/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The internal flags of a file I/O request and the access-mode policy that
 * starts it.
 *
 * The policy is kept here, free of the rest of the file layer, so a host
 * test can run it.
 */

#ifndef KERN_KERN_FILE_IO_POLICY_H
#define KERN_KERN_FILE_IO_POLICY_H

#include <uapi/errno.h>
#include <uapi/fcntl.h>

#define FILE_IO_LOOP_BACKING	0x00000001U
#define FILE_IO_VM_OBJECT	0x00000002U
#define FILE_IO_INODE_IO_OWNED	0x00000004U
#define FILE_IO_CONTENT_CHANGE	0x00000008U
#define FILE_IO_DRAIN		0x00000010U
#define FILE_IO_ORDERED		0x00000020U

/*
 * A read of an executable image for exec, on a descriptor opened only to
 * execute.  Only a read with FILE_IO_VM_OBJECT may carry it, and only the
 * exec image lease of a file sets it.
 */
#define FILE_IO_EXEC_IMAGE	0x00000040U

/* Reports whether open file status flags allow reading through the file. */
int
file_access_readable(
	int flags);

/* Reports whether open file status flags allow writing through the file. */
int
file_access_writable(
	int flags);

/*
 * Decides whether the open mode of a file allows a request to start.
 *
 * A user read needs a reading mode; a descriptor opened only to execute
 * therefore fails with EBADF.  The exec image read is a read the kernel
 * makes after the file's execute permission was checked, so it is also
 * allowed on a descriptor opened only to execute.  The flag is a kernel
 * request on the content layer, so it is refused with EINVAL for a write
 * and for a read that does not go through the content layer.
 */
static inline int
file_io_access_check(
	int flags,
	int writing,
	unsigned internal_flags)
{
	if ((internal_flags & FILE_IO_EXEC_IMAGE) != 0 &&
	    (writing || (internal_flags & FILE_IO_VM_OBJECT) == 0))
		return EINVAL;
	if (writing)
		return file_access_writable(flags) ? 0 : EBADF;
	if (file_access_readable(flags))
		return 0;
	if ((internal_flags & FILE_IO_EXEC_IMAGE) != 0 &&
	    (flags & O_ACCMODE) == O_EXEC)
		return 0;
	return EBADF;
}

#endif
