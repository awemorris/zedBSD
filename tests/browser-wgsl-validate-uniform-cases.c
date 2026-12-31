/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the uniformity analysis of a WGSL module (15.2 of the language)
 * for the statements that do not part the flow: the values each source gives,
 * the variables of a function, calls of the module's functions and what their
 * summaries hold, the diagnostics, large sources and failed allocations.
 *
 * Every expected answer is worked out by hand from the language's rules.  The
 * analysis is not yet a step of wgsl_module_validate, so it is run here on what
 * the validation found.
 */

#include "browser-wgsl-validate-host-test.h"

#include "wgsl/validate-internal.h"
#include "wgsl/uniform.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most seconds one large source may take, and the stack its thread has. */
#define UNIFORM_SECONDS	5.0
#define UNIFORM_STACK	(1024U * 1024U)

/* The most bytes of the large sources built here. */
#define UNIFORM_SOURCE_SIZE	(1024U * 1024U + 4096U)

/* The texts of the refusals the checks expect. */
#define FLOW_DERIVATIVE	"this function must be called where every invocation goes the same way (derivative_uniformity)"
#define FLOW_BARRIER	"this function must be called where every invocation goes the same way"
#define POINTER		"the pointer must be the same in every invocation"
#define TOO_COMPLEX	"the function is too complex to check"

/* The declarations every source of the value and variable tables has. */
#define DECLARATIONS \
	"var<private> g: bool; var<private> gi: i32; var<workgroup> w: i32; var<workgroup> wa: array<i32, 4>;\n" \
	"var<workgroup> an: atomic<u32>;\n" \
	"@group(0) @binding(0) var<uniform> u: i32;\n" \
	"@group(0) @binding(1) var<storage> sr: array<i32, 4>;\n" \
	"@group(0) @binding(2) var<storage, read_write> sw: i32;\n" \
	"@group(0) @binding(3) var rt: texture_storage_2d<r32float, read>;\n" \
	"@group(0) @binding(4) var wt: texture_storage_2d<r32float, read_write>;\n" \
	"@group(0) @binding(5) var st: texture_2d<f32>;\n" \
	"@group(0) @binding(6) var ss: sampler;\n" \
	"@group(0) @binding(7) var<storage> srs: array<i32>;\n" \
	"const c = true; override o: bool = true;\n" \
	"struct Ids { @builtin(workgroup_id) a: vec3u, @builtin(num_workgroups) b: vec3u }\n" \
	"struct Mixed { @builtin(workgroup_id) a: vec3u, @builtin(local_invocation_index) b: u32 }\n"

/* A shader stage of a case. */
enum uniform_stage {
	UNIFORM_COMPUTE,
	UNIFORM_FRAGMENT
};

/* One value an entry point meets, and whether it is the same in every invocation. */
struct uniform_value_case {
	enum uniform_stage stage;
	const char *parameters;		/* of the entry point */
	const char *x;			/* a bool */
	int uniform;
};

/* Statements of an entry point, then a bool they leave, and whether it is the same in every invocation. */
struct uniform_variable_case {
	const char *statements;
	const char *x;
	int uniform;
};

/* A source in three parts: refused at the middle one with a text, or accepted when the text is NULL. */
struct uniform_call_case {
	const char *label;
	const char *before;
	const char *at;
	const char *after;
	const char *text;
};

/* One large source and what came of it, for the thread that takes it. */
struct uniform_large {
	const char *source;
	int status;
	struct wgsl_error error;
};

/* What a summary is expected to hold for one parameter: flags as bits, and its sources. */
struct expected_parameter {
	int value;		/* whether something is asked of the value */
	int contents;
	int returned;
	int returned_contents;
	int written;
	int maybe;
	const char *sources;	/* "v0 c1" for the value of parameter 0 and the contents of parameter 1 */
};

static const struct uniform_value_case uniform_values[] = {
	{ UNIFORM_COMPUTE, "", "true", 1 },
	{ UNIFORM_COMPUTE, "", "c", 1 },
	{ UNIFORM_COMPUTE, "", "o", 1 },
	{ UNIFORM_COMPUTE, "@builtin(workgroup_id) p: vec3u", "p.x > 0u", 1 },
	{ UNIFORM_COMPUTE, "@builtin(num_workgroups) p: vec3u", "p.x > 0u", 1 },
	{ UNIFORM_COMPUTE, "@builtin(local_invocation_id) p: vec3u", "p.x > 0u", 0 },
	{ UNIFORM_COMPUTE, "@builtin(local_invocation_index) p: u32", "p > 0u", 0 },
	{ UNIFORM_COMPUTE, "@builtin(global_invocation_id) p: vec3u", "p.x > 0u", 0 },
	{ UNIFORM_COMPUTE, "p: Ids", "p.a.x > 0u", 1 },
	{ UNIFORM_COMPUTE, "p: Mixed", "p.a.x > 0u", 0 },
	{ UNIFORM_FRAGMENT, "@builtin(position) p: vec4f", "p.x > 0.0", 0 },
	{ UNIFORM_FRAGMENT, "@builtin(front_facing) p: bool", "p", 0 },
	{ UNIFORM_FRAGMENT, "@builtin(sample_index) p: u32", "p > 0u", 0 },
	{ UNIFORM_FRAGMENT, "@builtin(sample_mask) p: u32", "p > 0u", 0 },
	{ UNIFORM_FRAGMENT, "@location(0) p: f32", "p > 0.0", 0 },
	{ UNIFORM_COMPUTE, "", "u > 0", 1 },
	{ UNIFORM_COMPUTE, "", "sr[0] > 0", 1 },
	{ UNIFORM_COMPUTE, "", "sw > 0", 0 },
	{ UNIFORM_COMPUTE, "", "g", 0 },
	{ UNIFORM_COMPUTE, "", "wa[0] > 0", 0 },
	{ UNIFORM_COMPUTE, "", "sr[gi] > 0", 0 },
	{ UNIFORM_COMPUTE, "", "sr[u] > 0", 1 },
	{ UNIFORM_COMPUTE, "", "textureLoad(rt, vec2i()).x > 0.0", 1 },
	{ UNIFORM_COMPUTE, "", "textureLoad(wt, vec2i()).x > 0.0", 0 },
	{ UNIFORM_COMPUTE, "", "textureLoad(st, vec2i(), 0).x > 0.0", 1 },
	{ UNIFORM_COMPUTE, "", "textureLoad(st, vec2i(gi), 0).x > 0.0", 0 },
	{ UNIFORM_COMPUTE, "", "atomicLoad(&an) > 0u", 0 },
	{ UNIFORM_COMPUTE, "", "arrayLength(&srs) > 0u", 1 },
	{ UNIFORM_COMPUTE, "", "workgroupUniformLoad(&w) > 0", 1 },
	{ UNIFORM_COMPUTE, "", "f32(gi) > 0.0", 0 },
	{ UNIFORM_COMPUTE, "", "dot(vec2f(f32(u)), vec2f()) > 0.0", 1 },
	{ UNIFORM_COMPUTE, "", "vec2<bool>(c, g).x", 0 },
	{ UNIFORM_COMPUTE, "", "array<i32, 2>(gi, 0)[1] > 0", 0 },
	{ UNIFORM_COMPUTE, "", "array<i32, 2>(u, 0)[gi] > 0", 0 },
	{ UNIFORM_COMPUTE, "", "-u > 0", 1 },
	{ UNIFORM_COMPUTE, "", "!g", 0 },
	{ UNIFORM_FRAGMENT, "", "textureSample(st, ss, vec2f()).x > 0.0", 0 },
	{ UNIFORM_FRAGMENT, "", "textureSampleLevel(st, ss, vec2f(), 0.0).x > 0.0", 1 },
	{ UNIFORM_FRAGMENT, "", "dpdx(1.0) > 0.0", 0 },
	{ UNIFORM_FRAGMENT, "", "fwidth(1.0) > 0.0", 0 }
};

/* Fragment statements, with a fragment's derivative after them as the need that tells whether x is uniform. */
static const struct uniform_variable_case uniform_variables[] = {
	{ "var v = g; v = true;", "v", 1 },
	{ "var v = true; v = g;", "v", 0 },
	{ "var v: bool;", "v", 1 },
	{ "var v = g;", "v", 0 },
	{ "var v = vec2<bool>(g, g); v.x = true;", "v.x", 0 },
	{ "var v = vec2<bool>(true, true); v.x = g;", "v.y", 0 },
	{ "var v = vec2<bool>(true, true); v.x = g; v = vec2<bool>();", "v.x", 1 },
	{ "var v = vec2<bool>(g, g);", "any(v.xy)", 0 },
	{ "var v = vec2<bool>(true, true);", "any(v.xy)", 1 },
	{ "var n = gi; n += 1;", "n > 0", 0 },
	{ "var n = 0; n += 1;", "n > 0", 1 },
	{ "var n = 0; n += gi;", "n > 0", 0 },
	{ "var n = gi; n = 0; n++;", "n > 0", 1 },
	{ "var n = gi; n++;", "n > 0", 0 },
	{ "var n = gi; n--; n = 1;", "n > 0", 1 },
	{ "var v = g; let p = &v; *p = true;", "v", 1 },
	{ "var v = true; let p = &v; *p = g;", "v", 0 },
	{ "var a = array<bool, 2>(g, true); let p = &a[1]; *p = true;", "a[1]", 0 },
	{ "var a = array<bool, 2>(); a[1] = true;", "a[1]", 1 },
	{ "var a = array<bool, 2>(); a[gi] = true;", "a[1]", 0 },
	{ "var a = array<bool, 2>();", "a[gi]", 0 },
	{ "var a = array<bool, 2>(); let i = gi; let p = &a[i];", "*p", 0 },
	{ "var a = array<bool, 2>(); let i = u; let p = &a[i];", "*p", 1 },
	{ "var a = array<bool, 2>(); var i = u; let p = &a[i]; i = gi;", "*p", 1 },
	{ "var i = gi; var a = array<bool, 2>(); let p = &a[i]; i = 0;", "*p", 0 },
	{ "var v = g; _ = v; v = false;", "v", 1 },
	{ "var v = vec2<bool>(g, g); let p = &v;", "p.x", 0 },
	{ "var v = vec2<bool>(true, true); let p = &v;", "p.x", 1 },
	{ "var v = vec2<bool>(g, g); let p = &v;", "any(p.xy)", 0 },
	{ "var v = vec2<bool>(true, true); let p = &v;", "any(p.xy)", 1 },
	{ "var v = g; let k = v; v = true;", "k", 0 },
	{ "var v = true; let k = v; v = g;", "k", 1 },
	{ "var v = vec2<bool>(true, true); (*(&v)).x = g;", "v.y", 0 }
};

static void uniform_expect(const char *label, const char *before, const char *at, const char *after, const char *text);
static void uniform_noted(const char *label, const char *before, const char *at, const char *after, enum wgsl_severity severity, const char *text);
static void check_values(void);
static void check_variables(void);
static void check_calls(void);
static void check_spec_examples(void);
static void check_summaries(void);
static void check_parameter(const struct wgsl_uniform_run *run, const struct wgsl_uniform_parameter *parameter, const struct expected_parameter *expected, const char *label);
static void check_diagnostics(void);
static void check_uniform_large(void);
static void check_too_complex(void);
static void build_writers(char *bytes, uint32_t calls);
static void uniform_large(const char *label, const char *source, const char *wanted, uint32_t at);
static void *uniform_large_thread(void *argument);
static void check_uniform_allocations(void);
static void add(char *bytes, size_t *length, const char *text);

/* Every case of the uniformity analysis. */
void
validate_uniform_cases(void)
{
	check_values();
	check_variables();
	check_calls();
	check_spec_examples();
	check_summaries();
	check_diagnostics();
	check_uniform_large();
	check_too_complex();
	check_uniform_allocations();
}

/*
 * A source in three parts which the validation takes; the analysis then
 * accepts it when the text is NULL, or refuses it at the middle part.
 */
static void
uniform_expect(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	const char *text)
{
	static char source[8192];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	uint32_t offset;
	uint32_t length;
	int status;
	int same;
	int differs;

	/* The source in one piece, through the validation first. */
	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* The analysis accepts, or refuses at the middle part. */
	memset(&error, 0, sizeof(error));
	status = validate_uniform_step(checked, validated, &error);
	if (text == NULL) {
		check(status == 0, label, source);
		check(validated->notices.count == 0U, label, "no notice");
		if (status != 0)
			printf("  refused: %s at %u,%u in %s\n", error.text, error.offset, error.length, source);
	} else {
		offset = (uint32_t)strlen(before);
		length = (uint32_t)strlen(at);
		same = 0;
		if (status == EINVAL && error.offset == offset && error.length == length) {
			differs = strcmp(error.text, text);
			if (differs == 0)
				same = 1;
		}
		check(same, label, source);
		if (same == 0)
			printf("  wanted %u,%u '%s'\n  got %d %u,%u '%s'\n", offset, length, text, status, error.offset, error.length, error.text);
	}
	validate_close(module, checked, validated);
}

/* A source the analysis accepts with one notice about its middle part. */
static void
uniform_noted(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	enum wgsl_severity severity,
	const char *text)
{
	static char source[8192];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_notice *notice;
	struct wgsl_error error;
	int status;

	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}
	memset(&error, 0, sizeof(error));
	status = validate_uniform_step(checked, validated, &error);
	check(status == 0, label, source);
	check(validated->notices.count == 1U, label, "one notice");
	if (validated->notices.count == 1U) {
		notice = wb_vector_at(&validated->notices, 0U);
		check(notice->severity == severity, label, "the notice's severity");
		check(notice->rule == WGSL_RULE_DERIVATIVE_UNIFORMITY, label, "the notice's rule");
		check(notice->offset == strlen(before) && notice->length == strlen(at), label, "the notice's place");
		check(strcmp(notice->text, text) == 0, label, notice->text);
	}
	validate_close(module, checked, validated);
}

/*
 * Each source of values as the left side of "&&", with a need of uniform flow
 * on its right: a workgroupUniformLoad in a compute shader, a derivative in a
 * fragment shader.
 */
static void
check_values(void)
{
	static char before[4096];
	char label[160];
	const struct uniform_value_case *value;
	const char *at;
	const char *after;
	const char *text;
	size_t index;

	for (index = 0; index < sizeof(uniform_values) / sizeof(uniform_values[0]); index++) {
		value = &uniform_values[index];
		if (value->stage == UNIFORM_COMPUTE) {
			snprintf(before, sizeof(before), "%s@compute @workgroup_size(1) fn e(%s) { _ = (%s) && ", DECLARATIONS,
				 value->parameters, value->x);
			at = "workgroupUniformLoad(&w)";
			after = " > 0; }";
			text = FLOW_BARRIER;
		} else {
			snprintf(before, sizeof(before), "%s@fragment fn e(%s) { _ = (%s) && ", DECLARATIONS, value->parameters,
				 value->x);
			at = "dpdx(1.0)";
			after = " > 0.0; }";
			text = FLOW_DERIVATIVE;
		}
		snprintf(label, sizeof(label), "value %s (%s)", value->x, value->parameters);
		if (value->uniform != 0)
			text = NULL;

		/* A value that differs is refused at the need met after it; parentheses cover nothing of their own. */
		uniform_expect(label, before, at, after, text);
	}
}

/* Each way of changing a variable, then whether what is left is uniform. */
static void
check_variables(void)
{
	static char before[4096];
	char label[200];
	const struct uniform_variable_case *variable;
	const char *text;
	size_t index;

	for (index = 0; index < sizeof(uniform_variables) / sizeof(uniform_variables[0]); index++) {
		variable = &uniform_variables[index];
		snprintf(before, sizeof(before), "%s@fragment fn e() { %s _ = (%s) && ", DECLARATIONS, variable->statements,
			 variable->x);
		snprintf(label, sizeof(label), "variable %s %s", variable->statements, variable->x);
		text = FLOW_DERIVATIVE;
		if (variable->uniform != 0)
			text = NULL;
		uniform_expect(label, before, "dpdx(1.0)", " > 0.0; }", text);
	}
}

/* Calls: what a callee asks, gives and writes, the place being its own built-in call. */
static void
check_calls(void)
{
	static const char declarations[] =
		"var<private> g: bool; var<private> gi: i32; var<workgroup> wa: array<i32, 4>;\n"
		"@group(0) @binding(0) var<uniform> u: i32; @group(0) @binding(1) var<storage> sr: array<i32, 4>;\n";
	static const struct uniform_call_case cases[] = {
		{ "a callee needs the flow", "fn f() -> bool { ", "workgroupBarrier()",
		  "; return true; } @compute @workgroup_size(1) fn e() { _ = g && f(); }", FLOW_BARRIER },
		{ "a callee needs the flow, which is uniform", "fn f() -> bool { ", "workgroupBarrier()",
		  "; return true; } @compute @workgroup_size(1) fn e() { _ = true && f(); }", NULL },
		{ "a callee's derivative", "fn f() -> bool { return ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = g && f(); }", FLOW_DERIVATIVE },
		{ "a callee's result is not uniform", "fn f() -> bool { return ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = f() && g; }", NULL },
		{ "a second call in a flow that differs", "fn f() -> bool { return ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = f() && f(); }", FLOW_DERIVATIVE },
		{ "a callee needs a value", "fn f(c: bool) -> bool { return c && ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = f(g); }", FLOW_DERIVATIVE },
		{ "a callee's value is a literal", "fn f(c: bool) -> bool { return c && ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = f(true); }", NULL },
		{ "a callee's value is uniform", "fn f(c: bool) -> bool { return c && ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { _ = f(u > 0); }", NULL },
		{ "the need passes up two calls", "fn a(c: bool) -> bool { return c && ", "dpdx(1.0)",
		  " > 0.0; } fn b(c: bool) -> bool { return a(c); } @fragment fn e() { _ = b(g); }", FLOW_DERIVATIVE },
		{ "a callee needs the contents", "fn f(p: ptr<function, bool>) -> bool { return *p && ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { var v = g; _ = f(&v); }", FLOW_DERIVATIVE },
		{ "a callee needs the contents, which are uniform", "fn f(p: ptr<function, bool>) -> bool { return *p && ", "dpdx(1.0)",
		  " > 0.0; } @fragment fn e() { var v = true; _ = f(&v); }", NULL },
		{ "a value passed to the result", "fn f(c: bool) -> bool { return c; } @fragment fn e() { _ = f(g) && ", "dpdx(1.0)",
		  " > 0.0; }", FLOW_DERIVATIVE },
		{ "a literal passed to the result", "fn f(c: bool) -> bool { return c; } @fragment fn e() { _ = f(true) && ", "dpdx(1.0)",
		  " > 0.0; }", NULL },
		{ "contents passed to the result",
		  "fn f(p: ptr<function, bool>) -> bool { return *p; } @fragment fn e() { var v = g; _ = f(&v) && ", "dpdx(1.0)",
		  " > 0.0; }", FLOW_DERIVATIVE },
		{ "uniform contents passed to the result",
		  "fn f(p: ptr<function, bool>) -> bool { return *p; } @fragment fn e() { var v = true; _ = f(&v) && ", "dpdx(1.0)",
		  " > 0.0; }", NULL },
		{ "the callee overwrites",
		  "fn f(p: ptr<function, bool>) { *p = true; } @fragment fn e() { var v = g; f(&v); _ = v && ", "dpdx(1.0)",
		  " > 0.0; }", NULL },
		{ "the callee writes what differs",
		  "var<private> h: bool; fn f(p: ptr<function, bool>) { *p = h; } @fragment fn e() { var v = true; f(&v); _ = v && ",
		  "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "the callee writes an argument that differs",
		  "fn f(p: ptr<function, bool>, c: bool) { *p = c; } @fragment fn e() { var v = true; f(&v, g); _ = v && ", "dpdx(1.0)",
		  " > 0.0; }", FLOW_DERIVATIVE },
		{ "the callee writes a uniform argument",
		  "fn f(p: ptr<function, bool>, c: bool) { *p = c; } @fragment fn e() { var v = g; f(&v, true); _ = v && ", "dpdx(1.0)",
		  " > 0.0; }", NULL },
		{ "a part written keeps the rest",
		  "fn f(p: ptr<function, bool>) { *p = true; } @fragment fn e() { var a = array<bool, 2>(g, true); f(&a[1]); _ = a[1] && ",
		  "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "a part of uniform memory written",
		  "fn f(p: ptr<function, bool>) { *p = true; } @fragment fn e() { var a = array<bool, 2>(); f(&a[1]); _ = a[1] && ",
		  "dpdx(1.0)", " > 0.0; }", NULL },
		{ "a part chosen by what differs",
		  "fn f(p: ptr<function, bool>) { *p = true; } @fragment fn e() { var a = array<bool, 2>(); f(&a[gi]); _ = a[1] && ",
		  "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "swapped, the uniform one",
		  "fn swap(a: ptr<function, bool>, b: ptr<function, bool>) { let t = *a; *a = *b; *b = t; } "
		  "@fragment fn e() { var v = g; var x = true; swap(&v, &x); _ = v && ", "dpdx(1.0)", " > 0.0; }", NULL },
		{ "swapped, the other one",
		  "fn swap(a: ptr<function, bool>, b: ptr<function, bool>) { let t = *a; *a = *b; *b = t; } "
		  "@fragment fn e() { var v = g; var x = true; swap(&v, &x); _ = x && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "written two levels down",
		  "var<private> h: bool; fn f1(p: ptr<function, bool>) { *p = h; } fn f2(p: ptr<function, bool>) { f1(p); } "
		  "@fragment fn e() { var v = true; f2(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "overwritten two levels down",
		  "fn f1(p: ptr<function, bool>) { *p = true; } fn f2(p: ptr<function, bool>) { f1(p); } "
		  "@fragment fn e() { var v = g; f2(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", NULL },
		{ "a module's memory written",
		  "fn f(p: ptr<private, bool>) { *p = true; } @fragment fn e() { f(&g); _ = g && ", "dpdx(1.0)", " > 0.0; }",
		  FLOW_DERIVATIVE },
		{ "a pointer read, its place uniform",
		  "fn f(p: ptr<storage, i32>) -> bool { return *p > 0; } @fragment fn e() { _ = f(&sr[0]) && ", "dpdx(1.0)", " > 0.0; }",
		  NULL },
		{ "a pointer read, its place differs",
		  "fn f(p: ptr<storage, i32>) -> bool { return *p > 0; } @fragment fn e() { _ = f(&sr[gi]) && ", "dpdx(1.0)", " > 0.0; }",
		  FLOW_DERIVATIVE },
		{ "a function pointer's place differs",
		  "fn f(p: ptr<function, bool>) -> bool { return *p; } @fragment fn e() { var a = array<bool, 2>(); _ = f(&a[gi]) && ",
		  "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "workgroupUniformLoad through a parameter that differs",
		  "fn f(p: ptr<workgroup, i32>) -> i32 { return ", "workgroupUniformLoad(p)",
		  "; } @compute @workgroup_size(1) fn e() { _ = f(&wa[gi]) > 0; }", POINTER },
		{ "workgroupUniformLoad through a uniform parameter",
		  "fn f(p: ptr<workgroup, i32>) -> i32 { return ", "workgroupUniformLoad(p)",
		  "; } @compute @workgroup_size(1) fn e(@builtin(workgroup_id) i: vec3u) { _ = f(&wa[i.x]) > 0; _ = f(&wa[0]) > 0; }", NULL },
		{ "written on the right side of &&",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "@fragment fn e() { var v = true; _ = g && f(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "written on the right side of || met where the left one differs",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "@fragment fn e() { var v = true; _ = g || f(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "what was before the right side stays possible",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "@fragment fn e() { var v = g; _ = true && f(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "written on the right side of a uniform &&, uniform before",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "@fragment fn e() { var v = true; _ = true && f(&v); _ = v && ", "dpdx(1.0)", " > 0.0; }", NULL },
		{ "written in the expression that reads after it",
		  "var<private> h: bool; fn f(p: ptr<function, bool>) -> bool { *p = h; return true; } "
		  "@fragment fn e() { var v = true; _ = f(&v) && v && ", "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE },
		{ "overwritten in the expression that reads after it",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "@fragment fn e() { var v = g; _ = f(&v) && v && ", "dpdx(1.0)", " > 0.0; }", NULL },
		{ "a later argument read after the call writes",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "fn h(a: bool, b: bool) -> bool { return b; } @fragment fn e() { var v = g; _ = h(f(&v), v) && ", "dpdx(1.0)", " > 0.0; }",
		  NULL },
		{ "contents as they are once every argument is walked",
		  "fn f(p: ptr<function, bool>) -> bool { *p = true; return true; } "
		  "fn h(p: ptr<function, bool>, c: bool) -> bool { return *p; } "
		  "@fragment fn e() { var v = g; _ = h(&v, f(&v)) && ", "dpdx(1.0)", " > 0.0; }", NULL },
		{ "atomics give what differs",
		  "var<workgroup> an: atomic<u32>; fn f(p: ptr<workgroup, atomic<u32>>) -> bool { return atomicAdd(p, 1u) > 0u; } "
		  "@compute @workgroup_size(1) fn e() { _ = f(&an) && ", "workgroupUniformLoad(&wa[0])", " > 0; }", FLOW_BARRIER },
		{ "a barrier statement in a flow that is uniform",
		  "fn f() { workgroupBarrier(); storageBarrier(); } @compute @workgroup_size(1) fn e() { f(); ", "", "}", NULL }
	};
	static char before[4096];
	size_t index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(before, sizeof(before), "%s%s", declarations, cases[index].before);
		uniform_expect(cases[index].label, before, cases[index].at, cases[index].after, cases[index].text);
	}
}

/* The examples of the language that have no parting statement. */
static void
check_spec_examples(void)
{
	static const char foo[] =
		"var<private> gf: f32; var<private> gi: i32;\n"
		"fn foo(p: ptr<function, array<f32, 4>>, i: i32) -> f32 {\n"
		"  let p1 = p; var x = i; let p2 = &((*p1)[x]); x = 0; *p2 = 5; return (*p1)[x]; }\n";
	static const char scale[] =
		"@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;\n"
		"fn scale(in1: f32, in2: f32) -> f32 { let v = in1 / in2; return v; }\n"
		"@fragment fn e(@builtin(position) pos: vec4f) { ";
	static char before[2048];

	/* The index captured by p2 stays, though x is then set to 0. */
	snprintf(before, sizeof(before), "%s@fragment fn e() { var a = array<f32, 4>(); _ = foo(&a, 1) > 0.0 && ", foo);
	uniform_expect("foo, all uniform", before, "dpdx(1.0)", " > 0.0; }", NULL);
	snprintf(before, sizeof(before), "%s@fragment fn e() { var a = array<f32, 4>(); _ = foo(&a, gi) > 0.0 && ", foo);
	uniform_expect("foo, the index differs", before, "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE);
	snprintf(before, sizeof(before), "%s@fragment fn e() { var a = array<f32, 4>(gf, 0.0, 0.0, 0.0); _ = foo(&a, 1) > 0.0 && ", foo);
	uniform_expect("foo, the array differs", before, "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE);

	/* The position reaches the flow through scale. */
	snprintf(before, sizeof(before), "%slet tmp = scale(pos.x, 0.5); _ = tmp > 1.0 && ", scale);
	uniform_expect("scale of the position", before, "textureSample(t, s, pos.xy)", ".x > 0.0; }", FLOW_DERIVATIVE);
	snprintf(before, sizeof(before), "%slet tmp = scale(1.0, 0.5); _ = tmp > 1.0 && ", scale);
	uniform_expect("scale of constants", before, "textureSample(t, s, pos.xy)", ".x > 0.0; }", NULL);
}

/* What the summaries of functions hold, by hand. */
static void
check_summaries(void)
{
	static const char source[] =
		"fn need_flow() { workgroupBarrier(); }\n"
		"fn need_value(c: bool) -> bool { return c && dpdx(1.0) > 0.0; }\n"
		"fn through(c: bool, d: bool) -> bool { return d; }\n"
		"fn contents(p: ptr<function, bool>) -> bool { return *p; }\n"
		"fn swap(a: ptr<function, bool>, b: ptr<function, bool>) { let t = *a; *a = *b; *b = t; }\n"
		"fn store(p: ptr<function, bool>) { workgroupBarrier(); *p = true; }\n";
	static const struct expected_parameter need_value_parameters[] = { { 1, 0, 0, 0, 0, 0, "" } };
	static const struct expected_parameter through_parameters[] = {
		{ 0, 0, 0, 0, 0, 0, "" }, { 0, 0, 1, 0, 0, 0, "" }
	};
	static const struct expected_parameter contents_parameters[] = { { 0, 0, 1, 1, 0, 0, "" } };
	static const struct expected_parameter swap_parameters[] = {
		{ 0, 0, 0, 0, 1, 0, "v0 v1 c1" }, { 0, 0, 0, 0, 1, 0, "v0 v1 c0" }
	};
	static const struct expected_parameter store_parameters[] = { { 0, 0, 0, 0, 1, 0, "v0" } };
	static const struct {
		const char *name;
		int asked;		/* whether something is asked of the flow */
		int rule;
		int maybe;
		uint32_t count;
		const struct expected_parameter *parameters;
	} functions[] = {
		{ "need_flow", 1, WGSL_RULE_UNNAMED, 0, 0U, NULL },
		{ "need_value", 1, WGSL_RULE_DERIVATIVE_UNIFORMITY, 1, 1U, need_value_parameters },
		{ "through", 0, 0, 0, 2U, through_parameters },
		{ "contents", 0, 0, 0, 1U, contents_parameters },
		{ "swap", 0, 0, 0, 2U, swap_parameters },
		{ "store", 1, WGSL_RULE_UNNAMED, 0, 1U, store_parameters }
	};
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_validator validator;
	struct wgsl_uniform_run run;
	const struct wgsl_uniform_summary *summary;
	const struct wgsl_uniform_parameter *parameter;
	const char *name;
	struct wgsl_error error;
	uint32_t node;
	uint32_t place;
	uint32_t found;
	size_t length;
	size_t wanted;
	size_t index;
	uint32_t number;
	int same;
	int status;

	/* The memory step's records, then every summary of the module. */
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "summaries", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}
	memset(&error, 0, sizeof(error));
	status = validate_uniform_begin(&validator, checked, validated, &error);
	check(status == 0, "summaries", "the memory step");
	if (status == 0) {
		status = wgsl_uniform_summarize_all(&run, &validator);
		check(status == 0, "summaries", error.text);
		for (index = 0; status == 0 && index < sizeof(functions) / sizeof(functions[0]); index++) {
			/* The place of the function of this name. */
			found = 0;
			place = 0;
			for (node = 1U; node < module->node_count; node++) {
				if (module->nodes[node].kind != WGSL_NODE_FUNCTION)
					continue;
				name = wgsl_module_text(module, module->nodes[node].token, &length);
				wanted = strlen(functions[index].name);
				same = -1;
				if (length == wanted)
					same = memcmp(name, functions[index].name, length);
				if (same == 0) {
					found = 1;
					place = validated->positions[node] - 1U;
				}
			}
			check(found == 1U, "summaries: the function", functions[index].name);
			summary = wb_vector_at(&run.summaries, place);
			check((summary->call.at != 0U) == functions[index].asked, "summaries: the flow", functions[index].name);
			if (summary->call.at != 0U)
				check((int)summary->call.rule == functions[index].rule, "summaries: the rule", functions[index].name);
			check((int)summary->maybe == functions[index].maybe, "summaries: maybe", functions[index].name);
			check(summary->parameters.count == functions[index].count, "summaries: how many", functions[index].name);
			for (number = 0; number < summary->parameters.count && number < functions[index].count; number++) {
				parameter = wb_vector_at(&run.parameters, summary->parameters.first + number);
				check_parameter(&run, parameter, &functions[index].parameters[number], functions[index].name);
			}
		}
		wgsl_uniform_release(&run);
	}
	validate_uniform_end(&validator);
	validate_close(module, checked, validated);
}

/* One parameter of a summary against what is expected of it. */
static void
check_parameter(
	const struct wgsl_uniform_run *run,
	const struct wgsl_uniform_parameter *parameter,
	const struct expected_parameter *expected,
	const char *label)
{
	const struct wgsl_uniform_source *source;
	const char *text;
	uint32_t index;
	uint32_t wanted;
	uint32_t found;
	uint32_t number;
	uint32_t listed;

	check((parameter->value.at != 0U) == expected->value, "summaries: asks the value", label);
	check((parameter->contents.at != 0U) == expected->contents, "summaries: asks the contents", label);
	check((int)parameter->returned == expected->returned, "summaries: returned", label);
	check((int)parameter->returned_contents == expected->returned_contents, "summaries: returned contents", label);
	check((int)parameter->written == expected->written, "summaries: written", label);
	check((int)parameter->maybe == expected->maybe, "summaries: leaves what differs", label);

	/* The sources as a set: each listed one is there, and there are no others. */
	listed = 0;
	for (text = expected->sources; *text != '\0'; text++) {
		if (*text != 'v' && *text != 'c')
			continue;
		number = (uint32_t)(text[1] - '0');
		wanted = 0;
		if (*text == 'c')
			wanted = 1;
		found = 0;
		for (index = 0; index < parameter->sources.count; index++) {
			source = wb_vector_at(&run->sources, parameter->sources.first + index);
			if (source->parameter == number && source->contents == wanted)
				found = 1;
		}
		check(found == 1U, "summaries: a source", label);
		listed++;
		text++;
	}
	check(parameter->sources.count == listed, "summaries: how many sources", label);
}

/* Warnings and informations are noted, off says nothing, and the barriers cannot be turned off. */
static void
check_diagnostics(void)
{
	static char before[1024];

	uniform_noted("a warning", "diagnostic(warning, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ",
		      "dpdx(1.0)", " > 0.0; }", WGSL_SEVERITY_WARNING, FLOW_DERIVATIVE);
	uniform_noted("an information", "diagnostic(info, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ",
		      "dpdx(1.0)", " > 0.0; }", WGSL_SEVERITY_INFO, FLOW_DERIVATIVE);
	uniform_noted("two warnings are one notice",
		      "diagnostic(warning, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ", "dpdx(1.0)",
		      " > 0.0; _ = g && dpdy(1.0) > 0.0; }", WGSL_SEVERITY_WARNING, FLOW_DERIVATIVE);
	uniform_noted("a warning in a callee",
		      "diagnostic(warning, derivative_uniformity); var<private> g: bool; fn f(c: bool) -> bool { return c && ", "dpdx(1.0)",
		      " > 0.0; } @fragment fn e() { _ = f(g); }", WGSL_SEVERITY_WARNING, FLOW_DERIVATIVE);
	uniform_expect("off", "diagnostic(off, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ",
		       "dpdx(1.0)", " > 0.0; }", NULL);
	uniform_expect("error", "diagnostic(error, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ",
		       "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE);
	uniform_expect("an unknown rule changes nothing", "diagnostic(off, other_rule); var<private> g: bool; @fragment fn e() { _ = g && ",
		       "dpdx(1.0)", " > 0.0; }", FLOW_DERIVATIVE);
	snprintf(before, sizeof(before), "diagnostic(off, derivative_uniformity); var<private> g: bool; var<workgroup> w: i32; "
		 "@compute @workgroup_size(1) fn e() { _ = g && ");
	uniform_expect("a barrier is not turned off", before, "workgroupUniformLoad(&w)", " > 0; }", FLOW_BARRIER);

	/* An error refuses, whatever a warning noted before it. */
	uniform_expect("an error after a warning",
		       "diagnostic(warning, derivative_uniformity); var<private> g: bool; var<workgroup> w: i32; "
		       "@compute @workgroup_size(1) fn e() { _ = g && ", "workgroupUniformLoad(&w)", " > 0; }", FLOW_BARRIER);
}

/* Reads, checks and validates a source on a small stack, then runs the analysis, timed. */
static void
uniform_large(
	const char *label,
	const char *source,
	const char *wanted,
	uint32_t at)
{
	struct uniform_large large;
	struct timespec before;
	struct timespec after;
	pthread_attr_t attributes;
	pthread_t thread;
	double seconds;
	int error;
	int fits;
	int differs;

	memset(&large, 0, sizeof(large));
	large.source = source;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, UNIFORM_STACK);
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = pthread_create(&thread, &attributes, uniform_large_thread, &large);
	check(error == 0, label, "a thread");
	if (error != 0)
		return;
	pthread_join(thread, NULL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	pthread_attr_destroy(&attributes);

	/* It is taken, or refused with the text expected at the place expected. */
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("large %s: %zu bytes, %.3f s, %d %s\n", label, strlen(source), seconds, large.status, large.error.text);
	fits = 0;
	if (wanted == NULL && large.status == 0)
		fits = 1;
	if (wanted != NULL && large.status == EINVAL && large.error.offset == at) {
		differs = strcmp(large.error.text, wanted);
		if (differs == 0)
			fits = 1;
	}
	check(fits != 0, label, large.error.text);
	check(seconds < UNIFORM_SECONDS, label, "takes too long");
}

/* The thread's work: the whole of it, so that the recursion runs on the small stack. */
static void *
uniform_large_thread(
	void *argument)
{
	struct uniform_large *large;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	int status;

	large = argument;
	module = NULL;
	checked = NULL;
	validated = NULL;
	status = wgsl_module_read(large->source, strlen(large->source), &module, &large->error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &large->error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &large->error);
	if (status == 0)
		status = validate_uniform_step(checked, validated, &large->error);
	large->status = status;
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);

	/* Succeeded: the status is in the argument. */
	return NULL;
}

/* Adds text to a large source, when it fits. */
static void
add(
	char *bytes,
	size_t *length,
	const char *text)
{
	size_t added;

	added = strlen(text);
	if (*length + added + 1U >= UNIFORM_SOURCE_SIZE)
		return;
	memcpy(bytes + *length, text, added + 1U);
	*length += added;
}

/* The large sources: long chains of changes, wide calls, long chains of functions and tall expressions. */
static void
check_uniform_large(void)
{
	static char bytes[UNIFORM_SOURCE_SIZE];
	static char call[1024];
	char piece[128];
	size_t length;
	uint32_t index;

	/* 200,000 changes of one variable. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@fragment fn e(){var x=0;");
	for (index = 0; index < 200000U; index++)
		add(bytes, &length, "x++;");
	add(bytes, &length, "_=x>0&&dpdx(1.0)>0.0;}");
	uniform_large("200000 changes", bytes, NULL, 0U);

	/* A function of 255 pointer parameters, called 2,000 times with one pointer. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "fn f(");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "p%u:ptr<function,i32>,", index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, ")->i32{return ");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "*p%u+", index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "0;}fn g(){var v=0;let p=&v;");
	call[0] = '\0';
	strcat(call, "_=f(");
	for (index = 0; index < 255U; index++)
		strcat(call, "p,");
	strcat(call, ");");
	for (index = 0; index < 2000U; index++)
		add(bytes, &length, call);
	add(bytes, &length, "}");
	uniform_large("wide calls", bytes, NULL, 0U);

	/* 20,000 functions, each calling the one before. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "fn f0(){workgroupBarrier();}");
	for (index = 1U; index < 20000U; index++) {
		snprintf(piece, sizeof(piece), "fn f%u(){f%u();}", index, index - 1U);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "@compute @workgroup_size(1) fn e(){f19999();}");
	uniform_large("function chain", bytes, NULL, 0U);

	/* A tall sum, and a tall chain of && whose right sides write. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "var<private> g:i32;fn f(p:ptr<function,bool>)->bool{*p=true;return true;}@fragment fn e(){_=g");
	for (index = 0; index < 500U; index++)
		add(bytes, &length, "+g");
	add(bytes, &length, ";var v=true;_=true");
	for (index = 0; index < 500U; index++)
		add(bytes, &length, "&&f(&v)");
	add(bytes, &length, "&&dpdx(1.0)>0.0;}");
	uniform_large("tall expressions", bytes, NULL, 0U);

}

/*
 * Each of 255 written parameters gets the contents of every other: one caller
 * takes it, and a caller doing it 70 times is too complex to check.
 */
static void
check_too_complex(void)
{
	static char bytes[UNIFORM_SOURCE_SIZE];
	const char *name;

	build_writers(bytes, 1U);
	uniform_large("one wide writing call", bytes, NULL, 0U);
	build_writers(bytes, 70U);
	name = strstr(bytes, "}fn f(");
	uniform_large("too complex", bytes, TOO_COMPLEX, (uint32_t)(name - bytes) + 4U);
}

/* A function writing each of 255 pointers from all of them, and a caller doing it a number of times. */
static void
build_writers(
	char *bytes,
	uint32_t calls)
{
	char piece[64];
	size_t length;
	uint32_t index;
	uint32_t call;

	/* The function: the sum of every contents into each of them. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "fn g(");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "p%u:ptr<function,i32>,", index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "){let s=");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "*p%u+", index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "0;");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "*p%u=s;", index);
		add(bytes, &length, piece);
	}

	/* The caller: 255 variables of its parameters, passed to it as many times as asked. */
	add(bytes, &length, "}fn f(");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "a%u:i32,", index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "){");
	for (index = 0; index < 255U; index++) {
		snprintf(piece, sizeof(piece), "var v%u=a%u;", index, index);
		add(bytes, &length, piece);
	}
	for (call = 0; call < calls; call++) {
		add(bytes, &length, "g(");
		for (index = 0; index < 255U; index++) {
			snprintf(piece, sizeof(piece), "&v%u,", index);
			add(bytes, &length, piece);
		}
		add(bytes, &length, ");");
	}
	add(bytes, &length, "}");
}

/* Each allocation of the memory step and the analysis failed once. */
static void
check_uniform_allocations(void)
{
	static const char source[] =
		"diagnostic(warning, derivative_uniformity); var<private> g: bool; var<workgroup> w: i32;\n"
		"struct Ids { @builtin(workgroup_id) a: vec3u, @builtin(num_workgroups) b: vec3u }\n"
		"fn a(p: ptr<function, bool>, c: bool) -> bool { *p = c && g; return *p && dpdx(1.0) > 0.0; }\n"
		"fn d(p: ptr<function, bool>) -> bool { *p = g; return true; }\n"
		"fn b() -> bool { var v: bool; let q = &v; _ = g || d(q); workgroupBarrier(); return v; }\n"
		"@compute @workgroup_size(1) fn e(i: Ids) { _ = i.a.x > 0u && b(); _ = workgroupUniformLoad(&w); }\n"
		"@fragment fn h() { var v: bool; _ = g && a(&v, true); }\n";
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	long which;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "uniform allocations", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* Fails the first allocation, then the second, until none is left to fail. */
	for (which = 1; which < 2000; which++) {
		validate_fail_allocation(which);
		memset(&error, 0, sizeof(error));
		status = validate_uniform_step(checked, validated, &error);
		validate_fail_allocation(0);
		if (status != ENOMEM)
			break;
	}
	printf("uniform: %ld allocations failed one by one, then %d %s\n", which - 1, status, error.text);
	check(status == 0 || status == EINVAL, "uniform allocations", "ends without ENOMEM once all succeed");
	check(which > 10 && which < 2000, "uniform allocations", "the run's arrays and lists are allocated");
	validate_close(module, checked, validated);
}
