/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the uniformity analysis of a WGSL module (15.2 of the language)
 * for the statements that part the flow: the examples of the language, every
 * parting statement with a barrier inside it or after it, what the variables
 * hold where the ways meet, the diagnostic attributes, ordinary shaders, large
 * sources and failed allocations.
 *
 * Every expected answer is worked out by hand from the language's rules.
 */

#include "browser-wgsl-validate-host-test.h"

#include <stdio.h>
#include <string.h>

/* The most bytes of the large sources built here. */
#define FLOW_SOURCE_SIZE	(1024U * 1024U + 4096U)

/* The texts of the refusals the checks expect. */
#define DERIVATIVE	"this function must be called where every invocation goes the same way (derivative_uniformity)"
#define BARRIER		"this function must be called where every invocation goes the same way"

/*
 * A body of a compute entry point with a workgroupBarrier at '%', whose '#' is
 * a condition and '$' a value switched on: whether it is refused when the
 * condition or the value differs between invocations.  It is accepted when
 * they are uniform.
 */
struct flow_shape {
	const char *body;
	int refused;
};

/* Fragment statements, then a bool they leave, and whether it is the same in every invocation. */
struct flow_join {
	const char *statements;
	const char *x;
	int uniform;
};

/* A source in three parts: refused at the middle one with a text, or accepted when the text is NULL. */
struct flow_case {
	const char *label;
	const char *before;
	const char *at;
	const char *after;
	const char *text;
};

static const struct flow_shape shapes[] = {
	/* An if: the barrier inside, ending each way. */
	{ "if # { %; }", 1 },
	{ "if # { %; return; }", 1 },
	{ "loop { if # { %; break; } break; }", 1 },
	{ "loop { if u > 1u { break; } if # { %; continue; } }", 1 },

	/* The barrier after it. */
	{ "if # { } %;", 0 },
	{ "if # { return; } %;", 1 },
	{ "loop { if # { break; } %; break; }", 1 },
	{ "loop { if u > 1u { break; } if # { continue; } %; }", 1 },

	/* An if with an else. */
	{ "if # { } else { %; }", 1 },
	{ "if # { return; } else { %; }", 1 },
	{ "loop { if # { break; } else { %; } break; }", 1 },
	{ "if # { } else { } %;", 0 },
	{ "if # { } else { return; } %;", 1 },
	{ "loop { if # { } else { break; } %; break; }", 1 },
	{ "loop { if u > 1u { break; } if # { } else { continue; } %; }", 1 },

	/* An "else if", whose condition is met where the first one does not hold. */
	{ "if u > 2u { } else if # { %; }", 1 },
	{ "if u > 2u { } else if # { } %;", 0 },
	{ "if u > 2u { } else if # { return; } %;", 1 },
	{ "if # { } else if u > 2u { %; }", 1 },
	{ "if u > 2u { return; } else if # { } %;", 0 },
	{ "if # { } else if u > 2u { return; } %;", 1 },
	{ "loop { if u > 2u { } else if # { break; } %; break; }", 1 },

	/* A switch: inside, ending each way. */
	{ "switch $ { case 1u: { %; } default: { } }", 1 },
	{ "switch $ { case 1u: { %; break; } default: { } }", 1 },
	{ "switch $ { case 1u: { %; return; } default: { } }", 1 },
	{ "loop { if u > 1u { break; } switch $ { case 1u: { %; continue; } default: { } } }", 1 },

	/* After a switch. */
	{ "switch $ { case 1u: { } default: { } } %;", 0 },
	{ "switch $ { case 1u: { break; } default: { } } %;", 0 },
	{ "switch $ { case 1u: { return; } default: { } } %;", 1 },
	{ "loop { if u > 1u { break; } switch $ { case 1u: { continue; } default: { } } %; }", 1 },

	/* A loop: the barrier inside, and after it. */
	{ "loop { if # { break; } %; }", 1 },
	{ "loop { if # { break; } %; break; }", 1 },
	{ "loop { if # { break; } %; continue; }", 1 },
	{ "loop { if # { break; } %; return; }", 1 },
	{ "loop { if # { break; } } %;", 0 },
	{ "loop { if # { break; } break; } %;", 0 },
	{ "loop { if # { break; } continue; } %;", 0 },
	{ "loop { if # { break; } return; } %;", 1 },

	/* A for. */
	{ "for (; #; ) { %; }", 1 },
	{ "for (; #; ) { %; break; }", 1 },
	{ "for (; #; ) { %; continue; }", 1 },
	{ "for (; #; ) { %; return; }", 1 },
	{ "for (; #; ) { } %;", 0 },
	{ "for (; #; ) { break; } %;", 0 },
	{ "for (; #; ) { continue; } %;", 0 },
	{ "for (; #; ) { return; } %;", 1 },

	/* A while. */
	{ "while # { %; }", 1 },
	{ "while # { %; break; }", 1 },
	{ "while # { %; continue; }", 1 },
	{ "while # { %; return; }", 1 },
	{ "while # { } %;", 0 },
	{ "while # { break; } %;", 0 },
	{ "while # { continue; } %;", 0 },
	{ "while # { return; } %;", 1 }
};

static const struct flow_join joins[] = {
	/* The ways of an if. */
	{ "var x = true; if u > 0 { x = g; }", "x", 0 },
	{ "var x = true; if u > 0 { x = false; }", "x", 1 },
	{ "var x = g; if u > 0 { x = true; }", "x", 0 },
	{ "var x = g; if u > 0 { x = true; } else { x = false; }", "x", 1 },
	{ "var x = true; if g { x = false; }", "x", 0 },
	{ "var x = true; if u > 0 { x = g; return; }", "x", 1 },
	{ "var x = g; if u > 0 { x = true; } else { return; }", "x", 1 },
	{ "var x = true; if u > 0 { } else if u > 1 { x = g; }", "x", 0 },
	{ "var x = g; if u > 0 { x = true; } else if u > 1 { x = true; } else { x = false; }", "x", 1 },
	{ "var x = g; if u > 0 { x = true; } else if u > 1 { x = true; }", "x", 0 },
	{ "var x = true; var y = true; if u > 0 { y = g; } else { x = g; }", "x", 0 },
	{ "var x = true; var y = true; if u > 0 { y = g; } else { x = g; }", "y", 0 },

	/* The cases of a switch. */
	{ "var x = g; switch u { case 1: { x = true; } default: { x = false; } }", "x", 1 },
	{ "var x = g; switch u { case 1: { x = true; } default: { } }", "x", 0 },
	{ "var x = true; switch u { case 1: { x = g; } default: { } }", "x", 0 },
	{ "var x = true; switch u { case 1: { x = g; return; } default: { } }", "x", 1 },
	{ "var x = g; switch u { case 1: { x = true; break; } default: { x = false; } }", "x", 1 },
	{ "var x = g; switch u { case 1: { if u > 1 { break; } x = true; } default: { x = false; } }", "x", 0 },
	{ "var x = false; switch gi { case 1: { x = true; } default: { } }", "x", 0 },
	{ "var x = true; switch u { case 1: { x = g; break; } default: { } }", "x", 0 },

	/* What the breaks of a loop leave. */
	{ "var x = g; loop { x = true; break; }", "x", 1 },
	{ "var x = true; loop { x = g; break; }", "x", 0 },
	{ "var x = true; loop { if u > 0 { break; } x = g; }", "x", 0 },
	{ "var x = g; loop { x = true; if u > 0 { break; } }", "x", 1 },
	{ "var x = g; loop { if u > 0 { break; } x = true; }", "x", 0 },

	/* A loop with a break also leaves what its continuing block or update leaves (15.2.5). */
	{ "var x = true; loop { x = true; if u > 0 { break; } continuing { x = g; } }", "x", 0 },
	{ "var x = true; loop { x = true; if u > 0 { break; } x = g; }", "x", 0 },
	{ "var x = true; loop { x = g; continuing { x = true; break if u > 0; } }", "x", 1 },
	{ "var x = true; for (; ; x = g) { x = true; if u > 0 { break; } }", "x", 0 },
	{ "var x = g; for (; gclear(&x); x = g) { }", "x", 0 },
	{ "var x = g; for (; gclear(&x); x = true) { }", "x", 1 },

	/* What a continue leaves for the next iteration. */
	{ "var x = true; loop { if u > 1 { break; } if u > 0 { x = g; continue; } x = true; }", "x", 0 },
	{ "var x = g; loop { if u > 0 { x = true; continue; } x = false; break; }", "x", 1 },
	{ "var x = true; loop { if u > 0 { break; } switch u { case 1: { x = g; continue; } default: { } } x = true; }", "x", 0 },

	/* The continuing block and break if. */
	{ "var x = true; loop { if u > 0 { break; } continuing { x = g; } }", "x", 0 },
	{ "var x = g; loop { continuing { x = true; break if u > 0; } }", "x", 1 },
	{ "var x = true; loop { continuing { x = g; break if u > 0; } }", "x", 0 },
	{ "var x = g; loop { x = true; continuing { break if u > 0; } }", "x", 1 },
	{ "var x = true; loop { if u > 0 { x = g; continue; } continuing { break if u > 1; } }", "x", 0 },
	{ "var x = g; loop { x = true; if u > 0 { continue; } continuing { break if u > 1; } }", "x", 1 },
	{ "var x = true; loop { continuing { break if g; } }", "x", 1 },

	/* Writes through a pointer let and through calls. */
	{ "var x = true; let p = &x; if u > 0 { *p = g; }", "x", 0 },
	{ "var x = g; let p = &x; if u > 0 { *p = true; } else { *p = false; }", "x", 1 },
	{ "var x = true; loop { if u > 0 { break; } taint(&x); }", "x", 0 },
	{ "var x = g; loop { clear(&x); if u > 0 { break; } }", "x", 1 },
	{ "var x = g; loop { if u > 0 { break; } clear(&x); }", "x", 0 },
	{ "var x = g; if u > 0 { clear(&x); } else { clear(&x); }", "x", 1 },
	{ "var x = true; if u > 0 { } else if gset(&x) { }", "x", 0 },
	{ "var x = g; if gclear(&x) { }", "x", 1 },
	{ "var x = g; if u > 0 { } else if gclear(&x) { }", "x", 0 },
	{ "var x = g; while gclear(&x) { break; }", "x", 1 },

	/* Loops inside loops, fors and whiles. */
	{ "var x = true; loop { loop { x = g; if u > 0 { break; } } if u > 0 { break; } }", "x", 0 },
	{ "var x = g; loop { loop { x = true; if u > 0 { break; } } if u > 0 { break; } }", "x", 1 },
	{ "var x = true; for (var i = 0; i < 4; i++) { x = g; }", "x", 0 },
	{ "var x = g; for (var i = 0; i < 4; i++) { x = true; }", "x", 0 },
	{ "var x = true; for (var i = 0; i < 4; i++) { x = true; }", "x", 1 },
	{ "var x = 0; for (var i = 0; i < 4; i++) { x += i; }", "x > 0", 1 },
	{ "var x = 0; for (var i = gi; i < 4; i++) { x += i; }", "x > 0", 0 },
	{ "var x = true; for (; u > 0; taint(&x)) { }", "x", 0 },
	{ "var x = true; while u > 0 { x = g; }", "x", 0 },
	{ "var x = g; while u > 0 { x = true; }", "x", 0 },
	{ "var x = true; while u > 0 { x = false; }", "x", 1 },
	{ "var x = g; loop { if u > 0 { return; } x = true; break; }", "x", 1 }
};

/* The examples of the language (15.2.10), and a few short shaders that turn on one rule. */
static const struct flow_case examples[] = {
	{ "example 1", "@group(0) @binding(0) var t : texture_2d<f32>; @group(0) @binding(1) var s : sampler; "
	  "@fragment fn main(@builtin(position) pos : vec4<f32>) { if (pos.x < 0.5) { _ = ", "textureSample(t, s, pos.xy)",
	  "; } }", DERIVATIVE },
	{ "example 2", "@group(0) @binding(0) var<storage, read_write> a : i32; @group(0) @binding(1) var<uniform> b : i32; "
	  "@compute @workgroup_size(16,1,1) fn main() { var x : i32; x = a; if x > 0 { ", "workgroupBarrier()",
	  "; } x = b; if x < 0 { storageBarrier(); } }", BARRIER },
	{ "example 2, the valid half", "@group(0) @binding(0) var<storage, read_write> a : i32; @group(0) @binding(1) var<uniform> b : i32; "
	  "@compute @workgroup_size(16,1,1) fn main() { var x : i32; x = a; x = b; if x < 0 { ", "storageBarrier()", "; } }", NULL },
	{ "example 3", "struct Inputs { @builtin(workgroup_id) wgid : vec3<u32>, @builtin(local_invocation_index) lid : u32 } "
	  "@compute @workgroup_size(16,1,1) fn main(inputs : Inputs) { if inputs.wgid.x == 1 { ", "workgroupBarrier()", "; } }", BARRIER },
	{ "example 3, split", "@compute @workgroup_size(16,1,1) fn main(@builtin(workgroup_id) wgid : vec3<u32>, "
	  "@builtin(local_invocation_index) lid : u32) { if wgid.x == 1 { ", "workgroupBarrier()", "; } }", NULL },
	{ "example 4", "@compute @workgroup_size(16,1,1) fn main(@builtin(local_invocation_index) lid : u32) { "
	  "for (var i = 0u; i < 10; i++) { ", "workgroupBarrier()", "; if (lid + i) > 7 { break; } } }", BARRIER },
	{ "example 5", "fn scale(in1 : f32, in2 : f32) -> f32 { let v = in1 / in2; return v; } "
	  "@group(0) @binding(0) var t : texture_2d<f32>; @group(0) @binding(1) var s : sampler; "
	  "@fragment fn main(@builtin(position) pos : vec4<f32>) { let tmp = scale(pos.x, 0.5); if tmp > 1.0 { _ = ",
	  "textureSample(t, s, pos.xy)", "; } }", DERIVATIVE },
	{ "a return that differs", "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { if lid > 0u { return; } ",
	  "workgroupBarrier()", "; }", BARRIER },
	{ "a write that differs", "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { var x = 0; "
	  "if lid > 0u { x = 1; } ", "workgroupBarrier()", "; }", NULL },
	{ "a break that differs ends with the loop",
	  "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { loop { if lid > 0u { break; } } ",
	  "workgroupBarrier()", "; }", NULL },
	{ "a barrier inside that loop", "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { loop { ",
	  "workgroupBarrier()", "; if lid > 0u { break; } } }", BARRIER },
	{ "a variable written where it differs", "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { "
	  "var x = 0; if lid > 0u { x = 1; } if x > 0 { ", "workgroupBarrier()", "; } }", BARRIER },
	{ "both ways write a uniform value", "@group(0) @binding(0) var<uniform> u: i32; "
	  "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { var x = i32(lid); "
	  "if u > 0 { x = 1; } else { x = 2; } if x > 0 { ", "workgroupBarrier()", "; } }", NULL },
	{ "one way keeps what differs", "@group(0) @binding(0) var<uniform> u: i32; "
	  "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { var x = i32(lid); "
	  "if u > 0 { x = 1; } if x > 0 { ", "workgroupBarrier()", "; } }", BARRIER },
	{ "a for over a uniform count", "@compute @workgroup_size(1) fn e() { for (var i = 0; i < 4; i++) { ", "workgroupBarrier()",
	  "; } }", NULL },
	{ "a for from what differs", "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { "
	  "for (var i = lid; i < 4u; i++) { ", "workgroupBarrier()", "; } }", BARRIER },

	/* What the loop's body declares is what its continuing block sees. */
	{ "a declaration of the body in continuing", "var<private> g: bool; @group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { loop { var y = g; continuing { _ = y && ", "dpdx(1.0)", " > 0.0; break if u > 0; } } }", DERIVATIVE },
	{ "a uniform declaration of the body in continuing", "@group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { loop { var y = true; continuing { _ = y && ", "dpdx(1.0)", " > 0.0; break if u > 0; } } }", NULL },
	{ "a declaration before a continue", "var<private> g: bool; @group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { loop { var y = g; if u > 0 { continue; } continuing { _ = y && ", "dpdx(1.0)",
	  " > 0.0; break if u > 0; } } }", DERIVATIVE },
	{ "a declaration of the body written where it differs", "var<private> g: bool; @group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { loop { var y = true; if g { y = false; } continuing { _ = y && ", "dpdx(1.0)",
	  " > 0.0; break if u > 0; } } }", DERIVATIVE },
	{ "a condition of the next iteration", "var<private> gi: i32; @group(0) @binding(0) var<uniform> u: i32; "
	  "@compute @workgroup_size(1) fn e() { var x = 0; loop { if x > 0 { ", "workgroupBarrier()",
	  "; } x = gi; if u > 0 { break; } } }", BARRIER },
	{ "a use of the next iteration", "var<private> g: bool; @group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { var x = true; loop { _ = x && ", "dpdx(1.0)", " > 0.0; x = g; if u > 0 { break; } } }", DERIVATIVE },
	{ "a uniform use of the next iteration", "@group(0) @binding(0) var<uniform> u: i32; "
	  "@fragment fn e() { var x = true; loop { _ = x && ", "dpdx(1.0)", " > 0.0; x = false; if u > 0 { break; } } }", NULL },
	{ "a break if that differs", "var<private> g: bool; @fragment fn e() { loop { _ = ", "dpdx(1.0)",
	  "; continuing { break if g; } } }", DERIVATIVE },
	{ "discard keeps the flow", "@group(0) @binding(0) var t : texture_2d<f32>; @group(0) @binding(1) var s : sampler; "
	  "@fragment fn e(@location(0) a: f32) -> @location(0) vec4f { if a < 0.5 { discard; } return ",
	  "textureSample(t, s, vec2f(a))", "; }", NULL }
};

static void check_shapes(void);
static void check_shape(const struct flow_shape *shape, const char *condition, const char *value, int refused);
static void check_joins(void);
static void check_examples(void);
static void check_severities(void);
static void check_severity_place(const char *label, const char *before, const char *at, const char *after);
static void check_severity_inner(void);
static void check_ordinary(void);
static void check_flow_large(void);
static void check_flow_large_source(const char *label, const char *source, int accepted);
static void check_flow_allocations(void);
static void add(char *bytes, size_t *length, const char *text);

/* Every case of the parting statements. */
void
validate_uniform_flow_cases(void)
{
	check_shapes();
	check_joins();
	check_examples();
	check_severities();
	check_severity_inner();
	check_ordinary();
	check_flow_large();
	check_flow_allocations();
}

/* Each shape with a uniform condition, which is accepted, and with one that differs. */
static void
check_shapes(void)
{
	size_t index;

	for (index = 0; index < sizeof(shapes) / sizeof(shapes[0]); index++) {
		check_shape(&shapes[index], "u > 0u", "u", 0);
		check_shape(&shapes[index], "lid > 0u", "lid", shapes[index].refused);
	}
}

/* Writes a shape with its condition and value into a compute entry point and checks the answer. */
static void
check_shape(
	const struct flow_shape *shape,
	const char *condition,
	const char *value,
	int refused)
{
	static const char barrier[] = "workgroupBarrier()";
	static char before[1024];
	static char after[1024];
	static char source[2048];
	static char label[1200];
	const char *text;
	char *out;
	size_t length;
	int barriers;

	/* The entry point up to the body. */
	strcpy(before, "@group(0) @binding(0) var<uniform> u: u32; "
		       "@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) lid: u32) { ");
	after[0] = '\0';
	barriers = 0;
	out = before;
	for (text = shape->body; *text != '\0'; text++) {
		length = strlen(out);
		if (*text == '#') {
			strcpy(out + length, condition);
		} else if (*text == '$') {
			strcpy(out + length, value);
		} else if (*text == '%') {
			out = after;
			barriers++;
		} else {
			out[length] = *text;
			out[length + 1U] = '\0';
		}
	}
	strcat(after, " }");
	check(barriers == 1, "a shape has one barrier", shape->body);

	/* Accepted, or refused at the barrier. */
	snprintf(label, sizeof(label), "shape %s with %s", shape->body, condition);
	if (refused != 0) {
		validate_bad(label, before, barrier, after, BARRIER);
		return;
	}
	snprintf(source, sizeof(source), "%s%s%s", before, barrier, after);
	validate_good(label, source);
}

/* What the variables hold after parting statements, with a derivative after them that needs x uniform. */
static void
check_joins(void)
{
	static const char declarations[] =
		"var<private> g: bool; var<private> gi: i32; @group(0) @binding(0) var<uniform> u: i32;\n"
		"fn taint(p: ptr<function, bool>) { *p = g; }\n"
		"fn clear(p: ptr<function, bool>) { *p = true; }\n"
		"fn gset(p: ptr<function, bool>) -> bool { *p = g; return true; }\n"
		"fn gclear(p: ptr<function, bool>) -> bool { *p = true; return true; }\n";
	static char before[2048];
	static char source[2560];
	static char label[512];
	const struct flow_join *join;
	size_t index;

	for (index = 0; index < sizeof(joins) / sizeof(joins[0]); index++) {
		join = &joins[index];
		snprintf(before, sizeof(before), "%s@fragment fn e() { %s _ = (%s) && ", declarations, join->statements, join->x);
		snprintf(label, sizeof(label), "join %s %s", join->statements, join->x);
		if (join->uniform == 0) {
			validate_bad(label, before, "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
			continue;
		}
		snprintf(source, sizeof(source), "%sdpdx(1.0) > 0.0; }", before);
		validate_good(label, source);
	}
}

/* The examples of the language and the short shaders. */
static void
check_examples(void)
{
	static char source[2048];
	const struct flow_case *example;
	size_t index;

	for (index = 0; index < sizeof(examples) / sizeof(examples[0]); index++) {
		example = &examples[index];
		if (example->text != NULL) {
			validate_bad(example->label, example->before, example->at, example->after, example->text);
			continue;
		}
		snprintf(source, sizeof(source), "%s%s%s", example->before, example->at, example->after);
		validate_good(example->label, source);
	}
}

/*
 * Each place a diagnostic filter may stand, around a derivative met where not
 * every invocation goes; '?' is the filter and '%' the derivative.
 */
static void
check_severities(void)
{
	static const struct {
		const char *label;
		const char *body;
	} places[] = {
		{ "function", "? @fragment fn e() { _ = g && % > 0.0; }" },
		{ "function body", "@fragment fn e() ? { _ = g && % > 0.0; }" },
		{ "block", "@fragment fn e() { ? { _ = g && % > 0.0; } }" },
		{ "if", "@fragment fn e() { ? if g { _ = %; } }" },
		{ "if over its else if condition", "@fragment fn e() { ? if g { } else if % > 0.0 { } }" },
		{ "branch block", "@fragment fn e() { if g ? { _ = %; } }" },
		{ "else block", "@fragment fn e() { if g { } else ? { _ = %; } }" },
		{ "switch", "@fragment fn e() { ? switch u32(g) { case 1u: { _ = %; } default: { } } }" },
		{ "switch body", "@fragment fn e() { switch u32(g) ? { case 1u: { _ = %; } default: { } } }" },
		{ "case block", "@fragment fn e() { switch u32(g) { case 1u: ? { _ = %; } default: { } } }" },
		{ "loop", "@fragment fn e() { ? loop { if g { break; } _ = %; } }" },
		{ "loop body", "@fragment fn e() { loop ? { if g { break; } _ = %; } }" },
		{ "loop body over continuing", "@fragment fn e() { loop ? { if g { break; } continuing { _ = %; } } }" },
		{ "continuing block", "@fragment fn e() { loop { if g { break; } continuing ? { _ = %; } } }" },
		{ "while", "@fragment fn e() { ? while g { _ = %; } }" },
		{ "while body", "@fragment fn e() { while g ? { _ = %; } }" },
		{ "for", "@fragment fn e() { ? for (; g; ) { _ = %; } }" },
		{ "for header", "@fragment fn e() { ? for (var i = 0; g && % > 0.0; ) { break; } }" },
		{ "for body", "@fragment fn e() { for (; g; ) ? { _ = %; } }" }
	};
	static char before[1024];
	static char after[1024];
	static const char declarations[] = "var<private> g: bool; ";
	const char *text;
	char *out;
	size_t index;
	size_t length;

	for (index = 0; index < sizeof(places) / sizeof(places[0]); index++) {
		/* The source up to the derivative and after it, the filter's place marked by '?'. */
		strcpy(before, declarations);
		after[0] = '\0';
		out = before;
		for (text = places[index].body; *text != '\0'; text++) {
			length = strlen(out);
			if (*text == '%') {
				out = after;
			} else {
				out[length] = *text;
				out[length + 1U] = '\0';
			}
		}
		check_severity_place(places[index].label, before, "dpdx(1.0)", after);
	}

	/* The directive of the module. */
	validate_bad("directive error", "diagnostic(error, derivative_uniformity); var<private> g: bool; @fragment fn e() { _ = g && ",
		     "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
	validate_noted("directive warning", "diagnostic(warning, derivative_uniformity); var<private> g: bool; @fragment fn e() { if g { _ = ",
		       "dpdx(1.0)", "; } }", WGSL_SEVERITY_WARNING, DERIVATIVE);
	validate_noted("directive info", "diagnostic(info, derivative_uniformity); var<private> g: bool; @fragment fn e() { if g { _ = ",
		       "dpdx(1.0)", "; } }", WGSL_SEVERITY_INFO, DERIVATIVE);
	validate_good("directive off", "diagnostic(off, derivative_uniformity); var<private> g: bool; @fragment fn e() { if g { _ = dpdx(1.0); } }");
}

/* One place with each of the four severities written in for the '?'. */
static void
check_severity_place(
	const char *label,
	const char *before,
	const char *at,
	const char *after)
{
	static const char *const words[] = { "error", "warning", "info", "off" };
	static char first[2048];
	static char second[2048];
	static char source[4096];
	static char name[256];
	static char attribute[128];
	const char *mark;
	size_t index;
	size_t head;

	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		snprintf(attribute, sizeof(attribute), "@diagnostic(%s, derivative_uniformity)", words[index]);
		snprintf(name, sizeof(name), "%s %s", label, words[index]);

		/* The mark is before or after the derivative; only one of the two parts holds it. */
		mark = strchr(before, '?');
		if (mark != NULL) {
			head = (size_t)(mark - before);
			snprintf(first, sizeof(first), "%.*s%s%s", (int)head, before, attribute, mark + 1);
			snprintf(second, sizeof(second), "%s", after);
		} else {
			mark = strchr(after, '?');
			check(mark != NULL, "a severity place has a mark", label);
			if (mark == NULL)
				return;
			head = (size_t)(mark - after);
			snprintf(first, sizeof(first), "%s", before);
			snprintf(second, sizeof(second), "%.*s%s%s", (int)head, after, attribute, mark + 1);
		}

		/* An error refuses, a warning or an information is noted, off says nothing. */
		if (index == 0U) {
			validate_bad(name, first, at, second, DERIVATIVE);
		} else if (index == 1U) {
			validate_noted(name, first, at, second, WGSL_SEVERITY_WARNING, DERIVATIVE);
		} else if (index == 2U) {
			validate_noted(name, first, at, second, WGSL_SEVERITY_INFO, DERIVATIVE);
		} else {
			snprintf(source, sizeof(source), "%s%s%s", first, at, second);
			validate_good(name, source);
		}
	}
}

/* The innermost filter wins and ends with its range; a callee's severity is its own; a barrier has none. */
static void
check_severity_inner(void)
{
	validate_bad("inner error", "var<private> g: bool; @diagnostic(off, derivative_uniformity) @fragment fn e() { "
		     "@diagnostic(error, derivative_uniformity) { _ = g && ", "dpdx(1.0)", " > 0.0; } }", DERIVATIVE);
	validate_good("inner off", "var<private> g: bool; @diagnostic(error, derivative_uniformity) @fragment fn e() { "
		      "@diagnostic(off, derivative_uniformity) { _ = g && dpdx(1.0) > 0.0; } }");
	validate_bad("function over directive", "diagnostic(off, derivative_uniformity); var<private> g: bool; "
		     "@diagnostic(error, derivative_uniformity) @fragment fn e() { _ = g && ", "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
	validate_bad("after a block", "var<private> g: bool; @fragment fn e() { @diagnostic(off, derivative_uniformity) { "
		     "_ = g && dpdx(1.0) > 0.0; } _ = g && ", "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
	validate_bad("after an if", "var<private> g: bool; @fragment fn e() { @diagnostic(off, derivative_uniformity) if g { "
		     "_ = dpdx(1.0); } _ = g && ", "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
	validate_bad("after a loop body", "var<private> g: bool; @fragment fn e() { loop @diagnostic(off, derivative_uniformity) { "
		     "break; } _ = g && ", "dpdx(1.0)", " > 0.0; }", DERIVATIVE);
	validate_good("a callee's off", "var<private> g: bool; fn f() { @diagnostic(off, derivative_uniformity) { _ = dpdx(1.0); } } "
		      "@fragment fn e() { if g { f(); } }");
	validate_bad("a callee's error", "var<private> g: bool; fn f() { _ = ", "dpdx(1.0)",
		     "; } @fragment fn e() { @diagnostic(off, derivative_uniformity) { if g { f(); } } }", DERIVATIVE);
	validate_noted("a callee's warning", "var<private> g: bool; fn f() { @diagnostic(warning, derivative_uniformity) { _ = ",
		       "dpdx(1.0)", "; } } @fragment fn e() { if g { f(); } }", WGSL_SEVERITY_WARNING, DERIVATIVE);
	validate_bad("a barrier is not turned off", "@diagnostic(off, derivative_uniformity) @compute @workgroup_size(1) "
		     "fn e(@builtin(local_invocation_index) lid: u32) { @diagnostic(off, derivative_uniformity) if lid > 0u { ",
		     "workgroupBarrier()", "; } }", BARRIER);
}

/* Shaders such as a page writes: nothing is refused or noted. */
static void
check_ordinary(void)
{
	validate_good("a triangle",
		      "@vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n"
		      "  var p = array<vec2f, 3>(vec2f(0.0, 0.5), vec2f(-0.5, -0.5), vec2f(0.5, -0.5));\n"
		      "  return vec4f(p[i], 0.0, 1.0); }\n"
		      "@fragment fn f() -> @location(0) vec4f { return vec4f(1.0, 0.0, 0.0, 1.0); }\n");
	validate_good("a textured quad",
		      "struct V { @builtin(position) p: vec4f, @location(0) uv: vec2f }\n"
		      "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;\n"
		      "@vertex fn v(@builtin(vertex_index) i: u32) -> V { var o: V; var x = f32(i & 1u); var y = f32(i >> 1u);\n"
		      "  o.p = vec4f(x, y, 0.0, 1.0); o.uv = vec2f(x, 1.0 - y); return o; }\n"
		      "@fragment fn f(in: V) -> @location(0) vec4f { let c = textureSample(t, s, in.uv);\n"
		      "  if c.a < 0.5 { discard; } let d = textureSample(t, s, in.uv * 0.5); return c + d; }\n");
	validate_good("a compute sum",
		      "@group(0) @binding(0) var<storage> input: array<f32>; @group(0) @binding(1) var<storage, read_write> output: array<f32>;\n"
		      "@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {\n"
		      "  var sum = 0.0; let n = arrayLength(&input);\n"
		      "  for (var i = id.x; i < n; i += 64u) { sum += input[i]; }\n"
		      "  if id.x < arrayLength(&output) { output[id.x] = sum; } }\n");
	validate_good("a shared pass",
		      "struct P { count: u32 } @group(0) @binding(0) var<uniform> p: P;\n"
		      "@group(0) @binding(1) var<storage, read_write> data: array<u32>;\n"
		      "var<workgroup> shared_data: array<u32, 64>;\n"
		      "@compute @workgroup_size(64) fn main(@builtin(local_invocation_id) l: vec3u, @builtin(workgroup_id) w: vec3u) {\n"
		      "  shared_data[l.x] = data[w.x * 64u + l.x]; workgroupBarrier();\n"
		      "  for (var step = 0u; step < p.count; step++) {\n"
		      "    let other = shared_data[(l.x + step) % 64u];\n"
		      "    if other > 0u { data[w.x * 64u + l.x] = other; }\n"
		      "    workgroupBarrier(); storageBarrier(); }\n"
		      "  switch p.count { case 0u: { workgroupBarrier(); } default: { } } }\n");
	validate_good("a shadow compare",
		      "struct L { count: u32, bias: f32 } @group(0) @binding(0) var<uniform> light: L;\n"
		      "@group(0) @binding(1) var shadow: texture_depth_2d; @group(0) @binding(2) var cmp: sampler_comparison;\n"
		      "@fragment fn f(@location(0) p: vec3f) -> @location(0) vec4f {\n"
		      "  var lit = 1.0; if light.count > 0u { lit = textureSampleCompare(shadow, cmp, p.xy, p.z - light.bias); }\n"
		      "  return vec4f(lit); }\n");
	validate_good("lights in a loop",
		      "struct U { count: u32 } @group(0) @binding(0) var<uniform> u: U;\n"
		      "@group(0) @binding(1) var<storage> lights: array<vec4f>; @group(0) @binding(2) var t: texture_2d<f32>;\n"
		      "@group(0) @binding(3) var s: sampler;\n"
		      "fn shade(n: vec3f, l: vec4f) -> f32 { let d = dot(n, l.xyz); if d <= 0.0 { return 0.0; } return d * l.w; }\n"
		      "@fragment fn f(@location(0) n: vec3f, @location(1) uv: vec2f) -> @location(0) vec4f {\n"
		      "  let width = fwidth(uv.x); var total = 0.0; var i = 0u;\n"
		      "  while i < u.count { let v = shade(n, lights[i]); if v > 0.0 { total += v; } i++; }\n"
		      "  loop { if total <= 1.0 { break; } continuing { total *= 0.5; } }\n"
		      "  return textureSampleLevel(t, s, uv, 0.0) * total + vec4f(width); }\n");
	validate_good("a reduction",
		      "@group(0) @binding(0) var<storage, read_write> counter: atomic<u32>;\n"
		      "var<workgroup> partial: array<u32, 16>;\n"
		      "@compute @workgroup_size(16) fn main(@builtin(local_invocation_index) i: u32) {\n"
		      "  partial[i] = i; workgroupBarrier();\n"
		      "  var step = 8u; loop { if step == 0u { break; }\n"
		      "    if i < step { partial[i] += partial[i + step]; }\n"
		      "    workgroupBarrier(); continuing { step /= 2u; } }\n"
		      "  if i == 0u { atomicAdd(&counter, partial[0]); } }\n");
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
	if (*length + added + 1U >= FLOW_SOURCE_SIZE)
		return;
	memcpy(bytes + *length, text, added + 1U);
	*length += added;
}

/* Takes a large source within its time on a small stack; one that must be accepted is checked to be. */
static void
check_flow_large_source(
	const char *label,
	const char *source,
	int accepted)
{
	validate_large(label, source, strlen(source));
	if (accepted != 0)
		validate_good(label, source);
}

/* Long chains, many cases, deep nests of loops with many writes, and many breaks. */
static void
check_flow_large(void)
{
	static char bytes[FLOW_SOURCE_SIZE];
	char piece[64];
	size_t length;
	uint32_t index;
	uint32_t group;

	/* 40,000 "else if", each writing one variable. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@group(0) @binding(0) var<uniform> u:i32;@fragment fn e(){var x=0;if u>0{x=1;}");
	for (index = 0; index < 40000U; index++)
		add(bytes, &length, "else if u>1{x=1;}");
	add(bytes, &length, "_=x>0&&dpdx(1.0)>0.0;}");
	check_flow_large_source("else if chain", bytes, 1);

	/* 40,000 "else if", each returning, so the flow after them is a long chain of nodes. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@group(0) @binding(0) var<uniform> u:i32;@fragment fn e(){if u>0{return;}");
	for (index = 0; index < 40000U; index++)
		add(bytes, &length, "else if u>1{return;}");
	add(bytes, &length, "_=dpdx(1.0);}");
	check_flow_large_source("else if chain that returns", bytes, 1);

	/* 40,000 cases in 40 switches, each writing one variable. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@group(0) @binding(0) var<uniform> u:i32;@fragment fn e(){var x=0;");
	for (group = 0; group < 40U; group++) {
		add(bytes, &length, "switch u{default:{}");
		for (index = 0; index < 1000U; index++) {
			snprintf(piece, sizeof(piece), "case %u:{x=1;}", index);
			add(bytes, &length, piece);
		}
		add(bytes, &length, "}");
	}
	add(bytes, &length, "_=x>0&&dpdx(1.0)>0.0;}");
	check_flow_large_source("cases", bytes, 1);

	/* 125 loops inside each other with 50,000 assignments in the innermost. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@group(0) @binding(0) var<uniform> u:i32;@fragment fn e(){var x=0;");
	for (index = 0; index < 125U; index++)
		add(bytes, &length, "loop{");
	for (index = 0; index < 50000U; index++)
		add(bytes, &length, "x=1;");
	for (index = 0; index < 125U; index++)
		add(bytes, &length, "if u>0{break;}}");
	add(bytes, &length, "_=x>0&&dpdx(1.0)>0.0;}");
	check_flow_large_source("nested loops", bytes, 1);

	/* 50,000 breaks of one loop. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "@group(0) @binding(0) var<uniform> u:i32;@fragment fn e(){var x=0;loop{x=1;");
	for (index = 0; index < 50000U; index++)
		add(bytes, &length, "if u>0{break;}");
	add(bytes, &length, "}_=x>0&&dpdx(1.0)>0.0;}");
	check_flow_large_source("breaks", bytes, 1);

	/* A chain whose conditions write, which makes each arrival look at all before it. */
	length = 0;
	bytes[0] = '\0';
	add(bytes, &length, "fn f(p:ptr<function,i32>)->bool{*p=1;return true;}@fragment fn e(){var x=0;if f(&x){}");
	for (index = 0; index < 40000U; index++)
		add(bytes, &length, "else if f(&x){}");
	add(bytes, &length, "}");
	check_flow_large_source("writing conditions", bytes, 0);
}

/* Each allocation of the validation of a source with every parting statement failed once. */
static void
check_flow_allocations(void)
{
	validate_allocations("flow statements",
			     "diagnostic(warning, derivative_uniformity); @group(0) @binding(0) var<uniform> u: i32; var<private> g: bool;\n"
			     "fn w(p: ptr<function, i32>) { *p += 1; }\n"
			     "@fragment fn e() { var x = 0; var y = 0;\n"
			     "  if u > 0 { x = 1; } else if u > 1 { return; } else { y = 2; }\n"
			     "  switch u { case 1: { x = 2; break; } default: { y = x; } }\n"
			     "  for (var i = 0; i < u; i++) { if u > 2 { continue; } w(&x); }\n"
			     "  while y < u { y++; if g { break; } }\n"
			     "  loop { var z = y; if z > u { break; } continuing { w(&y); @diagnostic(off, derivative_uniformity) { _ = z; } "
			     "break if z > 3; } }\n"
			     "  if g { _ = dpdx(1.0); } }\n");
}
