/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of the built-in functions of WGSL that may be called in a
 * constant expression: the logical, numeric, packing and unpacking ones.
 *
 * A call is given as the number of the function (enum wgsl_predeclared,
 * names.h) and the scalars of its arguments, and gives the scalars of its
 * result or the reason the shader is refused.  The arguments are the ones the
 * type rules have already chosen and converted: the code here knows no tree,
 * no type table and no value table.  Each operation of a formula is rounded to
 * the kind of the arguments, so that a constant is what the type's own
 * arithmetic gives.
 */

#ifndef KEILAND_BROWSER_WGSL_EVALUATE_H
#define KEILAND_BROWSER_WGSL_EVALUATE_H

#include <stdint.h>

#include "wgsl/value.h"

/* The most scalars an argument or a result of a built-in function has. */
#define WGSL_MAX_LANES	16U

/* One argument: its scalars, or none when its value is not known. */
struct wgsl_operand {
	uint32_t kind;			/* WGSL_TYPE_BOOL to WGSL_TYPE_ABSTRACT_FLOAT */
	uint32_t columns;		/* 1 but for a matrix */
	uint32_t rows;			/* components; 1 for a scalar */
	const union wgsl_slot *slots;	/* NULL when it is not known */
};

/*
 * The evaluation (evaluate.c): 0, or EINVAL with a static text in *why.
 *
 * wgsl_evaluate needs the slots of every argument; its result has room for
 * WGSL_MAX_LANES scalars.  wgsl_evaluate_check refuses what some arguments
 * alone already make wrong, and looks only at the ones that are known.
 */
int wgsl_evaluate(uint32_t function, const struct wgsl_operand *operands, uint32_t count, union wgsl_slot *result, uint32_t *result_count, const char **why);
int wgsl_evaluate_check(uint32_t function, const struct wgsl_operand *operands, uint32_t count, const char **why);

/* Inside the evaluation: what its files (evaluate.c, evaluate-math.c and evaluate-pack.c) share. */

/* The texts of the refusals that no scalar operation gives. */
#define WGSL_EVALUATE_OUTSIDE		"the argument is outside what the function takes"
#define WGSL_EVALUATE_NOT_TAKEN		"these arguments are not taken"
#define WGSL_EVALUATE_NOT_FINITE	"the value is not finite"

/* The scalar of an argument for one component of the result (evaluate.c). */
union wgsl_slot wgsl_evaluate_lane(const struct wgsl_operand *operand, uint32_t lane);

/* The floating point functions: one component, the ones of whole vectors and matrices, and frexp and modf (evaluate-math.c). */
int wgsl_evaluate_real(uint32_t function, uint32_t kind, const union wgsl_slot *arguments, union wgsl_slot *result, const char **why);
int wgsl_evaluate_geometry(uint32_t function, const struct wgsl_operand *operands, union wgsl_slot *result, uint32_t *result_count, const char **why);
int wgsl_evaluate_split(uint32_t function, const struct wgsl_operand *operand, union wgsl_slot *result, uint32_t *result_count, const char **why);

/* The packing, unpacking, dot4*Packed and quantizeToF16 functions (evaluate-pack.c). */
int wgsl_evaluate_packed(uint32_t function, const struct wgsl_operand *operands, union wgsl_slot *result, uint32_t *result_count, const char **why);

#endif
