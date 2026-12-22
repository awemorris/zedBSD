/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 instruction decoder of the zedBSD objdump command: the
 * instructions of RV64GC (the base integer instructions and the M, A, F, D,
 * Zicsr, Zifencei and C extensions) and the privileged instructions sret,
 * mret, wfi and sfence.vma.  It writes the spelling the zedBSD assembler
 * reads: the ABI names of the registers (a0, sp, ra, fa0), decimal numbers
 * for the immediates and offset(base) for memory, with the short spellings
 * (nop, li, mv, ret, beqz and the others) where the operands take their
 * special values.
 *
 * An instruction is found by its fixed bits in the table of dis-riscv64-
 * tables.c.  A compressed instruction (16 bits) is first expanded into the
 * 32-bit instruction it stands for, which is then read the same way, so it is
 * written under the name of that instruction (the assembler does not know the
 * c. names), and a compressed move is written as mv.
 *
 * A 32-bit word the decoder does not know is written as ".word 0x" and the
 * word, and a 16-bit parcel it does not know (a reserved or illegal
 * compressed instruction, or the first parcel of an instruction longer than 32
 * bits) as ".short 0x" and the parcel.  Only an instruction cut off by the end
 * of the bytes is refused, so that the caller writes its bytes as data.
 */

#include <stddef.h>
#include <stdint.h>

#include "userland/base/objdump/dis.h"
#include "userland/base/objdump/dis-riscv64.h"

/* The number of the register x1, the return address, and of the stack pointer x2. */
#define RV_REG_RA		1
#define RV_REG_SP		2

/* The opcodes the expansion of a compressed instruction builds. */
#define RV_OP_LOAD		0x03U
#define RV_OP_LOAD_FP		0x07U
#define RV_OP_OP_IMM		0x13U
#define RV_OP_STORE		0x23U
#define RV_OP_STORE_FP		0x27U
#define RV_OP_OP		0x33U
#define RV_OP_LUI		0x37U
#define RV_OP_OP_IMM_32		0x1BU
#define RV_OP_OP_32		0x3BU
#define RV_OP_BRANCH		0x63U
#define RV_OP_JALR		0x67U
#define RV_OP_JAL		0x6FU

/* The word of the ebreak instruction. */
#define RV_EBREAK_WORD		0x00100073U

/*
 * Where the text of one instruction is built: the caller's buffer, its size and
 * how much of it is written.  A text that does not fit is cut off.
 */
struct rv_text {
	char *data;		/* the caller's buffer */
	size_t size;		/* its size, which may be 0 */
	size_t length;		/* the bytes written, never more than size - 1 */
	unsigned int operands;	/* how many operands are written, to place the commas */
	int has_reference;	/* the target of a branch, or a PC-relative address, is written (last) */
	uint64_t reference;	/* that address */
};

static int rv_decode(const unsigned char *bytes, size_t length, uint64_t address, char *text, size_t text_size, size_t *consumed, struct objdump_reference *reference);
static int rv_decode_word(uint32_t word, uint64_t address, int compressed, struct rv_text *text);
static int rv_decode_operands(const struct dis_rv_form *form, uint32_t word, uint64_t address, struct rv_text *text);
static int rv_decode_rounding(const struct dis_rv_form *form, uint32_t word, struct rv_text *text);
static int rv_decode_fence(uint32_t word, struct rv_text *text);
static void rv_decode_sfence(uint32_t word, struct rv_text *text);
static void rv_decode_atomic(uint32_t word, struct rv_text *text);
static int rv_decode_alias(const struct dis_rv_form *form, uint32_t word, uint64_t address, int compressed, struct rv_text *text);
static int rv_alias_immediate(const struct dis_rv_form *form, uint32_t word, struct rv_text *text);
static int rv_alias_register(const struct dis_rv_form *form, uint32_t word, int compressed, struct rv_text *text);
static int rv_alias_branch(const struct dis_rv_form *form, uint32_t word, uint64_t address, struct rv_text *text);
static int rv_alias_jump(const struct dis_rv_form *form, uint32_t word, uint64_t address, struct rv_text *text);
static int rv_alias_float(const struct dis_rv_form *form, uint32_t word, struct rv_text *text);
static int rv_alias_csr(const struct dis_rv_form *form, uint32_t word, struct rv_text *text);
static int rv_expand_compressed(uint32_t half, uint32_t *word);
static int rv_expand_quadrant0(uint32_t half, uint32_t *word);
static int rv_expand_quadrant1(uint32_t half, uint32_t *word);
static int rv_expand_quadrant2(uint32_t half, uint32_t *word);
static int rv_expand_arithmetic(uint32_t half, uint32_t *word);
static uint32_t rv_encode_r(uint32_t opcode, uint32_t funct3, uint32_t funct7, uint32_t rd, uint32_t rs1, uint32_t rs2);
static uint32_t rv_encode_i(uint32_t opcode, uint32_t funct3, uint32_t rd, uint32_t rs1, int64_t immediate);
static uint32_t rv_encode_s(uint32_t opcode, uint32_t funct3, uint32_t rs1, uint32_t rs2, int64_t immediate);
static uint32_t rv_encode_b(uint32_t funct3, uint32_t rs1, uint32_t rs2, int64_t immediate);
static uint32_t rv_encode_j(uint32_t rd, int64_t immediate);
static uint32_t rv_encode_u(uint32_t opcode, uint32_t rd, uint32_t immediate);
static uint32_t rv_field(uint32_t word, unsigned int high, unsigned int low);
static int64_t rv_sign_extend(uint64_t value, unsigned int width);
static int64_t rv_immediate_i(uint32_t word);
static int64_t rv_immediate_s(uint32_t word);
static int64_t rv_immediate_b(uint32_t word);
static int64_t rv_immediate_j(uint32_t word);
static const char *rv_csr_name(unsigned int number);
static void rv_text_string(struct rv_text *text, const char *string);
static void rv_text_char(struct rv_text *text, char character);
static void rv_text_decimal(struct rv_text *text, uint64_t value);
static void rv_text_signed(struct rv_text *text, int64_t value);
static void rv_text_hex(struct rv_text *text, uint64_t value);
static void rv_text_hex_digits(struct rv_text *text, uint32_t value, unsigned int digits);
static void rv_text_separator(struct rv_text *text);
static void rv_text_integer(struct rv_text *text, unsigned int number);
static void rv_text_float(struct rv_text *text, unsigned int number);
static void rv_text_immediate(struct rv_text *text, int64_t value);
static void rv_text_memory(struct rv_text *text, int64_t offset, unsigned int base);
static void rv_text_base(struct rv_text *text, unsigned int base);
static void rv_text_target(struct rv_text *text, uint64_t target);
static void rv_text_csr(struct rv_text *text, unsigned int number);
static void rv_text_set(struct rv_text *text, const char *mnemonic);
static void rv_text_data(struct rv_text *text, const char *directive, uint32_t value, unsigned int digits);

/*
 * The decoder of riscv64 code.
 */
const struct objdump_disassembler objdump_disassembler_riscv64 = {
	"riscv64",
	rv_decode
};

/*
 * Reads one instruction and writes its text.
 *
 * The first two bits of the first byte give the length: 11 is a 32-bit
 * instruction (unless bits 4:2 are 111, which starts an instruction of 48 bits
 * or more), anything else is a compressed instruction of 16 bits.  An
 * instruction needs all of its bytes; with fewer the answer is a refusal, so
 * that the caller writes the first byte as data.  An instruction starts on a
 * multiple of 2, so a byte at an odd address is refused as well: it is the
 * rest of an instruction that was cut off.
 *
 * Values referenced: [RVISA] Volume I, chapter "Introduction", the section
 * "Instruction Length Encoding" (bits 1:0 not 11 for 16 bits, bits 4:2 not 111
 * for 32 bits, bits 5:0 = 011111 for 48 bits, bits 6:0 = 0111111 for 64 bits),
 * and chapter "RV32I Base Integer Instruction Set", the requirement that
 * instructions are aligned to 2 bytes.
 */
static int
rv_decode(
	const unsigned char *bytes,
	size_t length,
	uint64_t address,
	char *text,
	size_t text_size,
	size_t *consumed,
	struct objdump_reference *reference)
{
	struct rv_text out;
	uint32_t word;
	uint32_t half;
	int status;

	/* Starts with an empty text, which stays a valid string whatever happens, and names no address. */
	out.data = text;
	out.size = text_size;
	out.length = 0;
	out.operands = 0;
	out.has_reference = 0;
	out.reference = 0;
	if (text_size > 0)
		text[0] = '\0';

	if (reference != NULL)
		reference->has_address = 0;

	/* Refuses the end of the bytes. */
	if (length < 1) {
		*consumed = 1;
		return -1;
	}

	/* Refuses an address that is not a multiple of 2, where no instruction starts. */
	if ((address & 1U) != 0) {
		*consumed = 1;
		return -1;
	}

	/* A compressed instruction, or the first parcel of a longer instruction, takes two bytes. */
	if ((bytes[0] & 0x03U) != 0x03U || (bytes[0] & 0x1CU) == 0x1CU) {
		/* Refuses a parcel cut off by the end of the bytes. */
		if (length < 2) {
			*consumed = 1;
			return -1;
		}

		half = (uint32_t)bytes[0];
		half |= (uint32_t)bytes[1] << 8;
		*consumed = 2;

		/* A parcel that starts a longer instruction is not read; each of its parcels is written as data. */
		if ((bytes[0] & 0x03U) == 0x03U) {
			rv_text_data(&out, ".short", half, 4);
			return 0;
		}

		/* Expands the compressed instruction and reads the result; a reserved or illegal one is written as data. */
		status = rv_expand_compressed(half, &word);
		if (status == 0)
			status = rv_decode_word(word, address, 1, &out);

		if (status != 0) {
			out.length = 0;
			out.operands = 0;
			out.has_reference = 0;
			if (text_size > 0)
				text[0] = '\0';

			rv_text_data(&out, ".short", half, 4);
		}

		/* Succeeded: the compressed instruction, or its parcel as data, is in the text with the address it names. */
		if (reference != NULL) {
			reference->has_address = out.has_reference;
			reference->address = out.reference;
		}

		return 0;
	}

	/* Refuses a 32-bit instruction cut off by the end of the bytes. */
	if (length < 4) {
		*consumed = 1;
		return -1;
	}

	/* Reads the word in little-endian order. */
	word = (uint32_t)bytes[0];
	word |= (uint32_t)bytes[1] << 8;
	word |= (uint32_t)bytes[2] << 16;
	word |= (uint32_t)bytes[3] << 24;

	/* An instruction takes four bytes whether or not it is known. */
	*consumed = 4;

	/* Decodes the word, and writes it as data when it is not an instruction this decoder knows. */
	status = rv_decode_word(word, address, 0, &out);
	if (status != 0) {
		out.length = 0;
		out.operands = 0;
		out.has_reference = 0;
		if (text_size > 0)
			text[0] = '\0';

		rv_text_data(&out, ".word", word, 8);
	}

	/* Succeeded: the instruction, or the word as data, is in the text with the address it names. */
	if (reference != NULL) {
		reference->has_address = out.has_reference;
		reference->address = out.reference;
	}

	return 0;
}

/*
 * Finds a 32-bit word in the table of instructions and writes it.  Returns 0,
 * or -1 when the word is not an instruction that is known.  The flag says that
 * the word is the expansion of a compressed instruction.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32/64G Instruction Set
 * Listings", the table of the opcode map (the fixed bits of every instruction).
 */
static int
rv_decode_word(
	uint32_t word,
	uint64_t address,
	int compressed,
	struct rv_text *text)
{
	const struct dis_rv_form *form;
	int status;

	/* Finds the first row whose fixed bits are the word's. */
	form = dis_rv_forms;
	while (form->mnemonic != NULL) {
		if ((word & form->mask) == form->match)
			break;

		form++;
	}

	/* Refuses a word that no row fits. */
	if (form->mnemonic == NULL)
		return -1;

	/* Writes the short spelling when the operands have special values. */
	status = rv_decode_alias(form, word, address, compressed, text);
	if (status != 0)
		return 0;

	/* Writes the instruction with its operands. */
	status = rv_decode_operands(form, word, address, text);

	/* Reports whether the operands were readable. */
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is written. */
	return 0;
}

/*
 * Writes the name and the operands of an instruction by the format of its
 * row.  Returns 0, or -1 when a field holds a reserved value.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Base Instruction Formats" (R, I, S, B, U and J types), the
 * section "Immediate Encoding Variants", and the chapters "RV64I Base Integer
 * Instruction Set", "M", "A", "F", "D" and "Zicsr" for the operand order of each
 * instruction.
 */
static int
rv_decode_operands(
	const struct dis_rv_form *form,
	uint32_t word,
	uint64_t address,
	struct rv_text *text)
{
	unsigned int rd;
	unsigned int rs1;
	unsigned int rs2;
	int status;

	/* The register fields every format picks from. */
	rd = rv_field(word, 11, 7);
	rs1 = rv_field(word, 19, 15);
	rs2 = rv_field(word, 24, 20);

	/* Refuses a reserved rounding mode before anything is written. */
	if (form->rounding != DIS_RV_RM_NONE && dis_rv_rounding_modes[rv_field(word, 14, 12)] == NULL)
		return -1;

	/* The fences take their sets from fields that need checking before the name is written. */
	if (form->format == DIS_RV_FMT_FENCE)
		return rv_decode_fence(word, text);

	/* Starts with the name. */
	rv_text_set(text, form->mnemonic);

	/* Writes the operands in the order of the format. */
	switch (form->format) {
	case DIS_RV_FMT_NONE:
		break;

	case DIS_RV_FMT_R:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		rv_text_separator(text);
		rv_text_integer(text, rs2);
		break;

	case DIS_RV_FMT_I:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		rv_text_immediate(text, rv_immediate_i(word));
		break;

	case DIS_RV_FMT_SHIFT:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		rv_text_immediate(text, (int64_t)rv_field(word, 25, 20));
		break;

	case DIS_RV_FMT_LOAD:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_memory(text, rv_immediate_i(word), rs1);
		break;

	case DIS_RV_FMT_FLOAD:
		rv_text_separator(text);
		rv_text_float(text, rd);
		rv_text_memory(text, rv_immediate_i(word), rs1);
		break;

	case DIS_RV_FMT_STORE:
		rv_text_separator(text);
		rv_text_integer(text, rs2);
		rv_text_memory(text, rv_immediate_s(word), rs1);
		break;

	case DIS_RV_FMT_FSTORE:
		rv_text_separator(text);
		rv_text_float(text, rs2);
		rv_text_memory(text, rv_immediate_s(word), rs1);
		break;

	case DIS_RV_FMT_BRANCH:
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		rv_text_separator(text);
		rv_text_integer(text, rs2);
		rv_text_separator(text);
		rv_text_target(text, address + (uint64_t)rv_immediate_b(word));
		break;

	case DIS_RV_FMT_UPPER:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_immediate(text, (int64_t)rv_field(word, 31, 12));
		break;

	case DIS_RV_FMT_JAL:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_target(text, address + (uint64_t)rv_immediate_j(word));
		break;

	case DIS_RV_FMT_JALR:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_memory(text, rv_immediate_i(word), rs1);
		break;

	case DIS_RV_FMT_AMO:
		rv_decode_atomic(word, text);
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs2);
		rv_text_base(text, rs1);
		break;

	case DIS_RV_FMT_LR:
		rv_decode_atomic(word, text);
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_base(text, rs1);
		break;

	case DIS_RV_FMT_FR:
		rv_text_separator(text);
		rv_text_float(text, rd);
		rv_text_separator(text);
		rv_text_float(text, rs1);
		rv_text_separator(text);
		rv_text_float(text, rs2);
		break;

	case DIS_RV_FMT_FR1:
		rv_text_separator(text);
		rv_text_float(text, rd);
		rv_text_separator(text);
		rv_text_float(text, rs1);
		break;

	case DIS_RV_FMT_FMA:
		rv_text_separator(text);
		rv_text_float(text, rd);
		rv_text_separator(text);
		rv_text_float(text, rs1);
		rv_text_separator(text);
		rv_text_float(text, rs2);
		rv_text_separator(text);
		rv_text_float(text, rv_field(word, 31, 27));
		break;

	case DIS_RV_FMT_FCMP:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_float(text, rs1);
		rv_text_separator(text);
		rv_text_float(text, rs2);
		break;

	case DIS_RV_FMT_X_F:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_float(text, rs1);
		break;

	case DIS_RV_FMT_F_X:
		rv_text_separator(text);
		rv_text_float(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		break;

	case DIS_RV_FMT_SFENCE:
		rv_decode_sfence(word, text);
		break;

	case DIS_RV_FMT_CSR:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_csr(text, rv_field(word, 31, 20));
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		break;

	case DIS_RV_FMT_CSRI:
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_csr(text, rv_field(word, 31, 20));
		rv_text_immediate(text, (int64_t)rs1);
		break;

	default:
		return -1;
	}

	/* Writes the rounding mode after the operands, when the instruction has one. */
	status = rv_decode_rounding(form, word, text);

	/* Succeeded: reports whether the rounding mode was readable. */
	return status;
}

/*
 * Writes the rounding mode of a floating-point instruction when it is not the
 * default of the row.  Returns 0, or -1 for a reserved mode.
 *
 * Values referenced: [RVISA] Volume I, chapter "F" Standard Extension, the
 * section "Floating-Point Control and Status Register", the table "Rounding mode
 * encoding" (rm field, bits 14:12).
 */
static int
rv_decode_rounding(
	const struct dis_rv_form *form,
	uint32_t word,
	struct rv_text *text)
{
	unsigned int mode;

	/* An instruction without a rounding mode has nothing to add. */
	if (form->rounding == DIS_RV_RM_NONE)
		return 0;

	mode = rv_field(word, 14, 12);

	/* A mode that is not in the table is reserved. */
	if (dis_rv_rounding_modes[mode] == NULL)
		return -1;

	/* The dynamic mode is the default of most instructions and is not written. */
	if (form->rounding == DIS_RV_RM_DYNAMIC && mode == 7)
		return 0;

	/* The nearest-even mode is the default of the exact conversions and is not written. */
	if (form->rounding == DIS_RV_RM_EXACT && mode == 0)
		return 0;

	rv_text_separator(text);
	rv_text_string(text, dis_rv_rounding_modes[mode]);

	/* Succeeded: the mode is written. */
	return 0;
}

/*
 * Writes fence with its sets of predecessors and successors.  The fm field must
 * be 0 (the other fence, fence.tso, has a row of its own) and neither set may
 * be empty (an empty successor set is the pause hint, which has a row of its
 * own).  A fence of every set is written without operands.  Returns 0, or -1.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Memory Ordering Instructions" (fm in bits 31:28, pred in
 * bits 27:24 and succ in bits 23:20, the bits i, o, r and w from the high bit to
 * the low one) and the encoding of FENCE.TSO and of the pause hint.
 */
static int
rv_decode_fence(
	uint32_t word,
	struct rv_text *text)
{
	unsigned int predecessors;
	unsigned int successors;
	unsigned int bit;
	static const char letters[4] = { 'w', 'r', 'o', 'i' };

	predecessors = rv_field(word, 27, 24);
	successors = rv_field(word, 23, 20);

	/* Refuses an fm field that is not 0 and the sets that name nothing. */
	if (rv_field(word, 31, 28) != 0 || predecessors == 0 || successors == 0)
		return -1;

	rv_text_set(text, "fence");

	/* A fence of every set is the bare name. */
	if (predecessors == 15 && successors == 15)
		return 0;

	/* Writes the predecessors, the highest bit (i) first, as the letters i, o, r and w. */
	rv_text_separator(text);
	for (bit = 4;
	     bit > 0;
	     bit--) {
		if ((predecessors & (1U << (bit - 1))) != 0)
			rv_text_char(text, letters[bit - 1]);
	}

	/* Writes the successors the same way. */
	rv_text_separator(text);
	for (bit = 4;
	     bit > 0;
	     bit--) {
		if ((successors & (1U << (bit - 1))) != 0)
			rv_text_char(text, letters[bit - 1]);
	}

	/* Succeeded: the fence is written. */
	return 0;
}

/*
 * Writes the operands of sfence.vma: none when both registers are x0, the
 * address register alone when the address space register is x0, both
 * otherwise.
 *
 * Values referenced: Volume II (Privileged Architecture) of the RISC-V
 * Instruction Set Manual, chapter "Supervisor-Level ISA", the section
 * "Supervisor Memory-Management Fence Instruction" (rs1 the address, rs2 the
 * address space).
 */
static void
rv_decode_sfence(
	uint32_t word,
	struct rv_text *text)
{
	unsigned int rs1;
	unsigned int rs2;

	rs1 = rv_field(word, 19, 15);
	rs2 = rv_field(word, 24, 20);

	/* Writes nothing for the form that flushes everything. */
	if (rs1 == 0 && rs2 == 0)
		return;

	rv_text_separator(text);
	rv_text_integer(text, rs1);

	/* Writes the address space register when it is not x0. */
	if (rs2 != 0) {
		rv_text_separator(text);
		rv_text_integer(text, rs2);
	}
}

/*
 * Adds the ordering suffix of an atomic instruction to its name: .aq, .rl or
 * .aqrl, from the bits 26 and 25.
 *
 * Values referenced: [RVISA] Volume I, chapter "A" Standard Extension for Atomic
 * Instructions, the section "Atomic Memory Operations" (aq in bit 26, rl in bit
 * 25).
 */
static void
rv_decode_atomic(
	uint32_t word,
	struct rv_text *text)
{
	unsigned int acquire;
	unsigned int release;

	acquire = rv_field(word, 26, 26);
	release = rv_field(word, 25, 25);

	/* Writes the suffix of the ordering. */
	if (acquire != 0 && release != 0)
		rv_text_string(text, ".aqrl");
	else if (acquire != 0)
		rv_text_string(text, ".aq");
	else if (release != 0)
		rv_text_string(text, ".rl");
}

/*
 * Writes an instruction in its short spelling when its operands take the
 * special values that have one.  Returns 1 when it was written, and 0 when the
 * instruction has no short spelling for these operands (the caller writes it
 * in full).
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions.
 */
static int
rv_decode_alias(
	const struct dis_rv_form *form,
	uint32_t word,
	uint64_t address,
	int compressed,
	struct rv_text *text)
{
	int status;

	/* The alias group of the row says which of the checks applies. */
	switch (form->alias) {
	case DIS_RV_ALIAS_NONE:
		return 0;

	case DIS_RV_ALIAS_ADDI:
	case DIS_RV_ALIAS_XORI:
	case DIS_RV_ALIAS_SLTIU:
	case DIS_RV_ALIAS_ADDIW:
		status = rv_alias_immediate(form, word, text);
		break;

	case DIS_RV_ALIAS_ADD:
	case DIS_RV_ALIAS_SUB:
	case DIS_RV_ALIAS_SLTU:
		status = rv_alias_register(form, word, compressed, text);
		break;

	case DIS_RV_ALIAS_BEQ:
	case DIS_RV_ALIAS_BNE:
	case DIS_RV_ALIAS_BLT:
	case DIS_RV_ALIAS_BGE:
		status = rv_alias_branch(form, word, address, text);
		break;

	case DIS_RV_ALIAS_JAL:
	case DIS_RV_ALIAS_JALR:
		status = rv_alias_jump(form, word, address, text);
		break;

	case DIS_RV_ALIAS_FSGNJ:
	case DIS_RV_ALIAS_FSGNJN:
	case DIS_RV_ALIAS_FSGNJX:
		status = rv_alias_float(form, word, text);
		break;

	default:
		status = rv_alias_csr(form, word, text);
		break;
	}

	/* Reports whether a short spelling was written. */
	return status;
}

/*
 * The short spellings of the register-immediate instructions: nop, li and mv
 * (addi), not (xori with -1), seqz (sltiu with 1) and sext.w (addiw with 0).
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions (NOP, LI, MV, NOT, SEQZ, SEXT.W).
 */
static int
rv_alias_immediate(
	const struct dis_rv_form *form,
	uint32_t word,
	struct rv_text *text)
{
	unsigned int rd;
	unsigned int rs1;
	int64_t immediate;

	rd = rv_field(word, 11, 7);
	rs1 = rv_field(word, 19, 15);
	immediate = rv_immediate_i(word);

	/* addi: nop, li and mv. */
	if (form->alias == DIS_RV_ALIAS_ADDI) {
		if (rd == 0 && rs1 == 0 && immediate == 0) {
			rv_text_set(text, "nop");
			return 1;
		}

		if (rd != 0 && rs1 == 0) {
			rv_text_set(text, "li");
			rv_text_separator(text);
			rv_text_integer(text, rd);
			rv_text_immediate(text, immediate);
			return 1;
		}

		if (rd != 0 && immediate == 0) {
			rv_text_set(text, "mv");
			rv_text_separator(text);
			rv_text_integer(text, rd);
			rv_text_separator(text);
			rv_text_integer(text, rs1);
			return 1;
		}

		return 0;
	}

	/* xori with -1 is not. */
	if (form->alias == DIS_RV_ALIAS_XORI && immediate == -1) {
		rv_text_set(text, "not");
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		return 1;
	}

	/* sltiu with 1 is seqz. */
	if (form->alias == DIS_RV_ALIAS_SLTIU && immediate == 1) {
		rv_text_set(text, "seqz");
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		return 1;
	}

	/* addiw with 0 is sext.w. */
	if (form->alias == DIS_RV_ALIAS_ADDIW && immediate == 0) {
		rv_text_set(text, "sext.w");
		rv_text_separator(text);
		rv_text_integer(text, rd);
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		return 1;
	}

	/* Every other operand is written in full. */
	return 0;
}

/*
 * The short spellings of the register-register instructions: mv (add from a
 * compressed move), neg (sub from x0) and snez (sltu against x0).
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions (MV, NEG, SNEZ).
 */
static int
rv_alias_register(
	const struct dis_rv_form *form,
	uint32_t word,
	int compressed,
	struct rv_text *text)
{
	unsigned int rd;
	unsigned int rs1;
	unsigned int rs2;
	const char *name;

	rd = rv_field(word, 11, 7);
	rs1 = rv_field(word, 19, 15);
	rs2 = rv_field(word, 24, 20);
	name = NULL;

	/* Chooses the short name. */
	if (form->alias == DIS_RV_ALIAS_ADD) {
		/* Only the compressed move is written as mv; the 32-bit add is left as it is. */
		if (compressed != 0 && rs1 == 0 && rd != 0)
			name = "mv";
	} else if (form->alias == DIS_RV_ALIAS_SUB) {
		if (rs1 == 0)
			name = "neg";
	} else {
		if (rs1 == 0)
			name = "snez";
	}

	/* The operands have no short spelling. */
	if (name == NULL)
		return 0;

	rv_text_set(text, name);
	rv_text_separator(text);
	rv_text_integer(text, rd);
	rv_text_separator(text);
	rv_text_integer(text, rs2);

	/* Succeeded: the short spelling is written. */
	return 1;
}

/*
 * The short spellings of the conditional branches that compare with x0:
 * beqz, bnez, bltz, bgtz, bgez and blez.
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions (BEQZ, BNEZ, BLEZ, BGEZ, BLTZ,
 * BGTZ).
 */
static int
rv_alias_branch(
	const struct dis_rv_form *form,
	uint32_t word,
	uint64_t address,
	struct rv_text *text)
{
	unsigned int rs1;
	unsigned int rs2;
	const char *name;
	unsigned int source;

	rs1 = rv_field(word, 19, 15);
	rs2 = rv_field(word, 24, 20);
	name = NULL;
	source = rs1;

	/* Chooses the short name: a comparison of rs1 with x0, or of x0 with rs2. */
	if (form->alias == DIS_RV_ALIAS_BEQ) {
		if (rs2 == 0)
			name = "beqz";
	} else if (form->alias == DIS_RV_ALIAS_BNE) {
		if (rs2 == 0)
			name = "bnez";
	} else if (form->alias == DIS_RV_ALIAS_BLT) {
		if (rs2 == 0) {
			name = "bltz";
		} else if (rs1 == 0) {
			name = "bgtz";
			source = rs2;
		}
	} else if (form->alias == DIS_RV_ALIAS_BGE) {
		if (rs2 == 0) {
			name = "bgez";
		} else if (rs1 == 0) {
			name = "blez";
			source = rs2;
		}
	}

	/* The operands have no short spelling. */
	if (name == NULL)
		return 0;

	rv_text_set(text, name);
	rv_text_separator(text);
	rv_text_integer(text, source);
	rv_text_separator(text);
	rv_text_target(text, address + (uint64_t)rv_immediate_b(word));

	/* Succeeded: the short spelling is written. */
	return 1;
}

/*
 * The short spellings of the jumps: j (jal with x0), jal and jalr without the
 * register ra, jr and ret.
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions (J, JAL, JR, JALR, RET).
 */
static int
rv_alias_jump(
	const struct dis_rv_form *form,
	uint32_t word,
	uint64_t address,
	struct rv_text *text)
{
	unsigned int rd;
	unsigned int rs1;

	rd = rv_field(word, 11, 7);
	rs1 = rv_field(word, 19, 15);

	/* jal with x0 is j, and with ra it is jal without the register. */
	if (form->alias == DIS_RV_ALIAS_JAL) {
		if (rd == 0)
			rv_text_set(text, "j");
		else if (rd == RV_REG_RA)
			rv_text_set(text, "jal");
		else
			return 0;

		rv_text_separator(text);
		rv_text_target(text, address + (uint64_t)rv_immediate_j(word));
		return 1;
	}

	/* A jalr with an offset has no short spelling. */
	if (rv_immediate_i(word) != 0)
		return 0;

	/* jalr from x0 is jr, and ret when it jumps to ra; with ra it is jalr without the register. */
	if (rd == 0) {
		if (rs1 == RV_REG_RA) {
			rv_text_set(text, "ret");
			return 1;
		}

		rv_text_set(text, "jr");
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		return 1;
	}

	if (rd == RV_REG_RA) {
		rv_text_set(text, "jalr");
		rv_text_separator(text);
		rv_text_integer(text, rs1);
		return 1;
	}

	/* Every other register is written in full. */
	return 0;
}

/*
 * The short spellings of the sign injections of one register with itself:
 * fmv, fneg and fabs, with the .s or .d of the instruction's name.
 *
 * Values referenced: [RVISA] Volume I, chapter "RISC-V Assembly Programmer's
 * Handbook", the table of pseudoinstructions (FMV.S, FNEG.S, FABS.S and the
 * double-precision ones).
 */
static int
rv_alias_float(
	const struct dis_rv_form *form,
	uint32_t word,
	struct rv_text *text)
{
	unsigned int rs1;
	unsigned int rs2;
	const char *name;
	const char *suffix;

	rs1 = rv_field(word, 19, 15);
	rs2 = rv_field(word, 24, 20);

	/* Only a register injected with itself has a short spelling. */
	if (rs1 != rs2)
		return 0;

	/* Chooses the short name, and the .s or .d that follows the long name (fsgnj is 5 letters, fsgnjn and fsgnjx 6). */
	if (form->alias == DIS_RV_ALIAS_FSGNJ) {
		name = "fmv";
		suffix = form->mnemonic + 5;
	} else if (form->alias == DIS_RV_ALIAS_FSGNJN) {
		name = "fneg";
		suffix = form->mnemonic + 6;
	} else {
		name = "fabs";
		suffix = form->mnemonic + 6;
	}

	rv_text_set(text, name);
	rv_text_string(text, suffix);
	rv_text_separator(text);
	rv_text_float(text, rv_field(word, 11, 7));
	rv_text_separator(text);
	rv_text_float(text, rs1);

	/* Succeeded: the short spelling is written. */
	return 1;
}

/*
 * The short spellings of the control and status register instructions that
 * discard their result or read without writing: csrr, csrw, csrs, csrc, csrwi,
 * csrsi and csrci.
 *
 * Values referenced: [RVISA] Volume I, chapter "Zicsr", Control and Status
 * Register Instructions, the table of the pseudoinstructions (CSRR, CSRW, CSRS,
 * CSRC, CSRWI, CSRSI, CSRCI).
 */
static int
rv_alias_csr(
	const struct dis_rv_form *form,
	uint32_t word,
	struct rv_text *text)
{
	unsigned int rd;
	unsigned int rs1;
	unsigned int csr;
	const char *name;

	rd = rv_field(word, 11, 7);
	rs1 = rv_field(word, 19, 15);
	csr = rv_field(word, 31, 20);
	name = NULL;

	/* csrrs that sets no bit is a read, and with no result a set. */
	if (form->alias == DIS_RV_ALIAS_CSRRS) {
		if (rs1 == 0) {
			rv_text_set(text, "csrr");
			rv_text_separator(text);
			rv_text_integer(text, rd);
			rv_text_separator(text);
			rv_text_csr(text, csr);
			return 1;
		}

		if (rd == 0)
			name = "csrs";
	} else if (rd == 0) {
		/* With no result, each of the others is the write, clear or immediate form. */
		if (form->alias == DIS_RV_ALIAS_CSRRW)
			name = "csrw";
		else if (form->alias == DIS_RV_ALIAS_CSRRC)
			name = "csrc";
		else if (form->alias == DIS_RV_ALIAS_CSRRWI)
			name = "csrwi";
		else if (form->alias == DIS_RV_ALIAS_CSRRSI)
			name = "csrsi";
		else
			name = "csrci";
	}

	/* The operands have no short spelling. */
	if (name == NULL)
		return 0;

	rv_text_set(text, name);
	rv_text_separator(text);
	rv_text_csr(text, csr);

	/* The register forms take a register, the immediate forms a 5-bit number. */
	if (form->format == DIS_RV_FMT_CSR) {
		rv_text_separator(text);
		rv_text_integer(text, rs1);
	} else {
		rv_text_immediate(text, (int64_t)rs1);
	}

	/* Succeeded: the short spelling is written. */
	return 1;
}

/*
 * Expands a compressed instruction into the 32-bit instruction it stands for.
 * Returns 0, or -1 when the parcel is reserved or illegal.
 *
 * Values referenced: [RVISA] Volume I, chapter "C" Standard Extension for
 * Compressed Instructions, the section "Compressed 16-bit RVC Instruction
 * Formats" (the quadrant is bits 1:0, the funct3 is bits 15:13).
 */
static int
rv_expand_compressed(
	uint32_t half,
	uint32_t *word)
{
	int status;

	/* The two low bits are the quadrant. */
	switch (half & 3U) {
	case 0:
		status = rv_expand_quadrant0(half, word);
		break;

	case 1:
		status = rv_expand_quadrant1(half, word);
		break;

	default:
		status = rv_expand_quadrant2(half, word);
		break;
	}

	/* Reports whether the parcel was an instruction. */
	return status;
}

/*
 * Expands the compressed instructions of the quadrant 0: the loads and stores
 * through a register of x8 to x15 and the addition of an immediate to the stack
 * pointer.
 *
 * Values referenced: [RVISA] Volume I, chapter "C" Standard Extension for
 * Compressed Instructions, the section "Load and Store Instructions" and
 * "Integer Computational Instructions" (C.ADDI4SPN, C.FLD, C.LW, C.LD, C.FSD,
 * C.SW, C.SD), and the table of the register number encoding of the 3-bit fields
 * (x8 to x15).
 */
static int
rv_expand_quadrant0(
	uint32_t half,
	uint32_t *word)
{
	uint32_t funct3;
	uint32_t rd;
	uint32_t rs1;
	uint32_t offset;
	uint32_t immediate;

	funct3 = rv_field(half, 15, 13);

	/* The registers of the 3-bit fields are x8 to x15. */
	rd = rv_field(half, 4, 2) + 8;
	rs1 = rv_field(half, 9, 7) + 8;

	/* c.addi4spn: addi rd, sp, nzuimm, where the immediate is in bits 12:5 as nzuimm[5:4|9:6|2|3]. */
	if (funct3 == 0) {
		immediate = rv_field(half, 12, 11) << 4;
		immediate |= rv_field(half, 10, 7) << 6;
		immediate |= rv_field(half, 6, 6) << 2;
		immediate |= rv_field(half, 5, 5) << 3;

		/* A zero immediate is reserved, which makes the all-zero parcel illegal. */
		if (immediate == 0)
			return -1;

		*word = rv_encode_i(RV_OP_OP_IMM, 0, rd, RV_REG_SP, (int64_t)immediate);
		return 0;
	}

	/* The reserved funct3. */
	if (funct3 == 4)
		return -1;

	/* The word-sized instructions have the offset bits 5:3 | 2 | 6, the doubleword and double ones 5:3 | 7:6. */
	if (funct3 == 2 || funct3 == 6) {
		offset = rv_field(half, 12, 10) << 3;
		offset |= rv_field(half, 6, 6) << 2;
		offset |= rv_field(half, 5, 5) << 6;
	} else {
		offset = rv_field(half, 12, 10) << 3;
		offset |= rv_field(half, 6, 5) << 6;
	}

	/* c.fld, c.lw and c.ld load; c.fsd, c.sw and c.sd store from rs2 of the field 4:2. */
	if (funct3 == 1)
		*word = rv_encode_i(RV_OP_LOAD_FP, 3, rd, rs1, (int64_t)offset);
	else if (funct3 == 2)
		*word = rv_encode_i(RV_OP_LOAD, 2, rd, rs1, (int64_t)offset);
	else if (funct3 == 3)
		*word = rv_encode_i(RV_OP_LOAD, 3, rd, rs1, (int64_t)offset);
	else if (funct3 == 5)
		*word = rv_encode_s(RV_OP_STORE_FP, 3, rs1, rd, (int64_t)offset);
	else if (funct3 == 6)
		*word = rv_encode_s(RV_OP_STORE, 2, rs1, rd, (int64_t)offset);
	else
		*word = rv_encode_s(RV_OP_STORE, 3, rs1, rd, (int64_t)offset);

	/* Succeeded: the load or store is expanded. */
	return 0;
}

/*
 * Expands the compressed instructions of the quadrant 1: the additions of
 * immediates, the loads of constants, the arithmetic of x8 to x15, the jump
 * and the branches against zero.
 *
 * Values referenced: [RVISA] Volume I, chapter "C" Standard Extension for
 * Compressed Instructions, the sections "Integer Computational Instructions" and
 * "Control Transfer Instructions" (C.NOP, C.ADDI, C.ADDIW, C.LI, C.ADDI16SP,
 * C.LUI, C.J, C.BEQZ, C.BNEZ), and the instruction listing of quadrant 1.
 */
static int
rv_expand_quadrant1(
	uint32_t half,
	uint32_t *word)
{
	uint32_t funct3;
	uint32_t rd;
	uint32_t rs1;
	int64_t immediate;
	int64_t offset;

	funct3 = rv_field(half, 15, 13);
	rd = rv_field(half, 11, 7);

	/* The 6-bit signed immediate of bit 12 and bits 6:2 that most of the quadrant uses. */
	immediate = rv_sign_extend((uint64_t)((rv_field(half, 12, 12) << 5) | rv_field(half, 6, 2)), 6);

	/* c.addi (and c.nop with rd 0 and immediate 0): addi rd, rd, imm. */
	if (funct3 == 0) {
		*word = rv_encode_i(RV_OP_OP_IMM, 0, rd, rd, immediate);
		return 0;
	}

	/* c.addiw: addiw rd, rd, imm; rd 0 is reserved. */
	if (funct3 == 1) {
		if (rd == 0)
			return -1;

		*word = rv_encode_i(RV_OP_OP_IMM_32, 0, rd, rd, immediate);
		return 0;
	}

	/* c.li: addi rd, x0, imm. */
	if (funct3 == 2) {
		*word = rv_encode_i(RV_OP_OP_IMM, 0, rd, 0, immediate);
		return 0;
	}

	/* c.addi16sp (rd 2) and c.lui: the immediate is nzimm[9|4|6|8:7|5] or nzimm[17|16:12], and 0 is reserved. */
	if (funct3 == 3) {
		if (rd == RV_REG_SP) {
			offset = rv_field(half, 12, 12) << 9;
			offset |= rv_field(half, 6, 6) << 4;
			offset |= rv_field(half, 5, 5) << 6;
			offset |= rv_field(half, 4, 3) << 7;
			offset |= rv_field(half, 2, 2) << 5;
			offset = rv_sign_extend((uint64_t)offset, 10);
			if (offset == 0)
				return -1;

			*word = rv_encode_i(RV_OP_OP_IMM, 0, RV_REG_SP, RV_REG_SP, offset);
			return 0;
		}

		if (immediate == 0)
			return -1;

		*word = rv_encode_u(RV_OP_LUI, rd, (uint32_t)immediate & 0xFFFFFU);
		return 0;
	}

	/* The arithmetic of x8 to x15: shifts, andi and the register operations. */
	if (funct3 == 4)
		return rv_expand_arithmetic(half, word);

	/* c.j: jal x0, offset, where the offset is imm[11|4|9:8|10|6|7|3:1|5] of bits 12:2. */
	if (funct3 == 5) {
		offset = rv_field(half, 12, 12) << 11;
		offset |= rv_field(half, 11, 11) << 4;
		offset |= rv_field(half, 10, 9) << 8;
		offset |= rv_field(half, 8, 8) << 10;
		offset |= rv_field(half, 7, 7) << 6;
		offset |= rv_field(half, 6, 6) << 7;
		offset |= rv_field(half, 5, 3) << 1;
		offset |= rv_field(half, 2, 2) << 5;
		offset = rv_sign_extend((uint64_t)offset, 12);
		*word = rv_encode_j(0, offset);
		return 0;
	}

	/* c.beqz and c.bnez: the offset is offset[8|4:3] of bits 12:10 and offset[7:6|2:1|5] of bits 6:2. */
	rs1 = rv_field(half, 9, 7) + 8;
	offset = rv_field(half, 12, 12) << 8;
	offset |= rv_field(half, 11, 10) << 3;
	offset |= rv_field(half, 6, 5) << 6;
	offset |= rv_field(half, 4, 3) << 1;
	offset |= rv_field(half, 2, 2) << 5;
	offset = rv_sign_extend((uint64_t)offset, 9);
	if (funct3 == 6)
		*word = rv_encode_b(0, rs1, 0, offset);
	else
		*word = rv_encode_b(1, rs1, 0, offset);

	/* Succeeded: the branch is expanded. */
	return 0;
}

/*
 * Expands the arithmetic group of the quadrant 1 (funct3 100): c.srli, c.srai,
 * c.andi, and the register operations c.sub, c.xor, c.or, c.and, c.subw and
 * c.addw, all on the registers x8 to x15.
 *
 * Values referenced: [RVISA] Volume I, chapter "C" Standard Extension for
 * Compressed Instructions, the section "Integer Computational Instructions"
 * (C.SRLI, C.SRAI, C.ANDI, C.SUB, C.XOR, C.OR, C.AND, C.SUBW, C.ADDW), and the
 * instruction listing of quadrant 1 (funct3 100).
 */
static int
rv_expand_arithmetic(
	uint32_t half,
	uint32_t *word)
{
	uint32_t operation;
	uint32_t rd;
	uint32_t rs2;
	uint32_t shift;
	int64_t immediate;

	operation = rv_field(half, 11, 10);
	rd = rv_field(half, 9, 7) + 8;
	rs2 = rv_field(half, 4, 2) + 8;
	shift = (rv_field(half, 12, 12) << 5) | rv_field(half, 6, 2);

	/* c.srli: srli rd, rd, shamt; c.srai sets the funct6 bit 4 that makes it arithmetic. */
	if (operation == 0) {
		*word = rv_encode_i(RV_OP_OP_IMM, 5, rd, rd, (int64_t)shift);
		return 0;
	}

	if (operation == 1) {
		*word = rv_encode_i(RV_OP_OP_IMM, 5, rd, rd, (int64_t)(shift | 0x400U));
		return 0;
	}

	/* c.andi: andi rd, rd, imm with a 6-bit signed immediate. */
	if (operation == 2) {
		immediate = rv_sign_extend((uint64_t)shift, 6);
		*word = rv_encode_i(RV_OP_OP_IMM, 7, rd, rd, immediate);
		return 0;
	}

	/* The register operations: bit 12 chooses the 32-bit forms, bits 6:5 the operation. */
	operation = rv_field(half, 6, 5);
	if (rv_field(half, 12, 12) == 0) {
		if (operation == 0)
			*word = rv_encode_r(RV_OP_OP, 0, 0x20, rd, rd, rs2);
		else if (operation == 1)
			*word = rv_encode_r(RV_OP_OP, 4, 0x00, rd, rd, rs2);
		else if (operation == 2)
			*word = rv_encode_r(RV_OP_OP, 6, 0x00, rd, rd, rs2);
		else
			*word = rv_encode_r(RV_OP_OP, 7, 0x00, rd, rd, rs2);

		return 0;
	}

	/* c.subw and c.addw; the other two values of bits 6:5 are reserved. */
	if (operation == 0) {
		*word = rv_encode_r(RV_OP_OP_32, 0, 0x20, rd, rd, rs2);
		return 0;
	}

	if (operation == 1) {
		*word = rv_encode_r(RV_OP_OP_32, 0, 0x00, rd, rd, rs2);
		return 0;
	}

	/* Reserved. */
	return -1;
}

/*
 * Expands the compressed instructions of the quadrant 2: the shift, the loads
 * and stores relative to the stack pointer, the jumps through a register, the
 * move and the addition.
 *
 * Values referenced: [RVISA] Volume I, chapter "C" Standard Extension for
 * Compressed Instructions, the sections "Load and Store Instructions", "Control
 * Transfer Instructions" and "Integer Computational Instructions" (C.SLLI,
 * C.LWSP, C.LDSP, C.FLDSP, C.JR, C.MV, C.EBREAK, C.JALR, C.ADD, C.SWSP, C.SDSP,
 * C.FSDSP), and the instruction listing of quadrant 2.
 */
static int
rv_expand_quadrant2(
	uint32_t half,
	uint32_t *word)
{
	uint32_t funct3;
	uint32_t rd;
	uint32_t rs2;
	uint32_t offset;

	funct3 = rv_field(half, 15, 13);
	rd = rv_field(half, 11, 7);
	rs2 = rv_field(half, 6, 2);

	/* c.slli: slli rd, rd, shamt. */
	if (funct3 == 0) {
		offset = (rv_field(half, 12, 12) << 5) | rs2;
		*word = rv_encode_i(RV_OP_OP_IMM, 1, rd, rd, (int64_t)offset);
		return 0;
	}

	/* c.lwsp: offset[5|4:2|7:6]; rd 0 is reserved. */
	if (funct3 == 2) {
		if (rd == 0)
			return -1;

		offset = rv_field(half, 12, 12) << 5;
		offset |= rv_field(half, 6, 4) << 2;
		offset |= rv_field(half, 3, 2) << 6;
		*word = rv_encode_i(RV_OP_LOAD, 2, rd, RV_REG_SP, (int64_t)offset);
		return 0;
	}

	/* c.fldsp and c.ldsp: offset[5|4:3|8:6]; c.ldsp's rd 0 is reserved. */
	if (funct3 == 1 || funct3 == 3) {
		if (funct3 == 3 && rd == 0)
			return -1;

		offset = rv_field(half, 12, 12) << 5;
		offset |= rv_field(half, 6, 5) << 3;
		offset |= rv_field(half, 4, 2) << 6;
		if (funct3 == 1)
			*word = rv_encode_i(RV_OP_LOAD_FP, 3, rd, RV_REG_SP, (int64_t)offset);
		else
			*word = rv_encode_i(RV_OP_LOAD, 3, rd, RV_REG_SP, (int64_t)offset);

		return 0;
	}

	/* c.swsp: offset[5:2|7:6] of bits 12:7. */
	if (funct3 == 6) {
		offset = (rv_field(half, 12, 9) << 2) | (rv_field(half, 8, 7) << 6);
		*word = rv_encode_s(RV_OP_STORE, 2, RV_REG_SP, rs2, (int64_t)offset);
		return 0;
	}

	/* c.fsdsp and c.sdsp: offset[5:3|8:6] of bits 12:7. */
	if (funct3 == 5 || funct3 == 7) {
		offset = (rv_field(half, 12, 10) << 3) | (rv_field(half, 9, 7) << 6);
		if (funct3 == 5)
			*word = rv_encode_s(RV_OP_STORE_FP, 3, RV_REG_SP, rs2, (int64_t)offset);
		else
			*word = rv_encode_s(RV_OP_STORE, 3, RV_REG_SP, rs2, (int64_t)offset);

		return 0;
	}

	/* funct3 100 with bit 12 clear: c.jr and c.mv. */
	if (rv_field(half, 12, 12) == 0) {
		if (rs2 == 0) {
			/* c.jr: jalr x0, 0(rs1); rs1 0 is reserved. */
			if (rd == 0)
				return -1;

			*word = rv_encode_i(RV_OP_JALR, 0, 0, rd, 0);
			return 0;
		}

		/* c.mv: add rd, x0, rs2. */
		*word = rv_encode_r(RV_OP_OP, 0, 0x00, rd, 0, rs2);
		return 0;
	}

	/* funct3 100 with bit 12 set and rs2 0: c.ebreak (rs1 0) and c.jalr. */
	if (rs2 == 0) {
		if (rd == 0) {
			*word = RV_EBREAK_WORD;
			return 0;
		}

		*word = rv_encode_i(RV_OP_JALR, 0, RV_REG_RA, rd, 0);
		return 0;
	}

	/* c.add: add rd, rd, rs2. */
	*word = rv_encode_r(RV_OP_OP, 0, 0x00, rd, rd, rs2);

	/* Succeeded: the add is expanded. */
	return 0;
}

/*
 * Builds an R-format word: funct7, rs2, rs1, funct3, rd and opcode.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Base Instruction Formats" (R type).
 */
static uint32_t
rv_encode_r(
	uint32_t opcode,
	uint32_t funct3,
	uint32_t funct7,
	uint32_t rd,
	uint32_t rs1,
	uint32_t rs2)
{
	return (funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

/*
 * Builds an I-format word: the 12-bit immediate in bits 31:20.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Base Instruction Formats" (I type).
 */
static uint32_t
rv_encode_i(
	uint32_t opcode,
	uint32_t funct3,
	uint32_t rd,
	uint32_t rs1,
	int64_t immediate)
{
	return (((uint32_t)immediate & 0xFFFU) << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

/*
 * Builds an S-format word: the immediate bits 11:5 in bits 31:25 and 4:0 in
 * bits 11:7.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the sections "Base Instruction Formats" and "Immediate Encoding
 * Variants" (S type).
 */
static uint32_t
rv_encode_s(
	uint32_t opcode,
	uint32_t funct3,
	uint32_t rs1,
	uint32_t rs2,
	int64_t immediate)
{
	uint32_t value;

	value = (uint32_t)immediate & 0xFFFU;

	return ((value >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | ((value & 0x1FU) << 7) | opcode;
}

/*
 * Builds a branch word: the offset bits 12, 10:5, 4:1 and 11 in bits 31,
 * 30:25, 11:8 and 7.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the sections "Base Instruction Formats" and "Immediate Encoding
 * Variants" (B type).
 */
static uint32_t
rv_encode_b(
	uint32_t funct3,
	uint32_t rs1,
	uint32_t rs2,
	int64_t immediate)
{
	uint32_t value;

	value = (uint32_t)immediate & 0x1FFFU;

	return (((value >> 12) & 1U) << 31) | (((value >> 5) & 0x3FU) << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (((value >> 1) & 0xFU) << 8) | (((value >> 11) & 1U) << 7) | RV_OP_BRANCH;
}

/*
 * Builds a jal word: the offset bits 20, 10:1, 11 and 19:12 in bits 31, 30:21,
 * 20 and 19:12.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the sections "Base Instruction Formats" and "Immediate Encoding
 * Variants" (J type).
 */
static uint32_t
rv_encode_j(
	uint32_t rd,
	int64_t immediate)
{
	uint32_t value;

	value = (uint32_t)immediate & 0x1FFFFFU;

	return (((value >> 20) & 1U) << 31) | (((value >> 1) & 0x3FFU) << 21) | (((value >> 11) & 1U) << 20) | (((value >> 12) & 0xFFU) << 12) | (rd << 7) | RV_OP_JAL;
}

/*
 * Builds a U-format word: a 20-bit immediate in bits 31:12.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Base Instruction Formats" (U type).
 */
static uint32_t
rv_encode_u(
	uint32_t opcode,
	uint32_t rd,
	uint32_t immediate)
{
	return (immediate << 12) | (rd << 7) | opcode;
}

/*
 * Returns the bits high down to low of a word.
 */
static uint32_t
rv_field(
	uint32_t word,
	unsigned int high,
	unsigned int low)
{
	uint32_t mask;

	/* A field of 32 bits is the whole word. */
	if (high - low + 1 >= 32)
		return word;

	mask = ((uint32_t)1 << (high - low + 1)) - 1;

	return (word >> low) & mask;
}

/*
 * Extends a value of the given width in bits to 64 bits with its sign.
 */
static int64_t
rv_sign_extend(
	uint64_t value,
	unsigned int width)
{
	uint64_t sign;

	sign = (uint64_t)1 << (width - 1);

	return (int64_t)((value ^ sign) - sign);
}

/*
 * The immediate of the I format: bits 31:20, signed.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Immediate Encoding Variants" (I-immediate).
 */
static int64_t
rv_immediate_i(
	uint32_t word)
{
	return rv_sign_extend(rv_field(word, 31, 20), 12);
}

/*
 * The immediate of the S format: bits 31:25 and 11:7, signed.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Immediate Encoding Variants" (S-immediate).
 */
static int64_t
rv_immediate_s(
	uint32_t word)
{
	return rv_sign_extend((rv_field(word, 31, 25) << 5) | rv_field(word, 11, 7), 12);
}

/*
 * The offset of a branch: bits 31, 7, 30:25 and 11:8 as imm[12|11|10:5|4:1], signed, always even.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Immediate Encoding Variants" (B-immediate).
 */
static int64_t
rv_immediate_b(
	uint32_t word)
{
	uint64_t value;

	value = (uint64_t)rv_field(word, 31, 31) << 12;
	value |= (uint64_t)rv_field(word, 7, 7) << 11;
	value |= (uint64_t)rv_field(word, 30, 25) << 5;
	value |= (uint64_t)rv_field(word, 11, 8) << 1;

	return rv_sign_extend(value, 13);
}

/*
 * The offset of jal: bits 31, 19:12, 20 and 30:21 as imm[20|10:1|11|19:12], signed, always even.
 *
 * Values referenced: [RVISA] Volume I, chapter "RV32I Base Integer Instruction
 * Set", the section "Immediate Encoding Variants" (J-immediate).
 */
static int64_t
rv_immediate_j(
	uint32_t word)
{
	uint64_t value;

	value = (uint64_t)rv_field(word, 31, 31) << 20;
	value |= (uint64_t)rv_field(word, 19, 12) << 12;
	value |= (uint64_t)rv_field(word, 20, 20) << 11;
	value |= (uint64_t)rv_field(word, 30, 21) << 1;

	return rv_sign_extend(value, 21);
}

/*
 * Returns the name of a control and status register, or NULL when it has none.
 *
 * Values referenced: Volume II (Privileged Architecture) of the RISC-V
 * Instruction Set Manual, the tables of the control and status register address
 * map; the table of names is in dis-riscv64-tables.c.
 */
static const char *
rv_csr_name(
	unsigned int number)
{
	const struct dis_rv_csr *csr;

	/* Looks the number up in the table. */
	csr = dis_rv_csrs;
	while (csr->name != NULL) {
		if (csr->number == number)
			return csr->name;

		csr++;
	}

	/* Reports that the register has no name. */
	return NULL;
}

/*
 * Adds a string to the text, cutting it off when the buffer is full.
 */
static void
rv_text_string(
	struct rv_text *text,
	const char *string)
{
	/* Copies one character at a time while there is room. */
	while (*string != '\0') {
		rv_text_char(text, *string);
		string++;
	}
}

/*
 * Adds one character to the text, unless the buffer is full.
 */
static void
rv_text_char(
	struct rv_text *text,
	char character)
{
	/* A buffer of no size takes nothing. */
	if (text->size == 0)
		return;

	/* Keeps one place for the terminating zero. */
	if (text->length + 1 >= text->size)
		return;

	text->data[text->length] = character;
	text->length++;
	text->data[text->length] = '\0';
}

/*
 * Adds an unsigned number in decimal.
 */
static void
rv_text_decimal(
	struct rv_text *text,
	uint64_t value)
{
	char digits[20];
	int count;

	/* Collects the digits from the least significant. */
	count = 0;
	do {
		digits[count] = (char)('0' + (int)(value % 10));
		count++;
		value /= 10;
	} while (value != 0);

	/* Writes them from the most significant. */
	while (count > 0) {
		count--;
		rv_text_char(text, digits[count]);
	}
}

/*
 * Adds a signed number in decimal, with a minus sign when it is negative.
 */
static void
rv_text_signed(
	struct rv_text *text,
	int64_t value)
{
	/* A negative number is written as its magnitude after a minus sign. */
	if (value < 0) {
		rv_text_char(text, '-');
		rv_text_decimal(text, (uint64_t)0 - (uint64_t)value);
		return;
	}

	rv_text_decimal(text, (uint64_t)value);
}

/*
 * Adds a number as 0x and lower case hexadecimal digits with no leading zero.
 */
static void
rv_text_hex(
	struct rv_text *text,
	uint64_t value)
{
	char digits[16];
	int count;

	/* Collects the digits from the least significant. */
	count = 0;
	do {
		digits[count] = "0123456789abcdef"[value & 15];
		count++;
		value >>= 4;
	} while (value != 0);

	/* Writes them from the most significant. */
	rv_text_string(text, "0x");
	while (count > 0) {
		count--;
		rv_text_char(text, digits[count]);
	}
}

/*
 * Adds a number as 0x and an exact count of lower case hexadecimal digits.
 */
static void
rv_text_hex_digits(
	struct rv_text *text,
	uint32_t value,
	unsigned int digits)
{
	unsigned int shift;

	rv_text_string(text, "0x");

	/* Writes the digits from the most significant. */
	while (digits > 0) {
		digits--;
		shift = digits * 4;
		rv_text_char(text, "0123456789abcdef"[(value >> shift) & 15]);
	}
}

/*
 * Starts an operand: a space after the mnemonic, a comma and a space after
 * another operand.
 */
static void
rv_text_separator(
	struct rv_text *text)
{
	if (text->operands == 0)
		rv_text_char(text, ' ');
	else
		rv_text_string(text, ", ");

	text->operands++;
}

/*
 * Writes the name of an integer register.
 */
static void
rv_text_integer(
	struct rv_text *text,
	unsigned int number)
{
	rv_text_string(text, dis_rv_integer_registers[number & 31U]);
}

/*
 * Writes the name of a floating-point register.
 */
static void
rv_text_float(
	struct rv_text *text,
	unsigned int number)
{
	rv_text_string(text, dis_rv_float_registers[number & 31U]);
}

/*
 * Writes a signed immediate operand in decimal.
 */
static void
rv_text_immediate(
	struct rv_text *text,
	int64_t value)
{
	rv_text_separator(text);
	rv_text_signed(text, value);
}

/*
 * Writes a memory operand: the offset in decimal and the base register in
 * parentheses.
 */
static void
rv_text_memory(
	struct rv_text *text,
	int64_t offset,
	unsigned int base)
{
	rv_text_separator(text);
	rv_text_signed(text, offset);
	rv_text_char(text, '(');
	rv_text_integer(text, base);
	rv_text_char(text, ')');
}

/*
 * Writes the memory operand of an atomic instruction, which has no offset: the
 * base register in parentheses.
 */
static void
rv_text_base(
	struct rv_text *text,
	unsigned int base)
{
	rv_text_separator(text);
	rv_text_char(text, '(');
	rv_text_integer(text, base);
	rv_text_char(text, ')');
}

/*
 * Writes the address of the target of a jump or branch in hexadecimal.
 */
static void
rv_text_target(
	struct rv_text *text,
	uint64_t target)
{
	rv_text_hex(text, target);
	text->has_reference = 1;
	text->reference = target;
}

/*
 * Writes a control and status register: its name, or its number in
 * hexadecimal when it has none.
 */
static void
rv_text_csr(
	struct rv_text *text,
	unsigned int number)
{
	const char *name;

	/* Looks the register up by its number. */
	name = rv_csr_name(number);

	if (name != NULL)
		rv_text_string(text, name);
	else
		rv_text_hex(text, number);
}

/*
 * Starts the text of an instruction with its name, replacing what was there.
 */
static void
rv_text_set(
	struct rv_text *text,
	const char *mnemonic)
{
	text->length = 0;
	text->operands = 0;
	text->has_reference = 0;
	if (text->size > 0)
		text->data[0] = '\0';

	rv_text_string(text, mnemonic);
}

/*
 * Writes a word or a parcel that is not an instruction as data: the directive
 * and the value in hexadecimal.
 */
static void
rv_text_data(
	struct rv_text *text,
	const char *directive,
	uint32_t value,
	unsigned int digits)
{
	rv_text_set(text, directive);
	rv_text_char(text, ' ');
	rv_text_hex_digits(text, value, digits);
}
