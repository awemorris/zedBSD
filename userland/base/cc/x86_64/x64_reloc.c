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

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"

/*
 * The size of the PLT entry: an indirect jump and padding to 16 bytes.
 */
#define X64_PLT_ENTRY_SIZE	16

/*
 * The name the TLS sequences call through; the linker removes the call when it rewrites the sequence.
 */
#define X64_TLS_GET_ADDR	"__tls_get_addr"

/*
 * The bytes that read the thread pointer: movq %fs:0, %rax.
 *
 * 64 is the FS segment prefix, 48 REX.W, 8B the MOV r64, r/m64 opcode, 04 a
 * ModRM byte that selects a SIB byte with register rax, and 25 a SIB byte
 * with neither base nor index, so the four zero bytes that follow are an
 * absolute displacement of 0 inside the FS segment.
 */
static const unsigned char x64_load_thread_pointer[9] = {
	0x64, 0x48, 0x8b, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00
};

/*
 * The text of a relocation number the table of names does not know, "R_X86_64_<n>".
 *
 * It is made by x64_reloc_name and used by the diagnostic that asked for it, so a
 * single buffer is enough.
 */
static char x64_unknown_name[32];

/*
 * The relocation types the linker names, in the form the psABI spells them.
 */
static const struct {
	uint32_t type;
	const char *name;
} x64_reloc_names[] = {
	{ ZC_R_X86_64_NONE, "R_X86_64_NONE" },
	{ ZC_R_X86_64_64, "R_X86_64_64" },
	{ ZC_R_X86_64_PC32, "R_X86_64_PC32" },
	{ ZC_R_X86_64_GOT32, "R_X86_64_GOT32" },
	{ ZC_R_X86_64_PLT32, "R_X86_64_PLT32" },
	{ ZC_R_X86_64_COPY, "R_X86_64_COPY" },
	{ ZC_R_X86_64_GLOB_DAT, "R_X86_64_GLOB_DAT" },
	{ ZC_R_X86_64_JUMP_SLOT, "R_X86_64_JUMP_SLOT" },
	{ ZC_R_X86_64_RELATIVE, "R_X86_64_RELATIVE" },
	{ ZC_R_X86_64_GOTPCREL, "R_X86_64_GOTPCREL" },
	{ ZC_R_X86_64_32, "R_X86_64_32" },
	{ ZC_R_X86_64_32S, "R_X86_64_32S" },
	{ ZC_R_X86_64_16, "R_X86_64_16" },
	{ ZC_R_X86_64_PC16, "R_X86_64_PC16" },
	{ ZC_R_X86_64_8, "R_X86_64_8" },
	{ ZC_R_X86_64_PC8, "R_X86_64_PC8" },
	{ ZC_R_X86_64_DTPMOD64, "R_X86_64_DTPMOD64" },
	{ ZC_R_X86_64_DTPOFF64, "R_X86_64_DTPOFF64" },
	{ ZC_R_X86_64_TPOFF64, "R_X86_64_TPOFF64" },
	{ ZC_R_X86_64_TLSGD, "R_X86_64_TLSGD" },
	{ ZC_R_X86_64_TLSLD, "R_X86_64_TLSLD" },
	{ ZC_R_X86_64_DTPOFF32, "R_X86_64_DTPOFF32" },
	{ ZC_R_X86_64_GOTTPOFF, "R_X86_64_GOTTPOFF" },
	{ ZC_R_X86_64_TPOFF32, "R_X86_64_TPOFF32" },
	{ ZC_R_X86_64_PC64, "R_X86_64_PC64" },
	{ ZC_R_X86_64_GOTOFF64, "R_X86_64_GOTOFF64" },
	{ ZC_R_X86_64_GOTPC32, "R_X86_64_GOTPC32" },
	{ ZC_R_X86_64_GOTPC32_TLSDESC, "R_X86_64_GOTPC32_TLSDESC" },
	{ ZC_R_X86_64_TLSDESC_CALL, "R_X86_64_TLSDESC_CALL" },
	{ ZC_R_X86_64_GOTPCRELX, "R_X86_64_GOTPCRELX" },
	{ ZC_R_X86_64_REX_GOTPCRELX, "R_X86_64_REX_GOTPCRELX" }
};

static int x64_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void x64_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of x86_64 for the linker.
 *
 * Values referenced: [X64] 1.0, 4.4.1 Table 4.9: R_X86_64_RELATIVE 8, GLOB_DAT 6, JUMP_SLOT 7,
 * 64 1, TPOFF64 18, DTPMOD64 16, DTPOFF64 17.
 */
const struct lk_target_ops x64_lk_target_ops = {
	&zc_target_x86_64,
	x64_lk_scan,
	x64_lk_apply,
	X64_PLT_ENTRY_SIZE,
	x64_lk_write_plt_entry,
	8,
	6,
	7,
	1,
	18,
	16,
	17,
	0,
	0xcc,
	0,
	NULL,
	0
};

static const char *x64_reloc_name(uint32_t type);
static int x64_write_field(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint64_t value, unsigned size, int check);
static int x64_field_in_section(struct lk_ctx *ctx, const struct lk_reloc_site *site, unsigned before, unsigned after);
static int x64_is_call_opcode(const struct lk_reloc_site *site);
static int x64_gotpcrelx_relaxable(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int x64_gd_sequence(struct lk_ctx *ctx, struct lk_reloc_site *site, uint32_t *call_index);
static int x64_ld_sequence(struct lk_ctx *ctx, struct lk_reloc_site *site, uint32_t *call_index);
static int x64_ie_rewritable(const struct lk_reloc_site *site, int *is_add);
static void x64_rewrite_gd_to_le(unsigned char *start, int32_t tp_offset);
static void x64_rewrite_gd_to_ie(unsigned char *start, int32_t got_displacement);
static void x64_rewrite_ld_to_le(unsigned char *start);
static void x64_rewrite_ie_to_le(unsigned char *field, int is_add, int32_t tp_offset);
static int x64_scan_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_scan_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_apply_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_scan_pc(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_scan_got(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_apply_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_apply_pc(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_apply_got(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int x64_is_tls_relocation(uint32_t type);
static int x64_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int x64_is_absolute_symbol(const struct lk_symbol *symbol);
static int x64_needs_symbol(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int x64_run_time_symbol(const struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int x64_gd_symbol_to_initial_exec(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static uint64_t x64_tls_offset(const struct lk_ctx *ctx, const struct lk_reloc_site *site);

/* Records the GOT, PLT, TLS and dynamic needs of one relocation. */
static int
x64_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint32_t type;
	int run_time;
	int status;

	/* Thread-local symbols belong to the TLS relocations and the others to the ordinary ones. */
	status = x64_check_thread_local(ctx, site);
	if (status != 0)
		return -1;

	/* Each kind of relocation reserves what it needs. */
	type = site->reloc->type;
	switch (type) {
	case ZC_R_X86_64_NONE:
		/* Does nothing, so it uses no symbol: both passes skip it. */
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;

	case ZC_R_X86_64_64:
	case ZC_R_X86_64_32:
	case ZC_R_X86_64_32S:
	case ZC_R_X86_64_16:
	case ZC_R_X86_64_8:
		/* The absolute kinds need a run-time relocation in a position-independent output. */
		status = x64_scan_data(ctx, site);
		return status;

	case ZC_R_X86_64_PC32:
	case ZC_R_X86_64_PLT32:
	case ZC_R_X86_64_PC16:
	case ZC_R_X86_64_PC8:
	case ZC_R_X86_64_PC64:
		/* The place-relative kinds go through the PLT when the name is found at run time. */
		status = x64_scan_pc(ctx, site);
		return status;

	case ZC_R_X86_64_GOTPCREL:
	case ZC_R_X86_64_GOTPCRELX:
	case ZC_R_X86_64_REX_GOTPCRELX:
		/* The GOT kinds reserve a slot unless the load can become an address computation. */
		status = x64_scan_got(ctx, site);
		return status;

	case ZC_R_X86_64_GOTOFF64:
		/* The distance to the GOT: the table must exist, and the symbol must bind here. */
		ctx->got_referenced = 1;
		status = x64_needs_symbol(ctx, site);
		if (status != 0)
			return -1;
		run_time = x64_run_time_symbol(ctx, site);
		if (run_time != 0) {
			lk_reloc_error(ctx, site, "%s against the run-time symbol `%s'; recompile with -fPIC", x64_reloc_name(type), lk_symbol_name(site->symbol));
			return -1;
		}
		return 0;

	case ZC_R_X86_64_GOTPC32:
		/* The distance from the place to the GOT: the table must exist. */
		ctx->got_referenced = 1;
		return 0;

	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_DTPOFF64:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TPOFF32:
		/* The thread-local kinds. */
		status = x64_scan_tls(ctx, site);
		return status;

	case ZC_R_X86_64_GOTPC32_TLSDESC:
	case ZC_R_X86_64_TLSDESC_CALL:
		/* The compilers of the tree never make them. */
		lk_reloc_error(ctx, site, "TLS descriptors are not supported (%s)", x64_reloc_name(type));
		return -1;

	default:
		break;
	}

	/* Every other number is outside what a user program needs. */
	lk_reloc_error(ctx, site, "unsupported relocation %s", x64_reloc_name(type));
	return -1;
}

/* Computes and writes one relocated field, or emits a dynamic relocation. */
static int
x64_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint32_t type;
	uint64_t value;
	int status;

	/* Each kind of relocation computes its field. */
	type = site->reloc->type;
	switch (type) {
	case ZC_R_X86_64_NONE:
		/* Nothing to do. */
		return 0;

	case ZC_R_X86_64_64:
	case ZC_R_X86_64_32:
	case ZC_R_X86_64_32S:
	case ZC_R_X86_64_16:
	case ZC_R_X86_64_8:
		/* S + A in the field's width. */
		status = x64_apply_data(ctx, site);
		return status;

	case ZC_R_X86_64_PC32:
	case ZC_R_X86_64_PLT32:
	case ZC_R_X86_64_PC16:
	case ZC_R_X86_64_PC8:
	case ZC_R_X86_64_PC64:
		/* S + A - P, or L + A - P for a call through the PLT. */
		status = x64_apply_pc(ctx, site);
		return status;

	case ZC_R_X86_64_GOTPCREL:
	case ZC_R_X86_64_GOTPCRELX:
	case ZC_R_X86_64_REX_GOTPCRELX:
		/* G + GOT + A - P, or the relaxed S + A - P. */
		status = x64_apply_got(ctx, site);
		return status;

	case ZC_R_X86_64_GOTOFF64:
		/* S + A - GOT, in 64 bits. */
		value = site->value + (uint64_t)site->reloc->addend - lk_got_address(ctx);
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;

	case ZC_R_X86_64_GOTPC32:
		/* GOT + A - P. */
		value = lk_got_address(ctx) + (uint64_t)site->reloc->addend - site->place;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_DTPOFF64:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TPOFF32:
		/* The thread-local kinds. */
		status = x64_apply_tls(ctx, site);
		return status;

	default:
		break;
	}

	/* The scan refused every other number; reaching here is a bug. */
	zc_internal_error(__FILE__, __LINE__, "a relocation the scan refused reached the apply pass");
	return -1;
}

/*
 * Writes jmp *slot(%rip) and int3 padding.
 *
 * FF /4 is JMP r/m64 and ModRM 25 (mod 00, reg 4, r/m 101) makes the operand
 * a RIP-relative memory word, so the next four bytes are the distance from
 * the end of the six-byte jump to the slot; the ten bytes that follow are
 * int3, never reached.
 */
static void
x64_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	uint64_t distance;

	/* The jump through the slot. */
	entry[0] = 0xff;
	entry[1] = 0x25;
	distance = got_slot_address - (entry_address + 6U);
	zc_put_le(entry + 2, distance, 4);

	/* The rest of the entry stops the processor. */
	memset(entry + 6, 0xcc, X64_PLT_ENTRY_SIZE - 6);
}

/* "R_X86_64_PC32"; "R_X86_64_<n>" for others. */
static const char *
x64_reloc_name(
	uint32_t type)
{
	size_t index;

	/* The numbers the psABI names. */
	for (index = 0;
	     index < ZC_COUNTOF(x64_reloc_names);
	     index++) {
		if (x64_reloc_names[index].type == type)
			return x64_reloc_names[index].name;
	}

	/* Any other number is written as it is. */
	sprintf(x64_unknown_name, "R_X86_64_%lu", (unsigned long)type);
	return x64_unknown_name;
}

/* Check: 0 none, 1 signed, 2 unsigned. */
static int
x64_write_field(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint64_t value,
	unsigned size,
	int check)
{
	int status;

	/* The field lies inside the section the relocation belongs to. */
	status = x64_field_in_section(ctx, site, 0, size);
	if (status == 0) {
		lk_reloc_error(ctx, site, "the %u-byte field of %s extends past the end of the section", size, x64_reloc_name(site->reloc->type));
		return -1;
	}

	/* The value must fit the field the way the relocation's kind says. */
	if (check == 1) {
		status = lk_check_signed(ctx, site, (int64_t)value, size * 8U);
		if (status != 0)
			return -1;
	} else if (check == 2) {
		status = lk_check_unsigned(ctx, site, value, size * 8U);
		if (status != 0)
			return -1;
	}

	/* Stores the low bytes, least significant first. */
	zc_put_le(site->bytes, value, size);

	/* Succeeded. */
	return 0;
}

/* Bytes [offset-before, offset+after) inside the section. */
static int
x64_field_in_section(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	unsigned before,
	unsigned after)
{
	uint64_t offset;
	uint64_t size;

	ZC_UNUSED_PARAMETER(ctx);

	/* The bytes before the field start at or after the section's start. */
	offset = site->reloc->offset;
	if (offset < before)
		return 0;

	/* The bytes from the field on end at or before the section's end. */
	size = lk_section_size(site->section);
	if (offset > size)
		return 0;
	if (size - offset < after)
		return 0;

	/* All the bytes are in the section. */
	return 1;
}

/* The byte before the field is E8 or E9. */
static int
x64_is_call_opcode(
	const struct lk_reloc_site *site)
{
	int inside;

	/* The opcode of a call or a jump is the byte before its displacement. */
	inside = x64_field_in_section(NULL, site, 1, 4);
	if (inside == 0)
		return 0;

	/* E8 is CALL rel32 and E9 is JMP rel32. */
	if (site->bytes[-1] == 0xe8)
		return 1;
	if (site->bytes[-1] == 0xe9)
		return 1;

	/* Some other instruction. */
	return 0;
}

/* Tells whether a GOTPCRELX load may become a lea of the symbol. */
static int
x64_gotpcrelx_relaxable(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	int local;
	int inside;
	int pic;
	int absolute;

	/* The option keeps every load. */
	if (ctx->options->no_relax != 0)
		return 0;

	/* Only the kinds that say the load may be rewritten. */
	if (site->reloc->type != ZC_R_X86_64_GOTPCRELX && site->reloc->type != ZC_R_X86_64_REX_GOTPCRELX)
		return 0;

	/* The symbol must be defined in this output and bind here. */
	if (site->symbol == NULL)
		return 0;
	local = lk_symbol_is_local_definition(ctx, site->symbol);
	if (local == 0)
		return 0;

	/* A position-independent output moves, and an absolute value does not move with it. */
	pic = lk_output_is_pic(ctx);
	absolute = x64_is_absolute_symbol(site->symbol);
	if (pic != 0 && absolute != 0)
		return 0;

	/* A linker script can put a name it assigns, or an absolute value, out of reach of a lea. */
	if (ctx->script != NULL && (site->symbol->script_defined != 0 || absolute != 0))
		return 0;

	/* The two bytes before the field are the opcode and the ModRM byte of the load. */
	inside = x64_field_in_section(ctx, site, 2, 4);
	if (inside == 0)
		return 0;

	/* 8B is MOV r64, r/m64. */
	if (site->bytes[-2] != 0x8b)
		return 0;

	/* ModRM with mod 00 and r/m 101 is the RIP-relative form. */
	if ((site->bytes[-1] & 0xc7) != 0x05)
		return 0;

	/* The load can be turned into a lea. */
	return 1;
}

/* Checks the 16 bytes and finds the PLT32 at +8. */
static int
x64_gd_sequence(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	uint32_t *call_index)
{
	static const unsigned char before[4] = { 0x66, 0x48, 0x8d, 0x3d };
	static const unsigned char after[4] = { 0x66, 0x66, 0x48, 0xe8 };
	const struct zc_obj_reloc *call;
	const unsigned char *bytes;
	int inside;

	/* The sequence runs from 4 bytes before the field to 12 bytes after it. */
	inside = x64_field_in_section(ctx, site, 4, 12);
	if (inside == 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence: it does not fit in the section");
		return -1;
	}

	/* leaq x@tlsgd(%rip), %rdi with its data16 prefix before the field. */
	bytes = site->bytes;
	if (memcmp(bytes - 4, before, sizeof(before)) != 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence");
		return -1;
	}

	/* data16 data16 rex.W call, then the displacement of the call. */
	if (memcmp(bytes + 4, after, sizeof(after)) != 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence");
		return -1;
	}

	/* The call's displacement has its own relocation, against __tls_get_addr. */
	call = lk_reloc_at(site->section, site->reloc->offset + 8U, call_index);
	if (call == NULL) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence: the call has no relocation");
		return -1;
	}
	if (call->type != ZC_R_X86_64_PLT32 && call->type != ZC_R_X86_64_PC32) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence: the call has a relocation of another kind");
		return -1;
	}
	if (call->symbol == 0 || strcmp(site->section->file->symbols[call->symbol]->name, X64_TLS_GET_ADDR) != 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS GD sequence: the call is not to " X64_TLS_GET_ADDR);
		return -1;
	}

	/* The sequence is the one the compiler writes. */
	return 0;
}

/* Checks the 12 bytes and finds the PLT32 at +5. */
static int
x64_ld_sequence(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site,
	uint32_t *call_index)
{
	static const unsigned char before[3] = { 0x48, 0x8d, 0x3d };
	const struct zc_obj_reloc *call;
	const unsigned char *bytes;
	int inside;

	/* The sequence runs from 3 bytes before the field to 9 bytes after it. */
	inside = x64_field_in_section(ctx, site, 3, 9);
	if (inside == 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence: it does not fit in the section");
		return -1;
	}

	/* leaq x@tlsld(%rip), %rdi before the field. */
	bytes = site->bytes;
	if (memcmp(bytes - 3, before, sizeof(before)) != 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence");
		return -1;
	}

	/* call rel32 after it. */
	if (bytes[4] != 0xe8) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence");
		return -1;
	}

	/* The call's displacement has its own relocation, against __tls_get_addr. */
	call = lk_reloc_at(site->section, site->reloc->offset + 5U, call_index);
	if (call == NULL) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence: the call has no relocation");
		return -1;
	}
	if (call->type != ZC_R_X86_64_PLT32 && call->type != ZC_R_X86_64_PC32) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence: the call has a relocation of another kind");
		return -1;
	}
	if (call->symbol == 0 || strcmp(site->section->file->symbols[call->symbol]->name, X64_TLS_GET_ADDR) != 0) {
		lk_reloc_error(ctx, site, "unrecognized TLS LD sequence: the call is not to " X64_TLS_GET_ADDR);
		return -1;
	}

	/* The sequence is the one the compiler writes. */
	return 0;
}

/* Mov or add from x@gottpoff(%rip) with REX.W. */
static int
x64_ie_rewritable(
	const struct lk_reloc_site *site,
	int *is_add)
{
	int inside;
	unsigned char rex;
	unsigned char opcode;

	/* The REX prefix, the opcode and the ModRM byte come right before the field. */
	inside = x64_field_in_section(NULL, site, 3, 4);
	if (inside == 0)
		return 0;

	/* REX.W with or without REX.R (the destination is one of the 16 registers). */
	rex = site->bytes[-3];
	if (rex != 0x48 && rex != 0x4c)
		return 0;

	/* 8B is MOV r64, r/m64 and 03 is ADD r64, r/m64. */
	opcode = site->bytes[-2];
	if (opcode != 0x8b && opcode != 0x03)
		return 0;

	/* ModRM with mod 00 and r/m 101 is the RIP-relative form. */
	if ((site->bytes[-1] & 0xc7) != 0x05)
		return 0;

	/* Tells which of the two it is. */
	*is_add = 0;
	if (opcode == 0x03)
		*is_add = 1;
	return 1;
}

/*
 * Rewrites a general-dynamic sequence to local-exec.
 *
 * The 16 bytes become movq %fs:0, %rax (9 bytes) and leaq tpoff(%rax), %rax:
 * 48 REX.W, 8D the LEA opcode, 80 the ModRM byte of [rax + disp32] with
 * destination rax.
 */
static void
x64_rewrite_gd_to_le(
	unsigned char *start,
	int32_t tp_offset)
{
	/* The thread pointer is loaded into rax. */
	memcpy(start, x64_load_thread_pointer, sizeof(x64_load_thread_pointer));

	/* rax plus the symbol's offset is the symbol's address. */
	start[9] = 0x48;
	start[10] = 0x8d;
	start[11] = 0x80;
	zc_put_le(start + 12, (uint64_t)(uint32_t)tp_offset, 4);
}

/*
 * Rewrites a general-dynamic sequence to initial-exec.
 *
 * The 16 bytes become movq %fs:0, %rax and addq slot(%rip), %rax: 48 REX.W,
 * 03 the ADD r64, r/m64 opcode, 05 the ModRM byte of the RIP-relative form
 * with destination rax.  The displacement is relative to the end of the 16
 * bytes.
 */
static void
x64_rewrite_gd_to_ie(
	unsigned char *start,
	int32_t got_displacement)
{
	/* The thread pointer is loaded into rax. */
	memcpy(start, x64_load_thread_pointer, sizeof(x64_load_thread_pointer));

	/* The slot's value, the symbol's offset from the thread pointer, is added to it. */
	start[9] = 0x48;
	start[10] = 0x03;
	start[11] = 0x05;
	zc_put_le(start + 12, (uint64_t)(uint32_t)got_displacement, 4);
}

/*
 * Rewrites a local-dynamic sequence to local-exec.
 *
 * The 12 bytes become the thread pointer load preceded by three data16
 * prefixes (66), which pad it to the length of the original sequence.
 */
static void
x64_rewrite_ld_to_le(
	unsigned char *start)
{
	/* The padding, then the load of the thread pointer into rax. */
	start[0] = 0x66;
	start[1] = 0x66;
	start[2] = 0x66;
	memcpy(start + 3, x64_load_thread_pointer, sizeof(x64_load_thread_pointer));
}

/*
 * Rewrites an initial-exec load or add to local-exec.
 *
 * The three bytes before the field are REX, opcode and ModRM.  The load
 * becomes movq $tpoff, %reg (C7 /0, with the register in the r/m field) and
 * the add becomes addq $tpoff, %reg (81 /0).  The register moves from the
 * reg field to the r/m field, so REX.R (04) becomes REX.B (01).
 */
static void
x64_rewrite_ie_to_le(
	unsigned char *field,
	int is_add,
	int32_t tp_offset)
{
	unsigned char rex;
	unsigned char modrm;
	unsigned char reg;

	/* The register the instruction names. */
	rex = field[-3];
	modrm = field[-1];
	reg = (unsigned char)((modrm >> 3) & 7);

	/* The register's high bit moves from REX.R to REX.B. */
	if ((rex & 0x04) != 0)
		rex = (unsigned char)((rex & ~0x04) | 0x01);
	field[-3] = rex;

	/* MOV r/m64, imm32 or ADD r/m64, imm32. */
	if (is_add != 0)
		field[-2] = 0x81;
	else
		field[-2] = 0xc7;

	/* The register direct form of the ModRM byte (mod 11, reg field /0). */
	field[-1] = (unsigned char)(0xc0 | reg);

	/* The offset from the thread pointer is the immediate. */
	zc_put_le(field, (uint64_t)(uint32_t)tp_offset, 4);
}

/* R_X86_64_64 and the small absolute kinds. */
static int
x64_scan_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	int absolute;
	int dynamic;
	int local;
	int pic;

	/* A static executable keeps every address as the link made it. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0)
		return 0;

	/* A position-independent output cannot hold a small absolute address. */
	if (site->reloc->type != ZC_R_X86_64_64) {
		lk_reloc_error(ctx, site, "%s cannot be used in a position-independent output; recompile with -fPIC", x64_reloc_name(site->reloc->type));
		return -1;
	}

	/* An absolute value, or a name that resolves to 0, needs no help from the loader. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	absolute = x64_is_absolute_symbol(symbol);
	if (absolute != 0)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0)
		return 0;

	/* The loader must add the base or look the name up, which needs a place it may write. */
	if (lk_section_is_writable(site->section) == 0) {
		lk_reloc_error(ctx, site, "%s against `%s' in a read-only section would need a text relocation", x64_reloc_name(site->reloc->type), symbol->name);
		return -1;
	}
	lk_reserve_dynamic(ctx, 1);

	/* Succeeded. */
	return 0;
}

/* Records the GOT needs of a TLS relocation. */
static int
x64_scan_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	uint32_t call_index;
	int status;
	int relaxable;
	int rewritable;
	int initial_exec;
	int shared;
	int local;
	int run_time;
	int is_add;

	/* The access models need the symbol, except the local-dynamic one that names only the module. */
	type = site->reloc->type;
	symbol = site->symbol;
	if (type != ZC_R_X86_64_TLSLD) {
		status = x64_needs_symbol(ctx, site);
		if (status != 0)
			return -1;
	}

	/* Each model has its own rules. */
	switch (type) {
	case ZC_R_X86_64_TLSGD:
		/* A symbol of this executable: the sequence becomes a fixed offset. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		if (relaxable != 0) {
			status = x64_gd_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			lk_reloc_consume(ctx, site->section, call_index);
			return 0;
		}

		/* A symbol of a shared object, in an executable: the sequence becomes a load of the offset from a slot. */
		initial_exec = x64_gd_symbol_to_initial_exec(ctx, symbol);
		if (initial_exec != 0) {
			status = x64_gd_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			lk_reloc_consume(ctx, site->section, call_index);
			lk_tls_ie_slot(ctx, symbol);
			return 0;
		}

		/* In a shared object the sequence stays and the loader fills a pair of slots. */
		shared = lk_output_is_shared(ctx);
		if (shared != 0) {
			lk_tls_gd_slots(ctx, symbol);
			return 0;
		}

		/* Anything else (a name nothing defines) cannot be linked. */
		lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", symbol->name);
		return -1;

	case ZC_R_X86_64_TLSLD:
		/* An executable keeps its own block at a fixed offset: the sequence is rewritten. */
		shared = lk_output_is_shared(ctx);
		if (shared == 0) {
			status = x64_ld_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			lk_reloc_consume(ctx, site->section, call_index);
			return 0;
		}

		/* A shared object asks the loader for its own module. */
		lk_tls_ld_slots(ctx);
		return 0;

	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_DTPOFF64:
		/* An offset in the block of this output: the symbol must be defined and bind here. */
		local = lk_symbol_is_local_definition(ctx, symbol);
		if (local == 0) {
			lk_reloc_error(ctx, site, "%s against `%s', which this output does not define", x64_reloc_name(type), symbol->name);
			return -1;
		}
		return 0;

	case ZC_R_X86_64_GOTTPOFF:
		/* A symbol of this executable: the load becomes a constant when it has the usual form. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		rewritable = x64_ie_rewritable(site, &is_add);
		if (relaxable != 0 && rewritable != 0)
			return 0;

		/* Otherwise a slot holds the offset. */
		lk_tls_ie_slot(ctx, symbol);
		shared = lk_output_is_shared(ctx);
		if (shared != 0)
			lk_mark_static_tls(ctx);
		return 0;

	case ZC_R_X86_64_TPOFF32:
		/* A fixed offset from the thread pointer is only valid in an executable, for its own symbol. */
		shared = lk_output_is_shared(ctx);
		if (shared != 0) {
			lk_reloc_error(ctx, site, "local-exec TLS in a shared object (%s against `%s')", x64_reloc_name(type), symbol->name);
			return -1;
		}
		run_time = x64_run_time_symbol(ctx, site);
		if (run_time != 0) {
			lk_reloc_error(ctx, site, "%s against `%s', which is found at run time", x64_reloc_name(type), symbol->name);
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

/* Applies a TLS relocation, rewriting the sequence when it relaxes. */
static int
x64_apply_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	unsigned char *start;
	uint32_t type;
	uint32_t call_index;
	uint64_t value;
	uint64_t slot;
	int64_t offset;
	int status;
	int relaxable;
	int rewritable;
	int initial_exec;
	int shared;
	int is_add;

	/* The place's relocation, symbol and addend. */
	type = site->reloc->type;
	symbol = site->symbol;

	/* Each model computes its own field. */
	switch (type) {
	case ZC_R_X86_64_TLSGD:
		/* The sequence starts four bytes before the field. */
		status = x64_gd_sequence(ctx, site, &call_index);
		if (status != 0)
			return -1;
		start = site->bytes - 4;
		relaxable = lk_tls_relaxable(ctx, symbol);

		/* A symbol of this executable: the offset from the thread pointer is a constant. */
		if (relaxable != 0) {
			if (site->reloc->addend != -4) {
				lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");
				return -1;
			}
			offset = lk_tls_tp_offset(ctx, site->value);
			status = lk_check_signed(ctx, site, offset, 32);
			if (status != 0)
				return -1;
			x64_rewrite_gd_to_le(start, (int32_t)offset);
			return 0;
		}

		/* A symbol of a shared object in an executable: the sequence loads the offset from its slot. */
		initial_exec = x64_gd_symbol_to_initial_exec(ctx, symbol);
		if (initial_exec != 0) {
			slot = lk_got_slot_address(ctx, lk_symbol_tls_ie_index(symbol));
			offset = (int64_t)(slot - (site->place - 4U + 16U));
			status = lk_check_signed(ctx, site, offset, 32);
			if (status != 0)
				return -1;
			x64_rewrite_gd_to_ie(start, (int32_t)offset);
			return 0;
		}

		/* A shared object keeps the sequence; the field points at the pair of slots. */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_gd_index(symbol));
		value = slot + (uint64_t)site->reloc->addend - site->place;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_TLSLD:
		/* An executable: the sequence is replaced by the load of the thread pointer. */
		shared = lk_output_is_shared(ctx);
		if (shared == 0) {
			status = x64_ld_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			x64_rewrite_ld_to_le(site->bytes - 3);
			return 0;
		}

		/* A shared object: the field points at the module's pair of slots. */
		slot = lk_got_slot_address(ctx, ctx->tls_ld_index);
		value = slot + (uint64_t)site->reloc->addend - site->place;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_DTPOFF32:
		/* The offset of the symbol, in 32 bits. */
		value = x64_tls_offset(ctx, site);
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_DTPOFF64:
		/* The offset of the symbol, in 64 bits. */
		value = x64_tls_offset(ctx, site);
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;

	case ZC_R_X86_64_GOTTPOFF:
		/* A symbol of this executable with the usual load: the load becomes an immediate. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		rewritable = x64_ie_rewritable(site, &is_add);
		if (relaxable != 0 && rewritable != 0) {
			if (site->reloc->addend != -4) {
				lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");
				return -1;
			}
			offset = lk_tls_tp_offset(ctx, site->value);
			status = lk_check_signed(ctx, site, offset, 32);
			if (status != 0)
				return -1;
			x64_rewrite_ie_to_le(site->bytes, is_add, (int32_t)offset);
			return 0;
		}

		/* Otherwise the field points at the slot that holds the offset. */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_ie_index(symbol));
		value = slot + (uint64_t)site->reloc->addend - site->place;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_TPOFF32:
		/* The offset from the thread pointer plus the addend, in 32 bits. */
		offset = lk_tls_tp_offset(ctx, site->value);
		value = (uint64_t)offset + (uint64_t)site->reloc->addend;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	default:
		break;
	}

	/* Not a TLS kind; the caller sent a wrong number. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS apply");
	return -1;
}

/* The place-relative kinds: through the PLT when the name is found at run time, else directly. */
static int
x64_scan_pc(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	int function;
	int dynamic;
	int call;

	/* A name bound at link time is reached directly. */
	type = site->reloc->type;
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic == 0)
		return 0;

	/* A call to a name found at run time goes through the symbol's PLT entry. */
	if (type == ZC_R_X86_64_PLT32) {
		lk_plt_entry(ctx, symbol);
		return 0;
	}

	/* A function reached by a plain call or jump may use the PLT; its address taken in another way cannot, because there is no copy relocation. */
	function = lk_symbol_is_function(symbol);
	call = x64_is_call_opcode(site);
	if (type == ZC_R_X86_64_PC32 && function != 0 && call != 0) {
		lk_plt_entry(ctx, symbol);
		return 0;
	}

	/* Anything else would need the value of a symbol that is not known until run time. */
	lk_reloc_error(ctx, site, "%s against the shared symbol `%s'; recompile with -fPIC", x64_reloc_name(type), symbol->name);
	return -1;
}

/* The GOT kinds: a slot, unless the load becomes an address computation. */
static int
x64_scan_got(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int status;
	int relaxable;

	/* The slot belongs to a symbol. */
	status = x64_needs_symbol(ctx, site);
	if (status != 0)
		return -1;

	/* A load that is rewritten needs no slot. */
	relaxable = x64_gotpcrelx_relaxable(ctx, site);
	if (relaxable != 0)
		return 0;

	/* Reserves the symbol's slot. */
	lk_got_slot(ctx, site->symbol);

	/* Succeeded. */
	return 0;
}

/* S + A in the field's width. */
static int
x64_apply_data(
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

	/* The value every kind writes when it is known at link time. */
	value = site->value + (uint64_t)site->reloc->addend;
	symbol = site->symbol;

	/* The small kinds, each with the check that its extension asks for. */
	switch (site->reloc->type) {
	case ZC_R_X86_64_32:
		status = x64_write_field(ctx, site, value, 4, 2);
		return status;

	case ZC_R_X86_64_32S:
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_16:
		status = x64_write_field(ctx, site, value, 2, 2);
		return status;

	case ZC_R_X86_64_8:
		status = x64_write_field(ctx, site, value, 1, 2);
		return status;

	default:
		break;
	}

	/* A static executable writes the address as it is. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0) {
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;
	}

	/* An absolute value or a name that resolves to 0 is written as it is in any output. */
	absolute = 0;
	if (symbol != NULL)
		absolute = x64_is_absolute_symbol(symbol);
	if (symbol == NULL || absolute != 0) {
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;
	}
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0) {
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;
	}

	/* A name found at run time: the loader writes it, the field starts as 0. */
	if (dynamic != 0) {
		status = lk_emit_dynamic(ctx, site->place, x64_lk_target_ops.dyn_abs64, symbol, site->reloc->addend);
		if (status != 0)
			return -1;
		status = x64_write_field(ctx, site, 0, 8, 0);
		return status;
	}

	/* A definition here: the loader adds the base to the value written. */
	status = lk_emit_dynamic(ctx, site->place, x64_lk_target_ops.dyn_relative, NULL, (int64_t)value);
	if (status != 0)
		return -1;
	status = x64_write_field(ctx, site, value, 8, 0);
	return status;
}

/* S + A - P, or L + A - P for a call through the PLT. */
static int
x64_apply_pc(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	uint64_t target;
	uint64_t value;
	int status;
	int has_entry;

	/* The address the relocation goes to: the symbol, or its PLT entry when it has one. */
	type = site->reloc->type;
	symbol = site->symbol;
	target = site->value;
	has_entry = 0;
	if (symbol != NULL)
		has_entry = lk_has_plt_entry(symbol);
	if (has_entry != 0)
		target = lk_plt_entry_address(ctx, lk_symbol_plt_index(symbol));
	value = target + (uint64_t)site->reloc->addend - site->place;

	/* The width and the check of each kind. */
	switch (type) {
	case ZC_R_X86_64_PC32:
	case ZC_R_X86_64_PLT32:
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;

	case ZC_R_X86_64_PC16:
		status = x64_write_field(ctx, site, value, 2, 1);
		return status;

	case ZC_R_X86_64_PC8:
		status = x64_write_field(ctx, site, value, 1, 1);
		return status;

	case ZC_R_X86_64_PC64:
		status = x64_write_field(ctx, site, value, 8, 0);
		return status;

	default:
		break;
	}

	/* Not a place-relative kind; the caller sent a wrong number. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not place-relative reached the place-relative apply");
	return -1;
}

/* G + GOT + A - P, or the relaxed S + A - P. */
static int
x64_apply_got(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	uint64_t slot;
	uint64_t value;
	int status;
	int relaxable;

	/* A load that was relaxed becomes a lea of the symbol itself: opcode 8D is LEA, and the ModRM byte stays. */
	relaxable = x64_gotpcrelx_relaxable(ctx, site);
	if (relaxable != 0) {
		site->bytes[-2] = 0x8d;
		value = site->value + (uint64_t)site->reloc->addend - site->place;
		status = x64_write_field(ctx, site, value, 4, 1);
		return status;
	}

	/* Otherwise the field points at the symbol's slot. */
	slot = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));
	value = slot + (uint64_t)site->reloc->addend - site->place;
	status = x64_write_field(ctx, site, value, 4, 1);
	return status;
}

/* Tells whether a relocation type belongs to the thread-local models: 1 or 0. */
static int
x64_is_tls_relocation(
	uint32_t type)
{
	/* The models of [X64] 10.3. */
	switch (type) {
	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_DTPOFF64:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TPOFF32:
	case ZC_R_X86_64_GOTPC32_TLSDESC:
	case ZC_R_X86_64_TLSDESC_CALL:
		return 1;

	default:
		break;
	}

	/* An ordinary relocation. */
	return 0;
}

/* A thread-local symbol belongs to the TLS relocations, and they to it. */
static int
x64_check_thread_local(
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

	/* The local-dynamic model names the module, and any symbol will do; a relocation that does nothing has no use for the symbol. */
	type = site->reloc->type;
	if (type == ZC_R_X86_64_TLSLD)
		return 0;
	if (type == ZC_R_X86_64_NONE)
		return 0;
	reloc_is_tls = x64_is_tls_relocation(type);

	/* A TLS model against an ordinary symbol. */
	if (reloc_is_tls != 0 && symbol_is_tls == 0) {
		lk_reloc_error(ctx, site, "%s against the symbol `%s', which is not thread-local", x64_reloc_name(type), symbol->name);
		return -1;
	}

	/* An ordinary relocation against a thread-local symbol. */
	if (reloc_is_tls == 0 && symbol_is_tls != 0) {
		lk_reloc_error(ctx, site, "%s against the thread-local symbol `%s'", x64_reloc_name(type), symbol->name);
		return -1;
	}

	/* They agree. */
	return 0;
}

/* Tells whether a symbol has no address that depends on where the output is loaded: 1 or 0. */
static int
x64_is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols (even one with no section, the start of the headers) are places in the image, so they move with the load address. */
	return 0;
}

/* The relocation must name a symbol. */
static int
x64_needs_symbol(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	/* Symbol number 0 names none. */
	if (site->symbol != NULL)
		return 0;

	/* The kind computes from a symbol's place. */
	lk_reloc_error(ctx, site, "%s needs a symbol", x64_reloc_name(site->reloc->type));
	return -1;
}

/* Tells whether the site's symbol (not NULL: x64_needs_symbol came first) is found at run time: 1 or 0. */
static int
x64_run_time_symbol(
	const struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	int dynamic;

	/* The output kind and the symbol decide. */
	dynamic = lk_symbol_is_dynamic(ctx, site->symbol);
	return dynamic;
}

/* A general-dynamic access to a symbol of a shared object, from a position-independent executable. */
static int
x64_gd_symbol_to_initial_exec(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	int dynamic;

	/* Only an executable loads the symbol's offset at start-up; a shared object keeps the model. */
	if (ctx->options->kind != LK_OUTPUT_PIE)
		return 0;

	/* The symbol comes from another module. */
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic != 0)
		return 1;

	/* It is this executable's own. */
	return 0;
}

/* The offset a DTPOFF relocation holds: from the thread pointer in an executable, in the module's block in a shared object. */
static uint64_t
x64_tls_offset(
	const struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	uint64_t value;
	int64_t offset;

	/* A shared object's block is addressed from its own start, less the target's bias. */
	if (lk_output_is_shared(ctx) != 0) {
		value = lk_tls_dtp_offset(ctx, site->value);
		value += (uint64_t)site->reloc->addend;
		value -= (uint64_t)ctx->ops->tls_dtv_bias;
		return value;
	}

	/* An executable has the local-dynamic sequence rewritten to local-exec, so the offset is from the thread pointer. */
	offset = lk_tls_tp_offset(ctx, site->value);
	value = (uint64_t)offset + (uint64_t)site->reloc->addend;
	return value;
}
