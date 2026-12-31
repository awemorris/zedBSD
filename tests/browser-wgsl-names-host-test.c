/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WGSL name resolution (libbrowser/wgsl/): each rule of scopes and
 * declarations with a source that keeps it and one that breaks it, what the
 * names denote and the order of the declarations, the place and the text of
 * errors and which of several is told, the table of predeclared names, large
 * sources on a 1 MiB stack, the failure of each allocation and mutated
 * sources.
 *
 * Every expected resolution, order and place below is written by hand from the
 * language's rules, not taken from a run of the code.
 *
 * A resolution is written as name=K for each name of the source in the order
 * of its tokens: K is the number of the declaration it denotes among the
 * declarations of that spelling (of the module, of a parameter or inside a
 * function) counted by token, or 0 for a predeclared object.  The order is
 * the names of the module's declarations, a const_assert written as "assert".
 */

#include "wgsl/names.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest resolution or order a check writes. */
#define TEXT_SIZE	8192U

/* The most seconds one large source may take, under the sanitizers. */
#define LARGE_SECONDS	5.0

/* The runs of the random mutation check. */
#define MUTATIONS	100000L

/* The most bytes a mutated source may grow to. */
#define MUTATION_SIZE	8192U

/* The most bytes a large source may have, and the room of the buffer it is made in. */
#define LARGE_SIZE	(1024U * 1024U)

/* A text being written. */
struct text {
	char bytes[TEXT_SIZE];
	size_t length;
};

/* A large source being made. */
struct builder {
	char *bytes;
	size_t length;
};

/* One large source and what is wanted of it, for the thread that reads it. */
struct large {
	const char *source;
	size_t length;
	int status;
	struct wgsl_error error;
	uint32_t order_count;
};

/* One row of the expected table of predeclared names. */
struct expected_number {
	uint32_t number;
	const char *name;
};

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

/* The counts the fuzz function keeps of its runs. */
extern long wgsl_names_fuzz_unparsed;
extern long wgsl_names_fuzz_refused;
extern long wgsl_names_fuzz_accepted;

/* The state of the random numbers of the mutation check. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

/* A source that uses every construct the names are resolved in, and resolves. */
static const char every_construct[] =
	"requires readonly_and_readwrite_storage_textures, pointer_composite_access,;\n"
	"diagnostic(off, derivative_uniformity);\n"
	"alias V = vec4<f32>;\n"
	"alias A = array<array<i32, count>, 4,>;\n"
	"const count = 2;\n"
	"const b : i32 = -count--1;\n"
	"override c : f32;\n"
	"var<private> e : bool = !true || false;\n"
	"var<storage, read_write> f : array<V>;\n"
	"const h = vec2<i32>(1, b);\n"
	"const_assert b <= count;\n"
	"@group(0) @binding(0) var<uniform> u : S;\n"
	"struct S { @align(16) a : f32, @size(16) @location(0) @interpolate(flat, either) b : vec4<f32>, }\n"
	"@vertex fn v(@builtin(position) p : vec4<f32>, x : A) -> @location(0) @invariant vec4<f32> @diagnostic(info, z) {\n"
	"\tvar i : i32 = 0; let a = 1; const d = 2; const_assert true;\n"
	"\ti = a; i += d; _ = p; take(a); g(&i);\n"
	"\tif a < 1 { let a = a; _ = a; } else if a < 2 { var i = i; _ = i; } else { return p; }\n"
	"\tswitch i { case 1, count, default: { let q = i; _ = q; break; } case 3 { continue; } }\n"
	"\tloop { var k = i; i++; continuing { var k = k; k--; break if k > d; } }\n"
	"\tfor (var j = 0; j < count; j++) { let w = j; _ = w; }\n"
	"\twhile i < 1 { let w = i; _ = w; }\n"
	"\t{ let p = i; _ = p; }\n"
	"\treturn p;\n"
	"}\n"
	"fn take(a : i32) {}\n"
	"fn g(p : ptr<function, i32>) {}\n"
	"@compute @workgroup_size(count, count, 1) @must_use fn m() {}\n";

/* A small shader with several scopes, the seed of mutations. */
static const char seed_shader[] =
	"struct Camera { view : mat4x4<f32>, eye : vec3<f32>, }\n"
	"@group(0) @binding(0) var<uniform> camera : Camera;\n"
	"const size : u32 = 64u;\n"
	"override passes : u32 = size;\n"
	"var<workgroup> scratch : array<u32, 64>;\n"
	"fn clamped(index : u32) -> u32 { var value = index; while value >= size { value -= size; } return value; }\n"
	"@compute @workgroup_size(1) fn run(@builtin(local_invocation_index) local : u32) {\n"
	"\tfor (var round : u32 = 0u; round < passes; round++) {\n"
	"\t\tlet start = clamped(round);\n"
	"\t\tif local % 2u == start { scratch[local] = camera.eye.x; }\n"
	"\t\tloop { let start = local; continuing { break if start > 1u; } }\n"
	"\t}\n"
	"}\n";

/* The tables of predeclared names, by kind, written from the language. */
static const char *const expected_types[] = {
	"bool", "f32", "i32", "u32", "sampler", "sampler_comparison", "texture_external", "texture_depth_2d",
	"texture_depth_2d_array", "texture_depth_cube", "texture_depth_cube_array", "texture_depth_multisampled_2d",
	"f16"
};

static const char *const expected_generators[] = {
	"array", "atomic", "ptr", "vec2", "vec3", "vec4", "mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4",
	"mat4x2", "mat4x3", "mat4x4", "texture_1d", "texture_2d", "texture_2d_array", "texture_3d", "texture_cube",
	"texture_cube_array", "texture_multisampled_2d", "texture_storage_1d", "texture_storage_2d",
	"texture_storage_2d_array", "texture_storage_3d", "buffer"
};

static const char *const expected_aliases[] = {
	"vec2i", "vec3i", "vec4i", "vec2u", "vec3u", "vec4u", "vec2f", "vec3f", "vec4f", "mat2x2f", "mat2x3f",
	"mat2x4f", "mat3x2f", "mat3x3f", "mat3x4f", "mat4x2f", "mat4x3f", "mat4x4f", "vec2h", "vec3h", "vec4h",
	"mat2x2h", "mat2x3h", "mat2x4h", "mat3x2h", "mat3x3h", "mat3x4h", "mat4x2h", "mat4x3h", "mat4x4h"
};

static const char *const expected_spaces[] = { "function", "private", "workgroup", "uniform", "storage", "immediate" };

static const char *const expected_accesses[] = { "read", "write", "read_write" };

static const char *const expected_formats[] = {
	"rgba8unorm", "rgba8snorm", "rgba8uint", "rgba8sint", "rgba16unorm", "rgba16snorm", "rgba16uint",
	"rgba16sint", "rgba16float", "rg8unorm", "rg8snorm", "rg8uint", "rg8sint", "rg16unorm", "rg16snorm",
	"rg16uint", "rg16sint", "rg16float", "r32uint", "r32sint", "r32float", "rg32uint", "rg32sint", "rg32float",
	"rgba32uint", "rgba32sint", "rgba32float", "bgra8unorm", "r8unorm", "r8snorm", "r8uint", "r8sint",
	"r16unorm", "r16snorm", "r16uint", "r16sint", "r16float", "rgb10a2unorm", "rgb10a2uint", "rg11b10ufloat"
};

static const char *const expected_functions[] = {
	"bitcast", "all", "any", "select", "arrayLength", "abs", "acos", "acosh", "asin", "asinh", "atan", "atanh",
	"atan2", "ceil", "clamp", "cos", "cosh", "countLeadingZeros", "countOneBits", "countTrailingZeros", "cross",
	"degrees", "determinant", "distance", "dot", "dot4U8Packed", "dot4I8Packed", "exp", "exp2", "extractBits",
	"faceForward", "firstLeadingBit", "firstTrailingBit", "floor", "fma", "fract", "frexp", "insertBits",
	"inverseSqrt", "ldexp", "length", "log", "log2", "max", "min", "mix", "modf", "normalize", "pow",
	"quantizeToF16", "radians", "reflect", "refract", "reverseBits", "round", "saturate", "sign", "sin", "sinh",
	"smoothstep", "sqrt", "step", "tan", "tanh", "transpose", "trunc", "dpdx", "dpdxCoarse", "dpdxFine", "dpdy",
	"dpdyCoarse", "dpdyFine", "fwidth", "fwidthCoarse", "fwidthFine", "textureDimensions", "textureGather",
	"textureGatherCompare", "textureLoad", "textureNumLayers", "textureNumLevels", "textureNumSamples",
	"textureSample", "textureSampleBias", "textureSampleCompare", "textureSampleCompareLevel",
	"textureSampleGrad", "textureSampleLevel", "textureSampleBaseClampToEdge", "textureStore", "atomicLoad",
	"atomicStore", "atomicAdd", "atomicSub", "atomicMax", "atomicMin", "atomicAnd", "atomicOr", "atomicXor",
	"atomicExchange", "atomicCompareExchangeWeak", "pack4x8snorm", "pack4x8unorm", "pack4xI8", "pack4xU8",
	"pack4xI8Clamp", "pack4xU8Clamp", "pack2x16snorm", "pack2x16unorm", "pack2x16float", "unpack4x8snorm",
	"unpack4x8unorm", "unpack4xI8", "unpack4xU8", "unpack2x16snorm", "unpack2x16unorm", "unpack2x16float",
	"storageBarrier", "textureBarrier", "workgroupBarrier", "workgroupUniformLoad", "subgroupAdd",
	"subgroupAll", "subgroupAnd", "subgroupAny", "subgroupBallot", "subgroupBroadcast",
	"subgroupBroadcastFirst", "subgroupElect", "subgroupExclusiveAdd", "subgroupExclusiveMul",
	"subgroupInclusiveAdd", "subgroupInclusiveMul", "subgroupMax", "subgroupMin", "subgroupMul", "subgroupOr",
	"subgroupShuffle", "subgroupShuffleDown", "subgroupShuffleUp", "subgroupShuffleXor", "subgroupXor",
	"quadBroadcast", "quadSwapDiagonal", "quadSwapX", "quadSwapY", "atomicStoreMin", "atomicStoreMax",
	"bufferView", "bufferArrayView", "bufferLength"
};

/* Rows of each group whose numbers are checked against their names. */
static const struct expected_number expected_numbers[] = {
	{ WGSL_NAME_BOOL, "bool" }, { WGSL_NAME_F32, "f32" }, { WGSL_NAME_U32, "u32" },
	{ WGSL_NAME_TEXTURE_DEPTH_MULTISAMPLED_2D, "texture_depth_multisampled_2d" }, { WGSL_NAME_F16, "f16" },
	{ WGSL_NAME_ARRAY, "array" }, { WGSL_NAME_MAT4X4, "mat4x4" }, { WGSL_NAME_TEXTURE_1D, "texture_1d" },
	{ WGSL_NAME_TEXTURE_STORAGE_3D, "texture_storage_3d" }, { WGSL_NAME_BUFFER, "buffer" },
	{ WGSL_NAME_VEC2I, "vec2i" }, { WGSL_NAME_MAT4X4F, "mat4x4f" }, { WGSL_NAME_VEC2H, "vec2h" },
	{ WGSL_NAME_MAT4X4H, "mat4x4h" }, { WGSL_NAME_FUNCTION, "function" }, { WGSL_NAME_IMMEDIATE, "immediate" },
	{ WGSL_NAME_READ, "read" }, { WGSL_NAME_READ_WRITE, "read_write" }, { WGSL_NAME_RGBA8UNORM, "rgba8unorm" },
	{ WGSL_NAME_BGRA8UNORM, "bgra8unorm" }, { WGSL_NAME_RGBA16UNORM, "rgba16unorm" },
	{ WGSL_NAME_RG11B10UFLOAT, "rg11b10ufloat" }, { WGSL_NAME_BITCAST, "bitcast" },
	{ WGSL_NAME_ARRAY_LENGTH, "arrayLength" }, { WGSL_NAME_ABS, "abs" }, { WGSL_NAME_TRUNC, "trunc" },
	{ WGSL_NAME_DPDX, "dpdx" }, { WGSL_NAME_FWIDTH_FINE, "fwidthFine" },
	{ WGSL_NAME_TEXTURE_DIMENSIONS, "textureDimensions" }, { WGSL_NAME_TEXTURE_STORE, "textureStore" },
	{ WGSL_NAME_ATOMIC_LOAD, "atomicLoad" }, { WGSL_NAME_ATOMIC_COMPARE_EXCHANGE_WEAK, "atomicCompareExchangeWeak" },
	{ WGSL_NAME_PACK4X8SNORM, "pack4x8snorm" }, { WGSL_NAME_UNPACK2X16FLOAT, "unpack2x16float" },
	{ WGSL_NAME_STORAGE_BARRIER, "storageBarrier" }, { WGSL_NAME_WORKGROUP_UNIFORM_LOAD, "workgroupUniformLoad" },
	{ WGSL_NAME_SUBGROUP_ADD, "subgroupAdd" }, { WGSL_NAME_QUAD_SWAP_Y, "quadSwapY" },
	{ WGSL_NAME_ATOMIC_STORE_MIN, "atomicStoreMin" }, { WGSL_NAME_BUFFER_VIEW, "bufferView" },
	{ WGSL_NAME_BUFFER_LENGTH, "bufferLength" }
};

static void check(int condition, const char *what, const char *detail);
static void text_add(struct text *text, const char *bytes, size_t length);
static void text_put(struct text *text, const char *string);
static struct wgsl_module *read_source(const char *label, const char *source, size_t length);
static int is_declaration(uint16_t kind);
static void write_resolution(struct text *text, const struct wgsl_module *module, const struct wgsl_names *names);
static void write_order(struct text *text, const struct wgsl_module *module, const struct wgsl_names *names);
static void check_names(const char *label, const char *source, const char *resolution, const char *order);
static void check_error(const char *label, const char *source, uint32_t offset, uint32_t length, const char *wanted);
static void check_accepted(const char *label, const char *source);
static void check_rules(void);
static void check_resolutions(void);
static void check_errors(void);
static void check_order_of_errors(void);
static void check_table(void);
static void check_table_group(const char *const *names, size_t count, int kind, size_t *found);
static void check_needs(void);
static void check_large(void);
static void check_large_source(const char *label, const struct builder *builder, int status);
static void *large_thread(void *argument);
static void build(struct builder *builder, const char *format, ...);
static int build_room(const struct builder *builder, size_t needed);
static void check_memory_failure(const char *label, const char *source);
static void check_mutations(long times);
static uint32_t random_below(uint32_t bound);
static size_t mutate(unsigned char *bytes, size_t length);
static size_t mutate_name(unsigned char *bytes, size_t length);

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

	/* Each rule, then the table of names, the large sources, the failures and the mutations. */
	check_rules();
	check_resolutions();
	check_errors();
	check_order_of_errors();
	check_table();
	check_needs();
	check_large();
	check_memory_failure("every construct", every_construct);
	check_memory_failure("a small shader", seed_shader);
	check_mutations(MUTATIONS * times);

	/* Reports how the checks went. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		printf("browser-wgsl-names-host-test: FAIL\n");
		return 1;
	}
	printf("browser-wgsl-names-host-test: PASS\n");
	return 0;
}

/* The plain allocator the parser is compiled with. */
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

/* Counts and tells a check that does not hold. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	if (condition != 0)
		return;

	failures++;
	printf("FAIL: %s: %s\n", what, detail);
}

/* Adds bytes to a text, as many as fit. */
static void
text_add(
	struct text *text,
	const char *bytes,
	size_t length)
{
	/* The text keeps room for the NUL that ends it. */
	if (length > TEXT_SIZE - 1U - text->length)
		length = TEXT_SIZE - 1U - text->length;
	memcpy(text->bytes + text->length, bytes, length);
	text->length += length;
	text->bytes[text->length] = '\0';
}

/* Adds a string to a text. */
static void
text_put(
	struct text *text,
	const char *string)
{
	text_add(text, string, strlen(string));
}

/* Reads a source that must parse. */
static struct wgsl_module *
read_source(
	const char *label,
	const char *source,
	size_t length)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	int status;

	module = NULL;
	status = wgsl_module_read(source, length, &module, &error);
	if (status != 0) {
		check(0, label, source);
		printf("  the source does not parse: %s at %u\n", error.text, error.offset);
		return NULL;
	}

	/* Succeeded: the tree. */
	return module;
}

/* Whether a node declares a name a use can denote. */
static int
is_declaration(
	uint16_t kind)
{
	switch (kind) {
	case WGSL_NODE_ALIAS:
	case WGSL_NODE_CONST:
	case WGSL_NODE_OVERRIDE:
	case WGSL_NODE_LET:
	case WGSL_NODE_VAR:
	case WGSL_NODE_STRUCT:
	case WGSL_NODE_FUNCTION:
	case WGSL_NODE_PARAMETER:
		return 1;
	default:
		return 0;
	}
}

/* Writes name=K for each NAME in the order of the tokens. */
static void
write_resolution(
	struct text *text,
	const struct wgsl_module *module,
	const struct wgsl_names *names)
{
	const struct wgsl_node *node;
	const char *spelled;
	const char *other;
	uint32_t *by_token;
	uint32_t token;
	uint32_t index;
	uint32_t target;
	uint32_t count;
	char number[16];
	size_t length;
	size_t other_length;

	/* The NAME node of each token that is one. */
	by_token = calloc(module->token_count, sizeof(*by_token));
	for (index = 1U; index < module->node_count; index++) {
		if (module->nodes[index].kind == WGSL_NODE_NAME)
			by_token[module->nodes[index].token] = index;
	}

	/* Each name in turn, with the place of its declaration among those of the spelling. */
	for (token = 0; token < module->token_count; token++) {
		if (by_token[token] == 0)
			continue;
		spelled = wgsl_module_text(module, token, &length);
		target = names->targets[by_token[token]];
		count = 0;
		if ((target & WGSL_TARGET_PREDECLARED) == 0U) {
			for (index = 1U; index < module->node_count; index++) {
				node = &module->nodes[index];
				if (!is_declaration(node->kind) || node->token > module->nodes[target].token)
					continue;
				other = wgsl_module_text(module, node->token, &other_length);
				if (other_length == length && memcmp(other, spelled, length) == 0)
					count++;
			}
		}
		if (text->length != 0)
			text_put(text, " ");
		text_add(text, spelled, length);
		snprintf(number, sizeof(number), "=%u", count);
		text_put(text, number);
	}
	free(by_token);
}

/* Writes the names of the declarations in their order. */
static void
write_order(
	struct text *text,
	const struct wgsl_module *module,
	const struct wgsl_names *names)
{
	const struct wgsl_node *node;
	const char *spelled;
	uint32_t index;
	size_t length;

	for (index = 0; index < names->order_count; index++) {
		node = &module->nodes[names->order[index].node];
		if (text->length != 0)
			text_put(text, " ");
		if (node->kind == WGSL_NODE_CONST_ASSERT) {
			text_put(text, "assert");
			continue;
		}
		spelled = wgsl_module_text(module, node->token, &length);
		text_add(text, spelled, length);
	}
}

/* Checks what the names of a source denote and the order of its declarations. */
static void
check_names(
	const char *label,
	const char *source,
	const char *resolution,
	const char *order)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	static struct text written;
	static struct text ordered;
	int status;

	module = read_source(label, source, strlen(source));
	if (module == NULL)
		return;
	status = wgsl_names_resolve(module, &names, &error);
	if (status != 0) {
		check(0, label, source);
		printf("  refused: %s at %u\n", error.text, error.offset);
		wgsl_module_free(module);
		return;
	}

	/* The resolution and the order as text. */
	written.length = 0;
	written.bytes[0] = '\0';
	ordered.length = 0;
	ordered.bytes[0] = '\0';
	write_resolution(&written, module, &names);
	write_order(&ordered, module, &names);
	if (strcmp(written.bytes, resolution) != 0) {
		check(0, label, source);
		printf("  names  wanted '%s'\n  names  got    '%s'\n", resolution, written.bytes);
	}
	if (strcmp(ordered.bytes, order) != 0) {
		check(0, label, source);
		printf("  order  wanted '%s'\n  order  got    '%s'\n", order, ordered.bytes);
	}
	wgsl_names_free(&names);
	wgsl_module_free(module);
}

/* Checks that the names of a source are refused at a place with a text. */
static void
check_error(
	const char *label,
	const char *source,
	uint32_t offset,
	uint32_t length,
	const char *wanted)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	int status;

	module = read_source(label, source, strlen(source));
	if (module == NULL)
		return;
	memset(&error, 0, sizeof(error));
	status = wgsl_names_resolve(module, &names, &error);
	if (status != EINVAL) {
		check(0, label, source);
		printf("  wanted EINVAL '%s', got status %d\n", wanted, status);
		if (status == 0)
			wgsl_names_free(&names);
		wgsl_module_free(module);
		return;
	}
	if (error.offset != offset || error.length != length || strcmp(error.text, wanted) != 0) {
		check(0, label, source);
		printf("  wanted %u,%u '%s'\n  got    %u,%u '%s'\n", offset, length, wanted, error.offset, error.length, error.text);
	}
	check(names.symbols == NULL && names.targets == NULL && names.order == NULL && names.symbol_count == 0 && names.order_count == 0,
	      label, "a refusal holds nothing");
	wgsl_module_free(module);
}

/* Checks that the names of a source resolve. */
static void
check_accepted(
	const char *label,
	const char *source)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	int status;

	module = read_source(label, source, strlen(source));
	if (module == NULL)
		return;
	status = wgsl_names_resolve(module, &names, &error);
	if (status != 0) {
		check(0, label, source);
		printf("  refused: %s at %u\n", error.text, error.offset);
	} else {
		wgsl_names_free(&names);
	}
	wgsl_module_free(module);
}

/* One source that keeps and one that breaks each rule. */
static void
check_rules(void)
{
	/* 1: the module's declarations are seen everywhere, and one name once. */
	check_names("1 before", "fn f() { g(); } fn g() {}", "g=1", "g f");
	check_error("1 twice", "const a = 1; const a = 2;", 19, 1, "the name is already declared in this scope");

	/* 2: the predeclared names are seen without a declaration and can be hidden. */
	check_names("2 predeclared", "var<private> x: vec4<f32>;", "private=0 vec4=0 f32=0", "x");
	check_names("2 hidden by the module", "const f32 = 1; const a = f32;", "f32=1", "f32 a");
	check_names("2 hidden in a function", "fn f() { let i32 = 1; _ = i32; }", "i32=1", "f");
	check_names("2 hidden by a parameter", "fn f(u32: i32) { _ = u32; }", "i32=0 u32=1", "f");
	check_error("2 unknown", "const a = f33;", 10, 3, "this name is not declared");

	/* 3: parameters are seen by the body only; their types see the module. */
	check_names("3 body", "fn f(x: i32) -> i32 { return x; }", "i32=0 i32=0 x=1", "f");
	check_names("3 types see the module", "fn f(foo: foo) -> foo { return foo; } alias foo = i32;",
		    "foo=2 foo=2 foo=1 i32=0", "foo f");
	check_error("3 after", "fn f(x: i32) {} const a = x;", 26, 1, "this name is not declared");
	check_error("3 another type", "fn f(a: i32, b: array<i32, a>) {}", 27, 1, "this name is not declared");
	check_error("3 twice", "fn f(a: i32, a: i32) {}", 13, 1, "the name is already declared in this scope");

	/* 4: the body's own declarations end where the parameters do. */
	check_names("4 inner block", "fn f(x: i32) { { let x = 1; _ = x; } }", "i32=0 x=2", "f");
	check_error("4 body", "fn f(x: i32) { let x = 1; }", 19, 1, "the name is already declared in this scope");

	/* 5: a declaration is seen after its end, to the end of its block. */
	check_names("5 from outside", "const x = 5; fn f() { let x = x; }", "x=1", "x f");
	check_names("5 inner hides", "fn f() { let a = 1; { let a = 2; _ = a; } _ = a; }", "a=2 a=1", "f");
	check_error("5 after the block", "fn f() { { var b = 1; } _ = b; }", 28, 1, "this name is not declared");
	check_error("5 twice", "fn f() { let a = 1; let a = 2; }", 24, 1, "the name is already declared in this scope");
	check_error("5 itself", "fn f() { var v = v; }", 17, 1, "this name is not declared");

	/* 6: the initializer of a for is seen in the condition, the update and the body. */
	check_names("6 for", "fn f() { for (var i = 0; i < 4; i++) { _ = i; } }", "i=1 i=1 i=1", "f");
	check_names("6 body hides", "fn f() { for (var i = 0; i < 4; i++) { _ = i; var i = i; _ = i; } }",
		    "i=1 i=1 i=1 i=1 i=2", "f");
	check_names("6 body let", "fn f() { for (var i = 0; i < 4; i++) { let i = 1; } }", "i=1 i=1", "f");
	check_error("6 body twice", "fn f() { for (;;) { let i = 1; let i = 2; } }", 35, 1,
		    "the name is already declared in this scope");
	check_error("6 after", "fn f() { for (var i = 0; i < 4; i++) {} _ = i; }", 44, 1, "this name is not declared");
	check_error("6 itself", "fn f() { for (var i = i; ;) {} }", 22, 1, "this name is not declared");

	/* 7: the continuing block sees the body's declarations and hides them with its own. */
	check_names("7 break if", "fn f() { loop { continuing { let b = true; break if b; } } }", "b=1", "f");
	check_error("7 after", "fn f() { loop { continuing { let a = 1; } } _ = a; }", 48, 1, "this name is not declared");

	/* 8: a name nothing declares. */
	check_error("8 call", "fn f() { g(); }", 9, 1, "this name is not declared");

	/* 9: a module's declaration may not depend on itself, and a local name breaks no rule. */
	check_names("9 local", "const a = 1; fn f() { let a = a; }", "a=1", "a f");
	check_names("9 attribute", "@workgroup_size(n) @compute fn m() {} override n = 1;", "n=1", "n m");
	check_names("9 structure", "struct S { @size(s) a: i32 } const s = 4;", "s=1 i32=0", "s S");
	check_error("9 two", "fn a() { b(); } fn b() { a(); }", 25, 1, "the declaration depends on itself");

	/* 10: the order is that of dependence, then that written. */
	check_names("10 assert", "const_assert x; const x = true;", "x=1", "x assert");

	/* 11: no enable-extension is given. */
	check_names("11 diagnostic", "diagnostic(off, derivative_uniformity); const a = 1;", "", "a");
	check_error("11 known", "enable subgroups;", 7, 9, "the extension is not available");
	check_error("11 unknown", "enable foo;", 7, 3, "unknown extension");

	/* 12: four language features are given. */
	check_names("12 given",
		    "requires packed_4x8_integer_dot_product, pointer_composite_access; requires pointer_composite_access; const a = 1;",
		    "", "a");
	check_accepted("12 all four",
		       "requires readonly_and_readwrite_storage_textures, packed_4x8_integer_dot_product, unrestricted_pointer_parameters, pointer_composite_access;");
	check_error("12 not given", "requires pointer_composite_access, fragment_depth;", 35, 14, "the language feature is not available");
	check_error("12 unknown", "requires foo;", 9, 3, "unknown language feature");

	/* 13: a predeclared name that needs an extension, unless hidden. */
	check_names("13 hidden", "alias vec2h = i32; alias a = vec2h;", "i32=0 vec2h=1", "vec2h a");
	check_error("13 f16", "var<private> v: f16;", 16, 3, "the name needs the extension f16, which is not available");
	check_error("13 subgroups", "fn f() { _ = subgroupAdd(1); }", 13, 11,
		    "the name needs the extension subgroups, which is not available");
	check_error("13 immediate", "var<immediate> v: i32;", 4, 9,
		    "the name needs the language feature immediate_address_space, which is not available");
	check_error("13 format", "var t: texture_storage_2d<rg8unorm, write>;", 26, 8,
		    "the name needs the language feature texture_formats_tier1, which is not available");

	/* 14: the suffix h of f16. */
	check_names("14 other suffix", "const a = 1f;", "", "a");
	check_error("14 integer", "const a = 1h;", 10, 2, "the suffix h needs the extension f16, which is not available");
	check_error("14 float", "const a = 1.5h;", 10, 4, "the suffix h needs the extension f16, which is not available");

	/* 15: names are compared byte by byte, without normalization. */
	check_names("15 two spellings", "const \xc3\xa9 = 1; const e\xcc\x81 = 2; const a = \xc3\xa9;",
		    "\xc3\xa9=1", "\xc3\xa9 e\xcc\x81 a");
	check_error("15 not the same", "const \xc3\xa9 = 1; const a = e\xcc\x81;", 24, 3, "this name is not declared");
	check_error("15 case", "const a = 1; const b = A;", 23, 1, "this name is not declared");
}

/* What the names of whole modules denote, and the order of their declarations. */
static void
check_resolutions(void)
{
	check_names("r1", "const a = b; const b = 1;", "b=1", "b a");
	check_names("r2", "const a = b + c; const c = 1; const b = c; const_assert a > 0; fn f() {}", "b=1 c=1 c=1 a=1",
		    "c b a assert f");
	check_names("r3", "const x = 1; fn f() { let x = x; let y = x; }", "x=1 x=2", "x f");
	check_names("r4", "struct foo { a: i32 } fn t(foo: foo) -> foo { return foo; }", "i32=0 foo=1 foo=1 foo=2", "foo t");
	check_names("r5", "fn f(f: i32, i32: i32, t: i32) {}", "i32=0 i32=0 i32=0", "f");
	check_names("r6", "fn f(x: i32) { { let x = x; _ = x; } _ = x; }", "i32=0 x=1 x=2 x=1", "f");
	check_names("r7", "fn f() { loop { let a = 1; continuing { let a = a; _ = a; break if a > 1; } } }", "a=1 a=2 a=2", "f");
	check_names("r8", "const i = 9; fn f() { for (var i = i; i < 4; i++) { _ = i; } _ = i; }", "i=1 i=2 i=2 i=2 i=1",
		    "i f");
	check_names("r9", "fn f() { if a > 0 { let a = 2; _ = a; } else if a > 1 { _ = a; } } const a = 1;", "a=2 a=1 a=2 a=2",
		    "a f");
	check_names("r10", "@id(k) override x = 1; const k = 2; @compute @workgroup_size(n) fn m() { let n = 1; _ = n; } const n = 4;",
		    "k=1 n=2 n=1", "k x n m");
	check_names("r11", "const vec4f = 1; fn f() { _ = vec4f; var s: S; s.vec4f = 1; } struct S { vec4f: i32 }",
		    "vec4f=1 S=1 s=1 i32=0", "vec4f S f");
	check_names("r12", "fn a() { b(); } fn b() { c(); } fn c() {}", "b=1 c=1", "c b a");
}

/* The places and texts of errors. */
static void
check_errors(void)
{
	check_error("e1", "const a = c;", 10, 1, "this name is not declared");
	check_error("e2", "const a = 1; var<private> a: i32;", 26, 1, "the name is already declared in this scope");
	check_error("e3", "const a = b; const b = a;", 23, 1, "the declaration depends on itself");
	check_error("e4", "fn f() { f(); }", 9, 1, "the declaration depends on itself");
	check_error("e5", "var<private> private: i32;", 4, 7, "the declaration depends on itself");
	check_error("e6", "struct S { a: array<S, 2> }", 20, 1, "the declaration depends on itself");
	check_error("e7", "enable f16;", 7, 3, "the extension is not available");
	check_error("e8", "requires buffer_view;", 9, 11, "the language feature is not available");
	check_error("e9", "alias a = vec2h;", 10, 5, "the name needs the extension f16, which is not available");
}

/* Of several errors the first by the order of the stages is told. */
static void
check_order_of_errors(void)
{
	check_error("o1 directive before suffix", "enable f16; const a = 1h;", 7, 3, "the extension is not available");
	check_error("o2 suffix before name", "const a = z; const b = 1h;", 23, 2,
		    "the suffix h needs the extension f16, which is not available");
	check_error("o3 twice before name", "const a = z; const b = 1; const b = 2;", 32, 1,
		    "the name is already declared in this scope");
	check_error("o4 name before cycle", "const a = a; const b = z;", 23, 1, "this name is not declared");
	check_error("o5 directive before all", "requires foo; const a = 1h;", 9, 3, "unknown language feature");
	check_error("o6 first declaration's name", "fn f() { f(); } fn g() { z(); }", 25, 1, "this name is not declared");
}

/* Marks the rows of one kind that the table has, each once. */
static void
check_table_group(
	const char *const *names,
	size_t count,
	int kind,
	size_t *found)
{
	const struct wgsl_predeclared_name *row;
	uint32_t number;
	uint32_t hits;
	size_t index;

	for (index = 0; index < count; index++) {
		hits = 0;
		for (number = 1U; number < WGSL_PREDECLARED_COUNT; number++) {
			row = wgsl_predeclared_at(number);
			if (strcmp(row->name, names[index]) != 0)
				continue;
			hits++;
			check(row->kind == kind, "the kind of a predeclared name", names[index]);
		}
		check(hits == 1U, "a predeclared name is in the table once", names[index]);
	}
	*found += count;
}

/* The table of predeclared names: the rows, their numbers and their count. */
static void
check_table(void)
{
	const struct wgsl_predeclared_name *row;
	const struct wgsl_predeclared_name *other;
	uint32_t number;
	uint32_t second;
	size_t found;
	size_t index;

	/* Every row has a name, no name is there twice. */
	check(wgsl_predeclared_at(WGSL_NAME_NONE) == NULL, "the table", "number 0 is none");
	check(wgsl_predeclared_at(WGSL_PREDECLARED_COUNT) == NULL, "the table", "the number past the last is none");
	for (number = 1U; number < WGSL_PREDECLARED_COUNT; number++) {
		row = wgsl_predeclared_at(number);
		check(row != NULL && row->name != NULL && row->name[0] != '\0', "a row of the table", "is empty");
		if (row == NULL || row->name == NULL)
			return;
		for (second = number + 1U; second < WGSL_PREDECLARED_COUNT; second++) {
			other = wgsl_predeclared_at(second);
			check(strcmp(row->name, other->name) != 0, "a name is twice in the table", row->name);
		}
	}

	/* Each kind has the names of the language, and nothing else is there. */
	found = 0;
	check(sizeof(expected_types) / sizeof(expected_types[0]) == 13U, "the table", "13 types");
	check(sizeof(expected_generators) / sizeof(expected_generators[0]) == 27U, "the table", "27 generators");
	check(sizeof(expected_aliases) / sizeof(expected_aliases[0]) == 30U, "the table", "30 aliases");
	check(sizeof(expected_spaces) / sizeof(expected_spaces[0]) == 6U, "the table", "6 address spaces");
	check(sizeof(expected_accesses) / sizeof(expected_accesses[0]) == 3U, "the table", "3 access modes");
	check(sizeof(expected_formats) / sizeof(expected_formats[0]) == 40U, "the table", "40 texel formats");
	check_table_group(expected_types, sizeof(expected_types) / sizeof(expected_types[0]), WGSL_PREDECLARED_TYPE, &found);
	check_table_group(expected_generators, sizeof(expected_generators) / sizeof(expected_generators[0]), WGSL_PREDECLARED_GENERATOR, &found);
	check_table_group(expected_aliases, sizeof(expected_aliases) / sizeof(expected_aliases[0]), WGSL_PREDECLARED_ALIAS, &found);
	check_table_group(expected_spaces, sizeof(expected_spaces) / sizeof(expected_spaces[0]), WGSL_PREDECLARED_SPACE, &found);
	check_table_group(expected_accesses, sizeof(expected_accesses) / sizeof(expected_accesses[0]), WGSL_PREDECLARED_ACCESS, &found);
	check_table_group(expected_formats, sizeof(expected_formats) / sizeof(expected_formats[0]), WGSL_PREDECLARED_FORMAT, &found);
	check_table_group(expected_functions, sizeof(expected_functions) / sizeof(expected_functions[0]), WGSL_PREDECLARED_FUNCTION, &found);
	check(found == (size_t)WGSL_PREDECLARED_COUNT - 1U, "the table", "has the rows of the lists and no more");
	printf("predeclared functions: %zu; predeclared names: %zu\n",
	       sizeof(expected_functions) / sizeof(expected_functions[0]), (size_t)WGSL_PREDECLARED_COUNT - 1U);

	/* The number of a name is the row of that name. */
	for (index = 0; index < sizeof(expected_numbers) / sizeof(expected_numbers[0]); index++) {
		row = wgsl_predeclared_at(expected_numbers[index].number);
		check(strcmp(row->name, expected_numbers[index].name) == 0, "the number of a name", expected_numbers[index].name);
	}
}

/* Every predeclared name resolves or is refused for its need, and a module's declaration of it passes. */
static void
check_needs(void)
{
	const struct wgsl_predeclared_name *row;
	const char *text;
	char source[128];
	uint32_t number;
	uint32_t needing;

	needing = 0;
	for (number = 1U; number < WGSL_PREDECLARED_COUNT; number++) {
		row = wgsl_predeclared_at(number);
		snprintf(source, sizeof(source), "const a = %s;", row->name);
		if (row->need == WGSL_NEED_NONE) {
			check_accepted("a predeclared name", source);
		} else {
			needing++;
			text = "";
			if (row->need == WGSL_NEED_F16)
				text = "the name needs the extension f16, which is not available";
			if (row->need == WGSL_NEED_SUBGROUPS)
				text = "the name needs the extension subgroups, which is not available";
			if (row->need == WGSL_NEED_ATOMIC_VEC2U_MIN_MAX)
				text = "the name needs the extension atomic_vec2u_min_max, which is not available";
			if (row->need == WGSL_NEED_BUFFER_VIEW)
				text = "the name needs the language feature buffer_view, which is not available";
			if (row->need == WGSL_NEED_IMMEDIATE_ADDRESS_SPACE)
				text = "the name needs the language feature immediate_address_space, which is not available";
			if (row->need == WGSL_NEED_TEXTURE_FORMATS_TIER1)
				text = "the name needs the language feature texture_formats_tier1, which is not available";
			check_error("a name with a need", source, 10, (uint32_t)strlen(row->name), text);
		}
		snprintf(source, sizeof(source), "const %s = 1; const zz = %s;", row->name, row->name);
		check_accepted("a predeclared name hidden", source);
	}

	/* f16 has 1 type and 12 aliases, subgroups 25, the minimum and maximum 2, buffer views 4, the space 1 and the formats 23. */
	check(needing == 13U + 25U + 2U + 4U + 1U + 23U, "the table", "the number of names with a need");
}

/* Whether a large source has room for so many more bytes. */
static int
build_room(
	const struct builder *builder,
	size_t needed)
{
	return builder->length + needed < LARGE_SIZE;
}

/* Adds formatted text to a large source, as long as it stays within its size. */
static void
build(
	struct builder *builder,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(builder->bytes + builder->length, LARGE_SIZE - builder->length, format, arguments);
	va_end(arguments);
	if (length > 0 && (size_t)length < LARGE_SIZE - builder->length)
		builder->length += (size_t)length;
}

/* Reads and resolves a large source on the thread's small stack. */
static void *
large_thread(
	void *argument)
{
	struct large *large;
	struct wgsl_module *module;
	struct wgsl_names names;
	int status;

	large = argument;
	module = NULL;
	status = wgsl_module_read(large->source, large->length, &module, &large->error);
	if (status == 0) {
		status = wgsl_names_resolve(module, &names, &large->error);
		if (status == 0) {
			large->order_count = names.order_count;
			wgsl_names_free(&names);
		}
		wgsl_module_free(module);
	}
	large->status = status;
	return NULL;
}

/* Times a large source on a 1 MiB stack. */
static void
check_large_source(
	const char *label,
	const struct builder *builder,
	int status)
{
	struct large large;
	struct timespec before;
	struct timespec after;
	pthread_attr_t attributes;
	pthread_t thread;
	double seconds;
	int error;

	memset(&large, 0, sizeof(large));
	large.source = builder->bytes;
	large.length = builder->length;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 1024U * 1024U);
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = pthread_create(&thread, &attributes, large_thread, &large);
	check(error == 0, label, "a thread");
	if (error != 0)
		return;
	pthread_join(thread, NULL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	pthread_attr_destroy(&attributes);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("large %s: %zu bytes, %.3f s, %u declarations\n", label, builder->length, seconds, large.order_count);
	if (large.status != status) {
		check(0, label, large.error.text);
		printf("  status %d at %u\n", large.status, large.error.offset);
	}
	check(seconds < LARGE_SECONDS, label, "takes too long");
}

/* The largest sources of each shape that could cost more than their length. */
static void
check_large(void)
{
	static char buffer[LARGE_SIZE];
	struct builder builder;
	char prefix[501];
	uint32_t count;
	uint32_t index;
	uint32_t depth;

	/* A chain of constants, each depending on the next, then the same chain closed into a cycle. */
	builder.bytes = buffer;
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "const a%u=a%u;", count, count + 1U);
	build(&builder, "const a%u=1;", count);
	check_large_source("forward chain", &builder, 0);
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "const a%u=a%u;", count, count + 1U);
	build(&builder, "const a%u=a0;", count);
	check_large_source("cycle", &builder, EINVAL);

	/* The chain backward. */
	builder.length = 0;
	build(&builder, "const a0=1;");
	for (count = 1U; build_room(&builder, 80U); count++)
		build(&builder, "const a%u=a%u;", count, count - 1U);
	check_large_source("backward chain", &builder, 0);

	/* A chain of functions. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "fn f%u(){f%u();}", count, count + 1U);
	build(&builder, "fn f%u(){}", count);
	check_large_source("function chain", &builder, 0);

	/* One function of very many declarations. */
	builder.length = 0;
	build(&builder, "fn f(){");
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "let a%u=0;", count);
	build(&builder, "}");
	check_large_source("lets", &builder, 0);

	/* Names that all differ, used together. */
	builder.length = 0;
	for (count = 0; count < 45000U; count++)
		build(&builder, "const a%u=0;", count);
	build(&builder, "fn g(){_=f(a0");
	for (index = 1U; index < count && build_room(&builder, 80U); index++)
		build(&builder, ",a%u", index);
	build(&builder, ");} fn f(){}");
	check_large_source("distinct names", &builder, 0);

	/* Names with a long common beginning. */
	memset(prefix, 'x', 500U);
	prefix[500] = '\0';
	builder.length = 0;
	for (count = 0; build_room(&builder, 560U); count++)
		build(&builder, "const %s%u=0;", prefix, count);
	check_large_source("common prefix", &builder, 0);

	/* Names of one length only. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "const n%06u=0;", count);
	check_large_source("equal lengths", &builder, 0);

	/* The same name hidden at each of the deepest levels of blocks, over and over. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 4096U); count++) {
		build(&builder, "fn f%u(){let x=0;", count);
		for (depth = 1U; depth < 127U; depth++)
			build(&builder, "{let x=x;");
		for (depth = 1U; depth < 127U; depth++)
			build(&builder, "}");
		build(&builder, "}");
	}
	check_large_source("shadowing", &builder, 0);

	/* Very many functions, and very many loops. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "fn f%u(a:i32){}", count);
	check_large_source("functions", &builder, 0);
	builder.length = 0;
	build(&builder, "fn f(){");
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "loop{let a=1;continuing{let a=a;}}");
	build(&builder, "}");
	check_large_source("loops", &builder, 0);
}

/* Fails each allocation of the resolution of a source in turn. */
static void
check_memory_failure(
	const char *label,
	const char *source)
{
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	long which;
	int status;

	module = read_source(label, source, strlen(source));
	if (module == NULL)
		return;
	for (which = 1; which < 100000; which++) {
		memset(&names, 0x5a, sizeof(names));
		allocation_countdown = which;
		status = wgsl_names_resolve(module, &names, &error);
		if (status == 0 && allocation_countdown > 0) {
			allocation_countdown = 0;
			wgsl_names_free(&names);
			break;
		}
		allocation_countdown = 0;
		if (status == 0) {
			wgsl_names_free(&names);
			check(0, label, "succeeded although an allocation failed");
			break;
		}
		check(status == ENOMEM, label, "gives ENOMEM");
		check(names.symbols == NULL && names.targets == NULL && names.order == NULL && names.symbol_count == 0 && names.order_count == 0,
		      label, "holds nothing");
		if (status != ENOMEM) {
			printf("  %s: %s\n", label, error.text);
			break;
		}
	}
	printf("allocation failures of %s: %ld\n", label, which - 1);
	check(which > 8L, label, "made several allocations");
	wgsl_module_free(module);
}

/* A number below bound, from a fixed sequence. */
static uint32_t
random_below(
	uint32_t bound)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (uint32_t)((random_state >> 16) % bound);
}

/* Replaces one name of a source by another of its names or by a predeclared one. */
static size_t
mutate_name(
	unsigned char *bytes,
	size_t length)
{
	static uint32_t starts[MUTATION_SIZE];
	static uint32_t ends[MUTATION_SIZE];
	const char *replacement;
	unsigned char copy[64];
	size_t index;
	size_t start;
	size_t size;
	size_t new_size;
	uint32_t count;
	uint32_t target;
	uint32_t other;
	int letter;

	/* The runs of letters, digits and '_' that start with no digit are its names. */
	count = 0;
	start = 0;
	for (index = 0; index <= length; index++) {
		letter = 0;
		if (index < length) {
			letter = (bytes[index] >= 'a' && bytes[index] <= 'z') || (bytes[index] >= 'A' && bytes[index] <= 'Z') ||
				 bytes[index] == '_' || (index > start && bytes[index] >= '0' && bytes[index] <= '9');
		}
		if (letter != 0)
			continue;
		if (index > start) {
			starts[count] = (uint32_t)start;
			ends[count] = (uint32_t)index;
			count++;
		}
		start = index + 1U;
	}
	if (count == 0)
		return length;

	/* The new name is another of the source's or a predeclared one. */
	target = random_below(count);
	if (random_below(4U) == 0U) {
		replacement = wgsl_predeclared_at(1U + random_below(WGSL_PREDECLARED_COUNT - 1U))->name;
		new_size = strlen(replacement);
	} else {
		other = random_below(count);
		new_size = ends[other] - starts[other];
		if (new_size > sizeof(copy))
			new_size = sizeof(copy);
		memcpy(copy, bytes + starts[other], new_size);
		replacement = (const char *)copy;
	}
	size = ends[target] - starts[target];
	if (length - size + new_size > MUTATION_SIZE)
		return length;
	memmove(bytes + starts[target] + new_size, bytes + ends[target], length - ends[target]);
	memcpy(bytes + starts[target], replacement, new_size);

	/* Succeeded: the new length. */
	return length - size + new_size;
}

/* Changes a source once. */
static size_t
mutate(
	unsigned char *bytes,
	size_t length)
{
	static const char *const pieces[] = {
		"let ", "var ", "const ", "fn ", "struct ", "alias ", "override ", "for ", "loop ", "continuing ", "break if ",
		"if ", "else ", "switch ", "case ", "default ", "while ", "return ", "{", "}", "(", ")", "<", ">", ";", ":", ",",
		"=", ".", "->", "&", "*", "+", "-", "_", "a", "b", "x", "i", "f32", "i32", "vec2", "array", "f16", "1h", "enable ",
		"requires ", "@align(x) "
	};
	unsigned char chunk[32];
	const char *piece;
	size_t from;
	size_t at;
	size_t size;
	uint32_t choice;

	/* The kinds of change. */
	choice = random_below(4U);
	if (choice == 0U)
		return mutate_name(bytes, length);

	/* 1 to 16 bytes go. */
	if (choice == 1U) {
		if (length == 0)
			return length;
		at = random_below((uint32_t)length);
		size = 1U + random_below(16U);
		if (size > length - at)
			size = length - at;
		memmove(bytes + at, bytes + at + size, length - at - size);
		return length - size;
	}

	/* A chunk is written again somewhere. */
	if (choice == 2U) {
		if (length == 0)
			return length;
		from = random_below((uint32_t)length);
		size = 1U + random_below((uint32_t)sizeof(chunk));
		if (size > length - from)
			size = length - from;
		if (length + size > MUTATION_SIZE)
			return length;
		memcpy(chunk, bytes + from, size);
		at = random_below((uint32_t)length + 1U);
		memmove(bytes + at + size, bytes + at, length - at);
		memcpy(bytes + at, chunk, size);
		return length + size;
	}

	/* A keyword or a sign goes in. */
	piece = pieces[random_below((uint32_t)(sizeof(pieces) / sizeof(pieces[0])))];
	size = strlen(piece);
	if (length + size > MUTATION_SIZE)
		return length;
	at = random_below((uint32_t)length + 1U);
	memmove(bytes + at + size, bytes + at, length - at);
	memcpy(bytes + at, piece, size);
	return length + size;
}

/* Runs the fuzz checks over changed sources. */
static void
check_mutations(
	long times)
{
	static const char *const seeds[] = {
		"const a = b; const b = 1;",
		"const a = b + c; const c = 1; const b = c; const_assert a > 0; fn f() {}",
		"const x = 1; fn f() { let x = x; let y = x; }",
		"struct foo { a: i32 } fn t(foo: foo) -> foo { return foo; }",
		"fn f(f: i32, i32: i32, t: i32) {}",
		"fn f(x: i32) { { let x = x; _ = x; } _ = x; }",
		"fn f() { loop { let a = 1; continuing { let a = a; _ = a; break if a > 1; } } }",
		"const i = 9; fn f() { for (var i = i; i < 4; i++) { _ = i; } _ = i; }",
		"fn f() { if a > 0 { let a = 2; _ = a; } else if a > 1 { _ = a; } } const a = 1;",
		"@id(k) override x = 1; const k = 2; @compute @workgroup_size(n) fn m() { let n = 1; _ = n; } const n = 4;",
		"const vec4f = 1; fn f() { _ = vec4f; var s: S; s.vec4f = 1; } struct S { vec4f: i32 }",
		"fn a() { b(); } fn b() { c(); } fn c() {}",
		every_construct,
		seed_shader
	};
	static unsigned char bytes[MUTATION_SIZE];
	long round;
	long total;
	uint32_t changes;
	uint32_t change;
	uint32_t seed;
	size_t length;
	long refused_before;
	long accepted_before;
	long unparsed_before;

	refused_before = wgsl_names_fuzz_refused;
	accepted_before = wgsl_names_fuzz_accepted;
	unparsed_before = wgsl_names_fuzz_unparsed;
	for (round = 0; round < times; round++) {
		seed = random_below((uint32_t)(sizeof(seeds) / sizeof(seeds[0])));
		length = strlen(seeds[seed]);
		memcpy(bytes, seeds[seed], length);
		changes = 1U + random_below(4U);
		for (change = 0; change < changes; change++)
			length = mutate(bytes, length);
		(void)LLVMFuzzerTestOneInput(bytes, length);
	}
	total = times;
	printf("mutations: %ld, not parsed %ld, refused for names %ld, resolved %ld\n", total,
	       wgsl_names_fuzz_unparsed - unparsed_before, wgsl_names_fuzz_refused - refused_before,
	       wgsl_names_fuzz_accepted - accepted_before);
	check(wgsl_names_fuzz_refused - refused_before > total / 100, "mutations", "too few refused for names");
	check(wgsl_names_fuzz_accepted - accepted_before > total / 100, "mutations", "too few resolved");
}
