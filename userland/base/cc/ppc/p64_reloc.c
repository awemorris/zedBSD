/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocation arithmetic of the 64-bit PowerPC (ELF V2) linker: the value
 * of one relocation and the shape of the field it is written to, from the
 * symbol, the place, the TOC base, the symbol's GOT slot and the addend.  The
 * linker's core, which finds the symbol and writes the field with
 * ppc_field_put, is not involved, so the arithmetic is built and tested
 * alone.  The table of the linker (p64_lk_target_ops) is the one part that
 * is not pure: it connects the arithmetic to the linker's core, which finds
 * the symbols and the place of each relocation.
 *
 * Values referenced: [ELFV2] 1.5, 3.5.2 "Relocation Notations" (S, A, P, G,
 * .TOC., "+" and "-" as 64-bit modulus arithmetic, ">>" as an arithmetic
 * shift, and #lo, #hi, #ha, #higher, #highera, #highest and #highesta),
 * 3.5.3 "Relocation Types Table" (Table 3.2: the type numbers, the field and
 * the expression of each type, and the rules that follow the table), 3.5.4
 * "Relocation Descriptions" and 3.4.1 (the local entry point offset the
 * caller reads from st_other).
 *
 * The rules that go with Table 3.2 are applied here.  A type whose field
 * carries an asterisk fails when the value does not fit: a name containing
 * 16 needs the value before the shift (or the result of #hi and #ha, which
 * are signed shifts) to lie in -32768..32767, a name containing 24 or 14 a
 * multiple of 4 within the reach of the field.  The half16ds types write
 * their value unshifted (the two low bits belong to the opcode), so their
 * value is a multiple of 4.  The value of a branch is the byte distance
 * before the shift by 2 that the table writes, which is what ppc_field_put
 * takes for the LOW24 and LOW14 fields.  #lo and the #higher family never
 * fail.
 *
 * Three points are decided outside the table.  R_PPC64_REL24 goes to the
 * local entry point of its symbol, so the symbol's local entry offset is
 * added to S (the caller gives 0 for a symbol that has none).  R_PPC64_TOC
 * adds the addend to the TOC base, as the GNU and LLVM linkers do (the table
 * lists only .TOC., which is the same for the addend 0 every producer
 * writes).  The types of the GOT family take G as the address of the slot of
 * the symbol and the addend together, so they are G - .TOC. with no addend,
 * as the table has them.
 *
 * The types of the thread-local storage ABI are not computed: their
 * expressions need the thread pointer's offset in the TLS block, the module
 * index and the GOT entries of the accesses, which the inputs do not carry,
 * and the linker rewrites the code around the accesses.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "ppc/ppc.h"

/*
 * The size of one entry of the procedure linkage table: the five
 * instructions of a call stub (save r2, address of the slot, load it, move
 * it to the count register, branch) and a padding word.
 */
#define P64_PLT_ENTRY_SIZE	24U

/*
 * The bias of the offsets in a thread-local block: the one the tree's
 * run-time linker uses for the dynamic thread vector.
 */
#define P64_TLS_DTV_BIAS	0x8000

/*
 * How the calculation of a type becomes the value of its field.
 */
enum p64_form {
	P64_FORM_NONE,		/* writes nothing */
	P64_FORM_SIGNED,	/* half16*: the value, which must fit a signed 16-bit number */
	P64_FORM_LO,		/* half16: #lo */
	P64_FORM_HI,		/* half16*: #hi, a signed 16-bit number */
	P64_FORM_HA,		/* half16*: #ha, a signed 16-bit number */
	P64_FORM_HIGHER,	/* half16: #higher */
	P64_FORM_HIGHERA,	/* half16: #highera */
	P64_FORM_HIGHEST,	/* half16: #highest */
	P64_FORM_HIGHESTA,	/* half16: #highesta */
	P64_FORM_DS,		/* half16ds*: the value, a signed 16-bit multiple of 4 */
	P64_FORM_LO_DS,		/* half16ds: #lo, a multiple of 4 */
	P64_FORM_WORD32_ANY,	/* word32*: fits 32 bits signed or unsigned */
	P64_FORM_WORD32_SIGNED,	/* word32*: fits 32 bits signed */
	P64_FORM_DWORD64,	/* doubleword64: the value */
	P64_FORM_LOW24,		/* low24*: a distance of a b or bl */
	P64_FORM_LOW14		/* low14*: a distance of a bc */
};

/*
 * The diagnostic for a half16 or word32 field whose value does not fit; it
 * lives for the whole run and the caller only reads it.
 */
static const char p64_reloc_message_range[] = "relocation value does not fit the field";

/*
 * The diagnostic for a halfword with the DS form whose value is not a
 * multiple of 4.
 */
static const char p64_reloc_message_ds[] = "relocation value is not a multiple of 4";

/*
 * The diagnostic for a branch distance that is not a multiple of 4.
 */
static const char p64_reloc_message_align[] = "branch distance is not a multiple of 4";

/*
 * The diagnostic for a branch whose target is too far.
 */
static const char p64_reloc_message_reach[] = "branch distance out of range";

/*
 * The diagnostic for a thread-local type, whose value needs inputs this
 * arithmetic is not given.
 */
static const char p64_reloc_message_tls[] = "thread-local relocation is not computed here";

/*
 * The diagnostic for a type that only a dynamic linker writes into a loaded
 * image.
 */
static const char p64_reloc_message_dynamic[] = "relocation type is made only by a dynamic linker";

/*
 * The diagnostic for a type the table does not list or this arithmetic does
 * not handle.
 */
static const char p64_reloc_message_unknown[] = "relocation type is not handled";

/* Turns a 64-bit calculation into the value of a field, by the form of the type. */
static int p64_reloc_finish(enum p64_form form, uint64_t bits, uint64_t *value, const char **message);

/* Checks that a signed number fits a signed 16-bit field and stores it. */
static int p64_reloc_signed16(int64_t number, uint64_t *value, const char **message);

/* Records the reason of a refusal when the caller wants one. */
static int p64_reloc_refuse(const char *reason, const char **message);

static int p64_lk_needs_table(uint32_t type);
static int p64_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p64_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void p64_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of the 64-bit PowerPC linker.
 *
 * Only the relocations that need neither the TOC base nor the global offset
 * table are made, in a static executable: the absolute, the PC-relative and
 * the half-word types.  The types that read the TOC or the table, the
 * thread-local rewrites and the dynamic outputs are refused with a
 * diagnostic.  A branch goes to the global entry of its symbol until the
 * linker core passes the local entry offset on.
 *
 * Values referenced: [ELFV2] 1.5, 3.5.3 (Table 3.2: R_PPC64_ADDR64 38, GLOB_DAT 20, JMP_SLOT 21,
 * RELATIVE 22, DTPMOD64 68, TPREL64 73, DTPREL64 78); the thread vector bias 0x8000 is the one
 * the tree's run-time linker uses (src/rtld/rtld.c).  The padding of an executable section is
 * the zero word, which is an illegal instruction.
 */
const struct lk_target_ops p64_lk_target_ops = {
	&zc_target_ppc64,
	p64_lk_scan,
	p64_lk_apply,
	P64_PLT_ENTRY_SIZE,
	p64_lk_write_plt_entry,
	ZC_R_PPC64_RELATIVE,
	ZC_R_PPC64_GLOB_DAT,
	ZC_R_PPC64_JMP_SLOT,
	ZC_R_PPC64_ADDR64,
	ZC_R_PPC64_TPREL64,
	ZC_R_PPC64_DTPMOD64,
	ZC_R_PPC64_DTPREL64,
	P64_TLS_DTV_BIAS,
	0
};

/*
 * Computes the value of one 64-bit relocation.
 *
 * Returns 0 with the value and the shape of the field it is written to
 * (PPC_FIELD_NONE and 0 for R_PPC64_NONE), or -1 with message set for a type
 * that is not handled or a value that does not fit its field.  The value and
 * the field are 0 and PPC_FIELD_NONE when the result is -1.  The value of a
 * branch is the byte distance before the shift by 2, and that of a half16ds
 * type is not shifted, as ppc_field_put takes them.  message may be NULL.
 */
int
p64_reloc_compute(
	const struct ppc_reloc_input *in,
	uint64_t *value,
	enum ppc_field *field,
	const char **message)
{
	enum p64_form form;
	enum ppc_field shape;
	uint64_t bits;
	int error;

	/* Starts from an empty answer, so every refusal leaves it the same. */
	*value = 0;
	*field = PPC_FIELD_NONE;
	if (message != NULL)
		*message = NULL;

	/* Finds the calculation, the form and the field of the type, the way each row of the table says. */
	bits = 0;
	shape = PPC_FIELD_HALF16;
	switch (in->type) {
	case ZC_R_PPC64_NONE:
		/* Writes nothing. */
		return 0;

	case ZC_R_PPC64_ADDR64:
		/* Doubleword64, S + A. */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_DWORD64;
		shape = PPC_FIELD_DWORD64;
		break;

	case ZC_R_PPC64_ADDR32:
		/* Word32*, S + A. */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_WORD32_ANY;
		shape = PPC_FIELD_WORD32;
		break;

	case ZC_R_PPC64_REL24:
		/* Low24*, (S + A - P) >> 2, to the local entry point of a symbol that has one. */
		bits = in->S + (uint64_t)in->local_entry_offset + (uint64_t)in->A - in->P;
		form = P64_FORM_LOW24;
		shape = PPC_FIELD_LOW24;
		break;

	case ZC_R_PPC64_REL14:
		/* Low14*, (S + A - P) >> 2. */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_LOW14;
		shape = PPC_FIELD_LOW14;
		break;

	case ZC_R_PPC64_REL32:
		/* Word32*, S + A - P. */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_WORD32_SIGNED;
		shape = PPC_FIELD_WORD32;
		break;

	case ZC_R_PPC64_REL64:
		/* Doubleword64, S + A - P. */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_DWORD64;
		shape = PPC_FIELD_DWORD64;
		break;

	case ZC_R_PPC64_TOC:
		/* Doubleword64, .TOC.; the addend is added as the GNU and LLVM linkers do. */
		bits = in->TOC + (uint64_t)in->A;
		form = P64_FORM_DWORD64;
		shape = PPC_FIELD_DWORD64;
		break;

	case ZC_R_PPC64_ADDR16_LO:
		/* Half16, #lo(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_LO;
		break;

	case ZC_R_PPC64_ADDR16_HI:
		/* Half16*, #hi(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HI;
		break;

	case ZC_R_PPC64_ADDR16_HA:
		/* Half16*, #ha(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HA;
		break;

	case ZC_R_PPC64_ADDR16_HIGHER:
		/* Half16, #higher(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HIGHER;
		break;

	case ZC_R_PPC64_ADDR16_HIGHERA:
		/* Half16, #highera(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HIGHERA;
		break;

	case ZC_R_PPC64_ADDR16_HIGHEST:
		/* Half16, #highest(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HIGHEST;
		break;

	case ZC_R_PPC64_ADDR16_HIGHESTA:
		/* Half16, #highesta(S + A). */
		bits = in->S + (uint64_t)in->A;
		form = P64_FORM_HIGHESTA;
		break;

	case ZC_R_PPC64_TOC16:
		/* Half16*, S + A - .TOC. */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_SIGNED;
		break;

	case ZC_R_PPC64_TOC16_LO:
		/* Half16, #lo(S + A - .TOC.). */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_LO;
		break;

	case ZC_R_PPC64_TOC16_HI:
		/* Half16*, #hi(S + A - .TOC.). */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_HI;
		break;

	case ZC_R_PPC64_TOC16_HA:
		/* Half16*, #ha(S + A - .TOC.). */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_HA;
		break;

	case ZC_R_PPC64_TOC16_DS:
		/* Half16ds*, (S + A - .TOC.) >> 2, written unshifted. */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_DS;
		shape = PPC_FIELD_HALF16DS;
		break;

	case ZC_R_PPC64_TOC16_LO_DS:
		/* Half16ds, #lo(S + A - .TOC.) >> 2, written unshifted. */
		bits = in->S + (uint64_t)in->A - in->TOC;
		form = P64_FORM_LO_DS;
		shape = PPC_FIELD_HALF16DS;
		break;

	case ZC_R_PPC64_GOT16:
		/* Half16*, G - .TOC.: G is the slot of the symbol and the addend together. */
		bits = in->G - in->TOC;
		form = P64_FORM_SIGNED;
		break;

	case ZC_R_PPC64_GOT16_LO:
		/* Half16, #lo(G - .TOC.). */
		bits = in->G - in->TOC;
		form = P64_FORM_LO;
		break;

	case ZC_R_PPC64_GOT16_HI:
		/* Half16*, #hi(G - .TOC.). */
		bits = in->G - in->TOC;
		form = P64_FORM_HI;
		break;

	case ZC_R_PPC64_GOT16_HA:
		/* Half16*, #ha(G - .TOC.). */
		bits = in->G - in->TOC;
		form = P64_FORM_HA;
		break;

	case ZC_R_PPC64_GOT16_DS:
		/* Half16ds*, (G - .TOC.) >> 2, written unshifted. */
		bits = in->G - in->TOC;
		form = P64_FORM_DS;
		shape = PPC_FIELD_HALF16DS;
		break;

	case ZC_R_PPC64_GOT16_LO_DS:
		/* Half16ds, #lo(G - .TOC.) >> 2, written unshifted. */
		bits = in->G - in->TOC;
		form = P64_FORM_LO_DS;
		shape = PPC_FIELD_HALF16DS;
		break;

	case ZC_R_PPC64_REL16:
		/* Half16*, S + A - P. */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_SIGNED;
		break;

	case ZC_R_PPC64_REL16_LO:
		/* Half16, #lo(S + A - P). */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_LO;
		break;

	case ZC_R_PPC64_REL16_HI:
		/* Half16*, #hi(S + A - P). */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_HI;
		break;

	case ZC_R_PPC64_REL16_HA:
		/* Half16*, #ha(S + A - P). */
		bits = in->S + (uint64_t)in->A - in->P;
		form = P64_FORM_HA;
		break;

	case ZC_R_PPC64_COPY:
	case ZC_R_PPC64_GLOB_DAT:
	case ZC_R_PPC64_JMP_SLOT:
	case ZC_R_PPC64_RELATIVE:
	case ZC_R_PPC64_IRELATIVE:
		/* A type that only a dynamic linker writes into a loaded image. */
		return p64_reloc_refuse(p64_reloc_message_dynamic, message);

	default:
		/* A thread-local access: the linker rewrites the code around it, and its value needs inputs this arithmetic is not given. */
		if ((in->type >= ZC_R_PPC64_TLS && in->type <= ZC_R_PPC64_TLSLD)
		    || (in->type >= ZC_R_PPC64_TPREL16_HIGH && in->type <= ZC_R_PPC64_DTPREL16_HIGHA))
			return p64_reloc_refuse(p64_reloc_message_tls, message);

		/* A type the table does not list, or one this arithmetic does not handle. */
		return p64_reloc_refuse(p64_reloc_message_unknown, message);
	}

	/* Turns the calculation into the value of the field. */
	error = p64_reloc_finish(form, bits, value, message);
	if (error != 0)
		return -1;

	*field = shape;
	return 0;
}

/*
 * Turns a 64-bit calculation into the value of a field.
 *
 * The signed forms must lie in their field's range and are passed on as signed
 * numbers; #lo is bits 0..15; #hi and #ha are the arithmetic shifts of the
 * ABI (#ha adds 0x8000 first) and must fit a signed 16-bit number; the
 * #higher family is unsigned and never out of range.  A half16ds form must
 * be a multiple of 4.  A branch distance must be a multiple of 4 within
 * -2^25..2^25-4 (24) or -2^15..2^15-4 (14).  Returns 0, or -1 with message
 * set.
 */
static int
p64_reloc_finish(
	enum p64_form form,
	uint64_t bits,
	uint64_t *value,
	const char **message)
{
	int64_t number;
	int64_t reach;

	/* Reads the calculation as a signed number, the way every range below is stated. */
	number = (int64_t)bits;

	switch (form) {
	case P64_FORM_SIGNED:
		/* The value itself, a signed 16-bit number. */
		return p64_reloc_signed16(number, value, message);

	case P64_FORM_LO:
		/* Bits 0..15. */
		*value = (uint64_t)ppc_lo(bits);
		return 0;

	case P64_FORM_HI:
		/* The arithmetic shift right by 16. */
		return p64_reloc_signed16(ppc_hi(bits), value, message);

	case P64_FORM_HA:
		/* The arithmetic shift right by 16 of the value plus 0x8000. */
		return p64_reloc_signed16(ppc_ha(bits), value, message);

	case P64_FORM_HIGHER:
		/* Bits 32..47. */
		*value = ppc_higher(bits);
		return 0;

	case P64_FORM_HIGHERA:
		/* Bits 32..47 of the value plus 0x8000. */
		*value = ppc_highera(bits);
		return 0;

	case P64_FORM_HIGHEST:
		/* Bits 48..63. */
		*value = ppc_highest(bits);
		return 0;

	case P64_FORM_HIGHESTA:
		/* Bits 48..63 of the value plus 0x8000. */
		*value = ppc_highesta(bits);
		return 0;

	case P64_FORM_DS:
		/* The low two bits are the opcode's, so the value must leave them zero. */
		if ((bits & 3U) != 0) {
			if (message != NULL)
				*message = p64_reloc_message_ds;
			return -1;
		}
		return p64_reloc_signed16(number, value, message);

	case P64_FORM_LO_DS:
		/* The low half has its low two bits zero or the field cannot hold it. */
		if ((bits & 3U) != 0) {
			if (message != NULL)
				*message = p64_reloc_message_ds;
			return -1;
		}
		*value = (uint64_t)ppc_lo(bits);
		return 0;

	case P64_FORM_WORD32_ANY:
		/* An address may be read as an unsigned or as a signed 32-bit number. */
		if (number < -2147483647 - 1 || number > 4294967295) {
			if (message != NULL)
				*message = p64_reloc_message_range;
			return -1;
		}
		*value = bits;
		return 0;

	case P64_FORM_WORD32_SIGNED:
		/* A distance is a signed number. */
		if (number < -2147483647 - 1 || number > 2147483647) {
			if (message != NULL)
				*message = p64_reloc_message_range;
			return -1;
		}
		*value = bits;
		return 0;

	case P64_FORM_DWORD64:
		/* Any 64-bit pattern. */
		*value = bits;
		return 0;

	case P64_FORM_LOW24:
	case P64_FORM_LOW14:
		/* Refuses a distance the instruction cannot count in words. */
		if ((bits & 3U) != 0) {
			if (message != NULL)
				*message = p64_reloc_message_align;
			return -1;
		}

		/* Refuses a target outside the reach of the field: 26 bits for the LI field, 16 for the BD field. */
		if (form == P64_FORM_LOW24)
			reach = 33554432;
		else
			reach = 32768;
		if (number < -reach || number > reach - 4) {
			if (message != NULL)
				*message = p64_reloc_message_reach;
			return -1;
		}
		*value = bits;
		return 0;

	default:
		break;
	}

	/* A form of no field has no value; the callers never reach it. */
	return p64_reloc_refuse(p64_reloc_message_unknown, message);
}

/*
 * Checks that a signed number fits a signed 16-bit field and stores it.
 *
 * Returns 0, or -1 with message set.
 */
static int
p64_reloc_signed16(
	int64_t number,
	uint64_t *value,
	const char **message)
{
	/* Refuses a number a signed 16-bit field cannot hold. */
	if (number < -32768 || number > 32767) {
		if (message != NULL)
			*message = p64_reloc_message_range;
		return -1;
	}

	*value = (uint64_t)number;
	return 0;
}

/*
 * Records the reason of a refusal when the caller wants one.
 *
 * Returns -1.
 */
static int
p64_reloc_refuse(
	const char *reason,
	const char **message)
{
	/* Hands the reason to the caller, which may not want it. */
	if (message != NULL)
		*message = reason;

	return -1;
}

/*
 * Tells whether a relocation type reads the TOC base or the global offset table.
 */
static int
p64_lk_needs_table(
	uint32_t type)
{
	/* The TOC itself, the TOC-relative halves and the halves of the global offset table. */
	switch (type) {
	case ZC_R_PPC64_TOC:
	case ZC_R_PPC64_TOC16:
	case ZC_R_PPC64_TOC16_LO:
	case ZC_R_PPC64_TOC16_HI:
	case ZC_R_PPC64_TOC16_HA:
	case ZC_R_PPC64_TOC16_DS:
	case ZC_R_PPC64_TOC16_LO_DS:
	case ZC_R_PPC64_GOT16:
	case ZC_R_PPC64_GOT16_LO:
	case ZC_R_PPC64_GOT16_HI:
	case ZC_R_PPC64_GOT16_HA:
	case ZC_R_PPC64_GOT16_DS:
	case ZC_R_PPC64_GOT16_LO_DS:
		return 1;

	default:
		break;
	}

	/* Every other type needs neither. */
	return 0;
}

/*
 * Checks that a relocation can be made without the tables of the linker, in a static executable.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
p64_lk_scan(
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
		return lk_reloc_error(ctx, site, "a dynamic ppc64 output is not supported");

	/* The types that read the TOC base or the table need addresses this part does not have yet. */
	if (p64_lk_needs_table(site->reloc->type))
		return lk_reloc_error(ctx, site, "a TOC or global offset table relocation is not supported");

	/* A type the calculation refuses for any value (a thread-local type, a dynamic-only type, an unknown type). */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.is_static = 1;
	status = p64_reloc_compute(&input, &value, &field, &message);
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
p64_lk_apply(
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
	status = p64_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The relocation that writes nothing is done. */
	if (field == PPC_FIELD_NONE)
		return 0;

	/* The field must lie inside the section it belongs to: a halfword is two bytes, a doubleword eight, every other field four. */
	field_size = 4;
	if (field == PPC_FIELD_HALF16 || field == PPC_FIELD_HALF16DS)
		field_size = 2;
	if (field == PPC_FIELD_DWORD64)
		field_size = 8;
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
p64_lk_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}
