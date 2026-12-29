/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * arm64 floating point: FP instructions for float and double in V
 * registers, and binary128 long double in 16-byte slots through the C
 * library's helper functions (__addtf3 and the others), called by the
 * ordinary calling convention.
 *
 * A float or double lives in a V register: constants come from the zero
 * register or from the bits made in a general register, arithmetic and
 * conversions are single instructions, and a comparison sets the flags
 * that one condition code reads for each IR condition (an unordered pair
 * is false for every condition but not-equal).  A long double never lives
 * in a register: it is 16 bytes of a frame slot, loaded into q0 and q1 to
 * call a helper and stored back from q0 (or taken from w0 or x0 for a
 * comparison or an integer result).
 *
 * Values referenced: [ARMARM] "FCMP" (NZCV after a comparison: equal 0110,
 * less 1000, greater 0010, unordered 0011), "FMOV", "SCVTF", "UCVTF",
 * "FCVTZS", "FCVTZU" and "FCVT"; [AAPCS64] 2026Q3, the call rules for q0,
 * q1, w0 and x0.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/*
 * The roles of the binary128 helpers a long double operation calls; each
 * names one row of the helper table.
 */
enum a64_f128_role {
	A64_F128_NONE,
	A64_F128_ADD, A64_F128_SUB, A64_F128_MUL, A64_F128_DIV,
	A64_F128_EXTEND_F32, A64_F128_EXTEND_F64, A64_F128_TRUNCATE_F32, A64_F128_TRUNCATE_F64,
	A64_F128_FROM_I32, A64_F128_FROM_U32, A64_F128_FROM_I64, A64_F128_FROM_U64,
	A64_F128_TO_I32, A64_F128_TO_I64, A64_F128_TO_U32, A64_F128_TO_U64,
	A64_F128_EQ, A64_F128_NE, A64_F128_LT, A64_F128_LE, A64_F128_GT, A64_F128_GE
};

/* The sign bit of a binary128 value, which is bit 63 of its upper eight bytes. */
#define A64_F128_SIGN_BIT	((uint64_t)1 << 63)

/*
 * FCMP condition -> arm64 condition, in enum ir_cond order from IR_FEQ.
 *
 * After fcmp the flags NZCV are 0110 for equal, 1000 for less, 0010 for
 * greater and 0011 for unordered.  EQ (Z set) holds only for equal.  NE (Z
 * clear) holds for less, greater and unordered, which is C's != on a NaN.  MI
 * (N set) holds only for less.  LS (C clear or Z set) holds for less and
 * equal.  GT (Z clear and N equal to V) holds only for greater, since an
 * unordered pair has V set and N clear.  GE (N equal to V) holds for greater
 * and equal.
 *
 * Values referenced: [ARMARM] "FCMP" and the condition codes of "Condition
 * code".
 */
static const unsigned char a64_fcmp_condition[6] = {
	A64_CC_EQ, A64_CC_NE, A64_CC_MI, A64_CC_LS, A64_CC_GT, A64_CC_GE
};

/*
 * One binary128 helper by role (A64_F128_ADD and the others), a row of a
 * constant table.
 */
struct a64_f128_helper {
	unsigned char role;
	const char *name;
};

/*
 * The binary128 helpers by role, ended by a row with no name.
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime128.c.
 */
static const struct a64_f128_helper a64_f128_helpers[] = {
	{ A64_F128_ADD, "__addtf3" },
	{ A64_F128_SUB, "__subtf3" },
	{ A64_F128_MUL, "__multf3" },
	{ A64_F128_DIV, "__divtf3" },
	{ A64_F128_EXTEND_F32, "__extendsftf2" },
	{ A64_F128_EXTEND_F64, "__extenddftf2" },
	{ A64_F128_TRUNCATE_F32, "__trunctfsf2" },
	{ A64_F128_TRUNCATE_F64, "__trunctfdf2" },
	{ A64_F128_FROM_I32, "__floatsitf" },
	{ A64_F128_FROM_U32, "__floatunsitf" },
	{ A64_F128_FROM_I64, "__floatditf" },
	{ A64_F128_FROM_U64, "__floatunditf" },
	{ A64_F128_TO_I32, "__fixtfsi" },
	{ A64_F128_TO_I64, "__fixtfdi" },
	{ A64_F128_TO_U32, "__fixunstfsi" },
	{ A64_F128_TO_U64, "__fixunstfdi" },
	{ A64_F128_EQ, "__eqtf2" },
	{ A64_F128_NE, "__netf2" },
	{ A64_F128_LT, "__lttf2" },
	{ A64_F128_LE, "__letf2" },
	{ A64_F128_GT, "__gttf2" },
	{ A64_F128_GE, "__getf2" },
	{ A64_F128_NONE, NULL }
};

/*
 * The helper that compares a pair for each IR condition from IR_FEQ.  Each
 * returns a value to compare with zero: __eqtf2 and __netf2 return 0 for equal
 * and 1 otherwise; __lttf2 and __letf2 return 1 and __gttf2 and __getf2 return
 * -1 for an unordered pair, so that the test below is false for it.
 */
static const unsigned char a64_f128_compare_roles[6] = {
	A64_F128_EQ, A64_F128_NE, A64_F128_LT, A64_F128_LE, A64_F128_GT, A64_F128_GE
};

/* The condition that holds for the value a helper of the table above returns, tested against zero, in the same order. */
static const unsigned char a64_f128_compare_conditions[6] = {
	A64_CC_EQ, A64_CC_NE, A64_CC_LT, A64_CC_LE, A64_CC_GT, A64_CC_GE
};

static void a64_fp_const(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_fp_arith(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_fp_compare(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void a64_fp_convert(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_f128_call(struct a64_isel *isel, uint32_t runtime_symbol, const int32_t *argument_slots, unsigned argument_count, enum ir_type result_type, cg_reg result, int32_t result_slot, unsigned gpr_mask, unsigned fpr_mask);
static uint32_t a64_runtime_symbol(struct a64_isel *isel, const char *name);
static void a64_f128_arith(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_f128_compare(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void a64_f128_convert(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_f128_negate(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_f128_copy(struct a64_isel *isel, int32_t to_slot, int32_t from_slot);
static void a64_f128_store_constant(struct a64_isel *isel, int32_t slot, uint64_t low, uint64_t high);

/* The helpers of this file that the design does not name. */
static void a64_fp_copy(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_fp_load(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_fp_store(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_fp_finish_compare(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch, unsigned condition);
static int32_t a64_f128_slot_of(const struct a64_isel *isel, const struct ir_operand *operand);
static const char *a64_f128_helper_name(unsigned role);
static void a64_f128_place_integer(struct a64_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);

/*
 * Lowers one floating-point instruction: FP instructions for F32 and F64, binary128 helper calls through slots for F128.
 */
void
a64_fp_lower(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	int is_wide;
	int fused;

	/* A long double is an operand or a result of the instructions that name it. */
	is_wide = (inst->type == IR_F128 || inst->from_type == IR_F128);

	/* Lowers the instruction by its operation, a V register or a slot by the type. */
	switch (inst->op) {
	case IR_COPY:
		if (is_wide)
			a64_f128_copy(isel, isel->f128_slot[inst->result], a64_f128_slot_of(isel, &inst->a[0]));
		else
			a64_fp_copy(isel, inst);

		break;

	case IR_CONST:
		if (is_wide)
			a64_f128_store_constant(isel, isel->f128_slot[inst->result], inst->imm_low, inst->imm_high);
		else
			a64_fp_const(isel, inst);

		break;

	case IR_LOAD:
		a64_fp_load(isel, inst);
		break;

	case IR_STORE:
		a64_fp_store(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		if (is_wide)
			a64_f128_arith(isel, inst);
		else
			a64_fp_arith(isel, inst);

		break;

	case IR_FNEG:
		if (is_wide)
			a64_f128_negate(isel, inst);
		else
			a64_fp_arith(isel, inst);

		break;

	case IR_FCMP:
		/* A comparison that fuses with its branch writes the branch as well. */
		branch = NULL;
		fused = a64_branch_fused(isel, inst, next);
		if (fused)
			branch = next;

		if (is_wide)
			a64_f128_compare(isel, inst, branch);
		else
			a64_fp_compare(isel, inst, branch);

		break;

	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		if (is_wide)
			a64_f128_convert(isel, inst);
		else
			a64_fp_convert(isel, inst);

		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "not a floating-point operation");
		break;
	}
}

/* Copies a float or double between V registers. */
static void
a64_fp_copy(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	/* A floating value is always in a register. */
	if (inst->a[0].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating copy of something that is not a register");

	result = isel->vreg_map[inst->result];
	source = isel->vreg_map[inst->a[0].u.vreg];
	size = ir_type_size(inst->type);
	a64_emit2(isel, A64_FMOV, cg_opd_reg(result, size), cg_opd_reg(source, size));
}

/* Lowers a floating constant: fmov of zero, or the bits through a general register. */
static void
a64_fp_const(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg bits_register;
	uint64_t bits;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* A float is the low 32 bits of the constant, a double all 64. */
	bits = inst->imm_low;
	if (size == 4)
		bits &= 0xffffffffU;

	/* Positive zero has no bits set, and fmov from the zero register makes it. */
	if (bits == 0) {
		a64_emit1(isel, A64_FMOV_ZERO, cg_opd_reg(result, size));
		return;
	}

	/* Any other value is made in a general register and moved across. */
	bits_register = a64_new_register(isel, A64_CLASS_GPR);
	a64_move_constant(isel, bits_register, bits, size);
	a64_emit2(isel, A64_FMOV_FROM_GPR, cg_opd_reg(result, size), cg_opd_reg(bits_register, size));
}

/* Loads a float, a double or a long double. */
static void
a64_fp_load(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	struct cg_operand destination;
	cg_reg result;
	unsigned size;

	/* A long double is copied into its slot. */
	if (inst->type == IR_F128) {
		source = a64_address(isel, &inst->a[0], inst->offset, 8);
		destination = cg_opd_slot((uint32_t)isel->f128_slot[inst->result], 0, 16);
		a64_copy_memory(isel, &destination, &source, 16);
		return;
	}

	/* A float or double is loaded into its V register. */
	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	source = a64_load_store_address(isel, inst, isel->current_inst_id, size);
	a64_emit2(isel, A64_LDR_FP, cg_opd_reg(result, size), source);
}

/* Stores a float, a double or a long double. */
static void
a64_fp_store(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	struct cg_operand destination;
	cg_reg value;
	int32_t slot;
	unsigned size;

	/* A long double is copied out of its slot. */
	if (inst->type == IR_F128) {
		slot = a64_f128_slot_of(isel, &inst->a[1]);
		source = cg_opd_slot((uint32_t)slot, 0, 16);
		destination = a64_address(isel, &inst->a[0], inst->offset, 8);
		a64_copy_memory(isel, &destination, &source, 16);
		return;
	}

	/* A float or double is stored from its V register. */
	if (inst->a[1].kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "floating store of something that is not a register");

	value = isel->vreg_map[inst->a[1].u.vreg];
	size = ir_type_size(inst->type);
	destination = a64_load_store_address(isel, inst, isel->current_inst_id, size);
	a64_emit2(isel, A64_STR_FP, cg_opd_reg(value, size), destination);
}

/* Lowers FP addition, subtraction, multiplication, division and negation. */
static void
a64_fp_arith(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg left;
	cg_reg right;
	unsigned size;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	left = isel->vreg_map[inst->a[0].u.vreg];
	size = ir_type_size(inst->type);

	/* A negation flips the sign bit and has one source. */
	if (inst->op == IR_FNEG) {
		a64_emit2(isel, A64_FNEG, cg_opd_reg(result, size), cg_opd_reg(left, size));
		return;
	}

	/* The other four take two sources, and the instruction is the operation's own. */
	right = isel->vreg_map[inst->a[1].u.vreg];
	opcode = A64_FADD;
	if (inst->op == IR_FSUB)
		opcode = A64_FSUB;
	else if (inst->op == IR_FMUL)
		opcode = A64_FMUL;
	else if (inst->op == IR_FDIV)
		opcode = A64_FDIV;

	a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_reg(right, size));
}

/* Lowers an FP comparison, fused with its branch when branch is not NULL. */
static void
a64_fp_compare(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	cg_reg left;
	cg_reg right;
	unsigned size;

	left = isel->vreg_map[inst->a[0].u.vreg];
	right = isel->vreg_map[inst->a[1].u.vreg];
	size = ir_type_size(inst->type);

	/* The comparison sets the flags, and one condition reads them. */
	a64_emit2(isel, A64_FCMP, cg_opd_reg(left, size), cg_opd_reg(right, size));
	a64_fp_finish_compare(isel, inst, branch, a64_fcmp_condition[inst->cond - IR_FEQ]);
}

/* Ends a comparison that has set the flags: the value of the condition, or the branch that tests it. */
static void
a64_fp_finish_compare(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch,
	unsigned condition)
{
	cg_reg result;

	/* The value of the comparison. */
	if (branch == NULL) {
		result = isel->vreg_map[inst->result];
		a64_emit2(isel, A64_CSET, cg_opd_reg(result, 4), cg_opd_imm((int64_t)condition, 4));
		return;
	}

	/* The branch goes to the true block on the condition and to the false block otherwise. */
	a64_emit2(isel, A64_BCOND, cg_opd_imm((int64_t)condition, 4), cg_opd_block(a64_ir_block(isel, branch->a[1].u.block)));
	a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, branch->a[2].u.block)));
}

/* Lowers conversions between integers, float and double. */
static void
a64_fp_convert(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	cg_reg extended;
	unsigned result_size;
	unsigned source_size;
	int is_signed;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];

	/* An integer to a float or double: scvtf or ucvtf of the integer register. */
	if (inst->op == IR_SITOFP || inst->op == IR_UITOFP) {
		is_signed = (inst->op == IR_SITOFP);
		source = a64_value(isel, &inst->a[0], inst->from_type);
		source_size = a64_reg_size(inst->from_type);

		/* A byte or a halfword has undefined upper bits, so it is extended first. */
		if (inst->from_type == IR_I8 || inst->from_type == IR_I16) {
			extended = a64_new_register(isel, A64_CLASS_GPR);
			a64_extend_register(isel, extended, source, inst->from_type, is_signed);
			source = extended;
		}

		opcode = A64_UCVTF;
		if (is_signed)
			opcode = A64_SCVTF;

		a64_emit2(isel, opcode, cg_opd_reg(result, ir_type_size(inst->type)), cg_opd_reg(source, source_size));
		return;
	}

	source = isel->vreg_map[inst->a[0].u.vreg];

	/* A float or double to an integer: fcvtzs or fcvtzu round toward zero into a w or x register. */
	if (inst->op == IR_FPTOSI || inst->op == IR_FPTOUI) {
		opcode = A64_FCVTZU;
		if (inst->op == IR_FPTOSI)
			opcode = A64_FCVTZS;

		result_size = a64_reg_size(inst->type);
		a64_emit2(isel, opcode, cg_opd_reg(result, result_size), cg_opd_reg(source, ir_type_size(inst->from_type)));
		return;
	}

	/* Float to double or double to float: fcvt. */
	a64_emit2(isel, A64_FCVT, cg_opd_reg(result, ir_type_size(inst->type)), cg_opd_reg(source, ir_type_size(inst->from_type)));
}

/*
 * Calls a binary128 helper with arguments and a result in slots.
 *
 * Each argument slot is loaded whole into q0, q1 in order.  gpr_mask and
 * fpr_mask name registers the caller has already set for the call.  The
 * result is a long double stored from q0, a float or double moved from v0,
 * an integer moved from w0 or x0, or none for a type of void.
 */
static void
a64_f128_call(
	struct a64_isel *isel,
	uint32_t runtime_symbol,
	const int32_t *argument_slots,
	unsigned argument_count,
	enum ir_type result_type,
	cg_reg result,
	int32_t result_slot,
	unsigned gpr_mask,
	unsigned fpr_mask)
{
	struct cg_operand source;
	struct cg_operand destination;
	unsigned number;
	unsigned size;

	/* Each long double argument goes whole into the next V register. */
	for (number = 0;
	     number < argument_count;
	     number++) {
		source = cg_opd_slot((uint32_t)argument_slots[number], 0, 16);
		a64_emit2(isel, A64_LDR_FP, cg_opd_reg((cg_reg)(A64_V0 + number), 16), source);
		fpr_mask |= 1U << number;
	}

	/* Calls the helper. */
	a64_emit_call(isel, cg_opd_sym(runtime_symbol + 1, 0, CG_REF_CALL), gpr_mask, fpr_mask, 0, 0);

	/* Takes the result out of the register it came back in. */
	if (result_type == IR_VOID)
		return;

	if (result_type == IR_F128) {
		destination = cg_opd_slot((uint32_t)result_slot, 0, 16);
		a64_emit2(isel, A64_STR_FP, cg_opd_reg(A64_V0, 16), destination);
		return;
	}

	if (ir_type_is_float(result_type)) {
		size = ir_type_size(result_type);
		a64_emit2(isel, A64_FMOV, cg_opd_reg(result, size), cg_opd_reg(A64_V0, size));
		return;
	}

	size = a64_reg_size(result_type);
	a64_emit2(isel, A64_MOV, cg_opd_reg(result, size), cg_opd_reg(A64_X0, size));
}

/* Returns the module symbol of a runtime helper. */
static uint32_t
a64_runtime_symbol(
	struct a64_isel *isel,
	const char *name)
{
	uint32_t symbol;

	/* The module put the helper in when it was made. */
	symbol = ir_module_runtime_symbol(isel->module, name);

	/* Succeeded: the module symbol. */
	return symbol;
}

/* Returns the name of the helper of a role. */
static const char *
a64_f128_helper_name(
	unsigned role)
{
	unsigned number;

	/* Searches the table up to its terminating row. */
	for (number = 0;
	     a64_f128_helpers[number].name != NULL;
	     number++) {
		if (a64_f128_helpers[number].role == role)
			return a64_f128_helpers[number].name;
	}

	zc_internal_error(__FILE__, __LINE__, "no binary128 helper for a role");
	return NULL;
}

/* Returns the slot of the long double that a register operand names. */
static int32_t
a64_f128_slot_of(
	const struct a64_isel *isel,
	const struct ir_operand *operand)
{
	/* A long double is always a register of the IR function, kept in a slot. */
	if (operand->kind != IR_OPD_VREG || isel->f128_slot[operand->u.vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "long double operand without a slot");

	return isel->f128_slot[operand->u.vreg];
}

/* Lowers binary128 arithmetic through the helpers. */
static void
a64_f128_arith(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	int32_t slots[2];
	unsigned role;
	uint32_t symbol;

	role = A64_F128_ADD;
	if (inst->op == IR_FSUB)
		role = A64_F128_SUB;
	else if (inst->op == IR_FMUL)
		role = A64_F128_MUL;
	else if (inst->op == IR_FDIV)
		role = A64_F128_DIV;

	/* The left operand goes in q0 and the right in q1, so that a difference or quotient has its operands the right way round. */
	slots[0] = a64_f128_slot_of(isel, &inst->a[0]);
	slots[1] = a64_f128_slot_of(isel, &inst->a[1]);
	symbol = a64_runtime_symbol(isel, a64_f128_helper_name(role));
	a64_f128_call(isel, symbol, slots, 2, IR_F128, CG_REG_NONE, isel->f128_slot[inst->result], 0, 0);
}

/* Lowers a binary128 comparison through the helpers. */
static void
a64_f128_compare(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	int32_t slots[2];
	cg_reg status;
	unsigned role;
	uint32_t symbol;

	role = a64_f128_compare_roles[inst->cond - IR_FEQ];
	slots[0] = a64_f128_slot_of(isel, &inst->a[0]);
	slots[1] = a64_f128_slot_of(isel, &inst->a[1]);

	/* The helper returns a status in w0, which is compared with zero. */
	status = a64_new_register(isel, A64_CLASS_GPR);
	symbol = a64_runtime_symbol(isel, a64_f128_helper_name(role));
	a64_f128_call(isel, symbol, slots, 2, IR_I32, status, -1, 0, 0);
	a64_emit2(isel, A64_CMP, cg_opd_reg(status, 4), cg_opd_imm(0, 4));
	a64_fp_finish_compare(isel, inst, branch, a64_f128_compare_conditions[inst->cond - IR_FEQ]);
}

/* Puts an integer operand in w0 or x0 as the helper expects it: a byte or halfword extended to 32 bits by its sign or by zero. */
static void
a64_f128_place_integer(
	struct a64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	uint64_t bits;
	uint64_t sign_bit;
	cg_reg source;

	/* A register of a byte or halfword is extended into x0. */
	if (operand->kind == IR_OPD_VREG && (type == IR_I8 || type == IR_I16)) {
		source = isel->vreg_map[operand->u.vreg];
		a64_extend_register(isel, A64_X0, source, type, is_signed);
		return;
	}

	/* A constant of a byte or halfword is extended at compile time. */
	if (operand->kind == IR_OPD_IMM && (type == IR_I8 || type == IR_I16)) {
		bits = operand->u.imm & a64_type_mask(type);
		sign_bit = (a64_type_mask(type) >> 1) + 1;
		if (is_signed && (bits & sign_bit) != 0)
			bits |= ~a64_type_mask(type);

		a64_move_constant(isel, A64_X0, bits & 0xffffffffU, 4);
		return;
	}

	/* Any other integer is moved as it is. */
	a64_load_scalar_into(isel, A64_X0, operand, type);
}

/* Lowers conversions to and from binary128 through the helpers. */
static void
a64_f128_convert(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	int32_t slots[1];
	cg_reg result;
	cg_reg source;
	unsigned role;
	unsigned size;
	uint32_t symbol;
	int is_signed;

	/* The helpers of the first two kinds take no long double argument; the slot stands only where a long double is read. */
	slots[0] = -1;

	/* Float or double to long double: the value goes in v0. */
	if (inst->op == IR_FPEXT) {
		size = ir_type_size(inst->from_type);
		source = isel->vreg_map[inst->a[0].u.vreg];
		a64_emit2(isel, A64_FMOV, cg_opd_reg(A64_V0, size), cg_opd_reg(source, size));
		role = A64_F128_EXTEND_F32;
		if (inst->from_type == IR_F64)
			role = A64_F128_EXTEND_F64;

		symbol = a64_runtime_symbol(isel, a64_f128_helper_name(role));
		a64_f128_call(isel, symbol, slots, 0, IR_F128, CG_REG_NONE, isel->f128_slot[inst->result], 0, 1);
		return;
	}

	/* Integer to long double: the value goes in w0 or x0. */
	if (inst->op == IR_SITOFP || inst->op == IR_UITOFP) {
		is_signed = (inst->op == IR_SITOFP);
		a64_f128_place_integer(isel, &inst->a[0], inst->from_type, is_signed);
		if (is_signed && inst->from_type == IR_I64)
			role = A64_F128_FROM_I64;
		else if (is_signed)
			role = A64_F128_FROM_I32;
		else if (inst->from_type == IR_I64)
			role = A64_F128_FROM_U64;
		else
			role = A64_F128_FROM_U32;

		symbol = a64_runtime_symbol(isel, a64_f128_helper_name(role));
		a64_f128_call(isel, symbol, slots, 0, IR_F128, CG_REG_NONE, isel->f128_slot[inst->result], 1, 0);
		return;
	}

	/* The rest take a long double in q0 and return a float, a double or an integer. */
	slots[0] = a64_f128_slot_of(isel, &inst->a[0]);
	result = isel->vreg_map[inst->result];
	if (inst->op == IR_FPTRUNC) {
		role = A64_F128_TRUNCATE_F32;
		if (inst->type == IR_F64)
			role = A64_F128_TRUNCATE_F64;
	} else {
		if (inst->op == IR_FPTOSI && inst->type == IR_I64)
			role = A64_F128_TO_I64;
		else if (inst->op == IR_FPTOSI)
			role = A64_F128_TO_I32;
		else if (inst->type == IR_I64)
			role = A64_F128_TO_U64;
		else
			role = A64_F128_TO_U32;
	}

	symbol = a64_runtime_symbol(isel, a64_f128_helper_name(role));
	a64_f128_call(isel, symbol, slots, 1, inst->type, result, -1, 0, 0);
}

/*
 * Lowers binary128 negation by flipping the sign bit in memory.
 *
 * The value is copied and the upper eight bytes, where bit 127 of the
 * format is the sign, have bit 63 exclusive-ored; no call is made.
 */
static void
a64_f128_negate(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand upper;
	cg_reg word;
	int32_t result_slot;

	/* Copies the value into the result's slot. */
	result_slot = isel->f128_slot[inst->result];
	a64_f128_copy(isel, result_slot, a64_f128_slot_of(isel, &inst->a[0]));

	/* Flips the sign bit of the upper word in place. */
	upper = cg_opd_slot((uint32_t)result_slot, 8, 8);
	word = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_LDR, cg_opd_reg(word, 8), upper);
	a64_emit3(isel, A64_EOR, cg_opd_reg(word, 8), cg_opd_reg(word, 8), cg_opd_imm((int64_t)A64_F128_SIGN_BIT, 8));
	a64_emit2(isel, A64_STR, cg_opd_reg(word, 8), upper);
}

/* Copies a binary128 value between slots. */
static void
a64_f128_copy(
	struct a64_isel *isel,
	int32_t to_slot,
	int32_t from_slot)
{
	struct cg_operand destination;
	struct cg_operand source;

	/* Sixteen bytes through one general register, eight at a time. */
	destination = cg_opd_slot((uint32_t)to_slot, 0, 16);
	source = cg_opd_slot((uint32_t)from_slot, 0, 16);
	a64_copy_memory(isel, &destination, &source, 16);
}

/* Stores a binary128 constant into a slot. */
static void
a64_f128_store_constant(
	struct a64_isel *isel,
	int32_t slot,
	uint64_t low,
	uint64_t high)
{
	struct cg_operand memory;
	cg_reg word;
	uint64_t value;
	unsigned half;

	/* The lower eight bytes of the object come first and the upper eight after, the order of a little endian store. */
	for (half = 0;
	     half < 2;
	     half++) {
		value = low;
		if (half == 1)
			value = high;

		memory = cg_opd_slot((uint32_t)slot, (int64_t)(8 * half), 8);

		/* A word of zero is stored from the zero register. */
		if (value == 0) {
			a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, 8), memory);
			continue;
		}

		word = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, word, value, 8);
		a64_emit2(isel, A64_STR, cg_opd_reg(word, 8), memory);
	}
}
