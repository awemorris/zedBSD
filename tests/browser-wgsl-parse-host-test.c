/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WGSL parser (libbrowser/wgsl/): each rule of the module, its
 * directives, declarations and expressions with a source that keeps it and
 * one that breaks it, the table of template lists and comparisons, every
 * pair of binary operators, the places of errors, the bounds on both sides,
 * damaged and mutated sources, and the failure of each allocation.
 *
 * Every expected tree, text and place below is written by hand from the
 * language's rules, not taken from a run of the parser.
 *
 * A tree is written as its source's names and literals, (+ a b) for a binary
 * operator, (- a) for a unary one, (. a x), ([] a i), (call f a b) and
 * (tmpl vec2 f32); the declarations as (const v type value), (override ...),
 * (var (args) v type value), (alias n type), (assert e), (enable a b),
 * (requires a) and (diagnostic off a.b), with '-' for what is not there.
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
#define MUTATION_SIZE	4096U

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
	"const_assert(array<bool, 2>((a < b), c > d)[1]);\n";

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
static void check_memory_failure(void);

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
	check_places();
	check_module_functions();
	check_bounds();
	check_large();
	check_damaged();
	check_mutations(MUTATIONS * times);
	check_memory_failure();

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
	default:
		text_word(text, "(?");
		break;
	}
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
	check_error("rule 1: a function is not yet read", "fn f() {}", 0, 2, "expected a declaration, found 'fn'");
	check_error("rule 1: a structure is not yet read", "struct S { a : i32 }", 0, 6, "expected a declaration, found 'struct'");
	check_error("rule 1: an attribute is not yet read", "@vertex", 0, 1, "expected a declaration, found '@'");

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

	count = (WGSL_MAX_SOURCE - strlen(prefix)) / strlen(unit);
	source = repeated(prefix, unit, "", count, &length);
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

	accepted = wgsl_fuzz_accepted;
	refused = wgsl_fuzz_refused;
	sources = 1U + (uint32_t)(sizeof(template_values) / sizeof(template_values[0]));
	for (run = 0; run < runs; run++) {
		chosen = random_below(sources);
		if (chosen == 0) {
			length = strlen(every_construct);
			memcpy(bytes, every_construct, length);
		} else {
			snprintf(table, sizeof(table), "const v = %s;", template_values[chosen - 1U]);
			length = strlen(table);
			memcpy(bytes, table, length);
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
check_memory_failure(void)
{
	struct wgsl_module *const untouched = (struct wgsl_module *)&failures;
	struct wgsl_module *module;
	struct wgsl_error error;
	size_t length;
	long which;
	int status;
	int wrong;

	/* Fails the first, then the second, and so on, until the read succeeds. */
	length = strlen(every_construct);
	wrong = 0;
	for (which = 1; which < 10000; which++) {
		module = untouched;
		allocation_countdown = which;
		status = wgsl_module_read(every_construct, length, &module, &error);
		allocation_countdown = 0;
		if (status == 0)
			break;
		if (status != ENOMEM || module != untouched)
			wrong++;
	}

	printf("  %ld allocations\n", which - 1);
	check("rule 17: every failure is ENOMEM and leaves the module", wrong == 0);
	check("rule 17: the read succeeds once nothing fails", status == 0 && which > 5);
	if (status == 0)
		wgsl_module_free(module);
}
