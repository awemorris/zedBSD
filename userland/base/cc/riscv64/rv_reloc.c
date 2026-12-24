/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 relocations of the linker: the U, I, S, B and J field
 * computations, CALL_PLT pairs, the PCREL_LO12 relocations that point at
 * their PCREL_HI20 partner, GOT and PLT, TLS for variant I, the floating ABI
 * the inputs must share and the check of their e_flags.  R_RISCV_ALIGN is refused (the inputs are built
 * without linker relaxation); R_RISCV_RELAX asks for an optimization the
 * linker does not make, so it is skipped.
 *
 * The GOT and PLT slots and their dynamic relocations are made by the core
 * of the linker; this part writes the fields of the code and data that use
 * them, and reserves and emits the dynamic relocations of data words.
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
#include "riscv64/rv.h"

/*
 * The size of one PLT entry: auipc, ld, jalr and a nop.
 */
#define RV_PLT_ENTRY_SIZE	16

/*
 * The words of a PLT entry before the distance to the GOT slot is put in.
 *
 * Values referenced: [RVISA] 20240411, "RV32/64G Instruction Set Listings": AUIPC (opcode 0x17),
 * LD (opcode 0x03, funct3 3), JALR (opcode 0x67, funct3 0) and the nop addi x0, x0, 0.
 * [RVPSABI] v1.0, "Integer Register Convention": t1 is x6 and t3 is x28.  The entry is
 * auipc t3, hi; ld t3, lo(t3); jalr t1, 0(t3); nop, so rd and rs1 of the first two words are
 * 28 << 7 and 28 << 15, and the third has rd 6 << 7 and rs1 28 << 15.
 */
#define RV_PLT_AUIPC_T3		0x00000E17U
#define RV_PLT_LD_T3_T3		0x000E3E03U
#define RV_PLT_JALR_T1_T3	0x000E0367U
#define RV_PLT_NOP		0x00000013U

/*
 * The relocation numbers of the ULEB128 pairs, which the v1.0 psABI does not list.
 */
#define RV_R_SET_ULEB128	60U
#define RV_R_SUB_ULEB128	61U

/*
 * The e_flags bit of a RV32E object.
 *
 * Values referenced: [RVPSABI] v1.0, "ELF Object Files", File Header (e_flags): EF_RISCV_RVE 0x0008.
 */
#define RV_EF_RVE		0x0008U

/*
 * The range of a value that can be split into a 20-bit upper part and a signed 12-bit lower
 * part: the upper part is (value + 0x800) >> 12 and must fit 20 bits as a signed number.
 */
#define RV_SPLIT_MIN		(-(((int64_t)1) << 31) - 0x800)
#define RV_SPLIT_MAX		((((int64_t)1) << 31) - 0x800 - 1)

/*
 * The relocation types the linker names, in the form the psABI spells them.
 *
 * Values referenced: [RVPSABI] v1.0, "Relocations", Table 9.
 */
static const struct {
	uint32_t type;
	const char *name;
} rv_reloc_names[] = {
	{ ZC_R_RISCV_NONE, "R_RISCV_NONE" },
	{ ZC_R_RISCV_32, "R_RISCV_32" },
	{ ZC_R_RISCV_64, "R_RISCV_64" },
	{ ZC_R_RISCV_RELATIVE, "R_RISCV_RELATIVE" },
	{ ZC_R_RISCV_COPY, "R_RISCV_COPY" },
	{ ZC_R_RISCV_JUMP_SLOT, "R_RISCV_JUMP_SLOT" },
	{ ZC_R_RISCV_TLS_DTPMOD32, "R_RISCV_TLS_DTPMOD32" },
	{ ZC_R_RISCV_TLS_DTPMOD64, "R_RISCV_TLS_DTPMOD64" },
	{ ZC_R_RISCV_TLS_DTPREL32, "R_RISCV_TLS_DTPREL32" },
	{ ZC_R_RISCV_TLS_DTPREL64, "R_RISCV_TLS_DTPREL64" },
	{ ZC_R_RISCV_TLS_TPREL32, "R_RISCV_TLS_TPREL32" },
	{ ZC_R_RISCV_TLS_TPREL64, "R_RISCV_TLS_TPREL64" },
	{ ZC_R_RISCV_BRANCH, "R_RISCV_BRANCH" },
	{ ZC_R_RISCV_JAL, "R_RISCV_JAL" },
	{ ZC_R_RISCV_CALL, "R_RISCV_CALL" },
	{ ZC_R_RISCV_CALL_PLT, "R_RISCV_CALL_PLT" },
	{ ZC_R_RISCV_GOT_HI20, "R_RISCV_GOT_HI20" },
	{ ZC_R_RISCV_TLS_GOT_HI20, "R_RISCV_TLS_GOT_HI20" },
	{ ZC_R_RISCV_TLS_GD_HI20, "R_RISCV_TLS_GD_HI20" },
	{ ZC_R_RISCV_PCREL_HI20, "R_RISCV_PCREL_HI20" },
	{ ZC_R_RISCV_PCREL_LO12_I, "R_RISCV_PCREL_LO12_I" },
	{ ZC_R_RISCV_PCREL_LO12_S, "R_RISCV_PCREL_LO12_S" },
	{ ZC_R_RISCV_HI20, "R_RISCV_HI20" },
	{ ZC_R_RISCV_LO12_I, "R_RISCV_LO12_I" },
	{ ZC_R_RISCV_LO12_S, "R_RISCV_LO12_S" },
	{ ZC_R_RISCV_TPREL_HI20, "R_RISCV_TPREL_HI20" },
	{ ZC_R_RISCV_TPREL_LO12_I, "R_RISCV_TPREL_LO12_I" },
	{ ZC_R_RISCV_TPREL_LO12_S, "R_RISCV_TPREL_LO12_S" },
	{ ZC_R_RISCV_TPREL_ADD, "R_RISCV_TPREL_ADD" },
	{ ZC_R_RISCV_ADD8, "R_RISCV_ADD8" },
	{ ZC_R_RISCV_ADD16, "R_RISCV_ADD16" },
	{ ZC_R_RISCV_ADD32, "R_RISCV_ADD32" },
	{ ZC_R_RISCV_ADD64, "R_RISCV_ADD64" },
	{ ZC_R_RISCV_SUB8, "R_RISCV_SUB8" },
	{ ZC_R_RISCV_SUB16, "R_RISCV_SUB16" },
	{ ZC_R_RISCV_SUB32, "R_RISCV_SUB32" },
	{ ZC_R_RISCV_SUB64, "R_RISCV_SUB64" },
	{ ZC_R_RISCV_ALIGN, "R_RISCV_ALIGN" },
	{ ZC_R_RISCV_RVC_BRANCH, "R_RISCV_RVC_BRANCH" },
	{ ZC_R_RISCV_RVC_JUMP, "R_RISCV_RVC_JUMP" },
	{ ZC_R_RISCV_RVC_LUI, "R_RISCV_RVC_LUI" },
	{ ZC_R_RISCV_RELAX, "R_RISCV_RELAX" },
	{ ZC_R_RISCV_SUB6, "R_RISCV_SUB6" },
	{ ZC_R_RISCV_SET6, "R_RISCV_SET6" },
	{ ZC_R_RISCV_SET8, "R_RISCV_SET8" },
	{ ZC_R_RISCV_SET16, "R_RISCV_SET16" },
	{ ZC_R_RISCV_SET32, "R_RISCV_SET32" },
	{ ZC_R_RISCV_32_PCREL, "R_RISCV_32_PCREL" },
	{ ZC_R_RISCV_IRELATIVE, "R_RISCV_IRELATIVE" },
	{ RV_R_SET_ULEB128, "R_RISCV_SET_ULEB128" },
	{ RV_R_SUB_ULEB128, "R_RISCV_SUB_ULEB128" }
};

/*
 * The text of a relocation number the table of names does not know, "R_RISCV_<n>".
 *
 * It is made by rv_reloc_name and used by the diagnostic that asked for it, so a single buffer
 * is enough.
 */
static char rv_unknown_name[32];

static int rv_reloc_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_reloc_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void rv_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);
static const char *rv_float_abi_name(uint32_t abi);

/*
 * The relocation part of riscv64 for the linker.  The psABI has no GLOB_DAT: a GOT slot takes
 * R_RISCV_64.
 *
 * Values referenced: [RVPSABI] v1.0, "Relocations": R_RISCV_RELATIVE 3, 64 2, JUMP_SLOT 5,
 * TLS_TPREL64 11, TLS_DTPMOD64 7, TLS_DTPREL64 9; the DTP offset bias 0x800 of the
 * "Thread Local Storage" section.
 */
const struct lk_target_ops rv_lk_target_ops = {
	&zc_target_riscv64,
	rv_reloc_scan,
	rv_reloc_apply,
	RV_PLT_ENTRY_SIZE,
	rv_write_plt_entry,
	3,
	2,
	5,
	2,
	11,
	7,
	9,
	0x800,
	0x00,
	0,
	NULL,
	0
};

/*
 * Settles the floating ABI of a riscv64 output: the one of the first input
 * object, which every other input object must have too.  The output's e_flags
 * get it; 0, or -1 after a diagnostic for each object that differs.
 *
 * Values referenced: [RVPSABI] v1.0, "ELF Object Files", File Header (e_flags): the floating-point
 * ABI is bits 1 and 2 (0 soft, 2 single, 4 double, 6 quad).
 */
int
lk_riscv_settle_float_abi(
	struct lk_ctx *ctx)
{
	struct lk_file *file;
	uint32_t abi;
	uint32_t first_abi;
	size_t index;
	int found;
	int status;

	/* Looks at every relocatable object of the link; the synthetic common file is none. */
	found = 0;
	first_abi = 0;
	status = 0;
	for (index = 0; index < ctx->files.count; index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		if (file->kind != LK_FILE_OBJECT || file->object == &ctx->common_object)
			continue;
		abi = file->object->elf_flags & ZC_EF_RISCV_FLOAT_ABI_MASK;

		/* The first object names the ABI. */
		if (found == 0) {
			found = 1;
			first_abi = abi;
			continue;
		}

		/* A caller and a callee of two ABIs disagree about the registers. */
		if (abi != first_abi) {
			zc_error(ctx->diag, NULL, "%s: can't link %s-float modules with %s-float modules (e_flags 0x%lx)", file->name, rv_float_abi_name(abi), rv_float_abi_name(first_abi), (unsigned long)file->object->elf_flags);
			status = -1;
		}
	}

	/* Refuses the link after all its mismatches were said. */
	if (status != 0)
		return -1;

	/* The output names the ABI of its inputs; a link with no object keeps the target's. */
	if (found != 0)
		ctx->elf_flags = (ctx->elf_flags & ~ZC_EF_RISCV_FLOAT_ABI_MASK) | first_abi;

	/* Succeeded: the output has one ABI. */
	return 0;
}

static int rv_split_hi_lo(int64_t value, uint32_t *hi20, int32_t *lo12);
static uint32_t rv_put_u(uint32_t word, uint32_t hi20);
static uint32_t rv_put_i(uint32_t word, int32_t lo12);
static uint32_t rv_put_s(uint32_t word, int32_t lo12);
static int rv_put_b(uint32_t *word, int64_t offset);
static int rv_put_j(uint32_t *word, int64_t offset);
static int rv_put_cb(uint16_t *half, int64_t offset);
static int rv_put_cj(uint16_t *half, int64_t offset);
static int rv_hi20_value(struct lk_ctx *ctx, const struct lk_reloc_site *hi_site, int64_t *value);
static int rv_apply_pcrel_lo(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_apply_call(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_apply_data(struct lk_ctx *ctx, struct lk_reloc_site *site, unsigned size);
static int rv_check_flags(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint32_t e_flags);

static const char *rv_reloc_name(uint32_t type);
static int rv_field_in_section(const struct lk_reloc_site *site, unsigned size);
static int rv_needs_symbol(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int rv_is_hi20_type(uint32_t type);
static int rv_is_tls_relocation(uint32_t type);
static int rv_is_absolute_symbol(const struct lk_symbol *symbol);
static int rv_is_first_relocation(const struct lk_reloc_site *site);
static int rv_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int rv_reject_run_time_symbol(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int rv_scan_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_scan_call(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_scan_got(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_scan_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_scan_absolute(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_find_hi_reloc(const struct lk_input_section *section, uint64_t offset, uint32_t *index);
static int rv_write_hi20(struct lk_ctx *ctx, struct lk_reloc_site *site, int64_t value);
static int rv_write_lo12(struct lk_ctx *ctx, struct lk_reloc_site *site, int64_t value, int store);
static int rv_apply_branch(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int rv_apply_data64(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int64_t rv_slot_displacement(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint32_t index);

/* Records the GOT, PLT, TLS and dynamic needs of one relocation. */
static int
rv_reloc_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint32_t type;
	uint32_t e_flags;
	int first;
	int status;

	/* The first relocation of an input is the time to look at the input's own e_flags. */
	first = rv_is_first_relocation(site);
	if (first != 0) {
		e_flags = lk_input_elf_flags(site->section);
		status = rv_check_flags(ctx, site, e_flags);
		if (status != 0)
			return -1;
	}

	/* Thread-local symbols belong to the TLS relocations and the others to the ordinary ones. */
	status = rv_check_thread_local(ctx, site);
	if (status != 0)
		return -1;

	/* Each kind of relocation reserves what it needs. */
	type = site->reloc->type;
	switch (type) {
	case ZC_R_RISCV_NONE:
	case ZC_R_RISCV_RELAX:
	case ZC_R_RISCV_TPREL_ADD:
		/* Do nothing, so they use no symbol: both passes skip them. */
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;

	case ZC_R_RISCV_ALIGN:
		/* The padding of an aligned place is only valid if the linker shortens it, which it does not do. */
		lk_reloc_error(ctx, site, "input assembled with linker relaxation (R_RISCV_ALIGN); rebuild it with -mno-relax");
		return -1;

	case ZC_R_RISCV_32:
	case ZC_R_RISCV_64:
		/* The absolute data words need a run-time relocation in a position-independent output. */
		status = rv_scan_data(ctx, site);
		return status;

	case ZC_R_RISCV_ADD8:
	case ZC_R_RISCV_ADD16:
	case ZC_R_RISCV_ADD32:
	case ZC_R_RISCV_ADD64:
	case ZC_R_RISCV_SUB6:
	case ZC_R_RISCV_SUB8:
	case ZC_R_RISCV_SUB16:
	case ZC_R_RISCV_SUB32:
	case ZC_R_RISCV_SUB64:
	case ZC_R_RISCV_SET6:
	case ZC_R_RISCV_SET8:
	case ZC_R_RISCV_SET16:
	case ZC_R_RISCV_SET32:
	case ZC_R_RISCV_32_PCREL:
	case ZC_R_RISCV_BRANCH:
	case ZC_R_RISCV_JAL:
	case ZC_R_RISCV_RVC_BRANCH:
	case ZC_R_RISCV_RVC_JUMP:
	case ZC_R_RISCV_PCREL_HI20:
		/* The label differences and the place-relative fields are fixed at link time, which a name found at run time cannot give. */
		status = rv_reject_run_time_symbol(ctx, site);
		return status;

	case ZC_R_RISCV_CALL:
	case ZC_R_RISCV_CALL_PLT:
		/* A call to a name found at run time goes through the symbol's PLT entry. */
		status = rv_scan_call(ctx, site);
		return status;

	case ZC_R_RISCV_GOT_HI20:
		/* The GOT kind reserves the symbol's slot. */
		status = rv_scan_got(ctx, site);
		return status;

	case ZC_R_RISCV_TLS_GOT_HI20:
	case ZC_R_RISCV_TLS_GD_HI20:
	case ZC_R_RISCV_TPREL_HI20:
	case ZC_R_RISCV_TPREL_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_S:
		/* The thread-local kinds. */
		status = rv_scan_tls(ctx, site);
		return status;

	case ZC_R_RISCV_PCREL_LO12_I:
	case ZC_R_RISCV_PCREL_LO12_S:
		/* The paired low part reserves nothing; its high part does. */
		return 0;

	case ZC_R_RISCV_HI20:
	case ZC_R_RISCV_LO12_I:
	case ZC_R_RISCV_LO12_S:
		/* The absolute address of code cannot move with the load address. */
		status = rv_scan_absolute(ctx, site);
		return status;

	case RV_R_SET_ULEB128:
	case RV_R_SUB_ULEB128:
		/* The pairs come with linker relaxation and are only in sections the output leaves out. */
		lk_reloc_error(ctx, site, "unsupported relocation %s in a section the output keeps", rv_reloc_name(type));
		return -1;

	default:
		break;
	}

	/* Every other number is outside what a user program needs. */
	lk_reloc_error(ctx, site, "unsupported riscv64 relocation %s", rv_reloc_name(type));
	return -1;
}

/* Computes and writes one relocated field, or emits a dynamic relocation. */
static int
rv_reloc_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	uint32_t index;
	int64_t value;
	int64_t offset;
	int store;
	int status;

	/* The place's relocation and symbol. */
	type = site->reloc->type;
	symbol = site->symbol;

	/* Each kind computes its own field. */
	switch (type) {
	case ZC_R_RISCV_NONE:
	case ZC_R_RISCV_RELAX:
	case ZC_R_RISCV_TPREL_ADD:
		/* Nothing to write. */
		return 0;

	case ZC_R_RISCV_32:
		status = rv_apply_data(ctx, site, 4);
		return status;

	case ZC_R_RISCV_64:
		status = rv_apply_data64(ctx, site);
		return status;

	case ZC_R_RISCV_ADD8:
	case ZC_R_RISCV_SUB8:
	case ZC_R_RISCV_SUB6:
	case ZC_R_RISCV_SET6:
	case ZC_R_RISCV_SET8:
		status = rv_apply_data(ctx, site, 1);
		return status;

	case ZC_R_RISCV_ADD16:
	case ZC_R_RISCV_SUB16:
	case ZC_R_RISCV_SET16:
		status = rv_apply_data(ctx, site, 2);
		return status;

	case ZC_R_RISCV_ADD32:
	case ZC_R_RISCV_SUB32:
	case ZC_R_RISCV_SET32:
	case ZC_R_RISCV_32_PCREL:
		status = rv_apply_data(ctx, site, 4);
		return status;

	case ZC_R_RISCV_ADD64:
	case ZC_R_RISCV_SUB64:
		status = rv_apply_data(ctx, site, 8);
		return status;

	case ZC_R_RISCV_BRANCH:
	case ZC_R_RISCV_JAL:
	case ZC_R_RISCV_RVC_BRANCH:
	case ZC_R_RISCV_RVC_JUMP:
		status = rv_apply_branch(ctx, site);
		return status;

	case ZC_R_RISCV_CALL:
	case ZC_R_RISCV_CALL_PLT:
		status = rv_apply_call(ctx, site);
		return status;

	case ZC_R_RISCV_PCREL_LO12_I:
	case ZC_R_RISCV_PCREL_LO12_S:
		status = rv_apply_pcrel_lo(ctx, site);
		return status;

	case ZC_R_RISCV_PCREL_HI20:
		/* S + A - P. */
		value = (int64_t)(site->value + (uint64_t)site->reloc->addend - site->place);
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_GOT_HI20:
		/* The distance to the symbol's slot: G + GOT + A - P. */
		index = lk_symbol_got_index(symbol);
		value = rv_slot_displacement(ctx, site, index);
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_TLS_GOT_HI20:
		/* The distance to the slot that holds the thread-pointer offset. */
		index = lk_symbol_tls_ie_index(symbol);
		value = rv_slot_displacement(ctx, site, index);
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_TLS_GD_HI20:
		/* The distance to the first slot of the symbol's pair. */
		index = lk_symbol_tls_gd_index(symbol);
		value = rv_slot_displacement(ctx, site, index);
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_HI20:
		/* S + A. */
		value = (int64_t)(site->value + (uint64_t)site->reloc->addend);
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_LO12_I:
	case ZC_R_RISCV_LO12_S:
		/* The lower part of S + A, in a load or add (I-type) or in a store (S-type). */
		value = (int64_t)(site->value + (uint64_t)site->reloc->addend);
		store = 0;
		if (type == ZC_R_RISCV_LO12_S)
			store = 1;
		status = rv_write_lo12(ctx, site, value, store);
		return status;

	case ZC_R_RISCV_TPREL_HI20:
		/* The offset from the thread pointer plus the addend. */
		offset = lk_tls_tp_offset(ctx, site->value);
		value = offset + site->reloc->addend;
		status = rv_write_hi20(ctx, site, value);
		return status;

	case ZC_R_RISCV_TPREL_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_S:
		/* The lower part of the offset from the thread pointer plus the addend. */
		offset = lk_tls_tp_offset(ctx, site->value);
		value = offset + site->reloc->addend;
		store = 0;
		if (type == ZC_R_RISCV_TPREL_LO12_S)
			store = 1;
		status = rv_write_lo12(ctx, site, value, store);
		return status;

	default:
		break;
	}

	/* The scan refused every other number, so it cannot get here. */
	zc_internal_error(__FILE__, __LINE__, "a riscv64 relocation the scan refused reached the apply");
	return -1;
}

/*
 * Writes one PLT entry: auipc, ld from the GOT slot, jalr, nop.
 *
 * The slot's distance D from the entry is split like any pc-relative pair: the upper part
 * (D + 0x800) >> 12 goes into the auipc and the signed lower part into the ld, so that
 * entry + (upper << 12) + lower is the slot.
 */
static void
rv_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	uint32_t hi20;
	uint32_t word;
	int32_t lo12;
	int64_t distance;
	int status;

	/* Splits the distance to the slot; a slot farther than 2 GiB cannot be laid out. */
	distance = (int64_t)(got_slot_address - entry_address);
	status = rv_split_hi_lo(distance, &hi20, &lo12);
	if (status != 0)
		zc_internal_error(__FILE__, __LINE__, "a GOT slot is too far from its PLT entry");

	/* auipc t3, hi. */
	word = rv_put_u(RV_PLT_AUIPC_T3, hi20);
	zc_put_le(entry, word, 4);

	/* ld t3, lo(t3). */
	word = rv_put_i(RV_PLT_LD_T3_T3, lo12);
	zc_put_le(entry + 4, word, 4);

	/* jalr t1, 0(t3): the return address goes to t1, so the ra of the caller stays. */
	zc_put_le(entry + 8, RV_PLT_JALR_T1_T3, 4);

	/* The nop pads the entry to 16 bytes. */
	zc_put_le(entry + 12, RV_PLT_NOP, 4);
}

/*
 * Splits a value into the 20-bit upper part and the signed 12-bit lower part of a pair of
 * instructions: 0, or -1 out of range.
 *
 * Values referenced: [RVPSABI] v1.0, "Absolute Addresses" and "PC-Relative Symbol Addresses":
 * HI20 is (value + 0x800) >> 12 and LO12 is the value less the upper part shifted back.  The
 * shift is done with a division of a number made non-negative, because a right shift of a
 * negative number is not defined in ANSI C.
 */
static int
rv_split_hi_lo(
	int64_t value,
	uint32_t *hi20,
	int32_t *lo12)
{
	int64_t biased;
	int64_t upper;
	int64_t lower;

	/* The upper part must fit 20 bits as a signed number. */
	if (value < RV_SPLIT_MIN)
		return -1;
	if (value > RV_SPLIT_MAX)
		return -1;

	/* The upper part: (value + 0x800) >> 12, taken from a biased number that is not negative. */
	biased = value + 0x800 + (((int64_t)1) << 31);
	upper = biased / 4096 - 0x80000;

	/* The lower part is what the upper part leaves, from -2048 to 2047. */
	lower = value - upper * 4096;

	/* Hands back the two parts. */
	*hi20 = (uint32_t)((uint64_t)upper & 0xfffffU);
	*lo12 = (int32_t)lower;

	/* Succeeded: both parts fit. */
	return 0;
}

/* Writes a 20-bit value into a U-type word. */
static uint32_t
rv_put_u(
	uint32_t word,
	uint32_t hi20)
{
	uint32_t result;

	/* The opcode and register stay; the value takes bits 31 to 12. */
	result = word & 0x00000fffU;
	result |= (hi20 & 0x000fffffU) << 12;

	/* The word with the field. */
	return result;
}

/* Writes a 12-bit value into an I-type word. */
static uint32_t
rv_put_i(
	uint32_t word,
	int32_t lo12)
{
	uint32_t result;

	/* The opcode and registers stay; the value takes bits 31 to 20. */
	result = word & 0x000fffffU;
	result |= ((uint32_t)lo12 & 0x00000fffU) << 20;

	/* The word with the field. */
	return result;
}

/*
 * Writes a 12-bit value into an S-type word.
 *
 * Values referenced: [RVISA] 20240411, "RV32/64G Instruction Set Listings", S-type: imm[11:5]
 * is bits 31 to 25 and imm[4:0] is bits 11 to 7.
 */
static uint32_t
rv_put_s(
	uint32_t word,
	int32_t lo12)
{
	uint32_t value;
	uint32_t result;

	/* The registers and the opcode stay; the two parts of the value take the other bits. */
	value = (uint32_t)lo12 & 0x00000fffU;
	result = word & 0x01fff07fU;
	result |= (value >> 5) << 25;
	result |= (value & 0x1fU) << 7;

	/* The word with the field. */
	return result;
}

/*
 * Writes a branch offset into a B-type word: 0, or -1 out of range or odd.
 *
 * Values referenced: [RVISA] 20240411, "RV32/64G Instruction Set Listings", B-type: imm[12] is
 * bit 31, imm[10:5] bits 30 to 25, imm[4:1] bits 11 to 8 and imm[11] bit 7; the offset is even
 * and from -4096 to 4094.
 */
static int
rv_put_b(
	uint32_t *word,
	int64_t offset)
{
	uint32_t bits;
	uint32_t result;

	/* The offset is a multiple of two and within 13 signed bits. */
	if ((offset & 1) != 0)
		return -1;
	if (offset < -4096)
		return -1;
	if (offset > 4094)
		return -1;

	/* The registers, the opcode and the function stay; the offset's bits are spread over the rest. */
	bits = (uint32_t)offset;
	result = *word & 0x01fff07fU;
	result |= ((bits >> 12) & 0x1U) << 31;
	result |= ((bits >> 5) & 0x3fU) << 25;
	result |= ((bits >> 1) & 0xfU) << 8;
	result |= ((bits >> 11) & 0x1U) << 7;
	*word = result;

	/* Succeeded: the word holds the offset. */
	return 0;
}

/*
 * Writes a jump offset into a J-type word: 0, or -1 out of range or odd.
 *
 * Values referenced: [RVISA] 20240411, "RV32/64G Instruction Set Listings", J-type: imm[20] is
 * bit 31, imm[10:1] bits 30 to 21, imm[11] bit 20 and imm[19:12] bits 19 to 12; the offset is
 * even and from -1 MiB to 1 MiB - 2.
 */
static int
rv_put_j(
	uint32_t *word,
	int64_t offset)
{
	uint32_t bits;
	uint32_t result;

	/* The offset is a multiple of two and within 21 signed bits. */
	if ((offset & 1) != 0)
		return -1;
	if (offset < -1048576)
		return -1;
	if (offset > 1048574)
		return -1;

	/* The destination register and the opcode stay; the offset's bits are spread over the rest. */
	bits = (uint32_t)offset;
	result = *word & 0x00000fffU;
	result |= ((bits >> 20) & 0x1U) << 31;
	result |= ((bits >> 1) & 0x3ffU) << 21;
	result |= ((bits >> 11) & 0x1U) << 20;
	result |= ((bits >> 12) & 0xffU) << 12;
	*word = result;

	/* Succeeded: the word holds the offset. */
	return 0;
}

/*
 * Writes a branch offset into a compressed CB-type halfword: 0, or -1 out of range or odd.
 *
 * Values referenced: [RVISA] 20240411, "Compressed Instruction Formats" and the C.BEQZ and C.BNEZ
 * listings: offset[8|4:3] is bits 12 to 10 and offset[7:6|2:1|5] is bits 6 to 2; the offset is
 * even and from -256 to 254.
 */
static int
rv_put_cb(
	uint16_t *half,
	int64_t offset)
{
	uint32_t bits;
	uint32_t result;

	/* The offset is a multiple of two and within 9 signed bits. */
	if ((offset & 1) != 0)
		return -1;
	if (offset < -256)
		return -1;
	if (offset > 254)
		return -1;

	/* The function, the register and the opcode stay; the offset's bits are spread over the rest. */
	bits = (uint32_t)offset;
	result = (uint32_t)*half & 0xe383U;
	result |= ((bits >> 8) & 0x1U) << 12;
	result |= ((bits >> 3) & 0x3U) << 10;
	result |= ((bits >> 6) & 0x3U) << 5;
	result |= ((bits >> 1) & 0x3U) << 3;
	result |= ((bits >> 5) & 0x1U) << 2;
	*half = (uint16_t)result;

	/* Succeeded: the halfword holds the offset. */
	return 0;
}

/*
 * Writes a jump offset into a compressed CJ-type halfword: 0, or -1 out of range or odd.
 *
 * Values referenced: [RVISA] 20240411, "Compressed Instruction Formats" and the C.J listing:
 * offset[11|4|9:8|10|6|7|3:1|5] is bits 12 to 2; the offset is even and from -2048 to 2046.
 */
static int
rv_put_cj(
	uint16_t *half,
	int64_t offset)
{
	uint32_t bits;
	uint32_t result;

	/* The offset is a multiple of two and within 12 signed bits. */
	if ((offset & 1) != 0)
		return -1;
	if (offset < -2048)
		return -1;
	if (offset > 2046)
		return -1;

	/* The function and the opcode stay; the offset's bits are spread over bits 12 to 2. */
	bits = (uint32_t)offset;
	result = (uint32_t)*half & 0xe003U;
	result |= ((bits >> 11) & 0x1U) << 12;
	result |= ((bits >> 4) & 0x1U) << 11;
	result |= ((bits >> 8) & 0x3U) << 9;
	result |= ((bits >> 10) & 0x1U) << 8;
	result |= ((bits >> 6) & 0x1U) << 7;
	result |= ((bits >> 7) & 0x1U) << 6;
	result |= ((bits >> 1) & 0x7U) << 3;
	result |= ((bits >> 5) & 0x1U) << 2;
	*half = (uint16_t)result;

	/* Succeeded: the halfword holds the offset. */
	return 0;
}

/*
 * Computes the value a PCREL_HI20 partner relocation refers to, for its PCREL_LO12.
 *
 * Values referenced: [RVPSABI] v1.0, "PC-Relative Symbol Addresses": the low part is the value
 * the high part's relocation computes (symbol_address - hi20_reloc_offset), less the upper part.
 * The GOT and TLS high parts compute the distance to their slot the same way.
 */
static int
rv_hi20_value(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *hi_site,
	int64_t *value)
{
	const struct lk_symbol *symbol;
	uint32_t index;

	/* Each high kind computes the distance from its place to what it names. */
	symbol = hi_site->symbol;
	switch (hi_site->reloc->type) {
	case ZC_R_RISCV_PCREL_HI20:
		*value = (int64_t)(hi_site->value + (uint64_t)hi_site->reloc->addend - hi_site->place);
		return 0;

	case ZC_R_RISCV_GOT_HI20:
		index = lk_symbol_got_index(symbol);
		*value = rv_slot_displacement(ctx, hi_site, index);
		return 0;

	case ZC_R_RISCV_TLS_GOT_HI20:
		index = lk_symbol_tls_ie_index(symbol);
		*value = rv_slot_displacement(ctx, hi_site, index);
		return 0;

	case ZC_R_RISCV_TLS_GD_HI20:
		index = lk_symbol_tls_gd_index(symbol);
		*value = rv_slot_displacement(ctx, hi_site, index);
		return 0;

	default:
		break;
	}

	/* Not a high part. */
	return -1;
}

/* Applies a PCREL_LO12 relocation from the value of its PCREL_HI20 partner. */
static int
rv_apply_pcrel_lo(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_reloc_site *hi_site;
	const struct lk_symbol *label;
	uint64_t section_start;
	uint64_t label_offset;
	uint32_t hi_index;
	int64_t value;
	int store;
	int status;

	/* The psABI makes the addend of the low part 0. */
	if (site->reloc->addend != 0) {
		lk_reloc_error(ctx, site, "%s with a nonzero addend", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* The label names the instruction with the high part, in the same section. */
	label = site->symbol;
	if (label == NULL ||
	    label->state != LK_SYM_DEFINED ||
	    label->section != site->section) {
		lk_reloc_error(ctx, site, "%%pcrel_lo without matching %%pcrel_hi: the label is not in the same section");
		return -1;
	}

	/* The label's offset in the section is its address less where the section starts in the output. */
	section_start = site->place - site->reloc->offset;
	label_offset = site->value - section_start;

	/* The relocation of the high part is the one at the label. */
	status = rv_find_hi_reloc(site->section, label_offset, &hi_index);
	if (status != 0) {
		lk_reloc_error(ctx, site, "%%pcrel_lo without matching %%pcrel_hi at offset 0x%lx", (unsigned long)label_offset);
		return -1;
	}

	/* The high part as the apply pass sees it, with its place and value. */
	hi_site = lk_reloc_site_at(ctx, site->section, hi_index);
	if (hi_site == NULL) {
		lk_reloc_error(ctx, site, "%%pcrel_lo without matching %%pcrel_hi: the high part has no place");
		return -1;
	}

	/* The distance the high part computes. */
	status = rv_hi20_value(ctx, hi_site, &value);
	if (status != 0) {
		lk_reloc_error(ctx, site, "%%pcrel_lo without matching %%pcrel_hi at offset 0x%lx", (unsigned long)label_offset);
		return -1;
	}

	/* The low part goes into the load or add (I-type) or into the store (S-type). */
	store = 0;
	if (site->reloc->type == ZC_R_RISCV_PCREL_LO12_S)
		store = 1;
	status = rv_write_lo12(ctx, site, value, store);
	if (status != 0)
		return -1;

	/* Succeeded: the field holds the low part. */
	return 0;
}

/* Applies a CALL_PLT pair to the auipc and jalr words. */
static int
rv_apply_call(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint64_t target;
	uint32_t plt_index;
	uint32_t hi20;
	uint32_t word;
	int32_t lo12;
	int64_t value;
	int has_entry;
	int status;

	/* The pair is two words, both inside the section. */
	status = rv_field_in_section(site, 8);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the 8-byte field of %s extends past the end of the section", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* The address the call goes to: the symbol, or its PLT entry when it has one. */
	symbol = site->symbol;
	target = site->value;
	has_entry = 0;
	if (symbol != NULL)
		has_entry = lk_has_plt_entry(symbol);
	if (has_entry != 0) {
		plt_index = lk_symbol_plt_index(symbol);
		target = lk_plt_entry_address(ctx, plt_index);
	}

	/* The distance from the auipc to the target, split like a pc-relative pair. */
	value = (int64_t)(target + (uint64_t)site->reloc->addend - site->place);
	status = rv_split_hi_lo(value, &hi20, &lo12);
	if (status != 0) {
		lk_reloc_error(ctx, site, "relocation of type %s against `%s' out of range: 0x%lx does not fit in 32 bits", rv_reloc_name(site->reloc->type), lk_symbol_name(symbol), (unsigned long)value);
		return -1;
	}

	/* The upper part goes into the auipc. */
	word = (uint32_t)zc_get_le(site->bytes, 4);
	word = rv_put_u(word, hi20);
	zc_put_le(site->bytes, word, 4);

	/* The lower part goes into the jalr that follows. */
	word = (uint32_t)zc_get_le(site->bytes + 4, 4);
	word = rv_put_i(word, lo12);
	zc_put_le(site->bytes + 4, word, 4);

	/* Succeeded: the pair holds the distance. */
	return 0;
}

/*
 * Applies a data relocation of size bytes.
 *
 * Values referenced: [RVPSABI] v1.0, "Relocations", Table 9: 32 is S + A in a word, ADDn is
 * V + S + A, SUBn is V - S - A, SETn is S + A, SET6 and SUB6 work on the low 6 bits of a byte,
 * and 32_PCREL is S + A - P; V is the value already in the field.
 */
static int
rv_apply_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	unsigned size)
{
	uint64_t current;
	uint64_t value;
	uint64_t result;
	int64_t signed_value;
	int status;

	/* The field lies inside the section the relocation belongs to. */
	status = rv_field_in_section(site, size);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the %u-byte field of %s extends past the end of the section", size, rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* S + A, and what is in the field now. */
	value = site->value + (uint64_t)site->reloc->addend;
	current = zc_get_le(site->bytes, size);

	/* Each kind combines them its own way. */
	switch (site->reloc->type) {
	case ZC_R_RISCV_32:
		/* A 32-bit address is the same bits as a signed or an unsigned number. */
		signed_value = (int64_t)value;
		if (signed_value < -(((int64_t)1) << 31) || signed_value > (((int64_t)1) << 32) - 1) {
			lk_reloc_error(ctx, site, "relocation of type %s against `%s' out of range: 0x%lx does not fit in 32 bits", rv_reloc_name(site->reloc->type), lk_symbol_name(site->symbol), (unsigned long)value);
			return -1;
		}
		result = value;
		break;

	case ZC_R_RISCV_ADD8:
	case ZC_R_RISCV_ADD16:
	case ZC_R_RISCV_ADD32:
	case ZC_R_RISCV_ADD64:
		/* A label difference is built in two steps that wrap in the width of the field. */
		result = current + value;
		break;

	case ZC_R_RISCV_SUB8:
	case ZC_R_RISCV_SUB16:
	case ZC_R_RISCV_SUB32:
	case ZC_R_RISCV_SUB64:
		result = current - value;
		break;

	case ZC_R_RISCV_SET8:
	case ZC_R_RISCV_SET16:
	case ZC_R_RISCV_SET32:
		result = value;
		break;

	case ZC_R_RISCV_SET6:
		/* The two upper bits of the byte are not part of the field. */
		result = (current & 0xc0U) | (value & 0x3fU);
		break;

	case ZC_R_RISCV_SUB6:
		result = (current & 0xc0U) | (((current & 0x3fU) - value) & 0x3fU);
		break;

	case ZC_R_RISCV_32_PCREL:
		/* The distance from the field to the symbol, in 32 signed bits. */
		signed_value = (int64_t)(value - site->place);
		status = lk_check_signed(ctx, site, signed_value, 32);
		if (status != 0)
			return -1;
		result = (uint64_t)signed_value;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "a relocation that is not a data kind reached the data apply");
		return -1;
	}

	/* Stores the low bytes, least significant first. */
	zc_put_le(site->bytes, result, size);

	/* Succeeded: the field holds the value. */
	return 0;
}

/*
 * Checks an input's e_flags: the embedded register set is refused.
 *
 * The floating ABI was settled before the relocations were read (lk_riscv_settle_float_abi), and
 * the compressed bit of the inputs is merged into the output's flags when the file is written.
 *
 * Values referenced: [RVPSABI] v1.0, "ELF Object Files", File Header (e_flags): EF_RISCV_RVE is
 * 0x0008.
 */
static int
rv_check_flags(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint32_t e_flags)
{
	/* The embedded register set has 16 registers; the tree's code uses all 32. */
	if ((e_flags & RV_EF_RVE) != 0) {
		lk_reloc_error(ctx, site, "the object is for the embedded register set (RV64E; e_flags 0x%lx)", (unsigned long)e_flags);
		return -1;
	}

	/* Succeeded: the object has the registers of the output. */
	return 0;
}

/* The word of a floating ABI of e_flags, as the messages say it. */
static const char *
rv_float_abi_name(
	uint32_t abi)
{
	/* The four values of the two bits. */
	switch (abi) {
	case 0x2U:
		/* Arguments in single-precision registers. */
		return "single";

	case 0x4U:
		/* Arguments in double-precision registers. */
		return "double";

	case 0x6U:
		/* Arguments in quad-precision registers. */
		return "quad";

	default:
		break;
	}

	/* Succeeded: no floating-point register carries an argument. */
	return "soft";
}

/* "R_RISCV_CALL_PLT"; "R_RISCV_<n>" for others. */
static const char *
rv_reloc_name(
	uint32_t type)
{
	size_t index;

	/* The numbers the psABI names. */
	for (index = 0;
	     index < ZC_COUNTOF(rv_reloc_names);
	     index++) {
		if (rv_reloc_names[index].type == type)
			return rv_reloc_names[index].name;
	}

	/* Any other number is written as it is. */
	sprintf(rv_unknown_name, "R_RISCV_%lu", (unsigned long)type);
	return rv_unknown_name;
}

/* Bytes [offset, offset + size) are inside the section: 1 or 0. */
static int
rv_field_in_section(
	const struct lk_reloc_site *site,
	unsigned size)
{
	uint64_t offset;
	uint64_t section_size;

	/* The field starts at or before the section's end. */
	offset = site->reloc->offset;
	section_size = lk_section_size(site->section);
	if (offset > section_size)
		return 0;

	/* The field's bytes end at or before the section's end. */
	if (section_size - offset < size)
		return 0;

	/* All the bytes are in the section. */
	return 1;
}

/* The relocation must name a symbol. */
static int
rv_needs_symbol(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	/* Symbol number 0 names none. */
	if (site->symbol != NULL)
		return 0;

	/* The kind computes from a symbol's place. */
	lk_reloc_error(ctx, site, "%s needs a symbol", rv_reloc_name(site->reloc->type));
	return -1;
}

/* Tells whether a type is the high part of a pair that a PCREL_LO12 may name: 1 or 0. */
static int
rv_is_hi20_type(
	uint32_t type)
{
	/* The high parts that compute a distance from their own place. */
	switch (type) {
	case ZC_R_RISCV_PCREL_HI20:
	case ZC_R_RISCV_GOT_HI20:
	case ZC_R_RISCV_TLS_GOT_HI20:
	case ZC_R_RISCV_TLS_GD_HI20:
		return 1;

	default:
		break;
	}

	/* Any other kind. */
	return 0;
}

/* Tells whether a relocation type is one of the thread-local models: 1 or 0. */
static int
rv_is_tls_relocation(
	uint32_t type)
{
	/* The local-exec, initial-exec and general-dynamic kinds. */
	switch (type) {
	case ZC_R_RISCV_TLS_GOT_HI20:
	case ZC_R_RISCV_TLS_GD_HI20:
	case ZC_R_RISCV_TPREL_HI20:
	case ZC_R_RISCV_TPREL_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_S:
	case ZC_R_RISCV_TPREL_ADD:
		return 1;

	default:
		break;
	}

	/* An ordinary kind. */
	return 0;
}

/* Tells whether a symbol has no address that depends on where the output is loaded: 1 or 0. */
static int
rv_is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols (even one with no section, the start of the headers) are places in the image, so they move with the load address. */
	return 0;
}

/* Tells whether the site is the first relocation the scan sees of its input: 1 or 0. */
static int
rv_is_first_relocation(
	const struct lk_reloc_site *site)
{
	const struct lk_file *file;
	const struct lk_input_section *input;
	size_t index;

	/* Only the first relocation of a section can be the first of the input. */
	if (site->reloc_index != 0)
		return 0;

	/* The sections the walk visits before this one: any kept one that has relocations comes first. */
	file = site->section->file;
	for (index = 1;
	     index < file->object->sections.count;
	     index++) {
		input = &file->sections[index];
		if (input == site->section)
			return 1;
		if (input->output == NULL || input->discarded != 0)
			continue;
		if (input->section->relocs.count == 0)
			continue;

		/* An earlier section of the input has relocations, so it was the first. */
		return 0;
	}

	/* The section is not among the input's sections: it cannot be the first. */
	return 0;
}

/* A thread-local symbol belongs to the TLS relocations, and they to it. */
static int
rv_check_thread_local(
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

	/* A relocation that does nothing has no use for the symbol. */
	type = site->reloc->type;
	if (type == ZC_R_RISCV_NONE)
		return 0;
	if (type == ZC_R_RISCV_RELAX)
		return 0;

	/* A symbol is thread-local by its type, or by the section it names (a section's own symbol). */
	symbol_is_tls = 0;
	if (symbol->type == ZC_STT_TLS)
		symbol_is_tls = 1;
	if (symbol->section != NULL && (symbol->section->section->flags & ZC_SHF_TLS) != 0)
		symbol_is_tls = 1;
	reloc_is_tls = rv_is_tls_relocation(type);

	/* A TLS model against an ordinary symbol. */
	if (reloc_is_tls != 0 && symbol_is_tls == 0) {
		lk_reloc_error(ctx, site, "%s against the symbol `%s', which is not thread-local", rv_reloc_name(type), symbol->name);
		return -1;
	}

	/* An ordinary relocation against a thread-local symbol. */
	if (reloc_is_tls == 0 && symbol_is_tls != 0) {
		lk_reloc_error(ctx, site, "%s against the thread-local symbol `%s'", rv_reloc_name(type), symbol->name);
		return -1;
	}

	/* They agree. */
	return 0;
}

/* Refuses a relocation that is fixed at link time against a name found at run time. */
static int
rv_reject_run_time_symbol(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	int dynamic;

	/* A relocation without a symbol, or against a name bound at link time, is fixed. */
	if (site->symbol == NULL)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, site->symbol);
	if (dynamic == 0)
		return 0;

	/* The value would be the run-time loader's to give. */
	lk_reloc_error(ctx, site, "%s against `%s', which is found at run time; recompile with -fPIC", rv_reloc_name(site->reloc->type), lk_symbol_name(site->symbol));
	return -1;
}

/* R_RISCV_64 and R_RISCV_32. */
static int
rv_scan_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	int absolute;
	int dynamic;
	int local;
	int pic;
	int writable;

	/* A static executable keeps every address as the link made it. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0)
		return 0;

	/* A position-independent output cannot hold a 32-bit absolute address. */
	if (site->reloc->type != ZC_R_RISCV_64) {
		lk_reloc_error(ctx, site, "%s cannot be used in a position-independent output; recompile with -fPIC", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* An absolute value, or a name that resolves to 0, needs no help from the loader. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	absolute = rv_is_absolute_symbol(symbol);
	if (absolute != 0)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0)
		return 0;

	/* The loader must add the base or look the name up, which needs a place it may write. */
	writable = lk_section_is_writable(site->section);
	if (writable == 0) {
		lk_reloc_error(ctx, site, "%s against `%s' in a read-only section would need a text relocation", rv_reloc_name(site->reloc->type), symbol->name);
		return -1;
	}
	lk_reserve_dynamic(ctx, 1);

	/* Succeeded: one run-time relocation is reserved. */
	return 0;
}

/* The CALL kinds: through the PLT when the name is found at run time, else directly. */
static int
rv_scan_call(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	int dynamic;
	int status;

	/* The pair calls a symbol. */
	status = rv_needs_symbol(ctx, site);
	if (status != 0)
		return -1;

	/* A name bound at link time is reached directly. */
	symbol = site->symbol;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic == 0)
		return 0;

	/* A name found at run time is reached through its PLT entry. */
	lk_plt_entry(ctx, symbol);

	/* Succeeded: the entry is reserved. */
	return 0;
}

/* GOT_HI20: a slot for the symbol's address. */
static int
rv_scan_got(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int status;

	/* The slot belongs to a symbol. */
	status = rv_needs_symbol(ctx, site);
	if (status != 0)
		return -1;

	/* Reserves the symbol's slot. */
	lk_got_slot(ctx, site->symbol);

	/* Succeeded: the slot is reserved. */
	return 0;
}

/* The thread-local kinds. */
static int
rv_scan_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	int dynamic;
	int shared;
	int status;

	/* Every model names a symbol. */
	status = rv_needs_symbol(ctx, site);
	if (status != 0)
		return -1;
	symbol = site->symbol;

	/* Each model has its own rules. */
	type = site->reloc->type;
	switch (type) {
	case ZC_R_RISCV_TLS_GD_HI20:
		/* A static executable has no __tls_get_addr to call. */
		if (ctx->options->kind == LK_OUTPUT_EXEC) {
			lk_reloc_error(ctx, site, "general-dynamic TLS in a static link (%s against `%s')", rv_reloc_name(type), symbol->name);
			return -1;
		}

		/* The loader fills a pair of slots. */
		lk_tls_gd_slots(ctx, symbol);
		return 0;

	case ZC_R_RISCV_TLS_GOT_HI20:
		/* A slot holds the offset from the thread pointer. */
		lk_tls_ie_slot(ctx, symbol);

		/* A shared object that reads its offset at load time needs its block placed then. */
		shared = lk_output_is_shared(ctx);
		if (shared != 0)
			lk_mark_static_tls(ctx);
		return 0;

	case ZC_R_RISCV_TPREL_HI20:
	case ZC_R_RISCV_TPREL_LO12_I:
	case ZC_R_RISCV_TPREL_LO12_S:
		/* A fixed offset from the thread pointer is only valid in an executable, for its own symbol. */
		shared = lk_output_is_shared(ctx);
		if (shared != 0) {
			lk_reloc_error(ctx, site, "local-exec TLS in a shared object (%s against `%s')", rv_reloc_name(type), symbol->name);
			return -1;
		}
		dynamic = lk_symbol_is_dynamic(ctx, symbol);
		if (dynamic != 0) {
			lk_reloc_error(ctx, site, "%s against `%s', which is found at run time", rv_reloc_name(type), symbol->name);
			return -1;
		}
		return 0;

	default:
		break;
	}

	/* Not a TLS kind; the caller sent a wrong number. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS scan");
	return -1;
}

/* HI20 and LO12: an absolute address of code, only in a static executable. */
static int
rv_scan_absolute(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int pic;

	/* A position-independent output cannot hold an address that does not move with the load address. */
	pic = lk_output_is_pic(ctx);
	if (pic != 0) {
		lk_reloc_error(ctx, site, "%s cannot be used in a position-independent output; recompile with -fPIC", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* Succeeded: a static executable keeps the address as linked. */
	return 0;
}

/* Finds the relocation at offset that is a high part a PCREL_LO12 may name: 0 with its index, or -1. */
static int
rv_find_hi_reloc(
	const struct lk_input_section *section,
	uint64_t offset,
	uint32_t *index)
{
	const struct zc_obj_reloc *reloc;
	size_t position;
	int is_high;

	/* A place can carry several relocations (an optimization hint comes next to the real one), so each one at the offset is looked at. */
	for (position = 0;
	     position < section->section->relocs.count;
	     position++) {
		reloc = zc_vec_at(&section->section->relocs, position);
		if (reloc->offset != offset)
			continue;
		is_high = rv_is_hi20_type(reloc->type);
		if (is_high == 0)
			continue;

		/* Succeeded: the high part. */
		*index = (uint32_t)position;
		return 0;
	}

	/* No high part at the offset. */
	return -1;
}

/* Writes the upper part of a value into the U-type word of the place. */
static int
rv_write_hi20(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	int64_t value)
{
	uint32_t hi20;
	uint32_t word;
	int32_t lo12;
	int status;

	/* The field lies inside the section the relocation belongs to. */
	status = rv_field_in_section(site, 4);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the 4-byte field of %s extends past the end of the section", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* The value must be one a pair of instructions can make. */
	status = rv_split_hi_lo(value, &hi20, &lo12);
	if (status != 0) {
		lk_reloc_error(ctx, site, "relocation of type %s against `%s' out of range: 0x%lx does not fit in 32 bits", rv_reloc_name(site->reloc->type), lk_symbol_name(site->symbol), (unsigned long)value);
		return -1;
	}

	/* The opcode and the register stay; the upper part takes the rest. */
	word = (uint32_t)zc_get_le(site->bytes, 4);
	word = rv_put_u(word, hi20);
	zc_put_le(site->bytes, word, 4);

	/* Succeeded: the word holds the upper part. */
	return 0;
}

/* Writes the lower part of a value into the I-type or S-type word of the place. */
static int
rv_write_lo12(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	int64_t value,
	int store)
{
	uint32_t hi20;
	uint32_t word;
	int32_t lo12;
	int status;

	/* The field lies inside the section the relocation belongs to. */
	status = rv_field_in_section(site, 4);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the 4-byte field of %s extends past the end of the section", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* The value must be one a pair of instructions can make, or the upper part would have gone wrong. */
	status = rv_split_hi_lo(value, &hi20, &lo12);
	if (status != 0) {
		lk_reloc_error(ctx, site, "relocation of type %s against `%s' out of range: 0x%lx does not fit in 32 bits", rv_reloc_name(site->reloc->type), lk_symbol_name(site->symbol), (unsigned long)value);
		return -1;
	}

	/* A store keeps its value in two pieces; a load or an add in one. */
	word = (uint32_t)zc_get_le(site->bytes, 4);
	if (store != 0)
		word = rv_put_s(word, lo12);
	else
		word = rv_put_i(word, lo12);
	zc_put_le(site->bytes, word, 4);

	/* Succeeded: the word holds the lower part. */
	return 0;
}

/* BRANCH, JAL and their compressed forms: S + A - P. */
static int
rv_apply_branch(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint32_t type;
	uint32_t word;
	uint16_t half;
	unsigned size;
	int64_t value;
	int status;

	/* The two compressed kinds are halfwords and the others words. */
	type = site->reloc->type;
	size = 4;
	if (type == ZC_R_RISCV_RVC_BRANCH || type == ZC_R_RISCV_RVC_JUMP)
		size = 2;

	/* The field lies inside the section the relocation belongs to. */
	status = rv_field_in_section(site, size);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the %u-byte field of %s extends past the end of the section", size, rv_reloc_name(type));
		return -1;
	}

	/* The distance from the place to the target. */
	value = (int64_t)(site->value + (uint64_t)site->reloc->addend - site->place);

	/* Each kind spreads the distance over its own bits. */
	switch (type) {
	case ZC_R_RISCV_BRANCH:
		word = (uint32_t)zc_get_le(site->bytes, 4);
		status = rv_put_b(&word, value);
		if (status == 0)
			zc_put_le(site->bytes, word, 4);
		break;

	case ZC_R_RISCV_JAL:
		word = (uint32_t)zc_get_le(site->bytes, 4);
		status = rv_put_j(&word, value);
		if (status == 0)
			zc_put_le(site->bytes, word, 4);
		break;

	case ZC_R_RISCV_RVC_BRANCH:
		half = (uint16_t)zc_get_le(site->bytes, 2);
		status = rv_put_cb(&half, value);
		if (status == 0)
			zc_put_le(site->bytes, half, 2);
		break;

	case ZC_R_RISCV_RVC_JUMP:
		half = (uint16_t)zc_get_le(site->bytes, 2);
		status = rv_put_cj(&half, value);
		if (status == 0)
			zc_put_le(site->bytes, half, 2);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "a relocation that is not a branch reached the branch apply");
		return -1;
	}

	/* A distance the instruction cannot hold, or an odd one, is refused. */
	if (status != 0) {
		lk_reloc_error(ctx, site, "relocation of type %s against `%s' out of range: 0x%lx is odd or does not fit", rv_reloc_name(type), lk_symbol_name(site->symbol), (unsigned long)value);
		return -1;
	}

	/* Succeeded: the instruction holds the distance. */
	return 0;
}

/* R_RISCV_64: S + A, with a run-time relocation in a position-independent output. */
static int
rv_apply_data64(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint64_t value;
	int status;
	int absolute;
	int dynamic;
	int local;
	int pic;

	/* The field lies inside the section the relocation belongs to. */
	status = rv_field_in_section(site, 8);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the 8-byte field of %s extends past the end of the section", rv_reloc_name(site->reloc->type));
		return -1;
	}

	/* The value every case writes when it is known at link time. */
	value = site->value + (uint64_t)site->reloc->addend;
	symbol = site->symbol;

	/* A static executable writes the address as it is. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0) {
		zc_put_le(site->bytes, value, 8);
		return 0;
	}

	/* An absolute value or a name that resolves to 0 is written as it is in any output. */
	absolute = 0;
	if (symbol != NULL)
		absolute = rv_is_absolute_symbol(symbol);
	if (symbol == NULL || absolute != 0) {
		zc_put_le(site->bytes, value, 8);
		return 0;
	}
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0) {
		zc_put_le(site->bytes, value, 8);
		return 0;
	}

	/* A name found at run time: the loader writes it, the field starts as 0. */
	if (dynamic != 0) {
		status = lk_emit_dynamic(ctx, site->place, ctx->ops->dyn_abs64, symbol, site->reloc->addend);
		if (status != 0)
			return -1;
		zc_put_le(site->bytes, 0, 8);
		return 0;
	}

	/* A definition here: the loader adds the base to the value written. */
	status = lk_emit_dynamic(ctx, site->place, ctx->ops->dyn_relative, NULL, (int64_t)value);
	if (status != 0)
		return -1;
	zc_put_le(site->bytes, value, 8);

	/* Succeeded: the field holds the link-time address. */
	return 0;
}

/* The distance from the place to a GOT slot, plus the addend: G + GOT + A - P. */
static int64_t
rv_slot_displacement(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint32_t index)
{
	uint64_t slot;

	/* The scan reserved the slot, so an index that says none is a bug of the scan. */
	if (index == LK_NONE)
		zc_internal_error(__FILE__, __LINE__, "a GOT relocation reached the apply without its slot");

	/* The slot's address, from where the place is. */
	slot = lk_got_slot_address(ctx, index);

	/* The distance. */
	return (int64_t)(slot + (uint64_t)site->reloc->addend - site->place);
}
