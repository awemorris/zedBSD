/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Common base + index * scale + disp (with optional index extension)
 * addressing form recognition across targets.
 *
 * Each target supplies one callback that decides whether a candidate
 * (access_type, scale, extend, disp) tuple is encodable as one memory
 * operand on that architecture.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"

static int cg_has_redef(const struct ir_block *block, uint32_t start_pos, uint32_t end_pos, ir_vreg vreg);
static int cg_match_scaled_index(const struct ir_func *func, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos, const unsigned *use_count, uint32_t def_block, uint32_t add_pos, ir_vreg x_vreg, ir_vreg *index_out, unsigned *scale_out, uint32_t *shift_pos_out);
static int cg_match_extend(const struct ir_func *func, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos, const unsigned *use_count, uint32_t def_block, uint32_t use_pos, ir_vreg ext_vreg, ir_vreg *word_out, unsigned *extend_out, uint32_t *ext_pos_out);
static int cg_all_uses_allow(const struct ir_block *block, uint32_t def_pos, uint32_t last_use_pos, ir_vreg addr_vreg, unsigned scale, unsigned extend, cg_address_allow_fn allow, void *ctx);

/*
 * Recognizes base + index * scale + disp (with optional index extension)
 * addressing forms within each block, populates mem_form and folded_inst,
 * and updates register use counts.
 */
void
cg_address_find(
	const struct ir_func *func,
	const uint32_t *block_inst_base,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos,
	unsigned *use_count,
	struct cg_mem_form *mem_form,
	unsigned char *folded_inst,
	cg_address_allow_fn allow,
	void *ctx)
{
	const struct ir_block *block;
	const struct ir_inst *def_inst;
	const struct ir_inst *use_inst;
	ir_vreg addr_vreg;
	ir_vreg cand_b;
	ir_vreg cand_x;
	ir_vreg base;
	ir_vreg idx;
	ir_vreg shift_in;
	ir_vreg ext_word;
	unsigned scale;
	unsigned extend;
	unsigned cand_ext;
	unsigned valid_uses;
	unsigned side;
	uint32_t def_block;
	uint32_t def_pos;
	uint32_t def_id;
	uint32_t shift_pos;
	uint32_t shift_id;
	uint32_t ext_pos;
	uint32_t ext_id;
	uint32_t last_use_pos;
	uint32_t pos;
	uint32_t inst_count;
	uint32_t use_id;
	ir_vreg side_base;
	ir_vreg side_off;
	int has_shift;
	int has_ext;
	int matched;
	int allowed;
	int redef_base;
	int redef_idx;

	/* Checks each single-definition 64-bit add whose uses are all scalar load/store addresses in the same block. */
	for (addr_vreg = 1;
	     addr_vreg <= func->vreg_count;
	     addr_vreg++) {
		if (definition_count[addr_vreg] != 1 || use_count[addr_vreg] == 0)
			continue;

		def_inst = definition[addr_vreg];
		if (def_inst == NULL || def_inst->op != IR_ADD || def_inst->type != IR_I64)
			continue;

		if (def_inst->a[0].kind != IR_OPD_VREG || def_inst->a[1].kind != IR_OPD_VREG)
			continue;

		def_block = definition_block[addr_vreg];
		def_pos = definition_pos[addr_vreg];
		block = ir_block_at(func, def_block);
		inst_count = ir_inst_count(block);

		/* Verifies every use of addr_vreg in the function is an eligible load/store address after def_pos in this block. */
		valid_uses = 0;
		last_use_pos = def_pos;
		for (pos = def_pos + 1;
		     pos < inst_count;
		     pos++) {
			use_inst = ir_inst_at(block, pos);
			if (use_inst->op != IR_LOAD && use_inst->op != IR_STORE)
				continue;

			if (use_inst->type == IR_F80 || use_inst->type == IR_F128)
				continue;

			if (use_inst->a[0].kind != IR_OPD_VREG || use_inst->a[0].u.vreg != addr_vreg)
				continue;

			if (use_inst->op == IR_STORE &&
			    use_inst->a[1].kind == IR_OPD_VREG &&
			    use_inst->a[1].u.vreg == addr_vreg)
				continue;

			allowed = allow(use_inst->type, 1U, CG_MEM_EXT_NONE, use_inst->offset, ctx);
			if (!allowed)
				continue;

			valid_uses++;
			last_use_pos = pos;
		}

		if (valid_uses == 0 || valid_uses != use_count[addr_vreg])
			continue;

		cand_b = def_inst->a[0].u.vreg;
		cand_x = def_inst->a[1].u.vreg;
		base = 0;
		idx = 0;
		scale = 0;
		extend = CG_MEM_EXT_NONE;
		shift_pos = 0;
		ext_pos = 0;
		shift_in = 0;
		has_shift = 0;
		has_ext = 0;

		/* Tries folding a shift/multiply (optionally over a sign/zero extension) on either side of the add. */
		for (side = 0;
		     side < 2 && scale == 0;
		     side++) {
			side_base = (side == 0) ? cand_b : cand_x;
			side_off = (side == 0) ? cand_x : cand_b;
			if (side_base == addr_vreg)
				continue;

			matched = cg_match_scaled_index(func, definition_count, definition, definition_block, definition_pos, use_count, def_block, def_pos, side_off, &shift_in, &scale, &shift_pos);
			if (!matched || shift_in == addr_vreg) {
				scale = 0;
				continue;
			}

			redef_base = cg_has_redef(block, def_pos + 1, last_use_pos, side_base);
			if (redef_base) {
				scale = 0;
				continue;
			}

			/* First tries folding an inner SEXT/ZEXT I64 (I32) into the target's index extension. */
			matched = cg_match_extend(func, definition_count, definition, definition_block, definition_pos, use_count, def_block, shift_pos, shift_in, &ext_word, &cand_ext, &ext_pos);
			if (matched && ext_word != addr_vreg) {
				redef_idx = cg_has_redef(block, ext_pos + 1, last_use_pos, ext_word);
				if (!redef_idx) {
					allowed = cg_all_uses_allow(block, def_pos, last_use_pos, addr_vreg, scale, cand_ext, allow, ctx);
					if (allowed) {
						base = side_base;
						idx = ext_word;
						extend = cand_ext;
						has_shift = 1;
						has_ext = 1;
						break;
					}
				}
			}

			/* Otherwise uses the shift input directly as the 64-bit index when the target allows the scale. */
			redef_idx = cg_has_redef(block, def_pos + 1, last_use_pos, shift_in);
			if (!redef_idx) {
				allowed = cg_all_uses_allow(block, def_pos, last_use_pos, addr_vreg, scale, CG_MEM_EXT_NONE, allow, ctx);
				if (allowed) {
					base = side_base;
					idx = shift_in;
					extend = CG_MEM_EXT_NONE;
					has_shift = 1;
					break;
				}
			}

			scale = 0;
		}

		/* Tries folding an unscaled SEXT/ZEXT I64 (I32) on either side of the add. */
		for (side = 0;
		     side < 2 && scale == 0;
		     side++) {
			side_base = (side == 0) ? cand_b : cand_x;
			side_off = (side == 0) ? cand_x : cand_b;
			if (side_base == addr_vreg)
				continue;

			matched = cg_match_extend(func, definition_count, definition, definition_block, definition_pos, use_count, def_block, def_pos, side_off, &ext_word, &cand_ext, &ext_pos);
			if (!matched || ext_word == addr_vreg)
				continue;

			redef_base = cg_has_redef(block, def_pos + 1, last_use_pos, side_base);
			redef_idx = cg_has_redef(block, ext_pos + 1, last_use_pos, ext_word);
			if (redef_base || redef_idx)
				continue;

			allowed = cg_all_uses_allow(block, def_pos, last_use_pos, addr_vreg, 1U, cand_ext, allow, ctx);
			if (allowed) {
				base = side_base;
				idx = ext_word;
				scale = 1U;
				extend = cand_ext;
				has_ext = 1;
				break;
			}
		}

		/* Falls back to unscaled (base, index, 1) when no shift/multiply/extend can be folded. */
		if (scale == 0) {
			if (cand_b == addr_vreg || cand_x == addr_vreg)
				continue;

			redef_base = cg_has_redef(block, def_pos + 1, last_use_pos, cand_b);
			redef_idx = cg_has_redef(block, def_pos + 1, last_use_pos, cand_x);
			if (redef_base || redef_idx)
				continue;

			allowed = cg_all_uses_allow(block, def_pos, last_use_pos, addr_vreg, 1U, CG_MEM_EXT_NONE, allow, ctx);
			if (!allowed)
				continue;

			base = cand_b;
			idx = cand_x;
			scale = 1U;
			extend = CG_MEM_EXT_NONE;
		}

		/* Marks the folded instructions and updates register use counts. */
		def_id = block_inst_base[def_block] + def_pos;
		folded_inst[def_id] = 1;
		use_count[cand_b]--;
		use_count[cand_x]--;

		if (has_shift) {
			shift_id = block_inst_base[def_block] + shift_pos;
			folded_inst[shift_id] = 1;
			use_count[shift_in]--;
		}

		if (has_ext) {
			ext_id = block_inst_base[def_block] + ext_pos;
			folded_inst[ext_id] = 1;
			use_count[idx]--;
		}

		/* Attaches the memory form to each load/store use and accounts for its base and index reads. */
		for (pos = def_pos + 1;
		     pos <= last_use_pos;
		     pos++) {
			use_inst = ir_inst_at(block, pos);
			if (use_inst->op != IR_LOAD && use_inst->op != IR_STORE)
				continue;

			if (use_inst->a[0].kind != IR_OPD_VREG || use_inst->a[0].u.vreg != addr_vreg)
				continue;

			use_id = block_inst_base[def_block] + pos;
			mem_form[use_id].base = base;
			mem_form[use_id].index = idx;
			mem_form[use_id].scale = scale;
			mem_form[use_id].extend = extend;
			mem_form[use_id].disp = use_inst->offset;
			use_count[addr_vreg]--;
			use_count[base]++;
			use_count[idx]++;
		}
	}
}

/* Tells whether any instruction in block from start_pos up to (not including) end_pos defines vreg. */
static int
cg_has_redef(
	const struct ir_block *block,
	uint32_t start_pos,
	uint32_t end_pos,
	ir_vreg vreg)
{
	uint32_t pos;

	for (pos = start_pos;
	     pos < end_pos;
	     pos++) {
		if (ir_inst_at(block, pos)->result == vreg)
			return 1;
	}

	return 0;
}

/* Matches x_vreg as a single-use I64 shift by 1..3 or multiply by 2, 4, 8 before add_pos with no intervening redefinition of index. */
static int
cg_match_scaled_index(
	const struct ir_func *func,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos,
	const unsigned *use_count,
	uint32_t def_block,
	uint32_t add_pos,
	ir_vreg x_vreg,
	ir_vreg *index_out,
	unsigned *scale_out,
	uint32_t *shift_pos_out)
{
	const struct ir_block *block;
	const struct ir_inst *shift_inst;
	ir_vreg idx;
	unsigned scale;
	uint32_t shift_pos;
	uint64_t imm;
	int redef;

	if (definition_count[x_vreg] != 1 || use_count[x_vreg] != 1)
		return 0;

	if (definition_block[x_vreg] != def_block)
		return 0;

	shift_pos = definition_pos[x_vreg];
	if (shift_pos >= add_pos)
		return 0;

	shift_inst = definition[x_vreg];
	if (shift_inst == NULL || shift_inst->type != IR_I64)
		return 0;

	idx = 0;
	scale = 0;
	if (shift_inst->op == IR_SHL &&
	    shift_inst->a[0].kind == IR_OPD_VREG &&
	    shift_inst->a[1].kind == IR_OPD_IMM) {
		imm = shift_inst->a[1].u.imm;
		if (imm == 1 || imm == 2 || imm == 3) {
			idx = shift_inst->a[0].u.vreg;
			scale = (unsigned)(1U << imm);
		}
	} else if (shift_inst->op == IR_MUL) {
		if (shift_inst->a[0].kind == IR_OPD_VREG && shift_inst->a[1].kind == IR_OPD_IMM) {
			imm = shift_inst->a[1].u.imm;
			if (imm == 2 || imm == 4 || imm == 8) {
				idx = shift_inst->a[0].u.vreg;
				scale = (unsigned)imm;
			}
		} else if (shift_inst->a[1].kind == IR_OPD_VREG && shift_inst->a[0].kind == IR_OPD_IMM) {
			imm = shift_inst->a[0].u.imm;
			if (imm == 2 || imm == 4 || imm == 8) {
				idx = shift_inst->a[1].u.vreg;
				scale = (unsigned)imm;
			}
		}
	}

	if (scale == 0 || idx == 0 || idx == x_vreg)
		return 0;

	/* Rejects when the index register is overwritten between the shift and the add. */
	block = ir_block_at(func, def_block);
	redef = cg_has_redef(block, shift_pos + 1, add_pos, idx);
	if (redef)
		return 0;

	*index_out = idx;
	*scale_out = scale;
	*shift_pos_out = shift_pos;
	return 1;
}

/* Matches ext_vreg as a single-use I64 SEXT or ZEXT of an I32 register before use_pos. */
static int
cg_match_extend(
	const struct ir_func *func,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos,
	const unsigned *use_count,
	uint32_t def_block,
	uint32_t use_pos,
	ir_vreg ext_vreg,
	ir_vreg *word_out,
	unsigned *extend_out,
	uint32_t *ext_pos_out)
{
	const struct ir_inst *ext_inst;
	ir_vreg word;
	uint32_t ext_pos;

	ZC_UNUSED_PARAMETER(func);

	if (definition_count[ext_vreg] != 1 || use_count[ext_vreg] != 1)
		return 0;

	if (definition_block[ext_vreg] != def_block)
		return 0;

	ext_pos = definition_pos[ext_vreg];
	if (ext_pos >= use_pos)
		return 0;

	ext_inst = definition[ext_vreg];
	if (ext_inst == NULL || ext_inst->type != IR_I64 || ext_inst->from_type != IR_I32)
		return 0;

	if (ext_inst->op != IR_SEXT && ext_inst->op != IR_ZEXT)
		return 0;

	if (ext_inst->a[0].kind != IR_OPD_VREG)
		return 0;

	word = ext_inst->a[0].u.vreg;
	if (word == 0 || word == ext_vreg)
		return 0;

	*word_out = word;
	*extend_out = (ext_inst->op == IR_SEXT) ? CG_MEM_EXT_SXTW : CG_MEM_EXT_UXTW;
	*ext_pos_out = ext_pos;
	return 1;
}

/* Tells whether every load/store use of addr_vreg accepts (scale, extend, disp). */
static int
cg_all_uses_allow(
	const struct ir_block *block,
	uint32_t def_pos,
	uint32_t last_use_pos,
	ir_vreg addr_vreg,
	unsigned scale,
	unsigned extend,
	cg_address_allow_fn allow,
	void *ctx)
{
	const struct ir_inst *use_inst;
	uint32_t pos;
	int allowed;

	for (pos = def_pos + 1;
	     pos <= last_use_pos;
	     pos++) {
		use_inst = ir_inst_at(block, pos);
		if (use_inst->op != IR_LOAD && use_inst->op != IR_STORE)
			continue;

		if (use_inst->a[0].kind != IR_OPD_VREG || use_inst->a[0].u.vreg != addr_vreg)
			continue;

		allowed = allow(use_inst->type, scale, extend, use_inst->offset, ctx);
		if (!allowed)
			return 0;
	}

	return 1;
}
