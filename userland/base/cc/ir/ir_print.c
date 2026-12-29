/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text form of IR: printing.
 *
 * The form is the tools' own (registers v1, blocks b2:, globals $name,
 * opcodes with their types as add.i32).  Aggregate layouts are printed as
 * numbered definitions in first-use order, so the output depends only on
 * the module.
 *
 * Every file-scope asm text follows the symbols, one line each, as
 * asm "text" with the escapes of the other strings.
 *
 * Undefined runtime functions (the ones every module of a target starts
 * with) are left out: the reader of the text puts them in again when it
 * initializes its module for the same target.  Numbers are written without
 * the C library's formatting so that the output does not depend on the
 * host's integer widths.
 *
 * Design idea from: the one-instruction-per-line listing of [LLVMLR]
 * "Instruction Reference"; the spelling is the tools' own.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"

/*
 * The digits of hexadecimal numbers, lower case, used for numbers and for
 * the escapes inside strings.
 */
static const char hex_digits[] = "0123456789abcdef";

static void print_agg_defs(const struct ir_module *module, struct zc_buf *out, struct zc_vec *aggs);
static unsigned agg_number(struct zc_vec *aggs, const struct ir_agg *agg);
static void print_symbol(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_vec *aggs, struct zc_buf *out);
static void print_object(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_buf *out);
static void print_attrs(const struct ir_symbol *symbol, struct zc_buf *out);
static void print_inst(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_vec *aggs, struct zc_buf *out);
static void print_operand(const struct ir_module *module, const struct ir_operand *operand, enum ir_type type, struct zc_buf *out);
static void print_address(const struct ir_module *module, const struct ir_operand *base, int64_t offset, struct zc_buf *out);
static void print_const(const struct ir_inst *inst, struct zc_buf *out);
static void print_call(const struct ir_module *module, const struct ir_inst *inst, struct zc_vec *aggs, struct zc_buf *out);
static void print_string(const char *text, struct zc_buf *out);
static void print_asm(const struct ir_module *module, const struct ir_inst *inst, struct zc_buf *out);
static void print_atomic(const struct ir_module *module, const struct ir_inst *inst, struct zc_buf *out);
static void print_function(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_vec *aggs, struct zc_buf *out);
static void print_agg_line(const struct ir_agg *agg, unsigned number, struct zc_buf *out);
static void print_omp_region(const struct ir_module *module, const struct ir_omp_region *region, unsigned number, struct zc_buf *out);
static void print_omp_range(struct zc_buf *out, const char *word, char letter, uint32_t begin, uint32_t end);
static void print_omp_operand(const struct ir_module *module, const struct ir_operand *operand, struct zc_buf *out);
static void print_bracketed(const struct ir_module *module, const struct ir_operand *operand, struct zc_buf *out);
static void print_switch(const struct ir_module *module, const struct ir_inst *inst, struct zc_buf *out);
static void collect_func_aggs(const struct ir_func *func, struct zc_vec *aggs);
static int is_runtime_declaration(const struct ir_module *module, const struct ir_symbol *symbol);
static void put_decimal(struct zc_buf *out, uint64_t value);
static void put_hex(struct zc_buf *out, uint64_t value, unsigned digits);
static void put_signed(struct zc_buf *out, int64_t value);
static void put_signed_term(struct zc_buf *out, int64_t value);
static void put_literal(struct zc_buf *out, uint64_t value);
static void put_imm(struct zc_buf *out, enum ir_type type, uint64_t imm);
static void put_register(struct zc_buf *out, ir_vreg vreg);
static void put_block_name(struct zc_buf *out, uint32_t block);
static void put_type_suffix(struct zc_buf *out, enum ir_type type);

/*
 * Appends the text form of the module to out (deterministic).
 *
 * The aggregate layouts come first in the order functions first use them,
 * then every symbol in number order.
 */
void
ir_print(
	const struct ir_module *module,
	struct zc_buf *out)
{
	struct zc_vec aggs;
	uint32_t index;
	uint32_t count;

	/* Numbers the layouts first, because the instructions that use them are printed after. */
	zc_vec_init(&aggs, sizeof(const struct ir_agg *));
	print_agg_defs(module, out, &aggs);

	/* Prints each symbol in number order. */
	count = ir_symbol_count(module);
	for (index = 0;
	     index < count;
	     index++)
		print_symbol(module, ir_symbol_at(module, index), &aggs, out);

	/* Prints each file-scope asm text on a line of its own, in source order, after the symbols. */
	for (index = 0;
	     index < module->toplevel_asm.count;
	     index++) {
		zc_buf_puts(out, "asm ");
		print_string(*(const char *const *)zc_vec_at(&module->toplevel_asm, index), out);
		zc_buf_putc(out, '\n');
	}

	zc_vec_free(&aggs);
}

/*
 * Appends the text form of one function to out, preceded by the layouts it
 * uses.
 */
void
ir_print_func(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_buf *out)
{
	struct zc_vec aggs;
	unsigned index;

	/* Numbers the layouts of this function alone and prints their definitions. */
	zc_vec_init(&aggs, sizeof(const struct ir_agg *));
	collect_func_aggs(func, &aggs);
	for (index = 0;
	     index < aggs.count;
	     index++)
		print_agg_line(*(const struct ir_agg **)zc_vec_at(&aggs, index), index, out);

	/* Prints the function itself. */
	print_function(module, ir_symbol_at(module, func->symbol), &aggs, out);
	zc_vec_free(&aggs);
}

/* Collects in first-use order, then prints the definition line of each. */
static void
print_agg_defs(
	const struct ir_module *module,
	struct zc_buf *out,
	struct zc_vec *aggs)
{
	uint32_t index;
	uint32_t count;
	const struct ir_symbol *symbol;
	unsigned number;

	/* Walks the function bodies in symbol order and notes every layout they name. */
	count = ir_symbol_count(module);
	for (index = 0;
	     index < count;
	     index++) {
		symbol = ir_symbol_at(module, index);
		if (symbol->func != NULL)
			collect_func_aggs(symbol->func, aggs);
	}

	/* Writes one definition line per layout, numbered in the order collected. */
	for (number = 0;
	     number < aggs->count;
	     number++)
		print_agg_line(*(const struct ir_agg **)zc_vec_at(aggs, number), number, out);
}

/* Returns the number of an aggregate layout, adding it at first use. */
static unsigned
agg_number(
	struct zc_vec *aggs,
	const struct ir_agg *agg)
{
	unsigned index;
	const struct ir_agg **slot;
	const struct ir_agg *seen;

	/* A layout seen before keeps its number; layouts are compared by identity. */
	for (index = 0;
	     index < aggs->count;
	     index++) {
		seen = *(const struct ir_agg **)zc_vec_at(aggs, index);
		if (seen == agg)
			return index;
	}

	/* A new layout gets the next number. */
	slot = zc_vec_push(aggs);
	*slot = agg;

	/* Succeeded: the number of the new layout. */
	return (unsigned)(aggs->count - 1);
}

/* Prints one symbol: declaration, object or function. */
static void
print_symbol(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	int runtime;

	/* The runtime functions are not part of the text; the reader supplies them. */
	runtime = is_runtime_declaration(module, symbol);
	if (runtime)
		return;

	/* A defined object has its image printed. */
	if (symbol->kind == IR_SYM_OBJECT && symbol->defined && symbol->data != NULL) {
		print_object(module, symbol, out);
		return;
	}

	/* A defined function has its body printed. */
	if (symbol->kind == IR_SYM_FUNCTION && symbol->defined && symbol->func != NULL) {
		print_function(module, symbol, aggs, out);
		return;
	}

	/* Anything else is a reference to a symbol defined elsewhere. */
	zc_buf_puts(out, "declare ");
	if (symbol->kind == IR_SYM_FUNCTION)
		zc_buf_puts(out, "func $");
	else
		zc_buf_puts(out, "object $");

	zc_buf_puts(out, symbol->name);
	print_attrs(symbol, out);
	zc_buf_putc(out, '\n');
}

/* Prints an object's image and pointer lines. */
static void
print_object(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_buf *out)
{
	const struct ir_data *data;
	const struct ir_data_reloc *reloc;
	const struct ir_data_reloc *before;
	size_t *order;
	size_t index;
	size_t position;
	size_t moving;
	size_t next;
	uint64_t offset;
	uint64_t end;
	uint64_t limit;
	uint64_t pointer_size;
	unsigned byte;

	data = symbol->data;
	pointer_size = module->target->size[ZC_CT_POINTER];

	/* The head: name, size, alignment, linkage and attributes. */
	zc_buf_puts(out, "object $");
	zc_buf_puts(out, symbol->name);
	zc_buf_puts(out, " size ");
	put_decimal(out, symbol->size);
	zc_buf_puts(out, " align ");
	put_decimal(out, symbol->align);
	if (symbol->linkage == IR_LINK_INTERNAL)
		zc_buf_puts(out, " local");
	else
		zc_buf_puts(out, " global");

	print_attrs(symbol, out);

	/* A zero-filled object has no body. */
	if (data->bytes.length == 0 && data->relocs.count == 0) {
		zc_buf_puts(out, " zero\n");
		return;
	}

	zc_buf_puts(out, " {\n");

	/* Puts the pointer slots in offset order (they are nearly always added in that order already). */
	order = NULL;
	if (data->relocs.count > 0)
		order = zc_xmalloc(data->relocs.count * sizeof(*order));

	for (index = 0;
	     index < data->relocs.count;
	     index++) {
		reloc = zc_vec_at(&data->relocs, index);
		moving = index;
		position = index;
		while (position > 0) {
			before = zc_vec_at(&data->relocs, order[position - 1]);
			if (before->offset <= reloc->offset)
				break;

			order[position] = order[position - 1];
			position--;
		}

		order[position] = moving;
	}

	/* Writes the image as byte lines and pointer lines. */
	offset = 0;
	next = 0;
	while (offset < symbol->size) {
		/* A pointer slot that starts here replaces the bytes under it. */
		if (next < data->relocs.count) {
			reloc = zc_vec_at(&data->relocs, order[next]);
			if (reloc->offset < offset) {
				next++;
				continue;
			}

			if (reloc->offset == offset) {
				zc_buf_puts(out, "  ptr $");
				zc_buf_puts(out, ir_symbol_at(module, reloc->symbol)->name);
				put_signed_term(out, reloc->addend);
				zc_buf_putc(out, '\n');
				offset += pointer_size;
				next++;
				continue;
			}
		}

		/* A run of up to 16 bytes, ended early by the next pointer slot. */
		limit = symbol->size;
		if (next < data->relocs.count) {
			reloc = zc_vec_at(&data->relocs, order[next]);
			if (reloc->offset < limit)
				limit = reloc->offset;
		}

		end = offset + 16;
		if (end > limit)
			end = limit;

		zc_buf_puts(out, "  bytes");
		while (offset < end) {
			byte = 0;
			if (offset < data->bytes.length)
				byte = data->bytes.data[offset];

			zc_buf_putc(out, ' ');
			zc_buf_putc(out, hex_digits[byte >> 4]);
			zc_buf_putc(out, hex_digits[byte & 15]);
			offset++;
		}

		zc_buf_putc(out, '\n');
	}

	free(order);
	zc_buf_puts(out, "}\n");
}

/* Prints a symbol's attribute words. */
static void
print_attrs(
	const struct ir_symbol *symbol,
	struct zc_buf *out)
{
	/* The attributes in a fixed order, each only when set. */
	if (symbol->weak)
		zc_buf_puts(out, " weak");

	if (symbol->visibility == 1)
		zc_buf_puts(out, " internal");
	else if (symbol->visibility == 2)
		zc_buf_puts(out, " hidden");
	else if (symbol->visibility == 3)
		zc_buf_puts(out, " protected");

	if (symbol->read_only)
		zc_buf_puts(out, " readonly");

	if (symbol->string_literal)
		zc_buf_puts(out, " string");

	if (symbol->keep)
		zc_buf_puts(out, " keep");

	if (symbol->thread_local)
		zc_buf_puts(out, " tls");

	if (symbol->discardable)
		zc_buf_puts(out, " discardable");

	if (symbol->func != NULL && symbol->func->saves_all_callee_saved)
		zc_buf_puts(out, " saves_all");

	if (symbol->func != NULL && symbol->func->inline_mode == IR_INLINE_HINT)
		zc_buf_puts(out, " inlinehint");

	if (symbol->func != NULL && symbol->func->inline_mode == IR_INLINE_NEVER)
		zc_buf_puts(out, " noinline");

	if (symbol->func != NULL && symbol->func->inline_mode == IR_INLINE_ALWAYS)
		zc_buf_puts(out, " alwaysinline");

	if (symbol->func != NULL && symbol->func->calls_returns_twice)
		zc_buf_puts(out, " returnstwice");

	if (symbol->func != NULL && symbol->func->call_conv == IR_CC_MS_X64)
		zc_buf_puts(out, " msabi");

	if (symbol->func != NULL && IR_CC_REGPARM_COUNT(symbol->func->call_conv) != 0) {
		zc_buf_puts(out, " regparm");
		zc_buf_putc(out, (char)('0' + (int)IR_CC_REGPARM_COUNT(symbol->func->call_conv)));
	}

	/* An object's alignment is in its head line; a function's is here. */
	if (symbol->kind == IR_SYM_FUNCTION && symbol->align != 0) {
		zc_buf_puts(out, " align ");
		put_decimal(out, symbol->align);
	}

	if (symbol->section != NULL) {
		zc_buf_puts(out, " section ");
		print_string(symbol->section, out);
	}

	if (symbol->alias != NULL) {
		zc_buf_puts(out, " alias ");
		print_string(symbol->alias, out);
	}
}

/* Prints one instruction line. */
static void
print_inst(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	enum ir_op op;
	enum ir_type type;

	op = inst->op;
	type = inst->type;
	zc_buf_puts(out, "  ");

	/* The register the instruction writes. */
	if (inst->result != 0) {
		put_register(out, inst->result);
		zc_buf_puts(out, " = ");
	}

	/* The operation and its operands, in the form of its class. */
	switch (op) {
	case IR_COPY:
		zc_buf_puts(out, "copy");
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_operand(module, &inst->a[0], type, out);
		break;

	case IR_CONST:
		zc_buf_puts(out, "const");
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_const(inst, out);
		break;

	case IR_SLOTADDR:
		zc_buf_puts(out, "slotaddr s");
		put_decimal(out, inst->slot);
		break;

	case IR_GLOBALADDR:
		zc_buf_puts(out, "globaladdr ");
		print_operand(module, &inst->a[0], ir_pointer_type(module), out);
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
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		zc_buf_puts(out, ir_op_name(op));
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_operand(module, &inst->a[0], type, out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], type, out);
		break;

	case IR_NEG:
	case IR_NOT:
	case IR_FNEG:
		zc_buf_puts(out, ir_op_name(op));
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_operand(module, &inst->a[0], type, out);
		break;

	case IR_ICMP:
	case IR_FCMP:
		zc_buf_puts(out, ir_op_name(op));
		zc_buf_putc(out, '.');
		zc_buf_puts(out, ir_cond_name(inst->cond));
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_operand(module, &inst->a[0], type, out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], type, out);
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
		zc_buf_puts(out, ir_op_name(op));
		put_type_suffix(out, type);
		put_type_suffix(out, inst->from_type);
		zc_buf_putc(out, ' ');
		print_operand(module, &inst->a[0], inst->from_type, out);
		break;

	case IR_LOAD:
		zc_buf_puts(out, "load");
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_address(module, &inst->a[0], inst->offset, out);
		zc_buf_puts(out, " align ");
		put_decimal(out, inst->align);
		break;

	case IR_STORE:
		zc_buf_puts(out, "store");
		put_type_suffix(out, type);
		zc_buf_putc(out, ' ');
		print_address(module, &inst->a[0], inst->offset, out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], type, out);
		zc_buf_puts(out, " align ");
		put_decimal(out, inst->align);
		break;

	case IR_MEMCPY:
		zc_buf_puts(out, "memcpy ");
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_bracketed(module, &inst->a[1], out);
		zc_buf_puts(out, " size ");
		put_decimal(out, inst->size);
		zc_buf_puts(out, " align ");
		put_decimal(out, inst->align);
		break;

	case IR_MEMSET:
		zc_buf_puts(out, "memset ");
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], IR_I32, out);
		zc_buf_puts(out, " size ");
		put_decimal(out, inst->size);
		zc_buf_puts(out, " align ");
		put_decimal(out, inst->align);
		break;

	case IR_ALLOCA:
		zc_buf_puts(out, "alloca ");
		print_operand(module, &inst->a[0], ir_pointer_type(module), out);
		zc_buf_puts(out, " align ");
		put_decimal(out, inst->align);
		break;

	case IR_STACKSAVE:
		zc_buf_puts(out, "stacksave");
		break;

	case IR_FRAMEADDR:
		zc_buf_puts(out, "frameaddr");
		break;

	case IR_RETADDR:
		zc_buf_puts(out, "retaddr");
		break;

	case IR_STACKRESTORE:
		zc_buf_puts(out, "stackrestore ");
		print_operand(module, &inst->a[0], ir_pointer_type(module), out);
		break;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
		print_atomic(module, inst, out);
		break;

	case IR_CALL:
		print_call(module, inst, aggs, out);
		break;

	case IR_VASTART:
		zc_buf_puts(out, "vastart ");
		print_bracketed(module, &inst->a[0], out);
		break;

	case IR_VAARG:
		zc_buf_puts(out, "vaarg");
		put_type_suffix(out, type);
		if (type == IR_BLK) {
			zc_buf_puts(out, " A");
			put_decimal(out, agg_number(aggs, inst->agg));
		}

		zc_buf_putc(out, ' ');
		print_bracketed(module, &inst->a[0], out);
		if (type == IR_BLK) {
			zc_buf_puts(out, ", ");
			print_bracketed(module, &inst->a[1], out);
		}

		break;

	case IR_VACOPY:
		zc_buf_puts(out, "vacopy ");
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_bracketed(module, &inst->a[1], out);
		break;

	case IR_VAEND:
		zc_buf_puts(out, "vaend ");
		print_bracketed(module, &inst->a[0], out);
		break;

	case IR_ASM:
		print_asm(module, inst, out);
		break;

	case IR_BR:
		zc_buf_puts(out, "br ");
		print_operand(module, &inst->a[0], IR_I32, out);
		break;

	case IR_CBR:
		zc_buf_puts(out, "cbr ");
		print_operand(module, &inst->a[0], IR_I32, out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], IR_I32, out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[2], IR_I32, out);
		break;

	case IR_SWITCH:
		print_switch(module, inst, out);
		break;

	case IR_RET:
		zc_buf_puts(out, "ret");
		if (inst->a[0].kind != IR_OPD_NONE) {
			zc_buf_putc(out, ' ');
			print_operand(module, &inst->a[0], func->ret_type, out);
		}

		break;

	case IR_UNREACHABLE:
		zc_buf_puts(out, "unreachable");
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			zc_buf_puts(out, ".trap");

		break;
	}

	/* A volatile access is marked so that the reader keeps it from being merged. */
	if ((op == IR_LOAD || op == IR_STORE || op == IR_ASM) && (inst->flags & IR_FLAG_VOLATILE) != 0)
		zc_buf_puts(out, " !volatile");

	/* The source position, when the instruction has one. */
	if (inst->loc.file != NULL || inst->loc.line != 0 || inst->loc.column != 0) {
		zc_buf_puts(out, " @");
		if (inst->loc.file != NULL)
			print_string(inst->loc.file, out);
		else
			zc_buf_puts(out, "\"\"");

		zc_buf_putc(out, ':');
		put_decimal(out, inst->loc.line);
		zc_buf_putc(out, ':');
		put_decimal(out, inst->loc.column);
	}

	zc_buf_putc(out, '\n');
}

/* Prints one operand read with type. */
static void
print_operand(
	const struct ir_module *module,
	const struct ir_operand *operand,
	enum ir_type type,
	struct zc_buf *out)
{
	/* Each kind of operand has its own spelling. */
	switch (operand->kind) {
	case IR_OPD_NONE:
		break;

	case IR_OPD_VREG:
		put_register(out, operand->u.vreg);
		break;

	case IR_OPD_IMM:
		put_imm(out, type, operand->u.imm);
		break;

	case IR_OPD_GLOBAL:
		zc_buf_putc(out, '$');
		zc_buf_puts(out, ir_symbol_at(module, operand->u.global.symbol)->name);
		if (operand->u.global.offset != 0)
			put_signed_term(out, operand->u.global.offset);

		break;

	case IR_OPD_BLOCK:
		put_block_name(out, operand->u.block);
		break;
	}
}

/* Prints an address operand [base+offset]. */
static void
print_address(
	const struct ir_module *module,
	const struct ir_operand *base,
	int64_t offset,
	struct zc_buf *out)
{
	/* The base in its own spelling, then the offset with its sign always shown. */
	zc_buf_putc(out, '[');
	print_operand(module, base, ir_pointer_type(module), out);
	put_signed_term(out, offset);
	zc_buf_putc(out, ']');
}

/* Prints a constant's value in the form of its type. */
static void
print_const(
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	/* An integer in the integer form; the floating types as the bits of their object. */
	switch (inst->type) {
	case IR_F32:
		put_hex(out, inst->imm_low & 0xFFFFFFFFUL, 8);
		break;

	case IR_F64:
		put_hex(out, inst->imm_low, 16);
		break;

	case IR_F80:
		put_hex(out, inst->imm_high & 0xFFFFUL, 4);
		zc_buf_putc(out, ':');
		put_hex(out, inst->imm_low, 16);
		break;

	case IR_F128:
		put_hex(out, inst->imm_high, 16);
		zc_buf_putc(out, ':');
		put_hex(out, inst->imm_low, 16);
		break;

	default:
		put_imm(out, inst->type, inst->imm_low);
		break;
	}
}

/* Prints a call with its arguments and variadic marks. */
static void
print_call(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	const struct ir_call *call;
	enum ir_type value_type;
	unsigned index;

	call = inst->call;

	/* The operation, the return type and the callee. */
	zc_buf_puts(out, "call");
	put_type_suffix(out, call->ret_type);
	zc_buf_putc(out, ' ');
	print_operand(module, &call->callee, ir_pointer_type(module), out);

	/* The arguments, each with its type (and layout for an aggregate). */
	zc_buf_putc(out, '(');
	for (index = 0;
	     index < call->arg_count;
	     index++) {
		if (index > 0)
			zc_buf_puts(out, ", ");

		zc_buf_puts(out, ir_type_name(call->args[index].type));
		if (call->args[index].type == IR_BLK) {
			zc_buf_puts(out, " A");
			put_decimal(out, agg_number(aggs, call->args[index].agg));
		}

		/* An aggregate is passed by its address, which has the pointer type. */
		value_type = call->args[index].type;
		if (value_type == IR_BLK)
			value_type = ir_pointer_type(module);

		zc_buf_putc(out, ' ');
		print_operand(module, &call->args[index].value, value_type, out);
	}

	zc_buf_putc(out, ')');

	/* The marks: where the variable arguments start, a call with no prototype, an aggregate result. */
	if (call->variadic) {
		zc_buf_puts(out, " fixed ");
		put_decimal(out, call->fixed_count);
		zc_buf_puts(out, " variadic");
	}

	if (call->unprototyped)
		zc_buf_puts(out, " unprototyped");

	if (call->call_conv == IR_CC_MS_X64)
		zc_buf_puts(out, " msabi");

	if (IR_CC_REGPARM_COUNT(call->call_conv) != 0) {
		zc_buf_puts(out, " regparm");
		zc_buf_putc(out, (char)('0' + (int)IR_CC_REGPARM_COUNT(call->call_conv)));
	}

	if (call->ret_type == IR_BLK) {
		zc_buf_puts(out, " ret A");
		put_decimal(out, agg_number(aggs, call->ret_agg));
		zc_buf_putc(out, ' ');
		print_bracketed(module, &call->ret_address, out);
	}

	/* The scope the call is made in, when it is known. */
	if (call->scope != 0) {
		zc_buf_puts(out, " scope ");
		put_decimal(out, call->scope);
	}
}

/* Prints an inline assembly statement: the text, the operands, then the marks and the clobbers. */
static void
print_asm(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	const struct ir_asm *inline_asm;
	const struct ir_asm_operand *operand;
	unsigned index;
	int is_output;

	inline_asm = inst->inline_asm;

	/* The operation and the template. */
	zc_buf_puts(out, "asm ");
	print_string(inline_asm->text, out);

	/* The operands: the outputs first, each with its letter and type. */
	zc_buf_puts(out, " (");
	for (index = 0;
	     index < inline_asm->operand_count;
	     index++) {
		operand = &inline_asm->operands[index];
		is_output = (operand->flags & IR_ASM_OPD_OUT) != 0;
		if (index > 0)
			zc_buf_puts(out, ", ");

		zc_buf_puts(out, is_output ? "out" : "in");
		if ((operand->flags & IR_ASM_OPD_EARLY) != 0)
			zc_buf_putc(out, '&');

		zc_buf_putc(out, ' ');
		zc_buf_putc(out, operand->letter);
		if (operand->reg != NULL) {
			zc_buf_putc(out, '@');
			zc_buf_puts(out, operand->reg);
		}

		zc_buf_putc(out, '.');
		zc_buf_puts(out, ir_type_name(operand->type));
		zc_buf_putc(out, ' ');

		/* An output and a memory operand are addresses; the others are values. */
		if (is_output != 0 || operand->letter == 'm')
			print_bracketed(module, &operand->value, out);
		else
			print_operand(module, &operand->value, operand->type, out);
	}

	zc_buf_putc(out, ')');

	/* The marks and the clobbers. */
	if ((inline_asm->flags & IR_ASM_BASIC) != 0)
		zc_buf_puts(out, " basic");

	if ((inline_asm->flags & IR_ASM_MEMORY) != 0)
		zc_buf_puts(out, " memory");

	if (inline_asm->clobber_count > 0) {
		zc_buf_puts(out, " clobber(");
		for (index = 0;
		     index < inline_asm->clobber_count;
		     index++) {
			if (index > 0)
				zc_buf_puts(out, ", ");

			print_string(inline_asm->clobbers[index], out);
		}

		zc_buf_putc(out, ')');
	}
}

/* Prints a quoted string with escapes. */
static void
print_string(
	const char *text,
	struct zc_buf *out)
{
	const unsigned char *cursor;

	/* Quotes the text and escapes what would break the line or the quotes. */
	zc_buf_putc(out, '"');
	for (cursor = (const unsigned char *)text;
	     *cursor != '\0';
	     cursor++) {
		if (*cursor == '"') {
			zc_buf_puts(out, "\\\"");
		} else if (*cursor == '\\') {
			zc_buf_puts(out, "\\\\");
		} else if (*cursor == '\n') {
			zc_buf_puts(out, "\\n");
		} else if (*cursor == '\t') {
			zc_buf_puts(out, "\\t");
		} else if (*cursor < 0x20 || *cursor >= 0x7f) {
			zc_buf_puts(out, "\\x");
			zc_buf_putc(out, hex_digits[*cursor >> 4]);
			zc_buf_putc(out, hex_digits[*cursor & 15]);
		} else {
			zc_buf_putc(out, *cursor);
		}
	}

	zc_buf_putc(out, '"');
}

/* Prints an atomic operation with its memory orders. */
static void
print_atomic(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	/* Each atomic has its own operand form; the orders come last. */
	switch (inst->op) {
	case IR_ATOMIC_LOAD:
		zc_buf_puts(out, "atomic.load");
		put_type_suffix(out, inst->type);
		zc_buf_putc(out, ' ');
		print_bracketed(module, &inst->a[0], out);
		break;

	case IR_ATOMIC_STORE:
		zc_buf_puts(out, "atomic.store");
		put_type_suffix(out, inst->type);
		zc_buf_putc(out, ' ');
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], inst->type, out);
		break;

	case IR_ATOMIC_RMW:
		zc_buf_puts(out, "atomic.rmw.");
		zc_buf_puts(out, ir_rmw_name(inst->rmw_op));
		put_type_suffix(out, inst->type);
		zc_buf_putc(out, ' ');
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[1], inst->type, out);
		break;

	case IR_CMPXCHG:
		zc_buf_puts(out, "cmpxchg");
		put_type_suffix(out, inst->type);
		zc_buf_putc(out, ' ');
		print_bracketed(module, &inst->a[0], out);
		zc_buf_puts(out, ", ");
		print_bracketed(module, &inst->a[1], out);
		zc_buf_puts(out, ", ");
		print_operand(module, &inst->a[2], inst->type, out);
		break;

	default:
		zc_buf_puts(out, "fence");
		if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0)
			zc_buf_puts(out, ".signal");

		break;
	}

	/* The memory order, and for a compare-exchange the order on failure. */
	zc_buf_putc(out, ' ');
	zc_buf_puts(out, ir_order_name(inst->order));
	if (inst->op == IR_CMPXCHG) {
		zc_buf_putc(out, ' ');
		zc_buf_puts(out, ir_order_name(inst->failure_order));
	}
}

/* Prints a function: head, slots, blocks. */
static void
print_function(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct ir_slot *slot;
	const struct ir_block *block;
	const uint32_t *parents;
	unsigned index;
	uint32_t inst_number;

	func = symbol->func;

	/* The head: name, linkage, attributes, parameters, return type. */
	zc_buf_puts(out, "func $");
	zc_buf_puts(out, symbol->name);
	if (symbol->linkage == IR_LINK_INTERNAL)
		zc_buf_puts(out, " local");
	else
		zc_buf_puts(out, " global");

	print_attrs(symbol, out);
	zc_buf_puts(out, " (");
	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (index > 0)
			zc_buf_puts(out, ", ");

		if (param->type == IR_BLK) {
			zc_buf_puts(out, "blk A");
			put_decimal(out, agg_number(aggs, param->agg));
			zc_buf_puts(out, " s");
			put_decimal(out, param->slot);
		} else {
			zc_buf_puts(out, ir_type_name(param->type));
			zc_buf_putc(out, ' ');
			put_register(out, param->vreg);
		}
	}

	if (func->variadic) {
		if (func->params.count > 0)
			zc_buf_puts(out, ", ");

		zc_buf_puts(out, "...");
	}

	zc_buf_puts(out, ") -> ");
	zc_buf_puts(out, ir_type_name(func->ret_type));
	if (func->ret_type == IR_BLK) {
		zc_buf_puts(out, " A");
		put_decimal(out, agg_number(aggs, func->ret_agg));
	}

	zc_buf_puts(out, " {\n");

	/* The scopes below the root, each with its parent, before the slots that name them. */
	parents = func->scopes.items;
	for (index = 1;
	     index < func->scopes.count;
	     index++) {
		zc_buf_puts(out, "  scope ");
		put_decimal(out, index);
		zc_buf_puts(out, " parent ");
		put_decimal(out, parents[index]);
		zc_buf_putc(out, '\n');
	}

	/* The frame slots. */
	for (index = 0;
	     index < func->slots.count;
	     index++) {
		slot = zc_vec_at(&func->slots, index);
		zc_buf_puts(out, "  slot s");
		put_decimal(out, index);
		zc_buf_puts(out, " size ");
		put_decimal(out, slot->size);
		zc_buf_puts(out, " align ");
		put_decimal(out, slot->align);
		if (slot->address_taken)
			zc_buf_puts(out, " taken");
		else
			zc_buf_puts(out, " local");

		if (slot->scope != 0) {
			zc_buf_puts(out, " scope ");
			put_decimal(out, slot->scope);
		}

		if (slot->name != NULL) {
			zc_buf_putc(out, ' ');
			print_string(slot->name, out);
		}

		zc_buf_putc(out, '\n');
	}

	/* The OpenMP regions, in the order they were made, after the slots and before the blocks. */
	for (index = 0;
	     index < func->omp_regions.count;
	     index++)
		print_omp_region(module, zc_vec_at(&func->omp_regions, index), index, out);

	/* The blocks, each with its label and instructions. */
	for (index = 0;
	     index < func->blocks.count;
	     index++) {
		block = ir_block_at(func, index);
		put_block_name(out, block->index);
		zc_buf_puts(out, ":\n");
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++)
			print_inst(module, func, ir_inst_at(block, inst_number), aggs, out);
	}

	zc_buf_puts(out, "}\n");
}

/*
 * Prints the line of one OpenMP region: its number, parent, ranges, the two
 * clause operands and the flags.
 *
 * Only a parallel region has a text form; the others stop the program.
 */
static void
print_omp_region(
	const struct ir_module *module,
	const struct ir_omp_region *region,
	unsigned number,
	struct zc_buf *out)
{
	/* Only a parallel region can be written; a task region has no spelling yet. */
	if (region->kind != IR_OMP_PARALLEL)
		zc_internal_error(__FILE__, __LINE__, "task regions have no text form yet");

	/* The number and the parent, "-" at the outermost. */
	zc_buf_puts(out, "  omp parallel r");
	put_decimal(out, number);
	zc_buf_puts(out, " parent ");
	if (region->parent == IR_NONE) {
		zc_buf_putc(out, '-');
	} else {
		zc_buf_putc(out, 'r');
		put_decimal(out, region->parent);
	}

	/* The three ranges, each as [begin,end). */
	print_omp_range(out, "blocks", 'b', region->block_begin, region->block_end);
	print_omp_range(out, "slots", 's', region->slot_begin, region->slot_end);
	print_omp_range(out, "vregs", 'v', region->vreg_begin, region->vreg_end);

	/* The clause operands, then the flags. */
	zc_buf_puts(out, " nthreads ");
	print_omp_operand(module, &region->num_threads, out);
	zc_buf_puts(out, " if ");
	print_omp_operand(module, &region->if_value, out);
	zc_buf_puts(out, " flags ");
	put_decimal(out, region->flags);
	zc_buf_putc(out, '\n');
}

/* Prints " word [Lbegin,Lend)"; an end that is not set yet is "-". */
static void
print_omp_range(
	struct zc_buf *out,
	const char *word,
	char letter,
	uint32_t begin,
	uint32_t end)
{
	/* The word and the begin number. */
	zc_buf_putc(out, ' ');
	zc_buf_puts(out, word);
	zc_buf_puts(out, " [");
	zc_buf_putc(out, letter);
	put_decimal(out, begin);
	zc_buf_putc(out, ',');

	/* The end number, or "-" while the region is open. */
	if (end == IR_NONE) {
		zc_buf_putc(out, '-');
	} else {
		zc_buf_putc(out, letter);
		put_decimal(out, end);
	}

	zc_buf_putc(out, ')');
}

/* Prints a clause operand of a region as an I32 value, or "-" when there is none. */
static void
print_omp_operand(
	const struct ir_module *module,
	const struct ir_operand *operand,
	struct zc_buf *out)
{
	/* No clause is "-". */
	if (operand->kind == IR_OPD_NONE) {
		zc_buf_putc(out, '-');
		return;
	}

	/* Any other operand is written like an instruction operand of type i32. */
	print_operand(module, operand, IR_I32, out);
}

/* Prints the definition line of one aggregate layout. */
static void
print_agg_line(
	const struct ir_agg *agg,
	unsigned number,
	struct zc_buf *out)
{
	unsigned index;

	/* The size and alignment, the flags, then the leaves as offset:type, a bit-field's as offset:type/bytes. */
	zc_buf_puts(out, "agg A");
	put_decimal(out, number);
	zc_buf_puts(out, " size ");
	put_decimal(out, agg->size);
	zc_buf_puts(out, " align ");
	put_decimal(out, agg->align);
	if (agg->abi_align != agg->align) {
		zc_buf_puts(out, " abi ");
		put_decimal(out, agg->abi_align);
	}

	if ((agg->flags & IR_AGG_COMPLEX) != 0)
		zc_buf_puts(out, " complex");

	if ((agg->flags & IR_AGG_UNION) != 0)
		zc_buf_puts(out, " union");

	if (agg->leaf_count > 0)
		zc_buf_puts(out, " leaves");

	for (index = 0;
	     index < agg->leaf_count;
	     index++) {
		zc_buf_putc(out, ' ');
		put_decimal(out, agg->leaves[index].offset);
		zc_buf_putc(out, ':');
		zc_buf_puts(out, ir_type_name(agg->leaves[index].type));
		if (agg->leaves[index].bit_bytes != 0) {
			zc_buf_putc(out, '/');
			put_decimal(out, agg->leaves[index].bit_bytes);
		}
	}

	zc_buf_putc(out, '\n');
}

/* Prints an operand inside brackets, for addresses that carry no separate offset. */
static void
print_bracketed(
	const struct ir_module *module,
	const struct ir_operand *operand,
	struct zc_buf *out)
{
	/* The bracket marks the operand as a memory address. */
	zc_buf_putc(out, '[');
	print_operand(module, operand, ir_pointer_type(module), out);
	zc_buf_putc(out, ']');
}

/* Prints a switch: the value, the cases as value: block, and the default. */
static void
print_switch(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	const struct ir_switch *table;
	unsigned index;

	table = inst->switch_table;

	/* The value switched on, in the instruction's type. */
	zc_buf_puts(out, "switch");
	put_type_suffix(out, inst->type);
	zc_buf_putc(out, ' ');
	print_operand(module, &inst->a[0], inst->type, out);

	/* The cases in table order (ascending), then the default. */
	zc_buf_puts(out, " [");
	for (index = 0;
	     index < table->case_count;
	     index++) {
		if (index > 0)
			zc_buf_puts(out, ", ");

		put_literal(out, table->cases[index].value);
		zc_buf_puts(out, ": ");
		put_block_name(out, table->cases[index].block);
	}

	zc_buf_puts(out, "] default ");
	put_block_name(out, table->default_block);
}

/* Adds the layouts a function names, in first-use order. */
static void
collect_func_aggs(
	const struct ir_func *func,
	struct zc_vec *aggs)
{
	size_t index;
	size_t block_number;
	uint32_t inst_number;
	unsigned arg_number;
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;

	/* The return layout, then each aggregate parameter's. */
	if (func->ret_type == IR_BLK && func->ret_agg != NULL)
		agg_number(aggs, func->ret_agg);

	for (index = 0;
	     index < func->params.count;
	     index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type == IR_BLK && param->agg != NULL)
			agg_number(aggs, param->agg);
	}

	/* Then the layouts the instructions name, in block and instruction order. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = ir_block_at(func, (uint32_t)block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_VAARG && inst->type == IR_BLK && inst->agg != NULL)
				agg_number(aggs, inst->agg);

			if (inst->op != IR_CALL || inst->call == NULL)
				continue;

			for (arg_number = 0;
			     arg_number < inst->call->arg_count;
			     arg_number++) {
				if (inst->call->args[arg_number].type == IR_BLK && inst->call->args[arg_number].agg != NULL)
					agg_number(aggs, inst->call->args[arg_number].agg);
			}

			if (inst->call->ret_type == IR_BLK && inst->call->ret_agg != NULL)
				agg_number(aggs, inst->call->ret_agg);
		}
	}
}

/* Tells whether a symbol is one of the runtime functions a module starts with and nothing defined. */
static int
is_runtime_declaration(
	const struct ir_module *module,
	const struct ir_symbol *symbol)
{
	const char *const *runtime;
	int difference;

	/* Only an undefined discardable function can be one. */
	if (symbol->kind != IR_SYM_FUNCTION || symbol->defined || !symbol->discardable)
		return 0;

	/* It must be in the target's list of runtime functions. */
	runtime = module->target->runtime_functions;
	while (runtime != NULL && *runtime != NULL) {
		difference = strcmp(*runtime, symbol->name);
		if (difference == 0)
			return 1;

		runtime++;
	}

	/* Another discardable symbol is printed like any declaration. */
	return 0;
}

/* Appends an unsigned number in decimal. */
static void
put_decimal(
	struct zc_buf *out,
	uint64_t value)
{
	char digits[24];
	unsigned count;

	/* Writes the digits last to first, then appends them in reading order. */
	count = 0;
	do {
		digits[count] = (char)('0' + (unsigned)(value % 10));
		count++;
		value /= 10;
	} while (value != 0);

	while (count > 0) {
		count--;
		zc_buf_putc(out, digits[count]);
	}
}

/* Appends "0x" and the hexadecimal digits of value, at least digits of them. */
static void
put_hex(
	struct zc_buf *out,
	uint64_t value,
	unsigned digits)
{
	char text[16];
	unsigned count;

	/* Writes the digits last to first, padding with zeros up to the minimum. */
	count = 0;
	while (value != 0 || count < digits) {
		text[count] = hex_digits[value & 15];
		count++;
		value >>= 4;
	}

	zc_buf_puts(out, "0x");
	while (count > 0) {
		count--;
		zc_buf_putc(out, text[count]);
	}
}

/* Appends a signed number in decimal. */
static void
put_signed(
	struct zc_buf *out,
	int64_t value)
{
	/* A negative number is written as a minus sign and its magnitude, which also holds for the most negative. */
	if (value < 0) {
		zc_buf_putc(out, '-');
		put_decimal(out, (uint64_t)0 - (uint64_t)value);
		return;
	}

	put_decimal(out, (uint64_t)value);
}

/* Appends a signed number with its sign always shown: "+12" or "-12". */
static void
put_signed_term(
	struct zc_buf *out,
	int64_t value)
{
	/* A non-negative number gets an explicit plus. */
	if (value >= 0)
		zc_buf_putc(out, '+');

	put_signed(out, value);
}

/* Appends an unsigned literal: decimal up to 0xFFFF, hexadecimal above. */
static void
put_literal(
	struct zc_buf *out,
	uint64_t value)
{
	/* Small numbers read better in decimal, large ones as bit patterns. */
	if (value > 0xFFFFUL)
		put_hex(out, value, 1);
	else
		put_decimal(out, value);
}

/* Appends an integer immediate read with type: negative values as signed, large ones in hexadecimal. */
static void
put_imm(
	struct zc_buf *out,
	enum ir_type type,
	uint64_t imm)
{
	unsigned width;
	uint64_t mask;
	uint64_t value;
	uint64_t magnitude;
	int negative;

	/* Keeps the bits the type has; a type with no width is read as 64 bits. */
	width = ir_type_size(type) * 8;
	if (width == 0 || width > 64)
		width = 64;

	mask = ~(uint64_t)0;
	if (width < 64)
		mask = ((uint64_t)1 << width) - 1;

	value = imm & mask;

	/* The top bit of the type's width makes the value negative as a signed number. */
	negative = 0;
	magnitude = value;
	if ((value >> (width - 1)) != 0) {
		negative = 1;
		magnitude = ((~value) + 1) & mask;
	}

	/* A small negative number as "-N", a large number as hexadecimal, the rest in decimal. */
	if (negative && magnitude <= 0xFFFFUL) {
		zc_buf_putc(out, '-');
		put_decimal(out, magnitude);
	} else {
		put_literal(out, value);
	}
}

/* Appends a register name. */
static void
put_register(
	struct zc_buf *out,
	ir_vreg vreg)
{
	/* The letter v and the number. */
	zc_buf_putc(out, 'v');
	put_decimal(out, vreg);
}

/* Appends a block name. */
static void
put_block_name(
	struct zc_buf *out,
	uint32_t block)
{
	/* The letter b and the number. */
	zc_buf_putc(out, 'b');
	put_decimal(out, block);
}

/* Appends ".type". */
static void
put_type_suffix(
	struct zc_buf *out,
	enum ir_type type)
{
	/* A dot and the type's name. */
	zc_buf_putc(out, '.');
	zc_buf_puts(out, ir_type_name(type));
}
