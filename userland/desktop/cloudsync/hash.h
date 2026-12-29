/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * QuickXorHash non-cryptographic content fingerprint for cloud synchronization.
 *
 * Use this hash only as proof that two contents differ; same-hash collisions
 * happen normally, so local content equality always uses SHA-256.
 */

#ifndef CLOUDSYNC_HASH_H
#define CLOUDSYNC_HASH_H

#include <stddef.h>
#include <stdint.h>

/*
 * Incremental state for a 160-bit circular-XOR QuickXorHash digest.
 */
struct cl_quickxor {
	uint64_t cells[3];
	unsigned shift;
	uint64_t length;
};

void cl_quickxor_begin(struct cl_quickxor *hash);
void cl_quickxor_add(struct cl_quickxor *hash, const void *bytes, size_t length);
void cl_quickxor_end(struct cl_quickxor *hash, char text[29]);	/* base64 of the 20 bytes, and a NUL */

#endif
