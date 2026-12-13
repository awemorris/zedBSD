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

#include <stdio.h>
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
 * The size of the PLT entry: adrp, ldr, br and a padding nop.
 */
#define A64_PLT_ENTRY_SIZE	16

/*
 * The instruction words of the PLT entry.
 *
 * Values referenced: [ARMARM] ADRP (x16, the page of the slot), LDR
 * (immediate, 64-bit, unsigned offset; base x16, destination x17), BR (x17)
 * and NOP.  IP0 and IP1 (x16 and x17) are the registers a call may lose to
 * a linker veneer: [AAPCS64] "General-purpose Registers".
 */
#define A64_WORD_ADRP_X16	0x90000010UL
#define A64_WORD_LDR_X17_X16	0xF9400211UL
#define A64_WORD_BR_X17		0xD61F0220UL
#define A64_WORD_NOP		0xD503201FUL

/*
 * The text of a relocation number the table of names does not know, "R_AARCH64_<n>".
 *
 * It is made by a64_reloc_name and used by the diagnostic that asked for it, so a
 * single buffer is enough.
 */
static char a64_unknown_name[32];

/*
 * The relocation types the linker names, in the form [AAELF64] spells them.
 */
static const struct {
	uint32_t type;
	const char *name;
} a64_reloc_names[] = {
	{ ZC_R_AARCH64_NONE, "R_AARCH64_NONE" },
	{ ZC_R_AARCH64_ABS64, "R_AARCH64_ABS64" },
	{ ZC_R_AARCH64_ABS32, "R_AARCH64_ABS32" },
	{ ZC_R_AARCH64_ABS16, "R_AARCH64_ABS16" },
	{ ZC_R_AARCH64_PREL64, "R_AARCH64_PREL64" },
	{ ZC_R_AARCH64_PREL32, "R_AARCH64_PREL32" },
	{ ZC_R_AARCH64_PREL16, "R_AARCH64_PREL16" },
	{ ZC_R_AARCH64_LD_PREL_LO19, "R_AARCH64_LD_PREL_LO19" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, "R_AARCH64_ADR_PREL_LO21" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, "R_AARCH64_ADR_PREL_PG_HI21" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, "R_AARCH64_ADR_PREL_PG_HI21_NC" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, "R_AARCH64_ADD_ABS_LO12_NC" },
	{ ZC_R_AARCH64_LDST8_ABS_LO12_NC, "R_AARCH64_LDST8_ABS_LO12_NC" },
	{ ZC_R_AARCH64_TSTBR14, "R_AARCH64_TSTBR14" },
	{ ZC_R_AARCH64_CONDBR19, "R_AARCH64_CONDBR19" },
	{ ZC_R_AARCH64_JUMP26, "R_AARCH64_JUMP26" },
	{ ZC_R_AARCH64_CALL26, "R_AARCH64_CALL26" },
	{ ZC_R_AARCH64_LDST16_ABS_LO12_NC, "R_AARCH64_LDST16_ABS_LO12_NC" },
	{ ZC_R_AARCH64_LDST32_ABS_LO12_NC, "R_AARCH64_LDST32_ABS_LO12_NC" },
	{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, "R_AARCH64_LDST64_ABS_LO12_NC" },
	{ ZC_R_AARCH64_LDST128_ABS_LO12_NC, "R_AARCH64_LDST128_ABS_LO12_NC" },
	{ ZC_R_AARCH64_ADR_GOT_PAGE, "R_AARCH64_ADR_GOT_PAGE" },
	{ ZC_R_AARCH64_LD64_GOT_LO12_NC, "R_AARCH64_LD64_GOT_LO12_NC" },
	{ ZC_R_AARCH64_TLSGD_ADR_PREL21, "R_AARCH64_TLSGD_ADR_PREL21" },
	{ ZC_R_AARCH64_TLSGD_ADR_PAGE21, "R_AARCH64_TLSGD_ADR_PAGE21" },
	{ ZC_R_AARCH64_TLSGD_ADD_LO12_NC, "R_AARCH64_TLSGD_ADD_LO12_NC" },
	{ ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, "R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21" },
	{ ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, "R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19, "R_AARCH64_TLSIE_LD_GOTTPREL_PREL19" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, "R_AARCH64_TLSLE_ADD_TPREL_HI12" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, "R_AARCH64_TLSLE_ADD_TPREL_LO12" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12, "R_AARCH64_TLSLE_LDST8_TPREL_LO12" },
	{ ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC, "R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12, "R_AARCH64_TLSLE_LDST16_TPREL_LO12" },
	{ ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC, "R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12, "R_AARCH64_TLSLE_LDST32_TPREL_LO12" },
	{ ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC, "R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12, "R_AARCH64_TLSLE_LDST64_TPREL_LO12" },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC, "R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC" },
	{ ZC_R_AARCH64_TLSDESC_ADR_PAGE21, "R_AARCH64_TLSDESC_ADR_PAGE21" },
	{ ZC_R_AARCH64_TLSDESC_LD64_LO12, "R_AARCH64_TLSDESC_LD64_LO12" },
	{ ZC_R_AARCH64_TLSDESC_ADD_LO12, "R_AARCH64_TLSDESC_ADD_LO12" },
	{ ZC_R_AARCH64_TLSDESC_CALL, "R_AARCH64_TLSDESC_CALL" },
	{ ZC_R_AARCH64_COPY, "R_AARCH64_COPY" },
	{ ZC_R_AARCH64_GLOB_DAT, "R_AARCH64_GLOB_DAT" },
	{ ZC_R_AARCH64_JUMP_SLOT, "R_AARCH64_JUMP_SLOT" },
	{ ZC_R_AARCH64_RELATIVE, "R_AARCH64_RELATIVE" },
	{ ZC_R_AARCH64_TLS_DTPMOD64, "R_AARCH64_TLS_DTPMOD64" },
	{ ZC_R_AARCH64_TLS_DTPREL64, "R_AARCH64_TLS_DTPREL64" },
	{ ZC_R_AARCH64_TLS_TPREL64, "R_AARCH64_TLS_TPREL64" },
	{ ZC_R_AARCH64_TLSDESC, "R_AARCH64_TLSDESC" },
	{ ZC_R_AARCH64_IRELATIVE, "R_AARCH64_IRELATIVE" }
};

static const char *a64_reloc_name(uint32_t type);
static int a64_reloc_needs_got(uint32_t type);
static int a64_reloc_is_tls(uint32_t type);
static int a64_reloc_is_pc_relative(uint32_t type);
static int a64_reloc_is_tls_descriptor(uint32_t type);
static uint64_t a64_page(uint64_t address);
static int a64_field_in_section(const struct lk_reloc_site *site, unsigned size);
static int a64_write_data(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint64_t value, unsigned size, int check);
static int a64_patch_word(struct lk_ctx *ctx, const struct lk_reloc_site *site, int64_t value);
static int a64_check_tprel(struct lk_ctx *ctx, const struct lk_reloc_site *site, int64_t tprel, unsigned bits);
static int a64_is_absolute_symbol(const struct lk_symbol *symbol);
static int a64_needs_symbol(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int a64_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int a64_needs_load_time_fixup(const struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int a64_scan_abs64(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_abs_narrow(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_link_time(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_branch(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_got(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_tls_le(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_scan_tls_ie(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_apply_pc_relative(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_apply_tls_le(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_apply_static(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int a64_apply_dynamic(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int a64_relax_tls_gd(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static uint32_t a64_word_movz(unsigned rd, unsigned imm16, unsigned shift);
ZC_STUB_STATIC static uint32_t a64_word_movk(unsigned rd, unsigned imm16, unsigned shift);
ZC_STUB_STATIC static uint32_t a64_word_mrs_tpidr(unsigned rt);
ZC_STUB_STATIC static uint32_t a64_word_add_reg(unsigned rd, unsigned rn, unsigned rm);
ZC_STUB_STATIC static uint32_t a64_word_adrp(unsigned rd, int64_t page_delta);
ZC_STUB_STATIC static uint32_t a64_word_ldr_x_imm(unsigned rt, unsigned rn, unsigned offset);

/*
 * The relocation part of arm64 for the linker.
 *
 * Values referenced: [AAELF64] 2026Q3, the dynamic relocations: R_AARCH64_RELATIVE 1027,
 * GLOB_DAT 1025, JUMP_SLOT 1026, ABS64 257, TLS_TPREL 1030; 1028 and 1029 are the
 * platform's module and offset relocations (the tree's src/rtld/elf.h).
 */
const struct lk_target_ops a64_lk_target_ops = {
	&zc_target_arm64,
	a64_lk_scan,
	a64_lk_apply,
	A64_PLT_ENTRY_SIZE,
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

/*
 * Records the GOT, PLT, TLS and dynamic needs of one relocation: 0, or -1 after a diagnostic.
 *
 * Each type is accepted or refused here with the same decision the apply pass
 * makes, so that a relocation that is refused is refused before the layout.
 */
int
a64_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint32_t type;
	int status;
	int needs_got;
	int is_tls;

	/* Thread-local symbols belong to the TLS relocations and the others to the ordinary ones. */
	status = a64_check_thread_local(ctx, site);
	if (status != 0)
		return -1;

	/* The kinds that read a GOT slot or a thread offset of a symbol cannot be written without one. */
	type = site->reloc->type;
	needs_got = a64_reloc_needs_got(type);
	is_tls = a64_reloc_is_tls(type);
	if (needs_got != 0 || is_tls != 0) {
		status = a64_needs_symbol(ctx, site);
		if (status != 0)
			return -1;
	}

	/* Each kind of relocation reserves what it needs. */
	switch (type) {
	case ZC_R_AARCH64_NONE:
		/* Does nothing, so it uses no symbol: both passes skip it. */
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;

	case ZC_R_AARCH64_ABS64:
		/* A pointer needs a run-time relocation in a position-independent output. */
		status = a64_scan_abs64(ctx, site);
		return status;

	case ZC_R_AARCH64_ABS32:
	case ZC_R_AARCH64_ABS16:
		/* A narrow absolute value cannot be relocated at run time. */
		status = a64_scan_abs_narrow(ctx, site);
		return status;

	case ZC_R_AARCH64_PREL64:
	case ZC_R_AARCH64_PREL32:
	case ZC_R_AARCH64_PREL16:
	case ZC_R_AARCH64_CONDBR19:
	case ZC_R_AARCH64_TSTBR14:
	case ZC_R_AARCH64_ADR_PREL_LO21:
	case ZC_R_AARCH64_ADR_PREL_PG_HI21:
	case ZC_R_AARCH64_ADR_PREL_PG_HI21_NC:
	case ZC_R_AARCH64_ADD_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST8_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST16_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST32_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST64_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST128_ABS_LO12_NC:
		/* These need an address known when the output is linked. */
		status = a64_scan_link_time(ctx, site);
		return status;

	case ZC_R_AARCH64_CALL26:
	case ZC_R_AARCH64_JUMP26:
		/* A branch to a name found at run time goes through the PLT. */
		status = a64_scan_branch(ctx, site);
		return status;

	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
		/* The GOT kinds reserve the symbol's slot. */
		status = a64_scan_got(ctx, site);
		return status;

	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
		/* The local-exec kinds are fixed offsets from the thread pointer. */
		status = a64_scan_tls_le(ctx, site);
		return status;

	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
		/* The initial-exec kinds read the offset from a slot. */
		status = a64_scan_tls_ie(ctx, site);
		return status;

	default:
		break;
	}

	/* The compilers of the tree never make TLS descriptors. */
	if (a64_reloc_is_tls_descriptor(type) != 0) {
		lk_reloc_error(ctx, site, "TLS descriptors are not supported (%s)", a64_reloc_name(type));
		return -1;
	}

	/* Every other number is outside what a user program needs. */
	lk_reloc_error(ctx, site, "unsupported relocation %s", a64_reloc_name(type));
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
	int pic;
	int status;

	/* A position-independent output may need run-time relocations; a static executable never does. */
	pic = lk_output_is_pic(ctx);
	if (pic != 0) {
		status = a64_apply_dynamic(ctx, site);
		return status;
	}

	/* A static executable writes every value as the link made it. */
	status = a64_apply_static(ctx, site);
	return status;
}

/*
 * Writes one PLT entry: adrp x16, ldr x17 from the GOT slot, br x17, nop.
 *
 * The adrp reaches the page of the slot from the page of the entry (a
 * distance in units of 4096, in the 21 bits the instruction holds) and the
 * ldr adds the offset of the slot within its page, counted in 8-byte words.
 */
void
a64_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	uint64_t pages;
	uint64_t word;
	uint64_t offset;

	/* The page distance in units of 4096, in the 21 bits the adrp holds. */
	pages = ((a64_page(got_slot_address) - a64_page(entry_address)) >> 12) & 0x1FFFFFUL;

	/* adrp x16: the low two bits go to bits 30:29 and the other 19 to bits 23:5. */
	word = A64_WORD_ADRP_X16 | ((pages & 3UL) << 29) | ((pages >> 2) << 5);
	zc_put_le(entry, word, 4);

	/* ldr x17, [x16, #offset]: the offset of the slot in its page, counted in 8-byte words, in bits 21:10. */
	offset = (got_slot_address & 0xFFFUL) >> 3;
	word = A64_WORD_LDR_X17_X16 | (offset << 10);
	zc_put_le(entry + 4, word, 4);

	/* br x17 jumps to the address the slot holds. */
	zc_put_le(entry + 8, A64_WORD_BR_X17, 4);

	/* A nop pads the entry to 16 bytes. */
	zc_put_le(entry + 12, A64_WORD_NOP, 4);
}

/* "R_AARCH64_CALL26"; "R_AARCH64_<n>" for others. */
static const char *
a64_reloc_name(
	uint32_t type)
{
	size_t index;

	/* The numbers [AAELF64] names. */
	for (index = 0;
	     index < ZC_COUNTOF(a64_reloc_names);
	     index++) {
		if (a64_reloc_names[index].type == type)
			return a64_reloc_names[index].name;
	}

	/* Any other number is written as it is. */
	sprintf(a64_unknown_name, "R_AARCH64_%lu", (unsigned long)type);
	return a64_unknown_name;
}

/* Tells whether a relocation type reads the GOT slot of its symbol: 1 or 0. */
static int
a64_reloc_needs_got(
	uint32_t type)
{
	/* The two halves of a GOT load. */
	switch (type) {
	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
		return 1;

	default:
		break;
	}

	/* An ordinary relocation. */
	return 0;
}

/* Tells whether a relocation type belongs to the thread-local models: 1 or 0. */
static int
a64_reloc_is_tls(
	uint32_t type)
{
	/* The general-dynamic, initial-exec and local-exec kinds and the descriptor kinds. */
	switch (type) {
	case ZC_R_AARCH64_TLSGD_ADR_PREL21:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSGD_ADD_LO12_NC:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
	case ZC_R_AARCH64_TLSIE_LD_GOTTPREL_PREL19:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G2:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G1_NC:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0:
	case ZC_R_AARCH64_TLSLE_MOVW_TPREL_G0_NC:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
		return 1;

	default:
		break;
	}

	/* The descriptor kinds are thread-local as well. */
	if (a64_reloc_is_tls_descriptor(type) != 0)
		return 1;

	/* An ordinary relocation. */
	return 0;
}

/* Tells whether a relocation type is a displacement from the place, S + A - P, before its field is cut out: 1 or 0. */
static int
a64_reloc_is_pc_relative(
	uint32_t type)
{
	/* The data differences, the branches and the one address form that is not page-based. */
	switch (type) {
	case ZC_R_AARCH64_PREL64:
	case ZC_R_AARCH64_PREL32:
	case ZC_R_AARCH64_PREL16:
	case ZC_R_AARCH64_CALL26:
	case ZC_R_AARCH64_JUMP26:
	case ZC_R_AARCH64_CONDBR19:
	case ZC_R_AARCH64_TSTBR14:
	case ZC_R_AARCH64_ADR_PREL_LO21:
		return 1;

	default:
		break;
	}

	/* A page difference, an absolute value or a thread offset. */
	return 0;
}

/* Tells whether a relocation type is one of the TLS descriptor kinds (numbers 560 to 569): 1 or 0. */
static int
a64_reloc_is_tls_descriptor(
	uint32_t type)
{
	/* [AAELF64] numbers the descriptor kinds 560 to 569 in one run. */
	if (type >= 560U && type <= 569U)
		return 1;

	/* Any other number. */
	return 0;
}

/* Returns the 4 KiB page of an address. */
static uint64_t
a64_page(
	uint64_t address)
{
	/* The low 12 bits are the offset in the page. */
	return address & ~(uint64_t)0xFFF;
}

/* Tells whether size bytes at the place lie inside the section the relocation belongs to: 1 or 0. */
static int
a64_field_in_section(
	const struct lk_reloc_site *site,
	unsigned size)
{
	uint64_t offset;
	uint64_t section_size;

	/* The field starts at or before the end of the section. */
	offset = site->reloc->offset;
	section_size = lk_section_size(site->section);
	if (offset > section_size)
		return 0;

	/* And ends at or before it. */
	if (section_size - offset < size)
		return 0;

	/* All the bytes are in the section. */
	return 1;
}

/*
 * Writes a data field of size bytes, least significant byte first.
 *
 * Check: 0 none, 1 signed, 2 the range of S + A of [AAELF64]: the value fits as a signed or as an unsigned number.
 */
static int
a64_write_data(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint64_t value,
	unsigned size,
	int check)
{
	int64_t signed_value;
	int64_t low;
	int64_t high;
	int status;
	int inside;

	/* The field lies inside the section the relocation belongs to. */
	inside = a64_field_in_section(site, size);
	if (inside == 0) {
		lk_reloc_error(ctx, site, "the %u-byte field of %s extends past the end of the section", size, a64_reloc_name(site->reloc->type));
		return -1;
	}

	/* A signed field holds -2^(bits-1) up to 2^(bits-1) - 1. */
	if (check == 1) {
		status = lk_check_signed(ctx, site, (int64_t)value, size * 8U);
		if (status != 0)
			return -1;
	}

	/* The other check accepts what fits signed or unsigned: -2^(bits-1) up to 2^bits - 1. */
	if (check == 2) {
		signed_value = (int64_t)value;
		low = -((int64_t)1 << (size * 8U - 1U));
		high = ((int64_t)1 << (size * 8U)) - 1;
		if (signed_value < low || signed_value > high) {
			lk_reloc_error(ctx, site, "relocation of type %lu against `%s' out of range: 0x%lx does not fit in %u bits", (unsigned long)site->reloc->type, lk_symbol_name(site->symbol), (unsigned long)value, size * 8U);
			return -1;
		}
	}

	/* Stores the low bytes, least significant first. */
	zc_put_le(site->bytes, value, size);

	/* Succeeded. */
	return 0;
}

/* Writes value, as the relocation's type cuts it, into the instruction at the place. */
static int
a64_patch_word(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	int64_t value)
{
	const char *message;
	uint32_t word;
	int status;
	int inside;

	/* The instruction lies inside the section the relocation belongs to. */
	inside = a64_field_in_section(site, 4);
	if (inside == 0) {
		lk_reloc_error(ctx, site, "the instruction of %s extends past the end of the section", a64_reloc_name(site->reloc->type));
		return -1;
	}

	/* The field of the instruction that the type names takes the value, or refuses it. */
	word = (uint32_t)zc_get_le(site->bytes, 4);
	message = "";
	status = a64_patch_field(site->reloc->type, &word, value, &message);
	if (status != 0) {
		lk_reloc_error(ctx, site, "relocation %s against `%s': %s", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol), message);
		return -1;
	}

	/* Stores the instruction. */
	zc_put_le(site->bytes, word, 4);

	/* Succeeded. */
	return 0;
}

/* Range of lk_tls_tp_offset's value for the field: 0 up to 2^bits - 1. */
static int
a64_check_tprel(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	int64_t tprel,
	unsigned bits)
{
	int64_t limit;

	/* The field holds the offset from the thread pointer as a number of that many bits. */
	limit = (int64_t)1 << bits;
	if (tprel >= 0 && tprel < limit)
		return 0;

	/* Reports what did not fit. */
	lk_reloc_error(ctx, site, "relocation %s against `%s': thread-local offset 0x%lx does not fit in %u bits", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol), (unsigned long)tprel, bits);
	return -1;
}

/* Tells whether a symbol has no address that depends on where the output is loaded: 1 or 0. */
static int
a64_is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols are places in the image, so they move with the load address. */
	return 0;
}

/* The relocation must name a symbol. */
static int
a64_needs_symbol(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	/* Symbol number 0 names none. */
	if (site->symbol != NULL)
		return 0;

	/* The kind computes from a symbol's place. */
	lk_reloc_error(ctx, site, "%s needs a symbol", a64_reloc_name(site->reloc->type));
	return -1;
}

/* A thread-local symbol belongs to the TLS relocations, and they to it. */
static int
a64_check_thread_local(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct lk_symbol *symbol;
	uint32_t type;
	int symbol_is_tls;
	int reloc_is_tls;

	/* A relocation with no symbol, or one against a name with no definition here, says nothing about the symbol. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	if (symbol->state != LK_SYM_DEFINED)
		return 0;

	/* A symbol is thread-local by its type, or by the section it names (a section's own symbol). */
	symbol_is_tls = 0;
	if (symbol->type == ZC_STT_TLS)
		symbol_is_tls = 1;
	if (symbol->section != NULL && (symbol->section->section->flags & ZC_SHF_TLS) != 0)
		symbol_is_tls = 1;

	/* A relocation that does nothing has no use for the symbol. */
	type = site->reloc->type;
	if (type == ZC_R_AARCH64_NONE)
		return 0;
	reloc_is_tls = a64_reloc_is_tls(type);

	/* A TLS model against an ordinary symbol. */
	if (reloc_is_tls != 0 && symbol_is_tls == 0) {
		lk_reloc_error(ctx, site, "%s against the symbol `%s', which is not thread-local", a64_reloc_name(type), symbol->name);
		return -1;
	}

	/* An ordinary relocation against a thread-local symbol. */
	if (reloc_is_tls == 0 && symbol_is_tls != 0) {
		lk_reloc_error(ctx, site, "%s against the thread-local symbol `%s'", a64_reloc_name(type), symbol->name);
		return -1;
	}

	/* They agree. */
	return 0;
}

/* Tells whether the pointer at the place needs the loader to write it: a position-independent output and a symbol that moves or is found at run time: 1 or 0. */
static int
a64_needs_load_time_fixup(
	const struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct lk_symbol *symbol;
	int pic;
	int absolute;
	int dynamic;
	int local;

	/* A static executable keeps every address as the link made it. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0)
		return 0;

	/* A relocation with no symbol is a plain number. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;

	/* An absolute value, or a name that resolves to 0, needs no help from the loader. */
	absolute = a64_is_absolute_symbol(symbol);
	if (absolute != 0)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0)
		return 0;

	/* The loader must add the base or look the name up. */
	return 1;
}

/* R_AARCH64_ABS64: a run-time relocation in a position-independent output. */
static int
a64_scan_abs64(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int fixup;
	int writable;

	/* A static executable, an absolute value or a name that resolves to 0 needs nothing. */
	fixup = a64_needs_load_time_fixup(ctx, site);
	if (fixup == 0)
		return 0;

	/* The loader must write the place, which needs a section it may write. */
	writable = lk_section_is_writable(site->section);
	if (writable == 0) {
		lk_reloc_error(ctx, site, "%s against `%s' in a read-only section would need a text relocation", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* One dynamic relocation is made when the place is applied. */
	lk_reserve_dynamic(ctx, 1);
	return 0;
}

/* R_AARCH64_ABS32 and ABS16: refused when the loader would have to write them. */
static int
a64_scan_abs_narrow(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int fixup;

	/* No run-time relocation of 32 or 16 bits exists, so an address that moves cannot be held. */
	fixup = a64_needs_load_time_fixup(ctx, site);
	if (fixup != 0) {
		lk_reloc_error(ctx, site, "%s cannot be used in a position-independent output; recompile with -fPIC", a64_reloc_name(site->reloc->type));
		return -1;
	}

	/* The value is known when the output is linked. */
	return 0;
}

/* The kinds that need the address of a name bound at link time. */
static int
a64_scan_link_time(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int dynamic;

	/* A relocation with no symbol is a plain number. */
	if (site->symbol == NULL)
		return 0;

	/* A name found at run time has no address now, and there is no copy relocation. */
	dynamic = lk_symbol_is_dynamic(ctx, site->symbol);
	if (dynamic != 0) {
		lk_reloc_error(ctx, site, "%s against the run-time symbol `%s'; recompile with -fPIC", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* The address is known at link time. */
	return 0;
}

/* R_AARCH64_CALL26 and JUMP26: through the PLT when the name is found at run time. */
static int
a64_scan_branch(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int dynamic;

	/* A relocation with no symbol is a plain number. */
	if (site->symbol == NULL)
		return 0;

	/* A name bound at link time is reached directly. */
	dynamic = lk_symbol_is_dynamic(ctx, site->symbol);
	if (dynamic == 0)
		return 0;

	/* A call to a name found at run time goes through the symbol's PLT entry. */
	lk_plt_entry(ctx, site->symbol);
	return 0;
}

/* The GOT kinds: a slot of the symbol's address. */
static int
a64_scan_got(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	/* The slot holds the symbol's own address, so an addend has nowhere to go. */
	if (site->reloc->addend != 0) {
		lk_reloc_error(ctx, site, "GOT reference with addend (%s against `%s')", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* Reserves the symbol's slot. */
	lk_got_slot(ctx, site->symbol);
	return 0;
}

/* The local-exec kinds: a fixed offset from the thread pointer, for a symbol of this executable. */
static int
a64_scan_tls_le(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int shared;
	int dynamic;

	/* A shared object's block is placed by the loader, so no fixed offset is known. */
	shared = lk_output_is_shared(ctx);
	if (shared != 0) {
		lk_reloc_error(ctx, site, "local-exec TLS in a shared object (%s against `%s')", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* A symbol of another module has its block placed by the loader as well. */
	dynamic = lk_symbol_is_dynamic(ctx, site->symbol);
	if (dynamic != 0) {
		lk_reloc_error(ctx, site, "%s against `%s', which is found at run time", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* The offset is known when the output is linked. */
	return 0;
}

/* The initial-exec kinds: a slot that holds the offset from the thread pointer. */
static int
a64_scan_tls_ie(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int shared;

	/* The slot holds the symbol's own offset, so an addend has nowhere to go. */
	if (site->reloc->addend != 0) {
		lk_reloc_error(ctx, site, "%s against `%s' with an addend", a64_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
		return -1;
	}

	/* Reserves the symbol's slot. */
	lk_tls_ie_slot(ctx, site->symbol);

	/* A shared object that reads an offset from the thread pointer needs its block placed at start-up. */
	shared = lk_output_is_shared(ctx);
	if (shared != 0)
		lk_mark_static_tls(ctx);
	return 0;
}

/* The kinds that are a displacement from the place: S + A - P, through the PLT entry for a branch to a name found at run time. */
static int
a64_apply_pc_relative(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	uint64_t target;
	uint64_t value;
	int branch;
	int has_entry;
	int weak;
	int status;

	/* The address the relocation goes to, and whether it is a branch. */
	type = site->reloc->type;
	symbol = site->symbol;
	target = site->value;
	branch = 0;
	if (type == ZC_R_AARCH64_CALL26 || type == ZC_R_AARCH64_JUMP26)
		branch = 1;

	/* A branch to a symbol with a PLT entry goes to the entry. */
	has_entry = 0;
	if (branch != 0 && symbol != NULL)
		has_entry = lk_has_plt_entry(symbol);
	if (has_entry != 0)
		target = lk_plt_entry_address(ctx, lk_symbol_plt_index(symbol));

	/* A branch to a name nothing defines, with no PLT entry, goes to the next instruction: the call does nothing. */
	weak = 0;
	if (branch != 0 && has_entry == 0 && symbol != NULL)
		weak = lk_symbol_is_undefined_weak(symbol);
	if (weak != 0) {
		status = a64_patch_word(ctx, site, 4);
		return status;
	}

	/* S + A - P. */
	value = target + (uint64_t)site->reloc->addend - site->place;

	/* The data differences have their own widths and checks. */
	switch (type) {
	case ZC_R_AARCH64_PREL64:
		status = a64_write_data(ctx, site, value, 8, 0);
		return status;

	case ZC_R_AARCH64_PREL32:
		status = a64_write_data(ctx, site, value, 4, 1);
		return status;

	case ZC_R_AARCH64_PREL16:
		status = a64_write_data(ctx, site, value, 2, 1);
		return status;

	default:
		break;
	}

	/* The instruction fields take the displacement as it is. */
	status = a64_patch_word(ctx, site, (int64_t)value);
	return status;
}

/* The local-exec kinds: the offset from the thread pointer of S + A, in the field the type names. */
static int
a64_apply_tls_le(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int64_t tprel;
	unsigned bits;
	int status;

	/* The offset of the symbol's address plus the addend from the thread pointer. */
	tprel = lk_tls_tp_offset(ctx, site->value + (uint64_t)site->reloc->addend);

	/* The kinds without _NC check that the offset fits their field: 24 bits for the upper half, 12 for the lower. */
	bits = 0;
	switch (site->reloc->type) {
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
		bits = 24;
		break;

	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
		bits = 12;
		break;

	default:
		break;
	}
	if (bits != 0) {
		status = a64_check_tprel(ctx, site, tprel, bits);
		if (status != 0)
			return -1;
	}

	/* The field takes the offset and cuts out its own bits. */
	status = a64_patch_word(ctx, site, tprel);
	return status;
}

/* Applies a relocation of a static executable. */
static int
a64_apply_static(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint64_t slot;
	uint64_t value;
	uint32_t type;
	int64_t pages;
	int pc_relative;
	int status;

	/* The displacements from the place have a rule of their own. */
	type = site->reloc->type;
	pc_relative = a64_reloc_is_pc_relative(type);
	if (pc_relative != 0) {
		status = a64_apply_pc_relative(ctx, site);
		return status;
	}

	/* S + A, and the kinds that take a page, a slot or a thread offset. */
	value = site->value + (uint64_t)site->reloc->addend;
	switch (type) {
	case ZC_R_AARCH64_NONE:
		/* Nothing to do. */
		return 0;

	case ZC_R_AARCH64_ABS64:
		status = a64_write_data(ctx, site, value, 8, 0);
		return status;

	case ZC_R_AARCH64_ABS32:
		status = a64_write_data(ctx, site, value, 4, 2);
		return status;

	case ZC_R_AARCH64_ABS16:
		status = a64_write_data(ctx, site, value, 2, 2);
		return status;

	case ZC_R_AARCH64_ADR_PREL_PG_HI21:
	case ZC_R_AARCH64_ADR_PREL_PG_HI21_NC:
		/* Page(S + A) - Page(P). */
		pages = (int64_t)(a64_page(value) - a64_page(site->place));
		status = a64_patch_word(ctx, site, pages);
		return status;

	case ZC_R_AARCH64_ADD_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST8_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST16_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST32_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST64_ABS_LO12_NC:
	case ZC_R_AARCH64_LDST128_ABS_LO12_NC:
		/* S + A; the field cuts out the low 12 bits and scales them. */
		status = a64_patch_word(ctx, site, (int64_t)value);
		return status;

	case ZC_R_AARCH64_ADR_GOT_PAGE:
		/* Page(G(GDAT(S))) - Page(P). */
		slot = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));
		pages = (int64_t)(a64_page(slot) - a64_page(site->place));
		status = a64_patch_word(ctx, site, pages);
		return status;

	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
		/* G(GDAT(S)): the field cuts out the low 12 bits of the slot's address. */
		slot = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));
		status = a64_patch_word(ctx, site, (int64_t)slot);
		return status;

	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
		/* Page(G(GTPREL(S))) - Page(P). */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_ie_index(site->symbol));
		pages = (int64_t)(a64_page(slot) - a64_page(site->place));
		status = a64_patch_word(ctx, site, pages);
		return status;

	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
		/* G(GTPREL(S)): the field cuts out the low 12 bits of the slot's address. */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_ie_index(site->symbol));
		status = a64_patch_word(ctx, site, (int64_t)slot);
		return status;

	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
		status = a64_apply_tls_le(ctx, site);
		return status;

	default:
		break;
	}

	/* The scan refused every other number; reaching here is a bug. */
	zc_internal_error(__FILE__, __LINE__, "a relocation the scan refused reached the apply pass");
	return -1;
}

/* Applies a relocation of a PIE or shared object, emitting dynamic relocations. */
static int
a64_apply_dynamic(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint64_t value;
	int status;
	int fixup;
	int dynamic;

	/* Only a pointer can be left to the loader; every other kind is written as in a static executable. */
	if (site->reloc->type != ZC_R_AARCH64_ABS64) {
		status = a64_apply_static(ctx, site);
		return status;
	}

	/* A pointer to an absolute value or to a name that resolves to 0 is written as it is. */
	value = site->value + (uint64_t)site->reloc->addend;
	fixup = a64_needs_load_time_fixup(ctx, site);
	if (fixup == 0) {
		status = a64_write_data(ctx, site, value, 8, 0);
		return status;
	}

	/* A name found at run time: the loader writes it, the field starts as 0. */
	symbol = site->symbol;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0) {
		status = lk_emit_dynamic(ctx, site->place, a64_lk_target_ops.dyn_abs64, symbol, site->reloc->addend);
		if (status != 0)
			return -1;
		status = a64_write_data(ctx, site, 0, 8, 0);
		return status;
	}

	/* A definition here: the loader adds the base to the value written. */
	status = lk_emit_dynamic(ctx, site->place, a64_lk_target_ops.dyn_relative, NULL, (int64_t)value);
	if (status != 0)
		return -1;
	status = a64_write_data(ctx, site, value, 8, 0);
	return status;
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
