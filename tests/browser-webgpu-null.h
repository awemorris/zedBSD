/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A backend of the WebGPU device layer that touches no GPU: a buffer's
 * contents are kept in memory of the buffer's size, zero at first, and really
 * written and read, a submit only moves the serial on, and any operation can be
 * made to fail.
 */

#ifndef BROWSER_WEBGPU_NULL_H
#define BROWSER_WEBGPU_NULL_H

#include "webgpu/backend.h"
#include "webgpu/copy.h"

#include <stdint.h>

/* The operations that can be made to fail. */
enum null_operation {
	NULL_MAKE,
	NULL_WRITE,
	NULL_WRITE_TEXTURE,
	NULL_SUBMIT,
	NULL_READ,
	NULL_STORE,
	NULL_OPERATION_COUNT
};

/* The state of the backend of one session; it is the session's native. */
struct null_state {
	uint64_t serial;			/* of the last submit */
	uint64_t completed;			/* what the test says has finished */
	uint32_t alive;				/* the natives that exist */
	uint32_t releases;			/* the calls of release */
	uint32_t texture_writes;		/* the calls of write_texture */
	struct webgpu_texture_write written;	/* the last one */
	uint32_t makes;				/* the calls of make */
	uint32_t countdown[NULL_OPERATION_COUNT];	/* the call of each that fails next; 0 for none */
	int error[NULL_OPERATION_COUNT];	/* what it fails with */
};

extern const struct webgpu_backend null_backend;

void null_init(struct null_state *null);
void null_complete(struct null_state *null, uint64_t serial);
void null_fail(struct null_state *null, enum null_operation operation, uint32_t nth, int error);

#endif
