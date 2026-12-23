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
 * The types of the thread-local storage ABI (Table 4-36) are not computed by
 * p32_reloc_compute: their expressions are written with tprel, dtprel,
 * dtpmod, tlsgd and tlsld, which need the thread pointer's offset in the TLS
 * block, the module index and the GOT entries of the TLS accesses, and the
 * inputs here do not carry them.  The linker part (p32_lk_target_ops) makes
 * them in a static executable instead: every access is rewritten to the
 * local-exec model ([PPC32ABI] 4.15.4), and the offsets are written into
 * half-words with the rules of the plain half types.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "ppc/ppc.h"

/*
 * The size of one entry of the procedure linkage table: the call stub, which is
 * four words (the load of the slot, the move to the count register and the branch
 * take three, and the fourth is a trap, or the addis of the long form).
 */
#define P32_PLT_ENTRY_SIZE	16U

/*
 * The words of the call stub: lwz r11, 0(r30); addis r11, r30, 0; lwz r11, 0(r11) (each with its
 * displacement still to be put in the low 16 bits); mtctr r11; bctr; and tw 31, 0, 0 (trap).
 */
#define P32_LWZ_R11_R30		0x817e0000UL
#define P32_ADDIS_R11_R30	0x3d7e0000UL
#define P32_LWZ_R11_R11		0x816b0000UL
#define P32_MTCTR_R11		0x7d6903a6UL
#define P32_BCTR		0x4e800420UL
#define P32_TRAP		0x7fe00008UL

/*
 * A PLTREL24 addend at or above this value says that r30 holds the address of the object's .got2 section plus
 * the addend (the large model of -fPIC), which this linker does not support: the stub reads the table by r30.
 */
#define P32_PLTREL24_GOT2_ADDEND	0x8000

/*
 * The bias of the offsets in a thread-local block: the one the tree's
 * run-time linker uses for the dynamic thread vector.
 */
#define P32_TLS_DTV_BIAS	0x8000

/*
 * The distance the ABI puts the thread pointer past the start of the thread-local block: the offsets of the
 * local-exec model count from there ([PPC32ABI] 4.15.5, TLS_TP_OFFSET).
 */
#define P32_TLS_TP_BIAS		0x7000

/*
 * How far the base the local-dynamic rewrite leaves in r3 (the thread pointer plus this) is above the thread
 * pointer: the dynamic offsets (DTPREL) count from the bias of the dynamic thread vector, which is that far
 * above the thread pointer's.
 */
#define P32_TLS_LD_BASE_OFFSET	(P32_TLS_DTV_BIAS - P32_TLS_TP_BIAS)

/*
 * The function a general-dynamic or local-dynamic sequence calls.
 */
#define P32_TLS_GET_ADDR	"__tls_get_addr"

/*
 * The instruction words the thread-local rewrites write: nop (ori 0,0,0); addis r3, r2, 0; addi r3, r3, 0;
 * addis rt, r2, 0 with rt still to be put in bits 21..25.
 */
#define P32_NOP			0x60000000UL
#define P32_ADDIS_R3_R2		0x3c620000UL
#define P32_ADDI_R3_R3		0x38630000UL
#define P32_ADDIS_RT_R2		0x3c020000UL

/*
 * The groups of the thread-local relocations this part makes.
 *
 * The offset types (TPREL and DTPREL families) are half-words written as they are; the others are the
 * instructions of the general-dynamic, local-dynamic and initial-exec sequences, which a static executable
 * rewrites to local-exec ([PPC32ABI] 4.15.4).
 */
enum p32_tls_kind {
	P32_TLS_NONE,		/* not one of these */
	P32_TLS_TPREL,		/* an offset from the thread pointer, written into a half-word */
	P32_TLS_DTPREL,		/* an offset from the dynamic base, written into a half-word */
	P32_TLS_GD_ADDI,	/* addi 3, ra, x@got@tlsgd (or its @l half) */
	P32_TLS_GD_HA,		/* addis rt, ra, x@got@tlsgd@ha */
	P32_TLS_GD_CALL,	/* bl __tls_get_addr(x@tlsgd) */
	P32_TLS_LD_ADDI,	/* addi 3, ra, x@got@tlsld (or its @l half) */
	P32_TLS_LD_HA,		/* addis rt, ra, x@got@tlsld@ha */
	P32_TLS_LD_CALL,	/* bl __tls_get_addr(x@tlsld) */
	P32_TLS_IE_HA,		/* addis rt, ra, x@got@tprel@ha */
	P32_TLS_IE_LOAD,	/* lwz rt, x@got@tprel(ra) (or its @l half) */
	P32_TLS_IE_USE		/* add rt, ra, x@tls, or an indexed load or store */
};

/*
 * A thread-local offset type, the group it belongs to and the plain type that has the same field and rounding.
 */
struct p32_tls_plain {
	uint32_t type;
	uint32_t plain;
	enum p32_tls_kind kind;
};

/*
 * The offset types: TPREL16 is a signed 16-bit offset, so it is the plain ADDR16, and so on.
 *
 * It is read-only and lives for the whole run.
 */
static const struct p32_tls_plain p32_tls_plain_types[] = {
	{ ZC_R_PPC_TPREL16, ZC_R_PPC_ADDR16, P32_TLS_TPREL },
	{ ZC_R_PPC_TPREL16_LO, ZC_R_PPC_ADDR16_LO, P32_TLS_TPREL },
	{ ZC_R_PPC_TPREL16_HI, ZC_R_PPC_ADDR16_HI, P32_TLS_TPREL },
	{ ZC_R_PPC_TPREL16_HA, ZC_R_PPC_ADDR16_HA, P32_TLS_TPREL },
	{ ZC_R_PPC_DTPREL16, ZC_R_PPC_ADDR16, P32_TLS_DTPREL },
	{ ZC_R_PPC_DTPREL16_LO, ZC_R_PPC_ADDR16_LO, P32_TLS_DTPREL },
	{ ZC_R_PPC_DTPREL16_HI, ZC_R_PPC_ADDR16_HI, P32_TLS_DTPREL },
	{ ZC_R_PPC_DTPREL16_HA, ZC_R_PPC_ADDR16_HA, P32_TLS_DTPREL }
};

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
static enum p32_tls_kind p32_tls_classify(uint32_t type, uint32_t *plain);
static int p32_in_section(const struct lk_reloc_site *site, unsigned before, unsigned after);
static int p32_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p32_tls_kind kind);
static int p32_find_sibling(const struct lk_reloc_site *site, uint32_t *index);
static int p32_tls_call_scan(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int p32_ie_form(uint32_t instruction, uint32_t *dform);
static int p32_write_half(struct lk_ctx *ctx, const struct lk_reloc_site *site, unsigned char *place, uint32_t plain, int64_t base, int64_t addend);
static int p32_tls_scan(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p32_tls_kind kind);
static int p32_tls_apply(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p32_tls_kind kind, uint32_t plain);
static int p32_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p32_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void p32_lk_write_call_stub(const struct lk_ctx *ctx, unsigned char *stub, uint64_t stub_address, uint64_t got_slot_address);
static int p32_is_absolute_symbol(const struct lk_symbol *symbol);
static int p32_tls_relaxed(const struct lk_ctx *ctx, enum p32_tls_kind kind, const struct lk_symbol *symbol);
static int p32_call_marker_relaxed(const struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int p32_tls_scan_dynamic(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p32_tls_kind kind);
static int p32_tls_apply_dynamic(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p32_tls_kind kind);
static int p32_scan_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p32_scan_pc(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p32_scan_absolute(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p32_apply_data(struct lk_ctx *ctx, struct lk_reloc_site *site);

/*
 * The relocation part of the 32-bit PowerPC linker.
 *
 * The relocations of a static executable are made: the absolute, the
 * PC-relative and the half-word types, the types that read the symbol's slot
 * in the global offset table, and the thread-local types, which are all
 * rewritten to the local-exec model.  The types only a dynamic linker writes
 * are refused with a diagnostic.
 *
 * A position-independent executable or a shared object gets the same types
 * with the run-time relocations the loader processes: R_PPC_RELATIVE for an
 * address bound here and R_PPC_ADDR32 for a name found at run time in a data
 * word, a slot of the table per name for the GOT types (R_PPC_GLOB_DAT or
 * R_PPC_RELATIVE in it), a call stub in the procedure linkage table for a
 * call to a name found at run time (the Secure PLT of [PPC32ABI] 5.2.5.2:
 * the slot is data and the stub reads it through r30, which holds the start
 * of the table), and the general-dynamic and local-dynamic thread-local models
 * through R_PPC_DTPMOD32 and R_PPC_DTPREL32.  R_PPC_TPREL32 is never made (the
 * loader does not process it), so an initial-exec access works only where it
 * becomes a constant.
 *
 * Values referenced: [PPC32ABI] 1.0, 4.13.5 (Table 4-9: R_PPC_ADDR32 1, GLOB_DAT 20, JMP_SLOT 21,
 * RELATIVE 22; Table 4-36: DTPMOD32 68, TPREL32 73, DTPREL32 78), 5.2.5.2 (the PIC call stub:
 * lwz 11,(slot - got)(30); mtctr 11; bctr, or addis 11,30,..@ha; lwz 11,..@l(11) when the
 * distance is 32 KB or more); the thread vector bias 0x8000
 * is the one the tree's run-time linker uses (src/rtld/rtld.c).  The padding of an executable
 * section is the zero word, which is an illegal instruction.
 */
const struct lk_target_ops p32_lk_target_ops = {
	&zc_target_ppc32,
	p32_lk_scan,
	p32_lk_apply,
	P32_PLT_ENTRY_SIZE,
	NULL,
	ZC_R_PPC_RELATIVE,
	ZC_R_PPC_GLOB_DAT,
	ZC_R_PPC_JMP_SLOT,
	ZC_R_PPC_ADDR32,
	ZC_R_PPC_TPREL32,
	ZC_R_PPC_DTPMOD32,
	ZC_R_PPC_DTPREL32,
	P32_TLS_DTV_BIAS,
	0,
	P32_PLT_ENTRY_SIZE,
	p32_lk_write_call_stub,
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
 * Tells whether a relocation type reads the symbol's slot in the global offset table.
 */
static int
p32_lk_needs_table(
	uint32_t type)
{
	/* The four forms of R_PPC_GOT16: the halves of the slot's offset from _GLOBAL_OFFSET_TABLE_. */
	return type == ZC_R_PPC_GOT16 || type == ZC_R_PPC_GOT16_LO || type == ZC_R_PPC_GOT16_HI || type == ZC_R_PPC_GOT16_HA;
}

/*
 * Finds the group of a thread-local relocation type and, for the offsets, the plain type that has the same field.
 *
 * Returns P32_TLS_NONE for a type that is not one of the groups this linker rewrites or computes (a type that
 * is not thread-local at all, or a thread-local one it refuses); *plain is 0 then.
 */
static enum p32_tls_kind
p32_tls_classify(
	uint32_t type,
	uint32_t *plain)
{
	size_t index;

	/* The offsets, which are written as they are into the field of a plain type. */
	*plain = 0;
	for (index = 0; index < ZC_COUNTOF(p32_tls_plain_types); index++) {
		if (p32_tls_plain_types[index].type == type) {
			*plain = p32_tls_plain_types[index].plain;
			return p32_tls_plain_types[index].kind;
		}
	}

	/* The instruction sequences of the three access models, which are rewritten to local-exec. */
	switch (type) {
	case ZC_R_PPC_GOT_TLSGD16:
	case ZC_R_PPC_GOT_TLSGD16_LO:
		return P32_TLS_GD_ADDI;

	case ZC_R_PPC_GOT_TLSGD16_HA:
		return P32_TLS_GD_HA;

	case ZC_R_PPC_TLSGD:
		return P32_TLS_GD_CALL;

	case ZC_R_PPC_GOT_TLSLD16:
	case ZC_R_PPC_GOT_TLSLD16_LO:
		return P32_TLS_LD_ADDI;

	case ZC_R_PPC_GOT_TLSLD16_HA:
		return P32_TLS_LD_HA;

	case ZC_R_PPC_TLSLD:
		return P32_TLS_LD_CALL;

	case ZC_R_PPC_GOT_TPREL16_HA:
		return P32_TLS_IE_HA;

	case ZC_R_PPC_GOT_TPREL16:
	case ZC_R_PPC_GOT_TPREL16_LO:
		return P32_TLS_IE_LOAD;

	case ZC_R_PPC_TLS:
		return P32_TLS_IE_USE;

	default:
		break;
	}

	/* Not a group of this part. */
	return P32_TLS_NONE;
}

/*
 * Tells whether the bytes [offset - before, offset + after) of the relocation's field lie inside its section: 1 or 0.
 */
static int
p32_in_section(
	const struct lk_reloc_site *site,
	unsigned before,
	unsigned after)
{
	uint64_t offset;
	uint64_t size;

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

/*
 * Checks that a thread-local symbol is named only by the thread-local relocations, and they only name such a symbol.
 *
 * The local-dynamic group names the module, so any symbol will do there.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_check_thread_local(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p32_tls_kind kind)
{
	const struct lk_symbol *symbol;
	int symbol_is_tls;
	int reloc_is_tls;

	/* A relocation with no symbol, or one against a name with no definition here, says nothing about the symbol. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	if (symbol->state != LK_SYM_DEFINED)
		return 0;

	/* The local-dynamic group names the module, and a relocation that does nothing has no use for the symbol. */
	if (kind == P32_TLS_LD_ADDI || kind == P32_TLS_LD_HA || kind == P32_TLS_LD_CALL)
		return 0;
	if (site->reloc->type == ZC_R_PPC_NONE)
		return 0;

	/* A symbol is thread-local by its type, or by the section it names (a section's own symbol). */
	symbol_is_tls = 0;
	if (symbol->type == ZC_STT_TLS)
		symbol_is_tls = 1;
	if (symbol->section != NULL && (symbol->section->section->flags & ZC_SHF_TLS) != 0)
		symbol_is_tls = 1;
	reloc_is_tls = 0;
	if (kind != P32_TLS_NONE)
		reloc_is_tls = 1;
	if (site->reloc->type >= ZC_R_PPC_TLS && site->reloc->type <= ZC_R_PPC_TLSLD)
		reloc_is_tls = 1;

	/* A thread-local relocation against an ordinary symbol. */
	if (reloc_is_tls != 0 && symbol_is_tls == 0)
		return lk_reloc_error(ctx, site, "a thread-local relocation against the symbol `%s', which is not thread-local", symbol->name);

	/* An ordinary relocation against a thread-local symbol. */
	if (reloc_is_tls == 0 && symbol_is_tls != 0)
		return lk_reloc_error(ctx, site, "relocation against the thread-local symbol `%s'", symbol->name);

	/* They agree. */
	return 0;
}

/*
 * Finds the other relocation of the same call: the REL24 or PLTREL24 beside a TLSGD or TLSLD, or the TLSGD or TLSLD beside one of them.
 *
 * A call to __tls_get_addr that starts a thread-local sequence has two relocations at the same offset: the one that
 * marks the sequence and the one of the call.  Both assemblers write them next to each other, so only the
 * neighbours are looked at.  Returns 1 with *index, or 0.
 */
static int
p32_find_sibling(
	const struct lk_reloc_site *site,
	uint32_t *index)
{
	const struct zc_obj_reloc *other;
	uint32_t count;
	uint32_t position;
	unsigned step;
	int is_call;

	/* A call's own relocation looks for the marker, the marker for the call's. */
	is_call = site->reloc->type == ZC_R_PPC_REL24 || site->reloc->type == ZC_R_PPC_PLTREL24;

	/* The neighbours: the relocation before and the one after. */
	count = (uint32_t)site->section->section->relocs.count;
	for (step = 0; step < 2U; step++) {
		if (step == 0U) {
			if (site->reloc_index == 0)
				continue;
			position = site->reloc_index - 1U;
		} else {
			position = site->reloc_index + 1U;
			if (position >= count)
				continue;
		}
		other = zc_vec_at(&site->section->section->relocs, position);
		if (other->offset != site->reloc->offset)
			continue;

		/* The partner is the other kind of the pair. */
		if (is_call) {
			if (other->type != ZC_R_PPC_TLSGD && other->type != ZC_R_PPC_TLSLD)
				continue;
		} else {
			if (other->type != ZC_R_PPC_REL24 && other->type != ZC_R_PPC_PLTREL24)
				continue;
		}

		*index = position;
		return 1;
	}

	/* No partner. */
	return 0;
}

/*
 * Checks the call of a thread-local sequence.
 *
 * The call is "bl __tls_get_addr" at the place of the relocation; the sequence is rewritten without the call, so
 * the call's own relocation (which consumes itself in p32_lk_scan) is not made.  Returns 0, or -1 after a
 * diagnostic.
 */
static int
p32_tls_call_scan(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct zc_obj_reloc *call;
	const char *name;
	uint32_t index;
	int found;

	/* The instruction is word aligned and lies in the section, and it is a bl (a branch with the link bit, no absolute address). */
	if ((site->reloc->offset & 3U) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not word aligned");
	if (p32_in_section(site, 0, 4) == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
	if ((ppc_get_be32(site->bytes) & 0xfc000003UL) != 0x48000001UL)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not bl");

	/* The sequence has no addend. */
	if (site->reloc->addend != 0)
		return lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");

	/* The call's own relocation sits at the same offset. */
	found = p32_find_sibling(site, &index);
	if (found == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call has no relocation");
	call = zc_vec_at(&site->section->section->relocs, index);
	if (call->symbol == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not to " P32_TLS_GET_ADDR);

	/* It names the function that finds the block. */
	name = site->section->file->symbols[call->symbol]->name;
	if (strcmp(name, P32_TLS_GET_ADDR) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not to " P32_TLS_GET_ADDR);

	/* The call itself is not made: its own relocation consumes itself when the core scans it, before or after this one. */
	return 0;
}

/*
 * Tells how an indexed load or store of the initial-exec sequence becomes the same operation on a displacement.
 *
 * The instruction after "x@tls" is an add (which becomes addi) or an indexed load or store whose index
 * register is the thread pointer (r2); the form with a 16-bit displacement and the same data register and base is
 * the one that takes the offset.  *dform gets that form's opcode word.  Returns 1, or 0 for any other
 * instruction (including one that records its result or whose index register is not r2).
 */
static int
p32_ie_form(
	uint32_t instruction,
	uint32_t *dform)
{
	uint32_t extended;

	/* Only the indexed instructions (primary opcode 31) with the thread pointer as the index are rewritten. */
	if ((instruction >> 26) != 31U)
		return 0;
	if (((instruction >> 11) & 31U) != 2U)
		return 0;
	if ((instruction & 1U) != 0)
		return 0;

	/* The extended opcode picks the D form of the same operation. */
	extended = (instruction >> 1) & 0x3ffU;
	switch (extended) {
	case 266U:	/* add */
		*dform = 14UL << 26;
		return 1;

	case 87U:	/* lbzx */
		*dform = 34UL << 26;
		return 1;

	case 279U:	/* lhzx */
		*dform = 40UL << 26;
		return 1;

	case 23U:	/* lwzx */
		*dform = 32UL << 26;
		return 1;

	case 343U:	/* lhax */
		*dform = 42UL << 26;
		return 1;

	case 215U:	/* stbx */
		*dform = 38UL << 26;
		return 1;

	case 407U:	/* sthx */
		*dform = 44UL << 26;
		return 1;

	case 151U:	/* stwx */
		*dform = 36UL << 26;
		return 1;

	case 535U:	/* lfsx */
		*dform = 48UL << 26;
		return 1;

	case 599U:	/* lfdx */
		*dform = 50UL << 26;
		return 1;

	case 663U:	/* stfsx */
		*dform = 52UL << 26;
		return 1;

	case 727U:	/* stfdx */
		*dform = 54UL << 26;
		return 1;

	default:
		break;
	}

	/* Some other instruction: no form takes the offset. */
	return 0;
}

/*
 * Computes one half-word of a thread-pointer offset and writes it at place.
 *
 * plain is the type whose field and rounding the half has (ADDR16_HA, ADDR16_LO, ADDR16 and so on); base and
 * addend make the value.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_write_half(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	unsigned char *place,
	uint32_t plain,
	int64_t base,
	int64_t addend)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int status;

	/* The half of the offset, by the rules of the plain type. */
	memset(&input, 0, sizeof(input));
	input.type = plain;
	input.S = (uint64_t)base;
	input.A = addend;
	input.is_static = 1;
	status = p32_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Stores it, big endian. */
	status = ppc_field_put(place, field, value, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Succeeded. */
	return 0;
}

/*
 * Checks one thread-local relocation of a static executable and finds what the sequence around it needs.
 *
 * Every access becomes local-exec, so nothing is reserved in the table; the scan checks that each instruction the
 * rewrite replaces is the one the compiler writes.
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_tls_scan(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p32_tls_kind kind)
{
	uint32_t instruction;
	uint32_t dform;
	int status;

	/* Every model but the local-dynamic one needs a symbol this executable defines. */
	if (kind != P32_TLS_LD_ADDI && kind != P32_TLS_LD_HA && kind != P32_TLS_LD_CALL) {
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "thread-local relocation needs a symbol");
		if (lk_tls_relaxable(ctx, site->symbol) == 0)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(site->symbol));
	}

	/* Each group has its own instructions. */
	switch (kind) {
	case P32_TLS_TPREL:
	case P32_TLS_DTPREL:
		/* A half-word of the offset: only its place must be in the section. */
		if (p32_in_section(site, 0, 2) == 0)
			return lk_reloc_error(ctx, site, "the 2-byte field extends past the end of the section");
		return 0;

	case P32_TLS_GD_HA:
	case P32_TLS_LD_HA:
	case P32_TLS_IE_HA:
		/* addis rt, ra, x@got@...@ha: the instruction is replaced by a nop. */
		if (p32_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000000UL) == 0x3c000000UL)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addis");

	case P32_TLS_GD_ADDI:
		/* addi r3, ra, x@got@tlsgd: the instruction becomes addis r3, r2. */
		if (p32_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000000UL) == 0x38000000UL && ((instruction >> 21) & 31U) == 3U)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addi %%r3");

	case P32_TLS_LD_ADDI:
		/* addi r3, ra, x@got@tlsld: the instruction becomes addis r3, r2, 0. */
		if (p32_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000000UL) == 0x38000000UL && ((instruction >> 21) & 31U) == 3U)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addi %%r3");

	case P32_TLS_GD_CALL:
	case P32_TLS_LD_CALL:
		/* The call. */
		status = p32_tls_call_scan(ctx, site);
		return status;

	case P32_TLS_IE_LOAD:
		/* lwz rt, x@got@tprel(ra): becomes addis rt, r2. */
		if (p32_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000000UL) == 0x80000000UL)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not lwz");

	case P32_TLS_IE_USE:
		/* The instruction that adds the thread pointer: add, or an indexed load or store. */
		if ((site->reloc->offset & 3U) != 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not word aligned");
		if (p32_in_section(site, 0, 4) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes);
		if (p32_ie_form(instruction, &dform) != 0)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized instruction for the initial-exec TLS sequence");

	default:
		break;
	}

	/* Not a group this part knows; the caller sent a wrong kind. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS scan");
	return -1;
}

/*
 * Applies one thread-local relocation of a static executable, rewriting the instructions around it.
 *
 * tp is the symbol's offset from the thread pointer.  The offsets are written as they are (a DTPREL half counts
 * from the register the local-dynamic rewrite leaves, which is 0x1000 above the thread pointer).  Returns 0, or
 * -1 after a diagnostic.
 */
static int
p32_tls_apply(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p32_tls_kind kind,
	uint32_t plain)
{
	unsigned char *start;
	uint32_t instruction;
	uint32_t dform;
	int64_t tp;
	int64_t addend;
	int status;

	/* The symbol's offset from the thread pointer plus the addend: what a local-exec field holds. */
	tp = 0;
	if (site->symbol != NULL)
		tp = lk_tls_tp_offset(ctx, site->value);
	addend = site->reloc->addend;
	start = site->bytes;

	/* Each group computes its own field. */
	switch (kind) {
	case P32_TLS_TPREL:
		/* The offset itself. */
		status = p32_write_half(ctx, site, start, plain, tp, addend);
		return status;

	case P32_TLS_DTPREL:
		/* The offset from the base the local-dynamic sequence leaves in r3. */
		status = p32_write_half(ctx, site, start, plain, tp - P32_TLS_LD_BASE_OFFSET, addend);
		return status;

	case P32_TLS_GD_HA:
	case P32_TLS_LD_HA:
	case P32_TLS_IE_HA:
		/* The instruction is not needed. */
		ppc_put_be32(start - 2, P32_NOP);
		return 0;

	case P32_TLS_LD_ADDI:
		/* addis r3, r2, 0: the thread pointer, to which the call's replacement adds 0x1000. */
		ppc_put_be32(start - 2, P32_ADDIS_R3_R2);
		return 0;

	case P32_TLS_GD_ADDI:
		/* addis r3, r2, x@tprel@ha takes the place of the addi. */
		ppc_put_be32(start - 2, P32_ADDIS_R3_R2);
		status = p32_write_half(ctx, site, start, ZC_R_PPC_ADDR16_HA, tp, addend);
		return status;

	case P32_TLS_GD_CALL:
		/* The call becomes the addi that adds the low half of the offset. */
		ppc_put_be32(start, P32_ADDI_R3_R3);
		status = p32_write_half(ctx, site, start + 2, ZC_R_PPC_ADDR16_LO, tp, addend);
		return status;

	case P32_TLS_LD_CALL:
		/* The call becomes the addi that makes the base of the dynamic offsets, 0x1000 above the thread pointer. */
		ppc_put_be32(start, P32_ADDI_R3_R3 | (uint32_t)P32_TLS_LD_BASE_OFFSET);
		return 0;

	case P32_TLS_IE_LOAD:
		/* The load of the slot's offset becomes addis rt, r2, x@tprel@ha for the register it loaded. */
		instruction = ppc_get_be32(start - 2);
		ppc_put_be32(start - 2, P32_ADDIS_RT_R2 | (instruction & 0x03e00000UL));
		status = p32_write_half(ctx, site, start, ZC_R_PPC_ADDR16_HA, tp, addend);
		return status;

	case P32_TLS_IE_USE:
		/* The add of the thread pointer becomes the same operation on the low half of the offset. */
		instruction = ppc_get_be32(start);
		dform = 0;
		if (p32_ie_form(instruction, &dform) == 0)
			return lk_reloc_error(ctx, site, "unrecognized instruction for the initial-exec TLS sequence");
		ppc_put_be32(start, dform | (instruction & 0x03ff0000UL));
		status = p32_write_half(ctx, site, start + 2, ZC_R_PPC_ADDR16_LO, tp, addend);
		return status;

	default:
		break;
	}

	/* Not a group this part knows; the caller sent a wrong kind. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS apply");
	return -1;
}

/*
 * Tells whether a symbol has an address that does not depend on where the output is loaded: 1 or 0.
 */
static int
p32_is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols (even one with no section) are places in the image, so they move with the load address. */
	return 0;
}

/*
 * Tells whether a thread-local sequence of this kind is rewritten to the local-exec model (1) or stays dynamic (0).
 *
 * Only an executable rewrites; the local-dynamic sequence names the module, so it always can, and the others need a
 * symbol the executable defines.
 */
static int
p32_tls_relaxed(
	const struct lk_ctx *ctx,
	enum p32_tls_kind kind,
	const struct lk_symbol *symbol)
{
	/* A shared object cannot know where its block lies. */
	if (lk_output_is_shared(ctx) != 0)
		return 0;

	/* The module's own block, in an executable. */
	if (kind == P32_TLS_LD_ADDI || kind == P32_TLS_LD_HA || kind == P32_TLS_LD_CALL)
		return 1;

	/* Any other model needs the symbol's own offset. */
	if (symbol == NULL)
		return 0;

	return lk_tls_relaxable(ctx, symbol);
}

/*
 * Tells whether the call of a thread-local sequence (the REL24 or PLTREL24 beside a TLSGD or TLSLD marker) is the one
 * of a sequence that is rewritten: 1, or 0 when the sequence stays dynamic or the relocation has no marker.
 */
static int
p32_call_marker_relaxed(
	const struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct zc_obj_reloc *marker;
	const struct lk_symbol *symbol;
	enum p32_tls_kind kind;
	uint32_t partner;
	uint32_t plain;

	/* A call with no marker beside it is an ordinary call. */
	if (p32_find_sibling(site, &partner) == 0)
		return 0;

	/* The marker's kind and symbol decide whether the sequence is rewritten. */
	marker = zc_vec_at(&site->section->section->relocs, partner);
	kind = p32_tls_classify(marker->type, &plain);
	symbol = NULL;
	if (marker->symbol != 0)
		symbol = site->section->file->symbols[marker->symbol];

	return p32_tls_relaxed(ctx, kind, symbol);
}

/*
 * Checks one thread-local relocation whose sequence stays dynamic, and reserves the slots it reads.
 *
 * The general-dynamic sequence reads the pair (module, offset) of the symbol and the local-dynamic one the module's
 * own pair, through addi rt, r30, x@got@tlsgd (or @tlsld) and the call of __tls_get_addr, which is an ordinary call
 * to a name found at run time.  A DTPREL offset counts from the base that call leaves.  The initial-exec model needs
 * a thread-pointer offset the loader would have to place (R_PPC_TPREL32), which it does not process.
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_tls_scan_dynamic(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p32_tls_kind kind)
{
	int status;

	switch (kind) {
	case P32_TLS_DTPREL:
		/* The offset of a symbol of this output, from the base the module's call leaves. */
		if (site->symbol == NULL || site->symbol->state != LK_SYM_DEFINED)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(site->symbol));
		if (p32_in_section(site, 0, 2) == 0)
			return lk_reloc_error(ctx, site, "the 2-byte field extends past the end of the section");
		return 0;

	case P32_TLS_GD_ADDI:
	case P32_TLS_GD_HA:
		/* The pair of the symbol. */
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "thread-local relocation needs a symbol");
		if (site->reloc->addend != 0)
			return lk_reloc_error(ctx, site, "a thread-local relocation with an addend is not supported in a dynamic output");
		if (p32_in_section(site, 0, 2) == 0)
			return lk_reloc_error(ctx, site, "the 2-byte field extends past the end of the section");
		lk_tls_gd_slots(ctx, site->symbol);
		return 0;

	case P32_TLS_LD_ADDI:
	case P32_TLS_LD_HA:
		/* The module's own pair. */
		if (site->reloc->addend != 0)
			return lk_reloc_error(ctx, site, "a thread-local relocation with an addend is not supported in a dynamic output");
		if (p32_in_section(site, 0, 2) == 0)
			return lk_reloc_error(ctx, site, "the 2-byte field extends past the end of the section");
		lk_tls_ld_slots(ctx);
		return 0;

	case P32_TLS_GD_CALL:
	case P32_TLS_LD_CALL:
		/* The marker of the call, whose own relocation goes through the procedure linkage table. */
		status = p32_tls_call_scan(ctx, site);
		return status;

	default:
		break;
	}

	/* The local-exec offsets and the initial-exec model have no dynamic form. */
	return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output, or is accessed by a model the run-time linker does not process (initial-exec needs R_PPC_TPREL32)", lk_symbol_name(site->symbol));
}

/*
 * Applies one thread-local relocation whose sequence stays dynamic: the offset of the pair's slot from the start of the
 * table (the instruction is the compiler's own), or the offset of a symbol from the base of the module's block.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_tls_apply_dynamic(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p32_tls_kind kind)
{
	uint64_t slot;
	uint32_t plain;
	uint32_t index;
	int status;

	/* The slot of the pair: the symbol's for general-dynamic, the module's for local-dynamic. */
	index = LK_NONE;
	switch (kind) {
	case P32_TLS_GD_ADDI:
	case P32_TLS_GD_HA:
		index = lk_symbol_tls_gd_index(site->symbol);
		break;

	case P32_TLS_LD_ADDI:
	case P32_TLS_LD_HA:
		index = ctx->tls_ld_index;
		break;

	case P32_TLS_GD_CALL:
	case P32_TLS_LD_CALL:
		/* The marker writes nothing: the call is the compiler's. */
		return 0;

	default:
		zc_internal_error(__FILE__, __LINE__, "a thread-local relocation without a dynamic form reached the dynamic apply");
		return -1;
	}

	if (index == LK_NONE)
		zc_internal_error(__FILE__, __LINE__, "the slot of a thread-local pair was not reserved");

	/* The half of the slot's distance from the start of the table: @ha for the addis, the signed or low half for the addi. */
	slot = lk_got_slot_address(ctx, index) - lk_got_address(ctx);
	plain = ZC_R_PPC_ADDR16;
	if (site->reloc->type == ZC_R_PPC_GOT_TLSGD16_LO || site->reloc->type == ZC_R_PPC_GOT_TLSLD16_LO)
		plain = ZC_R_PPC_ADDR16_LO;
	else if (site->reloc->type == ZC_R_PPC_GOT_TLSGD16_HA || site->reloc->type == ZC_R_PPC_GOT_TLSLD16_HA)
		plain = ZC_R_PPC_ADDR16_HA;

	status = p32_write_half(ctx, site, site->bytes, plain, (int64_t)slot, 0);
	return status;
}

/*
 * Records the run-time relocation an absolute word needs.
 *
 * A static executable keeps every address as the link made it.  In a position-independent output an address bound here
 * is made by the loader adding the base, and a name found at run time by the loader looking it up; a read-only place
 * cannot be patched.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_scan_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	int dynamic;
	int local;

	/* A static executable keeps every address as the link made it. */
	if (lk_output_is_pic(ctx) == 0)
		return 0;

	/* An absolute value, or a name that resolves to 0, needs no help from the loader. */
	symbol = site->symbol;
	if (symbol == NULL || p32_is_absolute_symbol(symbol) != 0)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0)
		return 0;

	/* The loader must add the base or look the name up, which needs a place it may write. */
	if (lk_section_is_writable(site->section) == 0)
		return lk_reloc_error(ctx, site, "R_PPC_ADDR32 against `%s' in a read-only section would need a text relocation; recompile with -fpic", lk_symbol_name(symbol));
	lk_reserve_dynamic(ctx, 1);

	/* Succeeded. */
	return 0;
}

/*
 * Records the PLT entry a branch needs and refuses a place-relative reference to a name found at run time.
 *
 * A name bound at link time is reached directly.  A call through the table (PLTREL24, or the call of a thread-local
 * sequence that stays dynamic) to a name found at run time gets the symbol's entry; the call stub reads the table
 * through r30, so the addend of the relocation must be 0 (the large model of -fPIC puts .got2 + 0x8000 in r30, which
 * this linker does not support).  Any other place-relative reference to such a name cannot be made.
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_scan_pc(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t partner;
	uint32_t type;
	int through_table;

	/* A name bound at link time is reached directly. */
	type = site->reloc->type;
	symbol = site->symbol;
	if (symbol == NULL || lk_symbol_is_dynamic(ctx, symbol) == 0)
		return 0;

	/* A call to a name found at run time goes through the symbol's entry, when the compiler arranged r30 for it. */
	through_table = 0;
	if (type == ZC_R_PPC_PLTREL24)
		through_table = 1;
	else if (type == ZC_R_PPC_REL24 && p32_find_sibling(site, &partner) != 0)
		through_table = 1;

	if (through_table != 0) {
		if (site->reloc->addend != 0)
			return lk_reloc_error(ctx, site, "a call through the procedure linkage table with an addend (the .got2 model of -fPIC) is not supported; recompile with -fpic");
		lk_plt_entry(ctx, symbol);
		return 0;
	}

	/* Code that does not keep the table's start in r30 cannot reach the entry. */
	return lk_reloc_error(ctx, site, "a place-relative relocation against the run-time symbol `%s'; recompile with -fpic", lk_symbol_name(symbol));
}

/*
 * Refuses an absolute half-word of an address in a position-independent output.
 *
 * The 16-bit parts of an address cannot be given to the loader, and the output moves, so only a value that does not
 * depend on the load address (an absolute symbol, or none) may be written.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_scan_absolute(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;

	/* A static executable keeps every address as the link made it. */
	if (lk_output_is_pic(ctx) == 0)
		return 0;

	/* An absolute value is the same wherever the output is loaded. */
	symbol = site->symbol;
	if (symbol == NULL || p32_is_absolute_symbol(symbol) != 0)
		return 0;

	return lk_reloc_error(ctx, site, "an absolute 16-bit relocation (type %u) against `%s' cannot be used in a position-independent output; recompile with -fpic", (unsigned)site->reloc->type, lk_symbol_name(symbol));
}

/*
 * Writes an absolute word, S + A, or makes the loader do it.
 *
 * The loader adds the base to an address bound here (R_PPC_RELATIVE, whose addend is the link-time value) and looks a
 * run-time name up (R_PPC_ADDR32, whose addend is the relocation's).  The word holds the link-time value for the first
 * and 0 for the second.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_apply_data(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint64_t value;
	int status;
	int dynamic;
	int local;

	/* The value every case writes when it is known at link time. */
	value = (uint32_t)(site->value + (uint64_t)site->reloc->addend);
	symbol = site->symbol;

	/* A name that is not a place of the output, or a static executable, is written as it is. */
	dynamic = 0;
	local = 0;
	if (lk_output_is_pic(ctx) != 0 && symbol != NULL && p32_is_absolute_symbol(symbol) == 0) {
		dynamic = lk_symbol_is_dynamic(ctx, symbol);
		local = lk_symbol_is_local_definition(ctx, symbol);
	}

	/* The field must lie inside the section it belongs to. */
	if (p32_in_section(site, 0, 4) == 0)
		return lk_reloc_error(ctx, site, "the 4-byte field extends past the end of the section");

	/* A name found at run time: the loader writes it, the field starts as 0. */
	if (dynamic != 0) {
		status = lk_emit_dynamic(ctx, site->place, p32_lk_target_ops.dyn_abs64, symbol, site->reloc->addend);
		if (status != 0)
			return -1;

		ppc_put_be32(site->bytes, 0);
		return 0;
	}

	/* A definition here in a position-independent output: the loader adds the base to the value written. */
	if (local != 0) {
		status = lk_emit_dynamic(ctx, site->place, p32_lk_target_ops.dyn_relative, NULL, (int64_t)value);
		if (status != 0)
			return -1;
	}

	/* The link-time value. */
	ppc_put_be32(site->bytes, (uint32_t)value);
	return 0;
}

/*
 * Checks that a relocation can be made in the output and records what it needs.
 *
 * A GOT type marks the table as referenced and reserves the symbol's slot.  Thread-local relocations are rewritten to
 * local-exec where the symbol is the executable's own, and stay dynamic in a position-independent output otherwise.  In
 * a position-independent output a data word, a call to a name found at run time and an absolute half-word are
 * checked for what the loader can do.  Returns 0, or -1 after a diagnostic.
 */
static int
p32_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct ppc_reloc_input input;
	enum p32_tls_kind kind;
	uint32_t plain;
	uint32_t type;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int pic;
	int status;

	/* A thread-local symbol only goes with thread-local relocations. */
	type = site->reloc->type;
	pic = lk_output_is_pic(ctx);
	kind = p32_tls_classify(type, &plain);
	status = p32_check_thread_local(ctx, site, kind);
	if (status != 0)
		return -1;

	/* The thread-local relocations are rewritten to local-exec, or stay dynamic where that cannot be done. */
	if (kind != P32_TLS_NONE) {
		if (pic != 0 && p32_tls_relaxed(ctx, kind, site->symbol) == 0 && kind != P32_TLS_TPREL) {
			status = p32_tls_scan_dynamic(ctx, site, kind);
			return status;
		}

		status = p32_tls_scan(ctx, site, kind);
		return status;
	}

	/* The branch that is the call of a rewritten thread-local sequence is not made, whichever of the pair of relocations of the call the core scans first. */
	if ((type == ZC_R_PPC_REL24 || type == ZC_R_PPC_PLTREL24) && p32_call_marker_relaxed(ctx, site) != 0) {
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;
	}

	/* A call through the procedure linkage table names its stub by the table's pointer, so only the addend the small model makes is supported. */
	if (type == ZC_R_PPC_PLTREL24 && site->reloc->addend >= P32_PLTREL24_GOT2_ADDEND)
		return lk_reloc_error(ctx, site, "a PLTREL24 relocation with the addend 0x%lx (the .got2 model of -fPIC) is not supported; recompile with -fpic", (unsigned long)site->reloc->addend);

	/* What a position-independent output asks of the type. */
	if (pic != 0) {
		switch (type) {
		case ZC_R_PPC_ADDR32:
			/* A word with an address: the loader must add the base or look the name up. */
			status = p32_scan_data(ctx, site);
			return status;

		case ZC_R_PPC_ADDR16:
		case ZC_R_PPC_ADDR16_LO:
		case ZC_R_PPC_ADDR16_HI:
		case ZC_R_PPC_ADDR16_HA:
			/* The halves of an address cannot be given to the loader. */
			status = p32_scan_absolute(ctx, site);
			if (status != 0)
				return -1;
			break;

		case ZC_R_PPC_REL24:
		case ZC_R_PPC_PLTREL24:
		case ZC_R_PPC_REL14:
		case ZC_R_PPC_REL32:
		case ZC_R_PPC_REL16:
		case ZC_R_PPC_REL16_LO:
		case ZC_R_PPC_REL16_HI:
		case ZC_R_PPC_REL16_HA:
			/* The place-relative kinds go through the table when the name is found at run time. */
			status = p32_scan_pc(ctx, site);
			if (status != 0)
				return -1;
			break;

		default:
			break;
		}
	}

	/* A GOT relocation names the slot of its symbol, which holds the symbol's address and so cannot hold an offset from it. */
	if (p32_lk_needs_table(type)) {
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "a global offset table relocation needs a symbol");
		if (site->reloc->addend != 0)
			return lk_reloc_error(ctx, site, "a global offset table relocation with an addend is not supported");
		lk_got_slot(ctx, site->symbol);
	}

	/* A type the calculation refuses for any value (a dynamic-only type, an unknown type, a thread-local type this part does not make). */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.is_static = 1;
	status = p32_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Succeeded. */
	return 0;
}

/*
 * Computes one relocation and writes it into the output image, or makes its run-time relocation.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
p32_lk_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct ppc_reloc_input input;
	enum p32_tls_kind kind;
	uint32_t plain;
	uint32_t type;
	uint64_t value;
	enum ppc_field field;
	unsigned field_size;
	const char *message;
	int status;

	/* The thread-local relocations rewrite their instructions, or find their pair's slot. */
	type = site->reloc->type;
	kind = p32_tls_classify(type, &plain);
	if (kind != P32_TLS_NONE) {
		if (lk_output_is_pic(ctx) != 0 && p32_tls_relaxed(ctx, kind, site->symbol) == 0 && kind != P32_TLS_TPREL && kind != P32_TLS_DTPREL) {
			status = p32_tls_apply_dynamic(ctx, site, kind);
			return status;
		}

		status = p32_tls_apply(ctx, site, kind, plain);
		return status;
	}

	/* A word with an address is written as it is, or the loader makes it. */
	if (type == ZC_R_PPC_ADDR32) {
		status = p32_apply_data(ctx, site);
		return status;
	}

	/* The inputs of the calculation: the symbol, the place and the addend. */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;
	input.is_static = 1;

	/* A call to a name found at run time goes to the symbol's call stub. */
	if ((type == ZC_R_PPC_REL24 || type == ZC_R_PPC_PLTREL24) && site->symbol != NULL && lk_has_plt_entry(site->symbol) != 0)
		input.S = lk_call_stub_address(ctx, site->symbol);

	/* A GOT type counts from the start of the table to the symbol's slot. */
	if (p32_lk_needs_table(type)) {
		input.GOT = lk_got_address(ctx);
		input.G = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));
	}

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
 * Writes one entry of the procedure linkage table: the call stub that jumps through the entry's slot.
 *
 * The slot is a word of the global offset table, and the code that calls the stub keeps the start of that table in r30,
 * so the stub names it by the distance from there: lwz r11, d(r30) when the distance d fits a signed 16-bit number,
 * else addis r11, r30, #ha(d) and lwz r11, #lo(d)(r11); then mtctr r11 and bctr.  The words that remain are a trap.
 *
 * Values referenced: [PPC32ABI] 1.0, 5.2.5.2 (the PIC call stub, both forms).
 */
static void
p32_lk_write_call_stub(
	const struct lk_ctx *ctx,
	unsigned char *stub,
	uint64_t stub_address,
	uint64_t got_slot_address)
{
	uint32_t distance;

	ZC_UNUSED_PARAMETER(stub_address);

	/* The slot's distance from the start of the table, which r30 holds. */
	distance = (uint32_t)(got_slot_address - lk_got_address(ctx));

	/* A distance below 32 KB is one displacement. */
	if (distance < 0x8000UL) {
		ppc_put_be32(stub, P32_LWZ_R11_R30 | distance);
		ppc_put_be32(stub + 4, P32_MTCTR_R11);
		ppc_put_be32(stub + 8, P32_BCTR);
		ppc_put_be32(stub + 12, P32_TRAP);
		return;
	}

	/* A longer one is the high half added to r30 and the low half as the displacement. */
	ppc_put_be32(stub, P32_ADDIS_R11_R30 | ((uint32_t)ppc_ha(distance) & 0xffffUL));
	ppc_put_be32(stub + 4, P32_LWZ_R11_R11 | ((uint32_t)ppc_lo(distance) & 0xffffUL));
	ppc_put_be32(stub + 8, P32_MTCTR_R11);
	ppc_put_be32(stub + 12, P32_BCTR);
}
