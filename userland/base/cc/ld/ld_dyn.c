/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GOT and PLT, and the dynamic sections of a PIE or shared object:
 * .dynsym in the order of the globals, .dynstr, the System V .hash, the
 * .rela.dyn and .rela.plt tables (.rel.dyn and .rel.plt for a target whose
 * objects use REL), and .dynamic.  ld_version.c adds the tables of the
 * symbol versions.
 *
 * The entries follow the output's ELF form (class and byte order): an
 * Elf32 symbol is 16 bytes, an Elf32_Rel 8, an Elf32_Rela 12 and an
 * Elf32_Dyn 8; the Elf64 ones are 24, 16, 24 and 16.  A REL relocation has
 * no addend field: its addend lives in the word the relocation patches, so
 * the linker writes the addend there when it makes the relocation.  The
 * words of .hash are 4 bytes in every form, in the output's byte order.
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
#include "ld/ld_script.h"


/*
 * The size of a word of the System V hash table.
 */
#define LK_HASH_WORD_SIZE	4U

/*
 * The bucket counts the hash table may have.
 *
 * The gABI does not fix the number of buckets, so the table picks the smallest count not under half the number of symbols, which keeps the chains short and the output the same on every run.
 */
static const uint32_t hash_bucket_sizes[] = {
	1, 3, 17, 37, 67, 97, 131, 197, 263, 521, 1031, 2053, 4099, 8209, 16411, 32771, 65537
};

/*
 * What one GOT slot holds and the relocation it needs, worked out from the slot's kind and its symbol.
 *
 * The same plan sizes the relocation table before the layout and fills the slot after it, so the count and the contents cannot disagree.
 */
struct got_plan {
	uint64_t value;			/* the word the slot holds in the file */
	int has_relocation;		/* 1 when the slot has a relocation in the table of the data and GOT relocations */
	uint32_t type;			/* the relocation's type */
	struct lk_symbol *symbol;	/* the relocation's symbol, or NULL for symbol 0 */
	int64_t addend;			/* the relocation's addend (written into the slot instead when the entries have no addend field) */
};

static void choose_dynamic_symbols(struct lk_ctx *ctx);
static uint64_t got_static_value(const struct lk_ctx *ctx, const struct lk_got_entry *entry);
static uint32_t bucket_count_for(uint32_t symbol_count);
static void build_hash(struct lk_ctx *ctx);
static void build_dynsym(struct lk_ctx *ctx);
static size_t got_entry_relocation_count(const struct lk_ctx *ctx, const struct lk_got_entry *entry);
static void fill_got_dynamic(struct lk_ctx *ctx, struct zc_vec *relocations);
static void fill_plt(struct lk_ctx *ctx);
static void write_rela_tables(struct lk_ctx *ctx, struct zc_vec *got_relocations);
static size_t dynamic_entry_count(const struct lk_ctx *ctx);
static void build_dynamic(struct lk_ctx *ctx);
static void put_dynamic_entry(const struct lk_ctx *ctx, unsigned char *place, int64_t tag, uint64_t value);
static void plan_got_entry(const struct lk_ctx *ctx, const struct lk_got_entry *entry, struct got_plan *plan);
static int is_absolute_symbol(const struct lk_symbol *symbol);
static struct lk_output_section *find_output_by_rank(const struct lk_ctx *ctx, enum lk_section_rank rank);
static struct lk_output_section *make_dynamic_section(struct lk_ctx *ctx, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t entry_size, enum lk_section_rank rank, uint64_t size);
static uint32_t section_header_number(const struct lk_ctx *ctx, const struct lk_output_section *target);
static uint32_t dynsym_section_index(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static uint32_t needed_name_offset(const struct lk_ctx *ctx, size_t index);
static uint32_t soname_offset(const struct lk_ctx *ctx);
static uint32_t runpath_offset(const struct lk_ctx *ctx);
static uint32_t symbol_names_offset(const struct lk_ctx *ctx);
static unsigned char *section_bytes(struct lk_ctx *ctx, const struct lk_output_section *output);
static void put_rela(const struct lk_ctx *ctx, unsigned char *place, const struct lk_dyn_reloc *reloc);
static int uses_rel(const struct lk_ctx *ctx);
static unsigned dynsym_size(const struct lk_ctx *ctx);
static unsigned reloc_size(const struct lk_ctx *ctx);
static unsigned dynamic_size(const struct lk_ctx *ctx);
static unsigned table_align(const struct lk_ctx *ctx);
static void sort_relocations(struct lk_dyn_reloc *items, struct lk_dyn_reloc *scratch, size_t count, uint32_t relative);
static int relocation_precedes(const struct lk_dyn_reloc *left, const struct lk_dyn_reloc *right, uint32_t relative);
static size_t put_dynamic_tags(const struct lk_ctx *ctx, unsigned char *place);
static void emit_dynamic_tag(const struct lk_ctx *ctx, unsigned char *place, size_t *count, int64_t tag, uint64_t value);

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

	/* A linker script places the table as an input section of the linker's own; only its size is settled here, and a failure is reported. */
	if (ctx->script != NULL) {
		(void)lk_script_settle_got(ctx);
		return;
	}

	/* The table exists when some slot is reserved, or when something names its start. */
	if (ctx->got.count != 0 || ctx->got_referenced != 0) {
		got = lk_output_section_get(ctx, ".got", ZC_SHT_PROGBITS, ZC_SHF_WRITE | ZC_SHF_ALLOC, LK_RANK_GOT);
		got->align = lk_got_slot_size(ctx);
		got->synthetic = 1;
		got->size = (uint64_t)ctx->got.count * lk_got_slot_size(ctx);

		/* The 64-bit PowerPC table is never empty: its TOC base lies 0x8000 bytes into it, so it is at least a word, which also places the base on the table's alignment. */
		if (got->size == 0 && ctx->target->arch == ZC_ARCH_PPC64)
			got->size = lk_got_slot_size(ctx);
	}

	/* The jump table exists when some symbol has an entry. */
	if (ctx->plt.count != 0) {
		plt = lk_output_section_get(ctx, ".plt", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_PLT);
		plt->align = 16;
		plt->synthetic = 1;
		plt->size = (uint64_t)ctx->plt.count * lk_plt_entry_size(ctx);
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
	if (ctx->s_got == NULL && ctx->script_got == NULL)
		zc_internal_error(__FILE__, __LINE__, "the GOT has slots but no .got");

	/* Writes each slot where layout put it. */
	for (index = 0;
	     index < ctx->got.count;
	     index++) {
		entry = zc_vec_at(&ctx->got, index);
		value = got_static_value(ctx, entry);
		place = lk_image_at(ctx, lk_got_slot_address(ctx, (uint32_t)index));
		zc_put_endian(place, value, (unsigned)lk_got_slot_size(ctx), ctx->target->big_endian);
	}
}

/*
 * Sizes the dynamic sections of a PIE or shared object: .interp, .dynsym, .dynstr, .hash, .rela.dyn, .rela.plt and .dynamic (.rel.dyn and .rel.plt for a REL target).
 *
 * The strings and the hash table are made here, because they do not depend on any address; the other tables get their contents when the layout is known.
 */
int
lk_dynamic_prepare(
	struct lk_ctx *ctx)
{
	struct lk_output_section *section;
	struct lk_symbol *symbol;
	struct lk_file *file;
	const struct lk_got_entry *entry;
	const char *soname;
	const char *existing;
	const char **slot;
	size_t interpreter_length;
	size_t relocation_count;
	size_t index;
	size_t scan;
	int duplicate;
	int same;

	/* A static executable has no dynamic sections; the caller must not ask. */
	if (ctx->options->kind == LK_OUTPUT_EXEC)
		zc_internal_error(__FILE__, __LINE__, "dynamic sections were asked for a static executable");

	/* The program interpreter's path, in the executable the loader starts it through. */
	if (ctx->options->kind == LK_OUTPUT_PIE) {
		interpreter_length = strlen(ctx->options->interpreter) + 1U;
		section = make_dynamic_section(ctx, ".interp", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 1, 0, LK_RANK_INTERP, interpreter_length);
		zc_buf_puts(&section->contents, ctx->options->interpreter);
		zc_buf_putc(&section->contents, 0);
	}

	/* The shared objects the output needs at run time (not the ones --as-needed dropped), in the order they were named, each once. */
	for (index = 0;
	     index < ctx->files.count;
	     index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		if (file->kind != LK_FILE_SHARED || file->needed == 0)
			continue;
		soname = file->soname;
		duplicate = 0;
		for (scan = 0;
		     scan < ctx->needed.count;
		     scan++) {
			existing = *(const char **)zc_vec_at(&ctx->needed, scan);
			same = strcmp(existing, soname);
			if (same == 0)
				duplicate = 1;
		}
		if (duplicate != 0)
			continue;
		slot = zc_vec_push(&ctx->needed);
		*slot = soname;
	}

	/* The names the output imports and exports, in the order of the globals. */
	choose_dynamic_symbols(ctx);

	/* The string table: the empty name, the needed names, the object's own name and search path, then the symbols' names. */
	section = make_dynamic_section(ctx, ".dynstr", ZC_SHT_STRTAB, ZC_SHF_ALLOC, 1, 0, LK_RANK_DYNSTR, 0);
	zc_buf_putc(&section->contents, 0);
	for (index = 0;
	     index < ctx->needed.count;
	     index++)
		lk_dynstr_add(&section->contents, *(const char **)zc_vec_at(&ctx->needed, index));
	if (ctx->options->kind == LK_OUTPUT_SHARED && ctx->options->soname != NULL)
		lk_dynstr_add(&section->contents, ctx->options->soname);
	if (ctx->options->runpath != NULL)
		lk_dynstr_add(&section->contents, ctx->options->runpath);
	for (index = 1;
	     index < ctx->dynsyms.count;
	     index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->dynsyms, index);
		lk_dynstr_add(&section->contents, symbol->name);
	}
	section->size = section->contents.length;

	/* The symbol table, one entry for each chosen name and the null entry first. */
	make_dynamic_section(ctx, ".dynsym", ZC_SHT_DYNSYM, ZC_SHF_ALLOC, table_align(ctx), dynsym_size(ctx), LK_RANK_DYNSYM, (uint64_t)ctx->dynsyms.count * dynsym_size(ctx));

	/* The versions the script names, whose names go after the others in the string table. */
	if (ctx->versions != NULL)
		lk_version_make_tables(ctx);

	/* The hash table over those names. */
	make_dynamic_section(ctx, ".hash", ZC_SHT_HASH, ZC_SHF_ALLOC, table_align(ctx), LK_HASH_WORD_SIZE, LK_RANK_HASH, 0);
	build_hash(ctx);

	/* The relocations of the data words and of the GOT slots; the table exists only when there is one. */
	relocation_count = ctx->dyn_reserved;
	for (index = 0;
	     index < ctx->got.count;
	     index++) {
		entry = zc_vec_at(&ctx->got, index);
		relocation_count += got_entry_relocation_count(ctx, entry);
	}
	if (relocation_count != 0) {
		if (uses_rel(ctx) != 0)
			make_dynamic_section(ctx, ".rel.dyn", ZC_SHT_REL, ZC_SHF_ALLOC, table_align(ctx), reloc_size(ctx), LK_RANK_RELA_DYN, (uint64_t)relocation_count * reloc_size(ctx));
		else
			make_dynamic_section(ctx, ".rela.dyn", ZC_SHT_RELA, ZC_SHF_ALLOC, table_align(ctx), reloc_size(ctx), LK_RANK_RELA_DYN, (uint64_t)relocation_count * reloc_size(ctx));
	}

	/* The relocations of the PLT's slots, a table of their own whose address and size the dynamic table gives separately. */
	if (ctx->plt.count != 0) {
		if (uses_rel(ctx) != 0)
			make_dynamic_section(ctx, ".rel.plt", ZC_SHT_REL, ZC_SHF_ALLOC, table_align(ctx), reloc_size(ctx), LK_RANK_RELA_PLT, (uint64_t)ctx->plt.count * reloc_size(ctx));
		else
			make_dynamic_section(ctx, ".rela.plt", ZC_SHT_RELA, ZC_SHF_ALLOC, table_align(ctx), reloc_size(ctx), LK_RANK_RELA_PLT, (uint64_t)ctx->plt.count * reloc_size(ctx));
	}

	/* The dynamic table, last because its size depends on which of the other sections exist. */
	make_dynamic_section(ctx, ".dynamic", ZC_SHT_DYNAMIC, ZC_SHF_WRITE | ZC_SHF_ALLOC, table_align(ctx), dynamic_size(ctx), LK_RANK_DYNAMIC, 0);
	ctx->s_dynamic->size = (uint64_t)dynamic_entry_count(ctx) * dynamic_size(ctx);

	/* Succeeded: every section has its size. */
	return 0;
}

/*
 * Fills the dynamic sections, the GOT and the PLT of a PIE or shared object, with their dynamic relocations.
 */
int
lk_dynamic_finish(
	struct lk_ctx *ctx)
{
	struct zc_vec got_relocations;

	/* The sections the tables go into were sized by lk_dynamic_prepare. */
	if (ctx->s_dynsym == NULL || ctx->s_dynstr == NULL || ctx->s_hash == NULL || ctx->s_dynamic == NULL)
		zc_internal_error(__FILE__, __LINE__, "the dynamic sections were not sized before they are filled");

	/* The GOT's words and the relocations they need, then the PLT's jumps. */
	zc_vec_init(&got_relocations, sizeof(struct lk_dyn_reloc));
	fill_got_dynamic(ctx, &got_relocations);
	fill_plt(ctx);

	/* The symbol table, the relocation tables and the dynamic table, which need the final addresses. */
	build_dynsym(ctx);
	write_rela_tables(ctx, &got_relocations);
	build_dynamic(ctx);
	zc_vec_free(&got_relocations);

	/* Succeeded: the dynamic sections are filled. */
	return 0;
}

/*
 * Appends a name to the contents of .dynstr and returns its offset.
 */
uint32_t
lk_dynstr_add(
	struct zc_buf *table,
	const char *text)
{
	uint32_t offset;

	/* The name starts where the table ends now. */
	offset = (uint32_t)table->length;
	zc_buf_puts(table, text);
	zc_buf_putc(table, 0);

	/* The offset the dynamic table and the symbols use. */
	return offset;
}

/*
 * Returns the System V ELF hash of a symbol name (gABI "Hash Table").
 */
uint32_t
lk_sysv_hash(
	const char *name)
{
	const unsigned char *letter;
	uint32_t hash;
	uint32_t high;

	/* Each byte is shifted in four bits at a time. */
	hash = 0;
	for (letter = (const unsigned char *)name;
	     *letter != 0;
	     letter++) {
		hash = (hash << 4) + *letter;

		/* The top four bits are folded back into the middle of the word and cleared. */
		high = hash & 0xf0000000U;
		if (high != 0)
			hash ^= high >> 24;
		hash &= ~high;
	}

	/* The hash. */
	return hash;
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
		offset = lk_tls_tp_offset(ctx, lk_symbol_address(ctx, entry->symbol)) + entry->addend;
		return (uint64_t)offset;

	case LK_GOT_ZERO:
		/* The second word of a pair has nothing in it. */
		return 0;

	case LK_GOT_PLT:
	case LK_GOT_TLS_MODULE:
	case LK_GOT_TLS_DTPOFF:
	case LK_GOT_TLS_LD_MODULE:
	case LK_GOT_TLS_DESC:
		/* These need the run-time loader; a static executable never reserves them. */
		break;
	}

	/* A slot the static link cannot fill is a bug of the scan. */
	zc_internal_error(__FILE__, __LINE__, "a GOT slot of a static executable needs the run-time loader");
	return 0;
}

/* Chooses the symbols of .dynsym in the order of the globals. */
static void
choose_dynamic_symbols(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	struct lk_symbol **slot;
	size_t index;

	/* The first entry is the null symbol. */
	zc_vec_truncate(&ctx->dynsyms, 0);
	slot = zc_vec_push(&ctx->dynsyms);
	*slot = NULL;

	/* Each name that was marked as needed by the dynamic table, an import or an export, in the order the names were first seen. */
	for (index = 0;
	     index < ctx->globals.count;
	     index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if ((symbol->needs & LK_NEED_DYNSYM) == 0)
			continue;

		/* A name the linker itself defines has no place a loader could look it up. */
		if (symbol->state == LK_SYM_SYNTHETIC)
			continue;

		/* The entry's number is its place in the table. */
		slot = zc_vec_push(&ctx->dynsyms);
		*slot = symbol;
		symbol->dynsym_index = (uint32_t)(ctx->dynsyms.count - 1U);
	}
}

/* Returns the bucket count of .hash for a symbol count. */
static uint32_t
bucket_count_for(
	uint32_t symbol_count)
{
	size_t index;
	size_t count;
	uint32_t wanted;

	/* The smallest listed count that is not below half the number of symbols. */
	wanted = symbol_count / 2U;
	count = sizeof(hash_bucket_sizes) / sizeof(hash_bucket_sizes[0]);
	for (index = 0;
	     index < count;
	     index++) {
		if (hash_bucket_sizes[index] >= wanted)
			return hash_bucket_sizes[index];
	}

	/* More symbols than the table of counts goes to: the largest count. */
	return hash_bucket_sizes[count - 1U];
}

/* Builds the System V hash table. */
static void
build_hash(
	struct lk_ctx *ctx)
{
	struct lk_output_section *section;
	const struct lk_symbol *symbol;
	uint32_t *bucket;
	uint32_t *chain;
	uint32_t bucket_count;
	uint32_t chain_count;
	uint32_t index;
	uint32_t slot;
	uint32_t link;

	/* The table has a bucket array and a chain array with one entry for each symbol, zero meaning the end. */
	section = ctx->s_hash;
	chain_count = (uint32_t)ctx->dynsyms.count;
	bucket_count = bucket_count_for(chain_count);
	bucket = zc_arena_alloc(&ctx->arena, (size_t)bucket_count * LK_HASH_WORD_SIZE, 4);
	chain = zc_arena_alloc(&ctx->arena, (size_t)chain_count * LK_HASH_WORD_SIZE, 4);

	/* Each symbol, in the order of the table, goes at the end of its bucket's chain. */
	for (index = 1;
	     index < chain_count;
	     index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->dynsyms, index);
		slot = lk_sysv_hash(symbol->name) % bucket_count;
		if (bucket[slot] == 0) {
			bucket[slot] = index;
			continue;
		}
		link = bucket[slot];
		while (chain[link] != 0)
			link = chain[link];
		chain[link] = index;
	}

	/* The two counts, then the buckets, then the chains. */
	zc_buf_reset(&section->contents);
	zc_buf_put_endian(&section->contents, bucket_count, 4, ctx->target->big_endian);
	zc_buf_put_endian(&section->contents, chain_count, 4, ctx->target->big_endian);
	for (index = 0;
	     index < bucket_count;
	     index++)
		zc_buf_put_endian(&section->contents, bucket[index], 4, ctx->target->big_endian);
	for (index = 0;
	     index < chain_count;
	     index++)
		zc_buf_put_endian(&section->contents, chain[index], 4, ctx->target->big_endian);
	section->size = section->contents.length;
}

/* Writes the dynamic symbol table. */
static void
build_dynsym(
	struct lk_ctx *ctx)
{
	const struct lk_symbol *symbol;
	struct zc_elf_form form;
	struct zc_elf_sym wire;
	unsigned char *table;
	unsigned char *entry;
	uint64_t value;
	uint64_t size;
	uint32_t name_offset;
	uint32_t section_index;
	size_t index;

	/* The entries go over the zeros the image started with; entry 0 stays the null symbol. */
	zc_elf_form_of(ctx->target, &form);
	table = section_bytes(ctx, ctx->s_dynsym);
	name_offset = symbol_names_offset(ctx);

	/* One entry for each chosen name. */
	for (index = 1;
	     index < ctx->dynsyms.count;
	     index++) {
		symbol = *(const struct lk_symbol **)zc_vec_at(&ctx->dynsyms, index);
		entry = table + index * dynsym_size(ctx);

		/* A name this output defines has a place; an import has none and the loader finds it. */
		section_index = ZC_SHN_UNDEF;
		value = 0;
		size = 0;
		if (symbol->state == LK_SYM_DEFINED || symbol->state == LK_SYM_COMMON) {
			section_index = dynsym_section_index(ctx, symbol);
			value = symbol->address;
			size = symbol->size;

			/* A thread-local symbol's value is its offset in the template, which the loader adds to the block's start. */
			if (symbol->type == ZC_STT_TLS)
				value = symbol->address - ctx->tls_address;
		}

		/* The fields of the symbol table entry of the gABI, laid out by the output's form. */
		wire.name = name_offset;
		wire.info = (unsigned char)((symbol->binding << 4) | (symbol->type & 0xfU));
		wire.other = symbol->visibility;
		wire.shndx = (uint16_t)section_index;
		wire.value = value;
		wire.size = size;
		zc_elf_put_sym_form(&form, entry, &wire);

		/* The next name follows this one's terminator. */
		name_offset += (uint32_t)strlen(symbol->name) + 1U;
	}
}

/* Returns how many dynamic relocations one GOT slot needs. */
static size_t
got_entry_relocation_count(
	const struct lk_ctx *ctx,
	const struct lk_got_entry *entry)
{
	struct got_plan plan;

	/* The plan says whether the slot has a relocation of its own. */
	plan_got_entry(ctx, entry, &plan);
	if (plan.has_relocation != 0)
		return 1;

	/* The slot is final as written. */
	return 0;
}

/* PIE and SHARED columns: slot contents and their relocations. */
static void
fill_got_dynamic(
	struct lk_ctx *ctx,
	struct zc_vec *relocations)
{
	const struct lk_got_entry *entry;
	struct lk_dyn_reloc *reloc;
	struct got_plan plan;
	unsigned char *place;
	uint64_t address;
	size_t index;
	int shared;

	/* Each slot gets its word, and its relocation when it has one. */
	shared = lk_output_is_shared(ctx);
	for (index = 0;
	     index < ctx->got.count;
	     index++) {
		entry = zc_vec_at(&ctx->got, index);
		plan_got_entry(ctx, entry, &plan);
		address = lk_got_slot_address(ctx, (uint32_t)index);
		place = lk_image_at(ctx, address);
		zc_put_endian(place, plan.value, (unsigned)lk_got_slot_size(ctx), ctx->target->big_endian);
		if (plan.has_relocation == 0)
			continue;

		/* A REL entry has no addend field: the slot itself holds the addend. */
		if (uses_rel(ctx) != 0)
			zc_put_endian(place, (uint64_t)plan.addend, (unsigned)lk_got_slot_size(ctx), ctx->target->big_endian);

		/* The relocation of the slot, at the slot's address. */
		reloc = zc_vec_push(relocations);
		reloc->address = address;
		reloc->type = plan.type;
		reloc->symbol = plan.symbol;
		reloc->addend = plan.addend;

		/* A shared object whose module reads its thread-local offset at load time needs the block placed then. */
		if (shared != 0 && entry->kind == LK_GOT_TLS_TPOFF)
			lk_mark_static_tls(ctx);
	}
}

/* Writes every PLT entry (a plain jump, or a call stub) through the target's hook. */
static void
fill_plt(
	struct lk_ctx *ctx)
{
	const struct lk_plt_entry *entry;
	unsigned char *place;
	uint64_t entry_address;
	uint64_t slot_address;
	size_t index;

	/* Each entry is a jump through its own GOT slot. */
	for (index = 0;
	     index < ctx->plt.count;
	     index++) {
		entry = zc_vec_at(&ctx->plt, index);
		entry_address = lk_plt_entry_address(ctx, (uint32_t)index);
		slot_address = lk_got_slot_address(ctx, entry->got_index);
		place = lk_image_at(ctx, entry_address);

		/* A target with call stubs writes them with the link at hand (to reach the GOT's own address); the others write a plain jump. */
		if (ctx->ops->stub_size != 0)
			ctx->ops->write_call_stub(ctx, place, entry_address, slot_address);
		else
			ctx->ops->write_plt_entry(place, entry_address, slot_address);
	}
}

/* Writes .rela.dyn and .rela.plt (.rel.dyn and .rel.plt for a REL target). */
static void
write_rela_tables(
	struct lk_ctx *ctx,
	struct zc_vec *got_relocations)
{
	const struct lk_plt_entry *plt_entry;
	struct lk_dyn_reloc *items;
	struct lk_dyn_reloc *scratch;
	struct lk_dyn_reloc plt_reloc;
	unsigned char *place;
	size_t total;
	size_t index;

	/* The GOT's relocations and the data words' relocations make one table, sorted. */
	total = got_relocations->count + ctx->dyn_relocs.count;
	if (total != 0) {
		if (ctx->s_rela_dyn == NULL || ctx->s_rela_dyn->size != (uint64_t)total * reloc_size(ctx))
			zc_internal_error(__FILE__, __LINE__, "the relocations made differ from the room of the dynamic relocation table");
		items = zc_arena_alloc(&ctx->arena, total * sizeof(*items), 8);
		scratch = zc_arena_alloc(&ctx->arena, total * sizeof(*scratch), 8);
		for (index = 0;
		     index < got_relocations->count;
		     index++)
			items[index] = *(struct lk_dyn_reloc *)zc_vec_at(got_relocations, index);
		for (index = 0;
		     index < ctx->dyn_relocs.count;
		     index++)
			items[got_relocations->count + index] = *(struct lk_dyn_reloc *)zc_vec_at(&ctx->dyn_relocs, index);
		sort_relocations(items, scratch, total, ctx->ops->dyn_relative);

		/* The sorted entries. */
		place = section_bytes(ctx, ctx->s_rela_dyn);
		for (index = 0;
		     index < total;
		     index++)
			put_rela(ctx, place + index * reloc_size(ctx), &items[index]);
	}

	/* The PLT's relocations, one for each entry in the entries' order. */
	if (ctx->plt.count != 0) {
		if (ctx->s_rela_plt == NULL || ctx->s_rela_plt->size != (uint64_t)ctx->plt.count * reloc_size(ctx))
			zc_internal_error(__FILE__, __LINE__, "the PLT's relocations differ from the room of their table");
		place = section_bytes(ctx, ctx->s_rela_plt);
		for (index = 0;
		     index < ctx->plt.count;
		     index++) {
			plt_entry = zc_vec_at(&ctx->plt, index);
			plt_reloc.address = lk_got_slot_address(ctx, plt_entry->got_index);
			plt_reloc.type = ctx->ops->dyn_jump_slot;
			plt_reloc.symbol = plt_entry->symbol;
			plt_reloc.addend = 0;
			put_rela(ctx, place + index * reloc_size(ctx), &plt_reloc);
		}
	}
}

/* Returns the number of .dynamic entries the output needs. */
static size_t
dynamic_entry_count(
	const struct lk_ctx *ctx)
{
	/* The same list that is written, counted without writing. */
	return put_dynamic_tags(ctx, NULL);
}

/* Writes the .dynamic entries. */
static void
build_dynamic(
	struct lk_ctx *ctx)
{
	size_t count;

	/* The entries go over the section's zeros, and must be as many as the room that was made. */
	count = put_dynamic_tags(ctx, section_bytes(ctx, ctx->s_dynamic));
	if ((uint64_t)count * dynamic_size(ctx) != ctx->s_dynamic->size)
		zc_internal_error(__FILE__, __LINE__, "the dynamic entries differ from the room of .dynamic");
}

/* Writes one .dynamic entry. */
static void
put_dynamic_entry(
	const struct lk_ctx *ctx,
	unsigned char *place,
	int64_t tag,
	uint64_t value)
{
	struct zc_elf_form form;

	/* Counting needs no place to write to. */
	if (place == NULL)
		return;

	/* The tag, then its value or address, in the output's form. */
	zc_elf_form_of(ctx->target, &form);
	zc_elf_put_dyn(&form, place, tag, value);
}

/* Works out what one GOT slot holds and the relocation it needs. */
static void
plan_got_entry(
	const struct lk_ctx *ctx,
	const struct lk_got_entry *entry,
	struct got_plan *plan)
{
	struct lk_symbol *symbol;
	uint64_t address;
	int dynamic;
	int absolute;
	int shared;

	/* A slot is final as written unless a case below says otherwise. */
	memset(plan, 0, sizeof(*plan));
	symbol = entry->symbol;
	address = 0;
	dynamic = 0;
	absolute = 0;
	if (symbol != NULL) {
		address = lk_symbol_address(ctx, symbol);
		dynamic = lk_symbol_is_dynamic(ctx, symbol);
		absolute = is_absolute_symbol(symbol);
	}
	shared = lk_output_is_shared(ctx);

	/* What the slot stands for decides. */
	switch (entry->kind) {
	case LK_GOT_ADDRESS:
		/* An absolute value does not move with the load address, and a name nothing defines is 0 (a relocation would add the base to it). */
		if (absolute != 0) {
			plan->value = address;
			return;
		}
		if (dynamic != 0) {
			/* The loader looks the name up. */
			plan->has_relocation = 1;
			plan->type = ctx->ops->dyn_glob_dat;
			plan->symbol = symbol;
			return;
		}
		if (symbol->state == LK_SYM_UNDEFINED)
			return;

		/* A definition of this output: the loader adds the load address. */
		plan->value = address;
		plan->has_relocation = 1;
		plan->type = ctx->ops->dyn_relative;
		plan->addend = (int64_t)address;
		return;

	case LK_GOT_PLT:
		/* The loader fills the slot from the PLT's own relocation. */
		return;

	case LK_GOT_TLS_MODULE:
		/* The module's number: the symbol's module, or this one's when the symbol binds here. */
		plan->has_relocation = 1;
		plan->type = ctx->ops->dyn_dtpmod64;
		if (dynamic != 0)
			plan->symbol = symbol;
		return;

	case LK_GOT_TLS_DTPOFF:
		/* The offset in the module's block: found at run time, or fixed here less the target's bias. */
		if (dynamic != 0) {
			plan->has_relocation = 1;
			plan->type = ctx->ops->dyn_dtpoff64;
			plan->symbol = symbol;
			return;
		}
		plan->value = lk_tls_dtp_offset(ctx, address) - (uint64_t)ctx->ops->tls_dtv_bias;
		return;

	case LK_GOT_TLS_TPOFF:
		/* The offset from the thread pointer: found at run time, placed by the loader for a shared object's own symbol, or a constant in an executable. */
		if (dynamic != 0) {
			plan->has_relocation = 1;
			plan->type = ctx->ops->dyn_tpoff64;
			plan->symbol = symbol;
			plan->addend = entry->addend;
			return;
		}
		if (shared != 0) {
			plan->has_relocation = 1;
			plan->type = ctx->ops->dyn_tpoff64;
			plan->addend = (int64_t)lk_tls_dtp_offset(ctx, address) + entry->addend;
			return;
		}
		plan->value = (uint64_t)(lk_tls_tp_offset(ctx, address) + entry->addend);
		return;

	case LK_GOT_TLS_LD_MODULE:
		/* The module's own number, for the local-dynamic model. */
		plan->has_relocation = 1;
		plan->type = ctx->ops->dyn_dtpmod64;
		return;

	case LK_GOT_TLS_DESC:
		/* A descriptor: the loader fills both words, finding the name at run time or taking the offset in this module's block. */
		if (ctx->ops->dyn_tlsdesc == 0)
			zc_internal_error(__FILE__, __LINE__, "a TLS descriptor was reserved for a target with no descriptor relocation");
		plan->has_relocation = 1;
		plan->type = ctx->ops->dyn_tlsdesc;
		if (dynamic != 0) {
			plan->symbol = symbol;
			plan->addend = entry->addend;
			return;
		}
		plan->addend = (int64_t)lk_tls_dtp_offset(ctx, address) + entry->addend;
		return;

	case LK_GOT_ZERO:
		/* The second word of a pair has nothing in it. */
		return;
	}
}

/* Tells whether a symbol has a value that does not depend on where the output is loaded: 1 or 0. */
static int
is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols (even one with no section, the start of the headers) are places in the image, so they move with the load address. */
	return 0;
}

/* Returns the first output section of a rank that has contents, or NULL. */
static struct lk_output_section *
find_output_by_rank(
	const struct lk_ctx *ctx,
	enum lk_section_rank rank)
{
	struct lk_output_section *output;
	size_t index;

	/* The first one with something in it. */
	for (index = 0;
	     index < ctx->outputs.count;
	     index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank == rank && output->size != 0)
			return output;
	}

	/* None. */
	return NULL;
}

/* Makes one of the sections the linker builds, with its size. */
static struct lk_output_section *
make_dynamic_section(
	struct lk_ctx *ctx,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t entry_size,
	enum lk_section_rank rank,
	uint64_t size)
{
	struct lk_output_section *section;

	/* The section, marked as built by the linker. */
	section = lk_output_section_get(ctx, name, type, flags, rank);
	section->align = align;
	section->entry_size = entry_size;
	section->synthetic = 1;
	section->size = size;

	/* The section. */
	return section;
}

/* Returns the header number lk_write_output will give an output section: its place among the sections that have a header, counting the null header, or 0 when it has none. */
static uint32_t
section_header_number(
	const struct lk_ctx *ctx,
	const struct lk_output_section *target)
{
	const struct lk_output_section *output;
	uint32_t number;
	size_t index;

	/* A section has a header when it holds something or is built by the linker; they are numbered in layout order from 1. */
	number = 1;
	for (index = 0;
	     index < ctx->outputs.count;
	     index++) {
		output = *(const struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->size == 0 && output->synthetic == 0)
			continue;
		if (output == target)
			return number;
		number++;
	}

	/* The section is not in the file. */
	return 0;
}

/* Returns the section index a symbol of .dynsym names: its output section's header number, or absolute. */
static uint32_t
dynsym_section_index(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	const struct lk_output_section *output;
	uint32_t number;

	/* A symbol defined in an input section is in the output section that took it. */
	output = NULL;
	if (symbol->state == LK_SYM_DEFINED && symbol->section != NULL)
		output = symbol->section->output;

	/* Anything else, or a section that is not in the file, is a plain value. */
	if (output == NULL)
		return ZC_SHN_ABS;
	number = section_header_number(ctx, output);
	if (number == 0)
		return ZC_SHN_ABS;

	/* The header number. */
	return number;
}

/* Returns the offset in .dynstr of the name of the needed object of an index. */
static uint32_t
needed_name_offset(
	const struct lk_ctx *ctx,
	size_t index)
{
	const char *name;
	uint32_t offset;
	size_t position;

	/* The names follow the empty name, each with its terminator. */
	offset = 1;
	for (position = 0;
	     position < index;
	     position++) {
		name = *(const char **)zc_vec_at(&ctx->needed, position);
		offset += (uint32_t)strlen(name) + 1U;
	}

	/* The offset. */
	return offset;
}

/* Returns the offset in .dynstr of the object's own name (only a shared object that has one has it). */
static uint32_t
soname_offset(
	const struct lk_ctx *ctx)
{
	/* It follows the last needed name. */
	return needed_name_offset(ctx, ctx->needed.count);
}

/* Returns the offset in .dynstr of the search path. */
static uint32_t
runpath_offset(
	const struct lk_ctx *ctx)
{
	uint32_t offset;

	/* It follows the object's own name when there is one. */
	offset = soname_offset(ctx);
	if (ctx->options->kind == LK_OUTPUT_SHARED && ctx->options->soname != NULL)
		offset += (uint32_t)strlen(ctx->options->soname) + 1U;

	/* The offset. */
	return offset;
}

/* Returns the offset in .dynstr of the first symbol's name. */
static uint32_t
symbol_names_offset(
	const struct lk_ctx *ctx)
{
	uint32_t offset;

	/* The names follow the search path when there is one. */
	offset = runpath_offset(ctx);
	if (ctx->options->runpath != NULL)
		offset += (uint32_t)strlen(ctx->options->runpath) + 1U;

	/* The offset. */
	return offset;
}

/* Returns where a section's contents go in the image. */
static unsigned char *
section_bytes(
	struct lk_ctx *ctx,
	const struct lk_output_section *output)
{
	/* The section must lie inside the image that was made for it. */
	if (output->offset + output->size > ctx->image.length)
		zc_internal_error(__FILE__, __LINE__, "a dynamic section reaches past the end of the image");

	/* The place. */
	return ctx->image.data + output->offset;
}

/* Writes one relocation entry in the output's form: with an addend field, or (a REL target) without one. */
static void
put_rela(
	const struct lk_ctx *ctx,
	unsigned char *place,
	const struct lk_dyn_reloc *reloc)
{
	struct zc_elf_form form;
	struct zc_obj_reloc wire;

	/* The symbol is named by its place in .dynsym, 0 for none. */
	wire.symbol = 0;
	if (reloc->symbol != NULL) {
		wire.symbol = reloc->symbol->dynsym_index;
		if (wire.symbol == 0)
			zc_internal_error(__FILE__, __LINE__, "a relocation names a symbol that is not in the dynamic symbol table");
	}

	/* An Elf32 relocation's type is one byte. */
	if (ctx->target->elf_class == ZC_ELFCLASS32 && reloc->type > 0xffU)
		zc_internal_error(__FILE__, __LINE__, "a dynamic relocation type does not fit an Elf32 entry");

	/* The offset, the symbol and type in one word, and the addend when the entry has one. */
	wire.offset = reloc->address;
	wire.type = reloc->type;
	wire.addend = reloc->addend;
	zc_elf_form_of(ctx->target, &form);
	zc_elf_put_rel_form(&form, place, (uses_rel(ctx) == 0), &wire);
}

/* Tells whether the dynamic relocations have no addend field (the target's objects use REL): 1 or 0. */
static int
uses_rel(
	const struct lk_ctx *ctx)
{
	/* The target's description says so. */
	if (ctx->target->rel_objects != 0)
		return 1;

	/* RELA. */
	return 0;
}

/* Returns the size of one entry of .dynsym in the output's form: 16 or 24. */
static unsigned
dynsym_size(
	const struct lk_ctx *ctx)
{
	struct zc_elf_form form;

	/* The form's symbol size. */
	zc_elf_form_of(ctx->target, &form);
	return zc_elf_sym_size(&form);
}

/* Returns the size of one dynamic relocation entry: REL 8 or 16, RELA 12 or 24. */
static unsigned
reloc_size(
	const struct lk_ctx *ctx)
{
	struct zc_elf_form form;

	/* The form's relocation size, with an addend field unless the target uses REL. */
	zc_elf_form_of(ctx->target, &form);
	return zc_elf_rel_size(&form, (uses_rel(ctx) == 0));
}

/* Returns the size of one .dynamic entry: 8 or 16. */
static unsigned
dynamic_size(
	const struct lk_ctx *ctx)
{
	struct zc_elf_form form;

	/* The form's dynamic entry size. */
	zc_elf_form_of(ctx->target, &form);
	return zc_elf_dyn_size(&form);
}

/* Returns the alignment of the dynamic tables: a word of the output's class, 4 or 8. */
static unsigned
table_align(
	const struct lk_ctx *ctx)
{
	/* ELF32 aligns its tables on 4 bytes, ELF64 on 8. */
	if (ctx->target->elf_class == ZC_ELFCLASS32)
		return 4;

	/* ELF64. */
	return 8;
}

/* Tells whether a relocation goes before another: the relative ones first, then by address. */
static int
relocation_precedes(
	const struct lk_dyn_reloc *left,
	const struct lk_dyn_reloc *right,
	uint32_t relative)
{
	int left_class;
	int right_class;

	/* The relative relocations are one class and go first. */
	left_class = 1;
	if (left->type == relative)
		left_class = 0;
	right_class = 1;
	if (right->type == relative)
		right_class = 0;
	if (left_class != right_class)
		return left_class < right_class;

	/* Within a class, the lower address first. */
	return left->address < right->address;
}

/* Sorts relocations by relocation_precedes, keeping the order of equal ones; scratch has room for count items. */
static void
sort_relocations(
	struct lk_dyn_reloc *items,
	struct lk_dyn_reloc *scratch,
	size_t count,
	uint32_t relative)
{
	struct lk_dyn_reloc *from;
	struct lk_dyn_reloc *to;
	struct lk_dyn_reloc *swap;
	size_t width;
	size_t start;
	size_t middle;
	size_t end;
	size_t left;
	size_t right;
	size_t out;
	int precedes;

	/* Merges runs of 1, 2, 4... items, from one array into the other. */
	from = items;
	to = scratch;
	for (width = 1;
	     width < count;
	     width *= 2) {
		for (start = 0;
		     start < count;
		     start += 2 * width) {
			middle = start + width;
			if (middle > count)
				middle = count;
			end = start + 2 * width;
			if (end > count)
				end = count;
			left = start;
			right = middle;
			out = start;

			/* The right item is taken first only when it strictly precedes the left one, which keeps equal items in order. */
			while (left < middle && right < end) {
				precedes = relocation_precedes(&from[right], &from[left], relative);
				if (precedes != 0)
					to[out++] = from[right++];
				else
					to[out++] = from[left++];
			}
			while (left < middle)
				to[out++] = from[left++];
			while (right < end)
				to[out++] = from[right++];
		}
		swap = from;
		from = to;
		to = swap;
	}

	/* The result is in `from`; it must end up in items. */
	if (from != items)
		memcpy(items, from, count * sizeof(*items));
}

/* Writes one entry of the dynamic table at the next place, or only counts it when place is NULL. */
static void
emit_dynamic_tag(
	const struct lk_ctx *ctx,
	unsigned char *place,
	size_t *count,
	int64_t tag,
	uint64_t value)
{
	unsigned char *entry;

	/* The entry is the next one after those written. */
	entry = NULL;
	if (place != NULL)
		entry = place + *count * dynamic_size(ctx);
	put_dynamic_entry(ctx, entry, tag, value);
	(*count)++;
}

/* Writes the dynamic table's entries in their order, or only counts them when place is NULL: returns the count. */
static size_t
put_dynamic_tags(
	const struct lk_ctx *ctx,
	unsigned char *place)
{
	const struct lk_output_section *array;
	size_t count;
	size_t index;

	/* The objects this one needs, its own name and its search path come first. */
	count = 0;
	for (index = 0;
	     index < ctx->needed.count;
	     index++)
		emit_dynamic_tag(ctx, place, &count, ZC_DT_NEEDED, needed_name_offset(ctx, index));
	if (ctx->options->kind == LK_OUTPUT_SHARED && ctx->options->soname != NULL)
		emit_dynamic_tag(ctx, place, &count, ZC_DT_SONAME, soname_offset(ctx));
	if (ctx->options->runpath != NULL)
		emit_dynamic_tag(ctx, place, &count, ZC_DT_RUNPATH, runpath_offset(ctx));

	/* The symbol table, its strings and its hash table. */
	emit_dynamic_tag(ctx, place, &count, ZC_DT_HASH, ctx->s_hash->address);
	emit_dynamic_tag(ctx, place, &count, ZC_DT_STRTAB, ctx->s_dynstr->address);
	emit_dynamic_tag(ctx, place, &count, ZC_DT_SYMTAB, ctx->s_dynsym->address);
	emit_dynamic_tag(ctx, place, &count, ZC_DT_STRSZ, ctx->s_dynstr->size);
	emit_dynamic_tag(ctx, place, &count, ZC_DT_SYMENT, dynsym_size(ctx));

	/* The relocations of the data and of the GOT, with an addend field or (a REL target) without. */
	if (ctx->s_rela_dyn != NULL && ctx->s_rela_dyn->size != 0) {
		if (uses_rel(ctx) != 0) {
			emit_dynamic_tag(ctx, place, &count, ZC_DT_REL, ctx->s_rela_dyn->address);
			emit_dynamic_tag(ctx, place, &count, ZC_DT_RELSZ, ctx->s_rela_dyn->size);
			emit_dynamic_tag(ctx, place, &count, ZC_DT_RELENT, reloc_size(ctx));
		} else {
			emit_dynamic_tag(ctx, place, &count, ZC_DT_RELA, ctx->s_rela_dyn->address);
			emit_dynamic_tag(ctx, place, &count, ZC_DT_RELASZ, ctx->s_rela_dyn->size);
			emit_dynamic_tag(ctx, place, &count, ZC_DT_RELAENT, reloc_size(ctx));
		}
	}

	/* The relocations of the PLT's slots, which are of the same form as the others (the tag says which). */
	if (ctx->s_rela_plt != NULL && ctx->s_rela_plt->size != 0) {
		emit_dynamic_tag(ctx, place, &count, ZC_DT_JMPREL, ctx->s_rela_plt->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_PLTRELSZ, ctx->s_rela_plt->size);
		if (uses_rel(ctx) != 0)
			emit_dynamic_tag(ctx, place, &count, ZC_DT_PLTREL, ZC_DT_REL);
		else
			emit_dynamic_tag(ctx, place, &count, ZC_DT_PLTREL, ZC_DT_RELA);
	}

	/* The versions the object defines, and which of them each symbol has. */
	if (ctx->versions != NULL) {
		emit_dynamic_tag(ctx, place, &count, ZC_DT_VERSYM, ctx->s_versym->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_VERDEF, ctx->s_verdef->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_VERDEFNUM, lk_version_count(ctx));
	}

	/* The arrays of functions the loader runs. */
	array = find_output_by_rank(ctx, LK_RANK_PREINIT_ARRAY);
	if (array != NULL) {
		emit_dynamic_tag(ctx, place, &count, ZC_DT_PREINIT_ARRAY, array->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_PREINIT_ARRAYSZ, array->size);
	}
	array = find_output_by_rank(ctx, LK_RANK_INIT_ARRAY);
	if (array != NULL) {
		emit_dynamic_tag(ctx, place, &count, ZC_DT_INIT_ARRAY, array->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_INIT_ARRAYSZ, array->size);
	}
	array = find_output_by_rank(ctx, LK_RANK_FINI_ARRAY);
	if (array != NULL) {
		emit_dynamic_tag(ctx, place, &count, ZC_DT_FINI_ARRAY, array->address);
		emit_dynamic_tag(ctx, place, &count, ZC_DT_FINI_ARRAYSZ, array->size);
	}

	/* Every name is bound when the object is loaded. */
	emit_dynamic_tag(ctx, place, &count, ZC_DT_FLAGS, ZC_DF_BIND_NOW | ctx->dt_flags);

	/* An executable leaves a word for the loader to publish its state to a debugger. */
	if (ctx->options->kind == LK_OUTPUT_PIE)
		emit_dynamic_tag(ctx, place, &count, ZC_DT_DEBUG, 0);

	/* The end of the table. */
	emit_dynamic_tag(ctx, place, &count, ZC_DT_NULL, 0);

	/* The number of entries. */
	return count;
}
