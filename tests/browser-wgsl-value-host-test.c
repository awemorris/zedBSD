/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the constant values of WGSL and the arithmetic of their scalars
 * (libbrowser/wgsl/value.c, scalar.c and half.c): the widths of types, the
 * table of values (made, zero, parts, joined, converted), the automatic and
 * the explicit conversions of every scalar kind, every operator, the rounding
 * of f32 against the C float, every binary16 pattern, the failure of each
 * allocation and random operations.
 *
 * Every expected number and text is written by hand from the language's
 * rules, not taken from a run of the code.
 */

#include "wgsl/value.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The operand pairs of the comparison with the C float, the random runs and the longest run of bytes. */
#define ROUND_PAIRS	1000000L
#define MUTATIONS	100000L
#define MUTATION_BYTES	256U

/* The kinds as the tables write them. */
#define KB	WGSL_TYPE_BOOL
#define KI	WGSL_TYPE_I32
#define KU	WGSL_TYPE_U32
#define KF	WGSL_TYPE_F32
#define KH	WGSL_TYPE_F16
#define KN	WGSL_TYPE_ABSTRACT_INT
#define KX	WGSL_TYPE_ABSTRACT_FLOAT

/* The texts of the refusals. */
#define NOT_I32		"the value does not fit an i32"
#define NOT_U32		"the value does not fit a u32"
#define NOT_F32		"the value does not fit an f32"
#define NOT_F16		"the value does not fit an f16"
#define NOT_64		"the value does not fit in 64 bits"
#define NOT_FINITE	"the value is not finite"
#define ZERO_DIVIDE	"the value is divided by zero"
#define SHIFT_WIDE	"the shift is as wide as the type or wider"
#define SHIFT_LOSES	"the shift loses bits of the value"
#define TOO_LARGE	"the shader's constant values are too large"
#define NOT_TYPE	"the value does not have the type needed here"
#define NOT_OPERATOR	"these types cannot be used with this operator"

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

/* One explicit conversion: the source kind and value, the target, and the refusal or the value wanted. */
struct cast_row {
	uint32_t from;
	double value;
	int64_t integer;
	uint32_t to;
	const char *refusal;
	double wanted;
};

/* One operator on two scalars of a kind: the operands and the value or refusal wanted. */
struct binary_row {
	enum wgsl_token_kind operator;
	uint32_t kind;
	double left;
	double right;
	const char *refusal;
	double wanted;
};

/* One operator on one scalar. */
struct unary_row {
	enum wgsl_token_kind operator;
	uint32_t kind;
	double value;
	const char *refusal;
	double wanted;
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

static void check(int condition, const char *format, ...);
static void section(const char *name, int *before);
static union wgsl_slot integer_slot(int64_t value);
static union wgsl_slot number_slot(double value);
static union wgsl_slot kind_slot(uint32_t kind, double value);
static int is_floating(uint32_t kind);
static void check_slot(const char *label, uint32_t kind, union wgsl_slot got, double wanted);
static void check_refused(const char *label, int status, const char *why, const char *wanted);
static void check_bits(const char *label, double value, uint32_t wanted);
static uint32_t made_vector(struct wgsl_types *types, uint32_t component, uint32_t count);
static uint32_t made_matrix(struct wgsl_types *types, uint32_t component, uint32_t columns, uint32_t rows);
static uint32_t made_array(struct wgsl_types *types, uint32_t element, enum wgsl_count kind, uint32_t count);
static uint32_t made_struct(struct wgsl_types *types, uint32_t name, const uint32_t *members, uint32_t count);
static uint32_t made_result(struct wgsl_types *types, uint32_t name, uint32_t first, uint32_t second, uint32_t concrete_first, uint32_t concrete_second);
static uint32_t width_of(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type);
static uint32_t made_value(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, const union wgsl_slot *slots);
static uint32_t part_of(struct wgsl_values *values, struct wgsl_types *types, uint32_t number, uint32_t index);
static void test_widths(void);
static void test_make_and_zero(void);
static void test_parts(void);
static void test_join(void);
static void test_converts(void);
static void test_convert_values(void);
static void test_automatic_scalars(void);
static void test_numbers(void);
static void test_casts(void);
static void test_unary(void);
static void test_binary(void);
static void test_shifts(void);
static void test_bits(void);
static void test_rounding(void);
static void test_half(void);
static void test_value_table(void);
static void test_allocation_failures(void);
static void check_mutations(long times);
static uint32_t random_word(void);
static float random_float(void);
static int script_step(struct wgsl_types *types, struct wgsl_values *values, int step);

int
main(
	int argc,
	char **argv)
{
	long times;

	/* A factor of the mutation runs, for a machine where the fuzzer does not link. */
	times = 1;
	if (argc > 1)
		times = atol(argv[1]);

	/* Each rule in turn. */
	test_widths();
	test_make_and_zero();
	test_parts();
	test_join();
	test_converts();
	test_convert_values();
	test_automatic_scalars();
	test_numbers();
	test_casts();
	test_unary();
	test_binary();
	test_shifts();
	test_bits();
	test_rounding();
	test_half();
	test_value_table();
	test_allocation_failures();
	check_mutations(MUTATIONS * times);

	if (failures != 0) {
		printf("browser-wgsl-value-host-test: %d checks failed\nbrowser-wgsl-value-host-test: FAIL\n", failures);
		return 1;
	}
	printf("browser-wgsl-value-host-test: PASS\n");
	return 0;
}

/*
 * The allocator the code under test is compiled against, which fails the
 * allocation allocation_countdown counts down to.
 */
void *
wgsl_test_malloc(
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return malloc(size);
}

/*
 * The counted calloc.
 */
void *
wgsl_test_calloc(
	size_t count,
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return calloc(count, size);
}

/*
 * The counted realloc.
 */
void *
wgsl_test_realloc(
	void *pointer,
	size_t size)
{
	/* Counts down to the allocation that is to fail. */
	if (allocation_countdown > 0) {
		allocation_countdown--;
		if (allocation_countdown == 0)
			return NULL;
	}

	/* Succeeded: the memory of the C library. */
	return realloc(pointer, size);
}

/* Records a failed check with its message. */
static void
check(
	int condition,
	const char *format,
	...)
{
	va_list arguments;

	if (condition != 0)
		return;

	failures++;
	if (failures > 60)
		return;
	printf("FAIL: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Prints how a section went. */
static void
section(
	const char *name,
	int *before)
{
	if (failures == *before)
		printf("%s: ok\n", name);
	else
		printf("%s: FAILED\n", name);
}

/* A slot of an integer or a bool. */
static union wgsl_slot
integer_slot(
	int64_t value)
{
	union wgsl_slot slot;

	slot.integer = value;
	return slot;
}

/* A slot of a floating point number. */
static union wgsl_slot
number_slot(
	double value)
{
	union wgsl_slot slot;

	slot.number = value;
	return slot;
}

/* The slot of a value of a kind. */
static union wgsl_slot
kind_slot(
	uint32_t kind,
	double value)
{
	if (is_floating(kind))
		return number_slot(value);
	return integer_slot((int64_t)value);
}

/* Whether a kind is a floating point one. */
static int
is_floating(
	uint32_t kind)
{
	return kind == KF || kind == KH || kind == KX;
}

/* Compares a slot with the value wanted, bit for bit for floating point. */
static void
check_slot(
	const char *label,
	uint32_t kind,
	union wgsl_slot got,
	double wanted)
{
	uint64_t got_bits;
	uint64_t wanted_bits;

	if (is_floating(kind)) {
		memcpy(&got_bits, &got.number, sizeof(got_bits));
		memcpy(&wanted_bits, &wanted, sizeof(wanted_bits));
		check(got_bits == wanted_bits, "%s: %a, wanted %a", label, got.number, wanted);
		return;
	}

	check(got.integer == (int64_t)wanted, "%s: %lld, wanted %lld", label, (long long)got.integer, (long long)(int64_t)wanted);
}

/* A call refused with the text wanted. */
static void
check_refused(
	const char *label,
	int status,
	const char *why,
	const char *wanted)
{
	check(status == EINVAL, "%s: status %d", label, status);
	if (status == EINVAL)
		check(strcmp(why, wanted) == 0, "%s: \"%s\", wanted \"%s\"", label, why, wanted);
}

/* The f32 bits of a number. */
static void
check_bits(
	const char *label,
	double value,
	uint32_t wanted)
{
	float narrow;
	uint32_t bits;

	narrow = (float)value;
	memcpy(&bits, &narrow, sizeof(bits));
	check(bits == wanted, "%s: 0x%08x, wanted 0x%08x", label, (unsigned)bits, (unsigned)wanted);
}

/* A vector type that must be made. */
static uint32_t
made_vector(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t count)
{
	const char *why;
	uint32_t made;
	int status;

	made = 0;
	status = wgsl_type_vector(types, component, count, &made, &why);
	check(status == 0, "vector: %d", status);
	return made;
}

/* A matrix type that must be made. */
static uint32_t
made_matrix(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t columns,
	uint32_t rows)
{
	const char *why;
	uint32_t made;
	int status;

	made = 0;
	status = wgsl_type_matrix(types, component, columns, rows, &made, &why);
	check(status == 0, "matrix: %d", status);
	return made;
}

/* An array type that must be made. */
static uint32_t
made_array(
	struct wgsl_types *types,
	uint32_t element,
	enum wgsl_count kind,
	uint32_t count)
{
	const char *why;
	uint32_t made;
	int status;

	made = 0;
	status = wgsl_type_array(types, element, kind, count, &made, &why);
	check(status == 0, "array: %d %s", status, status == EINVAL ? why : "");
	return made;
}

/* A structure type of the given member types that must be made. */
static uint32_t
made_struct(
	struct wgsl_types *types,
	uint32_t name,
	const uint32_t *members,
	uint32_t count)
{
	struct wgsl_member list[8];
	const char *why;
	uint32_t made;
	uint32_t at;
	uint32_t index;
	int status;

	memset(list, 0, sizeof(list));
	for (index = 0; index < count; index++) {
		list[index].name = index + 1U;
		list[index].type = members[index];
	}
	made = 0;
	status = wgsl_type_struct(types, name, list, count, &made, &at, &why);
	check(status == 0, "struct: %d %s", status, status == EINVAL ? why : "");
	return made;
}

/*
 * A two-member result structure of abstract members, which the table's maker
 * does not take: it is made of concrete members of the same shapes, and the
 * members are then set to the abstract ones.
 */
static uint32_t
made_result(
	struct wgsl_types *types,
	uint32_t name,
	uint32_t first,
	uint32_t second,
	uint32_t concrete_first,
	uint32_t concrete_second)
{
	struct wgsl_member *members;
	uint32_t concrete[2];
	uint32_t made;

	concrete[0] = concrete_first;
	concrete[1] = concrete_second;
	made = made_struct(types, name, concrete, 2U);
	members = (struct wgsl_member *)types->members.items + wgsl_type_at(types, made)->members;
	members[0].type = first;
	members[1].type = second;
	return made;
}

/* The width of a type. */
static uint32_t
width_of(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type)
{
	uint32_t width;
	int status;

	width = 12345U;
	status = wgsl_value_width(values, types, type, &width);
	check(status == 0, "width: %d", status);
	return width;
}

/* A value that must be made. */
static uint32_t
made_value(
	struct wgsl_values *values,
	const struct wgsl_types *types,
	uint32_t type,
	const union wgsl_slot *slots)
{
	const char *why;
	uint32_t number;
	int status;

	number = 0;
	status = wgsl_value_make(values, types, type, slots, &number, &why);
	check(status == 0 && number != 0, "make: %d %s", status, status == EINVAL ? why : "");
	return number;
}

/* A part that must be made. */
static uint32_t
part_of(
	struct wgsl_values *values,
	struct wgsl_types *types,
	uint32_t number,
	uint32_t index)
{
	const char *why;
	uint32_t part;
	int status;

	part = 0;
	status = wgsl_value_part(values, types, number, index, &part, &why);
	check(status == 0 && part != 0, "part %u: %d", (unsigned)index, status);
	return part;
}

/* 1: the width of each kind of type. */
static void
test_widths(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	uint32_t members[3];
	uint32_t vec3;
	uint32_t mat32;
	uint32_t atomic;
	uint32_t type;
	uint32_t inner;
	const char *why;
	int status;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);

	check(width_of(&values, &types, KB) == 1U, "bool is one");
	check(width_of(&values, &types, KI) == 1U, "i32 is one");
	check(width_of(&values, &types, KU) == 1U, "u32 is one");
	check(width_of(&values, &types, KF) == 1U, "f32 is one");
	check(width_of(&values, &types, KH) == 1U, "f16 is one");
	check(width_of(&values, &types, KN) == 1U, "an abstract int is one");
	check(width_of(&values, &types, KX) == 1U, "an abstract float is one");
	vec3 = made_vector(&types, KF, 3U);
	check(width_of(&values, &types, vec3) == 3U, "vec3 is three");
	mat32 = made_matrix(&types, KF, 3U, 2U);
	check(width_of(&values, &types, mat32) == 6U, "mat3x2 is six");
	type = made_array(&types, vec3, WGSL_COUNT_FIXED, 4U);
	check(width_of(&values, &types, type) == 12U, "array<vec3,4> is twelve");
	members[0] = vec3;
	members[1] = KF;
	members[2] = made_matrix(&types, KF, 2U, 2U);
	type = made_struct(&types, 100U, members, 3U);
	check(width_of(&values, &types, type) == 8U, "a structure is the sum of its members");

	status = wgsl_type_atomic(&types, KI, &atomic, &why);
	check(status == 0, "atomic");
	check(width_of(&values, &types, atomic) == 0U, "an atomic has no value");
	type = made_array(&types, atomic, WGSL_COUNT_FIXED, 4U);
	check(width_of(&values, &types, type) == 0U, "an array of atomics has no value");
	members[0] = KF;
	members[1] = atomic;
	type = made_struct(&types, 101U, members, 2U);
	check(width_of(&values, &types, type) == 0U, "a structure with an atomic has no value");
	type = made_array(&types, KF, WGSL_COUNT_RUNTIME, 0U);
	check(width_of(&values, &types, type) == 0U, "a runtime array has no value");
	type = made_array(&types, KF, WGSL_COUNT_OVERRIDE, 7U);
	check(width_of(&values, &types, type) == 0U, "an override array has no value");
	check(width_of(&values, &types, WGSL_TYPE_SAMPLER) == 0U, "a sampler has no value");
	check(width_of(&values, &types, WGSL_TYPE_TEXTURE_EXTERNAL) == 0U, "a texture has no value");
	status = wgsl_type_view(&types, WGSL_TYPE_REFERENCE, WGSL_SPACE_FUNCTION, KF, WGSL_ACCESS_NONE, &type, &why);
	check(status == 0, "reference");
	check(width_of(&values, &types, type) == 0U, "a reference has no value");
	status = wgsl_type_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, KF, WGSL_ACCESS_NONE, &type, &why);
	check(status == 0, "pointer");
	check(width_of(&values, &types, type) == 0U, "a pointer has no value");

	/* 65536 times 65536 is past 2^32 - 1, where the width stays. */
	inner = made_array(&types, KN, WGSL_COUNT_FIXED, 65536U);
	type = made_array(&types, inner, WGSL_COUNT_FIXED, 65536U);
	check(width_of(&values, &types, type) == 0xffffffffU, "a huge array saturates");
	type = made_array(&types, type, WGSL_COUNT_FIXED, 3U);
	check(width_of(&values, &types, type) == 0xffffffffU, "a saturated array stays saturated");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("1: widths", &before);
}

/* 2 and 3: values made from slots, and values that are all zero. */
static void
test_make_and_zero(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	union wgsl_slot slots[4];
	union wgsl_slot got;
	const char *why;
	uint32_t vec4;
	uint32_t number;
	uint32_t index;
	int status;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);
	vec4 = made_vector(&types, KF, 4U);
	for (index = 0; index < 4U; index++)
		slots[index] = number_slot(1.5 + (double)index);
	number = made_value(&values, &types, vec4, slots);
	check(number == 1U, "the first value is number 1");
	check(wgsl_value_at(&values, number)->type == vec4, "a value has its type");
	for (index = 0; index < 4U; index++) {
		got = wgsl_value_slot(&values, number, index);
		check(got.number == 1.5 + (double)index, "slot %u", (unsigned)index);
	}

	status = wgsl_value_zero(&values, &types, vec4, &number);
	check(status == 0 && number == 2U, "a zero value is made");
	check(wgsl_value_at(&values, number)->first == WGSL_VALUE_ZERO, "it has no slots");
	check(values.slots.count == 4U, "the zero value took no slot");
	for (index = 0; index < 4U; index++) {
		got = wgsl_value_slot(&values, number, index);
		check(got.integer == 0 && !signbit(got.number), "a zero slot reads +0");
	}

	/* A type without a value is refused. */
	status = wgsl_value_make(&values, &types, WGSL_TYPE_SAMPLER, slots, &number, &why);
	check(status == EINVAL, "a sampler has no value to make");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("2 and 3: values made and zero", &before);
}

/* 4: the parts of values. */
static void
test_parts(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	union wgsl_slot slots[384];
	uint32_t members[2];
	uint32_t vec3i;
	uint32_t inner;
	uint32_t outer;
	uint32_t structure;
	uint32_t mat;
	uint32_t number;
	uint32_t part;
	uint32_t row;
	uint32_t index;
	size_t taken;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);

	/* array<array<vec3<i32>,4>,8>: 96 slots holding their own index. */
	vec3i = made_vector(&types, KI, 3U);
	inner = made_array(&types, vec3i, WGSL_COUNT_FIXED, 4U);
	outer = made_array(&types, inner, WGSL_COUNT_FIXED, 8U);
	for (index = 0; index < 96U; index++)
		slots[index] = integer_slot(index);
	number = made_value(&values, &types, outer, slots);
	taken = values.slots.count;
	row = part_of(&values, &types, number, 5U);
	check(wgsl_value_at(&values, row)->type == inner, "an element of the outer array");
	part = part_of(&values, &types, row, 2U);
	check(wgsl_value_at(&values, part)->type == vec3i, "an element of the inner array");
	check(wgsl_value_slot(&values, part, 0U).integer == 5 * 12 + 2 * 3, "its first scalar");
	part = part_of(&values, &types, part, 2U);
	check(wgsl_value_at(&values, part)->type == KI, "a component of the vector");
	check(wgsl_value_slot(&values, part, 0U).integer == 5 * 12 + 2 * 3 + 2, "the component");
	check(values.slots.count == taken, "parts took no slots");

	/* The members of a structure. */
	members[0] = vec3i;
	members[1] = KF;
	structure = made_struct(&types, 200U, members, 2U);
	for (index = 0; index < 3U; index++)
		slots[index] = integer_slot(10 + index);
	slots[3] = number_slot(2.5);
	number = made_value(&values, &types, structure, slots);
	part = part_of(&values, &types, number, 1U);
	check(wgsl_value_at(&values, part)->type == KF, "the second member");
	check(wgsl_value_slot(&values, part, 0U).number == 2.5, "its value");
	part = part_of(&values, &types, number, 0U);
	check(wgsl_value_slot(&values, part, 2U).integer == 12, "the first member");

	/* A column of a matrix is a vector of its rows, made when the table has none. */
	mat = made_matrix(&types, KF, 3U, 4U);
	for (index = 0; index < 12U; index++)
		slots[index] = number_slot(index);
	number = made_value(&values, &types, mat, slots);
	part = part_of(&values, &types, number, 2U);
	check(wgsl_value_at(&values, part)->type == made_vector(&types, KF, 4U), "a column is a vec4");
	check(wgsl_value_slot(&values, part, 1U).number == 9.0, "a scalar of the column");

	/* A part of a zero value is a zero value. */
	check(wgsl_value_zero(&values, &types, outer, &number) == 0, "zero");
	part = part_of(&values, &types, number, 7U);
	check(wgsl_value_at(&values, part)->first == WGSL_VALUE_ZERO, "a part of zero is zero");
	part = part_of(&values, &types, part, 3U);
	part = part_of(&values, &types, part, 1U);
	check(wgsl_value_at(&values, part)->first == WGSL_VALUE_ZERO && wgsl_value_slot(&values, part, 0U).integer == 0, "and its parts");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("4: parts", &before);
}

/* Values made of parts. */
static void
test_join(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	union wgsl_slot slots[4];
	uint32_t parts[4];
	uint32_t members[2];
	uint32_t vec2;
	uint32_t vec4;
	uint32_t structure;
	uint32_t number;
	const char *why;
	size_t taken;
	int status;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);
	vec2 = made_vector(&types, KF, 2U);
	vec4 = made_vector(&types, KF, 4U);
	slots[0] = number_slot(1.0);
	slots[1] = number_slot(2.0);
	parts[0] = made_value(&values, &types, vec2, slots);
	check(wgsl_value_zero(&values, &types, vec2, &parts[1]) == 0, "zero");
	status = wgsl_value_join(&values, &types, vec4, parts, 2U, &number, &why);
	check(status == 0, "join: %d", status);
	check(wgsl_value_slot(&values, number, 0U).number == 1.0 &&
	      wgsl_value_slot(&values, number, 1U).number == 2.0 &&
	      wgsl_value_slot(&values, number, 2U).number == 0.0 &&
	      wgsl_value_slot(&values, number, 3U).number == 0.0, "the joined scalars");
	check(wgsl_value_at(&values, number)->type == vec4, "the joined type");

	/* All parts zero: the whole is zero and takes no slot. */
	check(wgsl_value_zero(&values, &types, vec2, &parts[0]) == 0, "zero");
	parts[1] = parts[0];
	taken = values.slots.count;
	status = wgsl_value_join(&values, &types, vec4, parts, 2U, &number, &why);
	check(status == 0 && wgsl_value_at(&values, number)->first == WGSL_VALUE_ZERO, "zero parts give zero");
	check(values.slots.count == taken, "and no slot");

	/* Parts of two sorts make a structure. */
	members[0] = vec2;
	members[1] = KI;
	structure = made_struct(&types, 300U, members, 2U);
	slots[0] = number_slot(3.0);
	slots[1] = number_slot(4.0);
	parts[0] = made_value(&values, &types, vec2, slots);
	slots[0] = integer_slot(-9);
	parts[1] = made_value(&values, &types, KI, slots);
	status = wgsl_value_join(&values, &types, structure, parts, 2U, &number, &why);
	check(status == 0, "join: %d", status);
	check(wgsl_value_slot(&values, number, 1U).number == 4.0 && wgsl_value_slot(&values, number, 2U).integer == -9, "the members");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("join", &before);
}

/* 5: which automatic conversions exist. */
static void
test_converts(void)
{
	static int before;
	struct wgsl_types types;
	uint32_t members[2];
	uint32_t vx2;
	uint32_t vn2;
	uint32_t vf2;
	uint32_t vf3;
	uint32_t vi2;
	uint32_t from;
	uint32_t to;
	uint32_t an;
	uint32_t af;
	uint32_t ai;
	uint32_t frexp_abstract;
	uint32_t frexp_concrete;
	uint32_t modf_abstract;
	uint32_t modf_concrete;
	uint32_t user;
	/* The wanted answers for the 7 scalar kinds, from (row) to (column): bool i32 u32 f32 f16 AI AF. */
	static const int wanted[7][7] = {
		{1, 0, 0, 0, 0, 0, 0},
		{0, 1, 0, 0, 0, 0, 0},
		{0, 0, 1, 0, 0, 0, 0},
		{0, 0, 0, 1, 0, 0, 0},
		{0, 0, 0, 0, 1, 0, 0},
		{0, 1, 1, 1, 1, 1, 1},
		{0, 0, 0, 1, 1, 0, 1}
	};
	int row;
	int column;

	before = failures;
	wgsl_types_init(&types);
	for (row = 0; row < 7; row++) {
		for (column = 0; column < 7; column++) {
			from = KB + (uint32_t)row;
			to = KB + (uint32_t)column;
			check(wgsl_type_converts(&types, from, to) == wanted[row][column], "converts %d to %d", row, column);
		}
	}

	vn2 = made_vector(&types, KN, 2U);
	vx2 = made_vector(&types, KX, 2U);
	vf2 = made_vector(&types, KF, 2U);
	vf3 = made_vector(&types, KF, 3U);
	vi2 = made_vector(&types, KI, 2U);
	check(wgsl_type_converts(&types, vn2, vf2) == 1, "vector of abstract ints to f32");
	check(wgsl_type_converts(&types, vn2, vi2) == 1, "vector of abstract ints to i32");
	check(wgsl_type_converts(&types, vx2, vi2) == 0, "vector of abstract floats not to i32");
	check(wgsl_type_converts(&types, vn2, vf3) == 0, "another size");
	check(wgsl_type_converts(&types, vn2, KF) == 0, "a vector is not a scalar");
	check(wgsl_type_converts(&types, KN, vf2) == 0, "a scalar is not a vector");
	from = made_matrix(&types, KX, 2U, 3U);
	to = made_matrix(&types, KF, 2U, 3U);
	check(wgsl_type_converts(&types, from, to) == 1, "matrix");
	check(wgsl_type_converts(&types, from, made_matrix(&types, KF, 3U, 2U)) == 0, "another shape");
	an = made_array(&types, KN, WGSL_COUNT_FIXED, 3U);
	af = made_array(&types, KF, WGSL_COUNT_FIXED, 3U);
	ai = made_array(&types, KI, WGSL_COUNT_FIXED, 3U);
	check(wgsl_type_converts(&types, an, af) == 1, "array");
	check(wgsl_type_converts(&types, af, ai) == 0, "concrete arrays do not convert");
	check(wgsl_type_converts(&types, an, made_array(&types, KF, WGSL_COUNT_FIXED, 4U)) == 0, "another count");
	check(wgsl_type_converts(&types, made_array(&types, an, WGSL_COUNT_FIXED, 2U), made_array(&types, af, WGSL_COUNT_FIXED, 2U)) == 1, "array of arrays");

	frexp_concrete = made_struct(&types, 0x80000001U, (uint32_t[]){KF, KI}, 2U);
	frexp_abstract = made_result(&types, 0x80000002U, KX, KN, KF, KI);
	modf_concrete = made_struct(&types, 0x80000003U, (uint32_t[]){KF, KF}, 2U);
	modf_abstract = made_result(&types, 0x80000004U, KX, KX, KF, KF);
	check(wgsl_type_converts(&types, frexp_abstract, frexp_concrete) == 1, "a frexp result");
	check(wgsl_type_converts(&types, modf_abstract, modf_concrete) == 1, "a modf result");
	check(wgsl_type_converts(&types, frexp_abstract, modf_concrete) == 0, "frexp is not modf");
	check(wgsl_type_converts(&types, modf_abstract, frexp_concrete) == 0, "modf is not frexp");
	check(wgsl_type_converts(&types, frexp_concrete, modf_concrete) == 0, "concrete results do not convert");

	/* A structure of the shader's own does not convert, whatever its members. */
	members[0] = KF;
	members[1] = KI;
	user = made_struct(&types, 500U, members, 2U);
	check(wgsl_type_converts(&types, frexp_abstract, user) == 0, "a result is not a shader's structure");
	check(wgsl_type_converts(&types, user, frexp_concrete) == 0, "a shader's structure is not a result");

	wgsl_types_release(&types);
	section("5: automatic conversions that exist", &before);
}

/* 6: values converted. */
static void
test_convert_values(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	union wgsl_slot slots[8];
	uint32_t vn3;
	uint32_t vf3;
	uint32_t vi3;
	uint32_t an;
	uint32_t af;
	uint32_t from;
	uint32_t to;
	uint32_t number;
	uint32_t made;
	const char *why;
	size_t values_before;
	size_t slots_before;
	int status;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);
	vn3 = made_vector(&types, KN, 3U);
	vf3 = made_vector(&types, KF, 3U);
	vi3 = made_vector(&types, KI, 3U);
	slots[0] = integer_slot(1);
	slots[1] = integer_slot(16777217);
	slots[2] = integer_slot(-2);
	number = made_value(&values, &types, vn3, slots);
	status = wgsl_value_convert(&values, &types, number, vf3, &made, &why);
	check(status == 0, "convert: %d", status);
	check(wgsl_value_slot(&values, made, 1U).number == 16777216.0 && wgsl_value_slot(&values, made, 2U).number == -2.0, "vector to f32");
	check(wgsl_value_at(&values, made)->type == vf3, "its type");

	status = wgsl_value_convert(&values, &types, number, vn3, &made, &why);
	check(status == 0 && made == number, "the same type is the same value");
	status = wgsl_value_convert(&values, &types, number, vi3, &made, &why);
	check(status == 0 && wgsl_value_slot(&values, made, 1U).integer == 16777217, "vector to i32");

	/* A value that does not fit leaves the table as it was. */
	slots[1] = integer_slot(3000000000LL);
	number = made_value(&values, &types, vn3, slots);
	values_before = values.values.count;
	slots_before = values.slots.count;
	status = wgsl_value_convert(&values, &types, number, vi3, &made, &why);
	check_refused("convert out of range", status, why, NOT_I32);
	check(values.values.count == values_before && values.slots.count == slots_before, "the table is unchanged");
	status = wgsl_value_convert(&values, &types, number, KF, &made, &why);
	check_refused("convert to another shape", status, why, NOT_TYPE);

	/* A zero value converts to a zero value. */
	check(wgsl_value_zero(&values, &types, vn3, &number) == 0, "zero");
	slots_before = values.slots.count;
	status = wgsl_value_convert(&values, &types, number, vf3, &made, &why);
	check(status == 0 && wgsl_value_at(&values, made)->first == WGSL_VALUE_ZERO && values.slots.count == slots_before, "zero converts to zero");

	/* Arrays. */
	an = made_array(&types, vn3, WGSL_COUNT_FIXED, 2U);
	af = made_array(&types, vf3, WGSL_COUNT_FIXED, 2U);
	slots[0] = integer_slot(1);
	slots[1] = integer_slot(2);
	slots[2] = integer_slot(3);
	slots[3] = integer_slot(4);
	slots[4] = integer_slot(5);
	slots[5] = integer_slot(6);
	number = made_value(&values, &types, an, slots);
	status = wgsl_value_convert(&values, &types, number, af, &made, &why);
	check(status == 0 && wgsl_value_slot(&values, made, 5U).number == 6.0, "array");

	/* The abstract results of frexp and modf go member by member. */
	from = made_result(&types, 0x80000002U, made_vector(&types, KX, 2U), made_vector(&types, KN, 2U), made_vector(&types, KF, 2U), made_vector(&types, KI, 2U));
	to = made_struct(&types, 0x80000001U, (uint32_t[]){made_vector(&types, KF, 2U), made_vector(&types, KI, 2U)}, 2U);
	slots[0] = number_slot(0.5);
	slots[1] = number_slot(0.75);
	slots[2] = integer_slot(1);
	slots[3] = integer_slot(-3);
	number = made_value(&values, &types, from, slots);
	status = wgsl_value_convert(&values, &types, number, to, &made, &why);
	check(status == 0, "frexp result: %d", status);
	check(wgsl_value_slot(&values, made, 0U).number == 0.5 &&
	      wgsl_value_slot(&values, made, 1U).number == 0.75 &&
	      wgsl_value_slot(&values, made, 2U).integer == 1 &&
	      wgsl_value_slot(&values, made, 3U).integer == -3, "its members");
	from = made_array(&types, from, WGSL_COUNT_FIXED, 2U);
	to = made_array(&types, to, WGSL_COUNT_FIXED, 2U);
	slots[4] = number_slot(0.625);
	slots[5] = number_slot(0.5);
	slots[6] = integer_slot(7);
	slots[7] = integer_slot(8);
	number = made_value(&values, &types, from, slots);
	status = wgsl_value_convert(&values, &types, number, to, &made, &why);
	check(status == 0 && wgsl_value_slot(&values, made, 4U).number == 0.625 && wgsl_value_slot(&values, made, 7U).integer == 8, "array of frexp results");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("6: values converted", &before);
}

/* The automatic conversion of one scalar. */
static void
test_automatic_scalars(void)
{
	static int before;
	static const struct cast_row rows[] = {
		{KN, 0, 2147483647LL, KI, NULL, 2147483647},
		{KN, 0, -2147483648LL, KI, NULL, -2147483648.0},
		{KN, 0, 2147483648LL, KI, NOT_I32, 0},
		{KN, 0, -2147483649LL, KI, NOT_I32, 0},
		{KN, 0, 4294967295LL, KU, NULL, 4294967295.0},
		{KN, 0, 4294967296LL, KU, NOT_U32, 0},
		{KN, 0, -1, KU, NOT_U32, 0},
		{KN, 0, 16777217, KF, NULL, 16777216.0},
		{KN, 0, 16777219, KF, NULL, 16777220.0},
		{KN, 0, 9223372036854775807LL, KF, NULL, 9223372036854775808.0},
		{KN, 0, 65504, KH, NULL, 65504},
		{KN, 0, 65505, KH, NOT_F16, 0},
		{KN, 0, 3, KX, NULL, 3.0},
		{KX, 1.5, 0, KF, NULL, 1.5},
		{KX, 1e39, 0, KF, NOT_F32, 0},
		{KX, 70000, 0, KH, NOT_F16, 0},
		{KX, 0.1, 0, KH, NULL, 0x1.998p-4},
		{KF, 2.5, 0, KF, NULL, 2.5},
		{KX, 1.0, 0, KI, NOT_TYPE, 0},
		{KI, 0, 1, KF, NOT_TYPE, 0},
		{KN, 0, 1, KB, NOT_TYPE, 0},
	};
	union wgsl_slot in;
	union wgsl_slot out;
	const char *why;
	size_t index;
	int status;

	before = failures;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		if (is_floating(rows[index].from))
			in = number_slot(rows[index].value);
		else
			in = integer_slot(rows[index].integer);
		status = wgsl_scalar_convert(rows[index].from, rows[index].to, in, &out, &why);
		if (rows[index].refusal != NULL) {
			check_refused("automatic", status, why, rows[index].refusal);
			continue;
		}
		check(status == 0, "automatic %u: %d", (unsigned)index, status);
		if (status == 0)
			check_slot("automatic", rows[index].to, out, rows[index].wanted);
	}
	section("6: scalar automatic conversions", &before);
}

/* The numbers of the roundings and the limits. */
static void
test_numbers(void)
{
	static int before;
	union wgsl_slot out;
	union wgsl_slot other;
	const char *why;
	int status;

	before = failures;

	status = wgsl_scalar_convert(KX, KF, number_slot(0.1), &out, &why);
	check(status == 0, "0.1");
	check_bits("0.1 to f32", out.number, 0x3dcccccdU);
	status = wgsl_scalar_binary(WGSL_TOKEN_PLUS, KF, number_slot((double)0.1f), number_slot((double)0.2f), &out, &why);
	check(status == 0, "0.1f + 0.2f");
	check_bits("0.1f + 0.2f", out.number, 0x3e99999aU);
	status = wgsl_scalar_binary(WGSL_TOKEN_SLASH, KF, number_slot(2.0), number_slot(3.0), &out, &why);
	check(status == 0, "2f / 3f");
	check_bits("2f / 3f", out.number, 0x3f2aaaabU);
	status = wgsl_scalar_convert(KX, KF, number_slot(1e-46), &out, &why);
	check(status == 0 && out.number == 0.0, "1e-46");
	status = wgsl_scalar_convert(KX, KF, number_slot(1e-45), &out, &why);
	check(status == 0, "1e-45");
	check_bits("1e-45 to f32", out.number, 0x00000001U);
	status = wgsl_scalar_convert(KX, KF, number_slot(0x1.fffffefp127), &out, &why);
	check(status == 0 && out.number == 0x1.fffffep127, "0x1.fffffefp127 rounds to the largest");
	status = wgsl_scalar_convert(KX, KF, number_slot(0x1.ffffffp127), &out, &why);
	check_refused("0x1.ffffffp127", status, why, NOT_F32);
	status = wgsl_scalar_round(KF, INFINITY, &out, &why);
	check_refused("infinity to f32", status, why, NOT_F32);
	status = wgsl_scalar_round(KF, NAN, &out, &why);
	check_refused("nan to f32", status, why, NOT_FINITE);
	status = wgsl_scalar_round(KX, INFINITY, &out, &why);
	check_refused("abstract infinity", status, why, NOT_FINITE);
	status = wgsl_scalar_round(KX, 1e300, &out, &why);
	check(status == 0 && out.number == 1e300, "an abstract float keeps its double");

	/* A f32 subnormal stays. */
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KF, number_slot(0x1p-126), number_slot(0.5), &out, &why);
	check(status == 0 && out.number == 0x1p-127, "a subnormal stays");

	status = wgsl_scalar_binary(WGSL_TOKEN_PLUS, KN, integer_slot(INT64_MAX), integer_slot(1), &out, &why);
	check_refused("max + 1", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_MINUS, KN, integer_slot(INT64_MIN), integer_slot(1), &out, &why);
	check_refused("min - 1", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KN, integer_slot(INT64_MIN), integer_slot(-1), &out, &why);
	check_refused("min * -1", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KN, integer_slot(4294967296LL), integer_slot(4294967296LL), &out, &why);
	check_refused("2^32 * 2^32", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KN, integer_slot(-3037000500LL), integer_slot(3037000500LL), &out, &why);
	check_refused("large product of signs", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KN, integer_slot(-4294967296LL), integer_slot(2147483648LL), &out, &why);
	check(status == 0 && out.integer == INT64_MIN, "the product that is exactly the minimum");
	status = wgsl_scalar_binary(WGSL_TOKEN_SLASH, KN, integer_slot(INT64_MIN), integer_slot(-1), &out, &why);
	check_refused("min / -1", status, why, NOT_64);
	status = wgsl_scalar_binary(WGSL_TOKEN_PERCENT, KN, integer_slot(INT64_MIN), integer_slot(-1), &out, &why);
	check_refused("min % -1", status, why, NOT_64);
	status = wgsl_scalar_unary(WGSL_TOKEN_MINUS, KN, integer_slot(INT64_MIN), &out, &why);
	check(status == 0 && out.integer == INT64_MIN, "-min is the smallest integer itself");

	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KN, integer_slot(1), integer_slot(62), &out, &why);
	check(status == 0 && out.integer == 4611686018427387904LL, "1 << 62");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KN, integer_slot(1), integer_slot(63), &out, &why);
	check_refused("1 << 63", status, why, SHIFT_LOSES);
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KN, integer_slot(-1), integer_slot(63), &out, &why);
	check(status == 0 && out.integer == INT64_MIN, "-1 << 63");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KN, integer_slot(0), integer_slot(1000), &out, &why);
	check(status == 0 && out.integer == 0, "0 << 1000");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KN, integer_slot(1), integer_slot(64), &out, &why);
	check_refused("1 << 64", status, why, SHIFT_LOSES);
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_RIGHT, KN, integer_slot(-5), integer_slot(1000), &out, &why);
	check(status == 0 && out.integer == -1, "-5 >> 1000");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_RIGHT, KN, integer_slot(5), integer_slot(64), &out, &why);
	check(status == 0 && out.integer == 0, "5 >> 64");

	/* The examples of the hints. */
	status = wgsl_scalar_binary(WGSL_TOKEN_PERCENT, KF, number_slot(-7.5), number_slot(2.0), &out, &why);
	check(status == 0 && out.number == -1.5, "-7.5 %% 2");
	status = wgsl_scalar_binary(WGSL_TOKEN_EQUAL, KF, number_slot(0.0), number_slot(-0.0), &out, &why);
	check(status == 0 && out.integer == 1, "0 == -0");
	status = wgsl_scalar_cast(KF, KB, number_slot(-0.0), &out, &why);
	check(status == 0 && out.integer == 0, "bool(-0.0) is false");
	status = wgsl_scalar_unary(WGSL_TOKEN_MINUS, KF, number_slot(0.0), &out, &why);
	check(status == 0 && signbit(out.number), "-0.0 stays");
	status = wgsl_scalar_binary(WGSL_TOKEN_STAR, KI, integer_slot(-2147483648LL), integer_slot(-1), &out, &why);
	check(status == 0 && out.integer == -2147483648LL, "min * -1 wraps");
	status = wgsl_scalar_binary(WGSL_TOKEN_PLUS, KI, integer_slot(2147483647), integer_slot(1), &out, &why);
	check(status == 0 && out.integer == -2147483648LL, "max + 1 wraps");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KI, integer_slot(-1), integer_slot(1), &out, &why);
	check(status == 0 && out.integer == -2, "-1 << 1");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KI, integer_slot(1), integer_slot(31), &out, &why);
	check_refused("1 << 31 i32", status, why, SHIFT_LOSES);
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KI, integer_slot(1), integer_slot(30), &out, &why);
	check(status == 0 && out.integer == 1073741824, "1 << 30 i32");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KU, integer_slot(1), integer_slot(31), &other, &why);
	check(status == 0 && other.integer == 2147483648LL, "1u << 31u");
	status = wgsl_scalar_binary(WGSL_TOKEN_SHIFT_LEFT, KI, integer_slot(0), integer_slot(40), &out, &why);
	check_refused("0 << 40 i32", status, why, SHIFT_WIDE);

	/* binary16. */
	{
		static const struct {
			double value;
			uint32_t bits;
		} halves[] = {
			{0.1, 0x2e66U}, {1.0 / 3.0, 0x3555U}, {-0.1, 0xae66U}, {65504.0, 0x7bffU},
			{6e-8, 0x0001U}, {2.9e-8, 0x0000U}, {0.0, 0x0000U}, {-0.0, 0x8000U}, {1.0, 0x3c00U},
		};
		size_t index;
		double rounded;

		for (index = 0; index < sizeof(halves) / sizeof(halves[0]); index++) {
			status = wgsl_half_round(halves[index].value, &rounded);
			check(status == 0, "half %a refused", halves[index].value);
			check(wgsl_half_bits(rounded) == halves[index].bits, "half %a: 0x%04x", halves[index].value, (unsigned)wgsl_half_bits(rounded));
		}
		status = wgsl_half_round(65504.5, &rounded);
		check(status != 0, "65504.5 refused");
		status = wgsl_half_round(65519.9, &rounded);
		check(status != 0, "65519.9 refused");
		status = wgsl_half_round(-65505.0, &rounded);
		check(status != 0, "-65505 refused");
		status = wgsl_half_round(INFINITY, &rounded);
		check(status != 0, "infinity refused");
		status = wgsl_half_round(NAN, &rounded);
		check(status != 0, "nan refused");
		status = wgsl_scalar_round(KH, 65519.9, &out, &why);
		check_refused("f16 out of range", status, why, NOT_F16);
		status = wgsl_scalar_round(KH, 0.1, &out, &why);
		check(status == 0 && out.number == 0x1.998p-4, "f16 0.1");
	}

	section("numbers and limits", &before);
}

/* 7: the explicit conversions of every source kind to every target. */
static void
test_casts(void)
{
	static int before;
	/* The source (kind, value for floating or integer for the rest), the target, the refusal or the value. */
	static const struct cast_row rows[] = {
		{KB, 0, 0, KB, NULL, 0}, {KB, 0, 0, KI, NULL, 0}, {KB, 0, 0, KU, NULL, 0}, {KB, 0, 0, KF, NULL, 0.0}, {KB, 0, 0, KH, NULL, 0.0},
		{KB, 0, 1, KB, NULL, 1}, {KB, 0, 1, KI, NULL, 1}, {KB, 0, 1, KU, NULL, 1}, {KB, 0, 1, KF, NULL, 1.0}, {KB, 0, 1, KH, NULL, 1.0},

		{KI, 0, 0, KB, NULL, 0}, {KI, 0, 0, KI, NULL, 0}, {KI, 0, 0, KU, NULL, 0}, {KI, 0, 0, KF, NULL, 0.0}, {KI, 0, 0, KH, NULL, 0.0},
		{KI, 0, 1, KB, NULL, 1}, {KI, 0, 1, KI, NULL, 1}, {KI, 0, 1, KU, NULL, 1}, {KI, 0, 1, KF, NULL, 1.0}, {KI, 0, 1, KH, NULL, 1.0},
		{KI, 0, -1, KB, NULL, 1}, {KI, 0, -1, KI, NULL, -1}, {KI, 0, -1, KU, NULL, 4294967295.0}, {KI, 0, -1, KF, NULL, -1.0}, {KI, 0, -1, KH, NULL, -1.0},
		{KI, 0, -2147483648LL, KB, NULL, 1}, {KI, 0, -2147483648LL, KI, NULL, -2147483648.0}, {KI, 0, -2147483648LL, KU, NULL, 2147483648.0},
		{KI, 0, -2147483648LL, KF, NULL, -2147483648.0}, {KI, 0, -2147483648LL, KH, NOT_F16, 0},
		{KI, 0, 2147483647, KB, NULL, 1}, {KI, 0, 2147483647, KI, NULL, 2147483647}, {KI, 0, 2147483647, KU, NULL, 2147483647},
		{KI, 0, 2147483647, KF, NULL, 2147483648.0}, {KI, 0, 2147483647, KH, NOT_F16, 0},

		{KU, 0, 0, KB, NULL, 0}, {KU, 0, 0, KI, NULL, 0}, {KU, 0, 0, KU, NULL, 0}, {KU, 0, 0, KF, NULL, 0.0}, {KU, 0, 0, KH, NULL, 0.0},
		{KU, 0, 1, KB, NULL, 1}, {KU, 0, 1, KI, NULL, 1}, {KU, 0, 1, KU, NULL, 1}, {KU, 0, 1, KF, NULL, 1.0}, {KU, 0, 1, KH, NULL, 1.0},
		{KU, 0, 4294967295LL, KB, NULL, 1}, {KU, 0, 4294967295LL, KI, NULL, -1}, {KU, 0, 4294967295LL, KU, NULL, 4294967295.0},
		{KU, 0, 4294967295LL, KF, NULL, 4294967296.0}, {KU, 0, 4294967295LL, KH, NOT_F16, 0},

		{KF, 0.0, 0, KB, NULL, 0}, {KF, 0.0, 0, KI, NULL, 0}, {KF, 0.0, 0, KU, NULL, 0}, {KF, 0.0, 0, KF, NULL, 0.0}, {KF, 0.0, 0, KH, NULL, 0.0},
		{KF, 1.0, 0, KB, NULL, 1}, {KF, 1.0, 0, KI, NULL, 1}, {KF, 1.0, 0, KU, NULL, 1}, {KF, 1.0, 0, KF, NULL, 1.0}, {KF, 1.0, 0, KH, NULL, 1.0},
		{KF, -1.0, 0, KB, NULL, 1}, {KF, -1.0, 0, KI, NULL, -1}, {KF, -1.0, 0, KU, NULL, 0}, {KF, -1.0, 0, KF, NULL, -1.0}, {KF, -1.0, 0, KH, NULL, -1.0},
		{KF, 3.9f, 0, KU, NULL, 3}, {KF, -3.9f, 0, KI, NULL, -3},
		{KF, -FLT_MAX, 0, KB, NULL, 1}, {KF, -FLT_MAX, 0, KI, NULL, -2147483648.0}, {KF, -FLT_MAX, 0, KU, NULL, 0},
		{KF, -FLT_MAX, 0, KF, NULL, -FLT_MAX}, {KF, -FLT_MAX, 0, KH, NOT_F16, 0},
		{KF, FLT_MAX, 0, KB, NULL, 1}, {KF, FLT_MAX, 0, KI, NULL, 2147483520}, {KF, FLT_MAX, 0, KU, NULL, 4294967040.0},
		{KF, FLT_MAX, 0, KF, NULL, FLT_MAX}, {KF, FLT_MAX, 0, KH, NOT_F16, 0},
		{KF, 1e20f, 0, KB, NULL, 1}, {KF, 1e20f, 0, KI, NULL, 2147483520}, {KF, 1e20f, 0, KU, NULL, 4294967040.0},
		{KF, 1e20f, 0, KF, NULL, 1e20f}, {KF, 1e20f, 0, KH, NOT_F16, 0},
		{KF, -1e20f, 0, KB, NULL, 1}, {KF, -1e20f, 0, KI, NULL, -2147483648.0}, {KF, -1e20f, 0, KU, NULL, 0},
		{KF, -1e20f, 0, KF, NULL, -1e20f}, {KF, -1e20f, 0, KH, NOT_F16, 0},

		{KH, 0.0, 0, KB, NULL, 0}, {KH, 0.0, 0, KI, NULL, 0}, {KH, 0.0, 0, KU, NULL, 0}, {KH, 0.0, 0, KF, NULL, 0.0}, {KH, 0.0, 0, KH, NULL, 0.0},
		{KH, 1.0, 0, KB, NULL, 1}, {KH, 1.0, 0, KI, NULL, 1}, {KH, 1.0, 0, KU, NULL, 1}, {KH, 1.0, 0, KF, NULL, 1.0}, {KH, 1.0, 0, KH, NULL, 1.0},
		{KH, -1.0, 0, KB, NULL, 1}, {KH, -1.0, 0, KI, NULL, -1}, {KH, -1.0, 0, KU, NULL, 0}, {KH, -1.0, 0, KF, NULL, -1.0}, {KH, -1.0, 0, KH, NULL, -1.0},
		{KH, -65504.0, 0, KB, NULL, 1}, {KH, -65504.0, 0, KI, NULL, -65504}, {KH, -65504.0, 0, KU, NULL, 0},
		{KH, -65504.0, 0, KF, NULL, -65504.0}, {KH, -65504.0, 0, KH, NULL, -65504.0},
		{KH, 65504.0, 0, KB, NULL, 1}, {KH, 65504.0, 0, KI, NULL, 65504}, {KH, 65504.0, 0, KU, NULL, 65504},
		{KH, 65504.0, 0, KF, NULL, 65504.0}, {KH, 65504.0, 0, KH, NULL, 65504.0},

		{KN, 0, 0, KB, NULL, 0}, {KN, 0, 0, KI, NULL, 0}, {KN, 0, 0, KU, NULL, 0}, {KN, 0, 0, KF, NULL, 0.0}, {KN, 0, 0, KH, NULL, 0.0},
		{KN, 0, 1, KB, NULL, 1}, {KN, 0, 1, KI, NULL, 1}, {KN, 0, 1, KU, NULL, 1}, {KN, 0, 1, KF, NULL, 1.0}, {KN, 0, 1, KH, NULL, 1.0},
		{KN, 0, -1, KB, NULL, 1}, {KN, 0, -1, KI, NULL, -1}, {KN, 0, -1, KU, NOT_U32, 0}, {KN, 0, -1, KF, NULL, -1.0}, {KN, 0, -1, KH, NULL, -1.0},
		{KN, 0, INT64_MIN, KB, NULL, 1}, {KN, 0, INT64_MIN, KI, NOT_I32, 0}, {KN, 0, INT64_MIN, KU, NOT_U32, 0},
		{KN, 0, INT64_MIN, KF, NOT_I32, 0}, {KN, 0, INT64_MIN, KH, NOT_F16, 0},
		{KN, 0, INT64_MAX, KB, NULL, 1}, {KN, 0, INT64_MAX, KI, NOT_I32, 0}, {KN, 0, INT64_MAX, KU, NOT_U32, 0},
		{KN, 0, INT64_MAX, KF, NOT_I32, 0}, {KN, 0, INT64_MAX, KH, NOT_F16, 0},
		{KN, 0, 5000000000LL, KB, NULL, 1}, {KN, 0, 5000000000LL, KI, NOT_I32, 0}, {KN, 0, 5000000000LL, KU, NOT_U32, 0},
		{KN, 0, 5000000000LL, KF, NOT_I32, 0}, {KN, 0, 5000000000LL, KH, NOT_F16, 0},
		{KN, 0, 70000, KI, NULL, 70000}, {KN, 0, 70000, KU, NULL, 70000}, {KN, 0, 70000, KF, NULL, 70000.0}, {KN, 0, 70000, KH, NOT_F16, 0},
		{KN, 0, 16777217, KF, NULL, 16777216.0},

		{KX, 0.0, 0, KB, NULL, 0}, {KX, 0.0, 0, KI, NULL, 0}, {KX, 0.0, 0, KU, NULL, 0}, {KX, 0.0, 0, KF, NULL, 0.0}, {KX, 0.0, 0, KH, NULL, 0.0},
		{KX, 1.0, 0, KB, NULL, 1}, {KX, 1.0, 0, KI, NULL, 1}, {KX, 1.0, 0, KU, NULL, 1}, {KX, 1.0, 0, KF, NULL, 1.0}, {KX, 1.0, 0, KH, NULL, 1.0},
		{KX, -1.0, 0, KB, NULL, 1}, {KX, -1.0, 0, KI, NULL, -1}, {KX, -1.0, 0, KU, NULL, 0}, {KX, -1.0, 0, KF, NULL, -1.0}, {KX, -1.0, 0, KH, NULL, -1.0},
		{KX, -DBL_MAX, 0, KB, NULL, 1}, {KX, -DBL_MAX, 0, KI, NULL, -2147483648.0}, {KX, -DBL_MAX, 0, KU, NULL, 0},
		{KX, -DBL_MAX, 0, KF, NOT_F32, 0}, {KX, -DBL_MAX, 0, KH, NOT_F16, 0},
		{KX, DBL_MAX, 0, KB, NULL, 1}, {KX, DBL_MAX, 0, KI, NULL, 2147483647}, {KX, DBL_MAX, 0, KU, NULL, 4294967295.0},
		{KX, DBL_MAX, 0, KF, NOT_F32, 0}, {KX, DBL_MAX, 0, KH, NOT_F16, 0},
		{KX, 1e10, 0, KB, NULL, 1}, {KX, 1e10, 0, KI, NULL, 2147483647}, {KX, 1e10, 0, KU, NULL, 4294967295.0},
		{KX, 1e10, 0, KF, NULL, 1e10f}, {KX, 1e10, 0, KH, NOT_F16, 0},
		{KX, 2147483647.5, 0, KI, NULL, 2147483647}, {KX, 2147483647.5, 0, KU, NULL, 2147483647},
		{KX, 2147483647.5, 0, KF, NULL, 2147483648.0}, {KX, 2147483647.5, 0, KH, NOT_F16, 0},
	};
	union wgsl_slot in;
	union wgsl_slot out;
	const char *why;
	size_t index;
	int status;
	char label[64];

	before = failures;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		if (is_floating(rows[index].from))
			in = number_slot(rows[index].value);
		else
			in = integer_slot(rows[index].integer);
		snprintf(label, sizeof(label), "cast row %u (%u to %u)", (unsigned)index, (unsigned)rows[index].from, (unsigned)rows[index].to);
		status = wgsl_scalar_cast(rows[index].from, rows[index].to, in, &out, &why);
		if (rows[index].refusal != NULL) {
			check_refused(label, status, why, rows[index].refusal);
			continue;
		}
		check(status == 0, "%s: %d %s", label, status, status == EINVAL ? why : "");
		if (status == 0)
			check_slot(label, rows[index].to, out, rows[index].wanted);
	}
	printf("cast rows: %u\n", (unsigned)(sizeof(rows) / sizeof(rows[0])));
	section("7: explicit conversions", &before);
}

/* 8: the unary operators. */
static void
test_unary(void)
{
	static int before;
	static const struct unary_row rows[] = {
		{WGSL_TOKEN_MINUS, KI, 5, NULL, -5}, {WGSL_TOKEN_MINUS, KI, -7, NULL, 7}, {WGSL_TOKEN_MINUS, KI, 0, NULL, 0},
		{WGSL_TOKEN_MINUS, KI, -2147483648.0, NULL, -2147483648.0},
		{WGSL_TOKEN_MINUS, KN, 5, NULL, -5}, {WGSL_TOKEN_MINUS, KN, -5, NULL, 5}, {WGSL_TOKEN_MINUS, KN, 0, NULL, 0},
		{WGSL_TOKEN_MINUS, KF, 1.5, NULL, -1.5}, {WGSL_TOKEN_MINUS, KF, -2.0, NULL, 2.0}, {WGSL_TOKEN_MINUS, KF, 0.0, NULL, -0.0},
		{WGSL_TOKEN_MINUS, KH, 1.5, NULL, -1.5}, {WGSL_TOKEN_MINUS, KH, -2.0, NULL, 2.0}, {WGSL_TOKEN_MINUS, KH, 4.0, NULL, -4.0},
		{WGSL_TOKEN_MINUS, KX, 1.5, NULL, -1.5}, {WGSL_TOKEN_MINUS, KX, -1e300, NULL, 1e300}, {WGSL_TOKEN_MINUS, KX, 3.0, NULL, -3.0},
		{WGSL_TOKEN_TILDE, KI, 0, NULL, -1}, {WGSL_TOKEN_TILDE, KI, 5, NULL, -6}, {WGSL_TOKEN_TILDE, KI, -1, NULL, 0},
		{WGSL_TOKEN_TILDE, KU, 0, NULL, 4294967295.0}, {WGSL_TOKEN_TILDE, KU, 5, NULL, 4294967290.0}, {WGSL_TOKEN_TILDE, KU, 4294967295.0, NULL, 0},
		{WGSL_TOKEN_TILDE, KN, 0, NULL, -1}, {WGSL_TOKEN_TILDE, KN, 5, NULL, -6}, {WGSL_TOKEN_TILDE, KN, -1, NULL, 0},
		{WGSL_TOKEN_BANG, KB, 0, NULL, 1}, {WGSL_TOKEN_BANG, KB, 1, NULL, 0},
		{WGSL_TOKEN_BANG, KI, 0, NOT_OPERATOR, 0},
		{WGSL_TOKEN_MINUS, KU, 1, NOT_OPERATOR, 0},
		{WGSL_TOKEN_MINUS, KB, 1, NOT_OPERATOR, 0},
		{WGSL_TOKEN_TILDE, KF, 1.0, NOT_OPERATOR, 0},
	};
	union wgsl_slot out;
	const char *why;
	size_t index;
	int status;

	before = failures;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		status = wgsl_scalar_unary(rows[index].operator, rows[index].kind, kind_slot(rows[index].kind, rows[index].value), &out, &why);
		if (rows[index].refusal != NULL) {
			check_refused("unary", status, why, rows[index].refusal);
			continue;
		}
		check(status == 0, "unary row %u: %d", (unsigned)index, status);
		if (status == 0)
			check_slot("unary", rows[index].kind, out, rows[index].wanted);
	}
	section("8: unary operators", &before);
}

/* 9, 10 and 11: the binary operators of each kind. */
static void
test_binary(void)
{
	static int before;
	static const struct binary_row rows[] = {
		/* Arithmetic on i32. */
		{WGSL_TOKEN_PLUS, KI, 1, 2, NULL, 3}, {WGSL_TOKEN_PLUS, KI, -5, 3, NULL, -2}, {WGSL_TOKEN_PLUS, KI, 2147483647, 2, NULL, -2147483647.0},
		{WGSL_TOKEN_MINUS, KI, 1, 2, NULL, -1}, {WGSL_TOKEN_MINUS, KI, -5, -5, NULL, 0}, {WGSL_TOKEN_MINUS, KI, -2147483648.0, 1, NULL, 2147483647},
		{WGSL_TOKEN_STAR, KI, 6, 7, NULL, 42}, {WGSL_TOKEN_STAR, KI, -6, 7, NULL, -42}, {WGSL_TOKEN_STAR, KI, 65536, 65536, NULL, 0},
		{WGSL_TOKEN_SLASH, KI, 7, 2, NULL, 3}, {WGSL_TOKEN_SLASH, KI, -7, 2, NULL, -3}, {WGSL_TOKEN_SLASH, KI, 1, 0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_SLASH, KI, -2147483648.0, -1, NOT_I32, 0},
		{WGSL_TOKEN_PERCENT, KI, 7, 2, NULL, 1}, {WGSL_TOKEN_PERCENT, KI, -7, 2, NULL, -1}, {WGSL_TOKEN_PERCENT, KI, 7, -2, NULL, 1},
		{WGSL_TOKEN_PERCENT, KI, 7, 0, ZERO_DIVIDE, 0}, {WGSL_TOKEN_PERCENT, KI, -2147483648.0, -1, NOT_I32, 0},
		/* Arithmetic on u32. */
		{WGSL_TOKEN_PLUS, KU, 1, 2, NULL, 3}, {WGSL_TOKEN_PLUS, KU, 4294967295.0, 1, NULL, 0}, {WGSL_TOKEN_PLUS, KU, 4294967295.0, 3, NULL, 2},
		{WGSL_TOKEN_MINUS, KU, 5, 3, NULL, 2}, {WGSL_TOKEN_MINUS, KU, 0, 1, NULL, 4294967295.0}, {WGSL_TOKEN_MINUS, KU, 3, 5, NULL, 4294967294.0},
		{WGSL_TOKEN_STAR, KU, 6, 7, NULL, 42}, {WGSL_TOKEN_STAR, KU, 65536, 65536, NULL, 0}, {WGSL_TOKEN_STAR, KU, 4294967295.0, 4294967295.0, NULL, 1},
		{WGSL_TOKEN_SLASH, KU, 7, 2, NULL, 3}, {WGSL_TOKEN_SLASH, KU, 4294967295.0, 2, NULL, 2147483647}, {WGSL_TOKEN_SLASH, KU, 1, 0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_PERCENT, KU, 7, 2, NULL, 1}, {WGSL_TOKEN_PERCENT, KU, 4294967295.0, 10, NULL, 5}, {WGSL_TOKEN_PERCENT, KU, 1, 0, ZERO_DIVIDE, 0},
		/* Arithmetic on f32. */
		{WGSL_TOKEN_PLUS, KF, 1.5, 2.25, NULL, 3.75}, {WGSL_TOKEN_PLUS, KF, -1.0, 1.0, NULL, 0.0}, {WGSL_TOKEN_PLUS, KF, FLT_MAX, FLT_MAX, NOT_F32, 0},
		{WGSL_TOKEN_MINUS, KF, 5.0, 3.0, NULL, 2.0}, {WGSL_TOKEN_MINUS, KF, 1.0, 0.5, NULL, 0.5}, {WGSL_TOKEN_MINUS, KF, -FLT_MAX, FLT_MAX, NOT_F32, 0},
		{WGSL_TOKEN_STAR, KF, 1.5, 4.0, NULL, 6.0}, {WGSL_TOKEN_STAR, KF, -2.0, 0.0, NULL, -0.0}, {WGSL_TOKEN_STAR, KF, FLT_MAX, 2.0, NOT_F32, 0},
		{WGSL_TOKEN_SLASH, KF, 7.0, 2.0, NULL, 3.5}, {WGSL_TOKEN_SLASH, KF, -9.0, 3.0, NULL, -3.0}, {WGSL_TOKEN_SLASH, KF, 1.0, 0.0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_SLASH, KF, 1.0, -0.0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_PERCENT, KF, 7.5, 2.0, NULL, 1.5}, {WGSL_TOKEN_PERCENT, KF, -7.5, 2.0, NULL, -1.5}, {WGSL_TOKEN_PERCENT, KF, 6.0, 4.0, NULL, 2.0},
		{WGSL_TOKEN_PERCENT, KF, 1.0, 0.0, ZERO_DIVIDE, 0},
		/* Arithmetic on f16. */
		{WGSL_TOKEN_PLUS, KH, 1.5, 2.25, NULL, 3.75}, {WGSL_TOKEN_PLUS, KH, 1.0, 0x1p-12, NULL, 1.0}, {WGSL_TOKEN_PLUS, KH, 65504.0, 65504.0, NOT_F16, 0},
		{WGSL_TOKEN_MINUS, KH, 5.0, 3.0, NULL, 2.0}, {WGSL_TOKEN_MINUS, KH, 1.0, 0.5, NULL, 0.5}, {WGSL_TOKEN_MINUS, KH, -65504.0, 65504.0, NOT_F16, 0},
		{WGSL_TOKEN_STAR, KH, 1.5, 4.0, NULL, 6.0}, {WGSL_TOKEN_STAR, KH, 0x1.004p0, 0x1.004p0, NULL, 0x1.008p0}, {WGSL_TOKEN_STAR, KH, 1024.0, 1024.0, NOT_F16, 0},
		{WGSL_TOKEN_SLASH, KH, 7.0, 2.0, NULL, 3.5}, {WGSL_TOKEN_SLASH, KH, -9.0, 3.0, NULL, -3.0}, {WGSL_TOKEN_SLASH, KH, 1.0, 0.0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_PERCENT, KH, 7.5, 2.0, NULL, 1.5}, {WGSL_TOKEN_PERCENT, KH, -7.5, 2.0, NULL, -1.5}, {WGSL_TOKEN_PERCENT, KH, 6.0, 4.0, NULL, 2.0},
		/* Arithmetic on abstract ints. */
		{WGSL_TOKEN_PLUS, KN, 4294967296.0, 4294967296.0, NULL, 8589934592.0}, {WGSL_TOKEN_PLUS, KN, -5, 3, NULL, -2}, {WGSL_TOKEN_PLUS, KN, 1, 2, NULL, 3},
		{WGSL_TOKEN_MINUS, KN, 1, 2, NULL, -1}, {WGSL_TOKEN_MINUS, KN, -5, -8, NULL, 3}, {WGSL_TOKEN_MINUS, KN, 100, 1, NULL, 99},
		{WGSL_TOKEN_STAR, KN, 6, 7, NULL, 42}, {WGSL_TOKEN_STAR, KN, -6, 7, NULL, -42}, {WGSL_TOKEN_STAR, KN, 65536, 65536, NULL, 4294967296.0},
		{WGSL_TOKEN_SLASH, KN, 7, 2, NULL, 3}, {WGSL_TOKEN_SLASH, KN, -7, 2, NULL, -3}, {WGSL_TOKEN_SLASH, KN, 1, 0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_PERCENT, KN, 7, 2, NULL, 1}, {WGSL_TOKEN_PERCENT, KN, -7, 2, NULL, -1}, {WGSL_TOKEN_PERCENT, KN, 7, -2, NULL, 1},
		{WGSL_TOKEN_PERCENT, KN, 7, 0, ZERO_DIVIDE, 0},
		/* Arithmetic on abstract floats: the exact double. */
		{WGSL_TOKEN_PLUS, KX, 0.1, 0.2, NULL, 0x1.3333333333334p-2}, {WGSL_TOKEN_PLUS, KX, 1.5, 2.25, NULL, 3.75}, {WGSL_TOKEN_PLUS, KX, DBL_MAX, DBL_MAX, NOT_FINITE, 0},
		{WGSL_TOKEN_MINUS, KX, 5.0, 3.0, NULL, 2.0}, {WGSL_TOKEN_MINUS, KX, 1.0, 0.5, NULL, 0.5}, {WGSL_TOKEN_MINUS, KX, -DBL_MAX, DBL_MAX, NOT_FINITE, 0},
		{WGSL_TOKEN_STAR, KX, 1.5, 4.0, NULL, 6.0}, {WGSL_TOKEN_STAR, KX, -2.0, 3.0, NULL, -6.0}, {WGSL_TOKEN_STAR, KX, 1e200, 1e200, NOT_FINITE, 0},
		{WGSL_TOKEN_SLASH, KX, 7.0, 2.0, NULL, 3.5}, {WGSL_TOKEN_SLASH, KX, -9.0, 3.0, NULL, -3.0}, {WGSL_TOKEN_SLASH, KX, 1.0, 0.0, ZERO_DIVIDE, 0},
		{WGSL_TOKEN_PERCENT, KX, 7.5, 2.0, NULL, 1.5}, {WGSL_TOKEN_PERCENT, KX, -7.5, 2.0, NULL, -1.5}, {WGSL_TOKEN_PERCENT, KX, 1.0, 0.0, ZERO_DIVIDE, 0},

		/* Equality on every kind. */
		{WGSL_TOKEN_EQUAL, KB, 1, 1, NULL, 1}, {WGSL_TOKEN_EQUAL, KB, 1, 0, NULL, 0}, {WGSL_TOKEN_EQUAL, KB, 0, 0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KB, 1, 1, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KB, 1, 0, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KB, 0, 0, NULL, 0},
		{WGSL_TOKEN_EQUAL, KI, 1, 1, NULL, 1}, {WGSL_TOKEN_EQUAL, KI, -1, 1, NULL, 0}, {WGSL_TOKEN_EQUAL, KI, 0, 0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KI, 1, 1, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KI, -1, 1, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KI, 2, 3, NULL, 1},
		{WGSL_TOKEN_EQUAL, KU, 4294967295.0, 4294967295.0, NULL, 1}, {WGSL_TOKEN_EQUAL, KU, 1, 2, NULL, 0}, {WGSL_TOKEN_EQUAL, KU, 0, 0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KU, 1, 1, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KU, 1, 2, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KU, 3, 3, NULL, 0},
		{WGSL_TOKEN_EQUAL, KF, 1.5, 1.5, NULL, 1}, {WGSL_TOKEN_EQUAL, KF, 1.5, -1.5, NULL, 0}, {WGSL_TOKEN_EQUAL, KF, -0.0, 0.0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KF, 1.5, 1.5, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KF, 2.0, 3.0, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KF, -0.0, 0.0, NULL, 0},
		{WGSL_TOKEN_EQUAL, KH, 1.5, 1.5, NULL, 1}, {WGSL_TOKEN_EQUAL, KH, 1.5, 2.0, NULL, 0}, {WGSL_TOKEN_EQUAL, KH, 0.0, -0.0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KH, 1.5, 1.5, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KH, 1.5, 2.0, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KH, 2.0, 2.0, NULL, 0},
		{WGSL_TOKEN_EQUAL, KN, 1, 1, NULL, 1}, {WGSL_TOKEN_EQUAL, KN, -1, 1, NULL, 0}, {WGSL_TOKEN_EQUAL, KN, 0, 0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KN, 1, 1, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KN, -1, 1, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KN, 5, 5, NULL, 0},
		{WGSL_TOKEN_EQUAL, KX, 0.1, 0.1, NULL, 1}, {WGSL_TOKEN_EQUAL, KX, 0.1, 0.2, NULL, 0}, {WGSL_TOKEN_EQUAL, KX, 0.0, -0.0, NULL, 1},
		{WGSL_TOKEN_NOT_EQUAL, KX, 0.1, 0.1, NULL, 0}, {WGSL_TOKEN_NOT_EQUAL, KX, 0.1, 0.2, NULL, 1}, {WGSL_TOKEN_NOT_EQUAL, KX, 3.0, 3.0, NULL, 0},

		/* Order, on the numbers. */
		{WGSL_TOKEN_LESS, KI, -1, 1, NULL, 1}, {WGSL_TOKEN_LESS, KI, 1, 1, NULL, 0}, {WGSL_TOKEN_LESS, KI, 2, 1, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KI, -1, 1, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KI, 1, 1, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KI, 2, 1, NULL, 0},
		{WGSL_TOKEN_GREATER, KI, -1, 1, NULL, 0}, {WGSL_TOKEN_GREATER, KI, 1, 1, NULL, 0}, {WGSL_TOKEN_GREATER, KI, 2, 1, NULL, 1},
		{WGSL_TOKEN_GREATER_EQUAL, KI, -1, 1, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KI, 1, 1, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KI, 2, 1, NULL, 1},
		{WGSL_TOKEN_LESS, KU, 1, 4294967295.0, NULL, 1}, {WGSL_TOKEN_LESS, KU, 1, 1, NULL, 0}, {WGSL_TOKEN_LESS, KU, 4294967295.0, 1, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KU, 1, 1, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KU, 2, 1, NULL, 0}, {WGSL_TOKEN_LESS_EQUAL, KU, 1, 2, NULL, 1},
		{WGSL_TOKEN_GREATER, KU, 4294967295.0, 1, NULL, 1}, {WGSL_TOKEN_GREATER, KU, 1, 1, NULL, 0}, {WGSL_TOKEN_GREATER, KU, 1, 2, NULL, 0},
		{WGSL_TOKEN_GREATER_EQUAL, KU, 1, 1, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KU, 0, 1, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KU, 4294967295.0, 0, NULL, 1},
		{WGSL_TOKEN_LESS, KF, -1.5, 1.0, NULL, 1}, {WGSL_TOKEN_LESS, KF, 1.0, 1.0, NULL, 0}, {WGSL_TOKEN_LESS, KF, 2.0, 1.0, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KF, -0.0, 0.0, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KF, 2.0, 1.0, NULL, 0}, {WGSL_TOKEN_LESS_EQUAL, KF, 1.0, 2.0, NULL, 1},
		{WGSL_TOKEN_GREATER, KF, 2.0, 1.0, NULL, 1}, {WGSL_TOKEN_GREATER, KF, -0.0, 0.0, NULL, 0}, {WGSL_TOKEN_GREATER, KF, 1.0, 2.0, NULL, 0},
		{WGSL_TOKEN_GREATER_EQUAL, KF, 1.0, 1.0, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KF, 0.5, 1.0, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KF, 3.0, 1.0, NULL, 1},
		{WGSL_TOKEN_LESS, KH, 1.0, 2.0, NULL, 1}, {WGSL_TOKEN_LESS, KH, 2.0, 1.0, NULL, 0}, {WGSL_TOKEN_LESS, KH, 1.0, 1.0, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KH, 1.0, 1.0, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KH, 2.0, 1.0, NULL, 0}, {WGSL_TOKEN_LESS_EQUAL, KH, 1.0, 2.0, NULL, 1},
		{WGSL_TOKEN_GREATER, KH, 2.0, 1.0, NULL, 1}, {WGSL_TOKEN_GREATER, KH, 1.0, 2.0, NULL, 0}, {WGSL_TOKEN_GREATER, KH, 1.0, 1.0, NULL, 0},
		{WGSL_TOKEN_GREATER_EQUAL, KH, 1.0, 1.0, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KH, 1.0, 2.0, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KH, 2.0, 1.0, NULL, 1},
		{WGSL_TOKEN_LESS, KN, -1, 1, NULL, 1}, {WGSL_TOKEN_LESS, KN, 1, 1, NULL, 0}, {WGSL_TOKEN_LESS, KN, 4294967296.0, 1, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KN, 1, 1, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KN, 2, 1, NULL, 0}, {WGSL_TOKEN_LESS_EQUAL, KN, -2, 1, NULL, 1},
		{WGSL_TOKEN_GREATER, KN, 2, 1, NULL, 1}, {WGSL_TOKEN_GREATER, KN, -2, 1, NULL, 0}, {WGSL_TOKEN_GREATER, KN, 1, 1, NULL, 0},
		{WGSL_TOKEN_GREATER_EQUAL, KN, 1, 1, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KN, 0, 1, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KN, 4294967296.0, 1, NULL, 1},
		{WGSL_TOKEN_LESS, KX, -1e300, 1.0, NULL, 1}, {WGSL_TOKEN_LESS, KX, 1.0, 1.0, NULL, 0}, {WGSL_TOKEN_LESS, KX, 0.2, 0.1, NULL, 0},
		{WGSL_TOKEN_LESS_EQUAL, KX, 0.1, 0.1, NULL, 1}, {WGSL_TOKEN_LESS_EQUAL, KX, 0.2, 0.1, NULL, 0}, {WGSL_TOKEN_LESS_EQUAL, KX, 0.1, 0.2, NULL, 1},
		{WGSL_TOKEN_GREATER, KX, 0.2, 0.1, NULL, 1}, {WGSL_TOKEN_GREATER, KX, 0.1, 0.2, NULL, 0}, {WGSL_TOKEN_GREATER, KX, 0.1, 0.1, NULL, 0},
		{WGSL_TOKEN_GREATER_EQUAL, KX, 0.1, 0.1, NULL, 1}, {WGSL_TOKEN_GREATER_EQUAL, KX, 0.1, 0.2, NULL, 0}, {WGSL_TOKEN_GREATER_EQUAL, KX, 0.2, 0.1, NULL, 1},

		/* The bit operators: bool, i32, u32 and abstract ints. */
		{WGSL_TOKEN_AND, KB, 1, 1, NULL, 1}, {WGSL_TOKEN_AND, KB, 1, 0, NULL, 0}, {WGSL_TOKEN_AND, KB, 0, 0, NULL, 0},
		{WGSL_TOKEN_OR, KB, 1, 0, NULL, 1}, {WGSL_TOKEN_OR, KB, 0, 0, NULL, 0}, {WGSL_TOKEN_OR, KB, 1, 1, NULL, 1},
		{WGSL_TOKEN_CARET, KB, 1, 1, NULL, 0}, {WGSL_TOKEN_CARET, KB, 1, 0, NULL, 1}, {WGSL_TOKEN_CARET, KB, 0, 0, NULL, 0},
		{WGSL_TOKEN_AND_AND, KB, 1, 1, NULL, 1}, {WGSL_TOKEN_AND_AND, KB, 1, 0, NULL, 0}, {WGSL_TOKEN_AND_AND, KB, 0, 1, NULL, 0},
		{WGSL_TOKEN_OR_OR, KB, 0, 0, NULL, 0}, {WGSL_TOKEN_OR_OR, KB, 1, 0, NULL, 1}, {WGSL_TOKEN_OR_OR, KB, 0, 1, NULL, 1},
		{WGSL_TOKEN_AND, KI, 12, 10, NULL, 8}, {WGSL_TOKEN_AND, KI, -1, 5, NULL, 5}, {WGSL_TOKEN_AND, KI, -2147483648.0, -1, NULL, -2147483648.0},
		{WGSL_TOKEN_OR, KI, 12, 10, NULL, 14}, {WGSL_TOKEN_OR, KI, -1, 5, NULL, -1}, {WGSL_TOKEN_OR, KI, 0, 0, NULL, 0},
		{WGSL_TOKEN_CARET, KI, 12, 10, NULL, 6}, {WGSL_TOKEN_CARET, KI, -1, 5, NULL, -6}, {WGSL_TOKEN_CARET, KI, 7, 7, NULL, 0},
		{WGSL_TOKEN_AND, KU, 12, 10, NULL, 8}, {WGSL_TOKEN_AND, KU, 4294967295.0, 5, NULL, 5}, {WGSL_TOKEN_AND, KU, 0, 7, NULL, 0},
		{WGSL_TOKEN_OR, KU, 12, 10, NULL, 14}, {WGSL_TOKEN_OR, KU, 4294967295.0, 5, NULL, 4294967295.0}, {WGSL_TOKEN_OR, KU, 0, 0, NULL, 0},
		{WGSL_TOKEN_CARET, KU, 12, 10, NULL, 6}, {WGSL_TOKEN_CARET, KU, 4294967295.0, 5, NULL, 4294967290.0}, {WGSL_TOKEN_CARET, KU, 7, 7, NULL, 0},
		{WGSL_TOKEN_AND, KN, 12, 10, NULL, 8}, {WGSL_TOKEN_AND, KN, -1, 5, NULL, 5}, {WGSL_TOKEN_AND, KN, 4294967296.0, 4294967295.0, NULL, 0},
		{WGSL_TOKEN_OR, KN, 12, 10, NULL, 14}, {WGSL_TOKEN_OR, KN, -1, 5, NULL, -1}, {WGSL_TOKEN_OR, KN, 4294967296.0, 1, NULL, 4294967297.0},
		{WGSL_TOKEN_CARET, KN, 12, 10, NULL, 6}, {WGSL_TOKEN_CARET, KN, -1, 5, NULL, -6}, {WGSL_TOKEN_CARET, KN, 7, 7, NULL, 0},
	};
	union wgsl_slot out;
	const char *why;
	size_t index;
	uint32_t result_kind;
	int status;

	before = failures;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		status = wgsl_scalar_binary(rows[index].operator, rows[index].kind, kind_slot(rows[index].kind, rows[index].left),
					    kind_slot(rows[index].kind, rows[index].right), &out, &why);
		if (rows[index].refusal != NULL) {
			check_refused("binary", status, why, rows[index].refusal);
			continue;
		}
		check(status == 0, "binary row %u: %d %s", (unsigned)index, status, status == EINVAL ? why : "");
		result_kind = rows[index].kind;
		if (rows[index].operator == WGSL_TOKEN_EQUAL || rows[index].operator == WGSL_TOKEN_NOT_EQUAL ||
		    rows[index].operator == WGSL_TOKEN_LESS || rows[index].operator == WGSL_TOKEN_LESS_EQUAL ||
		    rows[index].operator == WGSL_TOKEN_GREATER || rows[index].operator == WGSL_TOKEN_GREATER_EQUAL)
			result_kind = KB;
		if (status == 0)
			check_slot("binary", result_kind, out, rows[index].wanted);
	}
	printf("binary rows: %u\n", (unsigned)(sizeof(rows) / sizeof(rows[0])));
	section("9, 10 and 11: binary operators", &before);
}

/* 12 and 13: the shifts. */
static void
test_shifts(void)
{
	static int before;
	static const struct binary_row rows[] = {
		{WGSL_TOKEN_SHIFT_LEFT, KI, 1, 0, NULL, 1}, {WGSL_TOKEN_SHIFT_LEFT, KI, 3, 4, NULL, 48}, {WGSL_TOKEN_SHIFT_LEFT, KI, -3, 4, NULL, -48},
		{WGSL_TOKEN_SHIFT_LEFT, KI, -1, 31, NULL, -2147483648.0}, {WGSL_TOKEN_SHIFT_LEFT, KI, -2, 31, SHIFT_LOSES, 0},
		{WGSL_TOKEN_SHIFT_LEFT, KI, 1073741824, 1, SHIFT_LOSES, 0}, {WGSL_TOKEN_SHIFT_LEFT, KI, -1073741824, 1, NULL, -2147483648.0},
		{WGSL_TOKEN_SHIFT_LEFT, KI, 1, 32, SHIFT_WIDE, 0}, {WGSL_TOKEN_SHIFT_LEFT, KI, 0, 4294967295.0, SHIFT_WIDE, 0},
		{WGSL_TOKEN_SHIFT_LEFT, KU, 1, 0, NULL, 1}, {WGSL_TOKEN_SHIFT_LEFT, KU, 3, 4, NULL, 48}, {WGSL_TOKEN_SHIFT_LEFT, KU, 2147483648.0, 0, NULL, 2147483648.0},
		{WGSL_TOKEN_SHIFT_LEFT, KU, 2147483648.0, 1, SHIFT_LOSES, 0}, {WGSL_TOKEN_SHIFT_LEFT, KU, 4294967295.0, 1, SHIFT_LOSES, 0},
		{WGSL_TOKEN_SHIFT_LEFT, KU, 0, 31, NULL, 0}, {WGSL_TOKEN_SHIFT_LEFT, KU, 1, 32, SHIFT_WIDE, 0},
		{WGSL_TOKEN_SHIFT_LEFT, KN, 3, 4, NULL, 48}, {WGSL_TOKEN_SHIFT_LEFT, KN, -3, 4, NULL, -48}, {WGSL_TOKEN_SHIFT_LEFT, KN, 1, 40, NULL, 1099511627776.0},
		{WGSL_TOKEN_SHIFT_RIGHT, KI, 48, 4, NULL, 3}, {WGSL_TOKEN_SHIFT_RIGHT, KI, -48, 4, NULL, -3}, {WGSL_TOKEN_SHIFT_RIGHT, KI, -1, 31, NULL, -1},
		{WGSL_TOKEN_SHIFT_RIGHT, KI, -7, 1, NULL, -4}, {WGSL_TOKEN_SHIFT_RIGHT, KI, 7, 1, NULL, 3}, {WGSL_TOKEN_SHIFT_RIGHT, KI, -2147483648.0, 31, NULL, -1},
		{WGSL_TOKEN_SHIFT_RIGHT, KI, 1, 32, SHIFT_WIDE, 0},
		{WGSL_TOKEN_SHIFT_RIGHT, KU, 48, 4, NULL, 3}, {WGSL_TOKEN_SHIFT_RIGHT, KU, 4294967295.0, 31, NULL, 1}, {WGSL_TOKEN_SHIFT_RIGHT, KU, 2147483648.0, 1, NULL, 1073741824},
		{WGSL_TOKEN_SHIFT_RIGHT, KU, 1, 32, SHIFT_WIDE, 0},
		{WGSL_TOKEN_SHIFT_RIGHT, KN, 48, 4, NULL, 3}, {WGSL_TOKEN_SHIFT_RIGHT, KN, -48, 4, NULL, -3}, {WGSL_TOKEN_SHIFT_RIGHT, KN, -5, 63, NULL, -1},
	};
	union wgsl_slot out;
	const char *why;
	size_t index;
	int status;

	before = failures;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		status = wgsl_scalar_binary(rows[index].operator, rows[index].kind, kind_slot(rows[index].kind, rows[index].left),
					    integer_slot((int64_t)rows[index].right), &out, &why);
		if (rows[index].refusal != NULL) {
			check_refused("shift", status, why, rows[index].refusal);
			continue;
		}
		check(status == 0, "shift row %u: %d %s", (unsigned)index, status, status == EINVAL ? why : "");
		if (status == 0)
			check_slot("shift", rows[index].kind, out, rows[index].wanted);
	}
	section("12 and 13: shifts", &before);
}

/* 14: the bits of 32-bit scalars. */
static void
test_bits(void)
{
	static int before;
	union wgsl_slot out;
	const char *why;
	int status;

	before = failures;
	check(wgsl_scalar_bits(KI, integer_slot(-1)) == 0xffffffffU, "-1 bits");
	check(wgsl_scalar_bits(KI, integer_slot(-2147483648LL)) == 0x80000000U, "min bits");
	check(wgsl_scalar_bits(KU, integer_slot(4294967295LL)) == 0xffffffffU, "u32 bits");
	check(wgsl_scalar_bits(KF, number_slot(1.0)) == 0x3f800000U, "1.0f bits");
	check(wgsl_scalar_bits(KF, number_slot(-0.0)) == 0x80000000U, "-0.0f bits");

	status = wgsl_scalar_from_bits(KI, 0xffffffffU, &out, &why);
	check(status == 0 && out.integer == -1, "i32 from all ones");
	status = wgsl_scalar_from_bits(KI, 0x80000000U, &out, &why);
	check(status == 0 && out.integer == -2147483648LL, "i32 from the sign bit");
	status = wgsl_scalar_from_bits(KU, 0xffffffffU, &out, &why);
	check(status == 0 && out.integer == 4294967295LL, "u32 from all ones");
	status = wgsl_scalar_from_bits(KF, 0x3f800000U, &out, &why);
	check(status == 0 && out.number == 1.0, "f32 from the bits of 1");
	status = wgsl_scalar_from_bits(KF, 0x00000001U, &out, &why);
	check(status == 0 && out.number == 0x1p-149, "the smallest subnormal stays");
	status = wgsl_scalar_from_bits(KF, 0x7f800000U, &out, &why);
	check_refused("infinity bits", status, why, NOT_FINITE);
	status = wgsl_scalar_from_bits(KF, 0x7fc00000U, &out, &why);
	check_refused("nan bits", status, why, NOT_FINITE);
	section("14: bits", &before);
}

/* A random 32-bit word. */
static uint32_t
random_word(void)
{
	static uint64_t state = 0x9e3779b97f4a7c15ULL;

	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return (uint32_t)(state >> 16);
}

/* A random finite float of any size. */
static float
random_float(void)
{
	uint32_t bits;
	float value;

	for (;;) {
		bits = random_word();
		if ((bits & 0x7f800000U) != 0x7f800000U)
			break;
	}
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* f32 arithmetic and the conversion of abstract ints against the C float. */
static void
test_rounding(void)
{
	static int before;
	static const enum wgsl_token_kind operators[4] = {WGSL_TOKEN_PLUS, WGSL_TOKEN_MINUS, WGSL_TOKEN_STAR, WGSL_TOKEN_SLASH};
	volatile float left;
	volatile float right;
	volatile float result;
	float plain;
	union wgsl_slot out;
	const char *why;
	int64_t integer;
	uint32_t got_bits;
	uint32_t wanted_bits;
	long pair;
	long checked;
	int which;
	int status;

	before = failures;
	checked = 0;
	for (pair = 0; pair < ROUND_PAIRS; pair++) {
		left = random_float();
		right = random_float();
		/* Some pairs are close to each other, so that sums and differences cancel. */
		if ((pair & 7) == 0)
			right = left * (1.0f + (float)(random_word() % 1000U) / 1000000.0f);
		which = (int)(pair % 4);
		if (which == 3 && right == 0.0f)
			continue;
		if (which == 0)
			result = left + right;
		else if (which == 1)
			result = left - right;
		else if (which == 2)
			result = left * right;
		else
			result = left / right;
		status = wgsl_scalar_binary(operators[which], KF, number_slot(left), number_slot(right), &out, &why);
		if (!isfinite(result)) {
			check(status == EINVAL, "%a op %a: a result out of range is refused", (double)left, (double)right);
			continue;
		}
		check(status == 0, "%a op %a: %d", (double)left, (double)right, status);
		if (status != 0)
			continue;
		plain = result;
		memcpy(&wanted_bits, &plain, sizeof(wanted_bits));
		plain = (float)out.number;
		memcpy(&got_bits, &plain, sizeof(got_bits));
		check(got_bits == wanted_bits && (double)plain == out.number, "%a op %a: %a, wanted %a", (double)left, (double)right, out.number, (double)result);
		checked++;

		/* An abstract int of any size. */
		integer = (int64_t)(((uint64_t)random_word() << 32) | random_word());
		if ((pair & 1) != 0)
			integer >>= random_word() % 48U;
		result = (float)integer;
		status = wgsl_scalar_convert(KN, KF, integer_slot(integer), &out, &why);
		check(status == 0 && out.number == (double)result, "%lld to f32: %a", (long long)integer, out.number);
	}
	printf("rounding pairs compared: %ld\n", checked);
	check(checked > ROUND_PAIRS / 4, "enough pairs are compared");
	section("rounding: f32 against the C float", &before);
}

/* Every binary16 pattern. */
static void
test_half(void)
{
	static int before;
	uint32_t bits;
	double value;
	double rounded;
	long finite;
	int status;

	before = failures;
	finite = 0;
	for (bits = 0; bits <= 0xffffU; bits++) {
		value = wgsl_half_number(bits);
		if ((bits & 0x7c00U) == 0x7c00U) {
			check(!isfinite(value), "0x%04x is not finite", (unsigned)bits);
			status = wgsl_half_round(value, &rounded);
			check(status != 0, "0x%04x is refused", (unsigned)bits);
			continue;
		}
		finite++;
		check(isfinite(value), "0x%04x is finite", (unsigned)bits);
		status = wgsl_half_round(value, &rounded);
		check(status == 0 && rounded == value, "0x%04x rounds to itself", (unsigned)bits);
		check(wgsl_half_bits(rounded) == bits, "0x%04x gives 0x%04x back", (unsigned)bits, (unsigned)wgsl_half_bits(rounded));
	}
	check(finite == 63488L, "the finite patterns");

	/* Halfway between two numbers goes to the even one. */
	status = wgsl_half_round(1.0 + 0x1p-11, &rounded);
	check(status == 0 && rounded == 1.0, "halfway down to even");
	status = wgsl_half_round(1.0 + 3.0 * 0x1p-11, &rounded);
	check(status == 0 && rounded == 1.0 + 0x1p-9, "halfway up to even");
	status = wgsl_half_round(1.0 + 0x1p-11 + 0x1p-30, &rounded);
	check(status == 0 && rounded == 1.0 + 0x1p-10, "just above halfway goes up");
	status = wgsl_half_round(-0x1p-25, &rounded);
	check(status == 0 && rounded == 0.0 && signbit(rounded), "half the smallest goes to -0");
	status = wgsl_half_round(0x1.8p-24, &rounded);
	check(status == 0 && rounded == 0x1p-23, "one and a half of the smallest goes to even");
	section("binary16: every pattern", &before);
}

/* The table of values at its limits. */
static void
test_value_table(void)
{
	static int before;
	static union wgsl_slot many[WGSL_MAX_VALUE_SLOTS];
	struct wgsl_types types;
	struct wgsl_values values;
	union wgsl_slot one;
	uint32_t huge;
	uint32_t whole;
	uint32_t number;
	uint32_t part;
	uint32_t made;
	const char *why;
	int status;

	before = failures;
	wgsl_types_init(&types);
	wgsl_values_init(&values);
	huge = made_array(&types, KI, WGSL_COUNT_FIXED, 100000000U);
	status = wgsl_value_zero(&values, &types, huge, &number);
	check(status == 0 && values.slots.count == 0U, "a huge zero value takes nothing");
	part = part_of(&values, &types, number, 99999999U);
	check(wgsl_value_slot(&values, part, 0U).integer == 0, "its last element");

	/* A huge value cannot be made of slots. */
	status = wgsl_value_make(&values, &types, huge, many, &made, &why);
	check_refused("huge", status, why, TOO_LARGE);

	whole = made_array(&types, KI, WGSL_COUNT_FIXED, WGSL_MAX_VALUE_SLOTS);
	status = wgsl_value_make(&values, &types, whole, many, &made, &why);
	check(status == 0, "exactly the most slots: %d", status);
	check(values.slots.count == WGSL_MAX_VALUE_SLOTS, "they are all taken");
	one = integer_slot(1);
	status = wgsl_value_make(&values, &types, KI, &one, &number, &why);
	check_refused("one more", status, why, TOO_LARGE);
	check(values.slots.count == WGSL_MAX_VALUE_SLOTS, "the table is as it was");

	/* What needs no slots still works. */
	part = part_of(&values, &types, made, 12U);
	check(wgsl_value_slot(&values, part, 0U).integer == 0, "a part still works");
	status = wgsl_value_zero(&values, &types, KI, &number);
	check(status == 0, "a zero still works");

	wgsl_values_release(&values);
	wgsl_types_release(&types);
	section("value table at its limits", &before);
}

/* One step of the script the failures are tried on. */
static int
script_step(
	struct wgsl_types *types,
	struct wgsl_values *values,
	int step)
{
	static uint32_t mat;
	static uint32_t vec;
	static uint32_t made;
	static uint32_t zero;
	union wgsl_slot slots[12];
	uint32_t parts[2];
	uint32_t number;
	const char *why;
	uint32_t index;
	int status;

	for (index = 0; index < 12U; index++)
		slots[index] = integer_slot(index);
	switch (step) {
	case 0:
		status = wgsl_type_matrix(types, KF, 3U, 2U, &mat, &why);
		if (status != 0)
			return status;
		return wgsl_type_vector(types, KN, 2U, &vec, &why);
	case 1:
		for (index = 0; index < 6U; index++)
			slots[index] = number_slot(index);
		return wgsl_value_make(values, types, mat, slots, &made, &why);
	case 2:
		return wgsl_value_zero(values, types, vec, &zero);
	case 3:
		return wgsl_value_part(values, types, made, 1U, &number, &why);
	case 4:
		return wgsl_value_make(values, types, vec, slots, &number, &why);
	case 5:
		status = wgsl_value_make(values, types, vec, slots, &parts[0], &why);
		if (status != 0)
			return status;
		status = wgsl_value_zero(values, types, vec, &parts[1]);
		if (status != 0)
			return status;
		return wgsl_value_join(values, types, made_vector(types, KN, 4U), parts, 2U, &number, &why);
	case 6:
		status = wgsl_value_make(values, types, vec, slots, &parts[0], &why);
		if (status != 0)
			return status;
		return wgsl_value_convert(values, types, parts[0], made_vector(types, KF, 2U), &number, &why);
	default:
		return 0;
	}
}

/* Each allocation failing in turn. */
static void
test_allocation_failures(void)
{
	static int before;
	struct wgsl_types types;
	struct wgsl_values values;
	uint32_t width;
	size_t values_before;
	size_t slots_before;
	long failing;
	int step;
	int status;
	int failed;

	before = failures;
	failing = 1;
	for (;;) {
		wgsl_types_init(&types);
		wgsl_values_init(&values);
		/* The column and the joined types are made before counting, so that only the value's own are failed there. */
		made_vector(&types, KF, 2U);
		made_vector(&types, KN, 4U);
		allocation_countdown = failing;
		failed = 0;
		for (step = 0; step < 7; step++) {
			values_before = values.values.count;
			slots_before = values.slots.count;
			status = script_step(&types, &values, step);
			if (status == 0)
				continue;
			check(status == ENOMEM, "allocation %ld step %d: %d", failing, step, status);
			if (step != 5 && step != 6)
				check(values.values.count == values_before && values.slots.count == slots_before, "allocation %ld left the table changed", failing);
			failed = 1;
			status = script_step(&types, &values, step);
			check(status == 0, "allocation %ld: the step again: %d", failing, status);
		}
		allocation_countdown = 0;
		check(wgsl_value_width(&values, &types, KI, &width) == 0 && width == 1U, "the table is usable");
		wgsl_values_release(&values);
		wgsl_types_release(&types);
		if (!failed)
			break;
		failing++;
		if (failing > 1000)
			break;
	}
	printf("allocation failures tried: %ld\n", failing - 1);
	check(failing > 3 && failing <= 1000, "several allocations were failed, and then none");
	section("each allocation failing", &before);
}

/* Random operations on random types. */
static void
check_mutations(
	long times)
{
	static int before;
	static uint8_t bytes[MUTATION_BYTES];
	long run;
	size_t length;
	size_t index;

	before = failures;
	for (run = 0; run < times; run++) {
		length = random_word() % MUTATION_BYTES;
		for (index = 0; index < length; index++)
			bytes[index] = (uint8_t)random_word();
		LLVMFuzzerTestOneInput(bytes, length);
	}
	printf("random runs: %ld\n", times);
	section("random operations", &before);
}
