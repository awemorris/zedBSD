/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the uniformity analysis (libbrowser/wgsl/uniform.h) on a module the
 * other steps of the validation have let through, for the cases of the
 * analysis and the fuzz function.
 *
 * The analysis needs what the functions do with their pointer parameters,
 * which the validation frees; the step of the memory is therefore run again on
 * the result.
 */

#include "wgsl/validate-internal.h"
#include "wgsl/uniform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int validate_uniform_begin(struct wgsl_validator *validator, const struct wgsl_checked *checked, struct wgsl_validated *validated, struct wgsl_error *error);
void validate_uniform_end(struct wgsl_validator *validator);
int validate_uniform_step(const struct wgsl_checked *checked, struct wgsl_validated *validated, struct wgsl_error *error);

/* Makes a validator whose memory step has run, which validate_uniform_end frees. */
int
validate_uniform_begin(
	struct wgsl_validator *validator,
	const struct wgsl_checked *checked,
	struct wgsl_validated *validated,
	struct wgsl_error *error)
{
	int status;

	/* A validator over the result. */
	memset(validator, 0, sizeof(*validator));
	validator->checked = checked;
	validator->module = checked->module;
	validator->validated = validated;
	validator->error = error;

	/* The memory step makes its arrays anew. */
	free(validated->roots);
	validated->roots = NULL;
	free(validated->wholes);
	validated->wholes = NULL;
	wb_vector_clear(&validated->writes);
	status = wgsl_memory_validate(validator);
	if (status != 0)
		return status;

	/* Succeeded: the analysis may run. */
	return 0;
}

/* Frees what the validator owns. */
void
validate_uniform_end(
	struct wgsl_validator *validator)
{
	free(validator->parameter_uses);
	validator->parameter_uses = NULL;
}

/* Runs the analysis on a validated module. */
int
validate_uniform_step(
	const struct wgsl_checked *checked,
	struct wgsl_validated *validated,
	struct wgsl_error *error)
{
	struct wgsl_validator validator;
	int status;

	/* The memory step, then the analysis. */
	status = validate_uniform_begin(&validator, checked, validated, error);
	if (status == 0)
		status = wgsl_uniform_validate(&validator);
	validate_uniform_end(&validator);

	/* Succeeded or not: the status of the analysis. */
	return status;
}
