/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of value bit-width analysis (cg_width).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* Parses IR text and returns the function named name. */
static struct ir_func *
parse_function(
	struct ir_module *module,
	struct zc_diag *diag,
	const char *const *lines,
	const char *name)
{
	struct zc_buf text;
	uint32_t symbol;
	size_t index;
	int status;

	/* Joins the lines into one buffer. */
	zc_buf_init(&text);
	for (index = 0;
	     lines[index] != NULL;
	     index++) {
		zc_buf_puts(&text, lines[index]);
		zc_buf_putc(&text, '\n');
	}

	/* Parses the IR module. */
	zc_diag_init(diag, "test_cg_width", NULL);
	ir_module_init(module, &zc_target_arm64, diag);
	status = ir_parse((const char *)text.data, text.length, "case.ir", module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status != 0)
		return NULL;

	/* Finds the named function. */
	symbol = ir_symbol_find(module, name);
	CHECK(symbol != IR_NONE);
	if (symbol == IR_NONE)
		return NULL;

	return ir_symbol_at(module, symbol)->func;
}

/* Checks every row of the width rules table. */
static void
test_width_table_rows(void)
{
	static const char *const ir[] = {
		"func $f global (i32 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = const.i32 255",
		"  v4 = const.i32 -1",
		"  v5 = const.i64 4095",
		"  v6 = const.i64 -1",
		"  v7 = load.i8 [v2] align 1",
		"  v8 = load.i16 [v2] align 2",
		"  v9 = load.i32 [v2] align 4",
		"  v10 = icmp.slt.i32 v1, 10",
		"  v11 = zext.i64.i32 v1",
		"  v12 = zext.i64.i8 v7",
		"  v13 = trunc.i8.i32 v10",
		"  v14 = sext.i64.i8 v7",
		"  v15 = sext.i32.i8 v13",
		"  v16 = trunc.i8.i64 v12",
		"  v17 = copy.i8 v16",
		"  v18 = and.i64 v2, 63",
		"  v19 = lshr.i32 v1, 24",
		"  v20 = lshr.i64 v18, 2",
		"  v21 = udiv.i32 v1, 3",
		"  v22 = urem.i32 v1, 5",
		"  v23 = add.i32 v1, 1",
		"  v24 = add.i8 v7, 1",
		"  v25 = add.i64 v2, 1",
		"  v26 = call.i32 $g ()",
		"  v27 = sext.i64.i8 v13",
		"  ret v5",
		"}",
		"func $g global () -> i32 {",
		"b0:",
		"  ret 0",
		"}",
		NULL
	};
	struct cg_width_rules a64_rules;
	struct cg_width_rules x64_rules;
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	unsigned char *w;

	a64_rules.load_bits_8 = 8;
	a64_rules.load_bits_16 = 16;
	a64_rules.load_bits_32 = 32;
	a64_rules.narrow_bits = 32;
	a64_rules.subword_bits = 32;

	x64_rules.load_bits_8 = 8;
	x64_rules.load_bits_16 = 16;
	x64_rules.load_bits_32 = 32;
	x64_rules.narrow_bits = 32;
	x64_rules.subword_bits = 64;

	func = parse_function(&module, &diag, ir, "f");
	CHECK(func != NULL);
	if (func != NULL) {
		func->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;

		/* Arm64 rules: subword arithmetic clears the upper 32 bits. */
		w = cg_width_compute(func, &a64_rules);
		CHECK_U64(w[1], 64);
		CHECK_U64(w[2], 64);
		CHECK_U64(w[3], 8);
		CHECK_U64(w[4], 32);
		CHECK_U64(w[5], 12);
		CHECK_U64(w[6], 64);
		CHECK_U64(w[7], 8);
		CHECK_U64(w[8], 16);
		CHECK_U64(w[9], 32);
		CHECK_U64(w[10], 1);
		CHECK_U64(w[11], 32);
		CHECK_U64(w[12], 8);
		CHECK_U64(w[13], 1);
		CHECK_U64(w[14], 64);
		CHECK_U64(w[15], 1);
		CHECK_U64(w[16], 8);
		CHECK_U64(w[17], 8);
		CHECK_U64(w[18], 6);
		CHECK_U64(w[19], 8);
		CHECK_U64(w[20], 4);
		CHECK_U64(w[21], 32);
		CHECK_U64(w[22], 32);
		CHECK_U64(w[23], 32);
		CHECK_U64(w[24], 32);
		CHECK_U64(w[25], 64);
		CHECK_U64(w[26], 64);
		CHECK_U64(w[27], 1);
		free(w);

		/* X86_64 rules: subword arithmetic leaves upper bits untouched. */
		w = cg_width_compute(func, &x64_rules);
		CHECK_U64(w[24], 64);
		CHECK_U64(w[16], 8);
		CHECK_U64(w[17], 8);
		free(w);
	}

	ir_module_free(&module);
}

/* Checks loop widening and multi-definition registers. */
static void
test_width_loop_and_multi_def(void)
{
	static const char *const ir[] = {
		"func $f global (i64 v1, i32 v2) -> i64 {",
		"b0:",
		"  v3 = copy.i64 1",
		"  v4 = and.i32 v2, 15",
		"  v4 = add.i32 v2, 1",
		"  br b1",
		"b1:",
		"  v5 = copy.i64 v3",
		"  v8 = trunc.i16.i64 v5",
		"  v6 = zext.i64.i16 v8",
		"  v7 = icmp.slt.i32 v2, 0",
		"  cbr v7, b2, b3",
		"b2:",
		"  v3 = and.i64 v1, 65535",
		"  br b1",
		"b3:",
		"  ret v6",
		"}",
		NULL
	};
	struct cg_width_rules rules;
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	unsigned char *w;

	rules.load_bits_8 = 8;
	rules.load_bits_16 = 16;
	rules.load_bits_32 = 32;
	rules.narrow_bits = 32;
	rules.subword_bits = 32;

	func = parse_function(&module, &diag, ir, "f");
	CHECK(func != NULL);
	if (func != NULL) {
		func->passes = IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND;
		w = cg_width_compute(func, &rules);
		/* v3 rises from 1 on entry to 16 inside the loop; v4 takes max(4, 32) = 32. */
		CHECK_U64(w[3], 16);
		CHECK_U64(w[4], 32);
		CHECK_U64(w[5], 16);
		CHECK_U64(w[6], 16);
		free(w);
	}

	ir_module_free(&module);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	test_width_table_rows();
	test_width_loop_and_multi_def();

	status = check_report("test_cg_width");
	return status;
}
