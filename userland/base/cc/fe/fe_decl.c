/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declarations (C90 6.5, 6.7): declaration specifiers, declarators and type
 * names, struct, union and enum specifiers, function definitions in both
 * the prototype and the old identifier-list form, linkage and
 * redeclaration, and _Static_assert.
 *
 * A declarator is read as written (pointers, a name or a nested declarator,
 * suffixes) and then turned into a type from the inside out.  The
 * typedef-name rule decides whether an identifier starts a declaration.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * The type-specifier words a declaration-specifiers sequence counts.
 */
enum fe_spec_word {
	FE_SPEC_VOID, FE_SPEC_CHAR, FE_SPEC_SHORT, FE_SPEC_INT, FE_SPEC_LONG,
	FE_SPEC_FLOAT, FE_SPEC_DOUBLE, FE_SPEC_SIGNED, FE_SPEC_UNSIGNED, FE_SPEC_BOOL,
	FE_SPEC_COMPLEX,		/* C99 _Complex */
	FE_SPEC_COUNT
};

/*
 * What a declaration-specifiers sequence said, before it becomes a type.
 */
struct fe_declspec {
	enum fe_storage storage;
	unsigned storage_count;		/* more than one is an error (6.5.1) */
	unsigned quals;
	int is_inline;
	int is_noreturn;		/* C11 _Noreturn */
	int is_thread_local;		/* C11 _Thread_local */
	unsigned alignas;		/* C11 _Alignas: largest requested alignment, 0 none */
	unsigned counts[FE_SPEC_COUNT];	/* how many times each type-specifier word appeared */
	const struct fe_type *named;	/* struct/union/enum specifier, typedef-name, or __builtin_va_list */
	int has_type_word;		/* any type specifier seen (decides the typedef-name rule) */
	struct fe_attrs attrs;
	struct zc_loc loc;
};

/*
 * The kinds of derivation a declarator writes.
 */
enum fe_derive_kind {
	FE_DERIVE_POINTER, FE_DERIVE_ARRAY, FE_DERIVE_FUNCTION
};

/*
 * One derivation step written in a declarator.
 */
struct fe_derive {
	enum fe_derive_kind kind;
	unsigned quals;			/* POINTER */
	struct fe_expr *length;		/* ARRAY; NULL for [] */
	struct fe_func_info *func;	/* FUNCTION */
	struct fe_symbol **param_symbols;	/* FUNCTION in a definition: the parameter objects */
	const char **identifiers;	/* FUNCTION with an identifier list (old style) */
	struct zc_loc *identifier_locs;
	unsigned identifier_count;
	struct fe_scope *prototype_scope;	/* FUNCTION: kept open for a definition, else NULL */
	struct zc_loc loc;
};

/*
 * A parsed declarator: pointers, then a name or a nested declarator, then
 * suffixes.
 */
struct fe_declarator {
	const char *name;		/* NULL when abstract */
	struct zc_loc loc;
	struct fe_derive *pointers;	/* left to right as written */
	unsigned pointer_count;
	struct fe_declarator *inner;	/* parenthesized declarator, or NULL */
	struct fe_derive *suffixes;	/* left to right as written */
	unsigned suffix_count;
	struct fe_attrs attrs;
};

ZC_STUB_STATIC static int parse_external_declaration(struct fe_ctx *ctx);
ZC_STUB_STATIC static int parse_declspec(struct fe_ctx *ctx, struct fe_declspec *spec, int allow_storage, int allow_implicit);
ZC_STUB_STATIC static const struct fe_type *declspec_type(struct fe_ctx *ctx, struct fe_declspec *spec);
ZC_STUB_STATIC static const struct fe_type *parse_struct_or_union(struct fe_ctx *ctx, enum fe_type_kind kind);
ZC_STUB_STATIC static int parse_member_declarations(struct fe_ctx *ctx, struct fe_record *record);
ZC_STUB_STATIC static const struct fe_type *parse_enum(struct fe_ctx *ctx);
ZC_STUB_STATIC static struct fe_declarator *parse_declarator(struct fe_ctx *ctx, int allow_abstract, int allow_named);
ZC_STUB_STATIC static int parse_pointers(struct fe_ctx *ctx, struct fe_declarator *declarator);
ZC_STUB_STATIC static int parse_suffixes(struct fe_ctx *ctx, struct fe_declarator *declarator);
ZC_STUB_STATIC static int parse_parameters(struct fe_ctx *ctx, struct fe_derive *derive);
ZC_STUB_STATIC static int nested_declarator_follows(struct fe_ctx *ctx, int allow_abstract);
ZC_STUB_STATIC static const struct fe_type *declarator_type(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_type *base);
ZC_STUB_STATIC static const struct fe_type *apply_derive(struct fe_ctx *ctx, const struct fe_derive *derive, const struct fe_type *base);
ZC_STUB_STATIC static const struct fe_type *adjust_parameter_type(struct fe_ctx *ctx, const struct fe_type *type);
ZC_STUB_STATIC static struct fe_derive *declarator_function(const struct fe_declarator *declarator);
ZC_STUB_STATIC static struct fe_symbol *declare(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_declarator *declarator, const struct fe_type *type, int is_definition, int has_initializer);
ZC_STUB_STATIC static enum fe_linkage decide_linkage(struct fe_ctx *ctx, enum fe_storage storage, int is_function, const char *name, struct fe_symbol **prior);
ZC_STUB_STATIC static int redeclare(struct fe_ctx *ctx, struct fe_symbol *prior, struct fe_symbol *entity, const struct fe_type *type, const struct zc_loc *loc);
ZC_STUB_STATIC static int parse_init_declarators(struct fe_ctx *ctx, struct fe_declspec *spec, struct fe_declarator *first, struct zc_vec *locals);
ZC_STUB_STATIC static int parse_function_definition(struct fe_ctx *ctx, struct fe_declspec *spec, struct fe_declarator *declarator);
ZC_STUB_STATIC static int parse_old_style_declarations(struct fe_ctx *ctx, struct fe_derive *derive);
ZC_STUB_STATIC static int parse_static_assert(struct fe_ctx *ctx);
ZC_STUB_STATIC static void skip_declaration(struct fe_ctx *ctx);
ZC_STUB_STATIC static int parse_alignas(struct fe_ctx *ctx, struct fe_declspec *spec);
ZC_STUB_STATIC static const struct fe_type *parse_atomic_specifier(struct fe_ctx *ctx);
ZC_STUB_STATIC static int parse_vla_suffix(struct fe_ctx *ctx, struct fe_derive *derive);
ZC_STUB_STATIC static int check_flexible_member(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
ZC_STUB_STATIC static int c99_inline_definition(struct fe_ctx *ctx, struct fe_symbol *symbol);

/*
 * External declarations until EOF; 0, or -1 when errors were reported.
 */
int
fe_parse_translation_unit(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return -1;
}

/*
 * Current token can begin declaration-specifiers.
 */
int
fe_is_declaration_start(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Token at distance begins a type-name (6.5.5).
 */
int
fe_is_type_name_start(
	struct fe_ctx *ctx,
	unsigned distance)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(distance);

	ZC_STUB();
	return 0;
}

/*
 * One block-scope declaration; appends struct fe_local_decl; 0 / -1.
 */
int
fe_parse_block_declaration(
	struct fe_ctx *ctx,
	struct zc_vec *locals)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(locals);

	ZC_STUB();
	return -1;
}

/*
 * 6.5.5; returns int after an error.
 */
const struct fe_type *
fe_parse_type_name(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses one external declaration or function definition. */
ZC_STUB_STATIC static int
parse_external_declaration(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Parses declaration specifiers, with or without storage classes. */
ZC_STUB_STATIC static int
parse_declspec(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	int allow_storage,
	int allow_implicit)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);
	ZC_UNUSED_PARAMETER(allow_storage);
	ZC_UNUSED_PARAMETER(allow_implicit);

	ZC_STUB();
	return 0;
}

/* The combinations of 6.5.2. */
ZC_STUB_STATIC static const struct fe_type *
declspec_type(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);

	ZC_STUB();
	return NULL;
}

/* Parses a struct or union specifier and its member list. */
ZC_STUB_STATIC static const struct fe_type *
parse_struct_or_union(
	struct fe_ctx *ctx,
	enum fe_type_kind kind)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return NULL;
}

/* Parses the member declarations of a struct or union. */
ZC_STUB_STATIC static int
parse_member_declarations(
	struct fe_ctx *ctx,
	struct fe_record *record)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);

	ZC_STUB();
	return 0;
}

/* Parses an enum specifier and its enumerators. */
ZC_STUB_STATIC static const struct fe_type *
parse_enum(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses a declarator, abstract or named as allowed. */
ZC_STUB_STATIC static struct fe_declarator *
parse_declarator(
	struct fe_ctx *ctx,
	int allow_abstract,
	int allow_named)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(allow_abstract);
	ZC_UNUSED_PARAMETER(allow_named);

	ZC_STUB();
	return NULL;
}

/* Parses the pointer part of a declarator. */
ZC_STUB_STATIC static int
parse_pointers(
	struct fe_ctx *ctx,
	struct fe_declarator *declarator)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(declarator);

	ZC_STUB();
	return 0;
}

/* Parses the array and function suffixes of a declarator. */
ZC_STUB_STATIC static int
parse_suffixes(
	struct fe_ctx *ctx,
	struct fe_declarator *declarator)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(declarator);

	ZC_STUB();
	return 0;
}

/* Parses a parameter type list or an identifier list. */
ZC_STUB_STATIC static int
parse_parameters(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(derive);

	ZC_STUB();
	return 0;
}

/* '(' starts a nested declarator, not parameters. */
ZC_STUB_STATIC static int
nested_declarator_follows(
	struct fe_ctx *ctx,
	int allow_abstract)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(allow_abstract);

	ZC_STUB();
	return 0;
}

/* Builds the type a declarator gives to base. */
ZC_STUB_STATIC static const struct fe_type *
declarator_type(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_type *base)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(declarator);
	ZC_UNUSED_PARAMETER(base);

	ZC_STUB();
	return NULL;
}

/* Applies one derivation step to a type. */
ZC_STUB_STATIC static const struct fe_type *
apply_derive(
	struct fe_ctx *ctx,
	const struct fe_derive *derive,
	const struct fe_type *base)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(derive);
	ZC_UNUSED_PARAMETER(base);

	ZC_STUB();
	return NULL;
}

/* Array/function to pointer. */
ZC_STUB_STATIC static const struct fe_type *
adjust_parameter_type(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/* The derivation that makes the outermost function type, or NULL. */
ZC_STUB_STATIC static struct fe_derive *
declarator_function(
	const struct fe_declarator *declarator)
{
	ZC_UNUSED_PARAMETER(declarator);

	ZC_STUB();
	return NULL;
}

/* Declares the identifier of a declarator in the current scope with its linkage. */
ZC_STUB_STATIC static struct fe_symbol *
declare(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_declarator *declarator,
	const struct fe_type *type,
	int is_definition,
	int has_initializer)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);
	ZC_UNUSED_PARAMETER(declarator);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(is_definition);
	ZC_UNUSED_PARAMETER(has_initializer);

	ZC_STUB();
	return NULL;
}

/* Decides an identifier's linkage from its storage class and prior declarations (C90 6.1.2.2) */
ZC_STUB_STATIC static enum fe_linkage
decide_linkage(
	struct fe_ctx *ctx,
	enum fe_storage storage,
	int is_function,
	const char *name,
	struct fe_symbol **prior)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(storage);
	ZC_UNUSED_PARAMETER(is_function);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(prior);

	ZC_STUB();
	return FE_LINK_NONE;
}

/* Checks a redeclaration against the prior one and merges the types. */
ZC_STUB_STATIC static int
redeclare(
	struct fe_ctx *ctx,
	struct fe_symbol *prior,
	struct fe_symbol *entity,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(prior);
	ZC_UNUSED_PARAMETER(entity);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return 0;
}

/* Parses the init-declarator list of a declaration. */
ZC_STUB_STATIC static int
parse_init_declarators(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	struct fe_declarator *first,
	struct zc_vec *locals)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);
	ZC_UNUSED_PARAMETER(first);
	ZC_UNUSED_PARAMETER(locals);

	ZC_STUB();
	return 0;
}

/* Parses a function definition's body and keeps it for code generation. */
ZC_STUB_STATIC static int
parse_function_definition(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	struct fe_declarator *declarator)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);
	ZC_UNUSED_PARAMETER(declarator);

	ZC_STUB();
	return 0;
}

/* Parses the parameter declarations of an old-style definition. */
ZC_STUB_STATIC static int
parse_old_style_declarations(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(derive);

	ZC_STUB();
	return 0;
}

/* Parses and checks a _Static_assert declaration. */
ZC_STUB_STATIC static int
parse_static_assert(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Error recovery to ';' or a balanced '}'. */
ZC_STUB_STATIC static void
skip_declaration(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Parses an _Alignas specifier (C11 6.7.5) */
ZC_STUB_STATIC static int
parse_alignas(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(spec);

	ZC_STUB();
	return 0;
}

/* Parses an _Atomic(type) specifier (C11 6.7.2.4) */
ZC_STUB_STATIC static const struct fe_type *
parse_atomic_specifier(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/* Parses a variable length array suffix and C99 array parameter qualifiers. */
ZC_STUB_STATIC static int
parse_vla_suffix(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(derive);

	ZC_STUB();
	return 0;
}

/* Checks the placement of a flexible array member. */
ZC_STUB_STATIC static int
check_flexible_member(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(record);
	ZC_UNUSED_PARAMETER(members);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/* Applies the C99 rules of inline definitions to a function. */
ZC_STUB_STATIC static int
c99_inline_definition(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}
