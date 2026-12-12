/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SHA-256 for the kernel.
 *
 * Declared in kern/sha256.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <kern/sha256.h>

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
kern_sha256_init(
	struct kern_sha256_context *context)
{
	(void)context;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
kern_sha256_update(
	struct kern_sha256_context *context,
	const void *bytes,
	size_t length)
{
	(void)context;
	(void)bytes;
	(void)length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
kern_sha256_final(
	struct kern_sha256_context *context,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE])
{
	(void)context;
	(void)digest;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
kern_sha256(
	const void *bytes,
	size_t length,
	uint8_t digest[KERN_SHA256_DIGEST_SIZE])
{
	(void)bytes;
	(void)length;
	(void)digest;

	return ENOSYS;
}
