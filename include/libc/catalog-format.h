/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The file format of a compiled message catalog (the file gencat writes and
 * catopen reads).
 *
 * All numbers are 32-bit and big-endian.  A file is:
 *
 *   header (28 bytes):
 *     0   magic "ZMCAT01" and a NUL (8 bytes)
 *     8   version (KERN_CATALOG_VERSION)
 *     12  size of the header (KERN_CATALOG_HEADER_SIZE)
 *     16  number of messages
 *     20  offset of the entry table
 *     24  offset of the string area
 *   entry table: 16 bytes for each message, sorted by set number and then
 *   by message number, without repeats:
 *     0   set number (1 or more)
 *     4   message number (1 or more)
 *     8   offset of the text, from the start of the file
 *     12  length of the text in bytes
 *   string area: each text, followed by a NUL that the length does not
 *   count.
 */

#ifndef LIBC_KERN_CATALOG_FORMAT_H
#define LIBC_KERN_CATALOG_FORMAT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define KERN_CATALOG_MAGIC "ZMCAT01\0"
#define KERN_CATALOG_MAGIC_SIZE 8U
#define KERN_CATALOG_VERSION 1U
#define KERN_CATALOG_HEADER_SIZE 28U
#define KERN_CATALOG_ENTRY_SIZE 16U

static inline uint32_t
kern_catalog_get32(const unsigned char *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
	       (uint32_t)bytes[2] << 8 | (uint32_t)bytes[3];
}

static inline void
kern_catalog_put32(unsigned char *bytes, uint32_t value)
{
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

#ifdef __cplusplus
}
#endif

#endif
