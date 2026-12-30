/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files that check the declarations of a module (check.h) share
 * among themselves: one run over a module, the types its NAMEs name and the
 * integer constants.
 *
 * Every function that returns an int and not a truth value gives 0, EINVAL
 * after writing the error, or ENOMEM.
 */

#ifndef KEILAND_BROWSER_WGSL_CHECK_INTERNAL_H
#define KEILAND_BROWSER_WGSL_CHECK_INTERNAL_H

#include "wgsl/check.h"
#include "base/base.h"

/* One run over a module's declarations. */
struct wgsl_checker {
	struct wgsl_checked *checked;
	struct wgsl_error *error;
	uint32_t *member_marks;		/* by symbol: the last STRUCT node with a member of this name, or 0 */
	struct wb_vector members;	/* struct wgsl_member: the members of the structure being made */
};

/* Refusing at a node, and turning a refusal of the type table into one at a node (declare.c). */
int wgsl_check_refuse(struct wgsl_checker *checker, uint32_t node, const char *text);
int wgsl_check_made(struct wgsl_checker *checker, uint32_t node, int status, const char *why);

/* The types NAME nodes name, and the enumerants of template lists (type-name.c). */
int wgsl_type_name(struct wgsl_checker *checker, uint32_t node);
int wgsl_type_required(struct wgsl_checker *checker, uint32_t node, uint32_t *type);
int wgsl_type_enumerant(struct wgsl_checker *checker, uint32_t node, uint32_t first, uint32_t last, const char *text, uint32_t *number);

/* The integer constants (constant.c): a node that is one known so far, one that must be an i32 or u32, and noting a CONST's value. */
int wgsl_constant_integer(const struct wgsl_checker *checker, uint32_t node, struct wgsl_constant *constant);
int wgsl_constant_required(struct wgsl_checker *checker, uint32_t node, int64_t *value);
void wgsl_constant_declare(struct wgsl_checker *checker, uint32_t node);

#endif
