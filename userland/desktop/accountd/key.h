/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's machine key, and the private files the key and the users' vaults
 * are kept in.
 *
 * The key is 32 random bytes in the file "key" of the store's directory, after
 * the 8 bytes "KLACKEY1".  It is made once and never made again: a new key
 * would lose every user's accounts.  Files are given by name in a directory
 * held open; no path is put together.
 */

#ifndef ACCOUNTD_KEY_H
#define ACCOUNTD_KEY_H

#include <stddef.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The size of the machine key. */
#define AC_KEY_SIZE	32U

int ac_key_open(int directory, unsigned char key[32]);	/* 0 or errno; EINVAL for a file that is not a key */
int ac_file_open(int directory, const char *name, int *file, struct stat *state);	/* a regular file, for reading */
int ac_file_read(int file, void *data, size_t size);	/* exactly size bytes */
int ac_file_replace(int directory, const char *name, const char *temporary, const void *data, size_t size, struct stat *state);

#ifdef __cplusplus
}
#endif

#endif
