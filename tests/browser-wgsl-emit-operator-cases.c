/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's operators and conversions: every operator of
 * the integers and of f32 on every pair of edge values, the comparisons, the
 * conversions, the matrices, && and || in both of their shapes, and the marks
 * of what an expression does beside giving a value.
 *
 * What is expected is worked out here from the WGSL specification, not from
 * the translation.
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/emit-internal.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The values tried, how many pairs of them, and the pairs in vec4s. */
#define OPERATOR_VALUES		16U
#define OPERATOR_PAIRS		(OPERATOR_VALUES * OPERATOR_VALUES)
#define OPERATOR_VECTORS	(OPERATOR_PAIRS / 4U)

/*
 * The most statements of one module, of scalars and of vectors: PowerVR's
 * compiler takes no more operations than about this many need.
 */
#define OPERATOR_CHUNK		64U
#define OPERATOR_VECTOR_CHUNK	16U

/* The most characters of a source, and the most words a case writes. */
#define OPERATOR_SOURCE		(256U * 1024U)
#define OPERATOR_WORDS		(8U * OPERATOR_PAIRS)

/* How an expected word is compared. */
enum operator_match {
	OPERATOR_EXACT,		/* the same bits */
	OPERATOR_ANY,		/* any value: the specification fixes none */
	OPERATOR_FLUSHED,	/* the bits, or those where subnormal numbers are zero */
	OPERATOR_CLOSE		/* a float within a relative difference */
};

/* One expected word. */
struct operator_expect {
	uint32_t bits;
	uint32_t flushed;
	int match;
};

/* One integer operator: its sign in WGSL and what it gives on two words. */
struct operator_integer {
	const char *sign;
	uint32_t (*of)(uint32_t a, uint32_t b, int is_signed);
};

/* The marks each && and || got, its right side's, in the order of the nodes. */
#define OPERATOR_MARKS		32U

/* The sources and the buffers of the cases, kept here to keep the stack small. */
static char operator_text[OPERATOR_SOURCE];
static size_t operator_length;
static uint32_t operator_input[2U * OPERATOR_PAIRS];
static uint32_t operator_output[OPERATOR_WORDS];
static struct operator_expect operator_expected[OPERATOR_WORDS];

/* Whether the marking makes every && and || branch, and what it saw. */
static int operator_branching;
static uint8_t operator_marks[OPERATOR_MARKS];
static unsigned operator_mark_count;

void wgsl_emit_effects_real(struct wgsl_emitter *emitter);

static void operator_append(const char *format, ...);
static void operator_begin(const char *types);
static int operator_run(const char *name, uint32_t input_words, uint32_t output_words);
static void operator_compare(const char *name, uint32_t words);
static uint32_t operator_bits(float value);
static float operator_float(uint32_t bits);
static uint32_t int_add(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_subtract(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_multiply(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_divide(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_remainder(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_and(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_or(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_xor(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_left(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_right(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_equal(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_unequal(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_less(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_less_equal(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_greater(uint32_t a, uint32_t b, int is_signed);
static uint32_t int_greater_equal(uint32_t a, uint32_t b, int is_signed);
static void operator_integers(const char *name, int is_signed, int vector, const struct operator_integer *operator, int shifts, int compares);
static void operator_every_integer(void);
static void operator_floats(void);
static int operator_float_truth(unsigned which, float a, float b);
static void operator_float_runs(unsigned which, const char *sign, unsigned vector);
static void operator_float_expect(struct operator_expect *expect, unsigned which, float a, float b);
static float operator_flush(float value);
static void operator_unaries(void);
static void operator_guards(void);
static void operator_conversions(void);
static void operator_convert_expect(struct operator_expect *expect, unsigned from, unsigned to, uint32_t bits);
static void operator_constructors(void);
static void operator_matrices(void);
static void operator_matrix_shape(unsigned columns, unsigned rows, unsigned inner);
static void operator_matrix_constant(const char *name, unsigned columns, unsigned rows, float matrix[4][4]);
static void operator_matrix_begin(unsigned columns, unsigned rows, float left[4][4], float second[4][4]);
static void operator_shortcircuit(int branching);
static void operator_effects(void);
static void operator_translated(void);

/*
 * Tries the operators, the conversions and the effects.
 */
void
emit_operator_cases(void)
{
	/* Every integer operator and comparison on every pair. */
	operator_every_integer();

	/* f32, the unary operators and the guards a constant leaves out. */
	operator_floats();
	operator_unaries();
	operator_guards();

	/* The conversions, the constructors and the matrices. */
	operator_conversions();
	operator_constructors();
	operator_matrices();

	/* && and || in one instruction and in a selection, and the marks. */
	operator_shortcircuit(0);
	operator_shortcircuit(1);
	operator_effects();

	/* What the earlier parts refused and this one translates. */
	operator_translated();
}

/*
 * The marking of the translation's effects, and then the marks the cases want:
 * every && and || made to branch, and what each was marked with.
 */
void
wgsl_emit_effects(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_node *nodes;
	uint32_t node;
	uint32_t right;

	/* The translation's own marking first, then the loops the flow cases mark. */
	wgsl_emit_effects_real(emitter);
	emit_flow_mark(emitter);

	/* Each && and || of the module. */
	nodes = emitter->tree->nodes;
	operator_mark_count = 0U;
	for (node = 1U; node < emitter->tree->node_count; node++) {
		if (nodes[node].kind != WGSL_NODE_BINARY)
			continue;
		if (nodes[node].detail != WGSL_TOKEN_AND_AND && nodes[node].detail != WGSL_TOKEN_OR_OR)
			continue;
		right = nodes[node].b;
		if (operator_mark_count < OPERATOR_MARKS) {
			operator_marks[operator_mark_count] = emitter->effects[right];
			operator_mark_count++;
		}
		if (operator_branching != 0)
			emitter->effects[right] |= WGSL_EFFECT_CALL;
	}
}

/* Adds text to the source. */
static void
operator_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(operator_text + operator_length, sizeof(operator_text) - operator_length, format, arguments);
	va_end(arguments);
	if (made > 0)
		operator_length += (size_t)made;
}

/* Starts a source with the input and output buffers of the given structure's members and the output's type. */
static void
operator_begin(
	const char *types)
{
	/* The input at binding 0, the output at binding 1, and main's opening. */
	operator_length = 0U;
	operator_append("%s\n@compute @workgroup_size(1) fn main() {\n", types);
}

/* Ends the source, translates it, reads it with the drivers and runs it once. */
static int
operator_run(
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
	operator_append("}\n");
	ready = emit_words(name, operator_text, "main", 0U, &emitted);
	if (!ready)
		return 0;
	ready = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!ready || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* One group over the input and the zeroed output. */
	memset(operator_output, 0, sizeof(operator_output));
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].binding = 0U;
	resources[0].data = operator_input;
	resources[0].size = (size_t)input_words * sizeof(uint32_t);
	resources[1].kind = EMIT_STORAGE;
	resources[1].binding = 1U;
	resources[1].data = operator_output;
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

/* Compares each word of the output as its expectation says, naming the first that fails. */
static void
operator_compare(
	const char *name,
	uint32_t words)
{
	const struct operator_expect *expect;
	char detail[160];
	uint32_t index;
	float given;
	float wanted;
	float scale;
	int same;

	/* Every word. */
	for (index = 0U; index < words; index++) {
		expect = &operator_expected[index];
		same = operator_output[index] == expect->bits;
		if (expect->match == OPERATOR_ANY)
			same = 1;
		if (expect->match == OPERATOR_FLUSHED && operator_output[index] == expect->flushed)
			same = 1;
		if (expect->match == OPERATOR_CLOSE) {
			given = operator_float(operator_output[index]);
			wanted = operator_float(expect->bits);
			scale = fabsf(wanted) * 1.0e-6f;
			if (fabsf(given - wanted) <= scale + 1.0e-6f)
				same = 1;
		}
		if (same)
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x (%s)", index, operator_output[index], expect->bits, "see the case");
		emit_check(name, 0, detail);
		return;
	}
	emit_check(name, 1, "");
}

/* The bits of a float. */
static uint32_t
operator_bits(
	float value)
{
	uint32_t bits;

	/* The float's representation. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The float of bits. */
static float
operator_float(
	uint32_t bits)
{
	float value;

	/* The representation's float. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The sum, difference and product wrap around. */
static uint32_t
int_add(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* The wrapping sum. */
	(void)is_signed;
	return a + b;
}

/* a - b modulo 2 to the 32. */
static uint32_t
int_subtract(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* The wrapping difference. */
	(void)is_signed;
	return a - b;
}

/* a * b modulo 2 to the 32. */
static uint32_t
int_multiply(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* The wrapping product. */
	(void)is_signed;
	return a * b;
}

/* x / 0 is x, the smallest i32 / -1 is itself, and a signed quotient rounds toward zero. */
static uint32_t
int_divide(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	int32_t quotient;

	/* The cases WGSL names, then C's own division. */
	if (b == 0U)
		return a;
	if (!is_signed)
		return a / b;
	if (a == 0x80000000U && b == 0xffffffffU)
		return a;
	quotient = (int32_t)a / (int32_t)b;
	return (uint32_t)quotient;
}

/* x % 0 is 0, the smallest i32 % -1 is 0, and a signed remainder takes the sign of the left side. */
static uint32_t
int_remainder(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	int32_t remainder;

	/* The cases WGSL names, then C's own remainder. */
	if (b == 0U)
		return 0U;
	if (!is_signed)
		return a % b;
	if (a == 0x80000000U && b == 0xffffffffU)
		return 0U;
	remainder = (int32_t)a % (int32_t)b;
	return (uint32_t)remainder;
}

/* a & b. */
static uint32_t
int_and(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* Bit by bit. */
	(void)is_signed;
	return a & b;
}

/* a | b. */
static uint32_t
int_or(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* Bit by bit. */
	(void)is_signed;
	return a | b;
}

/* a ^ b. */
static uint32_t
int_xor(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* Bit by bit. */
	(void)is_signed;
	return a ^ b;
}

/* a << (b mod 32). */
static uint32_t
int_left(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* The low five bits of the amount. */
	(void)is_signed;
	return a << (b % 32U);
}

/* a >> (b mod 32): arithmetic for i32, which copies the sign bit in from the top. */
static uint32_t
int_right(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	uint32_t amount;
	uint32_t shifted;

	/* The low five bits of the amount; an i32 keeps its sign. */
	amount = b % 32U;
	shifted = a >> amount;
	if (is_signed && (a & 0x80000000U) != 0U && amount != 0U)
		shifted |= ~(0xffffffffU >> amount);
	return shifted;
}

/* a == b. */
static uint32_t
int_equal(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* The same bits are the same number. */
	(void)is_signed;
	return a == b;
}

/* a != b. */
static uint32_t
int_unequal(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* Different bits are different numbers. */
	(void)is_signed;
	return a != b;
}

/* a < b, of the signed or the unsigned values. */
static uint32_t
int_less(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* By the sign of the type. */
	if (is_signed)
		return (int32_t)a < (int32_t)b;
	return a < b;
}

/* a <= b. */
static uint32_t
int_less_equal(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* By the sign of the type. */
	if (is_signed)
		return (int32_t)a <= (int32_t)b;
	return a <= b;
}

/* a > b. */
static uint32_t
int_greater(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* By the sign of the type. */
	if (is_signed)
		return (int32_t)a > (int32_t)b;
	return a > b;
}

/* a >= b. */
static uint32_t
int_greater_equal(
	uint32_t a,
	uint32_t b,
	int is_signed)
{
	/* By the sign of the type. */
	if (is_signed)
		return (int32_t)a >= (int32_t)b;
	return a >= b;
}

/*
 * The modules of one operator on every pair of the edge values: scalar or vec4,
 * of i32 or u32, a shift's right side being u32 and a comparison's result
 * turned into u32.  Each module takes a run of pairs.
 */
static void
operator_integers(
	const char *name,
	int is_signed,
	int vector,
	const struct operator_integer *operator,
	int shifts,
	int compares)
{
	static const uint32_t values[OPERATOR_VALUES] = {
		0x00000000U, 0x00000001U, 0xffffffffU, 0x00000002U, 0xfffffffeU, 0x80000000U, 0x7fffffffU, 0x0000001fU,
		0x00000020U, 0x00000021U, 0x80000001U, 0x00000003U, 0xfffffffdU, 0x55555555U, 0x7ffffffeU, 0x00000064U
	};
	const char *left;
	const char *right;
	const char *result;
	char types[512];
	char label[96];
	unsigned pair;
	unsigned index;
	unsigned group;
	unsigned first;
	unsigned chunk;
	unsigned lane;
	uint32_t a;
	uint32_t b;
	uint32_t at;
	uint32_t width;
	uint32_t groups;
	int ran;

	/* The buffers' types: the left side, the right side and the result. */
	left = is_signed ? "i32" : "u32";
	right = shifts ? "u32" : left;
	result = compares ? "u32" : left;
	width = vector ? 4U : 1U;
	groups = OPERATOR_PAIRS / width;

	/* Every pair, the left values first, then the right ones. */
	for (pair = 0U; pair < OPERATOR_PAIRS; pair++) {
		operator_input[pair] = values[pair / OPERATOR_VALUES];
		operator_input[OPERATOR_PAIRS + pair] = values[pair % OPERATOR_VALUES];
	}

	/* The declarations. */
	if (vector)
		(void)snprintf(types, sizeof(types),
			       "struct In { a: array<vec4<%s>, %u>, b: array<vec4<%s>, %u> }\n"
			       "@group(0) @binding(0) var<storage> p: In;\n"
			       "@group(0) @binding(1) var<storage, read_write> r: array<vec4<%s>>;",
			       left, groups, right, groups, result);
	else
		(void)snprintf(types, sizeof(types),
			       "struct In { a: array<%s, %u>, b: array<%s, %u> }\n"
			       "@group(0) @binding(0) var<storage> p: In;\n"
			       "@group(0) @binding(1) var<storage, read_write> r: array<%s>;",
			       left, groups, right, groups, result);

	/* One statement for each group, a module of at most a chunk of them; a signed division's guard halves it. */
	chunk = vector ? OPERATOR_VECTOR_CHUNK : OPERATOR_CHUNK;
	if (is_signed && (operator->of == int_divide || operator->of == int_remainder))
		chunk /= 2U;
	for (first = 0U; first < groups; first += chunk) {
		operator_begin(types);
		at = 0U;
		for (group = first; group < groups && group < first + chunk; group++) {
			if (compares && vector)
				operator_append("r[%u] = vec4u(p.a[%u] %s p.b[%u]);\n", group - first, group, operator->sign, group);
			else if (compares)
				operator_append("r[%u] = u32(p.a[%u] %s p.b[%u]);\n", group - first, group, operator->sign, group);
			else
				operator_append("r[%u] = p.a[%u] %s p.b[%u];\n", group - first, group, operator->sign, group);
			for (lane = 0U; lane < width; lane++) {
				index = group * width + lane;
				a = operator_input[index];
				b = operator_input[OPERATOR_PAIRS + index];
				operator_expected[at].bits = operator->of(a, b, is_signed);
				operator_expected[at].match = OPERATOR_EXACT;
				at++;
			}
		}
		(void)snprintf(label, sizeof(label), "%s-%u", name, first);
		ran = operator_run(label, 2U * OPERATOR_PAIRS, at);
		if (ran)
			operator_compare(label, at);
	}
}

/* Every integer operator, each kind as scalars and as vectors. */
static void
operator_every_integer(void)
{
	static const struct operator_integer operators[16] = {
		{ "+", int_add }, { "-", int_subtract }, { "*", int_multiply }, { "/", int_divide }, { "%", int_remainder },
		{ "&", int_and }, { "|", int_or }, { "^", int_xor }, { "<<", int_left }, { ">>", int_right },
		{ "==", int_equal }, { "!=", int_unequal }, { "<", int_less }, { "<=", int_less_equal },
		{ ">", int_greater }, { ">=", int_greater_equal }
	};
	static const char *const names[16] = {
		"add", "subtract", "multiply", "divide", "remainder", "and", "or", "xor", "left", "right",
		"equal", "unequal", "less", "less-equal", "greater", "greater-equal"
	};
	static const char *const kinds[2] = { "u32", "i32" };
	static const char *const widths[2] = { "scalar", "vec4" };
	char name[64];
	unsigned which;
	int is_signed;
	int vector;
	int shifts;
	int compares;

	/* Each operator, kind and width. */
	for (which = 0U; which < 16U; which++) {
		shifts = which == 8U || which == 9U;
		compares = which >= 10U;
		for (is_signed = 0; is_signed < 2; is_signed++) {
			for (vector = 0; vector < 2; vector++) {
				(void)snprintf(name, sizeof(name), "%s-%s-%s", names[which], kinds[is_signed], widths[vector]);
				operator_integers(name, is_signed, vector, &operators[which], shifts, compares);
			}
		}
	}
}

/* A number with the subnormal ones taken as zero, keeping the sign. */
static float
operator_flush(
	float value)
{
	/* A subnormal is zero. */
	if (value != 0.0f && fabsf(value) < FLT_MIN)
		return copysignf(0.0f, value);
	return value;
}

/* What one f32 operator (0 + 1 - 2 * 3 / 4 %) gives on two numbers, and how to compare it. */
static void
operator_float_expect(
	struct operator_expect *expect,
	unsigned which,
	float a,
	float b)
{
	float x;
	float y;
	float given;
	float flushed;
	int finite;

	/* The number, and the number where subnormal numbers are zero. */
	x = operator_flush(a);
	y = operator_flush(b);
	switch (which) {
	case 0:
		given = a + b;
		flushed = operator_flush(x + y);
		break;
	case 1:
		given = a - b;
		flushed = operator_flush(x - y);
		break;
	case 2:
		given = a * b;
		flushed = operator_flush(x * y);
		break;
	case 3:
		given = a / b;
		flushed = operator_flush(x / y);
		break;
	default:
		given = a - b * truncf(a / b);
		flushed = given;
		break;
	}
	expect->bits = operator_bits(given);
	expect->flushed = operator_bits(flushed);
	expect->match = OPERATOR_FLUSHED;

	/* An overflow, a division by zero and a subnormal divisor have values the specification does not fix. */
	finite = isfinite(given) && isfinite(flushed);
	if (!finite)
		expect->match = OPERATOR_ANY;
	if (which >= 3U && y == 0.0f)
		expect->match = OPERATOR_ANY;

	/* A quotient is within its error, and a remainder loses its digits where the quotient is large. */
	if (which == 3U && expect->match != OPERATOR_ANY)
		expect->match = OPERATOR_CLOSE;
	if (which == 4U && expect->match != OPERATOR_ANY) {
		expect->match = OPERATOR_CLOSE;
		if (fabsf(a / b) > 1.0e6f || x == 0.0f || (a != x) || (b != y))
			expect->match = OPERATOR_ANY;
	}
}

/* What one f32 comparison (0 == 1 != 2 < 3 <= 4 > 5 >=) gives on two numbers. */
static int
operator_float_truth(
	unsigned which,
	float a,
	float b)
{
	/* Each comparison. */
	switch (which) {
	case 0:
		return a == b;
	case 1:
		return a != b;
	case 2:
		return a < b;
	case 3:
		return a <= b;
	case 4:
		return a > b;
	default:
		return a >= b;
	}
}

/* Every f32 operator and comparison on every pair of the edge values, as vec4s and as scalars. */
static void
operator_floats(void)
{
	static const uint32_t values[OPERATOR_VALUES] = {
		0x00000000U, 0x80000000U, 0x00000001U, 0x80000001U, 0x7f7fffffU, 0xff7fffffU, 0x00800000U, 0x3f800000U,
		0xbf800000U, 0x40000000U, 0x3f000000U, 0x40b00000U, 0xc0b00000U, 0xc0000000U, 0x40200000U, 0x40400000U
	};
	static const char *const signs[11] = { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=" };
	unsigned pair;
	unsigned which;
	unsigned vector;

	/* Every pair, the left values first. */
	for (pair = 0U; pair < OPERATOR_PAIRS; pair++) {
		operator_input[pair] = values[pair / OPERATOR_VALUES];
		operator_input[OPERATOR_PAIRS + pair] = values[pair % OPERATOR_VALUES];
	}

	/* The arithmetic is the first five, the rest compare. */
	for (which = 0U; which < 11U; which++) {
		for (vector = 0U; vector < 2U; vector++)
			operator_float_runs(which, signs[which], vector);
	}
}

/* The modules of one f32 operator, scalar or vec4, each of a run of pairs. */
static void
operator_float_runs(
	unsigned which,
	const char *sign,
	unsigned vector)
{
	struct operator_expect *expect;
	char label[64];
	unsigned width;
	unsigned groups;
	unsigned first;
	unsigned chunk;
	unsigned group;
	unsigned lane;
	unsigned pair;
	uint32_t at;
	float a;
	float b;
	int truth;
	int flushed;
	int ran;

	/* The statements of a module, each on a scalar or a vec4 of pairs. */
	width = vector ? 4U : 1U;
	groups = OPERATOR_PAIRS / width;
	chunk = vector ? OPERATOR_VECTOR_CHUNK : OPERATOR_CHUNK;
	for (first = 0U; first < groups; first += chunk) {
		if (which >= 5U && vector)
			operator_begin("struct In { a: array<vec4f, 64>, b: array<vec4f, 64> }\n"
				       "@group(0) @binding(0) var<storage> p: In;\n"
				       "@group(0) @binding(1) var<storage, read_write> r: array<vec4u>;");
		else if (which >= 5U)
			operator_begin("struct In { a: array<f32, 256>, b: array<f32, 256> }\n"
				       "@group(0) @binding(0) var<storage> p: In;\n"
				       "@group(0) @binding(1) var<storage, read_write> r: array<u32>;");
		else if (vector)
			operator_begin("struct In { a: array<vec4f, 64>, b: array<vec4f, 64> }\n"
				       "@group(0) @binding(0) var<storage> p: In;\n"
				       "@group(0) @binding(1) var<storage, read_write> r: array<vec4f>;");
		else
			operator_begin("struct In { a: array<f32, 256>, b: array<f32, 256> }\n"
				       "@group(0) @binding(0) var<storage> p: In;\n"
				       "@group(0) @binding(1) var<storage, read_write> r: array<f32>;");

		/* A statement for each group, and what each of its lanes gives. */
		at = 0U;
		for (group = first; group < groups && group < first + chunk; group++) {
			if (which >= 5U && vector)
				operator_append("r[%u] = vec4u(p.a[%u] %s p.b[%u]);\n", group - first, group, sign, group);
			else if (which >= 5U)
				operator_append("r[%u] = u32(p.a[%u] %s p.b[%u]);\n", group - first, group, sign, group);
			else
				operator_append("r[%u] = p.a[%u] %s p.b[%u];\n", group - first, group, sign, group);
			for (lane = 0U; lane < width; lane++) {
				pair = group * width + lane;
				a = operator_float(operator_input[pair]);
				b = operator_float(operator_input[OPERATOR_PAIRS + pair]);
				expect = &operator_expected[at];
				at++;
				if (which < 5U) {
					operator_float_expect(expect, which, a, b);
					continue;
				}
				truth = operator_float_truth(which - 5U, a, b);
				flushed = operator_float_truth(which - 5U, operator_flush(a), operator_flush(b));
				expect->bits = (uint32_t)truth;
				expect->flushed = (uint32_t)flushed;
				expect->match = OPERATOR_FLUSHED;
			}
		}
		(void)snprintf(label, sizeof(label), "float-%u-%s-%u", which, vector ? "vec4" : "scalar", first);
		ran = operator_run(label, 2U * OPERATOR_PAIRS, at);
		if (ran)
			operator_compare(label, at);
	}
}

/* The unary operators on runtime values, the sign of a remainder, and ! of bool vectors. */
static void
operator_unaries(void)
{
	static const uint32_t input[8] = { 0x80000000U, 0x00000005U, 0xfffffffbU, 0x00000000U, 0x40b00000U, 0xc0000000U, 0xc0b00000U, 0x40000000U };
	static const uint32_t expected[20] = {
		/* -i of each: MIN is itself. */
		0x80000000U, 0xfffffffbU, 0x00000005U, 0x00000000U,
		/* ~u of each. */
		0x7fffffffU, 0xfffffffaU, 0x00000004U, 0xffffffffU,
		/* -f of 5.5, -2.0, -5.5, 2.0 is each of these. */
		1U, 1U, 1U, 1U,
		/* 5.5 % -2.0 is 1.5 and -5.5 % 2.0 is -1.5; !(5.5 > 0.0); the last i is 0. */
		1U, 1U, 0U, 1U,
		/* !vec2<bool>(true, false). */
		0U, 1U, 0U, 0U
	};
	uint32_t index;
	int ran;

	/* The input words. */
	memcpy(operator_input, input, sizeof(input));

	/* The operators, each on runtime values. */
	operator_begin("struct In { i: vec4<i32>, f: vec4f }\n"
		       "@group(0) @binding(0) var<storage> p: In;\n"
		       "@group(0) @binding(1) var<storage, read_write> r: array<vec4u>;");
	operator_append("let u = vec4u(p.i);\n");
	operator_append("r[0] = vec4u(-p.i);\n");
	operator_append("r[1] = ~u;\n");
	operator_append("let n = -p.f;\n");
	operator_append("r[2] = vec4u(u32(n.x == -5.5), u32(n.y == 2.0), u32(n.z == 5.5), u32(n.w == -2.0));\n");
	operator_append("let a = p.f.x %% p.f.y;\n");
	operator_append("let b = p.f.z %% p.f.w;\n");
	operator_append("let t = p.f.x > 0.0;\n");
	operator_append("r[3] = vec4u(u32(a == 1.5), u32(b == -1.5), u32(!t), u32(p.i.w == 0));\n");
	operator_append("let v = !(vec2<bool>(t, !t));\n");
	operator_append("r[4] = vec4u(u32(v.x), u32(v.y), 0u, 0u);\n");
	for (index = 0U; index < 20U; index++) {
		operator_expected[index].bits = expected[index];
		operator_expected[index].match = OPERATOR_EXACT;
	}
	ran = operator_run("unary", 8U, 20U);
	if (ran)
		operator_compare("unary", 20U);
}

/* A constant right side that needs no guard gets none; the others keep theirs, and the values stay right. */
static void
operator_guards(void)
{
	static const uint32_t expected[8] = {
		0xd5555556U,	/* MIN / 3 = -715827882 */
		0xfffffffdU,	/* MIN % 5 = -3 */
		0x80000000U,	/* MIN / -1 = MIN, guarded */
		0x00000000U,	/* MIN % -1 = 0, guarded */
		0x00000000U,	/* MIN << 31 = 0 */
		0x0000000aU,	/* 31u / 3u */
		0x80000000U,	/* 1u << 31u */
		0x00000001U	/* 31u % 3u */
	};
	struct wgsl_emitted emitted;
	uint32_t at;
	uint32_t length;
	uint32_t opcode;
	uint32_t selects;
	uint32_t ands;
	uint32_t index;
	int ready;
	int ran;

	/* The module's words say which guards it has: two signed guards are selects, and no shift needs a mask. */
	operator_input[0] = 0x80000000U;
	operator_input[1] = 31U;
	operator_begin("struct In { i: i32, u: u32 }\n"
		       "@group(0) @binding(0) var<storage> p: In;\n"
		       "@group(0) @binding(1) var<storage, read_write> r: array<u32>;");
	operator_append("r[0] = u32(p.i / 3);\n");
	operator_append("r[1] = u32(p.i %% 5);\n");
	operator_append("r[2] = u32(p.i / -1);\n");
	operator_append("r[3] = u32(p.i %% -1);\n");
	operator_append("r[4] = u32(p.i << 31u);\n");
	operator_append("r[5] = p.u / 3u;\n");
	operator_append("r[6] = 1u << p.u;\n");
	operator_append("r[7] = p.u %% 3u;\n");
	operator_append("}\n");
	ready = emit_words("guards-words", operator_text, "main", 0U, &emitted);
	if (ready) {
		selects = 0U;
		ands = 0U;
		for (at = 5U; at < emitted.count; at += length) {
			length = emitted.words[at] >> 16;
			opcode = emitted.words[at] & 0xffffU;
			if (opcode == SPV_OP_SELECT)
				selects++;
			if (opcode == SPV_OP_BITWISE_AND)
				ands++;
			if (length == 0U)
				break;
		}
		emit_check("guards count", selects == 2U && ands == 1U, "not two signed guards and one mask");
		wgsl_emitted_release(&emitted);
	}

	/* The same source without the closing brace, run. */
	operator_length -= 2U;
	for (index = 0U; index < 8U; index++) {
		operator_expected[index].bits = expected[index];
		operator_expected[index].match = OPERATOR_EXACT;
	}
	ran = operator_run("guards", 2U, 8U);
	if (ran)
		operator_compare("guards", 8U);
}

/* What a conversion from a kind (0 bool, 1 i32, 2 u32, 3 f32) to a kind gives on a source word. */
static void
operator_convert_expect(
	struct operator_expect *expect,
	unsigned from,
	unsigned to,
	uint32_t bits)
{
	double exact;
	float value;
	float rounded;
	float other;

	/* The source's value, a bool being that of the word not zero. */
	exact = (double)bits;
	if (from == 1U)
		exact = (double)(int32_t)bits;
	if (from == 3U)
		exact = (double)operator_float(bits);
	if (from == 0U)
		exact = bits != 0U;
	expect->match = OPERATOR_EXACT;

	/* A conversion to the same kind keeps the value's bits. */
	if (from == to && from != 0U) {
		expect->bits = bits;
		return;
	}
	switch (to) {
	case 0:
		expect->bits = exact != 0.0;
		break;
	case 1:
		if (from == 2U) {
			expect->bits = bits;
			break;
		}
		if (isnan(exact)) {
			expect->match = OPERATOR_ANY;
			break;
		}
		if (exact >= 2147483520.0)
			exact = 2147483520.0;
		if (exact <= -2147483648.0)
			exact = -2147483648.0;
		expect->bits = (uint32_t)(int32_t)exact;
		break;
	case 2:
		if (from == 1U) {
			expect->bits = bits;
			break;
		}
		if (isnan(exact)) {
			expect->match = OPERATOR_ANY;
			break;
		}
		if (exact >= 4294967040.0)
			exact = 4294967040.0;
		if (exact <= 0.0)
			exact = 0.0;
		expect->bits = (uint32_t)exact;
		break;
	default:
		value = (float)exact;
		expect->bits = operator_bits(value);
		if (from == 3U) {
			expect->bits = bits;
			break;
		}
		/* An integer that f32 cannot hold may be rounded either way. */
		if ((double)value != exact) {
			rounded = value;
			if ((double)value > exact)
				other = nextafterf(rounded, -INFINITY);
			else
				other = nextafterf(rounded, INFINITY);
			expect->flushed = operator_bits(other);
			expect->match = OPERATOR_FLUSHED;
		}
		break;
	}
}

/* Every conversion between the scalar kinds on edge values, scalar and vector. */
static void
operator_conversions(void)
{
	static const uint32_t numbers[16] = {
		0x4f000000U, 0xcf000000U, 0x4f800000U, 0x7f7fffffU, 0xff7fffffU, 0xbf000000U, 0x7fc00000U, 0x4effffffU,
		0x4f7fffffU, 0x407ccccdU, 0xc07ccccdU, 0x00000000U, 0x80000000U, 0x3fc00000U, 0x42c80000U, 0xbf800000U
	};
	static const uint32_t integers[16] = {
		0x00000000U, 0x00000001U, 0xffffffffU, 0x80000000U, 0x7fffffffU, 0x00000002U, 0xfffffffeU, 0x01000001U,
		0x7ffffffeU, 0x80000001U, 0x00000064U, 0x01000000U, 0xfeffffffU, 0x55555555U, 0xaaaaaaaaU, 0x00010000U
	};
	static const char *const kinds[4] = { "bool", "i32", "u32", "f32" };
	static const char *const vectors[4] = { "vec4<bool>", "vec4<i32>", "vec4<u32>", "vec4<f32>" };
	const uint32_t *words;
	char types[512];
	char name[64];
	char value[64];
	unsigned from;
	unsigned to;
	unsigned vector;
	unsigned index;
	unsigned width;
	uint32_t at;
	int ran;

	/* Each pair of kinds. */
	for (from = 0U; from < 4U; from++) {
		for (to = 0U; to < 4U; to++) {
			for (vector = 0U; vector < 2U; vector++) {
				/* The source words: a bool is read from an integer. */
				words = from == 3U ? numbers : integers;
				memcpy(operator_input, words, 16U * sizeof(uint32_t));
				width = vector ? 4U : 1U;
				(void)snprintf(types, sizeof(types),
					       "@group(0) @binding(0) var<storage> p: array<%s>;\n"
					       "@group(0) @binding(1) var<storage, read_write> r: array<%s>;",
					       from == 0U ? (vector ? "vec4<u32>" : "u32") : (vector ? vectors[from] : kinds[from]),
					       to == 0U ? (vector ? "vec4<u32>" : "u32") : (vector ? vectors[to] : kinds[to]));
				operator_begin(types);

				/* Each value converted, and turned into a u32 where the result is a bool. */
				for (index = 0U; index < 16U / width; index++) {
					if (from == 0U)
						(void)snprintf(value, sizeof(value), "%s(p[%u])", vector ? vectors[0] : kinds[0], index);
					else
						(void)snprintf(value, sizeof(value), "p[%u]", index);
					if (to == 0U)
						operator_append("r[%u] = %s(%s(%s));\n", index, vector ? "vec4<u32>" : "u32", vector ? vectors[0] : kinds[0], value);
					else
						operator_append("r[%u] = %s(%s);\n", index, vector ? vectors[to] : kinds[to], value);
				}
				for (at = 0U; at < 16U; at++) {
					operator_convert_expect(&operator_expected[at], from, to, words[at]);
					if (to == 0U && operator_expected[at].match == OPERATOR_EXACT)
						operator_expected[at].bits = operator_expected[at].bits != 0U;
				}
				(void)snprintf(name, sizeof(name), "convert-%s-to-%s%s", kinds[from], kinds[to], vector ? "-vec4" : "");
				ran = operator_run(name, 16U, 16U);
				if (ran)
					operator_compare(name, 16U);
			}
		}
	}
}

/* The scalar and vector constructors: of parts, of one scalar, of a vector converted and of nothing. */
static void
operator_constructors(void)
{
	static const uint32_t input[4] = { 3U, 0xfffffff9U, 0x40200000U, 1U };
	static const uint32_t expected[24] = {
		/* vec2i(3, -7) */
		3U, 0xfffffff9U,
		/* vec4f(v.xy, 0.0, 1.0) with v = (2.5, 2.5) */
		0x40200000U, 0x40200000U, 0U, 0x3f800000U,
		/* vec3f(2.5) */
		0x40200000U, 0x40200000U, 0x40200000U,
		/* vec3f(vec3f(..)) is the same */
		0x40200000U, 0x40200000U, 0x40200000U,
		/* vec3<bool>(vec3i(3, -7, 0)) as u32 */
		1U, 1U, 0U,
		/* vec4f(f32(x), vec3f(1.0)) with x = 3 */
		0x40400000U, 0x3f800000U, 0x3f800000U, 0x3f800000U,
		/* vec2u(vec2f(-2.5, 7.9)) */
		0U, 7U,
		/* f32(), vec2i(), bool() */
		0U, 0U, 0U
	};
	uint32_t index;
	int ran;

	/* The inputs. */
	memcpy(operator_input, input, sizeof(input));

	/* Each constructor, its parts written one by one. */
	operator_begin("struct In { a: i32, b: i32, c: f32, d: u32 }\n"
		       "@group(0) @binding(0) var<storage> p: In;\n"
		       "@group(0) @binding(1) var<storage, read_write> r: array<u32>;");
	operator_append("let pair = vec2i(p.a, p.b);\n");
	operator_append("r[0] = u32(pair.x); r[1] = u32(pair.y);\n");
	operator_append("let v = vec2f(p.c, p.c);\n");
	operator_append("let w = vec4f(v.xy, 0.0, 1.0);\n");
	operator_append("r[2] = u32(w.x == 2.5) * 0x40200000u; r[3] = u32(w.y == 2.5) * 0x40200000u; r[4] = u32(w.z); r[5] = u32(w.w) * 0x3f800000u;\n");
	operator_append("let s = vec3f(p.c);\n");
	operator_append("r[6] = u32(s.x == 2.5) * 0x40200000u; r[7] = u32(s.y == 2.5) * 0x40200000u; r[8] = u32(s.z == 2.5) * 0x40200000u;\n");
	operator_append("let t = vec3f(s);\n");
	operator_append("r[9] = u32(t.x == 2.5) * 0x40200000u; r[10] = u32(t.y == 2.5) * 0x40200000u; r[11] = u32(t.z == 2.5) * 0x40200000u;\n");
	operator_append("let z = vec3<bool>(vec3i(p.a, p.b, i32(p.d) - 1));\n");
	operator_append("r[12] = u32(z.x); r[13] = u32(z.y); r[14] = u32(z.z);\n");
	operator_append("let q = vec4f(f32(p.a), vec3f(1.0));\n");
	operator_append("r[15] = u32(q.x == 3.0) * 0x40400000u; r[16] = u32(q.y) * 0x3f800000u; r[17] = u32(q.z) * 0x3f800000u; r[18] = u32(q.w) * 0x3f800000u;\n");
	operator_append("let m = vec2u(vec2f(-p.c, p.c * 3.16));\n");
	operator_append("r[19] = m.x; r[20] = m.y;\n");
	operator_append("r[21] = u32(f32()); r[22] = u32(vec2i().y); r[23] = u32(bool());\n");
	for (index = 0U; index < 24U; index++) {
		operator_expected[index].bits = expected[index];
		operator_expected[index].match = OPERATOR_EXACT;
	}
	ran = operator_run("constructors", 4U, 24U);
	if (ran)
		operator_compare("constructors", 24U);
}

/*
 * The operators of the matrices of C columns and R rows: sum and difference,
 * both scalar products, both vector products and the product with a matrix of
 * K columns.  The components are small integers, so every result is exact.
 */
static void
operator_matrix_shape(
	unsigned columns,
	unsigned rows,
	unsigned inner)
{
	static const char *const results[4] = { "sum", "difference", "scaled", "scaled_left" };
	float left[4][4];
	float second[4][4];
	float right[4][4];
	float column[4];
	float row[4];
	char name[64];
	float sum;
	float value;
	unsigned c;
	unsigned r;
	unsigned k;
	uint32_t at;
	int ran;

	/* The two matrices of the shape, the right factor and the vectors. */
	for (c = 0U; c < 4U; c++) {
		for (r = 0U; r < 4U; r++) {
			left[c][r] = (float)((int)(c * 4U + r) - 5);
			second[c][r] = (float)((int)(r * 3U + c) - 4);
			right[c][r] = (float)((int)(c + r * 2U) - 2);
		}
		column[c] = (float)((int)c * 2 - 1);
		row[c] = (float)(3 - (int)c);
	}

	/* The sum, the difference and the two scalar products, written scalar by scalar. */
	operator_input[0] = 1U;
	operator_matrix_begin(columns, rows, left, second);
	operator_append("let k = f32(i[0]) * 2.0;\n");
	operator_append("let sum = a + b;\nlet difference = a - b;\nlet scaled = a * k;\nlet scaled_left = k * a;\n");
	at = 0U;
	for (k = 0U; k < 4U; k++) {
		for (c = 0U; c < columns; c++) {
			for (r = 0U; r < rows; r++) {
				value = left[c][r] * 2.0f;
				if (k == 0U)
					value = left[c][r] + second[c][r];
				if (k == 1U)
					value = left[c][r] - second[c][r];
				operator_append("r[%u] = %s[%u][%u];\n", at, results[k], c, r);
				operator_expected[at].bits = operator_bits(value);
				operator_expected[at].match = OPERATOR_EXACT;
				at++;
			}
		}
	}
	(void)snprintf(name, sizeof(name), "matrix-%ux%u-each", columns, rows);
	ran = operator_run(name, 1U, at);
	if (ran)
		operator_compare(name, at);

	/* The matrix times a column, then a row times the matrix. */
	operator_matrix_begin(columns, rows, left, second);
	operator_append("let col = vec%uf(", columns);
	for (c = 0U; c < columns; c++)
		operator_append("%s%.1f + f32(i[0]) - 1.0", c == 0U ? "" : ",", (double)column[c]);
	operator_append(");\nlet row = vec%uf(", rows);
	for (r = 0U; r < rows; r++)
		operator_append("%s%.1f + f32(i[0]) - 1.0", r == 0U ? "" : ",", (double)row[r]);
	operator_append(");\nlet times = a * col;\nlet before = row * a;\n");
	at = 0U;
	for (r = 0U; r < rows; r++) {
		sum = 0.0f;
		for (c = 0U; c < columns; c++)
			sum += left[c][r] * column[c];
		operator_append("r[%u] = times[%u];\n", at, r);
		operator_expected[at].bits = operator_bits(sum);
		operator_expected[at].match = OPERATOR_EXACT;
		at++;
	}
	for (c = 0U; c < columns; c++) {
		sum = 0.0f;
		for (r = 0U; r < rows; r++)
			sum += row[r] * left[c][r];
		operator_append("r[%u] = before[%u];\n", at, c);
		operator_expected[at].bits = operator_bits(sum);
		operator_expected[at].match = OPERATOR_EXACT;
		at++;
	}
	(void)snprintf(name, sizeof(name), "matrix-%ux%u-vector", columns, rows);
	ran = operator_run(name, 1U, at);
	if (ran)
		operator_compare(name, at);

	/* a (C columns, R rows) times d (K columns, C rows) has K columns and R rows. */
	operator_matrix_begin(columns, rows, left, second);
	operator_matrix_constant("d", inner, columns, right);
	operator_append("let product = a * d;\n");
	at = 0U;
	for (k = 0U; k < inner; k++) {
		for (r = 0U; r < rows; r++) {
			sum = 0.0f;
			for (c = 0U; c < columns; c++)
				sum += left[c][r] * right[k][c];
			operator_append("r[%u] = product[%u][%u];\n", at, k, r);
			operator_expected[at].bits = operator_bits(sum);
			operator_expected[at].match = OPERATOR_EXACT;
			at++;
		}
	}
	(void)snprintf(name, sizeof(name), "matrix-%ux%u-by-%u", columns, rows, inner);
	ran = operator_run(name, 1U, at);
	if (ran)
		operator_compare(name, at);
}

/* Starts a module of the matrices a and b of C columns and R rows. */
static void
operator_matrix_begin(
	unsigned columns,
	unsigned rows,
	float left[4][4],
	float second[4][4])
{
	/* The buffers and the two matrices, each a let so that no operator on it is folded. */
	operator_length = 0U;
	operator_append("@group(0) @binding(0) var<storage> i: array<u32>;\n"
			"@group(0) @binding(1) var<storage, read_write> r: array<f32>;\n"
			"@compute @workgroup_size(1) fn main() {\n");
	operator_matrix_constant("a", columns, rows, left);
	operator_matrix_constant("b", columns, rows, second);
}

/* A let of a matrix of C columns and R rows with these components. */
static void
operator_matrix_constant(
	const char *name,
	unsigned columns,
	unsigned rows,
	float matrix[4][4])
{
	unsigned c;
	unsigned r;

	/* The components, column by column. */
	operator_append("let %s = mat%ux%uf(", name, columns, rows);
	for (c = 0U; c < columns; c++) {
		for (r = 0U; r < rows; r++)
			operator_append("%s%.1f", c + r == 0U ? "" : ",", (double)matrix[c][r]);
	}
	operator_append(");\n");
}

/* The nine shapes, each with a different number of columns of the right factor. */
static void
operator_matrices(void)
{
	unsigned columns;
	unsigned rows;

	/* Each shape. */
	for (columns = 2U; columns <= 4U; columns++) {
		for (rows = 2U; rows <= 4U; rows++)
			operator_matrix_shape(columns, rows, 2U + (columns + rows) % 3U);
	}
}

/* && and || of runtime bools, nested, on all their values; branching marks every one as doing something. */
static void
operator_shortcircuit(
	int branching)
{
	static const char *const name[2] = { "logic", "logic-branching" };
	unsigned value;
	unsigned bit;
	int a;
	int b;
	int c;
	int d;
	int truth;
	int ran;

	/* One statement for each of the sixteen values of four bools. */
	for (value = 0U; value < 16U; value++) {
		for (bit = 0U; bit < 4U; bit++)
			operator_input[value * 4U + bit] = (value >> bit) & 1U;
	}
	operator_begin("@group(0) @binding(0) var<storage> p: array<vec4u>;\n"
		       "@group(0) @binding(1) var<storage, read_write> r: array<u32>;");
	for (value = 0U; value < 16U; value++) {
		operator_append("{ let a = p[%u].x != 0u; let b = p[%u].y != 0u; let c = p[%u].z != 0u; let d = p[%u].w != 0u;\n",
				value, value, value, value);
		operator_append("r[%u] = u32((a && (b || (c && d))) || (!a && d)); r[%u] = u32((a || b) && (c || d) && (a != b));\n",
				value * 2U, value * 2U + 1U);
		operator_append("}\n");
		a = (value & 1U) != 0U;
		b = (value & 2U) != 0U;
		c = (value & 4U) != 0U;
		d = (value & 8U) != 0U;
		truth = (a && (b || (c && d))) || (!a && d);
		operator_expected[value * 2U].bits = (uint32_t)truth;
		operator_expected[value * 2U].match = OPERATOR_EXACT;
		truth = (a || b) && (c || d) && (a != b);
		operator_expected[value * 2U + 1U].bits = (uint32_t)truth;
		operator_expected[value * 2U + 1U].match = OPERATOR_EXACT;
	}
	operator_branching = branching;
	ran = operator_run(name[branching], 64U, 32U);
	operator_branching = 0;
	if (ran)
		operator_compare(name[branching], 32U);
}

/*
 * The marks of the right sides of && and ||: a function of the module, and what
 * it does.  The functions are not written yet, so the translation refuses the
 * source after marking it.
 */
static void
operator_effects(void)
{
	static const uint8_t expected[8] = {
		0U,
		WGSL_EFFECT_CALL,
		WGSL_EFFECT_CALL | WGSL_EFFECT_WRITE,
		WGSL_EFFECT_CALL | WGSL_EFFECT_BARRIER,
		WGSL_EFFECT_CALL | WGSL_EFFECT_SAMPLE,
		WGSL_EFFECT_CALL,
		WGSL_EFFECT_CALL,
		WGSL_EFFECT_CALL
	};
	char detail[64];
	unsigned index;
	int same;

	/* Eight right sides: nothing, then calls that write, wait, sample and only call, nested. */
	emit_refused("effects",
		"@group(0) @binding(0) var<storage, read_write> s: atomic<u32>;\n"
		"@group(0) @binding(1) var t: texture_2d<f32>;\n"
		"@group(0) @binding(2) var m: sampler;\n"
		"fn plain() -> bool { return true; }\n"
		"fn adds() -> bool { _ = atomicAdd(&s, 1u); return true; }\n"
		"fn waits() -> bool { workgroupBarrier(); return true; }\n"
		"fn samples() -> bool { _ = textureSampleLevel(t, m, vec2f(), 0.0); return true; }\n"
		"fn outer() -> bool { return waits(); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"let a = true;\n"
		"let x1 = a && a;\n"
		"let x2 = a && plain();\n"
		"let x3 = a && adds();\n"
		"let x4 = a && outer();\n"
		"let x5 = a && samples();\n"
		"let x6 = a || (a && (a || plain()));\n"
		"}\n",
		ENOTSUP, "a resource of the shader has no binding");
	same = operator_mark_count == 8U;
	for (index = 0U; same && index < 8U; index++) {
		if (operator_marks[index] != expected[index])
			same = 0;
	}
	(void)snprintf(detail, sizeof(detail), "%u marks, the first wrong at %u", operator_mark_count, index);
	emit_check("effects marks", same, detail);
}

/* What the earlier parts refused, translated now. */
static void
operator_translated(void)
{
	/* What the earlier parts refused. */
	(void)emit_only("convert-in-fragment",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return vec4f(f32(i32(p.x))); }\n", "fs");
	(void)emit_only("not-in-fragment",
		"@fragment fn fs(@builtin(front_facing) f: bool) -> @location(0) vec4f { let n = !f; return vec4f(); }\n", "fs");
	(void)emit_only("float-remainder-in-fragment",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return p % 2.0; }\n", "fs");
	(void)emit_only("division-in-fragment",
		"@fragment fn fs(@location(0) @interpolate(flat) i: i32) -> @location(0) vec4f { let h = i / 2; return vec4f(); }\n", "fs");
}
