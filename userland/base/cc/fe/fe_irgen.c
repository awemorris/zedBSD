/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translation of typed trees to IR: static objects and string literals,
 * function frames and parameters, expressions with their values as
 * registers, addresses or bit-fields, and every statement.
 *
 * Locals live in frame slots; a slot whose address never escapes is marked
 * for -O1 promotion.  Control flow is built as blocks; the code after a
 * terminator goes into a fresh block with no predecessor, which the IR
 * allows.  A function that calls setjmp-like functions keeps every local
 * in memory.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static struct ir_block *current_block(struct fe_irgen *gen);
ZC_STUB_STATIC static ir_vreg new_vreg(struct fe_irgen *gen, enum ir_type type);
ZC_STUB_STATIC static struct ir_inst *emit(struct fe_irgen *gen, enum ir_op op, enum ir_type type);
ZC_STUB_STATIC static void emit_copy_to(struct fe_irgen *gen, ir_vreg target, enum ir_type type, struct ir_operand value);
ZC_STUB_STATIC static ir_vreg emit_const(struct fe_irgen *gen, enum ir_type type, uint64_t low, uint64_t high);
ZC_STUB_STATIC static ir_vreg emit_load(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type);
ZC_STUB_STATIC static void emit_store(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type, struct ir_operand value);
ZC_STUB_STATIC static struct ir_operand address_operand(struct fe_irgen *gen, const struct fe_value *address);
ZC_STUB_STATIC static ir_vreg convert_scalar(struct fe_irgen *gen, struct ir_operand value, const struct fe_type *from, const struct fe_type *to);
ZC_STUB_STATIC static int gen_ident(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_constant(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_string(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_convert(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_unary(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_binary(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_pointer_arith(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_compare(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_logical(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_conditional(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_assign(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_compound_assign(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_incdec(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_member(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_call(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_va(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static ir_vreg bitfield_read(struct fe_irgen *gen, const struct fe_value *field);
ZC_STUB_STATIC static ir_vreg bitfield_write(struct fe_irgen *gen, const struct fe_value *field, struct ir_operand value);
ZC_STUB_STATIC static uint32_t local_slot(struct fe_irgen *gen, struct fe_symbol *symbol);
ZC_STUB_STATIC static uint32_t temporary_slot(struct fe_irgen *gen, uint64_t size, unsigned align);
ZC_STUB_STATIC static void copy_aggregate(struct fe_irgen *gen, struct ir_operand destination, struct ir_operand source, uint64_t size, unsigned align, int is_volatile);
ZC_STUB_STATIC static int gen_function_entry(struct fe_irgen *gen);
ZC_STUB_STATIC static void gen_function_exit(struct fe_irgen *gen);
ZC_STUB_STATIC static int gen_compound(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_local_declaration(struct fe_irgen *gen, const struct fe_local_decl *decl);
ZC_STUB_STATIC static int gen_return(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_if(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_while(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_do(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_for(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_switch(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_case(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_goto(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_label(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static int gen_break_continue(struct fe_irgen *gen, const struct fe_stmt *stmt);
ZC_STUB_STATIC static struct ir_block *label_block(struct fe_irgen *gen, struct fe_symbol *label);
ZC_STUB_STATIC static void sort_switch_cases(struct ir_switch *table);
ZC_STUB_STATIC static int gen_compound_literal(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_vla_declaration(struct fe_irgen *gen, struct fe_symbol *symbol);
ZC_STUB_STATIC static int gen_vla_sizeof(struct fe_irgen *gen, const struct fe_type *type, struct fe_value *value);
ZC_STUB_STATIC static void gen_vla_scope_exit(struct fe_irgen *gen, ir_vreg saved_stack);
ZC_STUB_STATIC static int gen_atomic_load(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type, struct fe_value *value);
ZC_STUB_STATIC static int gen_atomic_store(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type, struct ir_operand value);
ZC_STUB_STATIC static int gen_atomic_compound(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_complex_arith(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_complex_compare(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_complex_convert(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_func_name(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
ZC_STUB_STATIC static int gen_for_decl(struct fe_irgen *gen, const struct fe_stmt *stmt);

/*
 * Module symbol index of an object/function entity (creates it).
 */
uint32_t
fe_irgen_symbol(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Module symbol of a string literal (".str.N", internal).
 */
uint32_t
fe_irgen_string(
	struct fe_ctx *ctx,
	struct fe_string *string)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(string);

	ZC_STUB();
	return 0;
}

/*
 * Defines a static-storage object's data.
 */
int
fe_irgen_object(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_init *init)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(init);

	ZC_STUB();
	return 0;
}

/*
 * Whole function; 0 / -1.
 */
int
fe_irgen_function(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	struct fe_function *function)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(function);

	ZC_STUB();
	return -1;
}

/*
 * Value as written (lvalue stays ADDRESS).
 */
int
fe_irgen_expr(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/*
 * Loads lvalues: SCALAR, or ADDRESS for aggregates.
 */
int
fe_irgen_rvalue(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/*
 * Branches on a scalar.
 */
int
fe_irgen_condition(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct ir_block *true_block,
	struct ir_block *false_block)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(true_block);
	ZC_UNUSED_PARAMETER(false_block);

	ZC_STUB();
	return 0;
}

/*
 * Generates the IR of one statement: 0, or -1 after a diagnostic.
 */
int
fe_irgen_stmt(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return -1;
}

/* The builder's block, or a fresh block (no predecessor) after a terminator. */
ZC_STUB_STATIC static struct ir_block *
current_block(
	struct fe_irgen *gen)
{
	ZC_UNUSED_PARAMETER(gen);

	ZC_STUB();
	return NULL;
}

/* Returns a new register of type in the current function. */
ZC_STUB_STATIC static ir_vreg
new_vreg(
	struct fe_irgen *gen,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Ir_emit on gen->builder after current_block. */
ZC_STUB_STATIC static struct ir_inst *
emit(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/* Reassigns an existing register (non-SSA): IR_COPY with result = target. */
ZC_STUB_STATIC static void
emit_copy_to(
	struct fe_irgen *gen,
	ir_vreg target,
	enum ir_type type,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/* Emits a constant. */
ZC_STUB_STATIC static ir_vreg
emit_const(
	struct fe_irgen *gen,
	enum ir_type type,
	uint64_t low,
	uint64_t high)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(low);
	ZC_UNUSED_PARAMETER(high);

	ZC_STUB();
	return 0;
}

/* Emits a load from an address value. */
ZC_STUB_STATIC static ir_vreg
emit_load(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Emits a store to an address value. */
ZC_STUB_STATIC static void
emit_store(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/* Folds offset with IR_ADD when needed. */
ZC_STUB_STATIC static struct ir_operand
address_operand(
	struct fe_irgen *gen,
	const struct fe_value *address)
{
	struct ir_operand stub_value;

	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(address);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/* Emits the conversion of a scalar between two C types. */
ZC_STUB_STATIC static ir_vreg
convert_scalar(
	struct fe_irgen *gen,
	struct ir_operand value,
	const struct fe_type *from,
	const struct fe_type *to)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(from);
	ZC_UNUSED_PARAMETER(to);

	ZC_STUB();
	return 0;
}

/* Generates an identifier's value or address. */
ZC_STUB_STATIC static int
gen_ident(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a constant. */
ZC_STUB_STATIC static int
gen_constant(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a string literal's address. */
ZC_STUB_STATIC static int
gen_string(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates an implicit conversion. */
ZC_STUB_STATIC static int
gen_convert(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a unary operator. */
ZC_STUB_STATIC static int
gen_unary(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates an arithmetic or bitwise binary operator. */
ZC_STUB_STATIC static int
gen_binary(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates pointer addition, subtraction and difference. */
ZC_STUB_STATIC static int
gen_pointer_arith(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a comparison. */
ZC_STUB_STATIC static int
gen_compare(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates && or || with short-circuit branches. */
ZC_STUB_STATIC static int
gen_logical(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a conditional expression. */
ZC_STUB_STATIC static int
gen_conditional(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a simple assignment. */
ZC_STUB_STATIC static int
gen_assign(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a compound assignment, evaluating the left operand once. */
ZC_STUB_STATIC static int
gen_compound_assign(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates an increment or decrement. */
ZC_STUB_STATIC static int
gen_incdec(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a member access. */
ZC_STUB_STATIC static int
gen_member(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a call with its arguments and aggregate result. */
ZC_STUB_STATIC static int
gen_call(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates the va_* builtins. */
ZC_STUB_STATIC static int
gen_va(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Emits the read of a bit-field. */
ZC_STUB_STATIC static ir_vreg
bitfield_read(
	struct fe_irgen *gen,
	const struct fe_value *field)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(field);

	ZC_STUB();
	return 0;
}

/* Returns the value the field now holds. */
ZC_STUB_STATIC static ir_vreg
bitfield_write(
	struct fe_irgen *gen,
	const struct fe_value *field,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(field);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Creates on first use. */
ZC_STUB_STATIC static uint32_t
local_slot(
	struct fe_irgen *gen,
	struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Returns a new slot for a temporary. */
ZC_STUB_STATIC static uint32_t
temporary_slot(
	struct fe_irgen *gen,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/* Emits the copy of an aggregate. */
ZC_STUB_STATIC static void
copy_aggregate(
	struct fe_irgen *gen,
	struct ir_operand destination,
	struct ir_operand source,
	uint64_t size,
	unsigned align,
	int is_volatile)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(destination);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(is_volatile);

	ZC_STUB();
}

/* Parameters into slots. */
ZC_STUB_STATIC static int
gen_function_entry(
	struct fe_irgen *gen)
{
	ZC_UNUSED_PARAMETER(gen);

	ZC_STUB();
	return 0;
}

/* Implicit return at the end. */
ZC_STUB_STATIC static void
gen_function_exit(
	struct fe_irgen *gen)
{
	ZC_UNUSED_PARAMETER(gen);

	ZC_STUB();
}

/* Generates a compound statement. */
ZC_STUB_STATIC static int
gen_compound(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates the initialization of one local declaration. */
ZC_STUB_STATIC static int
gen_local_declaration(
	struct fe_irgen *gen,
	const struct fe_local_decl *decl)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(decl);

	ZC_STUB();
	return 0;
}

/* Generates a return statement. */
ZC_STUB_STATIC static int
gen_return(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates an if statement. */
ZC_STUB_STATIC static int
gen_if(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a while statement. */
ZC_STUB_STATIC static int
gen_while(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a do statement. */
ZC_STUB_STATIC static int
gen_do(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a for statement. */
ZC_STUB_STATIC static int
gen_for(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a switch statement with its case table. */
ZC_STUB_STATIC static int
gen_switch(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a case or default label. */
ZC_STUB_STATIC static int
gen_case(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a goto. */
ZC_STUB_STATIC static int
gen_goto(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates a labeled statement. */
ZC_STUB_STATIC static int
gen_label(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Generates break or continue. */
ZC_STUB_STATIC static int
gen_break_continue(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}

/* Created on first mention; index kept in label->label_block. */
ZC_STUB_STATIC static struct ir_block *
label_block(
	struct fe_irgen *gen,
	struct fe_symbol *label)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(label);

	ZC_STUB();
	return NULL;
}

/* Sorts a switch table's cases by value as unsigned. */
ZC_STUB_STATIC static void
sort_switch_cases(
	struct ir_switch *table)
{
	ZC_UNUSED_PARAMETER(table);

	ZC_STUB();
}

/* Generates a compound literal's object (C99) */
ZC_STUB_STATIC static int
gen_compound_literal(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates the allocation of a variable length array. */
ZC_STUB_STATIC static int
gen_vla_declaration(
	struct fe_irgen *gen,
	struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Generates the run-time size of a variably modified type. */
ZC_STUB_STATIC static int
gen_vla_sizeof(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates the stack restore at the end of a block with a variable length array. */
ZC_STUB_STATIC static void
gen_vla_scope_exit(
	struct fe_irgen *gen,
	ir_vreg saved_stack)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(saved_stack);

	ZC_STUB();
}

/* Generates an atomic load. */
ZC_STUB_STATIC static int
gen_atomic_load(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates an atomic store. */
ZC_STUB_STATIC static int
gen_atomic_store(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates an atomic compound assignment (C11 6.5.16.2) */
ZC_STUB_STATIC static int
gen_atomic_compound(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates complex arithmetic. */
ZC_STUB_STATIC static int
gen_complex_arith(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a complex equality comparison. */
ZC_STUB_STATIC static int
gen_complex_compare(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a conversion to or from a complex type. */
ZC_STUB_STATIC static int
gen_complex_convert(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates the address of __func__'s array. */
ZC_STUB_STATIC static int
gen_func_name(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(expr);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Generates a for statement with a declaration (C99) */
ZC_STUB_STATIC static int
gen_for_decl(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ZC_UNUSED_PARAMETER(gen);
	ZC_UNUSED_PARAMETER(stmt);

	ZC_STUB();
	return 0;
}
