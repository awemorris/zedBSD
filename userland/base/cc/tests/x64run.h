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
 * The thread-local storage of an object loaded with x64run_load_tls.
 *
 * The caller owns an area of static thread-local storage in the host
 * program (the same offset from the thread pointer in every thread: the
 * static TLS of the host executable, not of a library loaded with dlopen) and
 * gives its place; the loader puts the object's TLS block at the start of
 * that area and reports the block's initial image, which the caller copies
 * into each thread's area (and zeroes the rest of the block) before the
 * thread first runs the object's code.
 */
struct x64run_tls {
	int64_t area_offset;		/* in: the area's address minus the thread pointer, in every thread */
	size_t area_size;		/* in: the area's size in bytes */
	unsigned area_align;		/* in: the area's alignment, a power of two */
	const unsigned char *init;	/* out: the initial image of .tdata (in the loaded image); NULL when the object has none */
	size_t init_size;		/* out: the size of .tdata */
	size_t block_size;		/* out: the size of the whole block (.tdata and .tbss, each at its alignment) */
};

/*
 * Loads obj as x64run_load does, and also binds its local-exec references
 * to thread-local storage (R_X86_64_TPOFF32) to tls->area_offset plus the
 * variable's offset in the object's TLS block: 0, or -1 with message
 * filled.
 *
 * tls->area_offset, area_size and area_align are read; init, init_size
 * and block_size are written on success.  It fails when the block does not
 * fit in the area, when a section of the block needs a stronger alignment
 * than area_align, when a bound value does not fit in a signed 32-bit
 * field, and on any other TLS relocation (general dynamic,
 * initial exec), which a one-object program built for local exec does not
 * have.
 *
 * Values referenced: [X64] the TLS relocations of the x86-64 psABI
 * (R_X86_64_TPOFF32: the offset of the symbol from the thread pointer).
 */
int x64run_load_tls(const struct zc_obj *obj, const struct x64run_import *imports, size_t import_count, struct x64run_tls *tls, struct x64run_image *image, char *message, size_t message_size);

/*
 * Returns the host address of the defined symbol name, or NULL.
 */
void *x64run_symbol(const struct x64run_image *image, const struct zc_obj *obj, const char *name);

/*
 * Unmaps a loaded image.
 */
void x64run_unload(struct x64run_image *image);

#endif
