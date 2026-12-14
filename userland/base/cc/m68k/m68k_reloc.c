/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocation arithmetic of the m68k linker: the value of one relocation
 * and the size of the field it is written to, from the symbol, the place and
 * the addend.  The linker's core, which finds the symbol and writes the
 * field, is not involved, so the arithmetic is built and tested alone.
 *
 * The object files are RELA, so the addend is the one the ELF reader took
 * from the relocation entry; the field itself holds nothing to add.  The
 * place is the address of the field, and for a PC-relative type the assembler
 * has already folded the distance from the field to the PC base of the
 * instruction into the addend, so the value is S + A - P for all of them.
 *
 * Values referenced: the relocation type numbers and their sizes are those
 * of GNU binutils 2.46.1 m68k-elf-as, observed in objects assembled with
 * .reloc; the formulas S + A and S + A - P are those of the generic ELF
 * relocation definitions.  The address space is 32 bits, so a 32-bit field
 * takes the value modulo 2^32.  A 16-bit or 8-bit absolute field accepts a
 * number that is either signed or unsigned in that width, because the same
 * field is read as an unsigned data word or a sign-extended address; a
 * PC-relative narrow field is a signed displacement.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "m68k/m68k.h"

/*
 * The mask of a value written to a 32-bit field: the address space of the
 * m68k is 32 bits, so every such value is taken modulo 2^32.
 */
#define M68K_RELOC_MASK32	0xffffffffU

/*
 * The mask of a value written to a 16-bit field.
 */
#define M68K_RELOC_MASK16	0xffffU

/*
 * The mask of a value written to an 8-bit field.
 */
#define M68K_RELOC_MASK8	0xffU

/*
 * The diagnostic for a 16-bit or 8-bit field the value does not fit; it
 * lives for the whole run and the caller only reads it.
 */
static const char m68k_reloc_message_range[] = "relocation value does not fit the field";

/*
 * The diagnostic for a type this arithmetic does not compute: the global
 * offset table, PLT, dynamic-only and thread-local types (the local-exec
 * 32-bit offset is made by m68k_apply_local_exec instead), and any number that
 * is no type.
 */
static const char m68k_reloc_message_unhandled[] = "relocation type is not handled";

/* The two passes of the linker's relocation part and the writing of a PLT entry. */
static int m68k_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int m68k_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int m68k_check_local_exec(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int m68k_apply_local_exec(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int m68k_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void m68k_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of m68k for the linker.
 *
 * Only the relocations that need no table (the 32-, 16- and 8-bit absolute
 * and PC-relative types) and the local-exec offset of a thread-local symbol
 * are made, in a static executable; the dynamic outputs are refused with a
 * diagnostic.  There is no dynamic linker and no procedure linkage table on
 * this target, so the entry size and the dynamic relocation numbers are 0; a
 * thread-local symbol is reached only through the local-exec offset and is
 * refused for any other type, and the relocation that does nothing is skipped
 * by both passes.
 *
 * The padding byte of executable sections is 0: the nop word 0x4e71 is two
 * bytes, which a one-byte fill cannot make.
 */
const struct lk_target_ops m68k_lk_target_ops = {
	&zc_target_m68k,
	m68k_lk_scan,
	m68k_lk_apply,
	0,
	m68k_lk_write_plt_entry,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	0,
	NULL
};

/* Reads a 64-bit two's complement bit pattern as a signed number. */
static int64_t m68k_reloc_signed(uint64_t bits);

/* Checks a calculation against the range of a narrow field and keeps its low bits. */
static int m68k_reloc_narrow(uint64_t bits, int64_t low, int64_t high, uint64_t mask, uint64_t *value, const char **message);

/*
 * Computes the value of one relocation.
 *
 * Returns 0 with the value and the size of the field it is written to (1, 2
 * or 4 bytes; 0 for R_68K_NONE), or -1 with message set for a type that is
 * not handled or a value that does not fit a 16-bit or 8-bit field.  A 32-bit
 * field takes the value modulo 2^32.  The value and the field size are 0 when
 * the result is -1.  The message may be NULL, and is NULL after a success.
 */
int
m68k_reloc_compute(
	const struct m68k_reloc_input *in,
	uint64_t *value,
	unsigned *field_size,
	const char **message)
{
	uint64_t bits;
	int error;

	/* Starts from an empty answer, so every refusal leaves it the same. */
	*value = 0;
	*field_size = 0;
	if (message != NULL)
		*message = NULL;

	/* Computes the type's calculation as a 64-bit two's complement pattern. */
	switch (in->type) {
	case ZC_R_68K_NONE:
		/* Writes nothing. */
		return 0;

	case ZC_R_68K_32:
		/* S + A. */
		bits = in->S + (uint64_t)in->A;
		*field_size = 4;
		*value = bits & M68K_RELOC_MASK32;
		return 0;

	case ZC_R_68K_PC32:
		/* S + A - P. */
		bits = in->S + (uint64_t)in->A - in->P;
		*field_size = 4;
		*value = bits & M68K_RELOC_MASK32;
		return 0;

	case ZC_R_68K_16:
		/* S + A, as a signed or an unsigned 16-bit number. */
		bits = in->S + (uint64_t)in->A;
		error = m68k_reloc_narrow(bits, -((int64_t)1 << 15), ((int64_t)1 << 16) - 1, M68K_RELOC_MASK16, value, message);
		if (error != 0)
			return -1;
		*field_size = 2;
		return 0;

	case ZC_R_68K_PC16:
		/* S + A - P, as a signed 16-bit number. */
		bits = in->S + (uint64_t)in->A - in->P;
		error = m68k_reloc_narrow(bits, -((int64_t)1 << 15), ((int64_t)1 << 15) - 1, M68K_RELOC_MASK16, value, message);
		if (error != 0)
			return -1;
		*field_size = 2;
		return 0;

	case ZC_R_68K_8:
		/* S + A, as a signed or an unsigned 8-bit number. */
		bits = in->S + (uint64_t)in->A;
		error = m68k_reloc_narrow(bits, -((int64_t)1 << 7), ((int64_t)1 << 8) - 1, M68K_RELOC_MASK8, value, message);
		if (error != 0)
			return -1;
		*field_size = 1;
		return 0;

	case ZC_R_68K_PC8:
		/* S + A - P, as a signed 8-bit number. */
		bits = in->S + (uint64_t)in->A - in->P;
		error = m68k_reloc_narrow(bits, -((int64_t)1 << 7), ((int64_t)1 << 7) - 1, M68K_RELOC_MASK8, value, message);
		if (error != 0)
			return -1;
		*field_size = 1;
		return 0;

	default:
		/*
		 * The global offset table, PLT, copy, glob-dat, jump-slot,
		 * relative and vtable types (7 to 24) and the thread-local
		 * types (25 to 42) need a dynamic linker or a libc this
		 * target does not have, and no other number is a type.
		 */
		if (message != NULL)
			*message = m68k_reloc_message_unhandled;
		return -1;
	}
}

/*
 * Reads a 64-bit two's complement bit pattern as a signed number.
 */
static int64_t
m68k_reloc_signed(
	uint64_t bits)
{
	/* A pattern with the top bit set stands for a negative number, whose magnitude is the complement plus one. */
	if ((bits >> 63) != 0)
		return -(int64_t)(~bits) - 1;

	return (int64_t)bits;
}

/*
 * Checks that a calculation fits a narrow field and writes it to value.
 *
 * The calculation is a 64-bit pattern read as a signed number, which must lie in [low, high]; the field gets the low
 * bits selected by mask.  Returns 0, or -1 with message set.
 */
static int
m68k_reloc_narrow(
	uint64_t bits,
	int64_t low,
	int64_t high,
	uint64_t mask,
	uint64_t *value,
	const char **message)
{
	int64_t number;

	/* Reads the calculation as a signed number. */
	number = m68k_reloc_signed(bits);

	/* Refuses a number outside the field's range. */
	if (number < low || number > high) {
		if (message != NULL)
			*message = m68k_reloc_message_range;
		return -1;
	}

	/* Keeps the bits the field holds. */
	*value = bits & mask;
	return 0;
}

/*
 * Checks that a relocation does not name a thread-local symbol.
 *
 * The address of a thread-local symbol has no meaning for any type that is
 * handled here: the value would be an offset in the template, not an
 * address.  The local-exec offset, which is what such a symbol is for, is
 * checked by m68k_check_local_exec instead.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
m68k_check_thread_local(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct lk_symbol *symbol;
	int symbol_is_tls;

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
	if (symbol_is_tls == 0)
		return 0;

	/* Refused. */
	return lk_reloc_error(ctx, site, "relocation type %u against the thread-local symbol `%s'", (unsigned)site->reloc->type, symbol->name);
}

/*
 * Checks that a local-exec relocation names a thread-local symbol of the output.
 *
 * Values referenced: R_68K_TLS_LE32 (37) is a 32-bit field (m68k.md 11.3); a symbol is thread-local by its type or by
 * the section it names, as m68k_check_thread_local decides.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
m68k_check_local_exec(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct lk_symbol *symbol;
	int symbol_is_tls;

	/* The offset is of a symbol, and of one this link defines. */
	symbol = site->symbol;
	if (symbol == NULL || symbol->state != LK_SYM_DEFINED)
		return lk_reloc_error(ctx, site, "relocation type %u against a symbol that is not defined", (unsigned)site->reloc->type);

	/* The symbol is thread-local by its type, or by the section it names. */
	symbol_is_tls = 0;
	if (symbol->type == ZC_STT_TLS)
		symbol_is_tls = 1;
	if (symbol->section != NULL && (symbol->section->section->flags & ZC_SHF_TLS) != 0)
		symbol_is_tls = 1;
	if (symbol_is_tls == 0)
		return lk_reloc_error(ctx, site, "relocation type %u against the symbol `%s' that is not thread-local", (unsigned)site->reloc->type, symbol->name);

	/* Succeeded: nothing to record. */
	return 0;
}

/*
 * Writes a local-exec relocation: the symbol's offset from the thread pointer plus the addend.
 *
 * The offset is the distance the loader and the C library fix (lk_tls_tp_offset: variant I with the bias of 0x7000 for
 * this target), so it is negative for a symbol in the first 0x7000 bytes of the block.  The field is 32 bits, taken
 * modulo 2^32.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
m68k_apply_local_exec(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int64_t offset;
	uint64_t value;

	/* The symbol's offset from the thread pointer, plus the addend. */
	offset = lk_tls_tp_offset(ctx, site->value);
	value = ((uint64_t)offset + (uint64_t)site->reloc->addend) & M68K_RELOC_MASK32;

	/* The field must lie inside the section it belongs to. */
	if (site->reloc->offset + 4U > lk_section_size(site->section))
		return lk_reloc_error(ctx, site, "the 4-byte field extends past the end of the section");

	/* Stores the four bytes, most significant first. */
	zc_put_endian(site->bytes, value, 4, 1);

	/* Succeeded. */
	return 0;
}

/*
 * Checks that a relocation can be made without the tables of the linker, in a static executable.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
m68k_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct m68k_reloc_input input;
	uint64_t value;
	unsigned field_size;
	const char *message;
	int status;

	/* Only a static executable is linked: there is no dynamic linker on this target. */
	if (ctx->options->kind != LK_OUTPUT_EXEC)
		return lk_reloc_error(ctx, site, "a dynamic m68k output is not supported");

	/* The relocation that does nothing uses no symbol, so both passes skip it. */
	if (site->reloc->type == ZC_R_68K_NONE) {
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;
	}

	/* The offset of a thread-local symbol from the thread pointer is the one relocation that wants a thread-local symbol. */
	if (site->reloc->type == ZC_R_68K_TLS_LE32) {
		status = m68k_check_local_exec(ctx, site);
		return status;
	}

	/* A thread-local symbol has no address to relocate against. */
	status = m68k_check_thread_local(ctx, site);
	if (status != 0)
		return -1;

	/* A type that needs a table or is not handled is refused by the calculation. */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	status = m68k_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s (type %u)", message, (unsigned)input.type);

	/* Succeeded: nothing to record. */
	return 0;
}

/*
 * Computes one relocation and writes it into the output image.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
m68k_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct m68k_reloc_input input;
	uint64_t value;
	unsigned field_size;
	const char *message;
	int status;

	/* The local-exec offset needs the layout of the thread-local storage, which the arithmetic alone does not have. */
	if (site->reloc->type == ZC_R_68K_TLS_LE32) {
		status = m68k_apply_local_exec(ctx, site);
		return status;
	}

	/* The inputs of the calculation: the symbol, the place and the addend. */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;

	/* The calculation, which refuses a value the field cannot hold. */
	status = m68k_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The relocation that writes nothing is done. */
	if (field_size == 0)
		return 0;

	/* The field must lie inside the section it belongs to. */
	if (site->reloc->offset + field_size > lk_section_size(site->section))
		return lk_reloc_error(ctx, site, "the %u-byte field extends past the end of the section", field_size);

	/* Stores the low bytes, most significant first. */
	zc_put_endian(site->bytes, value, field_size, 1);

	/* Succeeded. */
	return 0;
}

/*
 * Writes one entry of the procedure linkage table, which this target has none of.
 */
static void
m68k_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	/* The scan refuses a dynamic output, so no entry is ever asked for. */
	zc_internal_error(__FILE__, __LINE__, "m68k has no procedure linkage table");
}
