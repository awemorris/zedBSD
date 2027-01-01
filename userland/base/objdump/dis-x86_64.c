/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86_64 instruction decoder of the zedBSD objdump command: the general
 * integer instructions of the one-byte and the 0F opcode maps, the x87, MMX and
 * SSE instructions (the 0F, 0F 38 and 0F 3A maps) and the system instructions,
 * with the legacy prefixes, the REX prefix, the ModRM and SIB bytes,
 * displacements and immediates.  It writes the AT&T spelling the zedBSD
 * assembler reads.  Of the instructions of the VEX prefix only those the
 * assembler writes (vmovdqu) are decoded, and of the EVEX prefix none.
 *
 * An instruction is read in the order the processor reads it: the prefixes, the
 * REX prefix, the opcode, the ModRM byte with its SIB byte and displacement,
 * and the immediates.  Nothing is written until the whole instruction is read,
 * because the target of a relative branch and of a RIP-relative operand is
 * counted from the end of the instruction.  A prefix that the instruction does
 * not use makes the bytes data, so that a byte pattern the processor would read
 * in another way is not shown as an instruction it does not mean.
 *
 * The decoder refuses (and the caller writes the byte as data) what it does
 * not know: the opcodes outside the tables, the reserved values of the reg
 * field, and an instruction that is cut off by the end of the bytes.
 */

#include <stddef.h>
#include <stdint.h>

#include "userland/base/objdump/dis.h"
#include "userland/base/objdump/dis-x86_64.h"

/* The most bytes one instruction takes, prefixes included. */
#define X64_MAX_INSTRUCTION	15

/* The value that stands for "no register" in a memory operand. */
#define X64_NO_REGISTER		(-1)

/* The value of the segment field when no segment prefix is present. */
#define X64_NO_SEGMENT		(-1)

/* The kinds of prefix byte. */
enum x64_prefix_kind {
	X64_PREFIX_NONE,
	X64_PREFIX_LOCK,
	X64_PREFIX_REPEAT,
	X64_PREFIX_OPERAND,
	X64_PREFIX_ADDRESS,
	X64_PREFIX_SEGMENT
};

/*
 * Where the text of one instruction is built: the caller's buffer, its size and
 * how much of it is written.  A text that does not fit is cut off.
 */
struct x64_text {
	char *data;		/* the caller's buffer */
	size_t size;		/* its size, which may be 0 */
	size_t length;		/* the bytes written, never more than size - 1 */
	int has_reference;	/* a branch target or the place of a RIP-relative operand is written */
	uint64_t reference;	/* that address */
};

/*
 * Everything known about the instruction being read.  One is made for each
 * call of the decoder and dropped when it returns.
 */
struct x64_instruction {
	const unsigned char *bytes;	/* the bytes of the section from the instruction on */
	size_t length;			/* how many of them there are */
	size_t position;		/* how many have been read */
	uint64_t address;		/* the address of the first byte */

	int lock;			/* a LOCK prefix is present */
	int repeat;			/* 0, or the F2 or F3 prefix that came last */
	int operand_prefix;		/* an operand-size prefix (66) is present */
	int address_prefix;		/* an address-size prefix (67) is present */
	int segment;			/* the index of the segment override, or X64_NO_SEGMENT */
	int has_rex;			/* a REX prefix is present */
	unsigned rex;			/* its low four bits: W, R, X and B */
	int vex_long;			/* the L bit of a VEX prefix is set: the vectors are 256 bits long */
	int operand_size;		/* 2, 4 or 8, the size of the v operands */

	int opcode_register;		/* the register in the low bits of the opcode, with REX.B */

	int modrm;			/* the ModRM byte, or -1 when the instruction has none */
	int mod;			/* the fields of the ModRM byte */
	int reg;
	int rm;
	int memory;			/* the ModRM operand is memory */
	int base;			/* the base register of the memory operand, or X64_NO_REGISTER */
	int index;			/* its index register, or X64_NO_REGISTER */
	int scale;			/* its scale, 1, 2, 4 or 8 */
	int rip;			/* the memory operand is relative to RIP */
	int64_t displacement;		/* its displacement */

	int64_t value[3];		/* the immediate or displacement of each operand */
	int value_signed[3];		/* the value is shown as signed */

	int used_operand;		/* the operand-size prefix changed the instruction */
	int used_address;		/* the address-size prefix changed the instruction */
	int used_w;			/* REX.W changed the instruction */
	unsigned used_rex;		/* the REX bits R, X and B (4, 2, 1) that an operand follows */
	int used_byte_rex;		/* the empty REX prefix chose a byte register (spl, bpl, sil, dil) */
	int used_segment;		/* the segment override applies to an operand */
	int used_repeat;		/* the repeat prefix is part of the instruction */
	int rip_shown;			/* a RIP-relative operand was written */
};

/*
 * The names of the registers, by size, in the order of their numbers.
 */
static const char *const x64_names_64[16] = {
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};

static const char *const x64_names_32[16] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
	"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
};

static const char *const x64_names_16[16] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
	"r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
};

/* The byte registers when a REX prefix is present: spl, bpl, sil and dil replace ah to bh. */
static const char *const x64_names_8_rex[16] = {
	"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
	"r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
};

/* The byte registers 4 to 7 when no REX prefix is present. */
static const char *const x64_names_8_high[4] = {
	"ah", "ch", "dh", "bh"
};

/* The SSE registers, in the order of their numbers. */
static const char *const x64_names_xmm[16] = {
	"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	"xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
};

/* The AVX registers, in the order of their numbers. */
static const char *const x64_names_ymm[16] = {
	"ymm0", "ymm1", "ymm2", "ymm3", "ymm4", "ymm5", "ymm6", "ymm7",
	"ymm8", "ymm9", "ymm10", "ymm11", "ymm12", "ymm13", "ymm14", "ymm15"
};

/* The MMX registers. */
static const char *const x64_names_mmx[8] = {
	"mm0", "mm1", "mm2", "mm3", "mm4", "mm5", "mm6", "mm7"
};

/* The control registers CR0 to CR15 (only 0, 2, 3, 4 and 8 exist). */
static const char *const x64_names_control[16] = {
	"cr0", "cr1", "cr2", "cr3", "cr4", "cr5", "cr6", "cr7",
	"cr8", "cr9", "cr10", "cr11", "cr12", "cr13", "cr14", "cr15"
};

/* The debug registers DR0 to DR7. */
static const char *const x64_names_debug[8] = {
	"dr0", "dr1", "dr2", "dr3", "dr4", "dr5", "dr6", "dr7"
};

/* The segment registers, in the order of their hardware numbers. */
static const char *const x64_names_segment[6] = {
	"es", "cs", "ss", "ds", "fs", "gs"
};

/* The x87 registers, as an operand. */
static const char *const x64_names_x87[8] = {
	"st(0)", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)"
};

/* The segment registers, in the order of the segment override prefixes the table below lists. */
static const char *const x64_segment_names[6] = {
	"cs", "ss", "ds", "es", "fs", "gs"
};

/*
 * The segment override prefix bytes, in the order of the names above.
 *
 * Values referenced: [SDM2] Section 2.1.1 (Instruction Prefixes), Group 2:
 * 2E CS, 36 SS, 3E DS, 26 ES, 64 FS, 65 GS.
 */
static const unsigned char x64_segment_prefixes[6] = {
	0x2E, 0x36, 0x3E, 0x26, 0x64, 0x65
};

static int x64_classify_prefix(unsigned char byte, int *segment);
static int x64_fetch(struct x64_instruction *instruction, size_t count, uint64_t *value);
static int x64_read_vex(struct x64_instruction *instruction, unsigned char *opcode);
static int x64_row_fits(const struct x64_instruction *instruction, const struct dis_x86_64_opcode *row, int mod);
static const struct dis_x86_64_opcode *x64_find_row(const struct x64_instruction *instruction, const struct dis_x86_64_opcode *table, size_t count, unsigned char opcode, int mod);
static int x64_resolve_group(struct x64_instruction *instruction, struct dis_x86_64_opcode *row, unsigned char opcode);
static int x64_resolve_x87(struct x64_instruction *instruction, struct dis_x86_64_opcode *row, unsigned char opcode);
static int x64_check_operands(const struct x64_instruction *instruction, const struct dis_x86_64_opcode *row);
static int x64_read_modrm(struct x64_instruction *instruction);
static int x64_uses_size(const struct dis_x86_64_opcode *row);
static int x64_read_value(struct x64_instruction *instruction, int index, int kind);
static const char *x64_register_name(struct x64_instruction *instruction, int size, int number);
static void x64_text_string(struct x64_text *text, const char *string);
static void x64_text_char(struct x64_text *text, char character);
static void x64_text_hex(struct x64_text *text, uint64_t value);
static void x64_text_signed_hex(struct x64_text *text, int64_t value);
static void x64_text_register(struct x64_text *text, const char *name);
static void x64_write_memory(struct x64_instruction *instruction, struct x64_text *text);
static void x64_write_string_operand(struct x64_instruction *instruction, struct x64_text *text, int source);
static void x64_write_operand(struct x64_instruction *instruction, struct x64_text *text, int kind, int index);
static int x64_write_vector_operand(struct x64_instruction *instruction, struct x64_text *text, int kind);
static void x64_write_names3(const char *names, int operand_size, struct x64_text *text);
static void x64_start(struct x64_instruction *instruction, const unsigned char *bytes, size_t length, uint64_t address);
static int x64_read_instruction(struct x64_instruction *instruction, struct dis_x86_64_opcode *row);
static void x64_write_instruction(struct x64_instruction *instruction, const struct dis_x86_64_opcode *row, struct x64_text *out);
static int x64_check_prefixes(const struct x64_instruction *instruction);
static int x64_decode(const unsigned char *bytes, size_t length, uint64_t address, char *text, size_t text_size, size_t *consumed, struct objdump_reference *reference);

/* The decoder of x86_64 code. */
const struct objdump_disassembler objdump_disassembler_x86_64 = {
	"x86_64",
	x64_decode
};

/*
 * Reads one instruction and writes its text.
 *
 * Returns 0 and the length of the instruction, or -1 (with a length of 1) when
 * the bytes are not an instruction this decoder knows.
 */
static int
x64_decode(
	const unsigned char *bytes,
	size_t length,
	uint64_t address,
	char *text,
	size_t text_size,
	size_t *consumed,
	struct objdump_reference *reference)
{
	struct x64_instruction instruction;
	struct x64_text out;
	struct dis_x86_64_opcode row;
	int status;

	/* The caller sees an empty text, no address and one byte consumed unless the instruction is read. */
	if (text_size > 0)
		text[0] = '\0';

	*consumed = 1;
	if (reference != NULL)
		reference->has_address = 0;

	/* Starts a fresh record of the instruction. */
	x64_start(&instruction, bytes, length, address);

	out.data = text;
	out.size = text_size;
	out.length = 0;
	out.has_reference = 0;
	out.reference = 0;

	/* Reads the prefixes, the opcode, the ModRM byte and the immediates. */
	status = x64_read_instruction(&instruction, &row);
	if (status != 0)
		return -1;

	/* Writes the name and the operands. */
	x64_write_instruction(&instruction, &row, &out);

	/* A prefix the instruction did not use means the bytes are not this instruction. */
	status = x64_check_prefixes(&instruction);
	if (status != 0) {
		if (text_size > 0)
			text[0] = '\0';

		return -1;
	}

	/* Succeeded: the instruction is written and its length and the address it names are known. */
	*consumed = instruction.position;
	if (reference != NULL) {
		reference->has_address = out.has_reference;
		reference->address = out.reference;
	}

	return 0;
}

/*
 * Starts the record of an instruction at the first byte.
 */
static void
x64_start(
	struct x64_instruction *instruction,
	const unsigned char *bytes,
	size_t length,
	uint64_t address)
{
	int index;

	instruction->bytes = bytes;
	instruction->length = length;
	instruction->position = 0;
	instruction->address = address;
	instruction->lock = 0;
	instruction->repeat = 0;
	instruction->operand_prefix = 0;
	instruction->address_prefix = 0;
	instruction->segment = X64_NO_SEGMENT;
	instruction->has_rex = 0;
	instruction->rex = 0;
	instruction->vex_long = 0;
	instruction->operand_size = 4;
	instruction->opcode_register = 0;
	instruction->modrm = -1;
	instruction->mod = 0;
	instruction->reg = 0;
	instruction->rm = 0;
	instruction->memory = 0;
	instruction->base = X64_NO_REGISTER;
	instruction->index = X64_NO_REGISTER;
	instruction->scale = 1;
	instruction->rip = 0;
	instruction->displacement = 0;

	/* No operand has a value yet. */
	for (index = 0;
	     index < 3;
	     index++) {
		instruction->value[index] = 0;
		instruction->value_signed[index] = 0;
	}

	instruction->used_operand = 0;
	instruction->used_address = 0;
	instruction->used_w = 0;
	instruction->used_rex = 0;
	instruction->used_byte_rex = 0;
	instruction->used_segment = 0;
	instruction->used_repeat = 0;
	instruction->rip_shown = 0;
}

/*
 * Reads everything the processor reads of an instruction: the prefixes, the
 * opcode, the ModRM byte and the immediates.  The row that results (the row of
 * the opcode with its group resolved) is copied to row.
 *
 * Returns 0, or -1 for bytes that are not an instruction of the tables.
 */
static int
x64_read_instruction(
	struct x64_instruction *instruction,
	struct dis_x86_64_opcode *row)
{
	const struct dis_x86_64_opcode *found;
	const struct dis_x86_64_opcode *table;
	size_t table_count;
	uint64_t value;
	unsigned char byte;
	int kind;
	int segment;
	int status;
	int index;
	int uses_size;

	/* Reads the legacy prefixes, which may come in any order. */
	byte = 0;
	kind = X64_PREFIX_NONE;
	while (1) {
		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		byte = (unsigned char)value;
		segment = X64_NO_SEGMENT;
		kind = x64_classify_prefix(byte, &segment);
		if (kind == X64_PREFIX_NONE)
			break;

		/* A prefix that makes the instruction longer than the limit is not a prefix of an instruction. */
		if (instruction->position >= X64_MAX_INSTRUCTION)
			return -1;

		/* Remembers what the prefix asks for. */
		if (kind == X64_PREFIX_LOCK) {
			instruction->lock = 1;
		} else if (kind == X64_PREFIX_REPEAT) {
			/* F2 together with F3 has no meaning. */
			if (instruction->repeat != 0 && instruction->repeat != byte)
				return -1;

			instruction->repeat = byte;
		}
		else if (kind == X64_PREFIX_OPERAND)
			instruction->operand_prefix = 1;
		else if (kind == X64_PREFIX_ADDRESS)
			instruction->address_prefix = 1;
		else
			instruction->segment = segment;
	}

	/* Reads the REX prefix, which must come right before the opcode. */
	if (byte >= 0x40 && byte <= 0x4F) {
		instruction->has_rex = 1;
		instruction->rex = (unsigned)(byte & 0x0F);

		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		byte = (unsigned char)value;
		segment = X64_NO_SEGMENT;
		kind = x64_classify_prefix(byte, &segment);

		/* A prefix after the REX prefix makes the REX prefix void, and a second REX is not an instruction. */
		if (kind != X64_PREFIX_NONE)
			return -1;
		if (byte >= 0x40 && byte <= 0x4F)
			return -1;
	}

	/* Chooses the opcode map: the byte 0F opens the two-byte map, and 0F 38 and 0F 3A open the three-byte maps. */
	table = dis_x86_64_one_byte;
	table_count = dis_x86_64_one_byte_count;
	if (byte == 0x0F) {
		table = dis_x86_64_two_byte;
		table_count = dis_x86_64_two_byte_count;

		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		byte = (unsigned char)value;
		if (byte == 0x38 || byte == 0x3A) {
			if (byte == 0x38) {
				table = dis_x86_64_map_0f38;
				table_count = dis_x86_64_map_0f38_count;
			} else {
				table = dis_x86_64_map_0f3a;
				table_count = dis_x86_64_map_0f3a_count;
			}

			status = x64_fetch(instruction, 1, &value);
			if (status != 0)
				return -1;

			byte = (unsigned char)value;
		}
	} else if ((byte == 0xC4 || byte == 0xC5) && !instruction->has_rex) {
		/* A VEX prefix stands for the REX bits, the mandatory prefix and the 0F byte, and its instructions have a table of their own. */
		table = dis_x86_64_vex;
		table_count = dis_x86_64_vex_count;

		status = x64_read_vex(instruction, &byte);
		if (status != 0)
			return -1;
	}

	/* Finds the row of the opcode; whether the operand is memory is not yet known. */
	found = x64_find_row(instruction, table, table_count, byte, -1);
	if (found == NULL)
		return -1;

	*row = *found;
	instruction->opcode_register = (int)(byte & 7) | (((int)instruction->rex & 1) << 3);

	/* Reads the ModRM byte, the SIB byte and the displacement when the opcode has them. */
	if ((row->flags & DIS_X64_MODRM) != 0) {
		status = x64_read_modrm(instruction);
		if (status != 0)
			return -1;

		/* Some opcodes have one row for a memory operand and another for a register operand. */
		found = x64_find_row(instruction, table, table_count, byte, instruction->mod);
		if (found == NULL)
			return -1;

		*row = *found;
	}

	/* Resolves a group or an x87 instruction: the ModRM byte chooses the instruction. */
	status = x64_resolve_group(instruction, row, byte);
	if (status != 0)
		return -1;

	status = x64_resolve_x87(instruction, row, byte);
	if (status != 0)
		return -1;

	/* A prefix that chose the row is part of the instruction. */
	if ((row->flags & DIS_X64_NEED_66) != 0)
		instruction->used_operand = 1;
	if ((row->flags & DIS_X64_NEED_67) != 0)
		instruction->used_address = 1;
	if ((row->flags & DIS_X64_MMX_OR_XMM) != 0 && instruction->operand_prefix)
		instruction->used_operand = 1;
	if ((row->flags & DIS_X64_NEED_F2) != 0)
		instruction->used_repeat = 1;

	/* Decides the operand size when the instruction depends on it. */
	uses_size = x64_uses_size(row);
	if ((row->flags & DIS_X64_FIXED_Q) != 0) {
		/* The size is 64 bits with no REX.W, which has nothing to change; push and pop have a 16-bit form that 66 chooses. */
		instruction->operand_size = 8;
		if ((row->flags & DIS_X64_OR_16) != 0 &&
		    instruction->operand_prefix &&
		    (instruction->rex & 0x08) == 0) {
			instruction->used_operand = 1;
			instruction->operand_size = 2;
		}
	} else if ((row->flags & DIS_X64_WSIZE) != 0) {
		/* REX.W chooses 64 bits instead of 32; the operand-size prefix is not an operand size here. */
		instruction->operand_size = 4;
		if ((instruction->rex & 0x08) != 0) {
			instruction->used_w = 1;
			instruction->operand_size = 8;
		}
	} else if (uses_size) {
		if ((instruction->rex & 0x08) != 0) {
			/* REX.W chooses 64 bits; a 66 prefix beside it changes nothing and is left over. */
			instruction->used_w = 1;
			instruction->operand_size = 8;
		} else if (instruction->operand_prefix) {
			instruction->used_operand = 1;
			instruction->operand_size = 2;
		} else {
			instruction->operand_size = 4;
		}
	}

	/* A LOCK prefix belongs only to the instructions that write a memory operand. */
	if (instruction->lock) {
		if ((row->flags & DIS_X64_LOCKABLE) == 0)
			return -1;
		if (!instruction->memory)
			return -1;
	}

	/* An address-size prefix on an absolute address would change nothing the text could show. */
	if (instruction->memory && instruction->address_prefix) {
		if (instruction->base == X64_NO_REGISTER && instruction->index == X64_NO_REGISTER && !instruction->rip)
			return -1;
	}

	/* Refuses the sizes the instruction does not have. */
	if ((row->flags & DIS_X64_NEED_W) != 0 && instruction->operand_size != 8)
		return -1;
	if ((row->flags & DIS_X64_NO_16) != 0 && instruction->operand_size == 2)
		return -1;
	if ((row->flags & DIS_X64_NO_64) != 0 && instruction->operand_size == 8)
		return -1;

	/* Refuses the operands that the kind of the ModRM operand or the register number does not allow. */
	status = x64_check_operands(instruction, row);
	if (status != 0)
		return -1;

	/* Reads the immediates and displacements the operands take, in the order of the manual. */
	for (index = 0;
	     index < 3;
	     index++) {
		/* An operand that is memory only cannot be a register. */
		if (row->operands[index] == DIS_X64_OP_M && !instruction->memory)
			return -1;

		status = x64_read_value(instruction, index, row->operands[index]);
		if (status != 0)
			return -1;
	}

	/* An instruction is at most fifteen bytes long. */
	if (instruction->position > X64_MAX_INSTRUCTION)
		return -1;

	/* The repeat prefix belongs to a string instruction, or is the mandatory prefix of the row. */
	if ((row->flags & DIS_X64_STRING) != 0 || (row->flags & DIS_X64_NEED_F3) != 0)
		instruction->used_repeat = 1;

	/* Succeeded: the instruction is read. */
	return 0;
}

/*
 * Writes the prefix words, the name with its size suffix, and the operands.
 */
static void
x64_write_instruction(
	struct x64_instruction *instruction,
	const struct dis_x86_64_opcode *row,
	struct x64_text *out)
{
	uint64_t target;
	int index;
	int last;
	int suffix;
	int is_nop;

	/* A nop is a short form of the exchange of the accumulator with itself. */
	is_nop = 0;
	if ((row->flags & DIS_X64_NOP_ALIAS) != 0) {
		if ((instruction->rex & 0x09) == 0 && !instruction->operand_prefix)
			is_nop = 1;
	}

	/* Writes the prefix words. */
	if (instruction->lock)
		x64_text_string(out, "lock ");

	if ((row->flags & DIS_X64_STRING) != 0 && instruction->repeat != 0) {
		if (instruction->repeat == 0xF2)
			x64_text_string(out, "repne ");
		else if ((row->flags & DIS_X64_REPE) != 0)
			x64_text_string(out, "repe ");
		else
			x64_text_string(out, "rep ");
	}

	/* Writes the name. */
	if (is_nop) {
		x64_text_string(out, "nop");
	} else if ((row->flags & DIS_X64_NAMES3) != 0) {
		x64_write_names3(row->mnemonic, instruction->operand_size, out);
	} else {
		x64_text_string(out, row->mnemonic);

		/* The size suffix: b for a byte operation, otherwise the operand size. */
		suffix = 0;
		if ((row->flags & DIS_X64_SUFFIX) != 0) {
			if ((row->flags & DIS_X64_BYTE) != 0)
				suffix = 'b';
			else if (instruction->operand_size == 2)
				suffix = 'w';
			else if (instruction->operand_size == 4)
				suffix = 'l';
			else
				suffix = 'q';
		}

		if (suffix != 0)
			x64_text_char(out, (char)suffix);
	}

	/* Finds the last operand, which is written first. */
	last = -1;
	if (!is_nop) {
		for (index = 0;
		     index < 3;
		     index++) {
			if (row->operands[index] != DIS_X64_OP_NONE)
				last = index;
		}
	}

	/* Writes the operands in the AT&T order (source first), or in the order of the manual for enter. */
	if (last >= 0) {
		x64_text_char(out, ' ');
		if ((row->flags & DIS_X64_INDIRECT) != 0)
			x64_text_char(out, '*');

		if ((row->flags & DIS_X64_KEEP_ORDER) != 0) {
			for (index = 0;
			     index <= last;
			     index++) {
				if (index > 0)
					x64_text_string(out, ", ");

				x64_write_operand(instruction, out, row->operands[index], index);
			}
		} else {
			for (index = last;
			     index >= 0;
			     index--) {
				if (index < last)
					x64_text_string(out, ", ");

				x64_write_operand(instruction, out, row->operands[index], index);
			}
		}
	}

	/* Names the place a RIP-relative operand points to. */
	if (instruction->rip_shown) {
		target = instruction->address + (uint64_t)instruction->position + (uint64_t)instruction->displacement;
		if (instruction->address_prefix)
			target &= 0xFFFFFFFFULL;

		x64_text_string(out, "  # ");
		x64_text_hex(out, target);
		out->has_reference = 1;
		out->reference = target;
	}
}

/*
 * Checks that every prefix of the instruction changed it.
 *
 * Returns 0, or -1 when a prefix was left over.
 */
static int
x64_check_prefixes(
	const struct x64_instruction *instruction)
{
	/* An operand-size prefix the instruction does not follow. */
	if (instruction->operand_prefix && !instruction->used_operand)
		return -1;

	/* An address-size prefix with no address in the instruction. */
	if (instruction->address_prefix && !instruction->used_address)
		return -1;

	/* A REX.W that the instruction does not follow. */
	if ((instruction->rex & 0x08) != 0 && !instruction->used_w)
		return -1;

	/* A REX bit that no operand follows. */
	if (((unsigned)instruction->rex & 7 & ~instruction->used_rex) != 0)
		return -1;

	/* A REX prefix with no bit set that chose no byte register. */
	if (instruction->has_rex && instruction->rex == 0 && !instruction->used_byte_rex)
		return -1;

	/* A segment override with no memory operand. */
	if (instruction->segment != X64_NO_SEGMENT && !instruction->used_segment)
		return -1;

	/* A repeat prefix on an instruction that has no repeat. */
	if (instruction->repeat != 0 && !instruction->used_repeat)
		return -1;

	/* Succeeded: every prefix was used. */
	return 0;
}

/*
 * Tells which kind of prefix a byte is, and for a segment override which one.
 */
static int
x64_classify_prefix(
	unsigned char byte,
	int *segment)
{
	int index;

	/* The LOCK prefix. */
	if (byte == 0xF0)
		return X64_PREFIX_LOCK;

	/* The repeat prefixes REPNE and REP. */
	if (byte == 0xF2 || byte == 0xF3)
		return X64_PREFIX_REPEAT;

	/* The operand-size and address-size prefixes. */
	if (byte == 0x66)
		return X64_PREFIX_OPERAND;
	if (byte == 0x67)
		return X64_PREFIX_ADDRESS;

	/* The segment overrides. */
	for (index = 0;
	     index < 6;
	     index++) {
		if (byte == x64_segment_prefixes[index]) {
			*segment = index;
			return X64_PREFIX_SEGMENT;
		}
	}

	/* Any other byte is not a prefix. */
	return X64_PREFIX_NONE;
}

/*
 * Reads count bytes (at most 8) as a little-endian number.
 *
 * Returns 0, or -1 when the instruction would run past the bytes the caller
 * has given.
 */
static int
x64_fetch(
	struct x64_instruction *instruction,
	size_t count,
	uint64_t *value)
{
	size_t index;
	uint64_t result;

	/* The bytes must all be there. */
	if (instruction->length - instruction->position < count)
		return -1;

	/* Puts the bytes together, the last one most significant. */
	result = 0;
	for (index = 0;
	     index < count;
	     index++)
		result |= (uint64_t)instruction->bytes[instruction->position + index] << (8 * index);

	instruction->position += count;
	*value = result;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads the rest of a VEX prefix, whose first byte (C4 or C5) is in opcode, and the
 * opcode byte after it, which replaces the first byte.
 *
 * The prefix is remembered as the REX bits and the mandatory prefix it stands for.
 * Returns 0, or -1 when the bytes end first, when a prefix that may not stand before
 * VEX is present, or for the instructions that no row describes: those of the 0F 38
 * and 0F 3A maps and those with a register in the vvvv field.
 *
 * Values referenced: [SDM2] Section 2.3.5 (The VEX Prefix), Figure 2-9 and Table 2-9.
 */
static int
x64_read_vex(
	struct x64_instruction *instruction,
	unsigned char *opcode)
{
	uint64_t value;
	unsigned last;
	unsigned pp;
	int status;

	/* The processor refuses LOCK, 66, F2 and F3 before a VEX prefix. */
	if (instruction->lock || instruction->repeat != 0 || instruction->operand_prefix)
		return -1;

	/* The byte after the first holds the inverted R; in the three-byte form also X, B and the map (1 is 0F). */
	status = x64_fetch(instruction, 1, &value);
	if (status != 0)
		return -1;

	last = (unsigned)value;
	instruction->rex = (~last >> 5) & 4;
	if (*opcode == 0xC4) {
		if ((last & 0x1F) != 1)
			return -1;

		instruction->rex = (~last >> 5) & 7;

		/* The last byte of the three-byte form begins with W, which is not inverted. */
		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		last = (unsigned)value;
		instruction->rex |= (last >> 4) & 8;
	}

	/* The vvvv field is all ones when the instruction has no register there. */
	if ((last & 0x78) != 0x78)
		return -1;

	/* The L bit is the length of the vectors, and pp the mandatory prefix. */
	instruction->vex_long = (int)((last >> 2) & 1);
	pp = last & 3;
	if (pp == 1)
		instruction->operand_prefix = 1;
	else if (pp == 2)
		instruction->repeat = 0xF3;
	else if (pp == 3)
		instruction->repeat = 0xF2;

	/* Reads the opcode. */
	status = x64_fetch(instruction, 1, &value);
	if (status != 0)
		return -1;

	*opcode = (unsigned char)value;

	/* Succeeded: the prefix and the opcode are read. */
	return 0;
}

/*
 * Tells whether a row is the one the prefixes and the operand call for.
 *
 * mod is the mod field of the ModRM byte, or -1 when it has not been read yet.
 * A row with a mandatory prefix is taken only when that prefix is present; a row
 * for the instructions with no prefix is taken only when none of 66, F2 and F3 is
 * present; a row for a memory operand or for a register operand is taken only
 * when the operand is of that kind; a row marked as not for REX is skipped when
 * a REX prefix is present.
 *
 * Returns 1 when the row fits, 0 when it does not.
 */
static int
x64_row_fits(
	const struct x64_instruction *instruction,
	const struct dis_x86_64_opcode *row,
	int mod)
{
	/* A mandatory prefix has to be there. */
	if ((row->flags & DIS_X64_NEED_F3) != 0 && instruction->repeat != 0xF3)
		return 0;
	if ((row->flags & DIS_X64_NEED_F2) != 0 && instruction->repeat != 0xF2)
		return 0;
	if ((row->flags & DIS_X64_NEED_66) != 0 && !instruction->operand_prefix)
		return 0;
	if ((row->flags & DIS_X64_NEED_67) != 0 && !instruction->address_prefix)
		return 0;

	/* The instructions that take no mandatory prefix are the ones that come without any. */
	if ((row->flags & DIS_X64_NO_PREFIX) != 0 && (instruction->operand_prefix || instruction->repeat != 0))
		return 0;

	/* A row that REX changes the meaning of is not taken with a REX prefix. */
	if ((row->flags & DIS_X64_NO_REX) != 0 && instruction->has_rex)
		return 0;

	/* A row for one kind of operand is not taken for the other, once the kind is known. */
	if (mod >= 0) {
		if ((row->flags & DIS_X64_MEMORY_ONLY) != 0 && mod == 3)
			return 0;
		if ((row->flags & DIS_X64_REGISTER_ONLY) != 0 && mod != 3)
			return 0;
	}

	/* Succeeded: the row fits. */
	return 1;
}

/*
 * Finds the row of an opcode in a map.
 *
 * The rows with a mandatory prefix come before the rows without one for the same
 * opcode, so that the first row that fits is the one the processor takes.
 */
static const struct dis_x86_64_opcode *
x64_find_row(
	const struct x64_instruction *instruction,
	const struct dis_x86_64_opcode *table,
	size_t count,
	unsigned char opcode,
	int mod)
{
	size_t index;

	/* Looks at each row in order. */
	for (index = 0;
	     index < count;
	     index++) {
		if (table[index].opcode != opcode)
			continue;

		if (!x64_row_fits(instruction, &table[index], mod))
			continue;

		/* Succeeded: the row of the opcode. */
		return &table[index];
	}

	/* The opcode is not in the map. */
	return NULL;
}

/*
 * Resolves a row that names a group: the reg field (and for some groups the whole
 * ModRM byte, the prefix and the kind of operand) chooses the instruction.  The row
 * is replaced by the row of the instruction.
 *
 * Returns 0, or -1 when the group has no instruction for the ModRM byte.
 *
 * Values referenced: [SDM2] Appendix A, Table A-6 (Opcode Extensions for One- and
 * Two-byte Opcodes by Group Number).
 */
static int
x64_resolve_group(
	struct x64_instruction *instruction,
	struct dis_x86_64_opcode *row,
	unsigned char opcode)
{
	const struct dis_x86_64_opcode *group_row;
	size_t index;

	/* A group with the rows of many conditions. */
	if ((row->flags & DIS_X64_EXTENDED_GROUP) != 0) {
		/* A register operand may be an instruction the whole ModRM byte chooses. */
		if ((row->flags & DIS_X64_EXACT) != 0 && instruction->mod == 3) {
			for (index = 0;
			     index < dis_x86_64_exact_count;
			     index++) {
				if (dis_x86_64_exact[index].opcode != opcode)
					continue;
				if (instruction->modrm < dis_x86_64_exact[index].first || instruction->modrm > dis_x86_64_exact[index].last)
					continue;

				/* Succeeded: an instruction with no operand; a mandatory F3 stays a part of it. */
				row->flags &= DIS_X64_NEED_F3;
				row->mnemonic = dis_x86_64_exact[index].mnemonic;
				row->operands[0] = dis_x86_64_exact[index].operands[0];
				row->operands[1] = dis_x86_64_exact[index].operands[1];
				row->operands[2] = DIS_X64_OP_NONE;
				row->group = 0;
				return 0;
			}
		}

		/* Otherwise the reg field chooses, among the rows that fit the prefix and the operand. */
		for (index = 0;
		     index < dis_x86_64_extended_group_count;
		     index++) {
			group_row = &dis_x86_64_extended_groups[index];
			if (group_row->group != row->group || group_row->opcode != instruction->reg)
				continue;
			if (!x64_row_fits(instruction, group_row, instruction->mod))
				continue;

			/* Succeeded: the row replaces the one of the group. */
			*row = *group_row;
			return 0;
		}

		return -1;
	}

	/* A group of one row for each value of the reg field. */
	if ((row->flags & DIS_X64_GROUP) != 0) {
		group_row = &dis_x86_64_groups[row->group][instruction->reg];
		if (group_row->mnemonic == NULL)
			return -1;

		row->flags = (row->flags & ~(unsigned int)DIS_X64_GROUP) | group_row->flags;
		row->mnemonic = group_row->mnemonic;
		if (group_row->operands[0] != DIS_X64_OP_NONE) {
			row->operands[0] = group_row->operands[0];
			row->operands[1] = group_row->operands[1];
			row->operands[2] = group_row->operands[2];
		}
	}

	/* Succeeded: the row is the instruction. */
	return 0;
}

/*
 * Resolves a row of the x87 opcodes D8 to DF: the reg field of a memory operand
 * or the whole ModRM byte of a register operand chooses the instruction.
 *
 * Returns 0, or -1 when no x87 instruction has the ModRM byte.
 *
 * Values referenced: [SDM2] Appendix A, Tables A-7 to A-10.
 */
static int
x64_resolve_x87(
	struct x64_instruction *instruction,
	struct dis_x86_64_opcode *row,
	unsigned char opcode)
{
	const char *name;
	size_t index;

	/* Only the rows of the x87 opcodes. */
	if ((row->flags & DIS_X64_X87) == 0)
		return 0;

	/* An instruction on memory is chosen by the opcode and the reg field. */
	if (instruction->mod != 3) {
		name = dis_x86_64_x87_memory[opcode - 0xD8][instruction->reg];
		if (name == NULL)
			return -1;

		row->flags = 0;
		row->mnemonic = name;
		row->operands[0] = DIS_X64_OP_M;
		row->operands[1] = DIS_X64_OP_NONE;
		row->operands[2] = DIS_X64_OP_NONE;
		return 0;
	}

	/* An instruction on registers is chosen by the opcode and the ModRM byte. */
	for (index = 0;
	     index < dis_x86_64_x87_register_count;
	     index++) {
		if (dis_x86_64_x87_register[index].opcode != opcode)
			continue;
		if (instruction->modrm < dis_x86_64_x87_register[index].first || instruction->modrm > dis_x86_64_x87_register[index].last)
			continue;

		/* Succeeded: the instruction. */
		row->flags = 0;
		row->mnemonic = dis_x86_64_x87_register[index].mnemonic;
		row->operands[0] = dis_x86_64_x87_register[index].operands[0];
		row->operands[1] = dis_x86_64_x87_register[index].operands[1];
		row->operands[2] = DIS_X64_OP_NONE;
		return 0;
	}

	/* The ModRM byte is not an instruction. */
	return -1;
}

/*
 * Checks the operands against the ModRM byte: an operand that is only a register
 * is not memory, a control register is one that exists, a debug register is one
 * of the eight, and a segment register is one of the six (and not cs when the
 * instruction loads it).
 *
 * Returns 0, or -1 when an operand cannot be.
 *
 * Values referenced: [SDM3] Vol. 3A Section 2.5 (Control Registers: CR0, CR2,
 * CR3, CR4 and CR8 in 64-bit mode) and Vol. 3B Section 20.2 (Debug Registers:
 * DR0 to DR7); [SDM2] Vol. 2 MOV instruction page (the segment registers, and
 * CS is not loaded).
 */
static int
x64_check_operands(
	const struct x64_instruction *instruction,
	const struct dis_x86_64_opcode *row)
{
	int index;
	int kind;
	int number;

	for (index = 0;
	     index < 3;
	     index++) {
		kind = row->operands[index];

		/* The ModRM operand must be a register. */
		if ((kind == DIS_X64_OP_Ux || kind == DIS_X64_OP_Nq || kind == DIS_X64_OP_Nm) && instruction->memory)
			return -1;

		/* The control register number, with REX.R, is 0, 2, 3, 4 or 8. */
		if (kind == DIS_X64_OP_Cr) {
			number = instruction->reg | (((int)instruction->rex & 4) << 1);
			if (number != 0 && number != 2 && number != 3 && number != 4 && number != 8)
				return -1;
		}

		/* The debug registers are the eight DR0 to DR7, so REX.R has nothing to add. */
		if (kind == DIS_X64_OP_Dr && (instruction->rex & 4) != 0)
			return -1;

		/* The segment registers are six, and cs (1) is never the destination, which is the first operand. */
		if (kind == DIS_X64_OP_Sw) {
			if (instruction->reg > 5)
				return -1;
			if (index == 0 && instruction->reg == 1)
				return -1;
		}
	}

	/* Succeeded: the operands can be. */
	return 0;
}

/*
 * Reads the ModRM byte, the SIB byte and the displacement.
 *
 * Returns 0, or -1 when the bytes end first.
 *
 * Values referenced: [SDM2] Section 2.1.3 (ModR/M and SIB Bytes), Table 2-2
 * (32-Bit Addressing Forms with the ModR/M Byte), Table 2-3 (32-Bit Addressing
 * Forms with the SIB Byte) and Section 2.2.1.6 (RIP-Relative Addressing).
 */
static int
x64_read_modrm(
	struct x64_instruction *instruction)
{
	uint64_t value;
	int status;
	int modrm;
	int sib;
	int displacement_size;
	int base_low;

	/* Reads the ModRM byte. */
	status = x64_fetch(instruction, 1, &value);
	if (status != 0)
		return -1;

	modrm = (int)value;
	instruction->modrm = modrm;
	instruction->mod = (modrm >> 6) & 3;
	instruction->reg = (modrm >> 3) & 7;
	instruction->rm = modrm & 7;

	/* A register operand has nothing more to read. */
	if (instruction->mod == 3) {
		instruction->memory = 0;
		return 0;
	}

	/* The operand is memory. */
	instruction->memory = 1;
	displacement_size = 0;
	if (instruction->mod == 1)
		displacement_size = 1;
	else if (instruction->mod == 2)
		displacement_size = 4;

	if (instruction->rm == 4) {
		/* An rm of 4 means a SIB byte follows. */
		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		sib = (int)value;
		instruction->scale = 1 << ((sib >> 6) & 3);
		base_low = sib & 7;

		/* An index of 4 with no REX.X means no index register. */
		instruction->index = ((sib >> 3) & 7) | (((int)instruction->rex & 2) << 2);
		if (instruction->index == 4)
			instruction->index = X64_NO_REGISTER;

		/* A base of 5 with mod 0 means no base register and a 32-bit displacement. */
		if (base_low == 5 && instruction->mod == 0) {
			instruction->base = X64_NO_REGISTER;
			displacement_size = 4;
		} else {
			instruction->base = base_low | (((int)instruction->rex & 1) << 3);
		}
	} else if (instruction->rm == 5 && instruction->mod == 0) {
		/* An rm of 5 with mod 0 is relative to RIP, with a 32-bit displacement. */
		instruction->rip = 1;
		displacement_size = 4;
	} else {
		instruction->base = instruction->rm | (((int)instruction->rex & 1) << 3);
	}

	/* Reads the displacement, which is signed. */
	instruction->displacement = 0;
	if (displacement_size == 1) {
		status = x64_fetch(instruction, 1, &value);
		if (status != 0)
			return -1;

		instruction->displacement = (int64_t)(int8_t)(uint8_t)value;
	} else if (displacement_size == 4) {
		status = x64_fetch(instruction, 4, &value);
		if (status != 0)
			return -1;

		instruction->displacement = (int64_t)(int32_t)(uint32_t)value;
	}

	/* Succeeded: the memory operand is read. */
	return 0;
}

/*
 * Tells whether a row depends on the operand size: it has an operand of the
 * size v, or a suffix that follows the size.
 */
static int
x64_uses_size(
	const struct dis_x86_64_opcode *row)
{
	int index;
	int kind;

	/* A name that changes with the size depends on it. */
	if ((row->flags & DIS_X64_NAMES3) != 0)
		return 1;

	/* A suffix that is not b follows the size. */
	if ((row->flags & DIS_X64_SUFFIX) != 0 && (row->flags & DIS_X64_BYTE) == 0)
		return 1;

	/* An operand of the size v depends on it. */
	for (index = 0;
	     index < 3;
	     index++) {
		kind = row->operands[index];
		if (kind == DIS_X64_OP_Ev || kind == DIS_X64_OP_Gv || kind == DIS_X64_OP_Iz ||
		    kind == DIS_X64_OP_Iv || kind == DIS_X64_OP_Zv || kind == DIS_X64_OP_rAX ||
		    kind == DIS_X64_OP_Ov || kind == DIS_X64_OP_Xv || kind == DIS_X64_OP_Yv)
			return 1;
	}

	/* No operand depends on the size. */
	return 0;
}

/*
 * Reads the immediate, displacement or address that an operand kind takes, and
 * remembers it for the operand.
 *
 * Returns 0, or -1 when the bytes end first.
 *
 * Values referenced: [SDM2] Section 2.2.1.5 (Immediates, in the Instruction
 * Format) and Appendix A.2.1 (the operand abbreviations Ib, Iz, Iv, Jb, Jz,
 * Ob and Ov).
 */
static int
x64_read_value(
	struct x64_instruction *instruction,
	int index,
	int kind)
{
	uint64_t value;
	size_t count;
	int status;
	int is_signed;
	int bits;

	/* Decides how many bytes the operand takes and whether it is signed. */
	count = 0;
	is_signed = 0;
	if (kind == DIS_X64_OP_Ib) {
		count = 1;
	} else if (kind == DIS_X64_OP_Ibs) {
		count = 1;
		is_signed = 1;
	} else if (kind == DIS_X64_OP_Iw) {
		count = 2;
	} else if (kind == DIS_X64_OP_Iz) {
		if (instruction->operand_size == 2) {
			count = 2;
		} else {
			count = 4;
			if (instruction->operand_size == 8)
				is_signed = 1;
		}
	} else if (kind == DIS_X64_OP_Iv) {
		count = (size_t)instruction->operand_size;
	} else if (kind == DIS_X64_OP_Jb) {
		count = 1;
		is_signed = 1;
	} else if (kind == DIS_X64_OP_Jz) {
		count = 4;
		is_signed = 1;
	} else if (kind == DIS_X64_OP_Ob || kind == DIS_X64_OP_Ov) {
		/* The address-size prefix would make the address 32 bits, which the text would not show. */
		if (instruction->address_prefix)
			return -1;

		count = 8;
	}

	/* An operand with nothing to read is done. */
	if (count == 0)
		return 0;

	/* Reads the bytes. */
	status = x64_fetch(instruction, count, &value);
	if (status != 0)
		return -1;

	/* Extends a signed value to 64 bits. */
	bits = (int)(count * 8);
	if (is_signed && bits < 64) {
		if ((value & ((uint64_t)1 << (bits - 1))) != 0)
			value |= ~(uint64_t)0 << bits;
	}

	instruction->value[index] = (int64_t)value;
	instruction->value_signed[index] = is_signed;

	/* Succeeded: the value is remembered. */
	return 0;
}

/*
 * Returns the name of a general register, without the percent sign.
 *
 * size is 1, 2, 4 or 8 bytes.  The bytes 4 to 7 are ah to bh unless a REX
 * prefix is present.
 */
static const char *
x64_register_name(
	struct x64_instruction *instruction,
	int size,
	int number)
{
	/* The 64-bit, 32-bit and 16-bit names are the same with or without a REX prefix. */
	if (size == 8)
		return x64_names_64[number];
	if (size == 4)
		return x64_names_32[number];
	if (size == 2)
		return x64_names_16[number];

	/* A byte register: a REX prefix changes the names 4 to 7. */
	if (instruction->has_rex) {
		if (number >= 4 && number < 8)
			instruction->used_byte_rex = 1;

		return x64_names_8_rex[number];
	}
	if (number >= 4 && number < 8)
		return x64_names_8_high[number - 4];

	/* Succeeded: al, cl, dl and bl. */
	return x64_names_8_rex[number];
}

/*
 * Adds a string to the text, cutting it off when the buffer is full.
 */
static void
x64_text_string(
	struct x64_text *text,
	const char *string)
{
	/* Copies one character at a time while there is room (and one place for the end). */
	while (*string != '\0')
		x64_text_char(text, *string++);
}

/*
 * Adds one character to the text, unless the buffer is full.
 */
static void
x64_text_char(
	struct x64_text *text,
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
 * Adds a number as 0x and lower case hexadecimal digits with no leading zero.
 */
static void
x64_text_hex(
	struct x64_text *text,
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
	x64_text_string(text, "0x");
	while (count > 0) {
		count--;
		x64_text_char(text, digits[count]);
	}
}

/*
 * Adds a signed number: a minus sign for a negative one, then 0x and the digits.
 */
static void
x64_text_signed_hex(
	struct x64_text *text,
	int64_t value)
{
	/* A negative number is written as its magnitude after a minus sign. */
	if (value < 0) {
		x64_text_char(text, '-');
		x64_text_hex(text, (uint64_t)0 - (uint64_t)value);
		return;
	}

	x64_text_hex(text, (uint64_t)value);
}

/*
 * Adds a register name with its percent sign.
 */
static void
x64_text_register(
	struct x64_text *text,
	const char *name)
{
	x64_text_char(text, '%');
	x64_text_string(text, name);
}

/*
 * Writes the memory operand: the segment, the displacement and the registers.
 */
static void
x64_write_memory(
	struct x64_instruction *instruction,
	struct x64_text *text)
{
	const char *const *names;

	/* The registers are 64-bit unless the address-size prefix is present. */
	names = x64_names_64;
	if (instruction->address_prefix) {
		names = x64_names_32;
		instruction->used_address = 1;
	}

	/* The registers of the operand are the ones the REX.B and REX.X bits extend. */
	if (instruction->base != X64_NO_REGISTER)
		instruction->used_rex |= 1;

	if (instruction->index != X64_NO_REGISTER)
		instruction->used_rex |= 2;

	/* A segment override goes before the operand. */
	if (instruction->segment != X64_NO_SEGMENT) {
		x64_text_register(text, x64_segment_names[instruction->segment]);
		x64_text_char(text, ':');
		instruction->used_segment = 1;
	}

	/* A RIP-relative operand always shows its displacement. */
	if (instruction->rip) {
		x64_text_signed_hex(text, instruction->displacement);
		x64_text_string(text, "(%");
		if (instruction->address_prefix)
			x64_text_string(text, "eip");
		else
			x64_text_string(text, "rip");

		x64_text_char(text, ')');
		instruction->rip_shown = 1;
		return;
	}

	/* An operand with no register is an absolute address. */
	if (instruction->base == X64_NO_REGISTER && instruction->index == X64_NO_REGISTER) {
		x64_text_hex(text, (uint64_t)instruction->displacement);
		return;
	}

	/* The displacement is shown when it is not zero, or when there is no base to stand without it. */
	if (instruction->displacement != 0 || instruction->base == X64_NO_REGISTER)
		x64_text_signed_hex(text, instruction->displacement);

	/* The registers in parentheses: base, index and scale. */
	x64_text_char(text, '(');
	if (instruction->base != X64_NO_REGISTER)
		x64_text_register(text, names[instruction->base]);

	if (instruction->index != X64_NO_REGISTER) {
		x64_text_char(text, ',');
		x64_text_register(text, names[instruction->index]);
		x64_text_char(text, ',');
		x64_text_char(text, (char)('0' + instruction->scale));
	}

	x64_text_char(text, ')');
}

/*
 * Writes the implicit memory operand of a string instruction: ds:(rsi) for the
 * source or es:(rdi) for the destination.
 */
static void
x64_write_string_operand(
	struct x64_instruction *instruction,
	struct x64_text *text,
	int source)
{
	const char *const *names;
	const char *segment_name;
	int register_number;

	names = x64_names_64;
	if (instruction->address_prefix) {
		names = x64_names_32;
		instruction->used_address = 1;
	}

	/* The source is read through ds unless overridden; the destination is always es. */
	segment_name = "es";
	register_number = 7;
	if (source) {
		segment_name = "ds";
		register_number = 6;
		if (instruction->segment != X64_NO_SEGMENT) {
			segment_name = x64_segment_names[instruction->segment];
			instruction->used_segment = 1;
		}
	}

	x64_text_register(text, segment_name);
	x64_text_string(text, ":(");
	x64_text_register(text, names[register_number]);
	x64_text_char(text, ')');
}

/*
 * Writes one operand in the AT&T spelling.
 *
 * Values referenced: [SDM2] Appendix A.2.1 (Codes for Addressing Method and
 * Codes for Operand Type), Table 2-4 (REX Prefix Fields) for the register numbers.
 */
static void
x64_write_operand(
	struct x64_instruction *instruction,
	struct x64_text *text,
	int kind,
	int index)
{
	int size;
	int number;
	uint64_t target;

	/* The size of a register or memory operand of each kind. */
	size = instruction->operand_size;
	if (kind == DIS_X64_OP_Eb || kind == DIS_X64_OP_Gb || kind == DIS_X64_OP_Zb || kind == DIS_X64_OP_AL)
		size = 1;
	else if (kind == DIS_X64_OP_Ew)
		size = 2;
	else if (kind == DIS_X64_OP_Ed)
		size = 4;
	else if (kind == DIS_X64_OP_Eq)
		size = 8;

	/* A register or memory operand of the ModRM byte. */
	if (kind == DIS_X64_OP_Eb || kind == DIS_X64_OP_Ev || kind == DIS_X64_OP_Ew ||
	    kind == DIS_X64_OP_Ed || kind == DIS_X64_OP_Eq || kind == DIS_X64_OP_M) {
		if (instruction->memory) {
			x64_write_memory(instruction, text);
			return;
		}

		number = instruction->rm | (((int)instruction->rex & 1) << 3);
		instruction->used_rex |= 1;
		x64_text_register(text, x64_register_name(instruction, size, number));
		return;
	}

	/* The 32-bit register of the reg field (the destination of a mask or an extracted element). */
	if (kind == DIS_X64_OP_Gd) {
		number = instruction->reg | (((int)instruction->rex & 4) << 1);
		instruction->used_rex |= 4;
		x64_text_register(text, x64_names_32[number]);
		return;
	}

	/* The SSE and MMX registers and the operands of the system instructions. */
	if (x64_write_vector_operand(instruction, text, kind))
		return;

	/* The register of the reg field. */
	if (kind == DIS_X64_OP_Gb || kind == DIS_X64_OP_Gv) {
		number = instruction->reg | (((int)instruction->rex & 4) << 1);
		instruction->used_rex |= 4;
		x64_text_register(text, x64_register_name(instruction, size, number));
		return;
	}

	/* The register in the low bits of the opcode. */
	if (kind == DIS_X64_OP_Zb || kind == DIS_X64_OP_Zv) {
		instruction->used_rex |= 1;
		x64_text_register(text, x64_register_name(instruction, size, instruction->opcode_register));
		return;
	}

	/* The fixed registers. */
	if (kind == DIS_X64_OP_AL) {
		x64_text_register(text, "al");
		return;
	}

	if (kind == DIS_X64_OP_rAX) {
		x64_text_register(text, x64_register_name(instruction, size, 0));
		return;
	}

	if (kind == DIS_X64_OP_CL) {
		x64_text_register(text, "cl");
		return;
	}

	if (kind == DIS_X64_OP_FS) {
		x64_text_register(text, "fs");
		return;
	}

	if (kind == DIS_X64_OP_GS) {
		x64_text_register(text, "gs");
		return;
	}

	/* The constant one of a shift by one. */
	if (kind == DIS_X64_OP_ONE) {
		x64_text_string(text, "$0x1");
		return;
	}

	/* An immediate is written after a dollar sign, signed when the processor extends it with its sign. */
	if (kind == DIS_X64_OP_Ib || kind == DIS_X64_OP_Ibs || kind == DIS_X64_OP_Iw ||
	    kind == DIS_X64_OP_Iz || kind == DIS_X64_OP_Iv) {
		x64_text_char(text, '$');
		if (instruction->value_signed[index])
			x64_text_signed_hex(text, instruction->value[index]);
		else
			x64_text_hex(text, (uint64_t)instruction->value[index]);

		return;
	}

	/* A branch target is an absolute address, counted from the end of the instruction. */
	if (kind == DIS_X64_OP_Jb || kind == DIS_X64_OP_Jz) {
		target = instruction->address + (uint64_t)instruction->position + (uint64_t)instruction->value[index];
		x64_text_hex(text, target);
		text->has_reference = 1;
		text->reference = target;
		return;
	}

	/* An absolute address, with a segment override in front. */
	if (kind == DIS_X64_OP_Ob || kind == DIS_X64_OP_Ov) {
		if (instruction->segment != X64_NO_SEGMENT) {
			x64_text_register(text, x64_segment_names[instruction->segment]);
			x64_text_char(text, ':');
			instruction->used_segment = 1;
		}

		x64_text_hex(text, (uint64_t)instruction->value[index]);
		return;
	}

	/* The implicit operands of the string instructions. */
	if (kind == DIS_X64_OP_Xb || kind == DIS_X64_OP_Xv) {
		x64_write_string_operand(instruction, text, 1);
		return;
	}

	if (kind == DIS_X64_OP_Yb || kind == DIS_X64_OP_Yv) {
		x64_write_string_operand(instruction, text, 0);
		return;
	}
}

/*
 * Writes an operand of an SSE, MMX, x87 or system instruction: a register of the
 * reg field or of the rm field (which may be memory), a control, debug or
 * segment register, or a fixed register.
 *
 * Returns 1 when the kind is one of these and the operand is written, 0 when it is not.
 *
 * Values referenced: [SDM2] Appendix A.2.1 (Codes for Addressing Method: V, W, U,
 * P, Q, N, C, D), Table 2-4 (REX Prefix Fields) for the register numbers.
 */
static int
x64_write_vector_operand(
	struct x64_instruction *instruction,
	struct x64_text *text,
	int kind)
{
	int number;
	int is_xmm;

	/* The register of the reg field: SSE, or MMX (or SSE with the prefix 66 for the kinds that follow it). */
	if (kind == DIS_X64_OP_Vx || kind == DIS_X64_OP_Pq || kind == DIS_X64_OP_Pm) {
		is_xmm = kind == DIS_X64_OP_Vx || (kind == DIS_X64_OP_Pm && instruction->operand_prefix);
		if (is_xmm) {
			number = instruction->reg | (((int)instruction->rex & 4) << 1);
			instruction->used_rex |= 4;
			x64_text_register(text, x64_names_xmm[number]);
		} else {
			x64_text_register(text, x64_names_mmx[instruction->reg]);
		}

		return 1;
	}

	/* The register or memory operand of the rm field. */
	if (kind == DIS_X64_OP_Wx || kind == DIS_X64_OP_Ux || kind == DIS_X64_OP_Qq || kind == DIS_X64_OP_Nq ||
	    kind == DIS_X64_OP_Qm || kind == DIS_X64_OP_Nm) {
		if (instruction->memory) {
			x64_write_memory(instruction, text);
			return 1;
		}

		is_xmm = kind == DIS_X64_OP_Wx || kind == DIS_X64_OP_Ux ||
		    ((kind == DIS_X64_OP_Qm || kind == DIS_X64_OP_Nm) && instruction->operand_prefix);
		if (is_xmm) {
			number = instruction->rm | (((int)instruction->rex & 1) << 3);
			instruction->used_rex |= 1;
			x64_text_register(text, x64_names_xmm[number]);
		} else {
			x64_text_register(text, x64_names_mmx[instruction->rm]);
		}

		return 1;
	}

	/* The registers of the VEX instructions, as long as the L bit says. */
	if (kind == DIS_X64_OP_Vy || kind == DIS_X64_OP_Wy) {
		if (kind == DIS_X64_OP_Wy && instruction->memory) {
			x64_write_memory(instruction, text);
			return 1;
		}

		if (kind == DIS_X64_OP_Vy) {
			number = instruction->reg | (((int)instruction->rex & 4) << 1);
			instruction->used_rex |= 4;
		} else {
			number = instruction->rm | (((int)instruction->rex & 1) << 3);
			instruction->used_rex |= 1;
		}

		if (instruction->vex_long)
			x64_text_register(text, x64_names_ymm[number]);
		else
			x64_text_register(text, x64_names_xmm[number]);

		return 1;
	}

	/* The implicit register of the blends. */
	if (kind == DIS_X64_OP_XMM0) {
		x64_text_register(text, x64_names_xmm[0]);
		return 1;
	}

	/* The control and debug registers. */
	if (kind == DIS_X64_OP_Cr) {
		number = instruction->reg | (((int)instruction->rex & 4) << 1);
		instruction->used_rex |= 4;
		x64_text_register(text, x64_names_control[number]);
		return 1;
	}

	if (kind == DIS_X64_OP_Dr) {
		x64_text_register(text, x64_names_debug[instruction->reg]);
		return 1;
	}

	/* The segment registers. */
	if (kind == DIS_X64_OP_Sw) {
		x64_text_register(text, x64_names_segment[instruction->reg]);
		return 1;
	}

	/* The x87 registers and the accumulator that the status word goes to. */
	if (kind == DIS_X64_OP_ST0) {
		x64_text_register(text, "st");
		return 1;
	}

	if (kind == DIS_X64_OP_STi) {
		x64_text_register(text, x64_names_x87[instruction->rm]);
		return 1;
	}

	if (kind == DIS_X64_OP_AX) {
		x64_text_register(text, "ax");
		return 1;
	}

	/* The register that holds the number of a port. */
	if (kind == DIS_X64_OP_DX) {
		x64_text_register(text, "dx");
		return 1;
	}

	/* Not a kind of this function. */
	return 0;
}

/*
 * Writes the one of three names that fits the operand size.
 *
 * The names are separated by slashes and stand for the sizes 16, 32 and 64 bits.
 */
static void
x64_write_names3(
	const char *names,
	int operand_size,
	struct x64_text *text)
{
	int wanted;
	int current;

	/* The place of the name in the list. */
	wanted = 1;
	if (operand_size == 2)
		wanted = 0;
	else if (operand_size == 8)
		wanted = 2;

	/* Skips the names before the wanted one, then copies it up to the next slash. */
	current = 0;
	while (*names != '\0') {
		if (*names == '/') {
			current++;
		} else if (current == wanted) {
			x64_text_char(text, *names);
		}

		names++;
	}
}
