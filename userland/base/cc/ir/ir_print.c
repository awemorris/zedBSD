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
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

ZC_STUB_STATIC static void print_agg_defs(const struct ir_module *module, struct zc_buf *out, struct zc_vec *aggs);
ZC_STUB_STATIC static unsigned agg_number(struct zc_vec *aggs, const struct ir_agg *agg);
ZC_STUB_STATIC static void print_symbol(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_vec *aggs, struct zc_buf *out);
ZC_STUB_STATIC static void print_object(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_buf *out);
ZC_STUB_STATIC static void print_attrs(const struct ir_symbol *symbol, struct zc_buf *out);
ZC_STUB_STATIC static void print_inst(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_vec *aggs, struct zc_buf *out);
ZC_STUB_STATIC static void print_operand(const struct ir_module *module, const struct ir_operand *operand, enum ir_type type, struct zc_buf *out);
ZC_STUB_STATIC static void print_address(const struct ir_module *module, const struct ir_operand *base, int64_t offset, struct zc_buf *out);
ZC_STUB_STATIC static void print_const(const struct ir_inst *inst, struct zc_buf *out);
ZC_STUB_STATIC static void print_call(const struct ir_module *module, const struct ir_inst *inst, struct zc_vec *aggs, struct zc_buf *out);
ZC_STUB_STATIC static void print_string(const char *text, struct zc_buf *out);
ZC_STUB_STATIC static void print_atomic(const struct ir_module *module, const struct ir_inst *inst, struct zc_buf *out);

/*
 * Appends the text form of the module to out (deterministic).
 */
void
ir_print(
	const struct ir_module *module,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Appends the text form of one function to out.
 */
void
ir_print_func(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Collects in first-use order. */
ZC_STUB_STATIC static void
print_agg_defs(
	const struct ir_module *module,
	struct zc_buf *out,
	struct zc_vec *aggs)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(aggs);

	ZC_STUB();
}

/* Returns the number of an aggregate layout, adding it at first use. */
ZC_STUB_STATIC static unsigned
agg_number(
	struct zc_vec *aggs,
	const struct ir_agg *agg)
{
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(agg);

	ZC_STUB();
	return 0;
}

/* Prints one symbol: declaration, object or function. */
ZC_STUB_STATIC static void
print_symbol(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints an object's image and pointer lines. */
ZC_STUB_STATIC static void
print_object(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints a symbol's attribute words. */
ZC_STUB_STATIC static void
print_attrs(
	const struct ir_symbol *symbol,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints one instruction line. */
ZC_STUB_STATIC static void
print_inst(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints one operand read with type. */
ZC_STUB_STATIC static void
print_operand(
	const struct ir_module *module,
	const struct ir_operand *operand,
	enum ir_type type,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints an address operand [base+offset]. */
ZC_STUB_STATIC static void
print_address(
	const struct ir_module *module,
	const struct ir_operand *base,
	int64_t offset,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints a constant's value in the form of its type. */
ZC_STUB_STATIC static void
print_const(
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints a call with its arguments and variadic marks. */
ZC_STUB_STATIC static void
print_call(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_vec *aggs,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints a quoted string with escapes. */
ZC_STUB_STATIC static void
print_string(
	const char *text,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Prints an atomic operation with its memory orders. */
ZC_STUB_STATIC static void
print_atomic(
	const struct ir_module *module,
	const struct ir_inst *inst,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}
