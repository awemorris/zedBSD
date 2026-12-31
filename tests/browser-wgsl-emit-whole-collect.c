/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linked into the host tests of the check and the validation of WGSL with
 * --wrap=wgsl_module_read, this keeps each different source they read, so that
 * the translation's test can translate every one that is correct
 * (tests/browser-wgsl-emit-host-test.sh).
 *
 * WGSL_COLLECT_DIR names the directory the sources are written into, one file
 * each, named by a hash of the bytes; a program writes at most
 * COLLECT_MOST files and leaves out sources longer than COLLECT_LONGEST.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "wgsl/tree.h"

/* The most sources one program keeps, and the longest kept. */
#define COLLECT_MOST		3000U
#define COLLECT_LONGEST		(32U * 1024U)

/* The most characters of a path. */
#define COLLECT_PATH		1024U

int __real_wgsl_module_read(const char *source, size_t length, struct wgsl_module **module, struct wgsl_error *error);
int __wrap_wgsl_module_read(const char *source, size_t length, struct wgsl_module **module, struct wgsl_error *error);

static void collect_keep(const char *source, size_t length);

/* How many sources were written. */
static unsigned collect_count;

/*
 * Keeps the source, then reads it as the reader does.
 */
int
__wrap_wgsl_module_read(
	const char *source,
	size_t length,
	struct wgsl_module **module,
	struct wgsl_error *error)
{
	int status;

	/* Before the read, so that a source it refuses is kept too. */
	collect_keep(source, length);
	status = __real_wgsl_module_read(source, length, module, error);

	/* Succeeded or not: what the reader said. */
	return status;
}

/* Writes a source into the directory once, under a hash of its bytes. */
static void
collect_keep(
	const char *source,
	size_t length)
{
	const char *directory;
	char path[COLLECT_PATH];
	FILE *file;
	uint64_t hash;
	size_t index;

	/* A source too long, or too many kept, is left out. */
	directory = getenv("WGSL_COLLECT_DIR");
	if (directory == NULL || length > COLLECT_LONGEST || collect_count >= COLLECT_MOST)
		return;

	/* The hash of the bytes (FNV-1a). */
	hash = 0xcbf29ce484222325ULL;
	for (index = 0U; index < length; index++) {
		hash ^= (unsigned char)source[index];
		hash *= 0x100000001b3ULL;
	}

	/* A file already there is the same source. */
	(void)snprintf(path, sizeof(path), "%s/%016llx.wgsl", directory, (unsigned long long)hash);
	file = fopen(path, "rb");
	if (file != NULL) {
		(void)fclose(file);
		return;
	}
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	(void)fwrite(source, 1U, length, file);
	(void)fclose(file);
	collect_count++;
}
