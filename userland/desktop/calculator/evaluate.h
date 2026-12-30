/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Working out the calculator's expression: the answer, or why there is none.
 */

#ifndef CALCULATOR_EVALUATE_H
#define CALCULATOR_EVALUATE_H

#include "angle.h"
#include "expression.h"

/* What an expression came to. */
enum calc_status {
	CALC_OK,
	CALC_UNFINISHED,	/* An operand, a digit or a parenthesis is missing. */
	CALC_DIVIDE_BY_ZERO,
	CALC_NOT_REAL,
	CALC_TOO_LARGE,
	CALC_NOT_DEFINED
};

/*
 * Works an expression out.  Parentheses left open are closed at its end.
 * *answer is set only with CALC_OK.
 */
enum calc_status calc_evaluate(struct number *answer, const struct calc_expression *expression, enum number_angle unit);

#endif
