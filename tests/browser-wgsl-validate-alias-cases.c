/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the memory of a WGSL module (the root identifiers and the alias
 * analysis of the language, 11.4.1), of the statements that write the memory
 * of a function, and of the textures and samplers used together.
 *
 * Every expected place, text, root and list is worked out by hand from the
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

/* The most seconds the refusal of a large source may take. */
#define ALIAS_SECONDS	5.0

/* The texts of the refusals the checks expect. */
#define SAME_VARIABLE	"two arguments point at the same variable, and the function writes to it"
#define BY_NAME		"the function also uses this variable by its name"
#define TOO_MANY_PAIRS	"the function uses too many pairs of a texture and a sampler"
#define TOO_LARGE	"the module is too large to check"

/* How many lets the chain has: about the most a source of 1 MiB holds. */
#define LET_CHAIN	87000U

/* The most bytes of the sources built here. */
#define ALIAS_SOURCE_SIZE	(4U * 1024U * 1024U)

/* The three ways a callee may reach one memory by two names. */
#define ALIAS_CASES	3U

/* What a callee does through its pointer, and whether each way of reaching the memory twice is refused. */
struct alias_use {
	const char *label;
	const char *body;	/* a statement of the callee, using p */
	int atomic;		/* whether p points at an atomic */
	int refused[ALIAS_CASES];	/* the pointer twice; the variable read by name; the variable written by name */
};

/* An address space of the variable a pointer points at. */
struct alias_space {
	const char *name;
	const char *declaration;	/* the module's variable v, or "" for a variable of the caller */
	const char *pointer;		/* what follows "ptr<" in the parameter's type */
	const char *close;		/* what follows the store type */
	int function;			/* whether v is a variable of the caller */
	int atomics;			/* whether an atomic may be there */
};

/* What an expression of a source is expected to have as its root: the variable's name, "" for none. */
struct expected_root {
	const char *text;
	const char *root;
	int whole;
};

/* One write expected: the text of the node and the name of the root. */
struct expected_write {
	const char *text;
	const char *root;
};

/* The pairs expected of a function: the names of the textures and samplers. */
struct expected_pairs {
	const char *function;
	const char *texture[4];
	const char *sampler[4];
	uint32_t count;
};

/* A callee writes, reads, or both; the atomic functions read, write or do both. */
static const struct alias_use uses[] = {
	{ "nothing", "", 0, { 0, 0, 0 } },
	{ "read", "_ = *p;", 0, { 0, 0, 1 } },
	{ "write", "*p = 1;", 0, { 1, 1, 1 } },
	{ "compound", "*p += 1;", 0, { 1, 1, 1 } },
	{ "atomicLoad", "_ = atomicLoad(p);", 1, { 0, 0, 1 } },
	{ "atomicStore", "atomicStore(p, 1u);", 1, { 1, 1, 1 } },
	{ "atomicAdd", "_ = atomicAdd(p, 1u);", 1, { 1, 1, 1 } }
};

/* The spaces a pointer parameter may be of here. */
static const struct alias_space spaces[] = {
	{ "function", "", "function", ">", 1, 0 },
	{ "private", "var<private> v: ", "private", ">", 0, 0 },
	{ "workgroup", "var<workgroup> v: ", "workgroup", ">", 0, 1 },
	{ "storage", "@group(0) @binding(0) var<storage, read_write> v: ", "storage", ", read_write>", 0, 1 }
};

/* The read-modify-write atomic functions, each of which writes. */
static const char *const updates[] = {
	"_ = atomicAdd(p, 1u);",
	"_ = atomicSub(p, 1u);",
	"_ = atomicMax(p, 1u);",
	"_ = atomicMin(p, 1u);",
	"_ = atomicAnd(p, 1u);",
	"_ = atomicOr(p, 1u);",
	"_ = atomicXor(p, 1u);",
	"_ = atomicExchange(p, 1u);",
	"_ = atomicCompareExchangeWeak(p, 0u, 1u);"
};

/* The count of the atomic functions that both read and write. */
#define UPDATE_COUNT	9U

static void alias_source(char *bytes, size_t size, const struct alias_space *space, const struct alias_use *use, uint32_t which, int below);
static void check_alias_table(void);
static void check_updates(void);
static void check_examples(void);
static uint32_t node_of_text(const struct wgsl_module *module, uint32_t from, const char *text);
static const char *name_of(const struct wgsl_module *module, uint32_t node);
static uint32_t declaration_named(const struct wgsl_module *module, uint32_t kind, const char *name);
static void check_roots(void);
static void check_writes(void);
static void check_one_function(const struct wgsl_validated *validated, const struct expected_pairs *expected);
static void check_pairs(void);
static void add(char *bytes, size_t *length, const char *text);
static size_t pairs_source(char *bytes, uint32_t textures, uint32_t samplers, uint32_t count);
static void chain_name(char *name, uint32_t index);
static void check_pair_limit(void);
static void check_refused_pairs(const char *bytes, size_t length);
static void check_large(void);
static void check_allocations(void);

/* Every case of the memory and the handles. */
void
validate_alias_cases(void)
{
	check_alias_table();
	check_updates();
	check_examples();
	check_roots();
	check_writes();
	check_pairs();
	check_pair_limit();
	check_large();
	check_allocations();
}

/*
 * A source whose callee reaches memory through p and, by the case, through a
 * second pointer or by the variable's name; below puts each use one function
 * deeper.
 */
static void
alias_source(
	char *bytes,
	size_t size,
	const struct alias_space *space,
	const struct alias_use *use,
	uint32_t which,
	int below)
{
	const char *store;
	const char *by_name;
	const char *parameters;
	const char *caller_var;
	const char *arguments;
	char type[96];
	char declaration[128];

	/* The type the pointer points at, and what the pointer is written as. */
	store = "i32";
	if (use->atomic != 0)
		store = "atomic<u32>";
	snprintf(type, sizeof(type), "ptr<%s, %s%s", space->pointer, store, space->close);
	declaration[0] = '\0';
	caller_var = "";
	if (space->function != 0)
		caller_var = "var v: i32; ";
	else
		snprintf(declaration, sizeof(declaration), "%s%s; ", space->declaration, store);

	/* The second case reads v by its name, the third writes it; the first passes it twice. */
	by_name = "";
	parameters = "p: ";
	arguments = "";
	if (which == 0U) {
		arguments = "&v, ";
	} else if (which == 1U) {
		by_name = use->atomic != 0 ? "_ = atomicLoad(&v);" : "_ = v;";
	} else {
		by_name = use->atomic != 0 ? "atomicStore(&v, 2u);" : "v = 2;";
	}

	/* The callee f, and when below, the function g that does the use and h that does the other one. */
	if (below == 0) {
		if (which == 0U)
			snprintf(bytes, size, "%sfn f(%s%s, q: %s) { %s } fn c() { %sf(%s", declaration, parameters, type, type,
				 use->body, caller_var, arguments);
		else
			snprintf(bytes, size, "%sfn f(%s%s) { %s %s } fn c() { %sf(%s", declaration, parameters, type, use->body,
				 by_name, caller_var, arguments);
	} else {
		if (which == 0U)
			snprintf(bytes, size, "%sfn g(p: %s) { %s } fn f(p: %s, q: %s) { g(p); } fn c() { %sf(%s", declaration, type,
				 use->body, type, type, caller_var, arguments);
		else
			snprintf(bytes, size, "%sfn g(p: %s) { %s } fn h() { %s } fn f(p: %s) { g(p); h(); } fn c() { %sf(%s",
				 declaration, type, use->body, by_name, type, caller_var, arguments);
	}
}

/* Every space, every use, directly and one function deeper, each of the three ways. */
static void
check_alias_table(void)
{
	static char before[VALIDATE_SOURCE_SIZE];
	static char whole[VALIDATE_SOURCE_SIZE];
	char label[96];
	const struct alias_space *space;
	const struct alias_use *use;
	const char *at;
	const char *after;
	size_t space_index;
	size_t use_index;
	uint32_t which;
	int below;
	int refused;

	for (space_index = 0; space_index < sizeof(spaces) / sizeof(spaces[0]); space_index++) {
		space = &spaces[space_index];
		for (use_index = 0; use_index < sizeof(uses) / sizeof(uses[0]); use_index++) {
			use = &uses[use_index];

			/* Atomics are only in the workgroup and storage spaces. */
			if (use->atomic != 0 && space->atomics == 0)
				continue;
			for (which = 0; which < ALIAS_CASES; which++) {
				/* A variable of a function has no name outside it. */
				if (space->function != 0 && which != 0U)
					continue;
				for (below = 0; below < 2; below++) {
					refused = use->refused[which];
					alias_source(before, sizeof(before), space, use, which, below);
					snprintf(label, sizeof(label), "%s %s way %u below %d", space->name, use->label, which, below);
					at = "&v";
					after = "); }";
					if (refused != 0) {
						validate_bad(label, before, at, after, which == 0U ? SAME_VARIABLE : BY_NAME);
						continue;
					}
					snprintf(whole, sizeof(whole), "%s%s%s", before, at, after);
					validate_good(label, whole);
				}
			}
		}
	}
}

/* Each of the nine read-modify-write atomic functions writes, so a variable read by name too is refused. */
static void
check_updates(void)
{
	static char before[VALIDATE_SOURCE_SIZE];
	size_t index;

	for (index = 0; index < UPDATE_COUNT; index++) {
		snprintf(before, sizeof(before),
			 "var<workgroup> v: atomic<u32>; fn f(p: ptr<workgroup, atomic<u32>>) { %s _ = atomicLoad(&v); } fn c() { f(",
			 updates[index]);
		validate_bad(updates[index], before, "&v", "); }", BY_NAME);
	}
}

/* The examples of the language's alias analysis, and the cases around them. */
static void
check_examples(void)
{
	static const char helpers[] =
		"var<private> x: i32 = 0;\n"
		"fn f1(p1: ptr<function, i32>, p2: ptr<function, i32>) { *p1 = *p2; }\n"
		"fn f2(p1: ptr<function, i32>, p2: ptr<function, i32>) { f1(p1, p2); }\n"
		"fn f4(p1: ptr<function, i32>, p2: ptr<function, i32>) -> i32 { return *p1 + *p2; }\n"
		"fn f6(p: ptr<private, i32>) { x = *p; }\n"
		"fn f7(p: ptr<private, i32>) -> i32 { return x + *p; }\n";
	static char before[VALIDATE_SOURCE_SIZE];
	static char whole[VALIDATE_SOURCE_SIZE];

	/* f3 passes one variable twice to a function that writes through one of them, two calls deep. */
	snprintf(before, sizeof(before), "%sfn f3() { var a: i32 = 0; f2(&a, ", helpers);
	validate_bad("example f3", before, "&a", "); }", SAME_VARIABLE);

	/* f5 only reads, and f7 only reads x by both names. */
	snprintf(whole, sizeof(whole), "%sfn f5() { var a: i32 = 0; let b = f4(&a, &a); } fn f8() { let b = f7(&x); }", helpers);
	validate_good("examples f5 and f8 with f7", whole);

	/* f8 writes x by name in f6 and reads it through the pointer. */
	snprintf(before, sizeof(before), "%sfn f8() { f6(", helpers);
	validate_bad("example f8", before, "&x", "); }", BY_NAME);

	/* Components taken through a pointer load what it points at. */
	validate_bad("p.xy reads",
		     "var<private> v: vec3f; fn f(p: ptr<private, vec3f>) -> vec2f { v = vec3f(); return p.xy; } fn c() { _ = f(",
		     "&v", "); }", BY_NAME);
	validate_bad("components of *p read",
		     "var<private> v: vec3f; fn f(p: ptr<private, vec3f>) -> vec2f { v = vec3f(); return (*p).xy; } fn c() { _ = f(",
		     "&v", "); }", BY_NAME);
	validate_good("p.xy only reads",
		      "var<private> v: vec3f; fn f(p: ptr<private, vec3f>) -> vec2f { return p.xy + v.xy; } fn c() { _ = f(&v); }");

	/* The address of a variable is no read, and discarding its value is one. */
	validate_good("an address is no use",
		      "var<private> x: i32; fn f(p: ptr<private, i32>) { *p = 1; _ = &x; let q = &x; } fn c() { f(&x); }");
	validate_bad("a discarded value is a read",
		     "var<private> x: i32; fn f(p: ptr<private, i32>) { *p = 1; _ = x; } fn c() { f(", "&x", "); }", BY_NAME);

	/* The elements and members of one variable are one variable. */
	validate_bad("two elements",
		     "fn f(p: ptr<function, i32>, q: ptr<function, i32>) { *p = 1; } fn c() { var a: array<i32, 4>; f(&a[0], ",
		     "&a[1]", "); }", SAME_VARIABLE);
	validate_bad("two members",
		     "struct S { a: i32, b: i32 } fn f(p: ptr<function, i32>, q: ptr<function, i32>) { *q = 1; } fn c() { var s: S; f(&s.a, ",
		     "&s.b", "); }", SAME_VARIABLE);
	validate_bad("through a let",
		     "fn f(p: ptr<function, i32>, q: ptr<function, i32>) { *p = 1; } fn c() { var a: i32; let l = &a; f(&a, ",
		     "l", "); }", SAME_VARIABLE);
	validate_bad("through a parameter",
		     "fn f(p: ptr<function, i32>, q: ptr<function, i32>) { *p = 1; } fn g(r: ptr<function, i32>) { f(r, ",
		     "r", "); }", SAME_VARIABLE);
	validate_good("two variables",
		      "fn f(p: ptr<function, i32>, q: ptr<function, i32>) { *p = 1; } fn c() { var a: i32; var b: i32; f(&a, &b); }");

	/* A parameter passed on is written by what its callee writes. */
	validate_bad("passed on",
		     "fn w(p: ptr<function, i32>) { *p = 1; } fn g(p: ptr<function, i32>, q: ptr<function, i32>) { w(p); _ = *q; } "
		     "fn c() { var v: i32; g(&v, ",
		     "&v", "); }", SAME_VARIABLE);

	/* A callee that does not use the variable may write it through the pointer. */
	validate_good("a variable the callee does not name",
		      "var<private> x: i32; var<private> y: i32; fn f(p: ptr<private, i32>) { *p = y; } fn c() { x = 1; f(&x); }");

	/* A callee that neither reads nor writes its pointer refuses nothing. */
	validate_good("an unused pointer",
		      "var<private> x: i32; fn f(p: ptr<private, i32>) { x = 1; } fn c() { f(&x); }");
	validate_good("two unused pointers",
		      "fn f(p: ptr<function, i32>, q: ptr<function, i32>) { } fn c() { var a: i32; f(&a, &a); }");

	/* The length of an array reads none of it; loading a workgroup value does. */
	validate_good("arrayLength reads nothing",
		      "@group(0) @binding(0) var<storage, read_write> a: array<i32>; "
		      "fn f(p: ptr<storage, array<i32>, read_write>) -> u32 { a[0] = 1; return arrayLength(p); } fn c() { _ = f(&a); }");
	validate_bad("workgroupUniformLoad reads",
		     "var<workgroup> w: i32; fn f(p: ptr<workgroup, i32>) { w = 1; _ = workgroupUniformLoad(p); } fn c() { f(",
		     "&w", "); }", BY_NAME);

	/* A call that is not evaluated is analyzed all the same. */
	validate_bad("in a right side not evaluated",
		     "var<private> x: i32; fn f(p: ptr<private, i32>) -> bool { *p = 1; return x > 0; } fn c() { _ = false && f(",
		     "&x", "); }", BY_NAME);

	/* The variables of a function reached through several callees are those of the caller. */
	validate_bad("a variable read two calls below",
		     "var<private> x: i32; var<private> y: i32; fn a() { _ = y; _ = x; } fn b() { a(); y = 1; } "
		     "fn f(p: ptr<private, i32>) { b(); *p = 2; } fn c() { f(",
		     "&x", "); }", BY_NAME);
}

/* The number of the first expression at or after a node whose source is a text, or 0. */
static uint32_t
node_of_text(
	const struct wgsl_module *module,
	uint32_t from,
	const char *text)
{
	const struct wgsl_token *first;
	const struct wgsl_token *last;
	uint32_t node;
	size_t length;
	size_t covered;

	length = strlen(text);
	for (node = from; node < module->node_count; node++) {
		if (module->nodes[node].kind < WGSL_NODE_LITERAL && module->nodes[node].kind != WGSL_NODE_ASSIGN &&
		    module->nodes[node].kind != WGSL_NODE_STEP)
			continue;
		first = &module->tokens[module->nodes[node].first];
		last = &module->tokens[module->nodes[node].last];
		covered = last->offset + last->length - first->offset;
		if (covered == length && memcmp(module->source + first->offset, text, length) == 0)
			return node;
	}

	return 0;
}

/* The name of a VAR, LET or PARAMETER node, in a static buffer; "" for none. */
static const char *
name_of(
	const struct wgsl_module *module,
	uint32_t node)
{
	static char name[64];
	const char *text;
	size_t length;

	name[0] = '\0';
	if (node == 0U)
		return name;
	text = wgsl_module_text(module, module->nodes[node].token, &length);
	if (length >= sizeof(name))
		length = sizeof(name) - 1U;
	memcpy(name, text, length);
	name[length] = '\0';

	return name;
}

/* The declaration of a kind with a name, or 0. */
static uint32_t
declaration_named(
	const struct wgsl_module *module,
	uint32_t kind,
	const char *name)
{
	uint32_t node;
	int order;

	for (node = 1U; node < module->node_count; node++) {
		if (module->nodes[node].kind != kind)
			continue;
		order = strcmp(name_of(module, node), name);
		if (order == 0)
			return node;
	}

	return 0;
}

/* The root and the mark of whole memory of expressions, each of every place it is written. */
static void
check_roots(void)
{
	static const char source[] =
		"struct S { m: array<vec4f, 4> }\n"
		"var<private> g: vec3f; var<private> h: i32;\n"
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var s: sampler;\n"
		"fn k(tt: texture_2d<f32>, ss: sampler) { _ = textureSampleLevel(tt, ss, vec2f(), 0.0); }\n"
		"fn f(p: ptr<function, array<S, 4>>, i: i32, r: ptr<function, vec3f>, q: ptr<function, S>) {\n"
		"  var x: S; var y: vec3f;\n"
		"  let a = &x; let b = a; let c = &*b;\n"
		"  _ = (*c).m[1];\n"
		"  _ = &*&x;\n"
		"  _ = (*p)[i].m;\n"
		"  _ = p[i].m;\n"
		"  _ = q.m[i];\n"
		"  _ = x.m;\n"
		"  let d = &x.m; _ = (*d)[0];\n"
		"  _ = *r;\n"
		"  _ = r.xy;\n"
		"  y.x = g.x;\n"
		"  let v = y; _ = v.x;\n"
		"  k(t, s);\n"
		"  h = i;\n"
		"}\n";
	static const struct expected_root expected[] = {
		{ "&x", "x", 1 },
		{ "a", "x", 1 },
		{ "&*b", "x", 1 },
		{ "b", "x", 1 },
		{ "(*c)", "x", 1 },
		{ "(*c).m", "x", 0 },
		{ "(*c).m[1]", "x", 0 },
		{ "&*&x", "x", 1 },
		{ "*&x", "x", 1 },
		{ "(*p)", "p", 1 },
		{ "(*p)[i]", "p", 0 },
		{ "(*p)[i].m", "p", 0 },
		{ "p[i]", "p", 0 },
		{ "p[i].m", "p", 0 },
		{ "q.m", "q", 0 },
		{ "q.m[i]", "q", 0 },
		{ "q", "q", 1 },
		{ "x.m", "x", 0 },
		{ "&x.m", "x", 0 },
		{ "d", "x", 0 },
		{ "(*d)", "x", 0 },
		{ "(*d)[0]", "x", 0 },
		{ "*r", "r", 1 },
		{ "r", "r", 1 },
		{ "r.xy", "", 0 },
		{ "y", "y", 1 },
		{ "y.x", "y", 0 },
		{ "g.x", "g", 0 },
		{ "v", "", 0 },
		{ "v.x", "", 0 },
		{ "i", "", 0 },
		{ "t", "t", 1 },
		{ "s", "s", 1 },
		{ "tt", "tt", 1 },
		{ "ss", "ss", 1 },
		{ "g", "g", 1 }
	};
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const char *root;
	uint32_t node;
	uint32_t found;
	size_t index;
	int status;
	int same;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "roots", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* Every place an expression is written has the root and the mark. */
	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
		found = 0;
		for (node = node_of_text(module, 1U, expected[index].text); node != 0U;
		     node = node_of_text(module, node + 1U, expected[index].text)) {
			if (module->nodes[node].kind == WGSL_NODE_ASSIGN)
				continue;
			found++;
			root = name_of(module, validated->roots[node]);
			same = strcmp(root, expected[index].root);
			check(same == 0, "root", expected[index].text);
			check((int)validated->wholes[node] == expected[index].whole, "whole", expected[index].text);
		}
		check(found != 0U, "roots: written", expected[index].text);
	}

	/* A let of a pointer is as its value. */
	node = declaration_named(module, WGSL_NODE_LET, "c");
	check(node != 0U && validated->roots[node] == declaration_named(module, WGSL_NODE_VAR, "x"), "root of a let", "c");
	check(node != 0U && validated->wholes[node] == 1U, "whole of a let", "c");
	node = declaration_named(module, WGSL_NODE_LET, "d");
	check(node != 0U && validated->wholes[node] == 0U, "part of a let", "d");
	validate_close(module, checked, validated);
}

/* The statements that write the memory of a function, by node, whatever the order the functions are read in. */
static void
check_writes(void)
{
	static const char source[] =
		"var<private> g: i32;\n"
		"fn f(s: ptr<function, i32>) {\n"
		"  var a: i32; var b: i32; var v: vec2i;\n"
		"  a = 1;\n"
		"  a += 2;\n"
		"  a++;\n"
		"  b--;\n"
		"  v.x = 3;\n"
		"  g = 4;\n"
		"  w(&a, &b);\n"
		"  r(&a);\n"
		"  n(&g);\n"
		"  *s = a;\n"
		"  _ = a;\n"
		"}\n"
		"fn w(p: ptr<function, i32>, q: ptr<function, i32>) { *p = 1; *q = *p; }\n"
		"fn r(p2: ptr<function, i32>) { _ = *p2; }\n"
		"fn n(p3: ptr<private, i32>) { *p3 = 2; }\n";
	static const struct expected_write expected[] = {
		{ "a = 1", "a" },
		{ "a += 2", "a" },
		{ "a++", "a" },
		{ "b--", "b" },
		{ "v.x = 3", "v" },
		{ "w(&a, &b)", "a" },
		{ "w(&a, &b)", "b" },
		{ "*s = a", "s" },
		{ "*p = 1", "p" },
		{ "*q = *p", "q" }
	};
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_write *write;
	const struct wgsl_node *node;
	const struct wgsl_token *first;
	const struct wgsl_token *last;
	size_t count;
	size_t index;
	size_t length;
	uint32_t before;
	int status;
	int same;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "writes", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	count = sizeof(expected) / sizeof(expected[0]);
	check(validated->writes.count == count, "writes", "how many");
	before = 0;
	for (index = 0; index < count && index < validated->writes.count; index++) {
		write = wb_vector_at(&validated->writes, index);
		check(write->node >= before, "writes", "by node");
		before = write->node;
		node = &module->nodes[write->node];
		check(node->kind == WGSL_NODE_ASSIGN || node->kind == WGSL_NODE_STEP || node->kind == WGSL_NODE_CALL,
		      "writes: a statement or a call", expected[index].text);
		first = &module->tokens[node->first];
		last = &module->tokens[node->last];
		length = last->offset + last->length - first->offset;
		same = 0;
		if (length == strlen(expected[index].text) && memcmp(module->source + first->offset, expected[index].text, length) == 0)
			same = 1;
		check(same == 1, "writes: where", expected[index].text);
		check(strcmp(name_of(module, write->root), expected[index].root) == 0, "writes: root", expected[index].root);
	}
	validate_close(module, checked, validated);
}

/* The run of pairs of one function, in the order of the textures' and then the samplers' declarations. */
static void
check_one_function(
	const struct wgsl_validated *validated,
	const struct expected_pairs *expected)
{
	const struct wgsl_module *module;
	const struct wgsl_run *run;
	const struct wgsl_pair *pair;
	uint32_t function;
	uint32_t index;

	module = validated->checked->module;
	function = declaration_named(module, WGSL_NODE_FUNCTION, expected->function);
	check(function != 0U, "pairs: the function", expected->function);
	if (function == 0U)
		return;
	run = &validated->pair_runs[validated->positions[function] - 1U];
	check(run->count == expected->count, "pairs: how many", expected->function);
	for (index = 0; index < run->count && index < expected->count; index++) {
		pair = wb_vector_at(&validated->pairs, run->first + index);
		check(strcmp(name_of(module, pair->texture), expected->texture[index]) == 0, "pairs: texture", expected->function);
		check(strcmp(name_of(module, pair->sampler), expected->sampler[index]) == 0, "pairs: sampler", expected->function);
	}
}

/* The pairs of functions and of entry points, through parameters and levels of calls. */
static void
check_pairs(void)
{
	static const char source[] =
		"@group(0) @binding(0) var t: texture_2d<f32>;\n"
		"@group(0) @binding(1) var u: texture_2d<f32>;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@group(0) @binding(3) var z: sampler;\n"
		"@group(0) @binding(4) var td: texture_depth_2d;\n"
		"@group(0) @binding(5) var sc: sampler_comparison;\n"
		"fn direct() { _ = textureSampleLevel(t, s, vec2f(), 0.0); }\n"
		"fn both(a: texture_2d<f32>, b: sampler) { _ = textureSampleLevel(a, b, vec2f(), 0.0); }\n"
		"fn half(c: sampler) { both(t, c); }\n"
		"fn two() { half(z); half(s); both(u, s); }\n"
		"fn again() { both(t, s); both(t, s); direct(); }\n"
		"fn gathered() { _ = textureGather(0, u, z, vec2f()); _ = textureSampleCompareLevel(td, sc, vec2f(), 0.5); }\n"
		"fn none() { _ = textureLoad(t, vec2i(), 0); _ = textureDimensions(u); }\n"
		"@fragment fn e1() { two(); }\n"
		"@fragment fn e2() { again(); gathered(); }\n"
		"@fragment fn e3() { none(); }\n";
	static const struct expected_pairs functions[] = {
		{ "direct", { "t" }, { "s" }, 1U },
		{ "both", { "a" }, { "b" }, 1U },
		{ "half", { "t" }, { "c" }, 1U },
		{ "two", { "t", "t", "u" }, { "s", "z", "s" }, 3U },
		{ "again", { "t" }, { "s" }, 1U },
		{ "gathered", { "u", "td" }, { "z", "sc" }, 2U },
		{ "none", { NULL }, { NULL }, 0U },
		{ "e1", { "t", "t", "u" }, { "s", "z", "s" }, 3U },
		{ "e2", { "t", "u", "td" }, { "s", "z", "sc" }, 3U },
		{ "e3", { NULL }, { NULL }, 0U }
	};
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct wgsl_pair *pairs;
	uint32_t count;
	size_t index;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "pairs", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	for (index = 0; index < sizeof(functions) / sizeof(functions[0]); index++)
		check_one_function(validated, &functions[index]);

	/* The entry points give the same through the public way. */
	check(validated->entries.count == 3U, "pairs", "three entry points");
	if (validated->entries.count == 3U) {
		entry = wb_vector_at(&validated->entries, 0U);
		pairs = wgsl_entry_pairs(validated, entry, &count);
		check(count == 3U && pairs != NULL, "entry pairs", "e1");
		if (count == 3U && pairs != NULL) {
			check(strcmp(name_of(module, pairs[2].texture), "u") == 0, "entry pairs", "e1 texture");
			check(strcmp(name_of(module, pairs[2].sampler), "s") == 0, "entry pairs", "e1 sampler");
		}
		entry = wb_vector_at(&validated->entries, 2U);
		pairs = wgsl_entry_pairs(validated, entry, &count);
		check(count == 0U && pairs == NULL, "entry pairs", "e3");
	}
	validate_close(module, checked, validated);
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
	if (*length + added >= ALIAS_SOURCE_SIZE)
		return;
	memcpy(bytes + *length, text, added);
	*length += added;
}

/*
 * A module whose function f uses count pairs of the textures and samplers it
 * declares, through a helper that takes one of each.
 */
static size_t
pairs_source(
	char *bytes,
	uint32_t textures,
	uint32_t samplers,
	uint32_t count)
{
	char piece[128];
	size_t length;
	uint32_t index;

	length = 0;
	for (index = 0; index < textures; index++) {
		snprintf(piece, sizeof(piece), "@group(0)@binding(%u)var t%u:texture_2d<f32>;", index, index);
		add(bytes, &length, piece);
	}
	for (index = 0; index < samplers; index++) {
		snprintf(piece, sizeof(piece), "@group(1)@binding(%u)var s%u:sampler;", index, index);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "fn u(a:texture_2d<f32>,b:sampler){_=textureSampleLevel(a,b,vec2f(),0.0);}fn f(){");
	for (index = 0; index < count; index++) {
		snprintf(piece, sizeof(piece), "u(t%u,s%u);", index % textures, index / textures);
		add(bytes, &length, piece);
	}
	add(bytes, &length, "}");
	bytes[length] = '\0';

	return length;
}

/* 4,096 pairs are the most a function may use; the next one refuses it at its name. */
static void
check_pair_limit(void)
{
	static char bytes[ALIAS_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	const struct wgsl_run *run;
	const char *name;
	size_t length;
	uint32_t function;
	int status;

	/* 64 textures and 64 samplers make 4,096 pairs. */
	length = pairs_source(bytes, 64U, 64U, 4096U);
	status = validate_open(bytes, &module, &checked, &validated);
	check(status == 0, "4096 pairs", "accepted");
	if (status == 0) {
		function = declaration_named(module, WGSL_NODE_FUNCTION, "f");
		run = &validated->pair_runs[validated->positions[function] - 1U];
		check(run->count == 4096U, "4096 pairs", "listed");
	}
	validate_close(module, checked, validated);

	/* One more pair, of 17 textures and 241 samplers. */
	length = pairs_source(bytes, 17U, 241U, 4097U);
	module = NULL;
	checked = NULL;
	validated = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read(bytes, length, &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	check(status == 0, "4097 pairs", "read and checked");
	if (status == 0) {
		status = wgsl_module_validate(checked, &validated, &error);
		check(status == EINVAL, "4097 pairs", "refused");
		name = strstr(bytes, "fn f()");
		check(name != NULL && error.offset == (uint32_t)(name + 3 - bytes) && error.length == 1U, "4097 pairs", "at the name of f");
		check(strcmp(error.text, TOO_MANY_PAIRS) == 0, "4097 pairs", error.text);
		if (status == 0)
			wgsl_validated_free(validated);
	}
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* A source of too many pairs is refused with that text within the time a large source may take. */
static void
check_refused_pairs(
	const char *bytes,
	size_t length)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	clock_t before;
	double seconds;
	int status;

	module = NULL;
	checked = NULL;
	validated = NULL;
	memset(&error, 0, sizeof(error));
	before = clock();
	status = wgsl_module_read(bytes, length, &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	check(status == 0, "10000 pairs", "read and checked");
	if (status == 0) {
		status = wgsl_module_validate(checked, &validated, &error);
		check(status == EINVAL, "10000 pairs", "refused");
		check(strcmp(error.text, TOO_MANY_PAIRS) == 0, "10000 pairs", error.text);
	}
	seconds = (double)(clock() - before) / (double)CLOCKS_PER_SEC;
	check(seconds < ALIAS_SECONDS, "10000 pairs", "takes too long");
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* A name of three characters for each let of the chain: a capital and two of the sixty-two letters and digits. */
static void
chain_name(
	char *name,
	uint32_t index)
{
	static const char marks[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

	name[0] = (char)('A' + index / (62U * 62U));
	name[1] = marks[index / 62U % 62U];
	name[2] = marks[index % 62U];
	name[3] = '\0';
}

/* A long chain of lets, lists of the module's variables passed up, and many pairs. */
static void
check_large(void)
{
	static char bytes[ALIAS_SOURCE_SIZE];
	char piece[64];
	char name[4];
	char before[4];
	size_t length;
	uint32_t index;
	uint32_t count;

	/* As many lets as a source of 1 MiB holds, each another name of the one before. */
	length = 0;
	chain_name(before, 0U);
	snprintf(piece, sizeof(piece), "fn f(){var v:i32;let %s=&v;", before);
	add(bytes, &length, piece);
	for (index = 1U; index < LET_CHAIN; index++) {
		chain_name(name, index);
		snprintf(piece, sizeof(piece), "let %s=%s;", name, before);
		add(bytes, &length, piece);
		memcpy(before, name, sizeof(before));
	}
	snprintf(piece, sizeof(piece), "*%s=1;}", before);
	add(bytes, &length, piece);
	validate_large("let chain", bytes, length);

	/* Functions that each use one more variable and call the one before: each list holds those below. */
	for (count = 2000U; count <= 3000U; count += 1000U) {
		length = 0;
		for (index = 0; index < count; index++) {
			snprintf(piece, sizeof(piece), "var<private>v%u:i32;", index);
			add(bytes, &length, piece);
		}
		add(bytes, &length, "fn f0(){v0=1;}");
		for (index = 1U; index < count; index++) {
			snprintf(piece, sizeof(piece), "fn f%u(){v%u=1;f%u();}", index, index, index - 1U);
			add(bytes, &length, piece);
		}
		validate_large("lists passed up", bytes, length);
	}

	/* 100 textures and 100 samplers make 10,000 pairs, which one function may not use. */
	length = pairs_source(bytes, 100U, 100U, 10000U);
	check_refused_pairs(bytes, length);

	/* A function of 4,096 pairs called 2,000 times. */
	length = pairs_source(bytes, 64U, 64U, 4096U);
	add(bytes, &length, "fn g(){");
	for (index = 0; index < 2000U; index++)
		add(bytes, &length, "f();");
	add(bytes, &length, "}");
	validate_large("pairs passed up", bytes, length);
}

/* Each allocation of the memory and handle steps failed once. */
static void
check_allocations(void)
{
	validate_allocations("memory and handles",
			     "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler; var<private> g: i32; "
			     "fn w(p: ptr<function, i32>, a: texture_2d<f32>, b: sampler) { *p = g; _ = textureSampleLevel(a, b, vec2f(), 0.0); } "
			     "@fragment fn e() { var x: i32; w(&x, t, s); x++; g = x; }");
}
