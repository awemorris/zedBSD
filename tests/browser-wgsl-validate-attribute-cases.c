/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the attributes of WGSL (12) and of the diagnostic controls
 * (2.3): which attribute each kind of declaration and statement may have, the
 * group and binding of a resource, the number of an override, the stages and
 * the workgroup size, must_use, the built-in values, interpolation, invariant
 * and locations of input and output, and the lists the validation makes.
 *
 * Every place and text is worked out by hand from the language's rules.
 */

#include "browser-wgsl-validate-host-test.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals the checks expect. */
#define MISPLACED		"this attribute cannot be used here"
#define EXTENSION		"this attribute needs an extension that is not available"
#define NO_PLACE		"a resource needs both a group and a binding"
#define NEGATIVE		"the value cannot be negative"
#define NOT_VALUE		"this is not a value"
#define NOT_CONSTANT		"this must be a constant expression"
#define NOT_OVERRIDABLE		"this must be a constant or an override expression"
#define NOT_INTEGER		"this must be an i32 or a u32"
#define NOT_I32			"the value does not fit an i32"
#define NOT_U32			"the value does not fit a u32"
#define ID_RANGE		"an id must be from 0 to 65535"
#define ID_USED			"the id is already used"
#define NOT_POSITIVE		"the value must be positive"
#define SIZES			"the sizes of a workgroup must be of one type"
#define STAGES			"a function can be of one shader stage only"
#define SIZE_NOT_COMPUTE	"only a compute shader has a workgroup size"
#define NO_SIZE			"a compute shader needs a workgroup size"
#define MUST_USE		"only a function that returns a value can have this attribute"
#define RULE_GIVEN		"the severity of this rule is already given"
#define UNKNOWN_RULE		"this diagnostic rule is not known"
#define NOT_KNOWN		"this built-in value is not known"
#define BUILTIN_EXTENSION	"this built-in value needs an extension that is not available"
#define BOTH			"a value has either a location or a built-in value"
#define INTERPOLATION		"the interpolation must be perspective, linear or flat"
#define SAMPLING		"this sampling does not fit the interpolation"
#define NOT_LOCATED		"only a value with a location can be interpolated"
#define NOT_POSITION		"only the position can be invariant"
#define LOCATION_TYPE		"a value with a location must be a number or a vector of numbers"
#define LOCATION_USED		"the location is already used"
#define SEVERITY		"a severity must be error, warning, info or off"

/* The places an attribute may be written before, and how many there are. */
enum place {
	PLACE_VAR,
	PLACE_OVERRIDE,
	PLACE_FUNCTION,
	PLACE_PARAMETER,
	PLACE_RESULT,
	PLACE_MEMBER,
	PLACE_BLOCK,
	PLACE_COUNT
};

/*
 * One attribute: how it is written, whether it needs an extension, and for
 * each place the source around it where it may stand (NULL where it may not).
 */
struct row {
	const char *text;
	int extension;
	const char *before[PLACE_COUNT];
	const char *after[PLACE_COUNT];
};

/* A source around each place for the attributes that may not stand there. */
static const char *const refused_before[PLACE_COUNT] = {
	"", "", "", "@fragment fn f(", "@fragment fn f() -> ", "struct S { ", "fn f() { "
};
static const char *const refused_after[PLACE_COUNT] = {
	" var<private> v: i32;", " override o: i32;", " fn f() {}", " a: f32) {}", " vec4f { return vec4f(); }", " m: f32 }", " { } }"
};

#define VERTEX_RESULT	" vec4f { return vec4f(); }"

/* The eighteen attributes, in the order of their names. */
static const struct row rows[] = {
	{ "@align(16)", 0, { [PLACE_MEMBER] = "struct S { " }, { [PLACE_MEMBER] = " m: f32 }" } },
	{ "@binding(0)", 0, { [PLACE_VAR] = "@group(0) " }, { [PLACE_VAR] = " var<uniform> u: vec4f;" } },
	{ "@blend_src(0)", 1, { NULL }, { NULL } },
	{ "@builtin(position)", 0,
	  { [PLACE_PARAMETER] = "@fragment fn f(", [PLACE_RESULT] = "@vertex fn f() -> ", [PLACE_MEMBER] = "struct S { " },
	  { [PLACE_PARAMETER] = " a: vec4f) {}", [PLACE_RESULT] = VERTEX_RESULT, [PLACE_MEMBER] = " m: vec4f }" } },
	{ "@compute", 0, { [PLACE_FUNCTION] = "" }, { [PLACE_FUNCTION] = " @workgroup_size(1) fn f() {}" } },
	{ "@const", 0, { NULL }, { NULL } },
	{ "@diagnostic(off, derivative_uniformity)", 0, { [PLACE_FUNCTION] = "", [PLACE_BLOCK] = "fn f() { " },
	  { [PLACE_FUNCTION] = " fn f() {}", [PLACE_BLOCK] = " { } }" } },
	{ "@fragment", 0, { [PLACE_FUNCTION] = "" }, { [PLACE_FUNCTION] = " fn f() {}" } },
	{ "@group(0)", 0, { [PLACE_VAR] = "" }, { [PLACE_VAR] = " @binding(0) var<uniform> u: vec4f;" } },
	{ "@id(0)", 0, { [PLACE_OVERRIDE] = "" }, { [PLACE_OVERRIDE] = " override o: i32;" } },
	{ "@interpolate(flat)", 0,
	  { [PLACE_PARAMETER] = "@fragment fn f(@location(0) ", [PLACE_RESULT] = "@fragment fn f() -> @location(0) ",
	    [PLACE_MEMBER] = "struct S { @location(0) " },
	  { [PLACE_PARAMETER] = " a: f32) {}", [PLACE_RESULT] = VERTEX_RESULT, [PLACE_MEMBER] = " m: f32 }" } },
	{ "@invariant", 0,
	  { [PLACE_PARAMETER] = "@fragment fn f(@builtin(position) ", [PLACE_RESULT] = "@vertex fn f() -> @builtin(position) ",
	    [PLACE_MEMBER] = "struct S { @builtin(position) " },
	  { [PLACE_PARAMETER] = " a: vec4f) {}", [PLACE_RESULT] = VERTEX_RESULT, [PLACE_MEMBER] = " m: vec4f }" } },
	{ "@location(0)", 0,
	  { [PLACE_PARAMETER] = "@fragment fn f(", [PLACE_RESULT] = "@fragment fn f() -> ", [PLACE_MEMBER] = "struct S { " },
	  { [PLACE_PARAMETER] = " a: f32) {}", [PLACE_RESULT] = VERTEX_RESULT, [PLACE_MEMBER] = " m: f32 }" } },
	{ "@must_use", 0, { [PLACE_FUNCTION] = "" }, { [PLACE_FUNCTION] = " fn f() -> i32 { return 0; }" } },
	{ "@size(16)", 0, { [PLACE_MEMBER] = "struct S { " }, { [PLACE_MEMBER] = " m: f32 }" } },
	{ "@subgroup_size(8)", 1, { NULL }, { NULL } },
	{ "@vertex", 0, { [PLACE_FUNCTION] = "" }, { [PLACE_FUNCTION] = " fn f() -> @builtin(position)" VERTEX_RESULT } },
	{ "@workgroup_size(1)", 0, { [PLACE_FUNCTION] = "@compute " }, { [PLACE_FUNCTION] = " fn f() {}" } }
};

/* One refused source in three parts and the text. */
struct refusal {
	const char *before;
	const char *at;
	const char *after;
	const char *text;
};

/* The examples of the refusals, the middle part the place of each. */
static const struct refusal refusals[] = {
	{ "", "@vertex", " var<private> v: i32;", MISPLACED },
	{ "", "@const", " fn f() { }", MISPLACED },
	{ "fn f(", "@location(0)", " a: i32) { }", MISPLACED },
	{ "fn f() -> ", "@location(0)", " f32 { return 0.0; }", MISPLACED },
	{ "struct S { ", "@blend_src(0)", " @location(0) a: f32 }", EXTENSION },
	{ "var<uniform> ", "u", ": vec4f;", NO_PLACE },
	{ "@group(0) var ", "t", ": texture_2d<f32>;", NO_PLACE },
	{ "@binding(0) var ", "s", ": sampler;", NO_PLACE },
	{ "", "@group(0)", " @binding(0) var<private> p: i32;", MISPLACED },
	{ "", "@binding(0)", " var<workgroup> p: i32;", MISPLACED },
	{ "@group(", "-1", ") @binding(0) var<uniform> u: vec4f;", NEGATIVE },
	{ "@group(0) @binding(", "-1", ") var<uniform> u: vec4f;", NEGATIVE },
	{ "@group(", "3000000000", ") @binding(0) var<uniform> u: vec4f;", NOT_I32 },
	{ "@group(", "1.5", ") @binding(0) var<uniform> u: vec4f;", NOT_INTEGER },
	{ "@group(", "true", ") @binding(0) var<uniform> u: vec4f;", NOT_INTEGER },
	{ "override o = 1; @group(", "o", ") @binding(0) var<uniform> u: vec4f;", NOT_CONSTANT },
	{ "var<private> q: i32; @group(0) @binding(", "q", ") var<uniform> u: vec4f;", NOT_CONSTANT },
	{ "@id(", "65536", ") override a: i32;", ID_RANGE },
	{ "@id(", "-1", ") override a: i32;", ID_RANGE },
	{ "@id(", "4294967295u", ") override a: i32;", ID_RANGE },
	{ "override o = 1; @id(", "o", ") override a: i32;", NOT_CONSTANT },
	{ "@id(1) override a: i32; @id(", "1", ") override b: i32;", ID_USED },
	{ "@id(1) override a: f32; @id(", "1", ") override b: f32;", ID_USED },
	{ "@id(2) override a: i32; @id(5) override b: i32; @id(", "5", ") override c: i32; @id(2) override d: i32;", ID_USED },
	{ "@compute @workgroup_size(", "0", ") fn f() { }", NOT_POSITIVE },
	{ "@compute @workgroup_size(1, ", "-2", ") fn f() { }", NOT_POSITIVE },
	{ "@compute @workgroup_size(", "-1", ", 4u) fn f() { }", NOT_U32 },
	{ "@compute @workgroup_size(", "3000000000", ") fn f() { }", NOT_I32 },
	{ "@compute @workgroup_size(8i, ", "4u", ") fn f() { }", SIZES },
	{ "@compute @workgroup_size(8, 4u, ", "2i", ") fn f() { }", SIZES },
	{ "@compute @workgroup_size(", "1.0", ") fn f() { }", NOT_INTEGER },
	{ "var<private> p: i32; @compute @workgroup_size(", "p", ") fn f() { }", NOT_OVERRIDABLE },
	{ "@vertex ", "@fragment", " fn f() { }", STAGES },
	{ "@compute @workgroup_size(1) ", "@vertex", " fn f() { }", STAGES },
	{ "", "@workgroup_size(1)", " fn f() { }", SIZE_NOT_COMPUTE },
	{ "@fragment ", "@workgroup_size(1)", " fn f() { }", SIZE_NOT_COMPUTE },
	{ "@compute fn ", "f", "() { }", NO_SIZE },
	{ "", "@must_use", " fn f() { }", MUST_USE },
	{ "diagnostic(", "fatal", ", derivative_uniformity);", SEVERITY },
	{ "@diagnostic(", "fatal", ", derivative_uniformity) fn f() { }", SEVERITY },
	{ "@diagnostic(off, a) ", "@diagnostic(off, a)", " fn f() { }", RULE_GIVEN },
	{ "diagnostic(off, a); ", "diagnostic(info, a)", ";", RULE_GIVEN },
	{ "diagnostic(off, a); diagnostic(off, a); ", "diagnostic(info, a)", "; diagnostic(error, a);", RULE_GIVEN },
	{ "diagnostic(off, a.b); ", "diagnostic(warning, a.b)", ";", RULE_GIVEN },
	{ "fn f() { @diagnostic(off, b) @diagnostic(off, a) ", "@diagnostic(info, a)", " @diagnostic(off, b) { } }", RULE_GIVEN },
	{ "fn f() { @diagnostic(off, a.b) ", "@diagnostic(off, a.b)", " if true { } }", RULE_GIVEN },
	{ "fn f() { @diagnostic(off, derivative_uniformity) ", "@diagnostic(off, derivative_uniformity)", " loop { break; } }", RULE_GIVEN },
	{ "fn f() { ", "@location(0)", " if true { } }", MISPLACED },
	{ "fn f() { ", "@must_use", " { } }", MISPLACED },
	{ "@fragment fn f(@builtin(", "foo", ") a: f32) {}", NOT_KNOWN },
	{ "struct S { @builtin(", "Position", ") a: vec4f }", NOT_KNOWN },
	{ "@fragment fn f(@builtin(", "subgroup_size", ") a: u32) {}", BUILTIN_EXTENSION },
	{ "@fragment fn f(@location(0) @interpolate(", "smoothly", ") a: f32) {}", INTERPOLATION },
	{ "@fragment fn f(@location(0) @interpolate(flat, ", "center", ") a: f32) {}", SAMPLING },
	{ "@fragment fn f(@location(0) @interpolate(linear, ", "first", ") a: f32) {}", SAMPLING },
	{ "@fragment fn f(@location(0) @interpolate(flat, ", "foo", ") a: f32) {}", SAMPLING },
	{ "@fragment fn f(", "@interpolate(flat)", " @builtin(position) a: vec4f) {}", NOT_LOCATED },
	{ "struct S { ", "@interpolate(linear)", " a: f32 }", NOT_LOCATED },
	{ "@fragment fn f(", "@invariant", " @location(0) a: f32) {}", NOT_POSITION },
	{ "struct S { ", "@invariant", " a: vec4f }", NOT_POSITION },
	{ "struct S { @builtin(position) ", "@location(0)", " a: vec4f }", BOTH },
	{ "@fragment fn f(@location(0) ", "@builtin(position)", " a: vec4f) {}", BOTH },
	{ "struct S { ", "@location(0)", " a: bool }", LOCATION_TYPE },
	{ "@fragment fn f(", "@location(0)", " x: vec3<bool>) {}", LOCATION_TYPE },
	{ "struct S { ", "@location(0)", " a: array<f32, 2> }", LOCATION_TYPE },
	{ "struct S { ", "@location(0)", " a: mat2x2f }", LOCATION_TYPE },
	{ "struct T { b: f32 } struct S { ", "@location(0)", " a: T }", LOCATION_TYPE },
	{ "struct S { ", "@location(0)", " a: atomic<i32> }", LOCATION_TYPE },
	{ "struct S { @location(1) a: f32, @location(", "1", ") b: f32 }", LOCATION_USED },
	{ "struct S { @location(3) a: f32, @location(0) b: f32, @location(", "3", ") c: f32, @location(0) d: f32 }", LOCATION_USED },
	{ "struct S { @location(", "-1", ") a: f32 }", NEGATIVE },
	{ "override o = 1; struct S { @location(", "o", ") a: f32 }", NOT_CONSTANT }
};

/* Sources that are accepted with no notice. */
static const char *const accepted[] = {
	"const g = 1; @group(g) @binding(g + 1) var<uniform> u: vec4f;",
	"@group(3000000000u) @binding(2147483647) var<uniform> u: vec4f;",
	"@group(0) @binding(0) var<storage, read_write> s: array<f32>; @group(0) @binding(1) var t: texture_2d<f32>;",
	"@compute @workgroup_size(8, 4u) fn f() {}",
	"@compute @workgroup_size(2u, 4, 6u) fn f() {}",
	"override o = 0; @compute @workgroup_size(o) fn f() {}",
	"override o = 1i; @compute @workgroup_size(o, 2) fn f() {}",
	"@id(0) override a: i32; @id(65535u) override b: i32; override c: i32; override d: i32;",
	"@fragment fn f(@location(0) x: vec4<f32>) {}",
	"@fragment fn f(@location(0) @interpolate(flat) x: u32) {}",
	"struct S { @location(0) a: f32, @location(1) b: f32 } struct T { @location(0) c: f32 }",
	"struct S { @align(16) @size(16) @location(0) a: f32 }",
	"@diagnostic(off, derivative_uniformity) @diagnostic(warning, foo.bar) fn f() {}",
	"diagnostic(off, derivative_uniformity); diagnostic(off, derivative_uniformity); diagnostic(info, a.b); diagnostic(off, a.c); fn f() {}",
	"fn f() { @diagnostic(off, a.b) @diagnostic(off, a.c) @diagnostic(off, b.b) { } }",
	"fn f() { @diagnostic(off, derivative_uniformity) switch 1 { default: { } } @diagnostic(off, derivative_uniformity) for (;;) { break; } }",
	"var<private> c: bool; fn f() { @diagnostic(off, derivative_uniformity) while c { } loop @diagnostic(off, derivative_uniformity) { break; } }"
};

/* The built-in values, each on a stage, direction and type that fit it. */
static const struct {
	const char *source;
	uint8_t builtin;
} builtins[] = {
	{ "@vertex fn f(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { return vec4f(); }", WGSL_IO_VERTEX_INDEX },
	{ "@vertex fn f(@builtin(instance_index) i: u32) -> @builtin(position) vec4f { return vec4f(); }", WGSL_IO_INSTANCE_INDEX },
	{ "@fragment fn f(@builtin(position) p: vec4f) {}", WGSL_IO_POSITION },
	{ "@fragment fn f(@builtin(front_facing) b: bool) {}", WGSL_IO_FRONT_FACING },
	{ "struct S { @builtin(frag_depth) d: f32 } @fragment fn f() -> S { return S(); }", WGSL_IO_FRAG_DEPTH },
	{ "@fragment fn f(@builtin(sample_index) i: u32) {}", WGSL_IO_SAMPLE_INDEX },
	{ "@fragment fn f(@builtin(sample_mask) m: u32) {}", WGSL_IO_SAMPLE_MASK },
	{ "@compute @workgroup_size(1) fn f(@builtin(local_invocation_id) i: vec3u) {}", WGSL_IO_LOCAL_INVOCATION_ID },
	{ "@compute @workgroup_size(1) fn f(@builtin(local_invocation_index) i: u32) {}", WGSL_IO_LOCAL_INVOCATION_INDEX },
	{ "@compute @workgroup_size(1) fn f(@builtin(global_invocation_id) i: vec3u) {}", WGSL_IO_GLOBAL_INVOCATION_ID },
	{ "@compute @workgroup_size(1) fn f(@builtin(workgroup_id) i: vec3u) {}", WGSL_IO_WORKGROUP_ID },
	{ "@compute @workgroup_size(1) fn f(@builtin(num_workgroups) i: vec3u) {}", WGSL_IO_NUM_WORKGROUPS }
};

/* The built-in values that need an extension. */
static const char *const extension_builtins[] = {
	"clip_distances", "primitive_index", "global_invocation_index", "workgroup_index",
	"subgroup_invocation_id", "subgroup_size", "subgroup_id", "num_subgroups"
};

/* The names of the interpolations and the samplings, the empty one for none. */
static const char *const interpolations[] = { "perspective", "linear", "flat" };
static const char *const samplings[] = { "", "center", "centroid", "sample", "first", "either" };

static void check_places(void);
static void check_refused(void);
static void check_accepted(void);
static void check_notices(void);
static void check_builtins(void);
static void check_interpolations(void);
static void check_io(void);
static void check_lists(void);
static void check_large_attributes(void);
static void add(char *bytes, size_t *length, const char *text);
static const struct wgsl_io_attributes *first_io(const struct wgsl_validated *validated, uint32_t kind);

/* Every case of the attributes. */
void
validate_attribute_cases(void)
{
	check_places();
	check_refused();
	check_accepted();
	check_notices();
	check_builtins();
	check_interpolations();
	check_io();
	check_lists();
	check_large_attributes();
}

/* Every attribute at every place: accepted where it may stand, refused elsewhere. */
static void
check_places(void)
{
	static char source[VALIDATE_SOURCE_SIZE];
	const struct row *row;
	const char *text;
	size_t index;
	int place;
	int count;

	/* The table holds each attribute once. */
	check(sizeof(rows) / sizeof(rows[0]) == (size_t)WGSL_ATTRIBUTE_COUNT, "places", "eighteen attributes");

	/* Each attribute is tried at each place. */
	count = 0;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		row = &rows[index];
		for (place = 0; place < (int)PLACE_COUNT; place++) {
			count++;
			if (row->before[place] != NULL) {
				snprintf(source, sizeof(source), "%s%s%s", row->before[place], row->text, row->after[place]);
				validate_good("a place it may stand", source);
				continue;
			}

			/* An attribute of an extension is told apart from a misplaced one. */
			text = MISPLACED;
			if (row->extension != 0)
				text = EXTENSION;
			validate_bad(row->text, refused_before[place], row->text, refused_after[place], text);
		}
	}
	check(count == 126, "places", "one hundred and twenty-six");
	printf("places: %d\n", count);
}

/* The refusals of the examples. */
static void
check_refused(void)
{
	size_t index;

	/* Each is refused at its middle part. */
	for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++)
		validate_bad(refusals[index].text, refusals[index].before, refusals[index].at, refusals[index].after, refusals[index].text);

	/* A name that is no value cannot be a number. */
	validate_bad("a type is no value", "@group(", "i32", ") @binding(0) var<uniform> u: vec4f;", NOT_VALUE);
	validate_bad("a type is no size", "@compute @workgroup_size(", "i32", ") fn f() {}", NOT_VALUE);
}

/* The sources that are accepted. */
static void
check_accepted(void)
{
	size_t index;

	/* None is noted. */
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++)
		validate_good("accepted", accepted[index]);
}

/* A rule of one part that is not known is noted once, at the rule. */
static void
check_notices(void)
{
	validate_noted("a directive's rule", "diagnostic(off, ", "foo", "); fn f() {}", WGSL_SEVERITY_WARNING, UNKNOWN_RULE);
	validate_noted("an attribute's rule", "@diagnostic(error, ", "foo", ") fn f() {}", WGSL_SEVERITY_WARNING, UNKNOWN_RULE);
	validate_noted("a statement's rule", "fn f() { @diagnostic(off, ", "foo", ") { } }", WGSL_SEVERITY_WARNING, UNKNOWN_RULE);
	validate_noted("one notice for two", "diagnostic(off, ", "foo", "); diagnostic(off, bar); fn f() {}", WGSL_SEVERITY_WARNING, UNKNOWN_RULE);
}

/* Each built-in value is read, and each of an extension refused. */
static void
check_builtins(void)
{
	static char source[VALIDATE_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_io_attributes *io;
	uint32_t kind;
	size_t index;
	int status;

	/* The twelve there are. */
	check(sizeof(builtins) / sizeof(builtins[0]) == (size_t)WGSL_IO_COUNT - 1U, "builtins", "twelve");
	for (index = 0; index < sizeof(builtins) / sizeof(builtins[0]); index++) {
		status = validate_open(builtins[index].source, &module, &checked, &validated);
		check(status == 0, "builtin", builtins[index].source);
		if (status == 0) {
			kind = WGSL_NODE_PARAMETER;
			if (builtins[index].builtin == WGSL_IO_FRAG_DEPTH)
				kind = WGSL_NODE_MEMBER;
			io = first_io(validated, kind);
			check(io != NULL && io->builtin == builtins[index].builtin, "builtin", builtins[index].source);
			check(io != NULL && io->location == WGSL_NO_LOCATION, "builtin", "no location");
		}
		validate_close(module, checked, validated);
	}

	/* The eight of extensions. */
	for (index = 0; index < sizeof(extension_builtins) / sizeof(extension_builtins[0]); index++) {
		snprintf(source, sizeof(source), "@fragment fn f(@builtin(");
		validate_bad(extension_builtins[index], source, extension_builtins[index], ") a: u32) {}", BUILTIN_EXTENSION);
	}
}

/* Every interpolation with every sampling and with none. */
static void
check_interpolations(void)
{
	static char source[VALIDATE_SOURCE_SIZE];
	static char before[VALIDATE_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_io_attributes *io;
	size_t kind;
	size_t sample;
	int fits;
	int status;

	/* Flat takes none, first or either; the others none, center, centroid or sample. */
	for (kind = 0; kind < sizeof(interpolations) / sizeof(interpolations[0]); kind++) {
		for (sample = 0; sample < sizeof(samplings) / sizeof(samplings[0]); sample++) {
			fits = 0;
			if (sample == 0U)
				fits = 1;
			else if (kind == 2U && sample >= 4U)
				fits = 1;
			else if (kind != 2U && sample <= 3U)
				fits = 1;

			/* The values of the names are in the order of the tables. */
			if (fits == 0) {
				snprintf(before, sizeof(before), "@fragment fn f(@location(0) @interpolate(%s, ", interpolations[kind]);
				validate_bad("sampling", before, samplings[sample], ") a: f32) {}", SAMPLING);
				continue;
			}
			if (sample == 0U)
				snprintf(source, sizeof(source), "@fragment fn f(@location(0) @interpolate(%s) a: f32) {}", interpolations[kind]);
			else
				snprintf(source, sizeof(source), "@fragment fn f(@location(0) @interpolate(%s, %s) a: f32) {}",
					 interpolations[kind], samplings[sample]);
			status = validate_open(source, &module, &checked, &validated);
			check(status == 0, "interpolation", source);
			if (status == 0) {
				io = first_io(validated, WGSL_NODE_PARAMETER);
				check(io != NULL && io->interpolation == (uint8_t)(kind + 1U), "interpolation", source);
				check(io != NULL && io->sampling == (uint8_t)sample, "sampling", source);
			}
			validate_close(module, checked, validated);
		}
	}
}

/* What is listed of the input and output of parameters, results and members. */
static void
check_io(void)
{
	static const char source[] =
		"struct S { @builtin(position) @invariant p: vec4f, @location(2) @interpolate(linear, sample) c: f32 }\n"
		"struct T { plain: f32 }\n"
		"fn helper(a: f32) -> f32 { return a; }\n"
		"@vertex fn v(@location(7) x: vec4f) -> S { return S(x, 0.0); }\n"
		"@fragment fn f() -> @location(1) vec4f { return vec4f(); }\n";
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_io_attributes *io;
	const struct wgsl_io_attributes *items;
	uint32_t node;
	size_t index;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "io", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* Two members, one parameter and one result; in the order of the nodes. */
	check(validated->io.count == 4U, "io", "four");
	items = validated->io.items;
	if (validated->io.count == 4U) {
		for (index = 1U; index < 4U; index++)
			check(items[index - 1U].node < items[index].node, "io", "sorted");
		check(items[0].builtin == WGSL_IO_POSITION && items[0].invariant == 1U && items[0].location == WGSL_NO_LOCATION, "io", "position");
		check(items[1].location == 2U && items[1].interpolation == WGSL_INTERPOLATION_LINEAR && items[1].sampling == WGSL_SAMPLING_SAMPLE,
		      "io", "the color");
		check(items[2].location == 7U && items[2].builtin == 0U && items[2].interpolation == 0U, "io", "the input");
		check(items[3].location == 1U && items[3].invariant == 0U, "io", "the result");
		for (index = 0; index < 4U; index++) {
			io = wgsl_io_attributes_of(validated, items[index].node);
			check(io == &items[index], "io", "found by its node");
		}
	}

	/* A node without any has none. */
	for (node = 1U; node < module->node_count; node++) {
		if (module->nodes[node].kind == WGSL_NODE_PARAMETER && module->nodes[node].attributes == 0U)
			check(wgsl_io_attributes_of(validated, node) == NULL, "io", "a plain parameter");
	}
	validate_close(module, checked, validated);
}

/* The resources are listed by group and binding, the numbered overrides by number. */
static void
check_lists(void)
{
	static const char source[] =
		"@group(1) @binding(0) var<uniform> a: vec4f;\n"
		"@group(0) @binding(2) var<storage> b: array<f32>;\n"
		"@group(0) @binding(1) var t: texture_2d<f32>;\n"
		"@group(0) @binding(0) var s: sampler;\n"
		"var<private> p: i32; var<workgroup> w: i32;\n"
		"@id(7) override x: f32; @id(3) override y: f32; override z: f32; @id(65535) override q: f32; @id(0) override r: f32;\n";
	static const uint32_t groups[] = { 0U, 0U, 0U, 1U };
	static const uint32_t bindings[] = { 0U, 1U, 2U, 0U };
	static const char *const variables[] = { "s", "t", "b", "a" };
	static const uint32_t ids[] = { 0U, 3U, 7U, 65535U };
	static const char *const overrides[] = { "r", "y", "x", "q" };
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_resource *resources;
	const struct wgsl_override *numbered;
	const char *text;
	size_t length;
	size_t index;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "lists", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* The four resources; the private and workgroup variables are none. */
	check(validated->resources.count == 4U, "lists", "four resources");
	resources = validated->resources.items;
	if (validated->resources.count == 4U) {
		for (index = 0; index < 4U; index++) {
			text = wgsl_module_text(module, module->nodes[resources[index].variable].token, &length);
			check(length == 1U && text[0] == variables[index][0], "resource", variables[index]);
			check(resources[index].group == groups[index] && resources[index].binding == bindings[index], "resource", "the place");
		}
	}

	/* The four overrides with a number; z has none. */
	check(validated->overrides.count == 4U, "lists", "four overrides");
	numbered = validated->overrides.items;
	if (validated->overrides.count == 4U) {
		for (index = 0; index < 4U; index++) {
			text = wgsl_module_text(module, module->nodes[numbered[index].node].token, &length);
			check(length == 1U && text[0] == overrides[index][0], "override", overrides[index]);
			check(numbered[index].id == ids[index], "override", "the number");
		}
	}
	validate_close(module, checked, validated);
}

/* Sources that make many things to sort and compare, in time. */
static void
check_large_attributes(void)
{
	static char bytes[VALIDATE_LARGE_SIZE];
	char line[64];
	size_t length;
	int structure;
	int member;
	int index;

	/* Thirty thousand numbered overrides. */
	length = 0;
	for (index = 0; index < 30000; index++) {
		snprintf(line, sizeof(line), "@id(%d)override a%d:i32;", index, index);
		add(bytes, &length, line);
	}
	validate_large("thirty thousand ids", bytes, length);

	/* Twenty thousand unknown rules on one block. */
	length = 0;
	add(bytes, &length, "fn f() { ");
	for (index = 0; index < 20000; index++) {
		snprintf(line, sizeof(line), "@diagnostic(off,r%d)", index);
		add(bytes, &length, line);
	}
	add(bytes, &length, " { } }");
	validate_large("twenty thousand rules", bytes, length);

	/* Forty structures of the most members, each with its own location. */
	length = 0;
	for (structure = 0; structure < 40; structure++) {
		snprintf(line, sizeof(line), "struct S%d{", structure);
		add(bytes, &length, line);
		for (member = 0; member < 1023; member++) {
			snprintf(line, sizeof(line), "@location(%d)m%d:f32,", 1022 - member, member);
			add(bytes, &length, line);
		}
		add(bytes, &length, "}");
	}
	validate_large("forty large structures", bytes, length);

	/* Every kind of list, with each allocation failed in turn. */
	validate_allocations("attributes",
		"diagnostic(off, derivative_uniformity); diagnostic(warning, foo);\n"
		"@group(1) @binding(0) var<uniform> a: vec4f; @group(0) @binding(0) var s: sampler;\n"
		"@id(3) override x: f32; @id(1) override y: f32;\n"
		"struct S { @location(1) a: f32, @location(0) b: f32 }\n"
		"@diagnostic(off, bar) @fragment fn f(@location(0) p: f32) -> @location(0) vec4f { @diagnostic(info, baz) { } return vec4f(); }\n");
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
	if (*length + added >= VALIDATE_LARGE_SIZE) {
		check(0, "large", "the source does not fit");
		return;
	}
	memcpy(bytes + *length, text, added);
	*length += added;
}

/* The input and output of the first node of a kind that has some, or NULL. */
static const struct wgsl_io_attributes *
first_io(
	const struct wgsl_validated *validated,
	uint32_t kind)
{
	const struct wgsl_module *module;
	const struct wgsl_io_attributes *io;
	uint32_t node;

	module = validated->checked->module;
	for (node = 1U; node < module->node_count; node++) {
		if (module->nodes[node].kind != kind)
			continue;
		io = wgsl_io_attributes_of(validated, node);
		if (io != NULL)
			return io;
	}

	/* No node of the kind has any. */
	return NULL;
}
