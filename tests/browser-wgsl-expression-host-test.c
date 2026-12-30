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
 * taken as, large sources on a 1 MiB stack, the failure of each allocation
 * and mutated sources.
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

static void check(int condition, const char *what, const char *detail);
static void text_add(struct text *text, const char *bytes, size_t length);
static void text_put(struct text *text, const char *string);
static struct wgsl_module *read_source(const char *label, const char *source);
static struct wgsl_checked *check_source(const char *label, const char *source, struct wgsl_module **module);
static void write_type(struct text *text, const struct wgsl_checked *checked, uint32_t type);
static void write_value(struct text *text, const struct wgsl_checked *checked, uint32_t type, uint32_t number, uint32_t *index);
static void write_answer(struct text *text, const struct wgsl_checked *checked, uint32_t node);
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

	/* The large sources, the failures and the mutations. */
	check_large();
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
		text_put(text, number);
		return;
	case WGSL_TYPE_REFERENCE:
		text_put(text, "ref<");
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
	if (checked->node_stages[node] == WGSL_STAGE_UNKNOWN) {
		text_put(text, "unknown");
		return;
	}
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
	check_value("2 variable", "var<private> v: i32; fn f() { _ = ", "v", "; }", "ref<private,i32,read_write> runtime");
	check_value("2 function variable", "fn f() { var v: u32; _ = ", "v", "; }", "ref<function,u32,read_write> runtime");
	check_value("2 type name", "alias a = ", "i32", ";", "i32 none");
	check_value("2 untyped let", "fn f() { let x = 1; _ = ", "x", "; }", "unknown");
	check_value("2 untyped var", "fn f() { var x = 1; _ = ", "x", "; }", "unknown");
	check_value("2 call", "const c = ", "abs(1)", ";", "unknown");
	check_value("2 unknown const", "const a = abs(1); const c = ", "a", ";", "unknown");
	check_value("2 unknown operand", "const c = ", "1 + abs(1)", ";", "unknown");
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
	check_value("4 pointer", "fn f(p: ptr<function, i32>) { _ = ", "*p", "; }", "unknown");
	check_split("4 minus u32", "const c = ", "-1u", ";", NOT_OPERATOR);
	check_split("4 minus bool", "const c = ", "-true", ";", NOT_OPERATOR);
	check_split("4 minus matrix", "fn f(m: mat2x2f) { _ = ", "-m", "; }", NOT_OPERATOR);
	check_split("4 complement float", "const c = ", "~1.5", ";", NOT_OPERATOR);
	check_split("4 complement bool", "const c = ", "~true", ";", NOT_OPERATOR);
	check_split("4 not integer", "const c = ", "!1", ";", NOT_OPERATOR);
	check_split("4 smallest abstract", "const c = ", "-(-9223372036854775807 - 1)", ";", NOT_64);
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
	check_value("7 unknown left", "const c = ", "all(true) && (1 == 1)", ";", "unknown");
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
	check_accepted("8 unknown", "const c: i32 = abs(1);");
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
	check_accepted("10 unknown", "const_assert all(true);");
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
	check_accepted("12 unknown", "struct S { @align(abs(16)) a: i32 }");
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
	check_taken("13 not taken", "fn f(x: u32) { _ = ", "x + 1u", "; }", "u32", "-");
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
	static struct wgsl_checked *const untouched = (struct wgsl_checked *)&untouched;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_error error;
	long which;
	int status;

	module = read_source("memory", every_expression);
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
		"var", "const_assert", "n", "m", "o", "v", "a", "b", "abs", "array"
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
