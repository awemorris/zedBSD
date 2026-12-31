/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the files that check the declarations of a module (check.h) share
 * among themselves: one run over a module, the types its NAMEs name, the walk
 * over its expressions, the operators, the calls and the integer constants.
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
	uint32_t *guards;		/* by node: the innermost && or || whose right side it is in, or 0 */
	uint8_t *quiet;			/* by && or || node: whether its right side is not evaluated; 0 not known yet */
	uint32_t result;		/* the type the function being checked returns, or 0 */
	uint8_t *must_use;		/* by node: a FUNCTION whose value must be used */
	struct wb_vector parts;		/* uint32_t: the values a constructor puts together */
};

/* The scalar kinds some arguments share, as the choice of one kind for all of them needs them. */
struct wgsl_share {
	uint32_t allowed;		/* a bit, 1 << kind, for each kind the variable may be */
	uint32_t kinds;			/* a bit, 1 << kind, for each kind an argument has */
};

/* Refusing at a node, and turning a refusal of the type table into one at a node (declare.c). */
int wgsl_check_refuse(struct wgsl_checker *checker, uint32_t node, const char *text);
int wgsl_check_made(struct wgsl_checker *checker, uint32_t node, int status, const char *why);

/* The types NAME nodes name, and the enumerants of template lists (type-name.c). */
int wgsl_type_name(struct wgsl_checker *checker, uint32_t node);
int wgsl_type_required(struct wgsl_checker *checker, uint32_t node, uint32_t *type);
int wgsl_type_enumerant(struct wgsl_checker *checker, uint32_t node, uint32_t first, uint32_t last, const char *text, uint32_t *number);

/* The walk over expressions (expression.c). */
int wgsl_expression_prepare(struct wgsl_checker *checker);
int wgsl_expression_node(struct wgsl_checker *checker, uint32_t node);
int wgsl_expression_quiet(struct wgsl_checker *checker, uint32_t node);
int wgsl_expression_value(struct wgsl_checker *checker, uint32_t node, uint32_t *type);
int wgsl_expression_use(struct wgsl_checker *checker, uint32_t node, uint32_t type);
int wgsl_expression_concrete(struct wgsl_checker *checker, uint32_t node, uint32_t type, uint32_t *concrete);
void wgsl_expression_give(struct wgsl_checker *checker, uint32_t node, uint32_t type, enum wgsl_stage stage, uint32_t value);
int wgsl_expression_need(struct wgsl_checker *checker, uint32_t node, enum wgsl_stage most, const char *text);

/* Choosing the scalar kind some arguments share (expression.c). */
void wgsl_share_begin(struct wgsl_share *share, uint32_t allowed);
void wgsl_share_add(struct wgsl_share *share, uint32_t kind);
uint32_t wgsl_share_choose(const struct wgsl_share *share, int constant);

/* The operators (operator.c). */
int wgsl_operator_unary(struct wgsl_checker *checker, uint32_t node);
int wgsl_operator_binary(struct wgsl_checker *checker, uint32_t node);
int wgsl_operator_compound(struct wgsl_checker *checker, uint32_t node, uint32_t store);

/*
 * The values of the operators, of a conversion and of a bitcast, from values
 * already known.  The translation computes the values of overrides with them;
 * each gives 0, EINVAL with *why or ENOMEM, and leaves the module's nodes be.
 */
int wgsl_operator_unary_value(struct wgsl_values *values, const struct wgsl_types *types, uint32_t operator, uint32_t operand, uint32_t type, uint32_t *number, const char **why);
int wgsl_operator_binary_value(struct wgsl_values *values, const struct wgsl_types *types, uint32_t operator, uint32_t left, uint32_t right, uint32_t type, uint32_t *number, const char **why);
int wgsl_operator_right_value(const struct wgsl_values *values, const struct wgsl_types *types, uint32_t operator, uint32_t right, const char **why);
int wgsl_construct_cast_value(struct wgsl_values *values, const struct wgsl_types *types, uint32_t argument, uint32_t type, uint32_t *number, const char **why);
int wgsl_call_bitcast_value(struct wgsl_values *values, const struct wgsl_types *types, uint32_t argument, uint32_t type, uint32_t *number, const char **why);

/* The parts of values and of memory (access.c). */
int wgsl_access_member(struct wgsl_checker *checker, uint32_t node);
int wgsl_access_index(struct wgsl_checker *checker, uint32_t node);
int wgsl_access_address(struct wgsl_checker *checker, uint32_t node);
int wgsl_access_indirection(struct wgsl_checker *checker, uint32_t node);

/* The calls (call.c): the constructors, bitcast and the functions of the module. */
int wgsl_call_node(struct wgsl_checker *checker, uint32_t node);
int wgsl_call_statement(struct wgsl_checker *checker, uint32_t node);

/* The constructors (construct.c). */
int wgsl_construct_typed(struct wgsl_checker *checker, uint32_t node, uint32_t type);
int wgsl_construct_inferred(struct wgsl_checker *checker, uint32_t node, uint32_t generator);

/* What the statements ask of their expressions (statement.c). */
int wgsl_statement_node(struct wgsl_checker *checker, uint32_t node);

/* A value that must be a constant i32 or u32 (constant.c). */
int wgsl_constant_required(struct wgsl_checker *checker, uint32_t node, int64_t *value);

#endif
