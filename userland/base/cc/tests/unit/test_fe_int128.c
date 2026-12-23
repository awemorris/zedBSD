/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 128-bit integer types __int128 and unsigned __int128
 * (an extension of the x86_64, arm64 and riscv64 targets): their size,
 * rank and predeclared names, the forms that are refused, the images of
 * static initializers, programs run through the IR interpreter on the three
 * targets, and x86_64 code run on the host to check the calling convention
 * and the runtime functions.
 *
 * Every expectation is worked out by hand from the arithmetic of 128 bits,
 * IEEE 754 binary64 and the psABI of x86-64 ([X64]), not from another
 * compiler.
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

/* The targets that have __int128. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

/* How many targets target_names holds. */
#define TARGET_COUNT 3

/* Targets without __int128. */
static const char *const refused_targets[] = {"i386", "ppc32", "ppc64", "m68k"};

/* How many targets refused_targets holds. */
#define REFUSED_COUNT 4

/* Whether the generated x86_64 code can be run here: the host is x86_64. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/*
 * A 128-bit value as two halves, low first: the x86-64 psABI passes and
 * returns it in the same registers as __int128, so the host side of the
 * tests needs no 128-bit type.
 */
struct wide_pair {
	uint64_t low;
	uint64_t high;
};

/*
 * A program compiled for x86_64, assembled and loaded into executable memory of the host.
 */
struct host_program {
	struct fe_test_unit unit;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
};

/*
 * One static object and its expected 16-byte image.
 */
struct image_case {
	const char *source;
	unsigned char bytes[16];
};

static void use_c23(struct fe_test_unit *unit);
static void check_source(const char *target, const char *source, unsigned long expected, const char *message);
static int run_program(const char *target, const char *source, int optimize, int *exit_status);
static void check_run(const char *source, int expected);
static int host_load(struct host_program *program, const char *source, const struct x64run_import *imports, size_t import_count);
static int host_function(struct host_program *program, const char *name, void *pointer);
static void host_unload(struct host_program *program);

static struct wide_pair pair_negate(struct wide_pair value);
static void pair_divide(struct wide_pair dividend, struct wide_pair divisor, struct wide_pair *quotient, struct wide_pair *remainder);
static struct wide_pair host_udivti3(struct wide_pair a, struct wide_pair b);
static struct wide_pair host_umodti3(struct wide_pair a, struct wide_pair b);
static struct wide_pair host_divti3(struct wide_pair a, struct wide_pair b);
static struct wide_pair host_modti3(struct wide_pair a, struct wide_pair b);
static double host_floattidf(struct wide_pair a);
static struct wide_pair host_fixdfti(double value);

static void test_int128_types(void);
static void test_int128_refused(void);
static void test_int128_enumerators_and_labels(void);
static void test_int128_static_images(void);
static void test_int128_programs(void);
static void test_int128_atomics(void);
static void test_int128_gnu_atomics(void);
static void test_int128_call_abi(void);
static void test_int128_varargs(void);
static void test_int128_runtime_calls(void);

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
 * Parses and checks source as C23 on target and compares the number of errors; message, when not NULL, is in the diagnostics.
 */
static void
check_source(
	const char *target,
	const char *source,
	unsigned long expected,
	const char *message)
{
	struct fe_test_unit unit;
	unsigned long found;
	unsigned long before;
	int status;

	before = check_failures;

	/* Opens the unit without code generation. */
	status = fe_test_open(&unit, target, source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_c23(&unit);
	fe_test_parse(&unit);

	/* The count of errors and the text of the diagnostic. */
	found = fe_test_error_count(&unit);
	CHECK_U64(found, expected);
	if (message != NULL)
		CHECK(fe_test_diag_contains(&unit, message));

	if (check_failures != before)
		printf("  on %s: %s\n  %.*s", target, source, (int)unit.diag_text.length, (const char *)unit.diag_text.data);

	fe_test_close(&unit);
}

/*
 * Compiles source as C23 for target, optimizes it when optimize is nonzero, and runs main in the interpreter: 0, or -1 when the program does not translate or does not exit.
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
 * Checks that the program source exits with expected (modulo 256) on every target with __int128, as translated and as optimized.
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
	for (optimize = 0; optimize < 2; optimize++) {
		for (target = 0; target < TARGET_COUNT; target++) {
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
 * Stores the host address of the function name in the function pointer at pointer: 1, or 0 after a failed check.
 */
static int
host_function(
	struct host_program *program,
	const char *name,
	void *pointer)
{
	void *address;

	address = x64run_symbol(&program->image, &program->obj, name);
	CHECK(address != NULL);
	if (address == NULL)
		return 0;

	/* A function pointer has the size of an object pointer on the host. */
	memcpy(pointer, &address, sizeof(address));

	/* Succeeded: the pointer is set. */
	return 1;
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
 * Returns the two's complement of a 128-bit value.
 */
static struct wide_pair
pair_negate(
	struct wide_pair value)
{
	struct wide_pair result;

	/* Inverts every bit and adds one; the carry reaches the high half only when the low half was zero. */
	result.low = ~value.low + 1U;
	result.high = ~value.high;
	if (value.low == 0)
		result.high += 1U;

	/* Succeeded: the negated value. */
	return result;
}

/*
 * Divides two unsigned 128-bit values by restoring division, one bit at a time.
 */
static void
pair_divide(
	struct wide_pair dividend,
	struct wide_pair divisor,
	struct wide_pair *quotient,
	struct wide_pair *remainder)
{
	struct wide_pair q;
	struct wide_pair r;
	int bit;
	uint64_t next;
	int borrow;

	q.low = 0;
	q.high = 0;
	r.low = 0;
	r.high = 0;

	/* Each bit of the dividend is shifted into the remainder, from the top. */
	for (bit = 127; bit >= 0; bit--) {
		r.high = (r.high << 1) | (r.low >> 63);
		r.low <<= 1;
		if (bit >= 64)
			next = (dividend.high >> (bit - 64)) & 1U;
		else
			next = (dividend.low >> bit) & 1U;

		r.low |= next;

		/* The divisor is subtracted when it fits. */
		if (r.high < divisor.high || (r.high == divisor.high && r.low < divisor.low))
			continue;

		borrow = 0;
		if (r.low < divisor.low)
			borrow = 1;

		r.low -= divisor.low;
		r.high -= divisor.high + (uint64_t)borrow;
		if (bit >= 64)
			q.high |= (uint64_t)1 << (bit - 64);
		else
			q.low |= (uint64_t)1 << bit;
	}

	*quotient = q;
	*remainder = r;
}

/*
 * The host's __udivti3: the unsigned quotient.
 */
static struct wide_pair
host_udivti3(
	struct wide_pair a,
	struct wide_pair b)
{
	struct wide_pair q;
	struct wide_pair r;

	pair_divide(a, b, &q, &r);

	/* Succeeded: the quotient. */
	return q;
}

/*
 * The host's __umodti3: the unsigned remainder.
 */
static struct wide_pair
host_umodti3(
	struct wide_pair a,
	struct wide_pair b)
{
	struct wide_pair q;
	struct wide_pair r;

	pair_divide(a, b, &q, &r);

	/* Succeeded: the remainder. */
	return r;
}

/*
 * The host's __divti3: the signed quotient, truncated toward zero.
 */
static struct wide_pair
host_divti3(
	struct wide_pair a,
	struct wide_pair b)
{
	struct wide_pair q;
	struct wide_pair r;
	int negative;

	/* Divides the magnitudes; the quotient is negative when the signs differ. */
	negative = 0;
	if ((a.high >> 63) != 0) {
		a = pair_negate(a);
		negative ^= 1;
	}

	if ((b.high >> 63) != 0) {
		b = pair_negate(b);
		negative ^= 1;
	}

	pair_divide(a, b, &q, &r);
	if (negative != 0)
		q = pair_negate(q);

	/* Succeeded: the quotient. */
	return q;
}

/*
 * The host's __modti3: the signed remainder, with the sign of the dividend.
 */
static struct wide_pair
host_modti3(
	struct wide_pair a,
	struct wide_pair b)
{
	struct wide_pair q;
	struct wide_pair r;
	int negative;

	/* Divides the magnitudes; the remainder follows the sign of the dividend. */
	negative = 0;
	if ((a.high >> 63) != 0) {
		a = pair_negate(a);
		negative = 1;
	}

	if ((b.high >> 63) != 0)
		b = pair_negate(b);

	pair_divide(a, b, &q, &r);
	if (negative != 0)
		r = pair_negate(r);

	/* Succeeded: the remainder. */
	return r;
}

/*
 * The host's __floattidf, exact for the values the tests use (powers of two and their negations).
 */
static double
host_floattidf(
	struct wide_pair a)
{
	double value;
	int negative;

	negative = 0;
	if ((a.high >> 63) != 0) {
		a = pair_negate(a);
		negative = 1;
	}

	value = (double)a.high * 18446744073709551616.0 + (double)a.low;
	if (negative != 0)
		value = -value;

	/* Succeeded: the value. */
	return value;
}

/*
 * The host's __fixdfti, for a value whose magnitude is below 2^127.
 */
static struct wide_pair
host_fixdfti(
	double value)
{
	struct wide_pair result;
	int negative;

	negative = 0;
	if (value < 0) {
		value = -value;
		negative = 1;
	}

	result.high = (uint64_t)(value / 18446744073709551616.0);
	result.low = (uint64_t)(value - (double)result.high * 18446744073709551616.0);
	if (negative != 0)
		result = pair_negate(result);

	/* Succeeded: the integer part. */
	return result;
}

/*
 * Checks the size, the alignment, the rank and the predeclared names of the 128-bit types.
 *
 * The rank of __int128 is above that of long long, and it holds every value of unsigned long long,
 * so the usual arithmetic conversions of the two give __int128.
 */
static void
test_int128_types(void)
{
	static const char *const sources[] = {
		/* the size, the alignment and the predeclared names, which a program may declare again */
		"_Static_assert(sizeof(__int128) == 16 && sizeof(unsigned __int128) == 16, \"\");\n"
		"_Static_assert(_Alignof(__int128) == 16 && _Alignof(unsigned __int128) == 16, \"\");\n"
		"_Static_assert(sizeof(__int128_t) == 16 && sizeof(__uint128_t) == 16, \"\");\n"
		"typedef __int128 __int128_t;\n",
		/* the usual arithmetic conversions */
		"_Static_assert(_Generic((__int128)1 + 1UL, __int128: 1, default: 0), \"\");\n"
		"_Static_assert(_Generic((__int128)1 + 1ULL, __int128: 1, default: 0), \"\");\n"
		"_Static_assert(_Generic((unsigned __int128)1 + -1, unsigned __int128: 1, default: 0), \"\");\n",
		/* the names of the types */
		"_Static_assert(_Generic((__int128_t)0, __int128: 1, default: 0), \"\");\n"
		"_Static_assert(_Generic((__uint128_t)0, unsigned __int128: 1, default: 0), \"\");\n"
		"_Static_assert(_Generic((signed __int128)0, __int128: 1, default: 0), \"\");\n",
		/* constant arithmetic at 128 bits: -21 >> 1 is -11, and 2^64 / 3 is sixteen fives */
		"_Static_assert((__int128)1 << 100 > 0, \"\");\n"
		"_Static_assert(((unsigned __int128)-1 >> 127) == 1, \"\");\n"
		"_Static_assert((((__int128)-7 * 3) >> 1) == -11, \"\");\n"
		"_Static_assert(((unsigned __int128)1 << 64) / 3 == 0x5555555555555555ULL, \"\");\n",
		/* an assertion only asks whether the condition is zero, so a value beyond 64 bits holds */
		"_Static_assert((unsigned __int128)1 << 127, \"\");\n"
		"_Static_assert((__int128)1 << 64, \"\");\n"
		"constexpr __int128 k = (__int128)1 << 100;\n"
		"_Static_assert(k, \"\");\n"
	};
	struct fe_test_unit unit;
	unsigned long found;
	unsigned target;
	unsigned index;
	int status;

	/* The types and their constant arithmetic on every target that has them. */
	for (index = 0; index < sizeof(sources) / sizeof(sources[0]); index++) {
		for (target = 0; target < TARGET_COUNT; target++)
			check_source(target_names[target], sources[index], 0, NULL);
	}

	/* A 128-bit condition whose two halves are zero fails: bit 127 shifted out, and a difference of equal values. */
	for (target = 0; target < TARGET_COUNT; target++) {
		check_source(target_names[target], "_Static_assert((unsigned __int128)1 << 127 << 1, \"\");\n", 1, "static assertion failed");
		check_source(target_names[target], "_Static_assert(((__int128)1 << 64) - ((__int128)1 << 64), \"\");\n", 1, "static assertion failed");
	}

	/* The other targets refuse the keyword. */
	for (target = 0; target < REFUSED_COUNT; target++)
		check_source(refused_targets[target], "__int128 x;\n", 1, "__int128 is not supported on this target");

	/* -pedantic reports the extension as a warning. */
	status = fe_test_open(&unit, "x86_64", "__int128 x;\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		found = fe_test_error_count(&unit);
		CHECK_U64(found, 0);
		CHECK(fe_test_diag_contains(&unit, "does not support __int128"));
		fe_test_close(&unit);
	}
}

/*
 * Checks the uses of a 128-bit integer that are refused, each with one error.
 */
static void
test_int128_refused(void)
{
	static const struct {
		const char *source;
		const char *message;
	} cases[] = {
		{ "void f(__int128 v) { switch (v) { default: break; } }\n", "switch on a 128-bit integer is not supported" },
		{ "struct S { __int128 b : 5; };\n", "128-bit integer type, which is not supported" },
		{ "void f(__int128 v) { __asm__(\"\" : : \"r\" (v)); }\n", "128-bit integer type, which is not supported" },
		{ "void f(void) { unsigned __int128 v; __asm__(\"\" : \"=m\" (v)); }\n", "128-bit integer type, which is not supported" },
		{ "enum E : __int128 { A };\n", "underlying type of an enumeration" },
		{ "int f(__int128 a, int *r) { return __builtin_add_overflow(a, 1, r); }\n", "does not support 128-bit integers" },
		{ "__attribute__((ms_abi)) __int128 f(void);\n", "cannot be returned from an ms_abi function" },
		{ "int a[(__int128)1 << 70];\n", "too large" },
		{ "long __int128 x;\n", NULL }
	};
	unsigned index;

	/* One unit per refused form. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		check_source("x86_64", cases[index].source, 1, cases[index].message);

	/* An ms_abi function may take a 128-bit argument: it travels by reference. */
	check_source("x86_64", "__attribute__((ms_abi)) void f(__int128 a);\n", 0, NULL);
}

/*
 * Checks 128-bit constants as enumerator values and case labels.
 *
 * Both take a constant that 64 bits hold whatever its sign, 2^63 to 2^64 - 1
 * in __int128 included.  An enumerator beyond that is an error, and a case
 * label is converted to the type of the controlling expression, with a
 * warning when no 64-bit type holds it.
 */
static void
test_int128_enumerators_and_labels(void)
{
	static const struct {
		const char *source;
		unsigned long errors;
		const char *message;
	} cases[] = {
		/* a fixed underlying type takes every value it holds, and no other */
		{ "enum E : unsigned long { A = (__int128)0xffffffffffffffffUL };\n_Static_assert(A == 0xffffffffffffffffUL, \"\");\n", 0, NULL },
		{ "enum E : unsigned long { A = (__int128)0x8000000000000000UL };\n_Static_assert(A == 0x8000000000000000UL, \"\");\n", 0, NULL },
		{ "enum E : long { A = -((__int128)1 << 63) };\n_Static_assert(A == -0x7fffffffffffffffL - 1, \"\");\n", 0, NULL },
		{ "enum E : long { A = (__int128)0x8000000000000000UL };\n", 1, NULL },
		{ "enum E : unsigned long { A = (__int128)-1 };\n", 1, NULL },
		{ "enum E : int { A = (__int128)1 << 32 };\n", 1, NULL },
		/* without one, the constants still have a type of at most 64 bits, inside the list too */
		{ "enum E { A = (__int128)0xffffffffffffffffUL, B = A > 0 };\n_Static_assert(A == 0xffffffffffffffffUL && B == 1, \"\");\n", 0, NULL },
		{ "enum E { A = (unsigned __int128)0xffffffffffffffffUL, B = A > 0 };\n_Static_assert(sizeof(enum E) == 8 && B == 1, \"\");\n", 0, NULL },
		{ "enum E { A = (__int128)-5, B = A < 0 };\n_Static_assert(A == -5 && B == 1, \"\");\n", 0, NULL },
		/* until the list ends a constant that int does not hold keeps the type of its expression, and the one after it takes that type */
		{ "enum { A = (__int128)0x80000000L, B = sizeof(A) };\n_Static_assert(B == 16 && sizeof(A) == 4, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)0x80000000L, B = A > -1 };\n_Static_assert(B == 1, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)0xffffffffffffffffUL, B = (A + 1) == 0 };\n_Static_assert(B == 0, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)0xffffffffffffffffUL, B = -A < 0 };\n_Static_assert(B == 1, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)0x7000000000000000L, B = (A * 4) > 0 };\n_Static_assert(B == 1, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)-0x80000001L, B = A < 0, C = A * 0x100000000L * 4 < 0 };\n_Static_assert(B == 1 && C == 1, \"\");\n", 0, NULL },
		{ "enum { A = (unsigned __int128)0xffffffffffffffffUL, B = -A > A };\n_Static_assert(B == 1, \"\");\n", 0, NULL },
		{ "enum { A = (__int128)0x7fffffffffffffffL, B, C = sizeof(B), D = B > 0 };\n_Static_assert(B == 0x8000000000000000UL && C == 16 && D == 1, \"\");\n", 0, NULL },
		/* a magnitude of more than 64 bits, on either side of zero */
		{ "enum E { A = (__int128)1 << 64 };\n", 1, "enumerator value is too large" },
		{ "enum E { A = -((__int128)1 << 64) };\n", 1, "enumerator value is too large" },
		{ "enum E { A = (unsigned __int128)-1 };\n", 1, "enumerator value is too large" },
		/* a label that 64 bits hold, and its duplicate after the conversion */
		{ "int f(unsigned long x) { switch (x) { case (__int128)0xffffffffffffffffUL: return 1; case -1: return 2; } return 0; }\n", 1, "duplicate" },
		/* a wider label converts: 2^64 to 0, and all ones to -1 */
		{ "int f(int x) { switch (x) { case (__int128)1 << 64: return 1; } return 0; }\n", 0, "case label value does not fit" },
		{ "int f(int x) { switch (x) { case -((__int128)1 << 64): return 1; } return 0; }\n", 0, "case label value does not fit" },
		{ "int f(int x) { switch (x) { case (__int128)1 << 64: return 1; case 0: return 2; } return 0; }\n", 1, "duplicate" }
	};
	static const char *const silent[] = {
		"int f(unsigned long x) { switch (x) { case (__int128)0x8000000000000000UL: return 1; } return 0; }\n",
		"int f(long x) { switch (x) { case -((__int128)1 << 63): return 1; case (__int128)-1: return 2; } return 0; }\n"
	};
	struct fe_test_unit unit;
	unsigned target;
	unsigned index;
	int status;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (target = 0; target < TARGET_COUNT; target++)
			check_source(target_names[target], cases[index].source, cases[index].errors, cases[index].message);
	}

	/* A label that a 64-bit type holds gets no diagnostic at all. */
	for (index = 0; index < sizeof(silent) / sizeof(silent[0]); index++) {
		status = fe_test_open(&unit, "x86_64", silent[index], FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		use_c23(&unit);
		fe_test_parse(&unit);
		CHECK_U64(unit.diag_text.length, 0);
		fe_test_close(&unit);
	}

	/* The converted labels select their cases. */
	check_run("static int f(unsigned long x) { switch (x) { case (unsigned __int128)-1: return 1; case (__int128)0x8000000000000000UL: return 2; case (__int128)5: return 4; } return 8; }\n"
	    "int main(void) { return f(0xffffffffffffffffUL) + f(0x8000000000000000UL) * 4 + f(5) * 8 + f(0) * 8; }\n", 105);
}

/*
 * Checks the 16-byte images of static objects on the three targets, all little-endian: the low half first.
 */
static void
test_int128_static_images(void)
{
	static const struct image_case cases[] = {
		/* bit 100 is bit 4 of byte 12 */
		{ "static unsigned __int128 v = (unsigned __int128)1 << 100;",
		  { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10, 0, 0, 0 } },
		{ "static __int128 v = (__int128)1 << 64;",
		  { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0 } },
		{ "static __int128 v = (__int128)-1;",
		  { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
		{ "static __int128 v = -(__int128)1;",
		  { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
		/* the double nearest to 10^30 is 7105427357601002 * 2^47 = 0x0000000c9f2c9cd04675000000000000 */
		{ "static __int128 v = (__int128)1e30;",
		  { 0, 0, 0, 0, 0, 0, 0x75, 0x46, 0xd0, 0x9c, 0x2c, 0x9f, 0x0c, 0, 0, 0 } },
		/* a small negative initializer is sign-extended to 128 bits */
		{ "static __int128 v = -2;",
		  { 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } }
	};
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	uint32_t number;
	unsigned long before;
	unsigned target;
	unsigned index;
	int status;

	for (target = 0; target < TARGET_COUNT; target++) {
		for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
			before = check_failures;
			status = fe_test_open(&unit, target_names[target], cases[index].source, 0);
			CHECK_I64(status, 0);
			if (status != 0)
				continue;

			use_c23(&unit);
			fe_test_parse(&unit);
			CHECK_U64(fe_test_error_count(&unit), 0);

			/* The object's size and image. */
			number = ir_symbol_find(&unit.module, "v");
			CHECK(number != IR_NONE);
			if (number != IR_NONE) {
				symbol = ir_symbol_at(&unit.module, number);
				CHECK_U64(symbol->size, 16);
				CHECK(symbol->data != NULL);
				if (symbol->data != NULL) {
					CHECK_U64(symbol->data->bytes.length, 16);
					if (symbol->data->bytes.length == 16)
						CHECK_MEM(symbol->data->bytes.data, cases[index].bytes, 16);
				}
			}

			if (check_failures != before)
				printf("  on %s: %s\n", target_names[target], cases[index].source);

			fe_test_close(&unit);
		}
	}
}

/*
 * Runs programs whose 128-bit values need no runtime function, on the three targets.
 */
static void
test_int128_programs(void)
{
	/* 2^100 - 1 has bits 0 to 99 set; above bit 96 are 4 of them: 15. */
	check_run("int main(void) { unsigned __int128 x = 1; x <<= 100; x -= 1; return (int)(x >> 96); }\n", 15);

	/* (2^64 - 1)^2 = 2^128 - 2^65 + 1: the high half is 2^64 - 2. */
	check_run("unsigned __int128 sq(unsigned long long a) { return (unsigned __int128)a * a; }\n"
	    "int main(void) { unsigned __int128 p = sq(0xffffffffffffffffULL); return (unsigned long long)(p >> 64) == 0xfffffffffffffffeULL && (unsigned long long)p == 1; }\n", 1);

	/* -5 * 10^12 is below -4999999999999, and its sign fills the high half. */
	check_run("int main(void) { __int128 a = -5; __int128 b = a * 1000000000000LL; return b < -4999999999999LL && (long long)(b >> 64) == -1; }\n", 1);

	/* A carry from the low half into the high half, through pointers and a struct member. */
	check_run("struct S { char c; __int128 v; };\n"
	    "static struct S s = { 1, 0xffffffffffffffffULL };\n"
	    "static void bump(__int128 *p) { ++*p; }\n"
	    "int main(void) { bump(&s.v); return (long long)(s.v >> 64) == 1 && (long long)s.v == 0; }\n", 1);

	/* 7th and later integer arguments, with 128-bit ones among them: 1 + 2 + ... + 8 = 36. */
	check_run("__int128 sum(int a, int b, int c, int d, int e, __int128 f, long g, __int128 h) { return a + b + c + d + e + f + g + h; }\n"
	    "int main(void) { return (int)sum(1, 2, 3, 4, 5, 6, 7, 8); }\n", 36);
}

/*
 * Runs programs that read, write and step _Atomic 128-bit objects, on the three targets.
 *
 * A 16-byte object is not lock-free, so the compiler calls the generic atomic
 * functions; the program defines them itself, as they behave in one thread.
 */
static void
test_int128_atomics(void)
{
	/* The generic functions of the atomic library (load, store and compare-exchange of n bytes). */
	static const char *const runtime[] = {
		"typedef __int128 T; typedef unsigned __int128 U;\n"
		"static void copy(void *to, const void *from, unsigned long n) { char *t = to; const char *f = from; while (n--) *t++ = *f++; }\n"
		"void __atomic_load(unsigned long n, void *object, void *result, int order) { copy(result, object, n); }\n"
		"void __atomic_store(unsigned long n, void *object, void *value, int order) { copy(object, value, n); }\n",
		"_Bool __atomic_compare_exchange(unsigned long n, void *object, void *expected, void *desired, int success, int failure) {\n"
		"  char *o = object; char *e = expected; unsigned long i;\n"
		"  for (i = 0; i < n; i++) if (o[i] != e[i]) { copy(expected, object, n); return 0; }\n"
		"  copy(object, desired, n); return 1; }\n"
	};
	/* ++ and -- across the boundary of the halves, with the value of each form used and unused: the exit status names the step that failed. */
	static const char *const steps =
		"static _Atomic T x;\n"
		"int main(void) { const T top = (T)1 << 64; T v;\n"
		"  x = top - 1; if (x != top - 1) return 1;\n"
		"  v = x++; if (v != top - 1 || x != top) return 2;\n"
		"  v = ++x; if (v != top + 1 || x != top + 1) return 3;\n"
		"  v = x--; if (v != top + 1 || x != top) return 4;\n"
		"  v = --x; if (v != top - 1 || x != top - 1) return 5;\n"
		"  x++; ++x; x--; --x; if (x != top - 1) return 6;\n"
		"  return 0; }\n";
	/* The compound assignments, and -- of an unsigned 0, which wraps to 2^128 - 1. */
	static const char *const compounds =
		"static _Atomic T x; static _Atomic U u;\n"
		"int main(void) { const T top = (T)1 << 64; T v; U w;\n"
		"  x = top - 1; v = (x += 3); if (v != top + 2 || x != top + 2) return 1;\n"
		"  x -= 2; x *= 5; if (x != (T)5 << 64) return 2;\n"
		"  x >>= 64; x <<= 100; if (x != (T)5 << 100) return 3;\n"
		"  x |= 3; x ^= 1; x &= ~(T)1; if (x != (((T)5 << 100) | 2)) return 4;\n"
		"  w = u--; if (w != 0 || u != (U)-1) return 5;\n"
		"  w = ++u; if (w != 0 || u != 0) return 6;\n"
		"  return 0; }\n";
	static char program[2048];

	strcpy(program, runtime[0]);
	strcat(program, runtime[1]);
	strcat(program, steps);
	check_run(program, 0);

	strcpy(program, runtime[0]);
	strcat(program, runtime[1]);
	strcat(program, compounds);
	check_run(program, 0);
}

/*
 * Runs the _n forms of the GNU atomic builtins on a 128-bit object, and checks that the operations without a 16-byte form are refused.
 *
 * No instruction accesses 16 bytes, so the _n forms call the generic atomic
 * functions, which the program defines itself and which count their calls:
 * five calls, one for the load, one for the store, one for the exchange and
 * two for the compare-exchanges.  The __sync_ operations and the fetch forms
 * take only what one instruction accesses, so each is one error.
 */
static void
test_int128_gnu_atomics(void)
{
	static const char *const runtime[] = {
		"typedef __int128 T;\n"
		"static int calls;\n"
		"static void copy(void *to, const void *from, unsigned long n) { char *t = to; const char *f = from; while (n--) *t++ = *f++; }\n"
		"void __atomic_load(unsigned long n, void *object, void *result, int order) { calls += n == 16; copy(result, object, n); }\n",
		"void __atomic_store(unsigned long n, void *object, void *value, int order) { calls += n == 16; copy(object, value, n); }\n"
		"void __atomic_exchange(unsigned long n, void *object, void *value, void *result, int order) { calls += n == 16; copy(result, object, n); copy(object, value, n); }\n",
		"_Bool __atomic_compare_exchange(unsigned long n, void *object, void *expected, void *desired, int success, int failure) {\n"
		"  char *o = object; char *e = expected; unsigned long i;\n"
		"  calls += n == 16;\n"
		"  for (i = 0; i < n; i++) if (o[i] != e[i]) { copy(expected, object, n); return 0; }\n"
		"  copy(object, desired, n); return 1; }\n"
	};
	/* The values cross the boundary of the halves; the exit status is the step that failed, or the calls. */
	static const char *const steps[] = {
		"static T x;\n"
		"int main(void) { const T top = (T)1 << 64; T v, e;\n"
		"  x = top - 1; v = __atomic_load_n(&x, 5); if (v != top - 1) return 11;\n"
		"  __atomic_store_n(&x, top + 2, 5); if (x != top + 2) return 12;\n"
		"  v = __atomic_exchange_n(&x, top * 3, 5); if (v != top + 2 || x != top * 3) return 13;\n",
		"  e = top * 3; if (!__atomic_compare_exchange_n(&x, &e, -1, (T)1 << 64, 5, 5) || x != -1 || e != top * 3) return 14;\n"
		"  e = top; if (__atomic_compare_exchange_n(&x, &e, 7, 0, 5, 5) || e != -1 || x != -1) return 15;\n"
		"  return calls; }\n"
	};
	static const struct {
		const char *source;
		const char *message;
	} refused[] = {
		{ "__int128 x; void f(void) { __sync_fetch_and_add(&x, 1); }\n", "'__sync_fetch_and_add' needs an object that is accessed by one instruction" },
		{ "__int128 x; void f(void) { __sync_bool_compare_and_swap(&x, 0, 1); }\n", "'__sync_bool_compare_and_swap' needs an object that is accessed by one instruction" },
		{ "unsigned __int128 x; void f(void) { __sync_lock_test_and_set(&x, 1); }\n", "'__sync_lock_test_and_set' needs an object that is accessed by one instruction" },
		{ "__int128 x; void f(void) { __sync_lock_release(&x); }\n", "'__sync_lock_release' needs an object that is accessed by one instruction" },
		{ "__int128 x; void f(void) { __atomic_fetch_add(&x, 1, 5); }\n", "'__atomic_fetch_add' needs an object that is accessed by one instruction" },
		{ "unsigned __int128 x; void f(void) { __atomic_add_fetch(&x, 1, 5); }\n", "'__atomic_add_fetch' needs an object that is accessed by one instruction" },
		{ "__int128 x; void f(void) { __atomic_nand_fetch(&x, 1, 5); }\n", "'__atomic_nand_fetch' needs an object that is accessed by one instruction" }
	};
	static char program[2048];
	unsigned target;
	unsigned index;

	strcpy(program, runtime[0]);
	strcat(program, runtime[1]);
	strcat(program, runtime[2]);
	strcat(program, steps[0]);
	strcat(program, steps[1]);
	check_run(program, 5);

	for (target = 0; target < TARGET_COUNT; target++) {
		for (index = 0;
		     index < sizeof(refused) / sizeof(refused[0]);
		     index++)
			check_source(target_names[target], refused[index].source, 1, refused[index].message);
	}
}

/*
 * Checks the calling convention of x86_64 against the host.
 *
 * Values referenced: [X64] (a __int128 is two INTEGER eightbytes: two consecutive registers, or the stack when fewer than two are
 * left, aligned to 16 there; it is returned in rax:rdx).
 */
static void
test_int128_call_abi(void)
{
	static const char *const source =
	    "unsigned __int128 mul(unsigned long long a, unsigned long long b) { return (unsigned __int128)a * b; }\n"
	    "__int128 split(long a, long b, long c, long d, long e, __int128 f, long g) { return f + g * 1000; }\n"
	    "__int128 aligned(long a, long b, long c, long d, long e, long f, long g, __int128 h) { return h + g; }\n";
	struct host_program program;
	struct wide_pair (*mul)(uint64_t, uint64_t);
	struct wide_pair (*split)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	struct wide_pair (*aligned)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	struct wide_pair result;
	int status;

	status = host_load(&program, source, NULL, 0);
	if (status != 0)
		return;

	/* (2^64 - 1) * (2^64 - 1) in rax:rdx. */
	if (host_function(&program, "mul", &mul)) {
		result = mul(0xffffffffffffffffUL, 0xffffffffffffffffUL);
		CHECK_U64(result.low, 1);
		CHECK_U64(result.high, 0xfffffffffffffffeUL);
	}

	/*
	 * Five longs take rdi to r8; only r9 is left, so f goes to the stack
	 * (offset 0 and 8) and g takes r9.  The host passes g sixth and the
	 * halves of f seventh and eighth.  f = 2^64 + 2, g = 3.
	 */
	if (host_function(&program, "split", &split)) {
		result = split(0, 0, 0, 0, 0, 3, 2, 1);
		CHECK_U64(result.low, 3002);
		CHECK_U64(result.high, 1);
	}

	/*
	 * Six longs take the registers; g takes the stack slot at 0 and h is
	 * aligned to 16 there, at 16 and 24, with 8 bytes of padding at 8.
	 * h = 2^64 + 5, g = 7.
	 */
	if (host_function(&program, "aligned", &aligned)) {
		result = aligned(0, 0, 0, 0, 0, 0, 7, 0xdeadUL, 5, 1);
		CHECK_U64(result.low, 12);
		CHECK_U64(result.high, 1);
	}

	host_unload(&program);
}

/*
 * Checks va_arg of a 128-bit integer against the host: from two registers, and from the stack at its alignment of 16.
 */
static void
test_int128_varargs(void)
{
	static const char *const source =
	    "__int128 first(int n, ...) { __builtin_va_list ap; __int128 v; __builtin_va_start(ap, n); v = __builtin_va_arg(ap, __int128); __builtin_va_end(ap); return v; }\n"
	    "__int128 later(int n, ...) { __builtin_va_list ap; __int128 v; long s; int i; __builtin_va_start(ap, n); s = 0;\n"
	    "  for (i = 0; i < n; i++) s += __builtin_va_arg(ap, long);\n"
	    "  v = __builtin_va_arg(ap, __int128); __builtin_va_end(ap); return v + s; }\n";
	struct host_program program;
	struct wide_pair (*first)(int, ...);
	struct wide_pair (*later)(int, ...);
	struct wide_pair value;
	struct wide_pair result;
	int status;

	status = host_load(&program, source, NULL, 0);
	if (status != 0)
		return;

	/* The first 128-bit value takes rsi and rdx. */
	value.low = 0x1122334455667788UL;
	value.high = 0x99aabbccddeeff00UL;
	if (host_function(&program, "first", &first)) {
		result = first(0, value);
		CHECK_U64(result.low, 0x1122334455667788UL);
		CHECK_U64(result.high, 0x99aabbccddeeff00UL);
	}

	/*
	 * n is in rdi, five longs take rsi to r9, the sixth takes the stack at
	 * 0; the 128-bit value is aligned to 16, at 16 and 24, past 8 bytes of
	 * padding.  The six longs add 21.
	 */
	if (host_function(&program, "later", &later)) {
		result = later(6, 1L, 2L, 3L, 4L, 5L, 6L, 0xdeadL, 100L, 2L);
		CHECK_U64(result.low, 121);
		CHECK_U64(result.high, 2);
	}

	host_unload(&program);
}

/*
 * Checks division, remainder and the floating conversions, which the compiler turns into calls of the runtime, with the runtime's
 * functions written on the host.
 */
static void
test_int128_runtime_calls(void)
{
	static const char *const source =
	    "__int128 quot(__int128 a, __int128 b) { return a / b; }\n"
	    "__int128 rem(__int128 a, __int128 b) { return a % b; }\n"
	    "unsigned __int128 uquot(unsigned __int128 a, unsigned __int128 b) { return a / b; }\n"
	    "unsigned __int128 urem(unsigned __int128 a, unsigned __int128 b) { return a % b; }\n"
	    "double to_double(__int128 a) { return a; }\n"
	    "__int128 from_double(double d) { return d; }\n";
	struct x64run_import imports[6];
	struct host_program program;
	struct wide_pair (*udivti3)(struct wide_pair, struct wide_pair);
	struct wide_pair (*umodti3)(struct wide_pair, struct wide_pair);
	struct wide_pair (*divti3)(struct wide_pair, struct wide_pair);
	struct wide_pair (*modti3)(struct wide_pair, struct wide_pair);
	double (*floattidf)(struct wide_pair);
	struct wide_pair (*fixdfti)(double);
	struct wide_pair (*quot)(struct wide_pair, struct wide_pair);
	struct wide_pair (*rem)(struct wide_pair, struct wide_pair);
	struct wide_pair (*uquot)(struct wide_pair, struct wide_pair);
	struct wide_pair (*urem)(struct wide_pair, struct wide_pair);
	double (*to_double)(struct wide_pair);
	struct wide_pair (*from_double)(double);
	struct wide_pair a;
	struct wide_pair b;
	struct wide_pair result;
	double real;
	int status;

	/* The imports are the host's functions, by the runtime's names. */
	udivti3 = host_udivti3;
	umodti3 = host_umodti3;
	divti3 = host_divti3;
	modti3 = host_modti3;
	floattidf = host_floattidf;
	fixdfti = host_fixdfti;
	imports[0].name = "__udivti3";
	imports[1].name = "__umodti3";
	imports[2].name = "__divti3";
	imports[3].name = "__modti3";
	imports[4].name = "__floattidf";
	imports[5].name = "__fixdfti";
	memcpy(&imports[0].address, &udivti3, sizeof(udivti3));
	memcpy(&imports[1].address, &umodti3, sizeof(umodti3));
	memcpy(&imports[2].address, &divti3, sizeof(divti3));
	memcpy(&imports[3].address, &modti3, sizeof(modti3));
	memcpy(&imports[4].address, &floattidf, sizeof(floattidf));
	memcpy(&imports[5].address, &fixdfti, sizeof(fixdfti));

	status = host_load(&program, source, imports, 6);
	if (status != 0)
		return;

	/* -(2^100) / 3 = -((2^100 - 1) / 3), remainder -1: (2^100 - 1) / 3 is 25 hexadecimal fives. */
	a.low = 0;
	a.high = 0xfffffff000000000UL;
	b.low = 3;
	b.high = 0;
	if (host_function(&program, "quot", &quot)) {
		result = quot(a, b);
		CHECK_U64(result.low, 0xaaaaaaaaaaaaaaabUL);
		CHECK_U64(result.high, 0xfffffffaaaaaaaaaUL);
	}

	if (host_function(&program, "rem", &rem)) {
		result = rem(a, b);
		CHECK_U64(result.low, 0xffffffffffffffffUL);
		CHECK_U64(result.high, 0xffffffffffffffffUL);
	}

	/* (2^128 - 1) / (2^64 + 1) = 2^64 - 1 exactly. */
	a.low = 0xffffffffffffffffUL;
	a.high = 0xffffffffffffffffUL;
	b.low = 1;
	b.high = 1;
	if (host_function(&program, "uquot", &uquot)) {
		result = uquot(a, b);
		CHECK_U64(result.low, 0xffffffffffffffffUL);
		CHECK_U64(result.high, 0);
	}

	/* 2^128 ends in the digit 6, so 2^128 - 1 leaves 5 modulo 10. */
	b.low = 10;
	b.high = 0;
	if (host_function(&program, "urem", &urem)) {
		result = urem(a, b);
		CHECK_U64(result.low, 5);
		CHECK_U64(result.high, 0);
	}

	/* -(2^70) as a double. */
	a.low = 0;
	a.high = 0xffffffffffffffc0UL;
	if (host_function(&program, "to_double", &to_double)) {
		real = to_double(a);
		CHECK(real == -1180591620717411303424.0);
	}

	/* -(2^80) from a double: the low half is 0 and the high half is -(2^16). */
	if (host_function(&program, "from_double", &from_double)) {
		result = from_double(-1208925819614629174706176.0);
		CHECK_U64(result.low, 0);
		CHECK_U64(result.high, 0xffffffffffff0000UL);
	}

	host_unload(&program);
}

/* Runs the tests of the 128-bit integer types. */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_int128_types();
	test_int128_refused();
	test_int128_enumerators_and_labels();
	test_int128_static_images();
	test_int128_programs();
	test_int128_atomics();
	test_int128_gnu_atomics();
	test_int128_call_abi();
	test_int128_varargs();
	test_int128_runtime_calls();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_int128");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
