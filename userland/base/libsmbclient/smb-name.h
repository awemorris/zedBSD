/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names and times of SMB: paths in UTF-8 against the UTF-16LE of the
 * wire, and the FILETIME of the file times.  Nothing here keeps state.
 */

#ifndef LIBSMBCLIENT_SMB_NAME_H
#define LIBSMBCLIENT_SMB_NAME_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* The most UTF-16 units of a path and of one part of it, and the bytes a whole path needs. */
#define SMB_NAME_PATH_UNITS	32760U
#define SMB_NAME_PART_UNITS	255U
#define SMB_NAME_PATH_SIZE	(SMB_NAME_PATH_UNITS * 2U)

/*
 * Turns a path in UTF-8 with "/" into the UTF-16LE with "\\" that goes on
 * the wire, without a NUL.  What a Windows server cannot hold in a name goes
 * to the private use characters U+F001 to U+F029, as Services for Macintosh
 * defined them.  room is that of out in bytes.  Returns 0, EINVAL (a name
 * that cannot be sent) or ENAMETOOLONG (also when room is too small).
 */
int smb_name_path(const char *path, uint8_t *out, size_t room, size_t *size);

/* Turns text that is no file name (a host, a share, an account) into UTF-16LE as it is.  Returns 0, EINVAL (not UTF-8) or ENAMETOOLONG. */
int smb_name_text(const char *text, uint8_t *out, size_t room, size_t *size);

/* Turns one name a server told (size bytes of UTF-16LE) into UTF-8 with a NUL; name has room for 256 bytes.  Returns 0, or EINVAL for one a file here cannot have. */
int smb_name_read(const uint8_t *bytes, size_t size, char *name);

/* A FILETIME (100 ns since 1601) as a time of day; 0 and what does not fit give 0.0. */
void smb_time_read(uint64_t filetime, struct timespec *time);

/* The reverse: never 0, which would mean "leave it"; a time before 1601 gives 1, one too late the largest. */
uint64_t smb_time_write(const struct timespec *time);

#endif
