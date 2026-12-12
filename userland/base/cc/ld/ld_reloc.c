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

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static void make_site(struct lk_ctx *ctx, struct lk_input_section *input, uint32_t index, int with_addresses, struct lk_reloc_site *site);
ZC_STUB_STATIC static uint64_t site_symbol_value(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
ZC_STUB_STATIC static int is_consumed(const struct lk_input_section *input, uint32_t index);
ZC_STUB_STATIC static int check_discarded_target(struct lk_ctx *ctx, const struct lk_reloc_site *site);

/*
 * Returns the relocation part of arch, or NULL when the tools have none.
 *
 * Each case is filled in by its target.
 */
const struct lk_target_ops *
lk_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the relocation part of the CPU. */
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
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Passes every live relocation, with its place and value, to the target's apply over the output image.
 */
int
lk_apply_relocations(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(reloc_index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the e_flags of the object an input section came from.
 */
uint32_t
lk_input_elf_flags(
	const struct lk_input_section *section)
{
	ZC_UNUSED_PARAMETER(section);

	ZC_STUB();
	return 0;
}

/*
 * PIE or shared: absolute addresses need RELATIVE.
 */
int
lk_output_is_pic(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * LK_OUTPUT_SHARED.
 */
int
lk_output_is_shared(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * For diagnostics; "" for none.
 */
const char *
lk_symbol_name(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return NULL;
}

/*
 * The symbol's address slot; creates once; returns its index.
 */
uint32_t
lk_got_slot(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Creates once (with its own GOT slot and JUMP_SLOT); returns its index.
 */
uint32_t
lk_plt_entry(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Module + offset pair; first index.
 */
uint32_t
lk_tls_gd_slots(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Thread-pointer offset slot.
 */
uint32_t
lk_tls_ie_slot(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * The module's own pair (module, 0); first index.
 */
uint32_t
lk_tls_ld_slots(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether a symbol has a PLT entry: 1 or 0.
 */
int
lk_has_plt_entry(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * After layout.
 */
uint64_t
lk_got_slot_address(
	const struct lk_ctx *ctx,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return 0;
}

/*
 * After layout.
 */
uint64_t
lk_plt_entry_address(
	const struct lk_ctx *ctx,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return 0;
}

/*
 * LK_NONE when none.
 */
uint32_t
lk_symbol_got_index(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Returns a symbol's PLT entry index, or LK_NONE.
 */
uint32_t
lk_symbol_plt_index(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Returns the first of a symbol's two general-dynamic GOT slots, or LK_NONE.
 */
uint32_t
lk_symbol_tls_gd_index(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * Returns a symbol's initial-exec GOT slot, or LK_NONE.
 */
uint32_t
lk_symbol_tls_ie_index(
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/*
 * _GLOBAL_OFFSET_TABLE_: start of .got; reserves .got in scan.
 */
uint64_t
lk_got_address(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Scan.
 */
void
lk_reserve_dynamic(
	struct lk_ctx *ctx,
	size_t count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/*
 * Apply; symbol NULL for none.
 */
int
lk_emit_dynamic(
	struct lk_ctx *ctx,
	uint64_t address,
	uint32_t type,
	struct lk_symbol *symbol,
	int64_t addend)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);

	ZC_STUB();
	return 0;
}

/*
 * Shared output used initial-exec: DF_STATIC_TLS.
 */
void
lk_mark_static_tls(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(section);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
}

/*
 * SHF_WRITE of the input section.
 */
int
lk_section_is_writable(
	const struct lk_input_section *section)
{
	ZC_UNUSED_PARAMETER(section);

	ZC_STUB();
	return 0;
}

/*
 * Returns the size of an input section.
 */
uint64_t
lk_section_size(
	const struct lk_input_section *section)
{
	ZC_UNUSED_PARAMETER(section);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(bits);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(bits);

	ZC_STUB();
	return -1;
}

/* Builds the site of one relocation, with addresses in the apply pass. */
ZC_STUB_STATIC static void
make_site(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	uint32_t index,
	int with_addresses,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(input);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(with_addresses);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
}

/* S. */
ZC_STUB_STATIC static uint64_t
site_symbol_value(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Tells whether a relocation was consumed by a sequence rewrite. */
ZC_STUB_STATIC static int
is_consumed(
	const struct lk_input_section *input,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(input);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return 0;
}

/* Reports a relocation that refers to a discarded section. */
ZC_STUB_STATIC static int
check_discarded_target(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}
