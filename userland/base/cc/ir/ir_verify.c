/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checking a module against the IR rules.
 *
 * Every broken rule is reported as one diagnostic that names the rule
 * (V1 to V30) at the instruction's location, or at the symbol's name when
 * there is no location, and checking goes on so that one run lists every
 * problem.
 *
 * The OpenMP regions a function holds before outlining have their own
 * rules, named O1 to O11 after the numbered rules in ir.h (O8 is checked by
 * the optimizer, the lowering, the back ends and the interpreter at their
 * entry, not here).  A region whose ranges are not sound (O10, O11) is
 * reported and left out of every other region check, so that no check
 * indexes a table by a number that may be outside it.
 *
 * The checks are written against the operation table of the IR: which
 * operands an operation reads, which type each must have, and which type
 * the result register must have.  A checking function returns how many
 * problems it found, so a caller can tell a clean module from a broken one
 * without reading the diagnostic sink.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

static int verify_symbol(const struct ir_module *module, uint32_t index, struct zc_diag *diag);
static int verify_data(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_diag *diag);
static int verify_block(const struct ir_module *module, const struct ir_func *func, const struct ir_block *block, struct zc_diag *diag);
static int verify_inst(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_operand_type(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, unsigned position, enum ir_type expected, struct zc_diag *diag);
static int verify_call(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_asm(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_asm_operand(const struct ir_asm_target *target, const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, unsigned index, struct zc_diag *diag);
static const char *asm_operand_register(const struct ir_asm_target *target, const struct ir_asm *inline_asm, const struct ir_asm_operand *operand);
static int verify_asm_registers(const struct ir_asm_target *target, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_asm_clobbers(const struct ir_asm_target *target, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_asm_text(const struct ir_asm_target *target, const struct ir_inst *inst, struct zc_diag *diag);
static int asm_letter_in(const char *set, char letter);
static int verify_slot_uses(const struct ir_func *func, struct zc_diag *diag);
static int verify_defined_somewhere(const struct ir_func *func, struct zc_diag *diag);
static int is_power_of_two(uint64_t value);
static void verify_report(struct zc_diag *diag, const struct zc_loc *loc, const char *rule, const char *what);
static void report_format(struct zc_diag *diag, const struct zc_loc *loc, const char *rule, const char *format, ...);
static int verify_func_body(const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
static int verify_agg(const struct ir_func *func, const struct ir_agg *agg, struct zc_diag *diag);
static int verify_result(const struct ir_func *func, const struct ir_inst *inst, enum ir_type expected, struct zc_diag *diag);
static int verify_type_class(const struct ir_inst *inst, enum ir_type type, int want_float, struct zc_diag *diag);
static int verify_float_format(const struct ir_module *module, const struct ir_inst *inst, enum ir_type type, struct zc_diag *diag);
static int verify_conversion(const struct ir_inst *inst, struct zc_diag *diag);
static int verify_switch(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_orders(const struct ir_inst *inst, struct zc_diag *diag);
static int verify_references(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_alignment(const struct ir_inst *inst, int zero_allowed, struct zc_diag *diag);
static int verify_return(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
static int verify_params(const struct ir_func *func, struct zc_diag *diag);
static int verify_scopes(const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
static int verify_no_wide(const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
static enum ir_type vreg_type_of(const struct ir_func *func, ir_vreg vreg);
static unsigned order_rank(enum ir_memory_order order);
static const char *func_name(const struct ir_module *module, const struct ir_func *func);
static int verify_regions(const struct ir_func *func, struct zc_diag *diag);
static int verify_region_sound(const struct ir_func *func, const struct ir_omp_region *region, uint32_t number, struct zc_diag *diag, unsigned char *sound);
static int verify_region_flow(const struct ir_func *func, const struct ir_omp_region *region, uint32_t number, struct zc_diag *diag);
static int verify_region_uses(const struct ir_func *func, const struct ir_omp_region *region, uint32_t number, struct zc_diag *diag);
static int verify_region_values(const struct ir_func *func, const struct ir_omp_region *region, uint32_t number, struct zc_diag *diag);
static int verify_region_value(const struct ir_func *func, const struct ir_omp_region *region, uint32_t number, const char *name, const struct ir_operand *operand, int is_condition, struct zc_diag *diag);
static int verify_region_nesting(const struct ir_func *func, const unsigned char *sound, uint32_t number, struct zc_diag *diag);
static int regions_fit(const struct ir_omp_region *first, const struct ir_omp_region *second);
static int ranges_meet(uint32_t first_begin, uint32_t first_end, uint32_t second_begin, uint32_t second_end);
static int terminator_target(const struct ir_inst *inst, unsigned index, uint32_t *target);
static int in_range(uint32_t value, uint32_t begin, uint32_t end);

/*
 * Checks every function and object of the module against the IR rules.
 *
 * Each broken rule is one diagnostic naming the rule.  Returns 0, or -1
 * after diagnostics.
 */
int
ir_verify(
	const struct ir_module *module,
	struct zc_diag *diag)
{
	uint32_t index;
	uint32_t count;
	int problems;
	const struct ir_symbol *symbol;

	/* Walks the symbols in number order so that the diagnostics come out in a fixed order. */
	problems = 0;
	count = ir_symbol_count(module);
	for (index = 0;
	     index < count;
	     index++) {
		problems += verify_symbol(module, index, diag);
		symbol = ir_symbol_at(module, index);

		/* The image of a defined object. */
		if (symbol->kind == IR_SYM_OBJECT && symbol->data != NULL)
			problems += verify_data(module, symbol, diag);

		/* The body of a defined function. */
		if (symbol->kind == IR_SYM_FUNCTION && symbol->func != NULL)
			problems += verify_func_body(module, symbol->func, diag);
	}

	/* Reports that a rule was broken somewhere. */
	if (problems != 0)
		return -1;

	/* Succeeded: no rule is broken. */
	return 0;
}

/*
 * Checks one function against the IR rules: 0, or -1 after diagnostics.
 */
int
ir_verify_func(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	int problems;

	/* Checks the function's own body; symbols and data belong to ir_verify. */
	problems = verify_func_body(module, func, diag);

	/* Reports that a rule was broken in the function. */
	if (problems != 0)
		return -1;

	/* Succeeded: the function breaks no rule. */
	return 0;
}

/* Checks one symbol's name, kind, definition and attributes (V1, V2, V4, V23, V24, V28). */
static int
verify_symbol(
	const struct ir_module *module,
	uint32_t index,
	struct zc_diag *diag)
{
	const struct ir_symbol *symbol;
	int problems;
	int aligned;
	uint32_t found;

	symbol = ir_symbol_at(module, index);
	problems = 0;
	aligned = is_power_of_two(symbol->align);

	/* V1: a symbol has a name, and the name leads back to this very symbol. */
	if (symbol->name == NULL || symbol->name[0] == '\0') {
		report_format(diag, NULL, "V1", "symbol %lu has an empty name", (unsigned long)index);
		problems++;
	} else {
		found = ir_symbol_find(module, symbol->name);
		if (found != index) {
			report_format(diag, NULL, "V1", "symbol '%s' (%lu) is not the symbol its name finds (%lu)", symbol->name, (unsigned long)index, (unsigned long)found);
			problems++;
		}
	}

	/* V2: a defined function has a body and no data. */
	if (symbol->kind == IR_SYM_FUNCTION) {
		if (symbol->defined && symbol->func == NULL) {
			report_format(diag, NULL, "V2", "function '%s' is defined but has no body", symbol->name);
			problems++;
		}

		if (symbol->data != NULL) {
			report_format(diag, NULL, "V2", "function '%s' has data", symbol->name);
			problems++;
		}

		if (symbol->func != NULL && symbol->func->symbol != index) {
			report_format(diag, NULL, "V2", "function body of '%s' belongs to another symbol", symbol->name);
			problems++;
		}

		if (!symbol->defined && symbol->func != NULL) {
			report_format(diag, NULL, "V2", "function '%s' has a body but is not defined", symbol->name);
			problems++;
		}
	}

	/* V2 and V4: a defined object has data, no body and a valid alignment. */
	if (symbol->kind == IR_SYM_OBJECT) {
		if (symbol->defined && symbol->data == NULL) {
			report_format(diag, NULL, "V2", "object '%s' is defined but has no data", symbol->name);
			problems++;
		}

		if (symbol->func != NULL) {
			report_format(diag, NULL, "V2", "object '%s' has a function body", symbol->name);
			problems++;
		}

		if (!symbol->defined && symbol->data != NULL) {
			report_format(diag, NULL, "V2", "object '%s' has data but is not defined", symbol->name);
			problems++;
		}

		if (symbol->defined && !aligned) {
			report_format(diag, NULL, "V4", "object '%s' has alignment %lu", symbol->name, (unsigned long)symbol->align);
			problems++;
		}
	}

	/* V23: only an object can be thread-local. */
	if (symbol->thread_local && symbol->kind != IR_SYM_OBJECT) {
		report_format(diag, NULL, "V23", "thread-local symbol '%s' is not an object", symbol->name);
		problems++;
	}

	/* V24: a defined discardable symbol is internal; an undefined one may be external. */
	if (symbol->discardable && symbol->defined && symbol->linkage != IR_LINK_INTERNAL) {
		report_format(diag, NULL, "V24", "defined discardable symbol '%s' is not internal", symbol->name);
		problems++;
	}

	/* V28: an alias defines nothing itself and is another name of a defined symbol of the same kind. */
	if (symbol->alias != NULL) {
		if (symbol->defined) {
			report_format(diag, NULL, "V28", "alias '%s' is also defined", symbol->name);
			problems++;
		}

		found = ir_symbol_find(module, symbol->alias);
		if (found == IR_NONE) {
			report_format(diag, NULL, "V28", "alias '%s' names the symbol '%s', which does not exist", symbol->name, symbol->alias);
			problems++;
		} else if (!ir_symbol_at(module, found)->defined) {
			report_format(diag, NULL, "V28", "alias '%s' names the symbol '%s', which is not defined", symbol->name, symbol->alias);
			problems++;
		} else if (ir_symbol_at(module, found)->kind != symbol->kind) {
			report_format(diag, NULL, "V28", "alias '%s' and its target '%s' are not of the same kind", symbol->name, symbol->alias);
			problems++;
		}
	}

	/* Succeeded when the count is 0: reports how many rules the symbol breaks. */
	return problems;
}

/* Checks an object's image and relocations (V3). */
static int
verify_data(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_diag *diag)
{
	const struct ir_data *data;
	const struct ir_data_reloc *reloc;
	const struct ir_symbol *target;
	uint64_t *offsets;
	uint64_t moving;
	uint64_t width;
	uint32_t symbol_count;
	size_t index;
	size_t position;
	int problems;

	data = symbol->data;
	problems = 0;
	symbol_count = ir_symbol_count(module);

	/*
	 * The only data relocation the IR has is a pointer slot (struct
	 * ir_data_reloc), so its width is the target's pointer size, not a
	 * literal; a narrower relocation kind would carry its own width here.
	 */
	width = module->target->size[ZC_CT_POINTER];

	/* V3: the image is empty (zero-filled) or exactly as long as the object. */
	if (data->bytes.length != 0 && (uint64_t)data->bytes.length != symbol->size) {
		report_format(diag, NULL, "V3", "object '%s' has %lu image bytes for size %lu", symbol->name, (unsigned long)data->bytes.length, (unsigned long)symbol->size);
		problems++;
	}

	/* V3: each relocation is a whole pointer inside the object, against a symbol of the module. */
	for (index = 0;
	     index < data->relocs.count;
	     index++) {
		reloc = zc_vec_at(&data->relocs, index);
		if (reloc->offset > symbol->size || symbol->size - reloc->offset < width) {
			report_format(diag, NULL, "V3", "relocation at offset %lu of '%s' does not fit in size %lu", (unsigned long)reloc->offset, symbol->name, (unsigned long)symbol->size);
			problems++;
		}

		if (reloc->symbol >= symbol_count) {
			report_format(diag, NULL, "V3", "relocation at offset %lu of '%s' names a missing symbol", (unsigned long)reloc->offset, symbol->name);
			problems++;
			continue;
		}

		/* V23: a thread-local address is not a constant to store in another object. */
		target = ir_symbol_at(module, reloc->symbol);
		if (target->thread_local) {
			report_format(diag, NULL, "V23", "relocation at offset %lu of '%s' points at the thread-local '%s'", (unsigned long)reloc->offset, symbol->name, target->name);
			problems++;
		}
	}

	/* V3: two pointers do not share bytes; the offsets are sorted (nearly sorted in practice) and neighbors compared. */
	if (data->relocs.count > 1) {
		offsets = zc_xmalloc(data->relocs.count * sizeof(*offsets));
		for (index = 0;
		     index < data->relocs.count;
		     index++) {
			reloc = zc_vec_at(&data->relocs, index);
			moving = reloc->offset;
			position = index;
			while (position > 0 && offsets[position - 1] > moving) {
				offsets[position] = offsets[position - 1];
				position--;
			}

			offsets[position] = moving;
		}

		for (index = 1;
		     index < data->relocs.count;
		     index++) {
			if (offsets[index] - offsets[index - 1] < width) {
				report_format(diag, NULL, "V3", "relocations at offsets %lu and %lu of '%s' overlap", (unsigned long)offsets[index - 1], (unsigned long)offsets[index], symbol->name);
				problems++;
			}
		}

		free(offsets);
	}

	/* Reports how many rules the object breaks. */
	return problems;
}

/* Checks a block's terminator placement and its instructions (V5). */
static int
verify_block(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_block *block,
	struct zc_diag *diag)
{
	const struct ir_inst *inst;
	uint32_t count;
	uint32_t index;
	int problems;
	int terminator;

	problems = 0;
	count = ir_inst_count(block);

	/* V5: a block is never empty, since it ends in a terminator. */
	if (count == 0) {
		report_format(diag, NULL, "V5", "%s: block b%lu is empty", func_name(module, func), (unsigned long)block->index);
		return 1;
	}

	/* V5: the last instruction is a terminator and no other instruction is. */
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);
		terminator = ir_op_is_terminator(inst->op);
		if (index + 1 == count && !terminator) {
			report_format(diag, &inst->loc, "V5", "%s: block b%lu does not end in a terminator", func_name(module, func), (unsigned long)block->index);
			problems++;
		}

		if (index + 1 != count && terminator) {
			report_format(diag, &inst->loc, "V5", "%s: terminator %s is not at the end of block b%lu", func_name(module, func), ir_op_name(inst->op), (unsigned long)block->index);
			problems++;
		}

		problems += verify_inst(module, func, inst, diag);
	}

	/* Reports how many rules the block breaks. */
	return problems;
}

/* Checks one instruction's operands, result and fields. */
static int
verify_inst(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	int problems;
	enum ir_type pointer;
	enum ir_type type;
	enum ir_type from;
	unsigned expected_cond_low;
	unsigned expected_cond_high;

	pointer = ir_pointer_type(module);
	problems = 0;
	type = inst->type;
	from = inst->from_type;

	/* Rejects an operation outside the enumeration before anything indexes by it. */
	if ((unsigned)inst->op > (unsigned)IR_UNREACHABLE) {
		report_format(diag, &inst->loc, "V8", "%s: unknown operation %u", func_name(module, func), (unsigned)inst->op);
		return 1;
	}

	/* V6: symbols, blocks and slots an operand names exist. */
	problems += verify_references(module, func, inst, diag);

	/* V10: the floating formats of the instruction suit the target. */
	problems += verify_float_format(module, inst, type, diag);
	if (inst->op >= IR_SEXT && inst->op <= IR_FPTRUNC)
		problems += verify_float_format(module, inst, from, diag);

	/* Checks the operands, the result and the fields of the operation. */
	switch (inst->op) {
	case IR_COPY:
		/* V8: a copy holds a scalar and takes a source of the same type. */
		if (type == IR_VOID || type == IR_BLK) {
			report_format(diag, &inst->loc, "V8", "copy of type %s", ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		break;

	case IR_CONST:
		/* V8: a constant is a scalar and has no operands. */
		if (type == IR_VOID || type == IR_BLK) {
			report_format(diag, &inst->loc, "V8", "const of type %s", ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, type, diag);
		break;

	case IR_SLOTADDR:
		/* V7 and V6: the address of a slot that exists. */
		problems += verify_result(func, inst, pointer, diag);
		break;

	case IR_GLOBALADDR:
		/* V7 and V8: the address of a symbol, written as a GLOBAL operand. */
		problems += verify_result(func, inst, pointer, diag);
		if (inst->a[0].kind != IR_OPD_GLOBAL) {
			report_format(diag, &inst->loc, "V8", "globaladdr needs a symbol operand");
			problems++;
		}

		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		/* V8: integer arithmetic reads two operands of the operation's integer type. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		break;

	case IR_NEG:
	case IR_NOT:
		/* V8: a unary integer operation reads one operand of its type. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		break;

	case IR_MULHU:
	case IR_MULHS:
		/* V8: high-half 64-bit multiplication reads two I64 operands and produces I64. */
		if (type != IR_I64) {
			report_format(diag, &inst->loc, "V8", "%s requires type i64, not %s", ir_op_name(inst->op), ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, IR_I64, diag);
		problems += verify_operand_type(module, func, inst, 0, IR_I64, diag);
		problems += verify_operand_type(module, func, inst, 1, IR_I64, diag);
		break;

	case IR_ROTL:
		/* V8: bit rotation reads two operands of its I32 or I64 type and produces that type. */
		if (type != IR_I32 && type != IR_I64) {
			report_format(diag, &inst->loc, "V8", "%s requires type i32 or i64, not %s", ir_op_name(inst->op), ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		/* V8: floating arithmetic reads two floating operands of its type. */
		problems += verify_type_class(inst, type, 1, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		break;

	case IR_FNEG:
		/* V8: a floating negation reads one floating operand. */
		problems += verify_type_class(inst, type, 1, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		break;

	case IR_ICMP:
	case IR_FCMP:
		/* V8: a comparison reads two operands of its type, with a condition of its kind, and gives an I32. */
		problems += verify_type_class(inst, type, inst->op == IR_FCMP, diag);
		expected_cond_low = (unsigned)IR_EQ;
		expected_cond_high = (unsigned)IR_UGE;
		if (inst->op == IR_FCMP) {
			expected_cond_low = (unsigned)IR_FEQ;
			expected_cond_high = (unsigned)IR_FGE;
		}

		if ((unsigned)inst->cond < expected_cond_low || (unsigned)inst->cond > expected_cond_high) {
			report_format(diag, &inst->loc, "V8", "%s with condition %u of the wrong kind", ir_op_name(inst->op), (unsigned)inst->cond);
			problems++;
		}

		problems += verify_result(func, inst, IR_I32, diag);
		problems += verify_operand_type(module, func, inst, 0, type, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		/* V10 and V8: the widths run the right way, the operand has the from type, the result the to type. */
		problems += verify_conversion(inst, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, from, diag);
		break;

	case IR_LOAD:
		/* V17, V8 and V4: a load of a scalar from an address. */
		if (type == IR_VOID || type == IR_BLK) {
			report_format(diag, &inst->loc, "V17", "load of type %s", ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_alignment(inst, 1, diag);
		break;

	case IR_STORE:
		/* V17, V8 and V4: a store of a scalar to an address. */
		if (type == IR_VOID || type == IR_BLK) {
			report_format(diag, &inst->loc, "V17", "store of type %s", ir_type_name(type));
			problems++;
		}

		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		problems += verify_alignment(inst, 1, diag);
		break;

	case IR_MEMCPY:
		/* V18, V8 and V4: a copy of at least one byte between two addresses. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, pointer, diag);
		if (inst->size < 1) {
			report_format(diag, &inst->loc, "V18", "memcpy of size 0");
			problems++;
		}

		problems += verify_alignment(inst, 0, diag);
		break;

	case IR_MEMSET:
		/* V18, V8 and V4: a fill of at least one byte at an address with an I32 byte. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, IR_I32, diag);
		if (inst->size < 1) {
			report_format(diag, &inst->loc, "V18", "memset of size 0");
			problems++;
		}

		problems += verify_alignment(inst, 0, diag);
		break;

	case IR_ALLOCA:
		/* V8 and V4: a block of a given pointer-sized size and alignment. */
		problems += verify_result(func, inst, pointer, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_alignment(inst, 0, diag);
		break;

	case IR_STACKSAVE:
		/* V7: a saved stack position is a pointer-typed register. */
		problems += verify_result(func, inst, pointer, diag);
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		/* V7: the frame pointer and the return address are pointer-typed registers. */
		problems += verify_result(func, inst, pointer, diag);
		break;

	case IR_STACKRESTORE:
		/* V19: the position restored is a register that holds a pointer-typed value. */
		problems += verify_result(func, inst, IR_VOID, diag);
		if (inst->a[0].kind != IR_OPD_VREG) {
			report_format(diag, &inst->loc, "V19", "stackrestore needs a register");
			problems++;
		} else {
			problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		}

		break;

	case IR_ATOMIC_LOAD:
		/* V20 and V21: an atomic read of an integer through a pointer-typed address. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_orders(inst, diag);
		break;

	case IR_ATOMIC_STORE:
		/* V20 and V21: an atomic write of an integer through a pointer-typed address. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		problems += verify_orders(inst, diag);
		break;

	case IR_ATOMIC_RMW:
		/* V20, V21 and V22: an atomic read-modify-write with one of the six operations. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, type, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, type, diag);
		if ((unsigned)inst->rmw_op > (unsigned)IR_RMW_XOR) {
			report_format(diag, &inst->loc, "V22", "read-modify-write operation %u is unknown", (unsigned)inst->rmw_op);
			problems++;
		}

		problems += verify_orders(inst, diag);
		break;

	case IR_CMPXCHG:
		/* V20 and V21: a compare-exchange gives an I32 and reads two addresses and a value. */
		problems += verify_type_class(inst, type, 0, diag);
		problems += verify_result(func, inst, IR_I32, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, pointer, diag);
		problems += verify_operand_type(module, func, inst, 2, type, diag);
		problems += verify_orders(inst, diag);
		break;

	case IR_FENCE:
		/* V7: a fence has no result. */
		problems += verify_result(func, inst, IR_VOID, diag);
		break;

	case IR_CALL:
		/* V11: the call description is checked on its own. */
		problems += verify_call(module, func, inst, diag);
		break;

	case IR_ASM:
		/* V25: the inline assembly description is checked on its own. */
		problems += verify_asm(module, func, inst, diag);
		break;

	case IR_VASTART:
		/* V13 and V8: va_start only in a variadic function, on an address. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		if (!func->variadic) {
			report_format(diag, &inst->loc, "V13", "%s: vastart in a function that is not variadic", func_name(module, func));
			problems++;
		}

		break;

	case IR_VAARG:
		/* V8: a scalar fetch gives a register; an aggregate fetch copies to an address. */
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		if (type == IR_BLK) {
			problems += verify_result(func, inst, IR_VOID, diag);
			problems += verify_operand_type(module, func, inst, 1, pointer, diag);
			if (inst->agg == NULL) {
				report_format(diag, &inst->loc, "V8", "vaarg of an aggregate without a layout");
				problems++;
			} else {
				problems += verify_agg(func, inst->agg, diag);
			}
		} else {
			if (type == IR_VOID) {
				report_format(diag, &inst->loc, "V8", "vaarg of type void");
				problems++;
			}

			problems += verify_result(func, inst, type, diag);
		}

		break;

	case IR_VACOPY:
		/* V8: both va_list objects are addresses. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		problems += verify_operand_type(module, func, inst, 1, pointer, diag);
		break;

	case IR_VAEND:
		/* V8: the va_list object is an address. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, pointer, diag);
		break;

	case IR_BR:
		/* V8: the jump names a block. */
		problems += verify_result(func, inst, IR_VOID, diag);
		if (inst->a[0].kind != IR_OPD_BLOCK) {
			report_format(diag, &inst->loc, "V8", "br needs a block operand");
			problems++;
		}

		break;

	case IR_CBR:
		/* V8: the branch reads an I32 condition and names two blocks. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_operand_type(module, func, inst, 0, IR_I32, diag);
		if (inst->a[1].kind != IR_OPD_BLOCK || inst->a[2].kind != IR_OPD_BLOCK) {
			report_format(diag, &inst->loc, "V8", "cbr needs two block operands");
			problems++;
		}

		break;

	case IR_SWITCH:
		/* V14: the switch table is checked on its own. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_switch(module, func, inst, diag);
		break;

	case IR_RET:
		/* V12: the returned value suits the function's return type. */
		problems += verify_result(func, inst, IR_VOID, diag);
		problems += verify_return(module, func, inst, diag);
		break;

	case IR_UNREACHABLE:
		/* V7: a marker has no result. */
		problems += verify_result(func, inst, IR_VOID, diag);
		if ((inst->flags & ~IR_FLAG_TRAP) != 0) {
			report_format(diag, &inst->loc, "V7", "unreachable has a flag other than trap");
			problems++;
		}

		break;
	}

	/* Reports how many rules the instruction breaks. */
	return problems;
}

/* Checks that operand position has the expected type (V8, V9, V6). */
static int
verify_operand_type(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	unsigned position,
	enum ir_type expected,
	struct zc_diag *diag)
{
	const struct ir_operand *operand;
	enum ir_type actual;
	int integer_expected;
	enum ir_type pointer;

	pointer = ir_pointer_type(module);
	operand = &inst->a[position];
	integer_expected = ir_type_is_int(expected);

	/* Checks the operand by what kind of operand it is. */
	switch (operand->kind) {
	case IR_OPD_NONE:
		/* V8: a needed operand is missing. */
		report_format(diag, &inst->loc, "V8", "%s: operand %u is missing", ir_op_name(inst->op), position);
		return 1;

	case IR_OPD_VREG:
		/* V6: the register exists. */
		if (operand->u.vreg == 0 || operand->u.vreg > func->vreg_count) {
			report_format(diag, &inst->loc, "V6", "%s: operand %u names register %lu out of range", ir_op_name(inst->op), position, (unsigned long)operand->u.vreg);
			return 1;
		}

		/* V8: the register holds the type the operation needs. */
		actual = vreg_type_of(func, operand->u.vreg);
		if (actual != expected) {
			report_format(diag, &inst->loc, "V8", "%s: operand %u (v%lu) has type %s, expected %s", ir_op_name(inst->op), position, (unsigned long)operand->u.vreg, ir_type_name(actual), ir_type_name(expected));
			return 1;
		}

		break;

	case IR_OPD_IMM:
		/* V9: an immediate is an integer, so only an integer context takes it. */
		if (!integer_expected) {
			report_format(diag, &inst->loc, "V9", "%s: operand %u is an immediate where %s is needed", ir_op_name(inst->op), position, ir_type_name(expected));
			return 1;
		}

		break;

	case IR_OPD_GLOBAL:
		/* V8: the address of a symbol has the target's pointer type. */
		if (expected != pointer) {
			report_format(diag, &inst->loc, "V8", "%s: operand %u is a symbol address where %s is needed", ir_op_name(inst->op), position, ir_type_name(expected));
			return 1;
		}

		break;

	case IR_OPD_BLOCK:
		/* V8: a block is not a value. */
		report_format(diag, &inst->loc, "V8", "%s: operand %u is a block where a value is needed", ir_op_name(inst->op), position);
		return 1;
	}

	/* Succeeded: the operand has the expected type. */
	return 0;
}

/* Checks a call's description (V11, V8, V23). */
static int
verify_call(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_call *call;
	const struct ir_call_arg *arg;
	const struct ir_symbol *callee;
	struct ir_inst probe;
	unsigned index;
	int problems;
	enum ir_type pointer;
	uint32_t symbol_count;

	pointer = ir_pointer_type(module);
	call = inst->call;
	problems = 0;
	symbol_count = ir_symbol_count(module);

	/* V11: a call instruction carries a description. */
	if (call == NULL) {
		report_format(diag, &inst->loc, "V11", "%s: call without a description", func_name(module, func));
		return 1;
	}

	/* V26: the Microsoft x64 convention belongs to an x86_64 module. */
	if (call->call_conv == IR_CC_MS_X64 && module->target->arch != ZC_ARCH_X86_64) {
		report_format(diag, &inst->loc, "V26", "%s: call of the Microsoft x64 convention in a module for another target", func_name(module, func));
		problems++;
	}

	/* V29: regparm belongs to an i386 module and to a call that is not variadic. */
	if (IR_CC_REGPARM_COUNT(call->call_conv) != 0 && module->target->arch != ZC_ARCH_I386) {
		report_format(diag, &inst->loc, "V29", "%s: call of the regparm convention in a module for another target", func_name(module, func));
		problems++;
	}

	if (IR_CC_REGPARM_COUNT(call->call_conv) != 0 && call->variadic) {
		report_format(diag, &inst->loc, "V29", "%s: variadic call of the regparm convention", func_name(module, func));
		problems++;
	}

	/* V11: the instruction's type is the return type. */
	if (inst->type != call->ret_type) {
		report_format(diag, &inst->loc, "V11", "call type %s differs from its return type %s", ir_type_name(inst->type), ir_type_name(call->ret_type));
		problems++;
	}

	/* V7: a scalar return has a register of its type; a void or aggregate return has none. */
	if (call->ret_type == IR_VOID || call->ret_type == IR_BLK)
		problems += verify_result(func, inst, IR_VOID, diag);
	else
		problems += verify_result(func, inst, call->ret_type, diag);

	/* V11: the callee is a function symbol at offset 0, or a pointer-typed register. */
	if (call->callee.kind == IR_OPD_GLOBAL) {
		if (call->callee.u.global.symbol >= symbol_count) {
			report_format(diag, &inst->loc, "V6", "call names a missing symbol");
			problems++;
		} else {
			callee = ir_symbol_at(module, call->callee.u.global.symbol);
			if (callee->kind != IR_SYM_FUNCTION) {
				report_format(diag, &inst->loc, "V11", "call of '%s', which is not a function", callee->name);
				problems++;
			}

			if (call->callee.u.global.offset != 0) {
				report_format(diag, &inst->loc, "V11", "call of '%s' at a nonzero offset", callee->name);
				problems++;
			}

			if (callee->thread_local) {
				report_format(diag, &inst->loc, "V23", "call of the thread-local '%s'", callee->name);
				problems++;
			}
		}
	} else if (call->callee.kind == IR_OPD_VREG) {
		memset(&probe, 0, sizeof(probe));
		probe.op = IR_CALL;
		probe.loc = inst->loc;
		probe.a[0] = call->callee;
		problems += verify_operand_type(module, func, &probe, 0, pointer, diag);
	} else {
		report_format(diag, &inst->loc, "V11", "call needs a symbol or a register as the callee");
		problems++;
	}

	/* V11: the fixed count suits the argument count and the variadic flag. */
	if (call->fixed_count > call->arg_count) {
		report_format(diag, &inst->loc, "V11", "fixed count %u is above the argument count %u", call->fixed_count, call->arg_count);
		problems++;
	}

	if (!call->variadic && call->fixed_count != call->arg_count) {
		report_format(diag, &inst->loc, "V11", "call that is not variadic has fixed count %u of %u arguments", call->fixed_count, call->arg_count);
		problems++;
	}

	/* V11 and V8: each argument has a type, a layout when it is an aggregate, and a value of that type. */
	for (index = 0;
	     index < call->arg_count;
	     index++) {
		arg = &call->args[index];
		memset(&probe, 0, sizeof(probe));
		probe.op = IR_CALL;
		probe.loc = inst->loc;
		probe.a[0] = arg->value;

		if (arg->type == IR_VOID) {
			report_format(diag, &inst->loc, "V11", "argument %u has type void", index);
			problems++;
		} else if (arg->type == IR_BLK) {
			if (arg->agg == NULL) {
				report_format(diag, &inst->loc, "V11", "aggregate argument %u has no layout", index);
				problems++;
			} else {
				problems += verify_agg(func, arg->agg, diag);
			}

			problems += verify_operand_type(module, func, &probe, 0, pointer, diag);
		} else {
			problems += verify_float_format(module, inst, arg->type, diag);
			problems += verify_operand_type(module, func, &probe, 0, arg->type, diag);
		}
	}

	/* V11: an aggregate return has a layout and an address to write to. */
	if (call->ret_type == IR_BLK) {
		if (call->ret_agg == NULL) {
			report_format(diag, &inst->loc, "V11", "aggregate return without a layout");
			problems++;
		} else {
			problems += verify_agg(func, call->ret_agg, diag);
		}

		memset(&probe, 0, sizeof(probe));
		probe.op = IR_CALL;
		probe.loc = inst->loc;
		probe.a[0] = call->ret_address;
		problems += verify_operand_type(module, func, &probe, 0, pointer, diag);
	}

	/* Reports how many rules the call breaks. */
	return problems;
}

/* Tells whether the letter is one of the set; the letter zero is in none. */
static int
asm_letter_in(
	const char *set,
	char letter)
{
	if (letter == '\0')
		return 0;

	if (strchr(set, letter) != NULL)
		return 1;

	return 0;
}

/* Checks an inline assembly statement (V25, V6, V8, V9). */
static int
verify_asm(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_asm_target *target;
	const struct ir_asm *inline_asm;
	unsigned index;
	int problems;

	problems = 0;
	inline_asm = inst->inline_asm;

	/* V25: the instruction carries a description. */
	if (inline_asm == NULL) {
		report_format(diag, &inst->loc, "V25", "asm without a description");
		return 1;
	}

	/* V25: no result, void type, and no flag but volatile. */
	if (inst->result != 0 || inst->type != IR_VOID) {
		report_format(diag, &inst->loc, "V25", "asm has a result or a type");
		problems++;
	}

	if ((inst->flags & ~IR_FLAG_VOLATILE) != 0) {
		report_format(diag, &inst->loc, "V25", "asm has a flag other than volatile");
		problems++;
	}

	/* V25: the counts and the text. */
	if (inline_asm->operand_count > IR_ASM_MAX_OPERANDS || inline_asm->output_count > inline_asm->operand_count || inline_asm->clobber_count > IR_ASM_MAX_CLOBBERS) {
		report_format(diag, &inst->loc, "V25", "asm has too many operands or clobbers, or more outputs than operands");
		return problems + 1;
	}

	if (inline_asm->text == NULL) {
		report_format(diag, &inst->loc, "V25", "asm without a text");
		return problems + 1;
	}

	/* V25: only a target with a table of asm letters and registers lowers an asm statement. */
	target = NULL;
	if (module->target != NULL)
		target = ir_asm_target_of(module->target->arch);

	if (target == NULL) {
		report_format(diag, &inst->loc, "V25", "asm is not supported on this target");
		return problems + 1;
	}

	/* V25: a basic statement has no operands and no clobbers. */
	if ((inline_asm->flags & IR_ASM_BASIC) != 0 && (inline_asm->operand_count != 0 || inline_asm->clobber_count != 0)) {
		report_format(diag, &inst->loc, "V25", "a basic asm has operands or clobbers");
		problems++;
	}

	/* The operands one by one, then what they share. */
	for (index = 0;
	     index < inline_asm->operand_count;
	     index++)
		problems += verify_asm_operand(target, module, func, inst, index, diag);

	if (problems == 0)
		problems += verify_asm_registers(target, inst, diag);

	problems += verify_asm_clobbers(target, inst, diag);
	if ((inline_asm->flags & IR_ASM_BASIC) == 0 && problems == 0)
		problems += verify_asm_text(target, inst, diag);

	/* Reports how many rules the statement breaks. */
	return problems;
}

/* Checks one operand of an inline assembly statement: its flags, letter, type and value. */
static int
verify_asm_operand(
	const struct ir_asm_target *target,
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	unsigned index,
	struct zc_diag *diag)
{
	const struct ir_asm *inline_asm;
	const struct ir_asm_operand *operand;
	const struct ir_asm_operand *output;
	struct ir_inst probe;
	enum ir_type pointer;
	enum ir_type expected;
	unsigned other;
	unsigned number;
	int is_output;
	int is_address;
	int allows_imm;
	int allows_global;
	int problems;
	char letter;

	problems = 0;
	pointer = ir_pointer_type(module);
	inline_asm = inst->inline_asm;
	operand = &inline_asm->operands[index];
	letter = operand->letter;
	is_output = index < inline_asm->output_count;

	/* V25: an output is written, an input is not, and only an output is early. */
	if (is_output != 0 && (operand->flags & IR_ASM_OPD_OUT) == 0) {
		report_format(diag, &inst->loc, "V25", "asm output %u is not marked as an output", index);
		problems++;
	}

	if (is_output == 0 && (operand->flags & (IR_ASM_OPD_OUT | IR_ASM_OPD_EARLY)) != 0) {
		report_format(diag, &inst->loc, "V25", "asm input %u is marked as an output", index);
		problems++;
	}

	if ((operand->flags & ~(IR_ASM_OPD_OUT | IR_ASM_OPD_EARLY)) != 0) {
		report_format(diag, &inst->loc, "V25", "asm operand %u has an unknown flag", index);
		problems++;
	}

	if ((operand->flags & IR_ASM_OPD_EARLY) != 0 && (operand->flags & IR_ASM_OPD_OUT) == 0) {
		report_format(diag, &inst->loc, "V25", "asm operand %u is early without being an output", index);
		problems++;
	}

	/* V25: a register variable's register is one an asm may use, of the class and the register the letter allows. */
	if (operand->reg != NULL) {
		if (ir_asm_is_clobber_name(target, operand->reg) == 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u is in '%s', which is not a register an asm may use", index, operand->reg);
			problems++;
		} else if (asm_letter_in(target->general_letters, letter) == 0 && asm_letter_in(target->vector_letters, letter) == 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c is in a register", index, letter);
			problems++;
		} else if (asm_letter_in(target->vector_letters, letter) != ir_asm_register_is_vector(target, operand->reg)) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c is in '%s' of the other class", index, letter, operand->reg);
			problems++;
		} else if (ir_asm_fixed_name(target, letter) != NULL && strcmp(ir_asm_fixed_name(target, letter), operand->reg) != 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c is not in '%s'", index, letter, operand->reg);
			problems++;
		}
	}

	/* V25: the letter suits the side it is on, and fixes the type and the value the operand may have. */
	is_address = 0;
	allows_imm = 0;
	allows_global = 0;
	expected = IR_VOID;
	if (asm_letter_in(target->vector_letters, letter) != 0) {
		expected = operand->type;
		if (operand->type != IR_F32 && operand->type != IR_F64) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c has type %s", index, letter, ir_type_name(operand->type));
			problems++;
		}
	} else if (letter == 'm') {
		is_address = 1;
		allows_global = 1;
		if (operand->type != IR_VOID) {
			report_format(diag, &inst->loc, "V25", "asm memory operand %u has type %s", index, ir_type_name(operand->type));
			problems++;
		}
	} else if (letter == 'i' || letter == 'n') {
		allows_imm = 1;
		if (is_output != 0) {
			report_format(diag, &inst->loc, "V25", "asm output %u has the letter %c", index, letter);
			problems++;
		}

		if (!ir_type_is_int(operand->type)) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c has type %s", index, letter, ir_type_name(operand->type));
			problems++;
		}

		expected = operand->type;
	} else if (letter >= '0' && letter <= '9') {
		number = (unsigned)(letter - '0');
		if (is_output != 0) {
			report_format(diag, &inst->loc, "V25", "asm output %u has a matching letter", index);
			problems++;
		} else if (number >= inline_asm->output_count) {
			report_format(diag, &inst->loc, "V25", "asm matching input %u names output %u, which does not exist", index, number);
			problems++;
		} else {
			output = &inline_asm->operands[number];
			if (output->letter == 'm') {
				report_format(diag, &inst->loc, "V25", "asm matching input %u names a memory output", index);
				problems++;
			} else if (asm_letter_in(target->vector_letters, output->letter) != 0) {
				if (operand->type != output->type) {
					report_format(diag, &inst->loc, "V25", "asm matching input %u differs in type from output %u", index, number);
					problems++;
				}

				expected = operand->type;
			} else {
				allows_imm = 1;
				allows_global = 1;
				if (!ir_type_is_int(operand->type)) {
					report_format(diag, &inst->loc, "V25", "asm matching input %u has type %s", index, ir_type_name(operand->type));
					problems++;
				}

				expected = operand->type;
			}
		}

		/* One output is matched by at most one input. */
		for (other = 0;
		     other < index;
		     other++) {
			if (inline_asm->operands[other].letter == letter) {
				report_format(diag, &inst->loc, "V25", "asm output %u is matched by more than one input", number);
				problems++;
				break;
			}
		}
	} else if (asm_letter_in(target->general_letters, letter) != 0) {
		allows_imm = is_output == 0;
		allows_global = is_output == 0;
		expected = operand->type;
		if (!ir_type_is_int(operand->type)) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c has type %s", index, letter, ir_type_name(operand->type));
			problems++;
		}
	} else {
		report_format(diag, &inst->loc, "V25", "asm operand %u has the unknown letter '%c'", index, letter);
		return problems + 1;
	}

	/* An output of a register letter is the address of a slot; the address holds the type of the operand. */
	if (is_output != 0 && is_address == 0) {
		is_address = 1;
		allows_global = 0;
		allows_imm = 0;
	}

	if (is_address != 0)
		expected = pointer;

	/* V25 and V6: the value is of a kind the letter allows, and a register or a symbol that exists. */
	switch (operand->value.kind) {
	case IR_OPD_VREG:
		/* A constant operand is an immediate: the template names its value, not a register. */
		if (letter == 'i' || letter == 'n') {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c must be an immediate", index, letter);
			problems++;
			break;
		}

		memset(&probe, 0, sizeof(probe));
		probe.op = IR_ASM;
		probe.loc = inst->loc;
		probe.a[0] = operand->value;
		if (expected != IR_VOID)
			problems += verify_operand_type(module, func, &probe, 0, expected, diag);

		break;

	case IR_OPD_IMM:
		if (allows_imm == 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c cannot be an immediate", index, letter);
			problems++;
		}

		break;

	case IR_OPD_GLOBAL:
		if (allows_global == 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u of letter %c cannot be a symbol address", index, letter);
			problems++;
		} else if (expected != IR_VOID && expected != pointer && is_address == 0) {
			report_format(diag, &inst->loc, "V25", "asm operand %u is a symbol address of type %s", index, ir_type_name(expected));
			problems++;
		}

		if (operand->value.u.global.symbol >= ir_symbol_count(module)) {
			report_format(diag, &inst->loc, "V6", "asm operand %u names a missing symbol", index);
			problems++;
		}

		break;

	default:
		report_format(diag, &inst->loc, "V25", "asm operand %u has no value", index);
		problems++;
		break;
	}

	/* Reports how many rules the operand breaks. */
	return problems;
}

/* Returns the register an operand is fixed to: by a register variable, by its letter, or by the output it is tied to; NULL for none. */
static const char *
asm_operand_register(
	const struct ir_asm_target *target,
	const struct ir_asm *inline_asm,
	const struct ir_asm_operand *operand)
{
	const struct ir_asm_operand *tied;

	/* A digit takes the register of its output. */
	tied = operand;
	if (operand->letter >= '0' && operand->letter <= '9' && (unsigned)(operand->letter - '0') < inline_asm->output_count)
		tied = &inline_asm->operands[operand->letter - '0'];

	if (tied->reg != NULL)
		return tied->reg;

	/* Succeeded: the register of the letter, if it fixes one. */
	return ir_asm_fixed_name(target, tied->letter);
}

/* Checks that no two outputs, no two inputs and no early output and input share a fixed register (V25). */
static int
verify_asm_registers(
	const struct ir_asm_target *target,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_asm *inline_asm;
	const struct ir_asm_operand *operand;
	const struct ir_asm_operand *other;
	const char *name;
	const char *other_name;
	unsigned index;
	unsigned second;
	int problems;

	problems = 0;
	inline_asm = inst->inline_asm;
	for (index = 0;
	     index < inline_asm->operand_count;
	     index++) {
		operand = &inline_asm->operands[index];
		name = asm_operand_register(target, inline_asm, operand);

		if (name == NULL)
			continue;

		for (second = index + 1;
		     second < inline_asm->operand_count;
		     second++) {
			other = &inline_asm->operands[second];
			other_name = asm_operand_register(target, inline_asm, other);

			if (other_name == NULL || strcmp(name, other_name) != 0)
				continue;

			/* Two outputs, or two inputs. */
			if ((index < inline_asm->output_count) == (second < inline_asm->output_count)) {
				report_format(diag, &inst->loc, "V25", "two asm %s use the register '%s'", index < inline_asm->output_count ? "outputs" : "inputs", name);
				problems++;
				continue;
			}

			/* An early output and an input, unless the input is tied to that output. */
			if ((operand->flags & IR_ASM_OPD_EARLY) != 0 && other->letter != (char)('0' + (int)index)) {
				report_format(diag, &inst->loc, "V25", "an early-clobber asm output and an input use the register '%s'", name);
				problems++;
			}
		}
	}

	/* The registers the statement clobbers are not the registers of an operand. */
	for (index = 0;
	     index < inline_asm->clobber_count;
	     index++) {
		for (second = 0;
		     second < inline_asm->operand_count;
		     second++) {
			other = &inline_asm->operands[second];
			other_name = asm_operand_register(target, inline_asm, other);

			if (other_name != NULL && inline_asm->clobbers[index] != NULL && strcmp(inline_asm->clobbers[index], other_name) == 0) {
				report_format(diag, &inst->loc, "V25", "the asm clobber '%s' is the register of an operand", other_name);
				problems++;
				break;
			}
		}
	}

	/* Reports how many rules the registers break. */
	return problems;
}

/* Checks that every clobber names a register of the target (V25). */
static int
verify_asm_clobbers(
	const struct ir_asm_target *target,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_asm *inline_asm;
	unsigned index;
	int problems;
	int found;

	problems = 0;
	inline_asm = inst->inline_asm;
	for (index = 0;
	     index < inline_asm->clobber_count;
	     index++) {
		found = 0;
		if (inline_asm->clobbers[index] != NULL && ir_asm_is_clobber_name(target, inline_asm->clobbers[index]) != 0)
			found = 1;

		if (found == 0) {
			report_format(diag, &inst->loc, "V25", "unknown asm clobber '%s'", inline_asm->clobbers[index] != NULL ? inline_asm->clobbers[index] : "(null)");
			problems++;
		}
	}

	/* Reports how many clobbers break the rule. */
	return problems;
}

/* Checks the template of an extended statement: %% or % with an optional modifier and an operand number (V25). */
static int
verify_asm_text(
	const struct ir_asm_target *target,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_asm *inline_asm;
	const struct ir_asm_operand *operand;
	const char *cursor;
	unsigned long number;
	char modifier;
	char letter;
	int problems;
	int fits;

	problems = 0;
	inline_asm = inst->inline_asm;
	cursor = inline_asm->text;
	while (*cursor != '\0') {
		if (*cursor != '%') {
			cursor++;
			continue;
		}

		cursor++;
		if (*cursor == '%') {
			cursor++;
			continue;
		}

		/* An optional modifier, then the decimal number of an operand. */
		modifier = '\0';
		if (*cursor != '\0' && (asm_letter_in(target->general_modifiers, *cursor) != 0 || asm_letter_in(target->vector_modifiers, *cursor) != 0 || asm_letter_in(target->constant_modifiers, *cursor) != 0)) {
			modifier = *cursor;
			cursor++;
		}

		if (*cursor < '0' || *cursor > '9') {
			report_format(diag, &inst->loc, "V25", "the asm text has a '%%' that names no operand");
			return problems + 1;
		}

		number = 0;
		while (*cursor >= '0' && *cursor <= '9') {
			number = number * 10 + (unsigned long)(*cursor - '0');
			if (number > 1000)
				number = 1000;

			cursor++;
		}

		if (number >= inline_asm->operand_count) {
			report_format(diag, &inst->loc, "V25", "the asm text names operand %lu, but there are %u", number, inline_asm->operand_count);
			problems++;
			continue;
		}

		/* The modifier has to suit the operand: a size for a general register, c for a constant. */
		operand = &inline_asm->operands[number];
		letter = operand->letter;
		if (letter >= '0' && letter <= '9' && (unsigned)(letter - '0') < inline_asm->output_count)
			letter = inline_asm->operands[letter - '0'].letter;

		if (modifier != '\0') {
			if (asm_letter_in(target->constant_modifiers, modifier) != 0)
				fits = operand->letter == 'i' || operand->letter == 'n';
			else if (asm_letter_in(target->general_modifiers, modifier) != 0)
				fits = asm_letter_in(target->general_letters, letter);
			else
				fits = asm_letter_in(target->vector_letters, letter);

			if (fits == 0) {
				report_format(diag, &inst->loc, "V25", "the asm modifier '%c' does not fit operand %lu", modifier, number);
				problems++;
			}
		}
	}

	/* Reports how many references break the rule. */
	return problems;
}

/* V16: the address of a slot that does not escape is only used to load and store through. */
static int
verify_slot_uses(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	unsigned char *restricted;
	size_t block_number;
	uint32_t index;
	unsigned position;
	unsigned arg_number;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_slot *slot;
	int problems;

	problems = 0;
	restricted = zc_xcalloc((size_t)func->vreg_count + 1, 1);

	/* Marks the registers that hold the address of a slot that does not escape. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != IR_SLOTADDR || inst->slot >= func->slots.count)
				continue;

			slot = ir_slot_at(func, inst->slot);
			if (!slot->address_taken && inst->result != 0 && inst->result <= func->vreg_count)
				restricted[inst->result] = 1;
		}
	}

	/* Finds every use of a marked register other than the address of a load or a store. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			for (position = 0;
			     position < 3;
			     position++) {
				if (inst->a[position].kind != IR_OPD_VREG)
					continue;

				if (inst->a[position].u.vreg > func->vreg_count || !restricted[inst->a[position].u.vreg])
					continue;

				if ((inst->op == IR_LOAD || inst->op == IR_STORE) && position == 0)
					continue;

				report_format(diag, &inst->loc, "V16", "address of a slot that is not address-taken is used by %s", ir_op_name(inst->op));
				problems++;
			}

			/* The value of every operand of an inline assembly statement is a use too. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (arg_number = 0;
				     arg_number < inst->inline_asm->operand_count;
				     arg_number++) {
					if (inst->inline_asm->operands[arg_number].value.kind != IR_OPD_VREG)
						continue;

					if (inst->inline_asm->operands[arg_number].value.u.vreg <= func->vreg_count && restricted[inst->inline_asm->operands[arg_number].value.u.vreg]) {
						report_format(diag, &inst->loc, "V16", "address of a slot that is not address-taken is used by asm");
						problems++;
					}
				}
			}

			if (inst->op != IR_CALL || inst->call == NULL)
				continue;

			/* The callee, the arguments and the result address of a call are uses too. */
			if (inst->call->callee.kind == IR_OPD_VREG && inst->call->callee.u.vreg <= func->vreg_count && restricted[inst->call->callee.u.vreg]) {
				report_format(diag, &inst->loc, "V16", "address of a slot that is not address-taken is the callee");
				problems++;
			}

			if (inst->call->ret_address.kind == IR_OPD_VREG && inst->call->ret_address.u.vreg <= func->vreg_count && restricted[inst->call->ret_address.u.vreg]) {
				report_format(diag, &inst->loc, "V16", "address of a slot that is not address-taken is the call's result address");
				problems++;
			}

			for (arg_number = 0;
			     arg_number < inst->call->arg_count;
			     arg_number++) {
				if (inst->call->args[arg_number].value.kind != IR_OPD_VREG)
					continue;

				if (inst->call->args[arg_number].value.u.vreg <= func->vreg_count && restricted[inst->call->args[arg_number].value.u.vreg]) {
					report_format(diag, &inst->loc, "V16", "address of a slot that is not address-taken is passed to a call");
					problems++;
				}
			}
		}
	}

	free(restricted);

	/* Reports how many rules the function breaks. */
	return problems;
}

/* V15: a register that is read is written somewhere in the function. */
static int
verify_defined_somewhere(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	unsigned char *defined;
	unsigned char *used;
	size_t block_number;
	uint32_t index;
	unsigned position;
	unsigned arg_number;
	ir_vreg vreg;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
	int problems;

	problems = 0;
	defined = zc_xcalloc((size_t)func->vreg_count + 1, 1);
	used = zc_xcalloc((size_t)func->vreg_count + 1, 1);

	/* Parameters arrive with their registers written. */
	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->vreg != 0 && param->vreg <= func->vreg_count)
			defined[param->vreg] = 1;
	}

	/* Collects every register written (results) and every register read (operands). */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->result != 0 && inst->result <= func->vreg_count)
				defined[inst->result] = 1;

			for (position = 0;
			     position < 3;
			     position++) {
				if (inst->a[position].kind == IR_OPD_VREG && inst->a[position].u.vreg != 0 && inst->a[position].u.vreg <= func->vreg_count)
					used[inst->a[position].u.vreg] = 1;
			}

			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (arg_number = 0;
				     arg_number < inst->inline_asm->operand_count;
				     arg_number++) {
					if (inst->inline_asm->operands[arg_number].value.kind != IR_OPD_VREG)
						continue;

					vreg = inst->inline_asm->operands[arg_number].value.u.vreg;
					if (vreg != 0 && vreg <= func->vreg_count)
						used[vreg] = 1;
				}
			}

			if (inst->op != IR_CALL || inst->call == NULL)
				continue;

			if (inst->call->callee.kind == IR_OPD_VREG && inst->call->callee.u.vreg != 0 && inst->call->callee.u.vreg <= func->vreg_count)
				used[inst->call->callee.u.vreg] = 1;

			if (inst->call->ret_address.kind == IR_OPD_VREG && inst->call->ret_address.u.vreg != 0 && inst->call->ret_address.u.vreg <= func->vreg_count)
				used[inst->call->ret_address.u.vreg] = 1;

			for (arg_number = 0;
			     arg_number < inst->call->arg_count;
			     arg_number++) {
				if (inst->call->args[arg_number].value.kind != IR_OPD_VREG)
					continue;

				vreg = inst->call->args[arg_number].value.u.vreg;
				if (vreg != 0 && vreg <= func->vreg_count)
					used[vreg] = 1;
			}
		}
	}

	/* Reports each register that is read and never written. */
	for (vreg = 1;
	     vreg <= func->vreg_count;
	     vreg++) {
		if (used[vreg] && !defined[vreg]) {
			report_format(diag, NULL, "V15", "register v%lu is used but never defined", (unsigned long)vreg);
			problems++;
		}
	}

	free(defined);
	free(used);

	/* Reports how many registers break the rule. */
	return problems;
}

/* Tells whether value is a nonzero power of two. */
static int
is_power_of_two(
	uint64_t value)
{
	/* Zero has no bit set. */
	if (value == 0)
		return 0;

	/* A power of two has exactly one bit set, so clearing the lowest bit leaves nothing. */
	if ((value & (value - 1)) != 0)
		return 0;

	/* Succeeded: one bit set. */
	return 1;
}

/* Writes one diagnostic naming the broken rule. */
static void
verify_report(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *rule,
	const char *what)
{
	/* The rule number leads the message so that a test can look for it. */
	zc_error(diag, loc, "IR verify %s: %s", rule, what);
}

/* Formats a message and writes it as a diagnostic of the rule. */
static void
report_format(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *rule,
	const char *format,
	...)
{
	char text[512];
	va_list arguments;

	/* Formats into a fixed buffer; a name too long to fit is cut short. */
	va_start(arguments, format);
	vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* Writes the formatted message. */
	verify_report(diag, loc, rule, text);
}

/* Checks a function: its parameters, slots, registers, blocks and the rules that span instructions. */
static int
verify_func_body(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	size_t index;
	const struct ir_slot *slot;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t inst_number;
	int uses_stack;
	int problems;
	int aligned;

	problems = 0;

	/* V27: no 128-bit integer is left; ir_wide_run rewrote them all, and the rules below do not know the type. */
	problems += verify_no_wide(module, func, diag);
	if (problems != 0)
		return problems;

	/* V26: the Microsoft x64 convention belongs to an x86_64 module. */
	if (func->call_conv == IR_CC_MS_X64 && module->target->arch != ZC_ARCH_X86_64) {
		report_format(diag, NULL, "V26", "%s: function of the Microsoft x64 convention in a module for another target", func_name(module, func));
		problems++;
	}

	/* V29: regparm belongs to an i386 module and to a function that is not variadic. */
	if (IR_CC_REGPARM_COUNT(func->call_conv) != 0 && module->target->arch != ZC_ARCH_I386) {
		report_format(diag, NULL, "V29", "%s: function of the regparm convention in a module for another target", func_name(module, func));
		problems++;
	}

	if (IR_CC_REGPARM_COUNT(func->call_conv) != 0 && func->variadic) {
		report_format(diag, NULL, "V29", "%s: variadic function of the regparm convention", func_name(module, func));
		problems++;
	}

	/* V6: the register table has one type per register and the placeholder. */
	if (func->vreg_types.count != (size_t)func->vreg_count + 1) {
		report_format(diag, NULL, "V6", "%s: register table holds %lu types for %lu registers", func_name(module, func), (unsigned long)func->vreg_types.count, (unsigned long)func->vreg_count);
		problems++;
	}

	/* V12: an aggregate return value has a layout. */
	if (func->ret_type == IR_BLK) {
		if (func->ret_agg == NULL) {
			report_format(diag, NULL, "V12", "%s: aggregate return without a layout", func_name(module, func));
			problems++;
		} else {
			problems += verify_agg(func, func->ret_agg, diag);
		}
	}

	/* V6 and V4: the parameters and the slots are well formed. */
	problems += verify_params(func, diag);
	for (index = 0;
	     index < func->slots.count;
	     index++) {
		slot = ir_slot_at(func, (uint32_t)index);
		aligned = is_power_of_two(slot->align);
		if (!aligned) {
			report_format(diag, NULL, "V4", "%s: slot %lu has alignment %lu", func_name(module, func), (unsigned long)index, (unsigned long)slot->align);
			problems++;
		}
	}

	/* V30: the scopes of the slots and the calls. */
	problems += verify_scopes(module, func, diag);

	/* V5: a defined function has an entry block. */
	if (func->blocks.count == 0) {
		report_format(diag, NULL, "V5", "%s: function has no blocks", func_name(module, func));
		problems++;
	}

	/* Checks each block in order; also notes whether the function moves the stack pointer. */
	uses_stack = 0;
	for (index = 0;
	     index < func->blocks.count;
	     index++) {
		block = ir_block_at(func, (uint32_t)index);
		if (block->index != (uint32_t)index) {
			report_format(diag, NULL, "V6", "%s: block %lu records number %lu", func_name(module, func), (unsigned long)index, (unsigned long)block->index);
			problems++;
		}

		problems += verify_block(module, func, block, diag);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_STACKSAVE || inst->op == IR_STACKRESTORE || inst->op == IR_ALLOCA)
				uses_stack = 1;
		}
	}

	/* V19: a function that moves the stack pointer says so, so that the back end keeps a frame pointer. */
	if (uses_stack && !func->calls_alloca) {
		report_format(diag, NULL, "V19", "%s: function allocates or saves the stack but calls_alloca is 0", func_name(module, func));
		problems++;
	}

	/* V15 and V16: the rules that look across the whole function. */
	problems += verify_defined_somewhere(func, diag);
	problems += verify_slot_uses(func, diag);

	/* O1 to O11: the OpenMP regions the function holds, if any. */
	if (func->omp_regions.count > 0)
		problems += verify_regions(func, diag);

	/* Reports how many rules the function breaks. */
	return problems;
}

/*
 * V30: the scopes form a tree whose parents come before their children, and
 * every slot and every call names one of them.
 */
static int
verify_scopes(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	const uint32_t *parents;
	const struct ir_slot *slot;
	const struct ir_block *block;
	const struct ir_inst *inst;
	size_t index;
	uint32_t inst_number;
	int problems;

	/* The root is always there and is its own parent. */
	problems = 0;
	parents = func->scopes.items;
	if (func->scopes.count == 0 || parents[0] != 0) {
		report_format(diag, NULL, "V30", "%s: the root scope is missing", func_name(module, func));
		return 1;
	}

	/* Every other parent is numbered below its child, so the tree has no cycle. */
	for (index = 1;
	     index < func->scopes.count;
	     index++) {
		if (parents[index] >= index) {
			report_format(diag, NULL, "V30", "%s: scope %lu has parent %lu", func_name(module, func), (unsigned long)index, (unsigned long)parents[index]);
			problems++;
		}
	}

	for (index = 0;
	     index < func->slots.count;
	     index++) {
		slot = ir_slot_at(func, (uint32_t)index);
		if (slot->scope >= func->scopes.count) {
			report_format(diag, NULL, "V30", "%s: slot %lu names scope %lu", func_name(module, func), (unsigned long)index, (unsigned long)slot->scope);
			problems++;
		}
	}

	for (index = 0;
	     index < func->blocks.count;
	     index++) {
		block = ir_block_at(func, (uint32_t)index);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_CALL || inst->call == NULL || inst->call->scope < func->scopes.count)
				continue;

			report_format(diag, &inst->loc, "V30", "%s: call names scope %lu", func_name(module, func), (unsigned long)inst->call->scope);
			problems++;
		}
	}

	/* Reports how many of the scope rules are broken. */
	return problems;
}

/* Checks an aggregate layout: alignment (V4) and the complex form (V24). */
static int
verify_agg(
	const struct ir_func *func,
	const struct ir_agg *agg,
	struct zc_diag *diag)
{
	int problems;
	int aligned;
	int is_float;

	ZC_UNUSED_PARAMETER(func);

	problems = 0;

	/* V4: the alignment is a power of two. */
	aligned = is_power_of_two(agg->align);
	if (!aligned) {
		report_format(diag, NULL, "V4", "aggregate of size %lu has alignment %lu", (unsigned long)agg->size, (unsigned long)agg->align);
		problems++;
	}

	/* V4: so is the alignment of the calling conventions, which is never below the object's. */
	aligned = is_power_of_two(agg->abi_align);
	if (!aligned || agg->abi_align < agg->align) {
		report_format(diag, NULL, "V4", "aggregate of size %lu has calling alignment %lu", (unsigned long)agg->size, (unsigned long)agg->abi_align);
		problems++;
	}

	/* V24: a complex aggregate is two leaves of one floating type. */
	if ((agg->flags & IR_AGG_COMPLEX) != 0) {
		if (agg->leaf_count != 2) {
			report_format(diag, NULL, "V24", "complex aggregate has %u leaves", agg->leaf_count);
			problems++;
		} else {
			is_float = ir_type_is_float(agg->leaves[0].type);
			if (agg->leaves[0].type != agg->leaves[1].type || !is_float) {
				report_format(diag, NULL, "V24", "complex aggregate leaves are not one floating type");
				problems++;
			}
		}
	}

	/* Reports how many rules the layout breaks. */
	return problems;
}

/* Checks the result register of an instruction against the type its operation gives (V7, V6). */
static int
verify_result(
	const struct ir_func *func,
	const struct ir_inst *inst,
	enum ir_type expected,
	struct zc_diag *diag)
{
	enum ir_type actual;

	/* V7: an operation without a result leaves the field 0. */
	if (expected == IR_VOID) {
		if (inst->result != 0) {
			report_format(diag, &inst->loc, "V7", "%s has a result register but gives none", ir_op_name(inst->op));
			return 1;
		}

		return 0;
	}

	/* V7: an operation with a result names a register. */
	if (inst->result == 0) {
		report_format(diag, &inst->loc, "V7", "%s has no result register", ir_op_name(inst->op));
		return 1;
	}

	/* V6: the register exists. */
	if (inst->result > func->vreg_count) {
		report_format(diag, &inst->loc, "V6", "%s result register %lu is out of range", ir_op_name(inst->op), (unsigned long)inst->result);
		return 1;
	}

	/* V7: the register has the type the operation produces. */
	actual = vreg_type_of(func, inst->result);
	if (actual != expected) {
		report_format(diag, &inst->loc, "V7", "%s result v%lu has type %s, expected %s", ir_op_name(inst->op), (unsigned long)inst->result, ir_type_name(actual), ir_type_name(expected));
		return 1;
	}

	/* Succeeded: the result register has the right type. */
	return 0;
}

/* Checks that an instruction's type is an integer (or a float) type as its operation needs (V8, V20). */
static int
verify_type_class(
	const struct ir_inst *inst,
	enum ir_type type,
	int want_float,
	struct zc_diag *diag)
{
	int fits;
	const char *rule;

	/* Atomic operations report as V20, the others as V8. */
	rule = "V8";
	if (inst->op >= IR_ATOMIC_LOAD && inst->op <= IR_CMPXCHG)
		rule = "V20";

	/* Integer operations need I8 to I64; floating ones need F32 to F128. */
	if (want_float)
		fits = ir_type_is_float(type);
	else
		fits = ir_type_is_int(type);
	if (!fits) {
		report_format(diag, &inst->loc, rule, "%s of type %s", ir_op_name(inst->op), ir_type_name(type));
		return 1;
	}

	/* Succeeded: the type is of the class the operation needs. */
	return 0;
}

/* Checks that a floating type is the target's long double format when it is F80 or F128 (V10). */
static int
verify_float_format(
	const struct ir_module *module,
	const struct ir_inst *inst,
	enum ir_type type,
	struct zc_diag *diag)
{
	/* Only F80 and F128 depend on the target; the other types are everywhere the same. */
	if (type == IR_F80 && module->target->long_double_format != ZC_FP_X87_80) {
		report_format(diag, &inst->loc, "V10", "f80 value on a target whose long double is not x87");
		return 1;
	}

	if (type == IR_F128 && module->target->long_double_format != ZC_FP_BINARY128) {
		report_format(diag, &inst->loc, "V10", "f128 value on a target whose long double is not binary128");
		return 1;
	}

	/* Succeeded: the format suits the target. */
	return 0;
}

/* Checks the types and the widths of a conversion (V10). */
static int
verify_conversion(
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	enum ir_type to;
	enum ir_type from;
	int fits;
	int to_int;
	int from_int;
	int to_float;
	int from_float;
	unsigned to_size;
	unsigned from_size;

	to = inst->type;
	from = inst->from_type;
	fits = 1;

	/* The classes and sizes the rules below compare. */
	to_int = ir_type_is_int(to);
	from_int = ir_type_is_int(from);
	to_float = ir_type_is_float(to);
	from_float = ir_type_is_float(from);
	to_size = ir_type_size(to);
	from_size = ir_type_size(from);

	/* Each conversion needs types of certain classes and a direction of change. */
	switch (inst->op) {
	case IR_SEXT:
	case IR_ZEXT:
		if (!to_int || !from_int || from_size >= to_size)
			fits = 0;

		break;
	case IR_TRUNC:
		if (!to_int || !from_int || from_size <= to_size)
			fits = 0;

		break;
	case IR_SITOFP:
	case IR_UITOFP:
		if (!to_float || !from_int)
			fits = 0;

		break;
	case IR_FPTOSI:
	case IR_FPTOUI:
		if (!to_int || !from_float)
			fits = 0;

		break;
	case IR_FPEXT:
		if (!to_float || !from_float || (int)from >= (int)to)
			fits = 0;

		break;
	case IR_FPTRUNC:
		if (!to_float || !from_float || (int)from <= (int)to)
			fits = 0;

		break;
	default:
		break;
	}

	/* Reports a conversion whose types or widths do not fit its operation. */
	if (!fits) {
		report_format(diag, &inst->loc, "V10", "%s from %s to %s", ir_op_name(inst->op), ir_type_name(from), ir_type_name(to));
		return 1;
	}

	/* Succeeded: the conversion is well formed. */
	return 0;
}

/* Checks a switch: value type, case values and case blocks (V14). */
static int
verify_switch(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	const struct ir_switch *table;
	unsigned index;
	unsigned width;
	uint32_t blocks;
	int problems;
	int is_integer;

	problems = 0;
	table = inst->switch_table;

	/* V14: the switched value is an integer of the instruction's type. */
	is_integer = ir_type_is_int(inst->type);
	if (!is_integer) {
		report_format(diag, &inst->loc, "V14", "switch on type %s", ir_type_name(inst->type));
		return 1;
	}

	problems += verify_operand_type(module, func, inst, 0, inst->type, diag);

	/* V14: a switch has a table. */
	if (table == NULL) {
		report_format(diag, &inst->loc, "V14", "switch without a table");
		return problems + 1;
	}

	/* V14: the default and each case target a block of the function. */
	width = ir_type_size(inst->type) * 8;
	blocks = (uint32_t)func->blocks.count;
	if (table->default_block >= blocks) {
		report_format(diag, &inst->loc, "V14", "switch default block %lu is out of range", (unsigned long)table->default_block);
		problems++;
	}

	for (index = 0;
	     index < table->case_count;
	     index++) {
		if (table->cases[index].block >= blocks) {
			report_format(diag, &inst->loc, "V14", "switch case block %lu is out of range", (unsigned long)table->cases[index].block);
			problems++;
		}

		/* The case value fits the width of the switched type (upper bits are zero). */
		if (width < 64 && (table->cases[index].value >> width) != 0) {
			report_format(diag, &inst->loc, "V14", "switch case value does not fit %u bits", width);
			problems++;
		}

		/* The values rise strictly as unsigned numbers: sorted and without a duplicate. */
		if (index > 0 && table->cases[index].value <= table->cases[index - 1].value) {
			report_format(diag, &inst->loc, "V14", "switch case values are not strictly ascending");
			problems++;
		}
	}

	/* Reports how many rules the switch breaks. */
	return problems;
}

/* Rank of a memory order for the comparison of the two orders of a compare-exchange. */
static unsigned
order_rank(
	enum ir_memory_order order)
{
	/* Release counts like acquire, acquire-release above them, sequentially consistent above all. */
	switch (order) {
	case IR_ORDER_RELAXED:
		return 0;
	case IR_ORDER_CONSUME:
		return 1;
	case IR_ORDER_ACQUIRE:
		return 2;
	case IR_ORDER_RELEASE:
		return 2;
	case IR_ORDER_ACQ_REL:
		return 3;
	case IR_ORDER_SEQ_CST:
		return 4;
	}

	/* An order outside the enumeration ranks above everything and is reported by the caller. */
	return 5;
}

/* Checks the memory orders of an atomic instruction (V21). */
static int
verify_orders(
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	int problems;
	unsigned failure_rank;
	unsigned success_rank;

	problems = 0;

	/* An order outside the enumeration is never valid. */
	if ((unsigned)inst->order > (unsigned)IR_ORDER_SEQ_CST) {
		report_format(diag, &inst->loc, "V21", "%s has an unknown memory order", ir_op_name(inst->op));
		return 1;
	}

	/* A load does not release; a store does not acquire or consume. */
	if (inst->op == IR_ATOMIC_LOAD && (inst->order == IR_ORDER_RELEASE || inst->order == IR_ORDER_ACQ_REL)) {
		report_format(diag, &inst->loc, "V21", "atomic load with the order %s", ir_order_name(inst->order));
		problems++;
	}

	if (inst->op == IR_ATOMIC_STORE &&
	    (inst->order == IR_ORDER_CONSUME ||
	     inst->order == IR_ORDER_ACQUIRE ||
	     inst->order == IR_ORDER_ACQ_REL)) {
		report_format(diag, &inst->loc, "V21", "atomic store with the order %s", ir_order_name(inst->order));
		problems++;
	}

	/* The failure order of a compare-exchange does not release and is no stronger than the success order. */
	if (inst->op == IR_CMPXCHG) {
		failure_rank = order_rank(inst->failure_order);
		success_rank = order_rank(inst->order);
		if ((unsigned)inst->failure_order > (unsigned)IR_ORDER_SEQ_CST) {
			report_format(diag, &inst->loc, "V21", "cmpxchg has an unknown failure order");
			problems++;
		} else if (inst->failure_order == IR_ORDER_RELEASE || inst->failure_order == IR_ORDER_ACQ_REL) {
			report_format(diag, &inst->loc, "V21", "cmpxchg failure order %s", ir_order_name(inst->failure_order));
			problems++;
		} else if (failure_rank > success_rank) {
			report_format(diag, &inst->loc, "V21", "cmpxchg failure order %s is stronger than %s", ir_order_name(inst->failure_order), ir_order_name(inst->order));
			problems++;
		}
	}

	/* Reports how many rules the orders break. */
	return problems;
}

/* Checks that the symbol, block and slot numbers an instruction names exist (V6, V23). */
static int
verify_references(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	unsigned position;
	int problems;
	uint32_t blocks;
	uint32_t symbols;

	problems = 0;
	blocks = (uint32_t)func->blocks.count;
	symbols = ir_symbol_count(module);

	/* Checks each of the three operand places by its kind. */
	for (position = 0;
	     position < 3;
	     position++) {
		if (inst->a[position].kind == IR_OPD_GLOBAL && inst->a[position].u.global.symbol >= symbols) {
			report_format(diag, &inst->loc, "V6", "%s: operand %u names a missing symbol", ir_op_name(inst->op), position);
			problems++;
		}

		if (inst->a[position].kind == IR_OPD_BLOCK && inst->a[position].u.block >= blocks) {
			report_format(diag, &inst->loc, "V6", "%s: operand %u names block %lu out of range", ir_op_name(inst->op), position, (unsigned long)inst->a[position].u.block);
			problems++;
		}
	}

	/* A slot address names a slot of the function. */
	if (inst->op == IR_SLOTADDR && inst->slot >= func->slots.count) {
		report_format(diag, &inst->loc, "V6", "slotaddr of slot %lu out of range", (unsigned long)inst->slot);
		problems++;
	}

	/* Reports how many numbers are out of range. */
	return problems;
}

/* Checks the alignment field of an instruction (V4); zero means the natural alignment where allowed. */
static int
verify_alignment(
	const struct ir_inst *inst,
	int zero_allowed,
	struct zc_diag *diag)
{
	int aligned;

	/* A zero alignment on a load or store stands for the type's natural alignment. */
	if (inst->align == 0 && zero_allowed)
		return 0;

	/* Any other alignment is a power of two. */
	aligned = is_power_of_two(inst->align);
	if (!aligned) {
		report_format(diag, &inst->loc, "V4", "%s with alignment %u", ir_op_name(inst->op), inst->align);
		return 1;
	}

	/* Succeeded: the alignment is valid. */
	return 0;
}

/* Checks the value a return gives against the function's return type (V12). */
static int
verify_return(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	enum ir_type expected;
	enum ir_type actual;
	const struct ir_operand *operand;
	int integer_expected;
	enum ir_type pointer;

	pointer = ir_pointer_type(module);
	operand = &inst->a[0];

	/* A void function returns no value. */
	if (func->ret_type == IR_VOID) {
		if (operand->kind != IR_OPD_NONE) {
			report_format(diag, &inst->loc, "V12", "return of a value from a void function");
			return 1;
		}

		return 0;
	}

	/* An aggregate is returned by the address of the aggregate; a scalar by a value of its type. */
	expected = func->ret_type;
	if (func->ret_type == IR_BLK)
		expected = pointer;

	integer_expected = ir_type_is_int(expected);

	/* Checks the operand's kind and type against what the function returns. */
	switch (operand->kind) {
	case IR_OPD_NONE:
	case IR_OPD_BLOCK:
		report_format(diag, &inst->loc, "V12", "return without a value from a function that returns %s", ir_type_name(func->ret_type));
		return 1;

	case IR_OPD_IMM:
		if (!integer_expected) {
			report_format(diag, &inst->loc, "V12", "return of an immediate from a function that returns %s", ir_type_name(func->ret_type));
			return 1;
		}

		return 0;

	case IR_OPD_GLOBAL:
		if (expected != pointer) {
			report_format(diag, &inst->loc, "V12", "return of an address from a function that returns %s", ir_type_name(func->ret_type));
			return 1;
		}

		return 0;

	case IR_OPD_VREG:
		/* A register in range must have the type; one out of range is reported as a range error. */
		if (operand->u.vreg != 0 && operand->u.vreg <= func->vreg_count) {
			actual = vreg_type_of(func, operand->u.vreg);
			if (actual != expected) {
				report_format(diag, &inst->loc, "V12", "return of %s from a function that returns %s", ir_type_name(actual), ir_type_name(func->ret_type));
				return 1;
			}
		}

		break;
	}

	/* Succeeded unless the register is out of range, which the operand check reports. */
	return verify_operand_type(module, func, inst, 0, expected, diag);
}

/* Checks the parameters of a function: their registers and slots exist and agree (V6). */
static int
verify_params(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	size_t index;
	const struct ir_param *param;
	const struct ir_slot *slot;
	enum ir_type register_type;
	unsigned layout_align;
	int problems;

	problems = 0;

	/* Each parameter is a scalar with a register or an aggregate with a layout and a slot of its size and at least its alignment, or 16 when the layout asks for more. */
	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type == IR_BLK) {
			if (param->agg == NULL || param->slot >= func->slots.count) {
				report_format(diag, NULL, "V6", "aggregate parameter %lu has no layout or slot", (unsigned long)index);
				problems++;
			} else {
				problems += verify_agg(func, param->agg, diag);
				slot = ir_slot_at(func, param->slot);
				layout_align = param->agg->align;
				if (layout_align > 16)
					layout_align = 16;

				if (slot->size != param->agg->size || slot->align < layout_align) {
					report_format(diag, NULL, "V6", "aggregate parameter %lu has a slot of another size or of a lower alignment than its layout", (unsigned long)index);
					problems++;
				}
			}
		} else if (param->type == IR_VOID || param->vreg == 0 || param->vreg > func->vreg_count) {
			report_format(diag, NULL, "V6", "parameter %lu has no valid register", (unsigned long)index);
			problems++;
		} else {
			register_type = vreg_type_of(func, param->vreg);
			if (register_type != param->type) {
				report_format(diag, NULL, "V7", "parameter %lu register has a type other than the parameter's", (unsigned long)index);
				problems++;
			}
		}
	}

	/* Reports how many rules the parameters break. */
	return problems;
}

/* Checks that no register, instruction, parameter, result or call argument still has the 128-bit type (V27). */
static int
verify_no_wide(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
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
	int problems;

	problems = 0;

	/* The registers' types. */
	for (index = 1;
	     index < func->vreg_types.count;
	     index++) {
		stored = zc_vec_at(&func->vreg_types, index);
		if (*stored == IR_I128) {
			report_format(diag, NULL, "V27", "%s: register %lu has the 128-bit type", func_name(module, func), (unsigned long)index);
			problems++;
		}
	}

	/* The result and the parameters. */
	if (func->ret_type == IR_I128) {
		report_format(diag, NULL, "V27", "%s: result has the 128-bit type", func_name(module, func));
		problems++;
	}

	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type == IR_I128) {
			report_format(diag, NULL, "V27", "%s: parameter %lu has the 128-bit type", func_name(module, func), (unsigned long)index);
			problems++;
		}
	}

	/* Every instruction's types and every call's arguments and result. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->type == IR_I128 || inst->from_type == IR_I128) {
				report_format(diag, &inst->loc, "V27", "%s: %s has the 128-bit type", func_name(module, func), ir_op_name(inst->op));
				problems++;
			}

			call = inst->call;
			if (inst->op != IR_CALL || call == NULL)
				continue;

			if (call->ret_type == IR_I128) {
				report_format(diag, &inst->loc, "V27", "%s: call result has the 128-bit type", func_name(module, func));
				problems++;
			}

			for (arg_number = 0;
			     arg_number < call->arg_count;
			     arg_number++) {
				if (call->args[arg_number].type == IR_I128) {
					report_format(diag, &inst->loc, "V27", "%s: call argument %u has the 128-bit type", func_name(module, func), arg_number);
					problems++;
				}
			}
		}
	}

	/* Reports how many 128-bit types are left. */
	return problems;
}

/* Returns the type of a register, or VOID when the number is outside the register table. */
static enum ir_type
vreg_type_of(
	const struct ir_func *func,
	ir_vreg vreg)
{
	const enum ir_type *stored;

	/* A register outside the table has no type; the caller reports the range error. */
	if (vreg >= func->vreg_types.count)
		return IR_VOID;

	/* Succeeded: the recorded type. */
	stored = zc_vec_at(&func->vreg_types, vreg);
	return *stored;
}

/* Returns the name of the symbol a function defines, for messages. */
static const char *
func_name(
	const struct ir_module *module,
	const struct ir_func *func)
{
	uint32_t symbol_count;

	/* A body that names a missing symbol still gets a printable name. */
	symbol_count = ir_symbol_count(module);
	if (func->symbol >= symbol_count)
		return "?";

	/* Succeeded: the symbol's name. */
	return ir_symbol_at(module, func->symbol)->name;
}

/* Checks the OpenMP regions of a function (O1 to O7 and O9 to O11), in the order they were made. */
static int
verify_regions(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	const struct ir_omp_region *region;
	unsigned char *sound;
	size_t count;
	size_t index;
	int problems;

	problems = 0;
	count = func->omp_regions.count;
	sound = zc_xcalloc(count, 1);

	/* O10 and O11 first: a region that is not closed or not sound is left out of every other check. */
	for (index = 0;
	     index < count;
	     index++) {
		region = zc_vec_at(&func->omp_regions, index);
		problems += verify_region_sound(func, region, (uint32_t)index, diag, &sound[index]);
	}

	/* The other rules, of each region that is sound. */
	for (index = 0;
	     index < count;
	     index++) {
		if (!sound[index])
			continue;

		region = zc_vec_at(&func->omp_regions, index);
		problems += verify_region_flow(func, region, (uint32_t)index, diag);
		problems += verify_region_uses(func, region, (uint32_t)index, diag);
		problems += verify_region_values(func, region, (uint32_t)index, diag);
		problems += verify_region_nesting(func, sound, (uint32_t)index, diag);
	}

	free(sound);

	/* Reports how many rules the regions break. */
	return problems;
}

/* O10 and O11: the region is closed and its kind, flags and ranges are sound; sets *sound to 1 when nothing is wrong. */
static int
verify_region_sound(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	uint32_t number,
	struct zc_diag *diag,
	unsigned char *sound)
{
	int problems;

	problems = 0;

	/* O10: a region that om_region_end did not reach still has IR_NONE in an end. */
	if (region->block_end == IR_NONE || region->slot_end == IR_NONE || region->vreg_end == IR_NONE) {
		report_format(diag, NULL, "O10", "region r%lu is not closed", (unsigned long)number);
		problems++;
	}

	/* O11: the block range, with the exit block (block_end) existing. */
	if (region->block_end != IR_NONE && !(region->block_begin < region->block_end && (size_t)region->block_end < func->blocks.count)) {
		report_format(diag, NULL, "O11", "region r%lu: the block range is not sound", (unsigned long)number);
		problems++;
	}

	/* O11: the slot range. */
	if (region->slot_end != IR_NONE && !(region->slot_begin <= region->slot_end && (size_t)region->slot_end <= func->slots.count)) {
		report_format(diag, NULL, "O11", "region r%lu: the slot range is not sound", (unsigned long)number);
		problems++;
	}

	/* O11: the register range; registers are 1 to vreg_count and the end is the number the next register gets. */
	if (region->vreg_end != IR_NONE && !(region->vreg_begin >= 1 && region->vreg_begin <= region->vreg_end && (uint64_t)region->vreg_end <= (uint64_t)func->vreg_count + 1)) {
		report_format(diag, NULL, "O11", "region r%lu: the register range is not sound", (unsigned long)number);
		problems++;
	}

	/* O11: a kind the IR knows. */
	if (region->kind != IR_OMP_PARALLEL && region->kind != IR_OMP_TASK) {
		report_format(diag, NULL, "O11", "region r%lu: unknown kind %lu", (unsigned long)number, (unsigned long)region->kind);
		problems++;
	}

	/* O11: the low byte of the flags belongs to the runtime's fork flags. */
	if ((region->flags & 0xffU) != 0) {
		report_format(diag, NULL, "O11", "region r%lu: flags 0x%lx use the low byte", (unsigned long)number, (unsigned long)region->flags);
		problems++;
	}

	/* O11: only a task copies values into a context. */
	if (region->kind == IR_OMP_PARALLEL && region->copies.count != 0) {
		report_format(diag, NULL, "O11", "region r%lu: a parallel region has copies", (unsigned long)number);
		problems++;
	}

	/* A region with any problem here is left out of the other checks. */
	*sound = (unsigned char)(problems == 0);

	/* Reports how many rules the region breaks. */
	return problems;
}

/* O1 and O2: where the terminators of the blocks inside and outside the range jump. */
static int
verify_region_flow(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	uint32_t number,
	struct zc_diag *diag)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t target;
	unsigned index;
	size_t block_number;
	uint32_t count;
	int inside;
	int out_reported;
	int in_reported;
	int problems;

	problems = 0;
	out_reported = 0;
	in_reported = 0;

	/* Looks at the terminator of every block of the function. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		count = ir_inst_count(block);
		if (count == 0)
			continue;

		inst = ir_inst_at(block, count - 1);
		if (!ir_op_is_terminator(inst->op))
			continue;

		inside = in_range((uint32_t)block_number, region->block_begin, region->block_end);
		for (index = 0;
		     terminator_target(inst, index, &target);
		     index++) {
			/* O1: a jump from inside goes inside or to the exit block, only compared by number. */
			if (inside && !out_reported && !in_range(target, region->block_begin, region->block_end) && target != region->block_end) {
				report_format(diag, &inst->loc, "O1", "region r%lu: block b%lu jumps out of the region to b%lu", (unsigned long)number, (unsigned long)block_number, (unsigned long)target);
				out_reported = 1;
				problems++;
			}

			/* O2: a jump from outside enters only at the first block. */
			if (!inside && !in_reported && in_range(target, region->block_begin, region->block_end) && target != region->block_begin) {
				report_format(diag, &inst->loc, "O2", "region r%lu: block b%lu jumps into the middle of the region at b%lu", (unsigned long)number, (unsigned long)block_number, (unsigned long)target);
				in_reported = 1;
				problems++;
			}
		}
	}

	/* Reports how many rules the jumps break. */
	return problems;
}

/* O3, O4, O5 and O9: the slots, registers and instructions of the blocks inside and outside the range. */
static int
verify_region_uses(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	uint32_t number,
	struct zc_diag *diag)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_operand *operand;
	const struct ir_param *param;
	size_t block_number;
	size_t param_number;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned operand_number;
	ir_vreg found;
	int inside;
	int slot_reported;
	int vreg_reported;
	int assigned_reported;
	int vastart_reported;
	int return_reported;
	int problems;

	problems = 0;
	slot_reported = 0;
	vreg_reported = 0;
	assigned_reported = 0;
	vastart_reported = 0;
	return_reported = 0;

	/* Looks at every instruction of every block. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		inside = in_range((uint32_t)block_number, region->block_begin, region->block_end);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);

			/* Inside: the registers made there, no va_start, no return. */
			if (inside) {
				if (inst->result != 0 && !in_range(inst->result, region->vreg_begin, region->vreg_end) && !assigned_reported) {
					report_format(diag, &inst->loc, "O4", "region r%lu: register v%lu made outside the region is assigned inside it", (unsigned long)number, (unsigned long)inst->result);
					assigned_reported = 1;
					problems++;
				}

				if (inst->op == IR_VASTART && !vastart_reported) {
					report_format(diag, &inst->loc, "O5", "region r%lu: va_start inside the region", (unsigned long)number);
					vastart_reported = 1;
					problems++;
				}

				if (inst->op == IR_RET && !return_reported) {
					report_format(diag, &inst->loc, "O9", "region r%lu: return inside the region", (unsigned long)number);
					return_reported = 1;
					problems++;
				}

				continue;
			}

			/* Outside (the exit block included): neither the region's slots nor its registers. */
			if (inst->op == IR_SLOTADDR && in_range(inst->slot, region->slot_begin, region->slot_end) && !slot_reported) {
				report_format(diag, &inst->loc, "O3", "region r%lu: slot s%lu is used outside the region", (unsigned long)number, (unsigned long)inst->slot);
				slot_reported = 1;
				problems++;
			}

			/* The result and every operand position that holds a register. */
			found = 0;
			if (in_range(inst->result, region->vreg_begin, region->vreg_end))
				found = inst->result;

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count && found == 0;
			     operand_number++) {
				/* Reads the operand only; it is not changed. */
				operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
				if (operand->kind == IR_OPD_VREG && in_range(operand->u.vreg, region->vreg_begin, region->vreg_end))
					found = operand->u.vreg;
			}

			if (found != 0 && !vreg_reported) {
				report_format(diag, &inst->loc, "O3", "region r%lu: register v%lu is used outside the region", (unsigned long)number, (unsigned long)found);
				vreg_reported = 1;
				problems++;
			}
		}
	}

	/* The parameters are made at the function's entry, so one inside the range is always wrong. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = zc_vec_at(&func->params, param_number);
		if (param->type == IR_BLK) {
			if (in_range(param->slot, region->slot_begin, region->slot_end) && !slot_reported) {
				report_format(diag, NULL, "O3", "region r%lu: slot s%lu is used outside the region", (unsigned long)number, (unsigned long)param->slot);
				slot_reported = 1;
				problems++;
			}
		} else if (in_range(param->vreg, region->vreg_begin, region->vreg_end) && !vreg_reported) {
			report_format(diag, NULL, "O3", "region r%lu: register v%lu is used outside the region", (unsigned long)number, (unsigned long)param->vreg);
			vreg_reported = 1;
			problems++;
		}
	}

	/* Reports how many rules the uses break. */
	return problems;
}

/* O7: the clause operands of the region are values made outside it. */
static int
verify_region_values(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	uint32_t number,
	struct zc_diag *diag)
{
	int problems;

	/* The thread count and the condition of every region. */
	problems = 0;
	problems += verify_region_value(func, region, number, "num_threads", &region->num_threads, 0, diag);
	problems += verify_region_value(func, region, number, "if_value", &region->if_value, 1, diag);

	/* A task also has a priority and a final condition. */
	if (region->kind == IR_OMP_TASK) {
		problems += verify_region_value(func, region, number, "priority", &region->priority, 0, diag);
		problems += verify_region_value(func, region, number, "final_value", &region->final_value, 0, diag);
	}

	/* Reports how many operands are wrong. */
	return problems;
}

/* O7 for one operand: none, an immediate (0 or 1 for a condition) or an i32 register made outside; reports at most one problem. */
static int
verify_region_value(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	uint32_t number,
	const char *name,
	const struct ir_operand *operand,
	int is_condition,
	struct zc_diag *diag)
{
	/* No clause is fine. */
	if (operand->kind == IR_OPD_NONE)
		return 0;

	/* An immediate; a condition is 0 or 1. */
	if (operand->kind == IR_OPD_IMM) {
		if (is_condition && operand->u.imm > 1) {
			report_format(diag, NULL, "O7", "region r%lu: %s is not 0 or 1", (unsigned long)number, name);
			return 1;
		}

		return 0;
	}

	/* A register: i32, and made outside the range. */
	if (operand->kind == IR_OPD_VREG) {
		if (vreg_type_of(func, operand->u.vreg) != IR_I32) {
			report_format(diag, NULL, "O7", "region r%lu: %s is not an i32 register", (unsigned long)number, name);
			return 1;
		}

		if (in_range(operand->u.vreg, region->vreg_begin, region->vreg_end)) {
			report_format(diag, NULL, "O7", "region r%lu: %s is made inside the region", (unsigned long)number, name);
			return 1;
		}

		return 0;
	}

	/* Any other kind of operand has no meaning here. */
	report_format(diag, NULL, "O7", "region r%lu: %s is not a register, an immediate or none", (unsigned long)number, name);
	return 1;
}

/* O6: the region against the sound regions made before it, and its parent against the nesting. */
static int
verify_region_nesting(
	const struct ir_func *func,
	const unsigned char *sound,
	uint32_t number,
	struct zc_diag *diag)
{
	const struct ir_omp_region *region;
	const struct ir_omp_region *other;
	size_t count;
	size_t index;
	uint32_t best;
	uint32_t best_width;
	uint32_t width;
	char parent_name[16];
	char best_name[16];
	int problems;

	problems = 0;
	count = func->omp_regions.count;
	region = zc_vec_at(&func->omp_regions, number);

	/* Siblings do not overlap and nested regions lie inside their parent: each pair once, at the later region. */
	for (index = 0;
	     index < number;
	     index++) {
		if (!sound[index])
			continue;

		other = zc_vec_at(&func->omp_regions, index);
		if (!regions_fit(other, region)) {
			report_format(diag, NULL, "O6", "region r%lu overlaps region r%lu", (unsigned long)number, (unsigned long)index);
			problems++;
		}
	}

	/* A parent that is no region of the function is reported and not compared. */
	if (region->parent != IR_NONE && (region->parent >= count || region->parent == number)) {
		report_format(diag, NULL, "O6", "region r%lu: parent r%lu is not a region of the function", (unsigned long)number, (unsigned long)region->parent);
		return problems + 1;
	}

	/* A parent that is not sound was reported on its own. */
	if (region->parent != IR_NONE && !sound[region->parent])
		return problems;

	/* The innermost sound region whose extent (exit block included) holds this one's. */
	best = IR_NONE;
	best_width = 0;
	for (index = 0;
	     index < count;
	     index++) {
		if (index == number || !sound[index])
			continue;

		other = zc_vec_at(&func->omp_regions, index);
		if (!(other->block_begin < region->block_begin && region->block_end < other->block_end))
			continue;

		width = other->block_end - other->block_begin;
		if (best == IR_NONE || width < best_width) {
			best = (uint32_t)index;
			best_width = width;
		}
	}

	/* The recorded parent must be that region, or none when there is none. */
	if (region->parent != best) {
		if (region->parent == IR_NONE)
			snprintf(parent_name, sizeof(parent_name), "none");
		else
			snprintf(parent_name, sizeof(parent_name), "r%lu", (unsigned long)region->parent);

		if (best == IR_NONE)
			snprintf(best_name, sizeof(best_name), "none");
		else
			snprintf(best_name, sizeof(best_name), "r%lu", (unsigned long)best);

		report_format(diag, NULL, "O6", "region r%lu: parent is %s but the innermost enclosing region is %s", (unsigned long)number, parent_name, best_name);
		problems++;
	}

	/* Reports how many rules the nesting breaks. */
	return problems;
}

/* Tells whether two regions are apart or nested: extents with the exit block, and the slots and registers follow the same shape. */
static int
regions_fit(
	const struct ir_omp_region *first,
	const struct ir_omp_region *second)
{
	/* Apart: no block in common, so no slot or register in common either. */
	if (first->block_end < second->block_begin || second->block_end < first->block_begin) {
		if (ranges_meet(first->slot_begin, first->slot_end, second->slot_begin, second->slot_end))
			return 0;

		if (ranges_meet(first->vreg_begin, first->vreg_end, second->vreg_begin, second->vreg_end))
			return 0;

		return 1;
	}

	/* The second inside the first: its slots and registers are the first's too. */
	if (first->block_begin < second->block_begin && second->block_end < first->block_end) {
		if (first->slot_begin <= second->slot_begin && second->slot_end <= first->slot_end && first->vreg_begin <= second->vreg_begin && second->vreg_end <= first->vreg_end)
			return 1;

		return 0;
	}

	/* The first inside the second. */
	if (second->block_begin < first->block_begin && first->block_end < second->block_end) {
		if (second->slot_begin <= first->slot_begin && first->slot_end <= second->slot_end && second->vreg_begin <= first->vreg_begin && first->vreg_end <= second->vreg_end)
			return 1;

		return 0;
	}

	/* Anything else overlaps. */
	return 0;
}

/* Tells whether two half-open ranges have a number in common. */
static int
ranges_meet(
	uint32_t first_begin,
	uint32_t first_end,
	uint32_t second_begin,
	uint32_t second_end)
{
	/* An empty range holds nothing. */
	if (first_begin >= first_end || second_begin >= second_end)
		return 0;

	/* Each begins before the other ends. */
	if (first_begin < second_end && second_begin < first_end)
		return 1;

	return 0;
}

/*
 * Finds the index'th block a terminator jumps to: the block operands in
 * order, or for a switch the cases and then the default.  Returns 0 when
 * there is none.
 *
 * A switch without a table (reported by V14) jumps nowhere here; the numbers
 * are not checked against the function's blocks.
 */
static int
terminator_target(
	const struct ir_inst *inst,
	unsigned index,
	uint32_t *target)
{
	const struct ir_operand *operand;
	unsigned operand_count;
	unsigned operand_number;
	unsigned seen;

	/* An instruction that is not a terminator jumps nowhere. */
	if (!ir_op_is_terminator(inst->op))
		return 0;

	/* A switch: the table's cases in order, then the default. */
	if (inst->op == IR_SWITCH) {
		if (inst->switch_table == NULL)
			return 0;

		if (index < inst->switch_table->case_count) {
			*target = inst->switch_table->cases[index].block;
			return 1;
		}

		if (index == inst->switch_table->case_count) {
			*target = inst->switch_table->default_block;
			return 1;
		}

		return 0;
	}

	/* Any other terminator: the operands that name a block. */
	seen = 0;
	operand_count = ir_inst_operand_count(inst);
	for (operand_number = 0;
	     operand_number < operand_count;
	     operand_number++) {
		/* Reads the operand only; it is not changed. */
		operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
		if (operand->kind != IR_OPD_BLOCK)
			continue;

		if (seen == index) {
			*target = operand->u.block;
			return 1;
		}

		seen++;
	}

	return 0;
}

/* Tells whether value is in [begin, end). */
static int
in_range(
	uint32_t value,
	uint32_t begin,
	uint32_t end)
{
	/* A half-open range. */
	if (value >= begin && value < end)
		return 1;

	return 0;
}
