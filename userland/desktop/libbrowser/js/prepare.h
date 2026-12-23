/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Classic scripts decoded, parsed and given their scopes on a parse thread.
 *
 * That part of making a script's code touches no heap, so it runs as a job
 * (base/job.h) while the page's thread does something else.  The page's
 * thread later makes the code from the result (js_prepare_compile), at the
 * very place it would have parsed the script.
 *
 * A prepared script has one holder at a time, which lets it go once with
 * js_prepare_drop, whether it was compiled or not; a function it is passed
 * to only borrows it.
 */

#ifndef KEILAND_BROWSER_JS_PREPARE_H
#define KEILAND_BROWSER_JS_PREPARE_H

#include "js/js.h"

#include <stddef.h>

struct vm_function;
struct vm_realm;

/* A script being prepared, or prepared (prepare.c). */
struct js_prepared;

/*
 * What the holder of a script being prepared is told, each NULL for nothing,
 * with context.
 *
 * ended says that a parse thread has prepared the script, and is called as a
 * job's is (base/job.h): on that thread, under a lock, and not once the
 * script was let go.  reclaim says that the memory ran out for the script and
 * that it is to be prepared once more: the holder lets go what it can do
 * without.  It is called on the thread that compiles the script.
 */
struct js_prepare_calls {
	void (*ended)(void *context);
	void (*reclaim)(void *context);
	void *context;
};

int js_prepare_start(const unsigned char *bytes, size_t length, int encoding, const struct js_prepare_calls *calls, struct js_prepared **prepared);
int js_prepare_thread_free(void);
void js_prepare_hurry(struct js_prepared *prepared);
int js_prepare_queued(struct js_prepared *prepared);
int js_prepare_done(struct js_prepared *prepared);
int js_prepare_matches(const struct js_prepared *prepared, int encoding);
int js_prepare_compile(struct vm_realm *realm, struct js_prepared *prepared, struct vm_function **function, struct js_syntax_error *error);
void js_prepare_drop(struct js_prepared *prepared);

#endif
