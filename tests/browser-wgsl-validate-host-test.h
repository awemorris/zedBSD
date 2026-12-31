/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the cases of the validation of a WGSL module (libbrowser/wgsl/
 * validate.h) share: counting the checks, accepting, refusing and noting a
 * source, opening what a validation found, timing a large source and failing
 * each allocation.
 */

#ifndef KEILAND_BROWSER_TESTS_WGSL_VALIDATE_HOST_TEST_H
#define KEILAND_BROWSER_TESTS_WGSL_VALIDATE_HOST_TEST_H

#include <stddef.h>

#include "wgsl/validate.h"

/* The most bytes of a source a case builds. */
#define VALIDATE_SOURCE_SIZE	4096U
#define VALIDATE_LARGE_SIZE	(1024U * 1024U)

/* Counting a check and telling one that does not hold. */
void check(int condition, const char *what, const char *detail);

/* A source accepted with no notice, refused at its middle part, or accepted with one notice there. */
void validate_good(const char *label, const char *source);
void validate_bad(const char *label, const char *before, const char *at, const char *after, const char *text);
void validate_noted(const char *label, const char *before, const char *at, const char *after, enum wgsl_severity severity, const char *text);

/* What a validation found, for a case that looks into it; 0 when all of the reading, checking and validating succeed. */
int validate_open(const char *source, struct wgsl_module **module, struct wgsl_checked **checked, struct wgsl_validated **validated);
void validate_close(struct wgsl_module *module, struct wgsl_checked *checked, struct wgsl_validated *validated);

/* A large source on a 1 MiB stack, and each allocation of a validation failed once. */
void validate_large(const char *label, const char *source, size_t length);
void validate_allocations(const char *label, const char *source);

/* The cases of one group of rules each. */
void validate_flow_cases(void);
void validate_attribute_cases(void);
void validate_uses_cases(void);
void validate_entry_cases(void);
void validate_alias_cases(void);
void validate_uniform_cases(void);
void validate_uniform_flow_cases(void);

/* Failing the allocation so many allocations ahead (0 for none). */
void validate_fail_allocation(long which);

/* The uniformity analysis on what a validation found (browser-wgsl-validate-uniform-run.c). */
struct wgsl_validator;
int validate_uniform_begin(struct wgsl_validator *validator, const struct wgsl_checked *checked, struct wgsl_validated *validated, struct wgsl_error *error);
void validate_uniform_end(struct wgsl_validator *validator);
int validate_uniform_step(const struct wgsl_checked *checked, struct wgsl_validated *validated, struct wgsl_error *error);

#endif
