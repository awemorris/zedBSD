/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constant address offset folding (ir_fold_offsets).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Parses an IR module for target, runs ir_fold_offsets on $f when pass_on is nonzero, and verifies the resulting IR. */
static void
run_fold_case(
	const struct zc_target *target,
	const char *text,
	int pass_on,
	struct ir_module *module,
	struct zc_diag *diag,
	FILE *log,
	struct ir_func **out_func,
	unsigned *out_changed)
{
	uint32_t sym;
	struct ir_func *func;
	int status;

	zc_diag_init(diag, "test_ir_address", log);
	ir_module_init(module, target, diag);

	status = ir_parse(text, strlen(text), "test_ir_address.ir", module);
	CHECK_I64(status, 0);

	sym = ir_symbol_find(module, "f");
	CHECK(sym != IR_NONE);
	func = ir_symbol_at(module, sym)->func;
	CHECK(func != NULL);

	if (pass_on)
		func->passes |= IR_PASS_ADDRESS;

	*out_changed = ir_fold_offsets(module, func);
	status = ir_verify(module, diag);
	CHECK_I64(status, 0);

	*out_func = func;
}

/* Releases resources allocated for one case. */
static void
end_fold_case(
	struct ir_module *module,
	FILE *log)
{
	ir_module_free(module);
	fclose(log);
}

/* Verifies that IR_PASS_ADDRESS disabled leaves instructions untouched. */
static void
test_pass_gate(void)
{
	static const char text[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_inst *load_inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, text, 0, &module, &diag, log, &func, &changed);

	CHECK_U64(changed, 0);
	CHECK_U64(ir_inst_count(ir_block_at(func, 0)), 3);
	load_inst = ir_inst_at(ir_block_at(func, 0), 1);
	CHECK_U64(load_inst->a[0].u.vreg, 2);
	CHECK_I64(load_inst->offset, 0);

	end_fold_case(&module, log);
}

/* Verifies chained 64-bit additions and folding into load and store offsets. */
static void
test_chain_and_dead_code(void)
{
	static const char text[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  v3 = add.i64 v2, 16\n"
	    "  v4 = load.i32 [v3+0] align 4\n"
	    "  store.i32 [v3+4], v4 align 4\n"
	    "  ret v4\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_block *b0;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, text, 1, &module, &diag, log, &func, &changed);

	/* Both additions are dead after folding into load [v1+32] and store [v1+36]. */
	CHECK(changed >= 3);
	b0 = ir_block_at(func, 0);
	CHECK_U64(ir_inst_count(b0), 3);

	inst = ir_inst_at(b0, 0);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 32);

	inst = ir_inst_at(b0, 1);
	CHECK_U64(inst->op, IR_STORE);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 36);

	end_fold_case(&module, log);
}

/* Verifies that a live chained add keeps its rewritten base and combined constant when still used. */
static void
test_chain_still_used(void)
{
	static const char text[] =
	    "func $f global (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 12\n"
	    "  v3 = add.i64 v2, 20\n"
	    "  v4 = load.i32 [v3+4] align 4\n"
	    "  v5 = sext.i64.i32 v4\n"
	    "  v6 = add.i64 v3, v5\n"
	    "  ret v6\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_block *b0;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, text, 1, &module, &diag, log, &func, &changed);

	/* v2 dies, v3 becomes add.i64 v1, 32, and load becomes [v1+36]. */
	b0 = ir_block_at(func, 0);
	CHECK_U64(ir_inst_count(b0), 5);

	inst = ir_inst_at(b0, 0);
	CHECK_U64(inst->op, IR_ADD);
	CHECK_U64(inst->result, 3);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_U64(inst->a[1].u.imm, 32);

	inst = ir_inst_at(b0, 1);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 36);

	end_fold_case(&module, log);
}

/* Verifies redefinition handling for result, base, self-updates, and post-use overwrites. */
static void
test_redefinitions(void)
{
	static const char result_redef[] =
	    "func $f global (i64 v1, i64 v9) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  v2 = copy.i64 v9\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n";
	static const char base_redef[] =
	    "func $f global (i64 v1, i64 v9) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  v1 = copy.i64 v9\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n";
	static const char self_add_fresh[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v1 = add.i64 v1, 16\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n";
	static const char self_add_chained[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 8\n"
	    "  v2 = add.i64 v2, 8\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n";
	static const char load_overwrites_base[] =
	    "func $f global (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  v1 = load.i64 [v2+0] align 8\n"
	    "  v3 = load.i64 [v2+8] align 8\n"
	    "  v4 = add.i64 v1, v3\n"
	    "  ret v4\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_block *b0;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	/* Result overwritten before use. */
	log = tmpfile();
	run_fold_case(&zc_target_x86_64, result_redef, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 2);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64(inst->offset, 0);
	end_fold_case(&module, log);

	/* Base overwritten before use. */
	log = tmpfile();
	run_fold_case(&zc_target_x86_64, base_redef, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 2);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64(inst->offset, 0);
	end_fold_case(&module, log);

	/* Self-referential add without prior entry does not record a self entry. */
	log = tmpfile();
	run_fold_case(&zc_target_x86_64, self_add_fresh, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 1);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 0);
	end_fold_case(&module, log);

	/* Self-referential add with prior valid entry folds to underlying base. */
	log = tmpfile();
	run_fold_case(&zc_target_x86_64, self_add_chained, 1, &module, &diag, log, &func, &changed);
	CHECK(changed >= 2);
	b0 = ir_block_at(func, 0);
	CHECK_U64(ir_inst_count(b0), 2);
	inst = ir_inst_at(b0, 0);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 16);
	end_fold_case(&module, log);

	/* First load reads [v1+16] and writes v1; second load must stay on v2. */
	log = tmpfile();
	run_fold_case(&zc_target_x86_64, load_overwrites_base, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 1);
	b0 = ir_block_at(func, 0);
	inst = ir_inst_at(b0, 1);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 16);
	inst = ir_inst_at(b0, 2);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64(inst->offset, 8);
	end_fold_case(&module, log);
}

/* Verifies that derivations do not cross basic block boundaries. */
static void
test_cross_block(void)
{
	static const char text[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 16\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, text, 1, &module, &diag, log, &func, &changed);

	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 1), 0);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64(inst->offset, 0);

	end_fold_case(&module, log);
}

/* Checks whether a single load offset folds on target. */
static void
check_single_offset(
	const struct zc_target *target,
	const char *type_name,
	int64_t add_imm,
	int64_t load_off,
	unsigned align,
	int expect_fold)
{
	char text[256];
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_block *b0;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;
	unsigned eff_align;

	eff_align = align;
	if (eff_align == 0)
		eff_align = (strcmp(type_name, "i64") == 0) ? 8U : 4U;

	sprintf(text,
		"func $f global (i64 v1) -> %s {\n"
		"b0:\n"
		"  v2 = add.i64 v1, %ld\n"
		"  v3 = load.%s [v2%+ld] align %u\n"
		"  ret v3\n"
		"}\n",
		type_name,
		(long)add_imm,
		type_name,
		(long)load_off,
		eff_align);

	log = tmpfile();
	run_fold_case(target, text, 1, &module, &diag, log, &func, &changed);

	b0 = ir_block_at(func, 0);
	if (expect_fold) {
		CHECK_U64(changed, 1);
		CHECK_U64(ir_inst_count(b0), 2);
		inst = ir_inst_at(b0, 0);
		CHECK_U64(inst->a[0].u.vreg, 1);
		CHECK_I64(inst->offset, add_imm + load_off);
	} else {
		CHECK_U64(changed, 0);
		CHECK_U64(ir_inst_count(b0), 3);
		inst = ir_inst_at(b0, 1);
		CHECK_U64(inst->a[0].u.vreg, 2);
		CHECK_I64(inst->offset, load_off);
	}

	end_fold_case(&module, log);
}

/* Verifies target displacement range boundaries, unaligned riscv64 accesses, and arm64 scaling rules. */
static void
test_target_ranges(void)
{
	/* x86_64: signed 32-bit [-2^31, 2^31 - 1]. */
	check_single_offset(&zc_target_x86_64, "i32", 2147483640, 7, 0, 1);
	check_single_offset(&zc_target_x86_64, "i32", 2147483640, 8, 0, 0);
	check_single_offset(&zc_target_x86_64, "i32", -2147483640, -8, 0, 1);
	check_single_offset(&zc_target_x86_64, "i32", -2147483640, -9, 0, 0);

	/* arm64: unscaled [-256, 255] or non-negative multiple of size up to 4095 * size. */
	check_single_offset(&zc_target_arm64, "i32", -256, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i32", -257, 0, 0, 0);
	check_single_offset(&zc_target_arm64, "i32", 255, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i32", 256, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i32", 257, 0, 0, 0);
	check_single_offset(&zc_target_arm64, "i32", 258, 0, 0, 0);
	check_single_offset(&zc_target_arm64, "i64", 260, 0, 0, 0);
	check_single_offset(&zc_target_arm64, "i32", 260, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i32", 4095 * 4, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i32", 4096 * 4, 0, 0, 0);
	check_single_offset(&zc_target_arm64, "i64", 4095 * 8, 0, 0, 1);
	check_single_offset(&zc_target_arm64, "i64", 4096 * 8, 0, 0, 0);

	/* riscv64: [-2048, 2040], including piecewise unaligned accesses. */
	check_single_offset(&zc_target_riscv64, "i64", -2048, 0, 0, 1);
	check_single_offset(&zc_target_riscv64, "i64", -2049, 0, 0, 0);
	check_single_offset(&zc_target_riscv64, "i64", 2040, 0, 0, 1);
	check_single_offset(&zc_target_riscv64, "i64", 2041, 0, 0, 0);
	check_single_offset(&zc_target_riscv64, "i64", 2040, 0, 1, 1);
	check_single_offset(&zc_target_riscv64, "i64", 2041, 0, 1, 0);

	/* Other targets do not rewrite loads or stores. */
	check_single_offset(&zc_target_ppc64, "i32", 16, 0, 0, 0);
}

/* Verifies that very large sums do not rewrite chained adds and do not overflow. */
static void
test_large_sums(void)
{
	static const char over_limit[] =
	    "func $f global (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 900000\n"
	    "  v3 = add.i64 v2, 200000\n"
	    "  ret v3\n"
	    "}\n";
	static const char neg_over_limit[] =
	    "func $f global (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, -900000\n"
	    "  v3 = add.i64 v2, -200000\n"
	    "  ret v3\n"
	    "}\n";
	static const char near_max[] =
	    "func $f global (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 9223372036854775800\n"
	    "  v3 = add.i64 v2, 100\n"
	    "  v4 = load.i64 [v2+10] align 8\n"
	    "  v5 = add.i64 v3, v4\n"
	    "  ret v5\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, over_limit, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 1);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_U64(inst->a[1].u.imm, 200000);
	end_fold_case(&module, log);

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, neg_over_limit, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 1);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64((int64_t)inst->a[1].u.imm, -200000);
	end_fold_case(&module, log);

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, near_max, 1, &module, &diag, log, &func, &changed);
	CHECK_U64(changed, 0);
	inst = ir_inst_at(ir_block_at(func, 0), 1);
	CHECK_U64(inst->a[0].u.vreg, 2);
	inst = ir_inst_at(ir_block_at(func, 0), 2);
	CHECK_U64(inst->a[0].u.vreg, 2);
	CHECK_I64(inst->offset, 10);
	end_fold_case(&module, log);
}

/* Verifies that volatile scalar accesses fold while F80, memcpy, and atomics are untouched. */
static void
test_volatile_and_excluded(void)
{
	static const char text[] =
	    "func $f global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i64 v1, 16\n"
	    "  v4 = load.i32 [v3+0] align 4 !volatile\n"
	    "  v5 = add.i64 v1, 24\n"
	    "  v6 = load.f80 [v5+0] align 16\n"
	    "  v7 = add.i64 v1, 32\n"
	    "  memcpy [v7], [v2] size 8 align 4\n"
	    "  v8 = add.i64 v1, 40\n"
	    "  v9 = atomic.load.i32 [v8] seq_cst\n"
	    "  v10 = add.i32 v4, v9\n"
	    "  v11 = fptosi.i32.f80 v6\n"
	    "  v12 = add.i32 v10, v11\n"
	    "  ret v12\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	const struct ir_block *b0;
	const struct ir_inst *inst;
	FILE *log;
	unsigned changed;

	log = tmpfile();
	run_fold_case(&zc_target_x86_64, text, 1, &module, &diag, log, &func, &changed);

	CHECK_U64(changed, 1);
	b0 = ir_block_at(func, 0);

	/* Volatile load folded to [v1+16] and dead v3 add was removed. */
	inst = ir_inst_at(b0, 0);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 1);
	CHECK_I64(inst->offset, 16);
	CHECK((inst->flags & IR_FLAG_VOLATILE) != 0);

	/* F80 load, memcpy, and atomic load still use their add registers. */
	inst = ir_inst_at(b0, 2);
	CHECK_U64(inst->op, IR_LOAD);
	CHECK_U64(inst->type, IR_F80);
	CHECK_U64(inst->a[0].u.vreg, 5);

	inst = ir_inst_at(b0, 4);
	CHECK_U64(inst->op, IR_MEMCPY);
	CHECK_U64(inst->a[0].u.vreg, 7);

	inst = ir_inst_at(b0, 6);
	CHECK_U64(inst->op, IR_ATOMIC_LOAD);
	CHECK_U64(inst->a[0].u.vreg, 8);

	end_fold_case(&module, log);
}

/* Verifies that the IR interpreter produces the same value before and after ir_fold_offsets. */
static void
test_interpreter_equivalence(void)
{
	static const char text[] =
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i64 v1, 4\n"
	    "  v3 = add.i64 v2, 8\n"
	    "  v4 = load.i32 [v3+0] align 4\n"
	    "  v5 = add.i32 v4, 10\n"
	    "  store.i32 [v3+4], v5 align 4\n"
	    "  v6 = load.i32 [v3+4] align 4\n"
	    "  ret v6\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  slot s0 size 32 align 8 taken\n"
	    "  v1 = slotaddr s0\n"
	    "  store.i32 [v1+12], 32 align 4\n"
	    "  v2 = call.i32 $f(i64 v1)\n"
	    "  ret v2\n"
	    "}\n";
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	struct ir_interp_options options;
	struct ir_interp_result before;
	struct ir_interp_result after;
	FILE *log;
	int status;
	unsigned changed;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_address", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	status = ir_parse(text, strlen(text), "test_ir_address.ir", &module);
	CHECK_I64(status, 0);

	ir_interp_options_init(&options);
	status = ir_interp_run(&module, &options, &before);
	CHECK_I64(status, 0);
	CHECK_I64(before.status, IR_INTERP_EXIT);
	CHECK_I64(before.exit_code, 42);

	func = ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func;
	func->passes |= IR_PASS_ADDRESS;
	changed = ir_fold_offsets(&module, func);
	CHECK(changed > 0);
	CHECK_I64(ir_verify(&module, &diag), 0);

	status = ir_interp_run(&module, &options, &after);
	CHECK_I64(status, 0);
	CHECK_I64(after.status, before.status);
	CHECK_I64(after.exit_code, before.exit_code);
	ir_interp_result_free(&before);
	ir_interp_result_free(&after);

	end_fold_case(&module, log);
}

int
main(void)
{
	test_pass_gate();
	test_chain_and_dead_code();
	test_chain_still_used();
	test_redefinitions();
	test_cross_block();
	test_target_ranges();
	test_large_sums();
	test_volatile_and_excluded();
	test_interpreter_equivalence();

	return check_report("test_ir_address");
}
