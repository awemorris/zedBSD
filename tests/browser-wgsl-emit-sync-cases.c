/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's workgroup memory, atomics, barriers and
 * arrayLength: invocations of four workgroups counting with every atomic
 * function, sums built across barriers, the workgroup's memory of every shape
 * starting at zero, barriers in loops, workgroupUniformLoad, arrayLength over
 * bindings of several sizes and atomics after a discard.
 *
 * What is expected is worked out here from the WGSL specification; where the
 * order of the invocations matters, only what does not depend on it is
 * compared.
 */

#include "browser-wgsl-emit-host-test.h"

#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most characters of a source, and of one of the lines a check prints. */
#define SYNC_SOURCE		8192U
#define SYNC_TEXT		128U

/* The most ids of a module the zeros are counted in. */
#define SYNC_IDS		65536U

/* The words of a module's header. */
#define SYNC_HEADER		5U

/* The instructions of SPIR-V the zeros are counted by, and the Workgroup storage class. */
#define SYNC_OP_CONSTANT	43U
#define SYNC_OP_CONSTANT_NULL	46U
#define SYNC_OP_VARIABLE	59U
#define SYNC_OP_STORE		62U
#define SYNC_OP_ACCESS_CHAIN	65U
#define SYNC_OP_LOOP_MERGE	246U
#define SYNC_STORAGE_WORKGROUP	4U

/* What the module's ids are, as the count of the zeros marks them. */
#define SYNC_ID_MEMORY		1U
#define SYNC_ID_ZERO		2U

/* The invocations of the counting shader: four workgroups of 64. */
#define SYNC_GROUPS		4U

/* The bytes of workgroup memory the zeroing shader takes, each variable rounded up to 16. */
#define SYNC_ZERO_SHARED	9408U

/* The side of a picture. */
#define SYNC_SIDE		16U

/* The variables of the zeroing shaders: every shape, the arrays of lengths 1 to 1000. */
static const char sync_zero_declarations[] =
	"struct Inner { b: array<bool, 3>, m: mat3x3f, a: atomic<i32> }\n"
	"struct Pair { f: f32, b: bool }\n"
	"var<workgroup> w_bool: bool;\n"
	"var<workgroup> w_vb: vec3<bool>;\n"
	"var<workgroup> w_m: mat3x3f;\n"
	"var<workgroup> w_s: Inner;\n"
	"var<workgroup> w_1: array<u32, 1>;\n"
	"var<workgroup> w_7: array<vec4f, 7>;\n"
	"var<workgroup> w_64: array<atomic<u32>, 64>;\n"
	"var<workgroup> w_100: array<Pair, 100>;\n"
	"var<workgroup> w_nest: array<array<u32, 3>, 5>;\n"
	"var<workgroup> w_1000: array<i32, 1000>;\n"
	"var<workgroup> w_other: array<f32, 1000>;\n";

static int sync_run(const char *name, const char *source, struct emit_resource *resources, uint32_t count, uint32_t groups);
static void sync_storage(struct emit_resource *resource, uint32_t binding, void *data, size_t size);
static void sync_compare(const char *name, const uint32_t *given, const uint32_t *expected, uint32_t words);
static void sync_counting(void);
static void sync_tree(void);
static void sync_zero(void);
static void sync_zero_counted(uint32_t size);
static void sync_loops(void);
static void sync_uniform(void);
static void sync_lengths(void);
static void sync_values(void);
static void sync_discard(void);
static void sync_discard_picture(const char *name, const char *source, const uint32_t *expected, uint32_t red);

/*
 * Runs the cases of the workgroup memory, the atomics, the barriers and
 * arrayLength.
 */
void
emit_sync_cases(void)
{
	/* The counting and the sums, then the memory's start. */
	sync_counting();
	sync_tree();
	sync_zero();

	/* The barriers in loops, the uniform load, the lengths, the values and discard. */
	sync_loops();
	sync_uniform();
	sync_lengths();
	sync_values();
	sync_discard();
}

/*
 * Translates the compute entry of a source, reads it with the drivers' front
 * ends and runs it on lavapipe over the buffers; 1 when it ran.
 */
static int
sync_run(
	const char *name,
	const char *source,
	struct emit_resource *resources,
	uint32_t count,
	uint32_t groups)
{
	struct wgsl_emitted emitted;
	uint32_t dispatch[3];
	int complaints;
	int translated;
	int status;
	int passed;
	int device;

	/* The module, read by the drivers. */
	translated = emit_words(name, source, NULL, 0U, &emitted);
	if (!translated)
		return 0;
	passed = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	device = emit_with_device();
	if (!passed || !device) {
		wgsl_emitted_release(&emitted);
		return 0;
	}

	/* The run, with no message of the validation layer. */
	dispatch[0] = groups;
	dispatch[1] = 1U;
	dispatch[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, count, dispatch);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether there is anything to compare. */
	return status == 0;
}

/* One storage buffer at a binding of set 0. */
static void
sync_storage(
	struct emit_resource *resource,
	uint32_t binding,
	void *data,
	size_t size)
{
	/* The buffer's data is written back after the run. */
	memset(resource, 0, sizeof(*resource));
	resource->kind = EMIT_STORAGE;
	resource->binding = binding;
	resource->data = data;
	resource->size = size;
}

/* Compares the words a run left, saying the first that differs. */
static void
sync_compare(
	const char *name,
	const uint32_t *given,
	const uint32_t *expected,
	uint32_t words)
{
	char detail[SYNC_TEXT];
	uint32_t index;

	/* Each word as expected. */
	for (index = 0U; index < words; index++) {
		if (given[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, given[index], expected[index]);
		emit_check(name, 0, detail);
		return;
	}
}

/*
 * Four workgroups of 64 invocations count with every atomic function, on i32
 * and u32 words of a storage buffer and of the workgroup's memory.
 */
static void
sync_counting(void)
{
	static const char source[] =
		"struct S {\n"
		" add_u: atomic<u32>, sub_u: atomic<u32>, max_u: atomic<u32>, min_u: atomic<u32>, min_hi: atomic<u32>,\n"
		" and_u: atomic<u32>, or_u: atomic<u32>, xor_u: atomic<u32>, ex_u: atomic<u32>, ex_u_sum: atomic<u32>,\n"
		" cas_u: atomic<u32>, cas_ok: atomic<u32>, cas_old: atomic<u32>, stored_u: atomic<u32>,\n"
		" add_i: atomic<i32>, sub_i: atomic<i32>, max_i: atomic<i32>, min_i: atomic<i32>, and_i: atomic<i32>,\n"
		" or_i: atomic<i32>, xor_i: atomic<i32>, ex_i: atomic<i32>, ex_i_sum: atomic<i32>, cas_i: atomic<i32>,\n"
		" stored_i: atomic<i32>\n"
		"}\n"
		"@group(0) @binding(0) var<storage, read_write> s: S;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> w_add: atomic<u32>;\n"
		"var<workgroup> w_max: atomic<u32>;\n"
		"var<workgroup> w_min: atomic<i32>;\n"
		"var<workgroup> w_umin: atomic<u32>;\n"
		"var<workgroup> w_or: array<atomic<u32>, 4>;\n"
		"var<workgroup> w_sub: atomic<i32>;\n"
		"var<workgroup> w_and: atomic<u32>;\n"
		"var<workgroup> w_xor: atomic<u32>;\n"
		"var<workgroup> w_ex: atomic<u32>;\n"
		"var<workgroup> w_ex_sum: atomic<u32>;\n"
		"var<workgroup> w_cas: atomic<i32>;\n"
		"var<workgroup> w_store: atomic<u32>;\n"
		"@compute @workgroup_size(64)\n"
		"fn main(@builtin(global_invocation_id) gid: vec3u, @builtin(local_invocation_index) li: u32,\n"
		"  @builtin(workgroup_id) wid: vec3u) {\n"
		" let g = gid.x;\n"
		" let v = i32(g);\n"
		" if li == 0u { atomicStore(&w_and, 0xffffffffu); atomicStore(&w_umin, 1000u); }\n"
		" workgroupBarrier();\n"
		" atomicAdd(&s.add_u, g); atomicSub(&s.sub_u, 1u); atomicMax(&s.max_u, g * 3u);\n"
		" atomicMin(&s.min_u, g + 5u); atomicMin(&s.min_hi, 0x80000000u + g);\n"
		" atomicAnd(&s.and_u, ~(1u << (g % 16u))); atomicOr(&s.or_u, 1u << (g % 20u)); atomicXor(&s.xor_u, g + 1u);\n"
		" let before = atomicExchange(&s.ex_u, g + 1u); atomicAdd(&s.ex_u_sum, before);\n"
		" loop {\n"
		"  let old = atomicLoad(&s.cas_u);\n"
		"  let r = atomicCompareExchangeWeak(&s.cas_u, old, old + 1u);\n"
		"  if r.exchanged { atomicAdd(&s.cas_ok, 1u); atomicAdd(&s.cas_old, r.old_value); break; }\n"
		" }\n"
		" atomicStore(&s.stored_u, 77u);\n"
		" atomicAdd(&s.add_i, v - 128); atomicSub(&s.sub_i, v - 100); atomicMax(&s.max_i, v - 200);\n"
		" atomicMin(&s.min_i, v - 200); atomicAnd(&s.and_i, ~(1i << (g % 16u))); atomicOr(&s.or_i, 1i << (g % 20u));\n"
		" atomicXor(&s.xor_i, v + 1); let past = atomicExchange(&s.ex_i, -v - 1); atomicAdd(&s.ex_i_sum, past);\n"
		" loop {\n"
		"  let old = atomicLoad(&s.cas_i);\n"
		"  if atomicCompareExchangeWeak(&s.cas_i, old, old - 1).exchanged { break; }\n"
		" }\n"
		" atomicStore(&s.stored_i, -5);\n"
		" atomicAdd(&w_add, li); atomicMax(&w_max, li); atomicMin(&w_min, -i32(li)); atomicMin(&w_umin, li + 10u);\n"
		" atomicOr(&w_or[li % 4u], 1u << (li / 4u)); atomicSub(&w_sub, i32(li)); atomicAnd(&w_and, ~(1u << (li % 24u)));\n"
		" atomicXor(&w_xor, li + 1u);\n"
		" let left = atomicExchange(&w_ex, li + 1u); atomicAdd(&w_ex_sum, left);\n"
		" loop { var r = atomicCompareExchangeWeak(&w_cas, atomicLoad(&w_cas), atomicLoad(&w_cas) + 1);\n"
		"  if r.exchanged { break; } }\n"
		" if li == 5u { atomicStore(&w_store, 6u); }\n"
		" workgroupBarrier();\n"
		" storageBarrier();\n"
		" if li == 0u {\n"
		"  let base = wid.x * 16u;\n"
		"  dst[base] = atomicLoad(&w_add);\n"
		"  dst[base + 1u] = atomicLoad(&w_max);\n"
		"  dst[base + 2u] = u32(atomicLoad(&w_min));\n"
		"  dst[base + 3u] = atomicLoad(&w_or[0]);\n"
		"  dst[base + 4u] = atomicLoad(&w_or[3]);\n"
		"  dst[base + 5u] = u32(atomicLoad(&w_sub));\n"
		"  dst[base + 6u] = atomicLoad(&w_and);\n"
		"  dst[base + 7u] = atomicLoad(&w_xor);\n"
		"  dst[base + 8u] = atomicLoad(&w_ex) + atomicLoad(&w_ex_sum);\n"
		"  dst[base + 9u] = u32(atomicLoad(&w_cas));\n"
		"  dst[base + 10u] = atomicLoad(&w_store);\n"
		"  dst[base + 11u] = atomicLoad(&w_umin);\n"
		" }\n"
		"}\n";
	/* The words of the storage counters after 256 invocations, in the structure's order; the exchanges apart. */
	static const uint32_t counted[25] = {
		32640U, 744U, 765U, 5U, 7U,
		0xffff0000U, 0x000fffffU, 256U, 0U, 0U,
		256U, 256U, 32640U, 77U,
		0xffffff80U, 0xffffe480U, 55U, 0xffffff38U, 0xffff0000U,
		0x000fffffU, 256U, 0U, 0U, 0xffffff00U,
		0xfffffffbU
	};
	static const uint32_t group[12] = {
		2016U, 63U, 0xffffffc1U, 0x0000ffffU, 0x0000ffffU, 0xfffff820U, 0xff000000U, 64U, 2080U, 64U, 6U, 10U
	};
	struct emit_resource resources[2];
	uint32_t words[25];
	uint32_t given[64];
	uint32_t index;
	uint32_t at;
	uint32_t exchanged;
	int ran;

	/* The counters that do not start at zero: a subtraction, the smallest values and the bits. */
	memset(words, 0, sizeof(words));
	words[1] = 1000U;
	words[3] = 0xffffffffU;
	words[4] = 7U;
	words[5] = 0xffffffffU;
	words[16] = (uint32_t)-1000;
	words[17] = 1000U;
	words[18] = 0xffffffffU;
	memset(given, 0, sizeof(given));
	sync_storage(&resources[0], 0U, words, sizeof(words));
	sync_storage(&resources[1], 1U, given, sizeof(given));
	ran = sync_run("sync-counting", source, resources, 2U, SYNC_GROUPS);
	if (!ran)
		return;

	/* The exchanges' old values and the last value add up to all the values stored; then the rest. */
	exchanged = words[8] + words[9];
	emit_check("sync-counting exchange", exchanged == 32896U && words[8] >= 1U && words[8] <= 256U, "not every exchange");
	exchanged = words[21] + words[22];
	emit_check("sync-counting signed exchange", exchanged == (uint32_t)-32896, "not every exchange");
	for (index = 0U; index < 25U; index++) {
		if (index == 8U || index == 9U || index == 21U || index == 22U) {
			words[index] = 0U;
		}
	}
	sync_compare("sync-counting storage", words, counted, 25U);

	/* The workgroup's counters of each of the four workgroups. */
	for (at = 0U; at < SYNC_GROUPS; at++)
		sync_compare("sync-counting workgroup", &given[at * 16U], group, 12U);
}

/* A sum in two levels across barriers, and each invocation reading the value of the one before it. */
static void
sync_tree(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage> src: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> values: array<u32, 16>;\n"
		"var<workgroup> partial: array<u32, 4>;\n"
		"var<workgroup> own: array<u32, 16>;\n"
		"@compute @workgroup_size(16)\n"
		"fn main(@builtin(global_invocation_id) gid: vec3u, @builtin(local_invocation_index) li: u32,\n"
		"  @builtin(workgroup_id) wid: vec3u) {\n"
		" values[li] = src[gid.x];\n"
		" own[li] = li + 1u;\n"
		" workgroupBarrier();\n"
		" if li < 4u { partial[li] = values[li * 4u] + values[li * 4u + 1u] + values[li * 4u + 2u] + values[li * 4u + 3u]; }\n"
		" dst[64u + gid.x] = own[(li + 15u) % 16u];\n"
		" workgroupBarrier();\n"
		" if li == 0u { dst[wid.x] = partial[0] + partial[1] + partial[2] + partial[3]; }\n"
		"}\n";
	struct emit_resource resources[2];
	uint32_t input[64];
	uint32_t given[128];
	uint32_t expected[128];
	uint32_t index;
	int ran;

	/* The values 7i + 1: a workgroup k sums 1792k + 856, and invocation i reads the one before's number plus 1. */
	memset(expected, 0, sizeof(expected));
	for (index = 0U; index < 64U; index++) {
		input[index] = index * 7U + 1U;
		expected[64U + index] = (index % 16U + 15U) % 16U + 1U;
	}
	for (index = 0U; index < SYNC_GROUPS; index++)
		expected[index] = 1792U * index + 856U;
	memset(given, 0, sizeof(given));
	sync_storage(&resources[0], 0U, input, sizeof(input));
	sync_storage(&resources[1], 1U, given, sizeof(given));
	ran = sync_run("sync-tree", source, resources, 2U, SYNC_GROUPS);
	if (ran)
		sync_compare("sync-tree", given, expected, 128U);
}

/*
 * The workgroup's memory of every shape starts at zero, after another shader
 * filled the memory with ones, for workgroups of 1, 3 and 64 invocations.
 */
static void
sync_zero(void)
{
	static const char dirty[] =
		"@group(0) @binding(0) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> d: array<u32, 4096>;\n"
		"@compute @workgroup_size(64)\n"
		"fn main(@builtin(local_invocation_index) li: u32, @builtin(workgroup_id) wid: vec3u) {\n"
		" for (var i = li; i < 4096u; i += 64u) { d[i] = 0xffffffffu; }\n"
		" workgroupBarrier();\n"
		" dst[wid.x * 64u + li] = d[li * 64u];\n"
		"}\n";
	static const char reading[] =
		"@group(0) @binding(0) var<storage, read_write> dst: array<u32>;\n"
		"@compute @workgroup_size(%u)\n"
		"fn main(@builtin(local_invocation_index) li: u32, @builtin(workgroup_id) wid: vec3u) {\n"
		" if li == 0u {\n"
		"  var bits = u32(w_bool); var seen = 1u;\n"
		"  if any(w_vb) { bits |= 1u; } seen += 3u;\n"
		"  for (var c = 0u; c < 3u; c++) { for (var r = 0u; r < 3u; r++) {\n"
		"   bits |= bitcast<u32>(w_m[c][r]); bits |= bitcast<u32>(w_s.m[c][r]); seen += 2u; } }\n"
		"  for (var i = 0u; i < 3u; i++) { bits |= u32(w_s.b[i]); seen++; }\n"
		"  bits |= u32(atomicLoad(&w_s.a)) | w_1[0]; seen += 2u;\n"
		"  for (var i = 0u; i < 7u; i++) { let x = bitcast<vec4u>(w_7[i]); bits |= x.x | x.y | x.z | x.w; seen += 4u; }\n"
		"  for (var i = 0u; i < 64u; i++) { bits |= atomicLoad(&w_64[i]); seen++; }\n"
		"  for (var i = 0u; i < 100u; i++) { bits |= bitcast<u32>(w_100[i].f) | u32(w_100[i].b); seen += 2u; }\n"
		"  for (var i = 0u; i < 5u; i++) { for (var j = 0u; j < 3u; j++) { bits |= w_nest[i][j]; seen++; } }\n"
		"  for (var i = 0u; i < 1000u; i++) { bits |= bitcast<u32>(w_1000[i]) | bitcast<u32>(w_other[i]); seen += 2u; }\n"
		"  dst[wid.x * 2u] = bits; dst[wid.x * 2u + 1u] = seen;\n"
		" }\n"
		"}\n";
	static const uint32_t sizes[3] = { 1U, 3U, 64U };
	static const uint32_t expected[8] = { 0U, 2334U, 0U, 2334U, 0U, 2334U, 0U, 2334U };
	static char source[SYNC_SOURCE];
	static uint32_t filled[256];
	struct wgsl_emitted emitted;
	struct emit_resource resource;
	uint32_t given[8];
	uint32_t index;
	size_t length;
	int translated;
	int ran;

	/* Each size, the memory filled with ones just before. */
	for (index = 0U; index < 3U; index++) {
		memset(filled, 0, sizeof(filled));
		sync_storage(&resource, 0U, filled, sizeof(filled));
		ran = sync_run("sync-dirty", dirty, &resource, 1U, SYNC_GROUPS);
		if (ran)
			emit_check("sync-dirty", filled[0] == 0xffffffffU && filled[255] == 0xffffffffU, "the memory was not filled");

		length = (size_t)snprintf(source, sizeof(source), "%s", sync_zero_declarations);
		(void)snprintf(source + length, sizeof(source) - length, reading, sizes[index]);
		memset(given, 0xff, sizeof(given));
		sync_storage(&resource, 0U, given, sizeof(given));
		ran = sync_run("sync-zero", source, &resource, 1U, SYNC_GROUPS);
		if (ran)
			sync_compare("sync-zero", given, expected, 8U);

		/* The zeros written, counted in the module. */
		sync_zero_counted(sizes[index]);
	}

	/* The bytes the shader takes, each variable rounded up to 16. */
	length = (size_t)snprintf(source, sizeof(source), "%s", sync_zero_declarations);
	(void)snprintf(source + length, sizeof(source) - length, reading, 1U);
	translated = emit_words("sync-zero-shared", source, NULL, 0U, &emitted);
	if (!translated)
		return;
	emit_check("sync-zero-shared", emitted.shared == SYNC_ZERO_SHARED, "not the bytes of the variables");
	wgsl_emitted_release(&emitted);
}

/*
 * Counts in a shader that only reads one part of each variable the stores of
 * zeros to the workgroup's memory and the loops: 22 stores, for the scalars,
 * vectors and columns of the variables that are no arrays and of one element of
 * each array, and 6 loops, one for each length of the arrays.
 */
static void
sync_zero_counted(
	uint32_t size)
{
	static const char reading[] =
		"@compute @workgroup_size(%u) fn main() {\n"
		" _ = w_bool; _ = w_vb; _ = w_m; _ = w_s.m; _ = w_1[0]; _ = w_7[0]; _ = atomicLoad(&w_64[0]);\n"
		" _ = w_100[0].b; _ = w_nest[0][0]; _ = w_1000[0]; _ = w_other[0];\n"
		"}\n";
	static char source[SYNC_SOURCE];
	static unsigned char marks[SYNC_IDS];
	struct wgsl_emitted emitted;
	const uint32_t *words;
	char detail[SYNC_TEXT];
	uint32_t opcode;
	uint32_t count;
	uint32_t stores;
	uint32_t loops;
	size_t length;
	size_t at;
	int translated;

	/* The module of the reads. */
	length = (size_t)snprintf(source, sizeof(source), "%s", sync_zero_declarations);
	(void)snprintf(source + length, sizeof(source) - length, reading, size);
	translated = emit_words("sync-zero-count", source, NULL, 0U, &emitted);
	if (!translated)
		return;

	/* The Workgroup variables, the chains into them, the zeros and the stores of the one to the other. */
	memset(marks, 0, sizeof(marks));
	words = emitted.words;
	stores = 0U;
	loops = 0U;
	for (at = SYNC_HEADER; at < emitted.count; at += count) {
		opcode = words[at] & 0xffffU;
		count = words[at] >> 16;
		if (count == 0U)
			break;
		if (opcode == SYNC_OP_VARIABLE && words[at + 3U] == SYNC_STORAGE_WORKGROUP && words[at + 2U] < SYNC_IDS)
			marks[words[at + 2U]] = SYNC_ID_MEMORY;
		if (opcode == SYNC_OP_ACCESS_CHAIN && words[at + 3U] < SYNC_IDS && marks[words[at + 3U]] == SYNC_ID_MEMORY)
			marks[words[at + 2U] % SYNC_IDS] = SYNC_ID_MEMORY;
		if (opcode == SYNC_OP_CONSTANT && count == 4U && words[at + 3U] == 0U && words[at + 2U] < SYNC_IDS)
			marks[words[at + 2U]] = SYNC_ID_ZERO;
		if (opcode == SYNC_OP_CONSTANT_NULL && words[at + 2U] < SYNC_IDS)
			marks[words[at + 2U]] = SYNC_ID_ZERO;
		if (opcode == SYNC_OP_STORE && marks[words[at + 1U] % SYNC_IDS] == SYNC_ID_MEMORY &&
		    marks[words[at + 2U] % SYNC_IDS] == SYNC_ID_ZERO)
			stores++;
		if (opcode == SYNC_OP_LOOP_MERGE)
			loops++;
	}
	(void)snprintf(detail, sizeof(detail), "%u stores and %u loops", stores, loops);
	emit_check("sync-zero-count", stores == 22U && loops == 6U, detail);
	wgsl_emitted_release(&emitted);
}

/*
 * Barriers in a loop, and in two loops one in the other: each invocation takes
 * the next one's value three times, or six.
 */
static void
sync_loops(void)
{
	static const char single[] =
		"@group(0) @binding(0) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> a: array<u32, 4>;\n"
		"@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) li: u32) {\n"
		" a[li] = li + 1u;\n"
		" for (var i = 0u; i < 3u; i++) {\n"
		"  workgroupBarrier(); let next = a[(li + 1u) % 4u]; workgroupBarrier(); a[li] = next;\n"
		" }\n"
		" dst[li] = a[li];\n"
		"}\n";
	static const char nested[] =
		"@group(0) @binding(0) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> a: array<u32, 4>;\n"
		"@compute @workgroup_size(4) fn main(@builtin(local_invocation_index) li: u32) {\n"
		" a[li] = li + 1u;\n"
		" for (var i = 0u; i < 2u; i++) { for (var j = 0u; j < 3u; j++) {\n"
		"  workgroupBarrier(); let next = a[(li + 1u) % 4u]; workgroupBarrier(); a[li] = next;\n"
		" } }\n"
		" dst[li] = a[li];\n"
		"}\n";
	static const uint32_t thrice[4] = { 4U, 1U, 2U, 3U };
	static const uint32_t six[4] = { 3U, 4U, 1U, 2U };
	struct emit_resource resource;
	uint32_t given[4];
	int ran;

	/* One loop, which every front end takes. */
	memset(given, 0, sizeof(given));
	sync_storage(&resource, 0U, given, sizeof(given));
	ran = sync_run("sync-loop", single, &resource, 1U, 1U);
	if (ran)
		sync_compare("sync-loop", given, thrice, 4U);

	/* Two loops, which the drivers' front end may refuse for its barrier in a loop. */
	memset(given, 0, sizeof(given));
	sync_storage(&resource, 0U, given, sizeof(given));
	emit_driver_refuses("workgroup barrier in a loop not every invocation enters");
	ran = sync_run("sync-loops", nested, &resource, 1U, 1U);
	if (ran)
		sync_compare("sync-loops", given, six, 4U);
}

/* workgroupUniformLoad of a count that a loop takes, of an atomic and of an array. */
static void
sync_uniform(void)
{
	static const char source[] =
		"@group(0) @binding(0) var<storage> src: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> n: u32;\n"
		"var<workgroup> c: atomic<u32>;\n"
		"var<workgroup> t: array<u32, 3>;\n"
		"@compute @workgroup_size(8) fn main(@builtin(local_invocation_index) li: u32) {\n"
		" if li == 0u { n = src[0]; t[0] = 9u; t[1] = 8u; t[2] = src[1]; }\n"
		" let k = workgroupUniformLoad(&n);\n"
		" for (var i = 0u; i < k; i++) { atomicAdd(&c, 1u); workgroupBarrier(); }\n"
		" let total = workgroupUniformLoad(&c);\n"
		" let v = workgroupUniformLoad(&t);\n"
		" if li == 1u { dst[0] = total; dst[1] = k; dst[2] = v[0] + v[2] * 100u; }\n"
		"}\n";
	static const uint32_t expected[3] = { 40U, 5U, 309U };
	struct emit_resource resources[2];
	uint32_t input[2];
	uint32_t given[3];
	int ran;

	/* Five turns of eight invocations. */
	input[0] = 5U;
	input[1] = 3U;
	memset(given, 0, sizeof(given));
	sync_storage(&resources[0], 0U, input, sizeof(input));
	sync_storage(&resources[1], 1U, given, sizeof(given));
	ran = sync_run("sync-uniform", source, resources, 2U, 1U);
	if (ran)
		sync_compare("sync-uniform", given, expected, 3U);
}

/*
 * arrayLength of bindings with no byte left over, with bytes left over, and of
 * one element; through a let and a pointer parameter too.
 */
static void
sync_lengths(void)
{
	static const char source[] =
		"struct B { n: u32, items: array<vec4u> }\n"
		"@group(0) @binding(0) var<storage> b: B;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<u32>;\n"
		"@group(0) @binding(2) var<storage> words: array<u32>;\n"
		"@group(0) @binding(3) var<storage> triples: array<array<u32, 3>>;\n"
		"@group(0) @binding(4) var<storage, read_write> more: array<array<u32, 3>>;\n"
		"fn count(p: ptr<storage, array<u32>, read>) -> u32 { return arrayLength(p); }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		" dst[0] = arrayLength(&b.items);\n"
		" let p = &b.items;\n"
		" dst[1] = arrayLength(p);\n"
		" dst[2] = arrayLength(&words);\n"
		" dst[3] = count(&words);\n"
		" dst[4] = arrayLength(&triples);\n"
		" dst[5] = arrayLength(&more);\n"
		" dst[6] = arrayLength(&dst);\n"
		" dst[7] = more[arrayLength(&more) - 1u][0] + b.items[arrayLength(&b.items) - 1u].x;\n"
		"}\n";
	static const uint32_t expected[8] = { 2U, 2U, 1U, 1U, 3U, 3U, 8U, 12U };
	struct emit_resource resources[5];
	uint32_t block[14];
	uint32_t given[8];
	uint32_t words[1];
	uint32_t triples[9];
	uint32_t more[10];
	int ran;

	/*
	 * 56 bytes are 16 and two elements of 16 with 8 over; 36 are three triples,
	 * 40 are three with 4 over.  The last items: more[2][0] is word 6 (7), and
	 * b.items[1].x is word 8 of the block (5).
	 */
	memset(block, 0, sizeof(block));
	memset(given, 0, sizeof(given));
	memset(triples, 0, sizeof(triples));
	memset(more, 0, sizeof(more));
	words[0] = 1U;
	block[8] = 5U;
	more[6] = 7U;
	sync_storage(&resources[0], 0U, block, sizeof(block));
	sync_storage(&resources[1], 1U, given, sizeof(given));
	sync_storage(&resources[2], 2U, words, sizeof(words));
	sync_storage(&resources[3], 3U, triples, sizeof(triples));
	sync_storage(&resources[4], 4U, more, sizeof(more));
	ran = sync_run("sync-lengths", source, resources, 5U, 1U);
	if (ran)
		sync_compare("sync-lengths", given, expected, 8U);
}

/*
 * A compare and exchange that does not match, its result kept in a variable,
 * and whole structures of bools in the workgroup's memory.
 */
static void
sync_values(void)
{
	static const char source[] =
		"struct T { a: vec2<bool>, b: f32, c: array<bool, 2> }\n"
		"@group(0) @binding(0) var<storage> src: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> dst: array<u32>;\n"
		"var<workgroup> w: atomic<u32>;\n"
		"var<workgroup> t: T;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		" atomicStore(&w, 5u);\n"
		" var r = atomicCompareExchangeWeak(&w, 4u, 9u);\n"
		" dst[0] = r.old_value; dst[1] = u32(r.exchanged); dst[2] = atomicLoad(&w);\n"
		" t = T(vec2<bool>(true, false), 2.5, array<bool, 2>(false, true));\n"
		" let u = t;\n"
		" dst[3] = u32(u.a.x) + 2u * u32(u.a.y) + 4u * u32(u.c[0]) + 8u * u32(u.c[1]);\n"
		" dst[4] = bitcast<u32>(u.b);\n"
		" t.a.y = true; t.c[src[0]] = true;\n"
		" dst[5] = u32(t.a.y) + 2u * u32(t.c[0]) + 4u * u32(all(t.a));\n"
		"}\n";
	static const uint32_t expected[6] = { 5U, 0U, 5U, 9U, 0x40200000U, 7U };
	struct emit_resource resources[2];
	uint32_t input[1];
	uint32_t given[6];
	int ran;

	/* The index of the written element of the array of bools is read at run time. */
	input[0] = 0U;
	memset(given, 0, sizeof(given));
	sync_storage(&resources[0], 0U, input, sizeof(input));
	sync_storage(&resources[1], 1U, given, sizeof(given));
	ran = sync_run("sync-values", source, resources, 2U, 1U);
	if (ran)
		sync_compare("sync-values", given, expected, 6U);
}

/* The atomics of a fragment shader that discards are not performed, and the others are. */
static void
sync_discard(void)
{
	static const char half[] =
		"@group(0) @binding(0) var<storage, read_write> s: array<atomic<u32>, 4>;\n"
		"@vertex fn vs(@location(0) p: vec4f) -> @builtin(position) vec4f { return p; }\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		" if p.x > 8.0 { discard; }\n"
		" atomicAdd(&s[0], 1u);\n"
		" let old = atomicAdd(&s[1], 1u);\n"
		" let r = atomicCompareExchangeWeak(&s[2], 0u, 7u);\n"
		" atomicStore(&s[3], 5u);\n"
		" return vec4f(1.0, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const char whole[] =
		"@group(0) @binding(0) var<storage, read_write> s: array<atomic<u32>, 4>;\n"
		"@vertex fn vs(@location(0) p: vec4f) -> @builtin(position) vec4f { return p; }\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		" if p.x > -1.0 { discard; }\n"
		" atomicAdd(&s[0], 1u);\n"
		" let old = atomicAdd(&s[1], 1u);\n"
		" let r = atomicCompareExchangeWeak(&s[2], 0u, 7u);\n"
		" atomicStore(&s[3], 5u);\n"
		" return vec4f(1.0, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const uint32_t halved[4] = { 128U, 128U, 7U, 5U };
	static const uint32_t none[4] = { 0U, 0U, 0U, 0U };

	/* The left half's 128 fragments count; with every fragment discarded nothing is written. */
	sync_discard_picture("sync-discard-half", half, halved, 0xff0000ffU);
	sync_discard_picture("sync-discard-whole", whole, none, 0U);
}

/* Draws the full picture with the buffer the fragments write, and compares both. */
static void
sync_discard_picture(
	const char *name,
	const char *source,
	const uint32_t *expected,
	uint32_t red)
{
	static const float positions[24] = {
		-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
		1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f
	};
	static struct emit_picture picture;
	struct emit_input input;
	struct emit_resource resource;
	uint32_t buffer[4];
	uint32_t pixel;
	uint32_t index;
	int drawn;

	/* The quad of the whole picture and the buffer, zero. */
	memset(&picture, 0, sizeof(picture));
	memset(buffer, 0, sizeof(buffer));
	input.location = 0U;
	input.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	input.stride = 16U;
	input.data = positions;
	sync_storage(&resource, 0U, buffer, sizeof(buffer));
	picture.inputs = &input;
	picture.input_count = 1U;
	picture.resources = &resource;
	picture.resource_count = 1U;
	picture.vertices = 6U;
	drawn = emit_draw(name, source, &picture);
	if (!drawn)
		return;

	/* The words, and the left half of the picture red where it was not discarded. */
	sync_compare(name, buffer, expected, 4U);
	for (index = 0U; index < SYNC_SIDE * SYNC_SIDE; index++) {
		pixel = 0U;
		if (index % SYNC_SIDE < SYNC_SIDE / 2U)
			pixel = red;
		if (picture.pixels[index] == pixel)
			continue;
		emit_check(name, 0, "a pixel is not as expected");
		break;
	}
}
