/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GOT and PLT, and the dynamic sections of a PIE or shared object:
 * .dynsym in the order of the globals, .dynstr, the System V .hash, the
 * .rela.dyn and .rela.plt tables, and .dynamic.
 *
 * The run-time loader binds every symbol at load time, so the PLT is a
 * list of indirect jumps through GOT slots, with no lazy resolver, and the
 * GOT is one .got section.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/*
 * The size of one GOT slot, an address.
 */
#define LK_GOT_SLOT_SIZE	8U

ZC_STUB_STATIC static void choose_dynamic_symbols(struct lk_ctx *ctx);
static uint64_t got_static_value(const struct lk_ctx *ctx, const struct lk_got_entry *entry);
ZC_STUB_STATIC static uint32_t add_dynstr(struct zc_buf *table, const char *text);
ZC_STUB_STATIC static uint32_t bucket_count_for(uint32_t symbol_count);
ZC_STUB_STATIC static void build_hash(struct lk_ctx *ctx);
ZC_STUB_STATIC static void build_dynsym(struct lk_ctx *ctx);
ZC_STUB_STATIC static size_t got_entry_relocation_count(const struct lk_ctx *ctx, const struct lk_got_entry *entry);
ZC_STUB_STATIC static void fill_got_dynamic(struct lk_ctx *ctx, struct zc_vec *relocations);
ZC_STUB_STATIC static void fill_plt(struct lk_ctx *ctx);
ZC_STUB_STATIC static void write_rela_tables(struct lk_ctx *ctx, struct zc_vec *got_relocations);
ZC_STUB_STATIC static size_t dynamic_entry_count(const struct lk_ctx *ctx);
ZC_STUB_STATIC static void build_dynamic(struct lk_ctx *ctx);
ZC_STUB_STATIC static void put_dynamic_entry(unsigned char *place, int64_t tag, uint64_t value);

/*
 * Sizes .got (8 bytes per reserved slot) and .plt (one entry size per entry), for every kind of output.
 *
 * A static executable has no PLT entry, so only .got matters there.
 */
void
lk_got_prepare(
	struct lk_ctx *ctx)
{
	struct lk_output_section *got;
	struct lk_output_section *plt;

	/* The table exists when some slot is reserved, or when something names its start. */
	if (ctx->got.count != 0 || ctx->got_referenced != 0) {
		got = lk_output_section_get(ctx, ".got", ZC_SHT_PROGBITS, ZC_SHF_WRITE | ZC_SHF_ALLOC, LK_RANK_GOT);
		got->align = LK_GOT_SLOT_SIZE;
		got->synthetic = 1;
		got->size = (uint64_t)ctx->got.count * LK_GOT_SLOT_SIZE;
	}

	/* The jump table exists when some symbol has an entry. */
	if (ctx->plt.count != 0) {
		plt = lk_output_section_get(ctx, ".plt", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_PLT);
		plt->align = 16;
		plt->synthetic = 1;
		plt->size = (uint64_t)ctx->plt.count * ctx->ops->plt_entry_size;
	}
}

/*
 * Writes every GOT slot of a static executable from its final value (no relocations).
 */
void
lk_got_fill_static(
	struct lk_ctx *ctx)
{
	const struct lk_got_entry *entry;
	unsigned char *place;
	uint64_t value;
	size_t index;

	/* Without slots there is nothing to write. */
	if (ctx->got.count == 0)
		return;
	if (ctx->s_got == NULL)
		zc_internal_error(__FILE__, __LINE__, "the GOT has slots but no .got");

	/* Writes each slot where layout put it. */
	for (index = 0;
	     index < ctx->got.count;
	     index++) {
		entry = zc_vec_at(&ctx->got, index);
		value = got_static_value(ctx, entry);
		place = lk_image_at(ctx, lk_got_slot_address(ctx, (uint32_t)index));
		zc_put_le(place, value, LK_GOT_SLOT_SIZE);
	}
}

/*
 * Sizes the dynamic sections of a PIE or shared object: .interp, .dynsym, .dynstr, .hash, .rela.dyn, .rela.plt and .dynamic.
 */
int
lk_dynamic_prepare(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Fills the dynamic sections, the GOT and the PLT of a PIE or shared object, with their dynamic relocations.
 */
int
lk_dynamic_finish(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Returns the System V ELF hash of a symbol name (gABI "Hash Table").
 */
uint32_t
lk_sysv_hash(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Chooses the symbols of .dynsym in the order of the globals. */
ZC_STUB_STATIC static void
choose_dynamic_symbols(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* EXEC column of the GOT table: S, tp offset or 0. */
static uint64_t
got_static_value(
	const struct lk_ctx *ctx,
	const struct lk_got_entry *entry)
{
	uint64_t address;
	int64_t offset;

	/* What a slot holds in a static executable depends on what it stands for. */
	switch (entry->kind) {
	case LK_GOT_ADDRESS:
		/* The symbol's address; an undefined weak symbol has none, which is 0. */
		address = lk_symbol_address(ctx, entry->symbol);
		return address;

	case LK_GOT_TLS_TPOFF:
		/* The symbol's offset from the thread pointer, a constant once the layout is fixed. */
		offset = lk_tls_tp_offset(ctx, lk_symbol_address(ctx, entry->symbol));
		return (uint64_t)offset;

	case LK_GOT_ZERO:
		/* The second word of a pair has nothing in it. */
		return 0;

	case LK_GOT_PLT:
	case LK_GOT_TLS_MODULE:
	case LK_GOT_TLS_DTPOFF:
	case LK_GOT_TLS_LD_MODULE:
		/* These need the run-time loader; a static executable never reserves them. */
		break;
	}

	/* A slot the static link cannot fill is a bug of the scan. */
	zc_internal_error(__FILE__, __LINE__, "a GOT slot of a static executable needs the run-time loader");
	return 0;
}

/* Appends a name to .dynstr and returns its offset. */
ZC_STUB_STATIC static uint32_t
add_dynstr(
	struct zc_buf *table,
	const char *text)
{
	ZC_UNUSED_PARAMETER(table);
	ZC_UNUSED_PARAMETER(text);

	ZC_STUB();
	return 0;
}

/* Returns the bucket count of .hash for a symbol count. */
ZC_STUB_STATIC static uint32_t
bucket_count_for(
	uint32_t symbol_count)
{
	ZC_UNUSED_PARAMETER(symbol_count);

	ZC_STUB();
	return 0;
}

/* Builds the System V hash table. */
ZC_STUB_STATIC static void
build_hash(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Writes the dynamic symbol table. */
ZC_STUB_STATIC static void
build_dynsym(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Returns how many dynamic relocations one GOT slot needs. */
ZC_STUB_STATIC static size_t
got_entry_relocation_count(
	const struct lk_ctx *ctx,
	const struct lk_got_entry *entry)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(entry);

	ZC_STUB();
	return 0;
}

/* PIE and SHARED columns: slot contents and their relocations. */
ZC_STUB_STATIC static void
fill_got_dynamic(
	struct lk_ctx *ctx,
	struct zc_vec *relocations)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(relocations);

	ZC_STUB();
}

/* Ops->write_plt_entry  entry. */
ZC_STUB_STATIC static void
fill_plt(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Writes .rela.dyn and .rela.plt. */
ZC_STUB_STATIC static void
write_rela_tables(
	struct lk_ctx *ctx,
	struct zc_vec *got_relocations)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(got_relocations);

	ZC_STUB();
}

/* Returns the number of .dynamic entries the output needs. */
ZC_STUB_STATIC static size_t
dynamic_entry_count(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Writes the .dynamic entries. */
ZC_STUB_STATIC static void
build_dynamic(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Writes one .dynamic entry. */
ZC_STUB_STATIC static void
put_dynamic_entry(
	unsigned char *place,
	int64_t tag,
	uint64_t value)
{
	ZC_UNUSED_PARAMETER(place);
	ZC_UNUSED_PARAMETER(tag);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}
