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

static void build_basic_types(struct fe_ctx *ctx);
static void build_va_list_type(struct fe_ctx *ctx);
static struct fe_type *basic_node(struct fe_ctx *ctx, enum fe_type_kind kind);
static void va_list_member(struct fe_member *members, unsigned index, const char *name, const struct fe_type *type);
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
	/* Everything off, which is C89 with the extensions accepted silently. */
	memset(options, 0, sizeof(*options));
	options->standard = FE_STD_C89;

	/* _Bool is accepted in C89 as an extension unless a test turns it off. */
	options->allow_bool = 1;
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
	/* Starts from a context with nothing in it, which borrows the options, the preprocessor, the module and the sink. */
	memset(ctx, 0, sizeof(*ctx));
	ctx->options = options;
	ctx->diag = diag;
	ctx->target = module->target;
	ctx->pp = pp;
	ctx->module = module;

	/* The arena holds the types, the syntax tree and the symbols until the translation ends. */
	zc_arena_init(&ctx->arena, 0);

	/* The token source reads the preprocessor's output. */
	fe_lexer_init(&ctx->lexer, pp, &ctx->arena, ctx->target, options, diag);

	/* The tables of identifiers with linkage and of the file-scope objects and functions start empty. */
	zc_hash_init(&ctx->entities);
	zc_vec_init(&ctx->file_symbols, sizeof(struct fe_symbol *));

	/* The types every declaration needs, then the target's va_list. */
	build_basic_types(ctx);
	build_va_list_type(ctx);

	/* Opens the file scope, where the external declarations go. */
	fe_scope_push(ctx, FE_SCOPE_FILE);

	/* Succeeded: the context is ready for the parser. */
	return 0;
}

/*
 * Frees a translation context and everything in its arena.
 */
void
fe_ctx_free(
	struct fe_ctx *ctx)
{
	/* Closes the scopes that are still open, innermost first. */
	while (ctx->scope != NULL && ctx->scope != ctx->file_scope)
		fe_scope_pop(ctx);

	/* Frees the file scope's tables; the symbols are in the arena. */
	if (ctx->file_scope != NULL) {
		zc_hash_free(&ctx->file_scope->ordinary);
		zc_hash_free(&ctx->file_scope->tags);
		ctx->file_scope = NULL;
		ctx->scope = NULL;
	}

	/* Frees the context's own tables and then everything in the arena. */
	zc_hash_free(&ctx->entities);
	zc_vec_free(&ctx->file_symbols);
	zc_arena_free(&ctx->arena);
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
	unsigned long bit;
	int reserved_spelling;

	/* A system header may use any extension. */
	if (from_system_header != 0)
		return;

	/* A caller that has no word for the construct gets a general one. */
	if (name == NULL)
		name = "this construct";

	/* The later standards take some of these into the language; their tables are filled when those standards are supported. */
	if (ctx->options->standard != FE_STD_C89)
		return;

	/* Only -pedantic and -pedantic-errors ask for a diagnostic. */
	if (ctx->options->pedantic == 0 && ctx->options->pedantic_errors == 0)
		return;

	/* A reserved spelling (starting with two underscores) is never in conflict with the standard, and neither are the extensions that exist only in reserved spellings. */
	reserved_spelling = 0;
	if (extension == FE_EXT_RESTRICT || extension == FE_EXT_ATTRIBUTE ||
	    extension == FE_EXT_BUILTIN || extension == FE_EXT_EXTENSION)
		reserved_spelling = 1;

	if (name != NULL && name[0] == '_' && name[1] == '_')
		reserved_spelling = 1;

	if (reserved_spelling != 0)
		return;

	/* With -pedantic-errors every use is an error. */
	if (ctx->options->pedantic_errors != 0) {
		zc_error(ctx->diag, loc, "ISO C90 does not support %s", name);
		return;
	}

	/* With -pedantic each kind of extension is warned about once. */
	bit = 1UL << extension;
	if ((ctx->extension_warned & bit) != 0)
		return;

	ctx->extension_warned |= bit;
	zc_warning(ctx->diag, loc, "ISO C90 does not support %s", name);
}

/* Builds the shared basic types and the target-dependent ones. */
static void
build_basic_types(
	struct fe_ctx *ctx)
{
	const struct zc_target *target;
	unsigned kind;
	enum fe_type_kind wchar_kind;

	/* One unqualified node for each basic kind, shared by every declaration. */
	for (kind = (unsigned)FE_TY_VOID; kind <= (unsigned)FE_TY_LDOUBLE; kind++)
		ctx->basic[kind] = basic_node(ctx, (enum fe_type_kind)kind);

	for (kind = (unsigned)FE_TY_COMPLEX_FLOAT; kind <= (unsigned)FE_TY_COMPLEX_LDOUBLE; kind++)
		ctx->basic[kind] = basic_node(ctx, (enum fe_type_kind)kind);

	/* sizeof gives unsigned long and a pointer difference gives long; the targets are LP64. */
	ctx->size_type = ctx->basic[FE_TY_ULONG];
	ctx->ptrdiff_type = ctx->basic[FE_TY_LONG];

	/* wchar_t is the integer type the target names, signed or unsigned as the target says. */
	target = ctx->target;
	switch (target->wchar_type) {
	case ZC_CT_SHORT:
		wchar_kind = FE_TY_SHORT;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_USHORT;
		break;

	case ZC_CT_LONG:
		wchar_kind = FE_TY_LONG;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_ULONG;
		break;

	default:
		wchar_kind = FE_TY_INT;
		if (target->wchar_is_signed == 0)
			wchar_kind = FE_TY_UINT;
		break;
	}

	ctx->wchar_type = ctx->basic[wchar_kind];
}

/* Builds the target's va_list type. */
static void
build_va_list_type(
	struct fe_ctx *ctx)
{
	struct fe_member members[5];
	struct fe_record *record;
	const struct fe_type *void_pointer;
	const struct fe_type *unsigned_int;
	const struct fe_type *plain_int;
	struct zc_loc no_place;
	int status;

	/* The parts every layout is made of. */
	void_pointer = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	unsigned_int = ctx->basic[FE_TY_UINT];
	plain_int = ctx->basic[FE_TY_INT];
	memset(members, 0, sizeof(members));
	memset(&no_place, 0, sizeof(no_place));

	/* riscv64 passes the variable arguments through one pointer into the stack. */
	if (ctx->target->arch == ZC_ARCH_RISCV64) {
		ctx->va_list_type = void_pointer;
		return;
	}

	/* arm64 keeps the stack position and the tops and offsets of the two register save areas. */
	if (ctx->target->arch == ZC_ARCH_ARM64) {
		va_list_member(members, 0, "__stack", void_pointer);
		va_list_member(members, 1, "__gr_top", void_pointer);
		va_list_member(members, 2, "__vr_top", void_pointer);
		va_list_member(members, 3, "__gr_offs", plain_int);
		va_list_member(members, 4, "__vr_offs", plain_int);
		record = fe_record_new(ctx, FE_TY_STRUCT, NULL, &no_place);
		status = fe_record_complete(ctx, record, members, 5);
		if (status != 0)
			zc_internal_error(__FILE__, __LINE__, "the va_list type of arm64 cannot be laid out");

		ctx->va_list_type = record->type;
		return;
	}

	/* x86_64 keeps the offsets of the next register arguments and the two areas; the type is an array of one such struct. */
	va_list_member(members, 0, "gp_offset", unsigned_int);
	va_list_member(members, 1, "fp_offset", unsigned_int);
	va_list_member(members, 2, "overflow_arg_area", void_pointer);
	va_list_member(members, 3, "reg_save_area", void_pointer);
	record = fe_record_new(ctx, FE_TY_STRUCT, NULL, &no_place);
	status = fe_record_complete(ctx, record, members, 4);
	if (status != 0)
		zc_internal_error(__FILE__, __LINE__, "the va_list type of x86_64 cannot be laid out");

	ctx->va_list_type = fe_type_array(ctx, record->type, 1, 1);
}

/* Returns a new unqualified node of a basic kind in the arena. */
static struct fe_type *
basic_node(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	struct fe_type *type;

	/* The node is its own plain version. */
	type = zc_arena_alloc(&ctx->arena, sizeof(*type), 8);
	type->kind = kind;
	type->unqualified = type;

	/* Succeeded: the new node. */
	return type;
}

/* Fills the member at index of a va_list struct with a name and a type; the layout gives the offset. */
static void
va_list_member(
	struct fe_member *members,
	unsigned index,
	const char *name,
	const struct fe_type *type)
{
	struct fe_member *member;

	/* The offset is left to the layout. */
	member = &members[index];
	member->name = name;
	member->type = type;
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
