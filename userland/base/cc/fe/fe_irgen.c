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
#include "fe/fe_omp.h"

/* The most alignment a frame slot has where the back end does not round: the stack pointer is kept a multiple of 16 bytes on every target. */
#define FRAME_SLOT_ALIGN_LIMIT		16U

/* A range case LOW ... HIGH (GNU) of at most this many values takes a switch table row for each; a longer one is tested by a comparison before the switch. */
#define SWITCH_RANGE_ROWS_MAX		256U

/* Ranges take table rows only while the table stays within this, so that its sorting stays cheap. */
#define SWITCH_ROWS_MAX			1024U

/*
 * The block the goto * statements of a function jump through when the same
 * variable length arrays are in scope at them: it switches on the number of
 * the label, so the switch is made once and not at every goto *.
 */
struct fe_goto_dispatch {
	unsigned vla_depth;		/* vla_saves.count at the jumps */
	ir_vreg vla_saved;		/* the innermost entry of vla_saves at the jumps; not used when vla_depth is 0 */
	ir_vreg target;			/* the address a jump goes to, written before it branches to block */
	struct ir_block *block;		/* starts with the switch */
};

static int is_const_object(const struct fe_type *type);
static int image_is_zero(const struct zc_buf *image);
static void set_none(struct fe_value *value);
static int irgen_expr_nested(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int irgen_stmt_nested(struct fe_irgen *gen, const struct fe_stmt *stmt);
static void set_scalar(struct fe_value *value, enum ir_type type, struct ir_operand operand);
static void set_address(struct fe_value *value, struct ir_operand operand, enum ir_type type, int64_t offset, unsigned align, int is_volatile);
static unsigned reduce_align(unsigned align, int64_t offset);
static unsigned copy_align(unsigned type_align, unsigned first, unsigned second);
static unsigned frame_slot_align(const struct fe_irgen *gen, unsigned align);
static void set_parameter_slot_align(struct fe_irgen *gen, uint32_t slot, unsigned align);
static int type_is_volatile(const struct fe_type *type);
static int lvalue_is_volatile(const struct fe_expr *expr);
static int member_is_volatile(const struct fe_expr *expr, const struct fe_type *record_type);
static int is_float_type(const struct fe_type *type);
static enum ir_ext ext_of(struct fe_ctx *ctx, const struct fe_type *type);
static enum zc_fp_format format_of(struct fe_ctx *ctx, const struct fe_type *type);
static struct ir_operand immediate(enum ir_type type, uint64_t bits);
static struct ir_block *current_block(struct fe_irgen *gen);
static struct ir_block *new_block(struct fe_irgen *gen);
static void start_block(struct fe_irgen *gen, struct ir_block *block);
static ir_vreg new_vreg(struct fe_irgen *gen, enum ir_type type);
static struct ir_inst *emit(struct fe_irgen *gen, enum ir_op op, enum ir_type type);
static void emit_copy_to(struct fe_irgen *gen, ir_vreg target, enum ir_type type, struct ir_operand value);
static ir_vreg emit_const(struct fe_irgen *gen, enum ir_type type, uint64_t low, uint64_t high);
static ir_vreg emit_load(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type);
static void emit_store(struct fe_irgen *gen, const struct fe_value *address, enum ir_type type, struct ir_operand value);
static enum ir_type address_ir_type(const struct fe_irgen *gen);
static enum ir_type unit_ir_type(unsigned size);
static struct ir_operand memory_address(struct fe_irgen *gen, struct ir_operand base, int64_t offset);
static struct ir_operand address_operand(struct fe_irgen *gen, const struct fe_value *address);
static struct ir_operand emit_slot_address(struct fe_irgen *gen, uint32_t slot);
static struct ir_operand emit_global_address(struct fe_irgen *gen, uint32_t symbol, int64_t offset);
static struct ir_operand emit_unary_op(struct fe_irgen *gen, enum ir_op op, enum ir_type type, struct ir_operand operand);
static struct ir_operand emit_binary(struct fe_irgen *gen, enum ir_op op, enum ir_type type, struct ir_operand left, struct ir_operand right);
static struct ir_operand emit_compare(struct fe_irgen *gen, enum ir_op op, enum ir_cond cond, enum ir_type type, struct ir_operand left, struct ir_operand right);
static struct ir_operand emit_convert(struct fe_irgen *gen, enum ir_op op, enum ir_type to, enum ir_type from, struct ir_operand operand);
static struct ir_operand float_constant(struct fe_irgen *gen, const struct fe_type *type, const struct zc_fp *fp);
static struct ir_operand float_one(struct fe_irgen *gen, const struct fe_type *type);
static struct ir_operand convert_operand(struct fe_irgen *gen, struct ir_operand operand, const struct fe_type *from, const struct fe_type *to);
static struct ir_operand wide_constant(struct fe_irgen *gen, uint64_t value, unsigned from_width, int from_signed);
static struct ir_operand truth_operand(struct fe_irgen *gen, struct ir_operand operand, const struct fe_type *type);
static const struct fe_type *enum_base_type(const struct fe_type *type);
static struct ir_operand arithmetic_operation(struct fe_irgen *gen, enum fe_punct op, const struct fe_type *type, struct ir_operand left, struct ir_operand right);
static uint64_t pointee_size(struct fe_irgen *gen, const struct fe_type *pointer_type);
static struct ir_operand scale_index(struct fe_irgen *gen, struct ir_operand index, const struct fe_type *index_type, uint64_t size);
static struct ir_operand read_lvalue(struct fe_irgen *gen, const struct fe_value *lvalue);
static struct ir_operand write_lvalue(struct fe_irgen *gen, const struct fe_value *lvalue, struct ir_operand operand);
static uint32_t local_slot(struct fe_irgen *gen, struct fe_symbol *symbol);
static uint32_t open_scope(struct fe_irgen *gen);
static uint32_t temporary_slot(struct fe_irgen *gen, uint64_t size, unsigned align);
static void copy_aggregate(struct fe_irgen *gen, struct ir_operand destination, struct ir_operand source, uint64_t size, unsigned align, int is_volatile);
static int gen_ident(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_constant(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_string(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_convert(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_function_value(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_unary(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_binary(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_pointer_arith(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static enum ir_cond compare_condition(enum fe_punct op, int is_float, int is_signed);
static int gen_compare(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_logical(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_conditional(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_assign(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_compound_assign(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_incdec(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_member(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_call(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int list_address(struct fe_irgen *gen, const struct fe_expr *list, struct ir_operand *address);
static int gen_va(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static struct ir_operand convert_unit(struct fe_irgen *gen, enum ir_type to, enum ir_type from, int is_signed, struct ir_operand operand);
static unsigned piece_size(unsigned count);
static ir_vreg unit_load(struct fe_irgen *gen, const struct fe_value *field);
static void unit_store(struct fe_irgen *gen, const struct fe_value *field, struct ir_operand value);
static ir_vreg bitfield_read(struct fe_irgen *gen, const struct fe_value *field);
static ir_vreg bitfield_write(struct fe_irgen *gen, const struct fe_value *field, struct ir_operand value);
static int gen_expression_statement(struct fe_irgen *gen, const struct fe_expr *expr);
static int gen_full_expression(struct fe_irgen *gen, const struct fe_expr *expr);
static int is_copied_type(const struct fe_type *type);
static int gen_operand_value(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_asm(struct fe_irgen *gen, const struct fe_asm *inline_asm);
static int gen_function_entry(struct fe_irgen *gen);
static void gen_function_exit(struct fe_irgen *gen);
static int gen_compound(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_local_declaration(struct fe_irgen *gen, const struct fe_local_decl *decl);
static int gen_initialization(struct fe_irgen *gen, struct fe_symbol *symbol, const struct fe_init *init);
static int gen_return(struct fe_irgen *gen, const struct fe_stmt *stmt);
static ir_vreg convert_scalar(struct fe_irgen *gen, struct ir_operand value, const struct fe_type *from, const struct fe_type *to);
static void branch_to(struct fe_irgen *gen, struct ir_block *target);
static void enter_jump_scope(struct fe_irgen *gen, struct ir_block *leave_block, struct ir_block *continue_block);
static void leave_jump_scope(struct fe_irgen *gen, int has_continue);
static int gen_if(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_while(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_do(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_for(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_switch(struct fe_irgen *gen, const struct fe_stmt *stmt);
static unsigned case_rows(const struct fe_case *entry, unsigned width, unsigned rows_used);
static void gen_range_test(struct fe_irgen *gen, enum ir_type type, struct ir_operand control, const struct fe_case *entry, struct ir_block *case_block);
static int gen_case(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_goto(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int gen_computed_goto(struct fe_irgen *gen, const struct fe_stmt *stmt);
static int check_goto_labels(const struct fe_irgen *gen);
static struct fe_goto_dispatch *find_goto_dispatch(struct fe_irgen *gen);
static int gen_label_address(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_label(struct fe_irgen *gen, const struct fe_stmt *stmt);
static void enter_label(struct fe_irgen *gen, struct fe_symbol *label);
static int gen_break_continue(struct fe_irgen *gen, const struct fe_stmt *stmt);
static struct ir_block *label_block(struct fe_irgen *gen, struct fe_symbol *label);
static void sort_switch_cases(struct ir_switch *table);
static int gen_compound_literal(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_vla_declaration(struct fe_irgen *gen, struct fe_symbol *symbol, int is_zeroed);
static void gen_zero_bytes(struct fe_irgen *gen, struct ir_operand base, struct ir_operand size);
static int gen_vla_sizeof(struct fe_irgen *gen, const struct fe_type *type, struct fe_value *value);
static void gen_vla_scope_exit(struct fe_irgen *gen, ir_vreg saved_stack);
static int gen_vla_evaluate(struct fe_irgen *gen, const struct fe_type *type, const struct fe_symbol *owner, int with_borrowed);
static int gen_parameter_typeof(struct fe_irgen *gen, unsigned index);
static int vla_type_size(struct fe_irgen *gen, const struct fe_type *type, const struct fe_symbol *owner, int evaluate, int with_borrowed, struct ir_operand *size);
static int vla_node_size(struct fe_irgen *gen, const struct fe_type *node, const struct fe_symbol *owner, int evaluate, int with_borrowed, struct ir_operand *size);
static int vla_read_size(struct fe_irgen *gen, const struct fe_type *node, struct ir_operand *size);
static const struct fe_type *vla_find_owned_node(const struct fe_type *type, const struct fe_type *node);
static int type_is_vla_array(const struct fe_type *type);
static unsigned vla_element_align(struct fe_irgen *gen, const struct fe_type *type);
static unsigned vla_object_align(struct fe_irgen *gen, const struct fe_symbol *symbol);
static int vla_pointee_size(struct fe_irgen *gen, const struct fe_type *pointer_type, struct ir_operand *size);
static struct ir_operand scale_index_by(struct fe_irgen *gen, struct ir_operand index, const struct fe_type *index_type, struct ir_operand size);
static int gen_sizeof_vla(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static void gen_vla_restore_to(struct fe_irgen *gen, unsigned depth);
static const struct fe_type *atomic_type_of(const struct fe_type *type);
static const struct fe_type *lvalue_atomic_type(const struct fe_expr *expr);
static struct ir_call *atomic_call_new(struct fe_irgen *gen, const char *name, unsigned arg_count);
static void atomic_call_arg(struct ir_call *call, unsigned index, struct ir_operand value, enum ir_type type, enum ir_ext ext);
static struct ir_operand atomic_call_emit(struct fe_irgen *gen, struct ir_call *call, int returns_bool);
static void atomic_slot_store(struct fe_irgen *gen, struct ir_operand address, unsigned align, enum ir_type type, struct ir_operand value);
static struct ir_operand atomic_slot_load(struct fe_irgen *gen, struct ir_operand address, unsigned align, enum ir_type type);
static int gen_atomic_load(struct fe_irgen *gen, const struct fe_value *address, const struct fe_type *atomic_type, struct fe_value *value);
static int gen_atomic_store(struct fe_irgen *gen, const struct fe_value *address, const struct fe_type *atomic_type, const struct fe_value *source);
static int atomic_rmw_operation(enum fe_punct punct, enum ir_rmw_op *rmw, enum ir_op *op);
static struct ir_operand atomic_step_value(struct fe_irgen *gen, const struct fe_type *type, int is_increment, struct ir_operand old);
static int gen_atomic_compound(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_complex_part(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_complex_arith(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_complex_compare(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_complex_convert(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_complex_compound(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static const struct fe_type *complex_part_of(struct fe_irgen *gen, const struct fe_type *type);
static struct ir_operand float_zero(struct fe_irgen *gen, const struct fe_type *type);
static void complex_load(struct fe_irgen *gen, const struct fe_value *address, const struct fe_type *type, struct ir_operand *real, struct ir_operand *imag);
static void complex_store(struct fe_irgen *gen, const struct fe_value *address, const struct fe_type *type, struct ir_operand real, struct ir_operand imag);
static void complex_temporary(struct fe_irgen *gen, const struct fe_type *type, struct fe_value *address);
static int complex_operand(struct fe_irgen *gen, const struct fe_expr *expr, struct ir_operand *real, struct ir_operand *imag);
static void complex_operation(struct fe_irgen *gen, enum fe_punct op, const struct fe_type *part, int left_complex, int right_complex, struct ir_operand a, struct ir_operand b, struct ir_operand c, struct ir_operand d, struct ir_operand *real, struct ir_operand *imag);
static struct ir_operand complex_truth(struct fe_irgen *gen, const struct fe_type *part, struct ir_operand real, struct ir_operand imag);
static struct ir_operand complex_to_scalar(struct fe_irgen *gen, const struct fe_type *part, struct ir_operand real, struct ir_operand imag, const struct fe_type *target);
static int gen_func_name(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_statement_expression(struct fe_irgen *gen, const struct fe_expr *expr, struct fe_value *value);
static int gen_for_decl(struct fe_irgen *gen, const struct fe_stmt *stmt);
static ir_vreg bitint_normalize(struct fe_irgen *gen, ir_vreg value, const struct fe_type *type);
static struct ir_operand bitint_normalize_operand(struct fe_irgen *gen, struct ir_operand operand, const struct fe_type *type);
static struct ir_operand read_object(struct fe_irgen *gen, const struct fe_value *lvalue, const struct fe_type *type);

/*
 * Returns the module symbol of an object or function, creating it on first use.
 *
 * Every declaration of an identifier with linkage names one entity, so they
 * share one module symbol, named as the identifier is.  A static object of a
 * block has no linkage and a name that may repeat in other blocks, so it gets
 * a name with a number (name.N) that no identifier can have.  The attributes
 * the declarations gave, such as weak, visibility and section, are copied to
 * the module symbol each time, because a later declaration may add one.  An
 * identifier whose declaration carries an asm label is named by the label's
 * text instead.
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

		/* A static object of a block gets a name of its own; an identifier with an asm label is named by the label; every other name is the identifier. */
		zc_buf_init(&name);
		if (entity->asm_name != NULL) {
			zc_buf_puts(&name, entity->asm_name);
			zc_buf_putc(&name, 0);
		} else if (entity->linkage == FE_LINK_NONE) {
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
	target->retain = entity->attrs.retain;
	target->thread_local = entity->is_thread_local;
	target->section = entity->attrs.section;
	if (entity->attrs.has_visibility != 0)
		target->visibility = entity->attrs.visibility;

	/* A function keeps the largest alignment its declarations ask for; an object has the one its definition gave it. */
	if (entity->kind == FE_SYM_FUNCTION && entity->attrs.aligned > target->align)
		target->align = entity->attrs.aligned;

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
 * image.  The alignment is the type's preferred one (on i386, 8 for double,
 * long long and their arrays and complex types, as GCC places them), raised
 * by an alignment attribute and, on x86_64, to 16 for an array of 16 bytes or
 * more, as the psABI asks of an array variable.  The object is read only when its type is const; emission
 * chooses the section of a const object that holds pointers.  Returns 0, or -1 after a diagnostic.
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

	/* The strictest alignment any rule asks for, from the preferred one of the type (8 for double and long long on i386, which __alignof__ reports). */
	align = fe_type_preferred_align(ctx, type);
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

	/*
	 * A const object lives in read-only data.  When it holds pointers to
	 * relocate, the section that emission chooses lets the dynamic linker
	 * write them first.
	 */
	is_const = is_const_object(type);
	is_read_only = 0;
	if (is_const != 0)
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
 * Generates the IR of a whole function: 0, or -1 after a diagnostic.
 *
 * The parameters are stored into frame slots, the body is generated
 * statement by statement, and a body that can fall off its end gets the
 * return the language implies.
 */
int
fe_irgen_function(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	struct fe_function *function)
{
	struct fe_irgen gen;
	const struct fe_type *return_type;
	const struct fe_func_info *info;
	const struct ir_agg *return_agg;
	const struct fe_symbol *entity;
	enum ir_type ir_return;
	struct ir_block *entry;
	uint32_t number;
	unsigned long errors_before;
	int variadic;
	int status;
	int failed;

	/* The state of the function being generated starts empty. */
	memset(&gen, 0, sizeof(gen));
	gen.ctx = ctx;
	gen.module = ctx->module;
	gen.function = function;
	zc_vec_init(&gen.break_blocks, sizeof(struct ir_block *));
	zc_vec_init(&gen.continue_blocks, sizeof(struct ir_block *));
	zc_vec_init(&gen.vla_saves, sizeof(ir_vreg));
	zc_vec_init(&gen.break_vla_depths, sizeof(unsigned));
	zc_vec_init(&gen.continue_vla_depths, sizeof(unsigned));
	zc_vec_init(&gen.goto_dispatches, sizeof(struct fe_goto_dispatch));
	errors_before = ctx->diag->error_count;

	/* The signature: what the function returns and whether it takes a variable list. */
	return_type = function->type->base;
	info = function->type->func;
	variadic = 0;
	if (info != NULL && info->variadic != 0)
		variadic = 1;

	ir_return = fe_type_ir(ctx, return_type);
	return_agg = NULL;
	if (ir_return == IR_BLK)
		return_agg = fe_type_agg(ctx, return_type);

	/* The module symbol gets its body, and the return value its extension rule. */
	number = fe_irgen_symbol(ctx, symbol);
	gen.func = ir_func_new(ctx->module, number, ir_return, return_agg, variadic);
	gen.func->ret_ext = ext_of(ctx, return_type);
	gen.func->calls_alloca = function->calls_alloca;
	gen.func->calls_returns_twice = function->calls_returns_twice;
	if (FE_FUNC_IS_MS(info))
		gen.func->call_conv = IR_CC_MS_X64;
	if (FE_FUNC_REGPARM(info) != 0 && variadic == 0)
		gen.func->call_conv = (enum ir_call_conv)(IR_CC_REGPARM1 + FE_FUNC_REGPARM(info) - 1U);

	/* The inlining attributes may sit on any declaration of the function; noinline wins over always_inline, and inline asks for a larger size. */
	entity = symbol->entity;
	if (entity == NULL)
		entity = symbol;

	gen.func->inline_mode = IR_INLINE_DEFAULT;
	if (symbol->is_inline != 0 || entity->is_inline != 0)
		gen.func->inline_mode = IR_INLINE_HINT;

	if (function->symbol != NULL && function->symbol->is_inline != 0)
		gen.func->inline_mode = IR_INLINE_HINT;

	if (symbol->attrs.always_inline != 0 || entity->attrs.always_inline != 0)
		gen.func->inline_mode = IR_INLINE_ALWAYS;

	if (symbol->attrs.noinline != 0 || entity->attrs.noinline != 0)
		gen.func->inline_mode = IR_INLINE_NEVER;

	/* The entry block takes the parameters and then the body. */
	ir_builder_init(&gen.builder, ctx->module, gen.func);
	entry = ir_block_new(gen.func);
	ir_builder_set_block(&gen.builder, entry);

	failed = 0;
	status = gen_function_entry(&gen);
	if (status != 0)
		failed = 1;

	/* Generates the body. */
	if (failed == 0 && function->body != NULL) {
		status = fe_irgen_stmt(&gen, function->body);
		if (status != 0)
			failed = 1;
	}

	/* A body that reaches its end returns the value the language implies. */
	if (failed == 0 && gen.builder.block != NULL)
		gen_function_exit(&gen);

	/* A goto * can only reach labels that were generated. */
	if (failed == 0) {
		status = check_goto_labels(&gen);
		if (status != 0)
			failed = 1;
	}

	zc_vec_free(&gen.break_blocks);
	zc_vec_free(&gen.continue_blocks);
	zc_vec_free(&gen.vla_saves);
	zc_vec_free(&gen.break_vla_depths);
	zc_vec_free(&gen.continue_vla_depths);
	zc_vec_free(&gen.goto_dispatches);

	/* Reports a diagnostic raised while generating as a failure. */
	if (ctx->diag->error_count != errors_before)
		failed = 1;

	if (failed != 0)
		return -1;

	/* Succeeded: the function has its body. */
	return 0;
}

/*
 * Generates an expression as it is written (see irgen_expr_nested), within
 * FE_IRGEN_DEPTH_MAX levels of recursion: 0, or -1 after a diagnostic.
 */
int
fe_irgen_expr(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	int status;

	/* Past the limit the function is not generated. */
	if (gen->ctx->nesting >= FE_IRGEN_DEPTH_MAX) {
		set_none(value);
		zc_error(gen->ctx->diag, &expr->loc, "expression is nested too deeply to generate code (the limit is %u levels)", (unsigned)FE_IRGEN_DEPTH_MAX);
		return -1;
	}

	gen->ctx->nesting++;
	status = irgen_expr_nested(gen, expr, value);
	gen->ctx->nesting--;
	return status;
}

/*
 * Generates an expression as it is written: an lvalue stays an address.
 *
 * Constants, arithmetic and calls give a scalar value, an object or a
 * member gives the address of its storage, a bit-field gives the address of
 * its unit with the bits, a structure value gives the address of its copy,
 * and a void expression gives nothing.
 */
static int
irgen_expr_nested(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	int status;

	/* The instructions made for the node carry its place in the source. */
	gen->builder.loc = expr->loc;
	set_none(value);

	/* Chooses the generator by the kind of node. */
	switch (expr->kind) {
	case FE_E_INT:
	case FE_E_FLOAT:
	case FE_E_NULLPTR:
		status = gen_constant(gen, expr, value);
		break;

	case FE_E_STRING:
		status = gen_string(gen, expr, value);
		break;

	case FE_E_IDENT:
		status = gen_ident(gen, expr, value);
		break;

	case FE_E_CALL:
		status = gen_call(gen, expr, value);
		break;

	case FE_E_MEMBER:
	case FE_E_ARROW:
		status = gen_member(gen, expr, value);
		break;

	case FE_E_REAL:
	case FE_E_IMAG:
		status = gen_complex_part(gen, expr, value);
		break;

	case FE_E_POST_INC:
	case FE_E_POST_DEC:
	case FE_E_PRE_INC:
	case FE_E_PRE_DEC:
		status = gen_incdec(gen, expr, value);
		break;

	case FE_E_ADDR:
	case FE_E_DEREF:
	case FE_E_POS:
	case FE_E_NEG:
	case FE_E_BITNOT:
	case FE_E_NOT:
		status = gen_unary(gen, expr, value);
		break;

	case FE_E_CAST:
	case FE_E_CONVERT:
		status = gen_convert(gen, expr, value);
		break;

	case FE_E_BINARY:
		/* The operator decides between arithmetic, pointer arithmetic and comparison. */
		switch (expr->op) {
		case FE_P_LT:
		case FE_P_GT:
		case FE_P_LE:
		case FE_P_GE:
		case FE_P_EQ:
		case FE_P_NE:
			status = gen_compare(gen, expr, value);
			break;

		case FE_P_PLUS:
		case FE_P_MINUS:
			if (expr->left->type->kind == FE_TY_POINTER || expr->right->type->kind == FE_TY_POINTER)
				status = gen_pointer_arith(gen, expr, value);
			else
				status = gen_binary(gen, expr, value);

			break;

		default:
			status = gen_binary(gen, expr, value);
			break;
		}

		break;

	case FE_E_ANDAND:
	case FE_E_OROR:
		status = gen_logical(gen, expr, value);
		break;

	case FE_E_COND:
		status = gen_conditional(gen, expr, value);
		break;

	case FE_E_ASSIGN:
		status = gen_assign(gen, expr, value);
		break;

	case FE_E_COMPOUND:
		status = gen_compound_assign(gen, expr, value);
		break;

	case FE_E_COMMA:
		/* The left value is only evaluated, and read when it is a volatile or atomic object; the right one is the value of the pair, read as a value, which is an atomic read for an atomic object. */
		status = gen_expression_statement(gen, expr->left);
		if (status == 0)
			status = gen_operand_value(gen, expr->right, value);

		break;

	case FE_E_VA_START:
	case FE_E_VA_ARG:
	case FE_E_VA_END:
	case FE_E_VA_COPY:
		status = gen_va(gen, expr, value);
		break;

	case FE_E_BUILTIN_CALL:
		status = fe_builtin_irgen(gen, expr, value);
		break;

	case FE_E_COMPOUND_LITERAL:
		status = gen_compound_literal(gen, expr, value);
		break;

	case FE_E_FUNC_NAME:
		status = gen_func_name(gen, expr, value);
		break;

	case FE_E_SIZEOF_VLA:
		status = gen_sizeof_vla(gen, expr, value);
		break;

	case FE_E_STMT_EXPR:
		status = gen_statement_expression(gen, expr, value);
		break;

	case FE_E_LABEL_ADDR:
		status = gen_label_address(gen, expr, value);
		break;

	default:
		/* The typing folded sizeof, offsetof and the rest into constants, and rewrote a subscript as a dereference. */
		zc_internal_error(__FILE__, __LINE__, "an expression node the code generator does not know");
		status = -1;
		break;
	}

	/* Reports whether the node was generated. */
	if (status != 0)
		return -1;

	/* Succeeded: the value of the expression. */
	return 0;
}

/*
 * Generates an expression for its value: an lvalue is read.
 *
 * A scalar object or bit-field is loaded; an aggregate stays the address of
 * its storage, because an aggregate is only ever copied or addressed.
 */
int
fe_irgen_rvalue(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value object;
	struct ir_operand loaded;
	const struct fe_type *atomic_type;
	enum ir_type type;
	int status;

	/* Generates the expression as written. */
	status = fe_irgen_expr(gen, expr, value);
	if (status != 0)
		return -1;

	/* An atomic object is read by an atomic operation, an aggregate too. */
	atomic_type = NULL;
	if (value->kind == FE_VALUE_ADDRESS)
		atomic_type = lvalue_atomic_type(expr);

	if (atomic_type != NULL) {
		object = *value;
		status = gen_atomic_load(gen, &object, atomic_type, value);
		return status;
	}

	/* A scalar object is read from its address. */
	if (value->kind == FE_VALUE_ADDRESS && value->type != IR_BLK) {
		type = value->type;
		loaded = read_object(gen, value, expr->type);
		set_scalar(value, type, loaded);
	} else if (value->kind == FE_VALUE_BITFIELD) {
		/* A bit-field is cut out of its unit. */
		type = value->type;
		loaded = read_lvalue(gen, value);
		set_scalar(value, type, loaded);
	}

	/* Succeeded: the value, a scalar or the address of an aggregate. */
	return 0;
}

/*
 * Brings a scalar to the canonical form of a bit-precise type.
 *
 * The builtins that read an object by themselves use it: what the memory of
 * the object holds outside the width of its type is unspecified.
 */
struct ir_operand
fe_irgen_bitint_canonical(
	struct fe_irgen *gen,
	struct ir_operand operand,
	const struct fe_type *type)
{
	struct ir_operand canonical;

	/* Clears or signs the bits outside the width. */
	canonical = bitint_normalize_operand(gen, operand, type);

	/* Succeeded: the value of the type. */
	return canonical;
}

/*
 * Generates a branch on the truth of a scalar expression.
 *
 * The block that is current ends with the branch.  && , || and ! branch
 * directly, so that the right operand of && and || runs only when needed, and
 * a comparison branches on its own result.
 */
int
fe_irgen_condition(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct ir_block *true_block,
	struct ir_block *false_block)
{
	struct fe_value value;
	struct ir_block *middle;
	struct ir_operand condition;
	struct ir_block *target;
	enum ir_type ir_type;
	unsigned width;
	uint64_t bits;
	int status;
	int is_comparison;
	int is_complex;

	gen->builder.loc = expr->loc;

	/* A constant decides the branch while the code is generated. */
	if (expr->kind == FE_E_INT) {
		ir_type = fe_type_ir(gen->ctx, expr->type);
		width = ir_type_size(ir_type) * 8;
		if (width > 64)
			zc_internal_error(__FILE__, __LINE__, "a 128-bit integer constant node");

		bits = zc_int_wrap(expr->int_value, width, 0);
		target = false_block;
		if (bits != 0)
			target = true_block;

		current_block(gen);
		ir_emit_br(&gen->builder, target);
		return 0;
	}

	/* && : the right operand is the second chance to be true. */
	if (expr->kind == FE_E_ANDAND) {
		middle = new_block(gen);
		status = fe_irgen_condition(gen, expr->left, middle, false_block);
		if (status != 0)
			return -1;

		start_block(gen, middle);
		status = fe_irgen_condition(gen, expr->right, true_block, false_block);
		if (status != 0)
			return -1;

		return 0;
	}

	/* || : the right operand is the second chance to be true. */
	if (expr->kind == FE_E_OROR) {
		middle = new_block(gen);
		status = fe_irgen_condition(gen, expr->left, true_block, middle);
		if (status != 0)
			return -1;

		start_block(gen, middle);
		status = fe_irgen_condition(gen, expr->right, true_block, false_block);
		if (status != 0)
			return -1;

		return 0;
	}

	/* ! swaps the two targets. */
	if (expr->kind == FE_E_NOT) {
		status = fe_irgen_condition(gen, expr->left, false_block, true_block);
		if (status != 0)
			return -1;

		return 0;
	}

	/* A comparison already makes the 0 or 1 the branch needs. */
	is_comparison = 0;
	if (expr->kind == FE_E_BINARY) {
		switch (expr->op) {
		case FE_P_LT:
		case FE_P_GT:
		case FE_P_LE:
		case FE_P_GE:
		case FE_P_EQ:
		case FE_P_NE:
			is_comparison = 1;
			break;

		default:
			break;
		}
	}

	status = fe_irgen_rvalue(gen, expr, &value);
	if (status != 0)
		return -1;

	/* Any other scalar is true when it is not zero; a complex value is held by its address. */
	condition = value.operand;
	if (is_comparison == 0) {
		is_complex = fe_type_is_complex(expr->type);
		if (is_complex != 0)
			condition = address_operand(gen, &value);

		condition = truth_operand(gen, condition, expr->type);
	}

	current_block(gen);
	ir_emit_cbr(&gen->builder, condition, true_block, false_block);

	/* Succeeded: the current block ends with the branch. */
	return 0;
}

/*
 * Generates the IR of one statement (see irgen_stmt_nested), within
 * FE_IRGEN_DEPTH_MAX levels of recursion: 0, or -1 after a diagnostic.
 */
int
fe_irgen_stmt(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	int status;

	/* Past the limit the function is not generated. */
	if (gen->ctx->nesting >= FE_IRGEN_DEPTH_MAX) {
		zc_error(gen->ctx->diag, &stmt->loc, "expression is nested too deeply to generate code (the limit is %u levels)", (unsigned)FE_IRGEN_DEPTH_MAX);
		return -1;
	}

	gen->ctx->nesting++;
	status = irgen_stmt_nested(gen, stmt);
	gen->ctx->nesting--;
	return status;
}

/*
 * Generates the IR of one statement: 0, or -1 after a diagnostic.
 *
 * The statements that do not change the flow of control are generated here;
 * the others call the generators of the control statements.
 */
static int
irgen_stmt_nested(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	unsigned index;
	int status;

	gen->builder.loc = stmt->loc;
	status = 0;

	/* Chooses the generator by the kind of statement. */
	switch (stmt->kind) {
	case FE_S_NULL:
		break;

	case FE_S_EXPR:
		if (stmt->expr != NULL)
			status = gen_full_expression(gen, stmt->expr);

		break;

	case FE_S_COMPOUND:
		status = gen_compound(gen, stmt);
		break;

	case FE_S_DECL:
		/* Each declared object is initialized in order. */
		for (index = 0;
		     index < stmt->decl_count;
		     index++) {
			status = gen_local_declaration(gen, &stmt->decls[index]);
			if (status != 0)
				break;
		}

		break;

	case FE_S_RETURN:
		status = gen_return(gen, stmt);
		break;

	case FE_S_IF:
		status = gen_if(gen, stmt);
		break;

	case FE_S_WHILE:
		status = gen_while(gen, stmt);
		break;

	case FE_S_DO:
		status = gen_do(gen, stmt);
		break;

	case FE_S_FOR:
		status = gen_for(gen, stmt);
		break;

	case FE_S_SWITCH:
		status = gen_switch(gen, stmt);
		break;

	case FE_S_CASE:
	case FE_S_DEFAULT:
		status = gen_case(gen, stmt);
		break;

	case FE_S_GOTO:
		status = gen_goto(gen, stmt);
		break;

	case FE_S_LABEL:
		status = gen_label(gen, stmt);
		break;

	case FE_S_CONTINUE:
	case FE_S_BREAK:
		status = gen_break_continue(gen, stmt);
		break;

	case FE_S_ASM:
		status = gen_asm(gen, stmt->inline_asm);
		break;

	case FE_S_OMP:
		/* An OpenMP construct reaches here only with openmp, before its translation is written. */
		zc_error(gen->ctx->diag, &stmt->loc, "OpenMP constructs are not supported yet");
		status = -1;
		break;
	}

	/* Reports whether the statement was generated. */
	if (status != 0)
		return -1;

	/* Succeeded: the statement is generated. */
	return 0;
}


/* Makes the value of a void expression. */
static void
set_none(
	struct fe_value *value)
{
	/* Nothing is held. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_NONE;
	value->type = IR_VOID;
}

/* Makes a scalar value: the operand holds it, in the IR type. */
static void
set_scalar(
	struct fe_value *value,
	enum ir_type type,
	struct ir_operand operand)
{
	/* The operand is the value itself. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_SCALAR;
	value->type = type;
	value->operand = operand;
}

/* Makes an address value: the operand plus the offset is where the object is. */
static void
set_address(
	struct fe_value *value,
	struct ir_operand operand,
	enum ir_type type,
	int64_t offset,
	unsigned align,
	int is_volatile)
{
	/* The operand is the address, not the value. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_ADDRESS;
	value->type = type;
	value->operand = operand;
	value->offset = offset;
	value->align = align;
	value->is_volatile = is_volatile;
}

/* Returns the alignment that is still known for an address moved by offset bytes. */
static unsigned
reduce_align(
	unsigned align,
	int64_t offset)
{
	uint64_t distance;

	/* An offset of zero keeps the alignment. */
	if (offset == 0 || align == 0)
		return align;

	/* The alignment can not be larger than the lowest set bit of the offset. */
	distance = (uint64_t)offset;
	if (offset < 0)
		distance = (uint64_t)(-offset);

	while (align > 1 && (distance % align) != 0)
		align = align / 2;

	/* Succeeded: the alignment that survives the move. */
	return align;
}

/*
 * Returns the alignment a copy of an aggregate may assume: the lowest of the
 * alignment of its type and the known alignments of the two objects.  An
 * object of a packed structure, or one reached through a pointer to a type of
 * lower alignment, has a known alignment below that of its type; an alignment
 * of 0 is not known and lowers nothing.
 */
static unsigned
copy_align(
	unsigned type_align,
	unsigned first,
	unsigned second)
{
	unsigned align;

	/* Starts from the type and takes each lower alignment that is known. */
	align = type_align;
	if (first != 0 && first < align)
		align = first;

	/* The second object can lower it further. */
	if (second != 0 && second < align)
		align = second;

	/* Succeeded: the alignment both objects have. */
	return align;
}

/*
 * Returns the alignment a frame slot gets for an object that asks for align.
 *
 * A declared automatic object is never aligned more than the frame holds (the
 * declaration is an error), but a parameter, an argument or a returned value
 * of an over-aligned type still needs a slot.  The x86_64 back end gives a
 * slot any alignment by rounding its address up inside a larger slot, which
 * code of other compilers that writes a returned value with aligned vector
 * stores needs; elsewhere the slot gets what the frame holds.
 */
static unsigned
frame_slot_align(
	const struct fe_irgen *gen,
	unsigned align)
{
	/* The back end rounds the address of a slot aligned to more than the frame keeps. */
	if (gen->ctx->target->arch == ZC_ARCH_X86_64)
		return align;

	/* More than the stack pointer keeps cannot be given. */
	if (align > FRAME_SLOT_ALIGN_LIMIT)
		return FRAME_SLOT_ALIGN_LIMIT;

	/* Succeeded: the alignment asked for. */
	return align;
}

/* Sets the alignment of the slot of an aggregate parameter to align, at least that of its layout, as much as a frame slot can have. */
static void
set_parameter_slot_align(
	struct fe_irgen *gen,
	uint32_t slot,
	unsigned align)
{
	struct ir_slot *frame_slot;

	/* Only a lower alignment is raised, then both are kept to what the frame holds. */
	frame_slot = ir_slot_at(gen->func, slot);
	if (frame_slot->align < align)
		frame_slot->align = align;

	frame_slot->align = frame_slot_align(gen, frame_slot->align);
}

/* Tells whether a read or write of an object of the type must not be removed or merged: 1 or 0. */
static int
type_is_volatile(
	const struct fe_type *type)
{
	/* An array is as volatile as its elements. */
	while (type->kind == FE_TY_ARRAY)
		type = type->base;

	if ((type->quals & FE_QUAL_VOLATILE) != 0)
		return 1;

	/* Nothing makes it volatile. */
	return 0;
}

/* Tells whether a member selected from record_type is volatile by its own type or by an unnamed member it is inside: 1 or 0. */
static int
member_is_volatile(
	const struct fe_expr *expr,
	const struct fe_type *record_type)
{
	unsigned quals;
	int is_volatile;

	/* The member's own type decides first. */
	is_volatile = type_is_volatile(expr->member->type);
	if (is_volatile != 0)
		return 1;

	/* The unnamed members between the record and the member give theirs. */
	if (record_type->record == NULL)
		return 0;

	quals = fe_record_member_quals(record_type->record, expr->member_name);

	/* Succeeded: whether one of them is volatile. */
	return (quals & FE_QUAL_VOLATILE) != 0;
}

/*
 * Tells whether the lvalue designates a volatile object: 1 or 0.
 *
 * The typing strips the qualifiers from the type of an lvalue that is read, so
 * the answer is found from the object itself.
 */
static int
lvalue_is_volatile(
	const struct fe_expr *expr)
{
	const struct fe_type *record_type;
	int is_volatile;

	/* Each kind of lvalue keeps its qualifiers in a different place. */
	switch (expr->kind) {
	case FE_E_IDENT:
		if (expr->symbol == NULL)
			return 0;

		is_volatile = type_is_volatile(expr->symbol->type);
		return is_volatile;

	case FE_E_STRING:
		return 0;

	case FE_E_DEREF:
		if (expr->left->type->kind != FE_TY_POINTER)
			return 0;

		is_volatile = type_is_volatile(expr->left->type->base);
		return is_volatile;

	case FE_E_ARROW:
		record_type = expr->left->type;
		if (record_type->kind == FE_TY_POINTER) {
			record_type = record_type->base;
			is_volatile = type_is_volatile(record_type);
			if (is_volatile != 0)
				return 1;
		}

		is_volatile = member_is_volatile(expr, record_type);
		return is_volatile;

	case FE_E_MEMBER:
		is_volatile = lvalue_is_volatile(expr->left);
		if (is_volatile != 0)
			return 1;

		is_volatile = member_is_volatile(expr, expr->left->type);
		return is_volatile;

	default:
		break;
	}

	/* Any other node has the type it was given. */
	is_volatile = type_is_volatile(expr->type);
	return is_volatile;
}

/* Tells whether the type is a floating type: 1 or 0. */
static int
is_float_type(
	const struct fe_type *type)
{
	/* The three floating kinds are consecutive. */
	if (type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE || type->kind == FE_TY_LDOUBLE)
		return 1;

	/* Everything else is an integer, a pointer or an aggregate. */
	return 0;
}

/*
 * Returns how a narrow integer of the type is widened by the caller.
 *
 * It follows the signedness of the C type, as the calling conventions ask:
 * an unsigned type and _Bool are zero extended, a signed one sign extended.
 */
static enum ir_ext
ext_of(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum ir_type ir_type;
	int is_integer;
	int is_signed;

	/* Only an integer narrower than 64 bits is widened. */
	is_integer = fe_type_is_integer(type);
	if (is_integer == 0)
		return IR_EXT_NONE;

	ir_type = fe_type_ir(ctx, type);
	if (ir_type != IR_I8 && ir_type != IR_I16 && ir_type != IR_I32)
		return IR_EXT_NONE;

	/* The sign of the type says which. */
	is_signed = fe_type_is_signed(ctx, type);
	if (is_signed != 0)
		return IR_EXT_SIGN;

	/* Succeeded: zero extension. */
	return IR_EXT_ZERO;
}

/* Returns the floating format of a floating type. */
static enum zc_fp_format
format_of(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	/* float and double have one format on every target; long double is the target's. */
	if (type->kind == FE_TY_FLOAT)
		return ZC_FP_BINARY32;

	if (type->kind == FE_TY_DOUBLE)
		return ZC_FP_BINARY64;

	/* Succeeded: the long double format of the target. */
	return ctx->target->long_double_format;
}

/* Makes an immediate operand holding the low bits of an integer of the type. */
static struct ir_operand
immediate(
	enum ir_type type,
	uint64_t bits)
{
	unsigned width;

	/* The bits are kept to the width of the type. */
	width = ir_type_size(type) * 8;
	if (width != 0 && width < 64)
		bits = zc_int_wrap(bits, width, 0);

	/* Succeeded: the immediate. */
	return ir_opd_imm(bits);
}

/* Returns the block the builder is filling, opening one for unreachable code after a terminator. */
static struct ir_block *
current_block(
	struct fe_irgen *gen)
{
	struct ir_block *block;

	/* The code after a jump or a return is unreachable, and goes into a block no branch enters. */
	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}

	/* Succeeded: the block that takes the next instruction. */
	return gen->builder.block;
}

/* Makes a block that no branch enters yet. */
static struct ir_block *
new_block(
	struct fe_irgen *gen)
{
	struct ir_block *block;

	/* The block is appended to the function. */
	block = ir_block_new(gen->func);

	/* Succeeded: the new block. */
	return block;
}

/* Makes the block the place the next instructions go. */
static void
start_block(
	struct fe_irgen *gen,
	struct ir_block *block)
{
	/* The previous block ended with a terminator before the switch. */
	ir_builder_set_block(&gen->builder, block);
}

/* Returns a new register of type in the current function. */
static ir_vreg
new_vreg(
	struct fe_irgen *gen,
	enum ir_type type)
{
	ir_vreg vreg;

	/* The function numbers its registers. */
	vreg = ir_vreg_new(gen->func, type);

	/* Succeeded: the register. */
	return vreg;
}

/* Appends an instruction to the current block; its result and operands are set by the caller. */
static struct ir_inst *
emit(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type type)
{
	struct ir_inst *inst;

	/* The block exists even when the code before ended in a terminator. */
	current_block(gen);
	inst = ir_emit(&gen->builder, op, type);

	/* Succeeded: the instruction, valid until the next one is added. */
	return inst;
}

/* Emits a copy that assigns a value to a register that already exists (the IR is not SSA). */
static void
emit_copy_to(
	struct fe_irgen *gen,
	ir_vreg target,
	enum ir_type type,
	struct ir_operand value)
{
	struct ir_inst *inst;

	/* The copy writes the register of the other path. */
	inst = emit(gen, IR_COPY, type);
	inst->result = target;
	inst->a[0] = value;
}

/* Emits a constant of the type and returns its register; floating bits go in low and high. */
static ir_vreg
emit_const(
	struct fe_irgen *gen,
	enum ir_type type,
	uint64_t low,
	uint64_t high)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The constant has a register of its own. */
	result = new_vreg(gen, type);
	inst = emit(gen, IR_CONST, type);
	inst->result = result;
	inst->imm_low = low;
	inst->imm_high = high;

	/* Succeeded: the register that holds the constant. */
	return result;
}

/* Emits the load of a scalar from an address value and returns its register. */
static ir_vreg
emit_load(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The loaded value has a register of its own. */
	result = new_vreg(gen, type);
	inst = emit(gen, IR_LOAD, type);
	inst->result = result;
	inst->a[0] = address->operand;
	inst->offset = address->offset;
	inst->align = address->align;

	/* A volatile object is read exactly as written. */
	if (address->is_volatile != 0)
		inst->flags |= IR_FLAG_VOLATILE;

	/* Succeeded: the register that holds the value. */
	return result;
}

/* Emits the store of a scalar to an address value. */
static void
emit_store(
	struct fe_irgen *gen,
	const struct fe_value *address,
	enum ir_type type,
	struct ir_operand value)
{
	struct ir_inst *inst;

	/* The store writes the value to the address plus the offset. */
	inst = emit(gen, IR_STORE, type);
	inst->a[0] = address->operand;
	inst->a[1] = value;
	inst->offset = address->offset;
	inst->align = address->align;

	/* A volatile object is written exactly as written. */
	if (address->is_volatile != 0)
		inst->flags |= IR_FLAG_VOLATILE;
}

/* Returns the IR type of an address: the integer type of the target's pointer. */
static enum ir_type
address_ir_type(
	const struct fe_irgen *gen)
{
	enum ir_type type;

	/* The module's target decides the width. */
	type = ir_pointer_type(gen->module);

	/* Succeeded: I32 or I64. */
	return type;
}

/* Returns the IR integer type of a bit-field's storage unit of size bytes. */
static enum ir_type
unit_ir_type(
	unsigned size)
{
	/* A storage unit is 1, 2, 4 or 8 bytes. */
	switch (size) {
	case 1:
		return IR_I8;

	case 2:
		return IR_I16;

	case 4:
		return IR_I32;

	case 8:
		return IR_I64;

	default:
		break;
	}

	/* The layout makes no other size. */
	zc_internal_error(__FILE__, __LINE__, "a bit-field storage unit of an odd size");
	return IR_I32;
}

/* Returns an operand for base plus offset, adding when the offset is not zero. */
static struct ir_operand
memory_address(
	struct fe_irgen *gen,
	struct ir_operand base,
	int64_t offset)
{
	struct ir_operand sum;

	/* No offset: the base is the address. */
	if (offset == 0)
		return base;

	/* Otherwise the sum is a register of its own. */
	sum = emit_binary(gen, IR_ADD, address_ir_type(gen), base, immediate(address_ir_type(gen), (uint64_t)offset));

	/* Succeeded: the address of the part. */
	return sum;
}

/* Returns the address an address value stands for, as an operand that can be passed or stored. */
static struct ir_operand
address_operand(
	struct fe_irgen *gen,
	const struct fe_value *address)
{
	struct ir_operand operand;

	/* The base is moved by the offset. */
	operand = memory_address(gen, address->operand, address->offset);

	/* Succeeded: the address. */
	return operand;
}

/* Emits the address of a frame slot. */
static struct ir_operand
emit_slot_address(
	struct fe_irgen *gen,
	uint32_t slot)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The address is a register of its own. */
	result = new_vreg(gen, address_ir_type(gen));
	inst = emit(gen, IR_SLOTADDR, address_ir_type(gen));
	inst->result = result;
	inst->slot = slot;

	/* Succeeded: the register that holds the address. */
	return ir_opd_vreg(result);
}

/* Emits the address of a module symbol plus an offset. */
static struct ir_operand
emit_global_address(
	struct fe_irgen *gen,
	uint32_t symbol,
	int64_t offset)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The address is a register of its own. */
	result = new_vreg(gen, address_ir_type(gen));
	inst = emit(gen, IR_GLOBALADDR, address_ir_type(gen));
	inst->result = result;
	inst->a[0] = ir_opd_global(symbol, offset);

	/* Succeeded: the register that holds the address. */
	return ir_opd_vreg(result);
}

/* Emits a unary integer or floating operation. */
static struct ir_operand
emit_unary_op(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand operand)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The result has a register of its own. */
	result = new_vreg(gen, type);
	inst = emit(gen, op, type);
	inst->result = result;
	inst->a[0] = operand;

	/* Succeeded: the register that holds the result. */
	return ir_opd_vreg(result);
}

/* Emits a binary operation of the type. */
static struct ir_operand
emit_binary(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The result has a register of its own. */
	result = new_vreg(gen, type);
	inst = emit(gen, op, type);
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: the register that holds the result. */
	return ir_opd_vreg(result);
}

/* Emits a comparison of two operands of the type; the result is an I32 of 0 or 1. */
static struct ir_operand
emit_compare(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_cond cond,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The truth value has a register of its own. */
	result = new_vreg(gen, IR_I32);
	inst = emit(gen, op, type);
	inst->result = result;
	inst->cond = cond;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: the register that holds 0 or 1. */
	return ir_opd_vreg(result);
}

/* Emits one conversion from the type from to the type to. */
static struct ir_operand
emit_convert(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type to,
	enum ir_type from,
	struct ir_operand operand)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The converted value has a register of its own. */
	result = new_vreg(gen, to);
	inst = emit(gen, op, to);
	inst->result = result;
	inst->from_type = from;
	inst->a[0] = operand;

	/* Succeeded: the register that holds the converted value. */
	return ir_opd_vreg(result);
}

/* Emits a floating constant of the type and returns its register. */
static struct ir_operand
float_constant(
	struct fe_irgen *gen,
	const struct fe_type *type,
	const struct zc_fp *fp)
{
	unsigned char bytes[16];
	enum zc_fp_format format;
	enum ir_type ir_type;
	uint64_t low;
	uint64_t high;
	ir_vreg result;
	unsigned index;

	/* The object bits of the value in the format of the type. */
	format = format_of(gen->ctx, type);
	memset(bytes, 0, sizeof(bytes));
	zc_fp_encode(fp, format, bytes);

	/* The two halves of the bits, little endian. */
	low = 0;
	high = 0;
	for (index = 0;
	     index < 8;
	     index++) {
		low |= (uint64_t)bytes[index] << (8 * index);
		high |= (uint64_t)bytes[8 + index] << (8 * index);
	}

	/* The bits beyond the size of the format are not part of the constant. */
	ir_type = fe_type_ir(gen->ctx, type);
	if (ir_type == IR_F32) {
		low = low & 0xffffffffUL;
		high = 0;
	} else if (ir_type == IR_F64) {
		high = 0;
	} else if (ir_type == IR_F80) {
		high = high & 0xffffUL;
	}

	result = emit_const(gen, ir_type, low, high);

	/* Succeeded: the register that holds the constant. */
	return ir_opd_vreg(result);
}

/*
 * Emits a floating constant of the type and returns its register.
 */
struct ir_operand
fe_irgen_float_constant(
	struct fe_irgen *gen,
	const struct fe_type *type,
	const struct zc_fp *value)
{
	struct ir_operand operand;

	/* The constant is made as the front end makes its own. */
	operand = float_constant(gen, type, value);
	return operand;
}

/* Emits the constant 1 of a floating type. */
static struct ir_operand
float_one(
	struct fe_irgen *gen,
	const struct fe_type *type)
{
	struct zc_fp one;
	enum zc_fp_format format;
	struct ir_operand operand;

	/* One is exact in every format. */
	format = format_of(gen->ctx, type);
	memset(&one, 0, sizeof(one));
	zc_fp_from_int(1, 0, format, &one);
	operand = float_constant(gen, type, &one);

	/* Succeeded: the register that holds 1. */
	return operand;
}

/*
 * Converts a scalar value from one C type to another (C90 6.2.1).
 *
 * Integers are widened by the signedness of the source, narrowed by dropping
 * bits, and a conversion to _Bool tests for zero.  Floating conversions use
 * the conversion instructions; a floating value narrower than I32 as a result
 * goes through I32.
 */
static struct ir_operand
convert_operand(
	struct fe_irgen *gen,
	struct ir_operand operand,
	const struct fe_type *from,
	const struct fe_type *to)
{
	struct ir_operand middle;
	struct ir_operand truth;
	enum ir_type from_ir;
	enum ir_type to_ir;
	enum ir_op op;
	unsigned from_width;
	unsigned to_width;
	uint64_t bits;
	int from_signed;
	int to_signed;
	int from_float;
	int to_float;
	int to_bitint;
	int from_bitint;

	/* Converting to void discards the value. */
	if (to->kind == FE_TY_VOID)
		return operand;

	/* An enumeration converts as the integer type it is compatible with, so one over _Bool tests for zero ([C23] 6.7.3.3p16). */
	from = enum_base_type(from);
	to = enum_base_type(to);

	from_ir = fe_type_ir(gen->ctx, from);
	to_ir = fe_type_ir(gen->ctx, to);
	from_float = is_float_type(from);
	to_float = is_float_type(to);
	from_signed = fe_type_is_signed(gen->ctx, from);

	/* The result of a conversion to a bit-precise type is brought to its canonical form, unless the operand is already of that very type. */
	to_bitint = fe_type_is_bitint(to);
	from_bitint = fe_type_is_bitint(from);
	if (to_bitint != 0 && from_bitint != 0 && from->kind == to->kind && from->bit_width == to->bit_width)
		to_bitint = 0;

	/* A conversion to _Bool is a test for zero (C90 has no _Bool; the extension converts as C99 does). */
	if (to->kind == FE_TY_BOOL) {
		if (from->kind == FE_TY_BOOL)
			return operand;

		truth = truth_operand(gen, operand, from);
		if (truth.kind == IR_OPD_IMM)
			return immediate(IR_I8, truth.u.imm);

		middle = emit_convert(gen, IR_TRUNC, IR_I8, IR_I32, truth);
		return middle;
	}

	/* Integer or pointer to integer or pointer. */
	if (from_float == 0 && to_float == 0) {
		from_width = ir_type_size(from_ir) * 8;
		to_width = ir_type_size(to_ir) * 8;

		/* Two types of one container differ in the value only when the target is bit-precise. */
		if (from_width == to_width) {
			if (to_bitint != 0)
				operand = bitint_normalize_operand(gen, operand, to);

			return operand;
		}

		/*
		 * A constant is converted while the code is generated.  An immediate
		 * of 128 bits stands for its 64 bits zero-extended, so a negative
		 * value of that width needs a constant instruction.
		 */
		if (operand.kind == IR_OPD_IMM) {
			if (to_width == 128)
				return wide_constant(gen, operand.u.imm, from_width, from_signed);

			bits = operand.u.imm;
			if (from_width < 64)
				bits = zc_int_wrap(bits, from_width, from_signed);

			if (to_width < 64)
				bits = zc_int_wrap(bits, to_width, 0);

			operand = ir_opd_imm(bits);
			if (to_bitint != 0)
				operand = bitint_normalize_operand(gen, operand, to);

			return operand;
		}

		/* Narrowing drops bits; widening extends by the sign of the source. */
		op = IR_TRUNC;
		if (to_width > from_width) {
			op = IR_ZEXT;
			if (from_signed != 0)
				op = IR_SEXT;
		}

		middle = emit_convert(gen, op, to_ir, from_ir, operand);
		if (to_bitint != 0)
			middle = bitint_normalize_operand(gen, middle, to);

		return middle;
	}

	/* An integer to a floating type: the narrow integers are widened to I32 first. */
	if (from_float == 0 && to_float != 0) {
		if (from_ir == IR_I8 || from_ir == IR_I16) {
			op = IR_ZEXT;
			if (from_signed != 0)
				op = IR_SEXT;

			operand = emit_convert(gen, op, IR_I32, from_ir, operand);
			from_ir = IR_I32;
		}

		op = IR_UITOFP;
		if (from_signed != 0)
			op = IR_SITOFP;

		middle = emit_convert(gen, op, to_ir, from_ir, operand);
		return middle;
	}

	/* A floating type to an integer: narrow results are made in I32 and cut. */
	if (from_float != 0 && to_float == 0) {
		to_signed = fe_type_is_signed(gen->ctx, to);
		op = IR_FPTOUI;
		if (to_signed != 0)
			op = IR_FPTOSI;

		if (to_ir == IR_I8 || to_ir == IR_I16) {
			middle = emit_convert(gen, op, IR_I32, from_ir, operand);
			middle = emit_convert(gen, IR_TRUNC, to_ir, IR_I32, middle);
			if (to_bitint != 0)
				middle = bitint_normalize_operand(gen, middle, to);

			return middle;
		}

		middle = emit_convert(gen, op, to_ir, from_ir, operand);
		if (to_bitint != 0)
			middle = bitint_normalize_operand(gen, middle, to);

		return middle;
	}

	/* A floating type to a floating type of another size. */
	if (from_ir == to_ir)
		return operand;

	from_width = ir_type_size(from_ir);
	to_width = ir_type_size(to_ir);
	op = IR_FPTRUNC;
	if (to_width > from_width)
		op = IR_FPEXT;

	middle = emit_convert(gen, op, to_ir, from_ir, operand);

	/* Succeeded: the converted value. */
	return middle;
}

/*
 * Makes the 128-bit operand for a constant of from_width bits, 64 at most,
 * extended by the signedness of its type: an immediate when the value is not
 * negative, else the register of a constant instruction.
 */
static struct ir_operand
wide_constant(
	struct fe_irgen *gen,
	uint64_t value,
	unsigned from_width,
	int from_signed)
{
	uint64_t bits;
	uint64_t high;
	ir_vreg result;

	bits = zc_int_wrap(value, from_width, from_signed);
	high = 0;
	if (from_signed != 0 && (int64_t)bits < 0)
		high = ~(uint64_t)0;

	/* A value that is not negative is the zero extension an immediate stands for. */
	if (high == 0)
		return ir_opd_imm(bits);

	current_block(gen);
	result = ir_emit_const(&gen->builder, IR_I128, bits, high);

	/* Succeeded: the register that holds the constant. */
	return ir_opd_vreg(result);
}

/*
 * Returns the integer type an enumeration type is compatible with, or the type itself.
 */
static const struct fe_type *
enum_base_type(
	const struct fe_type *type)
{
	/* Only an enumeration that records an underlying type has another type behind it. */
	if (type->kind != FE_TY_ENUM)
		return type;

	if (type->record->enum_underlying == NULL)
		return type;

	/* Succeeded: the underlying type. */
	return type->record->enum_underlying;
}

/*
 * Converts a scalar value from one C type to another and returns the register that holds it.
 */
static ir_vreg
convert_scalar(
	struct fe_irgen *gen,
	struct ir_operand value,
	const struct fe_type *from,
	const struct fe_type *to)
{
	struct ir_operand converted;
	enum ir_type ir_type;
	ir_vreg vreg;

	/* The conversion may be nothing, or an immediate, which a register has to hold for the caller. */
	converted = convert_operand(gen, value, from, to);
	if (converted.kind == IR_OPD_VREG)
		return converted.u.vreg;

	ir_type = fe_type_ir(gen->ctx, to);
	vreg = new_vreg(gen, ir_type);
	emit_copy_to(gen, vreg, ir_type, converted);

	/* Succeeded: the register that holds the converted value. */
	return vreg;
}

/* Returns an I32 that is 1 when the scalar is not zero (C90 6.3.13, 6.6.4.1), 0 otherwise. */
static struct ir_operand
truth_operand(
	struct fe_irgen *gen,
	struct ir_operand operand,
	const struct fe_type *type)
{
	struct fe_value address;
	struct ir_operand zero;
	struct ir_operand truth;
	struct ir_operand real;
	struct ir_operand imag;
	struct zc_fp zero_value;
	const struct fe_type *part;
	enum ir_type ir_type;
	unsigned width;
	uint64_t bits;
	unsigned align;
	int is_float;
	int is_complex;

	ir_type = fe_type_ir(gen->ctx, type);

	/* A complex value, given by its address, is true when either part is not zero. */
	is_complex = fe_type_is_complex(type);
	if (is_complex != 0) {
		align = fe_type_align(gen->ctx, type);
		set_address(&address, operand, IR_BLK, 0, align, 0);
		complex_load(gen, &address, type, &real, &imag);
		part = fe_type_complex_part(gen->ctx, type);
		truth = complex_truth(gen, part, real, imag);
		return truth;
	}

	/* A floating value is not zero when it differs from 0.0, which a NaN does. */
	is_float = is_float_type(type);
	if (is_float != 0) {
		memset(&zero_value, 0, sizeof(zero_value));
		zero_value.kind = ZC_FP_ZERO;
		zero = float_constant(gen, type, &zero_value);
		truth = emit_compare(gen, IR_FCMP, IR_FNE, ir_type, operand, zero);
		return truth;
	}

	/* A constant integer is decided while the code is generated. */
	if (operand.kind == IR_OPD_IMM) {
		width = ir_type_size(ir_type) * 8;
		bits = operand.u.imm;
		if (width < 64)
			bits = zc_int_wrap(bits, width, 0);

		if (bits != 0)
			return ir_opd_imm(1);

		return ir_opd_imm(0);
	}

	/* An integer or a pointer is compared with zero. */
	truth = emit_compare(gen, IR_ICMP, IR_NE, ir_type, operand, ir_opd_imm(0));

	/* Succeeded: the truth value. */
	return truth;
}

/*
 * Emits an arithmetic or bitwise operation that both operands already have the type of.
 *
 * The signedness of the type chooses division, remainder and the right shift.
 */
static struct ir_operand
arithmetic_operation(
	struct fe_irgen *gen,
	enum fe_punct op,
	const struct fe_type *type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_operand result;
	enum ir_type ir_type;
	enum ir_op ir_op;
	int is_signed;
	int is_float;

	ir_type = fe_type_ir(gen->ctx, type);
	is_signed = fe_type_is_signed(gen->ctx, type);
	is_float = is_float_type(type);
	ir_op = IR_ADD;

	/* A floating operation has an instruction of its own for each operator. */
	if (is_float != 0) {
		switch (op) {
		case FE_P_PLUS:
			ir_op = IR_FADD;
			break;

		case FE_P_MINUS:
			ir_op = IR_FSUB;
			break;

		case FE_P_STAR:
			ir_op = IR_FMUL;
			break;

		default:
			ir_op = IR_FDIV;
			break;
		}

		result = emit_binary(gen, ir_op, ir_type, left, right);
		return result;
	}

	/* An integer operation; the sign decides division, remainder and the right shift. */
	switch (op) {
	case FE_P_PLUS:
		ir_op = IR_ADD;
		break;

	case FE_P_MINUS:
		ir_op = IR_SUB;
		break;

	case FE_P_STAR:
		ir_op = IR_MUL;
		break;

	case FE_P_SLASH:
		ir_op = IR_UDIV;
		if (is_signed != 0)
			ir_op = IR_SDIV;

		break;

	case FE_P_PERCENT:
		ir_op = IR_UREM;
		if (is_signed != 0)
			ir_op = IR_SREM;

		break;

	case FE_P_AMP:
		ir_op = IR_AND;
		break;

	case FE_P_PIPE:
		ir_op = IR_OR;
		break;

	case FE_P_CARET:
		ir_op = IR_XOR;
		break;

	case FE_P_SHL:
		ir_op = IR_SHL;
		break;

	default:
		/* C90 6.3.7 leaves the result of shifting a negative value right to the implementation: it shifts the sign in. */
		ir_op = IR_LSHR;
		if (is_signed != 0)
			ir_op = IR_ASHR;

		break;
	}

	result = emit_binary(gen, ir_op, ir_type, left, right);

	/* A sum, difference, product or left shift of bit-precise values may carry into the bits outside the N; the other operators keep a canonical form. */
	if (op == FE_P_PLUS || op == FE_P_MINUS || op == FE_P_STAR || op == FE_P_SHL)
		result = bitint_normalize_operand(gen, result, type);

	/* Succeeded: the register that holds the result. */
	return result;
}

/* Returns the size of the object a pointer type points to. */
static uint64_t
pointee_size(
	struct fe_irgen *gen,
	const struct fe_type *pointer_type)
{
	uint64_t size;

	/* The typing allowed pointer arithmetic only on pointers to complete object types. */
	size = fe_type_size(gen->ctx, pointer_type->base, &gen->builder.loc);

	/* Succeeded: the size in bytes. */
	return size;
}

/* Converts an index to a byte offset of the width of an address: the index by its own sign, times the size of what is indexed. */
static struct ir_operand
scale_index(
	struct fe_irgen *gen,
	struct ir_operand index,
	const struct fe_type *index_type,
	uint64_t size)
{
	struct ir_operand wide;
	struct ir_operand scaled;

	/* The index is brought to an integer of the width of a pointer by its own signedness. */
	wide = convert_operand(gen, index, index_type, gen->ctx->ptrdiff_type);

	/* A size of one needs no multiplication, and a constant index is multiplied now. */
	if (size == 1)
		return wide;

	if (wide.kind == IR_OPD_IMM)
		return immediate(address_ir_type(gen), wide.u.imm * size);

	scaled = emit_binary(gen, IR_MUL, address_ir_type(gen), wide, ir_opd_imm(size));

	/* Succeeded: the byte offset. */
	return scaled;
}

/* Reads the scalar an address or bit-field value holds. */
static struct ir_operand
read_lvalue(
	struct fe_irgen *gen,
	const struct fe_value *lvalue)
{
	ir_vreg vreg;

	/* A bit-field is cut out of its unit. */
	if (lvalue->kind == FE_VALUE_BITFIELD) {
		vreg = bitfield_read(gen, lvalue);
		return ir_opd_vreg(vreg);
	}

	/* An object is loaded from its address. */
	vreg = emit_load(gen, lvalue, lvalue->type);

	/* Succeeded: the register that holds the value. */
	return ir_opd_vreg(vreg);
}

/* Writes a scalar to an address or bit-field value and returns the value the object holds afterward. */
static struct ir_operand
write_lvalue(
	struct fe_irgen *gen,
	const struct fe_value *lvalue,
	struct ir_operand operand)
{
	ir_vreg vreg;

	/* A bit-field takes the low bits of the value, and holds what they mean. */
	if (lvalue->kind == FE_VALUE_BITFIELD) {
		vreg = bitfield_write(gen, lvalue, operand);
		return ir_opd_vreg(vreg);
	}

	/* An object takes the whole value. */
	emit_store(gen, lvalue, lvalue->type, operand);

	/* Succeeded: the value that was written. */
	return operand;
}

/* Returns a slot number for a local object, creating its slot on first use. */
static uint32_t
local_slot(
	struct fe_irgen *gen,
	struct fe_symbol *symbol)
{
	struct ir_slot *slot;
	const struct fe_type *type;
	const struct fe_type *atomic_type;
	uint64_t size;
	unsigned align;
	uint32_t number;
	int is_scalar;
	int is_volatile;

	/* A slot made before is the object's one slot for the whole function. */
	if (symbol->slot != 0)
		return symbol->slot - 1;

	/* The size and the strictest alignment any rule asks for. */
	type = symbol->type;
	size = fe_type_size(gen->ctx, type, &symbol->loc);
	align = fe_type_align(gen->ctx, type);
	if (symbol->alignas > align)
		align = symbol->alignas;

	if (symbol->attrs.aligned > align)
		align = symbol->attrs.aligned;

	align = frame_slot_align(gen, align);
	number = ir_slot_new(gen->func, size, align, symbol->name);
	symbol->slot = number + 1;

	/* The object lives as long as its block, and its bytes may serve other blocks after that. */
	slot = ir_slot_at(gen->func, number);
	slot->scope = gen->block_scope;

	/* A scalar whose address is never taken may live in a register; a volatile or atomic object and the others stay in memory. */
	is_scalar = fe_type_is_scalar(type);
	is_volatile = type_is_volatile(type);
	atomic_type = atomic_type_of(type);
	if (is_scalar != 0 &&
	    is_volatile == 0 &&
	    atomic_type == NULL &&
	    symbol->address_taken == 0 &&
	    gen->function->calls_returns_twice == 0)
		slot->address_taken = 0;

	/* Succeeded: the slot of the object. */
	return number;
}

/* Returns a new scope inside the current one, or the current one when the function shares no slots. */
static uint32_t
open_scope(
	struct fe_irgen *gen)
{
	uint32_t scope;

	/* A function that may return twice keeps every object in bytes of its own, so it makes no scopes (C11 7.13.2.1). */
	if (gen->function->calls_returns_twice != 0)
		return gen->builder.scope;

	scope = ir_scope_new(gen->func, gen->builder.scope);

	/* Succeeded: the new scope. */
	return scope;
}

/* Returns a slot for a temporary of size bytes that lives as long as the current scope. */
static uint32_t
temporary_slot(
	struct fe_irgen *gen,
	uint64_t size,
	unsigned align)
{
	struct ir_slot *slot;
	uint32_t number;

	/* The slot starts address taken, which is right for a temporary that is copied through its address. */
	number = ir_slot_new(gen->func, size, frame_slot_align(gen, align), NULL);
	slot = ir_slot_at(gen->func, number);
	slot->scope = gen->builder.scope;

	/* Succeeded: the slot. */
	return number;
}

/*
 * Returns the frame slot of a local object, making it at the first call.
 */
uint32_t
fe_irgen_local_slot(
	struct fe_irgen *gen,
	struct fe_symbol *symbol)
{
	/* The same slot as the declaration's irgen gives. */
	return local_slot(gen, symbol);
}

/*
 * Returns a new frame slot for a temporary of size and align.
 */
uint32_t
fe_irgen_temporary_slot(
	struct fe_irgen *gen,
	uint64_t size,
	unsigned align)
{
	/* A new slot each time, as for the temporaries of expressions. */
	return temporary_slot(gen, size, align);
}

/* Emits the copy of an aggregate between two addresses. */
static void
copy_aggregate(
	struct fe_irgen *gen,
	struct ir_operand destination,
	struct ir_operand source,
	uint64_t size,
	unsigned align,
	int is_volatile)
{
	struct ir_inst *inst;

	/* An aggregate of no size has nothing to copy. */
	if (size == 0)
		return;

	inst = emit(gen, IR_MEMCPY, IR_VOID);
	inst->a[0] = destination;
	inst->a[1] = source;
	inst->size = size;
	inst->align = align;
	if (is_volatile != 0)
		inst->flags |= IR_FLAG_VOLATILE;
}

/* Generates the address of an object or the address a function designator stands for. */
static int
gen_ident(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_symbol *symbol;
	struct fe_value holder;
	struct ir_operand address;
	enum ir_type ir_type;
	unsigned align;
	uint32_t number;
	uint32_t slot;
	ir_vreg loaded;
	int is_variable_array;
	int is_volatile;
	int is_static;

	symbol = expr->symbol;

	/* A function designator is the address of the function. */
	if (symbol->kind == FE_SYM_FUNCTION) {
		number = fe_irgen_symbol(gen->ctx, symbol);
		set_scalar(value, address_ir_type(gen), ir_opd_global(number, 0));
		return 0;
	}

	/* An array of variable length lives where its declaration allocated it; its slot holds the address. */
	is_variable_array = type_is_vla_array(symbol->type);
	if (is_variable_array != 0 && symbol->slot != 0) {
		slot = symbol->slot - 1;
		address = emit_slot_address(gen, slot);
		set_address(&holder, address, address_ir_type(gen), 0, ir_type_size(address_ir_type(gen)), 0);
		loaded = emit_load(gen, &holder, address_ir_type(gen));
		align = vla_object_align(gen, symbol);
		set_address(value, ir_opd_vreg(loaded), IR_BLK, 0, align, 0);
		return 0;
	}

	/* An object with linkage or static storage lives in the module; any other lives in a slot. */
	is_static = 0;
	if (symbol->linkage != FE_LINK_NONE || symbol->storage == FE_SC_STATIC)
		is_static = 1;

	if (is_static != 0) {
		number = fe_irgen_symbol(gen->ctx, symbol);
		address = emit_global_address(gen, number, 0);
	} else {
		slot = local_slot(gen, symbol);
		address = emit_slot_address(gen, slot);
	}

	/* The object keeps its type's IR type (BLK for an aggregate), its alignment and its volatility. */
	ir_type = fe_type_ir(gen->ctx, symbol->type);
	align = fe_type_align(gen->ctx, symbol->type);
	if (symbol->alignas > align)
		align = symbol->alignas;

	if (symbol->attrs.aligned > align)
		align = symbol->attrs.aligned;

	is_volatile = type_is_volatile(symbol->type);
	set_address(value, address, ir_type, 0, align, is_volatile);

	/* Succeeded: the address of the object. */
	return 0;
}

/* Generates an integer or floating constant, or nullptr, which is the null pointer: the immediate 0 of the width of a pointer. */
static int
gen_constant(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand operand;
	enum ir_type ir_type;

	ir_type = fe_type_ir(gen->ctx, expr->type);

	/* A floating constant is a register made by a constant instruction. */
	if (expr->kind == FE_E_FLOAT) {
		operand = float_constant(gen, expr->type, &expr->float_value);
		set_scalar(value, ir_type, operand);
		return 0;
	}

	/* An integer constant is an immediate of the width of its type; no literal and no node of the checks has a 128-bit type. */
	if (ir_type == IR_I128)
		zc_internal_error(__FILE__, __LINE__, "a 128-bit integer constant node");

	operand = immediate(ir_type, expr->int_value);
	set_scalar(value, ir_type, operand);

	/* Succeeded: the constant. */
	return 0;
}

/* Generates the address of a string literal's object. */
static int
gen_string(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand address;
	uint32_t number;

	/* The literal is a read-only object of the module. */
	number = fe_irgen_string(gen->ctx, expr->string);
	address = emit_global_address(gen, number, 0);
	set_address(value, address, IR_BLK, 0, expr->string->element_size, 0);

	/* Succeeded: the address of the characters. */
	return 0;
}

/*
 * Generates a conversion or a cast (C90 6.2.1, 6.3.4).
 *
 * An array or a function becomes the address of its first element or of its
 * body; every other operand is read and converted by the types.
 */
static int
gen_convert(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value operand;
	struct ir_operand converted;
	enum ir_type ir_type;
	int is_variable;
	int is_complex;
	int status;

	/* The type name of a cast to a pointer to a variable length array is evaluated with the cast (C99 6.5.4). */
	if (expr->kind == FE_E_CAST) {
		is_variable = fe_type_is_variably_modified(expr->type);
		if (is_variable != 0) {
			/* The operand of a typeof in the type name comes first; it evaluates the nodes the type borrowed from it. */
			if (expr->typeof_operand != NULL) {
				status = fe_irgen_expr(gen, expr->typeof_operand, &operand);
				if (status != 0)
					return -1;
			}

			status = gen_vla_evaluate(gen, expr->type, NULL, expr->typeof_operand == NULL);
			if (status != 0)
				return -1;
		}
	}

	/* A cast or conversion to void evaluates its operand as an expression statement does, a volatile object being read, and keeps nothing. */
	if (expr->type->kind == FE_TY_VOID) {
		status = gen_expression_statement(gen, expr->left);
		if (status != 0)
			return -1;

		set_none(value);
		return 0;
	}

	/* A complex type on either side converts the two parts apart. */
	is_complex = fe_type_is_complex(expr->type);
	if (is_complex == 0)
		is_complex = fe_type_is_complex(expr->left->type);

	if (is_complex != 0) {
		status = gen_complex_convert(gen, expr, value);
		return status;
	}

	/* An array decays to the address of its first element. */
	if (expr->left->type->kind == FE_TY_ARRAY) {
		status = fe_irgen_expr(gen, expr->left, &operand);
		if (status != 0)
			return -1;

		converted = address_operand(gen, &operand);
		set_scalar(value, address_ir_type(gen), converted);
		value->pointee_align = operand.align;
		return 0;
	}

	/* A function designator becomes a pointer to the function. */
	if (expr->left->type->kind == FE_TY_FUNCTION) {
		status = gen_function_value(gen, expr->left, value);
		return status;
	}

	/* Any other operand is read and then converted from its type to the type of the node. */
	status = fe_irgen_rvalue(gen, expr->left, &operand);
	if (status != 0)
		return -1;

	converted = convert_operand(gen, operand.operand, expr->left->type, expr->type);
	ir_type = fe_type_ir(gen->ctx, expr->type);
	set_scalar(value, ir_type, converted);

	/* Succeeded: the converted value. */
	return 0;
}

/* Generates the address of a function from a designator or from a dereferenced pointer to a function. */
static int
gen_function_value(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value operand;
	struct ir_operand address;
	int status;

	/* A designator is a symbol address; a dereferenced pointer is the pointer itself. */
	status = fe_irgen_expr(gen, expr, &operand);
	if (status != 0)
		return -1;

	address = operand.operand;
	if (address.kind == IR_OPD_GLOBAL)
		address = emit_global_address(gen, address.u.global.symbol, address.u.global.offset);

	set_scalar(value, address_ir_type(gen), address);

	/* Succeeded: the address of the function. */
	return 0;
}

/* Generates the unary operators & * + - ~ ! (C90 6.3.3). */
static int
gen_unary(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value operand;
	struct ir_operand result;
	struct ir_operand zero;
	struct ir_operand truth;
	struct ir_operand truth_address;
	struct zc_fp zero_value;
	enum ir_type ir_type;
	enum ir_type operand_ir;
	unsigned align;
	int is_volatile;
	int is_float;
	int is_operand_float;
	int is_complex;
	int status;

	/* & : the address of the object, or of the function. */
	if (expr->kind == FE_E_ADDR) {
		if (expr->left->type->kind == FE_TY_FUNCTION) {
			status = gen_function_value(gen, expr->left, value);
			return status;
		}

		status = fe_irgen_expr(gen, expr->left, &operand);
		if (status != 0)
			return -1;

		result = address_operand(gen, &operand);
		set_scalar(value, address_ir_type(gen), result);
		value->pointee_align = operand.align;
		return 0;
	}

	/* * : the object the pointer points to, or the function itself when it points to one. */
	if (expr->kind == FE_E_DEREF) {
		status = fe_irgen_rvalue(gen, expr->left, &operand);
		if (status != 0)
			return -1;

		if (expr->type->kind == FE_TY_FUNCTION) {
			set_scalar(value, address_ir_type(gen), operand.operand);
			return 0;
		}

		/* An element of an array in a packed structure is no more aligned than the array. */
		ir_type = fe_type_ir(gen->ctx, expr->type);
		align = copy_align(fe_type_align(gen->ctx, expr->type), operand.pointee_align, 0);
		is_volatile = lvalue_is_volatile(expr);
		set_address(value, operand.operand, ir_type, 0, align, is_volatile);
		return 0;
	}

	/* The sign operators and the conjugate of a complex operand work on its two parts. */
	is_complex = fe_type_is_complex(expr->type);
	if (is_complex != 0) {
		status = gen_complex_arith(gen, expr, value);
		return status;
	}

	/* The other operators work on the value of the operand. */
	status = fe_irgen_rvalue(gen, expr->left, &operand);
	if (status != 0)
		return -1;

	ir_type = fe_type_ir(gen->ctx, expr->type);
	is_float = is_float_type(expr->type);

	/* ! is true for zero. */
	if (expr->kind == FE_E_NOT) {
		operand_ir = fe_type_ir(gen->ctx, expr->left->type);
		is_operand_float = is_float_type(expr->left->type);
		is_complex = fe_type_is_complex(expr->left->type);
		if (is_complex != 0) {
			/* A complex value is zero when its truth is 0. */
			truth_address = address_operand(gen, &operand);
			truth = truth_operand(gen, truth_address, expr->left->type);
			result = emit_compare(gen, IR_ICMP, IR_EQ, IR_I32, truth, ir_opd_imm(0));
		} else if (is_operand_float != 0) {
			memset(&zero_value, 0, sizeof(zero_value));
			zero_value.kind = ZC_FP_ZERO;
			zero = float_constant(gen, expr->left->type, &zero_value);
			result = emit_compare(gen, IR_FCMP, IR_FEQ, operand_ir, operand.operand, zero);
		} else {
			result = emit_compare(gen, IR_ICMP, IR_EQ, operand_ir, operand.operand, ir_opd_imm(0));
		}

		set_scalar(value, IR_I32, result);
		return 0;
	}

	/* + changes nothing; - and ~ have an instruction each. */
	result = operand.operand;
	if (expr->kind == FE_E_NEG) {
		if (is_float != 0)
			result = emit_unary_op(gen, IR_FNEG, ir_type, operand.operand);
		else
			result = emit_unary_op(gen, IR_NEG, ir_type, operand.operand);
	} else if (expr->kind == FE_E_BITNOT) {
		result = emit_unary_op(gen, IR_NOT, ir_type, operand.operand);
	}

	/* The negation and the complement of a bit-precise value set bits outside the N. */
	if (expr->kind == FE_E_NEG || expr->kind == FE_E_BITNOT)
		result = bitint_normalize_operand(gen, result, expr->type);

	set_scalar(value, ir_type, result);

	/* Succeeded: the value. */
	return 0;
}

/* Generates the binary operators * / % & ^ | << >> and + - on numbers. */
static int
gen_binary(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_operand count;
	struct ir_operand result;
	enum ir_type ir_type;
	int is_complex;
	int status;

	/* A complex result is made of two parts, which have their own formulas. */
	is_complex = fe_type_is_complex(expr->type);
	if (is_complex != 0) {
		status = gen_complex_arith(gen, expr, value);
		return status;
	}

	ir_type = fe_type_ir(gen->ctx, expr->type);

	/* The left operand is evaluated first. */
	status = fe_irgen_rvalue(gen, expr->left, &left);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	/* A shift count is brought to the type of the left operand; the other operands already have it. */
	count = right.operand;
	if (expr->op == FE_P_SHL || expr->op == FE_P_SHR)
		count = convert_operand(gen, right.operand, expr->right->type, expr->type);

	result = arithmetic_operation(gen, expr->op, expr->type, left.operand, count);
	set_scalar(value, ir_type, result);

	/* Succeeded: the value. */
	return 0;
}

/* Generates + and - when one operand is a pointer (C90 6.3.6). */
static int
gen_pointer_arith(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_operand offset;
	struct ir_operand result;
	const struct fe_expr *pointer;
	const struct fe_expr *integer;
	const struct fe_value *pointer_value;
	const struct fe_value *integer_value;
	struct ir_operand size;
	unsigned align;
	int status;

	/* The left operand is evaluated first. */
	status = fe_irgen_rvalue(gen, expr->left, &left);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	/* The difference of two pointers is the number of elements between them. */
	if (expr->left->type->kind == FE_TY_POINTER && expr->right->type->kind == FE_TY_POINTER) {
		status = vla_pointee_size(gen, expr->left->type, &size);
		if (status != 0)
			return -1;

		result = emit_binary(gen, IR_SUB, address_ir_type(gen), left.operand, right.operand);
		if (size.kind != IR_OPD_IMM || size.u.imm != 1)
			result = emit_binary(gen, IR_SDIV, address_ir_type(gen), result, size);

		set_scalar(value, address_ir_type(gen), result);
		return 0;
	}

	/* A pointer moved by an integer: the integer counts elements and may come first in a sum. */
	pointer = expr->left;
	integer = expr->right;
	pointer_value = &left;
	integer_value = &right;
	if (expr->left->type->kind != FE_TY_POINTER) {
		pointer = expr->right;
		integer = expr->left;
		pointer_value = &right;
		integer_value = &left;
	}

	status = vla_pointee_size(gen, pointer->type, &size);
	if (status != 0)
		return -1;

	offset = scale_index_by(gen, integer_value->operand, integer->type, size);
	if (expr->op == FE_P_PLUS)
		result = emit_binary(gen, IR_ADD, address_ir_type(gen), pointer_value->operand, offset);
	else
		result = emit_binary(gen, IR_SUB, address_ir_type(gen), pointer_value->operand, offset);

	/* A move by whole elements keeps what is known of the alignment of the elements. */
	align = pointer_value->pointee_align;
	set_scalar(value, address_ir_type(gen), result);
	value->pointee_align = align;

	/* Succeeded: the moved pointer. */
	return 0;
}

/* Returns the condition of a comparison operator for the operand kind. */
static enum ir_cond
compare_condition(
	enum fe_punct op,
	int is_float,
	int is_signed)
{
	/* A floating comparison is false when a NaN takes part, except !=. */
	if (is_float != 0) {
		switch (op) {
		case FE_P_LT:
			return IR_FLT;

		case FE_P_GT:
			return IR_FGT;

		case FE_P_LE:
			return IR_FLE;

		case FE_P_GE:
			return IR_FGE;

		case FE_P_EQ:
			return IR_FEQ;

		default:
			return IR_FNE;
		}
	}

	/* An integer comparison is signed or unsigned by the type; a pointer is unsigned. */
	switch (op) {
	case FE_P_LT:
		if (is_signed != 0)
			return IR_SLT;

		return IR_ULT;

	case FE_P_GT:
		if (is_signed != 0)
			return IR_SGT;

		return IR_UGT;

	case FE_P_LE:
		if (is_signed != 0)
			return IR_SLE;

		return IR_ULE;

	case FE_P_GE:
		if (is_signed != 0)
			return IR_SGE;

		return IR_UGE;

	case FE_P_EQ:
		return IR_EQ;

	default:
		break;
	}

	/* Succeeded: != . */
	return IR_NE;
}

/* Generates < > <= >= == != (C90 6.3.8, 6.3.9): an int of 0 or 1. */
static int
gen_compare(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_operand result;
	enum ir_cond cond;
	enum ir_op op;
	enum ir_type ir_type;
	int is_float;
	int is_signed;
	int is_complex;
	int status;

	/* A complex operand is compared part by part. */
	is_complex = fe_type_is_complex(expr->left->type);
	if (is_complex == 0)
		is_complex = fe_type_is_complex(expr->right->type);

	if (is_complex != 0) {
		status = gen_complex_compare(gen, expr, value);
		return status;
	}

	/* The left operand is evaluated first. */
	status = fe_irgen_rvalue(gen, expr->left, &left);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	/* Both operands have one type; the left one tells how to compare. */
	is_float = is_float_type(expr->left->type);
	is_signed = fe_type_is_signed(gen->ctx, expr->left->type);
	ir_type = fe_type_ir(gen->ctx, expr->left->type);
	cond = compare_condition(expr->op, is_float, is_signed);
	op = IR_ICMP;
	if (is_float != 0)
		op = IR_FCMP;

	result = emit_compare(gen, op, cond, ir_type, left.operand, right.operand);
	set_scalar(value, IR_I32, result);

	/* Succeeded: the 0 or 1. */
	return 0;
}

/* Generates && and ||: the right operand is evaluated only when the left one does not decide. */
static int
gen_logical(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value right;
	struct ir_block *right_block;
	struct ir_block *short_block;
	struct ir_block *end_block;
	struct ir_operand truth;
	struct ir_operand operand;
	ir_vreg result;
	int is_and;
	int is_complex;
	int status;

	/* The result is one register that two paths write. */
	result = new_vreg(gen, IR_I32);
	right_block = new_block(gen);
	short_block = new_block(gen);
	end_block = new_block(gen);
	is_and = 0;
	if (expr->kind == FE_E_ANDAND)
		is_and = 1;

	/* The left operand decides, or hands over to the right one. */
	if (is_and != 0)
		status = fe_irgen_condition(gen, expr->left, right_block, short_block);
	else
		status = fe_irgen_condition(gen, expr->left, short_block, right_block);

	if (status != 0)
		return -1;

	/* The left operand decided: 0 for && , 1 for || . */
	start_block(gen, short_block);
	if (is_and != 0)
		emit_copy_to(gen, result, IR_I32, ir_opd_imm(0));
	else
		emit_copy_to(gen, result, IR_I32, ir_opd_imm(1));

	ir_emit_br(&gen->builder, end_block);

	/* The right operand decides: its truth is the result. */
	start_block(gen, right_block);
	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	operand = right.operand;
	is_complex = fe_type_is_complex(expr->right->type);
	if (is_complex != 0)
		operand = address_operand(gen, &right);

	truth = truth_operand(gen, operand, expr->right->type);
	emit_copy_to(gen, result, IR_I32, truth);
	current_block(gen);
	ir_emit_br(&gen->builder, end_block);

	/* The two paths meet. */
	start_block(gen, end_block);
	set_scalar(value, IR_I32, ir_opd_vreg(result));

	/* Succeeded: the 0 or 1. */
	return 0;
}

/* Generates ?: : only the chosen result is evaluated. */
static int
gen_conditional(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value arm;
	struct ir_block *first_block;
	struct ir_block *second_block;
	struct ir_block *end_block;
	struct ir_operand operand;
	enum ir_type ir_type;
	ir_vreg result;
	unsigned align;
	unsigned arm_align;
	int is_void;
	int is_aggregate;
	int status;

	ir_type = fe_type_ir(gen->ctx, expr->type);
	is_void = 0;
	is_aggregate = 0;
	result = 0;
	arm_align = 0;
	if (ir_type == IR_VOID)
		is_void = 1;
	else if (ir_type == IR_BLK)
		is_aggregate = 1;

	/* The value is one register that both arms write; an aggregate is carried by its address. */
	if (is_void == 0) {
		if (is_aggregate != 0)
			result = new_vreg(gen, address_ir_type(gen));
		else
			result = new_vreg(gen, ir_type);
	}

	first_block = new_block(gen);
	second_block = new_block(gen);
	end_block = new_block(gen);
	status = fe_irgen_condition(gen, expr->left, first_block, second_block);
	if (status != 0)
		return -1;

	/* The first result. */
	start_block(gen, first_block);
	status = gen_operand_value(gen, expr->right, &arm);
	if (status != 0)
		return -1;

	if (is_void == 0) {
		operand = arm.operand;
		if (is_aggregate != 0) {
			operand = address_operand(gen, &arm);
			arm_align = arm.align;
		}

		if (is_aggregate != 0)
			emit_copy_to(gen, result, address_ir_type(gen), operand);
		else
			emit_copy_to(gen, result, ir_type, operand);
	}

	current_block(gen);
	ir_emit_br(&gen->builder, end_block);

	/* The second result. */
	start_block(gen, second_block);
	status = gen_operand_value(gen, expr->third, &arm);
	if (status != 0)
		return -1;

	if (is_void == 0) {
		operand = arm.operand;
		if (is_aggregate != 0) {
			operand = address_operand(gen, &arm);
			arm_align = copy_align(fe_type_align(gen->ctx, expr->type), arm_align, arm.align);
		}

		if (is_aggregate != 0)
			emit_copy_to(gen, result, address_ir_type(gen), operand);
		else
			emit_copy_to(gen, result, ir_type, operand);
	}

	current_block(gen);
	ir_emit_br(&gen->builder, end_block);

	/* Both paths meet and the value is the register. */
	start_block(gen, end_block);
	if (is_void != 0) {
		set_none(value);
	} else if (is_aggregate != 0) {
		/* The result is the storage of either arm, so it has the lower of their alignments. */
		align = copy_align(fe_type_align(gen->ctx, expr->type), arm_align, 0);
		set_address(value, ir_opd_vreg(result), IR_BLK, 0, align, 0);
	} else {
		set_scalar(value, ir_type, ir_opd_vreg(result));
	}

	/* Succeeded: the chosen value. */
	return 0;
}

/* Generates a simple assignment (C90 6.3.16.1). */
static int
gen_assign(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_operand destination;
	struct ir_operand source;
	struct ir_operand stored;
	const struct fe_type *atomic_type;
	enum ir_type ir_type;
	uint64_t size;
	unsigned align;
	int is_volatile;
	int status;

	/* The object assigned to is found first, then the value is computed. */
	status = fe_irgen_expr(gen, expr->left, &left);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	/* An atomic object takes the value by an atomic write; the value of the assignment is the value written. */
	atomic_type = lvalue_atomic_type(expr->left);
	if (atomic_type != NULL) {
		status = gen_atomic_store(gen, &left, atomic_type, &right);
		if (status != 0)
			return -1;

		if (left.type == IR_BLK) {
			align = fe_type_align(gen->ctx, expr->type);
			set_address(value, address_operand(gen, &right), IR_BLK, 0, align, 0);
			return 0;
		}

		ir_type = fe_type_ir(gen->ctx, expr->type);
		set_scalar(value, ir_type, right.operand);
		return 0;
	}

	/* An aggregate is copied byte for byte; the copy is an access to a volatile object on either side. */
	if (left.kind == FE_VALUE_ADDRESS && left.type == IR_BLK) {
		destination = address_operand(gen, &left);
		source = address_operand(gen, &right);
		size = fe_type_size(gen->ctx, expr->type, &expr->loc);
		align = fe_type_align(gen->ctx, expr->type);
		is_volatile = left.is_volatile;
		if (right.is_volatile != 0)
			is_volatile = 1;

		copy_aggregate(gen, destination, source, size, copy_align(align, left.align, right.align), is_volatile);
		set_address(value, destination, IR_BLK, 0, copy_align(align, left.align, 0), 0);
		return 0;
	}

	/* A scalar or bit-field is stored; the value of the assignment is what the object holds afterward. */
	stored = write_lvalue(gen, &left, right.operand);
	ir_type = fe_type_ir(gen->ctx, expr->type);
	set_scalar(value, ir_type, stored);

	/* Succeeded: the assigned value. */
	return 0;
}

/* Generates a compound assignment (C90 6.3.16.2): the object is addressed once. */
static int
gen_compound_assign(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_operand old;
	struct ir_operand current;
	struct ir_operand count;
	struct ir_operand offset;
	struct ir_operand result;
	struct ir_operand stored;
	const struct fe_type *computation;
	const struct fe_type *atomic_type;
	struct ir_operand size;
	enum ir_type ir_type;
	int is_complex;
	int status;

	/* An operation done on complex numbers has its own path. */
	is_complex = fe_type_is_complex(expr->type_operand);
	if (is_complex != 0) {
		status = gen_complex_arith(gen, expr, value);
		return status;
	}

	/* An atomic object is read and written as one operation. */
	atomic_type = lvalue_atomic_type(expr->left);
	if (atomic_type != NULL) {
		status = gen_atomic_compound(gen, expr, value);
		return status;
	}

	/* The object is addressed once, then read. */
	status = fe_irgen_expr(gen, expr->left, &left);
	if (status != 0)
		return -1;

	old = read_object(gen, &left, expr->left->type);
	status = fe_irgen_rvalue(gen, expr->right, &right);
	if (status != 0)
		return -1;

	computation = expr->type_operand;

	/* A pointer moved by an integer counts elements. */
	if (computation->kind == FE_TY_POINTER) {
		status = vla_pointee_size(gen, computation, &size);
		if (status != 0)
			return -1;

		offset = scale_index_by(gen, right.operand, expr->right->type, size);
		if (expr->op == FE_P_PLUS)
			result = emit_binary(gen, IR_ADD, address_ir_type(gen), old, offset);
		else
			result = emit_binary(gen, IR_SUB, address_ir_type(gen), old, offset);
	} else {
		/* Otherwise the operation is done in the computation type and the result is converted back. */
		current = convert_operand(gen, old, expr->left->type, computation);
		count = right.operand;
		if (expr->op == FE_P_SHL || expr->op == FE_P_SHR)
			count = convert_operand(gen, right.operand, expr->right->type, computation);

		result = arithmetic_operation(gen, expr->op, computation, current, count);
		result = convert_operand(gen, result, computation, expr->left->type);
	}

	stored = write_lvalue(gen, &left, result);
	ir_type = fe_type_ir(gen->ctx, expr->type);
	set_scalar(value, ir_type, stored);

	/* Succeeded: the value the object holds. */
	return 0;
}

/* Generates ++ and -- in both forms (C90 6.3.2.4, 6.3.3.1). */
static int
gen_incdec(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct ir_operand old;
	struct ir_operand updated;
	struct ir_operand one;
	struct ir_operand stored;
	struct ir_operand truth;
	const struct fe_type *type;
	const struct fe_type *atomic_type;
	struct ir_operand size;
	enum ir_type ir_type;
	enum ir_op op;
	int is_increment;
	int is_post;
	int is_float;
	int status;

	/* An atomic object is read and written as one operation. */
	atomic_type = lvalue_atomic_type(expr->left);
	if (atomic_type != NULL) {
		status = gen_atomic_compound(gen, expr, value);
		return status;
	}

	/* The object is addressed once and read. */
	status = fe_irgen_expr(gen, expr->left, &left);
	if (status != 0)
		return -1;

	type = expr->left->type;
	ir_type = fe_type_ir(gen->ctx, type);
	is_float = is_float_type(type);
	old = read_object(gen, &left, type);
	is_increment = 0;
	if (expr->kind == FE_E_POST_INC || expr->kind == FE_E_PRE_INC)
		is_increment = 1;

	is_post = 0;
	if (expr->kind == FE_E_POST_INC || expr->kind == FE_E_POST_DEC)
		is_post = 1;

	/* The step: an element for a pointer, 1.0 for a floating type, 1 for an integer. */
	if (type->kind == FE_TY_POINTER) {
		status = vla_pointee_size(gen, type, &size);
		if (status != 0)
			return -1;

		op = IR_SUB;
		if (is_increment != 0)
			op = IR_ADD;

		updated = emit_binary(gen, op, address_ir_type(gen), old, size);
	} else if (is_float != 0) {
		one = float_one(gen, type);
		op = IR_FSUB;
		if (is_increment != 0)
			op = IR_FADD;

		updated = emit_binary(gen, op, ir_type, old, one);
	} else if (type->kind == FE_TY_BOOL) {
		/* The result of the step is converted to _Bool, which makes it 1 unless it is 0. */
		old = emit_convert(gen, IR_ZEXT, IR_I32, IR_I8, old);
		op = IR_SUB;
		if (is_increment != 0)
			op = IR_ADD;

		updated = emit_binary(gen, op, IR_I32, old, ir_opd_imm(1));
		truth = emit_compare(gen, IR_ICMP, IR_NE, IR_I32, updated, ir_opd_imm(0));
		updated = emit_convert(gen, IR_TRUNC, IR_I8, IR_I32, truth);
		old = emit_convert(gen, IR_TRUNC, IR_I8, IR_I32, old);
	} else {
		op = IR_SUB;
		if (is_increment != 0)
			op = IR_ADD;

		updated = emit_binary(gen, op, ir_type, old, immediate(ir_type, 1));
		updated = bitint_normalize_operand(gen, updated, type);
	}

	stored = write_lvalue(gen, &left, updated);

	/* The value of the post form is the old value; of the pre form, the new one. */
	if (is_post != 0)
		set_scalar(value, ir_type, old);
	else
		set_scalar(value, ir_type, stored);

	/* Succeeded: the value. */
	return 0;
}

/* Generates a member selection with . or -> (C90 6.3.2.3). */
static int
gen_member(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value base;
	const struct fe_member *member;
	enum ir_type ir_type;
	unsigned align;
	int64_t offset;
	int is_volatile;
	int status;

	member = expr->member;

	/* -> starts from the pointer; . starts from the address of the structure. */
	if (expr->kind == FE_E_ARROW) {
		status = fe_irgen_rvalue(gen, expr->left, &base);
		if (status != 0)
			return -1;

		base.kind = FE_VALUE_ADDRESS;
		base.type = IR_BLK;
		base.offset = 0;
		base.align = copy_align(fe_type_align(gen->ctx, expr->left->type->base), base.pointee_align, 0);
	} else {
		status = fe_irgen_expr(gen, expr->left, &base);
		if (status != 0)
			return -1;
	}

	/* The member is at its offset from the start of the structure; a packed structure promises no alignment. */
	offset = base.offset + (int64_t)expr->member_offset;
	align = reduce_align(base.align, (int64_t)expr->member_offset);
	is_volatile = lvalue_is_volatile(expr);
	ir_type = fe_type_ir(gen->ctx, member->type);

	/* A bit-field is the unit that holds it, with the position of its bits. */
	if (member->is_bitfield != 0) {
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_BITFIELD;
		value->operand = base.operand;
		value->type = unit_ir_type(member->bit_unit);
		value->offset = offset;
		value->align = align;
		value->bit_offset = member->bit_offset;
		value->bit_width = member->bit_width;
		value->bit_signed = fe_type_bitfield_signed(gen->ctx, member->type);
		value->bit_type = ir_type;
		value->bit_avail = member->bit_avail;
		value->is_volatile = is_volatile;
		return 0;
	}

	set_address(value, base.operand, ir_type, offset, align, is_volatile);

	/* Succeeded: the member. */
	return 0;
}

/* Generates __real__ or __imag__ of a complex operand: the address of one of its two parts. */
static int
gen_complex_part(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value base;
	const struct fe_type *part;
	enum ir_type part_ir;
	uint64_t part_size;
	int64_t offset;
	unsigned align;
	int is_volatile;
	int status;

	/* A complex value, an lvalue or not, is held by its address. */
	status = fe_irgen_expr(gen, expr->left, &base);
	if (status != 0)
		return -1;

	if (base.kind != FE_VALUE_ADDRESS) {
		zc_internal_error(__FILE__, __LINE__, "a complex operand that is not held by its address");
		return -1;
	}

	part = fe_type_complex_part(gen->ctx, expr->left->type);
	part_ir = fe_type_ir(gen->ctx, part);
	part_size = fe_type_size(gen->ctx, part, &gen->builder.loc);

	/* The real part starts the object; the imaginary part is the second element. */
	offset = base.offset;
	align = base.align;
	if (expr->kind == FE_E_IMAG) {
		offset = base.offset + (int64_t)part_size;
		align = reduce_align(base.align, (int64_t)part_size);
	}

	is_volatile = lvalue_is_volatile(expr->left);
	set_address(value, base.operand, part_ir, offset, align, is_volatile);

	/* Succeeded: the part. */
	return 0;
}

/* Generates a call (C90 6.3.2.2): the callee, then the arguments from left to right. */
static int
gen_call(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value callee_value;
	struct fe_value argument;
	struct ir_call *call;
	struct ir_call_arg *call_arg;
	struct ir_operand callee;
	struct ir_operand copy;
	struct ir_operand source;
	struct ir_operand returned;
	const struct fe_func_info *info;
	const struct fe_type *function_type;
	const struct fe_type *return_type;
	const struct fe_expr *designator;
	enum ir_type return_ir;
	ir_vreg result;
	uint64_t size;
	unsigned align;
	unsigned index;
	uint32_t number;
	uint32_t slot;
	int status;

	function_type = expr->left->type->base;
	info = function_type->func;
	return_type = function_type->base;

	/* A call by the name of a function is direct; any other callee is a pointer value. */
	designator = expr->left;
	if (designator->kind == FE_E_CONVERT && designator->left->kind == FE_E_IDENT && designator->left->symbol->kind == FE_SYM_FUNCTION) {
		number = fe_irgen_symbol(gen->ctx, designator->left->symbol);
		callee = ir_opd_global(number, 0);
	} else {
		status = fe_irgen_rvalue(gen, expr->left, &callee_value);
		if (status != 0)
			return -1;

		callee = callee_value.operand;
	}

	call = ir_call_new(gen->module, expr->arg_count);

	/* Each argument is a value, or a private copy of an aggregate so that the callee may change it. */
	for (index = 0;
	     index < expr->arg_count;
	     index++) {
		status = fe_irgen_rvalue(gen, expr->args[index], &argument);
		if (status != 0)
			return -1;

		call_arg = &call->args[index];
		if (argument.kind == FE_VALUE_ADDRESS && argument.type == IR_BLK) {
			size = fe_type_size(gen->ctx, expr->args[index]->type, &expr->args[index]->loc);
			align = fe_type_align(gen->ctx, expr->args[index]->type);
			slot = temporary_slot(gen, size, align);
			copy = emit_slot_address(gen, slot);
			source = address_operand(gen, &argument);
			copy_aggregate(gen, copy, source, size, copy_align(align, argument.align, 0), 0);
			call_arg->value = copy;
			call_arg->type = IR_BLK;
			call_arg->agg = fe_type_agg(gen->ctx, expr->args[index]->type);
		} else {
			call_arg->value = argument.operand;
			call_arg->type = fe_type_ir(gen->ctx, expr->args[index]->type);
			call_arg->ext = ext_of(gen->ctx, expr->args[index]->type);
		}
	}

	/* The description of the call: what is fixed, what is variable, what a prototype did not promise. */
	call->callee = callee;
	call->arg_count = expr->arg_count;
	call->fixed_count = expr->arg_count;
	call->variadic = 0;
	call->unprototyped = 1;
	if (FE_FUNC_IS_MS(info))
		call->call_conv = IR_CC_MS_X64;

	if (info != NULL && info->prototyped != 0) {
		call->unprototyped = 0;
		if (info->variadic != 0) {
			call->variadic = 1;
			call->fixed_count = info->param_count;
		}
	}

	if (FE_FUNC_REGPARM(info) != 0 && call->variadic == 0)
		call->call_conv = (enum ir_call_conv)(IR_CC_REGPARM1 + FE_FUNC_REGPARM(info) - 1U);

	/* The result: a register, the address of a temporary for an aggregate, or nothing. */
	return_ir = fe_type_ir(gen->ctx, return_type);
	call->ret_type = return_ir;
	call->ret_ext = ext_of(gen->ctx, return_type);
	if (return_ir == IR_BLK) {
		size = fe_type_size(gen->ctx, return_type, &expr->loc);
		align = fe_type_align(gen->ctx, return_type);
		slot = temporary_slot(gen, size, align);
		call->ret_agg = fe_type_agg(gen->ctx, return_type);
		call->ret_address = emit_slot_address(gen, slot);
	}

	current_block(gen);
	result = ir_emit_call(&gen->builder, call);

	if (return_ir == IR_VOID)
		set_none(value);
	else if (return_ir == IR_BLK)
		set_address(value, call->ret_address, IR_BLK, 0, align, 0);
	else {
		returned = bitint_normalize_operand(gen, ir_opd_vreg(result), return_type);
		set_scalar(value, return_ir, returned);
	}

	/* Succeeded: the value of the call. */
	return 0;
}

/* Returns the address of a va_list object an argument names: the object itself, or the pointer a parameter of array type became. */
static int
list_address(
	struct fe_irgen *gen,
	const struct fe_expr *list,
	struct ir_operand *address)
{
	struct fe_value value;
	int status;

	/* Where va_list is an array, a parameter of that type is a pointer to its element, and the pointer is the address. */
	if (list->type->kind == FE_TY_POINTER && gen->ctx->va_list_type->kind == FE_TY_ARRAY) {
		status = fe_irgen_rvalue(gen, list, &value);
		if (status != 0)
			return -1;

		*address = value.operand;
		return 0;
	}

	/* Otherwise the address of the object is passed. */
	status = fe_irgen_expr(gen, list, &value);
	if (status != 0)
		return -1;

	*address = address_operand(gen, &value);

	/* Succeeded: the address of the list. */
	return 0;
}

/* Generates the variable-argument builtins va_start, va_arg, va_end and va_copy. */
static int
gen_va(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand list;
	struct ir_operand other;
	struct ir_operand destination;
	struct ir_operand argument;
	ir_vreg result;
	enum ir_type ir_type;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	int status;

	/* The first operand is always the list. */
	status = list_address(gen, expr->left, &list);
	if (status != 0)
		return -1;

	set_none(value);
	current_block(gen);

	/* va_start and va_end act on the list alone. */
	if (expr->kind == FE_E_VA_START) {
		ir_emit_vastart(&gen->builder, list);
		return 0;
	}

	if (expr->kind == FE_E_VA_END) {
		ir_emit_vaend(&gen->builder, list);
		return 0;
	}

	/* va_copy copies the second list into the first. */
	if (expr->kind == FE_E_VA_COPY) {
		status = list_address(gen, expr->right, &other);
		if (status != 0)
			return -1;

		current_block(gen);
		ir_emit_vacopy(&gen->builder, list, other);
		return 0;
	}

	/* va_arg takes the next argument: a register, or a temporary for an aggregate. */
	ir_type = fe_type_ir(gen->ctx, expr->type);
	if (ir_type == IR_BLK) {
		size = fe_type_size(gen->ctx, expr->type, &expr->loc);
		align = fe_type_align(gen->ctx, expr->type);
		slot = temporary_slot(gen, size, align);
		destination = emit_slot_address(gen, slot);
		ir_emit_vaarg(&gen->builder, IR_BLK, list, destination, fe_type_agg(gen->ctx, expr->type));
		set_address(value, destination, IR_BLK, 0, align, 0);
		return 0;
	}

	result = ir_emit_vaarg(&gen->builder, ir_type, list, ir_opd_none(), NULL);
	argument = bitint_normalize_operand(gen, ir_opd_vreg(result), expr->type);
	set_scalar(value, ir_type, argument);

	/* Succeeded: the argument. */
	return 0;
}

/* Converts between a bit-field's unit and the type of its value: narrows a wider value, else widens with the sign the field asks for. */
static struct ir_operand
convert_unit(
	struct fe_irgen *gen,
	enum ir_type to,
	enum ir_type from,
	int is_signed,
	struct ir_operand operand)
{
	enum ir_op op;

	/* The field's bits fit in either type, so a narrowing keeps them. */
	op = IR_TRUNC;
	if (ir_type_size(to) > ir_type_size(from)) {
		op = IR_ZEXT;
		if (is_signed != 0)
			op = IR_SEXT;
	}

	/* Succeeded: the converted value. */
	return emit_convert(gen, op, to, from, operand);
}

/*
 * Loads the unit of a bit-field.
 *
 * A unit that lies within the object is one load.  One that reaches beyond
 * it (field->bit_avail bytes lie within) is loaded in pieces of 4, 2 and 1
 * bytes that are widened, moved to their place in the unit and merged; the
 * bytes beyond the object are zero.
 */
static ir_vreg
unit_load(
	struct fe_irgen *gen,
	const struct fe_value *field)
{
	struct fe_value piece;
	struct ir_operand merged;
	struct ir_operand widened;
	struct ir_operand moved;
	enum ir_type piece_type;
	ir_vreg loaded;
	unsigned unit_size;
	unsigned count;
	unsigned done;
	unsigned shift;

	/* The whole unit is within the object. */
	if (field->bit_avail == 0)
		return emit_load(gen, field, field->type);

	unit_size = ir_type_size(field->type);
	merged = ir_opd_none();
	done = 0;
	while (done < field->bit_avail) {
		count = piece_size(field->bit_avail - done);
		piece = *field;
		piece.offset = field->offset + (int64_t)done;
		piece.align = reduce_align(field->align, (int64_t)done);
		piece_type = unit_ir_type(count);

		/* The piece is widened to the unit's type and put where its bytes lie in the unit's value. */
		loaded = emit_load(gen, &piece, piece_type);
		widened = emit_convert(gen, IR_ZEXT, field->type, piece_type, ir_opd_vreg(loaded));
		shift = done * 8;
		if (gen->ctx->target->big_endian != 0)
			shift = (unit_size - done - count) * 8;

		moved = widened;
		if (shift != 0)
			moved = emit_binary(gen, IR_SHL, field->type, widened, immediate(field->type, shift));

		if (merged.kind == IR_OPD_NONE)
			merged = moved;
		else
			merged = emit_binary(gen, IR_OR, field->type, merged, moved);

		done += count;
	}

	/* Succeeded: the register that holds the unit. */
	return merged.u.vreg;
}

/*
 * Stores the unit of a bit-field: one store, or, for a unit that reaches
 * beyond the object, one store of 4, 2 or 1 bytes for each piece of the
 * bytes within it.
 */
static void
unit_store(
	struct fe_irgen *gen,
	const struct fe_value *field,
	struct ir_operand value)
{
	struct fe_value piece;
	struct ir_operand moved;
	struct ir_operand narrowed;
	enum ir_type piece_type;
	unsigned unit_size;
	unsigned count;
	unsigned done;
	unsigned shift;

	/* The whole unit is within the object. */
	if (field->bit_avail == 0) {
		emit_store(gen, field, field->type, value);
		return;
	}

	unit_size = ir_type_size(field->type);
	done = 0;
	while (done < field->bit_avail) {
		count = piece_size(field->bit_avail - done);
		piece = *field;
		piece.offset = field->offset + (int64_t)done;
		piece.align = reduce_align(field->align, (int64_t)done);
		piece_type = unit_ir_type(count);

		/* The bytes of the piece are moved down and cut out of the unit's value. */
		shift = done * 8;
		if (gen->ctx->target->big_endian != 0)
			shift = (unit_size - done - count) * 8;

		moved = value;
		if (shift != 0)
			moved = emit_binary(gen, IR_LSHR, field->type, value, immediate(field->type, shift));

		narrowed = emit_convert(gen, IR_TRUNC, piece_type, field->type, moved);
		emit_store(gen, &piece, piece_type, narrowed);
		done += count;
	}
}

/* Returns the size, 4, 2 or 1, of the next piece of a unit of which count bytes are left. */
static unsigned
piece_size(
	unsigned count)
{
	/* The largest of the sizes the IR can load that fits. */
	if (count >= 4)
		return 4;

	if (count >= 2)
		return 2;

	return 1;
}

/* Reads the bits of a bit-field out of the unit that holds them. */
static ir_vreg
bitfield_read(
	struct fe_irgen *gen,
	const struct fe_value *field)
{
	struct ir_operand unit;
	struct ir_operand shifted;
	ir_vreg loaded;
	unsigned unit_bits;
	unsigned left_count;
	unsigned right_count;
	enum ir_op op;

	/* The unit is read whole. */
	loaded = unit_load(gen, field);
	unit = ir_opd_vreg(loaded);
	unit_bits = ir_type_size(field->type) * 8;

	/* The bits are moved to the top, then back down with the sign or zeros that the type asks for. */
	left_count = unit_bits - field->bit_offset - field->bit_width;
	right_count = unit_bits - field->bit_width;
	shifted = unit;
	if (left_count != 0)
		shifted = emit_binary(gen, IR_SHL, field->type, shifted, immediate(field->type, left_count));

	if (right_count != 0) {
		op = IR_LSHR;
		if (field->bit_signed != 0)
			op = IR_ASHR;

		shifted = emit_binary(gen, op, field->type, shifted, immediate(field->type, right_count));
	}

	/* A unit cut down to the bytes the field covers is widened to the type of the value, and a packed field's unit wider than its type is narrowed. */
	if (field->bit_type != field->type)
		shifted = convert_unit(gen, field->bit_type, field->type, field->bit_signed, shifted);

	/* Succeeded: the register that holds the field's value. */
	if (shifted.kind == IR_OPD_VREG)
		return shifted.u.vreg;

	return loaded;
}

/* Writes a value into the bits of a bit-field and returns the register that holds what the field holds afterward. */
static ir_vreg
bitfield_write(
	struct fe_irgen *gen,
	const struct fe_value *field,
	struct ir_operand value)
{
	struct ir_operand unit;
	struct ir_operand cleared;
	struct ir_operand moved;
	struct ir_operand masked;
	struct ir_operand merged;
	struct ir_operand held;
	ir_vreg loaded;
	unsigned unit_bits;
	unsigned right_count;
	uint64_t mask;
	uint64_t ones;
	enum ir_op op;

	unit_bits = ir_type_size(field->type) * 8;

	/* A value wider than a unit cut down to the bytes the field covers loses its high bits; one narrower than a packed field's unit is widened. */
	if (field->bit_type != field->type) {
		if (value.kind == IR_OPD_IMM)
			value = immediate(field->type, value.u.imm);
		else
			value = convert_unit(gen, field->type, field->bit_type, field->bit_signed, value);
	}

	/* The mask covers the field's bits within the unit. */
	ones = ~(uint64_t)0;
	if (field->bit_width < 64)
		ones = ((uint64_t)1 << field->bit_width) - 1;

	mask = ones << field->bit_offset;

	/* The old unit loses the field's bits and gains the new ones. */
	loaded = unit_load(gen, field);
	unit = ir_opd_vreg(loaded);
	cleared = emit_binary(gen, IR_AND, field->type, unit, immediate(field->type, ~mask));
	moved = value;
	if (field->bit_offset != 0)
		moved = emit_binary(gen, IR_SHL, field->type, value, immediate(field->type, field->bit_offset));

	masked = emit_binary(gen, IR_AND, field->type, moved, immediate(field->type, mask));
	merged = emit_binary(gen, IR_OR, field->type, cleared, masked);
	unit_store(gen, field, merged);

	/* The value the field holds is the written value cut to the width, with the sign of the field. */
	right_count = unit_bits - field->bit_width;
	held = value;
	if (right_count != 0) {
		held = emit_binary(gen, IR_SHL, field->type, value, immediate(field->type, right_count));
		op = IR_LSHR;
		if (field->bit_signed != 0)
			op = IR_ASHR;

		held = emit_binary(gen, op, field->type, held, immediate(field->type, right_count));
	}

	/* A constant value is materialized. */
	if (held.kind != IR_OPD_VREG) {
		loaded = new_vreg(gen, field->type);
		emit_copy_to(gen, loaded, field->type, held);
		held = ir_opd_vreg(loaded);
	}

	/* The value of a unit cut down to the bytes the field covers is widened to the type of the value, or narrowed from a packed field's wider unit. */
	if (field->bit_type != field->type)
		held = convert_unit(gen, field->bit_type, field->type, field->bit_signed, held);

	/* Succeeded: the register that holds the field's value. */
	return held.u.vreg;
}

/* Tells whether a value of the type is carried by the address of its storage and copied as a whole: a structure or union of known size, or a complex number; 1 or 0. */
static int
is_copied_type(
	const struct fe_type *type)
{
	int is_complex;

	/* A structure or union of an incomplete type has no size to copy. */
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) {
		if (type->record->complete != 0)
			return 1;

		return 0;
	}

	/* Of the other types only the complex ones are. */
	is_complex = fe_type_is_complex(type);
	return is_complex;
}

/*
 * Generates an operand whose value is the value of a larger expression: a
 * result of ?: or the right operand of the comma operator.
 *
 * An aggregate is carried by the address of its storage, and the code that
 * uses the value no longer knows that the storage is volatile.  A volatile
 * structure, union or complex number is therefore copied to a temporary here,
 * which is the one access the program asked for (C90 6.5.3) even when the
 * value is not used.
 */
static int
gen_operand_value(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand copy;
	struct ir_operand source;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	int is_copied;
	int is_volatile;
	int status;

	/* Generates the value; an atomic object is read by an atomic load. */
	status = fe_irgen_rvalue(gen, expr, value);
	if (status != 0)
		return -1;

	/* A scalar was read, and a structure of an incomplete type has no size to read. */
	is_copied = is_copied_type(expr->type);
	if (expr->is_lvalue == 0 || is_copied == 0)
		return 0;

	/* An atomic object was read too. */
	is_volatile = lvalue_is_volatile(expr);
	if (is_volatile == 0 || lvalue_atomic_type(expr) != NULL)
		return 0;

	/* Copies the volatile object; the copy is the value. */
	size = fe_type_size(gen->ctx, expr->type, &expr->loc);
	align = fe_type_align(gen->ctx, expr->type);
	slot = temporary_slot(gen, size, align);
	copy = emit_slot_address(gen, slot);
	source = address_operand(gen, value);
	copy_aggregate(gen, copy, source, size, copy_align(align, value->align, 0), 1);
	set_address(value, copy, IR_BLK, 0, align, 0);

	/* Succeeded: the address of the copy. */
	return 0;
}

/*
 * Generates an expression statement: the value is thrown away.
 *
 * A volatile object named alone is still read once, because reading it is an
 * access the program asked for (C90 6.5.3); an atomic scalar is read by an
 * atomic load.
 */
static int
gen_expression_statement(
	struct fe_irgen *gen,
	const struct fe_expr *expr)
{
	struct fe_value value;
	int is_read;
	int is_scalar;
	int is_copied;
	int status;

	/* An lvalue of a volatile object, or of an atomic scalar, is read for the access. */
	is_read = 0;
	is_scalar = fe_type_is_scalar(expr->type);
	is_copied = is_copied_type(expr->type);
	if (expr->is_lvalue != 0 && (is_scalar != 0 || is_copied != 0)) {
		is_read = lvalue_is_volatile(expr);
		if (is_scalar != 0 && lvalue_atomic_type(expr) != NULL)
			is_read = 1;
	}

	if (is_read != 0)
		status = gen_operand_value(gen, expr, &value);
	else
		status = fe_irgen_expr(gen, expr, &value);

	if (status != 0)
		return -1;

	/* Succeeded: the expression is evaluated. */
	return 0;
}

/*
 * Generates an asm statement: 0, or -1 after a diagnostic.
 *
 * The operands are evaluated in the order outputs, written inputs, then the
 * inputs that '+' implies (read from the output's own lvalue, which is
 * evaluated once).  A register output is the address of a temporary slot the
 * statement stores into; after the statement each slot is loaded and written
 * to its lvalue.
 */
static int
gen_asm(
	struct fe_irgen *gen,
	const struct fe_asm *inline_asm)
{
	struct ir_asm *description;
	struct ir_asm_operand *target;
	const struct fe_asm_operand *operand;
	struct fe_value lvalues[IR_ASM_MAX_OPERANDS];
	struct fe_value value;
	struct fe_value temporary;
	struct ir_operand addresses[IR_ASM_MAX_OPERANDS];
	enum ir_type types[IR_ASM_MAX_OPERANDS];
	unsigned sizes[IR_ASM_MAX_OPERANDS];
	unsigned index;
	unsigned slot;
	unsigned total;
	unsigned hidden;
	unsigned position;
	unsigned flags;
	ir_vreg loaded;
	int status;

	/* The statement goes into a block even where no branch enters. */
	current_block(gen);

	/* An output with '+' that is a register is read by an input of its own, added after the written inputs. */
	hidden = 0;
	for (index = 0;
	     index < inline_asm->output_count;
	     index++) {
		operand = &inline_asm->operands[index];
		if ((operand->flags & FE_ASM_OPD_INOUT) != 0 && operand->letter != 'm')
			hidden++;
	}

	total = inline_asm->output_count + inline_asm->input_count + hidden;
	description = ir_asm_new(gen->module, total, inline_asm->clobber_count);
	description->text = zc_arena_strndup(&gen->module->arena, inline_asm->text, strlen(inline_asm->text));
	description->output_count = inline_asm->output_count;
	if ((inline_asm->flags & FE_ASM_BASIC) != 0)
		description->flags |= IR_ASM_BASIC;

	if ((inline_asm->flags & FE_ASM_MEMORY) != 0)
		description->flags |= IR_ASM_MEMORY;

	/* The names of the clobbered registers are copied into the module. */
	for (index = 0;
	     index < inline_asm->clobber_count;
	     index++)
		description->clobbers[index] = zc_arena_strndup(&gen->module->arena, inline_asm->clobbers[index], strlen(inline_asm->clobbers[index]));

	/* The outputs: a register output is the address of a temporary slot, a memory output the address of the object. */
	for (index = 0;
	     index < inline_asm->output_count;
	     index++) {
		operand = &inline_asm->operands[index];
		target = &description->operands[index];
		target->letter = operand->letter;
		target->reg = operand->reg;
		target->flags = IR_ASM_OPD_OUT;
		if ((operand->flags & FE_ASM_OPD_EARLY) != 0)
			target->flags |= IR_ASM_OPD_EARLY;

		if (operand->letter == 'm') {
			status = fe_irgen_rvalue(gen, operand->expr, &value);
			if (status != 0)
				return -1;

			target->type = IR_VOID;
			target->value = value.operand;
			continue;
		}

		status = fe_irgen_expr(gen, operand->expr, &lvalues[index]);
		if (status != 0)
			return -1;

		types[index] = fe_type_ir(gen->ctx, operand->expr->type);
		sizes[index] = ir_type_size(types[index]);
		slot = temporary_slot(gen, sizes[index], sizes[index]);
		addresses[index] = emit_slot_address(gen, slot);
		target->type = types[index];
		target->value = addresses[index];
	}

	/* The inputs as they were written. */
	for (index = 0;
	     index < inline_asm->input_count;
	     index++) {
		operand = &inline_asm->operands[inline_asm->output_count + index];
		target = &description->operands[inline_asm->output_count + index];
		target->letter = operand->letter;
		target->reg = operand->reg;
		target->flags = 0;
		if (operand->letter == 'm') {
			status = fe_irgen_rvalue(gen, operand->expr, &value);
			if (status != 0)
				return -1;

			target->type = IR_VOID;
			target->value = value.operand;
			continue;
		}

		target->type = fe_type_ir(gen->ctx, operand->expr->type);
		if (operand->letter == 'i' || operand->letter == 'n') {
			target->value = immediate(target->type, operand->constant);
			continue;
		}

		status = fe_irgen_rvalue(gen, operand->expr, &value);
		if (status != 0)
			return -1;

		target->value = value.operand;
	}

	/* The inputs that '+' implies: the value the output's object holds before the statement, in the register of the output. */
	position = inline_asm->output_count + inline_asm->input_count;
	for (index = 0;
	     index < inline_asm->output_count;
	     index++) {
		operand = &inline_asm->operands[index];
		if ((operand->flags & FE_ASM_OPD_INOUT) == 0 || operand->letter == 'm')
			continue;

		target = &description->operands[position];
		target->letter = (char)('0' + (int)index);
		target->flags = 0;
		target->type = types[index];
		target->value = read_lvalue(gen, &lvalues[index]);
		position++;
	}

	/* A basic statement is not volatile on its own account; cg keeps every statement. */
	flags = 0;
	if ((inline_asm->flags & FE_ASM_VOLATILE) != 0)
		flags = IR_FLAG_VOLATILE;

	ir_emit_asm(&gen->builder, description, flags);

	/* Each register output is read from its slot and written to the object it stands for. */
	for (index = 0;
	     index < inline_asm->output_count;
	     index++) {
		operand = &inline_asm->operands[index];
		if (operand->letter == 'm')
			continue;

		set_address(&temporary, addresses[index], types[index], 0, sizes[index], 0);
		loaded = emit_load(gen, &temporary, types[index]);
		write_lvalue(gen, &lvalues[index], ir_opd_vreg(loaded));
	}

	/* Succeeded: the statement is generated. */
	return 0;
}

/*
 * Evaluates the operand of the typeof in the specifiers of a parameter, when it has one, and keeps nothing of its value.
 *
 * Procedure referenced: [C23] 6.9.2p11 (the typeof operators used in the
 * declarations of the parameters are evaluated on entry), 6.7.3.6p4 (the
 * operand is evaluated when its type is variably modified).
 */
static int
gen_parameter_typeof(
	struct fe_irgen *gen,
	unsigned index)
{
	const struct fe_function *function;
	struct fe_value discarded;
	int status;

	function = gen->function;
	if (function->param_typeof_exprs == NULL || function->param_typeof_exprs[index] == NULL)
		return 0;

	status = fe_irgen_expr(gen, function->param_typeof_exprs[index], &discarded);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is evaluated. */
	return 0;
}

/*
 * Evaluates the size expression of the array a parameter was declared as, when the adjustment to a pointer took one away, and keeps nothing of its value.
 *
 * Procedure referenced: [C99] 6.9.1p10 and [C23] 6.9.2p11 (the size
 * expressions of each variably modified parameter are evaluated on entry),
 * [C11] 6.7.6p3 (the type is variably modified by the declarator, before the
 * parameter is adjusted).
 */
static int
gen_parameter_dropped_length(
	struct fe_irgen *gen,
	unsigned index)
{
	const struct fe_function *function;
	struct fe_value discarded;
	int status;

	function = gen->function;
	if (function->param_dropped_lengths == NULL || function->param_dropped_lengths[index] == NULL)
		return 0;

	status = fe_irgen_expr(gen, function->param_dropped_lengths[index], &discarded);
	if (status != 0)
		return -1;

	/* Succeeded: the size expression is evaluated. */
	return 0;
}

/*
 * Copies the parameters into slots at the entry of a function, then evaluates what their types say.
 *
 * Procedure referenced: [C99] 6.9.1p10 (the size expressions of the
 * parameters are evaluated on entry, the order is not said), 6.2.1p7 (the
 * scope of a parameter begins after its declarator, so only a size that
 * comes after the parameter it uses can be evaluated).  All the parameters
 * are stored first, and the sizes follow in the order of declaration, which
 * is the order of the parameters except for an old-style definition.
 */
static int
gen_function_entry(
	struct fe_irgen *gen)
{
	struct fe_function *function;
	const struct fe_func_info *info;
	const struct fe_type *parameter_type;
	const struct fe_type *object_type;
	struct fe_symbol *object;
	struct ir_param *param;
	struct ir_operand converted;
	struct ir_operand incoming;
	struct ir_operand address;
	struct fe_value target;
	enum ir_type ir_type;
	enum ir_type object_ir;
	ir_vreg parameter_vreg;
	int is_volatile;
	int is_variable;
	int status;
	unsigned index;
	unsigned order;
	unsigned align;
	uint32_t number;
	uint32_t slot;

	function = gen->function;
	info = function->type->func;
	if (info == NULL)
		return 0;

	/* Each parameter the function takes is stored, in order. */
	for (index = 0;
	     index < info->param_count;
	     index++) {
		parameter_type = info->params[index].type;
		object = NULL;
		if (index < function->param_count)
			object = function->params[index];

		ir_type = fe_type_ir(gen->ctx, parameter_type);

		/*
		 * An aggregate arrives in a slot the parameter owns, which is the
		 * object's slot; the slot has the alignment of the type, which an
		 * aligned attribute of a typedef can make higher than that of the
		 * layout, up to what a frame slot can have.
		 */
		if (ir_type == IR_BLK) {
			number = ir_param_add(gen->func, IR_BLK, fe_type_agg(gen->ctx, parameter_type));
			param = ir_param_at(gen->func, number);
			set_parameter_slot_align(gen, param->slot, fe_type_align(gen->ctx, parameter_type));
			if (object != NULL)
				object->slot = param->slot + 1;

			continue;
		}

		/* A scalar arrives in a register, which is stored into the slot of the object. */
		number = ir_param_add(gen->func, ir_type, NULL);
		param = ir_param_at(gen->func, number);
		param->ext = ext_of(gen->ctx, parameter_type);

		/* A parameter with no name still takes its place in the argument list; its sizes are taken below with the others. */
		if (object == NULL)
			continue;

		/* A parameter of an old-style definition arrives promoted and is made the declared type. */
		object_type = object->type;
		incoming = ir_opd_vreg(param->vreg);
		incoming = bitint_normalize_operand(gen, incoming, parameter_type);
		parameter_vreg = convert_scalar(gen, incoming, parameter_type, object_type);
		converted = ir_opd_vreg(parameter_vreg);
		slot = local_slot(gen, object);
		address = emit_slot_address(gen, slot);
		align = fe_type_align(gen->ctx, object_type);
		is_volatile = type_is_volatile(object_type);
		object_ir = fe_type_ir(gen->ctx, object_type);
		set_address(&target, address, object_ir, 0, align, is_volatile);
		emit_store(gen, &target, target.type, converted);
	}

	/*
	 * The sizes are taken one parameter at a time.  The operand of a typeof
	 * in the specifiers comes first, whether or not the adjusted type is
	 * variably modified, then the size of the array the parameter was
	 * declared as, then the sizes in the adjusted type.
	 *
	 * Procedure referenced: [C23] 6.9.2p11, 6.7.3.6p4, [C99] 6.9.1p10.
	 */
	for (order = 0;
	     order < info->param_count;
	     order++) {
		index = order;
		if (function->param_entry_order != NULL)
			index = function->param_entry_order[order];

		object = NULL;
		if (index < function->param_count)
			object = function->params[index];

		status = gen_parameter_typeof(gen, index);
		if (status != 0)
			return -1;

		status = gen_parameter_dropped_length(gen, index);
		if (status != 0)
			return -1;

		/* A named parameter has the declared type; one with no name only the type a caller passes. */
		object_type = info->params[index].type;
		if (object != NULL)
			object_type = object->type;

		is_variable = fe_type_is_variably_modified(object_type);
		if (is_variable != 0) {
			status = gen_vla_evaluate(gen, object_type, object, 0);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: the parameters are in their slots. */
	return 0;
}

/* Returns from the end of a function that was left without a return statement. */
static void
gen_function_exit(
	struct fe_irgen *gen)
{
	const struct fe_type *return_type;
	struct ir_operand zero;
	struct zc_fp zero_value;
	enum ir_type ir_type;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	int is_float;

	return_type = gen->function->type->base;
	ir_type = fe_type_ir(gen->ctx, return_type);
	current_block(gen);

	/* A void function just returns. */
	if (ir_type == IR_VOID) {
		ir_emit_ret(&gen->builder, ir_opd_none());
		return;
	}

	/* Falling off the end of a function gives a value that must not be used; zero is the choice made here. */
	if (ir_type == IR_BLK) {
		size = fe_type_size(gen->ctx, return_type, &gen->builder.loc);
		align = fe_type_align(gen->ctx, return_type);
		slot = temporary_slot(gen, size, align);
		zero = emit_slot_address(gen, slot);
		if (size != 0)
			ir_emit_memset(&gen->builder, zero, ir_opd_imm(0), size, align);

		ir_emit_ret(&gen->builder, zero);
		return;
	}

	is_float = is_float_type(return_type);
	if (is_float != 0) {
		memset(&zero_value, 0, sizeof(zero_value));
		zero_value.kind = ZC_FP_ZERO;
		zero = float_constant(gen, return_type, &zero_value);
		ir_emit_ret(&gen->builder, zero);
		return;
	}

	/* A zero of the return type; for main this is the int 0, which is the useful status. */
	ir_emit_ret(&gen->builder, ir_opd_imm(0));
}

/* Evaluates a full expression for its effects; its temporaries end with it (C11 6.2.4p8). */
static int
gen_full_expression(
	struct fe_irgen *gen,
	const struct fe_expr *expr)
{
	uint32_t outer_scope;
	int status;

	outer_scope = gen->builder.scope;
	gen->builder.scope = open_scope(gen);
	status = gen_expression_statement(gen, expr);
	gen->builder.scope = outer_scope;
	return status;
}

/* Generates the items of a compound statement in order. */
static int
gen_compound(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	ir_vreg saved_stack;
	uint32_t outer_scope;
	uint32_t outer_block_scope;
	unsigned index;
	unsigned base;
	int status;
	int failed;

	/* The arrays declared from here on end with the block. */
	base = (unsigned)gen->vla_saves.count;

	/* The block is a scope: its objects and temporaries end with it (C11 6.2.4p6). */
	outer_scope = gen->builder.scope;
	outer_block_scope = gen->block_scope;
	gen->builder.scope = open_scope(gen);
	gen->block_scope = gen->builder.scope;

	/* Each declaration and statement of the block, in order. */
	failed = 0;
	for (index = 0;
	     index < stmt->item_count;
	     index++) {
		status = fe_irgen_stmt(gen, stmt->items[index]);
		if (status != 0)
			failed = 1;
	}

	/* Leaving the block gives back the stack taken by the arrays it declared (C99 6.2.4p5). */
	if (gen->vla_saves.count > base) {
		saved_stack = *(ir_vreg *)zc_vec_at(&gen->vla_saves, base);
		gen_vla_scope_exit(gen, saved_stack);
		zc_vec_truncate(&gen->vla_saves, base);
	}

	/* The code after the block belongs to the enclosing one again. */
	gen->builder.scope = outer_scope;
	gen->block_scope = outer_block_scope;

	if (failed != 0)
		return -1;

	/* Succeeded: the block is generated. */
	return 0;
}

/*
 * Generates a statement expression: the items of its block in order, and
 * the value of the last expression statement when the typing found one.
 * The labels on that statement are entered before the value is read, and
 * the null statements after it do nothing.
 *
 * An aggregate value is copied into a temporary before the block ends, so
 * that it outlives the objects of the block and the arrays of variable
 * length the block gives back.
 */
static int
gen_statement_expression(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	const struct fe_stmt *body;
	const struct fe_stmt *last;
	struct ir_operand copy;
	struct ir_operand source;
	ir_vreg saved_stack;
	uint64_t size;
	unsigned align;
	unsigned count;
	unsigned index;
	unsigned base;
	uint32_t outer_scope;
	uint32_t outer_block_scope;
	uint32_t slot;
	int status;
	int failed;

	set_none(value);
	body = expr->body;

	/* The arrays declared from here on end with the block. */
	base = (unsigned)gen->vla_saves.count;

	/* The block of the statement expression is a scope, as any block is. */
	outer_scope = gen->builder.scope;
	outer_block_scope = gen->block_scope;
	gen->builder.scope = open_scope(gen);
	gen->block_scope = gen->builder.scope;

	/* The items before the value run as statements; the value is the item the typing chose. */
	count = body->item_count;
	if (expr->left != NULL)
		count = expr->value_item;

	failed = 0;
	for (index = 0;
	     index < count;
	     index++) {
		status = fe_irgen_stmt(gen, body->items[index]);
		if (status != 0)
			failed = 1;
	}

	/* The value is read after the labels on its statement, and an aggregate is copied out of the block. */
	if (failed == 0 && expr->left != NULL) {
		last = body->items[expr->value_item];
		while (last->kind == FE_S_LABEL) {
			enter_label(gen, last->label);
			last = last->body;
		}

		gen->builder.loc = last->loc;
		status = fe_irgen_rvalue(gen, expr->left, value);
		if (status != 0)
			failed = 1;
	}

	/* The block ends here, so what follows is made in the enclosing scope and can not take the bytes of the block's objects. */
	gen->builder.scope = outer_scope;
	gen->block_scope = outer_block_scope;

	/* An aggregate value is copied into a temporary of the enclosing scope. */
	if (failed == 0 && expr->left != NULL) {
		if (value->kind == FE_VALUE_ADDRESS && value->type == IR_BLK) {
			size = fe_type_size(gen->ctx, expr->type, &expr->loc);
			align = fe_type_align(gen->ctx, expr->type);
			slot = temporary_slot(gen, size, align);
			copy = emit_slot_address(gen, slot);
			source = address_operand(gen, value);
			copy_aggregate(gen, copy, source, size, copy_align(align, value->align, 0), 0);
			set_address(value, copy, IR_BLK, 0, frame_slot_align(gen, align), 0);
		}
	}

	/* Leaving the block gives back the stack taken by the arrays it declared (C99 6.2.4p5). */
	if (gen->vla_saves.count > base) {
		saved_stack = *(ir_vreg *)zc_vec_at(&gen->vla_saves, base);
		gen_vla_scope_exit(gen, saved_stack);
		zc_vec_truncate(&gen->vla_saves, base);
	}

	if (failed != 0)
		return -1;

	/* Succeeded: the value, or nothing for a void statement expression. */
	return 0;
}

/*
 * Generates the initialization of one local object (C90 6.5.7).
 *
 * A static or external object is defined in the module already, so only
 * automatic objects are set up: the slot is made, an aggregate is zeroed first,
 * and each initial value is stored where the initializer put it.
 */
static int
gen_local_declaration(
	struct fe_irgen *gen,
	const struct fe_local_decl *decl)
{
	struct fe_symbol *symbol;
	struct fe_value discarded;
	uint32_t outer_scope;
	int is_variable_array;
	int is_variable;
	int is_zeroed;
	int status;

	symbol = decl->symbol;

	/*
	 * The operand of a typeof specifier whose type is variably modified is
	 * evaluated before the declaration it belongs to, and its value is not
	 * used.
	 *
	 * Procedure referenced: [C23] 6.7.3.6p4 (if the type of the operand is a
	 * variably modified type, the operand is evaluated).
	 */
	if (decl->typeof_expr != NULL) {
		status = fe_irgen_expr(gen, decl->typeof_expr, &discarded);
		if (status != 0)
			return -1;
	}

	/* A typedef name of a variably modified type is the one declaration of a typedef that has code: its sizes are taken here. */
	if (symbol->kind == FE_SYM_TYPEDEF) {
		is_variable = fe_type_is_variably_modified(symbol->type);
		if (is_variable == 0)
			return 0;

		status = gen_vla_declaration(gen, symbol, 0);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Only an object has anything to do here. */
	if (symbol->kind != FE_SYM_OBJECT)
		return 0;

	/* A variably modified object has its sizes evaluated where it is declared, and an array of variable length is allocated. */
	is_variable = fe_type_is_variably_modified(symbol->type);
	if (is_variable != 0) {
		is_variable_array = type_is_vla_array(symbol->type);
		is_zeroed = 0;
		if (is_variable_array != 0 && decl->init != NULL)
			is_zeroed = 1;

		status = gen_vla_declaration(gen, symbol, is_zeroed);
		if (status != 0)
			return -1;

		/* An array of variable length has only the empty initializer, which cleared its storage; a pointer to one goes on like any pointer. */
		is_variable_array = type_is_vla_array(symbol->type);
		if (is_variable_array != 0)
			return 0;
	}

	/* Only an automatic object has anything more to do here. */
	if (symbol->linkage != FE_LINK_NONE || symbol->storage == FE_SC_STATIC || symbol->storage == FE_SC_EXTERN)
		return 0;

	/* The object lives in a slot of its own, which an object with no initializer has to itself. */
	local_slot(gen, symbol);
	if (decl->init == NULL)
		return 0;

	/* The temporaries of the initializer end with it; a compound literal in it keeps the block's scope (C11 6.2.4p8, 6.5.2.5p5). */
	outer_scope = gen->builder.scope;
	gen->builder.scope = open_scope(gen);
	status = gen_initialization(gen, symbol, decl->init);
	gen->builder.scope = outer_scope;
	if (status != 0)
		return -1;

	/* Succeeded: the object is initialized. */
	return 0;
}

/*
 * Generates the stores of an initializer into the slot of an automatic object.
 *
 * The slot is made on first use.  The parts the initializer does not name are
 * zero, strings are copied, and each scalar part is stored where the
 * initializer put it, in offset order.
 */
static int
gen_initialization(
	struct fe_irgen *gen,
	struct fe_symbol *symbol,
	const struct fe_init *init)
{
	const struct fe_init_item *item;
	const struct fe_init_string *string;
	struct fe_value target;
	struct fe_value source;
	struct ir_operand base;
	struct ir_operand destination;
	struct ir_operand text;
	struct ir_operand stored;
	uint64_t size;
	unsigned align;
	unsigned item_align;
	unsigned index;
	uint32_t slot;
	uint32_t number;
	enum ir_type ir_type;
	int is_volatile;
	int status;

	/* The object lives in a slot of its own. */
	slot = local_slot(gen, symbol);

	base = emit_slot_address(gen, slot);
	align = fe_type_align(gen->ctx, symbol->type);
	is_volatile = type_is_volatile(symbol->type);

	/* The parts the initializer does not name are zero. */
	if (init->is_aggregate != 0) {
		size = fe_type_size(gen->ctx, init->type, &symbol->loc);
		if (size != 0)
			ir_emit_memset(&gen->builder, base, ir_opd_imm(0), size, align);
	}

	/* A string initializes a character array by its bytes. */
	for (index = 0;
	     index < init->strings.count;
	     index++) {
		string = (const struct fe_init_string *)init->strings.items + index;
		number = fe_irgen_string(gen->ctx, string->string);
		text = emit_global_address(gen, number, 0);
		destination = memory_address(gen, base, (int64_t)string->offset);
		copy_aggregate(gen, destination, text, string->length, string->string->element_size, 0);
	}

	/* Each scalar part is stored; a part that is a whole structure is copied. */
	for (index = 0;
	     index < init->item_count;
	     index++) {
		item = &init->items[index];
		status = fe_irgen_rvalue(gen, item->value, &source);
		if (status != 0)
			return -1;

		ir_type = fe_type_ir(gen->ctx, item->type);
		if (ir_type == IR_BLK) {
			size = fe_type_size(gen->ctx, item->type, &symbol->loc);
			destination = memory_address(gen, base, (int64_t)item->offset);
			text = address_operand(gen, &source);
			item_align = fe_type_align(gen->ctx, item->type);
			item_align = copy_align(item_align, reduce_align(align, (int64_t)item->offset), source.align);
			copy_aggregate(gen, destination, text, size, item_align, source.is_volatile);
			continue;
		}

		/* A bit-field part is merged into its unit. */
		if (item->bit_width != 0) {
			memset(&target, 0, sizeof(target));
			target.kind = FE_VALUE_BITFIELD;
			target.operand = base;
			target.type = unit_ir_type(item->bit_unit);
			target.offset = (int64_t)item->offset;
			target.align = reduce_align(align, (int64_t)item->offset);
			target.bit_offset = item->bit_offset;
			target.bit_width = item->bit_width;
			target.bit_signed = fe_type_bitfield_signed(gen->ctx, item->type);
			target.bit_type = ir_type;
			target.bit_avail = item->bit_avail;
			target.is_volatile = is_volatile;
			stored = write_lvalue(gen, &target, source.operand);
			ZC_UNUSED_PARAMETER(stored);
			continue;
		}

		item_align = reduce_align(align, (int64_t)item->offset);
		set_address(&target, base, ir_type, (int64_t)item->offset, item_align, is_volatile);
		emit_store(gen, &target, ir_type, source.operand);
	}

	/* Succeeded: the object is initialized. */
	return 0;
}

/* Generates a return statement (C90 6.6.6.4). */
static int
gen_return(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	const struct fe_type *return_type;
	struct fe_value value;
	struct ir_operand result;
	struct ir_operand copy;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	int status;

	/* A return with no value leaves a function that returns nothing, or a value that must not be used. */
	if (stmt->expr == NULL) {
		gen_function_exit(gen);
		return 0;
	}

	status = fe_irgen_rvalue(gen, stmt->expr, &value);
	if (status != 0)
		return -1;

	/* A scalar is returned by value, an aggregate by the address of its storage. */
	if (value.kind == FE_VALUE_NONE) {
		current_block(gen);
		ir_emit_ret(&gen->builder, ir_opd_none());
		return 0;
	}

	result = value.operand;
	if (value.kind == FE_VALUE_ADDRESS)
		result = address_operand(gen, &value);

	/*
	 * The code generators read a returned aggregate as an object of the
	 * alignment of the return type, so one of a lower alignment (a member of a
	 * packed structure) is copied to a temporary of that alignment first.
	 */
	if (value.kind == FE_VALUE_ADDRESS && value.type == IR_BLK) {
		return_type = gen->function->type->base;
		align = fe_type_align(gen->ctx, return_type);
		if (value.align != 0 && value.align < align) {
			size = fe_type_size(gen->ctx, return_type, &stmt->loc);
			slot = temporary_slot(gen, size, align);
			copy = emit_slot_address(gen, slot);
			copy_aggregate(gen, copy, result, size, value.align, 0);
			result = copy;
		}
	}

	current_block(gen);
	ir_emit_ret(&gen->builder, result);

	/* Succeeded: the block ends with the return. */
	return 0;
}


/* Ends the current block with a jump to target, unless the code before it already left the block. */
static void
branch_to(
	struct fe_irgen *gen,
	struct ir_block *target)
{
	/* After a jump or a return nothing falls through, so no jump is needed. */
	if (gen->builder.block == NULL)
		return;

	/* Makes the fall-through into the target explicit. */
	ir_emit_br(&gen->builder, target);
}

/* Opens a loop or a switch: break leaves to leave_block and continue goes to continue_block (NULL for a switch). */
static void
enter_jump_scope(
	struct fe_irgen *gen,
	struct ir_block *leave_block,
	struct ir_block *continue_block)
{
	struct ir_block **slot;
	unsigned *depth;

	/* The innermost break target is the last one. */
	slot = zc_vec_push(&gen->break_blocks);
	*slot = leave_block;

	/* A break leaves the variable length arrays declared after this point, so it remembers how many were in scope. */
	depth = zc_vec_push(&gen->break_vla_depths);
	*depth = (unsigned)gen->vla_saves.count;

	/* A switch does not take continue; the loop around it keeps its own target. */
	if (continue_block == NULL)
		return;

	slot = zc_vec_push(&gen->continue_blocks);
	*slot = continue_block;

	/* A continue starts the next pass with only the arrays that were in scope when the loop began. */
	depth = zc_vec_push(&gen->continue_vla_depths);
	*depth = (unsigned)gen->vla_saves.count;
}

/* Closes what enter_jump_scope opened. */
static void
leave_jump_scope(
	struct fe_irgen *gen,
	int has_continue)
{
	/* Drops the innermost break target and the depth it kept. */
	zc_vec_truncate(&gen->break_blocks, gen->break_blocks.count - 1);
	zc_vec_truncate(&gen->break_vla_depths, gen->break_vla_depths.count - 1);

	/* A loop also drops its continue target and the depth it kept. */
	if (has_continue != 0) {
		zc_vec_truncate(&gen->continue_blocks, gen->continue_blocks.count - 1);
		zc_vec_truncate(&gen->continue_vla_depths, gen->continue_vla_depths.count - 1);
	}
}

/* Generates an if statement (C90 6.6.4.1). */
static int
gen_if(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *then_block;
	struct ir_block *else_block;
	struct ir_block *join_block;
	int status;

	/* The blocks of the arms and the block where they meet; without an else the false branch goes straight to the join. */
	then_block = new_block(gen);
	join_block = new_block(gen);
	else_block = join_block;
	if (stmt->else_body != NULL)
		else_block = new_block(gen);

	/* Branches on the condition. */
	status = fe_irgen_condition(gen, stmt->expr, then_block, else_block);
	if (status != 0)
		return -1;

	/* Generates the statement that runs when the condition holds. */
	start_block(gen, then_block);
	status = fe_irgen_stmt(gen, stmt->body);
	if (status != 0)
		return -1;

	branch_to(gen, join_block);

	/* Generates the else arm. */
	if (stmt->else_body != NULL) {
		start_block(gen, else_block);
		status = fe_irgen_stmt(gen, stmt->else_body);
		if (status != 0)
			return -1;

		branch_to(gen, join_block);
	}

	/* The code after the statement goes where the arms meet. */
	start_block(gen, join_block);

	/* Succeeded: the if statement is generated. */
	return 0;
}

/* Generates a while statement (C90 6.6.5.1): the condition is tested before each pass. */
static int
gen_while(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *condition_block;
	struct ir_block *body_block;
	struct ir_block *exit_block;
	int status;

	/* The test, the body and the place after the loop. */
	condition_block = new_block(gen);
	body_block = new_block(gen);
	exit_block = new_block(gen);

	/* Enters the loop at its test. */
	branch_to(gen, condition_block);
	start_block(gen, condition_block);
	status = fe_irgen_condition(gen, stmt->expr, body_block, exit_block);
	if (status != 0)
		return -1;

	/* Generates the body, where break leaves the loop and continue goes back to the test. */
	enter_jump_scope(gen, exit_block, condition_block);
	start_block(gen, body_block);
	status = fe_irgen_stmt(gen, stmt->body);
	leave_jump_scope(gen, 1);
	if (status != 0)
		return -1;

	/* The next pass tests the condition again. */
	branch_to(gen, condition_block);

	/* The code after the loop goes after the test fails. */
	start_block(gen, exit_block);

	/* Succeeded: the while statement is generated. */
	return 0;
}

/* Generates a do statement (C90 6.6.5.2): the body runs once before the first test. */
static int
gen_do(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *body_block;
	struct ir_block *condition_block;
	struct ir_block *exit_block;
	int status;

	/* The body, the test after it and the place after the loop. */
	body_block = new_block(gen);
	condition_block = new_block(gen);
	exit_block = new_block(gen);

	/* Enters the loop at its body. */
	branch_to(gen, body_block);

	/* Generates the body, where continue goes to the test that follows it. */
	enter_jump_scope(gen, exit_block, condition_block);
	start_block(gen, body_block);
	status = fe_irgen_stmt(gen, stmt->body);
	leave_jump_scope(gen, 1);
	if (status != 0)
		return -1;

	/* The body falls into the test. */
	branch_to(gen, condition_block);

	/* Tests the condition, and runs the body again when it holds. */
	start_block(gen, condition_block);
	status = fe_irgen_condition(gen, stmt->expr, body_block, exit_block);
	if (status != 0)
		return -1;

	/* The code after the loop goes after the test fails. */
	start_block(gen, exit_block);

	/* Succeeded: the do statement is generated. */
	return 0;
}

/* Generates a for statement (C90 6.6.5.3). */
static int
gen_for(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *condition_block;
	struct ir_block *body_block;
	struct ir_block *step_block;
	struct ir_block *exit_block;
	struct ir_block *continue_block;
	int status;

	/* A declaration in the first clause is a C99 form with a scope of its own. */
	if (stmt->init_decl != NULL) {
		status = gen_for_decl(gen, stmt);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Runs the first clause once, for its effects. */
	if (stmt->expr != NULL) {
		status = gen_full_expression(gen, stmt->expr);
		if (status != 0)
			return -1;
	}

	/* Without a condition the loop never ends by itself, so the body is the head of the loop. */
	body_block = new_block(gen);
	exit_block = new_block(gen);
	condition_block = body_block;
	if (stmt->cond != NULL)
		condition_block = new_block(gen);

	/* A continue runs the step when there is one, and otherwise goes to the head of the loop. */
	continue_block = condition_block;
	step_block = NULL;
	if (stmt->step != NULL) {
		step_block = new_block(gen);
		continue_block = step_block;
	}

	/* Enters the loop at its head. */
	branch_to(gen, condition_block);

	/* Tests the second clause before each pass. */
	if (stmt->cond != NULL) {
		start_block(gen, condition_block);
		status = fe_irgen_condition(gen, stmt->cond, body_block, exit_block);
		if (status != 0)
			return -1;
	}

	/* Generates the body, where break leaves the loop. */
	enter_jump_scope(gen, exit_block, continue_block);
	start_block(gen, body_block);
	status = fe_irgen_stmt(gen, stmt->body);
	leave_jump_scope(gen, 1);
	if (status != 0)
		return -1;

	/* The body falls into the step, or straight back to the head. */
	branch_to(gen, continue_block);

	/* Runs the third clause after each pass and goes back to the head. */
	if (step_block != NULL) {
		start_block(gen, step_block);
		status = gen_full_expression(gen, stmt->step);
		if (status != 0)
			return -1;

		branch_to(gen, condition_block);
	}

	/* The code after the loop goes after the test fails. */
	start_block(gen, exit_block);

	/* Succeeded: the for statement is generated. */
	return 0;
}

/*
 * Generates a switch statement with its case table (C90 6.6.4.2).
 *
 * The case values were converted to the promoted type of the controlling
 * expression by the parser; the table holds them as unsigned bit patterns of
 * that type's width.  Each case and default statement finds its block through
 * the entry the parser kept, so the body can be generated in source order, a
 * case label falling through from the code before it.
 */
static int
gen_switch(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct fe_switch_info *info;
	struct fe_switch_info *outer_switch;
	struct fe_case *entry;
	struct fe_value value;
	struct ir_switch *table;
	struct ir_block *exit_block;
	struct ir_block *case_block;
	struct ir_operand control;
	enum ir_type control_ir;
	unsigned width;
	size_t entry_count;
	size_t index;
	unsigned case_count;
	unsigned position;
	unsigned rows;
	unsigned offset;
	int status;

	info = stmt->switch_info;

	/* Evaluates the controlling expression in the promoted type. */
	status = fe_irgen_rvalue(gen, stmt->expr, &value);
	if (status != 0)
		return -1;

	control = convert_operand(gen, value.operand, stmt->expr->type, info->control_type);
	control_ir = fe_type_ir(gen->ctx, info->control_type);
	width = ir_type_size(control_ir) * 8;

	/* The table has a row for each value of each case, except for the ranges tested by comparisons. */
	entry_count = info->cases.count;
	case_count = 0;
	for (index = 0;
	     index < entry_count;
	     index++) {
		entry = zc_vec_at(&info->cases, index);
		rows = case_rows(entry, width, case_count);
		case_count += rows;
	}

	table = ir_switch_new(gen->module, case_count);
	exit_block = new_block(gen);
	table->default_block = exit_block->index;

	/* The comparisons of the ranges without rows go into the current block and the ones that follow it. */
	current_block(gen);

	/* Gives each case its block, and records it where the case statement will look for it. */
	position = 0;
	for (index = 0;
	     index < entry_count;
	     index++) {
		entry = zc_vec_at(&info->cases, index);
		case_block = new_block(gen);
		entry->block = case_block->index + 1;
		if (entry->is_default != 0) {
			table->default_block = case_block->index;
			continue;
		}

		/* An empty range is reached only by the code above its label. */
		if (entry->is_empty != 0)
			continue;

		rows = case_rows(entry, width, position);
		if (rows == 0) {
			gen_range_test(gen, control_ir, control, entry, case_block);
			continue;
		}

		for (offset = 0;
		     offset < rows;
		     offset++) {
			table->cases[position].value = zc_int_wrap(entry->value + offset, width, 0);
			table->cases[position].block = case_block->index;
			position++;
		}
	}

	sort_switch_cases(table);

	/* Ends the current block with the multi-way branch. */
	current_block(gen);
	ir_emit_switch(&gen->builder, control_ir, control, table);

	/* Generates the body, where break leaves the switch. */
	outer_switch = gen->current_switch;
	gen->current_switch = info;
	enter_jump_scope(gen, exit_block, NULL);
	status = fe_irgen_stmt(gen, stmt->body);
	leave_jump_scope(gen, 0);
	gen->current_switch = outer_switch;
	if (status != 0)
		return -1;

	/* The end of the body falls out of the switch. */
	branch_to(gen, exit_block);
	start_block(gen, exit_block);

	/* Succeeded: the switch statement is generated. */
	return 0;
}

/*
 * The switch table rows a case takes when rows_used rows are taken before it:
 * one for a case of one value, the length of a short range, and none for the
 * default, an empty range, or a range that is tested by a comparison instead.
 */
static unsigned
case_rows(
	const struct fe_case *entry,
	unsigned width,
	unsigned rows_used)
{
	uint64_t span;
	unsigned rows;

	/* Neither the default nor an empty range has a value. */
	if (entry->is_default != 0 || entry->is_empty != 0)
		return 0;

	/* The values from the lower end to the upper one, counted in the controlling type. */
	span = zc_int_wrap(entry->last - entry->value, width, 0);
	if (span == 0)
		return 1;

	/* A long range is compared, and so is one that would make the table too long. */
	if (span >= SWITCH_RANGE_ROWS_MAX)
		return 0;

	rows = (unsigned)span + 1U;
	if (rows_used + rows > SWITCH_ROWS_MAX)
		return 0;

	/* Succeeded: one row for each value. */
	return rows;
}

/*
 * Branches to the block of a range case when the control value is inside the
 * range, and goes on in a new block when it is not: the value is inside when
 * its distance above the lower end, as unsigned, is at most the length of the
 * range.
 */
static void
gen_range_test(
	struct fe_irgen *gen,
	enum ir_type type,
	struct ir_operand control,
	const struct fe_case *entry,
	struct ir_block *case_block)
{
	struct ir_block *next;
	struct ir_operand distance;
	struct ir_operand inside;
	unsigned width;
	uint64_t low;
	uint64_t span;

	width = ir_type_size(type) * 8;
	low = zc_int_wrap(entry->value, width, 0);
	span = zc_int_wrap(entry->last - entry->value, width, 0);
	next = new_block(gen);

	/* The subtraction wraps in the controlling type, so one unsigned comparison tests both ends. */
	distance = emit_binary(gen, IR_SUB, type, control, immediate(type, low));
	inside = emit_compare(gen, IR_ICMP, IR_ULE, type, distance, immediate(type, span));
	current_block(gen);
	ir_emit_cbr(&gen->builder, inside, case_block, next);
	start_block(gen, next);
}

/* Generates a case or default label: the code before it falls into its block. */
static int
gen_case(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *block;
	int status;

	/* The parser gives every case of a switch an entry; one without is outside any switch and was reported. */
	if (stmt->case_entry == NULL || stmt->case_entry->block == 0)
		zc_internal_error(__FILE__, __LINE__, "a case label without a switch table");

	/* The statement after the label starts the case's block, which the switch jumps to. */
	block = ir_block_at(gen->func, stmt->case_entry->block - 1);
	branch_to(gen, block);
	start_block(gen, block);

	/* Generates the statement the label is on. */
	status = fe_irgen_stmt(gen, stmt->body);
	if (status != 0)
		return -1;

	/* Succeeded: the labeled statement is generated. */
	return 0;
}

/* Generates a goto (C90 6.6.6.1). */
static int
gen_goto(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct ir_block *target;
	unsigned goto_depth;
	unsigned label_depth;
	int status;

	/* A goto * jumps to a label by the address it holds. */
	if (stmt->label == NULL) {
		status = gen_computed_goto(gen, stmt);
		return status;
	}

	/* How many variable length arrays are in scope at the goto and at the label (none when no node). */
	goto_depth = 0;
	if (stmt->vla_scope != NULL)
		goto_depth = stmt->vla_scope->depth;

	label_depth = 0;
	if (stmt->label->vla_scope != NULL)
		label_depth = stmt->label->vla_scope->depth;

	/* The two counts the parser and this pass keep must agree, or the stack would be restored to the wrong place. */
	if (goto_depth != gen->vla_saves.count)
		zc_internal_error(__FILE__, __LINE__, "the variable length array scopes of the parser and the code generator differ");

	/* A jump out of the scope of an array gives its stack back; a jump to the same scope keeps it. */
	if (goto_depth > label_depth)
		gen_vla_restore_to(gen, label_depth);

	/* Jumps to the block of the label, which is made at the first mention. */
	target = label_block(gen, stmt->label);
	current_block(gen);
	ir_emit_br(&gen->builder, target);

	/* Succeeded: the block ends with the jump. */
	return 0;
}

/*
 * Generates the address of a label: the address of its function plus the
 * number the label has in the function.
 */
static int
gen_label_address(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand address;
	uint32_t number;

	number = fe_irgen_symbol(gen->ctx, expr->symbol->label_function);
	address = emit_global_address(gen, number, (int64_t)expr->symbol->label_ordinal);
	set_scalar(value, address_ir_type(gen), address);

	/* Succeeded: the address of the label. */
	return 0;
}

/*
 * Generates goto * (GNU): the pointer minus the address of the function is the
 * number of a label whose address was taken, and a switch jumps to its block.
 *
 * Any other value is not the address of a label, so it is a place control never
 * reaches.  A jump out of the scope of a variable length array gives its stack
 * back, in a block of its own for each label.
 *
 * The goto * statements with the same variable length arrays in scope share
 * the block of the switch: each hands its pointer to the block in a register
 * and jumps there, and the first of them makes the block.
 */
static int
gen_computed_goto(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct fe_goto_dispatch *dispatch;
	struct fe_goto_dispatch made;
	struct fe_value value;
	struct fe_symbol *label;
	struct ir_switch *table;
	struct ir_operand base;
	struct ir_operand number;
	struct ir_block *block;
	enum ir_type type;
	unsigned goto_depth;
	unsigned label_depth;
	unsigned index;
	unsigned count;
	int status;

	status = fe_irgen_rvalue(gen, stmt->expr, &value);
	if (status != 0)
		return -1;

	count = gen->function->addr_label_count;
	goto_depth = 0;
	if (stmt->vla_scope != NULL)
		goto_depth = stmt->vla_scope->depth;

	if (goto_depth != gen->vla_saves.count)
		zc_internal_error(__FILE__, __LINE__, "the variable length array scopes of the parser and the code generator differ");

	/* A block made by an earlier goto * with the same arrays in scope takes the pointer and the jump. */
	type = address_ir_type(gen);
	dispatch = find_goto_dispatch(gen);
	if (dispatch != NULL) {
		emit_copy_to(gen, dispatch->target, type, value.operand);
		current_block(gen);
		ir_emit_br(&gen->builder, dispatch->block);

		/* Succeeded: the block ends with the jump. */
		return 0;
	}

	/* The first one makes the block, while the arrays in scope are those of every jump to it. */
	made.vla_depth = goto_depth;
	made.vla_saved = 0;
	if (goto_depth != 0)
		made.vla_saved = *(ir_vreg *)zc_vec_at(&gen->vla_saves, goto_depth - 1);

	made.target = new_vreg(gen, type);
	made.block = new_block(gen);
	dispatch = zc_vec_push(&gen->goto_dispatches);
	*dispatch = made;
	emit_copy_to(gen, made.target, type, value.operand);
	current_block(gen);
	ir_emit_br(&gen->builder, made.block);
	start_block(gen, made.block);

	/* The number of the label is the distance from the function. */
	base = emit_global_address(gen, fe_irgen_symbol(gen->ctx, gen->function->symbol), 0);
	number = emit_binary(gen, IR_SUB, type, ir_opd_vreg(made.target), base);

	/* The cases are the numbers 1 to count, which is the order the table needs. */
	table = ir_switch_new(gen->module, count);
	block = new_block(gen);
	table->default_block = block->index;
	for (index = 0; index < count; index++) {
		label = gen->function->addr_label_list[index];
		label_depth = 0;
		if (label->vla_scope != NULL)
			label_depth = label->vla_scope->depth;

		/* A label in an enclosing scope needs the stack restored first. */
		if (goto_depth > label_depth)
			block = new_block(gen);
		else
			block = label_block(gen, label);

		table->cases[index].value = label->label_ordinal;
		table->cases[index].block = block->index;
	}

	current_block(gen);
	ir_emit_switch(&gen->builder, type, number, table);

	/* The default block ends in a place that control never reaches. */
	block = ir_block_at(gen->func, table->default_block);
	start_block(gen, block);
	ir_emit_unreachable(&gen->builder);

	/* The blocks that restore the stack end with the jump to the label. */
	for (index = 0; index < count; index++) {
		label = gen->function->addr_label_list[index];
		label_depth = 0;
		if (label->vla_scope != NULL)
			label_depth = label->vla_scope->depth;

		if (goto_depth <= label_depth)
			continue;

		block = ir_block_at(gen->func, table->cases[index].block);
		start_block(gen, block);
		gen_vla_restore_to(gen, label_depth);
		ir_emit_br(&gen->builder, label_block(gen, label));
	}

	/* Succeeded: the block ends with the jump. */
	return 0;
}

/*
 * Reports the labels a goto * may jump to that have no code: 0, or -1 after a
 * diagnostic.
 *
 * An operand that is not evaluated (of sizeof, typeof or an assumption, or an
 * association that _Generic does not select) may be a statement expression
 * with labels in it.  Such a label is never generated, so the block the
 * switch of a goto * made for it is still empty.
 */
static int
check_goto_labels(
	const struct fe_irgen *gen)
{
	const struct fe_symbol *label;
	const struct ir_block *block;
	unsigned index;
	uint32_t inst_count;
	int failed;

	/* Without a goto * the address of a label is only a value. */
	if (gen->goto_dispatches.count == 0)
		return 0;

	/* Looks at the block of each label whose address was taken. */
	failed = 0;
	for (index = 0; index < gen->function->addr_label_count; index++) {
		label = gen->function->addr_label_list[index];
		if (label->label_block == 0)
			continue;

		block = ir_block_at(gen->func, label->label_block - 1);
		inst_count = ir_inst_count(block);
		if (inst_count == 0) {
			zc_error(gen->ctx->diag, &label->loc, "'goto *' may jump to the label '%s', which is in an expression that is not evaluated", label->name);
			failed = 1;
		}
	}

	/* Reports whether any of them has no code. */
	if (failed != 0)
		return -1;

	/* Succeeded: every label can be reached. */
	return 0;
}

/* Returns the block the goto * statements jump through with the variable length arrays now in scope, or NULL before it is made. */
static struct fe_goto_dispatch *
find_goto_dispatch(
	struct fe_irgen *gen)
{
	struct fe_goto_dispatch *dispatch;
	unsigned depth;
	unsigned index;

	/* The same innermost saved position means the same arrays, since the outer ones were in scope when it was saved. */
	depth = (unsigned)gen->vla_saves.count;
	for (index = 0; index < gen->goto_dispatches.count; index++) {
		dispatch = zc_vec_at(&gen->goto_dispatches, index);
		if (dispatch->vla_depth != depth)
			continue;

		if (depth == 0 || dispatch->vla_saved == *(ir_vreg *)zc_vec_at(&gen->vla_saves, depth - 1))
			return dispatch;
	}

	/* Not made yet. */
	return NULL;
}

/* Generates a labeled statement: the code before it falls into the label's block. */
static int
gen_label(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	int status;

	enter_label(gen, stmt->label);

	/* Generates the statement the label is on. */
	status = fe_irgen_stmt(gen, stmt->body);
	if (status != 0)
		return -1;

	/* Succeeded: the labeled statement is generated. */
	return 0;
}

/* Starts the block of a label, into which the code before it falls. */
static void
enter_label(
	struct fe_irgen *gen,
	struct fe_symbol *label)
{
	struct ir_block *block;

	/* The label's block, made earlier if a goto came first. */
	block = label_block(gen, label);
	branch_to(gen, block);
	start_block(gen, block);
}

/* Generates break or continue (C90 6.6.6.2, 6.6.6.3): a jump to the innermost target. */
static int
gen_break_continue(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct zc_vec *targets;
	struct zc_vec *depths;
	struct ir_block *target;
	unsigned depth;

	/* A break leaves the innermost loop or switch; a continue goes to the innermost loop's next pass. */
	targets = &gen->continue_blocks;
	depths = &gen->continue_vla_depths;
	if (stmt->kind == FE_S_BREAK) {
		targets = &gen->break_blocks;
		depths = &gen->break_vla_depths;
	}

	/* The parser refused a jump outside a loop or a switch. */
	if (targets->count == 0)
		zc_internal_error(__FILE__, __LINE__, "a break or continue without a target");

	/* The arrays declared inside the loop or the switch end with the jump, so their stack is given back first. */
	depth = *(unsigned *)zc_vec_at(depths, depths->count - 1);
	gen_vla_restore_to(gen, depth);

	/* Jumps to the innermost target. */
	target = *(struct ir_block **)zc_vec_at(targets, targets->count - 1);
	current_block(gen);
	ir_emit_br(&gen->builder, target);

	/* Succeeded: the block ends with the jump. */
	return 0;
}

/* Returns the block of a label, making it at the first mention (by a goto or by the label itself). */
static struct ir_block *
label_block(
	struct fe_irgen *gen,
	struct fe_symbol *label)
{
	struct ir_block *block;

	/* A block made before is the label's one block; its number is kept in the symbol. */
	if (label->label_block != 0) {
		block = ir_block_at(gen->func, label->label_block - 1);
		return block;
	}

	/* The first mention makes the block and remembers it. */
	block = new_block(gen);
	label->label_block = block->index + 1;

	/* Succeeded: the new block. */
	return block;
}

/* Sorts a switch table's cases by value as unsigned, as the IR requires. */
static void
sort_switch_cases(
	struct ir_switch *table)
{
	struct ir_case moved;
	unsigned index;
	unsigned position;

	/* Inserts each row into the sorted rows before it. */
	for (index = 1;
	     index < table->case_count;
	     index++) {
		moved = table->cases[index];
		position = index;
		while (position > 0 && table->cases[position - 1].value > moved.value) {
			table->cases[position] = table->cases[position - 1];
			position--;
		}

		table->cases[position] = moved;
	}
}

/*
 * Generates a compound literal inside a function (C99 6.5.2.5).
 *
 * The literal's object is automatic: its slot is initialized each time the
 * expression is evaluated, and the slot is one for the whole function, so a
 * literal reached again by a loop or a goto reuses the same object (6.5.2.5
 * example 8).  The value is the address of the slot.
 */
static int
gen_compound_literal(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_symbol *object;
	struct ir_operand address;
	enum ir_type ir_type;
	unsigned align;
	uint32_t slot;
	int is_volatile;
	int status;

	object = expr->literal_object;

	/* A literal outside every function was replaced by the name of its object when it was typed. */
	if (object == NULL || expr->init == NULL || object->storage == FE_SC_STATIC)
		zc_internal_error(__FILE__, __LINE__, "a compound literal that is not in a function reached the code generator");

	/* Stores the initial values into the slot. */
	status = gen_initialization(gen, object, expr->init);
	if (status != 0)
		return -1;

	/* The value is the object, as the name of an automatic object is. */
	slot = local_slot(gen, object);
	address = emit_slot_address(gen, slot);
	ir_type = fe_type_ir(gen->ctx, object->type);
	align = fe_type_align(gen->ctx, object->type);
	is_volatile = type_is_volatile(object->type);
	set_address(value, address, ir_type, 0, align, is_volatile);

	/* Succeeded: the address of the object. */
	return 0;
}

/*
 * Generates the declaration of an identifier of variably modified type.
 *
 * Procedure referenced: [C99] 6.7.5.2p5 (the size expression of a variable
 * length array is evaluated each time the declaration is reached and the
 * size does not change while the object lives), 6.7.7p3 (a typedef name's
 * size expressions are evaluated where the typedef is declared), 6.2.4p5
 * (the storage of a variable length array lasts until its block ends) and
 * 6.8.6.1p1 (the scope of the identifier begins at the declaration).
 *
 * Every such identifier saves the stack position once its sizes are
 * evaluated, where its scope begins, so that the count of saved positions
 * follows the nesting of the scopes the parser noted, also for a jump out
 * of a statement expression in a size expression.
 * An array of variable length then gets its storage with an allocation and
 * keeps the address in a slot of its own; a typedef and a pointer to such an
 * array keep only the sizes.  is_zeroed says that the array has an empty
 * initializer, so its storage is cleared after it is allocated ([C23]
 * 6.7.11p4, p11).
 */
static int
gen_vla_declaration(
	struct fe_irgen *gen,
	struct fe_symbol *symbol,
	int is_zeroed)
{
	struct fe_value holder;
	struct ir_operand size;
	struct ir_operand address;
	ir_vreg *saved_slot;
	ir_vreg saved_stack;
	ir_vreg storage;
	unsigned align;
	uint32_t slot;
	int is_variable_array;
	int status;

	/* A typedef, an object and a parameter own the sizes their declarators wrote; the others are read. */
	status = gen_vla_evaluate(gen, symbol->type, symbol, 0);
	if (status != 0)
		return -1;

	/* The scope begins after the declarator, so a jump out of a size expression counts only the scopes around it. */
	current_block(gen);
	saved_stack = ir_emit_stacksave(&gen->builder);
	saved_slot = zc_vec_push(&gen->vla_saves);
	*saved_slot = saved_stack;

	/* Only an array of variable length takes storage. */
	is_variable_array = type_is_vla_array(symbol->type);
	if (symbol->kind != FE_SYM_OBJECT || is_variable_array == 0)
		return 0;

	/* The whole size of the array is the value its type's size register holds. */
	status = vla_type_size(gen, symbol->type, NULL, 0, 0, &size);
	if (status != 0)
		return -1;

	/* The storage comes from the stack and is aligned as its elements and its declaration ask, up to the stack's own alignment. */
	align = vla_object_align(gen, symbol);
	storage = ir_emit_alloca(&gen->builder, size, align);

	/* An empty initializer gives every byte of the array the value zero. */
	if (is_zeroed != 0)
		gen_zero_bytes(gen, ir_opd_vreg(storage), size);

	/* The address is kept in a slot of the object so that every use reads the one allocated by the latest declaration. */
	slot = temporary_slot(gen, ir_type_size(address_ir_type(gen)), ir_type_size(address_ir_type(gen)));
	symbol->slot = slot + 1;

	/* The array's address is read wherever its name is used, so the slot that keeps it shares its bytes with none. */
	ir_slot_at(gen->func, slot)->scope = 0;
	address = emit_slot_address(gen, slot);
	set_address(&holder, address, address_ir_type(gen), 0, ir_type_size(address_ir_type(gen)), 0);
	emit_store(gen, &holder, address_ir_type(gen), ir_opd_vreg(storage));

	/* Succeeded: the array has its storage. */
	return 0;
}

/*
 * Clears size bytes at base, where size is known only when the code runs.
 *
 * The memory-fill instruction takes a size that is a constant of the
 * instruction, so a size held in a register is cleared by a loop of byte
 * stores that counts up to it.
 *
 * Procedure referenced: [C23] 6.7.11p11 (an object initialized with an empty
 * initializer is subject to default initialization: arithmetic and pointer
 * parts are zero, and padding is zero bits).
 */
static void
gen_zero_bytes(
	struct fe_irgen *gen,
	struct ir_operand base,
	struct ir_operand size)
{
	struct fe_value target;
	struct ir_block *head_block;
	struct ir_block *body_block;
	struct ir_block *done_block;
	struct ir_operand condition;
	struct ir_operand address;
	struct ir_operand next;
	ir_vreg counter;
	enum ir_type address_type;

	address_type = address_ir_type(gen);

	/* The counter starts at the first byte. */
	counter = new_vreg(gen, address_type);
	current_block(gen);
	emit_copy_to(gen, counter, address_type, immediate(address_type, 0));

	head_block = new_block(gen);
	body_block = new_block(gen);
	done_block = new_block(gen);
	branch_to(gen, head_block);

	/* The loop goes on while the counter is below the size. */
	start_block(gen, head_block);
	condition = emit_compare(gen, IR_ICMP, IR_ULT, address_type, ir_opd_vreg(counter), size);
	current_block(gen);
	ir_emit_cbr(&gen->builder, condition, body_block, done_block);

	/* Each round clears the byte the counter names and counts one more. */
	start_block(gen, body_block);
	address = emit_binary(gen, IR_ADD, address_type, base, ir_opd_vreg(counter));
	set_address(&target, address, IR_I8, 0, 1, 0);
	emit_store(gen, &target, IR_I8, immediate(IR_I8, 0));
	next = emit_binary(gen, IR_ADD, address_type, ir_opd_vreg(counter), immediate(address_type, 1));
	emit_copy_to(gen, counter, address_type, next);
	branch_to(gen, head_block);

	/* The code after the array goes on from here. */
	start_block(gen, done_block);
}

/*
 * Generates the run-time size of a variably modified type, reading the size registers the declarations and type names filled.
 *
 * Procedure referenced: [C99] 6.5.3.4p2 (the size of a variable length array
 * type is its size at run time).
 */
static int
gen_vla_sizeof(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct fe_value *value)
{
	struct ir_operand size;
	int status;

	/* The size is the register of the type's own node, or that of its elements times the length. */
	status = vla_type_size(gen, type, NULL, 0, 0, &size);
	if (status != 0)
		return -1;

	set_scalar(value, address_ir_type(gen), size);

	/* Succeeded: the size in bytes. */
	return 0;
}

/* Generates the stack restore at the end of a block with a variable length array. */
static void
gen_vla_scope_exit(
	struct fe_irgen *gen,
	ir_vreg saved_stack)
{
	/* The code after a jump is unreachable and has nothing to give back. */
	if (gen->builder.block == NULL)
		return;

	/* The stack goes back to where it was before the first array of the block. */
	ir_emit_stackrestore(&gen->builder, ir_opd_vreg(saved_stack));
}

/*
 * Gives back the stack taken by the arrays declared since depth arrays were in scope.
 *
 * Nothing is restored when no array was declared after that point.
 */
static void
gen_vla_restore_to(
	struct fe_irgen *gen,
	unsigned depth)
{
	ir_vreg saved_stack;

	/* A jump that leaves no array's scope has nothing to restore. */
	if (gen->vla_saves.count <= depth)
		return;

	/* The position saved before the first array that the jump leaves. */
	saved_stack = *(ir_vreg *)zc_vec_at(&gen->vla_saves, depth);
	current_block(gen);
	ir_emit_stackrestore(&gen->builder, ir_opd_vreg(saved_stack));
}

/* Tells whether a type is an array of variable length: 1 or 0. */
static int
type_is_vla_array(
	const struct fe_type *type)
{
	/* Only an array type can be one, and the parser marked those whose size is not constant. */
	if (type->kind == FE_TY_ARRAY && type->is_vla != 0)
		return 1;

	/* Any other type has a size known at translation time. */
	return 0;
}

/* Returns the alignment of the storage of an array of variable length: that of its elements, at most the stack's. */
static unsigned
vla_element_align(
	struct fe_irgen *gen,
	const struct fe_type *type)
{
	const struct fe_type *element;
	unsigned align;

	/* The innermost element of a multidimensional array decides. */
	element = type;
	while (element->kind == FE_TY_ARRAY)
		element = element->base;

	align = fe_type_align(gen->ctx, element);
	if (align > 16)
		align = 16;

	/* Succeeded: the alignment. */
	return align;
}

/*
 * Returns the alignment of the storage of the array of variable length that
 * symbol declares: that of its elements, raised by the declaration's
 * _Alignas and aligned attribute, at most the stack's.
 *
 * Procedure referenced: [C11] 6.7.5p6 (the strictest alignment specifier of
 * a declaration gives the object its alignment) and 6.2.8p1 (the alignment
 * of an object is a requirement on its address).
 */
static unsigned
vla_object_align(
	struct fe_irgen *gen,
	const struct fe_symbol *symbol)
{
	unsigned align;

	/* The elements' alignment, then the stricter one the declaration may ask for. */
	align = vla_element_align(gen, symbol->type);
	if (symbol->alignas > align)
		align = symbol->alignas;

	if (symbol->attrs.aligned > align)
		align = symbol->attrs.aligned;

	/* A larger request was diagnosed with the declaration; the stack gives no more. */
	if (align > 16)
		align = 16;

	/* Succeeded: the alignment. */
	return align;
}

/*
 * Evaluates the size expressions of the variable length arrays in a type that its declaration owns.
 *
 * owner is the typedef, object or parameter whose declaration is evaluated,
 * or NULL for a type name in an expression: the nodes marked as the owner's
 * are evaluated and every other node is left to the declaration that owns
 * it.  A node that an expression's type borrowed has no owner; it is
 * evaluated here only when with_borrowed is set, since the operand that made
 * the type evaluated it already, except in a type name inside an expression,
 * whose operand nobody else evaluates.  The setting reaches the element
 * arrays below a node as well.
 */
static int
gen_vla_evaluate(
	struct fe_irgen *gen,
	const struct fe_type *type,
	const struct fe_symbol *owner,
	int with_borrowed)
{
	const struct fe_type *current;
	struct ir_operand size;
	int status;

	/* Follows the derivation from the outside in: pointers, arrays and the return type of a function. */
	current = type;
	while (current != NULL) {
		if (current->kind == FE_TY_ARRAY) {
			/* An array node of this declaration evaluates itself and the array nodes below it. */
			if (current->is_vla != 0 && current->vla_owner == owner && (with_borrowed != 0 || current->vla_borrowed == 0)) {
				status = vla_node_size(gen, current, owner, 1, with_borrowed, &size);
				if (status != 0)
					return -1;
			}

			/* The arrays that follow one another were covered by it. */
			while (current != NULL && current->kind == FE_TY_ARRAY)
				current = current->base;

			continue;
		}

		if (current->kind != FE_TY_POINTER && current->kind != FE_TY_FUNCTION)
			break;

		current = current->base;
	}

	/* Succeeded: every size of this declaration is in its register. */
	return 0;
}

/*
 * Returns the size of a type in bytes as an operand, evaluating the nodes the owner has when asked.
 *
 * A type that is not an array of variable length has a constant size.
 */
static int
vla_type_size(
	struct fe_irgen *gen,
	const struct fe_type *type,
	const struct fe_symbol *owner,
	int evaluate,
	int with_borrowed,
	struct ir_operand *size)
{
	uint64_t constant;
	int is_variable_array;
	int status;

	/* An array of variable length is measured by its node. */
	is_variable_array = type_is_vla_array(type);
	if (is_variable_array != 0) {
		status = vla_node_size(gen, type, owner, evaluate, with_borrowed, size);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Any other type has a size known now. */
	constant = fe_type_size(gen->ctx, type, &gen->builder.loc);
	*size = immediate(address_ir_type(gen), constant);

	/* Succeeded: the constant size. */
	return 0;
}

/*
 * Returns the size of one array of variable length as an operand.
 *
 * Procedure referenced: [C99] 6.7.5.2p4 and p5 (the size is the size of the
 * element times the value of the size expression, taken once where the
 * declaration is reached).  The node that is evaluated here writes its size
 * into a register kept in the node; one that is only read hands that
 * register back.
 */
static int
vla_node_size(
	struct fe_irgen *gen,
	const struct fe_type *node,
	const struct fe_symbol *owner,
	int evaluate,
	int with_borrowed,
	struct ir_operand *size)
{
	struct fe_value length;
	struct ir_operand count;
	struct ir_operand element;
	struct ir_operand product;
	struct fe_type *writable;
	ir_vreg vreg;
	int status;

	/* A node that is not the evaluator's own, or a borrowed one that is not asked for, is read from the register its declaration or operand filled. */
	if (evaluate == 0 || node->vla_owner != owner || (with_borrowed == 0 && node->vla_borrowed != 0)) {
		status = vla_read_size(gen, node, size);
		if (status != 0)
			return -1;

		return 0;
	}

	/* An array whose size is * has no expression to evaluate; the declaration of such an array in a function body was refused. */
	if (node->vla_length == NULL) {
		zc_error(gen->ctx->diag, &gen->builder.loc, "the size of a variable length array is not known");
		return -1;
	}

	/* The length is evaluated first and brought to the type that sizes are counted in. */
	status = fe_irgen_rvalue(gen, node->vla_length, &length);
	if (status != 0)
		return -1;

	count = convert_operand(gen, length.operand, node->vla_length->type, gen->ctx->size_type);

	/* The element's size follows, evaluating the arrays below this one. */
	status = vla_type_size(gen, node->base, owner, evaluate, with_borrowed, &element);
	if (status != 0)
		return -1;

	/* The size of the whole array is the element's size times the count. */
	product = emit_binary(gen, IR_MUL, address_ir_type(gen), element, count);

	/* The node keeps one register for its size; a declaration reached again writes the same one. */
	writable = (struct fe_type *)node;
	if (writable->vla_size_vreg == 0) {
		vreg = new_vreg(gen, address_ir_type(gen));
		writable->vla_size_vreg = vreg + 1;
	}

	vreg = writable->vla_size_vreg - 1;
	emit_copy_to(gen, vreg, address_ir_type(gen), product);
	*size = ir_opd_vreg(vreg);

	/* Succeeded: the node's size register. */
	return 0;
}

/*
 * Reads the size register of an array of variable length that a declaration or a type name filled.
 *
 * A copy of an owner's node made when the type is qualified has no
 * register of its own; its size is that of the owner's node, found by the
 * size expression the two share.  A copy that no declaration owns reads
 * the register of the node it was copied from.
 */
static int
vla_read_size(
	struct fe_irgen *gen,
	const struct fe_type *node,
	struct ir_operand *size)
{
	const struct fe_type *holder;
	uint32_t number;

	/* The node's own register. */
	number = node->vla_size_vreg;

	/* A qualified copy of an owner's array shares the expression with the original that was evaluated. */
	if (number == 0 && node->vla_owner != NULL) {
		holder = vla_find_owned_node(node->vla_owner->type, node);
		if (holder != NULL)
			number = holder->vla_size_vreg;
	}

	/* A copy of a node no declaration owns reads the register of the node it was copied from. */
	if (number == 0 && node->vla_origin != NULL)
		number = node->vla_origin->vla_size_vreg;

	/* A size that was never evaluated here would be read as an unset register, which is refused instead. */
	if (number == 0) {
		zc_error(gen->ctx->diag, &gen->builder.loc, "the size of this variable length array type cannot be taken here");
		return -1;
	}

	*size = ir_opd_vreg(number - 1);

	/* Succeeded: the register that holds the size. */
	return 0;
}

/* Finds in an owner's type the node that has the same size expression as node and a register of its own, or NULL. */
static const struct fe_type *
vla_find_owned_node(
	const struct fe_type *type,
	const struct fe_type *node)
{
	const struct fe_type *current;

	/* Walks down the derivation of the typedef's type. */
	current = type;
	while (current != NULL) {
		if (current->kind == FE_TY_ARRAY &&
		    current->is_vla != 0 &&
		    current != node &&
		    current->vla_length == node->vla_length &&
		    current->vla_size_vreg != 0)
			return current;

		if (current->kind != FE_TY_POINTER && current->kind != FE_TY_ARRAY && current->kind != FE_TY_FUNCTION)
			break;

		current = current->base;
	}

	/* There is none. */
	return NULL;
}

/*
 * Returns the size of what a pointer points to as an operand.
 *
 * It is a constant except when the pointer points to an array of variable
 * length, whose size is taken from its register.
 */
static int
vla_pointee_size(
	struct fe_irgen *gen,
	const struct fe_type *pointer_type,
	struct ir_operand *size)
{
	uint64_t constant;
	int is_variable_array;
	int status;

	/* A pointer to an array of variable length steps by that array's size at run time. */
	is_variable_array = type_is_vla_array(pointer_type->base);
	if (is_variable_array != 0) {
		status = vla_type_size(gen, pointer_type->base, NULL, 0, 0, size);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Any other pointee has a constant size. */
	constant = pointee_size(gen, pointer_type);
	*size = immediate(address_ir_type(gen), constant);

	/* Succeeded: the size of the pointee. */
	return 0;
}

/* Converts an index to a byte offset like scale_index, for a size that may be a register. */
static struct ir_operand
scale_index_by(
	struct fe_irgen *gen,
	struct ir_operand index,
	const struct fe_type *index_type,
	struct ir_operand size)
{
	struct ir_operand wide;
	struct ir_operand scaled;

	/* A constant size is the ordinary case. */
	if (size.kind == IR_OPD_IMM) {
		scaled = scale_index(gen, index, index_type, size.u.imm);
		return scaled;
	}

	/* The index is brought to the width of a pointer by its own signedness, then multiplied by the run-time size. */
	wide = convert_operand(gen, index, index_type, gen->ctx->ptrdiff_type);
	scaled = emit_binary(gen, IR_MUL, address_ir_type(gen), wide, size);

	/* Succeeded: the byte offset. */
	return scaled;
}

/*
 * Generates sizeof of an operand whose type is an array of variable length.
 *
 * Procedure referenced: [C99] 6.5.3.4p2 (the operand is evaluated when its
 * type is a variable length array type; the result is the size at run time).
 */
static int
gen_sizeof_vla(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value discarded;
	const struct fe_type *type;
	int status;

	/* An expression operand is evaluated for its effects; a type name's sizes are evaluated where it is written. */
	if (expr->left != NULL) {
		status = fe_irgen_expr(gen, expr->left, &discarded);
		if (status != 0)
			return -1;

		type = expr->left->type;
	} else {
		type = expr->type_operand;

		/* The operand of a typeof in the type name comes first, before the type name's own sizes. */
		if (expr->typeof_operand != NULL) {
			status = fe_irgen_expr(gen, expr->typeof_operand, &discarded);
			if (status != 0)
				return -1;
		}

		status = gen_vla_evaluate(gen, type, NULL, expr->typeof_operand == NULL);
		if (status != 0)
			return -1;
	}

	/* The result is the size the operand's type has now. */
	status = gen_vla_sizeof(gen, type, value);
	if (status != 0)
		return -1;

	/* Succeeded: the size as a value of the size type. */
	return 0;
}

/*
 * Returns the type when it is an atomic object type, NULL otherwise.
 *
 * Procedure referenced: [C17] 6.7.3p3 (the atomic qualifier is never applied
 * to an array type, so an array of atomic objects has atomic elements and is
 * not itself atomic).
 */
static const struct fe_type *
atomic_type_of(
	const struct fe_type *type)
{
	/* An array is not atomic; its elements are. */
	if (type->kind == FE_TY_ARRAY)
		return NULL;

	/* The qualifier makes the object atomic. */
	if ((type->quals & FE_QUAL_ATOMIC) != 0)
		return type;

	/* Nothing makes it atomic. */
	return NULL;
}

/*
 * Returns the atomic type of the object an lvalue designates, or NULL when the object is not atomic.
 *
 * The typing strips the qualifiers from the type of an lvalue that is read,
 * so the answer is found from the object itself.  A member of an atomic
 * structure is refused by the typing, so only a member that is atomic by
 * itself counts.
 */
static const struct fe_type *
lvalue_atomic_type(
	const struct fe_expr *expr)
{
	const struct fe_type *atomic_type;

	/* Each kind of lvalue keeps its qualifiers in a different place. */
	switch (expr->kind) {
	case FE_E_IDENT:
		if (expr->symbol == NULL)
			return NULL;

		atomic_type = atomic_type_of(expr->symbol->type);
		return atomic_type;

	case FE_E_DEREF:
		if (expr->left->type->kind != FE_TY_POINTER)
			return NULL;

		atomic_type = atomic_type_of(expr->left->type->base);
		return atomic_type;

	case FE_E_ARROW:
	case FE_E_MEMBER:
		atomic_type = atomic_type_of(expr->member->type);
		return atomic_type;

	default:
		break;
	}

	/* Any other node is not an object with a declared type. */
	return NULL;
}

/* Starts a call to a generic atomic function of the library: a direct call of a function declared by its name. */
static struct ir_call *
atomic_call_new(
	struct fe_irgen *gen,
	const char *name,
	unsigned arg_count)
{
	struct ir_call *call;
	uint32_t number;

	/* The library function is an undefined external symbol of the module. */
	number = ir_symbol_get(gen->module, name, IR_SYM_FUNCTION);

	call = ir_call_new(gen->module, arg_count);
	call->callee = ir_opd_global(number, 0);
	call->arg_count = arg_count;
	call->fixed_count = arg_count;
	call->variadic = 0;
	call->unprototyped = 0;

	/* Succeeded: the call, whose arguments the caller fills. */
	return call;
}

/* Sets one argument of a call to a generic atomic function. */
static void
atomic_call_arg(
	struct ir_call *call,
	unsigned index,
	struct ir_operand value,
	enum ir_type type,
	enum ir_ext ext)
{
	/* The value, its type and how a narrow integer is widened. */
	call->args[index].value = value;
	call->args[index].type = type;
	call->args[index].ext = ext;
}

/*
 * Emits a call to a generic atomic function and returns its truth result as an I32 operand, or none for a function without a result.
 *
 * Values referenced: the generic functions of the library (__atomic_load,
 * __atomic_store, __atomic_compare_exchange) take the size as a size_t, the
 * objects as pointers and the orders as int; the compare-exchange returns a
 * _Bool.
 */
static struct ir_operand
atomic_call_emit(
	struct fe_irgen *gen,
	struct ir_call *call,
	int returns_bool)
{
	struct ir_operand widened;
	ir_vreg result;

	/* A function with a result returns a _Bool, which is an I8 that is zero extended. */
	call->ret_type = IR_VOID;
	call->ret_ext = IR_EXT_NONE;
	if (returns_bool != 0) {
		call->ret_type = IR_I8;
		call->ret_ext = IR_EXT_ZERO;
	}

	current_block(gen);
	result = ir_emit_call(&gen->builder, call);
	if (returns_bool == 0)
		return ir_opd_none();

	/* The truth value is widened to the type a branch tests. */
	widened = emit_convert(gen, IR_ZEXT, IR_I32, IR_I8, ir_opd_vreg(result));

	/* Succeeded: the truth value. */
	return widened;
}

/* Stores a value of an IR type to a temporary of the function. */
static void
atomic_slot_store(
	struct fe_irgen *gen,
	struct ir_operand address,
	unsigned align,
	enum ir_type type,
	struct ir_operand value)
{
	struct fe_value holder;

	/* The temporary is plain memory, written as the type the value has. */
	set_address(&holder, address, type, 0, align, 0);
	emit_store(gen, &holder, type, value);
}

/* Loads a value of an IR type from a temporary of the function. */
static struct ir_operand
atomic_slot_load(
	struct fe_irgen *gen,
	struct ir_operand address,
	unsigned align,
	enum ir_type type)
{
	struct fe_value holder;
	ir_vreg loaded;

	/* The temporary is plain memory, read as the type the caller asks for. */
	set_address(&holder, address, type, 0, align, 0);
	loaded = emit_load(gen, &holder, type);

	/* Succeeded: the register that holds the value. */
	return ir_opd_vreg(loaded);
}

/*
 * Generates the atomic load of an object of an atomic type.
 *
 * A lock-free integer or pointer is one instruction.  A floating or aggregate
 * object of a lock-free size is read as the integer of the same width and
 * passes through a temporary, because the IR has no cast of bits; any other
 * size goes through the generic function of the library.  The value is
 * sequentially consistent.
 *
 * Procedure referenced: [C17] 6.3.2.1p2 (an lvalue that has atomic type is
 * converted by an atomic read of the object) and 7.17.7.2p1 (the load of
 * the generic function is sequentially consistent).
 */
static int
gen_atomic_load(
	struct fe_irgen *gen,
	const struct fe_value *address,
	const struct fe_type *atomic_type,
	struct fe_value *value)
{
	struct ir_call *call;
	struct ir_operand object;
	struct ir_operand slot_address;
	struct ir_operand loaded;
	enum ir_type ir_type;
	enum ir_type integer_type;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	ir_vreg vreg;
	int is_lock_free;
	int is_float;
	int is_block;

	size = fe_type_size(gen->ctx, atomic_type, &gen->builder.loc);
	align = fe_type_align(gen->ctx, atomic_type);
	ir_type = fe_type_ir(gen->ctx, atomic_type);
	is_block = 0;
	if (ir_type == IR_BLK)
		is_block = 1;

	is_float = is_float_type(atomic_type);
	is_lock_free = fe_type_atomic_is_inline(gen->ctx, atomic_type, size);
	object = address_operand(gen, address);

	/* A lock-free integer or pointer is read by one instruction. */
	if (is_lock_free != 0 && is_float == 0 && is_block == 0) {
		current_block(gen);
		vreg = ir_emit_atomic_load(&gen->builder, ir_type, object, IR_ORDER_SEQ_CST);
		loaded = bitint_normalize_operand(gen, ir_opd_vreg(vreg), atomic_type);
		set_scalar(value, ir_type, loaded);
		return 0;
	}

	/* The other values arrive in a temporary of the function. */
	slot = temporary_slot(gen, size, align);
	slot_address = emit_slot_address(gen, slot);

	/* A lock-free size is read as the integer of the same width. */
	if (is_lock_free != 0) {
		integer_type = unit_ir_type((unsigned)size);
		current_block(gen);
		vreg = ir_emit_atomic_load(&gen->builder, integer_type, object, IR_ORDER_SEQ_CST);
		atomic_slot_store(gen, slot_address, align, integer_type, ir_opd_vreg(vreg));
	} else {
		/* Any other size is read by the generic function of the library. */
		call = atomic_call_new(gen, "__atomic_load", 4);
		atomic_call_arg(call, 0, immediate(address_ir_type(gen), size), address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 1, object, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 2, slot_address, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 3, immediate(IR_I32, IR_ORDER_SEQ_CST), IR_I32, IR_EXT_SIGN);
		atomic_call_emit(gen, call, 0);
	}

	/* An aggregate is the address of the temporary. */
	if (is_block != 0) {
		set_address(value, slot_address, IR_BLK, 0, align, 0);
		return 0;
	}

	/* A floating value, or an integer of 16 bytes, is read from the temporary as the type it has. */
	loaded = atomic_slot_load(gen, slot_address, align, ir_type);
	loaded = bitint_normalize_operand(gen, loaded, atomic_type);
	set_scalar(value, ir_type, loaded);

	/* Succeeded: the value the object held. */
	return 0;
}

/*
 * Generates the atomic store of a value to an object of an atomic type.
 *
 * The source is a scalar value or the address of an aggregate of the same
 * type.  The sizes and the passes through a temporary are those of the load.
 *
 * Procedure referenced: [C17] 6.5.16.1p2 (the value of the right operand is
 * stored in the object by an atomic write) and 7.17.7.1p1.
 */
static int
gen_atomic_store(
	struct fe_irgen *gen,
	const struct fe_value *address,
	const struct fe_type *atomic_type,
	const struct fe_value *source)
{
	struct ir_call *call;
	struct ir_operand object;
	struct ir_operand source_address;
	struct ir_operand integer;
	enum ir_type ir_type;
	enum ir_type integer_type;
	uint64_t size;
	unsigned align;
	unsigned source_align;
	uint32_t slot;
	int is_lock_free;
	int is_float;
	int is_block;

	size = fe_type_size(gen->ctx, atomic_type, &gen->builder.loc);
	align = fe_type_align(gen->ctx, atomic_type);
	ir_type = fe_type_ir(gen->ctx, atomic_type);
	is_block = 0;
	if (ir_type == IR_BLK)
		is_block = 1;

	is_float = is_float_type(atomic_type);
	is_lock_free = fe_type_atomic_is_inline(gen->ctx, atomic_type, size);
	object = address_operand(gen, address);

	/* A lock-free integer or pointer is written by one instruction. */
	if (is_lock_free != 0 && is_float == 0 && is_block == 0) {
		current_block(gen);
		ir_emit_atomic_store(&gen->builder, ir_type, object, source->operand, IR_ORDER_SEQ_CST);
		return 0;
	}

	/* An aggregate is already in memory, with the alignment its own type has. */
	if (is_block != 0) {
		source_address = address_operand(gen, source);
		source_align = fe_type_align(gen->ctx, atomic_type->unqualified);
	} else {
		/* A floating value is put in a temporary so that its bits can be read as an integer. */
		slot = temporary_slot(gen, size, align);
		source_address = emit_slot_address(gen, slot);
		source_align = align;
		atomic_slot_store(gen, source_address, source_align, ir_type, source->operand);
	}

	/* A lock-free size is written as the integer of the same width. */
	if (is_lock_free != 0) {
		integer_type = unit_ir_type((unsigned)size);
		integer = atomic_slot_load(gen, source_address, source_align, integer_type);
		current_block(gen);
		ir_emit_atomic_store(&gen->builder, integer_type, object, integer, IR_ORDER_SEQ_CST);
		return 0;
	}

	/* Any other size is written by the generic function of the library. */
	call = atomic_call_new(gen, "__atomic_store", 4);
	atomic_call_arg(call, 0, immediate(address_ir_type(gen), size), address_ir_type(gen), IR_EXT_NONE);
	atomic_call_arg(call, 1, object, address_ir_type(gen), IR_EXT_NONE);
	atomic_call_arg(call, 2, source_address, address_ir_type(gen), IR_EXT_NONE);
	atomic_call_arg(call, 3, immediate(IR_I32, IR_ORDER_SEQ_CST), IR_I32, IR_EXT_SIGN);
	atomic_call_emit(gen, call, 0);

	/* Succeeded: the object holds the value. */
	return 0;
}

/*
 * Maps the operator of a compound assignment to the read-modify-write operation that does it, and the IR operation that repeats it on the old value.
 *
 * Returns 1 with both set for + - & | ^, and 0 for an operator only a compare-exchange loop can do.
 */
static int
atomic_rmw_operation(
	enum fe_punct punct,
	enum ir_rmw_op *rmw,
	enum ir_op *op)
{
	/* The operators an atomic read-modify-write instruction has. */
	switch (punct) {
	case FE_P_PLUS:
		*rmw = IR_RMW_ADD;
		*op = IR_ADD;
		return 1;

	case FE_P_MINUS:
		*rmw = IR_RMW_SUB;
		*op = IR_SUB;
		return 1;

	case FE_P_AMP:
		*rmw = IR_RMW_AND;
		*op = IR_AND;
		return 1;

	case FE_P_PIPE:
		*rmw = IR_RMW_OR;
		*op = IR_OR;
		return 1;

	case FE_P_CARET:
		*rmw = IR_RMW_XOR;
		*op = IR_XOR;
		return 1;

	default:
		break;
	}

	/* Every other operator needs the loop. */
	return 0;
}

/*
 * Steps a value of an atomic object by one for ++ and -- and returns the new value: a floating value, a _Bool, an integer of a
 * size that is not lock-free (a 128-bit one), or a bit-precise integer that does not fill its container.
 */
static struct ir_operand
atomic_step_value(
	struct fe_irgen *gen,
	const struct fe_type *type,
	int is_increment,
	struct ir_operand old)
{
	struct ir_operand one;
	struct ir_operand updated;
	struct ir_operand wide;
	struct ir_operand truth;
	enum ir_type ir_type;
	enum ir_op op;
	int is_float;

	ir_type = fe_type_ir(gen->ctx, type);
	is_float = is_float_type(type);

	/* A floating value moves by 1.0. */
	if (is_float != 0) {
		one = float_one(gen, type);
		op = IR_FSUB;
		if (is_increment != 0)
			op = IR_FADD;

		updated = emit_binary(gen, op, ir_type, old, one);
		return updated;
	}

	/* An integer that is not a _Bool moves by one in its own type. */
	if (type->kind != FE_TY_BOOL) {
		op = IR_SUB;
		if (is_increment != 0)
			op = IR_ADD;

		updated = emit_binary(gen, op, ir_type, old, ir_opd_imm(1));
		updated = bitint_normalize_operand(gen, updated, type);
		return updated;
	}

	/* A _Bool moves by one and becomes 1 unless the result is 0. */
	wide = emit_convert(gen, IR_ZEXT, IR_I32, IR_I8, old);
	op = IR_SUB;
	if (is_increment != 0)
		op = IR_ADD;

	updated = emit_binary(gen, op, IR_I32, wide, ir_opd_imm(1));
	truth = emit_compare(gen, IR_ICMP, IR_NE, IR_I32, updated, ir_opd_imm(0));
	updated = emit_convert(gen, IR_TRUNC, IR_I8, IR_I32, truth);

	/* Succeeded: the stepped value. */
	return updated;
}

/*
 * Generates a compound assignment, ++ or -- on an object of an atomic type, with the object read and written as one operation.
 *
 * An integer or pointer of a lock-free size with + - & | ^ ++ -- is one
 * atomic read-modify-write instruction.  Every other operation, and every one
 * on a floating or _Bool object or one of a size that is not lock-free, loops
 * on a compare-exchange: read the old value, compute the new one, replace the
 * old by the new if nothing changed in between, else try again with the
 * value the failed exchange saw.  So do + - ++ -- on a bit-precise object
 * that does not fill its container, since the sum of the instruction would
 * not wrap at the width of the type.  The value of the expression is the new
 * value, except for the postfix forms, whose value is the old one.
 *
 * Procedure referenced: [C17] 6.5.16.2p3 (a compound assignment of an
 * atomic object is a read-modify-write operation with sequentially
 * consistent order, and the footnote's compare-exchange loop does it in
 * general) and 6.5.2.4p2, 6.5.3.1p2 (the postfix and prefix forms are the
 * same operation with 1 as the right operand).
 */
static int
gen_atomic_compound(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct fe_value right;
	struct ir_call *call;
	struct ir_block *head;
	struct ir_block *done;
	struct ir_operand object;
	struct ir_operand delta;
	struct ir_operand count;
	struct ir_operand size_operand;
	struct ir_operand old;
	struct ir_operand updated;
	struct ir_operand desired;
	struct ir_operand old_address;
	struct ir_operand new_address;
	struct ir_operand exchanged;
	struct ir_operand current;
	struct ir_operand result;
	const struct fe_type *atomic_type;
	const struct fe_type *type;
	const struct fe_type *computation;
	enum ir_rmw_op rmw;
	enum ir_op op;
	enum ir_type ir_type;
	enum ir_type integer_type;
	uint64_t size;
	unsigned align;
	uint32_t slot;
	ir_vreg vreg;
	int is_increment;
	int is_post;
	int is_incdec;
	int is_lock_free;
	int is_float;
	int is_pointer;
	int is_integer;
	int is_bitint;
	int is_rmw;
	int status;

	/* The object is addressed once. */
	status = fe_irgen_expr(gen, expr->left, &left);
	if (status != 0)
		return -1;

	atomic_type = lvalue_atomic_type(expr->left);
	type = atomic_type->unqualified;
	ir_type = fe_type_ir(gen->ctx, type);
	size = fe_type_size(gen->ctx, atomic_type, &gen->builder.loc);
	align = fe_type_align(gen->ctx, atomic_type);
	is_float = is_float_type(type);
	is_pointer = 0;
	if (type->kind == FE_TY_POINTER)
		is_pointer = 1;

	is_lock_free = fe_type_atomic_is_inline(gen->ctx, atomic_type, size);
	object = address_operand(gen, &left);

	/* The form of the expression: ++ and -- step by one, and a postfix form yields the old value. */
	is_incdec = 1;
	is_increment = 1;
	is_post = 0;
	computation = type;
	if (expr->kind == FE_E_COMPOUND) {
		is_incdec = 0;
		computation = expr->type_operand;
	} else if (expr->kind == FE_E_POST_DEC || expr->kind == FE_E_PRE_DEC) {
		is_increment = 0;
	}

	if (expr->kind == FE_E_POST_INC || expr->kind == FE_E_POST_DEC)
		is_post = 1;

	/* The right operand is evaluated once, before the object is touched. */
	delta = ir_opd_none();
	count = ir_opd_none();
	if (is_incdec == 0) {
		status = fe_irgen_rvalue(gen, expr->right, &right);
		if (status != 0)
			return -1;
	}

	/* Chooses between the instruction and the loop. */
	is_integer = fe_type_is_integer(computation);
	is_rmw = 0;
	rmw = IR_RMW_ADD;
	op = IR_ADD;
	if (is_lock_free != 0 && is_float == 0 && type->kind != FE_TY_BOOL) {
		if (is_incdec != 0) {
			is_rmw = 1;
			if (is_increment == 0) {
				rmw = IR_RMW_SUB;
				op = IR_SUB;
			}
		} else if (is_pointer != 0 || is_integer != 0) {
			is_rmw = atomic_rmw_operation(expr->op, &rmw, &op);
		}

		/* A sum that has to wrap below the width of the container is not what the instruction computes. */
		is_bitint = fe_type_is_bitint(type);
		if (is_bitint != 0 && type->bit_width < size * 8 && (op == IR_ADD || op == IR_SUB))
			is_rmw = 0;
	}

	/* The instruction takes the operand as a value of the object's type. */
	if (is_rmw != 0) {
		if (is_pointer != 0) {
			status = vla_pointee_size(gen, type, &size_operand);
			if (status != 0)
				return -1;

			if (is_incdec != 0)
				delta = size_operand;
			else
				delta = scale_index_by(gen, right.operand, expr->right->type, size_operand);
		} else if (is_incdec != 0) {
			delta = immediate(ir_type, 1);
		} else {
			delta = convert_operand(gen, right.operand, expr->right->type, type);
		}

		current_block(gen);
		vreg = ir_emit_atomic_rmw(&gen->builder, rmw, ir_type, object, delta, IR_ORDER_SEQ_CST);
		old = bitint_normalize_operand(gen, ir_opd_vreg(vreg), type);

		/* The new value is the old one with the operation done again. */
		updated = emit_binary(gen, op, ir_type, old, delta);
		result = updated;
		if (is_post != 0)
			result = old;

		set_scalar(value, ir_type, result);
		return 0;
	}

	/* The right operand of the loop is brought to the type the operation is done in. */
	if (is_incdec == 0) {
		count = right.operand;
		if (expr->op == FE_P_SHL || expr->op == FE_P_SHR)
			count = convert_operand(gen, right.operand, expr->right->type, computation);
	}

	/* The old value and the new one are kept in temporaries, which the exchange reads and writes. */
	slot = temporary_slot(gen, size, align);
	old_address = emit_slot_address(gen, slot);
	slot = temporary_slot(gen, size, align);
	new_address = emit_slot_address(gen, slot);

	/* The loop starts from the value the object has now. */
	integer_type = ir_type;
	if (is_lock_free != 0) {
		integer_type = unit_ir_type((unsigned)size);
		current_block(gen);
		vreg = ir_emit_atomic_load(&gen->builder, integer_type, object, IR_ORDER_RELAXED);
		atomic_slot_store(gen, old_address, align, integer_type, ir_opd_vreg(vreg));
	} else {
		call = atomic_call_new(gen, "__atomic_load", 4);
		atomic_call_arg(call, 0, immediate(address_ir_type(gen), size), address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 1, object, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 2, old_address, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 3, immediate(IR_I32, IR_ORDER_SEQ_CST), IR_I32, IR_EXT_SIGN);
		atomic_call_emit(gen, call, 0);
	}

	head = new_block(gen);
	done = new_block(gen);
	branch_to(gen, head);
	start_block(gen, head);

	/* Each round computes the new value from the old one the temporary holds. */
	old = atomic_slot_load(gen, old_address, align, ir_type);
	old = bitint_normalize_operand(gen, old, type);
	if (is_incdec != 0) {
		updated = atomic_step_value(gen, type, is_increment, old);
	} else {
		current = convert_operand(gen, old, type, computation);
		updated = arithmetic_operation(gen, expr->op, computation, current, count);
		updated = convert_operand(gen, updated, computation, type);
	}

	/* The exchange replaces the old value by the new one only if the object still holds the old one. */
	if (is_lock_free != 0) {
		desired = updated;
		if (is_float != 0) {
			atomic_slot_store(gen, new_address, align, ir_type, updated);
			desired = atomic_slot_load(gen, new_address, align, integer_type);
		}

		current_block(gen);
		vreg = ir_emit_cmpxchg(&gen->builder, integer_type, object, old_address, desired, IR_ORDER_SEQ_CST, IR_ORDER_RELAXED);
		exchanged = ir_opd_vreg(vreg);
	} else {
		atomic_slot_store(gen, new_address, align, ir_type, updated);
		call = atomic_call_new(gen, "__atomic_compare_exchange", 6);
		atomic_call_arg(call, 0, immediate(address_ir_type(gen), size), address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 1, object, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 2, old_address, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 3, new_address, address_ir_type(gen), IR_EXT_NONE);
		atomic_call_arg(call, 4, immediate(IR_I32, IR_ORDER_SEQ_CST), IR_I32, IR_EXT_SIGN);
		atomic_call_arg(call, 5, immediate(IR_I32, IR_ORDER_RELAXED), IR_I32, IR_EXT_SIGN);
		exchanged = atomic_call_emit(gen, call, 1);
	}

	/* A failed exchange leaves the value it saw in the old temporary, and the loop starts again from it. */
	current_block(gen);
	ir_emit_cbr(&gen->builder, exchanged, done, head);
	start_block(gen, done);

	/* The value of the expression: the old value of a postfix form, the new one otherwise. */
	result = updated;
	if (is_post != 0)
		result = old;

	set_scalar(value, ir_type, result);

	/* Succeeded: the value of the expression. */
	return 0;
}

/*
 * Returns the type an operand of a complex operation brings to its parts: the
 * part type of a complex type, the type itself otherwise.
 *
 * Values referenced: [C99] 6.2.5 paragraph 13 (a complex type has the
 * representation of an array of two elements of its real type).
 */
static const struct fe_type *
complex_part_of(
	struct fe_irgen *gen,
	const struct fe_type *type)
{
	const struct fe_type *part;
	int is_complex;

	/* A complex type is made of two parts of its real type. */
	is_complex = fe_type_is_complex(type);
	if (is_complex != 0) {
		part = fe_type_complex_part(gen->ctx, type);
		return part;
	}

	/* A real operand stands for itself. */
	return type->unqualified;
}

/* Emits the floating constant +0 of a floating type. */
static struct ir_operand
float_zero(
	struct fe_irgen *gen,
	const struct fe_type *type)
{
	struct zc_fp zero_value;
	struct ir_operand zero;

	/* A zero with the sign bit clear is the positive zero. */
	memset(&zero_value, 0, sizeof(zero_value));
	zero_value.kind = ZC_FP_ZERO;
	zero = float_constant(gen, type, &zero_value);

	/* Succeeded: the register that holds +0. */
	return zero;
}

/*
 * Loads the real and the imaginary part of the complex object an address
 * value designates.
 *
 * The real part is the first element of the pair and the imaginary part the
 * second, one part size further (C99 6.2.5 paragraph 13).
 */
static void
complex_load(
	struct fe_irgen *gen,
	const struct fe_value *address,
	const struct fe_type *type,
	struct ir_operand *real,
	struct ir_operand *imag)
{
	struct fe_value part_address;
	const struct fe_type *part;
	enum ir_type part_ir;
	uint64_t part_size;
	ir_vreg vreg;

	part = fe_type_complex_part(gen->ctx, type);
	part_ir = fe_type_ir(gen->ctx, part);
	part_size = fe_type_size(gen->ctx, part, &gen->builder.loc);

	/* Reads the real part from the start of the object. */
	part_address = *address;
	part_address.kind = FE_VALUE_ADDRESS;
	part_address.type = part_ir;
	vreg = emit_load(gen, &part_address, part_ir);
	*real = ir_opd_vreg(vreg);

	/* Reads the imaginary part from the second element. */
	part_address.offset = address->offset + (int64_t)part_size;
	part_address.align = reduce_align(address->align, (int64_t)part_size);
	vreg = emit_load(gen, &part_address, part_ir);
	*imag = ir_opd_vreg(vreg);
}

/* Stores the real and the imaginary part into the complex object an address value designates. */
static void
complex_store(
	struct fe_irgen *gen,
	const struct fe_value *address,
	const struct fe_type *type,
	struct ir_operand real,
	struct ir_operand imag)
{
	struct fe_value part_address;
	const struct fe_type *part;
	enum ir_type part_ir;
	uint64_t part_size;

	part = fe_type_complex_part(gen->ctx, type);
	part_ir = fe_type_ir(gen->ctx, part);
	part_size = fe_type_size(gen->ctx, part, &gen->builder.loc);

	/* Writes the real part at the start of the object. */
	part_address = *address;
	part_address.kind = FE_VALUE_ADDRESS;
	part_address.type = part_ir;
	emit_store(gen, &part_address, part_ir, real);

	/* Writes the imaginary part into the second element. */
	part_address.offset = address->offset + (int64_t)part_size;
	part_address.align = reduce_align(address->align, (int64_t)part_size);
	emit_store(gen, &part_address, part_ir, imag);
}

/* Makes the address value of a new temporary that holds a complex value. */
static void
complex_temporary(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct fe_value *address)
{
	struct ir_operand base;
	uint64_t size;
	unsigned align;
	uint32_t slot;

	/* The temporary has the size and the alignment of the complex type. */
	size = fe_type_size(gen->ctx, type, &gen->builder.loc);
	align = fe_type_align(gen->ctx, type);
	slot = temporary_slot(gen, size, align);
	base = emit_slot_address(gen, slot);
	set_address(address, base, IR_BLK, 0, align, 0);
}

/*
 * Evaluates an operand of a complex operation and splits it into its parts.
 *
 * A complex operand gives both parts; a real operand gives its value in
 * *real and leaves *imag empty, because the operations treat a real operand
 * as a number that has no imaginary part to compute with.
 */
static int
complex_operand(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct ir_operand *real,
	struct ir_operand *imag)
{
	struct fe_value value;
	int is_complex;
	int status;

	/* The operand is read as a value. */
	status = fe_irgen_rvalue(gen, expr, &value);
	if (status != 0)
		return -1;

	/* A real operand is its own real part. */
	is_complex = fe_type_is_complex(expr->type);
	if (is_complex == 0) {
		*real = value.operand;
		*imag = ir_opd_none();
		return 0;
	}

	/* A complex operand is an object whose two parts are read. */
	complex_load(gen, &value, expr->type, real, imag);

	/* Succeeded: the parts of the operand. */
	return 0;
}

/*
 * Computes z op w for the operators + - * / of two operands, either of which
 * may be real.
 *
 * The left operand is a + bi (b is not used when it is real), the right one
 * c + di (d is not used when it is real).  A real operand is not widened to a
 * complex number: with a real operand the imaginary part of the other one is
 * kept, negated or scaled as the formula says.
 *
 * Procedure referenced: [C99] 6.5.5 and 6.5.6 (the usual mathematical
 * formulas; Annex G's treatment of infinities is not supported).
 */
static void
complex_operation(
	struct fe_irgen *gen,
	enum fe_punct op,
	const struct fe_type *part,
	int left_complex,
	int right_complex,
	struct ir_operand a,
	struct ir_operand b,
	struct ir_operand c,
	struct ir_operand d,
	struct ir_operand *real,
	struct ir_operand *imag)
{
	struct ir_operand first;
	struct ir_operand second;
	struct ir_operand denominator;
	struct ir_operand numerator;
	enum ir_type part_ir;

	part_ir = fe_type_ir(gen->ctx, part);

	/* z + w and z - w. */
	if (op == FE_P_PLUS || op == FE_P_MINUS) {
		*real = arithmetic_operation(gen, op, part, a, c);
		if (left_complex != 0 && right_complex != 0) {
			/* Both parts are combined one by one. */
			*imag = arithmetic_operation(gen, op, part, b, d);
		} else if (left_complex != 0) {
			/* A real right operand leaves the imaginary part alone. */
			*imag = b;
		} else if (op == FE_P_PLUS) {
			/* A real left operand leaves the imaginary part of the right one alone. */
			*imag = d;
		} else {
			/* r - (c + di) has the imaginary part -d. */
			*imag = emit_unary_op(gen, IR_FNEG, part_ir, d);
		}

		return;
	}

	/* z * w. */
	if (op == FE_P_STAR) {
		if (left_complex != 0 && right_complex != 0) {
			/* (ac - bd) + (ad + bc)i. */
			first = arithmetic_operation(gen, FE_P_STAR, part, a, c);
			second = arithmetic_operation(gen, FE_P_STAR, part, b, d);
			*real = arithmetic_operation(gen, FE_P_MINUS, part, first, second);
			first = arithmetic_operation(gen, FE_P_STAR, part, a, d);
			second = arithmetic_operation(gen, FE_P_STAR, part, b, c);
			*imag = arithmetic_operation(gen, FE_P_PLUS, part, first, second);
		} else if (left_complex != 0) {
			/* (a + bi) r scales both parts by r. */
			*real = arithmetic_operation(gen, FE_P_STAR, part, a, c);
			*imag = arithmetic_operation(gen, FE_P_STAR, part, b, c);
		} else {
			/* r (c + di) scales both parts by r. */
			*real = arithmetic_operation(gen, FE_P_STAR, part, a, c);
			*imag = arithmetic_operation(gen, FE_P_STAR, part, a, d);
		}

		return;
	}

	/* z / r divides both parts by r. */
	if (right_complex == 0) {
		*real = arithmetic_operation(gen, FE_P_SLASH, part, a, c);
		*imag = arithmetic_operation(gen, FE_P_SLASH, part, b, c);
		return;
	}

	/* The denominator of a division by c + di is cc + dd. */
	first = arithmetic_operation(gen, FE_P_STAR, part, c, c);
	second = arithmetic_operation(gen, FE_P_STAR, part, d, d);
	denominator = arithmetic_operation(gen, FE_P_PLUS, part, first, second);

	if (left_complex != 0) {
		/* ((ac + bd) / (cc + dd)) + ((bc - ad) / (cc + dd))i. */
		first = arithmetic_operation(gen, FE_P_STAR, part, a, c);
		second = arithmetic_operation(gen, FE_P_STAR, part, b, d);
		numerator = arithmetic_operation(gen, FE_P_PLUS, part, first, second);
		*real = arithmetic_operation(gen, FE_P_SLASH, part, numerator, denominator);
		first = arithmetic_operation(gen, FE_P_STAR, part, b, c);
		second = arithmetic_operation(gen, FE_P_STAR, part, a, d);
		numerator = arithmetic_operation(gen, FE_P_MINUS, part, first, second);
		*imag = arithmetic_operation(gen, FE_P_SLASH, part, numerator, denominator);
	} else {
		/* ((rc) / (cc + dd)) + ((-rd) / (cc + dd))i. */
		numerator = arithmetic_operation(gen, FE_P_STAR, part, a, c);
		*real = arithmetic_operation(gen, FE_P_SLASH, part, numerator, denominator);
		first = arithmetic_operation(gen, FE_P_STAR, part, a, d);
		numerator = emit_unary_op(gen, IR_FNEG, part_ir, first);
		*imag = arithmetic_operation(gen, FE_P_SLASH, part, numerator, denominator);
	}
}

/*
 * Returns an I32 that is 1 when a complex value is not zero, 0 otherwise.
 *
 * A complex value is zero when both parts are; a NaN part is not zero.
 *
 * Values referenced: [C99] 6.3.1.2 (a scalar converts to _Bool by comparing
 * it with 0) and 6.5.3.3 paragraph 5.
 */
static struct ir_operand
complex_truth(
	struct fe_irgen *gen,
	const struct fe_type *part,
	struct ir_operand real,
	struct ir_operand imag)
{
	struct ir_operand zero;
	struct ir_operand real_truth;
	struct ir_operand imag_truth;
	struct ir_operand truth;
	enum ir_type part_ir;

	part_ir = fe_type_ir(gen->ctx, part);

	/* Either part that differs from 0.0 makes the value true. */
	zero = float_zero(gen, part);
	real_truth = emit_compare(gen, IR_FCMP, IR_FNE, part_ir, real, zero);
	imag_truth = emit_compare(gen, IR_FCMP, IR_FNE, part_ir, imag, zero);
	truth = emit_binary(gen, IR_OR, IR_I32, real_truth, imag_truth);

	/* Succeeded: the truth value. */
	return truth;
}

/*
 * Converts the parts of a complex value to a real or integer type.
 *
 * The imaginary part is discarded and the real part converted; a conversion
 * to _Bool compares the whole value with zero instead.
 *
 * Values referenced: [C99] 6.3.1.7 paragraph 2, 6.3.1.2.
 */
static struct ir_operand
complex_to_scalar(
	struct fe_irgen *gen,
	const struct fe_type *part,
	struct ir_operand real,
	struct ir_operand imag,
	const struct fe_type *target)
{
	struct ir_operand truth;
	struct ir_operand converted;

	/* _Bool is 1 unless both parts are zero. */
	if (target->kind == FE_TY_BOOL) {
		truth = complex_truth(gen, part, real, imag);
		converted = emit_convert(gen, IR_TRUNC, IR_I8, IR_I32, truth);
		return converted;
	}

	/* Any other type takes the real part. */
	converted = convert_operand(gen, real, part, target);

	/* Succeeded: the converted real part. */
	return converted;
}

/*
 * Generates a compound assignment whose operation is done on complex numbers.
 *
 * The left operand is an object of a complex or a real type; a real one takes
 * the real part of the result.  The value is the object that was assigned.
 */
static int
gen_complex_compound(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value left;
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand c;
	struct ir_operand d;
	struct ir_operand real;
	struct ir_operand imag;
	struct ir_operand old;
	struct ir_operand result;
	struct ir_operand stored;
	const struct fe_type *left_type;
	const struct fe_type *left_part;
	const struct fe_type *part;
	enum ir_type ir_type;
	unsigned align;
	int left_complex;
	int right_complex;
	int status;

	left_type = expr->left->type;
	left_complex = fe_type_is_complex(left_type);
	part = fe_type_complex_part(gen->ctx, expr->type_operand);
	left_part = complex_part_of(gen, left_type);
	b = ir_opd_none();

	/* The object is addressed once and read in the part type of the operation. */
	status = fe_irgen_expr(gen, expr->left, &left);
	if (status != 0)
		return -1;

	if (left_complex != 0) {
		complex_load(gen, &left, left_type, &a, &b);
		a = convert_operand(gen, a, left_part, part);
		b = convert_operand(gen, b, left_part, part);
	} else {
		old = read_lvalue(gen, &left);
		a = convert_operand(gen, old, left_type, part);
	}

	/* The right operand follows, already in the complex or the part type. */
	status = complex_operand(gen, expr->right, &c, &d);
	if (status != 0)
		return -1;

	right_complex = fe_type_is_complex(expr->right->type);
	complex_operation(gen, expr->op, part, left_complex, right_complex, a, b, c, d, &real, &imag);

	/* A complex object takes both parts, converted to its own part type; the value is the object. */
	if (left_complex != 0) {
		real = convert_operand(gen, real, part, left_part);
		imag = convert_operand(gen, imag, part, left_part);
		complex_store(gen, &left, left_type, real, imag);
		align = copy_align(fe_type_align(gen->ctx, left_type), left.align, 0);
		set_address(value, address_operand(gen, &left), IR_BLK, 0, align, 0);
		return 0;
	}

	/* A real object takes the real part of the result, and is what the assignment yields. */
	result = complex_to_scalar(gen, part, real, imag, left_type);
	stored = write_lvalue(gen, &left, result);
	ir_type = fe_type_ir(gen->ctx, expr->type);
	set_scalar(value, ir_type, stored);

	/* Succeeded: the value the object holds. */
	return 0;
}

/*
 * Generates + - * / and the unary + - and ~ (the conjugate) of complex operands.
 *
 * The result is a temporary that holds the two parts, and the value is the
 * address of the temporary.
 */
static int
gen_complex_arith(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value result_address;
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand c;
	struct ir_operand d;
	struct ir_operand real;
	struct ir_operand imag;
	const struct fe_type *part;
	enum ir_type part_ir;
	int left_complex;
	int right_complex;
	int status;

	/* A compound assignment reads and writes its left operand. */
	if (expr->kind == FE_E_COMPOUND) {
		status = gen_complex_compound(gen, expr, value);
		return status;
	}

	part = fe_type_complex_part(gen->ctx, expr->type);
	part_ir = fe_type_ir(gen->ctx, part);

	/* The unary operators work on the parts of the one operand. */
	if (expr->kind == FE_E_NEG || expr->kind == FE_E_POS || expr->kind == FE_E_BITNOT) {
		status = complex_operand(gen, expr->left, &a, &b);
		if (status != 0)
			return -1;

		/* The negation changes the sign of both parts, the conjugate that of the imaginary part alone. */
		real = a;
		imag = b;
		if (expr->kind == FE_E_NEG)
			real = emit_unary_op(gen, IR_FNEG, part_ir, a);
		if (expr->kind != FE_E_POS)
			imag = emit_unary_op(gen, IR_FNEG, part_ir, b);
	} else {
		/* The left operand is evaluated first. */
		status = complex_operand(gen, expr->left, &a, &b);
		if (status != 0)
			return -1;

		status = complex_operand(gen, expr->right, &c, &d);
		if (status != 0)
			return -1;

		left_complex = fe_type_is_complex(expr->left->type);
		right_complex = fe_type_is_complex(expr->right->type);
		complex_operation(gen, expr->op, part, left_complex, right_complex, a, b, c, d, &real, &imag);
	}

	/* The result is kept in a temporary of its own. */
	complex_temporary(gen, expr->type, &result_address);
	complex_store(gen, &result_address, expr->type, real, imag);
	*value = result_address;

	/* Succeeded: the address of the result. */
	return 0;
}

/*
 * Generates == and != of complex operands: the two parts are compared.
 *
 * Two complex numbers are equal when both parts are equal; a real operand
 * has the imaginary part +0.  A NaN part makes == false and != true.
 *
 * Values referenced: [C99] 6.5.9 paragraph 3 and 4, G.5.2 paragraph 1 is not
 * used (Annex G is not supported).
 */
static int
gen_complex_compare(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand c;
	struct ir_operand d;
	struct ir_operand real_result;
	struct ir_operand imag_result;
	struct ir_operand result;
	const struct fe_type *part;
	enum ir_type part_ir;
	enum ir_cond cond;
	enum ir_op op;
	int left_complex;
	int right_complex;
	int status;

	left_complex = fe_type_is_complex(expr->left->type);
	right_complex = fe_type_is_complex(expr->right->type);

	/* The operands are split into their parts, the left one first. */
	status = complex_operand(gen, expr->left, &a, &b);
	if (status != 0)
		return -1;

	status = complex_operand(gen, expr->right, &c, &d);
	if (status != 0)
		return -1;

	/* Both operands have the common part type; the complex one names it. */
	if (left_complex != 0)
		part = fe_type_complex_part(gen->ctx, expr->left->type);
	else
		part = fe_type_complex_part(gen->ctx, expr->right->type);

	part_ir = fe_type_ir(gen->ctx, part);

	/* A real operand has the imaginary part +0. */
	if (left_complex == 0)
		b = float_zero(gen, part);

	if (right_complex == 0)
		d = float_zero(gen, part);

	/* Equal needs both parts equal; unequal needs either part unequal. */
	cond = IR_FEQ;
	op = IR_AND;
	if (expr->op == FE_P_NE) {
		cond = IR_FNE;
		op = IR_OR;
	}

	real_result = emit_compare(gen, IR_FCMP, cond, part_ir, a, c);
	imag_result = emit_compare(gen, IR_FCMP, cond, part_ir, b, d);
	result = emit_binary(gen, op, IR_I32, real_result, imag_result);
	set_scalar(value, IR_I32, result);

	/* Succeeded: the 0 or 1. */
	return 0;
}

/*
 * Generates a conversion or a cast in which a complex type is the source or
 * the target.
 *
 * Complex to complex converts each part; a real value becomes the real part
 * with the imaginary part +0; a complex value converted to a real type keeps
 * its real part, and one converted to _Bool tells whether it is not zero.
 *
 * Values referenced: [C99] 6.3.1.6, 6.3.1.7, 6.3.1.2.
 */
static int
gen_complex_convert(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct fe_value operand;
	struct fe_value result_address;
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand real;
	struct ir_operand imag;
	struct ir_operand converted;
	const struct fe_type *target;
	const struct fe_type *source;
	const struct fe_type *target_part;
	const struct fe_type *source_part;
	enum ir_type ir_type;
	int target_complex;
	int source_complex;
	int status;

	target = expr->type;
	source = expr->left->type;
	target_complex = fe_type_is_complex(target);
	source_complex = fe_type_is_complex(source);

	/* The operand is read as a value. */
	status = fe_irgen_rvalue(gen, expr->left, &operand);
	if (status != 0)
		return -1;

	/* A real or integer target takes the real part of a complex source. */
	if (target_complex == 0) {
		source_part = fe_type_complex_part(gen->ctx, source);
		complex_load(gen, &operand, source, &a, &b);
		converted = complex_to_scalar(gen, source_part, a, b, target);
		ir_type = fe_type_ir(gen->ctx, target);
		set_scalar(value, ir_type, converted);
		return 0;
	}

	/* A complex target gets both parts from a complex source, or the real part from a real one. */
	target_part = fe_type_complex_part(gen->ctx, target);
	if (source_complex != 0) {
		source_part = fe_type_complex_part(gen->ctx, source);
		complex_load(gen, &operand, source, &a, &b);
		real = convert_operand(gen, a, source_part, target_part);
		imag = convert_operand(gen, b, source_part, target_part);
	} else {
		real = convert_operand(gen, operand.operand, source, target_part);
		imag = float_zero(gen, target_part);
	}

	/* The converted value is kept in a temporary of its own. */
	complex_temporary(gen, target, &result_address);
	complex_store(gen, &result_address, target, real, imag);
	*value = result_address;

	/* Succeeded: the address of the converted value. */
	return 0;
}

/*
 * Generates the address of __func__'s array (C99 6.4.2.2).
 *
 * The node holds the string the check made for the function, so every use in
 * the function names the same object of the module.
 */
static int
gen_func_name(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	struct fe_value *value)
{
	struct ir_operand address;
	uint32_t number;

	/* The string is a read-only object of the module, made once. */
	number = fe_irgen_string(gen->ctx, expr->string);
	address = emit_global_address(gen, number, 0);
	set_address(value, address, IR_BLK, 0, 1, 0);

	/* Succeeded: the address of the characters. */
	return 0;
}

/*
 * Generates a for statement with a declaration (C99 6.8.5).
 *
 * The declared objects are set up once, and then the loop is the loop of a
 * for statement whose first clause is empty.
 */
static int
gen_for_decl(
	struct fe_irgen *gen,
	const struct fe_stmt *stmt)
{
	struct fe_stmt loop;
	ir_vreg saved_stack;
	uint32_t outer_scope;
	uint32_t outer_block_scope;
	unsigned index;
	unsigned base;
	int status;
	int failed;

	/* The arrays the declaration makes end with the statement. */
	base = (unsigned)gen->vla_saves.count;

	/* The statement is a scope of its own, which holds the declaration and the loop (C99 6.8.5p5). */
	outer_scope = gen->builder.scope;
	outer_block_scope = gen->block_scope;
	gen->builder.scope = open_scope(gen);
	gen->block_scope = gen->builder.scope;

	/* Each declared object is initialized in order. */
	failed = 0;
	for (index = 0;
	     index < stmt->init_decl->decl_count && failed == 0;
	     index++) {
		status = gen_local_declaration(gen, &stmt->init_decl->decls[index]);
		if (status != 0)
			failed = 1;
	}

	/* The rest is the ordinary loop, over a copy that has no declaration left. */
	if (failed == 0) {
		loop = *stmt;
		loop.init_decl = NULL;
		status = gen_for(gen, &loop);
		if (status != 0)
			failed = 1;
	}

	/* The end of the statement gives back the stack of an array the declaration made (C99 6.8.5p5). */
	if (failed == 0 && gen->vla_saves.count > base) {
		saved_stack = *(ir_vreg *)zc_vec_at(&gen->vla_saves, base);
		gen_vla_scope_exit(gen, saved_stack);
		zc_vec_truncate(&gen->vla_saves, base);
	}

	/* The code after the statement belongs to the enclosing scope again. */
	gen->builder.scope = outer_scope;
	gen->block_scope = outer_block_scope;

	if (failed != 0)
		return -1;

	/* Succeeded: the for statement is generated. */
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

/*
 * Brings a bit-precise value to its canonical form in its container and returns the register that holds it.
 *
 * The container is the smallest integer type that holds the N bits.  A signed value is the N bits extended by their sign, an
 * unsigned one the N bits extended by zeros.  A value that fills its container is already canonical and is returned as it is.
 *
 * Values referenced: [C23] 6.2.5p5 (a bit-precise type has exactly N bits), 6.2.6.2 (the sign and value bits of an integer type).
 */
static ir_vreg
bitint_normalize(
	struct fe_irgen *gen,
	ir_vreg value,
	const struct fe_type *type)
{
	struct ir_operand moved;
	struct ir_operand result;
	enum ir_type ir_type;
	unsigned container_bits;
	unsigned width;
	int is_signed;

	/* The container's width and the type's width decide whether any bit lies outside the value. */
	ir_type = fe_type_ir(gen->ctx, type);
	container_bits = ir_type_size(ir_type) * 8;
	width = type->bit_width;
	if (width >= container_bits)
		return value;

	/* A signed value is moved to the top of the container and back with the sign copied down. */
	is_signed = fe_type_is_signed(gen->ctx, type);
	if (is_signed != 0) {
		moved = emit_binary(gen, IR_SHL, ir_type, ir_opd_vreg(value), immediate(ir_type, container_bits - width));
		result = emit_binary(gen, IR_ASHR, ir_type, moved, immediate(ir_type, container_bits - width));
		return result.u.vreg;
	}

	/* An unsigned value keeps its low bits. */
	result = emit_binary(gen, IR_AND, ir_type, ir_opd_vreg(value), immediate(ir_type, ((uint64_t)1 << width) - 1));

	/* Succeeded: the register that holds the canonical value. */
	return result.u.vreg;
}

/*
 * Brings an operand of a type to the canonical form when the type is bit-precise, and returns it.
 *
 * A constant is wrapped while the code is generated; any other type, and any operand that is not a number, stays as it is.
 */
static struct ir_operand
bitint_normalize_operand(
	struct fe_irgen *gen,
	struct ir_operand operand,
	const struct fe_type *type)
{
	enum ir_type ir_type;
	uint64_t bits;
	ir_vreg vreg;
	int is_bitint;
	int is_signed;

	/* Only a bit-precise type has a form of its own. */
	is_bitint = fe_type_is_bitint(type);
	if (is_bitint == 0)
		return operand;

	/* A constant is wrapped to the N bits and held at the width of the container. */
	if (operand.kind == IR_OPD_IMM) {
		ir_type = fe_type_ir(gen->ctx, type);
		is_signed = fe_type_is_signed(gen->ctx, type);
		bits = zc_int_wrap(operand.u.imm, type->bit_width, is_signed);
		return immediate(ir_type, bits);
	}

	/* A register gets the instructions that make the form. */
	if (operand.kind != IR_OPD_VREG)
		return operand;

	vreg = bitint_normalize(gen, operand.u.vreg, type);

	/* Succeeded: the operand in canonical form. */
	return ir_opd_vreg(vreg);
}

/*
 * Reads the scalar an object or bit-field of the type holds.
 *
 * What the memory of a bit-precise object holds outside its N bits is unspecified, so the value is brought to the canonical form
 * as it is read; a bit-field is cut out of its unit with the sign or zeros of its type already.
 *
 * Values referenced: [X64] (the bits of _BitInt(N) outside N are unspecified), [AAPCS64] (non-significant bits within the Machine Type are unspecified).
 */
static struct ir_operand
read_object(
	struct fe_irgen *gen,
	const struct fe_value *lvalue,
	const struct fe_type *type)
{
	struct ir_operand loaded;

	/* The value is read from the address or cut out of its unit. */
	loaded = read_lvalue(gen, lvalue);
	if (lvalue->kind == FE_VALUE_BITFIELD)
		return loaded;

	loaded = bitint_normalize_operand(gen, loaded, type);

	/* Succeeded: the value, in canonical form when its type is bit-precise. */
	return loaded;
}
