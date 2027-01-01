/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the values of the built-in functions of WGSL
 * (libbrowser/wgsl/evaluate.c and its files): every function that has a value
 * with every kind and shape it takes, the numbers of single precision bit for
 * bit, the domains and the refusals of the arguments, the check of the
 * arguments that are known, the floating point functions of the host's libm
 * against its long double, and random calls.
 *
 * Every expected number and text is written by hand from the language's
 * rules, not taken from a run of the code.
 */

#include "wgsl/evaluate.h"
#include "wgsl/names.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The random numbers each libm function is compared on, the random calls and the longest run of bytes. */
#define LIBM_SAMPLES	100000L
#define MUTATIONS	100000L
#define MUTATION_BYTES	256U

/* The most arguments a built-in function has, and how many functions have a value. */
#define ARGUMENTS	4U
#define VALUED_FUNCTIONS	80U

/* The kinds as the tables write them. */
#define KB	WGSL_TYPE_BOOL
#define KI	WGSL_TYPE_I32
#define KU	WGSL_TYPE_U32
#define KF	WGSL_TYPE_F32
#define KH	WGSL_TYPE_F16
#define KN	WGSL_TYPE_ABSTRACT_INT
#define KX	WGSL_TYPE_ABSTRACT_FLOAT

/* One argument or result as the tables write it. */
#define S(kind, a)		{kind, 1, 1, {a}}
#define V2(kind, a, b)		{kind, 1, 2, {a, b}}
#define V3(kind, a, b, c)	{kind, 1, 3, {a, b, c}}
#define V4(kind, a, b, c, d)	{kind, 1, 4, {a, b, c, d}}
#define VN(kind, n, ...)	{kind, 1, n, {__VA_ARGS__}}
#define MAT(kind, c, r, ...)	{kind, c, r, {__VA_ARGS__}}

/* The sets of kinds a function takes. */
#define BIT_K(k)	(1U << (k))
#define KINDS_B		BIT_K(KB)
#define KINDS_REAL	(BIT_K(KF) | BIT_K(KX))
#define KINDS_NUMBER	(BIT_K(KI) | BIT_K(KU) | BIT_K(KF) | BIT_K(KN) | BIT_K(KX))
#define KINDS_SIGNED	(BIT_K(KI) | BIT_K(KF) | BIT_K(KN) | BIT_K(KX))
#define KINDS_ANY	(KINDS_NUMBER | BIT_K(KB))
#define KINDS_INTEGER	(BIT_K(KI) | BIT_K(KU))
#define KINDS_F		BIT_K(KF)
#define KINDS_I		BIT_K(KI)
#define KINDS_U		BIT_K(KU)

/* The sets of shapes: a scalar, vectors of 2 to 4 components and matrices. */
#define SHAPE_SCALAR	1U
#define SHAPE_VEC2	2U
#define SHAPE_VEC3	4U
#define SHAPE_VEC4	8U
#define SHAPE_MATRIX	16U
#define SHAPES_ALL	(SHAPE_SCALAR | SHAPE_VEC2 | SHAPE_VEC3 | SHAPE_VEC4)
#define SHAPES_VECTOR	(SHAPE_VEC2 | SHAPE_VEC3 | SHAPE_VEC4)

/* Pi and its parts in single and double precision, and one degree and one radian. */
#define PI_F		0x1.921fb6p+1
#define PI_D		0x1.921fb54442d18p+1
#define HALF_PI_F	0x1.921fb6p+0
#define HALF_PI_D	0x1.921fb54442d18p+0
#define QUARTER_PI_F	0x1.921fb6p-1
#define QUARTER_PI_D	0x1.921fb54442d18p-1
#define DEGREE_D	57.29577951308232
#define RADIAN_D	0.017453292519943295

/* The texts of the refusals. */
#define OUTSIDE		"the argument is outside what the function takes"
#define BOUNDS		"the low bound is above the high bound"
#define EDGES		"the edges are the same"
#define OUTSIDE_BITS	"the bits asked for are outside the value"
#define EXPONENT	"the exponent is too large"
#define NOT_TAKEN	"these arguments are not taken"
#define NOT_F32		"the value does not fit an f32"
#define NOT_F16		"the value does not fit an f16"
#define NOT_64		"the value does not fit in 64 bits"
#define NOT_FINITE	"the value is not finite"

/* The scalars of an argument or a result, as written. */
struct lanes {
	uint32_t kind;
	uint32_t columns;
	uint32_t rows;
	double value[WGSL_MAX_LANES];
};

/* One call and the result wanted. */
struct row {
	uint32_t function;
	const char *label;
	struct lanes arguments[ARGUMENTS];
	uint32_t count;
	struct lanes want;
};

/* One call of f32 results, wanted bit for bit. */
struct bits_row {
	uint32_t function;
	const char *label;
	struct lanes arguments[ARGUMENTS];
	uint32_t count;
	uint32_t lanes;
	uint32_t bits[4];
};

/* One call that is refused with a text, or is not refused (a NULL text). */
struct refusal_row {
	uint32_t function;
	const char *label;
	struct lanes arguments[ARGUMENTS];
	uint32_t count;
	const char *refusal;
};

/* One check of the known arguments: unknown says, bit n for argument n, which ones have no value. */
struct check_row {
	uint32_t function;
	const char *label;
	struct lanes arguments[ARGUMENTS];
	uint32_t count;
	uint32_t unknown;
	const char *refusal;
};

/* What a function takes, which the calls must cover. */
struct coverage {
	uint32_t function;
	const char *name;
	uint32_t kinds;
	uint32_t shapes;
};

/* One function of one or two numbers that the host's libm gives. */
struct libm_row {
	uint32_t function;
	const char *name;
	uint32_t arguments;
	int (*domain)(double x, double y);
	long double (*reference)(long double x, long double y);
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void check(int condition, const char *format, ...);
static void section(const char *name, int *before);
static uint32_t shape_bit(const struct lanes *lanes);
static void fill(const struct lanes *lanes, union wgsl_slot *slots);
static int run(uint32_t function, const struct lanes *arguments, uint32_t count, uint32_t unknown, union wgsl_slot *result, uint32_t *result_count, const char **why);
static void cover(uint32_t function, const struct lanes *first);
static int is_floating(uint32_t kind);
static void test_values(void);
static void test_coverage(void);
static void test_numbers(void);
static void test_refusals(void);
static void test_checks(void);
static void test_libm(void);
static void check_mutations(long times);
static uint32_t random_word(void);
static float random_argument(void);
static uint32_t float_distance(float first, float second);
static int domain_all(double x, double y);
static int domain_unit(double x, double y);
static int domain_open_unit(double x, double y);
static int domain_one_up(double x, double y);
static int domain_positive(double x, double y);
static int domain_not_negative(double x, double y);
static int domain_pow(double x, double y);
static long double reference_acos(long double x, long double y);
static long double reference_acosh(long double x, long double y);
static long double reference_asin(long double x, long double y);
static long double reference_asinh(long double x, long double y);
static long double reference_atan(long double x, long double y);
static long double reference_atanh(long double x, long double y);
static long double reference_atan2(long double x, long double y);
static long double reference_cos(long double x, long double y);
static long double reference_cosh(long double x, long double y);
static long double reference_exp(long double x, long double y);
static long double reference_exp2(long double x, long double y);
static long double reference_sin(long double x, long double y);
static long double reference_sinh(long double x, long double y);
static long double reference_tan(long double x, long double y);
static long double reference_tanh(long double x, long double y);
static long double reference_log(long double x, long double y);
static long double reference_log2(long double x, long double y);
static long double reference_sqrt(long double x, long double y);
static long double reference_inverse_sqrt(long double x, long double y);
static long double reference_pow(long double x, long double y);

/* The checks that failed, and the calls made for each function with the kinds and shapes they covered. */
static int failures;
static uint32_t covered_rows[WGSL_PREDECLARED_COUNT];
static uint32_t covered_kinds[WGSL_PREDECLARED_COUNT];
static uint32_t covered_shapes[WGSL_PREDECLARED_COUNT];

/* Every built-in function that has a value, with the kinds and shapes its calls must cover. */
static const struct coverage coverage_table[VALUED_FUNCTIONS] = {
	{WGSL_NAME_ALL, "all", KINDS_B, SHAPES_ALL}, {WGSL_NAME_ANY, "any", KINDS_B, SHAPES_ALL},
	{WGSL_NAME_SELECT, "select", KINDS_ANY, SHAPES_ALL},
	{WGSL_NAME_ABS, "abs", KINDS_NUMBER, SHAPES_ALL}, {WGSL_NAME_ACOS, "acos", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_ACOSH, "acosh", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_ASIN, "asin", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_ASINH, "asinh", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_ATAN, "atan", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_ATANH, "atanh", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_ATAN2, "atan2", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_CEIL, "ceil", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_CLAMP, "clamp", KINDS_NUMBER, SHAPES_ALL},
	{WGSL_NAME_COS, "cos", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_COSH, "cosh", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "countLeadingZeros", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "countTrailingZeros", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_CROSS, "cross", KINDS_REAL, SHAPE_VEC3}, {WGSL_NAME_DEGREES, "degrees", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_DETERMINANT, "determinant", KINDS_REAL, SHAPE_MATRIX},
	{WGSL_NAME_DISTANCE, "distance", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_DOT, "dot", KINDS_NUMBER, SHAPES_VECTOR},
	{WGSL_NAME_DOT4_U8_PACKED, "dot4U8Packed", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_DOT4_I8_PACKED, "dot4I8Packed", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_EXP, "exp", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_EXP2, "exp2", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_EXTRACT_BITS, "extractBits", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_FACE_FORWARD, "faceForward", KINDS_REAL, SHAPES_VECTOR},
	{WGSL_NAME_FIRST_LEADING_BIT, "firstLeadingBit", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_FIRST_TRAILING_BIT, "firstTrailingBit", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_FLOOR, "floor", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_FMA, "fma", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_FRACT, "fract", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_FREXP, "frexp", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_INSERT_BITS, "insertBits", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_LDEXP, "ldexp", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_LENGTH, "length", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_LOG, "log", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_LOG2, "log2", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_MAX, "max", KINDS_NUMBER, SHAPES_ALL}, {WGSL_NAME_MIN, "min", KINDS_NUMBER, SHAPES_ALL},
	{WGSL_NAME_MIX, "mix", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_MODF, "modf", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_NORMALIZE, "normalize", KINDS_REAL, SHAPES_VECTOR}, {WGSL_NAME_POW, "pow", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16", KINDS_F, SHAPES_ALL},
	{WGSL_NAME_RADIANS, "radians", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_REFLECT, "reflect", KINDS_REAL, SHAPES_VECTOR},
	{WGSL_NAME_REFRACT, "refract", KINDS_REAL, SHAPES_VECTOR},
	{WGSL_NAME_REVERSE_BITS, "reverseBits", KINDS_INTEGER, SHAPES_ALL},
	{WGSL_NAME_ROUND, "round", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_SATURATE, "saturate", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_SIGN, "sign", KINDS_SIGNED, SHAPES_ALL}, {WGSL_NAME_SIN, "sin", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_SINH, "sinh", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_SMOOTHSTEP, "smoothstep", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_SQRT, "sqrt", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_STEP, "step", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_TAN, "tan", KINDS_REAL, SHAPES_ALL}, {WGSL_NAME_TANH, "tanh", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_TRANSPOSE, "transpose", KINDS_REAL, SHAPE_MATRIX},
	{WGSL_NAME_TRUNC, "trunc", KINDS_REAL, SHAPES_ALL},
	{WGSL_NAME_PACK4X8SNORM, "pack4x8snorm", KINDS_F, SHAPE_VEC4},
	{WGSL_NAME_PACK4X8UNORM, "pack4x8unorm", KINDS_F, SHAPE_VEC4},
	{WGSL_NAME_PACK4X_I8, "pack4xI8", KINDS_I, SHAPE_VEC4},
	{WGSL_NAME_PACK4X_U8, "pack4xU8", KINDS_U, SHAPE_VEC4},
	{WGSL_NAME_PACK4X_I8_CLAMP, "pack4xI8Clamp", KINDS_I, SHAPE_VEC4},
	{WGSL_NAME_PACK4X_U8_CLAMP, "pack4xU8Clamp", KINDS_U, SHAPE_VEC4},
	{WGSL_NAME_PACK2X16SNORM, "pack2x16snorm", KINDS_F, SHAPE_VEC2},
	{WGSL_NAME_PACK2X16UNORM, "pack2x16unorm", KINDS_F, SHAPE_VEC2},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float", KINDS_F, SHAPE_VEC2},
	{WGSL_NAME_UNPACK4X8SNORM, "unpack4x8snorm", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK4X8UNORM, "unpack4x8unorm", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK4X_I8, "unpack4xI8", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK4X_U8, "unpack4xU8", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK2X16SNORM, "unpack2x16snorm", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK2X16UNORM, "unpack2x16unorm", KINDS_U, SHAPE_SCALAR},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float", KINDS_U, SHAPE_SCALAR}
};

/* The logical and integer functions. */
static const struct row logic_rows[] = {
	{WGSL_NAME_ALL, "all(true)", {S(KB, 1)}, 1, S(KB, 1)},
	{WGSL_NAME_ALL, "all(tf)", {V2(KB, 1, 0)}, 1, S(KB, 0)},
	{WGSL_NAME_ALL, "all(ttt)", {V3(KB, 1, 1, 1)}, 1, S(KB, 1)},
	{WGSL_NAME_ALL, "all(tttf)", {V4(KB, 1, 1, 1, 0)}, 1, S(KB, 0)},
	{WGSL_NAME_ANY, "any(false)", {S(KB, 0)}, 1, S(KB, 0)},
	{WGSL_NAME_ANY, "any(ft)", {V2(KB, 0, 1)}, 1, S(KB, 1)},
	{WGSL_NAME_ANY, "any(fff)", {V3(KB, 0, 0, 0)}, 1, S(KB, 0)},
	{WGSL_NAME_ANY, "any(ffft)", {V4(KB, 0, 0, 0, 1)}, 1, S(KB, 1)},
	{WGSL_NAME_SELECT, "select(bool)", {S(KB, 0), S(KB, 1), S(KB, 1)}, 3, S(KB, 1)},
	{WGSL_NAME_SELECT, "select(i32)", {S(KI, 1), S(KI, 2), S(KB, 0)}, 3, S(KI, 1)},
	{WGSL_NAME_SELECT, "select(vec2u)", {V2(KU, 1, 2), V2(KU, 3, 4), V2(KB, 1, 0)}, 3, V2(KU, 3, 2)},
	{WGSL_NAME_SELECT, "select(vec3f, bool)", {V3(KF, 1, 2, 3), V3(KF, 4, 5, 6), S(KB, 1)}, 3, V3(KF, 4, 5, 6)},
	{WGSL_NAME_SELECT, "select(vec4 abstract int)", {V4(KN, 1, 2, 3, 4), V4(KN, 5, 6, 7, 8), V4(KB, 0, 1, 0, 1)}, 3, V4(KN, 1, 6, 3, 8)},
	{WGSL_NAME_SELECT, "select(vec2 abstract float)", {V2(KX, 1.5, 2.5), V2(KX, -1.5, -2.5), S(KB, 0)}, 3, V2(KX, 1.5, 2.5)},
	{WGSL_NAME_ABS, "abs(-5i)", {S(KI, -5)}, 1, S(KI, 5)},
	{WGSL_NAME_ABS, "abs(lowest i32)", {S(KI, -2147483648.0)}, 1, S(KI, -2147483648.0)},
	{WGSL_NAME_ABS, "abs(highest u32)", {S(KU, 4294967295.0)}, 1, S(KU, 4294967295.0)},
	{WGSL_NAME_ABS, "abs(lowest abstract int)", {S(KN, -9223372036854775808.0)}, 1, S(KN, -9223372036854775808.0)},
	{WGSL_NAME_ABS, "abs(vec2f)", {V2(KF, -1.5, -0.0)}, 1, V2(KF, 1.5, 0.0)},
	{WGSL_NAME_ABS, "abs(vec3 abstract int)", {V3(KN, -7, 0, 7)}, 1, V3(KN, 7, 0, 7)},
	{WGSL_NAME_ABS, "abs(vec4 abstract float)", {V4(KX, -2.5, 2.5, -1e300, 0.25)}, 1, V4(KX, 2.5, 2.5, 1e300, 0.25)},
	{WGSL_NAME_SIGN, "sign(-9i)", {S(KI, -9)}, 1, S(KI, -1)},
	{WGSL_NAME_SIGN, "sign(vec2f)", {V2(KF, -0.0, 3.5)}, 1, V2(KF, 0.0, 1.0)},
	{WGSL_NAME_SIGN, "sign(vec3 abstract int)", {V3(KN, -100, 0, 100)}, 1, V3(KN, -1, 0, 1)},
	{WGSL_NAME_SIGN, "sign(vec4 abstract float)", {V4(KX, -0.5, 0.0, 2.0, -3.0)}, 1, V4(KX, -1.0, 0.0, 1.0, -1.0)},
	{WGSL_NAME_MAX, "max(i32)", {S(KI, -3), S(KI, 2)}, 2, S(KI, 2)},
	{WGSL_NAME_MAX, "max(u32)", {S(KU, 1), S(KU, 4294967295.0)}, 2, S(KU, 4294967295.0)},
	{WGSL_NAME_MAX, "max(vec2f zeros)", {V2(KF, -0.0, 1), V2(KF, 0.0, -1)}, 2, V2(KF, -0.0, 1)},
	{WGSL_NAME_MAX, "max(vec3 abstract int)", {V3(KN, 1, 2, 3), V3(KN, 3, 2, 1)}, 2, V3(KN, 3, 2, 3)},
	{WGSL_NAME_MAX, "max(vec4 abstract float)", {V4(KX, 1, -1, 0.5, 2), V4(KX, 0, 0, 0.75, -2)}, 2, V4(KX, 1, 0, 0.75, 2)},
	{WGSL_NAME_MIN, "min(i32)", {S(KI, -3), S(KI, 2)}, 2, S(KI, -3)},
	{WGSL_NAME_MIN, "min(u32)", {S(KU, 1), S(KU, 4294967295.0)}, 2, S(KU, 1)},
	{WGSL_NAME_MIN, "min(vec2f zeros)", {V2(KF, 0.0, -0.0), V2(KF, -0.0, 0.0)}, 2, V2(KF, 0.0, -0.0)},
	{WGSL_NAME_MIN, "min(vec3 abstract int)", {V3(KN, 1, 2, 3), V3(KN, 3, 2, 1)}, 2, V3(KN, 1, 2, 1)},
	{WGSL_NAME_MIN, "min(vec4 abstract float)", {V4(KX, 1, -1, 0.5, 2), V4(KX, 0, 0, 0.75, -2)}, 2, V4(KX, 0, -1, 0.5, -2)},
	{WGSL_NAME_CLAMP, "clamp(i32)", {S(KI, -7), S(KI, -5), S(KI, 5)}, 3, S(KI, -5)},
	{WGSL_NAME_CLAMP, "clamp(u32)", {S(KU, 10), S(KU, 2), S(KU, 8)}, 3, S(KU, 8)},
	{WGSL_NAME_CLAMP, "clamp(vec2f)", {V2(KF, 0.5, -3), V2(KF, 0, 0), V2(KF, 1, 1)}, 3, V2(KF, 0.5, 0)},
	{WGSL_NAME_CLAMP, "clamp(vec3 abstract int)", {V3(KN, 10, 0, -10), V3(KN, -1, -1, -1), V3(KN, 1, 1, 1)}, 3, V3(KN, 1, 0, -1)},
	{WGSL_NAME_CLAMP, "clamp(vec4 abstract float)", {V4(KX, 2, -2, 0.5, 3), V4(KX, 0, 0, 0, 3), V4(KX, 1, 1, 1, 3)}, 3, V4(KX, 1, 0, 0.5, 3)},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "clz(0u)", {S(KU, 0)}, 1, S(KU, 32)},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "clz(1i)", {S(KI, 1)}, 1, S(KI, 31)},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "clz(vec2u)", {V2(KU, 2147483648.0, 65536)}, 1, V2(KU, 0, 15)},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "clz(vec3i)", {V3(KI, -1, 0, 255)}, 1, V3(KI, 0, 32, 24)},
	{WGSL_NAME_COUNT_LEADING_ZEROS, "clz(vec4u)", {V4(KU, 1, 3, 7, 65535)}, 1, V4(KU, 31, 30, 29, 16)},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits(-1i)", {S(KI, -1)}, 1, S(KI, 32)},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits(0u)", {S(KU, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits(vec2u)", {V2(KU, 7, 4294967295.0)}, 1, V2(KU, 3, 32)},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits(vec3i)", {V3(KI, -2147483648.0, 5, -2)}, 1, V3(KI, 1, 2, 31)},
	{WGSL_NAME_COUNT_ONE_BITS, "countOneBits(vec4u)", {V4(KU, 4042322160.0, 1, 2, 3)}, 1, V4(KU, 16, 1, 1, 2)},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "ctz(0u)", {S(KU, 0)}, 1, S(KU, 32)},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "ctz(lowest i32)", {S(KI, -2147483648.0)}, 1, S(KI, 31)},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "ctz(vec2u)", {V2(KU, 8, 1)}, 1, V2(KU, 3, 0)},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "ctz(vec3i)", {V3(KI, -1, 12, 0)}, 1, V3(KI, 0, 2, 32)},
	{WGSL_NAME_COUNT_TRAILING_ZEROS, "ctz(vec4u)", {V4(KU, 4294967294.0, 1024, 2147483648.0, 6)}, 1, V4(KU, 1, 10, 31, 1)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(-2i)", {S(KI, -2)}, 1, S(KI, 0)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(-1i)", {S(KI, -1)}, 1, S(KI, -1)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(0i)", {S(KI, 0)}, 1, S(KI, -1)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(1i << 30)", {S(KI, 1073741824)}, 1, S(KI, 30)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(0x80000000u)", {S(KU, 2147483648.0)}, 1, S(KU, 31)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(0u)", {S(KU, 0)}, 1, S(KU, 4294967295.0)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(vec2u)", {V2(KU, 1, 255)}, 1, V2(KU, 0, 7)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(vec3i)", {V3(KI, -3, 1, 6)}, 1, V3(KI, 1, 0, 2)},
	{WGSL_NAME_FIRST_LEADING_BIT, "flb(vec4u)", {V4(KU, 2, 4, 8, 16)}, 1, V4(KU, 1, 2, 3, 4)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(0i)", {S(KI, 0)}, 1, S(KI, -1)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(0u)", {S(KU, 0)}, 1, S(KU, 4294967295.0)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(12i)", {S(KI, 12)}, 1, S(KI, 2)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(vec2u)", {V2(KU, 2147483648.0, 1)}, 1, V2(KU, 31, 0)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(vec3i)", {V3(KI, -1, -2, -4)}, 1, V3(KI, 0, 1, 2)},
	{WGSL_NAME_FIRST_TRAILING_BIT, "ftb(vec4u)", {V4(KU, 2, 4, 40, 65536)}, 1, V4(KU, 1, 2, 3, 16)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(1u)", {S(KU, 1)}, 1, S(KU, 2147483648.0)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(1i)", {S(KI, 1)}, 1, S(KI, -2147483648.0)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(high u32)", {S(KU, 2147483648.0)}, 1, S(KU, 1)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(vec2i)", {V2(KI, -1, 0)}, 1, V2(KI, -1, 0)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(vec3u)", {V3(KU, 240, 3, 256)}, 1, V3(KU, 251658240, 3221225472.0, 8388608)},
	{WGSL_NAME_REVERSE_BITS, "reverseBits(vec4i)", {V4(KI, 2, 4, 8, 16)}, 1, V4(KI, 1073741824, 536870912, 268435456, 134217728)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(-1, 0, 32)", {S(KI, -1), S(KU, 0), S(KU, 32)}, 3, S(KI, -1)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(0xffu, 4, 4)", {S(KU, 255), S(KU, 4), S(KU, 4)}, 3, S(KU, 15)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(-16, 4, 4)", {S(KI, -16), S(KU, 4), S(KU, 4)}, 3, S(KI, -1)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(0xffu, 32, 0)", {S(KU, 255), S(KU, 32), S(KU, 0)}, 3, S(KU, 0)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(vec2u, 16, 16)", {V2(KU, 2882338816.0, 305419896), S(KU, 16), S(KU, 16)}, 3, V2(KU, 43981, 4660)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(vec3i, 0, 8)", {V3(KI, 127, 128, -1), S(KU, 0), S(KU, 8)}, 3, V3(KI, 127, -128, -1)},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(vec4u, 1, 1)", {V4(KU, 1, 2, 3, 4), S(KU, 1), S(KU, 1)}, 3, V4(KU, 0, 1, 1, 0)},
	{WGSL_NAME_INSERT_BITS, "insertBits(0u, 5u, 4, 3)", {S(KU, 0), S(KU, 5), S(KU, 4), S(KU, 3)}, 4, S(KU, 80)},
	{WGSL_NAME_INSERT_BITS, "insertBits(7, 1, 32, 0)", {S(KI, 7), S(KI, 1), S(KU, 32), S(KU, 0)}, 4, S(KI, 7)},
	{WGSL_NAME_INSERT_BITS, "insertBits(all ones, 0, 8, 16)", {S(KU, 4294967295.0), S(KU, 0), S(KU, 8), S(KU, 16)}, 4, S(KU, 4278190335.0)},
	{WGSL_NAME_INSERT_BITS, "insertBits(vec2i, 31, 1)", {V2(KI, 0, 0), V2(KI, -1, 1), S(KU, 31), S(KU, 1)}, 4, V2(KI, -2147483648.0, -2147483648.0)},
	{WGSL_NAME_INSERT_BITS, "insertBits(vec3u, 0, 32)", {V3(KU, 1, 2, 3), V3(KU, 9, 8, 7), S(KU, 0), S(KU, 32)}, 4, V3(KU, 9, 8, 7)},
	{WGSL_NAME_INSERT_BITS, "insertBits(vec4i, 0, 2)", {V4(KI, -1, -1, -1, -1), V4(KI, 0, 1, 2, 3), S(KU, 0), S(KU, 2)}, 4, V4(KI, -4, -3, -2, -1)}
};

/* The functions of one component of a floating point kind. */
static const struct row real_rows[] = {
	{WGSL_NAME_ACOS, "acos(1)", {S(KF, 1)}, 1, S(KF, 0)},
	{WGSL_NAME_ACOS, "acos(vec2)", {V2(KX, 1, -1)}, 1, V2(KX, 0, PI_D)},
	{WGSL_NAME_ACOS, "acos(vec3f)", {V3(KF, -1, 0, 1)}, 1, V3(KF, PI_F, HALF_PI_F, 0)},
	{WGSL_NAME_ACOS, "acos(vec4)", {V4(KX, 1, 1, 0, -1)}, 1, V4(KX, 0, 0, HALF_PI_D, PI_D)},
	{WGSL_NAME_ACOSH, "acosh(1)", {S(KF, 1)}, 1, S(KF, 0)},
	{WGSL_NAME_ACOSH, "acosh(vec2)", {V2(KX, 1, 1)}, 1, V2(KX, 0, 0)},
	{WGSL_NAME_ACOSH, "acosh(vec3f)", {V3(KF, 1, 1, 1)}, 1, V3(KF, 0, 0, 0)},
	{WGSL_NAME_ACOSH, "acosh(vec4)", {V4(KX, 1, 1, 1, 1)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_ASIN, "asin(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_ASIN, "asin(vec2)", {V2(KX, 1, -1)}, 1, V2(KX, HALF_PI_D, -HALF_PI_D)},
	{WGSL_NAME_ASIN, "asin(vec3f)", {V3(KF, 1, 0, -0.0)}, 1, V3(KF, HALF_PI_F, 0, -0.0)},
	{WGSL_NAME_ASIN, "asin(vec4)", {V4(KX, 0, 1, 0, 1)}, 1, V4(KX, 0, HALF_PI_D, 0, HALF_PI_D)},
	{WGSL_NAME_ASINH, "asinh(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_ASINH, "asinh(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 0, -0.0)},
	{WGSL_NAME_ASINH, "asinh(vec3f)", {V3(KF, -0.0, 0, 0)}, 1, V3(KF, -0.0, 0, 0)},
	{WGSL_NAME_ASINH, "asinh(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_ATAN, "atan(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_ATAN, "atan(vec2)", {V2(KX, 1, -1)}, 1, V2(KX, QUARTER_PI_D, -QUARTER_PI_D)},
	{WGSL_NAME_ATAN, "atan(vec3f)", {V3(KF, 1, -1, 0)}, 1, V3(KF, QUARTER_PI_F, -QUARTER_PI_F, 0)},
	{WGSL_NAME_ATAN, "atan(vec4)", {V4(KX, 0, 1, 0, 1)}, 1, V4(KX, 0, QUARTER_PI_D, 0, QUARTER_PI_D)},
	{WGSL_NAME_ATANH, "atanh(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_ATANH, "atanh(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 0, -0.0)},
	{WGSL_NAME_ATANH, "atanh(vec3f)", {V3(KF, 0, 0, 0)}, 1, V3(KF, 0, 0, 0)},
	{WGSL_NAME_ATANH, "atanh(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_ATAN2, "atan2(0, 0)", {S(KF, 0), S(KF, 0)}, 2, S(KF, 0)},
	{WGSL_NAME_ATAN2, "atan2(vec2)", {V2(KX, 1, 1), V2(KX, 1, 0)}, 2, V2(KX, QUARTER_PI_D, HALF_PI_D)},
	{WGSL_NAME_ATAN2, "atan2(vec3f)", {V3(KF, 0, 1, -1), V3(KF, -1, 0, 0)}, 2, V3(KF, PI_F, HALF_PI_F, -HALF_PI_F)},
	{WGSL_NAME_ATAN2, "atan2(vec4)", {V4(KX, 0, 0, 1, -1), V4(KX, 1, -1, 1, 1)}, 2, V4(KX, 0, PI_D, QUARTER_PI_D, -QUARTER_PI_D)},
	{WGSL_NAME_CEIL, "ceil(1.25)", {S(KF, 1.25)}, 1, S(KF, 2)},
	{WGSL_NAME_CEIL, "ceil(vec2)", {V2(KX, -0.5, -1.5)}, 1, V2(KX, -0.0, -1)},
	{WGSL_NAME_CEIL, "ceil(vec3f)", {V3(KF, 0, 2, 2.5)}, 1, V3(KF, 0, 2, 3)},
	{WGSL_NAME_CEIL, "ceil(vec4)", {V4(KX, 0.25, -2.25, 7, -7)}, 1, V4(KX, 1, -2, 7, -7)},
	{WGSL_NAME_FLOOR, "floor(1.75)", {S(KF, 1.75)}, 1, S(KF, 1)},
	{WGSL_NAME_FLOOR, "floor(vec2)", {V2(KX, -0.5, 2)}, 1, V2(KX, -1, 2)},
	{WGSL_NAME_FLOOR, "floor(vec3f)", {V3(KF, -0.0, -1.5, 2.5)}, 1, V3(KF, -0.0, -2, 2)},
	{WGSL_NAME_FLOOR, "floor(vec4)", {V4(KX, 0.25, -2.25, 7, -7)}, 1, V4(KX, 0, -3, 7, -7)},
	{WGSL_NAME_TRUNC, "trunc(-1.75)", {S(KF, -1.75)}, 1, S(KF, -1)},
	{WGSL_NAME_TRUNC, "trunc(vec2)", {V2(KX, 1.75, -0.5)}, 1, V2(KX, 1, -0.0)},
	{WGSL_NAME_TRUNC, "trunc(vec3f)", {V3(KF, 0, 2.5, -2.5)}, 1, V3(KF, 0, 2, -2)},
	{WGSL_NAME_TRUNC, "trunc(vec4)", {V4(KX, 100.5, -100.5, 0.5, 3)}, 1, V4(KX, 100, -100, 0, 3)},
	{WGSL_NAME_ROUND, "round(0.5)", {S(KF, 0.5)}, 1, S(KF, 0)},
	{WGSL_NAME_ROUND, "round(1.5)", {S(KF, 1.5)}, 1, S(KF, 2)},
	{WGSL_NAME_ROUND, "round(-2.5)", {S(KF, -2.5)}, 1, S(KF, -2)},
	{WGSL_NAME_ROUND, "round(vec2)", {V2(KX, 2.5, -1.5)}, 1, V2(KX, 2, -2)},
	{WGSL_NAME_ROUND, "round(vec3f)", {V3(KF, 3.5, -3.5, 2.25)}, 1, V3(KF, 4, -4, 2)},
	{WGSL_NAME_ROUND, "round(vec4)", {V4(KX, 4503599627370497.0, -0.75, 0.75, 7)}, 1, V4(KX, 4503599627370497.0, -1, 1, 7)},
	{WGSL_NAME_COS, "cos(0)", {S(KF, 0)}, 1, S(KF, 1)},
	{WGSL_NAME_COS, "cos(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 1, 1)},
	{WGSL_NAME_COS, "cos(vec3f)", {V3(KF, 0, 0, 0)}, 1, V3(KF, 1, 1, 1)},
	{WGSL_NAME_COS, "cos(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 1, 1, 1, 1)},
	{WGSL_NAME_SIN, "sin(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_SIN, "sin(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 0, -0.0)},
	{WGSL_NAME_SIN, "sin(vec3f)", {V3(KF, 0, 0, -0.0)}, 1, V3(KF, 0, 0, -0.0)},
	{WGSL_NAME_SIN, "sin(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_TAN, "tan(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_TAN, "tan(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 0, -0.0)},
	{WGSL_NAME_TAN, "tan(vec3f)", {V3(KF, 0, 0, 0)}, 1, V3(KF, 0, 0, 0)},
	{WGSL_NAME_TAN, "tan(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_COSH, "cosh(0)", {S(KF, 0)}, 1, S(KF, 1)},
	{WGSL_NAME_COSH, "cosh(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 1, 1)},
	{WGSL_NAME_COSH, "cosh(vec3f)", {V3(KF, 0, 0, 0)}, 1, V3(KF, 1, 1, 1)},
	{WGSL_NAME_COSH, "cosh(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 1, 1, 1, 1)},
	{WGSL_NAME_SINH, "sinh(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_SINH, "sinh(vec2)", {V2(KX, 0, -0.0)}, 1, V2(KX, 0, -0.0)},
	{WGSL_NAME_SINH, "sinh(vec3f)", {V3(KF, 0, 0, 0)}, 1, V3(KF, 0, 0, 0)},
	{WGSL_NAME_SINH, "sinh(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_TANH, "tanh(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_TANH, "tanh(vec2)", {V2(KX, 100, -100)}, 1, V2(KX, 1, -1)},
	{WGSL_NAME_TANH, "tanh(vec3f)", {V3(KF, 100, 0, -100)}, 1, V3(KF, 1, 0, -1)},
	{WGSL_NAME_TANH, "tanh(vec4)", {V4(KX, 0, -0.0, 0, 0)}, 1, V4(KX, 0, -0.0, 0, 0)},
	{WGSL_NAME_EXP, "exp(0)", {S(KF, 0)}, 1, S(KF, 1)},
	{WGSL_NAME_EXP, "exp(vec2)", {V2(KX, 0, 1)}, 1, V2(KX, 1, 0x1.5bf0a8b145769p+1)},
	{WGSL_NAME_EXP, "exp(vec3f)", {V3(KF, 0, -0.0, 0)}, 1, V3(KF, 1, 1, 1)},
	{WGSL_NAME_EXP, "exp(vec4)", {V4(KX, 0, 0, 0, 0)}, 1, V4(KX, 1, 1, 1, 1)},
	{WGSL_NAME_EXP2, "exp2(3)", {S(KF, 3)}, 1, S(KF, 8)},
	{WGSL_NAME_EXP2, "exp2(vec2)", {V2(KX, 0, -1)}, 1, V2(KX, 1, 0.5)},
	{WGSL_NAME_EXP2, "exp2(vec3f)", {V3(KF, 1, 2, 10)}, 1, V3(KF, 2, 4, 1024)},
	{WGSL_NAME_EXP2, "exp2(vec4)", {V4(KX, 0, 4, -2, 8)}, 1, V4(KX, 1, 16, 0.25, 256)},
	{WGSL_NAME_LOG, "log(1)", {S(KF, 1)}, 1, S(KF, 0)},
	{WGSL_NAME_LOG, "log(vec2)", {V2(KX, 1, 1)}, 1, V2(KX, 0, 0)},
	{WGSL_NAME_LOG, "log(vec3f)", {V3(KF, 1, 1, 1)}, 1, V3(KF, 0, 0, 0)},
	{WGSL_NAME_LOG, "log(vec4)", {V4(KX, 1, 1, 1, 1)}, 1, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_LOG2, "log2(8)", {S(KF, 8)}, 1, S(KF, 3)},
	{WGSL_NAME_LOG2, "log2(vec2)", {V2(KX, 1, 0.5)}, 1, V2(KX, 0, -1)},
	{WGSL_NAME_LOG2, "log2(vec3f)", {V3(KF, 2, 4, 1024)}, 1, V3(KF, 1, 2, 10)},
	{WGSL_NAME_LOG2, "log2(vec4)", {V4(KX, 16, 0.25, 256, 1)}, 1, V4(KX, 4, -2, 8, 0)},
	{WGSL_NAME_SQRT, "sqrt(4)", {S(KF, 4)}, 1, S(KF, 2)},
	{WGSL_NAME_SQRT, "sqrt(vec2)", {V2(KX, 9, -0.0)}, 1, V2(KX, 3, -0.0)},
	{WGSL_NAME_SQRT, "sqrt(vec3f)", {V3(KF, 16, 25, 0)}, 1, V3(KF, 4, 5, 0)},
	{WGSL_NAME_SQRT, "sqrt(vec4)", {V4(KX, 1, 4, 100, 0.25)}, 1, V4(KX, 1, 2, 10, 0.5)},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(4)", {S(KF, 4)}, 1, S(KF, 0.5)},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(vec2)", {V2(KX, 1, 0.25)}, 1, V2(KX, 1, 2)},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(vec3f)", {V3(KF, 16, 64, 1)}, 1, V3(KF, 0.25, 0.125, 1)},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(vec4)", {V4(KX, 0.0625, 4, 100, 1)}, 1, V4(KX, 4, 0.5, 0.1, 1)},
	{WGSL_NAME_POW, "pow(2, 3)", {S(KF, 2), S(KF, 3)}, 2, S(KF, 8)},
	{WGSL_NAME_POW, "pow(vec2)", {V2(KX, 0, 1), V2(KX, 2, 1e30)}, 2, V2(KX, 0, 1)},
	{WGSL_NAME_POW, "pow(vec3f)", {V3(KF, 4, 2, 0), V3(KF, 0.5, -2, 2)}, 2, V3(KF, 2, 0.25, 0)},
	{WGSL_NAME_POW, "pow(vec4)", {V4(KX, 3, 10, 0.5, 16), V4(KX, 2, 3, -1, 0.25)}, 2, V4(KX, 9, 1000, 2, 2)},
	{WGSL_NAME_FRACT, "fract(1.25)", {S(KF, 1.25)}, 1, S(KF, 0.25)},
	{WGSL_NAME_FRACT, "fract(vec2)", {V2(KX, -0.25, 3)}, 1, V2(KX, 0.75, 0)},
	{WGSL_NAME_FRACT, "fract(tiny negative f32)", {V3(KF, -0x1.b7cdfep-34, 2.5, -2.5)}, 1, V3(KF, 1, 0.5, 0.5)},
	{WGSL_NAME_FRACT, "fract(vec4)", {V4(KX, 0, 7.75, -7.75, 100)}, 1, V4(KX, 0, 0.75, 0.25, 0)},
	{WGSL_NAME_SATURATE, "saturate(-1)", {S(KF, -1)}, 1, S(KF, 0)},
	{WGSL_NAME_SATURATE, "saturate(vec2)", {V2(KX, 0.5, 7)}, 1, V2(KX, 0.5, 1)},
	{WGSL_NAME_SATURATE, "saturate(vec3f)", {V3(KF, 1, 0, 0.25)}, 1, V3(KF, 1, 0, 0.25)},
	{WGSL_NAME_SATURATE, "saturate(vec4)", {V4(KX, -5, 5, 0.125, 1.5)}, 1, V4(KX, 0, 1, 0.125, 1)},
	{WGSL_NAME_STEP, "step(1, 0.5)", {S(KF, 1), S(KF, 0.5)}, 2, S(KF, 0)},
	{WGSL_NAME_STEP, "step(vec2)", {V2(KX, 0.5, 2), V2(KX, 1, 2)}, 2, V2(KX, 1, 1)},
	{WGSL_NAME_STEP, "step(vec3f)", {V3(KF, 0, 0, 0), V3(KF, -1, 0, 1)}, 2, V3(KF, 0, 1, 1)},
	{WGSL_NAME_STEP, "step(vec4)", {V4(KX, 3, 3, 3, 3), V4(KX, 2, 3, 4, -3)}, 2, V4(KX, 0, 1, 1, 0)},
	{WGSL_NAME_DEGREES, "degrees(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_DEGREES, "degrees(vec2)", {V2(KX, 0, 1)}, 1, V2(KX, 0, DEGREE_D)},
	{WGSL_NAME_DEGREES, "degrees(vec3f)", {V3(KF, 0, -0.0, 0)}, 1, V3(KF, 0, -0.0, 0)},
	{WGSL_NAME_DEGREES, "degrees(vec4)", {V4(KX, 2, -2, 0, 4)}, 1, V4(KX, 2 * DEGREE_D, -2 * DEGREE_D, 0, 4 * DEGREE_D)},
	{WGSL_NAME_RADIANS, "radians(0)", {S(KF, 0)}, 1, S(KF, 0)},
	{WGSL_NAME_RADIANS, "radians(vec2)", {V2(KX, 0, 1)}, 1, V2(KX, 0, RADIAN_D)},
	{WGSL_NAME_RADIANS, "radians(vec3f)", {V3(KF, 0, 180, -180)}, 1, V3(KF, 0, PI_F, -PI_F)},
	{WGSL_NAME_RADIANS, "radians(vec4)", {V4(KX, 2, -2, 0, 4)}, 1, V4(KX, 2 * RADIAN_D, -2 * RADIAN_D, 0, 4 * RADIAN_D)},
	{WGSL_NAME_FMA, "fma(2, 3, 4)", {S(KF, 2), S(KF, 3), S(KF, 4)}, 3, S(KF, 10)},
	{WGSL_NAME_FMA, "fma rounds the product first", {S(KF, 0x1.000002p+0), S(KF, 0x1.000002p+0), S(KF, -0x1.000004p+0)}, 3, S(KF, 0)},
	{WGSL_NAME_FMA, "fma(vec2)", {V2(KX, 2, -1), V2(KX, 0.5, 8), V2(KX, 1, 8)}, 3, V2(KX, 2, 0)},
	{WGSL_NAME_FMA, "fma(vec3f)", {V3(KF, 1, 2, 3), V3(KF, 4, 5, 6), V3(KF, 7, 8, 9)}, 3, V3(KF, 11, 18, 27)},
	{WGSL_NAME_FMA, "fma(vec4)", {V4(KX, 1, 2, 3, 4), V4(KX, 1, 1, 1, 1), V4(KX, -1, -2, -3, -4)}, 3, V4(KX, 0, 0, 0, 0)},
	{WGSL_NAME_MIX, "mix(1, 3, 0.25)", {S(KF, 1), S(KF, 3), S(KF, 0.25)}, 3, S(KF, 1.5)},
	{WGSL_NAME_MIX, "mix(vec2)", {V2(KX, 0, 10), V2(KX, 10, 20), V2(KX, 0.5, 1)}, 3, V2(KX, 5, 20)},
	{WGSL_NAME_MIX, "mix(vec3f, vec3f, f32)", {V3(KF, 1, 1, 1), V3(KF, 3, 3, 3), S(KF, 0.5)}, 3, V3(KF, 2, 2, 2)},
	{WGSL_NAME_MIX, "mix(vec4, vec4, scalar)", {V4(KX, 0, 4, 8, 12), V4(KX, 4, 0, 16, 4), S(KX, 0.25)}, 3, V4(KX, 1, 3, 10, 10)},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep(0, 1, 0.25)", {S(KF, 0), S(KF, 1), S(KF, 0.25)}, 3, S(KF, 0.15625)},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep(vec2)", {V2(KX, 0, 0), V2(KX, 1, 1), V2(KX, -1, 2)}, 3, V2(KX, 0, 1)},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep(1, 0, 0.25) falls", {V3(KF, 1, 1, 1), V3(KF, 0, 0, 0), V3(KF, 0.25, 0.5, 0.75)}, 3, V3(KF, 0.84375, 0.5, 0.15625)},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep(vec4)", {V4(KX, 0, 0, 0, 0), V4(KX, 2, 2, 2, 2), V4(KX, 0, 1, 2, 3)}, 3, V4(KX, 0, 0.5, 1, 1)},
	{WGSL_NAME_LDEXP, "ldexp(1.5, 3)", {S(KF, 1.5), S(KI, 3)}, 2, S(KF, 12)},
	{WGSL_NAME_LDEXP, "ldexp(1, -200) is zero", {S(KF, 1), S(KI, -200)}, 2, S(KF, 0)},
	{WGSL_NAME_LDEXP, "ldexp(vec2)", {V2(KX, 1, 3), V2(KN, -1, 2)}, 2, V2(KX, 0.5, 12)},
	{WGSL_NAME_LDEXP, "ldexp(vec3f)", {V3(KF, 0.25, -1, 2), V3(KI, 128, 0, 1)}, 2, V3(KF, 0x1p+126, -1, 4)},
	{WGSL_NAME_LDEXP, "ldexp(vec4)", {V4(KX, 1, 0.5, 8, -3), V4(KN, -100000, 1024, -3, 0)}, 2, V4(KX, 0, 0x1p+1023, 1, -3)},
	{WGSL_NAME_FREXP, "frexp(-6)", {S(KF, -6)}, 1, V2(KF, -0.75, 3)},
	{WGSL_NAME_FREXP, "frexp(8)", {S(KF, 8)}, 1, V2(KF, 0.5, 4)},
	{WGSL_NAME_FREXP, "frexp(0)", {S(KF, 0)}, 1, V2(KF, 0, 0)},
	{WGSL_NAME_FREXP, "frexp(vec2)", {V2(KX, 1, 0.25)}, 1, V4(KX, 0.5, 0.5, 1, -1)},
	{WGSL_NAME_FREXP, "frexp(vec3f)", {V3(KF, 2, -0.5, 100)}, 1, VN(KF, 6, 0.5, -0.5, 0.78125, 2, 0, 7)},
	{WGSL_NAME_FREXP, "frexp(vec4)", {V4(KX, 1, 2, 4, 1.5)}, 1, VN(KX, 8, 0.5, 0.5, 0.5, 0.75, 1, 2, 3, 1)},
	{WGSL_NAME_MODF, "modf(-1.5)", {S(KF, -1.5)}, 1, V2(KF, -0.5, -1)},
	{WGSL_NAME_MODF, "modf(2.75)", {S(KF, 2.75)}, 1, V2(KF, 0.75, 2)},
	{WGSL_NAME_MODF, "modf(vec2)", {V2(KX, 3, -0.25)}, 1, V4(KX, 0, -0.25, 3, -0.0)},
	{WGSL_NAME_MODF, "modf(vec3f)", {V3(KF, -2, 0.5, 7.25)}, 1, VN(KF, 6, 0, 0.5, 0.25, -2, 0, 7)},
	{WGSL_NAME_MODF, "modf(vec4)", {V4(KX, 1.25, -1.25, 100.5, 0)}, 1, VN(KX, 8, 0.25, -0.25, 0.5, 0, 1, -1, 100, 0)}
};

/* The functions of whole vectors and matrices, and the packing and unpacking ones. */
static const struct row vector_rows[] = {
	{WGSL_NAME_CROSS, "cross(x, y)", {V3(KF, 1, 0, 0), V3(KF, 0, 1, 0)}, 2, V3(KF, 0, 0, 1)},
	{WGSL_NAME_CROSS, "cross(f32)", {V3(KF, 1, 2, 3), V3(KF, 4, 5, 6)}, 2, V3(KF, -3, 6, -3)},
	{WGSL_NAME_CROSS, "cross(y, x)", {V3(KX, 0, 1, 0), V3(KX, 1, 0, 0)}, 2, V3(KX, 0, 0, -1)},
	{WGSL_NAME_DETERMINANT, "determinant(mat2x2)", {MAT(KF, 2, 2, 1, 2, 3, 4)}, 1, S(KF, -2)},
	{WGSL_NAME_DETERMINANT, "determinant(mat3x3)", {MAT(KF, 3, 3, 1, 2, 3, 0, 1, 4, 5, 6, 0)}, 1, S(KF, 1)},
	{WGSL_NAME_DETERMINANT, "determinant(diagonal mat4x4)", {MAT(KX, 4, 4, 2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 0, 0, 0, 5)}, 1, S(KX, 120)},
	{WGSL_NAME_DETERMINANT, "determinant(swapped mat4x4)", {MAT(KX, 4, 4, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)}, 1, S(KX, -1)},
	{WGSL_NAME_DETERMINANT, "determinant(mat4x4)", {MAT(KF, 4, 4, 1, 2, 0, 1, 0, 1, 3, 0, 2, 0, 1, 1, 1, 1, 0, 2)}, 1, S(KF, 16)},
	{WGSL_NAME_DISTANCE, "distance(1, 4)", {S(KF, 1), S(KF, 4)}, 2, S(KF, 3)},
	{WGSL_NAME_DISTANCE, "distance(vec2f)", {V2(KF, 1, 2), V2(KF, 4, 6)}, 2, S(KF, 5)},
	{WGSL_NAME_DISTANCE, "distance(vec3)", {V3(KX, 1, 2, 3), V3(KX, 3, 5, 9)}, 2, S(KX, 7)},
	{WGSL_NAME_DISTANCE, "distance(vec4)", {V4(KX, 0, 0, 0, 0), V4(KX, 1, 1, 1, 1)}, 2, S(KX, 2)},
	{WGSL_NAME_LENGTH, "length(-3)", {S(KF, -3)}, 1, S(KF, 3)},
	{WGSL_NAME_LENGTH, "length(vec2f(3, 4))", {V2(KF, 3, 4)}, 1, S(KF, 5)},
	{WGSL_NAME_LENGTH, "length(vec3)", {V3(KX, 2, 3, 6)}, 1, S(KX, 7)},
	{WGSL_NAME_LENGTH, "length(vec4f)", {V4(KF, 1, 1, 1, 1)}, 1, S(KF, 2)},
	{WGSL_NAME_LENGTH, "length of large abstract", {V2(KX, 0x1.8p+499, 0x1p+500)}, 1, S(KX, 0x1.4p+500)},
	{WGSL_NAME_DOT, "dot(vec2i)", {V2(KI, 1, 2), V2(KI, 3, 4)}, 2, S(KI, 11)},
	{WGSL_NAME_DOT, "dot(vec3u wraps)", {V3(KU, 4294967295.0, 2, 3), V3(KU, 2, 1, 1)}, 2, S(KU, 3)},
	{WGSL_NAME_DOT, "dot(vec4 abstract int)", {V4(KN, 1, 2, 3, 4), V4(KN, 5, 6, 7, 8)}, 2, S(KN, 70)},
	{WGSL_NAME_DOT, "dot(vec2f)", {V2(KF, 1.5, 2), V2(KF, 2, 0.5)}, 2, S(KF, 4)},
	{WGSL_NAME_DOT, "dot(vec3)", {V3(KX, 1, 2, 3), V3(KX, 4, -5, 6)}, 2, S(KX, 12)},
	{WGSL_NAME_FACE_FORWARD, "faceForward(negative)", {V2(KF, 1, 2), V2(KF, 1, 0), V2(KF, -1, 0)}, 3, V2(KF, 1, 2)},
	{WGSL_NAME_FACE_FORWARD, "faceForward(positive)", {V3(KF, 1, 2, 3), V3(KF, 1, 1, 1), V3(KF, 1, 1, 1)}, 3, V3(KF, -1, -2, -3)},
	{WGSL_NAME_FACE_FORWARD, "faceForward(zero)", {V4(KX, 1, 0, -1, 2), V4(KX, 1, 0, 0, 0), V4(KX, 0, 1, 0, 0)}, 3, V4(KX, -1, -0.0, 1, -2)},
	{WGSL_NAME_NORMALIZE, "normalize(vec2)", {V2(KX, 0x1p+500, 0)}, 1, V2(KX, 1, 0)},
	{WGSL_NAME_NORMALIZE, "normalize(large vec2)", {V2(KX, 0x1.8p+499, 0x1p+500)}, 1, V2(KX, 0.6, 0.8)},
	{WGSL_NAME_NORMALIZE, "normalize(vec3f)", {V3(KF, 0, 0, 5)}, 1, V3(KF, 0, 0, 1)},
	{WGSL_NAME_NORMALIZE, "normalize(vec4f)", {V4(KF, 1, 1, 1, 1)}, 1, V4(KF, 0.5, 0.5, 0.5, 0.5)},
	{WGSL_NAME_REFLECT, "reflect(vec2f)", {V2(KF, 1, -1), V2(KF, 0, 1)}, 2, V2(KF, 1, 1)},
	{WGSL_NAME_REFLECT, "reflect(vec3f)", {V3(KF, 1, 2, 3), V3(KF, 0, 0, 1)}, 2, V3(KF, 1, 2, -3)},
	{WGSL_NAME_REFLECT, "reflect(vec4)", {V4(KX, 1, 1, 1, 1), V4(KX, 1, 0, 0, 0)}, 2, V4(KX, -1, 1, 1, 1)},
	{WGSL_NAME_REFRACT, "refract past the critical angle", {V2(KF, 1, 0), V2(KF, 0, 1), S(KF, 2)}, 3, V2(KF, 0, 0)},
	{WGSL_NAME_REFRACT, "refract(vec3f) straight", {V3(KF, 0, 0, -1), V3(KF, 0, 0, 1), S(KF, 1)}, 3, V3(KF, 0, 0, -1)},
	{WGSL_NAME_REFRACT, "refract(vec4)", {V4(KX, 0, -1, 0, 0), V4(KX, 0, 1, 0, 0), S(KX, 0.5)}, 3, V4(KX, 0, -1, 0, 0)},
	{WGSL_NAME_TRANSPOSE, "transpose(mat2x2)", {MAT(KF, 2, 2, 1, 2, 3, 4)}, 1, MAT(KF, 2, 2, 1, 3, 2, 4)},
	{WGSL_NAME_TRANSPOSE, "transpose(mat2x3)", {MAT(KF, 2, 3, 1, 2, 3, 4, 5, 6)}, 1, MAT(KF, 3, 2, 1, 4, 2, 5, 3, 6)},
	{WGSL_NAME_TRANSPOSE, "transpose(mat4x2)", {MAT(KX, 4, 2, 1, 2, 3, 4, 5, 6, 7, 8)}, 1, MAT(KX, 2, 4, 1, 3, 5, 7, 2, 4, 6, 8)},
	{WGSL_NAME_TRANSPOSE, "transpose(mat4x4)", {MAT(KX, 4, 4, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)}, 1,
		MAT(KX, 4, 4, 0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15)},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(65504)", {S(KF, 65504)}, 1, S(KF, 65504)},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(vec2f)", {V2(KF, 1.5, -2)}, 1, V2(KF, 1.5, -2)},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(vec3f)", {V3(KF, 0x1.99999ap-4, 0, -0.0)}, 1, V3(KF, 0x1.998p-4, 0, -0.0)},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(vec4f)", {V4(KF, 0x1.555556p-2, 0x1p-24, 1024, -65504)}, 1, V4(KF, 0x1.554p-2, 0x1p-24, 1024, -65504)},
	{WGSL_NAME_DOT4_U8_PACKED, "dot4U8Packed", {S(KU, 67305985), S(KU, 16843009)}, 2, S(KU, 10)},
	{WGSL_NAME_DOT4_U8_PACKED, "dot4U8Packed of all ones", {S(KU, 4294967295.0), S(KU, 4294967295.0)}, 2, S(KU, 260100)},
	{WGSL_NAME_DOT4_U8_PACKED, "dot4U8Packed with zero", {S(KU, 0), S(KU, 305419896)}, 2, S(KU, 0)},
	{WGSL_NAME_DOT4_I8_PACKED, "dot4I8Packed(0xff, 2)", {S(KU, 255), S(KU, 2)}, 2, S(KI, -2)},
	{WGSL_NAME_DOT4_I8_PACKED, "dot4I8Packed of the lowest bytes", {S(KU, 2155905152.0), S(KU, 2155905152.0)}, 2, S(KI, 65536)},
	{WGSL_NAME_DOT4_I8_PACKED, "dot4I8Packed of lowest and highest", {S(KU, 2155905152.0), S(KU, 2139062143.0)}, 2, S(KI, -65024)},
	{WGSL_NAME_DOT4_I8_PACKED, "dot4I8Packed of small bytes", {S(KU, 67305985), S(KU, 16843009)}, 2, S(KI, 10)},
	{WGSL_NAME_PACK4X8SNORM, "pack4x8snorm(-1, 0, 0.5, 1)", {V4(KF, -1, 0, 0.5, 1)}, 1, S(KU, 2134900865.0)},
	{WGSL_NAME_PACK4X8SNORM, "pack4x8snorm clamps", {V4(KF, -2, 2, 0, 0)}, 1, S(KU, 32641)},
	{WGSL_NAME_PACK4X8SNORM, "pack4x8snorm of zeros", {V4(KF, 0, 0, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK4X8UNORM, "pack4x8unorm(0, 0.5, 1, 2)", {V4(KF, 0, 0.5, 1, 2)}, 1, S(KU, 4294934528.0)},
	{WGSL_NAME_PACK4X8UNORM, "pack4x8unorm below zero", {V4(KF, -1, 0, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK4X8UNORM, "pack4x8unorm of ones", {V4(KF, 1, 1, 1, 1)}, 1, S(KU, 4294967295.0)},
	{WGSL_NAME_PACK4X_I8, "pack4xI8", {V4(KI, 1, -1, 127, -128)}, 1, S(KU, 2155872001.0)},
	{WGSL_NAME_PACK4X_I8, "pack4xI8 drops high bits", {V4(KI, 256, 257, 0, 0)}, 1, S(KU, 256)},
	{WGSL_NAME_PACK4X_I8, "pack4xI8 keeps the low byte", {V4(KI, 305419896, 0, 0, 0)}, 1, S(KU, 120)},
	{WGSL_NAME_PACK4X_I8_CLAMP, "pack4xI8Clamp", {V4(KI, 1, -200, 200, -128)}, 1, S(KU, 2155839489.0)},
	{WGSL_NAME_PACK4X_I8_CLAMP, "pack4xI8Clamp of zeros", {V4(KI, 0, 0, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK4X_I8_CLAMP, "pack4xI8Clamp of -1", {V4(KI, -1, -1, -1, -1)}, 1, S(KU, 4294967295.0)},
	{WGSL_NAME_PACK4X_U8, "pack4xU8", {V4(KU, 1, 2, 3, 4)}, 1, S(KU, 67305985)},
	{WGSL_NAME_PACK4X_U8, "pack4xU8 drops high bits", {V4(KU, 256, 511, 0, 1)}, 1, S(KU, 16842496)},
	{WGSL_NAME_PACK4X_U8, "pack4xU8 of all ones", {V4(KU, 4294967295.0, 0, 0, 0)}, 1, S(KU, 255)},
	{WGSL_NAME_PACK4X_U8_CLAMP, "pack4xU8Clamp", {V4(KU, 1, 256, 300, 4294967295.0)}, 1, S(KU, 4294967041.0)},
	{WGSL_NAME_PACK4X_U8_CLAMP, "pack4xU8Clamp of zeros", {V4(KU, 0, 0, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK4X_U8_CLAMP, "pack4xU8Clamp of in range", {V4(KU, 255, 254, 1, 2)}, 1, S(KU, 0x0201feff)},
	{WGSL_NAME_PACK2X16SNORM, "pack2x16snorm(-1, 0.5)", {V2(KF, -1, 0.5)}, 1, S(KU, 1073774593.0)},
	{WGSL_NAME_PACK2X16SNORM, "pack2x16snorm(1, -2)", {V2(KF, 1, -2)}, 1, S(KU, 2147581951.0)},
	{WGSL_NAME_PACK2X16SNORM, "pack2x16snorm of zeros", {V2(KF, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK2X16UNORM, "pack2x16unorm(0.5, 1)", {V2(KF, 0.5, 1)}, 1, S(KU, 4294934528.0)},
	{WGSL_NAME_PACK2X16UNORM, "pack2x16unorm below zero", {V2(KF, 0, -1)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK2X16UNORM, "pack2x16unorm(1, 0)", {V2(KF, 1, 0)}, 1, S(KU, 65535)},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float(1, -2)", {V2(KF, 1, -2)}, 1, S(KU, 3221240832.0)},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float of zeros", {V2(KF, 0, 0)}, 1, S(KU, 0)},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float of the largest", {V2(KF, 65504, -65504)}, 1, S(KU, 4227824639.0)},
	{WGSL_NAME_UNPACK4X8SNORM, "unpack4x8snorm", {S(KU, 2134900865.0)}, 1, V4(KF, -1, 0, (double)(float)(64.0 / 127.0), 1)},
	{WGSL_NAME_UNPACK4X8SNORM, "unpack4x8snorm lowest", {S(KU, 2155905152.0)}, 1, V4(KF, -1, -1, -1, -1)},
	{WGSL_NAME_UNPACK4X8SNORM, "unpack4x8snorm zero", {S(KU, 0)}, 1, V4(KF, 0, 0, 0, 0)},
	{WGSL_NAME_UNPACK4X8UNORM, "unpack4x8unorm", {S(KU, 4286578688.0)}, 1, V4(KF, 0, 0, (double)(float)(128.0 / 255.0), 1)},
	{WGSL_NAME_UNPACK4X8UNORM, "unpack4x8unorm zero", {S(KU, 0)}, 1, V4(KF, 0, 0, 0, 0)},
	{WGSL_NAME_UNPACK4X8UNORM, "unpack4x8unorm ones", {S(KU, 4294967295.0)}, 1, V4(KF, 1, 1, 1, 1)},
	{WGSL_NAME_UNPACK4X_I8, "unpack4xI8", {S(KU, 2155872001.0)}, 1, V4(KI, 1, -1, 127, -128)},
	{WGSL_NAME_UNPACK4X_I8, "unpack4xI8 zero", {S(KU, 0)}, 1, V4(KI, 0, 0, 0, 0)},
	{WGSL_NAME_UNPACK4X_I8, "unpack4xI8 of -2", {S(KU, 4278124286.0)}, 1, V4(KI, -2, -2, -2, -2)},
	{WGSL_NAME_UNPACK4X_U8, "unpack4xU8", {S(KU, 67305985)}, 1, V4(KU, 1, 2, 3, 4)},
	{WGSL_NAME_UNPACK4X_U8, "unpack4xU8 ones", {S(KU, 4294967295.0)}, 1, V4(KU, 255, 255, 255, 255)},
	{WGSL_NAME_UNPACK4X_U8, "unpack4xU8 of 128", {S(KU, 128)}, 1, V4(KU, 128, 0, 0, 0)},
	{WGSL_NAME_UNPACK2X16SNORM, "unpack2x16snorm", {S(KU, 1073774593.0)}, 1, V2(KF, -1, (double)(float)(16384.0 / 32767.0))},
	{WGSL_NAME_UNPACK2X16SNORM, "unpack2x16snorm lowest", {S(KU, 2147516415.0)}, 1, V2(KF, 1, -1)},
	{WGSL_NAME_UNPACK2X16SNORM, "unpack2x16snorm zero", {S(KU, 0)}, 1, V2(KF, 0, 0)},
	{WGSL_NAME_UNPACK2X16UNORM, "unpack2x16unorm", {S(KU, 4294934528.0)}, 1, V2(KF, (double)(float)(32768.0 / 65535.0), 1)},
	{WGSL_NAME_UNPACK2X16UNORM, "unpack2x16unorm zero", {S(KU, 0)}, 1, V2(KF, 0, 0)},
	{WGSL_NAME_UNPACK2X16UNORM, "unpack2x16unorm low half", {S(KU, 65535)}, 1, V2(KF, 1, 0)},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float(1, -2)", {S(KU, 3221240832.0)}, 1, V2(KF, 1, -2)},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float largest", {S(KU, 4227824639.0)}, 1, V2(KF, 65504, -65504)},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float smallest", {S(KU, 98304)}, 1, V2(KF, -0.0, 0x1p-24)}
};

/* The single precision numbers of the specification's functions, bit for bit. */
static const struct bits_row bits_rows[] = {
	{WGSL_NAME_SIN, "sin(1)", {S(KF, 1)}, 1, 1, {0x3f576aa4U}},
	{WGSL_NAME_EXP, "exp(1)", {S(KF, 1)}, 1, 1, {0x402df854U}},
	{WGSL_NAME_SQRT, "sqrt(2)", {S(KF, 2)}, 1, 1, {0x3fb504f3U}},
	{WGSL_NAME_LOG, "log(2)", {S(KF, 2)}, 1, 1, {0x3f317218U}},
	{WGSL_NAME_ATAN2, "atan2(1, -1)", {S(KF, 1), S(KF, -1)}, 2, 1, {0x4016cbe4U}},
	{WGSL_NAME_LOG2, "log2(10)", {S(KF, 10)}, 1, 1, {0x40549a78U}},
	{WGSL_NAME_DEGREES, "degrees(1)", {S(KF, 1)}, 1, 1, {0x42652ee1U}},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(2)", {S(KF, 2)}, 1, 1, {0x3f3504f3U}},
	{WGSL_NAME_TANH, "tanh(1)", {S(KF, 1)}, 1, 1, {0x3f42f7d6U}},
	{WGSL_NAME_ACOSH, "acosh(2)", {S(KF, 2)}, 1, 1, {0x3fa89214U}},
	{WGSL_NAME_ATANH, "atanh(0.5)", {S(KF, 0.5)}, 1, 1, {0x3f0c9f54U}},
	{WGSL_NAME_ACOS, "acos(0.5)", {S(KF, 0.5)}, 1, 1, {0x3f860a92U}},
	{WGSL_NAME_RADIANS, "radians(180)", {S(KF, 180)}, 1, 1, {0x40490fdbU}},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep(0, 1, 0.25)", {S(KF, 0), S(KF, 1), S(KF, 0.25)}, 3, 1, {0x3e200000U}},
	{WGSL_NAME_MIX, "mix(1, 3, 0.25)", {S(KF, 1), S(KF, 3), S(KF, 0.25)}, 3, 1, {0x3fc00000U}},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(0.1)", {S(KF, 0x1.99999ap-4)}, 1, 1, {0x3dccc000U}},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(1/3)", {S(KF, 0x1.555556p-2)}, 1, 1, {0x3eaaa000U}},
	{WGSL_NAME_NORMALIZE, "normalize(vec2(3, 4))", {V2(KF, 3, 4)}, 1, 2, {0x3f19999aU, 0x3f4ccccdU}},
	{WGSL_NAME_REFRACT, "refract((1,0), (0,1), 0.5)", {V2(KF, 1, 0), V2(KF, 0, 1), S(KF, 0.5)}, 3, 2, {0x3f000000U, 0xbf5db3d7U}}
};

/* The domains and the refusals of the arguments; a NULL text is the edge just inside. */
static const struct refusal_row refusal_rows[] = {
	{WGSL_NAME_ACOS, "acos above 1", {S(KF, 0x1.000002p+0)}, 1, OUTSIDE},
	{WGSL_NAME_ACOS, "acos below -1", {S(KX, -1.0000000001)}, 1, OUTSIDE},
	{WGSL_NAME_ACOS, "acos(-1)", {S(KF, -1)}, 1, NULL},
	{WGSL_NAME_ASIN, "asin below -1", {S(KF, -0x1.000002p+0)}, 1, OUTSIDE},
	{WGSL_NAME_ASIN, "asin(1)", {S(KF, 1)}, 1, NULL},
	{WGSL_NAME_ASIN, "asin one bad component", {V3(KF, 0, 2, 0)}, 1, OUTSIDE},
	{WGSL_NAME_ACOSH, "acosh below 1", {S(KF, 0x1.fffffep-1)}, 1, OUTSIDE},
	{WGSL_NAME_ACOSH, "acosh(1)", {S(KF, 1)}, 1, NULL},
	{WGSL_NAME_ATANH, "atanh(1)", {S(KF, 1)}, 1, OUTSIDE},
	{WGSL_NAME_ATANH, "atanh(-1)", {S(KX, -1)}, 1, OUTSIDE},
	{WGSL_NAME_ATANH, "atanh just inside", {S(KF, 0x1.fffffep-1)}, 1, NULL},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(0)", {S(KF, 0)}, 1, OUTSIDE},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt(-1)", {S(KX, -1)}, 1, OUTSIDE},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt just above 0", {S(KF, 0x1p-149)}, 1, NULL},
	{WGSL_NAME_LOG, "log(0)", {S(KF, 0)}, 1, OUTSIDE},
	{WGSL_NAME_LOG, "log(-1)", {S(KX, -1)}, 1, OUTSIDE},
	{WGSL_NAME_LOG, "log just above 0", {S(KF, 0x1p-149)}, 1, NULL},
	{WGSL_NAME_LOG2, "log2(-0)", {S(KF, -0.0)}, 1, OUTSIDE},
	{WGSL_NAME_LOG2, "log2 just above 0", {S(KX, 0x1p-1074)}, 1, NULL},
	{WGSL_NAME_SQRT, "sqrt below 0", {S(KF, -0x1p-149)}, 1, OUTSIDE},
	{WGSL_NAME_SQRT, "sqrt(0)", {S(KF, 0)}, 1, NULL},
	{WGSL_NAME_SQRT, "sqrt(-0)", {S(KF, -0.0)}, 1, NULL},
	{WGSL_NAME_POW, "pow(-1, 2)", {S(KF, -1), S(KF, 2)}, 2, OUTSIDE},
	{WGSL_NAME_POW, "pow(-0, 2)", {S(KF, -0.0), S(KF, 2)}, 2, NULL},
	{WGSL_NAME_POW, "pow(0, -1)", {S(KF, 0), S(KF, -1)}, 2, NOT_F32},
	{WGSL_NAME_POW, "pow(0, -1) abstract", {S(KX, 0), S(KX, -1)}, 2, NOT_FINITE},
	{WGSL_NAME_POW, "pow(2, 1000)", {S(KF, 2), S(KF, 1000)}, 2, NOT_F32},
	{WGSL_NAME_NORMALIZE, "normalize of zeros", {V2(KF, 0, -0.0)}, 1, OUTSIDE},
	{WGSL_NAME_NORMALIZE, "normalize of abstract zeros", {V3(KX, 0, 0, 0)}, 1, OUTSIDE},
	{WGSL_NAME_NORMALIZE, "normalize of a tiny vector", {V2(KF, 0x1p-149, 0)}, 1, OUTSIDE},
	{WGSL_NAME_NORMALIZE, "normalize of a small vector", {V2(KF, 0x1p-60, 0)}, 1, NULL},
	{WGSL_NAME_NORMALIZE, "normalize of a huge f32 vector", {V2(KF, FLT_MAX, FLT_MAX)}, 1, NOT_F32},
	{WGSL_NAME_NORMALIZE, "normalize of a huge abstract vector", {V2(KX, 0x1.8p+999, 0x1p+1000)}, 1, NOT_FINITE},
	{WGSL_NAME_LENGTH, "length of a huge abstract vector", {V2(KX, 0x1.8p+999, 0x1p+1000)}, 1, NOT_FINITE},
	{WGSL_NAME_POW, "pow(0, 0)", {S(KF, 0), S(KF, 0)}, 2, OUTSIDE},
	{WGSL_NAME_POW, "pow(-0, -0) abstract", {S(KX, -0.0), S(KX, -0.0)}, 2, OUTSIDE},
	{WGSL_NAME_POW, "pow(0, 0.5)", {S(KF, 0), S(KF, 0.5)}, 2, NULL},
	{WGSL_NAME_EXP, "exp(100) f32", {S(KF, 100)}, 1, NOT_F32},
	{WGSL_NAME_EXP, "exp(100) abstract", {S(KX, 100)}, 1, NULL},
	{WGSL_NAME_EXP, "exp(1000) abstract", {S(KX, 1000)}, 1, NOT_FINITE},
	{WGSL_NAME_COSH, "cosh(1000)", {S(KF, 1000)}, 1, NOT_F32},
	{WGSL_NAME_DEGREES, "degrees of a huge f32", {S(KF, FLT_MAX)}, 1, NOT_F32},
	{WGSL_NAME_DOT, "dot overflows abstract int", {V2(KN, 4294967296.0, 0), V2(KN, 4294967296.0, 0)}, 2, NOT_64},
	{WGSL_NAME_DOT, "dot of i32 wraps", {V2(KI, 65536, 0), V2(KI, 65536, 0)}, 2, NULL},
	{WGSL_NAME_LENGTH, "length of a huge f32 vector", {V2(KF, FLT_MAX, FLT_MAX)}, 1, NOT_F32},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(65505)", {S(KF, 65505)}, 1, NOT_F16},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(65519.9)", {S(KF, 65519.8984375)}, 1, NOT_F16},
	{WGSL_NAME_QUANTIZE_TO_F16, "quantizeToF16(65504)", {S(KF, 65504)}, 1, NULL},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float too large first", {V2(KF, 65505, 0)}, 1, NOT_F16},
	{WGSL_NAME_PACK2X16FLOAT, "pack2x16float too large second", {V2(KF, 0, -70000)}, 1, NOT_F16},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float infinity", {S(KU, 31744)}, 1, NOT_FINITE},
	{WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float NaN in the second", {S(KU, 2113929216.0)}, 1, NOT_FINITE},
	{WGSL_NAME_CLAMP, "clamp low above high", {S(KI, 0), S(KI, 5), S(KI, -5)}, 3, BOUNDS},
	{WGSL_NAME_CLAMP, "clamp u32 low above high", {S(KU, 0), S(KU, 4294967295.0), S(KU, 1)}, 3, BOUNDS},
	{WGSL_NAME_CLAMP, "clamp vec one bad component", {V3(KF, 0, 0, 0), V3(KF, 0, 2, 0), V3(KF, 1, 1, 1)}, 3, BOUNDS},
	{WGSL_NAME_CLAMP, "clamp equal bounds", {S(KF, 0), S(KF, 2), S(KF, 2)}, 3, NULL},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep same edges", {S(KF, 1), S(KF, 1), S(KF, 0)}, 3, EDGES},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep zeros", {S(KF, 0), S(KF, -0.0), S(KF, 0)}, 3, EDGES},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep vec one same", {V2(KX, 0, 1), V2(KX, 1, 1), V2(KX, 0, 0)}, 3, EDGES},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep edges apart", {S(KF, 1), S(KF, 0x1.000002p+0), S(KF, 0)}, 3, NULL},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(33, 0)", {S(KI, 1), S(KU, 33), S(KU, 0)}, 3, OUTSIDE_BITS},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(32, 0)", {S(KI, 1), S(KU, 32), S(KU, 0)}, 3, NULL},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(1, 32)", {S(KU, 1), S(KU, 1), S(KU, 32)}, 3, OUTSIDE_BITS},
	{WGSL_NAME_EXTRACT_BITS, "extractBits(0, 32)", {S(KU, 1), S(KU, 0), S(KU, 32)}, 3, NULL},
	{WGSL_NAME_EXTRACT_BITS, "extractBits huge offset and count", {S(KU, 1), S(KU, 4294967295.0), S(KU, 4294967295.0)}, 3, OUTSIDE_BITS},
	{WGSL_NAME_INSERT_BITS, "insertBits(20, 13)", {S(KU, 1), S(KU, 1), S(KU, 20), S(KU, 13)}, 4, OUTSIDE_BITS},
	{WGSL_NAME_INSERT_BITS, "insertBits(20, 12)", {S(KU, 1), S(KU, 1), S(KU, 20), S(KU, 12)}, 4, NULL},
	{WGSL_NAME_LDEXP, "ldexp f32 exponent 129", {S(KF, 1), S(KI, 129)}, 2, EXPONENT},
	{WGSL_NAME_LDEXP, "ldexp f32 exponent 128 of 1", {S(KF, 1), S(KI, 128)}, 2, NOT_F32},
	{WGSL_NAME_LDEXP, "ldexp f32 exponent 128 of 0.25", {S(KF, 0.25), S(KI, 128)}, 2, NULL},
	{WGSL_NAME_LDEXP, "ldexp abstract exponent 1025", {S(KX, 0), S(KN, 1025)}, 2, EXPONENT},
	{WGSL_NAME_LDEXP, "ldexp abstract exponent 1024", {S(KX, 0.5), S(KN, 1024)}, 2, NULL},
	{WGSL_NAME_LDEXP, "ldexp f16 exponent 17", {S(KH, 0), S(KI, 17)}, 2, EXPONENT},
	{WGSL_NAME_LDEXP, "ldexp f16 exponent 16", {S(KH, 0), S(KI, 16)}, 2, NULL},
	{WGSL_NAME_LDEXP, "ldexp one bad component", {V2(KF, 0, 0), V2(KI, 0, 500)}, 2, EXPONENT},
	{WGSL_NAME_DPDX, "a function with no value", {S(KF, 1)}, 1, NOT_TAKEN},
	{WGSL_NAME_WORKGROUP_BARRIER, "a function with no argument", {S(KF, 1)}, 0, NOT_TAKEN}
};

/* The checks of the arguments that are known. */
static const struct check_row check_rows[] = {
	{WGSL_NAME_CLAMP, "clamp with e unknown", {S(KI, 0), S(KI, 5), S(KI, -5)}, 3, 1U, BOUNDS},
	{WGSL_NAME_CLAMP, "clamp with low unknown", {S(KI, 0), S(KI, 5), S(KI, -5)}, 3, 2U, NULL},
	{WGSL_NAME_CLAMP, "clamp with high unknown", {S(KI, 0), S(KI, 5), S(KI, -5)}, 3, 4U, NULL},
	{WGSL_NAME_CLAMP, "clamp vector one bad component", {V3(KF, 0, 0, 0), V3(KF, 0, 0, 3), V3(KF, 1, 1, 2)}, 3, 1U, BOUNDS},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep with x unknown", {S(KF, 1), S(KF, 1), S(KF, 0)}, 3, 4U, EDGES},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep with edge0 unknown", {S(KF, 1), S(KF, 1), S(KF, 0)}, 3, 1U, NULL},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep with edge1 unknown", {S(KF, 1), S(KF, 1), S(KF, 0)}, 3, 2U, NULL},
	{WGSL_NAME_SMOOTHSTEP, "smoothstep vector one same component", {V4(KF, 0, 0, 0, 5), V4(KF, 1, 1, 1, 5), V4(KF, 0, 0, 0, 0)}, 3, 4U, EDGES},
	{WGSL_NAME_EXTRACT_BITS, "extractBits with e unknown", {S(KI, 0), S(KU, 30), S(KU, 3)}, 3, 1U, OUTSIDE_BITS},
	{WGSL_NAME_EXTRACT_BITS, "extractBits with offset unknown", {S(KI, 0), S(KU, 30), S(KU, 3)}, 3, 2U, NULL},
	{WGSL_NAME_EXTRACT_BITS, "extractBits with count unknown", {S(KI, 0), S(KU, 30), S(KU, 3)}, 3, 4U, NULL},
	{WGSL_NAME_INSERT_BITS, "insertBits with e and newbits unknown", {S(KI, 0), S(KI, 0), S(KU, 30), S(KU, 3)}, 4, 3U, OUTSIDE_BITS},
	{WGSL_NAME_INSERT_BITS, "insertBits with offset unknown", {S(KI, 0), S(KI, 0), S(KU, 30), S(KU, 3)}, 4, 4U, NULL},
	{WGSL_NAME_INSERT_BITS, "insertBits with count unknown", {S(KI, 0), S(KI, 0), S(KU, 30), S(KU, 3)}, 4, 8U, NULL},
	{WGSL_NAME_LDEXP, "ldexp with e1 unknown", {S(KF, 0), S(KI, 200)}, 2, 1U, EXPONENT},
	{WGSL_NAME_LDEXP, "ldexp with e2 unknown", {S(KF, 0), S(KI, 200)}, 2, 2U, NULL},
	{WGSL_NAME_LDEXP, "ldexp vector one bad component", {V3(KF, 0, 0, 0), V3(KI, 0, 0, 129)}, 2, 1U, EXPONENT},
	{WGSL_NAME_SQRT, "sqrt has no check of its own", {S(KF, -1)}, 1, 0U, NULL}
};

/* The host's libm functions, each with the arguments it takes and its domain. */
static const struct libm_row libm_rows[] = {
	{WGSL_NAME_ACOS, "acos", 1, domain_unit, reference_acos},
	{WGSL_NAME_ACOSH, "acosh", 1, domain_one_up, reference_acosh},
	{WGSL_NAME_ASIN, "asin", 1, domain_unit, reference_asin},
	{WGSL_NAME_ASINH, "asinh", 1, domain_all, reference_asinh},
	{WGSL_NAME_ATAN, "atan", 1, domain_all, reference_atan},
	{WGSL_NAME_ATANH, "atanh", 1, domain_open_unit, reference_atanh},
	{WGSL_NAME_ATAN2, "atan2", 2, domain_all, reference_atan2},
	{WGSL_NAME_COS, "cos", 1, domain_all, reference_cos},
	{WGSL_NAME_COSH, "cosh", 1, domain_all, reference_cosh},
	{WGSL_NAME_EXP, "exp", 1, domain_all, reference_exp},
	{WGSL_NAME_EXP2, "exp2", 1, domain_all, reference_exp2},
	{WGSL_NAME_SIN, "sin", 1, domain_all, reference_sin},
	{WGSL_NAME_SINH, "sinh", 1, domain_all, reference_sinh},
	{WGSL_NAME_TAN, "tan", 1, domain_all, reference_tan},
	{WGSL_NAME_TANH, "tanh", 1, domain_all, reference_tanh},
	{WGSL_NAME_LOG, "log", 1, domain_positive, reference_log},
	{WGSL_NAME_LOG2, "log2", 1, domain_positive, reference_log2},
	{WGSL_NAME_SQRT, "sqrt", 1, domain_not_negative, reference_sqrt},
	{WGSL_NAME_INVERSE_SQRT, "inverseSqrt", 1, domain_positive, reference_inverse_sqrt},
	{WGSL_NAME_POW, "pow", 2, domain_pow, reference_pow}
};

int
main(
	int argc,
	char **argv)
{
	long times;

	/* A factor of the random calls, for a machine where the fuzzer does not link. */
	times = 1;
	if (argc > 1)
		times = atol(argv[1]);

	/* Each rule in turn. */
	test_values();
	test_numbers();
	test_coverage();
	test_refusals();
	test_checks();
	test_libm();
	check_mutations(MUTATIONS * times);

	/* Reports the outcome. */
	if (failures != 0) {
		printf("browser-wgsl-evaluate-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-wgsl-evaluate-host-test: PASS\n");
	return 0;
}

/* Counts and reports a check that fails. */
static void
check(
	int condition,
	const char *format,
	...)
{
	va_list arguments;

	if (condition != 0)
		return;

	failures++;
	if (failures > 100)
		return;
	printf("FAIL: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Names a section and how many of its checks failed. */
static void
section(
	const char *name,
	int *before)
{
	printf("%s: %s\n", name, failures == *before ? "ok" : "failed");
	*before = failures;
}

/* The bit of the shape of an argument. */
static uint32_t
shape_bit(
	const struct lanes *lanes)
{
	if (lanes->columns > 1U)
		return SHAPE_MATRIX;
	return 1U << (lanes->rows - 1U);
}

/* Puts the written values of an argument in its slots. */
static void
fill(
	const struct lanes *lanes,
	union wgsl_slot *slots)
{
	uint32_t index;
	int floating;

	memset(slots, 0, sizeof(*slots) * WGSL_MAX_LANES);
	floating = is_floating(lanes->kind);
	for (index = 0; index < lanes->columns * lanes->rows; index++) {
		if (floating) {
			slots[index].number = lanes->value[index];
		} else {
			slots[index].integer = (int64_t)lanes->value[index];
		}
	}
}

/* Calls a function with the written arguments, some of them without a value. */
static int
run(
	uint32_t function,
	const struct lanes *arguments,
	uint32_t count,
	uint32_t unknown,
	union wgsl_slot *result,
	uint32_t *result_count,
	const char **why)
{
	static union wgsl_slot slots[ARGUMENTS][WGSL_MAX_LANES];
	struct wgsl_operand operands[ARGUMENTS];
	uint32_t index;

	memset(operands, 0, sizeof(operands));
	for (index = 0; index < count; index++) {
		fill(&arguments[index], slots[index]);
		operands[index].kind = arguments[index].kind;
		operands[index].columns = arguments[index].columns;
		operands[index].rows = arguments[index].rows;
		operands[index].slots = slots[index];
		if ((unknown & (1U << index)) != 0U)
			operands[index].slots = NULL;
	}
	if (result == NULL)
		return wgsl_evaluate_check(function, operands, count, why);
	return wgsl_evaluate(function, operands, count, result, result_count, why);
}

/* Notes what a successful call covered. */
static void
cover(
	uint32_t function,
	const struct lanes *first)
{
	covered_rows[function]++;
	covered_kinds[function] |= BIT_K(first->kind);
	covered_shapes[function] |= shape_bit(first);
}

/* Whether a kind is held as a floating point number. */
static int
is_floating(
	uint32_t kind)
{
	return kind == WGSL_TYPE_F32 || kind == WGSL_TYPE_F16 || kind == WGSL_TYPE_ABSTRACT_FLOAT;
}

/* Every function with every kind and shape it takes. */
static void
test_values(void)
{
	static const struct row *tables[] = {logic_rows, real_rows, vector_rows};
	static const size_t sizes[] = {
		sizeof(logic_rows) / sizeof(logic_rows[0]),
		sizeof(real_rows) / sizeof(real_rows[0]),
		sizeof(vector_rows) / sizeof(vector_rows[0])
	};
	const struct row *row;
	union wgsl_slot result[WGSL_MAX_LANES];
	const char *why;
	uint32_t count;
	uint32_t wanted;
	uint32_t index;
	uint32_t tail;
	size_t table;
	size_t at;
	int status;
	int before;
	int floating;
	int matches;

	before = failures;
	for (table = 0; table < 3; table++) {
		for (at = 0; at < sizes[table]; at++) {
			row = &tables[table][at];
			why = "";
			count = 0;
			memset(result, 0xa5, sizeof(result));
			status = run(row->function, row->arguments, row->count, 0, result, &count, &why);
			check(status == 0, "%s: refused with %s", row->label, why);
			if (status != 0)
				continue;
			wanted = row->want.columns * row->want.rows;
			check(count == wanted, "%s: %u scalars, want %u", row->label, count, wanted);

			/* The second half of a frexp is the exponents, which are integers. */
			tail = wanted;
			if (row->function == WGSL_NAME_FREXP)
				tail = wanted / 2U;
			for (index = 0; index < wanted && index < count; index++) {
				floating = is_floating(row->want.kind);
				if (index >= tail)
					floating = 0;
				if (floating) {
					matches = memcmp(&result[index].number, &row->want.value[index], sizeof(double)) == 0;
					check(matches, "%s: scalar %u is %a, want %a", row->label, index, result[index].number, row->want.value[index]);
				} else {
					matches = result[index].integer == (int64_t)row->want.value[index];
					check(matches, "%s: scalar %u is %lld, want %lld", row->label, index,
					      (long long)result[index].integer, (long long)row->want.value[index]);
				}
			}
			cover(row->function, &row->arguments[0]);
		}
	}
	section("values", &before);
}

/* The single precision numbers, bit for bit. */
static void
test_numbers(void)
{
	const struct bits_row *row;
	union wgsl_slot result[WGSL_MAX_LANES];
	const char *why;
	uint32_t count;
	uint32_t bits;
	uint32_t index;
	float narrow;
	size_t at;
	int status;
	int before;

	before = failures;
	for (at = 0; at < sizeof(bits_rows) / sizeof(bits_rows[0]); at++) {
		row = &bits_rows[at];
		why = "";
		count = 0;
		status = run(row->function, row->arguments, row->count, 0, result, &count, &why);
		check(status == 0, "%s: refused with %s", row->label, why);
		if (status != 0)
			continue;
		check(count == row->lanes, "%s: %u scalars, want %u", row->label, count, row->lanes);
		for (index = 0; index < row->lanes; index++) {
			narrow = (float)result[index].number;
			memcpy(&bits, &narrow, sizeof(bits));
			check(bits == row->bits[index], "%s: scalar %u has bits %08x, want %08x", row->label, index, bits, row->bits[index]);
		}
		cover(row->function, &row->arguments[0]);
	}
	section("numbers", &before);
}

/* Every function that has a value is called with every kind and shape it takes, three times or more. */
static void
test_coverage(void)
{
	const struct coverage *entry;
	uint32_t function;
	uint32_t index;
	uint32_t listed;
	uint32_t found;
	int before;

	before = failures;
	listed = 0;
	for (function = WGSL_NAME_ALL; function < WGSL_PREDECLARED_COUNT; function++) {
		/* The functions that have a value are all, any, select, abs to trunc and the packing ones. */
		if (function > WGSL_NAME_SELECT && function < WGSL_NAME_ABS)
			continue;
		if (function > WGSL_NAME_TRUNC && function < WGSL_NAME_PACK4X8SNORM)
			continue;
		if (function > WGSL_NAME_UNPACK2X16FLOAT)
			continue;
		found = 0;
		for (index = 0; index < VALUED_FUNCTIONS; index++) {
			if (coverage_table[index].function == function)
				found++;
		}
		check(found == 1U, "function %u is listed %u times", function, found);
		listed += found;
	}
	check(listed == VALUED_FUNCTIONS, "%u functions are listed, want %u", listed, VALUED_FUNCTIONS);
	for (index = 0; index < VALUED_FUNCTIONS; index++) {
		entry = &coverage_table[index];
		check(covered_rows[entry->function] >= 3U, "%s: %u calls, want 3", entry->name, covered_rows[entry->function]);
		check((covered_kinds[entry->function] & entry->kinds) == entry->kinds, "%s: kinds %x, want %x", entry->name,
		      covered_kinds[entry->function], entry->kinds);
		check((covered_shapes[entry->function] & entry->shapes) == entry->shapes, "%s: shapes %x, want %x", entry->name,
		      covered_shapes[entry->function], entry->shapes);
	}
	section("coverage", &before);
}

/* The domains and the refusals of the arguments. */
static void
test_refusals(void)
{
	const struct refusal_row *row;
	union wgsl_slot result[WGSL_MAX_LANES];
	const char *why;
	uint32_t count;
	size_t at;
	int status;
	int before;

	before = failures;
	for (at = 0; at < sizeof(refusal_rows) / sizeof(refusal_rows[0]); at++) {
		row = &refusal_rows[at];
		why = "";
		count = 0;
		status = run(row->function, row->arguments, row->count, 0, result, &count, &why);
		if (row->refusal == NULL) {
			check(status == 0, "%s: refused with %s", row->label, why);
			continue;
		}
		check(status == EINVAL, "%s: status %d, want EINVAL", row->label, status);
		check(strcmp(why, row->refusal) == 0, "%s: \"%s\", want \"%s\"", row->label, why, row->refusal);
	}
	section("refusals", &before);
}

/* The check of the arguments that are known. */
static void
test_checks(void)
{
	const struct check_row *row;
	const char *why;
	size_t at;
	int status;
	int before;

	before = failures;
	for (at = 0; at < sizeof(check_rows) / sizeof(check_rows[0]); at++) {
		row = &check_rows[at];
		why = "";
		status = run(row->function, row->arguments, row->count, row->unknown, NULL, NULL, &why);
		if (row->refusal == NULL) {
			check(status == 0, "%s: refused with %s", row->label, why);
			continue;
		}
		check(status == EINVAL, "%s: status %d, want EINVAL", row->label, status);
		check(strcmp(why, row->refusal) == 0, "%s: \"%s\", want \"%s\"", row->label, why, row->refusal);
	}
	section("checks", &before);
}

/* A generator of the random numbers of the comparison and of the random calls. */
static uint32_t
random_word(void)
{
	static uint32_t state = 2463534242U;

	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

/* A random f32: any finite bit pattern, or one of a moderate size. */
static float
random_argument(void)
{
	float number;
	uint32_t bits;
	uint32_t choice;
	int finite;

	choice = random_word() % 4U;
	if (choice == 0U) {
		do {
			bits = random_word();
			memcpy(&number, &bits, sizeof(number));
			finite = isfinite(number);
		} while (finite == 0);
		return number;
	}
	if (choice == 1U)
		return (float)((double)random_word() / 2147483648.0 - 1.0);
	return (float)(((double)random_word() / 4294967296.0 - 0.5) * 60.0);
}

/* How many floats apart two finite floats are. */
static uint32_t
float_distance(
	float first,
	float second)
{
	int32_t first_bits;
	int32_t second_bits;
	int64_t difference;

	memcpy(&first_bits, &first, sizeof(first_bits));
	memcpy(&second_bits, &second, sizeof(second_bits));

	/* A negative float counts down from zero, so that the order of the bits is the order of the numbers. */
	if (first_bits < 0)
		first_bits = (int32_t)(INT32_MIN - (int64_t)first_bits);
	if (second_bits < 0)
		second_bits = (int32_t)(INT32_MIN - (int64_t)second_bits);
	difference = (int64_t)first_bits - (int64_t)second_bits;
	if (difference < 0)
		difference = -difference;
	if (difference > (int64_t)UINT32_MAX)
		return UINT32_MAX;
	return (uint32_t)difference;
}

/* Each libm function on random f32 against the host's long double, within one unit in the last place. */
static void
test_libm(void)
{
	const struct libm_row *row;
	struct wgsl_operand operands[2];
	union wgsl_slot slots[2];
	union wgsl_slot result[WGSL_MAX_LANES];
	const char *why;
	long double reference;
	uint32_t count;
	float x;
	float y;
	float got;
	float want;
	long sample;
	long compared;
	size_t at;
	int status;
	int in_domain;
	int before;

	before = failures;
	for (at = 0; at < sizeof(libm_rows) / sizeof(libm_rows[0]); at++) {
		row = &libm_rows[at];
		compared = 0;
		for (sample = 0; sample < LIBM_SAMPLES; sample++) {
			/* Draws arguments until they are in the function's domain. */
			do {
				x = random_argument();
				y = random_argument();
				in_domain = row->domain((double)x, (double)y);
			} while (in_domain == 0);
			slots[0].number = x;
			slots[1].number = y;
			operands[0].kind = WGSL_TYPE_F32;
			operands[0].columns = 1;
			operands[0].rows = 1;
			operands[0].slots = &slots[0];
			operands[1] = operands[0];
			operands[1].slots = &slots[1];
			why = "";
			status = wgsl_evaluate(row->function, operands, row->arguments, result, &count, &why);
			reference = row->reference((long double)x, (long double)y);
			if (status != 0) {
				/* Only a result too large for f32 is refused inside the domain. */
				check(fabsl(reference) >= (long double)0x1.fffffep+127, "%s(%a, %a): refused with %s, is %La", row->name, x, y, why, reference);
				continue;
			}
			got = (float)result[0].number;
			want = (float)reference;
			compared++;
			check(float_distance(got, want) <= 1U, "%s(%a, %a): %a, want %a", row->name, x, y, got, want);
		}
		check(compared > LIBM_SAMPLES / 4, "%s: only %ld of the samples gave a value", row->name, compared);
	}
	section("libm", &before);
}

/* Random calls through the fuzzer's function. */
static void
check_mutations(
	long times)
{
	uint8_t bytes[MUTATION_BYTES];
	size_t size;
	size_t at;
	long run_at;
	int before;

	before = failures;
	for (run_at = 0; run_at < times; run_at++) {
		size = 1U + random_word() % MUTATION_BYTES;
		for (at = 0; at < size; at++)
			bytes[at] = (uint8_t)random_word();
		LLVMFuzzerTestOneInput(bytes, size);
	}
	printf("mutations: %ld\n", times);
	section("random calls", &before);
}

/* Every pair of finite numbers. */
static int
domain_all(
	double x,
	double y)
{
	(void)x;
	(void)y;
	return 1;
}

/* A number from -1 to 1. */
static int
domain_unit(
	double x,
	double y)
{
	(void)y;
	return fabs(x) <= 1.0;
}

/* A number strictly inside -1 and 1. */
static int
domain_open_unit(
	double x,
	double y)
{
	(void)y;
	return fabs(x) < 1.0;
}

/* A number of 1 or more. */
static int
domain_one_up(
	double x,
	double y)
{
	(void)y;
	return x >= 1.0;
}

/* A number above zero. */
static int
domain_positive(
	double x,
	double y)
{
	(void)y;
	return x > 0.0;
}

/* A number of zero or more. */
static int
domain_not_negative(
	double x,
	double y)
{
	(void)y;
	return x >= 0.0;
}

/* The arguments pow takes: not a base below zero, and not zero to the power of zero. */
static int
domain_pow(
	double x,
	double y)
{
	if (x == 0.0 && y == 0.0)
		return 0;
	return x >= 0.0;
}

static long double
reference_acos(long double x, long double y)
{
	(void)y;
	return acosl(x);
}

static long double
reference_acosh(long double x, long double y)
{
	(void)y;
	return acoshl(x);
}

static long double
reference_asin(long double x, long double y)
{
	(void)y;
	return asinl(x);
}

static long double
reference_asinh(long double x, long double y)
{
	(void)y;
	return asinhl(x);
}

static long double
reference_atan(long double x, long double y)
{
	(void)y;
	return atanl(x);
}

static long double
reference_atanh(long double x, long double y)
{
	(void)y;
	return atanhl(x);
}

/* atan2's first argument is y, its second x. */
static long double
reference_atan2(long double x, long double y)
{
	return atan2l(x, y);
}

static long double
reference_cos(long double x, long double y)
{
	(void)y;
	return cosl(x);
}

static long double
reference_cosh(long double x, long double y)
{
	(void)y;
	return coshl(x);
}

static long double
reference_exp(long double x, long double y)
{
	(void)y;
	return expl(x);
}

static long double
reference_exp2(long double x, long double y)
{
	(void)y;
	return exp2l(x);
}

static long double
reference_sin(long double x, long double y)
{
	(void)y;
	return sinl(x);
}

static long double
reference_sinh(long double x, long double y)
{
	(void)y;
	return sinhl(x);
}

static long double
reference_tan(long double x, long double y)
{
	(void)y;
	return tanl(x);
}

static long double
reference_tanh(long double x, long double y)
{
	(void)y;
	return tanhl(x);
}

static long double
reference_log(long double x, long double y)
{
	(void)y;
	return logl(x);
}

static long double
reference_log2(long double x, long double y)
{
	(void)y;
	return log2l(x);
}

static long double
reference_sqrt(long double x, long double y)
{
	(void)y;
	return sqrtl(x);
}

static long double
reference_inverse_sqrt(long double x, long double y)
{
	(void)y;
	return 1.0L / sqrtl(x);
}

static long double
reference_pow(long double x, long double y)
{
	return powl(x, y);
}
