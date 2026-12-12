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
 * (V1 to V24) at the instruction's location, or at the symbol's name when
 * there is no location, and checking goes on so that one run lists every
 * problem.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"

ZC_STUB_STATIC static int verify_symbol(const struct ir_module *module, uint32_t index, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_data(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_block(const struct ir_module *module, const struct ir_func *func, const struct ir_block *block, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_inst(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_operand_type(const struct ir_func *func, const struct ir_inst *inst, unsigned position, enum ir_type expected, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_call(const struct ir_module *module, const struct ir_func *func, const struct ir_inst *inst, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_slot_uses(const struct ir_func *func, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_defined_somewhere(const struct ir_func *func, struct zc_diag *diag);
ZC_STUB_STATIC static int is_power_of_two(uint64_t value);
ZC_STUB_STATIC static void verify_report(struct zc_diag *diag, const struct zc_loc *loc, const char *rule, const char *what);

/*
 * Checks every function and object of the module against the IR rules.
 */
int
ir_verify(
	const struct ir_module *module,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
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
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Checks one symbol's name, kind, definition and attributes (V1, V2, V23, V24) */
ZC_STUB_STATIC static int
verify_symbol(
	const struct ir_module *module,
	uint32_t index,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Checks an object's image and relocations (V3) */
ZC_STUB_STATIC static int
verify_data(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Checks a block's terminator placement and its instructions (V5) */
ZC_STUB_STATIC static int
verify_block(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_block *block,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Checks one instruction's operands, result and fields. */
ZC_STUB_STATIC static int
verify_inst(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Checks that operand position has the expected type (V8) */
ZC_STUB_STATIC static int
verify_operand_type(
	const struct ir_func *func,
	const struct ir_inst *inst,
	unsigned position,
	enum ir_type expected,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(expected);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Checks a call's description (V11) */
ZC_STUB_STATIC static int
verify_call(
	const struct ir_module *module,
	const struct ir_func *func,
	const struct ir_inst *inst,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* V16. */
ZC_STUB_STATIC static int
verify_slot_uses(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* V15. */
ZC_STUB_STATIC static int
verify_defined_somewhere(
	const struct ir_func *func,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Tells whether value is a nonzero power of two. */
ZC_STUB_STATIC static int
is_power_of_two(
	uint64_t value)
{
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Writes one diagnostic naming the broken rule. */
ZC_STUB_STATIC static void
verify_report(
	struct zc_diag *diag,
	const struct zc_loc *loc,
	const char *rule,
	const char *what)
{
	ZC_UNUSED_PARAMETER(diag);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(rule);
	ZC_UNUSED_PARAMETER(what);

	ZC_STUB();
}
