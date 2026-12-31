/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WGSL parser (libbrowser/wgsl/): each rule of the module, its
 * directives, declarations and expressions, its attributes, structures,
 * functions and statements, with a source that keeps it and one that breaks
 * it, the table of template lists and comparisons, every pair of binary
 * operators, the places of errors, the bounds on both sides, whole shaders,
 * damaged and mutated sources, and the failure of each allocation.
 *
 * Every expected tree, text and place below is written by hand from the
 * language's rules, not taken from a run of the parser.
 *
 * A tree is written as its source's names and literals, (+ a b) for a binary
 * operator, (- a) for a unary one, (. a x), ([] a i), (call f a b) and
 * (tmpl vec2 f32); the declarations as (const v type value), (override ...),
 * (var (args) v type value), (alias n type), (assert e), (enable a b),
 * (requires a), (diagnostic off a.b), (struct S (member a f32)) and
 * (fn f (param x f32) (result f32) body); the statements as (block ...),
 * (if (branch c block) (branch - block)), (switch e (block (case 1 block))),
 * (loop block continuing), (for start condition update block),
 * (while c block), (break), (break-if c), (continue), (discard),
 * (return e), (= left right), (++ left) and (do (call f)).  '-' stands for
 * what is not there, '_' for the discarded left side.  Attributes come last,
 * as [name arguments].
 */

#include "wgsl/tree.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest tree a check writes. */
#define TEXT_SIZE	8192U

/* The most seconds one large source may take, under the sanitizers. */
#define LARGE_SECONDS	5.0

/* The runs of the random mutation check. */
#define MUTATIONS	100000L

/* The most bytes a mutated source may grow to. */
#define MUTATION_SIZE	8192U

/* A tree being written. */
struct text {
	char bytes[TEXT_SIZE];
	size_t length;
};

/* One large source and what is wanted of it, for the thread that reads it. */
struct large {
	const char *source;
	size_t length;
	int status;
	struct wgsl_error error;
};

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

/* The counts fuzz.c keeps of the runs it accepted and refused. */
extern long wgsl_fuzz_accepted;
extern long wgsl_fuzz_refused;

/* The state of the random numbers of the mutation check. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

/* A source that uses every construct of the grammar once. */
static const char every_construct[] =
	"enable f16;\n"
	"requires readonly_and_readwrite_storage_textures, pointer_composite_access,;\n"
	"diagnostic(off, derivative_uniformity);\n"
	"diagnostic(warning, chromium.unreachable_code,);\n"
	";\n"
	"alias V = vec4<f32>;\n"
	"alias A = array<array<i32, 2>, 4,>;\n"
	"const a = 1 + 2u * 3i - 4.5f / 6h % 7;\n"
	"const b : i32 = -a--1;\n"
	"override c : f32;\n"
	"override d = &&a;\n"
	"var<private> e : bool = !true || false;\n"
	"var<storage, read_write> f : array<V>;\n"
	"var g;\n"
	"const h = vec2<i32>(1, d.x, f[a].y.z, ~b, *p, &q);\n"
	"const i = a << 2 >= b && (c > d || e == f) && (g != h);\n"
	"const j = a & b & c;\n"
	"const k = a | b | c;\n"
	"const l = a ^ b ^ c;\n"
	"const m = a >> 2 < b;\n"
	"const_assert a <= b;\n"
	"const_assert(array<bool, 2>((a < b), c > d)[1]);\n"
	"@group(0) @binding(0) var<uniform> u : S;\n"
	"@id(7) override o : i32 = 1;\n"
	"struct S { @align(16) a : f32, @size(16) @location(0) @interpolate(flat, either) b : vec4<f32>, }\n"
	"@vertex @diagnostic(off, x.y) fn f(@builtin(position) p : vec4<f32>,) -> @location(0) @invariant vec4<f32> @diagnostic(info, z) {\n"
	"\tvar i : i32 = 0; let a = 1; const b = 2; const_assert true; ;\n"
	"\ta = 1; a += 1; a <<= 1; _ = a; a.x[1]++; *p--; f(a); &a = 1;\n"
	"\t@diagnostic(off, x) { }\n"
	"\tif a { discard; } else if b { return; } else { return a; }\n"
	"\tswitch a @diagnostic(off, x) { case 1, 2, default: { break; } case 3 { continue; } }\n"
	"\tloop { i++; continuing { i--; break if i > 1; } }\n"
	"\tfor (var j = 0; j < 4; j++) { }\n"
	"\twhile i < 1 { }\n"
	"}\n"
	"@compute @workgroup_size(1, 2, 3) @must_use fn g() {}\n"
	"@fragment @blend_src(0) @const @subgroup_size(8) fn h() {}\n";

/* A textured quad with a light: a vertex and a fragment function. */
static const char shader_quad[] =
	"// A textured quad with a simple light.\n"
	"struct Camera {\n"
	"\tview : mat4x4<f32>,\n"
	"\tprojection : mat4x4<f32>,\n"
	"\teye : vec3<f32>,\n"
	"}\n"
	"\n"
	"struct VertexInput {\n"
	"\t@location(0) position : vec3<f32>,\n"
	"\t@location(1) normal : vec3<f32>,\n"
	"\t@location(2) uv : vec2<f32>,\n"
	"}\n"
	"\n"
	"struct VertexOutput {\n"
	"\t@builtin(position) position : vec4<f32>,\n"
	"\t@location(0) normal : vec3<f32>,\n"
	"\t@location(1) @interpolate(perspective, center) uv : vec2<f32>,\n"
	"}\n"
	"\n"
	"@group(0) @binding(0) var<uniform> camera : Camera;\n"
	"@group(0) @binding(1) var diffuse : texture_2d<f32>;\n"
	"@group(0) @binding(2) var linear_sampler : sampler;\n"
	"\n"
	"const light_direction = vec3<f32>(0.5, 1.0, 0.25);\n"
	"override ambient : f32 = 0.1;\n"
	"\n"
	"@vertex\n"
	"fn vs_main(input : VertexInput) -> VertexOutput {\n"
	"\tvar output : VertexOutput;\n"
	"\tlet world = vec4<f32>(input.position, 1.0);\n"
	"\toutput.position = camera.projection * camera.view * world;\n"
	"\toutput.normal = normalize(input.normal);\n"
	"\toutput.uv = input.uv;\n"
	"\treturn output;\n"
	"}\n"
	"\n"
	"fn diffuse_light(normal : vec3<f32>) -> f32 {\n"
	"\tlet direction = normalize(light_direction);\n"
	"\tlet amount = max(dot(normal, direction), 0.0);\n"
	"\treturn amount * (1.0 - ambient) + ambient;\n"
	"}\n"
	"\n"
	"@fragment\n"
	"fn fs_main(input : VertexOutput) -> @location(0) vec4<f32> {\n"
	"\tvar color = textureSample(diffuse, linear_sampler, input.uv);\n"
	"\tif color.a < 0.5 {\n"
	"\t\tdiscard;\n"
	"\t}\n"
	"\tlet light = diffuse_light(normalize(input.normal));\n"
	"\tcolor.r *= light;\n"
	"\tcolor.g *= light;\n"
	"\tcolor.b *= light;\n"
	"\treturn color;\n"
	"}\n";

/* Uniform and storage structures, updated by a compute function. */
static const char shader_particles[] =
	"// Moves particles and keeps them inside a box.\n"
	"struct Particle {\n"
	"\tposition : vec3<f32>,\n"
	"\tage : f32,\n"
	"\tvelocity : vec3<f32>,\n"
	"\tkind : u32,\n"
	"}\n"
	"\n"
	"struct Particles {\n"
	"\tcount : atomic<u32>,\n"
	"\tdata : array<Particle>,\n"
	"}\n"
	"\n"
	"struct Settings {\n"
	"\tstep : f32,\n"
	"\tgravity : f32,\n"
	"\t@align(16) bounds : vec3<f32>,\n"
	"\t@size(16) limit : u32,\n"
	"}\n"
	"\n"
	"@group(0) @binding(0) var<uniform> settings : Settings;\n"
	"@group(0) @binding(1) var<storage, read_write> particles : Particles;\n"
	"\n"
	"const bounce : f32 = 0.6;\n"
	"alias Vector = vec3<f32>;\n"
	"\n"
	"fn reflect_axis(position : f32, velocity : f32, bound : f32) -> f32 {\n"
	"\tif position > bound && velocity > 0.0 {\n"
	"\t\treturn -velocity * bounce;\n"
	"\t} else if position < -bound && velocity < 0.0 {\n"
	"\t\treturn -velocity * bounce;\n"
	"\t}\n"
	"\treturn velocity;\n"
	"}\n"
	"\n"
	"@compute @workgroup_size(64)\n"
	"fn update(@builtin(global_invocation_id) id : vec3<u32>) {\n"
	"\tlet index = id.x;\n"
	"\tif index >= settings.limit {\n"
	"\t\treturn;\n"
	"\t}\n"
	"\tvar particle = particles.data[index];\n"
	"\tparticle.velocity.y -= settings.gravity * settings.step;\n"
	"\tparticle.position += particle.velocity * settings.step;\n"
	"\tparticle.velocity.x = reflect_axis(particle.position.x, particle.velocity.x, settings.bounds.x);\n"
	"\tparticle.velocity.y = reflect_axis(particle.position.y, particle.velocity.y, settings.bounds.y);\n"
	"\tparticle.velocity.z = reflect_axis(particle.position.z, particle.velocity.z, settings.bounds.z);\n"
	"\tparticle.age += settings.step;\n"
	"\tparticles.data[index] = particle;\n"
	"\t_ = atomicAdd(&particles.count, 1u);\n"
	"}\n";

/* A sort that runs in each workgroup. */
static const char shader_sort[] =
	"// Sorts the values of each workgroup, odd-even transposition.\n"
	"const size : u32 = 64u;\n"
	"override passes : u32 = 64u;\n"
	"\n"
	"@group(0) @binding(0) var<storage, read_write> values : array<u32>;\n"
	"var<workgroup> scratch : array<u32, 64>;\n"
	"\n"
	"fn compare_and_swap(low : u32, high : u32) {\n"
	"\tlet first = scratch[low];\n"
	"\tlet second = scratch[high];\n"
	"\tif first > second {\n"
	"\t\tscratch[low] = second;\n"
	"\t\tscratch[high] = first;\n"
	"\t}\n"
	"}\n"
	"\n"
	"fn clamped(index : u32) -> u32 {\n"
	"\tvar value = index;\n"
	"\twhile value >= size {\n"
	"\t\tvalue -= size;\n"
	"\t}\n"
	"\treturn value;\n"
	"}\n"
	"\n"
	"@compute @workgroup_size(64, 1, 1)\n"
	"fn sort(\n"
	"\t@builtin(local_invocation_index) local : u32,\n"
	"\t@builtin(workgroup_id) group : vec3<u32>,\n"
	") {\n"
	"\tlet base = group.x * size;\n"
	"\tscratch[local] = values[base + local];\n"
	"\tworkgroupBarrier();\n"
	"\tfor (var round : u32 = 0u; round < passes; round++) {\n"
	"\t\tlet start = round % 2u;\n"
	"\t\tlet partner = local + 1u;\n"
	"\t\tif local % 2u == start && partner < size {\n"
	"\t\t\tcompare_and_swap(local, partner);\n"
	"\t\t}\n"
	"\t\tworkgroupBarrier();\n"
	"\t}\n"
	"\tvalues[base + local] = scratch[local];\n"
	"\tstorageBarrier();\n"
	"}\n";

/* A blur over a rendered picture, sampled in two nested loops. */
static const char shader_blur[] =
	"// A blur and a vignette over the rendered picture.\n"
	"struct Uniforms {\n"
	"\tresolution : vec2<f32>,\n"
	"\tradius : f32,\n"
	"\tstrength : f32,\n"
	"}\n"
	"\n"
	"@group(0) @binding(0) var<uniform> uniforms : Uniforms;\n"
	"@group(0) @binding(1) var picture : texture_2d<f32>;\n"
	"@group(0) @binding(2) var picture_sampler : sampler;\n"
	"\n"
	"struct Varying {\n"
	"\t@builtin(position) position : vec4<f32>,\n"
	"\t@location(0) uv : vec2<f32>,\n"
	"}\n"
	"\n"
	"@vertex\n"
	"fn full_screen(@builtin(vertex_index) index : u32) -> Varying {\n"
	"\tconst corners = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
	"\tvar result : Varying;\n"
	"\tlet corner = corners[index];\n"
	"\tresult.position = vec4<f32>(corner, 0.0, 1.0);\n"
	"\tresult.uv = corner * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);\n"
	"\treturn result;\n"
	"}\n"
	"\n"
	"fn vignette(uv : vec2<f32>) -> f32 {\n"
	"\tlet centre = uv - vec2<f32>(0.5);\n"
	"\tlet distance = length(centre);\n"
	"\treturn 1.0 - smoothstep(0.3, 0.8, distance) * uniforms.strength;\n"
	"}\n"
	"\n"
	"@fragment\n"
	"fn blur(varying_in : Varying) -> @location(0) vec4<f32> {\n"
	"\tlet texel = vec2<f32>(1.0) / uniforms.resolution;\n"
	"\tvar sum = vec4<f32>(0.0);\n"
	"\tvar weight = 0.0;\n"
	"\tfor (var y = -2; y <= 2; y += 1) {\n"
	"\t\tfor (var x = -2; x <= 2; x += 1) {\n"
	"\t\t\tlet offset = vec2<f32>(f32(x), f32(y)) * texel * uniforms.radius;\n"
	"\t\t\tlet w = 1.0 / (1.0 + f32(x * x + y * y));\n"
	"\t\t\tsum += textureSample(picture, picture_sampler, varying_in.uv + offset) * w;\n"
	"\t\t\tweight += w;\n"
	"\t\t}\n"
	"\t}\n"
	"\tlet colour = sum / weight;\n"
	"\treturn vec4<f32>(colour.rgb * vignette(varying_in.uv), colour.a);\n"
	"}\n";

/* Every loop and switch form, in a small interpreter. */
static const char shader_interpreter[] =
	"// A tiny interpreter: every loop and switch form of the language.\n"
	"const stack_size : u32 = 16u;\n"
	"\n"
	"@group(0) @binding(0) var<storage, read> program : array<u32>;\n"
	"@group(0) @binding(1) var<storage, read_write> output : array<i32>;\n"
	"\n"
	"var<private> stack : array<i32, 16>;\n"
	"var<private> top : u32;\n"
	"\n"
	"fn push(value : i32) {\n"
	"\tif top < stack_size {\n"
	"\t\tstack[top] = value;\n"
	"\t\ttop++;\n"
	"\t}\n"
	"}\n"
	"\n"
	"fn pop() -> i32 {\n"
	"\tif top == 0u {\n"
	"\t\treturn 0;\n"
	"\t}\n"
	"\ttop--;\n"
	"\treturn stack[top];\n"
	"}\n"
	"\n"
	"@compute @workgroup_size(1)\n"
	"fn run() {\n"
	"\tvar pc : u32 = 0u;\n"
	"\tvar steps = 0;\n"
	"\tloop {\n"
	"\t\tif pc >= arrayLength(&program) {\n"
	"\t\t\tbreak;\n"
	"\t\t}\n"
	"\t\tlet word = program[pc];\n"
	"\t\tswitch word & 0xffu {\n"
	"\t\t\tcase 0u: {\n"
	"\t\t\t\tbreak;\n"
	"\t\t\t}\n"
	"\t\t\tcase 1u, 2u, {\n"
	"\t\t\t\tpush(i32(word >> 8u));\n"
	"\t\t\t}\n"
	"\t\t\tcase 3u {\n"
	"\t\t\t\tlet b = pop();\n"
	"\t\t\t\tlet a = pop();\n"
	"\t\t\t\tpush(a + b);\n"
	"\t\t\t}\n"
	"\t\t\tcase 4u, default: {\n"
	"\t\t\t\tpush(pop() * pop());\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tcontinuing {\n"
	"\t\t\tpc++;\n"
	"\t\t\tsteps += 1;\n"
	"\t\t\tbreak if steps > 1000;\n"
	"\t\t}\n"
	"\t}\n"
	"\tvar i = 0u;\n"
	"\twhile i < top {\n"
	"\t\toutput[i] = stack[i];\n"
	"\t\ti += 1u;\n"
	"\t}\n"
	"\toutput[top] = steps;\n"
	"}\n";

/* Names in Japanese: the height of waves and their colour. */
static const char shader_waves[] =
	"// 波の高さを計算する。\n"
	"struct 波 {\n"
	"\t振幅 : f32,\n"
	"\t周波数 : f32,\n"
	"\t位相 : f32,\n"
	"}\n"
	"\n"
	"struct 設定 {\n"
	"\t時間 : f32,\n"
	"\t本数 : u32,\n"
	"}\n"
	"\n"
	"@group(0) @binding(0) var<uniform> 全体 : 設定;\n"
	"@group(0) @binding(1) var<storage, read> 波一覧 : array<波>;\n"
	"\n"
	"const 円周率 = 3.14159265;\n"
	"\n"
	"fn 高さ(位置 : vec2<f32>) -> f32 {\n"
	"\tvar 合計 = 0.0;\n"
	"\tfor (var 番号 = 0u; 番号 < 全体.本数; 番号++) {\n"
	"\t\tlet 今 = 波一覧[番号];\n"
	"\t\tlet 角度 = dot(位置, vec2<f32>(今.周波数, 今.周波数)) + 全体.時間 * 今.位相;\n"
	"\t\t合計 += 今.振幅 * sin(角度 * 2.0 * 円周率);\n"
	"\t}\n"
	"\treturn 合計;\n"
	"}\n"
	"\n"
	"fn 色(値 : f32) -> vec3<f32> {\n"
	"\tif 値 > 0.5 {\n"
	"\t\treturn vec3<f32>(1.0, 1.0, 1.0);\n"
	"\t} else if 値 > 0.0 {\n"
	"\t\treturn vec3<f32>(0.2, 0.5, 0.9);\n"
	"\t} else {\n"
	"\t\treturn vec3<f32>(0.0, 0.1, 0.3);\n"
	"\t}\n"
	"}\n"
	"\n"
	"struct 出力 {\n"
	"\t@builtin(position) 座標 : vec4<f32>,\n"
	"\t@location(0) 世界 : vec2<f32>,\n"
	"}\n"
	"\n"
	"@vertex\n"
	"fn 頂点(@location(0) 入力 : vec2<f32>) -> 出力 {\n"
	"\tvar 結果 : 出力;\n"
	"\t結果.世界 = 入力;\n"
	"\t結果.座標 = vec4<f32>(入力.x, 高さ(入力), 入力.y, 1.0);\n"
	"\treturn 結果;\n"
	"}\n"
	"\n"
	"@fragment\n"
	"fn 画素(入力 : 出力) -> @location(0) vec4<f32> {\n"
	"\tlet 値 = 高さ(入力.世界);\n"
	"\treturn vec4<f32>(色(値), 1.0);\n"
	"}\n";

/* The whole shaders, with the number of functions and of statements counted by hand in each. */
static const struct {
	const char *name;
	const char *source;
	long functions;
	long statements;
} shaders[] = {
	{ "a textured quad", shader_quad, 3, 17 },
	{ "particles in a box", shader_particles, 2, 16 },
	{ "a sort in a workgroup", shader_sort, 3, 20 },
	{ "a blur of a picture", shader_blur, 3, 20 },
	{ "an interpreter", shader_interpreter, 3, 28 },
	{ "waves named in Japanese", shader_waves, 4, 16 }
};

/* Short bodies of functions, as examples for the mutation check. */
static const char *const statement_values[] = {
	"fn f() { if (n)<=0 { } else if a<b { } else { } }",
	"fn f() { switch (a)<<b { case 1, 2, default: { } } }",
	"fn f() { loop { continuing { break if x; } } }",
	"fn f() { for (var i = 0; (i)<=9; i++) { } while (n)<=m { } }",
	"fn f() { *p.x = 1; _ = a; a[(i)<=0] += 1; (a)<<=b; f(i<n, (x)<=0); return (x)<=0; }",
	"@id(0) override x = 1; struct S { @align(16) a : f32 } @compute @workgroup_size(1) fn f(a : i32) -> i32 { }"
};

/* The sources of the table of template lists and comparisons, as values. */
static const char *const template_values[] = {
	"(x)<=0", "array<f32,(x)<=0>(1)", "f(i<n,(x)<=0)", "f(i<n,(x)>=0)", "f(a<b,c>d)", "i<(x)<=0",
	"vec2<i32>(1)<=b", "(a<b)>(c)", "a<b>(c)", "a<b==c>(d)", "a<b<=c>(d)", "a<(b<<c)>(d)",
	"a[i]<b[j]&&c[k]>d", "a<b||c>=d", "true<b>c"
};

/* The binary operators in the order their groups are written in. */
static const char *const operators[] = {
	"*", "/", "%", "+", "-", "<<", ">>", "<", ">", "<=", ">=", "==", "!=", "&", "^", "|", "&&", "||"
};

static void check(const char *label, int condition);
static int refused_with(int status, const struct wgsl_error *error, const char *text);
static uint32_t random_below(uint32_t limit);
static int read_copy(const char *source, size_t length, struct wgsl_module **module, struct wgsl_error *error);
static void text_add(struct text *text, const char *bytes, size_t length);
static void text_word(struct text *text, const char *word);
static void text_token(struct text *text, const struct wgsl_module *module, uint32_t token);
static const char *sign_of(uint16_t kind);
static void text_list(struct text *text, const struct wgsl_module *module, uint32_t list);
static void text_optional(struct text *text, const struct wgsl_module *module, uint32_t node);
static void text_attributes(struct text *text, const struct wgsl_module *module, uint32_t attribute);
static void text_node(struct text *text, const struct wgsl_module *module, uint32_t node);
static void check_tree(const char *label, const char *source, const char *expected);
static void check_value(const char *label, const char *expression, const char *expected);
static void check_error(const char *label, const char *source, long offset, long bytes, const char *text);
static void check_refused_value(const char *label, const char *expression, const char *text);
static void check_rules(void);
static void check_templates(void);
static int group_of(size_t index);
static int pair_allowed(size_t first, size_t second);
static void check_pairs(void);
static void check_pair_trees(void);
static void check_one_place(const char *label, const char *source, uint32_t line, uint32_t column, uint32_t units, uint32_t length, const char *text);
static void check_places(void);
static void check_module_functions(void);
static char *repeated(const char *open, const char *unit, const char *close, size_t count, size_t *length);
static uint32_t height_of_first_value(int status, const struct wgsl_module *module);
static void check_bounds(void);
static void *large_thread(void *argument);
static void large_one(const char *label, const char *prefix, const char *unit, int status, const char *text);
static void check_large(void);
static void check_damaged(void);
static void mutate(unsigned char *bytes, size_t *length, size_t capacity);
static void check_mutations(long runs);
static void check_memory_failure(const char *label, const char *source);
static void check_body(const char *label, const char *body, const char *statements);
static void check_refused_body(const char *label, const char *body, const char *text);
static void check_attributes(void);
static void check_attribute_table(void);
static void check_declarations(void);
static void check_blocks(void);
static void check_selections(void);
static void check_loops(void);
static void check_assignments(void);
static void check_grammar_examples(void);
static void check_template_statements(void);
static void count_tree(const struct wgsl_module *module, long *functions, long *statements);
static void check_shader(const char *label, const char *source, long functions, long statements);
static void check_shaders(void);
static void check_source(const char *label, const char *source, const char *text);
static void check_limit(const char *label, const char *prefix, const char *unit, const char *suffix, size_t count, const char *text);
static void check_statement_limits(void);
static void large_with_end(const char *label, const char *prefix, const char *unit, const char *suffix, int status, const char *text);
static void check_large_statements(void);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

int
main(
	int argument_count,
	char **arguments)
{
	long times;

	/* A factor of the mutation runs, for a machine where the fuzzer does not link. */
	times = 1;
	if (argument_count > 1)
		times = atol(arguments[1]);

	/* Each rule in turn, then the damaged, large and failing reads. */
	check_rules();
	check_templates();
	check_pairs();
	check_pair_trees();
	check_attributes();
	check_attribute_table();
	check_declarations();
	check_blocks();
	check_selections();
	check_loops();
	check_assignments();
	check_grammar_examples();
	check_template_statements();
	check_shaders();
	check_places();
	check_module_functions();
	check_bounds();
	check_large();
	check_statement_limits();
	check_large_statements();
	check_damaged();
	check_mutations(MUTATIONS * times);
	check_memory_failure("every construct", every_construct);
	check_memory_failure("a whole shader", shader_quad);

	if (failures != 0) {
		printf("browser-wgsl-parse-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-wgsl-parse-host-test: PASS\n");
	return 0;
}

/* The allocator the parser is compiled with: it fails the chosen allocation. */
void *
wgsl_test_malloc(
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return malloc(size);
}

/* The zeroing allocator the parser is compiled with. */
void *
wgsl_test_calloc(
	size_t count,
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return calloc(count, size);
}

/* The growing allocator the parser is compiled with. */
void *
wgsl_test_realloc(
	void *pointer,
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return realloc(pointer, size);
}

/* Counts a check and prints the ones that fail. */
static void
check(
	const char *label,
	int condition)
{
	if (condition == 0) {
		printf("FAIL %s\n", label);
		failures++;
		return;
	}

	printf("ok %s\n", label);
}

/* Whether a read was refused, with the text given. */
static int
refused_with(
	int status,
	const struct wgsl_error *error,
	const char *text)
{
	int order;

	if (status != EINVAL)
		return 0;
	order = strcmp(error->text, text);
	if (order != 0)
		return 0;

	/* Succeeded: it was. */
	return 1;
}

/* A number from 0 below limit, from a fixed seed. */
static uint32_t
random_below(
	uint32_t limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;

	/* Succeeded: the number. */
	return (uint32_t)(random_state % limit);
}

/* Reads a copy of the source that ends exactly at its last byte, so that a read past it is caught. */
static int
read_copy(
	const char *source,
	size_t length,
	struct wgsl_module **module,
	struct wgsl_error *error)
{
	char *copy;
	size_t size;
	int status;

	/* A buffer of no bytes may be NULL, so one byte stands for an empty source. */
	size = length;
	if (size == 0)
		size = 1;

	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	memcpy(copy, source, length);

	status = wgsl_module_read(copy, length, module, error);
	free(copy);
	return status;
}

/* Adds bytes to a tree being written, and stops the test if it would not fit. */
static void
text_add(
	struct text *text,
	const char *bytes,
	size_t length)
{
	if (length >= TEXT_SIZE - text->length) {
		printf("FAIL a tree does not fit the test's buffer\n");
		exit(1);
	}

	memcpy(text->bytes + text->length, bytes, length);
	text->length += length;
	text->bytes[text->length] = '\0';
}

/* Adds a word. */
static void
text_word(
	struct text *text,
	const char *word)
{
	text_add(text, word, strlen(word));
}

/* Adds the source text of a token. */
static void
text_token(
	struct text *text,
	const struct wgsl_module *module,
	uint32_t token)
{
	const char *bytes;
	size_t length;

	bytes = wgsl_module_text(module, token, &length);
	text_add(text, bytes, length);
}

/* The sign a unary or binary node's detail stands for. */
static const char *
sign_of(
	uint16_t kind)
{
	/* Each operator has one sign. */
	switch (kind) {
	case WGSL_TOKEN_STAR:
		return "*";
	case WGSL_TOKEN_SLASH:
		return "/";
	case WGSL_TOKEN_PERCENT:
		return "%";
	case WGSL_TOKEN_PLUS:
		return "+";
	case WGSL_TOKEN_MINUS:
		return "-";
	case WGSL_TOKEN_SHIFT_LEFT:
		return "<<";
	case WGSL_TOKEN_SHIFT_RIGHT:
		return ">>";
	case WGSL_TOKEN_LESS:
		return "<";
	case WGSL_TOKEN_GREATER:
		return ">";
	case WGSL_TOKEN_LESS_EQUAL:
		return "<=";
	case WGSL_TOKEN_GREATER_EQUAL:
		return ">=";
	case WGSL_TOKEN_EQUAL:
		return "==";
	case WGSL_TOKEN_NOT_EQUAL:
		return "!=";
	case WGSL_TOKEN_AND:
		return "&";
	case WGSL_TOKEN_CARET:
		return "^";
	case WGSL_TOKEN_OR:
		return "|";
	case WGSL_TOKEN_AND_AND:
		return "&&";
	case WGSL_TOKEN_OR_OR:
		return "||";
	case WGSL_TOKEN_BANG:
		return "!";
	case WGSL_TOKEN_TILDE:
		return "~";
	case WGSL_TOKEN_ASSIGN:
		return "=";
	case WGSL_TOKEN_PLUS_ASSIGN:
		return "+=";
	case WGSL_TOKEN_MINUS_ASSIGN:
		return "-=";
	case WGSL_TOKEN_STAR_ASSIGN:
		return "*=";
	case WGSL_TOKEN_SLASH_ASSIGN:
		return "/=";
	case WGSL_TOKEN_PERCENT_ASSIGN:
		return "%=";
	case WGSL_TOKEN_AND_ASSIGN:
		return "&=";
	case WGSL_TOKEN_OR_ASSIGN:
		return "|=";
	case WGSL_TOKEN_CARET_ASSIGN:
		return "^=";
	case WGSL_TOKEN_SHIFT_LEFT_ASSIGN:
		return "<<=";
	case WGSL_TOKEN_SHIFT_RIGHT_ASSIGN:
		return ">>=";
	case WGSL_TOKEN_PLUS_PLUS:
		return "++";
	case WGSL_TOKEN_MINUS_MINUS:
		return "--";
	default:
		return "?";
	}
}

/* Adds the nodes of a list, a space before each. */
static void
text_list(
	struct text *text,
	const struct wgsl_module *module,
	uint32_t list)
{
	uint32_t node;

	for (node = list; node != 0; node = module->nodes[node].next) {
		text_word(text, " ");
		text_node(text, module, node);
	}
}

/* Adds a space and a node, or a space and '-' when there is none. */
static void
text_optional(
	struct text *text,
	const struct wgsl_module *module,
	uint32_t node)
{
	text_word(text, " ");
	if (node == 0) {
		text_word(text, "-");
		return;
	}

	text_node(text, module, node);
}

/* Adds the attributes of a node, each as [name arguments]. */
static void
text_attributes(
	struct text *text,
	const struct wgsl_module *module,
	uint32_t attribute)
{
	const struct wgsl_node *at;
	uint32_t node;

	for (node = attribute; node != 0; node = module->nodes[node].next) {
		at = &module->nodes[node];
		text_word(text, " [");
		text_token(text, module, at->token);
		text_list(text, module, at->a);
		text_word(text, "]");
	}
}

/* Adds one node. */
static void
text_node(
	struct text *text,
	const struct wgsl_module *module,
	uint32_t node)
{
	const struct wgsl_node *at;
	uint32_t child;
	int first;

	at = &module->nodes[node];

	/* Each kind of node has its own form. */
	switch (at->kind) {
	case WGSL_NODE_MODULE:
		first = 1;
		for (child = at->a; child != 0; child = module->nodes[child].next) {
			if (first == 0)
				text_word(text, " ");
			text_node(text, module, child);
			first = 0;
		}
		for (child = at->b; child != 0; child = module->nodes[child].next) {
			if (first == 0)
				text_word(text, " ");
			text_node(text, module, child);
			first = 0;
		}
		return;
	case WGSL_NODE_LITERAL:
		text_token(text, module, at->token);
		return;
	case WGSL_NODE_WORD:
		text_token(text, module, at->token);
		if (at->a != 0) {
			text_word(text, ".");
			text_node(text, module, at->a);
		}
		return;
	case WGSL_NODE_NAME:
		if (at->a == 0) {
			text_token(text, module, at->token);
			return;
		}
		text_word(text, "(tmpl ");
		text_token(text, module, at->token);
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_CALL:
		text_word(text, "(call");
		text_optional(text, module, at->a);
		text_list(text, module, at->b);
		break;
	case WGSL_NODE_INDEX:
		text_word(text, "([]");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_ACCESS:
		text_word(text, "(.");
		text_optional(text, module, at->a);
		text_word(text, " ");
		text_token(text, module, at->token);
		break;
	case WGSL_NODE_UNARY:
		text_word(text, "(");
		text_word(text, sign_of(at->detail));
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_BINARY:
		text_word(text, "(");
		text_word(text, sign_of(at->detail));
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_ENABLE:
		text_word(text, "(enable");
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_REQUIRES:
		text_word(text, "(requires");
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_DIAGNOSTIC:
		text_word(text, "(diagnostic");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_ALIAS:
		text_word(text, "(alias ");
		text_token(text, module, at->token);
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_CONST:
	case WGSL_NODE_OVERRIDE:
	case WGSL_NODE_LET:
		if (at->kind == WGSL_NODE_CONST)
			text_word(text, "(const ");
		else if (at->kind == WGSL_NODE_OVERRIDE)
			text_word(text, "(override ");
		else
			text_word(text, "(let ");
		text_token(text, module, at->token);
		text_optional(text, module, at->b);
		text_optional(text, module, at->c);
		break;
	case WGSL_NODE_VAR:
		text_word(text, "(var ");
		if (at->a == 0) {
			text_word(text, "-");
		} else {
			text_word(text, "(");
			first = 1;
			for (child = at->a; child != 0; child = module->nodes[child].next) {
				if (first == 0)
					text_word(text, " ");
				text_node(text, module, child);
				first = 0;
			}
			text_word(text, ")");
		}
		text_word(text, " ");
		text_token(text, module, at->token);
		text_optional(text, module, at->b);
		text_optional(text, module, at->c);
		break;
	case WGSL_NODE_CONST_ASSERT:
		text_word(text, "(assert");
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_STRUCT:
		text_word(text, "(struct ");
		text_token(text, module, at->token);
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_MEMBER:
	case WGSL_NODE_PARAMETER:
		if (at->kind == WGSL_NODE_MEMBER)
			text_word(text, "(member ");
		else
			text_word(text, "(param ");
		text_token(text, module, at->token);
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_FUNCTION:
		text_word(text, "(fn ");
		text_token(text, module, at->token);
		text_list(text, module, at->a);
		if (at->b != 0)
			text_optional(text, module, at->b);
		text_optional(text, module, at->c);
		break;
	case WGSL_NODE_RESULT:
		text_word(text, "(result");
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_BLOCK:
		text_word(text, "(block");
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_IF:
		text_word(text, "(if");
		text_list(text, module, at->a);
		break;
	case WGSL_NODE_BRANCH:
		text_word(text, "(branch");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_SWITCH:
		text_word(text, "(switch");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_CASE:
		text_word(text, "(case");
		text_list(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_DEFAULT:
		text_word(text, "default");
		return;
	case WGSL_NODE_LOOP:
		text_word(text, "(loop");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_FOR:
		text_word(text, "(for");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		text_optional(text, module, at->c);
		text_optional(text, module, at->d);
		break;
	case WGSL_NODE_WHILE:
		text_word(text, "(while");
		text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_BREAK:
		text_word(text, "(break");
		break;
	case WGSL_NODE_BREAK_IF:
		text_word(text, "(break-if");
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_CONTINUE:
		text_word(text, "(continue");
		break;
	case WGSL_NODE_DISCARD:
		text_word(text, "(discard");
		break;
	case WGSL_NODE_RETURN:
		text_word(text, "(return");
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_ASSIGN:
		text_word(text, "(");
		text_word(text, sign_of(at->detail));
		if (at->a == 0)
			text_word(text, " _");
		else
			text_optional(text, module, at->a);
		text_optional(text, module, at->b);
		break;
	case WGSL_NODE_STEP:
		text_word(text, "(");
		text_word(text, sign_of(at->detail));
		text_optional(text, module, at->a);
		break;
	case WGSL_NODE_CALL_STATEMENT:
		text_word(text, "(do");
		text_optional(text, module, at->a);
		break;
	default:
		text_word(text, "(?");
		break;
	}
	text_attributes(text, module, at->attributes);
	text_word(text, ")");
}

/* Checks that a source is read into the tree written. */
static void
check_tree(
	const char *label,
	const char *source,
	const char *expected)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	struct text text;
	int status;
	int order;

	status = read_copy(source, strlen(source), &module, &error);
	if (status != 0) {
		if (status == EINVAL)
			printf("  refused: %s\n", error.text);
		else
			printf("  status %d\n", status);
		check(label, 0);
		return;
	}

	text.length = 0;
	text.bytes[0] = '\0';
	text_node(&text, module, module->root);
	wgsl_module_free(module);
	order = strcmp(text.bytes, expected);
	if (order != 0)
		printf("  tree: %s\n  want: %s\n", text.bytes, expected);
	check(label, order == 0);
}

/* Checks the value of 'const v = ...;'. */
static void
check_value(
	const char *label,
	const char *expression,
	const char *expected)
{
	char source[1024];
	char tree[2048];

	snprintf(source, sizeof(source), "const v = %s;", expression);
	snprintf(tree, sizeof(tree), "(const v - %s)", expected);
	check_tree(label, source, tree);
}

/* Checks that a source is refused with the text, at the bytes given (-1 for not looked at). */
static void
check_error(
	const char *label,
	const char *source,
	long offset,
	long bytes,
	const char *text)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	int status;
	int right;

	module = NULL;
	status = read_copy(source, strlen(source), &module, &error);
	right = refused_with(status, &error, text);
	if (right != 0 && offset >= 0 && error.offset != (uint32_t)offset)
		right = 0;
	if (right != 0 && bytes >= 0 && error.length != (uint32_t)bytes)
		right = 0;
	if (right == 0) {
		if (status == EINVAL)
			printf("  refused: %u %u %s\n", (unsigned)error.offset, (unsigned)error.length, error.text);
		else
			printf("  status %d\n", status);
	}
	wgsl_module_free(module);
	check(label, right);
}

/* Checks that 'const v = ...;' is refused with the text. */
static void
check_refused_value(
	const char *label,
	const char *expression,
	const char *text)
{
	char source[1024];

	snprintf(source, sizeof(source), "const v = %s;", expression);
	check_error(label, source, -1, -1, text);
}

/* Each rule of the module, its directives, declarations and expressions, kept and broken. */
static void
check_rules(void)
{
	/* 1: a module of nothing, of empty declarations and of each declaration. */
	check_tree("rule 1: an empty source", "", "");
	check_tree("rule 1: only blanks and comments", " // none\n /* none */ \n", "");
	check_tree("rule 1: semicolons", ";;;", "");
	check_tree("rule 1: declarations and empty ones", ";const a = 1;;const_assert true;;alias b = i32;;", "(const a - 1) (assert true) (alias b i32)");
	check_error("rule 1: a stray word", "foo;", 0, 3, "expected a declaration, found identifier");
	check_error("rule 1: a statement outside a function", "a = 1;", 0, 1, "expected a declaration, found identifier");
	check_error("rule 1: a let outside a function", "let a = 1;", 0, 3, "expected a declaration, found 'let'");
	check_tree("rule 1: a function", "fn f() {}", "(fn f (block))");
	check_tree("rule 1: a structure", "struct S { a : i32 }", "(struct S (member a i32))");
	check_error("rule 1: an attribute of nothing", "@vertex", 7, 0, "an attribute cannot stand before end of the shader");

	/* 2: the directives. */
	check_tree("rule 2: enable", "enable f16;", "(enable f16)");
	check_tree("rule 2: enable a list with a trailing comma", "enable a, b,;", "(enable a b)");
	check_tree("rule 2: requires", "requires x;", "(requires x)");
	check_tree("rule 2: a diagnostic", "diagnostic(off, derivative_uniformity);", "(diagnostic off derivative_uniformity)");
	check_tree("rule 2: a diagnostic of a dotted rule with a trailing comma", "diagnostic(error, a.b,);", "(diagnostic error a.b)");
	check_tree("rule 2: directives before declarations", "enable f16; requires x; diagnostic(info, y); const a = 1;", "(enable f16) (requires x) (diagnostic info y) (const a - 1)");
	check_error("rule 2: a directive after a declaration", "const a = 1; enable f16;", 13, 6, "a directive must come before every declaration");
	check_error("rule 2: a directive after a semicolon", "; requires x;", 2, 8, "a directive must come before every declaration");
	check_error("rule 2: a diagnostic after a declaration", "alias a = i32; diagnostic(off, x);", 15, 10, "a directive must come before every declaration");
	check_error("rule 2: enable without a name", "enable ;", 7, 1, "expected a name, found ';'");
	check_error("rule 2: enable without a semicolon", "enable f16", 10, 0, "expected ';', found end of the shader");
	check_error("rule 2: two names without a comma", "enable a b;", 9, 1, "expected ';', found identifier");
	check_error("rule 2: a diagnostic without parentheses", "diagnostic off, x;", 11, 3, "expected '(', found identifier");
	check_error("rule 2: a diagnostic without a comma", "diagnostic(off x);", 15, 1, "expected ',', found identifier");
	check_error("rule 2: a rule ending in a point", "diagnostic(off, a.);", 18, 1, "expected a name, found ')'");
	check_error("rule 2: a diagnostic of one name", "diagnostic(off);", 14, 1, "expected ',', found ')'");

	/* 3: alias. */
	check_tree("rule 3: an alias of a templated type", "alias a = vec2<f32>;", "(alias a (tmpl vec2 f32))");
	check_tree("rule 3: an alias of a nested type", "alias a = array<vec4<f32>, 4>;", "(alias a (tmpl array (tmpl vec4 f32) 4))");
	check_error("rule 3: a type in parentheses", "alias a = (f32);", 10, 1, "expected a type, found '('");
	check_error("rule 3: an operator after a type", "alias a = f32 + 1;", 14, 1, "expected ';', found '+'");
	check_error("rule 3: a keyword as the name", "alias let = f32;", 6, 3, "expected a name, found 'let'");
	check_error("rule 3: a keyword as the type", "alias a = let;", 10, 3, "expected a type, found 'let'");
	check_error("rule 3: no equals sign", "alias a f32;", 8, 3, "expected '=', found identifier");

	/* 4: the value declarations. */
	check_tree("rule 4: const", "const a = 1;", "(const a - 1)");
	check_tree("rule 4: const with a type", "const a : i32 = 1;", "(const a i32 1)");
	check_tree("rule 4: override with a type and no value", "override x : f32;", "(override x f32 -)");
	check_tree("rule 4: override with a value", "override x = 2;", "(override x - 2)");
	check_tree("rule 4: override with neither", "override x;", "(override x - -)");
	check_tree("rule 4: var with a template", "var<private> p : i32 = 1;", "(var (private) p i32 1)");
	check_tree("rule 4: var with two template arguments", "var<storage, read_write,> s : array<f32>;", "(var (storage read_write) s (tmpl array f32) -)");
	check_tree("rule 4: var alone", "var x;", "(var - x - -)");
	check_error("rule 4: const without a value", "const a;", 7, 1, "expected '=', found ';'");
	check_error("rule 4: var with an empty template", "var<> x;", 4, 1, "expected an expression, found '>'");
	check_error("rule 4: a number as the name", "const 1 = 2;", 6, 1, "expected a name, found integer literal");
	check_error("rule 4: an underscore as the name", "const _ = 1;", 6, 1, "expected a name, found '_'");
	check_error("rule 4: a type missing after the colon", "const a : = 1;", 10, 1, "expected a type, found '='");

	/* 5: const_assert. */
	check_tree("rule 5: const_assert", "const_assert true;", "(assert true)");
	check_tree("rule 5: const_assert in parentheses", "const_assert(x > 0);", "(assert (> x 0))");
	check_error("rule 5: const_assert of nothing", "const_assert;", 12, 1, "expected an expression, found ';'");
	check_error("rule 5: two expressions", "const_assert 1 2;", 15, 1, "expected ';', found integer literal");

	/* 6: template arguments. */
	check_value("rule 6: a templated call", "array<i32,2>(1,2)", "(call (tmpl array i32 2) 1 2)");
	check_value("rule 6: a trailing comma in a template", "vec3<f32,>()", "(call (tmpl vec3 f32))");
	check_value("rule 6: a templated name without a call", "vec2<f32>", "(tmpl vec2 f32)");
	check_refused_value("rule 6: an empty template", "a<>", "expected an expression, found '>'");
	check_refused_value("rule 6: a missing argument", "a<b,,c>", "expected an expression, found ','");
	check_tree("rule 6: a declaration around comparisons", "const x:array<i32,2>=array<i32,2>(1,2);", "(const x (tmpl array i32 2) (call (tmpl array i32 2) 1 2))");

	/* 7: the innermost expressions. */
	check_value("rule 7: an integer", "1", "1");
	check_value("rule 7: an unsigned integer", "1u", "1u");
	check_value("rule 7: a float", "1.5f", "1.5f");
	check_value("rule 7: true", "true", "true");
	check_value("rule 7: false", "false", "false");
	check_value("rule 7: a name", "x", "x");
	check_value("rule 7: a call of nothing", "f()", "(call f)");
	check_value("rule 7: a call with a trailing comma", "f(1,2,)", "(call f 1 2)");
	check_value("rule 7: parentheses", "((a))", "a");
	check_refused_value("rule 7: a call of a comma", "f(,)", "expected an expression, found ','");
	check_refused_value("rule 7: two arguments without a comma", "f(1 2)", "expected ')', found integer literal");
	check_refused_value("rule 7: an open parenthesis", "(1", "expected ')', found ';'");
	check_refused_value("rule 7: empty parentheses", "()", "expected an expression, found ')'");
	check_refused_value("rule 7: a call of a call", "f()()", "expected ';', found '('");
	check_refused_value("rule 7: a call of a member", "a.b(c)", "expected ';', found '('");

	/* 8: what follows an expression. */
	check_value("rule 8: an index", "a[1]", "([] a 1)");
	check_value("rule 8: a member", "a.x", "(. a x)");
	check_value("rule 8: several", "a.b[c].d", "(. ([] (. a b) c) d)");
	check_value("rule 8: after a literal", "true.x", "(. true x)");
	check_refused_value("rule 8: a number after a point", "a.1", "expected ';', found float literal");
	check_refused_value("rule 8: a point before a parenthesis", "a.(", "expected a name, found '('");
	check_refused_value("rule 8: an empty index", "a[]", "expected an expression, found ']'");
	check_refused_value("rule 8: an open index", "a[1", "expected ']', found ';'");

	/* 9: the unary operators, right to left. */
	check_value("rule 9: minus", "-a", "(- a)");
	check_value("rule 9: each one", "!~*&a", "(! (~ (* (& a))))");
	check_value("rule 9: below a member", "*p.a", "(* (. p a))");
	check_value("rule 9: below an index", "-a[0]", "(- ([] a 0))");
	check_refused_value("rule 9: no operand", "-", "expected an expression, found ';'");
	check_refused_value("rule 9: there is no unary plus", "+a", "expected an expression, found '+'");

	/* 10: the binary operators and what may stand together. */
	check_value("rule 10: the sample", "b + c * vec2<f32>(1, d.x)", "(+ b (* c (call (tmpl vec2 f32) 1 (. d x))))");
	check_value("rule 10: multiply before add", "a+b*c", "(+ a (* b c))");
	check_value("rule 10: left to right", "a-b-c", "(- (- a b) c)");
	check_value("rule 10: and", "a&b&c", "(& (& a b) c)");
	check_value("rule 10: exclusive or", "a^b^c", "(^ (^ a b) c)");
	check_value("rule 10: logical and", "a&&b&&c", "(&& (&& a b) c)");
	check_value("rule 10: comparisons under logic", "a<b && c>d", "(&& (< a b) (> c d))");
	check_value("rule 10: arithmetic under a comparison", "a+b<c", "(< (+ a b) c)");
	check_value("rule 10: a shift under a comparison", "a<<b<c", "(< (<< a b) c)");
	check_value("rule 10: a comparison over a shift", "a<b<<c", "(< a (<< b c))");
	check_refused_value("rule 10: and before equality", "a & b == c", "parentheses are needed before '=='");
	check_refused_value("rule 10: add before a shift", "a + b << c", "parentheses are needed before '<<'");
	check_refused_value("rule 10: a shift before add", "a << b + c", "parentheses are needed before '+'");
	check_refused_value("rule 10: and before or", "a && b || c", "parentheses are needed before '||'");
	check_refused_value("rule 10: two comparisons", "a < b < c", "parentheses are needed before '<'");
	check_refused_value("rule 10: two shifts", "a << b << c", "parentheses are needed before '<<'");
	check_refused_value("rule 10: or before and", "a | b & c", "parentheses are needed before '&'");
	check_refused_value("rule 10: and before logical and", "a & b && c", "parentheses are needed before '&&'");

	/* 11: "--" and "&&" split in two. */
	check_value("rule 11: a minus a negation", "a--b", "(- a (- b))");
	check_value("rule 11: two negations", "--a", "(- (- a))");
	check_value("rule 11: two addresses", "&&a", "(& (& a))");
	check_value("rule 11: three minuses", "a---b", "(- a (- (- b)))");
	check_value("rule 11: a minus before a number", "a--1", "(- a (- 1))");
	check_value("rule 11: a minus before a split", "a - --b", "(- a (- (- b)))");
	check_value("rule 11: a logical and before an address", "a&&&b", "(&& a (& b))");
	check_value("rule 11: three addresses", "&&&a", "(& (& (& a)))");
	check_refused_value("rule 11: a decrement in an expression", "a--", "expected an expression, found ';'");
	check_refused_value("rule 11: an increment in an expression", "a++b", "expected ';', found '++'");
	check_refused_value("rule 11: a split after a shift", "a<<b--c", "parentheses are needed before '--'");

	/* 12: the first error alone, at the token it is about. */
	check_error("rule 12: the first of two errors", "const a = ;;const ;", 10, 1, "expected an expression, found ';'");
	check_error("rule 12: an error at the end", "alias a =", 9, 0, "expected a type, found end of the shader");
	check_error("rule 12: an error of the lexer", "const a = 1 `;", 12, 1, "unexpected character U+0060");

	/* 13: the texts. */
	check_error("rule 13: a name is wanted", "override 2;", 9, 1, "expected a name, found integer literal");
	check_error("rule 13: parentheses are wanted", "const a = 1 == 2 == 3;", 17, 2, "parentheses are needed before '=='");
}

/* The table of template lists and comparisons. */
static void
check_templates(void)
{
	check_value("table: (x)<=0", "(x)<=0", "(<= x 0)");
	check_value("table: a comparison inside a template", "array<f32,(x)<=0>(1)", "(call (tmpl array f32 (<= x 0)) 1)");
	check_value("table: two comparisons in a call", "f(i<n,(x)<=0)", "(call f (< i n) (<= x 0))");
	check_refused_value("table: a template in a call", "f(i<n,(x)>=0)", "expected ')', found '='");
	check_refused_value("table: a template before a name", "f(a<b,c>d)", "expected ')', found identifier");
	check_refused_value("table: a comparison before <=", "i<(x)<=0", "parentheses are needed before '<='");
	check_value("table: a template before <=", "vec2<i32>(1)<=b", "(<= (call (tmpl vec2 i32) 1) b)");
	check_value("table: parentheses before >", "(a<b)>(c)", "(> (< a b) c)");
	check_value("table: a templated call", "a<b>(c)", "(call (tmpl a b) c)");
	check_value("table: == in a template", "a<b==c>(d)", "(call (tmpl a (== b c)) d)");
	check_value("table: <= in a template", "a<b<=c>(d)", "(call (tmpl a (<= b c)) d)");
	check_value("table: a shift in a template", "a<(b<<c)>(d)", "(call (tmpl a (<< b c)) d)");
	check_value("table: indexes and logical and", "a[i]<b[j]&&c[k]>d", "(&& (< ([] a i) ([] b j)) (> ([] c k) d))");
	check_value("table: logical or", "a<b||c>=d", "(|| (< a b) (>= c d))");
	check_refused_value("table: true takes no template", "true<b>c", "expected ';', found '<'");
}

/* The group of an operator of the table: 0 multiply, 1 add, 2 shift, 3 comparison, 4 bit, 5 logic. */
static int
group_of(
	size_t index)
{
	if (index < 3)
		return 0;
	if (index < 5)
		return 1;
	if (index < 7)
		return 2;
	if (index < 13)
		return 3;
	if (index < 16)
		return 4;

	/* The two logical operators. */
	return 5;
}

/* Whether the first operator may be followed by the second without parentheses, by the groups of the language. */
static int
pair_allowed(
	size_t first,
	size_t second)
{
	int first_group;
	int second_group;

	/* The groups: 0 multiply, 1 add, 2 shift, 3 comparison, 4 bit, 5 logic. */
	first_group = group_of(first);
	second_group = group_of(second);

	/* Multiply and add go before multiply, add, comparison and logic. */
	if (first_group <= 1)
		return second_group <= 1 || second_group == 3 || second_group == 5;

	/* A shift goes before a comparison and logic. */
	if (first_group == 2)
		return second_group == 3 || second_group == 5;

	/* A comparison goes before multiply, add, shift and logic. */
	if (first_group == 3)
		return second_group <= 2 || second_group == 5;

	/* A bit operator goes before itself alone. */
	if (first_group == 4)
		return first == second;

	/* A logic operator goes before multiply, add, shift, comparison and itself. */
	return second_group <= 3 || first == second;
}

/* Every pair of binary operators, (a) op1 (b) op2 (c). */
static void
check_pairs(void)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	char source[64];
	char expected[96];
	size_t first;
	size_t second;
	size_t count;
	int accepted;
	int wrong;
	int status;
	int allowed;
	int right;

	/* Reads each of the 324 sources and compares it with the table. */
	count = sizeof(operators) / sizeof(operators[0]);
	accepted = 0;
	wrong = 0;
	for (first = 0; first < count; first++) {
		for (second = 0; second < count; second++) {
			snprintf(source, sizeof(source), "const v = (a)%s(b)%s(c);", operators[first], operators[second]);
			allowed = pair_allowed(first, second);
			module = NULL;
			status = read_copy(source, strlen(source), &module, &error);
			if (status == 0) {
				accepted++;
				if (allowed == 0) {
					printf("  accepted: %s\n", source);
					wrong++;
				}
				wgsl_module_free(module);
				continue;
			}

			snprintf(expected, sizeof(expected), "parentheses are needed before '%s'", operators[second]);
			right = refused_with(status, &error, expected);
			if (allowed != 0 || right == 0) {
				printf("  refused: %s: %s\n", source, error.text);
				wrong++;
			}
		}
	}

	printf("  %d of %zu pairs accepted\n", accepted, count * count);
	check("pairs: every pair is read or refused as the groups say", wrong == 0);
	check("pairs: 166 pairs are read", accepted == 166);
}

/* The tree of one pair of each kind that is read. */
static void
check_pair_trees(void)
{
	check_value("pair tree: multiply add", "(a)*(b)+(c)", "(+ (* a b) c)");
	check_value("pair tree: add multiply", "(a)+(b)*(c)", "(+ a (* b c))");
	check_value("pair tree: multiply multiply", "(a)/(b)%(c)", "(% (/ a b) c)");
	check_value("pair tree: add comparison", "(a)-(b)!=(c)", "(!= (- a b) c)");
	check_value("pair tree: multiply logic", "(a)*(b)||(c)", "(|| (* a b) c)");
	check_value("pair tree: shift comparison", "(a)<<(b)<(c)", "(< (<< a b) c)");
	check_value("pair tree: shift logic", "(a)>>(b)&&(c)", "(&& (>> a b) c)");
	check_value("pair tree: comparison add", "(a)>(b)+(c)", "(> a (+ b c))");
	check_value("pair tree: comparison shift", "(a)==(b)<<(c)", "(== a (<< b c))");
	check_value("pair tree: comparison logic", "(a)<(b)&&(c)", "(&& (< a b) c)");
	check_value("pair tree: bit", "(a)|(b)|(c)", "(| (| a b) c)");
	check_value("pair tree: logic add", "(a)&&(b)+(c)", "(&& a (+ b c))");
	check_value("pair tree: logic comparison", "(a)||(b)<=(c)", "(|| a (<= b c))");
	check_value("pair tree: logic shift", "(a)&&(b)<<(c)", "(&& a (<< b c))");
	check_value("pair tree: logic multiply", "(a)||(b)*(c)", "(|| a (* b c))");
	check_value("pair tree: logic logic", "(a)||(b)||(c)", "(|| (|| a b) c)");
}

/* Checks the statements of the body of 'fn f() { ... }'. */
static void
check_body(
	const char *label,
	const char *body,
	const char *statements)
{
	char source[1024];
	char tree[2048];
	const char *space;

	space = "";
	if (statements[0] != '\0')
		space = " ";
	snprintf(source, sizeof(source), "fn f() {%s}", body);
	snprintf(tree, sizeof(tree), "(fn f (block%s%s))", space, statements);
	check_tree(label, source, tree);
}

/* Checks that 'fn f() { ... }' is refused with the text. */
static void
check_refused_body(
	const char *label,
	const char *body,
	const char *text)
{
	char source[1024];

	snprintf(source, sizeof(source), "fn f() {%s}", body);
	check_error(label, source, -1, -1, text);
}

/* The attributes before declarations, the name and the repetition of one. */
static void
check_attributes(void)
{
	/* 1: the '@', blanks and comments, and the name. */
	check_tree("attribute 1: an attribute of a function", "@vertex fn f() {}", "(fn f (block) [vertex])");
	check_tree("attribute 1: blanks and comments after the '@'", "@ /* c */\n vertex fn f() {}", "(fn f (block) [vertex])");
	check_tree("attribute 1: blanks before the arguments", "@location (0) var<private> x : i32;", "(var (private) x i32 - [location 0])");
	check_error("attribute 1: an unknown name", "@foo fn f() {}", 1, 3, "unknown attribute");
	check_error("attribute 1: a keyword for a name", "@fn fn f() {}", 1, 2, "expected a name, found 'fn'");
	check_error("attribute 1: no name", "@(1) fn f() {}", 1, 1, "expected a name, found '('");
	check_error("attribute 1: arguments without a comma", "@workgroup_size(1 2) fn f() {}", 18, 1, "expected ')', found integer literal");
	check_error("attribute 1: a number for a name argument", "@builtin(1) fn f() {}", 9, 1, "expected a name, found integer literal");
	check_error("attribute 1: an open argument list", "@location(0 fn f() {}", 12, 2, "expected ')', found 'fn'");

	/* 3: the same attribute twice. */
	check_error("attribute 3: twice on a function", "@location(0) @location(1) fn f() {}", 14, 8, "the attribute is repeated");
	check_error("attribute 3: twice on a member", "struct S { @size(4) @size(4) a : f32 }", 21, 4, "the attribute is repeated");
	check_error("attribute 3: twice on a block", "fn f() @const @const {}", 15, 5, "the attribute is repeated");
	check_tree("attribute 3: diagnostic any number of times", "@diagnostic(off, a) @diagnostic(off, b) fn f() {}", "(fn f (block) [diagnostic off a] [diagnostic off b])");
	check_tree("attribute 3: once on each of two things", "fn f(@location(0) a : f32, @location(1) b : f32) {}", "(fn f (param a f32 [location 0]) (param b f32 [location 1]) (block))");

	/* 4: before fn, var and override only. */
	check_tree("attribute 4: before override", "@id(1) override x : f32;", "(override x f32 - [id 1])");
	check_tree("attribute 4: before var", "@group(0) @binding(1) var<uniform> u : U;", "(var (uniform) u U - [group 0] [binding 1])");
	check_error("attribute 4: before const", "@id(0) const a = 1;", 7, 5, "an attribute cannot stand before 'const'");
	check_error("attribute 4: before struct", "@vertex struct S { a : f32 }", 8, 6, "an attribute cannot stand before 'struct'");
	check_error("attribute 4: before alias", "@vertex alias a = f32;", 8, 5, "an attribute cannot stand before 'alias'");
	check_error("attribute 4: before const_assert", "@vertex const_assert true;", 8, 12, "an attribute cannot stand before 'const_assert'");
	check_error("attribute 4: before enable", "@vertex enable f16;", 8, 6, "an attribute cannot stand before 'enable'");
	check_error("attribute 4: before requires", "@vertex requires a;", 8, 8, "an attribute cannot stand before 'requires'");
	check_error("attribute 4: before diagnostic", "@vertex diagnostic(off, a);", 8, 10, "an attribute cannot stand before 'diagnostic'");
	check_error("attribute 4: before an empty declaration", "@vertex ;", 8, 1, "an attribute cannot stand before ';'");
	check_error("attribute 4: before a name", "@vertex foo", 8, 3, "an attribute cannot stand before identifier");
	check_error("attribute 4: before the end", "@vertex", 7, 0, "an attribute cannot stand before end of the shader");

	/* 8: before the statements that have blocks only. */
	check_body("attribute 8: before a block", "@diagnostic(off, a) {}", "(block [diagnostic off a])");
	check_body("attribute 8: before if", "@diagnostic(off, a) if x {}", "(if (branch x (block)) [diagnostic off a])");
	check_body("attribute 8: before switch", "@diagnostic(off, a) switch x { default {} }", "(switch x (block (case default (block))) [diagnostic off a])");
	check_body("attribute 8: before loop", "@diagnostic(off, a) loop {}", "(loop (block) - [diagnostic off a])");
	check_body("attribute 8: before for", "@diagnostic(off, a) for (;;) {}", "(for - - - (block) [diagnostic off a])");
	check_body("attribute 8: before while", "@diagnostic(off, a) while x {}", "(while x (block) [diagnostic off a])");
	check_refused_body("attribute 8: before return", "@diagnostic(off, a) return;", "an attribute cannot stand before 'return'");
	check_refused_body("attribute 8: before let", "@diagnostic(off, a) let x = 1;", "an attribute cannot stand before 'let'");
	check_refused_body("attribute 8: before var", "@diagnostic(off, a) var x;", "an attribute cannot stand before 'var'");
	check_refused_body("attribute 8: before const", "@diagnostic(off, a) const x = 1;", "an attribute cannot stand before 'const'");
	check_refused_body("attribute 8: before an assignment", "@diagnostic(off, a) x = 1;", "an attribute cannot stand before identifier");
	check_refused_body("attribute 8: before break", "@diagnostic(off, a) break;", "an attribute cannot stand before 'break'");
	check_refused_body("attribute 8: before continue", "@diagnostic(off, a) continue;", "an attribute cannot stand before 'continue'");
	check_refused_body("attribute 8: before discard", "@diagnostic(off, a) discard;", "an attribute cannot stand before 'discard'");
	check_refused_body("attribute 8: before const_assert", "@diagnostic(off, a) const_assert true;", "an attribute cannot stand before 'const_assert'");
	check_refused_body("attribute 8: before an empty statement", "@diagnostic(off, a) ;", "an attribute cannot stand before ';'");
	check_refused_body("attribute 8: before the end of a block", "@diagnostic(off, a)", "an attribute cannot stand before '}'");
}

/* Every attribute with the right number of arguments, none, no '(', one too many and a last ','. */
static void
check_attribute_table(void)
{
	static const struct {
		const char *name;
		const char *arguments;
		const char *written;
		const char *excess;
		const char *excess_text;
		const char *count_text;
	} attributes[] = {
		{ "align", "16", "16", "16, 4", NULL, "1" },
		{ "binding", "0", "0", "0, 1", NULL, "1" },
		{ "blend_src", "0", "0", "0, 1", NULL, "1" },
		{ "builtin", "position", "position", "position, a", NULL, "1" },
		{ "diagnostic", "off, a.b", "off a.b", "off, a, b", "expected ')', found identifier", "2" },
		{ "group", "0", "0", "0, 1", NULL, "1" },
		{ "id", "1", "1", "1, 2", NULL, "1" },
		{ "interpolate", "flat, either", "flat either", "a, b, c", NULL, "1 to 2" },
		{ "location", "0", "0", "0, 1", NULL, "1" },
		{ "size", "16", "16", "16, 4", NULL, "1" },
		{ "subgroup_size", "16", "16", "16, 4", NULL, "1" },
		{ "workgroup_size", "8, 4, 1", "8 4 1", "8, 4, 1, 2", NULL, "1 to 3" }
	};
	static const char *const bare[] = { "compute", "const", "fragment", "invariant", "must_use", "vertex" };
	static const char *const bare_arguments[] = { "()", "(1)", "(,)" };
	char source[256];
	char tree[256];
	char text[128];
	char label[128];
	size_t index;
	size_t form;

	/* Those that take arguments: each of the five forms. */
	for (index = 0; index < sizeof(attributes) / sizeof(attributes[0]); index++) {
		snprintf(tree, sizeof(tree), "(fn f (block) [%s %s])", attributes[index].name, attributes[index].written);
		snprintf(text, sizeof(text), "the attribute takes %s value(s)", attributes[index].count_text);
		snprintf(source, sizeof(source), "@%s(%s) fn f() {}", attributes[index].name, attributes[index].arguments);
		snprintf(label, sizeof(label), "attribute %s: its arguments", attributes[index].name);
		check_tree(label, source, tree);

		snprintf(source, sizeof(source), "@%s(%s,) fn f() {}", attributes[index].name, attributes[index].arguments);
		snprintf(label, sizeof(label), "attribute %s: a last comma", attributes[index].name);
		check_tree(label, source, tree);

		snprintf(source, sizeof(source), "@%s() fn f() {}", attributes[index].name);
		snprintf(label, sizeof(label), "attribute %s: empty parentheses", attributes[index].name);
		check_error(label, source, 1, (long)strlen(attributes[index].name), text);

		snprintf(source, sizeof(source), "@%s fn f() {}", attributes[index].name);
		snprintf(label, sizeof(label), "attribute %s: no parentheses", attributes[index].name);
		check_error(label, source, 1, (long)strlen(attributes[index].name), text);

		snprintf(source, sizeof(source), "@%s(%s) fn f() {}", attributes[index].name, attributes[index].excess);
		snprintf(label, sizeof(label), "attribute %s: one argument too many", attributes[index].name);
		if (attributes[index].excess_text != NULL)
			check_error(label, source, -1, -1, attributes[index].excess_text);
		else
			check_error(label, source, 1, (long)strlen(attributes[index].name), text);
	}

	/* Those that take none: written alone, and never with parentheses. */
	for (index = 0; index < sizeof(bare) / sizeof(bare[0]); index++) {
		snprintf(source, sizeof(source), "@%s fn f() {}", bare[index]);
		snprintf(tree, sizeof(tree), "(fn f (block) [%s])", bare[index]);
		snprintf(label, sizeof(label), "attribute %s: alone", bare[index]);
		check_tree(label, source, tree);

		for (form = 0; form < sizeof(bare_arguments) / sizeof(bare_arguments[0]); form++) {
			snprintf(source, sizeof(source), "@%s%s fn f() {}", bare[index], bare_arguments[form]);
			snprintf(label, sizeof(label), "attribute %s: with %s", bare[index], bare_arguments[form]);
			check_error(label, source, 1, (long)strlen(bare[index]), "the attribute takes no value(s)");
		}
	}

	/* The workgroup size may be one value or two. */
	check_tree("attribute workgroup_size: one value", "@workgroup_size(64) fn f() {}", "(fn f (block) [workgroup_size 64])");
	check_tree("attribute workgroup_size: expressions", "@workgroup_size(n * 2, 1,) fn f() {}", "(fn f (block) [workgroup_size (* n 2) 1])");
	check_tree("attribute interpolate: one name", "@interpolate(linear) fn f() {}", "(fn f (block) [interpolate linear])");
	check_error("attribute diagnostic: one name", "@diagnostic(off) fn f() {}", 15, 1, "expected ',', found ')'");
}

/* The structures and the functions. */
static void
check_declarations(void)
{
	/* 5: structures. */
	check_tree("struct: two members", "struct S { a : f32, b : vec4<f32> }", "(struct S (member a f32) (member b (tmpl vec4 f32)))");
	check_tree("struct: a last comma", "struct S { a : f32, }", "(struct S (member a f32))");
	check_tree("struct: a ';' after it", "struct S { a : f32 };", "(struct S (member a f32))");
	check_tree("struct: two without ';'", "struct S { a : f32 } struct T { b : S }", "(struct S (member a f32)) (struct T (member b S))");
	check_tree("struct: attributes of a member", "struct S { @size(16) @align(16) a : f32 }", "(struct S (member a f32 [size 16] [align 16]))");
	check_error("struct: no members", "struct S {}", 10, 1, "expected a name, found '}'");
	check_error("struct: a ';' between members", "struct S { a : f32; }", 18, 1, "expected '}', found ';'");
	check_error("struct: no ':'", "struct S { a f32 }", 13, 3, "expected ':', found identifier");
	check_error("struct: no name", "struct { a : f32 }", 7, 1, "expected a name, found '{'");
	check_error("struct: no type", "struct S { a : }", 15, 1, "expected a type, found '}'");
	check_error("struct: no '{'", "struct S a : f32 }", 9, 1, "expected '{', found identifier");

	/* 6: functions. */
	check_tree("fn: nothing", "fn f() {}", "(fn f (block))");
	check_tree("fn: a parameter", "fn f(a : f32) {}", "(fn f (param a f32) (block))");
	check_tree("fn: parameters and a last comma", "fn f(a : f32, b : i32,) {}", "(fn f (param a f32) (param b i32) (block))");
	check_tree("fn: a result", "fn f() -> f32 {}", "(fn f (result f32) (block))");
	check_tree("fn: attributes of the result", "fn f() -> @location(0) vec4<f32> {}", "(fn f (result (tmpl vec4 f32) [location 0]) (block))");
	check_tree("fn: a ';' after it", "fn f() {};", "(fn f (block))");
	check_tree("fn: among constants", "const a = 1; fn f() {} fn g() {} const b = 2;", "(const a - 1) (fn f (block)) (fn g (block)) (const b - 2)");
	check_tree("fn: the sample of the language",
	    "@fragment fn f(@location(0) x: f32) -> @location(0) vec4f { if x > 0 { return vec4f(x); } discard; return vec4f(); }",
	    "(fn f (param x f32 [location 0]) (result vec4f [location 0]) (block (if (branch (> x 0) (block (return (call vec4f x))))) (discard) (return (call vec4f))) [fragment])");
	check_error("fn: no parentheses", "fn f {}", 5, 1, "expected '(', found '{'");
	check_error("fn: no result type", "fn f() -> {}", 10, 1, "expected a type, found '{'");
	check_error("fn: no body", "fn f()", 6, 0, "expected '{', found end of the shader");
	check_error("fn: no body after the result", "fn f() -> f32", 13, 0, "expected '{', found end of the shader");
	check_error("fn: no name", "fn () {}", 3, 1, "expected a name, found '('");
	check_error("fn: a parameter without a type", "fn f(a) {}", 6, 1, "expected ':', found ')'");
	check_error("fn: parameters without a comma", "fn f(a : f32 b : f32) {}", 13, 1, "expected ')', found identifier");
	check_error("fn: a comma alone", "fn f(,) {}", 5, 1, "expected a name, found ','");
}

/* The blocks. */
static void
check_blocks(void)
{
	check_body("block: inside one another", "{} { { } }", "(block) (block (block))");
	check_body("block: empty statements", " ;; { ; } ;", "(block)");
	check_tree("block: attributes of a function's body", "fn f() @diagnostic(off, x) {}", "(fn f (block [diagnostic off x]))");
	check_tree("block: attributes after the result", "fn f() -> vec4f @diagnostic(off, x) {}", "(fn f (result vec4f) (block [diagnostic off x]))");
	check_error("block: not closed", "fn f() {", 8, 0, "expected '}', found end of the shader");
	check_error("block: not closed after a statement", "fn f() { break; ", 16, 0, "expected '}', found end of the shader");
}

/* if and switch. */
static void
check_selections(void)
{
	/* 9: if. */
	check_body("if: alone", "if a {}", "(if (branch a (block)))");
	check_body("if: with else", "if a {} else {}", "(if (branch a (block)) (branch - (block)))");
	check_body("if: with else ifs", "if a {} else if b {} else if c {} else {}", "(if (branch a (block)) (branch b (block)) (branch c (block)) (branch - (block)))");
	check_body("if: a condition in parentheses", "if (a) {}", "(if (branch a (block)))");
	check_body("if: attributes of the blocks", "if a @diagnostic(off, x) { b++; } else @diagnostic(off, y) {}", "(if (branch a (block (++ b) [diagnostic off x])) (branch - (block [diagnostic off y])))");
	check_refused_body("if: no condition", "if {}", "expected an expression, found '{'");
	check_refused_body("if: two names", "if a b {}", "expected '{', found identifier");
	check_refused_body("if: else without a block", "if a {} else b {}", "expected '{', found identifier");
	check_refused_body("if: else alone", "else {}", "expected a statement, found 'else'");
	check_refused_body("if: no block", "if a;", "expected '{', found ';'");

	/* 10: switch. */
	check_body("switch: cases", "switch x { case 1: {} default: {} }", "(switch x (block (case 1 (block)) (case default (block))))");
	check_body("switch: no ':'", "switch x { case 1 {} default {} }", "(switch x (block (case 1 (block)) (case default (block))))");
	check_body("switch: values with a last comma", "switch x { case 1, 2, {} }", "(switch x (block (case 1 2 (block))))");
	check_body("switch: a last comma before ':'", "switch x { case 1, 2,: {} }", "(switch x (block (case 1 2 (block))))");
	check_body("switch: default among values", "switch x { case 3, default {} }", "(switch x (block (case 3 default (block))))");
	check_body("switch: case default", "switch x { case default {} }", "(switch x (block (case default (block))))");
	check_body("switch: a comparison as a value", "switch x { case a<b: {} }", "(switch x (block (case (< a b) (block))))");
	check_body("switch: an expression as a value", "switch x { case 1 + 2: {} }", "(switch x (block (case (+ 1 2) (block))))");
	check_body("switch: attributes of the body", "switch x @diagnostic(off, a) { default {} }", "(switch x (block (case default (block)) [diagnostic off a]))");
	check_body("switch: attributes of a case's block", "switch x { case 1 @diagnostic(off, a) {} }", "(switch x (block (case 1 (block [diagnostic off a]))))");
	check_body("switch: statements in a case", "switch x { case 1: { a = 1; break; } }", "(switch x (block (case 1 (block (= a 1) (break)))))");
	check_refused_body("switch: no cases", "switch x {}", "expected a case, found '}'");
	check_refused_body("switch: a statement for a case", "switch x { a = 1; }", "expected a case, found identifier");
	check_refused_body("switch: case without a value", "switch x { case {} }", "expected an expression, found '{'");
	check_refused_body("switch: case with ':' alone", "switch x { case : {} }", "expected an expression, found ':'");
	check_refused_body("switch: a value after default", "switch x { default, 1 {} }", "expected '{', found ','");
	check_refused_body("switch: a ';' between cases", "switch x { case 1: {} ; }", "expected '}', found ';'");
	check_refused_body("switch: no expression", "switch { default {} }", "expected an expression, found '{'");
	check_refused_body("switch: no '{'", "switch x default {}", "expected '{', found 'default'");
	check_refused_body("switch: a case without a block", "switch x { case 1: x = 1; }", "expected '{', found identifier");
}

/* The loops, break if, and the short statements. */
static void
check_loops(void)
{
	/* 11: loop. */
	check_body("loop: empty", "loop {}", "(loop (block) -)");
	check_body("loop: with continuing", "loop { a++; continuing { b--; } }", "(loop (block (++ a)) (block (-- b)))");
	check_body("loop: attributes of both blocks", "loop @diagnostic(off, a) { continuing @diagnostic(off, b) {} }", "(loop (block [diagnostic off a]) (block [diagnostic off b]))");
	check_body("loop: a break inside", "loop { if a { break; } }", "(loop (block (if (branch a (block (break))))) -)");
	check_refused_body("loop: a statement after continuing", "loop { continuing {} break; }", "expected '}', found 'break'");
	check_refused_body("loop: a ';' after continuing", "loop { continuing {}; }", "expected '}', found ';'");
	check_refused_body("loop: continuing outside a loop", "continuing {}", "expected a statement, found 'continuing'");
	check_refused_body("loop: continuing in an if", "loop { if a { continuing {} } }", "expected a statement, found 'continuing'");
	check_refused_body("loop: continuing in continuing", "loop { continuing { continuing {} } }", "expected a statement, found 'continuing'");
	check_refused_body("loop: continuing in a block", "loop { { continuing {} } }", "expected a statement, found 'continuing'");
	check_refused_body("loop: no block", "loop;", "expected '{', found ';'");

	/* 12: break if. */
	check_body("break if: at the end of continuing", "loop { continuing { break if x > 1; } }", "(loop (block) (block (break-if (> x 1))))");
	check_body("break if: after statements", "loop { continuing { a++; break if a; } }", "(loop (block) (block (++ a) (break-if a)))");
	check_body("break if: a plain break in continuing", "loop { continuing { break; } }", "(loop (block) (block (break)))");
	check_refused_body("break if: in a loop's body", "loop { break if x; }", "expected ';', found 'if'");
	check_refused_body("break if: in a function", "break if x;", "expected ';', found 'if'");
	check_refused_body("break if: before a statement", "loop { continuing { break if a; x++; } }", "expected '}', found identifier");
	check_refused_body("break if: in an if inside continuing", "loop { continuing { if a { break if b; } } }", "expected ';', found 'if'");
	check_refused_body("break if: no ';'", "loop { continuing { break if a } }", "expected ';', found '}'");

	/* 13: for. */
	check_body("for: nothing", "for (;;) {}", "(for - - - (block))");
	check_body("for: a var, a condition and a step", "for (var i = 0; i < 4; i++) {}", "(for (var - i - 0) (< i 4) (++ i) (block))");
	check_body("for: an assignment and an addition", "for (i = 0; ; i += 2) {}", "(for (= i 0) - (+= i 2) (block))");
	check_body("for: calls", "for (f(); ; f()) {}", "(for (do (call f)) - (do (call f)) (block))");
	check_body("for: a let and a decrement", "for (let j = 0; j < 1; j--) {}", "(for (let j - 0) (< j 1) (-- j) (block))");
	check_body("for: a const", "for (const k = 0;;) {}", "(for (const k - 0) - - (block))");
	check_body("for: a templated var", "for (var<function> i : i32 = 0;;) {}", "(for (var (function) i i32 0) - - (block))");
	check_body("for: discards", "for (_ = a; ; _ = b) {}", "(for (= _ a) - (= _ b) (block))");
	check_refused_body("for: a declaration as the update", "for (;; var x) {}", "expected a statement, found 'var'");
	check_refused_body("for: return as the start", "for (return;;) {}", "expected a statement, found 'return'");
	check_refused_body("for: override as the start", "for (override x = 1;;) {}", "expected a statement, found 'override'");
	check_refused_body("for: one ';'", "for (;) {}", "expected ';', found ')'");
	check_refused_body("for: no block", "for (;;) x = 1;", "expected '{', found identifier");
	check_refused_body("for: two starts", "for (i = 0, j = 0;;) {}", "expected ';', found ','");
	check_refused_body("for: a name as the update", "for (;; a) {}", "expected an assignment, found ')'");
	check_refused_body("for: no parentheses", "for ;; {}", "expected '(', found ';'");

	/* 14: while and the short statements. */
	check_body("while: a condition", "while a < 4 { a++; }", "(while (< a 4) (block (++ a)))");
	check_body("statements: the short ones", "break; continue; discard; return; return x + 1; const_assert true;", "(break) (continue) (discard) (return -) (return (+ x 1)) (assert true)");
	check_body("statements: declarations", "var x : i32 = 1; let y = 2; const z = 3; var w;", "(var - x i32 1) (let y - 2) (const z - 3) (var - w - -)");
	check_body("statements: only ';'", ";;;", "");
	check_refused_body("statements: override", "override a = 1;", "expected a statement, found 'override'");
	check_refused_body("statements: return break", "return break;", "expected an expression, found 'break'");
	check_refused_body("statements: break without ';'", "break ", "expected ';', found '}'");
	check_refused_body("statements: a function inside", "fn a() {}", "expected a statement, found 'fn'");
	check_refused_body("statements: a structure inside", "struct S {}", "expected a statement, found 'struct'");
	check_refused_body("statements: an alias inside", "alias a = i32;", "expected a statement, found 'alias'");
	check_refused_body("statements: a directive inside", "enable f16;", "expected a statement, found 'enable'");
	check_refused_body("statements: let without a value", "let a;", "expected '=', found ';'");
	check_refused_body("statements: while without a condition", "while {}", "expected an expression, found '{'");
}

/* Assignments, steps and calls. */
static void
check_assignments(void)
{
	char deep[512];
	size_t index;

	/* 15: assignments. */
	check_body("assign: plain", "a = b;", "(= a b)");
	check_body("assign: compound, each one", "a += 1; a -= 1; a *= 1; a /= 1; a %= 1; a &= 1; a |= 1; a ^= 1; a <<= 1; a >>= 1;",
	    "(+= a 1) (-= a 1) (*= a 1) (/= a 1) (%= a 1) (&= a 1) (|= a 1) (^= a 1) (<<= a 1) (>>= a 1)");
	check_body("assign: discard", "_ = a;", "(= _ a)");
	check_body("assign: a member and an element", "a.x = 1; a[1] = 2; a.b[c].d = 1;", "(= (. a x) 1) (= ([] a 1) 2) (= (. ([] (. a b) c) d) 1)");
	check_body("assign: through pointers", "*p = 1; *p.x = 1; (*p).x = 1; &a = 1;", "(= (* p) 1) (= (* (. p x)) 1) (= (. (* p) x) 1) (= (& a) 1)");
	check_body("assign: to calls and parentheses", "f(a).x = 1; f(a) = 1; (a) = 1;", "(= (. (call f a) x) 1) (= (call f a) 1) (= a 1)");
	check_body("assign: a comparison on the right", "a = b == c; a=-b;", "(= a (== b c)) (= a (- b))");
	check_body("step: each form", "a++; a--; *p++; (a)++; a[0]--;", "(++ a) (-- a) (++ (* p)) (++ a) (-- ([] a 0))");
	check_error("assign: to a negation", "fn f() { -a = 1; }", 9, 2, "this cannot be assigned to");
	check_error("assign: to a sum", "fn f() { (a+b) = 1; }", 9, 5, "this cannot be assigned to");
	check_error("assign: to a number", "fn f() { 1 = a; }", 9, 1, "this cannot be assigned to");
	check_error("assign: to a truth value", "fn f() { true = 1; }", 9, 4, "this cannot be assigned to");
	check_error("assign: to a not", "fn f() { !a = 1; }", 9, 2, "this cannot be assigned to");
	check_error("assign: to two negations", "fn f() { --a = 1; }", 9, 3, "this cannot be assigned to");
	check_error("step: of a complement", "fn f() { ~a++; }", 9, 2, "this cannot be assigned to");
	check_error("step: of a comparison", "fn f() { (a < b)++; }", 9, 7, "this cannot be assigned to");
	check_error("assign: to a number through a pointer", "fn f() { *1 = 2; }", 9, 2, "this cannot be assigned to");
	check_error("statements: a negation alone", "fn f() { -a; }", 9, 1, "expected a statement, found '-'");
	check_error("statements: a negation in a sum", "fn f() { -a + 1 = 2; }", 9, 1, "expected a statement, found '-'");
	check_error("statements: a number alone", "fn f() { 1; }", 9, 1, "expected a statement, found integer literal");
	check_error("statements: a not alone", "fn f() { !a; }", 9, 1, "expected a statement, found '!'");
	check_error("statements: two negations alone", "fn f() { --a; }", 9, 2, "expected a statement, found '--'");
	check_refused_body("statements: a sign with nothing", "- ;", "expected an expression, found ';'");
	check_refused_body("statements: a prefix increment", "++a;", "expected a statement, found '++'");
	check_refused_body("assign: a compound discard", "_ += 1;", "expected '=', found '+='");
	check_refused_body("assign: a discard in parentheses", "(_) = 1;", "expected an expression, found '_'");
	check_refused_body("step: of the discard", "_++;", "expected '=', found '++'");
	check_refused_body("step: a split decrement", "a- -;", "expected an assignment, found '-'");
	check_refused_body("step: two", "a++ --;", "expected ';', found '--'");
	check_refused_body("step: in parentheses", "(a++)--;", "expected ')', found '++'");
	check_refused_body("step: then an assignment", "a++ = 1;", "expected ';', found '='");
	check_refused_body("assign: chained", "a = b = c;", "expected ';', found '='");

	/* A deep sign before a statement is refused once, for its depth. */
	memcpy(deep, "fn f() {", 8);
	for (index = 0; index < 129; index++)
		deep[8 + index] = '-';
	memcpy(deep + 8 + 129, "a = 1; }", 9);
	check_error("assign: a deep sign", deep, 136, 1, "the expression is nested more than 128 deep");

	/* 16: calls. */
	check_body("call: alone", "f();", "(do (call f))");
	check_body("call: with arguments", "f(1, 2);", "(do (call f 1 2))");
	check_body("call: templated", "vec2<f32>(1);", "(do (call (tmpl vec2 f32) 1))");
	check_refused_body("call: in parentheses", "(f());", "expected an assignment, found ';'");
	check_refused_body("call: a member of it", "f().x;", "expected an assignment, found ';'");
	check_refused_body("call: a name alone", "a;", "expected an assignment, found ';'");
	check_refused_body("call: a sum alone", "a + 1;", "expected an assignment, found '+'");
	check_refused_body("call: through a pointer", "*f();", "expected an assignment, found ';'");
	check_refused_body("call: of a member", "a.b(c);", "expected an assignment, found '('");
}

/* The remaining examples of the grammar: conditions around parentheses and templates. */
static void
check_grammar_examples(void)
{
	check_body("grammar: a condition that begins with '('", "if (a) + b > c {}", "(if (branch (> (+ a b) c) (block)))");
	check_body("grammar: a comparison that is no template", "if a<b {}", "(if (branch (< a b) (block)))");
	check_body("grammar: a comparison in a for", "for (; i<4; i++) {}", "(for - (< i 4) (++ i) (block))");
	check_tree("grammar: attributes of a result, then the body", "fn f() -> @location(0) vec4f {}", "(fn f (result vec4f [location 0]) (block))");
	check_error("grammar: a statement outside a function", "if x {}", 0, 2, "expected a declaration, found 'if'");
	check_error("grammar: an assignment outside a function", "x = 1;", 0, 1, "expected a declaration, found identifier");
}

/* The comparisons that look like templates, inside statements. */
static void
check_template_statements(void)
{
	check_body("template: if", "if (n)<=0 { }", "(if (branch (<= n 0) (block)))");
	check_body("template: while", "while (n)<=m { }", "(while (<= n m) (block))");
	check_body("template: for", "for (var i = 0; (i)<=9; i++) { }", "(for (var - i - 0) (<= i 9) (++ i) (block))");
	check_body("template: switch", "switch (a)<<b { default { } }", "(switch (<< a b) (block (case default (block))))");
	check_body("template: a shift assignment", "(a)<<=b;", "(<<= a b)");
	check_body("template: an index", "a[(i)<=0] = 1;", "(= ([] a (<= i 0)) 1)");
	check_body("template: a call", "x = f(i<n, (x)<=0);", "(= x (call f (< i n) (<= x 0)))");
	check_body("template: return", "return (x)<=0;", "(return (<= x 0))");
	check_body("template: else if", "if a<b { } else if c>d { }", "(if (branch (< a b) (block)) (branch (> c d) (block)))");
}

/* The functions of a tree, and the statements in its blocks (a switch's cases are not statements). */
static void
count_tree(
	const struct wgsl_module *module,
	long *functions,
	long *statements)
{
	const struct wgsl_node *node;
	uint32_t index;
	uint32_t child;

	*functions = 0;
	*statements = 0;
	for (index = 1; index < module->node_count; index++) {
		node = &module->nodes[index];
		if (node->kind == WGSL_NODE_FUNCTION)
			(*functions)++;
		if (node->kind != WGSL_NODE_BLOCK)
			continue;
		for (child = node->a; child != 0; child = module->nodes[child].next) {
			if (module->nodes[child].kind != WGSL_NODE_CASE)
				(*statements)++;
		}
	}
}

/* Checks that a whole shader is read, with the functions and statements counted by hand. */
static void
check_shader(
	const char *label,
	const char *source,
	long functions,
	long statements)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	char text[128];
	long found_functions;
	long found_statements;
	int status;
	int right;

	module = NULL;
	status = read_copy(source, strlen(source), &module, &error);
	snprintf(text, sizeof(text), "shader: %s", label);
	if (status != 0) {
		printf("  refused: %u %u %s\n", (unsigned)error.offset, (unsigned)error.length, error.text);
		check(text, 0);
		return;
	}
	count_tree(module, &found_functions, &found_statements);
	wgsl_module_free(module);
	right = 0;
	if (found_functions == functions && found_statements == statements)
		right = 1;
	if (right == 0)
		printf("  %ld functions, %ld statements\n", found_functions, found_statements);
	check(text, right);
}

/* Six whole shaders. */
static void
check_shaders(void)
{
	size_t index;

	for (index = 0; index < sizeof(shaders) / sizeof(shaders[0]); index++)
		check_shader(shaders[index].name, shaders[index].source, shaders[index].functions, shaders[index].statements);
}

/* Checks that a source is read when text is NULL, else refused with it. */
static void
check_source(
	const char *label,
	const char *source,
	const char *text)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	int status;
	int right;

	module = NULL;
	status = read_copy(source, strlen(source), &module, &error);
	right = 0;
	if (text == NULL && status == 0)
		right = 1;
	if (text != NULL)
		right = refused_with(status, &error, text);
	if (right == 0 && status == EINVAL)
		printf("  refused: %u %u %s\n", (unsigned)error.offset, (unsigned)error.length, error.text);
	check(label, right);
	wgsl_module_free(module);
}

/* Checks prefix, count copies of unit and suffix, as check_source does. */
static void
check_limit(
	const char *label,
	const char *prefix,
	const char *unit,
	const char *suffix,
	size_t count,
	const char *text)
{
	char *source;
	size_t length;

	source = repeated(prefix, unit, suffix, count, &length);
	check_source(label, source, text);
	free(source);
}

/* Both sides of the limits of blocks, members, parameters, case values and else ifs. */
static void
check_statement_limits(void)
{
	static const char deep[] = "the statements are nested more than 127 deep";
	static const struct {
		const char *name;
		const char *open;
		const char *close;
		size_t blocks;
	} nests[] = {
		{ "blocks", "{", "}", 1 },
		{ "ifs", "if a {", "}", 1 },
		{ "loops", "loop {", "}", 1 },
		{ "continuing blocks", "loop { continuing {", "} }", 2 },
		{ "switches", "switch a { default {", "} }", 1 },
		{ "whiles", "while a {", "}", 1 },
		{ "fors", "for (;;) {", "}", 1 }
	};
	char *open;
	char *close;
	char *source;
	char label[128];
	size_t kind;
	size_t count;
	size_t limit;
	size_t open_length;
	size_t close_length;
	size_t length;

	/* The function's body is one block, so 126 more may be inside it. */
	for (kind = 0; kind < sizeof(nests) / sizeof(nests[0]); kind++) {
		limit = 126U / nests[kind].blocks;
		for (count = limit; count <= limit + 1U; count++) {
			open = repeated("fn f() {", nests[kind].open, "", count, &open_length);
			close = repeated("", nests[kind].close, "}", count, &close_length);
			source = malloc(open_length + close_length + 1U);
			if (source == NULL)
				exit(2);
			memcpy(source, open, open_length);
			memcpy(source + open_length, close, close_length + 1U);
			snprintf(label, sizeof(label), "limit: %zu %s", count, nests[kind].name);
			if (count == limit)
				check_source(label, source, NULL);
			else
				check_source(label, source, deep);
			free(source);
			free(close);
			free(open);
		}
	}

	/* 1023 members, and 1024. */
	check_limit("limit: 1023 members", "struct S {", "a:i32,", "}", 1023, NULL);
	check_limit("limit: 1024 members", "struct S {", "a:i32,", "}", 1024, "a structure cannot have more than 1023 members");
	source = repeated("struct S {", "a:i32,", "}", 1024, &length);
	check_error("limit: the 1024th member's place", source, 6148, 1, "a structure cannot have more than 1023 members");
	free(source);

	/* 255 parameters, and 256. */
	check_limit("limit: 255 parameters", "fn f(", "a:i32,", ") {}", 255, NULL);
	source = repeated("fn f(", "a:i32,", ") {}", 256, &length);
	check_error("limit: 256 parameters", source, 1535, 1, "a function cannot have more than 255 parameters");
	free(source);

	/* 1023 case values in one clause or many, default counted, and 1024. */
	check_limit("limit: 1023 case values in one clause", "fn f() { switch x { case ", "1,", " {} } }", 1023, NULL);
	check_limit("limit: 1024 case values in one clause", "fn f() { switch x { case ", "1,", " {} } }", 1024, "a switch cannot have more than 1023 case values");
	check_limit("limit: 1023 case clauses", "fn f() { switch x {", " case 1 {}", " } }", 1023, NULL);
	check_limit("limit: 1024 case clauses", "fn f() { switch x {", " case 1 {}", " } }", 1024, "a switch cannot have more than 1023 case values");
	check_limit("limit: 1022 values and default", "fn f() { switch x { case ", "1,", " default {} } }", 1022, NULL);
	check_limit("limit: 1022 values, default and a default clause", "fn f() { switch x { case ", "1,", " default {} default {} } }", 1022,
	    "a switch cannot have more than 1023 case values");

	/* A long chain of else ifs is one list, not a deep tree. */
	check_limit("limit: 10000 else ifs", "fn f() { if a {}", " else if a {}", " }", 10000, NULL);
}

/* Checks the line, column, offset and length of the error of a source. */
static void
check_one_place(
	const char *label,
	const char *source,
	uint32_t line,
	uint32_t column,
	uint32_t units,
	uint32_t length,
	const char *text)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	struct wgsl_place place;
	size_t size;
	int status;
	int right;

	size = strlen(source);
	module = NULL;
	status = read_copy(source, size, &module, &error);
	right = refused_with(status, &error, text);
	if (status == EINVAL) {
		wgsl_place_of(source, size, error.offset, error.length, &place);
		if (place.line != line || place.column != column || place.offset != units || place.length != length)
			right = 0;
		if (right == 0)
			printf("  %u:%u at %u+%u %s\n", (unsigned)place.line, (unsigned)place.column, (unsigned)place.offset, (unsigned)place.length, error.text);
	}
	wgsl_module_free(module);
	check(label, right);
}

/* The places of errors, as a page counts them. */
static void
check_places(void)
{
	check_one_place("place: a missing operand", "const a = 1 +;", 1, 14, 13, 1, "expected an expression, found ';'");
	check_one_place("place: the end of the shader", "const a = 1", 1, 12, 11, 0, "expected ';', found end of the shader");
	check_one_place("place: after characters of several bytes", "/* \xf0\x9f\x98\x80\xc3\xa9 */\r\nconst b = (1;", 2, 13, 23, 1, "expected ')', found ';'");
	check_one_place("place: on the third line", "const a = 1;\n\n  const b = 2 +* ;", 3, 18, 31, 1, "expected an expression, found ';'");
	check_one_place("place: a keyword as a name", "alias a = i32;\nalias for = i32;", 2, 7, 21, 3, "expected a name, found 'for'");
	check_one_place("place: a name of characters", "const \xc3\xa9 = \xc3\xa9 +;", 1, 14, 13, 1, "expected an expression, found ';'");
	check_one_place("place: an operator of two bytes", "const a = 1 < 2 == 3;", 1, 17, 16, 2, "parentheses are needed before '=='");
	check_one_place("place: a late directive", "const a = 1;\nenable f16;", 2, 1, 13, 6, "a directive must come before every declaration");
	check_one_place("place: a split operator", "const a = 1 << 2--3;", 1, 17, 16, 2, "parentheses are needed before '--'");
}

/* The text of a token and the error of a node, as a later stage asks for them. */
static void
check_module_functions(void)
{
	static const char source[] = "const a = (1 + 22);";
	struct wgsl_module *module;
	struct wgsl_error error;
	const struct wgsl_node *declaration;
	const char *bytes;
	size_t length;
	int status;
	int right;
	int order;

	status = read_copy(source, strlen(source), &module, &error);
	if (status != 0) {
		check("functions: the source is read", 0);
		return;
	}

	/* The declaration covers from 'const' to ')', and its value from '(' to ')'. */
	declaration = &module->nodes[module->nodes[module->root].b];
	bytes = wgsl_module_text(module, declaration->token, &length);
	right = 0;
	if (length == 1 && bytes[0] == 'a')
		right = 1;
	check("functions: the text of a name", right);

	wgsl_module_error(module, declaration->c, "a test", &error);
	right = refused_with(EINVAL, &error, "a test");
	if (error.offset != 10 || error.length != 8)
		right = 0;
	check("functions: the error of a node covers its parentheses", right);

	wgsl_module_error(module, (uint32_t)(declaration - module->nodes), "a test", &error);
	right = 0;
	if (error.offset == 0 && error.length == 18)
		right = 1;
	check("functions: the error of a declaration ends before its semicolon", right);

	/* The source is a copy of its own, and a module of nothing may be freed. */
	length = strlen(source);
	order = memcmp(module->source, source, length);
	right = 0;
	if (module->length == length && order == 0)
		right = 1;
	check("functions: the module keeps its own source", right);
	wgsl_module_free(module);
	wgsl_module_free(NULL);
}

/* A source of open, count copies of unit, and close, in memory of its own. */
static char *
repeated(
	const char *open,
	const char *unit,
	const char *close,
	size_t count,
	size_t *length)
{
	char *source;
	char *at;
	size_t open_length;
	size_t unit_length;
	size_t close_length;
	size_t index;

	open_length = strlen(open);
	unit_length = strlen(unit);
	close_length = strlen(close);
	source = malloc(open_length + unit_length * count + close_length + 1U);
	if (source == NULL)
		exit(2);

	at = source;
	memcpy(at, open, open_length);
	at += open_length;
	for (index = 0; index < count; index++) {
		memcpy(at, unit, unit_length);
		at += unit_length;
	}
	memcpy(at, close, close_length);
	at += close_length;
	*at = '\0';
	*length = (size_t)(at - source);

	/* Succeeded: the caller owns the source. */
	return source;
}

/* The height of the value of the first declaration, 0 when the source was not read. */
static uint32_t
height_of_first_value(
	int status,
	const struct wgsl_module *module)
{
	uint32_t declaration;

	if (status != 0)
		return 0;
	declaration = module->nodes[module->root].b;

	/* Succeeded: the height. */
	return module->nodes[module->nodes[declaration].c].height;
}

/* The bounds of nesting and of height, on both sides. */
static void
check_bounds(void)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	char *source;
	char *middle;
	char label[128];
	size_t length;
	size_t middle_length;
	int status;
	int right;
	size_t count;
	static const struct {
		const char *name;
		const char *open;
		const char *close;
	} nestings[] = {
		{ "parentheses", "(", ")" },
		{ "unary operators", "-", "" },
		{ "calls", "f(", ")" },
		{ "indexes", "a[", "]" },
		{ "templates", "a<", ">" }
	};
	size_t kind;
	char *open;
	char *close;
	size_t open_length;
	size_t close_length;

	/* 128 levels of each are read and the 129th is refused. */
	for (kind = 0; kind < sizeof(nestings) / sizeof(nestings[0]); kind++) {
		for (count = 128; count <= 129; count++) {
			open = repeated("", nestings[kind].open, "", count, &open_length);
			close = repeated("", nestings[kind].close, "", count, &close_length);
			source = malloc(open_length + close_length + 32U);
			if (source == NULL)
				exit(2);
			sprintf(source, "const a = %sx%s;", open, close);
			module = NULL;
			status = read_copy(source, strlen(source), &module, &error);
			snprintf(label, sizeof(label), "rule 14: %zu %s", count, nestings[kind].name);
			right = refused_with(status, &error, "the expression is nested more than 128 deep");
			if (count == 128)
				right = status == 0;
			check(label, right);
			wgsl_module_free(module);
			free(source);
			free(close);
			free(open);
		}
	}

	/* A chain of 512 terms is 512 high and is read; one of 513 is not. */
	for (count = 512; count <= 513; count++) {
		source = repeated("const a = x", "+x", ";", count - 1U, &length);
		module = NULL;
		status = read_copy(source, length, &module, &error);
		snprintf(label, sizeof(label), "rule 15: a sum of %zu terms", count);
		right = refused_with(status, &error, "the expression has more than 512 steps in a row");
		if (count == 512)
			right = height_of_first_value(status, module) == 512;
		check(label, right);
		wgsl_module_free(module);
		free(source);
	}

	/* A chain of members is as high as its steps and the name they start from. */
	for (count = 511; count <= 512; count++) {
		source = repeated("const a = x", ".x", ";", count, &length);
		module = NULL;
		status = read_copy(source, length, &module, &error);
		snprintf(label, sizeof(label), "rule 15: %zu members, height %zu", count, count + 1U);
		right = refused_with(status, &error, "the expression has more than 512 steps in a row");
		if (count == 511)
			right = height_of_first_value(status, module) == 512;
		check(label, right);
		wgsl_module_free(module);
		free(source);
	}

	/* A list does not add to the height of what holds it beyond its highest element. */
	middle = repeated("x", "+x", "", 510, &middle_length);
	source = malloc(middle_length + 64U);
	if (source == NULL)
		exit(2);
	sprintf(source, "const a = f(1, %s);", middle);
	module = NULL;
	status = read_copy(source, strlen(source), &module, &error);
	check("rule 15: a call over 511 high is 512 high", status == 0);
	wgsl_module_free(module);
	sprintf(source, "const a = f(1, %s+x);", middle);
	module = NULL;
	status = read_copy(source, strlen(source), &module, &error);
	check("rule 15: a call over 512 high is too high", status == EINVAL);
	wgsl_module_free(module);
	free(source);
	free(middle);

	/* A list of many elements is not high. */
	source = repeated("const a = f(", "1,", ");", 5000, &length);
	module = NULL;
	status = read_copy(source, length, &module, &error);
	check("rule 15: a list of 5000 arguments is not high", status == 0);
	wgsl_module_free(module);
	free(source);
}

/* Reads the source of one large case. */
static void *
large_thread(
	void *argument)
{
	struct large *large;
	struct wgsl_module *module;

	large = argument;
	module = NULL;
	large->status = wgsl_module_read(large->source, large->length, &module, &large->error);
	wgsl_module_free(module);

	/* Succeeded: the thread ends. */
	return NULL;
}

/* One source of the largest size, read on a thread with a stack of 1 MiB. */
static void
large_one(
	const char *label,
	const char *prefix,
	const char *unit,
	int status,
	const char *text)
{
	large_with_end(label, prefix, unit, "", status, text);
}

/* One source of the largest size with an ending, read on a thread with a stack of 1 MiB. */
static void
large_with_end(
	const char *label,
	const char *prefix,
	const char *unit,
	const char *suffix,
	int status,
	const char *text)
{
	pthread_attr_t attributes;
	pthread_t thread;
	struct large large;
	struct timespec before;
	struct timespec after;
	char *source;
	size_t count;
	size_t length;
	double seconds;
	int right;
	int error;

	count = (WGSL_MAX_SOURCE - strlen(prefix) - strlen(suffix)) / strlen(unit);
	source = repeated(prefix, unit, suffix, count, &length);
	large.source = source;
	large.length = length;
	memset(&large.error, 0, sizeof(large.error));

	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 1024U * 1024U);
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = pthread_create(&thread, &attributes, large_thread, &large);
	if (error != 0)
		exit(2);
	pthread_join(thread, NULL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	pthread_attr_destroy(&attributes);

	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	right = 0;
	if (large.status == status && seconds <= LARGE_SECONDS)
		right = 1;
	if (right != 0 && text != NULL)
		right = refused_with(large.status, &large.error, text);
	if (right == 0)
		printf("  status %d %s, %.2f s\n", large.status, large.error.text, seconds);
	check(label, right);
	free(source);
}

/* Function bodies of the largest size, one construct over and over. */
static void
check_large_statements(void)
{
	static const char deep[] = "the statements are nested more than 127 deep";

	large_with_end("large: blocks", "fn f(){", "{", "", EINVAL, deep);
	large_with_end("large: ifs", "fn f(){", "if a{", "", EINVAL, deep);
	large_with_end("large: a chain of else ifs", "fn f(){", "if a{}else ", "{}}", 0, NULL);
	large_with_end("large: loops", "fn f(){", "loop{", "", EINVAL, deep);
	large_with_end("large: continuing blocks", "fn f(){", "loop{continuing{", "", EINVAL, deep);
	large_with_end("large: switches", "fn f(){", "switch a{default{", "", EINVAL, deep);
	large_with_end("large: assignments", "fn f(){", "a=1;", "}", EINVAL, "the shader has more than 524288 syntax nodes");
	large_with_end("large: attributes", "fn f(){", "@diagnostic(off,a)", "{}}", 0, NULL);
	large_with_end("large: empty statements", "fn f(){", ";", "}", 0, NULL);
}

/* Sources of the largest size. */
static void
check_large(void)
{
	large_one("large: parentheses", "const a=", "(", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: minus signs", "const a=", "-", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: not signs", "const a=", "!", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: double minus signs", "const a=", "--", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: additions", "const a=", "a+", EINVAL, "the expression has more than 512 steps in a row");
	large_one("large: members", "const a=", "a.", EINVAL, "the expression has more than 512 steps in a row");
	large_one("large: comparisons", "const a=", "a<", EINVAL, "parentheses are needed before '<'");
	large_one("large: calls", "const a=", "f(a,", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: indexes", "const a=", "a[", EINVAL, "the expression is nested more than 128 deep");
	large_one("large: declarations", "", "const a=1;", 0, NULL);
	large_one("rule 16: too many nodes", "const a=f(", "-1,", EINVAL, "the shader has more than 524288 syntax nodes");
}

/* Every byte of the source that uses everything, changed, and the source cut at every length. */
static void
check_damaged(void)
{
	static const unsigned char changes[] = { 0x00, 0xff };
	unsigned char *copy;
	size_t length;
	size_t position;
	size_t variant;
	unsigned char original;
	size_t cut;

	length = strlen(every_construct);
	copy = malloc(length);
	if (copy == NULL)
		exit(2);
	memcpy(copy, every_construct, length);

	/* The source itself is read. */
	LLVMFuzzerTestOneInput(copy, length);
	check("damaged: the source of every construct is read", wgsl_fuzz_accepted > 0);

	/* Each byte as 0, ff, one more and each bit turned over. */
	for (position = 0; position < length; position++) {
		original = copy[position];
		for (variant = 0; variant < sizeof(changes); variant++) {
			copy[position] = changes[variant];
			LLVMFuzzerTestOneInput(copy, length);
		}
		copy[position] = (unsigned char)(original + 1U);
		LLVMFuzzerTestOneInput(copy, length);
		for (variant = 0; variant < 8; variant++) {
			copy[position] = (unsigned char)(original ^ (1U << variant));
			LLVMFuzzerTestOneInput(copy, length);
		}
		copy[position] = original;
	}
	free(copy);

	/* Each length it can be cut at, in memory of exactly that size. */
	for (cut = 0; cut <= length; cut++) {
		copy = malloc(cut == 0 ? 1U : cut);
		if (copy == NULL)
			exit(2);
		memcpy(copy, every_construct, cut);
		LLVMFuzzerTestOneInput(copy, cut);
		free(copy);
	}
	check("damaged: every change and cut was survived", 1);
}

/* One to four changes of a source, each at a random place. */
static void
mutate(
	unsigned char *bytes,
	size_t *length,
	size_t capacity)
{
	static const char *const pieces[] = {
		"alias", "break", "case", "const", "const_assert", "continue", "continuing", "default", "diagnostic",
		"discard", "else", "enable", "false", "fn", "for", "if", "let", "loop", "override", "requires", "return",
		"struct", "switch", "true", "var", "while", "&", "&&", "->", "@", "/", "!", "[", "]", "{", "}", ":", ",",
		"=", "==", "!=", "<", "<=", "<<", ">", ">=", ">>", "%", "-", "--", ".", "+", "++", "|", "||", "(", ")",
		";", "*", "~", "^", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "_", " ", "a", "1",
		"1.0", "\xc3\xa9", "\xf0\x9f\x98\x80", "\xe2\x80\xa8"
	};
	uint32_t changes;
	uint32_t change;
	size_t position;
	size_t run;
	size_t piece_length;
	const char *piece;

	changes = 1U + random_below(4U);
	for (change = 0; change < changes; change++) {
		if (*length == 0)
			break;
		position = random_below((uint32_t)*length);
		run = 1U + random_below(16U);
		if (run > *length - position)
			run = *length - position;

		/* Each change has one of five shapes. */
		switch (random_below(5U)) {
		case 0:
			memmove(bytes + position, bytes + position + run, *length - position - run);
			*length -= run;
			break;
		case 1:
			if (*length + run > capacity)
				break;
			memmove(bytes + position + run, bytes + position, *length - position);
			*length += run;
			break;
		case 2:
			piece = pieces[random_below((uint32_t)(sizeof(pieces) / sizeof(pieces[0])))];
			piece_length = strlen(piece);
			if (*length + piece_length > capacity)
				break;
			memmove(bytes + position + piece_length, bytes + position, *length - position);
			memcpy(bytes + position, piece, piece_length);
			*length += piece_length;
			break;
		case 3:
			bytes[position] = (unsigned char)random_below(256U);
			break;
		default:
			*length = position;
			break;
		}
	}
}

/* Random mutations of the source of every construct and the table's sources. */
static void
check_mutations(
	long runs)
{
	unsigned char bytes[MUTATION_SIZE];
	unsigned char *copy;
	char table[128];
	size_t length;
	long run;
	long accepted;
	long refused;
	uint32_t chosen;
	uint32_t sources;
	uint32_t values;
	uint32_t whole;
	uint32_t bodies;

	accepted = wgsl_fuzz_accepted;
	refused = wgsl_fuzz_refused;
	values = (uint32_t)(sizeof(template_values) / sizeof(template_values[0]));
	whole = (uint32_t)(sizeof(shaders) / sizeof(shaders[0]));
	bodies = (uint32_t)(sizeof(statement_values) / sizeof(statement_values[0]));
	sources = 1U + values + whole + bodies;
	for (run = 0; run < runs; run++) {
		chosen = random_below(sources);
		if (chosen == 0) {
			length = strlen(every_construct);
			memcpy(bytes, every_construct, length);
		} else if (chosen <= values) {
			snprintf(table, sizeof(table), "const v = %s;", template_values[chosen - 1U]);
			length = strlen(table);
			memcpy(bytes, table, length);
		} else if (chosen <= values + whole) {
			length = strlen(shaders[chosen - 1U - values].source);
			memcpy(bytes, shaders[chosen - 1U - values].source, length);
		} else {
			length = strlen(statement_values[chosen - 1U - values - whole]);
			memcpy(bytes, statement_values[chosen - 1U - values - whole], length);
		}
		mutate(bytes, &length, sizeof(bytes));

		copy = malloc(length == 0 ? 1U : length);
		if (copy == NULL)
			exit(2);
		memcpy(copy, bytes, length);
		LLVMFuzzerTestOneInput(copy, length);
		free(copy);
	}

	accepted = wgsl_fuzz_accepted - accepted;
	refused = wgsl_fuzz_refused - refused;
	printf("  %ld accepted, %ld refused of %ld mutations\n", accepted, refused, runs);
	check("mutations: at least 1% are accepted", accepted * 100 >= runs);
	check("mutations: at least 1% are refused", refused * 100 >= runs);
}

/* Each allocation in turn fails, and nothing is kept. */
static void
check_memory_failure(
	const char *label,
	const char *source)
{
	struct wgsl_module *const untouched = (struct wgsl_module *)&failures;
	struct wgsl_module *module;
	struct wgsl_error error;
	char text[128];
	size_t length;
	long which;
	int status;
	int wrong;

	/* Fails the first, then the second, and so on, until the read succeeds. */
	length = strlen(source);
	wrong = 0;
	for (which = 1; which < 10000; which++) {
		module = untouched;
		allocation_countdown = which;
		status = wgsl_module_read(source, length, &module, &error);
		allocation_countdown = 0;
		if (status == 0)
			break;
		if (status != ENOMEM || module != untouched)
			wrong++;
	}

	printf("  %ld allocations\n", which - 1);
	snprintf(text, sizeof(text), "rule 17: every failure is ENOMEM and leaves the module (%s)", label);
	check(text, wrong == 0);
	snprintf(text, sizeof(text), "rule 17: the read succeeds once nothing fails (%s)", label);
	check(text, status == 0 && which > 5);
	if (status == 0)
		wgsl_module_free(module);
}
