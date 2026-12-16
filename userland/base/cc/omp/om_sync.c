/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The synchronization builders: thread number, barrier, flush, single,
 * the end of worksharing, critical and copyprivate.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The names of the objects of a critical construct, with a number added. */
#define CRIT_CACHE "__zomp_critc."
#define CRIT_NAME "__zomp_critn."

/* Static functions. */
static uint32_t crit_symbol(struct ir_module *m, const char *prefix, unsigned n);
static int crit_find(struct ir_module *m, const char *name, unsigned *found);
static void crit_make(struct ir_module *m, const char *name, unsigned n);
static uint32_t crit_cache(struct ir_builder *b, const char *name, int make);

/*
 * Returns the number of the symbol prefix + n, or IR_NONE when there is none.
 */
static uint32_t
crit_symbol(
	struct ir_module *m,
	const char *prefix,
	unsigned n)
{
	struct zc_buf text;
	uint32_t symbol;

	/* Makes the name and looks it up. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "%s%u", prefix, n);
	symbol = ir_symbol_find(m, (const char *)text.data);
	zc_buf_free(&text);

	return symbol;
}

/*
 * Looks for the cache object of a critical name among those made so far.
 *
 * The caches are numbered from 0 in the order the names were first met; a
 * named one has a string object of the same number.  Returns 1 and sets
 * *found to the number, or returns 0 and sets *found to the next number.
 */
static int
crit_find(
	struct ir_module *m,
	const char *name,
	unsigned *found)
{
	struct ir_symbol *text;
	uint32_t string;
	unsigned n;

	/* Walks the caches in order; each is the one for its name or not. */
	n = 0;
	while (crit_symbol(m, CRIT_CACHE, n) != IR_NONE) {
		string = crit_symbol(m, CRIT_NAME, n);
		if (name == NULL) {
			/* The unnamed critical is the cache without a string. */
			if (string == IR_NONE) {
				*found = n;
				return 1;
			}
		} else if (string != IR_NONE) {
			/* A named one is the cache whose string is the name and its NUL. */
			text = ir_symbol_at(m, string);
			if (text->data != NULL && zc_buf_equal(&text->data->bytes, name, strlen(name) + 1)) {
				*found = n;
				return 1;
			}
		}

		n++;
	}

	*found = n;
	return 0;
}

/*
 * Makes the cache object of number n and, for a named critical, the string
 * object of its name.
 */
static void
crit_make(
	struct ir_module *m,
	const char *name,
	unsigned n)
{
	struct zc_buf text;
	struct ir_symbol *symbol;
	struct ir_data *data;
	uint32_t number;
	unsigned size;
	size_t length;

	/* The cache is a pointer-sized object of zero, which the runtime fills with its lock. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "%s%u", CRIT_CACHE, n);
	number = ir_symbol_get(m, (const char *)text.data, IR_SYM_OBJECT);
	size = m->target->size[ZC_CT_POINTER];
	ir_data_new(m, number, size, size);
	symbol = ir_symbol_at(m, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 0;
	symbol->discardable = 0;

	/* An unnamed critical has no string object. */
	if (name == NULL) {
		zc_buf_free(&text);
		return;
	}

	/* The string object holds the name and its NUL and nothing writes it. */
	zc_buf_reset(&text);
	zc_buf_printf(&text, "%s%u", CRIT_NAME, n);
	number = ir_symbol_get(m, (const char *)text.data, IR_SYM_OBJECT);
	zc_buf_free(&text);
	length = strlen(name) + 1;
	data = ir_data_new(m, number, length, 1);
	zc_buf_append(&data->bytes, name, length);
	symbol = ir_symbol_at(m, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 1;
	symbol->string_literal = 1;
	symbol->discardable = 0;
}

/*
 * Returns the number of the cache object of a critical name, making the
 * objects when make is 1 and there are none for the name.
 *
 * An exit (make 0) for a name with no cache is an internal error.
 */
static uint32_t
crit_cache(
	struct ir_builder *b,
	const char *name,
	int make)
{
	unsigned n;

	/* Uses the cache of an earlier enter of the name. */
	if (!crit_find(b->module, name, &n)) {
		if (!make)
			zc_internal_error(__FILE__, __LINE__, "critical exit without an enter for this name");

		crit_make(b->module, name, n);
	}

	return crit_symbol(b->module, CRIT_CACHE, n);
}

/*
 * Emits the call that gives the thread number.
 *
 * Returns the I32 result register.
 */
ir_vreg
om_thread_num(
	struct ir_builder *b)
{
	/* The builder has a block, then the runtime says the number. */
	om_builder_ready(b);
	return om_rt_call(b, OM_RT_THREAD_NUM, NULL, 0);
}

/*
 * Emits a barrier.
 *
 * Procedure referenced: [OMP52] 15.3.1 (barrier: every thread of the team
 * waits for the others).
 */
void
om_barrier(
	struct ir_builder *b)
{
	om_builder_ready(b);
	om_rt_call(b, OM_RT_BARRIER, NULL, 0);
}

/*
 * Emits a flush.
 *
 * Procedure referenced: [OMP52] 15.8.5 (a flush without a list orders every
 * memory access, which a sequentially consistent fence does).
 */
void
om_flush(
	struct ir_builder *b)
{
	om_builder_ready(b);
	ir_emit_fence(b, IR_ORDER_SEQ_CST, 0);
}

/*
 * Emits the start of a single construct.
 *
 * Returns the I32 result register: 1 in the thread that runs the block.
 *
 * Procedure referenced: [OMP52] 11.1 (single: one thread of the team runs
 * the block).
 */
ir_vreg
om_single_begin(
	struct ir_builder *b)
{
	om_builder_ready(b);
	return om_rt_call(b, OM_RT_WS_SINGLE, NULL, 0);
}

/*
 * Emits the end of a worksharing construct.
 *
 * Procedure referenced: [OMP52] 15.3.2 (the implicit barrier at the end of
 * a worksharing construct) and 15.6 (nowait removes it).
 */
void
om_ws_end(
	struct ir_builder *b,
	int nowait)
{
	struct ir_operand args[1];

	/* The flag says whether the barrier is left out. */
	om_builder_ready(b);
	args[0] = ir_opd_imm(nowait ? OM_WS_NOWAIT : 0);
	om_rt_call(b, OM_RT_WS_END, args, 1);
}

/*
 * Emits the entry of a critical construct.
 *
 * Procedure referenced: [OMP52] 15.2 (critical: one lock per name, the
 * unnamed critical has one of its own).
 */
void
om_critical_enter(
	struct ir_builder *b,
	const char *name)
{
	struct ir_operand args[2];
	uint32_t cache;
	uint32_t string;
	ir_vreg address;
	unsigned n;

	/* The objects for the name, made at the first enter. */
	om_builder_ready(b);
	cache = crit_cache(b, name, 1);

	/* The address of the cache, and of the name or a null pointer. */
	address = ir_emit_globaladdr(b, cache, 0);
	args[0] = ir_opd_vreg(address);
	if (name == NULL) {
		args[1] = ir_opd_imm(0);
	} else {
		crit_find(b->module, name, &n);
		string = crit_symbol(b->module, CRIT_NAME, n);
		args[1] = ir_opd_vreg(ir_emit_globaladdr(b, string, 0));
	}

	om_rt_call(b, OM_RT_CRITICAL_ENTER, args, 2);
}

/*
 * Emits the exit of a critical construct.
 */
void
om_critical_exit(
	struct ir_builder *b,
	const char *name)
{
	struct ir_operand args[1];
	uint32_t cache;

	/* The cache of the enter, whose address the runtime is told. */
	om_builder_ready(b);
	cache = crit_cache(b, name, 0);
	args[0] = ir_opd_vreg(ir_emit_globaladdr(b, cache, 0));
	om_rt_call(b, OM_RT_CRITICAL_EXIT, args, 1);
}

/*
 * Emits the exchange of copyprivate.
 */
ir_vreg
om_copyprivate(
	struct ir_builder *b,
	struct ir_operand own,
	struct ir_operand executed)
{
	ZC_UNUSED_PARAMETER(b);
	ZC_UNUSED_PARAMETER(own);
	ZC_UNUSED_PARAMETER(executed);

	ZC_STUB();
	return 0;
}
