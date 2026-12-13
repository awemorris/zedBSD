/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocation arithmetic of the i386 linker: the value of one relocation
 * and the size of the field it is written to, from the symbol, the place, the
 * start of the global offset table and the addend.  The linker's core, which
 * finds the symbol and writes the field, is not involved, so the arithmetic
 * is built and tested alone.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (the relocation types and
 * their calculations) and the definitions of S, A, P, G, GOT and L before it.
 * The table gives R_386_GOT32 as G + A - GOT, where G is the offset of the
 * symbol's slot in the global offset table; here G is the address of the
 * slot, so the offset is G - GOT and the value is G + A - GOT.  The earlier
 * edition [ABI386] 4 (Figure 4-4) prints G + A - P for the same type, but its
 * description of the type ("the distance from the base of the global offset
 * table to the symbol's global offset table entry") is the one of the later
 * table, and a GOT-relative offset is what code that addresses the slot as
 * disp(%ebx) needs.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "i386/i386.h"

/*
 * The mask of a value written to a 32-bit field: the address space of the
 * i386 is 32 bits, so every such value is taken modulo 2^32.
 */
#define I386_RELOC_MASK32	0xffffffffU

/*
 * The mask of a value written to a 16-bit field.
 */
#define I386_RELOC_MASK16	0xffffU

/*
 * The mask of a value written to an 8-bit field.
 */
#define I386_RELOC_MASK8	0xffU

/*
 * The size of one entry of the procedure linkage table, which a jump through
 * the global offset table and padding fill.
 */
#define I386_PLT_ENTRY_SIZE	16U

/*
 * The diagnostic for a 16-bit or 8-bit field the value does not fit; it
 * lives for the whole run and the caller only reads it.
 */
static const char i386_reloc_message_range[] = "relocation value does not fit the field";

/*
 * The diagnostic for a PLT relocation of a link that is not static, whose
 * entry the linker's dynamic interface builds.
 */
static const char i386_reloc_message_plt[] = "PLT relocation is made by the dynamic interface of the linker";

/*
 * The diagnostic for a thread-local type, which the linker handles by
 * rewriting the instructions around the field.
 */
static const char i386_reloc_message_tls[] = "thread-local relocation needs an instruction rewrite";

/*
 * The diagnostic for a type that only a dynamic linker writes into a loaded
 * image.
 */
static const char i386_reloc_message_dynamic[] = "relocation type is made only by a dynamic linker";

/*
 * The diagnostic for a type the table does not list or this arithmetic is
 * not given the inputs for.
 */
static const char i386_reloc_message_unknown[] = "relocation type is not handled";

/* The two passes of the linker's relocation part and the writing of a PLT entry. */
static int i386_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void i386_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of i386 for the linker.
 *
 * Only the relocations that need no table (the 32-, 16- and 8-bit absolute
 * and PC-relative types and the PLT type of a static link) are made, in a
 * static executable; the tables, the thread-local rewrites and the dynamic
 * outputs are refused with a diagnostic.
 *
 * Values referenced: [I386ABI] 1.0, 4.4.1 (Table 4.9: R_386_RELATIVE 8, GLOB_DAT 6, JMP_SLOT 7, 32 1,
 * TLS_TPOFF 14, TLS_DTPMOD32 35, TLS_DTPOFF32 36) and 4.4.3 (the PLT entry is 16 bytes).
 */
const struct lk_target_ops i386_lk_target_ops = {
	&zc_target_i386,
	i386_lk_scan,
	i386_lk_apply,
	I386_PLT_ENTRY_SIZE,
	i386_lk_write_plt_entry,
	8,
	6,
	7,
	1,
	14,
	35,
	36,
	0,
	0xcc
};

/* Reads a 64-bit two's complement bit pattern as a signed number. */
static int64_t i386_reloc_signed(uint64_t bits);

/* Checks a calculation against the range of a narrow field and keeps its low bits. */
static int i386_reloc_narrow(uint64_t bits, int64_t low, int64_t high, uint64_t mask, uint64_t *value, const char **message);

/*
 * Computes the value of one relocation.
 *
 * Returns 0 with the value and the size of the field it is written to (1, 2
 * or 4 bytes; 0 for R_386_NONE), or -1 with message set for a type that is
 * not handled or a value that does not fit a 16-bit or 8-bit field.  A 32-bit
 * field takes the value modulo 2^32.  The value and the field size are 0 when
 * the result is -1.
 */
int
i386_reloc_compute(
	const struct i386_reloc_input *in,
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
	case ZC_R_386_NONE:
		/* Writes nothing. */
		return 0;

	case ZC_R_386_32:
		/* S + A. */
		bits = in->S + (uint64_t)in->A;
		*field_size = 4;
		*value = bits & I386_RELOC_MASK32;
		return 0;

	case ZC_R_386_PC32:
		/* S + A - P. */
		bits = in->S + (uint64_t)in->A - in->P;
		*field_size = 4;
		*value = bits & I386_RELOC_MASK32;
		return 0;

	case ZC_R_386_GOT32:
		/* G + A - GOT: the offset of the symbol's slot from the start of the table. */
		bits = in->G + (uint64_t)in->A - in->GOT;
		*field_size = 4;
		*value = bits & I386_RELOC_MASK32;
		return 0;

	case ZC_R_386_PLT32:
		/* A static executable has no PLT, so the call goes to the symbol: S + A - P. */
		if (in->is_static) {
			bits = in->S + (uint64_t)in->A - in->P;
			*field_size = 4;
			*value = bits & I386_RELOC_MASK32;
			return 0;
		}

		/* A PLT entry is built by the dynamic interface, which this arithmetic does not know. */
		if (message != NULL)
			*message = i386_reloc_message_plt;
		return -1;

	case ZC_R_386_GOTOFF:
		/* S + A - GOT. */
		bits = in->S + (uint64_t)in->A - in->GOT;
		*field_size = 4;
		*value = bits & I386_RELOC_MASK32;
		return 0;

	case ZC_R_386_GOTPC:
		/* GOT + A - P. */
		bits = in->GOT + (uint64_t)in->A - in->P;
		*field_size = 4;
		*value = bits & I386_RELOC_MASK32;
		return 0;

	case ZC_R_386_16:
		/* S + A, as a signed or an unsigned 16-bit number. */
		bits = in->S + (uint64_t)in->A;
		error = i386_reloc_narrow(bits, -((int64_t)1 << 15), ((int64_t)1 << 16) - 1, I386_RELOC_MASK16, value, message);
		if (error != 0)
			return -1;
		*field_size = 2;
		return 0;

	case ZC_R_386_PC16:
		/* S + A - P, as a signed 16-bit number. */
		bits = in->S + (uint64_t)in->A - in->P;
		error = i386_reloc_narrow(bits, -((int64_t)1 << 15), ((int64_t)1 << 15) - 1, I386_RELOC_MASK16, value, message);
		if (error != 0)
			return -1;
		*field_size = 2;
		return 0;

	case ZC_R_386_8:
		/* S + A, as a signed or an unsigned 8-bit number. */
		bits = in->S + (uint64_t)in->A;
		error = i386_reloc_narrow(bits, -((int64_t)1 << 7), ((int64_t)1 << 8) - 1, I386_RELOC_MASK8, value, message);
		if (error != 0)
			return -1;
		*field_size = 1;
		return 0;

	case ZC_R_386_PC8:
		/* S + A - P, as a signed 8-bit number. */
		bits = in->S + (uint64_t)in->A - in->P;
		error = i386_reloc_narrow(bits, -((int64_t)1 << 7), ((int64_t)1 << 7) - 1, I386_RELOC_MASK8, value, message);
		if (error != 0)
			return -1;
		*field_size = 1;
		return 0;

	case ZC_R_386_COPY:
	case ZC_R_386_GLOB_DAT:
	case ZC_R_386_JUMP_SLOT:
	case ZC_R_386_RELATIVE:
	case ZC_R_386_TLS_TPOFF:
	case ZC_R_386_TLS_DTPMOD32:
	case ZC_R_386_TLS_DTPOFF32:
	case ZC_R_386_TLS_TPOFF32:
	case ZC_R_386_IRELATIVE:
		/* A type that only a dynamic linker writes into a loaded image. */
		if (message != NULL)
			*message = i386_reloc_message_dynamic;
		return -1;

	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_GD:
	case ZC_R_386_TLS_LDM:
	case ZC_R_386_TLS_GD_32:
	case ZC_R_386_TLS_GD_PUSH:
	case ZC_R_386_TLS_GD_CALL:
	case ZC_R_386_TLS_GD_POP:
	case ZC_R_386_TLS_LDM_32:
	case ZC_R_386_TLS_LDM_PUSH:
	case ZC_R_386_TLS_LDM_CALL:
	case ZC_R_386_TLS_LDM_POP:
	case ZC_R_386_TLS_LDO_32:
	case ZC_R_386_TLS_IE_32:
	case ZC_R_386_TLS_LE_32:
	case ZC_R_386_TLS_GOTDESC:
	case ZC_R_386_TLS_DESC_CALL:
	case ZC_R_386_TLS_DESC:
		/* A thread-local access, which the linker rewrites with the instructions around it. */
		if (message != NULL)
			*message = i386_reloc_message_tls;
		return -1;

	default:
		/* A type the table does not list, or one (R_386_SIZE32) that needs a value this arithmetic is not given. */
		if (message != NULL)
			*message = i386_reloc_message_unknown;
		return -1;
	}
}

/*
 * Reads a 64-bit two's complement bit pattern as a signed number.
 */
static int64_t
i386_reloc_signed(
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
i386_reloc_narrow(
	uint64_t bits,
	int64_t low,
	int64_t high,
	uint64_t mask,
	uint64_t *value,
	const char **message)
{
	int64_t number;

	/* Reads the calculation as a signed number. */
	number = i386_reloc_signed(bits);

	/* Refuses a number outside the field's range. */
	if (number < low || number > high) {
		if (message != NULL)
			*message = i386_reloc_message_range;
		return -1;
	}

	/* Keeps the bits the field holds. */
	*value = bits & mask;
	return 0;
}

/*
 * Checks that a relocation can be made without the tables of the linker, in a static executable.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct i386_reloc_input input;
	uint64_t value;
	unsigned field_size;
	const char *message;
	int status;

	/* Only a static executable is linked for now: a dynamic output needs relocations of its own. */
	if (ctx->options->kind != LK_OUTPUT_EXEC)
		return lk_reloc_error(ctx, site, "a dynamic i386 output is not supported");

	/* A type that needs the global offset table or a rewrite is refused by the calculation, given the static form. */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.is_static = 1;
	status = i386_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The types that read the table need its address, which this part does not have yet. */
	if (site->reloc->type == ZC_R_386_GOT32 || site->reloc->type == ZC_R_386_GOTOFF || site->reloc->type == ZC_R_386_GOTPC)
		return lk_reloc_error(ctx, site, "a global offset table relocation is not supported");

	/* Succeeded: nothing to record. */
	return 0;
}

/*
 * Computes one relocation and writes it into the output image.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct i386_reloc_input input;
	uint64_t value;
	unsigned field_size;
	const char *message;
	int status;

	/* The inputs of the calculation: the symbol, the place and the addend. */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;
	input.is_static = 1;

	/* The calculation, which refuses a value the field cannot hold. */
	status = i386_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The relocation that writes nothing is done. */
	if (field_size == 0)
		return 0;

	/* The field must lie inside the section it belongs to. */
	if (site->reloc->offset + field_size > lk_section_size(site->section))
		return lk_reloc_error(ctx, site, "the %u-byte field extends past the end of the section", field_size);

	/* Stores the low bytes, least significant first. */
	zc_put_le(site->bytes, value, field_size);

	/* Succeeded. */
	return 0;
}

/*
 * Writes one entry of the procedure linkage table.
 */
static void
i386_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}
