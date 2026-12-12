/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 relocations of the linker: the field computations of the ELF
 * for the Arm 64-bit Architecture, page-relative addressing, GOT and PLT,
 * TLS offsets for variant I, and the relaxation of TLS sequences in static
 * executables (the instruction words are built here from their fields: the
 * linker does not link the encoder).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/*
 * The relocation part of arm64 for the linker.  The target field is set
 * when the table is completed.
 *
 * Values referenced: [AAELF64] 2026Q3, the dynamic relocations: R_AARCH64_RELATIVE 1027,
 * GLOB_DAT 1025, JUMP_SLOT 1026, ABS64 257, TLS_TPREL 1030; 1028 and 1029 are the
 * platform's module and offset relocations (the tree's src/rtld/elf.h).
 */
const struct lk_target_ops a64_lk_target_ops = {
	NULL,
	a64_lk_scan,
	a64_lk_apply,
	16,
	a64_lk_write_plt_entry,
	1027,
	1025,
	1026,
	257,
	1030,
	1028,
	1029,
	0,
	0x00
};

ZC_STUB_STATIC static int a64_reloc_needs_got(uint32_t type);
ZC_STUB_STATIC static int a64_reloc_is_tls(uint32_t type);
ZC_STUB_STATIC static int a64_reloc_is_pc_relative(uint32_t type);
ZC_STUB_STATIC static uint64_t a64_page(uint64_t address);
ZC_STUB_STATIC static int a64_check_tprel(struct lk_ctx *ctx, const struct lk_reloc_site *site, int64_t tprel, unsigned bits);
ZC_STUB_STATIC static int a64_apply_static(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int a64_apply_dynamic(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int a64_relax_tls_gd(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static uint32_t a64_word_movz(unsigned rd, unsigned imm16, unsigned shift);
ZC_STUB_STATIC static uint32_t a64_word_movk(unsigned rd, unsigned imm16, unsigned shift);
ZC_STUB_STATIC static uint32_t a64_word_mrs_tpidr(unsigned rt);
ZC_STUB_STATIC static uint32_t a64_word_add_reg(unsigned rd, unsigned rn, unsigned rm);
ZC_STUB_STATIC static uint32_t a64_word_adrp(unsigned rd, int64_t page_delta);
ZC_STUB_STATIC static uint32_t a64_word_ldr_x_imm(unsigned rt, unsigned rn, unsigned offset);

/*
 * Records the GOT, PLT, TLS and dynamic needs of one relocation: 0, or -1 after a diagnostic.
 */
int
a64_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return -1;
}

/*
 * Computes and writes one relocated field, or emits a dynamic relocation: 0, or -1 after a diagnostic.
 */
int
a64_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return -1;
}

/*
 * Writes one PLT entry: adrp x16, ldr x17 from the GOT slot, br x17, nop.
 */
void
a64_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}

/* Tells whether a relocation type needs a GOT slot. */
ZC_STUB_STATIC static int
a64_reloc_needs_got(
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Tells whether a relocation type is a TLS one. */
ZC_STUB_STATIC static int
a64_reloc_is_tls(
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Tells whether a relocation type is PC-relative. */
ZC_STUB_STATIC static int
a64_reloc_is_pc_relative(
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Returns the 4 KiB page of an address. */
ZC_STUB_STATIC static uint64_t
a64_page(
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return 0;
}

/* Range of lk_tls_tp_offset's value for the field. */
ZC_STUB_STATIC static int
a64_check_tprel(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	int64_t tprel,
	unsigned bits)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(tprel);
	ZC_UNUSED_PARAMETER(bits);

	ZC_STUB();
	return 0;
}

/* Applies a relocation of a static executable. */
ZC_STUB_STATIC static int
a64_apply_static(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Applies a relocation of a PIE or shared object, emitting dynamic relocations. */
ZC_STUB_STATIC static int
a64_apply_dynamic(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* C17; stub until C99/C17 support. */
ZC_STUB_STATIC static int
a64_relax_tls_gd(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Builds movz xd, #imm16, lsl #shift. */
ZC_STUB_STATIC static uint32_t
a64_word_movz(
	unsigned rd,
	unsigned imm16,
	unsigned shift)
{
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(imm16);
	ZC_UNUSED_PARAMETER(shift);

	ZC_STUB();
	return 0;
}

/* Builds movk xd, #imm16, lsl #shift. */
ZC_STUB_STATIC static uint32_t
a64_word_movk(
	unsigned rd,
	unsigned imm16,
	unsigned shift)
{
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(imm16);
	ZC_UNUSED_PARAMETER(shift);

	ZC_STUB();
	return 0;
}

/* Builds mrs xt, tpidr_el0. */
ZC_STUB_STATIC static uint32_t
a64_word_mrs_tpidr(
	unsigned rt)
{
	ZC_UNUSED_PARAMETER(rt);

	ZC_STUB();
	return 0;
}

/* Builds add xd, xn, xm. */
ZC_STUB_STATIC static uint32_t
a64_word_add_reg(
	unsigned rd,
	unsigned rn,
	unsigned rm)
{
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(rn);
	ZC_UNUSED_PARAMETER(rm);

	ZC_STUB();
	return 0;
}

/* Builds adrp xd with a page delta. */
ZC_STUB_STATIC static uint32_t
a64_word_adrp(
	unsigned rd,
	int64_t page_delta)
{
	ZC_UNUSED_PARAMETER(rd);
	ZC_UNUSED_PARAMETER(page_delta);

	ZC_STUB();
	return 0;
}

/* Builds ldr xt, [xn, #offset]. */
ZC_STUB_STATIC static uint32_t
a64_word_ldr_x_imm(
	unsigned rt,
	unsigned rn,
	unsigned offset)
{
	ZC_UNUSED_PARAMETER(rt);
	ZC_UNUSED_PARAMETER(rn);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return 0;
}
