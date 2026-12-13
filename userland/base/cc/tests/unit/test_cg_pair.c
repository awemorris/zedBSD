/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the register pairs of 64-bit values.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* The class both halves get in these tests. */
#define PAIR_CLASS 3U

/* The IR registers of the test function, in the order they are made. */
#define V_INT		1U	/* I32 */
#define V_LONG_A	2U	/* I64 */
#define V_DOUBLE	3U	/* F64 */
#define V_BYTE		4U	/* I8 */
#define V_LONG_B	5U	/* I64 */
#define V_FLOAT		6U	/* F32 */
#define V_COUNT		6U

/* Two virtual registers of the function exist before the map is made. */
#define EXISTING_VREGS 2U

/* Accepts the 64-bit integer type only. */
static int
pair_integer(
	enum ir_type type)
{
	return type == IR_I64;
}

/* Accepts the 64-bit integer type and the double. */
static int
pair_integer_or_double(
	enum ir_type type)
{
	return type == IR_I64 || type == IR_F64;
}

/* The pieces one test needs: a module, an IR function with the six registers, and a machine function. */
struct fixture {
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *ir;
	struct zc_arena arena;
	struct cg_func func;
};

/* Makes the fixture: the IR registers I32, I64, F64, I8, I64 and F32, and a machine function with two registers of class 0. */
static void
fixture_start(
	struct fixture *fixture)
{
	uint32_t symbol;

	zc_diag_init(&fixture->diag, "test_cg_pair", stderr);
	ir_module_init(&fixture->module, &zc_target_i386, &fixture->diag);
	symbol = ir_symbol_get(&fixture->module, "f", IR_SYM_FUNCTION);
	fixture->ir = ir_func_new(&fixture->module, symbol, IR_VOID, NULL, 0);
	ir_vreg_new(fixture->ir, IR_I32);
	ir_vreg_new(fixture->ir, IR_I64);
	ir_vreg_new(fixture->ir, IR_F64);
	ir_vreg_new(fixture->ir, IR_I8);
	ir_vreg_new(fixture->ir, IR_I64);
	ir_vreg_new(fixture->ir, IR_F32);

	zc_arena_init(&fixture->arena, 4096);
	cg_func_init(&fixture->func, &fixture->arena, "f");
	cg_vreg_new(&fixture->func, 0);
	cg_vreg_new(&fixture->func, 0);
}

/* Frees the fixture. */
static void
fixture_end(
	struct fixture *fixture)
{
	cg_func_free(&fixture->func);
	zc_arena_free(&fixture->arena);
	ir_module_free(&fixture->module);
}

/* Checks the number, the order and the class of the registers a map makes for the 64-bit integers. */
static void
test_pair_map_integers(void)
{
	struct fixture fixture;
	struct cg_pair_map map;
	struct cg_pair pair;
	unsigned base;

	fixture_start(&fixture);
	cg_pair_map_init(&map, &fixture.func, fixture.ir, PAIR_CLASS, pair_integer);
	base = CG_VREG_BASE + EXISTING_VREGS;

	/* Two registers for each of the two I64 values, four in all, after the two that existed. */
	CHECK_U64(fixture.func.vreg_count, EXISTING_VREGS + 4);
	CHECK_U64(map.reg_class, PAIR_CLASS);

	/* The first value in the function takes the first two, the low half before the high half. */
	pair = cg_pair_of(&map, V_LONG_A);
	CHECK_U64(pair.low, base);
	CHECK_U64(pair.high, base + 1);
	pair = cg_pair_of(&map, V_LONG_B);
	CHECK_U64(pair.low, base + 2);
	CHECK_U64(pair.high, base + 3);

	/* Both halves have the class asked for; the registers that existed keep theirs. */
	CHECK_U64(cg_vreg_class(&fixture.func, base), PAIR_CLASS);
	CHECK_U64(cg_vreg_class(&fixture.func, base + 1), PAIR_CLASS);
	CHECK_U64(cg_vreg_class(&fixture.func, base + 2), PAIR_CLASS);
	CHECK_U64(cg_vreg_class(&fixture.func, base + 3), PAIR_CLASS);
	CHECK_U64(cg_vreg_class(&fixture.func, CG_VREG_BASE), 0);
	CHECK_U64(cg_vreg_class(&fixture.func, CG_VREG_BASE + 1), 0);

	/* Only the I64 registers are pairs: the double is not when the predicate does not accept it. */
	CHECK_I64(cg_pair_is(&map, V_INT), 0);
	CHECK_I64(cg_pair_is(&map, V_LONG_A), 1);
	CHECK_I64(cg_pair_is(&map, V_DOUBLE), 0);
	CHECK_I64(cg_pair_is(&map, V_BYTE), 0);
	CHECK_I64(cg_pair_is(&map, V_LONG_B), 1);
	CHECK_I64(cg_pair_is(&map, V_FLOAT), 0);

	/* No register, and one past the last, are not pairs. */
	CHECK_I64(cg_pair_is(&map, 0), 0);
	CHECK_I64(cg_pair_is(&map, V_COUNT + 1), 0);
	CHECK_I64(cg_pair_is(&map, 1000), 0);

	cg_pair_map_free(&map);
	fixture_end(&fixture);
}

/* Checks that the predicate decides, and that the order follows the IR registers. */
static void
test_pair_map_with_double(void)
{
	struct fixture fixture;
	struct cg_pair_map map;
	struct cg_pair pair;
	unsigned base;

	fixture_start(&fixture);
	cg_pair_map_init(&map, &fixture.func, fixture.ir, PAIR_CLASS, pair_integer_or_double);
	base = CG_VREG_BASE + EXISTING_VREGS;

	/* The double, the register between the two integers, takes the registers between theirs. */
	CHECK_U64(fixture.func.vreg_count, EXISTING_VREGS + 6);
	pair = cg_pair_of(&map, V_LONG_A);
	CHECK_U64(pair.low, base);
	CHECK_U64(pair.high, base + 1);
	pair = cg_pair_of(&map, V_DOUBLE);
	CHECK_U64(pair.low, base + 2);
	CHECK_U64(pair.high, base + 3);
	pair = cg_pair_of(&map, V_LONG_B);
	CHECK_U64(pair.low, base + 4);
	CHECK_U64(pair.high, base + 5);
	CHECK_I64(cg_pair_is(&map, V_DOUBLE), 1);
	CHECK_I64(cg_pair_is(&map, V_FLOAT), 0);

	cg_pair_map_free(&map);
	fixture_end(&fixture);
}

/* Accepts no type. */
static int
pair_none(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	return 0;
}

/* Checks that a function with no 64-bit value gets no registers. */
static void
test_pair_map_none(void)
{
	struct fixture fixture;
	struct cg_pair_map map;
	unsigned reg;

	/* A predicate that accepts nothing leaves the machine function alone. */
	fixture_start(&fixture);
	cg_pair_map_init(&map, &fixture.func, fixture.ir, PAIR_CLASS, pair_none);
	CHECK_U64(fixture.func.vreg_count, EXISTING_VREGS);
	for (reg = 0; reg <= V_COUNT; reg++)
		CHECK_I64(cg_pair_is(&map, reg), 0);
	cg_pair_map_free(&map);
	fixture_end(&fixture);

	/* An IR function that has no register has an empty map. */
	fixture_start(&fixture);
	fixture.ir->vreg_count = 0;
	cg_pair_map_init(&map, &fixture.func, fixture.ir, PAIR_CLASS, pair_integer);
	CHECK_U64(fixture.func.vreg_count, EXISTING_VREGS);
	for (reg = 0; reg < 8; reg++)
		CHECK_I64(cg_pair_is(&map, reg), 0);
	cg_pair_map_free(&map);
	fixture_end(&fixture);
}

/* Runs cg_pair_of on a register that is not a pair in a child and tells whether it aborted. */
static int
pair_of_aborts(
	ir_vreg vreg)
{
	struct fixture fixture;
	struct cg_pair_map map;
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		fixture_start(&fixture);
		cg_pair_map_init(&map, &fixture.func, fixture.ir, PAIR_CLASS, pair_integer);
		cg_pair_of(&map, vreg);
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;
	return 0;
}

/* Checks that asking for the pair of what is not a pair is an internal error. */
static void
test_pair_of_not_a_pair(void)
{
	CHECK_I64(pair_of_aborts(V_INT), 1);
	CHECK_I64(pair_of_aborts(V_DOUBLE), 1);
	CHECK_I64(pair_of_aborts(0), 1);
	CHECK_I64(pair_of_aborts(V_COUNT + 1), 1);
	CHECK_I64(pair_of_aborts(100000), 1);

	/* A register that is a pair does not abort. */
	CHECK_I64(pair_of_aborts(V_LONG_A), 0);
	CHECK_I64(pair_of_aborts(V_LONG_B), 0);
}

/* Checks the offsets of the halves in memory for each target. */
static void
test_pair_offsets(void)
{
	static const struct zc_target *const little[] = {
		&zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64, &zc_target_i386
	};
	static const struct zc_target *const big[] = {
		&zc_target_ppc32, &zc_target_ppc64, &zc_target_m68k
	};
	int64_t low;
	int64_t high;
	size_t index;

	/* The low half is at the lower address on little-endian targets. */
	for (index = 0; index < ZC_COUNTOF(little); index++) {
		low = -1;
		high = -1;
		cg_pair_offsets(little[index], &low, &high);
		CHECK_I64(low, 0);
		CHECK_I64(high, 4);
	}

	/* And at the higher one on big-endian targets. */
	for (index = 0; index < ZC_COUNTOF(big); index++) {
		low = -1;
		high = -1;
		cg_pair_offsets(big[index], &low, &high);
		CHECK_I64(low, 4);
		CHECK_I64(high, 0);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_pair_map_integers();
	test_pair_map_with_double();
	test_pair_map_none();
	test_pair_of_not_a_pair();
	test_pair_offsets();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_pair");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
