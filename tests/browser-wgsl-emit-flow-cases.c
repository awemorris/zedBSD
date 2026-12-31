/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cases of the translation's loops, switches and discard: every way out of
 * each kind of loop, the switches and their cases, the loops that would never
 * end and the count of turns that stops them, the loops that wait (marked by
 * hand), discard in pictures, and many shaders of statements nested at random
 * compared with the same statements run here.
 *
 * What is expected is worked out here from the WGSL specification and from the
 * bound of 1,000,000 turns, not from the translation.
 */

#include "browser-wgsl-emit-host-test.h"
#include "browser-wgsl-emit-chain.h"

#include "wgsl/emit-internal.h"

#include <vulkan/vulkan.h>

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most characters of a source, and of one of the lines a check prints. */
#define FLOW_SOURCE		(64U * 1024U)
#define FLOW_TEXT		128U

/* The turns of one run of a shader. */
#define FLOW_TURNS		1000000U

/* The most seconds a run of loops that would never end may take. */
#define FLOW_SECONDS		10.0

/* The inputs the loops are tried with, and the functions tried with each. */
#define FLOW_INPUTS		6U
#define FLOW_LOOPS		11U

/* The values of the large switch (with the default, the most a switch takes), and its clauses. */
#define FLOW_SELECTORS		1022U
#define FLOW_CLAUSES		7U

/* The side of a picture. */
#define FLOW_SIDE		16U

/* The random shaders, the statements of one, how deep they nest, its loops, its calls and its runs. */
#define GEN_SHADERS		2000U
#define GEN_NODES		512U
#define GEN_CALLEE_STATEMENTS	16U
#define GEN_STATEMENTS		48U
#define GEN_DEPTH		3U
#define GEN_LOOPS		3U
#define GEN_CALLEE_LOOPS	2U
#define GEN_CALLS		2U
#define GEN_RUNS		3U

/* How a generated statement ends. */
enum gen_way {
	GEN_NEXT,
	GEN_BROKE,
	GEN_CONTINUED,
	GEN_RETURNED
};

/* The kinds of a generated statement. */
enum gen_kind {
	GEN_ADD,
	GEN_MIX,
	GEN_LOCAL,
	GEN_IF,
	GEN_FOR,
	GEN_WHILE,
	GEN_LOOP,
	GEN_SWITCH,
	GEN_BREAK,
	GEN_CONTINUE,
	GEN_RETURN,
	GEN_CALL
};

/* One generated statement; the lists under it are named by their first statement, -1 for none. */
struct gen_node {
	enum gen_kind kind;
	uint32_t k;		/* a constant, or a loop's turns */
	uint32_t mask;		/* the bits a condition looks at; 0 for always */
	uint32_t counter;	/* the number of a loop's counter */
	uint32_t until;		/* the turns a break if leaves after, 0 for none */
	uint32_t where;		/* which clause of a switch is the default */
	int body;		/* the list of an if, a loop or the first case */
	int other;		/* the else list, the continuing list or the second case */
	int third;		/* the third case */
	int fourth;		/* the fourth case */
	int next;
};

/* Where a generated list stands: what may stand in it. */
struct gen_place {
	uint32_t depth;		/* how deep in the ifs and switches */
	uint32_t loops;		/* how many loops are open */
	uint32_t limit;		/* the most loops the function may open */
	uint32_t breakable;	/* whether a break has somewhere to go */
	uint32_t continuable;	/* whether a continue has somewhere to go */
	uint32_t returnable;	/* whether a return is allowed (not in a continuing block) */
	uint32_t calls;		/* whether the other function may be called */
};

/* The variables of a generated function as it runs here. */
struct gen_state {
	uint32_t h;
	uint32_t x;
	uint32_t y;
	uint32_t counters[GEN_NODES];
	uint32_t result;
};

/* The source of a case and of a generated shader, kept here to keep the stack small. */
static char flow_text[FLOW_SOURCE];
static size_t flow_length;

/* The statements of the two generated functions, and how many. */
static struct gen_node gen_nodes[GEN_NODES];
static uint32_t gen_count;
static uint32_t gen_limit;
static uint32_t gen_counters;
static uint32_t gen_calls;
static int gen_first;
static int gen_callee;

/* The state of the random numbers. */
static uint32_t gen_seed;

/* Whether every loop of the next translations is marked as one that waits. */
static int flow_marking;

/* The two buffers of every run: the input's words and the output's. */
static const char flow_buffers[] =
	"@group(0) @binding(0) var<storage> i: array<u32>;\n"
	"@group(0) @binding(1) var<storage, read_write> o: array<u32>;\n";

static void flow_begin(void);
static void flow_append(const char *format, ...);
static void flow_loops(void);
static void flow_loop_expected(uint32_t n, uint32_t *words);
static void flow_loop_whole(void);
static void flow_forms(void);
static void flow_switches(void);
static void flow_turn_sites(const char *name, const char *source, unsigned sites);
static void flow_switch_large(void);
static void flow_endless(void);
static void flow_counts(void);
static void flow_waiting(void);
static void flow_waiting_words(const char *source, unsigned loops);
static void flow_discard(void);
static void flow_discard_picture(const char *name, const char *source, const uint32_t *seen, const uint32_t *written);
static void flow_random(void);
static uint32_t gen_number(uint32_t below);
static void gen_shader(void);
static int gen_list(const struct gen_place *place, uint32_t length);
static int gen_statement(const struct gen_place *place);
static void gen_loop_parts(int node, const struct gen_place *place);
static void gen_print(int first, uint32_t indent);
static void gen_print_one(int node, uint32_t indent);
static void gen_print_condition(const struct gen_node *node);
static enum gen_way gen_run(int first, struct gen_state *state);
static enum gen_way gen_run_one(int node, struct gen_state *state);
static enum gen_way gen_run_loop(int node, struct gen_state *state);
static uint32_t gen_call(uint32_t a, uint32_t b, int body);
static int flow_translate(const char *name, const char *source, struct wgsl_emitted *emitted);
static void flow_run_words(const char *name, const struct wgsl_emitted *emitted, const uint32_t *input, uint32_t input_words, const uint32_t *expected, uint32_t words);

/*
 * Tries the loops, the switches and discard.
 */
void
emit_flow_cases(void)
{
	/* Each kind of loop with each way out, and the unusual forms. */
	flow_loops();
	flow_loop_whole();
	flow_forms();

	/* The switches. */
	flow_switches();
	flow_switch_large();

	/* The loops that would never end, and the count that stops them. */
	flow_endless();
	flow_counts();
	flow_waiting();

	/* Discard, and statements nested at random. */
	flow_discard();
	flow_random();
}

/*
 * Marks every loop as one that waits for the workgroup, when a case asked for
 * it, so that loops without a barrier count their own turns too.
 */
void
emit_flow_mark(
	struct wgsl_emitter *emitter)
{
	const struct wgsl_node *nodes;
	uint32_t node;

	/* Only while a case asks. */
	if (flow_marking == 0)
		return;

	/* Each loop, its ancestors being loops or statements that only hold them. */
	nodes = emitter->tree->nodes;
	for (node = 1U; node < emitter->tree->node_count; node++) {
		if (nodes[node].kind != WGSL_NODE_LOOP && nodes[node].kind != WGSL_NODE_FOR && nodes[node].kind != WGSL_NODE_WHILE)
			continue;
		emitter->effects[node] |= WGSL_EFFECT_BARRIER;
	}
}

/* Starts a source with the two buffers. */
static void
flow_begin(void)
{
	/* The buffers come first. */
	flow_length = 0U;
	flow_append("%s", flow_buffers);
}

/* Adds text to the source. */
static void
flow_append(
	const char *format,
	...)
{
	va_list arguments;
	int made;

	/* Printed at the end of what is there. */
	va_start(arguments, format);
	made = vsnprintf(flow_text + flow_length, sizeof(flow_text) - flow_length, format, arguments);
	va_end(arguments);
	if (made < 0 || (size_t)made >= sizeof(flow_text) - flow_length) {
		emit_check("flow source", 0, "too long");
		return;
	}
	flow_length += (size_t)made;
}

/*
 * Each kind of loop with break, continue, return, continuing and break if, and
 * the same nested twice and three deep, each function compared with the same
 * computation here.
 */
static void
flow_loops(void)
{
	static const char *source =
		"fn lb(n: u32) -> u32 { var s = 0u; var k = 0u; loop { if k >= 30u { break; } if k == n { break; } s += k + 1u; k++; } return s; }\n"
		"fn lc(n: u32) -> u32 { var s = 0u; var k = 0u; loop { if k >= n { break; } if k % 2u == 1u { k++; continue; } s += k + 7u; k++; } return s; }\n"
		"fn lr(n: u32) -> u32 { var s = 0u; var k = 0u; loop { if k == n { return s * 2u; } s += 3u; k++; if k > 20u { break; } } return 999u; }\n"
		"fn lg(n: u32) -> u32 { var s = 0u; var k = 0u; loop { let a = k * 2u; if k % 3u == 1u { s += 100u; continue; }\n"
		"  s += a; continuing { s += a; k++; break if k >= n; } } return s; }\n"
		"fn wb(n: u32) -> u32 { var s = 0u; var k = 0u; while k < 25u { if k == n { break; } s = s * 2u + 1u; k++; } return s + k * 1000u; }\n"
		"fn wc(n: u32) -> u32 { var s = 0u; var k = 0u; while k < n && k < 40u { k++; if k % 3u == 0u { continue; } s += k; } return s; }\n"
		"fn wr(n: u32) -> u32 { var k = 0u; while k < 40u { if k == n { return k + 5000u; } k++; } return k; }\n"
		"fn fb(n: u32) -> u32 { var s = 0u; for (var k = 0u; k < 25u; k++) { if k == n { break; } s += k; } return s; }\n"
		"fn fc(n: u32) -> u32 { var s = 0u; var j = 0u; for (var k = 0u; k < n && k < 40u; k += 2u) { if k == 4u { continue; } s += k; j++; }\n"
		"  return s * 100u + j; }\n"
		"fn nest2(n: u32) -> u32 { var s = 0u; for (var a = 0u; a < 4u; a++) { var b = 0u; while b < 4u { b++;\n"
		"  if b == n { continue; } if a == n { break; } s = s * 3u + a * 10u + b; if a + b > 6u { return s; } } s += 1000u; } return s; }\n"
		"fn nest3(n: u32) -> u32 { var s = 0u; var a = 0u; loop { if a >= 3u { break; } for (var b = 0u; b < 3u; b++) { var c = 0u; loop {\n"
		"  if c >= 3u { break; } c++; if c == n { continue; } if b == n && c == 2u { break; } if a + b + c == n + 4u { return s + 50000u; }\n"
		"  s = s * 5u + a + b * 2u + c * 3u; } } continuing { a++; } } return s; }\n";
	static const char *names[FLOW_LOOPS] = { "lb", "lc", "lr", "lg", "wb", "wc", "wr", "fb", "fc", "nest2", "nest3" };
	static const uint32_t input[FLOW_INPUTS] = { 0U, 1U, 2U, 3U, 5U, 50U };
	uint32_t expected[FLOW_INPUTS * FLOW_LOOPS];
	uint32_t function;
	uint32_t index;

	/* Each function for each input, in a loop, so that it is written once. */
	flow_begin();
	flow_append("%s@compute @workgroup_size(1) fn main() {\n  for (var n = 0u; n < %uu; n++) {\n", source, FLOW_INPUTS);
	for (function = 0U; function < FLOW_LOOPS; function++)
		flow_append("    o[n * %uu + %uu] = %s(i[n]);\n", FLOW_LOOPS, function, names[function]);
	flow_append("  }\n}\n");
	for (index = 0U; index < FLOW_INPUTS; index++)
		flow_loop_expected(input[index], &expected[index * FLOW_LOOPS]);
	emit_run("flow-loops", flow_text, input, FLOW_INPUTS, expected, FLOW_INPUTS * FLOW_LOOPS);
}

/* What each function of flow_loops gives for an input, by its text read as C. */
static void
flow_loop_expected(
	uint32_t n,
	uint32_t *words)
{
	uint32_t s;
	uint32_t j;
	uint32_t k;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	int done;

	/* lb: the sum up to the break at n or at 30. */
	s = 0U;
	for (k = 0U; k < 30U; k++) {
		if (k == n)
			break;
		s += k + 1U;
	}
	words[0] = s;

	/* lc: the odd turns are passed over. */
	s = 0U;
	for (k = 0U; k < n; k++) {
		if (k % 2U == 1U)
			continue;
		s += k + 7U;
	}
	words[1] = s;

	/* lr: the return inside the loop, or 999 after it. */
	words[2] = 999U;
	s = 0U;
	k = 0U;
	for (;;) {
		if (k == n) {
			words[2] = s * 2U;
			break;
		}
		s += 3U;
		k++;
		if (k > 20U)
			break;
	}

	/* lg: a continue still runs the continuing block, which leaves on its break if. */
	s = 0U;
	k = 0U;
	for (;;) {
		a = k * 2U;
		if (k % 3U == 1U)
			s += 100U;
		else
			s += a;
		s += a;
		k++;
		if (k >= n)
			break;
	}
	words[3] = s;

	/* wb, wc and wr. */
	s = 0U;
	for (k = 0U; k < 25U; k++) {
		if (k == n)
			break;
		s = s * 2U + 1U;
	}
	words[4] = s + k * 1000U;
	s = 0U;
	k = 0U;
	while (k < n && k < 40U) {
		k++;
		if (k % 3U == 0U)
			continue;
		s += k;
	}
	words[5] = s;
	words[6] = 40U;
	if (n < 40U)
		words[6] = n + 5000U;

	/* fb and fc. */
	s = 0U;
	for (k = 0U; k < 25U; k++) {
		if (k == n)
			break;
		s += k;
	}
	words[7] = s;
	s = 0U;
	j = 0U;
	for (k = 0U; k < n && k < 40U; k += 2U) {
		if (k == 4U)
			continue;
		s += k;
		j++;
	}
	words[8] = s * 100U + j;

	/* nest2: a return leaves both loops at once. */
	s = 0U;
	done = 0;
	for (a = 0U; a < 4U && !done; a++) {
		b = 0U;
		while (b < 4U) {
			b++;
			if (b == n)
				continue;
			if (a == n)
				break;
			s = s * 3U + a * 10U + b;
			if (a + b > 6U) {
				done = 1;
				break;
			}
		}
		if (!done)
			s += 1000U;
	}
	words[9] = s;

	/* nest3: three loops, the return leaving all of them. */
	s = 0U;
	done = 0;
	for (a = 0U; a < 3U && !done; a++) {
		for (b = 0U; b < 3U && !done; b++) {
			c = 0U;
			while (c < 3U) {
				c++;
				if (c == n)
					continue;
				if (b == n && c == 2U)
					break;
				if (a + b + c == n + 4U) {
					s += 50000U;
					done = 1;
					break;
				}
				s = s * 5U + a + b * 2U + c * 3U;
			}
		}
	}
	words[10] = s;
}

/*
 * Structures of a storage buffer, with a matrix and an array in them, read and
 * written whole inside each kind of loop.
 */
static void
flow_loop_whole(void)
{
	static const char *source =
		"struct S { a: u32, m: mat2x2f, b: array<u32, 3> }\n"
		"@group(0) @binding(0) var<storage> i: array<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> o: array<S>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let n = i[0];\n"
		"  for (var k = 0u; k < n; k++) {\n"
		"    o[k] = S(k, mat2x2f(f32(k), 0.0, 0.0, f32(k) + 1.0), array<u32, 3>(k, k, k));\n"
		"  }\n"
		"  var k = 0u;\n"
		"  loop {\n"
		"    if k >= n { break; }\n"
		"    var s = o[k];\n"
		"    s.a += s.b[2] * 10u;\n"
		"    s.m = s.m + s.m;\n"
		"    s.b[1] = s.a + 1u;\n"
		"    o[k] = s;\n"
		"    continuing { k++; }\n"
		"  }\n"
		"  var j = n - 1u;\n"
		"  while j > 0u { o[j].b = o[j - 1u].b; j--; }\n"
		"}\n";
	static const uint32_t input[1] = { 4U };
	uint32_t expected[40];
	uint32_t *element;
	float entries[4];
	uint32_t index;
	uint32_t from;

	/* Ten words an element: a, a gap, the matrix, the array, a gap; the arrays move up by one element. */
	memset(expected, 0, sizeof(expected));
	for (index = 0U; index < 4U; index++) {
		element = &expected[index * 10U];
		element[0] = 11U * index;
		entries[0] = 2.0f * (float)index;
		entries[1] = 0.0f;
		entries[2] = 0.0f;
		entries[3] = 2.0f * (float)index + 2.0f;
		memcpy(&element[2], entries, sizeof(entries));
		from = 0U;
		if (index != 0U)
			from = index - 1U;
		element[6] = from;
		element[7] = 11U * from + 1U;
		element[8] = from;
	}
	emit_run("flow-loop-whole", source, input, 1U, expected, 40U);
}

/*
 * The unusual forms: conditions the check knows, a continuing block no turn
 * reaches, a loop whose body only returns, calls in the condition and the
 * continuing block, and a value of a turn used at its end.
 */
static void
flow_forms(void)
{
	static const char *source =
		"var<private> calls: u32;\n"
		"fn more(k: u32) -> bool { calls++; if k > 2u { return false; } return true; }\n"
		"fn bump(p: ptr<function, u32>) { for (var k = 0u; k < 3u; k++) { *p += 10u; } }\n"
		"fn only(x: u32) -> u32 { loop { return x + 1u; } }\n"
		"fn early(x: u32) -> u32 { for (;;) { if x == 0u { return 4u; } return 5u; } }\n"
		"fn deep(x: u32) -> u32 { while true { while true { if x > 1u { return 8u; } break; } if x == 1u { return 9u; } break; } return 10u; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var s = 0u;\n"
		"  while false { s += 1u; }\n"
		"  for (var k = 7u; false; k++) { s += 100u; }\n"
		"  for (s += 2u; false;) { s += 100u; }\n"
		"  while true { s += 3u; break; }\n"
		"  o[0] = s;\n"
		"  var t = 0u; var k = 0u;\n"
		"  while more(k) { k++; t += k; }\n"
		"  o[1] = t * 100u + calls;\n"
		"  var u = 0u; var v = 0u;\n"
		"  loop { let a = v + 1u; if v > 3u { break; } u += a;\n"
		"    continuing { var w = a; bump(&w); if w > 33u { u += 1000u; } loop { v++; break; } u += a; } }\n"
		"  o[2] = u; o[3] = v;\n"
		"  var z = 0u; loop { let q = i[0] + 40u; break; continuing { z += q; break if true; } }\n"
		"  o[4] = z + 1u;\n"
		"  o[5] = only(i[1]); o[6] = early(i[0]); o[7] = early(i[1]); o[8] = deep(i[0]); o[9] = deep(i[1]); o[10] = deep(i[2]);\n"
		"  var r = 0u; for (var x = 0u; x < 4u; x++) { var y: u32; y += x; let p = &r; *p += y + only(x); }\n"
		"  o[11] = r;\n"
		"}\n";
	static const uint32_t input[3] = { 0U, 1U, 2U };
	uint32_t expected[12];
	uint32_t u;
	uint32_t a;
	uint32_t v;
	uint32_t w;

	/* s: 2 from the for's start and 3 from the while true; k = 1, 2, 3 and four calls. */
	expected[0] = 5U;
	expected[1] = 6U * 100U + 4U;

	/* The loop with work in its continuing block: a = v + 1 and bump adds 30. */
	u = 0U;
	for (v = 0U; v <= 3U; v++) {
		a = v + 1U;
		u += a;
		w = a + 30U;
		if (w > 33U)
			u += 1000U;
		u += a;
	}
	expected[2] = u;
	expected[3] = 4U;

	/* A break leaves before the continuing block; the loops that only return give their values. */
	expected[4] = 1U;
	expected[5] = 2U;
	expected[6] = 4U;
	expected[7] = 5U;
	expected[8] = 10U;
	expected[9] = 9U;
	expected[10] = 8U;

	/* y is zero at the start of each turn, so r is the sum of x + x + 1. */
	expected[11] = 0U + 1U + 1U + 2U + 2U + 3U + 3U + 4U;
	flow_begin();
	flow_append("%s", source);
	emit_run("flow-forms", flow_text, input, 3U, expected, 12U);
}

/*
 * Switches on i32 and u32: lists of values, the default in the middle and with
 * a value, break and continue and return inside, one inside another, a value
 * of an abstract type, and a case that only the default takes.
 */
static void
flow_switches(void)
{
	static const char *source =
		"const c = 7;\n"
		"fn si(x: i32) -> u32 { var r = 0u; switch x { case -1: { r = 1u; } default: { r = 2u; } case 3, 4, 5: { r = 3u; }\n"
		"  case -2147483648, 2147483647: { r = 4u; } case c: { if r == 0u { r = 5u; break; } r = 6u; } case 8, { } } return r; }\n"
		"fn su(x: u32) -> u32 { switch x { case 1u, default: { return 10u; } case 0u: { return 11u; } case 4294967295u: { return 12u; } } }\n"
		"fn only(x: u32) -> u32 { var r = x; switch x { default: { r += 1u; } } return r; }\n"
		"fn fall(x: u32) -> u32 { var r = 0u; switch x { case 2u: { switch x + 1u { case 3u: { r += 1u; break; } default: { r += 100u; } } r += 10u; }\n"
		"  default: { r += 1000u; } } return r; }\n"
		"fn lp(x: u32) -> u32 { var r = 0u; for (var k = 0u; k < kk; k++) { switch k % 4u { case 0u: { continue; } case 1u: { r += 1u; }\n"
		"  case 2u: { if x == 1u { return r + 7000u; } r += 20u; break; } default: { if k > x { r += 5u; continue; } } } r += 300u; }\n"
		"  return r; }\n"
		"fn ret(x: u32) -> u32 { switch x { case 0u: { return 1u; } case 1u: { switch x { default: { return 2u; } } } default: { } }\n"
		"  return 3u; }\n"
		"fn inside(x: u32) -> u32 { var r = 0u; var k = 0u; loop { switch x { case 5u: { for (var j = 0u; j < jj; j++) { if j == 2u { return r + 40u; }\n"
		"  r += 1u; } } default: { if k > 2u { break; } r += 2u; } } continuing { k++; break if k >= 5u; } } return r; }\n";
	/* The bounds of the loops, known before the run or not. */
	static const char *bounds[2] = {
		"const nn = 6u; const kk = 8u; const jj = 3u;\n",
		"var<private> nn: u32 = 6u; var<private> kk: u32 = 8u; var<private> jj: u32 = 3u;\n"
	};
	static const char *tail =
		"@compute @workgroup_size(1) fn main() {\n"
		"  for (var n = 0u; n < nn; n++) { let x = i[n]; let b = n * 8u;\n"
		"    o[b] = si(i32(x)); o[b + 1u] = su(x); o[b + 2u] = only(x); o[b + 3u] = fall(x); o[b + 4u] = lp(x);\n"
		"    o[b + 5u] = ret(x); o[b + 6u] = inside(x); var a = 0u; switch 2 { case 2: { a = 8u; } default: { } } o[b + 7u] = a; }\n"
		"}\n";
	static const uint32_t input[6] = { 0U, 1U, 2U, 5U, 7U, 0xffffffffU };
	uint32_t expected[48];
	uint32_t *words;
	uint32_t x;
	uint32_t index;
	uint32_t r;
	uint32_t k;
	uint32_t j;
	int done;

	/* Each function for each input, read as C. */
	for (index = 0U; index < 6U; index++) {
		x = input[index];
		words = &expected[index * 8U];

		/* si: the i32 of the input's bits. */
		words[0] = 2U;
		if (x == 0xffffffffU)
			words[0] = 1U;
		if (x >= 3U && x <= 5U)
			words[0] = 3U;
		if (x == 0x80000000U || x == 0x7fffffffU)
			words[0] = 4U;
		if (x == 7U)
			words[0] = 5U;
		if (x == 8U)
			words[0] = 0U;

		/* su, only and fall. */
		words[1] = 10U;
		if (x == 0U)
			words[1] = 11U;
		if (x == 0xffffffffU)
			words[1] = 12U;
		words[2] = x + 1U;
		words[3] = 1000U;
		if (x == 2U)
			words[3] = 11U;

		/* lp: case 0 and the default past k = x pass over the 300. */
		r = 0U;
		done = 0;
		for (k = 0U; k < 8U && !done; k++) {
			switch (k % 4U) {
			case 0U:
				continue;
			case 1U:
				r += 1U;
				break;
			case 2U:
				if (x == 1U) {
					r += 7000U;
					done = 1;
					continue;
				}
				r += 20U;
				break;
			default:
				if (k > x) {
					r += 5U;
					continue;
				}
				break;
			}
			r += 300U;
		}
		words[4] = r;

		/* ret. */
		words[5] = 3U;
		if (x == 0U)
			words[5] = 1U;
		if (x == 1U)
			words[5] = 2U;

		/* inside: x = 5 returns from the inner loop on its first turn; else k = 0, 1, 2 add 2 each. */
		words[6] = 6U;
		if (x == 5U) {
			r = 0U;
			for (j = 0U; j < 2U; j++)
				r += 1U;
			words[6] = r + 40U;
		}
		words[7] = 8U;
	}

	/* With the bounds in variables every loop takes its turns from the count. */
	flow_begin();
	flow_append("%s%s%s", bounds[1], source, tail);
	emit_run("flow-switches", flow_text, input, 6U, expected, 48U);

	/*
	 * With the bounds known only the loop of inside() takes turns.  Its words are
	 * not run: lavapipe (Mesa 25.0.7) gives a wrong value for one of them.
	 */
	flow_begin();
	flow_append("%s%s%s", bounds[0], source, tail);
	flow_turn_sites("flow-switches-counted", flow_text, 1U);
}

/*
 * The module of a source goes to spirv-val and the front ends, and stores into
 * the run's count of turns at as many places as it has loops that take turns.
 */
static void
flow_turn_sites(
	const char *name,
	const char *source,
	unsigned sites)
{
	struct wgsl_emitted emitted;
	const uint32_t *words;
	uint32_t full;
	uint32_t variable;
	uint32_t length;
	uint32_t opcode;
	unsigned stores;
	size_t at;
	int translated;

	/* The module, read as the others are. */
	translated = emit_only(name, source, "main");
	if (!translated)
		return;
	translated = flow_translate(name, source, &emitted);
	if (!translated)
		return;

	/* The constant of the turns, the variable that starts with it, then each store into it. */
	words = emitted.words;
	full = 0U;
	variable = 0U;
	stores = 0U;
	for (at = 5U; at < emitted.count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			break;
		if (opcode == 43U && length == 4U && words[at + 3U] == FLOW_TURNS)
			full = words[at + 2U];
		if (opcode == 59U && length == 5U && words[at + 4U] == full && full != 0U)
			variable = words[at + 2U];
		if (opcode == 62U && words[at + 1U] == variable && variable != 0U)
			stores++;
	}
	emit_check(name, stores == sites, "not the turns expected");
	wgsl_emitted_release(&emitted);
}

/* A switch of 1023 selectors, 1022 values and the default, in several cases, and the values around them. */
static void
flow_switch_large(void)
{
	static const uint32_t input[8] = { 0U, 1U, 500U, 1021U, 1022U, 1023U, 4096U, 0xffffffffU };
	uint32_t expected[8];
	uint32_t index;
	uint32_t value;
	uint32_t clause;

	/* Value v belongs to clause v % 7; the default takes the rest. */
	flow_begin();
	flow_append("fn f(x: u32) -> u32 { switch x {\n");
	for (clause = 0U; clause < FLOW_CLAUSES; clause++) {
		flow_append("case ");
		for (value = clause; value < FLOW_SELECTORS; value += FLOW_CLAUSES)
			flow_append("%uu,", value);
		flow_append(" { return %uu; }\n", 100U + clause);
	}

	/* The function is called at one place, so that the drivers put its thousand values in line once. */
	flow_append("default { return 1u; } } }\n@compute @workgroup_size(1) fn main() {\n");
	flow_append("  for (var k = 0u; k < 8u; k++) { o[k] = f(i[k]); }\n}\n");
	for (index = 0U; index < 8U; index++) {
		expected[index] = 1U;
		if (input[index] < FLOW_SELECTORS)
			expected[index] = 100U + input[index] % FLOW_CLAUSES;
	}

	/* Each of the eight inputs meets its clause. */
	emit_run("flow-switch-large", flow_text, input, 8U, expected, 8U);
}

/*
 * The loops that would never end leave when the turns of the run are gone, and
 * what follows them is run; a second such loop then takes no turn at all.
 */
static void
flow_endless(void)
{
	static const char *forms[4] = {
		"  while true { s += 1u; }\n",
		"  loop { s += 1u; continuing { break if false; } }\n",
		"  loop { if false { break; } s += 1u; }\n",
		"  for (;;) { if i[0] == 12345u { break; } s += 1u; }\n"
	};
	static const char *nested =
		"fn f(x: u32) -> u32 { loop { if x == 999u { return 1u; } } }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  var s = 0u; var t = 0u;\n"
		"  while true { t += 1u; while true { s += 1u; } }\n"
		"  o[0] = s; o[1] = t; o[2] = f(i[0]) + 2u; o[3] = 7u;\n"
		"}\n";
	static const uint32_t input[1] = { 3U };
	uint32_t expected[4];
	char name[FLOW_TEXT];
	double seconds;
	clock_t before;
	clock_t after;
	uint32_t form;

	/* Every turn of the run goes into the one loop. */
	for (form = 0U; form < 4U; form++) {
		flow_begin();
		flow_append("@compute @workgroup_size(1) fn main() {\n  var s = 0u;\n%s  o[0] = s; o[1] = 5u;\n}\n", forms[form]);
		expected[0] = FLOW_TURNS;
		expected[1] = 5U;
		(void)snprintf(name, sizeof(name), "flow-endless-%u", form);
		before = clock();
		emit_run(name, flow_text, input, 1U, expected, 2U);
		after = clock();
		seconds = (double)(after - before) / (double)CLOCKS_PER_SEC;
		emit_check(name, seconds < FLOW_SECONDS, "too slow");
	}

	/*
	 * The outer loop takes one turn and the inner one the rest, one of them on
	 * the header that finds none left; then no loop takes a turn.
	 */
	expected[0] = FLOW_TURNS - 1U;
	expected[1] = 1U;
	expected[2] = 2U;
	expected[3] = 7U;
	flow_begin();
	flow_append("%s", nested);
	before = clock();
	emit_run("flow-endless-nested", flow_text, input, 1U, expected, 4U);
	after = clock();
	seconds = (double)(after - before) / (double)CLOCKS_PER_SEC;
	emit_check("flow-endless-nested", seconds < FLOW_SECONDS, "too slow");
}

/*
 * A loop of 999,999 turns and one of 1,000,000 give their whole value; a loop
 * of one more stops at 1,000,000, and two loops share the run's turns, each
 * header that finds its condition false taking one as well.
 */
static void
flow_counts(void)
{
	static const uint32_t bounds[3] = { FLOW_TURNS - 1U, FLOW_TURNS, FLOW_TURNS + 1U };
	static const uint32_t input[1] = { 0U };
	static const char *shared =
		"@compute @workgroup_size(1) fn main() {\n"
		"  var s = 0u; var t = 0u;\n"
		"  for (var k = 0u; k < 600000u; k++) { s += 1u; }\n"
		"  for (var k = 0u; k < 600000u; k++) { t += 1u; }\n"
		"  o[0] = s; o[1] = t;\n"
		"}\n";
	uint32_t expected[2];
	char name[FLOW_TEXT];
	uint32_t index;

	/* One loop at each bound. */
	for (index = 0U; index < 3U; index++) {
		flow_begin();
		flow_append("@compute @workgroup_size(1) fn main() { var s = 0u; var k = i[0];\n"
			    "  while k < %uu { k++; s += 2u; } o[0] = k; o[1] = s; }\n", bounds[index]);
		expected[0] = bounds[index];
		if (expected[0] > FLOW_TURNS)
			expected[0] = FLOW_TURNS;
		expected[1] = expected[0] * 2U;
		(void)snprintf(name, sizeof(name), "flow-count-%u", bounds[index]);
		emit_run(name, flow_text, input, 1U, expected, 2U);
	}

	/* The first loop takes 600,001 turns, leaving 399,999 to the second. */
	expected[0] = 600000U;
	expected[1] = FLOW_TURNS - 600001U;
	flow_begin();
	flow_append("%s", shared);
	emit_run("flow-count-shared", flow_text, input, 1U, expected, 2U);
}

/*
 * A loop that waits counts its own turns from 1,000,000 each time it is
 * entered, so marked loops neither take from each other nor from an outer one.
 */
static void
flow_waiting(void)
{
	static const char *source =
		"@compute @workgroup_size(1) fn main() {\n"
		"  var s = 0u; var t = 0u;\n"
		"  for (var k = 0u; k < 600000u; k++) { s += 1u; }\n"
		"  for (var k = 0u; k < 600000u; k++) { t += 1u; }\n"
		"  var u = 0u; for (var j = 0u; j < 3u; j++) { for (var k = 0u; k < 500000u; k++) { u += 1u; } }\n"
		"  o[0] = s; o[1] = t; o[2] = u;\n"
		"}\n";
	static const uint32_t input[1] = { 0U };
	static const uint32_t expected[3] = { 600000U, 600000U, 1500000U };

	/* Every loop counts for itself: three loops, three counts set on entry; the loop of 3 turns is known and counts none. */
	flow_marking = 1;
	flow_begin();
	flow_append("%s", source);
	emit_run("flow-waiting", flow_text, input, 1U, expected, 3U);
	flow_waiting_words(flow_text, 3U);
	flow_marking = 0;
	flow_waiting_words(flow_text, 0U);
}

/* The number of stores of 1,000,000 into a variable is the number of loops that count for themselves. */
static void
flow_waiting_words(
	const char *source,
	unsigned loops)
{
	struct wgsl_emitted emitted;
	const uint32_t *words;
	uint32_t full;
	uint32_t length;
	uint32_t opcode;
	unsigned stores;
	size_t at;
	int translated;

	/* The module. */
	translated = flow_translate("flow-waiting-words", source, &emitted);
	if (!translated)
		return;

	/* The constant of the turns, then each store of it. */
	words = emitted.words;
	full = 0U;
	stores = 0U;
	for (at = 5U; at < emitted.count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			break;
		if (opcode == 43U && length == 4U && words[at + 3U] == FLOW_TURNS)
			full = words[at + 2U];
		if (opcode == 62U && words[at + 2U] == full && full != 0U)
			stores++;
	}
	emit_check("flow-waiting-words", stores == loops, "not the stores expected");
	wgsl_emitted_release(&emitted);
}

/*
 * discard in pictures: the pixel is not drawn, the storage it would write stays,
 * the writes before it happen, and the derivatives beside it stay right.
 */
static void
flow_discard(void)
{
	static const char *straight =
		"struct V { @builtin(position) position: vec4f }\n"
		"@group(0) @binding(0) var<storage, read_write> w: array<u32, 512>;\n"
		"@vertex fn vs(@location(0) p: vec4f) -> V { return V(p); }\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"  let at = u32(p.y) * 16u + u32(p.x);\n"
		"  w[256u + at] = 1u;\n"
		"  if (u32(p.x) + u32(p.y)) % 2u == 0u { discard; }\n"
		"  w[at] = 2u;\n"
		"  let d = dpdx(p.x);\n"
		"  return vec4f(d, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const char *called =
		"struct V { @builtin(position) position: vec4f }\n"
		"@group(0) @binding(0) var<storage, read_write> w: array<u32, 512>;\n"
		"@vertex fn vs(@location(0) p: vec4f) -> V { return V(p); }\n"
		"fn drop(x: u32) -> u32 { if x < 8u { for (var k = 0u; k < 4u; k++) { if k == 2u { discard; return k; } } } return 9u; }\n"
		"fn mark(at: u32) { w[256u + at] = 1u; }\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"  let at = u32(p.y) * 16u + u32(p.x);\n"
		"  mark(at);\n"
		"  var r = drop(u32(p.x));\n"
		"  switch u32(p.y) % 2u { case 0u: { if r == 2u { r += 1u; } w[at] += 2u; w[at]++; } default: { w[at] = 2u; } }\n"
		"  return vec4f(1.0, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const char *whole =
		"struct V { @builtin(position) position: vec4f }\n"
		"struct S { a: u32, m: mat2x2f, b: array<u32, 2> }\n"
		"@group(0) @binding(0) var<storage, read_write> w: array<S, 64>;\n"
		"@vertex fn vs(@location(0) p: vec4f) -> V { return V(p); }\n"
		"@fragment fn fs(@builtin(position) p: vec4f) -> @location(0) vec4f {\n"
		"  let cell = vec2u(u32(p.x) / 2u, u32(p.y) / 2u);\n"
		"  let k = cell.y * 8u + cell.x;\n"
		"  if (cell.x + cell.y) % 2u == 0u { discard; }\n"
		"  for (var turn = 0u; turn < 2u; turn++) {\n"
		"    w[k] = S(k + 1u, mat2x2f(2.0, 4.0, 6.0, 8.0), array<u32, 2>(9u, k));\n"
		"    w[k].m = mat2x2f(2.0, 4.0, 6.0, 8.0);\n"
		"    w[k].b = array<u32, 2>(9u, k);\n"
		"    let held = w[k];\n"
		"    w[k] = held;\n"
		"  }\n"
		"  return vec4f(1.0, 0.0, 0.0, 1.0);\n"
		"}\n";
	static const float entries[4] = { 2.0f, 4.0f, 6.0f, 8.0f };
	uint32_t seen[FLOW_SIDE * FLOW_SIDE];
	uint32_t written[512];
	uint32_t *element;
	uint32_t row;
	uint32_t column;
	uint32_t at;

	/* A checkerboard: the kept pixels are red at full, the write after discard stays 0 elsewhere. */
	for (row = 0U; row < FLOW_SIDE; row++) {
		for (column = 0U; column < FLOW_SIDE; column++) {
			at = row * FLOW_SIDE + column;
			seen[at] = 0U;
			written[at] = 0U;
			written[256U + at] = 1U;
			if ((row + column) % 2U != 0U) {
				seen[at] = 0xff0000ffU;
				written[at] = 2U;
			}
		}
	}
	flow_discard_picture("flow-discard", straight, seen, written);

	/* The left half discards in a function's loop; its later writes in a switch are stopped too. */
	for (row = 0U; row < FLOW_SIDE; row++) {
		for (column = 0U; column < FLOW_SIDE; column++) {
			at = row * FLOW_SIDE + column;
			seen[at] = 0U;
			written[at] = 0U;
			written[256U + at] = 1U;
			if (column < 8U)
				continue;
			seen[at] = 0xff0000ffU;
			written[at] = 2U;
			if (row % 2U == 0U)
				written[at] = 3U;
		}
	}
	flow_discard_picture("flow-discard-called", called, seen, written);

	/* Whole structures, matrices and arrays: a square of four pixels writes one element, or none of it. */
	for (row = 0U; row < FLOW_SIDE; row++) {
		for (column = 0U; column < FLOW_SIDE; column++) {
			at = row / 2U * 8U + column / 2U;
			element = &written[at * 8U];
			memset(element, 0, 8U * sizeof(*element));
			seen[row * FLOW_SIDE + column] = 0U;
			if ((row / 2U + column / 2U) % 2U == 0U)
				continue;
			seen[row * FLOW_SIDE + column] = 0xff0000ffU;
			element[0] = at + 1U;
			memcpy(&element[2], entries, sizeof(entries));
			element[6] = 9U;
			element[7] = at;
		}
	}
	flow_discard_picture("flow-discard-whole", whole, seen, written);
}

/* Draws the full picture with a buffer the fragments write, and compares both. */
static void
flow_discard_picture(
	const char *name,
	const char *source,
	const uint32_t *seen,
	const uint32_t *written)
{
	static const float positions[24] = {
		-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
		1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f
	};
	static uint32_t buffer[512];
	struct emit_picture picture;
	struct emit_input input;
	struct emit_resource resource;
	uint32_t index;
	int drawn;

	/* The quad of the whole picture and the buffer, zero. */
	memset(&picture, 0, sizeof(picture));
	memset(&resource, 0, sizeof(resource));
	memset(buffer, 0, sizeof(buffer));
	input.location = 0U;
	input.format = VK_FORMAT_R32G32B32A32_SFLOAT;
	input.stride = 16U;
	input.data = positions;
	resource.kind = EMIT_STORAGE;
	resource.set = 0U;
	resource.binding = 0U;
	resource.data = buffer;
	resource.size = sizeof(buffer);
	picture.inputs = &input;
	picture.input_count = 1U;
	picture.resources = &resource;
	picture.resource_count = 1U;
	picture.vertices = 6U;
	drawn = emit_draw(name, source, &picture);
	if (!drawn)
		return;

	/* The pixels and the words. */
	for (index = 0U; index < FLOW_SIDE * FLOW_SIDE; index++) {
		if (picture.pixels[index] == seen[index])
			continue;
		emit_check(name, 0, "a pixel is not as expected");
		break;
	}
	for (index = 0U; index < 512U; index++) {
		if (buffer[index] == written[index])
			continue;
		emit_check(name, 0, "a word of the buffer is not as expected");
		break;
	}
}

/*
 * Shaders of statements nested at random, two functions each, compared with
 * the same statements run here.
 */
static void
flow_random(void)
{
	static const uint32_t input[4] = { 0U, 3U, 7U, 1000003U };
	struct wgsl_emitted emitted;
	uint32_t expected[GEN_RUNS];
	char name[FLOW_TEXT];
	uint32_t shader;
	uint32_t run;
	int translated;

	/* A fixed seed, so a failure can be found again. */
	gen_seed = 0x6c6f6f70U;
	for (shader = 0U; shader < GEN_SHADERS; shader++) {
		gen_shader();
		(void)snprintf(name, sizeof(name), "flow-random-%u", shader);
		translated = flow_translate(name, flow_text, &emitted);
		if (!translated) {
			printf("%s\n", flow_text);
			break;
		}
		for (run = 0U; run < GEN_RUNS; run++)
			expected[run] = gen_call(input[run], input[run + 1U], gen_first);
		translated = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
		if (translated && emit_with_device())
			flow_run_words(name, &emitted, input, 4U, expected, GEN_RUNS);
		wgsl_emitted_release(&emitted);
		if (!translated) {
			printf("%s\n", flow_text);
			break;
		}
	}
}

/* The next random number below a bound (xorshift). */
static uint32_t
gen_number(
	uint32_t below)
{
	/* Three shifts of the state. */
	gen_seed ^= gen_seed << 13;
	gen_seed ^= gen_seed >> 17;
	gen_seed ^= gen_seed << 5;

	/* Succeeded: a number below the bound. */
	return gen_seed % below;
}

/* Makes one shader: a callee g and the function f that may call it, and main running f three times. */
static void
gen_shader(void)
{
	struct gen_place place;

	/* The callee has fewer loops, for the loops of both stand one inside another once inlined. */
	gen_count = 0U;
	gen_counters = 0U;
	gen_calls = 0U;
	gen_limit = GEN_CALLEE_STATEMENTS;
	memset(&place, 0, sizeof(place));
	place.limit = GEN_CALLEE_LOOPS;
	place.returnable = 1U;
	gen_callee = gen_list(&place, 2U + gen_number(3U));
	gen_limit = gen_count + GEN_STATEMENTS;
	place.limit = GEN_LOOPS;
	place.calls = 1U;
	gen_first = gen_list(&place, 3U + gen_number(3U));

	/* The source. */
	flow_begin();
	flow_append("fn g(a: u32, b: u32) -> u32 {\n  var x = a; var y = b; var h = 1u;\n");
	gen_print(gen_callee, 1U);
	flow_append("  return h + y;\n}\nfn f(a: u32, b: u32) -> u32 {\n  var x = a; var y = b; var h = 1u;\n");
	gen_print(gen_first, 1U);
	flow_append("  return h + y;\n}\n@compute @workgroup_size(1) fn main() {\n"
		    "  for (var n = 0u; n < %uu; n++) { o[n] = f(i[n], i[n + 1u]); }\n}\n", GEN_RUNS);
}

/* Makes a list of statements and gives its first. */
static int
gen_list(
	const struct gen_place *place,
	uint32_t length)
{
	uint32_t index;
	int first;
	int last;
	int node;

	/* Each statement follows the one before it. */
	first = -1;
	last = -1;
	for (index = 0U; index < length; index++) {
		node = gen_statement(place);
		if (node < 0)
			break;
		if (last < 0)
			first = node;
		else
			gen_nodes[last].next = node;
		last = node;
	}

	/* Succeeded: the list. */
	return first;
}

/* Makes one statement allowed where it stands; -1 when the table is full. */
static int
gen_statement(
	const struct gen_place *place)
{
	struct gen_node *node;
	struct gen_place inside;
	uint32_t kind;
	uint32_t taken;
	int number;

	/* A function that has its statements ends the list. */
	if (gen_count >= gen_limit)
		return -1;
	number = (int)gen_count;
	gen_count++;
	node = &gen_nodes[number];
	memset(node, 0, sizeof(*node));
	node->body = -1;
	node->other = -1;
	node->third = -1;
	node->fourth = -1;
	node->next = -1;

	/* A kind that may stand here; anything else becomes a plain step. */
	kind = gen_number(14U);
	node->k = gen_number(100U);
	if (kind > GEN_CALL)
		kind = GEN_MIX;
	taken = 0U;
	if (kind == GEN_IF && place->depth < GEN_DEPTH)
		taken = 1U;
	if (kind == GEN_SWITCH && place->depth < GEN_DEPTH)
		taken = 1U;
	if (kind >= GEN_FOR && kind <= GEN_LOOP && place->loops < place->limit && place->depth < GEN_DEPTH)
		taken = 1U;
	if (kind == GEN_BREAK && place->breakable != 0U)
		taken = 1U;
	if (kind == GEN_CONTINUE && place->continuable != 0U)
		taken = 1U;
	if (kind == GEN_RETURN && place->returnable != 0U)
		taken = 1U;
	if (kind == GEN_CALL && place->calls != 0U && gen_calls < GEN_CALLS)
		taken = 1U;
	if (kind == GEN_ADD || kind == GEN_MIX || kind == GEN_LOCAL)
		taken = 1U;
	if (taken == 0U)
		kind = GEN_ADD;
	node->kind = (enum gen_kind)kind;
	if (node->kind == GEN_CALL)
		gen_calls++;

	/* The lists under it. */
	inside = *place;
	inside.depth++;
	switch (node->kind) {
	case GEN_IF:
		node->mask = 1U << gen_number(3U);
		node->body = gen_list(&inside, 1U + gen_number(3U));
		if (gen_number(2U) != 0U)
			node->other = gen_list(&inside, 1U + gen_number(3U));
		break;
	case GEN_SWITCH:
		node->where = gen_number(4U);
		inside.breakable = 1U;
		node->body = gen_list(&inside, gen_number(3U));
		node->other = gen_list(&inside, gen_number(3U));
		node->third = gen_list(&inside, gen_number(3U));
		node->fourth = gen_list(&inside, gen_number(3U));
		break;
	case GEN_FOR:
	case GEN_WHILE:
	case GEN_LOOP:
		gen_loop_parts(number, place);
		break;
	case GEN_BREAK:
	case GEN_CONTINUE:
	case GEN_RETURN:
		/* Mostly on a condition, so that what follows is run too. */
		if (gen_number(6U) != 0U)
			node->mask = 1U << gen_number(3U);
		break;
	default:
		break;
	}

	/* Succeeded: the statement. */
	return number;
}

/* Makes the parts of a loop: its turns, its body, and for a loop its continuing block. */
static void
gen_loop_parts(
	int number,
	const struct gen_place *place)
{
	struct gen_node *node;
	struct gen_place inside;
	struct gen_place after;

	/* A counter of its own and a few turns. */
	node = &gen_nodes[number];
	node->counter = gen_counters;
	gen_counters++;
	node->k = 1U + gen_number(3U);
	inside = *place;
	inside.depth++;
	inside.loops++;
	inside.breakable = 1U;
	inside.continuable = 1U;
	node->body = gen_list(&inside, 1U + gen_number(3U));
	if (node->kind != GEN_LOOP)
		return;

	/* The continuing block: nothing that leaves it, and perhaps a break if. */
	after = inside;
	after.breakable = 0U;
	after.continuable = 0U;
	after.returnable = 0U;
	node->other = gen_list(&after, gen_number(3U));
	if (gen_number(3U) == 0U)
		node->until = 1U + gen_number(3U);
}

/* Writes a list of statements. */
static void
gen_print(
	int first,
	uint32_t indent)
{
	int node;

	/* One after another. */
	for (node = first; node >= 0; node = gen_nodes[node].next)
		gen_print_one(node, indent);
}

/* Writes one statement. */
static void
gen_print_one(
	int number,
	uint32_t indent)
{
	const struct gen_node *node;
	const char *values[4];
	uint32_t counter;
	uint32_t clause;
	int list;

	/* Each kind as WGSL. */
	node = &gen_nodes[number];
	counter = node->counter;
	switch (node->kind) {
	case GEN_ADD:
		flow_append("h = h * 31u + %uu;\n", node->k);
		break;
	case GEN_MIX:
		flow_append("h ^= x + %uu; x += h >> 3u; y = y + x;\n", node->k);
		break;
	case GEN_LOCAL:
		flow_append("{ var z: u32; z += x & %uu; h += z; }\n", node->k);
		break;
	case GEN_IF:
		flow_append("if ((h + x) & %uu) == 0u {\n", node->mask);
		gen_print(node->body, indent + 1U);
		flow_append("} else {\n");
		gen_print(node->other, indent + 1U);
		flow_append("}\n");
		break;
	case GEN_FOR:
		flow_append("for (var c%u = 0u; c%u < %uu; c%u++) {\nh += c%u;\n", counter, counter, node->k, counter, counter);
		gen_print(node->body, indent + 1U);
		flow_append("}\n");
		break;
	case GEN_WHILE:
		flow_append("{ var c%u = 0u; while c%u < %uu {\nc%u++; h += c%u;\n", counter, counter, node->k, counter, counter);
		gen_print(node->body, indent + 1U);
		flow_append("} }\n");
		break;
	case GEN_LOOP:
		flow_append("{ var c%u = 0u; loop {\nif c%u >= %uu { break; }\nh += c%u;\n", counter, counter, node->k, counter);
		gen_print(node->body, indent + 1U);
		flow_append("continuing {\nc%u++;\n", counter);
		gen_print(node->other, indent + 1U);
		if (node->until != 0U)
			flow_append("break if c%u >= %uu;\n", counter, node->until);
		flow_append("} } }\n");
		break;
	case GEN_SWITCH:
		/* The values 0 to 3 in clauses of their own; the default sits at one of them, 4 falling to it. */
		values[0] = "0u";
		values[1] = "1u";
		values[2] = "2u";
		values[3] = "3u";
		flow_append("switch (h + x) %% 5u {\n");
		for (clause = 0U; clause < 4U; clause++) {
			list = node->body;
			if (clause == 1U)
				list = node->other;
			if (clause == 2U)
				list = node->third;
			if (clause == 3U)
				list = node->fourth;
			if (clause == node->where)
				flow_append("case %s, default: {\n", values[clause]);
			else
				flow_append("case %s: {\n", values[clause]);
			gen_print(list, indent + 1U);
			flow_append("}\n");
		}
		flow_append("}\n");
		break;
	case GEN_BREAK:
		gen_print_condition(node);
		flow_append("break; }\n");
		break;
	case GEN_CONTINUE:
		gen_print_condition(node);
		flow_append("continue; }\n");
		break;
	case GEN_RETURN:
		gen_print_condition(node);
		flow_append("return h + %uu; }\n", node->k);
		break;
	case GEN_CALL:
		flow_append("h += g(h, %uu);\n", node->k);
		break;
	default:
		break;
	}
}

/* Opens the block a break, continue or return stands in: an if, or a plain block. */
static void
gen_print_condition(
	const struct gen_node *node)
{
	/* A mask of 0 is always. */
	if (node->mask == 0U) {
		flow_append("{ ");
		return;
	}
	flow_append("if (h & %uu) != 0u { ", node->mask);
}

/* Runs a list of statements as the source says, until one does not go on. */
static enum gen_way
gen_run(
	int first,
	struct gen_state *state)
{
	enum gen_way way;
	int node;

	/* One after another. */
	for (node = first; node >= 0; node = gen_nodes[node].next) {
		way = gen_run_one(node, state);
		if (way != GEN_NEXT)
			return way;
	}

	/* Succeeded: the list goes on. */
	return GEN_NEXT;
}

/* Runs one statement. */
static enum gen_way
gen_run_one(
	int number,
	struct gen_state *state)
{
	const struct gen_node *node;
	enum gen_way way;
	uint32_t clause;
	uint32_t chosen;
	int list;

	/* Each kind as WGSL says. */
	node = &gen_nodes[number];
	switch (node->kind) {
	case GEN_ADD:
		state->h = state->h * 31U + node->k;
		break;
	case GEN_MIX:
		state->h ^= state->x + node->k;
		state->x += state->h >> 3;
		state->y = state->y + state->x;
		break;
	case GEN_LOCAL:
		state->h += state->x & node->k;
		break;
	case GEN_IF:
		if (((state->h + state->x) & node->mask) == 0U) {
			way = gen_run(node->body, state);
			return way;
		}
		way = gen_run(node->other, state);
		return way;
	case GEN_FOR:
	case GEN_WHILE:
	case GEN_LOOP:
		way = gen_run_loop(number, state);
		return way;
	case GEN_SWITCH:
		chosen = (state->h + state->x) % 5U;
		if (chosen == 4U)
			chosen = node->where;
		clause = chosen;
		list = node->body;
		if (clause == 1U)
			list = node->other;
		if (clause == 2U)
			list = node->third;
		if (clause == 3U)
			list = node->fourth;
		way = gen_run(list, state);
		if (way == GEN_BROKE)
			return GEN_NEXT;
		return way;
	case GEN_BREAK:
		if (node->mask == 0U || (state->h & node->mask) != 0U)
			return GEN_BROKE;
		break;
	case GEN_CONTINUE:
		if (node->mask == 0U || (state->h & node->mask) != 0U)
			return GEN_CONTINUED;
		break;
	case GEN_RETURN:
		if (node->mask == 0U || (state->h & node->mask) != 0U) {
			state->result = state->h + node->k;
			return GEN_RETURNED;
		}
		break;
	case GEN_CALL:
		state->h += gen_call(state->h, node->k, gen_callee);
		break;
	default:
		break;
	}

	/* Succeeded: the statement goes on. */
	return GEN_NEXT;
}

/* Runs a loop: the condition or the break at the top, the body, then the continuing statements. */
static enum gen_way
gen_run_loop(
	int number,
	struct gen_state *state)
{
	const struct gen_node *node;
	enum gen_way way;
	uint32_t *counter;

	/* Each turn until the count is reached or a statement leaves. */
	node = &gen_nodes[number];
	counter = &state->counters[node->counter];
	*counter = 0U;
	while (*counter < node->k) {
		if (node->kind == GEN_WHILE)
			*counter += 1U;
		state->h += *counter;
		way = gen_run(node->body, state);
		if (way == GEN_BROKE)
			break;
		if (way == GEN_RETURNED)
			return way;

		/* The end of the turn: the for's update, or the continuing block and its break if. */
		if (node->kind == GEN_WHILE)
			continue;
		*counter += 1U;
		if (node->kind != GEN_LOOP)
			continue;
		way = gen_run(node->other, state);
		if (node->until != 0U && *counter >= node->until)
			break;
	}

	/* Succeeded: the loop goes on. */
	return GEN_NEXT;
}

/* Runs a generated function with its two arguments. */
static uint32_t
gen_call(
	uint32_t a,
	uint32_t b,
	int body)
{
	struct gen_state *state;
	enum gen_way way;
	uint32_t result;

	/* A state of its own, for the callee runs inside the caller. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return 0U;
	state->x = a;
	state->y = b;
	state->h = 1U;
	way = gen_run(body, state);
	result = state->h + state->y;
	if (way == GEN_RETURNED)
		result = state->result;
	free(state);

	/* Succeeded: what the function gives. */
	return result;
}

/* Translates "main" of a source once, without failing its allocations, and checks its chains; 1 when translated. */
static int
flow_translate(
	const char *name,
	const char *source,
	struct wgsl_emitted *emitted)
{
	const struct wgsl_entry *entries;
	const struct wgsl_resource *resources;
	struct wgsl_binding bindings[8];
	struct wgsl_emit_request request;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	const char *why;
	const char *unheld;
	size_t index;
	int status;

	/* The three steps before the translation. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	memset(&error, 0, sizeof(error));
	memset(emitted, 0, sizeof(*emitted));
	why = NULL;
	status = wgsl_module_read(source, strlen(source), &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);
	why = error.text;

	/* The first entry point, each resource where its attributes put it. */
	if (status == 0) {
		entries = validated->entries.items;
		resources = validated->resources.items;
		for (index = 0U; index < validated->resources.count && index < 8U; index++) {
			bindings[index].variable = resources[index].variable;
			bindings[index].sampler = 0U;
			bindings[index].set = resources[index].group;
			bindings[index].binding = resources[index].binding;
		}
		memset(&request, 0, sizeof(request));
		request.validated = validated;
		request.entry = &entries[0];
		request.bindings = bindings;
		request.binding_count = (uint32_t)validated->resources.count;
		status = wgsl_emit(&request, emitted, &why);
	}
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
	emit_check(name, status == 0, why != NULL ? why : "not translated");
	if (status != 0)
		return 0;

	/* Every index held below a bound. */
	unheld = emit_chain_check(emitted->words, emitted->count);
	if (unheld != NULL) {
		emit_check(name, 0, unheld);
		wgsl_emitted_release(emitted);
		return 0;
	}

	/* Succeeded: the module. */
	return 1;
}

/* Runs a module once over the two buffers and compares the output words. */
static void
flow_run_words(
	const char *name,
	const struct wgsl_emitted *emitted,
	const uint32_t *input,
	uint32_t input_words,
	const uint32_t *expected,
	uint32_t words)
{
	struct emit_resource resources[2];
	uint32_t groups[3];
	uint32_t copy[8];
	uint32_t output[8];
	int complaints;
	int status;
	uint32_t index;
	char detail[FLOW_TEXT];

	/* The input at binding 0 and the output at binding 1. */
	memcpy(copy, input, (size_t)input_words * sizeof(*copy));
	memset(output, 0, sizeof(output));
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].binding = 0U;
	resources[0].data = copy;
	resources[0].size = (size_t)input_words * sizeof(*copy);
	resources[1].kind = EMIT_STORAGE;
	resources[1].binding = 1U;
	resources[1].data = output;
	resources[1].size = (size_t)words * sizeof(*output);
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted->words, emitted->count, resources, 2U, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");

	/* Each word as expected. */
	for (index = 0U; status == 0 && index < words; index++) {
		if (output[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, output[index], expected[index]);
		emit_check(name, 0, detail);
		printf("%s\n", flow_text);
		break;
	}
}
