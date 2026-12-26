/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocation core: the two passes over every live relocation (scan
 * before layout, apply after), and the services the CPUs' relocation parts
 * call: GOT, PLT and TLS slots, dynamic relocations, paired relocations,
 * range checks and errors that name the file, section and offset.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/*
 * The limit of one diagnostic line the relocation errors build before they are written.
 */
#define LK_MESSAGE_MAX	512

/*
 * The relocation tables of the targets, defined by their relocation parts.
 */
extern const struct lk_target_ops x64_lk_target_ops;
extern const struct lk_target_ops a64_lk_target_ops;
extern const struct lk_target_ops rv_lk_target_ops;
extern const struct lk_target_ops i386_lk_target_ops;
extern const struct lk_target_ops p32_lk_target_ops;
extern const struct lk_target_ops p64_lk_target_ops;
extern const struct lk_target_ops m68k_lk_target_ops;

static void make_site(struct lk_ctx *ctx, struct lk_input_section *input, uint32_t index, int with_addresses, struct lk_reloc_site *site);
static uint64_t site_symbol_value(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static int is_consumed(const struct lk_input_section *input, uint32_t index);
static int check_discarded_target(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int walk_relocations(struct lk_ctx *ctx, int apply_pass);
static int walk_section(struct lk_ctx *ctx, struct lk_input_section *input, int apply_pass);
static uint32_t got_entry_add(struct lk_ctx *ctx, enum lk_got_kind kind, struct lk_symbol *symbol, int64_t addend);
static uint32_t got_entry_find(const struct lk_ctx *ctx, enum lk_got_kind kind, const struct lk_symbol *symbol, int64_t addend);

/*
 * Returns the relocation part of arch, or NULL when the tools have none.
 */
const struct lk_target_ops *
lk_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the relocation part of the CPU. */
	switch (arch) {
	case ZC_ARCH_X86_64:
		return &x64_lk_target_ops;

	case ZC_ARCH_ARM64:
		return &a64_lk_target_ops;

	case ZC_ARCH_RISCV64:
		return &rv_lk_target_ops;

	case ZC_ARCH_I386:
		return &i386_lk_target_ops;

	case ZC_ARCH_PPC32:
		return &p32_lk_target_ops;

	case ZC_ARCH_PPC64:
		return &p64_lk_target_ops;

	case ZC_ARCH_M68K:
		return &m68k_lk_target_ops;
	}

	/* An architecture without a relocation part. */
	return NULL;
}

/*
 * Passes every live relocation to the target's scan, counting each symbol's live references.
 */
int
lk_scan_relocations(
	struct lk_ctx *ctx)
{
	int status;

	/* The first pass runs before layout: no addresses yet, the bytes are the input's own. */
	status = walk_relocations(ctx, 0);

	/* 0 when every relocation was accepted, else -1 after the diagnostics. */
	return status;
}

/*
 * Passes every live relocation, with its place and value, to the target's apply over the output image.
 */
int
lk_apply_relocations(
	struct lk_ctx *ctx)
{
	int status;

	/* The second pass runs on the image, after layout. */
	status = walk_relocations(ctx, 1);
	if (status != 0)
		return -1;

	/* Every relocation the scan reserved room for was written; a difference is a bug of the target's scan or apply. */
	if (ctx->dyn_relocs.count != ctx->dyn_reserved)
		zc_internal_error(__FILE__, __LINE__, "the dynamic relocations made differ from the ones reserved");

	/* Succeeded: every field is written. */
	return 0;
}

/*
 * Returns the site of the relocation numbered reloc_index of a section, with addresses, for a relocation that pairs with another (riscv64 %pcrel_lo); NULL when out of range.
 */
struct lk_reloc_site *
lk_reloc_site_at(
	struct lk_ctx *ctx,
	struct lk_input_section *section,
	uint32_t reloc_index)
{
	struct lk_reloc_site *site;

	/* A number past the section's relocations names nothing. */
	if (reloc_index >= section->section->relocs.count)
		return NULL;

	/* A relocation of a section that is not in the output has no place. */
	if (section->output == NULL)
		return NULL;

	/* The site lives as long as the link, in its arena. */
	site = zc_arena_alloc(&ctx->arena, sizeof(*site), 8);
	make_site(ctx, section, reloc_index, 1, site);

	/* Succeeded: the site with its place, value and image bytes. */
	return site;
}

/*
 * Returns the e_flags of the object an input section came from.
 */
uint32_t
lk_input_elf_flags(
	const struct lk_input_section *section)
{
	/* The flags the object's ELF header carried. */
	return section->file->object->elf_flags;
}

/*
 * PIE or shared: absolute addresses need RELATIVE.
 */
int
lk_output_is_pic(
	const struct lk_ctx *ctx)
{
	/* A static executable sits at the address it was linked for. */
	if (ctx->options->kind == LK_OUTPUT_EXEC)
		return 0;

	/* A PIE and a shared object are placed by the run-time loader. */
	return 1;
}

/*
 * LK_OUTPUT_SHARED.
 */
int
lk_output_is_shared(
	const struct lk_ctx *ctx)
{
	/* Only a shared object. */
	if (ctx->options->kind == LK_OUTPUT_SHARED)
		return 1;

	/* A static executable or a PIE. */
	return 0;
}

/*
 * For diagnostics; "" for none.
 */
const char *
lk_symbol_name(
	const struct lk_symbol *symbol)
{
	/* A relocation without a symbol has no name to show. */
	if (symbol == NULL)
		return "";

	/* The name as the inputs spell it. */
	return symbol->name;
}

/*
 * The symbol's address slot; creates once; returns its index.
 */
uint32_t
lk_got_slot(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	int dynamic;

	/* The first request makes the slot; later ones share it. */
	if (symbol->got_index == LK_NONE) {
		symbol->got_index = got_entry_add(ctx, LK_GOT_ADDRESS, symbol, 0);
		symbol->needs |= LK_NEED_GOT;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The table exists as soon as one slot does. */
	ctx->got_referenced = 1;

	/* The slot's number. */
	return symbol->got_index;
}

/*
 * Creates once (with its own GOT slot and JUMP_SLOT); returns its index.
 */
uint32_t
lk_plt_entry(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	struct lk_plt_entry *entry;
	uint32_t got_index;

	/* The first request makes the entry and the slot it jumps through. */
	if (symbol->plt_index == LK_NONE) {
		got_index = got_entry_add(ctx, LK_GOT_PLT, symbol, 0);
		entry = zc_vec_push(&ctx->plt);
		entry->symbol = symbol;
		entry->got_index = got_index;
		symbol->plt_index = (uint32_t)(ctx->plt.count - 1);
		symbol->needs |= LK_NEED_PLT | LK_NEED_DYNSYM;
	}

	/* The entry's number. */
	return symbol->plt_index;
}

/*
 * Module + offset pair; first index.
 */
uint32_t
lk_tls_gd_slots(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	int dynamic;

	/* The first request makes the pair: the module's number, then the offset in its block. */
	if (symbol->tls_gd_index == LK_NONE) {
		symbol->tls_gd_index = got_entry_add(ctx, LK_GOT_TLS_MODULE, symbol, 0);
		got_entry_add(ctx, LK_GOT_TLS_DTPOFF, symbol, 0);
		symbol->needs |= LK_NEED_TLS_GD;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The first slot's number. */
	return symbol->tls_gd_index;
}

/*
 * Two-word descriptor; first index.
 */
uint32_t
lk_tls_desc_slots(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	int dynamic;

	/* The first request makes the descriptor: its first word, then the zero word. */
	if (symbol->tls_desc_index == LK_NONE) {
		symbol->tls_desc_index = got_entry_add(ctx, LK_GOT_TLS_DESC, symbol, 0);
		got_entry_add(ctx, LK_GOT_ZERO, symbol, 0);
		symbol->needs |= LK_NEED_TLS_DESC;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The first slot's number. */
	return symbol->tls_desc_index;
}

/*
 * Two-word descriptor for symbol + addend; first index.
 */
uint32_t
lk_tls_desc_slots_addend(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol,
	int64_t addend)
{
	uint32_t slot;
	int dynamic;

	/* A zero addend shares the symbol's direct descriptor slot. */
	if (addend == 0) {
		slot = lk_tls_desc_slots(ctx, symbol);
		return slot;
	}

	/* Reuses an existing descriptor for the same symbol and addend, or reserves a new pair. */
	slot = got_entry_find(ctx, LK_GOT_TLS_DESC, symbol, addend);
	if (slot == LK_NONE) {
		slot = got_entry_add(ctx, LK_GOT_TLS_DESC, symbol, addend);
		got_entry_add(ctx, LK_GOT_ZERO, symbol, 0);
		symbol->needs |= LK_NEED_TLS_DESC;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The first slot's number. */
	return slot;
}

/*
 * Thread-pointer offset slot.
 */
uint32_t
lk_tls_ie_slot(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	int dynamic;

	/* The first request makes the slot. */
	if (symbol->tls_ie_index == LK_NONE) {
		symbol->tls_ie_index = got_entry_add(ctx, LK_GOT_TLS_TPOFF, symbol, 0);
		symbol->needs |= LK_NEED_TLS_IE;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The slot's number. */
	return symbol->tls_ie_index;
}

/*
 * Thread-pointer offset slot for symbol + addend.
 */
uint32_t
lk_tls_ie_slot_addend(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol,
	int64_t addend)
{
	uint32_t slot;
	int dynamic;

	/* A zero addend shares the symbol's direct initial-exec slot. */
	if (addend == 0) {
		slot = lk_tls_ie_slot(ctx, symbol);
		return slot;
	}

	/* Reuses an existing slot for the same symbol and addend, or reserves a new one. */
	slot = got_entry_find(ctx, LK_GOT_TLS_TPOFF, symbol, addend);
	if (slot == LK_NONE) {
		slot = got_entry_add(ctx, LK_GOT_TLS_TPOFF, symbol, addend);
		symbol->needs |= LK_NEED_TLS_IE;
	}

	/* A name found at run time must be in the dynamic symbol table. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		symbol->needs |= LK_NEED_DYNSYM;

	/* The slot's number. */
	return slot;
}

/*
 * The module's own pair (module, 0); first index.
 */
uint32_t
lk_tls_ld_slots(
	struct lk_ctx *ctx)
{
	/* The first request makes the pair; the module's own number, then a zero. */
	if (ctx->tls_ld_index == LK_NONE) {
		ctx->tls_ld_index = got_entry_add(ctx, LK_GOT_TLS_LD_MODULE, NULL, 0);
		got_entry_add(ctx, LK_GOT_ZERO, NULL, 0);
	}

	/* The first slot's number. */
	return ctx->tls_ld_index;
}

/*
 * Tells whether a symbol has a PLT entry: 1 or 0.
 */
int
lk_has_plt_entry(
	const struct lk_symbol *symbol)
{
	/* A symbol that was given an entry has its number. */
	if (symbol->plt_index != LK_NONE)
		return 1;

	/* No entry. */
	return 0;
}

/*
 * The size of one GOT slot: the target's pointer size.
 */
uint64_t
lk_got_slot_size(
	const struct lk_ctx *ctx)
{
	/* A slot holds an address, so it is as large as a pointer. */
	return ctx->target->size[ZC_CT_POINTER];
}

/*
 * After layout.
 */
uint64_t
lk_got_slot_address(
	const struct lk_ctx *ctx,
	uint32_t index)
{
	uint64_t start;

	/* The table's start plus the slot's offset in it; asking before the table exists is a bug of the caller. */
	start = lk_got_address(ctx);
	return start + (uint64_t)index * lk_got_slot_size(ctx);
}

/*
 * After layout.
 */
uint64_t
lk_plt_entry_address(
	const struct lk_ctx *ctx,
	uint32_t index)
{
	/* The entries live in .plt; asking before it exists is a bug of the caller. */
	if (ctx->s_plt == NULL)
		zc_internal_error(__FILE__, __LINE__, "a PLT entry address was asked for without a .plt");

	/* The section's start plus the entry's offset in it. */
	return ctx->s_plt->address + (uint64_t)index * lk_plt_entry_size(ctx);
}

/*
 * The size of one PLT entry: the target's stub_size when it has call stubs, else plt_entry_size.
 */
uint64_t
lk_plt_entry_size(
	const struct lk_ctx *ctx)
{
	/* A target with call stubs lays them out at the stub's size. */
	if (ctx->ops->stub_size != 0)
		return ctx->ops->stub_size;

	/* Otherwise the entries are the plain jumps. */
	return ctx->ops->plt_entry_size;
}

/*
 * After layout.  The address a call to symbol is directed to: its call stub, which is its PLT entry.  The symbol must have one (lk_has_plt_entry).
 */
uint64_t
lk_call_stub_address(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	/* A call goes through a stub only when the scan gave the symbol one; asking otherwise is a bug of the caller. */
	if (lk_has_plt_entry(symbol) == 0)
		zc_internal_error(__FILE__, __LINE__, "a call stub address was asked for a symbol without a PLT entry");

	/* The stub is the symbol's entry of the PLT. */
	return lk_plt_entry_address(ctx, lk_symbol_plt_index(symbol));
}

/*
 * LK_NONE when none.
 */
uint32_t
lk_symbol_got_index(
	const struct lk_symbol *symbol)
{
	/* The symbol keeps its own slot number. */
	return symbol->got_index;
}

/*
 * Returns a symbol's PLT entry index, or LK_NONE.
 */
uint32_t
lk_symbol_plt_index(
	const struct lk_symbol *symbol)
{
	/* The symbol keeps its own entry number. */
	return symbol->plt_index;
}

/*
 * Returns the first of a symbol's two general-dynamic GOT slots, or LK_NONE.
 */
uint32_t
lk_symbol_tls_gd_index(
	const struct lk_symbol *symbol)
{
	/* The symbol keeps the number of its first slot. */
	return symbol->tls_gd_index;
}

/*
 * Returns the first of a symbol's two descriptor GOT slots, or LK_NONE.
 */
uint32_t
lk_symbol_tls_desc_index(
	const struct lk_symbol *symbol)
{
	/* The symbol keeps the number of its first slot. */
	return symbol->tls_desc_index;
}

/*
 * Returns the first of the two descriptor GOT slots for symbol + addend, or LK_NONE.
 */
uint32_t
lk_symbol_tls_desc_index_addend(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol,
	int64_t addend)
{
	uint32_t slot;

	/* A zero addend uses the symbol's direct slot index. */
	if (addend == 0)
		return symbol->tls_desc_index;

	/* Looks up the descriptor slot reserved for this symbol and addend. */
	slot = got_entry_find(ctx, LK_GOT_TLS_DESC, symbol, addend);
	return slot;
}

/*
 * Returns a symbol's initial-exec GOT slot, or LK_NONE.
 */
uint32_t
lk_symbol_tls_ie_index(
	const struct lk_symbol *symbol)
{
	/* The symbol keeps its own slot number. */
	return symbol->tls_ie_index;
}

/*
 * Returns the initial-exec GOT slot for symbol + addend, or LK_NONE.
 */
uint32_t
lk_symbol_tls_ie_index_addend(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol,
	int64_t addend)
{
	uint32_t slot;

	/* A zero addend uses the symbol's direct slot index. */
	if (addend == 0)
		return symbol->tls_ie_index;

	/* Looks up the initial-exec slot reserved for this symbol and addend. */
	slot = got_entry_find(ctx, LK_GOT_TLS_TPOFF, symbol, addend);
	return slot;
}

/*
 * _GLOBAL_OFFSET_TABLE_: start of .got; reserves .got in scan.
 *
 * The scan marks the table as referenced (ctx->got_referenced), which makes
 * the GOT-sizing stage create .got even when no slot is needed.
 */
uint64_t
lk_got_address(
	const struct lk_ctx *ctx)
{
	/* With a linker script the table is an input section of the linker's own, wherever the script puts it. */
	if (ctx->script_got != NULL) {
		if (ctx->script_got->output == NULL)
			zc_internal_error(__FILE__, __LINE__, "the GOT address was asked for without a .got");
		return ctx->script_got->output->address + ctx->script_got->offset;
	}

	/* The table's start is where .got was placed; asking before it exists is a bug of the caller. */
	if (ctx->s_got == NULL)
		zc_internal_error(__FILE__, __LINE__, "the GOT address was asked for without a .got");

	/* The first slot's address. */
	return ctx->s_got->address;
}

/*
 * Scan.
 */
void
lk_reserve_dynamic(
	struct lk_ctx *ctx,
	size_t count)
{
	/* The tables of the dynamic relocations are sized from this total. */
	ctx->dyn_reserved += count;
}

/*
 * Apply; symbol NULL for none.
 *
 * A target whose objects use REL has no addend field in its dynamic relocations: the addend goes into the word at address, as wide as a pointer, and the entry carries none.  Such a target's apply writes any other value of the word first and calls this last.
 */
int
lk_emit_dynamic(
	struct lk_ctx *ctx,
	uint64_t address,
	uint32_t type,
	struct lk_symbol *symbol,
	int64_t addend)
{
	struct lk_dyn_reloc *reloc;

	/* The dynamic symbol table must hold a symbol the relocation names; the scan arranged it. */
	if (symbol != NULL && (symbol->needs & LK_NEED_DYNSYM) == 0)
		zc_internal_error(__FILE__, __LINE__, "a dynamic relocation names a symbol that is not in the dynamic symbol table");

	/* Records the relocation; the table is written when the sections are filled. */
	reloc = zc_vec_push(&ctx->dyn_relocs);
	reloc->address = address;
	reloc->type = type;
	reloc->symbol = symbol;
	reloc->addend = addend;

	/* A REL entry has no addend field: the addend goes into the word the loader will patch (the table's writer leaves it out of the entry). */
	if (ctx->target->rel_objects != 0)
		zc_put_endian(lk_image_at(ctx, address), (uint64_t)addend, (unsigned)lk_got_slot_size(ctx), ctx->target->big_endian);

	/* Succeeded. */
	return 0;
}

/*
 * Shared output used initial-exec: DF_STATIC_TLS.
 */
void
lk_mark_static_tls(
	struct lk_ctx *ctx)
{
	/* The loader must place this object's TLS block at load time. */
	ctx->dt_flags |= ZC_DF_STATIC_TLS;
}

/*
 * The relocation at offset, or NULL.
 */
const struct zc_obj_reloc *
lk_reloc_at(
	const struct lk_input_section *section,
	uint64_t offset,
	uint32_t *index)
{
	const struct zc_obj_reloc *reloc;
	size_t position;

	/* Looks at each relocation of the section for one at the offset. */
	for (position = 0;
	     position < section->section->relocs.count;
	     position++) {
		reloc = zc_vec_at(&section->section->relocs, position);
		if (reloc->offset != offset)
			continue;

		/* Succeeded: the first one there. */
		if (index != NULL)
			*index = (uint32_t)position;
		return reloc;
	}

	/* No relocation at the offset. */
	return NULL;
}

/*
 * The core skips it in both passes.
 */
void
lk_reloc_consume(
	struct lk_ctx *ctx,
	struct lk_input_section *section,
	uint32_t index)
{
	size_t count;

	/* The marks are made when the first relocation of the section is consumed. */
	count = section->section->relocs.count;
	if (index >= count)
		zc_internal_error(__FILE__, __LINE__, "a relocation that does not exist was consumed");
	if (section->consumed == NULL)
		section->consumed = zc_arena_alloc(&ctx->arena, count, 1);

	/* Both passes skip the relocation from now on. */
	section->consumed[index] = 1;
}

/*
 * SHF_WRITE of the input section.
 */
int
lk_section_is_writable(
	const struct lk_input_section *section)
{
	/* The section's own flag decides whether the loader may write it. */
	if ((section->section->flags & ZC_SHF_WRITE) != 0)
		return 1;

	/* Read-only or executable. */
	return 0;
}

/*
 * Returns the size of an input section.
 */
uint64_t
lk_section_size(
	const struct lk_input_section *section)
{
	/* The size of the contents, or of the NOBITS space. */
	return section->section->size;
}

/*
 * Range checks and errors (each prints "file(section+0xoffset): message" and returns -1)
 */
int
lk_reloc_error(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	const char *format,
	...)
{
	char text[LK_MESSAGE_MAX];
	va_list arguments;

	/* Formats the message; a message longer than the buffer is cut. */
	va_start(arguments, format);
	vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);

	/* Names the place the relocation applies to. */
	zc_error(ctx->diag, NULL, "%s(%s+0x%lx): %s", site->section->file->name, site->section->section->name, (unsigned long)site->reloc->offset, text);

	/* The caller stops its own work. */
	return -1;
}

/*
 * 0, or -1 after "relocation out of range".
 */
int
lk_check_signed(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	int64_t value,
	unsigned bits)
{
	int64_t limit;

	/* A value of 64 bits or more fits any 64-bit signed value. */
	if (bits >= 64U)
		return 0;

	/* The field holds -(2^(bits-1)) up to 2^(bits-1) - 1. */
	limit = (int64_t)1 << (bits - 1U);
	if (value >= -limit && value < limit)
		return 0;

	/* Reports what did not fit. */
	lk_reloc_error(ctx, site, "relocation of type %lu against `%s' out of range: 0x%lx does not fit in %u bits", (unsigned long)site->reloc->type, lk_symbol_name(site->symbol), (unsigned long)value, bits);

	/* The caller stops its own work. */
	return -1;
}

/*
 * Checks that value fits bits unsigned bits: 0, or -1 after "relocation out of range".
 */
int
lk_check_unsigned(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint64_t value,
	unsigned bits)
{
	/* A value of 64 bits or more fits any 64-bit unsigned value. */
	if (bits >= 64U)
		return 0;

	/* The field holds 0 up to 2^bits - 1. */
	if (value < ((uint64_t)1 << bits))
		return 0;

	/* Reports what did not fit. */
	lk_reloc_error(ctx, site, "relocation of type %lu against `%s' out of range: 0x%lx does not fit in %u bits", (unsigned long)site->reloc->type, lk_symbol_name(site->symbol), (unsigned long)value, bits);

	/* The caller stops its own work. */
	return -1;
}

/* Builds the site of one relocation, with addresses in the apply pass. */
static void
make_site(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	uint32_t index,
	int with_addresses,
	struct lk_reloc_site *site)
{
	const struct zc_obj_reloc *reloc;
	struct zc_obj_section *section;

	/* The relocation as the object holds it. */
	section = input->section;
	reloc = zc_vec_at(&section->relocs, index);
	memset(site, 0, sizeof(*site));
	site->section = input;
	site->reloc = reloc;
	site->reloc_index = index;

	/* The symbol it names; number 0 names none. */
	site->symbol = NULL;
	if (reloc->symbol != 0)
		site->symbol = input->file->symbols[reloc->symbol];

	/* Before layout the bytes are the input's own, read only; NOBITS has none. */
	if (with_addresses == 0) {
		site->bytes = NULL;
		if (section->type != ZC_SHT_NOBITS && reloc->offset < section->data.length)
			site->bytes = section->data.data + reloc->offset;
		return;
	}

	/* After layout the place is where the section's member sits in the output, and S is the symbol's address. */
	site->place = input->output->address + input->offset + reloc->offset;
	site->value = site_symbol_value(ctx, site->symbol);
	site->bytes = lk_image_at(ctx, site->place);
}

/* S. */
static uint64_t
site_symbol_value(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	/* A relocation without a symbol is relative to nothing. */
	if (symbol == NULL)
		return 0;

	/* The address layout gave it: 0 for an undefined weak symbol, a symbol of a shared object and a name nothing defines. */
	return lk_symbol_address(ctx, symbol);
}

/* Tells whether a relocation was consumed by a sequence rewrite. */
static int
is_consumed(
	const struct lk_input_section *input,
	uint32_t index)
{
	/* No relocation of the section was consumed. */
	if (input->consumed == NULL)
		return 0;

	/* The mark of this one. */
	if (input->consumed[index] != 0)
		return 1;

	/* Not consumed. */
	return 0;
}

/* Reports a relocation that refers to a discarded section. */
static int
check_discarded_target(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct lk_symbol *symbol;

	/* A relocation without a symbol points at nothing discarded. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;

	/* Only a symbol defined in an input section of some object can be in a discarded section. */
	if (symbol->state != LK_SYM_DEFINED)
		return 0;
	if (symbol->section == NULL)
		return 0;

	/* A section that is in the output is a fine target. */
	if (symbol->section->output != NULL && symbol->section->discarded == 0)
		return 0;

	/* The section is gone, so the symbol has no place. */
	lk_reloc_error(ctx, site, "reference to discarded section: `%s' is in a section the output does not keep", symbol->name);

	/* The caller stops after the pass. */
	return -1;
}

/* Runs the target's scan (apply_pass 0) or apply (1) over every relocation of every kept section. */
static int
walk_relocations(
	struct lk_ctx *ctx,
	int apply_pass)
{
	struct lk_file *file;
	struct lk_input_section *input;
	size_t file_index;
	size_t section_index;
	int status;
	int failed;

	/* Visits the files in link order and each file's sections in order. */
	failed = 0;
	for (file_index = 0;
	     file_index < ctx->files.count;
	     file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (section_index = 1;
		     section_index < file->object->sections.count;
		     section_index++) {
			input = &file->sections[section_index];

			/* A section the output does not keep has no relocations to make. */
			if (input->output == NULL || input->discarded != 0)
				continue;

			/* Its relocations, in order. */
			status = walk_section(ctx, input, apply_pass);
			if (status != 0)
				failed = 1;
		}
	}

	/* Reports whether any relocation was refused. */
	if (failed != 0)
		return -1;

	/* Succeeded: every relocation was accepted. */
	return 0;
}

/* Runs the target's scan or apply over the relocations of one kept section: 0, or -1 when one was refused. */
static int
walk_section(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	int apply_pass)
{
	struct lk_reloc_site site;
	const struct zc_obj_reloc *reloc;
	uint32_t reloc_index;
	int consumed;
	int status;
	int failed;

	/* Visits the section's relocations in order. */
	failed = 0;
	for (reloc_index = 0;
	     reloc_index < input->section->relocs.count;
	     reloc_index++) {
		/* A relocation a sequence rewrite already covered is skipped by both passes. */
		consumed = is_consumed(input, reloc_index);
		if (consumed != 0)
			continue;

		/* The place must be inside the section's contents; a NOBITS section has none. */
		reloc = zc_vec_at(&input->section->relocs, reloc_index);
		if (input->section->type == ZC_SHT_NOBITS || reloc->offset >= input->section->size) {
			make_site(ctx, input, reloc_index, 0, &site);
			lk_reloc_error(ctx, &site, "relocation offset is outside the section");
			failed = 1;
			continue;
		}

		/* The target sees the relocation as a site. */
		make_site(ctx, input, reloc_index, apply_pass, &site);

		/* The first pass refuses a target in a discarded section. */
		if (apply_pass == 0) {
			status = check_discarded_target(ctx, &site);
			if (status != 0) {
				failed = 1;
				continue;
			}
		}

		/* The target reserves (scan) or writes (apply). */
		if (apply_pass == 0)
			status = ctx->ops->scan(ctx, &site);
		else
			status = ctx->ops->apply(ctx, &site);
		if (status != 0)
			failed = 1;

		/* The first pass also counts the references that stay: a relocation the target consumed while scanning it (one that does nothing) is not a use of its symbol. */
		consumed = is_consumed(input, reloc_index);
		if (apply_pass == 0 && site.symbol != NULL && consumed == 0)
			site.symbol->live_references++;
	}

	/* Reports whether any relocation of the section was refused. */
	if (failed != 0)
		return -1;

	/* Succeeded: the section's relocations were accepted. */
	return 0;
}

/* Appends one GOT slot of a kind and returns its index. */
static uint32_t
got_entry_add(
	struct lk_ctx *ctx,
	enum lk_got_kind kind,
	struct lk_symbol *symbol,
	int64_t addend)
{
	struct lk_got_entry *entry;

	/* The entry is recorded; its place in .got is fixed by its number. */
	entry = zc_vec_push(&ctx->got);
	entry->kind = kind;
	entry->symbol = symbol;
	entry->addend = addend;

	/* The new slot's number. */
	return (uint32_t)(ctx->got.count - 1);
}

/* Finds an existing GOT slot for a kind, symbol, and addend, or LK_NONE. */
static uint32_t
got_entry_find(
	const struct lk_ctx *ctx,
	enum lk_got_kind kind,
	const struct lk_symbol *symbol,
	int64_t addend)
{
	const struct lk_got_entry *entry;
	size_t index;

	/* Searches the recorded GOT slots in allocation order. */
	for (index = 0; index < ctx->got.count; index++) {
		entry = zc_vec_at(&ctx->got, index);
		if (entry->kind == kind && entry->symbol == symbol && entry->addend == addend)
			return (uint32_t)index;
	}

	/* No matching slot was reserved yet. */
	return LK_NONE;
}
