/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of target-parameterized addressing mode recognition (cg_address_find).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* x86_64-like addressing rules: scales 1, 2, 4, 8, no extension, any displacement. */
static int
allow_x64_like(
	enum ir_type access_type,
	unsigned scale,
	unsigned extend,
	int64_t disp,
	void *ctx)
{
	(void)access_type;
	(void)disp;
	(void)ctx;

	if (extend != CG_MEM_EXT_NONE)
		return 0;

	return scale == 1U || scale == 2U || scale == 4U || scale == 8U;
}

/* arm64-like addressing rules: disp == 0, sxtw/uxtw allowed, scale 1 or element size. */
static int
allow_a64_like(
	enum ir_type access_type,
	unsigned scale,
	unsigned extend,
	int64_t disp,
	void *ctx)
{
	unsigned elem_size;

	(void)ctx;

	if (disp != 0)
		return 0;

	if (extend != CG_MEM_EXT_NONE && extend != CG_MEM_EXT_SXTW && extend != CG_MEM_EXT_UXTW)
		return 0;

	elem_size = ir_type_size(access_type);
	if (elem_size != 1U && elem_size != 2U && elem_size != 4U && elem_size != 8U)
		return 0;

	return scale == 1U || scale == elem_size;
}

/* Runs cg_address_find on the single function $f parsed from lines. */
struct address_case {
	struct ir_module module;
	struct zc_diag diag;
	struct ir_func *func;
	uint32_t *block_inst_base;
	unsigned *definition_count;
	const struct ir_inst **definition;
	uint32_t *definition_block;
	uint32_t *definition_pos;
	unsigned *use_count;
	struct cg_mem_form *mem_form;
	unsigned char *folded_inst;
	uint32_t inst_total;
};

static void
run_address_case(
	struct address_case *ac,
	const struct zc_target *target,
	const char *const *lines,
	cg_address_allow_fn allow)
{
	struct zc_buf text;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t symbol;
	uint32_t bidx;
	uint32_t pos;
	uint32_t total;
	size_t idx;
	unsigned opd;
	int status;

	memset(ac, 0, sizeof(*ac));
	zc_buf_init(&text);
	for (idx = 0;
	     lines[idx] != NULL;
	     idx++) {
		zc_buf_puts(&text, lines[idx]);
		zc_buf_putc(&text, '\n');
	}

	zc_diag_init(&ac->diag, "test_cg_address", NULL);
	ir_module_init(&ac->module, target, &ac->diag);
	status = ir_parse((const char *)text.data, text.length, "case.ir", &ac->module);
	zc_buf_free(&text);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	symbol = ir_symbol_find(&ac->module, "f");
	CHECK(symbol != IR_NONE);
	ac->func = ir_symbol_at(&ac->module, symbol)->func;
	CHECK(ac->func != NULL);

	ac->block_inst_base = (uint32_t *)calloc(ir_block_count(ac->func) + 1U, sizeof(uint32_t));
	total = 0;
	for (bidx = 0;
	     bidx < ir_block_count(ac->func);
	     bidx++) {
		ac->block_inst_base[bidx] = total;
		total += ir_inst_count(ir_block_at(ac->func, bidx));
	}
	ac->inst_total = total;

	ac->definition_count = (unsigned *)calloc(ac->func->vreg_count + 1U, sizeof(unsigned));
	ac->definition = (const struct ir_inst **)calloc(ac->func->vreg_count + 1U, sizeof(const struct ir_inst *));
	ac->definition_block = (uint32_t *)calloc(ac->func->vreg_count + 1U, sizeof(uint32_t));
	ac->definition_pos = (uint32_t *)calloc(ac->func->vreg_count + 1U, sizeof(uint32_t));
	ac->use_count = (unsigned *)calloc(ac->func->vreg_count + 1U, sizeof(unsigned));
	ac->mem_form = (struct cg_mem_form *)calloc(total > 0 ? total : 1U, sizeof(struct cg_mem_form));
	ac->folded_inst = (unsigned char *)calloc(total > 0 ? total : 1U, sizeof(unsigned char));

	for (bidx = 0;
	     bidx < ir_block_count(ac->func);
	     bidx++) {
		block = ir_block_at(ac->func, bidx);
		for (pos = 0;
		     pos < ir_inst_count(block);
		     pos++) {
			inst = ir_inst_at(block, pos);
			if (inst->result != 0) {
				ac->definition_count[inst->result]++;
				ac->definition[inst->result] = inst;
				ac->definition_block[inst->result] = bidx;
				ac->definition_pos[inst->result] = pos;
			}
			for (opd = 0;
			     opd < 3;
			     opd++) {
				if (inst->a[opd].kind == IR_OPD_VREG && inst->a[opd].u.vreg != 0)
					ac->use_count[inst->a[opd].u.vreg]++;
			}
			if (inst->op == IR_CALL && inst->call != NULL) {
				if (inst->call->callee.kind == IR_OPD_VREG && inst->call->callee.u.vreg != 0)
					ac->use_count[inst->call->callee.u.vreg]++;
				if (inst->call->ret_address.kind == IR_OPD_VREG && inst->call->ret_address.u.vreg != 0)
					ac->use_count[inst->call->ret_address.u.vreg]++;
				for (opd = 0;
				     opd < inst->call->arg_count;
				     opd++) {
					if (inst->call->args[opd].value.kind == IR_OPD_VREG && inst->call->args[opd].value.u.vreg != 0)
						ac->use_count[inst->call->args[opd].value.u.vreg]++;
				}
			}
		}
	}

	cg_address_find(ac->func, ac->block_inst_base, ac->definition_count, ac->definition, ac->definition_block, ac->definition_pos, ac->use_count, ac->mem_form, ac->folded_inst, allow, NULL);
}

static void
end_address_case(
	struct address_case *ac)
{
	free(ac->folded_inst);
	free(ac->mem_form);
	free(ac->use_count);
	free(ac->definition_pos);
	free(ac->definition_block);
	free(ac->definition);
	free(ac->definition_count);
	free(ac->block_inst_base);
	ir_module_free(&ac->module);
}

/* Verifies scaled addressing and extension folding under x64 vs arm64 rules. */
static void
test_scale_and_extend(void)
{
	static const char *const ir_sxtw_scaled[] = {
		"func $f global (i64 v1, i32 v2) -> i32 {",
		"b0:",
		"  v3 = sext.i64.i32 v2",
		"  v4 = shl.i64 v3, 2",
		"  v5 = add.i64 v1, v4",
		"  v6 = load.i32 [v5+0] align 4",
		"  ret v6",
		"}",
		NULL
	};
	static const char *const ir_uxtw_unscaled[] = {
		"func $f global (i64 v1, i32 v2) -> i8 {",
		"b0:",
		"  v3 = zext.i64.i32 v2",
		"  v4 = add.i64 v3, v1",
		"  v5 = load.i8 [v4+0] align 1",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const ir_scaled_by_mul[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = mul.i64 v2, 8",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.i64 [v4+0] align 8",
		"  ret v5",
		"}",
		NULL
	};
	struct address_case ac;

	/* Under arm64 rules, both sext.i64.i32 and shl 2 fold into [v1, v2, sxtw #2]. */
	run_address_case(&ac, &zc_target_arm64, ir_sxtw_scaled, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 1);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.folded_inst[2], 1);
	CHECK_U64(ac.mem_form[3].base, 1);
	CHECK_U64(ac.mem_form[3].index, 2);
	CHECK_U64(ac.mem_form[3].scale, 4);
	CHECK_U64(ac.mem_form[3].extend, CG_MEM_EXT_SXTW);
	CHECK_I64(ac.mem_form[3].disp, 0);
	CHECK_U64(ac.use_count[1], 1);
	CHECK_U64(ac.use_count[2], 1);
	CHECK_U64(ac.use_count[3], 0);
	CHECK_U64(ac.use_count[4], 0);
	CHECK_U64(ac.use_count[5], 0);
	end_address_case(&ac);

	/* Under x64 rules (no sxtw), shl folds over v3 instead of extending. */
	run_address_case(&ac, &zc_target_x86_64, ir_sxtw_scaled, allow_x64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.folded_inst[2], 1);
	CHECK_U64(ac.mem_form[3].base, 1);
	CHECK_U64(ac.mem_form[3].index, 3);
	CHECK_U64(ac.mem_form[3].scale, 4);
	CHECK_U64(ac.mem_form[3].extend, CG_MEM_EXT_NONE);
	CHECK_U64(ac.use_count[3], 1);
	CHECK_U64(ac.use_count[2], 1);
	end_address_case(&ac);

	/* Commuted add with zext folds uxtw with scale 1 on arm64. */
	run_address_case(&ac, &zc_target_arm64, ir_uxtw_unscaled, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 1);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[2].base, 1);
	CHECK_U64(ac.mem_form[2].index, 2);
	CHECK_U64(ac.mem_form[2].scale, 1);
	CHECK_U64(ac.mem_form[2].extend, CG_MEM_EXT_UXTW);
	end_address_case(&ac);

	/* Constant mul by 8 folds into scale 8. */
	run_address_case(&ac, &zc_target_arm64, ir_scaled_by_mul, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 1);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[2].base, 1);
	CHECK_U64(ac.mem_form[2].index, 2);
	CHECK_U64(ac.mem_form[2].scale, 8);
	CHECK_U64(ac.mem_form[2].extend, CG_MEM_EXT_NONE);
	end_address_case(&ac);
}

/* Verifies target rejection of mismatched scale and nonzero displacement, plus x64 disp acceptance. */
static void
test_target_rejections(void)
{
	static const char *const ir_bad_scale[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i64 v2, 3",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.i32 [v4+0] align 4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const ir_nonzero_disp[] = {
		"func $f global (i64 v1, i64 v2) -> i32 {",
		"b0:",
		"  v3 = shl.i64 v2, 2",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.i32 [v4+16] align 4",
		"  ret v5",
		"}",
		NULL
	};
	struct address_case ac;

	/* On arm64, scale 8 on load.i32 is rejected, falling back to unscaled [v1, v3]. */
	run_address_case(&ac, &zc_target_arm64, ir_bad_scale, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[2].base, 1);
	CHECK_U64(ac.mem_form[2].index, 3);
	CHECK_U64(ac.mem_form[2].scale, 1);
	CHECK_U64(ac.mem_form[2].extend, CG_MEM_EXT_NONE);
	end_address_case(&ac);

	/* On arm64, nonzero disp prevents folding [v1 + v2*4 + 16]; on x64 it folds. */
	run_address_case(&ac, &zc_target_arm64, ir_nonzero_disp, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.folded_inst[1], 0);
	CHECK_U64(ac.mem_form[2].scale, 0);
	end_address_case(&ac);

	run_address_case(&ac, &zc_target_x86_64, ir_nonzero_disp, allow_x64_like);
	CHECK_U64(ac.folded_inst[0], 1);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[2].base, 1);
	CHECK_U64(ac.mem_form[2].index, 2);
	CHECK_U64(ac.mem_form[2].scale, 4);
	CHECK_I64(ac.mem_form[2].disp, 16);
	end_address_case(&ac);
}

/* Verifies safety guards: multi-use address, store value overlap, and intervening redefinition. */
static void
test_safety_guards(void)
{
	static const char *const ir_store_val[] = {
		"func $f global (i64 v1, i64 v2) -> void {",
		"b0:",
		"  v3 = add.i64 v1, v2",
		"  store.i64 [v3+0], v3 align 8",
		"  ret",
		"}",
		NULL
	};
	static const char *const ir_redef[] = {
		"func $f global (i64 v1, i64 v2, i64 v9) -> i32 {",
		"b0:",
		"  v3 = shl.i64 v2, 2",
		"  v4 = add.i64 v1, v3",
		"  v2 = add.i64 v9, 1",
		"  v5 = load.i32 [v4+0] align 4",
		"  ret v5",
		"}",
		NULL
	};
	static const char *const ir_multi_use_shift[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {",
		"b0:",
		"  v3 = shl.i64 v2, 2",
		"  v4 = add.i64 v1, v3",
		"  v5 = load.i32 [v4+0] align 4",
		"  v6 = sext.i64.i32 v5",
		"  v7 = add.i64 v6, v3",
		"  ret v7",
		"}",
		NULL
	};
	struct address_case ac;

	/* Using addr_vreg as store value must reject folding. */
	run_address_case(&ac, &zc_target_arm64, ir_store_val, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.mem_form[1].scale, 0);
	end_address_case(&ac);

	/* Redefining index before use prevents folding the scaled index; falls back to [v1, v3]. */
	run_address_case(&ac, &zc_target_arm64, ir_redef, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[3].base, 1);
	CHECK_U64(ac.mem_form[3].index, 3);
	CHECK_U64(ac.mem_form[3].scale, 1);
	end_address_case(&ac);

	/* Multi-use shift stays unfolded and address uses [v1, v3] with scale 1. */
	run_address_case(&ac, &zc_target_arm64, ir_multi_use_shift, allow_a64_like);
	CHECK_U64(ac.folded_inst[0], 0);
	CHECK_U64(ac.folded_inst[1], 1);
	CHECK_U64(ac.mem_form[2].base, 1);
	CHECK_U64(ac.mem_form[2].index, 3);
	CHECK_U64(ac.mem_form[2].scale, 1);
	end_address_case(&ac);
}

int
main(void)
{
	test_scale_and_extend();
	test_target_rejections();
	test_safety_guards();
	return check_report("test_cg_address");
}
