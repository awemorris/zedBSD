/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the types of WGSL declarations (libbrowser/wgsl/): each rule of
 * written types and declarations with a source that keeps it and one that
 * breaks it, the place and the text of errors, the types of every built-in
 * type name, the address space, access mode and type of module variables,
 * large sources on a 1 MiB stack, the failure of each allocation and mutated
 * sources.
 *
 * Every expected type, place and text below is written by hand from the
 * language's rules, not taken from a run of the code.
 *
 * The types of a module are written as "name: type" for each declaration in
 * the order of the names' tokens, a declaration without a type as "name: -".
 * A type is written as in the language, with array<E,override n> for an array
 * an override counts (override (n) when the count is in parentheses), and a
 * reference as ref<space,type,access>.
 */

#include "wgsl/check.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest text of types a check writes. */
#define TEXT_SIZE	8192U

/* The most seconds one large source may take, under the sanitizers. */
#define LARGE_SECONDS	5.0

/* The runs of the random mutation check. */
#define MUTATIONS	100000L

/* The most bytes a mutated source may grow to. */
#define MUTATION_SIZE	4096U

/* The most bytes a large source may have. */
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

/* One large source and what came of it, for the thread that checks it. */
struct large {
	const char *source;
	size_t length;
	int status;
	struct wgsl_error error;
};

/* The checks that failed, the checks made, and the allocation that is to fail next (0 for none). */
static int failures;
static long checks;
static long allocation_countdown;

/* The counts the fuzz function keeps of its runs. */
extern long wgsl_declare_fuzz_unparsed;
extern long wgsl_declare_fuzz_names_refused;
extern long wgsl_declare_fuzz_refused;
extern long wgsl_declare_fuzz_accepted;

/* The state of the random numbers of the mutation check. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

/* A source with every kind of declaration, which is accepted. */
static const char every_kind[] =
	"const n = 4; const m: i32 = n; override o = 2; override p: u32;\n"
	"alias A = vec3<f32>; alias B = array<A, n>;\n"
	"struct S { @align(16) a: f32, @size(n) b: i32, c: mat2x3<f32>, d: array<vec4f> }\n"
	"struct T { x: atomic<u32> }\n"
	"var<storage, read_write> s: S; var<workgroup> w: array<i32, o>; var<workgroup> w2: array<i32, (p)>;\n"
	"var<uniform> u: vec4<f32>; var t: texture_storage_2d<rgba8unorm, write>; var sm: sampler;\n"
	"var<private> q = 1; var<workgroup> v: T;\n"
	"fn f(a: ptr<function, i32>, t: texture_2d<f32>) -> vec2u {\n"
	"\tvar x = 1; let y: u32 = 2; const z = 3; var k: array<i32, z>; return vec2u();\n"
	"}\n"
	"const_assert n > 0;\n";

static void check(int condition, const char *what, const char *detail);
static void text_add(struct text *text, const char *bytes, size_t length);
static void text_put(struct text *text, const char *string);
static struct wgsl_module *read_source(const char *label, const char *source);
static struct wgsl_checked *check_source(const char *label, const char *source, struct wgsl_module **module);
static void write_type(struct text *text, const struct wgsl_checked *checked, uint32_t type);
static void write_types(struct text *text, const struct wgsl_checked *checked);
static int is_declared(uint16_t kind);
static uint32_t find_declaration(const struct wgsl_checked *checked, const char *name);
static void check_types(const char *label, const char *source, const char *wanted);
static void check_same(const char *label, const char *source, const char *first, const char *second, int same);
static void check_layout(const char *label, const char *source, const char *structure, const char *offsets, uint32_t size);
static void check_accepted(const char *label, const char *source);
static void check_error(const char *label, const char *source, uint32_t offset, uint32_t length, const char *wanted);
static void check_split(const char *label, const char *before, const char *at, const char *after, const char *wanted);
static void check_type_table(void);
static void check_error_table(void);
static void check_type_names(void);
static void check_value_names(void);
static void check_counts(void);
static void check_enumerants(void);
static void check_arrays(void);
static void check_pointers(void);
static void check_structures(void);
static void check_variables(void);
static void check_values(void);
static void check_functions(void);
static void check_limits(void);
static void check_builtins(void);
static void check_builtin(const char *name, const char *wanted);
static void check_generator(const char *name, const char *arguments, const char *wanted, const char *more);
static void check_formats(void);
static void check_places(void);
static void build(struct builder *builder, const char *format, ...);
static int build_room(const struct builder *builder, size_t needed);
static void *large_thread(void *argument);
static void check_large_source(const char *label, const struct builder *builder, int status, const char *wanted);
static void check_large(void);
static void check_memory_failure(void);
static uint32_t random_below(uint32_t bound);
static size_t mutate(unsigned char *bytes, size_t length);
static size_t replace(unsigned char *bytes, size_t length, size_t at, size_t removed, const char *with);
static void check_mutations(long times);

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

	/* The tables of the types and the errors, then each rule. */
	check_type_table();
	check_error_table();
	check_type_names();
	check_value_names();
	check_counts();
	check_enumerants();
	check_arrays();
	check_pointers();
	check_structures();
	check_variables();
	check_values();
	check_functions();
	check_limits();

	/* The built-in names, the module variables, the large sources, the failures and the mutations. */
	check_builtins();
	check_formats();
	check_places();
	check_large();
	check_memory_failure();
	check_mutations(MUTATIONS * times);

	/* Reports how the checks went. */
	printf("checks: %ld\n", checks);
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		printf("browser-wgsl-declare-host-test: FAIL\n");
		return 1;
	}
	printf("browser-wgsl-declare-host-test: PASS\n");
	return 0;
}

/* The plain allocator the wrapped sources are compiled with. */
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

/* The zeroing allocator the wrapped sources are compiled with. */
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

/* The growing allocator the wrapped sources are compiled with. */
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

/* Counts a check and tells one that does not hold. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	checks++;
	if (condition != 0)
		return;

	failures++;
	if (failures <= 60)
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
	const char *source)
{
	struct wgsl_module *module;
	struct wgsl_error error;
	int status;

	module = NULL;
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status != 0) {
		check(0, label, source);
		printf("  the source does not parse: %s at %u\n", error.text, error.offset);
		return NULL;
	}

	/* Succeeded: the tree. */
	return module;
}

/* Checks a source that must be accepted; the caller frees both. */
static struct wgsl_checked *
check_source(
	const char *label,
	const char *source,
	struct wgsl_module **module)
{
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;

	*module = read_source(label, source);
	if (*module == NULL)
		return NULL;
	checked = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_check(*module, &checked, &error);
	if (status != 0) {
		check(0, label, source);
		printf("  refused (%d): %s at %u,%u\n", status, error.text, error.offset, error.length);
		wgsl_module_free(*module);
		return NULL;
	}

	/* Succeeded: what the module means. */
	return checked;
}

/* Writes a type as the language spells it. */
static void
write_type(
	struct text *text,
	const struct wgsl_checked *checked,
	uint32_t type)
{
	static const char *const spaces[] = { "none", "function", "private", "workgroup", "uniform", "storage", "handle" };
	static const char *const accesses[] = { "none", "read", "write", "read_write" };
	static const char *const dimensions[] = { "1d", "2d", "2d_array", "3d", "cube", "cube_array" };
	static const char *const formats[] = {
		"none", "rgba8unorm", "rgba8snorm", "rgba8uint", "rgba8sint", "rgba16uint", "rgba16sint", "rgba16float",
		"r32uint", "r32sint", "r32float", "rg32uint", "rg32sint", "rg32float", "rgba32uint", "rgba32sint",
		"rgba32float", "bgra8unorm"
	};
	static const char *const scalars[] = { "none", "bool", "i32", "u32", "f32", "f16", "AbstractInt", "AbstractFloat" };
	const struct wgsl_type *found;
	const struct wgsl_node *node;
	const char *spelled;
	char number[64];
	size_t length;

	if (type == 0U) {
		text_put(text, "-");
		return;
	}

	found = wgsl_type_at(&checked->types, type);
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
	case WGSL_TYPE_I32:
	case WGSL_TYPE_U32:
	case WGSL_TYPE_F32:
	case WGSL_TYPE_F16:
	case WGSL_TYPE_ABSTRACT_INT:
	case WGSL_TYPE_ABSTRACT_FLOAT:
		text_put(text, scalars[found->kind]);
		return;
	case WGSL_TYPE_VECTOR:
		snprintf(number, sizeof(number), "vec%u<", found->count);
		text_put(text, number);
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_MATRIX:
		snprintf(number, sizeof(number), "mat%ux%u<", found->count, found->detail);
		text_put(text, number);
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_ATOMIC:
		text_put(text, "atomic<");
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_ARRAY:
		text_put(text, "array<");
		write_type(text, checked, found->element);
		if (found->detail == WGSL_COUNT_FIXED) {
			snprintf(number, sizeof(number), ",%u", found->count);
			text_put(text, number);
		} else if (found->detail == WGSL_COUNT_OVERRIDE) {
			node = &checked->module->nodes[found->count];
			spelled = wgsl_module_text(checked->module, node->token, &length);
			text_put(text, ",override ");
			if (node->kind == WGSL_NODE_NAME)
				text_put(text, "(");
			text_add(text, spelled, length);
			if (node->kind == WGSL_NODE_NAME)
				text_put(text, ")");
		}
		text_put(text, ">");
		return;
	case WGSL_TYPE_STRUCT:
		node = &checked->module->nodes[found->count];
		spelled = wgsl_module_text(checked->module, node->token, &length);
		text_add(text, spelled, length);
		return;
	case WGSL_TYPE_POINTER:
	case WGSL_TYPE_REFERENCE:
		if (found->kind == WGSL_TYPE_POINTER)
			text_put(text, "ptr<");
		else
			text_put(text, "ref<");
		text_put(text, spaces[found->count]);
		text_put(text, ",");
		write_type(text, checked, found->element);
		text_put(text, ",");
		text_put(text, accesses[found->detail]);
		text_put(text, ">");
		return;
	case WGSL_TYPE_SAMPLER:
		text_put(text, "sampler");
		return;
	case WGSL_TYPE_SAMPLER_COMPARISON:
		text_put(text, "sampler_comparison");
		return;
	case WGSL_TYPE_TEXTURE_SAMPLED:
		text_put(text, "texture_");
		text_put(text, dimensions[found->detail]);
		text_put(text, "<");
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_TEXTURE_MULTISAMPLED:
		text_put(text, "texture_multisampled_2d<");
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_TEXTURE_DEPTH:
		text_put(text, "texture_depth_");
		text_put(text, dimensions[found->detail]);
		return;
	case WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED:
		text_put(text, "texture_depth_multisampled_2d");
		return;
	case WGSL_TYPE_TEXTURE_STORAGE:
		text_put(text, "texture_storage_");
		text_put(text, dimensions[found->detail & ((1U << WGSL_TEXTURE_FORMAT_SHIFT) - 1U)]);
		text_put(text, "<");
		text_put(text, formats[found->detail >> WGSL_TEXTURE_FORMAT_SHIFT]);
		text_put(text, ",");
		text_put(text, accesses[found->count]);
		text_put(text, ">");
		return;
	case WGSL_TYPE_TEXTURE_EXTERNAL:
		text_put(text, "texture_external");
		return;
	default:
		break;
	}
	text_put(text, "?");
}

/* Whether a node declares something whose type is written out. */
static int
is_declared(
	uint16_t kind)
{
	switch (kind) {
	case WGSL_NODE_ALIAS:
	case WGSL_NODE_STRUCT:
	case WGSL_NODE_MEMBER:
	case WGSL_NODE_CONST:
	case WGSL_NODE_OVERRIDE:
	case WGSL_NODE_LET:
	case WGSL_NODE_VAR:
	case WGSL_NODE_FUNCTION:
	case WGSL_NODE_PARAMETER:
		return 1;
	default:
		return 0;
	}
}

/* Writes "name: type" for each declaration in the order of the names' tokens. */
static void
write_types(
	struct text *text,
	const struct wgsl_checked *checked)
{
	const struct wgsl_module *module;
	const char *spelled;
	uint32_t *by_token;
	uint32_t token;
	uint32_t node;
	size_t length;

	module = checked->module;
	by_token = calloc(module->token_count, sizeof(*by_token));
	for (node = 1U; node < module->node_count; node++) {
		if (is_declared(module->nodes[node].kind))
			by_token[module->nodes[node].token] = node;
	}
	for (token = 0; token < module->token_count; token++) {
		node = by_token[token];
		if (node == 0U)
			continue;
		spelled = wgsl_module_text(module, token, &length);
		if (text->length != 0)
			text_put(text, " ");
		text_add(text, spelled, length);
		text_put(text, ": ");
		write_type(text, checked, checked->node_types[node]);
	}
	free(by_token);
}

/* Finds the first declaration of a name, or 0. */
static uint32_t
find_declaration(
	const struct wgsl_checked *checked,
	const char *name)
{
	const struct wgsl_module *module;
	const char *spelled;
	uint32_t node;
	size_t length;

	module = checked->module;
	for (node = 1U; node < module->node_count; node++) {
		if (!is_declared(module->nodes[node].kind))
			continue;
		spelled = wgsl_module_text(module, module->nodes[node].token, &length);
		if (length == strlen(name) && memcmp(spelled, name, length) == 0)
			return node;
	}
	return 0;
}

/* Checks the types of the declarations of a source. */
static void
check_types(
	const char *label,
	const char *source,
	const char *wanted)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	static struct text written;

	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	written.length = 0;
	written.bytes[0] = '\0';
	write_types(&written, checked);
	check(strcmp(written.bytes, wanted) == 0, label, source);
	if (strcmp(written.bytes, wanted) != 0)
		printf("  wanted '%s'\n  got    '%s'\n", wanted, written.bytes);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks that two declarations of a source have one type, or two. */
static void
check_same(
	const char *label,
	const char *source,
	const char *first,
	const char *second,
	int same)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	uint32_t one;
	uint32_t other;
	int equal;

	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	one = find_declaration(checked, first);
	other = find_declaration(checked, second);
	check(one != 0U && other != 0U, label, "the declarations are there");
	equal = checked->node_types[one] == checked->node_types[other];
	check(equal == same, label, second);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks the offsets of the members of a structure, written "0,16", and its size. */
static void
check_layout(
	const char *label,
	const char *source,
	const char *structure,
	const char *offsets,
	uint32_t size)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	const struct wgsl_type *type;
	const struct wgsl_member *member;
	static struct text written;
	char number[32];
	uint32_t node;
	uint32_t index;

	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	node = find_declaration(checked, structure);
	check(node != 0U, label, "the structure is there");
	type = wgsl_type_at(&checked->types, checked->node_types[node]);
	written.length = 0;
	written.bytes[0] = '\0';
	for (index = 0; index < type->member_count; index++) {
		member = wgsl_member_at(&checked->types, checked->node_types[node], index);
		if (index != 0)
			text_put(&written, ",");
		snprintf(number, sizeof(number), "%u", member->offset);
		text_put(&written, number);
	}
	check(strcmp(written.bytes, offsets) == 0, label, "the offsets");
	if (strcmp(written.bytes, offsets) != 0)
		printf("  wanted '%s' got '%s'\n", offsets, written.bytes);
	check(type->size == size, label, "the size");
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks that a source is accepted. */
static void
check_accepted(
	const char *label,
	const char *source)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;

	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	check(1, label, source);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks that a source is refused at a place with a text, and that nothing is given. */
static void
check_error(
	const char *label,
	const char *source,
	uint32_t offset,
	uint32_t length,
	const char *wanted)
{
	static struct wgsl_checked *const untouched = (struct wgsl_checked *)&untouched;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;

	module = read_source(label, source);
	if (module == NULL)
		return;
	checked = untouched;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_check(module, &checked, &error);
	if (status != EINVAL) {
		check(0, label, source);
		printf("  wanted EINVAL '%s', got status %d\n", wanted, status);
		if (status == 0)
			wgsl_checked_free(checked);
		wgsl_module_free(module);
		return;
	}
	check(error.offset == offset && error.length == length && strcmp(error.text, wanted) == 0, label, source);
	if (error.offset != offset || error.length != length || strcmp(error.text, wanted) != 0)
		printf("  wanted %u,%u '%s'\n  got    %u,%u '%s'\n", offset, length, wanted, error.offset, error.length, error.text);
	check(checked == untouched, label, "a refusal leaves the result alone");
	wgsl_module_free(module);
}

/* Checks that a source made of three parts is refused at the middle one. */
static void
check_split(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	const char *wanted)
{
	static char source[1024];

	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	check_error(label, source, (uint32_t)strlen(before), (uint32_t)strlen(at), wanted);
}

/* The table of types of the declarations. */
static void
check_type_table(void)
{
	static const char aliases[] = "alias a = b; alias b = vec3<f32>; var<private> v: a;";
	static const char particles[] =
		"const n = 4; struct P { c: vec3f, @size(8) r: f32 } @group(0) @binding(0) var<storage, read_write> ps: array<P, n>;";
	static const char counted[] =
		"override n = 4; var<workgroup> a: array<i32, n>; var<workgroup> b: array<i32, n>; var<workgroup> c: array<i32, (n)>;";
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	const struct wgsl_type *reference;
	const struct wgsl_type *array;

	check_types("t1", aliases, "a: vec3<f32> b: vec3<f32> v: ref<private,vec3<f32>,read_write>");
	check_same("t1 same", aliases, "a", "b", 1);

	check_types("t2", particles,
		    "n: AbstractInt P: P c: vec3<f32> r: f32 ps: ref<storage,array<P,4>,read_write>");
	check_layout("t2 layout", particles, "P", "0,12", 32U);
	checked = check_source("t2 stride", particles, &module);
	if (checked != NULL) {
		reference = wgsl_type_at(&checked->types, checked->node_types[find_declaration(checked, "ps")]);
		array = wgsl_type_at(&checked->types, reference->element);
		check(array->size == 128U, "t2 size", "the array is 128 bytes");
		wgsl_checked_free(checked);
		wgsl_module_free(module);
	}

	check_types("t3", counted,
		    "n: i32 a: ref<workgroup,array<i32,override n>,read_write> b: ref<workgroup,array<i32,override n>,read_write> "
		    "c: ref<workgroup,array<i32,override (n)>,read_write>");
	check_same("t3 same", counted, "a", "b", 1);
	check_same("t3 differ", counted, "a", "c", 0);

	check_types("t4",
		    "fn f(p: ptr<function, i32>, t: texture_2d<f32>, s: sampler) -> vec2u { var x = 1; let y: u32 = 2; return vec2u(); }",
		    "f: vec2<u32> p: ptr<function,i32,read_write> t: texture_2d<f32> s: sampler x: ref<function,i32,read_write> y: u32");

	check_types("t5", "@group(0) @binding(0) var t: texture_storage_2d<rgba8unorm, write>;",
		    "t: ref<handle,texture_storage_2d<rgba8unorm,write>,read>");

	check_types("t6", "struct vec2f { a: i32 } var<private> v: vec2f;",
		    "vec2f: vec2f a: i32 v: ref<private,vec2f,read_write>");
}

/* The table of errors, with their places. */
static void
check_error_table(void)
{
	check_error("x1", "alias a = vec2;", 10, 4, "this type needs its arguments in '<' and '>'");
	check_error("x2", "alias a = i32<f32>;", 10, 8, "this name takes no arguments in '<' and '>'");
	check_error("x3", "alias a = array<i32, 0>;", 21, 1, "an array needs at least one element");
	check_error("x4", "alias a = atomic<f32>;", 10, 11, "an atomic holds i32 or u32");
	check_error("x5", "const c = 1; alias a = c;", 23, 1, "this is not a type");
	check_error("x6", "struct S { a: i32, a: u32 }", 19, 1, "the member is already in this structure");
	check_error("x7", "struct S { @align(3) a: i32 }", 11, 16, "an alignment must be a power of two");
	check_error("x8", "var x: i32;", 7, 3, "a variable at module scope needs an address space");
	check_error("x9", "var<uniform> x: array<u32, 16>;", 16, 14,
		    "the elements of an array in the uniform address space must be a multiple of 16 bytes apart");
	check_error("x10", "var<workgroup> x: i32 = 1;", 24, 1, "a variable in this address space cannot have a value");
	check_error("x11", "override x: vec2f;", 12, 5, "an override must be a scalar");
	check_error("x12", "fn f() -> array<i32> {}", 10, 10, "a function cannot return this type");
}

/* The names that stand where a type does. */
static void
check_type_names(void)
{
	static const char text[] = "this is not a type";
	static const char needs[] = "this type needs its arguments in '<' and '>'";

	check_types("1 names", "alias a = bool; alias b = sampler; alias c = vec2f; struct S { x: i32 } alias d = S; alias e = d;",
		    "a: bool b: sampler c: vec2<f32> S: S x: i32 d: S e: S");
	check_same("1 alias of a structure", "struct S { x: i32 } alias d = S; alias e = d;", "S", "e", 1);

	check_split("2 variable", "var<private> v: i32; alias a = ", "v", ";", text);
	check_split("2 function", "fn f() {} alias a = ", "f", ";", text);
	check_split("2 space", "alias a = ", "private", ";", text);
	check_split("2 format", "alias a = ", "rgba8unorm", ";", text);
	check_split("2 override", "override o = 1; alias a = ", "o", ";", text);
	check_split("2 let", "fn f() { let x = 1; var y: ", "x", "; }", text);
	check_split("2 parameter", "fn f(p: i32) { var y: ", "p", "; }", text);
	check_split("2 built-in function", "alias a = ", "abs", ";", text);
	check_split("2 bitcast", "alias a = ", "bitcast<i32>", ";", text);
	check_split("2 literal", "alias a = array<", "1", ", 2>;", text);
	check_split("2 expression", "alias a = vec2<", "1 + 1", ">;", text);
	check_split("2 component", "alias a = vec2<", "private", ">;", text);
	check_split("2 member", "const c = 1; struct S { a: ", "c", " }", text);
	check_split("2 result", "const c = 1; fn f() -> ", "c", " {}", text);
	check_split("2 pointer store", "alias a = ptr<function, ", "1", ">;", text);

	check_split("3 alias", "alias a = ", "array", ";", needs);
	check_split("3 member", "struct S { m: ", "array", " }", needs);
	check_split("3 variable", "var<private> v: ", "ptr", ";", needs);
	check_split("3 parameter", "fn f(t: ", "texture_2d", ") {}", needs);
	check_split("3 argument", "alias a = array<", "vec2", ", 4>;", needs);
	check_split("3 storage texture", "var t: ", "texture_storage_2d", ";", needs);
	check_accepted("3 constructor", "const c = vec2(1, 2); const d = array(1, 2); fn f() { _ = vec3(1); }");
}

/* Names that take no template list, and the list of bitcast. */
static void
check_value_names(void)
{
	static const char text[] = "this name takes no arguments in '<' and '>'";

	check_split("4 scalar", "alias a = ", "i32<f32>", ";", text);
	check_split("4 alias", "alias a = ", "vec2f<f32>", ";", text);
	check_split("4 module alias", "alias b = i32; alias a = ", "b<f32>", ";", text);
	check_split("4 structure", "struct S { x: i32 } alias a = ", "S<i32>", ";", text);
	check_split("4 variable", "var<private> v: i32; const c = ", "v<i32>", ";", text);
	check_split("4 constant", "const c = 1; const d = ", "c<i32>", ";", text);
	check_split("4 function", "fn f() {} fn g() { ", "f<i32>", "(); }", text);
	check_split("4 space", "var<", "private<i32>", "> v: i32;", text);
	check_split("4 access", "var<storage, ", "read<i32>", "> v: i32;", text);
	check_split("4 depth texture", "alias a = ", "texture_depth_2d<f32>", ";", text);
	check_split("4 built-in function", "fn f() { _ = ", "abs<f32>", "(1.0); }", text);
	check_split("4 inner", "alias a = array<", "i32<f32>", ", 4>;", text);
	check_accepted("4 bitcast", "fn f() { _ = bitcast<f32>(1); }");
}

/* The number of template arguments of each generator. */
static void
check_counts(void)
{
	static const char text[] = "the wrong number of arguments in '<' and '>'";

	check_split("5 array", "alias a = ", "array<i32, 4, 5>", ";", text);
	check_split("5 ptr short", "alias a = ", "ptr<function>", ";", text);
	check_split("5 ptr long", "alias a = ", "ptr<storage, i32, read, read>", ";", text);
	check_split("5 atomic", "alias a = ", "atomic<i32, u32>", ";", text);
	check_split("5 vector", "alias a = ", "vec3<f32, f32>", ";", text);
	check_split("5 matrix", "alias a = ", "mat2x2<f32, f32>", ";", text);
	check_split("5 sampled", "alias a = ", "texture_2d<f32, f32>", ";", text);
	check_split("5 multisampled", "alias a = ", "texture_multisampled_2d<f32, f32>", ";", text);
	check_split("5 storage short", "alias a = ", "texture_storage_2d<rgba8unorm>", ";", text);
	check_split("5 storage long", "alias a = ", "texture_storage_2d<rgba8unorm, write, write>", ";", text);
	check_split("5 variable", "var<storage, read, ", "read", "> v: i32;", text);
}

/* The kind each argument of a template list must have. */
static void
check_enumerants(void)
{
	static const char space[] = "an address space is expected";
	static const char access[] = "an access mode is expected";
	static const char format[] = "a texel format is expected";

	check_split("6 ptr space", "alias a = ptr<", "i32", ", i32>;", space);
	check_split("6 ptr access", "alias a = ptr<storage, i32, ", "i32", ">;", access);
	check_split("6 format", "alias a = texture_storage_2d<", "i32", ", write>;", format);
	check_split("6 storage access", "alias a = texture_storage_2d<rgba8unorm, ", "i32", ">;", access);
	check_split("6 var space", "var<", "i32", "> v: i32;", space);
	check_split("6 var access", "var<private, ", "i32", "> v: i32;", access);
	check_split("6 var number", "var<", "1", "> v: i32;", space);
	check_split("6 var hidden", "const storage = 1; var<", "storage", "> v: i32;", space);
	check_split("6 alias hides access", "alias read = i32; var<storage, ", "read", "> x: i32;", access);
	check_split("6 function var", "fn f() { var<", "i32", "> v: i32; }", space);
}

/* The element count of an array. */
static void
check_arrays(void)
{
	static const char fits[] = "the value does not fit an i32";
	static const char least[] = "an array needs at least one element";
	static const char override[] = "an array's size must be an i32 or a u32";
	static const char count[] = "this must be a constant or an override expression";
	static const char mismatched[] = "the value does not have the type needed here";
	static const char same[] =
		"alias a = array<f32, 4>; alias b = array<f32, 4u>; const n = 4; alias c = array<f32, n>; const m: u32 = n; alias d = array<f32, m>;";
	static const char chain[] = "const a = 4; const b = a; const c: i32 = b; alias d = array<f32, c>;";

	check_types("7 fixed", "var<private> v: array<i32, 4>;", "v: ref<private,array<i32,4>,read_write>");
	check_types("7 runtime", "var<storage> v: array<i32>;", "v: ref<storage,array<i32>,read>");
	check_same("7 4u", same, "a", "b", 1);
	check_same("7 name", same, "a", "c", 1);
	check_same("7 u32 name", same, "a", "d", 1);
	check_types("7 chain", chain, "a: AbstractInt b: AbstractInt c: i32 d: array<f32,4>");
	check_accepted("7 parenthesised", "const n = 4; alias a = array<f32, (n)>; alias b = array<f32, (4)>;");

	check_split("7 abstract too large", "alias a = array<f32, ", "2147483648", ">;", fits);
	check_split("7 name too large", "const n = 2147483648; alias a = array<f32, ", "n", ">;", fits);
	check_split("7 zero", "alias a = array<i32, ", "0", ">;", least);
	check_split("7 named zero", "const z = 0; alias a = array<i32, ", "z", ">;", least);
	check_split("7 float", "alias a = array<i32, ", "1.5", ">;", override);
	check_split("7 bool", "alias a = array<i32, ", "true", ">;", override);
	check_split("7 minus", "alias a = array<i32, ", "-1", ">;", least);
	check_same("7 sum", "alias a = array<i32, 2 * 2>; alias b = array<i32, 4>;", "a", "b", 1);
	check_split("7 typed float", "const f: f32 = 4; alias a = array<i32, ", "f", ">;", override);
	check_split("7 float value", "const f = 4.0; alias a = array<i32, ", "f", ">;", override);
	check_split("7 mismatched suffix", "const n: i32 = ", "4u", "; alias a = array<i32, n>;", mismatched);
	check_split("7 too large for i32", "const n: i32 = ", "2147483648", "; alias a = array<i32, n>;", fits);
	check_split("7 variable", "var<private> v: i32; alias a = array<i32, ", "v", ">;", count);
	check_split("7 let", "fn f() { let n = 4; var a: array<i32, ", "n", ">; }", count);
	check_split("7 parameter", "fn f(n: i32) { var a: array<i32, ", "n", ">; }", count);

	check_types("7 override", "override n: u32; var<workgroup> v: array<i32, n>;",
		    "n: u32 v: ref<workgroup,array<i32,override n>,read_write>");
	check_types("7 override i32", "override n: i32 = 4; alias a = array<i32, n>;", "n: i32 a: array<i32,override n>");
	check_split("7 untyped override", "override n = 1.5; var<workgroup> v: array<i32, ", "n", ">;", override);
	check_accepted("7 initialised override", "override n: u32 = 0; var<workgroup> a: array<i32, n>;");
	check_split("7 f32 override", "override n: f32 = 1.0; alias a = array<i32, ", "n", ">;", override);
	check_split("7 bool override", "override n: bool; alias a = array<i32, ", "n", ">;", override);
	check_split("7 parenthesised f32", "override n: f32; alias a = array<i32, ", "(n)", ">;", override);
	check_same("7 override expression", "override n = 1; alias a = array<i32, n + 1>; alias b = array<i32, n + 1>;", "a", "b", 0);
}

/* Pointer types. */
static void
check_pointers(void)
{
	static const char only_storage[] = "only the storage address space takes an access mode";
	static const char write_only[] = "a storage buffer cannot be write only";
	static const char constructible[] = "this address space holds only constructible types";
	static const char plain[] = "this address space holds only plain types of a fixed size";
	static const char shared[] = "this type cannot be shared with a buffer";
	static const char atomic[] = "an atomic needs the access mode read_write";
	static const char stride[] = "the elements of an array in the uniform address space must be a multiple of 16 bytes apart";

	check_types("8 pointers",
		    "alias a = ptr<storage, i32>; alias b = ptr<storage, i32, read_write>; alias c = ptr<uniform, vec4<f32>>;"
		    " alias d = ptr<private, i32>; alias e = ptr<workgroup, atomic<u32>>; alias f = ptr<storage, i32, read>;",
		    "a: ptr<storage,i32,read> b: ptr<storage,i32,read_write> c: ptr<uniform,vec4<f32>,read> "
		    "d: ptr<private,i32,read_write> e: ptr<workgroup,atomic<u32>,read_write> f: ptr<storage,i32,read>");
	check_accepted("8 override array", "override n = 1; alias a = ptr<workgroup, array<u32, n>>;");

	check_split("8 function access", "alias a = ", "ptr<function, i32, read_write>", ";", only_storage);
	check_split("8 write only", "alias a = ", "ptr<storage, i32, write>", ";", write_only);
	check_split("8 pointer to pointer", "alias a = ", "ptr<function, ptr<function, i32>>", ";", constructible);
	check_split("8 private atomic", "alias a = ", "ptr<private, atomic<u32>>", ";", constructible);
	check_split("8 workgroup runtime", "alias a = ", "ptr<workgroup, array<i32>>", ";", plain);
	check_split("8 storage bool", "alias a = ", "ptr<storage, bool>", ";", shared);
	check_split("8 uniform stride", "alias a = ", "ptr<uniform, array<i32, 4>>", ";", stride);
	check_split("8 storage atomic", "alias a = ", "ptr<storage, atomic<i32>>", ";", atomic);
	check_split("8 parameter", "fn f(p: ", "ptr<function, i32, read_write>", ") {}", only_storage);
}

/* Structures and their attributes. */
static void
check_structures(void)
{
	static const char positive[] = "the value must be positive";
	static const char integer[] = "this must be an i32 or a u32";
	static const char constant[] = "this must be a constant expression";
	static const char fits[] = "the value does not fit an i32";
	static const char cannot[] = "a structure cannot hold this type";
	static const char last[] = "only the last member of a structure may be a runtime-sized array";
	static const char sizeless[] = "a runtime-sized array takes no size";
	static const char smaller[] = "the size is smaller than the type";
	static const char multiple[] = "the alignment must be a multiple of the type's alignment";

	check_types("9 members", "struct S { a: i32, b: vec3f }", "S: S a: i32 b: vec3<f32>");
	check_layout("9 layout", "struct S { a: i32, b: vec3f }", "S", "0,16", 32U);
	check_accepted("9 two structures", "struct S { a: i32 } struct T { a: i32 }");
	check_split("9 third member", "struct S { a: i32, b: i32, ", "b", ": u32 }", "the member is already in this structure");

	check_split("9 sampler", "struct S { ", "a: sampler", " }", cannot);
	check_split("9 pointer", "struct S { ", "a: ptr<function, i32>", " }", cannot);
	check_split("9 override array", "override n = 1; struct S { ", "a: array<i32, n>", " }", cannot);
	check_split("9 runtime not last", "struct S { ", "a: array<i32>", ", b: i32 }", last);
	check_split("9 runtime size", "struct S { ", "@size(16) a: array<i32>", " }", sizeless);
	check_split("9 small size", "struct S { ", "@size(4) a: vec4f", " }", smaller);
	check_split("9 small alignment", "struct S { ", "@align(8) a: vec4f", " }", multiple);
	check_split("9 alignment of 1", "struct S { ", "@align(1) a: i32", " }", multiple);
	check_accepted("9 aligned runtime", "struct S { n: i32, @align(16) a: array<i32> }");

	check_layout("10 attributes",
		     "const k = 16; struct S { a: i32, @align(k) b: i32, @size(k) c: i32, d: i32 }", "S", "0,16,20,36", 48U);
	check_accepted("10 suffixes", "const u: u32 = 16; struct S { @align(8u) a: i32, @align(u) b: i32, @size(8i) c: i32 }");
	check_accepted("10 large alignment", "struct S { @align(1073741824) a: i32 }");
	check_accepted("10 large u32 alignment", "struct S { @align(2147483648u) a: i32 }");
	check_accepted("10 large u32 size", "struct S { @size(2147483648u) a: i32 }");

	check_split("10 zero", "struct S { @align(", "0", ") a: i32 }", positive);
	check_split("10 zero size", "struct S { @size(", "0", ") a: i32 }", positive);
	check_split("10 named zero", "const z = 0; struct S { @size(", "z", ") a: i32 }", positive);
	check_split("10 float", "struct S { @align(", "1.5", ") a: i32 }", integer);
	check_split("10 bool", "struct S { @size(", "true", ") a: i32 }", integer);
	check_split("10 override", "override o = 4; struct S { @align(", "o", ") a: i32 }", constant);
	check_split("10 too large", "struct S { @align(", "2147483648", ") a: i32 }", fits);
}

/* Variables. */
static void
check_variables(void)
{
	static const char module_function[] = "a variable at module scope cannot be in the function address space";
	static const char needs[] = "a variable at module scope needs an address space";
	static const char function_only[] = "a variable in a function must be in the function address space";
	static const char typeless[] = "a variable needs a type or a value";
	static const char value[] = "a variable in this address space cannot have a value";
	static const char constructible[] = "this address space holds only constructible types";
	static const char plain[] = "this address space holds only plain types of a fixed size";
	static const char shared[] = "this type cannot be shared with a buffer";
	static const char atomic[] = "an atomic needs the access mode read_write";
	static const char only_storage[] = "only the storage address space takes an access mode";
	static const char write_only[] = "a storage buffer cannot be write only";
	static const char offset[] = "this member must begin at a multiple of 16 bytes in the uniform address space";
	static const char gap[] = "the member after a structure must begin at least a multiple of 16 bytes later in the uniform address space";

	check_types("11 handles",
		    "var a: sampler; var b: sampler_comparison; var c: texture_2d<f32>; var d: texture_depth_2d; var e: texture_external;",
		    "a: ref<handle,sampler,read> b: ref<handle,sampler_comparison,read> c: ref<handle,texture_2d<f32>,read> "
		    "d: ref<handle,texture_depth_2d,read> e: ref<handle,texture_external,read>");
	check_split("11 function space", "var<", "function", "> x: i32;", module_function);
	check_split("11 no space", "var x: ", "i32", ";", needs);
	check_split("11 no space, no type", "", "var x = 1", ";", needs);

	check_types("12 function", "fn f() { var x: i32; var<function> y: i32 = 1; var z = 1; }",
		    "f: - x: ref<function,i32,read_write> y: ref<function,i32,read_write> z: ref<function,i32,read_write>");
	check_split("12 private", "fn f() { var<", "private", "> x: i32; }", function_only);
	check_split("12 for", "fn f() { for (var<", "workgroup", "> i = 0;;) {} }", function_only);
	check_split("12 handle", "fn f() { var t: ", "texture_2d<f32>", "; }", constructible);

	check_types("13 atomics", "var<storage, read_write> x: array<atomic<i32>>;",
		    "x: ref<storage,array<atomic<i32>>,read_write>");
	check_split("13 read atomics", "var<storage> x: ", "array<atomic<i32>>", ";", atomic);
	check_split("13 private runtime", "var<private> x: ", "array<i32>", ";", constructible);
	check_split("13 storage bool", "var<storage> x: ", "bool", ";", shared);
	check_split("13 private access", "var<private, read> x: ", "i32", ";", only_storage);
	check_split("13 write only", "var<storage, write> x: ", "i32", ";", write_only);
	check_split("13 workgroup sampler", "var<workgroup> x: ", "sampler", ";", plain);
	check_split("13 uniform offset", "struct A { x: f32 } struct B { a: f32, b: A } var<uniform> u: ", "B", ";", offset);
	check_split("13 uniform gap", "struct A { x: f32 } struct B { a: A, b: f32 } var<uniform> u: ", "B", ";", gap);

	check_split("14 module", "", "var<private> x", ";", typeless);
	check_split("14 function", "fn f() { ", "var x", "; }", typeless);
	check_split("14 storage", "var<storage> x: i32 = ", "1", ";", value);
	check_split("14 uniform", "var<uniform> x: vec4f = ", "vec4f()", ";", value);
	check_split("14 handle", "var t: sampler = ", "1", ";", value);
	check_split("14 workgroup untyped", "var<workgroup> x = ", "1", ";", value);
	check_accepted("14 private value", "var<private> x: i32 = 1;");

	check_types("15 references",
		    "var<storage> b: i32; var<uniform> u: vec4<f32>; var<workgroup> w: i32; var<private> p = 1;",
		    "b: ref<storage,i32,read> u: ref<uniform,vec4<f32>,read> w: ref<workgroup,i32,read_write> p: ref<private,i32,read_write>");
}

/* Constants, lets and overrides. */
static void
check_values(void)
{
	static const char constructible[] = "a constant must have a constructible type";
	static const char let[] = "a let needs a constructible type or a pointer";
	static const char scalar[] = "an override must be a scalar";
	static const char typeless[] = "an override needs a type or a value";

	check_types("16 values",
		    "const a: i32 = 1; const b: array<i32, 2> = array<i32, 2>(1, 2);"
		    " fn f() { var v: i32; let p: ptr<function, i32> = &v; let c: vec2f = vec2f(); const d: u32 = 1; }",
		    "a: i32 b: array<i32,2> f: - v: ref<function,i32,read_write> p: ptr<function,i32,read_write> c: vec2<f32> d: u32");
	check_accepted("16 overrides", "override a: bool; override b: i32; override c: u32; override d: f32;");

	check_split("16 const sampler", "const a: ", "sampler", " = 1;", constructible);
	check_split("16 const atomic", "const a: ", "atomic<u32>", " = 1;", constructible);
	check_split("16 const runtime", "const a: ", "array<i32>", " = 1;", constructible);
	check_split("16 const pointer", "const a: ", "ptr<function, i32>", " = 1;", constructible);
	check_split("16 const override array", "override n = 1; const c: ", "array<i32, n>", " = 1;", constructible);
	check_split("16 function const", "fn f() { const k: ", "sampler", " = 1; }", constructible);
	check_split("16 let atomic", "fn f() { let x: ", "atomic<u32>", " = 1; }", let);
	check_split("16 let texture", "fn f() { let t: ", "texture_2d<f32>", " = 1; }", let);
	check_split("16 override struct", "struct S { a: i32 } override s: ", "S", ";", scalar);
	check_split("16 override vector", "override x: ", "vec2<i32>", " = vec2(1, 2);", scalar);

	check_split("17 bare", "", "override x", ";", typeless);
	check_split("17 with an attribute", "", "@id(1) override x", ";", typeless);
	check_accepted("17 value only", "override x = 1;");
}

/* Functions. */
static void
check_functions(void)
{
	static const char parameter[] = "a parameter cannot have this type";
	static const char result[] = "a function cannot return this type";

	check_types("18 kinds",
		    "struct S { x: i32 } fn f(a: i32, b: ptr<function, i32>, t: texture_2d<f32>, s: sampler_comparison,"
		    " e: texture_external) -> S {}",
		    "S: S x: i32 f: S a: i32 b: ptr<function,i32,read_write> t: texture_2d<f32> s: sampler_comparison "
		    "e: texture_external");

	check_split("18 atomic", "fn f(a: ", "atomic<u32>", ") {}", parameter);
	check_split("18 runtime", "fn f(a: ", "array<i32>", ") {}", parameter);
	check_split("18 override array", "override n = 1; fn f(a: ", "array<i32, n>", ") {}", parameter);
	check_split("18 pointer result", "fn f() -> ", "ptr<function, i32>", " {}", result);
	check_split("18 sampler result", "fn f() -> ", "sampler", " {}", result);
	check_split("18 atomic result", "fn f() -> ", "atomic<i32>", " {}", result);
	check_split("18 attributed result", "@fragment fn f() -> @location(0) ", "sampler", " {}", result);
}

/* The limits and refusals of the type table, told at the expression that made the type. */
static void
check_limits(void)
{
	static const char large[] = "the type is larger than 4294967295 bytes";
	static char source[2048];
	static char tail[64];
	size_t length;
	uint32_t index;

	check_split("19 large array", "alias a = ", "array<i32, 2147483647>", ";", large);
	check_split("19 large u32", "alias a = ", "array<i32, 2147483648u>", ";", large);
	check_split("19 large member", "struct S { a: array<i32, 536870912>, ", "b: array<i32, 536870912>", " }", large);
	check_split("19 vector of vectors", "alias a = ", "vec2<vec2<f32>>", ";", "a vector holds scalars");
	check_split("19 integer matrix", "alias a = ", "mat2x2<i32>", ";", "a matrix holds f32 or f16");
	check_split("19 array of samplers", "alias a = ", "array<sampler, 1>", ";", "an array cannot hold this type");
	check_split("19 sampled bool", "alias a = ", "texture_2d<bool>", ";", "a sampled texture holds f32, i32 or u32");
	check_split("19 multisampled bool", "alias a = ", "texture_multisampled_2d<bool>", ";", "a sampled texture holds f32, i32 or u32");

	/* Fifteen arrays deep is the most; a sixteenth is refused. */
	length = (size_t)snprintf(source, sizeof(source), "alias a1 = array<i32, 1>;");
	for (index = 2U; index <= 15U; index++)
		length += (size_t)snprintf(source + length, sizeof(source) - length, "alias a%u = array<a%u, 1>;", index, index - 1U);
	check_accepted("19 fifteen deep", source);
	snprintf(tail, sizeof(tail), "%s", "array<a15, 1>");
	length += (size_t)snprintf(source + length, sizeof(source) - length, "alias b = ");
	snprintf(source + length, sizeof(source) - length, "%s;", tail);
	check_error("19 sixteen deep", source, (uint32_t)length, (uint32_t)strlen(tail), "the type is nested more than 15 deep");

	check_types("7 hidden", "struct i32 { a: f32 } var<private> v: i32;",
		    "i32: i32 a: f32 v: ref<private,i32,read_write>");
}

/* Checks a type that is written without a template list. */
static void
check_builtin(
	const char *name,
	const char *wanted)
{
	static char source[256];
	static char expected[256];
	char with[96];

	snprintf(source, sizeof(source), "alias a = %s;", name);
	snprintf(expected, sizeof(expected), "a: %s", wanted);
	check_types("built-in type", source, expected);
	snprintf(with, sizeof(with), "%s<i32>", name);
	check_split("built-in type with arguments", "alias a = ", with, ";", "this name takes no arguments in '<' and '>'");
}

/* Checks a type generator with good arguments, with none and with more than it takes. */
static void
check_generator(
	const char *name,
	const char *arguments,
	const char *wanted,
	const char *more)
{
	static char source[256];
	static char expected[256];
	static char whole[256];

	snprintf(source, sizeof(source), "alias a = %s<%s>;", name, arguments);
	snprintf(expected, sizeof(expected), "a: %s", wanted);
	check_types("generator", source, expected);
	check_split("generator alone", "alias a = ", name, ";", "this type needs its arguments in '<' and '>'");
	snprintf(whole, sizeof(whole), "%s<%s>", name, more);
	check_split("generator with more", "alias a = ", whole, ";", "the wrong number of arguments in '<' and '>'");
}

/* Every built-in name of a type. */
static void
check_builtins(void)
{
	static const char *const types[] = {
		"bool", "f32", "i32", "u32", "sampler", "sampler_comparison", "texture_external", "texture_depth_2d",
		"texture_depth_2d_array", "texture_depth_cube", "texture_depth_cube_array", "texture_depth_multisampled_2d"
	};
	static const char *const aliases[][2] = {
		{ "vec2i", "vec2<i32>" }, { "vec3i", "vec3<i32>" }, { "vec4i", "vec4<i32>" },
		{ "vec2u", "vec2<u32>" }, { "vec3u", "vec3<u32>" }, { "vec4u", "vec4<u32>" },
		{ "vec2f", "vec2<f32>" }, { "vec3f", "vec3<f32>" }, { "vec4f", "vec4<f32>" },
		{ "mat2x2f", "mat2x2<f32>" }, { "mat2x3f", "mat2x3<f32>" }, { "mat2x4f", "mat2x4<f32>" },
		{ "mat3x2f", "mat3x2<f32>" }, { "mat3x3f", "mat3x3<f32>" }, { "mat3x4f", "mat3x4<f32>" },
		{ "mat4x2f", "mat4x2<f32>" }, { "mat4x3f", "mat4x3<f32>" }, { "mat4x4f", "mat4x4<f32>" }
	};
	static const char *const matrices[] = {
		"mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4", "mat4x2", "mat4x3", "mat4x4"
	};
	static const char *const sampled[] = {
		"texture_1d", "texture_2d", "texture_2d_array", "texture_3d", "texture_cube", "texture_cube_array"
	};
	static char wanted[96];
	size_t index;

	for (index = 0; index < sizeof(types) / sizeof(types[0]); index++)
		check_builtin(types[index], types[index]);
	for (index = 0; index < sizeof(aliases) / sizeof(aliases[0]); index++)
		check_builtin(aliases[index][0], aliases[index][1]);

	check_generator("array", "i32, 4", "array<i32,4>", "i32, 4, 4");
	check_generator("atomic", "u32", "atomic<u32>", "i32, i32");
	check_generator("ptr", "function, i32", "ptr<function,i32,read_write>", "function, i32, read_write, read");
	check_generator("vec2", "f32", "vec2<f32>", "f32, f32");
	check_generator("vec3", "bool", "vec3<bool>", "f32, f32");
	check_generator("vec4", "u32", "vec4<u32>", "f32, f32");
	for (index = 0; index < sizeof(matrices) / sizeof(matrices[0]); index++) {
		snprintf(wanted, sizeof(wanted), "%s<f32>", matrices[index]);
		check_generator(matrices[index], "f32", wanted, "f32, f32");
	}
	for (index = 0; index < sizeof(sampled) / sizeof(sampled[0]); index++) {
		snprintf(wanted, sizeof(wanted), "%s<f32>", sampled[index]);
		check_generator(sampled[index], "f32", wanted, "f32, f32");
	}
	check_generator("texture_multisampled_2d", "i32", "texture_multisampled_2d<i32>", "i32, i32");
	check_generator("texture_storage_1d", "rgba8unorm, read", "texture_storage_1d<rgba8unorm,read>",
			"rgba8unorm, write, write");
	check_generator("texture_storage_2d", "rgba8uint, write", "texture_storage_2d<rgba8uint,write>",
			"rgba8unorm, write, write");
	check_generator("texture_storage_2d_array", "r32float, read_write", "texture_storage_2d_array<r32float,read_write>",
			"rgba8unorm, write, write");
	check_generator("texture_storage_3d", "bgra8unorm, write", "texture_storage_3d<bgra8unorm,write>",
			"rgba8unorm, write, write");
}

/* Every texel format of a storage texture. */
static void
check_formats(void)
{
	static const char *const formats[] = {
		"rgba8unorm", "rgba8snorm", "rgba8uint", "rgba8sint", "rgba16uint", "rgba16sint", "rgba16float",
		"r32uint", "r32sint", "r32float", "rg32uint", "rg32sint", "rg32float", "rgba32uint", "rgba32sint",
		"rgba32float", "bgra8unorm"
	};
	static char source[256];
	static char expected[256];
	size_t index;

	for (index = 0; index < sizeof(formats) / sizeof(formats[0]); index++) {
		snprintf(source, sizeof(source), "var t: texture_storage_2d<%s, write>;", formats[index]);
		snprintf(expected, sizeof(expected), "t: ref<handle,texture_storage_2d<%s,write>,read>", formats[index]);
		check_types("format", source, expected);
	}
}

/* Module variables of every address space, access mode and kind of type. */
static void
check_places(void)
{
	/*
	 * For each of the twelve types and each address space a source may name
	 * (none written, function, private, workgroup, uniform, storage), the
	 * accesses a module variable may be written with: n none, r read, w write,
	 * x read_write.
	 */
	static const char *const types[12] = {
		"f32", "bool", "i32", "atomic<u32>", "array<vec4f, 4>", "array<f32, 4>",
		"array<f32>", "array<u32, n>", "SA", "SB", "texture_2d<f32>", "sampler"
	};
	static const char *const allowed[12][6] = {
		{"", "", "n", "n", "n", "nrx"},	/* f32 */
		{"", "", "n", "n", "", ""},		/* bool */
		{"", "", "n", "n", "n", "nrx"},	/* i32 */
		{"", "", "", "n", "", "x"},		/* atomic<u32> */
		{"", "", "n", "n", "n", "nrx"},	/* array<vec4f,4> */
		{"", "", "n", "n", "", "nrx"},	/* array<f32,4> */
		{"", "", "", "", "", "nrx"},		/* array<f32> */
		{"", "", "", "n", "", ""},		/* array<u32,override> */
		{"", "", "", "n", "", "x"},		/* struct {atomic<u32>} */
		{"", "", "n", "n", "", ""},		/* struct {bool} */
		{"n", "", "", "", "", ""},		/* texture_2d<f32> */
		{"n", "", "", "", "", ""}		/* sampler */
	};
	static const char *const spaces[6] = { "", "function", "private", "workgroup", "uniform", "storage" };
	static const char *const accesses[4] = { "", "read", "write", "read_write" };
	static const char letters[] = "nrwx";
	static char source[512];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	char template[64];
	int combinations;
	int type;
	int space;
	int access;
	int wanted;
	int status;

	combinations = 0;
	for (type = 0; type < 12; type++) {
		for (space = 0; space < 6; space++) {
			for (access = 0; access < 4; access++) {
				template[0] = '\0';
				if (space != 0 && access == 0)
					snprintf(template, sizeof(template), "<%s>", spaces[space]);
				if (space != 0 && access != 0)
					snprintf(template, sizeof(template), "<%s, %s>", spaces[space], accesses[access]);
				if (space == 0 && access != 0)
					snprintf(template, sizeof(template), "<%s>", accesses[access]);
				snprintf(source, sizeof(source),
					 "override n = 4; struct SA { a: atomic<u32> } struct SB { b: bool } var%s x: %s;",
					 template, types[type]);
				wanted = 0;
				if (strchr(allowed[type][space], letters[access]) != NULL)
					wanted = 1;
				module = read_source("place", source);
				if (module == NULL)
					return;
				checked = NULL;
				memset(&error, 0, sizeof(error));
				status = wgsl_module_check(module, &checked, &error);
				check((status == 0) == wanted, "place", source);
				if ((status == 0) != wanted)
					printf("  status %d %s\n", status, error.text);
				if (status == 0)
					wgsl_checked_free(checked);
				wgsl_module_free(module);
				combinations++;
			}
		}
	}
	check(combinations == 288, "places", "288 combinations");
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

/* Reads and checks a large source on the thread's small stack. */
static void *
large_thread(
	void *argument)
{
	struct large *large;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	int status;

	large = argument;
	module = NULL;
	status = wgsl_module_read(large->source, large->length, &module, &large->error);
	if (status == 0) {
		checked = NULL;
		status = wgsl_module_check(module, &checked, &large->error);
		if (status == 0)
			wgsl_checked_free(checked);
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
	int status,
	const char *wanted)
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
	printf("large %s: %zu bytes, %.3f s\n", label, builder->length, seconds);
	check(large.status == status, label, large.error.text);
	if (wanted != NULL)
		check(strcmp(large.error.text, wanted) == 0, label, large.error.text);
	check(seconds < LARGE_SECONDS, label, "takes too long");
}

/* The largest sources of each shape that could cost more than their length. */
static void
check_large(void)
{
	static char buffer[LARGE_SIZE];
	struct builder builder;
	uint32_t count;
	uint32_t index;

	builder.bytes = buffer;

	/* A chain of constants whose end counts an array. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 128U); count++)
		build(&builder, "const a%u=a%u;", count, count + 1U);
	build(&builder, "const a%u=4;var<private> v:array<f32,a0>;", count);
	check_large_source("constant chain", &builder, 0, NULL);

	/* Very many different arrays, more than a table takes. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "alias x%u=array<i32,%u>;", count, count + 1U);
	check_large_source("many types", &builder, EINVAL, "a shader cannot have more than 16384 types");

	/* A chain of arrays, too deep. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "alias a%u=array<a%u,1>;", count, count + 1U);
	build(&builder, "alias a%u=i32;", count);
	check_large_source("deep chain", &builder, EINVAL, "the type is nested more than 15 deep");

	/* Structures of the most members. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 1023U * 10U + 64U); count++) {
		build(&builder, "struct S%u{", count);
		for (index = 0; index < 1023U; index++)
			build(&builder, "m%u:i32,", index);
		build(&builder, "}");
	}
	check_large_source("wide structures", &builder, 0, NULL);

	/* One type written over and over. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "alias a%u=array<f32,4>;", count);
	check_large_source("one type", &builder, 0, NULL);

	/* Many functions with types of their own. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 80U); count++)
		build(&builder, "fn f%u(a:vec2f){var b:vec3f;}", count);
	check_large_source("many functions", &builder, 0, NULL);
}

/* Every allocation of a check fails once, and nothing is leaked or given. */
static void
check_memory_failure(void)
{
	static struct wgsl_checked *const untouched = (struct wgsl_checked *)&untouched;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	long which;
	int status;

	module = read_source("memory", every_kind);
	if (module == NULL)
		return;
	for (which = 1; which < 10000; which++) {
		checked = untouched;
		allocation_countdown = which;
		status = wgsl_module_check(module, &checked, &error);
		allocation_countdown = 0;
		if (status == 0) {
			wgsl_checked_free(checked);
			break;
		}
		check(status == ENOMEM, "memory", "a failed allocation gives ENOMEM");
		check(checked == untouched, "memory", "a failure leaves the result alone");
	}
	printf("memory: %ld allocations failed one by one\n", which - 1);
	check(which > 8 && which < 10000, "memory", "the source is accepted once no allocation fails");
	wgsl_module_free(module);
}

/* A random number below a bound, from a fixed seed. */
static uint32_t
random_below(
	uint32_t bound)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (uint32_t)(random_state % bound);
}

/* Replaces removed bytes at a place with a string, when the result fits. */
static size_t
replace(
	unsigned char *bytes,
	size_t length,
	size_t at,
	size_t removed,
	const char *with)
{
	size_t added;

	added = strlen(with);
	if (length - removed + added > MUTATION_SIZE)
		return length;
	memmove(bytes + at + added, bytes + at + removed, length - at - removed);
	memcpy(bytes + at, with, added);
	return length - removed + added;
}

/* Changes a source in one way: mostly a number or a name of a type, sometimes bytes. */
static size_t
mutate(
	unsigned char *bytes,
	size_t length)
{
	static const char *const numbers[] = { "0", "1", "3", "8", "2147483647", "4294967295u" };
	static const char *const words[] = {
		"i32", "u32", "f32", "bool", "vec2f", "vec3f", "mat2x3f", "sampler", "texture_external", "array", "atomic",
		"ptr", "vec2", "function", "private", "storage", "uniform", "workgroup", "read", "read_write", "write",
		"rgba8unorm", "const", "override", "var", "let", "S", "T", "A", "n"
	};
	static const char characters[] = "<>(){};:,=.@+-*/0123456789abcfinpstuvxSTA_ ";
	uint32_t choice;
	size_t at;
	size_t end;
	size_t start;
	size_t word_length;
	uint32_t index;
	uint32_t tries;

	if (length == 0)
		return length;
	choice = random_below(100U);
	at = random_below((uint32_t)length);
	if (choice < 30U) {
		/* A number becomes another one. */
		for (tries = 0; tries < length; tries++) {
			at = (at + 1U) % length;
			if (bytes[at] >= '0' && bytes[at] <= '9')
				break;
		}
		if (bytes[at] < '0' || bytes[at] > '9')
			return length;
		for (start = at; start > 0 && bytes[start - 1U] >= '0' && bytes[start - 1U] <= '9'; start--)
			;
		for (end = at; end < length && bytes[end] >= '0' && bytes[end] <= '9'; end++)
			;
		index = random_below((uint32_t)(sizeof(numbers) / sizeof(numbers[0])));
		return replace(bytes, length, start, end - start, numbers[index]);
	}
	if (choice < 75U) {
		/* A word becomes another one. */
		for (tries = 0; tries < length; tries++) {
			at = (at + 1U) % length;
			if ((bytes[at] >= 'a' && bytes[at] <= 'z') || (bytes[at] >= 'A' && bytes[at] <= 'Z'))
				break;
		}
		for (start = at; start > 0 && (bytes[start - 1U] == '_' || (bytes[start - 1U] >= 'a' && bytes[start - 1U] <= 'z') ||
		     (bytes[start - 1U] >= 'A' && bytes[start - 1U] <= 'Z') || (bytes[start - 1U] >= '0' && bytes[start - 1U] <= '9')); start--)
			;
		for (end = at; end < length && (bytes[end] == '_' || (bytes[end] >= 'a' && bytes[end] <= 'z') ||
		     (bytes[end] >= 'A' && bytes[end] <= 'Z') || (bytes[end] >= '0' && bytes[end] <= '9')); end++)
			;
		index = random_below((uint32_t)(sizeof(words) / sizeof(words[0])));
		return replace(bytes, length, start, end - start, words[index]);
	}
	if (choice < 82U) {
		bytes[at] = (unsigned char)characters[random_below((uint32_t)sizeof(characters) - 1U)];
		return length;
	}
	if (choice < 88U) {
		word_length = 1U + random_below(6U);
		if (at + word_length > length)
			word_length = length - at;
		return replace(bytes, length, at, word_length, "");
	}
	if (choice < 94U) {
		word_length = 1U + random_below(12U);
		if (at + word_length > length)
			word_length = length - at;
		if (length + word_length > MUTATION_SIZE)
			return length;
		memmove(bytes + at + word_length, bytes + at, length - at);
		return length + word_length;
	}
	start = random_below((uint32_t)length);
	bytes[at] = bytes[start];
	return length;
}

/* Mutated sources, checked as the fuzzer checks them. */
static void
check_mutations(
	long times)
{
	static const char *const seeds[] = {
		every_kind,
		"const n = 4; alias A = array<vec3f, n>; struct S { @align(16) a: f32, @size(64) b: A } var<storage, read_write> v: S;",
		"override o: u32 = 3; var<workgroup> w: array<atomic<u32>, o>; var<uniform> u: vec4<f32>; var t: texture_storage_2d<rgba8unorm, write>;",
		"struct S { a: i32 } fn f(p: ptr<function, S>, t: texture_2d<f32>, s: sampler) -> vec2u { var v: S; let q: u32 = 8; return vec2u(); }",
		"const m: i32 = 3; alias B = mat2x3<f32>; var<private> p: array<B, m>; fn g(a: array<i32, 8>) { var b: array<bool, 3>; }"
	};
	unsigned char bytes[MUTATION_SIZE + 16U];
	const char *seed;
	size_t length;
	long run;
	uint32_t count;
	uint32_t index;

	/* The seeds themselves are accepted. */
	for (index = 0; index < sizeof(seeds) / sizeof(seeds[0]); index++)
		check_accepted("a seed", seeds[index]);

	wgsl_declare_fuzz_unparsed = 0;
	wgsl_declare_fuzz_names_refused = 0;
	wgsl_declare_fuzz_refused = 0;
	wgsl_declare_fuzz_accepted = 0;
	for (run = 0; run < times; run++) {
		seed = seeds[random_below((uint32_t)(sizeof(seeds) / sizeof(seeds[0])))];
		length = strlen(seed);
		memcpy(bytes, seed, length);
		count = 1U + random_below(3U);
		for (index = 0; index < count; index++)
			length = mutate(bytes, length);
		LLVMFuzzerTestOneInput(bytes, length);
	}
	printf("mutations: %ld runs, unparsed %ld, refused by the names %ld, refused by the declarations %ld, accepted %ld\n",
	       times, wgsl_declare_fuzz_unparsed, wgsl_declare_fuzz_names_refused, wgsl_declare_fuzz_refused,
	       wgsl_declare_fuzz_accepted);
	check(wgsl_declare_fuzz_accepted > times / 100, "mutations", "at least one in a hundred is accepted");
	check(wgsl_declare_fuzz_refused > times / 100, "mutations", "at least one in a hundred is refused by the declarations");
}
