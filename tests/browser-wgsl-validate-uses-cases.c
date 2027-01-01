/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of what the stage of a WGSL entry point may use, of the call of an
 * entry point, of what an entry point uses (its interface), of two resources of
 * one entry point at one group and binding and of the most bytes the variables
 * of a function and the private variables of a shader may take.
 *
 * Every expected place, text and list is worked out by hand from the
 * language's rules.
 */

#include "browser-wgsl-validate-host-test.h"

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The texts of the refusals the checks expect. */
#define ENTRY_CALLED	"an entry point cannot be called"
#define FRAGMENT_ONLY	"this function can only be used by a fragment shader"
#define DISCARD_ONLY	"a discard can only be used by a fragment shader"
#define COMPUTE_ONLY	"this function can only be used by a compute shader"
#define WORKGROUP_ONLY	"a workgroup variable can only be used by a compute shader"
#define ATOMIC_VERTEX	"an atomic function cannot be used by a vertex shader"
#define BUFFER_VERTEX	"a storage buffer that can be written cannot be used by a vertex shader"
#define TEXTURE_VERTEX	"a storage texture that can be written cannot be used by a vertex shader"
#define SHARED_BINDING	"two resources of a shader have the same group and binding"
#define TOO_LARGE	"the module is too large to check"
#define FUNCTION_BYTES	"the variables of a function take more than 65536 bytes"
#define PRIVATE_BYTES	"the private variables of a shader take more than 65536 bytes"

/* The stages that are refused, as bits. */
#define V	(1U << WGSL_SHADER_VERTEX)
#define F	(1U << WGSL_SHADER_FRAGMENT)
#define C	(1U << WGSL_SHADER_COMPUTE)

/* The stages of a shader, and what a built-in function of each kind refuses. */
#define STAGES		3U
#define FRAGMENT_KIND	(V | C)
#define COMPUTE_KIND	(V | F)
#define ATOMIC_KIND	V

/* The most seconds one large source may take. */
#define USES_LARGE_SECONDS	5.0

/* The declarations the statements of the stage cases use, each resource at a place of its own. */
#define RESOURCES \
	"@group(0) @binding(0) var<storage, read_write> sa: atomic<u32>; " \
	"@group(0) @binding(1) var<storage, read_write> rw: i32; " \
	"@group(0) @binding(2) var<storage> ro: i32; " \
	"@group(0) @binding(3) var<uniform> u: i32; " \
	"@group(0) @binding(4) var t: texture_2d<f32>; " \
	"@group(0) @binding(5) var s: sampler; " \
	"@group(0) @binding(6) var td: texture_depth_2d; " \
	"@group(0) @binding(7) var sc: sampler_comparison; " \
	"@group(0) @binding(8) var ta: texture_2d_array<f32>; " \
	"@group(0) @binding(9) var tm: texture_multisampled_2d<f32>; " \
	"@group(0) @binding(10) var tw: texture_storage_2d<rgba8unorm, write>; " \
	"@group(0) @binding(11) var trw: texture_storage_2d<r32float, read_write>; " \
	"@group(0) @binding(12) var tr: texture_storage_2d<r32float, read>; " \
	"var<workgroup> wg: i32; " \
	"var<private> f: f32; var<private> v: vec2f; "

/* A statement split at the name it is refused at, what is said, and the stages that refuse it. */
struct use {
	const char *before;
	const char *at;
	const char *after;
	const char *text;
	uint32_t refused;
};

/* A resource the test puts into the list: its variable and its place. */
struct placed {
	const char *name;
	uint32_t group;
	uint32_t binding;
};

/* The head and the tail of an entry point of each stage, around its statements. */
static const char *const stage_heads[STAGES] = {
	"@vertex fn e() -> @builtin(position) vec4f { ",
	"@fragment fn e() { ",
	"@compute @workgroup_size(1) fn e() { "
};
static const char *const stage_tails[STAGES] = {
	" return vec4f(); }",
	" }",
	" }"
};

/* The built-in functions of one stage or of every stage but the vertex one: derivatives, samplings, synchronizing and atomics. */
static const struct use builtins[] = {
	{ "_ = ", "dpdx", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "dpdxCoarse", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "dpdxFine", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "dpdy", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "dpdyCoarse", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "dpdyFine", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "fwidth", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "fwidthCoarse", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "fwidthFine", "(f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "textureSample", "(t, s, v);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "textureSampleBias", "(t, s, v, f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "_ = ", "textureSampleCompare", "(td, sc, v, f);", FRAGMENT_ONLY, FRAGMENT_KIND },
	{ "", "storageBarrier", "();", COMPUTE_ONLY, COMPUTE_KIND },
	{ "", "textureBarrier", "();", COMPUTE_ONLY, COMPUTE_KIND },
	{ "", "workgroupBarrier", "();", COMPUTE_ONLY, COMPUTE_KIND },
	{ "_ = ", "workgroupUniformLoad", "(&wg);", COMPUTE_ONLY, COMPUTE_KIND },
	{ "_ = ", "atomicLoad", "(&sa);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "", "atomicStore", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicAdd", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicSub", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicMax", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicMin", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicAnd", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicOr", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicXor", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicExchange", "(&sa, 1u);", ATOMIC_VERTEX, ATOMIC_KIND },
	{ "_ = ", "atomicCompareExchangeWeak", "(&sa, 0u, 1u);", ATOMIC_VERTEX, ATOMIC_KIND }
};

/* The number of built-in functions the rules of a stage name. */
#define BUILTIN_COUNT	27U

/* Discard, which is a statement and not a function, and the memory the stages restrict. */
static const struct use restricted[] = {
	{ "", "discard", ";", DISCARD_ONLY, FRAGMENT_KIND },
	{ "_ = ", "wg", ";", WORKGROUP_ONLY, COMPUTE_KIND },
	{ "_ = ", "rw", ";", BUFFER_VERTEX, V },
	{ "textureStore(", "tw", ", vec2i(), vec4f());", TEXTURE_VERTEX, V },
	{ "_ = textureLoad(", "trw", ", vec2i());", TEXTURE_VERTEX, V }
};

/* The other texture functions, which every stage may use; a store writes, which the vertex stage may not. */
static const struct use textures[] = {
	{ "_ = ", "textureDimensions", "(t);", NULL, 0U },
	{ "_ = ", "textureGather", "(0, t, s, v);", NULL, 0U },
	{ "_ = ", "textureGatherCompare", "(td, sc, v, f);", NULL, 0U },
	{ "_ = ", "textureLoad", "(t, vec2i(), 0);", NULL, 0U },
	{ "_ = ", "textureNumLayers", "(ta);", NULL, 0U },
	{ "_ = ", "textureNumLevels", "(t);", NULL, 0U },
	{ "_ = ", "textureNumSamples", "(tm);", NULL, 0U },
	{ "_ = ", "textureSampleCompareLevel", "(td, sc, v, f);", NULL, 0U },
	{ "_ = ", "textureSampleGrad", "(t, s, v, v, v);", NULL, 0U },
	{ "_ = ", "textureSampleLevel", "(t, s, v, f);", NULL, 0U },
	{ "_ = ", "textureSampleBaseClampToEdge", "(t, s, v);", NULL, 0U },
	{ "textureStore(", "tw", ", vec2i(), vec4f());", TEXTURE_VERTEX, V }
};

/* The number of texture functions that no stage refuses for themselves. */
#define TEXTURE_COUNT	12U

/* Memory every stage may use, however it is read. */
static const struct use readable[] = {
	{ "_ = ", "u", ";", NULL, 0U },
	{ "_ = ", "ro", ";", NULL, 0U },
	{ "_ = textureLoad(", "tr", ", vec2i());", NULL, 0U },
	{ "_ = ", "f", ";", NULL, 0U }
};

static void uses_in_stage(const struct use *use, uint32_t stage);
static void uses_table(const struct use *table, size_t count);
static void check_stages(void);
static void check_refused(void);
static void check_reach(void);
static void interface_is(const char *label, const char *source, uint32_t entry_index, const char *const *names, size_t count);
static void check_interfaces(void);
static int validate_placed(const char *source, const struct placed *placed, size_t count, struct wgsl_error *error);
static uint32_t variable_named(const struct wgsl_module *module, const char *name);
static void bindings_refused(const char *label, const char *before, const char *at, const char *after, const struct placed *placed, size_t count);
static void bindings_accepted(const char *label, const char *source, const struct placed *placed, size_t count);
static void check_bindings(void);
static void check_variable_bytes(void);
static void add(char *bytes, size_t *length, const char *text);
static void check_large_calls(void);
static void check_large_bindings(uint32_t entries, uint32_t pairs, int expected);
static void check_allocations(void);

/* Every case of what the stages and the entry points use. */
void
validate_uses_cases(void)
{
	check_stages();
	check_refused();
	check_reach();
	check_interfaces();
	check_bindings();
	check_variable_bytes();
	check_large_calls();
	check_large_bindings(5000U, 2500U, 0);
	check_large_bindings(14000U, 5000U, EINVAL);
	check_allocations();
}

/*
 * One statement in an entry point of one stage, written in the entry point and
 * through two functions; it is refused where it is written, or accepted.
 */
static void
uses_in_stage(
	const struct use *use,
	uint32_t stage)
{
	static char before[VALIDATE_SOURCE_SIZE];
	static char after[VALIDATE_SOURCE_SIZE];
	static char source[VALIDATE_SOURCE_SIZE];
	int refused;

	refused = 0;
	if ((use->refused & (1U << stage)) != 0U)
		refused = 1;

	/* The statement in the entry point. */
	snprintf(before, sizeof(before), "%s%s%s", RESOURCES, stage_heads[stage], use->before);
	snprintf(after, sizeof(after), "%s%s", use->after, stage_tails[stage]);
	if (refused != 0) {
		validate_bad(use->at, before, use->at, after, use->text);
	} else {
		snprintf(source, sizeof(source), "%s%s%s", before, use->at, after);
		validate_good(use->at, source);
	}

	/* The statement two calls below the entry point. */
	snprintf(before, sizeof(before), "%sfn g() { %s", RESOURCES, use->before);
	snprintf(after, sizeof(after), "%s } fn h() { g(); } %sh();%s", use->after, stage_heads[stage], stage_tails[stage]);
	if (refused != 0) {
		validate_bad(use->at, before, use->at, after, use->text);
	} else {
		snprintf(source, sizeof(source), "%s%s%s", before, use->at, after);
		validate_good(use->at, source);
	}
}

/* Each statement of a table in an entry point of each stage. */
static void
uses_table(
	const struct use *table,
	size_t count)
{
	size_t index;
	uint32_t stage;

	for (index = 0; index < count; index++) {
		for (stage = 0; stage < STAGES; stage++)
			uses_in_stage(&table[index], stage);
	}
}

/* Every restricted built-in function and memory, and the rest, in each stage. */
static void
check_stages(void)
{
	size_t builtin_count;
	size_t texture_count;

	/* The counts of the tables are those of the rules. */
	builtin_count = sizeof(builtins) / sizeof(builtins[0]);
	check(builtin_count == BUILTIN_COUNT, "stages", "twenty seven built-in functions");
	texture_count = sizeof(textures) / sizeof(textures[0]);
	check(texture_count == TEXTURE_COUNT, "stages", "twelve other texture functions");

	uses_table(builtins, builtin_count);
	uses_table(restricted, sizeof(restricted) / sizeof(restricted[0]));
	uses_table(textures, texture_count);
	uses_table(readable, sizeof(readable) / sizeof(readable[0]));
}

/* The errors the rules give as examples, at their places. */
static void
check_refused(void)
{
	validate_bad("call of an entry point", "@compute @workgroup_size(1) fn e() { } fn f() { ", "e", "(); }", ENTRY_CALLED);
	validate_bad("call from an entry point", "@fragment fn a() {} @fragment fn b() { ", "a", "(); }", ENTRY_CALLED);
	validate_bad("call of a later entry point", "@fragment fn b() { ", "a", "(); } @fragment fn a() {}", ENTRY_CALLED);
	validate_bad("derivative in compute", "@compute @workgroup_size(1) fn e() { _ = ", "dpdx", "(1.0); }", FRAGMENT_ONLY);
	validate_bad("sample in compute",
		     "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;"
		     " @compute @workgroup_size(1) fn e() { _ = ", "textureSample", "(t, s, vec2f()); }", FRAGMENT_ONLY);
	validate_bad("discard from vertex", "fn f() { ", "discard",
		     "; } @vertex fn v() -> @builtin(position) vec4f { f(); return vec4f(); }", DISCARD_ONLY);
	validate_bad("barrier in fragment", "@fragment fn m() { ", "workgroupBarrier", "(); }", COMPUTE_ONLY);
	validate_bad("workgroup in fragment", "var<workgroup> w: i32; @fragment fn m() { _ = ", "w", "; }", WORKGROUP_ONLY);
	validate_bad("atomic in vertex",
		     "var<workgroup> a: atomic<i32>; @vertex fn m() -> @builtin(position) vec4f { _ = ", "atomicLoad",
		     "(&a); return vec4f(); }", ATOMIC_VERTEX);
	validate_bad("storage in vertex",
		     "@group(0) @binding(0) var<storage, read_write> s: i32;"
		     " @vertex fn m() -> @builtin(position) vec4f { _ = ", "s", "; return vec4f(); }", BUFFER_VERTEX);
	validate_bad("storage texture in vertex",
		     "@group(0) @binding(0) var t: texture_storage_2d<rgba8unorm, write>;"
		     " @vertex fn m() -> @builtin(position) vec4f { textureStore(", "t", ", vec2i(), vec4f()); return vec4f(); }",
		     TEXTURE_VERTEX);
}

/* What is reached: statements that are never run count, and functions no entry point reaches do not. */
static void
check_reach(void)
{
	validate_good("unreached", "fn helper() { discard; } @vertex fn v() -> @builtin(position) vec4f { return vec4f(); }");
	validate_good("unreached of every kind",
		      "var<workgroup> w: i32; fn helper() { discard; workgroupBarrier(); _ = w; _ = dpdx(1.0); }"
		      " @fragment fn m() { }");
	validate_good("a function that hides a built-in",
		      "fn dpdx() {} @vertex fn m() -> @builtin(position) vec4f { dpdx(); return vec4f(); }");
	validate_bad("in a branch never taken", "@vertex fn m() -> @builtin(position) vec4f { if false { ", "discard",
		     "; } return vec4f(); }", DISCARD_ONLY);
	validate_bad("after a return", "@vertex fn m() -> @builtin(position) vec4f { return vec4f(); ", "discard", "; }",
		     DISCARD_ONLY);
	validate_bad("a later function", "@vertex fn m() -> @builtin(position) vec4f { g(); return vec4f(); } fn g() { ",
		     "discard", "; }", DISCARD_ONLY);
	validate_bad("the callee written first",
		     "fn g() { ", "discard", "; } @vertex fn m() -> @builtin(position) vec4f { g(); _ = dpdx(1.0); return vec4f(); }",
		     DISCARD_ONLY);
	validate_bad("the use before the call",
		     "fn g() { discard; } @vertex fn m() -> @builtin(position) vec4f { _ = ", "dpdx",
		     "(1.0); g(); return vec4f(); }", FRAGMENT_ONLY);
	validate_bad("the first entry point's",
		     "@vertex fn a() -> @builtin(position) vec4f { f(); return vec4f(); } fn f() { ", "discard",
		     "; } @compute @workgroup_size(1) fn c() { _ = dpdx(1.0); }", DISCARD_ONLY);
	validate_bad("the second entry point's",
		     "fn f() { } @fragment fn a() { f(); _ = dpdx(1.0); } @compute @workgroup_size(1) fn c() { f(); ", "discard",
		     "; }", DISCARD_ONLY);
}

/* Checks the variables and overrides one entry point uses, by their names, in the order of the source. */
static void
interface_is(
	const char *label,
	const char *source,
	uint32_t entry_index,
	const char *const *names,
	size_t count)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	struct wb_vector declarations;
	const uint32_t *node;
	const char *spelled;
	const uint32_t first = 7U;
	size_t length;
	size_t wanted;
	size_t index;
	int same;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* What is in the vector already stays ahead of what is added. */
	wb_vector_init(&declarations, sizeof(uint32_t));
	status = wb_vector_push(&declarations, &first);
	check(status == 0, label, "a first item");
	entry = wb_vector_at(&validated->entries, entry_index);
	status = wgsl_entry_interface(validated, entry, &declarations);
	check(status == 0, label, "the interface");
	check(declarations.count == count + 1U, label, "the number of declarations");
	if (declarations.count == count + 1U) {
		node = wb_vector_at(&declarations, 0U);
		check(*node == first, label, "the first item");
		for (index = 0; index < count; index++) {
			node = wb_vector_at(&declarations, index + 1U);
			spelled = wgsl_module_text(module, module->nodes[*node].token, &length);
			wanted = strlen(names[index]);
			same = 0;
			if (length == wanted && memcmp(spelled, names[index], wanted) == 0)
				same = 1;
			check(same, label, names[index]);
		}
	}
	wb_vector_release(&declarations);
	validate_close(module, checked, validated);
}

/* The interfaces of entry points, through calls, types, constants and overrides. */
static void
check_interfaces(void)
{
	static const char *const through_types[] = { "w", "n", "m" };
	static const char *const counted[] = { "n", "w" };
	static const char *const chained[] = { "a", "b", "k" };
	static const char *const other[] = { "c" };
	static const char *const overrides[] = { "x", "y", "z" };
	static const char *const none[] = { "a" };

	interface_is("through an alias and overrides",
		     "alias T = array<i32, n>; var<workgroup> w: T; override n = m * 2; @id(1) override m = 4;"
		     " @compute @workgroup_size(1) fn e() { w[0] = 1; }",
		     0U, through_types, 3U);
	interface_is("an array of structures counted by an override",
		     "struct S { a: i32 } override n = 4; var<workgroup> w: array<S, n>; var<private> unused: i32;"
		     " override other = 1; @compute @workgroup_size(1) fn e() { w[0].a = 1; w[1].a = 2; }",
		     0U, counted, 2U);
	interface_is("through calls, once each",
		     "var<private> a: i32; var<private> b: i32; var<private> c: i32; override k = 2;"
		     " fn g() { b = a; b = a; } fn h() { g(); a = 1; }"
		     " @compute @workgroup_size(k) fn e() { h(); } @fragment fn f() { c = 1; }",
		     0U, chained, 3U);
	interface_is("another entry point",
		     "var<private> a: i32; var<private> b: i32; var<private> c: i32; override k = 2;"
		     " fn g() { b = a; b = a; } fn h() { g(); a = 1; }"
		     " @compute @workgroup_size(k) fn e() { h(); } @fragment fn f() { c = 1; }",
		     1U, other, 1U);
	interface_is("overrides through overrides",
		     "override x = 1; override y = x + 1; override z = y; override unused = x;"
		     " @compute @workgroup_size(z) fn e() { }",
		     0U, overrides, 3U);
	interface_is("a constant is not listed",
		     "const n = 4; var<private> a: array<i32, n>; @fragment fn f() { const_assert n > 0; a[0] = n; }",
		     0U, none, 1U);
}

/* The VAR node of the module's variable of a name, or 0. */
static uint32_t
variable_named(
	const struct wgsl_module *module,
	const char *name)
{
	const struct wgsl_node *nodes;
	const char *spelled;
	uint32_t node;
	size_t length;
	size_t wanted;

	nodes = module->nodes;
	wanted = strlen(name);
	for (node = nodes[module->root].b; node != 0U; node = nodes[node].next) {
		if (nodes[node].kind != WGSL_NODE_VAR)
			continue;
		spelled = wgsl_module_text(module, nodes[node].token, &length);
		if (length == wanted && memcmp(spelled, name, wanted) == 0)
			return node;
	}

	/* There is none. */
	return 0;
}

/*
 * Runs the flow and the uses steps with a list of resources put in by hand, in
 * the order of group, binding and declaration.  Gives what the uses step gave.
 */
static int
validate_placed(
	const char *source,
	const struct placed *placed,
	size_t count,
	struct wgsl_error *error)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_validator validator;
	struct wgsl_resource resource;
	size_t length;
	size_t index;
	int status;

	/* The source is read and checked. */
	module = NULL;
	checked = NULL;
	length = strlen(source);
	status = wgsl_module_read(source, length, &module, error);
	check(status == 0, "resources", "parses");
	if (status != 0)
		return status;
	status = wgsl_module_check(module, &checked, error);
	check(status == 0, "resources", error->text);
	if (status != 0) {
		wgsl_module_free(module);
		return status;
	}

	/* The result, whose lists and arrays the two steps fill. */
	validated = calloc(1U, sizeof(*validated));
	check(validated != NULL, "resources", "a result");
	if (validated == NULL) {
		wgsl_checked_free(checked);
		wgsl_module_free(module);
		return ENOMEM;
	}
	validated->checked = checked;
	wb_vector_init(&validated->entries, sizeof(struct wgsl_entry));
	wb_vector_init(&validated->notices, sizeof(struct wgsl_notice));
	wb_vector_init(&validated->resources, sizeof(struct wgsl_resource));
	wb_vector_init(&validated->uses, sizeof(uint32_t));
	validated->flows = calloc(module->node_count, sizeof(*validated->flows));
	check(validated->flows != NULL, "resources", "flows");

	/* The validator, then the flow, which lists the entry points. */
	memset(&validator, 0, sizeof(validator));
	validator.checked = checked;
	validator.module = module;
	validator.validated = validated;
	validator.error = error;
	status = wgsl_flow_validate(&validator);
	check(status == 0, "resources", "the flow");

	/* The resources the test puts in. */
	for (index = 0; index < count; index++) {
		resource.variable = variable_named(module, placed[index].name);
		resource.group = placed[index].group;
		resource.binding = placed[index].binding;
		check(resource.variable != 0U, "resources", placed[index].name);
		status = wb_vector_push(&validated->resources, &resource);
		check(status == 0, "resources", "a resource");
	}

	/* The step that looks at them. */
	status = wgsl_uses_validate(&validator);
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);

	/* Succeeded: the step's answer. */
	return status;
}

/* A source whose resources are at places that are refused, at its middle part. */
static void
bindings_refused(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	const struct placed *placed,
	size_t count)
{
	static char source[VALIDATE_SOURCE_SIZE];
	struct wgsl_error error;
	size_t offset;
	int status;

	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	memset(&error, 0, sizeof(error));
	status = validate_placed(source, placed, count, &error);
	check(status == EINVAL, label, source);
	if (status != EINVAL)
		return;
	offset = strlen(before);
	check(error.offset == offset && error.length == strlen(at), label, "the place");
	check(strcmp(error.text, SHARED_BINDING) == 0, label, error.text);
}

/* A source whose resources are at places that are accepted. */
static void
bindings_accepted(
	const char *label,
	const char *source,
	const struct placed *placed,
	size_t count)
{
	struct wgsl_error error;
	int status;

	memset(&error, 0, sizeof(error));
	status = validate_placed(source, placed, count, &error);
	check(status == 0, label, error.text);
}

/* Two resources at one place are refused only when one entry point uses both. */
static void
check_bindings(void)
{
	static const struct placed two[] = { { "a", 0U, 0U }, { "b", 0U, 0U } };
	static const struct placed three[] = { { "a", 0U, 0U }, { "b", 0U, 0U }, { "c", 0U, 0U } };
	static const struct placed pairs[] = { { "c", 0U, 1U }, { "d", 0U, 1U } };
	static const struct placed addresses[] = { { "c", 0U, 0U }, { "d", 0U, 0U }, { "a", 0U, 1U }, { "b", 0U, 1U } };
	static const struct placed apart[] = { { "a", 0U, 0U }, { "b", 1U, 0U } };

	bindings_refused("both",
			 "@group(0) @binding(0) var<uniform> a: i32; @group(0) @binding(0) var<uniform> ", "b",
			 ": i32; @fragment fn e() { _ = a; _ = b; }", two, 2U);
	bindings_refused("both, the later used first",
			 "var<uniform> a: i32; var<uniform> ", "b", ": i32; @fragment fn e() { _ = b; _ = a; }", two, 2U);
	bindings_refused("through a function",
			 "var<uniform> a: i32; var<uniform> ", "b",
			 ": i32; fn g() { _ = b; } @fragment fn e() { _ = a; g(); }", two, 2U);
	bindings_refused("the first and the third of three",
			 "var<uniform> a: i32; var<uniform> b: i32; var<uniform> ", "c",
			 ": i32; @fragment fn e() { _ = c; _ = a; }", three, 3U);
	bindings_refused("the lowest address of two",
			 "var<uniform> c: i32; var<uniform> ", "d",
			 ": i32; var<uniform> a: i32; var<uniform> b: i32; @fragment fn e() { _ = a; _ = b; _ = c; _ = d; }",
			 addresses, 4U);
	bindings_refused("the second entry point",
			 "var<uniform> a: i32; var<uniform> ", "b",
			 ": i32; @fragment fn e() { _ = a; } @fragment fn f() { _ = a; _ = b; }", two, 2U);
	bindings_accepted("one each",
			  "var<uniform> a: i32; var<uniform> b: i32; @fragment fn e() { _ = a; } @fragment fn f() { _ = b; }",
			  two, 2U);
	bindings_accepted("a function no entry point reaches",
			  "var<uniform> a: i32; var<uniform> b: i32; fn g() { _ = a; _ = b; } @fragment fn e() { }", two, 2U);
	bindings_accepted("another group",
			  "var<uniform> a: i32; var<uniform> b: i32; @fragment fn e() { _ = a; _ = b; }", apart, 2U);
	bindings_accepted("no entry point",
			  "var<uniform> c: i32; var<uniform> d: i32; fn g() { _ = c; _ = d; }", pairs, 2U);
}

/*
 * A function's variables, and the private variables one shader uses, may take
 * 65536 bytes: 16384 words of 4 bytes and not one more.  The 8192 bytes every
 * implementation supports are well within it.
 */
static void
check_variable_bytes(void)
{
	validate_good("a function variable of 8192 bytes and a loop's counter",
		      "@compute @workgroup_size(1) fn e() { var a: array<u32, 2048>;"
		      " for (var i = 0; i < 2048; i++) { a[i] = 1u; } }");
	validate_good("a function variable of 65536 bytes",
		      "@compute @workgroup_size(1) fn e() { var a: array<u32, 16384>; a[0] = 1u; }");
	validate_bad("a function variable of 65540 bytes", "@compute @workgroup_size(1) fn e() { var ", "a",
		     ": array<u32, 16385>; a[0] = 1u; }", FUNCTION_BYTES);
	validate_bad("a function variable of 2000000000 bytes", "@compute @workgroup_size(1) fn e() { var ", "a",
		     ": array<u32, 500000000>; a[0] = 1u; }", FUNCTION_BYTES);
	validate_bad("two variables of a function",
		     "@compute @workgroup_size(1) fn e() { var a: array<u32, 16000>; if a[0] == 0u { var ", "b",
		     ": array<u32, 385>; b[0] = 1u; } }", FUNCTION_BYTES);
	validate_bad("a function no entry point reaches", "fn helper() { var ", "a", ": array<vec4f, 4097>; }",
		     FUNCTION_BYTES);
	validate_good("two functions of 65536 bytes each",
		      "fn helper() { var b: array<u32, 16384>; } fn other() { var c: array<u32, 16384>; }"
		      " @compute @workgroup_size(1) fn e() { var a: array<u32, 16384>; helper(); other(); }");

	validate_good("a private variable of 65536 bytes",
		      "var<private> a: array<u32, 16384>; @compute @workgroup_size(1) fn e() { a[0] = 1u; }");
	validate_bad("a private variable of 65540 bytes", "var<private> ", "a",
		     ": array<u32, 16385>; @compute @workgroup_size(1) fn e() { a[0] = 1u; }", PRIVATE_BYTES);
	validate_bad("two private variables of one shader", "var<private> a: array<u32, 8193>; var<private> ", "b",
		     ": array<u32, 8192>; fn helper() { b[0] = 1u; }"
		     " @compute @workgroup_size(1) fn e() { a[0] = 1u; helper(); }", PRIVATE_BYTES);
	validate_bad("the second shader's private variables",
		     "var<private> a: array<u32, 8193>; var<private> ", "b",
		     ": array<u32, 8192>; @fragment fn f() { a[0] = 1u; }"
		     " @compute @workgroup_size(1) fn e() { a[0] = 1u; b[0] = 1u; }", PRIVATE_BYTES);
	validate_good("private variables of two shaders",
		      "var<private> a: array<u32, 8193>; var<private> b: array<u32, 8192>;"
		      " @fragment fn f() { a[0] = 1u; } @compute @workgroup_size(1) fn e() { b[0] = 1u; }");
	validate_good("a private variable no shader uses",
		      "var<private> a: array<u32, 500000000>; @compute @workgroup_size(1) fn e() { }");
	validate_good("workgroup memory is not of this limit",
		      "var<workgroup> a: array<u32, 4096>; @compute @workgroup_size(1) fn e() { a[0] = 1u; }");

	validate_allocations("private variables of two shaders",
			     "var<private> a: array<u32, 8193>; var<private> b: array<u32, 8192>;"
			     " @fragment fn f() { a[0] = 1u; } @compute @workgroup_size(1) fn e() { b[0] = 1u; }");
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
	if (*length + added >= VALIDATE_LARGE_SIZE)
		return;
	memcpy(bytes + *length, text, added);
	*length += added;
}

/* A long chain of calls, and many functions that each call many. */
static void
check_large_calls(void)
{
	static char bytes[VALIDATE_LARGE_SIZE];
	char piece[64];
	size_t length;
	uint32_t index;
	uint32_t called;
	uint32_t first;

	/* 30,000 functions, each calling the one before it, below one entry point. */
	length = 0;
	add(bytes, &length, "fn f0(){}");
	for (index = 1U; index < 30000U; index++) {
		snprintf(piece, sizeof(piece), "fn f%u(){f%u();}", index, index - 1U);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "@fragment fn e(){f29999();}");
	validate_large("call chain", bytes, length);

	/* 300 functions, each calling the 200 before it, or all there are. */
	length = 0;
	for (index = 0; index < 300U; index++) {
		snprintf(piece, sizeof(piece), "fn f%u(){", index);
		add(bytes, &length, piece);
		first = 0;
		if (index > 200U)
			first = index - 200U;
		for (called = first; called < index; called++) {
			snprintf(piece, sizeof(piece), "f%u();", called);
			add(bytes, &length, piece);
		}
		add(bytes, &length, "}");
	}
	add(bytes, &length, "@fragment fn e(){f299();}");
	validate_large("calls of calls", bytes, length);
}

/*
 * Many entry points that reach one function naming one variable of each pair
 * that shares a binding: none collides, and the searches count their work.
 */
static void
check_large_bindings(
	uint32_t entries,
	uint32_t pairs,
	int expected)
{
	static char bytes[VALIDATE_LARGE_SIZE];
	static struct placed placed[20000];
	static char names[20000][16];
	struct wgsl_error error;
	struct timespec before;
	struct timespec after;
	char piece[64];
	double seconds;
	size_t length;
	uint32_t index;
	int status;

	/* The variables, two at each binding. */
	length = 0;
	for (index = 0; index < pairs * 2U; index++) {
		snprintf(names[index], sizeof(names[index]), "r%u", index);
		snprintf(piece, sizeof(piece), "var<uniform>r%u:i32;", index);
		add(bytes, &length, piece);
		placed[index].name = names[index];
		placed[index].group = 0;
		placed[index].binding = index / 2U;
	}

	/* A function naming the first of each pair, and the entry points that call it. */
	add(bytes, &length, "fn f(){");
	for (index = 0; index < pairs; index++) {
		snprintf(piece, sizeof(piece), "_=r%u;", index * 2U);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "}");
	for (index = 0; index < entries; index++) {
		snprintf(piece, sizeof(piece), "@fragment fn e%u(){f();}", index);
		add(bytes, &length, piece);
	}
	check(length < VALIDATE_LARGE_SIZE - 64U, "bindings", "the source fits");
	bytes[length] = '\0';

	/* Timed; the reading and the checking are part of it. */
	memset(&error, 0, sizeof(error));
	clock_gettime(CLOCK_MONOTONIC, &before);
	status = validate_placed(bytes, placed, pairs * 2U, &error);
	clock_gettime(CLOCK_MONOTONIC, &after);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("large bindings %u x %u: %zu bytes, %.3f s, %d %s\n", entries, pairs * 2U, length, seconds, status, error.text);
	check(status == expected, "bindings", error.text);
	if (expected == EINVAL)
		check(strcmp(error.text, TOO_LARGE) == 0, "bindings", error.text);
	check(seconds < USES_LARGE_SECONDS, "bindings", "takes too long");
}

/* Every allocation of the validation of a module that names much fails once. */
static void
check_allocations(void)
{
	validate_allocations("memory uses",
			     RESOURCES "override k = 2; fn g() { _ = rw; _ = u; atomicStore(&sa, 1u); }"
			     " fn h() { g(); g(); } @compute @workgroup_size(k) fn c() { h(); _ = wg; } @fragment fn e() { g(); }");
}
