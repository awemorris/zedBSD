/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of how statements can end (the behaviour analysis of WGSL, 9.7),
 * where break, continue and return may stand, the declarations a continue may
 * not pass over, the one default of a switch and the list of entry points.
 *
 * The examples are those of the language's text; every set of ways and every
 * place is worked out by hand from its rules.
 */

#include "browser-wgsl-validate-host-test.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The ways a statement can end, short for the tables. */
#define N	WGSL_FLOW_NEXT
#define B	WGSL_FLOW_BREAK
#define C	WGSL_FLOW_CONTINUE
#define R	WGSL_FLOW_RETURN

/* The texts of the refusals the checks expect. */
#define NO_VALUE	"a way through this function returns no value"
#define NEVER_ENDS	"this loop never ends"
#define BREAK_OUTSIDE	"a break must be in a loop or a switch"
#define BREAK_LEAVES	"a break cannot leave a continuing block"
#define CONTINUE_OUTSIDE	"a continue must be in a loop"
#define CONTINUE_LEAVES	"a continue cannot leave a continuing block"
#define RETURN_CONTINUING	"a return cannot be in a continuing block"
#define PASSES		"a continue passes over a declaration the continuing block uses"
#define DEFAULTS	"a switch must have one default"

/* The variables the cases of the errors use. */
#define VARIABLES	"var<private> a: bool; var<private> i: i32; "

/* The number of bodies of the combinations, and a set that stands for a loop that never ends. */
#define BODIES		5U
#define NEVER		0U

/* One statement of an example and the ways it is to end. */
struct wanted {
	const char *snippet;	/* where the statement begins in the source */
	uint32_t kind;		/* enum wgsl_node_kind */
	uint32_t set;
};

/*
 * A statement around a body: the body is written after head, and again after
 * middle when that is given, then tail; sets says how the statement ends for
 * each body, NEVER for a loop that never ends.
 */
struct combination {
	const char *head;
	const char *middle;
	const char *tail;
	uint32_t kind;
	uint32_t sets[BODIES];
};

/* The bodies: one of each set {Next}, {Break}, {Continue}, {Return} and {Next, Return}. */
static const char *const bodies[BODIES] = { "x = 1;", "break;", "continue;", "return;", "if c { return; }" };

/*
 * Each construct over each body, and each loop with no continuing block, one
 * that goes on and one with a break if.
 */
static const struct combination combinations[] = {
	{ "if c { ", NULL, " }", WGSL_NODE_IF, { N, B | N, C | N, R | N, N | R } },
	{ "if c { ", " } else { ", " }", WGSL_NODE_IF, { N, B, C, R, N | R } },
	{ "switch x { default: { ", NULL, " } }", WGSL_NODE_SWITCH, { N, N, C, R, N | R } },
	{ "loop { ", NULL, " }", WGSL_NODE_LOOP, { NEVER, N, NEVER, R, R } },
	{ "loop { ", NULL, " continuing { y = 1; } }", WGSL_NODE_LOOP, { NEVER, N, NEVER, R, R } },
	{ "loop { ", NULL, " continuing { break if c; } }", WGSL_NODE_LOOP, { N, N, N, R, N | R } },
	{ "for (var k = 0; k < 4; k++) { ", NULL, " }", WGSL_NODE_FOR, { N, N, N, N | R, N | R } },
	{ "for (;;) { ", NULL, " }", WGSL_NODE_FOR, { NEVER, N, NEVER, R, R } },
	{ "while c { ", NULL, " }", WGSL_NODE_WHILE, { N, N, N, N | R, N | R } }
};

static uint32_t find_node(const struct wgsl_module *module, const char *source, const char *snippet, uint32_t kind);
static uint32_t first_function(const struct wgsl_module *module);
static void flows_are(const char *label, const char *source, const struct wanted *wanted, size_t count, uint32_t body);
static void check_examples(void);
static void check_refusals(void);
static void check_hints(void);
static void check_passing(void);
static void check_combinations(void);
static void check_combination(const struct combination *row, uint32_t body);
static void check_entries(void);
static void check_large(void);
static void add(char *bytes, size_t *length, const char *text);
static void check_allocation_shaders(void);

/* Every case of the flow. */
void
validate_flow_cases(void)
{
	check_examples();
	check_refusals();
	check_hints();
	check_passing();
	check_combinations();
	check_entries();
	check_large();
	check_allocation_shaders();
}

/* The node of a kind whose first token is where the snippet first is, or 0. */
static uint32_t
find_node(
	const struct wgsl_module *module,
	const char *source,
	const char *snippet,
	uint32_t kind)
{
	const char *found;
	size_t offset;
	uint32_t node;

	found = strstr(source, snippet);
	if (found == NULL)
		return 0;
	offset = (size_t)(found - source);

	/* The nodes of one kind that begin at one place are one. */
	for (node = 1U; node < module->node_count; node++) {
		if (module->nodes[node].kind != kind)
			continue;
		if (module->tokens[module->nodes[node].first].offset == offset)
			return node;
	}

	/* No statement of the kind begins there. */
	return 0;
}

/* The first function of the module. */
static uint32_t
first_function(
	const struct wgsl_module *module)
{
	uint32_t node;

	for (node = module->nodes[module->root].b; node != 0U; node = module->nodes[node].next) {
		if (module->nodes[node].kind == WGSL_NODE_FUNCTION)
			return node;
	}

	/* There is none. */
	return 0;
}

/* Checks that a source is accepted, that each statement ends as wanted and so does the body of its function. */
static void
flows_are(
	const char *label,
	const char *source,
	const struct wanted *wanted,
	size_t count,
	uint32_t body)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	uint32_t node;
	uint32_t function;
	size_t index;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* Each statement named. */
	for (index = 0; index < count; index++) {
		node = find_node(module, source, wanted[index].snippet, wanted[index].kind);
		check(node != 0U, label, wanted[index].snippet);
		if (node == 0U)
			continue;
		check(validated->flows[node] == wanted[index].set, label, wanted[index].snippet);
		if (validated->flows[node] != wanted[index].set)
			printf("  wanted %u got %u\n", wanted[index].set, validated->flows[node]);
	}

	/* The body and the function end alike. */
	function = first_function(module);
	check(validated->flows[function] == body, label, "the function's ways");
	check(validated->flows[module->nodes[function].c] == body, label, "the body's ways");
	validate_close(module, checked, validated);
}

/* 9.7.3: every example of the language's text. */
static void
check_examples(void)
{
	static const struct wanted simple[] = {
		{ "var a", WGSL_NODE_VAR, N }, { "return 0", WGSL_NODE_RETURN, R },
		{ "a = 1", WGSL_NODE_ASSIGN, N }, { "return 2", WGSL_NODE_RETURN, R }
	};
	static const struct wanted nested[] = {
		{ "{ a = 2", WGSL_NODE_BLOCK, R }, { "a = 1", WGSL_NODE_ASSIGN, N }, { "return 2", WGSL_NODE_RETURN, R }
	};
	static const struct wanted empty_else[] = {
		{ "break", WGSL_NODE_BREAK, B }, { "if a", WGSL_NODE_IF, B | N },
		{ "a = a + 1", WGSL_NODE_ASSIGN, N }, { "loop", WGSL_NODE_LOOP, N }
	};
	static const struct wanted both_sides[] = {
		{ "break", WGSL_NODE_BREAK, B }, { "continue", WGSL_NODE_CONTINUE, C }, { "if a", WGSL_NODE_IF, B | C },
		{ "a = a + 1", WGSL_NODE_ASSIGN, N }, { "{ if", WGSL_NODE_BLOCK, B | C }, { "loop", WGSL_NODE_LOOP, N }
	};
	static const struct wanted chain[] = {
		{ "if a == 5", WGSL_NODE_IF, B | C | R }, { "if a == 5", WGSL_NODE_BRANCH, B | C | R },
		{ "else if", WGSL_NODE_BRANCH, C | R }, { "else {", WGSL_NODE_BRANCH, R }, { "loop", WGSL_NODE_LOOP, N | R }
	};
	static const struct wanted switched[] = {
		{ "break", WGSL_NODE_BREAK, B }, { "default", WGSL_NODE_CASE, B }, { "switch a", WGSL_NODE_SWITCH, N },
		{ "a = 5", WGSL_NODE_ASSIGN, N }
	};
	static const struct wanted conditional[] = {
		{ "if a == 5", WGSL_NODE_IF, B | N }, { "if a % 2", WGSL_NODE_IF, C | N }, { "a = a * 2", WGSL_NODE_ASSIGN, N },
		{ "{ if a == 5", WGSL_NODE_BLOCK, B | C | N }, { "{ a = a + 1", WGSL_NODE_BLOCK, N }, { "loop", WGSL_NODE_LOOP, N }
	};
	static const struct wanted redundant[] = {
		{ "{ if a == 5", WGSL_NODE_BLOCK, B | C }, { "{ a = a + 1", WGSL_NODE_BLOCK, N }, { "loop", WGSL_NODE_LOOP, N }
	};
	static const struct wanted at_end[] = {
		{ "{ continue", WGSL_NODE_BLOCK, C }, { "for", WGSL_NODE_FOR, N }
	};

	/* The examples that are accepted. */
	flows_are("dead code", "fn simple() -> i32 { var a: i32; return 0; a = 1; return 2; }", simple, 4U, R);
	flows_are("compound", "fn nested() -> i32 { var a: i32; { a = 2; return 1; } a = 1; return 2; }", nested, 3U, R);
	flows_are("empty else", "fn if_example() { var a: i32 = 0; loop { if a == 5 { break; } a = a + 1; } }", empty_else, 4U, N);
	flows_are("if else",
		  "fn if_example() { var a: i32 = 0; loop { if a == 5 { break; } else { continue; } a = a + 1; } }",
		  both_sides, 6U, N);
	flows_are("else if",
		  "fn if_example() { var a: i32 = 0; loop { if a == 5 { break; } else if a == 42 { continue; } else { return; } } }",
		  chain, 5U, N | R);
	flows_are("switch", "fn switch_example() { var a: i32 = 0; switch a { default: { break; } } a = 5; }", switched, 4U, N);
	flows_are("conditional continue",
		  "fn conditional_continue() { var a: i32; loop { if a == 5 { break; } if a % 2 == 1 { continue; }"
		  " a = a * 2; continuing { a = a + 1; } } }",
		  conditional, 6U, N);
	flows_are("redundant continue",
		  "fn redundant_continue_with_continuing() { var a: i32; loop { if a == 5 { break; } continue;"
		  " continuing { a = a + 1; } } }",
		  redundant, 3U, N);
	flows_are("continue at the end", "fn continue_end_of_loop_body() { for (var i: i32 = 0; i < 5; i++ ) { continue; } }",
		  at_end, 2U, N);

	/* The examples that are refused. */
	validate_bad("infinite loop", "fn invalid_infinite_loop() { ", "loop { }", " }", NEVER_ENDS);
	validate_bad("discard", "fn invalid_infinite_loop() { ", "loop { discard; }", " }", NEVER_ENDS);
	validate_bad("missing return", "fn ", "missing_return", " () -> i32 { var a: i32 = 0; if a == 42 { return a; } }", NO_VALUE);
	validate_bad("continue out of loop", "fn continue_out_of_loop () { var a: i32 = 0; if a > 0 { ", "continue", "; } }",
		     CONTINUE_OUTSIDE);
	validate_bad("break out of loop", "fn break_out_of_loop () { var a: i32 = 0; if a > 0 { ", "break", "; } }",
		     BREAK_OUTSIDE);

	/* 9.4.6 to 9.4.8: the examples of the statements that leave a loop. */
	validate_bad("break from continuing",
		     "fn f() { var a: i32 = 2; var i: i32 = 0; loop { let step: i32 = 1; if i % 2 == 0 { continue; } a = a * 2;"
		     " continuing { i = i + step; if i >= 4 { ",
		     "break", "; } } } }", BREAK_LEAVES);
	validate_good("break if",
		      "fn f() { var a: i32 = 2; var i: i32 = 0; loop { let step: i32 = 1; if i % 2 == 0 { continue; } a = a * 2;"
		      " continuing { i = i + step; break if i >= 4; } } }");
	validate_bad("continue passes",
		     "fn f() { var i: i32 = 0; loop { if i >= 4 { break; } if i % 2 == 0 { ",
		     "continue", "; } let step: i32 = 2; continuing { i = i + step; } } }", PASSES);
}

/* The table of errors, at the place each is told. */
static void
check_refusals(void)
{
	validate_bad("no value", "fn ", "f", "() -> i32 { }", NO_VALUE);
	validate_bad("no value on a way", "fn ", "f", "(a: bool) -> i32 { if a { return 1; } }", NO_VALUE);
	validate_bad("loop", "fn f() { ", "loop { }", " }", NEVER_ENDS);
	validate_bad("for", "fn f() { ", "for (;;) { continue; }", " }", NEVER_ENDS);
	validate_bad("loop of continue", "fn f() { ", "loop { continue; }", " }", NEVER_ENDS);
	validate_bad("break", "fn f() { ", "break", "; }", BREAK_OUTSIDE);
	validate_bad("break in continuing", VARIABLES "fn f() { loop { if a { break; } continuing { if a { ", "break", "; } } } }",
		     BREAK_LEAVES);
	validate_bad("continue in switch", "fn f() { switch 1 { default: { ", "continue", "; } } }", CONTINUE_OUTSIDE);
	validate_bad("continue in continuing", "fn f() { loop { break; continuing { ", "continue", "; } } }", CONTINUE_LEAVES);
	validate_bad("return in continuing", "fn f() { loop { break; continuing { loop { ", "return", "; } } } }", RETURN_CONTINUING);
	validate_bad("continue passes",
		     VARIABLES "fn f() { loop { if a { ", "continue", "; } let s = 1; if a { break; } continuing { i += s; } } }", PASSES);
	validate_bad("no default", "fn f() { ", "switch 1 { case 1: { } }", " }", DEFAULTS);
	validate_bad("two defaults", "fn f() { switch 1 { default: { } case 1, ", "default", ": { } } }", DEFAULTS);

	/* A statement after one that cannot go on is checked all the same. */
	validate_bad("after a return", "fn f() -> i32 { return 0; ", "loop {}", " }", NEVER_ENDS);
}

/* Where break, continue and return may stand inside one another. */
static void
check_hints(void)
{
	static const struct wanted both[] = { { "{ if a", WGSL_NODE_BLOCK, B | C }, { "loop", WGSL_NODE_LOOP, N } };
	static const struct wanted returns[] = { { "for", WGSL_NODE_FOR, R } };

	flows_are("break and continue", VARIABLES "fn f() { loop { if a { break; } else { continue; } i = 1; } }", both, 2U, N);
	validate_bad("continuing continue", "fn f() { loop { break; continuing { ", "continue", "; } } }", CONTINUE_LEAVES);
	validate_good("continuing uses", "fn f() { loop { var a = 1; break; continuing { a += 1; } } }");
	validate_good("while", "fn f() { while true { } }");
	flows_are("for return", "fn f() { for (;;) { return; } }", returns, 1U, R);
	validate_good("loop returns", "fn f() -> i32 { loop { return 1; } }");
	validate_bad("while returns", "fn ", "f", "() -> i32 { while true { return 1; } }", NO_VALUE);
	validate_good("leaves inside continuing",
		      VARIABLES "fn f() { loop { break; continuing { loop { if a { continue; } break; }"
		      " switch 1 { default: { break; } } while a { break; } for (var k = 0; k < 2; k++) { continue; } } } }");
	validate_bad("continue through switch in continuing",
		     "fn f() { loop { break; continuing { switch 1 { default: { ", "continue", "; } } } } }", CONTINUE_LEAVES);
	validate_bad("continue after a loop in continuing",
		     "fn f() { loop { break; continuing { loop { break; } ", "continue", "; } } }", CONTINUE_LEAVES);
	validate_bad("break after a switch in continuing",
		     "fn f() { loop { break; continuing { switch 1 { default: { break; } } ", "break", "; } } }", BREAK_LEAVES);
	validate_good("continue through a switch",
		      VARIABLES "fn f() { loop { if a { break; } switch 1 { default: { continue; } } } }");
	validate_good("default in a list", "fn f() { switch 1 { case 1, default: { } case 2 { } } }");
	validate_bad("return in a loop of a continuing",
		     "fn f() { loop { break; continuing { loop { if true { break; } if true { ", "return", "; } } } } }",
		     RETURN_CONTINUING);
	validate_bad("return in continuing", "fn f() { loop { break; continuing { ", "return", "; } } }", RETURN_CONTINUING);
}

/* 9.4.8: a continue may not pass over a declaration the continuing block uses. */
static void
check_passing(void)
{
	validate_good("after the declaration",
		      VARIABLES "fn f() { loop { let s = 1; if a { continue; } if a { break; } continuing { i += s; } } }");
	validate_good("unused",
		      VARIABLES "fn f() { loop { if a { continue; } let s = 1; if a { break; } continuing { i += 1; } } }");
	validate_good("an inner loop's continue",
		      VARIABLES "fn f() { loop { loop { if a { continue; } break; } let s = 1; if a { break; } continuing { i += s; } } }");
	validate_good("declared in the continuing block",
		      VARIABLES "fn f() { loop { if a { continue; } if a { break; } continuing { let s = 1; i += s; } } }");
	validate_good("declared before the loop",
		      VARIABLES "fn f() { let s = 1; loop { if a { continue; } if a { break; } continuing { i += s; } } }");
	validate_good("a declaration of the module after",
		      "fn f() { loop { if a { continue; } if a { break; } continuing { g += 1; } } } var<private> g: i32;"
		      " var<private> a: bool;");
	validate_bad("a const",
		     VARIABLES "fn f() { loop { if a { ", "continue",
		     "; } const k = 1; if a { break; } continuing { i += k; } } }", PASSES);
	validate_bad("a var",
		     VARIABLES "fn f() { loop { if a { ", "continue",
		     "; } var v = 1; if a { break; } continuing { v++; } } }", PASSES);
	validate_bad("through a switch",
		     VARIABLES "fn f() { loop { switch 1 { default: { ", "continue",
		     "; } } let s = 1; continuing { i += s; break if a; } } }", PASSES);
	validate_bad("used in a loop of the continuing block",
		     VARIABLES "fn f() { loop { if a { ", "continue",
		     "; } let s = 1; if a { break; } continuing { loop { i += s; break; } } } }", PASSES);
	validate_bad("the first of two",
		     VARIABLES "fn f() { loop { if a { ", "continue",
		     "; } if a { continue; } let s = 1; if a { break; } continuing { i += s; } } }", PASSES);
}

/* Each set of ways of a body in each statement, with each kind of continuing block. */
static void
check_combinations(void)
{
	uint32_t row;
	uint32_t body;

	for (row = 0; row < sizeof(combinations) / sizeof(combinations[0]); row++) {
		for (body = 0; body < BODIES; body++)
			check_combination(&combinations[row], body);
	}
}

/* One statement around one body, inside a for that always may go on. */
static void
check_combination(
	const struct combination *row,
	uint32_t body)
{
	static const char prefix[] = "var<private> c: bool; fn f() { var x = 1; var y = 1; for (var w = 0; w < 4; w++) { ";
	static const char suffix[] = " } }";
	static char statement[VALIDATE_SOURCE_SIZE];
	static char source[VALIDATE_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const char *inner;
	const char *middle;
	uint32_t node;
	int status;

	/* The statement, with the body twice when it has a middle part. */
	middle = "";
	inner = "";
	if (row->middle != NULL) {
		middle = row->middle;
		inner = bodies[body];
	}
	snprintf(statement, sizeof(statement), "%s%s%s%s%s", row->head, bodies[body], middle, inner, row->tail);

	/* A loop that never ends is refused at itself. */
	if (row->sets[body] == NEVER) {
		validate_bad("combination", prefix, statement, suffix, NEVER_ENDS);
		return;
	}

	/* Otherwise the statement ends as the table says. */
	snprintf(source, sizeof(source), "%s%s%s", prefix, statement, suffix);
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "combination", statement);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}
	node = find_node(module, source, statement, row->kind);
	check(node != 0U, "combination", statement);
	if (node != 0U) {
		check(validated->flows[node] == row->sets[body], "combination", statement);
		if (validated->flows[node] != row->sets[body])
			printf("  wanted %u got %u\n", row->sets[body], validated->flows[node]);
	}
	validate_close(module, checked, validated);
}

/* The entry points in the order of the source, with the arguments of their workgroup_size. */
static void
check_entries(void)
{
	static const char source[] =
		"@compute @workgroup_size(8, 4u) fn c() {} fn helper() {} @fragment fn f() {} "
		"@workgroup_size(1) @compute fn d() {} @vertex fn v() -> @builtin(position) vec4f { return vec4f(); } "
		"@vertex @fragment fn g() {}";
	static const char *const names[] = { "c()", "f()", "d()", "v()", "g()" };
	static const uint32_t shaders[] = {
		WGSL_SHADER_COMPUTE, WGSL_SHADER_FRAGMENT, WGSL_SHADER_COMPUTE, WGSL_SHADER_VERTEX, WGSL_SHADER_VERTEX
	};
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_entry *entry;
	const struct wgsl_token *token;
	const char *found;
	uint32_t index;
	int status;

	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, "entries", source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* Five functions have a stage; the one without is not listed. */
	check(validated->entries.count == 5U, "entries", "five");
	if (validated->entries.count == 5U) {
		for (index = 0; index < 5U; index++) {
			entry = wb_vector_at(&validated->entries, index);
			check(entry->shader == shaders[index], "entries", names[index]);
			token = &module->tokens[module->nodes[entry->function].token];
			found = strstr(source, names[index]);
			check(token->offset == (size_t)(found - source), "entries", names[index]);
			if (index != 0U && index != 2U)
				check(entry->size[0] == 0U && entry->size[1] == 0U && entry->size[2] == 0U, "entries", "no sizes");
		}

		/* The sizes are the nodes of the arguments. */
		entry = wb_vector_at(&validated->entries, 0U);
		check(entry->size[0] == find_node(module, source, "8, 4u", WGSL_NODE_LITERAL), "entries", "the first size");
		check(entry->size[1] == find_node(module, source, "4u)", WGSL_NODE_LITERAL), "entries", "the second size");
		check(entry->size[0] != 0U && entry->size[1] != 0U && entry->size[2] == 0U, "entries", "two sizes");
		entry = wb_vector_at(&validated->entries, 2U);
		check(entry->size[0] == find_node(module, source, "1) @compute", WGSL_NODE_LITERAL), "entries", "the size of one");
		check(entry->size[0] != 0U && entry->size[1] == 0U, "entries", "one size");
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
	if (*length + added >= VALIDATE_LARGE_SIZE)
		return;
	memcpy(bytes + *length, text, added);
	*length += added;
}

/* The largest sources of each shape that could cost more than their length. */
static void
check_large(void)
{
	static char bytes[VALIDATE_LARGE_SIZE];
	char branch[64];
	size_t length;
	uint32_t index;
	uint32_t depth;

	/* 127 levels of blocks: a loop whose continuing block holds 124 loops inside one another. */
	length = 0;
	add(bytes, &length, "fn f(c: bool) { loop { if c { continue; } break; continuing { ");
	for (depth = 0; depth < 124U; depth++)
		add(bytes, &length, "loop{");
	for (index = 0; index < 100000U; index++)
		add(bytes, &length, "_=0;");
	for (depth = 0; depth < 124U; depth++)
		add(bytes, &length, "break;}");
	add(bytes, &length, " } } }");
	validate_large("nested loops", bytes, length);

	/* Loops in continuing blocks, each with a continue, so that each looks at all that is inside it again. */
	length = 0;
	add(bytes, &length, "fn f(c: bool) {");
	for (depth = 0; depth < 62U; depth++)
		add(bytes, &length, "loop{if c{continue;}break;continuing{");
	for (index = 0; index < 170000U; index++)
		add(bytes, &length, "_=0;");
	for (depth = 0; depth < 62U; depth++)
		add(bytes, &length, "}}");
	add(bytes, &length, "}");
	validate_large("loops in continuing", bytes, length);

	/* A chain of 40,000 else ifs. */
	length = 0;
	add(bytes, &length, "fn f(i: i32) { if i == 0 {}");
	for (index = 1U; index <= 40000U; index++) {
		snprintf(branch, sizeof(branch), "else if i == %u {}", index);
		add(bytes, &length, branch);
	}
	add(bytes, &length, "}");
	validate_large("else ifs", bytes, length);

	/* 200,000 statements. */
	length = 0;
	add(bytes, &length, "fn f() {");
	for (index = 0; index < 200000U; index++)
		add(bytes, &length, "_=0;");
	add(bytes, &length, "}");
	validate_large("statements", bytes, length);
}

/* Every allocation of the validation of shaders of each shape fails once. */
static void
check_allocation_shaders(void)
{
	validate_allocations("memory entries",
			     "@compute @workgroup_size(8) fn c() {} @fragment fn f() {} @vertex fn v() -> @builtin(position) vec4f"
			     " { return vec4f(); }");
	validate_allocations("memory loops",
			     VARIABLES "@fragment fn f() { loop { let s = 1; if a { break; } continuing { i += s; break if a; } }"
			     " for (var k = 0; k < 2; k++) { switch k { default: { continue; } } } while a { if a { return; } } }");
	validate_allocations("memory chain",
			     VARIABLES "@fragment fn f() { if a { } else if a { discard; } else { return; } }"
			     " fn g() -> i32 { loop { return 1; } } @fragment fn h() { }");
}
