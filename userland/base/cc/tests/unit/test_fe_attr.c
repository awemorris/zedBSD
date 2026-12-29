/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 attributes ([C23] 6.7.13).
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
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * What one attribute gives on each target, by the way it is spelled.
 *
 * Each string has a letter for every target of row_targets, in its order.  In
 * __attribute__: E for an error, w for a warning that the target has no such
 * rule and u for a warning about an unknown name.  After a prefix of the
 * standard syntax: E for an error and - for nothing.
 */
struct unsupported_row {
	const char *name;
	const char *arguments;	/* what a program writes after the name */
	const char *gnu;	/* __attribute__((name)) */
	const char *clang;	/* [[clang::name]] */
	const char *arm;	/* [[arm::name]] */
	const char *riscv;	/* [[riscv::name]] */
};

/*
 * The targets of the letters of an unsupported_row.  Read-only.
 */
static const char *const row_targets[] = {
	"x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k"
};

/*
 * Every attribute that is, on some target, an error to use.
 *
 * The letters are worked out from the documents, not from the table of the
 * compiler: an attribute that changes the code, the layout or the linkage
 * wherever it is written is an error everywhere, and one that names a rule of
 * a processor is an error on the targets for which gcc or clang has the rule.
 * Read-only.
 *
 * Expectations: the GNU C documentation of the common, x86, AArch64, RISC-V,
 * PowerPC and m68k attributes; the Clang attribute reference (the attributes
 * with a clang spelling and the targets of the calling conventions); the Arm C
 * Language Extensions (the arm prefix); the RISC-V C API (the riscv prefix).
 */
static const struct unsupported_row unsupported_rows[] = {
	/* The code of the function. */
	{ "ifunc", "(\"choose\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "naked", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "interrupt", "", "EwEEwwE", "-------", "-------", "-------" },
	{ "interrupt_handler", "", "wwwwwwE", "-------", "-------", "-------" },
	{ "interrupt_thread", "", "wwwwwwE", "-------", "-------", "-------" },
	{ "patchable_function_entry", "(2, 1)", "EEEEEEE", "-------", "-------", "-------" },
	{ "patchable_function_entry", "(0)", "ooooooo", "-------", "-------", "-------" },
	{ "ms_hook_prologue", "", "EwwEwww", "-------", "-------", "-------" },
	{ "force_align_arg_pointer", "", "EwwEwww", "-------", "-------", "-------" },
	{ "target_version", "(\"x\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "target_version", "(\"default\")", "ooooooo", "-------", "-------", "-------" },
	{ "cpu_dispatch", "(generic)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "cpu_specific", "(generic)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "strub", "(\"internal\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "strub", "(\"disabled\")", "ooooooo", "-------", "-------", "-------" },
	{ "strub", "(\"callable\")", "ooooooo", "-------", "-------", "-------" },
	{ "cleanup", "(done)", "EEEEEEE", "-------", "-------", "-------" },
	{ "musttail", "", "EEEEEEE", "EEEEEEE", "-------", "-------" },

	/* The type and its layout. */
	{ "mode", "(DI)", "EEEEEEE", "-------", "-------", "-------" },
	{ "vector_size", "(16)", "EEEEEEE", "-------", "-------", "-------" },
	{ "ext_vector_type", "(4)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "neon_vector_type", "(4)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "neon_polyvector_type", "(4)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "arm_sve_vector_bits", "(512)", "EEEEEEE", "-------", "-------", "-------" },
	{ "riscv_rvv_vector_bits", "(256)", "EEEEEEE", "-------", "-------", "-------" },
	{ "altivec", "(vector__)", "wwwwEEw", "-------", "-------", "-------" },
	{ "matrix_type", "(2, 2)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "address_space", "(1)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "address_space", "(0)", "ooooooo", "-------", "-------", "-------" },
	{ "hardbool", "(1, 2)", "EEEEEEE", "-------", "-------", "-------" },
	{ "scalar_storage_order", "(\"big-endian\")", "EEEEooo", "-------", "-------", "-------" },
	{ "scalar_storage_order", "(\"little-endian\")", "ooooEEE", "-------", "-------", "-------" },
	{ "ms_struct", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "transparent_union", "", "EEEEEEE", "-------", "-------", "-------" },

	/* The symbol, its place and the order of the file. */
	{ "copy", "(other)", "EEEEEEE", "-------", "-------", "-------" },
	{ "weakref", "(\"other\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "weak_import", "", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "symver", "(\"f@V1\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "selectany", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "common", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "noinit", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "internal_linkage", "", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "overloadable", "", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "enable_if", "(1, \"x\")", "EEEEEEE", "-------", "-------", "-------" },
	{ "no_reorder", "", "EEEEEEE", "-------", "-------", "-------" },
	{ "pass_object_size", "(0)", "EEEEEEE", "EEEEEEE", "-------", "-------" },
	{ "pass_dynamic_object_size", "(0)", "EEEEEEE", "EEEEEEE", "-------", "-------" },

	/* The calling convention. */
	{ "stdcall", "", "wwwEwww", "-------", "-------", "-------" },
	{ "fastcall", "", "wwwEwww", "-------", "-------", "-------" },
	{ "thiscall", "", "wwwEwww", "-------", "-------", "-------" },
	{ "pascal", "", "wwwEwww", "---E---", "-------", "-------" },
	{ "sseregparm", "", "wwwEwww", "-------", "-------", "-------" },
	{ "callee_pop_aggregate_return", "(1)", "wwwEwww", "-------", "-------", "-------" },
	{ "vectorcall", "", "EwwEwww", "E--E---", "-------", "-------" },
	{ "regcall", "", "EwwEwww", "-------", "-------", "-------" },
	{ "intel_ocl_bicc", "", "EwwEwww", "-------", "-------", "-------" },
	{ "no_caller_saved_registers", "", "EwwEwww", "-------", "-------", "-------" },
	{ "no_callee_saved_registers", "", "EwwEwww", "-------", "-------", "-------" },
	{ "preserve_most", "", "EEwEwww", "EE-E---", "-------", "-------" },
	{ "preserve_all", "", "EEwwwww", "EE-----", "-------", "-------" },
	{ "preserve_none", "", "EEwwwww", "EE-----", "-------", "-------" },
	{ "swiftcall", "", "EEwEwEw", "EE-E-E-", "-------", "-------" },
	{ "swiftasynccall", "", "EEwEwEw", "EE-E-E-", "-------", "-------" },
	{ "aarch64_vector_pcs", "", "wEwwwww", "-E-----", "-------", "-------" },
	{ "aarch64_sve_pcs", "", "wEwwwww", "-E-----", "-------", "-------" },
	{ "riscv_vector_cc", "", "wwEwwww", "--E----", "-------", "-------" },
	{ "riscv_vls_cc", "(128)", "wwEwwww", "--E----", "-------", "-------" },
	{ "vector_cc", "", "uuuuuuu", "-------", "-------", "--E----" },
	{ "vls_cc", "(128)", "uuuuuuu", "-------", "-------", "--E----" },
	{ "m68k_rtd", "", "wwwwwwE", "------E", "-------", "-------" },

	/* The matrix extension of arm64. */
	{ "streaming", "", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "streaming_compatible", "", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "locally_streaming", "", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "new", "(\"za\")", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "in", "(\"za\")", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "out", "(\"za\")", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "inout", "(\"za\")", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "preserves", "(\"za\")", "uuuuuuu", "-------", "-E-----", "-------" },
	{ "agnostic", "(\"sme_za_state\")", "uuuuuuu", "-------", "-E-----", "-------" }
};

static void use_standard(struct fe_test_unit *unit, enum fe_standard standard);
static int open_unit(struct fe_test_unit *unit, const char *source, enum fe_standard standard, unsigned flags);
static void print_diagnostics(struct fe_test_unit *unit, const char *source);
static void check_case(const char *source, enum fe_standard standard, unsigned flags, unsigned long errors, unsigned long warnings);
static void check_translated(const char *source, unsigned flags, unsigned long errors, unsigned long warnings);
static void check_text(const char *source, unsigned long errors, unsigned long warnings, const char *text);
static void check_ok(const char *source);
static void check_error(const char *source);
static void check_warning(const char *source);
static void check_some_error(const char *source, enum fe_standard standard);
static void check_target(const char *target, const char *source, int translated, unsigned long errors, unsigned long warnings, const char *text);
static void check_gnu_letters(const struct unsupported_row *row);
static void check_prefixed_letters(const struct unsupported_row *row, const char *prefix, const char *letters);

static void test_attr_syntax(void);
static void test_attr_underscored(void);
static void test_attr_unknown(void);
static void test_deprecated(void);
static void test_gnu_deprecated(void);
static void test_nodiscard(void);
static void test_maybe_unused(void);
static void test_fallthrough(void);
static void test_gnu_statement(void);
static void test_attribute_statement_order(void);
static void test_attribute_statement_value(void);
static void test_assume(void);
static void test_musttail(void);
static void test_unsupported(void);
static void test_unsupported_rows(void);
static void test_unsupported_rows_complete(void);
static void test_unsupported_prefixed(void);
static void test_convention_on_type(void);
static void test_convention_prefixed(void);
static void test_gnu_inline(void);
static void test_target_strings(void);
static void test_target_pragmas(void);
static void test_target_without_registers(void);
static void test_target_static(void);
static void test_extension_before_attributes(void);
static void test_noreturn_attr(void);
static void test_function_type_attrs(void);
static void test_attr_keyword_as_identifier(void);
static void test_attr_before_c23(void);
static void test_attr_names_match_cpp(void);
static void test_block_item_forms(void);
static void test_attribute_places(void);

/*
 * Makes the preprocessor and the front end of a unit follow standard.
 *
 * The test library opens every unit as C90, so the keyword table is built
 * again after the options change.
 */
static void
use_standard(
	struct fe_test_unit *unit,
	enum fe_standard standard)
{
	/* The preprocessor reads its options when it scans, so changing them before the first token is enough. */
	unit->options.standard = standard;
	if (standard == FE_STD_C23)
		unit->pp_options.standard = PP_STD_C23;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else if (standard == FE_STD_C11)
		unit->pp_options.standard = PP_STD_C11;
	else
		unit->pp_options.standard = PP_STD_C99;

	/* The keyword table depends on the standard. */
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);
}

/*
 * Opens source under standard for analysis without code generation: 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *source,
	enum fe_standard standard,
	unsigned flags)
{
	int status;

	/* Opens the unit; the caller parses it. */
	status = fe_test_open(unit, "x86_64", source, flags | FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	use_standard(unit, standard);

	/* Succeeded: the unit is open. */
	return 0;
}

/*
 * Prints the source and the diagnostics of a unit, to help read a failure.
 */
static void
print_diagnostics(
	struct fe_test_unit *unit,
	const char *source)
{
	char chunk[512];
	size_t count;

	printf("  source: %s", source);

	/* Reads back everything written to the diagnostics file and prints it. */
	fflush(unit->diag.stream);
	fseek(unit->diag.stream, 0, SEEK_SET);
	printf("  diagnostics:\n");

	/* Prints the file a chunk at a time until it ends. */
	for (;;) {
		count = fread(chunk, 1, sizeof(chunk) - 1, unit->diag.stream);
		if (count == 0)
			break;

		chunk[count] = 0;
		printf("%s", chunk);
	}
}

/*
 * Checks that source gives exactly the errors and the warnings expected under standard with the flags.
 */
static void
check_case(
	const char *source,
	enum fe_standard standard,
	unsigned flags,
	unsigned long errors,
	unsigned long warnings)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, standard, flags);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings)
		print_diagnostics(&unit, source);

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	fe_test_close(&unit);
}

/*
 * Checks the errors and the warnings a C23 source gives when the whole unit is translated, which is where the unused names are reported.
 */
static void
check_translated(
	const char *source,
	unsigned flags,
	unsigned long errors,
	unsigned long warnings)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = fe_test_open(&unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, FE_STD_C23);
	fe_test_compile(&unit);
	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings)
		print_diagnostics(&unit, source);

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	fe_test_close(&unit);
}

/*
 * Checks the counts of a C23 source and that the diagnostics contain text.
 */
static void
check_text(
	const char *source,
	unsigned long errors,
	unsigned long warnings,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, FE_STD_C23, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings)
		print_diagnostics(&unit, source);

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	CHECK_I64(fe_test_diag_contains(&unit, text), 1);
	fe_test_close(&unit);
}

/*
 * Checks that a C23 source gives no error and no warning.
 */
static void
check_ok(
	const char *source)
{
	check_case(source, FE_STD_C23, 0, 0, 0);
}

/*
 * Checks that a C23 source gives exactly one error and no warning.
 */
static void
check_error(
	const char *source)
{
	check_case(source, FE_STD_C23, 0, 1, 0);
}

/*
 * Checks that a C23 source gives exactly one warning and no error.
 */
static void
check_warning(
	const char *source)
{
	check_case(source, FE_STD_C23, 0, 0, 1);
}

/*
 * Checks that source gives at least one error under standard: the rule is broken, and how many messages one break causes is not part of it.
 */
static void
check_some_error(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	unsigned long found;
	int status;

	status = open_unit(&unit, source, standard, 0);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	if (found == 0)
		print_diagnostics(&unit, source);

	CHECK(found >= 1);
	fe_test_close(&unit);
}

/*
 * Checks the counts of a C23 source for a target and that the diagnostics contain text, which may be NULL.
 *
 * translated asks for the code of the unit too, which is where some rules of
 * a definition are checked.
 */
static void
check_target(
	const char *target,
	const char *source,
	int translated,
	unsigned long errors,
	unsigned long warnings,
	const char *text)
{
	struct fe_test_unit unit;
	unsigned long found;
	unsigned flags;
	int status;

	flags = FE_TEST_NO_CODEGEN;
	if (translated != 0)
		flags = 0;

	status = fe_test_open(&unit, target, source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	use_standard(&unit, FE_STD_C23);

	/* Reads the unit, and makes its code when that is asked for. */
	if (translated != 0)
		fe_test_compile(&unit);
	else
		fe_test_parse(&unit);

	found = fe_test_error_count(&unit);
	if (found != errors || unit.diag.warning_count != warnings) {
		printf("  target: %s\n", target);
		print_diagnostics(&unit, source);
	}

	CHECK_U64(found, errors);
	CHECK_U64(unit.diag.warning_count, warnings);
	if (text != NULL)
		CHECK_I64(fe_test_diag_contains(&unit, text), 1);

	fe_test_close(&unit);
}

/* Checks an attribute of the table in __attribute__ on every target: the count of errors and warnings, and the message. */
static void
check_gnu_letters(
	const struct unsupported_row *row)
{
	char source[128];
	char message[128];
	size_t target;

	/* One letter for each target says what the declaration gives. */
	CHECK_U64(strlen(row->gnu), ZC_COUNTOF(row_targets));
	sprintf(source, "int f(int a) __attribute__((%s%s));\n", row->name, row->arguments);
	for (target = 0; target < ZC_COUNTOF(row_targets); target++) {
		if (row->gnu[target] == 'E') {
			sprintf(message, "attribute '%s' is not supported", row->name);
			check_target(row_targets[target], source, 0, 1, 0, message);
		} else if (row->gnu[target] == 'w') {
			sprintf(message, "'%s' attribute is ignored on this target", row->name);
			check_target(row_targets[target], source, 0, 0, 1, message);
		} else if (row->gnu[target] == 'o') {
			check_target(row_targets[target], source, 0, 0, 0, NULL);
		} else {
			sprintf(message, "unknown attribute '%s' ignored", row->name);
			check_target(row_targets[target], source, 0, 0, 1, message);
		}
	}
}

/* Checks an attribute of the table under one prefix of the standard syntax on every target. */
static void
check_prefixed_letters(
	const struct unsupported_row *row,
	const char *prefix,
	const char *letters)
{
	char source[128];
	char message[128];
	size_t target;

	/* One letter for each target says whether the attribute is an error or nothing. */
	CHECK_U64(strlen(letters), ZC_COUNTOF(row_targets));
	sprintf(source, "[[%s::%s%s]] int f(int a);\n", prefix, row->name, row->arguments);
	sprintf(message, "attribute '%s::%s' is not supported", prefix, row->name);
	for (target = 0; target < ZC_COUNTOF(row_targets); target++) {
		if (letters[target] == 'E') {
			check_target(row_targets[target], source, 0, 1, 0, message);
		} else {
			check_target(row_targets[target], source, 0, 0, 0, NULL);
		}
	}
}

/*
 * Checks the syntax of attribute specifier sequences.
 *
 * Expectations: [C23] 6.7.13.2p1 (the grammar: an attribute may be empty,
 * a list is separated by commas, a token is an identifier or prefix::identifier
 * and the argument clause is a balanced token sequence), 6.7.13.3p1 and
 * 6.7.13.5p2 (the clause of deprecated is exactly one string literal),
 * 6.7.13.6p1 (no clause for fallthrough).
 */
static void
test_attr_syntax(void)
{
	/* Empty attributes and lists, several sequences in a row and in the other places are all well formed. */
	check_ok("[[]] int a;\n");
	check_ok("[[,,]] int b;\n");
	check_ok("[[deprecated, maybe_unused]] int c;\n");
	check_ok("[[deprecated]] [[maybe_unused]] int d;\n");
	check_ok("int e [[maybe_unused]];\n");
	check_ok("[[vendor::x(1, (2), [3], {4})]] int f;\n");
	check_ok("[[vendor::x]] [[vendor::y(1)]] int g;\n");

	/* The attribute after the identifier comes before an array suffix. */
	check_ok("int h [[vendor::x]][3];\n");

	/* A sequence that is not closed is one error. */
	check_error("[[deprecated int g;\n");

	/* The clause of deprecated is a string literal and only that. */
	check_ok("[[deprecated(\"reason\")]] int m;\n");
	check_error("[[deprecated(1)]] int n;\n");
	check_error("[[deprecated()]] int o;\n");
	check_error("[[deprecated(\"a\", \"b\")]] int p;\n");
	check_text("[[deprecated(\"a\", \"b\")]] int p;\n", 1, 0, "the argument of the 'deprecated' attribute has to be a string literal in parentheses");
	check_text("[[nodiscard(\"a\" 1)]] int f(void);\n", 1, 0, "the argument of the 'nodiscard' attribute has to be a string literal in parentheses");
	check_warning("[[deprecated(L\"wide\")]] int w;\nint h(void) { return w; }\n");
	check_text("[[deprecated(\"a\" \"b\")]] int q;\nint g(void) { return q; }\n", 0, 1, "'q' is deprecated: ab");

	/* The clause of an attribute without one is an error. */
	check_error("[[maybe_unused(1)]] int q;\n");
	check_error("[[noreturn(1)]] void r(void);\n");
	check_error("void s(int x) { switch (x) { case 1: [[fallthrough(1)]]; case 2: ; } }\n");

	/* An argument clause that the input ends in is one error. */
	check_text("[[vendor::x(1 int g;\n", 1, 0, "is not closed at the end of the input");

	/* An attribute declaration at file scope is a declaration too. */
	check_ok("[[vendor::x]];\n");
	check_ok("[[]];\n");
}

/*
 * Checks the __name__ spelling of attributes.
 *
 * Expectations: [C23] 6.7.13.1p3 (an attribute token spelled with two leading
 * and two trailing underscores is the same attribute), 6.7.13.7p1 (_Noreturn
 * is the noreturn attribute).
 */
static void
test_attr_underscored(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	int status;

	/* A use of a name marked __deprecated__ warns once. */
	check_warning("[[__deprecated__]] int a;\nint f(void) { return a; }\n");
	check_text("[[__deprecated__(\"m\")]] int a;\nint f(void) { return a; }\n", 0, 1, "m");

	/* __nodiscard__ marks a function, and the message is kept. */
	check_text("[[__nodiscard__(\"r\")]] int f(void);\nvoid g(void) { f(); }\n", 0, 1, "r");

	/* __fallthrough__ is a fallthrough declaration. */
	check_ok("void f(int x) { switch (x) { case 1: [[__fallthrough__]]; case 2: ; } }\n");

	/* __maybe_unused__ keeps a name from the unused warning. */
	check_translated("[[__maybe_unused__]] static int x;\n", FE_TEST_WALL, 0, 0);

	/* The GNU spelling of the same attribute keeps a name from the unused warning too. */
	check_translated("static int x __attribute__((unused));\n", FE_TEST_WALL, 0, 0);
	check_translated("[[maybe_unused]] static int y;\n", FE_TEST_WALL, 0, 0);

	/* __noreturn__, _Noreturn and ___Noreturn__ all mark the function. */
	status = open_unit(&unit, "[[__noreturn__]] void a(void);\n[[_Noreturn]] void b(void);\n[[___Noreturn__]] void c(void);\n", FE_STD_C23, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		symbol = fe_scope_lookup(&unit.ctx, "a");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		symbol = fe_scope_lookup(&unit.ctx, "b");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		symbol = fe_scope_lookup(&unit.ctx, "c");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		fe_test_close(&unit);
	}

	/* A spelling that only looks like one is an unknown attribute. */
	check_text("[[__nodiscardx__]] int a;\n", 0, 1, "unknown attribute '__nodiscardx__' ignored");
	check_text("[[_deprecated_]] int a;\n", 0, 1, "unknown attribute '_deprecated_' ignored");
}

/*
 * Checks unknown and prefixed attributes.
 *
 * Expectations: [C23] 6.7.13.2p2 (an attribute token without a prefix that is
 * not a standard attribute violates a constraint, which a warning reports),
 * 6.7.13.1p2 (an attribute with a prefix that the implementation does not
 * know is ignored).
 */
static void
test_attr_unknown(void)
{
	/* An unknown name without a prefix warns once, whatever the options. */
	check_text("[[frobnicate]] int a;\n", 0, 1, "unknown attribute 'frobnicate' ignored");
	check_text("[[frobnicate(1, 2)]] int a;\n", 0, 1, "unknown attribute 'frobnicate' ignored");
	check_text("int a [[Deprecated]];\n", 0, 1, "unknown attribute 'Deprecated' ignored");

	/* Two unknown names are two warnings. */
	check_case("[[x, y]] int a;\n", FE_STD_C23, 0, 0, 2);

	/* An attribute of another prefix is ignored without a word, and has no effect even when the name is a standard one. */
	check_ok("[[vendor::frob]] int a;\n");
	check_ok("[[vendor::frob(1)]] int a;\n");
	check_ok("[[vendor::deprecated]] int a;\nint f(void) { return a; }\n");

	/* gnu:: names mean what __attribute__ means: deprecated warns at a use, and noreturn on an object has no effect. */
	check_warning("[[gnu::deprecated]] int a;\nint f(void) { return a; }\n");
	check_ok("[[gnu::noreturn]] int a;\n");
	check_ok("[[gnu::aligned(16)]] int a;\nint b [[__gnu__::__aligned__(32)]];\n");
	check_ok("void f(void) { [[gnu::aligned(64)]] char a[64]; [[gnu::aligned(4096)]] int b; (void)a; (void)b; }\n");
	check_text("void f(void) { [[gnu::aligned(8192)]] int a; (void)a; }\n", 1, 0, "requested alignment is not supported for the automatic object 'a'");
	check_text("void f(void) { [[gnu::aligned(65536)]] int a; (void)a; }\n", 1, 0, "requested alignment is not supported for the automatic object 'a'");
	check_text("void f(int n) { [[gnu::aligned(64)]] int a[n]; (void)a; }\n", 1, 0, "requested alignment is not supported for the variable length array 'a'");
	check_text("void f([[gnu::aligned(64)]] int p) { (void)p; }\n", 1, 0, "requested alignment is not supported for the parameter 'p'");

	/* The diagnostics of a gnu:: name give it with its prefix. */
	check_text("[[gnu::unknown_thing]] int a;\n", 0, 1, "unknown attribute 'gnu::unknown_thing' ignored");
	check_text("[[__gnu__::bogus(1)]] int a;\n", 0, 1, "unknown attribute '__gnu__::bogus' ignored");
	check_text("[[gnu::cleanup]] int a;\n", 1, 0, "attribute 'gnu::cleanup' is not supported");

	/* An enumeration constant keeps only unused and deprecated. */
	check_text("enum E { E0 [[gnu::aligned(8)]] };\n", 0, 1, "'gnu::aligned' attribute is ignored here");
	check_text("enum E { E0 [[gnu::section(\"x\")]] };\n", 0, 1, "'gnu::section' attribute is ignored here");
	check_ok("enum E { E0 [[gnu::unused]] };\n");
	check_text("enum E { E0 [[gnu::deprecated]] };\nint f(void) { return E0; }\n", 0, 1, "'E0' is deprecated");

	/* A tag keeps the marks and the layout attributes, and its declaration decides whether they lay a type out. */
	check_text("struct [[gnu::weak]] W { int a; };\n", 0, 1, "'gnu::weak' attribute is ignored here");
	check_text("struct [[gnu::packed]] S;\n", 0, 1, "'gnu::packed' attribute is ignored in a declaration of 'struct S' without its members");
	check_ok("struct [[gnu::aligned(16)]] S;\nstruct S { int a; };\n");
	check_text("struct S { int a; };\nstruct [[gnu::aligned(16)]] S;\n", 0, 1, "'gnu::aligned' attribute is ignored after 'struct S' is defined");
	check_text("enum [[gnu::aligned(8)]] E { E0 };\n", 0, 1, "'gnu::aligned' attribute is ignored on an enumeration");

	/* A label keeps only unused. */
	check_ok("int f(void) {\n[[gnu::unused]] L: return 0;\n}\n");
	check_text("int f(void) {\n[[gnu::aligned(8)]] L: return 0;\n}\n", 0, 1, "'gnu::aligned' attribute is ignored here");
	check_text("int f(void) {\n[[gnu::deprecated]] L: return 0;\n}\n", 0, 1, "'gnu::deprecated' attribute is ignored here");

	/* gnu::fallthrough is the standard fallthrough. */
	check_ok("int f(int x) {\nswitch (x) { case 1: x++; [[gnu::fallthrough]]; case 2: break; }\nreturn x;\n}\n");
	check_text("void f(void) { [[gnu::fallthrough]]; }\n", 1, 0, "fallthrough declaration outside a switch");
	check_text("int f(int x) {\nswitch (x) { case 1: x++; [[gnu::fallthrough(1)]]; case 2: break; }\nreturn x;\n}\n", 1, 0, "the 'gnu::fallthrough' attribute takes no argument clause");

	/* Where nothing records a GNU attribute, it warns. */
	check_text("int [[gnu::aligned(16)]] a;\n", 0, 1, "'gnu::aligned' attribute is ignored here");
	check_text("int *[[gnu::aligned(16)]] a;\n", 0, 1, "'gnu::aligned' attribute is ignored here");
}

/*
 * Checks the deprecated attribute.
 *
 * Expectations: [C23] 6.7.13.5p1 (the places), p2 (the clause), p5 (a later
 * declaration can mark a name), p6 (a reference other than a declaration warns
 * and the message includes the string), and the EXAMPLE of p7 (struct S, enum
 * E1 whose enumerators are diagnosed, enumerator two with a message, typedef
 * Foo).
 */
static void
test_deprecated(void)
{
	/* A use of a marked object warns; the declaration does not. */
	check_warning("[[deprecated]] int old;\nint f(void) { return old; }\n");
	check_ok("[[deprecated]] int old;\n");
	check_case("[[deprecated]] int old;\nint f(void) { return old + old; }\n", FE_STD_C23, 0, 0, 2);

	/* The message of the attribute is part of the warning. */
	check_text("[[deprecated(\"use new\")]] void g(void);\nvoid h(void) { g(); }\n", 0, 1, "use new");

	/* The attribute after the declarator marks the name. */
	check_warning("int old [[deprecated]];\nint f(void) { return old; }\n");

	/* A tag marked deprecated warns at the references to it, not at its definition. */
	check_warning("struct [[deprecated]] S { int x; };\nstruct S s;\n");
	check_ok("struct [[deprecated]] S { int x; };\n");
	check_warning("struct [[deprecated]] S { int x; };\nvoid f(void *p) { struct S *q = p; (void)q; }\n");

	/* An enumerator marked deprecated warns at its use. */
	check_warning("enum { A [[deprecated]] = 1 };\nint f(void) { return A; }\n");
	check_text("enum E2 { two [[deprecated(\"use 'three' instead\")]], three };\nint f(void) { return two + three; }\n", 0, 1, "use 'three' instead");

	/* The enumerators of a deprecated enumeration are diagnosed as uses of it (6.7.13.5p7). */
	check_warning("enum [[deprecated]] E1 { one };\nint f(void) { int i = one; return i; }\n");

	/* A typedef name marked deprecated warns at the use of the name. */
	check_warning("[[deprecated]] typedef int Foo;\nFoo f;\n");

	/* A member marked deprecated warns at a use of the member. */
	check_warning("struct T { int a [[deprecated]]; int b; };\nint f(struct T *p) { return p->b + p->a; }\n");
	check_warning("struct T { [[deprecated]] int a; int b; };\nint f(struct T t) { return t.a + t.b; }\n");

	/* A parameter marked deprecated warns at a use of it. */
	check_warning("int f([[deprecated]] int p) { return p; }\n");

	/* A later declaration can mark a name that was declared without (6.7.13.5p5). */
	check_warning("int v;\n[[deprecated]] int v;\nint f(void) { return v; }\n");

	/* The mark stays when a later declaration leaves it out. */
	check_warning("[[deprecated]] int v;\nint v;\nint f(void) { return v; }\n");

	/* A name without the mark gives no warning. */
	check_ok("int v;\nint f(void) { return v; }\n");

	/* The clause must be one string literal. */
	check_error("[[deprecated(1)]] int h;\n");

	/* A function marked deprecated warns at a call. */
	check_warning("[[deprecated]] int g(void);\nint h(void) { return g(); }\n");

	/* An attribute that does not apply to an entity is an error: a statement. */
	check_error("void f(void) { [[deprecated]] return; }\n");
}

/*
 * Checks __attribute__((deprecated)) at the places GNU C allows it.
 *
 * Expectations: gcc 14 and clang 19 warn at each use of the marked object,
 * member, typedef name, function, tag and enumeration constant, and with the
 * message of deprecated("..."); the definition of a tag is not a use.  Marks
 * after a bit-field's width, after a tag's list and after the name of a
 * constant (following its [[]] sequence, as gcc reads it) count as well.
 */
static void
test_gnu_deprecated(void)
{
	/* An object, a function and a typedef name. */
	check_warning("int old __attribute__((deprecated));\nint f(void) { return old; }\n");
	check_text("void g(void) __attribute__((deprecated(\"use h\")));\nvoid k(void) { g(); }\n", 0, 1, "'g' is deprecated: use h");
	check_warning("typedef int T __attribute__((deprecated));\nT t;\n");
	check_ok("int old __attribute__((deprecated));\n");

	/* A member, with the mark after its name, among its specifiers or after its width. */
	check_warning("struct N { char c; int b __attribute__((deprecated)); };\nint f(struct N *p) { return p->b; }\n");
	check_warning("struct N { char c; __attribute__((deprecated)) int b; };\nint f(struct N *p) { return p->b; }\n");
	check_warning("struct N { char c; int b:4 __attribute__((deprecated)); };\nint f(struct N *p) { return p->b; }\n");
	check_ok("struct N { char c; int b:4 __attribute__((deprecated)); int e:4; };\nint f(struct N *p) { return p->e; }\n");

	/* A tag, with the mark after the keyword or after the list; its definition is not a use. */
	check_warning("struct __attribute__((deprecated)) S { int a; };\nstruct S s;\n");
	check_warning("struct S { int a; } __attribute__((deprecated));\nstruct S s;\n");
	check_warning("union __attribute__((deprecated)) U { int a; };\nunion U u;\n");
	check_text("enum __attribute__((deprecated(\"old\"))) E { E0 = 1 };\nenum E e;\n", 0, 1, "'E' is deprecated: old");
	check_warning("enum F { F0 } __attribute__((deprecated));\nenum F f;\n");
	check_ok("struct __attribute__((deprecated)) S { struct S *next; };\n");

	/* A constant, with the mark after its name, after its [[]] sequence or before its value. */
	check_warning("enum K { K0 __attribute__((deprecated)), K1 };\nint f(void) { return K0; }\n");
	check_ok("enum K { K0 __attribute__((deprecated)), K1 };\nint f(void) { return K1; }\n");
	check_warning("enum M { M0 [[maybe_unused]] __attribute__((deprecated)) };\nint f(void) { return M0; }\n");
	check_text("enum L { L0 __attribute__((deprecated(\"use L1\"))) = 3, L1 };\nint f(void) { return L0; }\n", 0, 1, "'L0' is deprecated: use L1");

	/* A wrong message is refused; the attribute is still read. */
	check_error("int h __attribute__((deprecated(1)));\n");
	check_error("enum R { R0 __attribute__((deprecated(1))), R1 };\n");
}

/*
 * Checks the nodiscard attribute.
 *
 * Expectations: [C23] 6.7.13.3p1 (applies to a function or to the declaration
 * of a structure, union or enumeration type), p2 (the clause is a string
 * literal), p4 (a call that is a void expression is diagnosed unless it is
 * cast to void; the message of the attribute is part of the diagnostic),
 * 6.5.18 (the left operand of a comma is evaluated as a void expression).
 */
static void
test_nodiscard(void)
{
	/* A discarded result warns once. */
	check_warning("[[nodiscard]] int f(void);\nvoid g(void) { f(); }\n");
	check_text("[[nodiscard(\"check it\")]] int f(void);\nvoid g(void) { f(); }\n", 0, 1, "check it");

	/* A cast to void is the way to say the result is thrown away on purpose. */
	check_ok("[[nodiscard]] int f(void);\nvoid g(void) { (void)f(); }\n");

	/* A result that is used is not discarded. */
	check_ok("[[nodiscard]] int f(void);\nint g(void) { int x = f(); return x + f(); }\n");
	check_ok("[[nodiscard]] int f(void);\nvoid g(void) { f() + 1; }\n");

	/* The left operand of a comma is a void expression, and so is its right operand when the comma is the statement. */
	check_warning("[[nodiscard]] int f(void);\nvoid g(void) { f(), 0; }\n");
	check_warning("[[nodiscard]] int f(void);\nvoid g(void) { 0, f(); }\n");

	/* A call of an unmarked function is fine. */
	check_ok("int f(void);\nvoid g(void) { f(); }\n");

	/* A later declaration can mark the function. */
	check_warning("int f(void);\n[[nodiscard]] int f(void);\nvoid g(void) { f(); }\n");

	/* A function returning a structure or an enumeration marked nodiscard. */
	check_warning("struct [[nodiscard]] R { int a; };\nstruct R mk(void);\nvoid g(void) { mk(); }\n");
	check_ok("struct [[nodiscard]] R { int a; };\nstruct R mk(void);\nvoid g(void) { (void)mk(); }\n");
	check_warning("enum [[nodiscard]] E { e1 };\nenum E ef(void);\nvoid g(void) { ef(); }\n");

	/* The arms of a conditional operator are not looked at. */
	check_ok("[[nodiscard]] int f(void);\nvoid g(int x) { x ? f() : 0; }\n");

	/* An object cannot be marked. */
	check_error("[[nodiscard]] int v;\n");
	check_error("[[nodiscard]] typedef int T;\n");
	check_error("struct S { [[nodiscard]] int a; };\n");

	/* A tag attribute that does not apply is one error, and the tag is still declared. */
	check_error("struct [[fallthrough]] S { int a; };\nstruct S s;\n");

	/* A tag is marked where it is defined, not in a declaration that only names it. */
	check_error("struct [[nodiscard]] S;\n");

	/* The clause of nodiscard is a string literal. */
	check_error("[[nodiscard(1)]] int f(void);\n");
}

/*
 * Checks the maybe_unused attribute.
 *
 * Expectations: [C23] 6.7.13.4p1 (applies to a name or entity, including
 * a label, a member, an enumerator, a parameter, a tag and a typedef name),
 * p2 (no clause), p3 (the unused-name diagnostic is not issued).  The
 * compiler warns of unused names only for objects and functions with internal
 * linkage at file scope under -Wall, so the check uses those.
 */
static void
test_maybe_unused(void)
{
	/* Both names are unused with -Wall; only the unmarked one warns. */
	check_translated("static int a;\nstatic int b;\n", FE_TEST_WALL, 0, 2);
	check_translated("[[maybe_unused]] static int x;\nstatic int y;\n", FE_TEST_WALL, 0, 1);
	check_translated("static int x [[maybe_unused]];\n", FE_TEST_WALL, 0, 0);
	check_translated("[[maybe_unused]] static void f(void) { }\n", FE_TEST_WALL, 0, 0);

	/* A later declaration can mark the name. */
	check_translated("static int x;\n[[maybe_unused]] static int x;\n", FE_TEST_WALL, 0, 0);

	/* The places the attribute may stand in are all well formed. */
	check_ok("struct S { [[maybe_unused]] int a; int b [[maybe_unused]]; };\n");
	check_ok("enum E { e1 [[maybe_unused]], e2 };\n");
	check_ok("[[maybe_unused]] typedef int T;\n");
	check_ok("void f([[maybe_unused]] int p) { }\n");
	check_ok("struct [[maybe_unused]] S { int a; };\n");
	check_ok("void f(void) { [[maybe_unused]] int v = 0; }\n");
	check_ok("void f(void) { [[maybe_unused]] lbl: ; }\n");

	/* A clause is an error. */
	check_error("[[maybe_unused(1)]] int a;\n");

	/* A statement and an attribute declaration are not names. */
	check_error("void f(void) { [[maybe_unused]] return; }\n");
	check_error("void f(void) { [[maybe_unused]]; }\n");
}

/*
 * Checks the fallthrough attribute.
 *
 * Expectations: [C23] 6.7.13.6p1 (only in an attribute declaration, within an
 * enclosing switch; the next block item shall be a case or default label of
 * the innermost switch and, in an iteration statement, in the same execution
 * of the secondary block) and the EXAMPLE of p4, which has four constraint
 * violations: the two do statements, the while, and the last declaration
 * before the closing brace of the switch.
 */
static void
test_fallthrough(void)
{
	/* A fallthrough declaration before a case or default label is well formed. */
	check_ok("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; case 2: x++; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: [[fallthrough]]; default: ; } }\n");

	/* An attribute before the label is the label's, and the declaration still finds the label. */
	check_ok("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; [[maybe_unused]] case 2: x++; } }\n");

	/* In a nested if the next block item that would be encountered is the label after it. */
	check_ok("void f(int x) { switch (x) { case 1: if (x) { x++; [[fallthrough]]; } case 2: x++; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: if (x) { [[fallthrough]]; } else { x--; } case 2: x++; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: if (x) { x++; [[fallthrough]]; } else { x--; [[fallthrough]]; } case 2: x++; } }\n");

	/* A fallthrough declaration after an inner switch is followed by a label of the outer switch. */
	check_ok("void f(int x, int y) { switch (x) { case 1: switch (y) { default: ; } [[fallthrough]]; case 2: ; } }\n");

	/* A fallthrough declaration at the end of the switch has nothing to fall into. */
	check_error("void f(int x) { switch (x) { case 1: [[fallthrough]]; } }\n");

	/* Outside a switch there is nothing to fall through. */
	check_error("void f(void) { [[fallthrough]]; }\n");
	check_error("void f(int x) { while (x) { [[fallthrough]]; } }\n");

	/* The next block item has to be a label. */
	check_error("void f(int x) { switch (x) { case 1: [[fallthrough]]; x++; case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: [[fallthrough]]; lbl: case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: if (x) { [[fallthrough]]; } x++; case 2: ; } }\n");

	/* The label has to belong to the innermost switch. */
	check_error("void f(int x, int y) { switch (x) { case 1: switch (y) { case 3: [[fallthrough]]; } case 2: ; } }\n");

	/* In a loop the next statement has to be in the same execution of the body. */
	check_error("void f(int x) { switch (x) { case 1: while (x) { [[fallthrough]]; } case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: do { [[fallthrough]]; } while (x); case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: for (;;) { [[fallthrough]]; } case 2: ; } }\n");

	/* The attribute is only for an attribute declaration. */
	check_error("void f(int x) { switch (x) { case 1: [[fallthrough]] int y; y = 0; case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: if (x) [[fallthrough]]; case 2: ; } }\n");
	check_error("int a [[fallthrough]];\n");

	/* A null statement and the brace of a block do nothing between the declaration and the label. */
	check_ok("void f(int x) { switch (x) { case 1: x++; [[fallthrough]];; case 2: ; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: x++; { [[fallthrough]];; } case 2: ; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; { case 2: ; } } }\n");
	check_ok("void f(int x) { switch (x) { case 1: [[fallthrough]]; { } case 2: x++; } }\n");
	check_error("void f(int x) { switch (x) { case 1: x++; [[fallthrough]];; x++; case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: x++; [[fallthrough]];; } }\n");
	check_error("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; { x++; } case 2: ; } }\n");

	/* The EXAMPLE of 6.7.13.6p4: four constraint violations. */
	check_case(
	    "void f(int n) {\n"
	    "	void g(void), h(void), i(void);\n"
	    "	switch (n) {\n"
	    "	case 1:\n"
	    "	case 2:\n"
	    "		g();\n"
	    "		[[fallthrough]];\n"
	    "	case 3:\n"
	    "		do {\n"
	    "			[[fallthrough]];\n"
	    "		} while(false);\n"
	    "	case 6:\n"
	    "		do {\n"
	    "			[[fallthrough]];\n"
	    "		} while (n--);\n"
	    "	case 7:\n"
	    "		while (false) {\n"
	    "			[[fallthrough]];\n"
	    "		}\n"
	    "	case 5:\n"
	    "		h();\n"
	    "	case 4:\n"
	    "		i();\n"
	    "		[[fallthrough]];\n"
	    "	}\n"
	    "}\n", FE_STD_C23, 0, 4, 0);
}

/*
 * Checks __attribute__ lists that stand where a statement stands, in every edition.
 *
 * Expectations: the GNU C documentation of statement attributes
 * (__attribute__((fallthrough)); is a null statement before a case or default
 * label) and of label attributes (the lists after the colon of a label
 * appertain to it).  No standard constrains the spelling, so a fallthrough
 * that no label follows is a warning.
 */
static void
test_gnu_statement(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C99, FE_STD_C11, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	size_t count;
	size_t index;

	/* The same rules hold in every edition. */
	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];

		/* A fallthrough before a case or default label, in either spelling of the name, is well formed. */
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((fallthrough)); case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((__fallthrough__)); default: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((unused, fallthrough)); case 2: x++; } }\n", standard, 0, 0, 0);

		/* It may be the body of an if or an else, or end an inner block. */
		check_case("void f(int x) { switch (x) { case 1: if (x) __attribute__((fallthrough)); else x--; case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: if (x) x--; else __attribute__((fallthrough)); case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: { x++; { __attribute__((fallthrough)); } } case 2: x++; } }\n", standard, 0, 0, 0);

		/* A second semicolon, as a macro that brings its own leaves, does not matter. */
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((fallthrough));; case 2: x++; } }\n", standard, 0, 0, 0);

		/* Nor does a block that does nothing before the label, or a named label. */
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { case 2: x++; } } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { } case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); l: case 2: x++; } if (x) goto l; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); l: ; case 2: x++; } if (x) goto l; }\n", standard, 0, 0, 0);

		/* A statement or a declaration in the block, after it or after the label does. */
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { x++; } case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { int y; } case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { } x++; case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); { } } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); l: x++; case 2: x++; } if (x) goto l; }\n", standard, 0, 0, 1);

		/* A fallthrough that no label follows warns, also after an else part was read in between. */
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); x++; case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((fallthrough)); } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: while (x) { __attribute__((fallthrough)); } case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: if (x) { __attribute__((fallthrough)); } else x--; x++; case 2: x++; } }\n", standard, 0, 0, 1);

		/* Outside a switch there is nothing to fall through. */
		check_case("void f(void) { __attribute__((fallthrough)); }\n", standard, 0, 1, 0);

		/* The lists after a named label are the label's, whatever statement follows. */
		check_case("int f(int x) { if (x) goto l; x++; l: __attribute__((unused)); return x; }\n", standard, 0, 0, 0);
		check_case("int f(int x) { if (x) goto l; x++; l: __attribute__((unused)) return x; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { if (x) goto l; x++; l: __attribute__((unused)) { x--; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { if (x) goto l; x++; l: __attribute__((unused)); }\n", standard, 0, 0, 0);

		/* Any other statement made of attributes has no effect, and warns. */
		check_case("void f(int x) { x++; __attribute__((unused)); x++; }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((unused)); x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { if (x) __attribute__((unused)); else x++; }\n", standard, 0, 0, 1);
		check_case("void f(int x) { x++; __attribute__((frobnicate(1, (2)))); x++; }\n", standard, 0, 0, 2);

		/* Lists before a declaration stay the declaration's: a use of the name that they mark warns. */
		check_case("void f(void) { __attribute__((deprecated)) int y; y = 0; }\n", standard, 0, 0, 1);
		check_case("void f(void) { __attribute__((unused)) const int __attribute__((deprecated)) y = 0; (void)y; }\n", standard, 0, 0, 1);
		check_case("void f(void) { __attribute__((unused)) struct s { int a; }; struct s v; v.a = 1; }\n", standard, 0, 0, 0);

		check_case("void f(int x) { switch (x) { case 1: __attribute__((deprecated)) int y; y = 0; } }\n", standard, 0, 0, 1);

		/* A list that is not well formed is an error, and the reading goes on after its statement. */
		check_case("void f(int x) { __attribute__((1)); x++; }\n", standard, 0, 1, 0);
	}

	/* When the two parts of an if end in different spellings, the error of the standard one is the one that is given. */
	check_error("void f(int x) { switch (x) { case 1: if (x) { [[fallthrough]]; } else { __attribute__((fallthrough)); } x++; case 2: ; } }\n");
	check_error("void f(int x) { switch (x) { case 1: if (x) { __attribute__((fallthrough)); } else { [[fallthrough]]; } x++; case 2: ; } }\n");
	check_ok("void f(int x) { switch (x) { case 1: if (x) { [[fallthrough]]; } else { __attribute__((fallthrough)); } case 2: ; } }\n");

	/* The standard spelling is not kept over a named label. */
	check_error("void f(int x) { switch (x) { case 1: [[fallthrough]]; l: case 2: x++; } if (x) goto l; }\n");

	/* Attributes alone leave the declarations of a C90 block open, and a declaration after a statement is still an error there. */
	check_case("void f(void) { __attribute__((unused)); int y; y = 0; }\n", FE_STD_C89, 0, 0, 1);
	check_case("void f(int x) { x++; __attribute__((unused)) int y; y = 0; }\n", FE_STD_C89, 0, 1, 0);

	/* Where a label takes one statement a declaration is one error, with or without lists, which stay the declaration's. */
	check_case("void f(int x) { switch (x) case 1: __attribute__((deprecated)) int y; }\n", FE_STD_C89, 0, 1, 0);
	check_case("void f(int x) { switch (x) case 1: __attribute__((deprecated)) int y = 1, z = y; }\n", FE_STD_C17, 0, 1, 1);

	/* The lists between a named label and a declaration are the label's, which warns. */
	check_text("int f(int x) { if (x) goto l; x++; l: __attribute__((unused)) int y = 1; return y; }\n", 0, 1, "belong to the label");
}

/*
 * Checks what a statement made of attributes does to a fallthrough before it
 * and to the statement after it, alike in every edition.
 *
 * Expectations: gcc, which warns about each of the first three.
 */
static void
test_attribute_statement_order(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	size_t count;
	size_t index;

	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];

		/* Another statement of attributes stands between the fallthrough and the label. */
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((fallthrough)); __attribute__((fallthrough)); case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((fallthrough)); __attribute__((assume(x))); case 2: x++; } }\n", standard, 0, 0, 1);
		check_case("void f(int x) { switch (x) { case 1: x++; __attribute__((fallthrough)); __attribute__((unused)); case 2: x++; } }\n", standard, 0, 0, 2);
		check_case("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; [[fallthrough]]; case 2: x++; } }\n", standard, 0, 1, 0);

		/* After a case label the lists of an item of the block start a declaration, which an expression is not. */
		check_some_error("int x;\nvoid f(int a) { switch (a) { case 1: __attribute__((unused)) x++; } }\n", standard);
	}
}

/*
 * Checks a statement expression that ends with a statement made of
 * attributes.
 *
 * Expectations: gcc and clang, for which a statement attribute makes the last
 * statement, so the expression is void, and gcc, for which attributes with no
 * effect do not count.
 */
static void
test_attribute_statement_value(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	size_t count;
	size_t index;

	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];

		/* A void expression has no value to assign. */
		check_case("void f(int x) { switch (x) { case 1: x = ({ x; __attribute__((fallthrough)); }); case 2: ; } }\n", standard, 0, 1, 0);
		check_case("void f(int x) { switch (x) { case 1: x = ({ x; [[fallthrough]]; }); case 2: ; } }\n", standard, 0, 1, 0);
		check_case("void f(int x) { switch (x) { case 1: x = ({ x; __attribute__((fallthrough));; }); case 2: ; } }\n", standard, 0, 1, 0);
		check_case("void f(int x) { x = ({ x; __attribute__((assume(x > 1))); }); }\n", standard, 0, 1, 0);
		check_case("void f(int x) { x = ({ x; [[gnu::assume(x > 1)]]; }); }\n", standard, 0, 1, 0);

		/* It may stand anywhere else, and be the end of one whose value is not used. */
		check_case("void f(int x) { x = ({ __attribute__((assume(x > 1))); x; }); }\n", standard, 0, 0, 0);
		check_case("void f(int x) { ({ x++; __attribute__((assume(x > 1))); }); }\n", standard, 0, 0, 0);

		/* Other attributes are passed over as a null statement is. */
		check_case("void f(int x) { x = ({ x; __attribute__((unused)); }); }\n", standard, 0, 0, 1);
		check_case("void f(int x) { x = ({ x; [[]]; }); }\n", standard, 0, 0, 0);
	}
}

/*
 * Checks the assume attribute.
 *
 * Expectations: the GNU C documentation of statement attributes (assume takes
 * one conditional-expression, which is not evaluated), as gcc and clang read
 * it.
 */
static void
test_assume(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	size_t count;
	size_t index;

	/* It is a statement of its own in every edition, with either spelling of the name, and may be written more than once. */
	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];
		check_case("void f(int x) { __attribute__((assume(x > 0))); x++; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { __attribute__((__assume__(x > 0), assume(x < 4))); }\n", standard, 0, 0, 0);
		check_case("void f(int x) { if (x) __attribute__((assume(x > 0))); else x++; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __attribute__((assume(x == 1))); } }\n", standard, 0, 0, 0);
		check_case("void f(int *p) { __attribute__((assume(p))); }\n", standard, 0, 0, 0);
		check_case("void f(int x) { __attribute__((assume(({ int y = x; y; })))); }\n", standard, 0, 0, 0);
		check_case("void f(int x) { [[gnu::assume(x > 0)]]; x++; }\n", standard, 0, 0, 0);

		/* The argument is checked: one expression with a scalar value. */
		check_case("void f(int x) { __attribute__((assume)); x++; }\n", standard, 0, 1, 0);
		check_case("void f(int x) { __attribute__((assume())); x++; }\n", standard, 0, 1, 0);
		check_case("void f(int x) { __attribute__((assume(x > 0, x < 3))); x++; }\n", standard, 0, 1, 0);
		check_case("void f(int x) { __attribute__((assume(undeclared))); x++; }\n", standard, 0, 1, 0);
		check_case("struct s { int a; };\nvoid f(struct s v) { __attribute__((assume(v))); v.a++; }\n", standard, 0, 1, 0);

		/* Before anything but a semicolon it has no effect, and warns. */
		check_case("void f(int x) { __attribute__((assume(x > 0))) int y; y = x; }\n", standard, 0, 0, 1);
		check_case("__attribute__((assume(1))) int y;\n", standard, 0, 0, 1);
		check_case("void f(int x) { if (x) __attribute__((assume(x > 0))) x++; }\n", standard, 0, 0, 1);
	}

	/* The standard syntax with the prefix follows the same rules. */
	check_text("struct s { int a; };\nvoid f(struct s v) { __attribute__((assume(v))); }\n", 1, 0, "the argument of attribute 'assume' is not a scalar");
	check_text("[[gnu::assume(1)]];\n", 0, 1, "'gnu::assume' attribute is ignored here");
	check_text("[[gnu::assume(1)]] int y;\n", 0, 1, "'gnu::assume' attribute is ignored here");
	check_text("void f(int x) { [[gnu::assume(x)]] x++; }\n", 0, 1, "'gnu::assume' attribute is ignored here");
}

/*
 * Checks that musttail is refused in every spelling, since no call here is
 * made to reuse the frame of its caller: an ordinary call in its place would
 * not be what the program asks for.
 */
static void
test_musttail(void)
{
	/* One error each, whatever stands before the statement. */
	check_case("int g(int);\nint f(int x) { __attribute__((musttail)) return g(x); }\n", FE_STD_C17, 0, 1, 0);
	check_case("int g(int);\nint f(int x) { switch (x) { case 1: __attribute__((musttail)) return g(x); } return 1; }\n", FE_STD_C17, 0, 1, 0);
	check_text("int g(int);\nint f(int x) { if (x) __attribute__((__musttail__)) return g(x); return 1; }\n", 1, 1, "attribute 'musttail' is not supported");
	check_text("int g(int);\nint f(int x) { [[gnu::musttail]] return g(x); }\n", 1, 0, "attribute 'gnu::musttail' is not supported");
	check_text("int g(int);\nint f(int x) { [[clang::musttail]] return g(x); }\n", 1, 0, "attribute 'clang::musttail' is not supported");
	check_text("int g(int);\nint f(int x) { [[_Clang::__musttail__]] return g(x); }\n", 1, 0, "attribute '_Clang::__musttail__' is not supported");

	/* Another attribute of that prefix is still ignored. */
	check_ok("int g(int);\nint f(int x) { [[clang::musttail_not]] return g(x); }\n");
}

/*
 * Checks the attributes that would change the code, the layout or the linkage
 * on every target: each is one error that names it, in both syntaxes, and
 * the declaration goes on after its arguments.
 *
 * Expectations: the GNU C documentation of function, variable and type
 * attributes and the Clang attribute reference, which give each a meaning
 * that the program depends on.
 */
static void
test_unsupported(void)
{
	static const char *const sources[][2] = {
		{ "int f(int a) __attribute__((ifunc(\"choose\")));\n", "attribute 'ifunc' is not supported" },
		{ "int f(int a) __attribute__((__ifunc__(\"choose\")));\n", "attribute 'ifunc' is not supported" },
		{ "[[gnu::ifunc(\"choose\")]] int f(int a);\n", "attribute 'gnu::ifunc' is not supported" },
		{ "__attribute__((naked)) void f(void);\n", "attribute 'naked' is not supported" },
		{ "[[__gnu__::__naked__]] void f(void);\n", "attribute '__gnu__::__naked__' is not supported" },
		{ "__attribute__((patchable_function_entry(2, 1))) void f(void);\n", "attribute 'patchable_function_entry' is not supported" },
		{ "__attribute__((target_version(\"x\"))) int f(void);\n", "attribute 'target_version' is not supported" },
		{ "__attribute__((cpu_dispatch(generic))) int f(void);\n", "attribute 'cpu_dispatch' is not supported" },
		{ "__attribute__((cpu_specific(generic))) int f(void);\n", "attribute 'cpu_specific' is not supported" },
		{ "__attribute__((strub(\"internal\"))) int f(void);\n", "attribute 'strub' is not supported" },
		{ "void c(int *p);\nvoid f(void) { int v __attribute__((cleanup(c))) = 1; v++; }\n", "attribute 'cleanup' is not supported" },
		{ "typedef int t __attribute__((mode(DI)));\nt x;\n", "attribute 'mode' is not supported" },
		{ "typedef int t __attribute__((vector_size(16)));\nt x;\n", "attribute 'vector_size' is not supported" },
		{ "typedef float t __attribute__((ext_vector_type(4)));\nt x;\n", "attribute 'ext_vector_type' is not supported" },
		{ "typedef __attribute__((neon_vector_type(4))) int t;\nt x;\n", "attribute 'neon_vector_type' is not supported" },
		{ "typedef float t __attribute__((matrix_type(2, 2)));\nt x;\n", "attribute 'matrix_type' is not supported" },
		{ "int __attribute__((address_space(256))) *p;\n", "attribute 'address_space' is not supported" },
		{ "typedef char t __attribute__((hardbool(1, 2)));\nt x;\n", "attribute 'hardbool' is not supported" },
		{ "struct s { int a; } __attribute__((scalar_storage_order(\"big-endian\")));\nstruct s x;\n", "attribute 'scalar_storage_order' is not supported" },
		{ "struct s { char a; int b : 3; } __attribute__((__ms_struct__));\nstruct s x;\n", "attribute 'ms_struct' is not supported" },
		{ "typedef union { int *a; long *b; } u __attribute__((__transparent_union__));\nint f(u);\n", "attribute 'transparent_union' is not supported" },
		{ "int t(void);\nint f(void) __attribute__((copy(t)));\n", "attribute 'copy' is not supported" },
		{ "static int f(void) __attribute__((weakref(\"other\")));\n", "attribute 'weakref' is not supported" },
		{ "extern int f(void) __attribute__((weak_import));\n", "attribute 'weak_import' is not supported" },
		{ "int f(void) __attribute__((symver(\"f@V1\")));\n", "attribute 'symver' is not supported" },
		{ "int v __attribute__((selectany)) = 1;\n", "attribute 'selectany' is not supported" },
		{ "int v __attribute__((common));\n", "attribute 'common' is not supported" },
		{ "int v __attribute__((noinit));\n", "attribute 'noinit' is not supported" },
		{ "int v __attribute__((internal_linkage));\n", "attribute 'internal_linkage' is not supported" },
		{ "int f(int a) __attribute__((overloadable));\n", "attribute 'overloadable' is not supported" },
		{ "int f(int a) __attribute__((enable_if(a > 0, \"x\")));\n", "attribute 'enable_if' is not supported" },
		{ "__attribute__((no_reorder)) void f(void) { }\n__asm__(\"mid:\");\n", "attribute 'no_reorder' is not supported" },
		{ "__attribute__((__no_reorder__)) int v = 1;\n", "attribute 'no_reorder' is not supported" },
		{ "[[gnu::no_reorder]] int v = 1;\n", "attribute 'gnu::no_reorder' is not supported" },
		{ "int f(void *p __attribute__((pass_object_size(0))));\n", "attribute 'pass_object_size' is not supported" }
	};
	static const char *const targets[] = { "x86_64", "arm64", "riscv64", "i386" };
	size_t source_count;
	size_t target_count;
	size_t index;
	size_t target;

	/* Each source is one error on every target, whatever stands after the attribute. */
	source_count = sizeof(sources) / sizeof(sources[0]);
	target_count = sizeof(targets) / sizeof(targets[0]);
	for (index = 0; index < source_count; index++) {
		for (target = 0; target < target_count; target++)
			check_target(targets[target], sources[index][0], 0, 1, 0, sources[index][1]);
	}

	/* The other attributes of the list still count, and two of these are two errors. */
	check_case("int f(int a) __attribute__((weak, naked, ifunc(\"x\"), unused));\n", FE_STD_C17, 0, 2, 0);
	check_case("int f(int a) __attribute__((naked));\n", FE_STD_C89, 0, 1, 0);

	/* An attribute without a prefix in the standard syntax is an unknown one, as in gcc and clang. */
	check_text("[[naked]] void f(void);\n", 0, 1, "unknown attribute 'naked' ignored");

	/* What only guides the optimizer, a warning pass or a hardening of the code stays a warning. */
	check_case("int f(int a) __attribute__((simd));\n", FE_STD_C17, 0, 0, 1);
	check_case("int f(int a) __attribute__((target_clones(\"avx2\", \"default\")));\n", FE_STD_C17, 0, 0, 1);
	check_case("extern int v __attribute__((tls_model(\"initial-exec\")));\n", FE_STD_C17, 0, 0, 1);
	check_case("int v __attribute__((nocommon));\n", FE_STD_C17, 0, 0, 1);
	check_case("int f(int a) __attribute__((access(none, 1), zero_call_used_regs(\"used\")));\n", FE_STD_C17, 0, 0, 2);
}

/*
 * Checks every row of unsupported_rows in each of its spellings on every
 * target.
 *
 * Expectations: those of unsupported_rows; an attribute with a prefix that is
 * not understood is ignored without a word ([C23] 6.7.13.1p2).
 */
static void
test_unsupported_rows(void)
{
	size_t index;

	/* Declares a function with each attribute, once for each spelling and target. */
	for (index = 0; index < ZC_COUNTOF(unsupported_rows); index++) {
		check_gnu_letters(&unsupported_rows[index]);
		check_prefixed_letters(&unsupported_rows[index], "clang", unsupported_rows[index].clang);
		check_prefixed_letters(&unsupported_rows[index], "arm", unsupported_rows[index].arm);
		check_prefixed_letters(&unsupported_rows[index], "riscv", unsupported_rows[index].riscv);
	}

	/* The underscores of the name change nothing, and the message gives the name without them. */
	check_target("i386", "int f(int a) __attribute__((__fastcall__));\n", 0, 1, 0, "attribute 'fastcall' is not supported");
	check_target("arm64", "int f(int a) __attribute__((__fastcall__));\n", 0, 0, 1, "'fastcall' attribute is ignored on this target");

	/* The argument of interrupt is that of its target. */
	check_target("riscv64", "__attribute__((interrupt(\"machine\"))) void f(void);\n", 0, 1, 0, "attribute 'interrupt' is not supported");
	check_target("x86_64", "__attribute__((interrupt)) void f(void *p);\n", 0, 1, 0, "attribute 'interrupt' is not supported");

	/* cdecl is the convention every target has already. */
	check_target("i386", "int f(int a) __attribute__((cdecl));\n", 0, 0, 1, "unknown attribute 'cdecl' ignored");
}

/*
 * Checks that unsupported_rows has every attribute that the compiler says is,
 * or may be, an error to use, so that one that is added gets its letters.
 *
 * gnu_inline, which depends on the function, has a test of its own.
 */
static void
test_unsupported_rows_complete(void)
{
	const char *name;
	size_t index;
	size_t row;
	int supported;
	int different;
	int found;

	/* Looks for each name that is not supported on every use. */
	for (index = 0; ; index++) {
		name = fe_builtin_attribute_name(index, &supported);
		if (name == NULL)
			break;

		different = strcmp(name, "gnu_inline");
		if (supported != 0 || different == 0)
			continue;

		/* The name has a row of its own. */
		found = 0;
		for (row = 0; row < ZC_COUNTOF(unsupported_rows); row++) {
			different = strcmp(name, unsupported_rows[row].name);
			if (different == 0)
				found = 1;
		}

		/* Says which name is missing. */
		if (found == 0)
			printf("  no expectation for: %s\n", name);

		CHECK_I64(found, 1);
	}
}

/*
 * Checks the same attributes under the other prefixes of the standard syntax.
 *
 * Expectations: the Clang attribute reference (which attributes have a clang
 * spelling), the Arm C Language Extensions (the arm attributes) and the
 * RISC-V C API (riscv::vector_cc); any other prefixed attribute is ignored
 * without a word ([C23] 6.7.13.1p2).
 */
static void
test_unsupported_prefixed(void)
{
	check_text("[[clang::overloadable]] int f(int a);\n", 1, 0, "attribute 'clang::overloadable' is not supported");
	check_text("[[_Clang::__internal_linkage__]] int f(int a);\n", 1, 0, "attribute '_Clang::__internal_linkage__' is not supported");
	check_text("typedef float t [[clang::ext_vector_type(4)]];\n", 1, 0, "attribute 'clang::ext_vector_type' is not supported");
	check_text("int f(void *p [[clang::pass_object_size(0)]]);\n", 1, 0, "attribute 'clang::pass_object_size' is not supported");
	check_target("x86_64", "[[clang::vectorcall]] int f(int a);\n", 0, 1, 0, "attribute 'clang::vectorcall' is not supported");
	check_target("arm64", "[[clang::vectorcall]] int f(int a);\n", 0, 0, 0, NULL);

	/* clang has no such spelling of these, and ignores them. */
	check_ok("[[clang::naked]] void f(void);\n");
	check_ok("[[clang::always_inline]] int f(int a);\n");

	/* The attributes of the matrix extension and of the vector calls belong to one target each. */
	check_target("arm64", "int f(int a) [[arm::streaming]];\n", 0, 1, 0, "attribute 'arm::streaming' is not supported");
	check_target("arm64", "[[__arm__::__new__(\"za\")]] int f(int a);\n", 0, 1, 0, "attribute '__arm__::__new__' is not supported");
	check_target("arm64", "int f(int a) [[arm::other]];\n", 0, 0, 0, NULL);
	check_target("x86_64", "int f(int a) [[arm::streaming]];\n", 0, 0, 0, NULL);
	check_target("riscv64", "[[riscv::vector_cc]] int f(int a);\n", 0, 1, 0, "attribute 'riscv::vector_cc' is not supported");
	check_target("riscv64", "[[__riscv__::__vls_cc__(128)]] int f(int a);\n", 0, 1, 0, "attribute '__riscv__::__vls_cc__' is not supported");
	check_target("x86_64", "[[riscv::vector_cc]] int f(int a);\n", 0, 0, 0, NULL);

	/* The names of one prefix mean nothing under another. */
	check_target("arm64", "[[clang::streaming]] int f(int a);\n", 0, 0, 0, NULL);
	check_target("arm64", "int f(int a) __attribute__((streaming));\n", 0, 0, 1, "unknown attribute 'streaming' ignored");
}

/*
 * Checks a calling convention written on a type in the standard syntax, which
 * is not read there and may not be dropped.
 *
 * Expectations: [C23] 6.7.13.1p3 (an attribute after the parameter list
 * appertains to the function type), as gcc reads gnu::regparm there.
 */
static void
test_convention_on_type(void)
{
	check_target("i386", "int f(int a) [[gnu::regparm(2)]];\n", 0, 1, 0, "attribute 'gnu::regparm' is not supported here");
	check_target("i386", "int (*p)(int) [[gnu::regparm(2)]];\n", 0, 1, 0, "attribute 'gnu::regparm' is not supported here");
	check_target("i386", "int (* [[gnu::regparm(2)]] p)(int);\n", 0, 1, 0, "attribute 'gnu::regparm' is not supported here");
	check_target("i386", "[[gnu::regparm(2)]] int f(int a);\n", 0, 0, 0, NULL);
	check_target("i386", "int f(int a) [[gnu::regparm(0)]];\n", 0, 0, 1, "'gnu::regparm' attribute is ignored here");
	check_target("x86_64", "int f(int a) [[gnu::regparm(2)]];\n", 0, 0, 2, "'regparm' attribute is ignored on this target");
}

/*
 * Checks ms_abi and sysv_abi in the standard syntax, where they are not read:
 * ms_abi would change the calls only on x86_64, and is an error only there.
 *
 * Expectations: the GNU C documentation of the x86 function attributes, which
 * has both conventions on x86_64 alone.
 */
static void
test_convention_prefixed(void)
{
	size_t target;

	/* The targets after the first have one convention, whatever the attribute says. */
	check_target(row_targets[0], "[[gnu::ms_abi]] int f(int a);\n", 0, 1, 0, "attribute 'gnu::ms_abi' is not supported");
	check_target(row_targets[0], "[[gnu::sysv_abi]] int f(int a);\n", 0, 0, 1, "attribute 'gnu::sysv_abi' is ignored");
	for (target = 1; target < ZC_COUNTOF(row_targets); target++) {
		check_target(row_targets[target], "[[gnu::ms_abi]] int f(int a);\n", 0, 0, 1, "attribute 'gnu::ms_abi' is ignored");
		check_target(row_targets[target], "[[gnu::sysv_abi]] int f(int a);\n", 0, 0, 1, "attribute 'gnu::sysv_abi' is ignored");
	}
}

/*
 * Checks gnu_inline: the rule of an inline function that is not static is the
 * reverse of the C99 one, so a definition with it is refused, and a static
 * function is the same under both rules.
 *
 * Expectations: the GNU C documentation of gnu_inline.
 */
static void
test_gnu_inline(void)
{
	check_target("x86_64", "extern inline __attribute__((gnu_inline)) int f(int a) { return a; }\nint g(int a) { return f(a); }\n", 1, 1, 0, "attribute 'gnu_inline' is not supported on 'f', which is not static");
	check_target("x86_64", "inline __attribute__((__gnu_inline__)) int f(int a) { return a; }\n", 1, 1, 0, "attribute 'gnu_inline' is not supported on 'f'");
	check_target("x86_64", "[[gnu::gnu_inline]] inline int f(int a) { return a; }\n", 1, 1, 0, "attribute 'gnu_inline' is not supported on 'f'");
	check_target("x86_64", "extern int f(int) __attribute__((gnu_inline));\ninline int f(int a) { return a; }\n", 1, 1, 0, "attribute 'gnu_inline' is not supported on 'f'");

	/* A static function, a declaration alone and a function that is not inline are not changed by it. */
	check_target("x86_64", "static inline __attribute__((gnu_inline)) int f(int a) { return a; }\nint g(int a) { return f(a); }\n", 1, 0, 0, NULL);
	check_target("x86_64", "extern int f(int) __attribute__((gnu_inline));\nint g(int a) { return f(a); }\n", 1, 0, 0, NULL);
	check_target("x86_64", "__attribute__((gnu_inline)) int f(int a) { return a; }\n", 1, 0, 0, NULL);
}

/*
 * Checks the strings of target: a word that takes the floating-point
 * registers away from the function is an error on the targets that have the
 * word, and any other word has no effect.
 *
 * Expectations: the GNU C documentation of target for x86 and AArch64
 * (general-regs-only, no-sse, no-sse2, the +ext modifiers, the comma between
 * the words, the later word wins).
 */
static void
test_target_strings(void)
{
	/* The arguments of target, a letter for each target of row_targets (E for an error, - for nothing) and the word the error names. */
	static const char *const expected[][3] = {
		{ "\"general-regs-only\"", "EE-E---", "general-regs-only" },
		{ "\"no-sse\"", "E------", "no-sse" },
		{ "\"no-sse2\"", "E------", "no-sse2" },
		{ "\"avx2,no-sse\"", "E------", "no-sse" },
		{ "\"no-sse2,sse\"", "E------", "no-sse2" },
		{ "\"arch=x86-64,no-sse2,no-avx\"", "E------", "no-sse2" },
		{ "\"avx2, no-sse \"", "E------", "no-sse" },
		{ "\"avx2,\" \"no-sse\"", "E------", "no-sse" },
		{ "\"avx2\", \"no-sse\"", "E------", "no-sse" },
		{ "\"sse2,general-regs-only\"", "EE-E---", "general-regs-only" },
		{ "\"general-regs-only,sse2\"", "-E-E---", "general-regs-only" },
		{ "\"no-sse,sse2\"", "-------", "" },
		{ "\"no-sse\", \"sse2\"", "-------", "" },
		{ "(\"no-sse\")", "E------", "no-sse" },
		{ "((\"avx2\")), ((\"no-sse2\"))", "E------", "no-sse2" },
		{ "(\"general-regs-only\")", "EE-E---", "general-regs-only" },
		{ "(\"no-sse\"), \"sse2\"", "-------", "" },
		{ "(\"+nofp\")", "-E-----", "+nofp" },
		{ "\"no-sse,sse3\"", "-------", "" },
		{ "\"no-sse2,avx2\"", "-------", "" },
		{ "\"no-sse,no-sse2,avx512vl\"", "-------", "" },
		{ "\"no-sse,sse4.1\"", "-------", "" },
		{ "\"no-sse,pclmul\"", "-------", "" },
		{ "\"no-sse,popcnt\"", "E------", "no-sse" },
		{ "\"no-sse,sse\"", "E------", "no-sse" },
		{ "\"no-sse,mmx,no-avx,fpmath=sse\"", "E------", "no-sse" },
		{ "\"sse3,no-sse\"", "E------", "no-sse" },
		{ "\"general-regs-only,avx\"", "-E-E---", "general-regs-only" },
		{ "\"+nofp+fp\"", "-------", "" },
		{ "\"+nofp,+fp16\"", "-------", "" },
		{ "\"+nofp+simd\"", "-------", "" },
		{ "\"+nosimd+simd\"", "-------", "" },
		{ "\"+nosimd+crypto\"", "-------", "" },
		{ "\"+nofp,arch=armv8.2-a\"", "-------", "" },
		{ "\"+nosimd,cpu=cortex-a53+nofp\"", "-E-----", "+nofp" },
		{ "\"+nosimd+fp\"", "-E-----", "+nosimd" },
		{ "\"+simd+nosimd\"", "-E-----", "+nosimd" },
		{ "\"+nofp+crc\"", "-E-----", "+nofp" },
		{ "\"general-regs-only,+simd,arch=armv8-a\"", "EE-E---", "general-regs-only" },
		{ "\"+nofp\"", "-E-----", "+nofp" },
		{ "\"+nosimd\"", "-E-----", "+nosimd" },
		{ "\"arch=armv8-a+crc+nofp+lse\"", "-E-----", "+nofp" },
		{ "\"+nofp16\"", "-------", "" },
		{ "\"+crc+lse\"", "-------", "" },
		{ "\"no-mmx\"", "-------", "" },
		{ "\"no-avx,no-sse3,no-ssse3,no-sse4.1,no-sse4\"", "-------", "" },
		{ "\"avx512f,arch=haswell\"", "-------", "" },
		{ "\"fpmath=sse,sse2\"", "-------", "" },
		{ "\"\"", "-------", "" },
		{ "\",no-ss,no-sse22,general-regs-onl,\"", "-------", "" }
	};
	char source[128];
	char message[128];
	size_t index;
	size_t target;

	/* Declares a function with each string for each target. */
	for (index = 0; index < ZC_COUNTOF(expected); index++) {
		sprintf(source, "int f(int a) __attribute__((target(%s), unused));\n", expected[index][0]);
		sprintf(message, "attribute 'target(\"%s\")' is not supported", expected[index][2]);
		for (target = 0; target < ZC_COUNTOF(row_targets); target++) {
			if (expected[index][1][target] == 'E') {
				check_target(row_targets[target], source, 0, 1, 0, message);
			} else {
				check_target(row_targets[target], source, 0, 0, 0, NULL);
			}
		}
	}

	/* The other spellings, and an argument that is not a string, which is read past as before. */
	check_target("x86_64", "[[gnu::target(\"no-sse\")]] int f(int a);\n", 0, 1, 0, "attribute 'gnu::target(\"no-sse\")' is not supported");
	check_target("x86_64", "__attribute__((__target__(\"no-sse\"))) int f(int a);\n", 0, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "int f(int a) __attribute__((target));\nint g(int a) __attribute__((target(1, (2))));\n", 0, 0, 0, NULL);

	/* The attributes that stand next to each other are read as one string. */
	check_target("x86_64", "int f(int a) __attribute__((target(\"no-sse\"), target(\"sse2\")));\n", 0, 0, 0, NULL);
	check_target("x86_64", "int f(int a) __attribute__((target(\"no-sse\"))) __attribute__((target(\"avx2\")));\n", 0, 0, 0, NULL);
	check_target("x86_64", "int f(int a) __attribute__((target(\"sse2\"), target(\"no-sse\")));\n", 0, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "[[gnu::target(\"no-sse\"), gnu::target(\"sse2\")]] int f(int a);\n[[gnu::target(\"no-sse\")]] [[gnu::target(\"sse2\")]] int g(int a);\n", 0, 0, 0, NULL);
	check_target("x86_64", "[[gnu::target(\"sse2\"), gnu::target((\"no-sse\"))]] int f(int a) { return a; }\n", 0, 1, 0, "attribute 'gnu::target(\"no-sse\")' is not supported");
	check_target("arm64", "int f(int a) __attribute__((target(\"+nosimd\"), target(\"+simd\")));\n", 0, 0, 0, NULL);
	check_target("arm64", "int f(int a) __attribute__((target(\"+nofp\"), target(\"+crc\")));\n", 0, 1, 0, "attribute 'target(\"+nofp\")' is not supported");

	/* One mistake is reported once, at a declaration and at the definition after it. */
	check_target("x86_64", "int f(int a) __attribute__((target(\"no-sse\")));\nint f(int a) { return a; }\n", 0, 1, 0, NULL);
}

/*
 * Checks the pragmas that give the functions after them a target.
 *
 * The words mean what they mean in the attribute, and a function that is
 * defined while a word takes the floating-point registers away, or was
 * declared so, is an error.  The rows are what GCC 14 does with a function
 * of double on x86_64, save the parentheses inside parentheses, which GCC
 * warns about and ignores.
 *
 * Values referenced: the GCC user documentation, function specific option
 * pragmas.
 */
static void
test_target_pragmas(void)
{
	/* The lines before a function f, a letter for x86_64 and one for arm64 (E for an error, - for nothing) and the word the error names. */
	static const char *const expected[][3] = {
		{ "#pragma GCC target(\"general-regs-only\")\n", "EE", "general-regs-only" },
		{ "#pragma GCC target(\"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC target \"no-sse2\"\n", "E-", "no-sse2" },
		{ "#pragma GCC target((\"no-sse\"))\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"avx2\", \"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"avx2,\" \"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"+nofp\")\n", "-E", "+nofp" },
		{ "#pragma GCC target(\"+nosimd\")\n", "-E", "+nosimd" },
		{ "_Pragma(\"GCC target(\\\"no-sse\\\")\")\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"sse2,avx2,+crc\")\n", "--", "" },
		{ "#pragma GCC target(\"no-sse,sse3\")\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC target(\"sse2\")\n", "--", "" },
		{ "#pragma GCC target(\"sse2\")\n#pragma GCC target(\"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"+nofp\")\n#pragma GCC target(\"+simd\")\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC reset_options\n", "--", "" },
		{ "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\n#pragma GCC pop_options\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC target(\"sse2\")\n#pragma GCC pop_options\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC reset_options\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC reset_options\n#pragma GCC pop_options\n", "E-", "no-sse" },
		{ "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC pop_options\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC target(\"sse2\")\n#pragma GCC push_options\n#pragma GCC pop_options\n#pragma GCC pop_options\n", "E-", "no-sse" },
		{ "#pragma GCC push_options\n#pragma GCC target(\"no-sse\")\n#pragma GCC push_options\n#pragma GCC target(\"sse2\")\n#pragma GCC pop_options\n#pragma GCC pop_options\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n__attribute__((target(\"sse2\")))\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n[[gnu::target(\"avx\")]]\n", "--", "" },
		{ "#pragma GCC target(\"no-sse\")\n__attribute__((target(\"popcnt\")))\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"no-sse\")\nint f(int a);\n#pragma GCC reset_options\n", "E-", "no-sse" },
		{ "int f(int a);\n#pragma GCC target(\"no-sse\")\n", "E-", "no-sse" },
		{ "#pragma GCC target(\"no-sse\")\nint g(int a);\nextern double d;\n#pragma GCC reset_options\n", "--", "" },
		{ "int g(int a) {\n#pragma GCC target(\"no-sse\")\nreturn a; }\n", "E-", "no-sse" }
	};
	static const char *const targets[] = { "x86_64", "arm64" };
	char source[512];
	char message[128];
	size_t index;
	size_t target;

	/* Defines the function after the lines, and one after it that a reset gives the registers back to. */
	for (index = 0; index < ZC_COUNTOF(expected); index++) {
		sprintf(source, "%sint f(int a) { return a; }\n#pragma GCC reset_options\nint h(int a) { return a; }\n", expected[index][0]);
		sprintf(message, "'#pragma GCC target(\"%s\")' is not supported for the function 'f'", expected[index][2]);
		for (target = 0; target < ZC_COUNTOF(targets); target++) {
			if (expected[index][1][target] == 'E')
				check_target(targets[target], source, 0, 1, 0, message);
			else
				check_target(targets[target], source, 0, 0, 0, NULL);
		}
	}

	/* A pragma after a function, however far the parser looked ahead, does not reach it. */
	check_target("x86_64", "int f(int a) { return a; }\n#pragma GCC target(\"no-sse\")\nint x;\n", 0, 0, 0, NULL);
	check_target("x86_64", "int f(int a) { return a; }\n#pragma GCC target(\"no-sse\")\n", 0, 0, 0, NULL);

	/* One function after another is reported. */
	check_target("x86_64", "#pragma GCC target(\"no-sse\")\nint f(int a) { return a; }\nint g(int a) { return a; }\n", 0, 2, 0, "for the function 'g'");

	/* A pragma without its string or its push_options is warned about, also at the end of the file, and so is one inside an expression, which is carried out. */
	check_target("x86_64", "#pragma GCC target\nint f(int a) { return a; }\n", 0, 0, 1, "'#pragma GCC target' without a string ignored");
	check_target("x86_64", "#pragma GCC pop_options\nint f(int a) { return a; }\n", 0, 0, 1, "'#pragma GCC pop_options' without a '#pragma GCC push_options' ignored");
	check_target("x86_64", "int x;\n#pragma GCC pop_options\n", 0, 0, 1, "'#pragma GCC pop_options' without a '#pragma GCC push_options' ignored");
	check_target("x86_64", "int x = 1 +\n#pragma GCC target(\"no-sse\")\n2;\nint f(int a) { return a; }\n", 0, 1, 0, "for the function 'f'");

	/* The other pragmas of GCC are read past as before. */
	check_target("x86_64", "#pragma GCC optimize(\"no-sse\")\n#pragma GCC diagnostic push\nint f(int a) { return a; }\n", 0, 0, 0, NULL);
}

/*
 * Checks target on a static function, which is refused only when something reaches it.
 *
 * Expected values: GCC 14 makes no code for a static inline function that
 * nothing reaches, so it accepts the same units, and refuses a function
 * with a floating value in the others.
 */
static void
test_target_static(void)
{
	/* What follows the static functions f and g, of which g calls f, and how many errors and warnings there are: h calls a static function that has no definition in one. */
	static const struct {
		const char *rest;
		unsigned long errors;
		unsigned long warnings;
	} units[] = {
		{ "int h(int a) { return a; }\n", 0, 0 },
		{ "static int h(int a) { return g(a); }\n", 0, 0 },
		{ "static int h(int a) { return a ? h(a - 1) : f(a); }\n", 0, 0 },
		{ "static int u(int a); int h(int a) { return u(a); }\n", 0, 1 },
		{ "static int h(int a); static int k(int a) { return h(a); } static int h(int a) { return a ? k(a) : f(a); }\n", 0, 0 },
		{ "int h(int a) { return f(a); }\n", 1, 0 },
		{ "int h(int a) { return g(a); }\n", 2, 0 },
		{ "static int k(int a) { return g(a); } int h(int a) { return k(a); }\n", 2, 0 },
		{ "static int k(int a) { return a; } int h(int a) { return f(a) + k(a); }\n", 1, 0 },
		{ "int (*p)(int) = f;\n", 1, 0 },
		{ "int (*h(void))(int) { return &g; }\n", 2, 0 },
		{ "int h(void) { static int (*const p)(int) = f; return p(1); }\n", 1, 0 },
		{ "void h(void) { __asm__ volatile (\"\" : : \"r\" (f)); }\n", 1, 0 },
		{ "__attribute__((used)) static int h(int a) { return f(a); }\n", 1, 0 },
		{ "__attribute__((constructor)) static void h(void) { g(1); }\n", 2, 0 },
		{ "__attribute__((destructor)) static void h(void) { g(1); }\n", 2, 0 },
		{ "extern int h(int a) __attribute__((alias(\"f\")));\n", 1, 0 }
	};
	static const char by_pragma[] =
		"#pragma GCC push_options\n#pragma GCC target(\"general-regs-only\")\n"
		"static inline int f(int a) { return a; }\nstatic int g(int a) { return f(a); }\n#pragma GCC pop_options\n";
	static const char by_attribute[] =
		"__attribute__((target(\"general-regs-only\"))) static inline int f(int a) { return a; }\n"
		"static int g(int a) __attribute__((target(\"general-regs-only\")));\nstatic int g(int a) { return f(a); }\n";
	static const char *const targets[] = { "x86_64", "arm64" };
	const char *message;
	char source[1024];
	size_t index;
	size_t target;

	for (target = 0; target < ZC_COUNTOF(targets); target++) {
		for (index = 0; index < ZC_COUNTOF(units); index++) {
			/* The pragma. */
			message = NULL;
			if (units[index].errors != 0)
				message = "'#pragma GCC target(\"general-regs-only\")' is not supported for the function 'f'";

			sprintf(source, "%s%s", by_pragma, units[index].rest);
			check_target(targets[target], source, 1, units[index].errors, units[index].warnings, message);

			/* The attribute. */
			if (units[index].errors != 0)
				message = "attribute 'target(\"general-regs-only\")' is not supported";

			sprintf(source, "%s%s", by_attribute, units[index].rest);
			check_target(targets[target], source, 1, units[index].errors, units[index].warnings, message);
		}
	}

	/* An external function is refused though nothing calls it, and so is an external declaration. */
	check_target("x86_64", "#pragma GCC target(\"no-sse\")\nint f(int a) { return a; }\n", 1, 1, 0, "for the function 'f'");
	check_target("x86_64", "__attribute__((target(\"no-sse\"))) int f(int a) { return a; }\n", 1, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "__attribute__((target(\"no-sse\"))) inline int f(int a) { return a; }\n", 1, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "__attribute__((target(\"no-sse\"))) int f(int a);\n", 1, 1, 0, "attribute 'target(\"no-sse\")' is not supported");

	/* A static function that refers only to itself is not reached. */
	check_target("x86_64", "#pragma GCC target(\"no-sse\")\nstatic int f(int a) { return a ? f(a - 1) : 0; }\n", 1, 0, 0, NULL);

	/* A declaration after the definition counts too, as in GCC: at the function when the unit is complete for the pragma, and where it stands for the attribute of an external one. */
	check_target("x86_64", "int f(int a) { return a; }\n#pragma GCC target(\"no-sse\")\nint f(int a);\n", 1, 1, 0, "for the function 'f'");
	check_target("x86_64", "int f(int a) { return a; }\n__attribute__((target(\"no-sse\"))) int f(int a);\n", 1, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "static int f(int a) { return a; }\nint h(int a) { return f(a); }\n#pragma GCC target(\"no-sse\")\nstatic int f(int a);\n", 1, 1, 0, "for the function 'f'");
	check_target("x86_64", "static int f(int a) { return a; }\n#pragma GCC target(\"no-sse\")\nstatic int f(int a);\n", 1, 0, 0, NULL);

	/* The attributes before and after the declarator are one string, and the word means nothing on an object. */
	check_target("x86_64", "__attribute__((target(\"no-sse\"))) int f(int a) __attribute__((target(\"sse2\")));\n", 1, 0, 0, NULL);
	check_target("x86_64", "__attribute__((target(\"sse2\"))) int f(int a) __attribute__((target(\"no-sse\")));\n", 1, 1, 0, "attribute 'target(\"no-sse\")' is not supported");
	check_target("x86_64", "int x __attribute__((target(\"no-sse\")));\n", 1, 0, 0, NULL);
}

/*
 * Checks target in a unit that is made without the floating-point registers
 * (-mgeneral-regs-only): the word asks for what the unit has already.
 */
static void
test_target_without_registers(void)
{
	static const char source[] =
		"__attribute__((target(\"general-regs-only\"))) int f(int a);\n__attribute__((target(\"no-sse\"))) int g(int a);\n"
		"#pragma GCC target(\"general-regs-only\")\nint h(int a) { return a; }\n";
	struct fe_test_unit unit;
	int status;

	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The driver sets the features of the module before the unit is read. */
	unit.module.features |= ZC_FEAT_GENERAL_REGS_ONLY;
	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	CHECK_U64(unit.diag.warning_count, 0);
	fe_test_close(&unit);
}

/*
 * Checks __extension__ before attributes, which changes nothing in them.
 *
 * Expectations: the GNU C grammar (__extension__ before a declaration, which
 * a statement made of attributes counts as), as gcc reads it.
 */
static void
test_extension_before_attributes(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C17, FE_STD_C23 };
	enum fe_standard standard;
	size_t count;
	size_t index;

	/* The attributes are a statement, or belong to the declaration that follows them, as without the word. */
	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];
		check_case("void f(int x) { switch (x) { case 1: x++; __extension__ __attribute__((fallthrough)); case 2: ; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __extension__ __attribute__((fallthrough)); case 2: ; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __extension__ [[fallthrough]]; case 2: ; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: __extension__ __extension__ __extension__ __extension__ __attribute__((fallthrough)); case 2: ; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { __extension__ __attribute__((unused)); x++; }\n", standard, 0, 0, 1);
		check_case("void f(void) { __extension__ __attribute__((deprecated)) int y; y = 0; }\n", standard, 0, 0, 1);
		check_case("void f(void) { __extension__ [[deprecated]] int y; y = 0; }\n", standard, 0, 0, 1);
		check_case("__extension__ __attribute__((deprecated)) int y;\nint f(void) { return y; }\n", standard, 0, 0, 1);
		check_case("__extension__ [[deprecated]] int y;\nint f(void) { return y; }\n", standard, 0, 0, 1);

		/* Before anything else it stays a part of the expression or the declaration. */
		check_case("int f(int x) { __extension__ __extension__ x++; __extension__ ({ x++; }); return x; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { __extension__ return; }\n", standard, 0, 1, 0);
	}
}

/*
 * Checks the noreturn attribute.
 *
 * Expectations: [C23] 6.7.13.7p1 (_Noreturn as an attribute token is the same
 * attribute), p2 (applied to a function, no clause), p3 (the first declaration
 * of a function shall specify the attribute if any declaration does).
 */
static void
test_noreturn_attr(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	int status;

	/* The attribute marks the function that was declared. */
	status = open_unit(&unit, "[[noreturn]] void die(void);\nvoid live(void);\n", FE_STD_C23, 0);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		CHECK_U64(unit.diag.warning_count, 0);
		symbol = fe_scope_lookup(&unit.ctx, "die");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 1);

		symbol = fe_scope_lookup(&unit.ctx, "live");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_noreturn, 0);

		fe_test_close(&unit);
	}

	/* A definition can carry it, and so can a declaration after the first one that has it. */
	check_ok("[[noreturn]] void f(void) { for (;;) ; }\n");
	check_ok("[[noreturn]] void f(void);\nvoid f(void);\n");
	check_ok("[[noreturn]] void f(void);\n[[noreturn]] void f(void);\n");
	check_ok("[[_Noreturn]] void f(void);\n");

	/* An object cannot be marked, and the attribute has no clause. */
	check_error("[[noreturn]] int v;\n");
	check_error("[[noreturn(1)]] void d(void);\n");
	check_error("[[noreturn]] typedef int T;\n");

	/* A declaration that adds the attribute after one without it is diagnosed, each time. */
	check_text("void f(void);\n[[noreturn]] void f(void);\n", 0, 1, "the first declaration of 'f' does not have the 'noreturn' attribute");
	check_case("void f(void);\n[[noreturn]] void f(void);\n[[noreturn]] void f(void);\n", FE_STD_C23, 0, 0, 2);

	/* The function specifier does not count as the standard attribute of the first declaration. */
	check_warning("_Noreturn void f(void);\n[[noreturn]] void f(void);\n");
}

/*
 * Checks the function type attributes.
 *
 * Expectations: [C23] 6.7.13.8.1p1 (unsequenced and reproducible appear in
 * the attribute specifier sequence of a function declarator or in the type of a
 * function, not on an entity), 6.7.13.8.3 EXAMPLE 1 and 2, 6.7.13.8.2 EXAMPLE 3
 * (the declarations written as in the standard), 6.7.13.2p2 for the places of
 * the other attributes.
 */
static void
test_function_type_attrs(void)
{
	/* The examples of the standard are well formed. */
	check_ok("bool tendency(signed char) [[unsequenced]];\n");
	check_ok("typedef struct toto toto;\ntoto const* toto_zero(void) [[unsequenced]];\n");
	check_ok("inline double distance (double const x[static 2]) [[reproducible]] { return x[0]; }\n");

	/* A function declarator with the attribute in a parameter's type. */
	check_ok("int apply(int (*p)(int) [[unsequenced]]);\n");

	/* The attribute is not for an entity, and not for a pointer, an array or an object. */
	check_error("[[unsequenced]] int a;\n");
	check_error("int h [[reproducible]];\n");
	check_error("int *[[unsequenced]] p;\n");
	check_error("int b[3] [[reproducible]];\n");

	/* The attribute has no clause. */
	check_error("int g(void) [[unsequenced(1)]];\n");

	/* Other attributes in these places: a prefixed one is ignored, deprecated is not for them. */
	check_ok("int * [[vendor::x]] q;\n");
	check_ok("int c[3] [[vendor::x]];\n");
	check_error("int *[[deprecated]] r;\n");
	check_error("int d[3] [[deprecated]];\n");

	/* A misplaced attribute is one error, and the declarator is still declared. */
	check_error("int d[3] [[deprecated]];\nint f(void) { return d[0]; }\n");
	check_error("int *[[deprecated]] p;\nint f(void) { return *p; }\n");
	check_error("int e(void) [[deprecated]];\n");
}

/*
 * Checks keywords in attribute tokens.
 *
 * Expectations: [C23] 6.7.13.2p1 (an attribute token is an identifier or a
 * prefix and an identifier; at this level a keyword is an identifier, as 6.4.2
 * says identifiers are the words after translation phase 7 that are not
 * keywords only where the grammar needs them).
 */
static void
test_attr_keyword_as_identifier(void)
{
	/* A keyword after a prefix is a vendor name. */
	check_ok("[[vendor::int(1)]] int a;\n");
	check_ok("[[vendor::if]] int b;\n");

	/* A keyword without a prefix is an unknown standard attribute. */
	check_text("[[int]] int a;\n", 0, 1, "unknown attribute 'int' ignored");
	check_text("[[bool]] int a;\n", 0, 1, "unknown attribute 'bool' ignored");

	/* _Noreturn is a keyword and the standard attribute at once. */
	check_ok("[[_Noreturn]] void f(void);\n");

	/* The words of the standard attributes are not reserved: they name objects. */
	check_ok("int deprecated;\nint f(void) { return deprecated; }\n");
	check_ok("int fallthrough;\nint maybe_unused;\nint nodiscard;\nint noreturn;\n");
}

/*
 * Checks the attribute syntax before C23, where it is an extension.
 *
 * Expectations: [C23] 6.7.13 (the syntax is new in C23; in the earlier
 * editions two brackets start no declaration, statement or label, so reading
 * them as attributes there changes no correct program).  The attributes mean
 * what they mean in C23.
 */
static void
test_attr_before_c23(void)
{
	static const enum fe_standard standards[] = { FE_STD_C89, FE_STD_C99, FE_STD_C11, FE_STD_C17 };
	struct fe_test_unit unit;
	enum fe_standard standard;
	size_t count;
	size_t index;
	int status;

	/* The same rules hold in every earlier edition. */
	count = sizeof(standards) / sizeof(standards[0]);
	for (index = 0; index < count; index++) {
		standard = standards[index];

		/* A declaration, a member, a tag, an enumeration constant, a parameter and a label take them. */
		check_case("[[deprecated]] int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("int f(void) { [[deprecated]] int a; return a; }\n", standard, 0, 0, 1);
		check_case("struct [[maybe_unused]] s { [[deprecated]] int a; int b; };\nint f(struct s *p) { return p->a + p->b; }\n", standard, 0, 0, 1);
		check_case("enum e { A [[deprecated]], B };\nint f(void) { return A + B; }\n", standard, 0, 0, 1);
		check_case("int f(int a [[maybe_unused]], [[maybe_unused]] int b) { return 0; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { [[maybe_unused]] l: x++; if (x) goto l; }\n", standard, 0, 0, 0);
		check_case("void f(int x) { l: [[maybe_unused]] int y; if (x) goto l; }\n", standard, 0, 0, 0);

		/* The checks of fallthrough are those of C23, and the prefix is told from the name by two colons. */
		check_case("void f(int x) { switch (x) { case 1: x++; [[fallthrough]]; case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: x++; [[__gnu__::__fallthrough__]]; case 2: x++; } }\n", standard, 0, 0, 0);
		check_case("void f(int x) { switch (x) { case 1: [[fallthrough]]; x++; case 2: ; } }\n", standard, 0, 1, 0);
		check_case("[[gnu::deprecated]] int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("[[vendor::x(1, (2), [3])]] int a;\n", standard, 0, 0, 0);
		check_case("[[vendor:x]] int a;\n", standard, 0, 1, 1);

		/* The colons one macro wrote next to each other are '::' wherever the macro is used. */
		check_case("#define U [[gnu::deprecated]]\nU int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("#define V(x) [[gnu::x]]\nV(deprecated) int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("#define S ::\n[[gnu S deprecated]] int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("#define P deprecated\n[[gnu::P]] int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);
		check_case("#define O(x) x\n#define N O([[gnu::deprecated]])\nN int a;\nint f(void) { return a; }\n", standard, 0, 0, 1);

		/* White space, a comment or a new line between the two colons keeps them two colons. */
		check_some_error("[[gnu : : deprecated]] int a;\n", standard);
		check_some_error("[[gnu:\n:deprecated]] int a;\n", standard);
		check_some_error("[[gnu:/**/:deprecated]] int a;\n", standard);
		check_some_error("#define C : :\n[[gnu C deprecated]] int a;\n", standard);

		/* -pedantic reports the syntax once. */
		check_case("[[maybe_unused]] static int a;\n[[maybe_unused]] static int b;\n", standard, FE_TEST_PEDANTIC, 0, 1);

		/* Two brackets in a subscript are no attribute, and a subscript in a subscript is not touched. */
		check_some_error("int a[1];\nint b = a[ [0] ];\n", standard);
		check_case("int a[2][2];\nint f(void) { return a[a[0][1]][0]; }\n", standard, 0, 0, 0);
	}

	/* C23 has the syntax, and the same rule for subscripts. */
	check_case("[[maybe_unused]] static int a;\n", FE_STD_C23, FE_TEST_PEDANTIC, 0, 0);
	check_some_error("int a[1];\nint b = a[ [0] ];\n", FE_STD_C23);
	check_case("int a[2][2];\nint f(void) { return a[a[0][1]][0]; }\n", FE_STD_C23, 0, 0, 0);

	/* The first part of a for statement is a declaration, which C90 does not have there. */
	check_case("void f(void) { for ([[maybe_unused]] int i = 0; i < 2; i++) ; }\n", FE_STD_C17, 0, 0, 0);
	check_some_error("void f(void) { for ([[maybe_unused]] int i = 0; i < 2; i++) ; }\n", FE_STD_C89);

	/* With -pedantic-errors the syntax is one error, and the declaration is still read. */
	status = open_unit(&unit, "[[maybe_unused]] int a;\nint f(void) { return a; }\n", FE_STD_C17, 0);
	if (status == 0) {
		unit.options.pedantic_errors = 1;
		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 1);
		fe_test_close(&unit);
	}
}

/*
 * Checks that the front end and the preprocessor know the same attributes.
 *
 * Expectations: [C23] 6.7.13.3p3 to 6.7.13.8.3 (each standard attribute makes
 * __has_c_attribute give 202311L), 6.7.13.1p3 (the __name__ spelling is the
 * same attribute).
 */
static void
test_attr_names_match_cpp(void)
{
	static const char *const known[] = {
		"deprecated", "fallthrough", "maybe_unused", "nodiscard",
		"noreturn", "_Noreturn", "reproducible", "unsequenced"
	};
	static const char *const unknown[] = {
		"frobnicate", "____", "Deprecated", "nodiscard_", "__nodiscard", "nodiscard__"
	};
	struct fe_test_unit unit;
	struct fe_attr_seq seq;
	const char *name;
	char source[160];
	char underscored[128];
	size_t index;
	int status;
	int pass;

	/* Every name the preprocessor accepts is a standard attribute of the front end, plain and underscored. */
	for (index = 0; index < sizeof(known) / sizeof(known[0]); index++) {
		/* The plain spelling first, then the underscored one. */
		for (pass = 0; pass < 2; pass++) {
			sprintf(underscored, "__%s__", known[index]);
			name = known[index];
			if (pass != 0)
				name = underscored;

			sprintf(source, "[[%s]]\n", name);
			status = open_unit(&unit, source, FE_STD_C23, 0);
			if (status != 0)
				continue;

			status = fe_attr_parse_sequence(&unit.ctx, &seq);
			CHECK_I64(status, 0);
			CHECK_U64(seq.count, 1);
			if (status == 0 && seq.count == 1)
				CHECK(seq.attrs[0].kind != FE_ATTR_UNKNOWN && seq.attrs[0].kind != FE_ATTR_PREFIXED);

			fe_test_close(&unit);
			CHECK_I64(pp_c_attribute_value(NULL, name, PP_STD_C23), 202311L);
		}
	}

	/* Every other name is unknown to both. */
	for (index = 0; index < sizeof(unknown) / sizeof(unknown[0]); index++) {
		sprintf(source, "[[%s]]\n", unknown[index]);
		status = open_unit(&unit, source, FE_STD_C23, 0);
		if (status != 0)
			continue;

		status = fe_attr_parse_sequence(&unit.ctx, &seq);
		CHECK_I64(status, 0);
		CHECK_U64(seq.count, 1);
		if (status == 0 && seq.count == 1)
			CHECK_I64(seq.attrs[0].kind, FE_ATTR_UNKNOWN);

		fe_test_close(&unit);
		CHECK_I64(pp_c_attribute_value(NULL, unknown[index], PP_STD_C23), 0);
	}

	/* A prefixed name is a prefixed attribute and not a standard one, and the preprocessor does not know it. */
	status = open_unit(&unit, "[[vendor::deprecated]]\n", FE_STD_C23, 0);
	if (status == 0) {
		status = fe_attr_parse_sequence(&unit.ctx, &seq);
		CHECK_I64(status, 0);
		CHECK_U64(seq.count, 1);
		if (status == 0 && seq.count == 1)
			CHECK_I64(seq.attrs[0].kind, FE_ATTR_PREFIXED);

		fe_test_close(&unit);
	}

	CHECK_I64(pp_c_attribute_value("vendor", "deprecated", PP_STD_C23), 0);
}

/*
 * Checks how a block item that starts with an attribute is told apart.
 *
 * Expectations: [C23] 6.8.1 and 6.8.3 (a block item is a declaration, an
 * unlabeled statement or a label), 6.7.13.2p1 (a declaration starts with an
 * attribute specifier sequence, an attribute declaration is a sequence and a
 * semicolon), 6.8.2 (a label may start with an attribute specifier sequence),
 * 6.8.4.1 (an expression statement may).
 */
static void
test_block_item_forms(void)
{
	/* A declaration. */
	check_ok("void f(void) { [[maybe_unused]] int a = 1; [[deprecated]] int b = 2; }\n");
	check_ok("void f(void) { [[maybe_unused]] static int a; }\n");

	/* An attribute declaration holds no declarator. */
	check_ok("void f(void) { [[vendor::x]]; }\n");
	check_ok("void f(int x) { switch (x) { case 1: [[fallthrough]]; case 2: ; } }\n");

	/* An expression statement and other statements take the attributes of the statement. */
	check_ok("void f(void) { int a; [[vendor::x]] a = 1; }\n");
	check_ok("void f(int a) { [[vendor::x]] if (a) a = 0; }\n");
	check_ok("void f(int a) { [[vendor::x]] { a = 0; } }\n");
	check_ok("void f(int a) { [[vendor::x]] while (a) a--; }\n");
	check_ok("int f(void) { [[vendor::x]] return 0; }\n");
	check_text("void f(int a) { [[frob]] a = 0; }\n", 0, 1, "unknown attribute 'frob' ignored");

	/* A standard attribute that is not for a statement is an error in each of those forms. */
	check_error("void f(int a) { [[deprecated]] a = 0; }\n");
	check_error("void f(int a) { [[nodiscard]] a = 0; }\n");
	check_error("void f(int a) { [[noreturn]] a = 0; }\n");

	/* A label: an identifier label, case and default. */
	check_ok("void f(int a) { [[maybe_unused]] l: a = 0; goto l; }\n");
	check_ok("void f(int a) { switch (a) { [[vendor::x]] case 1: a = 0; [[vendor::y]] default: a = 1; } }\n");
	check_error("void f(int a) { [[deprecated]] l: a = 0; goto l; }\n");

	/* The declaration, the statement and the label of one block, all with attributes. */
	check_ok("int f(int a) { [[maybe_unused]] int b = a; [[vendor::x]] b++; [[maybe_unused]] l: ; return b; }\n");

	/* A declaration that starts the first part of a for statement. */
	check_ok("void f(void) { for ([[maybe_unused]] int i = 0; i < 2; i++) ; }\n");
	check_error("void f(void) { for ([[nodiscard]] int i = 0; i < 2; i++) ; }\n");

	/* Attributes with no declarator, no statement and no label after them are errors. */
	check_error("void f(void) { [[maybe_unused]] int; }\n");
	check_text("void f(void) { [[maybe_unused]] int; }\n", 1, 0, "attributes at the start of a declaration need a declarator");
	check_text("[[deprecated]] struct S2 { int a; };\n", 1, 0, "attributes at the start of a declaration need a declarator");
	check_text("struct S3 { [[deprecated]] struct S4 { int a; }; int b; };\n", 1, 0, "need a declarator");
	check_ok("struct S5 { int a; };\nvoid f(void) { struct S5; int b; (void)b; }\n");
	check_some_error("void f(void) { [[vendor::x]] }\n", FE_STD_C23);
}

/*
 * One declaration with an attribute, the errors and the warnings it gives.
 */
struct place_case {
	const char *source;
	unsigned long errors;
	unsigned long warnings;
};

/*
 * section, weak, alias, packed, constructor, destructor and returns_twice on
 * every kind of declaration that may carry them.  Read-only.
 *
 * Expectations: GCC's diagnostics for each place (an error where the program
 * would not link or be placed as written, else a warning that the attribute
 * is ignored).  A block's extern declaration with section is accepted, as
 * clang accepts it.
 */
static const struct place_case place_cases[] = {
	{ "typedef int t __attribute__((section(\"s\"))); t v;", 1, 0 },
	{ "void f(int p __attribute__((section(\"s\")))) { (void)p; }", 1, 0 },
	{ "int f(void) { int l __attribute__((section(\"s\"))) = 1; return l; }", 1, 0 },
	{ "int f(void) { static int l __attribute__((section(\"s\"))) = 1; return l; }", 0, 0 },
	{ "int f(void) { extern int l __attribute__((section(\"s\"))); return l; }", 0, 0 },
	{ "struct s { int m __attribute__((section(\"s\"))); } v;", 1, 0 },
	{ "struct s { int m : 3 __attribute__((section(\"s\"))); } v;", 1, 0 },
	{ "struct __attribute__((section(\"s\"))) s { int m; } v;", 0, 1 },
	{ "struct s { int m; } __attribute__((section(\"s\"))) v;", 0, 1 },
	{ "enum __attribute__((section(\"s\"))) e { E1 } v;", 0, 1 },
	{ "enum e { E1 } __attribute__((section(\"s\")));", 0, 1 },
	{ "enum e { E1 __attribute__((section(\"s\"))) = 1 } v;", 1, 0 },
	{ "void f(void) { goto l; l: __attribute__((section(\"s\"))); }", 1, 0 },
	{ "int v __attribute__((section(\"s\"))) = 1; void f(void) __attribute__((section(\"t\")));", 0, 0 },

	{ "typedef int t __attribute__((weak)); t v;", 0, 1 },
	{ "void f(int p __attribute__((weak))) { (void)p; }", 0, 1 },
	{ "int f(void) { int l __attribute__((weak)) = 1; return l; }", 1, 0 },
	{ "int f(void) { static int l __attribute__((weak)) = 1; return l; }", 1, 0 },
	{ "static int v __attribute__((weak)) = 1; int *q = &v;", 1, 0 },
	{ "static void f(void) __attribute__((weak)); static void f(void) { } void (*q)(void) = f;", 1, 0 },
	{ "extern int v __attribute__((weak)); void f(void) __attribute__((weak)); int f2(void) { extern int l __attribute__((weak)); return l; }", 0, 0 },
	{ "struct s { int m __attribute__((weak)); } v;", 0, 1 },
	{ "struct __attribute__((weak)) s { int m; } v;", 0, 1 },
	{ "enum e { E1 } __attribute__((weak));", 0, 1 },
	{ "enum e { E1 __attribute__((weak)) = 1 } v;", 0, 1 },
	{ "void f(void) { goto l; l: __attribute__((weak)); }", 0, 1 },

	{ "typedef int t __attribute__((alias(\"x\"))); t v;", 0, 1 },
	{ "void f(int p __attribute__((alias(\"x\")))) { (void)p; }", 0, 1 },
	{ "int f(void) { int l __attribute__((alias(\"x\"))) = 1; return l; }", 1, 0 },
	{ "int f(void) { static int l __attribute__((alias(\"x\"))) = 1; return l; }", 1, 0 },
	{ "struct s { int m __attribute__((alias(\"x\"))); } v;", 0, 1 },
	{ "struct s { int m : 3 __attribute__((alias(\"x\"))); } v;", 0, 1 },
	{ "struct __attribute__((alias(\"x\"))) s { int m; } v;", 0, 1 },
	{ "enum __attribute__((alias(\"x\"))) e { E1 } v;", 0, 1 },
	{ "enum e { E1 __attribute__((alias(\"x\"))) = 1 } v;", 0, 1 },
	{ "void f(void) { goto l; l: __attribute__((alias(\"x\"))); }", 0, 1 },

	{ "typedef struct { char c; int i; } t __attribute__((packed)); t v;", 0, 1 },
	{ "typedef void t(void) __attribute__((packed)); t v;", 0, 1 },
	{ "void f(int p __attribute__((packed))) { (void)p; }", 0, 1 },
	{ "int f(void) { int l __attribute__((packed)) = 1; return l; }", 0, 1 },
	{ "int f(void) { static int l __attribute__((packed)) = 1; return l; }", 0, 1 },
	{ "int f(void) { extern int l __attribute__((packed)); return l; }", 0, 1 },
	{ "int f(void) { extern int l(void) __attribute__((packed)); return l(); }", 0, 1 },
	{ "struct s { char c; int m __attribute__((packed)); } v;", 0, 0 },
	{ "struct s { char c; int m : 3 __attribute__((packed)); } v;", 0, 0 },
	{ "struct __attribute__((packed)) s { char c; int m; } v;", 0, 0 },
	{ "enum __attribute__((packed)) e { E1 } v;", 0, 0 },
	{ "enum e { E1 __attribute__((packed)) = 1, E2 } v;", 0, 1 },
	{ "int v __attribute__((packed)) = 1;", 0, 1 },
	{ "static int v __attribute__((packed)) = 1; int *q = &v;", 0, 1 },
	{ "void f(void) __attribute__((packed));", 0, 1 },
	{ "static void f(void) __attribute__((packed)); void (*q)(void) = f; static void f(void) { }", 0, 1 },
	{ "void (*f)(void) __attribute__((packed));", 0, 1 },
	{ "int a[3] __attribute__((packed));", 0, 1 },
	{ "void f(void) { goto l; l: __attribute__((packed)); }", 0, 1 },

	{ "typedef int t __attribute__((constructor)); t v;", 0, 1 },
	{ "void f(int p __attribute__((constructor))) { (void)p; }", 0, 1 },
	{ "int f(void) { int l __attribute__((constructor)) = 1; return l; }", 0, 1 },
	{ "int f(void) { static int l __attribute__((constructor)) = 1; return l; }", 0, 1 },
	{ "int f(void) { extern int l __attribute__((constructor)); return l; }", 0, 1 },
	{ "int f(void) { extern int l(void) __attribute__((constructor)); return l(); }", 0, 0 },
	{ "struct s { int m __attribute__((constructor)); } v;", 0, 1 },
	{ "struct s { int m : 3 __attribute__((constructor)); } v;", 0, 1 },
	{ "struct __attribute__((constructor)) s { int m; } v;", 0, 1 },
	{ "struct s { int m; } __attribute__((constructor)) v;", 0, 1 },
	{ "enum __attribute__((constructor)) e { E1 } v;", 0, 1 },
	{ "enum e { E1 __attribute__((constructor)) = 1 } v;", 0, 1 },
	{ "int v __attribute__((constructor)) = 1;", 0, 1 },
	{ "void (*f)(void) __attribute__((constructor));", 0, 1 },
	{ "void f(void) __attribute__((constructor)); __attribute__((destructor)) void g(void) { }", 0, 0 },
	{ "void f(void) { goto l; l: __attribute__((constructor)); }", 0, 1 },
	{ "int v __attribute__((destructor)) = 1;", 0, 1 },

	{ "typedef int t __attribute__((returns_twice)); t v;", 0, 1 },
	{ "void f(int p __attribute__((returns_twice))) { (void)p; }", 0, 1 },
	{ "int v __attribute__((returns_twice));", 0, 1 },
	{ "void (*f)(void) __attribute__((returns_twice));", 0, 1 },
	{ "struct s { int m __attribute__((returns_twice)); } v;", 0, 1 },
	{ "int f(int *) __attribute__((returns_twice)); static int g(void) __attribute__((returns_twice));", 0, 0 },

	/* An enumeration takes no alignment; the warning is all it gets. */
	{ "enum __attribute__((aligned(16))) e { E1 } v; _Static_assert(_Alignof(enum e) == 4, \"\");", 0, 1 },
	{ "enum e { E1 } __attribute__((aligned(16))); _Static_assert(_Alignof(enum e) == 4, \"\");", 0, 1 },
	{ "enum __attribute__((aligned)) { E1 } v;", 0, 1 }
};

/* Checks what each attribute that only some declarations take gives on each of them. */
static void
test_attribute_places(void)
{
	size_t index;

	/* Reads each declaration on its own. */
	for (index = 0; index < sizeof(place_cases) / sizeof(place_cases[0]); index++)
		check_case(place_cases[index].source, FE_STD_C17, 0, place_cases[index].errors, place_cases[index].warnings);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_attr_syntax();
	test_attr_underscored();
	test_attr_unknown();
	test_deprecated();
	test_gnu_deprecated();
	test_nodiscard();
	test_maybe_unused();
	test_fallthrough();
	test_gnu_statement();
	test_attribute_statement_order();
	test_attribute_statement_value();
	test_assume();
	test_musttail();
	test_unsupported();
	test_unsupported_rows();
	test_unsupported_rows_complete();
	test_unsupported_prefixed();
	test_convention_on_type();
	test_convention_prefixed();
	test_gnu_inline();
	test_target_strings();
	test_target_pragmas();
	test_target_without_registers();
	test_target_static();
	test_extension_before_attributes();
	test_noreturn_attr();
	test_function_type_attrs();
	test_attr_keyword_as_identifier();
	test_attr_before_c23();
	test_attr_names_match_cpp();
	test_block_item_forms();
	test_attribute_places();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_attr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
