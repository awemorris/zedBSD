/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the compiler runtime's integer, conversion, complex and power functions.
 *
 * It reads one or more tables of `function input... expected...` lines in hexadecimal,
 * calls the function with the compiler's own types, and compares the results.
 * The table is made by gen-vectors.py from the rules of C, not from the
 * output of any runtime.  A floating-point value in a table is its bit pattern, which
 * the test copies into and out of the floating-point type without a floating-point
 * operation.  A table of complex arithmetic or of powers is compared the same way,
 * except that an expected NaN accepts any NaN, since the bits of a NaN made by an
 * operation are not defined.  Then it calls each trapping function with an
 * overflowing operand in a child process and checks the child ends with
 * SIGABRT.
 *
 * The 128-bit entry points are called with the compiler's 128-bit types,
 * unless RT_FORCE_PAIR is defined, when they are called with a pair of
 * 64-bit halves like the runtime's own two-half type.  RT_TEST_CALL_INT128
 * keeps the compiler's 128-bit types on the calling side even when the
 * runtime was built with RT_FORCE_PAIR, which checks that the two forms
 * agree on the calling convention.
 */

/* The test uses fork, waitpid and strtok_r, which C11 alone does not declare. */
#define _POSIX_C_SOURCE 200809L

#include <float.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(RT_FORCE_PAIR) && !defined(RT_TEST_CALL_INT128)
#define TEST_PAIR 1
#else
#define TEST_PAIR 0
#endif

/*
 * The type that has the IEEE 754 binary128 format, which the binary128 functions are called with.
 *
 * The test is built on a host whose long double is not that format, so the build names another type of the format with
 * RT_TF_TYPE (the same macro the runtime uses).  Without either the binary128 functions are not tested.
 */
#if defined(RT_TF_TYPE)
typedef RT_TF_TYPE test_tf;
#define TEST_TF_COMPLEX RT_TF_TYPE _Complex
#define TEST_HAS_TF 1
#elif defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ == 113
typedef long double test_tf;
#define TEST_TF_COMPLEX long double _Complex
#define TEST_HAS_TF 1
#else
#define TEST_HAS_TF 0
#endif

/* The longest line of the table. */
#define LINE_SIZE 1024

/* A value no overflow flag has, which a function must overwrite. */
#define FLAG_PATTERN (-7)

/* How many mismatches are printed before the test stops printing them. */
#define REPORT_LIMIT 20

/* How the compiler's 128-bit unsigned type is spelled on the calling side. */
#if TEST_PAIR
struct test_pair {
	uint64_t low;
	uint64_t high;
};
typedef struct test_pair test_tu;
#else
typedef unsigned __int128 test_tu;
#endif

/*
 * A value of up to 128 bits as two halves, the form the table and the
 * comparisons use whatever the width is.
 */
struct value {
	uint64_t low;
	uint64_t high;
};

/* The shape of a function: what it takes and what it gives back. */
enum kind {
	KIND_BIN,	/* two values in, one value out */
	KIND_DIVMOD,	/* two values in, quotient out and remainder through a pointer */
	KIND_MULO,	/* two values in, product out and an overflow flag through a pointer */
	KIND_SHIFT,	/* a value and a count in, one value out */
	KIND_UNARY,	/* one value in, one value out */
	KIND_CMP,	/* two values in, an int out */
	KIND_COUNT	/* one value in, an int out */
};

/* The floating-point formats the conversion functions use. */
enum format {
	FORMAT_BINARY32,	/* float */
	FORMAT_BINARY64,	/* double */
	FORMAT_X87,		/* long double of x86, ten bytes of its storage */
	FORMAT_BINARY128	/* the binary128 type, sixteen bytes */
};

/* The shapes of the floating-point arithmetic functions under test. */
enum fp_kind {
	FP_COMPLEX,	/* four values in, the real and the imaginary part of a complex number out */
	FP_POWI		/* a value and an int in, one value out */
};

typedef void (*generic_fn)(void);

/* One function under test. */
struct entry {
	const char *name;
	enum kind kind;
	int width;
	generic_fn function;
};

/*
 * One floating-point arithmetic function under test: a complex product or quotient, or a power.
 */
struct fp_entry {
	const char *name;
	enum fp_kind kind;
	enum format format;
	generic_fn function;
};

/*
 * One conversion function under test.
 *
 * A conversion goes from an integer to a floating-point format, or from a
 * floating-point format to an integer; the width is that of the integer.
 */
struct conv_entry {
	const char *name;
	int to_float;
	enum format format;
	int width;
	generic_fn function;
};

typedef uint32_t (*bin32_fn)(uint32_t, uint32_t);
typedef uint64_t (*bin64_fn)(uint64_t, uint64_t);
typedef test_tu (*bin128_fn)(test_tu, test_tu);
typedef uint32_t (*divmod32_fn)(uint32_t, uint32_t, uint32_t *);
typedef uint64_t (*divmod64_fn)(uint64_t, uint64_t, uint64_t *);
typedef test_tu (*divmod128_fn)(test_tu, test_tu, test_tu *);
typedef uint32_t (*mulo32_fn)(uint32_t, uint32_t, int *);
typedef uint64_t (*mulo64_fn)(uint64_t, uint64_t, int *);
typedef test_tu (*mulo128_fn)(test_tu, test_tu, int *);
typedef uint64_t (*shift64_fn)(uint64_t, int);
typedef test_tu (*shift128_fn)(test_tu, int);
typedef uint32_t (*unary32_fn)(uint32_t);
typedef uint64_t (*unary64_fn)(uint64_t);
typedef test_tu (*unary128_fn)(test_tu);
typedef int (*cmp64_fn)(uint64_t, uint64_t);
typedef int (*cmp128_fn)(test_tu, test_tu);
typedef int (*count32_fn)(uint32_t);
typedef int (*count64_fn)(uint64_t);
typedef int (*count128_fn)(test_tu);
typedef float (*tu_to_f32_fn)(test_tu);
typedef double (*tu_to_f64_fn)(test_tu);
typedef long double (*tu_to_x87_fn)(test_tu);
typedef long double (*u64_to_x87_fn)(uint64_t);
typedef test_tu (*f32_to_tu_fn)(float);
typedef test_tu (*f64_to_tu_fn)(double);
typedef test_tu (*x87_to_tu_fn)(long double);
typedef uint64_t (*x87_to_u64_fn)(long double);
typedef uint32_t (*x87_to_u32_fn)(long double);
#if TEST_HAS_TF
typedef test_tf (*tu_to_tf_fn)(test_tu);
typedef test_tu (*tf_to_tu_fn)(test_tf);
typedef TEST_TF_COMPLEX (*complex128_fn)(test_tf, test_tf, test_tf, test_tf);
typedef test_tf (*powi128_fn)(test_tf, int);
#endif
typedef float _Complex (*complex32_fn)(float, float, float, float);
typedef double _Complex (*complex64_fn)(double, double, double, double);
typedef long double _Complex (*complex80_fn)(long double, long double, long double, long double);
typedef float (*powi32_fn)(float, int);
typedef double (*powi64_fn)(double, int);
typedef long double (*powi80_fn)(long double, int);

/* The runtime's functions, declared with the unsigned types this test calls them with. */
uint32_t __divsi3(uint32_t a, uint32_t b);
uint32_t __udivsi3(uint32_t a, uint32_t b);
uint32_t __modsi3(uint32_t a, uint32_t b);
uint32_t __umodsi3(uint32_t a, uint32_t b);
uint32_t __divmodsi4(uint32_t a, uint32_t b, uint32_t *rem);
uint32_t __udivmodsi4(uint32_t a, uint32_t b, uint32_t *rem);
uint32_t __mulosi4(uint32_t a, uint32_t b, int *overflow);
int __clzsi2(uint32_t a);
int __ctzsi2(uint32_t a);
int __ffssi2(uint32_t a);
int __paritysi2(uint32_t a);
int __popcountsi2(uint32_t a);
uint32_t __bswapsi2(uint32_t a);
uint32_t __addvsi3(uint32_t a, uint32_t b);
uint32_t __subvsi3(uint32_t a, uint32_t b);
uint32_t __mulvsi3(uint32_t a, uint32_t b);
uint32_t __negvsi2(uint32_t a);
uint32_t __absvsi2(uint32_t a);
uint64_t __divdi3(uint64_t a, uint64_t b);
uint64_t __udivdi3(uint64_t a, uint64_t b);
uint64_t __moddi3(uint64_t a, uint64_t b);
uint64_t __umoddi3(uint64_t a, uint64_t b);
uint64_t __divmoddi4(uint64_t a, uint64_t b, uint64_t *rem);
uint64_t __udivmoddi4(uint64_t a, uint64_t b, uint64_t *rem);
uint64_t __mulodi4(uint64_t a, uint64_t b, int *overflow);
uint64_t __muldi3(uint64_t a, uint64_t b);
uint64_t __ashldi3(uint64_t a, int count);
uint64_t __ashrdi3(uint64_t a, int count);
uint64_t __lshrdi3(uint64_t a, int count);
uint64_t __negdi2(uint64_t a);
int __cmpdi2(uint64_t a, uint64_t b);
int __ucmpdi2(uint64_t a, uint64_t b);
int __clzdi2(uint64_t a);
int __ctzdi2(uint64_t a);
int __ffsdi2(uint64_t a);
int __paritydi2(uint64_t a);
int __popcountdi2(uint64_t a);
uint64_t __bswapdi2(uint64_t a);
uint64_t __addvdi3(uint64_t a, uint64_t b);
uint64_t __subvdi3(uint64_t a, uint64_t b);
uint64_t __mulvdi3(uint64_t a, uint64_t b);
uint64_t __negvdi2(uint64_t a);
uint64_t __absvdi2(uint64_t a);
test_tu __divti3(test_tu a, test_tu b);
test_tu __udivti3(test_tu a, test_tu b);
test_tu __modti3(test_tu a, test_tu b);
test_tu __umodti3(test_tu a, test_tu b);
test_tu __divmodti4(test_tu a, test_tu b, test_tu *rem);
test_tu __udivmodti4(test_tu a, test_tu b, test_tu *rem);
test_tu __muloti4(test_tu a, test_tu b, int *overflow);
test_tu __multi3(test_tu a, test_tu b);
test_tu __ashlti3(test_tu a, int count);
test_tu __ashrti3(test_tu a, int count);
test_tu __lshrti3(test_tu a, int count);
test_tu __negti2(test_tu a);
int __cmpti2(test_tu a, test_tu b);
int __ucmpti2(test_tu a, test_tu b);
int __clzti2(test_tu a);
int __ctzti2(test_tu a);
int __ffsti2(test_tu a);
int __parityti2(test_tu a);
int __popcountti2(test_tu a);
test_tu __addvti3(test_tu a, test_tu b);
test_tu __subvti3(test_tu a, test_tu b);
test_tu __mulvti3(test_tu a, test_tu b);
test_tu __negvti2(test_tu a);
test_tu __absvti2(test_tu a);
float __floattisf(test_tu a);
double __floattidf(test_tu a);
float __floatuntisf(test_tu a);
double __floatuntidf(test_tu a);
long double __floatdixf(uint64_t a);
long double __floatundixf(uint64_t a);
long double __floattixf(test_tu a);
long double __floatuntixf(test_tu a);
test_tu __fixsfti(float a);
test_tu __fixdfti(double a);
test_tu __fixunssfti(float a);
test_tu __fixunsdfti(double a);
uint64_t __fixxfdi(long double a);
uint64_t __fixunsxfdi(long double a);
uint32_t __fixunsxfsi(long double a);
test_tu __fixxfti(long double a);
test_tu __fixunsxfti(long double a);
float _Complex __mulsc3(float a, float b, float c, float d);
float _Complex __divsc3(float a, float b, float c, float d);
double _Complex __muldc3(double a, double b, double c, double d);
double _Complex __divdc3(double a, double b, double c, double d);
long double _Complex __mulxc3(long double a, long double b, long double c, long double d);
long double _Complex __divxc3(long double a, long double b, long double c, long double d);
#if TEST_HAS_TF
test_tf __floattitf(test_tu a);
test_tf __floatuntitf(test_tu a);
test_tu __fixtfti(test_tf a);
test_tu __fixunstfti(test_tf a);
TEST_TF_COMPLEX __multc3(test_tf a, test_tf b, test_tf c, test_tf d);
TEST_TF_COMPLEX __divtc3(test_tf a, test_tf b, test_tf c, test_tf d);
test_tf __powitf2(test_tf a, int b);
#endif
float __powisf2(float a, int b);
double __powidf2(double a, int b);
long double __powixf2(long double a, int b);

/*
 * Every function under test.
 *
 * The test looks a table line's function up here by name.  Signed and
 * unsigned functions share a calling convention, so every function is called
 * through the unsigned form of its type.
 */
static const struct entry entries[] = {
	{ "__divsi3", KIND_BIN, 32, (generic_fn)__divsi3 },
	{ "__udivsi3", KIND_BIN, 32, (generic_fn)__udivsi3 },
	{ "__modsi3", KIND_BIN, 32, (generic_fn)__modsi3 },
	{ "__umodsi3", KIND_BIN, 32, (generic_fn)__umodsi3 },
	{ "__divmodsi4", KIND_DIVMOD, 32, (generic_fn)__divmodsi4 },
	{ "__udivmodsi4", KIND_DIVMOD, 32, (generic_fn)__udivmodsi4 },
	{ "__mulosi4", KIND_MULO, 32, (generic_fn)__mulosi4 },
	{ "__clzsi2", KIND_COUNT, 32, (generic_fn)__clzsi2 },
	{ "__ctzsi2", KIND_COUNT, 32, (generic_fn)__ctzsi2 },
	{ "__ffssi2", KIND_COUNT, 32, (generic_fn)__ffssi2 },
	{ "__paritysi2", KIND_COUNT, 32, (generic_fn)__paritysi2 },
	{ "__popcountsi2", KIND_COUNT, 32, (generic_fn)__popcountsi2 },
	{ "__bswapsi2", KIND_UNARY, 32, (generic_fn)__bswapsi2 },
	{ "__addvsi3", KIND_BIN, 32, (generic_fn)__addvsi3 },
	{ "__subvsi3", KIND_BIN, 32, (generic_fn)__subvsi3 },
	{ "__mulvsi3", KIND_BIN, 32, (generic_fn)__mulvsi3 },
	{ "__negvsi2", KIND_UNARY, 32, (generic_fn)__negvsi2 },
	{ "__absvsi2", KIND_UNARY, 32, (generic_fn)__absvsi2 },
	{ "__divdi3", KIND_BIN, 64, (generic_fn)__divdi3 },
	{ "__udivdi3", KIND_BIN, 64, (generic_fn)__udivdi3 },
	{ "__moddi3", KIND_BIN, 64, (generic_fn)__moddi3 },
	{ "__umoddi3", KIND_BIN, 64, (generic_fn)__umoddi3 },
	{ "__divmoddi4", KIND_DIVMOD, 64, (generic_fn)__divmoddi4 },
	{ "__udivmoddi4", KIND_DIVMOD, 64, (generic_fn)__udivmoddi4 },
	{ "__mulodi4", KIND_MULO, 64, (generic_fn)__mulodi4 },
	{ "__muldi3", KIND_BIN, 64, (generic_fn)__muldi3 },
	{ "__ashldi3", KIND_SHIFT, 64, (generic_fn)__ashldi3 },
	{ "__ashrdi3", KIND_SHIFT, 64, (generic_fn)__ashrdi3 },
	{ "__lshrdi3", KIND_SHIFT, 64, (generic_fn)__lshrdi3 },
	{ "__negdi2", KIND_UNARY, 64, (generic_fn)__negdi2 },
	{ "__cmpdi2", KIND_CMP, 64, (generic_fn)__cmpdi2 },
	{ "__ucmpdi2", KIND_CMP, 64, (generic_fn)__ucmpdi2 },
	{ "__clzdi2", KIND_COUNT, 64, (generic_fn)__clzdi2 },
	{ "__ctzdi2", KIND_COUNT, 64, (generic_fn)__ctzdi2 },
	{ "__ffsdi2", KIND_COUNT, 64, (generic_fn)__ffsdi2 },
	{ "__paritydi2", KIND_COUNT, 64, (generic_fn)__paritydi2 },
	{ "__popcountdi2", KIND_COUNT, 64, (generic_fn)__popcountdi2 },
	{ "__bswapdi2", KIND_UNARY, 64, (generic_fn)__bswapdi2 },
	{ "__addvdi3", KIND_BIN, 64, (generic_fn)__addvdi3 },
	{ "__subvdi3", KIND_BIN, 64, (generic_fn)__subvdi3 },
	{ "__mulvdi3", KIND_BIN, 64, (generic_fn)__mulvdi3 },
	{ "__negvdi2", KIND_UNARY, 64, (generic_fn)__negvdi2 },
	{ "__absvdi2", KIND_UNARY, 64, (generic_fn)__absvdi2 },
	{ "__divti3", KIND_BIN, 128, (generic_fn)__divti3 },
	{ "__udivti3", KIND_BIN, 128, (generic_fn)__udivti3 },
	{ "__modti3", KIND_BIN, 128, (generic_fn)__modti3 },
	{ "__umodti3", KIND_BIN, 128, (generic_fn)__umodti3 },
	{ "__divmodti4", KIND_DIVMOD, 128, (generic_fn)__divmodti4 },
	{ "__udivmodti4", KIND_DIVMOD, 128, (generic_fn)__udivmodti4 },
	{ "__muloti4", KIND_MULO, 128, (generic_fn)__muloti4 },
	{ "__multi3", KIND_BIN, 128, (generic_fn)__multi3 },
	{ "__ashlti3", KIND_SHIFT, 128, (generic_fn)__ashlti3 },
	{ "__ashrti3", KIND_SHIFT, 128, (generic_fn)__ashrti3 },
	{ "__lshrti3", KIND_SHIFT, 128, (generic_fn)__lshrti3 },
	{ "__negti2", KIND_UNARY, 128, (generic_fn)__negti2 },
	{ "__cmpti2", KIND_CMP, 128, (generic_fn)__cmpti2 },
	{ "__ucmpti2", KIND_CMP, 128, (generic_fn)__ucmpti2 },
	{ "__clzti2", KIND_COUNT, 128, (generic_fn)__clzti2 },
	{ "__ctzti2", KIND_COUNT, 128, (generic_fn)__ctzti2 },
	{ "__ffsti2", KIND_COUNT, 128, (generic_fn)__ffsti2 },
	{ "__parityti2", KIND_COUNT, 128, (generic_fn)__parityti2 },
	{ "__popcountti2", KIND_COUNT, 128, (generic_fn)__popcountti2 },
	{ "__addvti3", KIND_BIN, 128, (generic_fn)__addvti3 },
	{ "__subvti3", KIND_BIN, 128, (generic_fn)__subvti3 },
	{ "__mulvti3", KIND_BIN, 128, (generic_fn)__mulvti3 },
	{ "__negvti2", KIND_UNARY, 128, (generic_fn)__negvti2 },
	{ "__absvti2", KIND_UNARY, 128, (generic_fn)__absvti2 },
};

/*
 * Every conversion function under test.
 *
 * Signed and unsigned conversions share a calling convention, so each is
 * called through the unsigned form of its type.
 */
static const struct conv_entry conv_entries[] = {
	{ "__floattisf", 1, FORMAT_BINARY32, 128, (generic_fn)__floattisf },
	{ "__floattidf", 1, FORMAT_BINARY64, 128, (generic_fn)__floattidf },
	{ "__floatuntisf", 1, FORMAT_BINARY32, 128, (generic_fn)__floatuntisf },
	{ "__floatuntidf", 1, FORMAT_BINARY64, 128, (generic_fn)__floatuntidf },
	{ "__floatdixf", 1, FORMAT_X87, 64, (generic_fn)__floatdixf },
	{ "__floatundixf", 1, FORMAT_X87, 64, (generic_fn)__floatundixf },
	{ "__floattixf", 1, FORMAT_X87, 128, (generic_fn)__floattixf },
	{ "__floatuntixf", 1, FORMAT_X87, 128, (generic_fn)__floatuntixf },
	{ "__fixsfti", 0, FORMAT_BINARY32, 128, (generic_fn)__fixsfti },
	{ "__fixdfti", 0, FORMAT_BINARY64, 128, (generic_fn)__fixdfti },
	{ "__fixunssfti", 0, FORMAT_BINARY32, 128, (generic_fn)__fixunssfti },
	{ "__fixunsdfti", 0, FORMAT_BINARY64, 128, (generic_fn)__fixunsdfti },
	{ "__fixxfdi", 0, FORMAT_X87, 64, (generic_fn)__fixxfdi },
	{ "__fixunsxfdi", 0, FORMAT_X87, 64, (generic_fn)__fixunsxfdi },
	{ "__fixunsxfsi", 0, FORMAT_X87, 32, (generic_fn)__fixunsxfsi },
	{ "__fixxfti", 0, FORMAT_X87, 128, (generic_fn)__fixxfti },
	{ "__fixunsxfti", 0, FORMAT_X87, 128, (generic_fn)__fixunsxfti },
#if TEST_HAS_TF
	{ "__floattitf", 1, FORMAT_BINARY128, 128, (generic_fn)__floattitf },
	{ "__floatuntitf", 1, FORMAT_BINARY128, 128, (generic_fn)__floatuntitf },
	{ "__fixtfti", 0, FORMAT_BINARY128, 128, (generic_fn)__fixtfti },
	{ "__fixunstfti", 0, FORMAT_BINARY128, 128, (generic_fn)__fixunstfti },
#endif
};

/*
 * Every complex arithmetic and power function under test.
 */
static const struct fp_entry fp_entries[] = {
	{ "__mulsc3", FP_COMPLEX, FORMAT_BINARY32, (generic_fn)__mulsc3 },
	{ "__divsc3", FP_COMPLEX, FORMAT_BINARY32, (generic_fn)__divsc3 },
	{ "__muldc3", FP_COMPLEX, FORMAT_BINARY64, (generic_fn)__muldc3 },
	{ "__divdc3", FP_COMPLEX, FORMAT_BINARY64, (generic_fn)__divdc3 },
	{ "__mulxc3", FP_COMPLEX, FORMAT_X87, (generic_fn)__mulxc3 },
	{ "__divxc3", FP_COMPLEX, FORMAT_X87, (generic_fn)__divxc3 },
	{ "__powisf2", FP_POWI, FORMAT_BINARY32, (generic_fn)__powisf2 },
	{ "__powidf2", FP_POWI, FORMAT_BINARY64, (generic_fn)__powidf2 },
	{ "__powixf2", FP_POWI, FORMAT_X87, (generic_fn)__powixf2 },
#if TEST_HAS_TF
	{ "__multc3", FP_COMPLEX, FORMAT_BINARY128, (generic_fn)__multc3 },
	{ "__divtc3", FP_COMPLEX, FORMAT_BINARY128, (generic_fn)__divtc3 },
	{ "__powitf2", FP_POWI, FORMAT_BINARY128, (generic_fn)__powitf2 },
#endif
};

/* Forward declarations. */
static const struct entry *find_entry(const char *name);
static const struct conv_entry *find_conv_entry(const char *name);
static const struct fp_entry *find_fp_entry(const char *name);
static void call_fp_entry(const struct fp_entry *entry, const struct value *in, struct value *out);
static int value_is_nan(enum format format, struct value value);
static int fp_values_match(enum format format, struct value actual, struct value expected);
static int run_fp_vector(const struct fp_entry *entry, char **saveptr, long number);
static void call_conv_entry(const struct conv_entry *entry, struct value in, struct value *out);
static int run_conv_vector(const struct conv_entry *entry, char **saveptr, long number);
static int run_table(const char *path, long *number);
static int check_float_formats(void);
static float value_to_f32(struct value value);
static double value_to_f64(struct value value);
static long double value_to_x87(struct value value);
static struct value f32_to_value(float number);
static struct value f64_to_value(double number);
static struct value x87_to_value(long double number);
#if TEST_HAS_TF
static test_tf value_to_tf(struct value value);
static struct value tf_to_value(test_tf number);
#endif
static int arity_in(enum kind kind);
static int arity_out(enum kind kind);
static int takes_pointer(enum kind kind);
static int index_has_high_half(enum kind kind, int index);
static struct value parse_hex(const char *text);
static test_tu to_tu(struct value value);
static struct value from_tu(test_tu value);
static void call_entry(const struct entry *entry, const struct value *in, struct value *out, int null_pointer);
static int run_vector(char *line, long number);
static int run_abort_case(const char *name, struct value a, struct value b);
static int run_abort_cases(void);
static uint64_t width_mask(int width);

/* How many mismatches have been printed. */
static int reported;

/*
 * Runs the whole test: each table, then the overflow cases.
 */
int
main(
	int argc,
	char **argv)
{
	long number;
	long failures;
	int index;
	int status;

	/* Needs the path of at least one table. */
	if (argc < 2) {
		fprintf(stderr, "usage: rt-test vectors-file...\n");

		return 2;
	}

	/* Checks that the floating-point types are the formats the tables assume. */
	if (check_float_formats() != 0)
		return 2;

	/* Runs every line of every table. */
	number = 0;
	failures = 0;
	for (index = 1;
	     index < argc;
	     index++) {
		status = run_table(argv[index], &number);
		if (status < 0)
			return 2;
		failures += status;
	}

	/* Runs the overflow cases of the trapping functions. */
	status = run_abort_cases();
	if (status != 0)
		failures++;

	/* Reports a failure of any kind. */
	if (failures != 0) {
		printf("rt-test: FAIL (%ld failures, %ld vectors)\n", failures, number);

		return 1;
	}

	/* Succeeded: every vector matched. */
	printf("rt-test: PASS (%ld vectors)\n", number);

	return 0;
}

/*
 * Runs every line of one table and reports how many lines failed, or -1 when the table cannot be read.
 *
 * The line counter is shared across tables, so it is also the number of vectors run.
 */
static int
run_table(
	const char *path,
	long *number)
{
	FILE *file;
	char line[LINE_SIZE];
	long failures;
	int status;

	/* Opens the table. */
	file = fopen(path, "r");
	if (file == NULL) {
		fprintf(stderr, "rt-test: cannot open %s\n", path);

		return -1;
	}

	/* Runs every line of the table. */
	failures = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		(*number)++;
		status = run_vector(line, *number);
		if (status != 0)
			failures++;
	}
	fclose(file);

	/* Reports how many lines failed. */
	return (int)failures;
}

/*
 * Reports 1 when the floating-point types are not the formats the conversion tables describe.
 */
static int
check_float_formats(void)
{
	/* float and double must be IEEE 754 binary32 and binary64. */
	if (FLT_MANT_DIG != 24) {
		fprintf(stderr, "rt-test: float is not binary32\n");

		return 1;
	}
	if (DBL_MANT_DIG != 53) {
		fprintf(stderr, "rt-test: double is not binary64\n");

		return 1;
	}

	/* long double must be the x87 extended format, with at least ten bytes of storage. */
	if (LDBL_MANT_DIG != 64) {
		fprintf(stderr, "rt-test: long double is not the x87 extended format\n");

		return 1;
	}
	if (sizeof(long double) < 10) {
		fprintf(stderr, "rt-test: long double has fewer than ten bytes\n");

		return 1;
	}

#if TEST_HAS_TF
	/* The binary128 type must have a 113-bit significand and at least sixteen bytes of storage. */
	if (sizeof(test_tf) < 16) {
		fprintf(stderr, "rt-test: the binary128 type has fewer than sixteen bytes\n");

		return 1;
	}
#endif

	/* The formats are the expected ones. */
	return 0;
}

/*
 * Finds a conversion function of the table by its name.
 */
static const struct conv_entry *
find_conv_entry(
	const char *name)
{
	size_t index;

	/* Looks at each entry in turn. */
	for (index = 0;
	     index < sizeof(conv_entries) / sizeof(conv_entries[0]);
	     index++) {
		if (strcmp(conv_entries[index].name, name) == 0)
			return &conv_entries[index];
	}

	/* No such function. */
	return NULL;
}

/*
 * Builds a float from the low 32 bits of a table value, as bits.
 */
static float
value_to_f32(
	struct value value)
{
	union {
		float number;
		uint32_t bits;
	} holder;

	/* Copies the bits in. */
	holder.bits = (uint32_t)value.low;

	/* Reports the float. */
	return holder.number;
}

/*
 * Builds a double from the 64 bits of a table value, as bits.
 */
static double
value_to_f64(
	struct value value)
{
	union {
		double number;
		uint64_t bits;
	} holder;

	/* Copies the bits in. */
	holder.bits = value.low;

	/* Reports the double. */
	return holder.number;
}

/*
 * Builds a long double from a table value: the significand in the low half and the sign and exponent in the high.
 */
static long double
value_to_x87(
	struct value value)
{
	union {
		long double number;
		unsigned char bytes[sizeof(long double)];
	} holder;
	size_t index;

	/* Clears the storage, so the bytes after the tenth are zero. */
	for (index = 0;
	     index < sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;

	/* Stores the significand, least significant byte first. */
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[index] = (unsigned char)((value.low >> (8 * index)) & 0xFF);

	/* Stores the sign and the exponent. */
	holder.bytes[8] = (unsigned char)(value.high & 0xFF);
	holder.bytes[9] = (unsigned char)((value.high >> 8) & 0xFF);

	/* Reports the long double. */
	return holder.number;
}

#if TEST_HAS_TF

/*
 * Builds a binary128 number from a table value: the low half in the first eight bytes and the high half in the next eight.
 */
static test_tf
value_to_tf(
	struct value value)
{
	union {
		test_tf number;
		unsigned char bytes[sizeof(test_tf)];
	} holder;
	size_t index;

	/* Clears the storage. */
	for (index = 0;
	     index < sizeof(holder.bytes);
	     index++)
		holder.bytes[index] = 0;

	/* Stores the low half and the high half, least significant byte first. */
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[index] = (unsigned char)((value.low >> (8 * index)) & 0xFF);
	for (index = 0;
	     index < 8;
	     index++)
		holder.bytes[8 + index] = (unsigned char)((value.high >> (8 * index)) & 0xFF);

	/* Reports the number. */
	return holder.number;
}

/*
 * Reports the sixteen bytes of a binary128 number as a table value.
 */
static struct value
tf_to_value(
	test_tf number)
{
	union {
		test_tf number;
		unsigned char bytes[sizeof(test_tf)];
	} holder;
	struct value value;
	int index;

	/* Copies the number out. */
	holder.number = number;

	/* Reads the low half and the high half, least significant byte first. */
	value.low = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		value.low = (value.low << 8) | holder.bytes[index];
	value.high = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		value.high = (value.high << 8) | holder.bytes[8 + index];

	/* Reports the value. */
	return value;
}

#endif

/*
 * Reports the bit pattern of a float as a table value.
 */
static struct value
f32_to_value(
	float number)
{
	union {
		float number;
		uint32_t bits;
	} holder;
	struct value value;

	/* Copies the bits out. */
	holder.number = number;
	value.low = holder.bits;
	value.high = 0;

	/* Reports the bits. */
	return value;
}

/*
 * Reports the bit pattern of a double as a table value.
 */
static struct value
f64_to_value(
	double number)
{
	union {
		double number;
		uint64_t bits;
	} holder;
	struct value value;

	/* Copies the bits out. */
	holder.number = number;
	value.low = holder.bits;
	value.high = 0;

	/* Reports the bits. */
	return value;
}

/*
 * Reports the ten bytes of a long double as a table value.
 */
static struct value
x87_to_value(
	long double number)
{
	union {
		long double number;
		unsigned char bytes[sizeof(long double)];
	} holder;
	struct value value;
	int index;

	/* Copies the number out. */
	holder.number = number;

	/* Reads the significand from the first eight bytes, least significant first. */
	value.low = 0;
	for (index = 7;
	     index >= 0;
	     index--)
		value.low = (value.low << 8) | holder.bytes[index];

	/* Reads the sign and the exponent from the next two. */
	value.high = (uint64_t)holder.bytes[8] | ((uint64_t)holder.bytes[9] << 8);

	/* Reports the value. */
	return value;
}

/*
 * Calls one conversion function with its input and gathers its output.
 *
 * A floating-point value goes in and comes out as a bit pattern.
 */
static void
call_conv_entry(
	const struct conv_entry *entry,
	struct value in,
	struct value *out)
{
	tu_to_f32_fn tu_to_f32;
	tu_to_f64_fn tu_to_f64;
	tu_to_x87_fn tu_to_x87;
	u64_to_x87_fn u64_to_x87;
	f32_to_tu_fn f32_to_tu;
	f64_to_tu_fn f64_to_tu;
	x87_to_tu_fn x87_to_tu;
	x87_to_u64_fn x87_to_u64;
	x87_to_u32_fn x87_to_u32;
#if TEST_HAS_TF
	tu_to_tf_fn tu_to_tf;
	tf_to_tu_fn tf_to_tu;
#endif

	/* Starts with an empty output. */
	out->low = 0;
	out->high = 0;

	/* An integer goes to a floating-point format. */
	if (entry->to_float != 0) {
		if (entry->format == FORMAT_BINARY32) {
			tu_to_f32 = (tu_to_f32_fn)entry->function;
			*out = f32_to_value(tu_to_f32(to_tu(in)));
		} else if (entry->format == FORMAT_BINARY64) {
			tu_to_f64 = (tu_to_f64_fn)entry->function;
			*out = f64_to_value(tu_to_f64(to_tu(in)));
#if TEST_HAS_TF
		} else if (entry->format == FORMAT_BINARY128) {
			tu_to_tf = (tu_to_tf_fn)entry->function;
			*out = tf_to_value(tu_to_tf(to_tu(in)));
#endif
		} else if (entry->width == 64) {
			u64_to_x87 = (u64_to_x87_fn)entry->function;
			*out = x87_to_value(u64_to_x87(in.low));
		} else {
			tu_to_x87 = (tu_to_x87_fn)entry->function;
			*out = x87_to_value(tu_to_x87(to_tu(in)));
		}

		return;
	}

	/* A floating-point format goes to an integer. */
	if (entry->format == FORMAT_BINARY32) {
		f32_to_tu = (f32_to_tu_fn)entry->function;
		*out = from_tu(f32_to_tu(value_to_f32(in)));
	} else if (entry->format == FORMAT_BINARY64) {
		f64_to_tu = (f64_to_tu_fn)entry->function;
		*out = from_tu(f64_to_tu(value_to_f64(in)));
#if TEST_HAS_TF
	} else if (entry->format == FORMAT_BINARY128) {
		tf_to_tu = (tf_to_tu_fn)entry->function;
		*out = from_tu(tf_to_tu(value_to_tf(in)));
#endif
	} else if (entry->width == 128) {
		x87_to_tu = (x87_to_tu_fn)entry->function;
		*out = from_tu(x87_to_tu(value_to_x87(in)));
	} else if (entry->width == 64) {
		x87_to_u64 = (x87_to_u64_fn)entry->function;
		out->low = x87_to_u64(value_to_x87(in));
	} else {
		x87_to_u32 = (x87_to_u32_fn)entry->function;
		out->low = x87_to_u32(value_to_x87(in));
	}
}

/*
 * Runs one conversion line of the table and reports 1 when the result differs.
 *
 * The line's name has been read; the input and the expected output follow.
 */
static int
run_conv_vector(
	const struct conv_entry *entry,
	char **saveptr,
	long number)
{
	struct value in;
	struct value expected;
	struct value actual;
	char *token;
	int match;

	/* Reads the input and the expected output. */
	token = strtok_r(NULL, " \n", saveptr);
	if (token == NULL) {
		fprintf(stderr, "rt-test: line %ld: too few fields\n", number);

		return 1;
	}
	in = parse_hex(token);
	token = strtok_r(NULL, " \n", saveptr);
	if (token == NULL) {
		fprintf(stderr, "rt-test: line %ld: too few fields\n", number);

		return 1;
	}
	expected = parse_hex(token);

	/* Calls the function. */
	call_conv_entry(entry, in, &actual);

	/*
	 * Compares the result.  The width that counts is that of the floating-point
	 * format when the function produces one, and that of the integer otherwise.
	 */
	match = 1;
	if (entry->to_float != 0) {
		if (entry->format == FORMAT_BINARY32) {
			actual.low &= width_mask(32);
		} else if (entry->format == FORMAT_X87) {
			actual.high &= 0xFFFF;
			if (actual.high != expected.high)
				match = 0;
		} else if (entry->format == FORMAT_BINARY128) {
			if (actual.high != expected.high)
				match = 0;
		}
		if (actual.low != expected.low)
			match = 0;
	} else {
		if (entry->width == 32)
			actual.low &= width_mask(32);
		if (actual.low != expected.low)
			match = 0;
		if (entry->width == 128) {
			if (actual.high != expected.high)
				match = 0;
		}
	}

	/* Reports the first few mismatches. */
	if (match == 0 && reported < REPORT_LIMIT) {
		reported++;
		fprintf(stderr, "rt-test: line %ld: %s mismatch: in %llx:%llx got %llx:%llx want %llx:%llx\n",
			number, entry->name,
			(unsigned long long)in.high, (unsigned long long)in.low,
			(unsigned long long)actual.high, (unsigned long long)actual.low,
			(unsigned long long)expected.high, (unsigned long long)expected.low);
	}

	/* Reports whether the line failed. */
	if (match == 0)
		return 1;

	/* Succeeded: the output matched. */
	return 0;
}

/*
 * Finds a complex arithmetic or power function of the table by its name.
 */
static const struct fp_entry *
find_fp_entry(
	const char *name)
{
	size_t index;

	/* Looks at each entry in turn. */
	for (index = 0;
	     index < sizeof(fp_entries) / sizeof(fp_entries[0]);
	     index++) {
		if (strcmp(fp_entries[index].name, name) == 0)
			return &fp_entries[index];
	}

	/* No such function. */
	return NULL;
}

/*
 * Calls one complex arithmetic or power function with its inputs and gathers its output.
 *
 * The inputs and the outputs are bit patterns.  The real part of a complex result goes to the first output and the
 * imaginary part to the second, read from the two-element representation of a complex number so that no library function
 * is involved.  Each call is made with the function's own types, not through a widened type, so the test checks the
 * calling convention of the entry point as well.
 */
static void
call_fp_entry(
	const struct fp_entry *entry,
	const struct value *in,
	struct value *out)
{
	complex32_fn complex32;
	complex64_fn complex64;
	complex80_fn complex80;
	powi32_fn powi32;
	powi64_fn powi64;
	powi80_fn powi80;
#if TEST_HAS_TF
	complex128_fn complex128;
	powi128_fn powi128;
	TEST_TF_COMPLEX result128;
	union {
		TEST_TF_COMPLEX number;
		test_tf parts[2];
	} holder128;
#endif
	float _Complex result32;
	double _Complex result64;
	long double _Complex result80;
	union {
		float _Complex number;
		float parts[2];
	} holder32;
	union {
		double _Complex number;
		double parts[2];
	} holder64;
	union {
		long double _Complex number;
		long double parts[2];
	} holder80;
	int exponent;

	/* Starts with an empty output. */
	memset(out, 0, 2 * sizeof(*out));

	/* A power takes a value and an int, and gives one value. */
	if (entry->kind == FP_POWI) {
		exponent = (int)(int32_t)(uint32_t)in[1].low;
		if (entry->format == FORMAT_BINARY32) {
			powi32 = (powi32_fn)entry->function;
			out[0] = f32_to_value(powi32(value_to_f32(in[0]), exponent));
		} else if (entry->format == FORMAT_BINARY64) {
			powi64 = (powi64_fn)entry->function;
			out[0] = f64_to_value(powi64(value_to_f64(in[0]), exponent));
#if TEST_HAS_TF
		} else if (entry->format == FORMAT_BINARY128) {
			powi128 = (powi128_fn)entry->function;
			out[0] = tf_to_value(powi128(value_to_tf(in[0]), exponent));
#endif
		} else {
			powi80 = (powi80_fn)entry->function;
			out[0] = x87_to_value(powi80(value_to_x87(in[0]), exponent));
		}

		return;
	}

	/* A complex function takes four values and gives a complex number. */
	if (entry->format == FORMAT_BINARY32) {
		complex32 = (complex32_fn)entry->function;
		result32 = complex32(value_to_f32(in[0]), value_to_f32(in[1]), value_to_f32(in[2]), value_to_f32(in[3]));
		holder32.number = result32;
		out[0] = f32_to_value(holder32.parts[0]);
		out[1] = f32_to_value(holder32.parts[1]);
	} else if (entry->format == FORMAT_BINARY64) {
		complex64 = (complex64_fn)entry->function;
		result64 = complex64(value_to_f64(in[0]), value_to_f64(in[1]), value_to_f64(in[2]), value_to_f64(in[3]));
		holder64.number = result64;
		out[0] = f64_to_value(holder64.parts[0]);
		out[1] = f64_to_value(holder64.parts[1]);
#if TEST_HAS_TF
	} else if (entry->format == FORMAT_BINARY128) {
		complex128 = (complex128_fn)entry->function;
		result128 = complex128(value_to_tf(in[0]), value_to_tf(in[1]), value_to_tf(in[2]), value_to_tf(in[3]));
		holder128.number = result128;
		out[0] = tf_to_value(holder128.parts[0]);
		out[1] = tf_to_value(holder128.parts[1]);
#endif
	} else {
		complex80 = (complex80_fn)entry->function;
		result80 = complex80(value_to_x87(in[0]), value_to_x87(in[1]), value_to_x87(in[2]), value_to_x87(in[3]));
		holder80.number = result80;
		out[0] = x87_to_value(holder80.parts[0]);
		out[1] = x87_to_value(holder80.parts[1]);
	}
}

/*
 * Reports 1 when the bit pattern is a NaN of the format.
 */
static int
value_is_nan(
	enum format format,
	struct value value)
{
	/* binary32: an all-ones exponent and a fraction that is not zero. */
	if (format == FORMAT_BINARY32) {
		if (((value.low >> 23) & 0xFF) != 0xFF)
			return 0;
		if ((value.low & 0x7FFFFF) == 0)
			return 0;

		return 1;
	}

	/* binary64: the same with eleven exponent bits and fifty-two fraction bits. */
	if (format == FORMAT_BINARY64) {
		if (((value.low >> 52) & 0x7FF) != 0x7FF)
			return 0;
		if ((value.low & UINT64_C(0xFFFFFFFFFFFFF)) == 0)
			return 0;

		return 1;
	}

	/* binary128: the same with fifteen exponent bits and a 112-bit fraction. */
	if (format == FORMAT_BINARY128) {
		if (((value.high >> 48) & 0x7FFF) != 0x7FFF)
			return 0;
		if ((value.high & UINT64_C(0xFFFFFFFFFFFF)) == 0 && value.low == 0)
			return 0;

		return 1;
	}

	/* x87: an all-ones exponent and a fraction, below the stored leading bit, that is not zero. */
	if ((value.high & 0x7FFF) != 0x7FFF)
		return 0;
	if ((value.low & UINT64_C(0x7FFFFFFFFFFFFFFF)) == 0)
		return 0;

	/* A NaN. */
	return 1;
}

/*
 * Reports 1 when an actual result is the expected one: the same bits, or a NaN where a NaN is expected.
 */
static int
fp_values_match(
	enum format format,
	struct value actual,
	struct value expected)
{
	/* An expected NaN accepts any NaN, and only a NaN. */
	if (value_is_nan(format, expected) != 0) {
		if (value_is_nan(format, actual) != 0)
			return 1;

		return 0;
	}

	/* Anything else must be the same bits. */
	if (format == FORMAT_BINARY32) {
		if ((actual.low & width_mask(32)) != expected.low)
			return 0;

		return 1;
	}
	if (actual.low != expected.low)
		return 0;
	if (format == FORMAT_X87) {
		if ((actual.high & 0xFFFF) != expected.high)
			return 0;
	}
	if (format == FORMAT_BINARY128) {
		if (actual.high != expected.high)
			return 0;
	}

	/* The same bits. */
	return 1;
}

/*
 * Runs one complex arithmetic or power line of the table and reports 1 when a result differs.
 *
 * The line's name has been read; the inputs and the expected outputs follow.
 */
static int
run_fp_vector(
	const struct fp_entry *entry,
	char **saveptr,
	long number)
{
	struct value in[4];
	struct value expected[2];
	struct value actual[2];
	char *token;
	int inputs;
	int outputs;
	int index;
	int match;

	/* A complex function has four inputs and two outputs; a power has two inputs and one output. */
	inputs = 4;
	outputs = 2;
	if (entry->kind == FP_POWI) {
		inputs = 2;
		outputs = 1;
	}

	/* Reads the inputs and then the expected outputs. */
	memset(in, 0, sizeof(in));
	memset(expected, 0, sizeof(expected));
	for (index = 0;
	     index < inputs + outputs;
	     index++) {
		token = strtok_r(NULL, " \n", saveptr);
		if (token == NULL) {
			fprintf(stderr, "rt-test: line %ld: too few fields\n", number);

			return 1;
		}
		if (index < inputs)
			in[index] = parse_hex(token);
		else
			expected[index - inputs] = parse_hex(token);
	}

	/* Calls the function. */
	call_fp_entry(entry, in, actual);

	/* Compares each output. */
	match = 1;
	for (index = 0;
	     index < outputs;
	     index++) {
		if (fp_values_match(entry->format, actual[index], expected[index]) == 0)
			match = 0;
	}

	/* Reports the first few mismatches. */
	if (match == 0 && reported < REPORT_LIMIT) {
		reported++;
		fprintf(stderr, "rt-test: line %ld: %s mismatch: in %llx:%llx %llx:%llx %llx:%llx %llx:%llx got %llx:%llx %llx:%llx want %llx:%llx %llx:%llx\n",
			number, entry->name,
			(unsigned long long)in[0].high, (unsigned long long)in[0].low,
			(unsigned long long)in[1].high, (unsigned long long)in[1].low,
			(unsigned long long)in[2].high, (unsigned long long)in[2].low,
			(unsigned long long)in[3].high, (unsigned long long)in[3].low,
			(unsigned long long)actual[0].high, (unsigned long long)actual[0].low,
			(unsigned long long)actual[1].high, (unsigned long long)actual[1].low,
			(unsigned long long)expected[0].high, (unsigned long long)expected[0].low,
			(unsigned long long)expected[1].high, (unsigned long long)expected[1].low);
	}

	/* Reports whether the line failed. */
	if (match == 0)
		return 1;

	/* Succeeded: every output matched. */
	return 0;
}

/*
 * Finds a function of the table by its name.
 */
static const struct entry *
find_entry(
	const char *name)
{
	size_t index;

	/* Looks at each entry in turn. */
	for (index = 0;
	     index < sizeof(entries) / sizeof(entries[0]);
	     index++) {
		if (strcmp(entries[index].name, name) == 0)
			return &entries[index];
	}

	/* No such function. */
	return NULL;
}

/*
 * Reports how many input values a function of this shape takes.
 */
static int
arity_in(
	enum kind kind)
{
	/* One input for the one-value shapes. */
	if (kind == KIND_UNARY)
		return 1;
	if (kind == KIND_COUNT)
		return 1;

	/* Two inputs for the rest. */
	return 2;
}

/*
 * Reports 1 when a function of this shape takes a pointer for a second result.
 */
static int
takes_pointer(
	enum kind kind)
{
	/* Division and overflow-checking multiplication do. */
	if (kind == KIND_DIVMOD)
		return 1;
	if (kind == KIND_MULO)
		return 1;

	/* The rest do not. */
	return 0;
}

/*
 * Reports 1 when output number index of a 128-bit function of this shape has a high half to compare.
 */
static int
index_has_high_half(
	enum kind kind,
	int index)
{
	/* The comparison and counting functions give an int. */
	if (kind == KIND_CMP)
		return 0;
	if (kind == KIND_COUNT)
		return 0;

	/* The first output is a 128-bit value; the second is one only for a division. */
	if (index == 0)
		return 1;
	if (kind == KIND_DIVMOD)
		return 1;

	/* The overflow flag has no high half. */
	return 0;
}

/*
 * Reports how many expected values a function of this shape gives.
 */
static int
arity_out(
	enum kind kind)
{
	/* A quotient and a second value for these. */
	if (kind == KIND_DIVMOD)
		return 2;
	if (kind == KIND_MULO)
		return 2;

	/* One result for the rest. */
	return 1;
}

/*
 * Reads a hexadecimal number of up to 32 digits.
 */
static struct value
parse_hex(
	const char *text)
{
	struct value value;
	int digit;

	/* Shifts each digit in at the bottom of the 128-bit pair. */
	value.low = 0;
	value.high = 0;
	for (;
	     *text != '\0';
	     text++) {
		digit = 0;
		if (*text >= 'a')
			digit = *text - 'a' + 10;
		else
			digit = *text - '0';
		value.high = (value.high << 4) | (value.low >> 60);
		value.low = (value.low << 4) | (uint64_t)digit;
	}

	/* Reports the number. */
	return value;
}

/*
 * Reports a mask with one bit set for each bit of the width, at most 64.
 */
static uint64_t
width_mask(
	int width)
{
	/* A 64-bit word or wider is all ones. */
	if (width >= 64)
		return UINT64_MAX;

	/* A narrower one needs its top cut off. */
	return (UINT64_C(1) << width) - 1;
}

/*
 * Turns a pair of halves into the type the 128-bit functions are called with.
 */
static test_tu
to_tu(
	struct value value)
{
	test_tu result;

#if TEST_PAIR
	/* The pair is the type. */
	result.low = value.low;
	result.high = value.high;
#else
	/* Puts the high half above the low half. */
	result = value.high;
	result <<= 64;
	result |= value.low;
#endif

	/* Reports the converted value. */
	return result;
}

/*
 * Turns the type the 128-bit functions return into a pair of halves.
 */
static struct value
from_tu(
	test_tu value)
{
	struct value result;

#if TEST_PAIR
	/* The pair is the type. */
	result.low = value.low;
	result.high = value.high;
#else
	/* Takes the low half by truncation and the high half by shifting down. */
	result.low = (uint64_t)value;
	result.high = (uint64_t)(value >> 64);
#endif

	/* Reports the converted value. */
	return result;
}

/*
 * Calls one function with its inputs and gathers its outputs.
 *
 * With null_pointer set, the pointer a division or overflow-checking function
 * takes is null, so only the returned value is gathered.  Otherwise the
 * pointed-to value starts as a pattern no result has, so a function that
 * leaves it unwritten is caught.
 */
static void
call_entry(
	const struct entry *entry,
	const struct value *in,
	struct value *out,
	int null_pointer)
{
	bin32_fn bin32;
	bin64_fn bin64;
	bin128_fn bin128;
	divmod32_fn divmod32;
	divmod64_fn divmod64;
	divmod128_fn divmod128;
	mulo32_fn mulo32;
	mulo64_fn mulo64;
	mulo128_fn mulo128;
	shift64_fn shift64;
	shift128_fn shift128;
	unary32_fn unary32;
	unary64_fn unary64;
	unary128_fn unary128;
	cmp64_fn cmp64;
	cmp128_fn cmp128;
	count32_fn count32;
	count64_fn count64;
	count128_fn count128;
	uint32_t rest32;
	uint64_t rest64;
	test_tu rest128;
	uint32_t *rest32_pointer;
	uint64_t *rest64_pointer;
	test_tu *rest128_pointer;
	int *flag_pointer;
	struct value pattern;
	int flag;
	int number;

	/* Starts with empty outputs. */
	out[0].low = 0;
	out[0].high = 0;
	out[1].low = 0;
	out[1].high = 0;
	number = 0;

	/* Gives the pointed-to values a pattern that no correct result has. */
	flag = FLAG_PATTERN;
	rest32 = UINT32_C(0xA5A5A5A5);
	rest64 = UINT64_C(0xA5A5A5A5A5A5A5A5);
	pattern.low = UINT64_C(0xA5A5A5A5A5A5A5A5);
	pattern.high = UINT64_C(0xA5A5A5A5A5A5A5A5);
	rest128 = to_tu(pattern);

	/* Points at them, or at nothing when the caller asked for the null path. */
	rest32_pointer = &rest32;
	rest64_pointer = &rest64;
	rest128_pointer = &rest128;
	flag_pointer = &flag;
	if (null_pointer != 0) {
		rest32_pointer = NULL;
		rest64_pointer = NULL;
		rest128_pointer = NULL;
		flag_pointer = NULL;
	}

	/* Calls the function the way its shape and width say. */
	switch (entry->kind) {
	case KIND_BIN:
		if (entry->width == 32) {
			bin32 = (bin32_fn)entry->function;
			out[0].low = bin32((uint32_t)in[0].low, (uint32_t)in[1].low);
		} else if (entry->width == 64) {
			bin64 = (bin64_fn)entry->function;
			out[0].low = bin64(in[0].low, in[1].low);
		} else {
			bin128 = (bin128_fn)entry->function;
			out[0] = from_tu(bin128(to_tu(in[0]), to_tu(in[1])));
		}
		break;
	case KIND_DIVMOD:
		if (entry->width == 32) {
			divmod32 = (divmod32_fn)entry->function;
			out[0].low = divmod32((uint32_t)in[0].low, (uint32_t)in[1].low, rest32_pointer);
			out[1].low = rest32;
		} else if (entry->width == 64) {
			divmod64 = (divmod64_fn)entry->function;
			out[0].low = divmod64(in[0].low, in[1].low, rest64_pointer);
			out[1].low = rest64;
		} else {
			divmod128 = (divmod128_fn)entry->function;
			out[0] = from_tu(divmod128(to_tu(in[0]), to_tu(in[1]), rest128_pointer));
			out[1] = from_tu(rest128);
		}
		break;
	case KIND_MULO:
		if (entry->width == 32) {
			mulo32 = (mulo32_fn)entry->function;
			out[0].low = mulo32((uint32_t)in[0].low, (uint32_t)in[1].low, flag_pointer);
		} else if (entry->width == 64) {
			mulo64 = (mulo64_fn)entry->function;
			out[0].low = mulo64(in[0].low, in[1].low, flag_pointer);
		} else {
			mulo128 = (mulo128_fn)entry->function;
			out[0] = from_tu(mulo128(to_tu(in[0]), to_tu(in[1]), flag_pointer));
		}
		out[1].low = (uint64_t)(unsigned int)flag;
		break;
	case KIND_SHIFT:
		if (entry->width == 64) {
			shift64 = (shift64_fn)entry->function;
			out[0].low = shift64(in[0].low, (int)in[1].low);
		} else {
			shift128 = (shift128_fn)entry->function;
			out[0] = from_tu(shift128(to_tu(in[0]), (int)in[1].low));
		}
		break;
	case KIND_UNARY:
		if (entry->width == 32) {
			unary32 = (unary32_fn)entry->function;
			out[0].low = unary32((uint32_t)in[0].low);
		} else if (entry->width == 64) {
			unary64 = (unary64_fn)entry->function;
			out[0].low = unary64(in[0].low);
		} else {
			unary128 = (unary128_fn)entry->function;
			out[0] = from_tu(unary128(to_tu(in[0])));
		}
		break;
	case KIND_CMP:
		if (entry->width == 64) {
			cmp64 = (cmp64_fn)entry->function;
			number = cmp64(in[0].low, in[1].low);
		} else {
			cmp128 = (cmp128_fn)entry->function;
			number = cmp128(to_tu(in[0]), to_tu(in[1]));
		}
		out[0].low = (uint64_t)(unsigned int)number;
		break;
	case KIND_COUNT:
		if (entry->width == 32) {
			count32 = (count32_fn)entry->function;
			number = count32((uint32_t)in[0].low);
		} else if (entry->width == 64) {
			count64 = (count64_fn)entry->function;
			number = count64(in[0].low);
		} else {
			count128 = (count128_fn)entry->function;
			number = count128(to_tu(in[0]));
		}
		out[0].low = (uint64_t)(unsigned int)number;
		break;
	}

	/* The 32-bit functions return a 32-bit type, so the upper bits of the holder carry nothing. */
	if (entry->width == 32) {
		out[0].low &= width_mask(32);
		out[1].low &= width_mask(32);
	}
}

/*
 * Runs one line of the table and reports 1 when the function's results differ.
 */
static int
run_vector(
	char *line,
	long number)
{
	const struct entry *entry;
	const struct conv_entry *conv;
	const struct fp_entry *fp;
	struct value in[2];
	struct value expected[2];
	struct value actual[2];
	struct value with_null[2];
	char *saveptr;
	char *token;
	int inputs;
	int outputs;
	int index;
	int match;

	/* Reads the function name. */
	saveptr = NULL;
	token = strtok_r(line, " \n", &saveptr);
	if (token == NULL)
		return 0;
	conv = find_conv_entry(token);
	if (conv != NULL)
		return run_conv_vector(conv, &saveptr, number);
	fp = find_fp_entry(token);
	if (fp != NULL)
		return run_fp_vector(fp, &saveptr, number);
	entry = find_entry(token);
	if (entry == NULL) {
		fprintf(stderr, "rt-test: line %ld: unknown function %s\n", number, token);

		return 1;
	}

	/* Reads the inputs and then the expected outputs. */
	inputs = arity_in(entry->kind);
	outputs = arity_out(entry->kind);
	memset(in, 0, sizeof(in));
	memset(expected, 0, sizeof(expected));
	for (index = 0;
	     index < inputs + outputs;
	     index++) {
		token = strtok_r(NULL, " \n", &saveptr);
		if (token == NULL) {
			fprintf(stderr, "rt-test: line %ld: too few fields\n", number);

			return 1;
		}
		if (index < inputs)
			in[index] = parse_hex(token);
		else
			expected[index - inputs] = parse_hex(token);
	}

	/* Calls the function. */
	call_entry(entry, in, actual, 0);

	/* Compares the outputs; a width of 64 or less leaves the high half unused. */
	match = 1;
	for (index = 0;
	     index < outputs;
	     index++) {
		if (actual[index].low != expected[index].low)
			match = 0;
		if (entry->width == 128) {
			if (index_has_high_half(entry->kind, index) != 0) {
				if (actual[index].high != expected[index].high)
					match = 0;
			}
		}
	}

	/* A null pointer must not change the returned value. */
	if (takes_pointer(entry->kind) != 0) {
		call_entry(entry, in, with_null, 1);
		if (with_null[0].low != expected[0].low)
			match = 0;
		if (entry->width == 128) {
			if (with_null[0].high != expected[0].high)
				match = 0;
		}
	}

	/* Reports the first few mismatches. */
	if (match == 0 && reported < REPORT_LIMIT) {
		reported++;
		fprintf(stderr, "rt-test: line %ld: %s mismatch: in %llx:%llx %llx:%llx got %llx:%llx %llx:%llx want %llx:%llx %llx:%llx\n",
			number, entry->name,
			(unsigned long long)in[0].high, (unsigned long long)in[0].low,
			(unsigned long long)in[1].high, (unsigned long long)in[1].low,
			(unsigned long long)actual[0].high, (unsigned long long)actual[0].low,
			(unsigned long long)actual[1].high, (unsigned long long)actual[1].low,
			(unsigned long long)expected[0].high, (unsigned long long)expected[0].low,
			(unsigned long long)expected[1].high, (unsigned long long)expected[1].low);
	}

	/* Reports whether the line failed. */
	if (match == 0)
		return 1;

	/* Succeeded: every output matched. */
	return 0;
}

/*
 * Calls a trapping function in a child process and reports 1 unless the child ends with SIGABRT.
 */
static int
run_abort_case(
	const char *name,
	struct value a,
	struct value b)
{
	const struct entry *entry;
	struct value in[2];
	struct value out[2];
	struct rlimit limit;
	pid_t child;
	pid_t waited;
	int status;

	/* Finds the function. */
	entry = find_entry(name);
	if (entry == NULL) {
		fprintf(stderr, "rt-test: unknown function %s\n", name);

		return 1;
	}

	/* Starts a child so the abort does not end this program. */
	in[0] = a;
	in[1] = b;
	fflush(NULL);
	child = fork();
	if (child < 0) {
		fprintf(stderr, "rt-test: fork failed\n");

		return 1;
	}

	/* The child calls the function and leaves quietly if it returns. */
	if (child == 0) {
		limit.rlim_cur = 0;
		limit.rlim_max = 0;
		setrlimit(RLIMIT_CORE, &limit);
		call_entry(entry, in, out, 0);
		_exit(0);
	}

	/* Waits for the child. */
	waited = waitpid(child, &status, 0);
	if (waited != child) {
		fprintf(stderr, "rt-test: waitpid failed\n");

		return 1;
	}

	/* The function must have ended the child with SIGABRT. */
	if (!WIFSIGNALED(status)) {
		fprintf(stderr, "rt-test: %s did not abort on overflow\n", name);

		return 1;
	}
	if (WTERMSIG(status) != SIGABRT) {
		fprintf(stderr, "rt-test: %s did not abort on overflow\n", name);

		return 1;
	}

	/* Succeeded: the child aborted. */
	return 0;
}

/*
 * Runs the overflow case of every trapping function and reports 1 when any did not abort.
 */
static int
run_abort_cases(void)
{
	static const char *const suffixes[] = { "si", "di", "ti" };
	static const int widths[] = { 32, 64, 128 };
	char name[32];
	struct value zero;
	struct value one;
	struct value two;
	struct value largest;
	struct value smallest;
	struct value minus_one;
	int failures;
	int index;

	/* Builds the operands: the extremes of each width, set per width below. */
	zero.low = 0;
	zero.high = 0;
	one.low = 1;
	one.high = 0;
	two.low = 2;
	two.high = 0;

	/* Tries each width. */
	failures = 0;
	for (index = 0;
	     index < 3;
	     index++) {
		/* The largest and smallest signed values of the width. */
		if (widths[index] == 32) {
			largest.low = UINT64_C(0x7FFFFFFF);
			largest.high = 0;
			smallest.low = UINT64_C(0x80000000);
			smallest.high = 0;
			minus_one.low = UINT64_C(0xFFFFFFFF);
			minus_one.high = 0;
		} else if (widths[index] == 64) {
			largest.low = UINT64_C(0x7FFFFFFFFFFFFFFF);
			largest.high = 0;
			smallest.low = UINT64_C(0x8000000000000000);
			smallest.high = 0;
			minus_one.low = UINT64_MAX;
			minus_one.high = 0;
		} else {
			largest.low = UINT64_MAX;
			largest.high = UINT64_C(0x7FFFFFFFFFFFFFFF);
			smallest.low = 0;
			smallest.high = UINT64_C(0x8000000000000000);
			minus_one.low = UINT64_MAX;
			minus_one.high = UINT64_MAX;
		}

		/* The largest value plus one overflows. */
		snprintf(name, sizeof(name), "__addv%s3", suffixes[index]);
		failures += run_abort_case(name, largest, one);

		/* The smallest value minus one overflows. */
		snprintf(name, sizeof(name), "__subv%s3", suffixes[index]);
		failures += run_abort_case(name, smallest, one);

		/* The smallest value plus -1 overflows the other way. */
		snprintf(name, sizeof(name), "__addv%s3", suffixes[index]);
		failures += run_abort_case(name, smallest, minus_one);

		/* The largest value minus -1 overflows upward. */
		snprintf(name, sizeof(name), "__subv%s3", suffixes[index]);
		failures += run_abort_case(name, largest, minus_one);

		/* The smallest value times -1 has no representation. */
		snprintf(name, sizeof(name), "__mulv%s3", suffixes[index]);
		failures += run_abort_case(name, smallest, minus_one);

		/* The largest value times two overflows. */
		snprintf(name, sizeof(name), "__mulv%s3", suffixes[index]);
		failures += run_abort_case(name, largest, two);

		/* The smallest value has no negation. */
		snprintf(name, sizeof(name), "__negv%s2", suffixes[index]);
		failures += run_abort_case(name, smallest, zero);

		/* The smallest value has no absolute value. */
		snprintf(name, sizeof(name), "__absv%s2", suffixes[index]);
		failures += run_abort_case(name, smallest, zero);
	}

	/* Reports whether any case failed. */
	if (failures != 0)
		return 1;

	/* Succeeded: every overflow aborted. */
	return 0;
}
