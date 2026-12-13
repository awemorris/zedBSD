/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SHA-256 for the kernel.
 *
 * Drivers accept firmware files only by size and SHA-256.  This is the one
 * kernel implementation they share: a streaming context and a one-shot
 * function.  It allocates nothing, takes no lock and keeps no global state;
 * one context is used by one thread at a time.
 */

#ifndef KERN_KERN_SHA256_H
#define KERN_KERN_SHA256_H

#include <stddef.h>
#include <stdint.h>

/* The digest and block sizes in bytes. */
#define KERN_SHA256_DIGEST_SIZE 32U
#define KERN_SHA256_BLOCK_SIZE 64U

/*
 * One hash in progress.  length counts the bytes fed so far; block holds
 * used bytes not yet compressed.  The caller owns the storage.
 */
struct kern_sha256_context {
	uint32_t state[8];
	uint64_t length;
	uint8_t block[KERN_SHA256_BLOCK_SIZE];
	size_t used;
};

/* Starts a hash (FIPS 180-4 initial value). */
void kern_sha256_init(struct kern_sha256_context *context);

/*
 * Feeds bytes.  Returns 0; EINVAL when context is NULL or bytes is NULL with
 * a nonzero length; EOVERFLOW when the total would pass 2^61 - 1 bytes (the
 * context is then unchanged).
 */
int kern_sha256_update(struct kern_sha256_context *context,
	const void *bytes, size_t length);

/*
 * Pads, writes the digest and clears the context.  Returns 0; EINVAL for
 * NULL.
 */
int kern_sha256_final(struct kern_sha256_context *context,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE]);

/* Hashes one buffer.  Same errors as update. */
int kern_sha256(const void *bytes, size_t length,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE]);

#endif
