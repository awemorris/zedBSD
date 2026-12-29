/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared memory pools and stand-in pages on Linux (keiland-backend.h).
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/vfs.h>
#include <unistd.h>

/*
 * Tells whether a client's regular file may be mapped for reading rows whose
 * lost pages are replaced one by one.
 */
int
kl_backend_shared_memory_check(
	int descriptor)
{
	struct statfs filesystem;
	int result;

	/* Which file system holds it. */
	result = fstatfs(descriptor, &filesystem);
	if (result != 0)
		return errno;

	/* A file of huge pages is not taken: the stand-in pages cannot be put in the middle of one. */
	if ((uint32_t)filesystem.f_type == (uint32_t)HUGETLBFS_MAGIC)
		return EINVAL;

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
	unsigned char *zeros;
	void *trial;
	ssize_t written;
	int created;
	int status;
	int error;

	/* Refuses an empty object or a missing output pointer. */
	if (size == 0U || descriptor == NULL)
		return EINVAL;

	/* The object, with no name left behind. */
	created = memfd_create("kwl-shm-page", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (created < 0)
		return errno;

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

	/* No size or byte of it changes again. */
	status = fcntl(created, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
	if (status != 0) {
		error = errno;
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
