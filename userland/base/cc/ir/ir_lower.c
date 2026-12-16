/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lowering of the operations a target cannot do in instructions.
 *
 * Software floating point and the 64-bit integer operations of 32-bit
 * targets become calls of the runtime functions (libgcc and compiler-rt
 * names), chosen by a table of rules of the module's target and features.
 * x86_64, arm64 and riscv64 have no rule: their modules pass through
 * unchanged.
 *
 * A rule names an operation, its types and the helper that does it.  It
 * applies to a target in one of two ways: always (the hardware lacks the
 * operation, or does it with a second rounding), or only when the module's
 * features say ZC_FEAT_SOFT_FLOAT (no floating-point instruction at all).
 * Each call has the helper's C signature: arguments of the helper's types
 * with no extension, a fixed argument list, and the instruction's own result
 * register.  A comparison calls the helper of its format and compares the
 * returned int with 0, which is how the helpers return a value that makes
 * every ordered comparison right and every comparison with a NaN false
 * except "not equal".  A conversion from or to a type narrower than 32 bits
 * widens or narrows around the 32-bit helper.  What a target does with an
 * operation that has no rule is its back end's business.
 *
 * An atomic operation wider than the target does in its own instructions
 * (zc_target_atomic_inline_max) becomes a call of the sized __atomic_*
 * function of the C library.  Those names are made when the call is written,
 * not listed by the target, so a module that uses no atomic operation keeps
 * every symbol number it had.
 *
 * The result must give the same answers in the interpreter as the module it
 * was made from, which has the instructions: the interpreter computes each
 * helper itself in the way the instruction does, and traps on the same
 * inputs (a zero divisor, the minimum divided by -1, a shift count of 64 or
 * more, a floating value that does not fit the integer).
 *
 * Values referenced: the function names of the tree's src/libc/compiler-runtime.c
 * and src/libc/softfloat.c, which follow the libgcc and compiler-rt names.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"

/* The set containing one architecture, for the rule table. */
#define LOWER_ARCH(arch) (1U << (unsigned)(arch))

/* The architectures with 32-bit registers, which lower the 64-bit integer operations. */
#define LOWER_ARCHES_32 (LOWER_ARCH(ZC_ARCH_I386) | LOWER_ARCH(ZC_ARCH_PPC32) | LOWER_ARCH(ZC_ARCH_M68K))

/* The architectures that accept the soft-float feature. */
#define LOWER_ARCHES_SOFT (LOWER_ARCH(ZC_ARCH_I386) | LOWER_ARCH(ZC_ARCH_M68K))

/* The architectures whose hardware lacks an unsigned conversion from or to a 64-bit integer. */
#define LOWER_ARCHES_UNSIGNED64 (LOWER_ARCH(ZC_ARCH_I386) | LOWER_ARCH(ZC_ARCH_PPC32) | LOWER_ARCH(ZC_ARCH_PPC64) | LOWER_ARCH(ZC_ARCH_M68K))

/* The architectures that call a helper for a signed conversion of a 64-bit integer to binary32. */
#define LOWER_ARCHES_SIGNED64_TO_F32 (LOWER_ARCH(ZC_ARCH_PPC32) | LOWER_ARCH(ZC_ARCH_PPC64) | LOWER_ARCH(ZC_ARCH_M68K))

/* The architectures that call a helper for every conversion between a 64-bit integer and floating point, and for a floating value to unsigned 32 bits. */
#define LOWER_ARCHES_FPU_NO_INT64 (LOWER_ARCH(ZC_ARCH_PPC32) | LOWER_ARCH(ZC_ARCH_M68K))

/* The architectures whose FPU lacks the unsigned 32-bit to floating conversion. */
#define LOWER_ARCHES_NO_UNSIGNED32 LOWER_ARCH(ZC_ARCH_M68K)

/* The number of conditions of a floating comparison. */
#define LOWER_COMPARE_COUNT 6U

/*
 * One rewrite: an operation on given types becomes a call of a runtime
 * function on the architectures that need it.
 *
 * A conversion is keyed by its result type (type) and operand type
 * (from_type); another operation by its operand type with from_type VOID.
 * A rule with no name is a floating comparison, whose helper depends on the
 * condition.  The table of rules lives for the whole run.
 */
struct lower_rule {
	enum ir_op op;
	enum ir_type type;
	enum ir_type from_type;
	unsigned arches_always;		/* architectures that use the helper whatever the features */
	unsigned arches_soft;		/* architectures that use it when the module has ZC_FEAT_SOFT_FLOAT */
	const char *name;
	enum ir_type result_type;
	unsigned arg_count;
	enum ir_type arg_types[2];
};

/*
 * The rules, in the order of the design's table: floating arithmetic and
 * comparison, format changes, conversions, then 64-bit integer operations.
 */
static const struct lower_rule lower_rules[] = {
	/* Floating arithmetic. */
	{ IR_FADD, IR_F32, IR_VOID, 0, LOWER_ARCHES_SOFT, "__addsf3", IR_F32, 2, { IR_F32, IR_F32 } },
	{ IR_FSUB, IR_F32, IR_VOID, 0, LOWER_ARCHES_SOFT, "__subsf3", IR_F32, 2, { IR_F32, IR_F32 } },
	{ IR_FMUL, IR_F32, IR_VOID, 0, LOWER_ARCHES_SOFT, "__mulsf3", IR_F32, 2, { IR_F32, IR_F32 } },
	{ IR_FDIV, IR_F32, IR_VOID, 0, LOWER_ARCHES_SOFT, "__divsf3", IR_F32, 2, { IR_F32, IR_F32 } },
	{ IR_FADD, IR_F64, IR_VOID, 0, LOWER_ARCHES_SOFT, "__adddf3", IR_F64, 2, { IR_F64, IR_F64 } },
	{ IR_FSUB, IR_F64, IR_VOID, 0, LOWER_ARCHES_SOFT, "__subdf3", IR_F64, 2, { IR_F64, IR_F64 } },
	{ IR_FMUL, IR_F64, IR_VOID, 0, LOWER_ARCHES_SOFT, "__muldf3", IR_F64, 2, { IR_F64, IR_F64 } },
	{ IR_FDIV, IR_F64, IR_VOID, 0, LOWER_ARCHES_SOFT, "__divdf3", IR_F64, 2, { IR_F64, IR_F64 } },

	/* Floating comparison: the helper depends on the condition. */
	{ IR_FCMP, IR_F32, IR_VOID, 0, LOWER_ARCHES_SOFT, NULL, IR_I32, 2, { IR_F32, IR_F32 } },
	{ IR_FCMP, IR_F64, IR_VOID, 0, LOWER_ARCHES_SOFT, NULL, IR_I32, 2, { IR_F64, IR_F64 } },

	/* Floating format changes. */
	{ IR_FPEXT, IR_F64, IR_F32, 0, LOWER_ARCHES_SOFT, "__extendsfdf2", IR_F64, 1, { IR_F32, IR_VOID } },
	{ IR_FPTRUNC, IR_F32, IR_F64, 0, LOWER_ARCHES_SOFT, "__truncdfsf2", IR_F32, 1, { IR_F64, IR_VOID } },

	/* Signed integer to floating. */
	{ IR_SITOFP, IR_F32, IR_I32, 0, LOWER_ARCHES_SOFT, "__floatsisf", IR_F32, 1, { IR_I32, IR_VOID } },
	{ IR_SITOFP, IR_F64, IR_I32, 0, LOWER_ARCHES_SOFT, "__floatsidf", IR_F64, 1, { IR_I32, IR_VOID } },
	{ IR_SITOFP, IR_F32, IR_I64, LOWER_ARCHES_SIGNED64_TO_F32, LOWER_ARCHES_SOFT, "__floatdisf", IR_F32, 1, { IR_I64, IR_VOID } },
	{ IR_SITOFP, IR_F64, IR_I64, LOWER_ARCHES_FPU_NO_INT64, LOWER_ARCHES_SOFT, "__floatdidf", IR_F64, 1, { IR_I64, IR_VOID } },

	/* Unsigned integer to floating. */
	{ IR_UITOFP, IR_F32, IR_I32, LOWER_ARCHES_NO_UNSIGNED32, LOWER_ARCHES_SOFT, "__floatunsisf", IR_F32, 1, { IR_I32, IR_VOID } },
	{ IR_UITOFP, IR_F64, IR_I32, LOWER_ARCHES_NO_UNSIGNED32, LOWER_ARCHES_SOFT, "__floatunsidf", IR_F64, 1, { IR_I32, IR_VOID } },
	{ IR_UITOFP, IR_F32, IR_I64, LOWER_ARCHES_UNSIGNED64, LOWER_ARCHES_SOFT, "__floatundisf", IR_F32, 1, { IR_I64, IR_VOID } },
	{ IR_UITOFP, IR_F64, IR_I64, LOWER_ARCHES_UNSIGNED64, LOWER_ARCHES_SOFT, "__floatundidf", IR_F64, 1, { IR_I64, IR_VOID } },

	/* Floating to signed integer. */
	{ IR_FPTOSI, IR_I32, IR_F32, 0, LOWER_ARCHES_SOFT, "__fixsfsi", IR_I32, 1, { IR_F32, IR_VOID } },
	{ IR_FPTOSI, IR_I32, IR_F64, 0, LOWER_ARCHES_SOFT, "__fixdfsi", IR_I32, 1, { IR_F64, IR_VOID } },
	{ IR_FPTOSI, IR_I64, IR_F32, LOWER_ARCHES_FPU_NO_INT64, LOWER_ARCHES_SOFT, "__fixsfdi", IR_I64, 1, { IR_F32, IR_VOID } },
	{ IR_FPTOSI, IR_I64, IR_F64, LOWER_ARCHES_FPU_NO_INT64, LOWER_ARCHES_SOFT, "__fixdfdi", IR_I64, 1, { IR_F64, IR_VOID } },

	/* Floating to unsigned integer. */
	{ IR_FPTOUI, IR_I32, IR_F32, LOWER_ARCHES_FPU_NO_INT64, LOWER_ARCHES_SOFT, "__fixunssfsi", IR_I32, 1, { IR_F32, IR_VOID } },
	{ IR_FPTOUI, IR_I32, IR_F64, LOWER_ARCHES_FPU_NO_INT64, LOWER_ARCHES_SOFT, "__fixunsdfsi", IR_I32, 1, { IR_F64, IR_VOID } },
	{ IR_FPTOUI, IR_I64, IR_F32, LOWER_ARCHES_UNSIGNED64, LOWER_ARCHES_SOFT, "__fixunssfdi", IR_I64, 1, { IR_F32, IR_VOID } },
	{ IR_FPTOUI, IR_I64, IR_F64, LOWER_ARCHES_UNSIGNED64, LOWER_ARCHES_SOFT, "__fixunsdfdi", IR_I64, 1, { IR_F64, IR_VOID } },

	/* 64-bit integer division, remainder and multiplication on 32-bit targets. */
	{ IR_SDIV, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__divdi3", IR_I64, 2, { IR_I64, IR_I64 } },
	{ IR_UDIV, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__udivdi3", IR_I64, 2, { IR_I64, IR_I64 } },
	{ IR_SREM, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__moddi3", IR_I64, 2, { IR_I64, IR_I64 } },
	{ IR_UREM, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__umoddi3", IR_I64, 2, { IR_I64, IR_I64 } },
	{ IR_MUL, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__muldi3", IR_I64, 2, { IR_I64, IR_I64 } },

	/* 64-bit shifts by a count that is not a constant: the count is an int. */
	{ IR_SHL, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__ashldi3", IR_I64, 2, { IR_I64, IR_I32 } },
	{ IR_LSHR, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__lshrdi3", IR_I64, 2, { IR_I64, IR_I32 } },
	{ IR_ASHR, IR_I64, IR_VOID, LOWER_ARCHES_32, 0, "__ashrdi3", IR_I64, 2, { IR_I64, IR_I32 } }
};

/*
 * The prefixes of the comparison helpers in the order of the conditions
 * IR_FEQ to IR_FGE; the format adds "sf2" or "df2".
 */
static const char *const lower_compare_prefixes[LOWER_COMPARE_COUNT] = {
	"__eq", "__ne", "__lt", "__le", "__gt", "__ge"
};

/*
 * The integer condition that tests the int a comparison helper returns, in
 * the order of the conditions IR_FEQ to IR_FGE: equal to 0, not equal to 0,
 * below 0, at most 0, above 0 and at least 0.
 */
static const enum ir_cond lower_compare_conditions[LOWER_COMPARE_COUNT] = {
	IR_EQ, IR_NE, IR_SLT, IR_SLE, IR_SGT, IR_SGE
};

static const struct lower_rule *find_rule(const struct ir_module *module, enum ir_op op, enum ir_type type, enum ir_type from_type);
static int lower_function(struct ir_module *module, struct ir_func *func);
static int module_has_omp_regions(const struct ir_module *module);
static int lower_block(struct ir_module *module, struct ir_func *func, uint32_t block_number);
static int lower_instruction(struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int emit_helper_call(struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst, const struct lower_rule *rule);
static int lower_compare(struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int lower_narrow_conversion(struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static int emit_runtime_call(struct ir_module *module, struct zc_vec *out, const struct ir_inst *inst, const char *name, enum ir_type result_type, ir_vreg result, unsigned arg_count, const struct ir_operand *values, const enum ir_type *types);
static int lower_atomic(struct ir_module *module, struct ir_func *func, struct zc_vec *out, const struct ir_inst *inst);
static void emit_call_symbol(struct ir_module *module, struct zc_vec *out, const struct ir_inst *inst, uint32_t symbol, enum ir_type result_type, ir_vreg result, unsigned arg_count, const struct ir_operand *values, const enum ir_type *types);
static uint32_t runtime_symbol(const struct ir_module *module, const char *name, const struct zc_loc *loc);
static struct ir_inst *push_inst(struct zc_vec *out, enum ir_op op, enum ir_type type, const struct zc_loc *loc);

/*
 * Rewrites the operations the module's target and features cannot do in
 * instructions into calls of the runtime functions: 0, or -1 after a diagnostic.
 *
 * Every function body is rewritten block by block.  A module of x86_64,
 * arm64 or riscv64, which has no rule, is not touched.
 */
int
ir_lower_run(
	struct ir_module *module)
{
	size_t symbol_number;
	struct ir_symbol *symbol;
	int status;
	int failed;

	/* A function with a region must have been outlined first; stopping here is better than making serial code. */
	if (module_has_omp_regions(module))
		zc_internal_error(__FILE__, __LINE__, "a function with an OpenMP region reached ir_lower_run before outlining");

	/* Walks every symbol and lowers the body of each defined function. */
	failed = 0;
	for (symbol_number = 0;
	     symbol_number < module->symbols.count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, (uint32_t)symbol_number);
		if (symbol->func == NULL)
			continue;

		status = lower_function(module, symbol->func);
		if (status != 0)
			failed = 1;
	}

	/* Reports that a rule needed a helper the target does not list. */
	if (failed)
		return -1;

	/* Succeeded: no operation of the module needs an instruction the target lacks. */
	return 0;
}

/* Tells whether a defined function of the module still holds an OpenMP region. */
static int
module_has_omp_regions(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;

	/* Looks at the body of each defined function. */
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* No function has a region. */
	return 0;
}

/*
 * Finds the rule that rewrites an operation on the module's target and
 * features, or NULL when the operation stays an instruction.
 */
static const struct lower_rule *
find_rule(
	const struct ir_module *module,
	enum ir_op op,
	enum ir_type type,
	enum ir_type from_type)
{
	const struct lower_rule *rule;
	unsigned arch_bit;
	size_t index;

	/* The architecture as a one-bit set, which the rules are written in. */
	arch_bit = LOWER_ARCH(module->target->arch);

	/* Looks for a rule of this operation and these types that applies here. */
	for (index = 0;
	     index < ZC_COUNTOF(lower_rules);
	     index++) {
		rule = &lower_rules[index];
		if (rule->op != op || rule->type != type || rule->from_type != from_type)
			continue;

		/* A rule of the hardware's limits applies whatever the features are. */
		if ((rule->arches_always & arch_bit) != 0)
			return rule;

		/* A rule of soft floating point applies only to a module that asks for it. */
		if ((module->features & ZC_FEAT_SOFT_FLOAT) != 0 && (rule->arches_soft & arch_bit) != 0)
			return rule;
	}

	/* Succeeded: no rule, the instruction stays. */
	return NULL;
}

/*
 * Lowers every block of one function.
 */
static int
lower_function(
	struct ir_module *module,
	struct ir_func *func)
{
	uint32_t block_number;
	int status;
	int failed;

	/* Lowers the blocks in order; a missing helper is reported and the rest still run. */
	failed = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		status = lower_block(module, func, block_number);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a helper was missing. */
	if (failed)
		return -1;

	/* Succeeded: the function holds no operation with a rule. */
	return 0;
}

/*
 * Rebuilds the instruction list of one block with the rewritten operations
 * in place of the originals.
 *
 * The block keeps its list when nothing in it needs rewriting.
 */
static int
lower_block(
	struct ir_module *module,
	struct ir_func *func,
	uint32_t block_number)
{
	struct ir_block *block;
	struct zc_vec out;
	struct ir_inst *copy;
	const struct ir_inst *inst;
	uint32_t index;
	uint32_t count;
	int changed;
	int status;

	/* Starts the new list; the old one stays whole until the walk is over. */
	block = ir_block_at(func, block_number);
	zc_vec_init(&out, sizeof(struct ir_inst));

	/* Copies each instruction, or rewrites it when a rule applies. */
	changed = 0;
	count = ir_inst_count(block);
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);

		status = lower_instruction(module, func, &out, inst);
		if (status < 0) {
			zc_vec_free(&out);
			return -1;
		}

		if (status > 0) {
			changed = 1;
			continue;
		}

		/* An instruction with no rule goes over as it is. */
		copy = zc_vec_push(&out);
		*copy = *inst;
	}

	/* Keeps the old list when nothing changed. */
	if (!changed) {
		zc_vec_free(&out);
		return 0;
	}

	/* Replaces the block's list with the rewritten one. */
	zc_vec_free(&block->insts);
	block->insts = out;

	/* Succeeded: the block is lowered. */
	return 0;
}

/*
 * Appends the rewrite of one instruction to out: 1 when it was rewritten, 0
 * when it has no rule (nothing was appended), -1 after a diagnostic.
 */
static int
lower_instruction(
	struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	const struct lower_rule *rule;

	/* Chooses the lowering by the operation. */
	switch (inst->op) {
	case IR_FCMP:
		/* A floating comparison calls the helper of its format and tests the int it returns. */
		rule = find_rule(module, inst->op, inst->type, IR_VOID);
		if (rule == NULL)
			return 0;

		return lower_compare(module, func, out, inst);

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		/* A shift by a constant stays an instruction, which every back end does in registers. */
		if (inst->a[1].kind == IR_OPD_IMM)
			return 0;

		rule = find_rule(module, inst->op, inst->type, IR_VOID);
		if (rule == NULL)
			return 0;

		return emit_helper_call(module, func, out, inst, rule);

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_MUL:
		/* Arithmetic is keyed by its operand type alone. */
		rule = find_rule(module, inst->op, inst->type, IR_VOID);
		if (rule == NULL)
			return 0;

		return emit_helper_call(module, func, out, inst, rule);

	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		/* A conversion is keyed by its result and operand types. */
		rule = find_rule(module, inst->op, inst->type, inst->from_type);
		if (rule != NULL)
			return emit_helper_call(module, func, out, inst, rule);

		/* A conversion with a narrow integer goes through the 32-bit helper. */
		return lower_narrow_conversion(module, func, out, inst);

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
		/* An atomic access wider than the target's instructions reaches the C library. */
		return lower_atomic(module, func, out, inst);

	default:
		/* Every other operation stays: the back ends do it, or it is not arithmetic. */
		return 0;
	}
}

/*
 * Rewrites an operation with a rule as a call of the rule's helper.
 *
 * The call keeps the instruction's result register and operands; the shift
 * count, which is as wide as the value in the IR, goes through a truncation
 * to the int the helper takes.
 */
static int
emit_helper_call(
	struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst,
	const struct lower_rule *rule)
{
	struct ir_operand values[2];
	struct ir_inst *truncation;
	ir_vreg count;
	int status;

	/* The helper's arguments are the instruction's operands. */
	values[0] = inst->a[0];
	values[1] = inst->a[1];

	/* A shift passes its count to the helper as an int, so the wider count is cut down first. */
	if (rule->arg_count == 2 && rule->arg_types[1] == IR_I32 && inst->type == IR_I64) {
		count = ir_vreg_new(func, IR_I32);
		truncation = push_inst(out, IR_TRUNC, IR_I32, &inst->loc);
		truncation->from_type = IR_I64;
		truncation->result = count;
		truncation->a[0] = inst->a[1];
		values[1] = ir_opd_vreg(count);
	}

	/* Calls the helper in place of the instruction. */
	status = emit_runtime_call(module, out, inst, rule->name, rule->result_type, inst->result, rule->arg_count, values, rule->arg_types);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is rewritten. */
	return 1;
}

/*
 * Rewrites a floating comparison as a call of the format's helper for the
 * condition and an integer comparison of the returned int with 0.
 */
static int
lower_compare(
	struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	char name[16];
	struct ir_operand values[2];
	enum ir_type types[2];
	struct ir_inst *compare;
	unsigned condition_index;
	const char *suffix;
	ir_vreg returned;
	int status;

	/* The condition's position among the six decides the helper and the integer test. */
	condition_index = (unsigned)inst->cond - (unsigned)IR_FEQ;
	if (condition_index >= LOWER_COMPARE_COUNT)
		zc_internal_error(__FILE__, __LINE__, "floating comparison with a condition of another kind");

	/* The helper's name: the condition's prefix and the format's suffix. */
	suffix = "sf2";
	if (inst->type == IR_F64)
		suffix = "df2";

	strcpy(name, lower_compare_prefixes[condition_index]);
	strcat(name, suffix);

	/* Calls the helper on the two operands; it returns an int in a new register. */
	values[0] = inst->a[0];
	values[1] = inst->a[1];
	types[0] = inst->type;
	types[1] = inst->type;
	returned = ir_vreg_new(func, IR_I32);
	status = emit_runtime_call(module, out, inst, name, IR_I32, returned, 2, values, types);
	if (status != 0)
		return -1;

	/* Tests the returned int against 0 with the condition that makes the comparison true. */
	compare = push_inst(out, IR_ICMP, IR_I32, &inst->loc);
	compare->cond = lower_compare_conditions[condition_index];
	compare->result = inst->result;
	compare->a[0] = ir_opd_vreg(returned);
	compare->a[1] = ir_opd_imm(0);

	/* Succeeded: the comparison is rewritten. */
	return 1;
}

/*
 * Rewrites a conversion between floating point and an 8- or 16-bit integer
 * through the helper of the 32-bit integer: 1 when it was rewritten, 0 when
 * the 32-bit conversion has no rule either, -1 after a diagnostic.
 *
 * An integer to floating conversion extends the operand to 32 bits first; a
 * floating to integer conversion truncates the 32-bit result after.
 */
static int
lower_narrow_conversion(
	struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	const struct lower_rule *rule;
	struct ir_operand values[2];
	struct ir_inst *step;
	ir_vreg widened;
	ir_vreg wide_result;
	int status;

	/* Chooses the direction: an integer operand is extended, an integer result is truncated. */
	switch (inst->op) {
	case IR_SITOFP:
	case IR_UITOFP:
		/* Only an operand narrower than 32 bits goes through the helper of the 32-bit integer. */
		if (inst->from_type != IR_I8 && inst->from_type != IR_I16)
			return 0;

		rule = find_rule(module, inst->op, inst->type, IR_I32);
		if (rule == NULL)
			return 0;

		/* Extends the operand with the sign or with zeros, as the conversion reads it. */
		widened = ir_vreg_new(func, IR_I32);
		if (inst->op == IR_SITOFP)
			step = push_inst(out, IR_SEXT, IR_I32, &inst->loc);
		else
			step = push_inst(out, IR_ZEXT, IR_I32, &inst->loc);

		step->from_type = inst->from_type;
		step->result = widened;
		step->a[0] = inst->a[0];

		/* Calls the helper on the extended value; its result is the instruction's. */
		values[0] = ir_opd_vreg(widened);
		values[1] = ir_opd_none();
		status = emit_runtime_call(module, out, inst, rule->name, rule->result_type, inst->result, rule->arg_count, values, rule->arg_types);
		if (status != 0)
			return -1;

		/* Succeeded: the conversion is rewritten. */
		return 1;

	case IR_FPTOSI:
	case IR_FPTOUI:
		/* Only a result narrower than 32 bits goes through the helper of the 32-bit integer. */
		if (inst->type != IR_I8 && inst->type != IR_I16)
			return 0;

		rule = find_rule(module, inst->op, IR_I32, inst->from_type);
		if (rule == NULL)
			return 0;

		/* Calls the helper into a 32-bit register. */
		wide_result = ir_vreg_new(func, IR_I32);
		values[0] = inst->a[0];
		values[1] = ir_opd_none();
		status = emit_runtime_call(module, out, inst, rule->name, rule->result_type, wide_result, rule->arg_count, values, rule->arg_types);
		if (status != 0)
			return -1;

		/* Cuts the 32-bit result down to the instruction's type. */
		step = push_inst(out, IR_TRUNC, inst->type, &inst->loc);
		step->from_type = IR_I32;
		step->result = inst->result;
		step->a[0] = ir_opd_vreg(wide_result);

		/* Succeeded: the conversion is rewritten. */
		return 1;

	default:
		/* A format change between floating types has no narrow form. */
		return 0;
	}
}

/*
 * The names of the sized library functions of the read-modify-write
 * operations, in the order of enum ir_rmw_op.
 */
static const char *const lower_rmw_names[] = {
	"exchange", "fetch_add", "fetch_sub", "fetch_and", "fetch_or", "fetch_xor"
};

/*
 * Rewrites an atomic operation wider than the target's instructions as a
 * call of the library's function of the same size: 1 when it was rewritten,
 * 0 when the target does it in instructions (or the type is not an integer).
 *
 * The functions take the object's address, the values, and the memory
 * order as an int equal to the enumeration value (C17 7.17.3 and the
 * library's __ATOMIC_* agree).  A compare-exchange returns a _Bool, which the
 * call takes as an I8 and widens to the I32 truth value of the instruction.
 */
static int
lower_atomic(
	struct ir_module *module,
	struct ir_func *func,
	struct zc_vec *out,
	const struct ir_inst *inst)
{
	char name[40];
	struct ir_operand values[5];
	enum ir_type types[5];
	struct ir_inst *widen;
	enum ir_type pointer;
	const char *operation;
	unsigned width;
	unsigned size;
	uint32_t symbol;
	ir_vreg flag;

	/* An integer access no wider than the target's instructions stays an instruction. */
	if (!ir_type_is_int(inst->type))
		return 0;

	size = ir_type_size(inst->type);
	width = zc_target_atomic_inline_max(module->target, module->features);
	if (size <= width)
		return 0;

	/* The address comes first in every function, the order last. */
	pointer = ir_pointer_type(module);
	values[0] = inst->a[0];
	types[0] = pointer;

	switch (inst->op) {
	case IR_ATOMIC_LOAD:
		operation = "load";
		values[1] = ir_opd_imm((uint64_t)inst->order);
		types[1] = IR_I32;
		break;

	case IR_ATOMIC_STORE:
		operation = "store";
		values[1] = inst->a[1];
		types[1] = inst->type;
		values[2] = ir_opd_imm((uint64_t)inst->order);
		types[2] = IR_I32;
		break;

	case IR_ATOMIC_RMW:
		operation = lower_rmw_names[inst->rmw_op];
		values[1] = inst->a[1];
		types[1] = inst->type;
		values[2] = ir_opd_imm((uint64_t)inst->order);
		types[2] = IR_I32;
		break;

	default:
		/* A compare-exchange: the object, the expected value's address, the desired value and the two orders. */
		operation = "compare_exchange";
		values[1] = inst->a[1];
		types[1] = pointer;
		values[2] = inst->a[2];
		types[2] = inst->type;
		values[3] = ir_opd_imm((uint64_t)inst->order);
		types[3] = IR_I32;
		values[4] = ir_opd_imm((uint64_t)inst->failure_order);
		types[4] = IR_I32;
		break;
	}

	/* The function's symbol is made now, so it follows every symbol the module had. */
	snprintf(name, sizeof(name), "__atomic_%s_%u", operation, size);
	symbol = ir_symbol_get(module, name, IR_SYM_FUNCTION);

	/* A compare-exchange takes the library's _Bool in an I8 and widens it. */
	if (inst->op == IR_CMPXCHG) {
		flag = ir_vreg_new(func, IR_I8);
		emit_call_symbol(module, out, inst, symbol, IR_I8, flag, 5, values, types);
		widen = push_inst(out, IR_ZEXT, IR_I32, &inst->loc);
		widen->from_type = IR_I8;
		widen->result = inst->result;
		widen->a[0] = ir_opd_vreg(flag);
		return 1;
	}

	/* A store returns nothing. */
	if (inst->op == IR_ATOMIC_STORE) {
		emit_call_symbol(module, out, inst, symbol, IR_VOID, 0, 3, values, types);
		return 1;
	}

	/* The others return the value of the object's type: the loaded or the old value. */
	emit_call_symbol(module, out, inst, symbol, inst->type, inst->result, (inst->op == IR_ATOMIC_LOAD) ? 2 : 3, values, types);

	/* Succeeded: the operation is a call. */
	return 1;
}

/*
 * Appends a call of the runtime function name: arguments of the given
 * types with no extension, a fixed argument list, and the result register.
 * Returns 0, or -1 after a diagnostic when the target does not list the
 * function.
 */
static int
emit_runtime_call(
	struct ir_module *module,
	struct zc_vec *out,
	const struct ir_inst *inst,
	const char *name,
	enum ir_type result_type,
	ir_vreg result,
	unsigned arg_count,
	const struct ir_operand *values,
	const enum ir_type *types)
{
	uint32_t symbol;

	/* Finds the helper's symbol, which the module holds from its start. */
	symbol = runtime_symbol(module, name, &inst->loc);
	if (symbol == IR_NONE)
		return -1;

	/* Appends the call of that symbol. */
	emit_call_symbol(module, out, inst, symbol, result_type, result, arg_count, values, types);

	/* Succeeded: the call is appended. */
	return 0;
}

/*
 * Appends a direct call of a function symbol: prototyped, fixed, with
 * arguments of the given types and no extension, at the location of the
 * instruction it stands for.
 */
static void
emit_call_symbol(
	struct ir_module *module,
	struct zc_vec *out,
	const struct ir_inst *inst,
	uint32_t symbol,
	enum ir_type result_type,
	ir_vreg result,
	unsigned arg_count,
	const struct ir_operand *values,
	const enum ir_type *types)
{
	struct ir_call *call;
	struct ir_inst *call_inst;
	unsigned arg_number;

	/* Describes the call: a direct call of a prototyped function with exactly these arguments. */
	call = ir_call_new(module, arg_count);
	call->callee = ir_opd_global(symbol, 0);
	call->ret_type = result_type;
	for (arg_number = 0;
	     arg_number < arg_count;
	     arg_number++) {
		call->args[arg_number].value = values[arg_number];
		call->args[arg_number].type = types[arg_number];
		call->args[arg_number].ext = IR_EXT_NONE;
	}

	/* Appends the call instruction with the original's location. */
	call_inst = push_inst(out, IR_CALL, result_type, &inst->loc);
	call_inst->result = result;
	call_inst->call = call;
}

/*
 * Returns the number of the symbol of a runtime function the target lists,
 * or IR_NONE after a diagnostic when it does not.
 */
static uint32_t
runtime_symbol(
	const struct ir_module *module,
	const char *name,
	const struct zc_loc *loc)
{
	const char *const *runtime;
	uint32_t symbol;
	int difference;

	/* Looks for the name among the functions the target lists. */
	runtime = module->target->runtime_functions;
	while (runtime != NULL && *runtime != NULL) {
		difference = strcmp(*runtime, name);
		if (difference == 0) {
			/* The module put every listed function in when it was initialized. */
			symbol = ir_symbol_find(module, name);
			if (symbol == IR_NONE)
				zc_internal_error(__FILE__, __LINE__, "runtime function symbol is missing");

			/* Succeeded: the symbol of the helper. */
			return symbol;
		}

		runtime++;
	}

	/* The rule needs a helper the target does not provide: the module cannot be lowered. */
	zc_error(module->diag, loc, "the %s target has no runtime function %s", module->target->name, name);
	return IR_NONE;
}

/*
 * Appends a zeroed instruction of the operation and type, with the
 * location, to out and returns it; the caller fills the rest.
 */
static struct ir_inst *
push_inst(
	struct zc_vec *out,
	enum ir_op op,
	enum ir_type type,
	const struct zc_loc *loc)
{
	struct ir_inst *inst;

	/* The vector hands out a zero-filled item. */
	inst = zc_vec_push(out);
	inst->op = op;
	inst->type = type;
	inst->loc = *loc;

	/* Succeeded: the new instruction. */
	return inst;
}
