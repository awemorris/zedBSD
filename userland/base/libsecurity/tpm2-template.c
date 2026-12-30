/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's two keys (tpm2.h): their templates, their public parts taken
 * apart and named, and the signatures.  Nothing here touches a device.
 *
 * Not implemented yet.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>

/*
 * Writes a key's template.
 */
void
tpm2_template_write(
	struct tpm2_writer *writer,
	int template_kind)
{
	(void)writer;
	(void)template_kind;
}

/*
 * Takes a key's public part apart and computes its name.
 */
int
tpm2_public_read(
	const uint8_t *bytes,
	size_t size,
	int template_kind,
	struct tpm2_public *result)
{
	(void)bytes;
	(void)size;
	(void)template_kind;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads a signature.
 */
int
tpm2_signature_read(
	struct tpm2_reader *reader,
	struct tpm2_signature *signature)
{
	(void)reader;
	(void)signature;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Checks a signature of a hash under a key.
 */
int
tpm2_signature_check(
	const struct tpm2_public *key,
	const uint8_t *hash,
	const struct tpm2_signature *signature)
{
	(void)key;
	(void)hash;
	(void)signature;

	/* Not implemented yet. */
	return ENOSYS;
}
