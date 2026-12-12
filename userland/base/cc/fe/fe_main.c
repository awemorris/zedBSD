/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The flow of one translation: the context with its basic types and the
 * target's va_list type, the external declarations, the completion of
 * tentative definitions (C90 6.7.2), the IR of the kept function bodies,
 * the unused-symbol warnings, and the diagnostics of extensions.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static void build_basic_types(struct fe_ctx *ctx);
ZC_STUB_STATIC static void build_va_list_type(struct fe_ctx *ctx);
ZC_STUB_STATIC static int finish_translation_unit(struct fe_ctx *ctx);
ZC_STUB_STATIC static int finish_object(struct fe_ctx *ctx, struct fe_symbol *entity);
ZC_STUB_STATIC static int emit_functions(struct fe_ctx *ctx);
ZC_STUB_STATIC static void warn_unused(struct fe_ctx *ctx);

/*
 * Sets the default options: C89 with the E1 extensions accepted silently, _Bool accepted, no -Wall, everything else 0.
 */
void
fe_options_init(
	struct fe_options *options)
{
	ZC_UNUSED_PARAMETER(options);

	ZC_STUB();
}

/*
 * Translates one translation unit from pp into module.
 */
int
fe_translate(
	const struct fe_options *options,
	struct pp_state *pp,
	struct ir_module *module,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/*
 * Initializes a translation context: arena, lexer, basic types, va_list type and file scope: 0, or -1 after a diagnostic.
 */
int
fe_ctx_init(
	struct fe_ctx *ctx,
	const struct fe_options *options,
	struct pp_state *pp,
	struct ir_module *module,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/*
 * Frees a translation context and everything in its arena.
 */
void
fe_ctx_free(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/*
 * Extension use: nothing, warning, or error per options; never diagnosed in a system header.
 */
void
fe_extension(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	int from_system_header,
	unsigned extension,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(from_system_header);
	ZC_UNUSED_PARAMETER(extension);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
}

/* Builds the shared basic types and the target-dependent ones. */
ZC_STUB_STATIC static void
build_basic_types(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Builds the target's va_list type. */
ZC_STUB_STATIC static void
build_va_list_type(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Completes tentative definitions and generates the IR of the kept functions. */
ZC_STUB_STATIC static int
finish_translation_unit(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Tentative definitions (6.7.2) */
ZC_STUB_STATIC static int
finish_object(
	struct fe_ctx *ctx,
	struct fe_symbol *entity)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(entity);

	ZC_STUB();
	return 0;
}

/* IR for the kept function bodies. */
ZC_STUB_STATIC static int
emit_functions(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Warns about unused static functions and objects under -Wall. */
ZC_STUB_STATIC static void
warn_unused(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}
