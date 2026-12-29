/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Triggers one fatal ending path of the compiler library so two builds
 * can be compared on how they report and terminate on it.
 */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"

/*
 * Runs the requested fatal ending path: internal, memory or length.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_diag diag;
	struct zc_buf buf;
	void *block;
	int different;

	/* Requires exactly one ending mode name. */
	if (argc != 2) {
		fprintf(stderr, "usage: ending internal|memory|length\n");

		/* Reports missing or extra arguments. */
		return 1;
	}

	/* Fixes the program name that fatal messages report. */
	zc_diag_init(&diag, "cc", NULL);

	/* Aborts through the internal-error path with a fixed location and text. */
	different = strcmp(argv[1], "internal");
	if (different == 0) {
		zc_internal_error("ending.c", 7, "asked for");

		/* Reports an internal-error call that returned instead of aborting. */
		return 1;
	}

	/* Exhausts memory through a request larger than any address space holds. */
	different = strcmp(argv[1], "memory");
	if (different == 0) {
		block = zc_xmalloc((size_t)-1 / 4);
		free(block);

		/* Reports an allocation that returned instead of exiting. */
		return 1;
	}

	/* Overflows a growable buffer's length by appending one byte at its limit. */
	different = strcmp(argv[1], "length");
	if (different == 0) {
		zc_buf_init(&buf);
		buf.length = (size_t)-1;
		zc_buf_putc(&buf, 0);
		zc_buf_free(&buf);

		/* Reports a buffer append that returned instead of exiting. */
		return 1;
	}

	/* Refuses an unrecognized ending mode name. */
	fprintf(stderr, "ending: unknown mode %s\n", argv[1]);

	/* Reports that no fatal ending ran. */
	return 1;
}
