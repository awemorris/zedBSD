/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the types, stages and values of WGSL expressions (libbrowser/wgsl/):
 * literals, names, the load of a reference, every unary and binary operator
 * over every pair of types, the errors of constant evaluation, short
 * circuiting, the declarations that take a value, the types expressions are
 * taken as, the parts of values and of memory, what the statements ask of
 * their expressions, value constructors, bitcast and the calls of functions,
 * every built-in function over the kinds and shapes it takes, every texture
 * function over every texture, large sources on a 1 MiB stack, the failure of each allocation and mutated
 * sources.
 *
 * Every expected type, value, place and text below is written by hand from the
 * language's rules, not taken from a run of the code.
 *
 * The answer of an expression is "type = value" when it is a constant with a
 * value, "type override" or "type runtime" when it is known later, and "type
 * none" for a name that is no value.  The type is the one the parent takes the
 * expression as, or its own when the parent takes it as none.
 */

#include "wgsl/check.h"
#include "wgsl/check-internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest text a check writes, and the most bytes of a large or a mutated source. */
#define TEXT_SIZE	4096U
#define LARGE_SIZE	(1024U * 1024U)
#define MUTATION_SIZE	4096U

/* The most seconds one large source may take, and the runs of the mutation check. */
#define LARGE_SECONDS	5.0
#define MUTATIONS	100000L

/* The texts of the refusals the checks expect. */
#define NOT_VALUE		"this is not a value"
#define NOT_READ		"this cannot be read as a value"
#define NOT_OPERATOR		"these types cannot be used with this operator"
#define NOT_TYPE		"the value does not have the type needed here"
#define NOT_CONST		"this must be a constant expression"
#define NOT_OVERRIDE		"this must be a constant or an override expression"
#define NOT_I32		"the value does not fit an i32"
#define NOT_U32		"the value does not fit a u32"
#define NOT_F32		"the value does not fit an f32"
#define NOT_64			"the value does not fit in 64 bits"
#define ZERO_DIVIDE		"the value is divided by zero"
#define SHIFT_WIDE		"the shift is as wide as the type or wider"
#define SHIFT_LOSES		"the shift loses bits of the value"
#define NOT_COUNT		"an array's size must be an i32 or a u32"
#define NOT_INTEGER		"this must be an i32 or a u32"
#define ASSERTION		"the assertion is false"
#define LEAST			"an array needs at least one element"
#define POSITIVE		"the value must be positive"
#define SCALAR			"an override must be a scalar"
#define NOT_COMPONENT		"this is not a component of the vector"
#define NO_MEMBER		"the structure has no such member"
#define NOT_INDEX		"an index must be an i32 or a u32"
#define OUT_OF_RANGE		"the index is out of range"
#define NOT_POINTER		"this is not a pointer"
#define NO_ADDRESS		"this has no address"
#define NO_PART_ADDRESS		"a component of a vector has no address"
#define NO_NAMED_PARTS		"this type has no parts with names"
#define NOT_INDEXED		"this type cannot be indexed"
#define LET_TYPE		"a let needs a constructible type or a pointer"
#define NOT_ASSIGNABLE		"this cannot be assigned to"
#define NOT_COUNTER		"this must be an i32 or a u32 that can be read and written"
#define NOT_BOOL		"a condition must be a bool"
#define NOT_SWITCH		"a switch takes an i32 or a u32"
#define IN_SWITCH		"the value is already in this switch"
#define RETURNS_NOTHING		"this function returns no value"
#define MUST_RETURN		"this function must return a value"
#define CONSTRUCTIBLE_SPACE	"this address space holds only constructible types"
#define NOT_MADE		"this type cannot be made from values"
#define CANNOT_MAKE		"these arguments cannot make this type"
#define ELEMENTS		"an array takes one value for each element"
#define MEMBERS			"a structure takes one value for each member"
#define ONE_TYPE		"these values do not have one type"
#define MOST			"an array made from values has at most 2047 elements"
#define NOT_HELD		"an array cannot hold this type"
#define TOO_DEEP		"the type is nested more than 15 deep"
#define TOO_LARGE		"the shader's constant values are too large"
#define NEEDS_LIST		"this type needs its arguments in '<' and '>'"
#define NOT_CALLED		"this cannot be called"
#define WRONG_COUNT		"the wrong number of arguments"
#define MUST_USE		"the value of this call must be used"
#define BITCAST_TYPE		"bitcast needs a type in '<' and '>'"
#define BITCAST_GIVES		"a bitcast gives an i32, a u32, an f32 or a vector of them"
#define TEMPLATE_COUNT		"the wrong number of arguments in '<' and '>'"
#define NOT_FINITE		"the value is not finite"
#define NOT_FIT			"these arguments do not fit the function"
#define DOMAIN			"the argument is outside what the function takes"
#define LOW_HIGH		"the low bound is above the high bound"
#define SAME_EDGES		"the edges are the same"
#define OUTSIDE_BITS		"the bits asked for are outside the value"
#define EXPONENT		"the exponent is too large"
#define OFFSET_RANGE		"an offset must be from -8 to 7"
#define COMPONENT_RANGE		"the component must be from 0 to 3"
#define NESTED_DEEP		"the expression is nested more than 128 deep"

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

/* The counts the fuzz function of the declarations keeps of its runs. */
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

/* A source with every kind of expression and of declaration that takes a value, which is accepted. */
static const char every_expression[] =
	"const n = (3 + 1) * 2; const m: u32 = n; const k = 1.5 * 2.0; const t = !true || n > 2;\n"
	"override o = n / 2; override p: f32 = k; override q = o * 2 + 1;\n"
	"alias A = array<vec3f, n / 2>; struct S { @align(2 * 8) a: i32, @size(n * 4) b: f32 }\n"
	"var<workgroup> w: array<i32, o>; var<workgroup> x: array<i32, o * 2>;\n"
	"var<private> v: i32; var<private> y: vec3f;\n"
	"fn f(a: i32, b: vec3f, c: mat2x3f) {\n"
	"\t_ = -a + v; _ = b * 2 + y; _ = c * vec2f(); _ = a << 2u; _ = v == a && t;\n"
	"\tconst z = 1 << 3; let l: i32 = a; _ = ~l & z; _ = abs(1) + 1; _ = y.x; _ = w[0];\n"
	"\tconst_assert z == 8;\n"
	"}\n"
	"const_assert n == 8 && m == 8u;\n";

/* A source with every kind of part and of statement, which is accepted. */
static const char every_statement[] =
	"struct S { a: vec3f, b: array<i32, 4> } var<storage, read_write> s: S; var<private> m: mat2x3f;\n"
	"var<private> y: vec3f; var<workgroup> w: array<i32, 8>; var<storage> r: array<i32>;\n"
	"fn g(p: ptr<function, i32>, i: u32) -> i32 {\n"
	"\tlet a = s.a.zyx; let q = &s.b; var x = m[1][2] + s.a.y; var v: vec3f = y; let t: f32 = v.x;\n"
	"\ts.a = a; (*q)[i] = 1; q[1] = *p; _ = r[i]; _ = &w[0]; _ = 2.0;\n"
	"\t*p += 3; x *= 2.0; v *= m[0].x; w[i]++; (*p)--; y.x = t;\n"
	"\tif x > 0.0 { return 1; } else if t < 1.0 { return 2; }\n"
	"\tfor (var j = 0; j < 4; j++) { while x > 1.0 { break; } }\n"
	"\tloop { continuing { break if i == 0u; } }\n"
	"\tswitch i { case 0u, 1u: {} case 2u, default: { return *p; } }\n"
	"\treturn s.b[0];\n"
	"}\n";

/* A source with every kind of construction and of call, which is accepted. */
static const char every_call[] =
	"struct S { a: vec3f, b: array<i32, 2>, c: u32 } alias V = vec2f;\n"
	"const t = array(vec2f(0, 1), vec2(2.5, 3)); const s = S(vec3(1), array(1, 2), 3); const m = mat2x2(1, 2, 3, 4);\n"
	"const u = bitcast<u32>(1.0f) + u32(2i) + s.c; const v = vec4i(1, vec2(2), 3).wzyx; const z = V() + V(t[1]);\n"
	"@must_use fn g(p: ptr<function, i32>, x: f32) -> i32 { return i32(x) + *p; }\n"
	"fn h() {}\n"
	"fn f(i: u32, x: f32) {\n"
	"\tvar k = 1; let y = g(&k, x); let w = t[i].y + vec3(1, x, 2).y; h();\n"
	"\t_ = array(i32(x), 1)[i] + bitcast<vec2<i32>>(vec2(x, 1.0)).x; _ = S(vec3f(x), s.b, i).b[0];\n"
	"\t_ = mat3x2(vec2(x), vec2f(), vec2(1, 2))[2]; _ = mat2x2f(m)[0][1];\n"
	"}\n";

/* A source with built-in calls of every family, which is accepted. */
static const char every_builtin[] =
	"@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;\n"
	"@group(0) @binding(2) var st: texture_storage_2d<rgba8unorm, write>; var<workgroup> a: atomic<u32>;\n"
	"const k = max(1, abs(-2)); const r = frexp(1.5); const m = determinant(mat2x2(1, 2, 3, 4));\n"
	"fn f(x: f32, v: vec3f) {\n"
	"\tvar q = modf(v); let e = r.exp + frexp(x).exp; _ = array(r, frexp(x))[0].fract + q.whole.x;\n"
	"\t_ = dot(v, cross(v, v)) * mix(x, 1.0, 0.5) + ldexp(x, 2); _ = pack4x8unorm(vec4f(x));\n"
	"\t_ = textureSample(t, s, v.xy, vec2i(1, 2)) + textureGather(1, t, s, v.xy); textureStore(st, vec2u(), vec4f());\n"
	"\tatomicStore(&a, 1); _ = atomicCompareExchangeWeak(&a, 1, 2).old_value; workgroupBarrier();\n"
	"\t_ = select(vec2(1, 2), vec2(3, 4), x > 0.0); _ = countOneBits(7u); _ = transpose(mat2x3f());\n"
	"}\n";

static void check(int condition, const char *what, const char *detail);
static void text_add(struct text *text, const char *bytes, size_t length);
static void text_put(struct text *text, const char *string);
static struct wgsl_module *read_source(const char *label, const char *source);
static struct wgsl_checked *check_source(const char *label, const char *source, struct wgsl_module **module);
static void write_type(struct text *text, const struct wgsl_checked *checked, uint32_t type);
static void write_value(struct text *text, const struct wgsl_checked *checked, uint32_t type, uint32_t number, uint32_t *index);
static void write_answer(struct text *text, const struct wgsl_checked *checked, uint32_t node);
static void check_place(const char *label, const char *before, const char *expression, const char *after, const char *wanted);
static uint32_t find_expression(const struct wgsl_module *module, size_t start, size_t end);
static void check_value(const char *label, const char *before, const char *expression, const char *after, const char *wanted);
static void check_taken(const char *label, const char *before, const char *expression, const char *after, const char *own, const char *taken);
static void check_accepted(const char *label, const char *source);
static void check_error(const char *label, const char *source, uint32_t offset, uint32_t length, const char *wanted);
static void check_split(const char *label, const char *before, const char *at, const char *after, const char *wanted);
static void check_literals(void);
static void check_names(void);
static void check_loads(void);
static void check_unary(void);
static void check_table_values(void);
static void check_table_errors(void);
static void check_one_side(void);
static void check_short_circuit(void);
static void check_constants(void);
static void check_overrides(void);
static void check_assertions(void);
static void check_counts(void);
static void check_attributes(void);
static void check_uses(void);
static void check_part_table(void);
static void check_components(void);
static void check_members(void);
static void check_indexes(void);
static void check_addresses(void);
static void check_lets(void);
static void check_variables(void);
static void check_assignments(void);
static void check_compounds(void);
static void check_steps(void);
static void check_conditions(void);
static void check_switches(void);
static void check_returns(void);
static void check_memory_matrix(void);
static void check_large_parts(void);
static void check_allocations(const char *label, const char *source);
static void check_operators(void);
static void check_flat(void);
static uint32_t make_value(struct wgsl_checker *checker, uint32_t node, const double *numbers, uint32_t count);
static void check_flat_operator(const char *label, const char *source, const char *expression, const double *left, uint32_t left_count,
				const double *right, uint32_t right_count, const double *wanted, uint32_t wanted_count, const char *text);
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
static void check_form(const char *label, const char *before, const char *expression, const char *type);
static void check_zero_constructors(void);
static void check_scalar_constructors(void);
static void check_vector_constructors(void);
static void check_matrix_constructors(void);
static void check_array_constructors(void);
static void check_structure_constructors(void);
static void check_bitcasts(void);
static void check_function_calls(void);
static void check_call_stages(void);
static void check_call_values(void);
static void check_forms(void);
static void check_large_calls(void);
struct builtin_case;
static void check_builtin_forms(void);
static void builtin_type(char *type, size_t size, char kind, char shape);
static void builtin_write_call(char *call, size_t size, const struct builtin_case *row, char kind, char shape, int more);
static void check_builtin_fixed(void);
static void check_builtin_memory(void);
static int texture_listed(const char *list, uint32_t number);
static void texture_head(char *head, size_t size);
static void check_refused_call(const char *label, const char *before, const char *at, const char *after);
static void check_texture_table(void);
static void check_texture_formats(void);
static void check_builtin_examples(void);
static void check_shaders(void);
static void check_large_builtins(void);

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

	/* The rules of expressions, one after another. */
	check_literals();
	check_names();
	check_loads();
	check_unary();
	check_table_values();
	check_table_errors();
	check_one_side();
	check_short_circuit();
	check_constants();
	check_overrides();
	check_assertions();
	check_counts();
	check_attributes();
	check_uses();
	check_operators();
	check_flat();
	check_part_table();
	check_components();
	check_members();
	check_indexes();
	check_addresses();
	check_lets();
	check_variables();
	check_assignments();
	check_compounds();
	check_steps();
	check_conditions();
	check_switches();
	check_returns();
	check_memory_matrix();

	/* The constructions and calls. */
	check_zero_constructors();
	check_scalar_constructors();
	check_vector_constructors();
	check_matrix_constructors();
	check_array_constructors();
	check_structure_constructors();
	check_bitcasts();
	check_function_calls();
	check_call_stages();
	check_call_values();
	check_forms();

	/* The built-in functions. */
	check_builtin_forms();
	check_builtin_fixed();
	check_builtin_memory();
	check_texture_table();
	check_texture_formats();
	check_builtin_examples();
	check_shaders();

	/* The large sources, the failures and the mutations. */
	check_large();
	check_large_parts();
	check_large_calls();
	check_large_builtins();
	check_memory_failure();
	check_mutations(MUTATIONS * times);

	/* Reports how the checks went. */
	printf("checks: %ld\n", checks);
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		printf("browser-wgsl-expression-host-test: FAIL\n");
		return 1;
	}
	printf("browser-wgsl-expression-host-test: PASS\n");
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

/* Writes a type as the language spells it, the abstract ones by their names in the language's rules. */
static void
write_type(
	struct text *text,
	const struct wgsl_checked *checked,
	uint32_t type)
{
	static const char *const scalars[] = { "none", "bool", "i32", "u32", "f32", "f16", "AbstractInt", "AbstractFloat" };
	static const char *const spaces[] = { "none", "function", "private", "workgroup", "uniform", "storage", "handle" };
	static const char *const accesses[] = { "none", "read", "write", "read_write" };
	const struct wgsl_type *found;
	char number[64];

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
	case WGSL_TYPE_ARRAY:
		text_put(text, "array<");
		write_type(text, checked, found->element);
		snprintf(number, sizeof(number), ",%u>", found->count);
		if (found->detail == WGSL_COUNT_OVERRIDE)
			snprintf(number, sizeof(number), ",override>");
		if (found->detail == WGSL_COUNT_RUNTIME)
			snprintf(number, sizeof(number), ">");
		text_put(text, number);
		return;
	case WGSL_TYPE_ATOMIC:
		text_put(text, "atomic<");
		write_type(text, checked, found->element);
		text_put(text, ">");
		return;
	case WGSL_TYPE_STRUCT:
		text_put(text, "struct");
		return;
	case WGSL_TYPE_REFERENCE:
	case WGSL_TYPE_POINTER:
		if (found->kind == WGSL_TYPE_REFERENCE)
			text_put(text, "ref<");
		else
			text_put(text, "ptr<");
		text_put(text, spaces[found->count]);
		text_put(text, ",");
		write_type(text, checked, found->element);
		text_put(text, ",");
		text_put(text, accesses[found->detail]);
		text_put(text, ">");
		return;
	default:
		break;
	}
	text_put(text, "?");
}

/* Writes the scalars of a value of a type, from the one at *index on. */
static void
write_value(
	struct text *text,
	const struct wgsl_checked *checked,
	uint32_t type,
	uint32_t number,
	uint32_t *index)
{
	const struct wgsl_type *found;
	const struct wgsl_member *member;
	union wgsl_slot slot;
	char written[64];
	uint32_t count;
	uint32_t part;
	uint32_t i;

	found = wgsl_type_at(&checked->types, type);
	switch (found->kind) {
	case WGSL_TYPE_VECTOR:
	case WGSL_TYPE_MATRIX:
	case WGSL_TYPE_ARRAY:
		count = found->count;
		part = found->element;
		if (found->kind == WGSL_TYPE_MATRIX)
			count = found->count * found->detail;
		text_put(text, "(");
		for (i = 0; i < count; i++) {
			if (i != 0)
				text_put(text, ", ");
			write_value(text, checked, part, number, index);
		}
		text_put(text, ")");
		return;
	case WGSL_TYPE_STRUCT:
		text_put(text, "{");
		for (i = 0; i < found->member_count; i++) {
			member = wgsl_member_at(&checked->types, type, i);
			if (i != 0)
				text_put(text, ", ");
			write_value(text, checked, member->type, number, index);
		}
		text_put(text, "}");
		return;
	default:
		break;
	}

	slot = wgsl_value_slot(&checked->values, number, *index);
	(*index)++;
	switch (found->kind) {
	case WGSL_TYPE_BOOL:
		snprintf(written, sizeof(written), "%s", slot.integer != 0 ? "true" : "false");
		break;
	case WGSL_TYPE_I32:
		snprintf(written, sizeof(written), "%lldi", (long long)slot.integer);
		break;
	case WGSL_TYPE_U32:
		snprintf(written, sizeof(written), "%lluu", (unsigned long long)slot.integer);
		break;
	case WGSL_TYPE_F32:
		snprintf(written, sizeof(written), "%af", slot.number);
		break;
	case WGSL_TYPE_ABSTRACT_FLOAT:
		snprintf(written, sizeof(written), "%a", slot.number);
		break;
	default:
		snprintf(written, sizeof(written), "%lld", (long long)slot.integer);
		break;
	}
	text_put(text, written);
}

/* Writes the answer of an expression. */
static void
write_answer(
	struct text *text,
	const struct wgsl_checked *checked,
	uint32_t node)
{
	uint32_t type;
	uint32_t index;

	type = checked->node_uses[node];
	if (type == 0U)
		type = checked->node_types[node];
	write_type(text, checked, type);
	switch (checked->node_stages[node]) {
	case WGSL_STAGE_CONST:
		if (checked->node_constants[node] == 0U) {
			text_put(text, " const");
			return;
		}
		text_put(text, " = ");
		index = 0;
		write_value(text, checked, type, checked->node_constants[node], &index);
		return;
	case WGSL_STAGE_OVERRIDE:
		text_put(text, " override");
		return;
	case WGSL_STAGE_RUNTIME:
		text_put(text, " runtime");
		return;
	default:
		break;
	}
	text_put(text, " none");
}

/* Finds the expression that covers exactly the bytes from start to end, or 0. */
static uint32_t
find_expression(
	const struct wgsl_module *module,
	size_t start,
	size_t end)
{
	const struct wgsl_node *node;
	const struct wgsl_token *first;
	const struct wgsl_token *last;
	uint32_t index;

	for (index = 1U; index < module->node_count; index++) {
		node = &module->nodes[index];
		if (node->kind < WGSL_NODE_LITERAL)
			continue;
		first = &module->tokens[node->first];
		last = &module->tokens[node->last];
		if (first->offset == start && (size_t)last->offset + last->length == end)
			return index;
	}
	return 0;
}

/* Checks the answer of the expression between before and after. */
static void
check_value(
	const char *label,
	const char *before,
	const char *expression,
	const char *after,
	const char *wanted)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	static char source[TEXT_SIZE];
	static struct text written;
	uint32_t node;

	snprintf(source, sizeof(source), "%s%s%s", before, expression, after);
	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	node = find_expression(module, strlen(before), strlen(before) + strlen(expression));
	check(node != 0U, label, "the expression is there");
	written.length = 0;
	written.bytes[0] = '\0';
	if (node != 0U)
		write_answer(&written, checked, node);
	check(strcmp(written.bytes, wanted) == 0, label, source);
	if (strcmp(written.bytes, wanted) != 0)
		printf("  wanted '%s'\n  got    '%s'\n", wanted, written.bytes);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks an expression's own type and the one its parent takes it as ("-" when it takes none). */
static void
check_taken(
	const char *label,
	const char *before,
	const char *expression,
	const char *after,
	const char *own,
	const char *taken)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	static char source[TEXT_SIZE];
	static struct text type;
	static struct text use;
	uint32_t node;

	snprintf(source, sizeof(source), "%s%s%s", before, expression, after);
	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	node = find_expression(module, strlen(before), strlen(before) + strlen(expression));
	check(node != 0U, label, "the expression is there");
	type.length = 0;
	type.bytes[0] = '\0';
	use.length = 0;
	use.bytes[0] = '\0';
	if (node != 0U) {
		write_type(&type, checked, checked->node_types[node]);
		write_type(&use, checked, checked->node_uses[node]);
	}
	check(strcmp(type.bytes, own) == 0, label, source);
	if (strcmp(type.bytes, own) != 0)
		printf("  wanted the type '%s' got '%s'\n", own, type.bytes);
	check(strcmp(use.bytes, taken) == 0, label, source);
	if (strcmp(use.bytes, taken) != 0)
		printf("  wanted to be taken as '%s' got '%s'\n", taken, use.bytes);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Checks an expression's own type, before any load, and its stage. */
static void
check_place(
	const char *label,
	const char *before,
	const char *expression,
	const char *after,
	const char *wanted)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	static char source[TEXT_SIZE];
	static struct text written;
	const char *stage;
	uint32_t node;

	snprintf(source, sizeof(source), "%s%s%s", before, expression, after);
	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	node = find_expression(module, strlen(before), strlen(before) + strlen(expression));
	check(node != 0U, label, "the expression is there");
	written.length = 0;
	written.bytes[0] = '\0';
	if (node != 0U) {
		write_type(&written, checked, checked->node_types[node]);
		stage = " none";
		if (checked->node_stages[node] == WGSL_STAGE_CONST)
			stage = " const";
		if (checked->node_stages[node] == WGSL_STAGE_OVERRIDE)
			stage = " override";
		if (checked->node_stages[node] == WGSL_STAGE_RUNTIME)
			stage = " runtime";
		text_put(&written, stage);
	}
	check(strcmp(written.bytes, wanted) == 0, label, source);
	if (strcmp(written.bytes, wanted) != 0)
		printf("  wanted '%s'\n  got    '%s'\n", wanted, written.bytes);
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
	static char source[TEXT_SIZE];

	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	check_error(label, source, (uint32_t)strlen(before), (uint32_t)strlen(at), wanted);
}

/* 1: literals, with and without a suffix. */
static void
check_literals(void)
{
	check_value("1 true", "const c = ", "true", ";", "bool = true");
	check_value("1 false", "const c = ", "false", ";", "bool = false");
	check_value("1 i", "const c = ", "7i", ";", "i32 = 7i");
	check_value("1 u", "const c = ", "4294967295u", ";", "u32 = 4294967295u");
	check_value("1 f", "const c = ", "1.5f", ";", "f32 = 0x1.8p+0f");
	check_value("1 integer f", "const c = ", "3f", ";", "f32 = 0x1.8p+1f");
	check_value("1 integer", "const c = ", "0x10", ";", "AbstractInt = 16");
	check_value("1 float", "const c = ", "2.5", ";", "AbstractFloat = 0x1.4p+1");
	check_value("1 rounded f", "const c = ", "0.1f", ";", "f32 = 0x1.99999ap-4f");
}

/* 2: names. */
static void
check_names(void)
{
	check_value("2 const", "const a = 3; const c = ", "a", ";", "AbstractInt = 3");
	check_value("2 typed const", "const a: u32 = 3; const c = ", "a", ";", "u32 = 3u");
	check_value("2 function const", "fn f() { const a = 2.5; const c = ", "a", "; }", "AbstractFloat = 0x1.4p+1");
	check_value("2 override", "override o = 1; override p = ", "o", ";", "i32 override");
	check_value("2 let", "fn f() { let x: f32 = 1.0; _ = ", "x", "; }", "f32 runtime");
	check_value("2 parameter", "fn f(p: i32) { _ = ", "p", "; }", "i32 runtime");
	check_value("2 variable", "var<private> v: i32; fn f() { _ = ", "v", "; }", "i32 runtime");
	check_value("2 function variable", "fn f() { var v: u32; _ = ", "v", "; }", "u32 runtime");
	check_place("2 variable itself", "var<private> v: i32; fn f() { _ = ", "v", "; }", "ref<private,i32,read_write> runtime");
	check_value("2 type name", "alias a = ", "i32", ";", "i32 none");
	check_value("2 untyped let", "fn f() { let x = 1; _ = ", "x", "; }", "i32 runtime");
	check_place("2 untyped var", "fn f() { var x = 1; _ = ", "x", "; }", "ref<function,i32,read_write> runtime");
	check_value("2 call", "const c = ", "abs(1)", ";", "AbstractInt = 1");
	check_value("2 const of a call", "const a = abs(1); const c = ", "a", ";", "AbstractInt = 1");
	check_value("2 call as an operand", "const c = ", "1 + abs(1)", ";", "AbstractInt = 2");
}

/* 3: values taken from references, and what is no value. */
static void
check_loads(void)
{
	check_value("3 load", "var<private> v: i32; fn f() { _ = ", "v", " + 1; }", "i32 runtime");
	check_value("3 sum", "var<private> v: i32; fn f() { _ = ", "v + 1", "; }", "i32 runtime");
	check_value("3 storage load", "var<storage> v: u32; fn f() { _ = ", "v", " + 1u; }", "u32 runtime");
	check_split("3 type", "const c = ", "i32", ";", NOT_VALUE);
	check_split("3 type operand", "fn f() { _ = ", "i32", " + 1; }", NOT_VALUE);
	check_split("3 function name", "fn g() {} fn f() { _ = ", "g", " + 1; }", NOT_VALUE);
	check_split("3 predeclared function", "const c = ", "abs", ";", NOT_VALUE);
	check_split("3 alias", "alias a = f32; const c = -", "a", ";", NOT_VALUE);
	check_split("3 atomic", "var<workgroup> a: atomic<i32>; fn f() { _ = ", "a", " + 1; }", NOT_READ);
	check_split("3 runtime array", "var<storage> r: array<i32>; fn f() { _ = ", "r", " + 1; }", NOT_READ);
	check_split("3 texture", "var t: texture_2d<f32>; fn f() { _ = ", "t == t", "; }", NOT_OPERATOR);
	check_split("3 pointer", "fn f(p: ptr<function, i32>) { _ = ", "p + 1", "; }", NOT_OPERATOR);
	check_split("3 structure", "struct S { a: i32 } var<private> s: S; fn f() { _ = ", "s == s", "; }", NOT_OPERATOR);
	check_split("3 value as type", "const c = 1; alias a = ", "c", ";", "this is not a type");
}

/* 4: the unary operators. */
static void
check_unary(void)
{
	check_value("4 minus", "const c = ", "-1", ";", "AbstractInt = -1");
	check_value("4 minus twice", "const c = ", "- -5", ";", "AbstractInt = 5");
	check_value("4 minus float", "const c = ", "-1.5f", ";", "f32 = -0x1.8p+0f");
	check_value("4 minus smallest", "const c = ", "-(-2147483647i - 1i)", ";", "i32 = -2147483648i");
	check_value("4 complement", "const c = ", "~5", ";", "AbstractInt = -6");
	check_value("4 complement u32", "const c = ", "~0u", ";", "u32 = 4294967295u");
	check_value("4 not", "const c = ", "!true", ";", "bool = false");
	check_value("4 runtime", "fn f(a: i32) { _ = ", "-a", "; }", "i32 runtime");
	check_value("4 override", "override o = 1; override p = ", "-o", ";", "i32 override");
	check_value("4 vector", "fn f(a: vec3f) { _ = ", "-a", "; }", "vec3<f32> runtime");
	check_value("4 vector not", "fn f(a: vec2<bool>) { _ = ", "!a", "; }", "vec2<bool> runtime");
	check_value("4 pointer", "fn f(p: ptr<function, i32>) { _ = ", "*p", "; }", "i32 runtime");
	check_split("4 minus u32", "const c = ", "-1u", ";", NOT_OPERATOR);
	check_split("4 minus bool", "const c = ", "-true", ";", NOT_OPERATOR);
	check_split("4 minus matrix", "fn f(m: mat2x2f) { _ = ", "-m", "; }", NOT_OPERATOR);
	check_split("4 complement float", "const c = ", "~1.5", ";", NOT_OPERATOR);
	check_split("4 complement bool", "const c = ", "~true", ";", NOT_OPERATOR);
	check_split("4 not integer", "const c = ", "!1", ";", NOT_OPERATOR);
	check_value("4 smallest abstract", "const c = ", "-(-9223372036854775807 - 1)", ";", "AbstractInt = -9223372036854775808");
}

/* The values of the table of constants. */
static void
check_table_values(void)
{
	static const struct {
		const char *expression;
		const char *wanted;
	} rows[] = {
		{ "(3 + 1) * 2", "AbstractInt = 8" },
		{ "7 / 2", "AbstractInt = 3" },
		{ "-7 / 2", "AbstractInt = -3" },
		{ "-7 % 3", "AbstractInt = -1" },
		{ "-7.5 % 2", "AbstractFloat = -0x1.8p+0" },
		{ "1 + 2.5", "AbstractFloat = 0x1.cp+1" },
		{ "0.1f + 0.2f", "f32 = 0x1.333334p-2f" },
		{ "2147483647i + 1i", "i32 = -2147483648i" },
		{ "0u - 1u", "u32 = 4294967295u" },
		{ "~0u >> 28", "u32 = 15u" },
		{ "1 << 2u", "AbstractInt = 4" },
		{ "1 < 2 && 3.0 == 3", "bool = true" },
		{ "true || (1 / 0 == 1)", "bool = true" },
		{ "(5 & 3) | (8 ^ 0)", "AbstractInt = 9" },
		{ "0x1ffffffff / 8", "AbstractInt = 1073741823" },
		{ "1u << 31", "u32 = 2147483648u" },
		{ "-8 >> 1", "AbstractInt = -4" },
		{ "-8i >> 1", "i32 = -4i" },
		{ "2147483647i * 2i", "i32 = -2i" },
		{ "1 - 1.0", "AbstractFloat = 0x0p+0" },
		{ "3 * 4u", "u32 = 12u" },
		{ "10 % 3i", "i32 = 1i" },
		{ "1 == 1.0", "bool = true" },
		{ "2 >= 3", "bool = false" },
		{ "true & false", "bool = false" },
		{ "true != false", "bool = true" }
	};
	size_t index;

	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++)
		check_value(rows[index].expression, "const c = ", rows[index].expression, ";", rows[index].wanted);
}

/* The errors of the table. */
static void
check_table_errors(void)
{
	check_split("e1", "const c = ", "1 / 0", ";", ZERO_DIVIDE);
	check_split("e2", "fn f(x: i32) { let y: i32 = ", "x % 0", "; }", ZERO_DIVIDE);
	check_split("e3", "fn f(x: i32) { let y: i32 = ", "x << 32", "; }", SHIFT_WIDE);
	check_split("e4", "const c = ", "(-2147483647i - 1i) / -1i", ";", NOT_I32);
	check_split("e5", "const c = ", "9223372036854775807 + 1", ";", NOT_64);
	check_split("e6", "const c = ", "-1u", ";", NOT_OPERATOR);
	check_split("e7", "const c = ", "(1 - 2)", " + 1u;", NOT_U32);
	check_split("e8", "const c: u32 = ", "-1", ";", NOT_U32);
	check_split("e9", "const c: i32 = ", "1.0", ";", NOT_TYPE);
	check_split("e10", "override x = 1; const c = ", "x + 1", ";", NOT_CONST);
	check_split("e11", "var<private> v: i32; override x = ", "v", ";", NOT_OVERRIDE);
	check_split("e12", "const c = ", "i32", ";", NOT_VALUE);
	check_split("e13", "", "const_assert 1 > 2", ";", ASSERTION);
	check_split("e14", "const c = ", "0x1ffffffff", " / 8u;", NOT_U32);
	check_split("e15", "const c = ", "1.0 + 1i", ";", NOT_OPERATOR);
	check_split("e16", "const c = ", "true + 1", ";", NOT_OPERATOR);
	check_split("e17", "const c = ", "3e38f * 2.0f", ";", NOT_F32);
	check_split("e18", "const c = ", "1.0 / 0.0", ";", ZERO_DIVIDE);
	check_split("e19", "const c = ", "1i << 31", ";", SHIFT_LOSES);
	check_split("e20", "const c = ", "1 << 63", ";", SHIFT_LOSES);
	check_split("e21", "const c = ", "1u >> 32", ";", SHIFT_WIDE);
}

/* 6: the right side alone that is known refuses a divisor of zero and a shift too wide. */
static void
check_one_side(void)
{
	check_split("6 divide", "fn f(x: u32) { _ = ", "x / 0", "; }", ZERO_DIVIDE);
	check_split("6 remainder override", "override o = 1; override p = ", "o % 0", ";", ZERO_DIVIDE);
	check_split("6 shift right", "fn f(x: u32) { _ = ", "x >> 32", "; }", SHIFT_WIDE);
	check_split("6 shift override", "override o = 1; override p = ", "o << 40", ";", SHIFT_WIDE);
	check_accepted("6 float divisor", "fn f(x: f32) { _ = x / 0.0; }");
	check_accepted("6 nonzero", "fn f(x: i32) { _ = x / 2; _ = x << 31; }");
	check_accepted("6 runtime divisor", "fn f(x: i32, y: i32) { _ = 1 / x; _ = x / y; }");
}

/* 7: the right side of && and || is not evaluated when the left decides. */
static void
check_short_circuit(void)
{
	check_value("7 and", "const c = ", "false && (1 / 0 == 1)", ";", "bool = false");
	check_value("7 or", "const c = ", "true || (1 / 0 == 1)", ";", "bool = true");
	check_value("7 and true", "const c = ", "true && (2 == 2)", ";", "bool = true");
	check_value("7 or false", "const c = ", "false || false", ";", "bool = false");
	check_value("7 not evaluated", "const c = ", "false && (10i < 5 / 0)", ";", "bool = false");
	check_value("7 nested", "const c = ", "false && (false || (1 / 0 == 1))", ";", "bool = false");
	check_value("7 deeper", "const c = ", "true && (false && (1 / 0 == 1))", ";", "bool = false");
	check_value("7 shift", "const c = ", "false && (1u << 40 == 0u)", ";", "bool = false");
	check_split("7 evaluated and", "const c = true && (", "1 / 0", " == 1);", ZERO_DIVIDE);
	check_split("7 evaluated or", "const c = false || (", "1 / 0", " == 1);", ZERO_DIVIDE);
	check_split("7 after", "const c = (false && (1 == 2)) || (", "1 / 0", " == 1);", ZERO_DIVIDE);
	check_split("7 type", "const c = ", "false && 1", ";", NOT_OPERATOR);
	check_split("7 vector", "fn f(a: vec2<bool>) { _ = ", "a && a", "; }", NOT_OPERATOR);
	check_split("7 template", "const c = false && (array<i32, ", "1 / 0", ">()[0] == 1);", ZERO_DIVIDE);
	check_split("7 override", "override a = 1; const b = ", "false && (a == 1)", ";", NOT_CONST);
	check_accepted("7 override override", "override a = 1; override b = false && (a == 1);");
	check_value("7 runtime", "fn f(x: bool) { _ = ", "false && x", "; }", "bool runtime");
	check_value("7 runtime or", "fn f(x: bool) { _ = ", "true || x", "; }", "bool runtime");
	check_value("7 runtime left", "fn f(x: bool) { _ = ", "x && false", "; }", "bool runtime");
	check_value("7 call on the left", "const c = ", "all(true) && (1 == 1)", ";", "bool = true");
	check_value("7 call on the left that decides", "const c = ", "all(false) && (1 / 0 == 1)", ";", "bool = false");
}

/* 8: a const takes a constant value, converted to its written type. */
static void
check_constants(void)
{
	check_value("8 untyped", "const a = ", "4", "; const c = a;", "AbstractInt = 4");
	check_value("8 i32", "const a: i32 = ", "4", ";", "i32 = 4i");
	check_value("8 f32", "const a: f32 = ", "4", ";", "f32 = 0x1p+2f");
	check_value("8 kept", "const a: u32 = 4; const c = ", "a", " + 1;", "u32 = 4u");
	check_split("8 variable", "var<private> v: i32; const c = ", "v", ";", NOT_CONST);
	check_split("8 parameter", "fn f(p: i32) { const c = ", "p", "; }", NOT_CONST);
	check_split("8 let", "fn f(p: i32) { let x: i32 = p; const c = ", "x + 1", "; }", NOT_CONST);
	check_split("8 override", "override o = 1; const c = ", "o", ";", NOT_CONST);
	check_split("8 sampler", "const c: ", "sampler", " = 1;", "a constant must have a constructible type");
	check_split("8 kind", "const c: u32 = ", "1i", ";", NOT_TYPE);
	check_accepted("8 call with a written type", "const c: i32 = abs(1);");
}

/* 9: an override takes a constant or an override value; without a type it takes the value's concrete one. */
static void
check_overrides(void)
{
	check_value("9 integer", "override a = ", "1", ";", "i32 = 1i");
	check_value("9 float", "override b = ", "1.5", ";", "f32 = 0x1.8p+0f");
	check_value("9 typed", "override d: u32 = ", "1 + 2", ";", "u32 = 3u");
	check_value("9 bool", "override e = ", "1 < 2", ";", "bool = true");
	check_value("9 override", "override b = 1.5; override c = ", "b * 2", ";", "f32 override");
	check_value("9 type", "override a = 2u; override b = ", "a", ";", "u32 override");
	check_value("9 name", "override a = 1.5; fn f() { _ = ", "a", "; }", "f32 override");
	check_split("9 variable", "var<private> v: i32; override x = ", "v", ";", NOT_OVERRIDE);
	check_split("9 value", "override x: i32 = ", "1.5", ";", NOT_TYPE);
	check_split("9 too large", "override x = ", "2147483648", ";", NOT_I32);
}

/* 10: a const_assert needs a constant true bool. */
static void
check_assertions(void)
{
	check_accepted("10 module", "const_assert 1 < 2;");
	check_accepted("10 function", "const n = 2; fn f() { const_assert n == 2; }");
	check_accepted("10 parenthesised", "const_assert(true || false);");
	check_accepted("10 call in an assert", "const_assert all(true);");
	check_split("10 false", "", "const_assert 1 > 2", ";", ASSERTION);
	check_split("10 function false", "fn f() { ", "const_assert false", "; }", ASSERTION);
	check_split("10 type", "const_assert ", "1", ";", NOT_TYPE);
	check_split("10 vector", "var<private> v: vec2<bool>; const_assert ", "v", ";", NOT_TYPE);
	check_split("10 override", "override o = 1; const_assert ", "o == 1", ";", NOT_CONST);
	check_split("10 variable", "var<private> v: bool; const_assert ", "v", ";", NOT_CONST);
}

/* 11: the size of an array. */
static void
check_counts(void)
{
	check_value("11 half", "const n = (3 + 1) * 2; alias A = array<f32, ", "n / 2", ">;", "i32 = 4i");
	check_value("11 u32", "alias a = array<f32, ", "2u * 2u", ">;", "u32 = 4u");
	check_accepted("11 module", "const n = (3 + 1) * 2; alias A = array<f32, n / 2>;");
	check_accepted("11 override", "override o = 1; var<workgroup> v: array<i32, o * 2>;");
	check_accepted("11 load", "override o = 1; var<workgroup> v: array<i32, (o)>;");
	check_split("11 zero", "alias a = array<i32, ", "1 - 1", ">;", LEAST);
	check_split("11 negative", "alias a = array<i32, ", "-1 * 2", ">;", LEAST);
	check_split("11 float", "alias a = array<i32, ", "1.0 + 1.0", ">;", NOT_COUNT);
	check_split("11 bool", "alias a = array<i32, ", "1 == 1", ">;", NOT_COUNT);
	check_split("11 variable", "var<private> v: i32; alias a = array<i32, ", "v + 1", ">;", NOT_OVERRIDE);
	check_split("11 large", "alias a = array<i32, ", "2147483647 + 1", ">;", NOT_I32);
	check_split("11 type", "alias a = array<i32, ", "i32", ">;", NOT_VALUE);
}

/* 12: the values of the attributes of a member. */
static void
check_attributes(void)
{
	check_value("12 align", "struct S { @align(", "8 * 2", ") a: i32 }", "i32 = 16i");
	check_value("12 size", "struct S { @size(", "2u + 2u", ") a: i32 }", "u32 = 4u");
	check_split("12 float", "struct S { @align(", "1.0 * 2", ") a: i32 }", NOT_INTEGER);
	check_split("12 bool", "struct S { @size(", "!true", ") a: i32 }", NOT_INTEGER);
	check_split("12 override", "override o = 4; struct S { @align(", "o * 2", ") a: i32 }", NOT_CONST);
	check_split("12 runtime", "var<private> v: i32; struct S { @align(", "v", ") a: i32 }", NOT_CONST);
	check_split("12 zero", "struct S { @size(", "1 - 1", ") a: i32 }", POSITIVE);
	check_split("12 negative", "struct S { @align(", "-4", ") a: i32 }", POSITIVE);
	check_split("12 large", "struct S { @align(", "4294967295", ") a: i32 }", NOT_I32);
	check_accepted("12 call as an alignment", "struct S { @align(abs(16)) a: i32 }");
	check_split("12 call that is no constant", "fn f() -> i32 { return 16; } struct S { @align(", "f()", ") a: i32 }", NOT_CONST);
	check_split("12 call that is no constant size", "var<storage> r: array<u32>; struct S { @size(", "arrayLength(&r)", ") a: i32 }", NOT_CONST);
}

/* The type an expression is taken as. */
static void
check_uses(void)
{
	check_value("13 f32", "fn f(x: f32) { _ = x + ", "1", "; }", "f32 = 0x1p+0f");
	check_value("13 vector", "fn f(v: vec3f) { _ = v * ", "2", "; }", "f32 = 0x1p+1f");
	check_value("13 shift", "fn f(u: u32) { _ = ", "1", " << u; }", "i32 = 1i");
	check_taken("13 shift own", "fn f(u: u32) { _ = ", "1", " << u; }", "AbstractInt", "i32");
	check_taken("13 shift right", "const c = 1 << ", "2", ";", "AbstractInt", "u32");
	check_taken("13 variable", "var<private> v: i32; fn f() { _ = ", "v", " + 1; }", "ref<private,i32,read_write>", "i32");
	check_taken("13 matrix scalar", "fn f(m: mat2x2f) { _ = m * ", "2", "; }", "AbstractInt", "f32");
	check_taken("13 matrix", "fn f(m: mat2x3f, v: vec2f) { _ = ", "m", " * v; }", "mat2x3<f32>", "mat2x3<f32>");
	check_taken("13 comparison", "fn f(x: u32) { _ = x < ", "2", "; }", "AbstractInt", "u32");
	check_taken("13 discarded", "fn f(x: u32) { _ = ", "x + 1u", "; }", "u32", "u32");
	check_taken("13 const", "const a: f32 = ", "1 + 1", ";", "AbstractInt", "f32");
	check_taken("13 decides", "const c = false && ", "(1 == 2)", ";", "bool", "bool");
}

/* The operand types of the operator table. */
enum operand {
	T_B, T_N, T_X, T_I, T_U, T_F, T_VB, T_VI, T_VU, T_VF, T_V3F, T_M23, T_M32, T_M22,
	T_COUNT,
	R_V3B = T_COUNT, R_M33
};

/* One pair of operand types the language takes, and its result. */
struct allowed {
	uint8_t left;
	uint8_t right;
	uint8_t result;
};

/* The pairs of each group of operators, written from the language's rules. */
static const struct allowed arithmetic[] = {
	{ T_N, T_N, T_N }, { T_N, T_X, T_X }, { T_N, T_I, T_I }, { T_N, T_U, T_U }, { T_N, T_F, T_F },
	{ T_X, T_N, T_X }, { T_X, T_X, T_X }, { T_X, T_F, T_F }, { T_I, T_N, T_I }, { T_I, T_I, T_I },
	{ T_U, T_N, T_U }, { T_U, T_U, T_U }, { T_F, T_N, T_F }, { T_F, T_X, T_F }, { T_F, T_F, T_F },
	{ T_VI, T_VI, T_VI }, { T_VU, T_VU, T_VU }, { T_VF, T_VF, T_VF }, { T_V3F, T_V3F, T_V3F },
	{ T_VI, T_N, T_VI }, { T_VI, T_I, T_VI }, { T_N, T_VI, T_VI }, { T_I, T_VI, T_VI },
	{ T_VU, T_N, T_VU }, { T_VU, T_U, T_VU }, { T_N, T_VU, T_VU }, { T_U, T_VU, T_VU },
	{ T_VF, T_N, T_VF }, { T_VF, T_X, T_VF }, { T_VF, T_F, T_VF },
	{ T_N, T_VF, T_VF }, { T_X, T_VF, T_VF }, { T_F, T_VF, T_VF },
	{ T_V3F, T_N, T_V3F }, { T_V3F, T_X, T_V3F }, { T_V3F, T_F, T_V3F },
	{ T_N, T_V3F, T_V3F }, { T_X, T_V3F, T_V3F }, { T_F, T_V3F, T_V3F }
};
static const struct allowed matrix_sums[] = {
	{ T_M23, T_M23, T_M23 }, { T_M32, T_M32, T_M32 }, { T_M22, T_M22, T_M22 }
};
static const struct allowed matrix_products[] = {
	{ T_M23, T_N, T_M23 }, { T_M23, T_X, T_M23 }, { T_M23, T_F, T_M23 },
	{ T_N, T_M23, T_M23 }, { T_X, T_M23, T_M23 }, { T_F, T_M23, T_M23 },
	{ T_M32, T_N, T_M32 }, { T_M32, T_X, T_M32 }, { T_M32, T_F, T_M32 },
	{ T_N, T_M32, T_M32 }, { T_X, T_M32, T_M32 }, { T_F, T_M32, T_M32 },
	{ T_M22, T_N, T_M22 }, { T_M22, T_X, T_M22 }, { T_M22, T_F, T_M22 },
	{ T_N, T_M22, T_M22 }, { T_X, T_M22, T_M22 }, { T_F, T_M22, T_M22 },
	{ T_M23, T_VF, T_V3F }, { T_M32, T_V3F, T_VF }, { T_M22, T_VF, T_VF },
	{ T_V3F, T_M23, T_VF }, { T_VF, T_M32, T_V3F }, { T_VF, T_M22, T_VF },
	{ T_M23, T_M32, R_M33 }, { T_M23, T_M22, T_M23 }, { T_M32, T_M23, T_M22 },
	{ T_M22, T_M32, T_M32 }, { T_M22, T_M22, T_M22 }
};
static const struct allowed equalities[] = {
	{ T_N, T_N, T_B }, { T_N, T_X, T_B }, { T_N, T_I, T_B }, { T_N, T_U, T_B }, { T_N, T_F, T_B },
	{ T_X, T_N, T_B }, { T_X, T_X, T_B }, { T_X, T_F, T_B }, { T_I, T_N, T_B }, { T_I, T_I, T_B },
	{ T_U, T_N, T_B }, { T_U, T_U, T_B }, { T_F, T_N, T_B }, { T_F, T_X, T_B }, { T_F, T_F, T_B },
	{ T_B, T_B, T_B }, { T_VB, T_VB, T_VB }, { T_VI, T_VI, T_VB }, { T_VU, T_VU, T_VB }, { T_VF, T_VF, T_VB },
	{ T_V3F, T_V3F, R_V3B }
};
static const struct allowed orderings[] = {
	{ T_N, T_N, T_B }, { T_N, T_X, T_B }, { T_N, T_I, T_B }, { T_N, T_U, T_B }, { T_N, T_F, T_B },
	{ T_X, T_N, T_B }, { T_X, T_X, T_B }, { T_X, T_F, T_B }, { T_I, T_N, T_B }, { T_I, T_I, T_B },
	{ T_U, T_N, T_B }, { T_U, T_U, T_B }, { T_F, T_N, T_B }, { T_F, T_X, T_B }, { T_F, T_F, T_B },
	{ T_VI, T_VI, T_VB }, { T_VU, T_VU, T_VB }, { T_VF, T_VF, T_VB }, { T_V3F, T_V3F, R_V3B }
};
static const struct allowed ands_ors[] = {
	{ T_N, T_N, T_N }, { T_N, T_I, T_I }, { T_N, T_U, T_U }, { T_I, T_N, T_I }, { T_I, T_I, T_I },
	{ T_U, T_N, T_U }, { T_U, T_U, T_U }, { T_B, T_B, T_B }, { T_VI, T_VI, T_VI }, { T_VU, T_VU, T_VU },
	{ T_VB, T_VB, T_VB }
};
static const struct allowed exclusive_ors[] = {
	{ T_N, T_N, T_N }, { T_N, T_I, T_I }, { T_N, T_U, T_U }, { T_I, T_N, T_I }, { T_I, T_I, T_I },
	{ T_U, T_N, T_U }, { T_U, T_U, T_U }, { T_VI, T_VI, T_VI }, { T_VU, T_VU, T_VU }
};
static const struct allowed shifts[] = {
	{ T_N, T_N, T_N }, { T_N, T_U, T_I }, { T_I, T_N, T_I }, { T_I, T_U, T_I },
	{ T_U, T_N, T_U }, { T_U, T_U, T_U }, { T_VI, T_VU, T_VI }, { T_VU, T_VU, T_VU }
};
static const struct allowed logical[] = {
	{ T_B, T_B, T_B }
};

/* The result of a pair in a list, or -1. */
static int
find_allowed(
	const struct allowed *list,
	size_t count,
	int left,
	int right)
{
	size_t index;

	for (index = 0; index < count; index++) {
		if (list[index].left == left && list[index].right == right)
			return list[index].result;
	}
	return -1;
}

/* Every binary operator over every pair of operand types. */
static void
check_operators(void)
{
	static const char *const operators[] = {
		"+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "&", "|", "^", "<<", ">>", "&&", "||"
	};
	static const char *const types[] = {
		"bool", "", "", "i32", "u32", "f32", "vec2<bool>", "vec2<i32>", "vec2<u32>", "vec2<f32>", "vec3<f32>",
		"mat2x3<f32>", "mat3x2<f32>", "mat2x2<f32>"
	};
	static const char *const answers[] = {
		"bool", "AbstractInt", "AbstractFloat", "i32", "u32", "f32", "vec2<bool>", "vec2<i32>", "vec2<u32>",
		"vec2<f32>", "vec3<f32>", "mat2x3<f32>", "mat3x2<f32>", "mat2x2<f32>", "vec3<bool>", "mat3x3<f32>"
	};
	static const char *const literals[] = { "1", "1.5" };
	static char source[512];
	static char prefix[256];
	static char expression[64];
	static struct text written;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	const char *left_name;
	const char *right_name;
	char left_parameter[64];
	char right_parameter[64];
	uint32_t node;
	int result;
	int left;
	int right;
	size_t operator;
	long pairs;

	pairs = 0;
	for (operator = 0; operator < 18U; operator++) {
		for (left = 0; left < T_COUNT; left++) {
			for (right = 0; right < T_COUNT; right++) {
				left_name = "a";
				right_name = "b";
				left_parameter[0] = '\0';
				right_parameter[0] = '\0';
				if (left == T_N || left == T_X)
					left_name = literals[left - T_N];
				else
					snprintf(left_parameter, sizeof(left_parameter), "a: %s,", types[left]);
				if (right == T_N || right == T_X)
					right_name = literals[right - T_N];
				else
					snprintf(right_parameter, sizeof(right_parameter), "b: %s,", types[right]);
				snprintf(prefix, sizeof(prefix), "fn f(%s%s) { _ = ", left_parameter, right_parameter);
				snprintf(expression, sizeof(expression), "%s %s %s", left_name, operators[operator], right_name);
				snprintf(source, sizeof(source), "%s%s; }", prefix, expression);

				result = -1;
				switch (operator) {
				case 0: case 1:
					result = find_allowed(arithmetic, sizeof(arithmetic) / sizeof(arithmetic[0]), left, right);
					if (result < 0)
						result = find_allowed(matrix_sums, sizeof(matrix_sums) / sizeof(matrix_sums[0]), left, right);
					break;
				case 2:
					result = find_allowed(arithmetic, sizeof(arithmetic) / sizeof(arithmetic[0]), left, right);
					if (result < 0)
						result = find_allowed(matrix_products, sizeof(matrix_products) / sizeof(matrix_products[0]), left, right);
					break;
				case 3: case 4:
					result = find_allowed(arithmetic, sizeof(arithmetic) / sizeof(arithmetic[0]), left, right);
					break;
				case 5: case 6:
					result = find_allowed(equalities, sizeof(equalities) / sizeof(equalities[0]), left, right);
					break;
				case 7: case 8: case 9: case 10:
					result = find_allowed(orderings, sizeof(orderings) / sizeof(orderings[0]), left, right);
					break;
				case 11: case 12:
					result = find_allowed(ands_ors, sizeof(ands_ors) / sizeof(ands_ors[0]), left, right);
					break;
				case 13:
					result = find_allowed(exclusive_ors, sizeof(exclusive_ors) / sizeof(exclusive_ors[0]), left, right);
					break;
				case 14: case 15:
					result = find_allowed(shifts, sizeof(shifts) / sizeof(shifts[0]), left, right);
					break;
				default:
					result = find_allowed(logical, sizeof(logical) / sizeof(logical[0]), left, right);
					break;
				}
				pairs++;

				if (result < 0) {
					check_error("operator", source, (uint32_t)strlen(prefix), (uint32_t)strlen(expression), NOT_OPERATOR);
					continue;
				}
				checked = check_source("operator", source, &module);
				if (checked == NULL)
					continue;
				node = find_expression(module, strlen(prefix), strlen(prefix) + strlen(expression));
				written.length = 0;
				written.bytes[0] = '\0';
				if (node != 0U)
					write_type(&written, checked, checked->node_types[node]);
				check(strcmp(written.bytes, answers[result]) == 0, "operator", source);
				if (strcmp(written.bytes, answers[result]) != 0)
					printf("  wanted '%s' got '%s'\n", answers[result], written.bytes);
				wgsl_checked_free(checked);
				wgsl_module_free(module);
			}
		}
	}
	printf("operators: %ld pairs\n", pairs);
}

/* Gives an operand node a constant value of its type, made from numbers. */
static uint32_t
make_value(
	struct wgsl_checker *checker,
	uint32_t node,
	const double *numbers,
	uint32_t count)
{
	union wgsl_slot slots[16];
	const struct wgsl_type *found;
	const char *why;
	uint32_t type;
	uint32_t kind;
	uint32_t number;
	uint32_t index;
	int status;

	type = checker->checked->node_uses[node];
	found = wgsl_type_at(&checker->checked->types, type);
	kind = type;
	if (found->kind == WGSL_TYPE_VECTOR || found->kind == WGSL_TYPE_MATRIX)
		kind = found->element;
	for (index = 0; index < count; index++) {
		if (kind == WGSL_TYPE_F32 || kind == WGSL_TYPE_ABSTRACT_FLOAT)
			slots[index].number = numbers[index];
		else
			slots[index].integer = (int64_t)numbers[index];
	}
	number = 0;
	status = wgsl_value_make(&checker->checked->values, &checker->checked->types, type, slots, &number, &why);
	check(status == 0, "flat", "a value is made");
	checker->checked->node_constants[node] = number;
	checker->checked->node_stages[node] = WGSL_STAGE_CONST;
	return number;
}

/*
 * The values of operators over vectors and matrices, which have no constant
 * expression to write them yet: the operands of a checked expression are
 * given constants and the operator is applied again.  A NULL side stays as it
 * was checked.  text is the refusal expected, or NULL.
 */
static void
check_flat_operator(
	const char *label,
	const char *source,
	const char *expression,
	const double *left,
	uint32_t left_count,
	const double *right,
	uint32_t right_count,
	const double *wanted,
	uint32_t wanted_count,
	const char *text)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_checker checker;
	struct wgsl_error error;
	const struct wgsl_node *node;
	const struct wgsl_type *found;
	union wgsl_slot slot;
	const char *at;
	uint32_t binary;
	uint32_t type;
	uint32_t kind;
	uint32_t index;
	int status;

	checked = check_source(label, source, &module);
	if (checked == NULL)
		return;
	at = strstr(source, expression);
	binary = find_expression(module, (size_t)(at - source), (size_t)(at - source) + strlen(expression));
	check(binary != 0U, label, "the expression is there");
	node = &module->nodes[binary];
	memset(&checker, 0, sizeof(checker));
	checker.checked = checked;
	checker.error = &error;
	checker.guards = calloc(module->node_count, sizeof(*checker.guards));
	checker.quiet = calloc(module->node_count, sizeof(*checker.quiet));
	if (left != NULL)
		make_value(&checker, node->a, left, left_count);
	if (node->kind == WGSL_NODE_BINARY && right != NULL)
		make_value(&checker, node->b, right, right_count);

	memset(&error, 0, sizeof(error));
	if (node->kind == WGSL_NODE_BINARY)
		status = wgsl_operator_binary(&checker, binary);
	else
		status = wgsl_operator_unary(&checker, binary);
	if (text != NULL) {
		check(status == EINVAL && strcmp(error.text, text) == 0, label, source);
		if (status != EINVAL || strcmp(error.text, text) != 0)
			printf("  status %d '%s'\n", status, error.text);
	} else {
		check(status == 0 && checked->node_constants[binary] != 0U, label, source);
		if (status == 0 && checked->node_constants[binary] != 0U) {
			type = checked->node_types[binary];
			found = wgsl_type_at(&checked->types, type);
			kind = found->element;
			for (index = 0; index < wanted_count; index++) {
				slot = wgsl_value_slot(&checked->values, checked->node_constants[binary], index);
				if (kind == WGSL_TYPE_F32)
					check(slot.number == wanted[index], label, "the number");
				else
					check(slot.integer == (int64_t)wanted[index], label, "the integer");
			}
		} else {
			printf("  status %d '%s'\n", status, error.text);
		}
	}
	free(checker.guards);
	free(checker.quiet);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Vectors and matrices: each component, the products by columns, and the refusals of one component. */
static void
check_flat(void)
{
	static const double a[] = { 1, 2, 3, 4, 5, 6 };		/* mat2x3: columns (1,2,3) and (4,5,6) */
	static const double b[] = { 7, 8, 9, 10, 11, 12 };	/* mat3x2: columns (7,8), (9,10), (11,12) */
	static const double product[] = { 39, 54, 69, 49, 68, 87, 59, 82, 105 };
	static const double columns[] = { 39, 54, 69 };
	static const double row[] = { 14, 32 };
	static const double v[] = { 1, 2, 3 };
	static const double ten[] = { 10 };
	static const double less[] = { -9, -8, -7 };
	static const double more[] = { 9, 8, 7 };
	static const double sum[] = { 8, 10, 12, 14, 16, 18 };
	static const double twice[] = { 2, 4, 6, 8, 10, 12 };
	static const double sixty[] = { 10, 20, 30, 40, 50, 60 };
	static const double first[] = { 1, 5, 3 };
	static const double second[] = { 2, 4, 3 };
	static const double order[] = { 1, 0, 0 };
	static const double divided[] = { 4, 6 };
	static const double zero[] = { 2, 0 };
	static const double shifted[] = { 1, 2 };
	static const double wide[] = { 3, 32 };
	static const double negated[] = { -1, -2, -3 };

	check_flat_operator("flat matrix product", "fn f(a: mat2x3f, b: mat3x2f) { _ = a * b; }", "a * b", a, 6, b, 6, product, 9, NULL);
	check_flat_operator("flat matrix vector", "fn f(a: mat2x3f, b: vec2f) { _ = a * b; }", "a * b", a, 6, b, 2, columns, 3, NULL);
	check_flat_operator("flat vector matrix", "fn f(a: vec3f, b: mat2x3f) { _ = a * b; }", "a * b", v, 3, a, 6, row, 2, NULL);
	check_flat_operator("flat matrix sum", "fn f(a: mat2x3f, b: mat2x3f) { _ = a + b; }", "a + b", a, 6, b, 6, sum, 6, NULL);
	check_flat_operator("flat matrix scalar", "fn f(a: mat2x3f, b: f32) { _ = a * b; }", "a * b", a, 6, ten, 1, sixty, 6, NULL);
	check_flat_operator("flat scalar matrix", "fn f(a: f32, b: mat2x3f) { _ = a * b; }", "a * b", v + 1, 1, a, 6, twice, 6, NULL);
	check_flat_operator("flat vector less", "fn f(a: vec3f, b: f32) { _ = a - b; }", "a - b", v, 3, ten, 1, less, 3, NULL);
	check_flat_operator("flat vector more", "fn f(a: f32, b: vec3f) { _ = a - b; }", "a - b", ten, 1, v, 3, more, 3, NULL);
	check_flat_operator("flat comparison", "fn f(a: vec3<i32>, b: vec3<i32>) { _ = a < b; }", "a < b", first, 3, second, 3, order, 3, NULL);
	check_flat_operator("flat divide", "fn f(a: vec2<i32>, b: vec2<i32>) { _ = a / b; }", "a / b", divided, 2, zero, 2, NULL, 0, ZERO_DIVIDE);
	check_flat_operator("flat one side", "fn f(a: vec2<i32>, b: vec2<i32>) { _ = a / b; }", "a / b", NULL, 0, zero, 2, NULL, 0, ZERO_DIVIDE);
	check_flat_operator("flat shift", "fn f(a: vec2<u32>, b: vec2<u32>) { _ = a << b; }", "a << b", shifted, 2, wide, 2, NULL, 0, SHIFT_WIDE);
	check_flat_operator("flat one side shift", "fn f(a: vec2<u32>, b: vec2<u32>) { _ = a >> b; }", "a >> b", NULL, 0, wide, 2, NULL, 0, SHIFT_WIDE);
	check_flat_operator("flat negation", "fn f(a: vec3<i32>) { _ = -a; }", "-a", v, 3, NULL, 0, negated, 3, NULL);
}

/* The parts of memory, as the table of their types writes them. */
static void
check_part_table(void)
{
#define TABLE_BEFORE "struct S { a: vec3f, b: array<i32, 4> } @group(0) @binding(0) var<storage, read_write> s: S; " \
	"var<private> m: mat2x3f; fn f() { let i = 1u; "

	check_place("t s.a", TABLE_BEFORE "_ = ", "s.a", "; }", "ref<storage,vec3<f32>,read_write> runtime");
	check_place("t s.a.y", TABLE_BEFORE "_ = ", "s.a.y", "; }", "ref<storage,f32,read_write> runtime");
	check_value("t zyx", TABLE_BEFORE "_ = ", "s.a.zyx", "; }", "vec3<f32> runtime");
	check_taken("t zyx base", TABLE_BEFORE "_ = ", "s.a", ".zyx; }", "ref<storage,vec3<f32>,read_write>", "vec3<f32>");
	check_place("t s.b[1]", TABLE_BEFORE "_ = ", "s.b[1]", "; }", "ref<storage,i32,read_write> runtime");
	check_place("t m[1]", TABLE_BEFORE "_ = ", "m[1]", "; }", "ref<private,vec3<f32>,read_write> runtime");
	check_place("t m[1][2]", TABLE_BEFORE "_ = ", "m[1][2]", "; }", "ref<private,f32,read_write> runtime");
	check_place("t &s.b", TABLE_BEFORE "_ = ", "&s.b", "; }", "ptr<storage,array<i32,4>,read_write> runtime");
	check_place("t (&s.b)[i]", TABLE_BEFORE "_ = ", "(&s.b)[i]", "; }", "ref<storage,i32,read_write> runtime");
	check_place("t *(&m)", TABLE_BEFORE "_ = ", "*(&m)", "; }", "ref<private,mat2x3<f32>,read_write> runtime");

	check_split("e w", TABLE_BEFORE "_ = s.a.", "w", "; }", NOT_COMPONENT);
	check_split("e xg", TABLE_BEFORE "_ = s.a.", "xg", "; }", NOT_COMPONENT);
	check_split("e c", TABLE_BEFORE "_ = s.", "c", "; }", NO_MEMBER);
	check_split("e 4", TABLE_BEFORE "_ = s.b[", "4", "]; }", OUT_OF_RANGE);
	check_split("e -1", TABLE_BEFORE "_ = s.b[", "-1", "]; }", OUT_OF_RANGE);
	check_split("e 1.0", TABLE_BEFORE "_ = s.b[", "1.0", "]; }", NOT_INDEX);
	check_split("e &x", TABLE_BEFORE "_ = &", "s.a.x", "; }", NO_PART_ADDRESS);
	check_split("e let", TABLE_BEFORE "let k = 1; ", "k", " = 2; }", NOT_ASSIGNABLE);
	check_split("e float", TABLE_BEFORE "s.a = ", "1.0", "; }", NOT_TYPE);
	check_split("e if", TABLE_BEFORE "if ", "1", " {} }", NOT_BOOL);
	check_split("e twice", TABLE_BEFORE "switch 1u { case 1: {} case ", "1u", ": {} default: {} } }", IN_SWITCH);
	check_split("e switch kind", TABLE_BEFORE "switch 1i { case ", "1u", ": {} default: {} } }", NOT_TYPE);
	check_split("e return type", "fn g() -> i32 { return ", "1.5", "; }", NOT_TYPE);
	check_split("e return value", "fn g() { return ", "1", "; }", RETURNS_NOTHING);
	check_split("e return none", "fn g() -> i32 { ", "return", "; }", MUST_RETURN);
#undef TABLE_BEFORE
}

/* 1 to 3: the components of a vector, of a value and of a reference. */
static void
check_components(void)
{
	check_value("p1 x", "fn f(v: vec3f) { _ = ", "v.x", "; }", "f32 runtime");
	check_value("p1 xyz", "fn f(v: vec3f) { _ = ", "v.xyz", "; }", "vec3<f32> runtime");
	check_value("p1 b", "fn f(v: vec3<u32>) { _ = ", "v.b", "; }", "u32 runtime");
	check_value("p1 wwww", "fn f(v: vec4i) { _ = ", "v.wwww", "; }", "vec4<i32> runtime");
	check_value("p1 rg", "fn f(v: vec2<bool>) { _ = ", "v.rg", "; }", "vec2<bool> runtime");
	check_value("p1 of swizzle", "fn f(v: vec3f) { _ = ", "v.zy.x", "; }", "f32 runtime");
	check_split("p1 past", "fn f(v: vec2f) { _ = v.", "z", "; }", NOT_COMPONENT);
	check_split("p1 past a", "fn f(v: vec3f) { _ = v.", "a", "; }", NOT_COMPONENT);
	check_split("p1 mixed", "fn f(v: vec4f) { _ = v.", "xr", "; }", NOT_COMPONENT);
	check_split("p1 five", "fn f(v: vec4f) { _ = v.", "xxxxx", "; }", NOT_COMPONENT);
	check_split("p1 letter", "fn f(v: vec4f) { _ = v.", "q", "; }", NOT_COMPONENT);
	check_place("p2 reference", "var<private> v: vec3f; fn f() { _ = ", "v.y", "; }", "ref<private,f32,read_write> runtime");
	check_place("p2 storage", "var<storage> v: vec4i; fn f() { _ = ", "v.a", "; }", "ref<storage,i32,read> runtime");
	check_value("p3 load", "var<private> v: vec3f; fn f() { _ = ", "v.xy", "; }", "vec2<f32> runtime");
	check_taken("p3 base", "var<private> v: vec3f; fn f() { _ = ", "v", ".xy; }", "ref<private,vec3<f32>,read_write>", "vec3<f32>");
	check_taken("p3 base one", "var<private> v: vec3f; fn f() { _ = ", "v", ".x; }", "ref<private,vec3<f32>,read_write>", "-");
	check_accepted("p3 write one", "fn f() { var a: vec3f; a.x = 1; a[2] = 2.0; }");
}

/* 4 and 12: the members of a structure, and what has no parts. */
static void
check_members(void)
{
#define MEMBER_BEFORE "struct T { n: u32 } struct S { a: vec3f, t: T, b: array<i32, 4> } "

	check_value("p4 value", MEMBER_BEFORE "fn f(s: S) { _ = ", "s.t.n", "; }", "u32 runtime");
	check_value("p4 value array", MEMBER_BEFORE "fn f(s: S) { _ = ", "s.b[0]", "; }", "i32 runtime");
	check_place("p4 reference", MEMBER_BEFORE "var<private> s: S; fn f() { _ = ", "s.t.n", "; }",
		    "ref<private,u32,read_write> runtime");
	check_place("p4 uniform", MEMBER_BEFORE "var<uniform> s: T; fn f() { _ = ", "s.n", "; }", "ref<uniform,u32,read> runtime");
	check_taken("p4 base", MEMBER_BEFORE "fn f(s: S) { _ = ", "s", ".a; }", "struct", "struct");
	check_split("p4 missing", MEMBER_BEFORE "fn f(s: S) { _ = s.", "n", "; }", NO_MEMBER);
	check_split("p12 scalar", "fn f(x: i32) { _ = ", "x", ".y; }", NO_NAMED_PARTS);
	check_split("p12 array", "fn f(x: ptr<function, array<i32, 2>>) { _ = ", "x", ".y; }", NO_NAMED_PARTS);
	check_split("p12 matrix", "fn f(x: mat2x2f) { _ = ", "x", ".x; }", NO_NAMED_PARTS);
	check_split("p12 index", "fn f(x: i32) { _ = ", "x", "[0]; }", NOT_INDEXED);
	check_split("p12 index struct", MEMBER_BEFORE "fn f(x: S) { _ = ", "x", "[0]; }", NOT_INDEXED);
	check_split("p12 type", "fn f() { _ = ", "i32", ".x; }", NOT_VALUE);
	check_split("p12 type index", "fn f() { _ = ", "i32", "[0]; }", NOT_VALUE);
#undef MEMBER_BEFORE
}

/* 5, 6 and 9: indexing, the range of a constant index and parts through a pointer. */
static void
check_indexes(void)
{
	check_value("p5 vector", "fn f(v: vec3f, i: i32) { _ = ", "v[i]", "; }", "f32 runtime");
	check_value("p5 matrix", "fn f(m: mat2x3f, i: u32) { _ = ", "m[i]", "; }", "vec3<f32> runtime");
	check_value("p5 array", "fn f(a: array<vec2u, 3>) { _ = ", "a[1u]", "; }", "vec2<u32> runtime");
	check_place("p5 override array", "override n = 4; var<workgroup> w: array<i32, n>; fn f(i: i32) { _ = ", "w[i]", "; }",
		    "ref<workgroup,i32,read_write> runtime");
	check_place("p5 runtime array", "var<storage> r: array<u32>; fn f(i: i32) { _ = ", "r[i]", "; }", "ref<storage,u32,read> runtime");
	check_taken("p5 abstract index", "fn f(a: array<i32, 3>) { _ = a[", "1", "]; }", "AbstractInt", "i32");
	check_taken("p5 typed index", "fn f(a: array<i32, 3>) { _ = a[", "1u", "]; }", "u32", "u32");
	check_taken("p5 index load", "var<private> k: i32; fn f(a: array<i32, 3>) { _ = a[", "k", "]; }",
		    "ref<private,i32,read_write>", "i32");
	check_taken("p5 base", "fn f(a: array<i32, 3>) { _ = ", "a", "[0]; }", "array<i32,3>", "array<i32,3>");
	check_split("p5 float", "fn f(a: vec3f, x: f32) { _ = a[", "x", "]; }", NOT_INDEX);
	check_split("p5 bool", "fn f(a: vec3f) { _ = a[", "true", "]; }", NOT_INDEX);
	check_split("p5 vector index", "fn f(a: vec3f, i: vec2<i32>) { _ = a[", "i", "]; }", NOT_INDEX);
	check_split("p6 vector", "fn f(v: vec3f) { _ = v[", "3", "]; }", OUT_OF_RANGE);
	check_split("p6 matrix", "fn f(m: mat2x3f) { _ = m[", "2", "]; }", OUT_OF_RANGE);
	check_split("p6 column", "fn f(m: mat2x3f) { _ = m[1][", "3", "]; }", OUT_OF_RANGE);
	check_split("p6 array", "fn f(a: array<i32, 4>) { _ = a[", "4u", "]; }", OUT_OF_RANGE);
	check_split("p6 negative", "fn f(a: array<i32, 4>) { _ = a[", "-1i", "]; }", OUT_OF_RANGE);
	check_split("p6 const", "const k = 7; var<private> a: array<i32, 4>; fn f() { _ = a[", "k", "]; }", OUT_OF_RANGE);
	check_split("p6 runtime negative", "var<storage> r: array<i32>; fn f() { _ = r[", "-1", "]; }", OUT_OF_RANGE);
	check_split("p6 override negative", "override n = 4; var<workgroup> w: array<i32, n>; fn f() { _ = w[", "-1", "]; }", OUT_OF_RANGE);
	check_split("p6 large", "fn f(v: vec3f) { _ = v[", "2147483648", "]; }", NOT_I32);
	check_accepted("p6 runtime large", "var<storage> r: array<i32>; fn f() { _ = r[1000000]; }");
	check_accepted("p6 override large", "override n = 4; var<workgroup> w: array<i32, n>; fn f() { _ = w[100]; }");
	check_accepted("p6 last", "fn f(a: array<i32, 4>, v: vec2f) { _ = a[3]; _ = v[1]; }");
	check_accepted("p6 quiet", "fn f(a: array<i32, 4>) { _ = false && a[5] == 1; }");

	check_place("p9 member", "struct S { a: vec3f } fn f(p: ptr<function, S>) { _ = ", "p.a", "; }",
		    "ref<function,vec3<f32>,read_write> runtime");
	check_place("p9 component", "fn f(p: ptr<function, vec3f>) { _ = ", "p.x", "; }", "ref<function,f32,read_write> runtime");
	check_value("p9 swizzle", "fn f(p: ptr<function, vec3f>) { _ = ", "p.xy", "; }", "vec2<f32> runtime");
	check_taken("p9 swizzle base", "fn f(p: ptr<function, vec3f>) { _ = ", "p", ".xy; }", "ptr<function,vec3<f32>,read_write>",
		    "ptr<function,vec3<f32>,read_write>");
	check_place("p9 index", "fn f(p: ptr<function, array<i32, 2>>) { _ = ", "p[1]", "; }", "ref<function,i32,read_write> runtime");
	check_split("p9 range", "fn f(p: ptr<function, array<i32, 2>>) { _ = p[", "2", "]; }", OUT_OF_RANGE);
	check_split("p9 pointer to scalar", "fn f(p: ptr<function, i32>) { _ = ", "p", "[0]; }", NOT_INDEXED);
}

/* 10 and 11: the reference of a pointer and the pointer of a reference. */
static void
check_addresses(void)
{
	check_place("p10 indirection", "fn f(p: ptr<function, i32>) { _ = ", "*p", "; }", "ref<function,i32,read_write> runtime");
	check_value("p10 load", "fn f(p: ptr<function, u32>) { _ = ", "*p", " + 1u; }", "u32 runtime");
	check_taken("p10 pointer", "fn f(p: ptr<function, i32>) { _ = *", "p", "; }", "ptr<function,i32,read_write>",
		    "ptr<function,i32,read_write>");
	check_split("p10 value", "fn f(x: i32) { _ = *", "x", "; }", NOT_POINTER);
	check_split("p10 variable", "var<private> v: i32; fn f() { _ = *", "v", "; }", NOT_POINTER);
	check_split("p10 atomic", "var<workgroup> a: atomic<u32>; fn f() { _ = *", "a", "; }", NOT_POINTER);
	check_split("p10 type", "fn f() { _ = *", "i32", "; }", NOT_VALUE);

	check_place("p11 address", "var<private> v: i32; fn f() { _ = ", "&v", "; }", "ptr<private,i32,read_write> runtime");
	check_place("p11 column", "fn f() { var m: mat2x3f; _ = ", "&m[1]", "; }", "ptr<function,vec3<f32>,read_write> runtime");
	check_place("p11 atomic", "var<storage, read_write> a: array<atomic<u32>>; fn f() { _ = ", "&a[0]", "; }",
		    "ptr<storage,atomic<u32>,read_write> runtime");
	check_place("p11 round", "var<storage> r: array<i32>; fn f() { _ = ", "&*&r", "; }", "ptr<storage,array<i32>,read> runtime");
	check_taken("p11 operand", "var<private> v: i32; fn f() { _ = &", "v", "; }", "ref<private,i32,read_write>", "-");
	check_split("p11 let", "fn f() { let x = 1; _ = &", "x", "; }", NO_ADDRESS);
	check_split("p11 parameter", "fn f(x: i32) { _ = &", "x", "; }", NO_ADDRESS);
	check_split("p11 literal", "fn f() { _ = &", "1", "; }", NO_ADDRESS);
	check_split("p11 pointer", "fn f(p: ptr<function, i32>) { _ = &", "p", "; }", NO_ADDRESS);
	check_split("p11 swizzle", "fn f() { var v: vec3f; _ = &", "v.xy", "; }", NO_ADDRESS);
	check_split("p11 texture", "var t: texture_2d<f32>; fn f() { _ = &", "t", "; }", NO_ADDRESS);
	check_split("p11 sampler", "var s: sampler; fn f() { _ = &", "s", "; }", NO_ADDRESS);
	check_split("p11 component", "fn f() { var v: vec3f; _ = &", "v.x", "; }", NO_PART_ADDRESS);
	check_split("p11 component index", "fn f() { var v: vec3f; _ = &", "v[0]", "; }", NO_PART_ADDRESS);
	check_split("p11 matrix component", "fn f() { var m: mat2x3f; _ = &", "m[0][1]", "; }", NO_PART_ADDRESS);
	check_split("p11 pointer component", "fn f(p: ptr<function, vec3f>) { _ = &", "p.y", "; }", NO_PART_ADDRESS);
	check_split("p11 type", "fn f() { _ = &", "i32", "; }", NOT_VALUE);
	check_accepted("p11 whole", "var<private> a: vec3f; fn f() { _ = &a; }");
}

/* 13 and 16: what a let holds and what _ discards. */
static void
check_lets(void)
{
	check_value("s13 integer", "fn f() { let x = 1; _ = ", "x", "; }", "i32 runtime");
	check_value("s13 float", "fn f() { let x = 1.5; _ = ", "x", "; }", "f32 runtime");
	check_value("s13 typed", "fn f() { let x: u32 = 1; _ = ", "x", "; }", "u32 runtime");
	check_taken("s13 converted", "fn f() { let x: f32 = ", "1", "; }", "AbstractInt", "f32");
	check_value("s13 load", "var<private> v: i32; fn f() { let x = v; _ = ", "x", "; }", "i32 runtime");
	check_taken("s13 load value", "var<private> v: i32; fn f() { let x = ", "v", "; }", "ref<private,i32,read_write>", "i32");
	check_value("s13 pointer", "var<private> v: i32; fn f() { let p = &v; _ = ", "p", "; }", "ptr<private,i32,read_write> runtime");
	check_accepted("s13 through", "var<private> v: i32; fn f() { let p: ptr<private, i32> = &v; _ = *p + 1; *p = 2; }");
	check_accepted("s13 read only", "var<storage> s: array<i32>; fn f() { let p = &s; _ = p[0]; }");
	check_split("s13 read only write", "var<storage> s: array<i32>; fn f() { let p = &s; ", "p[0]", " = 1; }", NOT_ASSIGNABLE);
	check_split("s13 texture", "var tex: texture_2d<f32>; fn f() { let t = ", "tex", "; }", LET_TYPE);
	check_split("s13 sampler", "var s: sampler; fn f() { let t = ", "s", "; }", LET_TYPE);
	check_split("s13 value type", "fn f() { let x: i32 = ", "1.5", "; }", NOT_TYPE);
	check_split("s13 pointer type", "var<private> v: i32; fn f() { let p: ptr<private, u32> = ", "&v", "; }", NOT_TYPE);
	check_split("s13 type", "fn f() { let x = ", "i32", "; }", NOT_VALUE);
	check_split("s13 too large", "fn f() { let x = ", "2147483648", "; }", NOT_I32);
	check_split("s13 runtime array", "var<storage> r: array<i32>; fn f() { let x = ", "r", "; }", NOT_READ);
	check_accepted("s13 index", "fn f() { let n = 3; var a: array<i32, 4>; _ = a[n]; }");

	check_taken("s16 integer", "fn f() { _ = ", "1", "; }", "AbstractInt", "i32");
	check_taken("s16 float", "fn f() { _ = ", "1.5", "; }", "AbstractFloat", "f32");
	check_accepted("s16 pointer", "var<private> v: i32; fn f() { _ = &v; }");
	check_accepted("s16 texture", "var t: texture_2d<f32>; var s: sampler; fn f() { _ = t; _ = s; }");
	check_split("s16 runtime array", "var<storage> s: array<i32>; fn f() { _ = ", "s", "; }", NOT_READ);
	check_split("s16 type", "fn f() { _ = ", "i32", "; }", NOT_VALUE);
	check_split("s16 too large", "fn f() { _ = ", "4294967296", "; }", NOT_I32);
}

/* 14: what a variable without a written type holds, and the value of a private one. */
static void
check_variables(void)
{
	check_place("s14 integer", "fn f() { var x = 1; _ = ", "x", "; }", "ref<function,i32,read_write> runtime");
	check_place("s14 float", "fn f() { var x = 2.5; _ = ", "x", "; }", "ref<function,f32,read_write> runtime");
	check_place("s14 module", "var<private> q = 1u; fn f() { _ = ", "q", "; }", "ref<private,u32,read_write> runtime");
	check_place("s14 load", "var<private> v: vec3f; fn f() { var x = v; _ = ", "x", "; }", "ref<function,vec3<f32>,read_write> runtime");
	check_taken("s14 converted", "fn f() { var x: f32 = ", "1", "; }", "AbstractInt", "f32");
	check_taken("s14 module converted", "var<private> x: u32 = ", "2", ";", "AbstractInt", "u32");
	check_accepted("s14 override", "override o = 1; var<private> q = o * 2;");
	check_accepted("s14 runtime", "fn f(a: i32) { var x = a; var y: i32 = a + 1; }");
	check_split("s14 private runtime", "var<private> v: i32; var<private> q = ", "v", ";", NOT_OVERRIDE);
	check_split("s14 private runtime typed", "var<private> v: i32; var<private> q: i32 = ", "v + 1", ";", NOT_OVERRIDE);
	check_split("s14 pointer", "var<private> v: i32; fn f() { var x = ", "&v", "; }", CONSTRUCTIBLE_SPACE);
	check_split("s14 texture", "var t: texture_2d<f32>; fn f() { var x = ", "t", "; }", CONSTRUCTIBLE_SPACE);
	check_split("s14 module texture", "var t: texture_2d<f32>; var<private> x = ", "t", ";", CONSTRUCTIBLE_SPACE);
	check_split("s14 value type", "fn f() { var x: i32 = ", "1.5", "; }", NOT_TYPE);
	check_split("s14 module value type", "var<private> x: i32 = ", "true", ";", NOT_TYPE);
	check_split("s14 type", "fn f() { var x = ", "i32", "; }", NOT_VALUE);
}

/* 15 and 22: assignment. */
static void
check_assignments(void)
{
	check_accepted("s15 plain", "fn f() { var x: i32; x = 2; }");
	check_taken("s15 converted", "fn f() { var x: f32; x = ", "2", "; }", "AbstractInt", "f32");
	check_taken("s15 left", "fn f() { var x: f32; ", "x", " = 2; }", "ref<function,f32,read_write>", "-");
	check_accepted("s15 storage", "var<storage, read_write> s: array<i32>; fn f() { s[0] = 1; }");
	check_accepted("s15 whole", "struct S { a: i32 } var<private> s: S; fn f(p: S) { s = p; }");
	check_split("s15 value", "fn f(x: i32) { ", "x", " = 1; }", NOT_ASSIGNABLE);
	check_split("s15 constant", "const k = 1; fn f() { ", "k", " = 2; }", NOT_ASSIGNABLE);
	check_split("s15 read", "var<storage> s: array<i32>; fn f() { ", "s[0]", " = 1; }", NOT_ASSIGNABLE);
	check_split("s15 uniform", "var<uniform> u: i32; fn f() { ", "u", " = 1; }", NOT_ASSIGNABLE);
	check_split("s15 atomic", "var<workgroup> a: atomic<u32>; fn f() { ", "a", " = 1u; }", NOT_ASSIGNABLE);
	check_split("s15 swizzle", "fn f() { var a: vec3f; ", "a.xy", " = a.yz; }", NOT_ASSIGNABLE);
	check_split("s15 type", "fn f() { var x: i32; x = ", "1.5", "; }", NOT_TYPE);
	check_split("s15 concrete", "fn f() { var x: i32; x = ", "1u", "; }", NOT_TYPE);
	check_split("s15 runtime array", "var<storage, read_write> s: array<i32>; var<private> v: i32; fn f() { v = ", "s", "; }", NOT_READ);
	check_split("s22 right", "fn f() { var x: i32; x = ", "i32", "; }", NOT_VALUE);
}

/* 17: the compound assignments. */
static void
check_compounds(void)
{
	static const char *const operators[] = { "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=" };
	static char source[512];
	size_t index;

	/* Every operator on an i32 and on a u32, with a right side that fits; a shift's right side is a u32. */
	for (index = 0; index < sizeof(operators) / sizeof(operators[0]); index++) {
		if (index >= 8U)
			snprintf(source, sizeof(source), "fn f() { var x: i32; var u: u32; x %s 1u; u %s 1; }", operators[index], operators[index]);
		else
			snprintf(source, sizeof(source), "fn f() { var x: i32; var u: u32; x %s 1; u %s 1; }", operators[index], operators[index]);
		check_accepted("s17 integers", source);
	}
	check_accepted("s17 vector matrix", "fn f() { var v: vec3f; var m: mat3x3f; v *= m; v *= 2.0; v += 1; v += v; m *= m; m += m; m -= m; m *= 2; }");
	check_accepted("s17 bool", "fn f() { var b: bool; b &= true; b |= false; }");
	check_accepted("s17 memory", "var<storage, read_write> s: array<vec2i>; fn f() { s[0] += 1; s[1].x >>= 2u; }");
	check_taken("s17 right", "fn f() { var x: f32; x += ", "1", "; }", "AbstractInt", "f32");
	check_taken("s17 shift right", "fn f() { var x: i32; x <<= ", "1", "; }", "AbstractInt", "u32");
	check_taken("s17 left", "fn f() { var x: i32; ", "x", " += 1; }", "ref<function,i32,read_write>", "-");
	check_split("s17 kind", "fn f() { var x: i32; ", "x += 1.5", "; }", NOT_OPERATOR);
	check_split("s17 scalar vector", "fn f() { var x: f32; var v: vec2f; ", "x *= v", "; }", NOT_OPERATOR);
	check_split("s17 bool xor", "fn f() { var b: bool; ", "b ^= true", "; }", NOT_OPERATOR);
	check_split("s17 structure", "struct S { a: i32 } fn f(p: S) { var s: S; ", "s += p", "; }", NOT_OPERATOR);
	check_split("s17 atomic", "var<workgroup> a: atomic<u32>; fn f() { ", "a += 1", "; }", NOT_OPERATOR);
	check_split("s17 divide", "fn f() { var x: i32; ", "x /= 0", "; }", ZERO_DIVIDE);
	check_split("s17 remainder", "fn f() { var v: vec2u; ", "v %= 0u", "; }", ZERO_DIVIDE);
	check_split("s17 shift", "fn f() { var x: i32; ", "x <<= 32u", "; }", SHIFT_WIDE);
	check_split("s17 matrix divide", "fn f() { var m: mat2x2f; ", "m /= m", "; }", NOT_OPERATOR);
	check_accepted("s17 float zero", "fn f() { var x: f32; x /= 0.0; }");
	check_split("s17 value", "fn f(x: i32) { ", "x", " += 1; }", NOT_ASSIGNABLE);
	check_split("s17 read only", "var<storage> r: i32; fn f() { ", "r", " += 1; }", NOT_ASSIGNABLE);
	check_split("s17 right type", "fn f() { var x: i32; x += ", "i32", "; }", NOT_VALUE);
}

/* 18: increment and decrement. */
static void
check_steps(void)
{
	check_accepted("s18 integers", "fn f() { var x: i32; var u: u32; x++; u--; }");
	check_accepted("s18 memory", "var<storage, read_write> s: array<u32>; var<private> v: vec3i; fn f() { s[0]++; v.x--; v[1]++; }");
	check_split("s18 float", "fn f() { var x: f32; ", "x", "++; }", NOT_COUNTER);
	check_split("s18 vector", "fn f() { var v: vec2i; ", "v", "--; }", NOT_COUNTER);
	check_split("s18 bool", "fn f() { var b: bool; ", "b", "++; }", NOT_COUNTER);
	check_split("s18 let", "fn f() { let x = 1; ", "x", "++; }", NOT_COUNTER);
	check_split("s18 read only", "var<uniform> u: i32; fn f() { ", "u", "++; }", NOT_COUNTER);
	check_split("s18 atomic", "var<workgroup> a: atomic<i32>; fn f() { ", "a", "++; }", NOT_COUNTER);
	check_split("s18 swizzle", "fn f() { var v: vec3i; ", "v.xy", "++; }", NOT_COUNTER);
}

/* 19: the conditions. */
static void
check_conditions(void)
{
	check_accepted("s19 all", "fn f(b: bool) { if b {} else if !b {} else {} while b {} for (; b;) {} for (;;) {} loop { continuing { break if b; } } }");
	check_taken("s19 load", "var<private> b: bool; fn f() { if ", "b", " {} }", "ref<private,bool,read_write>", "bool");
	check_split("s19 if", "fn f() { if ", "1", " {} }", NOT_BOOL);
	check_split("s19 else if", "fn f() { if false {} else if ", "1u", " {} }", NOT_BOOL);
	check_split("s19 while", "fn f(x: i32) { while ", "x", " {} }", NOT_BOOL);
	check_split("s19 for", "fn f() { for (var i = 0; ", "i", "; i++) {} }", NOT_BOOL);
	check_split("s19 break if", "fn f() { loop { continuing { break if ", "1.5", "; } } }", NOT_BOOL);
	check_split("s19 vector", "fn f(v: vec2<bool>) { if ", "v", " {} }", NOT_BOOL);
	check_split("s19 type", "fn f() { if ", "i32", " {} }", NOT_VALUE);
}

/* 20: switch. */
static void
check_switches(void)
{
	check_accepted("s20 i32", "fn f(x: i32) { switch x { case 1, 2: {} case -1, default: {} } }");
	check_accepted("s20 u32", "fn f(x: u32) { switch x { case 1u, 2: {} default: {} } }");
	check_accepted("s20 abstract selector", "const k = 3u; fn f() { switch 1 { case k: {} default: {} } }");
	check_taken("s20 selector", "fn f() { switch ", "1", " { case 2u: {} default: {} } }", "AbstractInt", "u32");
	check_taken("s20 case", "fn f(x: u32) { switch x { case ", "7", ": {} default: {} } }", "AbstractInt", "u32");
	check_taken("s20 all abstract", "fn f() { switch 1 { case ", "2", ": {} default: {} } }", "AbstractInt", "i32");
	check_taken("s20 load", "var<private> v: i32; fn f() { switch ", "v", " { default: {} } }", "ref<private,i32,read_write>", "i32");
	check_split("s20 float", "fn f() { switch ", "1.5", " { default: {} } }", NOT_SWITCH);
	check_split("s20 bool", "fn f() { switch ", "true", " { default: {} } }", NOT_SWITCH);
	check_split("s20 vector", "fn f(v: vec2i) { switch ", "v", " { default: {} } }", NOT_SWITCH);
	check_split("s20 case float", "fn f(x: i32) { switch x { case ", "1.0", ": {} default: {} } }", NOT_TYPE);
	check_split("s20 case bool", "fn f() { switch 1 { case ", "true", ": {} default: {} } }", NOT_TYPE);
	check_split("s20 case runtime", "fn f(x: i32) { switch x { case ", "x", ": {} default: {} } }", NOT_CONST);
	check_split("s20 case override", "override o = 1; fn f(x: i32) { switch x { case ", "o", ": {} default: {} } }", NOT_CONST);
	check_split("s20 case type", "fn f(x: i32) { switch x { case ", "i32", ": {} default: {} } }", NOT_VALUE);
	check_split("s20 case large", "fn f() { switch 1 { case ", "4294967295", ": {} default: {} } }", NOT_I32);
	check_split("s20 same list", "fn f(x: i32) { switch x { case 1, ", "1", ": {} default: {} } }", IN_SWITCH);
	check_split("s20 same const", "const k = 2; fn f(x: u32) { switch x { case 2: {} case ", "k", ": {} default: {} } }", IN_SWITCH);
	check_split("s20 first second", "fn f(x: i32) { switch x { case 5, 3, ", "3", ": {} case 5: {} default: {} } }", IN_SWITCH);
	check_split("s20 the earlier repeat", "fn f(x: i32) { switch x { case 5, 3, ", "5", ": {} case 3: {} default: {} } }", IN_SWITCH);
	check_split("s20 third", "fn f(x: i32) { switch x { case 9, ", "9", ", 9: {} default: {} } }", IN_SWITCH);
}

/* 21: return. */
static void
check_returns(void)
{
	check_accepted("s21 nothing", "fn g() { return; }");
	check_accepted("s21 each", "fn a() -> i32 { return 1; } fn b() { return; } fn c() -> f32 { return 1; }");
	check_taken("s21 converted", "fn g() -> f32 { return ", "1", "; }", "AbstractInt", "f32");
	check_taken("s21 load", "var<private> v: i32; fn g() -> i32 { return ", "v", "; }", "ref<private,i32,read_write>", "i32");
	check_split("s21 after another", "fn a() -> i32 { return 1; } fn b() { return ", "1", "; }", RETURNS_NOTHING);
	check_split("s21 deep", "fn g() -> u32 { if true { loop { return ", "1i", "; } } return 0; }", NOT_TYPE);
	check_split("s21 value type", "fn g() -> i32 { return ", "i32", "; }", NOT_VALUE);
}

/* Assignment, compound assignment, ++ and load over every address space and type. */
static void
check_memory_matrix(void)
{
	static const struct {
		const char *name;
		int valid[6];		/* whether a variable of each space below may hold it */
	} types[] = {
		{ "i32", { 1, 1, 1, 1, 1, 1 } },
		{ "vec2f", { 1, 1, 1, 1, 1, 1 } },
		{ "S", { 1, 1, 1, 1, 1, 1 } },
		{ "array<i32, 4>", { 1, 1, 1, 0, 1, 1 } },
		{ "array<i32>", { 0, 0, 0, 0, 1, 1 } },
		{ "atomic<u32>", { 0, 0, 1, 0, 0, 1 } }
	};
	static const struct {
		const char *declaration;
		int function;
		int writable;
	} spaces[] = {
		{ "var<function>", 1, 1 },
		{ "var<private>", 0, 1 },
		{ "var<workgroup>", 0, 1 },
		{ "var<uniform>", 0, 0 },
		{ "var<storage, read>", 0, 0 },
		{ "var<storage, read_write>", 0, 1 }
	};
	static char before[TEXT_SIZE];
	static char source[TEXT_SIZE];
	char parameter[64];
	char module_part[128];
	char body_part[128];
	char at[64];
	const char *wanted;
	const char *right;
	const char *after;
	size_t type;
	size_t space;
	size_t statement;
	int constructible;
	long cases;

	cases = 0;
	for (type = 0; type < sizeof(types) / sizeof(types[0]); type++) {
		for (space = 0; space < sizeof(spaces) / sizeof(spaces[0]); space++) {
			if (types[type].valid[space] == 0)
				continue;

			/* The first four types can be passed to a function, and so give the values stored. */
			constructible = 0;
			if (type < 4U)
				constructible = 1;
			parameter[0] = '\0';
			right = "1";
			if (constructible != 0) {
				snprintf(parameter, sizeof(parameter), "p: %s", types[type].name);
				right = "p";
			}
			module_part[0] = '\0';
			body_part[0] = '\0';
			if (spaces[space].function != 0)
				snprintf(body_part, sizeof(body_part), "%s v: %s; ", spaces[space].declaration, types[type].name);
			else
				snprintf(module_part, sizeof(module_part), "%s v: %s; ", spaces[space].declaration, types[type].name);

			/* a = e, a += e, a++ and _ = a. */
			for (statement = 0; statement < 4U; statement++) {
				wanted = NULL;
				snprintf(before, sizeof(before), "struct S { a: i32 } %sfn f(%s) { %s", module_part, parameter, body_part);
				snprintf(at, sizeof(at), "v");
				switch (statement) {
				case 0:
					/* A store needs a writable reference of a constructible type. */
					snprintf(source, sizeof(source), "%sv = %s; }", before, right);
					if (spaces[space].writable == 0 || constructible == 0)
						wanted = NOT_ASSIGNABLE;
					break;
				case 1:
					/* A compound needs read and write, and an operator for the store. */
					snprintf(source, sizeof(source), "%sv += %s; }", before, right);
					if (spaces[space].writable == 0) {
						wanted = NOT_ASSIGNABLE;
					} else if (type >= 2U) {
						snprintf(at, sizeof(at), "v += %s", right);
						wanted = NOT_OPERATOR;
					}
					break;
				case 2:
					/* A step takes an i32 or a u32 that can be read and written. */
					snprintf(source, sizeof(source), "%sv++; }", before);
					if (spaces[space].writable == 0 || type != 0U)
						wanted = NOT_COUNTER;
					break;
				default:
					/* A load needs a constructible store. */
					after = "_ = ";
					snprintf(before + strlen(before), sizeof(before) - strlen(before), "%s", after);
					snprintf(source, sizeof(source), "%sv; }", before);
					if (constructible == 0)
						wanted = NOT_READ;
					break;
				}

				cases++;
				if (wanted == NULL)
					check_accepted("matrix", source);
				else
					check_error("matrix", source, (uint32_t)strlen(before), (uint32_t)strlen(at), wanted);
			}
		}
	}
	printf("memory matrix: %ld statements\n", cases);
}

/* Large sources of parts and statements, each on the small stack. */
static void
check_large_parts(void)
{
	static char buffer[LARGE_SIZE];
	struct builder builder;
	uint32_t count;
	uint32_t index;
	uint32_t value;
	uint32_t round;

	builder.bytes = buffer;

	/* A chain of members as deep as types may nest. */
	builder.length = 0;
	build(&builder, "struct S0 { a: i32 }");
	for (index = 1; index < 15U; index++)
		build(&builder, "struct S%u { a: S%u }", index, index - 1U);
	build(&builder, "var<private> v: S14; fn f() {");
	for (count = 0; count < 25000U && build_room(&builder, 64U); count++)
		build(&builder, "_=v.a.a.a.a.a.a.a.a.a.a.a.a.a.a.a;");
	build(&builder, "}");
	check_large_source("member chains", &builder, 0, NULL);

	/* Components, one at a time and one swizzle of another. */
	builder.length = 0;
	build(&builder, "var<private> v: vec4f; fn f() {");
	for (count = 0; count < 100000U && build_room(&builder, 64U); count++)
		build(&builder, "_=v.x;");
	for (count = 0; count < 100U && build_room(&builder, 3000U); count++) {
		build(&builder, "_=v");
		for (index = 0; index < 400U; index++)
			build(&builder, ".xyzw");
		build(&builder, ";");
	}
	build(&builder, "}");
	check_large_source("component chains", &builder, 0, NULL);

	/* The last member of a structure of the most members. */
	builder.length = 0;
	build(&builder, "struct S {");
	for (index = 0; index < 1023U; index++)
		build(&builder, "m%u:i32,", index);
	build(&builder, "}var<private> v: S; fn f() {");
	for (count = 0; count < 100000U && build_room(&builder, 64U); count++)
		build(&builder, "_=v.m1022;");
	build(&builder, "}");
	check_large_source("wide members", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f() { var x: i32;");
	for (count = 0; count < 150000U && build_room(&builder, 64U); count++)
		build(&builder, "x+=1;");
	build(&builder, "}");
	check_large_source("compound chain", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f(p: ptr<function, array<i32, 4>>) {");
	for (count = 0; count < 100000U && build_room(&builder, 64U); count++)
		build(&builder, "_=p[0];");
	build(&builder, "}");
	check_large_source("index chain", &builder, 0, NULL);

	/*
	 * A hundred switches of the most values one may have (the default one of
	 * them), then the same with the last value of the last one a repeat.
	 */
	for (round = 0; round < 2U; round++) {
		builder.length = 0;
		build(&builder, "fn f(x: u32) {");
		for (count = 0; count < 100U && build_room(&builder, 7000U); count++) {
			build(&builder, "switch x {case 0u");
			for (value = 1; value < 1021U; value++)
				build(&builder, ",%uu", value);
			if (round == 1U && count == 99U)
				build(&builder, ",0u");
			else
				build(&builder, ",1021u");
			build(&builder, ",default:{}}");
		}
		build(&builder, "}");
		check(count == 100U, "switches", "a hundred switches fit");
		if (round == 0U)
			check_large_source("switches", &builder, 0, NULL);
		else
			check_large_source("switches last twice", &builder, EINVAL, IN_SWITCH);
	}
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

	/* A chain of constants, each one more than the next. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 128U); count++)
		build(&builder, "const a%u=a%u+1;", count, count + 1U);
	build(&builder, "const a%u=1;var<private> v:array<f32,a0>;", count);
	check_large_source("sum chain", &builder, 0, NULL);

	/* A sum higher than a tree may be. */
	builder.length = 0;
	build(&builder, "const a=1");
	for (count = 0; build_room(&builder, 16U); count++)
		build(&builder, "+1");
	build(&builder, ";");
	check_large_source("too high", &builder, EINVAL, NULL);

	/* Many expressions as high as they may be, in as many nodes as a tree may have. */
	builder.length = 0;
	for (count = 0; count < 500U && build_room(&builder, 1100U); count++) {
		build(&builder, "const a%u=1", count);
		for (index = 0; index < 500U; index++)
			build(&builder, "+1");
		build(&builder, ";");
	}
	check_large_source("high sums", &builder, 0, NULL);

	/* Chains of || and of && in parentheses, as deep as they may be. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 1600U); count++) {
		build(&builder, "const a%u=", count);
		for (index = 0; index < 100U; index++)
			build(&builder, "true||(");
		build(&builder, "true");
		for (index = 0; index < 100U; index++)
			build(&builder, ")");
		build(&builder, ";");
	}
	check_large_source("or chains", &builder, 0, NULL);

	builder.length = 0;
	for (count = 0; build_room(&builder, 1800U); count++) {
		build(&builder, "const a%u=", count);
		for (index = 0; index < 100U; index++)
			build(&builder, "false&&(");
		build(&builder, "1==2");
		for (index = 0; index < 100U; index++)
			build(&builder, ")");
		build(&builder, ";");
	}
	check_large_source("and chains", &builder, 0, NULL);

	/* Very many constants and very many assertions. */
	builder.length = 0;
	for (count = 0; build_room(&builder, 40U); count++)
		build(&builder, "const a%u=1;", count);
	check_large_source("many constants", &builder, 0, NULL);

	builder.length = 0;
	for (count = 0; build_room(&builder, 40U); count++)
		build(&builder, "const_assert 1<2;");
	check_large_source("many assertions", &builder, 0, NULL);
}

/* Every allocation of a check fails once, and nothing is leaked or given. */
static void
check_memory_failure(void)
{
	check_allocations("memory expressions", every_expression);
	check_allocations("memory statements", every_statement);
	check_allocations("memory calls", every_call);
	check_allocations("memory built-ins", every_builtin);
}

/* Fails each allocation of the check of one source in turn. */
static void
check_allocations(
	const char *label,
	const char *source)
{
	static struct wgsl_checked *const untouched = (struct wgsl_checked *)&untouched;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	long which;
	int status;

	module = read_source(label, source);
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
		check(status == ENOMEM, label, "a failed allocation gives ENOMEM");
		check(checked == untouched, label, "a failure leaves the result alone");
	}
	printf("%s: %ld allocations failed one by one\n", label, which - 1);
	check(which > 8 && which < 10000, label, "the source is accepted once no allocation fails");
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

/* Changes a source in one way: mostly a number, an operator or a name, sometimes bytes. */
static size_t
mutate(
	unsigned char *bytes,
	size_t length)
{
	static const char *const numbers[] = { "0", "1", "2", "31", "32", "4294967295u", "2147483647i", "9223372036854775807", "1.5", "1e38f" };
	static const char *const operators[] = { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "&", "|", "^", "<<", ">>", "&&", "||", "!", "~" };
	static const char *const words[] = {
		"i32", "u32", "f32", "bool", "vec2f", "vec3f", "mat2x3f", "true", "false", "const", "override", "let",
		"var", "const_assert", "n", "m", "o", "v", "a", "b", "abs", "array", "vec2", "vec3", "mat2x2", "bitcast", "S", "f", "g"
	};
	static const char characters[] = "<>(){};:,=.@+-*/%&|^!~0123456789abcfnouv_ ";
	uint32_t choice;
	size_t at;
	size_t end;
	size_t start;
	size_t width;
	uint32_t index;
	uint32_t tries;

	if (length == 0)
		return length;
	choice = random_below(100U);
	at = random_below((uint32_t)length);
	if (choice < 25U) {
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
	if (choice < 50U) {
		/* An operator becomes another one. */
		for (tries = 0; tries < length; tries++) {
			at = (at + 1U) % length;
			if (strchr("+-*/%<>&|^=!~", bytes[at]) != NULL)
				break;
		}
		index = random_below((uint32_t)(sizeof(operators) / sizeof(operators[0])));
		return replace(bytes, length, at, 1U, operators[index]);
	}
	if (choice < 75U) {
		/* A word becomes another one. */
		for (tries = 0; tries < length; tries++) {
			at = (at + 1U) % length;
			if (bytes[at] >= 'a' && bytes[at] <= 'z')
				break;
		}
		for (start = at; start > 0 && bytes[start - 1U] >= 'a' && bytes[start - 1U] <= 'z'; start--)
			;
		for (end = at; end < length && bytes[end] >= 'a' && bytes[end] <= 'z'; end++)
			;
		index = random_below((uint32_t)(sizeof(words) / sizeof(words[0])));
		return replace(bytes, length, start, end - start, words[index]);
	}
	if (choice < 85U) {
		bytes[at] = (unsigned char)characters[random_below((uint32_t)sizeof(characters) - 1U)];
		return length;
	}
	width = 1U + random_below(8U);
	if (at + width > length)
		width = length - at;
	if (choice < 92U)
		return replace(bytes, length, at, width, "");
	if (length + width > MUTATION_SIZE)
		return length;
	memmove(bytes + at + width, bytes + at, length - at);
	return length + width;
}

/* Mutated sources, checked as the fuzzer checks them. */
static void
check_mutations(
	long times)
{
	static const char *const seeds[] = {
		every_expression,
		every_statement,
		every_call,
		every_builtin,
		"const n = (3 + 1) * 2; alias A = array<vec3f, n / 2>; const b = 1 < 2 && 3.0 == 3; const_assert b;",
		"override o = 1; override p = o * 3 - 1; var<workgroup> w: array<i32, p>; const c = false && (1 / 1 == 1);",
		"const u = ~0u >> 28; const i = -2147483647i - 1i; const f = 0.1f + 0.2f; const x = 1 << 2u;",
		"fn f(a: i32, b: vec3f, m: mat2x3f) { _ = a / 2 + 1; _ = b * 2 - b; _ = m * vec2f(); _ = a << 3u; }",
		"var<private> v: i32; fn g() { const k = 4; let l: i32 = v; _ = l % k + v; _ = !(l > k) || v == 1; }"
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

/* The parameters the built-in functions are called with: a scalar or vector of each kind, and each matrix. */
#define BUILTIN_HEAD \
	"fn g(f1: f32, f2: vec2f, f3: vec3f, f4: vec4f, i1: i32, i2: vec2i, i3: vec3i, i4: vec4i," \
	" u1: u32, u2: vec2u, u3: vec3u, u4: vec4u, b1: bool, b2: vec2<bool>, b3: vec3<bool>, b4: vec4<bool>," \
	" m22: mat2x2f, m23: mat2x3f, m24: mat2x4f, m32: mat3x2f, m33: mat3x3f, m34: mat3x4f," \
	" m42: mat4x2f, m43: mat4x3f, m44: mat4x4f) { _ = "

/*
 * One row of the functions of numbers and truth values.  The arguments are a
 * letter each: T the kind and shape under test, S a scalar of the kind, B a
 * bool, C a bool of the shape, U a u32 and I an i32 of the shape.  The result
 * is T, S, B (bool), I (an i32 of the shape) or R (a structure).
 */
struct builtin_case {
	const char *name;
	const char *kinds;	/* of f, i, u and b */
	const char *shapes;	/* of 1 to 4 components */
	const char *arguments;
	char result;
	int strict;		/* whether the other shapes must be refused */
};

/* Each function over the kinds and shapes the language gives it. */
static const struct builtin_case builtin_cases[] = {
	{ "abs", "fiu", "1234", "T", 'T', 1 },
	{ "acos", "f", "1234", "T", 'T', 1 },
	{ "acosh", "f", "1234", "T", 'T', 1 },
	{ "asin", "f", "1234", "T", 'T', 1 },
	{ "asinh", "f", "1234", "T", 'T', 1 },
	{ "atan", "f", "1234", "T", 'T', 1 },
	{ "atanh", "f", "1234", "T", 'T', 1 },
	{ "atan2", "f", "1234", "TT", 'T', 1 },
	{ "ceil", "f", "1234", "T", 'T', 1 },
	{ "clamp", "fiu", "1234", "TTT", 'T', 1 },
	{ "cos", "f", "1234", "T", 'T', 1 },
	{ "cosh", "f", "1234", "T", 'T', 1 },
	{ "countLeadingZeros", "iu", "1234", "T", 'T', 1 },
	{ "countOneBits", "iu", "1234", "T", 'T', 1 },
	{ "countTrailingZeros", "iu", "1234", "T", 'T', 1 },
	{ "cross", "f", "3", "TT", 'T', 1 },
	{ "degrees", "f", "1234", "T", 'T', 1 },
	{ "distance", "f", "1234", "TT", 'S', 1 },
	{ "dot", "fiu", "234", "TT", 'S', 1 },
	{ "exp", "f", "1234", "T", 'T', 1 },
	{ "exp2", "f", "1234", "T", 'T', 1 },
	{ "extractBits", "iu", "1234", "TUU", 'T', 1 },
	{ "faceForward", "f", "234", "TTT", 'T', 1 },
	{ "firstLeadingBit", "iu", "1234", "T", 'T', 1 },
	{ "firstTrailingBit", "iu", "1234", "T", 'T', 1 },
	{ "floor", "f", "1234", "T", 'T', 1 },
	{ "fma", "f", "1234", "TTT", 'T', 1 },
	{ "fract", "f", "1234", "T", 'T', 1 },
	{ "frexp", "f", "1234", "T", 'R', 1 },
	{ "insertBits", "iu", "1234", "TTUU", 'T', 1 },
	{ "inverseSqrt", "f", "1234", "T", 'T', 1 },
	{ "ldexp", "f", "1234", "TI", 'T', 1 },
	{ "length", "f", "1234", "T", 'S', 1 },
	{ "log", "f", "1234", "T", 'T', 1 },
	{ "log2", "f", "1234", "T", 'T', 1 },
	{ "max", "fiu", "1234", "TT", 'T', 1 },
	{ "min", "fiu", "1234", "TT", 'T', 1 },
	{ "mix", "f", "1234", "TTT", 'T', 1 },
	{ "mix", "f", "234", "TTS", 'T', 0 },
	{ "modf", "f", "1234", "T", 'R', 1 },
	{ "normalize", "f", "234", "T", 'T', 1 },
	{ "pow", "f", "1234", "TT", 'T', 1 },
	{ "quantizeToF16", "f", "1234", "T", 'T', 1 },
	{ "radians", "f", "1234", "T", 'T', 1 },
	{ "reflect", "f", "234", "TT", 'T', 1 },
	{ "refract", "f", "234", "TTS", 'T', 1 },
	{ "reverseBits", "iu", "1234", "T", 'T', 1 },
	{ "round", "f", "1234", "T", 'T', 1 },
	{ "saturate", "f", "1234", "T", 'T', 1 },
	{ "select", "fiub", "1234", "TTB", 'T', 1 },
	{ "select", "fiub", "234", "TTC", 'T', 0 },
	{ "sign", "fi", "1234", "T", 'T', 1 },
	{ "sin", "f", "1234", "T", 'T', 1 },
	{ "sinh", "f", "1234", "T", 'T', 1 },
	{ "smoothstep", "f", "1234", "TTT", 'T', 1 },
	{ "sqrt", "f", "1234", "T", 'T', 1 },
	{ "step", "f", "1234", "TT", 'T', 1 },
	{ "tan", "f", "1234", "T", 'T', 1 },
	{ "tanh", "f", "1234", "T", 'T', 1 },
	{ "trunc", "f", "1234", "T", 'T', 1 },
	{ "dpdx", "f", "1234", "T", 'T', 1 },
	{ "dpdxCoarse", "f", "1234", "T", 'T', 1 },
	{ "dpdxFine", "f", "1234", "T", 'T', 1 },
	{ "dpdy", "f", "1234", "T", 'T', 1 },
	{ "dpdyCoarse", "f", "1234", "T", 'T', 1 },
	{ "dpdyFine", "f", "1234", "T", 'T', 1 },
	{ "fwidth", "f", "1234", "T", 'T', 1 },
	{ "fwidthCoarse", "f", "1234", "T", 'T', 1 },
	{ "fwidthFine", "f", "1234", "T", 'T', 1 }
};

/* Writes the type of a scalar or vector of a kind. */
static void
builtin_type(
	char *type,
	size_t size,
	char kind,
	char shape)
{
	const char *scalar;

	scalar = "bool";
	if (kind == 'f')
		scalar = "f32";
	if (kind == 'i')
		scalar = "i32";
	if (kind == 'u')
		scalar = "u32";
	if (shape == '1')
		snprintf(type, size, "%s", scalar);
	else
		snprintf(type, size, "vec%c<%s>", shape, scalar);
}

/* Writes a call of a row for a kind and a shape, with the last argument left out or given twice. */
static void
builtin_write_call(
	char *call,
	size_t size,
	const struct builtin_case *row,
	char kind,
	char shape,
	int more)
{
	char part[16];
	size_t count;
	size_t at;
	char letter;

	snprintf(call, size, "%s(", row->name);
	count = strlen(row->arguments);
	if (more < 0)
		count--;
	for (at = 0; at < count + (more > 0 ? 1U : 0U); at++) {
		letter = row->arguments[at < count ? at : count - 1U];
		if (at != 0)
			strncat(call, ", ", size - strlen(call) - 1U);
		switch (letter) {
		case 'S':
			snprintf(part, sizeof(part), "%c1", kind);
			break;
		case 'B':
			snprintf(part, sizeof(part), "b1");
			break;
		case 'C':
			snprintf(part, sizeof(part), "b%c", shape);
			break;
		case 'U':
			snprintf(part, sizeof(part), "u1");
			break;
		case 'I':
			snprintf(part, sizeof(part), "i%c", shape);
			break;
		default:
			snprintf(part, sizeof(part), "%c%c", kind, shape);
			break;
		}
		strncat(call, part, size - strlen(call) - 1U);
	}
	strncat(call, ")", size - strlen(call) - 1U);
}

/* Every function of numbers and truth values over every kind and shape, those it takes and those it refuses. */
static void
check_builtin_forms(void)
{
	static const char all_kinds[] = "fiub";
	static const char all_shapes[] = "1234";
	const struct builtin_case *row;
	char call[256];
	char type[64];
	char wanted[96];
	uint32_t index;
	uint32_t kind;
	uint32_t shape;
	long before;

	before = checks;
	for (index = 0; index < sizeof(builtin_cases) / sizeof(builtin_cases[0]); index++) {
		row = &builtin_cases[index];
		for (kind = 0; row->kinds[kind] != '\0'; kind++) {
			for (shape = 0; row->shapes[shape] != '\0'; shape++) {
				builtin_write_call(call, sizeof(call), row, row->kinds[kind], row->shapes[shape], 0);
				if (row->result == 'T')
					builtin_type(type, sizeof(type), row->kinds[kind], row->shapes[shape]);
				else if (row->result == 'S')
					builtin_type(type, sizeof(type), row->kinds[kind], '1');
				else
					snprintf(type, sizeof(type), "struct");
				snprintf(wanted, sizeof(wanted), "%s runtime", type);
				check_value(row->name, BUILTIN_HEAD, call, "; }", wanted);
				builtin_write_call(call, sizeof(call), row, row->kinds[kind], row->shapes[shape], -1);
				check_split(row->name, BUILTIN_HEAD, call, "; }", WRONG_COUNT);
				builtin_write_call(call, sizeof(call), row, row->kinds[kind], row->shapes[shape], 1);
				check_split(row->name, BUILTIN_HEAD, call, "; }", WRONG_COUNT);
			}
		}
		for (kind = 0; all_kinds[kind] != '\0'; kind++) {
			if (strchr(row->kinds, all_kinds[kind]) != NULL)
				continue;
			builtin_write_call(call, sizeof(call), row, all_kinds[kind], row->shapes[0], 0);
			check_split(row->name, BUILTIN_HEAD, call, "; }", NOT_FIT);
		}
		for (shape = 0; all_shapes[shape] != '\0' && row->strict != 0; shape++) {
			if (strchr(row->shapes, all_shapes[shape]) != NULL)
				continue;
			builtin_write_call(call, sizeof(call), row, row->kinds[0], all_shapes[shape], 0);
			check_split(row->name, BUILTIN_HEAD, call, "; }", NOT_FIT);
		}
	}
	printf("built-in forms: %ld checks\n", checks - before);
}

/* One function of given types: the argument it takes and the type it gives. */
struct fixed_case {
	const char *name;
	const char *argument;
	const char *result;
	int two;		/* whether it takes the argument twice */
};

/* The functions of packed words. */
static const struct fixed_case fixed_cases[] = {
	{ "dot4U8Packed", "u1", "u32", 1 },
	{ "dot4I8Packed", "u1", "i32", 1 },
	{ "pack4x8snorm", "f4", "u32", 0 },
	{ "pack4x8unorm", "f4", "u32", 0 },
	{ "pack4xI8", "i4", "u32", 0 },
	{ "pack4xU8", "u4", "u32", 0 },
	{ "pack4xI8Clamp", "i4", "u32", 0 },
	{ "pack4xU8Clamp", "u4", "u32", 0 },
	{ "pack2x16snorm", "f2", "u32", 0 },
	{ "pack2x16unorm", "f2", "u32", 0 },
	{ "pack2x16float", "f2", "u32", 0 },
	{ "unpack4x8snorm", "u1", "vec4<f32>", 0 },
	{ "unpack4x8unorm", "u1", "vec4<f32>", 0 },
	{ "unpack4xI8", "u1", "vec4<i32>", 0 },
	{ "unpack4xU8", "u1", "vec4<u32>", 0 },
	{ "unpack2x16snorm", "u1", "vec2<f32>", 0 },
	{ "unpack2x16unorm", "u1", "vec2<f32>", 0 },
	{ "unpack2x16float", "u1", "vec2<f32>", 0 }
};

/* The functions of given types and of matrices, and all and any. */
static void
check_builtin_fixed(void)
{
	static const char *const parameters[] = {
		"f1", "f2", "f3", "f4", "i1", "i2", "i3", "i4", "u1", "u2", "u3", "u4", "b1", "b2", "b3", "b4", "m44"
	};
	static const char *const sizes = "234";
	const struct fixed_case *row;
	char call[256];
	char type[64];
	uint32_t index;
	uint32_t at;
	uint32_t columns;
	uint32_t rows;

	for (index = 0; index < sizeof(fixed_cases) / sizeof(fixed_cases[0]); index++) {
		row = &fixed_cases[index];
		if (row->two != 0)
			snprintf(call, sizeof(call), "%s(%s, %s)", row->name, row->argument, row->argument);
		else
			snprintf(call, sizeof(call), "%s(%s)", row->name, row->argument);
		snprintf(type, sizeof(type), "%s runtime", row->result);
		check_value(row->name, BUILTIN_HEAD, call, "; }", type);
		for (at = 0; at < sizeof(parameters) / sizeof(parameters[0]); at++) {
			if (strcmp(parameters[at], row->argument) == 0)
				continue;
			if (row->two != 0)
				snprintf(call, sizeof(call), "%s(%s, %s)", row->name, parameters[at], parameters[at]);
			else
				snprintf(call, sizeof(call), "%s(%s)", row->name, parameters[at]);
			check_split(row->name, BUILTIN_HEAD, call, "; }", NOT_FIT);
		}
		if (row->two != 0)
			snprintf(call, sizeof(call), "%s(%s)", row->name, row->argument);
		else
			snprintf(call, sizeof(call), "%s()", row->name);
		check_split(row->name, BUILTIN_HEAD, call, "; }", WRONG_COUNT);
		if (row->two != 0)
			snprintf(call, sizeof(call), "%s(%s, %s, %s)", row->name, row->argument, row->argument, row->argument);
		else
			snprintf(call, sizeof(call), "%s(%s, %s)", row->name, row->argument, row->argument);
		check_split(row->name, BUILTIN_HEAD, call, "; }", WRONG_COUNT);
	}

	/* Every matrix is transposed; only the square ones have a determinant. */
	for (columns = 0; columns < 3U; columns++) {
		for (rows = 0; rows < 3U; rows++) {
			snprintf(call, sizeof(call), "transpose(m%c%c)", sizes[columns], sizes[rows]);
			snprintf(type, sizeof(type), "mat%cx%c<f32> runtime", sizes[rows], sizes[columns]);
			check_value("transpose", BUILTIN_HEAD, call, "; }", type);
			snprintf(call, sizeof(call), "determinant(m%c%c)", sizes[columns], sizes[rows]);
			if (columns == rows)
				check_value("determinant", BUILTIN_HEAD, call, "; }", "f32 runtime");
			else
				check_split("determinant", BUILTIN_HEAD, call, "; }", NOT_FIT);
		}
	}
	check_split("transpose of a vector", BUILTIN_HEAD, "transpose(f2)", "; }", NOT_FIT);
	check_split("determinant of a scalar", BUILTIN_HEAD, "determinant(f1)", "; }", NOT_FIT);
	check_split("transpose of two", BUILTIN_HEAD, "transpose(m22, m22)", "; }", WRONG_COUNT);
	check_split("determinant of none", BUILTIN_HEAD, "determinant()", "; }", WRONG_COUNT);

	/* all and any take a bool or a vector of them. */
	check_value("all", BUILTIN_HEAD, "all(b1)", "; }", "bool runtime");
	check_value("all", BUILTIN_HEAD, "all(b2)", "; }", "bool runtime");
	check_value("all", BUILTIN_HEAD, "all(b3)", "; }", "bool runtime");
	check_value("all", BUILTIN_HEAD, "all(b4)", "; }", "bool runtime");
	check_value("any", BUILTIN_HEAD, "any(b1)", "; }", "bool runtime");
	check_value("any", BUILTIN_HEAD, "any(b4)", "; }", "bool runtime");
	check_split("all of f32", BUILTIN_HEAD, "all(f1)", "; }", NOT_FIT);
	check_split("any of i32", BUILTIN_HEAD, "any(i2)", "; }", NOT_FIT);
	check_split("all of two", BUILTIN_HEAD, "all(b1, b1)", "; }", WRONG_COUNT);
	check_split("any of none", BUILTIN_HEAD, "any()", "; }", WRONG_COUNT);

	/* The members of the structures of frexp and modf, over every shape. */
	check_value("frexp fract", BUILTIN_HEAD, "frexp(f1).fract", "; }", "f32 runtime");
	check_value("frexp exp", BUILTIN_HEAD, "frexp(f1).exp", "; }", "i32 runtime");
	check_value("frexp fract 2", BUILTIN_HEAD, "frexp(f2).fract", "; }", "vec2<f32> runtime");
	check_value("frexp exp 3", BUILTIN_HEAD, "frexp(f3).exp", "; }", "vec3<i32> runtime");
	check_value("frexp exp 4", BUILTIN_HEAD, "frexp(f4).exp", "; }", "vec4<i32> runtime");
	check_value("modf fract", BUILTIN_HEAD, "modf(f1).fract", "; }", "f32 runtime");
	check_value("modf whole", BUILTIN_HEAD, "modf(f3).whole", "; }", "vec3<f32> runtime");

	/* Arguments of one T have one shape and one kind. */
	check_split("two shapes", BUILTIN_HEAD, "max(f2, f3)", "; }", NOT_FIT);
	check_split("scalar bounds", BUILTIN_HEAD, "clamp(f2, f1, f1)", "; }", NOT_FIT);
	check_split("two kinds", BUILTIN_HEAD, "max(f1, i1)", "; }", NOT_FIT);
	check_split("a bound of another kind", BUILTIN_HEAD, "clamp(u1, i1, u1)", "; }", NOT_FIT);
	check_split("a vector selector of a scalar", BUILTIN_HEAD, "select(f1, f1, b2)", "; }", NOT_FIT);
	check_split("a selector of another size", BUILTIN_HEAD, "select(f3, f3, b2)", "; }", NOT_FIT);
	check_split("a scalar exponent of a vector", BUILTIN_HEAD, "ldexp(f2, i1)", "; }", NOT_FIT);
	check_split("an unsigned exponent", BUILTIN_HEAD, "ldexp(f1, u1)", "; }", NOT_FIT);
	check_split("a signed offset", BUILTIN_HEAD, "extractBits(u1, i1, u1)", "; }", NOT_FIT);
}

/* The memory the functions of memory are called on. */
#define MEMORY_HEAD \
	"var<storage, read_write> au: array<atomic<u32>, 4>; var<workgroup> ai: atomic<i32>;" \
	" var<storage> rr: array<u32>; var<storage> fx: array<u32, 4>; var<workgroup> wa: array<f32, 4>;" \
	" var<workgroup> ws: atomic<u32>; var<private> pv: u32; var<workgroup> wo: array<f32, 4>;" \
	" fn g(u1: u32, i1: i32) { "

/* arrayLength, the atomic functions, the barriers and workgroupUniformLoad. */
static void
check_builtin_memory(void)
{
	static const char *const updates[] = {
		"atomicAdd", "atomicSub", "atomicMax", "atomicMin", "atomicAnd", "atomicOr", "atomicXor", "atomicExchange"
	};
	char call[TEXT_SIZE];
	uint32_t index;

	check_value("arrayLength", MEMORY_HEAD "_ = ", "arrayLength(&rr)", "; }", "u32 runtime");
	check_split("arrayLength of a fixed array", MEMORY_HEAD "_ = ", "arrayLength(&fx)", "; }", NOT_FIT);
	check_split("arrayLength of a private", MEMORY_HEAD "_ = ", "arrayLength(&pv)", "; }", NOT_FIT);
	check_split("arrayLength of an array", MEMORY_HEAD "_ = ", "arrayLength(rr)", "; }", NOT_FIT);
	check_split("arrayLength of none", MEMORY_HEAD "_ = ", "arrayLength()", "; }", WRONG_COUNT);

	check_value("atomicLoad u32", MEMORY_HEAD "_ = ", "atomicLoad(&au[0])", "; }", "u32 runtime");
	check_value("atomicLoad i32", MEMORY_HEAD "_ = ", "atomicLoad(&ai)", "; }", "i32 runtime");
	check_split("atomicLoad of no atomic", MEMORY_HEAD "_ = ", "atomicLoad(&pv)", "; }", NOT_FIT);
	check_split("atomicLoad of a value", MEMORY_HEAD "_ = ", "atomicLoad(u1)", "; }", NOT_FIT);
	check_split("atomicLoad of none", MEMORY_HEAD "_ = ", "atomicLoad()", "; }", WRONG_COUNT);
	check_accepted("atomicStore", MEMORY_HEAD "atomicStore(&au[0], 1); atomicStore(&ai, i1); }");
	check_split("atomicStore has no value", MEMORY_HEAD "_ = ", "atomicStore(&au[0], 1)", "; }", NOT_VALUE);
	check_split("atomicStore of another kind", MEMORY_HEAD "", "atomicStore(&au[0], i1)", "; }", NOT_FIT);
	for (index = 0; index < sizeof(updates) / sizeof(updates[0]); index++) {
		snprintf(call, sizeof(call), "%s(&au[0], 1)", updates[index]);
		check_value(updates[index], MEMORY_HEAD "_ = ", call, "; }", "u32 runtime");
		snprintf(call, sizeof(call), "%s(&ai, i1)", updates[index]);
		check_value(updates[index], MEMORY_HEAD "_ = ", call, "; }", "i32 runtime");
		snprintf(call, sizeof(call), "%s(&ai, u1)", updates[index]);
		check_split(updates[index], MEMORY_HEAD "_ = ", call, "; }", NOT_FIT);
		snprintf(call, sizeof(call), "%s(&ai)", updates[index]);
		check_split(updates[index], MEMORY_HEAD "_ = ", call, "; }", WRONG_COUNT);
		snprintf(call, sizeof(call), MEMORY_HEAD "%s(&au[0], 1); }", updates[index]);
		check_accepted(updates[index], call);
	}
	check_split("an atomic value that does not fit", MEMORY_HEAD "_ = atomicAdd(&au[0], ", "-1", "); }", NOT_U32);
	check_value("compare exchange old", MEMORY_HEAD "_ = ", "atomicCompareExchangeWeak(&au[0], 1, 2).old_value", "; }", "u32 runtime");
	check_value("compare exchange done", MEMORY_HEAD "_ = ", "atomicCompareExchangeWeak(&ai, i1, 2).exchanged", "; }", "bool runtime");
	check_value("compare exchange", MEMORY_HEAD "_ = ", "atomicCompareExchangeWeak(&au[0], u1, u1)", "; }", "struct runtime");
	check_accepted("compare exchange alone", MEMORY_HEAD "atomicCompareExchangeWeak(&au[0], 1, 2); }");
	check_split("compare exchange of two", MEMORY_HEAD "_ = ", "atomicCompareExchangeWeak(&au[0], 1)", "; }", WRONG_COUNT);

	check_accepted("barriers", MEMORY_HEAD "storageBarrier(); textureBarrier(); workgroupBarrier(); }");
	check_split("a barrier with an argument", MEMORY_HEAD "", "workgroupBarrier(1)", "; }", WRONG_COUNT);
	check_split("a barrier has no value", MEMORY_HEAD "let x = ", "workgroupBarrier()", "; }", NOT_VALUE);
	check_split("a barrier is no argument", MEMORY_HEAD "_ = abs(", "storageBarrier()", "); }", NOT_VALUE);

	check_value("uniform load", MEMORY_HEAD "_ = ", "workgroupUniformLoad(&wa)", "; }", "array<f32,4> runtime");
	check_value("uniform load of an atomic", MEMORY_HEAD "_ = ", "workgroupUniformLoad(&ws)", "; }", "u32 runtime");
	check_split("uniform load of a private", MEMORY_HEAD "_ = ", "workgroupUniformLoad(&pv)", "; }", NOT_FIT);
	check_split("uniform load of storage", MEMORY_HEAD "_ = ", "workgroupUniformLoad(&au[0])", "; }", NOT_FIT);
	check_split("uniform load alone", MEMORY_HEAD "", "workgroupUniformLoad(&wa)", "; }", MUST_USE);
}

/* The textures, in the order the accepted calls name them: t0 to t20. */
static const char *const texture_types[] = {
	"texture_1d<f32>", "texture_2d<f32>", "texture_2d_array<f32>", "texture_3d<f32>", "texture_cube<f32>",
	"texture_cube_array<f32>", "texture_multisampled_2d<f32>", "texture_depth_2d", "texture_depth_2d_array",
	"texture_depth_cube", "texture_depth_cube_array", "texture_depth_multisampled_2d",
	"texture_storage_1d<rgba8unorm, read>", "texture_storage_2d<rgba8unorm, read>",
	"texture_storage_2d_array<rgba8unorm, read>", "texture_storage_3d<rgba8unorm, read>",
	"texture_storage_1d<rgba8unorm, write>", "texture_storage_2d<rgba8unorm, write>",
	"texture_storage_2d_array<rgba8unorm, write>", "texture_storage_3d<rgba8unorm, write>", "texture_external"
};
#define TEXTURE_COUNT	(sizeof(texture_types) / sizeof(texture_types[0]))

/* A call a texture function takes for some textures. */
struct texture_case {
	const char *name;
	const char *textures;	/* the numbers of the textures, apart by a space */
	const char *before;	/* what comes before the texture */
	const char *after;	/* what comes after it */
	const char *result;	/* the type it gives, or NULL for none */
};

/* Every call of every texture function, from the language's table. */
static const struct texture_case texture_cases[] = {
	{ "textureDimensions", "0 12 16", "", "", "u32" },
	{ "textureDimensions", "1 2 4 5 6 7 8 9 10 11 13 14 17 18 20", "", "", "vec2<u32>" },
	{ "textureDimensions", "3 15 19", "", "", "vec3<u32>" },
	{ "textureDimensions", "0", "", ", i1", "u32" },
	{ "textureDimensions", "1 2 4 5 7 8 9 10", "", ", i1", "vec2<u32>" },
	{ "textureDimensions", "3", "", ", i1", "vec3<u32>" },
	{ "textureNumLayers", "2 5 8 10 14 18", "", "", "u32" },
	{ "textureNumLevels", "0 1 2 3 4 5 7 8 9 10", "", "", "u32" },
	{ "textureNumSamples", "6 11", "", "", "u32" },
	{ "textureLoad", "0", "", ", i1, i1", "vec4<f32>" },
	{ "textureLoad", "1 6", "", ", i2, i1", "vec4<f32>" },
	{ "textureLoad", "2", "", ", i2, i1, i1", "vec4<f32>" },
	{ "textureLoad", "3", "", ", i3, i1", "vec4<f32>" },
	{ "textureLoad", "7 11", "", ", i2, i1", "f32" },
	{ "textureLoad", "8", "", ", i2, i1, i1", "f32" },
	{ "textureLoad", "20", "", ", i2", "vec4<f32>" },
	{ "textureLoad", "12", "", ", i1", "vec4<f32>" },
	{ "textureLoad", "13", "", ", i2", "vec4<f32>" },
	{ "textureLoad", "14", "", ", i2, i1", "vec4<f32>" },
	{ "textureLoad", "15", "", ", i3", "vec4<f32>" },
	{ "textureStore", "16", "", ", i1, f4", NULL },
	{ "textureStore", "17", "", ", i2, f4", NULL },
	{ "textureStore", "18", "", ", i2, i1, f4", NULL },
	{ "textureStore", "19", "", ", i3, f4", NULL },
	{ "textureSample", "0", "", ", s, f1", "vec4<f32>" },
	{ "textureSample", "1", "", ", s, f2", "vec4<f32>" },
	{ "textureSample", "1", "", ", s, f2, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSample", "2", "", ", s, f2, i1", "vec4<f32>" },
	{ "textureSample", "2", "", ", s, f2, i1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSample", "3", "", ", s, f3", "vec4<f32>" },
	{ "textureSample", "3", "", ", s, f3, vec3i(1, 2, 3)", "vec4<f32>" },
	{ "textureSample", "4", "", ", s, f3", "vec4<f32>" },
	{ "textureSample", "5", "", ", s, f3, i1", "vec4<f32>" },
	{ "textureSample", "7", "", ", s, f2", "f32" },
	{ "textureSample", "7", "", ", s, f2, vec2i(1, 2)", "f32" },
	{ "textureSample", "8", "", ", s, f2, i1", "f32" },
	{ "textureSample", "8", "", ", s, f2, i1, vec2i(1, 2)", "f32" },
	{ "textureSample", "9", "", ", s, f3", "f32" },
	{ "textureSample", "10", "", ", s, f3, i1", "f32" },
	{ "textureSampleBias", "1", "", ", s, f2, f1", "vec4<f32>" },
	{ "textureSampleBias", "1", "", ", s, f2, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleBias", "2", "", ", s, f2, i1, f1", "vec4<f32>" },
	{ "textureSampleBias", "2", "", ", s, f2, i1, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleBias", "3", "", ", s, f3, f1", "vec4<f32>" },
	{ "textureSampleBias", "3", "", ", s, f3, f1, vec3i(1, 2, 3)", "vec4<f32>" },
	{ "textureSampleBias", "4", "", ", s, f3, f1", "vec4<f32>" },
	{ "textureSampleBias", "5", "", ", s, f3, i1, f1", "vec4<f32>" },
	{ "textureSampleGrad", "1", "", ", s, f2, f2, f2", "vec4<f32>" },
	{ "textureSampleGrad", "1", "", ", s, f2, f2, f2, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleGrad", "2", "", ", s, f2, i1, f2, f2", "vec4<f32>" },
	{ "textureSampleGrad", "2", "", ", s, f2, i1, f2, f2, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleGrad", "3", "", ", s, f3, f3, f3", "vec4<f32>" },
	{ "textureSampleGrad", "3", "", ", s, f3, f3, f3, vec3i(1, 2, 3)", "vec4<f32>" },
	{ "textureSampleGrad", "4", "", ", s, f3, f3, f3", "vec4<f32>" },
	{ "textureSampleGrad", "5", "", ", s, f3, i1, f3, f3", "vec4<f32>" },
	{ "textureSampleLevel", "0", "", ", s, f1, f1", "vec4<f32>" },
	{ "textureSampleLevel", "1", "", ", s, f2, f1", "vec4<f32>" },
	{ "textureSampleLevel", "1", "", ", s, f2, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleLevel", "2", "", ", s, f2, i1, f1", "vec4<f32>" },
	{ "textureSampleLevel", "2", "", ", s, f2, i1, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureSampleLevel", "3", "", ", s, f3, f1", "vec4<f32>" },
	{ "textureSampleLevel", "3", "", ", s, f3, f1, vec3i(1, 2, 3)", "vec4<f32>" },
	{ "textureSampleLevel", "4", "", ", s, f3, f1", "vec4<f32>" },
	{ "textureSampleLevel", "5", "", ", s, f3, i1, f1", "vec4<f32>" },
	{ "textureSampleLevel", "7", "", ", s, f2, i1", "f32" },
	{ "textureSampleLevel", "7", "", ", s, f2, i1, vec2i(1, 2)", "f32" },
	{ "textureSampleLevel", "8", "", ", s, f2, i1, i1", "f32" },
	{ "textureSampleLevel", "8", "", ", s, f2, i1, i1, vec2i(1, 2)", "f32" },
	{ "textureSampleLevel", "9", "", ", s, f3, i1", "f32" },
	{ "textureSampleLevel", "10", "", ", s, f3, i1, i1", "f32" },
	{ "textureSampleCompare", "7", "", ", sc, f2, f1", "f32" },
	{ "textureSampleCompare", "7", "", ", sc, f2, f1, vec2i(1, 2)", "f32" },
	{ "textureSampleCompare", "8", "", ", sc, f2, i1, f1", "f32" },
	{ "textureSampleCompare", "8", "", ", sc, f2, i1, f1, vec2i(1, 2)", "f32" },
	{ "textureSampleCompare", "9", "", ", sc, f3, f1", "f32" },
	{ "textureSampleCompare", "10", "", ", sc, f3, i1, f1", "f32" },
	{ "textureSampleCompareLevel", "7", "", ", sc, f2, f1", "f32" },
	{ "textureSampleCompareLevel", "7", "", ", sc, f2, f1, vec2i(1, 2)", "f32" },
	{ "textureSampleCompareLevel", "8", "", ", sc, f2, i1, f1", "f32" },
	{ "textureSampleCompareLevel", "8", "", ", sc, f2, i1, f1, vec2i(1, 2)", "f32" },
	{ "textureSampleCompareLevel", "9", "", ", sc, f3, f1", "f32" },
	{ "textureSampleCompareLevel", "10", "", ", sc, f3, i1, f1", "f32" },
	{ "textureGather", "1", "0, ", ", s, f2", "vec4<f32>" },
	{ "textureGather", "1", "1, ", ", s, f2, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGather", "2", "2, ", ", s, f2, i1", "vec4<f32>" },
	{ "textureGather", "2", "3, ", ", s, f2, i1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGather", "4", "0u, ", ", s, f3", "vec4<f32>" },
	{ "textureGather", "5", "3i, ", ", s, f3, i1", "vec4<f32>" },
	{ "textureGather", "7", "", ", s, f2", "vec4<f32>" },
	{ "textureGather", "7", "", ", s, f2, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGather", "8", "", ", s, f2, i1", "vec4<f32>" },
	{ "textureGather", "8", "", ", s, f2, i1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGather", "9", "", ", s, f3", "vec4<f32>" },
	{ "textureGather", "10", "", ", s, f3, i1", "vec4<f32>" },
	{ "textureGatherCompare", "7", "", ", sc, f2, f1", "vec4<f32>" },
	{ "textureGatherCompare", "7", "", ", sc, f2, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGatherCompare", "8", "", ", sc, f2, i1, f1", "vec4<f32>" },
	{ "textureGatherCompare", "8", "", ", sc, f2, i1, f1, vec2i(1, 2)", "vec4<f32>" },
	{ "textureGatherCompare", "9", "", ", sc, f3, f1", "vec4<f32>" },
	{ "textureGatherCompare", "10", "", ", sc, f3, i1, f1", "vec4<f32>" },
	{ "textureSampleBaseClampToEdge", "1 20", "", ", s, f2", "vec4<f32>" }
};
#define TEXTURE_CASE_COUNT	(sizeof(texture_cases) / sizeof(texture_cases[0]))

/* Whether the list of numbers has a number. */
static int
texture_listed(
	const char *list,
	uint32_t number)
{
	const char *at;
	char *end;
	unsigned long found;

	for (at = list; *at != '\0'; at = end) {
		found = strtoul(at, &end, 10);
		if (found == number)
			return 1;
		if (end == at)
			break;
	}
	return 0;
}

/* Writes the declarations of the textures and samplers, and the head of a function. */
static void
texture_head(
	char *head,
	size_t size)
{
	uint32_t index;
	size_t length;

	length = 0;
	for (index = 0; index < TEXTURE_COUNT; index++)
		length += (size_t)snprintf(head + length, size - length, "@group(0) @binding(%u) var t%u: %s;\n",
					   index, index, texture_types[index]);
	snprintf(head + length, size - length,
		 "@group(1) @binding(0) var s: sampler; @group(1) @binding(1) var sc: sampler_comparison;\n"
		 "fn g(f1: f32, f2: vec2f, f3: vec3f, f4: vec4f, i1: i32, i2: vec2i, i3: vec3i, u1: u32) { ");
}

/* Checks that a source is refused at its middle part, for its count or its types. */
static void
check_refused_call(
	const char *label,
	const char *before,
	const char *at,
	const char *after)
{
	static char source[TEXT_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	int status;
	int text;

	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	module = read_source(label, source);
	if (module == NULL)
		return;
	checked = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_check(module, &checked, &error);
	if (status == 0) {
		check(0, label, source);
		printf("  '%s' was accepted\n", at);
		wgsl_checked_free(checked);
		wgsl_module_free(module);
		return;
	}
	text = strcmp(error.text, NOT_FIT) == 0 || strcmp(error.text, WRONG_COUNT) == 0;
	check(status == EINVAL && text && error.offset == strlen(before) && error.length == strlen(at), label, source);
	if (!text || error.offset != strlen(before))
		printf("  '%s' refused with '%s' at %u,%u\n", at, error.text, error.offset, error.length);
	wgsl_module_free(module);
}

/* Every texture function over every texture, with the calls of the table and every other one refused. */
static void
check_texture_table(void)
{
	static char head[TEXT_SIZE];
	static char statement[TEXT_SIZE];
	const struct texture_case *row;
	const struct texture_case *taken;
	const char *lead;
	char call[256];
	char wanted[64];
	uint32_t index;
	uint32_t other;
	uint32_t texture;
	int accepted;
	long before;

	before = checks;
	texture_head(head, sizeof(head));
	for (index = 0; index < TEXTURE_CASE_COUNT; index++) {
		row = &texture_cases[index];
		lead = row->result == NULL ? "" : "_ = ";
		snprintf(statement, sizeof(statement), "%s%s", head, lead);
		for (texture = 0; texture < TEXTURE_COUNT; texture++) {
			snprintf(call, sizeof(call), "%s(%st%u%s)", row->name, row->before, texture, row->after);
			accepted = 0;
			for (other = 0; other < TEXTURE_CASE_COUNT; other++) {
				taken = &texture_cases[other];
				if (strcmp(taken->name, row->name) == 0 && strcmp(taken->before, row->before) == 0 &&
				    strcmp(taken->after, row->after) == 0 && texture_listed(taken->textures, texture))
					break;
			}
			if (other < TEXTURE_CASE_COUNT)
				accepted = 1;
			if (accepted == 0) {
				check_refused_call(row->name, statement, call, "; }");
				continue;
			}
			if (taken->result == NULL) {
				static char source[TEXT_SIZE];

				snprintf(source, sizeof(source), "%s%s; }", statement, call);
				check_accepted(row->name, source);
				continue;
			}
			snprintf(wanted, sizeof(wanted), "%s runtime", taken->result);
			check_value(row->name, statement, call, "; }", wanted);
		}
	}
	printf("texture calls: %ld checks\n", checks - before);

	/* A sampler of the other kind, and an offset where none is taken. */
	snprintf(statement, sizeof(statement), "%s_ = ", head);
	check_split("sample with a comparison sampler", statement, "textureSample(t1, sc, f2)", "; }", NOT_FIT);
	check_split("compare with a sampler", statement, "textureSampleCompare(t7, s, f2, f1)", "; }", NOT_FIT);
	check_split("gather with a comparison sampler", statement, "textureGather(0, t1, sc, f2)", "; }", NOT_FIT);
	check_split("gather compare with a sampler", statement, "textureGatherCompare(t7, s, f2, f1)", "; }", NOT_FIT);
	check_split("an offset on a cube", statement, "textureSample(t4, s, f3, vec3i(1, 2, 3))", "; }", WRONG_COUNT);
	check_split("an offset on a cube array", statement, "textureSampleLevel(t5, s, f3, i1, f1, vec3i())", "; }", WRONG_COUNT);
	check_split("an offset on a depth cube", statement, "textureGather(t9, s, f3, vec3i())", "; }", WRONG_COUNT);
	check_split("an offset on 1d", statement, "textureSample(t0, s, f1, 1)", "; }", WRONG_COUNT);
	check_split("an offset to base clamp", statement, "textureSampleBaseClampToEdge(t1, s, f2, vec2i())", "; }", WRONG_COUNT);
	check_split("a gather of no component", statement, "textureGather(t1, s, f2)", "; }", NOT_FIT);
	check_split("a depth gather with a component", statement, "textureGather(0, t7, s, f2)", "; }", NOT_FIT);
}

/* Storage textures of other formats store and load values of their format's kind. */
static void
check_texture_formats(void)
{
	check_accepted("uint store", "@group(0) @binding(0) var t: texture_storage_2d<rgba32uint, write>; fn g() { textureStore(t, vec2i(), vec4u()); }");
	check_accepted("sint store", "@group(0) @binding(0) var t: texture_storage_1d<r32sint, write>; fn g() { textureStore(t, 0u, vec4(1, 2, 3, 4)); }");
	check_accepted("unorm store", "@group(0) @binding(0) var t: texture_storage_2d<bgra8unorm, write>; fn g() { textureStore(t, vec2u(), vec4(0.5)); }");
	check_split("a float to uint", "@group(0) @binding(0) var t: texture_storage_2d<rg32uint, write>; fn g() { ",
		    "textureStore(t, vec2i(), vec4f())", "; }", NOT_FIT);
	check_value("a read write load", "@group(0) @binding(0) var t: texture_storage_2d<r32uint, read_write>; fn g() { _ = ",
		    "textureLoad(t, vec2i())", "; }", "vec4<u32> runtime");
	check_value("a sint load", "@group(0) @binding(0) var t: texture_storage_3d<rg32sint, read>; fn g() { _ = ",
		    "textureLoad(t, vec3u())", "; }", "vec4<i32> runtime");
	check_value("an unsigned sample type", "@group(0) @binding(0) var t: texture_2d<u32>; fn g() { _ = ",
		    "textureLoad(t, vec2u(1), 0i)", "; }", "vec4<u32> runtime");
	check_value("an integer gather", "@group(0) @binding(0) var t: texture_2d<i32>; @group(0) @binding(1) var s: sampler; fn g() { _ = ",
		    "textureGather(1, t, s, vec2f())", "; }", "vec4<i32> runtime");
	check_split("sampling integers", "@group(0) @binding(0) var t: texture_2d<i32>; @group(0) @binding(1) var s: sampler; fn g() { _ = ",
		    "textureSample(t, s, vec2f())", "; }", NOT_FIT);
	check_value("a texture parameter", "@group(0) @binding(0) var s: sampler; fn g(t: texture_2d<f32>) { _ = ",
		    "textureSample(t, s, vec2f())", "; }", "vec4<f32> runtime");
}

/* The declarations of the texture examples. */
#define TEXTURE_PAIR \
	"@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;\n"

/* The examples of the rules of the built-in functions, values worked out by hand. */
static void
check_builtin_examples(void)
{
	check_value("max abstract", "const c = ", "max(1, 2.5)", ";", "AbstractFloat = 0x1.4p+1");
	check_value("max with f32", "fn f() { let x: f32 = 1.0; _ = ", "max(1, x)", "; }", "f32 runtime");
	check_split("max of u32 and i32", "const c = ", "max(1u, 2i)", ";", NOT_FIT);
	check_value("clamp abstract", "const c = ", "clamp(1, -5, 5)", ";", "AbstractInt = 1");
	check_value("clamp in a let", "fn f() { let y = clamp(1, -5, 5); _ = ", "y", "; }", "i32 runtime");
	check_value("sqrt", "const c = ", "sqrt(4)", ";", "AbstractFloat = 0x1p+1");
	check_split("sign of u32", "const c = ", "sign(1u)", ";", NOT_FIT);
	check_value("abs", "const c = ", "abs(-1)", ";", "AbstractInt = 1");
	check_value("one bits", "const c: i32 = 1; const d = ", "countOneBits(7)", ";", "i32 = 3i");
	check_value("dot", "const c = ", "dot(vec2(1, 2), vec2(3, 4))", ";", "AbstractInt = 11");
	check_value("ldexp abstract", "const c = ", "ldexp(1, 2)", ";", "AbstractFloat = 0x1p+2");
	check_value("ldexp f32", "const c = ", "ldexp(1f, 2)", ";", "f32 = 0x1p+2f");
	check_taken("ldexp exponent", "const c = ldexp(1f, ", "2", ");", "AbstractInt", "i32");
	check_value("ldexp concrete exponent", "const c = ", "ldexp(1, 2i)", ";", "AbstractFloat = 0x1p+2");
	check_value("ldexp large exponent of an abstract", "const c = ", "ldexp(-9223372036854775807 - 1, i32(511))", ";",
		    "AbstractFloat = -0x1p+574");
	check_value("mix by a scalar", "const c = ", "mix(vec2f(0), vec2f(1), 0.5)", ";", "vec2<f32> = (0x1p-1f, 0x1p-1f)");
	check_split("mix of scalars by a vector", "const c = ", "mix(0.0, 1.0, vec2f(1))", ";", NOT_FIT);
	check_value("select abstract", "const c = ", "select(1, 2.5, true)", ";", "AbstractFloat = 0x1.4p+1");
	check_value("select vectors", "const c = ", "select(vec2f(), vec2f(), true)", ";", "vec2<f32> = (0x0p+0f, 0x0p+0f)");
	check_split("select by a vector of scalars", "const c = ", "select(1, 2, vec2(true, false))", ";", NOT_FIT);

	check_split("clamp bounds of a runtime value", "fn f(x: f32) { _ = ", "clamp(x, 2, 1)", "; }", LOW_HIGH);
	check_split("bits of a runtime value", "fn f(x: i32) { _ = ", "extractBits(x, 30, 3)", "; }", OUTSIDE_BITS);
	check_split("exponent of a runtime value", "fn f(x: f32) { _ = ", "ldexp(x, 200)", "; }", EXPONENT);
	check_split("edges with a runtime value", "fn f(x: f32) { _ = ", "smoothstep(1, 1, x)", "; }", SAME_EDGES);
	check_accepted("runtime bounds", "fn f(x: f32, y: f32) { _ = clamp(x, y, 1.0); _ = smoothstep(y, y, x); }");
	check_accepted("a quiet call", "const c = false && (sqrt(-1.0) == 0.0);");

	check_value("frexp fraction", "const c = ", "frexp(1.5).fract", ";", "AbstractFloat = 0x1.8p-1");
	check_value("frexp exponent", "const c = ", "frexp(1.5).exp", ";", "AbstractInt = 1");
	check_value("frexp in a let", "fn f() { let r = frexp(1.5); _ = ", "r", "; }", "struct runtime");
	check_value("frexp let fraction", "fn f() { let r = frexp(1.5); _ = ", "r.fract", "; }", "f32 runtime");
	check_value("frexp let exponent", "fn f() { let r = frexp(1.5); _ = ", "r.exp", "; }", "i32 runtime");
	check_value("frexp of a vector", "const c = ", "frexp(vec2f(1, 2)).exp", ";", "vec2<i32> = (1i, 2i)");
	check_value("modf of a parameter", "fn f(x: f32) { _ = ", "modf(x).whole", "; }", "f32 runtime");
	check_value("modf fraction", "const c = ", "modf(2.5).fract", ";", "AbstractFloat = 0x1p-1");
	check_value("modf whole", "const c = ", "modf(2.5).whole", ";", "AbstractFloat = 0x1p+1");
	check_split("no member", "fn f() { _ = frexp(1.5).", "foo", "; }", NO_MEMBER);
	check_split("no member of modf", "fn f() { _ = modf(1.5).", "exp", "; }", NO_MEMBER);
	check_split("no member of exchange", "var<workgroup> a: atomic<u32>; fn f() { _ = atomicCompareExchangeWeak(&a, 1, 2).",
		    "fract", "; }", NO_MEMBER);
	check_value("abstract struct constant", "const c = frexp(1.5); const d = ", "c.fract", ";", "AbstractFloat = 0x1.8p-1");
	check_value("struct in an array", "const c = ", "array(frexp(1.5))[0].fract", ";", "f32 = 0x1.8p-1f");
	check_value("structs of two kinds in an array", "fn f(x: f32) { _ = ", "array(frexp(1.5), frexp(x))[0].exp", "; }",
		    "i32 runtime");
	check_accepted("struct in a var", "fn f(x: f32) { var r = frexp(1.5); r = frexp(x); _ = r.exp + 1i; }");
	check_accepted("abstract struct assigned", "fn f() { var r = frexp(1.5); r = frexp(1.5); _ = r.fract + 1.0f; }");
	check_accepted("struct thrown away", "fn f() { _ = frexp(1.5); _ = modf(vec3(1.5)); }");

	check_taken("atomic value", "var<storage, read_write> a: array<atomic<u32>, 4>; fn f() { atomicAdd(&a[0], ", "1", "); }",
		    "AbstractInt", "u32");
	check_split("atomic load of no atomic", "var<private> v: u32; fn f() { _ = ", "atomicLoad(&v)", "; }", NOT_FIT);
	check_taken("load coordinates", TEXTURE_PAIR "fn f() { _ = textureLoad(t, ", "vec2(1, 2)", ", 0); }",
		    "vec2<AbstractInt>", "vec2<i32>");
	check_accepted("coordinates and level of two kinds", TEXTURE_PAIR "fn f() { _ = textureLoad(t, vec2u(1), 0i); }");
	check_accepted("unsigned level and layer",
		       "@group(0) @binding(0) var t: texture_depth_2d_array; @group(0) @binding(1) var s: sampler;\n"
		       "fn f(u: u32) { _ = textureDimensions(t, u); _ = textureSample(t, s, vec2f(), u); _ = textureSampleLevel(t, s, vec2f(), u, u); }");
	check_taken("sample coordinates", TEXTURE_PAIR "fn f() { _ = textureSample(t, s, ", "vec2(0, 0)", "); }",
		    "vec2<AbstractInt>", "vec2<f32>");
	check_split("an offset outside", TEXTURE_PAIR "fn f(uv: vec2f) { _ = textureSample(t, s, uv, ", "vec2(1, 8)", "); }",
		    OFFSET_RANGE);
	check_split("an offset below", TEXTURE_PAIR "fn f(uv: vec2f) { _ = textureSample(t, s, uv, ", "vec2(-9, 0)", "); }",
		    OFFSET_RANGE);
	check_accepted("the offsets at the edges", TEXTURE_PAIR "fn f(uv: vec2f) { _ = textureSample(t, s, uv, vec2(-8, 7)); }");
	check_split("a quiet offset", TEXTURE_PAIR "override o: i32 = 1; fn f(uv: vec2f) { _ = textureSample(t, s, uv, ",
		    "vec2i(o, 0)", "); }", NOT_CONST);
	check_split("textureStore has no value", "@group(0) @binding(0) var st: texture_storage_2d<rgba8unorm, write>; fn f() { _ = ",
		    "textureStore(st, vec2i(), vec4f())", "; }", NOT_VALUE);
	check_split("textureLoad alone", TEXTURE_PAIR "fn f() { ", "textureLoad(t, vec2i(), 0)", "; }", MUST_USE);
	check_accepted("an atomic alone", "var<workgroup> a: atomic<u32>; fn f() { atomicAdd(&a, 1); }");
	check_value("a module's own max", "fn max(a: i32, b: i32) -> bool { return true; } fn f() { _ = ", "max(1, 2)", "; }",
		    "bool runtime");

	check_split("too few", "const c = ", "max(1)", ";", WRONG_COUNT);
	check_split("domain", "const c = ", "sqrt(-1)", ";", DOMAIN);
	check_split("too large for f32", "const c = ", "exp(100f)", ";", NOT_F32);
	check_split("low above high", "const c = ", "clamp(0, 2, 1)", ";", LOW_HIGH);
	check_split("a derivative in a const", "const c: f32 = ", "dpdx(1.0)", ";", NOT_CONST);
	check_split("a max thrown away", "fn f() { ", "max(1, 2)", "; }", MUST_USE);
	check_split("a barrier's value", "fn f() { let x = ", "workgroupBarrier()", "; }", NOT_VALUE);
	check_split("an offset that is no constant", TEXTURE_PAIR "fn f(o: vec2i) { _ = textureSample(t, s, vec2f(), ", "o", "); }",
		    NOT_CONST);
	check_split("a component outside", TEXTURE_PAIR "fn f() { _ = textureGather(", "4", ", t, s, vec2f()); }", COMPONENT_RANGE);
	check_split("a component below", TEXTURE_PAIR "fn f() { _ = textureGather(", "-1", ", t, s, vec2f()); }", COMPONENT_RANGE);
	check_split("a component that is no constant", TEXTURE_PAIR "fn f(c: i32) { _ = textureGather(", "c", ", t, s, vec2f()); }",
		    NOT_CONST);
	check_split("a load of a write only texture", "@group(0) @binding(0) var t: texture_storage_2d<rgba8unorm, write>; fn f() { _ = ",
		    "textureLoad(t, vec2i())", "; }", NOT_FIT);

	/* Values from the table of the functions' values. */
	check_value("value abs", "const c = ", "abs(-7i)", ";", "i32 = 7i");
	check_value("value clamp", "const c = ", "clamp(7, 1, 5)", ";", "AbstractInt = 5");
	check_value("value leading zeros", "const c = ", "countLeadingZeros(0u)", ";", "u32 = 32u");
	check_value("value leading bit", "const c = ", "firstLeadingBit(-1i)", ";", "i32 = -1i");
	check_value("value trailing bit", "const c = ", "firstTrailingBit(0u)", ";", "u32 = 4294967295u");
	check_value("value extract", "const c = ", "extractBits(0xf0u, 4u, 4u)", ";", "u32 = 15u");
	check_value("value insert", "const c = ", "insertBits(0u, 15u, 4u, 4u)", ";", "u32 = 240u");
	check_value("value reverse", "const c = ", "reverseBits(1u)", ";", "u32 = 2147483648u");
	check_value("value round half even", "const c = ", "round(2.5)", ";", "AbstractFloat = 0x1p+1");
	check_value("value round up", "const c = ", "round(3.5)", ";", "AbstractFloat = 0x1p+2");
	check_value("value fract", "const c = ", "fract(-0.25)", ";", "AbstractFloat = 0x1.8p-1");
	check_value("value dot", "const c = ", "dot(vec3(1, 2, 3), vec3(4, 5, 6))", ";", "AbstractInt = 32");
	check_value("value cross", "const c = ", "cross(vec3(1, 0, 0), vec3(0, 1, 0))", ";",
		    "vec3<AbstractFloat> = (0x0p+0, 0x0p+0, 0x1p+0)");
	check_value("value determinant", "const c = ", "determinant(mat2x2(1, 2, 3, 4))", ";", "AbstractFloat = -0x1p+1");
	check_value("value transpose", "const c = ", "transpose(mat2x3f(1, 2, 3, 4, 5, 6))", ";",
		    "mat3x2<f32> = (0x1p+0f, 0x1p+2f, 0x1p+1f, 0x1.4p+2f, 0x1.8p+1f, 0x1.8p+2f)");
	check_value("value pack", "const c = ", "pack4x8unorm(vec4f(1, 0, 0, 1))", ";", "u32 = 4278190335u");
	check_value("value unpack", "const c = ", "unpack4x8unorm(0x000000ffu)", ";",
		    "vec4<f32> = (0x1p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f)");
	check_value("value sqrt f32", "const c = ", "sqrt(16.0f)", ";", "f32 = 0x1p+2f");
	check_value("value pow", "const c = ", "pow(2.0, 10.0)", ";", "AbstractFloat = 0x1p+10");
	check_value("value sign", "const c = ", "sign(-3)", ";", "AbstractInt = -1");
	check_value("value step", "const c = ", "step(2.0, 1.0)", ";", "AbstractFloat = 0x0p+0");
}

/* The shaders pages often have, each written for this check. */
static const char *const shaders[] = {
	/* A triangle. */
	"@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {\n"
	"\tconst corners = array(vec2f(0.0, 0.5), vec2f(-0.5, -0.5), vec2f(0.5, -0.5));\n"
	"\treturn vec4f(corners[i], 0.0, 1.0);\n"
	"}\n"
	"@fragment fn fs() -> @location(0) vec4f { return vec4f(1.0, 0.0, 0.0, 1.0); }\n",
	/* Matrices of a uniform buffer and lighting. */
	"struct Uniforms { mvp: mat4x4f, model: mat4x4f, light: vec3f, intensity: f32 }\n"
	"@group(0) @binding(0) var<uniform> u: Uniforms;\n"
	"struct Varying { @builtin(position) position: vec4f, @location(0) normal: vec3f }\n"
	"@vertex fn vs(@location(0) position: vec3f, @location(1) normal: vec3f) -> Varying {\n"
	"\tvar out: Varying;\n"
	"\tout.position = u.mvp * vec4f(position, 1.0);\n"
	"\tlet m = mat3x3f(u.model[0].xyz, u.model[1].xyz, u.model[2].xyz);\n"
	"\tout.normal = normalize(transpose(m) * normal);\n"
	"\treturn out;\n"
	"}\n"
	"@fragment fn fs(input: Varying) -> @location(0) vec4f {\n"
	"\tlet l = normalize(u.light); let n = normalize(input.normal);\n"
	"\tlet diffuse = max(dot(n, l), 0.0);\n"
	"\tlet r = reflect(-l, n); let shine = pow(max(r.z, 0.0), 32.0);\n"
	"\treturn vec4f(vec3f(0.1) + vec3f(diffuse) * u.intensity + vec3f(shine), 1.0);\n"
	"}\n",
	/* Particles moved by a compute shader. */
	"struct Particle { position: vec2f, velocity: vec2f }\n"
	"struct Parameters { dt: f32, count: u32 }\n"
	"@group(0) @binding(0) var<uniform> parameters: Parameters;\n"
	"@group(0) @binding(1) var<storage, read_write> particles: array<Particle>;\n"
	"const gravity = vec2f(0.0, -9.8);\n"
	"override bound: f32 = 1.0;\n"
	"@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {\n"
	"\tlet i = id.x;\n"
	"\tif i >= min(parameters.count, arrayLength(&particles)) { return; }\n"
	"\tvar p = particles[i];\n"
	"\tp.velocity += gravity * parameters.dt;\n"
	"\tp.position += p.velocity * parameters.dt;\n"
	"\tif abs(p.position.y) > bound {\n"
	"\t\tp.velocity.y = -p.velocity.y * 0.9;\n"
	"\t\tp.position.y = clamp(p.position.y, -bound, bound);\n"
	"\t}\n"
	"\tparticles[i] = p;\n"
	"}\n",
	/* Textures and a sampler. */
	"@group(0) @binding(0) var image: texture_2d<f32>; @group(0) @binding(1) var linear_sampler: sampler;\n"
	"@group(0) @binding(2) var target_image: texture_storage_2d<rgba8unorm, write>;\n"
	"@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f {\n"
	"\tlet size = vec2f(textureDimensions(image)); let texel = 1.0 / size;\n"
	"\tvar sum = textureSample(image, linear_sampler, uv);\n"
	"\tfor (var i = -2; i <= 2; i++) {\n"
	"\t\tsum += textureSampleLevel(image, linear_sampler, uv + vec2f(f32(i), 0.0) * texel, 0.0);\n"
	"\t}\n"
	"\tlet sharp = textureSampleGrad(image, linear_sampler, uv, dpdx(uv), dpdy(uv));\n"
	"\treturn mix(sum / 6.0, sharp, smoothstep(0.0, 1.0, uv.x));\n"
	"}\n"
	"@compute @workgroup_size(8, 8) fn copy(@builtin(global_invocation_id) id: vec3u) {\n"
	"\ttextureStore(target_image, id.xy, textureLoad(image, id.xy, 0));\n"
	"}\n",
	/* A workgroup sum with atomics and barriers. */
	"var<workgroup> counter: atomic<u32>; var<workgroup> cache: array<f32, 64>;\n"
	"@group(0) @binding(0) var<storage> values: array<f32>;\n"
	"@group(0) @binding(1) var<storage, read_write> results: array<f32>;\n"
	"@compute @workgroup_size(64) fn main(@builtin(local_invocation_index) index: u32, @builtin(workgroup_id) wid: vec3u) {\n"
	"\tcache[index] = values[wid.x * 64u + index];\n"
	"\tworkgroupBarrier();\n"
	"\tatomicAdd(&counter, 1u);\n"
	"\tlet seen = atomicLoad(&counter); var total = 0.0;\n"
	"\tfor (var i = 0u; i < 64u; i++) { total += cache[i]; }\n"
	"\tstorageBarrier();\n"
	"\tresults[wid.x] = total / f32(max(seen, 1u));\n"
	"\tlet last = workgroupUniformLoad(&cache);\n"
	"\tresults[0] = last[63];\n"
	"}\n"
};

/* Every value expression of the common shaders has a type and a stage. */
static void
check_shaders(void)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	const struct wgsl_node *node;
	uint32_t index;
	uint32_t at;
	uint32_t values;
	int typed;

	for (index = 0; index < sizeof(shaders) / sizeof(shaders[0]); index++) {
		checked = check_source("a shader", shaders[index], &module);
		if (checked == NULL)
			continue;
		values = 0;
		for (at = 1U; at < module->node_count; at++) {
			node = &module->nodes[at];
			typed = 1;
			switch (node->kind) {
			case WGSL_NODE_LITERAL:
			case WGSL_NODE_UNARY:
			case WGSL_NODE_BINARY:
			case WGSL_NODE_INDEX:
			case WGSL_NODE_ACCESS:
				typed = checked->node_stages[at] != WGSL_STAGE_NONE && checked->node_types[at] != 0U;
				values++;
				break;
			case WGSL_NODE_CALL:
				if (checked->node_stages[at] != WGSL_STAGE_NONE)
					typed = checked->node_types[at] != 0U;
				values++;
				break;
			default:
				break;
			}
			check(typed, "a shader", "every value has a type and a stage");
		}
		check(values > 0U, "a shader", "it has values");
		wgsl_checked_free(checked);
		wgsl_module_free(module);
	}
}

/* The large sources of built-in calls. */
static void
check_large_builtins(void)
{
	static char buffer[LARGE_SIZE];
	struct builder builder;
	uint32_t count;
	uint32_t index;
	uint32_t round;
	uint32_t depth;

	builder.bytes = buffer;

	/* Calls nested as deep as they may be, and past it. */
	for (round = 0; round < 2U; round++) {
		depth = round == 0U ? 127U : 200U;
		builder.length = 0;
		for (count = 0; build_room(&builder, 2000U); count++) {
			build(&builder, "const a%u=", count);
			for (index = 0; index < depth; index++)
				build(&builder, "max(1,");
			build(&builder, "1");
			for (index = 0; index < depth; index++)
				build(&builder, ")");
			build(&builder, ";");
		}
		if (round == 0U)
			check_large_source("nested max", &builder, 0, NULL);
		else
			check_large_source("nested max past the limit", &builder, EINVAL, NESTED_DEEP);
	}

	builder.length = 0;
	build(&builder, "fn f() {");
	for (count = 0; build_room(&builder, 32U); count++)
		build(&builder, "_=sin(1);");
	build(&builder, "}");
	check_large_source("many sines", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f() {");
	for (count = 0; build_room(&builder, 96U); count++)
		build(&builder, "_=determinant(mat4x4(1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1));");
	build(&builder, "}");
	check_large_source("many determinants", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, TEXTURE_PAIR "fn f(uv:vec2f){");
	for (count = 0; build_room(&builder, 64U); count++)
		build(&builder, "_=textureSample(t,s,uv,vec2i(1,2));");
	build(&builder, "}");
	check_large_source("many samples", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f() {");
	for (count = 0; build_room(&builder, 32U); count++)
		build(&builder, "_=frexp(1.5).fract;");
	build(&builder, "}");
	check_large_source("many fractions", &builder, 0, NULL);
}

/* Checks an expression's type and stage, for a type written by the test. */
static void
check_form(
	const char *label,
	const char *before,
	const char *expression,
	const char *type)
{
	char wanted[128];

	snprintf(wanted, sizeof(wanted), "%s const", type);
	check_place(label, before, expression, ";", wanted);
}

/* The zero value constructors, with a written type and without. */
static void
check_zero_constructors(void)
{
	check_value("c1 i32", "const c = ", "i32()", ";", "i32 = 0i");
	check_value("c1 u32", "const c = ", "u32()", ";", "u32 = 0u");
	check_value("c1 f32", "const c = ", "f32()", ";", "f32 = 0x0p+0f");
	check_value("c1 bool", "const c = ", "bool()", ";", "bool = false");
	check_value("c1 vector alias", "const c = ", "vec3f()", ";", "vec3<f32> = (0x0p+0f, 0x0p+0f, 0x0p+0f)");
	check_value("c1 matrix", "const c = ", "mat2x2<f32>()", ";", "mat2x2<f32> = (0x0p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f)");
	check_value("c1 array", "const c = ", "array<i32, 3>()", ";", "array<i32,3> = (0i, 0i, 0i)");
	check_value("c1 structure", "struct S { a: i32, b: f32 } const c = ", "S()", ";", "struct = {0i, 0x0p+0f}");
	check_value("c1 alias", "alias T = vec2u; const c = ", "T()", ";", "vec2<u32> = (0u, 0u)");
	check_split("c1 atomic", "const c = ", "atomic<i32>", "();", NOT_MADE);
	check_split("c1 sampler", "const c = ", "sampler", "();", NOT_MADE);
	check_split("c1 texture", "const c = ", "texture_2d<f32>", "();", NOT_MADE);
	check_split("c1 pointer", "const c = ", "ptr<function, i32>", "();", NOT_MADE);
	check_split("c1 runtime array", "const c = ", "array<i32>", "(1, 2);", NOT_MADE);
	check_split("c1 override array", "override n = 2; var<workgroup> w: array<i32, n>; fn f() { _ = ", "array<i32, n>", "(); }", NOT_MADE);
	check_split("c1 atomic structure", "struct S { a: atomic<u32> } const c = ", "S", "(1u);", NOT_MADE);
	check_split("c1 runtime structure", "struct R { a: array<i32> } const c = ", "R", "();", NOT_MADE);

	check_value("c2 vec2", "const c = ", "vec2()", ";", "vec2<AbstractInt> = (0, 0)");
	check_value("c2 vec3", "const c = ", "vec3()", ";", "vec3<AbstractInt> = (0, 0, 0)");
	check_value("c2 vec4", "const c = ", "vec4()", ";", "vec4<AbstractInt> = (0, 0, 0, 0)");
	check_split("c2 matrix", "const c = ", "mat2x2()", ";", CANNOT_MAKE);
	check_split("c2 array", "const c = ", "array()", ";", ELEMENTS);
	check_split("c2 pointer", "const c = ", "ptr", "();", NEEDS_LIST);
	check_split("c2 atomic", "const c = ", "atomic", "(1);", NEEDS_LIST);
	check_split("c2 texture", "const c = ", "texture_2d", "();", NEEDS_LIST);
}

/* The scalar constructors: one scalar, converted. */
static void
check_scalar_constructors(void)
{
	static const char *const sources[] = { "true", "-3i", "7u", "2.5f", "7", "3.75" };
	static const char *const constructors[] = { "bool", "i32", "u32", "f32" };
	static const char *const wanted[4][6] = {
		{ "bool = true", "bool = true", "bool = true", "bool = true", "bool = true", "bool = true" },
		{ "i32 = 1i", "i32 = -3i", "i32 = 7i", "i32 = 2i", "i32 = 7i", "i32 = 3i" },
		{ "u32 = 1u", "u32 = 4294967293u", "u32 = 7u", "u32 = 2u", "u32 = 7u", "u32 = 3u" },
		{ "f32 = 0x1p+0f", "f32 = -0x1.8p+1f", "f32 = 0x1.cp+2f", "f32 = 0x1.4p+1f", "f32 = 0x1.cp+2f", "f32 = 0x1.ep+1f" }
	};
	char expression[64];
	uint32_t made;
	uint32_t from;

	for (made = 0; made < 4U; made++) {
		for (from = 0; from < 6U; from++) {
			snprintf(expression, sizeof(expression), "%s(%s)", constructors[made], sources[from]);
			check_value("c3 table", "const c = ", expression, ";", wanted[made][from]);
		}
	}

	check_value("c3 false", "const c = ", "bool(0u)", ";", "bool = false");
	check_value("c3 negative zero", "const c = ", "bool(-0.0)", ";", "bool = false");
	check_value("c3 large bool", "const c = ", "bool(5000000000)", ";", "bool = true");
	check_value("c3 true", "const c = ", "i32(true)", ";", "i32 = 1i");
	check_value("c3 large u32", "const c = ", "u32(4*1000*1000*1000)", ";", "u32 = 4000000000u");
	check_value("c3 clamp i32", "const c = ", "i32(1e20f)", ";", "i32 = 2147483520i");
	check_value("c3 clamp abstract", "const c = ", "i32(1e10)", ";", "i32 = 2147483647i");
	check_value("c3 clamp u32", "const c = ", "u32(1e20f)", ";", "u32 = 4294967040u");
	check_value("c3 clamp low", "const c = ", "u32(-2.5)", ";", "u32 = 0u");
	check_value("c3 bits", "const c = ", "u32(-1i)", ";", "u32 = 4294967295u");
	check_value("c3 load", "var<private> v: i32; fn f() { _ = ", "u32(v)", "; }", "u32 runtime");
	check_split("c3 abstract to u32", "const c = ", "u32(-1)", ";", NOT_U32);
	check_split("c3 abstract to u32 table", "const c = ", "u32(-7)", ";", NOT_U32);
	check_split("c3 abstract to f32", "const c = ", "f32(5000000000)", ";", NOT_I32);
	check_split("c3 vector", "const c = ", "i32(vec2(1, 2))", ";", CANNOT_MAKE);
	check_split("c3 two", "const c = ", "f32(1, 2)", ";", CANNOT_MAKE);
	check_split("c3 structure", "struct S { a: i32 } const c = ", "i32(S())", ";", CANNOT_MAKE);
}

/* The vector constructors: a scalar, a vector, or parts. */
static void
check_vector_constructors(void)
{
	check_value("c4 splat", "const c = ", "vec3<f32>(1)", ";", "vec3<f32> = (0x1p+0f, 0x1p+0f, 0x1p+0f)");
	check_value("c4 splat u32", "const c = ", "vec2<u32>(7)", ";", "vec2<u32> = (7u, 7u)");
	check_split("c4 not automatic", "const c = ", "vec2<f32>(1i)", ";", CANNOT_MAKE);
	check_split("c4 float to int", "const c = ", "vec2<i32>(1.5)", ";", CANNOT_MAKE);
	check_split("c4 range", "const c = vec2<u32>(", "-1", ");", NOT_U32);

	check_value("c5 ints", "const c = ", "vec3f(vec3i(1, 2, 3))", ";", "vec3<f32> = (0x1p+0f, 0x1p+1f, 0x1.8p+1f)");
	check_value("c5 truncate", "const c = ", "vec2<i32>(vec2f(1.9, -1.9))", ";", "vec2<i32> = (1i, -1i)");
	check_value("c5 bool", "const c = ", "vec2<bool>(vec2i(0, 5))", ";", "vec2<bool> = (false, true)");
	check_value("c5 abstract float", "const c = ", "vec2<i32>(vec2(1.5, 2))", ";", "vec2<i32> = (1i, 2i)");
	check_split("c5 abstract range", "const c = ", "vec2<u32>(vec2(-1, 0))", ";", NOT_U32);
	check_split("c5 size", "const c = ", "vec3<f32>(vec2f())", ";", CANNOT_MAKE);
	check_split("c5 matrix", "const c = ", "vec3f(mat2x2f())", ";", CANNOT_MAKE);

	check_value("c6 front", "const c = ", "vec4f(vec2(1, 2), 3, 4)", ";", "vec4<f32> = (0x1p+0f, 0x1p+1f, 0x1.8p+1f, 0x1p+2f)");
	check_value("c6 middle", "const c = ", "vec4<i32>(1, vec2i(2, 3), 4)", ";", "vec4<i32> = (1i, 2i, 3i, 4i)");
	check_value("c6 automatic", "const c = ", "vec3<f32>(vec2(1, 2), 3)", ";", "vec3<f32> = (0x1p+0f, 0x1p+1f, 0x1.8p+1f)");
	check_split("c6 kind", "const c = ", "vec3<f32>(vec2i(1, 2), 3)", ";", CANNOT_MAKE);
	check_split("c6 too few", "const c = ", "vec3f(1, 2)", ";", CANNOT_MAKE);
	check_split("c6 too many", "const c = ", "vec2f(1, 2, 3)", ";", CANNOT_MAKE);
	check_split("c6 over", "const c = ", "vec4f(vec3f(), vec2f())", ";", CANNOT_MAKE);
	check_split("c6 matrix part", "const c = ", "vec4f(mat2x2f(), 1)", ";", CANNOT_MAKE);
	check_split("c6 range", "const c = vec2<u32>(1, ", "-1", ");", NOT_U32);

	check_value("c7 floats", "const c = ", "vec3(1, 2.5, 3)", ";", "vec3<AbstractFloat> = (0x1p+0, 0x1.4p+1, 0x1.8p+1)");
	check_value("c7 parts", "const c = ", "vec4(1, vec2(2.5, 3), 4)", ";",
		    "vec4<AbstractFloat> = (0x1p+0, 0x1.4p+1, 0x1.8p+1, 0x1p+2)");
	check_value("c7 ints", "const c = ", "vec2(1, 2)", ";", "vec2<AbstractInt> = (1, 2)");
	check_value("c7 concrete", "const c = ", "vec2(1u, 2)", ";", "vec2<u32> = (1u, 2u)");
	check_value("c7 bool", "const c = ", "vec3(true)", ";", "vec3<bool> = (true, true, true)");
	check_value("c7 splat", "const c = ", "vec3(5)", ";", "vec3<AbstractInt> = (5, 5, 5)");
	check_value("c7 vector", "const c = ", "vec3(vec3i(1, 2, 3))", ";", "vec3<i32> = (1i, 2i, 3i)");
	check_split("c7 mixed", "const c = ", "vec2(1u, 2i)", ";", CANNOT_MAKE);
	check_split("c7 bool and int", "const c = ", "vec2(true, 1)", ";", CANNOT_MAKE);
	check_split("c7 count", "const c = ", "vec4(1, 2, 3)", ";", CANNOT_MAKE);
}

/* The matrix constructors: a matrix, columns or scalars. */
static void
check_matrix_constructors(void)
{
	check_value("c8 scalars", "const c = ", "mat2x2(1, 2, 3, 4)", ";", "mat2x2<AbstractFloat> = (0x1p+0, 0x1p+1, 0x1.8p+1, 0x1p+2)");
	check_value("c8 typed scalars", "const c = ", "mat2x2f(1, 2, 3, 4)", ";", "mat2x2<f32> = (0x1p+0f, 0x1p+1f, 0x1.8p+1f, 0x1p+2f)");
	check_value("c8 columns", "const c = ", "mat2x2(vec2(1, 2), vec2(3, 4))", ";",
		    "mat2x2<AbstractFloat> = (0x1p+0, 0x1p+1, 0x1.8p+1, 0x1p+2)");
	check_value("c8 matrix", "const c = ", "mat3x2<f32>(mat3x2f())", ";",
		    "mat3x2<f32> = (0x0p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f)");
	check_value("c8 matrix inferred", "const c = ", "mat2x2(mat2x2(1, 2, 3, 4))", ";",
		    "mat2x2<AbstractFloat> = (0x1p+0, 0x1p+1, 0x1.8p+1, 0x1p+2)");
	check_split("c8 unsigned", "const c = ", "mat2x2(1u, 2, 3, 4)", ";", CANNOT_MAKE);
	check_split("c8 bool", "const c = ", "mat2x2(1, true, 3, 4)", ";", CANNOT_MAKE);
	check_split("c8 typed int", "const c = ", "mat2x2<f32>(1i, 2, 3, 4)", ";", CANNOT_MAKE);
	check_split("c8 count", "const c = ", "mat2x2f(1, 2, 3)", ";", CANNOT_MAKE);
	check_split("c8 shape", "const c = ", "mat2x2f(mat3x3f())", ";", CANNOT_MAKE);
	check_split("c8 mixed forms", "const c = ", "mat2x2(vec2(1, 2), 3, 4)", ";", CANNOT_MAKE);
	check_split("c8 column size", "const c = ", "mat2x2f(vec3f(), vec3f())", ";", CANNOT_MAKE);
	check_split("c8 one scalar", "const c = ", "mat2x2f(1)", ";", CANNOT_MAKE);
}

/* The array constructors, with a written type and without. */
static void
check_array_constructors(void)
{
	check_value("c9 floats", "const c = ", "array<f32, 2>(1, 2)", ";", "array<f32,2> = (0x1p+0f, 0x1p+1f)");
	check_value("c9 vectors", "const c = ", "array<vec2f, 2>(vec2(1, 2), vec2f(3, 4))", ";",
		    "array<vec2<f32>,2> = ((0x1p+0f, 0x1p+1f), (0x1.8p+1f, 0x1p+2f))");
	check_split("c9 too few", "const c = ", "array<i32, 3>(1, 2)", ";", ELEMENTS);
	check_split("c9 too many", "const c = ", "array<i32, 1>(1, 2)", ";", ELEMENTS);
	check_split("c9 element", "const c = array<i32, 2>(1, ", "2.5", ");", NOT_TYPE);

	check_value("c10 floats", "const c = ", "array(1, 2.5)", ";", "array<AbstractFloat,2> = (0x1p+0, 0x1.4p+1)");
	check_value("c10 vectors", "const c = ", "array(vec2(1, 2), vec2f(3, 4))", ";",
		    "array<vec2<f32>,2> = ((0x1p+0f, 0x1p+1f), (0x1.8p+1f, 0x1p+2f))");
	check_value("c10 nested", "const c = ", "array(array(1, 2), array(1.5, 2))", ";",
		    "array<array<AbstractFloat,2>,2> = ((0x1p+0, 0x1p+1), (0x1.8p+0, 0x1p+1))");
	check_value("c10 bool", "const c = ", "array(true)", ";", "array<bool,1> = (true)");
	check_value("c10 concrete", "const c = ", "array(1u, 2)", ";", "array<u32,2> = (1u, 2u)");
	check_value("c10 structures", "struct S { a: i32 } const c = ", "array(S(1), S(2))", ";", "array<struct,2> = ({1i}, {2i})");
	check_value("c10 matrices", "const c = ", "array(mat2x2(1, 2, 3, 4), mat2x2f())", ";",
		    "array<mat2x2<f32>,2> = ((0x1p+0f, 0x1p+1f, 0x1.8p+1f, 0x1p+2f), (0x0p+0f, 0x0p+0f, 0x0p+0f, 0x0p+0f))");
	check_split("c10 bool and int", "const c = ", "array(1, true)", ";", ONE_TYPE);
	check_split("c10 scalar and vector", "const c = ", "array(1, vec2(1, 2))", ";", ONE_TYPE);
	check_split("c10 vector sizes", "const c = ", "array(vec2(1), vec3(1))", ";", ONE_TYPE);
	check_split("c10 counts", "const c = ", "array(array(1, 2), array(1, 2, 3))", ";", ONE_TYPE);
	check_split("c10 signs", "const c = ", "array(1u, 1i)", ";", ONE_TYPE);
	check_split("c10 fraction", "const c = ", "array(1u, 1.5)", ";", ONE_TYPE);
	check_split("c10 two structures", "struct S { a: i32 } struct T { a: i32 } const c = ", "array(S(1), T(1))", ";", ONE_TYPE);
	check_split("c10 matrix shapes", "const c = ", "array(mat2x2f(), mat3x3f())", ";", ONE_TYPE);
	check_split("c10 pointer", "fn f(p: ptr<function, i32>) { _ = ", "array(p)", "; }", NOT_HELD);

	/* A type is nested at most 15 deep: fifteen arrays one in another are one, sixteen are not. */
	check_accepted("c10 deepest", "const c = array(array(array(array(array(array(array(array(array(array(array(array(array(array(array(1)))))))))))))));");
	check_split("c10 too deep", "const c = ", "array(array(array(array(array(array(array(array(array(array(array(array(array(array(array(array(1))))))))))))))))", ";", TOO_DEEP);
}

/* The structure constructors. */
static void
check_structure_constructors(void)
{
	check_value("c12 members", "struct S { a: u32, b: vec2f } const c = ", "S(1, vec2f(2))", ";",
		    "struct = {1u, (0x1p+1f, 0x1p+1f)}");
	check_value("c12 nested", "struct A { x: i32 } struct B { a: A, y: f32 } const c = ", "B(A(3), 4)", ";", "struct = {{3i}, 0x1p+2f}");
	check_value("c12 alias", "struct S { a: i32 } alias T = S; const c = ", "T(5)", ";", "struct = {5i}");
	check_value("c12 named as a type", "struct vec3f { a: i32 } const c = ", "vec3f(1)", ";", "struct = {1i}");
	check_value("c12 runtime", "struct S { a: f32 } fn f(x: f32) { _ = ", "S(x)", "; }", "struct runtime");
	check_split("c12 too many", "struct S { a: i32 } const c = ", "S(1, 2)", ";", MEMBERS);
	check_split("c12 too few", "struct S { a: i32, b: i32 } const c = ", "S(1)", ";", MEMBERS);
	check_split("c12 type", "struct S { a: i32 } const c = S(", "1.5", ");", NOT_TYPE);
}

/* bitcast: the bits of one numeric as another. */
static void
check_bitcasts(void)
{
	static const char *const targets[] = { "i32", "u32", "f32" };
	static const char *const sources[3][5] = {
		{ "-1i", "3221225472u", "1.5f", "1069547520", "-2.0" },
		{ "-1i", "3221225472u", "1.5f", "1069547520", "-2.0" },
		{ "1069547520i", "3221225472u", "1.5f", "1069547520", "-2.0" }
	};
	static const char *const wanted[3][5] = {
		{ "-1i", "-1073741824i", "1069547520i", "1069547520i", "-1073741824i" },
		{ "4294967295u", "3221225472u", "1069547520u", "1069547520u", "3221225472u" },
		{ "0x1.8p+0f", "-0x1p+1f", "0x1.8p+0f", "0x1.8p+0f", "-0x1p+1f" }
	};
	char expression[128];
	char answer[128];
	uint32_t target;
	uint32_t source;

	for (target = 0; target < 3U; target++) {
		for (source = 0; source < 5U; source++) {
			snprintf(expression, sizeof(expression), "bitcast<%s>(%s)", targets[target], sources[target][source]);
			snprintf(answer, sizeof(answer), "%s = %s", targets[target], wanted[target][source]);
			check_value("c13 table", "const c = ", expression, ";", answer);
			snprintf(expression, sizeof(expression), "bitcast<vec2<%s>>(vec2(%s, %s))", targets[target], sources[target][source],
				 sources[target][source]);
			snprintf(answer, sizeof(answer), "vec2<%s> = (%s, %s)", targets[target], wanted[target][source], wanted[target][source]);
			check_value("c13 table of vectors", "const c = ", expression, ";", answer);
		}
	}

	check_value("c13 negative float", "const c = ", "bitcast<u32>(-1.0f)", ";", "u32 = 3212836864u");
	check_value("c13 abstract to f32", "const c = ", "bitcast<f32>(0x3f800000)", ";", "f32 = 0x1p+0f");
	check_value("c13 large unsigned", "const c = ", "bitcast<u32>(4000000000)", ";", "u32 = 4000000000u");
	check_value("c13 whole vector", "const c = ", "bitcast<vec2<u32>>(vec2f(1.0, -2.0))", ";", "vec2<u32> = (1065353216u, 3221225472u)");
	check_value("c13 runtime", "fn f(x: f32) { _ = ", "bitcast<u32>(x)", "; }", "u32 runtime");
	check_split("c13 negative unsigned", "const c = bitcast<u32>(", "-1", ");", NOT_U32);
	check_split("c13 infinite", "const c = ", "bitcast<f32>(0x7f800000)", ";", NOT_FINITE);
	check_split("c13 not finite vector", "const c = ", "bitcast<vec2<f32>>(vec2(0, 0x7fc00000))", ";", NOT_FINITE);
	check_split("c13 no type", "const c = ", "bitcast", "(1.0);", BITCAST_TYPE);
	check_split("c13 two types", "const c = ", "bitcast<u32, i32>", "(1);", TEMPLATE_COUNT);
	check_split("c13 bool", "const c = bitcast<", "bool", ">(1);", BITCAST_GIVES);
	check_split("c13 bool vector", "const c = bitcast<", "vec2<bool>", ">(vec2(1, 1));", BITCAST_GIVES);
	check_split("c13 matrix", "const c = bitcast<", "mat2x2f", ">(1);", BITCAST_GIVES);
	check_split("c13 shape", "const c = ", "bitcast<u32>(vec2(1, 2))", ";", CANNOT_MAKE);
	check_split("c13 bool source", "const c = ", "bitcast<u32>(true)", ";", CANNOT_MAKE);
	check_split("c13 none", "const c = ", "bitcast<u32>()", ";", CANNOT_MAKE);
	check_split("c13 two", "const c = ", "bitcast<u32>(1, 2)", ";", CANNOT_MAKE);
}

/* The calls of the module's functions, and what cannot be called or thrown away. */
static void
check_function_calls(void)
{
	check_value("c14 result", "fn f(a: i32) -> f32 { return 1; } fn g() { let x = ", "f(1)", "; }", "f32 runtime");
	check_taken("c14 argument", "fn f(a: i32) {} fn g() { f(", "1", "); }", "AbstractInt", "i32");
	check_value("c14 declared after", "fn g() { _ = ", "f()", " + 1; } fn f() -> u32 { return 1; }", "u32 runtime");
	check_accepted("c14 pointer", "fn f(p: ptr<function, i32>) {} fn g() { var x: i32; f(&x); }");
	check_accepted("c14 handles", "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;"
		       " fn f(x: texture_2d<f32>, y: sampler) {} fn g() { f(t, s); }");
	check_split("c14 other pointer", "fn f(p: ptr<function, i32>) {} fn g() { var x: f32; f(", "&x", "); }", NOT_TYPE);
	check_split("c14 too few", "fn f(a: i32) {} fn g() { ", "f()", "; }", WRONG_COUNT);
	check_split("c14 too many", "fn f(a: i32) {} fn g() { ", "f(1, 2)", "; }", WRONG_COUNT);
	check_split("c14 type", "fn f(a: i32) {} fn g() { f(", "1.5", "); }", NOT_TYPE);
	check_split("c14 no result", "fn f() {} fn g() { let x = ", "f()", "; }", NOT_VALUE);
	check_split("c14 constant", "const c = ", "f()", "; fn f() -> i32 { return 1; }", NOT_CONST);
	check_split("c14 override", "fn f() -> i32 { return 1; } override o = ", "f()", ";", NOT_OVERRIDE);
	check_split("c14 constant in a function", "fn f() -> i32 { return 1; } fn g() { const k = ", "f()", "; }", NOT_CONST);
	check_value("c14 named as a type", "fn vec2() -> i32 { return 1; } fn g() { _ = ", "vec2()", "; }", "i32 runtime");

	check_split("c15 let", "fn g() { let x = 1; ", "x", "(); }", NOT_CALLED);
	check_split("c15 const", "const a = 1; fn g() { ", "a", "(); }", NOT_CALLED);
	check_split("c15 var", "var<private> v: i32; fn g() { _ = ", "v", "(1); }", NOT_CALLED);
	check_split("c15 parameter", "fn g(p: i32) { _ = ", "p", "(); }", NOT_CALLED);
	check_split("c15 access mode", "const c = ", "read_write", "();", NOT_CALLED);
	check_split("c15 format", "const c = ", "rgba8unorm", "();", NOT_CALLED);

	check_split("c16 vector", "fn g() { ", "vec2f(1, 2)", "; }", MUST_USE);
	check_split("c16 scalar", "fn g() { ", "f32(1)", "; }", MUST_USE);
	check_split("c16 array", "fn g() { ", "array(1)", "; }", MUST_USE);
	check_split("c16 bitcast", "fn g() { ", "bitcast<u32>(1)", "; }", MUST_USE);
	check_split("c16 structure", "struct S { a: i32 } fn g() { ", "S(1)", "; }", MUST_USE);
	check_split("c16 alias", "alias T = i32; fn g() { ", "T()", "; }", MUST_USE);
	check_split("c16 built-in argument", "fn g() { ", "vec2f(abs(1), 2)", "; }", MUST_USE);
	check_split("c16 must_use", "@must_use fn f() -> i32 { return 1; } fn g() { ", "f()", "; }", MUST_USE);
	check_accepted("c16 result thrown away", "fn f() -> i32 { return 1; } fn g() { f(); }");
	check_accepted("c16 no result", "fn f() {} fn g() { f(); }");
	check_accepted("c16 built-in", "@compute @workgroup_size(1) fn g() { workgroupBarrier(); }");
	check_accepted("c16 must_use used", "@must_use fn f() -> i32 { return 1; } fn g() { _ = f(); let x = f(); }");
}

/* The stages of constructions, and what is taken concrete when one argument is not constant. */
static void
check_call_stages(void)
{
	check_value("c17 override", "override o = 1; fn f() { _ = ", "vec2(o, 2)", "; }", "vec2<i32> override");
	check_value("c17 runtime scalar", "fn f(x: i32) { _ = ", "f32(x)", "; }", "f32 runtime");
	check_value("c17 runtime array", "fn f(x: i32) { _ = ", "array<i32, 2>(x, 1)", "; }", "array<i32,2> runtime");
	check_value("c17 runtime bitcast", "fn f(x: i32) { _ = ", "bitcast<u32>(x)", "; }", "u32 runtime");
	check_value("c17 quiet cast", "const c = ", "false && (i32(5000000000) == 1)", ";", "bool = false");
	check_value("c17 quiet division", "const c = ", "false && bool(1 / 0)", ";", "bool = false");
	check_value("c17 quiet bitcast", "const c = ", "false && (bitcast<f32>(0x7f800000) == 1.0f)", ";", "bool = false");
	check_value("c17 quiet parts", "const c = ", "true || (vec2(1 / 0, 1).x == 1)", ";", "bool = true");

	check_value("c18 vector", "fn f(x: f32) { _ = ", "vec2(x, 1)", "; }", "vec2<f32> runtime");
	check_taken("c18 argument", "fn f(x: f32) { _ = vec2(x, ", "1", "); }", "AbstractInt", "f32");
	check_value("c18 ints", "fn f(i: i32) { _ = ", "vec3(1, 2, i)", "; }", "vec3<i32> runtime");
	check_value("c18 vector itself", "fn f(v: vec2f) { _ = ", "vec2(v)", "; }", "vec2<f32> runtime");
	check_value("c18 array", "fn f(x: f32) { _ = ", "array(x, 1)", "; }", "array<f32,2> runtime");
	check_value("c18 override array", "override o = 1.5; fn f() { _ = ", "array(1, o)", "; }", "array<f32,2> override");
	check_split("c18 float and int", "fn f(i: i32) { _ = ", "vec2(i, 1.5)", "; }", CANNOT_MAKE);
}

/* Values of constructions and of the parts of constant composites. */
static void
check_call_values(void)
{
	check_value("v swizzle", "const c = ", "vec3f(1, 2, 3).zx", ";", "vec2<f32> = (0x1.8p+1f, 0x1p+0f)");
	check_value("v array sum", "const c = ", "array(1, 2, 3)[1] + 1", ";", "AbstractInt = 3");
	check_value("v matrix product", "const c = ", "mat2x2(1, 2, 3, 4) * vec2(1, 1)", ";", "vec2<AbstractFloat> = (0x1p+2, 0x1.8p+2)");
	check_value("v scaled", "const c = ", "vec2(1, 2) * 2.0f", ";", "vec2<f32> = (0x1p+1f, 0x1p+2f)");
	check_value("v member of zero", "struct S { a: u32, b: vec2f } const c = ", "S().b.x", ";", "f32 = 0x0p+0f");
	check_value("v huge zero array", "const c = ", "array<i32, 100000000>()[99999999]", ";", "i32 = 0i");

	check_value("v member", "struct S { a: i32, b: vec2f } const s = S(3, vec2f(4, 5)); const c = ", "s.b.y", ";", "f32 = 0x1.4p+2f");
	check_value("v element", "const a = array(1, 2, 3); const c = ", "a[2]", ";", "AbstractInt = 3");
	check_value("v typed element", "const a = array<u32, 3>(7, 8, 9); const c = ", "a[1]", ";", "u32 = 8u");
	check_value("v components", "const v = vec4i(1, 2, 3, 4); const c = ", "v.wz", ";", "vec2<i32> = (4i, 3i)");
	check_value("v component", "const v = vec4i(1, 2, 3, 4); const c = ", "v[2]", ";", "i32 = 3i");
	check_value("v column", "const m = mat2x2f(1, 2, 3, 4); const c = ", "m[1]", ";", "vec2<f32> = (0x1.8p+1f, 0x1p+2f)");
	check_value("v matrix component", "const m = mat2x2f(1, 2, 3, 4); const c = ", "m[1][0]", ";", "f32 = 0x1.8p+1f");
	check_value("v zero element", "const z = array<vec3f, 4>(); const c = ", "z[3].y", ";", "f32 = 0x0p+0f");
	check_value("v nested member", "struct S { a: array<vec2<i32>, 2> } const s = S(array(vec2(1, 2), vec2(3, 4))); const c = ",
		    "s.a[1].x", ";", "i32 = 3i");
	check_value("v direct element", "const v = ", "array(1, 2)[1]", ";", "AbstractInt = 2");
	check_accepted("v assertion", "const_assert array(1, 2)[1] == 2;");
	check_split("v false assertion", "", "const_assert array(1, 2)[1] == 1", ";", ASSERTION);
	check_taken("v use of a constant array", "const T = array(vec2f(0, 1), vec2f(2, 3)); fn f() { let i = 1u; _ = ", "T", "[i].y; }",
		    "array<vec2<f32>,2>", "array<vec2<f32>,2>");
	check_value("v runtime element", "const T = array(vec2f(0, 1), vec2f(2, 3)); fn f() { let i = 1u; _ = ", "T[i].y", "; }", "f32 runtime");
	check_taken("v use of an abstract array", "const U = array(1, 2); fn f() { let i = 1u; _ = ", "U", "[i]; }",
		    "array<AbstractInt,2>", "array<i32,2>");
}

/* Every form of vecN and matCxR, with a written type and without. */
static void
check_forms(void)
{
	static const char *const scalars[] = { "true", "1i", "1u", "1.0f", "1", "1.0" };
	static const char *const written[] = { "bool", "i32", "u32", "f32", "i32", "f32" };
	static const char *const chosen[] = { "bool", "i32", "u32", "f32", "AbstractInt", "AbstractFloat" };
	static const char *const forms[3][9] = {
		{ "s", "2", "ss" },
		{ "s", "3", "sss", "2s", "s2" },
		{ "s", "4", "ssss", "2ss", "s2s", "ss2", "22", "3s", "s3" }
	};
	static const uint32_t form_counts[3] = { 3U, 5U, 9U };
	static const char *const column_scalars[] = { "1.0f", "1.0", "1" };
	static const char *const matrix_chosen[] = { "f32", "AbstractFloat", "AbstractFloat" };
	char expression[512];
	char type[64];
	char part[32];
	const char *form;
	const char *component;
	uint32_t size;
	uint32_t which;
	uint32_t kind;
	uint32_t typed;
	uint32_t columns;
	uint32_t rows;
	uint32_t index;
	uint32_t arguments;
	long before;

	before = checks;
	for (size = 2U; size <= 4U; size++) {
		for (which = 0; which < form_counts[size - 2U]; which++) {
			for (kind = 0; kind < 6U; kind++) {
				for (typed = 0; typed < 2U; typed++) {
					form = forms[size - 2U][which];
					if (typed != 0U)
						snprintf(expression, sizeof(expression), "vec%u<%s>(", size, written[kind]);
					else
						snprintf(expression, sizeof(expression), "vec%u(", size);
					for (index = 0; form[index] != '\0'; index++) {
						if (index != 0U)
							strcat(expression, ", ");
						if (form[index] == 's')
							snprintf(part, sizeof(part), "%s", scalars[kind]);
						else
							snprintf(part, sizeof(part), "vec%c(%s)", form[index], scalars[kind]);
						strcat(expression, part);
					}
					strcat(expression, ")");
					component = chosen[kind];
					if (typed != 0U)
						component = written[kind];
					snprintf(type, sizeof(type), "vec%u<%s>", size, component);
					check_form("vector forms", "const c = ", expression, type);
				}
			}
		}
	}

	for (columns = 2U; columns <= 4U; columns++) {
		for (rows = 2U; rows <= 4U; rows++) {
			for (which = 0; which < 3U; which++) {
				for (kind = 0; kind < 3U; kind++) {
					for (typed = 0; typed < 2U; typed++) {
						if (typed != 0U)
							snprintf(expression, sizeof(expression), "mat%ux%u<f32>(", columns, rows);
						else
							snprintf(expression, sizeof(expression), "mat%ux%u(", columns, rows);
						arguments = columns * rows;
						if (which == 0U) {
							snprintf(part, sizeof(part), "mat%ux%u(", columns, rows);
							strcat(expression, part);
						}
						if (which == 1U)
							arguments = columns;
						for (index = 0; index < arguments; index++) {
							if (index != 0U)
								strcat(expression, ", ");
							if (which == 1U)
								snprintf(part, sizeof(part), "vec%u(%s)", rows, column_scalars[kind]);
							else
								snprintf(part, sizeof(part), "%s", column_scalars[kind]);
							strcat(expression, part);
						}
						if (which == 0U)
							strcat(expression, ")");
						strcat(expression, ")");
						component = matrix_chosen[kind];
						if (typed != 0U)
							component = "f32";
						snprintf(type, sizeof(type), "mat%ux%u<%s>", columns, rows, component);
						check_form("matrix forms", "const c = ", expression, type);
					}
				}
			}
		}
	}
	printf("constructor forms: %ld checks\n", checks - before);
}

/* The calls of large sources. */
static void
check_large_calls(void)
{
	static char buffer[LARGE_SIZE];
	struct builder builder;
	uint32_t count;
	uint32_t index;
	uint32_t round;

	builder.bytes = buffer;

	builder.length = 0;
	build(&builder, "fn f() {");
	for (count = 0; count < 100000U && build_room(&builder, 64U); count++)
		build(&builder, "_=vec2(1,1);");
	build(&builder, "}");
	check_large_source("small vectors", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f() {");
	for (count = 0; build_room(&builder, 4200U); count++) {
		build(&builder, "_=array(1");
		for (index = 1; index < 2047U; index++)
			build(&builder, ",1");
		build(&builder, ");");
	}
	build(&builder, "}");
	check_large_source("longest arrays", &builder, 0, NULL);

	builder.length = 0;
	for (count = 0; build_room(&builder, 200U); count++)
		build(&builder, "const a%u=array(array(array(array(array(array(array(array(array(array(array(array(array(array(array(1,2)))))))))))))));", count);
	check_large_source("nested arrays", &builder, 0, NULL);

	/* A constant of 2047 values converted again and again fills the room of the constant values. */
	builder.length = 0;
	build(&builder, "const a=array(1.0");
	for (index = 1; index < 2047U; index++)
		build(&builder, ",1.0");
	build(&builder, ");");
	for (count = 0; count < 3000U && build_room(&builder, 64U); count++)
		build(&builder, "const b%u:array<f32,2047>=a;", count);
	check_large_source("converted arrays", &builder, EINVAL, TOO_LARGE);

	/* The most elements an array made from values may have, and one more. */
	for (round = 0; round < 4U; round++) {
		builder.length = 0;
		if (round < 2U)
			build(&builder, "const c=array(1");
		else
			build(&builder, "const c=array<i32,%u>(1", 2047U + round % 2U);
		for (index = 1; index < 2047U + round % 2U; index++)
			build(&builder, ",1");
		build(&builder, ");");
		if (round % 2U == 0U)
			check_large_source("most elements", &builder, 0, NULL);
		else
			check_large_source("one too many", &builder, EINVAL, MOST);
	}

	builder.length = 0;
	build(&builder, "struct S {");
	for (index = 0; index < 1023U; index++)
		build(&builder, "m%u:i32,", index);
	build(&builder, "}");
	for (count = 0; build_room(&builder, 2200U); count++) {
		build(&builder, "const c%u=S(1", count);
		for (index = 1; index < 1023U; index++)
			build(&builder, ",1");
		build(&builder, ");");
	}
	check_large_source("widest structures", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "fn f(");
	for (index = 0; index < 255U; index++)
		build(&builder, "p%u:i32,", index);
	build(&builder, "){}fn g(){");
	for (count = 0; count < 1500U && build_room(&builder, 600U); count++) {
		build(&builder, "f(1");
		for (index = 1; index < 255U; index++)
			build(&builder, ",1");
		build(&builder, ");");
	}
	build(&builder, "}");
	check_large_source("widest calls", &builder, 0, NULL);

	builder.length = 0;
	build(&builder, "@must_use ");
	for (count = 0; count < 12000U && build_room(&builder, 64U); count++)
		build(&builder, "@diagnostic(off,derivative_uniformity)");
	build(&builder, "fn f()->i32{return 1;}fn g(){");
	for (index = 0; index < 100000U && build_room(&builder, 64U); index++)
		build(&builder, "_=f();");
	build(&builder, "}");
	printf("large must_use: %u attributes, %u calls\n", count, index);
	check_large_source("must_use calls", &builder, 0, NULL);
}
