/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's built-in functions of truth values, numbers,
 * vectors and matrices: each on scalars and vectors of two to four
 * components, on ordinary values and on the edge values of the integers, and
 * the low-above-high forms of clamp and smoothstep.
 *
 * What is expected is worked out here from the WGSL specification, not from
 * the translation: the value by libm or by hand, and how far from it a result
 * may be by the accuracy the specification gives (15.7.4).
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The groups of four values a module takes, and the values of a group. */
#define NUMBER_GROUPS		3U
#define NUMBER_LANES		4U
#define NUMBER_VALUES		(NUMBER_GROUPS * NUMBER_LANES)

/* The most characters of a source and the most words a module takes or writes. */
#define NUMBER_SOURCE		(64U * 1024U)
#define NUMBER_WORDS		512U

/* The groups of four values of an integer module, and how many pairs it takes. */
#define NUMBER_INTEGER_GROUPS	4U
#define NUMBER_INTEGER_VALUES	(NUMBER_INTEGER_GROUPS * NUMBER_LANES)

/* The edge values of each integer kind. */
#define NUMBER_EDGES		8U

/* How far a result may be from the value worked out. */
enum number_accuracy {
	NUMBER_EXACT,		/* the value itself */
	NUMBER_ONE_ULP,		/* correctly rounded: a neighbour may be given */
	NUMBER_TWO_ULP,
	NUMBER_FIVE_ULP,
	NUMBER_ATAN,		/* 4096 ULP */
	NUMBER_ACOS,		/* the worse of 6.77e-5 and atan2's */
	NUMBER_ASIN,		/* the worse of 6.81e-5 and atan2's */
	NUMBER_SINE,		/* 2 to the -11 */
	NUMBER_TANGENT,		/* inherited from sin / cos */
	NUMBER_EXPONENT,	/* 3 + 2|x| ULP */
	NUMBER_LOGARITHM,	/* 2 to the -21 in [0.5, 2], else 3 ULP */
	NUMBER_POWER,		/* inherited from exp2(y * log2(x)) */
	NUMBER_HYPERBOLIC,	/* inherited from exp(x) and exp(-x) */
	NUMBER_TANH,		/* 1.0e-5 */
	NUMBER_INVERSE_HYPERBOLIC	/* inherited from the logarithm's formula */
};

/* One function of each component on its own: the call, its arguments, what it gives and how close. */
struct number_case {
	const char *name;		/* the WGSL name */
	unsigned arity;
	enum number_accuracy accuracy;
	double (*of)(double a, double b, double c);
	float a[NUMBER_VALUES];
	float b[NUMBER_VALUES];
	float c[NUMBER_VALUES];
};

/* The vector functions of the geometry, which take all the components together. */
enum number_geometry {
	NUMBER_LENGTH,
	NUMBER_DISTANCE,
	NUMBER_DOT,
	NUMBER_CROSS,
	NUMBER_NORMALIZE,
	NUMBER_REFLECT,
	NUMBER_FACE_FORWARD,
	NUMBER_REFRACT,
	NUMBER_MIX
};

/* The sources and the buffers of the cases, kept here to keep the stack small. */
static char number_text[NUMBER_SOURCE];
static size_t number_length;
static uint32_t number_input[NUMBER_WORDS];
static uint32_t number_output[NUMBER_WORDS];
static uint32_t number_expected[NUMBER_WORDS];
static double number_wanted[NUMBER_WORDS];
static double number_allowed[NUMBER_WORDS];

static void number_append(const char *format, ...);
static int number_run(const char *name, uint32_t input_words, uint32_t output_words);
static void number_compare_words(const char *name, uint32_t words);
static void number_compare_floats(const char *name, uint32_t words);
static uint32_t number_bits(float value);
static float number_float(uint32_t bits);
static double number_ulp(double value);
static double number_allowance(enum number_accuracy accuracy, double a, double b, double expected);
static double number_abs(double a, double b, double c);
static double number_acos(double a, double b, double c);
static double number_acosh(double a, double b, double c);
static double number_asin(double a, double b, double c);
static double number_asinh(double a, double b, double c);
static double number_atan(double a, double b, double c);
static double number_atanh(double a, double b, double c);
static double number_atan2(double a, double b, double c);
static double number_ceil(double a, double b, double c);
static double number_clamp(double a, double b, double c);
static double number_cos(double a, double b, double c);
static double number_cosh(double a, double b, double c);
static double number_degrees(double a, double b, double c);
static double number_exp(double a, double b, double c);
static double number_exp2(double a, double b, double c);
static double number_floor(double a, double b, double c);
static double number_fma(double a, double b, double c);
static double number_fract(double a, double b, double c);
static double number_inverse_sqrt(double a, double b, double c);
static double number_log(double a, double b, double c);
static double number_log2(double a, double b, double c);
static double number_max(double a, double b, double c);
static double number_min(double a, double b, double c);
static double number_pow(double a, double b, double c);
static double number_radians(double a, double b, double c);
static double number_round(double a, double b, double c);
static double number_saturate(double a, double b, double c);
static double number_sign(double a, double b, double c);
static double number_sin(double a, double b, double c);
static double number_sinh(double a, double b, double c);
static double number_smoothstep(double a, double b, double c);
static double number_sqrt(double a, double b, double c);
static double number_step(double a, double b, double c);
static double number_tan(double a, double b, double c);
static double number_tanh(double a, double b, double c);
static double number_trunc(double a, double b, double c);
static void number_componentwise(const struct number_case *number);
static void number_argument(char *text, size_t size, char buffer, unsigned group, unsigned width);
static void number_geometries(void);
static void number_geometry_case(enum number_geometry which, const char *name);
static void number_geometry_value(enum number_geometry which, unsigned width, const float *a, const float *b, const float *c, double out[NUMBER_LANES], double allowed[NUMBER_LANES]);
static double number_dot_of(const float *a, const float *b, unsigned width);
static void number_integers(void);
static uint32_t number_integer_value(unsigned which, uint32_t a, uint32_t b, uint32_t c, int is_signed);
static void number_integer_case(unsigned which, int is_signed, unsigned part);
static void number_integer_dots(void);
static void number_truths(void);
static void number_selects(void);
static void number_select_kind(unsigned kind);
static void number_matrices(void);
static void number_determinants(void);
static void number_transposes(unsigned columns);
static void number_textures(void);

/* The functions of one component at a time, on ordinary values; the last of a set tries edge and domain ends. */
static const struct number_case number_cases[] = {
	{ "abs", 1U, NUMBER_EXACT, number_abs,
		{ 1.5f, -2.5f, 0.0f, -0.0f, 3.0f, -3.0f, 100.0f, -100.0f, 0.25f, -0.75f, 7.0f, -1.0f }, { 0.0f }, { 0.0f } },
	{ "acos", 1U, NUMBER_ACOS, number_acos,
		{ -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, -0.9f, 0.9f, 0.1f, -0.1f, 0.25f, -0.25f, 0.75f }, { 0.0f }, { 0.0f } },
	{ "acosh", 1U, NUMBER_INVERSE_HYPERBOLIC, number_acosh,
		{ 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f, 8.0f, 10.0f, 16.0f, 50.0f, 100.0f }, { 0.0f }, { 0.0f } },
	{ "asin", 1U, NUMBER_ASIN, number_asin,
		{ -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, -0.9f, 0.9f, 0.1f, -0.1f, 0.25f, -0.25f, 0.75f }, { 0.0f }, { 0.0f } },
	{ "asinh", 1U, NUMBER_INVERSE_HYPERBOLIC, number_asinh,
		{ -3.0f, -1.0f, 0.0f, 1.0f, 3.0f, -0.5f, 0.5f, 2.0f, -2.0f, 4.0f, 0.25f, 10.0f }, { 0.0f }, { 0.0f } },
	{ "atan", 1U, NUMBER_ATAN, number_atan,
		{ -10.0f, -1.0f, 0.0f, 1.0f, 10.0f, -0.5f, 0.5f, 2.0f, -2.0f, 100.0f, 0.25f, -0.25f }, { 0.0f }, { 0.0f } },
	{ "atanh", 1U, NUMBER_INVERSE_HYPERBOLIC, number_atanh,
		{ -0.9f, -0.5f, 0.0f, 0.5f, 0.9f, -0.25f, 0.25f, 0.75f, -0.75f, 0.1f, -0.1f, 0.99f }, { 0.0f }, { 0.0f } },
	{ "atan2", 2U, NUMBER_ATAN, number_atan2,
		{ 1.0f, 1.0f, -1.0f, -1.0f, 2.0f, 0.5f, -0.5f, 3.0f, 0.0f, 5.0f, -5.0f, 1.0f },
		{ 1.0f, -1.0f, 1.0f, -1.0f, 3.0f, -4.0f, -0.5f, 0.5f, 2.0f, 1.0f, -3.0f, 10.0f }, { 0.0f } },
	{ "ceil", 1U, NUMBER_EXACT, number_ceil,
		{ 1.5f, -1.5f, 0.0f, 2.0f, -2.0f, 0.25f, -0.25f, 1000.5f, -1000.5f, 3.75f, -3.75f, 16777216.0f }, { 0.0f }, { 0.0f } },
	/* The bounds of the second half are the wrong way round, which clamp takes as min(max(e, low), high). */
	{ "clamp", 3U, NUMBER_EXACT, number_clamp,
		{ 0.5f, -3.0f, 3.0f, 0.0f, 1.0f, -1.0f, 0.0f, 10.0f, -10.0f, 0.25f, 5.0f, -5.0f },
		{ 0.0f, -1.0f, -1.0f, -1.0f, 1.0f, 0.0f, 5.0f, 2.0f, 2.0f, 1.0f, 3.0f, 4.0f },
		{ 1.0f, 1.0f, 1.0f, 1.0f, 2.0f, 0.5f, -5.0f, -2.0f, -2.0f, 0.0f, 1.0f, -4.0f } },
	{ "cos", 1U, NUMBER_SINE, number_cos,
		{ -3.0f, -1.5f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, -0.5f, -1.0f, -2.0f, 0.25f, 3.14f }, { 0.0f }, { 0.0f } },
	{ "cosh", 1U, NUMBER_HYPERBOLIC, number_cosh,
		{ -3.0f, -1.0f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, -0.5f, 4.0f, -2.0f, 0.25f, 5.0f }, { 0.0f }, { 0.0f } },
	{ "degrees", 1U, NUMBER_TWO_ULP, number_degrees,
		{ 0.0f, 1.0f, -1.0f, 3.14159265f, 1.57079633f, 2.0f, 0.5f, -2.0f, 10.0f, -10.0f, 0.001f, 100.0f }, { 0.0f }, { 0.0f } },
	{ "exp", 1U, NUMBER_EXPONENT, number_exp,
		{ 0.0f, 1.0f, -1.0f, 2.0f, -2.0f, 0.5f, -0.5f, 5.0f, -5.0f, 10.0f, 0.1f, -0.1f }, { 0.0f }, { 0.0f } },
	{ "exp2", 1U, NUMBER_EXPONENT, number_exp2,
		{ 0.0f, 1.0f, -1.0f, 2.0f, -2.0f, 0.5f, -0.5f, 5.0f, -5.0f, 10.0f, 0.1f, -0.1f }, { 0.0f }, { 0.0f } },
	{ "floor", 1U, NUMBER_EXACT, number_floor,
		{ 1.5f, -1.5f, 0.0f, 2.0f, -2.0f, 0.25f, -0.25f, 1000.5f, -1000.5f, 3.75f, -3.75f, 16777216.0f }, { 0.0f }, { 0.0f } },
	{ "fma", 3U, NUMBER_TWO_ULP, number_fma,
		{ 1.0f, 2.0f, -3.0f, 0.5f, 4.0f, -1.0f, 10.0f, 0.25f, 3.0f, -2.0f, 1.5f, 7.0f },
		{ 2.0f, 3.0f, 4.0f, 0.5f, -5.0f, -1.0f, 0.5f, 8.0f, 3.0f, 6.0f, 1.5f, 0.5f },
		{ 3.0f, -4.0f, 5.0f, 0.25f, 6.0f, -2.0f, 1.0f, 0.5f, -9.0f, 2.0f, -2.25f, 0.5f } },
	{ "fract", 1U, NUMBER_ONE_ULP, number_fract,
		{ 1.5f, -1.5f, 0.0f, 2.0f, -2.0f, 0.25f, -0.25f, 1000.5f, -1000.5f, 3.75f, -3.75f, 0.125f }, { 0.0f }, { 0.0f } },
	{ "inverseSqrt", 1U, NUMBER_TWO_ULP, number_inverse_sqrt,
		{ 1.0f, 4.0f, 16.0f, 0.25f, 2.0f, 3.0f, 100.0f, 0.01f, 9.0f, 0.5f, 7.0f, 1000.0f }, { 0.0f }, { 0.0f } },
	{ "log", 1U, NUMBER_LOGARITHM, number_log,
		{ 1.0f, 2.0f, 0.5f, 0.75f, 1.5f, 3.0f, 10.0f, 100.0f, 0.1f, 0.001f, 1000.0f, 8.0f }, { 0.0f }, { 0.0f } },
	{ "log2", 1U, NUMBER_LOGARITHM, number_log2,
		{ 1.0f, 2.0f, 0.5f, 0.75f, 1.5f, 3.0f, 10.0f, 100.0f, 0.1f, 0.001f, 1024.0f, 8.0f }, { 0.0f }, { 0.0f } },
	{ "max", 2U, NUMBER_EXACT, number_max,
		{ 1.0f, -1.0f, 0.0f, 3.0f, -3.0f, 100.0f, -100.0f, 0.5f, 2.0f, -2.0f, 7.0f, 7.0f },
		{ 2.0f, -2.0f, 5.0f, -5.0f, 3.0f, 99.0f, -99.0f, 0.25f, 2.0f, -1.0f, 6.0f, 8.0f }, { 0.0f } },
	{ "min", 2U, NUMBER_EXACT, number_min,
		{ 1.0f, -1.0f, 0.0f, 3.0f, -3.0f, 100.0f, -100.0f, 0.5f, 2.0f, -2.0f, 7.0f, 7.0f },
		{ 2.0f, -2.0f, 5.0f, -5.0f, 3.0f, 99.0f, -99.0f, 0.25f, 2.0f, -1.0f, 6.0f, 8.0f }, { 0.0f } },
	{ "pow", 2U, NUMBER_POWER, number_pow,
		{ 2.0f, 3.0f, 0.5f, 4.0f, 10.0f, 1.5f, 1.0f, 9.0f, 16.0f, 0.25f, 5.0f, 2.0f },
		{ 3.0f, 2.0f, 2.0f, 0.5f, 3.0f, -2.0f, 7.0f, -0.5f, 0.25f, -1.0f, 0.0f, 10.0f }, { 0.0f } },
	{ "radians", 1U, NUMBER_TWO_ULP, number_radians,
		{ 0.0f, 90.0f, -90.0f, 180.0f, 360.0f, 45.0f, 1.0f, -1.0f, 720.0f, 0.001f, 30.0f, 57.29578f }, { 0.0f }, { 0.0f } },
	{ "round", 1U, NUMBER_EXACT, number_round,
		{ 0.5f, 1.5f, 2.5f, -0.5f, -1.5f, -2.5f, 2.25f, -2.75f, 3.5f, 4.5f, 1000.5f, -7.0f }, { 0.0f }, { 0.0f } },
	{ "saturate", 1U, NUMBER_EXACT, number_saturate,
		{ -1.0f, 0.0f, 0.5f, 1.0f, 2.0f, 0.25f, 0.999f, -0.001f, 100.0f, -100.0f, 0.001f, 1.001f }, { 0.0f }, { 0.0f } },
	{ "sign", 1U, NUMBER_EXACT, number_sign,
		{ -5.0f, -0.5f, 0.0f, -0.0f, 0.5f, 5.0f, 1.0f, -1.0f, 1000.0f, -1000.0f, 0.001f, -0.001f }, { 0.0f }, { 0.0f } },
	{ "sin", 1U, NUMBER_SINE, number_sin,
		{ -3.0f, -1.5f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, -0.5f, -1.0f, -2.0f, 0.25f, 3.14f }, { 0.0f }, { 0.0f } },
	{ "sinh", 1U, NUMBER_HYPERBOLIC, number_sinh,
		{ -3.0f, -1.0f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, -0.5f, 4.0f, -2.0f, 0.25f, 5.0f }, { 0.0f }, { 0.0f } },
	/* The bounds of the second half are the wrong way round, which the formula of smoothstep takes as they are. */
	{ "smoothstep", 3U, NUMBER_TWO_ULP, number_smoothstep,
		{ 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, -1.0f, 1.0f, 1.0f, 5.0f, 4.0f, 1.0f, -1.0f },
		{ 1.0f, 1.0f, 1.0f, 2.0f, 4.0f, 1.0f, 0.0f, 0.0f, -5.0f, 2.0f, -1.0f, -3.0f },
		{ 0.25f, 0.5f, 1.5f, 1.0f, 3.0f, 0.0f, 0.25f, 2.0f, 0.0f, 3.0f, 0.5f, -2.5f } },
	{ "sqrt", 1U, NUMBER_FIVE_ULP, number_sqrt,
		{ 0.0f, 1.0f, 4.0f, 2.0f, 9.0f, 16.0f, 0.25f, 100.0f, 0.01f, 3.0f, 7.0f, 1000.0f }, { 0.0f }, { 0.0f } },
	{ "step", 2U, NUMBER_EXACT, number_step,
		{ 0.0f, 1.0f, 2.0f, -1.0f, 0.5f, 3.0f, -3.0f, 0.0f, 5.0f, 5.0f, 100.0f, -100.0f },
		{ 0.0f, 0.5f, 3.0f, -2.0f, 0.5f, 2.0f, -2.0f, -0.5f, 5.5f, 4.5f, 99.0f, -99.0f }, { 0.0f } },
	{ "tan", 1U, NUMBER_TANGENT, number_tan,
		{ -1.3f, -1.0f, 0.0f, 0.5f, 1.0f, 1.3f, -0.5f, 0.25f, -0.25f, 0.75f, -0.75f, 1.1f }, { 0.0f }, { 0.0f } },
	{ "tanh", 1U, NUMBER_TANH, number_tanh,
		{ -3.0f, -1.0f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, -0.5f, 4.0f, -2.0f, 0.25f, 5.0f }, { 0.0f }, { 0.0f } },
	{ "trunc", 1U, NUMBER_EXACT, number_trunc,
		{ 1.5f, -1.5f, 0.0f, 2.0f, -2.0f, 0.25f, -0.25f, 1000.5f, -1000.5f, 3.75f, -3.75f, 16777216.0f }, { 0.0f }, { 0.0f } }
};

/*
 * Tries the built-in functions of numbers, truth values, vectors and
 * matrices.
 */
void
emit_number_cases(void)
{
	size_t index;

	/* Each function of one component at a time. */
	for (index = 0U; index < sizeof(number_cases) / sizeof(number_cases[0]); index++)
		number_componentwise(&number_cases[index]);

	/* The functions of whole vectors, the integers, the truth values, the choices and the matrices. */
	number_geometries();
	number_integers();
	number_integer_dots();
	number_truths();
	number_selects();
	number_matrices();

	/* What is not written yet is refused. */
	number_textures();
}

/* Adds text to the source. */
static void
number_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(number_text + number_length, sizeof(number_text) - number_length, format, arguments);
	va_end(arguments);
	if (made > 0)
		number_length += (size_t)made;
}

/* Translates the source, reads it with the drivers and runs it once; 1 when the output is there. */
static int
number_run(
	const char *name,
	uint32_t input_words,
	uint32_t output_words)
{
	struct wgsl_emitted emitted;
	struct emit_resource resources[2];
	uint32_t groups[3];
	int complaints;
	int status;
	int ready;
	int device;

	/* The module, through the drivers. */
	ready = emit_words(name, number_text, "main", 0U, &emitted);
	if (!ready)
		return 0;
	ready = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!ready || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* One group over the input and the zeroed output. */
	memset(number_output, 0, sizeof(number_output));
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].binding = 0U;
	resources[0].data = number_input;
	resources[0].size = (size_t)input_words * sizeof(uint32_t);
	resources[1].kind = EMIT_STORAGE;
	resources[1].binding = 1U;
	resources[1].data = number_output;
	resources[1].size = (size_t)output_words * sizeof(uint32_t);
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, 2U, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether the output is there. */
	return status == 0;
}

/* Compares each word of the output with the one expected, naming the first that differs. */
static void
number_compare_words(
	const char *name,
	uint32_t words)
{
	char detail[160];
	uint32_t index;

	/* Every word. */
	for (index = 0U; index < words; index++) {
		if (number_output[index] == number_expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, number_output[index], number_expected[index]);
		emit_check(name, 0, detail);
		return;
	}
	emit_check(name, 1, "");
}

/* Compares each float of the output with the value wanted, within what is allowed. */
static void
number_compare_floats(
	const char *name,
	uint32_t words)
{
	char detail[160];
	uint32_t index;
	double given;
	double difference;

	/* Every word; a value that is not a number is never close. */
	for (index = 0U; index < words; index++) {
		given = (double)number_float(number_output[index]);
		if (given == number_wanted[index])
			continue;
		difference = fabs(given - number_wanted[index]);
		if (difference <= number_allowed[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %.9g, not %.9g within %.3g", index, given, number_wanted[index], number_allowed[index]);
		emit_check(name, 0, detail);
		return;
	}
	emit_check(name, 1, "");
}

/* The bits of a float. */
static uint32_t
number_bits(
	float value)
{
	uint32_t bits;

	/* The float's representation. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The float of bits. */
static float
number_float(
	uint32_t bits)
{
	float value;

	/* The representation's float. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The distance from a value's f32 magnitude to the next f32 above it. */
static double
number_ulp(
	double value)
{
	float magnitude;

	/* The spacing of the f32 numbers there. */
	magnitude = fabsf((float)value);
	return (double)(nextafterf(magnitude, INFINITY) - magnitude);
}

/*
 * How far a result may be from the value the specification's formula gives
 * (15.7.4), for the arguments of a function of one or two components.
 */
static double
number_allowance(
	enum number_accuracy accuracy,
	double a,
	double b,
	double expected)
{
	double ulp;
	double atan;
	double error;
	double logarithm;
	double product;

	/* The spacing at the result. */
	ulp = number_ulp(expected);
	atan = 4096.0 * ulp;
	switch (accuracy) {
	case NUMBER_EXACT:
		return 0.0;
	case NUMBER_ONE_ULP:
		return ulp;
	case NUMBER_TWO_ULP:
		return 2.0 * ulp;
	case NUMBER_FIVE_ULP:
		return 5.0 * ulp;
	case NUMBER_ATAN:
		return atan;
	case NUMBER_ACOS:
		return fmax(6.77e-5, atan);
	case NUMBER_ASIN:
		return fmax(6.81e-5, atan);
	case NUMBER_SINE:
		return ldexp(1.0, -11);
	case NUMBER_TANGENT:
		/* sin and cos within 2 to the -11 carried through the quotient, and its 2.5 ULP. */
		error = ldexp(1.0, -11) * (1.0 + fabs(expected)) / fabs(cos(a));
		return error + 2.5 * ulp;
	case NUMBER_EXPONENT:
		return (3.0 + 2.0 * fabs(a)) * ulp;
	case NUMBER_LOGARITHM:
		if (a >= 0.5 && a <= 2.0)
			return ldexp(1.0, -21);
		return 3.0 * ulp;
	case NUMBER_POWER:
		/* The logarithm's error times y, the product's rounding and exp2's 3 + 2|z| ULP. */
		logarithm = log2(a);
		product = b * logarithm;
		error = fmax(ldexp(1.0, -21), 3.0 * number_ulp(logarithm));
		error = fabs(b) * error + number_ulp(product);
		return fabs(expected) * log(2.0) * error + (3.0 + 2.0 * fabs(product)) * ulp;
	case NUMBER_HYPERBOLIC:
		/* The error of exp(x) and exp(-x), whose larger is exp(|x|). */
		return (4.0 + 2.0 * fabs(a)) * number_ulp(exp(fabs(a)));
	case NUMBER_TANH:
		return 1.0e-5;
	case NUMBER_INVERSE_HYPERBOLIC:
		/* A logarithm of a formula whose own rounding it carries. */
		return 2.0e-5;
	}

	/* Nothing is allowed beside the value itself. */
	return 0.0;
}

/* The magnitude. */
static double
number_abs(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return fabs(a);
}

/* The arc cosine. */
static double
number_acos(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return acos(a);
}

/* The inverse hyperbolic cosine. */
static double
number_acosh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return acosh(a);
}

/* The arc sine. */
static double
number_asin(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return asin(a);
}

/* The inverse hyperbolic sine. */
static double
number_asinh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return asinh(a);
}

/* The arc tangent. */
static double
number_atan(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return atan(a);
}

/* The inverse hyperbolic tangent. */
static double
number_atanh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return atanh(a);
}

/* atan2(y, x). */
static double
number_atan2(
	double a,
	double b,
	double c)
{
	/* The first argument is y. */
	(void)c;
	return atan2(a, b);
}

/* The smallest whole number not below. */
static double
number_ceil(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return ceil(a);
}

/* min(max(e, low), high), whatever the order of the bounds. */
static double
number_clamp(
	double a,
	double b,
	double c)
{
	double raised;

	/* The value raised to the low bound, then lowered to the high one. */
	raised = a > b ? a : b;
	return raised < c ? raised : c;
}

/* The cosine. */
static double
number_cos(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return cos(a);
}

/* The hyperbolic cosine. */
static double
number_cosh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return cosh(a);
}

/* Radians in degrees. */
static double
number_degrees(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return a * 57.295779513082322865;
}

/* e to the x. */
static double
number_exp(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return exp(a);
}

/* 2 to the x. */
static double
number_exp2(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return exp2(a);
}

/* The largest whole number not above. */
static double
number_floor(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return floor(a);
}

/* a * b + c. */
static double
number_fma(
	double a,
	double b,
	double c)
{
	/* The product and the sum. */
	return a * b + c;
}

/* x - floor(x). */
static double
number_fract(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return (double)(float)(a - floor(a));
}

/* 1 over the square root. */
static double
number_inverse_sqrt(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return 1.0 / sqrt(a);
}

/* The natural logarithm. */
static double
number_log(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return log(a);
}

/* The logarithm to base 2. */
static double
number_log2(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return log2(a);
}

/* The larger. */
static double
number_max(
	double a,
	double b,
	double c)
{
	/* Two arguments. */
	(void)c;
	return a > b ? a : b;
}

/* The smaller. */
static double
number_min(
	double a,
	double b,
	double c)
{
	/* Two arguments. */
	(void)c;
	return a < b ? a : b;
}

/* x to the y. */
static double
number_pow(
	double a,
	double b,
	double c)
{
	/* Two arguments. */
	(void)c;
	return pow(a, b);
}

/* Degrees in radians. */
static double
number_radians(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return a * 0.017453292519943295474;
}

/* The nearest whole number, halfway to the even one. */
static double
number_round(
	double a,
	double b,
	double c)
{
	double below;
	double over;

	/* The whole numbers around it, and the way it leans. */
	(void)b;
	(void)c;
	below = floor(a);
	over = a - below;
	if (over < 0.5)
		return below;
	if (over > 0.5)
		return below + 1.0;
	if (fmod(below, 2.0) == 0.0)
		return below;

	/* The even one is above. */
	return below + 1.0;
}

/* Held between 0 and 1. */
static double
number_saturate(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	if (a < 0.0)
		return 0.0;
	if (a > 1.0)
		return 1.0;
	return a;
}

/* 1, -1 or 0. */
static double
number_sign(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	if (a > 0.0)
		return 1.0;
	if (a < 0.0)
		return -1.0;
	return 0.0;
}

/* The sine. */
static double
number_sin(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return sin(a);
}

/* The hyperbolic sine. */
static double
number_sinh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return sinh(a);
}

/* t * t * (3 - 2t) of t = clamp((x - low) / (high - low), 0, 1). */
static double
number_smoothstep(
	double a,
	double b,
	double c)
{
	double t;

	/* The place of x between the bounds, held. */
	t = (c - a) / (b - a);
	if (t < 0.0)
		t = 0.0;
	if (t > 1.0)
		t = 1.0;
	return t * t * (3.0 - 2.0 * t);
}

/* The square root. */
static double
number_sqrt(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return sqrt(a);
}

/* step(edge, x): 1 where edge is not above x. */
static double
number_step(
	double a,
	double b,
	double c)
{
	/* The edge first. */
	(void)c;
	return a <= b ? 1.0 : 0.0;
}

/* The tangent. */
static double
number_tan(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return tan(a);
}

/* The hyperbolic tangent. */
static double
number_tanh(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return tanh(a);
}

/* Toward zero. */
static double
number_trunc(
	double a,
	double b,
	double c)
{
	/* One argument. */
	(void)b;
	(void)c;
	return trunc(a);
}

/* The text of an argument of a group at a width: its first components. */
static void
number_argument(
	char *text,
	size_t size,
	char buffer,
	unsigned group,
	unsigned width)
{
	static const char *const swizzles[NUMBER_LANES] = { ".x", ".xy", ".xyz", "" };

	/* The buffer's group and the swizzle of the width. */
	(void)snprintf(text, size, "p.%c[%u]%s", buffer, group, swizzles[width - 1U]);
}

/*
 * One module of a function of one component at a time: the three groups of
 * values at widths 1 to 4, each result padded to a vec4.
 */
static void
number_componentwise(
	const struct number_case *number)
{
	static const char *const padding[NUMBER_LANES] = { ", 0.0, 0.0, 0.0", ", 0.0, 0.0", ", 0.0", "" };
	char first[32];
	char second[32];
	char third[32];
	char call[160];
	double a;
	double b;
	double c;
	double expected;
	unsigned width;
	unsigned group;
	unsigned lane;
	unsigned index;
	uint32_t at;
	int ran;

	/* The buffers: the arguments side by side, and a vec4 for each result. */
	number_length = 0U;
	number_append("struct In { a: array<vec4f, %u>, b: array<vec4f, %u>, c: array<vec4f, %u> }\n"
		      "@group(0) @binding(0) var<storage> p: In;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<vec4f>;\n"
		      "@compute @workgroup_size(1) fn main() {\n", NUMBER_GROUPS, NUMBER_GROUPS, NUMBER_GROUPS);
	for (index = 0U; index < NUMBER_VALUES; index++) {
		number_input[index] = number_bits(number->a[index]);
		number_input[NUMBER_VALUES + index] = number_bits(number->b[index]);
		number_input[2U * NUMBER_VALUES + index] = number_bits(number->c[index]);
	}

	/* One statement for each width and group. */
	at = 0U;
	for (width = 1U; width <= NUMBER_LANES; width++) {
		for (group = 0U; group < NUMBER_GROUPS; group++) {
			number_argument(first, sizeof(first), 'a', group, width);
			number_argument(second, sizeof(second), 'b', group, width);
			number_argument(third, sizeof(third), 'c', group, width);
			if (number->arity == 1U)
				(void)snprintf(call, sizeof(call), "%s(%s)", number->name, first);
			else if (number->arity == 2U)
				(void)snprintf(call, sizeof(call), "%s(%s, %s)", number->name, first, second);
			else
				(void)snprintf(call, sizeof(call), "%s(%s, %s, %s)", number->name, first, second, third);
			if (width == NUMBER_LANES)
				number_append("r[%u] = %s;\n", (width - 1U) * NUMBER_GROUPS + group, call);
			else
				number_append("r[%u] = vec4f(%s%s);\n", (width - 1U) * NUMBER_GROUPS + group, call, padding[width - 1U]);
			for (lane = 0U; lane < NUMBER_LANES; lane++) {
				index = group * NUMBER_LANES + lane;
				number_wanted[at] = 0.0;
				number_allowed[at] = 0.0;
				if (lane < width) {
					a = (double)number->a[index];
					b = (double)number->b[index];
					c = (double)number->c[index];
					expected = number->of(a, b, c);
					number_wanted[at] = expected;
					number_allowed[at] = number_allowance(number->accuracy, a, b, expected);
				}
				at++;
			}
		}
	}
	number_append("}\n");
	ran = number_run(number->name, 3U * NUMBER_VALUES, at);
	if (ran)
		number_compare_floats(number->name, at);
}

/* The sum of the products of the first components. */
static double
number_dot_of(
	const float *a,
	const float *b,
	unsigned width)
{
	double sum;
	unsigned lane;

	/* Component by component. */
	sum = 0.0;
	for (lane = 0U; lane < width; lane++)
		sum += (double)a[lane] * (double)b[lane];
	return sum;
}

/*
 * What a function of whole vectors gives for one group of a width, and how far
 * a result may be: the formulas of 17.5, computed here in double.
 */
static void
number_geometry_value(
	enum number_geometry which,
	unsigned width,
	const float *a,
	const float *b,
	const float *c,
	double out[NUMBER_LANES],
	double allowed[NUMBER_LANES])
{
	double difference[NUMBER_LANES];
	double dot;
	double length;
	double eta;
	double k;
	unsigned lane;

	/* Nothing past the width; the values are ordinary, so a few ULP of the terms is enough. */
	for (lane = 0U; lane < NUMBER_LANES; lane++) {
		out[lane] = 0.0;
		allowed[lane] = 0.0;
	}
	for (lane = 0U; lane < NUMBER_LANES; lane++)
		difference[lane] = lane < width ? (double)a[lane] - (double)b[lane] : 0.0;
	eta = (double)c[0];

	/* Each function. */
	switch (which) {
	case NUMBER_LENGTH:
		length = 0.0;
		for (lane = 0U; lane < width; lane++)
			length += (double)a[lane] * (double)a[lane];
		out[0] = sqrt(length);
		allowed[0] = 1.0e-5 * (1.0 + out[0]);
		break;
	case NUMBER_DISTANCE:
		length = 0.0;
		for (lane = 0U; lane < width; lane++)
			length += difference[lane] * difference[lane];
		out[0] = sqrt(length);
		allowed[0] = 1.0e-5 * (1.0 + out[0]);
		break;
	case NUMBER_DOT:
		out[0] = number_dot_of(a, b, width);
		allowed[0] = 1.0e-5 * (1.0 + fabs(out[0]));
		break;
	case NUMBER_CROSS:
		out[0] = (double)a[1] * b[2] - (double)a[2] * b[1];
		out[1] = (double)a[2] * b[0] - (double)a[0] * b[2];
		out[2] = (double)a[0] * b[1] - (double)a[1] * b[0];
		for (lane = 0U; lane < 3U; lane++)
			allowed[lane] = 1.0e-4;
		break;
	case NUMBER_NORMALIZE:
		length = sqrt(number_dot_of(a, a, width));
		for (lane = 0U; lane < width; lane++) {
			out[lane] = (double)a[lane] / length;
			allowed[lane] = 1.0e-5;
		}
		break;
	case NUMBER_REFLECT:
		dot = number_dot_of(b, a, width);
		for (lane = 0U; lane < width; lane++) {
			out[lane] = (double)a[lane] - 2.0 * dot * (double)b[lane];
			allowed[lane] = 1.0e-4 * (1.0 + fabs(out[lane]));
		}
		break;
	case NUMBER_FACE_FORWARD:
		dot = number_dot_of(b, c, width);
		for (lane = 0U; lane < width; lane++)
			out[lane] = dot < 0.0 ? (double)a[lane] : -(double)a[lane];
		break;
	case NUMBER_REFRACT:
		dot = number_dot_of(b, a, width);
		k = 1.0 - eta * eta * (1.0 - dot * dot);
		for (lane = 0U; lane < width && k >= 0.0; lane++) {
			out[lane] = eta * (double)a[lane] - (eta * dot + sqrt(k)) * (double)b[lane];
			allowed[lane] = 1.0e-4 * (1.0 + fabs(out[lane]));
		}
		break;
	case NUMBER_MIX:
		for (lane = 0U; lane < width; lane++) {
			out[lane] = (double)a[lane] * (1.0 - eta) + (double)b[lane] * eta;
			allowed[lane] = 1.0e-5 * (1.0 + fabs(out[lane]));
		}
		break;
	}
}

/* A module of one function of whole vectors at each width it takes. */
static void
number_geometry_case(
	enum number_geometry which,
	const char *name)
{
	static const float a[NUMBER_VALUES] = {
		1.0f, 2.0f, -2.0f, 0.5f, 0.6f, 0.8f, 0.0f, 0.0f, -3.0f, 4.0f, 12.0f, 1.0f
	};
	static const float b[NUMBER_VALUES] = {
		0.0f, 1.0f, 0.0f, 0.0f, 0.8f, -0.6f, 0.0f, 0.0f, 2.0f, -1.0f, 3.0f, 5.0f
	};
	static const float c[NUMBER_VALUES] = {
		0.75f, 1.0f, 0.0f, 0.0f, 2.5f, -1.0f, 0.5f, 1.0f, -0.25f, -1.0f, -2.0f, -3.0f
	};
	static const char *const padding[NUMBER_LANES] = { ", 0.0, 0.0, 0.0", ", 0.0, 0.0", ", 0.0", "" };
	char first[32];
	char second[32];
	char third[32];
	char weight[32];
	char call[160];
	double out[NUMBER_LANES];
	double allowed[NUMBER_LANES];
	unsigned width;
	unsigned least;
	unsigned most;
	unsigned group;
	unsigned lane;
	unsigned index;
	uint32_t at;
	int scalar;
	int ran;

	/* length and distance take a scalar too; cross takes a vec3 alone. */
	least = 2U;
	most = NUMBER_LANES;
	if (which == NUMBER_LENGTH || which == NUMBER_DISTANCE)
		least = 1U;
	if (which == NUMBER_CROSS) {
		least = 3U;
		most = 3U;
	}
	scalar = 0;
	if (which == NUMBER_LENGTH || which == NUMBER_DISTANCE || which == NUMBER_DOT)
		scalar = 1;

	/* The buffers, and the values. */
	number_length = 0U;
	number_append("struct In { a: array<vec4f, %u>, b: array<vec4f, %u>, c: array<vec4f, %u> }\n"
		      "@group(0) @binding(0) var<storage> p: In;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<vec4f>;\n"
		      "@compute @workgroup_size(1) fn main() {\n", NUMBER_GROUPS, NUMBER_GROUPS, NUMBER_GROUPS);
	for (index = 0U; index < NUMBER_VALUES; index++) {
		number_input[index] = number_bits(a[index]);
		number_input[NUMBER_VALUES + index] = number_bits(b[index]);
		number_input[2U * NUMBER_VALUES + index] = number_bits(c[index]);
	}

	/* One statement for each width and group. */
	call[0] = '\0';
	at = 0U;
	for (width = least; width <= most; width++) {
		for (group = 0U; group < NUMBER_GROUPS; group++) {
			number_argument(first, sizeof(first), 'a', group, width);
			number_argument(second, sizeof(second), 'b', group, width);
			number_argument(third, sizeof(third), 'c', group, width);
			(void)snprintf(weight, sizeof(weight), "p.c[%u].x", group);
			switch (which) {
			case NUMBER_LENGTH:
				(void)snprintf(call, sizeof(call), "length(%s)", first);
				break;
			case NUMBER_DISTANCE:
				(void)snprintf(call, sizeof(call), "distance(%s, %s)", first, second);
				break;
			case NUMBER_DOT:
				(void)snprintf(call, sizeof(call), "dot(%s, %s)", first, second);
				break;
			case NUMBER_CROSS:
				(void)snprintf(call, sizeof(call), "cross(%s, %s)", first, second);
				break;
			case NUMBER_NORMALIZE:
				(void)snprintf(call, sizeof(call), "normalize(%s)", first);
				break;
			case NUMBER_REFLECT:
				(void)snprintf(call, sizeof(call), "reflect(%s, %s)", first, second);
				break;
			case NUMBER_FACE_FORWARD:
				(void)snprintf(call, sizeof(call), "faceForward(%s, %s, %s)", first, second, third);
				break;
			case NUMBER_REFRACT:
				(void)snprintf(call, sizeof(call), "refract(%s, %s, %s)", first, second, weight);
				break;
			case NUMBER_MIX:
				(void)snprintf(call, sizeof(call), "mix(%s, %s, %s)", first, second, weight);
				break;
			}
			if (scalar)
				number_append("r[%u] = vec4f(%s, 0.0, 0.0, 0.0);\n", (width - least) * NUMBER_GROUPS + group, call);
			else if (width == NUMBER_LANES)
				number_append("r[%u] = %s;\n", (width - least) * NUMBER_GROUPS + group, call);
			else
				number_append("r[%u] = vec4f(%s%s);\n", (width - least) * NUMBER_GROUPS + group, call, padding[width - 1U]);
			number_geometry_value(which, width, a + group * NUMBER_LANES, b + group * NUMBER_LANES,
					      c + group * NUMBER_LANES, out, allowed);
			for (lane = 0U; lane < NUMBER_LANES; lane++) {
				number_wanted[at] = out[lane];
				number_allowed[at] = allowed[lane];
				at++;
			}
		}
	}
	number_append("}\n");
	ran = number_run(name, 3U * NUMBER_VALUES, at);
	if (ran)
		number_compare_floats(name, at);
}

/* Every function of whole vectors. */
static void
number_geometries(void)
{
	/* Each on its own module. */
	number_geometry_case(NUMBER_LENGTH, "length");
	number_geometry_case(NUMBER_DISTANCE, "distance");
	number_geometry_case(NUMBER_DOT, "dot-f32");
	number_geometry_case(NUMBER_CROSS, "cross");
	number_geometry_case(NUMBER_NORMALIZE, "normalize");
	number_geometry_case(NUMBER_REFLECT, "reflect");
	number_geometry_case(NUMBER_FACE_FORWARD, "faceForward");
	number_geometry_case(NUMBER_REFRACT, "refract");
	number_geometry_case(NUMBER_MIX, "mix-scalar-weight");
}

/* The integer functions, by their number: min, max, clamp, abs, sign. */
static uint32_t
number_integer_value(
	unsigned which,
	uint32_t a,
	uint32_t b,
	uint32_t c,
	int is_signed)
{
	uint32_t raised;

	/* min and max of the signed or the unsigned values. */
	if (which == 0U) {
		if (is_signed)
			return (int32_t)a < (int32_t)b ? a : b;
		return a < b ? a : b;
	}
	if (which == 1U) {
		if (is_signed)
			return (int32_t)a > (int32_t)b ? a : b;
		return a > b ? a : b;
	}

	/* clamp(e, low, high) is min(max(e, low), high), whatever the order of the bounds. */
	if (which == 2U) {
		raised = number_integer_value(1U, a, b, 0U, is_signed);
		return number_integer_value(0U, raised, c, 0U, is_signed);
	}

	/* abs: the smallest i32 is itself, and a u32 is itself. */
	if (which == 3U) {
		if (is_signed && (int32_t)a < 0)
			return 0U - a;
		return a;
	}

	/* sign of an i32. */
	if (a == 0U)
		return 0U;
	if ((int32_t)a < 0)
		return 0xffffffffU;
	return 1U;
}

/*
 * A module of one integer function of one kind: four groups of values at widths
 * 1 to 4.  Each part takes another sixteen of the sixty-four pairs of edge
 * values.
 */
static void
number_integer_case(
	unsigned which,
	int is_signed,
	unsigned part)
{
	static const uint32_t signed_edges[NUMBER_EDGES] = {
		0x00000000U, 0x00000001U, 0xffffffffU, 0x00000002U, 0x80000000U, 0x7fffffffU, 0xfffffffeU, 0x00000064U
	};
	static const uint32_t unsigned_edges[NUMBER_EDGES] = {
		0x00000000U, 0x00000001U, 0x00000002U, 0xffffffffU, 0x80000000U, 0x7fffffffU, 0x00000003U, 0x00000064U
	};
	static const char *const names[5] = { "min", "max", "clamp", "abs", "sign" };
	static const char *const kinds[2] = { "u32", "i32" };
	static const char *const padding[NUMBER_LANES] = { "0, 0, 0", "0, 0", "0", "" };
	const uint32_t *edges;
	char first[32];
	char second[32];
	char third[32];
	char call[160];
	char label[64];
	char type[16];
	uint32_t a[NUMBER_INTEGER_VALUES];
	uint32_t b[NUMBER_INTEGER_VALUES];
	uint32_t c[NUMBER_INTEGER_VALUES];
	uint32_t at;
	unsigned width;
	unsigned group;
	unsigned lane;
	unsigned index;
	unsigned pair;
	int ran;

	/* The values: every pair over the parts, and a third argument that also puts the bounds the wrong way round. */
	edges = unsigned_edges;
	if (is_signed)
		edges = signed_edges;
	(void)snprintf(type, sizeof(type), "%s", kinds[is_signed]);
	for (index = 0U; index < NUMBER_INTEGER_VALUES; index++) {
		pair = part * NUMBER_INTEGER_VALUES + index;
		a[index] = edges[pair / NUMBER_EDGES];
		b[index] = edges[pair % NUMBER_EDGES];
		c[index] = edges[(pair / 2U + pair % 3U) % NUMBER_EDGES];
		if (which >= 3U)
			a[index] = edges[index % NUMBER_EDGES];
		number_input[index] = a[index];
		number_input[NUMBER_INTEGER_VALUES + index] = b[index];
		number_input[2U * NUMBER_INTEGER_VALUES + index] = c[index];
	}

	/* The buffers. */
	number_length = 0U;
	number_append("struct In { a: array<vec4<%s>, %u>, b: array<vec4<%s>, %u>, c: array<vec4<%s>, %u> }\n"
		      "@group(0) @binding(0) var<storage> p: In;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<vec4<%s>>;\n"
		      "@compute @workgroup_size(1) fn main() {\n", type, NUMBER_INTEGER_GROUPS, type, NUMBER_INTEGER_GROUPS,
		      type, NUMBER_INTEGER_GROUPS, type);

	/* One statement for each width and group. */
	at = 0U;
	for (width = 1U; width <= NUMBER_LANES; width++) {
		for (group = 0U; group < NUMBER_INTEGER_GROUPS; group++) {
			number_argument(first, sizeof(first), 'a', group, width);
			number_argument(second, sizeof(second), 'b', group, width);
			number_argument(third, sizeof(third), 'c', group, width);
			if (which >= 3U)
				(void)snprintf(call, sizeof(call), "%s(%s)", names[which], first);
			else if (which == 2U)
				(void)snprintf(call, sizeof(call), "%s(%s, %s, %s)", names[which], first, second, third);
			else
				(void)snprintf(call, sizeof(call), "%s(%s, %s)", names[which], first, second);
			if (width == NUMBER_LANES)
				number_append("r[%u] = %s;\n", (width - 1U) * NUMBER_INTEGER_GROUPS + group, call);
			else
				number_append("r[%u] = vec4<%s>(%s, %s);\n", (width - 1U) * NUMBER_INTEGER_GROUPS + group, type, call,
					      padding[width - 1U]);
			for (lane = 0U; lane < NUMBER_LANES; lane++) {
				index = group * NUMBER_LANES + lane;
				number_expected[at] = 0U;
				if (lane < width)
					number_expected[at] = number_integer_value(which, a[index], b[index], c[index], is_signed);
				at++;
			}
		}
	}
	number_append("}\n");
	(void)snprintf(label, sizeof(label), "%s-%s-%u", names[which], type, part);
	ran = number_run(label, 3U * NUMBER_INTEGER_VALUES, at);
	if (ran)
		number_compare_words(label, at);
}

/* min, max and clamp on every pair of edges, abs of both kinds and sign of i32. */
static void
number_integers(void)
{
	unsigned which;
	unsigned part;
	int is_signed;

	/* The two arguments' functions over all the pairs, in four parts. */
	for (which = 0U; which < 3U; which++) {
		for (is_signed = 0; is_signed < 2; is_signed++) {
			for (part = 0U; part < 4U; part++)
				number_integer_case(which, is_signed, part);
		}
	}

	/* One argument's functions on the edges. */
	number_integer_case(3U, 0, 0U);
	number_integer_case(3U, 1, 0U);
	number_integer_case(4U, 1, 0U);
}

/* dot of i32 and u32 vectors of two to four components, whose sums and products wrap. */
static void
number_integer_dots(void)
{
	static const uint32_t a[NUMBER_VALUES] = {
		1U, 2U, 3U, 4U, 0x80000000U, 0xffffffffU, 0x7fffffffU, 2U, 0x10000U, 0x10001U, 0xfffffffdU, 7U
	};
	static const uint32_t b[NUMBER_VALUES] = {
		5U, 6U, 7U, 8U, 0x80000000U, 0x80000000U, 2U, 3U, 0x10000U, 3U, 5U, 0xfffffff9U
	};
	static const char *const kinds[2] = { "u32", "i32" };
	char first[32];
	char second[32];
	char label[32];
	char type[16];
	uint32_t sum;
	uint32_t at;
	unsigned width;
	unsigned group;
	unsigned lane;
	unsigned index;
	int is_signed;
	int ran;

	/* Both kinds, which have the same bits for the sum of products. */
	for (is_signed = 0; is_signed < 2; is_signed++) {
		(void)snprintf(type, sizeof(type), "%s", kinds[is_signed]);
		for (index = 0U; index < NUMBER_VALUES; index++) {
			number_input[index] = a[index];
			number_input[NUMBER_VALUES + index] = b[index];
		}
		number_length = 0U;
		number_append("struct In { a: array<vec4<%s>, %u>, b: array<vec4<%s>, %u> }\n"
			      "@group(0) @binding(0) var<storage> p: In;\n"
			      "@group(0) @binding(1) var<storage, read_write> r: array<%s>;\n"
			      "@compute @workgroup_size(1) fn main() {\n", type, NUMBER_GROUPS, type, NUMBER_GROUPS, type);
		at = 0U;
		for (width = 2U; width <= NUMBER_LANES; width++) {
			for (group = 0U; group < NUMBER_GROUPS; group++) {
				number_argument(first, sizeof(first), 'a', group, width);
				number_argument(second, sizeof(second), 'b', group, width);
				number_append("r[%u] = dot(%s, %s);\n", at, first, second);
				sum = 0U;
				for (lane = 0U; lane < width; lane++) {
					index = group * NUMBER_LANES + lane;
					sum += a[index] * b[index];
				}
				number_expected[at] = sum;
				at++;
			}
		}
		number_append("}\n");
		(void)snprintf(label, sizeof(label), "dot-%s", type);
		ran = number_run(label, 2U * NUMBER_VALUES, at);
		if (ran)
			number_compare_words(label, at);
	}
}

/* all and any of every value of four bools, at each width, four values to a module. */
static void
number_truths(void)
{
	static const char *const swizzles[NUMBER_LANES] = { ".x", ".xy", ".xyz", "" };
	static const char *const types[NUMBER_LANES] = { "bool", "vec2<bool>", "vec3<bool>", "vec4<bool>" };
	char label[32];
	uint32_t at;
	unsigned part;
	unsigned group;
	unsigned width;
	unsigned lane;
	unsigned value;
	unsigned bit;
	int any;
	int all;
	int ran;

	/* Each value of four bools is a group of four words. */
	for (part = 0U; part < 4U; part++) {
		for (group = 0U; group < 4U; group++) {
			value = part * 4U + group;
			for (lane = 0U; lane < NUMBER_LANES; lane++)
				number_input[group * NUMBER_LANES + lane] = (value >> lane) & 1U;
		}
		number_length = 0U;
		number_append("@group(0) @binding(0) var<storage> p: array<vec4u>;\n"
			      "@group(0) @binding(1) var<storage, read_write> r: array<u32>;\n"
			      "@compute @workgroup_size(1) fn main() {\n");
		at = 0U;
		for (group = 0U; group < 4U; group++) {
			value = part * 4U + group;
			for (width = 1U; width <= NUMBER_LANES; width++) {
				if (width == 1U) {
					number_append("r[%u] = u32(any(p[%u].x != 0u)); r[%u] = u32(all(p[%u].x != 0u));\n",
						      at, group, at + 1U, group);
				} else {
					number_append("r[%u] = u32(any(%s(p[%u]%s))); r[%u] = u32(all(%s(p[%u]%s)));\n",
						      at, types[width - 1U], group, swizzles[width - 1U],
						      at + 1U, types[width - 1U], group, swizzles[width - 1U]);
				}
				any = 0;
				all = 1;
				for (bit = 0U; bit < width; bit++) {
					if ((value & (1U << bit)) != 0U)
						any = 1;
					else
						all = 0;
				}
				number_expected[at] = (uint32_t)any;
				number_expected[at + 1U] = (uint32_t)all;
				at += 2U;
			}
		}
		number_append("}\n");
		(void)snprintf(label, sizeof(label), "truth-%u", part);
		ran = number_run(label, 16U, at);
		if (ran)
			number_compare_words(label, at);
	}
}

/*
 * select of one kind (0 f32, 1 i32, 2 u32, 3 bool): a scalar, and each vector
 * with one bool and with one of each component, on two groups of values.  A
 * bool's result is written as a u32.
 */
static void
number_select_kind(
	unsigned kind)
{
	static const uint32_t f32_values[8] = {
		0x3f800000U, 0x40000000U, 0x40400000U, 0x40800000U, 0xbf800000U, 0xc0000000U, 0x41200000U, 0x42c80000U
	};
	static const uint32_t i32_values[8] = { 1U, 2U, 3U, 4U, 0xffffffffU, 0x80000000U, 10U, 100U };
	static const uint32_t bool_values[8] = { 1U, 1U, 0U, 0U, 1U, 0U, 1U, 0U };
	static const char *const names[4] = { "f32", "i32", "u32", "bool" };
	static const char *const stored[4] = { "f32", "i32", "u32", "u32" };
	static const char *const swizzles[NUMBER_LANES] = { ".x", ".xy", ".xyz", "" };
	static const char *const bools[NUMBER_LANES] = { "bool", "vec2<bool>", "vec3<bool>", "vec4<bool>" };
	static const char *const padding[NUMBER_LANES] = { ", 0, 0, 0", ", 0, 0", ", 0", "" };
	const uint32_t *values;
	char first[96];
	char second[96];
	char condition[96];
	char chosen_text[512];
	char label[32];
	uint32_t no[8];
	uint32_t yes[8];
	uint32_t picked[8];
	uint32_t at;
	uint32_t word;
	unsigned width;
	unsigned group;
	unsigned lane;
	unsigned form;
	unsigned index;
	int ran;

	/* The false values are the table, the true ones the same turned round, and the conditions vary. */
	values = f32_values;
	if (kind == 1U || kind == 2U)
		values = i32_values;
	if (kind == 3U)
		values = bool_values;
	for (index = 0U; index < 8U; index++) {
		no[index] = values[index];
		yes[index] = values[(index + 3U) % 8U];
		if (kind == 3U)
			yes[index] = 1U - no[index];
		picked[index] = (index * 5U + 1U) % 3U == 0U;
		number_input[index] = no[index];
		number_input[8U + index] = yes[index];
		number_input[16U + index] = picked[index];
	}

	/* The buffers: the false values, the true values and the conditions, four words to a group. */
	number_length = 0U;
	number_append("struct In { f: array<vec4<%s>, 2>, t: array<vec4<%s>, 2>, c: array<vec4u, 2> }\n"
		      "@group(0) @binding(0) var<storage> p: In;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<vec4<%s>>;\n"
		      "@compute @workgroup_size(1) fn main() {\n", stored[kind], stored[kind], stored[kind]);

	/* A scalar, then each vector with one condition (form 0) and with one per component (form 1). */
	at = 0U;
	for (width = 1U; width <= NUMBER_LANES; width++) {
		for (form = 0U; form < 2U; form++) {
			if (width == 1U && form == 1U)
				continue;
			for (group = 0U; group < 2U; group++) {
				/* The two values of the width; bools are made of the words. */
				(void)snprintf(first, sizeof(first), "p.f[%u]%s", group, swizzles[width - 1U]);
				(void)snprintf(second, sizeof(second), "p.t[%u]%s", group, swizzles[width - 1U]);
				if (kind == 3U) {
					(void)snprintf(first, sizeof(first), "%s(p.f[%u]%s)", bools[width - 1U], group, swizzles[width - 1U]);
					(void)snprintf(second, sizeof(second), "%s(p.t[%u]%s)", bools[width - 1U], group, swizzles[width - 1U]);
				}

				/* One condition, or one for each component. */
				(void)snprintf(condition, sizeof(condition), "p.c[%u].x != 0u", group);
				if (form == 1U)
					(void)snprintf(condition, sizeof(condition), "%s(p.c[%u]%s)", bools[width - 1U], group, swizzles[width - 1U]);
				(void)snprintf(chosen_text, sizeof(chosen_text), "select(%s, %s, %s)", first, second, condition);
				if (kind == 3U && width == 1U)
					(void)snprintf(chosen_text, sizeof(chosen_text), "u32(select(%s, %s, %s))", first, second, condition);
				else if (kind == 3U)
					(void)snprintf(chosen_text, sizeof(chosen_text), "vec%uu(select(%s, %s, %s))", width, first, second, condition);
				if (width == NUMBER_LANES)
					number_append("r[%u] = %s;\n", at / NUMBER_LANES, chosen_text);
				else
					number_append("r[%u] = vec4<%s>(%s%s);\n", at / NUMBER_LANES, stored[kind], chosen_text, padding[width - 1U]);

				/* The chosen value of each component. */
				for (lane = 0U; lane < NUMBER_LANES; lane++) {
					word = 0U;
					if (lane < width) {
						index = group * NUMBER_LANES + lane;
						word = no[index];
						if (form == 0U)
							index = group * NUMBER_LANES;
						if (picked[index] != 0U)
							word = yes[group * NUMBER_LANES + lane];
					}
					number_expected[at + lane] = word;
				}
				at += NUMBER_LANES;
			}
		}
	}
	number_append("}\n");
	(void)snprintf(label, sizeof(label), "select-%s", names[kind]);
	ran = number_run(label, 24U, at);
	if (ran)
		number_compare_words(label, at);
}

/* select of each kind. */
static void
number_selects(void)
{
	unsigned kind;

	/* f32, i32, u32 and bool. */
	for (kind = 0U; kind < 4U; kind++)
		number_select_kind(kind);
}

/* determinant of the three square matrices, of small whole numbers, so the values are exact. */
static void
number_determinants(void)
{
	static const double matrices[3][16] = {
		{ 2.0, 1.0, 3.0, 4.0 },
		{ 2.0, 0.0, 1.0, 1.0, 3.0, 2.0, 1.0, 1.0, 4.0 },
		{ 1.0, 0.0, 2.0, 0.0, 0.0, 3.0, 0.0, 1.0, 2.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 2.0 }
	};
	static const double expected[3] = { 5.0, 18.0, -15.0 };
	unsigned size;
	unsigned index;
	unsigned count;
	int ran;

	/* The matrices from constants, scaled by a value of the input so that none is folded. */
	number_length = 0U;
	number_append("@group(0) @binding(0) var<storage> p: array<f32>;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<f32>;\n"
		      "@compute @workgroup_size(1) fn main() {\nlet k = p[0];\n");
	number_input[0] = number_bits(1.0f);
	for (size = 2U; size <= 4U; size++) {
		count = size * size;
		number_append("let m%u = mat%ux%uf(", size, size, size);
		for (index = 0U; index < count; index++)
			number_append("%s%.1f", index == 0U ? "" : ",", matrices[size - 2U][index]);
		number_append(") * k;\nr[%u] = determinant(m%u);\n", size - 2U, size);
		number_wanted[size - 2U] = expected[size - 2U];
		number_allowed[size - 2U] = 1.0e-4;
	}
	number_append("}\n");
	ran = number_run("determinant", 1U, 3U);
	if (ran)
		number_compare_floats("determinant", 3U);
}

/* transpose of the matrices of one count of columns and each count of rows. */
static void
number_transposes(
	unsigned columns)
{
	char label[32];
	unsigned rows;
	unsigned index;
	unsigned column;
	unsigned row;
	uint32_t at;
	int ran;

	/* A matrix of the values 1, 2, ... column by column, scaled by 1. */
	number_length = 0U;
	number_append("@group(0) @binding(0) var<storage> p: array<f32>;\n"
		      "@group(0) @binding(1) var<storage, read_write> r: array<f32>;\n"
		      "@compute @workgroup_size(1) fn main() {\nlet k = p[0];\n");
	number_input[0] = number_bits(1.0f);
	at = 0U;
	for (rows = 2U; rows <= 4U; rows++) {
		number_append("let m%u = mat%ux%uf(", rows, columns, rows);
		for (index = 0U; index < columns * rows; index++)
			number_append("%s%u.0", index == 0U ? "" : ",", index + 1U);
		number_append(") * k;\nlet t%u = transpose(m%u);\n", rows, rows);
		for (column = 0U; column < rows; column++) {
			for (row = 0U; row < columns; row++) {
				number_append("r[%u] = t%u[%u][%u];\n", at, rows, column, row);
				number_wanted[at] = (double)(row * rows + column + 1U);
				number_allowed[at] = 0.0;
				at++;
			}
		}
	}
	number_append("}\n");
	(void)snprintf(label, sizeof(label), "transpose-%u", columns);
	ran = number_run(label, 1U, at);
	if (ran)
		number_compare_floats(label, at);
}

/* The determinants and the transposes. */
static void
number_matrices(void)
{
	unsigned columns;

	/* Each size and shape. */
	number_determinants();
	for (columns = 2U; columns <= 4U; columns++)
		number_transposes(columns);
}

/* A texture's load and dimensions in a compute shader are translated. */
static void
number_textures(void)
{
	/* Textures. */
	emit_driver_refuses_by("nvrtx", "image or sampler access in a compute shader");
	(void)emit_only("number-texture-load",
		"@group(0) @binding(0) var t: texture_2d<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> r: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { r[0] = textureLoad(t, vec2i(0), 0).x; }\n",
		NULL);
	emit_driver_refuses_by("nvrtx", "image or sampler access in a compute shader");
	(void)emit_only("number-texture",
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> r: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { r[0] = textureDimensions(t).x; }\n",
		NULL);
}
