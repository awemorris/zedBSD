/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the declarations and expressions of a WGSL module mean: the type each
 * written type names, the type of each declaration and expression, when the
 * value of an expression is known and what it is, and whether the module may
 * be so.
 *
 * The names are resolved first (names.h), and the declarations are then taken
 * in the order in which each comes after all it depends on, so a type a
 * declaration names is known before it is used.
 */

#ifndef KEILAND_BROWSER_WGSL_CHECK_H
#define KEILAND_BROWSER_WGSL_CHECK_H

#include <stdint.h>

#include "wgsl/names.h"
#include "wgsl/type.h"
#include "wgsl/value.h"

/* When the value of an expression is known; NONE is a node that is not a value. */
enum wgsl_stage {
	WGSL_STAGE_NONE,
	WGSL_STAGE_CONST,
	WGSL_STAGE_OVERRIDE,
	WGSL_STAGE_RUNTIME,
	WGSL_STAGE_UNKNOWN
};

/* What a module means, as far as it has been worked out.  It never changes once made, so any thread may use it. */
struct wgsl_checked {
	const struct wgsl_module *module;	/* it must live as long as this */
	struct wgsl_names names;
	struct wgsl_types types;
	uint32_t *node_types;			/* by node: a declaration's or expression's type, or the type a NAME names; 0 when none */
	uint8_t *node_stages;			/* by node: enum wgsl_stage */
	uint32_t *node_uses;			/* by node: the type its parent takes it as, or 0 */
	uint32_t *node_constants;		/* by node: its value's number in values, or 0 */
	struct wgsl_values values;
};

/* Working out a module's declarations (declare.c). */
int wgsl_module_check(const struct wgsl_module *module, struct wgsl_checked **checked, struct wgsl_error *error);
void wgsl_checked_free(struct wgsl_checked *checked);

#endif
