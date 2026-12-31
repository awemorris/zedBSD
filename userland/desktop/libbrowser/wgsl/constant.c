/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The integers that the declarations of a WGSL module need when the shader is
 * made: an array's size and the alignment and size of a structure's member.
 * Each is an expression the walk has typed, and must be a constant i32 or u32.
 */

#include "wgsl/check-internal.h"

#include <errno.h>

/*
 * Reads the value of an expression that must be a constant of the type i32 or
 * u32: an abstract integer is taken as an i32, which it must fit.
 */
int
wgsl_constant_required(
	struct wgsl_checker *checker,
	uint32_t node,
	int64_t *value)
{
	union wgsl_slot slot;
	uint32_t type;
	uint32_t number;
	int status;

	/* The expression is loaded and must be an integer. */
	status = wgsl_expression_value(checker, node, &type);
	if (status != 0)
		return status;
	if (type != WGSL_TYPE_I32 && type != WGSL_TYPE_U32 && type != WGSL_TYPE_ABSTRACT_INT) {
		status = wgsl_check_refuse(checker, node, "this must be an i32 or a u32");
		return status;
	}

	/* Only a value known now will do. */
	status = wgsl_expression_need(checker, node, WGSL_STAGE_CONST, "this must be a constant expression");
	if (status != 0)
		return status;

	/* An abstract integer becomes an i32 here. */
	if (type == WGSL_TYPE_ABSTRACT_INT)
		type = WGSL_TYPE_I32;
	status = wgsl_expression_use(checker, node, type);
	if (status != 0)
		return status;

	/* Reads the converted value. */
	number = checker->checked->node_constants[node];
	slot = wgsl_value_slot(&checker->checked->values, number, 0U);
	*value = slot.integer;

	/* Succeeded: the value is read. */
	return 0;
}
