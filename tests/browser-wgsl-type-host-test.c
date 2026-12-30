/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the WGSL type table (libbrowser/wgsl/type.c and layout.c): each rule
 * of the types, the alignment, size and stride of every row of the table of
 * WGSL 14.4.1, the offsets of the structures of the language's examples, the
 * limits, the uniform address space, the properties and the places of types,
 * random types compared with a slow calculation of their own, and the failure
 * of each allocation.
 *
 * Every expected number and text is written by hand from the language's
 * rules, not taken from a run of the code.
 */

#include "wgsl/names.h"
#include "wgsl/type.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most seconds the worst order of 16,384 types, and the nest of large structures, may take under the sanitizers. */
#define WORST_SECONDS	5.0
#define NEST_SECONDS	1.0

/* The random types made, and how many go into one table. */
#define RANDOM_CALLS	100000L
#define RANDOM_PER_TABLE	1000L

/* The most members a random structure has. */
#define RANDOM_MEMBERS	6U

/* The room of the slow calculation: every number a table may give. */
#define SHADOW_SIZE	(WGSL_FIRST_MADE_TYPE + WGSL_MAX_TYPES)

/* The number of properties a type has. */
#define PROPERTY_COUNT	9

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

/* What the slow calculation knows of a type, worked out from its parts and never read from the table. */
struct shadow {
	unsigned __int128 align;
	unsigned __int128 size;
	unsigned __int128 stride;
	uint32_t depth;
	int uniform_fits;
	int concrete;
	int creation_fixed;
	int runtime_array;
	int array_or_struct;
	int structure;
};

/* A type to check the properties of, and the letters wanted. */
struct property_row {
	const char *label;
	uint32_t type;
	const char *wanted;
};

/* The rows of the properties check. */
static struct property_row property_rows[40];
static int property_count;

/* One description of a type for the slow calculation. */
static struct shadow shadows[SHADOW_SIZE];

void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

static void check(int condition, const char *format, ...);
static void section(const char *name, int *before);
static double seconds_now(void);
static uint32_t made_vector(struct wgsl_types *types, uint32_t component, uint32_t count);
static uint32_t made_matrix(struct wgsl_types *types, uint32_t component, uint32_t columns, uint32_t rows);
static uint32_t made_atomic(struct wgsl_types *types, uint32_t component);
static uint32_t made_array(struct wgsl_types *types, uint32_t element, enum wgsl_count kind, uint32_t count);
static uint32_t made_struct(struct wgsl_types *types, uint32_t name, const struct wgsl_member *members, uint32_t count);
static uint32_t made_view(struct wgsl_types *types, enum wgsl_type_kind kind, enum wgsl_space space, uint32_t store, enum wgsl_access access);
static struct wgsl_member member_of(uint32_t type, uint32_t align, uint32_t size);
static void check_refusal(const char *label, int status, const char *why, const char *wanted);
static void check_array_refused(struct wgsl_types *types, const char *label, uint32_t element, enum wgsl_count kind, uint32_t count, const char *wanted);
static void check_struct_refused(struct wgsl_types *types, const char *label, const struct wgsl_member *members, uint32_t count, uint32_t wanted_at, const char *wanted);
static void check_layout(const struct wgsl_types *types, const char *label, uint32_t type, uint32_t align, uint32_t size);
static void check_offsets(const struct wgsl_types *types, const char *label, uint32_t type, const uint32_t *offsets, uint32_t count);
static void test_scalars_and_vectors(void);
static void test_arrays_and_structures(void);
static void test_depth(void);
static void test_layout_table(void);
static void test_layout_structures(void);
static void test_attributes(void);
static void test_overflow(void);
static void test_uniform(void);
static void test_textures(void);
static void test_properties(void);
static void test_places(void);
static void add_row(const char *label, uint32_t type, const char *wanted);
static void test_identity(void);
static void test_type_count(void);
static void test_large_structures(void);
static void test_unspellable(void);
static void test_random(void);
static void test_allocation_failures(void);
static uint32_t random_below(uint32_t bound);
static unsigned __int128 shadow_round_up(unsigned __int128 alignment, unsigned __int128 value);
static unsigned __int128 shadow_required(const struct shadow *item);
static void shadow_scalars(void);
static void random_call(struct wgsl_types *types, uint32_t *pool, uint32_t *pool_count, uint32_t *names, long *accepted, long *refused);
static void compare_shadow(const struct wgsl_types *types, uint32_t type, const struct shadow *expected);
static int script_step(struct wgsl_types *types, int step, uint32_t *made);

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

/*
 * Runs the checks and prints PASS or FAIL.
 */
int
main(void)
{
	/* Each part prints whether its checks held. */
	test_scalars_and_vectors();
	test_arrays_and_structures();
	test_depth();
	test_layout_table();
	test_layout_structures();
	test_attributes();
	test_overflow();
	test_uniform();
	test_textures();
	test_properties();
	test_places();
	test_identity();
	test_type_count();
	test_large_structures();
	test_unspellable();
	test_random();
	test_allocation_failures();

	/* The last line says how it went. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		printf("browser-wgsl-type-host-test: FAIL\n");
		return 1;
	}
	printf("browser-wgsl-type-host-test: PASS\n");

	/* Succeeded. */
	return 0;
}

/* Counts a check that did not hold and says which. */
static void
check(
	int condition,
	const char *format,
	...)
{
	va_list arguments;

	/* A check that holds says nothing. */
	if (condition)
		return;

	/* Says what failed. */
	failures++;
	printf("FAILED: ");
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* Prints how a part of the test went since *before. */
static void
section(
	const char *name,
	int *before)
{
	/* A part with no new failure held. */
	if (failures == *before)
		printf("ok: %s\n", name);
	else
		printf("FAIL: %s\n", name);
	*before = failures;
}

/* The monotonic clock in seconds. */
static double
seconds_now(void)
{
	struct timespec now;

	/* Reads the clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* The seconds since an arbitrary start. */
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* Makes a vector that must be made. */
static uint32_t
made_vector(
	struct wgsl_types *types,
	uint32_t component,
	uint32_t count)
{
	const char *why;
	uint32_t made;
	int status;

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_vector(types, component, count, &made, &why);
	check(status == 0, "vector of %u x %u: %d %s", component, count, status, why);

	/* Succeeded: its number. */
	return made;
}

/* Makes a matrix that must be made. */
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

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_matrix(types, component, columns, rows, &made, &why);
	check(status == 0, "matrix %ux%u of %u: %d %s", columns, rows, component, status, why);

	/* Succeeded: its number. */
	return made;
}

/* Makes an atomic that must be made. */
static uint32_t
made_atomic(
	struct wgsl_types *types,
	uint32_t component)
{
	const char *why;
	uint32_t made;
	int status;

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_atomic(types, component, &made, &why);
	check(status == 0, "atomic of %u: %d %s", component, status, why);

	/* Succeeded: its number. */
	return made;
}

/* Makes an array that must be made. */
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

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_array(types, element, kind, count, &made, &why);
	check(status == 0, "array of %u, kind %d, count %u: %d %s", element, (int)kind, count, status, why);

	/* Succeeded: its number. */
	return made;
}

/* Makes a structure that must be made. */
static uint32_t
made_struct(
	struct wgsl_types *types,
	uint32_t name,
	const struct wgsl_member *members,
	uint32_t count)
{
	const char *why;
	uint32_t made;
	uint32_t at;
	int status;

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_struct(types, name, members, count, &made, &at, &why);
	check(status == 0, "structure %u of %u members: %d %s at %u", name, count, status, why, at);

	/* Succeeded: its number. */
	return made;
}

/* Makes a pointer or reference that must be made. */
static uint32_t
made_view(
	struct wgsl_types *types,
	enum wgsl_type_kind kind,
	enum wgsl_space space,
	uint32_t store,
	enum wgsl_access access)
{
	const char *why;
	uint32_t made;
	int status;

	/* Makes it and reports a refusal. */
	why = "";
	made = 0;
	status = wgsl_type_view(types, kind, space, store, access, &made, &why);
	check(status == 0, "view of %u in space %d: %d %s", store, (int)space, status, why);

	/* Succeeded: its number. */
	return made;
}

/* A member of a type with the attributes written, 0 for none. */
static struct wgsl_member
member_of(
	uint32_t type,
	uint32_t align,
	uint32_t size)
{
	struct wgsl_member member;

	/* The name is not read by the table. */
	memset(&member, 0, sizeof(member));
	member.name = 1;
	member.type = type;
	member.align = align;
	member.size = size;

	/* The member. */
	return member;
}

/* Checks a refusal and its text. */
static void
check_refusal(
	const char *label,
	int status,
	const char *why,
	const char *wanted)
{
	/* A refusal is EINVAL with the wanted text. */
	check(status == EINVAL, "%s: wanted a refusal, got %d", label, status);
	if (status == EINVAL)
		check(strcmp(why, wanted) == 0, "%s: wanted '%s', got '%s'", label, wanted, why);
}

/* Checks that an array is refused. */
static void
check_array_refused(
	struct wgsl_types *types,
	const char *label,
	uint32_t element,
	enum wgsl_count kind,
	uint32_t count,
	const char *wanted)
{
	const char *why;
	uint32_t made;
	int status;

	/* Asks for it. */
	why = "";
	status = wgsl_type_array(types, element, kind, count, &made, &why);
	check_refusal(label, status, why, wanted);
}

/* Checks that a structure is refused at a member. */
static void
check_struct_refused(
	struct wgsl_types *types,
	const char *label,
	const struct wgsl_member *members,
	uint32_t count,
	uint32_t wanted_at,
	const char *wanted)
{
	static uint32_t name = 1000000U;
	const char *why;
	uint32_t made;
	uint32_t at;
	int status;

	/* Each refusal is asked under a new name. */
	name++;
	why = "";
	at = 0;
	status = wgsl_type_struct(types, name, members, count, &made, &at, &why);
	check_refusal(label, status, why, wanted);
	if (status == EINVAL)
		check(at == wanted_at, "%s: wanted member %u, got %u", label, wanted_at, at);
}

/* Checks the alignment and size of a type. */
static void
check_layout(
	const struct wgsl_types *types,
	const char *label,
	uint32_t type,
	uint32_t align,
	uint32_t size)
{
	const struct wgsl_type *item;

	/* Compares both. */
	item = wgsl_type_at(types, type);
	check(item->align == align && item->size == size, "%s: wanted align %u size %u, got %u %u", label, align, size, item->align, item->size);
}

/* Checks the offsets of the members of a structure. */
static void
check_offsets(
	const struct wgsl_types *types,
	const char *label,
	uint32_t type,
	const uint32_t *offsets,
	uint32_t count)
{
	const struct wgsl_member *member;
	uint32_t index;

	/* The structure has that many members, each at its offset. */
	check(wgsl_type_at(types, type)->member_count == count, "%s: member count", label);
	for (index = 0; index < count; index++) {
		member = wgsl_member_at(types, type, index);
		check(member->offset == offsets[index], "%s: member %u wanted offset %u, got %u", label, index, offsets[index], member->offset);
	}
}

/* Rules 1 to 5: scalars, sameness, vectors, matrices and atomics. */
static void
test_scalars_and_vectors(void)
{
	struct wgsl_types types;
	const char *why;
	uint32_t made;
	uint32_t again;
	uint32_t scalar;
	uint32_t count;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;

	/* Rule 1: the scalars are numbered by their kinds and need no making. */
	for (scalar = WGSL_TYPE_BOOL; scalar <= WGSL_TYPE_ABSTRACT_FLOAT; scalar++)
		check(wgsl_type_at(&types, scalar)->kind == scalar, "scalar %u", scalar);
	check(types.types.count == 0, "the scalars are not made");
	section("rule 1: scalars", &before);

	/* Rule 2: the same materials give the same number. */
	made = made_vector(&types, WGSL_TYPE_F32, 3);
	again = made_vector(&types, WGSL_TYPE_F32, 3);
	check(made == again && made >= WGSL_FIRST_MADE_TYPE, "vec3f is one type");
	section("rule 2: same materials, same number", &before);

	/* Rule 3: a vector holds scalars, abstract ones included, two to four. */
	for (scalar = WGSL_TYPE_BOOL; scalar <= WGSL_TYPE_ABSTRACT_FLOAT; scalar++) {
		for (count = 2; count <= 4; count++)
			made_vector(&types, scalar, count);
	}
	why = "";
	status = wgsl_type_vector(&types, made, 2, &again, &why);
	check_refusal("vector of vector", status, why, "a vector holds scalars");
	status = wgsl_type_vector(&types, WGSL_TYPE_F32, 1, &again, &why);
	check_refusal("vector of one", status, why, "a vector holds scalars");
	status = wgsl_type_vector(&types, WGSL_TYPE_F32, 5, &again, &why);
	check_refusal("vector of five", status, why, "a vector holds scalars");
	status = wgsl_type_vector(&types, WGSL_TYPE_NONE, 2, &again, &why);
	check_refusal("vector of nothing", status, why, "a vector holds scalars");
	section("rule 3: vectors", &before);

	/* Rule 4: a matrix holds f32, f16 or an abstract float. */
	made_matrix(&types, WGSL_TYPE_F32, 2, 4);
	made_matrix(&types, WGSL_TYPE_F16, 4, 2);
	made_matrix(&types, WGSL_TYPE_ABSTRACT_FLOAT, 3, 3);
	status = wgsl_type_matrix(&types, WGSL_TYPE_I32, 2, 2, &again, &why);
	check_refusal("matrix of i32", status, why, "a matrix holds f32 or f16");
	status = wgsl_type_matrix(&types, WGSL_TYPE_F32, 5, 2, &again, &why);
	check_refusal("matrix of five columns", status, why, "a matrix holds f32 or f16");
	status = wgsl_type_matrix(&types, WGSL_TYPE_F32, 2, 1, &again, &why);
	check_refusal("matrix of one row", status, why, "a matrix holds f32 or f16");
	section("rule 4: matrices", &before);

	/* Rule 5: an atomic holds i32 or u32. */
	made_atomic(&types, WGSL_TYPE_I32);
	made_atomic(&types, WGSL_TYPE_U32);
	status = wgsl_type_atomic(&types, WGSL_TYPE_F32, &again, &why);
	check_refusal("atomic f32", status, why, "an atomic holds i32 or u32");
	status = wgsl_type_atomic(&types, WGSL_TYPE_BOOL, &again, &why);
	check_refusal("atomic bool", status, why, "an atomic holds i32 or u32");
	status = wgsl_type_atomic(&types, WGSL_TYPE_ABSTRACT_INT, &again, &why);
	check_refusal("atomic abstract", status, why, "an atomic holds i32 or u32");
	section("rule 5: atomics", &before);

	wgsl_types_release(&types);
}

/* Rules 6 to 8: what arrays and structures may hold, and the three kinds of count. */
static void
test_arrays_and_structures(void)
{
	struct wgsl_types types;
	struct wgsl_member members[3];
	struct wgsl_member one[1];
	const char *why;
	uint32_t vector;
	uint32_t atomic;
	uint32_t fixed;
	uint32_t override;
	uint32_t runtime;
	uint32_t with_runtime;
	uint32_t abstract;
	uint32_t pointer;
	uint32_t texture;
	uint32_t made;
	uint32_t at;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;

	/* The things an array and a structure are built from. */
	vector = made_vector(&types, WGSL_TYPE_F32, 4);
	atomic = made_atomic(&types, WGSL_TYPE_U32);
	fixed = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 4);
	override = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_OVERRIDE, 9);
	runtime = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_RUNTIME, 0);
	one[0] = member_of(runtime, 0, 0);
	with_runtime = made_struct(&types, 1, one, 1);
	pointer = made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, WGSL_TYPE_I32, WGSL_ACCESS_NONE);
	why = "";
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "texture_2d<f32>: %s", why);

	/* Rule 6: an element is a plain type of a size known when the shader is made. */
	made_array(&types, WGSL_TYPE_BOOL, WGSL_COUNT_FIXED, 2);
	made_array(&types, atomic, WGSL_COUNT_FIXED, 2);
	made_array(&types, fixed, WGSL_COUNT_FIXED, 2);
	made_array(&types, vector, WGSL_COUNT_RUNTIME, 0);
	check_array_refused(&types, "array of runtime", runtime, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of override", override, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of a structure with a runtime array", with_runtime, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of pointer", pointer, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of texture", texture, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of sampler", WGSL_TYPE_SAMPLER, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");
	check_array_refused(&types, "array of nothing", WGSL_TYPE_NONE, WGSL_COUNT_FIXED, 2, "an array cannot hold this type");

	/* An array of a fixed count may hold an abstract type, and no other may. */
	abstract = made_array(&types, WGSL_TYPE_ABSTRACT_INT, WGSL_COUNT_FIXED, 2);
	made_array(&types, abstract, WGSL_COUNT_FIXED, 3);
	made_array(&types, made_vector(&types, WGSL_TYPE_ABSTRACT_FLOAT, 2), WGSL_COUNT_FIXED, 3);
	check_array_refused(&types, "runtime array of abstract", WGSL_TYPE_ABSTRACT_INT, WGSL_COUNT_RUNTIME, 0, "an array cannot hold this type");
	check_array_refused(&types, "override array of abstract", WGSL_TYPE_ABSTRACT_FLOAT, WGSL_COUNT_OVERRIDE, 3, "an array cannot hold this type");
	check_array_refused(&types, "runtime array of abstract array", abstract, WGSL_COUNT_RUNTIME, 0, "an array cannot hold this type");
	section("rule 6: array elements", &before);

	/* Rule 7: the count is a number, an override or none. */
	check_array_refused(&types, "array of no elements", WGSL_TYPE_F32, WGSL_COUNT_FIXED, 0, "an array needs at least one element");
	check(wgsl_type_at(&types, override)->count == 9 && wgsl_type_at(&types, override)->detail == WGSL_COUNT_OVERRIDE, "override count");
	check(wgsl_type_at(&types, runtime)->count == 0, "runtime count");
	check(made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_RUNTIME, 55) == runtime, "a runtime count is not read");
	section("rule 7: counts", &before);

	/* Rule 8: a member is a concrete plain type of a known size; only the last may be runtime-sized. */
	members[0] = member_of(vector, 0, 0);
	members[1] = member_of(atomic, 0, 0);
	members[2] = member_of(runtime, 0, 0);
	made_struct(&types, 2, members, 3);
	members[0] = member_of(runtime, 0, 0);
	members[1] = member_of(WGSL_TYPE_F32, 0, 0);
	check_struct_refused(&types, "runtime array first", members, 2, 0, "only the last member of a structure may be a runtime-sized array");
	members[0] = member_of(WGSL_TYPE_F32, 0, 0);
	members[1] = member_of(with_runtime, 0, 0);
	check_struct_refused(&types, "structure with a runtime array", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(override, 0, 0);
	check_struct_refused(&types, "override array", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(pointer, 0, 0);
	check_struct_refused(&types, "pointer", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(texture, 0, 0);
	check_struct_refused(&types, "texture", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(WGSL_TYPE_SAMPLER, 0, 0);
	check_struct_refused(&types, "sampler", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(WGSL_TYPE_ABSTRACT_INT, 0, 0);
	check_struct_refused(&types, "abstract member", members, 2, 1, "a structure cannot hold this type");
	members[1] = member_of(abstract, 0, 0);
	check_struct_refused(&types, "abstract array member", members, 2, 1, "a structure cannot hold this type");
	why = "";
	status = wgsl_type_struct(&types, 3, members, 0, &made, &at, &why);
	check_refusal("structure of no members", status, why, "a structure needs a member");
	section("rule 8: structure members", &before);

	wgsl_types_release(&types);
}

/* Rule 9: the nesting depth. */
static void
test_depth(void)
{
	struct wgsl_types types;
	struct wgsl_member one[1];
	uint32_t type;
	uint32_t index;
	static int before;

	wgsl_types_init(&types);
	before = failures;

	/* The depth of each kind: a vector 1, a matrix 2, an array 1 and its element's, a structure 1 and its deepest member's. */
	check(wgsl_type_at(&types, WGSL_TYPE_F32)->depth == 0, "scalar depth");
	check(wgsl_type_at(&types, made_vector(&types, WGSL_TYPE_F32, 2))->depth == 1, "vector depth");
	check(wgsl_type_at(&types, made_matrix(&types, WGSL_TYPE_F32, 2, 2))->depth == 2, "matrix depth");
	type = made_vector(&types, WGSL_TYPE_F32, 4);
	one[0] = member_of(type, 0, 0);
	check(wgsl_type_at(&types, made_struct(&types, 1, one, 1))->depth == 2, "structure depth");

	/* A vector takes 14 arrays around it, not 15. */
	for (index = 0; index < 14; index++)
		type = made_array(&types, type, WGSL_COUNT_FIXED, 1);
	check(wgsl_type_at(&types, type)->depth == 15, "15 deep");
	check_array_refused(&types, "vector in 15 arrays", type, WGSL_COUNT_FIXED, 1, "the type is nested more than 15 deep");

	/* A scalar takes 15 arrays, not 16. */
	type = WGSL_TYPE_F32;
	for (index = 0; index < 15; index++)
		type = made_array(&types, type, WGSL_COUNT_FIXED, 1);
	check(wgsl_type_at(&types, type)->depth == 15, "scalar 15 deep");
	check_array_refused(&types, "scalar in 16 arrays", type, WGSL_COUNT_FIXED, 1, "the type is nested more than 15 deep");

	/* A structure around a type 15 deep is one too many. */
	one[0] = member_of(type, 0, 0);
	check_struct_refused(&types, "structure 16 deep", one, 1, 0, "the type is nested more than 15 deep");
	section("rule 9: nesting depth", &before);

	wgsl_types_release(&types);
}

/* Rule 10 and the table of 14.4.1: the alignment, size and stride of every row. */
static void
test_layout_table(void)
{
	static const struct {
		uint32_t component;
		uint32_t align;
		uint32_t size;
	} scalars[5] = {
		{WGSL_TYPE_BOOL, 4, 4}, {WGSL_TYPE_I32, 4, 4}, {WGSL_TYPE_U32, 4, 4}, {WGSL_TYPE_F32, 4, 4}, {WGSL_TYPE_F16, 2, 2}
	};
	static const struct {
		uint32_t component;
		uint32_t count;
		uint32_t align;
		uint32_t size;
	} vectors[6] = {
		{WGSL_TYPE_F32, 2, 8, 8}, {WGSL_TYPE_F32, 3, 16, 12}, {WGSL_TYPE_F32, 4, 16, 16},
		{WGSL_TYPE_F16, 2, 4, 4}, {WGSL_TYPE_F16, 3, 8, 6}, {WGSL_TYPE_F16, 4, 8, 8}
	};
	static const struct {
		uint32_t component;
		uint32_t columns;
		uint32_t rows;
		uint32_t align;
		uint32_t size;
		uint32_t stride;
	} matrices[18] = {
		{WGSL_TYPE_F32, 2, 2, 8, 16, 8}, {WGSL_TYPE_F16, 2, 2, 4, 8, 4},
		{WGSL_TYPE_F32, 3, 2, 8, 24, 8}, {WGSL_TYPE_F16, 3, 2, 4, 12, 4},
		{WGSL_TYPE_F32, 4, 2, 8, 32, 8}, {WGSL_TYPE_F16, 4, 2, 4, 16, 4},
		{WGSL_TYPE_F32, 2, 3, 16, 32, 16}, {WGSL_TYPE_F16, 2, 3, 8, 16, 8},
		{WGSL_TYPE_F32, 3, 3, 16, 48, 16}, {WGSL_TYPE_F16, 3, 3, 8, 24, 8},
		{WGSL_TYPE_F32, 4, 3, 16, 64, 16}, {WGSL_TYPE_F16, 4, 3, 8, 32, 8},
		{WGSL_TYPE_F32, 2, 4, 16, 32, 16}, {WGSL_TYPE_F16, 2, 4, 8, 16, 8},
		{WGSL_TYPE_F32, 3, 4, 16, 48, 16}, {WGSL_TYPE_F16, 3, 4, 8, 24, 8},
		{WGSL_TYPE_F32, 4, 4, 16, 64, 16}, {WGSL_TYPE_F16, 4, 4, 8, 32, 8}
	};
	struct wgsl_types types;
	uint32_t made;
	uint32_t index;
	static int before;

	wgsl_types_init(&types);
	before = failures;

	/* The five scalars. */
	for (index = 0; index < 5; index++)
		check_layout(&types, "scalar", scalars[index].component, scalars[index].align, scalars[index].size);

	/* The two atomics. */
	check_layout(&types, "atomic i32", made_atomic(&types, WGSL_TYPE_I32), 4, 4);
	check_layout(&types, "atomic u32", made_atomic(&types, WGSL_TYPE_U32), 4, 4);

	/* The six vectors, and the integer and bool vectors as the float ones. */
	for (index = 0; index < 6; index++) {
		made = made_vector(&types, vectors[index].component, vectors[index].count);
		check_layout(&types, "vector", made, vectors[index].align, vectors[index].size);
	}
	check_layout(&types, "vec3<i32>", made_vector(&types, WGSL_TYPE_I32, 3), 16, 12);
	check_layout(&types, "vec2<u32>", made_vector(&types, WGSL_TYPE_U32, 2), 8, 8);
	check_layout(&types, "vec4<bool>", made_vector(&types, WGSL_TYPE_BOOL, 4), 16, 16);

	/* The eighteen matrices. */
	for (index = 0; index < 18; index++) {
		made = made_matrix(&types, matrices[index].component, matrices[index].columns, matrices[index].rows);
		check_layout(&types, "matrix", made, matrices[index].align, matrices[index].size);
		check(wgsl_type_at(&types, made)->stride == matrices[index].stride, "matrix %u stride", index);
	}

	/* An abstract type has no layout, and neither has what holds it. */
	check_layout(&types, "abstract int", WGSL_TYPE_ABSTRACT_INT, 0, 0);
	check_layout(&types, "abstract vector", made_vector(&types, WGSL_TYPE_ABSTRACT_INT, 3), 0, 0);
	check_layout(&types, "abstract matrix", made_matrix(&types, WGSL_TYPE_ABSTRACT_FLOAT, 2, 2), 0, 0);
	check_layout(&types, "abstract array", made_array(&types, WGSL_TYPE_ABSTRACT_INT, WGSL_COUNT_FIXED, 4294967295U), 0, 0);

	/* The strides and sizes of the arrays of the examples of 14.4.3. */
	made = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 8);
	check_layout(&types, "array<f32,8>", made, 4, 32);
	check(wgsl_type_at(&types, made)->stride == 4, "array<f32,8> stride");
	made = made_array(&types, made_vector(&types, WGSL_TYPE_F32, 3), WGSL_COUNT_FIXED, 8);
	check_layout(&types, "array<vec3f,8>", made, 16, 128);
	check(wgsl_type_at(&types, made)->stride == 16, "array<vec3f,8> stride");
	made = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_RUNTIME, 0);
	check_layout(&types, "array<f32>", made, 4, 4);
	made = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_OVERRIDE, 3);
	check_layout(&types, "array<f32,override>", made, 4, 0);
	check(wgsl_type_at(&types, made)->stride == 4, "override stride");
	section("rule 10: the table of alignment and size", &before);

	wgsl_types_release(&types);
}

/* The structures of the examples of 14.4.2 and others, offset by offset. */
static void
test_layout_structures(void)
{
	static const uint32_t a_offsets[4] = {0, 4, 8, 16};
	static const uint32_t b_offsets[8] = {0, 16, 28, 32, 40, 64, 80, 152};
	static const uint32_t b2_offsets[8] = {0, 16, 28, 32, 48, 80, 96, 192};
	static const uint32_t p_offsets[2] = {0, 16};
	static const uint32_t f16_offsets[4] = {0, 8, 16, 32};
	static const uint32_t size_offsets[2] = {0, 8};
	static const uint32_t align_offsets[2] = {0, 32};
	struct wgsl_types types;
	struct wgsl_member members[8];
	uint32_t vec2f;
	uint32_t vec3f;
	uint32_t a;
	uint32_t a2;
	uint32_t b;
	uint32_t inner;
	uint32_t made;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	vec2f = made_vector(&types, WGSL_TYPE_F32, 2);
	vec3f = made_vector(&types, WGSL_TYPE_F32, 3);

	/* A = {u: f32, v: f32, w: vec2f, x: f32}. */
	members[0] = member_of(WGSL_TYPE_F32, 0, 0);
	members[1] = member_of(WGSL_TYPE_F32, 0, 0);
	members[2] = member_of(vec2f, 0, 0);
	members[3] = member_of(WGSL_TYPE_F32, 0, 0);
	a = made_struct(&types, 1, members, 4);
	check_offsets(&types, "A", a, a_offsets, 4);
	check_layout(&types, "A", a, 8, 24);

	/* A2 is A with @size(16) on x. */
	members[3] = member_of(WGSL_TYPE_F32, 0, 16);
	a2 = made_struct(&types, 2, members, 4);
	check_offsets(&types, "A2", a2, a_offsets, 4);
	check_layout(&types, "A2", a2, 8, 32);

	/* B = {a: vec2f, b: vec3f, c: f32, d: f32, e: A, f: vec3f, g: array<A,3>, h: i32}. */
	members[0] = member_of(vec2f, 0, 0);
	members[1] = member_of(vec3f, 0, 0);
	members[2] = member_of(WGSL_TYPE_F32, 0, 0);
	members[3] = member_of(WGSL_TYPE_F32, 0, 0);
	members[4] = member_of(a, 0, 0);
	members[5] = member_of(vec3f, 0, 0);
	members[6] = member_of(made_array(&types, a, WGSL_COUNT_FIXED, 3), 0, 0);
	members[7] = member_of(WGSL_TYPE_I32, 0, 0);
	b = made_struct(&types, 3, members, 8);
	check_offsets(&types, "B", b, b_offsets, 8);
	check_layout(&types, "B", b, 16, 160);
	check(wgsl_type_at(&types, members[6].type)->stride == 24, "g stride");

	/* B2 is B with A2 and @align(16) on e. */
	members[4] = member_of(a2, 16, 0);
	members[6] = member_of(made_array(&types, a2, WGSL_COUNT_FIXED, 3), 0, 0);
	made = made_struct(&types, 4, members, 8);
	check_offsets(&types, "B2", made, b2_offsets, 8);
	check_layout(&types, "B2", made, 16, 208);
	check(wgsl_type_at(&types, members[6].type)->stride == 32, "g2 stride");

	/* {p: vec3f, l: array<{position: vec3f, color: vec3f}>}. */
	members[0] = member_of(vec3f, 0, 0);
	members[1] = member_of(vec3f, 0, 0);
	inner = made_struct(&types, 5, members, 2);
	members[0] = member_of(vec3f, 0, 0);
	members[1] = member_of(made_array(&types, inner, WGSL_COUNT_RUNTIME, 0), 0, 0);
	made = made_struct(&types, 6, members, 2);
	check_offsets(&types, "p l", made, p_offsets, 2);
	check_layout(&types, "p l", made, 16, 48);
	check(wgsl_type_at(&types, members[1].type)->stride == 32, "l stride");

	/* {x: f16, y: vec3<f16>, z: mat2x3<f16>, w: f16}. */
	members[0] = member_of(WGSL_TYPE_F16, 0, 0);
	members[1] = member_of(made_vector(&types, WGSL_TYPE_F16, 3), 0, 0);
	members[2] = member_of(made_matrix(&types, WGSL_TYPE_F16, 2, 3), 0, 0);
	members[3] = member_of(WGSL_TYPE_F16, 0, 0);
	made = made_struct(&types, 7, members, 4);
	check_offsets(&types, "f16", made, f16_offsets, 4);
	check_layout(&types, "f16", made, 8, 40);

	/* {@size(5) a: u32, b: u32} and {a: u32, @align(32) b: u32}. */
	members[0] = member_of(WGSL_TYPE_U32, 0, 5);
	members[1] = member_of(WGSL_TYPE_U32, 0, 0);
	made = made_struct(&types, 8, members, 2);
	check_offsets(&types, "size 5", made, size_offsets, 2);
	check_layout(&types, "size 5", made, 4, 12);
	members[0] = member_of(WGSL_TYPE_U32, 0, 0);
	members[1] = member_of(WGSL_TYPE_U32, 32, 0);
	made = made_struct(&types, 9, members, 2);
	check_offsets(&types, "align 32", made, align_offsets, 2);
	check_layout(&types, "align 32", made, 32, 64);
	section("rule 10: structure layouts", &before);

	wgsl_types_release(&types);
}

/* The refusals of @align and @size. */
static void
test_attributes(void)
{
	struct wgsl_types types;
	struct wgsl_member members[2];
	uint32_t runtime;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	runtime = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_RUNTIME, 0);

	/* An alignment is a power of two and a multiple of the type's. */
	members[0] = member_of(WGSL_TYPE_F32, 0, 0);
	members[1] = member_of(WGSL_TYPE_U32, 12, 0);
	check_struct_refused(&types, "align 12", members, 2, 1, "an alignment must be a power of two");
	members[1] = member_of(WGSL_TYPE_U32, 2, 0);
	check_struct_refused(&types, "align 2", members, 2, 1, "the alignment must be a multiple of the type's alignment");
	members[1] = member_of(made_vector(&types, WGSL_TYPE_F32, 3), 8, 0);
	check_struct_refused(&types, "align 8 of vec3f", members, 2, 1, "the alignment must be a multiple of the type's alignment");
	members[1] = member_of(WGSL_TYPE_U32, 2147483648U, 0);
	made_struct(&types, 1, members + 1, 1);

	/* A size holds the type, need not be a multiple of 4, and a runtime-sized array takes none. */
	members[1] = member_of(WGSL_TYPE_U32, 0, 3);
	check_struct_refused(&types, "size 3", members, 2, 1, "the size is smaller than the type");
	members[1] = member_of(WGSL_TYPE_U32, 0, 5);
	made_struct(&types, 2, members, 2);
	members[1] = member_of(runtime, 0, 64);
	check_struct_refused(&types, "size of a runtime array", members, 2, 1, "a runtime-sized array takes no size");
	members[1] = member_of(runtime, 16, 0);
	made_struct(&types, 3, members, 2);
	section("rule 10: @align and @size", &before);

	wgsl_types_release(&types);
}

/* Rule 11: the largest size. */
static void
test_overflow(void)
{
	struct wgsl_types types;
	struct wgsl_member members[2];
	uint32_t vec3f;
	uint32_t large;
	uint32_t runtime;
	uint32_t made;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	vec3f = made_vector(&types, WGSL_TYPE_F32, 3);

	/* Arrays at the edge. */
	check_layout(&types, "u32 x 1073741823", made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_FIXED, 1073741823U), 4, 4294967292U);
	check_array_refused(&types, "u32 x 1073741824", WGSL_TYPE_U32, WGSL_COUNT_FIXED, 1073741824U, "the type is larger than 4294967295 bytes");
	check_layout(&types, "vec3f x 268435455", made_array(&types, vec3f, WGSL_COUNT_FIXED, 268435455U), 16, 4294967280U);
	check_array_refused(&types, "vec3f x 268435456", vec3f, WGSL_COUNT_FIXED, 268435456U, "the type is larger than 4294967295 bytes");

	/* Structures at the edge. */
	large = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_FIXED, 1073741823U);
	members[0] = member_of(large, 0, 0);
	members[1] = member_of(WGSL_TYPE_U32, 0, 0);
	check_struct_refused(&types, "large then u32", members, 2, 1, "the type is larger than 4294967295 bytes");
	members[0] = member_of(WGSL_TYPE_U32, 2147483648U, 0);
	made = made_struct(&types, 1, members, 1);
	check_layout(&types, "align 2^31", made, 2147483648U, 2147483648U);
	check_array_refused(&types, "two of align 2^31", made, WGSL_COUNT_FIXED, 2, "the type is larger than 4294967295 bytes");
	members[1] = member_of(WGSL_TYPE_U32, 2147483648U, 0);
	check_struct_refused(&types, "two aligned 2^31", members, 2, 1, "the type is larger than 4294967295 bytes");
	members[0] = member_of(WGSL_TYPE_U32, 0, 4294967295U);
	check_struct_refused(&types, "size 2^32-1", members, 1, 0, "the type is larger than 4294967295 bytes");
	members[0] = member_of(WGSL_TYPE_U32, 0, 4294967292U);
	made = made_struct(&types, 2, members, 1);
	check_layout(&types, "size 2^32-4", made, 4, 4294967292U);
	runtime = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_RUNTIME, 0);
	members[1] = member_of(runtime, 0, 0);
	check_struct_refused(&types, "size 2^32-4 then runtime", members, 2, 1, "the type is larger than 4294967295 bytes");
	section("rule 11: the largest size", &before);

	wgsl_types_release(&types);
}

/* Rule 15: the layout the uniform address space asks. */
static void
test_uniform(void)
{
	static const char stride_text[] = "the elements of an array in the uniform address space must be a multiple of 16 bytes apart";
	static const char offset_text[] = "this member must begin at a multiple of 16 bytes in the uniform address space";
	static const char gap_text[] = "the member after a structure must begin at least a multiple of 16 bytes later in the uniform address space";
	struct wgsl_types types;
	struct wgsl_member members[8];
	const char *why;
	uint32_t vec2f;
	uint32_t vec3f;
	uint32_t a;
	uint32_t a2;
	uint32_t b;
	uint32_t b2;
	uint32_t made;
	uint32_t outer;
	uint32_t inner;
	uint32_t array;
	uint32_t structure;
	uint32_t member;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	vec2f = made_vector(&types, WGSL_TYPE_F32, 2);
	vec3f = made_vector(&types, WGSL_TYPE_F32, 3);

	/* Arrays: the elements must be 16 bytes apart. */
	array = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_FIXED, 16);
	check(wgsl_type_at(&types, array)->uniform == WGSL_UNIFORM_STRIDE, "array<u32,16>");
	wgsl_type_uniform_find(&types, array, &structure, &member);
	check(structure == 0 && member == 0, "no structure holds array<u32,16>");
	why = "";
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, array, WGSL_ACCESS_NONE, &why);
	check_refusal("uniform array<u32,16>", status, why, stride_text);
	check(wgsl_type_at(&types, made_array(&types, vec2f, WGSL_COUNT_FIXED, 16))->uniform == WGSL_UNIFORM_STRIDE, "array<vec2f,16>");
	check(wgsl_type_at(&types, made_array(&types, vec3f, WGSL_COUNT_FIXED, 16))->uniform == WGSL_UNIFORM_FITS, "array<vec3f,16>");
	array = made_array(&types, made_matrix(&types, WGSL_TYPE_F32, 2, 2), WGSL_COUNT_FIXED, 16);
	check(wgsl_type_at(&types, array)->uniform == WGSL_UNIFORM_FITS, "array<mat2x2f,16>");

	/* A member after a structure begins 16 bytes later or more. */
	members[0] = member_of(WGSL_TYPE_U32, 0, 0);
	inner = made_struct(&types, 1, members, 1);
	members[0] = member_of(inner, 0, 0);
	members[1] = member_of(WGSL_TYPE_U32, 0, 0);
	made = made_struct(&types, 2, members, 2);
	check(wgsl_type_at(&types, made)->uniform == WGSL_UNIFORM_GAP && wgsl_type_at(&types, made)->uniform_at == 1, "gap");
	wgsl_type_uniform_find(&types, made, &structure, &member);
	check(structure == made && member == 1, "gap found");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, made, WGSL_ACCESS_NONE, &why);
	check_refusal("uniform gap", status, why, gap_text);
	members[1] = member_of(WGSL_TYPE_U32, 16, 0);
	made = made_struct(&types, 3, members, 2);
	check(wgsl_type_at(&types, made)->uniform == WGSL_UNIFORM_FITS, "gap filled");

	/* A structure holding a bad array. */
	members[0] = member_of(made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_FIXED, 4), 0, 0);
	made = made_struct(&types, 4, members, 1);
	check(wgsl_type_at(&types, made)->uniform == WGSL_UNIFORM_MEMBER, "member");
	wgsl_type_uniform_find(&types, made, &structure, &member);
	check(structure == made && member == 0, "member found");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, made, WGSL_ACCESS_NONE, &why);
	check_refusal("uniform member", status, why, stride_text);

	/* Structures with written sizes that make the stride fit or not. */
	members[0] = member_of(WGSL_TYPE_U32, 0, 16);
	inner = made_struct(&types, 5, members, 1);
	check(wgsl_type_at(&types, made_array(&types, inner, WGSL_COUNT_FIXED, 8))->uniform == WGSL_UNIFORM_FITS, "size 16 elements");
	members[0] = member_of(WGSL_TYPE_U32, 0, 5);
	members[1] = member_of(WGSL_TYPE_U32, 0, 5);
	inner = made_struct(&types, 6, members, 2);
	check_layout(&types, "size 5 twice", inner, 4, 16);
	check(wgsl_type_at(&types, made_array(&types, inner, WGSL_COUNT_FIXED, 4))->uniform == WGSL_UNIFORM_FITS, "two of size 5");
	members[1] = member_of(WGSL_TYPE_U32, 0, 0);
	inner = made_struct(&types, 7, members, 2);
	check_layout(&types, "size 5 then u32", inner, 4, 12);
	array = made_array(&types, inner, WGSL_COUNT_FIXED, 4);
	check(wgsl_type_at(&types, array)->uniform == WGSL_UNIFORM_STRIDE, "stride 12");

	/* The B and B2 of 14.4.2: e of B is at offset 40. */
	members[0] = member_of(WGSL_TYPE_F32, 0, 0);
	members[1] = member_of(WGSL_TYPE_F32, 0, 0);
	members[2] = member_of(vec2f, 0, 0);
	members[3] = member_of(WGSL_TYPE_F32, 0, 0);
	a = made_struct(&types, 8, members, 4);
	members[3] = member_of(WGSL_TYPE_F32, 0, 16);
	a2 = made_struct(&types, 9, members, 4);
	members[0] = member_of(vec2f, 0, 0);
	members[1] = member_of(vec3f, 0, 0);
	members[2] = member_of(WGSL_TYPE_F32, 0, 0);
	members[3] = member_of(WGSL_TYPE_F32, 0, 0);
	members[4] = member_of(a, 0, 0);
	members[5] = member_of(vec3f, 0, 0);
	members[6] = member_of(made_array(&types, a, WGSL_COUNT_FIXED, 3), 0, 0);
	members[7] = member_of(WGSL_TYPE_I32, 0, 0);
	b = made_struct(&types, 10, members, 8);
	check(wgsl_type_at(&types, b)->uniform == WGSL_UNIFORM_OFFSET && wgsl_type_at(&types, b)->uniform_at == 4, "B breaks at e");
	wgsl_type_uniform_find(&types, b, &structure, &member);
	check(structure == b && member == 4, "B found");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, b, WGSL_ACCESS_NONE, &why);
	check_refusal("uniform B", status, why, offset_text);
	members[4] = member_of(a2, 16, 0);
	members[6] = member_of(made_array(&types, a2, WGSL_COUNT_FIXED, 3), 0, 0);
	b2 = made_struct(&types, 11, members, 8);
	check(wgsl_type_at(&types, b2)->uniform == WGSL_UNIFORM_FITS, "B2 fits");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, b2, WGSL_ACCESS_NONE, &why);
	check(status == 0, "uniform B2: %s", why);

	/* {o: {i: array<f32,8>}}: the inner structure holds what does not fit. */
	members[0] = member_of(made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 8), 0, 0);
	inner = made_struct(&types, 12, members, 1);
	members[0] = member_of(inner, 0, 0);
	outer = made_struct(&types, 13, members, 1);
	check(wgsl_type_at(&types, outer)->uniform == WGSL_UNIFORM_MEMBER, "o is a member");
	wgsl_type_uniform_find(&types, outer, &structure, &member);
	check(structure == inner && member == 0, "o i found");

	/* The same through an array of structures: the elements are 32 bytes apart, and do not fit themselves. */
	array = made_array(&types, inner, WGSL_COUNT_FIXED, 2);
	check(wgsl_type_at(&types, array)->uniform == WGSL_UNIFORM_ELEMENT, "array of inner");
	wgsl_type_uniform_find(&types, array, &structure, &member);
	check(structure == inner && member == 0, "array of inner found");

	/* A type that fits has nothing to find. */
	wgsl_type_uniform_find(&types, b2, &structure, &member);
	check(structure == 0 && member == 0, "B2 has nothing");
	section("rule 15: the uniform address space", &before);

	wgsl_types_release(&types);
}

/* Rule 16: textures and samplers. */
static void
test_textures(void)
{
	struct wgsl_types types;
	const char *why;
	uint32_t made;
	uint32_t again;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	why = "";

	/* A sampled texture holds f32, i32 or u32. */
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_CUBE_ARRAY, WGSL_TYPE_I32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check(status == 0 && wgsl_type_at(&types, made)->element == WGSL_TYPE_I32, "texture_cube_array<i32>");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_BOOL, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("texture of bool", status, why, "a sampled texture holds f32, i32 or u32");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_MULTISAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_F16, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("multisampled f16", status, why, "a sampled texture holds f32, i32 or u32");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_MULTISAMPLED, WGSL_DIMENSION_3D, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("multisampled 3d", status, why, "a texture of this kind cannot have this dimension");

	/* A depth texture has no sample type. */
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_CUBE, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check(status == 0 && wgsl_type_at(&types, made)->element == 0, "texture_depth_cube");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_1D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("depth 1d", status, why, "a texture of this kind cannot have this dimension");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check(status == 0, "texture_depth_multisampled_2d");

	/* A storage texture has a format and an access, which make different types. */
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_RGBA8UNORM, WGSL_ACCESS_WRITE, &made, &why);
	check(status == 0, "storage rgba8unorm write");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_RGBA8UNORM, WGSL_ACCESS_READ, &again, &why);
	check(status == 0 && again != made, "read is another type");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_BGRA8UNORM, WGSL_ACCESS_WRITE, &again, &why);
	check(status == 0 && again != made, "another format is another type");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_3D, 0, WGSL_FORMAT_RGBA8UNORM, WGSL_ACCESS_WRITE, &again, &why);
	check(status == 0 && again != made, "another dimension is another type");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_CUBE, 0, WGSL_FORMAT_RGBA8UNORM, WGSL_ACCESS_WRITE, &again, &why);
	check_refusal("storage cube", status, why, "a texture of this kind cannot have this dimension");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_WRITE, &again, &why);
	check_refusal("storage without format", status, why, "a storage texture needs a texel format");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_R32FLOAT, WGSL_ACCESS_NONE, &again, &why);
	check_refusal("storage without access", status, why, "a storage texture needs an access mode");

	/* The built-in ones, and what is no texture. */
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_EXTERNAL, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check(status == 0 && made == WGSL_TYPE_TEXTURE_EXTERNAL, "texture_external");
	check(wgsl_type_at(&types, WGSL_TYPE_SAMPLER)->kind == WGSL_TYPE_SAMPLER, "sampler");
	check(wgsl_type_at(&types, WGSL_TYPE_SAMPLER_COMPARISON)->kind == WGSL_TYPE_SAMPLER_COMPARISON, "sampler_comparison");
	status = wgsl_type_texture(&types, WGSL_TYPE_F32, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("not a texture", status, why, "this is not a texture type");
	section("rule 16: textures and samplers", &before);

	wgsl_types_release(&types);
}

/* Adds a row to the properties check. */
static void
add_row(
	const char *label,
	uint32_t type,
	const char *wanted)
{
	/* The next row. */
	property_rows[property_count].label = label;
	property_rows[property_count].type = type;
	property_rows[property_count].wanted = wanted;
	property_count++;
}

/* Rule 13: the nine properties of each kind of type. */
static void
test_properties(void)
{
	static const uint16_t bits[PROPERTY_COUNT] = {
		WGSL_TYPE_CONCRETE, WGSL_TYPE_PLAIN, WGSL_TYPE_CREATION_FIXED, WGSL_TYPE_FIXED, WGSL_TYPE_CONSTRUCTIBLE,
		WGSL_TYPE_STORABLE, WGSL_TYPE_HOST_SHAREABLE, WGSL_TYPE_HAS_ATOMIC, WGSL_TYPE_HAS_RUNTIME
	};
	/* C concrete, P plain, K creation-fixed, F fixed, N constructible, S storable, H host-shareable, A atomic, R runtime. */
	static const char letters[] = "CPKFNSHAR";
	struct wgsl_types types;
	struct wgsl_member members[2];
	const char *why;
	char got[PROPERTY_COUNT + 1];
	uint32_t texture;
	uint32_t atomic;
	uint32_t runtime;
	uint16_t flags;
	int index;
	int bit;
	int length;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	why = "";
	atomic = made_atomic(&types, WGSL_TYPE_I32);
	runtime = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_RUNTIME, 0);

	property_count = 0;
	add_row("bool", WGSL_TYPE_BOOL, "CPKFNS");
	add_row("i32", WGSL_TYPE_I32, "CPKFNSH");
	add_row("u32", WGSL_TYPE_U32, "CPKFNSH");
	add_row("f32", WGSL_TYPE_F32, "CPKFNSH");
	add_row("f16", WGSL_TYPE_F16, "CPKFNSH");
	add_row("abstract int", WGSL_TYPE_ABSTRACT_INT, "PKFN");
	add_row("abstract float", WGSL_TYPE_ABSTRACT_FLOAT, "PKFN");
	add_row("vec3f", made_vector(&types, WGSL_TYPE_F32, 3), "CPKFNSH");
	add_row("vec2<bool>", made_vector(&types, WGSL_TYPE_BOOL, 2), "CPKFNS");
	add_row("abstract vector", made_vector(&types, WGSL_TYPE_ABSTRACT_INT, 2), "PKFN");
	add_row("mat2x2f", made_matrix(&types, WGSL_TYPE_F32, 2, 2), "CPKFNSH");
	add_row("abstract matrix", made_matrix(&types, WGSL_TYPE_ABSTRACT_FLOAT, 2, 2), "PKFN");
	add_row("atomic", atomic, "CPKFSHA");
	add_row("fixed array", made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 4), "CPKFNSH");
	add_row("override array", made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_OVERRIDE, 3), "CPFS");
	add_row("runtime array", runtime, "CPSHR");
	add_row("abstract array", made_array(&types, WGSL_TYPE_ABSTRACT_INT, WGSL_COUNT_FIXED, 2), "PKFN");
	members[0] = member_of(WGSL_TYPE_F32, 0, 0);
	members[1] = member_of(made_vector(&types, WGSL_TYPE_F32, 3), 0, 0);
	add_row("structure", made_struct(&types, 1, members, 2), "CPKFNSH");
	members[1] = member_of(atomic, 0, 0);
	add_row("structure with an atomic", made_struct(&types, 2, members, 2), "CPKFSHA");
	members[1] = member_of(runtime, 0, 0);
	add_row("structure with a runtime array", made_struct(&types, 3, members, 2), "CPSHR");
	members[1] = member_of(WGSL_TYPE_BOOL, 0, 0);
	add_row("structure with a bool", made_struct(&types, 4, members, 2), "CPKFNS");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "sampled: %s", why);
	add_row("sampled texture", texture, "CS");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_MULTISAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "multisampled: %s", why);
	add_row("multisampled texture", texture, "CS");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_DEPTH, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "depth: %s", why);
	add_row("depth texture", texture, "CS");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "depth multisampled: %s", why);
	add_row("depth multisampled texture", texture, "CS");
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_STORAGE, WGSL_DIMENSION_2D, 0, WGSL_FORMAT_R32FLOAT, WGSL_ACCESS_READ, &texture, &why);
	check(status == 0, "storage: %s", why);
	add_row("storage texture", texture, "CS");
	add_row("external texture", WGSL_TYPE_TEXTURE_EXTERNAL, "CS");
	add_row("sampler", WGSL_TYPE_SAMPLER, "CS");
	add_row("sampler comparison", WGSL_TYPE_SAMPLER_COMPARISON, "CS");
	add_row("pointer", made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, WGSL_TYPE_F32, WGSL_ACCESS_NONE), "C");
	add_row("reference", made_view(&types, WGSL_TYPE_REFERENCE, WGSL_SPACE_STORAGE, WGSL_TYPE_F32, WGSL_ACCESS_NONE), "C");

	/* Writes the set bits as letters and compares. */
	for (index = 0; index < property_count; index++) {
		flags = wgsl_type_at(&types, property_rows[index].type)->flags;
		length = 0;
		for (bit = 0; bit < PROPERTY_COUNT; bit++) {
			if ((flags & bits[bit]) != 0) {
				got[length] = letters[bit];
				length++;
			}
		}
		got[length] = '\0';
		check(strcmp(got, property_rows[index].wanted) == 0, "%s: wanted %s, got %s", property_rows[index].label, property_rows[index].wanted, got);
	}
	section("rule 13: properties", &before);

	wgsl_types_release(&types);
}

/* Rule 14: every space, type and written access. */
static void
test_places(void)
{
	/*
	 * For each of the twelve types, for each space (function, private,
	 * workgroup, uniform, storage, handle), the accesses that are allowed:
	 * n none written, r read, w write, x read_write.
	 */
	static const char *const allowed[12][6] = {
		{"n", "n", "n", "n", "nrx", ""},	/* f32 */
		{"n", "n", "n", "", "", ""},		/* bool */
		{"", "", "", "", "", ""},		/* abstract int */
		{"", "", "n", "", "x", ""},		/* atomic<u32> */
		{"n", "n", "n", "n", "nrx", ""},	/* array<vec4f,4> */
		{"n", "n", "n", "", "nrx", ""},		/* array<f32,4> */
		{"", "", "", "", "nrx", ""},		/* array<f32> */
		{"", "", "n", "", "", ""},		/* array<u32,override> */
		{"", "", "n", "", "x", ""},		/* struct {atomic<u32>} */
		{"n", "n", "n", "", "", ""},		/* struct {bool} */
		{"", "", "", "", "", "n"},		/* texture_2d<f32> */
		{"", "", "", "", "", "n"}		/* sampler */
	};
	static const char letters[] = "nrwx";
	struct wgsl_types types;
	struct wgsl_member members[1];
	const char *why;
	uint32_t samples[12];
	uint32_t texture;
	uint32_t atomic;
	uint32_t made;
	int combinations;
	int type;
	int space;
	int access;
	int wanted;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	why = "";
	atomic = made_atomic(&types, WGSL_TYPE_U32);
	samples[0] = WGSL_TYPE_F32;
	samples[1] = WGSL_TYPE_BOOL;
	samples[2] = WGSL_TYPE_ABSTRACT_INT;
	samples[3] = atomic;
	samples[4] = made_array(&types, made_vector(&types, WGSL_TYPE_F32, 4), WGSL_COUNT_FIXED, 4);
	samples[5] = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 4);
	samples[6] = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_RUNTIME, 0);
	samples[7] = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_OVERRIDE, 9);
	members[0] = member_of(atomic, 0, 0);
	samples[8] = made_struct(&types, 1, members, 1);
	members[0] = member_of(WGSL_TYPE_BOOL, 0, 0);
	samples[9] = made_struct(&types, 2, members, 1);
	status = wgsl_type_texture(&types, WGSL_TYPE_TEXTURE_SAMPLED, WGSL_DIMENSION_2D, WGSL_TYPE_F32, WGSL_FORMAT_NONE, WGSL_ACCESS_NONE, &texture, &why);
	check(status == 0, "texture: %s", why);
	samples[10] = texture;
	samples[11] = WGSL_TYPE_SAMPLER;

	/* Every one of the 288 combinations. */
	combinations = 0;
	for (type = 0; type < 12; type++) {
		for (space = 0; space < 6; space++) {
			for (access = 0; access < 4; access++) {
				wanted = 0;
				if (strchr(allowed[type][space], letters[access]) != NULL)
					wanted = 1;
				why = "";
				status = wgsl_type_store_check(&types, (enum wgsl_space)(space + 1), samples[type], (enum wgsl_access)access, &why);
				check((status == 0) == wanted, "type %d space %d access %c: status %d %s", type, space + 1, letters[access], status, why);
				combinations++;
			}
		}
	}
	check(combinations == 288, "288 combinations");

	/* The texts, a wrong space or access before a wrong type. */
	status = wgsl_type_store_check(&types, WGSL_SPACE_FUNCTION, samples[10], WGSL_ACCESS_READ, &why);
	check_refusal("access in function", status, why, "only the storage address space takes an access mode");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, WGSL_TYPE_F32, WGSL_ACCESS_READ, &why);
	check_refusal("access in uniform", status, why, "only the storage address space takes an access mode");
	status = wgsl_type_store_check(&types, WGSL_SPACE_STORAGE, WGSL_TYPE_BOOL, WGSL_ACCESS_WRITE, &why);
	check_refusal("storage write", status, why, "a storage buffer cannot be write only");
	status = wgsl_type_store_check(&types, WGSL_SPACE_PRIVATE, atomic, WGSL_ACCESS_NONE, &why);
	check_refusal("private atomic", status, why, "this address space holds only constructible types");
	status = wgsl_type_store_check(&types, WGSL_SPACE_WORKGROUP, samples[6], WGSL_ACCESS_NONE, &why);
	check_refusal("workgroup runtime", status, why, "this address space holds only plain types of a fixed size");
	status = wgsl_type_store_check(&types, WGSL_SPACE_UNIFORM, atomic, WGSL_ACCESS_NONE, &why);
	check_refusal("uniform atomic", status, why, "this type cannot be shared with a buffer");
	status = wgsl_type_store_check(&types, WGSL_SPACE_STORAGE, samples[9], WGSL_ACCESS_NONE, &why);
	check_refusal("storage bool", status, why, "this type cannot be shared with a buffer");
	status = wgsl_type_store_check(&types, WGSL_SPACE_STORAGE, atomic, WGSL_ACCESS_READ, &why);
	check_refusal("storage atomic read", status, why, "an atomic needs the access mode read_write");
	status = wgsl_type_store_check(&types, WGSL_SPACE_HANDLE, WGSL_TYPE_F32, WGSL_ACCESS_NONE, &why);
	check_refusal("handle f32", status, why, "this address space holds only textures and samplers");

	/* The default access modes. */
	check(wgsl_space_access(WGSL_SPACE_FUNCTION) == WGSL_ACCESS_READ_WRITE, "function access");
	check(wgsl_space_access(WGSL_SPACE_PRIVATE) == WGSL_ACCESS_READ_WRITE, "private access");
	check(wgsl_space_access(WGSL_SPACE_WORKGROUP) == WGSL_ACCESS_READ_WRITE, "workgroup access");
	check(wgsl_space_access(WGSL_SPACE_UNIFORM) == WGSL_ACCESS_READ, "uniform access");
	check(wgsl_space_access(WGSL_SPACE_STORAGE) == WGSL_ACCESS_READ, "storage access");
	check(wgsl_space_access(WGSL_SPACE_HANDLE) == WGSL_ACCESS_READ, "handle access");

	/* A view follows the same rules and fills in the default access. */
	made = made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_STORAGE, WGSL_TYPE_I32, WGSL_ACCESS_NONE);
	check(wgsl_type_at(&types, made)->detail == WGSL_ACCESS_READ && wgsl_type_at(&types, made)->count == WGSL_SPACE_STORAGE, "storage pointer");
	status = wgsl_type_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, made, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("pointer to a pointer", status, why, "this address space holds only constructible types");
	status = wgsl_type_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, WGSL_TYPE_I32, WGSL_ACCESS_READ_WRITE, &made, &why);
	check_refusal("function pointer with an access", status, why, "only the storage address space takes an access mode");
	status = wgsl_type_view(&types, WGSL_TYPE_ARRAY, WGSL_SPACE_FUNCTION, WGSL_TYPE_I32, WGSL_ACCESS_NONE, &made, &why);
	check_refusal("an array as a view", status, why, "a view is a pointer or a reference");
	made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_WORKGROUP, samples[7], WGSL_ACCESS_NONE);
	section("rule 14: places", &before);

	wgsl_types_release(&types);
}

/* What makes two types one or two. */
static void
test_identity(void)
{
	struct wgsl_types types;
	struct wgsl_member one[1];
	uint32_t eight;
	uint32_t nine;
	uint32_t unsigned_eight;
	uint32_t override_eight;
	uint32_t override_nine;
	uint32_t runtime;
	uint32_t read;
	uint32_t write;
	uint32_t first;
	uint32_t second;
	static int before;

	wgsl_types_init(&types);
	before = failures;

	/* Arrays: element, count and kind of count. */
	eight = made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_FIXED, 8);
	check(made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_FIXED, 8) == eight, "array<i32,8> once");
	nine = made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_FIXED, 9);
	unsigned_eight = made_array(&types, WGSL_TYPE_U32, WGSL_COUNT_FIXED, 8);
	override_eight = made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_OVERRIDE, 8);
	override_nine = made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_OVERRIDE, 9);
	runtime = made_array(&types, WGSL_TYPE_I32, WGSL_COUNT_RUNTIME, 0);
	check(nine != eight && unsigned_eight != eight && override_eight != eight && override_nine != override_eight && runtime != eight && runtime != override_eight, "arrays differ");
	check(made_vector(&types, WGSL_TYPE_F32, 2) != made_vector(&types, WGSL_TYPE_F32, 3), "vec2 and vec3");
	check(made_matrix(&types, WGSL_TYPE_F32, 2, 3) != made_matrix(&types, WGSL_TYPE_F32, 3, 2), "mat2x3 and mat3x2");

	/* Pointers: space, store and access. */
	read = made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_STORAGE, WGSL_TYPE_I32, WGSL_ACCESS_READ);
	write = made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_STORAGE, WGSL_TYPE_I32, WGSL_ACCESS_READ_WRITE);
	check(read != write, "read and read_write");
	check(made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_STORAGE, WGSL_TYPE_I32, WGSL_ACCESS_NONE) == read, "none is read");
	check(made_view(&types, WGSL_TYPE_REFERENCE, WGSL_SPACE_STORAGE, WGSL_TYPE_I32, WGSL_ACCESS_READ) != read, "pointer and reference");
	check(made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_FUNCTION, WGSL_TYPE_I32, WGSL_ACCESS_NONE) != made_view(&types, WGSL_TYPE_POINTER, WGSL_SPACE_PRIVATE, WGSL_TYPE_I32, WGSL_ACCESS_NONE), "spaces differ");

	/* A structure is its declaration: the same members under another number are another type. */
	one[0] = member_of(WGSL_TYPE_I32, 0, 0);
	first = made_struct(&types, 1, one, 1);
	second = made_struct(&types, 2, one, 1);
	check(first != second, "two structures");
	check(made_struct(&types, 1, one, 1) == first, "one structure");
	section("rule 2: one type, one number", &before);

	wgsl_types_release(&types);
}

/* Rule 12: the number of types, in the order that costs most. */
static void
test_type_count(void)
{
	struct wgsl_types types;
	struct wgsl_member one[1];
	const char *why;
	double started;
	double elapsed;
	uint32_t first;
	uint32_t made;
	uint32_t at;
	uint32_t index;
	int status;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	why = "";

	/* 16,384 arrays with falling counts: each goes in front of all the ones before. */
	started = seconds_now();
	for (index = 0; index < WGSL_MAX_TYPES; index++) {
		status = wgsl_type_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, WGSL_MAX_TYPES - index, &made, &why);
		if (status != 0) {
			check(0, "type %u refused: %s", index, why);
			break;
		}
	}
	elapsed = seconds_now() - started;
	printf("16384 types in the worst order: %.3f s\n", elapsed);
	check(elapsed <= WORST_SECONDS, "the worst order took %.3f s", elapsed);
	check(types.types.count == WGSL_MAX_TYPES, "16384 types");

	/* One more is refused, of every kind that makes a type. */
	check_array_refused(&types, "type 16385", WGSL_TYPE_F32, WGSL_COUNT_FIXED, WGSL_MAX_TYPES + 1U, "a shader cannot have more than 16384 types");
	status = wgsl_type_vector(&types, WGSL_TYPE_F32, 2, &made, &why);
	check_refusal("vector when full", status, why, "a shader cannot have more than 16384 types");
	one[0] = member_of(WGSL_TYPE_F32, 0, 0);
	status = wgsl_type_struct(&types, 1, one, 1, &made, &at, &why);
	check_refusal("structure when full", status, why, "a shader cannot have more than 16384 types");
	check(types.members.count == 0, "a refused structure leaves no members");

	/* The ones that are there are still found. */
	first = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, WGSL_MAX_TYPES);
	check(first == WGSL_FIRST_MADE_TYPE, "the first type");
	made = made_array(&types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, 1);
	check(made == WGSL_FIRST_MADE_TYPE + WGSL_MAX_TYPES - 1U, "the last type");
	section("rule 12: the number of types", &before);

	wgsl_types_release(&types);
}

/* A structure of 1023 members, each of the one before, fifteen times: the size is refused, quickly. */
static void
test_large_structures(void)
{
	static struct wgsl_member members[1023];
	struct wgsl_types types;
	const char *why;
	double started;
	double elapsed;
	uint32_t inner;
	uint32_t made;
	uint32_t at;
	uint32_t level;
	uint32_t index;
	int status;
	int refused;
	static int before;

	wgsl_types_init(&types);
	before = failures;
	why = "";
	refused = 0;
	inner = WGSL_TYPE_F32;
	started = seconds_now();
	for (level = 1; level <= 15; level++) {
		for (index = 0; index < 1023; index++)
			members[index] = member_of(inner, 0, 0);
		status = wgsl_type_struct(&types, level, members, 1023, &made, &at, &why);
		if (status != 0) {
			check_refusal("large structure", status, why, "the type is larger than 4294967295 bytes");
			refused = 1;
			break;
		}
		inner = made;
	}
	elapsed = seconds_now() - started;
	printf("nest of 1023-member structures: refused at level %u, %.3f s\n", level, elapsed);
	check(refused, "a nest of large structures is refused");
	check(elapsed <= NEST_SECONDS, "the nest took %.3f s", elapsed);

	/* 1023 f32 are 4092 bytes, and 1023 times that twice over is 4,282,396,668: the fourth level is too large. */
	check(level == 4, "refused at level 4, was %u", level);
	section("the nest of large structures", &before);

	wgsl_types_release(&types);
}

/* A shader cannot name an abstract type, so no source reaches an array of one. */
static void
test_unspellable(void)
{
	static const char *const sources[2] = {
		"alias a = array<AbstractInt, 2>;",
		"alias a = array<AbstractFloat, 2>;"
	};
	struct wgsl_module *module;
	struct wgsl_names names;
	struct wgsl_error error;
	int index;
	int status;
	static int before;

	before = failures;

	/* Neither name is declared, so the names are refused. */
	for (index = 0; index < 2; index++) {
		status = wgsl_module_read(sources[index], strlen(sources[index]), &module, &error);
		check(status == 0, "%s reads", sources[index]);
		if (status != 0)
			continue;
		status = wgsl_names_resolve(module, &names, &error);
		check(status == EINVAL, "%s: the names are refused", sources[index]);
		if (status == 0)
			wgsl_names_free(&names);
		wgsl_module_free(module);
	}
	section("abstract types cannot be written", &before);
}

/* A number below bound from the generator of the run. */
static uint32_t
random_below(
	uint32_t bound)
{
	static uint64_t state = 0x1234567890abcdefULL;

	/* A xorshift generator, the same on every run. */
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;

	/* The next number. */
	return (uint32_t)(state % bound);
}

/* The slow calculation's rounding up. */
static unsigned __int128
shadow_round_up(
	unsigned __int128 alignment,
	unsigned __int128 value)
{
	/* The first multiple at or after value. */
	return (value + alignment - 1) / alignment * alignment;
}

/* The alignment the uniform address space asks of a type (14.4.5). */
static unsigned __int128
shadow_required(
	const struct shadow *item)
{
	/* Arrays and structures are kept to 16 bytes. */
	if (item->array_or_struct)
		return shadow_round_up(16, item->align);

	/* The others keep their own alignment. */
	return item->align;
}

/* Fills the slow calculation's rows of the scalars. */
static void
shadow_scalars(void)
{
	uint32_t scalar;

	/* bool, i32, u32 and f32 are 4 bytes, f16 2, the abstract ones nothing. */
	for (scalar = WGSL_TYPE_BOOL; scalar <= WGSL_TYPE_ABSTRACT_FLOAT; scalar++) {
		memset(&shadows[scalar], 0, sizeof(shadows[scalar]));
		shadows[scalar].align = 4;
		shadows[scalar].size = 4;
		shadows[scalar].uniform_fits = 1;
		shadows[scalar].concrete = 1;
		shadows[scalar].creation_fixed = 1;
	}
	shadows[WGSL_TYPE_F16].align = 2;
	shadows[WGSL_TYPE_F16].size = 2;
	for (scalar = WGSL_TYPE_ABSTRACT_INT; scalar <= WGSL_TYPE_ABSTRACT_FLOAT; scalar++) {
		shadows[scalar].align = 0;
		shadows[scalar].size = 0;
		shadows[scalar].concrete = 0;
	}
}

/* Compares a made type with what the slow calculation says of it. */
static void
compare_shadow(
	const struct wgsl_types *types,
	uint32_t type,
	const struct shadow *expected)
{
	const struct wgsl_type *item;
	int fits;

	/* Alignment, size, stride, depth and whether the uniform space takes its layout. */
	item = wgsl_type_at(types, type);
	fits = 0;
	if (item->uniform == WGSL_UNIFORM_FITS)
		fits = 1;
	check((unsigned __int128)item->align == expected->align && (unsigned __int128)item->size == expected->size &&
	    (unsigned __int128)item->stride == expected->stride && item->depth == expected->depth,
	    "random type %u kind %u: align %u size %u stride %u depth %u", type, item->kind, item->align, item->size, item->stride, item->depth);
	check(fits == expected->uniform_fits, "random type %u kind %u: uniform %d, wanted %d", type, item->kind, fits, expected->uniform_fits);
}

/* Makes one random type from what the pool holds, and compares the answer with the slow calculation. */
static void
random_call(
	struct wgsl_types *types,
	uint32_t *pool,
	uint32_t *pool_count,
	uint32_t *names,
	long *accepted,
	long *refused)
{
	struct wgsl_member members[RANDOM_MEMBERS];
	const struct wgsl_member *placed;
	struct shadow expected;
	const struct shadow *part;
	const char *why;
	unsigned __int128 offsets[RANDOM_MEMBERS];
	unsigned __int128 sizes[RANDOM_MEMBERS];
	unsigned __int128 end;
	unsigned __int128 largest;
	uint32_t component;
	uint32_t rows;
	uint32_t columns;
	uint32_t element;
	uint32_t count;
	uint32_t made;
	uint32_t at;
	uint32_t member;
	uint32_t later;
	uint32_t choice;
	enum wgsl_count kind;
	int legal;
	int status;

	why = "";
	made = 0;
	legal = 1;
	memset(&expected, 0, sizeof(expected));
	expected.uniform_fits = 1;
	expected.concrete = 1;
	expected.creation_fixed = 1;
	choice = random_below(10);
	if (choice == 0) {
		/* A vector. */
		component = 1U + random_below(7);
		count = 2U + random_below(3);
		part = &shadows[component];
		expected.align = part->align * (count == 2 ? 2 : 4);
		expected.size = part->size * count;
		expected.depth = 1;
		expected.concrete = part->concrete;
		status = wgsl_type_vector(types, component, count, &made, &why);
	} else if (choice == 1) {
		/* A matrix. */
		component = WGSL_TYPE_F32;
		if (random_below(2) == 0)
			component = WGSL_TYPE_F16;
		if (random_below(5) == 0)
			component = WGSL_TYPE_ABSTRACT_FLOAT;
		columns = 2U + random_below(3);
		rows = 2U + random_below(3);
		part = &shadows[component];
		expected.align = part->align * (rows == 2 ? 2 : 4);
		if (expected.align != 0) {
			expected.stride = shadow_round_up(expected.align, part->size * rows);
			expected.size = expected.stride * columns;
		}
		expected.depth = 2;
		expected.concrete = part->concrete;
		status = wgsl_type_matrix(types, component, columns, rows, &made, &why);
	} else if (choice == 2) {
		/* An atomic. */
		component = WGSL_TYPE_I32;
		if (random_below(2) == 0)
			component = WGSL_TYPE_U32;
		expected.align = 4;
		expected.size = 4;
		status = wgsl_type_atomic(types, component, &made, &why);
	} else if (choice < 7) {
		/* An array, mostly of a type made lately so that the nesting grows. */
		element = pool[random_below(*pool_count)];
		if (random_below(3) == 0 && *pool_count > 8)
			element = pool[*pool_count - 1U - random_below(8)];
		part = &shadows[element];
		kind = WGSL_COUNT_FIXED;
		if (random_below(8) == 0)
			kind = WGSL_COUNT_RUNTIME;
		else if (random_below(8) == 0)
			kind = WGSL_COUNT_OVERRIDE;
		count = 1U + random_below(20);
		if (random_below(10) == 0)
			count = 1U + random_below(100000);
		if (random_below(20) == 0)
			count = 1073741820U + random_below(8);
		if (random_below(40) == 0)
			count = 4294967295U - random_below(3);
		if (!part->creation_fixed || (!part->concrete && kind != WGSL_COUNT_FIXED))
			legal = 0;
		expected.depth = part->depth + 1U;
		if (expected.depth > 15)
			legal = 0;
		expected.concrete = part->concrete;
		expected.creation_fixed = 0;
		if (kind == WGSL_COUNT_FIXED)
			expected.creation_fixed = 1;
		expected.runtime_array = kind == WGSL_COUNT_RUNTIME;
		expected.array_or_struct = 1;
		if (part->align != 0) {
			expected.align = part->align;
			expected.stride = shadow_round_up(part->align, part->size);
			if (kind == WGSL_COUNT_RUNTIME)
				expected.size = expected.stride;
			else if (kind == WGSL_COUNT_FIXED)
				expected.size = expected.stride * count;
			if (expected.stride > 4294967295U || expected.size > 4294967295U)
				legal = 0;
			if (expected.stride % 16 != 0 || expected.stride % shadow_required(part) != 0 || !part->uniform_fits)
				expected.uniform_fits = 0;
		}
		status = wgsl_type_array(types, element, kind, count, &made, &why);
	} else {
		/* A structure of up to six members. */
		count = 1U + random_below(RANDOM_MEMBERS);
		expected.array_or_struct = 1;
		expected.structure = 1;
		for (member = 0; member < count; member++) {
			element = pool[random_below(*pool_count)];
			if (random_below(3) == 0 && *pool_count > 8)
				element = pool[*pool_count - 1U - random_below(8)];
			part = &shadows[element];
			members[member] = member_of(element, 0, 0);
			if (random_below(5) == 0)
				members[member].align = 1U << random_below(10);
			if (random_below(20) == 0 && part->align != 0)
				members[member].align = (uint32_t)part->align << 2;
			if (random_below(40) == 0)
				members[member].align = 12;
			if (random_below(6) == 0)
				members[member].size = (uint32_t)part->size + random_below(40);
			if (random_below(60) == 0)
				members[member].size = 4294967295U - random_below(3);
			if (!part->concrete)
				legal = 0;
			if (!part->creation_fixed && !(part->runtime_array && member == count - 1U))
				legal = 0;
			if (!part->creation_fixed)
				expected.creation_fixed = 0;
			if (members[member].align != 0 && ((members[member].align & (members[member].align - 1U)) != 0 || part->align == 0 || members[member].align % part->align != 0))
				legal = 0;
			if (members[member].size != 0 && (part->runtime_array || members[member].size < part->size))
				legal = 0;
			if (part->depth + 1U > expected.depth)
				expected.depth = part->depth + 1U;
		}
		if (expected.depth > 15)
			legal = 0;

		/* The offsets, the size and the uniform rules, from the definitions of 14.4. */
		if (legal) {
			end = 0;
			largest = 1;
			for (member = 0; member < count; member++) {
				part = &shadows[members[member].type];
				sizes[member] = members[member].size != 0 ? members[member].size : part->size;
				offsets[member] = shadow_round_up(members[member].align != 0 ? members[member].align : part->align, end);
				end = offsets[member] + sizes[member];
				if (end > 4294967295U)
					legal = 0;
				if ((members[member].align != 0 ? members[member].align : part->align) > largest)
					largest = members[member].align != 0 ? members[member].align : part->align;
			}
			expected.align = largest;
			expected.size = shadow_round_up(largest, end);
			if (expected.size > 4294967295U)
				legal = 0;
		}
		if (legal) {
			for (member = 0; member < count; member++) {
				part = &shadows[members[member].type];
				if (offsets[member] % shadow_required(part) != 0 || !part->uniform_fits)
					expected.uniform_fits = 0;
				if (!part->structure)
					continue;
				for (later = member + 1U; later < count; later++) {
					if (offsets[later] - offsets[member] < shadow_round_up(16, part->size))
						expected.uniform_fits = 0;
				}
			}
		}
		(*names)++;
		status = wgsl_type_struct(types, *names, members, count, &made, &at, &why);
		if (status == 0 && legal) {
			for (member = 0; member < count; member++) {
				placed = wgsl_member_at(types, made, member);
				check((unsigned __int128)placed->offset == offsets[member], "random member %u offset %u", member, placed->offset);
			}
		}
	}

	/* The table and the calculation agree on whether it is a type. */
	check(status == (legal ? 0 : EINVAL), "random choice %u: status %d (%s), legal %d", choice, status, why, legal);
	if (status != 0) {
		(*refused)++;
		return;
	}
	(*accepted)++;
	if (!legal)
		return;
	compare_shadow(types, made, &expected);
	shadows[made] = expected;
	if (*pool_count < SHADOW_SIZE) {
		pool[*pool_count] = made;
		(*pool_count)++;
	}
}

/* Random types compared with the slow calculation. */
static void
test_random(void)
{
	static uint32_t pool[SHADOW_SIZE];
	struct wgsl_types types;
	uint32_t pool_count;
	uint32_t names;
	uint32_t scalar;
	long call;
	long accepted;
	long refused;
	static int before;

	before = failures;
	accepted = 0;
	refused = 0;
	names = 0;
	pool_count = 0;
	shadow_scalars();
	wgsl_types_init(&types);
	for (call = 0; call < RANDOM_CALLS; call++) {
		/* A new table after each batch, with only the scalars to build from. */
		if (call % RANDOM_PER_TABLE == 0) {
			wgsl_types_release(&types);
			pool_count = 0;
			for (scalar = WGSL_TYPE_BOOL; scalar <= WGSL_TYPE_ABSTRACT_FLOAT; scalar++) {
				pool[pool_count] = scalar;
				pool_count++;
			}
		}
		random_call(&types, pool, &pool_count, &names, &accepted, &refused);
		if (failures - before > 20)
			break;
	}
	wgsl_types_release(&types);
	printf("random types: %ld accepted, %ld refused\n", accepted, refused);
	check(accepted > RANDOM_CALLS / 4 && refused > 1000, "both answers were exercised");
	section("random types against a slow calculation", &before);
}

/* One step of the script whose allocations are failed: makes a type and gives the makers' answer. */
static int
script_step(
	struct wgsl_types *types,
	int step,
	uint32_t *made)
{
	static struct wgsl_member members[24];
	const char *why;
	uint32_t at;
	uint32_t index;
	int status;

	why = "";
	if (step % 4 == 3) {
		/* A structure of many members, so that their array grows. */
		for (index = 0; index < 24; index++)
			members[index] = member_of(WGSL_TYPE_F32, 0, 0);
		status = wgsl_type_struct(types, (uint32_t)step, members, 24, made, &at, &why);
	} else {
		/* An array whose count is the step. */
		status = wgsl_type_array(types, WGSL_TYPE_F32, WGSL_COUNT_FIXED, (uint32_t)step + 1U, made, &why);
	}

	/* The makers' answer. */
	return status;
}

/* Fails each allocation of a script in turn. */
static void
test_allocation_failures(void)
{
	struct wgsl_types types;
	uint32_t numbers[64];
	uint32_t made;
	size_t types_before;
	size_t members_before;
	long failing;
	int step;
	int earlier;
	int status;
	int failed;
	static int before;

	before = failures;
	failing = 1;
	for (;;) {
		wgsl_types_init(&types);
		allocation_countdown = failing;
		failed = 0;
		for (step = 0; step < 64; step++) {
			types_before = types.types.count;
			members_before = types.members.count;
			status = script_step(&types, step, &numbers[step]);
			if (status == 0)
				continue;
			check(status == ENOMEM, "allocation %ld: status %d", failing, status);
			check(types.types.count == types_before && types.members.count == members_before, "allocation %ld left the table changed", failing);
			failed = 1;

			/* The types made before are found again, and the failed step now succeeds. */
			for (earlier = 0; earlier < step; earlier++) {
				status = script_step(&types, earlier, &made);
				check(status == 0 && made == numbers[earlier], "allocation %ld: step %d changed", failing, earlier);
			}
			status = script_step(&types, step, &numbers[step]);
			check(status == 0, "allocation %ld: the step again: %d", failing, status);
		}
		allocation_countdown = 0;
		wgsl_types_release(&types);
		if (!failed)
			break;
		failing++;
	}
	printf("allocation failures tried: %ld\n", failing - 1);
	check(failing > 5, "several allocations were failed");
	section("each allocation failing", &before);
}
