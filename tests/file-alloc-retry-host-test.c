/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks how a full table of open file descriptions gives back the page
 * cache's idle handles before it reports that it is full
 * (src/kern/vfs/file-alloc-retry.h).
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu99 -O1 -g -Wall -Wextra -Werror -Isrc/kern/vfs \
 *      tests/file-alloc-retry-host-test.c -o build/tmp/file-alloc-retry-host-test
 *   build/tmp/file-alloc-retry-host-test
 *
 * The last line is "file-alloc-retry-host-test: PASS".
 */

#include "file-alloc-retry.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

/* A stand-in description the stubs hand out. */
static char description;

/* How many handles the page cache holds, how many attempts and evictions were made, and how many handles must go before the table has room. */
static unsigned cached_handles;
static unsigned alloc_calls;
static unsigned evict_calls;
static unsigned handles_needed;
static unsigned freed;

static struct file *
fake_alloc(void)
{
	alloc_calls++;
	if (freed >= handles_needed)
		return (struct file *)&description;
	return NULL;
}

static int
fake_evict(struct mount *mount)
{
	CHECK(mount == NULL);
	evict_calls++;
	if (cached_handles == 0)
		return 0;
	cached_handles--;
	freed++;
	return 1;
}

static void
setup(unsigned cached, unsigned needed)
{
	cached_handles = cached;
	handles_needed = needed;
	alloc_calls = 0;
	evict_calls = 0;
	freed = 0;
}

int
main(void)
{
	struct file *file;

	/* A table with room does not touch the page cache. */
	setup(5, 0);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file != NULL);
	CHECK(alloc_calls == 1 && evict_calls == 0);

	/* A full table gets room after one handle is given back. */
	setup(5, 1);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file != NULL);
	CHECK(alloc_calls == 2 && evict_calls == 1);

	/* Or after several. */
	setup(5, 4);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file != NULL);
	CHECK(alloc_calls == 5 && evict_calls == 4);

	/* When the page cache has nothing to give the table stays full, and the asking stops. */
	setup(2, 5);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file == NULL);
	CHECK(evict_calls == 3);
	CHECK(freed == 2);
	CHECK(alloc_calls == 3);

	/* No more handles are given back than the limit allows. */
	setup(100, 100);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file == NULL);
	CHECK(evict_calls == 8);
	CHECK(freed == 8);
	CHECK(alloc_calls == 9);

	/* A limit that is just enough succeeds on the last attempt. */
	setup(100, 8);
	file = file_alloc_retry(fake_alloc, fake_evict, 8);
	CHECK(file != NULL);
	CHECK(evict_calls == 8);

	/* A limit of zero gives nothing back. */
	setup(100, 1);
	file = file_alloc_retry(fake_alloc, fake_evict, 0);
	CHECK(file == NULL);
	CHECK(evict_calls == 0 && alloc_calls == 1);

	/* A kernel without the page cache tries once. */
	setup(100, 1);
	file = file_alloc_retry(fake_alloc, NULL, 8);
	CHECK(file == NULL);
	CHECK(alloc_calls == 1);

	printf("file-alloc-retry-host-test: PASS\n");
	return 0;
}
