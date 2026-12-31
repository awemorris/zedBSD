/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation as a whole: every correct module the tests of
 * the check and the validation read, with each of its functions that is no
 * entry point called from an entry point made for it, is translated, checked
 * by spirv-val and read by the drivers' front ends.  A translation may refuse
 * only for the page's mistake or the module's size, and a front end only for
 * what the drivers do not take.
 *
 * WGSL_COLLECT_DIR names the directory the sources are in, one file each
 * (browser-wgsl-emit-whole-collect.c).
 *
 * The loops whose turns are known are translated without counting code, the
 * others and every loop inside one of them with it, and each of them is run on
 * lavapipe.  The four features a
 * source may require are each translated, and run where buffers hold them.
 */

#include "browser-wgsl-emit-host-test.h"
#include "browser-wgsl-emit-chain.h"

#include "wgsl/emit-internal.h"
#include "wgsl/tree.h"
#include "wgsl/type.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a source with its made entry point, and of one of its pieces. */
#define WHOLE_SOURCE		(64U * 1024U)
#define WHOLE_PIECE		4096U

/* The most bindings and settings a translation is given, and the most distinct answers counted. */
#define WHOLE_BINDINGS		128U
#define WHOLE_SETTINGS		64U
#define WHOLE_ANSWERS		64U

/* The front ends' refusals one module may meet. */
#define WHOLE_REFUSALS		8U

/* The text of the translation's refusal of a storage texture of a format that needs a feature. */
#define WHOLE_FORMAT_REFUSED	"this storage texture needs a feature that is not available"

/* The most parameters a made call passes. */
#define WHOLE_PARAMETERS	64U

/* A loop form: the functions before main, main's statements adding into s, the value s ends with, and whether it counts. */
struct whole_loop {
	const char *before;
	const char *body;
	uint32_t value;
	int counted;
};

/* A source read, checked and validated. */
struct whole_source {
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
};

/* Text being made. */
struct whole_text {
	char bytes[WHOLE_SOURCE];
	size_t length;
	int full;
};

/* One answer of the translation or a front end, and how often it came. */
struct whole_answer {
	char text[160];
	char example[64];
	unsigned count;
};

static void whole_requires(void);
static void whole_loops(void);
static void whole_loop_case(const char *name, const struct whole_loop *form);
static void whole_loop_many(void);
static int whole_counts(const char *name, const char *source);
static void whole_module(const char *label, const char *source, size_t length);
static int whole_open(const char *source, size_t length, struct whole_source *opened);
static void whole_close(struct whole_source *opened);
static void whole_function(const char *label, const char *source, size_t length, const struct whole_source *opened, uint32_t function);
static int whole_wrapper(const struct whole_source *opened, uint32_t function, int stage, const char *source, size_t length, struct whole_text *text);
static int whole_argument(const struct whole_source *opened, uint32_t parameter, int stage, unsigned number, struct whole_text *globals, struct whole_text *body, struct whole_text *call);
static void whole_translate(const char *label, const struct whole_source *opened, const struct wgsl_entry *entry);
static void whole_read(const char *label, const struct wgsl_emitted *emitted, uint32_t shader);
static void whole_add(struct whole_text *text, const char *format, ...);
static void whole_answer(struct whole_answer *answers, const char *text, const char *example);
static void whole_report(const char *title, const struct whole_answer *answers);

/* A front end's refusal that the drivers' limits give. */
struct whole_known {
	const char *driver;
	const char *reason;
};

/*
 * What the drivers do not take: no texture in a compute shader and no storage
 * image (nvrtx), no SampleMask input or output (VideoCore), no SampleId input
 * and no Sample interpolation (all but Mali), no barrier in a loop some
 * invocations may not enter (nvrtx), no array of more than 256 scalars in the
 * invocation's own memory, which the validation's cases at the language's byte
 * limit have, and what PowerVR's compiler refuses (composites of more than 16
 * scalars, storage images, gather, sample mask).
 */
static const struct whole_known whole_known_refusals[] = {
	{ "PowerVR", EMIT_POWERVR_REFUSED },
	{ "VideoCore", "variable in a storage class that is not lowered" },
	{ "VideoCore", "decoration that is not interpreted" },
	{ "VideoCore", "store to an output that is neither located nor the Position or PointSize builtin" },
	{ "i915", "variable in a storage class that is not lowered" },
	{ "i915", "decoration that is not interpreted" },
	{ "nvrtx", "image or sampler access in a compute shader" },
	{ "nvrtx", "instruction with execution semantics is not lowered" },
	{ "nvrtx", "workgroup barrier in a loop not every invocation enters" },
	{ "nvrtx", "variable in a storage class that is not lowered" },
	{ "nvrtx", "decoration that is not interpreted" },
	{ "amdrdna", "variable in a storage class that is not lowered" },
	{ "amdrdna", "decoration that is not interpreted" },
	{ "GHCI", "variable in a storage class that is not lowered" },
	{ "GHCI", "decoration that is not interpreted" },
	{ "VideoCore", "null constant of a type not made of scalars" },
	{ "i915", "null constant of a type not made of scalars" },
	{ "nvrtx", "null constant of a type not made of scalars" },
	{ "amdrdna", "null constant of a type not made of scalars" },
	{ "GHCI", "null constant of a type not made of scalars" }
};

/* The turns of one run's counted loops, the constant counting code starts from. */
#define WHOLE_TURNS		1000000U

/* Forms whose turns are known before they run, each value worked out from the statements. */
static const struct whole_loop whole_known_loops[] = {
	{ "", "for (var i = 0u; i < 10u; i++) { s += i; }", 45U, 0 },
	{ "", "for (var i = 0; i < 10; i++) { s += u32(i); }", 45U, 0 },
	{ "", "for (var i = 1u; i <= 10u; i++) { s += i; }", 55U, 0 },
	{ "", "for (var i = 10i; i > 0i; i--) { s += u32(i); }", 55U, 0 },
	{ "", "for (var i = 10i; i >= 0i; i--) { s += u32(i); }", 55U, 0 },
	{ "", "for (var i = 0u; i != 12u; i += 3u) { s += i; }", 18U, 0 },
	{ "", "for (var i = 0u; i < 100u; i += 7u) { s += 1u; }", 15U, 0 },
	{ "", "for (var i = 20i; i > -20i; i -= 4i) { s += 1u; }", 10U, 0 },
	{ "", "for (var i = 0u; 10u > i; i++) { s += i; }", 45U, 0 },
	{ "", "for (var i = 5i; 0i != i; i--) { s += u32(i); }", 15U, 0 },
	{ "const n = 6u;\n", "for (var i = 0u; i < n; i++) { s += 2u; }", 12U, 0 },
	{ "", "for (var i = 0u; i < 4u * 4u; i++) { s += 1u; }", 16U, 0 },
	{ "", "for (var i = 8u; i < 8u; i++) { s += 1u; } s += 3u;", 3U, 0 },
	{ "", "for (var i = -2147483647i; i < -2147483644i; i++) { s += 1u; }", 3U, 0 },
	{ "", "for (var i = 4294967290u; i < 4294967294u; i++) { s += 1u; }", 4U, 0 },
	{ "", "for (var i = 0u; i < 4u; i++) { workgroupBarrier(); s += 1u; }", 4U, 0 },
	{ "", "for (var i = 0u; i < 8u; i++) { for (var j = 0u; j < 8u; j++) { s += i * j; } }", 784U, 0 },
	{ "override n = 5u;\n", "for (var i = 0u; i < n; i++) { s += i; }", 10U, 0 },
	{ "", "for (var i = 0u; i < 100u; i++) { if i == 5u { break; } s += 1u; }", 5U, 0 },
	{ "", "for (var i = 0u; i < 10u; i++) { if i % 2u == 0u { continue; } s += i; }", 25U, 0 }
};

/*
 * Forms whose turns are not known: the body writes the variable or a pointer
 * to it does, a bound is not a constant, the variable would wrap, a != is not
 * met in whole steps, the loop is no for of that shape, or the loops in loops
 * take more than 65,536 turns.  A loop that would not end takes the 1,000,000.
 */
static const struct whole_loop whole_unknown_loops[] = {
	{ "", "for (var i = 0u; i < 10u; i++) { i += 1u; s += 1u; }", 5U, 1 },
	{ "", "for (var i = 0u; i < 10u; i++) { if i == 3u { i = 8u; } s += i; }", 20U, 1 },
	{ "", "for (var i = 0u; i < 10u; i++) { i++; s += 1u; }", 5U, 1 },
	{ "", "for (var i = 0u; i < 10u; i++) { let p = &i; *p += 1u; s += 1u; }", 5U, 1 },
	{ "fn bump(p: ptr<function, u32>) { *p += 1u; }\n", "for (var i = 0u; i < 10u; i++) { bump(&i); s += 1u; }", 5U, 1 },
	{ "", "var d = 2u; for (var i = 0u; i < 10u; i += d) { s += 1u; }", 5U, 1 },
	{ "", "var n = 10u; for (var i = 0u; i < n; i++) { s += 1u; }", 10U, 1 },
	{ "", "var a = 3u; for (var i = a; i < 10u; i++) { s += 1u; }", 7U, 1 },
	{ "", "for (var i = 0u; i != 10u; i += 3u) { s += 1u; }", WHOLE_TURNS, 1 },
	{ "", "for (var i = 0u; i <= 0xffffffffu; i += 0x40000000u) { s += 1u; if s == 7u { break; } }", 7U, 1 },
	{ "", "for (var i = 2147483640i; i <= 2147483647i; i++) { s += 1u; if s == 20u { break; } }", 20U, 1 },
	{ "", "for (var i = 3u; i >= 0u; i--) { s += 1u; if s == 9u { break; } }", 9U, 1 },
	{ "", "for (var i = 0u; i < 100000u; i++) { s += 1u; }", 100000U, 1 },
	{ "", "for (var i = 0u; i < 300u; i++) { for (var j = 0u; j < 300u; j++) { s += 1u; } }", 90000U, 1 },
	{ "", "var i = 0u; while i < 10u { s += i; i++; }", 45U, 1 },
	{ "", "var i = 0u; loop { if i >= 10u { break; } s += i; i++; }", 45U, 1 },
	{ "", "for (var i = 0u; ; i++) { if i == 7u { break; } s += 1u; }", 7U, 1 },
	{ "", "for (var i = 1u; i < 100u; i *= 2u) { s += 1u; }", 7U, 1 },
	{ "", "var k = 0u; for (var i = 0u; k < 5u; i++) { k++; s += i; }", 10U, 1 },
	{ "", "var k = 0u; for (var i = 0u; i < 10u; k++) { i += 2u; s += 1u; }", 5U, 1 }
};

/* What came of the translations. */
static struct whole_answer whole_refusals[WHOLE_ANSWERS];
static struct whole_answer whole_drivers[WHOLE_ANSWERS];
static unsigned whole_modules;
static unsigned whole_entries;
static unsigned whole_functions;
static unsigned whole_unwrapped;
static size_t whole_most_words;
static uint32_t whole_most_ids;

/*
 * Translates every correct module of the collected sources.
 */
void
emit_whole_cases(void)
{
	static char source[WHOLE_SOURCE];
	const char *directory;
	struct dirent **names;
	char path[WHOLE_PIECE];
	FILE *file;
	size_t length;
	int count;
	int index;

	/* The features a source may require, the loops' turns and a workgroup past 32 bits. */
	whole_requires();
	whole_loops();
	emit_refused("whole-workgroup-too-large", "@compute @workgroup_size(2147483648u, 2u) fn main() { }", EINVAL,
		     "the workgroup has more invocations than a u32 counts");

	/* The collected sources. */
	directory = getenv("WGSL_COLLECT_DIR");
	names = NULL;
	count = 0;
	if (directory != NULL)
		count = scandir(directory, &names, NULL, alphasort);
	if (count <= 0) {
		emit_check("whole-collected", 0, "no collected sources");
		return;
	}

	/* Each source. */
	for (index = 0; index < count; index++) {
		if (names[index]->d_name[0] == '.') {
			free(names[index]);
			continue;
		}
		(void)snprintf(path, sizeof(path), "%s/%s", directory, names[index]->d_name);
		file = fopen(path, "rb");
		length = 0U;
		if (file != NULL) {
			length = fread(source, 1U, sizeof(source) - 1U, file);
			(void)fclose(file);
		}
		source[length] = '\0';
		whole_module(names[index]->d_name, source, length);
		free(names[index]);
	}
	free(names);

	/* What came of them. */
	printf("whole: %u correct modules, %u entry points and %u made calls translated, %u functions not callable\n",
	       whole_modules, whole_entries, whole_functions, whole_unwrapped);
	printf("whole: the most words %zu, the most ids %u\n", whole_most_words, whole_most_ids);
	whole_report("refused by the translation", whole_refusals);
	whole_report("refused by a driver", whole_drivers);
	emit_check("whole-collected", whole_modules > 100U, "too few correct modules");
}

/*
 * The four features a source may require: pointers to every space as
 * parameters and access through them, the dot products of packed bytes, and
 * storage textures that are read.
 */
static void
whole_requires(void)
{
	static const char *pointers =
		"requires unrestricted_pointer_parameters, pointer_composite_access;\n"
		"struct S { a: u32, v: vec3u, arr: array<u32, 4> }\n"
		"@group(0) @binding(0) var<storage> zin: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> zout: array<u32>;\n"
		"var<private> pa: u32;\n"
		"var<private> pv: S;\n"
		"var<workgroup> wg: array<u32, 4>;\n"
		"fn add_storage(p: ptr<storage, array<u32>, read_write>, k: u32) { p[k] += 100u; }\n"
		"fn add_workgroup(p: ptr<workgroup, u32>) { *p += 7u; }\n"
		"fn add_private(p: ptr<private, u32>, q: ptr<private, vec3u>) { *p += 2u; q.y += 5u; q[2] = q.x + q.y; }\n"
		"fn add_function(p: ptr<function, S>) { p.a += 1u; p.v.x = 10u; p.v.z = 3u; p.arr[p.v.x - 9u] = 6u; let w = p.v.xy; p.arr[3] = w.x + w.y; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var s: S; s.a = zin[0]; add_function(&s);\n"
		"  add_private(&pa, &pv.v);\n"
		"  wg[2] = 1u; add_workgroup(&wg[2]);\n"
		"  zout[5] = 1u; add_storage(&zout, 5u);\n"
		"  let ps = &s; let parr = &s.arr; let pvv = &pv.v;\n"
		"  zout[0] = ps.a; zout[1] = ps.v.x + parr[1]; zout[2] = parr[3]; zout[3] = pa;\n"
		"  zout[4] = pvv.y * 100u + pvv.z + pvv[1]; zout[6] = wg[2]; zout[7] = ps.v.yz.y;\n"
		"}\n";
	static const char *uniform_pointers =
		"requires unrestricted_pointer_parameters;\n"
		"struct U { v: vec4f, m: mat2x2f }\n"
		"@group(0) @binding(0) var<uniform> u: U;\n"
		"@group(0) @binding(1) var<storage, read_write> zout: array<f32>;\n"
		"fn f(p: ptr<uniform, vec4f>, m: ptr<uniform, mat2x2f>) -> f32 { return p.x + (*m)[1].y; }\n"
		"@compute @workgroup_size(1) fn main() { zout[0] = f(&u.v, &u.m); }\n";
	static const char *packed =
		"requires packed_4x8_integer_dot_product;\n"
		"@group(0) @binding(0) var<storage> zin: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> zout: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  zout[0] = dot4U8Packed(zin[0], zin[1]); zout[1] = bitcast<u32>(dot4I8Packed(zin[2], zin[1]));\n"
		"}\n";
	static const char *textures =
		"requires readonly_and_readwrite_storage_textures;\n"
		"@group(0) @binding(0) var r: texture_storage_2d<r32uint, read>;\n"
		"@group(0) @binding(1) var w: texture_storage_2d<r32float, read_write>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  textureStore(w, vec2u(), textureLoad(w, vec2u()) + vec4f(f32(textureLoad(r, vec2u()).x)));\n"
		"}\n";
	static const uint32_t pointer_input[1] = { 3U };
	static const uint32_t pointer_expected[8] = { 4U, 16U, 10U, 2U, 510U, 101U, 8U, 3U };
	static const uint32_t packed_input[3] = { 0x01020304U, 0x05060708U, 0xff020304U };
	static const uint32_t packed_expected[2] = { 70U, 60U };

	/* Through every pointer, the values the statements give. */
	emit_run("whole-requires-pointers", pointers, pointer_input, 1U, pointer_expected, 8U);
	(void)emit_only("whole-requires-uniform-pointers", uniform_pointers, "main");

	/* 4 * 8 + 3 * 7 + 2 * 6 + 1 * 5 = 70; with the top byte of x -1 as i8, -1 * 5 makes it 60. */
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	emit_run("whole-requires-packed", packed, packed_input, 3U, packed_expected, 2U);

	/* The drivers that take no storage image in a compute shader refuse it. */
	emit_driver_refuses_by("nvrtx", "image or sampler access in a compute shader");
	emit_driver_refuses_by("nvrtx", "instruction with execution semantics is not lowered");
	emit_driver_refuses_by("PowerVR", EMIT_POWERVR_REFUSED);
	(void)emit_only("whole-requires-textures", textures, "main");
}

/* Each form of the two lists, and loops that together take more than the count. */
static void
whole_loops(void)
{
	char name[64];
	size_t index;

	for (index = 0U; index < sizeof(whole_known_loops) / sizeof(whole_known_loops[0]); index++) {
		(void)snprintf(name, sizeof(name), "whole-known-loop-%zu", index);
		whole_loop_case(name, &whole_known_loops[index]);
	}
	for (index = 0U; index < sizeof(whole_unknown_loops) / sizeof(whole_unknown_loops[0]); index++) {
		(void)snprintf(name, sizeof(name), "whole-unknown-loop-%zu", index);
		whole_loop_case(name, &whole_unknown_loops[index]);
	}
	whole_loop_many();
}

/* One form: whether its module counts, and its value. */
static void
whole_loop_case(
	const char *name,
	const struct whole_loop *form)
{
	static const uint32_t input[1] = { 0U };
	char source[WHOLE_PIECE];
	int counts;

	(void)snprintf(source, sizeof(source),
		       "@group(0) @binding(0) var<storage> zin: array<u32>;\n"
		       "@group(0) @binding(1) var<storage, read_write> zout: array<u32>;\n"
		       "%s@compute @workgroup_size(1) fn main() { var s = 0u; %s zout[0] = s + zin[0]; }\n",
		       form->before, form->body);
	counts = whole_counts(name, source);
	emit_check(name, counts == form->counted, "counting code where none should be, or none where it should");
	emit_run(name, source, input, 1U, &form->value, 1U);
}

/*
 * Loops in loops of known turns and in loops that count.  Outside any loop
 * that counts, 32 calls of 4,096 by 16 turns take more than 2,000,000 turns
 * with no counting code: the sum of a ^ b over b < 16 is 16 (a & ~15) + 120,
 * so over a < 4,096 it is 134,184,960, and 32 times that 4,293,918,720.
 * Inside a loop that counts, also across a call, every loop counts: each of
 * the outer turns then takes 1 + 65,537, 15 of them 983,070, and the 16th one
 * takes 1 and leaves 16,929 to the inner loop, so s is 15 * 65,536 + 16,929.
 */
static void
whole_loop_many(void)
{
	static const char *head =
		"@group(0) @binding(0) var<storage> zin: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> zout: array<u32>;\n";
	static const char *nest =
		"fn nest() -> u32 { var t = 0u;\n"
		"  for (var a = 0u; a < 4096u; a++) { for (var b = 0u; b < 16u; b++) { t += a ^ b; } }\n"
		"  return t; }\n"
		"@compute @workgroup_size(1) fn main() { var s = 0u;\n";
	static const char *inside =
		"@compute @workgroup_size(1) fn main() { var s = 0u; var n = 32u;\n"
		"  for (var r = 0u; r < n; r++) { for (var a = 0u; a < 65536u; a++) { s += 1u; } }\n"
		"  zout[0] = s + zin[0];\n"
		"}\n";
	static const char *across =
		"fn inner() -> u32 { var t = 0u; for (var a = 0u; a < 65536u; a++) { t += 1u; } return t; }\n"
		"@compute @workgroup_size(1) fn main() { var s = 0u; var n = 32u;\n"
		"  for (var r = 0u; r < n; r++) { s += inner(); }\n"
		"  zout[0] = s + zin[0];\n"
		"}\n";
	static const uint32_t input[1] = { 0U };
	static const uint32_t all = 4293918720U;
	static const uint32_t counted = 999969U;
	static char source[WHOLE_PIECE];
	size_t length;
	unsigned call;
	int counts;

	/* The calls one after another. */
	(void)snprintf(source, sizeof(source), "%s%s", head, nest);
	for (call = 0U; call < 32U; call++) {
		length = strlen(source);
		(void)snprintf(source + length, sizeof(source) - length, "  s += nest();\n");
	}
	length = strlen(source);
	(void)snprintf(source + length, sizeof(source) - length, "  zout[0] = s + zin[0];\n}\n");
	counts = whole_counts("whole-loop-many", source);
	emit_check("whole-loop-many", counts == 0, "counting code outside every loop that counts");
	emit_run("whole-loop-many", source, input, 1U, &all, 1U);

	/* The loop of known turns inside one that counts, written there or in a function called there. */
	(void)snprintf(source, sizeof(source), "%s%s", head, inside);
	counts = whole_counts("whole-loop-inside", source);
	emit_check("whole-loop-inside", counts == 1, "no counting code");
	emit_run("whole-loop-inside", source, input, 1U, &counted, 1U);
	(void)snprintf(source, sizeof(source), "%s%s", head, across);
	counts = whole_counts("whole-loop-across", source);
	emit_check("whole-loop-across", counts == 1, "no counting code");
	emit_run("whole-loop-across", source, input, 1U, &counted, 1U);
}

/* Whether a source's module has the constant counting code starts from. */
static int
whole_counts(
	const char *name,
	const char *source)
{
	struct wgsl_emitted emitted;
	const uint32_t *words;
	uint32_t length;
	size_t at;
	int translated;
	int counts;

	translated = emit_words(name, source, "main", 0U, &emitted);
	if (!translated)
		return -1;
	words = emitted.words;
	counts = 0;
	for (at = 5U; at < emitted.count; at += length) {
		length = words[at] >> 16;
		if (length == 0U)
			break;
		if ((words[at] & 0xffffU) == 43U && length == 4U && words[at + 3U] == WHOLE_TURNS)
			counts = 1;
	}
	wgsl_emitted_release(&emitted);

	/* Succeeded: whether it counts. */
	return counts;
}

/* Translates one source's entry points and calls of its functions, when it is correct. */
static void
whole_module(
	const char *label,
	const char *source,
	size_t length)
{
	const struct wgsl_entry *entries;
	struct whole_source opened;
	const struct wgsl_node *nodes;
	uint32_t node;
	size_t index;
	size_t count;
	int ready;
	int entry;

	/* A source with a mistake is not this test's. */
	ready = whole_open(source, length, &opened);
	if (!ready)
		return;
	whole_modules++;

	/* Its entry points. */
	entries = (const struct wgsl_entry *)opened.validated->entries.items;
	count = opened.validated->entries.count;
	for (index = 0U; index < count; index++) {
		whole_entries++;
		whole_translate(label, &opened, &entries[index]);
	}

	/* A call of each function that is no entry point. */
	nodes = opened.module->nodes;
	for (node = nodes[opened.module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_FUNCTION)
			continue;
		entry = 0;
		for (index = 0U; index < count; index++) {
			if (entries[index].function == node)
				entry = 1;
		}
		if (entry == 0)
			whole_function(label, source, length, &opened, node);
	}
	whole_close(&opened);
}

/* Reads, checks and validates a source. */
static int
whole_open(
	const char *source,
	size_t length,
	struct whole_source *opened)
{
	struct wgsl_error error;
	int status;

	/* The three stages. */
	memset(opened, 0, sizeof(*opened));
	status = wgsl_module_read(source, length, &opened->module, &error);
	if (status == 0)
		status = wgsl_module_check(opened->module, &opened->checked, &error);
	if (status == 0)
		status = wgsl_module_validate(opened->checked, &opened->validated, &error);
	if (status != 0) {
		whole_close(opened);
		return 0;
	}

	/* Succeeded: a correct module. */
	return 1;
}

/* Lets what was opened go. */
static void
whole_close(
	struct whole_source *opened)
{
	/* In the reverse order, each of them may be missing. */
	wgsl_validated_free(opened->validated);
	wgsl_checked_free(opened->checked);
	wgsl_module_free(opened->module);
	memset(opened, 0, sizeof(*opened));
}

/* Makes an entry point of the first stage that may call a function, and translates it. */
static void
whole_function(
	const char *label,
	const char *source,
	size_t length,
	const struct whole_source *opened,
	uint32_t function)
{
	static const int stages[3] = { WGSL_SHADER_COMPUTE, WGSL_SHADER_FRAGMENT, WGSL_SHADER_VERTEX };
	static struct whole_text text;
	const struct wgsl_entry *entries;
	struct whole_source wrapped;
	const char *name;
	size_t name_length;
	size_t index;
	size_t round;
	int made;
	int ready;

	/* Each stage in turn until one reads, checks and validates. */
	for (round = 0U; round < 3U; round++) {
		made = whole_wrapper(opened, function, stages[round], source, length, &text);
		if (!made)
			break;
		ready = whole_open(text.bytes, text.length, &wrapped);
		if (!ready)
			continue;

		/* The made entry point is the one named zz_main. */
		entries = (const struct wgsl_entry *)wrapped.validated->entries.items;
		for (index = 0U; index < wrapped.validated->entries.count; index++) {
			name = wgsl_module_text(wrapped.module, wrapped.module->nodes[entries[index].function].token, &name_length);
			if (name_length != 7U || memcmp(name, "zz_main", 7U) != 0)
				continue;
			whole_functions++;
			whole_translate(label, &wrapped, &entries[index]);
		}
		whole_close(&wrapped);
		return;
	}

	/* No stage may call it. */
	whole_unwrapped++;
}

/* Writes the source followed by an entry point of one stage that calls the function; 0 when it cannot. */
static int
whole_wrapper(
	const struct whole_source *opened,
	uint32_t function,
	int stage,
	const char *source,
	size_t length,
	struct whole_text *text)
{
	static struct whole_text globals;
	static struct whole_text body;
	static struct whole_text call;
	const struct wgsl_node *nodes;
	const char *name;
	size_t name_length;
	uint32_t parameter;
	unsigned number;
	int made;

	/* The arguments, the variables they need and the call. */
	nodes = opened->module->nodes;
	name = wgsl_module_text(opened->module, nodes[function].token, &name_length);
	globals.length = 0U;
	body.length = 0U;
	call.length = 0U;
	globals.full = 0;
	body.full = 0;
	call.full = 0;
	globals.bytes[0] = '\0';
	body.bytes[0] = '\0';
	call.bytes[0] = '\0';
	if (nodes[function].b != 0U)
		whole_add(&call, "_ = ");
	whole_add(&call, "%.*s(", (int)name_length, name);
	number = 0U;
	for (parameter = nodes[function].a; parameter != 0U; parameter = nodes[parameter].next) {
		if (number != 0U)
			whole_add(&call, ", ");
		made = whole_argument(opened, parameter, stage, number, &globals, &body, &call);
		if (!made || number >= WHOLE_PARAMETERS)
			return 0;
		number++;
	}
	whole_add(&call, ");");

	/* The source, the variables and the entry point. */
	text->length = 0U;
	text->full = 0;
	whole_add(text, "%.*s\n%s", (int)length, source, globals.bytes);
	if (stage == WGSL_SHADER_COMPUTE)
		whole_add(text, "@compute @workgroup_size(1) fn zz_main() {\n%s\t%s\n}\n", body.bytes, call.bytes);
	if (stage == WGSL_SHADER_FRAGMENT)
		whole_add(text, "@fragment fn zz_main() {\n%s\t%s\n}\n", body.bytes, call.bytes);
	if (stage == WGSL_SHADER_VERTEX)
		whole_add(text, "@vertex fn zz_main() -> @builtin(position) vec4f {\n%s\t%s\n\treturn vec4f();\n}\n", body.bytes, call.bytes);
	if (text->full || globals.full || body.full || call.full)
		return 0;

	/* Succeeded: the source. */
	return 1;
}

/* One argument of a made call: a zero value, or a variable made for a pointer, a texture or a sampler. */
static int
whole_argument(
	const struct whole_source *opened,
	uint32_t parameter,
	int stage,
	unsigned number,
	struct whole_text *globals,
	struct whole_text *body,
	struct whole_text *call)
{
	const struct wgsl_module *module;
	const struct wgsl_node *node;
	const struct wgsl_type *found;
	const char *start;
	const char *end;
	const char *part[3];
	size_t size[3];
	size_t index;
	unsigned parts;
	unsigned depth;
	uint32_t type;

	/* The parameter's type, as the source writes it. */
	module = opened->module;
	node = &module->nodes[parameter];
	type = opened->checked->node_types[parameter];
	found = wgsl_type_at(&opened->checked->types, type);
	start = module->source + module->tokens[module->nodes[node->a].first].offset;
	end = module->source + module->tokens[node->last].offset + module->tokens[node->last].length;

	/* A texture or a sampler is a variable of the module. */
	if (found->kind >= WGSL_TYPE_SAMPLER) {
		whole_add(globals, "@group(3) @binding(%u) var zz_g%u: %.*s;\n", 100U + number, number, (int)(end - start), start);
		whole_add(call, "zz_g%u", number);
		return 1;
	}

	/* A value is its type's zero value. */
	if (found->kind != WGSL_TYPE_POINTER) {
		whole_add(call, "%.*s()", (int)(end - start), start);
		return 1;
	}

	/* A pointer's template list: the space, the type it points at and the access. */
	if (end - start < 5 || memcmp(start, "ptr", 3U) != 0)
		return 0;
	while (start < end && *start != '<')
		start++;
	parts = 0U;
	depth = 0U;
	part[0] = start + 1;
	for (; start < end; start++) {
		if (*start == '<' || *start == '(')
			depth++;
		if (*start == '>' || *start == ')')
			depth--;
		if ((*start == ',' && depth == 1U) || depth == 0U) {
			size[parts] = (size_t)(start - part[parts]);
			parts++;
			if (depth == 0U || parts == 3U)
				break;
			part[parts] = start + 1;
		}
	}
	if (parts < 2U)
		return 0;
	for (index = 0U; index < parts; index++) {
		while (size[index] != 0U && (*part[index] == ' ' || *part[index] == '\n' || *part[index] == '\t')) {
			part[index]++;
			size[index]--;
		}
	}

	/* A variable of the space the pointer is of. */
	switch (found->count) {
	case WGSL_SPACE_FUNCTION:
		whole_add(body, "\tvar zz_p%u: %.*s;\n", number, (int)size[1], part[1]);
		whole_add(call, "&zz_p%u", number);
		return 1;
	case WGSL_SPACE_PRIVATE:
		whole_add(globals, "var<private> zz_g%u: %.*s;\n", number, (int)size[1], part[1]);
		break;
	case WGSL_SPACE_WORKGROUP:
		if (stage != WGSL_SHADER_COMPUTE)
			return 0;
		whole_add(globals, "var<workgroup> zz_g%u: %.*s;\n", number, (int)size[1], part[1]);
		break;
	case WGSL_SPACE_UNIFORM:
		whole_add(globals, "@group(3) @binding(%u) var<uniform> zz_g%u: %.*s;\n", 100U + number, number, (int)size[1], part[1]);
		break;
	case WGSL_SPACE_STORAGE:
		if (found->detail == WGSL_ACCESS_READ)
			whole_add(globals, "@group(3) @binding(%u) var<storage> zz_g%u: %.*s;\n", 100U + number, number, (int)size[1], part[1]);
		else
			whole_add(globals, "@group(3) @binding(%u) var<storage, read_write> zz_g%u: %.*s;\n", 100U + number, number, (int)size[1], part[1]);
		break;
	default:
		return 0;
	}
	whole_add(call, "&zz_g%u", number);

	/* Succeeded: the argument. */
	return 1;
}

/* Translates one entry point with every resource listed and each override that has no value given 1. */
static void
whole_translate(
	const char *label,
	const struct whole_source *opened,
	const struct wgsl_entry *entry)
{
	static struct wgsl_binding bindings[WHOLE_BINDINGS];
	static struct wgsl_setting settings[WHOLE_SETTINGS];
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	const struct wgsl_node *nodes;
	struct wb_vector rows;
	const char *why;
	uint32_t node;
	uint32_t count;
	size_t listed;
	int status;
	int may;

	/* The bindings the translation's own list gives. */
	wb_vector_init(&rows, sizeof(*bindings));
	status = wgsl_emit_bindings(opened->validated, entry, &rows);
	listed = rows.count;
	if (status != 0 || listed > WHOLE_BINDINGS) {
		wb_vector_release(&rows);
		emit_check(label, 0, "the bindings are not listed");
		return;
	}
	if (listed != 0U)
		memcpy(bindings, rows.items, listed * sizeof(*bindings));
	wb_vector_release(&rows);

	/* A value for each override without one of its own. */
	nodes = opened->module->nodes;
	count = 0U;
	for (node = nodes[opened->module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_OVERRIDE || nodes[node].c != 0U || count >= WHOLE_SETTINGS)
			continue;
		settings[count].override = node;
		settings[count].value = 1.0;
		count++;
	}

	/* The translation. */
	memset(&request, 0, sizeof(request));
	request.validated = opened->validated;
	request.entry = entry;
	request.bindings = bindings;
	request.binding_count = (uint32_t)listed;
	request.settings = settings;
	request.setting_count = count;
	memset(&emitted, 0, sizeof(emitted));
	why = NULL;
	status = wgsl_emit(&request, &emitted, &why);
	if (status != 0) {
		if (why == NULL)
			why = "no text";
		whole_answer(whole_refusals, why, label);
		may = status == EINVAL;
		if (status == ENOTSUP)
			may = strcmp(why, WGSL_EMIT_LARGE) == 0 || strcmp(why, WHOLE_FORMAT_REFUSED) == 0;
		if (!may)
			emit_check(label, 0, why);
		return;
	}
	whole_read(label, &emitted, entry->shader);
	wgsl_emitted_release(&emitted);
}

/* Checks a translated module's ways into memory, keeps it for spirv-val and reads it with the drivers. */
static void
whole_read(
	const char *label,
	const struct wgsl_emitted *emitted,
	uint32_t shader)
{
	const char *unheld;
	const char *driver;
	const char *reason;
	const char *allowed_drivers[WHOLE_REFUSALS];
	const char *allowed_reasons[WHOLE_REFUSALS];
	char text[160];
	unsigned allowed;
	unsigned index;
	size_t row;
	int stage;
	int status;
	int known;

	/* The bounds of the indexes, the size and the number of ids. */
	unheld = emit_chain_check(emitted->words, emitted->count);
	if (unheld != NULL)
		emit_check(label, 0, unheld);
	if (emitted->count > whole_most_words)
		whole_most_words = emitted->count;
	if (emitted->words[3] > whole_most_ids)
		whole_most_ids = emitted->words[3];
	emit_keep(label, emitted->words, emitted->count);

	/* The front ends, each refusal counted and let pass on the next read. */
	stage = EMIT_STAGE_COMPUTE;
	if (shader == WGSL_SHADER_VERTEX)
		stage = EMIT_STAGE_VERTEX;
	if (shader == WGSL_SHADER_FRAGMENT)
		stage = EMIT_STAGE_FRAGMENT;
	for (allowed = 0U; allowed < WHOLE_REFUSALS; allowed++) {
		for (index = 0U; index < allowed; index++)
			emit_front_allow_driver(allowed_drivers[index], allowed_reasons[index]);
		driver = NULL;
		reason = NULL;
		status = emit_front_read(emitted->words, emitted->count, stage, &driver, &reason);
		if (status == 0)
			return;
		(void)snprintf(text, sizeof(text), "%s: %s", driver, reason);
		whole_answer(whole_drivers, text, label);

		/* Only a limit of the driver may refuse. */
		known = 0;
		for (row = 0U; row < sizeof(whole_known_refusals) / sizeof(whole_known_refusals[0]); row++) {
			if (strcmp(whole_known_refusals[row].driver, driver) == 0 && strcmp(whole_known_refusals[row].reason, reason) == 0)
				known = 1;
		}
		if (!known)
			emit_check(label, 0, text);
		allowed_drivers[allowed] = driver;
		allowed_reasons[allowed] = reason;
	}
}

/* Adds formatted text, or notes that there is no room. */
static void
whole_add(
	struct whole_text *text,
	const char *format,
	...)
{
	va_list arguments;
	size_t room;
	int made;

	/* Into what is left of the text. */
	room = sizeof(text->bytes) - text->length;
	va_start(arguments, format);
	made = vsnprintf(text->bytes + text->length, room, format, arguments);
	va_end(arguments);
	if (made < 0 || (size_t)made >= room) {
		text->full = 1;
		return;
	}
	text->length += (size_t)made;
}

/* Counts one answer under its text. */
static void
whole_answer(
	struct whole_answer *answers,
	const char *text,
	const char *example)
{
	size_t index;

	/* The row of the text, or the first free one. */
	for (index = 0U; index < WHOLE_ANSWERS; index++) {
		if (answers[index].count == 0U) {
			(void)snprintf(answers[index].text, sizeof(answers[index].text), "%s", text);
			(void)snprintf(answers[index].example, sizeof(answers[index].example), "%s", example);
		}
		if (strncmp(answers[index].text, text, sizeof(answers[index].text) - 1U) == 0) {
			answers[index].count++;
			return;
		}
	}
}

/* Prints the answers counted. */
static void
whole_report(
	const char *title,
	const struct whole_answer *answers)
{
	size_t index;

	/* One line each. */
	for (index = 0U; index < WHOLE_ANSWERS; index++) {
		if (answers[index].count != 0U)
			printf("whole: %s %u times: %s (%s)\n", title, answers[index].count, answers[index].text, answers[index].example);
	}
}
