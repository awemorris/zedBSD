/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocation arithmetic of the 32-bit PowerPC linker: the value of one
 * relocation and the shape of the field it is written to, from the symbol,
 * the place, the start of the global offset table and the addend.  The
 * linker's core, which finds the symbol and writes the field with
 * ppc_field_put, is not involved, so the arithmetic is built and tested
 * alone.  The table of the linker (p32_lk_target_ops) is the one part that
 * is not pure: it connects the arithmetic to the linker's core, which finds
 * the symbols and the place of each relocation.
 *
 * Values referenced: [PPC32ABI] 1.0, 4.13.4 "Relocation Notations" (S, A, P,
 * G, and #lo, #hi and #ha, with "+" and "-" taken as 32-bit modulus
 * arithmetic), 4.13.5 "Relocation Types Table" (Table 4-9: the type numbers,
 * the field and the expression of each type) and 4.13.6 "Relocation
 * Descriptions" (R_PPC_GOT16*, R_PPC_REL16*, R_PPC_PLTREL24).
 *
 * The rules that go with Table 4-9 are applied here: a type whose field
 * carries an asterisk fails when the value does not fit, a name containing 16
 * (a signed 16-bit number: the upper 17 bits of the value are all the same),
 * a name containing 24 or 14 (a signed branch displacement of 26 or 16 bits
 * whose low 2 bits are zero).  The value of a branch type is the byte
 * distance S + A - P before the shift by 2 that the table writes, which is
 * what ppc_field_put takes for the LOW24 and LOW14 fields.  The halves #lo,
 * #hi and #ha are computed on the 32-bit value and are never out of range.
 *
 * The types of the thread-local storage ABI (Table 4-36) are not computed.
 * Their expressions are written with tprel, dtprel, dtpmod, tlsgd and tlsld,
 * which need the thread pointer's offset in the TLS block, the module index
 * and the GOT entries of the TLS accesses; the inputs here do not carry them,
 * and the code that uses the relocations is rewritten by the linker
 * (the link editor optimizations of [PPC32ABI] 4.15.4).
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "ppc/ppc.h"

/*
 * The size of one entry of the procedure linkage table: the three
 * instructions of a call stub (load the slot, move it to the count register,
 * branch) and a padding word.
 */
#define P32_PLT_ENTRY_SIZE	16U

/*
 * The bias of the offsets in a thread-local block: the one the tree's
 * run-time linker uses for the dynamic thread vector.
 */
#define P32_TLS_DTV_BIAS	0x8000

/*
 * Which 16-bit result of a 32-bit value a half16 relocation writes.
 */
enum p32_half {
	P32_HALF_SIGNED,	/* the value itself, which must fit a signed 16-bit number */
	P32_HALF_LO,		/* #lo(x) */
	P32_HALF_HI,		/* #hi(x) */
	P32_HALF_HA		/* #ha(x) */
};

/*
 * The diagnostic for a half16 field whose value does not fit; it lives for
 * the whole run and the caller only reads it.
 */
static const char p32_reloc_message_range[] = "relocation value does not fit the field";

/*
 * The diagnostic for a branch distance that is not a multiple of 4.
 */
static const char p32_reloc_message_align[] = "branch distance is not a multiple of 4";

/*
 * The diagnostic for a branch whose target is too far.
 */
static const char p32_reloc_message_reach[] = "branch distance out of range";

/*
 * The diagnostic for a PLT relocation of a link that is not static, whose
 * entry the linker's dynamic interface builds.
 */
static const char p32_reloc_message_plt[] = "PLT relocation is made by the dynamic interface of the linker";

/*
 * The diagnostic for a thread-local type, whose value needs inputs this
 * arithmetic is not given.
 */
static const char p32_reloc_message_tls[] = "thread-local relocation is not computed here";

/*
 * The diagnostic for a type that only a dynamic linker writes into a loaded
 * image.
 */
static const char p32_reloc_message_dynamic[] = "relocation type is made only by a dynamic linker";

/*
 * The diagnostic for a type the table does not list or this arithmetic does
 * not handle.
 */
static const char p32_reloc_message_unknown[] = "relocation type is not handled";

/* Reads a 32-bit two's complement pattern as a signed number. */
static int32_t p32_reloc_signed(uint32_t bits);

/* Turns a 32-bit calculation into the value of a half16 field. */
static int p32_reloc_half(enum p32_half form, uint32_t bits, uint64_t *value, const char **message);

/* Turns a 32-bit byte distance into the value of a branch field. */
static int p32_reloc_branch(uint32_t bits, int32_t low, int32_t high, uint64_t *value, const char **message);

/* Records the reason of a refusal when the caller wants one. */
static int p32_reloc_refuse(const char *reason, const char **message);

static int p32_lk_needs_table(uint32_t type);
static int p32_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p32_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void p32_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of the 32-bit PowerPC linker.
 *
 * Only the relocations that need no table are made, in a static executable:
 * the absolute, the PC-relative and the half-word types.  The types that
 * read the global offset table, the thread-local rewrites and the dynamic
 * outputs are refused with a diagnostic.
 *
 * Values referenced: [PPC32ABI] 1.0, 4.13.5 (Table 4-9: R_PPC_ADDR32 1, GLOB_DAT 20, JMP_SLOT 21,
 * RELATIVE 22; Table 4-36: DTPMOD32 68, TPREL32 73, DTPREL32 78); the thread vector bias 0x8000
 * is the one the tree's run-time linker uses (src/rtld/rtld.c).  The padding of an executable
 * section is the zero word, which is an illegal instruction.
 */
const struct lk_target_ops p32_lk_target_ops = {
	&zc_target_ppc32,
	p32_lk_scan,
	p32_lk_apply,
	P32_PLT_ENTRY_SIZE,
	p32_lk_write_plt_entry,
	ZC_R_PPC_RELATIVE,
	ZC_R_PPC_GLOB_DAT,
	ZC_R_PPC_JMP_SLOT,
	ZC_R_PPC_ADDR32,
	ZC_R_PPC_TPREL32,
	ZC_R_PPC_DTPMOD32,
	ZC_R_PPC_DTPREL32,
	P32_TLS_DTV_BIAS,
	0
};

/*
 * Computes the value of one 32-bit relocation.
 *
 * Returns 0 with the value and the shape of the field it is written to
 * (PPC_FIELD_NONE and 0 for R_PPC_NONE), or -1 with message set for a type
 * that is not handled or a value that does not fit its field.  The value and
 * the field are 0 and PPC_FIELD_NONE when the result is -1.  The value of a
 * branch is the byte distance before the shift by 2, as ppc_field_put takes
 * it.  message may be NULL.
 */
int
p32_reloc_compute(
	const struct ppc_reloc_input *in,
	uint64_t *value,
	enum ppc_field *field,
	const char **message)
{
	uint32_t bits;
	int error;

	/* Starts from an empty answer, so every refusal leaves it the same. */
	*value = 0;
	*field = PPC_FIELD_NONE;
	if (message != NULL)
		*message = NULL;

	/* Computes the type's calculation as a 32-bit pattern, the way each row of the table says. */
	switch (in->type) {
	case ZC_R_PPC_NONE:
		/* Writes nothing. */
		return 0;

	case ZC_R_PPC_ADDR32:
		/* Word32, S + A. */
		bits = (uint32_t)(in->S + (uint64_t)in->A);
		*value = bits;
		*field = PPC_FIELD_WORD32;
		return 0;

	case ZC_R_PPC_ADDR16:
		/* Half16*, S + A: it must fit a signed 16-bit number. */
		bits = (uint32_t)(in->S + (uint64_t)in->A);
		error = p32_reloc_half(P32_HALF_SIGNED, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_ADDR16_LO:
		/* Half16, #lo(S + A). */
		bits = (uint32_t)(in->S + (uint64_t)in->A);
		error = p32_reloc_half(P32_HALF_LO, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_ADDR16_HI:
		/* Half16, #hi(S + A). */
		bits = (uint32_t)(in->S + (uint64_t)in->A);
		error = p32_reloc_half(P32_HALF_HI, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_ADDR16_HA:
		/* Half16, #ha(S + A). */
		bits = (uint32_t)(in->S + (uint64_t)in->A);
		error = p32_reloc_half(P32_HALF_HA, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_REL24:
		/* Low24*, (S + A - P) >> 2: the value is the distance before the shift. */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_branch(bits, -33554432, 33554428, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_LOW24;
		return 0;

	case ZC_R_PPC_PLTREL24:
		/* A static executable has no PLT, so the call goes to the symbol: (S + A - P) >> 2, like R_PPC_REL24. */
		if (!in->is_static)
			return p32_reloc_refuse(p32_reloc_message_plt, message);
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_branch(bits, -33554432, 33554428, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_LOW24;
		return 0;

	case ZC_R_PPC_REL14:
		/* Low14*, (S + A - P) >> 2: the value is the distance before the shift. */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_branch(bits, -32768, 32764, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_LOW14;
		return 0;

	case ZC_R_PPC_REL32:
		/* Word32, S + A - P. */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		*value = bits;
		*field = PPC_FIELD_WORD32;
		return 0;

	case ZC_R_PPC_GOT16:
		/* Half16*, G: the offset of the symbol's slot from _GLOBAL_OFFSET_TABLE_, which is G - GOT as G is the slot's address. */
		bits = (uint32_t)(in->G - in->GOT);
		error = p32_reloc_half(P32_HALF_SIGNED, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_GOT16_LO:
		/* Half16, #lo(G). */
		bits = (uint32_t)(in->G - in->GOT);
		error = p32_reloc_half(P32_HALF_LO, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_GOT16_HI:
		/* Half16, #hi(G). */
		bits = (uint32_t)(in->G - in->GOT);
		error = p32_reloc_half(P32_HALF_HI, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_GOT16_HA:
		/* Half16, #ha(G). */
		bits = (uint32_t)(in->G - in->GOT);
		error = p32_reloc_half(P32_HALF_HA, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_REL16:
		/* Half16*, S + A - P: it must fit a signed 16-bit number. */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_half(P32_HALF_SIGNED, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_REL16_LO:
		/* Half16, #lo(S + A - P). */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_half(P32_HALF_LO, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_REL16_HI:
		/* Half16, #hi(S + A - P). */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_half(P32_HALF_HI, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_REL16_HA:
		/* Half16, #ha(S + A - P). */
		bits = (uint32_t)(in->S + (uint64_t)in->A - in->P);
		error = p32_reloc_half(P32_HALF_HA, bits, value, message);
		if (error != 0)
			return -1;
		*field = PPC_FIELD_HALF16;
		return 0;

	case ZC_R_PPC_COPY:
	case ZC_R_PPC_GLOB_DAT:
	case ZC_R_PPC_JMP_SLOT:
	case ZC_R_PPC_RELATIVE:
	case ZC_R_PPC_DTPMOD32:
		/* A type that only a dynamic linker writes into a loaded image. */
		return p32_reloc_refuse(p32_reloc_message_dynamic, message);

	case ZC_R_PPC_TLS:
	case ZC_R_PPC_TPREL16:
	case ZC_R_PPC_TPREL16_LO:
	case ZC_R_PPC_TPREL16_HI:
	case ZC_R_PPC_TPREL16_HA:
	case ZC_R_PPC_TPREL32:
	case ZC_R_PPC_DTPREL16:
	case ZC_R_PPC_DTPREL16_LO:
	case ZC_R_PPC_DTPREL16_HI:
	case ZC_R_PPC_DTPREL16_HA:
	case ZC_R_PPC_DTPREL32:
	case ZC_R_PPC_GOT_TLSGD16:
	case ZC_R_PPC_GOT_TLSGD16_LO:
	case ZC_R_PPC_GOT_TLSGD16_HI:
	case ZC_R_PPC_GOT_TLSGD16_HA:
	case ZC_R_PPC_GOT_TLSLD16:
	case ZC_R_PPC_GOT_TLSLD16_LO:
	case ZC_R_PPC_GOT_TLSLD16_HI:
	case ZC_R_PPC_GOT_TLSLD16_HA:
	case ZC_R_PPC_GOT_TPREL16:
	case ZC_R_PPC_GOT_TPREL16_LO:
	case ZC_R_PPC_GOT_TPREL16_HI:
	case ZC_R_PPC_GOT_TPREL16_HA:
	case ZC_R_PPC_TLSGD:
	case ZC_R_PPC_TLSLD:
		/* A thread-local access: the linker rewrites the code around it, and its value needs inputs this arithmetic is not given. */
		return p32_reloc_refuse(p32_reloc_message_tls, message);

	default:
		/* A type the table does not list, or one (such as the absolute branches) whose field is not a plain number. */
		return p32_reloc_refuse(p32_reloc_message_unknown, message);
	}
}

/*
 * Reads a 32-bit two's complement pattern as a signed number.
 */
static int32_t
p32_reloc_signed(
	uint32_t bits)
{
	/* A pattern with the top bit set stands for a negative number, whose magnitude is the complement plus one. */
	if ((bits >> 31) != 0)
		return -(int32_t)(~bits) - 1;

	return (int32_t)bits;
}

/*
 * Turns a 32-bit calculation into the value of a half16 field.
 *
 * A signed form must lie in -32768..32767 (the upper 17 bits all the same)
 * and is passed on as a signed number.  #lo is bits 0..15, #hi is bits
 * 16..31, #ha is #hi plus one when bit 15 is set, modulo 2^16.  Returns 0, or
 * -1 with message set.
 */
static int
p32_reloc_half(
	enum p32_half form,
	uint32_t bits,
	uint64_t *value,
	const char **message)
{
	int32_t number;
	uint32_t half;

	/* Takes a signed form whole, refusing a number a signed 16-bit field cannot hold. */
	if (form == P32_HALF_SIGNED) {
		number = p32_reloc_signed(bits);
		if (number < -32768 || number > 32767) {
			if (message != NULL)
				*message = p32_reloc_message_range;
			return -1;
		}

		*value = (uint64_t)(int64_t)number;
		return 0;
	}

	/* Takes the low half. */
	if (form == P32_HALF_LO) {
		*value = (uint64_t)ppc_lo(bits);
		return 0;
	}

	/* Takes the high half, which the 32-bit value cannot make larger than 16 bits. */
	if (form == P32_HALF_HI) {
		half = (uint32_t)ppc_hi(bits) & 0xFFFFU;
		*value = half;
		return 0;
	}

	/* Takes the high half adjusted for the sign of the low half, wrapping like the 16-bit field. */
	half = (uint32_t)ppc_ha(bits) & 0xFFFFU;
	*value = half;
	return 0;
}

/*
 * Turns a 32-bit byte distance into the value of a branch field.
 *
 * The distance is read as a signed number, which must be a multiple of 4 and
 * lie in [low, high].  The value is the distance itself, before the shift.
 * Returns 0, or -1 with message set.
 */
static int
p32_reloc_branch(
	uint32_t bits,
	int32_t low,
	int32_t high,
	uint64_t *value,
	const char **message)
{
	int32_t distance;

	/* Reads the calculation as a signed distance. */
	distance = p32_reloc_signed(bits);

	/* Refuses a distance the instruction cannot count in words. */
	if ((bits & 3U) != 0) {
		if (message != NULL)
			*message = p32_reloc_message_align;
		return -1;
	}

	/* Refuses a target outside the reach of the field. */
	if (distance < low || distance > high) {
		if (message != NULL)
			*message = p32_reloc_message_reach;
		return -1;
	}

	*value = (uint64_t)(int64_t)distance;
	return 0;
}

/*
 * Records the reason of a refusal when the caller wants one.
 *
 * Returns -1.
 */
static int
p32_reloc_refuse(
	const char *reason,
	const char **message)
{
	/* Hands the reason to the caller, which may not want it. */
	if (message != NULL)
		*message = reason;

	return -1;
}

/*
 * Tells whether a relocation type reads the global offset table.
 */
static int
p32_lk_needs_table(
	uint32_t type)
{
	/* The four forms of R_PPC_GOT16. */
	return type == ZC_R_PPC_GOT16 || type == ZC_R_PPC_GOT16_LO || type == ZC_R_PPC_GOT16_HI || type == ZC_R_PPC_GOT16_HA;
}

/*
 * Checks that a relocation can be made without the tables of the linker, in a static executable.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int status;

	/* Only a static executable is linked for now: a dynamic output needs relocations of its own. */
	if (ctx->options->kind != LK_OUTPUT_EXEC)
		return lk_reloc_error(ctx, site, "a dynamic ppc32 output is not supported");

	/* The types that read the table need its address, which this part does not have yet. */
	if (p32_lk_needs_table(site->reloc->type))
		return lk_reloc_error(ctx, site, "a global offset table relocation is not supported");

	/* A type the calculation refuses for any value (a thread-local type, a dynamic-only type, an unknown type). */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.is_static = 1;
	status = p32_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Succeeded: nothing to record. */
	return 0;
}

/*
 * Computes one relocation and writes it into the output image.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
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
	status = p32_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The relocation that writes nothing is done. */
	if (field == PPC_FIELD_NONE)
		return 0;

	/* The field must lie inside the section it belongs to: a halfword is two bytes, every other field of this part four. */
	field_size = 4;
	if (field == PPC_FIELD_HALF16 || field == PPC_FIELD_HALF16DS)
		field_size = 2;
	if (site->reloc->offset + field_size > lk_section_size(site->section))
		return lk_reloc_error(ctx, site, "the %u-byte field extends past the end of the section", field_size);

	/* Stores the field, big endian. */
	status = ppc_field_put(site->bytes, field, value, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Succeeded. */
	return 0;
}

/*
 * Writes one entry of the procedure linkage table.
 */
static void
p32_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}
