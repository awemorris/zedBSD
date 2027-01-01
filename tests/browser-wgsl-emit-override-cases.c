/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of overrides in the translation's host test
 * (tests/browser-wgsl-emit-host-test.sh).  The expected words are worked out
 * from the language by hand.  Where an override takes the place of a constant
 * in an expression, the constant form in the same shader, which the check
 * computes, is the value expected, and the constant form's text is the text
 * expected of a refusal.
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/check.h"
#include "wgsl/parse.h"
#include "wgsl/tree.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest source a case builds. */
#define OVERRIDE_SOURCE		16384U

/* The expressions compared in one shader. */
#define OVERRIDE_BATCH		20U

/* How many threads translate one module at once, and how many times each. */
#define OVERRIDE_THREADS	8U
#define OVERRIDE_ROUNDS		20U

/* An expression with '@' where the constant or the override goes. */
struct override_row {
	const char *type;	/* of the leaf */
	const char *value;	/* of the leaf */
	const char *expression;
	const char *result;	/* f i u b, f2..f4, i2..i4, u2..u4, b2..b4, m22 m23 m32 */
};

/* A statement with '@' that is refused; its constant form says why. */
struct override_error {
	const char *type;
	const char *value;
	const char *body;
};

/* One thread's translations. */
struct override_thread {
	const struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	uint32_t override;
	uint32_t binding_node;
	double value;
	uint32_t *words;
	size_t count;
	unsigned wrong;
};

static const struct override_row override_rows[] = {
	{ "i32", "7", "@ + 3", "i" }, { "i32", "7", "@ - 10", "i" }, { "i32", "7", "@ * @", "i" },
	{ "i32", "7", "@ / 2", "i" }, { "i32", "7", "@ % 3", "i" }, { "i32", "7", "100 / @", "i" },
	{ "i32", "7", "100 % @", "i" }, { "i32", "7", "@ & 5", "i" }, { "i32", "7", "@ | 8", "i" },
	{ "i32", "7", "@ ^ 15", "i" }, { "i32", "7", "@ << 2u", "i" }, { "i32", "7", "@ >> 1u", "i" },
	{ "i32", "7", "1 << u32(@)", "i" }, { "i32", "7", "-@", "i" }, { "i32", "7", "~@", "i" },
	{ "i32", "7", "@ == 7", "b" }, { "i32", "7", "@ != 7", "b" }, { "i32", "7", "@ < 8", "b" },
	{ "i32", "7", "@ <= 6", "b" }, { "i32", "7", "@ > 6", "b" }, { "i32", "7", "@ >= 8", "b" },
	{ "i32", "7", "f32(@)", "f" }, { "i32", "7", "u32(@)", "u" }, { "i32", "7", "bool(@)", "b" },
	{ "i32", "7", "bitcast<u32>(-@)", "u" }, { "i32", "7", "bitcast<f32>(@)", "f" }, { "i32", "7", "abs(-@)", "i" },
	{ "i32", "7", "clamp(@, 0, 5)", "i" }, { "i32", "7", "min(@, 3)", "i" }, { "i32", "7", "max(@, 10)", "i" },
	{ "i32", "7", "sign(-@)", "i" }, { "i32", "7", "countLeadingZeros(@)", "i" }, { "i32", "7", "countOneBits(@)", "i" },
	{ "i32", "7", "countTrailingZeros(@ + 1)", "i" }, { "i32", "7", "firstLeadingBit(-@)", "i" },
	{ "i32", "7", "firstTrailingBit(@ + 1)", "i" }, { "i32", "7", "reverseBits(@)", "i" },
	{ "i32", "7", "extractBits(@, 1u, 3u)", "i" }, { "i32", "7", "insertBits(@, 5, 4u, 4u)", "i" },
	{ "i32", "7", "dot(vec3i(@), vec3i(1, 2, 3))", "i" }, { "i32", "7", "select(@, 9, true)", "i" },
	{ "i32", "7", "vec3i(@, vec2i(1, 2))", "i3" }, { "i32", "7", "vec3f(vec3i(@))", "f3" },
	{ "i32", "7", "-vec2i(@, 3)", "i2" }, { "i32", "7", "~vec3i(@)", "i3" },
	{ "i32", "7", "vec3i(10, 20, 30) / vec3i(@)", "i3" }, { "i32", "7", "vec3i(10, 20, 30) % @", "i3" },
	{ "i32", "7", "vec4i(@) == vec4i(7, 1, 7, 2)", "b4" }, { "i32", "7", "ldexp(1.5, @)", "f" },
	{ "i32", "7", "vec3f(1.0, 2.0, 3.0)[@ - 5]", "f" }, { "i32", "7", "array<i32, 3>(10, 20, 30)[@ - 6]", "i" },
	{ "i32", "7", "array(1.0, 2.0)[@ - 6]", "f" }, { "i32", "7", "mat2x2f(1.0, 2.0, 3.0, 4.0)[@ - 6]", "f2" },
	{ "i32", "7", "S(1.0, vec2i(@), 3u).b", "i2" }, { "i32", "7", "pack4xI8(vec4i(@, -@, 2, 3))", "u" },
	{ "i32", "7", "pack4xI8Clamp(vec4i(@ * 100, -@ * 100, 2, 3))", "u" },
	{ "u32", "13", "@ + 3u", "u" }, { "u32", "13", "@ - 10u", "u" }, { "u32", "13", "@ * @", "u" },
	{ "u32", "13", "@ / 2u", "u" }, { "u32", "13", "@ % 3u", "u" }, { "u32", "13", "100u / @", "u" },
	{ "u32", "13", "@ & 5u", "u" }, { "u32", "13", "@ | 8u", "u" }, { "u32", "13", "@ ^ 15u", "u" },
	{ "u32", "13", "@ << 2u", "u" }, { "u32", "13", "@ >> 1u", "u" }, { "u32", "13", "1u << @", "u" },
	{ "u32", "13", "~@", "u" }, { "u32", "13", "@ == 13u", "b" }, { "u32", "13", "@ != 7u", "b" },
	{ "u32", "13", "@ < 8u", "b" }, { "u32", "13", "@ <= 13u", "b" }, { "u32", "13", "@ > 6u", "b" },
	{ "u32", "13", "@ >= 14u", "b" }, { "u32", "13", "f32(@)", "f" }, { "u32", "13", "i32(@)", "i" },
	{ "u32", "13", "bool(@)", "b" }, { "u32", "13", "bitcast<i32>(@)", "i" }, { "u32", "13", "bitcast<f32>(@)", "f" },
	{ "u32", "13", "clamp(@, 0u, 5u)", "u" }, { "u32", "13", "min(@, 3u)", "u" }, { "u32", "13", "max(@, 100u)", "u" },
	{ "u32", "13", "countLeadingZeros(@)", "u" }, { "u32", "13", "countOneBits(@)", "u" },
	{ "u32", "13", "firstLeadingBit(@)", "u" }, { "u32", "13", "firstTrailingBit(@)", "u" },
	{ "u32", "13", "reverseBits(@)", "u" }, { "u32", "13", "extractBits(@, 0u, 2u)", "u" },
	{ "u32", "13", "insertBits(0u, @, 4u, 4u)", "u" }, { "u32", "13", "dot4U8Packed(@, 0x01020304u)", "u" },
	{ "u32", "13", "dot4I8Packed(@, @)", "i" }, { "u32", "13", "array<i32, 3>(10, 20, 30)[@ - 12u]", "i" },
	{ "u32", "13", "unpack4x8unorm(@)", "f4" }, { "u32", "13", "unpack4x8snorm(@ * 1234567u)", "f4" },
	{ "u32", "13", "unpack4xI8(@ * 1234567u)", "i4" }, { "u32", "13", "unpack4xU8(@ * 1234567u)", "u4" },
	{ "u32", "13", "unpack2x16unorm(@ * 1234567u)", "f2" }, { "u32", "13", "unpack2x16snorm(@ * 1234567u)", "f2" },
	{ "u32", "13", "unpack2x16float(@)", "f2" }, { "u32", "13", "pack4xU8(vec4u(@, 2u, 300u, 4u))", "u" },
	{ "u32", "13", "pack4xU8Clamp(vec4u(@, 2u, 300u, 4u))", "u" }, { "u32", "13", "vec2u(@, 2u) << vec2u(1u)", "u2" },
	{ "u32", "13", "S(1.0, vec2i(1, 2), @).c", "u" },
	{ "f32", "2.5", "@ + 0.1", "f" }, { "f32", "2.5", "@ - 3.5", "f" }, { "f32", "2.5", "@ * 1.7", "f" },
	{ "f32", "2.5", "@ / 3.0", "f" }, { "f32", "2.5", "7.5 % @", "f" }, { "f32", "2.5", "-@", "f" },
	{ "f32", "2.5", "@ * @ + @", "f" }, { "f32", "2.5", "@ == 2.5", "b" }, { "f32", "2.5", "@ != 2.5", "b" },
	{ "f32", "2.5", "@ < 3.0", "b" }, { "f32", "2.5", "@ <= 2.0", "b" }, { "f32", "2.5", "@ > 2.0", "b" },
	{ "f32", "2.5", "@ >= 3.0", "b" }, { "f32", "2.5", "i32(@)", "i" }, { "f32", "2.5", "u32(@)", "u" },
	{ "f32", "2.5", "bool(@)", "b" }, { "f32", "2.5", "bitcast<u32>(@)", "u" }, { "f32", "2.5", "bitcast<i32>(-@)", "i" },
	{ "f32", "2.5", "vec2f(@)", "f2" }, { "f32", "2.5", "vec3f(@, 1.0, 2.0)", "f3" },
	{ "f32", "2.5", "vec4f(vec2f(@), 3.0, @)", "f4" }, { "f32", "2.5", "vec2i(vec2f(@, -@))", "i2" },
	{ "f32", "2.5", "vec3f(@) + vec3f(1.0, 2.0, 3.0)", "f3" }, { "f32", "2.5", "vec3f(1.0, 2.0, 3.0) * @", "f3" },
	{ "f32", "2.5", "@ - vec2f(1.0, 2.0)", "f2" }, { "f32", "2.5", "-vec3f(@)", "f3" },
	{ "f32", "2.5", "mat2x2f(@, 1.0, 2.0, 3.0)", "m22" },
	{ "f32", "2.5", "mat2x3f(vec3f(@), vec3f(1.0, 2.0, @))", "m23" },
	{ "f32", "2.5", "mat3x2f(@, 0.0, 1.0, @, 2.0, 3.0)", "m32" },
	{ "f32", "2.5", "mat2x2f(@, 2.0, 3.0, 4.0) * mat2x2f(5.0, 6.0, 7.0, @)", "m22" },
	{ "f32", "2.5", "mat2x3f(1.0, 2.0, 3.0, 4.0, 5.0, @) * vec2f(@, 1.0)", "f3" },
	{ "f32", "2.5", "vec3f(1.0, @, 2.0) * mat2x3f(1.0, 2.0, 3.0, 4.0, 5.0, 6.0)", "f2" },
	{ "f32", "2.5", "mat2x2f(1.0, 2.0, 3.0, 4.0) * @", "m22" }, { "f32", "2.5", "@ * mat2x2f(1.0, 2.0, 3.0, 4.0)", "m22" },
	{ "f32", "2.5", "mat2x2f(@, @, 1.0, 1.0) + mat2x2f(1.0, 2.0, 3.0, 4.0)", "m22" },
	{ "f32", "2.5", "mat2x2f(@, @, 1.0, 1.0) - mat2x2f(1.0, 2.0, 3.0, 4.0)", "m22" },
	{ "f32", "2.5", "transpose(mat2x3f(@, 2.0, 3.0, 4.0, 5.0, 6.0))", "m32" },
	{ "f32", "2.5", "determinant(mat2x2f(@, 2.0, 3.0, 4.0))", "f" },
	{ "f32", "2.5", "determinant(mat3x3f(@, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 10.0))", "f" },
	{ "f32", "2.5", "vec4f(@, 1.0, 2.0, 3.0).wzyx", "f4" }, { "f32", "2.5", "vec3f(@, 2.0, 3.0).x", "f" },
	{ "f32", "2.5", "vec3f(@, 2.0, 3.0).zx", "f2" }, { "f32", "2.5", "array<f32, 3>(1.0, @, 3.0)[1]", "f" },
	{ "f32", "2.5", "frexp(@).fract", "f" }, { "f32", "2.5", "frexp(@).exp", "i" }, { "f32", "2.5", "modf(-@).whole", "f" },
	{ "f32", "2.5", "modf(-@).fract", "f" }, { "f32", "2.5", "frexp(vec2f(@, 8.0)).exp", "i2" },
	{ "f32", "2.5", "modf(vec2f(@, 8.5)).fract", "f2" }, { "f32", "2.5", "S(@, vec2i(1, 2), 3u).a", "f" },
	{ "f32", "2.5", "array<S, 2>(S(), S(@, vec2i(4, 5), 6u))[1].a", "f" }, { "f32", "2.5", "select(1.0, @, true)", "f" },
	{ "f32", "2.5", "select(vec2f(1.0, @), vec2f(3.0, 4.0), vec2<bool>(true, false))", "f2" },
	{ "f32", "2.5", "abs(-@)", "f" }, { "f32", "2.5", "acos(@ * 0.2)", "f" }, { "f32", "2.5", "asin(@ * 0.2)", "f" },
	{ "f32", "2.5", "atan(@)", "f" }, { "f32", "2.5", "atanh(@ * 0.2)", "f" }, { "f32", "2.5", "asinh(@)", "f" },
	{ "f32", "2.5", "acosh(@)", "f" }, { "f32", "2.5", "atan2(@, 2.0)", "f" }, { "f32", "2.5", "ceil(@)", "f" },
	{ "f32", "2.5", "clamp(@, 0.0, 1.0)", "f" }, { "f32", "2.5", "clamp(2.0, @, 4.0)", "f" },
	{ "f32", "2.5", "cos(@)", "f" }, { "f32", "2.5", "cosh(@)", "f" }, { "f32", "2.5", "sin(@)", "f" },
	{ "f32", "2.5", "sinh(@)", "f" }, { "f32", "2.5", "tan(@)", "f" }, { "f32", "2.5", "tanh(@)", "f" },
	{ "f32", "2.5", "degrees(@)", "f" }, { "f32", "2.5", "radians(@)", "f" }, { "f32", "2.5", "exp(@)", "f" },
	{ "f32", "2.5", "exp2(@)", "f" }, { "f32", "2.5", "floor(-@)", "f" }, { "f32", "2.5", "round(@)", "f" },
	{ "f32", "2.5", "trunc(-@)", "f" }, { "f32", "2.5", "fract(-@)", "f" }, { "f32", "2.5", "sqrt(@)", "f" },
	{ "f32", "2.5", "inverseSqrt(@)", "f" }, { "f32", "2.5", "log(@)", "f" }, { "f32", "2.5", "log2(@)", "f" },
	{ "f32", "2.5", "pow(@, 3.0)", "f" }, { "f32", "2.5", "fma(@, 2.0, 1.0)", "f" }, { "f32", "2.5", "min(@, 0.25)", "f" },
	{ "f32", "2.5", "max(@, 0.25)", "f" }, { "f32", "2.5", "mix(1.0, 3.0, @)", "f" }, { "f32", "2.5", "saturate(@)", "f" },
	{ "f32", "2.5", "sign(-@)", "f" }, { "f32", "2.5", "smoothstep(0.0, 5.0, @)", "f" }, { "f32", "2.5", "step(@, 0.4)", "f" },
	{ "f32", "2.5", "quantizeToF16(@ + 0.0001)", "f" },
	{ "f32", "2.5", "cross(vec3f(@, 0.0, 1.0), vec3f(1.0, @, 0.0))", "f3" },
	{ "f32", "2.5", "dot(vec3f(@), vec3f(1.0, 2.0, 3.0))", "f" },
	{ "f32", "2.5", "distance(vec2f(@, 1.0), vec2f(3.5, 5.0))", "f" }, { "f32", "2.5", "length(vec2f(@, @))", "f" },
	{ "f32", "2.5", "length(@)", "f" }, { "f32", "2.5", "normalize(vec3f(@, 1.0, 0.0))", "f3" },
	{ "f32", "2.5", "reflect(vec2f(@, 1.0), vec2f(0.0, 1.0))", "f2" },
	{ "f32", "2.5", "refract(vec2f(@, -1.0), vec2f(0.0, 1.0), 0.5)", "f2" },
	{ "f32", "2.5", "faceForward(vec2f(@), vec2f(1.0, 0.0), vec2f(0.0, 1.0))", "f2" },
	{ "f32", "2.5", "pack4x8snorm(vec4f(@, -@, 0.5, 0.0))", "u" }, { "f32", "2.5", "pack4x8unorm(vec4f(@, -@, 0.5, 0.0))", "u" },
	{ "f32", "2.5", "pack2x16snorm(vec2f(@, 0.3))", "u" }, { "f32", "2.5", "pack2x16unorm(vec2f(@, 0.3))", "u" },
	{ "f32", "2.5", "pack2x16float(vec2f(@, 2.0))", "u" }, { "f32", "2.5", "ldexp(@, 3)", "f" },
	{ "i32", "7", "@ + 2147483647i", "i" }, { "u32", "13", "@ + 4294967295u", "u" },
	{ "i32", "7", "@ * 1000000000i", "i" }, { "u32", "13", "@ * 1000000000u", "u" },
	{ "bool", "true", "!@", "b" }, { "bool", "true", "@ && false", "b" }, { "bool", "true", "false || @", "b" },
	{ "bool", "true", "@ & false", "b" }, { "bool", "true", "@ | false", "b" }, { "bool", "true", "@ == true", "b" },
	{ "bool", "true", "@ != true", "b" }, { "bool", "true", "@ && @", "b" }, { "bool", "true", "@ || @", "b" },
	{ "bool", "true", "!vec2<bool>(@)", "b2" }, { "bool", "true", "all(vec3<bool>(@, true, true))", "b" },
	{ "bool", "true", "any(vec2<bool>(false, @))", "b" }, { "bool", "true", "select(1.0, 2.0, @)", "f" },
	{ "bool", "true", "u32(@)", "u" }, { "bool", "true", "f32(@)", "f" }, { "bool", "true", "i32(@)", "i" },
	{ "bool", "true", "vec3<bool>(@)", "b3" }
};

static const struct override_error override_errors[] = {
	{ "i32", "0", "let x = 1 / @;" }, { "i32", "0", "let x = 1 % @;" }, { "u32", "0", "let x = 1u / @;" },
	{ "i32", "-1", "let x = (-2147483647 - 1) / @;" }, { "f32", "2.0", "let x = 3e38f * @;" }, { "f32", "0.0", "let x = 1.0f / @;" },
	{ "u32", "31", "let x = 1i << @;" }, { "u32", "32", "let x = 1u >> @;" }, { "u32", "32", "let x = 1u << @;" },
	{ "f32", "-1.0", "let x = sqrt(@);" }, { "f32", "0.0", "let x = log(@);" }, { "f32", "2.0", "let x = acos(@);" },
	{ "f32", "0.0", "let x = inverseSqrt(@);" }, { "f32", "2.0", "let x = asin(@);" }, { "f32", "1.0", "let x = atanh(@);" },
	{ "f32", "0.5", "let x = acosh(@);" }, { "f32", "100.0", "let x = exp(@);" },
	{ "f32", "0.0", "let x = normalize(vec2f(@));" }, { "f32", "70000.0", "let x = quantizeToF16(@);" },
	{ "f32", "70000.0", "let x = pack2x16float(vec2f(@, 0.0));" }, { "u32", "31744", "let x = unpack2x16float(@);" },
	{ "f32", "1.0", "let x = clamp(1.0, @, 0.0);" }, { "u32", "30", "let x = extractBits(1i, @, 8u);" },
	{ "u32", "30", "let x = insertBits(1, 1, @, 8u);" }, { "i32", "200", "let x = ldexp(1.0f, @);" },
	{ "i32", "2", "let x = array<f32, 2>(1.0, 2.0)[@];" }, { "u32", "3", "let x = vec3f()[@];" },
	{ "i32", "-1", "let x = vec3f()[@];" }, { "i32", "2", "let x = mat2x2f()[@];" },
	{ "i32", "0", "var v = 7i; let x = v / @;" }, { "i32", "0", "var v = 7i; let x = v % @;" },
	{ "u32", "0", "var v = 7u; v /= @;" }, { "i32", "0", "var v = 7i; v %= @;" },
	{ "u32", "32", "var v = 7i; let x = v << @;" }, { "u32", "40", "var v = 7i; v >>= @;" },
	{ "i32", "0", "var v = vec2i(1, 2); let x = v / vec2i(1, @);" },
	{ "f32", "1.0", "var v = 1.5; let x = clamp(v, @, 0.0);" }, { "f32", "1.0", "var v = 1.5; let x = smoothstep(1.0, @, v);" },
	{ "u32", "30", "var v = 1u; let x = extractBits(v, @, 8u);" }, { "i32", "200", "var v = 1.0; let x = ldexp(v, @);" },
	{ "i32", "3", "var v = vec3f(); let x = v[@];" }, { "i32", "-1", "var v = array<u32, 4>(); v[@] = 1u;" },
	{ "u32", "2", "var v = mat2x2f(); let x = v[@];" }
};

static void override_values(void);
static void override_settings_refused(void);
static void override_same(void);
static void override_same_batch(uint32_t first, uint32_t count);
static void override_same_errors(void);
static void override_shorts(void);
static void override_workgroup(void);
static void override_workgroup_refused(void);
static void override_threads(void);
static void *override_translate(void *argument);
static int override_check_text(const char *source, char *text, size_t size);
static size_t override_replace(char *out, size_t size, const char *in, const char *word);
static void override_difference(char *out, size_t size, const char *result, const char *first, const char *second);

/*
 * The cases of the overrides.
 */
void
emit_override_cases(void)
{
	/* Values, then what is refused, then the workgroup and the threads. */
	override_values();
	override_settings_refused();
	override_same();
	override_same_errors();
	override_shorts();
	override_workgroup();
	override_workgroup_refused();
	override_threads();
}

/* The values of the declarations and those the page gives. */
static void
override_values(void)
{
	static const char *source =
		"override a: f32 = 2.0;\n"
		"override b: f32 = a * 3.0;\n"
		"override c: i32 = 5;\n"
		"override d: u32 = 7u;\n"
		"override e: bool = false;\n"
		"override f = -4;\n"
		"override g: f32;\n"
		"override h: i32 = c * c;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"\toutput[0] = bitcast<u32>(b); output[1] = u32(bitcast<u32>(c)); output[2] = d; output[3] = u32(e);\n"
		"\toutput[4] = bitcast<u32>(f); output[5] = u32(h);\n"
		"}\n";
	static const char *skipped =
		"override a: f32;\n"
		"override b: f32 = a * 3.0;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { output[0] = bitcast<u32>(b); }\n";
	static const char *unused =
		"override a: i32 = 0;\n"
		"override bad: i32 = 1 / a;\n"
		"override missing: f32;\n"
		"override used: u32 = 1u;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { output[0] = used; }\n"
		"@compute @workgroup_size(1) fn other() { output[0] = u32(missing) + u32(bad); }\n";
	static const uint32_t defaults[6] = { 0x40c00000U, 5U, 7U, 0U, 0xfffffffcU, 25U };
	static const uint32_t given[6] = { 0x40900000U, 0xfffffffdU, 0xffffffffU, 1U, 0x80000000U, 9U };
	static const uint32_t set_b[6] = { 0x41200000U, 5U, 7U, 0U, 0xfffffffcU, 25U };
	static const uint32_t zero_one[6] = { 0x7f7fffffU, 5U, 0U, 0U, 0xfffffffcU, 25U };
	uint32_t input[1] = { 0U };
	uint32_t two = 0x40000000U;
	uint32_t one = 1U;

	/* The declarations' own values. */
	emit_run("override-values", source, input, 1U, defaults, 6U);

	/* The page's: a float rounded, integers truncated toward zero within range, a bool from any non-zero. */
	emit_setting("a", 1.5);
	emit_setting("c", -3.9);
	emit_setting("d", 4294967295.9);
	emit_setting("e", 2.0);
	emit_setting("f", -2147483648.5);
	emit_run("override-values-given", source, input, 1U, given, 6U);

	/* An override given a value needs none of what its expression names. */
	emit_setting("b", 10.0);
	emit_run("override-values-b", source, input, 1U, set_b, 6U);

	/* NaN is false; -0.5 truncates to 0; the double below half a step above FLT_MAX rounds to it. */
	emit_setting("b", 0x1.fffffefffffffp127);
	emit_setting("d", -0.5);
	emit_setting("e", NAN);
	emit_run("override-values-edges", source, input, 1U, zero_one, 6U);

	/* a has no value, which matters only when b needs it. */
	emit_setting("b", 2.0);
	emit_run("override-skip-a", skipped, input, 1U, &two, 1U);
	emit_refused("override-need-a", skipped, EINVAL, "an override has no value");

	/* What the entry point does not take is not looked at, errors and missing values included. */
	emit_run("override-unused", unused, input, 1U, &one, 1U);
}

/* The page's values that do not fit their types. */
static void
override_settings_refused(void)
{
	static const struct {
		const char *type;
		double value;
	} rows[] = {
		{ "i32", 2147483648.0 }, { "i32", -2147483649.0 }, { "i32", NAN }, { "i32", INFINITY },
		{ "u32", -1.0 }, { "u32", 4294967296.0 }, { "u32", -INFINITY },
		{ "f32", 1e39 }, { "f32", INFINITY }, { "f32", NAN }, { "f32", 0x1.ffffffp127 }
	};
	char source[OVERRIDE_SOURCE];
	char name[64];
	uint32_t index;

	/* Each with the same text. */
	for (index = 0U; index < (uint32_t)(sizeof(rows) / sizeof(rows[0])); index++) {
		(void)snprintf(source, sizeof(source),
			       "override o: %s;\n@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
			       "@compute @workgroup_size(1) fn main() { output[0] = u32(o); }\n",
			       rows[index].type);
		(void)snprintf(name, sizeof(name), "override-fit-%u", index);
		emit_setting("o", rows[index].value);
		emit_refused(name, source, EINVAL, "the value given for an override does not fit its type");
	}
}

/* Each expression with an override where a constant was gives the constant's value. */
static void
override_same(void)
{
	uint32_t rows;
	uint32_t first;
	uint32_t count;

	/* In shaders of a few each. */
	rows = (uint32_t)(sizeof(override_rows) / sizeof(override_rows[0]));
	emit_check("override-same count", rows >= 200U, "too few expressions");
	for (first = 0U; first < rows; first += OVERRIDE_BATCH) {
		count = rows - first;
		if (count > OVERRIDE_BATCH)
			count = OVERRIDE_BATCH;
		override_same_batch(first, count);
	}
}

/* One shader: for each row the constant form and the override form, and whether they differ. */
static void
override_same_batch(
	uint32_t first,
	uint32_t count)
{
	const struct override_row *row;
	char source[OVERRIDE_SOURCE];
	char constant[512];
	char overridden[512];
	char difference[1024];
	char word[16];
	char name[64];
	uint32_t expected[OVERRIDE_BATCH + 1U];
	uint32_t input[1] = { 0U };
	size_t length;
	uint32_t index;

	/* The declarations, each leaf once as a constant and once as an override. */
	length = (size_t)snprintf(source, sizeof(source), "struct S { a: f32, b: vec2i, c: u32 }\n"
				  "@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n");
	for (index = 0U; index < count; index++) {
		row = &override_rows[first + index];
		length += (size_t)snprintf(source + length, sizeof(source) - length, "const c%u: %s = %s;\noverride o%u: %s = %s;\n",
					   index, row->type, row->value, index, row->type, row->value);
	}

	/* The two forms side by side; the result is 1 where they differ. */
	length += (size_t)snprintf(source + length, sizeof(source) - length, "@compute @workgroup_size(1) fn main() {\n");
	for (index = 0U; index < count; index++) {
		row = &override_rows[first + index];
		(void)snprintf(word, sizeof(word), "c%u", index);
		(void)override_replace(constant, sizeof(constant), row->expression, word);
		(void)snprintf(word, sizeof(word), "o%u", index);
		(void)override_replace(overridden, sizeof(overridden), row->expression, word);
		override_difference(difference, sizeof(difference), row->result, "p", "q");
		length += (size_t)snprintf(source + length, sizeof(source) - length, "{ let p = %s; let q = %s; output[%u] = %s; }\n",
					   constant, overridden, index, difference);
		expected[index] = 0U;
	}
	(void)snprintf(source + length, sizeof(source) - length, "output[%u] = 7u;\n}\n", count);
	expected[count] = 7U;

	/* Every word 0 but the last, which shows the shader ran. */
	(void)snprintf(name, sizeof(name), "override-same-%u", first);
	emit_run(name, source, input, 1U, expected, count + 1U);
}

/* Each statement refused with an override is refused with the constant form's text. */
static void
override_same_errors(void)
{
	const struct override_error *row;
	char body[512];
	char source[OVERRIDE_SOURCE];
	char text[256];
	char name[64];
	uint32_t index;
	int refused;

	/* The constant form tells the text; the override form is translated to be refused. */
	for (index = 0U; index < (uint32_t)(sizeof(override_errors) / sizeof(override_errors[0])); index++) {
		row = &override_errors[index];
		(void)override_replace(body, sizeof(body), row->body, "kk");
		(void)snprintf(name, sizeof(name), "override-error-%u", index);
		(void)snprintf(source, sizeof(source), "const kk: %s = %s;\n@compute @workgroup_size(1) fn main() { %s }\n",
			       row->type, row->value, body);
		refused = override_check_text(source, text, sizeof(text));
		if (refused == 0) {
			emit_check(name, 0, "the constant form is not refused");
			continue;
		}
		(void)snprintf(source, sizeof(source), "override kk: %s = %s;\n@compute @workgroup_size(1) fn main() { %s }\n",
			       row->type, row->value, body);
		emit_refused(name, source, EINVAL, text);
	}
}

/* A left side that settles && or || keeps the right side from being evaluated, override ones included. */
static void
override_shorts(void)
{
	static const char *source =
		"override f: bool = false;\n"
		"override t: bool = true;\n"
		"override z: i32 = 0;\n"
		"@group(0) @binding(0) var<storage> input: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"var<private> calls: u32 = 0u;\n"
		"fn side() -> bool { calls += 1u; return true; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"\tlet x = input[0];\n"
		"\toutput[0] = u32(f && (1 / z == 1));\n"
		"\toutput[1] = u32(t || (1 / z == 1));\n"
		"\toutput[2] = u32(f && (i32(x) / z > 0));\n"
		"\toutput[3] = u32(t || (i32(x) / z > 0));\n"
		"\toutput[4] = u32(t && (x > 4u));\n"
		"\toutput[5] = u32(f || (x > 4u));\n"
		"\toutput[6] = u32(f && side());\n"
		"\toutput[7] = u32(t && side());\n"
		"\toutput[8] = calls;\n"
		"\toutput[9] = u32(f && (x > 0u));\n"
		"\toutput[10] = u32(t && (f || x == 5u));\n"
		"}\n";
	static const uint32_t expected[11] = { 0U, 1U, 0U, 1U, 1U, 1U, 0U, 1U, 1U, 0U, 1U };
	uint32_t input[1] = { 5U };

	/* Settled and not. */
	emit_run("override-short", source, input, 1U, expected, 11U);
	emit_refused("override-short-evaluated",
		     "override t: bool = true;\noverride z: i32 = 0;\n@compute @workgroup_size(1) fn main() { let x = t && (1 / z == 1); }\n",
		     EINVAL, "the value is divided by zero");
	emit_refused("override-short-run",
		     "override f: bool = false;\noverride z: i32 = 0;\n"
		     "@compute @workgroup_size(1) fn main() { var v = 1i; let x = f || (v / z > 0); }\n",
		     EINVAL, "the value is divided by zero");
}

/* The workgroup's size and the arrays of its memory that overrides size. */
static void
override_workgroup(void)
{
	static const char *source =
		"override x: u32 = 4u;\n"
		"override n: u32 = x * 2u;\n"
		"var<workgroup> w: array<u32, n>;\n"
		"var<workgroup> v: array<u32, n + 1u>;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(x, 2) fn main(@builtin(local_invocation_index) i: u32) {\n"
		"\tif i == 0u { for (var k = 0u; k <= n; k++) { output[2] += v[k]; } }\n"
		"\tw[i] = i + 1u;\n"
		"\tworkgroupBarrier();\n"
		"\tif i == 0u { var s = 0u; for (var k = 0u; k < n; k++) { s += w[k]; } output[0] = s; v[n] = 5u; output[1] = v[n]; }\n"
		"}\n";
	static const char *large =
		"override n: u32 = 100u;\n"
		"var<workgroup> w: array<u32, n>;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { for (var k = 0u; k < n; k++) { output[0] += w[k]; } output[1] = n; }\n";
	static const uint32_t four[3] = { 36U, 5U, 0U };
	static const uint32_t three[3] = { 21U, 5U, 0U };
	static const uint32_t hundred[2] = { 0U, 100U };
	struct wgsl_emitted emitted;
	uint32_t input[1] = { 0U };
	int translated;

	/* 8 invocations of 4 and 2: the sum of 1 to 8; the arrays zero at first. */
	emit_run("override-workgroup", source, input, 1U, four, 3U);
	emit_setting("x", 3.0);
	emit_run("override-workgroup-given", source, input, 1U, three, 3U);
	emit_run("override-workgroup-large", large, input, 1U, hundred, 2U);

	/* The size and the bytes: 8 and 9 words, then 6 and 7, each array rounded up to 16 bytes. */
	translated = emit_words("override-workgroup-size", source, "main", 0U, &emitted);
	if (translated != 0) {
		emit_check("override-workgroup-size 4", emitted.size[0] == 4U && emitted.size[1] == 2U && emitted.size[2] == 1U, "wrong size");
		emit_check("override-workgroup-bytes 4", emitted.shared == 80U, "wrong bytes");
		wgsl_emitted_release(&emitted);
	}
	emit_setting("x", 3.0);
	translated = emit_words("override-workgroup-size-3", source, "main", 0U, &emitted);
	if (translated != 0) {
		emit_check("override-workgroup-size 3", emitted.size[0] == 3U && emitted.size[1] == 2U && emitted.size[2] == 1U, "wrong size");
		emit_check("override-workgroup-bytes 3", emitted.shared == 64U, "wrong bytes");
		wgsl_emitted_release(&emitted);
	}

	/* The largest array of vec4f: 268435455 of 16 bytes. */
	emit_setting("n", 268435455.0);
	translated = emit_words("override-workgroup-largest",
				"override n: u32 = 1u;\nvar<workgroup> w: array<vec4f, n>;\n"
				"@compute @workgroup_size(1) fn main() { w[0] = vec4f(); }\n",
				"main", 0U, &emitted);
	if (translated != 0) {
		emit_check("override-workgroup-largest bytes", emitted.shared == 4294967280U, "wrong bytes");
		wgsl_emitted_release(&emitted);
	}
}

/* The counts, the sizes and the indexes overrides make wrong. */
static void
override_workgroup_refused(void)
{
	static const char *vectors =
		"override n: u32 = 1u;\nvar<workgroup> w: array<vec4f, n>;\n@compute @workgroup_size(1) fn main() { w[0] = vec4f(); }\n";
	static const char *signed_count =
		"override n: i32 = -1;\nvar<workgroup> w: array<u32, n>;\n@compute @workgroup_size(1) fn main() { w[0] = 1u; }\n";
	static const char *past =
		"override n: u32 = 4u;\nvar<workgroup> w: array<u32, n>;\n@compute @workgroup_size(1) fn main() { w[5] = 1u; }\n";
	static const char *past_override =
		"override n: u32 = 4u;\nvar<workgroup> w: array<u32, n>;\n@compute @workgroup_size(1) fn main() { w[n] = 1u; }\n";
	static const char *size =
		"override s: u32 = 1u;\n@compute @workgroup_size(s) fn main() {}\n";
	struct wgsl_emitted emitted;
	int translated;

	/* A count of at least 1 whose array fits in 4 GiB. */
	emit_setting("n", 0.0);
	emit_refused("override-count-0", vectors, EINVAL, "the element count of an array must be positive");
	emit_refused("override-count-negative", signed_count, EINVAL, "the element count of an array must be positive");
	emit_setting("n", 268435456.0);
	emit_refused("override-count-large", vectors, EINVAL, "the array is too large");

	/* An index past an override's count, whether the index is a constant or an override. */
	emit_refused("override-index-past", past, EINVAL, "the index is out of range");
	emit_refused("override-index-past-override", past_override, EINVAL, "the index is out of range");
	emit_setting("n", 6.0);
	translated = emit_words("override-index-within", past, "main", 0U, &emitted);
	if (translated != 0)
		wgsl_emitted_release(&emitted);

	/* A workgroup of 0 invocations. */
	emit_setting("s", 0.0);
	emit_refused("override-size-0", size, EINVAL, "the value must be positive");
}

/* One module translated with different values by several threads at once. */
static void
override_threads(void)
{
	static const char *source =
		"override k: u32 = 1u;\n"
		"override m: u32 = k * 3u + 1u;\n"
		"var<workgroup> w: array<u32, m>;\n"
		"@group(0) @binding(1) var<storage, read_write> output: array<u32>;\n"
		"@compute @workgroup_size(k) fn main(@builtin(local_invocation_index) i: u32) { w[i] = k; output[i] = w[i] + m; }\n";
	struct override_thread threads[OVERRIDE_THREADS];
	pthread_t handles[OVERRIDE_THREADS];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_resource *resources;
	const struct wgsl_entry *entry;
	struct wgsl_error error;
	uint32_t node;
	uint32_t index;
	uint32_t started;
	int status;

	/* The module read, checked and validated once. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);
	emit_check("override-threads module", status == 0, "not read");
	if (status != 0) {
		wgsl_validated_free(validated);
		wgsl_checked_free(checked);
		wgsl_module_free(module);
		return;
	}
	entry = (const struct wgsl_entry *)validated->entries.items;
	resources = (const struct wgsl_resource *)validated->resources.items;

	/* k's node: the first override declared. */
	node = module->nodes[module->root].b;
	while (module->nodes[node].kind != WGSL_NODE_OVERRIDE)
		node = module->nodes[node].next;

	/* Each thread its own value of k, its translation first made alone. */
	for (index = 0U; index < OVERRIDE_THREADS; index++) {
		memset(&threads[index], 0, sizeof(threads[index]));
		threads[index].validated = validated;
		threads[index].entry = entry;
		threads[index].override = node;
		threads[index].binding_node = resources[0].variable;
		threads[index].value = (double)(index + 1U);
		(void)override_translate(&threads[index]);
		emit_check("override-threads alone", threads[index].words != NULL && threads[index].wrong == 0U, "not translated");
	}
	emit_check("override-threads differ",
		   threads[0].words != NULL && threads[1].words != NULL &&
		   (threads[0].count != threads[1].count ||
		    memcmp(threads[0].words, threads[1].words, threads[0].count * sizeof(uint32_t)) != 0),
		   "the values made no difference");

	/* All at once: each translation must be the one made alone. */
	started = 0U;
	for (index = 0U; index < OVERRIDE_THREADS; index++) {
		status = pthread_create(&handles[index], NULL, override_translate, &threads[index]);
		if (status != 0)
			break;
		started++;
	}
	for (index = 0U; index < started; index++)
		(void)pthread_join(handles[index], NULL);
	for (index = 0U; index < OVERRIDE_THREADS; index++) {
		emit_check("override-threads together", threads[index].wrong == 0U, "a different translation");
		free(threads[index].words);
	}
	emit_check("override-threads started", started == OVERRIDE_THREADS, "no thread");
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Translates with a thread's value: the first time it keeps the words, later they must be the same. */
static void *
override_translate(
	void *argument)
{
	struct override_thread *thread;
	struct wgsl_binding binding;
	struct wgsl_setting setting;
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	const char *why;
	unsigned round;
	int status;

	/* The request: the buffer at binding 1 and the value of k. */
	thread = argument;
	memset(&binding, 0, sizeof(binding));
	binding.variable = thread->binding_node;
	binding.set = 0U;
	binding.binding = 1U;
	setting.override = thread->override;
	setting.value = thread->value;
	memset(&request, 0, sizeof(request));
	request.validated = thread->validated;
	request.entry = thread->entry;
	request.bindings = &binding;
	request.binding_count = 1U;
	request.settings = &setting;
	request.setting_count = 1U;

	/* A number of times, to run alongside the others. */
	for (round = 0U; round < OVERRIDE_ROUNDS; round++) {
		why = NULL;
		status = wgsl_emit(&request, &emitted, &why);
		if (status != 0) {
			thread->wrong++;
			continue;
		}
		if (thread->words == NULL) {
			thread->words = emitted.words;
			thread->count = emitted.count;
			continue;
		}
		if (emitted.count != thread->count || memcmp(emitted.words, thread->words, emitted.count * sizeof(uint32_t)) != 0)
			thread->wrong++;
		wgsl_emitted_release(&emitted);
	}

	/* Succeeded: the thread's work is done. */
	return NULL;
}

/* 1 and the refusal's text when the check refuses a source; 0 when it does not. */
static int
override_check_text(
	const char *source,
	char *text,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;

	/* Read, then checked. */
	module = NULL;
	checked = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == EINVAL)
		(void)snprintf(text, size, "%s", error.text);
	wgsl_checked_free(checked);
	wgsl_module_free(module);

	/* Succeeded: whether it is refused. */
	return status == EINVAL;
}

/* The string with each '@' replaced by a word. */
static size_t
override_replace(
	char *out,
	size_t size,
	const char *in,
	const char *word)
{
	size_t length;

	/* Copied a character at a time. */
	length = 0U;
	for (; *in != '\0' && length + 1U < size; in++) {
		if (*in != '@') {
			out[length] = *in;
			length++;
			continue;
		}
		length += (size_t)snprintf(out + length, size - length, "%s", word);
	}
	out[length] = '\0';

	/* Succeeded: the length. */
	return length;
}

/* An expression that is 1 where two values of a result's shape differ, bits and all. */
static void
override_difference(
	char *out,
	size_t size,
	const char *result,
	const char *first,
	const char *second)
{
	unsigned columns;
	unsigned rows;
	unsigned column;
	size_t length;

	/* A scalar by its bits or its value. */
	if (strcmp(result, "f") == 0) {
		(void)snprintf(out, size, "u32(bitcast<u32>(%s) != bitcast<u32>(%s))", first, second);
		return;
	}
	if (result[1] == '\0') {
		(void)snprintf(out, size, "u32(%s != %s)", first, second);
		return;
	}

	/* A vector: floats by their bits. */
	if (result[0] == 'f') {
		(void)snprintf(out, size, "u32(any(bitcast<vec%cu>(%s) != bitcast<vec%cu>(%s)))", result[1], first, result[1], second);
		return;
	}
	if (result[0] != 'm') {
		(void)snprintf(out, size, "u32(any(%s != %s))", first, second);
		return;
	}

	/* A matrix of f32, column by column. */
	columns = (unsigned)(result[1] - '0');
	rows = (unsigned)(result[2] - '0');
	length = (size_t)snprintf(out, size, "u32(false");
	for (column = 0U; column < columns; column++)
		length += (size_t)snprintf(out + length, size - length, " || any(bitcast<vec%uu>(%s[%u]) != bitcast<vec%uu>(%s[%u]))",
					   rows, first, column, rows, second, column);
	(void)snprintf(out + length, size - length, ")");
}
