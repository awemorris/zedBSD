/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares how a union sigval travels through the one machine word that the
 * sigqueue system call has for it.
 */

#ifndef LIBC_SIGVAL_WORD_H
#define LIBC_SIGVAL_WORD_H

#include <stdint.h>
#include <string.h>
#include <uapi/signal.h>

/*
 * Takes the pointer-wide word that opens a union sigval.
 *
 * sival_int and sival_ptr both start at the first byte of the union, so
 * the first pointer-wide group of bytes holds every value a user can
 * store.  The bytes are copied rather than converted as a number, because
 * on a big endian machine with 32-bit pointers the number formed from the
 * whole union keeps only the bytes after the value.
 */
static __inline uintptr_t
__libc_sigval_word(
	const union sigval value)
{
	uintptr_t word;

	/* The first pointer-wide bytes of the union, byte for byte. */
	word = 0;
	memcpy(&word, &value, sizeof(word));

	/* Returns the word the kernel puts back at the start of the value. */
	return word;
}

#endif
