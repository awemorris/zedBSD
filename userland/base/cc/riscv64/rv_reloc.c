/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 relocations of the linker: the U, I, S, B and J field
 * computations, CALL_PLT pairs, the PCREL_LO12 relocations that point at
 * their PCREL_HI20 partner, GOT and PLT, TLS for variant I, and the merge
 * of the inputs' e_flags.  R_RISCV_ALIGN is refused (the inputs are built
 * without linker relaxation).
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
#include "riscv64/rv.h"

ZC_STUB_STATIC static int rv_reloc_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int rv_reloc_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static void rv_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of riscv64 for the linker.  The target field is set
 * when the table is completed.  The psABI has no GLOB_DAT: a GOT slot takes
 * R_RISCV_64.
 *
 * Values referenced: [RVPSABI] v1.0, "Relocations": R_RISCV_RELATIVE 3, 64 2, JUMP_SLOT 5,
 * TLS_TPREL64 11, TLS_DTPMOD64 7, TLS_DTPREL64 9; the DTP offset bias 0x800 of the
 * "Thread Local Storage" section.
 */
const struct lk_target_ops rv_lk_target_ops = {
	NULL,
	rv_reloc_scan,
	rv_reloc_apply,
	16,
	rv_write_plt_entry,
	3,
	2,
	5,
	2,
	11,
	7,
	9,
	0x800,
	0x00
};

ZC_STUB_STATIC static int rv_split_hi_lo(int64_t value, uint32_t *hi20, int32_t *lo12);
ZC_STUB_STATIC static uint32_t rv_put_u(uint32_t word, uint32_t hi20);
ZC_STUB_STATIC static uint32_t rv_put_i(uint32_t word, int32_t lo12);
ZC_STUB_STATIC static uint32_t rv_put_s(uint32_t word, int32_t lo12);
ZC_STUB_STATIC static int rv_put_b(uint32_t *word, int64_t offset);
ZC_STUB_STATIC static int rv_put_j(uint32_t *word, int64_t offset);
ZC_STUB_STATIC static int rv_put_cb(uint16_t *half, int64_t offset);
ZC_STUB_STATIC static int rv_put_cj(uint16_t *half, int64_t offset);
ZC_STUB_STATIC static int rv_hi20_value(struct lk_ctx *ctx, const struct lk_reloc_site *hi_site, int64_t *value);
ZC_STUB_STATIC static int rv_apply_pcrel_lo(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int rv_apply_call(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int rv_apply_data(struct lk_ctx *ctx, struct lk_reloc_site *site, unsigned size);
ZC_STUB_STATIC static int rv_check_flags(struct lk_ctx *ctx, uint32_t e_flags);

/* Records the GOT, PLT, TLS and dynamic needs of one relocation. */
ZC_STUB_STATIC static int
rv_reloc_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Computes and writes one relocated field, or emits a dynamic relocation. */
ZC_STUB_STATIC static int
rv_reloc_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Writes one PLT entry: auipc, ld from the GOT slot, jalr, nop. */
ZC_STUB_STATIC static void
rv_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}

/* 0, or -1 out of range. */
ZC_STUB_STATIC static int
rv_split_hi_lo(
	int64_t value,
	uint32_t *hi20,
	int32_t *lo12)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(hi20);
	ZC_UNUSED_PARAMETER(lo12);

	ZC_STUB();
	return -1;
}

/* Writes a 20-bit value into a U-type word. */
ZC_STUB_STATIC static uint32_t
rv_put_u(
	uint32_t word,
	uint32_t hi20)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(hi20);

	ZC_STUB();
	return 0;
}

/* Writes a 12-bit value into an I-type word. */
ZC_STUB_STATIC static uint32_t
rv_put_i(
	uint32_t word,
	int32_t lo12)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(lo12);

	ZC_STUB();
	return 0;
}

/* Writes a 12-bit value into an S-type word. */
ZC_STUB_STATIC static uint32_t
rv_put_s(
	uint32_t word,
	int32_t lo12)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(lo12);

	ZC_STUB();
	return 0;
}

/* Writes a branch offset into a B-type word: 0, or -1 out of range. */
ZC_STUB_STATIC static int
rv_put_b(
	uint32_t *word,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return -1;
}

/* Writes a jump offset into a J-type word: 0, or -1 out of range. */
ZC_STUB_STATIC static int
rv_put_j(
	uint32_t *word,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return -1;
}

/* Writes a branch offset into a compressed CB-type halfword: 0, or -1 out of range. */
ZC_STUB_STATIC static int
rv_put_cb(
	uint16_t *half,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(half);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return -1;
}

/* Writes a jump offset into a compressed CJ-type halfword: 0, or -1 out of range. */
ZC_STUB_STATIC static int
rv_put_cj(
	uint16_t *half,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(half);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return -1;
}

/* Computes the value a PCREL_HI20 partner relocation refers to, for its PCREL_LO12. */
ZC_STUB_STATIC static int
rv_hi20_value(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *hi_site,
	int64_t *value)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(hi_site);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Applies a PCREL_LO12 relocation from the value of its PCREL_HI20 partner. */
ZC_STUB_STATIC static int
rv_apply_pcrel_lo(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Applies a CALL_PLT pair to the auipc and jalr words. */
ZC_STUB_STATIC static int
rv_apply_call(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Applies a data relocation of size bytes. */
ZC_STUB_STATIC static int
rv_apply_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Checks an input's e_flags against the output's floating ABI and merges its RVC bit. */
ZC_STUB_STATIC static int
rv_check_flags(
	struct lk_ctx *ctx,
	uint32_t e_flags)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(e_flags);

	ZC_STUB();
	return 0;
}
