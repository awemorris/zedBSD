/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR generation for statements, functions and globals, run in the interpreter.
 *
 * Each case is a whole program whose main returns the value to check; the
 * program is translated, verified and run in the interpreter, and the exit
 * status (the low eight bits of main's value) is compared with the value
 * worked out by hand from the rules of C90 (the clause is named beside the
 * case).  The cases run on x86_64, arm64 and riscv64.  Some tests also read
 * the generated module: the symbols a translation defines, the switch tables
 * and the discardable marks.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * One program and the exit status of its main.
 */
struct run_case {
	const char *source;
	int status;
};

/* The targets every case runs on. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

static void run_cases(const struct run_case *cases, unsigned count);
static unsigned long count_symbols(const struct ir_module *module, const char *prefix, int defined_only);
static const struct ir_inst *first_inst(const struct ir_func *func, enum ir_op op);
static int compile_status(const char *target, const char *source, unsigned flags, struct fe_test_unit *unit);
static int compile_c99(const char *source, struct fe_test_unit *unit);
static void run_c99(const char *source, int64_t expected);

/*
 * Runs every case on every target and checks the exit status.
 */
static void
run_cases(
	const struct run_case *cases,
	unsigned count)
{
	unsigned index;
	unsigned target;
	int status;
	int result;

	/* Each program is translated and run for each target. */
	for (index = 0;
	     index < count;
	     index++) {
		for (target = 0;
		     target < 3;
		     target++) {
			status = -1;
			result = fe_test_run(target_names[target], cases[index].source, &status, NULL);

			/* A program that did not translate or did not exit normally is a failure; say which. */
			if (result != 0)
				printf("case %u on %s did not run: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(result, 0);

			if (result == 0 && status != cases[index].status)
				printf("case %u on %s: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(status, cases[index].status);
		}
	}
}

/*
 * Counts the symbols of a module whose name starts with prefix, only the defined ones when asked.
 */
static unsigned long
count_symbols(
	const struct ir_module *module,
	const char *prefix,
	int defined_only)
{
	const struct ir_symbol *symbol;
	size_t length;
	size_t index;
	unsigned long count;
	int same;

	/* Walks every symbol in the order they were first mentioned. */
	length = strlen(prefix);
	count = 0;
	for (index = 0;
	     index < module->symbols.count;
	     index++) {
		symbol = ir_symbol_at(module, (uint32_t)index);
		same = strncmp(symbol->name, prefix, length);
		if (same != 0)
			continue;

		if (defined_only != 0 && symbol->defined == 0)
			continue;

		count++;
	}

	/* Succeeded: how many matched. */
	return count;
}

/*
 * Returns the first instruction of op in a function in the order of its blocks, or NULL.
 */
static const struct ir_inst *
first_inst(
	const struct ir_func *func,
	enum ir_op op)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block until one matches. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op == op)
				return inst;
		}
	}

	/* There is none. */
	return NULL;
}

/*
 * Opens source with flags and translates it into unit's module: 0, or -1 after errors; the unit stays open for the caller to read.
 */
static int
compile_status(
	const char *target,
	const char *source,
	unsigned flags,
	struct fe_test_unit *unit)
{
	int status;

	/* Opens the source. */
	status = fe_test_open(unit, target, source, flags);
	if (status != 0)
		return -1;

	/* Translates it. */
	status = fe_test_compile(unit);
	if (status != 0)
		return -1;

	/* Succeeded: the module holds the unit. */
	return 0;
}

/*
 * Opens source as C99 and translates it: 0, or -1 after errors; the unit stays open for the caller to read.
 *
 * The test library opens every unit as C90, so the lexer is made again
 * after the standard is set.
 */
static int
compile_c99(
	const char *source,
	struct fe_test_unit *unit)
{
	int status;

	status = fe_test_open(unit, "x86_64", source, 0);
	if (status != 0)
		return -1;

	unit->options.standard = FE_STD_C99;
	unit->pp_options.standard = PP_STD_C99;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
	status = fe_test_compile(unit);
	if (status != 0)
		return -1;

	/* Succeeded: the module holds the unit. */
	return 0;
}

/*
 * Translates source as C99, runs it in the interpreter and checks the exit status.
 */
static void
run_c99(
	const char *source,
	int64_t expected)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;

	status = compile_c99(source, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		ir_interp_options_init(&options);
		status = ir_interp_run(&unit.module, &options, &result);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(result.status, IR_INTERP_EXIT);
			CHECK_I64(result.exit_code & 255, expected);
			ir_interp_result_free(&result);
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks the if statement (C90 6.6.4.1), including the else that belongs to the nearest if.
 */
static void
test_irgen_if(void)
{
	static const struct run_case cases[] = {
		/* 6.6.4.1: the then arm runs when the condition is not 0, the else arm when it is 0. */
		{"int main(void) { int x = 3; if (x > 2) x = 10; else x = 20; return x; }", 10},
		{"int main(void) { int x = 1; if (x > 2) x = 10; else x = 20; return x; }", 20},
		{"int main(void) { int x = 1; if (x > 2) x = 10; return x; }", 1},
		/* 6.6.4.1: else belongs to the nearest if without an else, so the first else is a == 1 and b == 0. */
		{"int main(void) { int a = 1, b = 0, r = 0; if (a) if (b) r = 1; else r = 2; return r; }", 2},
		{"int main(void) { int a = 0, b = 1, r = 0; if (a) if (b) r = 1; else r = 2; else r = 3; return r; }", 3},
		{"int main(void) { int a = 1, b = 1, r = 0; if (a) if (b) r = 1; else r = 2; else r = 3; return r; }", 1},
		{"int main(void) { int a = 1, b = 0, r = 0; if (a) if (b) r = 1; else r = 2; else r = 3; return r; }", 2},
		/* 6.6.4.1: any scalar controls an if; a pointer and a floating value are true when not zero. */
		{"int main(void) { int x = 5; int *p = &x; if (p) return 1; return 2; }", 1},
		{"int main(void) { int *p = 0; if (p) return 1; return 2; }", 2},
		{"int main(void) { double d = 0.5; if (d) return 1; return 2; }", 1},
		{"int main(void) { double d = 0.0; if (d) return 1; return 2; }", 2},
		{"int main(void) { long l = 0x100000000L; if (l) return 1; return 2; }", 1},
		{"int main(void) { if (0) return 1; return 2; }", 2},
		{"int main(void) { if (1) return 1; return 2; }", 1},
		/* 6.6.3: the empty statement is a statement, so an if may have an empty arm. */
		{"int main(void) { int x = 0; if (x) ; else x = 5; return x; }", 5},
		/* 6.3.13, 6.3.14: the logical operators decide the branch, with the short circuit. */
		{"int main(void) { int i = 0; if (0 && i++) return 9; return i; }", 0},
		{"int main(void) { int i = 0; if (1 || i++) return i; return 9; }", 0},
		{"int main(void) { int a = 2, b = 3; if (a < b && b < 4) return 1; return 2; }", 1},
		{"int main(void) { int a = 2, b = 3; if (!(a < b) || b > 5) return 1; return 2; }", 2},
		{"int main(void) { int a = 0; if (!a) return 1; return 2; }", 1},
		/* 6.6.6.4: both arms may return, and the code after the if is then never reached. */
		{"int f(int x) { if (x) return 1; else return 2; } int main(void) { return f(0) * 10 + f(1); }", 21},
		{"int main(void) { return 3; return 4; }", 3}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks the loops (C90 6.6.5): while, do and for with break and continue.
 */
static void
test_irgen_loops(void)
{
	static const struct run_case cases[] = {
		/* 6.6.5.3: for runs the first clause once, tests before each pass, and runs the step after each; the sum of 1 to 10 is 55. */
		{"int main(void) { int i, t = 0; for (i = 1; i <= 10; i++) t += i; return t; }", 55},
		/* 6.6.5.1, 6.6.6.2: continue goes to the test of a while, so the sum of the even numbers of 1 to 10 is 30. */
		{"int main(void) { int i = 0, t = 0; while (i < 10) { i++; if (i % 2) continue; t += i; } return t; }", 30},
		/* 6.6.5.1: the test comes first, so a false condition never runs the body. */
		{"int main(void) { int x = 0; while (0) { x = 9; } return x; }", 0},
		/* 6.6.5.2: the body of a do runs once before the first test. */
		{"int main(void) { int n = 0; do n++; while (0); return n; }", 1},
		/* 6.6.6.2: continue in a do goes to the test, which sees n == 5 after five passes. */
		{"int main(void) { int n = 0; do { n++; continue; } while (n < 5); return n; }", 5},
		/* 6.6.6.3: break leaves the loop, also one with no test. */
		{"int main(void) { int i; for (i = 0; ; i++) { if (i == 7) break; } return i; }", 7},
		{"int main(void) { int i = 0; while (1) { if (++i == 5) break; } return i; }", 5},
		{"int main(void) { int i = 0; for (;;) { if (++i == 6) return i; } }", 6},
		/* 6.6.5.3: a for with an empty body, and the value of the variable after the loop. */
		{"int main(void) { int i; for (i = 0; i < 5; i++) ; return i; }", 5},
		/* 6.6.6.3: break leaves only the innermost loop: each of the three outer passes counts one inner pass. */
		{"int main(void) { int i, j, t = 0; for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) { if (j == 1) break; t++; } return t; }", 3},
		/* 6.6.6.2: continue in a for runs the step, so i reaches 10 and only 8 and 9 are added. */
		{"int main(void) { int i, t = 0; for (i = 0; i < 10; i++) { if (i < 8) continue; t += i; } return t; }", 17},
		/* 6.3.17: the comma operator in the clauses; the loop ends when i meets j at 5. */
		{"int main(void) { int i, j; for (i = 0, j = 10; i < j; i++, j--) ; return i * 10 + j; }", 55},
		/* 6.5.7: a declaration in a block is initialized at each entry of the block. */
		{"int main(void) { int i, t = 0; for (i = 0; i < 3; i++) { int k = 5; k += i; t += k; } return t; }", 18},
		/* 6.6.6.2: continue goes to the test of a while, which then ends the loop; the pass that continues at i == 5 must not run another. */
		{"int main(void) { int i = 0; while (i < 5) { i++; continue; } return i; }", 5},
		{"int main(void) { int i = 0; do { i++; continue; } while (i < 5); return i; }", 5},
		{"int main(void) { int i, n = 0; for (i = 0; i < 5; i++) { n++; continue; } return n * 10 + i; }", 55},
		/* 6.6.5: loops nest, and a while inside a do keeps its own continue target. */
		{"int main(void) { int n = 0, i, t = 0; do { i = 0; while (i < 3) { i++; if (i == 2) continue; t++; } n++; } while (n < 2); return t; }", 4},
		/* 6.3.2.2, 6.6.5: a loop condition that is a call or a comparison of pointers. */
		{"int main(void) { char s[4]; char *p = s; int n = 0; while (p < s + 3) { p++; n++; } return n; }", 3},
		{"int main(void) { unsigned u = 3; int n = 0; while (u--) n++; return n; }", 3}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks the switch statement (C90 6.6.4.2): fall through, default anywhere, the type of the controlling expression, and the case table.
 */
static void
test_irgen_switch(void)
{
	static const struct run_case cases[] = {
		/* 6.6.4.2: control enters at the matching case and falls through until a break; case 1 gives 10 then 1 more. */
		{"int f(int x) { int r = 0; switch (x) { case 1: r = 10; case 2: r += 1; break; default: r = 99; } return r; } int main(void) { return f(1); }", 11},
		{"int f(int x) { int r = 0; switch (x) { case 1: r = 10; case 2: r += 1; break; default: r = 99; } return r; } int main(void) { return f(2); }", 1},
		{"int f(int x) { int r = 0; switch (x) { case 1: r = 10; case 2: r += 1; break; default: r = 99; } return r; } int main(void) { return f(3); }", 99},
		/* 6.6.4.2: with no default and no match, nothing runs. */
		{"int main(void) { int r = 7; switch (4) { case 1: r = 1; break; case 2: r = 2; break; } return r; }", 7},
		/* 6.6.4.2: the default may come between the cases, and the cases after it still match. */
		{"int f(int x) { int r = 0; switch (x) { case 1: r = 1; break; default: r = 9; break; case 2: r = 2; } return r; } int main(void) { return f(2) * 10 + f(7); }", 29},
		/* 6.6.4.2: negative case values; the case value is converted to the promoted type of the controlling expression. */
		{"int f(int x) { switch (x) { case -1: return 1; case 0: return 2; default: return 3; } } int main(void) { return f(-1) * 100 + f(0) * 10 + f(5); }", 123},
		/* 6.2.1.1: a controlling expression of unsigned char is promoted to int, so case 255 matches 255 and not -1. */
		{"int main(void) { unsigned char c = 255; int r; switch (c) { case 255: r = 1; break; case -1: r = 2; break; default: r = 3; } return r; }", 1},
		{"int main(void) { signed char c = -1; int r; switch (c) { case 255: r = 1; break; case -1: r = 2; break; default: r = 3; } return r; }", 2},
		/* 6.2.1.1: a short is promoted too. */
		{"int main(void) { short s = -2; switch (s) { case -2: return 4; default: return 5; } }", 4},
		/* 6.6.4.2: case values of a 64 bit control keep all 64 bits, so 0 does not match 2^32; the three calls give 4, 5, 6 and 456 is 200 in the low eight bits. */
		{"int f(long v) { int r; switch (v) { case 0x100000000L: r = 4; break; case 0: r = 5; break; default: r = 6; } return r; } int main(void) { return f(0x100000000L) * 100 + f(0) * 10 + f(1); }", 200},
		/* 6.6.4.2: the controlling expression of unsigned int type, with a value above INT_MAX. */
		{"int main(void) { unsigned u = 4000000000u; switch (u) { case 4000000000u: return 1; case 0u: return 2; default: return 3; } }", 1},
		{"int main(void) { int x = -2147483647 - 1; switch (x) { case -2147483647 - 1: return 1; case 0: return 2; default: return 3; } }", 1},
		/* 6.4: the case values are constant expressions; character constants and enumerators are constants; the sum 1 + 20 + 300 + 12 is 333, 77 in the low eight bits. */
		{"enum { A = 3, B }; int f(int x) { switch (x) { case A: return 1; case B: return 2; case 'a': return 3; case 2 * 4 + 1: return 4; } return 0; } int main(void) { return f(3) * 1000 / 1000 + f(4) * 10 + f(97) * 100 + f(9) * 3 + f(5); }", 77},
		/* 6.6.4.2: a switch with sparse values: 64 + 32 + 12 + 4 is 112. */
		{"int f(int x) { switch (x) { case 1: return 1; case 1000: return 2; case 1000000: return 3; default: return 4; } } int main(void) { return f(1) * 64 + f(1000) * 16 + f(1000000) * 4 + f(7); }", 112},
		/* 6.6.4.2: statements in the body before the first label are never executed. */
		{"int main(void) { int r = 5; switch (2) { r = 99; case 2: r += 1; } return r; }", 6},
		{"int main(void) { int x = 3; switch (x) { } return x; }", 3},
		/* 6.6.6.3: break leaves the innermost switch only. */
		{"int main(void) { int r = 0; switch (1) { case 1: switch (2) { case 2: r = 1; break; case 3: r = 2; } r += 10; break; case 2: r = 100; } return r; }", 11},
		/* 6.6.6.2: continue in a switch in a loop goes to the loop's next pass. */
		{"int main(void) { int i, t = 0; for (i = 0; i < 4; i++) { switch (i) { case 1: continue; default: t += 10; } t += 1; } return t; }", 33},
		/* 6.6.4.2: a case label may be on a statement inside a block nested in the body, as Duff's device does. */
		{"int main(void) { int n = 7, t = 0; switch (n % 4) { case 0: do { t++; case 3: t++; case 2: t++; case 1: t++; } while ((n -= 4) > 0); } return t; }", 7},
		/* 6.6.4.2: a return in a case, and code after a switch that every case returns from. */
		{"int f(int x) { switch (x) { case 0: return 1; default: return 2; } return 3; } int main(void) { return f(0) * 10 + f(1); }", 12},
		/* 6.6.4.2: the controlling expression may be a call and is evaluated once. */
		{"int n; int next(void) { return ++n; } int main(void) { switch (next()) { case 1: return n * 10; case 2: return 99; } return 0; }", 10},
		/* 6.6.4.2: a goto out of a switch. */
		{"int main(void) { int r = 0; switch (1) { case 1: goto out; case 2: r = 5; } out: return r + 3; }", 3}
	};
	static const char table_source[] =
	    "int f(int x) { switch (x) { case -1: return 1; case 7: return 2; case 0: return 3; default: return 4; } }\n"
	    "int g(long v) { switch (v) { case -1L: return 1; case 5L: return 2; } return 3; }\n"
	    "int h(unsigned char c) { switch (c) { case 200: return 1; case 10: return 2; } return 3; }\n";
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_inst *inst;
	uint32_t number;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* IR: the case table holds each value as the bits of the type's width, in rising order: for int the case -1 is 0xffffffff after 0 and 7. */
	status = compile_status("x86_64", table_source, 0, &unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	number = ir_symbol_find(&unit.module, "f");
	CHECK(number != IR_NONE);
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->type, IR_I32);
		CHECK_U64(inst->switch_table->case_count, 3);
		CHECK_U64(inst->switch_table->cases[0].value, 0);
		CHECK_U64(inst->switch_table->cases[1].value, 7);
		CHECK_U64(inst->switch_table->cases[2].value, 0xffffffffU);
	}

	/* IR: for long the case -1L is all 64 bits. */
	number = ir_symbol_find(&unit.module, "g");
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->type, IR_I64);
		CHECK_U64(inst->switch_table->case_count, 2);
		CHECK_U64(inst->switch_table->cases[0].value, 5);
		CHECK_U64(inst->switch_table->cases[1].value, 0xffffffffffffffffUL);
	}

	/* IR: an unsigned char control is promoted to int, so the switch is on I32 with the values 10 and 200. */
	number = ir_symbol_find(&unit.module, "h");
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->type, IR_I32);
		CHECK_U64(inst->switch_table->cases[0].value, 10);
		CHECK_U64(inst->switch_table->cases[1].value, 200);
	}

	fe_test_close(&unit);
}

/*
 * One translation unit with the errors and the warnings it gives, and a text one of them contains (NULL for none).
 */
struct diagnostic_case {
	const char *source;
	unsigned long errors;
	unsigned long warnings;
	const char *text;
};

/*
 * Checks the diagnostics of range cases, case LOW ... HIGH (GNU).
 */
static void
test_irgen_case_range_diagnostics(void)
{
	static const struct diagnostic_case cases[] = {
		{"int f(int x) { switch (x) { case 1 ... 5: return 1; case 7: return 2; } return 0; }", 0, 0, NULL},
		{"int f(int x) { switch (x) { case 1 ... 5: return 1; case 5: return 2; } return 0; }", 1, 0, "duplicate case value"},
		{"int f(int x) { switch (x) { case 5: return 1; case 1 ... 9: return 2; } return 0; }", 1, 0, "duplicate case value"},
		{"int f(int x) { switch (x) { case 1 ... 5: return 1; case 3 ... 9: return 2; } return 0; }", 1, 0, "duplicate case value"},
		/* Every case inside a range repeats it. */
		{"int f(int x) { switch (x) { case 1 ... 9: return 1; case 5: return 2; case 7: return 3; } return 0; }", 2, 0, "duplicate case value"},
		/* Signed values are ordered as signed: -5 ... 5 holds 0 and -5, not 6. */
		{"int f(int x) { switch (x) { case -5 ... 5: return 1; case 0: return 2; case 6: return 3; } return 0; }", 1, 0, "duplicate case value"},
		/* An empty range has no value, so it repeats nothing. */
		{"int f(int x) { switch (x) { case 5 ... 1: return 1; case 3: return 2; } return 0; }", 0, 1, "empty case range"},
		{"int f(int x) { switch (x) { case 5 ... 5: return 1; case 1 ? 2 : 3 ... 4: return 2; } return 0; }", 0, 0, NULL},
		/* The values are converted to the controlling type first, so -1 is the largest unsigned value. */
		{"int f(unsigned x) { switch (x) { case -1 ... 5: return 1; } return 0; }", 0, 1, "empty case range"},
		{"int f(unsigned x) { switch (x) { case -5 ... -1: return 1; } return 0; }", 0, 0, NULL},
		{"int f(int x) { switch (x) { case 0 ... 0x7fffffffffffffffL: return 1; } return 0; }", 0, 2, "empty case range"},
		{"int f(int x) { switch (x) { case (-2147483647 - 1) ... 2147483647: return 1; default: return 2; } }", 0, 0, NULL},
		{"int f(int x, int y) { switch (x) { case 1 ... y: return 1; } return 0; }", 1, 0, NULL},
		{"int f(int x) { switch (x) { case 1.5 ... 5: return 1; } return 0; }", 1, 0, NULL},
		{"void f(void) { case 1 ... 2: return; }", 1, 0, "not inside a switch"}
	};
	static const char *const broken[] = {
		/* Without spaces the text is one preprocessing number (6.4.8). */
		"int f(int x) { switch (x) { case 1...5: return 1; } return 0; }",
		"int f(int x) { switch (x) { case 1 ... 3 ... 5: return 1; } return 0; }"
	};
	static const char range_source[] = "int f(int x) { switch (x) { case 1 ... 5: return 1; case 7 ... 8: return 2; } return 0; }";
	struct fe_test_unit unit;
	const struct fe_stmt *body;
	struct zc_buf dump;
	unsigned index;
	unsigned long errors;
	int found;
	int status;

	/* Each source gives its errors and warnings. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		status = compile_c99(cases[index].source, &unit);
		errors = fe_test_error_count(&unit);
		if (errors != cases[index].errors || unit.diag.warning_count != cases[index].warnings)
			printf("range case %u: %s\n", index, cases[index].source);

		CHECK_U64(errors, cases[index].errors);
		CHECK_U64(unit.diag.warning_count, cases[index].warnings);
		if (cases[index].text != NULL) {
			found = fe_test_diag_contains(&unit, cases[index].text);
			CHECK(found != 0);
		}

		fe_test_close(&unit);
	}

	/* Each of these gives an error. */
	for (index = 0;
	     index < sizeof(broken) / sizeof(broken[0]);
	     index++) {
		status = compile_c99(broken[index], &unit);
		CHECK_I64(status, -1);
		fe_test_close(&unit);
	}

	/* A range case is a GNU extension: -pedantic warns once, and -pedantic-errors makes each an error. */
	status = fe_test_open(&unit, "x86_64", range_source, FE_TEST_PEDANTIC);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_compile(&unit);
		errors = fe_test_error_count(&unit);
		CHECK_U64(errors, 0);
		CHECK_U64(unit.diag.warning_count, 1);
	}

	fe_test_close(&unit);

	status = fe_test_open(&unit, "x86_64", range_source, 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.options.pedantic_errors = 1;
		fe_test_compile(&unit);
		errors = fe_test_error_count(&unit);
		CHECK_U64(errors, 2);
	}

	fe_test_close(&unit);

	/* The dump writes both ends. */
	status = fe_test_open(&unit, "x86_64", range_source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = fe_test_parse(&unit);
		CHECK_I64(status, 0);
		body = fe_test_function_body(&unit, "f");
		CHECK(body != NULL);
		if (body != NULL) {
			zc_buf_init(&dump);
			fe_stmt_dump(body, &dump);
			zc_buf_putc(&dump, '\0');
			CHECK(strstr((const char *)dump.data, "(case-range ") != NULL);
			zc_buf_free(&dump);
		}
	}

	fe_test_close(&unit);
}

/*
 * Runs range cases, and checks the switch table they make.
 */
static void
test_irgen_case_ranges(void)
{
	static const struct run_case cases[] = {
		/* Short ranges and long ones, at both ends and just outside: all 12 answers are right. */
		{"int f(int x) { switch (x) { case 10 ... 20: return 1; case 1000 ... 5000: return 2; case -3 ... -1: return 3; default: return 4; } }\n"
		 "int main(void) { return (f(9) == 4) + (f(10) == 1) + (f(20) == 1) + (f(21) == 4) + (f(999) == 4) + (f(1000) == 2) +\n"
		 "    (f(5000) == 2) + (f(5001) == 4) + (f(-4) == 4) + (f(-3) == 3) + (f(-1) == 3) + (f(0) == 4); }", 12},
		/* A long range across zero, and one in the upper half of unsigned. */
		{"int f(int x) { switch (x) { case -1000 ... 1000: return 1; } return 0; }\n"
		 "int g(unsigned x) { switch (x) { case 0x80000000u ... 0xffffffffu: return 1; } return 0; }\n"
		 "int main(void) { return (f(-1001) == 0) + (f(-1000) == 1) + (f(0) == 1) + (f(1000) == 1) + (f(1001) == 0) +\n"
		 "    (g(0x7fffffffu) == 0) + (g(0x80000000u) == 1) + (g(0xffffffffu) == 1) + (g(0) == 0); }", 9},
		/* A long range of a 64 bit control. */
		{"int f(long v) { switch (v) { case 0x100000000L ... 0x200000000L: return 1; default: return 0; } }\n"
		 "int main(void) { return (f(0xffffffffL) == 0) + (f(0x100000000L) == 1) + (f(0x200000000L) == 1) + (f(0x200000001L) == 0) + (f(0) == 0); }", 5},
		/* The whole range of int never reaches the default. */
		{"int f(int x) { switch (x) { case (-2147483647 - 1) ... 2147483647: return 1; default: return 2; } }\n"
		 "int main(void) { return (f(-2147483647 - 1) == 1) + (f(0) == 1) + (f(2147483647) == 1); }", 3},
		/* Five ranges of 256 values are more rows than the table takes, so the last one is compared. */
		{"int f(int x) { switch (x) { case 0 ... 255: return 1; case 1000 ... 1255: return 2; case 2000 ... 2255: return 3; case 3000 ... 3255: return 4; case 4000 ... 4255: return 5; } return 9; }\n"
		 "int main(void) { return (f(0) == 1) + (f(255) == 1) + (f(256) == 9) + (f(3255) == 4) + (f(3999) == 9) + (f(4000) == 5) + (f(4255) == 5) + (f(4256) == 9); }", 8},
		/* The code of the case before falls into a range, and into an empty range that no value reaches. */
		{"int f(int x) { int r = 0; switch (x) { case 1: r += 1; case 1000 ... 2000: r += 10; break; case 5: r += 100; case 9 ... 7: r += 2; break; default: r = 50; } return r; }\n"
		 "int main(void) { return (f(1) == 11) + (f(1500) == 10) + (f(5) == 102) + (f(8) == 50) + (f(7) == 50); }", 5},
		/* The default before a long range still takes the values outside it. */
		{"int f(int x) { switch (x) { default: return 1; case 100 ... 900: return 2; } } int main(void) { return f(99) * 100 + f(500) * 10 + f(901); }", 121},
		/* The controlling expression is evaluated once. */
		{"int n; int next(void) { return ++n + 500; } int main(void) { switch (next()) { case 0 ... 400: return 9; case 401 ... 1000: return n * 10; } return 0; }", 10}
	};
	static const char table_source[] =
	    "int f(int x) { switch (x) { case -2 ... 1: return 1; } return 2; }\n"
	    "int g(int x) { switch (x) { case 0 ... 255: return 1; } return 2; }\n"
	    "int h(int x) { switch (x) { case 0 ... 256: return 1; } return 2; }\n";
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_inst *inst;
	uint32_t number;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	status = compile_status("x86_64", table_source, 0, &unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	/* IR: a short range is a row for each value, in unsigned order, all to the one block. */
	number = ir_symbol_find(&unit.module, "f");
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_U64(inst->switch_table->case_count, 4);
		CHECK_U64(inst->switch_table->cases[0].value, 0);
		CHECK_U64(inst->switch_table->cases[1].value, 1);
		CHECK_U64(inst->switch_table->cases[2].value, 0xfffffffeU);
		CHECK_U64(inst->switch_table->cases[3].value, 0xffffffffU);
		CHECK_U64(inst->switch_table->cases[0].block, inst->switch_table->cases[3].block);
	}

	/* IR: 256 values are rows, 257 are compared. */
	number = ir_symbol_find(&unit.module, "g");
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL)
		CHECK_U64(inst->switch_table->case_count, 256);

	number = ir_symbol_find(&unit.module, "h");
	symbol = ir_symbol_at(&unit.module, number);
	inst = first_inst(symbol->func, IR_SWITCH);
	CHECK(inst != NULL);
	if (inst != NULL)
		CHECK_U64(inst->switch_table->case_count, 0);

	fe_test_close(&unit);
}

/*
 * Checks goto and labels (C90 6.6.1, 6.6.6.1): backward and forward jumps, a jump into a block, a jump out of loops.
 */
static void
test_irgen_goto(void)
{
	static const struct run_case cases[] = {
		/* 6.6.6.1: a backward goto makes a loop; the sum of 1 to 5 is 15. */
		{"int main(void) { int i = 1, t = 0; again: t += i; i++; if (i <= 5) goto again; return t; }", 15},
		/* 6.6.6.1: a forward goto skips the statements between. */
		{"int main(void) { int x = 1; goto skip; x = 2; skip: return x; }", 1},
		/* 6.6.6.1, 6.1.2.1: a label has function scope, so a goto may jump into a block, skipping the statement before the label. */
		{"int main(void) { int x = 0; goto inside; { x = 100; inside: x += 5; } return x; }", 5},
		/* 6.6.6.1: a goto leaves nested loops at once; the first pair with i * j == 6 is i = 2, j = 3. */
		{"int main(void) { int i, j; for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) { if (i * j == 6) goto done; } return 0; done: return i * 10 + j; }", 23},
		/* 6.6.1: a label on the null statement at the end, and a label no goto uses. */
		{"int main(void) { int x = 4; goto end; x = 5; end: ; return x; }", 4},
		{"int main(void) { unused: return 4; }", 4},
		/* 6.1.2.3: label names are in their own name space, so a label may have the name of a variable and of a tag. */
		{"int main(void) { int a = 1; goto a; a = 2; a: return a; }", 1},
		/* 6.6.1: a label is followed by a statement that may itself be labeled. */
		{"int main(void) { int x = 0; goto two; one: x += 1; goto out; two: x += 10; goto one; out: return x; }", 11},
		/* 6.6.6.1: code that no path reaches, between a jump and a label. */
		{"int main(void) { goto end; return 1; end: return 2; }", 2},
		{"int main(void) { return 3; unreachable: return 4; }", 3},
		/* 6.6.6.1: the same label name in two functions is two labels. */
		{"int f(void) { goto l; return 1; l: return 2; } int g(void) { goto l; return 3; l: return 4; } int main(void) { return f() * 10 + g(); }", 24},
		/* 6.6.6.1: a loop made of a goto inside a switch case. */
		{"int main(void) { int n = 0; loop: switch (n) { case 3: return n; default: n++; goto loop; } }", 3}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks the GNU statement expression ({ ... }): its value, its scope, jumps through it, and the jumps into it that are errors.
 *
 * Values referenced: GCC 14 manual, 6.1 Statements and Declarations in
 * Expressions (the value is that of the last expression statement; a block
 * with none has type void; a jump into the construct is not permitted).
 */
static void
test_irgen_stmt_expr(void)
{
	static const struct run_case cases[] = {
		/* The last expression is the value: 41 + 1. */
		{"int main(void) { return ({ int x = 41; x + 1; }); }", 42},
		/* Nested: a is 3 * 2 = 6, plus 5. */
		{"int main(void) { return ({ int a = ({ 3 * 2; }); a + ({ 5; }); }); }", 11},
		/* __extension__ before an expression changes nothing, and does not hide a declaration or a statement. */
		{"int main(void) { return __extension__ ({ 4; }); }", 4},
		{"int main(void) { return __extension__ 3; }", 3},
		{"int main(void) { return __extension__ __extension__ (2 + 3); }", 5},
		{"int main(void) { __extension__ long long v = 7; return (int)v; }", 7},
		{"int main(void) { int x = 1; __extension__ ({ x += 1; }); return x; }", 2},
		{"int main(void) { int x = 1; __extension__ (x = 5); return x; }", 5},
		/* The block is a scope: the inner shadow is 6, the outer stays 5; 6 * 10 + 5. */
		{"int main(void) { int s = 5; int r = ({ int s = 6; s * 10; }) + s; return r; }", 65},
		/* A value discarded by a cast to void; the side effect stays. */
		{"int main(void) { int x = 0; (void)({ x += 4; 9; }); return x; }", 4},
		/* An aggregate value is copied out of the block: the field e of mk(20) is 24. */
		{"struct S { int a, b, c, d, e; }; struct S mk(int v) { struct S s; s.a = v; s.b = v + 1; s.c = v + 2; s.d = v + 3; s.e = v + 4; return s; } int main(void) { return ({ mk(20); }).e; }", 24},
		{"struct S { int a, b, c, d, e; }; struct S mk(int v) { struct S s; s.a = v; s.b = v + 1; s.c = v + 2; s.d = v + 3; s.e = v + 4; return s; } int main(void) { struct S s = ({ struct S t = mk(10); t.c += 100; t; }); return s.c + s.e; }", 126},
		/* A string and an array become pointers: the first of the array is 11, the second char of the string is 'e' (101). */
		{"int main(void) { return *({ static int a[3] = {11, 12, 13}; a; }); }", 11},
		{"int main(void) { char *p = ({ \"hello\"; }); return p[1]; }", 101},
		/* The type is that of the last expression: a char is 1 byte, and a ?: takes the branch of its condition. */
		{"int main(void) { return sizeof(({ char c = 1; c; })); }", 1},
		{"int main(void) { return ({ int q = 3; q; }) ? ({ 8; }) : ({ 9; }); }", 8},
		/* The macro form: each operand is evaluated once (n is 1 after one ++n), and the larger is 1; 1 * 10 + 1. */
		{"#define MAX(a, b) __extension__ ({ __typeof__(a) a_ = (a); __typeof__(b) b_ = (b); a_ > b_ ? a_ : b_; })\nint main(void) { int n = 0; int m = MAX(++n, 0); return m * 10 + n; }", 11},
		/* A return inside: for x = 3, r is 6 and the result 7; for x = -1 the function returns -100 at once, and -100 + 110 is 10. */
		{"static int early(int x) { int r = ({ if (x < 0) return -100; x * 2; }); return r + 1; } int main(void) { return early(3); }", 7},
		{"static int early(int x) { int r = ({ if (x < 0) return -100; x * 2; }); return r + 1; } int main(void) { return early(-1) + 110; }", 10},
		/* A break inside leaves the loop: s is 0 + 1 + 2 + 3 + 4 = 10 and i is 5. */
		{"int main(void) { int i, s = 0; for (i = 0; i < 10; i++) { s += ({ if (i == 5) break; i; }); } return s * 10 + i; }", 105},
		/* A continue inside skips the odd i: 0 + 2 + 4 + 6 + 8. */
		{"int main(void) { int i, s = 0; for (i = 0; i < 10; i++) s += ({ if (i & 1) continue; i; }); return s; }", 20},
		/* A goto out of the block: 7 when the jump is not taken, 99 when it is. */
		{"static int g(int x) { int v = ({ if (x) goto out; 7; }); return v; out: return 99; } int main(void) { return g(0) + g(1) - 106 + 7; }", 7},
		/* A switch and a goto inside the block that stay inside: 5, then 12. */
		{"int main(void) { int k = 0; int r = ({ int t = 0; switch (k + 1) { case 1: t = 5; break; default: t = 6; } t; }); int u = ({ int w = 3; again: if (w < 10) { w += 3; goto again; } w; }); return r + u; }", 17},
		/* Null statements after the last expression do not count: 5, and 4 + 3. */
		{"int main(void) { return ({ 5; ; }); }", 5},
		{"int main(void) { int x = 4; return ({ x + 3; ; ; }); }", 7},
		/* A label on the last statement is looked through: 6, 7 under two labels, and 1 + 4 when the goto skips i = 9. */
		{"int main(void) { return ({ l: 6; }); }", 6},
		{"int main(void) { return ({ a: b: 7; }); }", 7},
		{"int main(void) { return ({ int i = 1; goto l; i = 9; l: i + 4; ; }); }", 5},
		/* A __auto_type initializer reads the outer x of the same name: 2.5 of 8 bytes, 5 + 80; then 3 + 1. */
		{"double x = 2.5; int main(void) { __auto_type x = x; return (int)(x * 2) + (int)sizeof x * 10; }", 85},
		{"int x = 3; int main(void) { __auto_type x = x + 1; return x; }", 4}
	};
	struct fe_test_unit unit;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* An array of variable length in the block: the sum of the squares of 0 to 4 is 30, and the stack is given back at the end of the block. */
	run_c99("static int vla_sum(int n) { return ({ int arr[n]; int i, t = 0; for (i = 0; i < n; i++) arr[i] = i * i; for (i = 0; i < n; i++) t += arr[i]; t; }); } int main(void) { return vla_sum(5) + vla_sum(5); }", 60);

	/*
	 * A goto out of a statement expression in the size of an array of
	 * variable length leaves before the array's scope begins: f(2) is 3 * 10
	 * and f(9) is -1, plus 1.
	 */
	run_c99("static int f(int n) { { int a[({ if (n > 5) goto out; n; })]; a[0] = 3; return a[0] * 10; } out: return -1; } int main(void) { return f(2) + f(9) + 1; }", 30);
	/* The same in the size of a typedef: g(3) is 3 + 4 and g(9) is 50. */
	run_c99("static int g(int n) { { typedef int T[({ if (n > 5) goto out; n; })]; T a; a[0] = 4; return (int)(sizeof(T) / sizeof(int)) + a[0]; } out: return 50; } int main(void) { return g(3) + g(9); }", 57);
	/* Inside the scope of another array, and in a pointer to an array: h(2) is 2 + 1 and h(9) is 1 + 20; p(2) is 8 and p(9) is 40. */
	run_c99("static int h(int n) { int b[n]; b[0] = 1; { int a[({ if (n > 5) goto out; n; })]; a[0] = 2; return a[0] + b[0]; } out: return b[0] + 20; } int main(void) { return h(2) + h(9); }", 24);
	run_c99("static int p(int n) { { int (*q)[({ if (n > 5) goto out; n; })] = 0; return (int)sizeof(*q); } out: return 40; } int main(void) { return p(2) + p(9); }", 48);

	/* Outside a function there is no block to run it in. */
	status = compile_status("x86_64", "int g = ({ 1; }); int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "a statement expression is allowed only inside a function"), 1);
	fe_test_close(&unit);

	/* A block whose last statement is not an expression has type void, which cannot initialize an int. */
	status = compile_status("x86_64", "void h(void) {} int main(void) { int c = ({ h(); }); return c; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "incompatible types in initialization: from 'void'"), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int main(void) { int a = ({ int x = 1; }); return a; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "from 'void'"), 1);
	fe_test_close(&unit);

	/* A label on a null statement leaves no expression: the earlier 5 is not the value. */
	status = compile_status("x86_64", "int main(void) { int a = ({ 5; l: ; }); return a; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "from 'void'"), 1);
	fe_test_close(&unit);

	/* A case label inside the block, for a switch outside, is a jump into it. */
	status = compile_status("x86_64", "int sw(int k) { int r = 0; switch (k) { case 0: r = 1 + ({ int t = 5; case 1: t = 7; t; }); break; } return r; } int main(void) { return sw(0); }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "switch jumps into a statement expression"), 1);
	fe_test_close(&unit);

	/* A goto from outside to a label inside is one too. */
	status = compile_status("x86_64", "int gt(int k) { int r; if (k) goto in; r = 1 + ({ int t = 5; in: t = 7; t; }); return r; } int main(void) { return gt(0); }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "jump into a statement expression"), 1);
	fe_test_close(&unit);

	/* A switch and a goto that both stay inside are fine; a goto out is fine. */
	status = compile_status("x86_64", "int f(int k) { return ({ int t = 0; switch (k) { case 1: t = 5; break; default: t = 6; } again: if (t < 20) { t += 5; goto again; } t; }); } int main(void) { return f(1); }", 0, &unit);
	CHECK_I64(status, 0);
	fe_test_close(&unit);

	/* A jump into the scope of a variable length array is still reported. */
	status = compile_c99("void f(int n) { goto L; { int a[n]; L: ; } } int main(void) { return 0; }", &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "jump into the scope of a variable length array"), 1);
	fe_test_close(&unit);
}

/*
 * Checks the GNU local labels (__label__) and the addresses of labels with the computed goto (&&label, goto *).
 *
 * Values referenced: GCC 14 manual, 6.3 Locally Declared Labels (a local label is
 * declared at the start of a block, is visible only in it, and may be declared in
 * a macro that is expanded many times) and 6.4 Labels as Values (&&label is a
 * void * and goto * jumps to the label it holds).
 */
static void
test_irgen_gnu_labels(void)
{
	static const struct run_case cases[] = {
		/* A local label is jumped to inside its block: the return 1 is skipped. */
		{"int main(void) { { __label__ a; goto a; return 1; a: ; } return 2; }", 2},
		/* One declaration may name several labels: l2 is reached, l1 is not, so 5 + 1. */
		{"int main(void) { int r = 5; { __label__ l1, l2; goto l2; l1: r = 0; l2: r += 1; } return r; }", 6},
		/* The local label hides the function's own label of the same name: 10, then the inner jump gives 5, not a jump to the outer label. */
		{"int main(void) { int r = 0; goto l; r = 1; l: r += 10; { __label__ l; goto l; r += 100; l: r += 5; } return r; }", 15},
		/* Two sibling blocks with the same local name are two labels: 0 + 2. */
		{"int main(void) { int s = 0; { __label__ x; int q = 0; goto x; q = 1; x: s += q; } { __label__ x; int q = 2; goto x; q = 3; x: s += q; } return s; }", 2},
		/* A jump from an inner block to the label of the enclosing block: 0 + 1 + 2 + 3. */
		{"int main(void) { int i, r = 0; { __label__ done; for (i = 0; i < 10; i++) { r += i; if (i == 3) goto done; } done: ; } return r; }", 6},
		/* The macro form used twice in one function: 3 * 2 = 6 and -1 stays, 6 - 1 + 10. */
		{"#define TWICE(v) ({ __label__ out; int r_ = (v); if (r_ < 0) goto out; r_ *= 2; out: r_; })\nint main(void) { int a = TWICE(3), b = TWICE(-1); return a + b + 10; }", 15},
		/* The address of a label is not null, also as a statement expression whose last statement is labeled. */
		{"int main(void) { unsigned long ip = ({ __label__ h; h: (unsigned long)&&h; }); return ip != 0; }", 1},
		/* goto * to a label held in a pointer: b is reached. */
		{"int main(void) { void *p = &&b; goto *p; return 1; a: return 2; b: return 3; }", 3},
		/* The same address always compares equal, and two labels differ. */
		{"int main(void) { void *p = &&a; return (p == &&a) * 10 + (&&a != &&b); a: ; b: ; }", 11},
		/* A table of label addresses: 10 + 20 + 30 - 55. */
		{"int pick(int i) { static void *t[] = { &&x, &&y, &&z }; goto *t[i]; x: return 10; y: return 20; z: return 30; } int main(void) { return pick(0) + pick(1) + pick(2) - 55; }", 5},
		/* A threaded interpreter: 1, +1, *2, +1 is 5. */
		{"int main(void) { static void *op[4]; int code[4]; int pc = 0, acc = 1; op[0] = &&inc; op[1] = &&dbl; op[2] = &&end; code[0] = 0; code[1] = 1; code[2] = 0; code[3] = 2; goto *op[code[pc++]]; inc: acc += 1; goto *op[code[pc++]]; dbl: acc *= 2; goto *op[code[pc++]]; end: return acc; }", 5},
		/* The labels of a function that is inlined into its callers still dispatch correctly: 111 + 110 + 100 - 300. */
		{"static inline int run(int n) { int acc = 0; void *d[3]; d[0] = &&l0; d[1] = &&l1; d[2] = &&l2; goto *d[n]; l0: acc += 1; l1: acc += 10; l2: acc += 100; return acc; } int main(void) { return run(0) + run(1) + run(2) - 300; }", 21},
		/* Two functions number their labels separately: 2 + 1 in the first, and the second reaches its own. */
		{"static int f(void) { void *p = &&q; goto *p; return 0; q: return 2; } static int g(void) { void *a = &&u, *b = &&v; goto *b; u: return 7; v: return 1; } int main(void) { return f() * 10 + g(); }", 21}
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	uint32_t block_number;
	uint32_t index;
	unsigned switches;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* A computed goto out of the scope of a variable length array gives the stack back: 7. */
	run_c99("static int vla(int n) { void *t = &&out; { int v[n]; v[0] = 5; if (n > 0) goto *t; } return -1; out: return 7; } int main(void) { return vla(4); }", 7);

	/* Computed gotos out of two sibling scopes of arrays of the same depth, and out of none: 2 + 1 + 2 + 1 is 6, all six passes 9, so 60 + 9 - 50. */
	run_c99("static int f(int n, int k) { void *out = &&o, *in = &&i; int s = 0, j; for (j = 0; j < 6; j++) { if (j & 1) { int a[n]; a[0] = 1; s += a[0]; if (j == k) goto *out; goto *in; } else { int b[n]; b[0] = 2; s += b[0]; if (j == k) goto *out; goto *in; } i: ; } goto *out; o: return s; } int main(void) { return f(3, 3) * 10 + f(3, -1) - 50; }", 19);

	/* The computed gotos of a function share one switch on the number of the label. */
	status = compile_status("x86_64", "int main(void) { void *p = &&a; goto *p; a: p = &&b; goto *p; b: p = &&c; goto *p; c: return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = ir_symbol_at(&unit.module, ir_symbol_find(&unit.module, "main"));
		switches = 0;
		for (block_number = 0; block_number < ir_block_count(symbol->func); block_number++) {
			block = ir_block_at(symbol->func, block_number);
			for (index = 0; index < ir_inst_count(block); index++) {
				if (ir_inst_at(block, index)->op == IR_SWITCH)
					switches++;
			}
		}
		CHECK_U64(switches, 1);
	}
	fe_test_close(&unit);

	/* The declarations and the operand have to be right. */
	status = compile_status("x86_64", "int main(void) { { __label__ a, a; a: ; } return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "label 'a' is declared twice in a block"), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int main(void) { { __label__ u; goto u; } return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "label 'u' is used but not defined"), 1);
	fe_test_close(&unit);

	/* A local label is not visible outside its block. */
	status = compile_status("x86_64", "int main(void) { { __label__ in; in: ; } goto in; return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "label 'in' is used but not defined"), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int main(void) { int x = 1; __label__ late; late: ; return x; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "a local label declaration must come at the start of a block"), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int main(void) { int x = 1; goto *x; return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "the operand of goto * is not a pointer"), 1);
	fe_test_close(&unit);

	/* The address of a label that is not defined, and one outside a function. */
	status = compile_status("x86_64", "int main(void) { void *p = &&nope; return p != 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "label 'nope' is used but not defined"), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "void *g = &&x; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "the address of a label is taken outside a function"), 1);
	fe_test_close(&unit);

	/* A goto * cannot reach a label in an operand that is not evaluated: of sizeof, typeof, an assumption and __builtin_choose_expr. */
	status = compile_status("x86_64", "int f(void *q) { int n = sizeof(({ in: 1; })); if (n == 5) goto *q; return &&in == q; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "'goto *' may jump to the label 'in', which is in an expression that is not evaluated"), 1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int f(void *q) { __typeof__(({ in: 1; })) n = 1; if (n == 5) goto *q; return &&in == q; }", 0, &unit);
	CHECK_I64(status, -1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int f(void *q) { __attribute__((assume(({ in: 1; })))); here: goto *q; return (&&in == q) + (&&here == q); }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int f(int n, void *q) { int a[2]; (void)sizeof(({ in: 1; })); { if (n == 5) goto *q; } return a[0] + (&&in == q) + __builtin_choose_expr(1, 2, ({ other: 1; })) + (&&other == q); }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_U64(fe_test_error_count(&unit), 2);
	fe_test_close(&unit);

	/* Without a goto * the address of such a label is only a value, and a label in code that is not reached can be jumped to. */
	status = compile_status("x86_64", "int f(void *q) { int n = sizeof(({ in: 1; })); return n + (&&in == q); }", 0, &unit);
	CHECK_I64(status, 0);
	fe_test_close(&unit);

	status = compile_status("x86_64", "int f(void *q) { if (0) { dead: q = 0; } if (q) goto *q; return 0 ? ({ cold: 1; }) : (&&dead == q) + (&&cold == q); }", 0, &unit);
	CHECK_I64(status, 0);
	fe_test_close(&unit);

	/* A static table of label addresses is a constant, which becomes relocations of the function. */
	status = compile_status("x86_64", "int main(void) { static void *t[2] = { &&a, &&b }; goto *t[1]; a: return 0; b: return 1; }", 0, &unit);
	CHECK_I64(status, 0);
	fe_test_close(&unit);
}

/*
 * Checks objects with static storage in functions (C90 6.1.2.4, 6.5.7): their values last across calls, and each block's static is its own object.
 */
static void
test_irgen_statics(void)
{
	static const struct run_case cases[] = {
		/* 6.1.2.4: a static object of a block keeps its value across calls; zero at the start, so three calls give 3. */
		{"int counter(void) { static int n; return ++n; } int main(void) { counter(); counter(); return counter(); }", 3},
		{"static int g = 5; int main(void) { return g; }", 5},
		/* 6.5.7: the initializer of a static object is evaluated once, before the program starts; the calls give 11 and 12, so 11 * 10 + 1. */
		{"int f(void) { static int n = 10; return ++n; } int main(void) { int a = f(); int b = f(); return a * 10 + (b - a); }", 111},
		/* 6.1.2.1: two static objects with one name in different functions or blocks are two objects. */
		{"int f(void) { static int n = 10; return ++n; } int g(void) { static int n = 20; return ++n; } int main(void) { int a = f(); int b = f(); int c = g(); int d = g(); return (a == 11) + (b == 12) * 2 + (c == 21) * 4 + (d == 22) * 8; }", 15},
		{"int main(void) { int r; { static int n = 1; n++; r = n; } { static int n = 100; n++; r += n; } return r; }", 103},
		/* 6.5.7: static arrays and pointers get their values from constant initializers. */
		{"int main(void) { static int tab[3] = {1, 2, 3}; return tab[2]; }", 3},
		{"int main(void) { static char *s = \"hi\"; return s[1]; }", 105},
		{"int v = 7; int main(void) { static int *p = &v; return *p; }", 7},
		/* 6.1.2.4: a static keeps its value through recursion. */
		{"int f(int d) { static int total; total += d; if (d > 0) f(d - 1); return total; } int main(void) { return f(4); }", 10},
		/* 6.5.7: a static aggregate with fewer initializers is zero filled. */
		{"int main(void) { static int a[5] = {1, 2}; return a[0] + a[1] + a[4]; }", 3}
	};
	static const char names_source[] =
	    "int f(void) { static int n = 1; return n; }\n"
	    "int g(void) { static int n = 2; return n; }\n"
	    "int main(void) { return f() + g(); }\n";
	struct fe_test_unit unit;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* Two statics named n are two module symbols with names no C identifier can have: n.0 and n.1, both defined. */
	status = compile_status("x86_64", names_source, 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(count_symbols(&unit.module, "n.", 1), 2);
		CHECK_U64(count_symbols(&unit.module, "n", 1), 2);
	}

	fe_test_close(&unit);
}

/*
 * Checks tentative definitions (C90 6.7.2) and the static data that is made without code.
 */
static void
test_irgen_tentative(void)
{
	static const struct run_case cases[] = {
		/* 6.7.2: tentative definitions of one object, with no initializer anywhere, make one object with zero contents. */
		{"int t; int t; int main(void) { return t; }", 0},
		{"int u; int u = 4; int main(void) { return u; }", 4},
		{"int u = 4; int u; int main(void) { return u; }", 4},
		{"extern int w; int w; int main(void) { return w; }", 0},
		{"int a[]; int a[3]; int main(void) { return a[2]; }", 0},
		{"static int s; int main(void) { s++; return s; }", 1},
		/* 6.7.2: a tentative definition of a structure object. */
		{"struct P { int x; int y; } p; struct P p; int main(void) { return p.x + p.y; }", 0}
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	uint32_t number;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* IR: u is defined once, with the initial value 4 in its image. */
	status = compile_status("x86_64", "int u; int u = 4; int main(void) { return u; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(count_symbols(&unit.module, "u", 0), 1);
		number = ir_symbol_find(&unit.module, "u");
		symbol = ir_symbol_at(&unit.module, number);
		CHECK_I64(symbol->defined, 1);
		CHECK_U64(symbol->size, 4);
		CHECK_U64(symbol->data->bytes.length, 4);
		CHECK_U64(symbol->data->bytes.data[0], 4);
	}

	fe_test_close(&unit);

	/* IR: a tentative definition is a definition with no image (zero filled), external, of the type's size. */
	status = compile_status("x86_64", "int t; int t; long big[10]; int main(void) { return t; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(count_symbols(&unit.module, "t", 0), 1);
		number = ir_symbol_find(&unit.module, "t");
		symbol = ir_symbol_at(&unit.module, number);
		CHECK_I64(symbol->defined, 1);
		CHECK_I64(symbol->linkage, IR_LINK_EXTERNAL);
		CHECK_U64(symbol->size, 4);
		CHECK_U64(symbol->data->bytes.length, 0);
		number = ir_symbol_find(&unit.module, "big");
		symbol = ir_symbol_at(&unit.module, number);
		CHECK_I64(symbol->defined, 1);
		CHECK_U64(symbol->size, 80);
	}

	fe_test_close(&unit);

	/* 6.7.2: an extern declaration alone defines nothing and is not even made when nothing refers to it. */
	status = compile_status("x86_64", "extern int e; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_U64(count_symbols(&unit.module, "e", 0), 0);

	fe_test_close(&unit);

	/* 6.7.2: an array whose length nobody gave has one element, with a warning. */
	status = compile_status("x86_64", "int a[]; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_diag_contains(&unit, "assumed to have one element"), 1);
		number = ir_symbol_find(&unit.module, "a");
		symbol = ir_symbol_at(&unit.module, number);
		CHECK_I64(symbol->defined, 1);
		CHECK_U64(symbol->size, 4);
	}

	fe_test_close(&unit);

	/* 6.7.2: a later declaration that gives the length makes the warning unnecessary. */
	status = compile_status("x86_64", "int a[]; int a[3]; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_diag_contains(&unit, "assumed"), 0);
		number = ir_symbol_find(&unit.module, "a");
		symbol = ir_symbol_at(&unit.module, number);
		CHECK_U64(symbol->size, 12);
	}

	fe_test_close(&unit);

	/* 6.7.2 constraint: a tentative definition with internal linkage must not have an incomplete type. */
	status = compile_status("x86_64", "static int s[]; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	fe_test_close(&unit);

	status = compile_status("x86_64", "struct Never; static struct Never n; int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	fe_test_close(&unit);

	/* Without code generation no data and no function is made, but a tentative definition with an incomplete type is still diagnosed. */
	status = fe_test_open(&unit, "x86_64", "int v = 9; int a[3]; int main(void) { return v; }", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(count_symbols(&unit.module, "v", 0), 0);
		CHECK_U64(count_symbols(&unit.module, "a", 0), 0);
		CHECK_U64(count_symbols(&unit.module, "main", 0), 0);
	}

	fe_test_close(&unit);

	status = fe_test_open(&unit, "x86_64", "static int s[]; int main(void) { return 0; }", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, -1);
	}

	fe_test_close(&unit);

	/* 6.5.7: an empty initializer list is not C90; it is reported only with -pedantic and never otherwise. */
	status = compile_status("x86_64", "struct S { int x; } s = {}; int main(void) { return s.x; }", FE_TEST_PEDANTIC, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(fe_test_diag_contains(&unit, "empty initializer"), 1);

	fe_test_close(&unit);

	status = compile_status("x86_64", "struct S { int x; } s = {}; int main(void) { return s.x; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(fe_test_diag_contains(&unit, "empty initializer"), 0);

	fe_test_close(&unit);

	/* A list with an initializer is fine under -pedantic. */
	status = compile_status("x86_64", "struct S { int x; } s = {1}; int main(void) { return s.x; }", FE_TEST_PEDANTIC, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(fe_test_diag_contains(&unit, "empty initializer"), 0);

	fe_test_close(&unit);
}

/*
 * Checks which functions a translation generates: unused static functions are left out, static inline ones are discardable, and a definition replaces a runtime name.
 */
static void
test_irgen_unused_static(void)
{
	static const struct run_case cases[] = {
		/* 6.1.2.2: a static function that is used is generated and runs. */
		{"static int helper(void) { return 7; } int main(void) { return helper(); }", 7},
		{"static __inline int h2(void) { return 2; } int main(void) { return h2(); }", 2},
		/* 6.3.2.2: a function whose address is taken is used, though it is never called by name. */
		{"static int f(void) { return 7; } int main(void) { int (*p)(void) = f; return p(); }", 7},
		/* 6.1.2.2: a static function used only in the initializer of a static object. */
		{"static int f(void) { return 6; } static int (*table[1])(void) = { f }; int main(void) { return table[0](); }", 6},
		/* 6.3.2.2: a user's function with the name of a runtime function takes its place. */
		{"int putchar(int c) { return c + 1; } int main(void) { return putchar(5); }", 6}
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	uint32_t number;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* IR: neither unused static function is in the module. */
	status = compile_status("x86_64", "static int helper(void) { return 1; } static __inline int h2(void) { return 2; } int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(count_symbols(&unit.module, "helper", 0), 0);
		CHECK_U64(count_symbols(&unit.module, "h2", 0), 0);
	}

	fe_test_close(&unit);

	/* IR: a used static inline function is in the module and discardable, a used static one is in it and is not. */
	status = compile_status("x86_64", "static __inline int h2(void) { return 2; } static int h3(void) { return 3; } int main(void) { return h2() + h3(); }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		number = ir_symbol_find(&unit.module, "h2");
		CHECK(number != IR_NONE);
		if (number != IR_NONE) {
			symbol = ir_symbol_at(&unit.module, number);
			CHECK_I64(symbol->defined, 1);
			CHECK_I64(symbol->discardable, 1);
			CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
		}

		number = ir_symbol_find(&unit.module, "h3");
		CHECK(number != IR_NONE);
		if (number != IR_NONE) {
			symbol = ir_symbol_at(&unit.module, number);
			CHECK_I64(symbol->defined, 1);
			CHECK_I64(symbol->discardable, 0);
		}
	}

	fe_test_close(&unit);

	/* IR: the name of a runtime function that the unit defines is no longer discardable. */
	status = compile_status("x86_64", "void *memcpy(void *d, const void *s, unsigned long n) { return d; } int main(void) { char a[1]; return memcpy(a, a, 1) == (void *)a; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		number = ir_symbol_find(&unit.module, "memcpy");
		CHECK(number != IR_NONE);
		if (number != IR_NONE) {
			symbol = ir_symbol_at(&unit.module, number);
			CHECK_I64(symbol->defined, 1);
			CHECK_I64(symbol->discardable, 0);
		}
	}

	fe_test_close(&unit);

	/* An inline function with external linkage means different things in different compilers; it is refused. */
	status = compile_status("x86_64", "__inline int e(void) { return 1; } int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	CHECK_I64(fe_test_diag_contains(&unit, "non-static inline"), 1);
	fe_test_close(&unit);

	/* With -Wall an unused static function or object is warned about, and an unused static inline function is not. */
	status = compile_status("x86_64", "static int helper(void) { return 1; } static __inline int quiet(void) { return 2; } static int dead_object; int main(void) { return 0; }", FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_diag_contains(&unit, "'helper' defined but not used"), 1);
		CHECK_I64(fe_test_diag_contains(&unit, "'dead_object' defined but not used"), 1);
		CHECK_I64(fe_test_diag_contains(&unit, "'quiet'"), 0);
		CHECK_I64(fe_test_diag_contains(&unit, "'main'"), 0);
	}

	fe_test_close(&unit);

	/* An unused static const object of the unit's own file is warned about too. */
	status = compile_status("x86_64", "static const int k = 1; int main(void) { return 0; }", FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(fe_test_diag_contains(&unit, "'k' defined but not used"), 1);
		CHECK_U64(unit.diag.warning_count, 1);
	}

	fe_test_close(&unit);

	/* A name marked unused is meant to stay unused, in either spelling of the attribute. */
	status = compile_status("x86_64", "static int x __attribute__((unused)); static int f(void) __attribute__((unused)); static int f(void) { return 0; } static int y __attribute__((__unused__)); int main(void) { return 0; }", FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_U64(unit.diag.warning_count, 0);

	fe_test_close(&unit);

	/* may_alias on a type is read without a warning. */
	status = compile_status("x86_64", "typedef int __attribute__((may_alias)) aint; aint v; int main(void) { return v; }", FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_U64(unit.diag.warning_count, 0);

	fe_test_close(&unit);

	/* Without -Wall nothing is said. */
	status = compile_status("x86_64", "static int helper(void) { return 1; } int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_I64(fe_test_diag_contains(&unit, "defined but not used"), 0);

	fe_test_close(&unit);
}

/*
 * Checks the warning about a static function that is used and never defined.
 *
 * Expectations: [C17] 6.9p3 asks for a definition of an identifier with
 * internal linkage that is used, and GCC and clang warn without an option
 * for each of the first cases; the operand of sizeof and typeof does not
 * count for them either.  A function that is not kept makes no reference, so
 * it needs no definition.
 */
static void
test_irgen_undefined_static(void)
{
	static const struct {
		const char *source;
		unsigned long warnings;
	} cases[] = {
		{"static int f(void); int g(void) { return f(); }", 1},
		{"static int f(void); int (*p)(void) = f;", 1},
		{"static int f(void); int (*g(void))(void) { return f; }", 1},
		{"static int f(void); static int h(void) { return f(); } int g(void) { return h(); }", 1},
		{"static int f(void); int g(void) { extern int f(void); return f() + f(); }", 1},
		{"static __inline int f(void); int g(void) { return f(); }", 1},
		{"static int f(void) __asm__(\"other\"); int g(void) { return f(); }", 1},
		{"static int f(void); static int f2(void); int g(void) { return f() + f2(); }", 2},
		{"static int f(void);", 0},
		{"static int f(void); int g(void) { return sizeof(f()); }", 0},
		{"static int f(void); int g(void) { __typeof__(f()) x = 1; return x; }", 0},
		{"static int f(void); static int h(void) { return f(); }", 0},
		{"static int f(void); int g(void) { return f(); } static int f(void) { return 1; }", 0},
		{"static int f(void); int g(void) { return f(); } int t(void) { return 1; } static int f(void) __attribute__((alias(\"t\")));", 0},
		{"extern int f(void); int g(void) { return f(); }", 0}
	};
	struct fe_test_unit unit;
	unsigned index;
	int status;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		status = compile_status("x86_64", cases[index].source, 0, &unit);
		CHECK_I64(status, 0);
		CHECK_U64(unit.diag.warning_count, cases[index].warnings);
		if (unit.diag.warning_count != cases[index].warnings)
			printf("  undefined static case: %s\n", cases[index].source);

		if (cases[index].warnings != 0)
			CHECK_I64(fe_test_diag_contains(&unit, "'f' is declared static and used, but never defined"), 1);

		fe_test_close(&unit);
	}
}

/*
 * Checks that the unused names of an included file are not warned about while those of the unit's own file are.
 *
 * The header is written to the temporary directory and included by its absolute path.
 */
static void
test_irgen_unused_in_header(void)
{
	static const char header_text[] = "static int h_obj;\nstatic const int h_const = 2;\nstatic int h_fn(void) { return 0; }\n";
	struct fe_test_unit unit;
	char path[512];
	char source[1024];
	const char *temporary;
	int error;
	int status;

	/* Writes the header under the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	CHECK(strlen(temporary) + 40 < sizeof(path));
	sprintf(path, "%s/zcc-test-unused-%lu.h", temporary, (unsigned long)getpid());
	error = zc_file_write(path, header_text, sizeof(header_text) - 1, 0644);
	CHECK_I64(error, 0);

	/* A unit that only includes it has no warning. */
	sprintf(source, "#include \"%s\"\nint main(void) { return 0; }\n", path);
	status = compile_status("x86_64", source, FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0)
		CHECK_U64(unit.diag.warning_count, 0);

	fe_test_close(&unit);

	/* The unit's own unused name after the include is still warned about, and only it. */
	sprintf(source, "#include \"%s\"\nstatic int own;\nint main(void) { return 0; }\n", path);
	status = compile_status("x86_64", source, FE_TEST_WALL, &unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(unit.diag.warning_count, 1);
		CHECK_I64(fe_test_diag_contains(&unit, "'own' defined but not used"), 1);
	}

	fe_test_close(&unit);
	remove(path);
}

/*
 * Checks functions defined in the old style (C90 6.7.1) and called with or without a prototype.
 */
static void
test_irgen_old_style(void)
{
	static const struct run_case cases[] = {
		/* 6.7.1, 6.3.2.2: with no prototype the arguments are promoted by default (float to double) and the parameters are converted back to their declared types. */
		{"int add(a, b) short a; float b; { return a + (int)b; } int main(void) { return add(2, 3.5f); }", 5},
		{"int f(c) char c; { return c; } int main(void) { return f('a'); }", 97},
		{"int g(x) float x; { return x * 2; } int main(void) { return g(1.5f); }", 3},
		/* 6.7.1: a parameter with no declaration has type int. */
		{"int k(a, b) { return a - b; } int main(void) { return k(9, 4); }", 5},
		/* 6.5.4.3: a definition with an empty parameter list takes no prototype; the call may then pass what it likes. */
		{"int h() { return 6; } int main(void) { return h(); }", 6},
		/* 6.3.2.2: a call of a function not yet declared declares it as returning int; the later definition agrees. */
		{"int main(void) { return later(4); } int later(x) int x; { return x + 1; }", 5},
		/* 6.3.2.2: a short parameter receives an int argument, narrowed; 65537 is 1 as a short. */
		{"int s(a) short a; { return a; } int main(void) { return s(65537); }", 1},
		/* 6.3.2.2: a double parameter receives a double; a long parameter keeps its 64 bits. */
		{"long m(a) long a; { return a >> 32; } int main(void) { return (int)m(0x500000000L); }", 5},
		{"double d(a, b) double a; int b; { return a * b; } int main(void) { return (int)d(1.5, 4); }", 6},
		/* 6.7.1: an old style function that takes a structure and an array parameter (adjusted to a pointer). */
		{"struct P { int x; int y; }; int sum(p, q) struct P p; int q[]; { return p.x + p.y + q[1]; } int main(void) { struct P p; int a[2]; p.x = 1; p.y = 2; a[0] = 0; a[1] = 3; return sum(p, a); }", 6},
		/* 6.3.2.2, 7.8.1: a mixed prototype and old style declaration of one function. */
		{"int mix(int a, int b); int mix(a, b) int a; int b; { return a * b; } int main(void) { return mix(3, 4); }", 12},
		/* 6.5.4: a function name in parentheses is still the declarator of a function, in a definition too. */
		{"static int (identity)(int value) { return value; } int main(void) { return identity(3); }", 3},
		{"int (inc)(a) int a; { return a + 1; } int main(void) { return inc(4); }", 5},
		{"static int v = 8; static int *(getp)(void) { return &v; } int main(void) { return *getp(); }", 8}
	};

	struct fe_test_unit unit;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));

	/* 6.5.4: the name of a pointer to a function in parentheses does not make a function, so a body after it is an error. */
	status = compile_status("x86_64", "int (*f)(void) { return 0; } int main(void) { return 0; }", 0, &unit);
	CHECK_I64(status, -1);
	fe_test_close(&unit);

	/* C17 is translated, not refused. */
	status = fe_test_open(&unit, "x86_64", "int main(void) { return 0; }", 0);
	CHECK_I64(status, 0);
	if (status == 0) {
		unit.options.standard = FE_STD_C17;
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);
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

	/* Runs the tests in the order they are written. */
	test_irgen_if();
	test_irgen_loops();
	test_irgen_switch();
	test_irgen_case_range_diagnostics();
	test_irgen_case_ranges();
	test_irgen_goto();
	test_irgen_stmt_expr();
	test_irgen_gnu_labels();
	test_irgen_statics();
	test_irgen_tentative();
	test_irgen_unused_static();
	test_irgen_undefined_static();
	test_irgen_unused_in_header();
	test_irgen_old_style();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_irgen_stmt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
