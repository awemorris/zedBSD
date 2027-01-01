/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the built-in functions of WGSL but the texture ones: the table
 * of what each function takes and gives, the choice of its types, the value of
 * a call whose arguments are constants, the functions of memory, and the
 * structures of frexp, modf and atomicCompareExchangeWeak.
 *
 * A function has one row, a form and the scalar kinds its T may be; the form
 * says which arguments share T, which have a type of their own and what the
 * result is.  The type of T is chosen once from the arguments, as it is for
 * the operators (expression.c), so no overload is tried twice.  The values are
 * worked out by evaluate.c, which also refuses what some constant arguments
 * alone make wrong.
 */

#include "wgsl/builtin.h"
#include "wgsl/evaluate.h"

#include <errno.h>
#include <string.h>

/* The most scalar arguments a function with a value takes, and the bits of a kind. */
#define BUILTIN_VALUES		6U
#define BUILTIN_BIT(kind)	(1U << (kind))

/* The sets of scalar kinds that T may be. */
#define BUILTIN_BOOL		BUILTIN_BIT(WGSL_TYPE_BOOL)
#define BUILTIN_F32		BUILTIN_BIT(WGSL_TYPE_F32)
#define BUILTIN_INTEGERS	(BUILTIN_BIT(WGSL_TYPE_I32) | BUILTIN_BIT(WGSL_TYPE_U32))
#define BUILTIN_FLOATS		(BUILTIN_BIT(WGSL_TYPE_ABSTRACT_FLOAT) | BUILTIN_BIT(WGSL_TYPE_F32) | BUILTIN_BIT(WGSL_TYPE_F16))
#define BUILTIN_NUMBERS		(BUILTIN_FLOATS | BUILTIN_INTEGERS | BUILTIN_BIT(WGSL_TYPE_ABSTRACT_INT))
#define BUILTIN_SIGNED		(BUILTIN_NUMBERS & ~BUILTIN_BIT(WGSL_TYPE_U32))
#define BUILTIN_EXPONENTS	(BUILTIN_BIT(WGSL_TYPE_ABSTRACT_INT) | BUILTIN_BIT(WGSL_TYPE_I32))

/* The flags of the common rows: a const function whose value must be used, and one that is not const. */
#define BUILTIN_VALUE		(WGSL_BUILTIN_CONST | WGSL_BUILTIN_MUST_USE)
#define BUILTIN_USED		WGSL_BUILTIN_MUST_USE

/* How the name of a result structure holds which function, how many components and what kind. */
#define BUILTIN_WHICH_SHIFT	5U
#define BUILTIN_LANES_SHIFT	3U
#define BUILTIN_WHICH_MASK	3U
#define BUILTIN_LANES_MASK	3U
#define BUILTIN_KIND_MASK	7U

/* The functions that give a structure, as their names hold them. */
enum builtin_structure {
	BUILTIN_FREXP,
	BUILTIN_MODF,
	BUILTIN_EXCHANGE,
	BUILTIN_STRUCTURES
};

/* One function of given types: the argument's kind and components, and the result's. */
struct builtin_fixed {
	uint16_t name;
	uint8_t kind;
	uint8_t rows;
	uint8_t result_kind;
	uint8_t result_rows;
};

/* One loaded argument of a call with a value. */
struct builtin_argument {
	uint32_t node;
	uint32_t kind;		/* the scalar kind, or 0 when it is no scalar, vector or matrix */
	uint32_t columns;	/* 1 but for a matrix */
	uint32_t rows;		/* the components; 1 for a scalar */
	int matrix;
};

/* One call of a function with a value. */
struct builtin_call {
	uint32_t node;
	uint32_t count;
	uint32_t stage;				/* the latest stage of the arguments */
	struct builtin_argument argument[BUILTIN_VALUES];
	uint32_t wanted[BUILTIN_VALUES];	/* the scalar kind each argument is taken as */
	uint32_t taken[BUILTIN_VALUES];		/* the type each argument is taken as */
};

/* The rows, in the order of their names, which the search needs. */
static const struct wgsl_builtin builtin_rows[] = {
	{WGSL_NAME_ALL, WGSL_BUILTIN_TRUTH, 1, BUILTIN_BOOL, BUILTIN_VALUE},
	{WGSL_NAME_ANY, WGSL_BUILTIN_TRUTH, 1, BUILTIN_BOOL, BUILTIN_VALUE},
	{WGSL_NAME_SELECT, WGSL_BUILTIN_SELECT, 3, BUILTIN_BOOL | BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_ARRAY_LENGTH, WGSL_BUILTIN_ARRAY_LENGTH, 1, 0, BUILTIN_USED},

	/* Numbers. */
	{WGSL_NAME_ABS, WGSL_BUILTIN_SAME, 1, BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_ACOS, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ACOSH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ASIN, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ASINH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ATAN, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ATANH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_ATAN2, WGSL_BUILTIN_SAME, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_CEIL, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_CLAMP, WGSL_BUILTIN_SAME, 3, BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_COS, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_COSH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_COUNT_LEADING_ZEROS, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_COUNT_ONE_BITS, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_CROSS, WGSL_BUILTIN_CROSS, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_DEGREES, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_DETERMINANT, WGSL_BUILTIN_DETERMINANT, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_DISTANCE, WGSL_BUILTIN_MEASURE, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_DOT, WGSL_BUILTIN_DOT, 2, BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_DOT4_U8_PACKED, WGSL_BUILTIN_FIXED, 2, 0, BUILTIN_VALUE},
	{WGSL_NAME_DOT4_I8_PACKED, WGSL_BUILTIN_FIXED, 2, 0, BUILTIN_VALUE},
	{WGSL_NAME_EXP, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_EXP2, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_EXTRACT_BITS, WGSL_BUILTIN_EXTRACT, 3, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_FACE_FORWARD, WGSL_BUILTIN_VECTOR, 3, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_FIRST_LEADING_BIT, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_FIRST_TRAILING_BIT, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_FLOOR, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_FMA, WGSL_BUILTIN_SAME, 3, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_FRACT, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_FREXP, WGSL_BUILTIN_SPLIT, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_INSERT_BITS, WGSL_BUILTIN_INSERT, 4, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_INVERSE_SQRT, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_LDEXP, WGSL_BUILTIN_LDEXP, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_LENGTH, WGSL_BUILTIN_MEASURE, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_LOG, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_LOG2, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_MAX, WGSL_BUILTIN_SAME, 2, BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_MIN, WGSL_BUILTIN_SAME, 2, BUILTIN_NUMBERS, BUILTIN_VALUE},
	{WGSL_NAME_MIX, WGSL_BUILTIN_MIX, 3, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_MODF, WGSL_BUILTIN_SPLIT, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_NORMALIZE, WGSL_BUILTIN_VECTOR, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_POW, WGSL_BUILTIN_SAME, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_QUANTIZE_TO_F16, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_VALUE},
	{WGSL_NAME_RADIANS, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_REFLECT, WGSL_BUILTIN_VECTOR, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_REFRACT, WGSL_BUILTIN_REFRACT, 3, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_REVERSE_BITS, WGSL_BUILTIN_SAME, 1, BUILTIN_INTEGERS, BUILTIN_VALUE},
	{WGSL_NAME_ROUND, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_SATURATE, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_SIGN, WGSL_BUILTIN_SAME, 1, BUILTIN_SIGNED, BUILTIN_VALUE},
	{WGSL_NAME_SIN, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_SINH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_SMOOTHSTEP, WGSL_BUILTIN_SAME, 3, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_SQRT, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_STEP, WGSL_BUILTIN_SAME, 2, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_TAN, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_TANH, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_TRANSPOSE, WGSL_BUILTIN_TRANSPOSE, 1, BUILTIN_FLOATS, BUILTIN_VALUE},
	{WGSL_NAME_TRUNC, WGSL_BUILTIN_SAME, 1, BUILTIN_FLOATS, BUILTIN_VALUE},

	/* Derivatives. */
	{WGSL_NAME_DPDX, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_DPDX_COARSE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_DPDX_FINE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_DPDY, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_DPDY_COARSE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_DPDY_FINE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_FWIDTH, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_FWIDTH_COARSE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},
	{WGSL_NAME_FWIDTH_FINE, WGSL_BUILTIN_SAME, 1, BUILTIN_F32, BUILTIN_USED},

	/* Atomics. */
	{WGSL_NAME_ATOMIC_LOAD, WGSL_BUILTIN_ATOMIC_LOAD, 1, 0, 0},
	{WGSL_NAME_ATOMIC_STORE, WGSL_BUILTIN_ATOMIC_STORE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_ADD, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_SUB, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_MAX, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_MIN, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_AND, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_OR, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_XOR, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_EXCHANGE, WGSL_BUILTIN_ATOMIC_UPDATE, 2, 0, 0},
	{WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK, WGSL_BUILTIN_ATOMIC_EXCHANGE, 3, 0, 0},

	/* Packing and unpacking. */
	{WGSL_NAME_PACK4X8SNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK4X8UNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK4X_I8, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK4X_U8, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK4X_I8_CLAMP, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK4X_U8_CLAMP, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK2X16SNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK2X16UNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_PACK2X16FLOAT, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK4X8SNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK4X8UNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK4X_I8, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK4X_U8, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK2X16SNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK2X16UNORM, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},
	{WGSL_NAME_UNPACK2X16FLOAT, WGSL_BUILTIN_FIXED, 1, 0, BUILTIN_VALUE},

	/* Synchronization. */
	{WGSL_NAME_STORAGE_BARRIER, WGSL_BUILTIN_BARRIER, 0, 0, 0},
	{WGSL_NAME_TEXTURE_BARRIER, WGSL_BUILTIN_BARRIER, 0, 0, 0},
	{WGSL_NAME_WORKGROUP_BARRIER, WGSL_BUILTIN_BARRIER, 0, 0, 0},
	{WGSL_NAME_WORKGROUP_UNIFORM_LOAD, WGSL_BUILTIN_UNIFORM_LOAD, 1, 0, BUILTIN_USED}
};

/* The types of the functions of given types. */
static const struct builtin_fixed builtin_fixed_rows[] = {
	{WGSL_NAME_DOT4_U8_PACKED, WGSL_TYPE_U32, 1, WGSL_TYPE_U32, 1},
	{WGSL_NAME_DOT4_I8_PACKED, WGSL_TYPE_U32, 1, WGSL_TYPE_I32, 1},
	{WGSL_NAME_PACK4X8SNORM, WGSL_TYPE_F32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK4X8UNORM, WGSL_TYPE_F32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK4X_I8, WGSL_TYPE_I32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK4X_U8, WGSL_TYPE_U32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK4X_I8_CLAMP, WGSL_TYPE_I32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK4X_U8_CLAMP, WGSL_TYPE_U32, 4, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK2X16SNORM, WGSL_TYPE_F32, 2, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK2X16UNORM, WGSL_TYPE_F32, 2, WGSL_TYPE_U32, 1},
	{WGSL_NAME_PACK2X16FLOAT, WGSL_TYPE_F32, 2, WGSL_TYPE_U32, 1},
	{WGSL_NAME_UNPACK4X8SNORM, WGSL_TYPE_U32, 1, WGSL_TYPE_F32, 4},
	{WGSL_NAME_UNPACK4X8UNORM, WGSL_TYPE_U32, 1, WGSL_TYPE_F32, 4},
	{WGSL_NAME_UNPACK4X_I8, WGSL_TYPE_U32, 1, WGSL_TYPE_I32, 4},
	{WGSL_NAME_UNPACK4X_U8, WGSL_TYPE_U32, 1, WGSL_TYPE_U32, 4},
	{WGSL_NAME_UNPACK2X16SNORM, WGSL_TYPE_U32, 1, WGSL_TYPE_F32, 2},
	{WGSL_NAME_UNPACK2X16UNORM, WGSL_TYPE_U32, 1, WGSL_TYPE_F32, 2},
	{WGSL_NAME_UNPACK2X16FLOAT, WGSL_TYPE_U32, 1, WGSL_TYPE_F32, 2}
};

/* The members' names of the result structures, by enum builtin_structure. */
static const char *const builtin_members[BUILTIN_STRUCTURES][2] = {
	{"fract", "exp"},
	{"fract", "whole"},
	{"old_value", "exchanged"}
};

static int builtin_value_call(struct wgsl_checker *checker, uint32_t node, const struct wgsl_builtin *row, const uint32_t *arguments);
static void builtin_shape(const struct wgsl_checker *checker, uint32_t type, struct builtin_argument *argument);
static int builtin_shapes_fit(const struct wgsl_builtin *row, const struct builtin_fixed *fixed, const struct builtin_call *call);
static int builtin_same_shape(const struct builtin_argument *first, const struct builtin_argument *second);
static int builtin_choose(const struct wgsl_builtin *row, const struct builtin_fixed *fixed, struct builtin_call *call);
static int builtin_take_all(struct wgsl_checker *checker, struct builtin_call *call);
static int builtin_shaped(struct wgsl_checker *checker, uint32_t node, uint32_t kind, uint32_t columns, uint32_t rows, int matrix, uint32_t *type);
static int builtin_result(struct wgsl_checker *checker, const struct wgsl_builtin *row, const struct builtin_fixed *fixed, const struct builtin_call *call, uint32_t *type);
static int builtin_structure(struct wgsl_checker *checker, uint32_t node, uint32_t which, uint32_t kind, uint32_t rows, uint32_t first, uint32_t *type);
static int builtin_compute(struct wgsl_checker *checker, const struct wgsl_builtin *row, const struct builtin_call *call, uint32_t type, uint32_t *made);
static int builtin_memory_call(struct wgsl_checker *checker, uint32_t node, const struct wgsl_builtin *row, const uint32_t *arguments);
static int builtin_pointer(struct wgsl_checker *checker, uint32_t node, uint32_t argument, struct wgsl_type *view);
static int builtin_array_length(struct wgsl_checker *checker, uint32_t node, const struct wgsl_type *view);
static int builtin_atomic(struct wgsl_checker *checker, uint32_t node, const struct wgsl_builtin *row, const uint32_t *arguments, const struct wgsl_type *view);
static int builtin_scalar(struct wgsl_checker *checker, uint32_t node, uint32_t argument, uint32_t type);
static int builtin_uniform_load(struct wgsl_checker *checker, uint32_t node, const struct wgsl_type *view);
static const struct builtin_fixed *builtin_fixed_find(uint32_t name);
static int builtin_refuse(struct wgsl_checker *checker, uint32_t node);

/*
 * Gives the row of a built-in function, or NULL for a texture function,
 * bitcast or a name that is no function of this table.
 */
const struct wgsl_builtin *
wgsl_builtin_find(
	uint32_t name)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* Halves the range that may hold the name. */
	low = 0;
	high = (uint32_t)(sizeof(builtin_rows) / sizeof(builtin_rows[0]));
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (builtin_rows[middle].name == name)
			return &builtin_rows[middle];
		if (builtin_rows[middle].name < name)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The table has no row of the name. */
	return NULL;
}

/*
 * Tells whether a statement may not throw the value of a call of a built-in
 * function away.
 */
int
wgsl_builtin_must_use(
	uint32_t name)
{
	const struct wgsl_builtin *row;

	/* Every texture function but textureStore gives a value that must be used. */
	if (name >= WGSL_NAME_TEXTURE_DIMENSIONS && name <= WGSL_NAME_TEXTURE_STORE)
		return name != WGSL_NAME_TEXTURE_STORE;

	/* The others say so in their rows. */
	row = wgsl_builtin_find(name);
	if (row == NULL)
		return 0;

	/* Succeeded: what the row says. */
	return (row->flags & WGSL_BUILTIN_MUST_USE) != 0U;
}

/*
 * Works out a CALL node of a built-in function other than bitcast and the
 * texture functions, whose arguments have been worked out.
 */
int
wgsl_builtin_call(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t name)
{
	const struct wgsl_builtin *row;
	uint32_t arguments[WGSL_BUILTIN_MOST];
	uint32_t count;
	int status;

	/* A function the table has no row for is nothing to call. */
	row = wgsl_builtin_find(name);
	if (row == NULL) {
		status = wgsl_check_refuse(checker, node, WGSL_BUILTIN_NOT_FIT);
		return status;
	}

	/* The number of the arguments is the function's. */
	count = wgsl_builtin_arguments(checker, node, arguments);
	if (count != row->count) {
		status = wgsl_check_refuse(checker, node, WGSL_BUILTIN_WRONG_COUNT);
		return status;
	}

	/* The functions of memory and the barriers go their own way. */
	if (row->form >= WGSL_BUILTIN_ARRAY_LENGTH)
		status = builtin_memory_call(checker, node, row, arguments);
	else
		status = builtin_value_call(checker, node, row, arguments);
	if (status != 0)
		return status;

	/* Succeeded: the call is worked out. */
	return 0;
}

/*
 * Gives the argument nodes of a CALL node, as many as fit WGSL_BUILTIN_MOST,
 * and how many it has.
 */
uint32_t
wgsl_builtin_arguments(
	const struct wgsl_checker *checker,
	uint32_t node,
	uint32_t *arguments)
{
	const struct wgsl_node *nodes;
	uint32_t argument;
	uint32_t count;

	/* The nodes of the list follow one another. */
	nodes = checker->checked->module->nodes;
	count = 0;
	for (argument = nodes[node].b; argument != 0U; argument = nodes[argument].next) {
		if (count < WGSL_BUILTIN_MOST)
			arguments[count] = argument;
		count++;
	}

	/* Succeeded: how many arguments there are. */
	return count;
}

/*
 * Takes the argument of a call of the node as a type, converting it
 * automatically, and refuses the call when no conversion exists.
 */
int
wgsl_builtin_take(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t argument,
	uint32_t type)
{
	uint32_t from;
	int converts;
	int status;

	/* The argument's type, as it is loaded. */
	status = wgsl_expression_value(checker, argument, &from);
	if (status != 0)
		return status;

	/* It must convert to the type the function takes. */
	converts = wgsl_type_converts(&checker->checked->types, from, type);
	if (converts == 0) {
		status = builtin_refuse(checker, node);
		return status;
	}
	status = wgsl_expression_use(checker, argument, type);
	if (status != 0)
		return status;

	/* Succeeded: the argument has the type. */
	return 0;
}

/*
 * Tells which of its members a name of a result structure is; returns 0 when
 * the structure has no such member.
 */
int
wgsl_builtin_member(
	uint32_t type_name,
	const char *text,
	size_t length,
	uint32_t *index)
{
	const char *member;
	size_t member_length;
	uint32_t which;
	uint32_t at;
	int different;

	/* The name of the structure says which function made it. */
	which = (type_name >> BUILTIN_WHICH_SHIFT) & BUILTIN_WHICH_MASK;
	if (which >= (uint32_t)BUILTIN_STRUCTURES)
		return 0;

	/* The token is compared with the two words of the structure. */
	for (at = 0; at < 2U; at++) {
		member = builtin_members[which][at];
		member_length = strlen(member);
		if (member_length != length)
			continue;
		different = memcmp(member, text, length);
		if (different == 0) {
			*index = at;
			return 1;
		}
	}

	/* Neither word is the name. */
	return 0;
}

/*
 * Gives the structure of f32 and i32 that an abstract result structure of
 * frexp or modf becomes.
 */
int
wgsl_builtin_concrete(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t type,
	uint32_t *concrete)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	const char *why;
	uint32_t members[2];
	uint32_t name;
	uint32_t index;
	int status;

	/* The name and the members are read before a new type moves the table. */
	found = wgsl_type_at(&checker->checked->types, type);
	name = found->count;
	for (index = 0; index < 2U; index++) {
		member = wgsl_member_at(&checker->checked->types, type, index);
		members[index] = member->type;
	}

	/* Each member becomes its concrete type, and the structure is that of f32. */
	for (index = 0; index < 2U; index++) {
		status = wgsl_expression_concrete(checker, node, members[index], &members[index]);
		if (status != 0)
			return status;
	}
	name = (name & ~BUILTIN_KIND_MASK) | WGSL_TYPE_F32;
	why = NULL;
	status = wgsl_type_result(&checker->checked->types, name, members[0], members[1], concrete, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the concrete structure. */
	return 0;
}

/* A call of a function of numbers, truth values or packed words. */
static int
builtin_value_call(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_builtin *row,
	const uint32_t *arguments)
{
	const struct builtin_fixed *fixed;
	struct builtin_call call;
	uint32_t type;
	uint32_t held;
	uint32_t stage;
	uint32_t made;
	uint32_t index;
	int fits;
	int quiet;
	int status;

	/* Every argument is a value; their shapes and the latest of their stages are read. */
	memset(&call, 0, sizeof(call));
	call.node = node;
	call.count = row->count;
	call.stage = WGSL_STAGE_CONST;
	for (index = 0; index < call.count; index++) {
		call.argument[index].node = arguments[index];
		status = wgsl_expression_value(checker, arguments[index], &held);
		if (status != 0)
			return status;
		builtin_shape(checker, held, &call.argument[index]);
		stage = checker->checked->node_stages[arguments[index]];
		if (stage > call.stage)
			call.stage = stage;
	}

	/* The shapes must be those of the form, and the kinds must make a choice. */
	fixed = NULL;
	if (row->form == WGSL_BUILTIN_FIXED)
		fixed = builtin_fixed_find(row->name);
	fits = builtin_shapes_fit(row, fixed, &call);
	if (fits != 0)
		fits = builtin_choose(row, fixed, &call);
	if (fits == 0) {
		status = builtin_refuse(checker, node);
		return status;
	}

	/* Each argument is taken as the type chosen, and the result's type follows. */
	status = builtin_take_all(checker, &call);
	if (status != 0)
		return status;
	status = builtin_result(checker, row, fixed, &call, &type);
	if (status != 0)
		return status;

	/* A function that is not const gives its value only when the shader runs. */
	stage = call.stage;
	if ((row->flags & WGSL_BUILTIN_CONST) == 0U)
		stage = WGSL_STAGE_RUNTIME;

	/* A const function's constant arguments give a value, or refuse what is already wrong. */
	quiet = wgsl_expression_quiet(checker, node);
	made = 0;
	if (quiet == 0 && (row->flags & WGSL_BUILTIN_CONST) != 0U) {
		status = builtin_compute(checker, row, &call, type, &made);
		if (status != 0)
			return status;
	}
	wgsl_expression_give(checker, node, type, (enum wgsl_stage)stage, made);

	/* Succeeded: the result of the call. */
	return 0;
}

/* Reads what a type is made of: a scalar, a vector, a matrix, or none of them. */
static void
builtin_shape(
	const struct wgsl_checker *checker,
	uint32_t type,
	struct builtin_argument *argument)
{
	const struct wgsl_type *found;

	/* What is no scalar, vector or matrix has no kind. */
	found = wgsl_type_at(&checker->checked->types, type);
	argument->kind = 0;
	argument->columns = 1;
	argument->rows = 1;
	argument->matrix = 0;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		argument->kind = found->kind;
		break;
	case WGSL_TYPE_VECTOR:
		argument->kind = found->element;
		argument->rows = found->count;
		break;
	case WGSL_TYPE_MATRIX:
		argument->kind = found->element;
		argument->columns = found->count;
		argument->rows = found->detail;
		argument->matrix = 1;
		break;
	default:
		break;
	}
}

/* Whether the shapes of the arguments are those the form takes. */
static int
builtin_shapes_fit(
	const struct wgsl_builtin *row,
	const struct builtin_fixed *fixed,
	const struct builtin_call *call)
{
	const struct builtin_argument *first;
	const struct builtin_argument *other;
	uint32_t index;
	int same;
	int matrices;

	/* A value that is no scalar, vector or matrix fits no function, and only two forms take matrices. */
	first = &call->argument[0];
	matrices = 0;
	if (row->form == WGSL_BUILTIN_DETERMINANT || row->form == WGSL_BUILTIN_TRANSPOSE)
		matrices = 1;
	for (index = 0; index < call->count; index++) {
		if (call->argument[index].kind == 0U || call->argument[index].matrix != matrices)
			return 0;
	}

	/* Each form asks its own shapes. */
	switch (row->form) {
	case WGSL_BUILTIN_SAME:
	case WGSL_BUILTIN_MEASURE:
	case WGSL_BUILTIN_SPLIT:
	case WGSL_BUILTIN_TRUTH:
	case WGSL_BUILTIN_LDEXP:
		for (index = 1; index < call->count; index++) {
			same = builtin_same_shape(first, &call->argument[index]);
			if (same == 0)
				return 0;
		}
		break;
	case WGSL_BUILTIN_DOT:
	case WGSL_BUILTIN_VECTOR:
	case WGSL_BUILTIN_CROSS:
		for (index = 0; index < call->count; index++) {
			other = &call->argument[index];
			same = builtin_same_shape(first, other);
			if (same == 0 || other->rows < 2U)
				return 0;
			if (row->form == WGSL_BUILTIN_CROSS && other->rows != 3U)
				return 0;
		}
		break;
	case WGSL_BUILTIN_SELECT:
		same = builtin_same_shape(first, &call->argument[1]);
		other = &call->argument[2];
		if (same == 0 || (other->rows != 1U && other->rows != first->rows))
			return 0;
		break;
	case WGSL_BUILTIN_MIX:
		same = builtin_same_shape(first, &call->argument[1]);
		if (same == 0)
			return 0;
		other = &call->argument[2];
		same = builtin_same_shape(first, other);
		if (same == 0 && (first->rows == 1U || other->rows != 1U))
			return 0;
		break;
	case WGSL_BUILTIN_REFRACT:
		same = builtin_same_shape(first, &call->argument[1]);
		if (same == 0 || first->rows < 2U || call->argument[2].rows != 1U)
			return 0;
		break;
	case WGSL_BUILTIN_EXTRACT:
		if (call->argument[1].rows != 1U || call->argument[2].rows != 1U)
			return 0;
		break;
	case WGSL_BUILTIN_INSERT:
		same = builtin_same_shape(first, &call->argument[1]);
		if (same == 0 || call->argument[2].rows != 1U || call->argument[3].rows != 1U)
			return 0;
		break;
	case WGSL_BUILTIN_DETERMINANT:
		if (first->columns != first->rows)
			return 0;
		break;
	case WGSL_BUILTIN_FIXED:
		for (index = 0; index < call->count; index++) {
			if (call->argument[index].rows != fixed->rows)
				return 0;
		}
		break;
	default:
		break;
	}

	/* Succeeded: the shapes fit. */
	return 1;
}

/* Whether two arguments have one shape. */
static int
builtin_same_shape(
	const struct builtin_argument *first,
	const struct builtin_argument *second)
{
	if (first->columns != second->columns || first->rows != second->rows || first->matrix != second->matrix)
		return 0;

	/* Succeeded: one shape. */
	return 1;
}

/*
 * Chooses the scalar kind each argument is taken as; returns 0 when the kinds
 * make no choice.
 */
static int
builtin_choose(
	const struct wgsl_builtin *row,
	const struct builtin_fixed *fixed,
	struct builtin_call *call)
{
	struct wgsl_share share;
	struct wgsl_share exponents;
	uint32_t index;
	uint32_t shared;
	uint32_t kind;
	uint32_t exponent;
	int constant;
	int concrete;

	/* A function of given types takes each argument as its type. */
	if (row->form == WGSL_BUILTIN_FIXED) {
		for (index = 0; index < call->count; index++)
			call->wanted[index] = fixed->kind;
		return 1;
	}

	/* An abstract kind is chosen only when the function is const and every argument is. */
	constant = 0;
	if (call->stage == WGSL_STAGE_CONST && (row->flags & WGSL_BUILTIN_CONST) != 0U)
		constant = 1;

	/* The arguments that share T: all, but the last ones of the forms that have types of their own. */
	shared = call->count;
	if (row->form == WGSL_BUILTIN_SELECT || row->form == WGSL_BUILTIN_INSERT)
		shared = 2;
	if (row->form == WGSL_BUILTIN_EXTRACT || row->form == WGSL_BUILTIN_LDEXP)
		shared = 1;

	/*
	 * A concrete e1 of ldexp makes e2 concrete too.  A constant abstract e1
	 * stays abstract beside a concrete e2: the note of the specification would
	 * make e1 concrete as well, but the WebGPU conformance tests ask for the
	 * abstract evaluation.  A result the concrete type cannot hold is still
	 * refused where the result is made concrete.
	 */
	concrete = 0;
	if (row->form == WGSL_BUILTIN_LDEXP && call->argument[0].kind < WGSL_TYPE_ABSTRACT_INT)
		concrete = 1;
	if (concrete != 0)
		constant = 0;

	/* T is the one kind all the arguments that share it convert to. */
	wgsl_share_begin(&share, row->kinds);
	for (index = 0; index < shared; index++)
		wgsl_share_add(&share, call->argument[index].kind);
	kind = wgsl_share_choose(&share, constant);
	if (kind == 0U)
		return 0;
	for (index = 0; index < call->count; index++)
		call->wanted[index] = kind;

	/* The arguments of types of their own. */
	switch (row->form) {
	case WGSL_BUILTIN_SELECT:
		call->wanted[2] = WGSL_TYPE_BOOL;
		break;
	case WGSL_BUILTIN_EXTRACT:
		call->wanted[1] = WGSL_TYPE_U32;
		call->wanted[2] = WGSL_TYPE_U32;
		break;
	case WGSL_BUILTIN_INSERT:
		call->wanted[2] = WGSL_TYPE_U32;
		call->wanted[3] = WGSL_TYPE_U32;
		break;
	case WGSL_BUILTIN_LDEXP:
		wgsl_share_begin(&exponents, BUILTIN_EXPONENTS);
		wgsl_share_add(&exponents, call->argument[1].kind);
		exponent = wgsl_share_choose(&exponents, constant);
		if (exponent == 0U)
			return 0;
		call->wanted[1] = exponent;
		break;
	default:
		break;
	}

	/* Succeeded: every argument has its kind. */
	return 1;
}

/* Takes each argument as its shape with the chosen kind. */
static int
builtin_take_all(
	struct wgsl_checker *checker,
	struct builtin_call *call)
{
	const struct builtin_argument *argument;
	uint32_t index;
	int status;

	/* One argument at a time; a type that cannot be made or converted to ends the call. */
	for (index = 0; index < call->count; index++) {
		argument = &call->argument[index];
		status = builtin_shaped(checker, call->node, call->wanted[index], argument->columns, argument->rows, argument->matrix,
					&call->taken[index]);
		if (status != 0)
			return status;
		status = wgsl_builtin_take(checker, call->node, argument->node, call->taken[index]);
		if (status != 0)
			return status;
	}

	/* Succeeded: every argument is taken. */
	return 0;
}

/* Gives the scalar, vector or matrix type of a kind and a shape. */
static int
builtin_shaped(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t kind,
	uint32_t columns,
	uint32_t rows,
	int matrix,
	uint32_t *type)
{
	const char *why;
	int status;

	/* A scalar's type is its kind; a vector and a matrix are made. */
	*type = kind;
	why = NULL;
	status = 0;
	if (matrix != 0)
		status = wgsl_type_matrix(&checker->checked->types, kind, columns, rows, type, &why);
	else if (rows > 1U)
		status = wgsl_type_vector(&checker->checked->types, kind, rows, type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the type. */
	return 0;
}

/* Gives the type of the result of a call whose arguments have been taken. */
static int
builtin_result(
	struct wgsl_checker *checker,
	const struct wgsl_builtin *row,
	const struct builtin_fixed *fixed,
	const struct builtin_call *call,
	uint32_t *type)
{
	const struct builtin_argument *first;
	uint32_t kind;
	int status;

	/* Most functions give what their first argument is taken as. */
	first = &call->argument[0];
	kind = call->wanted[0];
	status = 0;
	*type = call->taken[0];
	switch (row->form) {
	case WGSL_BUILTIN_MEASURE:
	case WGSL_BUILTIN_DOT:
	case WGSL_BUILTIN_DETERMINANT:
		*type = kind;
		break;
	case WGSL_BUILTIN_TRUTH:
		*type = WGSL_TYPE_BOOL;
		break;
	case WGSL_BUILTIN_TRANSPOSE:
		status = builtin_shaped(checker, call->node, kind, first->rows, first->columns, 1, type);
		break;
	case WGSL_BUILTIN_FIXED:
		status = builtin_shaped(checker, call->node, fixed->result_kind, 1U, fixed->result_rows, 0, type);
		break;
	case WGSL_BUILTIN_SPLIT:
		if (row->name == WGSL_NAME_FREXP)
			status = builtin_structure(checker, call->node, BUILTIN_FREXP, kind, first->rows, call->taken[0], type);
		else
			status = builtin_structure(checker, call->node, BUILTIN_MODF, kind, first->rows, call->taken[0], type);
		break;
	default:
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the result's type. */
	return 0;
}

/*
 * Gives the structure a function gives: frexp's fraction and exponent, modf's
 * fraction and whole part, or atomicCompareExchangeWeak's old value and
 * whether it was exchanged.  first is the type of the first member.
 */
static int
builtin_structure(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t which,
	uint32_t kind,
	uint32_t rows,
	uint32_t first,
	uint32_t *type)
{
	const char *why;
	uint32_t second;
	uint32_t integer;
	uint32_t name;
	int status;

	/* The second member: an exponent of the shape, abstract with an abstract number, or what the function says. */
	second = first;
	status = 0;
	if (which == (uint32_t)BUILTIN_FREXP) {
		integer = WGSL_TYPE_I32;
		if (kind == WGSL_TYPE_ABSTRACT_FLOAT)
			integer = WGSL_TYPE_ABSTRACT_INT;
		status = builtin_shaped(checker, node, integer, 1U, rows, 0, &second);
	} else if (which == (uint32_t)BUILTIN_EXCHANGE) {
		second = WGSL_TYPE_BOOL;
	}
	if (status != 0)
		return status;

	/* The structure is the same for the same function, shape and kind. */
	name = WGSL_BUILTIN_RESULT_NAME | (which << BUILTIN_WHICH_SHIFT) | ((rows - 1U) << BUILTIN_LANES_SHIFT) | kind;
	why = NULL;
	status = wgsl_type_result(&checker->checked->types, name, first, second, type, &why);
	if (status != 0)
		return wgsl_check_made(checker, node, status, why);

	/* Succeeded: the structure's type. */
	return 0;
}

/*
 * Works out the value of a call of a const function whose arguments are all
 * constants, and else refuses what the constant ones alone make wrong.
 */
static int
builtin_compute(
	struct wgsl_checker *checker,
	const struct wgsl_builtin *row,
	const struct builtin_call *call,
	uint32_t type,
	uint32_t *made)
{
	union wgsl_slot slots[BUILTIN_VALUES][WGSL_MAX_LANES];
	union wgsl_slot result[WGSL_MAX_LANES];
	struct wgsl_operand operands[BUILTIN_VALUES];
	const struct builtin_argument *argument;
	const char *why;
	uint32_t number;
	uint32_t result_count;
	uint32_t index;
	uint32_t lane;
	uint32_t width;
	int known;
	int status;

	/* Each argument that is a constant gives its scalars. */
	known = 1;
	for (index = 0; index < call->count; index++) {
		argument = &call->argument[index];
		operands[index].kind = call->wanted[index];
		operands[index].columns = argument->columns;
		operands[index].rows = argument->rows;
		operands[index].slots = NULL;
		number = checker->checked->node_constants[argument->node];
		if (checker->checked->node_stages[argument->node] != WGSL_STAGE_CONST || number == 0U) {
			known = 0;
			continue;
		}
		width = argument->columns * argument->rows;
		for (lane = 0; lane < width; lane++)
			slots[index][lane] = wgsl_value_slot(&checker->checked->values, number, lane);
		operands[index].slots = slots[index];
	}

	/* Some arguments alone may already be wrong. */
	why = NULL;
	if (known == 0) {
		status = wgsl_evaluate_check(row->name, operands, call->count, &why);
		if (status != 0)
			return wgsl_check_made(checker, call->node, status, why);
		return 0;
	}

	/* The function of the constants. */
	status = wgsl_evaluate(row->name, operands, call->count, result, &result_count, &why);
	if (status != 0)
		return wgsl_check_made(checker, call->node, status, why);
	status = wgsl_value_make(&checker->checked->values, &checker->checked->types, type, result, made, &why);
	if (status != 0)
		return wgsl_check_made(checker, call->node, status, why);

	/* Succeeded: the value. */
	return 0;
}

/* A call of a function of memory, or a barrier. */
static int
builtin_memory_call(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_builtin *row,
	const uint32_t *arguments)
{
	struct wgsl_type view;
	int status;

	/* A barrier takes nothing and gives nothing. */
	if (row->form == WGSL_BUILTIN_BARRIER) {
		wgsl_expression_give(checker, node, 0U, WGSL_STAGE_NONE, 0U);
		return 0;
	}

	/* The others take a pointer first. */
	status = builtin_pointer(checker, node, arguments[0], &view);
	if (status != 0)
		return status;

	/* Each asks its own memory. */
	switch (row->form) {
	case WGSL_BUILTIN_ARRAY_LENGTH:
		status = builtin_array_length(checker, node, &view);
		break;
	case WGSL_BUILTIN_UNIFORM_LOAD:
		status = builtin_uniform_load(checker, node, &view);
		break;
	default:
		status = builtin_atomic(checker, node, row, arguments, &view);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the call is worked out. */
	return 0;
}

/* Takes an argument that must be a pointer, and gives the pointer's type. */
static int
builtin_pointer(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t argument,
	struct wgsl_type *view)
{
	const struct wgsl_type *found;
	uint32_t type;
	int status;

	/* A type or a function is no value. */
	if (checker->checked->node_stages[argument] == WGSL_STAGE_NONE) {
		status = wgsl_check_refuse(checker, argument, WGSL_BUILTIN_NOT_VALUE);
		return status;
	}

	/* Only a pointer will do; a reference is not loaded to make one. */
	type = checker->checked->node_types[argument];
	found = wgsl_type_at(&checker->checked->types, type);
	if (found->kind != WGSL_TYPE_POINTER) {
		status = builtin_refuse(checker, node);
		return status;
	}
	*view = *found;
	status = wgsl_expression_use(checker, argument, type);
	if (status != 0)
		return status;

	/* Succeeded: the pointer. */
	return 0;
}

/* arrayLength takes a pointer to a runtime-sized array of the storage space. */
static int
builtin_array_length(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_type *view)
{
	const struct wgsl_type *store;
	int status;

	/* A fixed or an override count is known without asking. */
	store = wgsl_type_at(&checker->checked->types, view->element);
	if (view->count != (uint32_t)WGSL_SPACE_STORAGE ||
	    store->kind != WGSL_TYPE_ARRAY ||
	    store->detail != (uint32_t)WGSL_COUNT_RUNTIME) {
		status = builtin_refuse(checker, node);
		return status;
	}
	wgsl_expression_give(checker, node, WGSL_TYPE_U32, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the count of the elements. */
	return 0;
}

/*
 * The atomic functions take a pointer to an atomic of the storage or workgroup
 * space that may be read and written, and values of the atomic's integer.
 */
static int
builtin_atomic(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_builtin *row,
	const uint32_t *arguments,
	const struct wgsl_type *view)
{
	const struct wgsl_type *store;
	uint32_t integer;
	uint32_t type;
	uint32_t index;
	int status;

	/* The memory the pointer is of. */
	store = wgsl_type_at(&checker->checked->types, view->element);
	if (store->kind != WGSL_TYPE_ATOMIC ||
	    view->detail != (uint32_t)WGSL_ACCESS_READ_WRITE ||
	    (view->count != (uint32_t)WGSL_SPACE_STORAGE && view->count != (uint32_t)WGSL_SPACE_WORKGROUP)) {
		status = builtin_refuse(checker, node);
		return status;
	}
	integer = store->element;

	/* Each value is of the atomic's integer. */
	for (index = 1; index < row->count; index++) {
		status = builtin_scalar(checker, node, arguments[index], integer);
		if (status != 0)
			return status;
	}

	/* atomicStore gives nothing, atomicCompareExchangeWeak a structure, the others the old value. */
	if (row->form == WGSL_BUILTIN_ATOMIC_STORE) {
		wgsl_expression_give(checker, node, 0U, WGSL_STAGE_NONE, 0U);
		return 0;
	}
	type = integer;
	if (row->form == WGSL_BUILTIN_ATOMIC_EXCHANGE) {
		status = builtin_structure(checker, node, BUILTIN_EXCHANGE, integer, 1U, integer, &type);
		if (status != 0)
			return status;
	}
	wgsl_expression_give(checker, node, type, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the atomic function. */
	return 0;
}

/* Takes a value of a scalar type as that type. */
static int
builtin_scalar(
	struct wgsl_checker *checker,
	uint32_t node,
	uint32_t argument,
	uint32_t type)
{
	int status;

	/* A value that does not convert refuses the call. */
	status = wgsl_builtin_take(checker, node, argument, type);
	if (status != 0)
		return status;

	/* Succeeded: the value is taken. */
	return 0;
}

/*
 * workgroupUniformLoad takes a pointer of the workgroup space to a
 * constructible type, which it gives, or to an atomic, whose integer it gives.
 */
static int
builtin_uniform_load(
	struct wgsl_checker *checker,
	uint32_t node,
	const struct wgsl_type *view)
{
	const struct wgsl_type *store;
	uint32_t type;
	int status;

	/* The memory the pointer is of. */
	store = wgsl_type_at(&checker->checked->types, view->element);
	type = view->element;
	if (store->kind == WGSL_TYPE_ATOMIC)
		type = store->element;
	if (view->count != (uint32_t)WGSL_SPACE_WORKGROUP ||
	    (store->kind != WGSL_TYPE_ATOMIC && (store->flags & WGSL_TYPE_CONSTRUCTIBLE) == 0)) {
		status = builtin_refuse(checker, node);
		return status;
	}
	wgsl_expression_give(checker, node, type, WGSL_STAGE_RUNTIME, 0U);

	/* Succeeded: the value of the memory. */
	return 0;
}

/* Gives the types of a function of given types. */
static const struct builtin_fixed *
builtin_fixed_find(
	uint32_t name)
{
	uint32_t index;
	uint32_t count;

	/* The list is short, so it is looked through. */
	count = (uint32_t)(sizeof(builtin_fixed_rows) / sizeof(builtin_fixed_rows[0]));
	for (index = 0; index < count; index++) {
		if (builtin_fixed_rows[index].name == name)
			return &builtin_fixed_rows[index];
	}

	/* Every row of the form has its types, so this is not reached. */
	return &builtin_fixed_rows[0];
}

/* Refuses the call of a node whose arguments do not fit the function. */
static int
builtin_refuse(
	struct wgsl_checker *checker,
	uint32_t node)
{
	int status;

	/* The refusal is the whole call's. */
	status = wgsl_check_refuse(checker, node, WGSL_BUILTIN_NOT_FIT);
	return status;
}
