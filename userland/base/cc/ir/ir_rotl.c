/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bit rotation recognition over basic blocks.
 *
 * Rewrites single-block shift-and-combine idioms on I32 and I64 into IR_ROTL
 * on targets whose instruction set has native rotate instructions (x86_64
 * and arm64).  Both constant shift pairs (x << n) op (x >> m) with n + m =
 * width and OR/ADD/XOR, and variable shift pairs (x << (n & (w - 1))) |
 * (x >> (-n & (w - 1))) with OR, are recognized, including I32/I64 count
 * extensions and truncations inserted by C's integer conversions.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/*
 * State carried across blocks of one function for rotation matching.
 *
 * def_count and use_count hold whole-function register counts indexed up to
 * vreg_count.  def_stamp and def_idx map each register defined earlier in
 * the current block to its instruction index when def_stamp[v] == stamp.
 */
struct rotl_state {
	struct ir_func *func;
	uint32_t vreg_count;
	unsigned *def_count;
	unsigned *use_count;
	uint32_t *def_stamp;
	uint32_t *def_idx;
	uint32_t stamp;
};

/*
 * Result of matching one side of a variable rotate count expression.
 *
 * base is the unmasked count register, negated is 1 when the side computed
 * (-base) & (width - 1), and earliest is the lowest instruction index in the
 * current block touched by the count chain.
 */
struct rotl_count_match {
	ir_vreg base;
	int negated;
	uint32_t earliest;
};

/*
 * Per-instruction rewrite record for one basic block.
 *
 * removed marks shift instructions superseded by IR_ROTL.  When a variable
 * rotate needs a count conversion or negation inserted immediately before
 * the rewritten IR_ROTL, convert_op, negate, and count_base hold what Step B
 * must emit.
 */
struct rotl_block_plan {
	unsigned char *removed;
	unsigned char *negate;
	enum ir_op *convert_op;
	ir_vreg *count_base;
};

static void count_def_use(const struct ir_func *func, unsigned *def_count, unsigned *use_count);
static unsigned process_block(struct rotl_state *state, struct ir_block *block);
static int vreg_redefined_in(const struct ir_block *block, uint32_t start, uint32_t end, ir_vreg vreg);
static const struct ir_inst *single_block_def(const struct rotl_state *state, const struct ir_block *block, const unsigned char *removed, ir_vreg vreg, uint32_t *idx_out);
static ir_vreg strip_count_convert(const struct rotl_state *state, const struct ir_block *block, const unsigned char *removed, ir_vreg vreg, uint32_t *earliest);
static int match_and_mask(const struct rotl_state *state, const struct ir_block *block, const unsigned char *removed, ir_vreg vreg, uint64_t mask, ir_vreg *inner_out, uint32_t *earliest);
static int match_neg_or_sub_zero(const struct rotl_state *state, const struct ir_block *block, const unsigned char *removed, ir_vreg vreg, ir_vreg *inner_out, uint32_t *earliest);
static int match_variable_count(const struct rotl_state *state, const struct ir_block *block, const unsigned char *removed, ir_vreg count_vreg, unsigned width, struct rotl_count_match *match);
static int try_match_rotate(const struct rotl_state *state, const struct ir_block *block, uint32_t comb_idx, struct rotl_block_plan *plan);
static void apply_block_plan(struct ir_func *func, struct ir_block *block, const struct rotl_block_plan *plan);

/*
 * Rewrites shift-and-or bit rotation idioms in func into IR_ROTL for x86_64
 * and arm64 when func->passes includes IR_PASS_ROTATE; returns the number of
 * instructions replaced.
 */
unsigned
ir_find_rotates(
	const struct ir_module *module,
	struct ir_func *func)
{
	struct rotl_state state;
	struct ir_block *block;
	uint32_t block_count;
	uint32_t block_number;
	unsigned total_changes;

	/* Only runs when the rotate pass is enabled on x86_64 or arm64. */
	if (module == NULL || module->target == NULL || func == NULL)
		return 0;

	if ((func->passes & IR_PASS_ROTATE) == 0)
		return 0;

	if (module->target->arch != ZC_ARCH_X86_64 && module->target->arch != ZC_ARCH_ARM64)
		return 0;

	block_count = ir_block_count(func);
	if (block_count == 0 || func->vreg_count == 0)
		return 0;

	/* Counts definitions and uses across the entire function once. */
	memset(&state, 0, sizeof(state));
	state.func = func;
	state.vreg_count = func->vreg_count;
	state.def_count = zc_xcalloc((size_t)state.vreg_count + 1, sizeof(unsigned));
	state.use_count = zc_xcalloc((size_t)state.vreg_count + 1, sizeof(unsigned));
	state.def_stamp = zc_xcalloc((size_t)state.vreg_count + 1, sizeof(uint32_t));
	state.def_idx = zc_xcalloc((size_t)state.vreg_count + 1, sizeof(uint32_t));
	count_def_use(func, state.def_count, state.use_count);

	/* Matches rotation patterns within each basic block independently. */
	total_changes = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		state.stamp = block_number + 1;
		total_changes += process_block(&state, block);
	}

	free(state.def_count);
	free(state.use_count);
	free(state.def_stamp);
	free(state.def_idx);

	/* Reports how many combiners were rewritten into IR_ROTL. */
	return total_changes;
}

/* Counts whole-function definitions and reads for every virtual register. */
static void
count_def_use(
	const struct ir_func *func,
	unsigned *def_count,
	unsigned *use_count)
{
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_operand *operand;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned operand_number;
	size_t param_number;

	/* Scalar parameters enter the function already defined once. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type != IR_BLK && param->vreg != 0 && param->vreg <= func->vreg_count)
			def_count[param->vreg]++;
	}

	/* Tallies each instruction's result definition and all register operand reads. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0 && inst->result <= func->vreg_count)
				def_count[inst->result]++;

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
				if (operand->kind == IR_OPD_VREG &&
				    operand->u.vreg != 0 &&
				    operand->u.vreg <= func->vreg_count)
					use_count[operand->u.vreg]++;
			}
		}
	}
}

/* Scans one basic block for rotation patterns and applies any matched rewrites. */
static unsigned
process_block(
	struct rotl_state *state,
	struct ir_block *block)
{
	struct rotl_block_plan plan;
	struct ir_inst *inst;
	uint32_t inst_count;
	uint32_t idx;
	unsigned changes;

	inst_count = ir_inst_count(block);
	if (inst_count < 3)
		return 0;

	/* Allocates per-instruction rewrite arrays for this block. */
	memset(&plan, 0, sizeof(plan));
	plan.removed = zc_xcalloc(inst_count, sizeof(unsigned char));
	plan.negate = zc_xcalloc(inst_count, sizeof(unsigned char));
	plan.convert_op = zc_xcalloc(inst_count, sizeof(enum ir_op));
	plan.count_base = zc_xcalloc(inst_count, sizeof(ir_vreg));

	/* Walks instructions in order so def_idx always records the latest earlier definition. */
	changes = 0;
	for (idx = 0;
	     idx < inst_count;
	     idx++) {
		if (try_match_rotate(state, block, idx, &plan))
			changes++;

		inst = ir_inst_at(block, idx);
		if (inst->result != 0 && inst->result <= state->vreg_count) {
			state->def_stamp[inst->result] = state->stamp;
			state->def_idx[inst->result] = idx;
		}
	}

	/* Rebuilds the block's instructions only when at least one rotation matched. */
	if (changes != 0)
		apply_block_plan(state->func, block, &plan);

	free(plan.removed);
	free(plan.negate);
	free(plan.convert_op);
	free(plan.count_base);

	/* Reports the number of rotations found in this block. */
	return changes;
}

/* Tells whether vreg is written by any instruction at index [start, end] in block. */
static int
vreg_redefined_in(
	const struct ir_block *block,
	uint32_t start,
	uint32_t end,
	ir_vreg vreg)
{
	const struct ir_inst *inst;
	uint32_t idx;

	/* Scans every instruction in the inclusive range for an assignment to vreg. */
	for (idx = start;
	     idx <= end;
	     idx++) {
		inst = ir_inst_at(block, idx);
		if (inst->result == vreg)
			return 1;
	}

	/* Not redefined in the range. */
	return 0;
}

/* Returns the defining instruction of vreg in block when vreg is defined once in the function, else NULL. */
static const struct ir_inst *
single_block_def(
	const struct rotl_state *state,
	const struct ir_block *block,
	const unsigned char *removed,
	ir_vreg vreg,
	uint32_t *idx_out)
{
	uint32_t def_idx;

	/* Only single-definition registers defined earlier in this block qualify. */
	if (vreg == 0 || vreg > state->vreg_count)
		return NULL;

	if (state->def_count[vreg] != 1 || state->def_stamp[vreg] != state->stamp)
		return NULL;

	def_idx = state->def_idx[vreg];
	if (removed[def_idx] != 0)
		return NULL;

	if (idx_out != NULL)
		*idx_out = def_idx;

	/* Succeeded: the single defining instruction in the current block. */
	return ir_inst_at(block, def_idx);
}

/* Follows at most one I32/I64 integer extension or truncation if defined once in this block. */
static ir_vreg
strip_count_convert(
	const struct rotl_state *state,
	const struct ir_block *block,
	const unsigned char *removed,
	ir_vreg vreg,
	uint32_t *earliest)
{
	const struct ir_inst *inst;
	uint32_t def_idx;

	inst = single_block_def(state, block, removed, vreg, &def_idx);
	if (inst == NULL)
		return vreg;

	if (inst->op != IR_ZEXT && inst->op != IR_SEXT && inst->op != IR_TRUNC)
		return vreg;

	if ((inst->type != IR_I32 && inst->type != IR_I64) ||
	    (inst->from_type != IR_I32 && inst->from_type != IR_I64))
		return vreg;

	if (inst->a[0].kind != IR_OPD_VREG)
		return vreg;

	if (def_idx < *earliest)
		*earliest = def_idx;

	/* Returns the underlying 32-bit or 64-bit register before the conversion. */
	return inst->a[0].u.vreg;
}

/* Matches an AND by mask on vreg in block, returning the other register operand and 1 on match. */
static int
match_and_mask(
	const struct rotl_state *state,
	const struct ir_block *block,
	const unsigned char *removed,
	ir_vreg vreg,
	uint64_t mask,
	ir_vreg *inner_out,
	uint32_t *earliest)
{
	const struct ir_inst *inst;
	uint32_t def_idx;
	uint64_t type_mask;

	inst = single_block_def(state, block, removed, vreg, &def_idx);
	if (inst == NULL || inst->op != IR_AND)
		return 0;

	if (inst->type != IR_I32 && inst->type != IR_I64)
		return 0;

	type_mask = (inst->type == IR_I32) ? (uint64_t)0xffffffffU : ~(uint64_t)0;

	/* Matches either operand order in case the mask immediate sits on the left. */
	if (inst->a[0].kind == IR_OPD_VREG &&
	    inst->a[1].kind == IR_OPD_IMM &&
	    (inst->a[1].u.imm & type_mask) == mask) {
		*inner_out = inst->a[0].u.vreg;
	} else if (inst->a[1].kind == IR_OPD_VREG &&
		   inst->a[0].kind == IR_OPD_IMM &&
		   (inst->a[0].u.imm & type_mask) == mask) {
		*inner_out = inst->a[1].u.vreg;
	} else {
		return 0;
	}

	if (def_idx < *earliest)
		*earliest = def_idx;

	/* Succeeded: vreg masks *inner_out with mask. */
	return 1;
}

/* Matches NEG(x) or SUB(0, x) on vreg in block, returning x and 1 on match. */
static int
match_neg_or_sub_zero(
	const struct rotl_state *state,
	const struct ir_block *block,
	const unsigned char *removed,
	ir_vreg vreg,
	ir_vreg *inner_out,
	uint32_t *earliest)
{
	const struct ir_inst *inst;
	uint32_t def_idx;

	inst = single_block_def(state, block, removed, vreg, &def_idx);
	if (inst == NULL)
		return 0;

	if (inst->type != IR_I32 && inst->type != IR_I64)
		return 0;

	if (inst->op == IR_NEG && inst->a[0].kind == IR_OPD_VREG) {
		*inner_out = inst->a[0].u.vreg;
		if (def_idx < *earliest)
			*earliest = def_idx;

		return 1;
	}

	if (inst->op == IR_SUB &&
	    inst->a[0].kind == IR_OPD_IMM &&
	    inst->a[0].u.imm == 0 &&
	    inst->a[1].kind == IR_OPD_VREG) {
		*inner_out = inst->a[1].u.vreg;
		if (def_idx < *earliest)
			*earliest = def_idx;

		return 1;
	}

	/* Not a negation. */
	return 0;
}

/* Matches a masked variable shift count expression (n & mask) or ((-n) & mask) in block. */
static int
match_variable_count(
	const struct rotl_state *state,
	const struct ir_block *block,
	const unsigned char *removed,
	ir_vreg count_vreg,
	unsigned width,
	struct rotl_count_match *match)
{
	uint64_t mask;
	uint32_t earliest;
	ir_vreg cur;
	ir_vreg and_in;
	ir_vreg neg_in;
	ir_vreg inner;

	mask = (uint64_t)width - 1;
	earliest = UINT32_MAX;

	/* Strips an outer I32->I64 extension around the masked count. */
	cur = strip_count_convert(state, block, removed, count_vreg, &earliest);
	if (!match_and_mask(state, block, removed, cur, mask, &and_in, &earliest))
		return 0;

	/* Strips any I32/I64 conversion between the base/negation and the mask. */
	and_in = strip_count_convert(state, block, removed, and_in, &earliest);
	if (!match_neg_or_sub_zero(state, block, removed, and_in, &neg_in, &earliest)) {
		match->base = and_in;
		match->negated = 0;
		match->earliest = earliest;
		return 1;
	}

	/* Also accepts NEG(AND(n, mask)) emitted when the inner count was already masked. */
	neg_in = strip_count_convert(state, block, removed, neg_in, &earliest);
	if (match_and_mask(state, block, removed, neg_in, mask, &inner, &earliest))
		neg_in = strip_count_convert(state, block, removed, inner, &earliest);

	match->base = neg_in;
	match->negated = 1;
	match->earliest = earliest;

	/* Succeeded: negated masked count referencing match->base. */
	return 1;
}

/* Checks whether the instruction at comb_idx combines a matching SHL/LSHR rotation pair. */
static int
try_match_rotate(
	const struct rotl_state *state,
	const struct ir_block *block,
	uint32_t comb_idx,
	struct rotl_block_plan *plan)
{
	struct ir_inst *comb;
	const struct ir_inst *first;
	const struct ir_inst *second;
	const struct ir_inst *shl;
	const struct ir_inst *lshr;
	struct rotl_count_match shl_count;
	struct rotl_count_match lshr_count;
	enum ir_type base_type;
	uint32_t i1;
	uint32_t i2;
	uint32_t early_shift;
	uint32_t earliest_count;
	uint64_t n;
	uint64_t m;
	unsigned width;
	ir_vreg s1;
	ir_vreg s2;
	ir_vreg x;
	int rotate_right;

	comb = ir_inst_at((struct ir_block *)block, comb_idx);
	if (comb->op != IR_OR && comb->op != IR_ADD && comb->op != IR_XOR)
		return 0;

	if (comb->type != IR_I32 && comb->type != IR_I64)
		return 0;

	if (comb->result == 0 || comb->a[0].kind != IR_OPD_VREG || comb->a[1].kind != IR_OPD_VREG)
		return 0;

	s1 = comb->a[0].u.vreg;
	s2 = comb->a[1].u.vreg;
	if (s1 == s2)
		return 0;

	/* Both shift outputs must be single-definition, single-use, and in this block. */
	first = single_block_def(state, block, plan->removed, s1, &i1);
	second = single_block_def(state, block, plan->removed, s2, &i2);
	if (first == NULL || second == NULL)
		return 0;

	if (state->use_count[s1] != 1 || state->use_count[s2] != 1)
		return 0;

	/* Identifies the SHL and LSHR instructions in either operand order. */
	if (first->op == IR_SHL && second->op == IR_LSHR) {
		shl = first;
		lshr = second;
	} else if (first->op == IR_LSHR && second->op == IR_SHL) {
		shl = second;
		lshr = first;
	} else {
		return 0;
	}

	if (shl->type != comb->type || lshr->type != comb->type)
		return 0;

	if (shl->a[0].kind != IR_OPD_VREG || lshr->a[0].kind != IR_OPD_VREG)
		return 0;

	x = shl->a[0].u.vreg;
	if (lshr->a[0].u.vreg != x || s1 == x || s2 == x)
		return 0;

	/* x must hold the same value across both shifts and up to the combiner. */
	early_shift = (i1 < i2) ? i1 : i2;
	if (early_shift + 1 < comb_idx && vreg_redefined_in(block, early_shift + 1, comb_idx - 1, x))
		return 0;

	width = (comb->type == IR_I32) ? 32U : 64U;

	/* Constant rotation: 0 < n < width, n + m = width, combiner may be OR, ADD, or XOR. */
	if (shl->a[1].kind == IR_OPD_IMM && lshr->a[1].kind == IR_OPD_IMM) {
		n = shl->a[1].u.imm;
		m = lshr->a[1].u.imm;
		if (n == 0 || n >= width || m == 0 || m >= width || n + m != width)
			return 0;

		comb->op = IR_ROTL;
		comb->a[0] = ir_opd_vreg(x);
		comb->a[1] = ir_opd_imm(n);
		plan->removed[i1] = 1;
		plan->removed[i2] = 1;
		return 1;
	}

	/* Variable rotation: only OR is valid when the count modulo width can be 0. */
	if (comb->op != IR_OR)
		return 0;

	if (shl->a[1].kind != IR_OPD_VREG || lshr->a[1].kind != IR_OPD_VREG)
		return 0;

	if (!match_variable_count(state, block, plan->removed, shl->a[1].u.vreg, width, &shl_count))
		return 0;

	if (!match_variable_count(state, block, plan->removed, lshr->a[1].u.vreg, width, &lshr_count))
		return 0;

	if (shl_count.base != lshr_count.base || shl_count.negated == lshr_count.negated)
		return 0;

	if (shl_count.base == 0 || shl_count.base > state->vreg_count)
		return 0;

	base_type = ir_vreg_type(state->func, shl_count.base);
	if (base_type != IR_I32 && base_type != IR_I64)
		return 0;

	/* The shared base count must not be modified between the first count read and the combiner. */
	earliest_count = (shl_count.earliest < lshr_count.earliest) ? shl_count.earliest : lshr_count.earliest;
	if (earliest_count < comb_idx && vreg_redefined_in(block, earliest_count, comb_idx - 1, shl_count.base))
		return 0;

	/* A negated SHL count means right rotation, expressed as ROTL(x, -base). */
	rotate_right = (shl_count.negated != 0);
	comb->op = IR_ROTL;
	comb->a[0] = ir_opd_vreg(x);
	comb->a[1] = ir_opd_vreg(shl_count.base);

	if (base_type != comb->type) {
		plan->convert_op[comb_idx] = (comb->type == IR_I64) ? IR_ZEXT : IR_TRUNC;
		plan->count_base[comb_idx] = shl_count.base;
	}

	if (rotate_right) {
		plan->negate[comb_idx] = 1;
		plan->count_base[comb_idx] = shl_count.base;
	}

	plan->removed[i1] = 1;
	plan->removed[i2] = 1;

	/* Succeeded: rewrote variable rotate into IR_ROTL. */
	return 1;
}

/* Rebuilds block->insts without removed shifts and with any needed count conversions/negations. */
static void
apply_block_plan(
	struct ir_func *func,
	struct ir_block *block,
	const struct rotl_block_plan *plan)
{
	struct zc_vec rebuilt;
	const struct ir_inst *orig;
	struct ir_inst *out;
	struct ir_inst copy;
	uint32_t inst_count;
	uint32_t idx;
	ir_vreg count_reg;
	ir_vreg conv_reg;
	ir_vreg neg_reg;

	inst_count = ir_inst_count(block);
	zc_vec_init(&rebuilt, sizeof(struct ir_inst));

	/* Emits kept instructions, inserting count conversion/negation immediately before IR_ROTL when needed. */
	for (idx = 0;
	     idx < inst_count;
	     idx++) {
		if (plan->removed[idx] != 0)
			continue;

		orig = ir_inst_at(block, idx);
		copy = *orig;

		if (plan->convert_op[idx] != 0 || plan->negate[idx] != 0) {
			count_reg = plan->count_base[idx];

			if (plan->convert_op[idx] != 0) {
				conv_reg = ir_vreg_new(func, copy.type);
				out = zc_vec_push(&rebuilt);
				memset(out, 0, sizeof(*out));
				out->op = plan->convert_op[idx];
				out->type = copy.type;
				out->from_type = (copy.type == IR_I64) ? IR_I32 : IR_I64;
				out->result = conv_reg;
				out->a[0] = ir_opd_vreg(count_reg);
				out->loc = copy.loc;
				count_reg = conv_reg;
			}

			if (plan->negate[idx] != 0) {
				neg_reg = ir_vreg_new(func, copy.type);
				out = zc_vec_push(&rebuilt);
				memset(out, 0, sizeof(*out));
				out->op = IR_NEG;
				out->type = copy.type;
				out->result = neg_reg;
				out->a[0] = ir_opd_vreg(count_reg);
				out->loc = copy.loc;
				count_reg = neg_reg;
			}

			copy.a[1] = ir_opd_vreg(count_reg);
		}

		out = zc_vec_push(&rebuilt);
		*out = copy;
	}

	zc_vec_free(&block->insts);
	block->insts = rebuilt;
}
