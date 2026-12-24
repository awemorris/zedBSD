/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of whole-module code generation with the test machine.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/*
 * Reads a file of tests/cg into contents; the directory is found from the
 * path of this source file.
 */
static int
read_sample(
	const char *name,
	struct zc_buf *contents)
{
	char *directory;
	char *relative;
	char *path;
	int error;

	/* The sample files sit next to the directory of this source file. */
	directory = zc_path_dirname(__FILE__);
	relative = zc_path_join(directory, "../cg");
	path = zc_path_join(relative, name);
	error = zc_file_read(path, contents);
	if (error != 0)
		printf("cannot read %s\n", path);

	free(directory);
	free(relative);
	free(path);

	/* Reports whether the file was read. */
	return error;
}

/*
 * Parses module text and compiles it with the test machine into out; returns
 * the status of the compilation, or -2 when the text does not parse.
 */
static int
compile_text_with_features(
	const char *const *lines,
	const struct zc_target *target,
	unsigned features,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	struct ir_module module;
	struct zc_buf text;
	size_t line_number;
	int status;

	/* Joins the lines into one text, each line ended by a newline. */
	zc_buf_init(&text);
	for (line_number = 0;
	     lines[line_number] != NULL;
	     line_number++) {
		zc_buf_puts(&text, lines[line_number]);
		zc_buf_putc(&text, '\n');
	}

	/* Parses the text into a module of the target; the test machine is built on x86_64, and only the checks before the lowering read the module's target. */
	ir_module_init(&module, target, diag);
	status = ir_parse((const char *)text.data, text.length, "main.ir", &module);
	zc_buf_free(&text);
	if (status != 0) {
		ir_module_free(&module);
		return -2;
	}

	/* Compiles it with the test machine. */
	module.features |= features;
	status = cg_compile_with(&module, &cg_fake_ops, 0, out, diag);
	ir_module_free(&module);

	/* Succeeded or not: the status of the compilation. */
	return status;
}

/* Compiles module text with the features the target starts with. */
static int
compile_text(
	const char *const *lines,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	int status;

	status = compile_text_with_features(lines, &zc_target_x86_64, 0, out, diag);
	return status;
}

/* Tells whether the text has a line that is exactly line. */
static int
has_line(
	const struct zc_buf *text,
	const char *line)
{
	const char *start;
	const char *end;
	const char *newline;
	size_t line_length;
	size_t length;

	/* An empty text has no line, and its buffer may not be there at all. */
	if (text->length == 0)
		return 0;

	/* Looks at each line of the text. */
	line_length = strlen(line);
	start = (const char *)text->data;
	end = start + text->length;
	while (start < end) {
		newline = memchr(start, '\n', (size_t)(end - start));
		if (newline == NULL)
			length = (size_t)(end - start);
		else
			length = (size_t)(newline - start);

		if (length == line_length && memcmp(start, line, length) == 0)
			return 1;

		if (newline == NULL)
			break;

		start = newline + 1;
	}

	/* Succeeded: no such line. */
	return 0;
}

/* Checks discardable only when referenced. */
static void
test_discardable_only_when_referenced(void)
{
	static const char *const lines[] = {
		"func $unused local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $used local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $chain2 local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $chain1 local discardable () -> void {",
		"b0:",
		"  call.void $chain2()",
		"  ret",
		"}",
		"func $orphan_callee local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $orphan_caller local discardable () -> void {",
		"b0:",
		"  call.void $orphan_callee()",
		"  ret",
		"}",
		"object $dead_object size 4 align 4 local discardable zero",
		"object $live_object size 4 align 4 local discardable {",
		"  bytes 01 00 00 00",
		"}",
		"func $by_pointer local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"object $table size 16 align 8 global {",
		"  ptr $live_object+0",
		"  ptr $by_pointer+0",
		"}",
		"func $main global () -> void {",
		"b0:",
		"  call.void $used()",
		"  call.void $chain1()",
		"  ret",
		"}",
		NULL
	};	struct zc_diag diag;
	struct zc_buf out;
	int status;

	/* The functions and objects that something written refers to are written, through calls, through a chain of discardable functions and through the pointer words of an object; the others are not. */
	zc_diag_init(&diag, "test_cg_main", stderr);
	zc_buf_init(&out);
	status = compile_text(lines, &out, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	CHECK(has_line(&out, "main:"));
	CHECK(has_line(&out, "used:"));
	CHECK(has_line(&out, "chain1:"));
	CHECK(has_line(&out, "chain2:"));
	CHECK(has_line(&out, "live_object:"));
	CHECK(has_line(&out, "by_pointer:"));
	CHECK(has_line(&out, "table:"));
	CHECK(!has_line(&out, "unused:"));
	CHECK(!has_line(&out, "orphan_caller:"));
	CHECK(!has_line(&out, "orphan_callee:"));
	CHECK(!has_line(&out, "dead_object:"));

	/* What is written is in the order of the symbols, and an internal symbol has no .globl line. */
	CHECK(!has_line(&out, "\t.globl used"));
	CHECK(has_line(&out, "\t.globl main"));
	CHECK(has_line(&out, "\t.globl table"));
	zc_buf_free(&out);
}

/* Checks discardable ignored for external. */
static void
test_discardable_ignored_for_external(void)
{
	static const char *const lines[] = {
		"declare func $weak_import weak",
		"func $exported global discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		"object $exported_object size 4 align 4 global discardable zero",
		"func $kept local discardable keep () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $dropped local discardable () -> void {",
		"b0:",
		"  ret",
		"}",
		NULL
	};	struct zc_diag diag;
	struct zc_buf out;
	int status;

	/* A discardable mark means nothing for a symbol of external linkage, so it is written although nothing refers to it; a local one that the program asked to keep is written too, and a plain local one is not. */
	zc_diag_init(&diag, "test_cg_main", stderr);
	zc_buf_init(&out);
	status = compile_text(lines, &out, &diag);
	CHECK_I64(status, 0);
	CHECK(has_line(&out, "exported:"));
	CHECK(has_line(&out, "exported_object:"));
	CHECK(has_line(&out, "kept:"));
	CHECK(!has_line(&out, "dropped:"));

	/* The runtime functions the module starts with are undefined and discardable and write nothing, while an undefined weak symbol writes its .weak line. */
	CHECK(!has_line(&out, "memcpy:"));
	CHECK(!has_line(&out, "\t.globl memcpy"));
	CHECK(has_line(&out, "\t.weak weak_import"));
	zc_buf_free(&out);
}

/* Checks compile with fake. */
static void
test_compile_with_fake(void)
{
	struct zc_buf source;
	struct zc_buf expected;
	struct zc_buf out;
	struct zc_diag diag;
	struct ir_module module;
	size_t common;
	int status;

	/* The module of tests/cg/fake-basic.ir: an object, a call to out, a call that crosses a loop, a slot, a loop and two calls. */
	zc_buf_init(&source);
	zc_buf_init(&expected);
	zc_buf_init(&out);
	CHECK_I64(read_sample("fake-basic.ir", &source), 0);
	CHECK_I64(read_sample("fake-basic.s", &expected), 0);
	zc_diag_init(&diag, "test_cg_main", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	status = ir_parse((const char *)source.data, source.length, "fake-basic.ir", &module);
	CHECK_I64(status, 0);
	status = ir_verify(&module, &diag);
	CHECK_I64(status, 0);

	/* Compiles with allocation and hints off and then on: the text is the hand-written one in both. */
	status = cg_compile_with(&module, &cg_fake_ops, 0, &out, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, expected.length);
	common = out.length;
	if (expected.length < common)
		common = expected.length;

	if (common > 0)
		CHECK_MEM(out.data, expected.data, common);

	zc_buf_reset(&out);
	status = cg_compile_with(&module, &cg_fake_ops, 1, &out, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, expected.length);
	common = out.length;
	if (expected.length < common)
		common = expected.length;

	if (common > 0)
		CHECK_MEM(out.data, expected.data, common);

	/* Compiling again appends to what is there. */
	status = cg_compile_with(&module, &cg_fake_ops, 1, &out, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(out.length, 2 * expected.length);
	CHECK_U64(diag.error_count, 0);
	ir_module_free(&module);
	zc_buf_free(&source);
	zc_buf_free(&expected);
	zc_buf_free(&out);
}

/* Checks compile reports errors. */
static void
test_compile_reports_errors(void)
{
	static const char *const lines[] = {
		"func $bad global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = sdiv.i64 v1, 3",
		"  ret v2",
		"}",
		"func $good global () -> void {",
		"b0:",
		"  ret",
		"}",
		"func $also_bad global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = udiv.i64 v1, 3",
		"  ret v2",
		"}",
		NULL
	};	struct zc_diag diag;
	struct zc_buf out;
	int status;

	/* A function the machine cannot take is reported, and the compilation goes on with the others, so one run reports every faulty function; the function that failed writes nothing. */
	zc_diag_init(&diag, "test_cg_main", NULL);
	diag.stream = tmpfile();
	zc_buf_init(&out);
	status = compile_text(lines, &out, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 2);
	CHECK(has_line(&out, "good:"));
	CHECK(!has_line(&out, "bad:"));
	CHECK(!has_line(&out, "also_bad:"));
	fclose(diag.stream);
	zc_buf_free(&out);
}

/* Checks that a function with a floating-point value is refused when no floating-point register is allowed, and an integer function is not. */
static void
test_general_regs_only(void)
{
	static const char *const float_lines[] = {
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  v2 = fadd.f64 v1, v1",
		"  ret v2",
		"}",
		NULL
	};
	static const char *const local_lines[] = {
		"func $g global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = sitofp.f64.i64 v1",
		"  v3 = fptosi.i64.f64 v2",
		"  ret v3",
		"}",
		NULL
	};
	static const char *const integer_lines[] = {
		"func $h global (i64 v1) -> i64 {",
		"b0:",
		"  v2 = add.i64 v1, v1",
		"  ret v2",
		"}",
		NULL
	};
	struct zc_diag diag;
	struct zc_buf out;
	int status;

	/* A floating-point parameter and result: refused, and the function writes nothing. */
	zc_diag_init(&diag, "test_cg_main", NULL);
	diag.stream = tmpfile();
	zc_buf_init(&out);
	status = compile_text_with_features(float_lines, &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY, &out, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	CHECK(!has_line(&out, "f:"));
	fclose(diag.stream);
	zc_buf_free(&out);

	/* A floating-point value that only lives inside the function: refused as well. */
	zc_diag_init(&diag, "test_cg_main", NULL);
	diag.stream = tmpfile();
	zc_buf_init(&out);
	status = compile_text_with_features(local_lines, &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY, &out, &diag);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	fclose(diag.stream);
	zc_buf_free(&out);

	/* An integer function compiles under the restriction. */
	zc_diag_init(&diag, "test_cg_main", NULL);
	diag.stream = tmpfile();
	zc_buf_init(&out);
	status = compile_text_with_features(integer_lines, &zc_target_x86_64, ZC_FEAT_GENERAL_REGS_ONLY, &out, &diag);
	CHECK_I64(status, 0);
	CHECK(has_line(&out, "h:"));
	fclose(diag.stream);
	zc_buf_free(&out);
}

/*
 * Tells whether compiling lines for target under -mgeneral-regs-only reports
 * the restriction: 1 or 0.  The test machine takes no aggregate, so a module
 * that passes the check fails later with another message.
 */
static int
general_regs_refused(
	const char *const *lines,
	const struct zc_target *target)
{
	struct zc_diag diag;
	struct zc_buf out;
	char line[512];
	int refused;

	zc_diag_init(&diag, "test_cg_main", NULL);
	diag.stream = tmpfile();
	zc_buf_init(&out);
	(void)compile_text_with_features(lines, target, ZC_FEAT_GENERAL_REGS_ONLY, &out, &diag);
	refused = 0;
	rewind(diag.stream);
	while (fgets(line, (int)sizeof(line), diag.stream) != NULL) {
		if (strstr(line, "-mgeneral-regs-only") != NULL)
			refused = 1;
	}
	fclose(diag.stream);
	zc_buf_free(&out);
	return refused;
}

/* Checks that an aggregate under -mgeneral-regs-only is refused only when the calling convention puts it in a floating-point register. */
static void
test_general_regs_only_aggregates(void)
{
	static const char *const sse_call[] = {
		"agg A0 size 12 align 4 leaves 0:f32 4:f32 8:i32",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const sse_call_ms[] = {
		"agg A0 size 8 align 4 leaves 0:f32 4:f32",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 8 align 4 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1) msabi",
		"  ret",
		"}",
		NULL
	};
	static const char *const union_call[] = {
		"agg A0 size 8 align 8 union leaves 0:f64 0:i64",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const hfa_call[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const x87_param[] = {
		"agg A0 size 16 align 16 leaves 0:f80",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 16 align 16 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const x87_result[] = {
		"agg A0 size 16 align 16 leaves 0:f80",
		"func $f global () -> blk A0 {",
		"  slot s0 size 16 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const float_param[] = {
		"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:f32",
		"func $f global (blk A0 s0) -> void {",
		"  slot s0 size 12 align 4 taken",
		"b0:",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_result[] = {
		"agg A0 size 64 align 8 leaves 0:i64 8:i64 16:i64 24:i64 32:i64 40:i64 48:i64 56:f64",
		"func $f global () -> blk A0 {",
		"  slot s0 size 64 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  ret v1",
		"}",
		NULL
	};
	static const char *const complex_call[] = {
		"agg A0 size 16 align 8 complex leaves 0:f64 8:f64",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_vaarg[] = {
		"agg A0 size 16 align 8 leaves 0:f64 8:f64",
		"func $f global () -> void {",
		"  slot s0 size 8 align 8 taken",
		"  slot s1 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  v2 = slotaddr s1",
		"  vaarg.blk A0 [v1], [v2]",
		"  ret",
		"}",
		NULL
	};
	static const char *const integer_call[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:i32 12:i32",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};
	static const char *const long_double_call[] = {
		"agg A0 size 16 align 16 leaves 0:f128",
		"declare func $g",
		"func $f global () -> void {",
		"  slot s0 size 16 align 16 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  call.void $g(blk A0 v1)",
		"  ret",
		"}",
		NULL
	};

	/* x86_64: an SSE eightbyte is refused, but not in the Microsoft convention, nor an INTEGER union, nor a long double argument. */
	CHECK(general_regs_refused(sse_call, &zc_target_x86_64));
	CHECK(!general_regs_refused(sse_call_ms, &zc_target_x86_64));
	CHECK(!general_regs_refused(union_call, &zc_target_x86_64));
	CHECK(general_regs_refused(hfa_call, &zc_target_x86_64));
	CHECK(!general_regs_refused(x87_param, &zc_target_x86_64));
	CHECK(general_regs_refused(x87_result, &zc_target_x86_64));

	/* arm64: only a homogeneous floating-point aggregate is refused. */
	CHECK(!general_regs_refused(sse_call, &zc_target_arm64));
	CHECK(!general_regs_refused(union_call, &zc_target_arm64));
	CHECK(general_regs_refused(hfa_call, &zc_target_arm64));

	/* i386: no aggregate travels in a floating-point register. */
	CHECK(!general_regs_refused(sse_call, &zc_target_i386));
	CHECK(!general_regs_refused(hfa_call, &zc_target_i386));

	/* riscv64: a float or double member at any place is refused, passed, returned or taken by va_arg; integers and long double are not. */
	CHECK(general_regs_refused(sse_call, &zc_target_riscv64));
	CHECK(general_regs_refused(union_call, &zc_target_riscv64));
	CHECK(general_regs_refused(hfa_call, &zc_target_riscv64));
	CHECK(general_regs_refused(float_param, &zc_target_riscv64));
	CHECK(general_regs_refused(double_result, &zc_target_riscv64));
	CHECK(general_regs_refused(complex_call, &zc_target_riscv64));
	CHECK(general_regs_refused(double_vaarg, &zc_target_riscv64));
	CHECK(!general_regs_refused(integer_call, &zc_target_riscv64));
	CHECK(!general_regs_refused(long_double_call, &zc_target_riscv64));
}

/* Checks that an asm under -mgeneral-regs-only is refused when an operand or a clobber is a floating-point or vector register. */
static void
test_general_regs_only_asm(void)
{
	static const char *const xmm_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"xorps %%xmm6, %%xmm6\" () clobber(\"xmm6\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const v_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"fmov d8, xzr\" () clobber(\"v8\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const float_output[] = {
		"func $f global () -> void {",
		"  slot s0 size 8 align 8 taken",
		"b0:",
		"  v1 = slotaddr s0",
		"  asm \"T\" (out x.f64 [v1]) !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const general_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"T\" () clobber(\"rbx\", \"r12\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const ft_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"T\" () clobber(\"ft0\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const fs_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"T\" () clobber(\"fs11\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const fa_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"T\" () clobber(\"fa7\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const riscv_general_clobber[] = {
		"func $f global () -> void {",
		"b0:",
		"  asm \"T\" () clobber(\"t0\", \"s1\", \"fp\") !volatile",
		"  ret",
		"}",
		NULL
	};
	static const char *const double_value[] = {
		"func $f global (f64 v1) -> f64 {",
		"b0:",
		"  ret v1",
		"}",
		NULL
	};

	/* x86_64: an xmm clobber and an operand of the letter x are refused, a general clobber is not. */
	CHECK(general_regs_refused(xmm_clobber, &zc_target_x86_64));
	CHECK(general_regs_refused(float_output, &zc_target_x86_64));
	CHECK(!general_regs_refused(general_clobber, &zc_target_x86_64));

	/* arm64: a v clobber is refused. */
	CHECK(general_regs_refused(v_clobber, &zc_target_arm64));

	/* riscv64: a floating-point register clobber, by either name, and a double are refused; a general clobber is not. */
	CHECK(general_regs_refused(ft_clobber, &zc_target_riscv64));
	CHECK(general_regs_refused(fs_clobber, &zc_target_riscv64));
	CHECK(general_regs_refused(fa_clobber, &zc_target_riscv64));
	CHECK(general_regs_refused(double_value, &zc_target_riscv64));
	CHECK(!general_regs_refused(riscv_general_clobber, &zc_target_riscv64));
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_discardable_only_when_referenced();
	test_discardable_ignored_for_external();
	test_compile_with_fake();
	test_compile_reports_errors();
	test_general_regs_only();
	test_general_regs_only_aggregates();
	test_general_regs_only_asm();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_main");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
