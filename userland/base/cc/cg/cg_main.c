/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The whole module through a code generator: which symbols to write (a
 * discardable internal definition only when something written refers to
 * it), each function through lowering, allocation, frame layout and
 * emission, and each object's data.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

ZC_STUB_STATIC static int compile_function(const struct ir_module *module, const struct cg_target_ops *ops, uint32_t symbol, int optimize, struct zc_buf *out, struct zc_diag *diag);
ZC_STUB_STATIC static void mark_referenced(const struct ir_module *module, unsigned char *referenced);
ZC_STUB_STATIC static void mark_from_func(const struct ir_module *module, const struct ir_func *func, unsigned char *referenced, struct zc_vec *worklist);
ZC_STUB_STATIC static void mark_from_data(const struct ir_module *module, const struct ir_data *data, unsigned char *referenced, struct zc_vec *worklist);

/*
 * Returns the code generator of arch, or NULL when the tools have none for it.
 *
 * Each case is filled in by its target.
 */
const struct cg_target_ops *
cg_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the code generator of the CPU. */
	switch (arch) {
	case ZC_ARCH_X86_64:
		ZC_STUB();
		return NULL;

	case ZC_ARCH_ARM64:
		ZC_STUB();
		return NULL;

	case ZC_ARCH_RISCV64:
		ZC_STUB();
		return NULL;
	}

	/* An architecture without a code generator. */
	return NULL;
}

/*
 * Compiles a verified module to assembly text with the module target's code generator: 0, or -1 after a diagnostic.
 */
int
cg_compile(
	const struct ir_module *module,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(optimize);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/*
 * 0, or -1.
 */
int
cg_compile_with(
	const struct ir_module *module,
	const struct cg_target_ops *ops,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(optimize);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Compiles one IR function to text through lowering, allocation, frame layout and emission. */
ZC_STUB_STATIC static int
compile_function(
	const struct ir_module *module,
	const struct cg_target_ops *ops,
	uint32_t symbol,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(optimize);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Referenced discardable definitions. */
ZC_STUB_STATIC static void
mark_referenced(
	const struct ir_module *module,
	unsigned char *referenced)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(referenced);

	ZC_STUB();
}

/* Marks the discardable definitions one function refers to. */
ZC_STUB_STATIC static void
mark_from_func(
	const struct ir_module *module,
	const struct ir_func *func,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(referenced);
	ZC_UNUSED_PARAMETER(worklist);

	ZC_STUB();
}

/* Marks the discardable definitions one object's data refers to. */
ZC_STUB_STATIC static void
mark_from_data(
	const struct ir_module *module,
	const struct ir_data *data,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(data);
	ZC_UNUSED_PARAMETER(referenced);
	ZC_UNUSED_PARAMETER(worklist);

	ZC_STUB();
}
