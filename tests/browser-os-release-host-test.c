/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that a block whose unmapping fails is unmapped by a later release:
 * the layer's file is built with munmap named test_munmap, which fails when
 * told to and counts the bytes given back.
 */

#include "base/os-system.h"

#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>

#define BLOCK	(64U * 1024U)

int test_munmap(void *memory, size_t size);

static int refusals;
static size_t returned;

/* Unmaps, or refuses as a system short of memory does. */
int
test_munmap(
	void *memory,
	size_t size)
{
	int status;

	if (refusals > 0) {
		refusals--;
		errno = ENOMEM;
		return -1;
	}
	status = munmap(memory, size);
	if (status == 0)
		returned += size;
	return status;
}

/* Releases count new blocks, refused so many times, and returns the bytes given back by then. */
static size_t
release(
	int count,
	int refused)
{
	void *block;
	int index;

	refusals = refused;
	for (index = 0; index < count; index++) {
		if (wb_os_reserve(BLOCK, &block) != 0)
			return 0;
		wb_os_release(block, BLOCK);
	}
	return returned;
}

int
main(void)
{
	size_t bytes;

	/* Three refused blocks go with the next one. */
	bytes = release(3, 3);
	if (bytes != 0) {
		printf("FAIL refused: %zu\n", bytes);
		return 1;
	}
	bytes = release(1, 0);
	if (bytes != 4U * BLOCK) {
		printf("FAIL tried again: %zu\n", bytes);
		return 1;
	}

	/* More than are remembered: those that are go, the others do not harm. */
	bytes = release(80, 80);
	bytes = release(1, 0);
	if (bytes != (4U + 64U + 1U) * BLOCK) {
		printf("FAIL many: %zu\n", bytes);
		return 1;
	}

	/* Nothing is left to be tried again. */
	bytes = release(1, 0);
	if (bytes != (4U + 64U + 2U) * BLOCK) {
		printf("FAIL after: %zu\n", bytes);
		return 1;
	}
	return 0;
}
