/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86_64 relocations of the linker: the field computations of the
 * psABI, the GOTPCRELX relaxation in static executables, the TLS sequence
 * rewrites from general-dynamic, local-dynamic and initial-exec to
 * local-exec, and the PLT entry (an indirect jump through the GOT slot; the
 * run-time loader binds every symbol at load time).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"

ZC_STUB_STATIC static int x64_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int x64_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static void x64_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of x86_64 for the linker.  The target field is set
 * when the table is completed.
 *
 * Values referenced: [X64] 1.0, 4.4.1 Table 4.9: R_X86_64_RELATIVE 8, GLOB_DAT 6, JUMP_SLOT 7,
 * 64 1, TPOFF64 18, DTPMOD64 16, DTPOFF64 17.
 */
const struct lk_target_ops x64_lk_target_ops = {
	NULL,
	x64_lk_scan,
	x64_lk_apply,
	16,
	x64_lk_write_plt_entry,
	8,
	6,
	7,
	1,
	18,
	16,
	17,
	0,
	0xcc
};

ZC_STUB_STATIC static const char *x64_reloc_name(uint32_t type);
ZC_STUB_STATIC static int x64_write_field(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint64_t value, unsigned size, int check);
ZC_STUB_STATIC static int x64_field_in_section(struct lk_ctx *ctx, const struct lk_reloc_site *site, unsigned before, unsigned after);
ZC_STUB_STATIC static int x64_is_call_opcode(const struct lk_reloc_site *site);
ZC_STUB_STATIC static int x64_gotpcrelx_relaxable(struct lk_ctx *ctx, const struct lk_reloc_site *site);
ZC_STUB_STATIC static int x64_gd_sequence(struct lk_ctx *ctx, struct lk_reloc_site *site, uint32_t *call_index);
ZC_STUB_STATIC static int x64_ld_sequence(struct lk_ctx *ctx, struct lk_reloc_site *site, uint32_t *call_index);
ZC_STUB_STATIC static int x64_ie_rewritable(const struct lk_reloc_site *site, int *is_add);
ZC_STUB_STATIC static void x64_rewrite_gd_to_le(unsigned char *start, int32_t tp_offset);
ZC_STUB_STATIC static void x64_rewrite_gd_to_ie(unsigned char *start, int32_t got_displacement);
ZC_STUB_STATIC static void x64_rewrite_ld_to_le(unsigned char *start);
ZC_STUB_STATIC static void x64_rewrite_ie_to_le(unsigned char *field, int is_add, int32_t tp_offset);
ZC_STUB_STATIC static int x64_scan_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int x64_scan_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int x64_apply_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);

/* Records the GOT, PLT, TLS and dynamic needs of one relocation. */
ZC_STUB_STATIC static int
x64_lk_scan(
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
x64_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Writes jmp *slot(%rip) and int3 padding. */
ZC_STUB_STATIC static void
x64_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}

/* "R_X86_64_PC32"; "R_X86_64_<n>" for others. */
ZC_STUB_STATIC static const char *
x64_reloc_name(
	uint32_t type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/* Check: 0 none, 1 signed, 2 unsigned. */
ZC_STUB_STATIC static int
x64_write_field(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint64_t value,
	unsigned size,
	int check)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(check);

	ZC_STUB();
	return 0;
}

/* Bytes [offset-before, offset+after) inside the section. */
ZC_STUB_STATIC static int
x64_field_in_section(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	unsigned before,
	unsigned after)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(before);
	ZC_UNUSED_PARAMETER(after);

	ZC_STUB();
	return 0;
}

/* The byte before the field is E8 or E9. */
ZC_STUB_STATIC static int
x64_is_call_opcode(
	const struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Tells whether a GOTPCRELX load may become a lea of the symbol. */
ZC_STUB_STATIC static int
x64_gotpcrelx_relaxable(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Checks the 16 bytes and finds the PLT32 at +8. */
ZC_STUB_STATIC static int
x64_gd_sequence(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	uint32_t *call_index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(call_index);

	ZC_STUB();
	return 0;
}

/* Checks the 12 bytes and finds the PLT32 at +5. */
ZC_STUB_STATIC static int
x64_ld_sequence(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	uint32_t *call_index)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(call_index);

	ZC_STUB();
	return 0;
}

/* Mov or add from x@gottpoff(%rip) with REX.W. */
ZC_STUB_STATIC static int
x64_ie_rewritable(
	const struct lk_reloc_site *site,
	int *is_add)
{
	ZC_UNUSED_PARAMETER(site);
	ZC_UNUSED_PARAMETER(is_add);

	ZC_STUB();
	return 0;
}

/* Rewrites a general-dynamic sequence to local-exec. */
ZC_STUB_STATIC static void
x64_rewrite_gd_to_le(
	unsigned char *start,
	int32_t tp_offset)
{
	ZC_UNUSED_PARAMETER(start);
	ZC_UNUSED_PARAMETER(tp_offset);

	ZC_STUB();
}

/* Rewrites a general-dynamic sequence to initial-exec. */
ZC_STUB_STATIC static void
x64_rewrite_gd_to_ie(
	unsigned char *start,
	int32_t got_displacement)
{
	ZC_UNUSED_PARAMETER(start);
	ZC_UNUSED_PARAMETER(got_displacement);

	ZC_STUB();
}

/* Rewrites a local-dynamic sequence to local-exec. */
ZC_STUB_STATIC static void
x64_rewrite_ld_to_le(
	unsigned char *start)
{
	ZC_UNUSED_PARAMETER(start);

	ZC_STUB();
}

/* Rewrites an initial-exec load or add to local-exec. */
ZC_STUB_STATIC static void
x64_rewrite_ie_to_le(
	unsigned char *field,
	int is_add,
	int32_t tp_offset)
{
	ZC_UNUSED_PARAMETER(field);
	ZC_UNUSED_PARAMETER(is_add);
	ZC_UNUSED_PARAMETER(tp_offset);

	ZC_STUB();
}

/* R_X86_64_64 and the small absolute kinds. */
ZC_STUB_STATIC static int
x64_scan_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Records the GOT needs of a TLS relocation. */
ZC_STUB_STATIC static int
x64_scan_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/* Applies a TLS relocation, rewriting the sequence when it relaxes. */
ZC_STUB_STATIC static int
x64_apply_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}
