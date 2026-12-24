/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The two functions of ssh-crypto.h that ssh-bcrypt.c uses, for the tests:
 * ssh_wipe, and ssh_sha512 over the host's libcrypto.
 */

#include "ssh-crypto.h"

/* libcrypto's one-call SHA-512, declared here so that no header of the library is needed. */
unsigned char *SHA512(const unsigned char *data, size_t size, unsigned char *digest);

/* How many times ssh_sha512 was called since the test last cleared it. */
unsigned long stubs_sha512_calls;

/* The call of ssh_sha512 that fails, counted from 1; 0 means none. */
unsigned long stubs_sha512_fail_at;

/*
 * Overwrites memory with zeros.
 */
void
ssh_wipe(
	void *memory,
	size_t size)
{
	volatile unsigned char *bytes;
	size_t position;

	/* Writes through a volatile pointer so that the stores stay. */
	bytes = memory;
	for (position = 0; position < size; position++)
		bytes[position] = 0;
}

/*
 * Hashes with SHA-512, or fails when the test asked for it.
 */
int
ssh_sha512(
	const void *data,
	size_t size,
	uint8_t *out)
{
	/* Counts the call and plays the failure the test asked for. */
	stubs_sha512_calls++;
	if (stubs_sha512_calls == stubs_sha512_fail_at) {
		ssh_wipe(out, SSH_SHA512_SIZE);
		return EIO;
	}

	/* Hashes with the library. */
	SHA512(data, size, out);

	/* Succeeded. */
	return 0;
}
