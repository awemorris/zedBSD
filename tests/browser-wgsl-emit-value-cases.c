/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's whole values: structures, arrays and matrices
 * read and written whole, a uniform buffer's matrices of two rows, the
 * constructors of matrices, arrays and structures, bitcast and the parts of a
 * value picked at run time.  Every offset and every expected value is worked
 * out from the specification by hand.
 */

#include "browser-wgsl-emit-host-test.h"

#include "wgsl/emit-internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The words of the structure of every shape, as a storage and as a uniform buffer. */
#define VALUE_ALL_WORDS		148U

/* The words a member may not be written to hold, before the run. */
#define VALUE_SENTINEL		0xdeadbeefU

/* The words of the uniform buffers of the opened matrices. */
#define VALUE_OPENED_WORDS	48U

/* The words of the structure of the casts' outputs. */
#define VALUE_CAST_WORDS	80U

/* The bytes of a source a case builds. */
#define VALUE_SOURCE		32768U

/* A run of words a member of the structure of every shape holds. */
struct value_run {
	uint32_t first;
	uint32_t count;
};

static void value_begin(void);
static void value_append(const char *format, ...);
static uint32_t value_bits(float value);
static void value_resource(struct emit_resource *resource, int kind, uint32_t binding, void *data, size_t size);
static int value_dispatch(const char *name, const char *source, struct emit_resource *resources, uint32_t count);
static void value_words(const char *name, const uint32_t *got, const uint32_t *want, uint32_t count);
static void value_copies(void);
static void value_opened(void);
static void value_matrices(void);
static void value_composites(void);
static void value_casts(void);
static void value_overlap(void);
static void value_dynamic(void);
static void value_large(void);
static void value_translated(void);
static void value_refused_by_powervr(void);
static void value_powervr_unsupported(const char *name);
static void value_matrix_shapes(uint32_t columns);

/* The source a case builds, and how long it is. */
static char value_text[VALUE_SOURCE];
static size_t value_length;

/*
 * Tries the whole values, the uniform matrices of two rows, the constructors
 * and bitcast.
 */
void
emit_value_cases(void)
{
	/* Whole structures, arrays and matrices between buffers, and the opened matrices of a uniform buffer. */
	value_copies();
	value_opened();

	/* The values put together, and bitcast. */
	value_matrices();
	value_composites();
	value_casts();

	/* A value read before it is written, and parts picked at run time. */
	value_overlap();
	value_dynamic();

	/* What is too large, and what the earlier parts refused. */
	value_large();
	value_translated();
}

/* Starts a new source. */
static void
value_begin(void)
{
	/* Nothing yet. */
	value_length = 0U;
	value_text[0] = '\0';
}

/* Adds text to the source. */
static void
value_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(value_text + value_length, sizeof(value_text) - value_length, format, arguments);
	va_end(arguments);
	if (made > 0)
		value_length += (size_t)made;
}

/* The bits of a float. */
static uint32_t
value_bits(
	float value)
{
	uint32_t bits;

	/* The float's representation. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* One buffer at a binding of set 0. */
static void
value_resource(
	struct emit_resource *resource,
	int kind,
	uint32_t binding,
	void *data,
	size_t size)
{
	/* The kind, the place and the memory. */
	memset(resource, 0, sizeof(*resource));
	resource->kind = kind;
	resource->binding = binding;
	resource->data = data;
	resource->size = size;
}

/* Translates "main", reads it with the drivers and runs one group over the buffers; 1 when the buffers hold the results. */
static int
value_dispatch(
	const char *name,
	const char *source,
	struct emit_resource *resources,
	uint32_t count)
{
	struct wgsl_emitted emitted;
	uint32_t groups[3];
	int complaints;
	int status;
	int ready;
	int device;

	/* The module, through the drivers. */
	ready = emit_words(name, source, "main", 0U, &emitted);
	if (!ready)
		return 0;
	ready = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!ready || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* One group, with no complaint of the validation layer. */
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, count, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether the buffers hold the results. */
	return status == 0;
}

/* Compares each word, naming the first that differs. */
static void
value_words(
	const char *name,
	const uint32_t *got,
	const uint32_t *want,
	uint32_t count)
{
	char detail[128];
	uint32_t index;

	/* Every word, so a write where none belongs is seen too. */
	for (index = 0U; index < count; index++) {
		if (got[index] == want[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, got[index], want[index]);
		emit_check(name, 0, detail);
		return;
	}
	emit_check(name, 1, "");
}

/*
 * The nine matrices, a nested structure, arrays of vectors, matrices and
 * structures, copied whole from a storage buffer through a variable and from a
 * uniform buffer: every word of a member arrives and no padding is written.
 */
static void
value_copies(void)
{
	static const char *source =
		"struct Inner { k: vec3f, m: mat3x2f, u: u32 }\n"
		"struct All { a: mat2x2f, b: mat2x3f, c: mat2x4f, d: mat3x2f, e: mat3x3f, f: mat3x4f, g: mat4x2f, h: mat4x3f,\n"
		"  i: mat4x4f, inner: Inner, arr: array<vec3f, 2>, mats: array<mat2x2f, 2>, inners: array<Inner, 2>, tail: u32 }\n"
		"@group(0) @binding(0) var<storage> s: All;\n"
		"@group(0) @binding(1) var<storage, read_write> d: All;\n"
		"@group(0) @binding(2) var<uniform> u: All;\n"
		"@group(0) @binding(3) var<storage, read_write> e: All;\n"
		"@compute @workgroup_size(1) fn main() { var v = s; d = v; e = u; }\n";
	static const struct value_run runs[] = {
		{ 0U, 4U }, { 4U, 3U }, { 8U, 3U }, { 12U, 4U }, { 16U, 4U }, { 20U, 6U },
		{ 28U, 3U }, { 32U, 3U }, { 36U, 3U }, { 40U, 4U }, { 44U, 4U }, { 48U, 4U },
		{ 52U, 8U }, { 60U, 3U }, { 64U, 3U }, { 68U, 3U }, { 72U, 3U }, { 76U, 16U },
		{ 92U, 3U }, { 96U, 6U }, { 102U, 1U }, { 104U, 3U }, { 108U, 3U }, { 112U, 8U },
		{ 120U, 3U }, { 124U, 6U }, { 130U, 1U }, { 132U, 3U }, { 136U, 6U }, { 142U, 1U },
		{ 144U, 1U }
	};
	struct emit_resource resources[4];
	uint32_t storage[VALUE_ALL_WORDS];
	uint32_t uniform[VALUE_ALL_WORDS];
	uint32_t from_storage[VALUE_ALL_WORDS];
	uint32_t from_uniform[VALUE_ALL_WORDS];
	uint32_t want_storage[VALUE_ALL_WORDS];
	uint32_t want_uniform[VALUE_ALL_WORDS];
	uint32_t index;
	uint32_t run;
	uint32_t word;
	int ran;

	/* A different value in every word of each source, and a sentinel in every word of each target. */
	for (index = 0U; index < VALUE_ALL_WORDS; index++) {
		storage[index] = value_bits((float)index + 1.0f);
		uniform[index] = value_bits((float)index + 1001.0f);
		from_storage[index] = VALUE_SENTINEL;
		from_uniform[index] = VALUE_SENTINEL;
		want_storage[index] = VALUE_SENTINEL;
		want_uniform[index] = VALUE_SENTINEL;
	}

	/* The members' words are the sources'; the others stay. */
	for (run = 0U; run < sizeof(runs) / sizeof(runs[0]); run++) {
		for (index = 0U; index < runs[run].count; index++) {
			word = runs[run].first + index;
			want_storage[word] = storage[word];
			want_uniform[word] = uniform[word];
		}
	}

	/* The run over the four buffers. */
	value_resource(&resources[0], EMIT_STORAGE, 0U, storage, sizeof(storage));
	value_resource(&resources[1], EMIT_STORAGE, 1U, from_storage, sizeof(from_storage));
	value_resource(&resources[2], EMIT_UNIFORM, 2U, uniform, sizeof(uniform));
	value_resource(&resources[3], EMIT_STORAGE, 3U, from_uniform, sizeof(from_uniform));
	value_refused_by_powervr();
	ran = value_dispatch("whole-copies", source, resources, 4U);
	value_powervr_unsupported("whole-copies");
	if (!ran)
		return;
	value_words("whole-copies storage", from_storage, want_storage, VALUE_ALL_WORDS);
	value_words("whole-copies uniform", from_uniform, want_uniform, VALUE_ALL_WORDS);
}

/*
 * A uniform buffer's matrices of two rows as members, elements of arrays and
 * whole stores, read whole, by column and by component, at constant and at
 * run-time indexes.  The words of the structure: x 0, a 2 (mat2x2f), b 6
 * (mat3x2f), c 12 (mat4x2f), arr 20 (two mat2x2f), arr4 28 (two mat4x2f),
 * y 44.  Each word holds its own number.
 */
static void
value_opened(void)
{
	/* Vectors of two, with the values of their components, and scalars with theirs. */
	static const struct {
		const char *expression;
		float x;
		float y;
	} vectors[] = {
		{ "u.a[1]", 4.0f, 5.0f },
		{ "u.a[i[0]]", 4.0f, 5.0f },
		{ "u.b[i[0]]", 10.0f, 11.0f },
		{ "u.c[i[5]]", 18.0f, 19.0f },
		{ "u.c[i[2]]", 18.0f, 19.0f },
		{ "u.a[i[4]]", 2.0f, 3.0f },
		{ "u.arr[i[1]][i[4]]", 24.0f, 25.0f },
		{ "u.arr4[i[3]][i[2]]", 42.0f, 43.0f },
		{ "m3[i[0]]", 104.0f, 105.0f },
		{ "m3[1]", 102.0f, 103.0f },
		{ "m2[i[1]][i[1]]", 206.0f, 207.0f },
		{ "m2[0][i[1]]", 202.0f, 203.0f },
		{ "u.c[i[1]].yx", 15.0f, 14.0f }
	};
	static const struct {
		const char *expression;
		float value;
	} scalars[] = {
		{ "u.b[1].y", 9.0f },
		{ "u.b[i[1]].x", 8.0f },
		{ "u.b[2][i[1]]", 11.0f },
		{ "u.b[i[0]][i[4]]", 10.0f },
		{ "u.c[i[5]][i[1]]", 19.0f },
		{ "u.arr4[i[4]][2].y", 33.0f },
		{ "(*p)[i[1]].y", 15.0f },
		{ "s.arr[1][1].y", 27.0f },
		{ "s.arr4[1][3].x", 42.0f },
		{ "s.y", 44.0f }
	};
	static const char *const names[] = {
		"a[0].x", "a[0].y", "a[1].x", "a[1].y",
		"b[0].x", "b[0].y", "b[1].x", "b[1].y", "b[2].x", "b[2].y",
		"c[0].x", "c[0].y", "c[1].x", "c[1].y", "c[2].x", "c[2].y", "c[3].x", "c[3].y",
		"e[0].x", "e[0].y", "e[1].x", "e[1].y",
		"w[0].x", "w[0].y", "w[1].x", "w[1].y", "w[2].x", "w[2].y"
	};
	static const float named[] = {
		2.0f, 3.0f, 4.0f, 5.0f,
		6.0f, 7.0f, 8.0f, 9.0f, 10.0f, 11.0f,
		12.0f, 13.0f, 14.0f, 15.0f, 16.0f, 17.0f, 18.0f, 19.0f,
		24.0f, 25.0f, 26.0f, 27.0f,
		100.0f, 101.0f, 102.0f, 103.0f, 104.0f, 105.0f
	};
	struct emit_resource resources[5];
	uint32_t uniform[VALUE_OPENED_WORDS];
	uint32_t three[8];
	uint32_t two[8];
	uint32_t indexes[6];
	uint32_t got[128];
	uint32_t want[128];
	uint32_t count;
	uint32_t index;
	uint32_t word;
	int ran;

	/* The buffers' words; the second whole store has two elements of 16 bytes. */
	for (index = 0U; index < VALUE_OPENED_WORDS; index++)
		uniform[index] = value_bits((float)index);
	memset(three, 0, sizeof(three));
	for (index = 0U; index < 6U; index++)
		three[index] = value_bits((float)index + 100.0f);
	for (index = 0U; index < 8U; index++)
		two[index] = value_bits((float)index + 200.0f);
	indexes[0] = 2U;
	indexes[1] = 1U;
	indexes[2] = 7U;
	indexes[3] = 0xffffffffU;
	indexes[4] = 0U;
	indexes[5] = 3U;

	/* The shader: the whole matrices, then each vector and scalar, one output word after another. */
	value_begin();
	value_append("struct U { x: f32, a: mat2x2f, b: mat3x2f, c: mat4x2f, arr: array<mat2x2f, 2>, arr4: array<mat4x2f, 2>, y: f32 }\n");
	value_append("@group(0) @binding(0) var<uniform> u: U;\n@group(0) @binding(1) var<uniform> m3: mat3x2f;\n");
	value_append("@group(0) @binding(2) var<uniform> m2: array<mat2x2f, 2>;\n@group(0) @binding(3) var<storage> i: array<u32>;\n");
	value_append("@group(0) @binding(4) var<storage, read_write> o: array<f32>;\n");
	value_append("@compute @workgroup_size(1) fn main() {\nlet s = u; let p = &u.c;\nlet a = u.a; let b = u.b; let c = u.c; let e = u.arr[i[1]]; let w = m3;\n");
	count = 0U;
	for (index = 0U; index < sizeof(named) / sizeof(named[0]); index++) {
		value_append("o[%u] = %s;\n", count, names[index]);
		want[count] = value_bits(named[index]);
		count++;
	}
	for (index = 0U; index < sizeof(vectors) / sizeof(vectors[0]); index++) {
		value_append("let v%u = %s; o[%u] = v%u.x; o[%u] = v%u.y;\n", index, vectors[index].expression, count, index, count + 1U, index);
		want[count] = value_bits(vectors[index].x);
		want[count + 1U] = value_bits(vectors[index].y);
		count += 2U;
	}
	for (index = 0U; index < sizeof(scalars) / sizeof(scalars[0]); index++) {
		value_append("o[%u] = %s;\n", count, scalars[index].expression);
		want[count] = value_bits(scalars[index].value);
		count++;
	}
	value_append("}\n");

	/* The run; a word past the last output stays zero. */
	memset(got, 0, sizeof(got));
	for (word = count; word < 128U; word++)
		want[word] = 0U;
	value_resource(&resources[0], EMIT_UNIFORM, 0U, uniform, sizeof(uniform));
	value_resource(&resources[1], EMIT_UNIFORM, 1U, three, sizeof(three));
	value_resource(&resources[2], EMIT_UNIFORM, 2U, two, sizeof(two));
	value_resource(&resources[3], EMIT_STORAGE, 3U, indexes, sizeof(indexes));
	value_resource(&resources[4], EMIT_STORAGE, 4U, got, sizeof(got));
	value_refused_by_powervr();
	ran = value_dispatch("opened-matrices", value_text, resources, 5U);
	value_powervr_unsupported("opened-matrices");
	if (ran)
		value_words("opened-matrices words", got, want, 128U);
}

/* PowerVR's compiler takes no value of more than 16 scalars, so it refuses a whole value of a larger type. */
static void
value_refused_by_powervr(void)
{
	/* For the next module alone. */
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
}

/* The refusal was for what PowerVR's compiler does not support, not for another failure. */
static void
value_powervr_unsupported(
	const char *name)
{
	char detail[64];
	int error;

	/* The compiler's own answer for that module. */
	error = emit_front_powervr_error();
	(void)snprintf(detail, sizeof(detail), "PowerVR answered %d for %s", error, name);
	emit_check("PowerVR refuses a whole value of more than 16 scalars", error == ENOTSUP, detail);
}

/* The matrices of every number of columns, each module with three shapes, which PowerVR's compiler can hold. */
static void
value_matrices(void)
{
	uint32_t columns;

	/* Two, three and four columns. */
	for (columns = 2U; columns <= 4U; columns++)
		value_matrix_shapes(columns);
}

/*
 * Each of the matrices of this many columns made from its components, from its
 * columns, from a matrix of its shape and, for the first, without a template
 * list: the column c, row r holds the component c * R + r.
 */
static void
value_matrix_shapes(
	uint32_t columns)
{
	static const char *const forms[3] = { "s", "v", "w" };
	uint32_t input[16];
	uint32_t rows;
	uint32_t column;
	uint32_t row;
	uint32_t form;
	uint32_t index;
	uint32_t count;
	uint32_t want[128];
	char name[64];

	/* The components 1, 2 and on. */
	for (index = 0U; index < 16U; index++)
		input[index] = value_bits((float)index + 1.0f);

	/* Every shape, made three ways, each component written in order. */
	value_begin();
	value_append("@group(0) @binding(0) var<storage> i: array<f32>;\n@group(0) @binding(1) var<storage, read_write> o: array<f32>;\n");
	value_append("@compute @workgroup_size(1) fn main() {\n");
	count = 0U;
	for (rows = 2U; rows <= 4U; rows++) {
		value_append("let s%u = mat%ux%uf(", rows, columns, rows);
		for (index = 0U; index < columns * rows; index++)
			value_append("%si[%u]", index == 0U ? "" : ", ", index);
		value_append(");\nlet v%u = mat%ux%uf(", rows, columns, rows);
		for (column = 0U; column < columns; column++) {
			value_append("%svec%uf(", column == 0U ? "" : ", ", rows);
			for (row = 0U; row < rows; row++)
				value_append("%si[%u]", row == 0U ? "" : ", ", column * rows + row);
			value_append(")");
		}
		value_append(");\nlet w%u = mat%ux%uf(s%u);\n", rows, columns, rows, rows);
		for (form = 0U; form < 3U; form++) {
			for (column = 0U; column < columns; column++) {
				for (row = 0U; row < rows; row++) {
					value_append("o[%u] = %s%u[%u][%u];\n", count, forms[form], rows, column, row);
					want[count] = value_bits((float)(column * rows + row + 1U));
					count++;
				}
			}
		}
	}
	if (columns == 2U) {
		value_append("let n = mat2x2(i[0], i[1], i[2], i[3]);\no[%u] = n[1].x; o[%u] = n[0].y;\n", count, count + 1U);
		want[count] = value_bits(3.0f);
		want[count + 1U] = value_bits(2.0f);
		count += 2U;
	}
	value_append("}\n");
	(void)snprintf(name, sizeof(name), "matrix-constructors-%u", columns);
	emit_run(name, value_text, input, 16U, want, count);
}

/* Arrays with and without their type, arrays of arrays and a structure, made from run-time values. */
static void
value_composites(void)
{
	static const char *source =
		"struct S { a: f32, v: vec2f, arr: array<f32, 4> }\n"
		"@group(0) @binding(0) var<storage> i: array<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> o: array<f32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let a = array<f32, 4>(i[0], i[1], i[2], i[3]);\n"
		"  let b = array(i[4], i[5]);\n"
		"  let n = array<array<vec2f, 2>, 2>(array(vec2f(i[0], i[1]), vec2f(i[2], i[3])), array(vec2f(i[4], i[5]), vec2f(i[6], i[7])));\n"
		"  let s = S(i[8], vec2f(i[9], i[10]), a);\n"
		"  o[0] = a[0]; o[1] = a[1]; o[2] = a[2]; o[3] = a[3]; o[4] = b[0]; o[5] = b[1];\n"
		"  o[6] = n[1][0].y; o[7] = n[0][1].x; o[8] = s.a; o[9] = s.v.y; o[10] = s.arr[3];\n"
		"}\n";
	static const float expected[11] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 6.0f, 3.0f, 9.0f, 11.0f, 4.0f };
	uint32_t input[12];
	uint32_t want[11];
	uint32_t index;

	/* The components 1, 2 and on. */
	for (index = 0U; index < 12U; index++)
		input[index] = value_bits((float)index + 1.0f);
	for (index = 0U; index < 11U; index++)
		want[index] = value_bits(expected[index]);
	emit_run("composites", source, input, 12U, want, 11U);
}

/*
 * The nine casts among i32, u32 and f32, and among their vectors, of the
 * values at their ends.  A float is never given the bits of a NaN or a
 * denormal, which a device may change.
 */
static void
value_casts(void)
{
	static const uint32_t integers[5] = { 0U, 1U, 0xffffffffU, 0x80000000U, 0x7fffffffU };
	static const uint32_t floats[9] = { 0U, 0x80000000U, 0x3f800000U, 0xbf800000U, 0x7f7fffffU, 0xff7fffffU, 0x00800000U, 0x7f800000U, 0xff800000U };
	static const char *const outputs[9] = { "a", "b", "c", "d", "e", "f", "g", "h", "j" };
	static const char *const sources[9] = { "n.ei", "n.ei", "n.i", "n.e", "n.e", "n.u", "n.f", "n.f", "n.f" };
	static const char *const targets[9] = { "i32", "u32", "f32", "i32", "u32", "f32", "i32", "u32", "f32" };
	static const uint32_t counts[9] = { 5U, 5U, 9U, 5U, 5U, 9U, 9U, 9U, 9U };
	static const uint32_t starts[9] = { 0U, 5U, 10U, 19U, 24U, 29U, 38U, 47U, 56U };
	static const uint32_t integral[9] = { 1U, 1U, 0U, 1U, 1U, 0U, 0U, 0U, 0U };
	uint32_t input[37];
	uint32_t want[VALUE_CAST_WORDS];
	uint32_t got[VALUE_CAST_WORDS];
	struct emit_resource resources[2];
	uint32_t combination;
	uint32_t index;
	int ran;

	/* The input: i, u and f hold the floats' bits, e and ei the integers' ones. */
	for (index = 0U; index < 9U; index++) {
		input[index] = floats[index];
		input[9U + index] = floats[index];
		input[18U + index] = floats[index];
	}
	for (index = 0U; index < 5U; index++) {
		input[27U + index] = integers[index];
		input[32U + index] = integers[index];
	}

	/* Each cast writes the same bits as the other type. */
	value_begin();
	value_append("struct In { i: array<i32, 9>, u: array<u32, 9>, f: array<f32, 9>, e: array<u32, 5>, ei: array<i32, 5> }\n");
	value_append("struct Out { a: array<i32, 5>, b: array<u32, 5>, c: array<f32, 9>, d: array<i32, 5>, e: array<u32, 5>,\n");
	value_append("  f: array<f32, 9>, g: array<i32, 9>, h: array<u32, 9>, j: array<f32, 9>, v4: vec4u, v3: vec3i, v2: vec2f, k: u32 }\n");
	value_append("@group(0) @binding(0) var<storage> n: In;\n@group(0) @binding(1) var<storage, read_write> o: Out;\n");
	value_append("@compute @workgroup_size(1) fn main() {\n");
	memset(want, 0, sizeof(want));
	for (combination = 0U; combination < 9U; combination++) {
		for (index = 0U; index < counts[combination]; index++) {
			value_append("o.%s[%u] = bitcast<%s>(%s[%u]);\n", outputs[combination], index, targets[combination], sources[combination], index);
			if (integral[combination] != 0U)
				want[starts[combination] + index] = integers[index];
			else
				want[starts[combination] + index] = floats[index];
		}
	}
	value_append("o.v4 = bitcast<vec4u>(vec4f(n.f[0], n.f[1], n.f[2], n.f[3]));\n");
	value_append("o.v3 = bitcast<vec3i>(vec3u(n.e[0], n.e[1], n.e[2]));\n");
	value_append("o.v2 = bitcast<vec2f>(vec2i(n.i[2], n.i[3]));\n");
	value_append("o.k = bitcast<u32>(1.0);\n}\n");
	for (index = 0U; index < 4U; index++)
		want[68U + index] = floats[index];
	for (index = 0U; index < 3U; index++)
		want[72U + index] = integers[index];
	want[76] = floats[2];
	want[77] = floats[3];
	want[78] = 0x3f800000U;

	/* The run. */
	memset(got, 0, sizeof(got));
	value_resource(&resources[0], EMIT_STORAGE, 0U, input, sizeof(input));
	value_resource(&resources[1], EMIT_STORAGE, 1U, got, sizeof(got));
	ran = value_dispatch("casts", value_text, resources, 2U);
	if (ran)
		value_words("casts words", got, want, VALUE_CAST_WORDS);
}

/*
 * A structure written from its own members swapped: each value is read before
 * any is written.  The words: a 0..3, b 4..7, m 8..11, t 12..13.
 */
static void
value_overlap(void)
{
	static const char *source =
		"struct S { a: array<u32, 4>, b: array<u32, 4>, m: mat2x2f, t: array<u32, 2> }\n"
		"@group(0) @binding(0) var<storage, read_write> s: S;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  s = S(s.b, s.a, mat2x2f(s.m[1], s.m[0]), array<u32, 2>(s.t[1], s.t[0]));\n"
		"}\n";
	static const uint32_t swapped[14] = { 4U, 5U, 6U, 7U, 0U, 1U, 2U, 3U, 10U, 11U, 8U, 9U, 13U, 12U };
	struct emit_resource resources[1];
	uint32_t words[14];
	uint32_t want[14];
	uint32_t index;
	int ran;

	/* Each word starts as its own number. */
	for (index = 0U; index < 14U; index++) {
		words[index] = value_bits((float)index + 100.0f);
		want[index] = value_bits((float)swapped[index] + 100.0f);
	}
	value_resource(&resources[0], EMIT_STORAGE, 0U, words, sizeof(words));
	ran = value_dispatch("overlap", source, resources, 1U);
	if (ran)
		value_words("overlap words", words, want, 14U);
}

/*
 * Parts of values that are no variable, at run-time indexes held below the
 * count: of a returned array and matrix (the function runs once), and of
 * structures and arrays of arrays.
 */
static void
value_dynamic(void)
{
	static const char *source =
		"var<private> n: u32;\n"
		"struct S { a: array<vec2f, 2> }\n"
		"fn f() -> array<u32, 4> { n += 1u; return array<u32, 4>(10u, 20u, 30u, 40u); }\n"
		"fn g() -> mat3x3f { n += 10u; return mat3x3f(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0); }\n"
		"@group(0) @binding(0) var<storage> i: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> o: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let v = f()[i[0]]; o[0] = v; o[1] = n;\n"
		"  let w = g()[i[1]][i[2]]; o[2] = u32(w); o[3] = n;\n"
		"  let c = g()[i[3]]; o[4] = u32(c.x); o[5] = u32(c.z); o[6] = n;\n"
		"  let s = S(array<vec2f, 2>(vec2f(1.0, 2.0), vec2f(f32(i[0]), 4.0)));\n"
		"  let q = s.a[i[1]]; o[7] = u32(q.x); o[8] = u32(q.y);\n"
		"  let aa = array<array<u32, 2>, 3>(array(i[0], i[1]), array(i[2], i[3]), array(100u, 200u));\n"
		"  o[9] = aa[i[0]][i[1]]; o[10] = aa[i[3]][i[4]];\n"
		"  o[11] = f()[i[3]]; o[12] = n;\n"
		"}\n";
	static const uint32_t input[5] = { 2U, 1U, 5U, 7U, 0U };
	static const uint32_t expected[13] = { 30U, 1U, 6U, 11U, 7U, 9U, 21U, 2U, 4U, 200U, 100U, 40U, 22U };

	/* i[2] and i[3] are past the counts and held at the last: column 1 row 2, column 2, element 2 of aa. */
	emit_run("dynamic-parts", source, input, 5U, expected, 13U);
}

/* A load or a store of more than 65536 scalars of a buffer is refused. */
static void
value_large(void)
{
	/* A read, and a zero written whole, of 65540 scalars: a module could hold either, so only the bound refuses them. */
	emit_refused("large-read",
		"@group(0) @binding(0) var<storage> a: array<vec4u, 16385>;\n"
		"@compute @workgroup_size(1) fn main() { let v = a; _ = v; }\n",
		ENOTSUP, WGSL_EMIT_LARGE);
	emit_refused("large-zero",
		"@group(0) @binding(0) var<storage, read_write> b: array<vec4u, 16385>;\n"
		"@compute @workgroup_size(1) fn main() { b = array<vec4u, 16385>(); }\n",
		ENOTSUP, WGSL_EMIT_LARGE);
}

/* What the earlier parts refused, translated now. */
static void
value_translated(void)
{
	/* A uniform matrix of two rows, a matrix made at run time and a storage structure copied. */
	(void)emit_only("uniform-two-rows",
		"@group(0) @binding(0) var<uniform> u: mat2x2f;\n"
		"@compute @workgroup_size(1) fn main() { _ = u[0]; }\n",
		"main");
	(void)emit_only("matrix-in-fragment",
		"@fragment fn fs(@location(0) p: vec4f) -> @location(0) vec4f { let m = mat2x2f(p.x, p.y, p.z, p.w); return vec4f(m[1], m[0]); }\n",
		"fs");
	(void)emit_only("struct-store",
		"struct S { a: u32 }\n"
		"@group(0) @binding(0) var<storage, read_write> s: array<S, 2>;\n"
		"@compute @workgroup_size(1) fn main() { s[0] = s[1]; }\n",
		"main");
}
