/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vector instructions of WebAssembly's code units (vm/raw-vector.c),
 * assembled by hand: each instruction with its operands and result in
 * several places of the frame, its expected value written out byte by byte or
 * worked out a byte at a time; the memory instructions at the last bytes of
 * the memory and one past them; the rows of the operation table; units the
 * check refuses; calls that pass vectors; and, where the heap compiles these
 * units to machine code, that a unit with a vector instruction stays in the
 * interpreter while a function compiled to machine code calls it.
 *
 * The operations on lanes are compared with a model that works each lane out
 * in wide integers, or for the floating-point ones with the scalar operations
 * of vm/raw-float.h, over every pair of the values at the ends of the lanes
 * and over many random values.
 */

#include "vm/vm.h"
#include "vm/bytecode.h"
#include "vm/raw.h"
#include "vm/raw-vector.h"
#include "vm/raw-float.h"
#include "vm/internal.h"
#include "vm/jit/jit.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The number registers of the unit of one instruction, which it returns all. */
#define TEST_REGISTERS		16U

/* The functions and globals of the test's instance; global 1 is of references. */
#define TEST_FUNCTIONS		4U
#define TEST_GLOBALS		3U

/* The bytes of the memory, and those after it that nothing may write. */
#define TEST_MEMORY_BYTES	128U
#define TEST_BUFFER_BYTES	256U

/* The words of an assembled unit. */
#define TEST_WORDS		128U

/* The most seconds the program may take. */
#define TEST_SECONDS		240U

/* The values at the ends of a lane, and the random pairs each integer operation runs. */
#define TEST_EDGES		8U
#define TEST_RANDOM_INTEGERS	10000U

/* The random pairs each floating-point operation runs. */
#define TEST_RANDOM_FLOATS	100000U

/* The places the operands and the result of one instruction are put in. */
#define TEST_PLACES		10U

/* An instance of this test: the loop's part, then what it owns. */
struct test_instance {
	struct vm_raw_instance raw;
	vm_value functions[TEST_FUNCTIONS];
	uint64_t *globals[TEST_GLOBALS];
	uint64_t values[4];
};

/* Where one run puts the vectors, the scalar and the result. */
struct test_place {
	uint32_t vector[3];
	uint32_t scalar;
	uint32_t result;
};

/* What one instruction reads: its vectors, its scalar and its immediates in order. */
struct test_input {
	const uint8_t *vectors[3];
	uint64_t scalar;
	uint32_t immediates[4];
};

/* What an integer operation on lanes does with each of them. */
enum test_kind {
	TEST_EQ,
	TEST_NE,
	TEST_LT,
	TEST_GT,
	TEST_LE,
	TEST_GE,
	TEST_ADD,
	TEST_SUB,
	TEST_MUL,
	TEST_ADD_SATURATED,
	TEST_SUB_SATURATED,
	TEST_MIN,
	TEST_MAX,
	TEST_AVERAGE,
	TEST_ABS,
	TEST_NEG,
	TEST_ONES,
	TEST_SHL,
	TEST_SHR,
	TEST_ALL_TRUE,
	TEST_BITMASK,
	TEST_NARROW,
	TEST_EXTEND,
	TEST_EXTMUL,
	TEST_EXTADD,
	TEST_DOT,
	TEST_Q15
};

/* An integer operation: the bytes of the lanes it takes, their sign, and for a widening one which half it takes. */
struct test_integer_op {
	uint32_t op;
	enum test_kind kind;
	uint32_t width;
	int is_signed;
	uint32_t high;
};

#define TEST_INTEGER(name, kind, width, is_signed, high)	{ VM_RAW_##name, TEST_##kind, width, is_signed, high },

/* The six comparisons of a shape of lanes whose sign does not matter to them, and those that it does. */
#define TEST_COMPARISONS(shape, width) \
	TEST_INTEGER(shape##_EQ, EQ, width, 0, 0U) \
	TEST_INTEGER(shape##_NE, NE, width, 0, 0U) \
	TEST_INTEGER(shape##_LT_S, LT, width, 1, 0U) \
	TEST_INTEGER(shape##_LT_U, LT, width, 0, 0U) \
	TEST_INTEGER(shape##_GT_S, GT, width, 1, 0U) \
	TEST_INTEGER(shape##_GT_U, GT, width, 0, 0U) \
	TEST_INTEGER(shape##_LE_S, LE, width, 1, 0U) \
	TEST_INTEGER(shape##_LE_U, LE, width, 0, 0U) \
	TEST_INTEGER(shape##_GE_S, GE, width, 1, 0U) \
	TEST_INTEGER(shape##_GE_U, GE, width, 0, 0U)

/* The operations every shape of lanes has. */
#define TEST_LANEWISE(shape, width) \
	TEST_INTEGER(shape##_ADD, ADD, width, 0, 0U) \
	TEST_INTEGER(shape##_SUB, SUB, width, 0, 0U) \
	TEST_INTEGER(shape##_ABS, ABS, width, 1, 0U) \
	TEST_INTEGER(shape##_NEG, NEG, width, 0, 0U) \
	TEST_INTEGER(shape##_SHL, SHL, width, 0, 0U) \
	TEST_INTEGER(shape##_SHR_S, SHR, width, 1, 0U) \
	TEST_INTEGER(shape##_SHR_U, SHR, width, 0, 0U) \
	TEST_INTEGER(shape##_ALL_TRUE, ALL_TRUE, width, 0, 0U) \
	TEST_INTEGER(shape##_BITMASK, BITMASK, width, 0, 0U)

/* The minimum and maximum of a shape that has them. */
#define TEST_EXTREMES(shape, width) \
	TEST_INTEGER(shape##_MIN_S, MIN, width, 1, 0U) \
	TEST_INTEGER(shape##_MIN_U, MIN, width, 0, 0U) \
	TEST_INTEGER(shape##_MAX_S, MAX, width, 1, 0U) \
	TEST_INTEGER(shape##_MAX_U, MAX, width, 0, 0U)

/* The saturating operations and the average of a shape that has them. */
#define TEST_SATURATING(shape, width) \
	TEST_INTEGER(shape##_ADD_SAT_S, ADD_SATURATED, width, 1, 0U) \
	TEST_INTEGER(shape##_ADD_SAT_U, ADD_SATURATED, width, 0, 0U) \
	TEST_INTEGER(shape##_SUB_SAT_S, SUB_SATURATED, width, 1, 0U) \
	TEST_INTEGER(shape##_SUB_SAT_U, SUB_SATURATED, width, 0, 0U) \
	TEST_INTEGER(shape##_AVGR_U, AVERAGE, width, 0, 0U)

/* The widening operations from a shape of width bytes. */
#define TEST_WIDENING(target, source, width) \
	TEST_INTEGER(target##_EXTEND_LOW_##source##_S, EXTEND, width, 1, 0U) \
	TEST_INTEGER(target##_EXTEND_HIGH_##source##_S, EXTEND, width, 1, 1U) \
	TEST_INTEGER(target##_EXTEND_LOW_##source##_U, EXTEND, width, 0, 0U) \
	TEST_INTEGER(target##_EXTEND_HIGH_##source##_U, EXTEND, width, 0, 1U) \
	TEST_INTEGER(target##_EXTMUL_LOW_##source##_S, EXTMUL, width, 1, 0U) \
	TEST_INTEGER(target##_EXTMUL_HIGH_##source##_S, EXTMUL, width, 1, 1U) \
	TEST_INTEGER(target##_EXTMUL_LOW_##source##_U, EXTMUL, width, 0, 0U) \
	TEST_INTEGER(target##_EXTMUL_HIGH_##source##_U, EXTMUL, width, 0, 1U)

/* Every integer operation on lanes. */
static const struct test_integer_op test_integers[] = {
	TEST_COMPARISONS(I8X16, 1U)
	TEST_COMPARISONS(I16X8, 2U)
	TEST_COMPARISONS(I32X4, 4U)
	TEST_INTEGER(I64X2_EQ, EQ, 8U, 0, 0U)
	TEST_INTEGER(I64X2_NE, NE, 8U, 0, 0U)
	TEST_INTEGER(I64X2_LT_S, LT, 8U, 1, 0U)
	TEST_INTEGER(I64X2_GT_S, GT, 8U, 1, 0U)
	TEST_INTEGER(I64X2_LE_S, LE, 8U, 1, 0U)
	TEST_INTEGER(I64X2_GE_S, GE, 8U, 1, 0U)
	TEST_LANEWISE(I8X16, 1U)
	TEST_LANEWISE(I16X8, 2U)
	TEST_LANEWISE(I32X4, 4U)
	TEST_LANEWISE(I64X2, 8U)
	TEST_INTEGER(I16X8_MUL, MUL, 2U, 0, 0U)
	TEST_INTEGER(I32X4_MUL, MUL, 4U, 0, 0U)
	TEST_INTEGER(I64X2_MUL, MUL, 8U, 0, 0U)
	TEST_EXTREMES(I8X16, 1U)
	TEST_EXTREMES(I16X8, 2U)
	TEST_EXTREMES(I32X4, 4U)
	TEST_SATURATING(I8X16, 1U)
	TEST_SATURATING(I16X8, 2U)
	TEST_INTEGER(I8X16_POPCNT, ONES, 1U, 0, 0U)
	TEST_INTEGER(I8X16_NARROW_I16X8_S, NARROW, 2U, 1, 0U)
	TEST_INTEGER(I8X16_NARROW_I16X8_U, NARROW, 2U, 0, 0U)
	TEST_INTEGER(I16X8_NARROW_I32X4_S, NARROW, 4U, 1, 0U)
	TEST_INTEGER(I16X8_NARROW_I32X4_U, NARROW, 4U, 0, 0U)
	TEST_WIDENING(I16X8, I8X16, 1U)
	TEST_WIDENING(I32X4, I16X8, 2U)
	TEST_WIDENING(I64X2, I32X4, 4U)
	TEST_INTEGER(I16X8_EXTADD_PAIRWISE_I8X16_S, EXTADD, 1U, 1, 0U)
	TEST_INTEGER(I16X8_EXTADD_PAIRWISE_I8X16_U, EXTADD, 1U, 0, 0U)
	TEST_INTEGER(I32X4_EXTADD_PAIRWISE_I16X8_S, EXTADD, 2U, 1, 0U)
	TEST_INTEGER(I32X4_EXTADD_PAIRWISE_I16X8_U, EXTADD, 2U, 0, 0U)
	TEST_INTEGER(I32X4_DOT_I16X8_S, DOT, 2U, 1, 0U)
	TEST_INTEGER(I16X8_Q15MULR_SAT_S, Q15, 2U, 1, 0U)
};

/* A floating-point operation, or a conversion, and the bytes of the lanes it takes. */
struct test_float_op {
	uint32_t op;
	uint32_t width;
};

#define TEST_FLOAT(name, width)	{ VM_RAW_##name, width },

/* The operations of a shape of floating-point lanes of width bytes. */
#define TEST_FLOAT_SHAPE(shape, width) \
	TEST_FLOAT(shape##_ADD, width) \
	TEST_FLOAT(shape##_SUB, width) \
	TEST_FLOAT(shape##_MUL, width) \
	TEST_FLOAT(shape##_DIV, width) \
	TEST_FLOAT(shape##_MIN, width) \
	TEST_FLOAT(shape##_MAX, width) \
	TEST_FLOAT(shape##_PMIN, width) \
	TEST_FLOAT(shape##_PMAX, width) \
	TEST_FLOAT(shape##_ABS, width) \
	TEST_FLOAT(shape##_NEG, width) \
	TEST_FLOAT(shape##_SQRT, width) \
	TEST_FLOAT(shape##_CEIL, width) \
	TEST_FLOAT(shape##_FLOOR, width) \
	TEST_FLOAT(shape##_TRUNC, width) \
	TEST_FLOAT(shape##_NEAREST, width) \
	TEST_FLOAT(shape##_EQ, width) \
	TEST_FLOAT(shape##_NE, width) \
	TEST_FLOAT(shape##_LT, width) \
	TEST_FLOAT(shape##_GT, width) \
	TEST_FLOAT(shape##_LE, width) \
	TEST_FLOAT(shape##_GE, width)

/* Every floating-point operation and conversion on lanes. */
static const struct test_float_op test_floats[] = {
	TEST_FLOAT_SHAPE(F32X4, 4U)
	TEST_FLOAT_SHAPE(F64X2, 8U)
	TEST_FLOAT(I32X4_TRUNC_SAT_F32X4_S, 4U)
	TEST_FLOAT(I32X4_TRUNC_SAT_F32X4_U, 4U)
	TEST_FLOAT(I32X4_TRUNC_SAT_F64X2_S_ZERO, 8U)
	TEST_FLOAT(I32X4_TRUNC_SAT_F64X2_U_ZERO, 8U)
	TEST_FLOAT(F32X4_CONVERT_I32X4_S, 4U)
	TEST_FLOAT(F32X4_CONVERT_I32X4_U, 4U)
	TEST_FLOAT(F64X2_CONVERT_LOW_I32X4_S, 4U)
	TEST_FLOAT(F64X2_CONVERT_LOW_I32X4_U, 4U)
	TEST_FLOAT(F32X4_DEMOTE_F64X2_ZERO, 8U)
	TEST_FLOAT(F64X2_PROMOTE_LOW_F32X4, 4U)
};

/*
 * The f32 values every pair of which each operation runs: zeros, small numbers,
 * the smallest and the largest, infinities, NaNs, the ends of the fractions and
 * of the integers, and bits that are large integers.
 */
static const uint32_t test_f32_values[] = {
	0x00000000U, 0x80000000U, 0x3f800000U, 0xbf800000U, 0x3f000000U, 0xbf000000U,
	0x3fc00000U, 0xbfc00000U, 0x40200000U, 0xc0200000U, 0x00000001U, 0x80000001U,
	0x7f7fffffU, 0xff7fffffU, 0x7f800000U, 0xff800000U, 0x7fc00000U, 0xffc00000U,
	0x7fc12345U, 0x7fa00001U, 0xff800001U, 0x4affffffU, 0x4b000000U, 0x4b000001U,
	0xcaffffffU, 0xcb000001U, 0x4effffffU, 0x4f000000U, 0xcf000000U, 0xcf000001U,
	0x4f7fffffU, 0x4f800000U, 0xbf7fffffU, 0x01000001U, 0x01000003U, 0x7fffffc0U,
	0xffffff7fU, 0xffffffffU, 0x7fffffffU
};

/* The f64 values, chosen in the same way, and those a demotion rounds at. */
static const uint64_t test_f64_values[] = {
	0x0000000000000000ULL, 0x8000000000000000ULL, 0x3ff0000000000000ULL, 0xbff0000000000000ULL,
	0x3fe0000000000000ULL, 0xbfe0000000000000ULL, 0x3ff8000000000000ULL, 0xbff8000000000000ULL,
	0x4004000000000000ULL, 0xc004000000000000ULL, 0x0000000000000001ULL, 0x8000000000000001ULL,
	0x7fefffffffffffffULL, 0xffefffffffffffffULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL,
	0x7ff8000000000000ULL, 0xfff8000000000000ULL, 0x7ff8000000012345ULL, 0x7ff4000000000001ULL,
	0xfff0000000000001ULL, 0x432fffffffffffffULL, 0x4330000000000000ULL, 0x4330000000000001ULL,
	0xc32fffffffffffffULL, 0xc330000000000001ULL, 0x41dfffffffc00000ULL, 0x41e0000000000000ULL,
	0xc1e0000000000000ULL, 0xc1e0000000100000ULL, 0xc1e0000000200000ULL, 0x41efffffffe00000ULL,
	0x41f0000000000000ULL, 0xbfefffffffffffffULL, 0x3ff0000010000000ULL, 0x3ff0000030000000ULL,
	0x47effffff0000000ULL, 0x3690000000000000ULL, 0x36a0000000000000ULL
};

/* One row of the table of the vector instructions. */
struct test_row_of_table {
	uint32_t code;
	const char *name;
	const char *immediate;
	const char *takes;
	const char *gives;
	uint32_t words;
	const char *operands;
};

#define VM_RAW_VECTOR(code, name, text, immediate, takes, gives, words, operands) \
	{ code, #name, #immediate, takes, gives, words, operands },
static const struct test_row_of_table test_table[] = {
#include "vm/raw-vector-ops.inc"
};
#undef VM_RAW_VECTOR

/* The places: apart, over each operand, over the scalar, and starting at odd numbers. */
static const struct test_place test_places[TEST_PLACES] = {
	{ { 0, 2, 4 }, 6, 8 },
	{ { 0, 2, 4 }, 6, 0 },
	{ { 0, 2, 4 }, 6, 1 },
	{ { 0, 2, 4 }, 6, 2 },
	{ { 0, 2, 4 }, 6, 3 },
	{ { 0, 2, 4 }, 6, 5 },
	{ { 0, 2, 4 }, 6, 6 },
	{ { 3, 5, 7 }, 9, 2 },
	{ { 1, 3, 5 }, 7, 4 },
	{ { 9, 11, 13 }, 8, 0 },
};

/* Three vectors the instructions read: the numbers 0 to 15, one with high bits, one mixed. */
static const uint8_t test_a[16] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f };
static const uint8_t test_b[16] = { 0x80, 0xff, 0x7f, 0x01, 0xfe, 0x10, 0x20, 0xc0, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88 };
static const uint8_t test_c[16] = { 0xf0, 0x0f, 0xaa, 0x55, 0x00, 0xff, 0x33, 0xcc, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0 };

static struct vm_heap *test_heap;
static struct vm_realm *test_realm;
static struct test_instance *test_instance;
static vm_value test_instance_slot;
static vm_value test_functions[TEST_FUNCTIONS];
static unsigned test_checks;
static unsigned test_failures;
static unsigned test_row_failures;
static int test_last_trap;

/* The memory, and the guard after it. */
static struct vm_raw_memory test_memory_object;
static unsigned char test_memory[TEST_BUFFER_BYTES];

/* The unit being assembled. */
static uint32_t test_words[TEST_WORDS];
static uint32_t test_length;

/* The vector operations some case ran. */
static unsigned char test_covered[VM_RAW_OP_COUNT];

static void test_check(int condition, const char *name, const char *what);
static void test_row(const char *row, const char *what);
static int test_trap(struct vm_realm *realm, enum vm_raw_trap reason);
static int test_function(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
static int test_ready(struct vm_realm *realm, const vm_value *function);
static int test_operation(struct vm_realm *realm, struct vm_raw_instance *instance, const struct vm_code *code, const uint32_t *words,
    uint64_t *registers);
static void test_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void test_setup(void);
static void test_reset_memory(void);
static void test_emit(uint32_t word);
static void test_emit_return(uint32_t first);
static void test_model(struct vm_code *model, uint32_t registers, uint32_t numbers, uint64_t shape);
static vm_value test_make(uint32_t index, uint32_t registers, uint32_t numbers, uint64_t shape);
static int test_call(vm_value function, uint64_t shape, const uint64_t *arguments, uint64_t *results);
static uint64_t test_half(const uint8_t *bytes);
static void test_encode(uint32_t op, const struct test_input *input, const struct test_place *place, uint64_t *registers);
static void test_result(const char *name, uint32_t op, const struct test_input *input, const uint8_t *expected,
    const uint8_t *stored, uint32_t stored_at, uint32_t stored_bytes);
static void test_value(const char *name, uint32_t op, const struct test_input *input, uint64_t expected);
static void test_vector_case(const char *name, uint32_t op, const uint8_t *first, const uint8_t *second, const uint8_t *third,
    const uint8_t *expected);
static void test_moves(void);
static void test_loads(void);
static void test_lanes_memory(void);
static void test_constants(void);
static void test_lanes(void);
static void test_bits(void);
static void test_reference(uint32_t op, uint32_t width, uint32_t lane, const uint8_t *memory, const uint8_t *vector, uint8_t *result);
static void test_edges(void);
static void test_table_rows(void);
static void test_refusals(void);
static uint64_t test_random(void);
static __int128 test_lane(const uint8_t *bytes, uint32_t lane, uint32_t width, int is_signed);
static void test_put_lane(uint8_t *bytes, uint32_t lane, uint32_t width, __int128 value);
static __int128 test_clamp(__int128 value, uint32_t width, int is_signed);
static __int128 test_floor_quotient(__int128 value, __int128 divisor);
static int test_is_number(const struct test_integer_op *integer);
static int test_is_shift(const struct test_integer_op *integer);
static void test_integer_model(const struct test_integer_op *integer, const uint8_t *first, const uint8_t *second,
    uint64_t scalar, uint8_t *result, uint64_t *number);
static void test_run_lanes(uint32_t op, const struct test_input *input, uint8_t *result, uint64_t *number);
static void test_integer_one(const struct test_integer_op *integer, const uint8_t *first, const uint8_t *second, uint64_t scalar);
static void test_edge_lane(uint8_t *bytes, uint32_t lane, uint32_t width, uint32_t which);
static void test_random_lanes(uint8_t *bytes, uint32_t width);
static void test_integer_lanes(void);
static void test_integer_examples(void);
static void test_float_model(uint32_t op, const uint8_t *first, const uint8_t *second, uint8_t *result);
static void test_float_one(uint32_t op, const uint8_t *first, const uint8_t *second);
static uint64_t test_special(uint32_t width, uint32_t which);
static void test_random_floats(uint8_t *bytes, uint32_t width);
static void test_float_lanes(void);
static void test_four(uint8_t *bytes, uint32_t first, uint32_t second, uint32_t third, uint32_t fourth);
static void test_float_examples(void);
static void test_refused(const char *name, uint32_t registers, uint32_t numbers);
static void test_calls(void);
static void test_compiled(void);

/* The host of this test's instance. */
static const struct vm_raw_host test_host = { test_trap, test_function, test_ready, test_operation };

/* The class of the instance's body: it traces the functions. */
static const struct vm_native_class test_class = {
	{ "wasm-raw-vector-test-instance", test_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* Makes the heap and the instance, then runs every group of cases. */
int
main(
	void)
{
	uint32_t op;
	int status;

	/* A line at a time, and an end to a unit that never stops. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(TEST_SECONDS);

	/* The units may be compiled, so that the refusal of the compiler is seen. */
	setenv("BROWSER_JIT", "1", 1);
	setenv("BROWSER_JIT_WASM", "1", 1);

	/* The heap, the realm with the builtins the errors need, and the instance. */
	status = vm_heap_create(&test_heap, 0);
	if (status != 0)
		return 2;
	vm_heap_set_stack_base(test_heap, __builtin_frame_address(0));
	status = vm_realm_create(test_heap, &test_realm);
	if (status != 0)
		return 2;
	status = js_install_builtins(test_realm);
	if (status != 0)
		return 2;
	test_setup();

	/* Every group. */
	test_table_rows();
	test_moves();
	test_loads();
	test_lanes_memory();
	test_constants();
	test_lanes();
	test_bits();
	test_integer_lanes();
	test_integer_examples();
	test_float_lanes();
	test_float_examples();
	test_edges();
	test_refusals();
	test_calls();
	test_compiled();

	/* No vector operation was left without a case. */
	for (op = VM_RAW_VECTOR_FIRST; op < VM_RAW_HOST_FIRST; op++)
		test_check(test_covered[op] != 0, vm_raw_ops[op].name, "has a case");
	test_row("covered", "every vector operation has a case");

	/* Everything the realm and the heap hold. */
	vm_realm_destroy(test_realm);
	vm_heap_destroy(test_heap);

	/* The result. */
	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Counts one check and says which failed. */
static void
test_check(
	int condition,
	const char *name,
	const char *what)
{
	/* Each check is counted. */
	test_checks++;
	if (condition)
		return;

	/* A failure is named. */
	test_failures++;
	printf("FAIL %s: %s\n", name, what);
}

/* Says whether the checks since the last row passed. */
static void
test_row(
	const char *row,
	const char *what)
{
	const char *answer;

	/* The answer for the checks since the last one. */
	answer = "ok";
	if (test_failures != test_row_failures)
		answer = "FAILED";
	test_row_failures = test_failures;
	printf("%s: %s: %s\n", row, what, answer);
}

/* The host's trap: notes the reason and throws an error WebAssembly's code never catches. */
static int
test_trap(
	struct vm_realm *realm,
	enum vm_raw_trap reason)
{
	int status;

	/* The reason, then the error. */
	test_last_trap = (int)reason;
	status = vm_throw_type_error(realm, "trap");
	if (status != VM_THROWN)
		return status;
	vm_throw_uncatchable(realm);
	return status;
}

/* No function is filled late. */
static int
test_function(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(instance);
	UNUSED_PARAMETER(index);
	return EINVAL;
}

/* No function is a stub. */
static int
test_ready(
	struct vm_realm *realm,
	const vm_value *function)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(function);
	return EINVAL;
}

/* No unit uses an instruction of the host's. */
static int
test_operation(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	const struct vm_code *code,
	const uint32_t *words,
	uint64_t *registers)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(instance);
	UNUSED_PARAMETER(code);
	UNUSED_PARAMETER(words);
	UNUSED_PARAMETER(registers);
	return EINVAL;
}

/* Traces the functions of an instance's body. */
static void
test_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct test_instance *instance;

	instance = (struct test_instance *)(void *)cell;
	vm_visit_values(visitor, instance->functions, TEST_FUNCTIONS);
}

/* Makes the instance, its globals and its memory, and pins the slots of the functions. */
static void
test_setup(
	void)
{
	struct vm_native *native;
	uint32_t index;
	int status;

	/* The instance's body, kept by a pinned slot. */
	native = vm_native_new(test_heap, &test_class, sizeof(struct test_instance));
	if (native == NULL)
		exit(2);
	test_instance = (struct test_instance *)(void *)native;
	test_instance_slot = vm_value_cell(native);
	status = vm_pin_global(test_heap, &test_instance_slot);
	if (status != 0)
		exit(2);

	/* Global 0 and 2 are two words each; global 1 is of references. */
	test_instance->raw.host = &test_host;
	test_instance->raw.memory = &test_memory_object;
	test_instance->raw.functions = test_instance->functions;
	test_instance->raw.function_count = TEST_FUNCTIONS;
	test_instance->globals[0] = &test_instance->values[0];
	test_instance->globals[1] = NULL;
	test_instance->globals[2] = &test_instance->values[2];
	test_instance->raw.globals = test_instance->globals;
	test_instance->raw.global_count = TEST_GLOBALS;

	/* The memory, and the slots the functions are made in. */
	test_memory_object.bytes = test_memory;
	test_memory_object.size = TEST_MEMORY_BYTES;
	for (index = 0; index < TEST_FUNCTIONS; index++) {
		test_functions[index] = VM_VALUE_NULL;
		status = vm_pin_global(test_heap, &test_functions[index]);
		if (status != 0)
			exit(2);
	}
}

/* The memory as each run begins: a byte a step from 0x78, and a guard after it. */
static void
test_reset_memory(
	void)
{
	uint32_t index;

	/* The bytes of the memory, then those after it. */
	for (index = 0; index < TEST_MEMORY_BYTES; index++)
		test_memory[index] = (unsigned char)(0x78U + index);
	for (; index < TEST_BUFFER_BYTES; index++)
		test_memory[index] = 0xeeU;
}

/* Appends a word. */
static void
test_emit(
	uint32_t word)
{
	if (test_length < TEST_WORDS)
		test_words[test_length] = word;
	test_length++;
}

/* Appends a return of numbers from first. */
static void
test_emit_return(
	uint32_t first)
{
	test_emit(VM_RAW_WORD(VM_RAW_RETURN, first));
	test_emit(0U);
}

/* Fills a model with the assembled unit. */
static void
test_model(
	struct vm_code *model,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape)
{
	memset(model, 0, sizeof(*model));
	model->words = test_words;
	model->word_count = test_length;
	model->register_count = registers;
	model->raw_numbers = numbers;
	model->raw_shape = shape;
	model->raw_type = 1U;
	model->flags = VM_CODE_WASM;
}

/* Makes a function of the assembled unit in the slot of index, which must pass the check. */
static vm_value
test_make(
	uint32_t index,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape)
{
	struct vm_code model;
	uint32_t bad;
	int status;

	/* The stub, then its code. */
	status = vm_raw_function_new(test_realm, &test_instance_slot, 1U, 0U, &test_functions[index]);
	if (status != 0)
		exit(2);
	test_model(&model, registers, numbers, shape);
	status = vm_raw_function_fill(test_heap, test_functions[index], &model, &bad);
	if (status != 0) {
		printf("FAIL unit refused at %u (error %d)\n", (unsigned)bad, status);
		exit(1);
	}

	/* The function, which the slot keeps. */
	return test_functions[index];
}

/* Calls a function of numbers only as one task. */
static int
test_call(
	vm_value function,
	uint64_t shape,
	const uint64_t *arguments,
	uint64_t *results)
{
	struct vm_raw_values given;
	struct vm_raw_values returned;
	int status;

	/* The values, then the call in a task of its own. */
	given.numbers = (uint64_t *)arguments;
	given.references = NULL;
	returned.numbers = results;
	returned.references = NULL;
	(void)vm_heap_task_begin(test_heap);
	status = vm_raw_call(test_realm, function, shape, given, returned);
	vm_heap_task_end(test_heap);
	return status;
}

/* Eight bytes as the number a register holds them in: the first is the low one. */
static uint64_t
test_half(
	const uint8_t *bytes)
{
	uint64_t half;
	uint32_t index;

	/* A byte a step, the first lowest. */
	half = 0;
	for (index = 0; index < 8U; index++)
		half |= (uint64_t)bytes[index] << (8U * index);
	return half;
}

/* Appends one instruction with its operands in the places, and puts what it reads in the registers. */
static void
test_encode(
	uint32_t op,
	const struct test_input *input,
	const struct test_place *place,
	uint64_t *registers)
{
	const char *token;
	uint32_t words[8];
	uint32_t count;
	uint32_t vectors;
	uint32_t immediates;
	uint32_t half;
	uint32_t register_of[2];
	uint32_t a;

	/* The register of the first word: the result, or the vector a global is set from. */
	token = vm_raw_ops[op].operands;
	vectors = 0;
	immediates = 0;
	a = 0;
	if (*token == 'x' || *token == 'd')
		a = place->result;
	if (*token == 'y') {
		a = place->vector[vectors];
		registers[a] = test_half(input->vectors[vectors]);
		registers[a + 1U] = test_half(input->vectors[vectors] + 8);
		vectors++;
	}
	count = 1;
	token++;

	/* Each further word: an immediate, or two register halves, the low one first. */
	while (*token == ' ') {
		token++;
		if (*token == 'I' || *token == 'G') {
			words[count] = input->immediates[immediates];
			immediates++;
			count++;
			token++;
			continue;
		}
		for (half = 0; half < 2U; half++) {
			register_of[half] = 0;
			if (token[half] == 'r') {
				register_of[half] = place->scalar;
				registers[place->scalar] = input->scalar;
			}
			if (token[half] == 'y') {
				register_of[half] = place->vector[vectors];
				registers[register_of[half]] = test_half(input->vectors[vectors]);
				registers[register_of[half] + 1U] = test_half(input->vectors[vectors] + 8);
				vectors++;
			}
		}
		words[count] = VM_RAW_WORD(register_of[0], register_of[1]);
		count++;
		token += 2;
	}

	/* The instruction into the unit. */
	test_emit(VM_RAW_WORD(op, a));
	for (half = 1; half < count; half++)
		test_emit(words[half]);
}

/*
 * Runs one instruction with a vector result (expected, NULL for none) in every
 * place and checks every register and byte of the memory after it: stored is
 * what the instruction writes at stored_at, NULL for none.
 */
static void
test_result(
	const char *name,
	uint32_t op,
	const struct test_input *input,
	const uint8_t *expected,
	const uint8_t *stored,
	uint32_t stored_at,
	uint32_t stored_bytes)
{
	const struct test_place *place;
	unsigned char memory[TEST_BUFFER_BYTES];
	uint64_t registers[TEST_REGISTERS];
	uint64_t wanted[TEST_REGISTERS];
	uint64_t results[TEST_REGISTERS];
	vm_value function;
	uint32_t index;
	uint32_t at;
	int same;
	int status;

	/* Every place in turn. */
	test_covered[op] = 1;
	for (at = 0; at < TEST_PLACES; at++) {
		place = &test_places[at];
		for (index = 0; index < TEST_REGISTERS; index++)
			registers[index] = 0x1111111111111111ULL * (index + 1U) + index;
		test_length = 0;
		test_encode(op, input, place, registers);
		test_emit_return(0);
		test_reset_memory();
		memcpy(memory, test_memory, sizeof(memory));
		function = test_make(0, TEST_REGISTERS, TEST_REGISTERS, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0));
		status = test_call(function, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0), registers, results);
		test_check(status == 0, name, "runs");

		/* What the registers must be: as before, but the result. */
		memcpy(wanted, registers, sizeof(wanted));
		if (expected != NULL) {
			wanted[place->result] = test_half(expected);
			wanted[place->result + 1U] = test_half(expected + 8);
		}
		same = memcmp(wanted, results, sizeof(wanted));
		test_check(same == 0, name, "the registers are the expected ones");

		/* What the memory must be: as before, but what was stored. */
		if (stored != NULL)
			memcpy(memory + stored_at, stored, stored_bytes);
		same = memcmp(memory, test_memory, sizeof(memory));
		test_check(same == 0, name, "the memory is the expected one");
	}
}

/* Runs one instruction with a number result in every place and checks every register after it. */
static void
test_value(
	const char *name,
	uint32_t op,
	const struct test_input *input,
	uint64_t expected)
{
	const struct test_place *place;
	uint64_t registers[TEST_REGISTERS];
	uint64_t wanted[TEST_REGISTERS];
	uint64_t results[TEST_REGISTERS];
	vm_value function;
	uint32_t index;
	uint32_t at;
	int same;
	int status;

	/* Every place in turn. */
	test_covered[op] = 1;
	for (at = 0; at < TEST_PLACES; at++) {
		place = &test_places[at];
		for (index = 0; index < TEST_REGISTERS; index++)
			registers[index] = 0x1111111111111111ULL * (index + 1U) + index;
		test_length = 0;
		test_encode(op, input, place, registers);
		test_emit_return(0);
		function = test_make(0, TEST_REGISTERS, TEST_REGISTERS, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0));
		status = test_call(function, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0), registers, results);
		test_check(status == 0, name, "runs");

		/* What the registers must be: as before, but the result. */
		memcpy(wanted, registers, sizeof(wanted));
		wanted[place->result] = expected;
		same = memcmp(wanted, results, sizeof(wanted));
		test_check(same == 0, name, "the registers are the expected ones");
	}
}

/* An instruction of vectors only (up to three) with a vector result. */
static void
test_vector_case(
	const char *name,
	uint32_t op,
	const uint8_t *first,
	const uint8_t *second,
	const uint8_t *third,
	const uint8_t *expected)
{
	struct test_input input;

	memset(&input, 0, sizeof(input));
	input.vectors[0] = first;
	input.vectors[1] = second;
	input.vectors[2] = third;
	test_result(name, op, &input, expected, NULL, 0U, 0U);
}

/* The moves, the select and the globals. */
static void
test_moves(
	void)
{
	struct test_input input;
	int same;

	/* A copy. */
	test_vector_case("move", VM_RAW_V128_MOVE, test_b, NULL, NULL, test_b);

	/* The first vector for any i32 but zero; only the low 32 bits of the register count. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_b;
	input.vectors[1] = test_c;
	input.scalar = 1U;
	test_result("select first", VM_RAW_V128_SELECT, &input, test_b, NULL, 0U, 0U);
	input.scalar = 0U;
	test_result("select second", VM_RAW_V128_SELECT, &input, test_c, NULL, 0U, 0U);
	input.scalar = 0x100000000ULL;
	test_result("select high bits", VM_RAW_V128_SELECT, &input, test_c, NULL, 0U, 0U);

	/* A global of two words is read, and written. */
	memset(&input, 0, sizeof(input));
	input.immediates[0] = 2U;
	test_instance->values[2] = 0x0706050403020100ULL;
	test_instance->values[3] = 0x0f0e0d0c0b0a0908ULL;
	test_result("global get", VM_RAW_V128_GLOBAL_GET, &input, test_a, NULL, 0U, 0U);
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_c;
	input.immediates[0] = 0U;
	test_instance->values[0] = 0U;
	test_instance->values[1] = 0U;
	test_result("global set", VM_RAW_V128_GLOBAL_SET, &input, NULL, NULL, 0U, 0U);
	same = test_instance->values[0] == 0xcc33ff0055aa0ff0ULL && test_instance->values[1] == 0xf0debc9a78563412ULL;
	test_check(same, "global set", "the two words are the vector");

	test_row("moves", "copy, select and the globals of vectors");
}

/* The loads: the address's low 32 bits and the offset, then what each makes of the bytes. */
static void
test_loads(
	void)
{
	static const uint8_t whole[16] = { 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x8b, 0x8c, 0x8d, 0x8e, 0x8f };
	static const uint8_t s8[16] = { 0x7c, 0, 0x7d, 0, 0x7e, 0, 0x7f, 0, 0x80, 0xff, 0x81, 0xff, 0x82, 0xff, 0x83, 0xff };
	static const uint8_t u8[16] = { 0x7c, 0, 0x7d, 0, 0x7e, 0, 0x7f, 0, 0x80, 0, 0x81, 0, 0x82, 0, 0x83, 0 };
	static const uint8_t s16[16] = { 0x7c, 0x7d, 0, 0, 0x7e, 0x7f, 0, 0, 0x80, 0x81, 0xff, 0xff, 0x82, 0x83, 0xff, 0xff };
	static const uint8_t u16[16] = { 0x7c, 0x7d, 0, 0, 0x7e, 0x7f, 0, 0, 0x80, 0x81, 0, 0, 0x82, 0x83, 0, 0 };
	static const uint8_t s32[16] = { 0x7c, 0x7d, 0x7e, 0x7f, 0, 0, 0, 0, 0x80, 0x81, 0x82, 0x83, 0xff, 0xff, 0xff, 0xff };
	static const uint8_t u32[16] = { 0x7c, 0x7d, 0x7e, 0x7f, 0, 0, 0, 0, 0x80, 0x81, 0x82, 0x83, 0, 0, 0, 0 };
	static const uint8_t splat8[16] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80 };
	static const uint8_t splat16[16] = { 0x80, 0x81, 0x80, 0x81, 0x80, 0x81, 0x80, 0x81, 0x80, 0x81, 0x80, 0x81, 0x80, 0x81, 0x80, 0x81 };
	static const uint8_t splat32[16] = { 0x80, 0x81, 0x82, 0x83, 0x80, 0x81, 0x82, 0x83, 0x80, 0x81, 0x82, 0x83, 0x80, 0x81, 0x82, 0x83 };
	static const uint8_t splat64[16] = { 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87 };
	static const uint8_t zero32[16] = { 0x80, 0x81, 0x82, 0x83 };
	static const uint8_t zero64[16] = { 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87 };
	struct test_input input;

	/* Address 6 and offset 2 are 8; the high half of the address's register counts for nothing. */
	memset(&input, 0, sizeof(input));
	input.scalar = 0xffffffff00000006ULL;
	input.immediates[0] = 2U;
	test_result("load", VM_RAW_V128_LOAD, &input, whole, NULL, 0U, 0U);
	test_result("load8 splat", VM_RAW_V128_LOAD8_SPLAT, &input, splat8, NULL, 0U, 0U);
	test_result("load16 splat", VM_RAW_V128_LOAD16_SPLAT, &input, splat16, NULL, 0U, 0U);
	test_result("load32 splat", VM_RAW_V128_LOAD32_SPLAT, &input, splat32, NULL, 0U, 0U);
	test_result("load64 splat", VM_RAW_V128_LOAD64_SPLAT, &input, splat64, NULL, 0U, 0U);
	test_result("load32 zero", VM_RAW_V128_LOAD32_ZERO, &input, zero32, NULL, 0U, 0U);
	test_result("load64 zero", VM_RAW_V128_LOAD64_ZERO, &input, zero64, NULL, 0U, 0U);

	/* Address 2 and offset 2 are 4, where the bytes change their sign bit. */
	input.scalar = 0xffffffff00000002ULL;
	test_result("load8x8_s", VM_RAW_V128_LOAD8X8_S, &input, s8, NULL, 0U, 0U);
	test_result("load8x8_u", VM_RAW_V128_LOAD8X8_U, &input, u8, NULL, 0U, 0U);
	test_result("load16x4_s", VM_RAW_V128_LOAD16X4_S, &input, s16, NULL, 0U, 0U);
	test_result("load16x4_u", VM_RAW_V128_LOAD16X4_U, &input, u16, NULL, 0U, 0U);
	test_result("load32x2_s", VM_RAW_V128_LOAD32X2_S, &input, s32, NULL, 0U, 0U);
	test_result("load32x2_u", VM_RAW_V128_LOAD32X2_U, &input, u32, NULL, 0U, 0U);

	test_row("loads", "whole, widened, splatted and with zeros");
}

/* The loads of one lane, and the stores. */
static void
test_lanes_memory(
	void)
{
	static const uint8_t lane8[16] = { 0, 1, 2, 0x80, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t lane16[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0x80, 0x81, 12, 13, 14, 15 };
	static const uint8_t lane32[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 0x80, 0x81, 0x82, 0x83, 12, 13, 14, 15 };
	static const uint8_t lane64[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87 };
	static const uint8_t last8[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0x80 };
	static const uint8_t last16[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 0x80, 0x81 };
	static const uint8_t last32[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x80, 0x81, 0x82, 0x83 };
	struct test_input input;

	/* A lane of the vector a takes the bytes at 8; a lane number of 255 is the last lane. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_a;
	input.scalar = 6U;
	input.immediates[0] = 2U;
	input.immediates[1] = 3U;
	test_result("load8 lane", VM_RAW_V128_LOAD8_LANE, &input, lane8, NULL, 0U, 0U);
	input.immediates[1] = 5U;
	test_result("load16 lane", VM_RAW_V128_LOAD16_LANE, &input, lane16, NULL, 0U, 0U);
	input.immediates[1] = 2U;
	test_result("load32 lane", VM_RAW_V128_LOAD32_LANE, &input, lane32, NULL, 0U, 0U);
	input.immediates[1] = 1U;
	test_result("load64 lane", VM_RAW_V128_LOAD64_LANE, &input, lane64, NULL, 0U, 0U);
	input.immediates[1] = 255U;
	test_result("load8 lane 255", VM_RAW_V128_LOAD8_LANE, &input, last8, NULL, 0U, 0U);
	test_result("load16 lane 255", VM_RAW_V128_LOAD16_LANE, &input, last16, NULL, 0U, 0U);
	test_result("load32 lane 255", VM_RAW_V128_LOAD32_LANE, &input, last32, NULL, 0U, 0U);
	test_result("load64 lane 255", VM_RAW_V128_LOAD64_LANE, &input, lane64, NULL, 0U, 0U);

	/* The stores, of the vector b at 8. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_b;
	input.scalar = 6U;
	input.immediates[0] = 2U;
	test_result("store", VM_RAW_V128_STORE, &input, NULL, test_b, 8U, 16U);
	input.immediates[1] = 9U;
	test_result("store8 lane", VM_RAW_V128_STORE8_LANE, &input, NULL, test_b + 9, 8U, 1U);
	input.immediates[1] = 3U;
	test_result("store16 lane", VM_RAW_V128_STORE16_LANE, &input, NULL, test_b + 6, 8U, 2U);
	input.immediates[1] = 1U;
	test_result("store32 lane", VM_RAW_V128_STORE32_LANE, &input, NULL, test_b + 4, 8U, 4U);
	test_result("store64 lane", VM_RAW_V128_STORE64_LANE, &input, NULL, test_b + 8, 8U, 8U);
	input.immediates[1] = 255U;
	test_result("store8 lane 255", VM_RAW_V128_STORE8_LANE, &input, NULL, test_b + 15, 8U, 1U);
	test_result("store16 lane 255", VM_RAW_V128_STORE16_LANE, &input, NULL, test_b + 14, 8U, 2U);
	test_result("store32 lane 255", VM_RAW_V128_STORE32_LANE, &input, NULL, test_b + 12, 8U, 4U);
	test_result("store64 lane 255", VM_RAW_V128_STORE64_LANE, &input, NULL, test_b + 8, 8U, 8U);

	test_row("lane memory", "loads and stores of one lane, and the store");
}

/* The constant, the shuffle, the swizzle and the splats. */
static void
test_constants(
	void)
{
	static const uint8_t shuffled[16] = { 0x00, 0x80, 0x0f, 0x88, 0x01, 0xff, 0x03, 0x88, 0x08, 0x81, 0x07, 0xc0, 0x0e, 0x87, 0x02, 0x7f };
	static const uint8_t picks[16] = { 0, 1, 2, 3, 15, 14, 16, 17, 255, 128, 7, 8, 9, 10, 11, 12 };
	static const uint8_t swizzled[16] = { 0x80, 0xff, 0x7f, 0x01, 0x88, 0x87, 0, 0, 0, 0, 0xc0, 0x81, 0x82, 0x83, 0x84, 0x85 };
	static const uint8_t byte_splat[16] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10 };
	static const uint8_t short_splat[16] = { 0x10, 0x32, 0x10, 0x32, 0x10, 0x32, 0x10, 0x32, 0x10, 0x32, 0x10, 0x32, 0x10, 0x32, 0x10, 0x32 };
	static const uint8_t word_splat[16] = { 0x10, 0x32, 0x54, 0x76, 0x10, 0x32, 0x54, 0x76, 0x10, 0x32, 0x54, 0x76, 0x10, 0x32, 0x54, 0x76 };
	static const uint8_t long_splat[16] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe };
	struct test_input input;

	/* Four words, the low one first. */
	memset(&input, 0, sizeof(input));
	input.immediates[0] = 0x03020100U;
	input.immediates[1] = 0x07060504U;
	input.immediates[2] = 0x0b0a0908U;
	input.immediates[3] = 0x0f0e0d0cU;
	test_result("const", VM_RAW_V128_CONST, &input, test_a, NULL, 0U, 0U);

	/* The numbers 0, 16, 15, 31, 1, 17, 35, 255, 8, 24, 7, 23, 14, 30, 2, 18, four to a word; 35 is 3 and 255 is 31. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_a;
	input.vectors[1] = test_b;
	input.immediates[0] = 0x1f0f1000U;
	input.immediates[1] = 0xff231101U;
	input.immediates[2] = 0x17071808U;
	input.immediates[3] = 0x12021e0eU;
	test_result("shuffle", VM_RAW_I8X16_SHUFFLE, &input, shuffled, NULL, 0U, 0U);

	/* A number of 16 or more gives 0. */
	test_vector_case("swizzle", VM_RAW_I8X16_SWIZZLE, test_b, picks, NULL, swizzled);

	/* The low bits of the scalar in every lane. */
	memset(&input, 0, sizeof(input));
	input.scalar = 0xfedcba9876543210ULL;
	test_result("i8 splat", VM_RAW_I8X16_SPLAT, &input, byte_splat, NULL, 0U, 0U);
	test_result("i16 splat", VM_RAW_I16X8_SPLAT, &input, short_splat, NULL, 0U, 0U);
	test_result("i32 splat", VM_RAW_I32X4_SPLAT, &input, word_splat, NULL, 0U, 0U);
	test_result("i64 splat", VM_RAW_I64X2_SPLAT, &input, long_splat, NULL, 0U, 0U);
	test_result("f32 splat", VM_RAW_F32X4_SPLAT, &input, word_splat, NULL, 0U, 0U);
	test_result("f64 splat", VM_RAW_F64X2_SPLAT, &input, long_splat, NULL, 0U, 0U);

	test_row("constants", "the constant, the shuffle, the swizzle and the splats");
}

/* The lanes taken out and put in. */
static void
test_lanes(
	void)
{
	static const uint8_t put8[16] = { 0, 1, 0x10, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t last8[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0x10 };
	static const uint8_t put16[16] = { 0, 1, 0x10, 0x32, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t put32[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x10, 0x32, 0x54, 0x76 };
	static const uint8_t put64[16] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t float32[16] = { 0, 1, 2, 3, 0x10, 0x32, 0x54, 0x76, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const uint8_t float64[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe };
	struct test_input input;

	/* Out of the vector a: the lane's number is its value. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_a;
	input.immediates[0] = 9U;
	test_value("i8 extract 9", VM_RAW_I8X16_EXTRACT_LANE_U, &input, 9U);
	input.immediates[0] = 7U;
	test_value("i16 extract 7", VM_RAW_I16X8_EXTRACT_LANE_S, &input, 0x0f0eU);

	/* Out of the vector b, with and without the sign; a number of 255 is the last lane. */
	input.vectors[0] = test_b;
	input.immediates[0] = 1U;
	test_value("i8 extract signed", VM_RAW_I8X16_EXTRACT_LANE_S, &input, 0xffffffffULL);
	test_value("i8 extract unsigned", VM_RAW_I8X16_EXTRACT_LANE_U, &input, 0xffU);
	input.immediates[0] = 255U;
	test_value("i8 extract signed 255", VM_RAW_I8X16_EXTRACT_LANE_S, &input, 0xffffff88ULL);
	test_value("i8 extract unsigned 255", VM_RAW_I8X16_EXTRACT_LANE_U, &input, 0x88U);
	test_value("i16 extract signed 255", VM_RAW_I16X8_EXTRACT_LANE_S, &input, 0xffff8887ULL);
	test_value("i16 extract unsigned 255", VM_RAW_I16X8_EXTRACT_LANE_U, &input, 0x8887U);
	input.immediates[0] = 0U;
	test_value("i16 extract signed", VM_RAW_I16X8_EXTRACT_LANE_S, &input, 0xffffff80ULL);
	test_value("i16 extract unsigned", VM_RAW_I16X8_EXTRACT_LANE_U, &input, 0xff80U);
	test_value("i64 extract", VM_RAW_I64X2_EXTRACT_LANE, &input, 0xc02010fe017fff80ULL);
	input.immediates[0] = 1U;
	test_value("i32 extract", VM_RAW_I32X4_EXTRACT_LANE, &input, 0xc02010feULL);
	test_value("f64 extract", VM_RAW_F64X2_EXTRACT_LANE, &input, 0x8887868584838281ULL);
	input.immediates[0] = 2U;
	test_value("f32 extract", VM_RAW_F32X4_EXTRACT_LANE, &input, 0x84838281ULL);
	input.immediates[0] = 255U;
	test_value("i32 extract 255", VM_RAW_I32X4_EXTRACT_LANE, &input, 0x88878685ULL);
	test_value("i64 extract 255", VM_RAW_I64X2_EXTRACT_LANE, &input, 0x8887868584838281ULL);

	/* Into the vector a. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_a;
	input.scalar = 0xfedcba9876543210ULL;
	input.immediates[0] = 2U;
	test_result("i8 replace", VM_RAW_I8X16_REPLACE_LANE, &input, put8, NULL, 0U, 0U);
	input.immediates[0] = 255U;
	test_result("i8 replace 255", VM_RAW_I8X16_REPLACE_LANE, &input, last8, NULL, 0U, 0U);
	input.immediates[0] = 1U;
	test_result("i16 replace", VM_RAW_I16X8_REPLACE_LANE, &input, put16, NULL, 0U, 0U);
	test_result("f32 replace", VM_RAW_F32X4_REPLACE_LANE, &input, float32, NULL, 0U, 0U);
	test_result("f64 replace", VM_RAW_F64X2_REPLACE_LANE, &input, float64, NULL, 0U, 0U);
	input.immediates[0] = 3U;
	test_result("i32 replace", VM_RAW_I32X4_REPLACE_LANE, &input, put32, NULL, 0U, 0U);
	input.immediates[0] = 0U;
	test_result("i64 replace", VM_RAW_I64X2_REPLACE_LANE, &input, put64, NULL, 0U, 0U);

	test_row("lanes", "extract and replace of every width");
}

/* The operations on the bits, worked out here a byte at a time. */
static void
test_bits(
	void)
{
	static const uint8_t zero[16];
	static const uint8_t last[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80 };
	static const uint8_t first[16] = { 1 };
	uint8_t expected[16];
	struct test_input input;
	uint32_t index;

	/* Each bit of the vector turned. */
	for (index = 0; index < 16U; index++)
		expected[index] = (uint8_t)(0xffU - test_b[index]);
	test_vector_case("not", VM_RAW_V128_NOT, test_b, NULL, NULL, expected);

	/* Two vectors. */
	for (index = 0; index < 16U; index++)
		expected[index] = test_b[index] & test_c[index];
	test_vector_case("and", VM_RAW_V128_AND, test_b, test_c, NULL, expected);
	for (index = 0; index < 16U; index++)
		expected[index] = (uint8_t)(test_b[index] & (0xffU - test_c[index]));
	test_vector_case("andnot", VM_RAW_V128_ANDNOT, test_b, test_c, NULL, expected);
	for (index = 0; index < 16U; index++)
		expected[index] = test_b[index] | test_c[index];
	test_vector_case("or", VM_RAW_V128_OR, test_b, test_c, NULL, expected);
	for (index = 0; index < 16U; index++)
		expected[index] = test_b[index] ^ test_c[index];
	test_vector_case("xor", VM_RAW_V128_XOR, test_b, test_c, NULL, expected);

	/* The first where the third has a one, else the second. */
	for (index = 0; index < 16U; index++)
		expected[index] = (uint8_t)((test_b[index] & test_c[index]) | (test_a[index] & (0xffU - test_c[index])));
	test_vector_case("bitselect", VM_RAW_V128_BITSELECT, test_b, test_a, test_c, expected);

	/* One bit anywhere is true. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = zero;
	test_value("any_true none", VM_RAW_V128_ANY_TRUE, &input, 0U);
	input.vectors[0] = last;
	test_value("any_true last", VM_RAW_V128_ANY_TRUE, &input, 1U);
	input.vectors[0] = first;
	test_value("any_true first", VM_RAW_V128_ANY_TRUE, &input, 1U);

	test_row("bits", "not, and, andnot, or, xor, bitselect and any_true");
}

/* The next of a fixed series of random numbers (xorshift), the same in every run. */
static uint64_t
test_random(
	void)
{
	static uint64_t state = 0x9e3779b97f4a7c15ULL;

	/* Three shifts. */
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return state;
}

/* The number in a lane of width bytes, the first byte the lowest, with its sign or without. */
static __int128
test_lane(
	const uint8_t *bytes,
	uint32_t lane,
	uint32_t width,
	int is_signed)
{
	__int128 value;
	uint32_t index;

	/* A byte a step, from the highest. */
	value = 0;
	for (index = width; index > 0U; index--)
		value = value * 256 + bytes[lane * width + index - 1U];

	/* A set top bit of a signed lane counts below zero. */
	if (is_signed && bytes[lane * width + width - 1U] >= 0x80U)
		value -= (__int128)1 << (8U * width);
	return value;
}

/* Writes the low width bytes of a number into a lane. */
static void
test_put_lane(
	uint8_t *bytes,
	uint32_t lane,
	uint32_t width,
	__int128 value)
{
	unsigned __int128 rest;
	uint32_t index;

	/* A byte a step, the lowest first. */
	rest = (unsigned __int128)value;
	for (index = 0; index < width; index++) {
		bytes[lane * width + index] = (uint8_t)(rest % 256U);
		rest /= 256U;
	}
}

/* The number held within the range of a lane of width bytes. */
static __int128
test_clamp(
	__int128 value,
	uint32_t width,
	int is_signed)
{
	__int128 low;
	__int128 high;

	/* The ends of the range. */
	low = 0;
	high = ((__int128)1 << (8U * width)) - 1;
	if (is_signed) {
		low = -((__int128)1 << (8U * width - 1U));
		high = ((__int128)1 << (8U * width - 1U)) - 1;
	}
	if (value < low)
		return low;
	if (value > high)
		return high;
	return value;
}

/* The quotient rounded down, for a divisor above zero. */
static __int128
test_floor_quotient(
	__int128 value,
	__int128 divisor)
{
	__int128 quotient;

	/* C rounds toward zero, which is up for a negative value with a remainder. */
	quotient = value / divisor;
	if (value % divisor < 0)
		quotient--;
	return quotient;
}

/* Whether the operation's result is a number rather than a vector. */
static int
test_is_number(
	const struct test_integer_op *integer)
{
	if (integer->kind == TEST_ALL_TRUE || integer->kind == TEST_BITMASK)
		return 1;
	return 0;
}

/* Whether the operation takes a number of places to shift by. */
static int
test_is_shift(
	const struct test_integer_op *integer)
{
	if (integer->kind == TEST_SHL || integer->kind == TEST_SHR)
		return 1;
	return 0;
}

/* What an integer operation gives: a vector in result, or a number in *number. */
static void
test_integer_model(
	const struct test_integer_op *integer,
	const uint8_t *first,
	const uint8_t *second,
	uint64_t scalar,
	uint8_t *result,
	uint64_t *number)
{
	__int128 a;
	__int128 b;
	__int128 value;
	uint32_t width;
	uint32_t lanes;
	uint32_t places;
	uint32_t index;
	uint32_t from;
	uint32_t bit;
	int is_signed;

	/* The lanes of the operands. */
	width = integer->width;
	is_signed = integer->is_signed;
	lanes = 16U / width;
	places = (uint32_t)(scalar % (8U * width));
	*number = 0U;
	if (integer->kind == TEST_ALL_TRUE)
		*number = 1U;
	memset(result, 0, 16U);

	/* The narrowing operations take the signed lanes of both, the first's below the second's. */
	if (integer->kind == TEST_NARROW) {
		for (index = 0; index < 2U * lanes; index++) {
			if (index < lanes)
				a = test_lane(first, index, width, 1);
			else
				a = test_lane(second, index - lanes, width, 1);
			test_put_lane(result, index, width / 2U, test_clamp(a, width / 2U, is_signed));
		}
		return;
	}

	/* The widening operations take the low or the high half of the lanes, or pairs of them. */
	if (integer->kind == TEST_EXTEND || integer->kind == TEST_EXTMUL) {
		from = integer->high * (lanes / 2U);
		for (index = 0; index < lanes / 2U; index++) {
			value = test_lane(first, from + index, width, is_signed);
			if (integer->kind == TEST_EXTMUL)
				value *= test_lane(second, from + index, width, is_signed);
			test_put_lane(result, index, 2U * width, value);
		}
		return;
	}
	if (integer->kind == TEST_EXTADD || integer->kind == TEST_DOT) {
		for (index = 0; index < lanes / 2U; index++) {
			value = test_lane(first, 2U * index, width, is_signed) + test_lane(first, 2U * index + 1U, width, is_signed);
			if (integer->kind == TEST_DOT)
				value = test_lane(first, 2U * index, width, 1) * test_lane(second, 2U * index, width, 1) +
				    test_lane(first, 2U * index + 1U, width, 1) * test_lane(second, 2U * index + 1U, width, 1);
			test_put_lane(result, index, 2U * width, value);
		}
		return;
	}

	/* The rest works lane by lane. */
	for (index = 0; index < lanes; index++) {
		a = test_lane(first, index, width, is_signed);
		b = test_lane(second, index, width, is_signed);
		value = 0;
		switch (integer->kind) {
		case TEST_EQ:
			value = -(__int128)(a == b);
			break;
		case TEST_NE:
			value = -(__int128)(a != b);
			break;
		case TEST_LT:
			value = -(__int128)(a < b);
			break;
		case TEST_GT:
			value = -(__int128)(a > b);
			break;
		case TEST_LE:
			value = -(__int128)(a <= b);
			break;
		case TEST_GE:
			value = -(__int128)(a >= b);
			break;
		case TEST_ADD:
			value = a + b;
			break;
		case TEST_SUB:
			value = a - b;
			break;
		case TEST_MUL:
			value = (__int128)((unsigned __int128)a * (unsigned __int128)b);
			break;
		case TEST_ADD_SATURATED:
			value = test_clamp(a + b, width, is_signed);
			break;
		case TEST_SUB_SATURATED:
			value = test_clamp(a - b, width, is_signed);
			break;
		case TEST_MIN:
			value = a;
			if (b < a)
				value = b;
			break;
		case TEST_MAX:
			value = a;
			if (b > a)
				value = b;
			break;
		case TEST_AVERAGE:
			value = (a + b + 1) / 2;
			break;
		case TEST_ABS:
			value = a;
			if (a < 0)
				value = -a;
			break;
		case TEST_NEG:
			value = -a;
			break;
		case TEST_ONES:
			for (bit = 0; bit < 8U; bit++)
				value += (a >> bit) % 2;
			break;
		case TEST_SHL:
			value = (__int128)((unsigned __int128)a << places);
			break;
		case TEST_SHR:
			value = test_floor_quotient(a, (__int128)1 << places);
			break;
		case TEST_ALL_TRUE:
			if (a == 0)
				*number = 0U;
			break;
		case TEST_BITMASK:
			if (test_lane(first, index, width, 1) < 0)
				*number |= (uint64_t)1 << index;
			break;
		case TEST_Q15:
			value = test_clamp(test_floor_quotient(test_lane(first, index, 2U, 1) * test_lane(second, index, 2U, 1) + 16384, 32768), 2U, 1);
			break;
		default:
			break;
		}
		if (!test_is_number(integer))
			test_put_lane(result, index, width, value);
	}
}

/* Runs one instruction of the loop, its operands in the places of the first test place but the result at 8. */
static void
test_run_lanes(
	uint32_t op,
	const struct test_input *input,
	uint8_t *result,
	uint64_t *number)
{
	static const struct test_place place = { { 0, 2, 4 }, 6, 8 };
	uint64_t registers[TEST_REGISTERS];
	uint32_t index;
	uint32_t next;
	int trapped;

	/* The instruction, then its operands in the registers it names. */
	memset(registers, 0, sizeof(registers));
	test_length = 0;
	test_encode(op, input, &place, registers);
	next = vm_raw_vector_run(test_words, 0U, registers, test_instance->raw.globals, test_memory, 0U, 1, &trapped);
	if (next != test_length || trapped != 0)
		test_check(0, vm_raw_ops[op].name, "runs as one instruction");

	/* The result's bytes, and the number a scalar result is. */
	for (index = 0; index < 8U; index++) {
		result[index] = (uint8_t)(registers[8] >> (8U * index));
		result[8U + index] = (uint8_t)(registers[9] >> (8U * index));
	}
	*number = registers[8];
}

/* One instruction on one pair of operands against the model. */
static void
test_integer_one(
	const struct test_integer_op *integer,
	const uint8_t *first,
	const uint8_t *second,
	uint64_t scalar)
{
	struct test_input input;
	uint8_t result[16];
	uint8_t expected[16];
	uint64_t number;
	uint64_t wanted;
	int same;

	/* What the loop gives, and what the model says. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = first;
	input.vectors[1] = second;
	input.scalar = scalar;
	test_run_lanes(integer->op, &input, result, &number);
	test_integer_model(integer, first, second, scalar, expected, &wanted);
	if (test_is_number(integer)) {
		test_check(number == wanted, vm_raw_ops[integer->op].name, "gives the model's number");
		return;
	}
	same = memcmp(result, expected, 16U);
	test_check(same == 0, vm_raw_ops[integer->op].name, "gives the model's vector");
}

/* Puts one of the values at the ends of a lane: 0, 1, -1, the signed ends and one above the lowest, 0x55.. and 0xaa.. */
static void
test_edge_lane(
	uint8_t *bytes,
	uint32_t lane,
	uint32_t width,
	uint32_t which)
{
	__int128 value;
	__int128 high;
	uint32_t index;

	/* The value by its number; the last two are of a repeated byte. */
	high = (__int128)1 << (8U * width - 1U);
	value = 0;
	if (which == 1U)
		value = 1;
	if (which == 2U)
		value = -1;
	if (which == 3U)
		value = high - 1;
	if (which == 4U)
		value = -high;
	if (which == 5U)
		value = -high + 1;
	for (index = 0; which >= 6U && index < width; index++)
		value = value * 256 + (which == 6U ? 0x55 : 0xaa);
	test_put_lane(bytes, lane, width, value);
}

/* Sixteen bytes of random lanes, half of them of small numbers of either sign. */
static void
test_random_lanes(
	uint8_t *bytes,
	uint32_t width)
{
	uint64_t bits;
	int64_t small;
	uint32_t lane;
	uint32_t down;

	/* A lane at a time. */
	for (lane = 0; lane < 16U / width; lane++) {
		bits = test_random();
		if ((test_random() & 1U) != 0U) {
			down = (uint32_t)(test_random() % (8U * width)) + 64U - 8U * width;
			small = (int64_t)bits >> down;
			bits = (uint64_t)small;
		}
		test_put_lane(bytes, lane, width, (__int128)bits);
	}
}

/* Every integer operation on lanes: the ends of the lanes, random values, and every place in the frame. */
static void
test_integer_lanes(
	void)
{
	static const uint64_t counts[] = { 0U, 1U, 7U, 8U, 9U, 15U, 16U, 17U, 31U, 32U, 33U, 63U, 64U, 65U, 0xffffffffULL, 0x100000001ULL };
	const struct test_integer_op *integer;
	struct test_input input;
	uint8_t first[16];
	uint8_t second[16];
	uint8_t expected[16];
	uint64_t number;
	uint32_t index;
	uint32_t pattern;
	uint32_t a;
	uint32_t b;
	uint32_t lane;
	uint32_t lanes;
	uint32_t width;
	uint32_t at;
	uint32_t last;

	/* Each operation. */
	for (index = 0; index < sizeof(test_integers) / sizeof(test_integers[0]); index++) {
		integer = &test_integers[index];
		width = integer->width;
		lanes = 16U / width;

		/* Every pair of the values at the ends: all lanes the pair, turned about, and each lane another. */
		for (a = 0; a < TEST_EDGES; a++) {
			for (b = 0; b < TEST_EDGES; b++) {
				for (pattern = 0; pattern < 3U; pattern++) {
					for (lane = 0; lane < lanes; lane++) {
						if (pattern == 0U) {
							test_edge_lane(first, lane, width, a);
							test_edge_lane(second, lane, width, b);
						} else if (pattern == 1U) {
							test_edge_lane(first, lane, width, lane % 2U == 0U ? a : b);
							test_edge_lane(second, lane, width, lane % 2U == 0U ? b : a);
						} else {
							test_edge_lane(first, lane, width, (a + lane) % TEST_EDGES);
							test_edge_lane(second, lane, width, (b + 3U * lane) % TEST_EDGES);
						}
					}
					last = 1U;
					if (test_is_shift(integer))
						last = (uint32_t)(sizeof(counts) / sizeof(counts[0]));
					for (at = 0; at < last; at++)
						test_integer_one(integer, first, second, counts[at]);
				}
			}
		}

		/* Random lanes. */
		for (at = 0; at < TEST_RANDOM_INTEGERS; at++) {
			test_random_lanes(first, width);
			test_random_lanes(second, width);
			test_integer_one(integer, first, second, test_random());
		}

		/* Through a unit's check and a call, with the result over each operand. */
		test_random_lanes(first, width);
		test_random_lanes(second, width);
		memset(&input, 0, sizeof(input));
		input.vectors[0] = first;
		input.vectors[1] = second;
		input.scalar = 3U;
		test_integer_model(integer, first, second, input.scalar, expected, &number);
		if (test_is_number(integer))
			test_value(vm_raw_ops[integer->op].name, integer->op, &input, number);
		else
			test_result(vm_raw_ops[integer->op].name, integer->op, &input, expected, NULL, 0U, 0U);
	}

	test_row("integers", "every integer operation against the model, and over its operands");
}

/* The operations the specification words apart, with values written by hand. */
static void
test_integer_examples(
	void)
{
	/* The signed 16-bit lanes 0 127 128 -128 -129 32767 -32768 -1, and 1 2 255 256 -2 100 -100 200. */
	static const uint8_t shorts[16] = { 0x00, 0x00, 0x7f, 0x00, 0x80, 0x00, 0x80, 0xff, 0x7f, 0xff, 0xff, 0x7f, 0x00, 0x80, 0xff, 0xff };
	static const uint8_t more[16] = { 0x01, 0x00, 0x02, 0x00, 0xff, 0x00, 0x00, 0x01, 0xfe, 0xff, 0x64, 0x00, 0x9c, 0xff, 0xc8, 0x00 };
	static const uint8_t narrow_s[16] = { 0x00, 0x7f, 0x7f, 0x80, 0x80, 0x7f, 0x80, 0xff, 0x01, 0x02, 0x7f, 0x7f, 0xfe, 0x64, 0x9c, 0x7f };
	static const uint8_t narrow_u[16] = { 0x00, 0x7f, 0x80, 0x00, 0x00, 0xff, 0x00, 0x00, 0x01, 0x02, 0xff, 0xff, 0x00, 0x64, 0x00, 0xc8 };

	/* The signed 32-bit lanes 0 32768 -32769 -1, and 65535 65536 40000 -40000. */
	static const uint8_t longs[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	static const uint8_t longer[16] = { 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x9c, 0x00, 0x00, 0xc0, 0x63, 0xff, 0xff };
	static const uint8_t half_s[16] = { 0x00, 0x00, 0xff, 0x7f, 0x00, 0x80, 0xff, 0xff, 0xff, 0x7f, 0xff, 0x7f, 0xff, 0x7f, 0x00, 0x80 };
	static const uint8_t half_u[16] = { 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x40, 0x9c, 0x00, 0x00 };

	/* The pairs -32768 -32768, 1 2, 100 -100, 32767 32767 against -32768 -32768, 3 4, 5 5, 32767 32767. */
	static const uint8_t dot_first[16] = { 0x00, 0x80, 0x00, 0x80, 0x01, 0x00, 0x02, 0x00, 0x64, 0x00, 0x9c, 0xff, 0xff, 0x7f, 0xff, 0x7f };
	static const uint8_t dot_second[16] = { 0x00, 0x80, 0x00, 0x80, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x05, 0x00, 0xff, 0x7f, 0xff, 0x7f };
	static const uint8_t dot[16] = { 0x00, 0x00, 0x00, 0x80, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0xfe, 0x7f };

	/* -32768, 16384, -32768, 1, 181 by -32768, 16384, 32767, 1, 182: 32767, 8192, -32767, 0, 1, and zeros. */
	static const uint8_t q_first[16] = { 0x00, 0x80, 0x00, 0x40, 0x00, 0x80, 0x01, 0x00, 0xb5, 0x00 };
	static const uint8_t q_second[16] = { 0x00, 0x80, 0x00, 0x40, 0xff, 0x7f, 0x01, 0x00, 0xb6, 0x00 };
	static const uint8_t q_result[16] = { 0xff, 0x7f, 0x00, 0x20, 0x01, 0x80, 0x00, 0x00, 0x01, 0x00 };

	/* -128 by -128 is 16384 in the low half's first lane. */
	static const uint8_t lowest[16] = { 0x80 };
	static const uint8_t squared[16] = { 0x00, 0x40 };

	test_vector_case("narrow i16 s by hand", VM_RAW_I8X16_NARROW_I16X8_S, shorts, more, NULL, narrow_s);
	test_vector_case("narrow i16 u by hand", VM_RAW_I8X16_NARROW_I16X8_U, shorts, more, NULL, narrow_u);
	test_vector_case("narrow i32 s by hand", VM_RAW_I16X8_NARROW_I32X4_S, longs, longer, NULL, half_s);
	test_vector_case("narrow i32 u by hand", VM_RAW_I16X8_NARROW_I32X4_U, longs, longer, NULL, half_u);
	test_vector_case("dot by hand", VM_RAW_I32X4_DOT_I16X8_S, dot_first, dot_second, NULL, dot);
	test_vector_case("q15 by hand", VM_RAW_I16X8_Q15MULR_SAT_S, q_first, q_second, NULL, q_result);
	test_vector_case("extmul by hand", VM_RAW_I16X8_EXTMUL_LOW_I8X16_S, lowest, lowest, NULL, squared);

	test_row("examples", "narrow, dot, q15mulr and extmul by hand");
}

/* A result lane of f32 lanes from expression of the operands' lanes a and b, or of f64 ones. */
#define TEST_F32_LANES(expression) \
	for (lane = 0; lane < 4U; lane++) { \
		a32 = (uint32_t)test_lane(first, lane, 4U, 0); \
		b32 = (uint32_t)test_lane(second, lane, 4U, 0); \
		x = raw_f32_value(a32); \
		y = raw_f32_value(b32); \
		test_put_lane(result, lane, 4U, (expression)); \
	} \
	break

#define TEST_F64_LANES(expression) \
	for (lane = 0; lane < 2U; lane++) { \
		a64 = (uint64_t)test_lane(first, lane, 8U, 0); \
		b64 = (uint64_t)test_lane(second, lane, 8U, 0); \
		v = raw_f64_value(a64); \
		w = raw_f64_value(b64); \
		test_put_lane(result, lane, 8U, (expression)); \
	} \
	break

/* What a floating-point operation gives, a lane at a time by the scalar operations. */
static void
test_float_model(
	uint32_t op,
	const uint8_t *first,
	const uint8_t *second,
	uint8_t *result)
{
	uint64_t a64;
	uint64_t b64;
	uint32_t a32;
	uint32_t b32;
	uint32_t integer;
	uint32_t lane;
	double v;
	double w;
	float x;
	float y;

	/* The lanes not written are zero. */
	memset(result, 0, 16U);
	switch (op) {
	case VM_RAW_F32X4_ADD:
		TEST_F32_LANES(raw_f32_add(a32, b32));
	case VM_RAW_F32X4_SUB:
		TEST_F32_LANES(raw_f32_sub(a32, b32));
	case VM_RAW_F32X4_MUL:
		TEST_F32_LANES(raw_f32_mul(a32, b32));
	case VM_RAW_F32X4_DIV:
		TEST_F32_LANES(raw_f32_div(a32, b32));
	case VM_RAW_F32X4_MIN:
		TEST_F32_LANES(raw_f32_min(a32, b32));
	case VM_RAW_F32X4_MAX:
		TEST_F32_LANES(raw_f32_max(a32, b32));
	case VM_RAW_F32X4_PMIN:
		TEST_F32_LANES(y < x ? b32 : a32);
	case VM_RAW_F32X4_PMAX:
		TEST_F32_LANES(x < y ? b32 : a32);
	case VM_RAW_F32X4_ABS:
		TEST_F32_LANES(raw_f32_abs(a32));
	case VM_RAW_F32X4_NEG:
		TEST_F32_LANES(raw_f32_neg(a32));
	case VM_RAW_F32X4_SQRT:
		TEST_F32_LANES(raw_f32_sqrt(a32));
	case VM_RAW_F32X4_CEIL:
		TEST_F32_LANES(raw_f32_ceil(a32));
	case VM_RAW_F32X4_FLOOR:
		TEST_F32_LANES(raw_f32_floor(a32));
	case VM_RAW_F32X4_TRUNC:
		TEST_F32_LANES(raw_f32_trunc(a32));
	case VM_RAW_F32X4_NEAREST:
		TEST_F32_LANES(raw_f32_nearest(a32));
	case VM_RAW_F32X4_EQ:
		TEST_F32_LANES(-(__int128)raw_f32_eq(a32, b32));
	case VM_RAW_F32X4_NE:
		TEST_F32_LANES(-(__int128)raw_f32_ne(a32, b32));
	case VM_RAW_F32X4_LT:
		TEST_F32_LANES(-(__int128)raw_f32_lt(a32, b32));
	case VM_RAW_F32X4_GT:
		TEST_F32_LANES(-(__int128)raw_f32_gt(a32, b32));
	case VM_RAW_F32X4_LE:
		TEST_F32_LANES(-(__int128)raw_f32_le(a32, b32));
	case VM_RAW_F32X4_GE:
		TEST_F32_LANES(-(__int128)raw_f32_ge(a32, b32));
	case VM_RAW_F64X2_ADD:
		TEST_F64_LANES(raw_f64_add(a64, b64));
	case VM_RAW_F64X2_SUB:
		TEST_F64_LANES(raw_f64_sub(a64, b64));
	case VM_RAW_F64X2_MUL:
		TEST_F64_LANES(raw_f64_mul(a64, b64));
	case VM_RAW_F64X2_DIV:
		TEST_F64_LANES(raw_f64_div(a64, b64));
	case VM_RAW_F64X2_MIN:
		TEST_F64_LANES(raw_f64_min(a64, b64));
	case VM_RAW_F64X2_MAX:
		TEST_F64_LANES(raw_f64_max(a64, b64));
	case VM_RAW_F64X2_PMIN:
		TEST_F64_LANES(w < v ? b64 : a64);
	case VM_RAW_F64X2_PMAX:
		TEST_F64_LANES(v < w ? b64 : a64);
	case VM_RAW_F64X2_ABS:
		TEST_F64_LANES(raw_f64_abs(a64));
	case VM_RAW_F64X2_NEG:
		TEST_F64_LANES(raw_f64_neg(a64));
	case VM_RAW_F64X2_SQRT:
		TEST_F64_LANES(raw_f64_sqrt(a64));
	case VM_RAW_F64X2_CEIL:
		TEST_F64_LANES(raw_f64_ceil(a64));
	case VM_RAW_F64X2_FLOOR:
		TEST_F64_LANES(raw_f64_floor(a64));
	case VM_RAW_F64X2_TRUNC:
		TEST_F64_LANES(raw_f64_trunc(a64));
	case VM_RAW_F64X2_NEAREST:
		TEST_F64_LANES(raw_f64_nearest(a64));
	case VM_RAW_F64X2_EQ:
		TEST_F64_LANES(-(__int128)raw_f64_eq(a64, b64));
	case VM_RAW_F64X2_NE:
		TEST_F64_LANES(-(__int128)raw_f64_ne(a64, b64));
	case VM_RAW_F64X2_LT:
		TEST_F64_LANES(-(__int128)raw_f64_lt(a64, b64));
	case VM_RAW_F64X2_GT:
		TEST_F64_LANES(-(__int128)raw_f64_gt(a64, b64));
	case VM_RAW_F64X2_LE:
		TEST_F64_LANES(-(__int128)raw_f64_le(a64, b64));
	case VM_RAW_F64X2_GE:
		TEST_F64_LANES(-(__int128)raw_f64_ge(a64, b64));
	case VM_RAW_I32X4_TRUNC_SAT_F32X4_S:
	case VM_RAW_I32X4_TRUNC_SAT_F32X4_U:
		for (lane = 0; lane < 4U; lane++) {
			a32 = (uint32_t)test_lane(first, lane, 4U, 0);
			(void)raw_f32_to_i32(a32, op == VM_RAW_I32X4_TRUNC_SAT_F32X4_S, 1, &integer);
			test_put_lane(result, lane, 4U, integer);
		}
		break;
	case VM_RAW_I32X4_TRUNC_SAT_F64X2_S_ZERO:
	case VM_RAW_I32X4_TRUNC_SAT_F64X2_U_ZERO:
		for (lane = 0; lane < 2U; lane++) {
			a64 = (uint64_t)test_lane(first, lane, 8U, 0);
			(void)raw_f64_to_i32(a64, op == VM_RAW_I32X4_TRUNC_SAT_F64X2_S_ZERO, 1, &integer);
			test_put_lane(result, lane, 4U, integer);
		}
		break;
	case VM_RAW_F32X4_CONVERT_I32X4_S:
		TEST_F32_LANES(raw_i32_to_f32(a32, 1));
	case VM_RAW_F32X4_CONVERT_I32X4_U:
		TEST_F32_LANES(raw_i32_to_f32(a32, 0));
	case VM_RAW_F64X2_CONVERT_LOW_I32X4_S:
	case VM_RAW_F64X2_CONVERT_LOW_I32X4_U:
		for (lane = 0; lane < 2U; lane++) {
			a32 = (uint32_t)test_lane(first, lane, 4U, 0);
			test_put_lane(result, lane, 8U, raw_i32_to_f64(a32, op == VM_RAW_F64X2_CONVERT_LOW_I32X4_S));
		}
		break;
	case VM_RAW_F32X4_DEMOTE_F64X2_ZERO:
		for (lane = 0; lane < 2U; lane++) {
			a64 = (uint64_t)test_lane(first, lane, 8U, 0);
			test_put_lane(result, lane, 4U, raw_f64_demote(a64));
		}
		break;
	case VM_RAW_F64X2_PROMOTE_LOW_F32X4:
		for (lane = 0; lane < 2U; lane++) {
			a32 = (uint32_t)test_lane(first, lane, 4U, 0);
			test_put_lane(result, lane, 8U, raw_f32_promote(a32));
		}
		break;
	default:
		test_check(0, vm_raw_ops[op].name, "has a model");
		break;
	}
}

/* One instruction on one pair of operands against the model. */
static void
test_float_one(
	uint32_t op,
	const uint8_t *first,
	const uint8_t *second)
{
	struct test_input input;
	uint8_t result[16];
	uint8_t expected[16];
	uint64_t number;
	int same;

	/* What the loop gives, and what the model says, to the bit. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = first;
	input.vectors[1] = second;
	test_run_lanes(op, &input, result, &number);
	test_float_model(op, first, second, expected);
	same = memcmp(result, expected, 16U);
	test_check(same == 0, vm_raw_ops[op].name, "gives the model's bits");
}

/* A value of the list of its width, the number taken round the list. */
static uint64_t
test_special(
	uint32_t width,
	uint32_t which)
{
	if (width == 4U)
		return test_f32_values[which % (sizeof(test_f32_values) / sizeof(test_f32_values[0]))];
	return test_f64_values[which % (sizeof(test_f64_values) / sizeof(test_f64_values[0]))];
}

/* Sixteen bytes of random lanes: any bits, the values of the list, and small numbers with fractions of quarters. */
static void
test_random_floats(
	uint8_t *bytes,
	uint32_t width)
{
	uint64_t bits;
	uint64_t kind;
	double small;
	uint32_t lane;

	/* A lane at a time. */
	for (lane = 0; lane < 16U / width; lane++) {
		bits = test_random();
		kind = test_random() % 4U;
		if (kind == 0U)
			bits = test_special(width, (uint32_t)test_random());
		if (kind == 1U) {
			small = ((double)(test_random() % 4001U) - 2000.0) / 4.0;
			bits = raw_f64_bits(small);
			if (width == 4U)
				bits = raw_f32_bits((float)small);
		}
		test_put_lane(bytes, lane, width, (__int128)bits);
	}
}

/* Every floating-point operation: each pair of the listed values, random pairs, and every place in the frame. */
static void
test_float_lanes(
	void)
{
	struct test_input input;
	uint8_t first[16];
	uint8_t second[16];
	uint8_t expected[16];
	uint32_t index;
	uint32_t width;
	uint32_t count;
	uint32_t lanes;
	uint32_t lane;
	uint32_t op;
	uint32_t a;
	uint32_t b;
	uint32_t at;

	/* Each operation. */
	for (index = 0; index < sizeof(test_floats) / sizeof(test_floats[0]); index++) {
		op = test_floats[index].op;
		width = test_floats[index].width;
		lanes = 16U / width;
		count = (uint32_t)(sizeof(test_f64_values) / sizeof(test_f64_values[0]));
		if (width == 4U)
			count = (uint32_t)(sizeof(test_f32_values) / sizeof(test_f32_values[0]));

		/* Every pair: all lanes the pair, then each lane a pair further on. */
		for (a = 0; a < count; a++) {
			for (b = 0; b < count; b++) {
				for (lane = 0; lane < lanes; lane++) {
					test_put_lane(first, lane, width, (__int128)test_special(width, a));
					test_put_lane(second, lane, width, (__int128)test_special(width, b));
				}
				test_float_one(op, first, second);
				for (lane = 0; lane < lanes; lane++) {
					test_put_lane(first, lane, width, (__int128)test_special(width, a + lane));
					test_put_lane(second, lane, width, (__int128)test_special(width, b + 3U * lane));
				}
				test_float_one(op, first, second);
			}
		}

		/* Random pairs, one lane in eight of the second the first's. */
		for (at = 0; at < TEST_RANDOM_FLOATS; at++) {
			test_random_floats(first, width);
			test_random_floats(second, width);
			for (lane = 0; lane < lanes; lane++) {
				if (test_random() % 8U == 0U)
					memcpy(second + lane * width, first + lane * width, width);
			}
			test_float_one(op, first, second);
		}

		/* Through a unit's check and a call, with the result over each operand. */
		for (lane = 0; lane < lanes; lane++) {
			test_put_lane(first, lane, width, (__int128)test_special(width, 2U + lane));
			test_put_lane(second, lane, width, (__int128)test_special(width, 9U + lane));
		}
		memset(&input, 0, sizeof(input));
		input.vectors[0] = first;
		input.vectors[1] = second;
		test_float_model(op, first, second, expected);
		test_result(vm_raw_ops[op].name, op, &input, expected, NULL, 0U, 0U);
	}

	test_row("floats", "every floating-point operation and conversion against the model");
}

/* Sixteen bytes of four 32-bit lanes. */
static void
test_four(
	uint8_t *bytes,
	uint32_t first,
	uint32_t second,
	uint32_t third,
	uint32_t fourth)
{
	test_put_lane(bytes, 0U, 4U, first);
	test_put_lane(bytes, 1U, 4U, second);
	test_put_lane(bytes, 2U, 4U, third);
	test_put_lane(bytes, 3U, 4U, fourth);
}

/* The zeros, the NaNs and the rounding, with bits written by hand. */
static void
test_float_examples(
	void)
{
	uint8_t first[16];
	uint8_t second[16];
	uint8_t expected[16];

	/* +0 -0 1.0 NaN against -0 +0 2.0 1.0. */
	test_four(first, 0x00000000U, 0x80000000U, 0x3f800000U, 0x7fc12345U);
	test_four(second, 0x80000000U, 0x00000000U, 0x40000000U, 0x3f800000U);
	test_four(expected, 0x80000000U, 0x80000000U, 0x3f800000U, 0x7fc00000U);
	test_vector_case("min by hand", VM_RAW_F32X4_MIN, first, second, NULL, expected);
	test_four(expected, 0x00000000U, 0x00000000U, 0x40000000U, 0x7fc00000U);
	test_vector_case("max by hand", VM_RAW_F32X4_MAX, first, second, NULL, expected);
	test_four(expected, 0x00000000U, 0x80000000U, 0x3f800000U, 0x7fc12345U);
	test_vector_case("pmin by hand", VM_RAW_F32X4_PMIN, first, second, NULL, expected);
	test_four(expected, 0x00000000U, 0x80000000U, 0x40000000U, 0x7fc12345U);
	test_vector_case("pmax by hand", VM_RAW_F32X4_PMAX, first, second, NULL, expected);

	/* 2.5 -0.5 1.5 -2.5 go to the even neighbours. */
	test_four(first, 0x40200000U, 0xbf000000U, 0x3fc00000U, 0xc0200000U);
	test_four(expected, 0x40000000U, 0x80000000U, 0x40000000U, 0xc0000000U);
	test_vector_case("nearest by hand", VM_RAW_F32X4_NEAREST, first, first, NULL, expected);

	/* A NaN, -infinity, 2 to the 31 and -1.5 into i32s. */
	test_four(first, 0x7fc00000U, 0xff800000U, 0x4f000000U, 0xbfc00000U);
	test_four(expected, 0x00000000U, 0x80000000U, 0x7fffffffU, 0xffffffffU);
	test_vector_case("trunc_sat_s by hand", VM_RAW_I32X4_TRUNC_SAT_F32X4_S, first, first, NULL, expected);
	test_four(expected, 0x00000000U, 0x00000000U, 0x80000000U, 0x00000000U);
	test_vector_case("trunc_sat_u by hand", VM_RAW_I32X4_TRUNC_SAT_F32X4_U, first, first, NULL, expected);

	/* +infinity, 1.0, a signaling NaN and -0 added to -infinity, 2.0, 1.0 and +0. */
	test_four(first, 0x7f800000U, 0x3f800000U, 0x7fa00001U, 0x80000000U);
	test_four(second, 0xff800000U, 0x40000000U, 0x3f800000U, 0x00000000U);
	test_four(expected, 0x7fc00000U, 0x40400000U, 0x7fc00000U, 0x00000000U);
	test_vector_case("add by hand", VM_RAW_F32X4_ADD, first, second, NULL, expected);

	test_row("float examples", "the zeros, the NaNs, the rounding and the saturation by hand");
}

/* What a memory instruction does with the bytes at an address, a byte at a time: the result of a load, or what a store writes. */
static void
test_reference(
	uint32_t op,
	uint32_t width,
	uint32_t lane,
	const uint8_t *memory,
	const uint8_t *vector,
	uint8_t *result)
{
	uint32_t index;
	uint32_t from;
	uint8_t fill;
	int sign;

	/* A store writes the vector's lane. */
	if (op == VM_RAW_V128_STORE ||
	    (op >= VM_RAW_V128_STORE8_LANE && op <= VM_RAW_V128_STORE64_LANE)) {
		for (index = 0; index < width; index++)
			result[index] = vector[lane * width + index];
		return;
	}

	/* A load of one lane keeps the others. */
	if (op >= VM_RAW_V128_LOAD8_LANE && op <= VM_RAW_V128_LOAD64_LANE) {
		memcpy(result, vector, 16U);
		for (index = 0; index < width; index++)
			result[lane * width + index] = memory[index];
		return;
	}

	/* A widening load: each lane of from bytes, then its sign or zeros. */
	if (op >= VM_RAW_V128_LOAD8X8_S && op <= VM_RAW_V128_LOAD32X2_U) {
		from = 1U << ((op - VM_RAW_V128_LOAD8X8_S) / 2U);
		sign = (op - VM_RAW_V128_LOAD8X8_S) % 2U == 0U;
		for (index = 0; index < 16U; index++) {
			fill = 0;
			if (sign && memory[((index / (2U * from)) * from) + from - 1U] >= 0x80U)
				fill = 0xffU;
			result[index] = fill;
			if (index % (2U * from) < from)
				result[index] = memory[(index / (2U * from)) * from + index % (2U * from)];
		}
		return;
	}

	/* A splat repeats the bytes; a load with zeros keeps them at the bottom; the whole load is the bytes. */
	for (index = 0; index < 16U; index++) {
		result[index] = 0;
		if (index < width)
			result[index] = memory[index];
		if (op >= VM_RAW_V128_LOAD8_SPLAT && op <= VM_RAW_V128_LOAD64_SPLAT)
			result[index] = memory[index % width];
	}
}

/* Each memory instruction at the last bytes of the memory, one past them, and with an offset past every address. */
static void
test_edges(
	void)
{
	static const uint32_t ops[] = {
		VM_RAW_V128_LOAD, VM_RAW_V128_LOAD8X8_S, VM_RAW_V128_LOAD8X8_U, VM_RAW_V128_LOAD16X4_S, VM_RAW_V128_LOAD16X4_U,
		VM_RAW_V128_LOAD32X2_S, VM_RAW_V128_LOAD32X2_U, VM_RAW_V128_LOAD8_SPLAT, VM_RAW_V128_LOAD16_SPLAT,
		VM_RAW_V128_LOAD32_SPLAT, VM_RAW_V128_LOAD64_SPLAT, VM_RAW_V128_LOAD32_ZERO, VM_RAW_V128_LOAD64_ZERO,
		VM_RAW_V128_LOAD8_LANE, VM_RAW_V128_LOAD16_LANE, VM_RAW_V128_LOAD32_LANE, VM_RAW_V128_LOAD64_LANE,
		VM_RAW_V128_STORE, VM_RAW_V128_STORE8_LANE, VM_RAW_V128_STORE16_LANE, VM_RAW_V128_STORE32_LANE,
		VM_RAW_V128_STORE64_LANE
	};
	static const uint32_t widths[] = { 16, 8, 8, 8, 8, 8, 8, 1, 2, 4, 8, 4, 8, 1, 2, 4, 8, 16, 1, 2, 4, 8 };
	static const struct test_place place = { { 0, 2, 4 }, 6, 8 };
	struct test_input input;
	uint8_t expected[16];
	uint64_t registers[TEST_REGISTERS];
	uint64_t before[TEST_REGISTERS];
	uint64_t results[TEST_REGISTERS];
	unsigned char memory[TEST_BUFFER_BYTES];
	vm_value function;
	uint32_t address[3];
	uint32_t offset[3];
	uint32_t index;
	uint32_t at;
	uint32_t next;
	uint32_t width;
	uint32_t op;
	int trapped;
	int store;
	int same;
	int status;

	/* Each memory instruction. */
	for (index = 0; index < sizeof(ops) / sizeof(ops[0]); index++) {
		op = ops[index];
		width = widths[index];
		store = 0;
		if (op == VM_RAW_V128_STORE || (op >= VM_RAW_V128_STORE8_LANE && op <= VM_RAW_V128_STORE64_LANE))
			store = 1;
		memset(&input, 0, sizeof(input));
		input.vectors[0] = test_c;
		input.scalar = TEST_MEMORY_BYTES - width - 8U;
		input.immediates[0] = 8U;

		/* The last bytes of the memory: lane 0, expected values worked out a byte at a time. */
		test_reset_memory();
		test_reference(op, width, 0U, test_memory + TEST_MEMORY_BYTES - width, test_c, expected);
		if (store != 0)
			test_result(vm_raw_ops[op].name, op, &input, NULL, expected, TEST_MEMORY_BYTES - width, width);
		else
			test_result(vm_raw_ops[op].name, op, &input, expected, NULL, 0U, 0U);

		/* One byte past, an offset of all ones, and an address and an offset of all ones: each traps. */
		address[0] = TEST_MEMORY_BYTES - width - 7U;
		offset[0] = 8U;
		address[1] = 0U;
		offset[1] = 0xffffffffU;
		address[2] = 0xffffffffU;
		offset[2] = 0xffffffffU;
		for (at = 0; at < 3U; at++) {
			input.scalar = address[at];
			input.immediates[0] = offset[at];
			for (next = 0; next < TEST_REGISTERS; next++)
				registers[next] = next * 3U + 1U;
			test_length = 0;
			test_encode(op, &input, &place, registers);
			memcpy(before, registers, sizeof(before));
			test_reset_memory();
			memcpy(memory, test_memory, sizeof(memory));

			/* The loop of the vector instructions itself: it stays at the instruction and writes nothing. */
			trapped = -1;
			next = vm_raw_vector_run(test_words, 0U, registers, test_instance->raw.globals, test_memory, TEST_MEMORY_BYTES, 0,
			    &trapped);
			test_check(trapped == 1 && next == 0U, vm_raw_ops[op].name, "traps at the instruction");
			same = memcmp(before, registers, sizeof(before));
			test_check(same == 0, vm_raw_ops[op].name, "writes no register when it traps");
			same = memcmp(memory, test_memory, sizeof(memory));
			test_check(same == 0, vm_raw_ops[op].name, "writes no byte when it traps");

			/* The same through a call. */
			test_emit_return(0);
			function = test_make(0, TEST_REGISTERS, TEST_REGISTERS, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0));
			test_last_trap = -1;
			status = test_call(function, VM_RAW_SHAPE(TEST_REGISTERS, TEST_REGISTERS, 0, 0), before, results);
			test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, vm_raw_ops[op].name, "throws the memory's trap");
			test_realm->exception = VM_VALUE_UNDEFINED;
			same = memcmp(memory, test_memory, sizeof(memory));
			test_check(same == 0, vm_raw_ops[op].name, "writes no byte through a call that traps");
		}
	}

	/* With one set the loop runs one instruction only. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 2));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 4));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit_return(0);
	for (next = 0; next < TEST_REGISTERS; next++)
		registers[next] = next;
	next = vm_raw_vector_run(test_words, 0U, registers, test_instance->raw.globals, test_memory, 0U, 1, &trapped);
	test_check(next == 2U && trapped == 0 && registers[2] == 0U && registers[4] == 4U, "one", "one instruction is run");
	next = vm_raw_vector_run(test_words, 0U, registers, test_instance->raw.globals, test_memory, 0U, 0, &trapped);
	test_check(next == 4U && registers[4] == 0U, "run", "the vector instructions are run up to the first that is none");

	/* A trap after a vector instruction that ran: the run stops at the one that trapped. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 2));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_V128_LOAD, 4));
	test_emit(VM_RAW_WORD(6, 0));
	test_emit(0U);
	registers[6] = 0U;
	next = vm_raw_vector_run(test_words, 0U, registers, test_instance->raw.globals, test_memory, 0U, 0, &trapped);
	test_check(next == 2U && trapped == 1, "run trap", "the trap is at its instruction");

	test_row("edges", "the last bytes of the memory and past them, and one instruction at a time");
}

/* Every row of the table says what its operands say. */
static void
test_table_rows(
	void)
{
	const struct test_row_of_table *row;
	const char *token;
	char takes[8];
	char first;
	uint32_t count;
	uint32_t words;
	uint32_t immediates;
	uint32_t wanted;
	uint32_t index;
	uint32_t half;
	int same;

	/* Row after row. */
	for (index = 0; index < sizeof(test_table) / sizeof(test_table[0]); index++) {
		row = &test_table[index];

		/* The numbers go up. */
		if (index > 0U)
			test_check(row->code > test_table[index - 1U].code, row->name, "the codes go up");

		/* The result: x for a vector, d for a number, - for none. */
		first = '-';
		if (row->gives[0] == 'V')
			first = 'x';
		else if (row->gives[0] != '\0')
			first = 'd';
		test_check(row->operands[0] == first, row->name, "the first operand is the result");

		/* Each further word: what it takes in order, and the immediates. */
		count = 0;
		words = 1;
		immediates = 0;
		token = row->operands + 1;
		while (*token == ' ') {
			token++;
			words++;
			if (*token == 'I') {
				immediates++;
				token++;
				continue;
			}
			for (half = 0; half < 2U; half++) {
				if (token[half] == 'y' && count < 4U) {
					takes[count] = 'V';
					count++;
				}
				if (token[half] == 'r' && count < 4U) {
					takes[count] = 'r';
					count++;
				}
			}
			token += 2;
		}
		takes[count] = '\0';
		test_check(*token == '\0' && words == row->words, row->name, "as many words as operands");
		test_check(count == strlen(row->takes), row->name, "as many registers read as taken");

		/* A vector taken is a y, a number an r. */
		for (half = 0; half < count && half < strlen(row->takes); half++) {
			same = (takes[half] == 'V') == (row->takes[half] == 'V');
			test_check(same, row->name, "a vector is a y and a number an r");
		}

		/* The immediates of the module's kind: the offset and lane, the lane, or four words. */
		wanted = 0;
		same = strncmp(row->immediate, "MEMORY", 6);
		if (same == 0)
			wanted = 1;
		if (same == 0 && strstr(row->immediate, "_LANE") != NULL)
			wanted = 2;
		if (strncmp(row->immediate, "LANE", 4) == 0)
			wanted = 1;
		if (strcmp(row->immediate, "V128") == 0 || strcmp(row->immediate, "SHUFFLE") == 0)
			wanted = 4;
		test_check(immediates == wanted, row->name, "the immediates of its kind");
	}
	test_check(sizeof(test_table) / sizeof(test_table[0]) == 236U, "table", "has the 236 rows of the vector instructions");

	test_row("table", "codes, operands, words and immediates");
}

/* The check refuses a unit, for an instance, at the first word. */
static void
test_refused(
	const char *name,
	uint32_t registers,
	uint32_t numbers)
{
	struct vm_code model;
	uint32_t bad;
	int status;

	/* The unit is the one assembled. */
	test_model(&model, registers, numbers, VM_RAW_SHAPE(0, 0, 0, 0));
	bad = 12345U;
	status = vm_raw_check(&model, &test_instance->raw, &bad);
	test_check(status == EINVAL && bad == 0U, name, "is refused with EINVAL at the instruction");
}

/* Units with an operand out of its place: every vector and number operand of every instruction, and the globals. */
static void
test_refusals(
	void)
{
	const char *token;
	struct test_input input;
	uint64_t registers[TEST_REGISTERS];
	struct test_place place;
	struct vm_code model;
	uint32_t op;
	uint32_t word;
	uint32_t half;
	uint32_t at;
	uint32_t bad;
	uint32_t bad_register;
	uint32_t saved;
	int status;
	int pair;

	/* The places of a unit that passes: 16 numbers then 2 references. */
	memset(&input, 0, sizeof(input));
	input.vectors[0] = test_a;
	input.vectors[1] = test_a;
	input.vectors[2] = test_a;
	place = test_places[0];
	for (op = VM_RAW_VECTOR_FIRST; op < VM_RAW_HOST_FIRST; op++) {
		test_length = 0;
		test_encode(op, &input, &place, registers);
		test_emit_return(0);
		test_model(&model, 18, 16, VM_RAW_SHAPE(0, 0, 0, 0));
		status = vm_raw_check(&model, &test_instance->raw, &bad);
		test_check(status == 0, vm_raw_ops[op].name, "passes with its operands in range");

		/* Each register operand in turn: a pair that runs out of the numbers, and a reference's register. */
		token = vm_raw_ops[op].operands;
		for (word = 0; *token != '\0'; word++) {
			for (half = 0; half < 2U; half++) {
				if (word == 0U && half != 0U)
					continue;
				pair = token[half] == 'x' || token[half] == 'y';
				if (!pair && token[half] != 'r' && token[half] != 'd')
					continue;
				for (at = 0; at < 2U; at++) {
					bad_register = 16U;
					if (at == 0U && pair)
						bad_register = 15U;
					saved = test_words[word];
					if (word == 0U)
						test_words[word] = VM_RAW_WORD(op, bad_register);
					else if (half == 0U)
						test_words[word] = VM_RAW_WORD(bad_register, saved >> 16);
					else
						test_words[word] = VM_RAW_WORD(saved & 0xffffU, bad_register);
					test_refused(vm_raw_ops[op].name, 18, 16);
					test_words[word] = saved;
				}
			}

			/* The next word's letters. */
			while (*token != '\0' && *token != ' ')
				token++;
			if (*token == ' ')
				token++;
		}
	}

	/* A global past the instance's, and one of references. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_V128_GLOBAL_GET, 0));
	test_emit(TEST_GLOBALS);
	test_emit_return(0);
	test_refused("global past", 16, 16);
	test_words[1] = 1U;
	test_refused("global of references", 16, 16);
	test_words[0] = VM_RAW_WORD(VM_RAW_V128_GLOBAL_SET, 0);
	test_refused("global set of references", 16, 16);
	test_words[1] = TEST_GLOBALS;
	test_refused("global set past", 16, 16);

	test_row("refusals", "a vector past the numbers, a reference's register and a global that is none");
}

/* A call of a function of two vectors that gives one, and a function of 2,000 slots. */
static void
test_calls(
	void)
{
	static uint64_t many[2000];
	struct vm_code model;
	uint64_t arguments[4];
	uint64_t results[2];
	uint8_t expected[16];
	vm_value callee;
	vm_value caller;
	uint32_t index;
	uint32_t bad;
	int status;

	/* callee(x, y) is x ^ y: four numbers in, two out. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_V128_XOR, 4));
	test_emit(VM_RAW_WORD(0, 2));
	test_emit_return(4);
	callee = test_make(1, 6, 6, VM_RAW_SHAPE(4, 2, 0, 0));
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[1], callee);

	/* The caller copies its arguments into the call's registers and returns what came back. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 4));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 6));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(VM_RAW_WORD(VM_RAW_CALL, 4));
	test_emit(VM_RAW_WORD(4, 2));
	test_emit(1U);
	test_emit(VM_RAW_WORD(VM_RAW_V128_MOVE, 8));
	test_emit(VM_RAW_WORD(4, 0));
	test_emit_return(8);
	caller = test_make(2, 10, 10, VM_RAW_SHAPE(4, 2, 0, 0));

	/* b ^ c, a byte at a time. */
	arguments[0] = test_half(test_b);
	arguments[1] = test_half(test_b + 8);
	arguments[2] = test_half(test_c);
	arguments[3] = test_half(test_c + 8);
	for (index = 0; index < 16U; index++)
		expected[index] = test_b[index] ^ test_c[index];
	status = test_call(caller, VM_RAW_SHAPE(4, 2, 0, 0), arguments, results);
	test_check(status == 0 && results[0] == test_half(expected) && results[1] == test_half(expected + 8), "call", "b ^ c");

	/* 2,000 slots of arguments are a function; it gives back its last. */
	test_length = 0;
	test_emit_return(1999);
	callee = test_make(3, 2000, 2000, VM_RAW_SHAPE(2000, 1, 0, 0));
	for (index = 0; index < 2000U; index++)
		many[index] = index + 7U;
	status = test_call(callee, VM_RAW_SHAPE(2000, 1, 0, 0), many, results);
	test_check(status == 0 && results[0] == 2006U, "2000 slots", "gives back its last argument");

	/* 2,001 are too many. */
	test_model(&model, 2001, 2001, VM_RAW_SHAPE(2001, 1, 0, 0));
	status = vm_raw_check(&model, &test_instance->raw, &bad);
	test_check(status == EINVAL, "2001 slots", "is refused");
	test_model(&model, 2001, 2001, VM_RAW_SHAPE(0, 2001, 0, 0));
	status = vm_raw_check(&model, &test_instance->raw, &bad);
	test_check(status == EINVAL, "2001 results", "are refused");

	test_row("calls", "vectors passed and given, and the most slots of a function");
}

/* A unit with a vector instruction is not compiled, and a compiled function calls it. */
static void
test_compiled(
	void)
{
	const struct vm_code *code;
	uint64_t arguments[1];
	uint64_t results[1];
	vm_value scalar;
	vm_value loop;
	vm_value inner;
	vm_value outer;
	uint32_t top;
	uint32_t branch;
	uint32_t end;
	uint32_t index;
	int status;

	/* Without compiled units there is nothing to refuse. */
	if (test_heap->jit.wasm == 0U) {
		printf("compiled: this heap compiles no unit: SKIP\n");
		return;
	}

	/* sum(n) without a vector, as a control: its loop is compiled. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_CONST64, 1));
	test_emit(0U);
	test_emit(0U);
	top = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_I64_EQZ, 2));
	test_emit(VM_RAW_WORD(0, 0));
	branch = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_BR_IF, 2));
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_I64_ADD, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(VM_RAW_WORD(VM_RAW_CONST64, 3));
	test_emit(1U);
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_I64_SUB, 0));
	test_emit(VM_RAW_WORD(0, 3));
	end = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_JUMP, 0));
	test_emit(0U);
	test_words[end + 1U] = top - end;
	test_words[branch + 1U] = test_length - branch;
	test_emit_return(1);
	scalar = test_make(0, 4, 4, VM_RAW_SHAPE(1, 1, 0, 0));
	arguments[0] = 10000U;
	status = test_call(scalar, VM_RAW_SHAPE(1, 1, 0, 0), arguments, results);
	code = vm_function_fixed_part(test_functions[0])->code;
	test_check(status == 0 && results[0] == 50005000ULL, "control", "the sum is 50005000");
	test_check(code->jit != NULL && code->jit->tier == VM_JIT_TIER_BASELINE, "control", "the scalar loop has machine code");

	/* The exclusive or of the splats of 1 to n, in i64x2: r0 n, r2 r3 the accumulator, r4 r5 the splat. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_ENTER, 2));
	test_emit(2U);
	top = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_I64_EQZ, 1));
	test_emit(VM_RAW_WORD(0, 0));
	branch = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_BR_IF, 1));
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_I64X2_SPLAT, 4));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_V128_XOR, 2));
	test_emit(VM_RAW_WORD(2, 4));
	test_emit(VM_RAW_WORD(VM_RAW_CONST64, 6));
	test_emit(1U);
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_I64_SUB, 0));
	test_emit(VM_RAW_WORD(0, 6));
	end = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_JUMP, 0));
	test_emit(0U);
	test_words[end + 1U] = top - end;
	test_words[branch + 1U] = test_length - branch;
	test_emit(VM_RAW_WORD(VM_RAW_I64X2_EXTRACT_LANE, 7));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(1U);
	test_emit_return(7);
	loop = test_make(1, 8, 8, VM_RAW_SHAPE(1, 1, 0, 0));

	/* The exclusive or of 1 to 10000 is 10000, for 10000 is a multiple of 4; the accumulator begins at zero. */
	arguments[0] = 10000U;
	status = test_call(loop, VM_RAW_SHAPE(1, 1, 0, 0), arguments, results);
	code = vm_function_fixed_part(test_functions[1])->code;
	test_check(status == 0 && results[0] == 10000U, "vector loop", "gives 10000");
	test_check(code->jit != NULL && code->jit->tier != VM_JIT_TIER_BASELINE, "vector loop", "has no machine code");
	test_check(code->jit != NULL && (code->jit->flags & VM_JIT_BASELINE_FAILED) != 0U, "vector loop", "was refused");

	/* inner(x) is lane 3 of i32x4.splat x. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_I32X4_SPLAT, 1));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_I32X4_EXTRACT_LANE, 0));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(3U);
	test_emit_return(0);
	inner = test_make(2, 3, 3, VM_RAW_SHAPE(1, 1, 0, 0));
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[2], inner);

	/* outer(n) adds up inner(k) for k from n down to 1: r0 n, r1 the sum, r2 the test, r3 the one, r4 the call. */
	test_length = 0;
	test_emit(VM_RAW_WORD(VM_RAW_CONST64, 1));
	test_emit(0U);
	test_emit(0U);
	top = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_I64_EQZ, 2));
	test_emit(VM_RAW_WORD(0, 0));
	branch = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_BR_IF, 2));
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_MOVE, 4));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(VM_RAW_CALL, 4));
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(2U);
	test_emit(VM_RAW_WORD(VM_RAW_I64_ADD, 1));
	test_emit(VM_RAW_WORD(1, 4));
	test_emit(VM_RAW_WORD(VM_RAW_CONST64, 3));
	test_emit(1U);
	test_emit(0U);
	test_emit(VM_RAW_WORD(VM_RAW_I64_SUB, 0));
	test_emit(VM_RAW_WORD(0, 3));
	end = test_length;
	test_emit(VM_RAW_WORD(VM_RAW_JUMP, 0));
	test_emit(0U);
	test_words[end + 1U] = top - end;
	test_words[branch + 1U] = test_length - branch;
	test_emit_return(1);
	outer = test_make(3, 5, 5, VM_RAW_SHAPE(1, 1, 0, 0));
	arguments[0] = 10000U;
	for (index = 0; index < 3U; index++) {
		status = test_call(outer, VM_RAW_SHAPE(1, 1, 0, 0), arguments, results);
		test_check(status == 0 && results[0] == 50005000ULL, "outer", "the sum is 50005000");
	}
	code = vm_function_fixed_part(test_functions[3])->code;
	test_check(code->jit != NULL && code->jit->tier == VM_JIT_TIER_BASELINE, "outer", "has machine code");
	code = vm_function_fixed_part(test_functions[2])->code;
	test_check(code->jit == NULL || code->jit->tier != VM_JIT_TIER_BASELINE, "inner", "has no machine code");
	test_row("compiled", "a unit with a vector stays in the interpreter and is called by machine code");
}
