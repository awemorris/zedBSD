/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the scopes of frame slots, run in the interpreter.
 *
 * Each case is a whole program that fills every object with a pattern of its
 * own and reads it back while it is still alive; main returns 0 when no
 * pattern was disturbed, or the number of the check that failed.  An object
 * that shares its bytes with another one that is alive at the same time
 * therefore makes the case fail.  The cases run on x86_64, arm64 and
 * riscv64 three times: without the pass, with the front end's IR sharing its
 * slots as it is, and after the optimizer and the inliner.
 *
 * Other tests read the module: the functions whose slots do share, and the
 * one that calls setjmp, which may not.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/* The functions every case fills and checks its objects with. */
static const char *const helpers[] = {
	"static void fill(unsigned char *p, int n, int v) { int i; for (i = 0; i < n; i++) p[i] = (unsigned char)(v + i); }\n",
	"static int check(const unsigned char *p, int n, int v) { int i; for (i = 0; i < n; i++) { if (p[i] != (unsigned char)(v + i)) return 1; } return 0; }\n",
	NULL
};

/*
 * One program: its source after the helpers.
 */
struct scope_case {
	const char *name;
	const char *const *lines;	/* the source after the helpers, ending with NULL */
};

/* The targets every case runs on. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

/* The program of "siblings and nesting". */
static const char *const lines_siblings_and_nesting[] = {
	"int main(void) {\n",
	"	unsigned char keep[24]; fill(keep, 24, 90);\n",
	"	{ unsigned char a[64]; fill(a, 64, 1); if (check(a, 64, 1)) return 1; }\n",
	"	{ unsigned char b[48]; fill(b, 48, 2); if (check(b, 48, 2)) return 2; }\n",
	"	{ unsigned char a[40]; fill(a, 40, 3);\n",
	"	  { unsigned char b[40]; fill(b, 40, 4);\n",
	"	    { unsigned char c[8]; fill(c, 8, 5); if (check(a, 40, 3) || check(b, 40, 4) || check(c, 8, 5)) return 3; }\n",
	"	    if (check(a, 40, 3) || check(b, 40, 4)) return 4; }\n",
	"	  { unsigned char d[56]; fill(d, 56, 6); if (check(a, 40, 3) || check(d, 56, 6)) return 5; } }\n",
	"	return check(keep, 24, 90) ? 6 : 0;\n",
	"}\n",
	NULL
};

/* The program of "loop and switch". */
static const char *const lines_loop_and_switch[] = {
	"static int pick(int k) {\n",
	"	switch (k) { unsigned char s[16]; case 1: fill(s, 16, 7);\n",
	"		{ unsigned char t[16]; fill(t, 16, 9); if (check(s, 16, 7) || check(t, 16, 9)) return 1; }\n",
	"		return check(s, 16, 7);\n",
	"	default: { unsigned char u[32]; fill(u, 32, k); fill(s, 16, 3); return check(u, 32, k) || check(s, 16, 3); } }\n",
	"}\n",
	"int main(void) {\n",
	"	int i;\n",
	"	for (i = 0; i < 4; i++) {\n",
	"		unsigned char x[32]; fill(x, 32, i);\n",
	"		{ unsigned char y[32]; fill(y, 32, 100 + i); if (check(x, 32, i) || check(y, 32, 100 + i)) return 1; }\n",
	"		if (check(x, 32, i)) return 2;\n",
	"	}\n",
	"	if (pick(1) || pick(2)) return 3;\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/* The program of "goto into and out of a block". */
static const char *const lines_goto_into_and_out_of_a_block[] = {
	"int main(void) {\n",
	"	unsigned char c[24]; fill(c, 24, 11);\n",
	"	{ unsigned char a[24]; fill(a, 24, 1); if (check(a, 24, 1)) return 1; goto inside; }\n",
	"	{ unsigned char b[24];\n",
	"	inside:\n",
	"	  fill(b, 24, 2); if (check(b, 24, 2) || check(c, 24, 11)) return 2; goto out; }\n",
	"out:\n",
	"	return check(c, 24, 11) ? 3 : 0;\n",
	"}\n",
	NULL
};

/* The program of "statement expression values". */
static const char *const lines_statement_expression_values[] = {
	"struct s { unsigned char c[48]; };\n",
	"static int both(struct s a, struct s b) { return check(a.c, 48, 5) || check(b.c, 48, 6); }\n",
	"static int pointers(const unsigned char *a, const unsigned char *b) { return check(a, 48, 5) || check(b, 48, 6); }\n",
	"int main(void) {\n",
	"	struct s v;\n",
	"	if (both(({ struct s t; fill(t.c, 48, 5); t; }), ({ struct s u; fill(u.c, 48, 6); u; }))) return 1;\n",
	"	if (pointers(({ struct s t; fill(t.c, 48, 5); t; }).c, ({ struct s u; fill(u.c, 48, 6); u; }).c)) return 4;\n",
	"	v = ({ struct s t; fill(t.c, 48, 8); t; });\n",
	"	{ unsigned char w[96]; fill(w, 96, 13); if (check(v.c, 48, 8) || check(w, 96, 13)) return 2; }\n",
	"	{ int i = ({ struct s t; fill(t.c, 48, 9); ({ struct s q; fill(q.c, 48, 21); check(q.c, 48, 21) || check(t.c, 48, 9); }); }); if (i) return 3; }\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/* The program of "calls that return structures". */
static const char *const lines_calls_that_return_structures[] = {
	"struct s { unsigned char c[40]; };\n",
	"static struct s g(int v) { struct s r; fill(r.c, 40, v); return r; }\n",
	"static int f(struct s a, struct s b) { return check(a.c, 40, 30) || check(b.c, 40, 60); }\n",
	"int main(void) {\n",
	"	if (f(g(30), g(60))) return 1;\n",
	"	{ struct s x = g(1); struct s y = g(2); if (check(x.c, 40, 1) || check(y.c, 40, 2)) return 2; }\n",
	"	{ struct s x = g(3); if (f(g(30), g(60)) || check(x.c, 40, 3)) return 3; }\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/* The program of "compound literals live as long as their block". */
static const char *const lines_compound_literals_live_as_long_as_their_block[] = {
	"struct s { unsigned char c[32]; };\n",
	"int main(void) {\n",
	"	unsigned char *p = (unsigned char[32]){0};\n",
	"	struct s *q;\n",
	"	fill(p, 32, 15);\n",
	"	q = &(struct s){{0}};\n",
	"	fill(q->c, 32, 16);\n",
	"	{ unsigned char z[64]; fill(z, 64, 17); if (check(z, 64, 17)) return 1; }\n",
	"	{ struct s other = {{0}}; fill(other.c, 32, 18); if (check(other.c, 32, 18)) return 2; }\n",
	"	return (check(p, 32, 15) || check(q->c, 32, 16)) ? 3 : 0;\n",
	"}\n",
	NULL
};

/* The program of "copies of one callee at two calls". */
static const char *const lines_copies_of_one_callee_at_two_calls[] = {
	"static __attribute__((always_inline)) inline int work(int v) {\n",
	"	unsigned char buf[64]; fill(buf, 64, v);\n",
	"	{ unsigned char more[16]; fill(more, 16, v + 1); if (check(buf, 64, v) || check(more, 16, v + 1)) return 1; }\n",
	"	return check(buf, 64, v);\n",
	"}\n",
	"static __attribute__((always_inline)) inline int use(unsigned char *p, int v) {\n",
	"	unsigned char own[64]; fill(own, 64, v); if (check(p, 64, 3)) return 1; return check(own, 64, v);\n",
	"}\n",
	"int main(void) {\n",
	"	{ unsigned char keep[64]; fill(keep, 64, 3);\n",
	"	  if (work(4) || work(5) || check(keep, 64, 3)) return 1;\n",
	"	  if (use(keep, 70) || use(keep, 80) || check(keep, 64, 3)) return 2;\n",
	"	  { unsigned char deep[64]; fill(deep, 64, 40); if (work(6) || check(deep, 64, 40) || check(keep, 64, 3)) return 3; } }\n",
	"	{ unsigned char other[80]; fill(other, 80, 50); if (work(7) || check(other, 80, 50)) return 4; }\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/* The program of "arrays of variable length". */
static const char *const lines_arrays_of_variable_length[] = {
	"int main(void) {\n",
	"	int n = 20;\n",
	"	{ unsigned char v[n]; fill(v, n, 1);\n",
	"	  { unsigned char w[n]; fill(w, n, 2); if (check(v, n, 1) || check(w, n, 2)) return 1; }\n",
	"	  { unsigned char x[64]; fill(x, 64, 3); if (check(v, n, 1) || check(x, 64, 3)) return 2; }\n",
	"	  if (check(v, n, 1)) return 3; }\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/* The program of "large alignment and for declarations". */
static const char *const lines_large_alignment_and_for_declarations[] = {
	"struct s { unsigned char c[24]; };\n",
	"static struct s g(int v) { struct s r; fill(r.c, 24, v); return r; }\n",
	"int main(void) {\n",
	"	int i = 0;\n",
	"	{ _Alignas(16) unsigned char a[64]; unsigned char small[3]; fill(a, 64, 1); fill(small, 3, 2);\n",
	"	  if ((unsigned long)a % 16 != 0 || check(a, 64, 1) || check(small, 3, 2)) return 1; }\n",
	"	{ unsigned char b[3]; _Alignas(16) unsigned char c[32]; fill(b, 3, 3); fill(c, 32, 4);\n",
	"	  if ((unsigned long)c % 16 != 0 || check(b, 3, 3) || check(c, 32, 4)) return 2; }\n",
	"	for (struct s s = g(5); i < 2; i++) { struct s t = g(6); if (check(s.c, 24, 5) || check(t.c, 24, 6)) return 3; }\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/*
 * The program of "temporaries of one full expression": the left operand of a
 * comma and the operand of a cast to void end no lifetime, so the pointer into
 * the first temporary still holds its bytes when the second one is made (C11
 * 6.2.4p8).
 */
static const char *const lines_temporaries_of_one_full_expression[] = {
	"struct s { unsigned char c[40]; };\n",
	"static struct s f(int v) { struct s r; fill(r.c, 40, v); return r; }\n",
	"static int two(const unsigned char *a, const unsigned char *b, int x, int y) { return check(a, 40, x) || check(b, 40, y); }\n",
	"int main(void) {\n",
	"	const unsigned char *p;\n",
	"	const unsigned char *q;\n",
	"	int k;\n",
	"	k = (p = f(5).c, (void)f(6), check(p, 40, 5));\n",
	"	if (k) return 1;\n",
	"	k = ((p = f(1).c, 1) + (q = f(2).c, 1), two(p, q, 1, 2));\n",
	"	if (k) return 2;\n",
	"	(void)(p = f(3).c), (void)(q = f(4).c), k = two(p, q, 3, 4);\n",
	"	return k ? 3 : 0;\n",
	"}\n",
	NULL
};

/*
 * The program of "values of statement expressions from calls": the member of
 * the structure a statement expression yields outlives its block, so a later
 * block or call of the same full expression must not take its bytes.
 */
static const char *const lines_values_of_statement_expressions_from_calls[] = {
	"struct s { unsigned char c[40]; };\n",
	"static struct s f(int v) { struct s r; fill(r.c, 40, v); return r; }\n",
	"static int two(const unsigned char *a, const unsigned char *b, int x, int y) { return check(a, 40, x) || check(b, 40, y); }\n",
	"int main(void) {\n",
	"	int i = 3;\n",
	"	if (two(({ f(1); }).c, ({ f(2); }).c, 1, 2)) return 1;\n",
	"	if (two(({ f(3); }).c, ({ unsigned char z[80]; fill(z, 80, 100); f(4); }).c, 3, 4)) return 2;\n",
	"	if (two(({ f(5); }).c, f(6).c, 5, 6)) return 3;\n",
	"	if (({ f(7); }).c[i] != 10 || two(({ f(8); }).c, ({ f(9); }).c, 8, 9)) return 4;\n",
	"	return 0;\n",
	"}\n",
	NULL
};

/*
 * The program of "deeply nested inlined calls": five levels, each calling the
 * one below twice from blocks of their own, keep every level's objects apart
 * while a deeper copy runs.
 */
static const char *const lines_deeply_nested_inlined_calls[] = {
	"#define A static __attribute__((always_inline)) inline int\n",
	"A d0(int v) { int r; { unsigned char a[16]; fill(a, 16, v); r = check(a, 16, v); } { unsigned char b[24]; fill(b, 24, v + 1); r |= check(b, 24, v + 1); } return r; }\n",
	"#define D(n, p) A d##n(int v) { unsigned char k[16]; int r; fill(k, 16, v + n); { r = p(v + 2 * n); } { unsigned char m[8]; fill(m, 8, v); r |= p(v + 3 * n); r |= check(m, 8, v); } return r | check(k, 16, v + n); }\n",
	"D(1, d0) D(2, d1) D(3, d2) D(4, d3) D(5, d4)\n",
	"int main(void) { unsigned char keep[32]; fill(keep, 32, 60); if (d5(1) || d5(100) || check(keep, 32, 60)) return 1; return 0; }\n",
	NULL
};

/* The programs. */
static const struct scope_case cases[] = {
	{"siblings and nesting", lines_siblings_and_nesting},
	{"loop and switch", lines_loop_and_switch},
	{"goto into and out of a block", lines_goto_into_and_out_of_a_block},
	{"statement expression values", lines_statement_expression_values},
	{"calls that return structures", lines_calls_that_return_structures},
	{"compound literals live as long as their block", lines_compound_literals_live_as_long_as_their_block},
	{"copies of one callee at two calls", lines_copies_of_one_callee_at_two_calls},
	{"arrays of variable length", lines_arrays_of_variable_length},
	{"large alignment and for declarations", lines_large_alignment_and_for_declarations},
	{"temporaries of one full expression", lines_temporaries_of_one_full_expression},
	{"values of statement expressions from calls", lines_values_of_statement_expressions_from_calls},
	{"deeply nested inlined calls", lines_deeply_nested_inlined_calls}
};

static void join_lines(char *text, size_t size, const char *const *lines);
static int compile_c11(struct fe_test_unit *unit, const char *target, const char *source);
static int run_case(const char *target, const char *source, int mode);
static uint64_t frame_bytes(const struct ir_func *func);
static uint64_t slot_bytes(const struct ir_func *func);
static const struct ir_func *function_named(struct ir_module *module, const char *name);

/* Adds the lines up to NULL to the text, which holds size bytes. */
static void
join_lines(
	char *text,
	size_t size,
	const char *const *lines)
{
	unsigned index;
	size_t length;

	/* A source that does not fit is cut, and then fails to compile. */
	for (index = 0; lines[index] != NULL; index++) {
		length = strlen(text);
		(void)snprintf(text + length, size - length, "%s", lines[index]);
	}
}

/*
 * Translates source as C11: 0 with the unit open, or -1 with it closed.  The
 * test library opens every unit as C90, so the lexer is made again after the
 * standard is set.
 */
static int
compile_c11(
	struct fe_test_unit *unit,
	const char *target,
	const char *source)
{
	int status;

	status = fe_test_open(unit, target, source, 0);
	if (status != 0)
		return -1;

	unit->options.standard = FE_STD_C11;
	unit->pp_options.standard = PP_STD_C11;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
	status = fe_test_compile(unit);
	if (status != 0) {
		fe_test_close(unit);
		return -1;
	}

	/* Succeeded: the module holds the unit. */
	return 0;
}

/*
 * Translates and runs one program: mode 0 without the pass, 1 with the slots
 * of the front end's IR shared, 2 after the optimizer and the inliner with
 * the pass.  Returns main's value, or -1 when the program did not run.
 */
static int
run_case(
	const char *target,
	const char *source,
	int mode)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int value;

	status = compile_c11(&unit, target, source);
	if (status != 0)
		return -1;

	if (mode != 0) {
		unit.module.passes = IR_PASS_SLOT_SHARE;
		ir_opt_run(&unit.module, mode == 2 ? 2 : 0);
		status = ir_verify(&unit.module, &unit.diag);
		if (status != 0) {
			fe_test_close(&unit);
			return -1;
		}
	}

	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	value = -1;
	if (result.status == IR_INTERP_EXIT)
		value = result.exit_code & 255;

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded: what main returned, or -1 for a run that did not end normally. */
	return value;
}

/* Returns the bytes of a function's frame as the pass places its slots. */
static uint64_t
frame_bytes(
	const struct ir_func *func)
{
	static struct ir_frame_object objects[64];
	const struct ir_slot *slot;
	uint32_t index;
	unsigned align;

	for (index = 0; index < func->slots.count && index < 64; index++) {
		slot = ir_slot_at(func, index);
		objects[index].size = slot->size;
		objects[index].align = slot->align;
		objects[index].scope = slot->scope;
	}

	return ir_frame_place(objects, index, func->scopes.items, (uint32_t)func->scopes.count, 0, &align);
}

/* Returns the sum of the sizes of a function's slots. */
static uint64_t
slot_bytes(
	const struct ir_func *func)
{
	uint64_t sum;
	uint32_t index;

	sum = 0;
	for (index = 0; index < func->slots.count; index++)
		sum += ir_slot_at(func, index)->size;

	return sum;
}

/* Returns the body of the function named name, or NULL. */
static const struct ir_func *
function_named(
	struct ir_module *module,
	const char *name)
{
	uint32_t number;

	number = ir_symbol_find(module, name);
	if (number == IR_NONE)
		return NULL;

	return ir_symbol_at(module, number)->func;
}

/* Runs every program in every mode on every target. */
static void
test_cases(void)
{
	static char text[16384];
	unsigned index;
	unsigned target;
	int mode;
	int value;

	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		text[0] = '\0';
		join_lines(text, sizeof(text), helpers);
		join_lines(text, sizeof(text), cases[index].lines);
		for (target = 0; target < 3; target++) {
			for (mode = 0; mode < 3; mode++) {
				value = run_case(target_names[target], text, mode);
				if (value != 0)
					printf("case '%s' on %s in mode %d returned %d\n", cases[index].name, target_names[target], mode, value);

				CHECK_I64(value, 0);
			}
		}
	}
}

/* Checks that blocks beside each other share bytes, and that nothing shares in a function that calls setjmp. */
static void
test_layout(void)
{
	static const char *const lines[] = {
		"void use(unsigned char *p);\n",
		"void two(void) { { unsigned char a[64]; use(a); } { unsigned char b[64]; use(b); } }\n",
		"int setjmp(long *env);\n",
		"long env[64];\n",
		"void jumps(void) { if (setjmp(env)) return; { unsigned char a[64]; use(a); } { unsigned char b[64]; use(b); } }\n",
		"static __attribute__((always_inline)) inline void big(void) { unsigned char c[64]; use(c); }\n",
		"void twice(void) { big(); big(); }\n",
		"void jumps_twice(void) { if (setjmp(env)) return; big(); big(); }\n",
		"struct s { unsigned char c[40]; };\n",
		"struct s make(void);\n",
		"void statements(void) { use(make().c); use(make().c); }\n",
		"void one_statement(void) { (use(make().c), use(make().c)); }\n",
		NULL
	};
	static char text[4096];
	struct fe_test_unit unit;
	const struct ir_func *func;
	uint32_t index;
	int status;

	text[0] = '\0';
	join_lines(text, sizeof(text), lines);
	status = compile_c11(&unit, "x86_64", text);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	unit.module.passes = IR_PASS_SLOT_SHARE;
	ir_opt_run(&unit.module, 2);
	CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);

	/* The two arrays of 64 bytes take the same place. */
	func = function_named(&unit.module, "two");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(slot_bytes(func), 128);
		CHECK_U64(frame_bytes(func), 64);
	}

	/* The temporaries of two expression statements take the same place, those of one do not. */
	func = function_named(&unit.module, "statements");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(slot_bytes(func), 80);
		CHECK_U64(frame_bytes(func), 40);
	}

	func = function_named(&unit.module, "one_statement");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(slot_bytes(func), 80);
		CHECK(frame_bytes(func) >= 80);
	}

	/* A function that calls setjmp has one scope, so every slot has bytes of its own (C11 7.13.2.1). */
	func = function_named(&unit.module, "jumps");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(func->scopes.count, 1);
		CHECK_U64(frame_bytes(func), slot_bytes(func));
	}

	/* The two copies of an inlined callee take the same place. */
	func = function_named(&unit.module, "twice");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(slot_bytes(func), 128);
		CHECK_U64(frame_bytes(func), 64);
	}

	/* The copies in a function that calls setjmp do not. */
	func = function_named(&unit.module, "jumps_twice");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(func->scopes.count, 1);
		for (index = 0; index < func->slots.count; index++)
			CHECK_U64(ir_slot_at(func, index)->scope, 0);
	}

	fe_test_close(&unit);
}

/*
 * Checks that the scopes nothing names do not pile up through levels of
 * inlining: ten levels of eight copies of an empty body leave every function
 * with its root alone, and the named scopes stay.
 */
static void
test_scope_compaction(void)
{
	static const char *const lines[] = {
		"#define W static __attribute__((always_inline)) inline void\n",
		"W e0(void) { { { } } }\n",
		"#define E(n, p) W e##n(void) { p(); p(); p(); p(); p(); p(); p(); p(); }\n",
		"E(1, e0) E(2, e1) E(3, e2) E(4, e3) E(5, e4) E(6, e5) E(7, e6) E(8, e7) E(9, e8) E(10, e9)\n",
		"void (*const kept[])(void) = { e0, e1, e2, e3, e4, e5, e6, e7, e8, e9, e10 };\n",
		"void top(void) { e10(); }\n",
		"void use(unsigned char *p);\n",
		"void three(void) { { { unsigned char a[64]; use(a); } } { { unsigned char b[64]; use(b); } } }\n",
		NULL
	};
	static char text[4096];
	struct fe_test_unit unit;
	const struct ir_func *func;
	char name[8];
	unsigned level;
	int status;

	text[0] = '\0';
	join_lines(text, sizeof(text), lines);
	status = compile_c11(&unit, "x86_64", text);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	unit.module.passes = IR_PASS_SLOT_SHARE;
	ir_opt_run(&unit.module, 2);
	CHECK_I64(ir_verify(&unit.module, &unit.diag), 0);

	for (level = 0; level <= 10; level++) {
		(void)snprintf(name, sizeof(name), "e%u", level);
		func = function_named(&unit.module, name);
		CHECK(func != NULL);
		if (func != NULL)
			CHECK_U64(func->scopes.count, 1);
	}

	func = function_named(&unit.module, "top");
	CHECK(func != NULL);
	if (func != NULL)
		CHECK_U64(func->scopes.count, 1);

	/* The root, the two blocks of the arrays and the two statements that call use; the frame holds one array. */
	func = function_named(&unit.module, "three");
	CHECK(func != NULL);
	if (func != NULL) {
		CHECK_U64(func->scopes.count, 5);
		CHECK_U64(frame_bytes(func), 64);
	}

	fe_test_close(&unit);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	test_cases();
	test_layout();
	test_scope_compaction();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_slot_share");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
