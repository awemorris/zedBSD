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

static int is_const_object(const struct fe_type *type);
static int image_is_zero(const struct zc_buf *image);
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
 * Returns the module symbol of an object or function, creating it on first use.
 *
 * Every declaration of an identifier with linkage names one entity, so they
 * share one module symbol, named as the identifier is.  A static object of a
 * block has no linkage and a name that may repeat in other blocks, so it gets
 * a name with a number (name.N) that no identifier can have.  The attributes
 * the declarations gave, such as weak, visibility and section, are copied to
 * the module symbol each time, because a later declaration may add one.
 */
uint32_t
fe_irgen_symbol(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol)
{
	struct fe_symbol *entity;
	struct ir_symbol *target;
	struct zc_buf name;
	enum ir_symbol_kind kind;
	uint32_t number;

	/* The entity of the identifier owns the module symbol. */
	entity = symbol->entity;
	if (entity == NULL)
		entity = symbol;

	/* An entity that was met before keeps its module symbol. */
	if (entity->ir_symbol != 0) {
		number = entity->ir_symbol - 1;
		symbol->ir_symbol = entity->ir_symbol;
	} else {
		/* A function and an object are different kinds of symbol. */
		kind = IR_SYM_OBJECT;
		if (entity->kind == FE_SYM_FUNCTION)
			kind = IR_SYM_FUNCTION;

		/* A static object of a block gets a name of its own; every other name is the identifier. */
		zc_buf_init(&name);
		if (entity->linkage == FE_LINK_NONE) {
			zc_buf_printf(&name, "%s.%lu", entity->name, ctx->static_count);
			ctx->static_count++;
		} else {
			zc_buf_puts(&name, entity->name);
			zc_buf_putc(&name, 0);
		}

		/* Makes the symbol and remembers its number in the entity and in the declaration that asked. */
		number = ir_symbol_get(ctx->module, (const char *)name.data, kind);
		zc_buf_free(&name);
		entity->ir_symbol = number + 1;
		symbol->ir_symbol = number + 1;
	}

	/* Copies what the declarations say about linkage and placement. */
	target = ir_symbol_at(ctx->module, number);
	target->linkage = IR_LINK_INTERNAL;
	if (entity->linkage == FE_LINK_EXTERNAL)
		target->linkage = IR_LINK_EXTERNAL;

	target->weak = entity->attrs.weak;
	target->keep = entity->attrs.used;
	target->thread_local = entity->is_thread_local;
	target->section = entity->attrs.section;
	if (entity->attrs.has_visibility != 0)
		target->visibility = entity->attrs.visibility;

	/* Succeeded: the number of the module symbol. */
	return number;
}

/*
 * Returns the module symbol of a string literal, creating its object on first use.
 *
 * The object is internal, read only, named .str.N in the order the literals
 * are first needed, and holds the elements the literal has, with the
 * terminating zero.  A literal is not shared with another of the same text
 * (C90 6.1.4 allows it either way).
 */
uint32_t
fe_irgen_string(
	struct fe_ctx *ctx,
	struct fe_string *string)
{
	struct ir_symbol *target;
	struct ir_data *data;
	struct zc_buf name;
	uint64_t size;
	uint32_t number;

	/* A literal that was met before keeps its object. */
	if (string->ir_symbol != 0)
		return string->ir_symbol - 1;

	/* Makes the next name of the series. */
	zc_buf_init(&name);
	zc_buf_printf(&name, ".str.%lu", ctx->string_count);
	ctx->string_count++;
	number = ir_symbol_get(ctx->module, (const char *)name.data, IR_SYM_OBJECT);
	zc_buf_free(&name);

	/* Defines the object with the bytes of the elements. */
	size = (uint64_t)string->element_count * string->element_size;
	data = ir_data_new(ctx->module, number, size, string->element_size);
	zc_buf_append(&data->bytes, string->bytes, (size_t)size);

	/* Nothing outside this unit can name it, and nothing may write it. */
	target = ir_symbol_at(ctx->module, number);
	target->linkage = IR_LINK_INTERNAL;
	target->read_only = 1;
	target->string_literal = 1;
	target->discardable = 0;
	string->ir_symbol = number + 1;

	/* Succeeded: the number of the module symbol. */
	return number;
}

/*
 * Defines a static object: its module symbol, size, alignment and initial bytes.
 *
 * With no initializer the object is zero, which the data records as an empty
 * image.  The alignment is the type's, raised by an alignment attribute and,
 * on x86_64, to 16 for an array of 16 bytes or more, as the psABI asks of an
 * array variable.  The object is read only when its type is const and no
 * pointer in it needs a relocation.  Returns 0, or -1 after a diagnostic.
 */
int
fe_irgen_object(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_init *init)
{
	struct fe_symbol *entity;
	struct ir_symbol *target;
	struct ir_data *data;
	const struct fe_type *type;
	uint64_t size;
	unsigned long errors_before;
	unsigned align;
	uint32_t number;
	int is_const;
	int is_read_only;
	int is_zero;
	int status;

	entity = symbol->entity;
	if (entity == NULL)
		entity = symbol;

	/* The type is the declared one, or the one the initializer completed. */
	type = entity->type;
	if (init != NULL)
		type = init->type;

	/* The size must be known, which reports an incomplete type. */
	errors_before = ctx->diag->error_count;
	size = fe_type_size(ctx, type, &entity->loc);
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* The strictest alignment any rule asks for. */
	align = fe_type_align(ctx, type);
	if (entity->alignas > align)
		align = entity->alignas;

	if (entity->attrs.aligned > align)
		align = entity->attrs.aligned;

	if (ctx->target->arch == ZC_ARCH_X86_64 &&
	    type->kind == FE_TY_ARRAY &&
	    size >= 16 &&
	    align < 16)
		align = 16;

	/* Makes the module symbol and defines it as an object; a second definition was reported by the declaration. */
	number = fe_irgen_symbol(ctx, symbol);
	target = ir_symbol_at(ctx->module, number);
	if (target->defined != 0) {
		/* The declaration has already said so; there is nothing more to define. */
		return -1;
	}

	data = ir_data_new(ctx->module, number, size, align);

	/* Writes the initial bytes and the pointers in them; no initializer leaves the object zero. */
	if (init != NULL) {
		status = fe_init_static(ctx, init, data);
		if (status != 0)
			return -1;
	}

	/* A const object with no pointer to relocate lives in read-only data. */
	is_const = is_const_object(type);
	is_read_only = 0;
	if (data->relocs.count == 0 && is_const != 0)
		is_read_only = 1;

	target->read_only = is_read_only;

	/* A writable object whose image is all zeros is stored as no image, which is what zero-filled data is. */
	is_zero = image_is_zero(&data->bytes);
	if (is_zero != 0 && data->relocs.count == 0 && is_const == 0)
		zc_buf_reset(&data->bytes);

	/* A definition is always emitted, even if the runtime list named the symbol as discardable. */
	target->discardable = 0;

	/* Succeeded: the object is defined. */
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

/* Tells whether an object of type may not be written: it is const, or an array of const elements. */
static int
is_const_object(
	const struct fe_type *type)
{
	/* An array is as const as its element. */
	if (type->kind == FE_TY_ARRAY)
		return is_const_object(type->base);

	/* Any other type says it itself. */
	if ((type->quals & FE_QUAL_CONST) != 0)
		return 1;

	/* Nothing makes it const. */
	return 0;
}

/* Tells whether every byte of an object's image is zero: 1 or 0. */
static int
image_is_zero(
	const struct zc_buf *image)
{
	size_t index;

	/* One byte that is not zero decides. */
	for (index = 0; index < image->length; index++) {
		if (image->data[index] != 0)
			return 0;
	}

	/* Every byte is zero. */
	return 1;
}
