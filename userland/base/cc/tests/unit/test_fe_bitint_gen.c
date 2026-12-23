/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the code for bit-precise integer types: the canonical
 * form of values in their containers, run through the IR interpreter on
 * the three targets, and the code the x86_64 tools make for them run on the host ([C23] 6.2.5, 6.2.6.2, [X64], [AAPCS64]).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_obj.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"
#include "tests/x64run.h"

/* The targets the interpreter runs the programs for. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

/* How many targets target_names holds. */
#define TARGET_COUNT 3

/* Whether the generated x86_64 code can be run here: the host is x86_64. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/*
 * A C23 program compiled for x86_64, assembled and loaded into executable memory of the host.
 */
struct host_program {
	struct fe_test_unit unit;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
};

static void use_c23(struct fe_test_unit *unit);
static int run_program(const char *target, const char *source, int optimize, int *exit_status);
static void check_run(const char *source, int expected);
static void check_runs(const char *const *sources, const int *expected, unsigned count);
static int host_load(struct host_program *program, const char *source, const struct x64run_import *imports, size_t import_count);
static void *host_symbol(struct host_program *program, const char *name);
static unsigned char host_leaf(void);
static void host_unload(struct host_program *program);

static void test_bitint_wrap_unsigned(void);
static void test_bitint_signed_values(void);
static void test_bitint_shift_normalize(void);
static void test_bitint_same_ir_conversion(void);
static void test_bitint_memory_normalize(void);
static void test_bitint_call_abi(void);
static void test_bitint_varargs(void);
static void test_bitint_bitfield_access(void);
static void test_bitint_conversion_from_float(void);
static void test_bitint_compare_switch(void);
static void test_bitint_boundary_values(void);

/*
 * Makes the preprocessor and the front end of a unit follow C23.
 *
 * The test library opens every unit as C90, so the keyword table is built again after the options change.
 */
static void
use_c23(
	struct fe_test_unit *unit)
{
	/* The preprocessor reads its options when it scans, so changing them before the first token is enough. */
	unit->options.standard = FE_STD_C23;
	unit->pp_options.standard = PP_STD_C23;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Compiles source as C23 for target, optimizes it when optimize is nonzero, and runs main in the interpreter: 0, or -1 when the program does not translate or does not exit.
 *
 * The optimized run keeps values in registers that the plain one keeps in memory, so a value that was not brought to its canonical form
 * before it was kept shows there.
 */
static int
run_program(
	const char *target,
	const char *source,
	int optimize,
	int *exit_status)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int outcome;

	*exit_status = -1;

	/* Translates the unit. */
	status = fe_test_open(&unit, target, source, 0);
	if (status != 0)
		return -1;

	use_c23(&unit);
	status = fe_test_compile(&unit);
	if (status != 0) {
		printf("  translation failed on %s: %s", target, source);
		fe_test_close(&unit);
		return -1;
	}

	/* The optimizer works on the module the front end made. */
	if (optimize != 0)
		ir_opt_run(&unit.module, 1);

	/* Runs main; only a normal exit counts. */
	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	outcome = -1;
	if (result.status == IR_INTERP_EXIT) {
		*exit_status = result.exit_code & 255;
		outcome = 0;
	} else {
		printf("  the run did not exit: %s\n", result.message);
	}

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded when main exited. */
	return outcome;
}

/*
 * Checks that the program source exits with expected (modulo 256) on every target, as translated and as optimized.
 */
static void
check_run(
	const char *source,
	int expected)
{
	unsigned target;
	int optimize;
	int exit_status;
	int status;

	/* Each target runs the program in the interpreter, without and with the optimizer. */
	for (optimize = 0;
	     optimize < 2;
	     optimize++) {
		for (target = 0;
		     target < TARGET_COUNT;
		     target++) {
			status = run_program(target_names[target], source, optimize, &exit_status);
			CHECK_I64(status, 0);
			if (status != 0)
				continue;

			if (exit_status != (expected & 255))
				printf("  on %s, optimize %d: %s", target_names[target], optimize, source);

			CHECK_I64(exit_status, expected & 255);
		}
	}
}

/*
 * Checks every program of a list against its expected exit status.
 */
static void
check_runs(
	const char *const *sources,
	const int *expected,
	unsigned count)
{
	unsigned index;

	/* One program after the other. */
	for (index = 0;
	     index < count;
	     index++)
		check_run(sources[index], expected[index]);
}

/*
 * Compiles source for x86_64 under C23, assembles it and loads the object into the host, with imports resolved: 0, or -1.
 *
 * The caller closes a loaded program with host_unload.
 */
static int
host_load(
	struct host_program *program,
	const char *source,
	const struct x64run_import *imports,
	size_t import_count)
{
	char message[256];
	int status;

	/* Generated code can only be run on a host of the same machine. */
	if (host_is_x86_64 == 0) {
		printf("SKIP host_load: the host is not x86_64\n");
		CHECK(host_is_x86_64 != 0);
		return -1;
	}

	/* Translates the program. */
	status = fe_test_open(&program->unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	use_c23(&program->unit);
	status = fe_test_compile(&program->unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&program->unit);
		return -1;
	}

	/* Writes the assembly of every function. */
	zc_buf_init(&program->text);
	status = cg_compile(&program->unit.module, 0, &program->text, &program->unit.diag);
	CHECK_I64(status, 0);

	/* Assembles the text into an object. */
	zc_obj_init(&program->obj, &zc_target_x86_64);
	status = as_assemble("unit.s", (const char *)program->text.data, program->text.length, &zc_target_x86_64, &program->obj, &program->unit.diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	/* Loads the object into executable memory. */
	message[0] = '\0';
	status = x64run_load(&program->obj, imports, import_count, &program->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0) {
		zc_obj_free(&program->obj);
		zc_buf_free(&program->text);
		fe_test_close(&program->unit);
		return -1;
	}

	/* Succeeded: the functions can be called. */
	return 0;
}

/*
 * Returns the host address of the function name of a loaded program, or NULL.
 */
static void *
host_symbol(
	struct host_program *program,
	const char *name)
{
	void *address;

	address = x64run_symbol(&program->image, &program->obj, name);
	CHECK(address != NULL);

	/* Succeeded: the address, or NULL after the failed check. */
	return address;
}

/*
 * Frees a loaded program.
 */
static void
host_unload(
	struct host_program *program)
{
	x64run_unload(&program->image);
	zc_obj_free(&program->obj);
	zc_buf_free(&program->text);
	fe_test_close(&program->unit);
}

/*
 * A host function that returns 0xff in the byte a result of unsigned _BitInt(3) is in: the bits above the low 3 are not a canonical value.
 */
static unsigned char
host_leaf(void)
{
	return 0xff;
}

/*
 * Checks the wrap of unsigned bit-precise arithmetic.
 *
 * Values referenced: [C23] 6.2.5 (an unsigned operation wraps modulo 2^N), 6.3.1.8 (no promotion of a bit-precise operand: a
 * product of two unsigned _BitInt(4) is unsigned _BitInt(4), a product with an int is int).
 */
static void
test_bitint_wrap_unsigned(void)
{
	static const char *const sources[] = {
		/* 7 + 1 in 3 bits, through the conversion of the int sum back to the parameter's type */
		"unsigned _BitInt(3) f(unsigned _BitInt(3) a) { return a + 1; }\nint main(void) { return f(7); }\n",
		/* the same sum of two operands of the bit-precise type itself */
		"unsigned _BitInt(3) f(unsigned _BitInt(3) a, unsigned _BitInt(3) b) { return a + b; }\nint main(void) { return f(7, 1); }\n",
		/* 0 - 1 in 5 bits */
		"unsigned _BitInt(5) g(void) { unsigned _BitInt(5) x = 0; x--; return x; }\nint main(void) { return g(); }\n",
		/* the prefix and the compound forms */
		"int main(void) { unsigned _BitInt(5) x = 31; ++x; return x; }\n",
		"int main(void) { unsigned _BitInt(5) x = 30; x += 3; return x; }\n",
		"int main(void) { unsigned _BitInt(5) x = 2; x -= 3; return x; }\n",
		"int main(void) { unsigned _BitInt(5) x = 17; x *= 3; return x; }\n",
		/* the complement and the negation of unsigned values */
		"int main(void) { return ~(unsigned _BitInt(3))0; }\n",
		"int main(void) { unsigned _BitInt(3) z = 0; return ~z; }\n",
		"int main(void) { unsigned _BitInt(3) one = 1; return -one; }\n",
		/* the product with an int is an int */
		"int main(void) { return (unsigned _BitInt(4))3 * 6; }\n",
		/* the product of two of the type wraps at 4 bits: 18 mod 16 */
		"int main(void) { unsigned _BitInt(4) a = 3, b = 6; unsigned _BitInt(4) c = a * b; return c; }\n",
		"int main(void) { unsigned _BitInt(4) a = 3, b = 6; return a * b; }\n",
		"int main(void) { return (unsigned _BitInt(4))3 * (unsigned _BitInt(4))6; }\n",
		/* a 32-bit and a 40-bit type, whose containers are 4 and 8 bytes */
		"int main(void) { unsigned _BitInt(31) a = 0x7fffffff; a++; return a == 0; }\n",
		"int main(void) { unsigned _BitInt(40) a = 0xffffffffff; a++; return a == 0; }\n",
		"int main(void) { unsigned _BitInt(1) a = 1; a++; return a; }\n",
		/* values that stay in registers: the result of a difference, of a step, of a conversion from an int */
		"int main(void) { unsigned _BitInt(3) a = 0, b = 1; return a - b; }\n",
		"int main(void) { unsigned _BitInt(5) x = 0; return --x; }\n",
		"int main(void) { unsigned _BitInt(5) x = 31; return ++x; }\n",
		"int main(void) { unsigned _BitInt(5) x = 31; return x++; }\n",
		"int main(void) { unsigned _BitInt(5) x = 31; x++; return x; }\n",
		"int main(void) { int n = 9; return (unsigned _BitInt(3))n; }\n",
		"int main(void) { int n = 9; unsigned _BitInt(3) a = n; return a; }\n",
		"int main(void) { unsigned _BitInt(3) a = 9; return a; }\n",
		"int main(void) { unsigned _BitInt(3) a = 5, b = 6; return a * b; }\n",
		"int main(void) { unsigned _BitInt(3) a = 5, b = 6; return (unsigned _BitInt(3))(a + b); }\n"
	};
	/* 0 - 1 = 7; 0 - 1 = 31; 31 + 1 = 0; the value of x++ is the old 31; 9 mod 8 = 1; 5 * 6 = 30 mod 8 = 6; 11 mod 8 = 3 */
	static const int expected[] = {0, 0, 31, 0, 1, 31, 19, 7, 7, 7, 18, 2, 2, 2, 1, 1, 0, 7, 31, 0, 31, 0, 1, 1, 1, 6, 3};

	check_runs(sources, expected, 27);
}

/*
 * Checks signed bit-precise values.
 *
 * Values referenced: [C23] 6.2.6.2 (the sign bit and the value bits), 6.5.8 (the right shift of a negative value is implementation-defined; ours shifts the sign in).
 */
static void
test_bitint_signed_values(void)
{
	static const char *const sources[] = {
		"_BitInt(4) f(void) { _BitInt(4) a = -8; return a; }\nint main(void) { return f(); }\n",
		"int main(void) { _BitInt(4) b = 7; b = -b; return b; }\n",
		"int main(void) { return (_BitInt(4))-1 >> 1; }\n",
		"int main(void) { _BitInt(4) a = -1; return a >> 1; }\n",
		"int main(void) { _BitInt(4) a = -8; return a >> 2; }\n",
		"int main(void) { return (int)(_BitInt(4))-1; }\n",
		"int main(void) { _BitInt(4) a = -1; return (int)a; }\n",
		"int main(void) { _BitInt(4) a = -1; return (unsigned char)a; }\n",
		"int main(void) { _BitInt(4) a = 5; a += 4; return a; }\n",
		"int main(void) { _BitInt(4) a = 5; a *= 3; return a; }\n",
		"int main(void) { _BitInt(33) a = -1; return a == -1; }\n",
		"int main(void) { _BitInt(33) a = 0x7fffffff; a = a + a + 1; return a == 0xffffffffLL; }\n",
		"int main(void) { int n = 9; return (_BitInt(4))n; }\n",
		"int main(void) { int n = 100; return (_BitInt(7))n; }\n",
		"int main(void) { int n = 5000; return (_BitInt(12))n == 904; }\n",
		"int main(void) { int n = 2048; return (_BitInt(12))n == -2048; }\n",
		"int main(void) { _BitInt(4) a = 7; return -a; }\n",
		"int main(void) { _BitInt(4) a = -7; return -a; }\n",
		"int main(void) { _BitInt(4) a = 5; return ~a; }\n"
	};
	/* 5 + 4 = 9 converts to -7 in 4 bits, 5 * 3 = 15 to -1; 0x7fffffff * 2 + 1 = 2^32 - 1 is the largest 33-bit value */
	/* 9 in 4 bits is -7; 100 in 7 bits is -28; 5000 = 4096 + 904; 2048 in 12 bits is -2048; -7 is -7 and 7 is 7; ~5 = -6 (the negation of -8 overflows and is not tried) */
	static const int expected[] = {-8, -7, -1, -1, -2, -1, -1, 255, -7, -1, 1, 1, -7, -28, 1, 1, -7, 7, -6};

	check_runs(sources, expected, 19);
}

/*
 * Checks the canonical form after a shift.
 *
 * Values referenced: [C23] 6.5.8p4 (E1 << E2 is E1 times 2^E2 reduced modulo one more than the maximum of the type), 6.5.8p3 (a count not below the width is undefined: not tried).
 */
static void
test_bitint_shift_normalize(void)
{
	static const char *const sources[] = {
		"unsigned _BitInt(6) f(void) { unsigned _BitInt(6) s = 0x20; s <<= 1; return s; }\nint main(void) { return f(); }\n",
		"unsigned _BitInt(6) f(void) { unsigned _BitInt(6) t = 0x21; t <<= 1; return t; }\nint main(void) { return f(); }\n",
		"int main(void) { unsigned _BitInt(6) t = 0x21; unsigned _BitInt(6) r = t << 1; return r; }\n",
		"int main(void) { unsigned _BitInt(6) t = 0x21; return t << 1; }\n",
		"int main(void) { unsigned _BitInt(6) t = 0x30; return t >> 4; }\n",
		"int main(void) { _BitInt(6) t = 0x0f; t <<= 1; return t; }\n",
		"int main(void) { _BitInt(6) t = 1; t <<= 4; return t; }\n"
	};
	/* 0x40 mod 64 = 0; 0x42 mod 64 = 2; 0x0f << 1 = 30; 1 << 4 = 16 (shifts that overflow a signed type are undefined and not tried) */
	static const int expected[] = {0, 2, 2, 2, 3, 30, 16};

	check_runs(sources, expected, 7);
}

/*
 * Checks conversions between types of one container.
 *
 * Values referenced: [C23] 6.3.1.3 (conversion of an integer to an unsigned type: modulo 2^N; to a signed type: implementation-defined, ours is the wrap).
 */
static void
test_bitint_same_ir_conversion(void)
{
	static const char *const sources[] = {
		"int main(void) { _BitInt(7) a = -1; return (unsigned _BitInt(7))a; }\n",
		"int main(void) { return (unsigned _BitInt(7))(_BitInt(7))-1; }\n",
		"int main(void) { int x = -1; return (unsigned _BitInt(31))x == 0x7fffffff; }\n",
		"int main(void) { int x = -1; unsigned _BitInt(31) y = x; return y == 0x7fffffff; }\n",
		"int main(void) { unsigned x = 0x80000001u; _BitInt(31) y = x; return y == 1; }\n",
		"int main(void) { unsigned x = 0xc0000000u; _BitInt(31) y = x; return y == -0x40000000; }\n",
		"int main(void) { unsigned _BitInt(7) a = 100; _BitInt(7) b = a; return b; }\n",
		"int main(void) { _BitInt(7) a = 3; unsigned _BitInt(12) c = a; return c == 3; }\n",
		"int main(void) { _BitInt(7) a = -3; unsigned _BitInt(12) c = a; return c == 4093; }\n",
		"int main(void) { unsigned _BitInt(12) c = 4093; _BitInt(7) a = c; return a; }\n",
		"int main(void) { signed char c = -1; unsigned _BitInt(8) u = c; return u; }\n",
		"int main(void) { long long v = -1; unsigned _BitInt(40) u = v; return u == 0xffffffffff; }\n",
		/* values that stay in registers */
		"int main(void) { _BitInt(7) a = -3; return (unsigned _BitInt(12))a == 4093; }\n",
		"int main(void) { unsigned _BitInt(12) c = 4093; return (_BitInt(7))c; }\n",
		"int main(void) { long long v = -1; return (unsigned _BitInt(40))v == 0xffffffffff; }\n",
		"int main(void) { long long v = 0x10000000001; return (_BitInt(40))v == 1; }\n",
		"int main(void) { _BitInt(7) a = -1; return (unsigned _BitInt(7))a == 127; }\n",
		"int main(void) { unsigned _BitInt(7) a = 127; return (_BitInt(7))a == -1; }\n",
		/* a narrower type of the same signedness */
		"int main(void) { unsigned _BitInt(7) a = 100; return (unsigned _BitInt(5))a; }\n",
		"int main(void) { _BitInt(7) a = 40; return (_BitInt(5))a; }\n",
		"int main(void) { unsigned _BitInt(12) a = 100; return (unsigned _BitInt(5))a; }\n",
		"int main(void) { _BitInt(12) a = -100; return (_BitInt(5))a; }\n",
		"int main(void) { unsigned _BitInt(40) a = 0x20000000fULL; return (unsigned _BitInt(33))a == 0xf; }\n",
		"int main(void) { _BitInt(40) a = 0x180000000LL; return (_BitInt(33))a == -0x80000000LL; }\n"
	};
	/* 127; 127; 1; 1; 0x80000001 mod 2^31 = 1; 0xc0000000 mod 2^31 = 0x40000000 = -2^30 in 31 bits;
	 * 100 as 7 bits is 1100100, sign bit set: -28; 3; 4093 = 0xffd; 4093 = 0b111111111101, low 7 bits 1111101 = -3; 255;
	 * the registers-only forms give the same; 100 = 1100100 keeps 00100 = 4 in 5 bits, 40 = 101000 keeps 01000 = 8, -100 = ...10011100 keeps 11100 = -4;
	 * 2^33 + 15 keeps 15 in 33 bits, 0x180000000 has bit 32 set, which is the sign bit of 33 bits: 0x180000000 - 2^33 = -2^31 */
	static const int expected[] = {127, 127, 1, 1, 1, 1, -28, 1, 1, -3, 255, 1, 1, -3, 1, 1, 1, 1, 4, 8, 4, -4, 1, 1};

	check_runs(sources, expected, 24);
}

/*
 * Checks the canonical form of a value read from memory.
 *
 * Values referenced: [C23] 6.2.6.2 (the sign bit and the value bits), [X64] (the bits of _BitInt(N) outside N are unspecified).
 */
static void
test_bitint_memory_normalize(void)
{
	static const char *const sources[] = {
		"int main(void) { union { unsigned char c; unsigned _BitInt(3) b; } u; u.c = 0xff; return u.b; }\n",
		"int main(void) { union { unsigned char c; _BitInt(3) b; } v; v.c = 0x0b; return v.b; }\n",
		"int main(void) { union { unsigned char c; _BitInt(3) b; } v; v.c = 0x0c; return v.b; }\n",
		"int main(void) { union { unsigned char c; unsigned _BitInt(3) b; } u; u.c = 0xff; unsigned _BitInt(3) r = u.b + 1; return r; }\n",
		"int main(void) { union { unsigned char c; unsigned _BitInt(3) b; } u; u.c = 0xff; u.b++; return u.b; }\n",
		"int main(void) { union { unsigned char c; unsigned _BitInt(3) b; } u; u.c = 0xf0; u.b += 1; return u.b; }\n",
		"int main(void) { union { unsigned short c; _BitInt(12) b; } v; v.c = 0xf800; return v.b == -2048; }\n",
		"int main(void) { union { unsigned short c; _BitInt(12) b; } v; v.c = 0x17ff; return v.b == 0x7ff; }\n",
		"int main(void) { union { unsigned int c; unsigned _BitInt(17) b; } u; u.c = 0xffffffffu; return u.b == 0x1ffff; }\n",
		"int main(void) { union { unsigned long long c; _BitInt(40) b; } u; u.c = 0x8000000000ull; return u.b == -0x8000000000ll; }\n"
	};
	/* 0xff -> 111 = 7; 0x0b -> 011 = 3; 0x0c -> 100 = -4; 0xff has low bits 111, + 1 = 8 -> 0 (the int sum converted to 3 bits);
	 * ++ on 111 -> 0; 0xf0 has low bits 000, + 1 -> 1; 0xf800 has the low 12 bits 0x800 = -2048; 0x17ff has 0x7ff = 2047;
	 * the low 17 bits of 0xffffffff are 0x1ffff; bit 39 is the sign bit of 40 bits */
	static const int expected[] = {7, 3, -4, 0, 0, 1, 1, 1, 1, 1};

	check_runs(sources, expected, 10);
}

/*
 * Checks bit-precise arguments and results of calls.
 *
 * The callee is run on the host with a value whose bits outside the N are not what a canonical value has: the callee takes only the N
 * bits it was given and the caller takes only the N bits it got back.
 *
 * Values referenced: [X64] (arguments of type _BitInt(N) with N <= 64 are in the INTEGER class; the bits outside N are unspecified).
 */
static void
test_bitint_call_abi(void)
{
	static const char *const sources[] = {
		"_BitInt(7) id(_BitInt(7) x) { return x; }\nint main(void) { return id(-5); }\n",
		"unsigned _BitInt(7) id(unsigned _BitInt(7) x) { return x; }\nint main(void) { return id(100); }\n",
		"_BitInt(7) id(_BitInt(7) x) { return x; }\nint main(void) { _BitInt(7) v = -64; return id(v) == -64; }\n",
		"unsigned _BitInt(12) add(unsigned _BitInt(12) a, unsigned _BitInt(12) b) { return a + b; }\nint main(void) { return add(4095, 1) == 0; }\n"
	};
	static const int expected[] = {-5, 100, 1, 1};
	struct host_program program;
	struct x64run_import imports[1];
	signed char (*id7)(int);
	unsigned char (*uid3)(int);
	signed char (*neg5)(int);
	int (*call_leaf)(void);
	unsigned char (*sum3)(int, int);
	unsigned char (*leaf_function)(void);
	void *address;
	int status;

	check_runs(sources, expected, 4);

	/* A caller that sets the bits outside the 7 of an argument: the callee still returns -5, the 7 bits 1111011. */
	status = host_load(&program, "_BitInt(7) id(_BitInt(7) x) { return x; }\n"
	    "unsigned _BitInt(3) uid(unsigned _BitInt(3) x) { return x; }\n"
	    "_BitInt(5) neg(_BitInt(5) x) { return -x; }\n"
	    "unsigned _BitInt(3) sum(unsigned _BitInt(3) a, unsigned _BitInt(3) b) { return a + b; }\n", NULL, 0);
	if (status == 0) {
		address = host_symbol(&program, "id");
		if (address != NULL) {
			memcpy(&id7, &address, sizeof(address));
			CHECK_I64(id7(0x12345600 | 0x7b), -5);
			CHECK_I64(id7(0x12345600 | 0xfb), -5);
			CHECK_I64(id7(0x12345600 | 0x3f), 63);
			CHECK_I64(id7(0x12345600 | 0x40), -64);
		}

		address = host_symbol(&program, "uid");
		if (address != NULL) {
			memcpy(&uid3, &address, sizeof(address));
			CHECK_I64(uid3(0x12345600 | 0xff), 7);
			CHECK_I64(uid3(0x12345600 | 0xf8), 0);
		}

		address = host_symbol(&program, "neg");
		if (address != NULL) {
			memcpy(&neg5, &address, sizeof(address));
			CHECK_I64(neg5(0x12345600 | 0xe5), -5);
			CHECK_I64(neg5(0x12345600 | 0x01), -1);
		}

		/* The sum of 7 and 1 in 3 bits is 0, though the arguments carry other bits above the 3. */
		address = host_symbol(&program, "sum");
		if (address != NULL) {
			memcpy(&sum3, &address, sizeof(address));
			CHECK_I64(sum3(0xf7, 0x31), 0);
			CHECK_I64(sum3(0x5a, 0x1d), 7);
		}

		host_unload(&program);
	}

	/* A callee that returns bits outside the 3 is read as the 3 bits: leaf() returns 0xff, which is 7. */
	imports[0].name = "leaf";
	imports[0].address = NULL;
	leaf_function = host_leaf;
	memcpy(&imports[0].address, &leaf_function, sizeof(leaf_function));

	status = host_load(&program, "unsigned _BitInt(3) leaf(void);\nint call(void) { return leaf(); }\n"
	    "int call_plus(void) { return leaf() + 1; }\n", imports, 1);
	if (status == 0) {
		address = host_symbol(&program, "call");
		if (address != NULL) {
			memcpy(&call_leaf, &address, sizeof(address));
			CHECK_I64(call_leaf(), 7);
		}

		address = host_symbol(&program, "call_plus");
		if (address != NULL) {
			memcpy(&call_leaf, &address, sizeof(address));
			CHECK_I64(call_leaf(), 8);
		}

		host_unload(&program);
	}
}

/*
 * Checks a bit-precise variadic argument.
 *
 * Values referenced: [X64] (the argument is INTEGER class, in a register or an eightbyte of the stack).
 */
static void
test_bitint_varargs(void)
{
	static const char *const sources[] = {
		"long long f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); _BitInt(12) v = __builtin_va_arg(ap, _BitInt(12)); __builtin_va_end(ap); return v; }\n"
		"int main(void) { return (int)f(1, (_BitInt(12))-100); }\n",
		"long long f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); unsigned _BitInt(12) v = __builtin_va_arg(ap, unsigned _BitInt(12)); __builtin_va_end(ap); return v; }\n"
		"int main(void) { return (int)f(1, (unsigned _BitInt(12))200); }\n",
		"long long f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); unsigned _BitInt(3) v = __builtin_va_arg(ap, unsigned _BitInt(3)); __builtin_va_end(ap); return v; }\n"
		"int main(void) { return (int)f(1, (unsigned _BitInt(3))5); }\n",
		/* the value of the argument used without a store: widened from the bits the argument has */
		"long long f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); long long r = __builtin_va_arg(ap, _BitInt(12)); __builtin_va_end(ap); return r; }\n"
		"int main(void) { return (int)f(1, (_BitInt(12))-100); }\n",
		"int f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); int r = __builtin_va_arg(ap, unsigned _BitInt(12)) + 0; __builtin_va_end(ap); return r; }\n"
		"int main(void) { return f(1, (unsigned _BitInt(12))200); }\n"
	};
	static const int expected[] = {-100, 200, 5, -100, 200};
	struct host_program program;
	int64_t (*get)(int, int64_t);
	int64_t junk;
	void *address;
	int status;

	check_runs(sources, expected, 5);

	junk = ((int64_t)0x12345678 << 32) + 0x90007abcUL;

	/* The caller fills the whole eightbyte with other bits: only the low 12 are the value, 0xabc, which is -1348 as 12 signed bits. */
	status = host_load(&program, "long long f(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); _BitInt(12) v = __builtin_va_arg(ap, _BitInt(12)); __builtin_va_end(ap); return v; }\n"
	    "long long g(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); unsigned _BitInt(12) v = __builtin_va_arg(ap, unsigned _BitInt(12)); __builtin_va_end(ap); return v; }\n"
	    "long long h(int n, ...) { __builtin_va_list ap; __builtin_va_start(ap, n); long long r = __builtin_va_arg(ap, _BitInt(12)); __builtin_va_end(ap); return r; }\n", NULL, 0);
	if (status == 0) {
		address = host_symbol(&program, "f");
		if (address != NULL) {
			memcpy(&get, &address, sizeof(address));
			CHECK_I64(get(1, junk), -1348);
			CHECK_I64(get(1, 0x7ff), 2047);
		}

		address = host_symbol(&program, "g");
		if (address != NULL) {
			memcpy(&get, &address, sizeof(address));
			CHECK_I64(get(1, junk), 0xabc);
		}

		address = host_symbol(&program, "h");
		if (address != NULL) {
			memcpy(&get, &address, sizeof(address));
			CHECK_I64(get(1, junk), -1348);
		}

		host_unload(&program);
	}
}

/*
 * Checks bit-precise bit-field access.
 *
 * Values referenced: [C23] 6.7.3.2 (a bit-field of bit-precise type), 6.3.1.1 (a bit-field of _BitInt type has that type).
 */
static void
test_bitint_bitfield_access(void)
{
	static const char *const sources[] = {
		"int main(void) { struct { unsigned _BitInt(7) a : 3; } s = {0}; s.a = 9; return s.a; }\n",
		"int main(void) { struct { _BitInt(7) a : 3; } s = {0}; s.a = 5; return s.a; }\n",
		"int main(void) { struct { _BitInt(10) b : 10; } s = {0}; s.b = -3; return s.b; }\n",
		"int main(void) { struct { unsigned _BitInt(7) a : 3; unsigned _BitInt(7) c : 4; } s = {0}; s.c = 13; s.a = 6; return s.c * 8 + s.a; }\n",
		"int main(void) { struct { unsigned _BitInt(7) a : 3; } s = {0}; s.a = 7; s.a++; return s.a; }\n",
		"int main(void) { struct { _BitInt(7) a : 3; } s = {0}; s.a = 3; s.a += 1; return s.a; }\n"
	};
	/* 9 in 3 bits is 1; 5 = 101 is -3; -3; c = 13, a = 6: 13 * 8 + 6 = 110; 7 + 1 = 8 -> 0; 3 + 1 = 4 = 100 -> -4 */
	static const int expected[] = {1, -3, -3, 110, 0, -4};

	check_runs(sources, expected, 6);
}

/*
 * Checks conversions from floating types.
 *
 * Values referenced: [C23] 6.3.1.4p1 (a floating value converts to an integer type by truncation toward zero).
 */
static void
test_bitint_conversion_from_float(void)
{
	static const char *const sources[] = {
		"int main(void) { return (unsigned _BitInt(5))31.9; }\n",
		"int main(void) { return (_BitInt(5))-16.5; }\n",
		"int main(void) { double d = 31.9; return (unsigned _BitInt(5))d; }\n",
		"int main(void) { double d = -16.5; return (_BitInt(5))d; }\n",
		"int main(void) { double d = 15.5; unsigned _BitInt(5) u = d; return u; }\n",
		"int main(void) { float f = -1.5f; _BitInt(20) v = f; return v == -1; }\n",
		"int main(void) { _BitInt(5) v = -16; double d = v; return d == -16.0; }\n",
		"int main(void) { unsigned _BitInt(5) v = 31; double d = v; return d == 31.0; }\n"
	};
	static const int expected[] = {31, -16, 31, -16, 15, 1, 1, 1};

	check_runs(sources, expected, 8);
}

/*
 * Checks comparisons and switch on bit-precise values.
 *
 * Values referenced: [C23] 6.5.9 and 6.5.10 (the relational and equality operators), 6.8.5 (the controlling expression of a switch).
 */
static void
test_bitint_compare_switch(void)
{
	static const char *const sources[] = {
		"int main(void) { switch ((unsigned _BitInt(2))3) { case 3: return 1; default: return 0; } }\n",
		"int main(void) { unsigned _BitInt(2) v = 3; switch (v) { case 0: return 5; case 3: return 1; default: return 0; } }\n",
		"int main(void) { _BitInt(3) v = -1; switch (v) { case -1: return 1; case 3: return 2; default: return 0; } }\n",
		"int main(void) { return (_BitInt(3))-1 < (_BitInt(3))0; }\n",
		"int main(void) { _BitInt(3) a = -1, b = 0; return a < b; }\n",
		"int main(void) { unsigned _BitInt(3) a = 7, b = 0; return a < b; }\n",
		"int main(void) { unsigned _BitInt(3) a = 7, b = 0; return a > b; }\n",
		"int main(void) { unsigned _BitInt(3) a = 7; return a == 7; }\n",
		"int main(void) { _BitInt(3) a = -1; return a == 7; }\n",
		"int main(void) { unsigned _BitInt(3) a = 0; a--; return a == 7; }\n"
	};
	static const int expected[] = {1, 1, 1, 1, 1, 0, 1, 1, 0, 1};

	check_runs(sources, expected, 10);
}

/*
 * Checks the operators that keep a canonical form: the boundary values of a signed and an unsigned type.
 *
 * The operators & | ^ >> / % get no instructions of their own to bring the result back to the canonical form, so a value at each end
 * of the range shows that none is needed.
 *
 * Values referenced: [C23] 6.2.6.2 (the sign bit and the value bits), 6.5.6 to 6.5.8 (the operators).
 */
static void
test_bitint_boundary_values(void)
{
	static const char *const sources[] = {
		/* -16 = 10000 and 15 = 01111 in 5 bits */
		"int main(void) { _BitInt(5) a = -16, b = 15; return a & b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a | b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a ^ b; }\n",
		"int main(void) { _BitInt(5) a = -16; return a >> 1; }\n",
		"int main(void) { _BitInt(5) a = -16; return a >> 4; }\n",
		"int main(void) { _BitInt(5) b = 15; return b >> 1; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a / b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a % b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return b / a; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return b % a; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a == b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return a < b; }\n",
		"int main(void) { _BitInt(5) a = -16, b = 15; return (_BitInt(5))(a & b) == 0; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 17; return a & b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 0; return a | b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 5; return a ^ b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31; return a >> 1; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31; return a >> 4; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 3; return a / b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 3; return a % b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 31; return a / b; }\n",
		"int main(void) { unsigned _BitInt(5) a = 31, b = 31; return a % b; }\n"
	};
	/* 00000; 11111 = -1; 11111 = -1; 11000 = -8; 11111 = -1; 00111 = 7; -16 / 15 = -1; -16 - (-1 * 15) = -1; 15 / -16 = 0; 15 % -16 = 15;
	 * unequal: 0; -16 < 15: 1; 0 == 0: 1; 31 & 17 = 17; 31; 31 ^ 5 = 26; 15; 1; 10; 1; 1; 0 */
	static const int expected[] = {0, -1, -1, -8, -1, 7, -1, -1, 0, 15, 0, 1, 1, 17, 31, 26, 15, 1, 10, 1, 1, 0};

	check_runs(sources, expected, 22);
}

/*
 * Checks the atomic operations of the standard on a bit-precise object.
 *
 * The sum of 63 and 1 in 7 bits is -64, and that of 127 and 1 in 7 unsigned bits is 0, whatever the size of the object is.
 *
 * Values referenced: [C23] 6.5.17.3 (compound assignment of an atomic object), 7.17.7.5 (atomic_fetch and modify: the operations are for
 * every atomic integer type, silently wrapping), 6.2.6.2 (the sign bit and the value bits).
 */
static void
test_bitint_atomic_standard(void)
{
	static const char *const sources[] = {
		/* the operators */
		"int main(void) { _Atomic _BitInt(7) a = 63; a += 1; return a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 63; return a += 1; }\n",
		"int main(void) { _Atomic _BitInt(7) a = -64; a -= 1; return a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 63; return ++a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 63; int o = a++; return o * 2 + a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = -64; return --a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = -64; int o = a--; return o + a; }\n",
		"int main(void) { _Atomic unsigned _BitInt(7) a = 127; a++; return a; }\n",
		"int main(void) { _Atomic unsigned _BitInt(7) a = 0; a -= 1; return a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 63; a ^= -1; return a; }\n",
		"int main(void) { _Atomic _BitInt(40) a = 0x7fffffffff; a += 1; return a == -0x8000000000; }\n",
		/* the operations of the header */
		"int main(void) { _Atomic _BitInt(7) a = 63; int o = __zcc_atomic_fetch_add(&a, 1, 5); return o * 2 + a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = -64; int o = __zcc_atomic_fetch_sub(&a, 1, 5); return o + a; }\n",
		"int main(void) { _Atomic unsigned _BitInt(7) a = 127; int o = __zcc_atomic_fetch_add(&a, 2, 5); return o + a; }\n",
		"int main(void) { _Atomic unsigned _BitInt(3) a = 0; __zcc_atomic_fetch_sub(&a, 1, 5); return a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 12; int o = __zcc_atomic_fetch_and(&a, 6, 5); return o * 2 + a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 12; int o = __zcc_atomic_fetch_or(&a, -64, 5); return o + a; }\n",
		"int main(void) { _Atomic _BitInt(7) a = 12; int o = __zcc_atomic_fetch_xor(&a, -1, 5); return o + a; }\n",
		"int main(void) { _Atomic _BitInt(40) a = 0x7fffffffff; __zcc_atomic_fetch_add(&a, 1, 5); return a == -0x8000000000; }\n",
		/* a width that fills its bytes */
		"int main(void) { _Atomic _BitInt(8) a = 127; __zcc_atomic_fetch_add(&a, 1, 5); return a; }\n",
		"int main(void) { _Atomic unsigned _BitInt(32) a = 0xffffffff; a += 2; return a; }\n"
	};
	/* 63 + 1 = 1000000 = -64; the value of the assignment is the same; -64 - 1 = 0111111 = 63; -64; 63 * 2 - 64 = 62; 63; -64 + 63 = -1;
	 * 127 + 1 = 0; 0 - 1 = 127; ~63 = -64; 2^39 - 1 + 1 = -2^39;
	 * 62; -1; 127 + 1 = 128; 111 = 7; 1100 & 0110 = 0100: 24 + 4 = 28; 12 + (-64 + 12) = -40; 12 + ~12 = -1; 1; -128; 1 */
	static const int expected[] = {-64, -64, 63, -64, 62, 63, -1, 0, 127, -64, 1, 62, -1, 128, 7, 28, -40, -1, 1, -128, 1};

	check_runs(sources, expected, 21);
}

/*
 * Checks an atomic read of a bit-precise object whose memory has other bits set outside the width.
 *
 * Values referenced: [X64] (the bits of _BitInt(N) outside N are unspecified in memory).
 */
static void
test_bitint_atomic_memory(void)
{
	static const char *const sources[] = {
		"int main(void) { union { unsigned char c; _Atomic unsigned _BitInt(3) b; } u; u.c = 0xf9; return u.b; }\n",
		"int main(void) { union { unsigned char c; _Atomic _BitInt(3) b; } u; u.c = 0x0c; return __zcc_atomic_load(&u.b, 5); }\n",
		"int main(void) { union { unsigned char c; _Atomic unsigned _BitInt(3) b; } u; u.c = 0xf9; return __zcc_atomic_exchange(&u.b, 0, 5); }\n",
		"int main(void) { union { unsigned char c; _Atomic unsigned _BitInt(3) b; } u; u.c = 0xf9; return __zcc_atomic_fetch_or(&u.b, 2, 5); }\n",
		"int main(void) { union { unsigned char c; _Atomic unsigned _BitInt(3) b; } u; u.c = 0xff; return u.b++ * 10 + u.b; }\n",
		"int main(void) { union { unsigned char c; _Atomic unsigned _BitInt(3) b; } u; u.c = 0xf9; return u.b |= 2; }\n",
		"int main(void) { union { unsigned char c; unsigned _BitInt(3) b; } u; u.c = 0xf9; return __atomic_load_n(&u.b, 5); }\n"
	};
	/* 11111001 has the low bits 001 = 1; 00001100 has 100 = -4; 1; 1; 111 = 7 wraps to 0: 70; 001 | 010 = 3; 1 */
	static const int expected[] = {1, -4, 1, 1, 70, 3, 1};

	check_runs(sources, expected, 7);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_bitint_wrap_unsigned();
	test_bitint_signed_values();
	test_bitint_shift_normalize();
	test_bitint_same_ir_conversion();
	test_bitint_memory_normalize();
	test_bitint_call_abi();
	test_bitint_varargs();
	test_bitint_bitfield_access();
	test_bitint_conversion_from_float();
	test_bitint_compare_switch();
	test_bitint_boundary_values();
	test_bitint_atomic_standard();
	test_bitint_atomic_memory();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_bitint_gen");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
