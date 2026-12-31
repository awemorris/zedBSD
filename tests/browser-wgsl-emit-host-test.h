/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the case files of the translation's host test use
 * (tests/browser-wgsl-emit-host-test.sh).  Every module goes to spirv-val and
 * to the GPU drivers' front ends; the cases then run it on lavapipe
 * (browser-wgsl-emit-device.h) when the host has it.
 */

#ifndef BROWSER_WGSL_EMIT_HOST_TEST_H
#define BROWSER_WGSL_EMIT_HOST_TEST_H

#include "browser-wgsl-emit-device.h"
#include "browser-wgsl-emit-front.h"

/* Counts one check; a failed one prints its name and what was seen. */
void emit_check(const char *name, int passed, const char *detail);

/* Lets the next module's front ends refuse it with this reason (they need not). */
void emit_driver_refuses(const char *reason);

/*
 * Keeps a module for spirv-val and reads it with every driver's front end;
 * 1 when they all take it (or refuse it only for an allowed reason).
 */
int emit_module(const char *name, const uint32_t *words, size_t count, int stage);

/* The module of this name that glslc made for the test, or NULL (counted as a failed check). */
const uint32_t *emit_load(const char *name, size_t *count);

/* Whether lavapipe is there to run modules; a case that runs one asks this first. */
int emit_with_device(void);

/* The case files; each bundle adds its own. */
void emit_tools_cases(void);

#endif
