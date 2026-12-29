/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Semantic checks of expressions (C90 6.2, 6.3): types, lvalues, the
 * implicit conversions as explicit nodes, the constraints of every
 * operator, calls with and without prototypes, and null pointer constants.
 *
 * Typing works bottom-up over one full expression at a time.  A node that
 * has a type is finished: fe_sema_expr returns it unchanged, so the checks
 * may be asked about a node twice and a node the checks made themselves
 * needs no second pass.  Every check types the operands it needs, converts
 * them (the lvalue conversion and the arithmetic conversions of 6.2.1 and
 * 6.2.2 become FE_E_CONVERT nodes) and sets the type, whether the result is
 * an lvalue, and the bit-field flag.
 *
 * A mistake is reported once.  The check that finds it answers with the
 * node of fe_sema_error, an int 0 marked with the context itself in its
 * symbol field, and every check that meets such an operand answers with
 * one of its own without reporting again.  fe_const_int tells the mark the
 * same way, so a constant expression that failed is not reported twice.
 *
 * Operands of sizeof are typed but never evaluated; sizeof and offsetof
 * are folded to FE_E_INT here, so the later passes never see them.  An
 * lvalue stays an lvalue after its value is used (fe_sema_rvalue only
 * strips the qualifiers from its type and decays arrays and functions), and
 * the pass that generates code reads or addresses it by the kind of node.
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

/*
 * The type that each kind of integer constant has (C90 6.1.3.2), indexed by
 * enum fe_int_const_type.  The bit-precise kinds name only the kind of the
 * type: their width comes from the constant.  The table is read-only and
 * lives for the whole run.
 *
 * Values referenced: [C90] 6.1.3.2 (integer constants), [C23] 6.4.4.2p6
 * (the wb suffixes), 6.4.4.6p3 (true and false have type bool).
 */
static const enum fe_type_kind int_constant_kinds[] = {
	FE_TY_INT,
	FE_TY_UINT,
	FE_TY_LONG,
	FE_TY_ULONG,
	FE_TY_LLONG,
	FE_TY_ULLONG,
	FE_TY_BITINT,
	FE_TY_UBITINT,
	FE_TY_BOOL
};

/*
 * The names of the functions after which a program continues twice (the
 * setjmp family, including the library's own entry points the setjmp macros
 * call, and vfork).  A function that calls one of them keeps every
 * local object in memory.  The table is read-only and lives for the whole
 * run.
 *
 * Values referenced: [C90] 7.6.1.1 (the setjmp macro).
 */
static const char *const returns_twice_names[] = {
	"setjmp",
	"_setjmp",
	"sigsetjmp",
	"__zed_setjmp",
	"__zed_setjmp_v2",
	"__zed_sigsetjmp_v2",
	"vfork"
};

static int is_error_node(const struct fe_ctx *ctx, const struct fe_expr *expr);
static struct fe_expr *typed_value(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *convert_node(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *type);
static struct fe_expr *constant_node(struct fe_ctx *ctx, const struct zc_loc *loc, uint64_t value);
static const struct fe_type *operand_type(struct fe_ctx *ctx, const struct fe_expr *expr);
static void print_type_words(struct fe_ctx *ctx, const struct fe_type *type, struct zc_buf *out);
static const struct fe_type *char_constant_type(struct fe_ctx *ctx, enum fe_char_kind kind);
static const struct fe_type *string_element_type(struct fe_ctx *ctx, enum fe_char_kind kind);
static struct fe_symbol *root_symbol(const struct fe_expr *expr);
static struct fe_symbol *pointer_root_symbol(const struct fe_expr *expr);
static int is_object_pointer(const struct fe_type *type);
static int is_va_list_type(struct fe_ctx *ctx, const struct fe_type *type);
static int is_returns_twice(const char *name);
static void report_operand(struct fe_ctx *ctx, const struct zc_loc *loc, const char *message, const struct fe_type *type);
static void report_operands(struct fe_ctx *ctx, const struct zc_loc *loc, const char *message, const struct fe_type *left, const struct fe_type *right);
static void report_conversion(struct fe_ctx *ctx, const struct zc_loc *loc, int is_error, const char *message, const char *context, const struct fe_type *from, const struct fe_type *to);
static void report_pointer_order(struct fe_ctx *ctx, const struct zc_loc *loc, const struct fe_type *left, const struct fe_type *right);
static struct fe_symbol *declare_implicit(struct fe_ctx *ctx, const struct fe_expr *expr);
static struct fe_expr *sema_builtin_call(struct fe_ctx *ctx, struct fe_expr *expr, enum fe_builtin builtin);
static int is_builtin_alloca(const struct fe_ctx *ctx, const char *name);
static int check_arguments(struct fe_ctx *ctx, struct fe_expr *call, const struct fe_type *function_type);
static struct fe_expr *default_argument(struct fe_ctx *ctx, struct fe_expr *argument);
static struct fe_expr *assign_to_pointer(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *target, const char *context);
static const struct fe_type *merged_pointer(struct fe_ctx *ctx, const struct fe_type *left, const struct fe_type *right);
static const struct fe_type *void_and_function_pointer(struct fe_ctx *ctx, const struct zc_loc *loc, const char *context, const struct fe_type *left, const struct fe_type *right);
static struct fe_expr *pointer_operand(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *pointer);
static struct fe_expr *sema_dereference(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_address_of(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_arithmetic_unary(struct fe_ctx *ctx, struct fe_expr *expr);
static int operands_failed(const struct fe_ctx *ctx, const struct fe_expr *left, const struct fe_expr *right);
static void sema_wide_enumerator(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_symbol *symbol);
static struct fe_expr *sema_ident(struct fe_ctx *ctx, struct fe_expr *expr, int is_callee);
static struct fe_expr *sema_constant(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_call(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_index(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_member(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_incdec(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_unary(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_sizeof(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_cast(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_binary(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_additive(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_shift(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_relational(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_equality(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_logical(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_conditional(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_assign(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_compound_assign(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_comma(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_va(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_offsetof(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *arith_convert(struct fe_ctx *ctx, struct fe_expr *expr, const struct fe_type *type);
static const struct fe_type *bitfield_promoted(struct fe_ctx *ctx, const struct fe_expr *expr);
static int pointers_compatible_ignoring_quals(const struct fe_type *left, const struct fe_type *right);
static int qualifiers_contain(unsigned outer, unsigned inner);
static int array_pointees_differ_in_quals(const struct fe_type *target_base, const struct fe_type *source_base, unsigned *target_quals, unsigned *source_quals);
static void mark_address_taken(struct fe_expr *expr);
static const struct fe_type *implicit_function_type(struct fe_ctx *ctx);
static struct fe_expr *sema_compound_literal(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_generic(struct fe_ctx *ctx, struct fe_expr *expr);
static unsigned declared_align(struct fe_ctx *ctx, const struct fe_expr *operand, const struct fe_type *type);
static struct fe_expr *sema_alignof(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_func_name(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_complex_arith(struct fe_ctx *ctx, struct fe_expr *expr);
static int is_number(const struct fe_type *type);
static int is_scalar_value(const struct fe_type *type);
static const struct fe_type *complex_type_of(struct fe_ctx *ctx, const struct fe_type *part);
static const struct fe_type *real_type_of(struct fe_ctx *ctx, const struct fe_type *type);
static struct fe_expr *sema_atomic_operand(struct fe_ctx *ctx, struct fe_expr *expr);
ZC_STUB_STATIC static struct fe_expr *sema_sizeof_vla(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_nullptr(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_complex_part(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_statement_expression(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_label_address(struct fe_ctx *ctx, struct fe_expr *expr);
static struct fe_expr *sema_nullptr_equality(struct fe_ctx *ctx, struct fe_expr *expr, struct fe_expr *left, struct fe_expr *right);

/*
 * Types a whole expression tree and calls the test hook with its root.
 *
 * The root is not converted to a value: the value of an expression statement
 * is discarded, and the caller of a condition or a return converts it with
 * the check that suits it.
 *
 * Procedure referenced: [C90] 6.3 (expressions).
 */
struct fe_expr *
fe_sema_full_expr(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;

	/* Types the nodes from the leaves up. */
	typed = fe_sema_expr(ctx, expr);

	/* Lets a test look at the typed root. */
	if (ctx->options->test_hook != NULL)
		ctx->options->test_hook(ctx->options->test_hook_argument, typed);

	/* Succeeded: the typed root. */
	return typed;
}

/*
 * Types one node, typing its operands first.
 *
 * A node that already has a type is returned as it is.
 *
 * Procedure referenced: [C90] 6.3 (expressions).
 */
struct fe_expr *
fe_sema_expr(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;
	int status;

	/* A node that is typed already, such as one a check made itself, is finished. */
	if (expr->type != NULL)
		return expr;

	/* The stand-in of a mistake already reported is a leaf and is not counted, so it adds no second report. */
	if (expr->kind == FE_E_INT && expr->symbol == (struct fe_symbol *)(void *)ctx)
		return sema_constant(ctx, expr);

	/* The height of the tree is a nesting level of its own; past the limit the node is the stand-in. */
	status = fe_nest_enter_at(ctx, &expr->loc, "expression");
	if (status != 0) {
		typed = fe_sema_error(ctx, &expr->loc);
		return typed;
	}

	/* Chooses the check by the kind of node. */
	switch (expr->kind) {
	case FE_E_INT:
	case FE_E_FLOAT:
	case FE_E_STRING:
		typed = sema_constant(ctx, expr);
		break;

	case FE_E_IDENT:
		typed = sema_ident(ctx, expr, 0);
		break;

	case FE_E_CALL:
		typed = sema_call(ctx, expr);
		break;

	case FE_E_INDEX:
		typed = sema_index(ctx, expr);
		break;

	case FE_E_MEMBER:
	case FE_E_ARROW:
		typed = sema_member(ctx, expr);
		break;

	case FE_E_POST_INC:
	case FE_E_POST_DEC:
	case FE_E_PRE_INC:
	case FE_E_PRE_DEC:
		typed = sema_incdec(ctx, expr);
		break;

	case FE_E_ADDR:
	case FE_E_DEREF:
	case FE_E_POS:
	case FE_E_NEG:
	case FE_E_BITNOT:
	case FE_E_NOT:
		typed = sema_unary(ctx, expr);
		break;

	case FE_E_SIZEOF_EXPR:
	case FE_E_SIZEOF_TYPE:
		typed = sema_sizeof(ctx, expr);
		break;

	case FE_E_CAST:
		typed = sema_cast(ctx, expr);
		break;

	case FE_E_BINARY:
		/* The binary operators share one kind of node; the operator tells the check apart. */
		switch (expr->op) {
		case FE_P_PLUS:
		case FE_P_MINUS:
			typed = sema_additive(ctx, expr);
			break;

		case FE_P_SHL:
		case FE_P_SHR:
			typed = sema_shift(ctx, expr);
			break;

		case FE_P_LT:
		case FE_P_GT:
		case FE_P_LE:
		case FE_P_GE:
			typed = sema_relational(ctx, expr);
			break;

		case FE_P_EQ:
		case FE_P_NE:
			typed = sema_equality(ctx, expr);
			break;

		default:
			typed = sema_binary(ctx, expr);
			break;
		}

		break;

	case FE_E_ANDAND:
	case FE_E_OROR:
		typed = sema_logical(ctx, expr);
		break;

	case FE_E_COND:
		typed = sema_conditional(ctx, expr);
		break;

	case FE_E_ASSIGN:
		typed = sema_assign(ctx, expr);
		break;

	case FE_E_COMPOUND:
		typed = sema_compound_assign(ctx, expr);
		break;

	case FE_E_COMMA:
		typed = sema_comma(ctx, expr);
		break;

	case FE_E_VA_START:
	case FE_E_VA_ARG:
	case FE_E_VA_END:
	case FE_E_VA_COPY:
		typed = sema_va(ctx, expr);
		break;

	case FE_E_BUILTIN_CALL:
		typed = fe_builtin_sema(ctx, expr);
		break;

	case FE_E_OFFSETOF:
		typed = sema_offsetof(ctx, expr);
		break;

	case FE_E_COMPOUND_LITERAL:
		typed = sema_compound_literal(ctx, expr);
		break;

	case FE_E_GENERIC:
		typed = sema_generic(ctx, expr);
		break;

	case FE_E_ALIGNOF:
		typed = sema_alignof(ctx, expr);
		break;

	case FE_E_FUNC_NAME:
		typed = sema_func_name(ctx, expr);
		break;

	case FE_E_SIZEOF_VLA:
		typed = sema_sizeof_vla(ctx, expr);
		break;

	case FE_E_NULLPTR:
		typed = sema_nullptr(ctx, expr);
		break;

	case FE_E_STMT_EXPR:
		typed = sema_statement_expression(ctx, expr);
		break;

	case FE_E_REAL:
	case FE_E_IMAG:
		typed = sema_complex_part(ctx, expr);
		break;

	case FE_E_LABEL_ADDR:
		typed = sema_label_address(ctx, expr);
		break;

	default:
		/* A conversion node always has its type, so no other kind can reach here untyped. */
		zc_internal_error(__FILE__, __LINE__, "an expression node of an unknown kind");
		typed = expr;
		break;
	}

	/* The level is closed. */
	fe_nest_leave(ctx);

	/* Succeeded: the typed node, which may replace the one given. */
	return typed;
}

/*
 * Converts an operand to the value it stands for (C90 6.2.2.1).
 *
 * An array becomes a pointer to its first element and a function a pointer
 * to the function, each by a conversion node over the original, which stays
 * an lvalue so that the code generator takes its address.  Any other lvalue
 * is used for its value, which has the type without its qualifiers; the node
 * is not wrapped, and the code generator reads the object from the kind of
 * node.  Calling it again on its result changes nothing.
 */
struct fe_expr *
fe_sema_rvalue(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *node;
	struct fe_symbol *root;
	const struct fe_type *type;
	const struct fe_type *pointer;
	int is_error;

	/* An expression that was reported already stays as it is. */
	is_error = is_error_node(ctx, expr);
	if (is_error != 0)
		return expr;

	type = expr->type;

	/* An array becomes a pointer to its first element, which needs the array to have an address. */
	if (type->kind == FE_TY_ARRAY) {
		root = root_symbol(expr);
		if (root != NULL && root->storage == FE_SC_REGISTER) {
			zc_error(ctx->diag, &expr->loc, "the address of the register array '%s' is required", root->name);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		/* The array object is reached through a pointer from now on, so it has to live in memory. */
		mark_address_taken(expr);

		pointer = fe_type_pointer(ctx, type->base);
		node = convert_node(ctx, expr, pointer);

		/* Succeeded: the pointer to the first element. */
		return node;
	}

	/* A function designator becomes a pointer to the function. */
	if (type->kind == FE_TY_FUNCTION) {
		pointer = fe_type_pointer(ctx, type);
		node = convert_node(ctx, expr, pointer);

		/* Succeeded: the pointer to the function. */
		return node;
	}

	/* The value of an lvalue has the type without the qualifiers of the object. */
	if (expr->is_lvalue != 0 && type->quals != 0)
		expr->type = type->unqualified;

	/* Succeeded: the operand, used for its value. */
	return expr;
}

/*
 * Converts expr to type by a conversion node, unless it has that type already.
 *
 * Two types that differ only in their qualifiers, or an enumeration and
 * int, count as the same, so no node is made for them.  The operand is
 * expected to be a value already.
 */
struct fe_expr *
fe_sema_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type)
{
	struct fe_expr *node;
	const struct fe_type *target;
	int is_error;
	int same;

	/* An expression that was reported already stays as it is. */
	is_error = is_error_node(ctx, expr);
	if (is_error != 0)
		return expr;

	/* The converted value has no qualifiers. */
	target = type->unqualified;

	/* A value that has the type already needs no node. */
	same = fe_type_compatible_unqualified(expr->type, target);
	if (same != 0)
		return expr;

	node = convert_node(ctx, expr, target);

	/* Succeeded: the conversion node. */
	return node;
}

/*
 * Converts expr to the type of the object it is stored in, as the rules of
 * simple assignment say (C90 6.3.16.1), and reports what they forbid.
 *
 * It is used for an assignment, an argument that meets a prototype, a
 * returned value and an initializer, and context names which for the
 * messages.  The operand is converted to a value first, so a caller may pass
 * an lvalue, an array or a function.  A conversion that C90 forbids but that
 * existing code relies on, such as dropping a qualifier or pointing at
 * another type, is a warning; the rest is an error.
 *
 * Procedure referenced: [C90] 6.3.16.1 (simple assignment).
 */
struct fe_expr *
fe_sema_assign_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type,
	const char *context)
{
	struct fe_expr *converted;
	const struct fe_type *target;
	const struct fe_type *source;
	int is_error;
	int target_arithmetic;
	int source_arithmetic;
	int target_integer;
	int is_null;
	int same;

	/* The value is what is assigned, so an lvalue, an array or a function is converted first. */
	converted = fe_sema_rvalue(ctx, expr);

	/* An expression that was reported already stays as it is. */
	is_error = is_error_node(ctx, converted);
	if (is_error != 0)
		return converted;

	target = type->unqualified;
	source = converted->type;
	target_arithmetic = is_number(target);
	source_arithmetic = is_number(source);

	/* Both arithmetic, a complex type included (C99 6.5.16.1): the value is converted to the type of the object. */
	if (target_arithmetic != 0 && source_arithmetic != 0) {
		converted = fe_sema_convert(ctx, converted, target);
		return converted;
	}

	/* A pointer may be stored in a _Bool: the result tells whether it is null. */
	if (target->kind == FE_TY_BOOL && source->kind == FE_TY_POINTER) {
		converted = fe_sema_convert(ctx, converted, target);
		return converted;
	}

	/*
	 * A nullptr_t value may be stored in a bool, where it is false.
	 *
	 * Procedure referenced: [C23] 6.5.17.2p1 (the left operand has type bool
	 * and the right operand is a pointer or has type nullptr_t).
	 */
	if (target->kind == FE_TY_BOOL && source->kind == FE_TY_NULLPTR) {
		converted = fe_sema_convert(ctx, converted, target);
		return converted;
	}

	/*
	 * An object of type nullptr_t takes a nullptr_t value or a null pointer
	 * constant.
	 *
	 * Procedure referenced: [C23] 6.5.17.2p1 (the left operand has type
	 * nullptr_t and the right operand has type nullptr_t or is a null pointer
	 * constant), 6.3.2.4 (a null pointer constant converts to nullptr_t).
	 */
	if (target->kind == FE_TY_NULLPTR) {
		if (source->kind == FE_TY_NULLPTR)
			return converted;

		is_null = fe_is_null_pointer_constant(ctx, converted);
		if (is_null != 0) {
			converted = fe_sema_convert(ctx, converted, target);
			return converted;
		}

		report_conversion(ctx, &converted->loc, 1, "incompatible types", context, source, target);
		converted = fe_sema_error(ctx, &converted->loc);
		return converted;
	}

	/* A structure or union is assigned from the same type. */
	if (target->kind == FE_TY_STRUCT || target->kind == FE_TY_UNION) {
		same = fe_type_compatible_unqualified(target, source);
		if (same != 0)
			return converted;

		report_conversion(ctx, &converted->loc, 1, "incompatible types", context, source, target);
		converted = fe_sema_error(ctx, &converted->loc);
		return converted;
	}

	/* A pointer is stored from a pointer or a null pointer constant, and from an integer with a warning. */
	if (target->kind == FE_TY_POINTER) {
		converted = assign_to_pointer(ctx, converted, target, context);
		return converted;
	}

	/* An integer takes a pointer's bits with a warning; a floating type does not take a pointer at all. */
	target_integer = fe_type_is_integer(target);
	if (target_integer != 0 && source->kind == FE_TY_POINTER) {
		report_conversion(ctx, &converted->loc, 0, "makes an integer from a pointer without a cast", context, source, target);
		converted = fe_sema_convert(ctx, converted, target);
		return converted;
	}

	/* Nothing else is assigned. */
	report_conversion(ctx, &converted->loc, 1, "incompatible types", context, source, target);
	converted = fe_sema_error(ctx, &converted->loc);

	/* Succeeded: the node that continues after the error. */
	return converted;
}

/*
 * Converts a controlling expression to a value and requires a scalar (C90
 * 6.6.4.1, 6.6.5).
 *
 * Procedure referenced: [C90] 6.6.4.1 (the if statement), 6.6.5 (iteration
 * statements).
 */
struct fe_expr *
fe_sema_condition(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *value;
	int is_error;
	int is_scalar;

	/* An expression that was reported already stays as it is. */
	is_error = is_error_node(ctx, expr);
	if (is_error != 0)
		return expr;

	/* The value of the expression is what is compared with zero. */
	value = fe_sema_rvalue(ctx, expr);
	is_error = is_error_node(ctx, value);
	if (is_error != 0)
		return value;

	/* Only a scalar, which a complex type is among (C99 6.2.5 paragraph 21), can be compared with zero. */
	is_scalar = is_scalar_value(value->type);
	if (is_scalar == 0) {
		report_operand(ctx, &value->loc, "the controlling expression is not a scalar", value->type);
		value = fe_sema_error(ctx, &value->loc);
	}

	/* Succeeded: the scalar value. */
	return value;
}

/*
 * Tells whether expr is a null pointer constant: an integral constant
 * expression with the value 0, or such an expression cast to void * (C90
 * 6.2.2.3).  Parentheses make no difference.
 */
int
fe_is_null_pointer_constant(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	struct fe_const constant;
	const struct fe_type *type;
	int is_integer;
	int status;
	int is_zero;

	/* An expression that was not typed is nothing yet. */
	if (expr->type == NULL)
		return 0;

	type = expr->type;

	/*
	 * The predefined constant nullptr is a null pointer constant.
	 *
	 * Values referenced: [C23] 6.3.2.3p3 (a null pointer constant is an
	 * integer constant expression with the value 0, such an expression cast
	 * to void *, or the predefined constant nullptr), 6.4.4.6p4.
	 */
	if (expr->kind == FE_E_NULLPTR)
		return 1;

	/* An integral constant expression of the value 0. */
	is_integer = fe_type_is_integer(type);
	if (is_integer != 0) {
		status = fe_const_eval(ctx, expr, FE_CONST_INTEGRAL, &constant);
		if (status != 1)
			return 0;

		if (constant.kind != FE_CONST_INT)
			return 0;

		is_zero = fe_const_is_zero(&constant);
		if (is_zero == 0)
			return 0;

		/* Succeeded: the value is zero. */
		return 1;
	}

	/* Otherwise only a cast of such an expression to a pointer to void is one. */
	if (expr->kind != FE_E_CAST)
		return 0;

	if (type->kind != FE_TY_POINTER)
		return 0;

	if (type->base->kind != FE_TY_VOID)
		return 0;

	if (expr->left->type == NULL)
		return 0;

	is_integer = fe_type_is_integer(expr->left->type);
	if (is_integer == 0)
		return 0;

	status = fe_const_eval(ctx, expr->left, FE_CONST_INTEGRAL, &constant);
	if (status != 1)
		return 0;

	if (constant.kind != FE_CONST_INT)
		return 0;

	is_zero = fe_const_is_zero(&constant);
	if (is_zero == 0)
		return 0;

	/* Succeeded: a zero cast to a pointer to void. */
	return 1;
}

/*
 * Tells whether expr is a modifiable lvalue: an lvalue that is not an array,
 * has a complete type, is not const, and is not a structure or union with a
 * const member (C90 6.2.2.1).
 */
int
fe_is_modifiable_lvalue(
	const struct fe_expr *expr)
{
	const struct fe_type *type;
	int is_complete;

	/* Only an lvalue can be assigned to. */
	if (expr->is_lvalue == 0)
		return 0;

	type = expr->type;
	if (type == NULL)
		return 0;

	/* An array, a function and an incomplete type cannot be assigned. */
	if (type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION)
		return 0;

	is_complete = fe_type_is_complete(type);
	if (is_complete == 0)
		return 0;

	/* A const object cannot be assigned. */
	if ((type->quals & FE_QUAL_CONST) != 0)
		return 0;

	/* Neither can a structure or union that has a const member, however deep. */
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) {
		if (type->record->has_const_member != 0)
			return 0;
	}

	/* Succeeded: the object can be assigned. */
	return 1;
}

/*
 * Makes the int 0 node that stands for an expression after an error was reported.
 *
 * The context in its symbol field is the mark by which the checks and
 * fe_const_int know that the mistake is reported already.
 */
struct fe_expr *
fe_sema_error(
	struct fe_ctx *ctx,
	const struct zc_loc *loc)
{
	struct fe_expr *node;

	/* An int 0 at the place of the mistake. */
	node = fe_expr_new(ctx, FE_E_INT, loc);
	node->type = ctx->basic[FE_TY_INT];
	node->int_type = FE_ICT_INT;

	/* The mark that the mistake is reported. */
	node->symbol = (struct fe_symbol *)(void *)ctx;

	/* Succeeded: the stand-in node. */
	return node;
}

/*
 * Warns when an expression statement discards the result of a nodiscard
 * call.
 *
 * Procedure referenced: [C23] 6.7.13.3p4 (a call of a function declared
 * nodiscard, or of a function whose type is a structure, union or
 * enumeration declared nodiscard, evaluated as a void expression, is
 * reported unless the cast is to void), 6.5.18 (the left operand of the
 * comma operator is a void expression).
 */
void
fe_sema_check_discard(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	const struct fe_expr *callee;
	const struct fe_symbol *symbol;
	const struct fe_record *record;
	const char *name;
	const char *message;
	int is_marked;

	/* An expression that reported a mistake has nothing to check. */
	if (expr == NULL)
		return;

	/* Both operands of a comma operator are discarded: the left as a void expression, the right as the value of the statement. */
	if (expr->kind == FE_E_COMMA) {
		fe_sema_check_discard(ctx, expr->left);
		fe_sema_check_discard(ctx, expr->right);
		return;
	}

	/* Only a call returns a value that can be marked. */
	if (expr->kind != FE_E_CALL)
		return;

	/* Finds the function the call names, through the conversions of the callee. */
	callee = expr->left;
	while (callee != NULL &&
	       (callee->kind == FE_E_CONVERT || callee->kind == FE_E_ADDR || callee->kind == FE_E_DEREF))
		callee = callee->left;

	name = NULL;
	message = NULL;
	is_marked = 0;
	if (callee != NULL && callee->kind == FE_E_IDENT && callee->symbol != NULL) {
		symbol = callee->symbol;
		if (symbol->kind == FE_SYM_FUNCTION && symbol->attrs.nodiscard != 0) {
			is_marked = 1;
			name = symbol->name;
			message = symbol->attrs.nodiscard_message;
		}
	}

	/* A returned structure, union or enumeration may be marked by its tag instead. */
	if (is_marked == 0 && expr->type != NULL &&
	    (expr->type->kind == FE_TY_STRUCT || expr->type->kind == FE_TY_UNION || expr->type->kind == FE_TY_ENUM)) {
		record = expr->type->record;
		if (record != NULL && record->attrs != NULL && record->attrs->nodiscard != 0) {
			is_marked = 1;
			name = "call";
			message = record->attrs->nodiscard_message;
			if (callee != NULL && callee->kind == FE_E_IDENT && callee->name != NULL)
				name = callee->name;
		}
	}

	if (is_marked == 0)
		return;

	if (message != NULL)
		zc_warning(ctx->diag, &expr->loc, "ignoring return value of '%s' declared with attribute nodiscard: %s", name, message);
	else
		zc_warning(ctx->diag, &expr->loc, "ignoring return value of '%s' declared with attribute nodiscard", name);
}

/* Tells whether expr is the stand-in node a reported mistake leaves behind. */
static int
is_error_node(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	/* Only an integer node carries the mark. */
	if (expr->kind != FE_E_INT)
		return 0;

	/* The mark is the context itself in the symbol field. */
	if ((const void *)expr->symbol != (const void *)ctx)
		return 0;

	/* Succeeded: the node is the stand-in of a mistake. */
	return 1;
}

/* Types an operand and converts it to a value, for the operators that use the value of their operands. */
static struct fe_expr *
typed_value(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;
	struct fe_expr *value;
	int is_error;

	/* Types the operand. */
	typed = fe_sema_expr(ctx, expr);

	/* An operand that was reported already stays as it is. */
	is_error = is_error_node(ctx, typed);
	if (is_error != 0)
		return typed;

	/* Takes its value: an lvalue is read, an array or a function becomes a pointer. */
	value = fe_sema_rvalue(ctx, typed);

	/* Succeeded: the operand as a value. */
	return value;
}

/* Makes a conversion node that takes expr to type, a node that is never an lvalue. */
static struct fe_expr *
convert_node(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type)
{
	struct fe_expr *node;

	/* The node converts its operand, which keeps its own type and lvalue-ness. */
	node = fe_expr_new(ctx, FE_E_CONVERT, &expr->loc);
	node->left = expr;
	node->type = type->unqualified;

	/* Succeeded: the conversion node. */
	return node;
}

/* Makes an integer constant node of type size_t, as a folded sizeof or offsetof is. */
static struct fe_expr *
constant_node(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	uint64_t value)
{
	struct fe_expr *node;

	/* An unsigned long constant, the type of size_t on every target. */
	node = fe_expr_new(ctx, FE_E_INT, loc);
	node->type = ctx->size_type;
	node->int_type = FE_ICT_ULONG;
	node->int_value = value;

	/* Succeeded: the constant node. */
	return node;
}

/* Returns the type an operand takes into an arithmetic conversion: the promoted type of a bit-field, else its own. */
static const struct fe_type *
operand_type(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	const struct fe_type *type;

	/* A bit-field is promoted by its width, not by its declared type. */
	if (expr->is_bitfield != 0) {
		type = bitfield_promoted(ctx, expr);
		return type;
	}

	/* Succeeded: the type of the operand. */
	return expr->type;
}

/*
 * Returns the type of a character constant of the given prefix (C90 6.1.3.4).
 *
 * Values referenced: [C23] 6.4.4.5p12 (a UTF-8 character constant has type
 * char8_t, which is unsigned char: 7.30p3).
 */
static const struct fe_type *
char_constant_type(
	struct fe_ctx *ctx,
	enum fe_char_kind kind)
{
	/* A wide character constant has the type wchar_t. */
	if (kind == FE_CHAR_WIDE)
		return ctx->wchar_type;

	/* A u8 constant is a char8_t, which C23 adds. */
	if (kind == FE_CHAR_UTF8 && ctx->options->standard >= FE_STD_C23)
		return ctx->basic[FE_TY_UCHAR];

	/* The prefixes of the later standards name the types char16_t and char32_t. */
	if (kind == FE_CHAR_UTF16)
		return ctx->basic[FE_TY_USHORT];

	if (kind == FE_CHAR_UTF32)
		return ctx->basic[FE_TY_UINT];

	/* Succeeded: an ordinary character constant is an int. */
	return ctx->basic[FE_TY_INT];
}

/*
 * Returns the type of the elements of a string literal of the given prefix (C90 6.1.4).
 *
 * Values referenced: [C23] 6.4.5p6 (the elements of a UTF-8 string literal
 * have type char8_t, which is unsigned char: 7.30p3).
 */
static const struct fe_type *
string_element_type(
	struct fe_ctx *ctx,
	enum fe_char_kind kind)
{
	/* A wide string literal has elements of type wchar_t. */
	if (kind == FE_CHAR_WIDE)
		return ctx->wchar_type;

	/* A u8 string has elements of type char8_t from C23 on. */
	if (kind == FE_CHAR_UTF8 && ctx->options->standard >= FE_STD_C23)
		return ctx->basic[FE_TY_UCHAR];

	/* The prefixes of the later standards name the types char16_t and char32_t. */
	if (kind == FE_CHAR_UTF16)
		return ctx->basic[FE_TY_USHORT];

	if (kind == FE_CHAR_UTF32)
		return ctx->basic[FE_TY_UINT];

	/* Succeeded: an ordinary string literal is an array of char. */
	return ctx->basic[FE_TY_CHAR];
}

/*
 * Finds the object whose storage an lvalue designates, or NULL.
 *
 * A name designates its own object, a member of a structure the object that
 * holds the structure, and a dereference the object a pointer was made from
 * when the pointer is an array that decayed, the address of an object, or such
 * a pointer moved by an integer.
 */
static struct fe_symbol *
root_symbol(
	const struct fe_expr *expr)
{
	struct fe_symbol *symbol;

	/* Chooses by the kind of lvalue. */
	switch (expr->kind) {
	case FE_E_IDENT:
		/* A name designates an object when it names one. */
		if (expr->symbol == NULL)
			return NULL;

		if (expr->symbol->kind != FE_SYM_OBJECT)
			return NULL;

		return expr->symbol;

	case FE_E_COMPOUND_LITERAL:
		/* A compound literal designates the unnamed object it makes, which has the storage class it was written with (6.5.3.6p7). */
		return expr->literal_object;

	case FE_E_MEMBER:
	case FE_E_REAL:
	case FE_E_IMAG:
		/* A member or a part of a complex number lies inside the object it is selected from. */
		symbol = root_symbol(expr->left);
		return symbol;

	case FE_E_DEREF:
		/* The pointer may have been made from an object. */
		symbol = pointer_root_symbol(expr->left);
		return symbol;

	default:
		break;
	}

	/* Any other lvalue has no object a name gives. */
	return NULL;
}

/* Finds the object a pointer value was made from, or NULL: a decayed array, the address of an object, or one moved by an integer. */
static struct fe_symbol *
pointer_root_symbol(
	const struct fe_expr *expr)
{
	struct fe_symbol *symbol;

	/* Chooses by the kind of pointer value. */
	switch (expr->kind) {
	case FE_E_CONVERT:
		/* An array that decayed is its own object; any other conversion keeps the pointer it was given. */
		if (expr->left->type->kind == FE_TY_ARRAY) {
			symbol = root_symbol(expr->left);
			return symbol;
		}

		symbol = pointer_root_symbol(expr->left);
		return symbol;

	case FE_E_CAST:
		symbol = pointer_root_symbol(expr->left);
		return symbol;

	case FE_E_ADDR:
		symbol = root_symbol(expr->left);
		return symbol;

	case FE_E_BINARY:
		/* A pointer moved by an integer is made from the object of the pointer operand. */
		if (expr->op != FE_P_PLUS && expr->op != FE_P_MINUS)
			return NULL;

		symbol = pointer_root_symbol(expr->left);
		if (symbol == NULL && expr->op == FE_P_PLUS)
			symbol = pointer_root_symbol(expr->right);

		return symbol;

	default:
		break;
	}

	/* Any other pointer value has no object that is known. */
	return NULL;
}

/* Tells whether type is a pointer to a complete object type, which pointer arithmetic needs: 1 or 0. */
static int
is_object_pointer(
	const struct fe_type *type)
{
	int is_object;
	int is_complete;

	/* Only a pointer has a target. */
	if (type->kind != FE_TY_POINTER)
		return 0;

	/* A function, void or an incomplete type has no size to step by. */
	is_object = fe_type_is_object(type->base);
	if (is_object == 0)
		return 0;

	is_complete = fe_type_is_complete(type->base);
	if (is_complete == 0)
		return 0;

	/* Succeeded: a pointer to a complete object type. */
	return 1;
}

/* Tells whether type is the type of va_list, or what a va_list argument decays to: 1 or 0. */
static int
is_va_list_type(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *list;
	int compatible;

	list = ctx->va_list_type;

	/* The type itself. */
	compatible = fe_type_compatible_unqualified(type, list);
	if (compatible != 0)
		return 1;

	/* Where va_list is an array, a parameter of that type is a pointer to its element. */
	if (list->kind == FE_TY_ARRAY && type->kind == FE_TY_POINTER) {
		compatible = fe_type_compatible_unqualified(type->base, list->base);
		if (compatible != 0)
			return 1;
	}

	/* Anything else is not a va_list. */
	return 0;
}

/* Tells whether name is a function after which the program continues twice: 1 or 0. */
static int
is_returns_twice(
	const char *name)
{
	size_t count;
	size_t index;
	int different;

	/* Looks for the name in the table. */
	count = sizeof(returns_twice_names) / sizeof(returns_twice_names[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(name, returns_twice_names[index]);
		if (different == 0)
			return 1;
	}

	/* The name is not in the table. */
	return 0;
}

/*
 * Writes type in words for a diagnostic, naming the boolean type as the standard spells it.
 *
 * Values referenced: [C23] 6.4.1 paragraph 3 (bool is the spelling of _Bool
 * in C23).
 *
 * The words are those of fe_type_print; the word _Bool becomes bool in C23
 * (a keyword is no tag, so every _Bool in the words is the type).
 */
static void
print_type_words(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	struct zc_buf *out)
{
	struct zc_buf raw;
	const char *text;
	size_t length;
	size_t index;
	int is_word;
	int differs;

	/* A standard before C23 has the words as they are. */
	if (ctx->options->standard < FE_STD_C23) {
		fe_type_print(type, out);
		return;
	}

	zc_buf_init(&raw);
	fe_type_print(type, &raw);
	text = (const char *)raw.data;
	length = raw.length;

	/* Copies the words, changing the whole word _Bool. */
	for (index = 0; index < length; index++) {
		/* The word is five letters, after the start, a space or a parenthesis, and before the end, a space, a comma or a parenthesis. */
		is_word = 0;
		if (index + 5 <= length) {
			differs = strncmp(text + index, "_Bool", 5);
			if (differs == 0)
				is_word = 1;
		}

		if (is_word != 0 && index > 0 && text[index - 1] != ' ' && text[index - 1] != '(')
			is_word = 0;

		if (is_word != 0 && index + 5 < length && text[index + 5] != ' ' && text[index + 5] != ',' && text[index + 5] != ')')
			is_word = 0;

		if (is_word != 0) {
			zc_buf_puts(out, "bool");
			index += 4;
			continue;
		}

		zc_buf_putc(out, text[index]);
	}

	/* Ends the text with a NUL that is not part of the length, as fe_type_print does. */
	zc_buf_putc(out, 0);
	out->length--;
	zc_buf_free(&raw);
}

/* Reports an error that names the type of one operand. */
static void
report_operand(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *message,
	const struct fe_type *type)
{
	struct zc_buf text;

	/* Writes the type in words, then the message with it. */
	zc_buf_init(&text);
	print_type_words(ctx, type, &text);
	zc_error(ctx->diag, loc, "%s (have '%s')", message, (const char *)text.data);
	zc_buf_free(&text);
}

/* Reports an error that names the types of two operands. */
static void
report_operands(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *message,
	const struct fe_type *left,
	const struct fe_type *right)
{
	struct zc_buf left_text;
	struct zc_buf right_text;

	/* Writes both types in words, then the message with them. */
	zc_buf_init(&left_text);
	zc_buf_init(&right_text);
	print_type_words(ctx, left, &left_text);
	print_type_words(ctx, right, &right_text);
	zc_error(ctx->diag, loc, "%s (have '%s' and '%s')", message, (const char *)left_text.data, (const char *)right_text.data);
	zc_buf_free(&left_text);
	zc_buf_free(&right_text);
}

/* Reports a conversion that the rules of assignment forbid, as an error or as a warning, naming both types. */
static void
report_conversion(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	int is_error,
	const char *message,
	const char *context,
	const struct fe_type *from,
	const struct fe_type *to)
{
	struct zc_buf from_text;
	struct zc_buf to_text;

	/* Writes both types in words. */
	zc_buf_init(&from_text);
	zc_buf_init(&to_text);
	print_type_words(ctx, from, &from_text);
	print_type_words(ctx, to, &to_text);

	/* An error stops the translation, a warning only says what was done. */
	if (is_error != 0)
		zc_error(ctx->diag, loc, "%s in %s: from '%s' to '%s'", message, context, (const char *)from_text.data, (const char *)to_text.data);
	else
		zc_warning(ctx->diag, loc, "%s in %s: from '%s' to '%s'", message, context, (const char *)from_text.data, (const char *)to_text.data);

	zc_buf_free(&from_text);
	zc_buf_free(&to_text);
}

/*
 * Reports an ordered comparison of a pointer to void with a pointer to an object.
 *
 * It breaks the constraint of C90 6.3.8 that both operands point to
 * compatible object types, so a diagnostic is required: a warning, which
 * -pedantic-errors turns into an error.
 */
static void
report_pointer_order(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const struct fe_type *left,
	const struct fe_type *right)
{
	struct zc_buf left_text;
	struct zc_buf right_text;
	int is_error;

	/* Writes both types in words. */
	zc_buf_init(&left_text);
	zc_buf_init(&right_text);
	print_type_words(ctx, left, &left_text);
	print_type_words(ctx, right, &right_text);

	/* The pedantic-errors mode makes every violation of a constraint an error. */
	is_error = 0;
	if (ctx->options->pedantic_errors != 0)
		is_error = 1;

	if (is_error != 0)
		zc_error(ctx->diag, loc, "ordered comparison of a pointer to void with a pointer to an object (have '%s' and '%s')", (const char *)left_text.data, (const char *)right_text.data);
	else
		zc_warning(ctx->diag, loc, "ordered comparison of a pointer to void with a pointer to an object (have '%s' and '%s')", (const char *)left_text.data, (const char *)right_text.data);

	zc_buf_free(&left_text);
	zc_buf_free(&right_text);
}

/*
 * Declares the function a call names without a declaration, as if
 * "extern int name();" stood in the innermost block (C90 6.3.2.2), which
 * the later standards no longer allow: the symbol is made, after an error.
 *
 * The function is the one entity of that name for the whole translation
 * unit, so a declaration of it elsewhere has to agree.
 */
static struct fe_symbol *
declare_implicit(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	struct fe_symbol *symbol;
	struct fe_symbol *entity;
	struct fe_symbol **slot;

	/* The new function has external linkage and the type function() returning int. */
	symbol = fe_scope_declare(ctx, expr->name, FE_SYM_FUNCTION, &expr->loc);
	symbol->type = implicit_function_type(ctx);
	symbol->storage = FE_SC_EXTERN;
	symbol->linkage = FE_LINK_EXTERNAL;
	symbol->implicit = 1;
	symbol->used = 1;

	/* Joins the entity of that name, or becomes it. */
	entity = fe_scope_entity(ctx, expr->name);
	if (entity == NULL) {
		fe_scope_set_entity(ctx, symbol);
		slot = zc_vec_push(&ctx->file_symbols);
		*slot = symbol;
	} else if (entity->kind == FE_SYM_FUNCTION) {
		symbol->entity = entity;
		symbol->type = entity->type;
		entity->used = 1;
	} else {
		/* An object of that name exists in a scope that is not visible here. */
		zc_error(ctx->diag, &expr->loc, "'%s' was declared as something other than a function", expr->name);
		symbol->entity = entity;
	}

	/* The later standards require a declaration before a call ([C99] 6.5.1 paragraph 2: an identifier is declared); the symbol is kept so one mistake is not reported again at every call. */
	if (ctx->options->standard != FE_STD_C89)
		zc_error(ctx->diag, &expr->loc, "implicit declaration of function '%s'", expr->name);
	else if (ctx->options->warn_all != 0)
		zc_warning(ctx->diag, &expr->loc, "implicit declaration of function '%s'", expr->name);

	/* Succeeded: the function, declared in the innermost block. */
	return symbol;
}

/* Types a call of an extension builtin: the call becomes a builtin node and the extension typing finishes it. */
static struct fe_expr *
sema_builtin_call(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	enum fe_builtin builtin)
{
	struct fe_expr *typed;

	/* The node no longer calls a function by name; it names the builtin, and keeps its arguments. */
	expr->kind = FE_E_BUILTIN_CALL;
	expr->builtin = builtin;
	expr->name = expr->left->name;
	expr->left = NULL;

	/* The typing of the builtin knows its arguments and its result. */
	typed = fe_builtin_sema(ctx, expr);

	/* Succeeded: the typed builtin call. */
	return typed;
}

/*
 * Tells whether a call of name, which is not declared, means the builtin alloca: 1 or 0.
 *
 * The GNU dialect of C89 has it, in a hosted program.  ISO C leaves the name
 * to the program, and from C99 on the missing declaration is an error.
 */
static int
is_builtin_alloca(
	const struct fe_ctx *ctx,
	const char *name)
{
	int different;

	/* Only the one name is meant. */
	different = strcmp(name, "alloca");
	if (different != 0)
		return 0;

	/* The dialect and the environment decide. */
	if (ctx->options->standard != FE_STD_C89 || ctx->options->gnu_dialect == 0 || ctx->options->freestanding != 0)
		return 0;

	/* Reports the builtin. */
	return 1;
}

/*
 * Converts the arguments of a call and checks their number (C90 6.3.2.2).
 *
 * A function with a prototype takes each argument as an assignment to the
 * parameter; an argument in the variable part, and every argument of a
 * function without a prototype, gets the default argument promotions.
 * Returns 0, or -1 after reporting a wrong number of arguments.
 */
static int
check_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	const struct fe_type *function_type)
{
	const struct fe_func_info *info;
	struct fe_expr *argument;
	unsigned index;
	int is_error;

	info = function_type->func;

	/* A call has to pass as many arguments as the prototype lists, or more for a variable list. */
	if (info != NULL && info->prototyped != 0) {
		if (call->arg_count < info->param_count) {
			zc_error(ctx->diag, &call->loc, "too few arguments in the call");
			return -1;
		}

		if (call->arg_count > info->param_count && info->variadic == 0) {
			zc_error(ctx->diag, &call->loc, "too many arguments in the call");
			return -1;
		}
	}

	/* An old-style definition that is known and takes another number of arguments is worth a warning. */
	if (info != NULL && info->prototyped == 0 && info->old_style != 0) {
		if (call->arg_count != info->param_count)
			zc_warning(ctx->diag, &call->loc, "the call passes %u arguments to a function defined with %u", call->arg_count, info->param_count);
	}

	/* Converts each argument to the parameter, or promotes it. */
	for (index = 0; index < call->arg_count; index++) {
		argument = call->args[index];
		is_error = is_error_node(ctx, argument);
		if (is_error != 0)
			continue;

		/* A parameter the prototype lists takes the argument as an assignment. */
		if (info != NULL && info->prototyped != 0 && index < info->param_count) {
			call->args[index] = fe_sema_assign_convert(ctx, argument, info->params[index].type, "argument");
			continue;
		}

		/* The rest are promoted by the default rules. */
		call->args[index] = default_argument(ctx, argument);

		/* A function of the Microsoft convention is not passed a long double, whether the variable part or a missing prototype lets one in. */
		if (FE_FUNC_IS_MS(info) && call->args[index]->type != NULL &&
		    (call->args[index]->type->kind == FE_TY_LDOUBLE || call->args[index]->type->kind == FE_TY_COMPLEX_LDOUBLE))
			zc_error(ctx->diag, &call->args[index]->loc, "'long double' cannot be passed to or returned from an ms_abi function");
	}

	/* Succeeded: the arguments are converted. */
	return 0;
}

/* Applies the default argument promotions to an argument (C90 6.3.2.2): the integral promotions, and float to double. */
static struct fe_expr *
default_argument(
	struct fe_ctx *ctx,
	struct fe_expr *argument)
{
	struct fe_expr *converted;
	const struct fe_type *type;

	/* A bit-field is promoted by its width; any other operand by its type. */
	type = operand_type(ctx, argument);
	if (argument->is_bitfield == 0)
		type = fe_type_default_arg(ctx, type);

	converted = fe_sema_convert(ctx, argument, type);

	/* Succeeded: the promoted argument. */
	return converted;
}

/* Converts a value to a pointer type as an assignment does (C90 6.3.16.1), warning where the rules forbid a conversion that code relies on. */
static struct fe_expr *
assign_to_pointer(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *target,
	const char *context)
{
	struct fe_expr *converted;
	const struct fe_type *source;
	const struct fe_type *target_base;
	const struct fe_type *source_base;
	int is_null;
	int is_integer;
	unsigned target_element_quals;
	unsigned source_element_quals;
	const struct fe_type *element;
	int compatible;
	int contains;
	int different;

	source = expr->type;

	/* A null pointer constant becomes a null pointer of any type. */
	is_null = fe_is_null_pointer_constant(ctx, expr);
	if (is_null != 0) {
		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/*
	 * A value of type nullptr_t is a null pointer of any pointer type.
	 *
	 * Procedure referenced: [C23] 6.3.2.4p1 (any value of type nullptr_t
	 * may be converted to any pointer type), 6.5.17.2p1 (the right operand
	 * has type nullptr_t).
	 */
	if (source->kind == FE_TY_NULLPTR) {
		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* An integer that is not a null pointer constant makes a pointer by its bits, with a warning. */
	is_integer = fe_type_is_integer(source);
	if (is_integer != 0) {
		report_conversion(ctx, &expr->loc, 0, "makes a pointer from an integer without a cast", context, source, target);
		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* Only a pointer is left that can be stored in a pointer. */
	if (source->kind != FE_TY_POINTER) {
		report_conversion(ctx, &expr->loc, 1, "incompatible types", context, source, target);
		converted = fe_sema_error(ctx, &expr->loc);
		return converted;
	}

	target_base = target->base;
	source_base = source->base;

	/* A pointer to a compatible type must not lose a qualifier of what it points to. */
	compatible = pointers_compatible_ignoring_quals(target, source);
	if (compatible != 0) {
		/* _Atomic changes the type itself, so pointers that differ in it point to different types. */
		if (((target_base->quals ^ source_base->quals) & FE_QUAL_ATOMIC) != 0) {
			report_conversion(ctx, &expr->loc, 0, "incompatible pointer types", context, source, target);
			converted = fe_sema_convert(ctx, expr, target);
			return converted;
		}

		contains = qualifiers_contain(target_base->quals, source_base->quals);
		if (contains == 0)
			report_conversion(ctx, &expr->loc, 0, "discards a qualifier of the pointed-to type", context, source, target);

		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* Pointers to arrays whose elements differ only in qualifiers: the qualifiers of an array are those of its elements, so this is the conversion of the pointer to the more qualified type. */
	different = array_pointees_differ_in_quals(target_base, source_base, &target_element_quals, &source_element_quals);
	if (different != 0) {
		contains = qualifiers_contain(target_element_quals, source_element_quals);
		if (contains == 0)
			report_conversion(ctx, &expr->loc, 0, "discards a qualifier of the pointed-to type", context, source, target);

		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* A pointer to void and a pointer to an object or an incomplete type convert to each other. */
	if (target_base->kind == FE_TY_VOID && source_base->kind != FE_TY_FUNCTION) {
		/* The qualifiers of an array are those of its innermost element; _Atomic is set aside because a pointer to void may hold the address of an atomic object. */
		element = source_base;
		while (element->kind == FE_TY_ARRAY)
			element = element->base;

		contains = qualifiers_contain(target_base->quals, element->quals & ~FE_QUAL_ATOMIC);
		if (contains == 0)
			report_conversion(ctx, &expr->loc, 0, "discards a qualifier of the pointed-to type", context, source, target);

		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	if (source_base->kind == FE_TY_VOID && target_base->kind != FE_TY_FUNCTION) {
		/* The same holds for a target that is an array: the qualifiers of its innermost element have to cover those of the void. */
		element = target_base;
		while (element->kind == FE_TY_ARRAY)
			element = element->base;

		contains = qualifiers_contain(element->quals, source_base->quals);
		if (contains == 0)
			report_conversion(ctx, &expr->loc, 0, "discards a qualifier of the pointed-to type", context, source, target);

		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* A pointer to void and a pointer to a function convert to each other too, as an extension that only -pedantic reports. */
	if (ctx->options->pedantic == 0 &&
	    (target_base->kind == FE_TY_VOID || source_base->kind == FE_TY_VOID)) {
		converted = fe_sema_convert(ctx, expr, target);
		return converted;
	}

	/* Any other pair of pointers is a constraint violation that existing code commits, so it is a warning. */
	report_conversion(ctx, &expr->loc, 0, "incompatible pointer types", context, source, target);
	converted = fe_sema_convert(ctx, expr, target);

	/* Succeeded: the value as a pointer of the target type. */
	return converted;
}

/*
 * Returns the type of the pointer a conditional expression has when both
 * operands are pointers (C90 6.3.15), or NULL when they do not agree.
 *
 * Pointers to compatible types give a pointer to their composite type, and
 * a pointer to void with a pointer to an object or an incomplete type gives
 * a pointer to void; either way the result points to a type with the
 * qualifiers of both.
 */
static const struct fe_type *
merged_pointer(
	struct fe_ctx *ctx,
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_type *left_base;
	const struct fe_type *right_base;
	const struct fe_type *base;
	const struct fe_type *composite;
	const struct fe_type *pointer;
	unsigned quals;
	int compatible;

	left_base = left->base;
	right_base = right->base;
	quals = left_base->quals | right_base->quals;

	/* Pointers to compatible types point to their composite type. */
	compatible = pointers_compatible_ignoring_quals(left, right);
	if (compatible != 0) {
		composite = fe_type_composite(ctx, left_base->unqualified, right_base->unqualified);
		base = fe_type_qualified(ctx, composite, quals);
		pointer = fe_type_pointer(ctx, base);
		return pointer;
	}

	/* A pointer to void absorbs a pointer to an object or an incomplete type. */
	if (left_base->kind == FE_TY_VOID && right_base->kind != FE_TY_FUNCTION) {
		base = fe_type_qualified(ctx, left_base->unqualified, quals);
		pointer = fe_type_pointer(ctx, base);
		return pointer;
	}

	if (right_base->kind == FE_TY_VOID && left_base->kind != FE_TY_FUNCTION) {
		base = fe_type_qualified(ctx, right_base->unqualified, quals);
		pointer = fe_type_pointer(ctx, base);
		return pointer;
	}

	/* The pointers do not agree. */
	return NULL;
}

/*
 * Returns the type in which a conditional expression or an equality
 * comparison takes a pointer to void and a pointer to a function, or NULL for
 * any other pair of pointers.
 *
 * The pair breaks the constraints of C99 6.5.15 paragraph 3 and 6.5.9
 * paragraph 2.  As an extension the pointer to the function converts to the
 * pointer to void; -pedantic reports it, as it does for an assignment, and
 * -pedantic-errors makes it an error.
 */
static const struct fe_type *
void_and_function_pointer(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *context,
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_type *result;
	const struct fe_type *function;

	/* Finds which operand is which. */
	if (left->base->kind == FE_TY_VOID && right->base->kind == FE_TY_FUNCTION) {
		result = left;
		function = right;
	} else if (left->base->kind == FE_TY_FUNCTION && right->base->kind == FE_TY_VOID) {
		result = right;
		function = left;
	} else {
		return NULL;
	}

	/* Only the pedantic modes ask for the diagnostic of the standard. */
	if (ctx->options->pedantic != 0 || ctx->options->pedantic_errors != 0)
		report_conversion(ctx, loc, ctx->options->pedantic_errors, "conversion of a pointer to a function to a pointer to void", context, function, result);

	/* Succeeded: the pointer to void. */
	return result->unqualified;
}

/* Converts an operand that meets a pointer, a pointer or a null pointer constant, to that pointer type. */
static struct fe_expr *
pointer_operand(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *pointer)
{
	struct fe_expr *converted;

	/* The operand gets the pointer type; a conversion node is made only if it differs. */
	converted = fe_sema_convert(ctx, expr, pointer);

	/* Succeeded: the operand as the pointer. */
	return converted;
}

/* Tells whether an operand of a binary operator is a stand-in for a reported mistake: 1 or 0. */
static int
operands_failed(
	const struct fe_ctx *ctx,
	const struct fe_expr *left,
	const struct fe_expr *right)
{
	int is_error;

	/* Either operand was reported already. */
	is_error = is_error_node(ctx, left);
	if (is_error != 0)
		return 1;

	is_error = is_error_node(ctx, right);
	if (is_error != 0)
		return 1;

	/* Both operands are fine. */
	return 0;
}

/*
 * Makes the use of an enumeration constant of a 128-bit type a cast of a 64-bit constant.
 *
 * A constant node holds 64 bits.  On the targets that have the 128-bit types
 * the value fits long when it is negative and unsigned long otherwise, except
 * a negative one below the least long, for which the enumeration is an error
 * when its list ends.
 */
static void
sema_wide_enumerator(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_symbol *symbol)
{
	struct fe_expr *constant;

	/* The value, in the 64-bit type that keeps its sign. */
	constant = fe_expr_new(ctx, FE_E_INT, &expr->loc);
	constant->int_value = symbol->enum_value;
	if (symbol->enum_negative != 0) {
		constant->int_type = FE_ICT_LONG;
		constant->type = ctx->basic[FE_TY_LONG];
	} else {
		constant->int_type = FE_ICT_ULONG;
		constant->type = ctx->basic[FE_TY_ULONG];
	}

	/* The name becomes the conversion of that value to the type of the constant. */
	expr->kind = FE_E_CAST;
	expr->type_operand = symbol->type;
	expr->left = constant;
	expr->type = symbol->type;
	expr->is_lvalue = 0;
}

/* Types an identifier, declaring a function implicitly when called. */
static struct fe_expr *
sema_ident(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	int is_callee)
{
	struct fe_expr *node;
	struct fe_symbol *symbol;
	struct fe_reference *reference;

	symbol = fe_scope_lookup(ctx, expr->name);

	/* A name that is not declared is a function declared implicitly when it is called, and a mistake otherwise. */
	if (symbol == NULL) {
		if (is_callee == 0) {
			zc_error(ctx->diag, &expr->loc, "undeclared identifier '%s'", expr->name);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		symbol = declare_implicit(ctx, expr);
	}

	/* Inside an OpenMP construct the name means what the constructs around it make of it. */
	symbol = fe_omp_bind_implicit(ctx, symbol, &expr->loc);

	/*
	 * The name an underspecified declaration declares is not in scope in its
	 * own initializer, and the outer name it hides is not visible there
	 * either, so any use is an error; the first use reports it, and the
	 * others of the same initializer are left to that report.
	 *
	 * Procedure referenced: [C23] 6.2.1p7 (the scope of an identifier
	 * declared with an inferred type starts when the declaration is
	 * complete), 6.7.10p2 footnote 163 and EXAMPLE 2.
	 */
	if (symbol->in_own_initializer != 0) {
		if (symbol->in_own_initializer == 1) {
			zc_error(ctx->diag, &expr->loc, "'%s' is used in its own type-inferred initializer", expr->name);
			symbol->in_own_initializer = 2;
		}

		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A use of a name marked deprecated warns. */
	fe_attr_note_use(ctx, &symbol->attrs, expr->name, &expr->loc);

	/* What the name denotes decides what the node becomes. */
	switch (symbol->kind) {
	case FE_SYM_OBJECT:
		/* An object is an lvalue of its declared type. */
		expr->symbol = symbol;
		expr->type = symbol->type;
		expr->is_lvalue = 1;
		break;

	case FE_SYM_FUNCTION:
		/* A function designator has the function type and is not an lvalue. */
		expr->symbol = symbol;
		expr->type = symbol->type;
		expr->is_lvalue = 0;
		break;

	case FE_SYM_ENUM_CONST:
		/* While its enumeration is being read, a constant may have a 128-bit type. */
		if (symbol->type->kind == FE_TY_INT128 || symbol->type->kind == FE_TY_UINT128) {
			sema_wide_enumerator(ctx, expr, symbol);
			break;
		}

		/* Any other enumeration constant is a constant of its value, in the type its enumeration gave it (int before C23). */
		expr->kind = FE_E_INT;
		expr->int_value = symbol->enum_value;
		expr->int_type = FE_ICT_INT;
		expr->type = symbol->type;
		expr->is_lvalue = 0;
		break;

	default:
		/* A typedef name, or anything else that is not a value. */
		zc_error(ctx->diag, &expr->loc, "'%s' does not name a value", expr->name);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Marks the declaration, and the entity it belongs to, as referenced. */
	symbol->used = 1;
	if (symbol->entity != NULL)
		symbol->entity->used = 1;

	/* A reference to a static function counts when the function it stands in is reached, and at file scope always. */
	if (symbol->kind == FE_SYM_FUNCTION && symbol->linkage == FE_LINK_INTERNAL) {
		if (ctx->function == NULL) {
			symbol->entity->is_root = 1;
		} else {
			reference = zc_arena_alloc(&ctx->arena, sizeof(*reference), 8);
			reference->entity = symbol->entity;
			reference->next = ctx->function->references;
			ctx->function->references = reference;
		}
	}

	/* The first reference to an identifier with internal linkage from a function body is kept for the inline rules (C99 6.7.4p3). */
	if (ctx->function != NULL &&
	    ctx->function->refers_internal == 0 &&
	    symbol->linkage == FE_LINK_INTERNAL &&
	    (symbol->kind == FE_SYM_OBJECT || symbol->kind == FE_SYM_FUNCTION)) {
		ctx->function->refers_internal = 1;
		ctx->function->internal_ref_loc = expr->loc;
	}

	/* Succeeded: the typed name. */
	return expr;
}

/*
 * Types a constant (C90 6.1.3, 6.1.4).
 *
 * An integer constant has the type its suffix and size gave it, a character
 * constant is an int (a wide one a wchar_t), a floating constant the type of
 * its suffix, and a string literal an array of char (of wchar_t when wide)
 * that is an lvalue.  A long long constant is an extension in C89.
 */
static struct fe_expr *
sema_constant(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	const struct fe_type *element;
	enum fe_type_kind kind;

	/* Chooses by the kind of constant. */
	switch (expr->kind) {
	case FE_E_INT:
		/* A character constant has the type of its prefix; any other has the type of its suffix. */
		if (expr->is_char_constant != 0) {
			expr->type = char_constant_type(ctx, expr->char_kind);
			break;
		}

		kind = int_constant_kinds[expr->int_type];
		if (kind == FE_TY_BITINT)
			expr->type = fe_type_bitint(ctx, expr->int_bit_width, 0);
		else if (kind == FE_TY_UBITINT)
			expr->type = fe_type_bitint(ctx, expr->int_bit_width, 1);
		else
			expr->type = ctx->basic[kind];

		/* long long is an extension of the dialect, which -pedantic asks to be reported once. */
		if ((expr->int_type == FE_ICT_LLONG || expr->int_type == FE_ICT_ULLONG) && ctx->options->standard == FE_STD_C89)
			fe_extension(ctx, &expr->loc, expr->from_system_header, FE_EXT_LONG_LONG, "a long long integer constant");

		break;

	case FE_E_FLOAT:
		/* The suffix chooses among float, double and long double. */
		kind = FE_TY_DOUBLE;
		if (expr->float_type == FE_FCT_FLOAT)
			kind = FE_TY_FLOAT;
		else if (expr->float_type == FE_FCT_LONG_DOUBLE)
			kind = FE_TY_LDOUBLE;

		expr->type = ctx->basic[kind];
		break;

	default:
		/* A string literal is an array of its elements, of the length that includes the terminating zero. */
		element = string_element_type(ctx, expr->string->char_kind);
		expr->type = fe_type_array(ctx, element, expr->string->element_count, 1);
		expr->is_lvalue = 1;
		break;
	}

	/* Succeeded: the typed constant. */
	return expr;
}

/*
 * Types a call (C90 6.3.2.2).
 *
 * The callee is a function or a pointer to one.  An undeclared name that is
 * called is declared implicitly, and a name that begins with __builtin_ or
 * __zcc_atomic_, an undeclared one of the GNU __atomic_ operations, or an
 * undeclared one of the __sync_ family that the builtins know, is a builtin
 * the extension typing finishes.  The arguments are converted as the
 * prototype says, or promoted when there is none.
 */
static struct fe_expr *
sema_call(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *callee;
	struct fe_expr *node;
	struct fe_symbol *symbol;
	const struct fe_symbol *declared;
	const struct fe_type *function_type;
	const struct fe_type *result;
	enum fe_builtin builtin;
	unsigned index;
	int is_error;
	int is_builtin_name;
	int is_complex_name;
	int is_atomic_name;
	int is_gnu_atomic_name;
	int is_unreachable_name;
	int is_sync_name;
	int is_alloca_name;
	int is_twice;
	int status;

	callee = expr->left;

	/* A direct call by a name: a builtin, or a function that may need a declaration. */
	if (callee->kind == FE_E_IDENT && callee->type == NULL) {
		symbol = fe_scope_lookup(ctx, callee->name);
		is_builtin_name = strncmp(callee->name, "__builtin_", 10);
		is_complex_name = strcmp(callee->name, "__zcc_complex");
		is_atomic_name = strncmp(callee->name, "__zcc_atomic_", 13);
		is_gnu_atomic_name = strncmp(callee->name, "__atomic_", 9);
		is_unreachable_name = strcmp(callee->name, "__zcc_unreachable");
		is_sync_name = strncmp(callee->name, "__sync_", 7);

		/* The GNU dialect knows alloca without a declaration, which -Wall still misses. */
		is_alloca_name = 0;
		if (symbol == NULL)
			is_alloca_name = is_builtin_alloca(ctx, callee->name);

		if (is_alloca_name != 0) {
			if (ctx->options->warn_all != 0)
				zc_warning(ctx->diag, &callee->loc, "implicit declaration of function '%s'", callee->name);

			callee->name = "__builtin_alloca";
			node = sema_builtin_call(ctx, expr, FE_BUILTIN_ALLOCA);
			return node;
		}

		/* An undeclared __sync_ operation is a builtin; any other __sync_ name is an ordinary function of the runtime. */
		if (symbol == NULL && is_sync_name == 0) {
			builtin = fe_builtin_lookup(ctx, callee->name);
			if (builtin != FE_BUILTIN_NONE) {
				node = sema_builtin_call(ctx, expr, builtin);
				return node;
			}
		}

		if (symbol == NULL && (is_builtin_name == 0 || is_complex_name == 0 || is_atomic_name == 0 || is_gnu_atomic_name == 0 || is_unreachable_name == 0)) {
			builtin = fe_builtin_lookup(ctx, callee->name);
			if (builtin == FE_BUILTIN_NONE) {
				zc_error(ctx->diag, &callee->loc, "unsupported builtin '%s'", callee->name);
				node = fe_sema_error(ctx, &expr->loc);
				return node;
			}

			node = sema_builtin_call(ctx, expr, builtin);
			return node;
		}

		/* A function after which the program continues twice keeps all of its locals in memory. */
		is_twice = is_returns_twice(callee->name);

		/* The returns_twice attribute of a declaration says the same of a function by another name. */
		if (symbol != NULL) {
			declared = symbol;
			if (symbol->entity != NULL)
				declared = symbol->entity;

			if (declared->attrs.returns_twice != 0)
				is_twice = 1;
		}

		if (is_twice != 0 && ctx->function != NULL)
			ctx->function->calls_returns_twice = 1;

		callee = sema_ident(ctx, callee, 1);
	} else {
		callee = fe_sema_expr(ctx, callee);
	}

	expr->left = callee;

	/* Types every argument, even when the callee failed, so each mistake in them is reported. */
	for (index = 0; index < expr->arg_count; index++)
		expr->args[index] = typed_value(ctx, expr->args[index]);

	/* The callee is used as a value: a function becomes a pointer to the function. */
	is_error = is_error_node(ctx, callee);
	if (is_error == 0) {
		callee = fe_sema_rvalue(ctx, callee);
		expr->left = callee;
		is_error = is_error_node(ctx, callee);
	}

	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* What is called has to be a pointer to a function. */
	if (callee->type->kind != FE_TY_POINTER || callee->type->base->kind != FE_TY_FUNCTION) {
		report_operand(ctx, &expr->loc, "the called object is not a function", callee->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	function_type = callee->type->base;

	/* Checks the number of arguments and converts them. */
	status = check_arguments(ctx, expr, function_type);
	if (status != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value of the call has the return type, without qualifiers, and is not an lvalue. */
	result = function_type->base;
	expr->type = result->unqualified;
	expr->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return expr;
}

/*
 * Types a subscript as the dereference of a sum (C90 6.3.2.1).
 *
 * One operand is a pointer to an object type and the other an integer; the
 * node becomes *(a + i), with the sum typed by the rules of addition.
 */
static struct fe_expr *
sema_index(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *sum;
	struct fe_expr *typed;
	int left_pointer;
	int right_pointer;
	int left_integer;
	int right_integer;
	int is_error;

	/* Types both operands as values: an array operand becomes a pointer. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_error = operands_failed(ctx, left, right);
	if (is_error != 0) {
		typed = fe_sema_error(ctx, &expr->loc);
		return typed;
	}

	/* Exactly one operand is a pointer to an object, and the other an integer. */
	left_pointer = is_object_pointer(left->type);
	right_pointer = is_object_pointer(right->type);
	left_integer = fe_type_is_integer(left->type);
	right_integer = fe_type_is_integer(right->type);
	if (!((left_pointer != 0 && right_integer != 0) || (left_integer != 0 && right_pointer != 0))) {
		report_operands(ctx, &expr->loc, "the operands of a subscript are not a pointer to an object and an integer", left->type, right->type);
		typed = fe_sema_error(ctx, &expr->loc);
		return typed;
	}

	/* Builds the sum a + i and types it. */
	sum = fe_expr_new(ctx, FE_E_BINARY, &expr->loc);
	sum->op = FE_P_PLUS;
	sum->left = left;
	sum->right = right;
	sum = sema_additive(ctx, sum);

	/* The node is now the dereference of the sum. */
	expr->kind = FE_E_DEREF;
	expr->left = sum;
	expr->right = NULL;
	typed = sema_unary(ctx, expr);

	/* Succeeded: the element, an lvalue. */
	return typed;
}

/*
 * Types a member access with . or -> (C90 6.3.2.3).
 *
 * The left operand is a structure or union, or for -> a pointer to one, that
 * is complete and has a member of that name.  The member has its own type with
 * the qualifiers of the structure added; a member of an lvalue is an lvalue,
 * and a member through a pointer always is.
 */
static struct fe_expr *
sema_member(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *node;
	const struct fe_type *record_type;
	const struct fe_member *member;
	const struct fe_type *type;
	uint64_t offset;
	unsigned quals;
	int is_arrow;
	int is_error;

	is_arrow = 0;
	if (expr->kind == FE_E_ARROW)
		is_arrow = 1;

	/* The operand of -> is a value; the operand of . stays the object it is. */
	if (is_arrow != 0)
		left = typed_value(ctx, expr->left);
	else
		left = fe_sema_expr(ctx, expr->left);

	expr->left = left;
	is_error = is_error_node(ctx, left);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Finds the structure or union type the name is looked up in. */
	record_type = left->type;
	if (is_arrow != 0) {
		if (record_type->kind != FE_TY_POINTER) {
			report_operand(ctx, &expr->loc, "the left operand of '->' is not a pointer", record_type);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		record_type = record_type->base;
	}

	if (record_type->kind != FE_TY_STRUCT && record_type->kind != FE_TY_UNION) {
		report_operand(ctx, &expr->loc, "the left operand of a member selection is not a structure or union", left->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	if (record_type->record->complete == 0) {
		report_operand(ctx, &expr->loc, "a member of an incomplete type is selected", record_type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Finds the member by name, through the unnamed members too. */
	member = fe_record_find_member(record_type->record, expr->member_name, &offset);
	if (member == NULL) {
		zc_error(ctx->diag, &expr->loc, "no member named '%s'", expr->member_name);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A use of a member marked deprecated warns. */
	fe_attr_note_use(ctx, member->attrs, expr->member_name, &expr->loc);

	/* The member has its own type, with the qualifiers of the object it is a part of and of the unnamed members it is inside. */
	quals = record_type->quals | fe_record_member_quals(record_type->record, expr->member_name);
	type = member->type;
	if (quals != 0)
		type = fe_type_qualified(ctx, type, quals);

	expr->member = member;
	expr->member_offset = offset;
	expr->type = type;
	expr->is_bitfield = member->is_bitfield;

	/* The members of an atomic structure or union are not accessed. */
	node = sema_atomic_operand(ctx, expr);
	if (node != expr)
		return node;

	/* A member selected through a pointer is an lvalue; one selected from an object is when the object is. */
	expr->is_lvalue = 1;
	if (is_arrow == 0)
		expr->is_lvalue = left->is_lvalue;

	/* Succeeded: the typed member access. */
	return expr;
}

/*
 * Types prefix and postfix increment and decrement (C90 6.3.2.4, 6.3.3.1).
 *
 * The operand is a modifiable lvalue of a real type or a pointer to an
 * object; the value is the operand's type without qualifiers and is not an
 * lvalue.
 */
static struct fe_expr *
sema_incdec(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *type;
	int is_error;
	int is_modifiable;
	int is_arithmetic;
	int is_object;

	/* The operand stays an object: it is both read and written. */
	operand = fe_sema_expr(ctx, expr->left);
	expr->left = operand;
	is_error = is_error_node(ctx, operand);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The operand is stored back, so it has to be modifiable. */
	is_modifiable = fe_is_modifiable_lvalue(operand);
	if (is_modifiable == 0) {
		report_operand(ctx, &expr->loc, "the operand of '++' or '--' is not a modifiable lvalue", operand->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A real number, or a pointer to an object, can be stepped. */
	type = operand->type;
	is_arithmetic = fe_type_is_arithmetic(type);
	is_object = is_object_pointer(type);
	if (is_arithmetic == 0 && is_object == 0) {
		report_operand(ctx, &expr->loc, "the operand of '++' or '--' is not a number or a pointer to an object", type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value is the type of the operand without qualifiers. */
	expr->type = type->unqualified;
	expr->is_lvalue = 0;

	/* Succeeded: the typed increment or decrement. */
	return expr;
}

/* Types the unary operators & * + - ~ ! */
static struct fe_expr *
sema_unary(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *typed;

	/* The address and the dereference have rules of their own; the rest work on a number. */
	switch (expr->kind) {
	case FE_E_ADDR:
		typed = sema_address_of(ctx, expr);
		break;

	case FE_E_DEREF:
		typed = sema_dereference(ctx, expr);
		break;

	default:
		typed = sema_arithmetic_unary(ctx, expr);
		break;
	}

	/* Succeeded: the typed unary expression. */
	return typed;
}

/*
 * Types the address operator (C90 6.3.3.2): a function designator, or an
 * lvalue that is not a bit-field and not a register object.
 */
static struct fe_expr *
sema_address_of(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	struct fe_symbol *root;
	int is_error;

	/* The operand is the object itself, so it is not converted to a value. */
	operand = fe_sema_expr(ctx, expr->left);
	expr->left = operand;
	is_error = is_error_node(ctx, operand);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Only an object that has an address qualifies; a function designator always does. */
	if (operand->type->kind != FE_TY_FUNCTION) {
		if (operand->is_lvalue == 0) {
			report_operand(ctx, &expr->loc, "the operand of '&' is not an lvalue", operand->type);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		if (operand->is_bitfield != 0) {
			zc_error(ctx->diag, &expr->loc, "the address of a bit-field is required");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		root = root_symbol(operand);
		if (root != NULL && root->storage == FE_SC_REGISTER) {
			zc_error(ctx->diag, &expr->loc, "the address of the register object '%s' is required", root->name);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}
	}

	/* The object is reached through its address from now on, so it has to live in memory. */
	mark_address_taken(operand);

	/* One more pointer must not take the type past the depth every declarator is held to. */
	if (fe_type_depth(operand->type) >= FE_NESTING_MAX) {
		zc_error(ctx->diag, &expr->loc, "type is nested too deeply (the limit is %u levels)", (unsigned)FE_NESTING_MAX);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value is a pointer to the type of the operand, qualifiers included. */
	expr->type = fe_type_pointer(ctx, operand->type);
	expr->is_lvalue = 0;

	/* Succeeded: the typed address. */
	return expr;
}

/*
 * Types the indirection operator (C90 6.3.3.2): the operand is a pointer, and
 * the result is the object it points to (an lvalue) or the function.
 */
static struct fe_expr *
sema_dereference(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *base;
	int is_error;

	/* The pointer is used as a value. */
	operand = typed_value(ctx, expr->left);
	expr->left = operand;
	is_error = is_error_node(ctx, operand);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Only a pointer can be dereferenced. */
	if (operand->type->kind != FE_TY_POINTER) {
		report_operand(ctx, &expr->loc, "the operand of '*' is not a pointer", operand->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* There is no object of type void to designate. */
	base = operand->type->base;
	if (base->kind == FE_TY_VOID) {
		zc_error(ctx->diag, &expr->loc, "a pointer to void is dereferenced");
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The result is the object, which is an lvalue, or the function, which is not. */
	expr->type = base;
	expr->is_lvalue = 1;
	if (base->kind == FE_TY_FUNCTION)
		expr->is_lvalue = 0;

	/* Succeeded: the typed dereference. */
	return expr;
}

/*
 * Types unary + - ~ ! (C90 6.3.3.3).
 *
 * + and - take an arithmetic operand, ~ an integer, ! a scalar.  The first
 * three are done in the promoted type of the operand, which is also the
 * type of the result; ! gives an int.
 *
 * ~ of a complex number is its conjugate, an extension of GCC and Clang,
 * which has the type of the operand.
 */
static struct fe_expr *
sema_arithmetic_unary(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *type;
	int is_error;
	int is_valid;

	/* The operand is used as a value. */
	operand = typed_value(ctx, expr->left);
	expr->left = operand;
	is_error = is_error_node(ctx, operand);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The logical negation takes any scalar and gives an int. */
	if (expr->kind == FE_E_NOT) {
		is_valid = is_scalar_value(operand->type);
		if (is_valid == 0) {
			report_operand(ctx, &expr->loc, "the operand of '!' is not a scalar", operand->type);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		expr->type = ctx->basic[FE_TY_INT];
		expr->is_lvalue = 0;
		return expr;
	}

	/* A complex operand of + - or ~ keeps its type, with no promotion (C99 6.5.3.3 paragraph 3). */
	is_valid = fe_type_is_complex(operand->type);
	if (is_valid != 0) {
		/* The conjugate is no operator of the standard. */
		if (expr->kind == FE_E_BITNOT)
			fe_extension(ctx, &expr->loc, expr->from_system_header, FE_EXT_CONJUGATE, "'~' for the conjugate of a complex number");

		expr->type = operand->type->unqualified;
		expr->is_lvalue = 0;
		return expr;
	}

	/* The complement needs an integer; the sign operators any number. */
	if (expr->kind == FE_E_BITNOT)
		is_valid = fe_type_is_integer(operand->type);
	else
		is_valid = fe_type_is_arithmetic(operand->type);

	if (is_valid == 0) {
		report_operand(ctx, &expr->loc, "the operand of a unary operator has the wrong type", operand->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The operand and the result have the promoted type. */
	type = operand_type(ctx, operand);
	type = fe_type_promote(ctx, type);
	expr->left = arith_convert(ctx, operand, type);
	expr->type = type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed unary expression. */
	return expr;
}

/*
 * Types sizeof and folds it to a constant (C90 6.3.3.4).
 *
 * The operand of sizeof expr is typed but not evaluated.  A function, an
 * incomplete type and a bit-field have no size.  The node becomes an
 * unsigned long constant, so no later pass meets a sizeof.
 */
static struct fe_expr *
sema_sizeof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *type;
	unsigned long errors_before;
	uint64_t size;
	int is_error;
	int is_variable;

	/* The type is the one written, or the type of the operand, which is not evaluated. */
	if (expr->kind == FE_E_SIZEOF_TYPE) {
		type = expr->type_operand;
	} else {
		operand = fe_sema_expr(ctx, expr->left);
		expr->left = operand;
		is_error = is_error_node(ctx, operand);
		if (is_error != 0) {
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		if (operand->is_bitfield != 0) {
			zc_error(ctx->diag, &expr->loc, "sizeof is applied to a bit-field");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		type = operand->type;
	}

	/* The size of a variably modified type is known only when the program runs. */
	is_variable = fe_type_is_variably_modified(type);
	if (is_variable != 0) {
		node = sema_sizeof_vla(ctx, expr);
		return node;
	}

	/* Takes the size; an incomplete type or a function reports itself. */
	errors_before = ctx->diag->error_count;
	size = fe_type_size(ctx, type, &expr->loc);
	if (ctx->diag->error_count != errors_before) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The node becomes the constant. */
	expr->kind = FE_E_INT;
	expr->type = ctx->size_type;
	expr->int_type = FE_ICT_ULONG;
	expr->int_value = size;
	expr->is_lvalue = 0;
	expr->left = NULL;
	expr->type_operand = NULL;
	expr->typeof_operand = NULL;

	/* Succeeded: the size as a constant. */
	return expr;
}

/*
 * Types a cast and checks it (C90 6.3.4).
 *
 * A cast to void takes any operand.  Any other cast is to a scalar type of a
 * scalar operand, and a pointer and a floating type are not converted into
 * each other.  The value has the type of the cast without qualifiers.
 */
static struct fe_expr *
sema_cast(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *target;
	const struct fe_type *source;
	int is_error;
	int target_scalar;
	int source_scalar;
	int target_float;
	int source_float;
	int target_complex;
	int source_complex;
	int is_null;

	/* The operand is used as a value. */
	operand = typed_value(ctx, expr->left);
	expr->left = operand;
	is_error = is_error_node(ctx, operand);
	if (is_error != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	target = expr->type_operand;
	source = operand->type;

	/* Any value may be cast to void, which discards it. */
	if (target->kind == FE_TY_VOID) {
		expr->type = target->unqualified;
		expr->is_lvalue = 0;
		return expr;
	}

	/*
	 * A nullptr_t value is cast to a pointer type, to bool and to nullptr_t,
	 * and to nothing else.
	 *
	 * Procedure referenced: [C23] 6.5.5 (the constraint on a cast of a
	 * nullptr_t operand: only to void, bool, a pointer type or nullptr_t),
	 * 6.3.2.4p1.
	 */
	if (source->kind == FE_TY_NULLPTR) {
		if (target->kind != FE_TY_POINTER &&
		    target->kind != FE_TY_BOOL &&
		    target->kind != FE_TY_NULLPTR) {
			report_operands(ctx, &expr->loc, "a nullptr_t value is cast only to void, bool, a pointer type or nullptr_t", target, source);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		expr->type = target->unqualified;
		expr->is_lvalue = 0;
		return expr;
	}

	/*
	 * A cast to nullptr_t takes a null pointer constant, and a value that
	 * has the type already.
	 *
	 * Procedure referenced: [C23] 6.5.5 (a cast to nullptr_t has an operand
	 * that is a null pointer constant or has type nullptr_t), 6.3.2.4p2.
	 */
	if (target->kind == FE_TY_NULLPTR) {
		is_null = fe_is_null_pointer_constant(ctx, operand);
		if (is_null == 0) {
			report_operands(ctx, &expr->loc, "a cast to nullptr_t needs a null pointer constant", target, source);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		expr->type = target->unqualified;
		expr->is_lvalue = 0;
		return expr;
	}

	/* Otherwise both the type and the operand are scalar. */
	target_scalar = is_scalar_value(target);
	source_scalar = is_scalar_value(source);
	if (target_scalar == 0 || source_scalar == 0) {
		report_operands(ctx, &expr->loc, "a cast needs a scalar type and a scalar operand", target, source);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A pointer and a floating value cannot be converted into each other. */
	target_float = fe_type_is_arithmetic(target) && !fe_type_is_integer(target);
	source_float = fe_type_is_arithmetic(source) && !fe_type_is_integer(source);
	if ((target->kind == FE_TY_POINTER && source_float != 0) || (source->kind == FE_TY_POINTER && target_float != 0)) {
		report_operands(ctx, &expr->loc, "a pointer is cast to a floating type or the other way", target, source);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A pointer and a complex value cannot be converted into each other (C99 6.3.2.3, 6.3.1.7). */
	target_complex = fe_type_is_complex(target);
	source_complex = fe_type_is_complex(source);
	if ((target->kind == FE_TY_POINTER && source_complex != 0) || (source->kind == FE_TY_POINTER && target_complex != 0)) {
		report_operands(ctx, &expr->loc, "a pointer is cast to a complex type or the other way", target, source);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value has the type of the cast. */
	expr->type = target->unqualified;
	expr->is_lvalue = 0;

	/* Succeeded: the typed cast. */
	return expr;
}

/*
 * Types * / % & ^ | (C90 6.3.5, 6.3.10 to 6.3.12).
 *
 * * and / take arithmetic operands, the others integers.  Both operands are
 * converted to the type the usual arithmetic conversions choose, which is the
 * type of the result.
 */
static struct fe_expr *
sema_binary(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *type;
	int is_valid;
	int left_complex;
	int right_complex;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_valid = operands_failed(ctx, left, right);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The multiplication and the division work on any number; the others on integers. */
	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);

	/* A complex operand of * or / follows the rules of complex arithmetic (C99 6.5.5). */
	left_complex = fe_type_is_complex(left_type);
	right_complex = fe_type_is_complex(right_type);
	if ((left_complex != 0 || right_complex != 0) && (expr->op == FE_P_STAR || expr->op == FE_P_SLASH)) {
		node = sema_complex_arith(ctx, expr);
		return node;
	}

	if (expr->op == FE_P_STAR || expr->op == FE_P_SLASH)
		is_valid = fe_type_is_arithmetic(left_type) && fe_type_is_arithmetic(right_type);
	else
		is_valid = fe_type_is_integer(left_type) && fe_type_is_integer(right_type);

	if (is_valid == 0) {
		report_operands(ctx, &expr->loc, "the operands of a binary operator have the wrong types", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Both operands are brought to one type, which the result has. */
	type = fe_type_usual_arith(ctx, left_type, right_type);
	expr->left = arith_convert(ctx, left, type);
	expr->right = arith_convert(ctx, right, type);
	expr->type = type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed operation. */
	return expr;
}

/*
 * Types addition and subtraction, with pointer arithmetic (C90 6.3.6).
 *
 * Two numbers are added or subtracted in their common type.  A pointer to a
 * complete object type is moved by an integer, and two pointers to compatible
 * object types are subtracted to give a ptrdiff_t; the integer of a pointer
 * sum is left as it is, because the code generator scales it.
 */
static struct fe_expr *
sema_additive(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *type;
	uint64_t pointee_size;
	int is_failed;
	int is_vm;
	int left_arithmetic;
	int right_arithmetic;
	int left_complex;
	int right_complex;
	int left_pointer;
	int right_pointer;
	int left_integer;
	int right_integer;
	int compatible;
	int is_minus;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_failed = operands_failed(ctx, left, right);
	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	is_minus = 0;
	if (expr->op == FE_P_MINUS)
		is_minus = 1;

	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);
	left_arithmetic = fe_type_is_arithmetic(left_type);
	right_arithmetic = fe_type_is_arithmetic(right_type);

	/* A complex operand follows the rules of complex arithmetic (C99 6.5.6). */
	left_complex = fe_type_is_complex(left_type);
	right_complex = fe_type_is_complex(right_type);
	if (left_complex != 0 || right_complex != 0) {
		node = sema_complex_arith(ctx, expr);
		return node;
	}

	/* Two numbers give a number of their common type. */
	if (left_arithmetic != 0 && right_arithmetic != 0) {
		type = fe_type_usual_arith(ctx, left_type, right_type);
		expr->left = arith_convert(ctx, left, type);
		expr->right = arith_convert(ctx, right, type);
		expr->type = type;
		expr->is_lvalue = 0;
		return expr;
	}

	/* Pointer arithmetic needs a pointer to a complete object type. */
	left_pointer = is_object_pointer(left->type);
	right_pointer = is_object_pointer(right->type);
	left_integer = fe_type_is_integer(left->type);
	right_integer = fe_type_is_integer(right->type);

	/* A pointer moved by an integer is a pointer of the same type; the integer may come first only in a sum. */
	if (left_pointer != 0 && right_integer != 0) {
		expr->type = left->type;
		expr->is_lvalue = 0;
		return expr;
	}

	if (is_minus == 0 && left_integer != 0 && right_pointer != 0) {
		expr->type = right->type;
		expr->is_lvalue = 0;
		return expr;
	}

	/* The difference of two pointers into compatible objects is a number of elements. */
	if (is_minus != 0 && left_pointer != 0 && right_pointer != 0) {
		compatible = pointers_compatible_ignoring_quals(left->type, right->type);
		if (compatible != 0) {
			is_vm = fe_type_is_variably_modified(left->type->base);
			if (is_vm == 0) {
				pointee_size = fe_type_size(ctx, left->type->base, &expr->loc);
				if (pointee_size == 0) {
					zc_error(ctx->diag, &expr->loc, "cannot subtract pointers to a type of size zero");
					node = fe_sema_error(ctx, &expr->loc);
					return node;
				}
			}

			expr->type = ctx->ptrdiff_type;
			expr->is_lvalue = 0;
			return expr;
		}
	}

	/* Nothing else is added or subtracted. */
	report_operands(ctx, &expr->loc, "the operands of '+' or '-' have the wrong types", left->type, right->type);
	node = fe_sema_error(ctx, &expr->loc);

	/* Succeeded: the node that continues after the error. */
	return node;
}

/*
 * Types a shift (C90 6.3.7).
 *
 * Both operands are integers, each promoted on its own, and the result has
 * the promoted type of the left operand.
 */
static struct fe_expr *
sema_shift(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	int is_valid;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_valid = operands_failed(ctx, left, right);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A shift takes integers only. */
	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);
	is_valid = fe_type_is_integer(left_type) && fe_type_is_integer(right_type);
	if (is_valid == 0) {
		report_operands(ctx, &expr->loc, "the operands of a shift are not integers", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Each operand is promoted alone; the result has the type of the left one. */
	left_type = fe_type_promote(ctx, left_type);
	right_type = fe_type_promote(ctx, right_type);
	expr->left = arith_convert(ctx, left, left_type);
	expr->right = arith_convert(ctx, right, right_type);
	expr->type = left_type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed shift. */
	return expr;
}

/*
 * Types < > <= >= (C90 6.3.8).
 *
 * Two numbers are compared in their common type; two pointers to compatible
 * object types are compared as they are.  A pointer to void with a pointer to
 * an object is ordered with a diagnostic (6.3.8 does not allow it).  The
 * result is an int.
 */
static struct fe_expr *
sema_relational(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *type;
	int is_valid;
	int compatible;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_valid = operands_failed(ctx, left, right);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	expr->type = ctx->basic[FE_TY_INT];
	expr->is_lvalue = 0;
	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);

	/* Two numbers are compared in their common type. */
	is_valid = fe_type_is_arithmetic(left_type) && fe_type_is_arithmetic(right_type);
	if (is_valid != 0) {
		type = fe_type_usual_arith(ctx, left_type, right_type);
		expr->left = arith_convert(ctx, left, type);
		expr->right = arith_convert(ctx, right, type);
		return expr;
	}

	/* Two pointers to compatible types are compared as they are. */
	if (left->type->kind == FE_TY_POINTER && right->type->kind == FE_TY_POINTER) {
		compatible = pointers_compatible_ignoring_quals(left->type, right->type);
		if (compatible != 0)
			return expr;

		/*
		 * A pointer to void against a pointer to an object or an incomplete
		 * type is ordered, as other compilers do, but C90 6.3.8 requires
		 * pointers to compatible object types, so it is diagnosed: a warning,
		 * and an error under -pedantic-errors.
		 */
		type = merged_pointer(ctx, left->type, right->type);
		if (type != NULL) {
			report_pointer_order(ctx, &expr->loc, left->type, right->type);
			return expr;
		}
	}

	/* Nothing else is ordered. */
	report_operands(ctx, &expr->loc, "the operands of a comparison cannot be ordered", left->type, right->type);
	node = fe_sema_error(ctx, &expr->loc);

	/* Succeeded: the node that continues after the error. */
	return node;
}

/*
 * Types == and != (C90 6.3.9).
 *
 * Two numbers are compared in their common type.  Two pointers are compared
 * as pointers of one type: pointers to incompatible types are compared with
 * a warning.  A pointer is also compared with a null pointer constant, which
 * is converted to the pointer's type.  The result is an int.
 */
static struct fe_expr *
sema_equality(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *type;
	int is_valid;
	int compatible;
	int is_null;
	int left_complex;
	int right_complex;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_valid = operands_failed(ctx, left, right);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	expr->type = ctx->basic[FE_TY_INT];
	expr->is_lvalue = 0;
	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);

	/* A complex operand is compared by both of its parts (C99 6.5.9 paragraph 4). */
	left_complex = fe_type_is_complex(left_type);
	right_complex = fe_type_is_complex(right_type);
	if (left_complex != 0 || right_complex != 0) {
		node = sema_complex_arith(ctx, expr);
		return node;
	}

	/* Two numbers are compared in their common type. */
	is_valid = fe_type_is_arithmetic(left_type) && fe_type_is_arithmetic(right_type);
	if (is_valid != 0) {
		type = fe_type_usual_arith(ctx, left_type, right_type);
		expr->left = arith_convert(ctx, left, type);
		expr->right = arith_convert(ctx, right, type);
		return expr;
	}

	/* An operand of type nullptr_t is compared as a pointer. */
	if (left->type->kind == FE_TY_NULLPTR || right->type->kind == FE_TY_NULLPTR) {
		node = sema_nullptr_equality(ctx, expr, left, right);
		return node;
	}

	/*
	 * A pointer against a null pointer constant: the constant becomes a null
	 * pointer of that type.  This comes before two pointers, because
	 * (void *)0 is a pointer too and may meet a pointer to a function.
	 */
	if (left->type->kind == FE_TY_POINTER) {
		is_null = fe_is_null_pointer_constant(ctx, right);
		if (is_null != 0) {
			expr->right = pointer_operand(ctx, right, left->type);
			return expr;
		}
	}

	if (right->type->kind == FE_TY_POINTER) {
		is_null = fe_is_null_pointer_constant(ctx, left);
		if (is_null != 0) {
			expr->left = pointer_operand(ctx, left, right->type);
			return expr;
		}
	}

	/* Two pointers are compared as pointers of the type of the left one. */
	if (left->type->kind == FE_TY_POINTER && right->type->kind == FE_TY_POINTER) {
		compatible = pointers_compatible_ignoring_quals(left->type, right->type);
		type = NULL;
		if (compatible == 0)
			type = merged_pointer(ctx, left->type, right->type);

		/* A pointer to void and a pointer to a function are compared too, as an extension. */
		if (compatible == 0 && type == NULL)
			type = void_and_function_pointer(ctx, &expr->loc, "an equality comparison", left->type, right->type);

		/* Pointers to unrelated types are compared, with a warning, because existing code does; -pedantic-errors makes it an error. */
		if (compatible == 0 && type == NULL)
			report_conversion(ctx, &expr->loc, ctx->options->pedantic_errors, "comparison of distinct pointer types", "an equality comparison", right->type, left->type);

		expr->right = pointer_operand(ctx, right, left->type);
		return expr;
	}

	/* Nothing else is compared. */
	report_operands(ctx, &expr->loc, "the operands of a comparison have the wrong types", left->type, right->type);
	node = fe_sema_error(ctx, &expr->loc);

	/* Succeeded: the node that continues after the error. */
	return node;
}

/* Types && and ||. */
static struct fe_expr *
sema_logical(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	int is_valid;
	int left_scalar;
	int right_scalar;

	/* Types both operands as values. */
	left = typed_value(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_valid = operands_failed(ctx, left, right);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Both operands are compared with zero, so both are scalars. */
	left_scalar = is_scalar_value(left->type);
	right_scalar = is_scalar_value(right->type);
	if (left_scalar == 0 || right_scalar == 0) {
		report_operands(ctx, &expr->loc, "the operands of '&&' or '||' are not scalars", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The result is 0 or 1 of type int. */
	expr->type = ctx->basic[FE_TY_INT];
	expr->is_lvalue = 0;

	/* Succeeded: the typed logical operation. */
	return expr;
}

/*
 * Types a conditional expression (C90 6.3.15).
 *
 * The two results have one type: the common type of two numbers, the same
 * structure or union, void, a pointer type that agrees (see merged_pointer),
 * or the pointer type of the one that is a pointer when the other is a null
 * pointer constant.  A pointer to void with a pointer to a function is an
 * extension (see void_and_function_pointer).  The result is not an lvalue.
 */
static struct fe_expr *
sema_conditional(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *condition;
	struct fe_expr *first;
	struct fe_expr *second;
	struct fe_expr *node;
	const struct fe_type *first_type;
	const struct fe_type *second_type;
	const struct fe_type *first_part;
	const struct fe_type *second_part;
	const struct fe_type *type;
	int is_failed;
	int is_scalar;
	int first_null;
	int second_null;
	int first_complex;
	int second_complex;
	int first_number;
	int second_number;
	int same;

	/* Types the condition and both results as values. */
	condition = typed_value(ctx, expr->left);
	first = typed_value(ctx, expr->right);
	second = typed_value(ctx, expr->third);
	expr->left = condition;
	expr->right = first;
	expr->third = second;
	is_failed = operands_failed(ctx, first, second);
	if (is_failed == 0)
		is_failed = is_error_node(ctx, condition);

	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The condition is compared with zero. */
	is_scalar = is_scalar_value(condition->type);
	if (is_scalar == 0) {
		report_operand(ctx, &expr->loc, "the condition of '?' is not a scalar", condition->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	first_type = operand_type(ctx, first);
	second_type = operand_type(ctx, second);
	expr->is_lvalue = 0;

	/*
	 * A complex result makes both results complex of the common real type,
	 * a real result included (C99 6.5.15 paragraph 5).
	 */
	first_complex = fe_type_is_complex(first_type);
	second_complex = fe_type_is_complex(second_type);
	first_number = is_number(first_type);
	second_number = is_number(second_type);
	if ((first_complex != 0 || second_complex != 0) && first_number != 0 && second_number != 0) {
		first_part = real_type_of(ctx, first_type);
		second_part = real_type_of(ctx, second_type);
		type = fe_type_usual_arith(ctx, first_part, second_part);
		type = complex_type_of(ctx, type);
		expr->right = arith_convert(ctx, first, type);
		expr->third = arith_convert(ctx, second, type);
		expr->type = type;
		return expr;
	}

	/* Two numbers have their common type. */
	is_scalar = fe_type_is_arithmetic(first_type) && fe_type_is_arithmetic(second_type);
	if (is_scalar != 0) {
		type = fe_type_usual_arith(ctx, first_type, second_type);
		expr->right = arith_convert(ctx, first, type);
		expr->third = arith_convert(ctx, second, type);
		expr->type = type;
		return expr;
	}

	/* Two structures or unions of the same type, or two voids, keep their type. */
	same = fe_type_compatible_unqualified(first->type, second->type);
	if (same != 0 && (first->type->kind == FE_TY_STRUCT || first->type->kind == FE_TY_UNION || first->type->kind == FE_TY_VOID || first->type->kind == FE_TY_NULLPTR)) {
		expr->type = first->type->unqualified;
		return expr;
	}

	/* A pointer and a null pointer constant have the pointer's type. */
	first_null = fe_is_null_pointer_constant(ctx, first);
	second_null = fe_is_null_pointer_constant(ctx, second);
	type = NULL;
	if (first->type->kind == FE_TY_POINTER && second_null != 0)
		type = first->type;
	else if (second->type->kind == FE_TY_POINTER && first_null != 0)
		type = second->type;
	else if (first->type->kind == FE_TY_POINTER && second->type->kind == FE_TY_NULLPTR)
		type = first->type;
	else if (second->type->kind == FE_TY_POINTER && first->type->kind == FE_TY_NULLPTR)
		type = second->type;
	else if (first->type->kind == FE_TY_POINTER && second->type->kind == FE_TY_POINTER)
		type = merged_pointer(ctx, first->type, second->type);

	/* A pointer to void and a pointer to a function are taken too, as an extension. */
	if (type == NULL && first->type->kind == FE_TY_POINTER && second->type->kind == FE_TY_POINTER)
		type = void_and_function_pointer(ctx, &expr->loc, "a conditional expression", first->type, second->type);

	/* The two results do not agree. */
	if (type == NULL) {
		report_operands(ctx, &expr->loc, "the two results of '?:' have types that do not agree", first->type, second->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Both results become that pointer. */
	expr->right = pointer_operand(ctx, first, type);
	expr->third = pointer_operand(ctx, second, type);
	expr->type = type;

	/* Succeeded: the typed conditional expression. */
	return expr;
}

/*
 * Types a simple assignment (C90 6.3.16.1).
 *
 * The left operand is a modifiable lvalue and the right operand is converted
 * to its type by the rules of assignment.  The value has the type of the left
 * operand without qualifiers and is not an lvalue.
 */
static struct fe_expr *
sema_assign(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	int is_failed;
	int is_modifiable;

	/* The left operand is the object that is stored in, so it is not converted to a value. */
	left = fe_sema_expr(ctx, expr->left);
	right = fe_sema_expr(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_failed = operands_failed(ctx, left, right);
	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Only a modifiable lvalue can be assigned to. */
	is_modifiable = fe_is_modifiable_lvalue(left);
	if (is_modifiable == 0) {
		report_operand(ctx, &expr->loc, "the left operand of '=' is not a modifiable lvalue", left->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The right operand becomes a value of the type of the object. */
	right = fe_sema_assign_convert(ctx, right, left->type, "assignment");
	expr->right = right;
	is_failed = is_error_node(ctx, right);
	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value is the type of the left operand without qualifiers. */
	expr->type = left->type->unqualified;
	expr->is_lvalue = 0;

	/* Succeeded: the typed assignment. */
	return expr;
}

/*
 * Types a compound assignment (C90 6.3.16.2).
 *
 * The left operand is a modifiable lvalue.  += and -= take a pointer to an
 * object with an integer, or two numbers; the other operators follow the
 * rules of the binary operator.  The type the operation is done in is kept in
 * type_operand, and the right operand is converted to it, except a shift
 * count and the integer added to a pointer, which stay as they are.  The
 * value has the type of the left operand and is not an lvalue.
 */
static struct fe_expr *
sema_compound_assign(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *computation;
	int is_failed;
	int is_modifiable;
	int is_valid;
	int is_pointer_step;
	int left_complex;
	int right_complex;

	/* The left operand is the object that is stored in; the right operand is a value. */
	left = fe_sema_expr(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_failed = operands_failed(ctx, left, right);
	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Only a modifiable lvalue can be assigned to. */
	is_modifiable = fe_is_modifiable_lvalue(left);
	if (is_modifiable == 0) {
		report_operand(ctx, &expr->loc, "the left operand of a compound assignment is not a modifiable lvalue", left->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* An atomic object takes no complex operand. */
	node = sema_atomic_operand(ctx, expr);
	if (node != expr)
		return node;

	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);
	computation = NULL;

	/* A complex operand of += -= *= /= follows the rules of complex arithmetic (C99 6.5.16.2). */
	left_complex = fe_type_is_complex(left_type);
	right_complex = fe_type_is_complex(right_type);
	if (left_complex != 0 || right_complex != 0) {
		node = sema_complex_arith(ctx, expr);
		return node;
	}

	/* A pointer is moved by an integer, and stays a pointer. */
	is_pointer_step = 0;
	if (expr->op == FE_P_PLUS || expr->op == FE_P_MINUS) {
		is_valid = is_object_pointer(left->type);
		if (is_valid != 0 && fe_type_is_integer(right_type) != 0)
			is_pointer_step = 1;
	}

	if (is_pointer_step != 0) {
		computation = left->type->unqualified;
	} else if (expr->op == FE_P_SHL || expr->op == FE_P_SHR) {
		/* A shift is done in the promoted type of the left operand; the count stays. */
		is_valid = fe_type_is_integer(left_type) && fe_type_is_integer(right_type);
		if (is_valid != 0)
			computation = fe_type_promote(ctx, left_type);
	} else {
		/* The other operators work in the common type of the two operands. */
		if (expr->op == FE_P_STAR || expr->op == FE_P_SLASH || expr->op == FE_P_PLUS || expr->op == FE_P_MINUS)
			is_valid = fe_type_is_arithmetic(left_type) && fe_type_is_arithmetic(right_type);
		else
			is_valid = fe_type_is_integer(left_type) && fe_type_is_integer(right_type);

		if (is_valid != 0) {
			computation = fe_type_usual_arith(ctx, left_type, right_type);
			expr->right = arith_convert(ctx, right, computation);
		}
	}

	/* The operands do not suit the operator. */
	if (computation == NULL) {
		report_operands(ctx, &expr->loc, "the operands of a compound assignment have the wrong types", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value has the type of the left operand. */
	expr->type_operand = computation;
	expr->type = left->type->unqualified;
	expr->is_lvalue = 0;

	/* Succeeded: the typed compound assignment. */
	return expr;
}

/* Types a comma expression (C90 6.3.17): the left value is discarded and the result is the right one, not an lvalue. */
static struct fe_expr *
sema_comma(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	int is_failed;

	/* The left operand is only evaluated; the right operand is the value. */
	left = fe_sema_expr(ctx, expr->left);
	right = typed_value(ctx, expr->right);
	expr->left = left;
	expr->right = right;
	is_failed = operands_failed(ctx, left, right);
	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The value is the right operand's. */
	expr->type = right->type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed comma expression. */
	return expr;
}

/*
 * Types the va_* builtins (E1).
 *
 * Each takes the va_list object as its first operand, or for the
 * parameter of a function that was given one, the pointer a va_list
 * decays to.  Every operand that is a list has its address taken, because
 * the code generator hands the address to the instruction that walks the
 * list, which keeps the object out of a register.  va_start is allowed only
 * in a function with a variable argument list and should name the last
 * named parameter.  va_arg gives a value of the requested complete type, and
 * the types that are promoted when passed through ... are warned about.
 */
static struct fe_expr *
sema_va(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *list;
	struct fe_expr *other;
	struct fe_expr *node;
	struct fe_function *function;
	const struct fe_symbol *last;
	const struct fe_type *type;
	int is_failed;
	int is_valid;
	int is_variadic;
	int is_last;
	int different;

	/* A builtin the parser could not finish has no operand to type. */
	if (expr->left == NULL) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* va_start may have the list alone; va_copy needs its source. */
	if (expr->kind == FE_E_VA_COPY && expr->right == NULL) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The list stays the object it is: its address is taken. */
	list = fe_sema_expr(ctx, expr->left);
	expr->left = list;
	other = NULL;
	if (expr->right != NULL) {
		other = fe_sema_expr(ctx, expr->right);
		expr->right = other;
	}

	is_failed = is_error_node(ctx, list);
	if (is_failed == 0 && other != NULL)
		is_failed = is_error_node(ctx, other);

	if (is_failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The first operand is a va_list object. */
	is_valid = is_va_list_type(ctx, list->type);
	if (is_valid == 0 || list->is_lvalue == 0) {
		report_operand(ctx, &expr->loc, "the first operand of a va_ builtin is not a va_list", list->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	type = ctx->basic[FE_TY_VOID];

	/* Chooses by the builtin. */
	switch (expr->kind) {
	case FE_E_VA_START:
		/* The function must take a variable number of arguments. */
		function = ctx->function;
		is_variadic = 0;
		if (function != NULL && function->type->func != NULL && function->type->func->variadic != 0)
			is_variadic = 1;

		if (is_variadic == 0) {
			zc_error(ctx->diag, &expr->loc, "va_start is used in a function that does not take a variable number of arguments");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		/*
		 * The second operand, when there is one, should be the last named
		 * parameter.  The list alone, and every argument after the list
		 * in C23, are not looked at.
		 *
		 * Procedure referenced: [C23] 7.16.1.4p4.
		 */
		if (other != NULL) {
			is_last = 0;
			if (function->param_count > 0 && function->params != NULL) {
				last = function->params[function->param_count - 1];
				if (last != NULL && other->kind == FE_E_IDENT && other->symbol != NULL) {
					different = strcmp(other->symbol->name, last->name);
					if (other->symbol == last || different == 0)
						is_last = 1;
				}
			}

			if (is_last == 0)
				zc_warning(ctx->diag, &other->loc, "the second operand of va_start is not the last named parameter");
		}

		mark_address_taken(list);
		break;

	case FE_E_VA_ARG:
		/* The value is of the requested type, which has to be a complete object type. */
		type = expr->type_operand;
		is_valid = fe_type_is_complete(type);
		if (is_valid != 0)
			is_valid = fe_type_is_object(type);

		if (is_valid == 0) {
			report_operand(ctx, &expr->loc, "va_arg is asked for a type that is not a complete object type", type);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		/* A type that is promoted when passed through ... can not be fetched as itself. */
		if (type->kind == FE_TY_BOOL || type->kind == FE_TY_CHAR || type->kind == FE_TY_SCHAR || type->kind == FE_TY_UCHAR || type->kind == FE_TY_SHORT || type->kind == FE_TY_USHORT || type->kind == FE_TY_FLOAT)
			zc_warning(ctx->diag, &expr->loc, "va_arg is asked for a type that is changed by the default argument promotions");

		type = type->unqualified;
		mark_address_taken(list);
		break;

	case FE_E_VA_COPY:
		/* The second operand is a list too. */
		is_valid = is_va_list_type(ctx, other->type);
		if (is_valid == 0) {
			report_operand(ctx, &expr->loc, "the second operand of va_copy is not a va_list", other->type);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		mark_address_taken(list);
		mark_address_taken(other);
		break;

	default:
		/* va_end takes the list alone. */
		mark_address_taken(list);
		break;
	}

	/* The result is the fetched value, or nothing. */
	expr->type = type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed builtin. */
	return expr;
}

/*
 * Types and folds __builtin_offsetof.
 *
 * The type is a complete structure or union.  Each step of the designator
 * names a member (through unnamed members too, but not a bit-field) of the
 * type reached so far, or an element of the array reached so far, whose
 * index is an integral constant expression.  The offsets add up to a
 * constant of type size_t.
 */
static struct fe_expr *
sema_offsetof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *node;
	struct fe_designator *step;
	const struct fe_type *current;
	const struct fe_type *element;
	const struct fe_member *member;
	unsigned long errors_before;
	uint64_t offset;
	uint64_t member_offset;
	uint64_t index;
	uint64_t element_size;
	unsigned number;
	int status;

	/* A designator the parser could not read was reported by the parser. */
	if (expr->designator_count == 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The type has to be a complete structure or union. */
	current = expr->type_operand;
	if ((current->kind != FE_TY_STRUCT && current->kind != FE_TY_UNION) || current->record->complete == 0) {
		report_operand(ctx, &expr->loc, "offsetof needs a complete structure or union type", current);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Follows the designator one step at a time. */
	offset = 0;
	for (number = 0; number < expr->designator_count; number++) {
		step = &expr->designators[number];

		/* A member name selects a member of the structure or union reached so far. */
		if (step->member != NULL) {
			if ((current->kind != FE_TY_STRUCT && current->kind != FE_TY_UNION) || current->record->complete == 0) {
				report_operand(ctx, &expr->loc, "a member is selected in a type that is not a complete structure or union", current);
				node = fe_sema_error(ctx, &expr->loc);
				return node;
			}

			member = fe_record_find_member(current->record, step->member, &member_offset);
			if (member == NULL) {
				zc_error(ctx->diag, &expr->loc, "no member named '%s'", step->member);
				node = fe_sema_error(ctx, &expr->loc);
				return node;
			}

			if (member->is_bitfield != 0) {
				zc_error(ctx->diag, &expr->loc, "the offset of the bit-field '%s' is required", step->member);
				node = fe_sema_error(ctx, &expr->loc);
				return node;
			}

			offset += member_offset;
			current = member->type;
			continue;
		}

		/* An index selects an element of the array reached so far. */
		if (current->kind != FE_TY_ARRAY) {
			report_operand(ctx, &expr->loc, "an index is applied in a type that is not an array", current);
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		errors_before = ctx->diag->error_count;
		status = fe_const_int(ctx, step->index, "an index of offsetof", &index);
		if (status == 0) {
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		element = current->base;
		element_size = fe_type_size(ctx, element, &expr->loc);
		if (ctx->diag->error_count != errors_before) {
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		offset += index * element_size;
		current = element;
	}

	/* The node becomes the constant. */
	node = constant_node(ctx, &expr->loc, offset);
	expr->kind = FE_E_INT;
	expr->type = node->type;
	expr->int_type = node->int_type;
	expr->int_value = node->int_value;
	expr->is_lvalue = 0;

	/* Succeeded: the offset as a constant. */
	return expr;
}

/* Converts an operand to the type an arithmetic operation works in, with a node when it differs. */
static struct fe_expr *
arith_convert(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const struct fe_type *type)
{
	struct fe_expr *converted;

	/* The operand is a value of some other number type; the conversion node makes it the common one. */
	converted = fe_sema_convert(ctx, expr, type);

	/* Succeeded: the operand in the common type. */
	return converted;
}

/*
 * Returns the type a bit-field operand has after the integral promotions
 * (C90 6.2.1.1).
 *
 * Procedure referenced: clang's ASTContext::isPromotableBitField: a field
 * narrower than int becomes int; one as wide as int becomes int when it
 * reads as signed and unsigned int when it does not; a wider field keeps its
 * declared type (gcc differs for a width above that of int, which
 * C17 6.3.1.1p2 leaves to the implementation).
 */
static const struct fe_type *
bitfield_promoted(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	const struct fe_type *type;
	unsigned width;
	unsigned int_width;
	int is_signed;
	int is_bitint;

	type = expr->type;
	width = 0;
	if (expr->member != NULL)
		width = expr->member->bit_width;

	/*
	 * The value from a bit-field of a bit-precise type is converted to the
	 * bit-precise type itself, whatever the width of the field.
	 *
	 * Procedure referenced: [C23] 6.3.1.1p2 (the value from a bit-field of a
	 * bit-precise integer type is converted to the corresponding bit-precise
	 * integer type), footnote 50.
	 */
	is_bitint = fe_type_is_bitint(type);
	if (is_bitint != 0)
		return type->unqualified;

	int_width = ctx->target->size[ZC_CT_INT] * 8;

	/* A field narrower than int fits an int. */
	if (width < int_width)
		return ctx->basic[FE_TY_INT];

	/* A wider field is not promoted. */
	if (width > int_width)
		return type->unqualified;

	/* A field as wide as int is an int when its values are signed, else an unsigned int. */
	is_signed = fe_type_bitfield_signed(ctx, type);
	if (is_signed != 0)
		return ctx->basic[FE_TY_INT];

	return ctx->basic[FE_TY_UINT];
}

/* Tells whether two pointer types point to compatible types, qualifiers aside: 1 or 0. */
static int
pointers_compatible_ignoring_quals(
	const struct fe_type *left,
	const struct fe_type *right)
{
	int compatible;

	/* Only two pointers can point to compatible types. */
	if (left->kind != FE_TY_POINTER || right->kind != FE_TY_POINTER)
		return 0;

	/* Compares what they point to without its qualifiers. */
	compatible = fe_type_compatible_unqualified(left->base, right->base);

	/* Succeeded: whether the pointed-to types are compatible. */
	return compatible;
}

/*
 * Tells whether two pointed-to types are arrays of the same shape whose innermost elements are compatible and differ in qualifiers: 1 or 0.
 *
 * The qualifiers of an array belong to its elements, so the arrays are
 * compared dimension by dimension down to the element, and the qualifiers of
 * the two elements are given back.
 *
 * Procedure referenced: [C23] 6.7.4.1p10 (the qualifiers of an array type
 * are those of its element type).
 */
static int
array_pointees_differ_in_quals(
	const struct fe_type *target_base,
	const struct fe_type *source_base,
	unsigned *target_quals,
	unsigned *source_quals)
{
	const struct fe_type *left;
	const struct fe_type *right;
	int match;

	/* Only arrays are walked here. */
	if (target_base->kind != FE_TY_ARRAY || source_base->kind != FE_TY_ARRAY)
		return 0;

	/* Walks both arrays together to their elements; the lengths must agree where both are known. */
	left = target_base;
	right = source_base;
	while (left->kind == FE_TY_ARRAY && right->kind == FE_TY_ARRAY) {
		if (left->is_vla != right->is_vla)
			return 0;

		if (left->is_vla == 0 &&
		    left->array_complete != 0 &&
		    right->array_complete != 0 &&
		    left->array_length != right->array_length)
			return 0;

		left = left->base;
		right = right->base;
	}

	/* Both stopped at an element, which is not an array on either side. */
	if (left->kind == FE_TY_ARRAY || right->kind == FE_TY_ARRAY)
		return 0;

	/* The elements are the same type once their qualifiers are set aside. */
	match = fe_type_compatible_unqualified(left, right);
	if (match == 0)
		return 0;

	/* _Atomic changes the type itself, so it cannot differ. */
	if ((left->quals & FE_QUAL_ATOMIC) != (right->quals & FE_QUAL_ATOMIC))
		return 0;

	/* Succeeded: the elements' qualifiers. */
	*target_quals = left->quals;
	*source_quals = right->quals;
	return 1;
}

/*
 * Tells whether outer has every qualifier of inner: 1 or 0.
 *
 * restrict is left out: it says nothing about which object is reached, so a
 * pointer may be stored through one that lacks it.
 */
static int
qualifiers_contain(
	unsigned outer,
	unsigned inner)
{
	unsigned needed;

	/* The qualifiers that matter for the conversion. */
	needed = inner & ~FE_QUAL_RESTRICT;

	/* Every one of them has to be in outer. */
	if ((outer & needed) != needed)
		return 0;

	/* Succeeded: outer has them all. */
	return 1;
}

/* Marks the object an expression designates as having its address taken. */
static void
mark_address_taken(
	struct fe_expr *expr)
{
	struct fe_symbol *symbol;

	/* Finds the object whose storage the expression is in. */
	symbol = root_symbol(expr);
	if (symbol == NULL)
		return;

	/*
	 * The object is reached through a pointer from now on, so the code
	 * generator keeps it in memory and an optimization does not promote it
	 * to a register.
	 */
	symbol->address_taken = 1;
	if (symbol->entity != NULL)
		symbol->entity->address_taken = 1;
}

/* Returns the type function() returning int, which an undeclared function that is called has. */
static const struct fe_type *
implicit_function_type(
	struct fe_ctx *ctx)
{
	struct fe_func_info *info;
	const struct fe_type *type;

	/* No parameter list, so nothing is known about the parameters. */
	info = zc_arena_alloc(&ctx->arena, sizeof(*info), 8);
	memset(info, 0, sizeof(*info));

	type = fe_type_function(ctx, ctx->basic[FE_TY_INT], info);

	/* Succeeded: the function type. */
	return type;
}

/*
 * Types a compound literal (C99 6.5.2.5).
 *
 * The literal is an lvalue of the type its initializer completed.  Outside
 * every function its object has static storage and internal linkage, and the
 * object is defined here under a name of its own, ".compound.N" in the order
 * the literals are met; the expression then names that object, so that its
 * address is an address constant.  Inside a function the object is automatic
 * and the code generator initializes it where the expression is evaluated.
 *
 * Values referenced: [C99] 6.5.2.5p4 (the type of the literal), p5 (an
 * lvalue), p6 (static storage outside the body of a function).
 */
static struct fe_expr *
sema_compound_literal(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_symbol *object;
	struct fe_expr *node;
	struct zc_buf name;
	unsigned long errors_before;
	int status;

	object = expr->literal_object;
	expr->type = object->type;
	expr->is_lvalue = 1;

	/* Inside a function the literal is the object of a slot, made when the code is generated. */
	if (object->storage != FE_SC_STATIC)
		return expr;

	/* Outside every function the object is data of the module, under a name of its own. */
	zc_buf_init(&name);
	zc_buf_printf(&name, ".compound.%lu", ctx->compound_literal_count);
	ctx->compound_literal_count++;
	object->name = pp_intern(ctx->pp, (const char *)name.data, name.length);
	zc_buf_free(&name);

	/* Defines the data unless only the syntax is wanted. */
	if (ctx->options->syntax_only == 0 && ctx->options->no_codegen == 0) {
		errors_before = ctx->diag->error_count;
		status = fe_irgen_object(ctx, object, expr->init);
		if (status != 0 || ctx->diag->error_count != errors_before) {
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}
	}

	/* From here on the expression names the object. */
	expr->kind = FE_E_IDENT;
	expr->name = object->name;
	expr->symbol = object;

	/* Succeeded: the typed literal. */
	return expr;
}

/*
 * Returns the type a _Generic controlling expression is matched with: the
 * type it would have after the lvalue conversion, the array to pointer
 * conversion or the function to pointer conversion (C17 6.5.1.1p2).
 *
 * The expression is not evaluated, so the conversions are only worked out on
 * the type; no node is made and no object is marked as having its address
 * taken.
 */
static const struct fe_type *
generic_control_type(
	struct fe_ctx *ctx,
	const struct fe_expr *controlling)
{
	const struct fe_type *type;
	const struct fe_type *pointer;

	type = controlling->type;

	/* An array becomes a pointer to its element, a function a pointer to the function. */
	if (type->kind == FE_TY_ARRAY) {
		pointer = fe_type_pointer(ctx, type->base);
		return pointer;
	}

	if (type->kind == FE_TY_FUNCTION) {
		pointer = fe_type_pointer(ctx, type);
		return pointer;
	}

	/* The lvalue conversion drops the qualifiers of the object (C17 6.3.2.1p2). */
	return type->unqualified;
}

/*
 * Checks the associations of a _Generic selection against each other.
 *
 * Procedure referenced: [C17] 6.5.1.1p2 (at most one default; each type name
 * is a complete object type that is not variably modified; no two type names
 * are compatible).
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
check_generic_associations(
	struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	const struct fe_generic_assoc *assoc;
	const struct fe_generic_assoc *other;
	unsigned index;
	unsigned later;
	unsigned defaults;
	int failed;
	int is_complete;
	int is_variable;
	int same;

	failed = 0;
	defaults = 0;
	for (index = 0; index < expr->assoc_count; index++) {
		assoc = &expr->assocs[index];

		/* default names no type; a second one is refused. */
		if (assoc->type == NULL) {
			defaults++;
			if (defaults == 2) {
				zc_error(ctx->diag, &assoc->expr->loc, "a _Generic selection has more than one default association");
				failed = 1;
			}

			continue;
		}

		/* The type is a complete object type that is not variably modified. */
		is_complete = fe_type_is_complete(assoc->type);
		is_variable = fe_type_is_variably_modified(assoc->type);
		if (is_complete == 0 || is_variable != 0) {
			zc_error(ctx->diag, &assoc->expr->loc, "the type of a _Generic association must be a complete object type that is not variably modified");
			failed = 1;
			continue;
		}

		/* No later association may have a compatible type. */
		for (later = index + 1; later < expr->assoc_count; later++) {
			other = &expr->assocs[later];
			if (other->type == NULL)
				continue;

			same = fe_type_compatible(assoc->type, other->type);
			if (same != 0) {
				zc_error(ctx->diag, &other->expr->loc, "two _Generic associations have compatible types");
				failed = 1;
			}
		}
	}

	/* Succeeded when every association is acceptable. */
	if (failed != 0)
		return -1;

	return 0;
}

/*
 * Selects a _Generic association (C17 6.5.1.1).
 *
 * Procedure referenced: [C17] 6.5.1.1p2 to p4 (the controlling expression is
 * not evaluated; the result expression is the association whose type is
 * compatible with the controlling type, else default; the selection has the
 * type, the value and the lvalue-ness of the result expression).
 *
 * Every association expression is typed, so a mistake in one is reported,
 * but only the chosen one is kept: the node is replaced by it, so no later
 * pass sees the selection and nothing else is evaluated.
 */
static struct fe_expr *
sema_generic(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *controlling;
	struct fe_expr *chosen;
	struct fe_expr *node;
	struct fe_generic_assoc *assoc;
	const struct fe_type *control_type;
	struct fe_generic_assoc *default_assoc;
	struct fe_generic_assoc *match;
	unsigned index;
	int failed;
	int same;
	int status;

	/* The controlling expression is typed but not evaluated. */
	controlling = fe_sema_expr(ctx, expr->left);
	expr->left = controlling;
	failed = is_error_node(ctx, controlling);

	/* Every association expression is typed, the unchosen ones too. */
	for (index = 0; index < expr->assoc_count; index++) {
		assoc = &expr->assocs[index];
		assoc->expr = fe_sema_expr(ctx, assoc->expr);
	}

	/* The association types are checked against each other. */
	status = check_generic_associations(ctx, expr);
	if (status != 0)
		failed = 1;

	if (failed != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The first association of a compatible type is the one; default is the fallback. */
	control_type = generic_control_type(ctx, controlling);
	match = NULL;
	default_assoc = NULL;
	for (index = 0; index < expr->assoc_count; index++) {
		assoc = &expr->assocs[index];
		if (assoc->type == NULL) {
			default_assoc = assoc;
			continue;
		}

		same = fe_type_compatible(assoc->type, control_type);
		if (same != 0 && match == NULL)
			match = assoc;
	}

	if (match == NULL)
		match = default_assoc;

	if (match == NULL) {
		report_operand(ctx, &expr->loc, "no _Generic association matches the type of the controlling expression", control_type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* Succeeded: the selection is the chosen expression. */
	chosen = match->expr;
	return chosen;
}

/*
 * Returns the alignment __alignof__ gives: that of the declaration when the
 * operand names an object or a member, and the preferred alignment of the
 * type otherwise.
 *
 * An object keeps the preferred alignment of its type, raised by _Alignas or
 * an aligned attribute on its declaration; a member has the alignment it has
 * in its record, so a packed member has 1.  operand is NULL for a type name.
 */
static unsigned
declared_align(
	struct fe_ctx *ctx,
	const struct fe_expr *operand,
	const struct fe_type *type)
{
	const struct fe_type *record_type;
	const struct fe_symbol *symbol;
	unsigned align;

	/* A member has the alignment of its place in the record, through . or ->. */
	if (operand != NULL &&
	    (operand->kind == FE_E_MEMBER || operand->kind == FE_E_ARROW) &&
	    operand->member != NULL) {
		record_type = operand->left->type;
		if (operand->kind == FE_E_ARROW)
			record_type = record_type->base;

		align = fe_member_align(ctx, record_type, operand->member);

		/* Succeeded: the alignment of the member. */
		return align;
	}

	/* The preferred alignment of the type. */
	align = fe_type_preferred_align(ctx, type);

	/* Only an object's declaration may ask for more. */
	if (operand == NULL || operand->kind != FE_E_IDENT)
		return align;

	symbol = operand->symbol;
	if (symbol == NULL || symbol->kind != FE_SYM_OBJECT)
		return align;

	/* The declaration in scope, and the entity of a name with linkage that the other declarations of it add to. */
	if (symbol->alignas > align)
		align = symbol->alignas;

	if (symbol->attrs.aligned > align)
		align = symbol->attrs.aligned;

	if (symbol->entity != NULL && symbol->entity->alignas > align)
		align = symbol->entity->alignas;

	if (symbol->entity != NULL && symbol->entity->attrs.aligned > align)
		align = symbol->entity->attrs.aligned;

	/* Succeeded: the preferred alignment. */
	return align;
}

/*
 * Types and folds _Alignof (C17 6.5.3.4).
 *
 * Procedure referenced: [C17] 6.5.3.4p1 (_Alignof is not applied to a
 * function type or an incomplete type) and p3 (the alignment of an array is
 * that of its element type).
 *
 * The node becomes an unsigned long constant, so no later pass meets it.
 */
static struct fe_expr *
sema_alignof(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *operand;
	struct fe_expr *node;
	const struct fe_type *type;
	unsigned align;
	int is_complete;
	int is_error;

	/* The type is the one written, or that of the operand of the GNU spellings, which is not evaluated. */
	type = expr->type_operand;
	if (expr->left != NULL) {
		operand = fe_sema_expr(ctx, expr->left);
		expr->left = operand;
		is_error = is_error_node(ctx, operand);
		if (is_error != 0) {
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		if (operand->is_bitfield != 0) {
			zc_error(ctx->diag, &expr->loc, "__alignof__ is applied to a bit-field");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		type = operand->type;
	}

	/* Only a complete object type has an alignment. */
	is_complete = fe_type_is_complete(type);
	if (is_complete == 0) {
		report_operand(ctx, &expr->loc, "_Alignof is applied to a function or an incomplete type", type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The alignment of the ABI, or for the GNU spellings the preferred one and that of a declaration. */
	align = fe_type_align(ctx, type);
	if (expr->gnu_alignof != 0)
		align = declared_align(ctx, expr->left, type);

	/* The node becomes the constant. */
	expr->kind = FE_E_INT;
	expr->type = ctx->size_type;
	expr->int_type = FE_ICT_ULONG;
	expr->int_value = align;
	expr->is_lvalue = 0;
	expr->left = NULL;
	expr->type_operand = NULL;

	/* Succeeded: the alignment as a constant. */
	return expr;
}

/*
 * Types __func__ (C99 6.4.2.2).
 *
 * The identifier names an array of const char holding the name of the
 * enclosing function, as if the body began with
 * static const char __func__[] = "function-name";
 * The string is made once per function, so every use is the same object.
 */
static struct fe_expr *
sema_func_name(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_function *function;
	struct fe_string *string;
	unsigned char *bytes;
	const struct fe_type *element;
	size_t length;

	function = ctx->function;

	/* The first use makes the string of the name, with its terminating zero. */
	if (function->func_name == NULL) {
		length = strlen(function->symbol->name);
		bytes = zc_arena_alloc(&ctx->arena, length + 1, 1);
		memcpy(bytes, function->symbol->name, length);
		bytes[length] = 0;

		string = zc_arena_alloc(&ctx->arena, sizeof(*string), 8);
		string->bytes = bytes;
		string->element_count = length + 1;
		string->element_size = 1;
		string->wide = 0;
		string->char_kind = FE_CHAR_PLAIN;
		string->big_endian = ctx->target->big_endian;
		function->func_name = string;
	}

	/* The node is an lvalue of type const char[n]. */
	string = function->func_name;
	element = fe_type_qualified(ctx, ctx->basic[FE_TY_CHAR], FE_QUAL_CONST);
	expr->string = string;
	expr->type = fe_type_array(ctx, element, string->element_count, 1);
	expr->is_lvalue = 1;

	/* Succeeded: the typed predefined identifier. */
	return expr;
}

/*
 * Tells whether type is a number: an integer, a real floating type or a
 * complex type.
 *
 * Values referenced: [C99] 6.2.5 paragraph 18 (integer and floating types
 * are the arithmetic types, and the floating types include the complex
 * ones).
 */
static int
is_number(
	const struct fe_type *type)
{
	int is_arithmetic;
	int is_complex;

	/* An integer or a real floating type is a number. */
	is_arithmetic = fe_type_is_arithmetic(type);
	if (is_arithmetic != 0)
		return 1;

	/* So is a complex type. */
	is_complex = fe_type_is_complex(type);
	if (is_complex != 0)
		return 1;

	/* Everything else is not a number. */
	return 0;
}

/*
 * Tells whether type is a scalar type: a number or a pointer.
 *
 * Values referenced: [C99] 6.2.5 paragraph 21 (arithmetic types and pointer
 * types are the scalar types).
 */
static int
is_scalar_value(
	const struct fe_type *type)
{
	int is_scalar;
	int is_complex;

	/* A pointer, an integer or a real floating type is a scalar. */
	is_scalar = fe_type_is_scalar(type);
	if (is_scalar != 0)
		return 1;

	/* So is a complex type. */
	is_complex = fe_type_is_complex(type);
	if (is_complex != 0)
		return 1;

	/* Everything else is not a scalar. */
	return 0;
}

/*
 * Returns the complex type whose parts have the real floating type part.
 *
 * Values referenced: [C99] 6.2.5 paragraph 11 (float _Complex, double
 * _Complex and long double _Complex).
 */
static const struct fe_type *
complex_type_of(
	struct fe_ctx *ctx,
	const struct fe_type *part)
{
	const struct fe_type *type;

	/* The complex type is chosen by the kind of the part. */
	switch (part->kind) {
	case FE_TY_FLOAT:
		type = ctx->basic[FE_TY_COMPLEX_FLOAT];
		break;

	case FE_TY_LDOUBLE:
		type = ctx->basic[FE_TY_COMPLEX_LDOUBLE];
		break;

	default:
		/* The part is double; the callers pass only a floating part. */
		type = ctx->basic[FE_TY_COMPLEX_DOUBLE];
		break;
	}

	/* Succeeded: the shared node of the complex type. */
	return type;
}

/*
 * Returns the type an operand brings to the usual arithmetic conversions of
 * a complex operation: the part type of a complex type, the type itself
 * otherwise.
 *
 * Values referenced: [C99] 6.3.1.8 paragraph 1 (the corresponding real type
 * of a complex type decides the common type).
 */
static const struct fe_type *
real_type_of(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *part;
	int is_complex;

	/* A complex type is judged by its parts. */
	is_complex = fe_type_is_complex(type);
	if (is_complex != 0) {
		part = fe_type_complex_part(ctx, type);
		return part;
	}

	/* A real operand stands for itself. */
	return type->unqualified;
}

/*
 * Types + - * / and == != on operands of which at least one is complex,
 * and the compound forms += -= *= /= of the four arithmetic operators.
 *
 * The common real type of the real parts, found by the usual arithmetic
 * conversions, gives the complex type of the result.  A complex operand is
 * converted to that complex type and a real operand only to the common real
 * type, so that it stays real in the operation and leaves the imaginary part
 * of the other operand alone.  The result of an equality is an int; the
 * result of a compound assignment has the type of the left operand and the
 * operation is done in the complex type, kept in type_operand.
 *
 * Values referenced: [C99] 6.3.1.8 paragraph 1 (the usual arithmetic
 * conversions, with the real and the complex domain kept apart), 6.5.5
 * paragraph 2, 6.5.6 paragraph 3, 6.5.9 paragraph 2 (the operands are
 * arithmetic), 6.5.15 paragraph 5.
 */
static struct fe_expr *
sema_complex_arith(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *right;
	struct fe_expr *node;
	const struct fe_type *left_type;
	const struct fe_type *right_type;
	const struct fe_type *part;
	const struct fe_type *left_part;
	const struct fe_type *right_part;
	const struct fe_type *complex_type;
	int is_compound;
	int is_valid;
	int is_comparison;
	int left_number;
	int right_number;
	int left_complex;
	int right_complex;

	left = expr->left;
	right = expr->right;
	left_type = operand_type(ctx, left);
	right_type = operand_type(ctx, right);
	is_compound = 0;
	if (expr->kind == FE_E_COMPOUND)
		is_compound = 1;

	is_comparison = 0;
	if (is_compound == 0 && (expr->op == FE_P_EQ || expr->op == FE_P_NE))
		is_comparison = 1;

	/* Only the four arithmetic operators and the equality are defined on a complex operand. */
	is_valid = 0;
	if (expr->op == FE_P_PLUS || expr->op == FE_P_MINUS || expr->op == FE_P_STAR || expr->op == FE_P_SLASH)
		is_valid = 1;

	if (is_comparison != 0)
		is_valid = 1;

	if (is_valid == 0) {
		report_operands(ctx, &expr->loc, "the operator does not take a complex operand", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The other operand has to be a number too. */
	left_number = is_number(left_type);
	right_number = is_number(right_type);
	if (left_number == 0 || right_number == 0) {
		report_operands(ctx, &expr->loc, "the operands of a complex operation have the wrong types", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The common real type of the parts gives the complex type of the operation. */
	left_part = real_type_of(ctx, left_type);
	right_part = real_type_of(ctx, right_type);
	part = fe_type_usual_arith(ctx, left_part, right_part);
	complex_type = complex_type_of(ctx, part);

	/* A complex operand goes to the complex type, a real operand only to the common real type. */
	left_complex = fe_type_is_complex(left_type);
	right_complex = fe_type_is_complex(right_type);
	if (is_compound == 0) {
		if (left_complex != 0)
			expr->left = arith_convert(ctx, left, complex_type);
		else
			expr->left = arith_convert(ctx, left, part);
	}

	if (right_complex != 0)
		expr->right = arith_convert(ctx, right, complex_type);
	else
		expr->right = arith_convert(ctx, right, part);

	/* The result type: an int for a comparison, the left operand for a compound assignment, else the complex type. */
	expr->is_lvalue = 0;
	if (is_comparison != 0) {
		expr->type = ctx->basic[FE_TY_INT];
	} else if (is_compound != 0) {
		expr->type_operand = complex_type;
		expr->type = left->type->unqualified;
	} else {
		expr->type = complex_type;
	}

	/* Succeeded: the typed operation. */
	return expr;
}

/*
 * Checks the use of an atomic object by a member selection or a compound assignment, and returns the node or an error node.
 *
 * Procedure referenced: [C17] 6.5.2.3p5 (accessing a member of an atomic
 * structure or union is undefined, and is refused here), and 6.5.16.2p2
 * (the operands of a compound assignment are arithmetic, or a pointer for
 * + and -); of the arithmetic types the complex ones have no atomic
 * read-modify-write here.  An atomic lvalue used as a value has the type
 * without its qualifiers, which fe_sema_rvalue gives it.
 */
static struct fe_expr *
sema_atomic_operand(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	const struct fe_type *record_type;
	const struct fe_type *left_type;
	struct fe_expr *node;
	int is_complex;

	/* A member of an atomic structure or union cannot be selected. */
	if (expr->kind == FE_E_MEMBER || expr->kind == FE_E_ARROW) {
		record_type = expr->left->type;
		if (expr->kind == FE_E_ARROW)
			record_type = record_type->base;

		if ((record_type->quals & FE_QUAL_ATOMIC) != 0) {
			zc_error(ctx->diag, &expr->loc, "accessing a member of an atomic structure or union");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		return expr;
	}

	/* A compound assignment to an atomic object is done by an integer or floating operation. */
	left_type = expr->left->type;
	if ((left_type->quals & FE_QUAL_ATOMIC) != 0 && left_type->kind != FE_TY_ARRAY) {
		is_complex = fe_type_is_complex(left_type);
		if (is_complex == 0)
			is_complex = fe_type_is_complex(expr->right->type);

		if (is_complex != 0) {
			zc_error(ctx->diag, &expr->loc, "a compound assignment to an atomic object cannot have a complex operand");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}
	}

	/* Succeeded: the use is allowed. */
	return expr;
}

/*
 * Types sizeof of an operand of variably modified type (C99 6.5.3.4p2).
 *
 * Procedure referenced: [C99] 6.5.3.4p2 (if the type of the operand is a
 * variable length array type, the operand is evaluated and the result is
 * the size at run time; otherwise the result is an integer constant).  A
 * pointer to a variable length array, or an array of such pointers, has a
 * constant size.  The node of a variable length array keeps its operand:
 * left for an expression, type_operand for a type name.
 */
static struct fe_expr *
sema_sizeof_vla(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *node;
	const struct fe_type *type;
	unsigned long errors_before;
	uint64_t size;

	/* The operand's type: the type written, or that of the expression. */
	type = expr->type_operand;
	if (expr->kind != FE_E_SIZEOF_TYPE)
		type = expr->left->type;

	/* A variable length array is measured when the program runs. */
	if (type->kind == FE_TY_ARRAY && type->is_vla != 0) {
		expr->kind = FE_E_SIZEOF_VLA;
		expr->type = ctx->size_type;
		expr->is_lvalue = 0;

		/* Succeeded: the run-time size. */
		return expr;
	}

	/* Any other variably modified type has a size known now. */
	errors_before = ctx->diag->error_count;
	size = fe_type_size(ctx, type, &expr->loc);
	if (ctx->diag->error_count != errors_before) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	expr->kind = FE_E_INT;
	expr->type = ctx->size_type;
	expr->int_type = FE_ICT_ULONG;
	expr->int_value = size;
	expr->is_lvalue = 0;
	expr->left = NULL;
	expr->type_operand = NULL;
	expr->typeof_operand = NULL;

	/* Succeeded: the size as a constant. */
	return expr;
}

/*
 * Types the predefined constant nullptr: its type is nullptr_t and it is a
 * value, not an lvalue.
 *
 * Values referenced: [C23] 6.4.4.6p4 (the keyword nullptr is a predefined
 * constant of type nullptr_t), 6.2.5p26 (nullptr_t is a scalar type), 7.21.2p3
 * (its size and alignment are those of a pointer to a character type).  The
 * conversions of a nullptr_t value are checked where they are made: a cast
 * by sema_cast, an assignment by fe_sema_assign_convert, a comparison by
 * sema_nullptr_equality and a conditional expression by sema_conditional.
 */
static struct fe_expr *
sema_nullptr(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	/* The constant has the shared nullptr_t type and no object behind it. */
	expr->type = ctx->basic[FE_TY_NULLPTR];
	expr->is_lvalue = 0;

	/* Succeeded: the typed constant. */
	return expr;
}

/*
 * Types the GNU __real__ and __imag__.
 *
 * On a complex operand the value is one of its two parts, an lvalue when the
 * operand is, with the qualifiers of the operand; an atomic complex number has
 * no parts that can be reached.  On a real operand __real__ is the operand
 * itself and __imag__ is a zero of its type, which is not an lvalue and is a
 * constant when the operand is one.
 */
static struct fe_expr *
sema_complex_part(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_expr *left;
	struct fe_expr *node;
	struct fe_expr *value;
	struct fe_expr *zero;
	const struct fe_type *type;
	const char *message;
	int is_complex;
	int is_valid;
	int is_constant;

	left = fe_sema_expr(ctx, expr->left);
	expr->left = left;
	is_valid = is_error_node(ctx, left);
	if (is_valid != 0) {
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* A complex operand gives one of its parts. */
	is_complex = fe_type_is_complex(left->type);
	if (is_complex != 0) {
		/* The parts of an atomic complex number cannot be accessed atomically, so they are not reached. */
		if ((left->type->quals & FE_QUAL_ATOMIC) != 0) {
			zc_error(ctx->diag, &expr->loc, "accessing a part of an atomic complex number");
			node = fe_sema_error(ctx, &expr->loc);
			return node;
		}

		type = fe_type_complex_part(ctx, left->type);
		if (left->type->quals != 0)
			type = fe_type_qualified(ctx, type, left->type->quals);

		expr->type = type;
		expr->is_lvalue = left->is_lvalue;

		/* Succeeded: the typed part. */
		return expr;
	}

	/* Any other operand has to be a real number. */
	is_valid = fe_type_is_arithmetic(left->type);
	if (is_valid == 0) {
		message = "the operand of '__real__' is not arithmetic";
		if (expr->kind == FE_E_IMAG)
			message = "the operand of '__imag__' is not arithmetic";

		report_operand(ctx, &expr->loc, message, left->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The real part of a real number is the number. */
	if (expr->kind == FE_E_REAL)
		return left;

	/* Its imaginary part is a zero of its type, after the operand is evaluated. */
	is_constant = fe_const_probe(ctx, left);
	value = fe_sema_rvalue(ctx, left);
	zero = fe_expr_new(ctx, FE_E_INT, &expr->loc);
	zero->type = ctx->basic[FE_TY_INT];
	zero->int_type = FE_ICT_INT;
	zero = fe_sema_convert(ctx, zero, left->type);

	/* A constant operand has nothing to evaluate, so the zero stands alone and is a constant too. */
	if (is_constant != 0)
		return zero;

	expr->kind = FE_E_COMMA;
	expr->left = value;
	expr->right = zero;
	expr->type = zero->type;
	expr->is_lvalue = 0;

	/* Succeeded: the typed zero. */
	return expr;
}

/*
 * Types &&label: a void * that is not an lvalue.
 *
 * The first address taken of a label gives it the next number of its function
 * (from 1) and puts it in the function's list, which code generation reads.
 * The value is the address of the function plus the number.
 */
static struct fe_expr *
sema_label_address(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_symbol *label;

	label = expr->symbol;
	if (label != NULL && ctx->function != NULL && label->label_ordinal == 0) {
		*(struct fe_symbol **)zc_vec_push(&ctx->function->addr_labels) = label;
		label->label_ordinal = (unsigned)ctx->function->addr_labels.count;
		label->label_function = ctx->function->symbol;
	}

	expr->type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	expr->is_lvalue = 0;

	/* Succeeded: the typed address. */
	return expr;
}

/*
 * Types a statement expression, whose statements were typed as they were
 * read.
 *
 * When the block ends with an expression statement, its expression is the
 * value, converted as an operand is; otherwise the type is void.  Null
 * statements after the last statement are passed over, but not one that a
 * statement attribute makes, and a label on the last statement is looked
 * through to the statement it labels, as GCC and Clang do.  The value is not
 * an lvalue.
 *
 * Procedure referenced: GCC 14 manual, 6.1 Statements and Declarations in
 * Expressions (the last thing in the compound statement should be an
 * expression followed by a semicolon; its value is the value of the
 * construct, and otherwise the construct has type void).
 */
static struct fe_expr *
sema_statement_expression(
	struct fe_ctx *ctx,
	struct fe_expr *expr)
{
	struct fe_stmt *body;
	struct fe_stmt *last;
	struct fe_expr *value;
	unsigned index;

	expr->type = ctx->basic[FE_TY_VOID];
	expr->is_lvalue = 0;
	expr->left = NULL;
	expr->value_item = 0;

	/* The last statement is the last item that is not a mere null statement. */
	body = expr->body;
	if (body == NULL)
		return expr;

	index = body->item_count;
	while (index > 0 &&
	       body->items[index - 1]->kind == FE_S_NULL &&
	       body->items[index - 1]->is_attribute == 0)
		index--;

	/* A block without such a statement has no value. */
	if (index == 0)
		return expr;

	/* A label on the last statement leaves the statement it labels as the last. */
	last = body->items[index - 1];
	while (last->kind == FE_S_LABEL && last->body != NULL)
		last = last->body;

	/* A block whose last statement is not an expression statement has no value. */
	if (last->kind != FE_S_EXPR || last->expr == NULL)
		return expr;

	/* The last expression gives the value, read as an operand is. */
	value = fe_sema_expr(ctx, last->expr);
	value = fe_sema_rvalue(ctx, value);
	expr->left = value;
	expr->type = value->type;
	expr->value_item = index - 1;

	/* Succeeded: the typed statement expression. */
	return expr;
}

/*
 * Types an equality comparison one of whose operands has type nullptr_t.
 *
 * The other operand has to be a pointer, a null pointer constant or a
 * nullptr_t value; both operands are compared as null pointers of one
 * pointer type, the other operand's pointer type or a pointer to void.
 *
 * Procedure referenced: [C23] 6.5.10p2 (one operand is a pointer and the
 * other is a null pointer constant or has type nullptr_t; both operands have
 * type nullptr_t; one has type nullptr_t and the other is a null pointer
 * constant).
 */
static struct fe_expr *
sema_nullptr_equality(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	struct fe_expr *left,
	struct fe_expr *right)
{
	struct fe_expr *node;
	const struct fe_type *type;
	int left_valid;
	int right_valid;
	int is_null;

	/* The operand that is not nullptr_t has to be a pointer or a null pointer constant. */
	left_valid = 0;
	if (left->type->kind == FE_TY_NULLPTR || left->type->kind == FE_TY_POINTER) {
		left_valid = 1;
	} else {
		is_null = fe_is_null_pointer_constant(ctx, left);
		if (is_null != 0)
			left_valid = 1;
	}

	right_valid = 0;
	if (right->type->kind == FE_TY_NULLPTR || right->type->kind == FE_TY_POINTER) {
		right_valid = 1;
	} else {
		is_null = fe_is_null_pointer_constant(ctx, right);
		if (is_null != 0)
			right_valid = 1;
	}

	if (left_valid == 0 || right_valid == 0) {
		report_operands(ctx, &expr->loc, "the operands of a comparison with nullptr_t have the wrong types", left->type, right->type);
		node = fe_sema_error(ctx, &expr->loc);
		return node;
	}

	/* The pointer operand, if there is one, gives the type the comparison is made in. */
	if (left->type->kind == FE_TY_POINTER)
		type = left->type;
	else if (right->type->kind == FE_TY_POINTER)
		type = right->type;
	else
		type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);

	/* Both operands become null pointers or pointers of that type. */
	expr->left = pointer_operand(ctx, left, type);
	expr->right = pointer_operand(ctx, right, type);

	/* Succeeded: the typed comparison. */
	return expr;
}
