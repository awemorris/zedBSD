/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rewrite of 128-bit integers into 64-bit halves.
 *
 * The front end writes a 128-bit integer as an IR_I128 register.  This pass
 * runs at the end of the translation of a unit and gives each such register
 * two IR_I64 registers, the low half (which keeps the register's number) and
 * the high half, then rewrites every instruction that touches one into
 * instructions on the halves.  Nothing after it, from the verifier to the
 * three back ends and the interpreter, knows a 128-bit type.
 *
 * What cannot be done in a few 64-bit instructions is a call of the
 * runtime's functions (division, remainder and the conversions to and from
 * floating point).  A 128-bit parameter, result or argument crosses a call
 * as an aggregate of 16 bytes aligned to 16 with two 64-bit leaves; on
 * x86_64, arm64 and riscv64 the calling conventions place such an aggregate
 * in the registers and stack words that they give an __int128, so the
 * layout is the ABI's.
 *
 * The pass changes no block structure: it replaces the instructions of each
 * block and adds nothing but registers and frame slots.  An instruction that
 * names no 128-bit value is copied unchanged.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"

/* The low 32 bits of a 64-bit value, for the multiplication by halves. */
#define WIDE_LOW_HALF ((uint64_t)0xffffffffUL)

/* Provenance bits of a 128-bit value's high 64 bits. */
#define WIDE_HIGH_ZERO	1U
#define WIDE_HIGH_SIGN	2U

/*
 * One 128-bit value as two operands: each a register or an immediate of
 * 64 bits.
 */
struct wide_value {
	struct ir_operand low;
	struct ir_operand high;
};

/*
 * One argument of a runtime function call: a 128-bit value passed as an
 * aggregate, or a scalar passed as it is.
 */
struct wide_argument {
	int is_wide;
	struct wide_value value;
	struct ir_operand scalar;
	enum ir_type type;
};

/*
 * A 128-bit parameter of the function being rewritten: the slot the back
 * end fills it into and the register that holds the value in the body.
 */
struct wide_parameter {
	uint32_t slot;
	ir_vreg vreg;
};

/*
 * The state of the rewrite of one function.
 *
 * It lives from the start of the rewrite of the function to its end.  high
 * maps the number of a register that held a 128-bit value to the register
 * that holds its high half (0 for every other register, including the
 * registers the pass makes).
 */
struct wide_context {
	struct ir_module *module;
	struct ir_func *func;
	struct zc_vec *out;
	const struct zc_loc *loc;
	const struct ir_agg *layout;
	ir_vreg *high;
	unsigned char *origin;
	ir_vreg high_count;
	int wide_mul;
	uint32_t return_slot;
	uint32_t call_slot;
	struct zc_vec argument_slots;
	int64_t low_offset;
	int64_t high_offset;
	enum ir_type pointer;
};

/*
 * The helper function names of the conversions between 128-bit integers and
 * the four floating types, in the order F32, F64, F80, F128.
 */
static const char *const wide_float_names[4] = { "sf", "df", "xf", "tf" };

static int function_uses_wide(const struct ir_func *func);
static int instruction_uses_wide(const struct wide_context *context, const struct ir_inst *inst);
static int lower_function(struct ir_module *module, struct ir_func *func, int in_range);
static void compute_wide_origins(struct wide_context *context);
static unsigned operand_high_flags(const struct wide_context *context, const struct ir_operand *operand, const struct wide_value *value);
static void lower_block(struct wide_context *context, uint32_t block_number, const struct zc_vec *parameters);
static void lower_instruction(struct wide_context *context, const struct ir_inst *inst);
static void lower_parameters(struct wide_context *context, const struct zc_vec *parameters);
static void lower_add_sub(struct wide_context *context, const struct ir_inst *inst);
static void lower_negate(struct wide_context *context, const struct ir_inst *inst);
static void lower_bitwise(struct wide_context *context, const struct ir_inst *inst);
static void lower_multiply(struct wide_context *context, const struct ir_inst *inst);
static void lower_shift(struct wide_context *context, const struct ir_inst *inst);
static void shift_left_constant(struct wide_context *context, struct wide_value value, unsigned count, struct wide_value *result);
static void shift_right_constant(struct wide_context *context, struct wide_value value, unsigned count, int arithmetic, struct wide_value *result);
static void shift_variable(struct wide_context *context, enum ir_op op, struct wide_value value, struct ir_operand count_operand, struct wide_value *result);
static void lower_compare(struct wide_context *context, const struct ir_inst *inst);
static void lower_extend(struct wide_context *context, const struct ir_inst *inst);
static void lower_truncate(struct wide_context *context, const struct ir_inst *inst);
static void lower_constant(struct wide_context *context, const struct ir_inst *inst);
static void lower_load(struct wide_context *context, const struct ir_inst *inst);
static void lower_store(struct wide_context *context, const struct ir_inst *inst);
static void lower_return(struct wide_context *context, const struct ir_inst *inst);
static void lower_call(struct wide_context *context, const struct ir_inst *inst);
static void lower_division(struct wide_context *context, const struct ir_inst *inst);
static void lower_int_to_float(struct wide_context *context, const struct ir_inst *inst);
static void lower_float_to_int(struct wide_context *context, const struct ir_inst *inst);
static void lower_vaarg(struct wide_context *context, const struct ir_inst *inst);
static struct ir_operand emit_helper_call(struct wide_context *context, const char *name, const struct wide_argument *arguments, unsigned argument_count, enum ir_type result_type, ir_vreg result);
static struct ir_operand store_wide_argument(struct wide_context *context, unsigned slot_index, struct wide_value value);
static uint32_t argument_slot(struct wide_context *context, unsigned index);
static uint32_t call_result_slot(struct wide_context *context);
static ir_vreg high_register(const struct wide_context *context, ir_vreg vreg);
static void assign_wide(struct wide_context *context, ir_vreg result, struct wide_value value);
static void split_operand(const struct wide_context *context, const struct ir_operand *operand, struct wide_value *value);
static int is_wide_vreg(const struct wide_context *context, ir_vreg vreg);
static struct ir_operand count_operand(struct wide_context *context, const struct ir_operand *operand);
static struct ir_inst *push_inst(struct wide_context *context, enum ir_op op, enum ir_type type);
static ir_vreg new_vreg(struct wide_context *context, enum ir_type type);
static struct ir_operand vreg_operand(ir_vreg vreg);
static int fold_binary(enum ir_op op, enum ir_type type, struct ir_operand left, struct ir_operand right, struct ir_operand *folded);
static struct ir_operand emit_binary(struct wide_context *context, enum ir_op op, enum ir_type type, struct ir_operand left, struct ir_operand right);
static void emit_binary_to(struct wide_context *context, enum ir_op op, enum ir_type type, ir_vreg result, struct ir_operand left, struct ir_operand right);
static struct ir_operand emit_unary(struct wide_context *context, enum ir_op op, enum ir_type type, struct ir_operand value);
static struct ir_operand emit_compare(struct wide_context *context, enum ir_cond cond, struct ir_operand left, struct ir_operand right);
static struct ir_operand emit_convert(struct wide_context *context, enum ir_op op, enum ir_type to, enum ir_type from, struct ir_operand value);
static void emit_copy_to(struct wide_context *context, enum ir_type type, ir_vreg result, struct ir_operand value);
static ir_vreg emit_load_half(struct wide_context *context, ir_vreg result, struct ir_operand address, int64_t offset, unsigned align, unsigned flags);
static void emit_store_half(struct wide_context *context, struct ir_operand address, int64_t offset, struct ir_operand value, unsigned align, unsigned flags);
static struct ir_operand emit_slotaddr(struct wide_context *context, uint32_t slot);
static unsigned half_align(unsigned align);
static uint64_t type_mask(enum ir_type type);

/*
 * Rewrites every 128-bit integer of the module into 64-bit halves.
 *
 * Every defined function that names a 128-bit value is rewritten block by
 * block.  A function that holds an OpenMP region and uses 128-bit integers
 * is refused with a diagnostic.
 */
int
ir_wide_run(
	struct ir_module *module)
{
	struct ir_symbol *symbol;
	size_t symbol_number;
	uint32_t function_number;
	int in_range;
	int status;
	int failed;

	/* Rewrites the body of each defined function that uses 128-bit integers. */
	failed = 0;
	function_number = 0;
	for (symbol_number = 0;
	     symbol_number < module->symbols.count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, (uint32_t)symbol_number);
		if (symbol->func == NULL)
			continue;

		function_number++;
		in_range = 1;
		if (function_number < module->opt_first || function_number > module->opt_last)
			in_range = 0;

		status = lower_function(module, symbol->func, in_range);
		if (status != 0)
			failed = 1;
	}

	/* Reports that a function could not be rewritten. */
	if (failed)
		return -1;

	/* Succeeded: no 128-bit integer is left in the module. */
	return 0;
}

/* Tells whether a function names a 128-bit value in a register, a parameter, its result, an instruction or a call. */
static int
function_uses_wide(
	const struct ir_func *func)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
	const enum ir_type *stored;
	const struct ir_call *call;
	size_t index;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned arg_number;

	/* The result type. */
	if (func->ret_type == IR_I128)
		return 1;

	/* The register types. */
	for (index = 1;
	     index < func->vreg_types.count;
	     index++) {
		stored = zc_vec_at(&func->vreg_types, index);
		if (*stored == IR_I128)
			return 1;
	}

	/* The parameter types. */
	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type == IR_I128)
			return 1;
	}

	/* The instruction types, and the argument and result types of the calls. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->type == IR_I128 || inst->from_type == IR_I128)
				return 1;

			if (inst->op != IR_CALL || inst->call == NULL)
				continue;

			call = inst->call;
			if (call->ret_type == IR_I128)
				return 1;

			for (arg_number = 0;
			     arg_number < call->arg_count;
			     arg_number++) {
				if (call->args[arg_number].type == IR_I128)
					return 1;
			}
		}
	}

	/* Succeeded: the function has no 128-bit value. */
	return 0;
}

/* Tells whether an instruction names a 128-bit value: by its types, by a register operand that held one, or by its call. */
static int
instruction_uses_wide(
	const struct wide_context *context,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	unsigned operand_number;
	unsigned arg_number;

	/* A type of the instruction. */
	if (inst->type == IR_I128 || inst->from_type == IR_I128)
		return 1;

	/* A return of the function's 128-bit result. */
	if (inst->op == IR_RET && context->func->ret_type == IR_BLK && context->return_slot != IR_NONE)
		return 1;

	/* A register operand that held a 128-bit value. */
	for (operand_number = 0;
	     operand_number < 3;
	     operand_number++) {
		if (inst->a[operand_number].kind != IR_OPD_VREG)
			continue;

		if (is_wide_vreg(context, inst->a[operand_number].u.vreg))
			return 1;
	}

	/* A call with a 128-bit argument or result. */
	if (inst->op == IR_CALL && inst->call != NULL) {
		call = inst->call;
		if (call->ret_type == IR_I128)
			return 1;

		for (arg_number = 0;
		     arg_number < call->arg_count;
		     arg_number++) {
			if (call->args[arg_number].type == IR_I128)
				return 1;
		}
	}

	/* Succeeded: the instruction is not about a 128-bit value. */
	return 0;
}

/*
 * Rewrites one function: 0, or -1 after a diagnostic.
 *
 * The registers, parameters and result are retyped first, so that the
 * instructions are rewritten against the final view of them.
 */
static int
lower_function(
	struct ir_module *module,
	struct ir_func *func,
	int in_range)
{
	struct wide_context context;
	struct zc_vec parameters;
	struct wide_parameter *wide_parameter;
	struct ir_agg_leaf leaves[2];
	struct ir_param *param;
	enum ir_type *stored;
	ir_vreg vreg;
	ir_vreg original_count;
	size_t index;
	uint32_t block_number;
	uint32_t block_count;

	/* A function that names no 128-bit value stays as it is. */
	if (!function_uses_wide(func))
		return 0;

	/* The register ranges of an OpenMP region cannot take the new registers and slots. */
	if (func->omp_regions.count != 0) {
		zc_error(module->diag, NULL, "128-bit integers are not supported in a function with OpenMP constructs");
		return -1;
	}

	/* The layout of a 128-bit value in memory: two 64-bit leaves, aligned to 16. */
	memset(&context, 0, sizeof(context));
	context.module = module;
	context.func = func;
	context.pointer = ir_pointer_type(module);
	context.return_slot = IR_NONE;
	context.call_slot = IR_NONE;
	zc_vec_init(&context.argument_slots, sizeof(uint32_t));
	context.low_offset = 0;
	context.high_offset = 8;
	if (module->target->big_endian) {
		context.low_offset = 8;
		context.high_offset = 0;
	}

	leaves[0].offset = 0;
	leaves[0].type = IR_I64;
	leaves[0].bit_bytes = 0;
	leaves[1].offset = 8;
	leaves[1].type = IR_I64;
	leaves[1].bit_bytes = 0;
	context.layout = ir_agg_new(module, 16, 16, 2, leaves);

	/* Gives each 128-bit register a low half (the register itself, retyped) and a high half. */
	original_count = func->vreg_count;
	context.high_count = original_count + 1;
	context.high = zc_xcalloc(context.high_count, sizeof(ir_vreg));
	context.origin = zc_xcalloc(context.high_count, sizeof(unsigned char));
	if (module->target != NULL &&
	    context.pointer == IR_I64 &&
	    module->target->has_int128 != 0) {
		if ((func->passes & IR_PASS_WIDE_MUL) != 0 ||
		    (in_range != 0 && (module->passes & IR_PASS_WIDE_MUL) != 0))
			context.wide_mul = 1;
	}

	if (context.wide_mul != 0)
		compute_wide_origins(&context);

	for (vreg = 1;
	     vreg <= original_count;
	     vreg++) {
		stored = zc_vec_at(&func->vreg_types, vreg);
		if (*stored != IR_I128)
			continue;

		*stored = IR_I64;
		context.high[vreg] = ir_vreg_new(func, IR_I64);
	}

	/* A 128-bit result is returned as an aggregate through a slot. */
	if (func->ret_type == IR_I128) {
		func->ret_type = IR_BLK;
		func->ret_agg = context.layout;
		func->ret_ext = IR_EXT_NONE;
		context.return_slot = ir_slot_new(func, 16, 16, NULL);
	}

	/* A 128-bit parameter is an aggregate the back end fills into a slot; the body loads its halves from the slot. */
	zc_vec_init(&parameters, sizeof(struct wide_parameter));
	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type != IR_I128)
			continue;

		wide_parameter = zc_vec_push(&parameters);
		wide_parameter->vreg = param->vreg;
		wide_parameter->slot = ir_slot_new(func, 16, 16, NULL);

		/* The parameter becomes an aggregate of the slot, with no register of its own. */
		param->type = IR_BLK;
		param->agg = context.layout;
		param->slot = wide_parameter->slot;
		param->vreg = 0;
		param->ext = IR_EXT_NONE;
	}

	/* Rewrites the blocks in order; the entry block also loads the parameters. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		lower_block(&context, block_number, &parameters);

	/* Releases the tables of the rewrite. */
	zc_vec_free(&parameters);
	zc_vec_free(&context.argument_slots);
	free(context.origin);
	free(context.high);

	/* Succeeded: the function holds no 128-bit value. */
	return 0;
}

/* Records whether each single-definition IR_I128 register came from ZEXT, SEXT, or a matching CONST. */
static void
compute_wide_origins(
	struct wide_context *context)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned *def_count;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	size_t param_number;
	uint64_t expected_high;
	unsigned char flags;

	func = context->func;
	if (context->high_count <= 1)
		return;

	def_count = zc_xcalloc(context->high_count, sizeof(unsigned));

	/* Parameters count as one definition so they are never treated as single-def extensions. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type != IR_BLK && param->vreg != 0 && param->vreg < context->high_count)
			def_count[param->vreg]++;
	}

	/* Counts definitions across all blocks first. */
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
			if (inst->result != 0 && inst->result < context->high_count)
				def_count[inst->result]++;
		}
	}

	/* Records provenance for single-definition IR_I128 registers. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result == 0 || inst->result >= context->high_count || def_count[inst->result] != 1)
				continue;

			if (inst->type != IR_I128)
				continue;

			flags = 0;
			if (inst->op == IR_ZEXT) {
				flags = WIDE_HIGH_ZERO;
				if (inst->from_type != IR_I64)
					flags |= WIDE_HIGH_SIGN;
			} else if (inst->op == IR_SEXT) {
				flags = WIDE_HIGH_SIGN;
			} else if (inst->op == IR_CONST) {
				if (inst->imm_high == 0)
					flags |= WIDE_HIGH_ZERO;

				expected_high = ((inst->imm_low >> 63) != 0) ? ~(uint64_t)0 : 0;
				if (inst->imm_high == expected_high)
					flags |= WIDE_HIGH_SIGN;
			}

			context->origin[inst->result] = flags;
		}
	}

	free(def_count);
}

/* Returns WIDE_HIGH_ZERO / WIDE_HIGH_SIGN flags for a 128-bit operand from provenance or the current block. */
static unsigned
operand_high_flags(
	const struct wide_context *context,
	const struct ir_operand *operand,
	const struct wide_value *value)
{
	const struct ir_inst *inst;
	size_t idx;
	ir_vreg low_reg;
	ir_vreg high_reg;
	ir_vreg low_src;
	ir_vreg high_src;
	ir_vreg ashr_src;
	int found_low;
	int found_high;
	int found_ashr;
	int low_is_copy;

	if (operand->kind == IR_OPD_IMM) {
		if ((operand->u.imm >> 63) == 0)
			return WIDE_HIGH_ZERO | WIDE_HIGH_SIGN;

		return WIDE_HIGH_ZERO;
	}

	if (operand->kind != IR_OPD_VREG)
		return 0;

	if (operand->u.vreg < context->high_count && context->origin[operand->u.vreg] != 0)
		return context->origin[operand->u.vreg];

	if (value->low.kind != IR_OPD_VREG || value->high.kind != IR_OPD_VREG || context->out == NULL)
		return 0;

	/* Inspects the already-lowered instructions of the current block for constant 0 or ASHR 63 high halves. */
	low_reg = value->low.u.vreg;
	high_reg = value->high.u.vreg;
	found_low = 0;
	found_high = 0;
	found_ashr = 0;
	low_is_copy = 0;
	low_src = 0;
	high_src = 0;
	ashr_src = 0;

	for (idx = context->out->count;
	     idx > 0;
	     idx--) {
		inst = zc_vec_at(context->out, idx - 1);

		if (!found_high && inst->result == high_reg) {
			found_high = 1;
			if (inst->op == IR_CONST && inst->imm_low == 0)
				return WIDE_HIGH_ZERO;

			if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_IMM && inst->a[0].u.imm == 0)
				return WIDE_HIGH_ZERO;

			if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_VREG) {
				high_src = inst->a[0].u.vreg;
			} else if (inst->op == IR_ASHR && inst->a[0].kind == IR_OPD_VREG &&
				   inst->a[1].kind == IR_OPD_IMM && inst->a[1].u.imm == 63) {
				found_ashr = 1;
				ashr_src = inst->a[0].u.vreg;
				if (found_low && low_is_copy && ashr_src == low_src)
					return WIDE_HIGH_SIGN;

				if (!found_low && ashr_src == low_reg)
					return WIDE_HIGH_SIGN;
			} else {
				return 0;
			}
		} else if (!found_low && inst->result == low_reg) {
			found_low = 1;
			if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_VREG) {
				low_is_copy = 1;
				low_src = inst->a[0].u.vreg;
				if (found_ashr && ashr_src == low_src)
					return WIDE_HIGH_SIGN;
			} else {
				return 0;
			}
		} else if (found_high && !found_ashr && high_src != 0 && inst->result == high_src) {
			if (inst->op == IR_ASHR && inst->a[0].kind == IR_OPD_VREG &&
			    inst->a[1].kind == IR_OPD_IMM && inst->a[1].u.imm == 63) {
				found_ashr = 1;
				ashr_src = inst->a[0].u.vreg;
				if (found_low && low_is_copy && ashr_src == low_src)
					return WIDE_HIGH_SIGN;

				if (!found_low && ashr_src == low_reg)
					return WIDE_HIGH_SIGN;
			} else {
				return 0;
			}
		} else if (found_low && low_is_copy && inst->result == low_src) {
			/* Source of low was redefined before high's ASHR 63 was reached. */
			return 0;
		} else if (found_ashr && inst->result == ashr_src) {
			return 0;
		}
	}

	return 0;
}

/*
 * Rebuilds the instruction list of one block with the rewritten
 * instructions in place of the originals.
 */
static void
lower_block(
	struct wide_context *context,
	uint32_t block_number,
	const struct zc_vec *parameters)
{
	struct ir_block *block;
	struct zc_vec out;
	struct ir_inst *copy;
	const struct ir_inst *inst;
	uint32_t index;
	uint32_t count;

	/* Starts the new list; the old one stays whole until the walk is over. */
	block = ir_block_at(context->func, block_number);
	zc_vec_init(&out, sizeof(struct ir_inst));
	context->out = &out;

	/* The entry block first loads the halves of the 128-bit parameters. */
	if (block_number == 0) {
		context->loc = NULL;
		lower_parameters(context, parameters);
	}

	/* Copies each instruction, or rewrites it when it names a 128-bit value. */
	count = ir_inst_count(block);
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);
		context->loc = &inst->loc;

		if (instruction_uses_wide(context, inst)) {
			lower_instruction(context, inst);
			continue;
		}

		copy = zc_vec_push(&out);
		*copy = *inst;
	}

	/* Replaces the block's list with the rewritten one. */
	zc_vec_free(&block->insts);
	block->insts = out;
	context->out = NULL;
}

/* Loads the two halves of each 128-bit parameter from the slot the back end filled. */
static void
lower_parameters(
	struct wide_context *context,
	const struct zc_vec *parameters)
{
	static const struct zc_loc no_location = { NULL, 0, 0 };
	const struct wide_parameter *parameter;
	struct ir_operand address;
	size_t index;

	/* Without an instruction to take the location from, the entry's code has none. */
	context->loc = &no_location;

	/* Each parameter is read back as its two halves. */
	for (index = 0;
	     index < parameters->count;
	     index++) {
		parameter = zc_vec_at(parameters, index);
		address = emit_slotaddr(context, parameter->slot);
		emit_load_half(context, parameter->vreg, address, context->low_offset, 8, 0);
		emit_load_half(context, context->high[parameter->vreg], address, context->high_offset, 8, 0);
	}
}

/* Rewrites one instruction that names a 128-bit value. */
static void
lower_instruction(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;

	/* Chooses the rewrite by the operation. */
	switch (inst->op) {
	case IR_COPY:
		/* A copy of the two halves. */
		split_operand(context, &inst->a[0], &value);
		assign_wide(context, inst->result, value);
		return;

	case IR_CONST:
		lower_constant(context, inst);
		return;

	case IR_ADD:
	case IR_SUB:
		lower_add_sub(context, inst);
		return;

	case IR_NEG:
		lower_negate(context, inst);
		return;

	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_NOT:
		lower_bitwise(context, inst);
		return;

	case IR_MUL:
		lower_multiply(context, inst);
		return;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		lower_shift(context, inst);
		return;

	case IR_ICMP:
		lower_compare(context, inst);
		return;

	case IR_SEXT:
	case IR_ZEXT:
		lower_extend(context, inst);
		return;

	case IR_TRUNC:
		lower_truncate(context, inst);
		return;

	case IR_LOAD:
		lower_load(context, inst);
		return;

	case IR_STORE:
		lower_store(context, inst);
		return;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		lower_division(context, inst);
		return;

	case IR_SITOFP:
	case IR_UITOFP:
		lower_int_to_float(context, inst);
		return;

	case IR_FPTOSI:
	case IR_FPTOUI:
		lower_float_to_int(context, inst);
		return;

	case IR_CALL:
		lower_call(context, inst);
		return;

	case IR_RET:
		lower_return(context, inst);
		return;

	case IR_VAARG:
		lower_vaarg(context, inst);
		return;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_SWITCH:
	case IR_ASM:
		/* The front end refuses these on a 128-bit value before it makes the instruction. */
		zc_internal_error(__FILE__, __LINE__, "128-bit integer in an atomic operation, switch or inline assembly");
		return;

	default:
		/* An instruction that cannot hold a 128-bit value does not name one; a register operand of it is a front end bug. */
		zc_internal_error(__FILE__, __LINE__, "128-bit integer in an instruction that has no 128-bit form");
		return;
	}
}

/* Rewrites an addition or a subtraction with the carry or borrow between the halves. */
static void
lower_add_sub(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value left;
	struct wide_value right;
	struct wide_value result;
	struct ir_operand carry_flag;
	struct ir_operand carry;
	struct ir_operand high_sum;

	split_operand(context, &inst->a[0], &left);
	split_operand(context, &inst->a[1], &right);

	/* An addition carries into the high half when the low sum wrapped below an addend. */
	if (inst->op == IR_ADD) {
		result.low = emit_binary(context, IR_ADD, IR_I64, left.low, right.low);
		carry_flag = emit_compare(context, IR_ULT, result.low, left.low);
		carry = emit_convert(context, IR_ZEXT, IR_I64, IR_I32, carry_flag);
		high_sum = emit_binary(context, IR_ADD, IR_I64, left.high, right.high);
		result.high = emit_binary(context, IR_ADD, IR_I64, high_sum, carry);
	} else {
		/* A subtraction borrows from the high half when the minuend's low half is below the subtrahend's. */
		carry_flag = emit_compare(context, IR_ULT, left.low, right.low);
		result.low = emit_binary(context, IR_SUB, IR_I64, left.low, right.low);
		carry = emit_convert(context, IR_ZEXT, IR_I64, IR_I32, carry_flag);
		high_sum = emit_binary(context, IR_SUB, IR_I64, left.high, right.high);
		result.high = emit_binary(context, IR_SUB, IR_I64, high_sum, carry);
	}

	/* Writes the halves into the result register. */
	assign_wide(context, inst->result, result);
}

/* Rewrites a negation: the high half is negated and borrows when the low half is not zero. */
static void
lower_negate(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;
	struct wide_value result;
	struct ir_operand borrow_flag;
	struct ir_operand borrow;
	struct ir_operand high_negated;

	split_operand(context, &inst->a[0], &value);

	/* The low half is negated; the high half loses one more when the low half was not zero. */
	borrow_flag = emit_compare(context, IR_NE, value.low, ir_opd_imm(0));
	result.low = emit_unary(context, IR_NEG, IR_I64, value.low);
	borrow = emit_convert(context, IR_ZEXT, IR_I64, IR_I32, borrow_flag);
	high_negated = emit_unary(context, IR_NEG, IR_I64, value.high);
	result.high = emit_binary(context, IR_SUB, IR_I64, high_negated, borrow);

	/* Writes the halves into the result register. */
	assign_wide(context, inst->result, result);
}

/* Rewrites AND, OR, XOR and NOT: each half is independent of the other. */
static void
lower_bitwise(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value left;
	struct wide_value right;
	struct wide_value result;

	split_operand(context, &inst->a[0], &left);

	/* NOT has one operand. */
	if (inst->op == IR_NOT) {
		result.low = emit_unary(context, IR_NOT, IR_I64, left.low);
		result.high = emit_unary(context, IR_NOT, IR_I64, left.high);
		assign_wide(context, inst->result, result);
		return;
	}

	/* The other three apply the same operation to each half. */
	split_operand(context, &inst->a[1], &right);
	result.low = emit_binary(context, inst->op, IR_I64, left.low, right.low);
	result.high = emit_binary(context, inst->op, IR_I64, left.high, right.high);

	/* Writes the halves into the result register. */
	assign_wide(context, inst->result, result);
}

/*
 * Rewrites a multiplication.
 *
 * The low half of the product is the low 64 bits of the product of the low
 * halves.  The high half is the high 64 bits of that product (formed from
 * four products of 32-bit pieces) plus the two cross products modulo 2^64.
 */
static void
lower_multiply(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value left;
	struct wide_value right;
	struct wide_value result;
	struct ir_operand mask;
	struct ir_operand left_low;
	struct ir_operand left_high;
	struct ir_operand right_low;
	struct ir_operand right_high;
	struct ir_operand low_low;
	struct ir_operand low_high;
	struct ir_operand high_low;
	struct ir_operand high_high;
	struct ir_operand middle;
	struct ir_operand column;
	struct ir_operand high_part;
	struct ir_operand cross_left;
	struct ir_operand cross_right;
	unsigned left_flags;
	unsigned right_flags;

	split_operand(context, &inst->a[0], &left);
	split_operand(context, &inst->a[1], &right);

	/* When wide-mul is enabled on 64-bit has_int128 targets, use IR_MULHU / IR_MULHS directly. */
	if (context->wide_mul != 0) {
		left_flags = operand_high_flags(context, &inst->a[0], &left);
		right_flags = operand_high_flags(context, &inst->a[1], &right);

		/* Both operands sign-extended from 64 bits: MUL + MULHS computes the full signed product. */
		if ((left_flags & WIDE_HIGH_SIGN) != 0 && (right_flags & WIDE_HIGH_SIGN) != 0) {
			result.low = emit_binary(context, IR_MUL, IR_I64, left.low, right.low);
			result.high = emit_binary(context, IR_MULHS, IR_I64, left.low, right.low);
			assign_wide(context, inst->result, result);
			return;
		}

		/* High 64 bits of low*low via MULHU, omitting zero high-half cross products. */
		high_part = emit_binary(context, IR_MULHU, IR_I64, left.low, right.low);
		result.low = emit_binary(context, IR_MUL, IR_I64, left.low, right.low);
		if ((right_flags & WIDE_HIGH_ZERO) == 0) {
			cross_left = emit_binary(context, IR_MUL, IR_I64, left.low, right.high);
			high_part = emit_binary(context, IR_ADD, IR_I64, high_part, cross_left);
		}
		if ((left_flags & WIDE_HIGH_ZERO) == 0) {
			cross_right = emit_binary(context, IR_MUL, IR_I64, left.high, right.low);
			high_part = emit_binary(context, IR_ADD, IR_I64, high_part, cross_right);
		}
		result.high = high_part;
		assign_wide(context, inst->result, result);
		return;
	}

	mask = ir_opd_imm(WIDE_LOW_HALF);

	/* Splits the low halves into 32-bit pieces. */
	left_low = emit_binary(context, IR_AND, IR_I64, left.low, mask);
	left_high = emit_binary(context, IR_LSHR, IR_I64, left.low, ir_opd_imm(32));
	right_low = emit_binary(context, IR_AND, IR_I64, right.low, mask);
	right_high = emit_binary(context, IR_LSHR, IR_I64, right.low, ir_opd_imm(32));

	/* The four partial products, each below 2^64. */
	low_low = emit_binary(context, IR_MUL, IR_I64, left_low, right_low);
	low_high = emit_binary(context, IR_MUL, IR_I64, left_low, right_high);
	high_low = emit_binary(context, IR_MUL, IR_I64, left_high, right_low);
	high_high = emit_binary(context, IR_MUL, IR_I64, left_high, right_high);

	/* The column at bit 32: three terms below 2^32. */
	middle = emit_binary(context, IR_LSHR, IR_I64, low_low, ir_opd_imm(32));
	column = emit_binary(context, IR_AND, IR_I64, low_high, mask);
	middle = emit_binary(context, IR_ADD, IR_I64, middle, column);
	column = emit_binary(context, IR_AND, IR_I64, high_low, mask);
	middle = emit_binary(context, IR_ADD, IR_I64, middle, column);

	/* The high 64 bits of the product of the low halves. */
	high_part = emit_binary(context, IR_LSHR, IR_I64, low_high, ir_opd_imm(32));
	high_part = emit_binary(context, IR_ADD, IR_I64, high_high, high_part);
	column = emit_binary(context, IR_LSHR, IR_I64, high_low, ir_opd_imm(32));
	high_part = emit_binary(context, IR_ADD, IR_I64, high_part, column);
	column = emit_binary(context, IR_LSHR, IR_I64, middle, ir_opd_imm(32));
	high_part = emit_binary(context, IR_ADD, IR_I64, high_part, column);

	/* The low half is the low 64 bits of the product; the cross products add into the high half. */
	result.low = emit_binary(context, IR_MUL, IR_I64, left.low, right.low);
	cross_left = emit_binary(context, IR_MUL, IR_I64, left.low, right.high);
	cross_right = emit_binary(context, IR_MUL, IR_I64, left.high, right.low);
	high_part = emit_binary(context, IR_ADD, IR_I64, high_part, cross_left);
	result.high = emit_binary(context, IR_ADD, IR_I64, high_part, cross_right);

	/* Writes the halves into the result register. */
	assign_wide(context, inst->result, result);
}

/* Rewrites a shift, by a constant count when the count is an immediate and by the variable form otherwise. */
static void
lower_shift(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;
	struct wide_value result;
	unsigned count;

	split_operand(context, &inst->a[0], &value);

	/* A constant count picks the fixed sequence; the count is taken modulo 128, as the 64-bit shifts take theirs. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		count = (unsigned)(inst->a[1].u.imm & 127);
		if (inst->op == IR_SHL)
			shift_left_constant(context, value, count, &result);
		else
			shift_right_constant(context, value, count, inst->op == IR_ASHR, &result);

		assign_wide(context, inst->result, result);
		return;
	}

	/* A register count selects the halves at run time. */
	shift_variable(context, inst->op, value, inst->a[1], &result);
	assign_wide(context, inst->result, result);
}

/* Shifts a 128-bit value left by a constant count of 0 to 127. */
static void
shift_left_constant(
	struct wide_context *context,
	struct wide_value value,
	unsigned count,
	struct wide_value *result)
{
	struct ir_operand moved_high;
	struct ir_operand moved_low;

	/* A count of 0 leaves the value as it is. */
	if (count == 0) {
		*result = value;
		return;
	}

	/* A count of 64 or more moves the low half up, shifted by what is left of the count. */
	if (count >= 64) {
		result->low = ir_opd_imm(0);
		result->high = value.low;
		if (count > 64)
			result->high = emit_binary(context, IR_SHL, IR_I64, value.low, ir_opd_imm(count - 64));

		return;
	}

	/* A smaller count carries the top bits of the low half into the high half. */
	moved_high = emit_binary(context, IR_SHL, IR_I64, value.high, ir_opd_imm(count));
	moved_low = emit_binary(context, IR_LSHR, IR_I64, value.low, ir_opd_imm(64 - count));
	result->high = emit_binary(context, IR_OR, IR_I64, moved_high, moved_low);
	result->low = emit_binary(context, IR_SHL, IR_I64, value.low, ir_opd_imm(count));
}

/* Shifts a 128-bit value right by a constant count of 0 to 127, logically or arithmetically. */
static void
shift_right_constant(
	struct wide_context *context,
	struct wide_value value,
	unsigned count,
	int arithmetic,
	struct wide_value *result)
{
	struct ir_operand moved_low;
	struct ir_operand moved_high;
	enum ir_op op;

	/* A count of 0 leaves the value as it is. */
	if (count == 0) {
		*result = value;
		return;
	}

	op = IR_LSHR;
	if (arithmetic)
		op = IR_ASHR;

	/* A count of 64 or more moves the high half down; the new high half is the fill. */
	if (count >= 64) {
		result->low = value.high;
		if (count > 64)
			result->low = emit_binary(context, op, IR_I64, value.high, ir_opd_imm(count - 64));

		if (arithmetic)
			result->high = emit_binary(context, IR_ASHR, IR_I64, value.high, ir_opd_imm(63));
		else
			result->high = ir_opd_imm(0);

		return;
	}

	/* A smaller count carries the bottom bits of the high half into the low half. */
	moved_low = emit_binary(context, IR_LSHR, IR_I64, value.low, ir_opd_imm(count));
	moved_high = emit_binary(context, IR_SHL, IR_I64, value.high, ir_opd_imm(64 - count));
	result->low = emit_binary(context, IR_OR, IR_I64, moved_low, moved_high);
	result->high = emit_binary(context, op, IR_I64, value.high, ir_opd_imm(count));
}

/*
 * Shifts a 128-bit value by a count that is not a constant.
 *
 * The count modulo 128 is split into a count below 64 (k) and a flag for a
 * count of 64 or more (a full-width mask).  Both candidate halves are
 * computed with k, the carry between the halves taken in two shifts so that
 * k = 0 shifts by 64 + 0 - 1 + 1 without the undefined shift by 64, and the
 * mask selects between the two.
 */
static void
shift_variable(
	struct wide_context *context,
	enum ir_op op,
	struct wide_value value,
	struct ir_operand count_in,
	struct wide_value *result)
{
	struct ir_operand count;
	struct ir_operand modulo;
	struct ir_operand k;
	struct ir_operand complement;
	struct ir_operand big;
	struct ir_operand mask;
	struct ir_operand inverse;
	struct ir_operand high_shifted;
	struct ir_operand low_shifted;
	struct ir_operand carry;
	struct ir_operand half;
	struct ir_operand picked;
	struct ir_operand fill;

	/* k is the count below 64; complement is 63 - k, the second shift of a carry. */
	count = count_operand(context, &count_in);
	modulo = emit_binary(context, IR_AND, IR_I64, count, ir_opd_imm(127));
	k = emit_binary(context, IR_AND, IR_I64, modulo, ir_opd_imm(63));
	complement = emit_binary(context, IR_XOR, IR_I64, k, ir_opd_imm(63));

	/* The mask is all ones for a count of 64 or more, and its inverse all ones otherwise. */
	big = emit_binary(context, IR_LSHR, IR_I64, modulo, ir_opd_imm(6));
	mask = emit_unary(context, IR_NEG, IR_I64, big);
	inverse = emit_unary(context, IR_NOT, IR_I64, mask);

	/* A left shift: the high half takes the shifted high half and the carry from the low half; a count of 64 or more takes the shifted low half. */
	if (op == IR_SHL) {
		low_shifted = emit_binary(context, IR_SHL, IR_I64, value.low, k);
		high_shifted = emit_binary(context, IR_SHL, IR_I64, value.high, k);
		carry = emit_binary(context, IR_LSHR, IR_I64, value.low, ir_opd_imm(1));
		carry = emit_binary(context, IR_LSHR, IR_I64, carry, complement);
		high_shifted = emit_binary(context, IR_OR, IR_I64, high_shifted, carry);

		picked = emit_binary(context, IR_AND, IR_I64, high_shifted, inverse);
		half = emit_binary(context, IR_AND, IR_I64, low_shifted, mask);
		result->high = emit_binary(context, IR_OR, IR_I64, picked, half);
		result->low = emit_binary(context, IR_AND, IR_I64, low_shifted, inverse);
		return;
	}

	/* A right shift: the low half takes the shifted low half and the carry from the high half; a count of 64 or more takes the shifted high half. */
	low_shifted = emit_binary(context, IR_LSHR, IR_I64, value.low, k);
	carry = emit_binary(context, IR_SHL, IR_I64, value.high, ir_opd_imm(1));
	carry = emit_binary(context, IR_SHL, IR_I64, carry, complement);
	low_shifted = emit_binary(context, IR_OR, IR_I64, low_shifted, carry);
	high_shifted = emit_binary(context, op, IR_I64, value.high, k);

	picked = emit_binary(context, IR_AND, IR_I64, low_shifted, inverse);
	half = emit_binary(context, IR_AND, IR_I64, high_shifted, mask);
	result->low = emit_binary(context, IR_OR, IR_I64, picked, half);

	/* The high half is the shifted high half, or the fill for a count of 64 or more. */
	picked = emit_binary(context, IR_AND, IR_I64, high_shifted, inverse);
	if (op == IR_ASHR) {
		fill = emit_binary(context, IR_ASHR, IR_I64, value.high, ir_opd_imm(63));
		half = emit_binary(context, IR_AND, IR_I64, fill, mask);
		result->high = emit_binary(context, IR_OR, IR_I64, picked, half);
	} else {
		result->high = picked;
	}
}

/* Rewrites a comparison of two 128-bit values into comparisons of the halves. */
static void
lower_compare(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value left;
	struct wide_value right;
	struct ir_operand difference;
	struct ir_operand high_difference;
	struct ir_operand high_order;
	struct ir_operand high_equal;
	struct ir_operand low_order;
	struct ir_operand both;
	enum ir_cond high_cond;
	enum ir_cond low_cond;
	struct ir_inst *combined;

	split_operand(context, &inst->a[0], &left);
	split_operand(context, &inst->a[1], &right);

	/* Equality: the two values are equal when no bit differs in either half. */
	if (inst->cond == IR_EQ || inst->cond == IR_NE) {
		difference = emit_binary(context, IR_XOR, IR_I64, left.low, right.low);
		high_difference = emit_binary(context, IR_XOR, IR_I64, left.high, right.high);
		difference = emit_binary(context, IR_OR, IR_I64, difference, high_difference);
		combined = push_inst(context, IR_ICMP, IR_I64);
		combined->cond = inst->cond;
		combined->result = inst->result;
		combined->a[0] = difference;
		combined->a[1] = ir_opd_imm(0);
		return;
	}

	/* Order: the high halves decide with a strict comparison of the condition's sign, and equal high halves defer to the low halves compared as unsigned. */
	switch (inst->cond) {
	case IR_SLT:
	case IR_SLE:
		high_cond = IR_SLT;
		break;

	case IR_SGT:
	case IR_SGE:
		high_cond = IR_SGT;
		break;

	case IR_ULT:
	case IR_ULE:
		high_cond = IR_ULT;
		break;

	default:
		high_cond = IR_UGT;
		break;
	}

	switch (inst->cond) {
	case IR_SLT:
	case IR_ULT:
		low_cond = IR_ULT;
		break;

	case IR_SLE:
	case IR_ULE:
		low_cond = IR_ULE;
		break;

	case IR_SGT:
	case IR_UGT:
		low_cond = IR_UGT;
		break;

	default:
		low_cond = IR_UGE;
		break;
	}

	high_order = emit_compare(context, high_cond, left.high, right.high);
	high_equal = emit_compare(context, IR_EQ, left.high, right.high);
	low_order = emit_compare(context, low_cond, left.low, right.low);
	both = emit_binary(context, IR_AND, IR_I32, high_equal, low_order);
	emit_binary_to(context, IR_OR, IR_I32, inst->result, high_order, both);
}

/* Rewrites a sign or zero extension to 128 bits. */
static void
lower_extend(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value result;
	struct ir_operand narrow;

	/* The operand is brought to 64 bits first, unless it already is. */
	narrow = inst->a[0];
	if (inst->from_type != IR_I64)
		narrow = emit_convert(context, inst->op, IR_I64, inst->from_type, inst->a[0]);

	/* A sign extension fills the high half with the sign; a zero extension with zeros. */
	result.low = narrow;
	if (inst->op == IR_SEXT)
		result.high = emit_binary(context, IR_ASHR, IR_I64, narrow, ir_opd_imm(63));
	else
		result.high = ir_opd_imm(0);

	/* Writes the halves into the result register. */
	assign_wide(context, inst->result, result);
}

/* Rewrites a truncation from 128 bits: only the low half matters. */
static void
lower_truncate(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;
	struct ir_inst *narrow;

	split_operand(context, &inst->a[0], &value);

	/* A truncation to 64 bits is a copy of the low half. */
	if (inst->type == IR_I64) {
		emit_copy_to(context, IR_I64, inst->result, value.low);
		return;
	}

	/* An immediate low half is cut at compile time. */
	if (value.low.kind == IR_OPD_IMM) {
		emit_copy_to(context, inst->type, inst->result, ir_opd_imm(value.low.u.imm & type_mask(inst->type)));
		return;
	}

	/* A narrower result truncates the low half. */
	narrow = push_inst(context, IR_TRUNC, inst->type);
	narrow->from_type = IR_I64;
	narrow->result = inst->result;
	narrow->a[0] = value.low;
}

/* Rewrites a 128-bit constant into two copies of its halves. */
static void
lower_constant(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;

	/* The constant's object bits are its two halves. */
	value.low = ir_opd_imm(inst->imm_low);
	value.high = ir_opd_imm(inst->imm_high);
	assign_wide(context, inst->result, value);
}

/* Rewrites a 128-bit load into two 64-bit loads. */
static void
lower_load(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	unsigned align;

	/* Each half is loaded on its own; the volatile flag goes to both. */
	align = half_align(inst->align);
	emit_load_half(context, inst->result, inst->a[0], inst->offset + context->low_offset, align, inst->flags);
	emit_load_half(context, high_register(context, inst->result), inst->a[0], inst->offset + context->high_offset, align, inst->flags);
}

/* Rewrites a 128-bit store into two 64-bit stores. */
static void
lower_store(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;
	unsigned align;

	/* Each half is stored on its own; the volatile flag goes to both. */
	split_operand(context, &inst->a[1], &value);
	align = half_align(inst->align);
	emit_store_half(context, inst->a[0], inst->offset + context->low_offset, value.low, align, inst->flags);
	emit_store_half(context, inst->a[0], inst->offset + context->high_offset, value.high, align, inst->flags);
}

/* Rewrites a return of a 128-bit value into a store of its halves to the result slot and a return of the slot's address. */
static void
lower_return(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_value value;
	struct ir_operand address;
	struct ir_inst *ret;

	/* The halves go to the slot the result is returned from. */
	split_operand(context, &inst->a[0], &value);
	address = emit_slotaddr(context, context->return_slot);
	emit_store_half(context, address, context->low_offset, value.low, 8, 0);
	emit_store_half(context, address, context->high_offset, value.high, 8, 0);

	/* The return names the slot's address, as a return of an aggregate does. */
	ret = push_inst(context, IR_RET, IR_VOID);
	ret->a[0] = address;
}

/*
 * Rewrites a call that has a 128-bit argument or result.
 *
 * Each 128-bit argument is stored into a slot and passed as an aggregate of
 * the slot's address; a 128-bit result is returned into a slot and loaded
 * as two halves after the call.
 */
static void
lower_call(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct ir_call *call;
	struct ir_inst *copy;
	struct wide_value value;
	struct ir_operand address;
	struct ir_operand result_address;
	unsigned arg_number;
	unsigned wide_count;
	int wide_result;

	/* The call description belongs to this instruction alone, so it is changed in place. */
	call = inst->call;

	/* Passes each 128-bit argument as an aggregate in a slot. */
	wide_count = 0;
	for (arg_number = 0;
	     arg_number < call->arg_count;
	     arg_number++) {
		if (call->args[arg_number].type != IR_I128)
			continue;

		split_operand(context, &call->args[arg_number].value, &value);
		address = store_wide_argument(context, wide_count, value);
		wide_count++;
		call->args[arg_number].value = address;
		call->args[arg_number].type = IR_BLK;
		call->args[arg_number].ext = IR_EXT_NONE;
		call->args[arg_number].agg = context->layout;
	}

	/* A 128-bit result is written by the callee to a slot. */
	wide_result = 0;
	result_address = ir_opd_none();
	if (call->ret_type == IR_I128) {
		wide_result = 1;
		result_address = emit_slotaddr(context, call_result_slot(context));
		call->ret_type = IR_BLK;
		call->ret_ext = IR_EXT_NONE;
		call->ret_agg = context->layout;
		call->ret_address = result_address;
	}

	/* The call itself, with its new description. */
	copy = push_inst(context, IR_CALL, call->ret_type);
	*copy = *inst;
	copy->type = call->ret_type;
	if (wide_result)
		copy->result = 0;

	/* Loads the halves of a 128-bit result after the call. */
	if (wide_result) {
		emit_load_half(context, inst->result, result_address, context->low_offset, 8, 0);
		emit_load_half(context, high_register(context, inst->result), result_address, context->high_offset, 8, 0);
	}
}

/* Rewrites a 128-bit division or remainder into a call of the runtime function. */
static void
lower_division(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_argument arguments[2];
	struct ir_operand address;
	const char *name;

	/* The runtime's names: signed and unsigned division and remainder. */
	switch (inst->op) {
	case IR_SDIV:
		name = "__divti3";
		break;

	case IR_UDIV:
		name = "__udivti3";
		break;

	case IR_SREM:
		name = "__modti3";
		break;

	default:
		name = "__umodti3";
		break;
	}

	/* Both operands and the result are 128-bit values. */
	memset(arguments, 0, sizeof(arguments));
	arguments[0].is_wide = 1;
	split_operand(context, &inst->a[0], &arguments[0].value);
	arguments[1].is_wide = 1;
	split_operand(context, &inst->a[1], &arguments[1].value);
	address = emit_helper_call(context, name, arguments, 2, IR_I128, 0);

	/* Loads the halves of the result. */
	emit_load_half(context, inst->result, address, context->low_offset, 8, 0);
	emit_load_half(context, high_register(context, inst->result), address, context->high_offset, 8, 0);
}

/* Rewrites a conversion from a 128-bit integer to floating point into a call of the runtime function. */
static void
lower_int_to_float(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_argument argument;
	char name[24];
	const char *infix;
	unsigned index;

	/* The format's suffix: sf, df, xf or tf. */
	index = (unsigned)inst->type - (unsigned)IR_F32;
	if (index >= 4)
		zc_internal_error(__FILE__, __LINE__, "128-bit integer converted to a non-floating type");

	/* __floattiXf for a signed operand, __floatuntiXf for an unsigned one. */
	infix = "__floatti";
	if (inst->op == IR_UITOFP)
		infix = "__floatunti";

	strcpy(name, infix);
	strcat(name, wide_float_names[index]);

	/* The operand is passed as an aggregate and the result is the floating register. */
	memset(&argument, 0, sizeof(argument));
	argument.is_wide = 1;
	split_operand(context, &inst->a[0], &argument.value);
	emit_helper_call(context, name, &argument, 1, inst->type, inst->result);
}

/* Rewrites a conversion from floating point to a 128-bit integer into a call of the runtime function. */
static void
lower_float_to_int(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct wide_argument argument;
	struct ir_operand address;
	char name[24];
	const char *prefix;
	unsigned index;

	/* The operand format's suffix: sf, df, xf or tf. */
	index = (unsigned)inst->from_type - (unsigned)IR_F32;
	if (index >= 4)
		zc_internal_error(__FILE__, __LINE__, "non-floating type converted to a 128-bit integer");

	/* __fixXfti for a signed result, __fixunsXfti for an unsigned one; the format letter comes before "ti". */
	prefix = "__fix";
	if (inst->op == IR_FPTOUI)
		prefix = "__fixuns";

	strcpy(name, prefix);
	strcat(name, wide_float_names[index]);
	strcat(name, "ti");

	/* The operand is a floating value and the result is a 128-bit aggregate. */
	memset(&argument, 0, sizeof(argument));
	argument.is_wide = 0;
	argument.scalar = inst->a[0];
	argument.type = inst->from_type;
	address = emit_helper_call(context, name, &argument, 1, IR_I128, 0);

	/* Loads the halves of the result. */
	emit_load_half(context, inst->result, address, context->low_offset, 8, 0);
	emit_load_half(context, high_register(context, inst->result), address, context->high_offset, 8, 0);
}

/* Rewrites a va_arg of a 128-bit integer into the fetch of an aggregate into a slot and the load of its halves. */
static void
lower_vaarg(
	struct wide_context *context,
	const struct ir_inst *inst)
{
	struct ir_inst *fetch;
	struct ir_operand address;

	/* The argument is fetched as an aggregate of the 128-bit value's layout, into a slot. */
	address = emit_slotaddr(context, argument_slot(context, 0));
	fetch = push_inst(context, IR_VAARG, IR_BLK);
	fetch->a[0] = inst->a[0];
	fetch->a[1] = address;
	fetch->agg = context->layout;

	/* Loads the halves. */
	emit_load_half(context, inst->result, address, context->low_offset, 8, 0);
	emit_load_half(context, high_register(context, inst->result), address, context->high_offset, 8, 0);
}

/*
 * Appends a call of the runtime function name and returns the address the
 * result was written to when it is a 128-bit value.
 *
 * Arguments that are 128-bit values are stored to slots and passed as
 * aggregates.  A 128-bit result is written to the call's result slot, whose
 * address the function returns; any other result goes to the register
 * result.  The symbol is made now, not listed by the target, so a module
 * that never divides keeps its symbol numbers.
 */
static struct ir_operand
emit_helper_call(
	struct wide_context *context,
	const char *name,
	const struct wide_argument *arguments,
	unsigned argument_count,
	enum ir_type result_type,
	ir_vreg result)
{
	struct ir_call *call;
	struct ir_inst *call_inst;
	struct ir_operand result_address;
	uint32_t symbol;
	unsigned arg_number;
	unsigned wide_count;

	/* Stores each 128-bit argument first, so that the call's operands are ready. */
	call = ir_call_new(context->module, argument_count);
	wide_count = 0;
	for (arg_number = 0;
	     arg_number < argument_count;
	     arg_number++) {
		if (arguments[arg_number].is_wide) {
			call->args[arg_number].value = store_wide_argument(context, wide_count, arguments[arg_number].value);
			call->args[arg_number].type = IR_BLK;
			call->args[arg_number].agg = context->layout;
			wide_count++;
		} else {
			call->args[arg_number].value = arguments[arg_number].scalar;
			call->args[arg_number].type = arguments[arg_number].type;
		}

		call->args[arg_number].ext = IR_EXT_NONE;
	}

	/* The callee is a direct call of the function's symbol. */
	symbol = ir_symbol_get(context->module, name, IR_SYM_FUNCTION);
	call->callee = ir_opd_global(symbol, 0);
	call->fixed_count = argument_count;

	/* A 128-bit result is an aggregate written to a slot. */
	result_address = ir_opd_none();
	call->ret_type = result_type;
	if (result_type == IR_I128) {
		result_address = emit_slotaddr(context, call_result_slot(context));
		call->ret_type = IR_BLK;
		call->ret_agg = context->layout;
		call->ret_address = result_address;
		result = 0;
	}

	/* The call instruction. */
	call_inst = push_inst(context, IR_CALL, call->ret_type);
	call_inst->result = result;
	call_inst->call = call;

	/* Succeeded: where a 128-bit result was written. */
	return result_address;
}

/* Stores the halves of a 128-bit argument to the slot of its place among the call's 128-bit arguments and returns the slot's address. */
static struct ir_operand
store_wide_argument(
	struct wide_context *context,
	unsigned slot_index,
	struct wide_value value)
{
	struct ir_operand address;

	/* The halves go to the offsets the layout names. */
	address = emit_slotaddr(context, argument_slot(context, slot_index));
	emit_store_half(context, address, context->low_offset, value.low, 8, 0);
	emit_store_half(context, address, context->high_offset, value.high, 8, 0);

	/* Succeeded: the aggregate's address. */
	return address;
}

/*
 * Returns the slot for the index-th 128-bit argument of a call (or the
 * fetched argument of a va_arg), making it on first use.
 *
 * The store, the call and the loads that use a slot follow one another, so
 * the slots are reused from call to call.
 */
static uint32_t
argument_slot(
	struct wide_context *context,
	unsigned index)
{
	uint32_t *stored;
	uint32_t slot;

	/* Makes the slots up to this index. */
	while (context->argument_slots.count <= index) {
		slot = ir_slot_new(context->func, 16, 16, NULL);
		stored = zc_vec_push(&context->argument_slots);
		*stored = slot;
	}

	/* Succeeded: the slot of that place. */
	stored = zc_vec_at(&context->argument_slots, index);
	return *stored;
}

/* Returns the slot that a call's 128-bit result is written to, making it on first use. */
static uint32_t
call_result_slot(
	struct wide_context *context)
{
	/* One slot serves every call: the result is loaded before the next call. */
	if (context->call_slot == IR_NONE)
		context->call_slot = ir_slot_new(context->func, 16, 16, NULL);

	/* Succeeded: the slot. */
	return context->call_slot;
}

/*
 * Writes the halves of a value into the two registers of a 128-bit result.
 *
 * A half that reads the other half's destination is written first, so that
 * a value computed from the register it is written to is not spoiled; when
 * the halves read each other's destination, one goes through a new register.
 */
static void
assign_wide(
	struct wide_context *context,
	ir_vreg result,
	struct wide_value value)
{
	ir_vreg high_result;
	ir_vreg saved;
	int high_reads_low;
	int low_reads_high;

	high_result = high_register(context, result);

	/* Which half reads the destination of the other. */
	high_reads_low = 0;
	if (value.high.kind == IR_OPD_VREG && value.high.u.vreg == result)
		high_reads_low = 1;

	low_reads_high = 0;
	if (value.low.kind == IR_OPD_VREG && value.low.u.vreg == high_result)
		low_reads_high = 1;

	/* The halves swap places: the low half goes through a new register. */
	if (high_reads_low && low_reads_high) {
		saved = new_vreg(context, IR_I64);
		emit_copy_to(context, IR_I64, saved, value.low);
		emit_copy_to(context, IR_I64, high_result, value.high);
		emit_copy_to(context, IR_I64, result, vreg_operand(saved));
		return;
	}

	/* The high half reads the low half's destination: it is written first. */
	if (high_reads_low) {
		emit_copy_to(context, IR_I64, high_result, value.high);
		emit_copy_to(context, IR_I64, result, value.low);
		return;
	}

	/* The usual order. */
	emit_copy_to(context, IR_I64, result, value.low);
	emit_copy_to(context, IR_I64, high_result, value.high);
}

/* Returns the register of the high half of a 128-bit result; a result that is not a 128-bit register is an internal error. */
static ir_vreg
high_register(
	const struct wide_context *context,
	ir_vreg vreg)
{
	ir_vreg high;

	/* Register 0 is none: the result was never made a 128-bit register. */
	high = context->high[vreg];
	if (high == 0)
		zc_internal_error(__FILE__, __LINE__, "result of a 128-bit instruction is not a 128-bit register");

	/* Succeeded: the high half's register. */
	return high;
}

/* Splits an operand of a 128-bit instruction into its two halves. */
static void
split_operand(
	const struct wide_context *context,
	const struct ir_operand *operand,
	struct wide_value *value)
{
	/* A register is its two registers. */
	if (operand->kind == IR_OPD_VREG) {
		if (!is_wide_vreg(context, operand->u.vreg))
			zc_internal_error(__FILE__, __LINE__, "register operand of a 128-bit instruction is not a 128-bit register");

		value->low = vreg_operand(operand->u.vreg);
		value->high = vreg_operand(context->high[operand->u.vreg]);
		return;
	}

	/* An immediate stands for its 64 bits zero-extended. */
	if (operand->kind == IR_OPD_IMM) {
		value->low = *operand;
		value->high = ir_opd_imm(0);
		return;
	}

	/* Another kind of operand cannot be a 128-bit value. */
	zc_internal_error(__FILE__, __LINE__, "operand of a 128-bit instruction is neither a register nor an immediate");
}

/* Tells whether a register held a 128-bit value before the pass. */
static int
is_wide_vreg(
	const struct wide_context *context,
	ir_vreg vreg)
{
	/* A register the pass made, or a number out of range, has no high half. */
	if (vreg >= context->high_count)
		return 0;

	/* The high half's register is the mark. */
	if (context->high[vreg] != 0)
		return 1;

	/* Succeeded: an ordinary register. */
	return 0;
}

/*
 * Returns the count of a variable shift as a 64-bit operand.
 *
 * The count of a 128-bit shift is itself a 128-bit value (or an immediate);
 * only its low half matters.  A count of a narrower integer type is
 * zero-extended.
 */
static struct ir_operand
count_operand(
	struct wide_context *context,
	const struct ir_operand *operand)
{
	enum ir_type type;

	/* An immediate or a wide register is read through its low half. */
	if (operand->kind == IR_OPD_IMM)
		return *operand;

	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "shift count is neither a register nor an immediate");

	/* A register of a narrower type is extended to 64 bits. */
	type = ir_vreg_type(context->func, operand->u.vreg);
	if (type != IR_I64)
		return emit_convert(context, IR_ZEXT, IR_I64, type, *operand);

	/* Succeeded: the register already holds 64 bits (the low half, for a wide count). */
	return *operand;
}

/* Appends a zeroed instruction of the operation and type at the location being rewritten and returns it; the caller fills the rest. */
static struct ir_inst *
push_inst(
	struct wide_context *context,
	enum ir_op op,
	enum ir_type type)
{
	struct ir_inst *inst;

	/* The vector hands out a zero-filled item. */
	inst = zc_vec_push(context->out);
	inst->op = op;
	inst->type = type;
	if (context->loc != NULL)
		inst->loc = *context->loc;

	/* Succeeded: the new instruction. */
	return inst;
}

/* Makes a register of a type for the function being rewritten. */
static ir_vreg
new_vreg(
	struct wide_context *context,
	enum ir_type type)
{
	/* The function's own constructor numbers it. */
	return ir_vreg_new(context->func, type);
}

/* Returns the operand that names a register. */
static struct ir_operand
vreg_operand(
	ir_vreg vreg)
{
	/* The common constructor. */
	return ir_opd_vreg(vreg);
}

/* Returns the mask of the bits a value of an integer type holds. */
static uint64_t
type_mask(
	enum ir_type type)
{
	unsigned size;

	/* A 64-bit value uses every bit. */
	size = ir_type_size(type);
	if (size >= 8)
		return ~(uint64_t)0;

	/* A narrower value keeps its low bits. */
	return ((uint64_t)1 << (size * 8)) - 1;
}

/*
 * Computes a binary operation on two immediates: 1 and the result in folded
 * when the operation is one the pass makes, 0 when it is not folded.
 *
 * Folding keeps the pass from handing the back ends an operation with no
 * register operand, which the front end never makes.
 */
static int
fold_binary(
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right,
	struct ir_operand *folded)
{
	uint64_t a;
	uint64_t b;
	uint64_t value;
	uint64_t shifted;

	/* Only immediates fold. */
	if (left.kind != IR_OPD_IMM || right.kind != IR_OPD_IMM)
		return 0;

	a = left.u.imm;
	b = right.u.imm;

	/* The operation, in 64 bits; the result is cut to the type below. */
	switch (op) {
	case IR_ADD:
		value = a + b;
		break;

	case IR_SUB:
		value = a - b;
		break;

	case IR_MUL:
		value = a * b;
		break;

	case IR_MULHU:
		if (type != IR_I64)
			return 0;

		value = ir_mulh64(a, b, 0);
		break;

	case IR_MULHS:
		if (type != IR_I64)
			return 0;

		value = ir_mulh64(a, b, 1);
		break;

	case IR_AND:
		value = a & b;
		break;

	case IR_OR:
		value = a | b;
		break;

	case IR_XOR:
		value = a ^ b;
		break;

	case IR_SHL:
		if (type != IR_I64 || b >= 64)
			return 0;
		value = a << b;
		break;

	case IR_LSHR:
		if (type != IR_I64 || b >= 64)
			return 0;
		value = a >> b;
		break;

	case IR_ASHR:
		if (type != IR_I64 || b >= 64)
			return 0;

		/* An arithmetic shift of a negative value brings ones in from the top. */
		shifted = a >> b;
		if ((a & ((uint64_t)1 << 63)) != 0 && b != 0)
			shifted = shifted | ~(~(uint64_t)0 >> b);
		value = shifted;
		break;

	default:
		return 0;
	}

	/* Succeeded: the folded immediate. */
	*folded = ir_opd_imm(value & type_mask(type));
	return 1;
}

/* Emits a binary integer operation into a new register, or returns the folded immediate when both operands are immediates. */
static struct ir_operand
emit_binary(
	struct wide_context *context,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_operand folded;
	ir_vreg result;
	int did_fold;

	/* Two immediates fold to an immediate. */
	did_fold = fold_binary(op, type, left, right, &folded);
	if (did_fold)
		return folded;

	/* Otherwise the operation writes a new register. */
	result = new_vreg(context, type);
	emit_binary_to(context, op, type, result, left, right);

	/* Succeeded: the new register. */
	return vreg_operand(result);
}

/* Emits a binary integer operation into a given register. */
static void
emit_binary_to(
	struct wide_context *context,
	enum ir_op op,
	enum ir_type type,
	ir_vreg result,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_operand folded;
	struct ir_inst *inst;
	int did_fold;

	/* Two immediates become a copy of the folded value. */
	did_fold = fold_binary(op, type, left, right, &folded);
	if (did_fold) {
		emit_copy_to(context, type, result, folded);
		return;
	}

	/* The operation. */
	inst = push_inst(context, op, type);
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;
}

/* Emits a negation or a complement into a new register, or returns the folded immediate. */
static struct ir_operand
emit_unary(
	struct wide_context *context,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand value)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* An immediate folds. */
	if (value.kind == IR_OPD_IMM) {
		if (op == IR_NEG)
			return ir_opd_imm(((uint64_t)0 - value.u.imm) & type_mask(type));

		return ir_opd_imm((~value.u.imm) & type_mask(type));
	}

	/* A register gets the operation into a new register. */
	result = new_vreg(context, type);
	inst = push_inst(context, op, type);
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: the new register. */
	return vreg_operand(result);
}

/* Emits an integer comparison of two 64-bit operands into a new I32 register, or returns the folded immediate. */
static struct ir_operand
emit_compare(
	struct wide_context *context,
	enum ir_cond cond,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;
	ir_vreg result;
	int order;
	int truth;

	/* Two immediates fold to 0 or 1. */
	if (left.kind == IR_OPD_IMM && right.kind == IR_OPD_IMM) {
		switch (cond) {
		case IR_EQ:
			truth = left.u.imm == right.u.imm;
			break;

		case IR_NE:
			truth = left.u.imm != right.u.imm;
			break;

		case IR_SLT:
		case IR_SLE:
		case IR_SGT:
		case IR_SGE:
			order = zc_int_compare(left.u.imm, right.u.imm, 1);
			truth = (cond == IR_SLT && order < 0) || (cond == IR_SLE && order <= 0) || (cond == IR_SGT && order > 0) || (cond == IR_SGE && order >= 0);
			break;

		default:
			order = zc_int_compare(left.u.imm, right.u.imm, 0);
			truth = (cond == IR_ULT && order < 0) || (cond == IR_ULE && order <= 0) || (cond == IR_UGT && order > 0) || (cond == IR_UGE && order >= 0);
			break;
		}

		return ir_opd_imm((uint64_t)(truth != 0));
	}

	/* A register comparison writes an I32. */
	result = new_vreg(context, IR_I32);
	inst = push_inst(context, IR_ICMP, IR_I64);
	inst->cond = cond;
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: the new register. */
	return vreg_operand(result);
}

/* Emits a conversion between integer types into a new register, or returns the folded immediate. */
static struct ir_operand
emit_convert(
	struct wide_context *context,
	enum ir_op op,
	enum ir_type to,
	enum ir_type from,
	struct ir_operand value)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* An immediate folds. */
	if (value.kind == IR_OPD_IMM) {
		if (op == IR_SEXT)
			return ir_opd_imm(zc_int_wrap(value.u.imm, ir_type_size(from) * 8, 1) & type_mask(to));

		if (op == IR_ZEXT)
			return ir_opd_imm(value.u.imm & type_mask(from));

		return ir_opd_imm(value.u.imm & type_mask(to));
	}

	/* A register gets the conversion into a new register. */
	result = new_vreg(context, to);
	inst = push_inst(context, op, to);
	inst->from_type = from;
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: the new register. */
	return vreg_operand(result);
}

/* Emits a copy of an operand into a given register. */
static void
emit_copy_to(
	struct wide_context *context,
	enum ir_type type,
	ir_vreg result,
	struct ir_operand value)
{
	struct ir_inst *inst;

	/* A copy of a register into itself changes nothing and is left out. */
	if (value.kind == IR_OPD_VREG && value.u.vreg == result)
		return;

	/* The copy. */
	inst = push_inst(context, IR_COPY, type);
	inst->result = result;
	inst->a[0] = value;
}

/* Emits a 64-bit load of one half into a given register and returns the register. */
static ir_vreg
emit_load_half(
	struct wide_context *context,
	ir_vreg result,
	struct ir_operand address,
	int64_t offset,
	unsigned align,
	unsigned flags)
{
	struct ir_inst *inst;

	/* The load. */
	inst = push_inst(context, IR_LOAD, IR_I64);
	inst->result = result;
	inst->a[0] = address;
	inst->offset = offset;
	inst->align = align;
	inst->flags = flags;

	/* Succeeded: the register that holds the half. */
	return result;
}

/* Emits a 64-bit store of one half. */
static void
emit_store_half(
	struct wide_context *context,
	struct ir_operand address,
	int64_t offset,
	struct ir_operand value,
	unsigned align,
	unsigned flags)
{
	struct ir_inst *inst;

	/* The store. */
	inst = push_inst(context, IR_STORE, IR_I64);
	inst->a[0] = address;
	inst->a[1] = value;
	inst->offset = offset;
	inst->align = align;
	inst->flags = flags;
}

/* Emits the address of a frame slot and returns the register that holds it. */
static struct ir_operand
emit_slotaddr(
	struct wide_context *context,
	uint32_t slot)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The address is a pointer-typed register. */
	result = new_vreg(context, context->pointer);
	inst = push_inst(context, IR_SLOTADDR, context->pointer);
	inst->result = result;
	inst->slot = slot;

	/* Succeeded: the register. */
	return vreg_operand(result);
}

/* Returns the alignment of one half of a value that is accessed with an alignment: at most 8. */
static unsigned
half_align(
	unsigned align)
{
	/* A half is a 64-bit access, so no alignment above 8 is claimed for it. */
	if (align > 8)
		return 8;

	/* Succeeded: the access alignment, which is no more than 8. */
	return align;
}
