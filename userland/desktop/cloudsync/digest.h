/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A content version and the SHA-256 of the same bytes, taken in one reading.
 *
 * The version is what the service would say of the bytes ('q': the
 * QuickXorHash as "q:<base64>", 's': SHA-256 as "s:<hex>").  The SHA-256 is
 * what cloudsync itself compares content with.
 */

#ifndef CLOUDSYNC_DIGEST_H
#define CLOUDSYNC_DIGEST_H

#include <stddef.h>
#include <stdint.h>

struct ol_cancel;

/*
 * The running state of one reading of one content; it lives until
 * cl_digest_end or cl_digest_free.
 */
struct cl_digest;

int cl_digest_new(char kind, struct cl_digest **digest);	/* kind: cl_remote's hash, 'q' or 's' */
int cl_digest_add(struct cl_digest *digest, const void *bytes, size_t length);
int cl_digest_end(struct cl_digest *digest, char version[513], char sha256[65]);	/* once, and frees it */
void cl_digest_free(struct cl_digest *digest);
void cl_digest_file_q(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);	/* struct cl_store_options hash of a 'q' service */
void cl_digest_file_s(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);

#endif
