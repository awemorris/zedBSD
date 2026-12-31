/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Version and SHA-256 of content in one reading (digest.h).
 *
 * SHA-256 is libcrypto's; the QuickXorHash is hash.c's.  Both see exactly the
 * same bytes, so the two answers always speak of the same content.
 */

#include "userland/desktop/cloudsync/digest.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <crypto/evp.h>

#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/libonline/tls.h"

/* How much of a file is read at once: large enough to be quick, small enough to notice a cancel. */
#define DIGEST_CHUNK	65536U

/*
 * The running state of one reading of one content.
 */
struct cl_digest {
	char kind;			/* 'q' or 's': which version text the end writes */
	struct cl_quickxor quick;	/* fed for a 'q' service only */
	EVP_MD_CTX *context;		/* the SHA-256 */
};

static void digest_file(char kind, int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);
static void digest_hex(const unsigned char *bytes, size_t length, char *out);

/*
 * Begins a reading for a service that names versions with the given kind of hash.
 */
int
cl_digest_new(
	char kind,
	struct cl_digest **digest)
{
	struct cl_digest *made;
	int good;

	/* Refuses a kind that no service uses. */
	if (digest == NULL)
		return EINVAL;
	*digest = NULL;
	if (kind != 'q' && kind != 's')
		return EINVAL;

	/* Allocates the state. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Allocates the SHA-256 context. */
	made->context = EVP_MD_CTX_new();
	if (made->context == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Starts the SHA-256. */
	good = EVP_DigestInit_ex(made->context, EVP_sha256(), NULL);
	if (good != 1) {
		cl_digest_free(made);
		return EIO;
	}

	/* Starts the service hash. */
	made->kind = kind;
	cl_quickxor_begin(&made->quick);
	*digest = made;

	/* Succeeded: the caller may add the content's bytes in order. */
	return 0;
}

/*
 * Adds the next bytes of the content to the reading.
 */
int
cl_digest_add(
	struct cl_digest *digest,
	const void *bytes,
	size_t length)
{
	int good;

	/* Refuses a missing state or missing bytes. */
	if (digest == NULL || (bytes == NULL && length != 0U))
		return EINVAL;

	/* An empty span changes nothing. */
	if (length == 0U)
		return 0;

	/* Feeds the SHA-256. */
	good = EVP_DigestUpdate(digest->context, bytes, length);
	if (good != 1)
		return EIO;

	/* Feeds the service hash of a 'q' service. */
	if (digest->kind == 'q')
		cl_quickxor_add(&digest->quick, bytes, length);

	/* Succeeded: the bytes are in the reading. */
	return 0;
}

/*
 * Ends a reading, writes the version and the SHA-256, and frees the state.
 */
int
cl_digest_end(
	struct cl_digest *digest,
	char version[513],
	char sha256[65])
{
	unsigned char made[EVP_MAX_MD_SIZE];
	char quick[29];
	unsigned int length;
	int good;

	/* Refuses missing arguments, still freeing the state. */
	if (digest == NULL || version == NULL || sha256 == NULL) {
		cl_digest_free(digest);
		return EINVAL;
	}

	/* Finishes the SHA-256. */
	length = 0U;
	good = EVP_DigestFinal_ex(digest->context, made, &length);
	if (good != 1 || length != 32U) {
		cl_digest_free(digest);
		return EIO;
	}
	digest_hex(made, 32U, sha256);

	/* Writes the version as the service would name the bytes. */
	if (digest->kind == 'q') {
		cl_quickxor_end(&digest->quick, quick);
		(void)snprintf(version, 513U, "q:%s", quick);
	} else {
		(void)snprintf(version, 513U, "s:%s", sha256);
	}

	/* Frees the state: a reading ends once. */
	cl_digest_free(digest);

	/* Succeeded: both answers speak of the same bytes. */
	return 0;
}

/*
 * Frees a reading that is not finished.
 */
void
cl_digest_free(
	struct cl_digest *digest)
{
	/* Nothing to free. */
	if (digest == NULL)
		return;

	/* Frees the SHA-256 context and the state. */
	EVP_MD_CTX_free(digest->context);
	free(digest);
}

/*
 * Reads a file once and names its content as a 'q' service does.
 */
void
cl_digest_file_q(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	/* Reads with the QuickXorHash. */
	digest_file('q', descriptor, size, cancel, version, sha256, error);
}

/*
 * Reads a file once and names its content as an 's' service does.
 */
void
cl_digest_file_s(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	/* Reads with SHA-256 naming the version. */
	digest_file('s', descriptor, size, cancel, version, sha256, error);
}

/* Reads the first size bytes of a file into a reading, stopping on a cancel. */
static void
digest_file(
	char kind,
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	struct cl_digest *digest;
	unsigned char *buffer;
	uint64_t offset;
	size_t want;
	ssize_t got;
	int cancelled;
	int failed;

	/* Refuses missing outputs. */
	if (error == NULL)
		return;
	if (version == NULL || sha256 == NULL) {
		*error = EINVAL;
		return;
	}
	*error = 0;

	/* Begins the reading. */
	digest = NULL;
	failed = cl_digest_new(kind, &digest);
	if (failed != 0) {
		*error = failed;
		return;
	}

	/* The buffer is on the heap: the callers' threads have small stacks. */
	buffer = malloc(DIGEST_CHUNK);
	if (buffer == NULL) {
		cl_digest_free(digest);
		*error = ENOMEM;
		return;
	}

	/* Reads the file in pieces from its start. */
	offset = 0ULL;
	while (offset < size && failed == 0) {
		/* A cancel ends the reading between two pieces. */
		if (cancel != NULL) {
			cancelled = ol_cancel_is_set(cancel);
			if (cancelled != 0) {
				failed = ECANCELED;
				break;
			}
		}

		/* The next piece is bounded by the buffer and by the size. */
		want = DIGEST_CHUNK;
		if (size - offset < (uint64_t)DIGEST_CHUNK)
			want = (size_t)(size - offset);

		/* Reads the piece; a file shorter than its size is damaged. */
		got = pread(descriptor, buffer, want, (off_t)offset);
		if (got < 0) {
			if (errno != EINTR)
				failed = errno;
			continue;
		}
		if (got == 0) {
			failed = EIO;
			break;
		}

		/* Adds the piece. */
		failed = cl_digest_add(digest, buffer, (size_t)got);
		offset += (uint64_t)got;
	}
	free(buffer);

	/* A failed reading gives no answer. */
	if (failed != 0) {
		cl_digest_free(digest);
		*error = failed;
		return;
	}

	/* Writes both answers. */
	failed = cl_digest_end(digest, version, sha256);
	if (failed != 0)
		*error = failed;
}

/* Writes bytes as lowercase hex with a NUL; out holds length * 2 + 1. */
static void
digest_hex(
	const unsigned char *bytes,
	size_t length,
	char *out)
{
	static const char digits[] = "0123456789abcdef";
	size_t index;

	/* Two digits for each byte, high half first. */
	for (index = 0U; index < length; index++) {
		out[index * 2U] = digits[bytes[index] >> 4];
		out[index * 2U + 1U] = digits[bytes[index] & 0x0fU];
	}
	out[length * 2U] = '\0';
}
