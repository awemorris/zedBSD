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

#include "wgsl/emit.h"

/* Counts one check; a failed one prints its name and what was seen. */
void emit_check(const char *name, int passed, const char *detail);

/* Lets the next module's front ends refuse it with this reason (they need not). */
void emit_driver_refuses(const char *reason);

/* As emit_driver_refuses, only for one driver (see browser-wgsl-emit-front.h). */
void emit_driver_refuses_by(const char *driver, const char *reason);

/*
 * Keeps a module for spirv-val and reads it with every driver's front end;
 * 1 when they all take it (or refuse it only for an allowed reason).
 */
int emit_module(const char *name, const uint32_t *words, size_t count, int stage);

/* The module of this name that glslc made for the test, or NULL (counted as a failed check). */
const uint32_t *emit_load(const char *name, size_t *count);

/* Whether lavapipe is there to run modules; a case that runs one asks this first. */
int emit_with_device(void);

/* A value the next translation gives the override of this name; a translation takes all given since the last. */
void emit_setting(const char *name, double value);

/*
 * Translates the entry point of this name of a source (NULL: the first), after
 * failing each of the translation's allocations once; 1 when translated, the
 * words the caller's to release with wgsl_emitted_release.
 */
int emit_words(const char *name, const char *source, const char *entry, uint32_t flags, struct wgsl_emitted *emitted);

/* The seconds the last translation took, the one with no allocation failing. */
double emit_seconds(void);

/* Translates an entry point and reads it as emit_module does; 1 when it passed. */
int emit_only(const char *name, const char *source, const char *entry);

/* A source that reads, checks and validates, whose first entry point wgsl_emit refuses with this status and text. */
void emit_refused(const char *name, const char *source, int status, const char *text);

/*
 * Runs the compute entry "main" once, with the input words at @group(0)
 * @binding(0) (read) and the output at @binding(1) (read_write), starting at
 * zero; the output words are compared.
 */
void emit_run(const char *name, const char *source, const uint32_t *input, uint32_t input_words, const uint32_t *expected, uint32_t expected_words);

/* As emit_run, the output read as f32 and compared within an absolute or relative difference. */
void emit_run_near(const char *name, const char *source, const uint32_t *input, uint32_t input_words, const float *expected, uint32_t expected_words, float tolerance);

/*
 * Translates the entry points "vs" and "fs" and draws the picture with them
 * (the vertex shader writes a point size when the picture draws points); 1
 * when drawn.  An allowance of emit_driver_refuses applies to the fragment
 * module, which is read first.
 */
int emit_draw(const char *name, const char *source, struct emit_picture *picture);

/* The case files; each bundle adds its own. */
void emit_tools_cases(void);
void emit_core_cases(void);
void emit_memory_cases(void);
void emit_operator_cases(void);
void emit_number_cases(void);
void emit_pack_cases(void);
void emit_call_cases(void);
void emit_value_cases(void);
void emit_flow_cases(void);
void emit_sync_cases(void);
void emit_override_cases(void);
void emit_sample_cases(void);
void emit_texel_cases(void);
void emit_whole_cases(void);

/* Keeps a module in the directory spirv-val reads, under a name. */
void emit_keep(const char *name, const uint32_t *words, size_t count);

/*
 * Gives each translation the places wgsl_emit_bindings numbers, not those of
 * the source's attributes, while the sample cases ask for it.
 */
void emit_list_bindings(int listed);

/* Marks every loop as one that waits, while the flow cases ask for it (called by the marking of the effects). */
struct wgsl_emitter;
void emit_flow_mark(struct wgsl_emitter *emitter);

#endif
