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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
static void check_undeclared_alloca(const char *source, unsigned flags, int is_builtin, unsigned long warnings);
static unsigned long errors_of_c17(const char *target, const char *source);
static unsigned long warnings_of(const char *target, const char *source, unsigned flags);
static void diagnostics_of(const char *target, const char *source, unsigned flags, int pedantic_errors, unsigned long *errors, unsigned long *warnings);
static const char *expr_type_text(const struct fe_expr *expr);
static const struct fe_record *tag_record_of(struct fe_test_unit *unit, const char *tag);
static const struct fe_symbol *symbol_of(struct fe_test_unit *unit, const char *name);
static const struct ir_symbol *find_object(const struct fe_test_unit *unit, const char *name);
static unsigned long count_persistent(const struct fe_test_unit *unit);
static void check_persistent(const char *source, const char *name, const char *section);
static void check_persistent_refused(const char *source, unsigned long errors, unsigned long warnings, const char *text);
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

	/* Attributes read with their arguments are not diagnosed at a declaration, whether they have an effect or not. */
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
	CHECK_U64(errors_of("x86_64", "int c3 __attribute__((cleanup(c)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int c4 __attribute__((vector_size(16)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int c5 __attribute__((mode(DI)));\n", FE_TEST_SYNTAX_ONLY), 1);
	status = open_unit(&unit, "x86_64", "int c3 __attribute__((cleanup(c)));\nint after;\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK(symbol_of(&unit, "c3") != NULL);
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

	/* An object of automatic storage can be aligned up to 4096 by the attribute, while a VLA and a named parameter remain capped at 16; a static one can exceed 4096. */
	CHECK_U64(errors_of("x86_64", "void h(void) { __attribute__((aligned(128))) int x; }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void h(void) { int x __attribute__((aligned(32))); }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("riscv64", "void h(void) { int x __attribute__((aligned(64))) = 0; int *p = &x; }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("arm64", "void h(void) { char b[16] __attribute__((aligned(4096))); (void)b; }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("arm64", "void h(void) { int x __attribute__((aligned(8192))); (void)x; }\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("arm64", "void h(int n) { int a[n] __attribute__((aligned(32))); (void)a; }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void h(void) { int x __attribute__((aligned)), y __attribute__((aligned(16))); }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void h(void) { static int s __attribute__((aligned(128))); extern int e __attribute__((aligned(64))); }\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void f(int p __attribute__((aligned(64))));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "void f(int p __attribute__((aligned(32)))) { }\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "void f(int p __attribute__((aligned(16)))) { }\n", FE_TEST_SYNTAX_ONLY), 0);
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
	                   "int mpers __attribute__((persistent)) = 0;\n"
	                   "int mret __attribute__((retain)) = 10;\n"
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

	object = find_object(&unit, "mpers");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK(object->section != NULL);
		if (object->section != NULL)
			CHECK_STR(object->section, ".persistent");
		CHECK_I64(object->retain, 0);
	}

	object = find_object(&unit, "mret");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->retain, 1);
		CHECK_I64(object->keep, 1);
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
	static const unsigned char nan_double_123[8] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x7f
	};
	static const unsigned char neg_nan_double_123[8] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0xf8, 0xff
	};
	static const unsigned char nan_double_dec[8] = {
		0x7b, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x7f
	};
	static const unsigned char nan_double_oct[8] = {
		0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x7f
	};
	static const unsigned char nans_double_empty[8] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf4, 0x7f
	};
	static const unsigned char nans_double_123[8] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x7f
	};
	static const unsigned char nan_float_123[4] = {
		0x23, 0x01, 0xc0, 0x7f
	};
	static const unsigned char nans_float_empty[4] = {
		0x00, 0x00, 0xa0, 0x7f
	};
	static const unsigned char nans_float_123[4] = {
		0x23, 0x01, 0x80, 0x7f
	};
	static const unsigned char nan_x87_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0,
		0xff, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const unsigned char neg_nan_x87_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0,
		0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const unsigned char nans_x87_empty[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa0,
		0xff, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const unsigned char nans_x87_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
		0xff, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const unsigned char nan_quad_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0x7f
	};
	static const unsigned char neg_nan_quad_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff
	};
	static const unsigned char nans_quad_empty[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0xff, 0x7f
	};
	static const unsigned char nans_quad_123[16] = {
		0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x7f
	};

	/* Converting a NaN keeps the upper bits of its payload; an operation gives its first NaN operand, quieted. */
	static const unsigned char widened_double[8] = { 0x00, 0x00, 0x00, 0x60, 0x24, 0x00, 0xf8, 0x7f };
	static const unsigned char narrowed_float[4] = { 0x2b, 0x1a, 0xc9, 0x7f };
	static const unsigned char neg_narrowed_float[4] = { 0x2b, 0x1a, 0xc9, 0xff };
	static const unsigned char signaling_float_1[4] = { 0x01, 0x00, 0x80, 0x7f };
	static const unsigned char round_trip_float[4] = { 0x45, 0x23, 0xc1, 0x7f };
	static const unsigned char quieted_double[8] = { 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0xf8, 0x7f };
	static const unsigned char quiet_float_1[4] = { 0x01, 0x00, 0xc0, 0x7f };
	static const unsigned char nan_double_3[8] = { 0x03, 0, 0, 0, 0, 0, 0xf8, 0x7f };
	static const unsigned char neg_nan_double_3[8] = { 0x03, 0, 0, 0, 0, 0, 0xf8, 0xff };
	static const unsigned char nan_double_5[8] = { 0x05, 0, 0, 0, 0, 0, 0xf8, 0x7f };
	static const unsigned char widened_x87[16] = { 0x00, 0x18, 0x09, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xff, 0x7f, 0, 0, 0, 0, 0, 0 };
	static const unsigned char quieted_x87[16] = { 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xff, 0x7f, 0, 0, 0, 0, 0, 0 };
	static const unsigned char added_x87[16] = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xff, 0x7f, 0, 0, 0, 0, 0, 0 };
	static const unsigned char narrowed_x87_double[8] = { 0x79, 0x35, 0xf1, 0xac, 0x68, 0x24, 0xf8, 0x7f };
	static const unsigned char widened_quad[16] = { 0, 0, 0, 0, 0, 0, 0, 0x30, 0x12, 0, 0, 0, 0, 0x80, 0xff, 0x7f };
	static const unsigned char be_widened_double[8] = { 0x7f, 0xf8, 0x00, 0x24, 0x60, 0x00, 0x00, 0x00 };
	static const unsigned char be_nan_double_123[8] = { 0x7f, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x01, 0x23 };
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

	/* NaN payload, sign, and signaling NaNs are preserved across binary32, binary64, x87_80, and binary128. */
	check_float_image("x86_64", "static double d = __builtin_nan(\"0x123\");", "d", 8, nan_double_123);
	check_float_image("x86_64", "static double d = -__builtin_nan(\"0x123\");", "d", 8, neg_nan_double_123);
	check_float_image("x86_64", "static double d = __builtin_nan(\"123\");", "d", 8, nan_double_dec);
	check_float_image("x86_64", "static double d = __builtin_nan(\"0123\");", "d", 8, nan_double_oct);
	check_float_image("x86_64", "static double d = __builtin_nans(\"\");", "d", 8, nans_double_empty);
	check_float_image("x86_64", "static double d = __builtin_nans(\"0x123\");", "d", 8, nans_double_123);
	check_float_image("x86_64", "static float f = __builtin_nanf(\"0x123\");", "f", 4, nan_float_123);
	check_float_image("x86_64", "static float f = __builtin_nansf(\"\");", "f", 4, nans_float_empty);
	check_float_image("x86_64", "static float f = __builtin_nansf(\"0x123\");", "f", 4, nans_float_123);
	check_float_image("x86_64", "static long double d = __builtin_nanl(\"0x123\");", "d", 16, nan_x87_123);
	check_float_image("x86_64", "static long double d = -__builtin_nanl(\"0x123\");", "d", 16, neg_nan_x87_123);
	check_float_image("x86_64", "static long double d = __builtin_nansl(\"\");", "d", 16, nans_x87_empty);
	check_float_image("x86_64", "static long double d = __builtin_nansl(\"0x123\");", "d", 16, nans_x87_123);
	check_float_image("arm64", "static long double d = __builtin_nanl(\"0x123\");", "d", 16, nan_quad_123);
	check_float_image("arm64", "static long double d = -__builtin_nanl(\"0x123\");", "d", 16, neg_nan_quad_123);
	check_float_image("arm64", "static long double d = __builtin_nansl(\"\");", "d", 16, nans_quad_empty);
	check_float_image("arm64", "static long double d = __builtin_nansl(\"0x123\");", "d", 16, nans_quad_123);
	check_float_image("x86_64", "static double d = __builtin_nanf(\"0x123\");", "d", 8, widened_double);
	check_float_image("i386", "static double d = __builtin_nanf(\"0x123\");", "d", 8, widened_double);
	check_float_image("x86_64", "static float f = __builtin_nans(\"1\");", "f", 4, nan_float);
	check_float_image("i386", "static float f = __builtin_nans(\"1\");", "f", 4, nan_float);
	check_float_image("x86_64", "static float f = __builtin_nan(\"0x123456789abcd\");", "f", 4, narrowed_float);
	check_float_image("i386", "static float f = __builtin_nan(\"0x123456789abcd\");", "f", 4, narrowed_float);
	check_float_image("x86_64", "static float f = -__builtin_nan(\"0x123456789abcd\");", "f", 4, neg_narrowed_float);
	check_float_image("x86_64", "static float f = (float)__builtin_nansf(\"1\");", "f", 4, signaling_float_1);
	check_float_image("x86_64", "static float f = (float)(double)__builtin_nanf(\"0x12345\");", "f", 4, round_trip_float);
	check_float_image("x86_64", "static double d = (double)__builtin_nansf(\"1\");", "d", 8, quieted_double);
	check_float_image("x86_64", "static float f = __builtin_nansf(\"1\") + 1.0f;", "f", 4, quiet_float_1);
	check_float_image("x86_64", "static double d = __builtin_nan(\"3\") + 1.0;", "d", 8, nan_double_3);
	check_float_image("x86_64", "static double d = 1.0 + __builtin_nan(\"3\");", "d", 8, nan_double_3);
	check_float_image("x86_64", "static double d = __builtin_nan(\"5\") + __builtin_nans(\"3\");", "d", 8, nan_double_5);
	check_float_image("x86_64", "static double d = __builtin_nans(\"3\") + __builtin_nan(\"5\");", "d", 8, nan_double_3);
	check_float_image("x86_64", "static double d = 1.0 - __builtin_nan(\"3\");", "d", 8, nan_double_3);
	check_float_image("x86_64", "static double d = 1.0 - -__builtin_nan(\"3\");", "d", 8, neg_nan_double_3);
	check_float_image("x86_64", "static double d = -__builtin_nan(\"3\") * __builtin_nan(\"5\");", "d", 8, neg_nan_double_3);
	check_float_image("x86_64", "static double d = __builtin_nan(\"3\") / __builtin_nan(\"5\");", "d", 8, nan_double_3);
	check_float_image("x86_64", "static long double d = __builtin_nan(\"0x123\");", "d", 16, widened_x87);
	check_float_image("x86_64", "static long double d = __builtin_nans(\"1\");", "d", 16, quieted_x87);
	check_float_image("x86_64", "static long double d = __builtin_nansl(\"1\") + 1;", "d", 16, added_x87);
	check_float_image("x86_64", "static double d = __builtin_nanl(\"0x123456789abcdef\");", "d", 8, narrowed_x87_double);
	check_float_image("arm64", "static long double d = __builtin_nan(\"0x123\");", "d", 16, widened_quad);
	check_float_image("ppc64", "static double d = __builtin_nanf(\"0x123\");", "d", 8, be_widened_double);
	check_float_image("ppc64", "static long double d = __builtin_nan(\"0x123\");", "d", 8, be_nan_double_123);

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

	/* The GNU dialect takes a call of alloca without a declaration for the builtin, which only -Wall mentions; it is not declared by that, so a later definition has its own type. */
	check_undeclared_alloca("void t(void) { char *p = alloca(16); p[0] = 1; }\n", FE_TEST_GNU, 1, 0);
	check_undeclared_alloca("void t(void) { char *p = (alloca)(16); p[0] = 1; }\n", FE_TEST_GNU | FE_TEST_WALL, 1, 1);
	check_undeclared_alloca("void t(void) { alloca(16); alloca(8); }\nstatic void *alloca(unsigned long n) { return (void *)n; }\nvoid *u(void) { return alloca(1); }\n", FE_TEST_GNU, 1, 0);

	/* ISO C and a freestanding program have a function of that name, which gives an int; so does a program that declares it. */
	check_undeclared_alloca("void t(void) { char *p = alloca(16); p[0] = 1; }\n", 0, 0, 1);
	check_undeclared_alloca("void t(void) { char *p = alloca(16); p[0] = 1; }\n", FE_TEST_GNU | FE_TEST_FREESTANDING, 0, 1);
	check_undeclared_alloca("void *alloca(unsigned long); void t(void) { char *p = alloca(16); p[0] = 1; }\n", FE_TEST_GNU, 0, 0);
	check_undeclared_alloca("static void *alloca(unsigned long n) { return (void *)n; }\nvoid t(void) { char *p = alloca(16); p[0] = 1; }\n", FE_TEST_GNU, 0, 0);
	check_undeclared_alloca("void t(void *(*alloca)(int)) { char *p = alloca(16); p[0] = 1; }\n", FE_TEST_GNU, 0, 0);
	check_undeclared_alloca("void t(void) { char *p = alloca2(16); p[0] = 1; }\n", FE_TEST_GNU, 0, 1);

	/* The name alone is not declared, and the builtin takes one argument. */
	CHECK_U64(errors_of("x86_64", "void t(void) { (void)alloca; }\n", FE_TEST_NO_CODEGEN | FE_TEST_GNU), 1);
	CHECK_U64(errors_of("x86_64", "void t(void) { alloca(); }\n", FE_TEST_NO_CODEGEN | FE_TEST_GNU), 1);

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

/* Counts the instructions of one operation in a function of the unit. */
static unsigned
count_operation(
	struct fe_test_unit *unit,
	const char *name,
	enum ir_op op)
{
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	unsigned count;
	size_t block_number;
	size_t inst_number;

	symbol = find_object(unit, name);
	if (symbol == NULL || symbol->func == NULL)
		return 0;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < symbol->func->blocks.count;
	     block_number++) {
		block = ir_block_at(symbol->func, (uint32_t)block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			if (ir_inst_at(block, (uint32_t)inst_number)->op == op)
				count++;
		}
	}

	return count;
}

/* Counts the stores of a function of the unit that are marked volatile. */
static unsigned
count_volatile_stores(
	struct fe_test_unit *unit,
	const char *name)
{
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned count;
	size_t block_number;
	size_t inst_number;

	symbol = find_object(unit, name);
	if (symbol == NULL || symbol->func == NULL)
		return 0;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < symbol->func->blocks.count;
	     block_number++) {
		block = ir_block_at(symbol->func, (uint32_t)block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, (uint32_t)inst_number);
			if (inst->op == IR_STORE && (inst->flags & IR_FLAG_VOLATILE) != 0)
				count++;
		}
	}

	/* Succeeded: the count. */
	return count;
}

/*
 * Returns the object of the unit that sits in a section and holds the address of the function, or NULL.
 */
static const struct ir_symbol *
find_listing(
	const struct fe_test_unit *unit,
	const char *section,
	const char *function)
{
	const struct ir_symbol *symbol;
	const struct ir_data_reloc *reloc;
	uint32_t count;
	uint32_t number;

	count = ir_symbol_count(&unit->module);
	for (number = 0;
	     number < count;
	     number++) {
		symbol = ir_symbol_at(&unit->module, number);
		if (symbol->kind != IR_SYM_OBJECT || symbol->section == NULL || symbol->data == NULL)
			continue;

		if (strcmp(symbol->section, section) != 0 || symbol->data->relocs.count != 1)
			continue;

		reloc = zc_vec_at(&symbol->data->relocs, 0);
		if (strcmp(ir_symbol_at(&unit->module, reloc->symbol)->name, function) == 0)
			return symbol;
	}

	return NULL;
}

/* The declarations the checks of __alignof__ on i386 and x86_64 read. */
#define DECLARATIONS_I386 \
	"struct D { char c; double d; long long l; } sd, *pd; double v; long long w; double av[2]; " \
	"int x __attribute__((aligned(16))); char y __attribute__((aligned(32)));"
#define DECLARATIONS_X86_64 \
	"struct __attribute__((packed)) P { char c; int i; } sp; " \
	"struct A { char c; int i __attribute__((aligned(8))); } sa, *pa; " \
	"struct Q { char c; struct __attribute__((packed)) { char d; int k; }; } sq; " \
	"int x __attribute__((aligned(16))); extern int z; extern int z __attribute__((aligned(64)));"

/*
 * Checks the builtins __builtin_frame_address, __builtin_unwind_init and the three overflow builtins, the
 * alignment operators and the constructor and destructor attributes.
 *
 * The expected values are the ones the GCC manual gives for each builtin, worked out by hand; the overflow cases run
 * in the interpreter and the program returns 0 when the answer and the stored result are both the expected ones.
 */
static void
test_builtin_gnu_extensions(void)
{
	struct overflow_case {
		const char *declaration;
		const char *call;
		int overflowed;
		const char *stored;
	};
	struct alignof_case {
		const char *target;
		const char *declarations;
		const char *condition;
	};
	static const struct alignof_case alignof_cases[] = {
		{ "i386", DECLARATIONS_I386, "__alignof__(double) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__(long long) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof(unsigned long long) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__(double[3]) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__(long double) == 4" },
		{ "i386", DECLARATIONS_I386, "__alignof__(struct D) == 4" },
		{ "i386", DECLARATIONS_I386, "__alignof__(sd.d) == 4" },
		{ "i386", DECLARATIONS_I386, "__alignof__(pd->l) == 4" },
		{ "i386", DECLARATIONS_I386, "__alignof__(v) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__ w == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__(av) == 8" },
		{ "i386", DECLARATIONS_I386, "__alignof__(x) == 16" },
		{ "i386", DECLARATIONS_I386, "__alignof__(y) == 32" },
		{ "i386", DECLARATIONS_I386, "__alignof__(v + 1) == 8" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(double) == 8" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(long double) == 16" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(x) == 16" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(sp.i) == 1" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(sa.i) == 8" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(pa->i) == 8" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(sq.k) == 1" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(sq.d) == 1" },
		{ "x86_64", DECLARATIONS_X86_64, "__alignof__(z) == 64" },
		{ "m68k", "double v;", "__alignof__(double) == 2" },
		{ "m68k", "double v;", "__alignof__(v) == 2" },
		{ "m68k", "double v;", "__alignof__(long long) == 2" },
	};
	static const struct overflow_case overflow_cases[] = {
		{ "int r;", "__builtin_add_overflow(2147483647, 1, &r)", 1, "r == -2147483647 - 1" },
		{ "unsigned r;", "__builtin_sub_overflow(0u, 1u, &r)", 1, "r == 4294967295u" },
		{ "long r;", "__builtin_mul_overflow(4294967296L, 4294967296L, &r)", 1, "r == 0" },
		{ "unsigned char r;", "__builtin_add_overflow(-1, 256, &r)", 0, "r == 255" },
		{ "long long r;", "__builtin_mul_overflow(-3, 7, &r)", 0, "r == -21" },
		{ "int r;", "__builtin_mul_overflow(-2147483647 - 1, -1, &r)", 1, "r == -2147483647 - 1" },
		{ "unsigned long long r;", "__builtin_mul_overflow(4294967295u, 4294967295u, &r)", 0, "r == 18446744065119617025ull" },
		{ "unsigned r;", "__builtin_mul_overflow(65536, 65536, &r)", 1, "r == 0" },
		{ "long long r;", "__builtin_mul_overflow(-2147483647 - 1, -2147483647 - 1, &r)", 0, "r == 4611686018427387904LL" },
		{ "unsigned long long r;", "__builtin_add_overflow(18446744073709551615ULL, 1ULL, &r)", 1, "r == 0" },
		{ "long long r;", "__builtin_sub_overflow(-9223372036854775807LL - 1, 1LL, &r)", 1, "r == 9223372036854775807LL" },
		{ "long long r;", "__builtin_sub_overflow(-9223372036854775807LL - 1, 18446744073709551615ULL, &r)", 1, "r == -9223372036854775807LL" },
		{ "unsigned r;", "__builtin_add_overflow(-1, 0, &r)", 1, "r == 4294967295u" },
		{ "unsigned long long r;", "__builtin_mul_overflow(-1, -1, &r)", 0, "r == 1" },
		{ "signed char r;", "__builtin_mul_overflow(16, 8, &r)", 1, "r == -128" },
		{ "short r;", "__builtin_sub_overflow(-32768, 0, &r)", 0, "r == -32768" },
		{ "short r;", "__builtin_sub_overflow(-32768, 1, &r)", 1, "r == 32767" },
		{ "unsigned long r;", "__builtin_sub_overflow(5ul, 5ul, &r)", 0, "r == 0" },
		{ "unsigned long r;", "__builtin_mul_overflow(0ul, 18446744073709551615ul, &r)", 0, "r == 0" },
		{ "unsigned long r;", "__builtin_mul_overflow(4294967296ul, 4294967295ul, &r)", 0, "r == 18446744069414584320ul" }
	};
	struct fe_test_unit unit;
	struct zc_buf output;
	const struct ir_symbol *object;
	const struct fe_symbol *attributed;
	char source[1024];
	unsigned long errors;
	size_t index;
	int exit_status;
	int status;

	/* The frame address is one instruction, of level 0 only, and has the type of a pointer to void. */
	status = open_unit(&unit, "x86_64", "void *f(void) { return __builtin_frame_address(0); }\nvoid g(void) { }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_FRAMEADDR), 1);
	CHECK_U64(count_operation(&unit, "g", IR_FRAMEADDR), 0);
	fe_test_close(&unit);
	check_expression_type("x86_64", "", "__builtin_frame_address(0)", "pointer to void");
	CHECK_U64(errors_of("x86_64", "void *f(void) { return __builtin_frame_address(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *f(int n) { return __builtin_frame_address(n); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *f(void) { return __builtin_frame_address(0); }\n", 0), 0);

	/* The return address is one instruction too, of level 0 only, with the type of a pointer to void. */
	status = open_unit(&unit, "x86_64", "void *f(void) { return __builtin_return_address(0); }\nvoid g(void) { }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_RETADDR), 1);
	CHECK_U64(count_operation(&unit, "g", IR_RETADDR), 0);
	fe_test_close(&unit);
	check_expression_type("x86_64", "", "__builtin_return_address(0)", "pointer to void");
	CHECK_U64(errors_of("x86_64", "void *f(void) { return __builtin_return_address(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *f(int n) { return __builtin_return_address(n); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *f(void) { return __builtin_return_address(0); }\n", 0), 0);

	/* The extraction and the frobbing of a return address are the identity on every target: the value is the pointer, typed as a pointer to void. */
	check_expression_type("x86_64", "void *p = 0;", "__builtin_extract_return_addr(p)", "pointer to void");
	check_expression_type("x86_64", "void *p = 0;", "__builtin_frob_return_addr(p)", "pointer to void");
	check_expression_type("x86_64", "", "__builtin_extract_return_addr(__builtin_return_address(0))", "pointer to void");
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "\tint x = 0;\n"
	                     "\tvoid *p = &x;\n"
	                     "\tvoid *r = __builtin_return_address(0);\n"
	                     "\tif (__builtin_extract_return_addr(r) != r) return 1;\n"
	                     "\tif (__builtin_frob_return_addr(p) != p) return 2;\n"
	                     "\tif (__builtin_extract_return_addr(__builtin_frob_return_addr(p)) != p) return 3;\n"
	                     "\treturn 0;\n"
	                     "}\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	CHECK_U64(errors_of("x86_64", "int n; void *f(void) { return __builtin_extract_return_addr(n); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int n; void *f(void) { return __builtin_frob_return_addr(n); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *f(void) { return __builtin_extract_return_addr(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *p; void *f(void) { return __builtin_frob_return_addr(p, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void *p; void *f(void) { return __builtin_extract_return_addr(p); }\n", 0), 0);

	/* constant_p is an int constant: 1 for a constant (not an object's address), 0 otherwise, and its argument is never run. */
	check_expression_type("x86_64", "", "__builtin_constant_p(1)", "int");
	CHECK_U64(errors_of("x86_64", "int g; enum { E = __builtin_constant_p(1) }; static int a[__builtin_constant_p(g) ? -1 : 1];\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "int f(int n) { switch (n) { case __builtin_constant_p(2 * 3): return 1; } return __builtin_constant_p(1, 2); }\n", 0), 1);
	status = fe_test_run("x86_64",
	                     "int g;\n"
	                     "int main(void) {\n"
	                     "\tint n = 0;\n"
	                     "\tif (__builtin_constant_p(3 + 4) != 1 || __builtin_constant_p(1.5) != 1 || __builtin_constant_p(\"s\") != 1) return 1;\n"
	                     "\tif (__builtin_constant_p((void *)0) != 1 || __builtin_constant_p(&g) != 0 || __builtin_constant_p(n) != 0) return 2;\n"
	                     "\tif (__builtin_constant_p(n++) != 0 || __builtin_constant_p(1 / 0) != 0 || n != 0) return 3;\n"
	                     "\treturn 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* The frame address of the frame running is not zero in the interpreter. */
	status = fe_test_run("x86_64", "int main(void) { return __builtin_frame_address(0) != 0 ? 0 : 1; }\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* The same for the return address. */
	status = fe_test_run("x86_64", "int main(void) { return __builtin_return_address(0) != 0 ? 0 : 1; }\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* unwind_init marks the function that calls it and no other, and has no value. */
	status = open_unit(&unit, "x86_64", "void f(void) { __builtin_unwind_init(); }\nvoid g(void) { }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	object = find_object(&unit, "f");
	CHECK(object != NULL && object->func != NULL);
	if (object != NULL && object->func != NULL)
		CHECK_I64(object->func->saves_all_callee_saved, 1);

	object = find_object(&unit, "g");
	CHECK(object != NULL && object->func != NULL);
	if (object != NULL && object->func != NULL)
		CHECK_I64(object->func->saves_all_callee_saved, 0);

	fe_test_close(&unit);
	check_expression_type("x86_64", "", "__builtin_unwind_init()", "void");
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_unwind_init(1); }\n", 0), 1);

	/* clear_cache takes two object pointers and has no value; x86_64 and i386 emit no call, arm64 calls the library function. */
	check_expression_type("x86_64", "char b[8];", "__builtin___clear_cache(b, b + 8)", "void");
	CHECK_U64(errors_of("x86_64", "void f(char *p) { __builtin___clear_cache(p, p + 8); }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "void f(char *p) { __builtin___clear_cache(p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(char *p) { __builtin___clear_cache(p, 8); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void g(void); void f(char *p) { __builtin___clear_cache(g, p); }\n", 0), 1);
	status = fe_test_run("x86_64", "int main(void) { char b[8]; int n = 0; __builtin___clear_cache(b, b + (n++, 8)); return n == 1 ? 0 : 1; }\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = open_unit(&unit, "x86_64", "void f(char *p) { __builtin___clear_cache(p, p + 8); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 0);
	fe_test_close(&unit);
	status = open_unit(&unit, "arm64", "void f(char *p) { __builtin___clear_cache(p, p + 8); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 1);
	CHECK(find_object(&unit, "__clear_cache") != NULL);
	fe_test_close(&unit);

	/* An overflow builtin gives an int-sized _Bool and takes an integer pointer that is not const. */
	check_expression_type("x86_64", "int r;", "__builtin_add_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "unsigned char r;", "__builtin_mul_overflow(1L, 2u, &r)", "_Bool");
	CHECK_U64(errors_of("x86_64", "void f(const int *p) { __builtin_add_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(double *p) { __builtin_add_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_add_overflow(1.0, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_add_overflow(1, 2); }\n", 0), 1);

	/* A product of two numbers of 32 bits or less cannot leave 64 bits; a wider one uses IR_MULHU on has_int128 targets and IR_UDIV elsewhere. */
	status = open_unit(&unit, "x86_64",
	                   "int f(int a, unsigned b, long *r) { return __builtin_mul_overflow(a, b, r); }\n"
	                   "int g(long a, int b, int *r) { return __builtin_mul_overflow(a, b, r); }\n"
	                   "int h(int a, int b, volatile int *r) { return __builtin_add_overflow(a, b, r); }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_UDIV), 0);
	CHECK_U64(count_operation(&unit, "f", IR_MULHU), 0);
	CHECK_U64(count_operation(&unit, "g", IR_UDIV), 0);
	CHECK_U64(count_operation(&unit, "g", IR_MULHU), 1);

	/* The result stored through a pointer to a volatile integer is a volatile store. */
	CHECK_U64(count_volatile_stores(&unit, "h"), 1);
	CHECK_U64(count_volatile_stores(&unit, "f"), 0);
	fe_test_close(&unit);

	status = open_unit(&unit, "arm64",
	                   "int g(long a, long b, long *r) { return __builtin_mul_overflow(a, b, r); }\n",
	                   0);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_compile(&unit), 0);
	CHECK_U64(count_operation(&unit, "g", IR_UDIV), 0);
	CHECK_U64(count_operation(&unit, "g", IR_MULHU), 1);
	fe_test_close(&unit);

	status = open_unit(&unit, "i386",
	                   "int g(long long a, int b, int *r) { return __builtin_mul_overflow(a, b, r); }\n",
	                   0);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_compile(&unit), 0);
	CHECK_U64(count_operation(&unit, "g", IR_UDIV), 1);
	CHECK_U64(count_operation(&unit, "g", IR_MULHU), 0);
	fe_test_close(&unit);

	/* 64-bit multiplication overflow edge cases on x86_64 and arm64. */
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  unsigned long long ur;\n"
	                     "  if (__builtin_mul_overflow(0ULL, ~0ULL, &ur) || ur != 0ULL) return 1;\n"
	                     "  if (__builtin_mul_overflow(1ULL, ~0ULL, &ur) || ur != ~0ULL) return 2;\n"
	                     "  if (!__builtin_mul_overflow(2ULL, 1ULL << 63, &ur) || ur != 0ULL) return 3;\n"
	                     "  if (!__builtin_mul_overflow(~0ULL, ~0ULL, &ur) || ur != 1ULL) return 4;\n"
	                     "  if (__builtin_mul_overflow(0xffffffffULL, 0xffffffffULL, &ur) || ur != 0xfffffffe00000001ULL) return 5;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("arm64",
	                     "int main(void) {\n"
	                     "  unsigned long long ur;\n"
	                     "  long long sr;\n"
	                     "  if (!__builtin_mul_overflow((-9223372036854775807LL - 1), -1LL, &sr)) return 1;\n"
	                     "  if (__builtin_mul_overflow((-9223372036854775807LL - 1), 1LL, &sr) || sr != (-9223372036854775807LL - 1)) return 2;\n"
	                     "  if (!__builtin_mul_overflow(-1LL, ~0ULL, &ur) || ur != 1ULL) return 3;\n"
	                     "  if (__builtin_mul_overflow(-1LL, 0ULL, &ur) || ur != 0ULL) return 4;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* Each case runs on the three targets of 64 bits: the answer and the stored result are the expected ones. */
	for (index = 0;
	     index < ZC_COUNTOF(overflow_cases);
	     index++) {
		sprintf(source, "int main(void) { %s int o = %s; return (o == %d && %s) ? 0 : 1; }\n",
			overflow_cases[index].declaration, overflow_cases[index].call, overflow_cases[index].overflowed, overflow_cases[index].stored);
		zc_buf_init(&output);
		status = fe_test_run("x86_64", source, &exit_status, &output);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
		if (status != 0 || exit_status != 0)
			printf("  overflow case: %s\n", source);

		zc_buf_free(&output);
		status = fe_test_run("arm64", source, &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
	}

	/* The eighteen typed overflow builtins convert their first two arguments and check the pointer type, allowing volatile. */
	check_expression_type("x86_64", "int r;", "__builtin_sadd_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "long r;", "__builtin_saddl_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "long long r;", "__builtin_saddll_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "unsigned r;", "__builtin_uadd_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "unsigned long r;", "__builtin_uaddl_overflow(1, 2, &r)", "_Bool");
	check_expression_type("x86_64", "unsigned long long r;", "__builtin_uaddll_overflow(1, 2, &r)", "_Bool");
	CHECK_U64(errors_of("x86_64", "void f(volatile int *p) { __builtin_sadd_overflow(1, 2, p); }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_sadd_overflow(1.5, 2, p); }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "void f(const int *p) { __builtin_sadd_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(long *p) { __builtin_sadd_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(unsigned *p) { __builtin_sadd_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void *p) { __builtin_sadd_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_uadd_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_saddl_overflow(1, 2, p); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int *p) { __builtin_sadd_overflow(1, 2); }\n", 0), 1);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  int si; long sl; long long sll;\n"
	                     "  if (!__builtin_sadd_overflow(2147483647, 1, &si) || si != -2147483647 - 1) return 1;\n"
	                     "  if (__builtin_ssubl_overflow(10L, 3L, &sl) || sl != 7L) return 2;\n"
	                     "  if (!__builtin_smulll_overflow(1LL << 40, 1LL << 30, &sll)) return 3;\n"
	                     "  if (__builtin_ssub_overflow(5, 2, &si) || si != 3) return 4;\n"
	                     "  if (__builtin_smul_overflow(-3, 4, &si) || si != -12) return 5;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  long sl; long long sll;\n"
	                     "  if (!__builtin_saddl_overflow(9223372036854775807L, 1L, &sl)) return 1;\n"
	                     "  if (!__builtin_smull_overflow(1L << 40, 1L << 30, &sl)) return 2;\n"
	                     "  if (!__builtin_saddll_overflow(9223372036854775807LL, 1LL, &sll)) return 3;\n"
	                     "  if (__builtin_ssubll_overflow(-5LL, -2LL, &sll) || sll != -3LL) return 4;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  unsigned ui; unsigned long ul; unsigned long long ull;\n"
	                     "  if (!__builtin_uadd_overflow(4294967295u, 1u, &ui) || ui != 0u) return 1;\n"
	                     "  if (!__builtin_usubl_overflow(0ul, 1ul, &ul) || ul != ~0ul) return 2;\n"
	                     "  if (!__builtin_umulll_overflow(1ULL << 40, 1ULL << 30, &ull)) return 3;\n"
	                     "  if (!__builtin_usub_overflow(1u, 2u, &ui) || ui != ~0u) return 4;\n"
	                     "  if (!__builtin_umul_overflow(65536u, 65536u, &ui) || ui != 0u) return 5;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  unsigned long ul; unsigned long long ull;\n"
	                     "  if (__builtin_uaddl_overflow(1ul, 2ul, &ul) || ul != 3ul) return 1;\n"
	                     "  if (__builtin_umull_overflow(3ul, 4ul, &ul) || ul != 12ul) return 2;\n"
	                     "  if (!__builtin_uaddll_overflow(~0ULL, 1ULL, &ull) || ull != 0ULL) return 3;\n"
	                     "  if (!__builtin_usubll_overflow(0ULL, 1ULL, &ull) || ull != ~0ULL) return 4;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* The _overflow_p builtins take an integer or bit-field without evaluating it and fold constants. */
	check_expression_type("x86_64", "char c;", "__builtin_add_overflow_p(1, 2, c)", "_Bool");
	CHECK_U64(errors_of("x86_64", "void f(double d) { __builtin_add_overflow_p(1, 2, d); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(_Bool b) { __builtin_add_overflow_p(1, 2, b); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "enum E { A }; void f(enum E e) { __builtin_add_overflow_p(1, 2, e); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(int x) { __builtin_add_overflow_p(1, 2); }\n", 0), 1);
	CHECK_U64(errors_of_c17("x86_64",
	                        "struct B { int s : 5; unsigned u : 5; } b;\n"
	                        "_Static_assert(__builtin_add_overflow_p(15, 1, b.s) == 1, \"s5 over\");\n"
	                        "_Static_assert(__builtin_add_overflow_p(15, 0, b.s) == 0, \"s5 fit\");\n"
	                        "_Static_assert(__builtin_sub_overflow_p(-16, 1, b.s) == 1, \"s5 neg over\");\n"
	                        "_Static_assert(__builtin_add_overflow_p(31, 1, b.u) == 1, \"u5 over\");\n"
	                        "_Static_assert(__builtin_sub_overflow_p(0, 1, b.u) == 1, \"u5 neg\");\n"),
	          0);
	CHECK_U64(errors_of_c17("x86_64",
	                        "struct B { int one : 1; unsigned uone : 1; } b;\n"
	                        "_Static_assert(__builtin_mul_overflow_p(-1, 1, b.one) == 0, \"s1 min\");\n"
	                        "_Static_assert(__builtin_add_overflow_p(0, 1, b.one) == 1, \"s1 over\");\n"
	                        "_Static_assert(__builtin_add_overflow_p(1, 0, b.uone) == 0, \"u1 fit\");\n"
	                        "int arr[__builtin_mul_overflow_p(200, 2, (signed char)0) ? 4 : 1];\n"
	                        "typedef char chk[sizeof(arr) == 4 * sizeof(int) ? 1 : -1];\n"),
	          0);
	status = fe_test_run("x86_64",
	                     "struct B { int s : 5; unsigned u : 4; };\n"
	                     "volatile int x = 100, y = 200, z = 0;\n"
	                     "int bump(void) { z++; return 0; }\n"
	                     "int main(void) {\n"
	                     "  struct B b = { 0, 0 }; int side = 0;\n"
	                     "  if (!__builtin_add_overflow_p(x, y, (signed char)0)) return 1;\n"
	                     "  if (__builtin_add_overflow_p(x, 27, (signed char)0)) return 2;\n"
	                     "  if (!__builtin_add_overflow_p(x, 28, (signed char)0)) return 3;\n"
	                     "  if (!__builtin_sub_overflow_p(z, 1, b.u)) return 4;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("x86_64",
	                     "struct B { int s : 5; };\n"
	                     "volatile int x = 100, z = 0;\n"
	                     "int bump(void) { z++; return 0; }\n"
	                     "int main(void) {\n"
	                     "  struct B b = { 0 }; int side = 0;\n"
	                     "  if (__builtin_add_overflow_p(x, 28, (side++, (char)0)) == 0) return 1;\n"
	                     "  if (side != 0) return 2;\n"
	                     "  if (__builtin_mul_overflow_p(x, 0, bump())) return 3;\n"
	                     "  if (z != 0) return 4;\n"
	                     "  if (!__builtin_add_overflow_p(15, x - 99, b.s)) return 5;\n"
	                     "  if (__builtin_add_overflow_p(15, x - 100, b.s)) return 6;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* The alignment operators: a type and an expression, with the GNU spellings, a size_t constant. */
	check_expression_type("x86_64", "long x;", "__alignof__(double)", "unsigned long");
	check_expression_type("x86_64", "long x;", "__alignof__ x", "unsigned long");
	check_expression_type("x86_64", "long x;", "__alignof(x)", "unsigned long");
	status = fe_test_run("x86_64",
	                     "struct S { char c; long l; };\n"
	                     "int main(void) {\n"
	                     "  long x; char c; struct S s; int a[3];\n"
	                     "  if (__alignof__(double) != 8) return 1;\n"
	                     "  if (__alignof__ x != 8) return 2;\n"
	                     "  if (__alignof__(x) != 8) return 3;\n"
	                     "  if (__alignof(c) != 1) return 4;\n"
	                     "  if (__alignof__(struct S) != 8) return 5;\n"
	                     "  if (__alignof__(s.l) != 8) return 6;\n"
	                     "  if (__alignof__ a != 4) return 7;\n"
	                     "  if (__alignof__(a[1]) != 4) return 8;\n"
	                     "  return 0;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/*
	 * __alignof__ gives the preferred alignment, which on i386 is 8 for double, long long and their arrays outside a
	 * record (4 in one), and the alignment of a declaration: an object's raised by aligned, a member's in its record.
	 * A false check is an array of size -1.
	 */
	for (index = 0;
	     index < ZC_COUNTOF(alignof_cases);
	     index++) {
		sprintf(source, "%s\ntypedef char check[(%s) ? 1 : -1];\n", alignof_cases[index].declarations, alignof_cases[index].condition);
		errors = errors_of(alignof_cases[index].target, source, 0);
		CHECK_U64(errors, 0);
		if (errors != 0)
			printf("  alignof case %s: %s\n", alignof_cases[index].target, alignof_cases[index].condition);
	}

	CHECK_U64(errors_of("x86_64", "void f(void) { int u __attribute__((aligned(16))); typedef char t[__alignof__(u) == 16 ? 1 : -1]; }\n", 0), 0);

	/*
	 * An object outside a function, and a static one inside, is placed at the alignment __alignof__ reports for it,
	 * which is what GCC does: on i386, 8 for double, long long and their arrays, 4 for a structure that holds them.
	 */
	status = open_unit(&unit, "i386",
	                   "struct D { char c; double d; };\n"
	                   "double v = 1.0; long long w; double av[2]; struct D sd; static double s = 2.0;\n"
	                   "double *ps = &s;\n"
	                   "long long *f(void) { static long long t; return &t; }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(find_object(&unit, "v") != NULL && find_object(&unit, "v")->align == 8);
	CHECK(find_object(&unit, "w") != NULL && find_object(&unit, "w")->align == 8);
	CHECK(find_object(&unit, "av") != NULL && find_object(&unit, "av")->align == 8);
	CHECK(find_object(&unit, "sd") != NULL && find_object(&unit, "sd")->align == 4);
	CHECK(find_object(&unit, "s") != NULL && find_object(&unit, "s")->align == 8);
	CHECK(find_object(&unit, "ps") != NULL && find_object(&unit, "ps")->align == 4);
	fe_test_close(&unit);

	/* In C17, _Alignof keeps the alignment of the ABI; the complex double is preferred as double, and _Alignas raises an object. */
	CHECK_U64(errors_of_c17("i386",
	                        "_Alignas(32) char y; _Complex double z;\n"
	                        "_Static_assert(_Alignof(double) == 4, \"double\");\n"
	                        "_Static_assert(_Alignof(long long) == 4, \"long long\");\n"
	                        "_Static_assert(__alignof__(_Complex double) == 8, \"complex double\");\n"
	                        "_Static_assert(__alignof__(z) == 8, \"z\");\n"
	                        "_Static_assert(__alignof__(_Complex float) == 4, \"complex float\");\n"
	                        "_Static_assert(__alignof__(y) == 32, \"y\");\n"),
	          0);
	CHECK_U64(errors_of_c17("i386", "_Static_assert(__alignof__(double) == 4, \"wrong\");\n"), 1);

	/* The standard spelling still takes a type only. */
	CHECK_U64(errors_of("x86_64", "long x; unsigned long a = _Alignof x;\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "long x; unsigned long a = __alignof__ x;\n", 0), 0);

	/* The GNU spelling __thread is the storage class _Thread_local, with the same constraints. */
	CHECK_U64(errors_of("x86_64", "static __thread int t; int f(void) { return t; }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "extern __thread long e; long g(void) { return e; }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "int f(void) { __thread int t = 0; return t; }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "static __thread _Thread_local int t;\n", 0), 1);

	/* A constructor is listed in .init_array, a destructor in .fini_array, with the priority in the name (none for the default 65535, as in GCC). */
	status = open_unit(&unit, "x86_64",
	                   "__attribute__((constructor)) static void c(void) { }\n"
	                   "__attribute__((constructor(101))) void c1(void) { }\n"
	                   "__attribute__((destructor)) static void d(void) { }\n"
	                   "__attribute__((destructor(65535))) void d1(int unused) { }\n"
	                   "static void u(void) { }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	object = find_listing(&unit, ".init_array", "c");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_U64(object->size, 8);
		CHECK_U64(object->align, 8);
		CHECK_I64(object->keep, 1);
		CHECK_I64(object->linkage, IR_LINK_INTERNAL);
	}

	CHECK(find_listing(&unit, ".init_array.00101", "c1") != NULL);
	CHECK(find_listing(&unit, ".fini_array", "d") != NULL);
	CHECK(find_listing(&unit, ".fini_array", "d1") != NULL);
	CHECK(find_listing(&unit, ".fini_array.65535", "d1") == NULL);
	CHECK(find_listing(&unit, ".init_array", "u") == NULL);

	/* The static function that only the list refers to is generated, and the one nothing refers to is not. */
	CHECK(find_object(&unit, "c") != NULL && find_object(&unit, "c")->defined);
	CHECK(find_object(&unit, "d") != NULL && find_object(&unit, "d")->defined);
	CHECK(find_object(&unit, "u") == NULL || find_object(&unit, "u")->defined == 0);
	fe_test_close(&unit);

	/* The attributes are read on a declaration, with or without the priority, and a priority beyond 16 bits is an error. */
	status = open_unit(&unit, "x86_64", "void c(void) __attribute__((constructor(7)));\n", FE_TEST_SYNTAX_ONLY);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	attributed = symbol_of(&unit, "c");
	CHECK(attributed != NULL);
	if (attributed != NULL) {
		CHECK_I64(attributed->attrs.constructor, 1);
		CHECK_I64(attributed->attrs.destructor, 0);
		CHECK_I64(attributed->attrs.has_constructor_priority, 1);
		CHECK_U64(attributed->attrs.constructor_priority, 7);
		CHECK_I64(attributed->attrs.has_destructor_priority, 0);
	}

	fe_test_close(&unit);
	CHECK_U64(errors_of("x86_64", "void c(void) __attribute__((constructor));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void c2(void) __attribute__((destructor(101)));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void c3(void) __attribute__((constructor(65536)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "void c4(void) __attribute__((__constructor__));\n", FE_TEST_SYNTAX_ONLY), 0);

	/* The priorities 0 to 100 are kept for the implementation, which gets a warning as in GCC; 101 and up do not. */
	CHECK_U64(warnings_of("x86_64", "void c5(void) __attribute__((constructor(100)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "void c6(void) __attribute__((destructor(0)));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(warnings_of("x86_64", "void c7(void) __attribute__((constructor(101), destructor(65535)));\n", FE_TEST_SYNTAX_ONLY), 0);
	CHECK_U64(errors_of("x86_64", "void c8(void) __attribute__((constructor(5)));\n", FE_TEST_SYNTAX_ONLY), 0);

	/* A function that is both keeps a priority for each, and the priority 0 is written as one like any other. */
	status = open_unit(&unit, "x86_64",
	                   "__attribute__((constructor(200), destructor(300))) void cd(void) { }\n"
	                   "__attribute__((destructor(400))) __attribute__((constructor)) void dc(void) { }\n"
	                   "__attribute__((constructor(0))) void c0(void) { }\n"
	                   "__attribute__((destructor(0))) void d0(void) { }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(find_listing(&unit, ".init_array.00200", "cd") != NULL);
	CHECK(find_listing(&unit, ".fini_array.00300", "cd") != NULL);
	CHECK(find_listing(&unit, ".init_array", "dc") != NULL);
	CHECK(find_listing(&unit, ".fini_array.00400", "dc") != NULL);
	CHECK(find_listing(&unit, ".init_array.00000", "c0") != NULL);
	CHECK(find_listing(&unit, ".init_array", "c0") == NULL);
	CHECK(find_listing(&unit, ".fini_array.00000", "d0") != NULL);
	fe_test_close(&unit);

	/* A later declaration replaces the priority of the one attribute it writes and keeps the other. */
	status = open_unit(&unit, "x86_64",
	                   "void m(void) __attribute__((constructor(150), destructor(250)));\n"
	                   "void m(void) __attribute__((destructor(350)));\n"
	                   "void m(void) { }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK(find_listing(&unit, ".init_array.00150", "m") != NULL);
	CHECK(find_listing(&unit, ".fini_array.00350", "m") != NULL);
	fe_test_close(&unit);
}

/* Runs a shell command and reads its standard output and error: the exit status, or -1. */
static int
run_command(
	const char *command,
	char *output,
	size_t size)
{
	FILE *pipe_file;
	size_t length;
	int status;

	output[0] = '\0';
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;

	length = fread(output, 1, size - 1U, pipe_file);
	output[length] = '\0';
	status = pclose(pipe_file);
	if (status == -1)
		return -1;

	/* Succeeded: the exit status. */
	return (status >> 8) & 0xff;
}

/* Tells whether the assembly text of the function name in output holds text. */
static int
function_holds(
	const char *output,
	const char *name,
	const char *text)
{
	char label[64];
	const char *start;
	const char *end;
	const char *found;

	snprintf(label, sizeof(label), "\n%s:\n", name);
	start = strstr(output, label);
	if (start == NULL)
		return 0;

	snprintf(label, sizeof(label), ".size %s,", name);
	end = strstr(start, label);
	found = strstr(start, text);
	return end != NULL && found != NULL && found < end;
}

/*
 * Checks what the cc program writes for the frame address, unwind_init, constructors and destructors: the assembly
 * text of the first two, and the object file of the last, which elfdump (it shares no code with the compiler) reads.
 *
 * Values referenced: [X64] 3.2.2 (rbp is the frame pointer and rbx, rbp, r12 to r15 are preserved) and 4.4
 * Table 4.10 (R_X86_64_64 is 1), [GABI] 4 (the section types SHT_INIT_ARRAY 14 and SHT_FINI_ARRAY 15).
 */
static void
test_builtin_object_file(void)
{
	static const char *const registers[] = { "%rbx", "%r12", "%r13", "%r14", "%r15" };
	static const char source[] =
		"void *f(void) { return __builtin_frame_address(0); }\n"
		"void *r(void) { return __builtin_return_address(0); }\n"
		"void *v(int n, ...) { return __builtin_return_address(0); }\n"
		"void g(void) { __builtin_unwind_init(); }\n"
		"void h(void) { }\n"
		"__attribute__((constructor)) static void c(void) { }\n"
		"__attribute__((constructor(101))) void c1(void) { }\n"
		"__attribute__((destructor)) void d(void) { }\n";
	char directory[1024];
	char path[1024];
	char command[3072];
	char output[16384];
	const char *host_bin;
	const char *temporary;
	const char *start;
	const char *end;
	char *text;
	FILE *file;
	size_t length;
	size_t written;
	size_t index;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_builtin_object_file: ZCC_HOST_BIN is not set\n");
		return;
	}

	snprintf(path, sizeof(path), "%s/elfdump", host_bin);
	status = access(path, X_OK);
	if (status != 0) {
		printf("  test_builtin_object_file: elfdump is not built (run-host.sh builds it)\n");
		CHECK(status == 0);
		return;
	}

	/* The directory of the files, a private one, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	length = strlen(temporary);
	CHECK(length + 40U < sizeof(directory));
	snprintf(directory, sizeof(directory), "%s/zcc-test-fe-builtin-XXXXXX", temporary);
	CHECK(mkdtemp(directory) != NULL);

	/* The source. */
	snprintf(path, sizeof(path), "%s/t.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;

	length = strlen(source);
	written = fwrite(source, 1, length, file);
	CHECK_U64(written, length);
	fclose(file);

	/* The assembly text of the frame address: the frame pointer is copied into the result register. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -S t.c -o t.s 2>&1 && cat t.s", directory, host_bin, directory);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	start = strstr(output, "\nf:\n");
	CHECK(start != NULL);
	if (start != NULL) {
		end = strstr(start, ".size f,");
		CHECK(end != NULL);
		text = strstr(start, "movq\t%rbp, %rax");
		CHECK(text != NULL && end != NULL && text < end);
	}

	/* The assembly text of the return address: it is loaded from just above the saved rbp. */
	start = strstr(output, "\nr:\n");
	CHECK(start != NULL);
	if (start != NULL) {
		end = strstr(start, ".size r,");
		CHECK(end != NULL);
		text = strstr(start, "movq\t8(%rbp), %rax");
		CHECK(text != NULL && end != NULL && text < end);
	}

	/* unwind_init saves every register the callee has to preserve: the five stores are in the function and not in the one that did not ask. */
	start = strstr(output, "\ng:\n");
	CHECK(start != NULL);
	if (start != NULL) {
		end = strstr(start, ".size g,");
		CHECK(end != NULL);
		for (index = 0;
		     index < sizeof(registers) / sizeof(registers[0]);
		     index++) {
			snprintf(path, sizeof(path), "movq\t%s, -", registers[index]);
			text = strstr(start, path);
			CHECK(text != NULL && end != NULL && text < end);
		}
	}

	start = strstr(output, "\nh:\n");
	CHECK(start != NULL);
	if (start != NULL) {
		end = strstr(start, ".size h,");
		CHECK(end != NULL);
		text = strstr(start, "%rbx");
		CHECK(text == NULL || (end != NULL && text > end));
	}

	/* riscv64: ra is loaded from where the prologue stored it, 8 bytes above the opened sp, which is below the save area of a variadic function. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target riscv64 --sysroot '%s' -std=c17 -S t.c -o t.s 2>&1 && cat t.s", directory, host_bin, directory);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(function_holds(output, "r", "addi\tsp, sp, -16\n\tsd\tra, 8(sp)\n"));
	CHECK(function_holds(output, "r", "ld\ta0, -8(s0)"));
	CHECK(function_holds(output, "v", "addi\tsp, sp, -80\n\tsd\tra, 8(sp)\n"));
	CHECK(function_holds(output, "v", "ld\ta0, -72(s0)"));

	/* arm64: the frame record at x29 holds x30 above the saved x29, with a save area or without. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target arm64 --sysroot '%s' -std=c17 -S t.c -o t.s 2>&1 && cat t.s", directory, host_bin, directory);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(function_holds(output, "r", "stp\tx29, x30, [sp]\n\tadd\tx29, sp, #0\n"));
	CHECK(function_holds(output, "r", "ldr\tx0, [x29, #8]"));
	CHECK(function_holds(output, "v", "stp\tx29, x30, [sp]\n\tadd\tx29, sp, #0\n"));
	CHECK(function_holds(output, "v", "ldr\tx0, [x29, #8]"));

	/* The object: the lists are sections of the array types, one pointer each, with an absolute relocation to the function. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c t.c -o t.o 2>&1 && '%s/elfdump' -S -r t.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, ".init_array type=INIT_ARRAY") != NULL || strstr(output, ".init_array type=14") != NULL);
	CHECK(strstr(output, ".init_array.00101 type=INIT_ARRAY") != NULL || strstr(output, ".init_array.00101 type=14") != NULL);
	CHECK(strstr(output, ".fini_array type=FINI_ARRAY") != NULL || strstr(output, ".fini_array type=15") != NULL);
	CHECK(strstr(output, ".init_array type=") != NULL && strstr(strstr(output, ".init_array type="), "size=0x8 ") != NULL);
	CHECK(strstr(output, "reloc .rela.init_array offset=0x0 type=R_X86_64_64(1)") != NULL);
	CHECK(strstr(output, "reloc .rela.init_array.00101 offset=0x0 type=R_X86_64_64(1) symbol=\"c1\"") != NULL);
	CHECK(strstr(output, "reloc .rela.fini_array offset=0x0 type=R_X86_64_64(1) symbol=\"d\"") != NULL);

	/* The files are removed. */
	snprintf(path, sizeof(path), "%s/t.c", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/t.s", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/t.o", directory);
	remove(path);
	rmdir(directory);
}

/*
 * Checks the builtins that give a hint or a fixed answer: assume_aligned and prefetch and assume (an address, a hint, an operand that is not read), object_size
 * (the size is unknown, so a constant), the queries of the cpu (0), expect_with_probability and the builtin spellings of unreachable and complex.
 *
 * Values referenced: the GCC manual "Other Built-in Functions Provided by GCC" and "Object Size Checking" (the value of __builtin_object_size when the size
 * is not known is (size_t)-1 for the types 0 and 1 and 0 for the types 2 and 3; the arguments of __builtin_prefetch); every expected value is derived by hand.
 */
static void
test_builtin_hints(void)
{
	static const struct {
		const char *source;
		int expected;
	} runs[] = {
		/* assume_aligned gives the pointer back, with or without the misalignment. */
		{ "int main(void) { int x = 3; int *p = __builtin_assume_aligned(&x, 16); return p == &x; }\n", 1 },
		{ "int main(void) { int x = 3; void *p = __builtin_assume_aligned(&x, 8, 4); return p == (void *)&x; }\n", 1 },
		/* prefetch evaluates the address once; assume does not evaluate its operand. */
		{ "int main(void) { int i = 0; int a[2]; __builtin_prefetch(&a[i++]); return i; }\n", 1 },
		{ "int main(void) { int i = 0; int a[2]; __builtin_prefetch(&a[i++], 1, 3); return i; }\n", 1 },
		{ "int main(void) { int i = 0; __builtin_assume(i++); return i; }\n", 0 },
		/* The size of an object is unknown: all bits set for the kinds 0 and 1, zero for 2 and 3. */
		{ "int main(void) { char b[4]; return __builtin_object_size(b, 0) == (unsigned long)-1; }\n", 1 },
		{ "int main(void) { char b[4]; return __builtin_dynamic_object_size(b, 1) == (unsigned long)-1; }\n", 1 },
		{ "int main(void) { char b[4]; return __builtin_object_size(b, 2) == 0; }\n", 1 },
		{ "int main(void) { char b[4]; return (int)__builtin_object_size(b, 3); }\n", 0 },
		{ "int main(void) { int i = 0; char b[4]; (void)__builtin_object_size(b + i++, 0); return i; }\n", 0 },
		/* The size is a constant expression. */
		{ "enum { E = __builtin_object_size(0, 0) != 0 }; int main(void) { return E; }\n", 1 },
		{ "int main(void) { static const unsigned long s = __builtin_object_size(0, 2); return (int)s + 7; }\n", 7 },
		/* The queries of the cpu are 0. */
		{ "int main(void) { __builtin_cpu_init(); return __builtin_cpu_supports(\"avx2\") + __builtin_cpu_is(\"intel\"); }\n", 0 },
		/* The value of expect_with_probability is that of its first argument, for a probability at either end of the range too. */
		{ "int main(void) { return (int)__builtin_expect_with_probability(5, 1, 0.5); }\n", 5 },
		{ "int main(void) { return (int)__builtin_expect_with_probability(5, 1, 1) + (int)__builtin_expect_with_probability(1, 1, 0.0); }\n", 6 },
		/* The null pointer constant is an address for prefetch and assume_aligned, as it is for a prototype of const void *. */
		{ "int main(void) { __builtin_prefetch(0); __builtin_prefetch(0, 1, 3); return __builtin_assume_aligned(0, 16) == (void *)0; }\n", 1 },
		/* The builtin spelling of unreachable ends a path that is not taken. */
		{ "int g(int x) { if (x) return 1; __builtin_unreachable(); }\nint main(void) { return g(1); }\n", 1 }
	};
	static const struct {
		const char *source;
		unsigned long errors;
	} mistakes[] = {
		{ "int *p; void t(void) { __builtin_prefetch(); }\n", 1 },
		{ "int *p; void t(void) { __builtin_prefetch(p, 0, 0, 0); }\n", 1 },
		{ "int *p; void t(void) { __builtin_prefetch(p, 2); }\n", 1 },
		{ "int *p; void t(void) { __builtin_prefetch(p, 0, 4); }\n", 1 },
		{ "int *p; int n; void t(void) { __builtin_prefetch(p, n); }\n", 1 },
		{ "void t(void) { __builtin_prefetch(1); }\n", 1 },
		{ "int *p; void t(void) { __builtin_assume_aligned(p); }\n", 1 },
		{ "int *p; void t(void) { __builtin_assume_aligned(p, 1, 2, 3); }\n", 1 },
		{ "void t(void) { __builtin_assume_aligned(1, 8); }\n", 1 },
		{ "int *p; void t(void) { __builtin_assume_aligned(p, 1.5); }\n", 1 },
		{ "struct S { int a; } s; void t(void) { __builtin_assume(s); }\n", 1 },
		{ "void t(void) { __builtin_assume(); }\n", 1 },
		{ "int *p; int n; void t(void) { __builtin_object_size(p, n); }\n", 1 },
		{ "int *p; void t(void) { __builtin_object_size(p, 4); }\n", 1 },
		{ "int *p; void t(void) { __builtin_dynamic_object_size(p); }\n", 1 },
		{ "void t(void) { __builtin_object_size(1, 0); }\n", 1 },
		{ "int y; void t(void) { __builtin_expect_with_probability(1, 1, y); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1, 1.5); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1, -0.1); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1, 2); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1, -1); }\n", 1 },
		{ "void t(void) { __builtin_expect_with_probability(1, 1, 0.0 / 0.0); }\n", 1 },
		{ "int n; void t(void) { __builtin_dynamic_object_size(&n, n); }\n", 1 },
		{ "void t(void) { __builtin_cpu_supports(1); }\n", 1 },
		{ "const char *s; void t(void) { __builtin_cpu_is(s); }\n", 1 },
		{ "void t(void) { __builtin_cpu_supports(); }\n", 1 },
		{ "void t(void) { __builtin_cpu_init(1); }\n", 1 },
		/* A call that is right is not an error. */
		{ "int *p; void t(void) { __builtin_prefetch(p); __builtin_prefetch(p, 1); __builtin_prefetch(p, 0, 3); }\n", 0 },
		{ "void t(void) { __builtin_prefetch((void *)0); (void)__builtin_assume_aligned((void *)0, 8, 0); }\n", 0 }
	};
	struct fe_test_unit unit;
	const struct fe_expr *expr;
	unsigned long errors;
	size_t index;
	int exit_status;
	int status;

	/* The types of the calls. */
	check_expression_type("x86_64", "int *p = 0;", "__builtin_assume_aligned(p, 16)", "pointer to void");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_assume_aligned(p, 16, 4)", "pointer to void");
	check_expression_type("x86_64", "", "__builtin_assume_aligned(0, 16)", "pointer to void");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_prefetch(p)", "void");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_assume(p != 0)", "void");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_object_size(p, 0)", "unsigned long");
	check_expression_type("x86_64", "int *p = 0;", "__builtin_dynamic_object_size(p, 2)", "unsigned long");
	check_expression_type("i386", "int *p = 0;", "__builtin_object_size(p, 0)", "unsigned int");
	check_expression_type("x86_64", "", "__builtin_cpu_supports(\"avx2\")", "int");
	check_expression_type("x86_64", "", "__builtin_cpu_init()", "void");
	check_expression_type("x86_64", "int x = 1;", "__builtin_expect_with_probability(x, 1, 0.5)", "long");
	check_expression_type("x86_64", "", "__builtin_unreachable()", "void");
	check_expression_type("x86_64", "", "__builtin_complex(1.0, 2.0)", "double _Complex");

	/* The size and the cpu queries are folded constants. */
	expr = open_expression(&unit, "x86_64", "int *p = 0;", "__builtin_object_size(p, 0)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_INT);
		CHECK_U64(expr->int_value, UINT64_MAX);
	}

	fe_test_close(&unit);
	expr = open_expression(&unit, "i386", "int *p = 0;", "__builtin_object_size(p, 1)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_INT);
		CHECK_U64(expr->int_value, 0xffffffffU);
	}

	fe_test_close(&unit);
	expr = open_expression(&unit, "x86_64", "", "__builtin_cpu_supports(\"sse4.2\")", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->kind, FE_E_INT);
		CHECK_U64(expr->int_value, 0);
	}

	fe_test_close(&unit);

	/* The probability is dropped and the call is the call of expect. */
	expr = open_expression(&unit, "x86_64", "int x = 1;", "__builtin_expect_with_probability(x, 1, 0.5)", FE_TEST_NO_CODEGEN);
	CHECK(expr != NULL);
	if (expr != NULL) {
		CHECK_I64(expr->builtin, FE_BUILTIN_EXPECT);
		CHECK_U64(expr->arg_count, 2);
	}

	fe_test_close(&unit);

	/* The programs give the values that the meaning of the builtins fixes. */
	for (index = 0; index < sizeof(runs) / sizeof(runs[0]); index++) {
		exit_status = -1;
		status = fe_test_run("x86_64", runs[index].source, &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, runs[index].expected);
		if (status != 0 || exit_status != runs[index].expected)
			printf("  case: %s", runs[index].source);
	}

	/* On a target whose size_t has 32 bits the unknown size has 32 bits. */
	exit_status = -1;
	status = fe_test_run("i386", "int main(void) { char b[4]; return __builtin_object_size(b, 0) == 0xffffffffu; }\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 1);

	/* Each mistake is one error, and a right call is none. */
	for (index = 0; index < sizeof(mistakes) / sizeof(mistakes[0]); index++) {
		errors = errors_of("x86_64", mistakes[index].source, FE_TEST_NO_CODEGEN);
		CHECK_U64(errors, mistakes[index].errors);
		if (errors != mistakes[index].errors)
			printf("  case: %s", mistakes[index].source);
	}

	/* The report of a probability out of the range says so. */
	status = open_unit(&unit, "x86_64", "void t(void) { __builtin_expect_with_probability(1, 1, 1.5); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_I64(fe_test_diag_contains(&unit, "outside the range [0.0, 1.0]"), 1);
	fe_test_close(&unit);

	/* The report of a kind that is not a constant names the builtin that was called. */
	status = open_unit(&unit, "x86_64", "int n; void t(void) { __builtin_dynamic_object_size(&n, n); }\n", FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_I64(fe_test_diag_contains(&unit, "__builtin_dynamic_object_size is not"), 1);
	fe_test_close(&unit);
}

/*
 * Checks __builtin_trap: the IR text names the marker and reads back, the interpreter stops at it, a program that does not reach it runs on, and the
 * assembly of every target holds the target's trapping instruction (ud2 on x86 and i386, brk #1 on arm64, ebreak on riscv64, trap on ppc, illegal on m68k).
 *
 * Values referenced: [SDM2] Vol.2 UD (0F 0B); [A64ISA] BRK; [RVUP] EBREAK; [PPCISA] tw (trap is tw 31,0,0); [M68KPRM] ILLEGAL (4AFC).
 */
static void
test_builtin_trap(void)
{
	static const struct {
		const char *target;
		const char *text;
	} targets[] = {
		{ "x86_64", "\tud2\n" },
		{ "arm64", "\tbrk\t#1\n" },
		{ "riscv64", "\tebreak\n" },
		{ "i386", "\tud2\n" },
		{ "ppc32", "\ttrap\n" },
		{ "ppc64", "\ttrap\n" },
		{ "m68k", "\tillegal\n" }
	};
	static const char source[] =
		"void f(void) { __builtin_trap(); }\n"
		"int g(int x) { if (x) __builtin_trap(); return 1; }\n"
		"int h(void) { return 2; }\n";
	struct fe_test_unit unit;
	struct ir_module again;
	struct ir_interp_options options;
	struct ir_interp_result result;
	struct zc_buf first;
	struct zc_buf second;
	char directory[1024];
	char path[1024];
	char command[3072];
	char output[16384];
	const char *host_bin;
	const char *temporary;
	const char *start;
	const char *end;
	const char *found;
	FILE *file;
	size_t length;
	size_t written;
	size_t index;
	int exit_status;
	int status;

	/* The IR text of the function has the marker, and the text reads back to the same text. */
	status = open_unit(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status == 0 && fe_test_compile(&unit) == 0) {
		zc_buf_init(&first);
		zc_buf_init(&second);
		ir_print(&unit.module, &first);
		zc_buf_putc(&first, 0);
		CHECK(strstr((const char *)first.data, "unreachable.trap") != NULL);
		first.length--;
		ir_module_init(&again, unit.target, &unit.diag);
		CHECK_I64(ir_parse((const char *)first.data, first.length, "trap.ir", &again), 0);
		CHECK_I64(ir_verify(&again, &unit.diag), 0);
		ir_print(&again, &second);
		CHECK_U64(second.length, first.length);
		CHECK(second.length == first.length && memcmp(first.data, second.data, first.length) == 0);
		ir_module_free(&again);
		zc_buf_free(&first);
		zc_buf_free(&second);
	}

	fe_test_close(&unit);

	/* The interpreter stops at the trap. */
	status = open_unit(&unit, "x86_64", "int main(void) { __builtin_trap(); return 0; }\n", 0);
	if (status == 0 && fe_test_compile(&unit) == 0) {
		ir_interp_options_init(&options);
		CHECK_I64(ir_interp_run(&unit.module, &options, &result), 0);
		CHECK_I64(result.status, IR_INTERP_TRAP);
		CHECK(strstr(result.message, "trap executed") != NULL);
		ir_interp_result_free(&result);
	}

	fe_test_close(&unit);

	/* A program that does not reach the trap goes on. */
	exit_status = -1;
	status = fe_test_run("x86_64", "int g(int x) { if (x) __builtin_trap(); return 1; }\nint main(void) { return g(0); }\n", &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 1);

	/* The call is a void expression, and takes no argument. */
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_trap(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_trap(); }\n", 0), 1);

	/* The assembly text of each target. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_builtin_trap: ZCC_HOST_BIN is not set\n");
		return;
	}

	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	length = strlen(temporary);
	CHECK(length + 40U < sizeof(directory));
	snprintf(directory, sizeof(directory), "%s/zcc-test-fe-trap-XXXXXX", temporary);
	CHECK(mkdtemp(directory) != NULL);
	snprintf(path, sizeof(path), "%s/t.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;

	length = strlen(source);
	written = fwrite(source, 1, length, file);
	CHECK_U64(written, length);
	fclose(file);

	for (index = 0;
	     index < sizeof(targets) / sizeof(targets[0]);
	     index++) {
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot '%s' -std=c17 -S t.c -o t.s 2>&1 && cat t.s", directory, host_bin, targets[index].target, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);

		/* The instruction is in f and in g, and not in h. */
		start = strstr(output, "\nf:\n");
		CHECK(start != NULL);
		if (start != NULL) {
			end = strstr(start, ".size f,");
			found = strstr(start, targets[index].text);
			CHECK(end != NULL && found != NULL && found < end);
		}

		start = strstr(output, "\ng:\n");
		CHECK(start != NULL);
		if (start != NULL) {
			end = strstr(start, ".size g,");
			found = strstr(start, targets[index].text);
			CHECK(end != NULL && found != NULL && found < end);
		}

		start = strstr(output, "\nh:\n");
		CHECK(start != NULL);
		if (start != NULL) {
			end = strstr(start, ".size h,");
			found = strstr(start, targets[index].text);
			CHECK(found == NULL || (end != NULL && found > end));
		}

		/* The assembler of the tools knows the instruction. */
		snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target %s --sysroot '%s' -std=c17 -c t.c -o t.o 2>&1 && echo built", directory, host_bin, targets[index].target, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "built") != NULL);
	}

	/* The files are removed. */
	snprintf(path, sizeof(path), "%s/t.c", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/t.s", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/t.o", directory);
	remove(path);
	rmdir(directory);
}

/* Checks debugtrap, ia32_pause and flt_rounds across targets. */
static void
test_builtin_debugtrap_pause_flt(void)
{
	static const struct {
		const char *target;
		const char *text;
	} debugtrap_targets[] = {
		{ "x86_64", "\tint3\n" },
		{ "arm64", "\tbrk #0xf000\n" },
		{ "riscv64", "\tebreak\n" },
		{ "i386", "\tint3\n" },
		{ "ppc64", "\ttrap\n" },
		{ "m68k", "\tillegal\n" }
	};
	static const char debugtrap_source[] =
		"int f(int x) {\n"
		"\t__builtin_debugtrap();\n"
		"\treturn x + 1;\n"
		"}\n";
	struct fe_test_unit unit;
	char directory[1024];
	char path[1024];
	char command[3072];
	char output[16384];
	const char *host_bin;
	const char *temporary;
	FILE *file;
	size_t length;
	size_t written;
	size_t index;
	int status;

	/* debugtrap is void and takes no arguments; ia32_pause fails on non-x86; flt_rounds returns int. */
	check_expression_type("x86_64", "", "__builtin_flt_rounds()", "int");
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_debugtrap(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_debugtrap(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_ia32_pause(1); }\n", 0), 1);
	CHECK_U64(errors_of("arm64", "void f(void) { __builtin_ia32_pause(); }\n", 0), 1);
	CHECK_U64(errors_of("riscv64", "void f(void) { __builtin_ia32_pause(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_flt_rounds(1); }\n", 0), 1);

	/* debugtrap is not noreturn, so the return after it stays in the IR on targets with IR_ASM. */
	status = open_unit(&unit, "x86_64", debugtrap_source, 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_ASM), 1);
	CHECK_U64(count_operation(&unit, "f", IR_RET), 1);
	fe_test_close(&unit);

	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_builtin_debugtrap_pause_flt: ZCC_HOST_BIN is not set\n");
		return;
	}

	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = ".";

	snprintf(directory, sizeof(directory), "%s/zcc-test-fe-dbg-XXXXXX", temporary);
	CHECK(mkdtemp(directory) != NULL);

	/* Checks debugtrap assembly and object build on all targets, keeping the code after debugtrap. */
	snprintf(path, sizeof(path), "%s/d.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		length = strlen(debugtrap_source);
		written = fwrite(debugtrap_source, 1, length, file);
		CHECK_U64(written, length);
		fclose(file);
		for (index = 0;
		     index < sizeof(debugtrap_targets) / sizeof(debugtrap_targets[0]);
		     index++) {
			snprintf(command, sizeof(command),
			         "cd '%s' && '%s/cc' --target %s --sysroot '%s' -std=c17 -S d.c -o d.s 2>&1 && cat d.s",
			         directory, host_bin, debugtrap_targets[index].target, directory);
			status = run_command(command, output, sizeof(output));
			CHECK_I64(status, 0);
			CHECK(function_holds(output, "f", debugtrap_targets[index].text) != 0);
			snprintf(command, sizeof(command),
			         "cd '%s' && '%s/cc' --target %s --sysroot '%s' -std=c17 -c d.c -o d.o 2>&1 && echo built",
			         directory, host_bin, debugtrap_targets[index].target, directory);
			status = run_command(command, output, sizeof(output));
			CHECK_I64(status, 0);
			CHECK(strstr(output, "built") != NULL);
		}
	}

	/* Checks ia32_pause on x86_64 and i386, and flt_rounds on x86_64, arm64, riscv64, i386 and soft-float. */
	snprintf(path, sizeof(path), "%s/p.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		const char *p_src = "void p(void) { __builtin_ia32_pause(); }\n";
		length = strlen(p_src);
		fwrite(p_src, 1, length, file);
		fclose(file);
		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -S p.c -o p.s && cat p.s && '%s/cc' --target x86_64 --sysroot '%s' -c p.c -o p.o && '%s/cc' --target i386 --sysroot '%s' -c p.c -o p32.o && echo built",
		         directory, host_bin, directory, host_bin, directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(function_holds(output, "p", "\tpause\n") != 0);
		CHECK(strstr(output, "built") != NULL);
	}

	snprintf(path, sizeof(path), "%s/r.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		const char *r_src = "int r(void) { return __builtin_flt_rounds(); }\n";
		length = strlen(r_src);
		fwrite(r_src, 1, length, file);
		fclose(file);
		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -S r.c -o r.s && cat r.s && '%s/cc' --target x86_64 --sysroot '%s' -c r.c -o r.o && echo ok",
		         directory, host_bin, directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "stmxcsr") != NULL && strstr(output, "ok") != NULL);

		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target arm64 --sysroot '%s' -S r.c -o r.s && cat r.s && '%s/cc' --target arm64 --sysroot '%s' -c r.c -o r.o && echo ok",
		         directory, host_bin, directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "fpcr") != NULL && strstr(output, "ok") != NULL);

		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target riscv64 --sysroot '%s' -S r.c -o r.s && cat r.s && '%s/cc' --target riscv64 --sysroot '%s' -c r.c -o r.o && echo ok",
		         directory, host_bin, directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "frm") != NULL && strstr(output, "ok") != NULL);

		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target riscv64 -mabi=lp64 --sysroot '%s' -S r.c -o r.s && cat r.s",
		         directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "frm") == NULL);

		snprintf(command, sizeof(command),
		         "cd '%s' && '%s/cc' --target i386 --sysroot '%s' -S r.c -o r.s && cat r.s",
		         directory, host_bin, directory);
		status = run_command(command, output, sizeof(output));
		CHECK_I64(status, 0);
		CHECK(strstr(output, "stmxcsr") == NULL);
	}

	snprintf(path, sizeof(path), "%s/d.c", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/d.s", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/d.o", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/p.c", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/p.s", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/p.o", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/p32.o", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/r.c", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/r.s", directory);
	remove(path);
	snprintf(path, sizeof(path), "%s/r.o", directory);
	remove(path);
	rmdir(directory);
}

/* Compiles source and checks the inline mode and the returns-twice mark of the function name. */
static void
check_function_marks(
	const char *source,
	const char *name,
	enum ir_inline_mode mode,
	int returns_twice)
{
	struct fe_test_unit unit;
	const struct ir_symbol *object;
	int status;

	status = open_unit(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	object = find_object(&unit, name);
	CHECK(object != NULL && object->func != NULL);
	if (object != NULL && object->func != NULL) {
		CHECK_I64(object->func->inline_mode, mode);
		CHECK_I64(object->func->calls_returns_twice, returns_twice);
		if (object->func->inline_mode != mode || object->func->calls_returns_twice != returns_twice)
			printf("  case: %s of %s\n", name, source);
	}

	fe_test_close(&unit);
}

/*
 * Checks which declarations persistent places in .persistent, and that persistent and retain take no argument.
 *
 * Expectations: the GNU C documentation of the variable attribute persistent
 * (an initialized object of static storage that is not const), and the
 * diagnostics of GCC: a warning where the attribute does nothing, an error for
 * arguments, and the section attribute written first winning over it and it
 * over the section attribute written later.
 */
static void
test_persistent_retain(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *object;
	int status;

	/* An initialized object that may change goes to .persistent, a zero initializer included. */
	check_persistent("__attribute__((persistent)) int a = 1;\n", "a", ".persistent");
	check_persistent("__attribute__((persistent)) int z = 0;\n", "z", ".persistent");
	check_persistent("__attribute__((persistent)) static char s[4] = \"ab\";\nchar *use(void) { return s; }\n", "s", ".persistent");
	check_persistent("__attribute__((persistent)) const int *p = 0;\n", "p", ".persistent");
	check_persistent("__attribute__((persistent())) int e = 1;\n", "e", ".persistent");
	check_persistent("extern int x;\n__attribute__((persistent)) int x = 1;\nint x;\n", "x", ".persistent");

	/* A static object of a block too. */
	status = open_unit(&unit, "x86_64", "int f(void) { __attribute__((persistent)) static int n = 3; return n++; }\n", 0);
	if (status == 0) {
		CHECK_I64(fe_test_compile(&unit), 0);
		CHECK_U64(unit.diag.warning_count, 0);
		CHECK_U64(count_persistent(&unit), 1);
		fe_test_close(&unit);
	}

	/* A declaration that gives no value does not mark the object, so a later definition without the attribute is ordinary. */
	check_persistent_refused("__attribute__((persistent)) extern int b;\nint b = 1;\n", 0, 1, "'persistent' attribute is ignored on 'b', which has no initializer");

	/* What persistent does nothing on is told by name. */
	check_persistent_refused("__attribute__((persistent)) int u;\n", 0, 1, "'persistent' attribute is ignored on 'u', which has no initializer");
	check_persistent_refused("__attribute__((persistent)) const int c = 2;\n", 0, 1, "'persistent' attribute is ignored on 'c', which is const");
	check_persistent_refused("__attribute__((persistent)) const int ca[2] = { 1, 2 };\n", 0, 1, "'persistent' attribute is ignored on 'ca', which is const");
	check_persistent_refused("__attribute__((persistent)) __thread int t = 1;\n", 0, 1, "'persistent' attribute is ignored on 't', which is thread-local");
	check_persistent_refused("__attribute__((persistent)) void g(void) { }\n", 0, 1, "'persistent' attribute is ignored on 'g'");
	check_persistent_refused("__attribute__((persistent)) static int h(void) { return 0; }\nint use(void) { return h(); }\n", 0, 1, "'persistent' attribute is ignored on 'h'");
	check_persistent_refused("int f(void) { __attribute__((persistent)) int l = 4; return l; }\n", 0, 1, "'persistent' attribute is ignored on 'l'");
	check_persistent_refused("typedef __attribute__((persistent)) int T;\nT v = 1;\n", 0, 1, "'persistent' attribute is ignored on 'T'");
	check_persistent_refused("struct s { __attribute__((persistent)) int m; } v = { 1 };\n", 0, 1, "'persistent' attribute is ignored on 'm'");
	check_persistent_refused("int f(__attribute__((persistent)) int q) { return q; }\n", 0, 1, "'persistent' attribute is ignored on 'q'");

	/* Neither takes an argument. */
	check_persistent_refused("__attribute__((persistent(1))) int a = 1;\n", 1, 0, "the 'persistent' attribute takes no argument");
	check_persistent_refused("__attribute__((persistent(1, 2))) int a = 1;\n", 1, 0, "the 'persistent' attribute takes no argument");
	check_persistent_refused("__attribute__((retain(1))) int a = 1;\n", 1, 0, "the 'retain' attribute takes no argument");
	check_persistent("__attribute__((retain())) int r = 1;\n", "r", NULL);

	/* Between persistent and section the one written first wins, in one declaration and across two. */
	check_persistent_refused("__attribute__((section(\"mine\"), persistent)) int a = 1;\n", 0, 1, "'persistent' attribute is ignored on 'a': it conflicts with 'section'");
	check_persistent_refused("__attribute__((section(\"mine\"))) __attribute__((persistent)) int a = 1;\n", 0, 1, "it conflicts with 'section'");
	check_persistent_refused("__attribute__((section(\"mine\"))) extern int a;\n__attribute__((persistent)) int a = 1;\n", 0, 1, "'persistent' attribute is ignored on 'a': it conflicts with 'section'");

	status = open_unit(&unit, "x86_64", "__attribute__((persistent, section(\"mine\"))) int b = 1;\n__attribute__((persistent)) int c = 1;\n__attribute__((section(\"other\"))) extern int c;\n", 0);
	if (status == 0) {
		CHECK_I64(fe_test_compile(&unit), 0);
		CHECK_U64(unit.diag.warning_count, 2);
		CHECK_I64(fe_test_diag_contains(&unit, "'section' attribute is ignored on 'b': it conflicts with 'persistent'"), 1);
		CHECK_I64(fe_test_diag_contains(&unit, "'section' attribute is ignored on 'c': it conflicts with 'persistent'"), 1);
		object = find_object(&unit, "b");
		CHECK(object != NULL && object->section != NULL);
		if (object != NULL && object->section != NULL)
			CHECK_STR(object->section, ".persistent");

		object = find_object(&unit, "c");
		CHECK(object != NULL && object->section != NULL);
		if (object != NULL && object->section != NULL)
			CHECK_STR(object->section, ".persistent");

		fe_test_close(&unit);
	}
}

/* Checks that the inlining attributes and the setjmp mark reach the function of the IR. */
static void
test_inline_attributes(void)
{
	/* noinline and always_inline, in either order, with noinline winning. */
	check_function_marks("__attribute__((noinline)) int a(void) { return 1; }\n", "a", IR_INLINE_NEVER, 0);
	check_function_marks("__attribute__((always_inline)) static inline int b(void) { return 2; }\nint use(void) { return b(); }\n", "b", IR_INLINE_ALWAYS, 0);
	check_function_marks("__attribute__((noinline, always_inline)) int e(void) { return 5; }\n", "e", IR_INLINE_NEVER, 0);
	check_function_marks("__attribute__((always_inline, noinline)) int e(void) { return 5; }\n", "e", IR_INLINE_NEVER, 0);

	/* The word inline alone is a hint, and a plain function has no mode. */
	check_function_marks("static inline int c(void) { return 3; }\nint use(void) { return c(); }\n", "c", IR_INLINE_HINT, 0);
	check_function_marks("int d(void) { return 4; }\n", "d", IR_INLINE_DEFAULT, 0);

	/* A definition keeps what its earlier declaration said. */
	check_function_marks("int f(void) __attribute__((noinline));\nint f(void) { return 6; }\n", "f", IR_INLINE_NEVER, 0);

	/* A function that calls setjmp is marked, and no other. */
	check_function_marks("int setjmp(void *);\nint g(void *p) { return setjmp(p); }\nint h(void) { return 1; }\n", "g", IR_INLINE_DEFAULT, 1);
	check_function_marks("int setjmp(void *);\nint g(void *p) { return setjmp(p); }\nint h(void) { return 1; }\n", "h", IR_INLINE_DEFAULT, 0);
}

/* Checks that the cpp's list of builtins for __has_builtin holds every builtin of the front end's table. */
static void
test_has_builtin_list(void)
{
	const char *name;
	size_t index;
	size_t keyword;
	size_t size;
	char spelling[64];
	int different;
	int sized;
	static const char *const sizes[] = { "1", "2", "4", "8" };
	static const char *const keywords[] = {
		"__builtin_va_start",
		"__builtin_va_arg",
		"__builtin_va_end",
		"__builtin_va_copy",
		"__builtin_offsetof",
		"__builtin_types_compatible_p"
	};

	/* Every name of the table is known, and the table is not empty. */
	CHECK(fe_builtin_table_name(0) != NULL);
	for (index = 0; ; index++) {
		name = fe_builtin_table_name(index);
		if (name == NULL)
			break;

		CHECK_I64(pp_builtin_value(name), 1);
	}

	/* Every operation of the __sync_ family is known, plain and with a size but _16; synchronize takes no size. */
	CHECK(fe_builtin_sync_name(0) != NULL);
	for (index = 0; ; index++) {
		name = fe_builtin_sync_name(index);
		if (name == NULL)
			break;

		snprintf(spelling, sizeof(spelling), "__sync_%s", name);
		CHECK_I64(pp_builtin_value(spelling), 1);
		different = strcmp(name, "synchronize");
		sized = 1;
		if (different == 0)
			sized = 0;

		for (size = 0; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
			snprintf(spelling, sizeof(spelling), "__sync_%s_%s", name, sizes[size]);
			CHECK_I64(pp_builtin_value(spelling), sized);
		}

		snprintf(spelling, sizeof(spelling), "__sync_%s_16", name);
		CHECK_I64(pp_builtin_value(spelling), 0);
	}

	CHECK_I64(pp_builtin_value("__sync_no_such_operation"), 0);

	/* The keywords that are used like functions are known too. */
	for (keyword = 0; keyword < sizeof(keywords) / sizeof(keywords[0]); keyword++)
		CHECK_I64(pp_builtin_value(keywords[keyword]), 1);

	/* The type and the unknown names are not. */
	CHECK_I64(pp_builtin_value("__builtin_va_list"), 0);
	CHECK_I64(pp_builtin_value("__builtin_no_such_function"), 0);
	CHECK_I64(pp_builtin_value("foo"), 0);
	CHECK_I64(pp_builtin_value(""), 0);
}

/* Compiles source and returns how many errors were reported by the whole translation, with the aliases resolved. */
static unsigned long
compile_errors_of(
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Translates the unit; a failed one has errors. */
	status = open_unit(&unit, "x86_64", source, 0);
	if (status != 0)
		return 999;

	fe_test_compile(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Reports the number of errors. */
	return errors;
}

/* Checks the alias attribute: a declaration that is another name of a symbol defined in the unit. */
static void
test_alias_attribute(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	int status;

	/* The attribute is known to __has_attribute. */
	CHECK_U64(compile_errors_of("#if !__has_attribute(alias)\n#error no alias\n#endif\n"), 0);

	/* An alias of a function is an undefined symbol of its own that names the function. */
	status = open_unit(&unit, "x86_64",
	                   "void f(void) { }\n"
	                   "void g(void) __attribute__((alias(\"f\")));\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_object(&unit, "g");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->defined, 0);
		CHECK(symbol->alias != NULL);
		if (symbol->alias != NULL)
			CHECK_STR(symbol->alias, "f");

		CHECK_I64(symbol->discardable, 0);
	}

	fe_test_close(&unit);

	/* An alias of an object, weak, and a target that only the alias uses and that is static are kept. */
	status = open_unit(&unit, "x86_64",
	                   "static int o = 3;\n"
	                   "extern int a __attribute__((weak, alias(\"o\")));\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_object(&unit, "o");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->defined, 1);

	symbol = find_object(&unit, "a");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->weak, 1);
		CHECK(symbol->alias != NULL);
	}

	fe_test_close(&unit);

	/* An alias of an object declared extern defines nothing of its own. */
	status = open_unit(&unit, "x86_64",
	                   "int b = 5;\n"
	                   "extern int a __attribute__((alias(\"b\")));\n"
	                   "int get(void) { return a; }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_object(&unit, "a");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->defined, 0);
		CHECK(symbol->alias != NULL);
		if (symbol->alias != NULL)
			CHECK_STR(symbol->alias, "b");
	}

	fe_test_close(&unit);

	/* With an initializer it is a definition, without extern a tentative one, and another alias is not a target. */
	CHECK_U64(compile_errors_of("int b = 5;\nint a __attribute__((alias(\"b\"))) = 3;\n"), 1);
	CHECK_U64(compile_errors_of("int b = 5;\nint a __attribute__((alias(\"b\")));\n"), 1);
	CHECK_U64(compile_errors_of("int b[3];\nint a[3] __attribute__((alias(\"b\")));\n"), 1);
	CHECK_U64(compile_errors_of("int b = 5;\nextern int a __attribute__((alias(\"b\")));\nint a;\n"), 1);
	CHECK_U64(compile_errors_of("int b = 5;\nextern int a __attribute__((alias(\"b\")));\nextern int c __attribute__((alias(\"a\")));\n"), 1);

	/* A name given by an asm label is the name of the target. */
	CHECK_U64(compile_errors_of("void f(void) __asm__(\"real\");\nvoid f(void) { }\nvoid g(void) __attribute__((alias(\"real\")));\n"), 0);

	/* A target the unit does not define, a target of another kind, a definition of the alias, and an empty target are errors. */
	CHECK_U64(compile_errors_of("void g(void) __attribute__((alias(\"nowhere\")));\n"), 1);
	CHECK_U64(compile_errors_of("extern void f(void);\nvoid g(void) __attribute__((alias(\"f\")));\n"), 1);
	CHECK_U64(compile_errors_of("int f = 1;\nvoid g(void) __attribute__((alias(\"f\")));\n"), 1);
	CHECK_U64(compile_errors_of("void f(void) { }\nvoid g(void) __attribute__((alias(\"f\")));\nvoid g(void) { }\n"), 1);
	CHECK_U64(compile_errors_of("void f(void) { }\nvoid g(void) __attribute__((alias(\"\")));\n"), 1);
}

/* Checks the default visibility of -fvisibility=: it is given to the definitions with external linkage that name no visibility, and to nothing else. */
static void
test_default_visibility(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	size_t index;
	int status;
	static const struct {
		const char *name;
		unsigned visibility;
	} expected[] = {
		{ "tent", ZC_STV_HIDDEN },
		{ "in", ZC_STV_HIDDEN },
		{ "wk", ZC_STV_HIDDEN },
		{ "f", ZC_STV_HIDDEN },
		{ "g", ZC_STV_HIDDEN },
		{ "ex", ZC_STV_DEFAULT },
		{ "pr", ZC_STV_PROTECTED },
		{ "api", ZC_STV_DEFAULT },
		{ "h", ZC_STV_DEFAULT },
		{ "uo", ZC_STV_DEFAULT },
		{ "uf", ZC_STV_DEFAULT }
	};

	status = open_unit(&unit, "x86_64",
	                   "int tent;\n"
	                   "int in = 1;\n"
	                   "__attribute__((weak)) int wk = 2;\n"
	                   "__attribute__((visibility(\"default\"))) int ex = 3;\n"
	                   "__attribute__((visibility(\"protected\"))) int pr = 4;\n"
	                   "static int st = 5;\n"
	                   "extern int uo;\n"
	                   "void uf(void);\n"
	                   "__attribute__((visibility(\"default\"))) void api(void);\n"
	                   "int f(void) { uf(); return tent + in + wk + ex + pr + st + uo; }\n"
	                   "void api(void) { }\n"
	                   "int g(void) __attribute__((alias(\"f\")));\n"
	                   "__attribute__((visibility(\"default\"))) int h(void) __attribute__((alias(\"f\")));\n",
	                   0);
	CHECK_I64(status, 0);
	unit.options.default_visibility = ZC_STV_HIDDEN;
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
		symbol = find_object(&unit, expected[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->visibility, expected[index].visibility);
	}

	/* A static object keeps its internal linkage and the default visibility. */
	symbol = find_object(&unit, "st");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
		CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	}

	fe_test_close(&unit);

	/* Without the option a definition keeps the default visibility. */
	status = open_unit(&unit, "x86_64", "int init = 1;\nint f(void) { return init; }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_object(&unit, "f");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);

	fe_test_close(&unit);
}

/*
 * Checks declarations of one name that give different visibilities: the
 * first one named is kept with one warning, and two in one declaration are
 * an error.
 *
 * Expectations: GCC keeps the earlier visibility with a warning and refuses
 * two in one declaration; clang refuses both.
 */
static void
test_visibility_conflict(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	size_t index;
	int status;
	static const struct {
		const char *name;
		unsigned visibility;
	} expected[] = {
		{ "dh", ZC_STV_DEFAULT },
		{ "hd", ZC_STV_HIDDEN },
		{ "pi", ZC_STV_PROTECTED },
		{ "same", ZC_STV_HIDDEN },
		{ "block", ZC_STV_HIDDEN }
	};

	/* Every later declaration that differs warns; the ones of same do not differ. */
	status = open_unit(&unit, "x86_64",
	                   "#define V(v) __attribute__((visibility(v)))\n"
	                   "extern int dh V(\"default\");\n"
	                   "extern int dh V(\"hidden\");\n"
	                   "int dh = 1;\n"
	                   "extern int hd V(\"hidden\");\n"
	                   "extern int hd V(\"default\");\n"
	                   "V(\"default\") int hd = 2;\n"
	                   "void pi(void) V(\"protected\");\n"
	                   "void pi(void) V(\"internal\");\n"
	                   "void pi(void) { }\n"
	                   "extern int same V(\"hidden\");\n"
	                   "int same V(\"hidden\") = 3;\n"
	                   "int g(void) { extern int block V(\"hidden\"); return block; }\n"
	                   "int h(void) { extern int block V(\"default\"); return block; }\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 5);
	CHECK(fe_test_diag_contains(&unit, "'dh' is redeclared with a different visibility"));
	CHECK(fe_test_diag_contains(&unit, "'block' is redeclared with a different visibility"));
	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++) {
		symbol = find_object(&unit, expected[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->visibility, expected[index].visibility);
	}

	fe_test_close(&unit);

	/* One declaration names one visibility: in one list, in two, and before and after the declarator. */
	CHECK_U64(errors_of("x86_64", "int a __attribute__((visibility(\"hidden\"), visibility(\"default\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "int a __attribute__((visibility(\"hidden\"))) __attribute__((visibility(\"default\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "__attribute__((visibility(\"hidden\"))) int a __attribute__((visibility(\"default\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "[[gnu::visibility(\"hidden\")]] int a __attribute__((visibility(\"default\")));\n", FE_TEST_SYNTAX_ONLY), 1);
	CHECK_U64(errors_of("x86_64", "__attribute__((visibility(\"hidden\"))) int a __attribute__((visibility(\"hidden\")));\n", FE_TEST_SYNTAX_ONLY), 0);
}

/*
 * Checks #pragma GCC visibility: the visibility on top of its stack goes to
 * each name with external linkage declared under it for which no declaration
 * named one, and malformed lines are warned about.
 *
 * Expectations: GCC's treatment of the visibility pragma; a name declared
 * without one before and again under it takes it (clang keeps the default).
 */
static void
test_visibility_pragma(void)
{
	struct fe_test_unit unit;
	const struct ir_symbol *symbol;
	size_t index;
	int status;
	static const struct {
		const char *name;
		unsigned visibility;
	} inside[] = {
		{ "used_extern", ZC_STV_HIDDEN },
		{ "tent", ZC_STV_HIDDEN },
		{ "init", ZC_STV_HIDDEN },
		{ "fn", ZC_STV_HIDDEN },
		{ "al", ZC_STV_HIDDEN },
		{ "block", ZC_STV_HIDDEN },
		{ "stat", ZC_STV_DEFAULT },
		{ "attr_in", ZC_STV_DEFAULT },
		{ "outside", ZC_STV_DEFAULT }
	}, nested[] = {
		{ "nest_default", ZC_STV_DEFAULT },
		{ "nest_after", ZC_STV_HIDDEN },
		{ "prot", ZC_STV_PROTECTED },
		{ "inter", ZC_STV_INTERNAL }
	}, redeclared[] = {
		{ "again", ZC_STV_HIDDEN },
		{ "attr_first", ZC_STV_DEFAULT },
		{ "plain_first", ZC_STV_HIDDEN },
		{ "plain_fn", ZC_STV_HIDDEN },
		{ "pragma_first", ZC_STV_HIDDEN },
		{ "late", ZC_STV_HIDDEN }
	};

	/* The names declared under the pragma take it; static ones and ones with an attribute do not. */
	status = open_unit(&unit, "x86_64",
	                   "#pragma GCC visibility push(hidden)\n"
	                   "extern int used_extern;\n"
	                   "int tent;\n"
	                   "int init = 1;\n"
	                   "void fn(void) { }\n"
	                   "void al(void) __attribute__((alias(\"fn\")));\n"
	                   "static int stat = 1;\n"
	                   "extern int attr_in __attribute__((visibility(\"default\")));\n"
	                   "int attr_in = 1;\n"
	                   "#pragma GCC visibility pop\n"
	                   "int outside = 1;\n"
	                   "int use(void) {\n"
	                   "#pragma GCC visibility push(hidden)\n"
	                   "\textern int block;\n"
	                   "#pragma GCC visibility pop\n"
	                   "\treturn used_extern + block + stat;\n"
	                   "}\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	for (index = 0; index < sizeof(inside) / sizeof(inside[0]); index++) {
		symbol = find_object(&unit, inside[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->visibility, inside[index].visibility);
	}

	fe_test_close(&unit);

	/* The pragmas nest; pop goes back to the visibility pushed before. */
	status = open_unit(&unit, "x86_64",
	                   "#pragma GCC visibility push(hidden)\n"
	                   "#pragma GCC visibility push(default)\n"
	                   "int nest_default = 1;\n"
	                   "#pragma GCC visibility pop\n"
	                   "int nest_after = 1;\n"
	                   "#pragma GCC visibility push(protected)\n"
	                   "int prot = 1;\n"
	                   "#pragma GCC visibility push(internal)\n"
	                   "int inter = 1;\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	for (index = 0; index < sizeof(nested) / sizeof(nested[0]); index++) {
		symbol = find_object(&unit, nested[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->visibility, nested[index].visibility);
	}

	fe_test_close(&unit);

	/* Declarations before and after; only the redeclaration with another visibility warns. */
	status = open_unit(&unit, "x86_64",
	                   "int plain_first = 1;\n"
	                   "void plain_fn(void) { }\n"
	                   "extern int again;\n"
	                   "extern int attr_first __attribute__((visibility(\"default\")));\n"
	                   "#pragma GCC visibility push(hidden)\n"
	                   "extern int again;\n"
	                   "extern int attr_first;\n"
	                   "extern int plain_first;\n"
	                   "void plain_fn(void);\n"
	                   "extern int pragma_first;\n"
	                   "#pragma GCC visibility pop\n"
	                   "int again = 1;\n"
	                   "int attr_first = 1;\n"
	                   "extern int pragma_first __attribute__((visibility(\"default\")));\n"
	                   "int pragma_first = 1;\n"
	                   "int late = 4;\n"
	                   "extern int late __attribute__((visibility(\"hidden\")));\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 1);
	CHECK(fe_test_diag_contains(&unit, "'pragma_first' is redeclared with a different visibility"));
	for (index = 0; index < sizeof(redeclared) / sizeof(redeclared[0]); index++) {
		symbol = find_object(&unit, redeclared[index].name);
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_U64(symbol->visibility, redeclared[index].visibility);
	}

	fe_test_close(&unit);

	/* push(default) wins over -fvisibility=hidden. */
	status = open_unit(&unit, "x86_64",
	                   "#pragma GCC visibility push(default)\n"
	                   "int kept = 1;\n"
	                   "#pragma GCC visibility pop\n"
	                   "int chosen = 1;\n",
	                   0);
	CHECK_I64(status, 0);
	unit.options.default_visibility = ZC_STV_HIDDEN;
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	symbol = find_object(&unit, "kept");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);

	symbol = find_object(&unit, "chosen");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);

	fe_test_close(&unit);

	/* The words of the lines are not expanded as macros. */
	status = open_unit(&unit, "x86_64",
	                   "#define hidden default\n"
	                   "#pragma GCC visibility push(hidden)\n"
	                   "int raw = 1;\n",
	                   0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	symbol = find_object(&unit, "raw");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);

	fe_test_close(&unit);

	/* A line that is not push(NAME) or pop warns, also an unmatched pop at the end of the file. */
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push(H)\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push(\"hidden\")\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push hidden\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push(hidden\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility hidden\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility\nint a;\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "int a;\n#pragma GCC visibility pop\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push(hidden) x\nint a;\n#pragma GCC visibility pop y\n", 0), 2);
	CHECK_U64(warnings_of("x86_64", "#pragma GCC visibility push(hidden)\nint a;\n#pragma GCC visibility pop\n", 0), 0);
}

/* Checks that the cpp's list of attributes for __has_attribute agrees with the front end's table of attributes. */
static void
test_has_attribute_list(void)
{
	const char *name;
	size_t index;
	int supported;
	long known;

	/* The table is not empty. */
	supported = 0;
	CHECK(fe_builtin_attribute_name(0, &supported) != NULL);

	/* Every attribute that is no error to use is known, and every other is not; the cpp's list holds 48 names. */
	known = 0;
	for (index = 0; ; index++) {
		name = fe_builtin_attribute_name(index, &supported);
		if (name == NULL)
			break;

		CHECK_I64(pp_gnu_attribute_value(name), supported);
		known += supported;
	}

	CHECK_I64(known, 48);

	/* The spelling with underscores, and the names that are no attribute. */
	CHECK_I64(pp_gnu_attribute_value("__packed__"), 1);
	CHECK_I64(pp_gnu_attribute_value("____"), 0);
	CHECK_I64(pp_gnu_attribute_value("nodiscard"), 0);
	CHECK_I64(pp_gnu_attribute_value(""), 0);
}

/*
 * Checks the bit-count builtins (clz, ctz, popcount, parity, ffs) and the builtins that stand for the functions of <string.h>: their types, their
 * mistakes, their values in the interpreter on a target with a 64-bit long and on one with a 32-bit long, the folding of a constant argument, and the
 * IR they make (an expansion with no call for the counts, a block copy for a memcpy of constant length and a call of the function otherwise).
 */
static void
test_builtin_bits_and_library(void)
{
	static const char bits_declarations[] =
		"volatile unsigned u;\n"
		"volatile unsigned long ul;\n"
		"volatile unsigned long long ull;\n"
		"volatile int i;\n"
		"volatile long l;\n"
		"volatile long long ll;\n";
	static const char *const bits_sources[3] = {
		"int main(void) {\n"
		"\tu = 1; if (__builtin_clz(u) != 31) return 1;\n"
		"\tu = 0x80000000u; if (__builtin_clz(u) != 0) return 2;\n"
		"\tull = 1; if (__builtin_clzll(ull) != 63) return 3;\n"
		"\tul = 1; if (__builtin_clzl(ul) != (int)(8 * sizeof(long)) - 1) return 4;\n"
		"\tu = 8; if (__builtin_ctz(u) != 3) return 5;\n"
		"\tull = 1ull << 40; if (__builtin_ctzll(ull) != 40) return 6;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\tu = 0xffu; if (__builtin_popcount(u) != 8) return 7;\n"
		"\tull = ~0ull; if (__builtin_popcountll(ull) != 64) return 8;\n"
		"\tu = 7; if (__builtin_parity(u) != 1) return 9;\n"
		"\tull = 3; if (__builtin_parityll(ull) != 0) return 10;\n"
		"\ti = 0; if (__builtin_ffs(i) != 0) return 11;\n"
		"\ti = -2147483647 - 1; if (__builtin_ffs(i) != 32) return 12;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\tll = (long long)(1ull << 63); if (__builtin_ffsll(ll) != 64) return 13;\n"
		"\tl = 0; if (__builtin_ffsl(l) != 0) return 14;\n"
		"\tu = 0; if (__builtin_clz(u) != 32 || __builtin_ctz(u) != 32) return 15;\n"
		"\tul = 12; if (__builtin_ctzl(ul) != 2 || __builtin_popcountl(ul) != 2) return 16;\n"
		"\tl = 40; if (__builtin_ffsl(l) != 4) return 17;\n"
		"\tull = 0x0123456789abcdefull; if (__builtin_popcountll(ull) != 32 || __builtin_clzll(ull) != 7 || __builtin_ctzll(ull) != 0) return 18;\n"
		"\treturn 0;\n"
		"}\n"
	};
	static const char library_source[] =
		"volatile unsigned long n;\n"
		"int main(void) {\n"
		"\tunsigned char b[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };\n"
		"\tunsigned char c[9];\n"
		"\tunsigned long v;\n"
		"\t__builtin_memcpy(&v, b + 1, 8);\n"
		"\tif (v != 0x0908070605040302ul) return 1;\n"
		"\tn = 5; __builtin_memcpy(c, b, n);\n"
		"\tif (c[4] != 5) return 2;\n"
		"\tn = 9; __builtin_memset(c, 7, n);\n"
		"\tif (c[8] != 7) return 3;\n"
		"\t__builtin_memset(c, 0, 4);\n"
		"\tif (c[3] != 0 || c[4] != 7) return 4;\n"
		"\tif (__builtin_strlen(\"abc\") != 3) return 5;\n"
		"\treturn 0;\n"
		"}\n";
	static const char declared_source[] =
		"void *memcpy(void *, const void *, unsigned long);\n"
		"int main(void) {\n"
		"\tunsigned char b[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };\n"
		"\tunsigned long v;\n"
		"\t__builtin_memcpy(&v, b + 1, 8);\n"
		"\tmemcpy(&v, b, 8);\n"
		"\treturn v == 0x0807060504030201ul ? 0 : 1;\n"
		"}\n";
	static const char *const targets[] = { "x86_64", "i386" };
	struct fe_test_unit unit;
	size_t index;
	size_t part;
	char source[1024];
	uint32_t symbol;
	int exit_status;
	int status;

	/* The counts are ints, and the functions have the types their prototypes give. */
	check_expression_type("x86_64", "", "__builtin_clz(1u)", "int");
	check_expression_type("x86_64", "", "__builtin_popcountll(1ull)", "int");
	check_expression_type("x86_64", "", "__builtin_ffs(1)", "int");
	check_expression_type("x86_64", "", "__builtin_strlen(\"ab\")", "unsigned long");
	check_expression_type("x86_64", "", "__builtin_memcpy((void *)0, (void *)0, 1)", "pointer to void");
	check_expression_type("x86_64", "", "__builtin_strchr(\"a\", 'a')", "pointer to char");
	check_expression_type("x86_64", "", "__builtin_memcmp((void *)0, (void *)0, 1)", "int");

	/* A wrong number or kind of arguments is one mistake. */
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_clz(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_clz(1, 2); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_clz(1.5); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void *p, void *q) { __builtin_memcpy(p, q); }\n", 0), 1);

	/* A constant argument folds, so the count may be an array size or an enumerator. */
	CHECK_U64(errors_of("x86_64", "static int a[__builtin_ctz(8u) == 3 ? 1 : -1]; enum { E = __builtin_popcount(0xf0u) };\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "static int a[__builtin_clz(1u) == 31 && __builtin_ffs(0) == 0 && __builtin_parity(7u) == 1 ? 1 : -1];\n", 0), 0);

	/* The counts and the functions run, on a target whose long has 64 bits and on one whose long has 32. */
	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		for (part = 0; part < 3; part++) {
			snprintf(source, sizeof(source), "%s%s", bits_declarations, bits_sources[part]);
			status = fe_test_run(targets[index], source, &exit_status, NULL);
			CHECK_I64(status, 0);
			CHECK_I64(exit_status, 0);
		}
	}

	status = fe_test_run("x86_64", library_source, &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);
	status = fe_test_run("x86_64", declared_source, &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* A memcpy of constant length is a block copy and needs no call. */
	status = open_unit(&unit, "x86_64", "void f(void *d, const void *s) { __builtin_memcpy(d, s, 8); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_MEMCPY), 1);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 0);
	fe_test_close(&unit);

	/* With a length that is not a constant it is a call of memcpy. */
	status = open_unit(&unit, "x86_64", "void f(void *d, const void *s, unsigned long n) { __builtin_memcpy(d, s, n); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 1);
	symbol = ir_symbol_find(&unit.module, "memcpy");
	CHECK(symbol != IR_NONE);
	fe_test_close(&unit);

	/* The other functions are calls of the function of the same name. */
	status = open_unit(&unit, "x86_64", "int g(const void *a, const void *b) { return __builtin_memcmp(a, b, 4); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "g", IR_CALL), 1);
	symbol = ir_symbol_find(&unit.module, "memcmp");
	CHECK(symbol != IR_NONE);
	fe_test_close(&unit);

	/* A length that overflows as a constant is no mistake of the builtin: it is a call, as it is for any function. */
	CHECK_U64(errors_of("x86_64", "void f(void *d, const void *s) { __builtin_memcpy(d, s, 2147483647 + 1); }\n", 0), 0);

	/* A name of the library that the unit uses for an object is reported, not a crash. */
	CHECK_U64(errors_of("x86_64", "int memcpy;\nvoid f(void *d, const void *s, unsigned long n) { __builtin_memcpy(d, s, n); }\n", 0), 1);

	/* A count of a value known only at run time is expanded and calls nothing. */
	status = open_unit(&unit, "x86_64", "int h(unsigned long long x) { return __builtin_clzll(x); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "h", IR_CALL), 0);
	fe_test_close(&unit);

	/* Rotates, bitreverse and clrsb: types, mistakes, constant folding and runtime execution. */
	check_expression_type("x86_64", "", "__builtin_rotateleft8(1, 2)", "unsigned char");
	check_expression_type("x86_64", "", "__builtin_rotateleft16(1, 2)", "unsigned short");
	check_expression_type("x86_64", "", "__builtin_rotateleft32(1, 2)", "unsigned int");
	check_expression_type("x86_64", "", "__builtin_rotateleft64(1, 2)", "unsigned long");
	check_expression_type("i386", "", "__builtin_rotateright64(1, 2)", "unsigned long long");
	check_expression_type("x86_64", "", "__builtin_bitreverse8(1)", "unsigned char");
	check_expression_type("x86_64", "", "__builtin_bitreverse16(1)", "unsigned short");
	check_expression_type("x86_64", "", "__builtin_bitreverse32(1)", "unsigned int");
	check_expression_type("x86_64", "", "__builtin_bitreverse64(1)", "unsigned long");
	check_expression_type("x86_64", "", "__builtin_clrsb(1)", "int");
	check_expression_type("x86_64", "", "__builtin_clrsbl(1L)", "int");
	check_expression_type("x86_64", "", "__builtin_clrsbll(1LL)", "int");
	CHECK_U64(errors_of("x86_64", "unsigned f(void) { return __builtin_rotateleft32(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "unsigned f(void) { return __builtin_rotateleft32(1.0, 1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "unsigned f(void) { return __builtin_bitreverse8(1, 2); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_clrsb(1.5); }\n", 0), 1);
	CHECK_U64(errors_of_c17("x86_64",
	                        "_Static_assert(__builtin_rotateleft8(0x81u, 1) == 3u, \"rl8\");\n"
	                        "_Static_assert(__builtin_rotateright8(0x81u, 9) == 0xc0u, \"rr8\");\n"
	                        "_Static_assert(__builtin_rotateleft16(0x8001u, 0) == 0x8001u, \"rl16 0\");\n"
	                        "_Static_assert(__builtin_rotateright32(0x12345678u, 4) == 0x81234567u, \"rr32\");\n"
	                        "_Static_assert(__builtin_rotateleft64(1ull, 63) == (1ull << 63), \"rl64\");\n"),
	          0);
	CHECK_U64(errors_of_c17("x86_64",
	                        "_Static_assert(__builtin_bitreverse8(0xb4u) == 0x2du, \"br8\");\n"
	                        "_Static_assert(__builtin_bitreverse16(0x0001u) == 0x8000u, \"br16\");\n"
	                        "_Static_assert(__builtin_bitreverse32(0x12345678u) == 0x1e6a2c48u, \"br32\");\n"
	                        "_Static_assert(__builtin_bitreverse64(1ull) == (1ull << 63), \"br64\");\n"),
	          0);
	CHECK_U64(errors_of_c17("x86_64",
	                        "_Static_assert(__builtin_clrsb(0) == 31 && __builtin_clrsb(-1) == 31, \"clrsb 0/-1\");\n"
	                        "_Static_assert(__builtin_clrsb(-2) == 30 && __builtin_clrsbll(-1LL) == 63, \"clrsb -2\");\n"),
	          0);
	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		status = fe_test_run(targets[index],
		                     "volatile unsigned char u8 = 0x81;\n"
		                     "volatile unsigned short u16 = 0x1234;\n"
		                     "volatile unsigned int u32 = 0x12345678u;\n"
		                     "volatile unsigned long long u64 = 0x0123456789abcdefull;\n"
		                     "volatile int s = 9;\n"
		                     "int main(void) {\n"
		                     "  if (__builtin_rotateleft8(u8, s) != 3) return 1;\n"
		                     "  if (__builtin_rotateright8(u8, s) != 0xc0) return 2;\n"
		                     "  if (__builtin_rotateleft16(u16, 4) != 0x2341) return 3;\n"
		                     "  if (__builtin_rotateright16(u16, 0) != 0x1234) return 4;\n"
		                     "  return 0;\n"
		                     "}\n",
		                     &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
		status = fe_test_run(targets[index],
		                     "volatile unsigned int u32 = 0x12345678u;\n"
		                     "volatile unsigned long long u64 = 0x0123456789abcdefull;\n"
		                     "volatile int s = 4;\n"
		                     "int main(void) {\n"
		                     "  if (__builtin_rotateleft32(u32, s) != 0x23456781u) return 1;\n"
		                     "  if (__builtin_rotateright32(u32, 36) != 0x81234567u) return 2;\n"
		                     "  if (__builtin_rotateleft64(u64, 8) != 0x23456789abcdef01ull) return 3;\n"
		                     "  if (__builtin_rotateright64(u64, 64) != u64) return 4;\n"
		                     "  return 0;\n"
		                     "}\n",
		                     &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
		status = fe_test_run(targets[index],
		                     "volatile unsigned char u8 = 0xb4;\n"
		                     "volatile unsigned short u16 = 0x1234;\n"
		                     "volatile unsigned int u32 = 0x12345678u;\n"
		                     "volatile unsigned long long u64 = 0x0123456789abcdefull;\n"
		                     "int main(void) {\n"
		                     "  if (__builtin_bitreverse8(u8) != 0x2d) return 1;\n"
		                     "  if (__builtin_bitreverse16(u16) != 0x2c48) return 2;\n"
		                     "  if (__builtin_bitreverse32(u32) != 0x1e6a2c48u) return 3;\n"
		                     "  if (__builtin_bitreverse64(u64) != 0xf7b3d591e6a2c480ull) return 4;\n"
		                     "  return 0;\n"
		                     "}\n",
		                     &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
		status = fe_test_run(targets[index],
		                     "volatile int vi;\n"
		                     "volatile long vl;\n"
		                     "volatile long long vll;\n"
		                     "int main(void) {\n"
		                     "  vi = 0; if (__builtin_clrsb(vi) != 31) return 1;\n"
		                     "  vi = -1; if (__builtin_clrsb(vi) != 31) return 2;\n"
		                     "  vi = 1; if (__builtin_clrsb(vi) != 30) return 3;\n"
		                     "  vi = -2; if (__builtin_clrsb(vi) != 30) return 4;\n"
		                     "  vi = -2147483647 - 1; if (__builtin_clrsb(vi) != 0) return 5;\n"
		                     "  vl = 0; if (__builtin_clrsbl(vl) != (int)(8 * sizeof(long)) - 1) return 6;\n"
		                     "  vll = -1; if (__builtin_clrsbll(vll) != 63) return 7;\n"
		                     "  return 0;\n"
		                     "}\n",
		                     &exit_status, NULL);
		CHECK_I64(status, 0);
		CHECK_I64(exit_status, 0);
	}

	/* launder keeps the pointer type and refuses non-object pointers. */
	check_expression_type("x86_64", "const int *p;", "__builtin_launder(p)", "pointer to const int");
	check_expression_type("x86_64", "void *p;", "__builtin_launder(p)", "pointer to void");
	CHECK_U64(errors_of("x86_64", "void f(void (*fp)(void)) { __builtin_launder(fp); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_launder(0); }\n", 0), 1);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  int x = 42; int *p = __builtin_launder(&x);\n"
	                     "  return *p == 42 ? 0 : 1;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* alloca_with_align checks constant power-of-two bit alignments in [8, 32768] and aligns at runtime. */
	check_expression_type("x86_64", "", "__builtin_alloca_with_align(16, 64)", "pointer to void");
	CHECK_U64(errors_of("x86_64", "void f(int a) { __builtin_alloca_with_align(16, a); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_alloca_with_align(16, 24); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_alloca_with_align(16, 4); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_alloca_with_align(16, 65536); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_alloca_with_align(1.0, 64); }\n", 0), 1);
	status = fe_test_run("x86_64",
	                     "int main(void) {\n"
	                     "  unsigned char *p1 = __builtin_alloca_with_align(8, 8);\n"
	                     "  unsigned char *p2 = __builtin_alloca_with_align(16, 128);\n"
	                     "  unsigned char *p3 = __builtin_alloca_with_align(32, 512);\n"
	                     "  unsigned char *p4 = __builtin_alloca_with_align(16, 32768);\n"
	                     "  p3[0] = 7; p3[31] = 9;\n"
	                     "  if (((unsigned long)p2 & 15ul) != 0) return 1;\n"
	                     "  if (((unsigned long)p3 & 63ul) != 0) return 2;\n"
	                     "  if (((unsigned long)p4 & 4095ul) != 0) return 3;\n"
	                     "  return (p1 != 0 && p3[0] == 7 && p3[31] == 9) ? 0 : 4;\n"
	                     "}\n",
	                     &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* New library builtins: types, constant folding of abs, fprintf rule, noreturn and vsnprintf. */
	check_expression_type("x86_64", "", "__builtin_malloc(8)", "pointer to void");
	check_expression_type("x86_64", "", "__builtin_calloc(2, 4)", "pointer to void");
	check_expression_type("x86_64", "void *p;", "__builtin_realloc(p, 8)", "pointer to void");
	check_expression_type("x86_64", "void *p;", "__builtin_free(p)", "void");
	check_expression_type("x86_64", "", "__builtin_abort()", "void");
	check_expression_type("x86_64", "", "__builtin_exit(0)", "void");
	check_expression_type("x86_64", "", "__builtin__exit(0)", "void");
	check_expression_type("x86_64", "", "__builtin_abs(-1)", "int");
	check_expression_type("x86_64", "", "__builtin_labs(-1L)", "long");
	check_expression_type("x86_64", "", "__builtin_llabs(-1LL)", "long long");
	check_expression_type("x86_64", "", "__builtin_printf(\"%d\", 1)", "int");
	check_expression_type("x86_64", "char b[8];", "__builtin_sprintf(b, \"%d\", 1)", "int");
	check_expression_type("x86_64", "char b[8];", "__builtin_snprintf(b, 8, \"%d\", 1)", "int");
	check_expression_type("x86_64", "char b[8]; __builtin_va_list ap;", "__builtin_vsnprintf(b, 8, \"%d\", ap)", "int");
	check_expression_type("x86_64", "", "__builtin_puts(\"a\")", "int");
	check_expression_type("x86_64", "", "__builtin_putchar('a')", "int");
	check_expression_type("x86_64", "", "__builtin_strdup(\"a\")", "pointer to char");
	check_expression_type("x86_64", "", "__builtin_strndup(\"a\", 1)", "pointer to char");
	check_expression_type("x86_64", "typedef struct _F FILE; int fprintf(FILE *, const char *, ...); FILE *fp;", "__builtin_fprintf(fp, \"%d\", 1)", "int");

	CHECK_U64(errors_of("x86_64", "void f(void *p) { __builtin_fprintf(p, \"x\"); }\n", 0), 1);
	CHECK_U64(warnings_of("x86_64", "typedef struct _F FILE; int fprintf(FILE *, const char *, ...); void f(int *p) { __builtin_fprintf(p, \"x\"); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int malloc; void f(void) { __builtin_malloc(8); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_printf(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "void f(void) { __builtin_printf(\"%d\", (void)0); }\n", 0), 1);
	CHECK_U64(errors_of_c17("x86_64",
	                        "_Static_assert(__builtin_abs(-42) == 42, \"abs\");\n"
	                        "_Static_assert(__builtin_labs(-123456789L) == 123456789L, \"labs\");\n"
	                        "_Static_assert(__builtin_llabs(-9223372036854775807LL) == 9223372036854775807LL, \"llabs\");\n"),
	          0);
	CHECK_U64(errors_of_c17("x86_64", "_Static_assert(__builtin_abs(-2147483647 - 1) != 0, \"min\");\n"), 1);

	/* abort, exit and _exit emit unreachable after the call; vsnprintf compiles on x86_64, arm64, riscv64 and i386. */
	status = open_unit(&unit, "x86_64", "void a(void) { __builtin_abort(); }\nvoid e(void) { __builtin_exit(1); }\nvoid x(void) { __builtin__exit(2); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "a", IR_CALL), 1);
	CHECK_U64(count_operation(&unit, "a", IR_UNREACHABLE), 1);
	CHECK_U64(count_operation(&unit, "e", IR_UNREACHABLE), 1);
	CHECK_U64(count_operation(&unit, "x", IR_UNREACHABLE), 1);
	fe_test_close(&unit);

	status = open_unit(&unit, "arm64", "int f(char *b, unsigned long n, const char *s, __builtin_va_list ap) { return __builtin_vsnprintf(b, n, s, ap); }\n", 0);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_compile(&unit), 0);
	fe_test_close(&unit);
	status = open_unit(&unit, "riscv64", "int f(char *b, unsigned long n, const char *s, __builtin_va_list ap) { return __builtin_vsnprintf(b, n, s, ap); }\n", 0);
	CHECK_I64(status, 0);
	CHECK_I64(fe_test_compile(&unit), 0);
	fe_test_close(&unit);
	status = open_unit(&unit, "x86_64", "int fa(int v) { return __builtin_abs(v); }\nlong fl(long v) { return __builtin_labs(v); }\nlong long fll(long long v) { return __builtin_llabs(v); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "fa", IR_CALL), 1);
	CHECK(ir_symbol_find(&unit.module, "abs") != IR_NONE);
	CHECK(ir_symbol_find(&unit.module, "labs") != IR_NONE);
	CHECK(ir_symbol_find(&unit.module, "llabs") != IR_NONE);
	fe_test_close(&unit);
}

/*
 * Checks the builtins of <math.h>, fabs, copysign and the classification macros, and __builtin_types_compatible_p and __builtin_choose_expr: their types, their
 * mistakes, their values in the interpreter on targets with each long double format and each byte order, and the IR they make (a call of the function for a
 * function of <math.h>, and none for a classification).
 */
static void
test_builtin_math(void)
{
	static const char double_declarations[] = "volatile double d; volatile double e;\n";
	static const char *const double_bodies[9] = {
		"int main(void) {\n"
		"\td = __builtin_nan(\"\"); if (!__builtin_isnan(d)) return 1;\n"
		"\td = 1.0; if (__builtin_isnan(d)) return 2;\n"
		"\td = -__builtin_inf(); if (__builtin_isinf(d) != 1) return 3;\n"
		"\td = 1.7976931348623157e308; if (__builtin_isinf(d)) return 4;\n"
		"\tif (!__builtin_isfinite(d)) return 5;\n"
		"\td = __builtin_nan(\"\"); if (__builtin_isfinite(d)) return 6;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = 2.2250738585072014e-308; if (!__builtin_isnormal(d)) return 7;\n"
		"\td = 1.1125369292536007e-308; if (__builtin_isnormal(d)) return 8;\n"
		"\td = 0.0; if (__builtin_isnormal(d)) return 9;\n"
		"\td = -2.2250738585072014e-308; if (!__builtin_isnormal(d)) return 10;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = -0.0; if (!__builtin_signbit(d)) return 11;\n"
		"\td = 0.0; if (__builtin_signbit(d)) return 12;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = -__builtin_inf(); if (__builtin_isinf_sign(d) != -1) return 14;\n"
		"\td = __builtin_inf(); if (__builtin_isinf_sign(d) != 1) return 15;\n"
		"\td = 1.0; if (__builtin_isinf_sign(d) != 0) return 16;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = __builtin_nan(\"\"); if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 0) return 17;\n"
		"\td = __builtin_inf(); if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 1) return 18;\n"
		"\td = 1.7976931348623157e308; if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 2) return 19;\n"
		"\td = 1.1125369292536007e-308; if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 3) return 20;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = 0.0; if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 4) return 21;\n"
		"\td = -0.0; if (__builtin_fpclassify(0, 1, 2, 3, 4, d) != 4) return 22;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = __builtin_nan(\"\"); e = 1.0; if (__builtin_isgreater(d, e) || __builtin_isless(e, d) || __builtin_isgreaterequal(d, e) || __builtin_islessequal(e, d)) return 23;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = 1.0; e = 2.0; if (!__builtin_isless(d, e) || __builtin_isgreater(d, e) || !__builtin_islessequal(d, d) || !__builtin_isgreaterequal(d, d)) return 24;\n"
		"\td = 1.0; e = 1.0; if (__builtin_islessgreater(d, e)) return 25;\n"
		"\te = 2.0; if (!__builtin_islessgreater(d, e)) return 26;\n"
		"\td = __builtin_nan(\"\"); if (!__builtin_isunordered(d, e) || __builtin_isunordered(e, e) || __builtin_islessgreater(d, e)) return 27;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\td = -0.0; d = __builtin_fabs(d); if (__builtin_signbit(d) || d != 0.0) return 28;\n"
		"\td = -3.5; d = __builtin_fabs(d); if (d != 3.5) return 29;\n"
		"\td = 3.0; e = -0.0; d = __builtin_copysign(d, e); if (d != -3.0) return 30;\n"
		"\td = -3.0; e = 1.0; d = __builtin_copysign(d, e); if (d != 3.0) return 31;\n"
		"\treturn 0;\n"
		"}\n"
	};
	static const char float_declarations[] = "volatile float f; volatile float g;\n";
	static const char *const float_bodies[2] = {
		"int main(void) {\n"
		"\tf = 1e-40f; if (__builtin_isnormal(f)) return 1;\n"
		"\tf = 1.17549435e-38f; if (!__builtin_isnormal(f)) return 2;\n"
		"\tf = -0.0f; if (!__builtin_signbit(f) || !__builtin_signbitf(f)) return 3;\n"
		"\tf = __builtin_nanf(\"\"); if (!__builtin_isnan(f)) return 4;\n"
		"\tf = __builtin_inff(); if (!__builtin_isinf(f) || __builtin_isfinite(f)) return 5;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\tf = 1e-40f; if (__builtin_fpclassify(0, 1, 2, 3, 4, f) != 3) return 6;\n"
		"\tf = 1.0f; if (__builtin_fpclassify(0, 1, 2, 3, 4, f) != 2) return 7;\n"
		"\tf = -2.0f; f = __builtin_fabsf(f); if (f != 2.0f) return 8;\n"
		"\tf = -2.0f; g = 1.0f; f = __builtin_copysignf(f, g); if (f != 2.0f) return 9;\n"
		"\tf = 2.0f; g = -1.0f; f = __builtin_copysignf(f, g); if (f != -2.0f) return 10;\n"
		"\treturn 0;\n"
		"}\n"
	};
	static const char long_double_declarations[] = "volatile long double l; volatile long double m;\n";
	static const char *const long_double_bodies[2] = {
		"int main(void) {\n"
		"\tl = -0.0L; if (!__builtin_signbitl(l) || !__builtin_signbit(l)) return 1;\n"
		"\tl = 1.0L; if (__builtin_signbitl(l)) return 2;\n"
		"\tl = __builtin_nanl(\"\"); if (!__builtin_isnan(l)) return 3;\n"
		"\tl = -__builtin_infl(); if (__builtin_isinf_sign(l) != -1) return 4;\n"
		"\tl = 1.0L; if (!__builtin_isnormal(l) || !__builtin_isfinite(l)) return 5;\n"
		"\treturn 0;\n"
		"}\n",
		"int main(void) {\n"
		"\tl = 0.0L; if (__builtin_fpclassify(0, 1, 2, 3, 4, l) != 4) return 6;\n"
		"\tl = 1.0L; if (__builtin_fpclassify(0, 1, 2, 3, 4, l) != 2) return 7;\n"
		"\tl = -2.0L; l = __builtin_fabsl(l); if (l != 2.0L) return 8;\n"
		"\tl = 1.0L; m = -1.0L; l = __builtin_copysignl(l, m); if (l != -1.0L) return 9;\n"
		"\treturn 0;\n"
		"}\n"
	};
	static const char big_endian_source[] =
		"volatile double d; volatile double e;\n"
		"int main(void) {\n"
		"\td = -0.0; if (!__builtin_signbit(d)) return 1;\n"
		"\td = 0.0; if (__builtin_signbit(d)) return 2;\n"
		"\td = -3.5; d = __builtin_fabs(d); if (d != 3.5) return 3;\n"
		"\td = 3.0; e = -0.0; d = __builtin_copysign(d, e); if (d != -3.0) return 4;\n"
		"\treturn 0;\n"
		"}\n";
	static const char *const targets[] = { "x86_64", "i386", "arm64" };
	struct fe_test_unit unit;
	enum fe_builtin builtin;
	const char *base;
	const char *cut;
	size_t index;
	size_t part;
	size_t other;
	size_t length;
	char name[64];
	char source[2048];
	int exit_status;
	int status;

	/* The types: a classification gives an int, fabs and copysign the type of their form, and a function of <math.h> the type of its prototype. */
	check_expression_type("x86_64", "", "__builtin_isnan(1.0f)", "int");
	check_expression_type("x86_64", "", "__builtin_fabsf(1)", "float");
	check_expression_type("x86_64", "", "__builtin_fabs(1)", "double");
	check_expression_type("x86_64", "", "__builtin_fabsl(1)", "long double");
	check_expression_type("x86_64", "", "__builtin_copysign(1, -0.0)", "double");
	check_expression_type("x86_64", "", "__builtin_sqrt(2)", "double");
	check_expression_type("x86_64", "", "__builtin_sqrtf(2)", "float");
	check_expression_type("x86_64", "", "__builtin_sqrtl(2)", "long double");
	check_expression_type("x86_64", "", "__builtin_lround(1.5)", "long");
	check_expression_type("x86_64", "", "__builtin_llrintl(1)", "long long");
	check_expression_type("x86_64", "", "__builtin_ilogb(1.0)", "int");
	check_expression_type("x86_64", "", "__builtin_frexpf(1, (int *)0)", "float");
	check_expression_type("x86_64", "", "__builtin_fmax(1, 2)", "double");
	check_expression_type("x86_64", "", "__builtin_fma(1, 2, 3)", "double");
	check_expression_type("x86_64", "", "__builtin_types_compatible_p(int, const int)", "int");

	/* A wrong number or kind of arguments is one mistake. */
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_isnan(1); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_isnan(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "double f(void) { return __builtin_sqrt(); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "double f(void) { return __builtin_sqrt(1.0, 2.0); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "double f(void) { return __builtin_frexp(1.0, 1.0); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_isgreater(1, 2); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "double f(void) { return __builtin_sqrtx(1.0); }\n", 0), 1);
	CHECK_U64(errors_of("x86_64", "int a = __builtin_types_compatible_p(int);\n", 0), 1);

	/* The type compatibility is a constant that ignores the qualifiers at the outermost level and nothing else. */
	CHECK_U64(errors_of("x86_64",
		"typedef int a_t;\n"
		"_Static_assert(__builtin_types_compatible_p(int, const int), \"a\");\n"
		"_Static_assert(!__builtin_types_compatible_p(int *, const int *), \"b\");\n"
		"_Static_assert(__builtin_types_compatible_p(int[], int[5]), \"c\");\n", 0), 0);
	CHECK_U64(errors_of("x86_64",
		"typedef int a_t;\n"
		"_Static_assert(!__builtin_types_compatible_p(long, long long), \"d\");\n"
		"_Static_assert(!__builtin_types_compatible_p(char, signed char), \"e\");\n"
		"_Static_assert(__builtin_types_compatible_p(a_t, int), \"f\");\n", 0), 0);
	CHECK_U64(errors_of("x86_64",
		"_Static_assert(__builtin_choose_expr(1, 2, 3) == 2, \"g\");\n"
		"_Static_assert(__builtin_choose_expr(0, 2, 3) == 3, \"h\");\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "int a[__builtin_types_compatible_p(int, int) ? 1 : -1];\n", 0), 0);

	/* An object of the name of a function of <math.h> is reported, not a crash. */
	CHECK_U64(errors_of("x86_64", "double sin;\ndouble f(double x) { return __builtin_sin(x); }\n", 0), 1);
	status = open_unit(&unit, "x86_64", "double f(double x) { return __builtin_sin(x); }\ndouble sin;\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK(status != 0);
	fe_test_close(&unit);

	/* The selection types only the argument it chooses, and keeps an lvalue. */
	CHECK_U64(errors_of("x86_64", "int f(void) { return __builtin_choose_expr(1, 7, nonexistent); }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "int f(int v) { int a = 0; __builtin_choose_expr(1, a, v) = 4; return a; }\n", 0), 0);
	CHECK_U64(errors_of("x86_64", "int f(int v) { return __builtin_choose_expr(v, 1, 2); }\n", 0), 1);
	check_expression_type("x86_64", "", "__builtin_choose_expr(0, 1, 2.0)", "double");

	/* The classifications and comparisons give the right values, on a target with a 64-bit long and on others, with each format of long double. */
	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		for (part = 0; part < 9; part++) {
			snprintf(source, sizeof(source), "%s%s", double_declarations, double_bodies[part]);
			status = fe_test_run(targets[index], source, &exit_status, NULL);
			CHECK_I64(status, 0);
			CHECK_I64(exit_status, 0);
		}

		for (part = 0; part < 2; part++) {
			snprintf(source, sizeof(source), "%s%s", float_declarations, float_bodies[part]);
			status = fe_test_run(targets[index], source, &exit_status, NULL);
			CHECK_I64(status, 0);
			CHECK_I64(exit_status, 0);
			snprintf(source, sizeof(source), "%s%s", long_double_declarations, long_double_bodies[part]);
			status = fe_test_run(targets[index], source, &exit_status, NULL);
			CHECK_I64(status, 0);
			CHECK_I64(exit_status, 0);
		}
	}

	/* The sign is read from the first byte on a big endian target. */
	status = fe_test_run("m68k", big_endian_source, &exit_status, NULL);
	CHECK_I64(status, 0);
	CHECK_I64(exit_status, 0);

	/* A function of <math.h> is a call of the function and a classification is not. */
	status = open_unit(&unit, "x86_64", "double f(double x) { return __builtin_sqrt(x); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 1);
	CHECK(ir_symbol_find(&unit.module, "sqrt") != IR_NONE);
	fe_test_close(&unit);

	status = open_unit(&unit, "x86_64", "float f(float x) { return __builtin_sqrtf(x); }\nlong double g(long double x) { return __builtin_sqrtl(x); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK(ir_symbol_find(&unit.module, "sqrtf") != IR_NONE);
	CHECK(ir_symbol_find(&unit.module, "sqrtl") != IR_NONE);
	fe_test_close(&unit);

	status = open_unit(&unit, "x86_64",
		"int g(double x) { return __builtin_isnan(x) + __builtin_signbit(x) + __builtin_fpclassify(0, 1, 2, 3, 4, x); }\n"
		"double h(double x, double y) { return __builtin_fabs(x) + __builtin_copysign(x, y); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "g", IR_CALL), 0);
	CHECK_U64(count_operation(&unit, "h", IR_CALL), 0);
	fe_test_close(&unit);

	/* A declaration of the function in the unit makes the same symbol. */
	status = open_unit(&unit, "x86_64", "double sqrt(double);\ndouble f(double x) { return sqrt(x) + __builtin_sqrt(x); }\n", 0);
	CHECK_I64(status, 0);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(count_operation(&unit, "f", IR_CALL), 2);
	fe_test_close(&unit);

	/* Every name of the libm table is found with each of its forms, and nothing but those. */
	for (index = 0; ; index++) {
		base = fe_builtin_libm_name(index);
		if (base == NULL)
			break;

		snprintf(name, sizeof(name), "__builtin_%s", base);
		builtin = fe_builtin_lookup(NULL, name);
		CHECK_I64(builtin, FE_BUILTIN_LIBM);
		snprintf(name, sizeof(name), "__builtin_%sf", base);
		builtin = fe_builtin_lookup(NULL, name);
		CHECK_I64(builtin, FE_BUILTIN_LIBM);
		snprintf(name, sizeof(name), "__builtin_%sl", base);
		builtin = fe_builtin_lookup(NULL, name);
		CHECK_I64(builtin, FE_BUILTIN_LIBM);

		/* A base with the letter of a form after it is no other base, and so is found in only one way. */
		length = strlen(base);
		for (other = 0; ; other++) {
			cut = fe_builtin_libm_name(other);
			if (cut == NULL)
				break;

			CHECK(!(strlen(cut) == length + 1 && strncmp(cut, base, length) == 0 && (cut[length] == 'f' || cut[length] == 'l')));
		}
	}

	builtin = fe_builtin_lookup(NULL, "__builtin_sqrtx");
	CHECK_I64(builtin, FE_BUILTIN_NONE);
	builtin = fe_builtin_lookup(NULL, "__builtin_f");
	CHECK_I64(builtin, FE_BUILTIN_NONE);
	builtin = fe_builtin_lookup(NULL, "__builtin_l");
	CHECK_I64(builtin, FE_BUILTIN_NONE);
	builtin = fe_builtin_lookup(NULL, "__builtin_fabs");
	CHECK_I64(builtin, FE_BUILTIN_FABS);
	builtin = fe_builtin_lookup(NULL, "__builtin_fabsl");
	CHECK_I64(builtin, FE_BUILTIN_FABSL);

	/* The cpp knows each of them. */
	for (index = 0; ; index++) {
		base = fe_builtin_libm_name(index);
		if (base == NULL)
			break;

		snprintf(name, sizeof(name), "__builtin_%s", base);
		CHECK_I64(pp_builtin_value(name), 1);
		snprintf(name, sizeof(name), "__builtin_%sf", base);
		CHECK_I64(pp_builtin_value(name), 1);
		snprintf(name, sizeof(name), "__builtin_%sl", base);
		CHECK_I64(pp_builtin_value(name), 1);
	}

	CHECK_I64(pp_builtin_value("__builtin_sqrtx"), 0);
	CHECK_I64(pp_builtin_value("__builtin_f"), 0);
	CHECK_I64(pp_builtin_value("__builtin_types_compatible_p"), 1);
	CHECK_I64(pp_builtin_value("__builtin_choose_expr"), 1);
}

/* Tests #pragma pack layout, stack, macro expansion, attributes, bit-fields and warnings. */
static void
test_pragma_pack(void)
{
	static const char *const targets[] = { "x86_64", "arm64", "riscv64" };
	struct fe_test_unit unit;
	const struct fe_record *record;
	const char *t;
	unsigned index;
	int status;

	for (index = 0; index < ZC_COUNTOF(targets); index++) {
		t = targets[index];

		/* Basic pack(N), pack(0), pack() and _Pragma("pack(...)"). */
		check_record(t, "#pragma pack(1)\nstruct A { char c; int x; };\n", "A", 5, 1);
		check_record(t, "#pragma pack(2)\nstruct A { char c; int x; };\n", "A", 6, 2);
		check_record(t, "#pragma pack(4)\nstruct A { char c; long long x; };\n", "A", 12, 4);
		check_record(t, "#pragma pack(1)\n#pragma pack(0)\nstruct A { char c; int x; };\n", "A", 8, 4);
		check_record(t, "#pragma pack(1)\n#pragma pack()\nstruct A { char c; int x; };\n", "A", 8, 4);
		CHECK_U64(errors_of_c17(t, "_Pragma(\"pack(1)\") struct A { char c; int x; }; _Static_assert(sizeof(struct A) == 5, \"\");\n"), 0);

		/* Macro expansion in pack(N) and push. */
		check_record(t, "#define P 1\n#pragma pack(P)\nstruct A { char c; int x; };\n", "A", 5, 1);
		check_record(t, "#define P 2\n#pragma pack(push, tag1, P)\nstruct A { char c; int x; };\n#pragma pack(pop, tag1)\n", "A", 6, 2);

		/* Stack push/pop with and without identifiers. */
		check_record(t,
			"#pragma pack(1)\n"
			"#pragma pack(push, a, 2)\n"
			"#pragma pack(push, 4)\n"
			"#pragma pack(pop, a)\n"
			"struct A { char c; int x; };\n",
			"A", 5, 1);

		/* Pragma inside a struct body: the value at the closing brace applies. */
		check_record(t,
			"struct A { char c;\n#pragma pack(1)\nint x; };\n",
			"A", 5, 1);
		check_record(t,
			"struct Outer { char a;\n#pragma pack(1)\nstruct Inner { char b; int y; } in;\n#pragma pack()\nint z; };\n",
			"Outer", 12, 4);

		/* Member aligned/_Alignas capped, tag aligned not capped, packed wins. */
		check_record(t, "#pragma pack(1)\nstruct A { char c; int x __attribute__((aligned(8))); };\n", "A", 5, 1);
		check_record(t, "#pragma pack(2)\nstruct A { char c; int x __attribute__((aligned(8))); };\n", "A", 6, 2);
		check_record(t, "#pragma pack(1)\nstruct __attribute__((aligned(8))) A { char c; int x; };\n", "A", 8, 8);
		check_record(t, "#pragma pack(2)\nstruct A { char c; int x __attribute__((packed)); };\n", "A", 5, 1);

		/* Bit-fields under #pragma pack (including zero-width, which is not capped). */
		check_record(t, "#pragma pack(1)\nstruct A { char c; unsigned x : 12; };\n", "A", 3, 1);
		check_record(t, "#pragma pack(2)\nstruct A { char c; unsigned x : 28; char d; };\n", "A", 6, 2);
		check_record(t, "#pragma pack(1)\nunion U { char c; unsigned x : 12; };\n", "U", 2, 1);
	}

	/* Zero-width bit-field alignment differs on arm64 vs x86_64/riscv64, even under pack(1). */
	check_record("x86_64", "#pragma pack(1)\nstruct A { char c; unsigned : 0; char d; };\n", "A", 5, 1);
	check_record("riscv64", "#pragma pack(1)\nstruct A { char c; unsigned : 0; char d; };\n", "A", 5, 1);
	check_record("arm64", "#pragma pack(1)\nstruct A { char c; unsigned : 0; char d; };\n", "A", 8, 4);

	/* Invalid alignments, unknown pop id and malformed lines warn and are ignored; trailing tokens warn and apply. */
	CHECK_U64(warnings_of("x86_64", "#pragma pack(32)\nstruct A { char c; int x; };\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma pack(pop)\nstruct A { int x; };\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma pack(show)\nstruct A { int x; };\n", FE_TEST_NO_CODEGEN), 1);
	CHECK_U64(warnings_of("x86_64", "#pragma pack\nstruct A { int x; };\n", FE_TEST_NO_CODEGEN), 1);

	status = open_unit(&unit, "x86_64", "#pragma pack(3)\nstruct A { char c; int x; };\n", FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.warning_count, 1);
		record = tag_record_of(&unit, "A");
		CHECK(record != NULL && record->size == 8 && record->align == 4);
		fe_test_close(&unit);
	}

	status = open_unit(&unit, "x86_64", "#pragma pack(push, 1)\n#pragma pack(pop, nope)\nstruct A { char c; int x; };\n", FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.warning_count, 1);
		record = tag_record_of(&unit, "A");
		CHECK(record != NULL && record->size == 5 && record->align == 1);
		fe_test_close(&unit);
	}

	status = open_unit(&unit, "x86_64", "#pragma pack(1) extra\nstruct A { char c; int x; };\n", FE_TEST_NO_CODEGEN);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(unit.diag.warning_count, 1);
		record = tag_record_of(&unit, "A");
		CHECK(record != NULL && record->size == 5 && record->align == 1);
		fe_test_close(&unit);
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
	test_builtin_attributes();
	test_persistent_retain();
	test_inline_attributes();
	test_builtin_functions();
	test_builtin_offsetof();
	test_builtin_gnu_extensions();
	test_builtin_object_file();
	test_builtin_trap();
	test_builtin_debugtrap_pause_flt();
	test_builtin_bits_and_library();
	test_builtin_math();
	test_builtin_hints();
	test_builtin_extensions_pedantic();
	test_builtin_system_header();
	test_has_builtin_list();
	test_has_attribute_list();
	test_alias_attribute();
	test_default_visibility();
	test_visibility_conflict();
	test_visibility_pragma();
	test_pragma_pack();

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

/*
 * Reads a source under the flags and checks whether its function t calls the
 * builtin alloca, that there is no error, and the number of warnings.
 */
static void
check_undeclared_alloca(
	const char *source,
	unsigned flags,
	int is_builtin,
	unsigned long warnings)
{
	struct fe_test_unit unit;
	const struct fe_symbol *function;
	int status;

	/* Reads the source up to the typing. */
	status = open_unit(&unit, "x86_64", source, flags | FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, warnings);

	/* The function remembers the builtin, which grows its stack. */
	function = symbol_of(&unit, "t");
	CHECK(function != NULL);
	if (function != NULL && function->function != NULL)
		CHECK_I64(function->function->calls_alloca, is_builtin);

	fe_test_close(&unit);
}

/*
 * Reads a source as C17 and returns the number of errors.  The test library opens every unit as C90, so the
 * standard of the preprocessor and of the front end is changed and the keyword table built again before the first
 * token.
 */
static unsigned long
errors_of_c17(
	const char *target,
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Opens the source as C90, then switches it to C17. */
	status = open_unit(&unit, target, source, 0);
	if (status != 0)
		return 1;

	unit.options.standard = FE_STD_C17;
	unit.pp_options.standard = PP_STD_C17;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);

	/* Reads it and takes the count. */
	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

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

/* Returns how many symbols of the module are placed in .persistent. */
static unsigned long
count_persistent(
	const struct fe_test_unit *unit)
{
	const struct ir_symbol *symbol;
	unsigned long found;
	uint32_t count;
	uint32_t index;
	int different;

	/* Looks at every symbol, whatever name a block's static object was given. */
	found = 0;
	count = ir_symbol_count(&unit->module);
	for (index = 0; index < count; index++) {
		symbol = ir_symbol_at(&unit->module, index);
		if (symbol->section == NULL)
			continue;

		different = strcmp(symbol->section, ".persistent");
		if (different == 0)
			found++;
	}

	/* Succeeded: the count. */
	return found;
}

/* Compiles source without a diagnostic and checks the section of the object name, NULL meaning none was named. */
static void
check_persistent(
	const char *source,
	const char *name,
	const char *section)
{
	struct fe_test_unit unit;
	const struct ir_symbol *object;
	int status;

	status = open_unit(&unit, "x86_64", source, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(unit.diag.warning_count, 0);
	object = find_object(&unit, name);
	CHECK(object != NULL);
	if (object != NULL) {
		if (section == NULL) {
			CHECK(object->section == NULL);
		} else {
			CHECK(object->section != NULL);
			if (object->section != NULL)
				CHECK_STR(object->section, section);
		}
	}

	fe_test_close(&unit);
}

/* Compiles source and checks the counts, the text of the diagnostic, and that nothing is placed in .persistent. */
static void
check_persistent_refused(
	const char *source,
	unsigned long errors,
	unsigned long warnings,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, "x86_64", source, 0);
	if (status != 0)
		return;

	fe_test_compile(&unit);
	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings)
		printf("  source: %s", source);

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	CHECK_I64(fe_test_diag_contains(&unit, text), 1);
	CHECK_U64(count_persistent(&unit), 0);
	fe_test_close(&unit);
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
