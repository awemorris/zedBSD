/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files that validate a module (validate.h) share among themselves:
 * one run over a checked module, refusing and noting, counting the work, and
 * the steps of the validation.
 *
 * Every function that returns an int and not a truth value gives 0, EINVAL
 * after writing the error, or ENOMEM.
 */

#ifndef KEILAND_BROWSER_WGSL_VALIDATE_INTERNAL_H
#define KEILAND_BROWSER_WGSL_VALIDATE_INTERNAL_H

#include "wgsl/validate.h"

/* The work a module may ask for beyond one pass over its nodes. */
#define WGSL_MAX_STEPS		(64U * 1024U * 1024U)

/* What a function does with the memory its pointer parameters and the module's variables give (memory.c). */
#define WGSL_MEMORY_READ	0x01U
#define WGSL_MEMORY_WRITTEN	0x02U

/* One run over a checked module. */
struct wgsl_validator {
	const struct wgsl_checked *checked;
	const struct wgsl_module *module;
	struct wgsl_validated *validated;
	struct wgsl_error *error;
	uint32_t steps;			/* how much of WGSL_MAX_STEPS is used */
	uint8_t *parameter_uses;	/* by node: WGSL_MEMORY_* of a PARAMETER that is a pointer */
};

/* Refusing at a node or at a token, counting work, and noting (validate.c). */
int wgsl_validate_refuse(struct wgsl_validator *validator, uint32_t node, const char *text);
int wgsl_validate_refuse_token(struct wgsl_validator *validator, uint32_t token, const char *text);
int wgsl_validate_steps(struct wgsl_validator *validator, uint32_t count);
int wgsl_validate_note(struct wgsl_validator *validator, uint32_t node, enum wgsl_severity severity, enum wgsl_rule rule, const char *text);

/* The severity and the rule two WORDs name; a severity that is none is refused (validate.c). */
int wgsl_validate_control(struct wgsl_validator *validator, uint32_t severity_word, uint32_t rule_word, enum wgsl_severity *severity, enum wgsl_rule *rule);

/* The steps, in the order they are run. */
int wgsl_flow_validate(struct wgsl_validator *validator);
int wgsl_attributes_validate(struct wgsl_validator *validator);
int wgsl_entries_validate(struct wgsl_validator *validator);
int wgsl_uses_validate(struct wgsl_validator *validator);
int wgsl_memory_validate(struct wgsl_validator *validator);
int wgsl_handles_validate(struct wgsl_validator *validator);

/* Whether the value of an expression of memory is loaded where it stands (memory.c). */
int wgsl_memory_loaded(const struct wgsl_checked *checked, uint32_t node);

/* A group, binding or location: a constant i32 or u32 that is not negative (attribute.c). */
int wgsl_attribute_index(struct wgsl_validator *validator, uint32_t attribute, int64_t *value);

/* The attributes of input and output, and the locations inside one structure (attribute-io.c). */
int wgsl_attribute_io(struct wgsl_validator *validator, uint32_t node, uint32_t type);
int wgsl_attribute_locations(struct wgsl_validator *validator, uint32_t structure);

/* What the stages of the entry points may use, run by the uses step once the places are noted (shader-stage.c). */
int wgsl_stage_validate(struct wgsl_validator *validator);

#endif
