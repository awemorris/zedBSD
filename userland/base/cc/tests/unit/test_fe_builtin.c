/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the builtins and attributes.
 *
 * The attribute cases read declarations and compare the layout of the tags,
 * the attributes the symbols hold, and what the module's symbols and
 * objects carry (weak, visibility, section, used and the alignment, also
 * when a later declaration adds the attribute to an earlier one).  The
 * builtin cases type one call in a function and look at the typed node; the
 * constants the infinity and NaN builtins fold to are compared with the
 * encodings of IEEE 754 binary32, binary64, binary128 and the x87 80-bit
 * extended format.
 *
 * Values referenced: GCC's documented meaning of the attributes (packed
 * removes padding, aligned only raises, aligned alone is the target's
 * largest alignment); [X64] 3.1.2, [AAPCS64] and [RVPSABI] for the sizes
 * and alignments; IEEE 754 for the infinity and the quiet NaN; [C90]
 * 7.1.6 for offsetof; every expected value is derived by hand.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

static int open_unit(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);
static unsigned long errors_of(const char *target, const char *source, unsigned flags);
static unsigned long warnings_of(const char *target, const char *source, unsigned flags);
static void diagnostics_of(const char *target, const char *source, unsigned flags, int pedantic_errors, unsigned long *errors, unsigned long *warnings);
static const char *expr_type_text(const struct fe_expr *expr);
static const struct fe_record *tag_record_of(struct fe_test_unit *unit, const char *tag);
static const struct fe_symbol *symbol_of(struct fe_test_unit *unit, const char *name);
static const struct ir_symbol *find_object(const struct fe_test_unit *unit, const char *name);
static void check_record(const char *target, const char *source, const char *tag, uint64_t size, unsigned align);
static const struct fe_expr *open_expression(struct fe_test_unit *unit, const char *target, const char *declarations, const char *expression, unsigned flags);
static void check_expression_type(const char *target, const char *declarations, const char *expression, const char *expected);
static void check_float_image(const char *target, const char *source, const char *name, size_t size, const unsigned char *bytes);

/*
 * One tag with an attribute and the size and alignment it must have on
 * every target (the three LP64 targets agree on these types).
 */
struct record_case {
	const char *source;
	const char *tag;
	uint64_t size;
	unsigned align;
};

/*
 * The attributes that change the layout of a tag.  packed removes the
 * padding and the alignment of the members; aligned raises the alignment
 * of the tag, and the size is a multiple of it; aligned alone is the
 * largest alignment of the target, 16.
 */
static const struct record_case record_cases[] = {
	{ "struct __attribute__((packed)) P { char c; int i; };", "P", 5, 1 },
	{ "struct Q { char c; int i; } __attribute__((packed, aligned(4)));", "Q", 8, 4 },
	{ "struct R { char c; } __attribute__((aligned(8)));", "R", 8, 8 },
	{ "struct S { int i; } __attribute__((aligned));", "S", 16, 16 },
	{ "struct __attribute__((__packed__)) T { char c; short s; };", "T", 3, 1 },
	{ "union __attribute__((packed)) U { char c; int i; };", "U", 4, 1 },
	{ "struct V { long l; } __attribute__((aligned(2)));", "V", 8, 8 },
	{ "struct __attribute__((aligned(32))) W { char c; };", "W", 32, 32 },
	{ "struct X { char c; int i; };", "X", 8, 4 },
	{ "struct __attribute__((__aligned__(16), __packed__)) Y { char c; int i; };", "Y", 16, 16 },
	{ "struct Z { char c; } __attribute__((aligned(sizeof(long) * 2)));", "Z", 16, 16 },
	{ "struct __attribute__((aligned(16))) A2 { char c; } __attribute__((aligned(4)));", "A2", 16, 16 }
};

/* Checks builtin attributes. */
static void
test_builtin_attributes(void)
{
	struct fe_test_unit unit;
	struct fe_symbol symbol;
	struct fe_attrs attrs;
	const struct fe_record *record;
	const struct fe_symbol *found;
	const struct ir_symbol *object;
	static const char *const targets[] = { "x86_64", "arm64", "riscv64" };
	size_t target_index;
	size_t index;
	int status;

	/* The layout attributes give the same size and alignment on the three targets. */
	for (target_index = 0; target_index < 3; target_index++) {
		for (index = 0; index < sizeof(record_cases) / sizeof(record_cases[0]); index++)
			check_record(targets[target_index], record_cases[index].source, record_cases[index].tag, record_cases[index].size, record_cases[index].align);
	}

	/* The attributes a declaration gives its symbol, with and without the underscores around the name. */
	status = open_unit(&unit, "x86_64",
	                   "int w __attribute__((weak));\n"
	                   "__attribute__((visibility(\"hidden\"))) int h;\n"
	                   "__attribute__((section(\".foo\"))) int s;\n"
	                   "int u __attribute__((used));\n"
	                   "int al __attribute__((aligned(32)));\n"
	                   "int pa __attribute__((__visibility__(\"protected\"), __aligned__(64)));\n"
	                   "int ws __attribute__((__weak__)) __attribute__((__used__));\n"
	                   "int plain;\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);

	found = symbol_of(&unit, "w");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.weak, 1);
		CHECK_I64(found->attrs.has_visibility, 0);
		CHECK(found->attrs.section == NULL);
		CHECK_I64(found->attrs.used, 0);
		CHECK_U64(found->attrs.aligned, 0);
	}

	found = symbol_of(&unit, "h");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.has_visibility, 1);
		CHECK_U64(found->attrs.visibility, ZC_STV_HIDDEN);
		CHECK_I64(found->attrs.weak, 0);
	}

	found = symbol_of(&unit, "s");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK(found->attrs.section != NULL);
		if (found->attrs.section != NULL)
			CHECK_STR(found->attrs.section, ".foo");
	}

	found = symbol_of(&unit, "u");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_I64(found->attrs.used, 1);

	found = symbol_of(&unit, "al");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->attrs.aligned, 32);

	found = symbol_of(&unit, "pa");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_U64(found->attrs.visibility, ZC_STV_PROTECTED);
		CHECK_U64(found->attrs.aligned, 64);
	}

	found = symbol_of(&unit, "ws");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.weak, 1);
		CHECK_I64(found->attrs.used, 1);
	}

	found = symbol_of(&unit, "plain");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.weak, 0);
		CHECK_I64(found->attrs.has_visibility, 0);
		CHECK(found->attrs.section == NULL);
		CHECK_I64(found->attrs.used, 0);
		CHECK_U64(found->attrs.aligned, 0);
	}

	fe_test_close(&unit);

	/* The four visibilities map to the ELF values of st_other. */
	status = open_unit(&unit, "x86_64",
	                   "int v0 __attribute__((visibility(\"default\")));\n"
	                   "int v1 __attribute__((visibility(\"internal\")));\n"
	                   "int v2 __attribute__((visibility(\"hidden\")));\n"
	                   "int v3 __attribute__((visibility(\"protected\")));\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	found = symbol_of(&unit, "v0");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.has_visibility, 1);
		CHECK_U64(found->attrs.visibility, 0);
	}

	found = symbol_of(&unit, "v1");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->attrs.visibility, 1);

	found = symbol_of(&unit, "v2");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->attrs.visibility, 2);

	found = symbol_of(&unit, "v3");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->attrs.visibility, 3);

	fe_test_close(&unit);

	/* A function that does not return is noreturn however the name is spelled, and without a diagnostic. */
	status = open_unit(&unit, "x86_64",
	                   "void d(void) __attribute__((__noreturn__));\n"
	                   "void e(void) __attribute__((noreturn));\n"
	                   "void f(void);\n",
	                   FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	found = symbol_of(&unit, "d");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_I64(found->attrs.noreturn, 1);
		CHECK_I64(found->is_noreturn, 1);
	}

	found = symbol_of(&unit, "e");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_I64(found->is_noreturn, 1);

	found = symbol_of(&unit, "f");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_I64(found->is_noreturn, 0);

	fe_test_close(&unit);

	/* The attributes that have no effect are read, with their arguments, and are not diagnosed. */
	CHECK_U64(errors_of("x86_64", "int p1(const char *, ...) __attribute__((format(printf, 1, 2)));\n"
	                              "void *p2(int) __attribute__((malloc, nonnull(1), warn_unused_result));\n"
	                              "int p3(int) __attribute__((const, pure, always_inline, noinline, cold, hot));\n"
	                              "int p4 __attribute__((unused, deprecated));\n"
	                              "int p5(int) __attribute__((returns_twice, format_arg(1), sentinel));\n"
	                              "int p6(int) __attribute__((__const__, __pure__));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("x86_64", "int p1(const char *, ...) __attribute__((format(printf, 1, 2)));\n"
	                                "void *p2(int) __attribute__((malloc, nonnull(1), warn_unused_result));\n"
	                                "int p3(int) __attribute__((const, pure, always_inline, noinline, cold, hot));\n"
	                                "int p4 __attribute__((unused, deprecated));\n"
	                                "int p5(int) __attribute__((returns_twice, format_arg(1), sentinel));\n"
	                                "int p6(int) __attribute__((__const__, __pure__));\n", FE_TEST_SYNTAX_ONLY), 0);

	/* Only a name with the underscores on both ends is stripped; one with them on one end is another name. */
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((__weak));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((weak__));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((__weak__));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((xxweak__));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((__weakxx));\n", FE_TEST_SYNTAX_ONLY), 1);

	/* An argument list after an attribute that takes none is read and dropped, and two alignments leave the larger. */
	CHECK_U64(errors_of("x86_64", "int a __attribute__((weak(1), used(2, 3), packed(), noreturn(4)));\n", FE_TEST_SYNTAX_ONLY), 0);
	status = open_unit(&unit, "x86_64", "int a __attribute__((aligned(16), aligned(4)));\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	found = symbol_of(&unit, "a");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_U64(found->attrs.aligned, 16);

	fe_test_close(&unit);

	/* An attribute of another compiler is warned about once and read past, with its arguments. */
	CHECK_U64(warnings_of("x86_64", "__attribute__((bogus)) int b;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "__attribute__((bogus)) int b;\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(warnings_of("x86_64", "int b __attribute__((bogus(1, (2)), weak));\n", FE_TEST_SYNTAX_ONLY), 1);
	status = open_unit(&unit, "x86_64", "int b __attribute__((bogus(1, (2)), weak));\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	found = symbol_of(&unit, "b");
	CHECK(found != NULL);
	if (found != NULL)
		CHECK_I64(found->attrs.weak, 1);

	CHECK(symbol_of(&unit, "after") != NULL);
	fe_test_close(&unit);

	/* The attributes the compiler cannot honor are errors, one for each, and the declaration is kept. */
	CHECK_U64(errors_of("x86_64", "__attribute__((alias(\"x\"))) int a;\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "void c(void) __attribute__((constructor));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "void c2(void) __attribute__((destructor(101)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int c3 __attribute__((cleanup(c)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int c4 __attribute__((vector_size(16)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int c5 __attribute__((mode(DI)));\n", FE_TEST_SYNTAX_ONLY), 1);
	status = open_unit(&unit, "x86_64", "__attribute__((alias(\"x\"))) int a;\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK(symbol_of(&unit, "a") != NULL);
	CHECK(symbol_of(&unit, "after") != NULL);
	fe_test_close(&unit);

	/* A wrong value is one error and the attribute is dropped, the declaration stays. */
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(3)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(0)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(1.5)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(1073741824)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(268435456)));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "int n; int a __attribute__((aligned(n)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((visibility(\"bogus\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((visibility(1)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((visibility));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((section(1)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((section(\"\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((section(L\"x\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((aligned(L\"x\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	status = open_unit(&unit, "x86_64", "int a __attribute__((aligned(3), weak));\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	found = symbol_of(&unit, "a");
	CHECK(found != NULL);
	if (found != NULL) {
		CHECK_U64(found->attrs.aligned, 0);
		CHECK_I64(found->attrs.weak, 1);
	}

	CHECK(symbol_of(&unit, "after") != NULL);
	fe_test_close(&unit);

	/* An empty list, a list with an empty position and a list written twice are read. */
	CHECK_U64(errors_of("x86_64", "int a __attribute__(());\nint b __attribute__((weak,));\nint c __attribute__((,weak));\nint d __attribute__((weak)) __attribute__((used));\n", FE_TEST_SYNTAX_ONLY), 0);

	/* A broken list is an error and the next declaration is still read. */
	status = open_unit(&unit, "x86_64", "int a __attribute__((weak;\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK(fe_test_error_count(&unit) >= 1);
	CHECK(symbol_of(&unit, "after") != NULL);
	fe_test_close(&unit);
	CHECK(errors_of("x86_64", "int a __attribute__(weak);\n", FE_TEST_SYNTAX_ONLY) >= 1);

	/* A list that cannot be read is skipped to its closing parentheses: one error, and the declarations after it are read. */
	status = open_unit(&unit, "x86_64", "int a __attribute__((1)), b;\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 1);
	CHECK(symbol_of(&unit, "after") != NULL);
	fe_test_close(&unit);

	/* The reader of the lists says whether it could read them: 0 for well-formed lists, -1 for a broken one. */
	status = open_unit(&unit, "x86_64", "__attribute__((weak)) __attribute__((used, aligned(8))) int a;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	memset(&attrs, 0, sizeof(attrs));
	CHECK_I64(fe_builtin_parse_attributes(&unit.ctx, &attrs), 0);
	CHECK_I64(attrs.weak, 1);
	CHECK_I64(attrs.used, 1);
	CHECK_U64(attrs.aligned, 8);
	CHECK_I64(fe_accept_keyword(&unit.ctx.lexer, FE_KW_INT), 1);
	fe_test_close(&unit);

	status = open_unit(&unit, "x86_64", "__attribute__((1)) int a;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	memset(&attrs, 0, sizeof(attrs));
	CHECK_I64(fe_builtin_parse_attributes(&unit.ctx, &attrs), -1);
	CHECK_I64(fe_accept_keyword(&unit.ctx.lexer, FE_KW_INT), 1);
	fe_test_close(&unit);
	CHECK(errors_of("x86_64", "int a __attribute__((1));\n", FE_TEST_SYNTAX_ONLY) >= 1);

	/* The attributes reach the module's symbols: weak, visibility, section, used and the alignment of a defined object. */
	status = open_unit(&unit, "x86_64",
	                   "int mw __attribute__((weak)) = 1;\n"
	                   "int mh __attribute__((visibility(\"hidden\"))) = 2;\n"
	                   "int mp __attribute__((visibility(\"protected\"))) = 3;\n"
	                   "int mi __attribute__((visibility(\"internal\"))) = 4;\n"
	                   "int ms __attribute__((section(\".foo\"))) = 5;\n"
	                   "int mu __attribute__((used)) = 6;\n"
	                   "int ma __attribute__((aligned(32))) = 7;\n"
	                   "int mm __attribute__((weak, used, section(\".bar\"), aligned(64), visibility(\"hidden\"))) = 8;\n"
	                   "int mn = 9;\n",
	                   0);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);

	object = find_object(&unit, "mw");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->weak, 1);
		CHECK_I64(object->keep, 0);
		CHECK(object->section == NULL);
		CHECK_U64(object->visibility, ZC_STV_DEFAULT);
		CHECK_U64(object->align, 4);
	}

	object = find_object(&unit, "mh");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_U64(object->visibility, ZC_STV_HIDDEN);
		CHECK_I64(object->weak, 0);
	}

	object = find_object(&unit, "mp");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_U64(object->visibility, ZC_STV_PROTECTED);

	object = find_object(&unit, "mi");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_U64(object->visibility, ZC_STV_INTERNAL);

	object = find_object(&unit, "ms");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK(object->section != NULL);
		if (object->section != NULL)
			CHECK_STR(object->section, ".foo");
	}

	object = find_object(&unit, "mu");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_I64(object->keep, 1);

	object = find_object(&unit, "ma");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_U64(object->align, 32);

	object = find_object(&unit, "mm");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->weak, 1);
		CHECK_I64(object->keep, 1);
		CHECK_U64(object->align, 64);
		CHECK_U64(object->visibility, ZC_STV_HIDDEN);
		CHECK(object->section != NULL);
		if (object->section != NULL)
			CHECK_STR(object->section, ".bar");
	}

	object = find_object(&unit, "mn");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->weak, 0);
		CHECK_I64(object->keep, 0);
		CHECK(object->section == NULL);
		CHECK_U64(object->visibility, ZC_STV_DEFAULT);
		CHECK_U64(object->align, 4);
	}

	fe_test_close(&unit);

	/* An attribute written on a later declaration of the same name reaches the symbol of the definition. */
	status = open_unit(&unit, "x86_64",
	                   "extern int rw;\n"
	                   "int rw __attribute__((weak)) = 1;\n"
	                   "extern int rh __attribute__((visibility(\"hidden\")));\n"
	                   "int rh = 2;\n"
	                   "extern int rs __attribute__((section(\".bar\")));\n"
	                   "int rs __attribute__((aligned(64))) = 3;\n"
	                   "extern int ru;\n"
	                   "int ru __attribute__((used)) = 4;\n"
	                   "extern int rr __attribute__((weak));\n"
	                   "extern int rr __attribute__((visibility(\"protected\")));\n"
	                   "int rr = 5;\n",
	                   0);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);

	object = find_object(&unit, "rw");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_I64(object->weak, 1);

	object = find_object(&unit, "rh");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_U64(object->visibility, ZC_STV_HIDDEN);

	object = find_object(&unit, "rs");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK(object->section != NULL);
		if (object->section != NULL)
			CHECK_STR(object->section, ".bar");

		CHECK_U64(object->align, 64);
	}

	object = find_object(&unit, "ru");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_I64(object->keep, 1);

	object = find_object(&unit, "rr");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->weak, 1);
		CHECK_U64(object->visibility, ZC_STV_PROTECTED);
	}

	fe_test_close(&unit);

	/* A function the attributes name is a module symbol too once it is defined or referenced; its weak and visibility are written to it. */
	status = open_unit(&unit, "x86_64",
	                   "int fw(void) __attribute__((weak));\n"
	                   "int fv(void) __attribute__((visibility(\"hidden\")));\n"
	                   "int (*pf)(void) = fw;\n"
	                   "int (*pg)(void) = fv;\n",
	                   0);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	object = find_object(&unit, "fw");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_I64(object->weak, 1);

	object = find_object(&unit, "fv");
	CHECK(object != NULL);
	if (object != NULL)
		CHECK_U64(object->visibility, ZC_STV_HIDDEN);

	fe_test_close(&unit);

	/* Applying the attributes of a declaration to a symbol adds to what it has: flags stay, the larger alignment wins, the later visibility and section replace. */
	status = open_unit(&unit, "x86_64", "int dummy;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	memset(&symbol, 0, sizeof(symbol));
	memset(&attrs, 0, sizeof(attrs));
	symbol.attrs.aligned = 16;
	symbol.attrs.section = ".one";
	attrs.weak = 1;
	attrs.used = 1;
	attrs.aligned = 8;
	attrs.has_visibility = 1;
	attrs.visibility = ZC_STV_HIDDEN;
	attrs.section = ".two";
	attrs.noreturn = 1;
	fe_builtin_apply_symbol_attrs(&unit.ctx, &symbol, &attrs);
	CHECK_I64(symbol.attrs.weak, 1);
	CHECK_I64(symbol.attrs.used, 1);
	CHECK_U64(symbol.attrs.aligned, 16);
	CHECK_I64(symbol.attrs.has_visibility, 1);
	CHECK_U64(symbol.attrs.visibility, ZC_STV_HIDDEN);
	CHECK_STR(symbol.attrs.section, ".two");
	CHECK_I64(symbol.attrs.noreturn, 1);
	CHECK_I64(symbol.is_noreturn, 1);

	/* An attribute set without a section keeps the earlier section and a smaller alignment does not lower the larger. */
	memset(&attrs, 0, sizeof(attrs));
	attrs.aligned = 4;
	fe_builtin_apply_symbol_attrs(&unit.ctx, &symbol, &attrs);
	CHECK_STR(symbol.attrs.section, ".two");
	CHECK_U64(symbol.attrs.aligned, 16);
	CHECK_I64(symbol.attrs.weak, 1);
	fe_test_close(&unit);

	/* The attributes of a tag whose members are laid out already change nothing; those of a tag still open do. */
	status = open_unit(&unit, "x86_64", "struct Done { char c; int i; };\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	record = tag_record_of(&unit, "Done");
	CHECK(record != NULL);
	if (record != NULL) {
		memset(&attrs, 0, sizeof(attrs));
		attrs.packed = 1;
		attrs.aligned = 32;
		fe_builtin_apply_record_attrs(&unit.ctx, (struct fe_record *)record, &attrs);
		CHECK_I64(record->packed, 0);
		CHECK_U64(record->forced_align, 0);
		CHECK_U64(record->size, 8);
	}

	fe_test_close(&unit);
}

/* Checks builtin functions. */
static void
test_builtin_functions(void)
{
	static const unsigned char inf_float[4] = { 0x00, 0x00, 0x80, 0x7f };
	static const unsigned char nan_float[4] = { 0x00, 0x00, 0xc0, 0x7f };
	static const unsigned char inf_double[8] = { 0, 0, 0, 0, 0, 0, 0xf0, 0x7f };
	static const unsigned char nan_double[8] = { 0, 0, 0, 0, 0, 0, 0xf8, 0x7f };
	static const unsigned char inf_x87[16] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x7f, 0, 0, 0, 0, 0, 0 };
	static const unsigned char nan_x87[16] = { 0, 0, 0, 0, 0, 0, 0, 0xc0, 0xff, 0x7f, 0, 0, 0, 0, 0, 0 };
	static const unsigned char inf_quad[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x7f };
	static const unsigned char nan_quad[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x7f };
	static const unsigned char minus_inf_float[4] = { 0x00, 0x00, 0x80, 0xff };
	struct fe_test_unit unit;
	const struct fe_expr *expr;
	const struct fe_symbol *function;
	size_t index;
	int status;

	/* The byte swaps take any integer and give the unsigned type of their width. */
	check_expression_type("x86_64", "", "__builtin_bswap16(1)", "unsigned short");
	check_expression_type("x86_64", "", "__builtin_bswap32(1)", "unsigned int");
	check_expression_type("x86_64", "", "__builtin_bswap64(1)", "unsigned long");
	check_expression_type("arm64", "", "__builtin_bswap64(1)", "unsigned long");
	check_expression_type("riscv64", "", "__builtin_bswap16(1)", "unsigned short");
	check_expression_type("x86_64", "char c = 1; long l = 2;", "__builtin_bswap32(c)", "unsigned int");
	check_expression_type("x86_64", "char c = 1; long l = 2;", "__builtin_bswap16(l)", "unsigned short");
	check_expression_type("x86_64", "enum E { A } e = A;", "__builtin_bswap32(e)", "unsigned int");

	/* The argument is used for its value: a qualifier of the object does not stay on it. */
	expr = open_expression(&unit, "x86_64", "const unsigned int cu = 1;", "__builtin_bswap32(cu)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_U64(expr->arg_count, 1);
		CHECK_STR(expr_type_text(expr->args[0]), "unsigned int");
	}

	fe_test_close(&unit);

	/* The argument of a byte swap is converted to the unsigned type of the swap, which the typed node shows. */
	expr = open_expression(&unit, "x86_64", "long l = 2;", "__builtin_bswap32(l)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_BUILTIN_CALL);
		CHECK_I64(expr->builtin, FE_BUILTIN_BSWAP32);
		CHECK_U64(expr->arg_count, 1);
		CHECK_I64(expr->is_lvalue, 0);
		CHECK_I64(expr->args[0]->kind, FE_E_CONVERT);
		CHECK_STR(expr_type_text(expr->args[0]), "unsigned int");
	}

	fe_test_close(&unit);

	/* The infinities fold to floating constants of the type of their suffix; the constant says which floating type it is. */
	expr = open_expression(&unit, "x86_64", "", "__builtin_inff()", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_FLOAT);
		CHECK_I64(expr->float_value.kind, ZC_FP_INFINITE);
		CHECK_I64(expr->float_value.negative, 0);
		CHECK_STR(expr_type_text(expr), "float");
		CHECK_I64(expr->float_type, FE_FCT_FLOAT);
	}

	fe_test_close(&unit);

	expr = open_expression(&unit, "x86_64", "", "__builtin_huge_val()", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_FLOAT);
		CHECK_I64(expr->float_value.kind, ZC_FP_INFINITE);
		CHECK_STR(expr_type_text(expr), "double");
		CHECK_I64(expr->float_type, FE_FCT_DOUBLE);
	}

	fe_test_close(&unit);

	expr = open_expression(&unit, "x86_64", "", "__builtin_huge_vall()", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_FLOAT);
		CHECK_I64(expr->float_value.kind, ZC_FP_INFINITE);
		CHECK_STR(expr_type_text(expr), "long double");
		CHECK_I64(expr->float_type, FE_FCT_LONG_DOUBLE);
	}

	fe_test_close(&unit);

	/* The NaNs fold to quiet NaNs; their argument must be a string literal and is not read. */
	expr = open_expression(&unit, "x86_64", "", "__builtin_nanf(\"\")", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_FLOAT);
		CHECK_I64(expr->float_value.kind, ZC_FP_NAN);
		CHECK_I64(expr->float_value.negative, 0);
		CHECK_STR(expr_type_text(expr), "float");
	}

	fe_test_close(&unit);

	expr = open_expression(&unit, "x86_64", "", "__builtin_nan(\"0x12\")", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->float_value.kind, ZC_FP_NAN);
		CHECK_STR(expr_type_text(expr), "double");
	}

	fe_test_close(&unit);

	expr = open_expression(&unit, "x86_64", "", "__builtin_nanl(\"\")", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->float_value.kind, ZC_FP_NAN);
		CHECK_STR(expr_type_text(expr), "long double");
	}

	fe_test_close(&unit);

	/* The folded constants are the encodings of IEEE 754 in the data of an object, on each target. */
	check_float_image("x86_64", "static float f = __builtin_inff();", "f", 4, inf_float);
	check_float_image("x86_64", "static float f = __builtin_huge_valf();", "f", 4, inf_float);
	check_float_image("x86_64", "static float f = __builtin_nanf(\"\");", "f", 4, nan_float);
	check_float_image("x86_64", "static float f = -__builtin_inff();", "f", 4, minus_inf_float);
	check_float_image("x86_64", "static double d = __builtin_inf();", "d", 8, inf_double);
	check_float_image("x86_64", "static double d = __builtin_huge_val();", "d", 8, inf_double);
	check_float_image("x86_64", "static double d = __builtin_nan(\"\");", "d", 8, nan_double);
	check_float_image("x86_64", "static long double d = __builtin_infl();", "d", 16, inf_x87);
	check_float_image("x86_64", "static long double d = __builtin_nanl(\"\");", "d", 16, nan_x87);
	check_float_image("arm64", "static float f = __builtin_inff();", "f", 4, inf_float);
	check_float_image("arm64", "static double d = __builtin_nan(\"\");", "d", 8, nan_double);
	check_float_image("arm64", "static long double d = __builtin_infl();", "d", 16, inf_quad);
	check_float_image("arm64", "static long double d = __builtin_nanl(\"\");", "d", 16, nan_quad);
	check_float_image("riscv64", "static float f = __builtin_nanf(\"\");", "f", 4, nan_float);
	check_float_image("riscv64", "static double d = __builtin_huge_val();", "d", 8, inf_double);
	check_float_image("riscv64", "static long double d = __builtin_huge_vall();", "d", 16, inf_quad);
	check_float_image("riscv64", "static long double d = __builtin_nanl(\"x\");", "d", 16, nan_quad);

	/* alloca takes a size and gives a pointer to void, and the function that calls it says so. */
	check_expression_type("x86_64", "", "__builtin_alloca(16)", "pointer to void");
	check_expression_type("x86_64", "char c = 1;", "__builtin_alloca(c)", "pointer to void");
	expr = open_expression(&unit, "x86_64", "char c = 1;", "__builtin_alloca(c)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_BUILTIN_CALL);
		CHECK_I64(expr->builtin, FE_BUILTIN_ALLOCA);
		CHECK_STR(expr_type_text(expr->args[0]), "unsigned long");
	}

	fe_test_close(&unit);
	status = open_unit(&unit, "x86_64", "void t(void) { (__builtin_alloca(16)); }\nvoid u(void) { }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	function = symbol_of(&unit, "t");
	CHECK(function != NULL);
	if (function != NULL && function->function != NULL)
		CHECK_I64(function->function->calls_alloca, 1);

	function = symbol_of(&unit, "u");
	CHECK(function != NULL);
	if (function != NULL && function->function != NULL)
		CHECK_I64(function->function->calls_alloca, 0);

	fe_test_close(&unit);

	/* expect gives its first argument as a long; the first may be a pointer. */
	check_expression_type("x86_64", "int x = 1;", "__builtin_expect(x, 0)", "long");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_expect(p != 0, 1)", "long");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_expect((long)p, 1)", "long");
	expr = open_expression(&unit, "x86_64", "int x = 1;", "__builtin_expect(x, 0)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_BUILTIN_CALL);
		CHECK_I64(expr->builtin, FE_BUILTIN_EXPECT);
		CHECK_U64(expr->arg_count, 2);
		CHECK_STR(expr_type_text(expr->args[0]), "long");
		CHECK_STR(expr_type_text(expr->args[1]), "long");
	}

	fe_test_close(&unit);

	/* A wrong number of arguments or one of the wrong kind is one error. */
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_bswap32(); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_bswap32(1, 2); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_bswap32(1.5); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_bswap32(\"x\"); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_inff(1); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_nanf(); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_nanf(3); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_nan(\"a\", \"b\"); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_alloca(); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_alloca(1.5); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_expect(1); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_expect(1, 1.5); }\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "struct S { int a; } s; void t(void) { __builtin_expect(s, 1); }\n", FE_TEST_NO_CODEGEN), 1);

	/* A mistake in an argument is reported once and does not add another for the call. */
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_bswap32(undeclared_name); }\n", FE_TEST_NO_CODEGEN), 1);

	/* A name that begins with __builtin_ and is not a builtin of this compiler is an error and is not declared implicitly. */
	CHECK_U64(errors_of("x86_64", "void t(void) { __builtin_nope(1); }\n", FE_TEST_NO_CODEGEN), 1);
	status = open_unit(&unit, "x86_64", "void t(void) { __builtin_nope(1); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_I64(fe_test_diag_contains(&unit, "unsupported builtin"), 1);
	fe_test_close(&unit);

	/* The lookup finds the builtins by their names and nothing else. */
	status = open_unit(&unit, "x86_64", "int dummy;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_bswap16"), FE_BUILTIN_BSWAP16);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_bswap32"), FE_BUILTIN_BSWAP32);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_bswap64"), FE_BUILTIN_BSWAP64);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_inff"), FE_BUILTIN_INFF);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_inf"), FE_BUILTIN_INF);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_infl"), FE_BUILTIN_INFL);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_huge_valf"), FE_BUILTIN_HUGE_VALF);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_huge_val"), FE_BUILTIN_HUGE_VAL);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_huge_vall"), FE_BUILTIN_HUGE_VALL);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_nanf"), FE_BUILTIN_NANF);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_nan"), FE_BUILTIN_NAN);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_nanl"), FE_BUILTIN_NANL);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_alloca"), FE_BUILTIN_ALLOCA);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_expect"), FE_BUILTIN_EXPECT);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_nope"), FE_BUILTIN_NONE);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "bswap32"), FE_BUILTIN_NONE);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "__builtin_bswap"), FE_BUILTIN_NONE);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, ""), FE_BUILTIN_NONE);
	CHECK_I64(fe_builtin_lookup(&unit.ctx, "printf"), FE_BUILTIN_NONE);
	fe_test_close(&unit);

	/* A name that is declared by the program is its own function, not a builtin, so only an undeclared one is looked up. */
	CHECK_U64(errors_of("x86_64", "int __builtin_nope(int); void t(void) { __builtin_nope(1); }\n", FE_TEST_NO_CODEGEN), 0);

	/* An ordinary function is not touched by the builtin lookup, and a call of an undeclared one is declared implicitly. */
	index = errors_of("x86_64", "void t(void) { printf_not_declared(1); }\n", FE_TEST_NO_CODEGEN);
	CHECK_U64(index, 0);
}

/* Checks builtin offsetof. */
static void
test_builtin_offsetof(void)
{
	struct fe_test_unit unit;
	size_t target_index;
	static const char *const targets[] = { "x86_64", "arm64", "riscv64" };
	int status;

	/* offsetof has the type size_t. */
	check_expression_type("x86_64", "", "__builtin_offsetof(struct { char c; int i; }, i)", "unsigned long");

	/* The offset of a member is where the layout of its target puts it, shown as the length of an array. */
	for (target_index = 0; target_index < 3; target_index++) {
		status = open_unit(&unit, targets[target_index],
		                   "struct S { char c; int i; };\n"
		                   "struct A { int x[4]; };\n"
		                   "struct B { char c; struct S s; short t[3]; };\n"
		                   "char o1[__builtin_offsetof(struct S, i)];\n"
		                   "char o2[__builtin_offsetof(struct A, x[2])];\n"
		                   "char o3[__builtin_offsetof(struct B, s.i)];\n"
		                   "char o4[__builtin_offsetof(struct B, t[2])];\n"
		                   "char o8[__builtin_offsetof(struct S, c) + 1];\n",
		                   FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_STR(fe_test_type_of(&unit, "o1"), "array[4] of char");
		CHECK_STR(fe_test_type_of(&unit, "o2"), "array[8] of char");
		CHECK_STR(fe_test_type_of(&unit, "o3"), "array[8] of char");
		CHECK_STR(fe_test_type_of(&unit, "o4"), "array[16] of char");
		CHECK_STR(fe_test_type_of(&unit, "o8"), "array[1] of char");
		fe_test_close(&unit);

		status = open_unit(&unit, targets[target_index],
		                   "struct P { char c; double d; };\n"
		                   "union U { char c; long l; };\n"
		                   "struct __attribute__((packed)) K { char c; int i; };\n"
		                   "char o5[__builtin_offsetof(struct P, d)];\n"
		                   "char o6[__builtin_offsetof(union U, l) + 1];\n"
		                   "char o7[__builtin_offsetof(struct K, i)];\n",
		                   FE_TEST_NO_CODEGEN);
		CHECK_I64(status, 0);
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_STR(fe_test_type_of(&unit, "o5"), "array[8] of char");
		CHECK_STR(fe_test_type_of(&unit, "o6"), "array[1] of char");
		CHECK_STR(fe_test_type_of(&unit, "o7"), "array[1] of char");
		fe_test_close(&unit);
	}

	/* A bit-field has no offset in bytes, and a name that is not a member is an error. */
	CHECK_U64(errors_of("x86_64", "struct F { int a : 3; int b; };\nchar o[__builtin_offsetof(struct F, a)];\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "struct F { int a; };\nchar o[__builtin_offsetof(struct F, nope)];\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "struct F { int a; };\nchar o[__builtin_offsetof(struct F, a[1])];\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(errors_of("x86_64", "struct G;\nchar o[__builtin_offsetof(struct G, a)];\n", FE_TEST_NO_CODEGEN), 1);
}

/* Checks builtin extensions pedantic. */
static void
test_builtin_extensions_pedantic(void)
{
	struct fe_test_unit unit;
	int status;

	/* Without -pedantic the extensions are accepted without a word. */
	CHECK_U64(warnings_of("x86_64", "long long x;\nint * __restrict p;\n_Static_assert(1, \"\");\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "long long x;\nint * __restrict p;\n_Static_assert(1, \"\");\n", 0), 0);

	/* With -pedantic an extension is warned about once for each kind, however often it is used. */
	CHECK_U64(warnings_of("x86_64", "long long x;\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "long long x;\nlong long y;\nunsigned long long z;\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "_Static_assert(1, \"\");\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "_Static_assert(1, \"\");\n_Static_assert(2, \"\");\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "long long x;\n_Static_assert(1, \"\");\n", FE_TEST_PEDANTIC), 2);

	/* A name that begins with two underscores can never conflict with the standard, so it is not warned about. */
	CHECK_U64(warnings_of("x86_64", "int * __restrict p;\nint * __restrict__ q;\n", FE_TEST_PEDANTIC), 0);
	CHECK_U64(warnings_of("x86_64", "int a __attribute__((weak));\n__extension__ int b;\n", FE_TEST_PEDANTIC), 0);
	CHECK_U64(warnings_of("x86_64", "int f(void) { return __builtin_bswap32(1) != 0; }\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(warnings_of("x86_64", "__inline int g(void) { return 0; }\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN), 0);

	/* With -pedantic-errors each use is an error, not once for the kind. */
	status = open_unit(&unit, "x86_64", "long long x;\nlong long y;\n", 0);
	CHECK_I64(status, 0);
	unit.options.pedantic = 1;
	unit.options.pedantic_errors = 1;
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 2);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);

	status = open_unit(&unit, "x86_64", "_Static_assert(1, \"\");\nint * __restrict p;\n", 0);
	CHECK_I64(status, 0);
	unit.options.pedantic = 1;
	unit.options.pedantic_errors = 1;
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 1);
	fe_test_close(&unit);
}

/* Checks builtin system header. */
static void
test_builtin_system_header(void)
{
	char source[128];
	unsigned long errors;
	unsigned long warnings;
	unsigned long before;
	size_t index;
	static const char *const headers[] = {
		"stdlib.h",	/* long long, __attribute__((noreturn)) */
		"signal.h",	/* the name-less union member of struct sigaction */
		"dirent.h",	/* the flexible array member of struct posix_dent */
		"langinfo.h",	/* static inline functions */
		"sys/stat.h",	/* _Static_assert, packed and aligned attributes */
		"math.h",	/* the infinity and NaN builtins, a union initialised from a variable */
		"stddef.h"	/* __builtin_offsetof */
	};

	/* The constructs of a system header are not diagnosed even with -pedantic and with -pedantic-errors. */
	for (index = 0; index < sizeof(headers) / sizeof(headers[0]); index++) {
		before = check_failures;
		sprintf(source, "#include <%s>\nint fe_sweep_dummy;\n", headers[index]);
		diagnostics_of("x86_64", source, FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, 0, &errors, &warnings);
		CHECK_U64(errors, 0);
		CHECK_U64(warnings, 0);
		diagnostics_of("x86_64", source, FE_TEST_NO_CODEGEN | FE_TEST_PEDANTIC, 1, &errors, &warnings);
		CHECK_U64(errors, 0);
		CHECK_U64(warnings, 0);
		if (check_failures != before)
			printf("  in the header <%s>\n", headers[index]);
	}

	/* The same constructs written in the program's own source are each diagnosed with -pedantic. */
	CHECK_U64(warnings_of("x86_64", "long long x;\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(errors_of("x86_64", "static inline int g(void) { return 1; }\n", FE_TEST_NO_CODEGEN), 0);
	CHECK(errors_of("x86_64", "static inline int g(void) { return 1; }\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN) >= 1);
	CHECK_U64(errors_of("x86_64", "static __inline int g(void) { return 1; }\n", FE_TEST_PEDANTIC | FE_TEST_NO_CODEGEN), 0);
	CHECK_U64(warnings_of("x86_64", "struct S { int a; union { int b; float c; }; };\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "struct D { int n; char name[]; };\n", FE_TEST_PEDANTIC), 1);
	CHECK_U64(warnings_of("x86_64", "_Static_assert(1, \"\");\n", FE_TEST_PEDANTIC), 1);

	/* With -pedantic-errors they are errors. */
	diagnostics_of("x86_64", "long long x;\n", FE_TEST_NO_CODEGEN, 1, &errors, &warnings);
	CHECK_U64(errors, 1);
	diagnostics_of("x86_64", "struct D { int n; char name[]; };\n", FE_TEST_NO_CODEGEN, 1, &errors, &warnings);
	CHECK_U64(errors, 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_builtin_attributes();
	test_builtin_functions();
	test_builtin_offsetof();
	test_builtin_extensions_pedantic();
	test_builtin_system_header();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_builtin");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/* Opens source for the target with the flags: 0, or -1 (and a failed check). */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the source with an initialized front end context. */
	status = fe_test_open(unit, target, source, flags);
	if (status != 0) {
		CHECK(status == 0);
		return -1;
	}

	/* Succeeded: the unit is open. */
	return 0;
}

/* Parses source in a fresh unit and returns how many errors were reported. */
static unsigned long
errors_of(
	const char *target,
	const char *source,
	unsigned flags)
{
	unsigned long errors;
	unsigned long warnings;

	/* Reads the source and takes the count. */
	diagnostics_of(target, source, flags, 0, &errors, &warnings);

	/* Reports the number of errors. */
	return errors;
}

/* Parses source in a fresh unit and returns how many warnings were reported. */
static unsigned long
warnings_of(
	const char *target,
	const char *source,
	unsigned flags)
{
	unsigned long errors;
	unsigned long warnings;

	/* Reads the source and takes the count. */
	diagnostics_of(target, source, flags, 0, &errors, &warnings);

	/* Reports the number of warnings. */
	return warnings;
}

/* Parses source in a fresh unit, with -pedantic-errors when asked, and gives the number of errors and of warnings. */
static void
diagnostics_of(
	const char *target,
	const char *source,
	unsigned flags,
	int pedantic_errors,
	unsigned long *errors,
	unsigned long *warnings)
{
	struct fe_test_unit unit;
	int status;

	*errors = 999;
	*warnings = 999;

	/* Opens the source. */
	status = open_unit(&unit, target, source, flags);
	if (status != 0)
		return;

	/* -pedantic-errors is set on the options the context reads. */
	if (pedantic_errors != 0) {
		unit.options.pedantic = 1;
		unit.options.pedantic_errors = 1;
	}

	/* Reads the whole unit. */
	fe_test_parse(&unit);
	*errors = fe_test_error_count(&unit);
	*warnings = unit.diag.warning_count;
	fe_test_close(&unit);
}

/* Finds the record a tag names from the current scope outward, or NULL. */
static const struct fe_record *
tag_record_of(
	struct fe_test_unit *unit,
	const char *tag)
{
	struct fe_symbol *symbol;

	/* Looks the tag up. */
	symbol = fe_scope_lookup_tag(&unit->ctx, tag, 0);
	if (symbol == NULL)
		return NULL;

	/* Succeeded: the record the tag names. */
	return symbol->record;
}

/* Finds the symbol the name denotes at the end of the unit, or NULL. */
static const struct fe_symbol *
symbol_of(
	struct fe_test_unit *unit,
	const char *name)
{
	const struct fe_symbol *symbol;

	/* Looks the name up in the file scope. */
	symbol = fe_scope_lookup(&unit->ctx, name);

	/* Succeeded: the symbol, or none. */
	return symbol;
}

/* Returns the module symbol of the name, or NULL. */
static const struct ir_symbol *
find_object(
	const struct fe_test_unit *unit,
	const char *name)
{
	uint32_t number;

	/* Looks the name up in the module. */
	number = ir_symbol_find(&unit->module, name);
	if (number == IR_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return ir_symbol_at(&unit->module, number);
}

/* Reads source and compares the size and the alignment of the tag with the expected ones. */
static void
check_record(
	const char *target,
	const char *source,
	const char *tag,
	uint64_t size,
	unsigned align)
{
	struct fe_test_unit unit;
	const struct fe_record *record;
	unsigned long before;
	int status;

	/* Reads the declaration. */
	before = check_failures;
	status = open_unit(&unit, target, source, FE_TEST_SYNTAX_ONLY);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);

	/* The record is complete and has the layout. */
	record = tag_record_of(&unit, tag);
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK_I64(record->complete, 1);
		CHECK_U64(record->size, size);
		CHECK_U64(record->align, align);
	}

	if (check_failures != before)
		printf("  on %s, in the source: %s\n", target, source);

	fe_test_close(&unit);
}

/* Reads "(expression);" as the last statement of a function after the declarations and returns its typed root, or NULL; the unit stays open. */
static const struct fe_expr *
open_expression(
	struct fe_test_unit *unit,
	const char *target,
	const char *declarations,
	const char *expression,
	unsigned flags)
{
	struct zc_buf source;
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	int status;

	/* Makes the text of a function whose body is the declarations and then the expression as a statement. */
	zc_buf_init(&source);
	zc_buf_puts(&source, "void fe_test_expression(void)\n{\n");
	zc_buf_puts(&source, declarations);
	zc_buf_puts(&source, "\n(");
	zc_buf_puts(&source, expression);
	zc_buf_puts(&source, ");\n}\n");
	zc_buf_putc(&source, 0);

	/* Opens and reads it. */
	status = open_unit(unit, target, (const char *)source.data, flags);
	zc_buf_free(&source);
	if (status != 0)
		return NULL;

	fe_test_parse(unit);
	CHECK_U64(fe_test_error_count(unit), 0);

	/* The expression is the last statement of the body. */
	body = fe_test_function_body(unit, "fe_test_expression");
	CHECK(body != NULL);
	if (body == NULL || body->item_count == 0)
		return NULL;

	last = body->items[body->item_count - 1];
	CHECK_I64(last->kind, FE_S_EXPR);
	if (last->kind != FE_S_EXPR)
		return NULL;

	/* Succeeded: the typed root. */
	return last->expr;
}

/* Prints the type of the expression into a static buffer. */
static const char *
expr_type_text(
	const struct fe_expr *expr)
{
	static char text[256];
	struct zc_buf buffer;
	size_t length;

	/* An expression without a type has no text. */
	if (expr == NULL || expr->type == NULL)
		return NULL;

	/* Prints, then copies what fits. */
	zc_buf_init(&buffer);
	fe_type_print(expr->type, &buffer);
	length = buffer.length;
	if (length >= sizeof(text))
		length = sizeof(text) - 1;

	memcpy(text, buffer.data, length);
	text[length] = '\0';
	zc_buf_free(&buffer);

	/* Succeeded: the printed type. */
	return text;
}

/* Types the expression in a function with the declarations and compares its printed type with the expected one. */
static void
check_expression_type(
	const char *target,
	const char *declarations,
	const char *expression,
	const char *expected)
{
	struct fe_test_unit unit;
	const struct fe_expr *expr;
	unsigned long before;

	/* Reads the function. */
	before = check_failures;
	expr = open_expression(&unit, target, declarations, expression, FE_TEST_NO_CODEGEN);
	if (expr != NULL) {
		CHECK(expr->type != NULL);
		if (expr->type != NULL)
			CHECK_STR(expr_type_text(expr), expected);
	}

	if (check_failures != before)
		printf("  on %s, in the expression: %s\n", target, expression);

	fe_test_close(&unit);
}

/* Reads a unit that defines the object and compares the size and the bytes of its image with the expected ones. */
static void
check_float_image(
	const char *target,
	const char *source,
	const char *name,
	size_t size,
	const unsigned char *bytes)
{
	struct fe_test_unit unit;
	const struct ir_symbol *object;
	unsigned long before;
	int status;

	/* Reads the definition with the data of the objects built. */
	before = check_failures;
	status = open_unit(&unit, target, source, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	object = find_object(&unit, name);
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK(object->data != NULL);
		if (object->data != NULL) {
			CHECK_U64(object->data->bytes.length, size);
			if (object->data->bytes.length == size)
				CHECK_MEM(object->data->bytes.data, bytes, size);
		}
	}

	if (check_failures != before)
		printf("  on %s, in the source: %s\n", target, source);

	fe_test_close(&unit);
}
