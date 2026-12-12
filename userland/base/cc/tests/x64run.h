/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loads an x86_64 object the tools made into executable host memory and
 * runs its functions on an x86_64 host, so that generated code can be
 * compared with the IR interpreter.  Calls to host functions go through
 * one stub per import.
 */

#ifndef ZCC_TESTS_X64RUN_H
#define ZCC_TESTS_X64RUN_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_obj.h"

/*
 * A host function the loaded code may call by name.
 */
struct x64run_import {
	const char *name;
	void *address;
};

/*
 * An object loaded into executable host memory.
 */
struct x64run_image {
	unsigned char *base;		/* mmap'd, page aligned */
	size_t size;
	uint64_t *section_address;	/* per zc_obj section */
	void **got;			/* GOT slots made for GOTPCREL references */
	size_t got_count;
};

/*
 * Loads obj, resolving undefined symbols from imports: 0, or -1 with
 * message filled.
 */
int x64run_load(const struct zc_obj *obj, const struct x64run_import *imports, size_t import_count, struct x64run_image *image, char *message, size_t message_size);

/*
 * Returns the host address of the defined symbol name, or NULL.
 */
void *x64run_symbol(const struct x64run_image *image, const struct zc_obj *obj, const char *name);

/*
 * Unmaps a loaded image.
 */
void x64run_unload(struct x64run_image *image);

#endif
