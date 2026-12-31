/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's frame: entry points, inputs, outputs and
 * built-in values, the types and constants, the first expressions and
 * statements, drawings on the device, the bounds of the translator and what
 * it does not translate yet.  Every expected value is worked out from the
 * specification by hand.
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/emit-internal.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a built source, and the most ids of a module whose constants are read. */
#define CORE_SOURCE		(1024U * 1024U)
#define CORE_IDS		4096U
#define CORE_TEXT		200U

/* The statements of the module that uses more ids than a module may have. */
#define CORE_ID_STATEMENTS	25000U

/* The members of the largest structure. */
#define CORE_MEMBERS		1023U

/* The stack of the thread the deepest source is translated on. */
#define CORE_STACK		(1024U * 1024U)

/* The colour green of an RGBA8 picture. */
#define CORE_GREEN		0xff00ff00U

/*
 * The reasons a driver's front end refuses a module with for what it does not
 * take: a built-in input or output it has no support for, and a value of more
 * scalars than it keeps.
 */
#define CORE_NO_INPUT		"variable in a storage class that is not lowered"
#define CORE_NO_OUTPUT		"store to an output that is neither located nor the Position or PointSize builtin"
#define CORE_TOO_WIDE		"composite that is not made of scalars, or larger than a value"

/* The built source, kept here for its size. */
static char core_source[CORE_SOURCE];

/* The texts of the types and constants of a module, by id. */
static char core_texts[CORE_IDS][CORE_TEXT];

/* The full screen as two triangles: (-1,-1), (1,-1), (-1,1) below the diagonal and (1,-1), (1,1), (-1,1) above it. */
static const float core_quad[12] = {
	-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,
	1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f
};

/* A triangle covering the whole screen. */
static const float core_full[6] = {
	-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f
};

/* A translation on the small stack: what it was given and what came of it. */
struct core_thread {
	const char *source;
	struct wgsl_emitted emitted;
	int ready;
};

static void core_triangles(void);
static void core_interpolation(void);
static void core_flat_integers(const char *name, const char *type, uint32_t format, uint32_t base);
static void core_all_interpolations(void);
static void core_builtins(void);
static void core_fragment_builtins(void);
static void core_compute_builtins(void);
static void core_constants(void);
static int core_texts_read(const uint32_t *words, size_t count);
static void core_text_join(char *text, size_t size, const uint32_t *ids, size_t count);
static int core_has_constant(const uint32_t *words, size_t count, const char *text);
static void core_values(void);
static void core_value(const char *name, const char *type, uint32_t format, const char *body, const void *a, const void *b, const uint32_t expected[4]);
static void core_shapes(void);
static void core_points(void);
static void core_heights(void);
static void *core_translate_deep(void *argument);
static void core_members(void);
static void core_ids(void);
static void core_refusals(void);
static void core_picture(struct emit_picture *picture, const float *positions, uint32_t vertices, struct emit_input *inputs, uint32_t input_count, uint32_t format);
static void core_pixels(const char *name, const struct emit_picture *picture, const uint32_t expected_below[4], const uint32_t expected_above[4]);

/*
 * Runs the cases of the translation's frame.
 */
void
emit_core_cases(void)
{
	/* Drawings, built-in values and interpolation. */
	core_triangles();
	core_interpolation();
	core_all_interpolations();
	core_builtins();
	core_fragment_builtins();
	core_compute_builtins();

	/* Constants and the expressions, run on the device. */
	core_constants();
	core_values();
	core_shapes();
	core_points();

	/* The bounds, and what comes later. */
	core_heights();
	core_members();
	core_ids();
	core_refusals();
}

/* Two triangles over the top half of the screen: WGSL's y goes up, so the top 8 rows are drawn. */
static void
core_triangles(void)
{
	static const char *source =
		"struct Out { @builtin(position) position: vec4f, @location(0) color: vec4f }\n"
		"@vertex fn vs(@location(0) p: vec4f) -> Out {\n"
		"  let k = p.w * 0.5 + 0.5;\n"
		"  let position = vec4f(p.xy * k, p.z, p.w);\n"
		"  return Out(position, vec4f(0.0, 1.0, 0.0, 1.0));\n"
		"}\n"
		"@fragment fn fs(@location(0) color: vec4f) -> @location(0) vec4f { return color; }\n";
	static const float positions[24] = {
		-1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
		1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f
	};
	struct emit_picture picture;
	struct emit_input input;
	char detail[CORE_TEXT];
	uint32_t row;
	uint32_t column;
	uint32_t expected;
	int drawn;

	/* The quad of the top half, each vertex a vec4. */
	memset(&picture, 0, sizeof(picture));
	input.location = 0U;
	input.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	input.stride = 16U;
	input.data = positions;
	picture.inputs = &input;
	picture.input_count = 1U;
	picture.vertices = 6U;
	drawn = emit_draw("top-half", source, &picture);
	if (!drawn)
		return;

	/* The top 8 rows are green, the others cleared. */
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			expected = 0U;
			if (row < 8U)
				expected = CORE_GREEN;
			if (picture.pixels[row * 16U + column] == expected)
				continue;
			(void)snprintf(detail, sizeof(detail), "row %u column %u is %08x", row, column, picture.pixels[row * 16U + column]);
			emit_check("top-half pixels", 0, detail);
			return;
		}
	}
	emit_check("top-half pixels", 1, "");
}

/*
 * Perspective, linear, centroid and flat values across a quad whose left side
 * has w = 1 and right side w = 3, the value going from 0 to 1.  At the pixel
 * centre t = (column + 0.5) / 16, a linear value is t and a perspective one
 * (t / 3) / ((1 - t) + t / 3).  Flat takes the triangle's first vertex.
 */
static void
core_interpolation(void)
{
	static const char *source =
		"struct V {\n"
		"  @builtin(position) position: vec4f,\n"
		"  @location(0) a: f32,\n"
		"  @location(1) @interpolate(linear) b: f32,\n"
		"  @location(2) @interpolate(perspective, centroid) c: f32,\n"
		"  @location(3) @interpolate(flat) d: f32,\n"
		"}\n"
		"@vertex fn vs(@location(0) p: vec4f, @location(1) f: f32) -> V {\n"
		"  return V(vec4f(p.x * p.w, p.y * p.w, 0.0, p.w), p.z, p.z, p.z, f);\n"
		"}\n"
		"@fragment fn fs(v: V) -> @location(0) vec4f { return vec4f(v.a, v.b, v.c, v.d); }\n";
	static const float positions[24] = {
		-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 3.0f, -1.0f, 1.0f, 0.0f, 1.0f,
		1.0f, -1.0f, 1.0f, 3.0f, 1.0f, 1.0f, 1.0f, 3.0f, -1.0f, 1.0f, 0.0f, 1.0f
	};
	static const float flats[6] = { 10.0f, 11.0f, 12.0f, 20.0f, 21.0f, 22.0f };
	struct emit_picture picture;
	struct emit_input inputs[2];
	char detail[CORE_TEXT];
	float values[4];
	float expected[4];
	float t;
	uint32_t row;
	uint32_t column;
	uint32_t index;
	int drawn;

	/* Position and value in one attribute, the flat values in another. */
	memset(&picture, 0, sizeof(picture));
	inputs[0].location = 0U;
	inputs[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	inputs[0].stride = 16U;
	inputs[0].data = positions;
	inputs[1].location = 1U;
	inputs[1].format = VK_FORMAT_R32_SFLOAT;
	inputs[1].stride = 4U;
	inputs[1].data = flats;
	picture.inputs = inputs;
	picture.input_count = 2U;
	picture.vertices = 6U;
	picture.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	drawn = emit_draw("interpolation", source, &picture);
	if (!drawn)
		return;

	/* Each pixel off the diagonal, which either triangle may take. */
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			if (row == column)
				continue;
			t = ((float)column + 0.5f) / 16.0f;
			expected[0] = (t / 3.0f) / ((1.0f - t) + t / 3.0f);
			expected[1] = t;
			expected[2] = expected[0];
			expected[3] = 20.0f;
			if (column < row)
				expected[3] = 10.0f;
			memcpy(values, &picture.pixels[(row * 16U + column) * 4U], sizeof(values));
			for (index = 0U; index < 4U; index++) {
				if (fabsf(values[index] - expected[index]) <= 1e-4f)
					continue;
				(void)snprintf(detail, sizeof(detail), "row %u column %u value %u is %g, not %g", row, column, index, (double)values[index], (double)expected[index]);
				emit_check("interpolation values", 0, detail);
				return;
			}
		}
	}
	emit_check("interpolation values", 1, "");

	/* Integers are flat: the triangle's first vertex, exact. */
	core_flat_integers("flat-u32", "vec4u", VK_FORMAT_R32G32B32A32_UINT, 0xfffffff0U);
	core_flat_integers("flat-i32", "vec4i", VK_FORMAT_R32G32B32A32_SINT, 0x80000000U);
}

/* A flat integer of each vertex: below the diagonal vertex 0's, above it vertex 3's. */
static void
core_flat_integers(
	const char *name,
	const char *type,
	uint32_t format,
	uint32_t base)
{
	struct emit_picture picture;
	struct emit_input inputs[2];
	char source[1024];
	uint32_t values[24];
	uint32_t below[4];
	uint32_t above[4];
	uint32_t index;
	int drawn;

	/* Each vertex's components: a base, and the vertex and component on top. */
	for (index = 0U; index < 24U; index++)
		values[index] = base + (index / 4U) * 4U + (index % 4U);
	for (index = 0U; index < 4U; index++) {
		below[index] = values[index];
		above[index] = values[12U + index];
	}

	/* The value passed through flat. */
	(void)snprintf(source, sizeof(source),
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) a: %s }\n"
		"@vertex fn vs(@location(0) p: vec2f, @location(1) a: %s) -> V { return V(vec4f(p, 0.0, 1.0), a); }\n"
		"@fragment fn fs(v: V) -> @location(0) %s { return v.a; }\n",
		type, type, type);
	core_picture(&picture, core_quad, 6U, inputs, 2U, format);
	inputs[1].format = format;
	inputs[1].stride = 16U;
	inputs[1].data = values;
	drawn = emit_draw(name, source, &picture);
	if (drawn)
		core_pixels(name, &picture, below, above);
}

/*
 * Every float type with every interpolation, and every integer type flat:
 * they translate and are valid.  A module takes at most three of the kinds,
 * so that its values fit the 16 scalars of a PowerVR composite.
 */
static void
core_all_interpolations(void)
{
	static const char *types[4] = { "f32", "vec2f", "vec3f", "vec4f" };
	static const char *kinds[7] = {
		"", "@interpolate(linear)", "@interpolate(flat)", "@interpolate(perspective, centroid)",
		"@interpolate(linear, centroid)", "@interpolate(perspective, sample)", "@interpolate(linear, sample)"
	};
	static const uint32_t firsts[3] = { 0U, 3U, 5U };
	static const uint32_t lasts[3] = { 3U, 5U, 7U };
	static const char *integers =
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) a: i32,\n"
		"  @location(1) @interpolate(flat, either) b: u32, @location(2) @interpolate(flat) c: vec2i,\n"
		"  @location(3) @interpolate(flat) d: vec3u }\n"
		"@vertex fn vs(@location(0) p: vec4f) -> V { return V(p, i32(), u32(), vec2i(), vec3u()); }\n"
		"@fragment fn fs(v: V) -> @location(0) vec4f { _ = v.a; _ = v.b; _ = v.c; _ = v.d; return v.position; }\n";
	char source[4096];
	char name[64];
	size_t length;
	uint32_t type;
	uint32_t kind;
	uint32_t group;

	/* One module per type and group; the group with Sample the shared parser does not take. */
	for (type = 0U; type < 4U; type++) {
		for (group = 0U; group < 3U; group++) {
			length = (size_t)snprintf(source, sizeof(source), "struct V { @builtin(position) position: vec4f");
			for (kind = firsts[group]; kind < lasts[group]; kind++)
				length += (size_t)snprintf(source + length, sizeof(source) - length, ", @location(%u) %s a%u: %s", kind, kinds[kind], kind, types[type]);
			length += (size_t)snprintf(source + length, sizeof(source) - length, " }\n@vertex fn vs(@location(0) p: vec4f) -> V { return V(p");
			for (kind = firsts[group]; kind < lasts[group]; kind++)
				length += (size_t)snprintf(source + length, sizeof(source) - length, ", %s()", types[type]);
			length += (size_t)snprintf(source + length, sizeof(source) - length, "); }\n@fragment fn fs(v: V) -> @location(0) vec4f {");
			for (kind = firsts[group]; kind < lasts[group]; kind++)
				length += (size_t)snprintf(source + length, sizeof(source) - length, " _ = v.a%u;", kind);
			(void)snprintf(source + length, sizeof(source) - length, " return v.position; }\n");
			(void)snprintf(name, sizeof(name), "interpolate-%u-%u-vs", type, group);
			(void)emit_only(name, source, "vs");
			(void)snprintf(name, sizeof(name), "interpolate-%u-%u-fs", type, group);
			if (group == 2U)
				emit_driver_refuses_by(EMIT_DRIVER_COMMON, "decoration that is not interpreted");
			(void)emit_only(name, source, "fs");
		}
	}

	/* The integers. */
	(void)emit_only("interpolate-integers-vs", integers, "vs");
	(void)emit_only("interpolate-integers-fs", integers, "fs");
}

/* vertex_index and instance_index in a drawing: the first vertex of each triangle, instance 0. */
static void
core_builtins(void)
{
	static const char *source =
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) i: u32,\n"
		"  @location(1) @interpolate(flat) n: u32 }\n"
		"@vertex fn vs(@location(0) p: vec2f, @builtin(vertex_index) i: u32, @builtin(instance_index) n: u32) -> V {\n"
		"  return V(vec4f(p, 0.0, 1.0), i, n);\n"
		"}\n"
		"@fragment fn fs(v: V) -> @location(0) vec4u { return vec4u(v.i, v.n, 7u, 1u); }\n";
	static const uint32_t below[4] = { 0U, 0U, 7U, 1U };
	static const uint32_t above[4] = { 3U, 0U, 7U, 1U };
	struct emit_picture picture;
	struct emit_input input;
	int drawn;

	/* The two triangles of the quad. */
	core_picture(&picture, core_quad, 6U, &input, 1U, VK_FORMAT_R32G32B32A32_UINT);
	drawn = emit_draw("vertex-index", source, &picture);
	if (drawn)
		core_pixels("vertex-index pixels", &picture, below, above);
}

/* The fragment's built-in values: position, front_facing, frag_depth, sample_index and sample_mask. */
static void
core_fragment_builtins(void)
{
	static const char *position =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) @invariant vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(position) at: vec4f) -> @location(0) vec4f { return at; }\n";
	static const char *depth =
		"struct O { @location(0) c: vec4f, @builtin(frag_depth) d: f32 }\n"
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(front_facing) f: bool) -> O { _ = f; return O(vec4f(0.0, 1.0, 0.0, 1.0), 0.5); }\n";
	static const char *sample_index =
		"@fragment fn fs(@builtin(sample_index) s: u32) -> @location(0) vec4u { return vec4u(s); }\n";
	static const char *mask_input =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs(@builtin(sample_mask) m: u32) -> @location(0) vec4u { return vec4u(m, 0u, 0u, 1u); }\n";
	static const char *mask_output =
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) keep: u32 }\n"
		"struct O { @location(0) c: vec4f, @builtin(sample_mask) m: u32 }\n"
		"@vertex fn vs(@location(0) p: vec2f, @location(1) keep: u32) -> V { return V(vec4f(p, 0.0, 1.0), keep); }\n"
		"@fragment fn fs(v: V) -> O { return O(vec4f(0.0, 1.0, 0.0, 1.0), v.keep); }\n";
	static const uint32_t keeps[6] = { 0U, 0U, 0U, 1U, 1U, 1U };
	static const uint32_t covered[4] = { 1U, 0U, 0U, 1U };
	static const uint32_t green[4] = { CORE_GREEN, 0U, 0U, 0U };
	static const uint32_t cleared[4] = { 0U, 0U, 0U, 0U };
	struct emit_picture picture;
	struct emit_input inputs[2];
	char detail[CORE_TEXT];
	float values[4];
	uint32_t row;
	uint32_t column;
	int drawn;

	/* FragCoord: the pixel's centre from the upper left, depth 0 and 1 / w = 1. */
	core_picture(&picture, core_full, 3U, inputs, 1U, VK_FORMAT_R32G32B32A32_SFLOAT);
	drawn = emit_draw("frag-coord", position, &picture);
	for (row = 0U; drawn && row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			memcpy(values, &picture.pixels[(row * 16U + column) * 4U], sizeof(values));
			if (values[0] == (float)column + 0.5f && values[1] == (float)row + 0.5f && values[2] == 0.0f && values[3] == 1.0f)
				continue;
			(void)snprintf(detail, sizeof(detail), "row %u column %u is %g %g %g %g", row, column, (double)values[0], (double)values[1], (double)values[2], (double)values[3]);
			emit_check("frag-coord pixels", 0, detail);
			drawn = 0;
			break;
		}
	}
	if (drawn)
		emit_check("frag-coord pixels", 1, "");

	/* front_facing read and frag_depth written; the picture has no depth, and the colour is drawn. */
	core_picture(&picture, core_full, 3U, inputs, 1U, 0U);
	drawn = emit_draw("frag-depth", depth, &picture);
	if (drawn)
		emit_check("frag-depth pixels", picture.pixels[0] == CORE_GREEN && picture.pixels[255] == CORE_GREEN, "not green");

	/* sample_index, which the shared parser's drivers without the sample id refuse. */
	emit_driver_refuses_by(EMIT_DRIVER_COMMON, CORE_NO_INPUT);
	(void)emit_only("sample-index", sample_index, "fs");

	/* sample_mask read: the one sample of the pixel is covered; VideoCore and PowerVR do not take the input. */
	core_picture(&picture, core_full, 3U, inputs, 1U, VK_FORMAT_R32G32B32A32_UINT);
	emit_driver_refuses_by("VideoCore", CORE_NO_INPUT);
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	drawn = emit_draw("sample-mask-input", mask_input, &picture);
	if (drawn)
		core_pixels("sample-mask-input pixels", &picture, covered, covered);

	/* sample_mask written: 0 keeps nothing, 1 keeps the sample; VideoCore does not take the output. */
	core_picture(&picture, core_quad, 6U, inputs, 2U, 0U);
	emit_driver_refuses_by("VideoCore", CORE_NO_OUTPUT);
	inputs[1].format = VK_FORMAT_R32_UINT;
	inputs[1].stride = 4U;
	inputs[1].data = keeps;
	drawn = emit_draw("sample-mask-output", mask_output, &picture);
	if (drawn)
		core_pixels("sample-mask-output pixels", &picture, cleared, green);
}

/* Each compute built-in value, and the workgroup's size. */
static void
core_compute_builtins(void)
{
	static const char *sources[5] = {
		"@compute @workgroup_size(2, 3) fn main(@builtin(local_invocation_id) a: vec3u) { _ = a.x; }\n",
		"@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) a: u32) { _ = a * 2u; }\n",
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) a: vec3u) { _ = a + vec3u(1u); }\n",
		"@compute @workgroup_size(1, 1, 2) fn main(@builtin(workgroup_id) a: vec3u) { _ = a.zyx; }\n",
		"@compute @workgroup_size(1) fn main(@builtin(num_workgroups) a: vec3u) { _ = a.y; }\n"
	};
	struct wgsl_emitted emitted;
	char name[64];
	uint32_t index;
	int ready;

	/* Each entry translates and is valid. */
	for (index = 0U; index < 5U; index++) {
		(void)snprintf(name, sizeof(name), "compute-builtin-%u", index);
		(void)emit_only(name, sources[index], "main");
	}

	/* The sizes not written are 1. */
	ready = emit_words("compute-size", sources[0], "main", 0U, &emitted);
	if (ready)
		emit_check("compute-size", emitted.size[0] == 2U && emitted.size[1] == 3U && emitted.size[2] == 1U, "the size is not 2, 3, 1");
	wgsl_emitted_release(&emitted);
}

/* Constants of every type, bit for bit in the module. */
static void
core_constants(void)
{
	static const char *source =
		"struct S { c: vec2f, d: u32 }\n"
		"struct T { a: i32, b: S }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let a = true; let b = false;\n"
		"  let c = 2147483647i; const low = -2147483647i - 1i; let d = low;\n"
		"  let e = 4294967295u;\n"
		"  let f = -0.0f; let g = 0x1p-149f; let h = -0x1p-149f;\n"
		"  let i = vec3f(1.0, -0.0, 0x1p-149f);\n"
		"  let j = mat2x2f(1.0, 2.0, 3.0, 4.0);\n"
		"  let k = array<i32, 3>(1, 2147483647, -1);\n"
		"  let l = vec4f(); let m = array<u32, 4>(); let n = S();\n"
		"  let o = T(5, S(vec2f(0.0, 1.0), 7u));\n"
		"  let p = array<vec2f, 2>(vec2f(), vec2f(1.0));\n"
		"}\n";
	static const char *expected[] = {
		"T", "F", "i7fffffff", "i80000000", "uffffffff", "f80000000", "f00000001", "f80000001",
		"{f3f800000,f80000000,f00000001}",
		"{{f3f800000,f40000000},{f40400000,f40800000}}",
		"{i00000001,i7fffffff,iffffffff}",
		"0:v4f", "0:a[u;u00000004]", "0:{v2f,u}",
		"{i00000005,{{f00000000,f3f800000},u00000007}}",
		"{0:v2f,{f3f800000,f3f800000}}"
	};
	struct wgsl_emitted emitted;
	char name[64];
	size_t index;
	int ready;
	int found;

	/* The module, read by the drivers. */
	(void)emit_only("constants", source, "main");
	ready = emit_words("constants-words", source, "main", 0U, &emitted);
	if (!ready)
		return;

	/* Each expected constant is there. */
	for (index = 0U; index < sizeof(expected) / sizeof(expected[0]); index++) {
		found = core_has_constant(emitted.words, emitted.count, expected[index]);
		(void)snprintf(name, sizeof(name), "constant %zu", index);
		emit_check(name, found, expected[index]);
	}
	wgsl_emitted_release(&emitted);
}

/*
 * Writes each type and constant of a module as a text in core_texts: a scalar
 * type b, i, u or f, vN and the component, mN[column], a[element;length] and
 * {members}; a constant T, F, its type and bits, {parts}, or 0: and the type
 * of a null.  Returns 0 for a module with too many ids.
 */
static int
core_texts_read(
	const uint32_t *words,
	size_t count)
{
	const uint32_t *word;
	char made[CORE_TEXT * 4U];
	size_t at;
	uint32_t length;
	uint32_t opcode;
	uint32_t id;

	/* The module's ids fit the table. */
	memset(core_texts, 0, sizeof(core_texts));
	if (count < 5U || words[3] > CORE_IDS)
		return 0;

	/* Each instruction after the header; a text is made apart, then kept at its id. */
	for (at = 5U; at < count; at += length) {
		word = &words[at];
		length = word[0] >> 16;
		opcode = word[0] & 0xffffU;
		if (length == 0U || at + length > count)
			return 0;
		made[0] = '\0';
		id = 0U;
		switch (opcode) {
		case 20U:
			id = word[1];
			(void)strcpy(made, "b");
			break;
		case 21U:
			id = word[1];
			(void)strcpy(made, word[3] != 0U ? "i" : "u");
			break;
		case 22U:
			id = word[1];
			(void)strcpy(made, "f");
			break;
		case 23U:
			id = word[1];
			(void)snprintf(made, sizeof(made), "v%u%s", word[3], core_texts[word[2]]);
			break;
		case 24U:
			id = word[1];
			(void)snprintf(made, sizeof(made), "m%u[%s]", word[3], core_texts[word[2]]);
			break;
		case 28U:
			id = word[1];
			(void)snprintf(made, sizeof(made), "a[%s;%s]", core_texts[word[2]], core_texts[word[3]]);
			break;
		case 30U:
			id = word[1];
			core_text_join(made, sizeof(made), &word[2], length - 2U);
			break;
		case 41U:
			id = word[2];
			(void)strcpy(made, "T");
			break;
		case 42U:
			id = word[2];
			(void)strcpy(made, "F");
			break;
		case 43U:
			id = word[2];
			(void)snprintf(made, sizeof(made), "%s%08x", core_texts[word[1]], word[3]);
			break;
		case 44U:
			id = word[2];
			core_text_join(made, sizeof(made), &word[3], length - 3U);
			break;
		case 46U:
			id = word[2];
			(void)snprintf(made, sizeof(made), "0:%s", core_texts[word[1]]);
			break;
		default:
			break;
		}
		if (id != 0U && id < CORE_IDS) {
			made[CORE_TEXT - 1U] = '\0';
			(void)strcpy(core_texts[id], made);
		}
	}

	/* Succeeded: the texts. */
	return 1;
}

/* Joins the texts of ids with commas between braces; a long one is cut. */
static void
core_text_join(
	char *text,
	size_t size,
	const uint32_t *ids,
	size_t count)
{
	size_t length;
	size_t index;

	/* Each id's text in turn. */
	length = (size_t)snprintf(text, size, "{");
	for (index = 0U; index < count && length < size; index++) {
		if (index != 0U)
			length += (size_t)snprintf(text + length, size - length, ",");
		if (length < size && ids[index] < CORE_IDS)
			length += (size_t)snprintf(text + length, size - length, "%s", core_texts[ids[index]]);
	}
	if (length < size)
		(void)snprintf(text + length, size - length, "}");
}

/* Whether a module has a constant of this text. */
static int
core_has_constant(
	const uint32_t *words,
	size_t count,
	const char *text)
{
	uint32_t index;
	int read;
	int differs;

	/* The module's texts, then one that matches. */
	read = core_texts_read(words, count);
	if (!read)
		return 0;
	for (index = 0U; index < CORE_IDS; index++) {
		differs = strcmp(core_texts[index], text);
		if (differs == 0)
			return 1;
	}

	/* Not there. */
	return 0;
}

/* The expressions, run on the device with values from the vertex buffer. */
static void
core_values(void)
{
	static const float a[4] = { 1.5f, 2.0f, -3.0f, 8.0f };
	static const float b[4] = { 0.5f, 4.0f, 2.0f, -2.0f };
	static const uint32_t c[4] = { 0xffffffffU, 7U, 100000U, 5U };
	static const uint32_t d[4] = { 2U, 9U, 100000U, 0U };
	static const uint32_t g[4] = { 0x80000000U, 5U, 0xfffffff9U, 65536U };
	static const uint32_t h[4] = { 1U, 0xfffffffdU, 2U, 65536U };
	/* 2, -2, -6, -4 */
	static const uint32_t sums[4] = { 0x40000000U, 0xc0000000U, 0xc0c00000U, 0xc0800000U };
	/* -2, -3, 7, -15 */
	static const uint32_t negated[4] = { 0xc0000000U, 0xc0400000U, 0x40e00000U, 0xc1700000U };
	/* -4, 1, 0.5, 3 */
	static const uint32_t swizzled[4] = { 0xc0800000U, 0x3f800000U, 0x3f000000U, 0x40400000U };
	/* 8, 2, 4, 16 */
	static const uint32_t divided[4] = { 0x41000000U, 0x40000000U, 0x40800000U, 0x41800000U };
	/* 4, 2, 1.5, 1 */
	static const uint32_t members[4] = { 0x40800000U, 0x40000000U, 0x3fc00000U, 0x3f800000U };
	/* 1, -2, 10000000000 mod 2^32, 15 */
	static const uint32_t unsigned_first[4] = { 1U, 0xfffffffeU, 1410065408U, 15U };
	static const uint32_t unsigned_second[4] = { 0xfffffffeU, 14U, 15U, 0xffffffffU };
	static const uint32_t signed_first[4] = { 0x80000000U, 8U, 0xfffffff2U, 0U };
	/* -(a + b) * 2 of (0x80000001, 2, -5, 131072) */
	static const uint32_t signed_second[4] = { 0xfffffffeU, 0xfffffffcU, 10U, 0xfffc0000U };

	/* f32. */
	core_value("f32-arithmetic", "vec4f", VK_FORMAT_R32G32B32A32_SFLOAT,
		"let s = a + b; let d = a - b; return vec4f(s.x, d.y, (a * b).z, a.w / b.w);", a, b, sums);
	core_value("f32-negate", "vec4f", VK_FORMAT_R32G32B32A32_SFLOAT,
		"return (-a) * 2.0 + vec4f(1.0);", a, b, negated);
	core_value("f32-swizzle", "vec4f", VK_FORMAT_R32G32B32A32_SFLOAT,
		"return vec4f(a.zyx, b[1]) - 1.0;", a, b, swizzled);
	core_value("f32-const", "vec4f", VK_FORMAT_R32G32B32A32_SFLOAT,
		"const k = 4.0; const_assert k > 2.0; let t = vec4f(a.ga, k, 1.0); _ = b.x; return 16.0 / vec4f(t);", a, b, divided);
	core_value("f32-struct", "vec4f", VK_FORMAT_R32G32B32A32_SFLOAT,
		"let q = P(a.x, b.yz); { let r = vec4f(q.y, q.x, 1.0); return r; }", a, b, members);

	/* u32 wraps. */
	core_value("u32-arithmetic", "vec4u", VK_FORMAT_R32G32B32A32_UINT,
		"return vec4u(a.x + b.x, a.y - b.y, a.z * b.z, a.w * 3u);", c, d, unsigned_first);
	core_value("u32-mixed", "vec4u", VK_FORMAT_R32G32B32A32_UINT,
		"let w = a.xy * 2u; return vec4u(w, w.y + 1u, a.x);", c, d, unsigned_second);

	/* i32 wraps, and the negation of the smallest is itself. */
	core_value("i32-arithmetic", "vec4i", VK_FORMAT_R32G32B32A32_SINT,
		"return vec4i(-a.x, a.y - b.y, a.z * b.z, a.w * b.w);", g, h, signed_first);
	core_value("i32-negate", "vec4i", VK_FORMAT_R32G32B32A32_SINT,
		"return -(a + b) * 2;", g, h, signed_second);
}

/* One drawing whose fragment computes body from a and b, the same at every vertex. */
static void
core_value(
	const char *name,
	const char *type,
	uint32_t format,
	const char *body,
	const void *a,
	const void *b,
	const uint32_t expected[4])
{
	struct emit_picture picture;
	struct emit_input inputs[3];
	char source[2048];
	uint32_t values[2][12];
	uint32_t vertex;
	int drawn;

	/* The values repeated at the three vertices. */
	for (vertex = 0U; vertex < 3U; vertex++) {
		memcpy(&values[0][vertex * 4U], a, 16U);
		memcpy(&values[1][vertex * 4U], b, 16U);
	}

	/* The values flat to the fragment, which computes the body. */
	(void)snprintf(source, sizeof(source),
		"struct P { x: f32, y: vec2f }\n"
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) a: %s, @location(1) @interpolate(flat) b: %s }\n"
		"@vertex fn vs(@location(0) p: vec2f, @location(1) a: %s, @location(2) b: %s) -> V { return V(vec4f(p, 0.0, 1.0), a, b); }\n"
		"@fragment fn fs(v: V) -> @location(0) %s { let a = v.a; let b = v.b; %s }\n",
		type, type, type, type, type, body);
	core_picture(&picture, core_full, 3U, inputs, 3U, format);
	inputs[1].format = format;
	inputs[1].stride = 16U;
	inputs[1].data = values[0];
	inputs[2].format = format;
	inputs[2].stride = 16U;
	inputs[2].data = values[1];
	drawn = emit_draw(name, source, &picture);
	if (drawn)
		core_pixels(name, &picture, expected, expected);
}

/* Shapes of entry points: none of a result or parameters, structures and parameters mixed, a structure in and out. */
static void
core_shapes(void)
{
	static const char *no_result = "@fragment fn fs(@location(0) c: vec4f) { _ = c; }\n";
	static const char *no_parameter = "@vertex fn vs() -> @builtin(position) vec4f { return vec4f(); }\n";
	static const char *mixed =
		"struct V { @builtin(position) p: vec4f, @location(0) c: vec4f }\n"
		"@fragment fn fs(v: V, @builtin(front_facing) f: bool, @location(1) w: f32) -> @location(0) vec4f { _ = f; return v.c * w + v.p; }\n";
	static const char *both =
		"struct V { @location(0) a: vec4f, @location(1) @interpolate(flat) b: u32 }\n"
		"@fragment fn fs(v: V) -> V { return v; }\n";
	static const uint32_t words[2] = { 1U, 2U };
	static const uint32_t zeros[2] = { 0U, 0U };
	static const float zero_values[2] = { 0.0f, 0.0f };

	/* Each shape translates and is valid. */
	(void)emit_only("no-result", no_result, "fs");
	(void)emit_only("no-parameter", no_parameter, "vs");
	(void)emit_only("mixed-parameters", mixed, "fs");
	(void)emit_only("structure-in-and-out", both, "fs");

	/* A compute entry runs and writes nothing it was not told to. */
	emit_run("run-nothing", "@compute @workgroup_size(1) fn main() { let a = 1u; _ = a * 2u; }\n", words, 2U, zeros, 2U);
	emit_run_near("run-nothing-near", "@compute @workgroup_size(1) fn main() { let a = 1.0; _ = a * 2.0; }\n", words, 2U, zero_values, 2U, 1e-6f);
}

/* A point drawn with the size the translation writes: the one pixel it covers. */
static void
core_points(void)
{
	static const char *source =
		"@vertex fn vs(@location(0) p: vec2f) -> @builtin(position) vec4f { return vec4f(p, 0.0, 1.0); }\n"
		"@fragment fn fs() -> @location(0) vec4f { return vec4f(0.0, 1.0, 0.0, 1.0); }\n";
	static const float position[2] = { -0.5625f, 0.6875f };
	struct emit_picture picture;
	struct emit_input input;
	uint32_t index;
	uint32_t expected;
	int drawn;
	int same;

	/* The point at the centre of column 3, row 2. */
	core_picture(&picture, position, 1U, &input, 1U, 0U);
	picture.points = 1U;
	drawn = emit_draw("points", source, &picture);
	if (!drawn)
		return;
	same = 1;
	for (index = 0U; index < 256U; index++) {
		expected = 0U;
		if (index == 2U * 16U + 3U)
			expected = CORE_GREEN;
		if (picture.pixels[index] != expected)
			same = 0;
	}
	emit_check("points pixels", same, "not the one pixel");
}

/* The highest expression in the deepest blocks, translated on a 1 MiB stack. */
static void
core_heights(void)
{
	struct core_thread deep;
	struct wgsl_module *module;
	struct wgsl_error error;
	pthread_attr_t attributes;
	pthread_t thread;
	size_t length;
	uint32_t terms;
	uint32_t index;
	uint32_t blocks;
	int status;

	/* 512 terms make an expression higher than the reader keeps; 511 do not. */
	for (terms = 511U; terms <= 512U; terms++) {
		length = (size_t)snprintf(core_source, sizeof(core_source), "@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f {");
		for (blocks = 0U; blocks < 120U; blocks++)
			length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, "{");
		length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, " let v = p.x");
		for (index = 1U; index < terms; index++)
			length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, " + p.x");
		length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, "; return vec4f(v);");
		for (blocks = 0U; blocks < 120U; blocks++)
			length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, "}");
		(void)snprintf(core_source + length, sizeof(core_source) - length, "}");
		module = NULL;
		status = wgsl_module_read(core_source, strlen(core_source), &module, &error);
		wgsl_module_free(module);
		if (terms == 512U) {
			emit_check("height-512-is-the-reader-bound", status != 0, "read");
			continue;
		}

		/* The 511 terms translate on the small stack. */
		memset(&deep, 0, sizeof(deep));
		deep.source = core_source;
		(void)pthread_attr_init(&attributes);
		(void)pthread_attr_setstacksize(&attributes, CORE_STACK);
		status = pthread_create(&thread, &attributes, core_translate_deep, &deep);
		(void)pthread_attr_destroy(&attributes);
		emit_check("deep thread", status == 0, "not started");
		if (status != 0)
			continue;
		(void)pthread_join(thread, NULL);
		if (deep.ready)
			(void)emit_module("deep", deep.emitted.words, deep.emitted.count, EMIT_STAGE_FRAGMENT);
		wgsl_emitted_release(&deep.emitted);
	}
}

/* Translates the deep source on the thread it is started on. */
static void *
core_translate_deep(
	void *argument)
{
	struct core_thread *deep;

	/* The translation alone; the drivers read it on the test's own stack. */
	deep = argument;
	deep->ready = emit_words("deep-translation", deep->source, "fs", 0U, &deep->emitted);

	/* Nothing to give back. */
	return NULL;
}

/* A structure of as many members as a structure may have, put together and read back on the device. */
static void
core_members(void)
{
	static const float positions[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	static const float ones[3] = { 1.0f, 1.0f, 1.0f };
	/* x, x + 511, x + 1022 and 1 with x = 1. */
	static const uint32_t expected[4] = { 0x3f800000U, 0x44000000U, 0x447fc000U, 0x3f800000U };
	struct emit_picture picture;
	struct emit_input inputs[2];
	size_t length;
	uint32_t index;
	int drawn;

	/* The structure, and each member x and its number. */
	length = (size_t)snprintf(core_source, sizeof(core_source), "struct S {");
	for (index = 0U; index < CORE_MEMBERS; index++)
		length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, " m%u: f32,", index);
	length += (size_t)snprintf(core_source + length, sizeof(core_source) - length,
		" }\n"
		"struct V { @builtin(position) position: vec4f, @location(0) @interpolate(flat) x: f32 }\n"
		"@vertex fn vs(@location(0) p: vec2f, @location(1) x: f32) -> V { return V(vec4f(p, 0.0, 1.0), x); }\n"
		"@fragment fn fs(v: V) -> @location(0) vec4f { let x = v.x; let s = S(x");
	for (index = 1U; index < CORE_MEMBERS; index++)
		length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, ", x + %u.0", index);
	(void)snprintf(core_source + length, sizeof(core_source) - length, "); return vec4f(s.m0, s.m511, s.m1022, 1.0); }\n");

	/* Drawn: the members are the ones put in. */
	core_picture(&picture, positions, 3U, inputs, 2U, VK_FORMAT_R32G32B32A32_SFLOAT);
	inputs[1].format = VK_FORMAT_R32_SFLOAT;
	inputs[1].stride = 4U;
	inputs[1].data = ones;
	emit_driver_refuses_by(EMIT_DRIVER_COMMON, CORE_TOO_WIDE);
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	drawn = emit_draw("members", core_source, &picture);
	if (drawn)
		core_pixels("members pixels", &picture, expected, expected);
}

/* More ids than a module may have: refused, within 2 seconds. */
static void
core_ids(void)
{
	size_t length;
	uint32_t index;
	double seconds;

	/* Each statement takes three ids. */
	length = (size_t)snprintf(core_source, sizeof(core_source), "@fragment fn fs(@location(0) p: vec4f) {\n");
	for (index = 0U; index < CORE_ID_STATEMENTS; index++)
		length += (size_t)snprintf(core_source + length, sizeof(core_source) - length, "_=p.x+p.x;\n");
	(void)snprintf(core_source + length, sizeof(core_source) - length, "}\n");
	emit_refused("too-many-ids", core_source, ENOTSUP, WGSL_EMIT_LARGE);
	seconds = emit_seconds();
	printf("too-many-ids: refused in %.3f s\n", seconds);
	emit_check("too-many-ids time", seconds < 2.0, "takes too long");
}

/* What the later parts of the translator will do is refused, not translated wrong. */
static void
core_refusals(void)
{
	static const char *sources[12] = {
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { var v = p; return v; }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { if p.x > 0.0 { return p; } return p; }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { loop { break; } return p; }\n",
		"fn f(a: f32) -> f32 { return a; }\n@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return vec4f(f(p.x)); }\n",
		"override o: f32 = 1.0;\n@fragment fn fs() -> @location(0) vec4f { return vec4f(o); }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return vec4f(f32(i32(p.x))); }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return abs(p); }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { let m = mat2x2f(p.x, p.y, p.z, p.w); return p; }\n",
		"@fragment fn fs(@builtin(front_facing) f: bool) -> @location(0) vec4f { let n = !f; return vec4f(); }\n",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { return p % 2.0; }\n",
		"@fragment fn fs(@location(0) @interpolate(flat) i: i32) -> @location(0) vec4f { let h = i / 2; return vec4f(); }\n",
		"override n: u32 = 4u;\n@compute @workgroup_size(n) fn main() {}\n"
	};
	char name[64];
	uint32_t index;

	/* Each with the text that says so. */
	for (index = 0U; index < 12U; index++) {
		(void)snprintf(name, sizeof(name), "later-%u", index);
		emit_refused(name, sources[index], ENOTSUP, WGSL_EMIT_LATER);
	}
}

/* A picture of vertices whose first attribute is a vec2 position at location 0; the others are the caller's. */
static void
core_picture(
	struct emit_picture *picture,
	const float *positions,
	uint32_t vertices,
	struct emit_input *inputs,
	uint32_t input_count,
	uint32_t format)
{
	uint32_t index;

	/* The positions, and the other locations in order. */
	memset(picture, 0, sizeof(*picture));
	memset(inputs, 0, (size_t)input_count * sizeof(*inputs));
	inputs[0].location = 0U;
	inputs[0].format = VK_FORMAT_R32G32_SFLOAT;
	inputs[0].stride = 8U;
	inputs[0].data = positions;
	for (index = 1U; index < input_count; index++)
		inputs[index].location = index;
	picture->inputs = inputs;
	picture->input_count = input_count;
	picture->vertices = vertices;
	picture->format = format;
}

/* Compares each pixel off the diagonal with the words of its half: column < row is below it. */
static void
core_pixels(
	const char *name,
	const struct emit_picture *picture,
	const uint32_t expected_below[4],
	const uint32_t expected_above[4])
{
	const uint32_t *expected;
	const uint32_t *pixel;
	char detail[CORE_TEXT];
	uint32_t row;
	uint32_t column;
	uint32_t words;
	uint32_t index;

	/* RGBA8 is one word a pixel, the others four. */
	words = 4U;
	if (picture->format == 0U)
		words = 1U;

	/* Every pixel off the diagonal, which either triangle may take. */
	for (row = 0U; row < 16U; row++) {
		for (column = 0U; column < 16U; column++) {
			if (row == column)
				continue;
			expected = expected_above;
			if (column < row)
				expected = expected_below;
			pixel = &picture->pixels[(row * 16U + column) * words];
			for (index = 0U; index < words; index++) {
				if (pixel[index] == expected[index])
					continue;
				(void)snprintf(detail, sizeof(detail), "row %u column %u word %u is %08x, not %08x", row, column, index, pixel[index], expected[index]);
				emit_check(name, 0, detail);
				return;
			}
		}
	}
	emit_check(name, 1, "");
}
