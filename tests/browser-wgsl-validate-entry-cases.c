/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of what the entry points of a WGSL module take and give (13.2,
 * 13.3.1): every built-in value at every stage and direction, the examples of
 * the language, the refusals, the listed inputs and outputs, the resources at
 * one group and binding, large sources and failed allocations.
 *
 * Every place, text and list is worked out by hand from the language's rules.
 */

#include "browser-wgsl-validate-host-test.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals the checks expect. */
#define NO_IO			"an input or output of an entry point needs a location or a built-in value"
#define BUILTIN_PLACE		"this built-in value cannot be used here"
#define BUILTIN_TYPE		"this built-in value has another type"
#define BUILTIN_USED		"the built-in value is already used"
#define LOCATION_USED		"the location is already used"
#define COMPUTE_LOCATION	"a compute shader has no inputs with a location"
#define COMPUTE_RESULT		"a compute shader returns nothing"
#define NO_POSITION		"a vertex shader must return the position"
#define NOT_FLAT		"an integer passed between shaders must have flat interpolation"
#define LOCATION_TYPE		"a value with a location must be a number or a vector of numbers"
#define SHARED_BINDING		"two resources of a shader have the same group and binding"

/* The end of a vertex shader that gives the position. */
#define VERTEX_END		" -> @builtin(position) vec4f { return vec4f(); }"

/* The stages and directions of the table, a bit each. */
#define VERTEX_IN		0x01U
#define VERTEX_OUT		0x02U
#define FRAGMENT_IN		0x04U
#define FRAGMENT_OUT		0x08U
#define COMPUTE_IN		0x10U

/* One built-in value: its name, where it may be, its type and a type that is not its own. */
struct builtin_row {
	const char *name;
	uint32_t places;
	const char *type;
	const char *wrong;
};

/* One refused source in three parts and the text. */
struct entry_refusal {
	const char *before;
	const char *at;
	const char *after;
	const char *text;
};

/* One value an entry point is expected to take or give. */
struct expected_io {
	uint32_t entry;		/* the place of the entry point in the source */
	int outputs;
	uint32_t kind;		/* the node */
	uint32_t parameter;
	uint32_t member;
	uint32_t location;
	uint8_t builtin;
	uint8_t interpolation;
	uint8_t sampling;
	uint8_t invariant;
	uint32_t component;	/* the type: a scalar, or a vector of count of it */
	uint32_t count;
};

/* The table of the built-in values (13.3.1.1), without those of extensions. */
static const struct builtin_row builtin_rows[] = {
	{ "vertex_index", VERTEX_IN, "u32", "i32" },
	{ "instance_index", VERTEX_IN, "u32", "i32" },
	{ "position", VERTEX_OUT | FRAGMENT_IN, "vec4f", "vec3f" },
	{ "front_facing", FRAGMENT_IN, "bool", "u32" },
	{ "frag_depth", FRAGMENT_OUT, "f32", "i32" },
	{ "sample_index", FRAGMENT_IN, "u32", "vec2u" },
	{ "sample_mask", FRAGMENT_IN | FRAGMENT_OUT, "u32", "f32" },
	{ "local_invocation_id", COMPUTE_IN, "vec3u", "vec3i" },
	{ "local_invocation_index", COMPUTE_IN, "u32", "vec3u" },
	{ "global_invocation_id", COMPUTE_IN, "vec3u", "vec4u" },
	{ "workgroup_id", COMPUTE_IN, "vec3u", "u32" },
	{ "num_workgroups", COMPUTE_IN, "vec3u", "vec3f" }
};

/* The refusals, the middle part the place of each. */
static const struct entry_refusal refusals[] = {
	{ "@fragment fn f(", "a: f32", ") { }", NO_IO },
	{ "@fragment fn f() -> ", "f32", " { return 0.0; }", NO_IO },
	{ "struct S { ", "a: f32", " } @fragment fn f(s: S) { }", NO_IO },
	{ "struct S { @location(0) a: f32, ", "b: f32", " } @fragment fn f() -> S { return S(); }", NO_IO },
	{ "@fragment fn f(", "t: texture_2d<f32>", ") { }", NO_IO },
	{ "struct B { @location(0) x: f32 } struct C { ", "b: B", " } @fragment fn f(c: C) { }", NO_IO },
	{ "@vertex fn f(", "@builtin(position)", " p: vec4f)" VERTEX_END, BUILTIN_PLACE },
	{ "@fragment fn f() -> ", "@builtin(front_facing)", " bool { return true; }", BUILTIN_PLACE },
	{ "@vertex fn f(", "@builtin(vertex_index) a: i32", ")" VERTEX_END, BUILTIN_TYPE },
	{ "struct S { a: f32 } @fragment fn f(", "@builtin(front_facing) s: S", ") { }", BUILTIN_TYPE },
	{ "struct S { a: f32 } @fragment fn f() -> ", "@builtin(frag_depth) S", " { return S(); }", BUILTIN_TYPE },
	{ "@fragment fn f(@builtin(front_facing) a: bool, ", "@builtin(front_facing)", " b: bool) { }", BUILTIN_USED },
	{ "struct S { @builtin(sample_index) a: u32, ", "@builtin(sample_index)", " b: u32 } @fragment fn f(s: S) { }", BUILTIN_USED },
	{ "struct S { @builtin(front_facing) a: bool } @fragment fn f(s: S, ", "@builtin(front_facing)", " b: bool) { }", BUILTIN_USED },
	{ "struct S { @builtin(frag_depth) a: f32, ", "@builtin(frag_depth)", " b: f32 } @fragment fn f() -> S { return S(); }", BUILTIN_USED },
	{ "@fragment fn f(@location(0) a: f32, ", "@location(0)", " b: f32) { }", LOCATION_USED },
	{ "struct S { @location(0) a: f32 } @fragment fn f(s: S, ", "@location(0)", " b: f32) { }", LOCATION_USED },
	{ "struct S { @location(0) a: f32 } struct T { ", "@location(0)", " a: f32 } @fragment fn f(s: S, t: T) { }", LOCATION_USED },
	{ "struct S { ", "@location(1)", " a: f32 } @fragment fn f(s: S, t: S) { }", LOCATION_USED },
	{ "@fragment fn f(@location(1) a: f32, @location(0) b: f32, ", "@location(1)", " c: f32, @location(0) d: f32) { }", LOCATION_USED },
	{ "@vertex fn f(@location(3) a: f32, ", "@location(3)", " b: f32)" VERTEX_END, LOCATION_USED },
	{ "@compute @workgroup_size(1) fn f(", "@location(0)", " a: f32) { }", COMPUTE_LOCATION },
	{ "struct S { ", "@location(0)", " a: f32 } @compute @workgroup_size(1) fn f(s: S) { }", COMPUTE_LOCATION },
	{ "@compute @workgroup_size(1) fn f() -> ", "@location(0) f32", " { return 0.0; }", COMPUTE_RESULT },
	{ "@compute @workgroup_size(1) fn f() -> ", "f32", " { return 0.0; }", COMPUTE_RESULT },
	{ "@vertex fn ", "f", "() { }", NO_POSITION },
	{ "@vertex fn ", "f", "() -> @location(0) f32 { return 0.0; }", NO_POSITION },
	{ "struct S { @location(0) a: f32 } @vertex fn ", "f", "() -> S { return S(); }", NO_POSITION },
	{ "@fragment fn f(", "@location(0) a: u32", ") { }", NOT_FLAT },
	{ "@fragment fn f(", "@location(0) a: vec3i", ") { }", NOT_FLAT },
	{ "@fragment fn f(", "@location(0) @interpolate(perspective) a: u32", ") { }", NOT_FLAT },
	{ "struct S { ", "@location(0) a: u32", " } @fragment fn f(s: S) { }", NOT_FLAT },
	{ "struct S { @builtin(position) p: vec4f, ", "@location(0) a: vec2i", " } @vertex fn f() -> S { return S(); }", NOT_FLAT },

	/* The invalid examples of the language (13.3.1). */
	{ "struct A { @location(0) x: f32, @location(", "0", ") y: f32 }", LOCATION_USED },
	{ "struct D { x: vec4<f32> } @fragment fn fragShader1(", "@location(0)", " in1: D) { }", LOCATION_TYPE },
	{ "@fragment fn fragShader2(@location(0) in1: f32, ", "@location(0)", " in2: f32) { }", LOCATION_USED },
	{ "struct D { x: vec4<f32> } @fragment fn fragShader3(@location(0) in1: vec4<f32>) -> ", "@location(0)",
	  " D { return D(); }", LOCATION_TYPE }
};

/* Sources that are accepted with no notice. */
static const char *const accepted[] = {
	"@fragment fn f() { }",
	"@compute @workgroup_size(1) fn f() { }",
	"@fragment fn f(@builtin(position) p: vec4f) { }",
	"@fragment fn f(@builtin(sample_mask) m: u32) -> @builtin(sample_mask) u32 { return m; }",
	"@fragment fn f() -> @location(0) u32 { return 0u; }",
	"@vertex fn f(@location(0) a: vec2u)" VERTEX_END,
	"struct S { @location(0) a: f32 } @fragment fn f(s: S, @location(1) b: f32) { }",
	"@fragment fn f(@location(0) a: f32) -> @location(0) f32 { return a; }",
	"@fragment fn f(@location(0) @interpolate(flat) a: u32) { }",
	"struct S { @builtin(position) p: vec4f, @location(0) @interpolate(flat, either) a: i32 } @vertex fn f() -> S { return S(); }",
	"struct S { a: f32 } fn g(s: S) { } @fragment fn f() { g(S()); }",

	/* The examples of the language (13.2, 13.3.1), without what needs an extension. */
	"@vertex\n"
	"fn vert_main() -> @builtin(position) vec4<f32> {\n"
	"  return vec4<f32>(0.0, 0.0, 0.0, 1.0);\n"
	"}\n"
	"@fragment\n"
	"fn frag_main(@builtin(position) coord_in: vec4<f32>) -> @location(0) vec4<f32> {\n"
	"  return vec4<f32>(coord_in.x, coord_in.y, 0.0, 1.0);\n"
	"}\n"
	"@compute @workgroup_size(1)\n"
	"fn comp_main() { }\n",
	"@compute @workgroup_size(8,4,1) fn sorter() { } @compute @workgroup_size(8u) fn reverser() { }\n"
	"@id(42) override block_width = 12u; @compute @workgroup_size(block_width) fn shuffler() { }\n",
	"struct VertexOutput { @builtin(position) my_pos: vec4<f32>, }\n"
	"@vertex fn vs_main(@builtin(vertex_index) my_index: u32, @builtin(instance_index) my_inst_index: u32,) -> VertexOutput\n"
	"{ return VertexOutput(); }\n"
	"struct FragmentOutput { @builtin(frag_depth) depth: f32, @builtin(sample_mask) mask_out: u32 }\n"
	"@fragment fn fs_main(@builtin(front_facing) is_front: bool, @builtin(position) coord: vec4<f32>,\n"
	"  @builtin(sample_index) my_sample_index: u32, @builtin(sample_mask) mask_in: u32,) -> FragmentOutput\n"
	"{ return FragmentOutput(); }\n"
	"@compute @workgroup_size(64) fn cs_main(@builtin(local_invocation_id) local_id: vec3<u32>,\n"
	"  @builtin(local_invocation_index) local_index: u32, @builtin(global_invocation_id) global_id: vec3<u32>,) {}\n",
	"struct A { @location(0) x: f32, @location(1) y: f32 }\n"
	"@fragment fn fragShader(in1: A, @location(2) in2: f32) -> @location(0) vec4<f32> { return vec4<f32>(); }\n",
	"struct MyInputs { @location(0) x: vec4<f32>, @builtin(front_facing) y: bool, @location(1) @interpolate(flat) z: u32 }\n"
	"struct MyOutputs { @builtin(frag_depth) x: f32, @location(0) y: vec4<f32> }\n"
	"@fragment fn fragShader(in1: MyInputs) -> MyOutputs { return MyOutputs(); }\n"
};

/* A module whose entry points give a list of each shape. */
static const char listed_source[] =
	"struct In { @builtin(position) p: vec4f, @location(1) a: f32, @location(2) @interpolate(flat) n: u32,\n"
	"  @location(3) @interpolate(linear) l: vec2f, @location(4) @interpolate(flat, either) e: f32 }\n"
	"struct Out { @builtin(position) @invariant p: vec4f, @location(0) c: vec4f,\n"
	"  @location(5) @interpolate(perspective, centroid) d: f32 }\n"
	"@vertex fn v(@builtin(vertex_index) i: u32, @location(0) @interpolate(linear, sample) x: vec4f) -> Out\n"
	"{ return Out(x, x, 0.0); }\n"
	"@fragment fn f(@location(0) c: vec4f, s: In) -> @location(0) vec4f { return c; }\n"
	"@compute @workgroup_size(1) fn k(@builtin(local_invocation_index) i: u32) { }\n";

/* What the entry points of listed_source take and give, in order. */
static const struct expected_io listed[] = {
	{ 0U, 0, WGSL_NODE_PARAMETER, 0U, WGSL_NO_MEMBER, WGSL_NO_LOCATION, WGSL_IO_VERTEX_INDEX,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 0U, WGSL_TYPE_U32, 1U },
	{ 0U, 0, WGSL_NODE_PARAMETER, 1U, WGSL_NO_MEMBER, 0U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 0U, WGSL_TYPE_F32, 4U },
	{ 0U, 1, WGSL_NODE_MEMBER, 0U, 0U, WGSL_NO_LOCATION, WGSL_IO_POSITION,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 1U, WGSL_TYPE_F32, 4U },
	{ 0U, 1, WGSL_NODE_MEMBER, 0U, 1U, 0U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_PERSPECTIVE, WGSL_SAMPLING_CENTER, 0U, WGSL_TYPE_F32, 4U },
	{ 0U, 1, WGSL_NODE_MEMBER, 0U, 2U, 5U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_PERSPECTIVE, WGSL_SAMPLING_CENTROID, 0U, WGSL_TYPE_F32, 1U },
	{ 1U, 0, WGSL_NODE_PARAMETER, 0U, WGSL_NO_MEMBER, 0U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_PERSPECTIVE, WGSL_SAMPLING_CENTER, 0U, WGSL_TYPE_F32, 4U },
	{ 1U, 0, WGSL_NODE_MEMBER, 1U, 0U, WGSL_NO_LOCATION, WGSL_IO_POSITION,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 0U, WGSL_TYPE_F32, 4U },
	{ 1U, 0, WGSL_NODE_MEMBER, 1U, 1U, 1U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_PERSPECTIVE, WGSL_SAMPLING_CENTER, 0U, WGSL_TYPE_F32, 1U },
	{ 1U, 0, WGSL_NODE_MEMBER, 1U, 2U, 2U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_FLAT, WGSL_SAMPLING_FIRST, 0U, WGSL_TYPE_U32, 1U },
	{ 1U, 0, WGSL_NODE_MEMBER, 1U, 3U, 3U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_LINEAR, WGSL_SAMPLING_CENTER, 0U, WGSL_TYPE_F32, 2U },
	{ 1U, 0, WGSL_NODE_MEMBER, 1U, 4U, 4U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_FLAT, WGSL_SAMPLING_EITHER, 0U, WGSL_TYPE_F32, 1U },
	{ 1U, 1, WGSL_NODE_RESULT, 0U, WGSL_NO_MEMBER, 0U, WGSL_IO_NONE,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 0U, WGSL_TYPE_F32, 4U },
	{ 2U, 0, WGSL_NODE_PARAMETER, 0U, WGSL_NO_MEMBER, WGSL_NO_LOCATION, WGSL_IO_LOCAL_INVOCATION_INDEX,
	  WGSL_INTERPOLATION_NONE, WGSL_SAMPLING_NONE, 0U, WGSL_TYPE_U32, 1U }
};

static void check_builtin_table(void);
static void check_builtin_row(const struct builtin_row *row, uint32_t stage, int outputs, int *accepted_count);
static void check_refusals(void);
static void check_listed(void);
static void check_listed_value(const struct wgsl_module *module, const struct wgsl_validated *validated,
			       const struct wgsl_io *value, const struct expected_io *wanted);
static void check_entry_bindings(void);
static void check_large_entries(void);
static void large_members(char *bytes, size_t *length, const char *name, int first, int members);
static void add_text(char *bytes, size_t *length, const char *text);

/* Every case of the entry points' inputs and outputs. */
void
validate_entry_cases(void)
{
	check_builtin_table();
	check_refusals();
	check_listed();
	check_entry_bindings();
	check_large_entries();
}

/* Every built-in value at every stage and direction, directly and inside a structure. */
static void
check_builtin_table(void)
{
	size_t index;
	uint32_t stage;
	int outputs;
	int count;

	/* Twelve values, three stages, two directions. */
	count = 0;
	for (index = 0; index < sizeof(builtin_rows) / sizeof(builtin_rows[0]); index++) {
		for (stage = 0; stage < (uint32_t)WGSL_SHADER_COUNT; stage++) {
			for (outputs = 0; outputs < 2; outputs++)
				check_builtin_row(&builtin_rows[index], stage, outputs, &count);
		}
	}
	check(sizeof(builtin_rows) / sizeof(builtin_rows[0]) == 12U, "builtin table", "twelve");
	check(count == 14, "builtin table", "fourteen of the seventy-two are accepted");
	printf("builtin table: %d accepted\n", count);
}

/* One value at one stage and direction: accepted with its type and refused with another, or refused at its place. */
static void
check_builtin_row(
	const struct builtin_row *row,
	uint32_t stage,
	int outputs,
	int *accepted_count)
{
	static const char *const stages[] = { "@vertex", "@fragment", "@compute @workgroup_size(1)" };
	static char source[VALIDATE_SOURCE_SIZE];
	static char attribute[VALIDATE_SOURCE_SIZE];
	static char before[VALIDATE_SOURCE_SIZE];
	static char after[VALIDATE_SOURCE_SIZE];
	static char at[VALIDATE_SOURCE_SIZE];
	const char *end;
	uint32_t place;
	int form;
	int allowed;

	/* The bit of this stage and direction; compute has no outputs, so it has no bit for them. */
	place = 1U << (stage * 2U + (uint32_t)outputs);
	allowed = 0;
	if ((row->places & place) != 0U)
		allowed = 1;
	if (allowed != 0)
		(*accepted_count)++;
	snprintf(attribute, sizeof(attribute), "@builtin(%s)", row->name);

	/* A vertex shader's inputs are tried beside the position it must give. */
	end = " {}";
	if (stage == WGSL_SHADER_VERTEX)
		end = VERTEX_END;

	/* Form 0 writes it on the parameter or result, form 1 on a member. */
	for (form = 0; form < 2; form++) {
		if (outputs == 0 && form == 0) {
			snprintf(before, sizeof(before), "%s fn f(", stages[stage]);
			snprintf(after, sizeof(after), " a: %s)%s", row->type, end);
		} else if (outputs == 0) {
			snprintf(before, sizeof(before), "struct S { ");
			snprintf(after, sizeof(after), " a: %s } %s fn f(s: S)%s", row->type, stages[stage], end);
		} else if (form == 0) {
			snprintf(before, sizeof(before), "%s fn f() -> ", stages[stage]);
			snprintf(after, sizeof(after), " %s { return %s(); }", row->type, row->type);
		} else {
			snprintf(before, sizeof(before), "struct S { ");
			snprintf(after, sizeof(after), " a: %s } %s fn f() -> S { return S(); }", row->type, stages[stage]);
		}

		/* A compute shader returns nothing, which is told at its result. */
		if (stage == WGSL_SHADER_COMPUTE && outputs != 0) {
			if (form == 0) {
				snprintf(before, sizeof(before), "%s fn f() -> ", stages[stage]);
				snprintf(at, sizeof(at), "%s %s", attribute, row->type);
				snprintf(after, sizeof(after), " { return %s(); }", row->type);
			} else {
				snprintf(before, sizeof(before), "struct S { %s a: %s } %s fn f() -> ", attribute, row->type, stages[stage]);
				snprintf(at, sizeof(at), "S");
				snprintf(after, sizeof(after), " { return S(); }");
			}
			validate_bad("compute result", before, at, after, COMPUTE_RESULT);
			continue;
		}

		/* What the table does not give is refused at the attribute. */
		if (allowed == 0) {
			validate_bad("builtin place", before, attribute, after, BUILTIN_PLACE);
			continue;
		}
		snprintf(source, sizeof(source), "%s%s%s", before, attribute, after);
		validate_good("builtin accepted", source);

		/* Another type is refused at the parameter, result or member. */
		if (outputs == 0 && form == 0) {
			snprintf(before, sizeof(before), "%s fn f(", stages[stage]);
			snprintf(at, sizeof(at), "%s a: %s", attribute, row->wrong);
			snprintf(after, sizeof(after), ")%s", end);
		} else if (outputs == 0) {
			snprintf(before, sizeof(before), "struct S { ");
			snprintf(at, sizeof(at), "%s a: %s", attribute, row->wrong);
			snprintf(after, sizeof(after), " } %s fn f(s: S)%s", stages[stage], end);
		} else if (form == 0) {
			snprintf(before, sizeof(before), "%s fn f() -> ", stages[stage]);
			snprintf(at, sizeof(at), "%s %s", attribute, row->wrong);
			snprintf(after, sizeof(after), " { return %s(); }", row->wrong);
		} else {
			snprintf(before, sizeof(before), "struct S { ");
			snprintf(at, sizeof(at), "%s a: %s", attribute, row->wrong);
			snprintf(after, sizeof(after), " } %s fn f() -> S { return S(); }", stages[stage]);
		}
		validate_bad("builtin type", before, at, after, BUILTIN_TYPE);
	}
}

/* The refusals and the sources that are accepted. */
static void
check_refusals(void)
{
	size_t index;

	/* Each is refused at its middle part. */
	for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++)
		validate_bad(refusals[index].text, refusals[index].before, refusals[index].at, refusals[index].after, refusals[index].text);

	/* None is noted. */
	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++)
		validate_good("accepted", accepted[index]);
}

/* The listed inputs and outputs of each entry point, with the defaults of the interpolation. */
static void
check_listed(void)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct wgsl_io *value;
	struct wb_vector io;
	size_t next;
	size_t before;
	size_t index;
	size_t wanted;
	uint32_t at;
	int outputs;
	int status;

	status = validate_open(listed_source, &module, &checked, &validated);
	check(status == 0, "listed", listed_source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}
	check(validated->entries.count == 3U, "listed", "three entry points");

	/* The lists of every entry point are added to one vector. */
	wb_vector_init(&io, sizeof(struct wgsl_io));
	next = 0;
	for (at = 0; at < (uint32_t)validated->entries.count; at++) {
		entry = wb_vector_at(&validated->entries, at);
		for (outputs = 0; outputs < 2; outputs++) {
			before = io.count;
			status = wgsl_entry_io(validated, entry, outputs, &io);
			check(status == 0, "listed", "listing");

			/* How many of the table are of this list. */
			wanted = 0;
			for (index = 0; index < sizeof(listed) / sizeof(listed[0]); index++) {
				if (listed[index].entry == at && listed[index].outputs == outputs)
					wanted++;
			}
			check(io.count - before == wanted, "listed", "the number of values");
		}
	}

	/* Each value is as the table says. */
	check(io.count == sizeof(listed) / sizeof(listed[0]), "listed", "the values");
	for (next = 0; next < io.count && next < sizeof(listed) / sizeof(listed[0]); next++) {
		value = wb_vector_at(&io, next);
		check_listed_value(module, validated, value, &listed[next]);
	}
	wb_vector_release(&io);
	validate_close(module, checked, validated);
}

/* One listed value against what is wanted of it. */
static void
check_listed_value(
	const struct wgsl_module *module,
	const struct wgsl_validated *validated,
	const struct wgsl_io *value,
	const struct expected_io *wanted)
{
	const struct wgsl_type *type;

	check(module->nodes[value->node].kind == wanted->kind, "listed", "the node");
	check(value->parameter == wanted->parameter, "listed", "the parameter");
	check(value->member == wanted->member, "listed", "the member");
	check(value->location == wanted->location, "listed", "the location");
	check(value->builtin == wanted->builtin, "listed", "the built-in value");
	check(value->interpolation == wanted->interpolation, "listed", "the interpolation");
	check(value->sampling == wanted->sampling, "listed", "the sampling");
	check(value->invariant == wanted->invariant, "listed", "invariant");

	/* A scalar's number is its kind; a vector is told by its parts. */
	if (wanted->count == 1U) {
		check(value->type == wanted->component, "listed", "the type");
		return;
	}
	type = wgsl_type_at(&validated->checked->types, value->type);
	check(type->kind == WGSL_TYPE_VECTOR && type->element == wanted->component && type->count == wanted->count,
	      "listed", "the vector type");
}

/* Two resources at one place are refused only when one entry point uses both, after its inputs and outputs. */
static void
check_entry_bindings(void)
{
	validate_bad("one shader with both",
		     "@group(0) @binding(0) var<uniform> a: vec4f; @group(0) @binding(0) var<uniform> ", "b",
		     ": vec4f; @fragment fn f(@location(0) p: vec4f) -> @location(0) vec4f { return a + b + p; }", SHARED_BINDING);
	validate_good("each shader with one",
		      "@group(0) @binding(0) var<uniform> a: vec4f; @group(0) @binding(0) var<uniform> b: vec4f;\n"
		      "@vertex fn v() -> @builtin(position) vec4f { return a; }\n"
		      "@fragment fn f() -> @location(0) vec4f { return b; }\n");
}

/* Many entry points that share one large structure, and many with two, in time. */
static void
check_large_entries(void)
{
	static char bytes[VALIDATE_LARGE_SIZE];
	char line[80];
	size_t length;
	int index;

	/* Twenty thousand entry points take a structure of the most members. */
	length = 0;
	large_members(bytes, &length, "S", 0, 1023);
	for (index = 0; index < 20000; index++) {
		snprintf(line, sizeof(line), "@fragment fn e%d(s:S){}", index);
		add_text(bytes, &length, line);
	}
	validate_large("twenty thousand entry points", bytes, length);

	/* Entry points with two large structures, whose locations are compared. */
	length = 0;
	large_members(bytes, &length, "S", 0, 1023);
	large_members(bytes, &length, "T", 1023, 1023);
	for (index = 0; index < 25000; index++) {
		snprintf(line, sizeof(line), "@fragment fn e%d(s:S,t:T){}", index);
		add_text(bytes, &length, line);
	}
	validate_large("entry points of two structures", bytes, length);

	/* Every kind of list, with each allocation failed in turn. */
	validate_allocations("entry points", listed_source);
}

/* A structure of members with the locations from first upward, written from the highest. */
static void
large_members(
	char *bytes,
	size_t *length,
	const char *name,
	int first,
	int members)
{
	char line[64];
	int member;

	snprintf(line, sizeof(line), "struct %s{", name);
	add_text(bytes, length, line);
	for (member = 0; member < members; member++) {
		snprintf(line, sizeof(line), "@location(%d)m%d:f32,", first + members - 1 - member, member);
		add_text(bytes, length, line);
	}
	add_text(bytes, length, "}");
}

/* Adds text to a large source, when it fits. */
static void
add_text(
	char *bytes,
	size_t *length,
	const char *text)
{
	size_t added;

	added = strlen(text);
	if (*length + added >= VALIDATE_LARGE_SIZE)
		return;
	memcpy(bytes + *length, text, added + 1U);
	*length += added;
}
