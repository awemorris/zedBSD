/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C17 front end on the i386, ppc32, ppc64 and m68k
 * targets: the type chosen by _Generic for the types that depend on the
 * target, _Alignof, and sizeof, all folded to constants by the front end.
 *
 * Expected values: the type tables of [I386ABI] 2.1 (Table 2.1), [PPC32ABI]
 * 3.1, [ELFV2] 2.1 (Table 2.1) and the m68k table of the tree's decision
 * (every alignment is 2 but a char's), the rules of [C17] 6.4.4.4 (the type
 * of a character constant is int), 6.4.4.2 (the suffixes u, l and L), 6.5.1.1
 * (_Generic), 6.7.2.4 (_Atomic) and Annex G for the complex types' size and
 * alignment (a complex type is two of its base type), and the widths of
 * size_t and ptrdiff_t that follow the size of a pointer.  A long double is a
 * binary64 on these targets by the tree's decision.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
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
 * What a target has, as the type tables give it.
 */
struct target_case {
	const char *name;
	int char_is_signed;
	int size_is_long;		/* size_t is unsigned long and ptrdiff_t long; otherwise unsigned int and int */
	unsigned pointer_size;
	unsigned align_int;
	unsigned align_long_long;
	unsigned align_double;
	unsigned align_long_double;
	unsigned align_pointer;
	unsigned align_atomic_int;
	unsigned align_atomic_long_long;
	unsigned align_complex_double;
	unsigned va_list_size;
	unsigned va_list_align;
	int va_list_kind;		/* what _Generic picks for a pointer to va_list: 1 char **, 2 void **, 3 another type */
};

static unsigned long count_errors(const char *target, const char *source);
static void expect_clean(const char *target, const char *source);
static void test_generic_choices(const struct target_case *entry);
static void test_alignments(const struct target_case *entry);
static void test_sizes(const struct target_case *entry);
static void test_va_list(const struct target_case *entry);

/*
 * Parses source as C17 for a target and counts the errors: 999 when the unit did not open.
 */
static unsigned long
count_errors(
	const char *target,
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* The test library opens every unit as C90, so the standard is set and the lexer is built again. */
	status = fe_test_open(&unit, target, source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return 999;

	unit.options.standard = FE_STD_C17;
	unit.pp_options.standard = PP_STD_C17;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);

	/* Parses the whole unit: a failed _Static_assert is an error. */
	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the count. */
	return errors;
}

/*
 * Checks that source reports no error for the target.
 */
static void
expect_clean(
	const char *target,
	const char *source)
{
	unsigned long errors;

	/* The assertions are the checks. */
	errors = count_errors(target, source);
	CHECK_U64(errors, 0);
	if (errors != 0)
		printf("%s: %lu errors in:\n%s\n", target, errors, source);
}

/*
 * Checks the types _Generic selects.
 */
static void
test_generic_choices(
	const struct target_case *entry)
{
	char source[1024];

	/* size_t is the unsigned type of the size of a pointer and ptrdiff_t its signed partner. */
	sprintf(source,
	    "_Static_assert(_Generic(sizeof(int), unsigned int: %d, unsigned long: %d, default: 0) == 1, \"size_t\");"
	    "_Static_assert(_Generic((char *)0 - (char *)0, int: %d, long: %d, default: 0) == 1, \"ptrdiff_t\");",
	    entry->size_is_long == 0, entry->size_is_long != 0,
	    entry->size_is_long == 0, entry->size_is_long != 0);
	expect_clean(entry->name, source);

	/* wchar_t: 4 bytes and signed on all four targets. */
	expect_clean(entry->name, "_Static_assert(sizeof(L'a') == 4, \"wchar_t size\"); _Static_assert((L'a' - L'a' - 1) < 0, \"wchar_t sign\");");

	/* char is a type of its own, and its sign follows the target. */
	sprintf(source,
	    "_Static_assert(_Generic((char)0, char: 1, signed char: 2, unsigned char: 3, default: 0) == 1, \"char\");"
	    "_Static_assert(((char)-1 < 0) == %d, \"char sign\");"
	    "_Static_assert(_Generic('a', int: 1, char: 2, default: 0) == 1, \"character constant\");",
	    entry->char_is_signed);
	expect_clean(entry->name, source);

	/* The constants: 1.0L is a long double, 1u an unsigned int and 1l a long (not an int, though they have the same size on three targets). */
	expect_clean(entry->name,
	    "_Static_assert(_Generic(1.0L, long double: 1, double: 2, default: 0) == 1, \"long double\");"
	    "_Static_assert(_Generic(1.0, double: 1, float: 2, long double: 3, default: 0) == 1, \"double\");"
	    "_Static_assert(_Generic(1u, unsigned int: 1, unsigned long: 2, int: 3, default: 0) == 1, \"unsigned\");"
	    "_Static_assert(_Generic(1l, long: 1, int: 2, long long: 3, default: 0) == 1, \"long\");"
	    "_Static_assert(_Generic(1ll, long long: 1, long: 2, default: 0) == 1, \"long long\");");
}

/*
 * Checks _Alignof.
 */
static void
test_alignments(
	const struct target_case *entry)
{
	char source[1024];

	/* The fundamental types. */
	sprintf(source,
	    "_Static_assert(_Alignof(char) == 1 && _Alignof(short) == 2, \"small\");"
	    "_Static_assert(_Alignof(int) == %u, \"int\");"
	    "_Static_assert(_Alignof(long long) == %u, \"long long\");"
	    "_Static_assert(_Alignof(double) == %u, \"double\");"
	    "_Static_assert(_Alignof(long double) == %u, \"long double\");"
	    "_Static_assert(_Alignof(void *) == %u, \"pointer\");"
	    "_Static_assert(_Alignof(double _Complex) == %u, \"complex\");",
	    entry->align_int, entry->align_long_long, entry->align_double, entry->align_long_double,
	    entry->align_pointer, entry->align_complex_double);
	expect_clean(entry->name, source);

	/* The atomic types: the size, except where the target keeps the alignment of the type. */
	sprintf(source,
	    "_Static_assert(_Alignof(_Atomic int) == %u, \"atomic int\");"
	    "_Static_assert(_Alignof(_Atomic long long) == %u, \"atomic long long\");"
	    "_Static_assert(_Alignof(_Atomic(struct { char c[3]; })) == 1, \"atomic 3 bytes\");",
	    entry->align_atomic_int, entry->align_atomic_long_long);
	expect_clean(entry->name, source);
}

/*
 * Checks sizeof.
 */
static void
test_sizes(
	const struct target_case *entry)
{
	char source[1024];

	/* The sizes of the type table, and a complex type of two doubles. */
	sprintf(source,
	    "_Static_assert(sizeof(long double) == 8, \"long double\");"
	    "_Static_assert(sizeof(double _Complex) == 16, \"complex double\");"
	    "_Static_assert(sizeof(float _Complex) == 8, \"complex float\");"
	    "_Static_assert(sizeof(void *) == %u, \"pointer\");"
	    "_Static_assert(sizeof(long) == %u, \"long\");"
	    "_Static_assert(sizeof(_Atomic long long) == 8 && sizeof(_Atomic int) == 4, \"atomic\");"
	    "_Static_assert(sizeof(_Atomic(struct { char c[3]; })) == 3, \"atomic 3 bytes\");",
	    entry->pointer_size, entry->pointer_size);
	expect_clean(entry->name, source);
}

/*
 * Checks the size, the alignment and the kind of __builtin_va_list.
 */
static void
test_va_list(
	const struct target_case *entry)
{
	char source[1024];

	/* A pointer on i386, ppc64 and m68k; an array of one 12-byte struct on ppc32. */
	sprintf(source,
	    "_Static_assert(sizeof(__builtin_va_list) == %u, \"va_list size\");"
	    "_Static_assert(_Alignof(__builtin_va_list) == %u, \"va_list align\");"
	    "_Static_assert(_Generic((__builtin_va_list *)0, char **: 1, void **: 2, default: 3) == %d, \"va_list kind\");",
	    entry->va_list_size, entry->va_list_align, entry->va_list_kind);
	expect_clean(entry->name, source);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	/*
	 * i386: char signed, size_t unsigned int, int, long long and double aligned to 4, an atomic
	 * long long to 8.  ppc32: char unsigned, long long and double aligned to 8.  ppc64: char
	 * unsigned, 8-byte long and pointer, size_t unsigned long.  m68k: char signed, every
	 * alignment is 2, an atomic type keeps its type's.
	 */
	static const struct target_case cases[4] = {
		{ "i386", 1, 0, 4, 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 1 },
		{ "ppc32", 0, 0, 4, 4, 8, 8, 8, 4, 4, 8, 8, 12, 4, 3 },
		{ "ppc64", 0, 1, 8, 4, 8, 8, 8, 8, 4, 8, 8, 8, 8, 1 },
		{ "m68k", 1, 0, 4, 2, 2, 2, 2, 2, 2, 2, 2, 4, 2, 2 }
	};
	size_t index;
	int status;

	/* Runs the tests on each target. */
	for (index = 0; index < 4; index++) {
		test_generic_choices(&cases[index]);
		test_alignments(&cases[index]);
		test_sizes(&cases[index]);
		test_va_list(&cases[index]);
	}

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c17_targets");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
