/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's calls, variables and branches: the first value
 * of each variable, the compound assignments and ++ and --, the order of
 * evaluation, the early returns, the pointer and handle arguments, and the
 * bounds of what writing every call in its place may grow to.
 *
 * What is expected is worked out here from the WGSL specification, not from
 * the translation.
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The most characters of a source. */
#define CALL_SOURCE		(256U * 1024U)

/* The inputs the early returns are tried with, and the words each one writes. */
#define CALL_INPUTS		6U
#define CALL_EARLY_WORDS	6U

/* The most seconds a translation that grows past its bounds may take to give up. */
#define CALL_SECONDS		2.0

/* The links of the longest chain of calls tried. */
#define CALL_CHAIN		5000U

/* The source of a case, kept here to keep the stack small. */
static char call_text[CALL_SOURCE];
static size_t call_length;

/* The two buffers of every run: the input's words and the output's. */
static const char call_buffers[] =
	"@group(0) @binding(0) var<storage> i: array<u32>;\n"
	"@group(0) @binding(1) var<storage, read_write> o: array<u32>;\n";

static void call_begin(void);
static void call_append(const char *format, ...);
static void call_variables(void);
static void call_private(void);
static uint32_t call_unsigned_step(unsigned step, uint32_t x, const uint32_t *input);
static uint32_t call_signed_step(unsigned step, uint32_t x, const uint32_t *input);
static void call_compound_integers(const char *name, const char *declare, const char *target, int is_signed);
static void call_compound_shapes(void);
static void call_compound_once(void);
static void call_order(void);
static void call_early(void);
static void call_early_functions(void);
static void call_early_expected(uint32_t x, uint32_t *words);
static void call_early_entry(void);
static void call_pointers(void);
static void call_values(void);
static void call_translated(void);
static void call_limits(void);

/*
 * Tries the calls, the variables, the assignments and the branches.
 */
void
emit_call_cases(void)
{
	/* The variables' first values, in a function and in the module. */
	call_variables();
	call_private();

	/* The assignments: each operator on each kind of place, and the places evaluated once. */
	call_compound_integers("compound-function-u32", "var x = i[0];", "x", 0);
	call_compound_integers("compound-storage-u32", "o[40] = i[0];", "o[40]", 0);
	call_compound_integers("compound-component-u32", "var v = vec4u(1u, i[0], 3u, 4u);", "v.y", 0);
	call_compound_integers("compound-element-u32", "var v = array<u32, 3>(1u, 2u, 3u); v[i[4]] = i[0];", "v[i[4]]", 0);
	call_compound_integers("compound-function-i32", "var x = i32(i[5]);", "x", 1);
	call_compound_integers("compound-component-i32", "var v = vec2i(1i, i32(i[5]));", "v[i[4]]", 1);
	call_compound_shapes();
	call_compound_once();

	/* The order, the early returns, the pointers and the values that are passed. */
	call_order();
	call_early();
	call_early_entry();
	call_pointers();
	call_values();

	/* What the earlier parts refused, and what grows too far. */
	call_translated();
	call_limits();
}

/* Starts a source with the two buffers. */
static void
call_begin(void)
{
	/* The buffers come first. */
	call_length = 0U;
	call_append("%s", call_buffers);
}

/* Adds text to the source. */
static void
call_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(call_text + call_length, sizeof(call_text) - call_length, format, arguments);
	va_end(arguments);
	if (made < 0 || (size_t)made >= sizeof(call_text) - call_length) {
		emit_check("call source", 0, "too long");
		return;
	}
	call_length += (size_t)made;
}

/*
 * A variable without a value is zero each time its statement runs, so a
 * function called twice sees zero the second time, and one with a value has it,
 * constant or not.
 */
static void
call_variables(void)
{
	static const char *zero =
		"struct S { a: u32, b: vec2f }\n"
		"fn f(given: u32) -> u32 {\n"
		"  var x: u32; var y: i32; var z: f32; var b: bool; var v: vec3i; var m: mat2x2f; var a: array<u32, 3>; var s: S;\n"
		"  let seen = x + u32(y) + u32(z) + u32(b) + u32(v.x + v.y + v.z) + u32(m[0].x + m[1].y) + a[0] + a[2] + s.a + u32(s.b.y);\n"
		"  x = given; y = i32(given); z = f32(given); b = true; v = vec3i(i32(given)); m[0].x = f32(given); m[1].y = f32(given);\n"
		"  a[0] = given; a[2] = given; s.a = given; s.b.y = f32(given);\n"
		"  return seen;\n"
		"}\n"
		"@compute @workgroup_size(1) fn main() { o[0] = f(i[0]); o[1] = f(i[1]); o[2] = f(i[0]); }\n";
	static const char *given =
		"struct S { a: u32, b: vec2f }\n"
		"fn f(k: u32) -> u32 {\n"
		"  var x = 5u; var y: i32 = -3; var z: f32 = 1.5; var b = true; var v = vec2u(3u, 4u);\n"
		"  var a = array<u32, 3>(1u, 2u, 3u); var s = S(9u, vec2f(1.0, 2.0)); var m = mat2x2f(1.0, 2.0, 3.0, 4.0);\n"
		"  var r = k + 1u; var w = vec2u(k, 7u); var t = S(k * 2u, vec2f(f32(k), 0.5));\n"
		"  let sum = x + u32(y + 4i) + u32(z * 2.0) + u32(b) + v.x + v.y + a[0] + a[1] + a[2] + s.a + u32(s.b.y) + u32(m[1].y);\n"
		"  x = 100u; a[1] = 100u; s.a = 100u;\n"
		"  return sum + r * 1000u + w.x * 10000u + w.y * 100000u + t.a * 1000000u + u32(t.b.x);\n"
		"}\n"
		"@compute @workgroup_size(1) fn main() { o[0] = f(i[0]); o[1] = f(i[1]); o[2] = f(i[0]); }\n";
	static const uint32_t input[2] = { 3U, 4U };
	uint32_t expected[3];
	uint32_t index;
	uint32_t k;
	uint32_t sum;

	/* Nothing of the first call is left for the second. */
	memset(expected, 0, sizeof(expected));
	call_begin();
	call_append("%s", zero);
	emit_run("variables-zero", call_text, input, 2U, expected, 3U);

	/* Each value as written: 5 + 1 + 3 + 1 + 7 + 6 + 9 + 2 + 4 and the run-time parts. */
	for (index = 0U; index < 3U; index++) {
		k = input[index & 1U];
		sum = 5U + 1U + 3U + 1U + 3U + 4U + 1U + 2U + 3U + 9U + 2U + 4U;
		expected[index] = sum + (k + 1U) * 1000U + k * 10000U + 7U * 100000U + k * 2U * 1000000U + k;
	}
	call_begin();
	call_append("%s", given);
	emit_run("variables-value", call_text, input, 2U, expected, 3U);
}

/* Private variables start with their values or zero and keep what a function writes. */
static void
call_private(void)
{
	static const char *source =
		"var<private> p: u32;\n"
		"var<private> q: u32 = 7u;\n"
		"var<private> r = vec2u(1u, 2u);\n"
		"var<private> a: array<u32, 2>;\n"
		"var<private> m: mat2x2f = mat2x2f(1.0, 2.0, 3.0, 4.0);\n"
		"fn bump() { p += 1u; q++; a[1] += p; r.y += q; m[1].x += 1.0; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  o[0] = p; o[1] = q; o[2] = r.x + r.y; o[3] = a[0] + a[1];\n"
		"  bump(); bump();\n"
		"  o[4] = p; o[5] = q; o[6] = r.x + r.y; o[7] = a[1]; o[8] = u32(m[1].x);\n"
		"}\n";
	static const uint32_t input[1] = { 0U };
	static const uint32_t expected[9] = { 0U, 7U, 3U, 0U, 2U, 9U, 1U + 2U + 8U + 9U, 1U + 2U, 5U };

	/* Before the calls and after two of them. */
	call_begin();
	call_append("%s", source);
	emit_run("private", call_text, input, 1U, expected, 9U);
}

/* What the step-th compound assignment of the u32 sequence gives, by the specification. */
static uint32_t
call_unsigned_step(
	unsigned step,
	uint32_t x,
	const uint32_t *input)
{
	/* The order of the sequence the source writes. */
	switch (step) {
	case 0U:
		return x + 100U;
	case 1U:
		return x - 3U;
	case 2U:
		return x * input[1];
	case 3U:
		return x / 7U;
	case 4U:
		return x % 1000U;
	case 5U:
		return x & 0xffU;
	case 6U:
		return x | 0x100U;
	case 7U:
		return x ^ input[1];
	case 8U:
		return x << 4;
	case 9U:
		return x >> 2;
	case 10U:
		return x + 1U;
	case 11U:
		return x - 1U;
	case 12U:
		/* A division by zero gives the left side. */
		return x;
	case 13U:
		/* A remainder of zero gives zero. */
		return 0U;
	case 14U:
		return x + 5U;
	case 15U:
		/* A shift keeps the low five bits of its amount, 35 being 3. */
		return x << (input[3] & 31U);
	default:
		return x >> (input[3] & 31U);
	}
}

/* What the step-th compound assignment of the i32 sequence gives, by the specification. */
static uint32_t
call_signed_step(
	unsigned step,
	uint32_t x,
	const uint32_t *input)
{
	int32_t value;

	/* The order of the sequence the source writes; wrapping arithmetic is done on the bits. */
	value = (int32_t)x;
	switch (step) {
	case 0U:
		return x + 100U;
	case 1U:
		return x - 3U;
	case 2U:
		return x * input[1];
	case 3U:
		return (uint32_t)(value / 7);
	case 4U:
		return (uint32_t)(value % 1000);
	case 5U:
		return x & 0xffU;
	case 6U:
		return x | 0xffffff00U;
	case 7U:
		return x ^ input[1];
	case 8U:
		return x << 4;
	case 9U:
		/* The shift of an i32 keeps its sign. */
		return (uint32_t)(value >> 2);
	case 10U:
		return x + 1U;
	case 11U:
		return x - 1U;
	case 12U:
		return x;
	case 13U:
		return 0U;
	case 14U:
		/* The smallest i32 from here on. */
		return 0x80000000U;
	case 15U:
		/* The smallest i32 by -1 gives itself. */
		return x;
	default:
		/* And its remainder is zero. */
		return 0U;
	}
}

/*
 * Every compound operator and ++ and -- in turn on one place, the place's
 * value written after each.
 */
static void
call_compound_integers(
	const char *name,
	const char *declare,
	const char *target,
	int is_signed)
{
	static const uint32_t input[7] = { 1000003U, 7U, 0U, 35U, 1U, 0xfff0bdbdU, 0xffffffffU };
	static const char *unsigned_steps[17] = {
		"%s += 100u;", "%s -= 3u;", "%s *= i[1];", "%s /= 7u;", "%s %%= 1000u;", "%s &= 0xffu;", "%s |= 0x100u;",
		"%s ^= i[1];", "%s <<= 4u;", "%s >>= 2u;", "%s++;", "%s--;", "%s /= i[2];", "%s %%= i[2];", "%s += 5u;",
		"%s <<= i[3];", "%s >>= i[3];"
	};
	static const char *signed_steps[17] = {
		"%s += 100i;", "%s -= 3i;", "%s *= i32(i[1]);", "%s /= 7i;", "%s %%= 1000i;", "%s &= 255i;", "%s |= -256i;",
		"%s ^= i32(i[1]);", "%s <<= 4u;", "%s >>= 2u;", "%s++;", "%s--;", "%s /= i32(i[2]);",
		"%s %%= i32(i[2]);", "%s = -2147483647i - 1i;", "%s /= i32(i[6]);", "%s %%= i32(i[6]);"
	};
	uint32_t expected[17];
	uint32_t x;
	unsigned step;

	/* The place, then one assignment and one write of the result for each step. */
	call_begin();
	call_append("@compute @workgroup_size(1) fn main() {\n  %s\n", declare);
	for (step = 0U; step < 17U; step++) {
		call_append("  ");
		if (is_signed)
			call_append(signed_steps[step], target);
		else
			call_append(unsigned_steps[step], target);
		if (is_signed)
			call_append(" o[%u] = u32(%s);\n", step, target);
		else
			call_append(" o[%u] = %s;\n", step, target);
	}
	call_append("}\n");

	/* The same sequence worked out here. */
	x = input[0];
	if (is_signed)
		x = input[5];
	for (step = 0U; step < 17U; step++) {
		if (is_signed)
			x = call_signed_step(step, x, input);
		else
			x = call_unsigned_step(step, x, input);
		expected[step] = x;
	}
	emit_run(name, call_text, input, 7U, expected, 17U);
}

/* The compound operators on f32, bool, vectors and matrices. */
static void
call_compound_shapes(void)
{
	static const char *scalars =
		"@compute @workgroup_size(1) fn main() {\n"
		"  var y = 10.0 * f32(i[0]); y += 2.5; y -= 1.0; y *= 3.0; y /= 2.0; o[0] = u32(y * 4.0); y %= 4.0; o[1] = u32(y * 4.0);\n"
		"  var b = i[0] == 1u; b &= i[0] == 2u; o[2] = u32(b); b |= i[0] == 1u; o[3] = u32(b);\n"
		"  var v = vec4u(i[1], i[2], 3u, 4u); v += vec4u(1u, 2u, 3u, 4u); v *= 3u; v /= vec4u(2u, i[3], 3u, 1u);\n"
		"  o[4] = v.x; o[5] = v.y; o[6] = v.z; o[7] = v.w;\n"
		"  v %= 10u; v <<= vec4u(1u, 2u, 3u, i[0] * 33u); v >>= vec4u(1u); v ^= vec4u(5u);\n"
		"  o[8] = v.x; o[9] = v.y; o[10] = v.z; o[11] = v.w;\n"
		"  var s = vec2f(1.0, 2.0); s += 3.0; s *= s; s -= vec2f(1.0); o[12] = u32(s.x); o[13] = u32(s.y);\n"
		"  o[14] = 7u; o[14] *= 3u; o[14] -= 1u;\n"
		"}\n";
	static const char *matrices =
		"@compute @workgroup_size(1) fn main() {\n"
		"  var m = mat2x2f(1.0, 2.0, 3.0, 4.0); m[0].x = f32(i[0]); let n = mat2x2f(5.0, 6.0, 7.0, 8.0);\n"
		"  m += n; o[0] = u32(m[0].x); o[1] = u32(m[0].y); o[2] = u32(m[1].x); o[3] = u32(m[1].y);\n"
		"  m -= n; m *= 2.0; m *= n;\n"
		"  o[4] = u32(m[0].x); o[5] = u32(m[0].y); o[6] = u32(m[1].x); o[7] = u32(m[1].y);\n"
		"  var v = vec2f(1.0, 1.0); v *= m; o[8] = u32(v.x); o[9] = u32(v.y);\n"
		"  var w = m; w += w; o[10] = u32(w[1].y);\n"
		"}\n";
	static const uint32_t scalar_input[4] = { 1U, 10U, 20U, 0U };
	static const uint32_t matrix_input[1] = { 1U };
	uint32_t expected[15];
	uint32_t v[4];
	uint32_t index;

	/* f32 and bool: 10+2.5-1, times 3, halved, and its remainder by 4, each written times 4. */
	expected[0] = 69U;
	expected[1] = 5U;
	expected[2] = 0U;
	expected[3] = 1U;

	/* The vector: added, tripled, divided (a zero divisor leaves the component). */
	v[0] = (10U + 1U) * 3U / 2U;
	v[1] = (20U + 2U) * 3U;
	v[2] = (3U + 3U) * 3U / 3U;
	v[3] = (4U + 4U) * 3U / 1U;
	for (index = 0U; index < 4U; index++)
		expected[4U + index] = v[index];

	/* Then its remainder by 10, the shifts (33 is 1) and the xor. */
	v[0] = (((v[0] % 10U) << 1) >> 1) ^ 5U;
	v[1] = (((v[1] % 10U) << 2) >> 1) ^ 5U;
	v[2] = (((v[2] % 10U) << 3) >> 1) ^ 5U;
	v[3] = (((v[3] % 10U) << 1) >> 1) ^ 5U;
	for (index = 0U; index < 4U; index++)
		expected[8U + index] = v[index];

	/* (1,2)+3 squared less 1, and the storage element. */
	expected[12] = 15U;
	expected[13] = 24U;
	expected[14] = 20U;
	call_begin();
	call_append("%s", scalars);
	emit_run("compound-shapes", call_text, scalar_input, 4U, expected, 15U);

	/* Matrices by columns: m+n, then 2m*n, then (1,1) times that. */
	expected[0] = 6U;
	expected[1] = 8U;
	expected[2] = 10U;
	expected[3] = 12U;
	expected[4] = 46U;
	expected[5] = 68U;
	expected[6] = 62U;
	expected[7] = 92U;
	expected[8] = 114U;
	expected[9] = 154U;
	expected[10] = 184U;
	call_begin();
	call_append("%s", matrices);
	emit_run("compound-matrices", call_text, matrix_input, 1U, expected, 11U);
}

/* The index of the left side of a compound assignment is evaluated once, and the place is read before the right side. */
static void
call_compound_once(void)
{
	static const char *once =
		"var<private> calls: u32;\n"
		"fn idx(k: u32) -> u32 { calls++; return k; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var a: array<u32, 4>; var v: vec4u;\n"
		"  a[idx(1u)] += 5u; a[idx(2u)]++; v[idx(3u)] += 7u; v[idx(0u)]--; o[idx(10u)] += 2u; o[idx(11u)]++;\n"
		"  o[0] = calls; o[1] = a[0] + a[1] * 10u + a[2] * 100u + a[3] * 1000u; o[2] = v.x; o[3] = v.w;\n"
		"}\n";
	static const char *before =
		"var<private> g = 10u;\n"
		"fn h() -> u32 { g = 100u; return 1u; }\n"
		"fn m(p: ptr<function, u32>) -> u32 { *p = 50u; return 2u; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  g += h(); o[0] = g;\n"
		"  var x = 5u; x *= m(&x); o[1] = x;\n"
		"}\n";
	static const uint32_t input[1] = { 0U };
	static const uint32_t expected_once[12] = { 6U, 150U, 0xffffffffU, 7U, 0U, 0U, 0U, 0U, 0U, 0U, 2U, 1U };
	static const uint32_t expected_before[2] = { 11U, 10U };

	/* Six calls for six places. */
	call_begin();
	call_append("%s", once);
	emit_run("compound-once", call_text, input, 1U, expected_once, 12U);

	/* The old value of the place takes part, whatever the right side writes. */
	call_begin();
	call_append("%s", before);
	emit_run("compound-read-first", call_text, input, 1U, expected_before, 2U);
}

/*
 * The arguments, the two sides of an operator, the two sides of an assignment
 * and the parts of a constructor are evaluated from the left; an argument's
 * value and a pointer's indexes are those at the call.
 */
static void
call_order(void)
{
	static const char *source =
		"var<private> log: u32;\n"
		"var<private> p: u32 = 5u;\n"
		"var<private> j: u32 = 1u;\n"
		"fn t(n: u32) -> u32 { log = log * 10u + n; return n; }\n"
		"fn three(a: u32, b: u32, c: u32) -> u32 { return a * 100u + b * 10u + c; }\n"
		"fn takes(v: u32) -> u32 { p = 100u; return v + p; }\n"
		"fn writes(q: ptr<function, u32>) { j = 2u; *q = 9u; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  o[0] = three(t(1u), t(2u), t(3u)); o[1] = log; log = 0u;\n"
		"  o[2] = t(4u) - t(2u); o[3] = log; log = 0u;\n"
		"  var a: array<u32, 4>; a[t(1u)] = t(2u); o[4] = log; log = 0u;\n"
		"  a[t(3u)] += t(2u); o[5] = log; log = 0u;\n"
		"  o[t(8u)] = t(6u); o[9] = log; log = 0u;\n"
		"  let v = vec3u(t(1u), t(2u), t(3u)); o[10] = log; log = 0u;\n"
		"  o[11] = three(t(1u), three(t(2u), t(3u), t(4u)), t(5u)); o[12] = log; log = 0u;\n"
		"  let b = false && t(7u) == 7u; let c = true || t(7u) == 7u; let d = true && t(8u) == 8u; let e = false || t(9u) == 9u;\n"
		"  o[13] = log; o[14] = u32(b) + u32(c) * 10u + u32(d) * 100u + u32(e) * 1000u; log = 0u;\n"
		"  o[15] = takes(p); o[16] = p;\n"
		"  var w: array<u32, 4>; writes(&w[j]); o[17] = w[1] * 10u + w[2];\n"
		"}\n";
	static const uint32_t input[1] = { 0U };
	static const uint32_t expected[18] = {
		123U, 123U, 2U, 42U, 12U, 32U, 0U, 0U, 6U, 86U, 123U, 100U + 2340U + 5U, 12345U, 89U, 1110U, 105U, 100U, 90U
	};

	/* The log of the order in which the calls ran. */
	call_begin();
	call_append("%s", source);
	emit_run("order", call_text, input, 1U, expected, 18U);
}

/* The functions of the early returns, and the one main runs for one input. */
static void
call_early_functions(void)
{
	unsigned k;

	/* A return in an if, in the middle of an else-if chain, in nested ifs, and in both arms. */
	call_append("fn f1(x: u32) -> u32 { if x == 1u { return 10u; } return 20u; }\n");
	call_append("fn f2(x: u32) -> u32 { var r = 0u; if x == 0u { r = 1u; } else if x == 1u { return 30u; } else if x == 2u { r = 2u; } else { r = 3u; } return r + 100u; }\n");
	call_append("fn f3(x: u32) -> u32 { if x > 0u { if x > 1u { if x > 2u { return 3u; } return 2u; } return 1u; } return 0u; }\n");
	call_append("fn f4(x: u32) -> u32 {");
	for (k = 0U; k < 40U; k++)
		call_append(" if x == %uu { return %uu; }", k, 1000U + k);
	call_append(" return 5u; }\n");
	call_append("fn f5(x: u32) -> u32 { if x > 2u { return 7u; } else { return 8u; } }\n");

	/* A structure, a block, a void function, a condition known early and returns of calls in returns. */
	call_append("struct R { a: u32, b: u32 }\n");
	call_append("fn f6(x: u32) -> R { if x == 2u { return R(1u, 2u); } return R(x, x + 1u); }\n");
	call_append("fn f7(x: u32) -> u32 { var r = x; { if x == 3u { return 77u; } r += 1u; } r *= 2u; return r; }\n");
	call_append("var<private> seen: u32;\n");
	call_append("fn f8(x: u32) { if x == 0u { return; } seen += x; }\n");
	call_append("fn f9(x: u32) -> u32 { if true { return x + 9u; } return 0u; }\n");
	call_append("fn f10(x: u32) -> u32 { let y = f1(f3(x)) + f3(f5(x)); if y > 100u { return 0u; } return y; }\n");
	call_append("fn h(x: u32) -> u32 { if x > 1u { return f3(x) + 1u; } return f10(x); }\n");
}

/* What each early-return function gives for an input, by the source's text read as C. */
static void
call_early_expected(
	uint32_t x,
	uint32_t *words)
{
	uint32_t f1_of_f3;
	uint32_t f3_of_x;
	uint32_t f5_of_x;
	uint32_t f10;

	/* f1, f2 and f3. */
	words[0] = 20U;
	if (x == 1U)
		words[0] = 10U;
	words[1] = 103U;
	if (x == 0U)
		words[1] = 101U;
	if (x == 1U)
		words[1] = 30U;
	if (x == 2U)
		words[1] = 102U;
	f3_of_x = x;
	if (x > 3U)
		f3_of_x = 3U;
	words[2] = f3_of_x;

	/* f4, the fortieth of its ifs included, and f5. */
	words[3] = 5U;
	if (x < 40U)
		words[3] = 1000U + x;
	f5_of_x = 8U;
	if (x > 2U)
		f5_of_x = 7U;
	words[4] = f5_of_x;

	/* f10 of the nested calls. */
	f1_of_f3 = 20U;
	if (f3_of_x == 1U)
		f1_of_f3 = 10U;
	f10 = f1_of_f3 + 3U;
	words[5] = f10;
}

/* The early returns, each tried with every input, one module for each few functions. */
static void
call_early(void)
{
	static const uint32_t input[CALL_INPUTS] = { 0U, 1U, 2U, 3U, 4U, 41U };
	uint32_t expected[CALL_INPUTS * CALL_EARLY_WORDS];
	uint32_t words[CALL_EARLY_WORDS];
	uint32_t index;
	uint32_t x;
	uint32_t part;

	/* f1, f2, f3 and f5, then f4, then f10 and h; main calls them for each input. */
	call_begin();
	call_early_functions();
	call_append("@compute @workgroup_size(1) fn main() {\n");
	for (index = 0U; index < CALL_INPUTS; index++) {
		call_append("  o[%u] = f1(i[%u]); o[%u] = f2(i[%u]); o[%u] = f3(i[%u]); o[%u] = f5(i[%u]);\n",
			    index * 4U, index, index * 4U + 1U, index, index * 4U + 2U, index, index * 4U + 3U, index);
	}
	call_append("}\n");
	for (index = 0U; index < CALL_INPUTS; index++) {
		call_early_expected(input[index], words);
		expected[index * 4U] = words[0];
		expected[index * 4U + 1U] = words[1];
		expected[index * 4U + 2U] = words[2];
		expected[index * 4U + 3U] = words[4];
	}
	emit_run("early-ifs", call_text, input, CALL_INPUTS, expected, CALL_INPUTS * 4U);

	/* Forty ifs that each leave. */
	for (part = 0U; part < 2U; part++) {
		call_begin();
		call_early_functions();
		call_append("@compute @workgroup_size(1) fn main() {\n");
		for (index = 0U; index < 3U; index++)
			call_append("  o[%u] = f4(i[%u]);\n", index, part * 3U + index);
		call_append("}\n");
		for (index = 0U; index < 3U; index++) {
			call_early_expected(input[part * 3U + index], words);
			expected[index] = words[3];
		}
		emit_run("early-forty", call_text, input, CALL_INPUTS, expected, 3U);
	}

	/* A structure result, a block, a void function, a constant condition and nested calls. */
	call_begin();
	call_early_functions();
	call_append("@compute @workgroup_size(1) fn main() {\n");
	for (index = 0U; index < CALL_INPUTS; index++) {
		call_append("  { let r = f6(i[%u]); o[%u] = r.a; o[%u] = r.b; }\n", index, index * 4U, index * 4U + 1U);
		call_append("  o[%u] = f7(i[%u]); f8(i[%u]); o[%u] = f9(i[%u]) + seen * 1000u;\n",
			    index * 4U + 2U, index, index, index * 4U + 3U, index);
	}
	call_append("}\n");
	x = 0U;
	for (index = 0U; index < CALL_INPUTS; index++) {
		expected[index * 4U] = input[index];
		expected[index * 4U + 1U] = input[index] + 1U;
		if (input[index] == 2U) {
			expected[index * 4U] = 1U;
			expected[index * 4U + 1U] = 2U;
		}
		expected[index * 4U + 2U] = (input[index] + 1U) * 2U;
		if (input[index] == 3U)
			expected[index * 4U + 2U] = 77U;
		x += input[index];
		expected[index * 4U + 3U] = input[index] + 9U + x * 1000U;
	}
	emit_run("early-shapes", call_text, input, CALL_INPUTS, expected, CALL_INPUTS * 4U);

	/* f10 and h, frames inside frames. */
	call_begin();
	call_early_functions();
	call_append("@compute @workgroup_size(1) fn main() {\n");
	for (index = 0U; index < 3U; index++)
		call_append("  o[%u] = f10(i[%u]); o[%u] = h(i[%u]);\n", index * 2U, index, index * 2U + 1U, index);
	call_append("}\n");
	for (index = 0U; index < 3U; index++) {
		call_early_expected(input[index], words);
		expected[index * 2U] = words[5];
		expected[index * 2U + 1U] = words[5];
		if (input[index] > 1U)
			expected[index * 2U + 1U] = words[2] + 1U;
	}
	emit_run("early-nested", call_text, input, CALL_INPUTS, expected, 6U);
}

/* An entry point that returns early, and a fragment shader that does. */
static void
call_early_entry(void)
{
	static const char *source =
		"@compute @workgroup_size(1) fn main() {\n"
		"  o[1] = 1u;\n"
		"  if i[0] == 1u { o[0] = 2u; return; }\n"
		"  o[0] = 3u;\n"
		"}\n";
	static const uint32_t one[1] = { 1U };
	static const uint32_t zero[1] = { 0U };
	static const uint32_t expected_one[2] = { 2U, 1U };
	static const uint32_t expected_zero[2] = { 3U, 1U };

	/* Both ways out of main. */
	call_begin();
	call_append("%s", source);
	emit_run("entry-return", call_text, one, 1U, expected_one, 2U);
	emit_run("entry-go-on", call_text, zero, 1U, expected_zero, 2U);

	/* A fragment shader that returns early with its colour. */
	(void)emit_only("fragment-early",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { if p.x > 0.0 { return p; } else if p.y > 0.0 { return p.yxzw; } return vec4f(); }\n",
		"fs");
}

/*
 * A pointer argument points at the same piece in each address space, through a
 * second function too, and whole arrays and structures are copies.
 */
static void
call_pointers(void)
{
	static const char *source =
		"struct Pair { x: u32, y: u32 }\n"
		"var<private> pp: array<Pair, 2>;\n"
		"fn inc(p: ptr<function, u32>) { *p += 1u; }\n"
		"fn incp(p: ptr<private, u32>) { *p += 1u; }\n"
		"fn incs(p: ptr<storage, u32, read_write>) { *p += 1u; }\n"
		"fn rd(p: ptr<storage, array<u32>, read>, k: u32) -> u32 { return (*p)[k]; }\n"
		"fn swap(p: ptr<function, u32>, q: ptr<function, u32>) { let t = *p; *p = *q; *q = t; }\n"
		"fn twice(p: ptr<function, u32>) { inc(p); inc(p); }\n"
		"fn member(s: ptr<function, Pair>) { (*s).y = (*s).x + 1u; s.x = 7u; inc(&(*s).y); }\n"
		"var<private> calls: u32;\n"
		"fn idx(k: u32) -> u32 { calls++; return k; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var a: array<u32, 3>; var b: Pair;\n"
		"  inc(&a[i[0]]); inc(&a[idx(1u)]); o[0] = a[0] + a[1] * 10u + calls * 100u;\n"
		"  b.x = 4u; swap(&a[1], &b.x); o[1] = a[1] + b.x * 10u;\n"
		"  twice(&b.y); o[2] = b.y;\n"
		"  incp(&pp[1].y); incp(&pp[i[0]].x); o[3] = pp[1].y + pp[0].x * 10u + pp[1].x * 100u;\n"
		"  o[4] = 8u; incs(&o[4]);\n"
		"  o[5] = rd(&i, 2u);\n"
		"  member(&b); o[6] = b.x * 100u + b.y;\n"
		"  let q = &a[2]; twice(q); o[7] = a[2];\n"
		"}\n";
	static const uint32_t input[3] = { 1U, 2U, 33U };
	static const uint32_t expected[8] = { 120U, 24U, 2U, 101U, 9U, 33U, 704U, 2U };

	/* Each pointer changes what it points at, and nothing else. */
	call_begin();
	call_append("%s", source);
	emit_run("pointers", call_text, input, 3U, expected, 8U);

	/* A uniform pointer, and a texture and a sampler passed through two functions. */
	(void)emit_only("pointer-uniform",
		"struct U { v: vec4f }\n"
		"@group(0) @binding(0) var<uniform> u: U;\n"
		"fn r(p: ptr<uniform, U>) -> vec4f { return (*p).v; }\n"
		"@fragment fn fs() -> @location(0) vec4f { return r(&u); }\n",
		"fs");
	(void)emit_only("handles",
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"fn use1(a: texture_2d<f32>, b: sampler) -> f32 { return 1.0; }\n"
		"fn use2(a: texture_2d<f32>, b: sampler) -> f32 { return use1(a, b) + 1.0; }\n"
		"@fragment fn fs() -> @location(0) vec4f { return vec4f(use2(t, s)); }\n",
		"fs");
}

/* Arrays, structures and matrices are values: a copy does not change with its source, and functions take and give them. */
static void
call_values(void)
{
	static const char *source =
		"struct S { a: u32, b: vec2u }\n"
		"fn sum(v: array<u32, 3>) -> u32 { return v[0] + v[1] * 10u + v[i[0]] * 100u; }\n"
		"fn make(x: u32) -> array<u32, 3> { var r: array<u32, 3>; r[0] = x; r[1] = x + 1u; r[2] = x + 2u; return r; }\n"
		"fn pick(s: S) -> u32 { return s.a + s.b.y * 10u; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var a = make(3u); var b: array<u32, 3>; b = a; a[0] = 99u;\n"
		"  o[0] = b[0]; o[1] = sum(b); o[2] = sum(make(5u));\n"
		"  var s = S(1u, vec2u(2u, 3u)); var c: S; c = s; s.a = 50u; o[3] = pick(c); o[4] = pick(s);\n"
		"  var m = mat2x2f(1.0, 2.0, 3.0, 4.0); let n = m; m[0].x = 9.0; o[5] = u32(n[0].x + m[0].x);\n"
		"  var p = make(1u); var q = p; q[i[0]] = 0u; o[6] = sum(p) + sum(q) * 1000u;\n"
		"}\n";
	static const uint32_t input[1] = { 2U };
	static const uint32_t expected[7] = { 3U, 3U + 40U + 500U, 5U + 60U + 700U, 1U + 30U, 50U + 30U, 10U, 321U + 21U * 1000U };

	/* Each copy keeps its own words. */
	call_begin();
	call_append("%s", source);
	emit_run("values", call_text, input, 1U, expected, 7U);
}

/* What the earlier parts refused, translated now. */
static void
call_translated(void)
{
	/* A variable, an early return and a call. */
	(void)emit_only("variable-in-fragment",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { var v = p; return v; }\n", "fs");
	(void)emit_only("return-in-fragment",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { if p.x > 0.0 { return p; } return p; }\n", "fs");
	(void)emit_only("call-in-fragment",
		"fn f(a: f32) -> f32 { return a; }\n@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return vec4f(f(p.x)); }\n", "fs");
	(void)emit_only("call-in-vertex",
		"fn scale(v: vec4f, k: f32) -> vec4f { var r = v; r *= k; return r; }\n"
		"@vertex fn vs(@location(0) p: vec4f) -> @builtin(position) vec4f { if p.w == 0.0 { return p; } return scale(p, 2.0); }\n",
		"vs");
}

/*
 * A module that would grow past its bounds is given up soon, and one that
 * stays within them is right.
 */
static void
call_limits(void)
{
	static const uint32_t input[1] = { 0U };
	static const uint32_t expected[1] = { 64U };
	uint32_t k;
	double seconds;
	char detail[64];

	/* Empty functions that call the one before twice: the steps double and no word is written. */
	call_begin();
	call_append("fn f0() {}\n");
	for (k = 1U; k <= 40U; k++)
		call_append("fn f%u() { f%u(); f%u(); }\n", k, k - 1U, k - 1U);
	call_append("@compute @workgroup_size(1) fn main() { f40(); }\n");
	emit_refused("explode-steps", call_text, ENOTSUP, WGSL_EMIT_LARGE);
	seconds = emit_seconds();
	(void)snprintf(detail, sizeof(detail), "%.2f seconds", seconds);
	emit_check("explode-steps time", seconds < CALL_SECONDS, detail);

	/* A chain of calls deeper than the bound of depth. */
	call_begin();
	call_append("fn f0() {}\n");
	for (k = 1U; k < CALL_CHAIN; k++)
		call_append("fn f%u() { f%u(); }\n", k, k - 1U);
	call_append("@compute @workgroup_size(1) fn main() { f%u(); }\n", CALL_CHAIN - 1U);
	emit_refused("explode-depth", call_text, ENOTSUP, WGSL_EMIT_LARGE);
	seconds = emit_seconds();
	(void)snprintf(detail, sizeof(detail), "%.2f seconds", seconds);
	emit_check("explode-depth time", seconds < CALL_SECONDS, detail);

	/* Words that double. */
	call_begin();
	call_append("var<private> n: u32;\nfn f0() { n += 1u; }\n");
	for (k = 1U; k <= 30U; k++)
		call_append("fn f%u() { f%u(); f%u(); }\n", k, k - 1U, k - 1U);
	call_append("@compute @workgroup_size(1) fn main() { f30(); o[0] = n; }\n");
	emit_refused("explode-words", call_text, ENOTSUP, WGSL_EMIT_LARGE);
	seconds = emit_seconds();
	(void)snprintf(detail, sizeof(detail), "%.2f seconds", seconds);
	emit_check("explode-words time", seconds < CALL_SECONDS, detail);

	/* Six doublings stay within them. */
	call_begin();
	call_append("var<private> n: u32;\nfn f0() { n += 1u; }\n");
	for (k = 1U; k <= 6U; k++)
		call_append("fn f%u() { f%u(); f%u(); }\n", k, k - 1U, k - 1U);
	call_append("@compute @workgroup_size(1) fn main() { f6(); o[0] = n; }\n");
	emit_run("explode-small", call_text, input, 1U, expected, 1U);
}
