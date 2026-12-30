/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the declarations of a WGSL module mean: the type each written type
 * names, the type of each declaration and the values of the constants whose
 * integer values are known, and whether the declarations may be so.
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

/* A constant whose value is known: its type (which may be abstract) and the value. */
struct wgsl_constant {
	uint32_t type;
	union {
		int64_t integer;
		double number;
	} value;
};

/* What a module means, as far as it has been worked out.  It never changes once made, so any thread may use it. */
struct wgsl_checked {
	const struct wgsl_module *module;	/* it must live as long as this */
	struct wgsl_names names;
	struct wgsl_types types;
	uint32_t *node_types;			/* by node: a declaration's type, or the type a NAME names; 0 when none */
	uint32_t *node_constants;		/* by node: a CONST's value in constants; 0 when it is not known */
	struct wgsl_constant *constants;	/* from 1 */
	uint32_t constant_count;		/* how many there are, the 0 not counted */
};

/* Working out a module's declarations (declare.c). */
int wgsl_module_check(const struct wgsl_module *module, struct wgsl_checked **checked, struct wgsl_error *error);
void wgsl_checked_free(struct wgsl_checked *checked);

#endif
