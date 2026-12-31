/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's memory: uniform and storage buffers, the
 * ways into them, the layout of their members, the guards of their indexes,
 * pointers and the values that are indexed.  Every offset and every expected
 * value is worked out from the specification by hand.
 */

#include "browser-wgsl-emit-host-test.h"
#include "browser-wgsl-emit-chain.h"

#include "wgsl/emit-internal.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The words of the two layouts, and of the buffers of the guards' case. */
#define MEMORY_LAYOUT_WORDS	72U
#define MEMORY_GUARD_IN		32U
#define MEMORY_GUARD_OUT	56U

/* The words of the arrays of arrays of structures. */
#define MEMORY_NESTED_WORDS	80U

/* The most words a case's buffer has. */
#define MEMORY_MOST		128U

/* The values a written member is to have, by its word. */
struct memory_word {
	uint32_t word;
	uint32_t bits;
};

static uint32_t memory_bits(float value);
static void memory_resource(struct emit_resource *resource, int kind, uint32_t binding, void *data, size_t size);
static int memory_run(const char *name, const char *source, struct emit_resource *resources, uint32_t count);
static void memory_words(const char *name, const uint32_t *got, const uint32_t *want, uint32_t count);
static void memory_checker(void);
static void memory_resources(void);
static unsigned memory_count(const uint32_t *words, size_t count, uint32_t opcode, size_t at, uint32_t value);
static void memory_compute(void);
static void memory_layout_read(void);
static void memory_layout_write(void);
static void memory_guards(void);
static void memory_length_zero(void);
static void memory_values(void);
static void memory_pointers(void);
static void memory_nested(void);
static void memory_uniform(void);
static void memory_wrapped(void);
static void memory_draw(void);
static void memory_refused(void);
static void memory_unbound(void);

/*
 * Tries the buffers, the ways into them and their guards.
 */
void
emit_memory_cases(void)
{
	/* The check of the chains, and what the buffers are declared as. */
	memory_checker();
	memory_resources();

	/* A compute shader that reads and writes buffers. */
	memory_compute();

	/* Every member of a structure at its offset, both ways. */
	memory_layout_read();
	memory_layout_write();

	/* The indexes that leave what they index. */
	memory_guards();
	memory_length_zero();

	/* A value that is indexed, the pointers, and deep nesting. */
	memory_values();
	memory_pointers();
	memory_nested();

	/* The uniform buffers, the wrapped stores and the other stages. */
	memory_uniform();
	memory_wrapped();
	memory_draw();

	/* What is not translated yet, and a resource with no place. */
	memory_refused();
	memory_unbound();
}

/* The bits of a float. */
static uint32_t
memory_bits(
	float value)
{
	uint32_t bits;

	/* The float's representation. */
	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* One buffer at a binding of set 0. */
static void
memory_resource(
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

/* Translates "main", reads it with the drivers and runs one group over the buffers. */
static int
memory_run(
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
memory_words(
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

/* The check of the chains refuses a module of glslc's, which indexes with the invocation's number unheld. */
static void
memory_checker(void)
{
	const uint32_t *words;
	const char *why;
	size_t count;

	/* The tools' compute module. */
	words = emit_load("compute", &count);
	if (words == NULL)
		return;
	why = emit_chain_check(words, count);
	emit_check("chain check refuses an unheld index", why != NULL, "it passed");
}

/*
 * Only the buffers the entry point uses are declared, and a storage buffer that
 * is only read says of each member that it is not written.
 */
static void
memory_resources(void)
{
	static const char *source =
		"struct R { a: u32, b: u32, c: u32 }\n"
		"@group(0) @binding(0) var<storage> r: R;\n"
		"@group(0) @binding(1) var<storage, read_write> w: array<u32>;\n"
		"@group(0) @binding(2) var<uniform> u: u32;\n"
		"@group(0) @binding(3) var<storage, read_write> unused: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { w[0] = r.a + u; }\n"
		"@compute @workgroup_size(1) fn other() { unused[0] = 1u; }\n";
	struct wgsl_emitted emitted;
	unsigned variables;
	unsigned writable;
	unsigned blocks;
	int ready;

	/* The module of main. */
	ready = emit_words("resources", source, "main", 0U, &emitted);
	if (ready) {
		/* OpVariable (59) of the Uniform class (2), NonWritable (24) members, and Block (2) structures. */
		variables = memory_count(emitted.words, emitted.count, 59U, 3U, 2U);
		writable = memory_count(emitted.words, emitted.count, 72U, 3U, 24U);
		blocks = memory_count(emitted.words, emitted.count, 71U, 2U, 2U);
		emit_check("resources used", variables == 3U, "not the three buffers main uses");
		emit_check("resources not written", writable == 3U, "not the three members of the read buffer");
		emit_check("resources blocks", blocks == 1U, "not one uniform block");
	}
	wgsl_emitted_release(&emitted);
}

/* How many instructions of an opcode have a word of a value at a place. */
static unsigned
memory_count(
	const uint32_t *words,
	size_t count,
	uint32_t opcode,
	size_t at,
	uint32_t value)
{
	unsigned found;
	size_t start;
	size_t length;

	/* Each instruction after the header. */
	found = 0U;
	for (start = 5U; start < count; start += length) {
		length = words[start] >> 16;
		if (length == 0U)
			break;
		if ((words[start] & 0xffffU) == opcode && at < length && words[start + at] == value)
			found++;
	}

	/* Succeeded: how many. */
	return found;
}

/*
 * Each element of the input times a uniform scalar plus another, with the
 * uniform's structure holding a vector between them.
 */
static void
memory_compute(void)
{
	static const char *source =
		"struct U { k: f32, v: vec3f, w: f32 }\n"
		"@group(0) @binding(0) var<storage> src: array<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<f32>;\n"
		"@group(0) @binding(2) var<uniform> u: U;\n"
		"@compute @workgroup_size(4) fn main(@builtin(global_invocation_id) id: vec3u) {\n"
		"  dst[id.x] = src[id.x] * u.k + u.w;\n"
		"}\n";
	static const char *plain =
		"struct U { k: f32 }\n"
		"@group(0) @binding(0) var<storage> src: array<f32>;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<f32>;\n"
		"@group(0) @binding(2) var<uniform> u: U;\n"
		"@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) i: u32) { dst[i] = src[i] * u.k + 1.0; }\n";
	static const float input[4] = { 1.0f, 2.0f, -3.0f, 0.25f };
	static const float scaled[4] = { 3.5f, 6.5f, -8.5f, 1.25f };
	static const float one_more[4] = { 4.0f, 7.0f, -8.0f, 1.75f };
	struct emit_resource resources[3];
	float uniform[8];
	float src[4];
	float dst[4];
	uint32_t got[4];
	uint32_t want[4];
	uint32_t index;
	int ran;

	/* k at 0, v at 16, w at 28. */
	memset(uniform, 0, sizeof(uniform));
	uniform[0] = 3.0f;
	uniform[4] = 7.0f;
	uniform[5] = 8.0f;
	uniform[6] = 9.0f;
	uniform[7] = 0.5f;
	memcpy(src, input, sizeof(src));
	memset(dst, 0, sizeof(dst));
	memory_resource(&resources[0], EMIT_STORAGE, 0U, src, sizeof(src));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, dst, sizeof(dst));
	memory_resource(&resources[2], EMIT_UNIFORM, 2U, uniform, sizeof(uniform));
	ran = memory_run("scale", source, resources, 3U);
	memcpy(got, dst, sizeof(got));
	for (index = 0U; index < 4U; index++)
		want[index] = memory_bits(scaled[index]);
	if (ran)
		memory_words("scale values", got, want, 4U);

	/* The same with the constant 1 added. */
	memset(dst, 0, sizeof(dst));
	ran = memory_run("one-more", plain, resources, 3U);
	memcpy(got, dst, sizeof(got));
	for (index = 0U; index < 4U; index++)
		want[index] = memory_bits(one_more[index]);
	if (ran)
		memory_words("one-more values", got, want, 4U);
}

/*
 * One structure as a storage and as a uniform buffer: every member read at
 * its offset.  The offsets in words: x 0, y 4, z 7, w 8 (align 32), q 10
 * (size 12), r 13, inner 16 (a, b 19, c 20), arr 24 (stride 4 words), m 36
 * (columns 4 apart), marr 48 (elements 8 words apart), last 64.
 */
static void
memory_layout_read(void)
{
	static const char *source =
		"struct Inner { a: vec3f, b: f32, c: vec2f }\n"
		"struct S { x: f32, y: vec3f, z: f32, @align(32) w: vec2u, @size(12) q: i32, r: u32,\n"
		"  inner: Inner, arr: array<vec3f, 3>, m: mat3x3f, marr: array<mat2x3f, 2>, last: u32 }\n"
		"struct N { w: vec2u, r: u32, last: u32, q: i32 }\n"
		"@group(0) @binding(0) var<storage> s: S;\n"
		"@group(0) @binding(1) var<storage, read_write> f: array<f32>;\n"
		"@group(0) @binding(2) var<storage, read_write> n: array<N, 2>;\n"
		"@group(0) @binding(3) var<uniform> u: S;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  f[0] = s.x; f[1] = s.y.x; f[2] = s.y[1]; f[3] = s.y.z; f[4] = s.z; f[5] = s.inner.a.y; f[6] = s.inner.a[2];\n"
		"  f[7] = s.inner.b; f[8] = s.inner.c.x; f[9] = s.inner.c[1]; f[10] = s.arr[0].x; f[11] = s.arr[1].y; f[12] = s.arr[2].z;\n"
		"  f[13] = s.m[0].x; f[14] = s.m[1][2]; f[15] = s.m[2].y; f[16] = s.marr[0][1].z; f[17] = s.marr[1][0].x; f[18] = s.marr[1][1][1];\n"
		"  f[19] = u.x; f[20] = u.y.x; f[21] = u.y[1]; f[22] = u.y.z; f[23] = u.z; f[24] = u.inner.a.y; f[25] = u.inner.a[2];\n"
		"  f[26] = u.inner.b; f[27] = u.inner.c.x; f[28] = u.inner.c[1]; f[29] = u.arr[0].x; f[30] = u.arr[1].y; f[31] = u.arr[2].z;\n"
		"  f[32] = u.m[0].x; f[33] = u.m[1][2]; f[34] = u.m[2].y; f[35] = u.marr[0][1].z; f[36] = u.marr[1][0].x; f[37] = u.marr[1][1][1];\n"
		"  n[0].w = s.w; n[0].q = s.q; n[0].r = s.r; n[0].last = s.last;\n"
		"  n[1].w = u.w; n[1].q = u.q; n[1].r = u.r; n[1].last = u.last;\n"
		"}\n";
	static const uint32_t floats[19] = { 0U, 4U, 5U, 6U, 7U, 17U, 18U, 19U, 20U, 21U, 24U, 29U, 34U, 36U, 42U, 45U, 54U, 56U, 61U };
	static const uint32_t integers[5] = { 8U, 9U, 13U, 64U, 10U };
	struct emit_resource resources[4];
	uint32_t storage[MEMORY_LAYOUT_WORDS];
	uint32_t uniform[MEMORY_LAYOUT_WORDS];
	uint32_t f[38];
	uint32_t n[12];
	uint32_t want_f[38];
	uint32_t want_n[12];
	uint32_t index;
	int ran;

	/* A different value in every word: a float where floats are, an integer where the integers are. */
	for (index = 0U; index < MEMORY_LAYOUT_WORDS; index++) {
		storage[index] = memory_bits((float)index + 1.0f);
		uniform[index] = memory_bits((float)index + 101.0f);
	}
	for (index = 0U; index < 5U; index++) {
		storage[integers[index]] = 1000U + integers[index];
		uniform[integers[index]] = 2000U + integers[index];
	}

	/* The run, then each value from the word its offset says. */
	memset(f, 0, sizeof(f));
	memset(n, 0, sizeof(n));
	memory_resource(&resources[0], EMIT_STORAGE, 0U, storage, sizeof(storage));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, f, sizeof(f));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, n, sizeof(n));
	memory_resource(&resources[3], EMIT_UNIFORM, 3U, uniform, sizeof(uniform));
	ran = memory_run("layout-read", source, resources, 4U);
	if (!ran)
		return;
	for (index = 0U; index < 19U; index++) {
		want_f[index] = storage[floats[index]];
		want_f[19U + index] = uniform[floats[index]];
	}

	/* N holds w, r, last and q in its first five words, and each N is six words. */
	memset(want_n, 0, sizeof(want_n));
	for (index = 0U; index < 5U; index++) {
		want_n[index] = storage[integers[index]];
		want_n[6U + index] = uniform[integers[index]];
	}
	memory_words("layout-read floats", f, want_f, 38U);
	memory_words("layout-read integers", n, want_n, 12U);
}

/*
 * Every member of a structure written with its own value: the words outside
 * the members stay zero.  With m2 (mat2x2f, columns 2 words apart) at 48,
 * marr moves to 52 and last to 68.
 */
static void
memory_layout_write(void)
{
	static const char *source =
		"struct Inner { a: vec3f, b: f32, c: vec2f }\n"
		"struct T { x: f32, y: vec3f, z: f32, @align(32) w: vec2u, @size(12) q: i32, r: u32,\n"
		"  inner: Inner, arr: array<vec3f, 3>, m: mat3x3f, m2: mat2x2f, marr: array<mat2x3f, 2>, last: u32 }\n"
		"@group(0) @binding(0) var<storage, read_write> d: T;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  d.x = 1.0; d.y = vec3f(2.0, 3.0, 4.0); d.z = 5.0; d.w = vec2u(101u, 102u); d.q = -103; d.r = 104u;\n"
		"  d.inner.a = vec3f(6.0, 7.0, 8.0); d.inner.b = 9.0; d.inner.c.y = 10.0;\n"
		"  d.arr[0].x = 11.0; d.arr[1] = vec3f(12.0, 13.0, 14.0); d.arr[2].z = 15.0;\n"
		"  d.m[0] = vec3f(16.0, 17.0, 18.0); d.m[1][1] = 19.0; d.m[2].z = 20.0;\n"
		"  d.m2[0] = vec2f(21.0, 22.0); d.m2[1].x = 23.0;\n"
		"  d.marr[0][1] = vec3f(24.0, 25.0, 26.0); d.marr[1][0][2] = 27.0; d.marr[1][1].y = 28.0;\n"
		"  d.last = 105u;\n"
		"}\n";
	static const struct memory_word floats[] = {
		{ 0U, 1U }, { 4U, 2U }, { 5U, 3U }, { 6U, 4U }, { 7U, 5U },
		{ 16U, 6U }, { 17U, 7U }, { 18U, 8U }, { 19U, 9U }, { 21U, 10U },
		{ 24U, 11U }, { 28U, 12U }, { 29U, 13U }, { 30U, 14U }, { 34U, 15U },
		{ 36U, 16U }, { 37U, 17U }, { 38U, 18U }, { 41U, 19U }, { 46U, 20U },
		{ 48U, 21U }, { 49U, 22U }, { 50U, 23U },
		{ 56U, 24U }, { 57U, 25U }, { 58U, 26U }, { 62U, 27U }, { 65U, 28U }
	};
	static const struct memory_word integers[] = {
		{ 8U, 101U }, { 9U, 102U }, { 10U, 0xffffff99U }, { 13U, 104U }, { 68U, 105U }
	};
	struct emit_resource resources[1];
	uint32_t got[MEMORY_LAYOUT_WORDS];
	uint32_t want[MEMORY_LAYOUT_WORDS];
	uint32_t index;
	int ran;

	/* Nothing but the members is to change. */
	memset(got, 0, sizeof(got));
	memset(want, 0, sizeof(want));
	for (index = 0U; index < sizeof(floats) / sizeof(floats[0]); index++)
		want[floats[index].word] = memory_bits((float)floats[index].bits);
	for (index = 0U; index < sizeof(integers) / sizeof(integers[0]); index++)
		want[integers[index].word] = integers[index].bits;
	memory_resource(&resources[0], EMIT_STORAGE, 0U, got, sizeof(got));
	ran = memory_run("layout-write", source, resources, 1U);
	if (ran)
		memory_words("layout-write words", got, want, MEMORY_LAYOUT_WORDS);
}

/*
 * The indexes -1, -2147483648, the length and 4294967295 on fixed and
 * run-time arrays, a vector and the columns of a matrix, read and written:
 * each reaches the last element and nothing else (the buffer is full of
 * sentinels).
 *
 * The input's words: pre 0, a 1..4, post 5, v 8..11, post2 12, m 16..27
 * (columns 4 apart), post3 28, tail 29..31 (3 elements).  The output's: read
 * 0..15, readf 16..23, g0 24, a 25..28, g1 29, v 32..35, g2 36, m 40..51,
 * g3 52, tail 53..55.
 */
static void
memory_guards(void)
{
	static const char *source =
		"struct R { pre: u32, a: array<u32, 4>, post: u32, v: vec4u, post2: u32, m: mat3x3f, post3: f32, tail: array<u32> }\n"
		"struct W { read: array<u32, 16>, readf: array<f32, 8>, g0: u32, a: array<u32, 4>, g1: u32, v: vec4u, g2: u32,\n"
		"  m: mat3x3f, g3: u32, tail: array<u32> }\n"
		"struct I { n: i32, low: i32, len: i32, big: u32 }\n"
		"@group(0) @binding(0) var<storage> r: R;\n"
		"@group(0) @binding(1) var<storage, read_write> w: W;\n"
		"@group(0) @binding(2) var<storage> i: I;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  w.read[0] = r.a[i.n]; w.read[1] = r.a[i.low]; w.read[2] = r.a[i.len]; w.read[3] = r.a[i.big];\n"
		"  w.read[4] = r.v[i.n]; w.read[5] = r.v[i.low]; w.read[6] = r.v[i.len]; w.read[7] = r.v[i.big];\n"
		"  w.read[8] = r.tail[i.n]; w.read[9] = r.tail[i.low]; w.read[10] = r.tail[i.len]; w.read[11] = r.tail[i.big];\n"
		"  w.read[12] = r.tail[1000]; w.read[13] = r.a[3]; w.read[14] = r.tail[0]; w.read[15] = r.tail[2u];\n"
		"  w.readf[0] = r.m[i.n].x; w.readf[1] = r.m[i.low].x; w.readf[2] = r.m[i.len].x; w.readf[3] = r.m[i.big].x;\n"
		"  w.readf[4] = r.m[i.n][i.n]; w.readf[5] = r.m[i.low][i.low]; w.readf[6] = r.m[i.len][i.len]; w.readf[7] = r.m[i.big][i.big];\n"
		"  w.a[i.n] = 201u; w.a[i.low] = 202u; w.a[i.len] = 203u; w.a[i.big] = 204u;\n"
		"  w.v[i.n] = 211u; w.v[i.low] = 212u; w.v[i.len] = 213u; w.v[i.big] = 214u;\n"
		"  w.m[i.n] = vec3f(1.0, 2.0, 3.0); w.m[i.low] = vec3f(4.0, 5.0, 6.0); w.m[i.big] = vec3f(7.0, 8.0, 9.0);\n"
		"  w.m[i.len][i.big] = 30.0;\n"
		"  w.tail[i.n] = 221u; w.tail[i.low] = 222u; w.tail[i.len] = 223u; w.tail[i.big] = 224u;\n"
		"  w.tail[1000u] = 225u;\n"
		"}\n";
	struct emit_resource resources[3];
	uint32_t input[MEMORY_GUARD_IN];
	uint32_t output[MEMORY_GUARD_OUT];
	uint32_t want[MEMORY_GUARD_OUT];
	uint32_t indexes[4];
	uint32_t index;
	int ran;

	/* The input's words are 1000 and up, the matrix's floats their word numbers. */
	for (index = 0U; index < MEMORY_GUARD_IN; index++)
		input[index] = 1000U + index;
	for (index = 16U; index < 28U; index++)
		input[index] = memory_bits((float)index);
	indexes[0] = 0xffffffffU;
	indexes[1] = 0x80000000U;
	indexes[2] = 4U;
	indexes[3] = 0xffffffffU;

	/* The reads give the last element or column; the writes leave their last values in it. */
	memset(want, 0, sizeof(want));
	for (index = 0U; index < 4U; index++) {
		want[index] = 1004U;
		want[4U + index] = 1011U;
		want[8U + index] = 1031U;
		want[16U + index] = memory_bits(24.0f);
		want[20U + index] = memory_bits(26.0f);
	}
	want[12] = 1031U;
	want[13] = 1004U;
	want[14] = 1029U;
	want[15] = 1031U;
	want[28] = 204U;
	want[35] = 214U;
	want[48] = memory_bits(7.0f);
	want[49] = memory_bits(8.0f);
	want[50] = memory_bits(30.0f);
	want[55] = 225U;

	/* The run. */
	memset(output, 0, sizeof(output));
	memory_resource(&resources[0], EMIT_STORAGE, 0U, input, sizeof(input));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, output, sizeof(output));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, indexes, sizeof(indexes));
	ran = memory_run("guards", source, resources, 3U);
	if (ran)
		memory_words("guards words", output, want, MEMORY_GUARD_OUT);
}

/*
 * A run-time array of no element: the bound of its index is its length made
 * at least 1, less 1, so no index reaches past the first element (a binding
 * of a pipeline holds one at least, so no run of this is valid).  The check
 * of every chain holds the module to it.
 */
static void
memory_length_zero(void)
{
	static const char *source =
		"struct Z { pre: u32, tail: array<u32> }\n"
		"@group(0) @binding(0) var<storage, read_write> z: Z;\n"
		"@group(0) @binding(1) var<storage> i: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { z.tail[i[0]] = z.tail[i[1]] + 1u; z.pre = z.tail[0]; }\n";

	/* The translation, the drivers and the check of its chains. */
	(void)emit_only("length-zero", source, "main");
}

/*
 * Values indexed by what is no constant: constants through one variable each,
 * other values through a variable of their own.
 */
static void
memory_values(void)
{
	static const char *source =
		"struct I { n: i32, low: i32, len: i32, big: u32, z: i32, one: i32 }\n"
		"const L = array<u32, 4>(10u, 11u, 12u, 13u);\n"
		"const V = vec3f(1.5, 2.5, 3.5);\n"
		"const M = mat2x2f(1.0, 2.0, 3.0, 4.0);\n"
		"const B = array(1.5, 2.5);\n"
		"@group(0) @binding(0) var<storage> i: I;\n"
		"@group(0) @binding(1) var<storage, read_write> d: array<u32>;\n"
		"@group(0) @binding(2) var<storage, read_write> f: array<f32>;\n"
		"@group(0) @binding(3) var<storage> s: vec4u;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  d[0] = L[i.n]; d[1] = L[i.low]; d[2] = L[i.len]; d[3] = L[i.big]; d[4] = L[i.z]; d[5] = L[i.one];\n"
		"  f[0] = V[i.n]; f[1] = M[i.n].x; f[2] = M[i.one][i.z]; f[3] = M[i.z][i.one];\n"
		"  f[4] = B[i.one]; let w = s; d[6] = w[i.len];\n"
		"}\n";
	static const uint32_t expected_d[7] = { 13U, 13U, 13U, 13U, 10U, 11U, 44U };
	struct emit_resource resources[4];
	struct wgsl_emitted emitted;
	uint32_t indexes[6];
	uint32_t d[7];
	uint32_t f[5];
	uint32_t vector[4];
	uint32_t want_f[5];
	unsigned variables;
	int ready;
	int ran;

	/* The indexes, and the vector read. */
	indexes[0] = 0xffffffffU;
	indexes[1] = 0x80000000U;
	indexes[2] = 4U;
	indexes[3] = 0xffffffffU;
	indexes[4] = 0U;
	indexes[5] = 1U;
	vector[0] = 41U;
	vector[1] = 42U;
	vector[2] = 43U;
	vector[3] = 44U;
	want_f[0] = memory_bits(3.5f);
	want_f[1] = memory_bits(3.0f);
	want_f[2] = memory_bits(3.0f);
	want_f[3] = memory_bits(2.0f);
	want_f[4] = memory_bits(2.5f);
	memset(d, 0, sizeof(d));
	memset(f, 0, sizeof(f));
	memory_resource(&resources[0], EMIT_STORAGE, 0U, indexes, sizeof(indexes));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, d, sizeof(d));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, f, sizeof(f));
	memory_resource(&resources[3], EMIT_STORAGE, 3U, vector, sizeof(vector));
	ran = memory_run("values", source, resources, 4U);
	if (ran) {
		memory_words("values integers", d, expected_d, 7U);
		memory_words("values floats", f, want_f, 5U);
	}

	/* One variable for L, V, M and B each, one for each of the two columns taken out, one for w. */
	ready = emit_words("values-variables", source, "main", 0U, &emitted);
	if (ready) {
		/* OpVariable (59) of the Function class (7). */
		variables = memory_count(emitted.words, emitted.count, 59U, 3U, 7U);
		emit_check("values-variables", variables == 7U, "the constants are not kept in one variable each");
	}
	wgsl_emitted_release(&emitted);
}

/*
 * Pointers: a let of a pointer keeps its index from where it stands, and
 * swizzles and indexes go through a pointer as through a reference.  d[2] is
 * at word 32: column 1 at 36, w at 44.
 */
static void
memory_pointers(void)
{
	static const char *source =
		"struct E { m: mat3x3f, w: vec4f }\n"
		"struct K { i: u32, j: u32 }\n"
		"@group(0) @binding(0) var<storage, read_write> k: K;\n"
		"@group(0) @binding(1) var<storage, read_write> d: array<E, 3>;\n"
		"@group(0) @binding(2) var<storage, read_write> out: array<f32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let p = &d[k.i]; let q = p; (*q).m[k.j] = vec3f(1.0, 2.0, 3.0); (*p).w = vec4f(4.0, 5.0, 6.0, 7.0);\n"
		"  k.i = 0u;\n"
		"  (*q).m[1][2] = 8.0; p.w.x = 9.0; let r = &(*p).m; (*r)[2].y = 10.0;\n"
		"  let pv = &p.w; let xy = pv.xy; out[0] = (*pv).y; out[1] = xy.x; out[2] = xy.y; out[3] = pv[k.j];\n"
		"  out[4] = (*p).m[1][2]; out[5] = p.m[1].zyx.x; out[6] = q.w.wzyx.x; let rr = d[2].w; out[7] = rr.z; out[8] = d[2].w.xy.y;\n"
		"  _ = &d[k.j]; _ = p;\n"
		"}\n";
	static const float expected_out[9] = { 5.0f, 9.0f, 5.0f, 5.0f, 8.0f, 8.0f, 7.0f, 6.0f, 5.0f };
	struct emit_resource resources[3];
	uint32_t k[2];
	uint32_t d[48];
	uint32_t want_d[48];
	uint32_t out[9];
	uint32_t want_out[9];
	uint32_t index;
	int ran;

	/* d[2] is written through p although k.i changes after p is made. */
	k[0] = 2U;
	k[1] = 1U;
	memset(d, 0, sizeof(d));
	memset(out, 0, sizeof(out));
	memset(want_d, 0, sizeof(want_d));
	want_d[36] = memory_bits(1.0f);
	want_d[37] = memory_bits(2.0f);
	want_d[38] = memory_bits(8.0f);
	want_d[41] = memory_bits(10.0f);
	want_d[44] = memory_bits(9.0f);
	want_d[45] = memory_bits(5.0f);
	want_d[46] = memory_bits(6.0f);
	want_d[47] = memory_bits(7.0f);
	for (index = 0U; index < 9U; index++)
		want_out[index] = memory_bits(expected_out[index]);
	memory_resource(&resources[0], EMIT_STORAGE, 0U, k, sizeof(k));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, d, sizeof(d));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, out, sizeof(out));
	ran = memory_run("pointers", source, resources, 3U);
	if (!ran)
		return;
	memory_words("pointers memory", d, want_d, 48U);
	memory_words("pointers reads", out, want_out, 9U);
	emit_check("pointers index", k[0] == 0U, "the index was not written");
}

/*
 * A scalar of a matrix in a structure in arrays of arrays: the structure is
 * 80 bytes (its matrix at 16), so d[1][1].m[2][3] is at byte
 * 160 + 80 + 16 + 32 + 12 = 300, word 75.
 */
static void
memory_nested(void)
{
	static const char *source =
		"struct T { pad: f32, m: mat4x4f }\n"
		"@group(0) @binding(0) var<storage, read_write> d: array<array<T, 2>, 2>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<f32>;\n"
		"@group(0) @binding(2) var<storage> i: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  d[i[0]][i[1]].m[i[2]][i[3]] = 9.0; out[0] = d[1][1].m[2][3]; out[1] = d[1u][i[1]].m[i[2]].w;\n"
		"}\n";
	struct emit_resource resources[3];
	uint32_t d[MEMORY_NESTED_WORDS];
	uint32_t want[MEMORY_NESTED_WORDS];
	uint32_t out[2];
	uint32_t want_out[2];
	uint32_t indexes[4];
	int ran;

	/* The indexes 1, 1, 2, 3 reach word 75. */
	indexes[0] = 1U;
	indexes[1] = 1U;
	indexes[2] = 2U;
	indexes[3] = 3U;
	memset(d, 0, sizeof(d));
	memset(out, 0, sizeof(out));
	memset(want, 0, sizeof(want));
	want[75] = memory_bits(9.0f);
	want_out[0] = want[75];
	want_out[1] = want[75];
	memory_resource(&resources[0], EMIT_STORAGE, 0U, d, sizeof(d));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, out, sizeof(out));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, indexes, sizeof(indexes));
	ran = memory_run("nested", source, resources, 3U);
	if (!ran)
		return;
	memory_words("nested memory", d, want, MEMORY_NESTED_WORDS);
	memory_words("nested reads", out, want_out, 2U);
}

/*
 * A uniform buffer of arrays and matrices read at indexes that are no
 * constant.  The words: a 0..15, m 16..31, n 32..43 (columns 4 apart), s 44
 * (elements 4 apart).
 */
static void
memory_uniform(void)
{
	static const char *source =
		"struct I { v: vec2f, f: f32 }\n"
		"struct U { a: array<vec4f, 4>, m: mat4x4f, n: mat3x3f, s: array<I, 2> }\n"
		"@group(0) @binding(0) var<uniform> u: U;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<vec4f>;\n"
		"@group(0) @binding(2) var<storage> i: array<i32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  out[0] = u.a[i[0]]; out[1] = u.m[i[1]]; out[2] = vec4f(u.n[i[2]], u.s[i[3]].f);\n"
		"}\n";
	static const float expected[12] = { 9.0f, 10.0f, 11.0f, 12.0f, 29.0f, 30.0f, 31.0f, 32.0f, 41.0f, 42.0f, 43.0f, 51.0f };
	struct emit_resource resources[3];
	float uniform[52];
	uint32_t out[12];
	uint32_t want[12];
	uint32_t indexes[4];
	uint32_t index;
	int ran;

	/* Each word of the uniform is its number plus 1; the indexes go past the counts. */
	for (index = 0U; index < 52U; index++)
		uniform[index] = (float)index + 1.0f;
	indexes[0] = 2U;
	indexes[1] = 100U;
	indexes[2] = (uint32_t)-5;
	indexes[3] = 1U;
	for (index = 0U; index < 12U; index++)
		want[index] = memory_bits(expected[index]);
	memset(out, 0, sizeof(out));
	memory_resource(&resources[0], EMIT_UNIFORM, 0U, uniform, sizeof(uniform));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, out, sizeof(out));
	memory_resource(&resources[2], EMIT_STORAGE, 2U, indexes, sizeof(indexes));
	ran = memory_run("uniform", source, resources, 3U);
	if (ran)
		memory_words("uniform values", out, want, 12U);
}

/*
 * Buffers whose store is no structure: a scalar, a vector, an array and a
 * matrix, each in a wrapper, one storage buffer of them written.
 */
static void
memory_wrapped(void)
{
	static const char *source =
		"@group(0) @binding(0) var<uniform> s: f32;\n"
		"@group(0) @binding(1) var<uniform> a: array<vec4u, 3>;\n"
		"@group(0) @binding(2) var<uniform> m: mat3x3f;\n"
		"@group(0) @binding(3) var<storage, read_write> v: vec4u;\n"
		"@group(0) @binding(4) var<storage, read_write> out: array<f32, 8>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  out[0] = s; out[1] = m[v.x].y; out[2] = m[1][0]; out[3] = m[v.y].z;\n"
		"  v.z = a[v.x].w; v[v.y] = a[2].x;\n"
		"}\n";
	struct emit_resource resources[5];
	float scalar[1];
	uint32_t array[12];
	float matrix[12];
	uint32_t vector[4];
	uint32_t out[8];
	uint32_t want_vector[4];
	uint32_t want_out[8];
	uint32_t index;
	int ran;

	/* The values, the index 1 and the index 2 from the vector's first words. */
	scalar[0] = 2.5f;
	for (index = 0U; index < 12U; index++) {
		array[index] = 300U + index;
		matrix[index] = (float)index;
	}
	vector[0] = 1U;
	vector[1] = 2U;
	vector[2] = 0U;
	vector[3] = 0U;

	/* v.z is a[1].w (word 7), then v[2] is a[2].x (word 8) and overwrites it. */
	want_vector[0] = 1U;
	want_vector[1] = 2U;
	want_vector[2] = 308U;
	want_vector[3] = 0U;
	memset(want_out, 0, sizeof(want_out));
	want_out[0] = memory_bits(2.5f);
	want_out[1] = memory_bits(5.0f);
	want_out[2] = memory_bits(4.0f);
	want_out[3] = memory_bits(10.0f);
	memset(out, 0, sizeof(out));
	memory_resource(&resources[0], EMIT_UNIFORM, 0U, scalar, sizeof(scalar));
	memory_resource(&resources[1], EMIT_UNIFORM, 1U, array, sizeof(array));
	memory_resource(&resources[2], EMIT_UNIFORM, 2U, matrix, sizeof(matrix));
	memory_resource(&resources[3], EMIT_STORAGE, 3U, vector, sizeof(vector));
	memory_resource(&resources[4], EMIT_STORAGE, 4U, out, sizeof(out));
	ran = memory_run("wrapped", source, resources, 5U);
	if (!ran)
		return;
	memory_words("wrapped vector", vector, want_vector, 4U);
	memory_words("wrapped reads", out, want_out, 8U);
}

/* A uniform colour in the fragment shader, and positions read from a storage buffer in the vertex shader. */
static void
memory_draw(void)
{
	static const char *source =
		"struct C { colour: vec4f }\n"
		"@group(0) @binding(0) var<uniform> c: C;\n"
		"@group(0) @binding(1) var<storage> p: array<vec2f>;\n"
		"@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { return vec4f(p[i], 0.0, 1.0); }\n"
		"@fragment fn fs() -> @location(0) vec4f { return c.colour; }\n";
	static float positions[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	static float colour[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	struct emit_resource resources[2];
	struct emit_picture picture;
	uint32_t index;
	int drawn;

	/* One triangle over the whole picture. */
	memset(&picture, 0, sizeof(picture));
	memory_resource(&resources[0], EMIT_UNIFORM, 0U, colour, sizeof(colour));
	memory_resource(&resources[1], EMIT_STORAGE, 1U, positions, sizeof(positions));
	picture.resources = resources;
	picture.resource_count = 2U;
	picture.vertices = 3U;
	drawn = emit_draw("uniform-draw", source, &picture);
	if (!drawn)
		return;

	/* Every pixel is the colour. */
	for (index = 0U; index < 256U; index++) {
		if (picture.pixels[index] != 0xff00ff00U)
			break;
	}
	emit_check("uniform-draw pixels", index == 256U, "not green");
}

/* What is left for the bundles that follow. */
static void
memory_refused(void)
{
	/* A uniform buffer's matrix of two rows is opened up later. */
	emit_refused("uniform-two-rows",
		"@group(0) @binding(0) var<uniform> u: mat2x2f;\n"
		"@compute @workgroup_size(1) fn main() { _ = u[0]; }\n",
		ENOTSUP, WGSL_EMIT_LATER);

	/* Whole structures and arrays are not read or written yet. */
	emit_refused("struct-store",
		"struct S { a: u32 }\n"
		"@group(0) @binding(0) var<storage, read_write> s: array<S, 2>;\n"
		"@compute @workgroup_size(1) fn main() { s[0] = s[1]; }\n",
		ENOTSUP, WGSL_EMIT_LATER);

	/* The compound assignments come with the operators' writes. */
	emit_refused("compound",
		"@group(0) @binding(0) var<storage, read_write> s: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { s[0] += 1u; }\n",
		ENOTSUP, WGSL_EMIT_LATER);

	/* Workgroup memory comes later. */
	emit_refused("workgroup",
		"var<workgroup> w: u32;\n"
		"@compute @workgroup_size(1) fn main() { w = 1u; }\n",
		ENOTSUP, WGSL_EMIT_LATER);
}

/* A shader whose buffer the caller gave no place is refused with its own text. */
static void
memory_unbound(void)
{
	static const char *source =
		"@group(0) @binding(0) var<storage, read_write> s: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() { s[0] = 1u; }\n";
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	struct wgsl_error error;
	const struct wgsl_entry *entries;
	const char *why;
	int status;
	int differs;

	/* The source reads, checks and validates. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);
	emit_check("unbound source", status == 0, "not validated");

	/* No binding at all is given. */
	if (status == 0) {
		entries = (const struct wgsl_entry *)validated->entries.items;
		memset(&request, 0, sizeof(request));
		request.validated = validated;
		request.entry = &entries[0];
		why = NULL;
		status = wgsl_emit(&request, &emitted, &why);
		differs = 1;
		if (why != NULL)
			differs = strcmp(why, WGSL_EMIT_UNBOUND);
		emit_check("unbound", status == ENOTSUP && differs == 0 && emitted.words == NULL, why != NULL ? why : "translated");
		wgsl_emitted_release(&emitted);
	}
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}
