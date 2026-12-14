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
 * Where the TOC base lies in .got: 0x8000 bytes in, so that signed 16-bit offsets reach 32 KiB each way.  The linker's
 * core places .TOC. at the same distance.
 */
#define P64_TOC_BASE_OFFSET	0x8000U

/*
 * The distance the ABI puts the thread pointer past the start of the thread-local block: the offsets of the
 * local-exec model count from there.
 */
#define P64_TLS_TP_BIAS		0x7000

/*
 * How far the base the local-dynamic rewrite leaves in r3 (the thread pointer plus this) is above the thread
 * pointer: the dynamic offsets (DTPREL) count from the bias of the dynamic thread vector, which is that far
 * above the thread pointer's.
 */
#define P64_TLS_LD_BASE_OFFSET	(P64_TLS_DTV_BIAS - P64_TLS_TP_BIAS)

/*
 * The function a general-dynamic or local-dynamic sequence calls.
 */
#define P64_TLS_GET_ADDR	"__tls_get_addr"

/*
 * The instruction words the thread-local rewrites write: nop (ori 0,0,0); addis r3, r13, 0; addi r3, r3, 0;
 * addis rt, r13, 0 with rt still to be put in bits 21..25.
 */
#define P64_NOP			0x60000000UL
#define P64_ADDIS_R3_R13	0x3c6d0000UL
#define P64_ADDI_R3_R3		0x38630000UL
#define P64_ADDIS_RT_R13	0x3c0d0000UL

/*
 * The groups of the thread-local relocations this part makes.
 *
 * The offset types (TPREL and DTPREL families) are half-words written as they are; the others are the
 * instructions of the general-dynamic, local-dynamic and initial-exec sequences, which a static executable
 * rewrites to local-exec ([ELFV2] 3.7.4).
 */
enum p64_tls_kind {
	P64_TLS_NONE,		/* not one of these */
	P64_TLS_TPREL,		/* an offset from the thread pointer, written into a half-word */
	P64_TLS_DTPREL,		/* an offset from the dynamic base, written into a half-word */
	P64_TLS_GD_HA,		/* addis r3, r2, x@got@tlsgd@ha */
	P64_TLS_GD_LO,		/* addi r3, r3, x@got@tlsgd@l */
	P64_TLS_GD_CALL,	/* bl __tls_get_addr(x@tlsgd) */
	P64_TLS_LD_HA,		/* addis r3, r2, x@got@tlsld@ha */
	P64_TLS_LD_LO,		/* addi r3, r3, x@got@tlsld@l */
	P64_TLS_LD_CALL,	/* bl __tls_get_addr(x@tlsld) */
	P64_TLS_IE_HA,		/* addis rt, r2, x@got@tprel@ha */
	P64_TLS_IE_LOAD,	/* ld rt, x@got@tprel@l(ra) */
	P64_TLS_IE_USE		/* add rt, ra, x@tls, or an indexed load or store */
};

/*
 * A thread-local offset type, the group it belongs to and the plain type that has the same field and rounding.
 */
struct p64_tls_plain {
	uint32_t type;
	uint32_t plain;
	enum p64_tls_kind kind;
};

/*
 * The offset types: TPREL16 is a signed 16-bit offset, so it is the plain TOC16 with no TOC base, and so on.
 *
 * It is read-only and lives for the whole run.
 */
static const struct p64_tls_plain p64_tls_plain_types[] = {
	{ ZC_R_PPC64_TPREL16, ZC_R_PPC64_TOC16, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_LO, ZC_R_PPC64_ADDR16_LO, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HI, ZC_R_PPC64_ADDR16_HI, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HA, ZC_R_PPC64_ADDR16_HA, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_DS, ZC_R_PPC64_TOC16_DS, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_LO_DS, ZC_R_PPC64_TOC16_LO_DS, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HIGHER, ZC_R_PPC64_ADDR16_HIGHER, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HIGHERA, ZC_R_PPC64_ADDR16_HIGHERA, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HIGHEST, ZC_R_PPC64_ADDR16_HIGHEST, P64_TLS_TPREL },
	{ ZC_R_PPC64_TPREL16_HIGHESTA, ZC_R_PPC64_ADDR16_HIGHESTA, P64_TLS_TPREL },
	{ ZC_R_PPC64_DTPREL16, ZC_R_PPC64_TOC16, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_LO, ZC_R_PPC64_ADDR16_LO, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HI, ZC_R_PPC64_ADDR16_HI, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HA, ZC_R_PPC64_ADDR16_HA, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_DS, ZC_R_PPC64_TOC16_DS, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_LO_DS, ZC_R_PPC64_TOC16_LO_DS, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HIGHER, ZC_R_PPC64_ADDR16_HIGHER, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HIGHERA, ZC_R_PPC64_ADDR16_HIGHERA, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HIGHEST, ZC_R_PPC64_ADDR16_HIGHEST, P64_TLS_DTPREL },
	{ ZC_R_PPC64_DTPREL16_HIGHESTA, ZC_R_PPC64_ADDR16_HIGHESTA, P64_TLS_DTPREL }
};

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

static int p64_lk_needs_toc(uint32_t type);
static int p64_lk_needs_slot(uint32_t type);
static enum p64_tls_kind p64_tls_classify(uint32_t type, uint32_t *plain);
static int p64_in_section(const struct lk_reloc_site *site, unsigned before, unsigned after);
static int p64_local_entry_offset(const struct lk_symbol *symbol, unsigned *offset);
static int p64_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p64_tls_kind kind);
static int p64_find_sibling(const struct lk_reloc_site *site, uint32_t *index);
static int p64_tls_call_scan(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int p64_ie_form(uint32_t instruction, uint32_t *dform, int *is_ds);
static int p64_write_half(struct lk_ctx *ctx, const struct lk_reloc_site *site, unsigned char *place, uint32_t plain, int64_t base, int64_t addend);
static int p64_tls_scan(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p64_tls_kind kind);
static int p64_tls_apply(struct lk_ctx *ctx, const struct lk_reloc_site *site, enum p64_tls_kind kind, uint32_t plain);
static int p64_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int p64_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void p64_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The relocation part of the 64-bit PowerPC linker.
 *
 * A static executable is linked: the absolute, PC-relative, TOC-relative and global-offset-table types are made
 * (the TOC base, .TOC., lies 0x8000 bytes into .got, and the GOT types read the symbol's slot there), a branch goes
 * to the local entry point its symbol's st_other gives, and every thread-local access is rewritten to local-exec:
 * the offset types are written as they are and the general-dynamic, local-dynamic and initial-exec sequences have
 * their instructions replaced ([ELFV2] 3.7.4).  The dynamic outputs, the call stubs of the procedure linkage
 * table and the types that only a dynamic linker writes are refused with a diagnostic.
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
	0,
	0,
	NULL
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
 * Tells whether a relocation type reads the TOC base.
 */
static int
p64_lk_needs_toc(
	uint32_t type)
{
	/* The TOC itself, the TOC-relative halves and the halves of the global offset table, which are counted from the TOC base. */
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

	/* Every other type counts from nothing in the table. */
	return 0;
}

/*
 * Tells whether a relocation type reads the symbol's slot in the global offset table.
 */
static int
p64_lk_needs_slot(
	uint32_t type)
{
	/* The halves of the slot's offset from the TOC base. */
	switch (type) {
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

	/* Every other type names the symbol itself. */
	return 0;
}

/*
 * Finds the group of a thread-local relocation type and, for the offsets, the plain type that has the same field.
 *
 * Returns P64_TLS_NONE for a type that is not one of the groups this linker rewrites or computes (a type that
 * is not thread-local at all, or a thread-local one it refuses); *plain is 0 then.
 */
static enum p64_tls_kind
p64_tls_classify(
	uint32_t type,
	uint32_t *plain)
{
	size_t index;

	/* The offsets, which are written as they are into the field of a plain type. */
	*plain = 0;
	for (index = 0; index < ZC_COUNTOF(p64_tls_plain_types); index++) {
		if (p64_tls_plain_types[index].type == type) {
			*plain = p64_tls_plain_types[index].plain;
			return p64_tls_plain_types[index].kind;
		}
	}

	/* The instruction sequences of the three access models, which are rewritten to local-exec. */
	switch (type) {
	case ZC_R_PPC64_GOT_TLSGD16_HA:
		return P64_TLS_GD_HA;

	case ZC_R_PPC64_GOT_TLSGD16_LO:
		return P64_TLS_GD_LO;

	case ZC_R_PPC64_TLSGD:
		return P64_TLS_GD_CALL;

	case ZC_R_PPC64_GOT_TLSLD16_HA:
		return P64_TLS_LD_HA;

	case ZC_R_PPC64_GOT_TLSLD16_LO:
		return P64_TLS_LD_LO;

	case ZC_R_PPC64_TLSLD:
		return P64_TLS_LD_CALL;

	case ZC_R_PPC64_GOT_TPREL16_HA:
		return P64_TLS_IE_HA;

	case ZC_R_PPC64_GOT_TPREL16_LO_DS:
	case ZC_R_PPC64_GOT_TPREL16_DS:
		return P64_TLS_IE_LOAD;

	case ZC_R_PPC64_TLS:
		return P64_TLS_IE_USE;

	default:
		break;
	}

	/* Not a group of this part. */
	return P64_TLS_NONE;
}

/*
 * Tells whether the bytes [offset - before, offset + after) of the relocation's field lie inside its section: 1 or 0.
 */
static int
p64_in_section(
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
 * Reads the local entry point offset a symbol's st_other gives.
 *
 * The three high bits of st_other say how far past the global entry point the local entry point is: 0 and 1
 * mean it is the same point, 2 to 6 mean 4, 8, 16, 32 and 64 bytes ([ELFV2] 3.4.1), and 7 is reserved.  A
 * symbol the linker did not read from an input object (undefined, shared or made by the linker) has none.
 *
 * Returns 0 with *offset, or -1 for the reserved value.
 */
static int
p64_local_entry_offset(
	const struct lk_symbol *symbol,
	unsigned *offset)
{
	const struct zc_obj_symbol *entry;
	unsigned code;

	/* A symbol without a definition in an input object has no local entry point. */
	*offset = 0;
	if (symbol == NULL)
		return 0;
	if (symbol->state != LK_SYM_DEFINED)
		return 0;
	if (symbol->file == NULL || symbol->file->kind != LK_FILE_OBJECT)
		return 0;

	/* The input object's own symbol keeps the st_other the assembler wrote. */
	entry = zc_obj_symbol_at(symbol->file->object, symbol->object_symbol);
	code = ((unsigned)entry->other >> 5) & 7U;
	if (code == 7U)
		return -1;

	/* 2 is 4 bytes, and each step doubles it; 0 and 1 are the global entry point itself. */
	if (code >= 2U)
		*offset = (1U << code) >> 2 << 2;

	/* The offset is known. */
	return 0;
}

/*
 * Checks that a thread-local symbol is named only by the thread-local relocations, and they only name such a symbol.
 *
 * The local-dynamic group names the module, so any symbol will do there.  Returns 0, or -1 after a diagnostic.
 */
static int
p64_check_thread_local(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p64_tls_kind kind)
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
	if (kind == P64_TLS_LD_HA || kind == P64_TLS_LD_LO || kind == P64_TLS_LD_CALL)
		return 0;
	if (site->reloc->type == ZC_R_PPC64_NONE)
		return 0;

	/* A symbol is thread-local by its type, or by the section it names (a section's own symbol). */
	symbol_is_tls = 0;
	if (symbol->type == ZC_STT_TLS)
		symbol_is_tls = 1;
	if (symbol->section != NULL && (symbol->section->section->flags & ZC_SHF_TLS) != 0)
		symbol_is_tls = 1;
	reloc_is_tls = 0;
	if (kind != P64_TLS_NONE)
		reloc_is_tls = 1;
	if (site->reloc->type >= ZC_R_PPC64_TLS && site->reloc->type <= ZC_R_PPC64_TLSLD)
		reloc_is_tls = 1;
	if (site->reloc->type >= ZC_R_PPC64_TPREL16_HIGH && site->reloc->type <= ZC_R_PPC64_DTPREL16_HIGHA)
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
 * Finds the other relocation of the same call: the REL24 beside a TLSGD or TLSLD, or the TLSGD or TLSLD beside a REL24.
 *
 * A call to __tls_get_addr that starts a thread-local sequence has two relocations at the same offset: the one that
 * marks the sequence and the one of the call.  Both assemblers write them next to each other (the marker first), so
 * only the neighbours are looked at.  Returns 1 with *index, or 0.
 */
static int
p64_find_sibling(
	const struct lk_reloc_site *site,
	uint32_t *index)
{
	const struct zc_obj_reloc *other;
	uint32_t count;
	uint32_t position;
	unsigned step;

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
		if (site->reloc->type == ZC_R_PPC64_REL24) {
			if (other->type != ZC_R_PPC64_TLSGD && other->type != ZC_R_PPC64_TLSLD)
				continue;
		} else {
			if (other->type != ZC_R_PPC64_REL24)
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
 * The call is "bl __tls_get_addr" at the place of the relocation, followed by the nop that stands for the
 * restore of the TOC pointer; the sequence is rewritten without the call, so the call's own relocation (the
 * REL24, which consumes itself in p64_lk_scan) is not made.  Returns 0, or -1 after a diagnostic.
 */
static int
p64_tls_call_scan(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	const struct zc_obj_reloc *call;
	const char *name;
	uint32_t index;
	int found;

	/* The instruction is word aligned, and the call and the nop after it lie in the section. */
	if ((site->reloc->offset & 3U) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not word aligned");
	if (p64_in_section(site, 0, 8) == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");

	/* The word after the call is the nop, which the rewrite takes over. */
	if (ppc_get_be32(site->bytes + 4) != P64_NOP)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: no nop after the call");

	/* The sequence has no addend. */
	if (site->reloc->addend != 0)
		return lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");

	/* The call's own relocation sits at the same offset. */
	found = p64_find_sibling(site, &index);
	if (found == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call has no relocation");
	call = zc_vec_at(&site->section->section->relocs, index);
	if (call->symbol == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not to " P64_TLS_GET_ADDR);

	/* It names the function that finds the block. */
	name = site->section->file->symbols[call->symbol]->name;
	if (strcmp(name, P64_TLS_GET_ADDR) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the call is not to " P64_TLS_GET_ADDR);

	/* The call itself is not made: its own relocation consumes itself when the core scans it, before or after this one. */
	return 0;
}

/*
 * Tells how an indexed load or store of the initial-exec sequence becomes the same operation on a displacement.
 *
 * The instruction after "x@tls" is an add (which becomes addi) or an indexed load or store whose index
 * register is the thread pointer; the form with a 16-bit displacement and the same data register and base is the
 * one that takes the offset.  *dform gets that form's opcode word (with the two bits of the DS forms) and
 * *is_ds says whether its displacement is a DS field.  Returns 1, or 0 for any other instruction.
 */
static int
p64_ie_form(
	uint32_t instruction,
	uint32_t *dform,
	int *is_ds)
{
	uint32_t extended;

	/* Only the indexed instructions (primary opcode 31) are rewritten. */
	if ((instruction >> 26) != 31U)
		return 0;

	/* The extended opcode picks the D form or the DS form of the same operation. */
	*is_ds = 0;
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

	case 341U:	/* lwax: lwa, whose DS field keeps the extended opcode 2 */
		*dform = (58UL << 26) | 2U;
		*is_ds = 1;
		return 1;

	case 21U:	/* ldx */
		*dform = 58UL << 26;
		*is_ds = 1;
		return 1;

	case 149U:	/* stdx */
		*dform = 62UL << 26;
		*is_ds = 1;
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
 * plain is the type whose field and rounding the half has (ADDR16_HA, ADDR16_LO, TOC16 and so on, which with no
 * TOC base are the value itself); base and addend make the value.  Returns 0, or -1 after a diagnostic.
 */
static int
p64_write_half(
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
	status = p64_reloc_compute(&input, &value, &field, &message);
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
p64_tls_scan(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p64_tls_kind kind)
{
	uint32_t instruction;
	uint32_t dform;
	int is_ds;
	int status;

	/* Every model but the local-dynamic one needs a symbol this executable defines. */
	if (kind != P64_TLS_LD_HA && kind != P64_TLS_LD_LO && kind != P64_TLS_LD_CALL) {
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "thread-local relocation needs a symbol");
		if (lk_tls_relaxable(ctx, site->symbol) == 0)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(site->symbol));
	}

	/* Each group has its own instructions. */
	switch (kind) {
	case P64_TLS_TPREL:
	case P64_TLS_DTPREL:
		/* A half-word of the offset: only its place must be in the section. */
		if (p64_in_section(site, 0, 2) == 0)
			return lk_reloc_error(ctx, site, "the 2-byte field extends past the end of the section");
		return 0;

	case P64_TLS_GD_HA:
	case P64_TLS_LD_HA:
		/* addis r3, r2, x@got@tlsgd@ha: the instruction is replaced by a nop. */
		if (p64_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc1f0000UL) == 0x3c020000UL)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addis %%rt, %%r2");

	case P64_TLS_GD_LO:
	case P64_TLS_LD_LO:
		/* addi r3, r3 (or another base), x@got@tlsgd@l: the instruction becomes addis r3, r13. */
		if (p64_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000000UL) == 0x38000000UL && ((instruction >> 21) & 31U) == 3U)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addi %%r3");

	case P64_TLS_GD_CALL:
	case P64_TLS_LD_CALL:
		/* The call and its nop. */
		status = p64_tls_call_scan(ctx, site);
		return status;

	case P64_TLS_IE_HA:
		/* addis rt, r2, x@got@tprel@ha: replaced by a nop. */
		if (p64_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc1f0000UL) == 0x3c020000UL)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not addis %%rt, %%r2");

	case P64_TLS_IE_LOAD:
		/* ld rt, x@got@tprel@l(ra): becomes addis rt, r13. */
		if (p64_in_section(site, 2, 2) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes - 2);
		if ((instruction & 0xfc000003UL) == 0xe8000000UL)
			return 0;
		return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not ld");

	case P64_TLS_IE_USE:
		/* The instruction that adds the thread pointer: add, or an indexed load or store. */
		if ((site->reloc->offset & 3U) != 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: the instruction is not word aligned");
		if (p64_in_section(site, 0, 4) == 0)
			return lk_reloc_error(ctx, site, "unrecognized TLS sequence: it does not fit in the section");
		instruction = ppc_get_be32(site->bytes);
		if (p64_ie_form(instruction, &dform, &is_ds) != 0)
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
p64_tls_apply(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	enum p64_tls_kind kind,
	uint32_t plain)
{
	unsigned char *start;
	uint32_t instruction;
	uint32_t dform;
	int64_t tp;
	int64_t addend;
	int is_ds;
	int status;

	/* The symbol's offset from the thread pointer plus the addend: what a local-exec field holds. */
	tp = 0;
	if (site->symbol != NULL)
		tp = lk_tls_tp_offset(ctx, site->value);
	addend = site->reloc->addend;
	start = site->bytes;

	/* Each group computes its own field. */
	switch (kind) {
	case P64_TLS_TPREL:
		/* The offset itself. */
		status = p64_write_half(ctx, site, start, plain, tp, addend);
		return status;

	case P64_TLS_DTPREL:
		/* The offset from the base the local-dynamic sequence leaves in r3. */
		status = p64_write_half(ctx, site, start, plain, tp - P64_TLS_LD_BASE_OFFSET, addend);
		return status;

	case P64_TLS_GD_HA:
	case P64_TLS_LD_HA:
	case P64_TLS_IE_HA:
		/* The first instruction of the sequence is not needed. */
		ppc_put_be32(start - 2, P64_NOP);
		return 0;

	case P64_TLS_GD_LO:
		/* addis r3, r13, x@tprel@ha takes the place of the addi. */
		ppc_put_be32(start - 2, P64_ADDIS_R3_R13);
		status = p64_write_half(ctx, site, start, ZC_R_PPC64_ADDR16_HA, tp, addend);
		return status;

	case P64_TLS_LD_LO:
		/* addis r3, r13, 0: the thread pointer's page, to which the call's nop adds 0x1000. */
		ppc_put_be32(start - 2, P64_ADDIS_R3_R13);
		return 0;

	case P64_TLS_GD_CALL:
		/* The call becomes a nop, and the nop after it adds the low half of the offset. */
		ppc_put_be32(start, P64_NOP);
		ppc_put_be32(start + 4, P64_ADDI_R3_R3);
		status = p64_write_half(ctx, site, start + 6, ZC_R_PPC64_ADDR16_LO, tp, addend);
		return status;

	case P64_TLS_LD_CALL:
		/* The call becomes a nop, and the nop after it adds 0x1000, the distance of the dynamic base from the thread pointer. */
		ppc_put_be32(start, P64_NOP);
		ppc_put_be32(start + 4, P64_ADDI_R3_R3 | (uint32_t)P64_TLS_LD_BASE_OFFSET);
		return 0;

	case P64_TLS_IE_LOAD:
		/* The load of the slot's offset becomes addis rt, r13, x@tprel@ha for the register it loaded. */
		instruction = ppc_get_be32(start - 2);
		ppc_put_be32(start - 2, P64_ADDIS_RT_R13 | (instruction & 0x03e00000UL));
		status = p64_write_half(ctx, site, start, ZC_R_PPC64_ADDR16_HA, tp, addend);
		return status;

	case P64_TLS_IE_USE:
		/* The add of the thread pointer becomes the same operation on the low half of the offset. */
		instruction = ppc_get_be32(start);
		is_ds = 0;
		dform = 0;
		if (p64_ie_form(instruction, &dform, &is_ds) == 0)
			return lk_reloc_error(ctx, site, "unrecognized instruction for the initial-exec TLS sequence");
		ppc_put_be32(start, dform | (instruction & 0x03ff0000UL));
		if (is_ds != 0)
			status = p64_write_half(ctx, site, start + 2, ZC_R_PPC64_TOC16_LO_DS, tp, addend);
		else
			status = p64_write_half(ctx, site, start + 2, ZC_R_PPC64_ADDR16_LO, tp, addend);
		return status;

	default:
		break;
	}

	/* Not a group this part knows; the caller sent a wrong kind. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS apply");
	return -1;
}

/*
 * Checks that a relocation can be made in a static executable and records what it needs.
 *
 * The TOC base and the global offset table are made in .got, so a type that reads them marks the table as
 * referenced and a GOT type reserves the symbol's slot.  Thread-local relocations are all rewritten to local-exec.
 * Returns 0, or -1 after a diagnostic.
 */
static int
p64_lk_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct ppc_reloc_input input;
	enum p64_tls_kind kind;
	uint32_t plain;
	uint32_t partner;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int status;

	/* Only a static executable is linked for now: a dynamic output needs relocations of its own. */
	if (ctx->options->kind != LK_OUTPUT_EXEC)
		return lk_reloc_error(ctx, site, "a dynamic ppc64 output is not supported");

	/* A thread-local symbol only goes with thread-local relocations. */
	kind = p64_tls_classify(site->reloc->type, &plain);
	status = p64_check_thread_local(ctx, site, kind);
	if (status != 0)
		return -1;

	/* The thread-local relocations are rewritten to local-exec. */
	if (kind != P64_TLS_NONE) {
		status = p64_tls_scan(ctx, site, kind);
		return status;
	}

	/* The branch that is the call of a thread-local sequence is not made, whichever of the pair of relocations of the call the core scans first. */
	if (site->reloc->type == ZC_R_PPC64_REL24 && p64_find_sibling(site, &partner) != 0) {
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;
	}

	/* The TOC base lies in .got, which exists as soon as something counts from it. */
	if (p64_lk_needs_toc(site->reloc->type))
		ctx->got_referenced = 1;

	/* A GOT relocation names the slot of its symbol, which holds the symbol's address and so cannot hold an offset from it. */
	if (p64_lk_needs_slot(site->reloc->type)) {
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "a global offset table relocation needs a symbol");
		if (site->reloc->addend != 0)
			return lk_reloc_error(ctx, site, "a global offset table relocation with an addend is not supported");
		lk_got_slot(ctx, site->symbol);
	}

	/* A type the calculation refuses for any value (a dynamic-only type, an unknown type, a thread-local type this part does not make). */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.is_static = 1;
	status = p64_reloc_compute(&input, &value, &field, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Succeeded. */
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
	enum p64_tls_kind kind;
	uint32_t plain;
	uint64_t value;
	enum ppc_field field;
	unsigned field_size;
	unsigned local_entry;
	const char *message;
	int status;

	/* The thread-local relocations rewrite their instructions. */
	kind = p64_tls_classify(site->reloc->type, &plain);
	if (kind != P64_TLS_NONE) {
		status = p64_tls_apply(ctx, site, kind, plain);
		return status;
	}

	/* The inputs of the calculation: the symbol, the place and the addend. */
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;
	input.is_static = 1;

	/* The TOC base is a fixed distance into .got, and a GOT type counts from it to the symbol's slot. */
	if (p64_lk_needs_toc(site->reloc->type))
		input.TOC = lk_got_address(ctx) + P64_TOC_BASE_OFFSET;
	if (p64_lk_needs_slot(site->reloc->type))
		input.G = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));

	/* A branch goes to the local entry point of a function that has one. */
	if (site->reloc->type == ZC_R_PPC64_REL24) {
		status = p64_local_entry_offset(site->symbol, &local_entry);
		if (status != 0)
			return lk_reloc_error(ctx, site, "the symbol `%s' has a reserved local entry point offset", lk_symbol_name(site->symbol));
		input.local_entry_offset = local_entry;
	}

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
