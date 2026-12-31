/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linked into remotefiles in tests/remote-command-host-test.sh: every block the
 * command gives back to the heap is looked through for the password of the
 * test, and a block that still holds it is said on stderr, which the test
 * reads.
 */

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PASSWORD	"swordfish"

void __real_free(void *block);
void __wrap_free(void *block);
void *__wrap_realloc(void *block, size_t size);

/* Says once for each block that the password stayed in it. */
static void
look(
	const void *block)
{
	static const char said[] = "secret left in a freed block\n";
	ssize_t written;
	size_t size;
	void *found;

	if (block == NULL)
		return;
	size = malloc_usable_size((void *)block);
	found = memmem(block, size, PASSWORD, strlen(PASSWORD));
	if (found != NULL) {
		written = write(2, said, sizeof(said) - 1U);
		(void)written;
	}
}

void
__wrap_free(
	void *block)
{
	look(block);
	__real_free(block);
}

/* A block is always moved, so that what it held is looked through. */
void *
__wrap_realloc(
	void *block,
	size_t size)
{
	void *moved;
	size_t old;

	moved = malloc(size);
	if (moved == NULL || block == NULL)
		return moved;
	old = malloc_usable_size(block);
	memcpy(moved, block, old < size ? old : size);
	__wrap_free(block);
	return moved;
}
