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

#include <stdio.h>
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

/*
 * The name of the function the thread-local sequences call to find a block, in the form the ABI spells it (the
 * argument is passed in a register), and the name of the same function with its argument on the stack.  The linker
 * removes the call when it rewrites a sequence, so either name stands for the function.
 */
#define I386_TLS_GET_ADDR_REGISTER	"___tls_get_addr"
#define I386_TLS_GET_ADDR_STACK		"__tls_get_addr"

/*
 * How an initial-exec instruction (a move, an add or a subtract of a slot's word) becomes the same operation on an
 * immediate: the bytes that replace its opcode and, when length is 2, its ModRM byte.  The register it names moves
 * from the ModRM reg field to the r/m field.
 */
struct i386_ie_form {
	unsigned char opcode;
	unsigned char modrm;
	unsigned length;	/* how many bytes before the field the new form covers: 1 (opcode only) or 2 */
};

/*
 * The bytes that read the thread pointer: movl %gs:0, %eax.
 *
 * 65 is the GS segment prefix, A1 the MOV eax, moffs32 opcode, and the four zero bytes that follow are an absolute
 * offset of 0 inside the GS segment.
 */
static const unsigned char i386_load_thread_pointer[6] = {
	0x65, 0xa1, 0x00, 0x00, 0x00, 0x00
};

/*
 * The text of a relocation number the table of names does not know, "R_386_<n>".
 *
 * It is made by i386_reloc_name and used by the diagnostic that asked for it, so a single buffer is enough.
 */
static char i386_unknown_name[32];

/*
 * The relocation types the linker names in its diagnostics, in the form the psABI spells them.
 */
static const struct {
	uint32_t type;
	const char *name;
} i386_reloc_names[] = {
	{ ZC_R_386_NONE, "R_386_NONE" },
	{ ZC_R_386_32, "R_386_32" },
	{ ZC_R_386_PC32, "R_386_PC32" },
	{ ZC_R_386_GOT32, "R_386_GOT32" },
	{ ZC_R_386_GOT32X, "R_386_GOT32X" },
	{ ZC_R_386_PLT32, "R_386_PLT32" },
	{ ZC_R_386_COPY, "R_386_COPY" },
	{ ZC_R_386_GLOB_DAT, "R_386_GLOB_DAT" },
	{ ZC_R_386_JUMP_SLOT, "R_386_JUMP_SLOT" },
	{ ZC_R_386_RELATIVE, "R_386_RELATIVE" },
	{ ZC_R_386_GOTOFF, "R_386_GOTOFF" },
	{ ZC_R_386_GOTPC, "R_386_GOTPC" },
	{ ZC_R_386_TLS_TPOFF, "R_386_TLS_TPOFF" },
	{ ZC_R_386_TLS_IE, "R_386_TLS_IE" },
	{ ZC_R_386_TLS_GOTIE, "R_386_TLS_GOTIE" },
	{ ZC_R_386_TLS_LE, "R_386_TLS_LE" },
	{ ZC_R_386_TLS_GD, "R_386_TLS_GD" },
	{ ZC_R_386_TLS_LDM, "R_386_TLS_LDM" },
	{ ZC_R_386_16, "R_386_16" },
	{ ZC_R_386_PC16, "R_386_PC16" },
	{ ZC_R_386_8, "R_386_8" },
	{ ZC_R_386_PC8, "R_386_PC8" },
	{ ZC_R_386_TLS_GD_32, "R_386_TLS_GD_32" },
	{ ZC_R_386_TLS_GD_PUSH, "R_386_TLS_GD_PUSH" },
	{ ZC_R_386_TLS_GD_CALL, "R_386_TLS_GD_CALL" },
	{ ZC_R_386_TLS_GD_POP, "R_386_TLS_GD_POP" },
	{ ZC_R_386_TLS_LDM_32, "R_386_TLS_LDM_32" },
	{ ZC_R_386_TLS_LDM_PUSH, "R_386_TLS_LDM_PUSH" },
	{ ZC_R_386_TLS_LDM_CALL, "R_386_TLS_LDM_CALL" },
	{ ZC_R_386_TLS_LDM_POP, "R_386_TLS_LDM_POP" },
	{ ZC_R_386_TLS_LDO_32, "R_386_TLS_LDO_32" },
	{ ZC_R_386_TLS_IE_32, "R_386_TLS_IE_32" },
	{ ZC_R_386_TLS_LE_32, "R_386_TLS_LE_32" },
	{ ZC_R_386_TLS_DTPMOD32, "R_386_TLS_DTPMOD32" },
	{ ZC_R_386_TLS_DTPOFF32, "R_386_TLS_DTPOFF32" },
	{ ZC_R_386_TLS_TPOFF32, "R_386_TLS_TPOFF32" },
	{ ZC_R_386_SIZE32, "R_386_SIZE32" },
	{ ZC_R_386_TLS_GOTDESC, "R_386_TLS_GOTDESC" },
	{ ZC_R_386_TLS_DESC_CALL, "R_386_TLS_DESC_CALL" },
	{ ZC_R_386_TLS_DESC, "R_386_TLS_DESC" },
	{ ZC_R_386_IRELATIVE, "R_386_IRELATIVE" }
};

/* The two passes of the linker's relocation part and the writing of a PLT entry (a call stub the linker's core asks the target for). */
static int i386_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void i386_lk_write_call_stub(const struct lk_ctx *ctx, unsigned char *stub, uint64_t stub_address, uint64_t got_slot_address);
static const char *i386_reloc_name(uint32_t type);
static int i386_field_in_section(const struct lk_reloc_site *site, unsigned before, unsigned after);
static int i386_write_field(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint64_t value, unsigned size);
static int i386_needs_symbol(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int i386_is_tls_relocation(uint32_t type);
static int i386_check_thread_local(struct lk_ctx *ctx, const struct lk_reloc_site *site);
static int i386_gd_sequence(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint32_t *call_index, unsigned *before);
static int i386_ldm_sequence(struct lk_ctx *ctx, const struct lk_reloc_site *site, uint32_t *call_index);
static int i386_tls_call(struct lk_ctx *ctx, const struct lk_reloc_site *site, const char *kind, uint32_t *call_index);
static int i386_ie_form(const struct lk_reloc_site *site, struct i386_ie_form *form);
static void i386_ie_rewrite(unsigned char *field, const struct i386_ie_form *form, uint32_t value);
static void i386_rewrite_gd_to_le(unsigned char *start, uint32_t offset);
static void i386_rewrite_ld_to_le(unsigned char *start);
static int i386_scan_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_apply_tls(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_scan_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_scan_pc(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_apply_data(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_apply_pc(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int i386_is_absolute_symbol(const struct lk_symbol *symbol);

/*
 * The relocation part of i386 for the linker.
 *
 * A static executable gets the absolute and PC-relative types, the types that read the global offset table (a slot per
 * symbol, filled with the symbol's address) and every thread-local model, which becomes local-exec (the sequences are
 * rewritten around their fields; a slot holds the offset only for an initial-exec load of an unfamiliar form).
 *
 * A position-independent executable or a shared object gets the same types with the run-time relocations the loader
 * understands: R_386_RELATIVE for an address bound here and R_386_32 for a name found at run time in a data word, a slot
 * of the table per name for the GOT types, a PLT entry (a jump through the symbol's slot, 16 bytes) for a call to a name
 * found at run time, and the general-dynamic and local-dynamic thread-local models through R_386_TLS_DTPMOD32 and
 * R_386_TLS_DTPOFF32.  R_386_TLS_TPOFF is never made (the loader does not process it), so an initial-exec access works
 * only where it becomes a constant.
 *
 * The PLT entry names its slot by the distance from the start of the table, which %ebx holds in position-independent code,
 * so the entry is written through the call stub hook, which is given the link and can ask for the table's address.
 *
 * Values referenced: [I386ABI] 1.0, 4.4.1 (Table 4.9: R_386_RELATIVE 8, GLOB_DAT 6, JMP_SLOT 7, 32 1,
 * TLS_TPOFF 14, TLS_DTPMOD32 35, TLS_DTPOFF32 36) and 4.4.3 (the PLT entry is 16 bytes).
 */
const struct lk_target_ops i386_lk_target_ops = {
	&zc_target_i386,
	i386_lk_scan,
	i386_lk_apply,
	I386_PLT_ENTRY_SIZE,
	NULL,
	8,
	6,
	7,
	1,
	14,
	35,
	36,
	0,
	0xcc,
	I386_PLT_ENTRY_SIZE,
	i386_lk_write_call_stub,
	0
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
	case ZC_R_386_GOT32X:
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
 * Checks that a relocation can be made in the output and records what it needs: a slot of the table, a PLT entry, a run-time relocation.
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
	uint32_t type;
	int status;
	int pic;
	int run_time;

	/* A thread-local symbol belongs to the thread-local relocations, and they to it. */
	status = i386_check_thread_local(ctx, site);
	if (status != 0)
		return -1;

	/* Each kind of relocation reserves what it needs. */
	type = site->reloc->type;
	pic = lk_output_is_pic(ctx);
	switch (type) {
	case ZC_R_386_NONE:
		/* Does nothing, so it uses no symbol: both passes skip it. */
		lk_reloc_consume(ctx, site->section, site->reloc_index);
		return 0;

	case ZC_R_386_32:
		/* A word with an address: the loader must add the base or look the name up in a position-independent output. */
		status = i386_scan_data(ctx, site);
		return status;

	case ZC_R_386_16:
	case ZC_R_386_PC16:
	case ZC_R_386_8:
	case ZC_R_386_PC8:
		/* A static executable has no run-time relocation; a position-independent output cannot hold so small an address. */
		if (pic != 0)
			return lk_reloc_error(ctx, site, "%s cannot be used in a position-independent output; recompile with -fPIC", i386_reloc_name(type));
		return 0;

	case ZC_R_386_PC32:
	case ZC_R_386_PLT32:
		/* The place-relative kinds go through the PLT when the name is found at run time. */
		status = i386_scan_pc(ctx, site);
		return status;

	case ZC_R_386_GOT32:
	case ZC_R_386_GOT32X:
		/* The offset of the symbol's slot: the slot must exist, and its symbol must be named. */
		status = i386_needs_symbol(ctx, site);
		if (status != 0)
			return -1;

		/* Without a base register (ModRM mod=00, rm=101), GOT32X computes an absolute slot address and is invalid in PIC. */
		if (type == ZC_R_386_GOT32X && pic != 0 && site->reloc->offset >= 1U && site->bytes != NULL && (site->bytes[-1] & 0xc7U) == 0x05U)
			return lk_reloc_error(ctx, site, "R_386_GOT32X without a base register cannot be used in a position-independent output");
		lk_got_slot(ctx, site->symbol);
		return 0;

	case ZC_R_386_GOTOFF:
		/* The distance to the start of the table: the table must exist, and a name found at run time has no distance a link can know. */
		ctx->got_referenced = 1;
		if (pic != 0 && site->symbol != NULL) {
			run_time = lk_symbol_is_dynamic(ctx, site->symbol);
			if (run_time != 0)
				return lk_reloc_error(ctx, site, "%s against the run-time symbol `%s'; recompile with -fPIC", i386_reloc_name(type), lk_symbol_name(site->symbol));
		}
		return 0;

	case ZC_R_386_GOTPC:
		/* The distance from the place to the table: the table must exist. */
		ctx->got_referenced = 1;
		return 0;

	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_GD:
	case ZC_R_386_TLS_LDM:
	case ZC_R_386_TLS_LDO_32:
	case ZC_R_386_TLS_IE_32:
	case ZC_R_386_TLS_LE_32:
		/* The thread-local kinds. */
		status = i386_scan_tls(ctx, site);
		return status;

	default:
		break;
	}

	/* Every other type is refused for the reason the arithmetic gives (a dynamic-only type, a rewrite this link does not know, an unknown number). */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.is_static = 1;
	status = i386_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s (%s)", message, i386_reloc_name(type));

	/* The arithmetic knows the type but this part does not handle it. */
	return lk_reloc_error(ctx, site, "unsupported relocation %s", i386_reloc_name(type));
}

/*
 * Computes one relocation and writes it into the output image, or makes its run-time relocation.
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
	uint32_t type;
	int status;

	/* The thread-local kinds rewrite instructions or use the thread pointer's offset. */
	type = site->reloc->type;
	switch (type) {
	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_GD:
	case ZC_R_386_TLS_LDM:
	case ZC_R_386_TLS_LDO_32:
	case ZC_R_386_TLS_IE_32:
	case ZC_R_386_TLS_LE_32:
		status = i386_apply_tls(ctx, site);
		return status;

	case ZC_R_386_32:
		/* S + A, or the run-time relocation of a word. */
		status = i386_apply_data(ctx, site);
		return status;

	case ZC_R_386_PC32:
	case ZC_R_386_PLT32:
		/* S + A - P, or L + A - P for a call through the PLT. */
		status = i386_apply_pc(ctx, site);
		return status;

	default:
		break;
	}

	/* The inputs of the calculation: the symbol, the place and the addend. */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;
	input.is_static = 1;

	/* The kinds that name the global offset table read the address of its start, and GOT32/GOT32X the address of the symbol's slot. */
	if (type == ZC_R_386_GOT32 || type == ZC_R_386_GOT32X || type == ZC_R_386_GOTOFF || type == ZC_R_386_GOTPC)
		input.GOT = lk_got_address(ctx);
	if (type == ZC_R_386_GOT32 || type == ZC_R_386_GOT32X)
		input.G = lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol));

	/* Without a base register (ModRM mod=00, rm=101), R_386_GOT32X computes G + A instead of G + A - GOT. */
	if (type == ZC_R_386_GOT32X && site->reloc->offset >= 1U && (site->bytes[-1] & 0xc7U) == 0x05U)
		input.GOT = 0;

	/* The calculation, which refuses a value the field cannot hold. */
	status = i386_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* The relocation that writes nothing is done. */
	if (field_size == 0)
		return 0;

	/* Writes the field. */
	status = i386_write_field(ctx, site, value, field_size);
	return status;
}

/*
 * Writes one entry of the procedure linkage table: jmp *slot(%ebx), then padding.
 *
 * FF /4 is JMP r/m32 and ModRM A3 (mod 10, reg 4, r/m 011) makes the operand the word at %ebx plus a 32-bit
 * displacement.  Position-independent code keeps the start of the global offset table in %ebx before a call through the
 * PLT, so the displacement is the slot's distance from that start; the ten bytes that follow are int3, never reached.
 */
static void
i386_lk_write_call_stub(
	const struct lk_ctx *ctx,
	unsigned char *stub,
	uint64_t stub_address,
	uint64_t got_slot_address)
{
	uint64_t distance;

	ZC_UNUSED_PARAMETER(stub_address);

	/* The jump through the slot, named from the start of the table. */
	stub[0] = 0xff;
	stub[1] = 0xa3;
	distance = got_slot_address - lk_got_address(ctx);
	zc_put_le(stub + 2, distance, 4);

	/* The rest of the entry stops the processor. */
	memset(stub + 6, 0xcc, I386_PLT_ENTRY_SIZE - 6);
}

/*
 * Records the run-time relocation an absolute word needs.
 *
 * A static executable keeps every address as the link made it.  In a position-independent output an address bound here
 * is made by the loader adding the base, and a name found at run time by the loader looking it up; a read-only place
 * cannot be patched.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_scan_data(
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

	/* An absolute value, or a name that resolves to 0, needs no help from the loader. */
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	absolute = i386_is_absolute_symbol(symbol);
	if (absolute != 0)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0)
		return 0;

	/* The loader must add the base or look the name up, which needs a place it may write. */
	if (lk_section_is_writable(site->section) == 0)
		return lk_reloc_error(ctx, site, "R_386_32 against `%s' in a read-only section would need a text relocation; recompile with -fPIC", symbol->name);
	lk_reserve_dynamic(ctx, 1);

	/* Succeeded. */
	return 0;
}

/*
 * Records the PLT entry a place-relative relocation needs.
 *
 * A name bound at link time is reached directly.  A call through the PLT to a name found at run time gets the symbol's
 * entry; the entry jumps through %ebx, so only a relocation made for position-independent code (R_386_PLT32) may use
 * it.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_scan_pc(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct lk_symbol *symbol;
	uint32_t type;
	int dynamic;

	/* A name bound at link time is reached directly. */
	type = site->reloc->type;
	symbol = site->symbol;
	if (symbol == NULL)
		return 0;
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	if (dynamic == 0)
		return 0;

	/* A call to a name found at run time goes through the symbol's PLT entry. */
	if (type == ZC_R_386_PLT32) {
		lk_plt_entry(ctx, symbol);
		return 0;
	}

	/* Code that does not keep the table's start in %ebx cannot reach the entry, and there is no copy relocation for data. */
	return lk_reloc_error(ctx, site, "%s against the run-time symbol `%s'; recompile with -fPIC", i386_reloc_name(type), symbol->name);
}

/*
 * Writes an absolute word, S + A, or makes the loader do it.
 *
 * The loader adds the base to an address bound here (R_386_RELATIVE) and looks a run-time name up (R_386_32).  A target
 * whose relocations have no addend field keeps the addend in the word, so the word is written by the relocation's own
 * call.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_apply_data(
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

	/* The value every case writes when it is known at link time. */
	value = site->value + (uint64_t)site->reloc->addend;
	symbol = site->symbol;

	/* A static executable writes the address as it is. */
	pic = lk_output_is_pic(ctx);
	if (pic == 0) {
		status = i386_write_field(ctx, site, value, 4);
		return status;
	}

	/* An absolute value or a name that resolves to 0 is written as it is in any output. */
	absolute = 0;
	if (symbol != NULL)
		absolute = i386_is_absolute_symbol(symbol);
	if (symbol == NULL || absolute != 0) {
		status = i386_write_field(ctx, site, value, 4);
		return status;
	}
	dynamic = lk_symbol_is_dynamic(ctx, symbol);
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (dynamic == 0 && local == 0) {
		status = i386_write_field(ctx, site, value, 4);
		return status;
	}

	/* The field must lie inside the section it belongs to. */
	status = i386_field_in_section(site, 0, 4);
	if (status == 0)
		return lk_reloc_error(ctx, site, "the 4-byte field extends past the end of the section");

	/* A name found at run time: the loader writes it, the word holds the addend. */
	if (dynamic != 0) {
		status = lk_emit_dynamic(ctx, site->place, i386_lk_target_ops.dyn_abs64, symbol, site->reloc->addend);
		return status;
	}

	/* A definition here: the loader adds the base to the address written. */
	status = lk_emit_dynamic(ctx, site->place, i386_lk_target_ops.dyn_relative, NULL, (int64_t)(value & I386_RELOC_MASK32));
	return status;
}

/*
 * Writes a place-relative field: S + A - P, or L + A - P for a call through the PLT.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_apply_pc(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct i386_reloc_input input;
	struct lk_symbol *symbol;
	uint64_t value;
	unsigned field_size;
	const char *message;
	int status;

	/* The address the relocation goes to: the symbol, or its PLT entry when it has one. */
	symbol = site->symbol;
	memset(&input, 0, sizeof(input));
	input.type = site->reloc->type;
	input.S = site->value;
	input.P = site->place;
	input.A = site->reloc->addend;
	input.is_static = 1;
	if (symbol != NULL && lk_has_plt_entry(symbol) != 0)
		input.S = lk_plt_entry_address(ctx, lk_symbol_plt_index(symbol));

	/* The calculation, with the entry's address standing for the symbol's. */
	status = i386_reloc_compute(&input, &value, &field_size, &message);
	if (status != 0)
		return lk_reloc_error(ctx, site, "%s", message);

	/* Writes the field. */
	status = i386_write_field(ctx, site, value, field_size);
	return status;
}

/*
 * Tells whether a symbol has an address that does not depend on where the output is loaded: 1 or 0.
 */
static int
i386_is_absolute_symbol(
	const struct lk_symbol *symbol)
{
	/* A symbol of an absolute section index. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section == NULL)
		return 1;

	/* The linker's own symbols (even one with no section, the start of the headers) are places in the image, so they move with the load address. */
	return 0;
}

/*
 * The text of a relocation type for a diagnostic: "R_386_PC32"; "R_386_<n>" for a number the table does not list.
 */
static const char *
i386_reloc_name(
	uint32_t type)
{
	size_t index;

	/* The numbers the psABI names. */
	for (index = 0;
	     index < ZC_COUNTOF(i386_reloc_names);
	     index++) {
		if (i386_reloc_names[index].type == type)
			return i386_reloc_names[index].name;
	}

	/* Any other number is written as it is. */
	sprintf(i386_unknown_name, "R_386_%lu", (unsigned long)type);
	return i386_unknown_name;
}

/*
 * Tells whether the bytes [offset - before, offset + after) of the relocation's field lie inside its section: 1 or 0.
 */
static int
i386_field_in_section(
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
 * Writes a relocated field of size bytes, least significant first, after checking that it lies inside its section.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_write_field(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint64_t value,
	unsigned size)
{
	int inside;

	/* The field must lie inside the section it belongs to. */
	inside = i386_field_in_section(site, 0, size);
	if (inside == 0)
		return lk_reloc_error(ctx, site, "the %u-byte field extends past the end of the section", size);

	/* Stores the low bytes, least significant first. */
	zc_put_le(site->bytes, value, size);

	/* Succeeded. */
	return 0;
}

/*
 * The relocation must name a symbol.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_needs_symbol(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site)
{
	/* Symbol number 0 names none. */
	if (site->symbol != NULL)
		return 0;

	/* The kind computes from a symbol's place. */
	return lk_reloc_error(ctx, site, "%s needs a symbol", i386_reloc_name(site->reloc->type));
}

/*
 * Tells whether a relocation type belongs to the thread-local models: 1 or 0.
 */
static int
i386_is_tls_relocation(
	uint32_t type)
{
	/* The models of [TLS] 4. */
	switch (type) {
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
		return 1;

	default:
		break;
	}

	/* An ordinary relocation. */
	return 0;
}

/*
 * Checks that a thread-local symbol is named only by the thread-local relocations, and they only name such a symbol.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_check_thread_local(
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
	if (type == ZC_R_386_TLS_LDM)
		return 0;
	if (type == ZC_R_386_NONE)
		return 0;
	reloc_is_tls = i386_is_tls_relocation(type);

	/* A thread-local model against an ordinary symbol. */
	if (reloc_is_tls != 0 && symbol_is_tls == 0)
		return lk_reloc_error(ctx, site, "%s against the symbol `%s', which is not thread-local", i386_reloc_name(type), symbol->name);

	/* An ordinary relocation against a thread-local symbol. */
	if (reloc_is_tls == 0 && symbol_is_tls != 0)
		return lk_reloc_error(ctx, site, "%s against the thread-local symbol `%s'", i386_reloc_name(type), symbol->name);

	/* They agree. */
	return 0;
}

/*
 * Checks the general-dynamic sequence around a field and finds the relocation of its call.
 *
 * Two forms are made by the compilers: leal x@tlsgd(,%ebx,1), %eax (8D 04 1D, then the field) and
 * leal x@tlsgd(%ebx), %eax (8D 83, then the field) with a nop after the call.  Both go on with
 * call ___tls_get_addr@PLT: E8 and its 4-byte field, whose relocation is at the field's offset + 5.
 * Either form is 12 bytes; *before is how many of them precede the field (3 or 2).
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_gd_sequence(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint32_t *call_index,
	unsigned *before)
{
	static const unsigned char scaled[3] = { 0x8d, 0x04, 0x1d };
	static const unsigned char based[2] = { 0x8d, 0x83 };
	const unsigned char *bytes;
	int inside;
	int status;

	/* The scaled form: the lea's 3 bytes, the field and the 5-byte call. */
	bytes = site->bytes;
	*before = 0;
	inside = i386_field_in_section(site, 3, 9);
	if (inside != 0 && memcmp(bytes - 3, scaled, sizeof(scaled)) == 0)
		*before = 3;

	/* The based form: the lea's 2 bytes, the field, the 5-byte call and a nop. */
	if (*before == 0) {
		inside = i386_field_in_section(site, 2, 10);
		if (inside != 0 && memcmp(bytes - 2, based, sizeof(based)) == 0 && bytes[9] == 0x90)
			*before = 2;
	}
	if (*before == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS GD sequence");

	/* The call follows the field. */
	if (bytes[4] != 0xe8)
		return lk_reloc_error(ctx, site, "unrecognized TLS GD sequence");

	/* The call's field has its own relocation, against ___tls_get_addr. */
	status = i386_tls_call(ctx, site, "GD", call_index);
	return status;
}

/*
 * Checks the local-dynamic sequence around a field and finds the relocation of its call.
 *
 * The sequence is leal x@tlsldm(%ebx), %eax (8D 83, then the field) and call ___tls_get_addr@PLT: 11 bytes,
 * whose call's field has a relocation at the field's offset + 5.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_ldm_sequence(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	uint32_t *call_index)
{
	static const unsigned char based[2] = { 0x8d, 0x83 };
	const unsigned char *bytes;
	int inside;
	int status;

	/* The sequence runs from 2 bytes before the field to 9 bytes after it. */
	bytes = site->bytes;
	inside = i386_field_in_section(site, 2, 9);
	if (inside == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS LD sequence: it does not fit in the section");

	/* leal x@tlsldm(%ebx), %eax before the field, and the call's opcode after it. */
	if (memcmp(bytes - 2, based, sizeof(based)) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS LD sequence");
	if (bytes[4] != 0xe8)
		return lk_reloc_error(ctx, site, "unrecognized TLS LD sequence");

	/* The call's field has its own relocation, against ___tls_get_addr. */
	status = i386_tls_call(ctx, site, "LD", call_index);
	return status;
}

/*
 * Finds the relocation of the call of a general-dynamic or local-dynamic sequence and checks that it calls ___tls_get_addr.
 *
 * kind is "GD" or "LD" for the diagnostics.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_tls_call(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	const char *kind,
	uint32_t *call_index)
{
	const struct zc_obj_reloc *call;
	const char *name;

	/* The call's displacement is the 4 bytes after its opcode, which follows this field. */
	call = lk_reloc_at(site->section, site->reloc->offset + 5U, call_index);
	if (call == NULL)
		return lk_reloc_error(ctx, site, "unrecognized TLS %s sequence: the call has no relocation", kind);

	/* The relocation of a call to a function: PC-relative, through the PLT or not. */
	if (call->type != ZC_R_386_PLT32 && call->type != ZC_R_386_PC32)
		return lk_reloc_error(ctx, site, "unrecognized TLS %s sequence: the call has a relocation of another kind", kind);

	/* It names the function that finds the block. */
	if (call->symbol == 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS %s sequence: the call is not to " I386_TLS_GET_ADDR_REGISTER, kind);
	name = site->section->file->symbols[call->symbol]->name;
	if (strcmp(name, I386_TLS_GET_ADDR_REGISTER) != 0 && strcmp(name, I386_TLS_GET_ADDR_STACK) != 0)
		return lk_reloc_error(ctx, site, "unrecognized TLS %s sequence: the call is not to " I386_TLS_GET_ADDR_REGISTER, kind);

	/* The sequence is the one the compiler writes. */
	return 0;
}

/*
 * Tells whether the instruction around an initial-exec field is a move, an add or a subtract of the slot's word, and how it becomes the same
 * operation on an immediate.
 *
 * The absolute type (TLS_IE) names the slot by an absolute address (ModRM mod 00 r/m 101, or the A1 form of a load into eax);
 * the others name it by a 32-bit displacement from a register (mod 10, any base but the SIB escape 100).
 * Returns 1 with *form filled, or 0.
 */
static int
i386_ie_form(
	const struct lk_reloc_site *site,
	struct i386_ie_form *form)
{
	unsigned char opcode;
	unsigned char modrm;
	unsigned char reg;
	uint32_t type;
	int inside;

	/* The short form of a load into eax: A1 and an absolute address; it becomes movl $imm, %eax (B8). */
	type = site->reloc->type;
	if (type == ZC_R_386_TLS_IE) {
		inside = i386_field_in_section(site, 1, 4);
		if (inside != 0 && site->bytes[-1] == 0xa1) {
			form->length = 1;
			form->opcode = 0xb8;
			form->modrm = 0;
			return 1;
		}
	}

	/* The opcode and the ModRM byte come right before the field. */
	inside = i386_field_in_section(site, 2, 4);
	if (inside == 0)
		return 0;
	opcode = site->bytes[-2];
	modrm = site->bytes[-1];

	/* The slot's address mode. */
	if (type == ZC_R_386_TLS_IE) {
		if ((modrm & 0xc7) != 0x05)
			return 0;
	} else {
		if ((modrm & 0xc0) != 0x80)
			return 0;
		if ((modrm & 0x07) == 0x04)
			return 0;
	}

	/* The register the instruction names stays the register of the new form, which names it in the r/m field. */
	reg = (unsigned char)((modrm >> 3) & 0x07);
	form->length = 2;

	/* 8B is MOV r32, r/m32 and becomes C7 /0 (MOV r/m32, imm32); 03 is ADD r32, r/m32 and becomes 81 /0; 2B is SUB r32, r/m32 and becomes 81 /5. */
	switch (opcode) {
	case 0x8b:
		form->opcode = 0xc7;
		form->modrm = (unsigned char)(0xc0 | reg);
		return 1;

	case 0x03:
		form->opcode = 0x81;
		form->modrm = (unsigned char)(0xc0 | reg);
		return 1;

	case 0x2b:
		form->opcode = 0x81;
		form->modrm = (unsigned char)(0xe8 | reg);
		return 1;

	default:
		break;
	}

	/* Some other instruction: the slot stays. */
	return 0;
}

/*
 * Rewrites an initial-exec instruction to the same operation on the immediate value.
 */
static void
i386_ie_rewrite(
	unsigned char *field,
	const struct i386_ie_form *form,
	uint32_t value)
{
	/* The replaced opcode, and the ModRM byte when the form has one. */
	if (form->length == 1) {
		field[-1] = form->opcode;
	} else {
		field[-2] = form->opcode;
		field[-1] = form->modrm;
	}

	/* The immediate takes the place of the slot's address. */
	zc_put_le(field, value, 4);
}

/*
 * Rewrites a general-dynamic sequence of 12 bytes to local-exec.
 *
 * The sequence becomes movl %gs:0, %eax (65 A1 and a zero address) and subl $offset, %eax (81 E8: 81 /5 with
 * register eax), where offset is the positive distance below the thread pointer.
 */
static void
i386_rewrite_gd_to_le(
	unsigned char *start,
	uint32_t offset)
{
	/* The thread pointer is loaded into eax. */
	memcpy(start, i386_load_thread_pointer, sizeof(i386_load_thread_pointer));

	/* The symbol's address is the thread pointer less the distance. */
	start[6] = 0x81;
	start[7] = 0xe8;
	zc_put_le(start + 8, offset, 4);
}

/*
 * Rewrites a local-dynamic sequence of 11 bytes to local-exec.
 *
 * The sequence becomes the load of the thread pointer into eax, a nop and leal 0(%esi,%eiz), %esi
 * (8D 74 26 00: ModRM 74 selects a SIB byte and a one-byte displacement, SIB 26 has base esi and no index, the
 * displacement is 0), which pad it to the length of the original sequence.
 */
static void
i386_rewrite_ld_to_le(
	unsigned char *start)
{
	/* The thread pointer is loaded into eax. */
	memcpy(start, i386_load_thread_pointer, sizeof(i386_load_thread_pointer));

	/* The padding. */
	start[6] = 0x90;
	start[7] = 0x8d;
	start[8] = 0x74;
	start[9] = 0x26;
	start[10] = 0x00;
}

/*
 * Records the needs of a thread-local relocation.
 *
 * An executable's own accesses all become local-exec: the sequences are rewritten, and only an initial-exec load of an
 * unfamiliar form keeps a slot of the global offset table, which holds the constant offset.  A shared object's accesses
 * stay general-dynamic and local-dynamic: a pair of slots (R_386_TLS_DTPMOD32 and R_386_TLS_DTPOFF32) for a symbol and
 * one for the module.  An executable that reaches a symbol of another module keeps the general-dynamic sequence too.
 * Initial-exec and local-exec accesses to a name the loader must place would need R_386_TLS_TPOFF, which it does not
 * process, so they are refused.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_scan_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct i386_ie_form form;
	struct lk_symbol *symbol;
	uint32_t type;
	uint32_t call_index;
	unsigned before;
	int relaxable;
	int rewritable;
	int shared;
	int local;
	int status;

	/* Every model but the local-dynamic one (which names the module only) needs a symbol. */
	type = site->reloc->type;
	symbol = site->symbol;
	shared = lk_output_is_shared(ctx);
	if (type != ZC_R_386_TLS_LDM) {
		status = i386_needs_symbol(ctx, site);
		if (status != 0)
			return -1;
	}

	/* Each model has its own rules. */
	switch (type) {
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_LE_32:
		/* A constant offset from the thread pointer: only an executable's own symbol has one. */
		if (shared != 0)
			return lk_reloc_error(ctx, site, "local-exec TLS in a shared object (%s against `%s')", i386_reloc_name(type), lk_symbol_name(symbol));
		relaxable = lk_tls_relaxable(ctx, symbol);
		if (relaxable == 0)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(symbol));
		return 0;

	case ZC_R_386_TLS_LDO_32:
		/* An offset in the block of this output: the symbol must be defined and bind here. */
		local = lk_symbol_is_local_definition(ctx, symbol);
		if (local == 0)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(symbol));
		return 0;

	case ZC_R_386_TLS_GD:
		/* A symbol of this executable: the sequence becomes a fixed offset, so its call is not made. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		if (relaxable != 0) {
			status = i386_gd_sequence(ctx, site, &call_index, &before);
			if (status != 0)
				return -1;
			if (site->reloc->addend != 0)
				return lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");
			lk_reloc_consume(ctx, site->section, call_index);
			return 0;
		}

		/* A static executable has no loader to place any other symbol. */
		if (ctx->options->kind == LK_OUTPUT_EXEC)
			return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(symbol));

		/* Anywhere else the sequence stays and the loader fills a pair of slots. */
		lk_tls_gd_slots(ctx, symbol);
		return 0;

	case ZC_R_386_TLS_LDM:
		/* An executable keeps its own block at a fixed offset: the sequence is rewritten. */
		if (shared == 0) {
			status = i386_ldm_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			if (site->reloc->addend != 0)
				return lk_reloc_error(ctx, site, "unexpected addend in TLS sequence");
			lk_reloc_consume(ctx, site->section, call_index);
			return 0;
		}

		/* A shared object asks the loader for its own module. */
		lk_tls_ld_slots(ctx);
		return 0;

	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_IE_32:
		/* The offset is a constant only for an executable's own symbol; the loader cannot place any other. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		if (relaxable == 0) {
			if (ctx->options->kind == LK_OUTPUT_EXEC)
				return lk_reloc_error(ctx, site, "the thread-local symbol `%s' is not defined in this output", lk_symbol_name(symbol));
			return lk_reloc_error(ctx, site, "initial-exec TLS (%s against `%s') needs a relocation the run-time loader does not process; use the general-dynamic model", i386_reloc_name(type), lk_symbol_name(symbol));
		}

		/* The load becomes a constant when it has a usual form. */
		rewritable = i386_ie_form(site, &form);
		if (rewritable != 0)
			return 0;

		/* The slot of the offset holds the negative one; the positive offset of IE_32 has no slot. */
		if (type == ZC_R_386_TLS_IE_32)
			return lk_reloc_error(ctx, site, "unrecognized instruction of %s", i386_reloc_name(type));
		lk_tls_ie_slot(ctx, symbol);
		return 0;

	default:
		break;
	}

	/* Not a kind this part knows; the caller sent a wrong number. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS scan");
	return -1;
}

/*
 * Applies a thread-local relocation, rewriting the instructions around it when it relaxes.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
i386_apply_tls(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	struct i386_ie_form form;
	struct lk_symbol *symbol;
	uint32_t type;
	uint32_t call_index;
	uint64_t value;
	uint64_t slot;
	int64_t offset;
	unsigned before;
	int rewritable;
	int relaxable;
	int shared;
	int status;

	/* The symbol's offset from the thread pointer, below it, plus the addend: what a local-exec field holds. */
	type = site->reloc->type;
	symbol = site->symbol;
	shared = lk_output_is_shared(ctx);
	offset = 0;
	if (type != ZC_R_386_TLS_LDM && shared == 0)
		offset = lk_tls_tp_offset(ctx, site->value);

	/* Each model computes its own field. */
	switch (type) {
	case ZC_R_386_TLS_LE:
		/* The offset from the thread pointer plus the addend. */
		value = (uint64_t)(offset + site->reloc->addend);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	case ZC_R_386_TLS_LDO_32:
		/* A shared object's block is addressed from its own start (less the target's bias, which i386 has none of); an executable's is the thread pointer's offset (the local-dynamic base is the thread pointer itself once rewritten). */
		if (shared != 0)
			value = lk_tls_dtp_offset(ctx, site->value) + (uint64_t)site->reloc->addend - (uint64_t)ctx->ops->tls_dtv_bias;
		else
			value = (uint64_t)(offset + site->reloc->addend);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	case ZC_R_386_TLS_LE_32:
		/* The same distance counted downward from the thread pointer, plus the addend. */
		value = (uint64_t)(-offset + site->reloc->addend);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	case ZC_R_386_TLS_GD:
		/* A symbol of this executable: the 12 bytes become the thread pointer minus the distance. */
		relaxable = lk_tls_relaxable(ctx, symbol);
		if (relaxable != 0) {
			status = i386_gd_sequence(ctx, site, &call_index, &before);
			if (status != 0)
				return -1;
			i386_rewrite_gd_to_le(site->bytes - before, (uint32_t)(0U - (uint32_t)offset));
			return 0;
		}

		/* Otherwise the sequence stays and the field is the distance of the pair of slots from the table's start. */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_gd_index(symbol));
		value = slot + (uint64_t)site->reloc->addend - lk_got_address(ctx);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	case ZC_R_386_TLS_LDM:
		/* An executable: the 11 bytes become the load of the thread pointer. */
		if (shared == 0) {
			status = i386_ldm_sequence(ctx, site, &call_index);
			if (status != 0)
				return -1;
			i386_rewrite_ld_to_le(site->bytes - 2);
			return 0;
		}

		/* A shared object: the field is the distance of the module's pair of slots from the table's start. */
		slot = lk_got_slot_address(ctx, ctx->tls_ld_index);
		value = slot + (uint64_t)site->reloc->addend - lk_got_address(ctx);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_IE_32:
		/* A load of the usual form becomes an immediate: the slot would hold the offset (the distance below the thread pointer, for IE_32). */
		rewritable = i386_ie_form(site, &form);
		if (rewritable != 0) {
			value = (uint64_t)(offset + site->reloc->addend);
			if (type == ZC_R_386_TLS_IE_32)
				value = (uint64_t)(-offset + site->reloc->addend);
			i386_ie_rewrite(site->bytes, &form, (uint32_t)value);
			return 0;
		}

		/* Otherwise the field points at the slot that holds the offset: by its address, or by its distance from the table's start. */
		slot = lk_got_slot_address(ctx, lk_symbol_tls_ie_index(site->symbol));
		value = slot + (uint64_t)site->reloc->addend;
		if (type == ZC_R_386_TLS_GOTIE)
			value = slot + (uint64_t)site->reloc->addend - lk_got_address(ctx);
		status = i386_write_field(ctx, site, value, 4);
		return status;

	default:
		break;
	}

	/* Not a kind this part knows; the caller sent a wrong number. */
	zc_internal_error(__FILE__, __LINE__, "a relocation that is not thread-local reached the TLS apply");
	return -1;
}
