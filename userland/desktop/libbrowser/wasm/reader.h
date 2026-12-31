/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a module's bytes in order: the numbers (LEB128), runs of bytes,
 * names and value types.  Every read stays inside the range the reader was
 * given, and the first thing that goes wrong is kept with its place.
 *
 * Fallible functions return 0 or EINVAL.
 */

#ifndef KEILAND_BROWSER_WASM_READER_H
#define KEILAND_BROWSER_WASM_READER_H

#include "userland/desktop/portable.h"

#include "wasm/module.h"

#include <stdint.h>

/* A place in a module's bytes; the first thing that goes wrong is kept in error, and every read after it fails. */
struct wasm_reader {
	const uint8_t *bytes;
	uint32_t at;
	uint32_t end;
	int failed;
	struct wasm_error *error;
};

int wasm_read_byte(struct wasm_reader *reader, uint8_t *value);
int wasm_read_u32(struct wasm_reader *reader, uint32_t *value, const char *what);
int wasm_read_s32(struct wasm_reader *reader, int32_t *value);
int wasm_read_s33(struct wasm_reader *reader, int64_t *value);
int wasm_read_s64(struct wasm_reader *reader, int64_t *value);
int wasm_read_span(struct wasm_reader *reader, uint32_t length, struct wasm_span *span);
int wasm_read_name(struct wasm_reader *reader, struct wasm_span *name);
int wasm_read_type(struct wasm_reader *reader, uint8_t *type);
int wasm_type_is_reference(uint8_t type);	/* funcref, externref or exnref */
int wasm_reader_fail(struct wasm_reader *reader, uint32_t offset, const char *format, ...) PORTABLE_PRINTF(3, 4);

#endif
