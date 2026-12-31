/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiling of a module away from the thread that asks for it: the
 * reading of its bytes, the checking of its functions and the numbering of
 * its types, on a parse thread (base/job.h).
 *
 * Nothing here knows a heap, a realm or a window.  The one who makes a
 * compiling starts it, learns that it is done, takes what it came to and
 * lets it go, all on its own thread.
 */

#ifndef KEILAND_BROWSER_WASM_COMPILE_JOB_H
#define KEILAND_BROWSER_WASM_COMPILE_JOB_H

#include "wasm/instance.h"

#include <stddef.h>
#include <stdint.h>

/* The bytes that may wait to be compiled at once, in the process. */
#define WASM_COMPILING_MAX_64	(256U * 1024U * 1024U)
#define WASM_COMPILING_MAX_32	(64U * 1024U * 1024U)

/* One module being compiled; its bytes count against the limit until it goes. */
struct wasm_compiling;

/*
 * Makes the compiling of a module from a copy of bytes: 0, E2BIG when too
 * many bytes wait already, or ENOMEM.  Any thread.
 */
int wasm_compiling_new(const uint8_t *bytes, size_t length, struct wasm_compiling **compiling);

/*
 * Starts it.  wake is told, with host, once it is done: on a parse thread and
 * under the lock of the jobs, or at once on this one when no thread takes it.
 */
void wasm_compiling_start(struct wasm_compiling *compiling, void (*wake)(void *host), void *host);

/* The place of its end among the ends of all, counted from 1, or 0 while it goes on. */
uint64_t wasm_compiling_done(const struct wasm_compiling *compiling);

/*
 * What a done one came to: 0 with a use of the module, which is the caller's
 * from then on; EINVAL with the error of bytes that are no module; or an
 * errno.
 */
int wasm_compiling_take(struct wasm_compiling *compiling, struct wasm_shared_module **shared, struct wasm_error *error);

/* Lets go of one, done or not, without a wait. */
void wasm_compiling_drop(struct wasm_compiling *compiling);

#endif
