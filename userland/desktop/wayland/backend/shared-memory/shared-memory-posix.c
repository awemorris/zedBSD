/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared memory pools and stand-in pages on POSIX systems (zedBSD and
 * FreeBSD; keiland-backend.h).
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

/* The names tried for the stand-in object, when earlier ones are taken. */
#define SHM_NAME_TRIES		16

/*
 * Tells whether a client's regular file may be mapped for reading rows whose
 * lost pages are replaced one by one.
 */
int
kl_backend_shared_memory_check(
	int descriptor)
{
	/* Regular readable files on POSIX systems need no further check. */
	(void)descriptor;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a shared object without a name, closed on exec, of size bytes of
 * zeros whose memory is taken now, and that can be mapped shared.
 */
int
kl_backend_shared_memory_zeros(
	size_t size,
	int *descriptor)
{
	char name[64];
	unsigned char *zeros;
	void *trial;
	ssize_t written;
	int attempt;
	int created;
	int status;
	int error;

	/* Refuses an empty object or a missing output pointer. */
	if (size == 0U || descriptor == NULL)
		return EINVAL;

	/* A name that is already taken is left alone, and the next number tried. */
	created = -1;
	for (attempt = 0; attempt < SHM_NAME_TRIES; attempt++) {
		/* A name of this process. */
		(void)snprintf(name, sizeof(name), "/kwl-shm-page-%ld-%d", (long)getpid(), attempt);
		created = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (created >= 0 || errno != EEXIST)
			break;
	}

	/* Reports why no object could be created. */
	if (created < 0)
		return errno;

	/* The object made keeps no name. */
	(void)shm_unlink(name);
	(void)fcntl(created, F_SETFD, FD_CLOEXEC);

	/* Its size. */
	status = ftruncate(created, (off_t)size);
	if (status != 0) {
		error = errno;
		close(created);
		return error;
	}

	/* The zeros. */
	zeros = calloc(1, size);
	if (zeros == NULL) {
		close(created);
		return ENOMEM;
	}

	/* Written whole, so that its memory is held from now on. */
	written = write(created, zeros, size);
	error = errno;
	free(zeros);

	/* A write that stopped short tells no error of its own: there is no room. */
	if (written >= 0 && written != (ssize_t)size)
		error = ENOSPC;

	/* The object is of no use unless it is whole. */
	if (written != (ssize_t)size) {
		close(created);
		return error;
	}

	/* It can be mapped as the handler will map it. */
	trial = mmap(NULL, size, PROT_READ, MAP_SHARED, created, 0);
	if (trial == MAP_FAILED) {
		error = errno;
		close(created);
		return error;
	}
	(void)munmap(trial, size);

	/* Succeeded: hands the completed descriptor to the caller. */
	*descriptor = created;
	return 0;
}
