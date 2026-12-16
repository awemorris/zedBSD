/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the OpenMP runtime entries (names, result and argument
 * types) and the calls of them, the ABI mark and the builder's block.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The most arguments of a runtime entry. */
#define OM_RT_MAX_ARGS 4

/*
 * The kinds of value in the table; a pointer is turned into the target's
 * pointer type when the call is made.
 */
#define OM_K_VOID	'v'	/* no result */
#define OM_K_POINTER	'p'	/* a pointer, no extension */
#define OM_K_INT	'i'	/* int32_t: I32, sign extension */
#define OM_K_UINT	'u'	/* uint32_t: I32, zero extension */
#define OM_K_UINT64	'q'	/* uint64_t: I64, no extension */

/*
 * One row of the table of runtime entries.
 */
struct om_rt_row {
	const char *name;		/* the runtime's symbol */
	char result;			/* OM_K_* of the result */
	unsigned arg_count;		/* the number of arguments */
	char args[OM_RT_MAX_ARGS];	/* OM_K_* of each argument */
};

/*
 * The table, in the order of enum om_rt_entry.
 *
 * Values referenced: the runtime's ABI version 1 (the prototypes of its
 * zomp.h).
 */
static const struct om_rt_row om_rt_table[OM_RT_COUNT] = {
	{ "__zomp_fork", OM_K_VOID, 4, { OM_K_POINTER, OM_K_POINTER, OM_K_INT, OM_K_UINT } },
	{ "__zomp_thread_num", OM_K_INT, 0, { 0, 0, 0, 0 } },
	{ "__zomp_team_size", OM_K_INT, 0, { 0, 0, 0, 0 } },
	{ "__zomp_barrier", OM_K_VOID, 0, { 0, 0, 0, 0 } },
	{ "__zomp_ws_loop", OM_K_VOID, 3, { OM_K_UINT64, OM_K_UINT, OM_K_UINT64, 0 } },
	{ "__zomp_ws_next", OM_K_INT, 2, { OM_K_POINTER, OM_K_POINTER, 0, 0 } },
	{ "__zomp_ws_single", OM_K_INT, 0, { 0, 0, 0, 0 } },
	{ "__zomp_ws_end", OM_K_VOID, 1, { OM_K_UINT, 0, 0, 0 } },
	{ "__zomp_ordered_enter", OM_K_VOID, 1, { OM_K_UINT64, 0, 0, 0 } },
	{ "__zomp_ordered_exit", OM_K_VOID, 1, { OM_K_UINT64, 0, 0, 0 } },
	{ "__zomp_ordered_skip", OM_K_VOID, 1, { OM_K_UINT64, 0, 0, 0 } },
	{ "__zomp_copyprivate", OM_K_POINTER, 2, { OM_K_POINTER, OM_K_INT, 0, 0 } },
	{ "__zomp_critical_enter", OM_K_VOID, 2, { OM_K_POINTER, OM_K_POINTER, 0, 0 } },
	{ "__zomp_critical_exit", OM_K_VOID, 1, { OM_K_POINTER, 0, 0, 0 } },
	{ "__zomp_reduce_enter", OM_K_VOID, 0, { 0, 0, 0, 0 } },
	{ "__zomp_reduce_exit", OM_K_VOID, 0, { 0, 0, 0, 0 } },
	{ "__zomp_atomic_enter", OM_K_VOID, 0, { 0, 0, 0, 0 } },
	{ "__zomp_atomic_exit", OM_K_VOID, 0, { 0, 0, 0, 0 } }
};

/* The name of the object that holds the reference to the runtime's ABI mark. */
#define OM_ABI_MARK "__zomp_abi_v1"
#define OM_ABI_REF "__zomp_abi_v1.ref"

/* Static functions. */
static enum ir_type kind_type(const struct ir_module *m, char kind);
static enum ir_ext kind_ext(char kind);

/*
 * Returns the IR type of a kind of value in the table.
 */
static enum ir_type
kind_type(
	const struct ir_module *m,
	char kind)
{
	/* Each kind has one IR type; a pointer's depends on the target. */
	switch (kind) {
	case OM_K_VOID:
		return IR_VOID;
	case OM_K_POINTER:
		return ir_pointer_type(m);
	case OM_K_INT:
	case OM_K_UINT:
		return IR_I32;
	case OM_K_UINT64:
		return IR_I64;
	default:
		zc_internal_error(__FILE__, __LINE__, "bad kind in the OpenMP runtime table");
	}

	return IR_VOID;
}

/*
 * Returns the extension of a kind of value in the table.
 */
static enum ir_ext
kind_ext(
	char kind)
{
	/* Only the 32-bit integers carry the C type's signedness. */
	if (kind == OM_K_INT)
		return IR_EXT_SIGN;
	if (kind == OM_K_UINT)
		return IR_EXT_ZERO;

	return IR_EXT_NONE;
}

/*
 * Returns the module symbol of a runtime entry.
 *
 * The symbol is an undefined external function made at the first use.
 */
uint32_t
om_rt_symbol(
	struct ir_module *m,
	enum om_rt_entry entry)
{
	/* An entry outside the table is a bug of the caller. */
	if ((unsigned)entry >= (unsigned)OM_RT_COUNT)
		zc_internal_error(__FILE__, __LINE__, "unknown OpenMP runtime entry");

	/* Found or made by name, so the symbol numbers follow the order of the calls. */
	return ir_symbol_get(m, om_rt_table[entry].name, IR_SYM_FUNCTION);
}

/*
 * Emits a call of a runtime entry.
 *
 * Returns the result register, or 0 for a void entry.
 */
ir_vreg
om_rt_call(
	struct ir_builder *b,
	enum om_rt_entry entry,
	const struct ir_operand *args,
	unsigned arg_count)
{
	const struct om_rt_row *row;
	struct ir_call *call;
	unsigned i;
	uint32_t symbol;

	/* An entry outside the table is a bug of the caller. */
	if ((unsigned)entry >= (unsigned)OM_RT_COUNT)
		zc_internal_error(__FILE__, __LINE__, "unknown OpenMP runtime entry");

	/* The block comes first, then the number of arguments is checked against the table. */
	om_builder_ready(b);
	row = &om_rt_table[entry];
	if (arg_count != row->arg_count || (arg_count != 0 && args == NULL))
		zc_internal_error(__FILE__, __LINE__, "OpenMP runtime entry called with the wrong number of arguments");

	/* A direct call that is not variadic and has a prototype. */
	symbol = om_rt_symbol(b->module, entry);
	call = ir_call_new(b->module, arg_count);
	call->callee = ir_opd_global(symbol, 0);
	for (i = 0; i < arg_count; i++) {
		call->args[i].value = args[i];
		call->args[i].type = kind_type(b->module, row->args[i]);
		call->args[i].ext = kind_ext(row->args[i]);
	}

	call->fixed_count = arg_count;
	call->variadic = 0;
	call->unprototyped = 0;
	call->ret_type = kind_type(b->module, row->result);
	call->ret_ext = kind_ext(row->result);

	/* The program now needs the runtime. */
	b->module->omp_runtime_used = 1;

	/* Succeeded: the result register, or 0 for void. */
	return ir_emit_call(b, call);
}

/*
 * Adds the reference to the runtime's ABI mark.
 *
 * The internal kept object __zomp_abi_v1.ref holds the address of the
 * runtime's __zomp_abi_v1, so the program cannot be linked with a runtime
 * that has no mark of this version.  It is made once per module.
 */
void
om_rt_abi_mark(
	struct ir_module *m)
{
	struct ir_symbol *ref;
	struct ir_data *data;
	uint32_t mark;
	uint32_t number;
	unsigned size;

	/* Already made in this module. */
	if (ir_symbol_find(m, OM_ABI_REF) != IR_NONE)
		return;

	/* The runtime's mark (undefined here) and the object that refers to it. */
	mark = ir_symbol_get(m, OM_ABI_MARK, IR_SYM_OBJECT);
	number = ir_symbol_get(m, OM_ABI_REF, IR_SYM_OBJECT);
	size = m->target->size[ZC_CT_POINTER];
	data = ir_data_new(m, number, size, size);
	zc_buf_zero(&data->bytes, size);
	ir_data_add_reloc(m, data, 0, mark, 0);

	/* Nothing outside the unit names it, and the linker must not drop it. */
	ref = ir_symbol_at(m, number);
	ref->linkage = IR_LINK_INTERNAL;
	ref->keep = 1;
	ref->read_only = 0;
}

/*
 * Gives the builder a current block.
 *
 * After a terminator the builder has none; a new block is made and the
 * builder put there (nothing branches to it, so it is unreachable).
 */
void
om_builder_ready(
	struct ir_builder *b)
{
	/* Only a builder without a block needs a new one. */
	if (b->block != NULL)
		return;

	ir_builder_set_block(b, ir_block_new(b->func));
}
