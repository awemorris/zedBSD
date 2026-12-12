/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Symbol resolution: strong definitions over weak over common, the first of
 * equals kept, COMDAT groups kept once, archive members pulled for strong
 * undefined references until nothing more is pulled, common symbols
 * allocated, the linker's own symbols defined when referenced, and the
 * undefined and export checks after the relocation scan.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static struct lk_symbol *symbol_get(struct lk_ctx *ctx, const char *name);
ZC_STUB_STATIC static struct lk_symbol *symbol_local(struct lk_ctx *ctx, struct lk_file *file, uint32_t index);
ZC_STUB_STATIC static int merge_definition(struct lk_ctx *ctx, struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
ZC_STUB_STATIC static void merge_reference(struct lk_symbol *symbol, struct lk_file *file, uint32_t index, const struct zc_obj_symbol *entry);
ZC_STUB_STATIC static void merge_visibility(struct lk_symbol *symbol, unsigned visibility);
ZC_STUB_STATIC static int apply_comdat(struct lk_ctx *ctx, struct lk_file *file);
ZC_STUB_STATIC static int add_shared_symbols(struct lk_ctx *ctx, struct lk_file *file);
ZC_STUB_STATIC static void allocate_commons(struct lk_ctx *ctx);
ZC_STUB_STATIC static int check_undefined(struct lk_ctx *ctx);
ZC_STUB_STATIC static int check_entry(struct lk_ctx *ctx);
ZC_STUB_STATIC static void define_synthetic(struct lk_ctx *ctx, const char *name);
ZC_STUB_STATIC static int is_c_identifier(const char *name);

/*
 * Adds one file's symbols to the table by the resolution rules: strong over weak over common, the first of equals kept, duplicates of strong definitions an error; COMDAT groups already kept are discarded.
 */
int
lk_symbols_add_file(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(file);

	ZC_STUB();
	return 0;
}

/*
 * Loads archive members that define a strongly referenced undefined symbol, again and again until none is loaded (every archive is one group).
 */
int
lk_resolve_archives(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Allocates COMMON symbols, defines the linker's symbols that are referenced, and checks the entry symbol.
 */
int
lk_symbols_finish(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Reports undefined symbols that are strongly referenced by a relocation the scan kept, and decides which symbols the dynamic symbol table needs.
 */
int
lk_symbols_check_undefined(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Returns the global symbol named name, or NULL.
 */
struct lk_symbol *
lk_symbol_lookup(
	const struct lk_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Shared output and default visibility and not -Bsymbolic.
 */
int
lk_symbol_is_preemptible(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Resolved at run time: shared definition, preemptible, or undefined in a dynamic output.
 */
int
lk_symbol_is_dynamic(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Defined in this output and bound here.
 */
int
lk_symbol_is_local_definition(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * STT_FUNC.
 */
int
lk_symbol_is_function(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether a symbol is undefined with only weak references (it resolves to 0).
 */
int
lk_symbol_is_undefined_weak(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Table lookup or create UNDEFINED. */
ZC_STUB_STATIC static struct lk_symbol *
symbol_get(
	struct lk_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/* Private symbol for an STB_LOCAL entry. */
ZC_STUB_STATIC static struct lk_symbol *
symbol_local(
	struct lk_ctx *ctx,
	struct lk_file *file,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(file);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/* The table above. */
ZC_STUB_STATIC static int
merge_definition(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(file);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* Records an undefined reference to a symbol. */
ZC_STUB_STATIC static void
merge_reference(
	struct lk_symbol *symbol,
	struct lk_file *file,
	uint32_t index,
	const struct zc_obj_symbol *entry)
{
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(file);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
}

/* Keeps the most constraining visibility of a symbol. */
ZC_STUB_STATIC static void
merge_visibility(
	struct lk_symbol *symbol,
	unsigned visibility)
{
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(visibility);

	ZC_STUB();
}

/* Discards the sections of COMDAT groups another file already kept. */
ZC_STUB_STATIC static int
apply_comdat(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(file);

	ZC_STUB();
	return 0;
}

/* Adds a shared object's dynamic symbols as shared definitions and references. */
ZC_STUB_STATIC static int
add_shared_symbols(
	struct lk_ctx *ctx,
	struct lk_file *file)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(file);

	ZC_STUB();
	return 0;
}

/* Allocates the COMMON symbols in the synthetic .bss. */
ZC_STUB_STATIC static void
allocate_commons(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Reports the undefined symbols that remain errors. */
ZC_STUB_STATIC static int
check_undefined(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Checks that the entry symbol is defined. */
ZC_STUB_STATIC static int
check_entry(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Only when referenced. */
ZC_STUB_STATIC static void
define_synthetic(
	struct lk_ctx *ctx,
	const char *name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
}

/* For __start_X / __stop_X. */
ZC_STUB_STATIC static int
is_c_identifier(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}
